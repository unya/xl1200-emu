/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_jit_x64.c — Strict-W^X Baseline x86-64 Superblock/Trace JIT for the
 *                    Symbolics FrameThrower (Photon Rev 2) 56-Bit ASQ
 *
 * Architecture & Hygiene Invariants:
 *   - Strict W^X: Reserves a 4 MiB VA arena with PROT_NONE / PAGE_NOACCESS,
 *     commits 64 KiB chunks strictly RW, emits machine code, flips strictly RX
 *     (PROT_READ|PROT_EXEC / PAGE_EXECUTE_READ + FlushInstructionCache).
 *     NEVER requests RWX permissions on any VMA.
 *   - Pure baseline x86-64 GPR emission ONLY: ZERO AVX/VEX/EVEX (ymm/zmm/BMI2)
 *     instructions in emitted code or this TU so baseline ISA isolation holds
 *     across Linux, macOS, and Windows x64.
 *   - Dual ABI: Preserves SysV AMD64 and Win64 callee-saved registers (%rbx,
 *     %rbp, %r12-%r15, plus %rdi/%rsi on _WIN32), maintains 16-byte stack
 *     alignment and 32-byte Win64 shadow space on every C leaf call.
 *   - Zero mutable static globals (.data == 0, .bss == 0).
 *   - Clean portable no-op fallback under !defined(__x86_64__) ||
 *     defined(IVORY_FORCE_PORTABLE).
 */

#include "ft_internal.h"
#include "emu_os.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

#include "ivory_jit_x64.h"

#include <cpuid.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * 1. Arena Constants, Structural Offsets & Pinned Register Contract          *
 * ========================================================================== */

#define FT_ASQ_JIT_ARENA_SIZE     (UINT32_C(4) * 1024U * 1024U) /* 4 MiB VA */
#define FT_ASQ_JIT_STUB_BYTES     UINT32_C(65536)               /* 64 KiB stubs */
#define FT_ASQ_JIT_CHUNK_SIZE     UINT32_C(65536)               /* 64 KiB W^X slabs */
#define FT_ASQ_JIT_CODE_ALIGN     UINT32_C(16)
#define FT_ASQ_JIT_SCRATCH_CAP    UINT32_C(32768)               /* 32 KiB/block */
#define FT_ASQ_JIT_MAX_BLK_INSNS  UINT32_C(48)

/* Entry table sentinels (0 = uncompiled, 1 = permanently bail to C interpreter) */
#define FT_ASQ_ENTRY_UNCOMPILED   UINT32_C(0)
#define FT_ASQ_ENTRY_BAIL         UINT32_C(1)

/* Exit reasons returned via FtAsqJitCtx::exit_reason */
#define FT_JIT_EXIT_BUDGET        UINT32_C(0)
#define FT_JIT_EXIT_BAIL          UINT32_C(1)
#define FT_JIT_EXIT_COMPILE_MISS  UINT32_C(2)
#define FT_JIT_EXIT_BREAK         UINT32_C(3)

/* XL-8136 / XL-8137 / ASQ constants (must match ft_asq_lle.c) */
#define JIT_SSR_B                 (UINT32_C(1) << 2)
#define JIT_SSR_BRKFLG            (UINT32_C(1) << 6)
#define JIT_SSR_BRKENC            (UINT32_C(1) << 7)
#define JIT_SSR_TIMFLG            (UINT32_C(1) << 9)
#define JIT_SSR_TIMEN             (UINT32_C(1) << 10)
#define JIT_SSR_SOVFLG            (UINT32_C(1) << 11)
#define JIT_SSR_SUNFLG            (UINT32_C(1) << 13)
#define JIT_SSR_TRPFLG            (UINT32_C(1) << 15)
#define JIT_SSR_MEN               (UINT32_C(1) << 26)
#define JIT_SSR_TOS_SHIFT         27U
#define JIT_SSR_TOS_MASK          UINT32_C(0xF8000000)
#define JIT_PSR_C                 (UINT32_C(1) << 10)
#define JIT_PSR_Z                 (UINT32_C(1) << 11)
#define JIT_AGC_COUNT_MASK        UINT32_C(0x0000FFFF)
#define JIT_AGC_COUNT_SIGN        UINT32_C(0x00008000)
#define JIT_AGC_DIFF_CTRL_ENA     (UINT32_C(1) << 18)
#define JIT_AGC_AUTO_STOP_ENA     (UINT32_C(1) << 20)
#define JIT_AGC_AUTO_STRIP_ENA    (UINT32_C(1) << 21)

_Static_assert(offsetof(PhotonAsq, rp) ==
               offsetof(PhotonAsq, r) + 32U * sizeof(uint32_t),
               "PhotonAsq.rp must be contiguous with PhotonAsq.r[0..31]");
_Static_assert(offsetof(FtDpCachedCtx, plane_ena) == offsetof(FtDpCachedCtx, alu8) + 1U &&
               offsetof(FtDpCachedCtx, src_sel) == offsetof(FtDpCachedCtx, alu8) + 2U &&
               offsetof(FtDpCachedCtx, folded) == offsetof(FtDpCachedCtx, alu8) + 3U,
               "FtDpCachedCtx fast-path flag layout");
_Static_assert((offsetof(PhotonBoard, dp.src_fifo) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.mask_fifo) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.dst_fifo) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.src_saved) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.mask_saved) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.prev_read) & 31U) == 0U &&
               (offsetof(PhotonBoard, dp.cached_ctx) & 31U) == 0U &&
               (sizeof(FtDpCachedCtx) & 31U) == 0U &&
               (offsetof(FtDpCachedCtx, fill_a_planes) & 31U) == 0U &&
               (offsetof(FtDpCachedCtx, fill_b_planes) & 31U) == 0U,
               "PhotonBoard DP 8-plane vector buffers must stay 32-byte aligned");
_Static_assert(FT_PAGE_OFF_VRAM == 0U, "VRAM logical pages must start at 0");
_Static_assert((FT_P3_RX_FIFO_CAP & (FT_P3_RX_FIFO_CAP - 1U)) == 0U,
               "FT_P3_RX_FIFO_CAP must be a power of two");

/*
 * Pinned callee-saved GPR contract (identical on SysV AMD64 & Win64):
 *   %rbx : PhotonAsq *asq (&pb->asq)
 *   %rbp : FtAsqJitCtx *ctx (in superblock mode) or FtAsqP3Ctx * (in P3 step1 mode)
 *   %r12 : PhotonBoard *pb
 *   %r13 : FrameThrowerCard *card
 *   %r14d: safe_rem (remaining safe cycles before sync/timer/budget edge)
 *   %r15d: spent (cycles executed in this JIT invocation)
 *
 * Stack frame (sub rsp, 88 after pushes -> 16-byte aligned before every CALL):
 *   [rsp +  0..31] : Win64 32-byte home/shadow space
 *   [rsp + 32..39] : Win64 5th C arg
 *   [rsp + 40..47] : Win64 6th C arg
 *   [rsp + 48..87] : 40 bytes of local spill slots across C helper calls
 */
#define LSLOT_PRE_AD_REG          48
#define LSLOT_ST_DATA             52
#define LSLOT_IPU_RESULT          56
#define LSLOT_IPU_AD_VAL          60
#define LSLOT_IPU_COND            64
#define LSLOT_OLD_DIFF            68
#define LSLOT_PRE_SOFT_MATTE      72
#define LSLOT_PRE_PIX_PROD        76
#define LSLOT_PRE_PIX_FUDGED      80
#define LSLOT_TMP_TARGET          84
#define LSLOT_STEP1_R8            88
#define LSLOT_STEP1_R9            92
#define FT_JIT_FRAME_BYTES        104

typedef struct FtAsqJitCtx {
    FrameThrowerCard *card;        /* offset 0  */
    PhotonBoard      *pb;          /* offset 8  */
    const uint32_t   *entry_tbl;   /* offset 16 */
    uint8_t          *arena_base;  /* offset 24 */
    uint64_t          base_cycle;  /* offset 32 */
    uint32_t          safe_cycles; /* offset 40 */
    uint32_t          spent;       /* offset 44 */
    uint32_t          exit_pc;     /* offset 48 */
    uint32_t          exit_reason; /* offset 52 */
    uint32_t          intr_lvl;    /* offset 56 */
    uint32_t          p3_break;    /* offset 60 */
} FtAsqJitCtx;

typedef uint32_t (*FtAsqJitEnterFn)(FtAsqJitCtx *ctx, const void *entry_code);
typedef uint32_t (*FtAsqJitStep1Batch4Fn)(FrameThrowerCard *card, const void *const fns[4]);

typedef struct FtAsqJitGroup {
    uint32_t *entry_off;  /* 32768 x arena offset for superblocks */
    uint32_t *step1_off;  /* 32768 x arena offset for 1-cycle P3 lockstep */
} FtAsqJitGroup;

struct FtAsqJit {
    uint8_t              *arena_base;
    uint32_t              arena_cap;
    uint32_t              arena_used;
    uint32_t              arena_committed;
    uint32_t              chunk_base_off;
    uint32_t              chunk_end_off;
    uint32_t              chunk_cursor;
    bool                  wx_ok;

    FtAsqJitEnterFn       enter_fn;
    FtAsqJitStep1Batch4Fn step1_batch4_fn;
    uint32_t              stub_exit_common_off;
    uint32_t              stub_dispatch_off;
    uint32_t              stub_p3_send_off;
    uint32_t              stub_p3_recv_off;
    uint32_t              stub_pix_mult_off;
    uint32_t              stub_ternlog_tbl_off;
    uint32_t              stub_avx512_pop_pix_buf_off;
    uint32_t              stub_avx512_cas_write_off;
    uint32_t              stub_avx512_cas_read_push_off;

    bool                  host_avx512vl;
    bool                  host_avx512vbmi2;
    bool                  has_avx512vl;
    bool                  has_avx512vbmi2;

    uint32_t              seen_ucode_gen[FT_NUM_PHOTONS];
    uint8_t               board_group[FT_NUM_PHOTONS];
    uint32_t              num_groups;
    bool                  all_ucode_identical;
    FtAsqJitGroup         groups[FT_NUM_PHOTONS];

    uint64_t              jit_cycles;
    uint32_t              blocks_compiled;
    uint32_t              step1_compiled;
    uint32_t              arena_resets;

    uint8_t               scratch[FT_ASQ_JIT_SCRATCH_CAP];
};

/* ========================================================================== *
 * 2. Baseline x86-64 GPR Local Emitter Helpers (ZERO VEX/EVEX/BMI2!)         *
 * ========================================================================== */

static inline int32_t ft_jit_sext32(uint32_t v, unsigned bits) {
    uint32_t sh = 32U - bits;
    return (int32_t)(v << sh) >> (int32_t)sh;
}

static inline void jb_align16(IvoryJitBuf *b) {
    while ((b->pos & 15U) != 0U) {
        jit_nop(b);
    }
}

static inline void jb_add_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, true, 0x03U, dst, base, disp);
}

static inline void jb_setcc_r8(IvoryJitBuf *b, JitCC cc, JitReg dst) {
    if (dst >= JREG_RSP && dst <= JREG_RDI) {
        jb_rex_force(b, false, 0U, 0U, dst);
    } else {
        jb_rex(b, false, 0U, 0U, dst);
    }
    jb_u8(b, 0x0FU);
    jb_u8(b, (uint8_t)(0x90U | cc));
    jb_modrm_rr(b, 0U, dst);
}

static inline void jb_cmov_rr32(IvoryJitBuf *b, JitCC cc, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src);
    jb_u8(b, 0x0FU);
    jb_u8(b, (uint8_t)(0x40U | cc));
    jb_modrm_rr(b, dst, src);
}

static inline void jb_mov_mr8(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, src, 0U, base);
    } else {
        jb_rex(b, false, src, 0U, base);
    }
    jb_u8(b, 0x88U);
    jb_modrm_disp(b, src, base, disp);
}

static inline void jb_mov_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0xC6U);
    jb_modrm_disp(b, 0U, base, disp);
    jb_u8(b, imm);
}

static inline void jb_mov_mr16(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jb_u8(b, 0x66U);
    jb_rex(b, false, src, 0U, base);
    jb_u8(b, 0x89U);
    jb_modrm_disp(b, src, base, disp);
}

static inline void jb_mov_mr32_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                   unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, false, src, idx, base);
    jb_u8(b, 0x89U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}

static inline void jb_add_mr8(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, src, 0U, base);
    } else {
        jb_rex(b, false, src, 0U, base);
    }
    jb_u8(b, 0x00U);
    jb_modrm_disp(b, src, base, disp);
}

static inline void jb_and_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0x80U);
    jb_modrm_disp(b, 4U, base, disp);
    jb_u8(b, imm);
}

static inline void jb_or_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0x81U);
    jb_modrm_disp(b, 1U, base, disp);
    jb_u32(b, imm);
}

static inline void jb_and_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0x81U);
    jb_modrm_disp(b, 4U, base, disp);
    jb_u32(b, imm);
}

static inline void jb_add_mr32(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jit_alu_mr(b, false, 0x01U, base, disp, src);
}

static inline void jb_bsr_rr32(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src);
    jb_u8(b, 0x0FU);
    jb_u8(b, 0xBDU);
    jb_modrm_rr(b, dst, src);
}

static inline void jb_shl_r64_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, true, 0U, 0U, r);
    jb_u8(b, 0xD3U);
    jb_modrm_rr(b, 4U, r);
}

static inline void jb_or_mr64_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                  unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, true, src, idx, base);
    jb_u8(b, 0x09U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}

static inline void jb_add_mi64_imm8(IvoryJitBuf *b, JitReg base, int32_t disp, int8_t imm) {
    jb_rex(b, true, 0U, 0U, base);
    jb_u8(b, 0x83U);
    jb_modrm_disp(b, 0U, base, disp);
    jb_u8(b, (uint8_t)imm);
}

static inline void jb_add_mi32_imm8(IvoryJitBuf *b, JitReg base, int32_t disp, int8_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0x83U);
    jb_modrm_disp(b, 0U, base, disp);
    jb_u8(b, (uint8_t)imm);
}

static inline void jb_shr_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r);
    jb_u8(b, 0xD3U);
    jb_modrm_rr(b, 5U, r);
}

static inline void jb_shl_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r);
    jb_u8(b, 0xD3U);
    jb_modrm_rr(b, 4U, r);
}

static inline void jb_align64(IvoryJitBuf *b) {
    while ((b->pos & 63U) != 0U) {
        jit_nop(b);
    }
}

static inline void jb_or_mr8(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, src, 0U, base);
    } else {
        jb_rex(b, false, src, 0U, base);
    }
    jb_u8(b, 0x08U);
    jb_modrm_disp(b, src, base, disp);
}

static inline void jb_and_mr8(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, src, 0U, base);
    } else {
        jb_rex(b, false, src, 0U, base);
    }
    jb_u8(b, 0x20U);
    jb_modrm_disp(b, src, base, disp);
}

static inline void jb_mov_mr8_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                  unsigned scale_shift, int32_t disp, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, src, idx, base);
    } else {
        jb_rex(b, false, src, idx, base);
    }
    jb_u8(b, 0x88U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}

static inline void jb_movzx_rm8_sib(IvoryJitBuf *b, JitReg dst, JitReg base,
                                    JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, false, dst, idx, base);
    jb_u8(b, 0x0FU);
    jb_u8(b, 0xB6U);
    jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}

static inline void jb_imul_rri64(IvoryJitBuf *b, JitReg dst, JitReg src, int32_t imm) {
    jb_rex(b, true, dst, 0U, src);
    if (imm >= -128 && imm <= 127) {
        jb_u8(b, 0x6BU);
        jb_modrm_rr(b, dst, src);
        jb_u8(b, (uint8_t)(int8_t)imm);
    } else {
        jb_u8(b, 0x69U);
        jb_modrm_rr(b, dst, src);
        jb_u32(b, (uint32_t)imm);
    }
}

static inline void jb_cmp_mi64_zero(IvoryJitBuf *b, JitReg base, int32_t disp) {
    jb_rex(b, true, 0U, 0U, base);
    jb_u8(b, 0x83U);
    jb_modrm_disp(b, 7U, base, disp);
    jb_u8(b, 0U);
}

static inline void jb_imul_rr32(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src);
    jb_u8(b, 0x0FU);
    jb_u8(b, 0xAFU);
    jb_modrm_rr(b, dst, src);
}

/* ========================================================================== *
 * 2b. Compact 256-Bit EVEX / VEX Runtime Byte Encoder (ymm16..31, k1..k7)    *
 *     Strictly emits raw bytes into RX slabs at runtime; ZERO AVX/EVEX in .o *
 * ========================================================================== */

typedef enum JitYmm {
    JYMM_16 = 16, JYMM_17 = 17, JYMM_18 = 18, JYMM_19 = 19,
    JYMM_20 = 20, JYMM_21 = 21, JYMM_22 = 22, JYMM_23 = 23,
    JYMM_24 = 24, JYMM_25 = 25, JYMM_26 = 26, JYMM_27 = 27,
    JYMM_28 = 28, JYMM_29 = 29, JYMM_30 = 30, JYMM_31 = 31
} JitYmm;

typedef enum JitKReg {
    JK_0 = 0, JK_1 = 1, JK_2 = 2, JK_3 = 3,
    JK_4 = 4, JK_5 = 5, JK_6 = 6, JK_7 = 7
} JitKReg;

static inline void jb_evex(IvoryJitBuf *b, unsigned mm, unsigned pp, bool w,
                           unsigned ll, unsigned reg, unsigned vvvv,
                           unsigned rm_or_base, unsigned idx, bool is_reg_rm,
                           bool b_bit, bool z_bit, unsigned aaa) {
    uint8_t p0 = (uint8_t)((((reg & 8U) ? 0U : 1U) << 7) |
                           ((is_reg_rm ? ((rm_or_base & 16U) ? 0U : 1U)
                                       : ((idx & 8U) ? 0U : 1U)) << 6) |
                           (((rm_or_base & 8U) ? 0U : 1U) << 5) |
                           (((reg & 16U) ? 0U : 1U) << 4) |
                           (mm & 3U));
    uint8_t p1 = (uint8_t)(((w ? 1U : 0U) << 7) |
                           (((~vvvv) & 0x0FU) << 3) |
                           4U |
                           (pp & 3U));
    uint8_t p2 = (uint8_t)(((z_bit ? 1U : 0U) << 7) |
                           ((ll & 3U) << 5) |
                           ((b_bit ? 1U : 0U) << 4) |
                           (((vvvv & 16U) ? 0U : 1U) << 3) |
                           (aaa & 7U));
    jb_u8(b, 0x62U);
    jb_u8(b, p0);
    jb_u8(b, p1);
    jb_u8(b, p2);
}

static inline void jb_evex_modrm_disp(IvoryJitBuf *b, unsigned reg, JitReg base,
                                      int32_t disp, unsigned disp8_shift) {
    unsigned b3 = (unsigned)base & 7U;
    unsigned r3 = (reg & 7U) << 3;
    int32_t  n  = (int32_t)(1U << disp8_shift);
    if (disp == 0 && b3 != 5U) {
        jb_u8(b, (uint8_t)(r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
    } else if ((disp % n) == 0 && (disp / n) >= -128 && (disp / n) <= 127) {
        jb_u8(b, (uint8_t)(0x40U | r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
        jb_u8(b, (uint8_t)(int8_t)(disp / n));
    } else {
        jb_u8(b, (uint8_t)(0x80U | r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
        jb_u32(b, (uint32_t)disp);
    }
}

static inline void jb_evex_modrm_sib(IvoryJitBuf *b, unsigned reg, JitReg base,
                                     JitReg idx, unsigned scale_shift,
                                     int32_t disp, unsigned disp8_shift) {
    unsigned b3  = (unsigned)base & 7U;
    unsigned i3  = (unsigned)idx & 7U;
    unsigned r3  = (reg & 7U) << 3;
    uint8_t  sib = (uint8_t)(((scale_shift & 3U) << 6) | (i3 << 3) | b3);
    int32_t  n   = (int32_t)(1U << disp8_shift);
    if (disp == 0 && b3 != 5U) {
        jb_u8(b, (uint8_t)(r3 | 4U));
        jb_u8(b, sib);
    } else if ((disp % n) == 0 && (disp / n) >= -128 && (disp / n) <= 127) {
        jb_u8(b, (uint8_t)(0x40U | r3 | 4U));
        jb_u8(b, sib);
        jb_u8(b, (uint8_t)(int8_t)(disp / n));
    } else {
        jb_u8(b, (uint8_t)(0x80U | r3 | 4U));
        jb_u8(b, sib);
        jb_u32(b, (uint32_t)disp);
    }
}

/* vmovdqa32 ymm, [base+disp] / [base+disp], ymm / ymm, ymm */
static inline void evex_vmovdqa32_rm(IvoryJitBuf *b, JitYmm dst, JitReg base, int32_t disp) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)dst, 0U, (unsigned)base, 0U, false, false, false, 0U);
    jb_u8(b, 0x6FU);
    jb_evex_modrm_disp(b, (unsigned)dst, base, disp, 5U);
}

static inline void evex_vmovdqa32_rm_sib(IvoryJitBuf *b, JitYmm dst, JitReg base,
                                         JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)dst, 0U, (unsigned)base, (unsigned)idx, false, false, false, 0U);
    jb_u8(b, 0x6FU);
    jb_evex_modrm_sib(b, (unsigned)dst, base, idx, scale_shift, disp, 5U);
}

static inline void evex_vmovdqa32_mr(IvoryJitBuf *b, JitReg base, int32_t disp, JitYmm src) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)src, 0U, (unsigned)base, 0U, false, false, false, 0U);
    jb_u8(b, 0x7FU);
    jb_evex_modrm_disp(b, (unsigned)src, base, disp, 5U);
}

static inline void evex_vmovdqa32_mr_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                         unsigned scale_shift, int32_t disp, JitYmm src) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)src, 0U, (unsigned)base, (unsigned)idx, false, false, false, 0U);
    jb_u8(b, 0x7FU);
    jb_evex_modrm_sib(b, (unsigned)src, base, idx, scale_shift, disp, 5U);
}

static inline void evex_vmovdqa32_rr(IvoryJitBuf *b, JitYmm dst, JitYmm src) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)dst, 0U, (unsigned)src, 0U, true, false, false, 0U);
    jb_u8(b, 0x6FU);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

/* kmovb k, r32 / k, [base+disp] / r32, k (AVX-512DQ VEX.L0.66.0F.W0) */
static inline void vex_kmovb_kr(IvoryJitBuf *b, JitKReg dst, JitReg src) {
    jb_vex3(b, false, (unsigned)dst, 0U, (unsigned)src, 1U, 0U, 1U);
    jb_u8(b, 0x92U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

static inline void vex_kmovb_km(IvoryJitBuf *b, JitKReg dst, JitReg base, int32_t disp) {
    jb_vex3(b, false, (unsigned)dst, 0U, (unsigned)base, 1U, 0U, 1U);
    jb_u8(b, 0x90U);
    jb_modrm_disp(b, (unsigned)dst, base, disp);
}

static inline void vex_kmovb_rk(IvoryJitBuf *b, JitReg dst, JitKReg src) {
    jb_vex3(b, false, (unsigned)dst, 0U, (unsigned)src, 1U, 0U, 1U);
    jb_u8(b, 0x93U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

/* vpmovm2d ymm, k (AVX-512DQ + VL: EVEX.256.F3.0F38.W0 38 /r) */
static inline void evex_vpmovm2d_rk(IvoryJitBuf *b, JitYmm dst, JitKReg src) {
    jb_evex(b, 2U, 2U, false, 1U, (unsigned)dst, 0U, (unsigned)src, 0U, true, false, false, 0U);
    jb_u8(b, 0x38U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

/* vpbroadcastd ymm {k}{z}, r32 (AVX-512F + VL: EVEX.256.66.0F38.W0 7C /r) */
static inline void evex_vpbroadcastd_rkz(IvoryJitBuf *b, JitYmm dst, JitKReg k,
                                         bool zeroing, JitReg src) {
    jb_evex(b, 2U, 1U, false, 1U, (unsigned)dst, 0U, (unsigned)src, 0U, true, false, zeroing, (unsigned)k);
    jb_u8(b, 0x7CU);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

/* vpternlogd ymm_a, ymm_b, ymm_c/[base+disp], imm8 (AVX-512F + VL: EVEX.256.66.0F3A.W0 25 /r ib) */
static inline void evex_vpternlogd_rrr(IvoryJitBuf *b, JitYmm dst_a, JitYmm src_b,
                                       JitYmm src_c, uint8_t imm8) {
    jb_evex(b, 3U, 1U, false, 1U, (unsigned)dst_a, (unsigned)src_b, (unsigned)src_c, 0U, true, false, false, 0U);
    jb_u8(b, 0x25U);
    jb_modrm_rr(b, (unsigned)dst_a, (unsigned)src_c);
    jb_u8(b, imm8);
}

static inline void evex_vpternlogd_rrm(IvoryJitBuf *b, JitYmm dst_a, JitYmm src_b,
                                       JitReg base, int32_t disp, uint8_t imm8) {
    jb_evex(b, 3U, 1U, false, 1U, (unsigned)dst_a, (unsigned)src_b, (unsigned)base, 0U, false, false, false, 0U);
    jb_u8(b, 0x25U);
    jb_evex_modrm_disp(b, (unsigned)dst_a, base, disp, 5U);
    jb_u8(b, imm8);
}

/* vpshldvd ymm_dst, ymm_src1, ymm_src2 (AVX-512VBMI2 + VL: EVEX.256.66.0F38.W0 71 /r) */
static inline void evex_vpshldvd_rrr(IvoryJitBuf *b, JitYmm dst, JitYmm src1, JitYmm src2) {
    jb_evex(b, 2U, 1U, false, 1U, (unsigned)dst, (unsigned)src1, (unsigned)src2, 0U, true, false, false, 0U);
    jb_u8(b, 0x71U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src2);
}

/* vpsllvd / vpsrlvd / vpord / vpxord on ymm16..31 */
static inline void evex_vpsllvd_rrr(IvoryJitBuf *b, JitYmm dst, JitYmm src, JitYmm cnt) {
    jb_evex(b, 2U, 1U, false, 1U, (unsigned)dst, (unsigned)src, (unsigned)cnt, 0U, true, false, false, 0U);
    jb_u8(b, 0x47U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)cnt);
}

static inline void evex_vpsrlvd_rrr(IvoryJitBuf *b, JitYmm dst, JitYmm src, JitYmm cnt) {
    jb_evex(b, 2U, 1U, false, 1U, (unsigned)dst, (unsigned)src, (unsigned)cnt, 0U, true, false, false, 0U);
    jb_u8(b, 0x45U);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)cnt);
}

static inline void evex_vpord_rrr(IvoryJitBuf *b, JitYmm dst, JitYmm src1, JitYmm src2) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)dst, (unsigned)src1, (unsigned)src2, 0U, true, false, false, 0U);
    jb_u8(b, 0xEBU);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src2);
}

