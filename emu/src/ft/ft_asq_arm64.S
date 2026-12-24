/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_arm64.S — Generic ARMv8.0-A Hot Execution Loops for Symbolics
 *                  FrameThrower 56-Bit ASQ (XL-8136/XL-8137) and Optional
 *                  TI TMS34082 Graphics FPU
 *
 * Cross-OS compatible:
 *   - ARM64 Linux / Android (ELF)
 *   - Apple Silicon macOS / iOS (Mach-O)
 *
 * Invariants:
 *   - Generic ARMv8.0-A + AdvSIMD (NEON) baseline only (no LSE, no v8.2+, no SVE).
 *   - ZERO x18/w18 usage (platform register reserved on macOS/iOS and Android).
 *   - ZERO writable .data/.bss; all tables in ARM64_RODATA_SEC with 32-bit
 *     PC-relative offsets (zero relocations, 100% PIC).
 *   - Strict AAPCS64 callee-save discipline (x19..x28, x29, x30, 16-byte SP).
 *   - Strict non-FMA IEEE-754 rounding in TMS34082 FPU (separate fmul + fadd/fsub,
 *     NEVER fmadd/fmsub/fmla).
 *   - Complex peripheral/DP/VRAM/P3/IRQ/hazard ASQ ops delegate to
 *     ft_asq_arm64_step_slow() so execution is 100% bit-exact with ft_asq_lle.c.
 */

#include "asm_abi_arm64.h"
#include "ft_internal.h"

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)

/* XL-8136 .ssr bit masks */
#define ASQ_SSR_B_BIT       2
#define ASQ_SSR_TIMFLG_BIT  9
#define ASQ_SSR_MEN_BIT     26
#define ASQ_SSR_IRQ_FLGS    0xAA40  /* TRP(15)|SUN(13)|SOV(11)|TIM(9)|BRK(6) */

/* FtMicroOp.b1_flags bit masks */
#define ASQ_B1F_SLOW_MASK   0x81    /* FT_B1F_HAS_SIDE_EFFECT(0x80) | FT_B1F_NO_PREEMPT(0x01) */

/* TMS34082 FPU constants */
#define FPU_REG_MCADDR_IDX  27
#define FPU_REG_LOOPCT_IDX  31
#define FPU_REG_ALU_FB_IDX  32
#define FPU_REG_MUL_FB_IDX  33
#define FPU_ST_N_OR_NXOROV  0x80004000 /* FPU_ST_N (1<<31) | FPU_ST_NXOROV (1<<14) */
#define FPU_ST_GT_VAL       0x40000000 /* FPU_ST_GT (1<<30) */
#define FPU_ST_Z_VAL        0x20000000 /* FPU_ST_Z (1<<29) */
#define FPU_PAGE_OFF_SPAD   2048       /* FT_PAGE_OFF_SPAD */

/* ========================================================================== *
 * 1. ft_asq_step_burst_arm64                                                 *
 *                                                                            *
 * uint32_t ft_asq_step_burst_arm64(FrameThrowerCard *card,                   *
 *                                  PhotonBoard *pb,                          *
 *                                  PhotonAsq *asq,                           *
 *                                  FtMicroOp *uop_cache,                     *
 *                                  uint32_t max_steps,                       *
 *                                  uint32_t flags);                          *
 *                                                                            *
 * Pinned callee-saved GPRs (x18 strictly untouched):                         *
 *   x19 = card                                                               *
 *   x20 = pb                                                                 *
 *   x21 = asq                                                                *
 *   x22 = uop_cache                                                          *
 *   w23 = exec_addr = (intr_level << 31) | (ca & 0x7FFF)                     *
 *   w24 = next_ca (fetch_addr)                                               *
 *   w25 = k (cycles executed in burst)                                       *
 *   w26 = tim                                                                *
 *   w27 = ssr                                                                *
 *   w28 = sync_countdown                                                     *
 *                                                                            *
 * Local frame (32 bytes at [sp + 96..127]):                                  *
 *   [sp, #96]  (4B) = max_steps                                              *
 *   [sp, #100] (4B) = flags (bit0=p3_lock, bit1=(n_b>1))                     *
 *   [sp, #104] (4B) = k_synced                                               *
 *   [sp, #108] (4B) = sync_cd_saved                                          *
 * ========================================================================== */

