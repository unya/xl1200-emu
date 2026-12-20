/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_arm64_loop.S — Generic ARMv8.0-A Assembly Hot Loop (ELF Linux/Android & Mach-O Apple Silicon)
 *
 * From-scratch ARMv8.0-A assembly implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h,ivory_asm_offsets.h}
 *   - emu/src/asm_abi_arm64.h
 *   - emu/src/cpu.c & emu/src/cpu_zen4_loop.S
 *
 * Universal AAPCS64 callee-saved GPR assignment (zero stack spills in hot loop):
 *   x19 : IvoryAsmLoopCtx *ctx
 *   x20 : IvoryCpu *cpu
 *   x21 : const IvoryDecodedSlot *ip
 *   x22 : const IvoryDecodedSlot *slots_base (DPAGE_SLOTS(dpage))
 *   x23 : uint64_t rem_budget
 *   x24 : write-through TOS IvoryWord (mirrored in cpu->stack_cache[sp & 127])
 *   w25 : sp_vma (uint32_t, zero-extended in x25)
 *   w26 : fp_vma (uint32_t, zero-extended in x26)
 *   x27 : .L_disp_tbl (512 x 32-bit signed offsets, 100% PIC, 0 runtime relocs)
 *   x28 : &cpu->stack_cache[0] (cpu + CPU_OFF_STACK_CACHE)
 *
 * Scratch GPRs (caller-saved):
 *   x0..x17 (ZERO FP/SIMD registers used; x18/w18 is STRICTLY NEVER TOUCHED!)
 */

#include "ivory_asm_offsets.h"
#include "asm_abi_arm64.h"

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * CONSTANT MATERIALIZATION & DISPATCH MACROS (Pure ARMv8.0-A)                *
 * ========================================================================== */

.macro MOV_WORD_NIL reg
    movz    \reg, #0x1200
    movk    \reg, #0xF804, lsl #16
    movk    \reg, #0x0014, lsl #32
.endm

.macro MOV_WORD_T reg
    movz    \reg, #0x1208
    movk    \reg, #0xF804, lsl #16
    movk    \reg, #0x0018, lsl #32
.endm

.macro MOV_PTR_DTP_MASK reg
    movz    \reg, #0xF8F7
    movk    \reg, #0xFFFF, lsl #16
    movk    \reg, #0xFFD4, lsl #32
.endm