static inline void evex_vpxord_rrr(IvoryJitBuf *b, JitYmm dst, JitYmm src1, JitYmm src2) {
    jb_evex(b, 1U, 1U, false, 1U, (unsigned)dst, (unsigned)src1, (unsigned)src2, 0U, true, false, false, 0U);
    jb_u8(b, 0xEFU);
    jb_modrm_rr(b, (unsigned)dst, (unsigned)src2);
}

/* vptestmd k, ymm, [base + idx*scale + disp] (AVX-512F + VL: EVEX.256.66.0F38.W0 27 /r) */
static inline void evex_vptestmd_km_sib(IvoryJitBuf *b, JitKReg dst_k, JitYmm src1,
                                        JitReg base, JitReg idx, unsigned scale_shift,
                                        int32_t disp) {
    jb_evex(b, 2U, 1U, false, 1U, (unsigned)dst_k, (unsigned)src1, (unsigned)base, (unsigned)idx, false, false, false, 0U);
    jb_u8(b, 0x27U);
    jb_evex_modrm_sib(b, (unsigned)dst_k, base, idx, scale_shift, disp, 5U);
}

/* Cross-ABI C arg register mapping (arguments 0..5) */
#if defined(_WIN32)
#  define C_ARG0 JREG_RCX
#  define C_ARG1 JREG_RDX
#  define C_ARG2 JREG_R8
#  define C_ARG3 JREG_R9
#else
#  define C_ARG0 JREG_RDI
#  define C_ARG1 JREG_RSI
#  define C_ARG2 JREG_RDX
#  define C_ARG3 JREG_RCX
#  define C_ARG4 JREG_R8
#  define C_ARG5 JREG_R9
#endif

static inline void jb_set_c_arg4_r32(IvoryJitBuf *b, JitReg src) {
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 32, src);
#else
    jit_mov_rr32(b, C_ARG4, src);
#endif
}

static inline void jb_set_c_arg4_i32(IvoryJitBuf *b, uint32_t imm) {
#if defined(_WIN32)
    jit_mov_mi32(b, JREG_RSP, 32, imm);
#else
    jit_mov_ri32(b, C_ARG4, imm);
#endif
}

static inline void jb_set_c_arg5_r32(IvoryJitBuf *b, JitReg src) {
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 40, src);
#else
    jit_mov_rr32(b, C_ARG5, src);
#endif
}

static inline void jb_set_c_arg5_i32(IvoryJitBuf *b, uint32_t imm) {
#if defined(_WIN32)
    jit_mov_mi32(b, JREG_RSP, 40, imm);
#else
    jit_mov_ri32(b, C_ARG5, imm);
#endif
}

static inline void jb_call_fn(IvoryJitBuf *b, uintptr_t fn_addr) {
    jit_mov_ri64(b, JREG_RAX, (uint64_t)fn_addr);
    jit_call_r(b, JREG_RAX);
}

static inline void jb_jmp_stub(IvoryJitBuf *b, const FtAsqJit *jit, uint32_t stub_off) {
    jit_mov_ri64(b, JREG_R10, (uint64_t)(uintptr_t)(jit->arena_base + stub_off));
    jit_jmp_r(b, JREG_R10);
}

static inline void jb_call_stub(IvoryJitBuf *b, const FtAsqJit *jit, uint32_t stub_off) {
    jit_mov_ri64(b, JREG_R10, (uint64_t)(uintptr_t)(jit->arena_base + stub_off));
    jit_call_r(b, JREG_R10);
}

/* ========================================================================== *
 * 3. W^X + CPUID/XGETBV Probes, Arena Management & Shared RX Stubs           *
 * ========================================================================== */

static void ft_asq_jit_probe_host_avx512(bool *out_avx512vl, bool *out_avx512vbmi2) {
    *out_avx512vl    = false;
    *out_avx512vbmi2 = false;

    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid_max(0U, NULL) < 7U) {
        return;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return;
    }
    /* Leaf 1 ECX: XSAVE(26) | OSXSAVE(27) | AVX(28) */
    const uint32_t req_l1_ecx = (UINT32_C(1) << 26) | (UINT32_C(1) << 27) | (UINT32_C(1) << 28);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return;
    }
    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    /* XCR0: XMM(1) | YMM(2) | OPMASK(5) | ZMM_Hi256(6) | Hi16_ZMM(7) == 0xE6 */
    if ((xcr0_lo & UINT32_C(0xE6)) != UINT32_C(0xE6)) {
        return;
    }
    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* Leaf 7.0 EBX: AVX512F(16) | AVX512DQ(17) | AVX512BW(30) | AVX512VL(31) */
    const uint32_t req_l7_ebx = (UINT32_C(1) << 16) | (UINT32_C(1) << 17) |
                                (UINT32_C(1) << 30) | (UINT32_C(1) << 31);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return;
    }
    *out_avx512vl    = true;
    *out_avx512vbmi2 = (ecx & (UINT32_C(1) << 6)) != 0U;
}

static void ft_asq_jit_probe_caps(bool *out_jit_allowed,
                                  bool *out_host_avx512vl, bool *out_host_avx512vbmi2,
                                  bool *out_use_avx512vl, bool *out_use_avx512vbmi2) {
    bool host_vl    = false;
    bool host_vbmi2 = false;
    ft_asq_jit_probe_host_avx512(&host_vl, &host_vbmi2);
    *out_host_avx512vl    = host_vl;
    *out_host_avx512vbmi2 = host_vbmi2;

    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
        *out_jit_allowed     = false;
        *out_use_avx512vl    = false;
        *out_use_avx512vbmi2 = false;
        return;
    }
    *out_jit_allowed = true;
    if (env != NULL && (strcmp(env, "avx2") == 0 || strcmp(env, "baseline") == 0)) {
        *out_use_avx512vl    = false;
        *out_use_avx512vbmi2 = false;
        return;
    }
    *out_use_avx512vl    = host_vl;
    *out_use_avx512vbmi2 = host_vbmi2;
}

/* Map L1A3686 3-arg alu8(S, D, M) to vpternlogd(A=S, B=D, C=M, imm8):
 *   vpternlogd idx = (S<<2) | (D<<1) | M
 *   L1A3686 bit    = (~(4*M + 2*D + S)) & 7  =  7 - (4*M + 2*D + S) */
static uint8_t ft_jit_alu8_to_ternlog_imm(uint8_t alu8) {
    uint8_t imm = 0U;
    for (uint32_t idx = 0U; idx < 8U; idx++) {
        uint32_t s       = (idx >> 2) & 1U;
        uint32_t d       = (idx >> 1) & 1U;
        uint32_t m       = idx & 1U;
        uint32_t alu_bit = 7U - (4U * m + 2U * d + s);
        if (((alu8 >> alu_bit) & 1U) != 0U) {
            imm |= (uint8_t)(1U << idx);
        }
    }
    return imm;
}

/* Emit pure-GPR in-slab P3 TX stub: IN %eax(low8)=val, %r12=pb, %r13=card, %rbx=asq */
static uint32_t emit_stub_p3_send_byte(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    jb_mov_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.bus_data), JREG_RAX);
    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256);
    uint32_t j_at_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256U);
    jit_patch_rel32(b, j_at_ok, b->pos);

    jit_mov_rm32(b, JREG_R8, JREG_R12, (int32_t)offsetof(PhotonBoard, interboard_ctrl));
    jit_test_ri32(b, JREG_R8, FT_IB_ENABLE);
    uint32_t j_ret_early = jit_jcc_rel32_ph(b, JCC_E);

    /* Pack invariants into r8d: [1:0]=dst_c, [2]=bcast, [7:4]=src_slot, [8]=full_chg(0), [23:16]=val */
    jit_mov_rr32(b, JREG_R10, JREG_R8);
    jit_shr_ri32(b, JREG_R10, (uint8_t)FT_IB_WRITE_ADDR_SHIFT);
    jit_and_ri32(b, JREG_R10, 3);
    jit_test_ri32(b, JREG_R8, FT_IB_BROADCAST);
    uint32_t j_no_bc = jit_jcc_rel32_ph(b, JCC_E);
    jit_or_ri32(b, JREG_R10, 4);
    jit_patch_rel32(b, j_no_bc, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    jit_shl_ri32(b, JREG_RCX, 4U);
    jit_or_rr32(b, JREG_R10, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_shl_ri32(b, JREG_RAX, 16U);
    jit_or_rr32(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_R8, JREG_R10);

    jit_mov_rm32(b, JREG_R9, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons));
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_zero_b = jit_jcc_rel32_ph(b, JCC_E);

    jit_mov_ri32(b, JREG_RDI, 0U);
    jit_lea_disp64(b, JREG_R11, JREG_R13, (int32_t)offsetof(FrameThrowerCard, boards));
    jit_lea_disp64(b, JREG_RDX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx));

    uint32_t loop_top = b->pos;
    /* Skip src_slot */
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 4U);
    jit_and_ri32(b, JREG_RAX, 0x0F);
    jit_cmp_rr32(b, JREG_RDI, JREG_RAX);
    uint32_t j_next0 = jit_jcc_rel32_ph(b, JCC_E);

    /* Require target board FT_IB_ENABLE */
    jit_test_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, interboard_ctrl), FT_IB_ENABLE);
    uint32_t j_next1 = jit_jcc_rel32_ph(b, JCC_E);

    /* Match broadcast or dst_c == target component */
    jit_test_ri32(b, JREG_R8, 4U);
    uint32_t j_match = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_RAX, JREG_R11, (int32_t)offsetof(PhotonBoard, main_control));
    jit_shr_ri32(b, JREG_RAX, (uint8_t)FT_MC_COMPONENT_SHIFT);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    uint32_t j_next2 = jit_jcc_rel32_ph(b, JCC_NE);

    jit_patch_rel32(b, j_match, b->pos);
    /* Push val into q = (FtP3SlotFifo *)rdx */
    jit_movzx_rm16(b, JREG_RAX, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, tail));
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_shr_ri32(b, JREG_RCX, 16U);
    jb_mov_mr8_sib(b, JREG_RDX, JREG_RAX, 0U, (int32_t)offsetof(FtP3SlotFifo, data), JREG_RCX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, (int32_t)(FT_P3_RX_FIFO_CAP - 1U));
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, tail), JREG_RAX);

    jit_movzx_rm16(b, JREG_RAX, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count));
    jit_add_ri32(b, JREG_RAX, 1);
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count), JREG_RAX);

    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shl_r32_cl(b, JREG_RSI);
    jb_or_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask), JREG_RSI);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_not_full = jit_jcc_rel32_ph(b, JCC_B);
    jb_or_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_full_mask), JREG_RSI);
    jit_or_ri32(b, JREG_R8, 0x100);
    jit_patch_rel32(b, j_not_full, b->pos);

    /* Inline ft_asq_wake_idle(r11) */
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_parked), 0U);
    jit_mov_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_miss), 0U);
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_refresh_fp), 0U);
    jit_cmp_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.run_state), (int32_t)FT_RUN_IDLE_PARK);
    uint32_t j_wake_done = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_RAX, JREG_R11, (int32_t)offsetof(PhotonBoard, main_control));
    jit_and_ri32(b, JREG_RAX, (int32_t)(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    jit_cmp_ri32(b, JREG_RAX, (int32_t)(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    jit_mov_ri32(b, JREG_RCX, (uint32_t)FT_RUN_HALTED);
    jit_mov_ri32(b, JREG_RAX, (uint32_t)FT_RUN_RUNNING);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_RAX);
    jit_mov_mr32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.run_state), JREG_RCX);
    jit_patch_rel32(b, j_wake_done, b->pos);

    jit_patch_rel32(b, j_next0, b->pos);
    jit_patch_rel32(b, j_next1, b->pos);
    jit_patch_rel32(b, j_next2, b->pos);
    jit_add_ri64(b, JREG_R11, (int32_t)sizeof(PhotonBoard));
    jit_add_ri64(b, JREG_RDX, (int32_t)sizeof(FtP3SlotFifo));
    jit_add_ri32(b, JREG_RDI, 1);
    jit_cmp_rr32(b, JREG_RDI, JREG_R9);
    uint32_t j_back = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_back, loop_top);

    /* Cold recompute tx_ready only when any target FIFO reached full (64) */
    jit_test_ri32(b, JREG_R8, 0x100U);
    uint32_t j_no_recomp = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jb_call_fn(b, (uintptr_t)ft_p3_recompute_tx_ready);
    jit_add_ri64(b, JREG_RSP, 40);

    jit_patch_rel32(b, j_no_recomp, b->pos);
    jit_patch_rel32(b, j_ret_early, b->pos);
    jit_patch_rel32(b, j_zero_b, b->pos);
    jit_ret(b);
    return off;
}

/* Emit pure-GPR in-slab P3 RX stub: IN %r12=pb, %r13=card, %rbx=asq; OUT %eax=byte */
static uint32_t emit_stub_p3_recv_byte(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256);
    uint32_t j_at_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256U);
    jit_patch_rel32(b, j_at_ok, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    jb_imul_rri64(b, JREG_RDX, JREG_RCX, (int32_t)sizeof(FtP3SlotFifo));
    jit_lea_sib64(b, JREG_RDX, JREG_R13, JREG_RDX, 0U, (int32_t)offsetof(FrameThrowerCard, p3.rx));

    jit_movzx_rm16(b, JREG_R8, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count));
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_underflow = jit_jcc_rel32_ph(b, JCC_E);

    jit_movzx_rm16(b, JREG_R9, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, head));
    jb_movzx_rm8_sib(b, JREG_RAX, JREG_RDX, JREG_R9, 0U, (int32_t)offsetof(FtP3SlotFifo, data));
    jit_add_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, (int32_t)(FT_P3_RX_FIFO_CAP - 1U));
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, head), JREG_R9);

    jit_lea_disp32(b, JREG_R10, JREG_R8, -1);
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count), JREG_R10);

    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_ne = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask), JREG_R11);
    jit_patch_rel32(b, j_ne, b->pos);

    jit_cmp_ri32(b, JREG_R8, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_not_was_full = jit_jcc_rel32_ph(b, JCC_B);
    jit_cmp_ri32(b, JREG_R10, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_still_full = jit_jcc_rel32_ph(b, JCC_AE);

    /* Cold path: transitioned from full -> non-full */
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_full_mask), JREG_R11);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jb_call_fn(b, (uintptr_t)ft_p3_recompute_tx_ready);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 32);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);

    jit_patch_rel32(b, j_not_was_full, b->pos);
    jit_patch_rel32(b, j_still_full, b->pos);
    jit_ret(b);

    /* Cold underflow path -> exact C hazard recording */
    jit_patch_rel32(b, j_underflow, b->pos);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jit_mov_rr64(b, C_ARG1, JREG_R12);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_p3_recv_byte);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);
    return off;
}

/* Emit pure-GPR in-slab 3-stage Photon pixel multiplier & soft-matte advance stub:
 *   IN: %eax = val (0..255), %ecx = mult_dst (1=fg, 2=bg, 3=matte), %rbx = &pb->asq
 *   Clobbers: %rax, %rcx, %rdx, %r8, %r9, %r10, %r11
 *   Matches ft_dp_execute_pixel_path + ft_asq_recompute_pixel_mult + ft_asq_fudge_prod bit-exactly. */
static uint32_t emit_stub_pix_mult_advance(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    /* Stage 2 <- Stage 1 */
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s1));
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s2), JREG_R8);
    jit_movzx_rm8(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d1));
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d2), JREG_R9);

    /* Stage 1 <- (fg - bg) * matte; pix_bg_d1 <- bg */
    jit_movzx_rm8(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_fg));
    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg));
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d1), JREG_R10);
    jit_sub_rr32(b, JREG_RDX, JREG_R10);
    jit_movzx_rm8(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_matte));
    jb_imul_rr32(b, JREG_RDX, JREG_R11);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s1), JREG_RDX);

    /* Stage 0 <- new operand (fg / bg / matte) */
    jit_cmp_ri32(b, JREG_RCX, 1);
    uint32_t j_not_fg = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_fg), JREG_RAX);
    uint32_t j_dst0 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_fg, b->pos);
    jit_cmp_ri32(b, JREG_RCX, 2);
    uint32_t j_not_bg = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg), JREG_RAX);
    uint32_t j_dst1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_bg, b->pos);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_matte), JREG_RAX);

    jit_patch_rel32(b, j_dst0, b->pos);
    jit_patch_rel32(b, j_dst1, b->pos);

    /* pix_mult_prod = ((uint32_t)prod1 & 0xFFFFU) | ((prod1 < 0) ? 0x80000000U : 0U) */
    jit_mov_rr32(b, JREG_R10, JREG_RDX);
    jit_and_ri32(b, JREG_R10, (int32_t)UINT32_C(0x80000000));
    jit_and_ri32(b, JREG_RDX, 0xFFFF);
    jit_or_rr32(b, JREG_RDX, JREG_R10);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod), JREG_RDX);

    /* fudged2 = ft_asq_fudge_prod(prod2 = r8d); soft_matte_sum = (fudged2 + bg_d2) & 0xFF */
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 7U);
    jit_and_ri32(b, JREG_RAX, 0x1FF); /* corr */
    jit_mov_ri32(b, JREG_RCX, 0U);
    jit_mov_ri32(b, JREG_RDX, 0xFF00U);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_L, JREG_RCX, JREG_RDX); /* neg_bias = (prod2 < 0) ? 0xFF00 : 0 */
    jit_add_rr32(b, JREG_RAX, JREG_R8);
    jit_add_rr32(b, JREG_RAX, JREG_RCX);
    jit_sar_ri32(b, JREG_RAX, 8U);
    jit_and_ri32(b, JREG_RAX, 0xFF); /* fudged & 0xFF */

    jit_mov_rr32(b, JREG_R10, JREG_R8);
    jit_and_ri32(b, JREG_R10, (int32_t)UINT32_C(0x80000000));
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_or_rr32(b, JREG_RDX, JREG_R10);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod_fudged), JREG_RDX);

    jit_add_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, soft_matte_sum), JREG_RAX);
    jit_ret(b);
    return off;
}

/* Inline helper: push 8-bit val_reg into 2-entry elastic pix_buf ring (clobbers rcx, r10) */
static void emit_pix_ring_push(IvoryJitBuf *b, int32_t off_buf, int32_t off_wr,
                               int32_t off_rd, int32_t off_cnt,
                               JitReg val_reg, JitReg ram_mode_reg) {
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, off_wr);
    jit_movzx_rm8(b, JREG_R10, JREG_R12, off_cnt);
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_no_init0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_no_init1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_R10, ram_mode_reg);
    jit_xor_ri32(b, JREG_R10, 1);
    jb_mov_mr8(b, JREG_R12, off_rd, JREG_R10);
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_patch_rel32(b, j_no_init0, b->pos);
    jit_patch_rel32(b, j_no_init1, b->pos);

    jit_and_ri32(b, JREG_RCX, 1);
    jb_mov_mr8_sib(b, JREG_R12, JREG_RCX, 0U, off_buf, val_reg);
    jit_xor_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, off_wr, JREG_RCX);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_cnt_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_R10, 1);
    jb_mov_mr8(b, JREG_R12, off_cnt, JREG_R10);
    jit_patch_rel32(b, j_cnt_ok, b->pos);
}

/* Emit AVX-512VL FIFO pop + vptestmd 8-plane extract + elastic pixel ring push stub.
 * IN: %eax = pop_sd(1) | (pop_msk<<1) | (req_row_open<<2) | (dp_addr_byte<<8) | (detail<<16) */
static uint32_t emit_stub_avx512_pop_pix_buf(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;
    uint32_t slow_jumps[8];
    uint32_t n_slow = 0U;

    jit_test_ri32(b, JREG_RAX, 4U);
    uint32_t j_no_ro = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_no_ro, b->pos);

    /* r8d = ram_mode (0|1), r9d = ram_word (0..7), r10 = now */
    jit_mov_rm32(b, JREG_R8, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl));
    jit_and_ri32(b, JREG_R8, (int32_t)FT_DP_DRAW_RAM_MODE);
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_shr_ri32(b, JREG_R9, 13U);
    jit_and_ri32(b, JREG_R9, 7);
    jit_mov_rm64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count));

    /* Timing hazard pre-checks (NEVER mutate state before all checks pass!) */
    jit_test_ri32(b, JREG_RAX, 1U);
    uint32_t j_chk_no_sd = jit_jcc_rel32_ph(b, JCC_E);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
    jit_and_ri32(b, JREG_RDX, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RDX, JREG_R9); /* edx = s_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RDX);
    uint32_t j_s_ok = jit_jcc_rel32_ph(b, JCC_AE); /* CF==0 -> not valid */
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RDX, 3U, (int32_t)offsetof(PhotonBoard, dp.src_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_s_ok, b->pos);

    jit_movzx_rm8(b, JREG_RSI, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr));
    jit_and_ri32(b, JREG_RSI, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RSI, JREG_R9); /* esi = d_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RSI);
    uint32_t j_d_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RSI, 3U, (int32_t)offsetof(PhotonBoard, dp.dst_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_d_ok, b->pos);
    jit_patch_rel32(b, j_chk_no_sd, b->pos);

    jit_test_ri32(b, JREG_RAX, 2U);
    uint32_t j_chk_no_msk = jit_jcc_rel32_ph(b, JCC_E);
    jit_movzx_rm8(b, JREG_RDI, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr));
    jit_and_ri32(b, JREG_RDI, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RDI, JREG_R9); /* edi = m_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RDI);
    uint32_t j_m_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RDI, 3U, (int32_t)offsetof(PhotonBoard, dp.mask_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_m_ok, b->pos);
    jit_patch_rel32(b, j_chk_no_msk, b->pos);

    /* Broadcast (1U << (dp_addr_byte & 31)) into ymm20 for 1-insn vptestmd bitplane gather! */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 8U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    evex_vpbroadcastd_rkz(b, JYMM_20, JK_0, false, JREG_R11);

    /* Execute pop_sd */
    jit_test_ri32(b, JREG_RAX, 1U);
    uint32_t j_do_no_sd = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_sd_ram0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_push_valid), JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid), JREG_R11);
    jit_patch_rel32(b, j_sd_ram0, b->pos);

    jit_mov_rr32(b, JREG_R10, JREG_RDX);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.src_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_cnt),
                       JREG_R11, JREG_R8);

    jit_mov_rr32(b, JREG_R10, JREG_RSI);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.dst_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_cnt),
                       JREG_R11, JREG_R8);

    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_sd_ram1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_RDX, 1);
    jit_and_ri32(b, JREG_RDX, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr), JREG_RDX);
    jit_add_ri32(b, JREG_RSI, 1);
    jit_and_ri32(b, JREG_RSI, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr), JREG_RSI);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_sc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_count), JREG_RCX);
    jit_patch_rel32(b, j_sc0, b->pos);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_dc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count), JREG_RCX);
    jit_patch_rel32(b, j_dc0, b->pos);
    jit_patch_rel32(b, j_sd_ram1, b->pos);
    jit_patch_rel32(b, j_do_no_sd, b->pos);

    /* Execute pop_msk */
    jit_test_ri32(b, JREG_RAX, 2U);
    uint32_t j_do_no_msk = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_msk_ram0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_push_valid), JREG_R11);
    jit_patch_rel32(b, j_msk_ram0, b->pos);

    jit_mov_rr32(b, JREG_R10, JREG_RDI);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.mask_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_cnt),
                       JREG_R11, JREG_R8);

    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_msk_ram1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_and_ri32(b, JREG_RDI, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr), JREG_RDI);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_mc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_count), JREG_RCX);
    jit_patch_rel32(b, j_mc0, b->pos);
    jit_patch_rel32(b, j_msk_ram1, b->pos);
    jit_patch_rel32(b, j_do_no_msk, b->pos);
    jit_ret(b);

    /* Cold hazard path -> exact C recording + pop */
    for (uint32_t i = 0U; i < n_slow; i++) {
        jit_patch_rel32(b, slow_jumps[i], b->pos);
    }
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr32(b, C_ARG2, JREG_RAX);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jit_mov_rr64(b, C_ARG1, JREG_R12);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_pop_pix_buf_slow);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);
    return off;
}

/* Emit universal AVX-512VL CAS-write stub (PIXEL, STRIP, 8BIT_COMP, FILL-*, all 256 alu8).
 * IN: %eax=dp_mem_addr (u_dp_agen applied), %ecx=bus_data, %edx=sub_flags (bit 0x10==0),
 *     %esi=dp_addr_byte, %r12=pb, %r13=card, %rbx=asq. */
