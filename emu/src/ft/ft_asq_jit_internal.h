/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_jit_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_FT_ASQ_JIT_INTERNAL_H
#define IVORY_FT_ASQ_JIT_INTERNAL_H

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



typedef struct FtFixList {
    uint32_t offs[64];
    uint32_t count;
    bool     overflow;
} FtFixList;

/* Cross-TU internal helpers */
void emit_insn_body(IvoryJitBuf *b, const FtAsqJit *jit, const FtMicroOp *uop, uint32_t exec_idx, bool is_step1, uint32_t k_in_blk, FtFixList *pre_bails, bool *out_may_exit_fast);
void emit_intra_psu(IvoryJitBuf *b, const FtMicroOp *uop, FtFixList *pre_bails);
void emit_stack_pop(IvoryJitBuf *b, JitReg dst_reg, FtFixList *bails);
void emit_stack_push(IvoryJitBuf *b, JitReg val_reg, FtFixList *bails);
uint32_t ft_asq_jit_publish_code(FtAsqJit *jit, const uint8_t *code, uint32_t code_len);
void ft_fl_add(FtFixList *fl, uint32_t ph);
void ft_fl_patch_all(IvoryJitBuf *b, const FtFixList *fl, uint32_t target);
bool ipu_op_supported(uint32_t op24);
bool uop_enqueues_pipe(const FtMicroOp *uop);
bool uop_is_compilable(const FtMicroOp *uop);
bool uop_is_p3_op(const FtMicroOp *uop);
bool uop_writes_activity(const FtMicroOp *uop);

#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */

#endif /* IVORY_FT_ASQ_JIT_INTERNAL_H */