/* Dispatch next slot at [x21] -> x2 holds 8-byte IvoryDecodedSlot, w0 = handler_id */
.macro DISPATCH_IP
    ldr     x2, [x21]
    uxth    w0, w2
    ldrsw   x1, [x27, x0, lsl #2]
    add     x1, x27, x1
    br      x1
.endm

/* Fast sequential dispatch: ip += slot.stride, budget--, dispatch */
.macro NEXT_STRIDE
    ldrsb   x1, [x21, #SLOT_OFF_STRIDE]
    add     x21, x21, x1, lsl #3
    subs    x23, x23, #1
    b.eq    .L_exit_budget
    DISPATCH_IP
.endm

/*
 * Verify new_sp = w25 + 1 fits in stack cache without spilling:
 *   (new_sp - stack_cache_lower_bound) < 112
 *   ((new_sp ^ stack_cache_overflow_limit) & 0x7C) != 0
 * On success: w3 = new_sp (zero-extended in x3).
 * On slow path: branches to .L_slow_trampoline untouched.
 * Clobbers: w3, w4, w5.
 */
.macro CHECK_PUSH_FAST
    add     w3, w25, #1
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w3, w4
    cmp     w4, #112
    b.hs    .L_slow_trampoline
    ldr     w5, [x20, #CPU_OFF_SC_OVERFLOW]
    eor     w5, w5, w3
    tst     w5, #0x7C
    b.eq    .L_slow_trampoline
.endm

/* Commit push of val_reg at new_sp = w3 (caller ran CHECK_PUSH_FAST) */
.macro COMMIT_PUSH val_reg
    mov     w25, w3
    and     w3, w3, #127
    mov     x24, \val_reg
    str     x24, [x28, x3, lsl #3]
.endm

/* Write x24 to stack_cache[w25 & 127] (caller verified w25 in stack cache) */
.macro WRITE_THROUGH_TOS
    and     w3, w25, #127
    str     x24, [x28, x3, lsl #3]
.endm

/* Unary commit: if w11 != 0 (SP-pop) replace TOS, else push */
.macro UNARY_COMMIT_AND_NEXT val_reg
    cbnz    w11, .L_uc_sp_\@
    CHECK_PUSH_FAST
    COMMIT_PUSH \val_reg
    NEXT_STRIDE
.L_uc_sp_\@:
    mov     x24, \val_reg
    WRITE_THROUGH_TOS
    NEXT_STRIDE
.endm

/*
 * Resolve Format-1 address operand (FP/LP/SP-idx; rejects IMM & SP|0 -> slow path).
 * Input:  w2 = 18-bit halfword (slot.imm).
 * Output: w0 = ea_vma (verified inside stack cache, zero-extended in x0).
 * Clobbers: w1, w4, w5.
 */
.macro RESOLVE_EA_IN_SC
    ubfx    w1, w2, #8, #2
    and     w4, w2, #0xFF
    cbz     w1, 1f
    cmp     w1, #1
    b.eq    2f
    cmp     w1, #2
    b.ne    .L_slow_trampoline
    cbz     w4, .L_slow_trampoline
    add     w0, w25, w4
    sub     w0, w0, #255
    b       3f
1:
    add     w0, w26, w4
    b       3f
2:
    ldr     w0, [x20, #CPU_OFF_LP]
    add     w0, w0, w4
3:
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w5, w0, w5
    cmp     w5, #128
    b.hs    .L_slow_trampoline
.endm

/*
 * Resolve Format-1 value operand (FP/LP/SP-idx/SP-pop/IMM).
 * Input:  w2 = 18-bit halfword (slot.imm).
 * Output: x10 = operand IvoryWord
 *         w11 = 1 if SP-pop (mode==2 && off==0), else 0
 * Never mutates w25 or stack_cache. Clobbers: x0, w1, w4, w5.
 */
.macro RESOLVE_VAL_OP signed_imm
    ubfx    w1, w2, #8, #2
    and     w4, w2, #0xFF
    mov     w11, #0
    cmp     w1, #3
    b.eq    4f
    cbz     w1, 1f
    cmp     w1, #1
    b.eq    2f
    /* mode == 2 (SP) */
    cbnz    w4, 3f
    /* SP-pop: verify cur_sp in stack cache, operand = x24 */
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w5, w25, w5
    cmp     w5, #128
    b.hs    .L_slow_trampoline
    mov     x10, x24
    mov     w11, #1
    b       5f
3:
    add     w0, w25, w4
    sub     w0, w0, #255
    b       6f
1:
    add     w0, w26, w4
    b       6f
2:
    ldr     w0, [x20, #CPU_OFF_LP]
    add     w0, w0, w4
6:
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w5, w0, w5
    cmp     w5, #128
    b.hs    .L_slow_trampoline
    and     w0, w0, #127
    ldr     x10, [x28, x0, lsl #3]
    b       5f
4:
.if \signed_imm
    sxtb    w0, w2                  /* signed 8-bit -> 32-bit two's complement, zero-ext in x0 */
.else
    mov     w0, w4                  /* unsigned 8-bit, zero-ext in x0 */
.endif
    mov     x10, x0
    movk    x10, #ASM_DTP_FIXNUM, lsl #32
5:
.endm

/*
 * Load binary operands (arg1 in x9, arg2 in x10) for binary popping op:
 *   Verifies cur_sp in stack cache, and (cur_sp - 1) in stack cache if SP-pop!
 */
.macro LOAD_BIN_ARGS signed_imm
    RESOLVE_VAL_OP \signed_imm
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w5, w25, w5
    cmp     w5, #128
    b.hs    .L_slow_trampoline
    cbnz    w11, 7f
    mov     x9, x24
    b       8f
7:
    cmp     w5, #1
    b.lo    .L_slow_trampoline
    sub     w0, w25, #1
    and     w0, w0, #127
    ldr     x9, [x28, x0, lsl #3]
8:
.endm

/* Common binary popping result commit */
.macro COMMIT_BIN_POP res_reg
    sub     w25, w25, w11
    mov     x24, \res_reg
    WRITE_THROUGH_TOS
.endm

/*
 * Fast Map-Cache (Zones 0..30) + Zone-31 RAM / Boot PROM non-forwarding IVORY_MEM_DATA_READ:
 *   Input:  w0 = vma (uint32_t, non-physical, zero-extended in x0)
 *   Output: x10 = 40-bit word (original CDR preserved), updates cpu->memory_data.
 *   Preserves: x3, x11, x12. Clobbers: x0, x1, x4, x5, x6, x7, x8.
 *   Bails to .L_slow_trampoline on watchpoints, stack-cache overlap, mc miss,
 *   out-of-range, transport trap hit, or DTP < 8 || LOGIC_VAR || GC_FORWARD.
 */
.macro READ_DATA_FAST
    ldr     x8, [x20, #CPU_OFF_MEM]
    cbz     x8, .L_slow_trampoline
    add     x1, x8, #(MEM_OFF_NUM_WATCHPOINTS >> 12), lsl #12
    ldr     w1, [x1, #(MEM_OFF_NUM_WATCHPOINTS & 0xFFF)]
    cbnz    w1, .L_slow_trampoline
    ldr     w1, [x20, #CPU_OFF_SC_LOWER]
    sub     w1, w0, w1
    cmp     w1, #128
    b.lo    .L_slow_trampoline
    lsr     w1, w0, #27
    cmp     w1, #31
    b.eq    .L_rd_z31_\@
    /* Zones 0..30: Map-Cache probe (24 bytes/entry = idx * 3 * 8) */
    lsr     w4, w0, #8              /* vpn */
    and     w5, w4, #1023
    add     x5, x5, x5, lsl #1      /* idx * 3 */
    add     x8, x8, #MEM_OFF_MAP_CACHE
    add     x8, x8, x5, lsl #3      /* mc = &mem->map_cache[idx] */
    ldrb    w1, [x8, #MC_OFF_VALID]
    cbz     w1, .L_slow_trampoline
    ldr     w1, [x8, #MC_OFF_VPN]
    cmp     w1, w4
    b.ne    .L_slow_trampoline
    ldr     x5, [x8, #MC_OFF_HOST_PAGE]
    cbz     x5, .L_slow_trampoline
    and     w0, w0, #0xFF
    ldr     x10, [x5, x0, lsl #3]
    and     x10, x10, #0xFFFFFFFFFF
    ubfx    x6, x10, #32, #6        /* dtp */
    cmp     w6, #8
    b.lo    .L_slow_trampoline
    cmp     w6, #ASM_DTP_LOGIC_VAR
    b.eq    .L_slow_trampoline
    cmp     w6, #ASM_DTP_GC_FORWARD
    b.eq    .L_slow_trampoline
    ldrb    w1, [x8, #MC_OFF_TRANSPORT_TRAP]
    cbz     w1, .L_rd_commit_\@
    MOV_PTR_DTP_MASK x7
    lsr     x7, x7, x6
    tbz     x7, #0, .L_rd_commit_\@
    lsr     w1, w10, #27            /* ptr zone (0..31) */
    cmp     w1, #31
    b.eq    .L_rd_commit_\@
    cbz     w1, .L_rd_eph_\@
    ldr     w4, [x20, #CPU_OFF_ZONE_OLDSPACE]
    lsr     w4, w4, w1
    tbnz    w4, #0, .L_slow_trampoline
    b       .L_rd_commit_\@
.L_rd_eph_\@:
    ldr     w4, [x20, #CPU_OFF_ZONE_OLDSPACE]
    tbnz    w4, #0, .L_slow_trampoline
    ubfx    w1, w10, #21, #5        /* level */
    ldr     w4, [x20, #CPU_OFF_EPH_OLDSPACE]
    lsr     w4, w4, w1
    and     w4, w4, #1
    ubfx    w5, w10, #26, #1        /* half */
    cmp     w4, w5
    b.eq    .L_slow_trampoline
    b       .L_rd_commit_\@
.L_rd_z31_\@:
    and     w0, w0, #0x07FFFFFF
    ldr     w1, [x8, #MEM_OFF_RAM_WORDS]
    cmp     w0, w1
    b.hs    .L_rd_prom_\@
    ldr     x5, [x8, #MEM_OFF_RAM]
    cbz     x5, .L_slow_trampoline
    ldr     x10, [x5, x0, lsl #3]
    b       .L_rd_z31_chk_\@
.L_rd_prom_\@:
    movz    w1, #0x07FE, lsl #16
    sub     w0, w0, w1
    cmp     w0, #0x40
    b.lo    .L_slow_trampoline
    ldr     w1, [x8, #MEM_OFF_BOOT_PROM_WORDS]
    cmp     w0, w1
    b.hs    .L_slow_trampoline
    ldr     x5, [x8, #MEM_OFF_BOOT_PROM]
    cbz     x5, .L_slow_trampoline
    ldr     x10, [x5, x0, lsl #3]
.L_rd_z31_chk_\@:
    and     x10, x10, #0xFFFFFFFFFF
    ubfx    x6, x10, #32, #6
    cmp     w6, #8
    b.lo    .L_slow_trampoline
    cmp     w6, #ASM_DTP_LOGIC_VAR
    b.eq    .L_slow_trampoline
    cmp     w6, #ASM_DTP_GC_FORWARD
    b.eq    .L_slow_trampoline
.L_rd_commit_\@:
    str     x10, [x20, #CPU_OFF_MEMORY_DATA]
.endm

/* ========================================================================== *
 * ENTRY POINT: IvoryStatus ivory_cpu_run_arm64_asm(IvoryAsmLoopCtx *ctx)     *
 * ========================================================================== */

ARM64_FUNC_BEGIN ivory_cpu_run_arm64_asm
    ARM64_PROLOGUE_GPRS 0

    mov     x19, x0                         /* ctx */
    ldr     x20, [x19, #CTX_OFF_CPU]        /* cpu */
    ldr     x21, [x19, #CTX_OFF_IP]         /* ip */
    ldr     x22, [x19, #CTX_OFF_SLOTS_BASE] /* slots_base */
    ldr     x23, [x19, #CTX_OFF_REM_BUDGET] /* rem_budget */

    ldr     w25, [x20, #CPU_OFF_SP]         /* sp_vma */
    ldr     w26, [x20, #CPU_OFF_FP]         /* fp_vma */
    ldr     x24, [x20, #CPU_OFF_SCRATCHPAD] /* write-through TOS */
    add     x28, x20, #CPU_OFF_STACK_CACHE  /* &cpu->stack_cache[0] */
    ARM64_LOAD_LOCAL x27, .L_disp_tbl       /* 512-entry relative dispatch table */

    cbz     x23, .L_exit_budget

    /* Initial dispatch */
    DISPATCH_IP

/* ========================================================================== *
 * HOT INLINED OPCODE HANDLERS                                                *
 * ========================================================================== */

    .p2align 4
.L_op_noop:
    NEXT_STRIDE

    .p2align 4
.L_fw_push_const:
    /* Fullword inline constant: CDR=0, DTP=slot.aux (bits 31:24), ptr=slot.imm (bits 63:32) */
    CHECK_PUSH_FAST
    ubfx    x0, x2, #24, #8         /* aux = DTP */
    lsr     x1, x2, #32             /* imm = 32-bit payload */
    orr     x0, x1, x0, lsl #32
    COMMIT_PUSH x0
    NEXT_STRIDE

    .p2align 4
.L_op_push:
    lsr     x2, x2, #32             /* w2 = 18-bit halfword */
    RESOLVE_VAL_OP 0                /* OP_PUSH uses UNSIGNED immediate */
    and     x10, x10, #0x3FFFFFFFFF /* clear CDR to IVORY_CDR_NEXT (0) */
    cbnz    w11, .L_op_push_sp_pop
    CHECK_PUSH_FAST
    COMMIT_PUSH x10
    NEXT_STRIDE
.L_op_push_sp_pop:
    mov     x24, x10
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_pop:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea (verified in stack cache) */
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    cmp     w4, #1                  /* ensure next_sp = cur_sp - 1 is also in stack cache */
    b.lo    .L_slow_trampoline
    sub     w25, w25, #1
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    /* Reload x24 from new TOS (handles ea == new_sp cleanly) */
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_movem:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea (verified in stack cache) */
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

/* --- Wave 3.2: Specialized Addressing-Mode PUSH/POP/MOVEM (272..282) --- */

    .p2align 4
.L_op_push_fp:
    ubfx    x0, x2, #32, #8
    add     w0, w26, w0
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    CHECK_PUSH_FAST
    and     w0, w0, #127
    ldr     x10, [x28, x0, lsl #3]
    and     x10, x10, #0x3FFFFFFFFF
    COMMIT_PUSH x10
    NEXT_STRIDE

    .p2align 4
.L_op_push_lp:
    ubfx    x0, x2, #32, #8
    ldr     w1, [x20, #CPU_OFF_LP]
    add     w0, w1, w0
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    CHECK_PUSH_FAST
    and     w0, w0, #127
    ldr     x10, [x28, x0, lsl #3]
    and     x10, x10, #0x3FFFFFFFFF
    COMMIT_PUSH x10
    NEXT_STRIDE

    .p2align 4
.L_op_push_sp_idx:
    ubfx    x0, x2, #32, #8
    add     w0, w25, w0
    sub     w0, w0, #255
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    CHECK_PUSH_FAST
    and     w0, w0, #127
    ldr     x10, [x28, x0, lsl #3]
    and     x10, x10, #0x3FFFFFFFFF
    COMMIT_PUSH x10
    NEXT_STRIDE

    .p2align 4
.L_op_push_imm:
    CHECK_PUSH_FAST
    ubfx    x0, x2, #32, #8
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_PUSH x0
    NEXT_STRIDE

    .p2align 4
.L_op_push_sp_pop_spec:
    sub     w4, w25, #1
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w4, w5
    cmp     w4, #111                /* ensures sp-1 >= sc_lower AND sp < sc_lower + 112 */
    b.hs    .L_slow_trampoline
    ldr     w5, [x20, #CPU_OFF_SC_OVERFLOW]
    eor     w5, w5, w25
    tst     w5, #0x7C
    b.eq    .L_slow_trampoline
    and     x24, x24, #0x3FFFFFFFFF
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_pop_fp:
    ubfx    x0, x2, #32, #8
    add     w0, w26, w0
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, #1
    sub     w4, w4, w5
    cmp     w4, #127
    b.hs    .L_slow_trampoline
    sub     w25, w25, #1
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_pop_lp:
    ubfx    x0, x2, #32, #8
    ldr     w1, [x20, #CPU_OFF_LP]
    add     w0, w1, w0
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, #1
    sub     w4, w4, w5
    cmp     w4, #127
    b.hs    .L_slow_trampoline
    sub     w25, w25, #1
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_pop_sp_idx:
    ubfx    x0, x2, #32, #8
    add     w0, w25, w0
    sub     w0, w0, #255
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, #1
    sub     w4, w4, w5
    cmp     w4, #127
    b.hs    .L_slow_trampoline
    sub     w25, w25, #1
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_movem_fp:
    ubfx    x0, x2, #32, #8
    add     w0, w26, w0
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_movem_lp:
    ubfx    x0, x2, #32, #8
    ldr     w1, [x20, #CPU_OFF_LP]
    add     w0, w1, w0
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_movem_sp_idx:
    ubfx    x0, x2, #32, #8
    add     w0, w25, w0
    sub     w0, w0, #255
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w0, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    sub     w4, w25, w5
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_push_address:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea (zero-extended in x0) */
    CHECK_PUSH_FAST                 /* w3 = new_sp */
    movk    x0, #ASM_DTP_LOCATIVE, lsl #32
    COMMIT_PUSH x0
    NEXT_STRIDE

    .p2align 4
.L_op_push_address_sp_rel:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 0                /* UNSIGNED imm; x10 = arg, w11 = is_sp_pop */
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    sub     w0, w25, w10
    sub     w0, w0, #1
    movk    x0, #ASM_DTP_LOCATIVE, lsl #32
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_set_sp_to_addr:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea (verified in stack cache) */
    mov     w25, w0
    and     w0, w0, #127
    ldr     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

    .p2align 4
.L_op_set_sp_to_addr_save_tos:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea (verified in stack cache) */
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    mov     w25, w0
    and     w0, w0, #127
    str     x24, [x28, x0, lsl #3]
    NEXT_STRIDE

/* --- Branches (Unconditional & 16 Conditional Variants 0060..0077) --- */

    .p2align 4
.L_op_branch:
    lsr     x2, x2, #32
    sbfx    w3, w2, #0, #10         /* signed 10-bit delta in w3 */
    sub     x0, x21, x22
    asr     x0, x0, #3              /* cur_slot in w0 */
    add     w0, w0, w3              /* next_slot in w0 */
    cmp     w0, #512
    b.hs    .L_branch_out_of_page
    add     x21, x22, x0, lsl #3
    subs    x23, x23, #1
    b.eq    .L_exit_budget
    tbnz    w3, #31, .L_check_back_irq
.L_dispatch_after_branch:
    DISPATCH_IP

.L_check_back_irq:
    ldr     w1, [x20, #CPU_OFF_CR]
    tbnz    w1, #22, .L_dispatch_after_branch   /* CR.call_started */
    tbnz    w1, #27, .L_exit_budget             /* CR.trace_pending */
    ldr     w1, [x20, #CPU_OFF_PREEMPT_REG]
    tbnz    w1, #0, .L_exit_budget
    ldr     x1, [x19, #CTX_OFF_IRQ_ACTIVE_PTR]
    ldr     w1, [x1]
    cbnz    w1, .L_exit_budget
    DISPATCH_IP

.L_branch_out_of_page:
    /* w0 = signed next_slot, w3 = signed delta; switch via L0 page cache without leaving ASM */
    sxtw    x1, w0
    ldr     w0, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     x0, x1, x0, lsl #1      /* target_hw_pc */
    and     w1, w0, #1              /* target_phase (0 or 1) */
    lsr     x0, x0, #1
    mov     w0, w0                  /* target_vma (zero-extended) */
    tbnz    w3, #31, .L_jump_target_pc_step_chk_irq
    b       .L_jump_target_pc_step

.macro DEF_BRANCH_COND op_name, branch_on_true, taken_pops, else_pops
    .p2align 4
.L_op_bc_\op_name:
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    ubfx    x1, x24, #32, #6
    cmp     w1, #ASM_DTP_NIL
.if \branch_on_true
    b.eq    .L_bc_nt_\op_name
.else
    b.ne    .L_bc_nt_\op_name
.endif
    lsr     x2, x2, #32
    sbfx    w3, w2, #0, #10         /* signed 10-bit delta in w3 */
    cbz     w3, .L_slow_trampoline  /* taken && delta==0 -> BRANCH_DOT_ERROR */
.if \taken_pops > 0
    cmp     w4, #\taken_pops
    b.lo    .L_slow_trampoline
    sub     w25, w25, #\taken_pops
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
.endif
    sub     x0, x21, x22
    asr     x0, x0, #3
    add     w0, w0, w3
    cmp     w0, #512
    b.hs    .L_branch_out_of_page
    add     x21, x22, x0, lsl #3
    subs    x23, x23, #1
    b.eq    .L_exit_budget
    tbnz    w3, #31, .L_check_back_irq
    DISPATCH_IP
.L_bc_nt_\op_name:
.if \else_pops > 0
    cmp     w4, #\else_pops
    b.lo    .L_slow_trampoline
    sub     w25, w25, #\else_pops
    and     w1, w25, #127
    ldr     x24, [x28, x1, lsl #3]
.endif
    NEXT_STRIDE
.endm

DEF_BRANCH_COND 0060, 1, 1, 1
DEF_BRANCH_COND 0061, 1, 1, 2
DEF_BRANCH_COND 0062, 1, 2, 1
DEF_BRANCH_COND 0063, 1, 2, 2
DEF_BRANCH_COND 0064, 1, 0, 0
DEF_BRANCH_COND 0065, 1, 0, 1
DEF_BRANCH_COND 0066, 1, 1, 0
DEF_BRANCH_COND 0067, 1, 1, 1
DEF_BRANCH_COND 0070, 0, 1, 1
DEF_BRANCH_COND 0071, 0, 1, 2
DEF_BRANCH_COND 0072, 0, 2, 1
DEF_BRANCH_COND 0073, 0, 2, 2
DEF_BRANCH_COND 0074, 0, 0, 0
DEF_BRANCH_COND 0075, 0, 0, 1
DEF_BRANCH_COND 0076, 0, 1, 0
DEF_BRANCH_COND 0077, 0, 1, 1

/* --- Fast Unary Predicates & Tag Ops --- */

    .p2align 4
.L_op_zerop:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w10, #0
    csel    x0, x1, x0, eq
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_minusp:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w10, #0
    csel    x0, x1, x0, lt
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_plusp:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w10, #0
    csel    x0, x1, x0, gt
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_endp:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_NIL
    b.eq    .L_endp_true
    cmp     w0, #ASM_DTP_LIST
    b.eq    .L_endp_false
    cmp     w0, #ASM_DTP_LIST_INSTANCE
    b.ne    .L_slow_trampoline
.L_endp_false:
    MOV_WORD_NIL x0
    UNARY_COMMIT_AND_NEXT x0
.L_endp_true:
    MOV_WORD_T   x0
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_tag:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1
    ubfx    x0, x10, #32, #8        /* 8-bit tag (CDR + DTP) */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_type_member:
    /* w0 = opcode 0040..0047 (bit 2 = no_pop), x2 = slot */
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    lsr     x2, x2, #32             /* w2 = 18-bit halfword */
    and     w5, w0, #3
    ubfx    w6, w2, #8, #2
    orr     w5, w6, w5, lsl #2      /* field = 0..15 */
    lsl     w5, w5, #2              /* bit_base = field * 4 (0..60) */
    and     w6, w2, #0xFF           /* mask = imm10 & 0xFF */

    ubfx    x1, x24, #32, #6        /* dtp = 0..63 */
    sub     w1, w1, w5
    and     w1, w1, #0x3F           /* (dtp - bit_base) & 63 */
    MOV_WORD_NIL x10
    cmp     w1, #8
    b.hs    .L_tm_done
    lsr     w6, w6, w1
    tbz     w6, #0, .L_tm_done
    MOV_WORD_T   x10
.L_tm_done:
    tbnz    w0, #2, .L_tm_no_pop
    mov     x24, x10
    WRITE_THROUGH_TOS
    NEXT_STRIDE
.L_tm_no_pop:
    CHECK_PUSH_FAST
    COMMIT_PUSH x10
    NEXT_STRIDE

/* --- Fast Binary Predicates (EQ, EQL, LESSP, GREATERP, EQUAL_NUMBER) --- */

    .p2align 4
.L_op_eq:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    eor     x0, x9, x10
    MOV_WORD_NIL x1
    MOV_WORD_T   x4
    tst     x0, #0x3FFFFFFFFF       /* ignore CDR<39:38> & pad<63:40> */
    csel    x0, x4, x1, eq
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_eq_no_pop:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    eor     x0, x9, x10
    MOV_WORD_NIL x1
    MOV_WORD_T   x4
    tst     x0, #0x3FFFFFFFFF
    csel    x0, x4, x1, eq
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_eql:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    ubfx    x1, x10, #32, #6
    cmp     w0, w1
    b.ne    .L_eql_false
    cmp     w9, w10
    b.eq    .L_eql_true
    sub     w0, w0, #ASM_DTP_DOUBLE_FLOAT
    cmp     w0, #4                  /* DOUBLE_FLOAT(11)..SPARE_NUMBER(15) -> C */
    b.ls    .L_slow_trampoline
.L_eql_false:
    MOV_WORD_NIL x0
    COMMIT_BIN_POP x0
    NEXT_STRIDE
.L_eql_true:
    MOV_WORD_T   x0
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_eql_no_pop:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    ubfx    x1, x10, #32, #6
    cmp     w0, w1
    b.ne    .L_eqlnp_false
    cmp     w9, w10
    b.eq    .L_eqlnp_true
    sub     w0, w0, #ASM_DTP_DOUBLE_FLOAT
    cmp     w0, #4
    b.ls    .L_slow_trampoline
.L_eqlnp_false:
    MOV_WORD_NIL x0
    UNARY_COMMIT_AND_NEXT x0
.L_eqlnp_true:
    MOV_WORD_T   x0
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_lessp:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, lt
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_lessp_no_pop:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, lt
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_greaterp:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, gt
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_greaterp_no_pop:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, gt
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_equal_number:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, eq
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_equal_number_no_pop:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    MOV_WORD_NIL x0
    MOV_WORD_T   x1
    cmp     w9, w10
    csel    x0, x1, x0, eq
    UNARY_COMMIT_AND_NEXT x0

/* --- Fast Fixnum Arithmetic, Bitwise, Bitfields & Pointer Ops --- */

    .p2align 4
.L_op_add:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 0                 /* OP_ADD uses UNSIGNED imm */
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    adds    w0, w9, w10
    b.vs    .L_slow_trampoline      /* signed 32-bit overflow -> C arith trap */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_sub:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 0                 /* OP_SUB uses UNSIGNED imm */
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    subs    w0, w9, w10
    b.vs    .L_slow_trampoline      /* signed 32-bit overflow -> C arith trap */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_32bit_plus:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 0
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    add     w0, w9, w10             /* modular 32-bit wrap */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_32bit_diff:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 0
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    sub     w0, w9, w10             /* modular 32-bit wrap */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_logand:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    and     w0, w9, w10
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_logxor:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    eor     w0, w9, w10
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_logior:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    ubfx    x0, x9, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    orr     w0, w9, w10
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_increment:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea */
    and     w1, w0, #127
    ldr     x9, [x28, x1, lsl #3]
    ubfx    x4, x9, #32, #6
    cmp     w4, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    adds    w4, w9, #1
    b.vs    .L_slow_trampoline      /* INT32_MAX overflow -> C trap */
    bfi     x9, x4, #0, #32         /* preserve existing CDR+DTP high 32 bits */
    str     x9, [x28, x1, lsl #3]
    cmp     w0, w25
    b.ne    1f
    mov     x24, x9
1:
    NEXT_STRIDE

    .p2align 4
.L_op_decrement:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea */
    and     w1, w0, #127
    ldr     x9, [x28, x1, lsl #3]
    ubfx    x4, x9, #32, #6
    cmp     w4, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    subs    w4, w9, #1
    b.vs    .L_slow_trampoline      /* INT32_MIN overflow -> C trap */
    bfi     x9, x4, #0, #32
    str     x9, [x28, x1, lsl #3]
    cmp     w0, w25
    b.ne    1f
    mov     x24, x9
1:
    NEXT_STRIDE

    .p2align 4
.L_op_pointer_increment:
    lsr     x2, x2, #32
    RESOLVE_EA_IN_SC                /* w0 = ea */
    and     w1, w0, #127
    ldr     x9, [x28, x1, lsl #3]
    add     w4, w9, #1              /* 32-bit wrapped ptr + 1 */
    bfi     x9, x4, #0, #32
    str     x9, [x28, x1, lsl #3]
    cmp     w0, w25
    b.ne    1f
    mov     x24, x9
1:
    NEXT_STRIDE

    .p2align 4
.L_op_ldb:
    ldr     w4, [x20, #CPU_OFF_SC_LOWER]
    sub     w4, w25, w4
    cmp     w4, #128
    b.hs    .L_slow_trampoline
    ubfx    x0, x24, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    lsr     x2, x2, #32             /* w2 = 18-bit halfword */
    and     w1, w2, #31             /* rot = imm10 & 31 */
    neg     w1, w1                  /* (-rot) & 31 for ROR == ROTL(rot) */
    ror     w0, w24, w1             /* rotl32(payload, rot) */
    ubfx    w3, w2, #5, #5          /* size - 1 (0..31) */
    mov     w4, #31
    sub     w3, w4, w3              /* 32 - size (0..31) */
    mvn     w4, wzr
    lsr     w4, w4, w3              /* mask of low 'size' bits (1..32) */
    and     w0, w0, w4              /* zero-extended into x0 */
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    mov     x24, x0
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_set_tag:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 0                 /* OP_SET_TAG uses UNSIGNED imm */
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_FIXNUM
    b.ne    .L_slow_trampoline
    and     x1, x10, #0xFF          /* full 8-bit tag (CDR+DTP) */
    mov     w0, w9                  /* zero-extend low 32 bits of arg1 */
    orr     x0, x0, x1, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_pointer_plus:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1                 /* OP_POINTER_PLUS uses SIGNED imm */
    add     w0, w9, w10             /* 32-bit wrapped sum (zero-extended in x0) */
    and     x9, x9, #0x0000003F00000000 /* keep arg1 DTP, clear CDR to 0 */
    orr     x0, x0, x9
    COMMIT_BIN_POP x0
    NEXT_STRIDE

    .p2align 4
.L_op_pointer_diff:
    lsr     x2, x2, #32
    LOAD_BIN_ARGS 1
    sub     w0, w9, w10
    movk    x0, #ASM_DTP_FIXNUM, lsl #32
    COMMIT_BIN_POP x0
    NEXT_STRIDE

/* --- Fast List Ops (CAR, CDR) --- */

    .p2align 4
.L_op_car:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1                /* arg in x10, is_sp_pop in w11 */
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_NIL
    b.eq    1f
    cmp     w0, #ASM_DTP_LIST
    b.eq    2f
    cmp     w0, #ASM_DTP_LOCATIVE
    b.ne    .L_slow_trampoline
2:
    mov     w0, w10
    READ_DATA_FAST                  /* x10 = car word, memory_data updated */
    and     x0, x10, #0x3FFFFFFFFF
    UNARY_COMMIT_AND_NEXT x0
1:
    MOV_WORD_NIL x0
    UNARY_COMMIT_AND_NEXT x0

    .p2align 4
.L_op_cdr:
    lsr     x2, x2, #32
    RESOLVE_VAL_OP 1                /* arg in x10, is_sp_pop in w11 */
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_NIL
    b.eq    1f
    cmp     w0, #ASM_DTP_LOCATIVE
    b.eq    2f
    cmp     w0, #ASM_DTP_LIST
    b.ne    .L_slow_trampoline
    /* DTP_LIST: save cell_vma in w12 (preserved by READ_DATA_FAST), read cell */
    mov     w12, w10
    mov     w0, w12
    READ_DATA_FAST                  /* x10 = cell (CDR preserved in <39:38>) */
    ubfx    x0, x10, #38, #2        /* cdr_code */
    cbz     w0, 3f                  /* IVORY_CDR_NEXT -> (DTP_LIST, vma + 1) */
    cmp     w0, #1
    b.eq    1f                      /* IVORY_CDR_NIL -> NIL */
    cmp     w0, #2
    b.ne    .L_slow_trampoline      /* IVORY_CDR_JUMP -> BAD_CDR_CODE trap */
    add     w0, w12, #1
    READ_DATA_FAST
    and     x0, x10, #0x3FFFFFFFFF
    UNARY_COMMIT_AND_NEXT x0
3:
    add     w0, w12, #1             /* zero-extended vma + 1 */
    movk    x0, #ASM_DTP_LIST, lsl #32
    UNARY_COMMIT_AND_NEXT x0
2:
    mov     w0, w10
    READ_DATA_FAST
    and     x0, x10, #0x3FFFFFFFFF
    UNARY_COMMIT_AND_NEXT x0
1:
    MOV_WORD_NIL x0
    UNARY_COMMIT_AND_NEXT x0

/* --- Fullword EVCP & Call Starters, FINISH-CALL-N, ENTRY, RETURN-SINGLE --- */

    .p2align 4
.L_fw_push_evcp:
    CHECK_PUSH_FAST                 /* w3 = new_sp (preserved by READ_DATA_FAST) */
    lsr     x0, x2, #32             /* w0 = target_vma */
    READ_DATA_FAST                  /* x10 = word, memory_data updated */
    and     x10, x10, #0x3FFFFFFFFF
    COMMIT_PUSH x10
    NEXT_STRIDE

    .p2align 4
.L_fw_call_even:
    lsr     x10, x2, #32
    movk    x10, #ASM_DTP_EVEN_PC, lsl #32
    b       .L_fw_call_commit

    .p2align 4
.L_fw_call_odd:
    lsr     x10, x2, #32
    movk    x10, #ASM_DTP_ODD_PC, lsl #32
    b       .L_fw_call_commit

    .p2align 4
.L_fw_call_indirect:
    lsr     x0, x2, #32             /* target_vma */
    READ_DATA_FAST                  /* x10 = callable */
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_COMPILED_FN
    b.eq    .L_fw_call_make_even
    cmp     w0, #ASM_DTP_EVEN_PC
    b.eq    .L_fw_call_clear_cdr
    cmp     w0, #ASM_DTP_ODD_PC
    b.eq    .L_fw_call_clear_cdr
    cmp     w0, #ASM_DTP_SYMBOL
    b.ne    .L_slow_trampoline
    /* Symbol function cell at symbol_vma + 2 */
    add     w0, w10, #2
    READ_DATA_FAST
    ubfx    x0, x10, #32, #6
    cmp     w0, #ASM_DTP_COMPILED_FN
    b.eq    .L_fw_call_make_even
    cmp     w0, #ASM_DTP_EVEN_PC
    b.eq    .L_fw_call_clear_cdr
    cmp     w0, #ASM_DTP_ODD_PC
    b.ne    .L_slow_trampoline
.L_fw_call_clear_cdr:
    and     x10, x10, #0x3FFFFFFFFF
    b       .L_fw_call_commit
.L_fw_call_make_even:
    mov     w10, w10
    movk    x10, #ASM_DTP_EVEN_PC, lsl #32
.L_fw_call_commit:
    /* Verify 2-word push (sp+1, sp+2) fits in stack cache without spilling */
    add     w3, w25, #1             /* sp1 */
    add     w4, w25, #2             /* sp2 */
    ldr     w5, [x20, #CPU_OFF_SC_LOWER]
    sub     w5, w4, w5
    cmp     w5, #112
    b.hs    .L_slow_trampoline
    ldr     w6, [x20, #CPU_OFF_SC_OVERFLOW]
    eor     w5, w3, w6
    tst     w5, #0x7C
    b.eq    .L_slow_trampoline
    eor     w5, w4, w6
    tst     w5, #0x7C
    b.eq    .L_slow_trampoline

    /* saved_cont = (continuation & NO_CDR) | CDR_JUMP */
    ldr     x0, [x20, #CPU_OFF_CONT]
    and     x0, x0, #0x3FFFFFFFFF
    orr     x0, x0, #0x000000C000000000
    and     w3, w3, #127
    str     x0, [x28, x3, lsl #3]

    /* saved_cr = CDR_JUMP | DTP_FIXNUM | cr.raw */
    ldr     w0, [x20, #CPU_OFF_CR]
    movk    x0, #(0x00C0 | ASM_DTP_FIXNUM), lsl #32
    mov     w25, w4
    and     w4, w4, #127
    mov     x24, x0
    str     x24, [x28, x4, lsl #3]

    /* cr.call_started = 1 (bit 22), cr.extra_argument = 0 (bit 8) */
    ldr     w1, [x20, #CPU_OFF_CR]
    and     w1, w1, #0xFFFFFEFF
    orr     w1, w1, #0x00400000
    str     w1, [x20, #CPU_OFF_CR]
    str     x10, [x20, #CPU_OFF_CONT]
    NEXT_STRIDE

    .p2align 4
.L_op_finish_call_n:
    /* OP_FINISH_CALL_N (0134): imm8 = n_args + 1, bits<9:8> = value_disposition */
    lsr     x2, x2, #32
    and     w4, w2, #0xFF           /* imm8 */
    cbz     w4, .L_slow_trampoline  /* imm8 == 0 -> I_STAGE_ERROR trap */
    sub     w4, w4, #1              /* n_args */
    ubfx    w5, w2, #8, #2          /* disp */

    ldr     w6, [x20, #CPU_OFF_CR]
    tst     w6, #0x38000000         /* call_trace | instr_trace | trace_pending -> C */
    b.ne    .L_slow_trampoline

    /* Pre-check control stack overflow BEFORE mutating state */
    lsr     w0, w6, #30             /* trap_mode */
    cmp     w0, #2
    b.hs    1f                      /* IO/FEP mode: no stack overflow trap */
    cbnz    w0, 2f
    ldr     w1, [x20, #(CPU_OFF_SCRATCHPAD + 32)] /* CONTROL_STACK_LIMIT */
    cbz     w1, 1f
    cmp     w25, w1
    b.hi    .L_slow_trampoline
    b       1f
2:
    ldr     w1, [x20, #(CPU_OFF_SCRATCHPAD + 40)] /* CONTROL_STACK_EXTRA_LIMIT */
    cbz     w1, 1f
    cmp     w25, w1
    b.hi    .L_slow_trampoline
1:
    /* Validate callee_pc = cpu->continuation */
    ldr     x10, [x20, #CPU_OFF_CONT]
    ubfx    x0, x10, #32, #6
    mov     w7, #0                  /* callee_phase = 0 (EVEN) */
    cmp     w0, #ASM_DTP_COMPILED_FN
    b.eq    3f
    cmp     w0, #ASM_DTP_EVEN_PC
    b.eq    3f
    cmp     w0, #ASM_DTP_ODD_PC
    b.ne    .L_slow_trampoline
    mov     w7, #1                  /* callee_phase = 1 (ODD) */
3:
    /* Compute caller return PC = current_slot + slot.stride -> cpu->continuation */
    ldrsb   x1, [x21, #SLOT_OFF_STRIDE]
    sub     x0, x21, x22
    asr     x0, x0, #3
    add     x0, x0, x1              /* signed next_slot (-1..514) */
    ldr     w1, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     x0, x0, x1, lsl #1      /* ret_hw_pc */
    and     w1, w0, #1
    add     w1, w1, #ASM_DTP_EVEN_PC
    lsr     x0, x0, #1
    mov     w0, w0                  /* ret_vma */
    orr     x0, x0, x1, lsl #32
    str     x0, [x20, #CPU_OFF_CONT]

    /* Commit new_fp, new_lp, new_cr */
    ubfx    w1, w6, #8, #1          /* extra_argument */
    sub     w0, w25, w4
    sub     w0, w0, w1
    sub     w0, w0, #1              /* new_fp */
    add     w2, w25, #1             /* new_lp (zero-extended in x2) */
    sub     w1, w0, w26
    and     w1, w1, #0xFF           /* caller_frame_size */
    sub     w3, w2, w0
    and     w3, w3, #0xFF           /* argument_size */
    /* Preserve cr bits <31:27> and <21:20> (0xF8300000); clear call_started(22), apply(17), extra(8) */
    movz    w8, #0xF830, lsl #16
    and     w6, w6, w8
    orr     w6, w6, w5, lsl #18
    orr     w6, w6, w1, lsl #9
    orr     w6, w6, w3
    str     w6, [x20, #CPU_OFF_CR]
    mov     w26, w0                 /* FP = new_fp */
    movk    x2, #ASM_DTP_LOCATIVE, lsl #32
    str     x2, [x20, #CPU_OFF_LP]

    /* Jump to callee_pc (w10, phase w7), checking async IRQs (call_started 1->0) */
    mov     w0, w10
    mov     w1, w7
    b       .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_entry_common:
    /* Fast path for OP_ENTRY_REST_ACCEPTED (0176) & OP_ENTRY_REST_NOT_ACCEPTED (0177) */
    ldr     w1, [x20, #CPU_OFF_CR]
    tbnz    w1, #17, .L_slow_trampoline /* cr.apply != 0 -> C */
    and     w1, w1, #0xFF           /* nargs_biased */
    ubfx    x4, x2, #24, #8         /* pre-paired max_biased (slot.aux) */
    ubfx    x3, x2, #32, #8         /* min_biased */
    cmp     w1, w3
    b.lo    .L_slow_trampoline      /* TOO_FEW_ARGUMENTS */
    cmp     w1, w4
    b.hi    .L_slow_trampoline      /* TOO_MANY_ARGUMENTS or rest-list push */

    sub     w1, w1, w3
    add     w1, w1, #1              /* word_delta >= 1 */
    lsl     w1, w1, #1              /* slot_delta = word_delta * 2 */
    sub     x0, x21, x22
    asr     x0, x0, #3              /* entry_slot (0..510) */
    add     w0, w0, w1              /* next_slot */
    cmp     w0, #512
    b.hs    1f
    add     x21, x22, x0, lsl #3
    subs    x23, x23, #1
    b.eq    .L_exit_budget
    DISPATCH_IP
1:
    lsr     w0, w0, #1
    ldr     w1, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     w0, w0, w1
    mov     w1, #0                  /* DTP_EVEN_PC */
    b       .L_jump_target_pc_step

    .p2align 4
.L_op_return_single:
    /* Fast path for OP_RETURN_SINGLE (0115): TOS / scratchpad; EFFECT/VALUE/MULTIPLE in-cache */
    lsr     x2, x2, #32
    and     w0, w2, #0x3FF          /* reg_no */
    cmp     w0, #ASM_REG_TOS
    b.eq    .L_rs_tos
    b.lo    .L_slow_trampoline
    cmp     w0, #01077
    b.hi    .L_slow_trampoline
    sub     w0, w0, #01000
    add     x1, x20, #CPU_OFF_SCRATCHPAD
    ldr     x10, [x1, x0, lsl #3]
    and     x10, x10, #0x3FFFFFFFFF
    b       .L_rs_got_val
.L_rs_tos:
    ldr     w1, [x20, #CPU_OFF_SC_LOWER]
    sub     w1, w25, w1
    cmp     w1, #128
    b.hs    .L_slow_trampoline
    and     x10, x24, #0x3FFFFFFFFF
.L_rs_got_val:
    ldr     w6, [x20, #CPU_OFF_CR]
    tst     w6, #0x07000000         /* cleanup_catch | cleanup_bindings | trap_on_exit */
    b.ne    .L_slow_trampoline
    ubfx    w5, w6, #18, #2         /* disp */
    cmp     w5, #2                  /* DISP_RETURN (tail-return) -> C */
    b.eq    .L_slow_trampoline

    /* Validate next_pc = cpu->continuation is EVEN_PC or ODD_PC */
    ldr     x11, [x20, #CPU_OFF_CONT]
    ubfx    x0, x11, #32, #6
    sub     w0, w0, #ASM_DTP_EVEN_PC
    cmp     w0, #1
    b.hi    .L_slow_trampoline
    mov     w7, w0                  /* next_phase (0 or 1) */

    /* Pre-check stack cache bounds for caller frame & return value push(es) */
    ubfx    w1, w6, #9, #8          /* caller_frame_size */
    sub     w8, w26, w1             /* new_fp */
    ldr     w1, [x20, #CPU_OFF_SC_LOWER]
    cmp     w8, w1
    b.lo    .L_slow_trampoline      /* stack cache underflow -> C refill */
    sub     w4, w26, w1             /* fp_vma - sc_lower */
    cmp     w4, #127                /* ensures fp_vma & fp_vma+1 both < 128 */
    b.hs    .L_slow_trampoline

    cbz     w5, .L_rs_chk_eff
    cmp     w5, #1
    b.eq    .L_rs_chk_val
    /* MULTIPLE (3): pushes at fp_vma and fp_vma+1 */
    cmp     w4, #111
    b.hs    .L_slow_trampoline
    ldr     w2, [x20, #CPU_OFF_SC_OVERFLOW]
    eor     w0, w26, w2
    tst     w0, #0x7C
    b.eq    .L_slow_trampoline
    add     w0, w26, #1
    eor     w0, w0, w2
    tst     w0, #0x7C
    b.eq    .L_slow_trampoline
    b       .L_rs_read_fp
.L_rs_chk_eff:
    sub     w0, w26, #1
    sub     w0, w0, w1
    cmp     w0, #128
    b.hs    .L_slow_trampoline
    b       .L_rs_read_fp
.L_rs_chk_val:
    cmp     w4, #112
    b.hs    .L_slow_trampoline
    ldr     w2, [x20, #CPU_OFF_SC_OVERFLOW]
    eor     w0, w26, w2
    tst     w0, #0x7C
    b.eq    .L_slow_trampoline
.L_rs_read_fp:
    and     w0, w26, #127
    ldr     x2, [x28, x0, lsl #3]   /* fp0 = saved continuation */
    add     w0, w26, #1
    and     w0, w0, #127
    ldr     x3, [x28, x0, lsl #3]   /* fp1 = saved CR */
    tst     w3, #0x38000000         /* restored CR has trace bits -> C */
    b.ne    .L_slow_trampoline

    /* Commit caller frame */
    and     x2, x2, #0x3FFFFFFFFF
    str     x2, [x20, #CPU_OFF_CONT]
    str     w3, [x20, #CPU_OFF_CR]
    and     w3, w3, #0xFF           /* caller cr.argument_size */
    add     w3, w8, w3              /* new_lp (zero-extended in x3) */
    movk    x3, #ASM_DTP_LOCATIVE, lsl #32
    str     x3, [x20, #CPU_OFF_LP]

    cbz     w5, .L_rs_do_eff
    cmp     w5, #1
    b.eq    .L_rs_do_val
    /* MULTIPLE (3): write ret_val at fp_vma, fixnum(1) at fp_vma+1 */
    and     w0, w26, #127
    str     x10, [x28, x0, lsl #3]
    add     w25, w26, #1
    mov     w26, w8
    movz    x24, #1
    movk    x24, #ASM_DTP_FIXNUM, lsl #32
    and     w0, w25, #127
    str     x24, [x28, x0, lsl #3]
    mov     w0, w11
    mov     w1, w7
    b       .L_jump_target_pc_step_chk_irq
.L_rs_do_eff:
    sub     w25, w26, #1
    mov     w26, w8
    and     w0, w25, #127
    ldr     x24, [x28, x0, lsl #3]
    mov     w0, w11
    mov     w1, w7
    b       .L_jump_target_pc_step_chk_irq
.L_rs_do_val:
    mov     w25, w26
    mov     w26, w8
    mov     x24, x10
    and     w0, w25, #127
    str     x24, [x28, x0, lsl #3]
    mov     w0, w11
    mov     w1, w7
    b       .L_jump_target_pc_step_chk_irq

/* ========================================================================== *
 * IN-ASM 512-ENTRY L0 DECODED PAGE SWITCHER (eliminates cross-page C exits)  *
 * ========================================================================== */

    .p2align 4
.L_jump_target_pc_step_chk_irq:
    /* Input: w0 = target_vma, w1 = target_phase (0 or 1) */
    subs    x23, x23, #1
    b.eq    .L_l0_miss_budget
    ldr     w4, [x20, #CPU_OFF_CR]
    tbnz    w4, #22, .L_switch_page_or_dispatch /* CR.call_started */
    tst     w4, #0x38000000         /* trace_pending | call_trace | instr_trace */
    b.ne    .L_l0_miss_branch
    ldr     w4, [x20, #CPU_OFF_PREEMPT_REG]
    tbnz    w4, #0, .L_l0_miss_branch
    ldr     x4, [x19, #CTX_OFF_IRQ_ACTIVE_PTR]
    ldr     w4, [x4]
    cbnz    w4, .L_l0_miss_branch
    b       .L_switch_page_or_dispatch

    .p2align 4
.L_jump_target_pc_step:
    subs    x23, x23, #1
    b.eq    .L_l0_miss_budget

.L_switch_page_or_dispatch:
    /* Input: w0 = target_vma, w1 = target_phase (0 or 1); budget already updated */
    and     w4, w0, #0xFFFFFF00
    ldr     w5, [x19, #CTX_OFF_PAGE_BASE_VMA]
    cmp     w4, w5
    b.ne    .L_switch_page_l0
    and     w4, w0, #0xFF
    add     w4, w1, w4, lsl #1
    add     x21, x22, x4, lsl #3
    DISPATCH_IP

.L_switch_page_l0:
    lsr     w4, w0, #8              /* vpn */
    and     w5, w4, #ASM_L0_PAGES_MASK
    ldr     x6, [x19, #CTX_OFF_L0_PAGES]
    add     x6, x6, x5, lsl #4      /* &l0_pages[vpn & 511] (16 bytes/entry) */
    ldr     w7, [x6, #ASM_L0_ENTRY_OFF_VPN]
    cmp     w7, w4
    b.ne    .L_l0_miss_branch
    ldr     w7, [x19, #CTX_OFF_L0_GEN]
    ldr     w8, [x6, #ASM_L0_ENTRY_OFF_GEN]
    cmp     w7, w8
    b.ne    .L_l0_miss_branch
    /* L0 HIT: switch dpage/slots_base/page_base_vma directly inside ASM! */
    ldr     x8, [x6, #ASM_L0_ENTRY_OFF_DPAGE]
    str     x8, [x19, #CTX_OFF_DPAGE]
    add     x22, x8, #DPAGE_OFF_SLOTS
    str     x22, [x19, #CTX_OFF_SLOTS_BASE]
    lsl     w4, w4, #8
    str     w4, [x19, #CTX_OFF_PAGE_BASE_VMA]
    and     w4, w0, #0xFF
    add     w4, w1, w4, lsl #1
    add     x21, x22, x4, lsl #3
    DISPATCH_IP

.L_l0_miss_budget:
    mov     w12, #ASM_EXIT_BUDGET
    b       .L_l0_miss_store_pc
.L_l0_miss_branch:
    mov     w12, #ASM_EXIT_BRANCH_OUT
.L_l0_miss_store_pc:
    add     w1, w1, #ASM_DTP_EVEN_PC
    mov     w0, w0                  /* zero-extend target_vma */
    orr     x0, x0, x1, lsl #32
    str     x0, [x20, #CPU_OFF_PC]
    b       .L_exit_with_pc_set

/* ========================================================================== *
 * SLOW-PATH C TRAMPOLINE & LOOP EXITS                                        *
 * ========================================================================== */

    .p2align 4
.L_slow_trampoline:
    /* Flush executed steps + pinned regs + exact PC/current_instruction to C */
    ldr     x0, [x19, #CTX_OFF_REM_BUDGET]
    sub     x0, x0, x23             /* done = old_rem_budget - cur_rem_budget */
    ldr     x1, [x19, #CTX_OFF_EXECUTED]
    add     x1, x1, x0
    str     x1, [x19, #CTX_OFF_EXECUTED]
    ldr     x1, [x20, #CPU_OFF_INSTR_COUNT]
    add     x1, x1, x0
    str     x1, [x20, #CPU_OFF_INSTR_COUNT]
    ldr     x1, [x20, #CPU_OFF_CYCLE_COUNT]
    add     x1, x1, x0
    str     x1, [x20, #CPU_OFF_CYCLE_COUNT]
    str     x23, [x19, #CTX_OFF_REM_BUDGET]

    /* Compute slot_idx = (ip - slots_base) >> 3 */
    sub     x1, x21, x22
    lsr     x1, x1, #3              /* w1 = slot_idx (0..511) */

    /* Materialize cpu->pc & cpu->d_pc */
    lsr     w2, w1, #1              /* word_off = slot_idx >> 1 */
    ldr     w3, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     w3, w3, w2              /* vma (zero-extended in x3) */
    and     w4, w1, #1
    add     w4, w4, #ASM_DTP_EVEN_PC
    orr     x3, x3, x4, lsl #32
    str     x3, [x20, #CPU_OFF_PC]
    str     x3, [x20, #CPU_OFF_D_PC]

    /* Materialize cpu->current_instruction = dpage->raw_page[word_off] & IVORY_WORD_MASK */
    ldr     x3, [x19, #CTX_OFF_DPAGE]
    ldr     x3, [x3, #DPAGE_OFF_RAW_PAGE]
    ldr     x3, [x3, x2, lsl #3]
    and     x3, x3, #0xFFFFFFFFFF
    str     x3, [x20, #CPU_OFF_CUR_INSTR]

    /* Flush SP, macro_sp (pre-insn!), FP, TOS scratchpad, ctx->ip */
    mov     w3, w25
    movk    x3, #ASM_DTP_LOCATIVE, lsl #32
    str     x3, [x20, #CPU_OFF_SP]
    str     x3, [x20, #CPU_OFF_MACRO_SP]
    str     x3, [x19, #CTX_OFF_PRE_INSN_SP]
    mov     w3, w26
    movk    x3, #ASM_DTP_LOCATIVE, lsl #32
    str     x3, [x20, #CPU_OFF_FP]
    str     x24, [x20, #CPU_OFF_SCRATCHPAD]
    str     x21, [x19, #CTX_OFF_IP]

    /* Call ivory_cpu_slow_trampoline(ctx, slot_idx) */
    mov     x0, x19
    /* w1 already holds slot_idx */
    bl      ARM64_SYM(ivory_cpu_slow_trampoline)

    /* Check return code: ASM_TRAMP_CONTINUE (0) resumes right back in ASM */
    cbnz    w0, .L_exit_from_tramp

    ldr     x21, [x19, #CTX_OFF_IP]
    ldr     x22, [x19, #CTX_OFF_SLOTS_BASE]
    ldr     x23, [x19, #CTX_OFF_REM_BUDGET]
    ldr     w25, [x20, #CPU_OFF_SP]
    ldr     w26, [x20, #CPU_OFF_FP]
    ldr     x24, [x20, #CPU_OFF_SCRATCHPAD]
    DISPATCH_IP

.L_exit_from_tramp:
    mov     w0, #ASM_EXIT_TRAMP
    str     w0, [x19, #CTX_OFF_EXIT_REASON]
    ldr     w0, [x19, #CTX_OFF_EXIT_STATUS]
    ARM64_EPILOGUE_GPRS_RET 0

    .p2align 4
.L_handler_page_exit:
    /* Preceding NEXT_STRIDE already decremented x23; switch via L0 page cache! */
    sub     x1, x21, x22
    asr     x1, x1, #3              /* signed slot_idx (-1, 512, 513, or 514) */
    ldr     w0, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     x0, x1, x0, lsl #1      /* target_hw_pc */
    and     w1, w0, #1              /* target_phase */
    lsr     x0, x0, #1
    mov     w0, w0                  /* target_vma */
    b       .L_switch_page_or_dispatch

    .p2align 4
.L_exit_budget:
    mov     w12, #ASM_EXIT_BUDGET
    /* Materialize cpu->pc from (page_base_vma << 1) + (ip - slots_base) / 8 */
    sub     x1, x21, x22
    asr     x1, x1, #3              /* signed slot_idx in -1..514 */
    ldr     w0, [x19, #CTX_OFF_PAGE_BASE_VMA]
    add     x0, x1, x0, lsl #1      /* next_hw_pc */
    and     w1, w0, #1
    add     w1, w1, #ASM_DTP_EVEN_PC
    lsr     x0, x0, #1
    mov     w0, w0                  /* mask to exact 32-bit VMA */
    orr     x0, x0, x1, lsl #32
    str     x0, [x20, #CPU_OFF_PC]

.L_exit_with_pc_set:
    ldr     x0, [x19, #CTX_OFF_REM_BUDGET]
    sub     x0, x0, x23
    ldr     x1, [x19, #CTX_OFF_EXECUTED]
    add     x1, x1, x0
    str     x1, [x19, #CTX_OFF_EXECUTED]
    ldr     x1, [x20, #CPU_OFF_INSTR_COUNT]
    add     x1, x1, x0
    str     x1, [x20, #CPU_OFF_INSTR_COUNT]
    ldr     x1, [x20, #CPU_OFF_CYCLE_COUNT]
    add     x1, x1, x0
    str     x1, [x20, #CPU_OFF_CYCLE_COUNT]
    str     x23, [x19, #CTX_OFF_REM_BUDGET]

    mov     w0, w25
    movk    x0, #ASM_DTP_LOCATIVE, lsl #32
    str     x0, [x20, #CPU_OFF_SP]
    mov     w0, w26
    movk    x0, #ASM_DTP_LOCATIVE, lsl #32
    str     x0, [x20, #CPU_OFF_FP]
    str     x24, [x20, #CPU_OFF_SCRATCHPAD]
    str     x21, [x19, #CTX_OFF_IP]
    str     w12, [x19, #CTX_OFF_EXIT_REASON]
    str     wzr, [x19, #CTX_OFF_EXIT_STATUS]
    mov     w0, #0                  /* IVORY_OK = 0 */
    ARM64_EPILOGUE_GPRS_RET 0

ARM64_FUNC_END ivory_cpu_run_arm64_asm

/* ========================================================================== *
 * RELOCATION-FREE 2 KiB RELATIVE JUMP TABLE (512 x 32-bit signed offsets)    *
 * On Apple Mach-O, placed in __TEXT,__text (same section as handlers) so     *
 * label subtraction resolves at assembly time with ZERO relocations.         *
 * On ELF (Linux/Android), placed in .rodata with ZERO runtime relocations.   *
 * ========================================================================== */

.macro FILL_SLOW from, to
    .rept ((\to) - (\from))
        .long .L_slow_trampoline - .L_disp_tbl
    .endr
.endm

.macro SLOT_AT idx, lbl
    .if (. - .L_disp_tbl) != ((\idx) * 4)
        .error "Jump table misalignment in cpu_arm64_loop.S"
    .endif
    .long \lbl - .L_disp_tbl
.endm

#if defined(__APPLE__)
    .text
#else
ARM64_RODATA_SEC
#endif
    .p2align 6
.L_disp_tbl:
    /* 0000..0037 */
    SLOT_AT   0000, .L_op_car               /* OP_CAR */
    SLOT_AT   0001, .L_op_cdr               /* OP_CDR */
    SLOT_AT   0002, .L_op_endp              /* OP_ENDP */
    FILL_SLOW 0003, 0012
    SLOT_AT   0012, .L_op_tag               /* OP_TAG */
    FILL_SLOW 0013, 0034
    SLOT_AT   0034, .L_op_zerop             /* OP_ZEROP */
    SLOT_AT   0035, .L_op_minusp            /* OP_MINUSP */
    SLOT_AT   0036, .L_op_plusp             /* OP_PLUSP */
    FILL_SLOW 0037, 0040
    SLOT_AT   0040, .L_op_type_member       /* OP_TYPE_MEMBER_0 */
    SLOT_AT   0041, .L_op_type_member       /* OP_TYPE_MEMBER_1 */
    SLOT_AT   0042, .L_op_type_member       /* OP_TYPE_MEMBER_2 */
    SLOT_AT   0043, .L_op_type_member       /* OP_TYPE_MEMBER_3 */
    SLOT_AT   0044, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_0 */
    SLOT_AT   0045, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_1 */
    SLOT_AT   0046, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_2 */
    SLOT_AT   0047, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_3 */
    FILL_SLOW 0050, 0056
    SLOT_AT   0056, .L_op_noop              /* OP_NO_OP */
    FILL_SLOW 0057, 0060
    /* 0060..0077: 16 dedicated OP_BRANCH_TRUE* / OP_BRANCH_FALSE* variants */
    SLOT_AT   0060, .L_op_bc_0060
    SLOT_AT   0061, .L_op_bc_0061
    SLOT_AT   0062, .L_op_bc_0062
    SLOT_AT   0063, .L_op_bc_0063
    SLOT_AT   0064, .L_op_bc_0064
    SLOT_AT   0065, .L_op_bc_0065
    SLOT_AT   0066, .L_op_bc_0066
    SLOT_AT   0067, .L_op_bc_0067
    SLOT_AT   0070, .L_op_bc_0070
    SLOT_AT   0071, .L_op_bc_0071
    SLOT_AT   0072, .L_op_bc_0072
    SLOT_AT   0073, .L_op_bc_0073
    SLOT_AT   0074, .L_op_bc_0074
    SLOT_AT   0075, .L_op_bc_0075
    SLOT_AT   0076, .L_op_bc_0076
    SLOT_AT   0077, .L_op_bc_0077
    /* 0100..0177 */
    SLOT_AT   0100, .L_op_push              /* OP_PUSH */
    FILL_SLOW 0101, 0102
    SLOT_AT   0102, .L_op_push_address_sp_rel /* OP_PUSH_ADDRESS_SP_RELATIVE */
    FILL_SLOW 0103, 0115
    SLOT_AT   0115, .L_op_return_single     /* OP_RETURN_SINGLE */
    FILL_SLOW 0116, 0134
    SLOT_AT   0134, .L_op_finish_call_n     /* OP_FINISH_CALL_N */
    FILL_SLOW 0135, 0143
    SLOT_AT   0143, .L_op_increment         /* OP_INCREMENT */
    SLOT_AT   0144, .L_op_decrement         /* OP_DECREMENT */
    SLOT_AT   0145, .L_op_pointer_increment /* OP_POINTER_INCREMENT */
    FILL_SLOW 0146, 0150
    SLOT_AT   0150, .L_op_push_address      /* OP_PUSH_ADDRESS */
    SLOT_AT   0151, .L_op_set_sp_to_addr    /* OP_SET_SP_TO_ADDRESS */
    SLOT_AT   0152, .L_op_set_sp_to_addr_save_tos /* OP_SET_SP_TO_ADDRESS_SAVE_TOS */
    FILL_SLOW 0153, 0170
    SLOT_AT   0170, .L_op_ldb               /* OP_LDB */
    FILL_SLOW 0171, 0174
    SLOT_AT   0174, .L_op_branch            /* OP_BRANCH */
    FILL_SLOW 0175, 0176
    SLOT_AT   0176, .L_op_entry_common      /* OP_ENTRY_REST_ACCEPTED */
    SLOT_AT   0177, .L_op_entry_common      /* OP_ENTRY_REST_NOT_ACCEPTED */
    /* 0200..0277 */
    FILL_SLOW 0200, 0215
    SLOT_AT   0215, .L_op_logand            /* OP_LOGAND */
    SLOT_AT   0216, .L_op_logxor            /* OP_LOGXOR */
    SLOT_AT   0217, .L_op_logior            /* OP_LOGIOR */
    FILL_SLOW 0220, 0230
    SLOT_AT   0230, .L_op_pointer_plus      /* OP_POINTER_PLUS */
    SLOT_AT   0231, .L_op_pointer_diff      /* OP_POINTER_DIFFERENCE */
    FILL_SLOW 0232, 0260
    SLOT_AT   0260, .L_op_equal_number      /* OP_EQUAL_NUMBER */
    SLOT_AT   0261, .L_op_lessp             /* OP_LESSP */
    SLOT_AT   0262, .L_op_greaterp          /* OP_GREATERP */
    SLOT_AT   0263, .L_op_eql               /* OP_EQL */
    SLOT_AT   0264, .L_op_equal_number_no_pop /* OP_EQUAL_NUMBER_NO_POP */
    SLOT_AT   0265, .L_op_lessp_no_pop      /* OP_LESSP_NO_POP */
    SLOT_AT   0266, .L_op_greaterp_no_pop   /* OP_GREATERP_NO_POP */
    SLOT_AT   0267, .L_op_eql_no_pop        /* OP_EQL_NO_POP */
    SLOT_AT   0270, .L_op_eq                /* OP_EQ */
    FILL_SLOW 0271, 0274
    SLOT_AT   0274, .L_op_eq_no_pop         /* OP_EQ_NO_POP */
    FILL_SLOW 0275, 0300
    /* 0300..0377 */
    SLOT_AT   0300, .L_op_add               /* OP_ADD */
    SLOT_AT   0301, .L_op_sub               /* OP_SUB */
    SLOT_AT   0302, .L_op_32bit_plus        /* OP_32_BIT_PLUS */
    SLOT_AT   0303, .L_op_32bit_diff        /* OP_32_BIT_DIFFERENCE */
    FILL_SLOW 0304, 0327
    SLOT_AT   0327, .L_op_set_tag           /* OP_SET_TAG */
    FILL_SLOW 0330, 0340
    SLOT_AT   0340, .L_op_pop               /* OP_POP */
    SLOT_AT   0341, .L_op_movem             /* OP_MOVEM */
    FILL_SLOW 0342, 0400
    /* 256..511: Fullword handlers, traps, boundary sentinel & Wave 3.2 specialized handlers */
    SLOT_AT   ASM_HANDLER_FW_PUSH_CONST, .L_fw_push_const
    SLOT_AT   ASM_HANDLER_FW_PUSH_EVCP,  .L_fw_push_evcp
    SLOT_AT   ASM_HANDLER_FW_CALL_EVEN,  .L_fw_call_even
    SLOT_AT   ASM_HANDLER_FW_CALL_ODD,   .L_fw_call_odd
    SLOT_AT   ASM_HANDLER_FW_CALL_IND,   .L_fw_call_indirect
    FILL_SLOW (ASM_HANDLER_FW_CALL_IND + 1), ASM_HANDLER_FW_CALL_EVEN_PREF
    SLOT_AT   ASM_HANDLER_FW_CALL_EVEN_PREF, .L_fw_call_even
    SLOT_AT   ASM_HANDLER_FW_CALL_ODD_PREF,  .L_fw_call_odd
    SLOT_AT   ASM_HANDLER_FW_CALL_IND_PREF,  .L_fw_call_indirect
    FILL_SLOW (ASM_HANDLER_FW_CALL_IND_PREF + 1), ASM_HANDLER_PAGE_EXIT
    SLOT_AT   ASM_HANDLER_PAGE_EXIT, .L_handler_page_exit
    FILL_SLOW (ASM_HANDLER_PAGE_EXIT + 1), ASM_HANDLER_PUSH_FP
    SLOT_AT   ASM_HANDLER_PUSH_FP,     .L_op_push_fp
    SLOT_AT   ASM_HANDLER_PUSH_LP,     .L_op_push_lp
    SLOT_AT   ASM_HANDLER_PUSH_SP_IDX, .L_op_push_sp_idx
    SLOT_AT   ASM_HANDLER_PUSH_IMM,    .L_op_push_imm
    SLOT_AT   ASM_HANDLER_PUSH_SP_POP, .L_op_push_sp_pop_spec
    SLOT_AT   ASM_HANDLER_POP_FP,      .L_op_pop_fp
    SLOT_AT   ASM_HANDLER_POP_LP,      .L_op_pop_lp
    SLOT_AT   ASM_HANDLER_POP_SP_IDX,  .L_op_pop_sp_idx
    SLOT_AT   ASM_HANDLER_MOVEM_FP,    .L_op_movem_fp
    SLOT_AT   ASM_HANDLER_MOVEM_LP,    .L_op_movem_lp
    SLOT_AT   ASM_HANDLER_MOVEM_SP_IDX, .L_op_movem_sp_idx
    FILL_SLOW (ASM_HANDLER_MOVEM_SP_IDX + 1), ASM_HANDLER_TABLE_SIZE

    .if (. - .L_disp_tbl) != (ASM_HANDLER_TABLE_SIZE * 4)
        .error "Jump table total size mismatch in cpu_arm64_loop.S"
    .endif

#endif /* (__aarch64__ || _M_ARM64) && !IVORY_FORCE_PORTABLE */

ARM64_GNU_STACK