static uint32_t emit_stub_avx512_cas_write(IvoryJitBuf *b, const FtAsqJit *jit,
                                           uint32_t off_ternlog_tbl, uint32_t off_pop_pix_buf) {
    jb_align16(b);
    uint32_t off = b->pos;
    uint32_t slow_jumps[12];
    uint32_t n_slow = 0U;

    /* Phase 1: Bail checks (MUST NOT modify eax, ecx, edx, esi!) */
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jb_cmp_mi64_zero(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);

    /* Select &pb->dp.cached_ctx[proc] -> %r8 */
    jit_lea_disp64(b, JREG_R8, JREG_R12,
                   (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 2U * sizeof(FtDpCachedCtx)));
    jit_lea_disp64(b, JREG_R9, JREG_R12,
                   (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 3U * sizeof(FtDpCachedCtx)));
    jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 27);
    jit_cmov_rr64(b, JCC_NE, JREG_R8, JREG_R9);

    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, folded), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 2U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);

    /* Mode dispatch check: allow {PIXEL(4), STRIP(5), 8BIT_COMP(6)} and {FILL_*(13..15)} */
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_shr_ri32(b, JREG_R9, 28U);
    jit_lea_disp32(b, JREG_R10, JREG_R9, -4);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_mode_ok0 = jit_jcc_rel32_ph(b, JCC_BE);
    jit_cmp_ri32(b, JREG_R9, 13);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_mode_ok0, b->pos);

    /* Phase 2: Mode-specific word_idx (rdi), pix_mask (r10d), and src (ymm16) */
    uint32_t j_src_ready[8];
    uint32_t n_src_ready = 0U;
    uint32_t j_src_nonzero[6];
    uint32_t n_src_nonzero = 0U;

    /* Check STRIP (5) first (hottest) */
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_STRIP);
    uint32_t j_not_strip = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_ri32(b, JREG_R10, UINT32_C(0xFFFFFFFF));
    jit_test_ri32(b, JREG_RDX, 0x23U);
    uint32_t j_strip_interior = jit_jcc_rel32_ph(b, JCC_E);
    /* Edge-masked STRIP: exact ft_dp_strip_pixel_mask */
    jit_mov_rr32(b, JREG_R9, JREG_RCX); /* save bus_data */
    jit_and_ri32(b, JREG_RAX, 31);
    jit_mov_rm32(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
    jit_and_ri32(b, JREG_R11, (int32_t)(UINT32_C(1) << 19)); /* x_back */
    jit_test_ri32(b, JREG_RDX, 2U);
    uint32_t j_have_f = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RAX, 0U);
    jit_mov_ri32(b, JREG_RCX, 31U);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    jb_cmov_rr32(b, JCC_NE, JREG_RAX, JREG_RCX);
    jit_patch_rel32(b, j_have_f, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_last_edge));
    jit_and_ri32(b, JREG_RCX, 31);
    jit_test_ri32(b, JREG_RDX, 0x21U);
    uint32_t j_have_l = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RCX, 31U);
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    jb_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_R10);
    jit_patch_rel32(b, j_have_l, b->pos);

    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_no_xswap = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_patch_rel32(b, j_no_xswap, b->pos);

    jit_mov_ri32(b, JREG_R10, 0U);
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    uint32_t j_strip_empty = jit_jcc_rel32_ph(b, JCC_A);
    jit_sub_rr32(b, JREG_RCX, JREG_RAX);
    jit_add_ri32(b, JREG_RCX, 1); /* width in 1..32 */
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r64_cl(b, JREG_R10);
    jit_sub_ri64(b, JREG_R10, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX); /* lo */
    jb_shl_r32_cl(b, JREG_R10);
    jit_patch_rel32(b, j_strip_empty, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_R9); /* restore bus_data */
    jit_patch_rel32(b, j_strip_interior, b->pos);
    uint32_t j_strip_src = jit_jmp_rel32_ph(b);

    /* PIXEL (4) */
    jit_patch_rel32(b, j_not_strip, b->pos);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_PIXEL);
    uint32_t j_not_pixel = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r32_cl(b, JREG_R10);
    jit_mov_rr32(b, JREG_RCX, JREG_R9);

    /* Shared src_sel==0 loader for PIXEL & STRIP */
    jit_patch_rel32(b, j_strip_src, b->pos);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
    uint32_t j_ps_bus = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ps_bus, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons), 1);
    uint32_t j_ps_1b = jit_jcc_rel32_ph(b, JCC_BE);
    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control));
    jit_shr_ri32(b, JREG_RCX, (uint8_t)FT_MC_COMPONENT_SHIFT);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_shl_ri32(b, JREG_RCX, 3U);
    jb_shr_r32_cl(b, JREG_RAX);
    jit_patch_rel32(b, j_ps_1b, b->pos);
    vex_kmovb_kr(b, JK_1, JREG_RAX);
    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* 8BIT_COMP (6) */
    jit_patch_rel32(b, j_not_pixel, b->pos);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_8BIT_COMP);
    uint32_t j_not_8comp = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r32_cl(b, JREG_R10);
    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
    uint32_t j_8c_bus = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_8c_bus, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
    jit_shr_ri32(b, JREG_RCX, 22U);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_shl_ri32(b, JREG_RCX, 3U);
    jb_shr_r32_cl(b, JREG_RAX);
    vex_kmovb_kr(b, JK_1, JREG_RAX);
    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* FILL_EXPAND (13), FILL_MASK (14), FILL_INVERSE (15) (all !folded) */
    jit_patch_rel32(b, j_not_8comp, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_FILL_EXPAND);
    uint32_t j_not_fexp = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_R10, UINT32_C(0xFFFFFFFF));
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vpbroadcastd_rkz(b, JYMM_16, JK_0, false, JREG_RCX);
    evex_vmovdqa32_rm(b, JYMM_17, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_a_planes));
    evex_vpternlogd_rrm(b, JYMM_16, JYMM_17, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes), 0xCAU);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_fexp, b->pos);
    jit_mov_rr32(b, JREG_R10, JREG_RCX);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_FILL_INVERSE);
    uint32_t j_fmask = jit_jcc_rel32_ph(b, JCC_NE);
    jit_not_r32(b, JREG_R10);
    jit_patch_rel32(b, j_fmask, b->pos);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_a_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* src_sel != 0 (either 3 = src_fifo[idx] or 1 = zeros) */
    for (uint32_t i = 0U; i < n_src_nonzero; i++) {
        jit_patch_rel32(b, j_src_nonzero[i], b->pos);
    }
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 3U);
    uint32_t j_src_zero = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 5U);
    jit_and_ri32(b, JREG_RAX, 7);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
    jit_and_ri32(b, JREG_RCX, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RAX, JREG_RCX);
    jit_shl_ri32(b, JREG_RAX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_16, JREG_R12, JREG_RAX, 0U, (int32_t)offsetof(PhotonBoard, dp.src_fifo));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_src_zero, b->pos);
    evex_vpxord_rrr(b, JYMM_16, JYMM_16, JYMM_16);

    /* Phase 3: ALU + Masked/Overwrite VRAM store + Dirty + Telemetry + Optional Post-Pop */
    for (uint32_t i = 0U; i < n_src_ready; i++) {
        jit_patch_rel32(b, j_src_ready[i], b->pos);
    }
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_pix_mask_zero = jit_jcc_rel32_ph(b, JCC_E);

    /* r9 = pb->vram + (word_idx << 5) */
    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_R9, JREG_RAX);

    /* Evaluate 3-arg alu8 via 2 KiB 256-entry vpternlogd RX stub table (skip if SETA 0x55!) */
    jit_movzx_rm8(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8));
    jit_cmp_ri32(b, JREG_RAX, 0x55);
    uint32_t j_alu_seta = jit_jcc_rel32_ph(b, JCC_E);

    /* ymm18 = dst_operand (vram_word or dst_fifo[dst_idx]) */
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, dst_sel), 0U);
    uint32_t j_dst_fifo = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_rm(b, JYMM_18, JREG_R9, 0);
    uint32_t j_dst_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dst_fifo, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 5U);
    jit_and_ri32(b, JREG_RCX, 7);
    jit_movzx_rm8(b, JREG_R11, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr));
    jit_and_ri32(b, JREG_R11, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_R11);
    jit_shl_ri32(b, JREG_RCX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_18, JREG_R12, JREG_RCX, 0U, (int32_t)offsetof(PhotonBoard, dp.dst_fifo));
    jit_patch_rel32(b, j_dst_done, b->pos);

    /* ymm19 = msk_operand (mask_fifo[msk_idx] or expanded ext_mask_reg) */
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, mask_sel), 0U);
    uint32_t j_msk_fifo = jit_jcc_rel32_ph(b, JCC_NE);
    vex_kmovb_km(b, JK_1, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.ext_mask_reg));
    evex_vpmovm2d_rk(b, JYMM_19, JK_1);
    uint32_t j_msk_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_msk_fifo, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 5U);
    jit_and_ri32(b, JREG_RCX, 7);
    jit_movzx_rm8(b, JREG_R11, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr));
    jit_and_ri32(b, JREG_R11, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_R11);
    jit_shl_ri32(b, JREG_RCX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_19, JREG_R12, JREG_RCX, 0U, (int32_t)offsetof(PhotonBoard, dp.mask_fifo));
    jit_patch_rel32(b, j_msk_done, b->pos);

    /* Call 8-byte stub at stub_ternlog_tbl[alu8 * 8]: vpternlogd ymm16, ymm18, ymm19, perm(alu8); ret */
    jit_mov_ri64(b, JREG_R11, (uint64_t)(uintptr_t)(jit->arena_base + off_ternlog_tbl));
    jit_lea_sib64(b, JREG_R11, JREG_R11, JREG_RAX, 3U, 0);
    jit_call_r(b, JREG_R11);

    jit_patch_rel32(b, j_alu_seta, b->pos);

    /* Store ymm16 to [r9]: direct store if overwrite_all, else fused 1-insn vpternlogd 0xCA RMW! */
    jit_movzx_rm8(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, plane_ena));
    jit_cmp_ri32(b, JREG_R10, -1);
    uint32_t j_rmw0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_ri32(b, JREG_RAX, 0xFF);
    uint32_t j_rmw1 = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_16);
    uint32_t j_store_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_rmw0, b->pos);
    jit_patch_rel32(b, j_rmw1, b->pos);
    vex_kmovb_kr(b, JK_2, JREG_RAX);
    evex_vpbroadcastd_rkz(b, JYMM_17, JK_2, true, JREG_R10);
    evex_vpternlogd_rrm(b, JYMM_17, JYMM_16, JREG_R9, 0, 0xCAU);
    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_17);

    jit_patch_rel32(b, j_store_done, b->pos);

    /* Mark dirty page: vram_page = word_idx >> 7 (FT_PAGE_OFF_VRAM == 0) */
    jit_shr_ri32(b, JREG_RDI, 7U);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_shr_ri32(b, JREG_RDI, 6U);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r64_cl(b, JREG_R11);
    jb_or_mr64_sib(b, JREG_R12, JREG_RDI, 3U, (int32_t)offsetof(PhotonBoard, bulk_dirty), JREG_R11);
    jb_add_mi64_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_writes), 1);
    jb_mov_mi8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_dirty), 1U);
    jb_add_mi32_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, dirty_seq), 1);

    jit_patch_rel32(b, j_pix_mask_zero, b->pos);

    /* Idle-poll clear if intr_level == 0 */
    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
    uint32_t j_no_ip = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jit_patch_rel32(b, j_no_ip, b->pos);

    /* Optional post-write pop_sd/pop_msk -> tail-jump to stub_avx512_pop_pix_buf! */
    jit_test_ri32(b, JREG_RDX, 0x0CU);
    uint32_t j_ret_ok = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_shr_ri32(b, JREG_RAX, 3U);
    jit_and_ri32(b, JREG_RAX, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_shr_ri32(b, JREG_RCX, 1U);
    jit_and_ri32(b, JREG_RCX, 2);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_or_ri32(b, JREG_RAX, 4); /* require_row_open */
    jit_shl_ri32(b, JREG_RSI, 8U);
    jit_or_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RDX, 0x0F);
    jit_shl_ri32(b, JREG_RDX, 16U);
    jit_or_rr32(b, JREG_RAX, JREG_RDX);
    uint32_t j_tail_pop = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_tail_pop, off_pop_pix_buf);

    jit_patch_rel32(b, j_ret_ok, b->pos);
    jit_ret(b);

    /* Cold C fallback for folded / src_sel==2 / invalid ctx / exotic modes */
    for (uint32_t i = 0U; i < n_slow; i++) {
        jit_patch_rel32(b, slow_jumps[i], b->pos);
    }
    jit_sub_ri64(b, JREG_RSP, 56);
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDX);
    jit_mov_mr32(b, JREG_RSP, 40, JREG_RSI);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_mov_rr64(b, JREG_RDX, JREG_R12);
    jit_mov_rr64(b, JREG_RCX, JREG_R13);
#else
    jit_mov_rr32(b, JREG_R9, JREG_RSI);
    jit_mov_rr32(b, JREG_R8, JREG_RDX);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_mov_rr64(b, JREG_RSI, JREG_R12);
    jit_mov_rr64(b, JREG_RDI, JREG_R13);
#endif
    jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_write);
    jit_add_ri64(b, JREG_RSP, 56);
    jit_ret(b);
    return off;
}

/* Emit Src or Mask 64->32 8-plane funnel shift + FIFO push helper inside cas_read_push stub.
 * IN: ymm16 = cur_planes, r11 = asq->cycle_count, r12 = pb. */
static void emit_avx512_funnel_fifo_push(IvoryJitBuf *b, bool has_vbmi2,
                                         int32_t off_ignore, int32_t off_saved,
                                         int32_t off_shift, int32_t off_fifo,
                                         int32_t off_push_cyc, int32_t off_push_valid,
                                         int32_t off_wr_ptr, int32_t off_count,
                                         int32_t off_last_push) {
    jit_cmp_mi8(b, JREG_R12, off_ignore, 0U);
    uint32_t j_no_ign = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_mr(b, JREG_R12, off_saved, JYMM_16);
    jb_mov_mi8(b, JREG_R12, off_ignore, 0U);
    jit_mov_mr64(b, JREG_R12, off_last_push, JREG_R11);
    uint32_t j_ign_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_no_ign, b->pos);
    evex_vmovdqa32_rm(b, JYMM_17, JREG_R12, off_saved); /* ymm17 = prev */
    evex_vmovdqa32_mr(b, JREG_R12, off_saved, JYMM_16); /* saved = cur */

    jit_mov_rm32(b, JREG_RAX, JREG_R12, off_shift);
    jit_and_ri32(b, JREG_RAX, 63);
    jit_test_ri32(b, JREG_RAX, 32U);
    uint32_t j_no_swap = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rr(b, JYMM_20, JYMM_16);
    evex_vmovdqa32_rr(b, JYMM_16, JYMM_17);
    evex_vmovdqa32_rr(b, JYMM_17, JYMM_20);
    jit_patch_rel32(b, j_no_swap, b->pos);

    if (has_vbmi2) {
        /* 1-instruction 64->32 8-plane funnel shift for all 64 shifts (0..63)! */
        evex_vpbroadcastd_rkz(b, JYMM_18, JK_0, false, JREG_RAX);
        evex_vpshldvd_rrr(b, JYMM_16, JYMM_17, JYMM_18);
    } else {
        jit_and_ri32(b, JREG_RAX, 31);
        jit_mov_ri32(b, JREG_RDX, 32U);
        jit_sub_rr32(b, JREG_RDX, JREG_RAX);
        evex_vpbroadcastd_rkz(b, JYMM_18, JK_0, false, JREG_RAX);
        evex_vpbroadcastd_rkz(b, JYMM_19, JK_0, false, JREG_RDX);
        evex_vpsllvd_rrr(b, JYMM_16, JYMM_16, JYMM_18);
        evex_vpsrlvd_rrr(b, JYMM_17, JYMM_17, JYMM_19);
        evex_vpord_rrr(b, JYMM_16, JYMM_16, JYMM_17);
    }

    jit_movzx_rm8(b, JREG_RAX, JREG_R12, off_wr_ptr);
    jit_and_ri32(b, JREG_RAX, 7);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shl_ri32(b, JREG_RDX, 5U);
    evex_vmovdqa32_mr_sib(b, JREG_R12, JREG_RDX, 0U, off_fifo, JYMM_16);
    jit_mov_mr64_sib(b, JREG_R12, JREG_RAX, 3U, off_push_cyc, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_ri32(b, JREG_RDX, 1U);
    jb_shl_r32_cl(b, JREG_RDX);
    jb_or_mr8(b, JREG_R12, off_push_valid, JREG_RDX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, 7);
    jb_mov_mr8(b, JREG_R12, off_wr_ptr, JREG_RAX);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, off_count);
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_DP_FIFO_DEPTH);
    uint32_t j_cnt_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_RDX, 1);
    jb_mov_mr8(b, JREG_R12, off_count, JREG_RDX);
    jit_patch_rel32(b, j_cnt_ok, b->pos);
    jit_mov_mr64(b, JREG_R12, off_last_push, JREG_R11);

    jit_patch_rel32(b, j_ign_done, b->pos);
}

/* Emit AVX-512VL CAS-read FIFO push stub (sub == 1 Src, 2 Mask, 3 Dst).
 * IN: %eax=mem_addr, %ecx=sub(1..3), %edx=dp_addr_byte, %esi=u_dp_agen, %r12=pb, %r13=card, %rbx=asq */
static uint32_t emit_stub_avx512_cas_read_push(IvoryJitBuf *b, bool has_vbmi2) {
    jb_align16(b);
    uint32_t off = b->pos;

    /* Bail checks (MUST NOT modify eax, ecx, edx, esi!) */
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
    uint32_t j_slow0 = jit_jcc_rel32_ph(b, JCC_E);
    jb_cmp_mi64_zero(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    uint32_t j_slow1 = jit_jcc_rel32_ph(b, JCC_E);

    /* Compute word_idx = (mem_addr >> sh) & 0x3FFFF via mode shift nibble table 0x55551234 */
    jit_mov_rr32(b, JREG_R10, JREG_RCX); /* save sub */
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_shr_ri32(b, JREG_R8, 28U);
    jit_mov_ri32(b, JREG_R9, 0U);
    jit_cmp_ri32(b, JREG_R8, 8);
    uint32_t j_sh_zero = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_shl_ri32(b, JREG_RCX, 2U);
    jit_mov_ri32(b, JREG_R9, UINT32_C(0x55551234));
    jb_shr_r32_cl(b, JREG_R9);
    jit_and_ri32(b, JREG_R9, 7);
    jit_patch_rel32(b, j_sh_zero, b->pos);

    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jb_shr_r32_cl(b, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);

    /* Load 8-plane VRAM word -> ymm16 and update dp->prev_read */
    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    jit_shl_ri64(b, JREG_RDI, 5U);
    jit_add_rr64(b, JREG_R9, JREG_RDI);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R9, 0);
    evex_vmovdqa32_mr(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.prev_read), JYMM_16);

    jit_mov_rm64(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count));

    jit_cmp_ri32(b, JREG_R10, 3);
    uint32_t j_dst = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_mask = jit_jcc_rel32_ph(b, JCC_E);

    /* sub == 1: Src FIFO push */
    emit_avx512_funnel_fifo_push(b, has_vbmi2,
                                 (int32_t)offsetof(PhotonBoard, dp.src_ignore_first),
                                 (int32_t)offsetof(PhotonBoard, dp.src_saved),
                                 (int32_t)offsetof(PhotonBoard, dp.src_shift),
                                 (int32_t)offsetof(PhotonBoard, dp.src_fifo),
                                 (int32_t)offsetof(PhotonBoard, dp.src_push_cyc),
                                 (int32_t)offsetof(PhotonBoard, dp.src_push_valid),
                                 (int32_t)offsetof(PhotonBoard, dp.src_wr_ptr),
                                 (int32_t)offsetof(PhotonBoard, dp.src_count),
                                 (int32_t)offsetof(PhotonBoard, dp.last_src_push_cycle));
    uint32_t j_fin0 = jit_jmp_rel32_ph(b);

    /* sub == 2: Mask FIFO push */
    jit_patch_rel32(b, j_mask, b->pos);
    emit_avx512_funnel_fifo_push(b, has_vbmi2,
                                 (int32_t)offsetof(PhotonBoard, dp.mask_ignore_first),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_saved),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_shift),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_fifo),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_push_cyc),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_push_valid),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_wr_ptr),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_count),
                                 (int32_t)offsetof(PhotonBoard, dp.last_mask_push_cycle));
    uint32_t j_fin1 = jit_jmp_rel32_ph(b);

    /* sub == 3: Dst FIFO direct push */
    jit_patch_rel32(b, j_dst, b->pos);
    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_wr_ptr));
    jit_and_ri32(b, JREG_RAX, 7);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shl_ri32(b, JREG_RDX, 5U);
    evex_vmovdqa32_mr_sib(b, JREG_R12, JREG_RDX, 0U, (int32_t)offsetof(PhotonBoard, dp.dst_fifo), JYMM_16);
    jit_mov_mr64_sib(b, JREG_R12, JREG_RAX, 3U, (int32_t)offsetof(PhotonBoard, dp.dst_push_cyc), JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_ri32(b, JREG_RDX, 1U);
    jb_shl_r32_cl(b, JREG_RDX);
    jb_or_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid), JREG_RDX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_wr_ptr), JREG_RAX);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count));
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_DP_FIFO_DEPTH);
    uint32_t j_dcnt = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_RDX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count), JREG_RDX);
    jit_patch_rel32(b, j_dcnt, b->pos);
    jit_mov_mr64(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.last_dst_push_cycle), JREG_R11);

    jit_patch_rel32(b, j_fin0, b->pos);
    jit_patch_rel32(b, j_fin1, b->pos);
    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
    uint32_t j_no_ip = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jit_patch_rel32(b, j_no_ip, b->pos);
    jit_ret(b);

    /* Cold C fallback if VRAM not planar / NULL */
    jit_patch_rel32(b, j_slow0, b->pos);
    jit_patch_rel32(b, j_slow1, b->pos);
    jit_sub_ri64(b, JREG_RSP, 56);
    jit_or_ri32(b, JREG_RCX, 0x20);
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDX);
    jit_mov_mr32(b, JREG_RSP, 40, JREG_RSI);
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_mov_rr32(b, JREG_R8, JREG_RCX);
    jit_mov_rr64(b, JREG_RDX, JREG_R12);
    jit_mov_rr64(b, JREG_RCX, JREG_R13);
#else
    jit_mov_rr32(b, JREG_R9, JREG_RSI);
    jit_mov_rr32(b, JREG_R8, JREG_RDX);
    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr64(b, JREG_RSI, JREG_R12);
    jit_mov_rr64(b, JREG_RDI, JREG_R13);
#endif
    jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_read);
    jit_add_ri64(b, JREG_RSP, 56);
    jit_ret(b);
    return off;
}

static bool ft_asq_jit_probe_wx(void) {
    void *p = emu_os_jit_reserve(4096U);
    if (p == NULL) {
        return false;
    }
    if (!emu_os_jit_commit_rw(p, 4096U)) {
        emu_os_jit_release(p, 4096U);
        return false;
    }
    static const uint8_t k_probe[6] = { 0xB8U, 0x5AU, 0x00U, 0x00U, 0x00U, 0xC3U };
    memcpy(p, k_probe, sizeof(k_probe));
    if (!emu_os_jit_protect_rx(p, 4096U)) {
        emu_os_jit_release(p, 4096U);
        return false;
    }
    typedef uint32_t (*ProbeFn)(void);
    ProbeFn fn = NULL;
    memcpy(&fn, &p, sizeof(fn));
    uint32_t res = fn();
    emu_os_jit_release(p, 4096U);
    return res == 0x5AU;
}

static bool ft_asq_jit_emit_stubs(FtAsqJit *jit) {
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* 1. enter_fn(FtAsqJitCtx *ctx, const void *entry_code) */
    uint32_t off_enter = b->pos;
    jit_push(b, JREG_RBX);
    jit_push(b, JREG_RBP);
    jit_push(b, JREG_R12);
    jit_push(b, JREG_R13);
    jit_push(b, JREG_R14);
    jit_push(b, JREG_R15);
#if defined(_WIN32)
    jit_push(b, JREG_RDI);
    jit_push(b, JREG_RSI);
#endif
    jit_sub_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_RBP, JREG_RCX);
    jit_mov_rr64(b, JREG_RAX, JREG_RDX);
#else
    jit_mov_rr64(b, JREG_RBP, JREG_RDI);
    jit_mov_rr64(b, JREG_RAX, JREG_RSI);
#endif
    jit_mov_rm64(b, JREG_R13, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, card));
    jit_mov_rm64(b, JREG_R12, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, pb));
    jit_lea_disp64(b, JREG_RBX, JREG_R12, (int32_t)offsetof(PhotonBoard, asq));
    jit_mov_rm32(b, JREG_R14, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, safe_cycles));
    jit_mov_ri32(b, JREG_R15, 0U);
    jit_jmp_r(b, JREG_RAX);

    /* 2. Shared exit_common (%eax = exit_reason, %ecx = exit_pc) */
    jb_align16(b);
    uint32_t off_exit_common = b->pos;
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, spent), JREG_R15);
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, exit_pc), JREG_RCX);
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, exit_reason), JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_R15);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
#if defined(_WIN32)
    jit_pop(b, JREG_RSI);
    jit_pop(b, JREG_RDI);
#endif
    jit_pop(b, JREG_R15);
    jit_pop(b, JREG_R14);
    jit_pop(b, JREG_R13);
    jit_pop(b, JREG_R12);
    jit_pop(b, JREG_RBP);
    jit_pop(b, JREG_RBX);
    jit_ret(b);

    /* 3. Shared dispatch (%ecx = target_pc & 0x7FFF) */
    jb_align16(b);
    uint32_t off_dispatch = b->pos;
    jit_test_rr32(b, JREG_R14, JREG_R14);
    uint32_t j_bud = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm64(b, JREG_R8, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, entry_tbl));
    jit_mov_rm32_sib(b, JREG_RAX, JREG_R8, JREG_RCX, 2U, 0);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_ASQ_ENTRY_BAIL);
    uint32_t j_miss_or_bail = jit_jcc_rel32_ph(b, JCC_BE);
    jb_add_rm64(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, arena_base));
    jit_jmp_r(b, JREG_RAX);

    jit_patch_rel32(b, j_bud, b->pos);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
    uint32_t j_ex1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex1, off_exit_common);

    jit_patch_rel32(b, j_miss_or_bail, b->pos);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_is_bail = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_COMPILE_MISS);
    uint32_t j_ex2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex2, off_exit_common);

    jit_patch_rel32(b, j_is_bail, b->pos);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BAIL);
    uint32_t j_ex3 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex3, off_exit_common);

    /* 4. step1_batch4_fn(card, fns[4]) -> uint32_t (4 = all ok, 0..3 = first board that bailed) */
    jb_align16(b);
    uint32_t off_step1_batch4 = b->pos;
    jit_push(b, JREG_RBX);
    jit_push(b, JREG_RBP);
    jit_push(b, JREG_R12);
    jit_push(b, JREG_R13);
    jit_push(b, JREG_R14);
    jit_push(b, JREG_R15);