ARM64_FUNC_BEGIN ft_asq_step_burst_arm64
    ARM64_PROLOGUE_GPRS 32

    mov     x19, x0
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    str     w4, [sp, #96]           /* max_steps */
    str     w5, [sp, #100]          /* flags */

    /* asq->in_abort = false */
    strb    wzr, [x21, #FT_ASQ_OFF_IN_ABORT]

    /* Load pinned ASQ state */
    ldr     w23, [x21, #FT_ASQ_OFF_CA]
    and     w23, w23, #0x7FFF
    ldr     w6, [x21, #FT_ASQ_OFF_INTR_LEVEL]
    bfi     w23, w6, #31, #1
    ldr     w24, [x21, #FT_ASQ_OFF_NEXT_CA]
    mov     w25, #0
    ldr     w26, [x21, #FT_ASQ_OFF_TIM]
    ldr     w27, [x21, #FT_ASQ_OFF_SSR]
    ldr     w28, [x21, #FT_ASQ_OFF_SYNC_COUNTDOWN]
    str     wzr, [sp, #104]         /* k_synced = 0 */
    str     w28, [sp, #108]         /* sync_cd_saved = sync_cd */

.Lasq_loop:
    ldr     w0, [sp, #96]
    cmp     w25, w0
    b.hs    .Lasq_done

    and     w1, w23, #0x7FFF        /* w1 = exec_idx */
    add     x0, x22, x1, lsl #4     /* x0 = &uop_cache[exec_idx] */
    ldrb    w2, [x0, #FT_UOP_OFF_VALID]
    cbz     w2, .Lasq_slow

    /* Fast-cycle precondition guards (sync, Bank 1, pipes, mul/div, IRQs, bank_sel) */
    cmp     w28, #1
    b.ls    .Lasq_slow              /* sync_cd <= 1 -> tick sync engine */
    ldrb    w2, [x0, #FT_UOP_OFF_B1_FLAGS]
    mov     w3, #ASQ_B1F_SLOW_MASK
    tst     w2, w3
    b.ne    .Lasq_slow              /* Bank 1 side effect or uNO-PREEMPT */
    ldr     w2, [x21, #FT_ASQ_OFF_READ_PIPE_COUNT]
    cbnz    w2, .Lasq_slow
    ldrb    w2, [x21, #FT_ASQ_OFF_AD_PIPE0_VALID]
    cbnz    w2, .Lasq_slow
    ldrb    w2, [x21, #FT_ASQ_OFF_AD_PIPE1_VALID]
    cbnz    w2, .Lasq_slow
    ldr     w2, [x21, #FT_ASQ_OFF_MUL_STATE]
    ldr     w3, [x21, #FT_ASQ_OFF_DIV_STATE]
    orr     w2, w2, w3
    cbnz    w2, .Lasq_slow
    ldrb    w2, [x21, #FT_ASQ_OFF_EXT_PENDING]
    cbnz    w2, .Lasq_slow
    ldrb    w2, [x21, #FT_ASQ_OFF_RFI0_GUARD]
    cbnz    w2, .Lasq_slow
    ldrb    w2, [x21, #FT_ASQ_OFF_BANK_SEL]
    cbnz    w2, .Lasq_slow
    ldr     w2, [x20, #FT_PB_OFF_MAIN_CONTROL]
    tbnz    w2, #19, .Lasq_slow     /* FT_MC_INTERRUPT */

    /* If MEN=1, check whether any internal IRQ flag is set or TIM will set TIMFLG */
    tbz     w27, #ASQ_SSR_MEN_BIT, .Lasq_no_irq
    sub     w2, w26, #1
    tbnz    w2, #31, .Lasq_slow
    mov     w3, #ASQ_SSR_IRQ_FLGS
    tst     w27, w3
    b.ne    .Lasq_slow

.Lasq_no_irq:
    ldrb    w2, [x0, #FT_UOP_OFF_KIND]
    ldrb    w3, [x0, #FT_UOP_OFF_PSU_OP]

    /* Evaluate delay-slot neutralization (.ssr.b = bit 2) */
    tbnz    w27, #ASQ_SSR_B_BIT, .Lasq_b_set
    cmp     w2, #1                  /* FT_UOP_SHORT */
    b.ne    .Lasq_active
    cmp     w3, #0x05               /* revneut neutralizes when b==0 */
    b.eq    .Lasq_neut
    b       .Lasq_active

.Lasq_b_set:
    cmp     w2, #1
    b.ne    .Lasq_neut
    /* ovneut(0x0B), ovneuti(0x0F), revneut(0x05), rfi1(0x04) execute when b==1 */
    cmp     w3, #0x0B
    b.eq    .Lasq_slow
    cmp     w3, #0x0F
    b.eq    .Lasq_slow
    cmp     w3, #0x05
    b.eq    .Lasq_slow
    cmp     w3, #0x04
    b.eq    .Lasq_slow

.Lasq_neut:
    /* Neutralized shadow cycle: clear .ssr.b and advance fetch */
    strb    wzr, [x21, #FT_ASQ_OFF_P3_STALLED]
    str     wzr, [x21, #FT_ASQ_OFF_NO_PREEMPT_RUN]
    sub     w26, w26, #1
    tbz     w26, #31, 1f
    orr     w27, w27, #(1 << ASQ_SSR_TIMFLG_BIT)
1:
    bic     w27, w27, #(1 << ASQ_SSR_B_BIT)
    mov     w23, w24
    add     w4, w24, #1
    and     w4, w4, #0x7FFF
    and     w5, w24, #0x80000000
    orr     w24, w5, w4
    mov     w4, #0x80000000
    cmp     w28, w4
    b.eq    2f
    sub     w28, w28, #1
2:
    add     w25, w25, #1
    b       .Lasq_loop

.Lasq_active:
    /* Active non-neutralized cycle (b_bit==0, bank1==0, bank_sel==0) */
    ldr     w4, [x0, #FT_UOP_OFF_BANK0]
    cmp     w2, #1                  /* FT_UOP_SHORT */
    b.eq    .Lasq_short
    cmp     w2, #4                  /* FT_UOP_LONG_BR */
    b.eq    .Lasq_long_br
    cmp     w2, #3                  /* FT_UOP_LONG_SOB */
    b.eq    .Lasq_long_sob
    cmp     w2, #2                  /* FT_UOP_LONG_BSR */
    b.eq    .Lasq_long_bsr
    b       .Lasq_slow              /* FT_UOP_LONG_BRP / FT_UOP_INTRA */

/* ---- Long BR (kind == 4) ---- */
.Lasq_long_br:
    sbfx    w5, w4, #0, #24
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    /* Defer level-0 backward/self branches to slow path for exact idle-park tracking */
    tbnz    w23, #31, 1f
    cmp     w5, w1
    b.ls    .Lasq_slow
1:
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

/* ---- Long BSR (kind == 2) ---- */
.Lasq_long_bsr:
    ubfx    w6, w27, #27, #5        /* tos */
    add     w6, w6, #1
    and     w6, w6, #31
    cmp     w6, #29                 /* SOV hazard -> slow path */
    b.eq    .Lasq_slow
    add     x7, x21, #FT_ASQ_OFF_STACK
    str     w24, [x7, x6, lsl #2]   /* stack[new_tos] = fetch_addr */
    bfi     w27, w6, #27, #5
    add     w8, w6, #1
    and     w8, w8, #31
    str     w8, [x21, #FT_ASQ_OFF_SP]
    sbfx    w5, w4, #0, #28
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

/* ---- Long SOB (kind == 3) ---- */
.Lasq_long_sob:
    ubfx    w6, w27, #27, #5        /* tos */
    add     x7, x21, #FT_ASQ_OFF_STACK
    ldr     w8, [x7, x6, lsl #2]
    sub     w8, w8, #1
    cbnz    w8, .Lasq_long_sob_taken
    cmp     w6, #31                 /* SUN hazard -> slow path */
    b.eq    .Lasq_slow
    str     wzr, [x7, x6, lsl #2]
    sub     w6, w6, #1
    and     w6, w6, #31
    bfi     w27, w6, #27, #5
    add     w9, w6, #1
    and     w9, w9, #31
    str     w9, [x21, #FT_ASQ_OFF_SP]
    add     w6, w24, #1
    and     w6, w6, #0x7FFF
    and     w5, w24, #0x80000000
    orr     w6, w5, w6
    bic     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

.Lasq_long_sob_taken:
    str     w8, [x7, x6, lsl #2]
    sbfx    w5, w4, #0, #24
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

/* ---- Short PSU + 24-bit XL-8137 IPU (kind == 1) ---- */
.Lasq_short:
    /* Pre-check PSU op before mutating any IPU register */
    ubfx    w5, w4, #29, #3         /* hi3 */
    cmp     w5, #6                  /* ld from read FIFO -> slow */
    b.eq    .Lasq_slow
    cmp     w3, #0x06               /* nop/cont */
    b.eq    .Lasq_short_ipu
    cmp     w3, #0x09               /* st (bank1==0 -> no RAS latch) */
    b.eq    .Lasq_short_ipu
    cmp     w3, #0x0B               /* ovneut (b_bit==0 -> cont) */
    b.eq    .Lasq_short_ipu
    ubfx    w6, w4, #30, #2         /* hi2 */
    cmp     w6, #1                  /* brc / brnc */
    b.eq    .Lasq_short_ipu
    cmp     w5, #1                  /* short sob */
    b.eq    .Lasq_short_chk_sob
    cmp     w5, #4                  /* short br disp5 */
    b.eq    .Lasq_short_chk_br
    b       .Lasq_slow

.Lasq_short_chk_sob:
    ubfx    w6, w27, #27, #5
    cmp     w6, #31
    b.ne    .Lasq_short_ipu
    add     x7, x21, #FT_ASQ_OFF_STACK
    ldr     w8, [x7, x6, lsl #2]
    cmp     w8, #1
    b.eq    .Lasq_slow              /* SUN hazard on pop */
    b       .Lasq_short_ipu

.Lasq_short_chk_br:
    tbnz    w23, #31, .Lasq_short_ipu
    sbfx    w6, w4, #24, #5
    add     w6, w1, w6
    and     w6, w6, #0x7FFF
    cmp     w6, w1
    b.ls    .Lasq_slow              /* level-0 backward/self branch -> idle-park check */

.Lasq_short_ipu:
    /* Decode XL-8137 IPU top3 = bank0<23:21>; output w9 = ipu_cond (0 or 1) */
    ubfx    w5, w4, #21, #3         /* top3 */
    add     x7, x21, #FT_ASQ_OFF_R  /* x7 = &asq->r[0] */
    cmp     w5, #5
    b.eq    .Lipu_top5
    cmp     w5, #4
    b.eq    .Lipu_top4
    cmp     w5, #2
    b.eq    .Lipu_ldhi
    cmp     w5, #3
    b.eq    .Lipu_mhwhi
    cmp     w5, #6
    b.eq    .Lipu_addr16
    b       .Lasq_slow

.Lipu_ldhi:                         /* top3 == 2: ldhi ra, sext16 */
    ubfx    w6, w4, #16, #5         /* ra */
    sbfx    w8, w4, #0, #16
    str     w8, [x7, x6, lsl #2]
    cmp     w8, #0
    cset    w9, ne
    b       .Lasq_short_psu

.Lipu_mhwhi:                        /* top3 == 3: mhwhi ra, imm16 */
    ubfx    w6, w4, #16, #5         /* ra */
    ldr     w8, [x7, x6, lsl #2]
    bfi     w8, w4, #16, #16
    str     w8, [x7, x6, lsl #2]
    cmp     w8, #0
    cset    w9, ne
    b       .Lasq_short_psu

.Lipu_addr16:                       /* top3 == 6: adr/ad_reg = r[ra] + sext16 */
    ubfx    w6, w4, #16, #5         /* ra */
    ldr     w8, [x7, x6, lsl #2]
    sbfx    w10, w4, #0, #16
    adds    w8, w8, w10
    cset    w9, cs                  /* usovf = carry out */
    str     w8, [x21, #FT_ASQ_OFF_ADR]
    str     w8, [x21, #FT_ASQ_OFF_AD_REG]
    tbz     w4, #15, .Lasq_short_psu
    eor     w9, w9, #1
    b       .Lasq_short_psu

.Lipu_top5:                         /* top3 == 5: addi10 (bit10=1) or logical (bit10=0) */
    ubfx    w6, w4, #16, #5         /* ra */
    ubfx    w10, w4, #11, #5        /* f2 (dst) */
    ldr     w8, [x7, x6, lsl #2]    /* a_val */
    tbz     w4, #10, .Lipu_logical
    /* addi10 */
    sbfx    w11, w4, #0, #10
    add     w8, w8, w11
    str     w8, [x7, x10, lsl #2]
    cmp     w8, #0
    cset    w9, ne
    b       .Lasq_short_psu

.Lipu_logical:
    tbnz    w4, #5, .Lasq_slow      /* bnz == 1 -> slow path */
    and     w11, w4, #31            /* rb */
    ldr     w11, [x7, x11, lsl #2]  /* b_val */
    ubfx    w12, w4, #6, #4         /* ext (0..15) */
    ARM64_LOAD_LOCAL x13, .Llog_jt
    ldrsw   x14, [x13, x12, lsl #2]
    add     x13, x13, x14
    br      x13

.Llog_0:
    mov     w8, #-1
    b       .Llog_done
.Llog_1:
    and     w8, w8, w11
    mvn     w8, w8
    b       .Llog_done
.Llog_2:
    orn     w8, w11, w8
    b       .Llog_done
.Llog_3:
    mvn     w8, w8
    b       .Llog_done
.Llog_4:
    orn     w8, w8, w11
    b       .Llog_done
.Llog_5:
    mvn     w8, w11
    b       .Llog_done
.Llog_6:
    eon     w8, w8, w11
    b       .Llog_done
.Llog_7:
    orr     w8, w8, w11
    mvn     w8, w8
    b       .Llog_done
.Llog_8:
    orr     w8, w8, w11
    b       .Llog_done
.Llog_9:
    eor     w8, w8, w11
    b       .Llog_done
.Llog_A:
    mov     w8, w11
    b       .Llog_done
.Llog_B:
    bic     w8, w11, w8
    b       .Llog_done
.Llog_C:
    b       .Llog_done
.Llog_D:
    bic     w8, w8, w11
    b       .Llog_done
.Llog_E:
    and     w8, w8, w11
    b       .Llog_done
.Llog_F:
    mov     w8, #0

.Llog_done:
    str     w8, [x7, x10, lsl #2]
    cmp     w8, #0
    cset    w9, ne
    b       .Lasq_short_psu

.Lipu_top4:                         /* top3 == 4: signed non-carry add/sub/addi/rsubi */
    ubfx    w12, w4, #8, #3
    cmp     w12, #7                 /* dynamic field -> slow */
    b.eq    .Lasq_slow
    ubfx    w12, w4, #7, #4         /* ext */
    sub     w13, w12, #4
    cmp     w13, #3                 /* fast-path ext 4..7 (addi, rsubi, add, sub) */
    b.hi    .Lasq_slow
    ubfx    w6, w4, #16, #5         /* ra */
    ubfx    w10, w4, #11, #5        /* f2 (dst) */
    ldr     w8, [x7, x6, lsl #2]    /* a_val */
    cmp     w12, #6
    b.hs    .Lipu_top4_reg
    sbfx    w11, w4, #0, #5         /* sext5(rb) */
    cmp     w12, #4
    b.eq    1f
    subs    w8, w11, w8             /* ext=5 rsubi: imm - a */
    b       .Lipu_top4_cc
1:
    adds    w8, w8, w11             /* ext=4 addi: a + imm */
    b       .Lipu_top4_cc

.Lipu_top4_reg:
    and     w11, w4, #31            /* rb */
    ldr     w11, [x7, x11, lsl #2]  /* b_val */
    cmp     w12, #6
    b.eq    1f
    subs    w8, w11, w8             /* ext=7 sub: b - a */
    b       .Lipu_top4_cc
1:
    adds    w8, w8, w11             /* ext=6 add: a + b */

.Lipu_top4_cc:
    /* Evaluate signed cn = bank0<6:5> from ARM64 NZCV flags before str */
    cset    w9, ne                  /* bit0 = (res != 0) */
    cset    w13, vs                 /* tcovf */
    cset    w14, ge                 /* (N == V) */
    cset    w15, gt                 /* (!Z && N == V) */
    str     w8, [x7, x10, lsl #2]
    ubfx    w12, w4, #5, #2         /* cn */
    cbz     w12, 1f
    cmp     w12, #1
    b.eq    2f
    cmp     w12, #2
    b.eq    3f
    mov     w9, w15                 /* cn=3: ne && ge */
    b       .Lasq_short_psu
1:
    orr     w9, w9, w13             /* cn=0: ne = (res != 0) || tcovf */
    b       .Lasq_short_psu
2:
    mov     w9, w14                 /* cn=1: ge */
    b       .Lasq_short_psu
3:
    mov     w9, w13                 /* cn=2: tcovf */

/* ---- Short PSU Control Transfer (w3=psu_op, w4=bank0, w9=ipu_cond) ---- */
.Lasq_short_psu:
    ubfx    w6, w4, #30, #2         /* hi2 */
    cmp     w6, #1                  /* brc / brnc */
    b.eq    .Lpsu_brc
    ubfx    w5, w4, #29, #3         /* hi3 */
    cmp     w5, #1                  /* short sob */
    b.eq    .Lpsu_short_sob
    cmp     w5, #4                  /* short br disp5 */
    b.eq    .Lpsu_short_br

    /* Fallthrough (nop/cont/st/ovneut) */
.Lpsu_fallthrough:
    add     w6, w24, #1
    and     w6, w6, #0x7FFF
    and     w5, w24, #0x80000000
    orr     w6, w5, w6
    bic     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

.Lpsu_brc:
    ubfx    w5, w4, #29, #1         /* c_bit */
    cmp     w5, w9
    b.ne    .Lpsu_fallthrough
    ubfx    w5, w4, #24, #5         /* imm5 */
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

.Lpsu_short_sob:
    ubfx    w6, w27, #27, #5        /* tos */
    add     x7, x21, #FT_ASQ_OFF_STACK
    ldr     w8, [x7, x6, lsl #2]
    sub     w8, w8, #1
    str     w8, [x7, x6, lsl #2]
    cbnz    w8, 1f
    sub     w6, w6, #1
    and     w6, w6, #31
    bfi     w27, w6, #27, #5
    add     w9, w6, #1
    and     w9, w9, #31
    str     w9, [x21, #FT_ASQ_OFF_SP]
    b       .Lpsu_fallthrough
1:
    ubfx    w5, w4, #24, #5
    sub     w5, w5, #32
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)
    b       .Lasq_commit

.Lpsu_short_br:
    sbfx    w5, w4, #24, #5
    add     w5, w1, w5
    and     w5, w5, #0x7FFF
    and     w6, w23, #0x80000000
    orr     w6, w6, w5
    orr     w27, w27, #(1 << ASQ_SSR_B_BIT)

/* ---- Commit 1 Fast-Path ASQ Cycle ---- */
.Lasq_commit:
    strb    wzr, [x21, #FT_ASQ_OFF_P3_STALLED]
    str     wzr, [x21, #FT_ASQ_OFF_NO_PREEMPT_RUN]
    sub     w26, w26, #1
    tbz     w26, #31, 1f
    orr     w27, w27, #(1 << ASQ_SSR_TIMFLG_BIT)
1:
    mov     w23, w24
    mov     w24, w6
    mov     w4, #0x80000000
    cmp     w28, w4
    b.eq    2f
    sub     w28, w28, #1
2:
    add     w25, w25, #1
    b       .Lasq_loop

/* ---- Slow-Path Delegation to ft_asq_arm64_step_slow ---- */
.Lasq_slow:
    /* Spill pinned state back to asq before calling C */
    and     w0, w23, #0x7FFF
    str     w0, [x21, #FT_ASQ_OFF_CA]
    lsr     w0, w23, #31
    str     w0, [x21, #FT_ASQ_OFF_INTR_LEVEL]
    str     w24, [x21, #FT_ASQ_OFF_NEXT_CA]
    str     w26, [x21, #FT_ASQ_OFF_TIM]
    str     w27, [x21, #FT_ASQ_OFF_SSR]
    str     w28, [x21, #FT_ASQ_OFF_SYNC_COUNTDOWN]

    /* Update sync_counter += 2 * (sync_cd_saved - sync_cd) */
    ldr     w0, [sp, #108]
    sub     w0, w0, w28
    cbz     w0, 1f
    ldr     w1, [x21, #FT_ASQ_OFF_SYNC_COUNTER]
    add     w1, w1, w0, lsl #1
    str     w1, [x21, #FT_ASQ_OFF_SYNC_COUNTER]
1:
    /* Update cycle_count += (k - k_synced) */
    ldr     w0, [sp, #104]
    sub     w0, w25, w0
    cbz     w0, 2f
    ldr     x1, [x21, #FT_ASQ_OFF_CYCLE_COUNT]
    add     x1, x1, w0, uxtw
    str     x1, [x21, #FT_ASQ_OFF_CYCLE_COUNT]
2:
    /* Call ft_asq_arm64_step_slow(card, pb, flags) */
    mov     x0, x19
    mov     x1, x20
    ldr     w2, [sp, #100]
    bl      ARM64_SYM(ft_asq_arm64_step_slow)
    cbz     w0, .Lasq_ret           /* 0 = exited with 0 cycles */
    add     w25, w25, #1            /* 1 or 2 = 1 cycle executed */
    cmp     w0, #1
    b.ne    .Lasq_ret               /* 2 = exit burst (state already flushed by C) */

    /* Reload pinned state from asq and continue burst */
    ldr     w23, [x21, #FT_ASQ_OFF_CA]
    and     w23, w23, #0x7FFF
    ldr     w6, [x21, #FT_ASQ_OFF_INTR_LEVEL]
    bfi     w23, w6, #31, #1
    ldr     w24, [x21, #FT_ASQ_OFF_NEXT_CA]
    ldr     w26, [x21, #FT_ASQ_OFF_TIM]
    ldr     w27, [x21, #FT_ASQ_OFF_SSR]
    ldr     w28, [x21, #FT_ASQ_OFF_SYNC_COUNTDOWN]
    str     w25, [sp, #104]         /* k_synced = k */
    str     w28, [sp, #108]         /* sync_cd_saved = sync_cd */
    b       .Lasq_loop

.Lasq_done:
    /* Flush pinned state back to asq */
    and     w0, w23, #0x7FFF
    str     w0, [x21, #FT_ASQ_OFF_CA]
    lsr     w0, w23, #31
    str     w0, [x21, #FT_ASQ_OFF_INTR_LEVEL]
    str     w24, [x21, #FT_ASQ_OFF_NEXT_CA]
    str     w26, [x21, #FT_ASQ_OFF_TIM]
    str     w27, [x21, #FT_ASQ_OFF_SSR]
    str     w28, [x21, #FT_ASQ_OFF_SYNC_COUNTDOWN]
    ubfx    w0, w27, #ASQ_SSR_B_BIT, #1
    strb    w0, [x21, #FT_ASQ_OFF_NEUT_NEXT]
    strb    w0, [x21, #FT_ASQ_OFF_DELAY_SLOT]

    ldr     w0, [sp, #108]
    sub     w0, w0, w28
    cbz     w0, 1f
    ldr     w1, [x21, #FT_ASQ_OFF_SYNC_COUNTER]
    add     w1, w1, w0, lsl #1
    str     w1, [x21, #FT_ASQ_OFF_SYNC_COUNTER]
1:
    ldr     w0, [sp, #104]
    sub     w0, w25, w0
    cbz     w0, .Lasq_ret
    ldr     x1, [x21, #FT_ASQ_OFF_CYCLE_COUNT]
    add     x1, x1, w0, uxtw
    str     x1, [x21, #FT_ASQ_OFF_CYCLE_COUNT]

.Lasq_ret:
    mov     w0, w25
    ARM64_EPILOGUE_GPRS_RET 32
ARM64_FUNC_END ft_asq_step_burst_arm64

/* ========================================================================== *
 * 2. ft_fpu_run_arm64                                                        *
 *                                                                            *
 * void ft_fpu_run_arm64(FtFpuArm64Ctx *ctx);                                 *
 *                                                                            *
 * Pure leaf ARMv8.0-A flowthrough hot-loop for TI TMS34082 FPU.              *
 * CRITICAL INVARIANT: Uses separate IEEE-754 scalar `fmul` + `fadd`/`fsub`   *
 * instructions — NEVER fuses into `fmadd`/`fmsub`/`fmla`!                    *
 *                                                                            *
 * Register pinning (pure leaf, x18 strictly untouched):                      *
 *   x19 = ctx                                                                *
 *   x20 = reg_hi                                                             *
 *   x21 = scratchpad                                                         *
 *   x22 = uop_cache                                                          *
 *   x23 = norm_mask                                                          *
 *   w24 = pc                                                                 *
 *   w25 = spent                                                              *
 *   w26 = cycles                                                             *
 *   x27 = bulk_dirty                                                         *
 *   w28 = st_lazy_u32                                                        *
 *   w14 = st_arith (caller-saved; pure leaf -> never clobbered!)             *
 *   w15 = st_lazy  (caller-saved; pure leaf -> never clobbered!)             *
 * ========================================================================== */

ARM64_FUNC_BEGIN ft_fpu_run_arm64
    ARM64_PROLOGUE_GPRS 0

    mov     x19, x0
    ldr     x20, [x19, #FT_FPU_CTX_OFF_REG_HI]
    ldr     x21, [x19, #FT_FPU_CTX_OFF_SCRATCHPAD]
    ldr     x27, [x19, #FT_FPU_CTX_OFF_BULK_DIRTY]
    ldr     x22, [x19, #FT_FPU_CTX_OFF_UOP_CACHE]
    ldr     x23, [x19, #FT_FPU_CTX_OFF_NORM_MASK]
    ldr     w24, [x19, #FT_FPU_CTX_OFF_PC]
    ldr     w25, [x19, #FT_FPU_CTX_OFF_SPENT]
    ldr     w26, [x19, #FT_FPU_CTX_OFF_CYCLES]
    ldr     w14, [x19, #FT_FPU_CTX_OFF_ST_ARITH]
    ldr     w28, [x19, #FT_FPU_CTX_OFF_ST_LAZY_U32]
    ldr     w15, [x19, #FT_FPU_CTX_OFF_ST_LAZY]

.Lfpu_loop:
    cmp     w25, w26
    b.hs    .Lfpu_exit

    /* Fetch w = scratchpad[pc & 0x7FFF] and uop = &uop_cache[pc & 0xFFF] */
    and     w0, w24, #0x7FFF
    ldr     w1, [x21, x0, lsl #2]   /* w1 = raw word w */
    and     w2, w24, #0xFFF
    add     x0, x22, x2, lsl #4     /* x0 = uop */
    ldr     w3, [x0, #FT_FPU_UOP_OFF_RAW]
    cmp     w3, w1
    b.ne    .Lfpu_exit              /* cache miss -> C decodes & executes */

    ldrb    w2, [x0, #FT_FPU_UOP_OFF_KIND]
    cmp     w2, #40
    b.hi    .Lfpu_exit
    ARM64_LOAD_LOCAL x3, .Lfpu_jt
    ldrsw   x4, [x3, x2, lsl #2]
    add     x3, x3, x4
    br      x3

/* ---- NOP / NOOP_PIPE ---- */
.Lfpu_nop:
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- F32_ADD (kind == 1) ---- */
.Lfpu_f32_add:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    lsr     x5, x23, x3
    lsr     x6, x23, x4
    and     x5, x5, x6
    tbz     x5, #0, .Lfpu_exit
    ldr     s0, [x20, x3, lsl #2]
    ldr     s1, [x20, x4, lsl #2]
    fadd    s0, s0, s1
    fmov    w5, s0
    b       .Lfpu_retire_alu_f32

/* ---- F32_SUB (kind == 2) ---- */
.Lfpu_f32_sub:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    lsr     x5, x23, x3
    lsr     x6, x23, x4
    and     x5, x5, x6
    tbz     x5, #0, .Lfpu_exit
    ldr     s0, [x20, x3, lsl #2]
    ldr     s1, [x20, x4, lsl #2]
    fsub    s0, s0, s1
    fmov    w5, s0
    b       .Lfpu_retire_alu_f32

/* ---- F32_SUBR (kind == 3) ---- */
.Lfpu_f32_subr:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    lsr     x5, x23, x3
    lsr     x6, x23, x4
    and     x5, x5, x6
    tbz     x5, #0, .Lfpu_exit
    ldr     s0, [x20, x3, lsl #2]
    ldr     s1, [x20, x4, lsl #2]
    fsub    s0, s1, s0
    fmov    w5, s0

.Lfpu_retire_alu_f32:
    /* Check fpu_u32_is_normal_or_zero(w5) */
    ubfx    w6, w5, #23, #8
    cbz     w6, 1f
    cmp     w6, #0xFF
    b.eq    .Lfpu_exit
    b       2f
1:
    tst     w5, #0x7FFFFFFF
    b.ne    .Lfpu_exit
2:
    ldrb    w7, [x0, #FT_FPU_UOP_OFF_RD]
    str     w5, [x20, #(FPU_REG_ALU_FB_IDX * 4)]
    str     w5, [x20, x7, lsl #2]
    mov     x8, #1
    lsl     x9, x8, x7
    orr     x23, x23, x9
    orr     x23, x23, #0x100000000  /* 1ULL << FPU_REG_ALU_FB_IDX (32) */
    mov     w15, #1
    mov     w28, w5
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- F32_CMP (kind == 4) ---- */
.Lfpu_f32_cmp:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    lsr     x5, x23, x3
    lsr     x6, x23, x4
    and     x5, x5, x6
    tbz     x5, #0, .Lfpu_exit
    ldr     s0, [x20, x3, lsl #2]
    ldr     s1, [x20, x4, lsl #2]
    fcmp    s0, s1
    mov     w15, #0
    b.mi    1f
    b.gt    2f
    mov     w14, #FPU_ST_Z_VAL
    b       3f
1:
    mov     w14, #(FPU_ST_N_OR_NXOROV & 0xFFFF)
    movk    w14, #(FPU_ST_N_OR_NXOROV >> 16), lsl #16
    b       3f
2:
    mov     w14, #FPU_ST_GT_VAL
3:
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- F32_MUL (kind == 5) ---- */
.Lfpu_f32_mul:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    lsr     x5, x23, x3
    lsr     x6, x23, x4
    and     x5, x5, x6
    tbz     x5, #0, .Lfpu_exit
    ldr     s0, [x20, x3, lsl #2]
    ldr     s1, [x20, x4, lsl #2]
    fmul    s0, s0, s1
    fmov    w5, s0
    ubfx    w6, w5, #23, #8
    cbz     w6, 1f
    cmp     w6, #0xFF
    b.eq    .Lfpu_exit
    b       2f
1:
    tst     w5, #0x7FFFFFFF
    b.ne    .Lfpu_exit
2:
    ldrb    w7, [x0, #FT_FPU_UOP_OFF_RD]
    str     w5, [x20, #(FPU_REG_MUL_FB_IDX * 4)]
    str     w5, [x20, x7, lsl #2]
    mov     x8, #1
    lsl     x9, x8, x7
    orr     x23, x23, x9
    orr     x23, x23, #0x200000000  /* 1ULL << FPU_REG_MUL_FB_IDX (33) */
    mov     w15, #1
    mov     w28, w5
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- F32_CHAIN (kind == 8): STRICTLY NON-FMA (separate fmul + fadd/fsub) ---- */
.Lfpu_f32_chain:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_SRC_B]
    ldrb    w5, [x0, #FT_FPU_UOP_OFF_SRC_C]
    ldrb    w6, [x0, #FT_FPU_UOP_OFF_SRC_D]
    lsr     x7, x23, x3
    lsr     x8, x23, x4
    and     x7, x7, x8
    lsr     x8, x23, x5
    and     x7, x7, x8
    lsr     x8, x23, x6
    and     x7, x7, x8
    tbz     x7, #0, .Lfpu_exit

    ldr     s0, [x20, x3, lsl #2]   /* ma */
    ldr     s1, [x20, x4, lsl #2]   /* mb */
    ldr     s2, [x20, x5, lsl #2]   /* aa */
    ldr     s3, [x20, x6, lsl #2]   /* ab */
    ldrb    w7, [x0, #FT_FPU_UOP_OFF_AUX]

    /* Multiplier side (separate IEEE fmul, never fused) */
    tbnz    w7, #4, 1f              /* (aux & 0x10) != 0 -> pass ma */
    fmul    s0, s0, s1
1:
    fmov    w8, s0                  /* umr */

    /* ALU side (separate IEEE fadd/fsub, never fused) */
    tbnz    w7, #5, .Lch_alu_hi
    and     w9, w7, #3
    cbz     w9, .Lch_add
    cmp     w9, #1
    b.eq    .Lch_sub
    cmp     w9, #2
    b.eq    .Lch_2ma
    fsub    s2, s3, s2              /* ab - aa */
    b       .Lch_alu_done
.Lch_add:
    fadd    s2, s2, s3              /* aa + ab */
    b       .Lch_alu_done
.Lch_sub:
    fsub    s2, s2, s3              /* aa - ab */
    b       .Lch_alu_done
.Lch_2ma:
    fmov    s4, #2.0
    fsub    s2, s4, s2              /* 2.0f - aa */
    b       .Lch_alu_done
.Lch_alu_hi:
    and     w9, w7, #3
    cmp     w9, #3
    b.ne    .Lch_alu_done
    fneg    s2, s2                  /* -aa */

.Lch_alu_done:
    fmov    w9, s2                  /* uar */
    tbz     w7, #2, 1f
    eor     w8, w8, #0x80000000     /* negate mul result */
1:
    tbz     w7, #3, 2f
    eor     w9, w9, #0x80000000     /* negate alu result */
2:
    /* Check normal-or-zero for both umr (w8) and uar (w9) */
    ubfx    w10, w8, #23, #8
    cbz     w10, 3f
    cmp     w10, #0xFF
    b.eq    .Lfpu_exit
    b       4f
3:
    tst     w8, #0x7FFFFFFF
    b.ne    .Lfpu_exit
4:
    ubfx    w10, w9, #23, #8
    cbz     w10, 5f
    cmp     w10, #0xFF
    b.eq    .Lfpu_exit
    b       6f
5:
    tst     w9, #0x7FFFFFFF
    b.ne    .Lfpu_exit
6:
    ldrb    w10, [x0, #FT_FPU_UOP_OFF_RD]
    str     w8, [x20, #(FPU_REG_MUL_FB_IDX * 4)]
    str     w9, [x20, #(FPU_REG_ALU_FB_IDX * 4)]
    tst     w7, #0x40
    csel    w11, w8, w9, ne         /* sel_u = (aux & 0x40) ? umr : uar */
    str     w11, [x20, x10, lsl #2]
    mov     x12, #1
    lsl     x12, x12, x10
    orr     x23, x23, x12
    orr     x23, x23, #0x300000000  /* (1ULL << 33) | (1ULL << 32) */
    mov     w15, #1
    mov     w28, w11
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- F32_MOVA (kind == 9) ---- */
.Lfpu_f32_mova:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_SRC_A]
    ldrb    w4, [x0, #FT_FPU_UOP_OFF_RD]
    ldrb    w5, [x0, #FT_FPU_UOP_OFF_FLAGS]
    ldr     w6, [x20, x3, lsl #2]
    cbz     w5, 1f
    and     w6, w6, #0x7FFFFFFF
1:
    str     w6, [x20, #(FPU_REG_ALU_FB_IDX * 4)]
    str     w6, [x20, x4, lsl #2]
    lsr     x7, x23, x3
    and     x7, x7, #1              /* is_n */
    mov     x8, #1
    lsl     x9, x8, x4
    orr     x9, x9, #0x100000000    /* 1ULL << FPU_REG_ALU_FB_IDX (32) */
    bic     x23, x23, x9
    lsl     x10, x7, x4
    orr     x23, x23, x10
    orr     x23, x23, x7, lsl #FPU_REG_ALU_FB_IDX
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- LD_DIR_SP1 (kind == 19) ---- */
.Lfpu_ld_dir_sp1:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_RD]
    ldrh    w4, [x0, #FT_FPU_UOP_OFF_EXTRA]
    and     w4, w4, #0x7FFF
    ldr     w5, [x21, x4, lsl #2]
    str     w5, [x20, x3, lsl #2]
    b       .Lfpu_ld_upd_norm

/* ---- LD_IND_SP1 (kind == 21) ---- */
.Lfpu_ld_ind_sp1:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_RD]
    ldr     w4, [x20, #(FPU_REG_MCADDR_IDX * 4)]
    and     w6, w4, #0x7FFF
    ldr     w5, [x21, x6, lsl #2]
    str     w5, [x20, x3, lsl #2]
    add     w4, w4, #1
    and     w4, w4, #0x1FFFF
    str     w4, [x20, #(FPU_REG_MCADDR_IDX * 4)]

.Lfpu_ld_upd_norm:
    /* Update norm_mask bit for reg w3 based on w5 */
    mov     x7, #1
    lsl     x7, x7, x3
    bic     x23, x23, x7
    ubfx    w6, w5, #23, #8
    cbz     w6, 1f
    cmp     w6, #0xFF
    b.eq    2f
    orr     x23, x23, x7
    b       2f
1:
    tst     w5, #0x7FFFFFFF
    b.ne    2f
    orr     x23, x23, x7
2:
    add     w24, w24, #1
    add     w25, w25, #2
    b       .Lfpu_loop

/* ---- ST_DIR_SP1 (kind == 24) ---- */
.Lfpu_st_dir_sp1:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_RD]
    ldrh    w4, [x0, #FT_FPU_UOP_OFF_EXTRA]
    and     w4, w4, #0x7FFF
    ldr     w5, [x20, x3, lsl #2]
    str     w5, [x21, x4, lsl #2]
    b       .Lfpu_st_mark_dirty

/* ---- ST_IND_SP1 (kind == 26) ---- */
.Lfpu_st_ind_sp1:
    ldrb    w3, [x0, #FT_FPU_UOP_OFF_RD]
    ldr     w6, [x20, #(FPU_REG_MCADDR_IDX * 4)]
    and     w4, w6, #0x7FFF
    ldr     w5, [x20, x3, lsl #2]
    str     w5, [x21, x4, lsl #2]
    add     w6, w6, #1
    and     w6, w6, #0x1FFFF
    str     w6, [x20, #(FPU_REG_MCADDR_IDX * 4)]

.Lfpu_st_mark_dirty:
    cbz     x27, 1f
    /* logical_page = 2048 + (w4 >> 10); bulk_dirty[page >> 6] |= 1ULL << (page & 63) */
    lsr     w6, w4, #10
    add     w6, w6, #FPU_PAGE_OFF_SPAD
    lsr     w7, w6, #6
    and     w8, w6, #63
    mov     x9, #1
    lsl     x9, x9, x8
    ldr     x10, [x27, x7, lsl #3]
    orr     x10, x10, x9
    str     x10, [x27, x7, lsl #3]
1:
    add     w24, w24, #1
    add     w25, w25, #2
    b       .Lfpu_loop

/* ---- BR_LOOP (kind == 32) ---- */
.Lfpu_br_loop:
    ldr     w3, [x20, #(FPU_REG_LOOPCT_IDX * 4)]
    sub     w4, w3, #1
    and     w4, w4, #0xFFFF
    bfi     w3, w4, #0, #16
    str     w3, [x20, #(FPU_REG_LOOPCT_IDX * 4)]
    cmp     w4, #0
    cset    w5, ne                  /* lct != 0 */
    ldrb    w6, [x0, #FT_FPU_UOP_OFF_FLAGS]
    and     w6, w6, #1
    cmp     w5, w6
    b.eq    1f                      /* not taken */
    ldrh    w24, [x0, #FT_FPU_UOP_OFF_IMM16]
    add     w25, w25, #1
    b       .Lfpu_loop
1:
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- LDLCT (kind == 37) ---- */
.Lfpu_ldlct:
    ldr     w3, [x20, #(FPU_REG_LOOPCT_IDX * 4)]
    ldrh    w4, [x0, #FT_FPU_UOP_OFF_IMM16]
    bfi     w3, w4, #0, #16
    str     w3, [x20, #(FPU_REG_LOOPCT_IDX * 4)]
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

/* ---- LDMCADDR (kind == 38) ---- */
.Lfpu_ldmcaddr:
    and     w3, w1, #0x1FFFF
    str     w3, [x20, #(FPU_REG_MCADDR_IDX * 4)]
    add     w24, w24, #1
    add     w25, w25, #1
    b       .Lfpu_loop

.Lfpu_exit:
    str     x23, [x19, #FT_FPU_CTX_OFF_NORM_MASK]
    str     w24, [x19, #FT_FPU_CTX_OFF_PC]
    str     w25, [x19, #FT_FPU_CTX_OFF_SPENT]
    str     w14, [x19, #FT_FPU_CTX_OFF_ST_ARITH]
    str     w28, [x19, #FT_FPU_CTX_OFF_ST_LAZY_U32]
    str     w15, [x19, #FT_FPU_CTX_OFF_ST_LAZY]
    ARM64_EPILOGUE_GPRS_RET 0
ARM64_FUNC_END ft_fpu_run_arm64

/* ========================================================================== *
 * 3. Read-Only Same-Section PC-Relative Jump Tables (Zero Relocations,       *
 *    Zero .data/.bss, Compatible with both ELF and Apple Mach-O ld64)        *
 * ========================================================================== */

    .text
    .p2align 2
.Llog_jt:
    .word .Llog_0 - .Llog_jt
    .word .Llog_1 - .Llog_jt
    .word .Llog_2 - .Llog_jt
    .word .Llog_3 - .Llog_jt
    .word .Llog_4 - .Llog_jt
    .word .Llog_5 - .Llog_jt
    .word .Llog_6 - .Llog_jt
    .word .Llog_7 - .Llog_jt
    .word .Llog_8 - .Llog_jt
    .word .Llog_9 - .Llog_jt
    .word .Llog_A - .Llog_jt
    .word .Llog_B - .Llog_jt
    .word .Llog_C - .Llog_jt
    .word .Llog_D - .Llog_jt
    .word .Llog_E - .Llog_jt
    .word .Llog_F - .Llog_jt

    .p2align 2
.Lfpu_jt:
    .word .Lfpu_nop        - .Lfpu_jt /*  0: NOP */
    .word .Lfpu_f32_add    - .Lfpu_jt /*  1: F32_ADD */
    .word .Lfpu_f32_sub    - .Lfpu_jt /*  2: F32_SUB */
    .word .Lfpu_f32_subr   - .Lfpu_jt /*  3: F32_SUBR */
    .word .Lfpu_f32_cmp    - .Lfpu_jt /*  4: F32_CMP */
    .word .Lfpu_f32_mul    - .Lfpu_jt /*  5: F32_MUL */
    .word .Lfpu_exit       - .Lfpu_jt /*  6: F32_ALU2_MOD */
    .word .Lfpu_exit       - .Lfpu_jt /*  7: F32_MUL_MOD */
    .word .Lfpu_f32_chain  - .Lfpu_jt /*  8: F32_CHAIN */
    .word .Lfpu_f32_mova   - .Lfpu_jt /*  9: F32_MOVA */
    .word .Lfpu_exit       - .Lfpu_jt /* 10: F32_PASS_NEG */
    .word .Lfpu_exit       - .Lfpu_jt /* 11: F64_ALU2 */
    .word .Lfpu_exit       - .Lfpu_jt /* 12: F64_MUL */
    .word .Lfpu_exit       - .Lfpu_jt /* 13: F64_CHAIN */
    .word .Lfpu_exit       - .Lfpu_jt /* 14: INT_ALU2 */
    .word .Lfpu_exit       - .Lfpu_jt /* 15: INT_ALU1 */
    .word .Lfpu_exit       - .Lfpu_jt /* 16: INT_MUL */
    .word .Lfpu_exit       - .Lfpu_jt /* 17: INT_CHAIN */
    .word .Lfpu_exit       - .Lfpu_jt /* 18: FPU_SLOW */
    .word .Lfpu_ld_dir_sp1 - .Lfpu_jt /* 19: LD_DIR_SP1 */
    .word .Lfpu_exit       - .Lfpu_jt /* 20: LD_DIR_SPN */
    .word .Lfpu_ld_ind_sp1 - .Lfpu_jt /* 21: LD_IND_SP1 */
    .word .Lfpu_exit       - .Lfpu_jt /* 22: LD_IND_SPN */
    .word .Lfpu_exit       - .Lfpu_jt /* 23: LD_SP_GEN */
    .word .Lfpu_st_dir_sp1 - .Lfpu_jt /* 24: ST_DIR_SP1 */
    .word .Lfpu_exit       - .Lfpu_jt /* 25: ST_DIR_SPN */
    .word .Lfpu_st_ind_sp1 - .Lfpu_jt /* 26: ST_IND_SP1 */
    .word .Lfpu_exit       - .Lfpu_jt /* 27: ST_IND_SPN */
    .word .Lfpu_exit       - .Lfpu_jt /* 28: ST_SP_GEN */
    .word .Lfpu_exit       - .Lfpu_jt /* 29: LD_DP */
    .word .Lfpu_exit       - .Lfpu_jt /* 30: ST_DP */
    .word .Lfpu_exit       - .Lfpu_jt /* 31: BR_ALWAYS */
    .word .Lfpu_br_loop    - .Lfpu_jt /* 32: BR_LOOP */
    .word .Lfpu_exit       - .Lfpu_jt /* 33: BR_COND */
    .word .Lfpu_exit       - .Lfpu_jt /* 34: RTS */
    .word .Lfpu_exit       - .Lfpu_jt /* 35: RTI */
    .word .Lfpu_exit       - .Lfpu_jt /* 36: MASK */
    .word .Lfpu_ldlct      - .Lfpu_jt /* 37: LDLCT */
    .word .Lfpu_ldmcaddr   - .Lfpu_jt /* 38: LDMCADDR */
    .word .Lfpu_exit       - .Lfpu_jt /* 39: MOVRR */
    .word .Lfpu_nop        - .Lfpu_jt /* 40: NOOP_PIPE */

#endif /* (__aarch64__ || _M_ARM64) && !IVORY_FORCE_PORTABLE */

ARM64_GNU_STACK