#if defined(_WIN32)
    jit_push(b, JREG_RDI);
    jit_push(b, JREG_RSI);
#endif
    jit_sub_ri64(b, JREG_RSP, 8); /* 16-byte align before CALL; step1 sub rsp, 104 re-aligns after CALL */
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_R13, JREG_RCX);
    jit_mov_rr64(b, JREG_RBP, JREG_RDX);
#else
    jit_mov_rr64(b, JREG_R13, JREG_RDI);
    jit_mov_rr64(b, JREG_RBP, JREG_RSI);
#endif
    uint32_t j_bail_b[4];
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_mov_rm64(b, JREG_RAX, JREG_RBP, (int32_t)(bi * 8U));
        jit_test_rr64(b, JREG_RAX, JREG_RAX);
        uint32_t j_idle = jit_jcc_rel32_ph(b, JCC_E);
        jit_lea_disp64(b, JREG_R12, JREG_R13,
                       (int32_t)(offsetof(FrameThrowerCard, boards) + bi * sizeof(PhotonBoard)));
        jit_lea_disp64(b, JREG_RBX, JREG_R12, (int32_t)offsetof(PhotonBoard, asq));
        jit_call_r(b, JREG_RAX);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        j_bail_b[bi] = jit_jcc_rel32_ph(b, JCC_E);
        jit_patch_rel32(b, j_idle, b->pos);
    }
    jit_mov_ri32(b, JREG_RAX, 4U);
    uint32_t j_b4_done = jit_jmp_rel32_ph(b);

    uint32_t j_b4_bail_end[4];
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_patch_rel32(b, j_bail_b[bi], b->pos);
        jit_mov_ri32(b, JREG_RAX, bi);
        j_b4_bail_end[bi] = jit_jmp_rel32_ph(b);
    }

    jit_patch_rel32(b, j_b4_done, b->pos);
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_patch_rel32(b, j_b4_bail_end[bi], b->pos);
    }
    jit_add_ri64(b, JREG_RSP, 8);
#if defined(_WIN32)
    jit_pop(b, JREG_RSI);
    jit_pop(b, JREG_RDI);
#endif
    jit_pop(b, JREG_R15);
    jit_pop(b, JREG_R14);
    jit_pop(b, JREG_R13);
    jit_pop(b, JREG_R12);
    jit_pop(b, JREG_RBP);
    jit_pop(b, JREG_RBX);
    jit_ret(b);

    /* 5. Pure-GPR P3 Send / Recv & Pixel Multiplier stubs (used by BOTH baseline & AVX-512VL JIT) */
    uint32_t off_p3_send  = emit_stub_p3_send_byte(b);
    uint32_t off_p3_recv  = emit_stub_p3_recv_byte(b);
    uint32_t off_pix_mult = emit_stub_pix_mult_advance(b);

    /* 6. Runtime-gated AVX-512VL 2 KiB vpternlogd stub table + DP CAS-write/read/pop stubs */
    uint32_t off_ternlog_tbl        = 0U;
    uint32_t off_avx512_pop_pix_buf = 0U;
    uint32_t off_avx512_cas_write   = 0U;
    uint32_t off_avx512_cas_read    = 0U;

    if (jit->has_avx512vl) {
        jb_align64(b);
        off_ternlog_tbl = b->pos;
        for (uint32_t alu8 = 0U; alu8 < 256U; alu8++) {
            uint32_t e_start = b->pos;
            uint8_t  imm     = ft_jit_alu8_to_ternlog_imm((uint8_t)alu8);
            evex_vpternlogd_rrr(b, JYMM_16, JYMM_18, JYMM_19, imm);
            jit_ret(b);
            while (b->pos - e_start < 8U) {
                jit_nop(b);
            }
            if (b->pos - e_start != 8U) {
                b->oom = true;
            }
        }
        off_avx512_pop_pix_buf = emit_stub_avx512_pop_pix_buf(b);
        off_avx512_cas_write   = emit_stub_avx512_cas_write(b, jit,
                                                            off_ternlog_tbl,
                                                            off_avx512_pop_pix_buf);
        off_avx512_cas_read    = emit_stub_avx512_cas_read_push(b, jit->has_avx512vbmi2);
    }

    if (b->oom || b->pos > FT_ASQ_JIT_STUB_BYTES) {
        return false;
    }

    if (jit->arena_committed < FT_ASQ_JIT_STUB_BYTES) {
        if (!emu_os_jit_commit_rw(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
            return false;
        }
        jit->arena_committed = FT_ASQ_JIT_STUB_BYTES;
    } else if (!emu_os_jit_protect_rw(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
        return false;
    }

    memcpy(jit->arena_base, jit->scratch, b->pos);
    if (FT_ASQ_JIT_STUB_BYTES > b->pos) {
        memset(jit->arena_base + b->pos, 0xCCU, FT_ASQ_JIT_STUB_BYTES - b->pos);
    }
    if (!emu_os_jit_protect_rx(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
        return false;
    }

    void *p_enter = (void *)(jit->arena_base + off_enter);
    void *p_b4    = (void *)(jit->arena_base + off_step1_batch4);
    memcpy(&jit->enter_fn, &p_enter, sizeof(jit->enter_fn));
    memcpy(&jit->step1_batch4_fn, &p_b4, sizeof(jit->step1_batch4_fn));
    jit->stub_exit_common_off         = off_exit_common;
    jit->stub_dispatch_off            = off_dispatch;
    jit->stub_p3_send_off             = off_p3_send;
    jit->stub_p3_recv_off             = off_p3_recv;
    jit->stub_pix_mult_off            = off_pix_mult;
    jit->stub_ternlog_tbl_off         = off_ternlog_tbl;
    jit->stub_avx512_pop_pix_buf_off  = off_avx512_pop_pix_buf;
    jit->stub_avx512_cas_write_off    = off_avx512_cas_write;
    jit->stub_avx512_cas_read_push_off = off_avx512_cas_read;
    return true;
}

static void ft_asq_jit_flush_code(FtAsqJit *jit) {
    if (jit == NULL) {
        return;
    }
    if (jit->arena_used > FT_ASQ_JIT_STUB_BYTES && jit->arena_base != NULL) {
        uint32_t span = jit->arena_used - FT_ASQ_JIT_STUB_BYTES;
        (void)emu_os_jit_protect_rw(jit->arena_base + FT_ASQ_JIT_STUB_BYTES, span);
    }
    jit->arena_used     = FT_ASQ_JIT_STUB_BYTES;
    jit->chunk_base_off = 0U;
    jit->chunk_end_off  = 0U;
    jit->chunk_cursor   = 0U;
    for (uint32_t g = 0U; g < FT_NUM_PHOTONS; g++) {
        if (jit->groups[g].entry_off != NULL) {
            memset(jit->groups[g].entry_off, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
        }
        if (jit->groups[g].step1_off != NULL) {
            memset(jit->groups[g].step1_off, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
        }
    }
    jit->arena_resets++;
}

static uint32_t ft_asq_jit_publish_code(FtAsqJit *jit, const uint8_t *code, uint32_t code_len) {
    if (jit == NULL || !jit->wx_ok || code == NULL || code_len == 0U ||
        code_len > FT_ASQ_JIT_SCRATCH_CAP) {
        return 0U;
    }
    uint32_t aligned = (code_len + (FT_ASQ_JIT_CODE_ALIGN - 1U)) & ~(FT_ASQ_JIT_CODE_ALIGN - 1U);
    if (aligned > (jit->arena_cap - FT_ASQ_JIT_STUB_BYTES)) {
        return 0U;
    }

    uint32_t chunk_off = 0U;
    uint32_t chunk_sz  = 0U;
    uint32_t off       = 0U;
    bool     new_chunk = false;

    if (jit->chunk_end_off > jit->chunk_base_off &&
        jit->chunk_cursor + aligned <= jit->chunk_end_off) {
        chunk_off = jit->chunk_base_off;
        chunk_sz  = jit->chunk_end_off - jit->chunk_base_off;
        off       = jit->chunk_cursor;
        if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
            return 0U;
        }
    } else {
        new_chunk = true;
        chunk_sz  = (aligned <= FT_ASQ_JIT_CHUNK_SIZE)
                        ? FT_ASQ_JIT_CHUNK_SIZE
                        : ((aligned + (FT_ASQ_JIT_CHUNK_SIZE - 1U)) & ~(FT_ASQ_JIT_CHUNK_SIZE - 1U));
        if (jit->arena_used + chunk_sz > jit->arena_cap) {
            ft_asq_jit_flush_code(jit);
        }
        chunk_off = jit->arena_used;
        off       = chunk_off;
        if (chunk_off + chunk_sz > jit->arena_committed) {
            uint32_t c_start = (chunk_off > jit->arena_committed) ? jit->arena_committed : chunk_off;
            uint32_t c_len   = (chunk_off + chunk_sz) - c_start;
            if (!emu_os_jit_commit_rw(jit->arena_base + c_start, c_len)) {
                return 0U;
            }
            jit->arena_committed = chunk_off + chunk_sz;
            if (chunk_off < c_start) {
                if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, c_start - chunk_off)) {
                    return 0U;
                }
            }
        } else if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
            return 0U;
        }
    }

    uint8_t *chunk_ptr = jit->arena_base + chunk_off;
    uint8_t *dst       = jit->arena_base + off;
    memcpy(dst, code, code_len);
    if (new_chunk) {
        if (chunk_sz > code_len) {
            memset(dst + code_len, 0xCCU, chunk_sz - code_len);
        }
    } else if (aligned > code_len) {
        memset(dst + code_len, 0xCCU, aligned - code_len);
    }

    if (!emu_os_jit_protect_rx(chunk_ptr, chunk_sz)) {
        return 0U;
    }

    if (new_chunk) {
        jit->chunk_base_off = chunk_off;
        jit->chunk_end_off  = chunk_off + chunk_sz;
        jit->chunk_cursor   = off + aligned;
        jit->arena_used     = chunk_off + chunk_sz;
    } else {
        jit->chunk_cursor = off + aligned;
    }
    return off;
}

FtAsqJit *ft_asq_jit_create(void) {
    bool jit_allowed   = false;
    bool host_vl       = false;
    bool host_vbmi2    = false;
    bool use_vl        = false;
    bool use_vbmi2     = false;
    ft_asq_jit_probe_caps(&jit_allowed, &host_vl, &host_vbmi2, &use_vl, &use_vbmi2);
    if (!jit_allowed) {
        return NULL;
    }
    if (!ft_asq_jit_probe_wx()) {
        return NULL;
    }
    uint8_t *arena = (uint8_t *)emu_os_jit_reserve(FT_ASQ_JIT_ARENA_SIZE);
    if (arena == NULL) {
        return NULL;
    }
    FtAsqJit *jit = (FtAsqJit *)emu_aligned_alloc(64U, sizeof(FtAsqJit));
    if (jit == NULL) {
        emu_os_jit_release(arena, FT_ASQ_JIT_ARENA_SIZE);
        return NULL;
    }
    jit->arena_base       = arena;
    jit->arena_cap        = FT_ASQ_JIT_ARENA_SIZE;
    jit->arena_used       = FT_ASQ_JIT_STUB_BYTES;
    jit->wx_ok            = true;
    jit->host_avx512vl    = host_vl;
    jit->host_avx512vbmi2 = host_vbmi2;
    jit->has_avx512vl     = use_vl;
    jit->has_avx512vbmi2  = use_vbmi2;

    if (!ft_asq_jit_emit_stubs(jit)) {
        ft_asq_jit_destroy(jit);
        return NULL;
    }
    return jit;
}

void ft_asq_jit_set_avx512_mode(FrameThrowerCard *card, bool enable_avx512) {
    if (card == NULL || card->jit_disabled) {
        return;
    }
    if (card->asq_jit == NULL) {
        card->asq_jit = ft_asq_jit_create();
        if (card->asq_jit == NULL) {
            return;
        }
    }
    FtAsqJit *jit      = card->asq_jit;
    bool      want_vl  = enable_avx512 && jit->host_avx512vl;
    bool      want_v2  = enable_avx512 && jit->host_avx512vbmi2;
    if (jit->has_avx512vl != want_vl || jit->has_avx512vbmi2 != want_v2) {
        jit->has_avx512vl    = want_vl;
        jit->has_avx512vbmi2 = want_v2;
        (void)ft_asq_jit_emit_stubs(jit);
        ft_asq_jit_flush_code(jit);
    }
}

void ft_asq_jit_get_caps(const FrameThrowerCard *card,
                         bool *out_avx512vl, bool *out_avx512vbmi2) {
    if (out_avx512vl != NULL) {
        *out_avx512vl = (card != NULL && card->asq_jit != NULL)
                            ? card->asq_jit->has_avx512vl : false;
    }
    if (out_avx512vbmi2 != NULL) {
        *out_avx512vbmi2 = (card != NULL && card->asq_jit != NULL)
                               ? card->asq_jit->has_avx512vbmi2 : false;
    }
}

void ft_asq_jit_destroy(FtAsqJit *jit) {
    if (jit == NULL) {
        return;
    }
    for (uint32_t g = 0U; g < FT_NUM_PHOTONS; g++) {
        free(jit->groups[g].entry_off);
        free(jit->groups[g].step1_off);
        jit->groups[g].entry_off = NULL;
        jit->groups[g].step1_off = NULL;
    }
    if (jit->arena_base != NULL) {
        emu_os_jit_release(jit->arena_base, jit->arena_cap);
        jit->arena_base = NULL;
    }
    emu_aligned_free(jit);
}

void ft_asq_jit_invalidate_all(FrameThrowerCard *card) {
    if (card == NULL || card->asq_jit == NULL) {
        return;
    }
    FtAsqJit *jit = card->asq_jit;
    ft_asq_jit_flush_code(jit);
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        jit->seen_ucode_gen[b] = 0U;
    }
}

static bool ft_asq_jit_ensure_group_tables(FtAsqJit *jit, uint32_t g) {
    if (g >= FT_NUM_PHOTONS) {
        return false;
    }
    if (jit->groups[g].entry_off == NULL) {
        jit->groups[g].entry_off = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        if (jit->groups[g].entry_off == NULL) {
            return false;
        }
    }
    if (jit->groups[g].step1_off == NULL) {
        jit->groups[g].step1_off = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        if (jit->groups[g].step1_off == NULL) {
            return false;
        }
    }
    return true;
}

bool ft_asq_jit_sync_ucode(FrameThrowerCard *card) {
    if (card == NULL || card->jit_disabled) {
        return false;
    }
    if (card->asq_jit == NULL) {
        card->asq_jit = ft_asq_jit_create();
        if (card->asq_jit == NULL) {
            card->jit_disabled = true;
            return false;
        }
    }
    FtAsqJit *jit     = card->asq_jit;
    uint32_t  n_b     = card->num_photons;
    bool      changed = false;
    for (uint32_t b = 0U; b < n_b; b++) {
        uint32_t g = card->boards[b].ucode_gen;
        if (g == 0U) {
            g = 1U;
            card->boards[b].ucode_gen = 1U;
        }
        if (jit->seen_ucode_gen[b] != g) {
            jit->seen_ucode_gen[b] = g;
            changed = true;
        }
    }
    if (!changed && jit->num_groups > 0U) {
        return jit->all_ucode_identical;
    }

    ft_asq_jit_flush_code(jit);

    uint32_t rep_board[FT_NUM_PHOTONS];
    uint32_t ng = 0U;
    for (uint32_t b = 0U; b < n_b; b++) {
        const PhotonBoard *pb    = &card->boards[b];
        uint32_t           found = UINT32_MAX;
        for (uint32_t g = 0U; g < ng; g++) {
            const PhotonBoard *rb = &card->boards[rep_board[g]];
            if (pb->ucode_bank0 != NULL && rb->ucode_bank0 != NULL &&
                pb->ucode_bank1 != NULL && rb->ucode_bank1 != NULL &&
                memcmp(pb->ucode_bank0, rb->ucode_bank0,
                       (size_t)FT_UCODE_WORDS * sizeof(uint32_t)) == 0 &&
                memcmp(pb->ucode_bank1, rb->ucode_bank1,
                       (size_t)FT_UCODE_WORDS * sizeof(uint32_t)) == 0) {
                found = g;
                break;
            }
        }
        if (found == UINT32_MAX) {
            found = ng++;
            rep_board[found] = b;
            (void)ft_asq_jit_ensure_group_tables(jit, found);
        }
        jit->board_group[b] = (uint8_t)found;
    }
    jit->num_groups          = ng;
    jit->all_ucode_identical = (ng == 1U);
    return jit->all_ucode_identical;
}

void ft_asq_jit_get_stats(const FrameThrowerCard *card,
                          uint64_t *out_jit_cycles,
                          uint32_t *out_blocks_compiled) {
    if (out_jit_cycles != NULL) {
        *out_jit_cycles = (card != NULL && card->asq_jit != NULL)
                              ? card->asq_jit->jit_cycles : 0U;
    }
    if (out_blocks_compiled != NULL) {
        *out_blocks_compiled = (card != NULL && card->asq_jit != NULL)
                                   ? card->asq_jit->blocks_compiled : 0U;
    }
}

/* ========================================================================== *
 * 4. Shared ASQ Register, Stack, IPU & Bank-1 Codegen Emitters               *
 * ========================================================================== */

static void emit_load_asq_reg(IvoryJitBuf *b, JitReg dst, uint32_t r, JitReg tmp) {
    r &= 31U;
    int32_t off = (int32_t)offsetof(PhotonAsq, r) + (int32_t)(r * 4U);
    if (r < 28U) {
        jit_mov_rm32(b, dst, JREG_RBX, off);
    } else {
        jit_movzx_rm8(b, tmp, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
        jit_shl_ri32(b, tmp, 4U);
        jit_mov_rm32_sib(b, dst, JREG_RBX, tmp, 0U, off);
    }
}

static void emit_store_asq_reg(IvoryJitBuf *b, uint32_t r, JitReg src, JitReg tmp) {
    r &= 31U;
    int32_t off = (int32_t)offsetof(PhotonAsq, r) + (int32_t)(r * 4U);
    if (r < 28U) {
        jit_mov_mr32(b, JREG_RBX, off, src);
    } else {
        jit_movzx_rm8(b, tmp, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
        jit_shl_ri32(b, tmp, 4U);
        jb_mov_mr32_sib(b, JREG_RBX, tmp, 0U, off, src);
    }
}

static void emit_sync_cycle_count(IvoryJitBuf *b, bool is_step1, uint32_t k_in_blk) {
    if (is_step1) {
        return;
    }
    jit_mov_rm64(b, JREG_R10, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, base_cycle));
    jit_mov_rr32(b, JREG_R11, JREG_R15);
    if (k_in_blk != 0U) {
        jit_add_ri32(b, JREG_R11, (int32_t)k_in_blk);
    }
    jit_add_rr64(b, JREG_R10, JREG_R11);
    jit_mov_mr64(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count), JREG_R10);
}

typedef struct FtFixList {
    uint32_t offs[64];
    uint32_t count;
    bool     overflow;
} FtFixList;

static inline void ft_fl_add(FtFixList *fl, uint32_t ph) {
    if (fl->count < 64U) {
        fl->offs[fl->count++] = ph;
    } else {
        fl->overflow = true;
    }
}

static inline void ft_fl_patch_all(IvoryJitBuf *b, const FtFixList *fl, uint32_t target) {
    if (fl->overflow) {
        b->oom = true;
    }
    for (uint32_t i = 0U; i < fl->count; i++) {
        jit_patch_rel32(b, fl->offs[i], target);
    }
}

/* Instruction classification helpers */
static bool ipu_op_supported(uint32_t op24) {
    uint32_t top3 = (op24 >> 21) & 7U;
    if (top3 == 7U && ((op24 >> 10) & 1U) != 0U &&
        ((op24 >> 7) & 0x0FU) == 0x0FU && ((op24 >> 5) & 3U) == 3U) {
        uint32_t f2 = (op24 >> 11) & 31U;
        if (f2 == 0x00U || f2 == 0x02U) {
            return false; /* mul / div */
        }
    }
    return true;
}

static bool psu_uses_cond(const FtMicroOp *uop) {
    if (uop->kind != (uint8_t)FT_UOP_SHORT) {
        return false;
    }
    uint32_t hi2 = (uop->bank0 >> 30) & 3U;
    return (hi2 == 1U) || (uop->psu_op == 0x08U) || (uop->psu_op == 0x0CU);
}

static bool ipu_drives_ad(uint32_t op24) {
    uint32_t top3 = (op24 >> 21) & 7U;
    if (top3 == 6U) {
        return true;
    }
    if (top3 == 7U && ((op24 >> 10) & 1U) != 0U) {
        uint32_t ext4 = (op24 >> 7) & 0x0FU;
        if (ext4 == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            uint32_t f2  = (op24 >> 11) & 31U;
            return (sub == 3U) && (f2 == 0x18U || f2 == 0x19U);
        }
        uint32_t ext = (op24 >> 7) & 7U;
        return ext <= 5U;
    }
    return false;
}

static bool uop_is_p3_op(const FtMicroOp *uop) {
    if (uop->b1_pix_path == 0U) {
        return false;
    }
    return (((uop->b1_pix_path >> 4) & 7U) == 7U) || ((uop->b1_pix_path & (1U << 2)) != 0U);
}

static bool uop_enqueues_pipe(const FtMicroOp *uop) {
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U) {
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            if ((uop->b1_mem_dp & 0x1FU) != 0x19U) {
                return true; /* 1-cycle AD write pipeline */
            }
        } else if (uop->b1_mem_dp != 0U) {
            uint8_t grp = (uop->b1_mem_dp >> 4) & 3U;
            uint8_t sub = uop->b1_mem_dp & 0x0FU;
            if ((grp == 0U && sub == 2U) || (grp == 2U && sub >= 8U)) {
                return true; /* +3 cycle read_pipe */
            }
        }
        if ((uop->b1_misc & 7U) == 2U) {
            return true; /* Local Device Read -> +3/+4 cycle read_pipe */
        }
    }
    if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        uint32_t cop2 = (uop->bank0 >> 22) & 3U;
        if ((op3 == 1U || (cop2 == 3U && (ext2 & 0x18U) == 0x18U)) &&
            (ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            if (extn >= 8U && extn <= 11U) {
                uint8_t reg5 = (uint8_t)(((extn - 8U) << 3) | ((uop->bank0 >> 8) & 7U));
                if (reg5 != 0x19U) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool uop_writes_activity(const FtMicroOp *uop) {
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U) {
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            return true;
        }
        if (uop->b1_mem_dp != 0U) {
            return true;
        }
        if (uop_is_p3_op(uop)) {
            return true;
        }
    }
    return false;
}

/* Check if an INTRA op is handled inline or must bail to C */
static bool intra_op_supported(const FtMicroOp *uop) {
    uint32_t op3   = (uop->bank0 >> 21) & 7U;
    uint32_t ext2  = (uop->bank0 >> 11) & 31U;
    uint32_t cop2  = (uop->bank0 >> 22) & 3U;
    if (ext2 == 0x05U) {
        return false; /* rfi0 */
    }
    if (cop2 == 3U && ext2 == 0x02U) {
        return false; /* trap */
    }
    if ((op3 == 0U || op3 == 4U || op3 == 2U || op3 == 5U) && ext2 == 0U) {
        return true; /* push / pop */
    }
    if ((op3 == 2U || op3 == 5U) && ext2 == 1U) {
        return true; /* peek */
    }
    /* Write to PSU regs (.tim/.ssr/.iea/.ifa/.brk/.ibr) -> bail so timer/IRQ/brk updates cleanly */
    if (op3 == 1U || (cop2 == 3U && ((ext2 & 0x18U) == 0x18U ||
        ext2 == 0x06U || ext2 == 0x08U || ext2 == 0x0AU ||
        ext2 == 0x0CU || ext2 == 0x0EU || ext2 == 0x0FU))) {
        if ((ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            return (extn >= 8U && extn <= 11U);
        }
        return false; /* .tim/.ssr/.iea/.ifa/.brk/.ibr write -> bail */
    }
    /* Read from ext regs or .ssr/.iea/.ifa/.ila (NOT .tim, which is lazy-batched!) */
    if (op3 == 3U || cop2 == 3U) {
        if ((ext2 & 0x10U) == 0U && ext2 == 0x07U) {
            return false; /* .tim read -> bail for exact cycle tim */
        }
        return true;
    }
    return false;
}

/* Check if a single instruction (assuming active / non-neutralized) can be JIT-compiled */
static bool uop_is_compilable(const FtMicroOp *uop) {
    if (uop->valid == 0U) {
        return false;
    }
    if ((uop->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) != 0U) {
        return false; /* hazard / no_preempt tracking -> exact C path */
    }
    switch ((FtMicroOpKind)uop->kind) {
    case FT_UOP_SHORT:
        if (uop->psu_op == 0x04U) {
            return false; /* rfi1 */
        }
        return ipu_op_supported(uop->bank0 & UINT32_C(0x00FFFFFF));
    case FT_UOP_LONG_BSR:
    case FT_UOP_LONG_SOB:
    case FT_UOP_LONG_BR:
    case FT_UOP_LONG_BRP:
        return true;
    case FT_UOP_INTRA:
        return intra_op_supported(uop);
    default:
        return false;
    }
}

/* Emit XL-8137 24-bit IPU operation.
 * Always writes LSLOT_IPU_RESULT if (need_res || is_st),
 * LSLOT_IPU_AD_VAL if need_ad, LSLOT_IPU_COND if need_cond.
 * NEVER clobbers flags before jb_setcc_r8! */
static void emit_ipu_op(IvoryJitBuf *b, uint32_t op24,
                        bool need_res, bool need_ad, bool need_cond,
                        bool is_st, bool latch_ras_dbus,
                        bool is_cop_poll_psu, bool is_step1) {
    uint32_t top3 = (op24 >> 21) & 7U;
    uint32_t ra   = (op24 >> 16) & 31U;
    uint32_t f2   = (op24 >> 11) & 31U;
    uint32_t rb   = op24 & 31U;

    bool wrote_res  = false;
    bool wrote_ad   = false;
    bool wrote_cond = false;

    if (need_ad && !ipu_drives_ad(op24)) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
        wrote_ad = true;
    }

    switch (top3) {
    case 0U: { /* Deposit / Merge */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     merge = ((op24 >> 5) & 1U) != 0U;
        uint32_t l     = (f2 == 0U) ? 32U : f2;
        if (shf + l > 32U) {
            l = 32U - shf;
        }
        uint32_t mask = (l >= 32U) ? UINT32_C(0xFFFFFFFF) : ((UINT32_C(1) << l) - 1U);
        emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
        if (mask != UINT32_C(0xFFFFFFFF)) {
            jit_and_ri32(b, JREG_RAX, (int32_t)mask);
        }
        if (shf != 0U) {
            jit_shl_ri32(b, JREG_RAX, (uint8_t)shf);
        }
        if (merge) {
            uint32_t clr_mask = ~(mask << shf);
            if (clr_mask != 0U) {
                emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                if (clr_mask != UINT32_C(0xFFFFFFFF)) {
                    jit_and_ri32(b, JREG_RCX, (int32_t)clr_mask);
                }
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
            }
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 1U: { /* Extract / Merge Immediate */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     imm_p = ((op24 >> 5) & 1U) != 0U;
        if (!imm_p) {
            uint32_t l = (f2 == 0U) ? 32U : f2;
            emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
            if (shf != 0U) {
                jit_sar_ri32(b, JREG_RAX, (uint8_t)shf);
            }
            if (l < 32U) {
                jit_and_ri32(b, JREG_RAX, (int32_t)((UINT32_C(1) << l) - 1U));
            }
        } else {
            uint32_t l = (f2 == 0U) ? 32U : f2;
            if (shf + l > 32U) {
                l = 32U - shf;
            }
            uint32_t mask     = (l >= 32U) ? UINT32_C(0xFFFFFFFF) : ((UINT32_C(1) << l) - 1U);
            uint32_t imm      = (uint32_t)ft_jit_sext32(rb, 5U);
            uint32_t ins      = (imm & mask) << shf;
            uint32_t clr_mask = ~(mask << shf);
            if (clr_mask == 0U) {
                jit_mov_ri32(b, JREG_RAX, ins);
            } else {
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                if (clr_mask != UINT32_C(0xFFFFFFFF)) {
                    jit_and_ri32(b, JREG_RAX, (int32_t)clr_mask);
                }
                if (ins != 0U) {
                    jit_or_ri32(b, JREG_RAX, (int32_t)ins);
                }
            }
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 2U: { /* ldhi ra, imm16 */
        uint32_t res = (uint32_t)ft_jit_sext32(op24 & 0xFFFFU, 16U);
        jit_mov_ri32(b, JREG_RAX, res);
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, (res != 0U) ? 1U : 0U);
            wrote_cond = true;
        }
        break;
    }
    case 3U: { /* mhwhi ra, imm16 */
        uint32_t hi16 = (op24 & 0xFFFFU) << 16;
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        jit_and_ri32(b, JREG_RAX, 0xFFFF);
        if (hi16 != 0U) {
            jit_or_ri32(b, JREG_RAX, (int32_t)hi16);
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 4U: { /* Dynamic Field OR Arithmetic */
        if (((op24 >> 8) & 7U) == 7U) {
            jit_mov_rr64(b, C_ARG0, JREG_RBX);
            jit_mov_ri32(b, C_ARG1, op24);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_dyn_field);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
        } else {
            uint32_t ext      = (op24 >> 7) & 0x0FU;
            uint32_t cn       = (op24 >> 5) & 3U;
            bool     is_sub   = (ext == 1U || ext == 3U || ext == 5U || ext == 7U ||
                                 ext == 9U || ext == 0xBU || ext == 0xDU);
            bool     upd_c    = (ext <= 3U || (ext >= 8U && ext <= 0xDU));
            bool     is_uns   = ((ext & 0x0CU) == 0U);
            bool     uses_cin = (ext == 2U || ext == 3U || ext == 0xAU || ext == 0xBU);
            bool     uses_imm = (ext == 4U || ext == 5U || ext == 0xCU || ext == 0xDU);
            int32_t  imm      = ft_jit_sext32(rb, 5U);

            if (!uses_cin) {
                if (!is_sub) {
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                    if (uses_imm) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    } else {
                        emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                        jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    }
                    /* Extract all needed flags BEFORE any flag-clobbering op! */
                    if (upd_c) {
                        jb_setcc_r8(b, JCC_B, JREG_R9); /* c32 = CF */
                    }
                    if (need_cond) {
                        if (is_uns) {
                            if (cn == 0U || cn == 3U) {
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jb_setcc_r8(b, JCC_B, JREG_R8);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_R8, JREG_R8);
                                jit_or_rr32(b, JREG_RDX, JREG_R8);
                            } else if (cn == 1U) {
                                jit_mov_ri32(b, JREG_RDX, 1U);
                            } else {
                                jb_setcc_r8(b, JCC_B, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            }
                        } else {
                            if (cn == 0U) {
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jb_setcc_r8(b, JCC_O, JREG_R8);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_R8, JREG_R8);
                                jit_or_rr32(b, JREG_RDX, JREG_R8);
                            } else if (cn == 1U) {
                                jb_setcc_r8(b, JCC_GE, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            } else if (cn == 2U) {
                                jb_setcc_r8(b, JCC_O, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            } else {
                                jb_setcc_r8(b, JCC_G, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            }
                        }
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    if (upd_c) {
                        jit_movzx_r32_r8(b, JREG_R9, JREG_R9);
                        jit_shl_ri32(b, JREG_R9, 10U);
                        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                        jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                    }
                } else {
                    if (uses_imm) {
                        jit_mov_ri32(b, JREG_RAX, (uint32_t)imm);
                    } else {
                        emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    }
                    emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
                    /* For sub(op_l, a_val): CF = !c32, OF = tcovf, SF = sign, ZF = (res==0) */
                    if (upd_c) {
                        jb_setcc_r8(b, JCC_AE, JREG_R9); /* c32 = !CF */
                    }
                    if (need_cond) {
                        static const JitCC k_sub_u[4] = { JCC_NE, JCC_AE, JCC_B, JCC_A };
                        static const JitCC k_sub_s[4] = { JCC_NE, JCC_GE, JCC_O, JCC_G };
                        jb_setcc_r8(b, is_uns ? k_sub_u[cn] : k_sub_s[cn], JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    if (upd_c) {
                        jit_movzx_r32_r8(b, JREG_R9, JREG_R9);
                        jit_shl_ri32(b, JREG_R9, 10U);
                        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                        jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                    }
                }
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
            } else {
                /* Exact 64-bit mirror of ft_xl8137_exec for addcu/subbu/addc/subb */
                if (!is_sub) {
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);  /* op_l (zero-ext 64) */
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);  /* op_r (zero-ext 64) */
                } else {
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);  /* op_l = b_val */
                    emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                    jit_not_r32(b, JREG_RCX);                      /* op_r = ~a_val (zero-ext 64) */
                }
                jit_mov_rm32(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                jit_shr_ri32(b, JREG_RDX, 10U);
                jit_and_ri32(b, JREG_RDX, 1);                      /* cin */

                /* Save op_l & op_r for c31 if signed cond needed */
                if (need_cond && !is_uns) {
                    jit_mov_rr32(b, JREG_R8, JREG_RAX);
                    jit_and_ri32(b, JREG_R8, 0x7FFFFFFF);
                    jit_mov_rr32(b, JREG_R9, JREG_RCX);
                    jit_and_ri32(b, JREG_R9, 0x7FFFFFFF);
                    jit_add_rr32(b, JREG_R8, JREG_R9);
                    jit_add_rr32(b, JREG_R8, JREG_RDX);
                    jit_shr_ri32(b, JREG_R8, 31U);                 /* r8d = c31 */
                }

                jit_add_rr64(b, JREG_RAX, JREG_RCX);
                jit_add_rr64(b, JREG_RAX, JREG_RDX);               /* rax = sum64 */
                jit_mov_rr64(b, JREG_RCX, JREG_RAX);
                jit_shr_ri64(b, JREG_RCX, 32U);
                jit_and_ri32(b, JREG_RCX, 1);                      /* ecx = c32 */
                jit_mov_rr32(b, JREG_RAX, JREG_RAX);               /* eax = res */

                if (upd_c) {
                    jit_mov_rr32(b, JREG_R9, JREG_RCX);
                    jit_shl_ri32(b, JREG_R9, 10U);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                }
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    if (is_uns) {
                        /* usovf = is_sub ^ c32; ge = !is_sub || c32; ne = (res!=0) || usovf */
                        jit_mov_rr32(b, JREG_R9, JREG_RCX);
                        if (is_sub) {
                            jit_xor_ri32(b, JREG_R9, 1);           /* r9d = usovf */
                        }
                        if (cn == 2U) {
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R9);
                        } else if (cn == 1U) {
                            if (!is_sub) {
                                jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, 1U);
                            } else {
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RCX);
                            }
                        } else {
                            jit_test_rr32(b, JREG_RAX, JREG_RAX);
                            jb_setcc_r8(b, JCC_NE, JREG_RDX);
                            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            jit_or_rr32(b, JREG_RDX, JREG_R9);     /* edx = ne */
                            if (cn == 3U && is_sub) {
                                jit_and_rr32(b, JREG_RDX, JREG_RCX);
                            }
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        }
                    } else {
                        /* tcovf = c32 ^ c31 (r8d); sign = res>>31; ge = (sign==tcovf); ne = (res!=0)||tcovf */
                        jit_xor_rr32(b, JREG_R8, JREG_RCX);        /* r8d = tcovf */
                        if (cn == 2U) {
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R8);
                        } else {
                            jit_mov_rr32(b, JREG_R9, JREG_RAX);
                            jit_shr_ri32(b, JREG_R9, 31U);         /* r9d = sign */
                            jit_xor_rr32(b, JREG_R9, JREG_R8);
                            jit_xor_ri32(b, JREG_R9, 1);           /* r9d = ge */
                            if (cn == 1U) {
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R9);
                            } else {
                                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_or_rr32(b, JREG_RDX, JREG_R8); /* edx = ne */
                                if (cn == 3U) {
                                    jit_and_rr32(b, JREG_RDX, JREG_R9);
                                }
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                            }
                        }
                    }
                    wrote_cond = true;
                }
            }
        }
        break;
    }
    case 5U: { /* Add Immediate 10 OR Logical */
        if (((op24 >> 10) & 1U) != 0U) {
            int32_t imm10 = ft_jit_sext32(op24 & 0x3FFU, 10U);
            emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
            if (imm10 != 0) {
                jit_add_ri32(b, JREG_RAX, imm10);
            }
            emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
        } else {
            uint32_t ext = (op24 >> 6) & 0x0FU;
            bool     bnz = ((op24 >> 5) & 1U) != 0U;
            switch (ext) {
            case 0xFU: jit_mov_ri32(b, JREG_RAX, 0U); break;
            case 0x0U: jit_mov_ri32(b, JREG_RAX, UINT32_C(0xFFFFFFFF)); break;
            case 0xCU: emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10); break;
            case 0xAU: emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10); break;
            case 0x3U: emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10); jit_not_r32(b, JREG_RAX); break;
            case 0x5U: emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10); jit_not_r32(b, JREG_RAX); break;
            case 0xEU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0xDU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RCX);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0xBU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RAX);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x9U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_xor_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x8U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x7U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            case 0x6U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_xor_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            case 0x4U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RCX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x2U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RAX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x1U:
            default:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            }
            emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                if (!bnz) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                } else {
                    /* All 4 bytes non-zero */
                    jit_mov_ri32(b, JREG_RDX, 0U);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0xFF000000));
                    uint32_t jz0 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x00FF0000));
                    uint32_t jz1 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x0000FF00));
                    uint32_t jz2 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x000000FF));
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_patch_rel32(b, jz0, b->pos);
                    jit_patch_rel32(b, jz1, b->pos);
                    jit_patch_rel32(b, jz2, b->pos);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                }
                wrote_cond = true;
            }
        }
        break;
    }
    case 6U: { /* adr ra, disp16 */
        int32_t disp16 = ft_jit_sext32(op24 & 0xFFFFU, 16U);
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        jit_add_ri32(b, JREG_RAX, disp16);
        if (need_cond) {
            jb_setcc_r8(b, ((op24 & 0x8000U) == 0U) ? JCC_B : JCC_AE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_ad) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
            wrote_ad = true;
        }
        break;
    }
    case 7U: {
        if (((op24 >> 10) & 1U) == 0U) {
            /* Coprocessor / Photon 4-way FPCN Mux */
            uint32_t fpcn_sel = (op24 >> 19) & 3U;
            if (is_cop_poll_psu) {
                /* Active P3/Diff/FPU poll at intr_level==0: suppress idle-park */
                if (!is_step1) {
                    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                } else {
                    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                }
                uint32_t j_skip_ip = jit_jcc_rel32_ph(b, JCC_NE);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
                jit_patch_rel32(b, j_skip_ip, b->pos);
            }
            if (need_cond) {
                if (fpcn_sel == 0U || fpcn_sel == 1U) {
                    int32_t m_off = (fpcn_sel == 0U)
                                        ? (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask)
                                        : (int32_t)offsetof(FrameThrowerCard, p3.tx_ready_mask);
                    jit_movzx_rm8(b, JREG_RAX, JREG_R13, m_off);
                    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
                    jb_shr_r32_cl(b, JREG_RAX);
                    jit_and_ri32(b, JREG_RAX, 1);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                } else if (fpcn_sel == 2U) {
                    jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
                    jit_shr_ri32(b, JREG_RAX, 15U);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                } else {
                    jit_mov_rr64(b, C_ARG0, JREG_R12);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_fpu_coint);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                }
                wrote_cond = true;
            }
        } else if (((op24 >> 7) & 0x0FU) == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            if (sub == 0U) {
                /* Byte Align -> C leaf helper */
                jit_mov_rr64(b, C_ARG0, JREG_RBX);
                jit_mov_ri32(b, C_ARG1, op24);
                jit_lea_disp64(b, C_ARG2, JREG_RSP, LSLOT_IPU_COND);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_align);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                wrote_cond = true;
            } else if (sub == 1U) {
                /* Bitwise Merge: f2 = (ra & ~al) | (rb & al) */
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_mov_rm32(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                jit_and_rr32(b, JREG_RCX, JREG_RDX);
                jit_not_r32(b, JREG_RDX);
                jit_and_rr32(b, JREG_RAX, JREG_RDX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                    wrote_cond = true;
                }
            } else if (sub == 2U) {
                /* Perfect Exchange -> C leaf helper */
                jit_mov_rr64(b, C_ARG0, JREG_RBX);
                jit_mov_ri32(b, C_ARG1, ra);
                jit_mov_ri32(b, C_ARG2, f2);
                jit_mov_ri32(b, C_ARG3, rb);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_pexch);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                    wrote_cond = true;
                }
            } else {
                /* sub == 3: Housekeeping (mul/div already excluded) */
                switch (f2) {
                case 0x03U: /* ldamal ra, rb */
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, al), JREG_RAX);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, am), JREG_RCX);
                    break;
                case 0x04U: /* mov ra, .al */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x05U: /* amadd ra, rb */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                case 0x06U: { /* amaddis ra, imm5 */
                    int32_t imm = ft_jit_sext32(rb, 5U);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                    jit_shr_ri32(b, JREG_RCX, 31U);
                    jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    if (imm != 0) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    }
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x07U: { /* amaddi ra, imm5 */
                    int32_t imm = ft_jit_sext32(rb, 5U);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    if (imm != 0) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    }
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x08U: { /* prienc ra, rb (baseline BSR!) */
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_mov_ri32(b, JREG_RAX, 32U);
                    jit_test_rr32(b, JREG_RCX, JREG_RCX);
                    uint32_t j_zero = jit_jcc_rel32_ph(b, JCC_E);
                    jb_bsr_rr32(b, JREG_RDX, JREG_RCX);
                    jit_mov_ri32(b, JREG_RAX, 31U);
                    jit_sub_rr32(b, JREG_RAX, JREG_RDX);
                    jit_patch_rel32(b, j_zero, b->pos);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RCX, JREG_RCX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x0AU: /* mov .flr, rb */
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    jit_and_ri32(b, JREG_RAX, 31);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr), JREG_RAX);
                    jit_shl_ri32(b, JREG_RAX, 5U);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~UINT32_C(0x000003E0));
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                case 0x0BU: /* mov .sar, rb */
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    jit_and_ri32(b, JREG_RAX, 31);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar), JREG_RAX);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~UINT32_C(0x0000001F));
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                case 0x10U: /* mov ra, .psr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000BFF));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_shl_ri32(b, JREG_RCX, 5U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_shl_ri32(b, JREG_RCX, 11U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x11U: /* mov ra, .adr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x12U: /* swpsr ra, rb */
                    jit_mov_rr64(b, C_ARG0, JREG_RBX);
                    jit_mov_ri32(b, C_ARG1, ra);
                    jit_mov_ri32(b, C_ARG2, rb);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_swpsr);
                    if (need_res || is_st) {
                        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x13U: /* ldpsrad ra, rb */
                    jit_mov_rr64(b, C_ARG0, JREG_RBX);
                    jit_mov_ri32(b, C_ARG1, ra);
                    jit_mov_ri32(b, C_ARG2, rb);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_ldpsrad);
                    break;
                case 0x18U:
                case 0x19U: /* ad.adr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_ad) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                        wrote_ad = true;
                    }
                    break;
                case 0x1CU: /* swbank ra */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000BFF));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_shl_ri32(b, JREG_RCX, 5U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri32(b, JREG_RDX, 11U);
                    jit_or_rr32(b, JREG_RAX, JREG_RDX);
                    jit_xor_ri32(b, JREG_RCX, 1);
                    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel), JREG_RCX);
                    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
                    jit_xor_ri32(b, JREG_RDX, (int32_t)JIT_PSR_Z);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RDX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x1DU: /* swbank */
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_xor_ri32(b, JREG_RCX, 1);
                    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel), JREG_RCX);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_xor_ri32(b, JREG_RAX, (int32_t)JIT_PSR_Z);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                default:
                    break;
                }
            }
        } else {
            /* Address Generation: adra/adrai/adrb/adrbi/adr/adri/addx */
            uint32_t ext = (op24 >> 7) & 7U;
            uint32_t ixs = (op24 >> 5) & 3U;
            bool     imm = (ext & 1U) != 0U;

            emit_load_asq_reg(b, JREG_R8, ra, JREG_R10);   /* a_val */
            jit_mov_rr32(b, JREG_RAX, JREG_R8);
            if (imm) {
                uint32_t delta = (uint32_t)ft_jit_sext32(rb, 5U) << ixs;
                jit_add_ri32(b, JREG_RAX, (int32_t)delta);
            } else {
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                if (ixs != 0U) {
                    jit_shl_ri32(b, JREG_RCX, (uint8_t)ixs);
                }
                jit_add_rr32(b, JREG_RAX, JREG_RCX);
            }
            /* CF = usovf, eax = sum, r8d = a_val */
            if (need_cond) {
                if (ext <= 5U) {
                    bool neg_imm = imm && ((rb & 0x10U) != 0U);
                    jb_setcc_r8(b, neg_imm ? JCC_AE : JCC_B, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                } else if (ext == 6U) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                } else {
                    jit_mov_ri32(b, JREG_RDX, 0U);
                }
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
            if (ext <= 1U) { /* adra / adrai */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_R8);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_R8);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_R8);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_R8);
                    wrote_ad = true;
                }
            } else if (ext <= 3U) { /* adrb / adrbi */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                    wrote_ad = true;
                }
            } else if (ext <= 5U) { /* adr / adri */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                    wrote_ad = true;
                }
            } else if (ext == 6U) { /* addx */
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
            }
        }
        break;
    }
    default:
        break;
    }

    if ((need_res || is_st) && !wrote_res) {
        jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_RESULT, 0U);
    }
    if (is_st) {
        jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_IPU_RESULT);
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
        if (latch_ras_dbus) {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, last_ad_bus_val), JREG_RAX);
        }
    }
    if (need_cond && !wrote_cond) {
        jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, 0U);
    }
    (void)wrote_ad;
}

/* Inline 2-entry elastic pixel-path ring pop (uPIXEL-PIPE<1:0>) in pure GPRs */
static void emit_advance_pixel_pipe_inline(IvoryJitBuf *b, uint8_t pipe_ctl) {
    if ((pipe_ctl & 1U) != 0U) {
        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_src));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_src), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd), JREG_RCX);

        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_dst), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd), JREG_RCX);
    }
    if ((pipe_ctl & 2U) != 0U) {
        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_mask), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd), JREG_RCX);
    }
}

/* Emit statically specialized Bank-1 horizontal control fields.
 * Sets `*out_may_exit_fast = true` if uMISC==1 was emitted (returns exit_fast in LSLOT_TMP_TARGET). */
static void emit_bank1_op(IvoryJitBuf *b, const FtAsqJit *jit, const FtMicroOp *uop,
                          uint32_t exec_idx, bool is_step1, uint32_t k_in_blk,
                          bool *out_may_exit_fast) {
    *out_may_exit_fast = false;
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) == 0U) {
        return;
    }

    uint8_t u_misc     = uop->b1_misc & 7U;
    uint8_t u_pix_pipe = (uop->b1_misc >> 4) & 3U;
    bool    u_dp_agen  = (uop->b1_flags & FT_B1F_DP_ADDR_GEN) != 0U;
    bool    u_diff_eng = (uop->b1_flags & FT_B1F_DIFF_ENG) != 0U;
    bool    u_addr_gen = (uop->b1_flags & FT_B1F_ADDR_GEN) != 0U;
    bool    u_alt_ad   = (uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U;
    uint8_t mem_dp     = uop->b1_mem_dp;
    uint8_t pp7        = uop->b1_pix_path;

    if (u_misc == 6U) {
        jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_SOFT_MATTE);
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
    }

    /* Step B1.1a & B1.1b: uPIXEL-PATH & uPIXEL-PIPE (inline P3 TX/RX + elastic ring!) */
    if (pp7 != 0U || u_pix_pipe != 0U) {
        if (pp7 == 0U) {
            emit_advance_pixel_pipe_inline(b, u_pix_pipe);
        } else {
            uint32_t src_code = (pp7 >> 4) & 7U;
            bool     dp_msk   = (pp7 & (1U << 3)) != 0U;
            bool     p3_tx    = (pp7 & (1U << 2)) != 0U;
            uint32_t mult_dst = pp7 & 3U;

            if (src_code != 6U) {
                if (src_code == 7U || p3_tx) {
                    emit_sync_cycle_count(b, is_step1, k_in_blk);
                    if (!is_step1) {
                        jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                    } else {
                        jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                    }
                    uint32_t j_sk_p3ip = jit_jcc_rel32_ph(b, JCC_NE);
                    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                    jit_patch_rel32(b, j_sk_p3ip, b->pos);
                }

                switch (src_code) {
                case 0U: {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_in));
                    jit_and_ri32(b, JREG_RAX, 0xFF);
                    jit_cmp_mi8(b, JREG_RBX,
                                (int32_t)offsetof(PhotonAsq, pix_mult_prod_to_in_active), 0U);
                    uint32_t j_no_p2i = jit_jcc_rel32_ph(b, JCC_E);
                    jit_movzx_rm8(b, JREG_RAX, JREG_RBX,
                                  (int32_t)offsetof(PhotonAsq, pix_mult_prod_to_in_val));
                    jit_patch_rel32(b, j_no_p2i, b->pos);
                    break;
                }
                case 1U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_src));
                    break;
                case 2U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_mask));
                    break;
                case 3U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_dst));
                    break;
                case 4U:
                    jit_mov_ri32(b, JREG_RAX, 0U);
                    break;
                case 5U:
                    jit_mov_ri32(b, JREG_RAX, 0xFFU);
                    break;
                case 7U:
                    jb_call_stub(b, jit, jit->stub_p3_recv_off);
                    break;
                default:
                    jit_mov_ri32(b, JREG_RAX, 0U);
                    break;
                }

                if (dp_msk) {
                    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.ext_mask_reg), JREG_RAX);
                }
                if (p3_tx) {
                    if (mult_dst != 0U) {
                        jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);
                    }
                    jb_call_stub(b, jit, jit->stub_p3_send_off);
                    if (mult_dst != 0U) {
                        jit_mov_rm32(b, JREG_RAX, JREG_RSP, 32);
                    }
                }
                if (mult_dst != 0U) {
                    jit_mov_ri32(b, JREG_RCX, mult_dst);
                    jb_call_stub(b, jit, jit->stub_pix_mult_off);
                }
                if (u_pix_pipe != 0U) {
                    emit_advance_pixel_pipe_inline(b, u_pix_pipe);
                }
            } else {
                if (uop_is_p3_op(uop)) {
                    emit_sync_cycle_count(b, is_step1, k_in_blk);
                }
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jit_mov_ri32(b, C_ARG2, (uint32_t)pp7);
                jit_mov_ri32(b, C_ARG3, (uint32_t)u_pix_pipe);
                jb_set_c_arg4_i32(b, 0U); /* no_preempt is 0 in JIT blocks */
                jb_call_fn(b, (uintptr_t)ft_asq_jit_pix_path_pipe);
            }
        }
    }

    /* Step B1.2: uDIFF-ENG inline in x86-64 GPRs! */
    if (u_diff_eng) {
        jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
        if (u_addr_gen) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_OLD_DIFF, JREG_RAX);
        }
        jit_movzx_rm16(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_op0));
        jit_movzx_rm16(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_op1));
        jit_test_ri32(b, JREG_RAX, 0x8000U);
        jb_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_RDX);
        jit_lea_sib32(b, JREG_RDX, JREG_RAX, JREG_RCX, 0U, 0);
        jb_mov_mr16(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc), JREG_RDX);

        /* Rare FT_DP_DRAW_INC_ENA check -> leaf call only when armed */
        jit_test_mi32(b, JREG_R12,
                      (int32_t)offsetof(PhotonBoard, dp.draw_ctrl),
                      FT_DP_DRAW_INC_ENA);
        uint32_t j_no_dinc = jit_jcc_rel32_ph(b, JCC_E);
        jit_shr_ri32(b, JREG_RAX, 15U);
        jit_mov_rr64(b, C_ARG0, JREG_R12);
        jit_mov_rr32(b, C_ARG1, JREG_RAX);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_diff_draw_inc);
        jit_patch_rel32(b, j_no_dinc, b->pos);
    } else if (u_addr_gen) {
        jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
        jit_mov_mr32(b, JREG_RSP, LSLOT_OLD_DIFF, JREG_RAX);
    }

    /* Step B1.3..B1.5: AUTO-STOP guard + uALT-AD / uMEM/DP + uADDR-GEN */
    uint32_t j_auto_stop = 0U;
    bool     has_auto_stop_chk = u_addr_gen && (!u_alt_ad);
    if (has_auto_stop_chk) {
        /* auto_stop = (addr_gen_ctrl & (AUTO_STOP_ENA | COUNT_SIGN)) == (AUTO_STOP_ENA | COUNT_SIGN) */
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
        jit_and_ri32(b, JREG_RAX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
        jit_cmp_ri32(b, JREG_RAX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
        j_auto_stop = jit_jcc_rel32_ph(b, JCC_E);
    }

    bool static_cas_wr = false;
    bool static_cas_rd = false;

    if (u_alt_ad) {
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jit_mov_ri32(b, C_ARG2, (uint32_t)(mem_dp & 0x1FU));
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_RESULT);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_alt_ad_write);
    } else if (mem_dp != 0U) {
        uint8_t grp = (mem_dp >> 4) & 3U;
        uint8_t sub = mem_dp & 0x0FU;

        if (grp == 3U) {
            /* Group 3: CAS-write (#o60..#o77) — HOTTEST BANK-1 OP! */
            static_cas_wr = true;
            uint32_t j_cas_done = 0U;
            bool     has_inline_fast_cas = (sub == 0U && !u_dp_agen);

            /* Inline zero-call fast path for interior STRIP + SETA(0x55)! */
            if (has_inline_fast_cas) {
                FtFixList slow_cas = { {0}, 0U, false };

                if (u_addr_gen) {
                    /* Bail to slow/stub path if auto_strip_end is active */
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_as_ok = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_patch_rel32(b, j_as_ok, b->pos);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_PRE_AD_REG);
                }

                /* Check mode == FT_ADDR_MODE_STRIP (5) */
                jit_mov_rr32(b, JREG_RAX, JREG_RCX);
                jit_shr_ri32(b, JREG_RAX, 28U);
                jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_ADDR_MODE_STRIP);
                ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));

                /* Select &pb->dp.cached_ctx[proc] (proc = 2 or 3) -> %r8 */
                jit_lea_disp64(b, JREG_R8, JREG_R12,
                               (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 2U * sizeof(FtDpCachedCtx)));
                jit_lea_disp64(b, JREG_R9, JREG_R12,
                               (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 3U * sizeof(FtDpCachedCtx)));
                jit_test_ri32(b, JREG_RCX, UINT32_C(1) << 27);
                jit_cmov_rr64(b, JCC_NE, JREG_R8, JREG_R9);

                if (jit->has_avx512vl) {
                    /* AVX-512VL interior STRIP + SETA(0x55): covers fill_b, src_fifo (BITBLT!), AND bus color! */
                    jit_mov_rm32(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8));
                    /* Check alu8==0x55, plane_ena==0xFF, folded==0 (mask out src_sel byte!) */
                    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
                    jit_and_ri32(b, JREG_RDX, (int32_t)UINT32_C(0xFF00FFFF));
                    jit_cmp_ri32(b, JREG_RDX, 0x0000FF55);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
                    jit_test_rr64(b, JREG_R9, JREG_R9);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));

                    /* Dispatch src_sel (bits 23:16 of eax): 0 = fill_b/bus, 3 = src_fifo (BITBLT) */
                    jit_shr_ri32(b, JREG_RAX, 16U);
                    jit_and_ri32(b, JREG_RAX, 0xFF);
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    uint32_t j_not_s0 = jit_jcc_rel32_ph(b, JCC_NE);

                    /* src_sel == 0 */
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
                    uint32_t j_s0_bus = jit_jcc_rel32_ph(b, JCC_E);
                    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
                    uint32_t j_vload_done0 = jit_jmp_rel32_ph(b);

                    jit_patch_rel32(b, j_s0_bus, b->pos);
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_ST_DATA);
                    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons), 1);
                    uint32_t j_s0_1b = jit_jcc_rel32_ph(b, JCC_BE);
                    jit_mov_rr32(b, JREG_R10, JREG_RCX); /* save mem_addr */
                    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control));
                    jit_shr_ri32(b, JREG_RCX, (uint8_t)FT_MC_COMPONENT_SHIFT);
                    jit_and_ri32(b, JREG_RCX, 3);
                    jit_shl_ri32(b, JREG_RCX, 3U);
                    jb_shr_r32_cl(b, JREG_RAX);
                    jit_mov_rr32(b, JREG_RCX, JREG_R10);
                    jit_patch_rel32(b, j_s0_1b, b->pos);
                    vex_kmovb_kr(b, JK_1, JREG_RAX);
                    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
                    uint32_t j_vload_done1 = jit_jmp_rel32_ph(b);

                    /* src_sel == 3 (BITBLT src_fifo[idx]) */
                    jit_patch_rel32(b, j_not_s0, b->pos);
                    jit_cmp_ri32(b, JREG_RAX, 3);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_movzx_rm8(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                    jit_shr_ri32(b, JREG_RAX, 5U);
                    jit_and_ri32(b, JREG_RAX, 7);
                    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
                    jit_and_ri32(b, JREG_RDX, 7);
                    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl),
                                  FT_DP_DRAW_RAM_MODE);
                    jb_cmov_rr32(b, JCC_E, JREG_RAX, JREG_RDX);
                    jit_shl_ri32(b, JREG_RAX, 5U);
                    evex_vmovdqa32_rm_sib(b, JYMM_16, JREG_R12, JREG_RAX, 0U,
                                         (int32_t)offsetof(PhotonBoard, dp.src_fifo));

                    jit_patch_rel32(b, j_vload_done0, b->pos);
                    jit_patch_rel32(b, j_vload_done1, b->pos);

                    /* word_idx = (mem_addr >> 5) & 0x3FFFF; single 32B EVEX store! */
                    jit_shr_ri32(b, JREG_RCX, 5U);
                    jit_and_ri32(b, JREG_RCX, 0x0003FFFF);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri64(b, JREG_RDX, 5U);
                    jit_add_rr64(b, JREG_R9, JREG_RDX);
                    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_16);
                } else {
                    /* Baseline Wave 4 GPR path (ZERO AVX/VEX/EVEX!) */
                    jit_cmp_mi32(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8), 0x0000FF55);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
                    jit_test_rr64(b, JREG_R9, JREG_R9);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));

                    jit_shr_ri32(b, JREG_RCX, 5U);
                    jit_and_ri32(b, JREG_RCX, 0x0003FFFF);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri64(b, JREG_RDX, 5U);
                    jit_add_rr64(b, JREG_R9, JREG_RDX);

                    int32_t fb_off = (int32_t)offsetof(FtDpCachedCtx, fill_b_planes);
                    for (int32_t qw = 0; qw < 32; qw += 8) {
                        jit_mov_rm64(b, JREG_RAX, JREG_R8, fb_off + qw);
                        jit_mov_mr64(b, JREG_R9, qw, JREG_RAX);
                    }
                }

                /* Mark dirty page: logical_page = FT_PAGE_OFF_VRAM + (word_idx >> 7) */
                jit_shr_ri32(b, JREG_RCX, 7U);
                jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                jit_shr_ri32(b, JREG_RDX, 6U);
                jit_mov_ri32(b, JREG_R10, 1U);
                jb_shl_r64_cl(b, JREG_R10);
                jb_or_mr64_sib(b, JREG_R12, JREG_RDX, 3U,
                               (int32_t)offsetof(PhotonBoard, bulk_dirty), JREG_R10);

                /* Card telemetry + dirty flags */
                jb_add_mi64_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_writes), 1);
                jb_mov_mi8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_dirty), 1U);
                jb_add_mi32_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, dirty_seq), 1);

                if (!is_step1) {
                    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                } else {
                    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                }
                uint32_t j_sk_ip = jit_jcc_rel32_ph(b, JCC_NE);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
                jit_patch_rel32(b, j_sk_ip, b->pos);

                j_cas_done = jit_jmp_rel32_ph(b);
                ft_fl_patch_all(b, &slow_cas, b->pos);
            }

            if ((sub & 0x0CU) != 0U) {
                /* Has pop_sd or pop_msk -> needs exact cycle_count for push-to-pop check */
                emit_sync_cycle_count(b, is_step1, k_in_blk);
            }

            if (jit->has_avx512vl) {
                /* Dispatch ALL general CAS-writes to in-slab AVX-512VL stub!
                 * IN: eax=dp_mem_addr (u_dp_agen applied), ecx=bus_data, edx=sub_flags (bit4=0), esi=dp_addr_byte */
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_RSI, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_RSI, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                if (u_dp_agen) {
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x1F));
                    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
                    jit_and_ri32(b, JREG_RCX, 0x1F);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                }
                jit_mov_ri32(b, JREG_RDX, (uint32_t)sub);
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_no_as = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    uint32_t j_no_as2 = jit_jcc_rel32_ph(b, JCC_NE);
                    jit_or_ri32(b, JREG_RDX, 0x20);
                    jit_patch_rel32(b, j_no_as, b->pos);
                    jit_patch_rel32(b, j_no_as2, b->pos);
                }
                jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_ST_DATA);
                jb_call_stub(b, jit, jit->stub_avx512_cas_write_off);
            } else {
                /* Baseline Wave 4 C leaf helper fallback */
                uint32_t base_fs = (uint32_t)sub | (u_dp_agen ? 0x10U : 0U);
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_mov_ri32(b, JREG_R11, base_fs);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_no_as = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    uint32_t j_no_as2 = jit_jcc_rel32_ph(b, JCC_NE);
                    jit_or_ri32(b, JREG_R11, 0x20);
                    jit_patch_rel32(b, j_no_as, b->pos);
                    jit_patch_rel32(b, j_no_as2, b->pos);
                    jb_set_c_arg4_r32(b, JREG_R11);
                } else {
                    jb_set_c_arg4_i32(b, base_fs);
                }

                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jb_set_c_arg5_r32(b, JREG_R10);

                if (u_addr_gen) {
                    jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, C_ARG2, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_ST_DATA);
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_write);
            }

            if (has_inline_fast_cas) {
                jit_patch_rel32(b, j_cas_done, b->pos);
            }
        } else if (grp == 2U) {
            /* Group 2: CAS-read (#o40..#o57) */
            static_cas_rd = true;
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (jit->has_avx512vl && (sub == 1U || sub == 2U || sub == 3U)) {
                /* Native AVX-512VL Src/Mask/Dst FIFO push with vpshldvd funnel barrel shift! */
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, JREG_RCX, (uint32_t)sub);
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_RDX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, JREG_RSI, u_dp_agen ? 1U : 0U);
                jb_call_stub(b, jit, jit->stub_avx512_cas_read_push_off);
            } else {
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jb_set_c_arg4_r32(b, JREG_R10);
                jb_set_c_arg5_i32(b, u_dp_agen ? 1U : 0U);
                if (u_addr_gen) {
                    jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, C_ARG2, (uint32_t)mem_dp);
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_read);
            }
        } else if (grp == 0U && jit->has_avx512vl && (sub == 10U || sub == 11U || sub == 12U)) {
            /* Pop Src&Dst / Pop Mask / Pop All (#o12..#o14) via AVX-512VL vptestmd stub! */
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (u_dp_agen) {
                jit_movzx_rm8(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
            } else {
                jit_movzx_rm8(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_shl_ri32(b, JREG_RAX, 8U);
            uint32_t pflags = ((sub == 10U || sub == 12U) ? 1U : 0U) |
                              ((sub == 11U || sub == 12U) ? 2U : 0U) |
                              ((uint32_t)sub << 16);
            jit_or_ri32(b, JREG_RAX, (int32_t)pflags);
            jb_call_stub(b, jit, jit->stub_avx512_pop_pix_buf_off);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else if (grp == 0U && sub == 5U) {
            /* Precharge: inline 1 byte store! */
            jb_mov_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 0U);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else if (grp == 0U && (sub == 3U || sub == 4U) && !u_dp_agen) {
            /* RAS for Read / Write (no u_dp_agen hazard): inline! */
            if (u_addr_gen) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
            } else {
                jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_mov_mr32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_addr), JREG_RAX);
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_shr_ri32(b, JREG_RCX, 28U);
            jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_mode), JREG_RCX);
            jit_shr_ri32(b, JREG_RAX, 27U);
            jit_and_ri32(b, JREG_RAX, 1);
            jit_add_ri32(b, JREG_RAX, 2);
            jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_proc), JREG_RAX);
            jb_mov_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 1U);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else {
            /* Remaining Group 0 / Group 1 ops -> direct C leaf helper */
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (u_dp_agen) {
                jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
            } else {
                jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jb_set_c_arg4_r32(b, JREG_R10);
            jit_mov_rm32(b, JREG_R11, JREG_RSP, LSLOT_ST_DATA);
            jb_set_c_arg5_r32(b, JREG_R11);
            if (u_addr_gen) {
                jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
            } else {
                jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_mov_ri32(b, C_ARG2, (uint32_t)mem_dp | (u_dp_agen ? 0x100U : 0U));
            jit_mov_rr64(b, C_ARG0, JREG_R13);
            jit_mov_rr64(b, C_ARG1, JREG_R12);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_umem_dp_misc);
        }
    }

    /* Step B1.5: Address Generator Accumulator & Count Update INLINE! */
    if (u_addr_gen) {
        /* If u_alt_ad is set, check auto_stop here before advancing */
        uint32_t j_alt_stop = 0U;
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
        if (u_alt_ad) {
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
            jit_cmp_ri32(b, JREG_RCX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
            j_alt_stop = jit_jcc_rel32_ph(b, JCC_E);
        }
        /* Check adv mode statically specialized on static_cas_wr / static_cas_rd */
        uint32_t j_no_adv = 0U;
        if (static_cas_wr) {
            /* adv == 1 || adv == 3  <=>  bit 16 set */
            jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 16);
            j_no_adv = jit_jcc_rel32_ph(b, JCC_E);
        } else if (static_cas_rd) {
            /* adv == 2 || adv == 3  <=>  bit 17 set */
            jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 17);
            j_no_adv = jit_jcc_rel32_ph(b, JCC_E);
        } else {
            /* adv == 3  <=>  bits 17:16 == 3 */
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, UINT32_C(0x00030000));
            jit_cmp_ri32(b, JREG_RCX, UINT32_C(0x00030000));
            j_no_adv = jit_jcc_rel32_ph(b, JCC_NE);
        }
        /* use_op1 = (ctrl & DIFF_CTRL_ENA) && (old_diff_acc & 0x8000) */
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_op0));
        jit_test_ri32(b, JREG_RAX, JIT_AGC_DIFF_CTRL_ENA);
        uint32_t j_op0 = jit_jcc_rel32_ph(b, JCC_E);
        jit_test_mi32(b, JREG_RSP, LSLOT_OLD_DIFF, 0x8000U);
        uint32_t j_op0b = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_op1));
        jit_patch_rel32(b, j_op0, b->pos);
        jit_patch_rel32(b, j_op0b, b->pos);
        jb_add_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc), JREG_RCX);
        /* Decrement low 16 bits of addr_gen_ctrl without disturbing upper 16 bits! */
        jit_sub_ri32(b, JREG_RAX, 1);
        jb_mov_mr16(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl), JREG_RAX);
        jit_patch_rel32(b, j_no_adv, b->pos);
        if (u_alt_ad) {
            jit_patch_rel32(b, j_alt_stop, b->pos);
        }
    }

    if (has_auto_stop_chk) {
        jit_patch_rel32(b, j_auto_stop, b->pos);
    }

    /* Step B1.6: DP Address Generator increment INLINE! */
    if (u_dp_agen) {
        jit_movzx_rm8(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_inc));
        jb_add_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc), JREG_RAX);
    }

    /* Step B1.7: uMISC<2:0> Local Devices & IRQ Acknowledges */
    switch (u_misc) {
    case 1U: { /* Local Device Write */
        emit_sync_cycle_count(b, is_step1, k_in_blk);
        jit_mov_rm32(b, JREG_R10, JREG_RSP, LSLOT_ST_DATA);
        jb_set_c_arg4_r32(b, JREG_R10);
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_AD_VAL);
        if (!is_step1) {
            jit_mov_rm32(b, C_ARG2, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_shl_ri32(b, C_ARG2, 31U);
        jit_or_ri32(b, C_ARG2, (int32_t)(exec_idx & 0x7FFFU));
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_local_write);
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RAX);
        *out_may_exit_fast = true;
        break;
    }
    case 2U: { /* Local Device Read */
        emit_sync_cycle_count(b, is_step1, k_in_blk);
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_AD_VAL);
        if (!is_step1) {
            jit_mov_rm32(b, C_ARG2, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_shl_ri32(b, C_ARG2, 31U);
        jit_or_ri32(b, C_ARG2, (int32_t)(exec_idx & 0x7FFFU));
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_local_read);
        break;
    }
    case 3U: /* Sync IRQ Ack (EXT1) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT1_SYNC));
        break;
    case 4U: /* Bus IRQ Ack (EXT4 + clears MAIN-CONTROL<19>) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT4_BUS));
        jb_and_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control), ~FT_MC_INTERRUPT);
        break;
    case 7U: /* FG IRQ Ack (EXT2) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT2_FG));
        break;
    default:
        break;
    }
}

/* Emit inline read_fifo[intr_lvl] pop for `ld rd` (hi3 == 6).
 * Bails to `bails` if FIFO is empty (underflow hazard -> C interpreter!). */
static void emit_ld_rip(IvoryJitBuf *b, uint32_t ld_rd, bool is_step1, FtFixList *bails) {
    /* Locate &asq->read_fifo[intr_lvl] -> %r9 */
    if (!is_step1) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
    } else {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
    }
    jit_mov_ri32(b, JREG_RCX, (uint32_t)sizeof(FtReadFifo));
    /* Multiply by sizeof(FtReadFifo) using shift/lea or conditional select */
    jit_lea_disp64(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[0]));
    jit_lea_disp64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[1]));
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    jit_cmov_rr64(b, JCC_NE, JREG_R9, JREG_R10);

    jit_movzx_rm8(b, JREG_RCX, JREG_R9, (int32_t)offsetof(FtReadFifo, count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* underflow -> bail */

    jit_movzx_rm8(b, JREG_RDX, JREG_R9, (int32_t)offsetof(FtReadFifo, head));
    jit_mov_rm32_sib(b, JREG_RAX, JREG_R9, JREG_RDX, 2U, (int32_t)offsetof(FtReadFifo, data));
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_add_ri32(b, JREG_RDX, 1);
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_ASQ_READ_FIFO_CAP);
    jb_cmov_rr32(b, JCC_AE, JREG_RDX, JREG_R10);
    jb_mov_mr8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, head), JREG_RDX);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, count), JREG_RCX);
    jit_mov_mr32(b, JREG_R9, (int32_t)offsetof(FtReadFifo, last_popped), JREG_RAX);
    emit_store_asq_reg(b, ld_rd, JREG_RAX, JREG_R10);
}

/* Emit inline XL-8136 stack push of 32-bit value in `val_reg`.
 * Bails to `bails` BEFORE modifying state if new_tos == 29 (SOV overflow hazard!). */
static void emit_stack_push(IvoryJitBuf *b, JitReg val_reg, FtFixList *bails) {
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_add_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, 31);
    jit_cmp_ri32(b, JREG_R9, 29);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* SOV -> bail */

    jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), val_reg);
    jit_mov_rr32(b, JREG_R10, JREG_R9);
    jit_add_ri32(b, JREG_R10, 1);
    jit_and_ri32(b, JREG_R10, 31);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sp), JREG_R10);
    jit_and_ri32(b, JREG_R8, (int32_t)~JIT_SSR_TOS_MASK);
    jit_shl_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_or_rr32(b, JREG_R8, JREG_R9);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JREG_R8);
}

/* Emit inline XL-8136 stack pop into `dst_reg` (may be JREG_RAX/RCX/RDX).
 * Bails to `bails` BEFORE modifying state if tos == 31 (SUN underflow hazard!). */
static void emit_stack_pop(IvoryJitBuf *b, JitReg dst_reg, FtFixList *bails) {
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_cmp_ri32(b, JREG_R9, 31);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* SUN -> bail */

    jit_mov_rm32_sib(b, dst_reg, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sp), JREG_R9); /* new_sp = (new_tos+1)&31 == old_tos */
    jit_sub_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, 31);
    jit_and_ri32(b, JREG_R8, (int32_t)~JIT_SSR_TOS_MASK);
    jit_shl_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_or_rr32(b, JREG_R8, JREG_R9);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JREG_R8);
}

/* Emit P3 wait-state pre-check BEFORE any side effect on an instruction that uses P3.
 * Jumps to `bails` if stalled (so C interpreter handles exact stall + deadlock counters). */
static void emit_p3_stall_check(IvoryJitBuf *b, const FtMicroOp *uop, FtFixList *bails) {
    if (!uop_is_p3_op(uop)) {
        return;
    }
    bool want_rx = (((uop->b1_pix_path >> 4) & 7U) == 7U);
    bool want_tx = ((uop->b1_pix_path & (1U << 2)) != 0U);

    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, interboard_ctrl), FT_IB_ENABLE);
    uint32_t j_ib_off = jit_jcc_rel32_ph(b, JCC_E);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    if (want_rx) {
        jit_movzx_rm8(b, JREG_RAX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask));
        jb_shr_r32_cl(b, JREG_RAX);
        jit_test_ri32(b, JREG_RAX, 1U);
        ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    }
    if (want_tx) {
        jit_movzx_rm8(b, JREG_RAX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.tx_ready_mask));
        jb_shr_r32_cl(b, JREG_RAX);
        jit_test_ri32(b, JREG_RAX, 1U);
        ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    }
    jit_patch_rel32(b, j_ib_off, b->pos);
}

/* Emit the active body of a non-branching instruction (or the IPU + Bank1 + ld_rip part
 * of any instruction). Does NOT execute control transfer or advance PC. */
static void emit_insn_body(IvoryJitBuf *b, const FtAsqJit *jit, const FtMicroOp *uop,
                           uint32_t exec_idx, bool is_step1, uint32_t k_in_blk,
                           FtFixList *pre_bails, bool *out_may_exit_fast) {
    *out_may_exit_fast = false;

    /* P3 stall pre-check BEFORE mutating any architectural state! */
    emit_p3_stall_check(b, uop, pre_bails);

    bool has_b1      = (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U;
    bool u_addr_gen  = (uop->b1_flags & FT_B1F_ADDR_GEN) != 0U;
    bool u_dp_agen   = (uop->b1_flags & FT_B1F_DP_ADDR_GEN) != 0U;
    bool u_alt_ad    = (uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U;
    uint8_t u_misc   = uop->b1_misc & 7U;
    uint8_t mem_dp   = uop->b1_mem_dp;

    bool need_pre_ad = has_b1 && !u_alt_ad && (mem_dp != 0U) && (!u_addr_gen || !u_dp_agen);
    bool need_pre_sm = (has_b1 && u_misc == 6U) || (uop->kind == (uint8_t)FT_UOP_INTRA);
    bool need_st     = has_b1 && ((mem_dp != 0U && !u_alt_ad) || u_misc == 1U);
    bool need_res    = has_b1 && u_alt_ad;
    bool need_ad     = has_b1 && (u_misc == 1U || u_misc == 2U);
    bool need_cond   = psu_uses_cond(uop);
    bool is_short    = (uop->kind == (uint8_t)FT_UOP_SHORT);
    bool is_st       = is_short && (uop->psu_op == 0x09U);
    bool is_ld_rip   = is_short && (((uop->bank0 >> 29) & 7U) == 6U);
    uint32_t ld_rd   = (uop->bank0 >> 24) & 31U;

    /* Pre-check ld_rip FIFO non-empty BEFORE mutating IPU/Bank1! */
    if (is_ld_rip) {
        if (!is_step1) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_lea_disp64(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[0]));
        jit_lea_disp64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[1]));
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jit_cmov_rr64(b, JCC_NE, JREG_R9, JREG_R10);
        jit_cmp_mi8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, count), 0U);
        ft_fl_add(pre_bails, jit_jcc_rel32_ph(b, JCC_E));
    }

    if (need_pre_ad) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_AD_REG, JREG_RAX);
    }
    if (need_pre_sm) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, soft_matte_sum));
        jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_SOFT_MATTE, JREG_RAX);
        if (uop->kind == (uint8_t)FT_UOP_INTRA) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod));
            jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_PIX_PROD, JREG_RAX);
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod_fudged));
            jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_PIX_FUDGED, JREG_RAX);
        }
    }
    if (need_st && !is_st) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, last_ad_bus_val));
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
    }

    if (is_short) {
        bool latch_ras_dbus = is_st && !u_alt_ad && (mem_dp == 4U);
        emit_ipu_op(b, uop->bank0 & UINT32_C(0x00FFFFFF),
                    need_res, need_ad, need_cond, is_st, latch_ras_dbus,
                    need_cond, is_step1);
    } else {
        if (need_res) {
            jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_RESULT, 0U);
        }
        if (need_ad) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
        }
    }

    if (has_b1) {
        emit_bank1_op(b, jit, uop, exec_idx, is_step1, k_in_blk, out_may_exit_fast);
    }

    if (is_ld_rip) {
        FtFixList dummy = { {0}, 0U, false };
        emit_ld_rip(b, ld_rd, is_step1, &dummy);
    }
}

/* Emit non-branching FT_UOP_INTRA action (push/pop/peek/ext read/write/reg read) */
static void emit_intra_psu(IvoryJitBuf *b, const FtMicroOp *uop, FtFixList *pre_bails) {
    uint32_t op3   = (uop->bank0 >> 21) & 7U;
    uint32_t ra    = (uop->bank0 >> 16) & 31U;
    uint32_t ext2  = (uop->bank0 >> 11) & 31U;
    uint32_t sub11 = uop->bank0 & 0x7FFU;
    uint32_t cop2  = (uop->bank0 >> 22) & 3U;

    if (op3 == 0U && ext2 == 0U) { /* push ra */
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        emit_stack_push(b, JREG_RAX, pre_bails);
    } else if (op3 == 4U && ext2 == 0U) { /* push ad */
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        emit_stack_push(b, JREG_RAX, pre_bails);
    } else if (op3 == 2U && ext2 == 0U) { /* pop ra */
        emit_stack_pop(b, JREG_RAX, pre_bails);
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
    } else if (op3 == 5U && ext2 == 0U) { /* pop ad */
        emit_stack_pop(b, JREG_RAX, pre_bails);
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
    } else if ((op3 == 2U || op3 == 5U) && ext2 == 1U) { /* peek ra / ad */
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
        if (op3 == 2U) {
            emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        } else {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        }
    } else if (op3 == 1U || (cop2 == 3U && (ext2 & 0x18U) == 0x18U)) {
        uint32_t extn = ext2 & 0x0FU;
        uint8_t  reg5 = (uint8_t)(((extn - 8U) << 3) | ((sub11 >> 8) & 7U));
        if (op3 == 1U) {
            emit_load_asq_reg(b, C_ARG3, ra, JREG_R10);
        } else {
            jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        }
        jit_mov_ri32(b, C_ARG2, (uint32_t)reg5);
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_alt_ad_write);
    } else if (op3 == 3U || cop2 == 3U) {
        if ((ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            if (extn == 15U && sub11 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ila));
            } else if (extn <= 3U) {
                uint8_t reg5 = (uint8_t)((extn << 3) | ((sub11 >> 8) & 7U));
                if (reg5 == 0x06U) {
                    jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
                } else if (reg5 == 0x08U) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
                } else if (reg5 == 0x0AU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                } else if (reg5 == 0x0CU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else if (reg5 == 0x18U) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_SOFT_MATTE);
                } else if (reg5 == 0x1AU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_PIX_PROD);
                } else if (reg5 == 0x1CU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_PIX_FUDGED);
                } else {
                    jit_mov_rr64(b, C_ARG0, JREG_R12);
                    jit_mov_ri32(b, C_ARG1, (uint32_t)reg5);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ad_read);
                }
            } else {
                jit_mov_ri32(b, JREG_RAX, 0U);
            }
        } else {
            switch (ext2) {
            case 0x09U: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr)); break;
            case 0x0BU: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, iea)); break;
            case 0x0DU: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ifa)); break;
            default:    jit_mov_ri32(b, JREG_RAX, 0U); break;
            }
        }
        if (op3 == 3U) {
            emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        } else {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        }
    }
}

/* ========================================================================== *
 * 5. Superblock / Trace Compiler (Canonical Sequential Entry State)          *
 * ========================================================================== */

/* Check if a delay slot (with b_bit == 1 statically known) is active or neutralized */
static bool ds_is_active_when_taken(const FtMicroOp *ds) {
    return (ds->kind == (uint8_t)FT_UOP_SHORT) &&
           (ds->psu_op == 0x0BU || ds->psu_op == 0x0FU ||
            ds->psu_op == 0x05U || ds->psu_op == 0x04U);
}

static bool ds_is_fusable_when_taken(const FtMicroOp *ds) {
    if (ds->valid == 0U) {
        return false;
    }
    if ((ds->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) != 0U) {
        return false;
    }
    if (!ds_is_active_when_taken(ds)) {
        return true; /* Neutralized NOP: compiles to 0 instructions, +1 cycle! */
    }
    if (ds->psu_op == 0x04U || (ds->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U) {
        return false; /* rfi1 or illegal delay-slot control transfer */
    }
    if (uop_is_p3_op(ds) || uop_enqueues_pipe(ds)) {
        return false; /* Keep P3/pipe delay slots in exact C path */
    }
    if ((ds->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (ds->b1_misc & 7U) == 1U) {
        return false; /* Local write in delay slot -> let C check exit_fast */
    }
    if (((ds->bank0 >> 29) & 7U) == 6U) {
        return false; /* ld_rip in delay slot */
    }
    return ipu_op_supported(ds->bank0 & UINT32_C(0x00FFFFFF));
}

/* Emit delay slot body for a TAKEN branch (b_bit == 1 statically known). */
static void emit_taken_delay_slot(IvoryJitBuf *b, const FtAsqJit *jit,
                                  const FtMicroOp *ds, uint32_t ds_pc, uint32_t k_in_blk) {
    if (!ds_is_active_when_taken(ds)) {
        return; /* Neutralized! Zero instructions! */
    }
    FtFixList dummy = { {0}, 0U, false };
    bool may_exit = false;
    emit_insn_body(b, jit, ds, ds_pc, false, k_in_blk, &dummy, &may_exit);
    if (ds->psu_op == 0x0FU) {
        /* ovneuti: stack[tos]++ */
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
        jit_add_ri32(b, JREG_RAX, 1);
        jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
    }
}

/* Helper to emit superblock exit to static or dynamic target PC with cycle delta `k_done` */
static void emit_block_jump_static(IvoryJitBuf *b, const FtAsqJit *jit,
                                   uint32_t start_pc, uint32_t loop_body_off,
                                   uint32_t l_max, uint32_t k_done, uint32_t target_pc,
                                   bool force_exit, uint32_t force_reason) {
    if (k_done != 0U) {
        jit_sub_ri32(b, JREG_R14, (int32_t)k_done);
        jit_add_ri32(b, JREG_R15, (int32_t)k_done);
    }
    if (force_exit) {
        jit_mov_ri32(b, JREG_RCX, target_pc & 0x7FFFU);
        jit_mov_ri32(b, JREG_RAX, force_reason);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        return;
    }
    if (target_pc == start_pc) {
        /* Direct tight backward loop chaining! Zero indirect dispatch! */
        jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
        uint32_t j_loop = jit_jcc_rel32_ph(b, JCC_AE);
        jit_patch_rel32(b, j_loop, loop_body_off);
        jit_mov_ri32(b, JREG_RCX, start_pc & 0x7FFFU);
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        return;
    }
    jit_mov_ri32(b, JREG_RCX, target_pc & 0x7FFFU);
    jb_jmp_stub(b, jit, jit->stub_dispatch_off);
}

/* Emit idle-poll check on a loop-closing backward branch (br/brp/endloop/rts/bsrstk/brstk)
 * when the block may have had NO VRAM/DP/P3/local write.
 * If idle_poll_had_write != 0: fast-clear idle_poll state inline!
 * If idle_poll_had_write == 0 && intr_lvl == 0: call ft_asq_jit_idle_poll_check; if parked, exit! */
static void emit_loop_closer_idle_check(IvoryJitBuf *b, const FtAsqJit *jit,
                                        const FtMicroOp *uop, uint32_t exec_idx,
                                        JitReg target_reg, uint32_t target_imm, bool target_is_reg,
                                        uint32_t k_done, bool blk_had_write,
                                        FtFixList *park_exits) {
    if (blk_had_write) {
        /* Fast path: active draw/P3 loop already set idle_poll_had_write=1 -> just clear it! */
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_pc), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_fp), 0U);
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_refresh_fp), 0U);
        return;
    }

    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
    uint32_t j_isr = jit_jcc_rel32_ph(b, JCC_NE);

    jit_cmp_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
    uint32_t j_no_wr = jit_jcc_rel32_ph(b, JCC_E);
    /* Had write earlier before this block -> clear and continue */
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_pc), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_fp), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_refresh_fp), 0U);
    uint32_t j_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_no_wr, b->pos);
    if (target_is_reg) {
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, target_reg);
        jit_mov_rr32(b, C_ARG2, target_reg);
    } else {
        jit_mov_ri32(b, C_ARG2, target_imm & 0x7FFFU);
    }
    jit_mov_rr64(b, C_ARG0, JREG_R12);
    jit_mov_ri32(b, C_ARG1, exec_idx);
    jit_mov_ri32(b, C_ARG3, (uint32_t)uop->kind);
    jb_set_c_arg4_i32(b, uop->bank0);
    jb_set_c_arg5_i32(b, uop->bank1);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_idle_poll_check);
    if (target_is_reg) {
        jit_mov_rm32(b, target_reg, JREG_RSP, LSLOT_TMP_TARGET);
    }
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    if (park_exits != NULL) {
        ft_fl_add(park_exits, jit_jcc_rel32_ph(b, JCC_NE));
    } else {
        uint32_t j_not_parked = jit_jcc_rel32_ph(b, JCC_E);
        if (k_done != 0U) {
            jit_sub_ri32(b, JREG_R14, (int32_t)k_done);
            jit_add_ri32(b, JREG_R15, (int32_t)k_done);
        }
        if (target_is_reg) {
            jit_mov_rr32(b, JREG_RCX, target_reg);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
        } else {
            jit_mov_ri32(b, JREG_RCX, target_imm & 0x7FFFU);
        }
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        jit_patch_rel32(b, j_not_parked, b->pos);
    }

    jit_patch_rel32(b, j_done, b->pos);
    jit_patch_rel32(b, j_isr, b->pos);
}

/* Classify whether a micro-op enqueues ONLY a non-sync 1-cycle ad_pipe write
 * (safe to drain inline at the start of the next instruction in the same superblock). */
static bool uop_enqueues_inline_ad_pipe(const FtMicroOp *uop) {
    bool has_b1 = (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U;
    if (has_b1) {
        if ((uop->b1_misc & 7U) == 2U) {
            return false; /* read_pipe */
        }
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) == 0U && uop->b1_mem_dp != 0U) {
            uint8_t grp = (uop->b1_mem_dp >> 4) & 3U;
            uint8_t sub = uop->b1_mem_dp & 0x0FU;
            if ((grp == 0U && sub == 2U) || (grp == 2U && sub >= 8U)) {
                return false; /* read_pipe */
            }
        }
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            uint8_t reg5 = uop->b1_mem_dp & 0x1FU;
            return (reg5 >= 0x06U && reg5 != 0x19U);
        }
    }
    if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        uint32_t cop2 = (uop->bank0 >> 22) & 3U;
        if ((op3 == 1U || (cop2 == 3U && (ext2 & 0x18U) == 0x18U)) &&
            (ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            if (extn >= 8U && extn <= 11U) {
                uint8_t reg5 = (uint8_t)(((extn - 8U) << 3) | ((uop->bank0 >> 8) & 7U));
                return (reg5 >= 0x06U && reg5 != 0x19U);
            }
        }
    }
    return false;
}

static bool uop_has_pre_bail(const FtMicroOp *uop) {
    if (uop_is_p3_op(uop)) {
        return true;
    }
    if (uop->kind == (uint8_t)FT_UOP_SHORT) {
        if (((uop->bank0 >> 29) & 7U) == 6U) {
            return true; /* ld_rip FIFO check */
        }
        if (uop->psu_op == 0x07U) {
            return true; /* loop stack push */
        }
        if (((uop->bank0 >> 29) & 7U) == 1U ||
            uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
            uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
            uop->psu_op == 0x0EU) {
            return true; /* stack check */
        }
    } else if (uop->kind == (uint8_t)FT_UOP_LONG_BSR ||
               uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
               uop->kind == (uint8_t)FT_UOP_LONG_SOB) {
        return true;
    } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        if ((op3 == 0U || op3 == 4U || op3 == 2U || op3 == 5U) && ext2 == 0U) {
            return true; /* push / pop */
        }
    }
    return false;
}

/* Compile a canonical superblock starting at `start_pc` for microcode group `g`.
 * Returns the arena offset (> 1), or FT_ASQ_ENTRY_BAIL (1) if instruction 0 must bail. */
static uint32_t ft_asq_jit_compile_block(FtAsqJit *jit, const PhotonBoard *pb,
                                         uint32_t group_id, uint32_t start_pc) {
    start_pc &= 0x7FFFU;
    uint32_t *entry_tbl = jit->groups[group_id].entry_off;
    const FtMicroOp *uops = pb->uop_cache;
    if (entry_tbl == NULL || uops == NULL) {
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Pass 1: Scan superblock instructions (with mid-block bf/bt fall-through & inline ad_pipe drain) */
    uint32_t n_insns         = 0U;
    uint32_t l_max           = 0U;
    bool     has_term        = false;
    bool     ends_pipe       = false;
    bool     blk_had_write   = false;
    bool     ad_pipe_pending = false;
    bool     is_mid_bf[FT_ASQ_JIT_MAX_BLK_INSNS];
    bool     drain_ad_before[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t mid_bf_count    = 0U;
    memset(is_mid_bf, 0, sizeof(is_mid_bf));
    memset(drain_ad_before, 0, sizeof(drain_ad_before));

    while (n_insns < FT_ASQ_JIT_MAX_BLK_INSNS) {
        uint32_t pc = (start_pc + n_insns) & 0x7FFFU;
        const FtMicroOp *uop = &uops[pc];

        /* revneut in canonical state (b_bit == 0) is statically neutralized! */
        bool is_canon_revneut = (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U &&
                                 uop->valid != 0U &&
                                 (uop->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) == 0U);
        if (!is_canon_revneut && !uop_is_compilable(uop)) {
            if (ad_pipe_pending) {
                ends_pipe = true;
            }
            break;
        }

        /* If previous instruction enqueued a 1-cycle ad_pipe write, ensure this instruction
         * cannot bail before draining it (otherwise stop block before this instruction). */
        if (ad_pipe_pending) {
            if (!is_canon_revneut && (uop_has_pre_bail(uop) ||
                                      ((uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U))) {
                ends_pipe = true;
                break;
            }
            drain_ad_before[n_insns] = true;
            ad_pipe_pending          = false;
        }

        if (is_canon_revneut) {
            n_insns++;
            if (n_insns > l_max) {
                l_max = n_insns;
            }
            continue;
        }

        /* Check if this is a control-transfer instruction */
        bool is_ctrl = (uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U;
        if (is_ctrl) {
            /* Check br . self-spin -> bail so idle-park triggers immediately */
            if ((uop->kind == (uint8_t)FT_UOP_LONG_BR ||
                 (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 4U)) &&
                (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) == 0U) {
                int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_BR)
                                   ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                                   : ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
                if ((((uint32_t)((int32_t)pc + disp)) & 0x7FFFU) == pc) {
                    break;
                }
            }
            /* Check if taken delay slot is fusable and branch itself doesn't enqueue pipe/P3 */
            uint32_t ds_pc = (pc + 1U) & 0x7FFFU;
            if (uop_enqueues_pipe(uop) || uop_is_p3_op(uop) ||
                ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U) ||
                !ds_is_fusable_when_taken(&uops[ds_pc])) {
                break;
            }
            if (uop_writes_activity(uop)) {
                blk_had_write = true;
            }

            /* Superblock trace fall-through across short conditional bf/bt when next insn is compilable! */
            bool is_short_bf_bt = (uop->kind == (uint8_t)FT_UOP_SHORT &&
                                   ((uop->bank0 >> 30) & 3U) == 1U);
            if (is_short_bf_bt && mid_bf_count < 8U &&
                (n_insns + 1U) < FT_ASQ_JIT_MAX_BLK_INSNS) {
                const FtMicroOp *nxt = &uops[ds_pc];
                bool nxt_rev = (nxt->kind == (uint8_t)FT_UOP_SHORT && nxt->psu_op == 0x05U &&
                                nxt->valid != 0U &&
                                (nxt->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) == 0U);
                if (nxt_rev || uop_is_compilable(nxt)) {
                    is_mid_bf[n_insns] = true;
                    mid_bf_count++;
                    uint32_t taken_len = n_insns + 2U;
                    if (taken_len > l_max) {
                        l_max = taken_len;
                    }
                    n_insns++;
                    continue;
                }
            }

            n_insns++;
            if (n_insns + 1U > l_max) {
                l_max = n_insns + 1U; /* Branch + fused delay slot */
            }
            has_term = true;
            break;
        }

        if (uop_writes_activity(uop)) {
            blk_had_write = true;
        }
        n_insns++;
        if (n_insns > l_max) {
            l_max = n_insns;
        }

        /* End block on read_pipe / sync-ad_pipe / P3; continue on inline non-sync ad_pipe! */
        if (uop_is_p3_op(uop)) {
            ends_pipe = true;
            break;
        }
        if (uop_enqueues_pipe(uop)) {
            if (uop_enqueues_inline_ad_pipe(uop) &&
                !((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U) &&
                n_insns < FT_ASQ_JIT_MAX_BLK_INSNS) {
                ad_pipe_pending = true;
            } else {
                ends_pipe = true;
                break;
            }
        }
    }
    if (ad_pipe_pending) {
        ends_pipe = true;
    }

    if (n_insns == 0U) {
        entry_tbl[start_pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Pass 2: Emit baseline x86-64 GPR machine code */
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* Block entry budget guard: safe_rem >= l_max */
    jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
    uint32_t j_entry_low = jit_jcc_rel32_ph(b, JCC_B);

    uint32_t loop_body_off = b->pos;

    /* Track per-instruction mid-block bailouts & out-of-line cold taken bf/bt exits */
    uint32_t  bail_pc_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t  bail_k_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    FtFixList bail_fl_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t  num_bail_sites = 0U;

    uint32_t  mid_bf_j_taken[8];
    uint32_t  mid_bf_idx[8];
    uint32_t  num_mid_bf_emitted = 0U;

    for (uint32_t i = 0U; i < n_insns; i++) {
        uint32_t         pc       = (start_pc + i) & 0x7FFFU;
        const FtMicroOp *uop      = &uops[pc];
        bool             is_last  = (i + 1U == n_insns);
        bool             is_term  = is_last && has_term;

        /* Drain 1-cycle ad_pipe write enqueued by previous instruction inside this superblock */
        if (drain_ad_before[i]) {
            jit_mov_rr64(b, C_ARG0, JREG_R13);
            jit_mov_rr64(b, C_ARG1, JREG_R12);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_ad_pipe_advance);
        }

        /* Statically neutralized revneut in canonical state -> emit 0 bytes! */
        if (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U) {
            continue;
        }

        FtFixList pre_bails = { {0}, 0U, false };
        bool may_exit_fast  = false;

        /* Mid-block short conditional bf/bt: hot NOT-taken falls straight through! */
        if (is_mid_bf[i]) {
            uint32_t c_bit = (uop->bank0 >> 29) & 1U;
            emit_insn_body(b, jit, uop, pc, false, i, &pre_bails, &may_exit_fast);
            if (pre_bails.count > 0U) {
                bail_pc_list[num_bail_sites] = pc;
                bail_k_list[num_bail_sites]  = i;
                bail_fl_list[num_bail_sites] = pre_bails;
                num_bail_sites++;
            }
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            mid_bf_j_taken[num_mid_bf_emitted] = jit_jcc_rel32_ph(b, JCC_E);
            mid_bf_idx[num_mid_bf_emitted]     = i;
            num_mid_bf_emitted++;
            continue;
        }

        /* Pre-check stack overflow/underflow for control transfers BEFORE running body! */
        if (is_term) {
            if (uop->kind == (uint8_t)FT_UOP_LONG_BSR) {
                /* Pre-check push won't hit tos==29 */
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 28);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
                       uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
                       (uop->kind == (uint8_t)FT_UOP_SHORT &&
                        (((uop->bank0 >> 29) & 7U) == 1U ||
                         uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
                         uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
                         uop->psu_op == 0x0EU))) {
                /* Pre-check stack not empty (tos == 31 -> SUN hazard -> bail) */
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 31);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            }
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x07U) {
            /* loop: pre-check push won't hit tos==29 */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 28);
            ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
        } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
            uint32_t op3  = (uop->bank0 >> 21) & 7U;
            uint32_t ext2 = (uop->bank0 >> 11) & 31U;
            if ((op3 == 0U || op3 == 4U) && ext2 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 28);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            } else if ((op3 == 2U || op3 == 5U) && ext2 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 31);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            }
        }

        emit_insn_body(b, jit, uop, pc, false, i, &pre_bails, &may_exit_fast);

        if (pre_bails.count > 0U) {
            bail_pc_list[num_bail_sites] = pc;
            bail_k_list[num_bail_sites]  = i;
            bail_fl_list[num_bail_sites] = pre_bails;
            num_bail_sites++;
        }

        if (!is_term) {
            /* Non-branching PSU actions */
            if (uop->kind == (uint8_t)FT_UOP_SHORT) {
                if (uop->psu_op == 0x07U) { /* loop: push fetch_addr = (intr_lvl<<31) | (pc+1) */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                    jit_shl_ri32(b, JREG_RAX, 31U);
                    jit_or_ri32(b, JREG_RAX, (int32_t)((pc + 1U) & 0x7FFFU));
                    FtFixList dummy = { {0}, 0U, false };
                    emit_stack_push(b, JREG_RAX, &dummy);
                } else if (uop->psu_op == 0x0FU) { /* ovneuti: stack[tos]++ */
                    jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
                    jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
                    jit_add_ri32(b, JREG_RAX, 1);
                    jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
                }
            } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
                FtFixList dummy = { {0}, 0U, false };
                emit_intra_psu(b, uop, &dummy);
            }

            /* Check runtime exit_fast after uMISC==1 (local write) */
            if (may_exit_fast) {
                jit_cmp_mi32(b, JREG_RSP, LSLOT_TMP_TARGET, 0);
                uint32_t j_no_ex = jit_jcc_rel32_ph(b, JCC_E);
                emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                       i + 1U, (pc + 1U) & 0x7FFFU, true, FT_JIT_EXIT_BREAK);
                jit_patch_rel32(b, j_no_ex, b->pos);
            }

            /* Check multi-board P3 traffic break */
            if (uop_is_p3_op(uop)) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, p3_break), 0);
                uint32_t j_no_p3 = jit_jcc_rel32_ph(b, JCC_E);
                emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                       i + 1U, (pc + 1U) & 0x7FFFU, true, FT_JIT_EXIT_BREAK);
                jit_patch_rel32(b, j_no_p3, b->pos);
            }
            continue;
        }

        /* ----- Control-Transfer Terminator with Static Delay-Slot Fusion ----- */
        uint32_t         ds_pc   = (pc + 1U) & 0x7FFFU;
        const FtMicroOp *ds_uop  = &uops[ds_pc];
        uint32_t         k_taken = i + 2U;
        uint32_t         k_nt    = i + 1U;

        if (uop->kind == (uint8_t)FT_UOP_LONG_BR ||
            (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 4U)) {
            int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_BR)
                               ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                               : ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            if (target <= pc) {
                emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RAX, target, false,
                                            k_taken, blk_had_write, NULL);
            }
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP) {
            int32_t  disp   = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            if (target <= pc) {
                emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RAX, target, false,
                                            k_taken, blk_had_write, NULL);
            }
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_BSR) {
            int32_t  disp   = ft_jit_sext32(uop->bank0 & UINT32_C(0x0FFFFFFF), 28U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            jit_shl_ri32(b, JREG_RAX, 31U);
            jit_or_ri32(b, JREG_RAX, (int32_t)ds_pc);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_push(b, JREG_RAX, &dummy);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
                   (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 1U)) {
            /* Hardware loop counter decrement: sob (LONG or SHORT) */
            int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_SOB)
                               ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                               : ((int32_t)((uop->bank0 >> 24) & 31U) - 32);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;

            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_sub_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            uint32_t j_exit_loop = jit_jcc_rel32_ph(b, JCC_E);

            /* TAKEN (hot fall-through!) */
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);

            /* NOT TAKEN (nv == 0): pop stack, canonical state at ds_pc! */
            jit_patch_rel32(b, j_exit_loop, b->pos);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 30) & 3U) == 1U) {
            /* Short conditional branch: bf (c_bit=0) / bt (c_bit=1) */
            uint32_t c_bit  = (uop->bank0 >> 29) & 1U;
            uint32_t imm5   = (uop->bank0 >> 24) & 31U;
            uint32_t target = (pc + imm5) & 0x7FFFU;

            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_nt = jit_jcc_rel32_ph(b, JCC_NE);

            /* TAKEN */
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);

            /* NOT TAKEN -> canonical state at ds_pc */
            jit_patch_rel32(b, j_nt, b->pos);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT &&
                   (uop->psu_op == 0x08U || uop->psu_op == 0x0CU)) {
            /* endloop.f (0x08, exit if cond==0) / endloop.t (0x0C, exit if cond==1) */
            uint32_t c_bit = (uop->psu_op == 0x0CU) ? 1U : 0U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_exit_loop = jit_jcc_rel32_ph(b, JCC_E);

            /* LOOP BACK (TAKEN): target = stack[tos] */
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RCX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RCX);

            emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RCX, 0U, true,
                                        k_taken, blk_had_write, NULL);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            jit_sub_ri32(b, JREG_R14, (int32_t)k_taken);
            jit_add_ri32(b, JREG_R15, (int32_t)k_taken);
            jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_TMP_TARGET);
            /* Verify intr_lvl unchanged */
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_shr_ri32(b, JREG_RDX, 31U);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
            jit_cmp_rm32(b, JREG_RDX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            uint32_t j_lvl_chg = jit_jcc_rel32_ph(b, JCC_NE);
            /* Fast self-loop compare: if target == start_pc && r14d >= l_max -> loop_body_off! */
            jit_cmp_ri32(b, JREG_RCX, (int32_t)start_pc);
            uint32_t j_not_self = jit_jcc_rel32_ph(b, JCC_NE);
            jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
            uint32_t j_self_ok = jit_jcc_rel32_ph(b, JCC_AE);
            jit_patch_rel32(b, j_self_ok, loop_body_off);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);

            jit_patch_rel32(b, j_not_self, b->pos);
            jb_jmp_stub(b, jit, jit->stub_dispatch_off);

            jit_patch_rel32(b, j_lvl_chg, b->pos);
            jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), JREG_RDX);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);

            /* EXIT LOOP (NOT TAKEN): pop stack, canonical state at ds_pc */
            jit_patch_rel32(b, j_exit_loop, b->pos);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT &&
                   (uop->psu_op == 0x0AU || uop->psu_op == 0x0DU || uop->psu_op == 0x0EU)) {
            /* Indirect stack transfers: bsrstk (0x0A), rts (0x0D), brstk (0x0E) */
            if (uop->psu_op == 0x0AU) {
                jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
                jit_mov_rm32_sib(b, JREG_RCX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
                jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                jit_shl_ri32(b, JREG_RAX, 31U);
                jit_or_ri32(b, JREG_RAX, (int32_t)ds_pc);
                jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            } else if (uop->psu_op == 0x0DU) {
                FtFixList dummy = { {0}, 0U, false };
                emit_stack_pop(b, JREG_RCX, &dummy);
            } else { /* 0x0E brstk */
                FtFixList dummy = { {0}, 0U, false };
                emit_stack_pop(b, JREG_RCX, &dummy);
                jit_add_ri32(b, JREG_RCX, (int32_t)pc);
                jit_and_ri32(b, JREG_RCX, 0x7FFF);
                jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                jit_shl_ri32(b, JREG_RAX, 31U);
                jit_or_rr32(b, JREG_RCX, JREG_RAX);
            }
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RCX);
            emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RCX, 0U, true,
                                        k_taken, blk_had_write, NULL);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            jit_sub_ri32(b, JREG_R14, (int32_t)k_taken);
            jit_add_ri32(b, JREG_R15, (int32_t)k_taken);
            jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_TMP_TARGET);
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_shr_ri32(b, JREG_RDX, 31U);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
            jit_cmp_rm32(b, JREG_RDX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            uint32_t j_lvl_chg = jit_jcc_rel32_ph(b, JCC_NE);
            jb_jmp_stub(b, jit, jit->stub_dispatch_off);

            jit_patch_rel32(b, j_lvl_chg, b->pos);
            jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), JREG_RDX);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        }
    }

    /* Fall-through block exit (when block did not end on a control transfer) */
    if (!has_term) {
        uint32_t fall_pc = (start_pc + n_insns) & 0x7FFFU;
        emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                               n_insns, fall_pc, ends_pipe, FT_JIT_EXIT_BREAK);
    }

    /* Out-of-line cold taken exits for mid-block bf/bt instructions */
    for (uint32_t m = 0U; m < num_mid_bf_emitted; m++) {
        uint32_t         bi     = mid_bf_idx[m];
        uint32_t         b_pc   = (start_pc + bi) & 0x7FFFU;
        uint32_t         ds_pc  = (b_pc + 1U) & 0x7FFFU;
        const FtMicroOp *b_uop  = &uops[b_pc];
        const FtMicroOp *ds_uop = &uops[ds_pc];
        uint32_t         imm5   = (b_uop->bank0 >> 24) & 31U;
        uint32_t         target = (b_pc + imm5) & 0x7FFFU;
        jit_patch_rel32(b, mid_bf_j_taken[m], b->pos);
        emit_taken_delay_slot(b, jit, ds_uop, ds_pc, bi + 1U);
        emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                               bi + 2U, target, false, 0U);
    }

    /* Entry low-budget exit (0 cycles of this block executed) */
    jit_patch_rel32(b, j_entry_low, b->pos);
    jit_mov_ri32(b, JREG_RCX, start_pc);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
    jb_jmp_stub(b, jit, jit->stub_exit_common_off);

    /* Mid-block runtime bailout landing pads (exact pc = start_pc + i, exact spent += i) */
    for (uint32_t s = 0U; s < num_bail_sites; s++) {
        ft_fl_patch_all(b, &bail_fl_list[s], b->pos);
        if (bail_k_list[s] != 0U) {
            jit_sub_ri32(b, JREG_R14, (int32_t)bail_k_list[s]);
            jit_add_ri32(b, JREG_R15, (int32_t)bail_k_list[s]);
        }
        jit_mov_ri32(b, JREG_RCX, bail_pc_list[s]);
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BAIL);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
    }

    if (b->oom) {
        entry_tbl[start_pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    uint32_t off = ft_asq_jit_publish_code(jit, jit->scratch, b->pos);
    if (off == 0U) {
        return FT_ASQ_ENTRY_BAIL;
    }
    entry_tbl[start_pc] = off;
    jit->blocks_compiled++;
    return off;
}

/* ========================================================================== *
 * 6. 1-Cycle Step Compiler for Fast 4-Board P3 Lockstep (`active4_ib`)       *
 * ========================================================================== */

/* Compiles a 1-cycle native x86-64 step function for `pc` (handles both b_bit==0 and b_bit==1).
 * Returns arena offset (> 1), or FT_ASQ_ENTRY_BAIL if `pc` must execute in C.
 * Calling convention (inside step1_enter_fn):
 *   IN : %r13 = card, %r12 = pb, %rbx = &pb->asq
 *   OUT: %eax = 1 (executed 1 cycle, updated ca/intr_level/next_ca/ssr.B),
 *        %eax = 0 (bail to C with ZERO architectural state mutated!) */
static uint32_t ft_asq_jit_compile_step1(FtAsqJit *jit, const PhotonBoard *pb,
                                         uint32_t group_id, uint32_t pc) {
    pc &= 0x7FFFU;
    uint32_t *step1_tbl = jit->groups[group_id].step1_off;
    const FtMicroOp *uop = (pb->uop_cache != NULL) ? &pb->uop_cache[pc] : NULL;
    if (step1_tbl == NULL || uop == NULL || !uop_is_compilable(uop)) {
        if (step1_tbl != NULL) {
            step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        }
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Exclude uMISC==1/2, alt_ad, and illegal-delay-slot candidates from step1 for simplicity */
    if (uop_enqueues_pipe(uop) ||
        ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U)) {
        step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* Private 16-byte-aligned scratch/shadow frame above CALL return address */
    jit_sub_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);

    FtFixList bails = { {0}, 0U, false };

    /* 1. Evaluate neutralization from asq->ssr & JIT_SSR_B */
    bool always_active = (uop->kind == (uint8_t)FT_UOP_SHORT &&
                          (uop->psu_op == 0x0BU || uop->psu_op == 0x0FU));
    bool is_revneut    = (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U);
    bool is_ctrl       = (uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U;

    uint32_t j_neut = 0U;
    bool     has_neut_path = false;
    if (!always_active) {
        jit_test_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
        j_neut = jit_jcc_rel32_ph(b, is_revneut ? JCC_E : JCC_NE);
        has_neut_path = true;
    } else if (is_ctrl) {
        /* Illegal control transfer in delay slot -> bail if b_bit==1 */
        jit_test_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    }

    /* Pre-check stack overflow/underflow for PSU ops BEFORE running body */
    if (uop->kind == (uint8_t)FT_UOP_LONG_BSR ||
        (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x07U)) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
        jit_cmp_ri32(b, JREG_RAX, 28);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
               uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
               (uop->kind == (uint8_t)FT_UOP_SHORT &&
                (((uop->bank0 >> 29) & 7U) == 1U ||
                 uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
                 uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
                 uop->psu_op == 0x0EU))) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
        jit_cmp_ri32(b, JREG_RAX, 31);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        if ((op3 == 0U || op3 == 4U) && ext2 == 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 28);
            ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
        } else if ((op3 == 2U || op3 == 5U) && ext2 == 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 31);
            ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
        }
    }

    /* Active instruction body (IPU + Bank1 + ld_rip) */
    bool may_exit_fast = false;
    emit_insn_body(b, jit, uop, pc, true, 0U, &bails, &may_exit_fast);
    (void)may_exit_fast;

    /* Default next_exec = asq->next_ca; new_fetch = (next_ca & 0x80000000) | ((next_ca+1)&0x7FFF); b_next = 0 */
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca)); /* fetch_addr */
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_and_ri32(b, JREG_R9, (int32_t)UINT32_C(0x80000000));
    jit_lea_disp32(b, JREG_R10, JREG_R8, 1);
    jit_and_ri32(b, JREG_R10, 0x7FFF);
    jit_or_rr32(b, JREG_R9, JREG_R10);                                         /* new_fetch */
    jit_mov_ri32(b, JREG_R11, 0U);                                             /* b_next = 0 */

    /* Execute PSU for 1 cycle (updates r9d = new_fetch, r11d = b_next) */
    FtFixList dummy = { {0}, 0U, false };
    switch ((FtMicroOpKind)uop->kind) {
    case FT_UOP_LONG_BSR: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x0FFFFFFF), 28U);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_rr32(b, JREG_RAX, JREG_R8);
        emit_stack_push(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_LONG_SOB: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
        jit_sub_ri32(b, JREG_RAX, 1);
        jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_z = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        uint32_t j_e = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_z, b->pos);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
        emit_stack_pop(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
        jit_patch_rel32(b, j_e, b->pos);
        break;
    }
    case FT_UOP_LONG_BR: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_LONG_BRP: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
        emit_stack_pop(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_INTRA:
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
        emit_intra_psu(b, uop, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
        jit_mov_ri32(b, JREG_R11, 0U);
        break;
    case FT_UOP_SHORT: {
        uint32_t hi2 = (uop->bank0 >> 30) & 3U;
        uint32_t hi3 = (uop->bank0 >> 29) & 7U;
        uint32_t hi8 = uop->psu_op;
        if (hi2 == 1U) {
            uint32_t c_bit = (uop->bank0 >> 29) & 1U;
            uint32_t imm5  = (uop->bank0 >> 24) & 31U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_nt = jit_jcc_rel32_ph(b, JCC_NE);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)((pc + imm5) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
            jit_patch_rel32(b, j_nt, b->pos);
        } else if (hi3 == 1U) {
            int32_t disp = (int32_t)((uop->bank0 >> 24) & 31U) - 32;
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_sub_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            uint32_t j_z = jit_jcc_rel32_ph(b, JCC_E);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
            uint32_t j_e = jit_jmp_rel32_ph(b);
            jit_patch_rel32(b, j_z, b->pos);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_patch_rel32(b, j_e, b->pos);
        } else if (hi3 == 4U) {
            int32_t disp = ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x07U) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            jit_mov_rr32(b, JREG_RAX, JREG_R8);
            emit_stack_push(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_mov_ri32(b, JREG_R11, 0U);
        } else if (hi8 == 0x08U || hi8 == 0x0CU) {
            uint32_t c_bit = (hi8 == 0x0CU) ? 1U : 0U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_exit = jit_jcc_rel32_ph(b, JCC_E);
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_mov_ri32(b, JREG_R11, 1U);
            uint32_t j_e = jit_jmp_rel32_ph(b);
            jit_patch_rel32(b, j_exit, b->pos);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_patch_rel32(b, j_e, b->pos);
        } else if (hi8 == 0x0AU) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_R8);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0DU) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rr32(b, JREG_R9, JREG_RAX);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0EU) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
            jit_add_ri32(b, JREG_RAX, (int32_t)pc);
            jit_and_ri32(b, JREG_RAX, 0x7FFF);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_rr32(b, JREG_R9, JREG_RAX);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0FU) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_add_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
        }
        break;
    }
    default:
        break;
    }

    /* Update ssr.B from r11d */
    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), ~JIT_SSR_B);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_b0 = jit_jcc_rel32_ph(b, JCC_E);
    jb_or_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
    jit_patch_rel32(b, j_b0, b->pos);

    /* Commit pipeline registers: ca = r8&0x7FFF, intr_level = r8>>31, next_ca = r9, neut/delay = r11 */
    uint32_t off_commit = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_and_ri32(b, JREG_RAX, 0x7FFF);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ca), JREG_RAX);
    jit_shr_ri32(b, JREG_R8, 31U);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), JREG_R8);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca), JREG_R9);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, neut_next), JREG_R11);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, delay_slot), JREG_R11);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, p3_stalled), 0U);
    jit_mov_ri32(b, JREG_RAX, 1U);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
    jit_ret(b);

    /* Neutralized cycle path */
    if (has_neut_path) {
        jit_patch_rel32(b, j_neut, b->pos);
        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), ~JIT_SSR_B);
        jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca));
        jit_mov_rr32(b, JREG_R9, JREG_R8);
        jit_and_ri32(b, JREG_R9, (int32_t)UINT32_C(0x80000000));
        jit_lea_disp32(b, JREG_R10, JREG_R8, 1);
        jit_and_ri32(b, JREG_R10, 0x7FFF);
        jit_or_rr32(b, JREG_R9, JREG_R10);
        jit_mov_ri32(b, JREG_R11, 0U);
        uint32_t j_c = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_c, off_commit);
    }

    /* Bailout path (zero state mutated) */
    ft_fl_patch_all(b, &bails, b->pos);
    jit_mov_ri32(b, JREG_RAX, 0U);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
    jit_ret(b);

    if (b->oom) {
        step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }
    uint32_t off = ft_asq_jit_publish_code(jit, jit->scratch, b->pos);
    if (off == 0U) {
        return FT_ASQ_ENTRY_BAIL;
    }
    step1_tbl[pc] = off;
    jit->step1_compiled++;
    return off;
}

/* ========================================================================== *
 * 7. Runtime Drivers: Single-Board Superblock & 4-Board P3 Lockstep          *
 * ========================================================================== */

static inline uint32_t ft_asq_jit_compute_safe_cycles(const PhotonAsq *asq, uint32_t limit) {
    uint32_t safe = limit;
    uint32_t cd   = asq->sync_countdown;
    if (cd != UINT32_C(0x80000000)) {
        if (cd <= 1U) {
            return 0U;
        }
        if (cd - 1U < safe) {
            safe = cd - 1U;
        }
    }
    uint32_t ssr = asq->ssr;
    bool tim_armed = (ssr & (JIT_SSR_MEN | JIT_SSR_TIMEN)) == (JIT_SSR_MEN | JIT_SSR_TIMEN);
    if (tim_armed) {
        if ((ssr & JIT_SSR_TIMFLG) != 0U ||
            (asq->tim & UINT32_C(0x80000000)) != 0U ||
            asq->tim == 0U) {
            return 0U;
        }
        if (asq->tim < safe) {
            safe = asq->tim;
        }
    } else if ((ssr & JIT_SSR_TIMFLG) == 0U) {
        if ((asq->tim & UINT32_C(0x80000000)) != 0U || asq->tim == 0U) {
            return 0U;
        }
        if (asq->tim < safe) {
            safe = asq->tim;
        }
    }
    return safe;
}

static inline bool ft_asq_jit_board_eligible(const FrameThrowerCard *card,
                                             const PhotonBoard *pb) {
    const PhotonAsq *asq = &pb->asq;
    if (card->jit_disabled || card->asq_jit == NULL || !card->asq_jit->wx_ok ||
        card->cfg.strict_hazards || pb->debug_trace_enabled || pb->uop_cache == NULL) {
        return false;
    }
    if (!ft_board_asq_is_running(pb) || asq->idle_parked || asq->p3_stalled ||
        asq->abort_wait_cycles != 0U ||
        (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U) {
        return false;
    }
    uint32_t ssr = asq->ssr;
    if ((ssr & (JIT_SSR_B | JIT_SSR_BRKENC)) != 0U) {
        return false;
    }
    if ((ssr & JIT_SSR_MEN) != 0U &&
        (asq->ext_pending != 0U ||
         (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                 JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U)) {
        return false;
    }
    if (asq->ext_pending != 0U || asq->read_pipe_count != 0U ||
        asq->ad_pipe[0].valid || asq->ad_pipe[1].valid ||
        (asq->mul_state | asq->div_state) != 0U ||
        asq->rfi0_guard != 0U || asq->no_preempt_run != 0U) {
        return false;
    }
    /* Canonical sequential state required: next_ca == (intr_level<<31) | ((ca+1)&0x7FFF) */
    uint32_t expected_next = ((asq->intr_level & 1U) << 31) | ((asq->ca + 1U) & 0x7FFFU);
    return asq->next_ca == expected_next;
}

uint32_t ft_asq_jit_run_board(FrameThrowerCard *card, PhotonBoard *pb,
                              uint32_t max_steps, bool p3_break) {
    if (card == NULL || pb == NULL || max_steps == 0U || !ft_asq_jit_board_eligible(card, pb)) {
        return 0U;
    }

    FtAsqJit  *jit      = card->asq_jit;
    PhotonAsq *asq      = &pb->asq;
    uint32_t   group_id = jit->board_group[pb->slot & 3U];
    uint32_t  *entry_tbl = jit->groups[group_id].entry_off;
    if (entry_tbl == NULL) {
        return 0U;
    }

    uint32_t total_spent = 0U;
    asq->in_abort = false;

    while (total_spent < max_steps) {
        uint32_t rem  = max_steps - total_spent;
        uint32_t safe = ft_asq_jit_compute_safe_cycles(asq, rem);
        if (safe == 0U) {
            break;
        }

        uint32_t pc  = asq->ca & 0x7FFFU;
        uint32_t off = entry_tbl[pc];
        if (off == FT_ASQ_ENTRY_UNCOMPILED) {
            off = ft_asq_jit_compile_block(jit, pb, group_id, pc);
        }
        if (off <= FT_ASQ_ENTRY_BAIL) {
            break;
        }

        FtAsqJitCtx ctx;
        ctx.card        = card;
        ctx.pb          = pb;
        ctx.entry_tbl   = entry_tbl;
        ctx.arena_base  = jit->arena_base;
        ctx.base_cycle  = asq->cycle_count;
        ctx.safe_cycles = safe;
        ctx.spent       = 0U;
        ctx.exit_pc     = pc;
        ctx.exit_reason = FT_JIT_EXIT_BUDGET;
        ctx.intr_lvl    = asq->intr_level & 1U;
        ctx.p3_break    = p3_break ? 1U : 0U;

        uint32_t ran = jit->enter_fn(&ctx, (const void *)(jit->arena_base + off));
        if (ran > 0U) {
            asq->cycle_count       = ctx.base_cycle + (uint64_t)ran;
            card->total_asq_cycles += (uint64_t)ran;
            jit->jit_cycles        += (uint64_t)ran;
            asq->tim               -= ran;
            if (asq->sync_countdown != UINT32_C(0x80000000)) {
                asq->sync_countdown -= ran;
                asq->sync_counter   += ran * 2U;
            }
            asq->ca         = ctx.exit_pc & 0x7FFFU;
            asq->intr_level = ctx.intr_lvl & 1U;
            asq->next_ca    = ((asq->intr_level & 1U) << 31) | ((asq->ca + 1U) & 0x7FFFU);
            asq->neut_next  = false;
            asq->delay_slot = false;
            if (!asq->idle_parked && !asq->p3_stalled) {
                asq->run_state = ft_board_asq_is_running(pb) ? FT_RUN_RUNNING : FT_RUN_HALTED;
            }
            total_spent += ran;
        }

        if (ctx.exit_reason == FT_JIT_EXIT_COMPILE_MISS) {
            /* Demand-compile missed target PC and immediately re-enter JIT! */
            uint32_t miss_pc = ctx.exit_pc & 0x7FFFU;
            if (entry_tbl[miss_pc] == FT_ASQ_ENTRY_UNCOMPILED) {
                uint32_t noff = ft_asq_jit_compile_block(jit, pb, group_id, miss_pc);
                if (noff <= FT_ASQ_ENTRY_BAIL) {
                    break;
                }
            }
            if (!ft_asq_jit_board_eligible(card, pb)) {
                break;
            }
            continue;
        }

        /* BUDGET, BAIL, or BREAK: return to scheduler / C interpreter cleanly */
        break;
    }

    return total_spent;
}

uint32_t ft_asq_jit_run_p3_lockstep(FrameThrowerCard *card, uint32_t max_cycles) {
    if (card == NULL || max_cycles == 0U || card->num_photons != 4U ||
        card->jit_disabled || card->asq_jit == NULL || !card->asq_jit->wx_ok ||
        card->cfg.strict_hazards) {
        return 0U;
    }

    FtAsqJit *jit = card->asq_jit;
    uint32_t  safe = max_cycles;

    for (uint32_t b = 0U; b < 4U; b++) {
        PhotonBoard *pb  = &card->boards[b];
        PhotonAsq   *asq = &pb->asq;
        uint32_t     ssr = asq->ssr;
        if (!ft_board_asq_is_running(pb) || pb->debug_trace_enabled ||
            pb->uop_cache == NULL || asq->abort_wait_cycles != 0U ||
            (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U ||
            (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U) ||
            (ssr & JIT_SSR_BRKENC) != 0U ||
            ((ssr & JIT_SSR_MEN) != 0U &&
             (asq->ext_pending != 0U ||
              (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                      JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U)) ||
            asq->ext_pending != 0U || asq->rfi0_guard != 0U ||
            asq->no_preempt_run != 0U || (asq->mul_state | asq->div_state) != 0U ||
            asq->read_pipe_count != 0U || asq->ad_pipe[0].valid || asq->ad_pipe[1].valid) {
            return 0U;
        }
        uint32_t bs = ft_asq_jit_compute_safe_cycles(asq, safe);
        if (bs < safe) {
            safe = bs;
        }
        if (safe == 0U) {
            return 0U;
        }
    }

    uint32_t done = 0U;
    while (done < safe) {
        /* Exit P3 lockstep back to 4B superblock lockstep as soon as P3 goes quiet */
        if (card->p3.active_traffic == 0U && card->p3.rx_nonempty_mask == 0U) {
            bool any_stalled = false;
            for (uint32_t b = 0U; b < 4U; b++) {
                if (card->boards[b].asq.p3_stalled) {
                    any_stalled = true;
                    break;
                }
            }
            if (!any_stalled) {
                break;
            }
        }

        /* Pre-verify all 4 active boards have compiled step1 code & clean pipes before advancing cycle */
        const void *fns[4] = { NULL, NULL, NULL, NULL };
        bool        can_step = true;
        for (uint32_t b = 0U; b < 4U; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            if (asq->idle_parked) {
                continue;
            }
            uint32_t ssr = asq->ssr;
            if (!ft_board_asq_is_running(pb) ||
                (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U ||
                asq->read_pipe_count != 0U || asq->ad_pipe[0].valid || asq->ad_pipe[1].valid ||
                asq->ext_pending != 0U || (ssr & JIT_SSR_BRKENC) != 0U ||
                ((ssr & JIT_SSR_MEN) != 0U &&
                 (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                         JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U) ||
                (asq->mul_state | asq->div_state) != 0U ||
                asq->p3_stalled) {
                can_step = false;
                break;
            }
            uint32_t  g   = jit->board_group[b];
            uint32_t *tbl = jit->groups[g].step1_off;
            uint32_t  pc  = asq->ca & 0x7FFFU;
            uint32_t  off = tbl[pc];
            if (off == FT_ASQ_ENTRY_UNCOMPILED) {
                off = ft_asq_jit_compile_step1(jit, pb, g, pc);
            }
            if (off <= FT_ASQ_ENTRY_BAIL) {
                can_step = false;
                break;
            }
            fns[b] = (const void *)(jit->arena_base + off);
        }
        if (!can_step) {
            break;
        }

        /* Execute 1 synchronized cycle across all 4 boards in ONE C->JIT transition! */
        uint32_t ran_boards = jit->step1_batch4_fn(card, fns);
        if (ran_boards == 0U) {
            break;
        }
        for (uint32_t b = 0U; b < ran_boards; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            asq->cycle_count++;
            card->total_asq_cycles++;
            asq->tim--;
            if (asq->sync_countdown != UINT32_C(0x80000000)) {
                asq->sync_countdown--;
                asq->sync_counter += 2U;
            }
            if (fns[b] != NULL) {
                jit->jit_cycles++;
            }
        }
        for (uint32_t b = ran_boards; b < 4U; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            if (fns[b] == NULL) {
                asq->cycle_count++;
                card->total_asq_cycles++;
                asq->tim--;
                if (asq->sync_countdown != UINT32_C(0x80000000)) {
                    asq->sync_countdown--;
                    asq->sync_counter += 2U;
                }
            } else {
                (void)ft_asq_jit_step_one_c(card, pb);
            }
        }

        if (card->p3.active_traffic > 0U) {
            card->p3.active_traffic--;
        }
        done++;
    }

    return done;
}

#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

FtAsqJit *ft_asq_jit_create(void) {
    return NULL;
}

void ft_asq_jit_destroy(FtAsqJit *jit) {
    (void)jit;
}

void ft_asq_jit_invalidate_all(FrameThrowerCard *card) {
    (void)card;
}

bool ft_asq_jit_sync_ucode(FrameThrowerCard *card) {
    if (card == NULL) {
        return false;
    }
    return card->all_ucode_identical;
}

uint32_t ft_asq_jit_run_board(FrameThrowerCard *card, PhotonBoard *pb,
                              uint32_t max_steps, bool p3_break) {
    (void)card;
    (void)pb;
    (void)max_steps;
    (void)p3_break;
    return 0U;
}

uint32_t ft_asq_jit_run_p3_lockstep(FrameThrowerCard *card, uint32_t max_cycles) {
    (void)card;
    (void)max_cycles;
    return 0U;
}

void ft_asq_jit_get_stats(const FrameThrowerCard *card,
                          uint64_t *out_jit_cycles,
                          uint32_t *out_blocks_compiled) {
    (void)card;
    if (out_jit_cycles != NULL) {
        *out_jit_cycles = 0U;
    }
    if (out_blocks_compiled != NULL) {
        *out_blocks_compiled = 0U;
    }
}

void ft_asq_jit_set_avx512_mode(FrameThrowerCard *card, bool enable_avx512) {
    (void)card;
    (void)enable_avx512;
}

void ft_asq_jit_get_caps(const FrameThrowerCard *card,
                         bool *out_avx512vl, bool *out_avx512vbmi2) {
    (void)card;
    if (out_avx512vl != NULL) {
        *out_avx512vl = false;
    }
    if (out_avx512vbmi2 != NULL) {
        *out_avx512vbmi2 = false;
    }
}

#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
