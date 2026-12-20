/*
 * SPDX-License-Identifier: MIT
 *
 * ft_fpu_34082.c — Texas Instruments TMS34082 Graphics Floating-Point Processor
 *                  (Host-Independent Mode) for Symbolics FrameThrower / Photon
 *
 * Pure ISO C11 implementation for libivory_core:
 *   - ZERO writable .data/.bss globals (all state inside struct PhotonFpu)
 *   - ZERO OS/POSIX/Win32/SDL includes
 *   - All Scratchpad writes mark COW bulk_dirty pages bit-exactly
 *   - Pre-decoded 4096-entry FpuMicroOp cache validated by raw word equality
 *   - Split flat 32-bit upper/lower register & constant file (zero 64-bit RMW)
 *   - Single-check normal/zero IEEE-754 fast paths with exact slow fallback
 *   - Register-resident norm_mask, lazy STATUS, and specialized flowthrough loop
 *
 * Derived from:
 *   - Texas Instruments TMS34082 Designer's Handbook (2564007-9721 Rev A, May 1991)
 *   - Symbolics Photon hardware documentation (fpu, local §6.8/§6.17, asq_proc)
 *   - Empirical verification against Genera 8.3 CHECK-FOR-FPU and all 20
 *     PHOTON-FPU:* records [76..95] in microload-74.ibin.
 */

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
#  include "emu_os.h"
#  include "ivory_jit_x64.h"
#  define FPU_JIT_X64_ENABLED   1
#  define FPU_ASM_ARM64_ENABLED 0
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
#  define FPU_JIT_X64_ENABLED   0
#  define FPU_ASM_ARM64_ENABLED 1
#else
#  define FPU_JIT_X64_ENABLED   0
#  define FPU_ASM_ARM64_ENABLED 0
#endif

#include "ft_internal.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define FPU_NOINLINE __attribute__((noinline))
#else
#define FPU_NOINLINE
#endif

/* ========================================================================== *
 * 1. Architectural Constants (TMS34082 Designer's Handbook Ch. 4, 6, 8)      *
 * ========================================================================== */

#define FPU_CONFIG_RESET     UINT32_C(0xFFE00020) /* PIPES2=1, PIPES1=0, exc masks=1 */

/* CONFIG register bits (Table 4-4) */
#define FPU_CFG_RND_MASK     UINT32_C(0x00000003) /* <1:0> 0=RN, 1=RZ, 2=+Inf, 3=-Inf */
#define FPU_CFG_LOAD         (UINT32_C(1) << 2)   /* 0=MSH first, 1=LSH first */
#define FPU_CFG_FAST         (UINT32_C(1) << 3)   /* 1=flush denormals to zero */
#define FPU_CFG_PIPES1       (UINT32_C(1) << 4)   /* 1=internal pipe transparent */
#define FPU_CFG_PIPES2       (UINT32_C(1) << 5)   /* 1=output pipe transparent */
#define FPU_CFG_ONEFILE      (UINT32_C(1) << 6)   /* 1=RA write mirrors to RB */
#define FPU_CFG_MEMCFG       (UINT32_C(1) << 8)
#define FPU_CFG_LADCFG       (UINT32_C(1) << 9)

/* STATUS register bits (Table 4-9) */
#define FPU_ST_N             (UINT32_C(1) << 31)
#define FPU_ST_GT            (UINT32_C(1) << 30)
#define FPU_ST_Z             (UINT32_C(1) << 29)
#define FPU_ST_V             (UINT32_C(1) << 28)
#define FPU_ST_I             (UINT32_C(1) << 27)
#define FPU_ST_U             (UINT32_C(1) << 26)
#define FPU_ST_X             (UINT32_C(1) << 25)
#define FPU_ST_DIV0          (UINT32_C(1) << 24)
#define FPU_ST_RND           (UINT32_C(1) << 23)
#define FPU_ST_DENIN         (UINT32_C(1) << 22)
#define FPU_ST_DENORM        (UINT32_C(1) << 21)
#define FPU_ST_STX1          (UINT32_C(1) << 20)
#define FPU_ST_STX0          (UINT32_C(1) << 19)
#define FPU_ST_ED            (UINT32_C(1) << 18)
#define FPU_ST_UNORD         (UINT32_C(1) << 17)
#define FPU_ST_INTFLG        (UINT32_C(1) << 16)
#define FPU_ST_INTENHW       (UINT32_C(1) << 15)
#define FPU_ST_NXOROV        (UINT32_C(1) << 14)
#define FPU_ST_VANDZB        (UINT32_C(1) << 13)
#define FPU_ST_INTENED       (UINT32_C(1) << 12)
#define FPU_ST_INTENSW       (UINT32_C(1) << 11)
#define FPU_ST_HINT          (UINT32_C(1) << 4)
#define FPU_ST_ARITH_MASK    (UINT32_C(0xFFFE0000) | FPU_ST_NXOROV | FPU_ST_VANDZB)

/* Canonical TMS34082 signaling NaN encodings (p. 4-21: all 1s exp+frac) */
#define FPU_SNAN_F32         UINT32_C(0x7FFFFFFF)
#define FPU_SNAN_F64         UINT64_C(0x7FFFFFFFFFFFFFFF)

/* Pipeline sentinel for instructions that write STATUS only (cmp) */
#define FPU_RD_NONE          UINT8_C(0xFF)

/* TLV serialization header & exact fixed payload size */
#define FPU_TLV_MAGIC        UINT32_C(0x32383433) /* "3482" LE */
#define FPU_TLV_VERSION      UINT32_C(1)
#define FPU_TLV_BYTES        284U

/* Unified flat 32-bit upper/lower register & constant file indices:
 *   0..9   = RA0..RA9 (64-bit: reg_hi + reg_lo)
 *   10     = C        (64-bit)
 *   11     = CT       (64-bit)
 *   12     = STATUS   (32-bit in reg_hi, reg_lo permanently 0)
 *   13     = CONFIG   (32-bit in reg_hi, reg_lo permanently 0)
 *   14     = COUNTX   (32-bit in reg_hi, reg_lo permanently 0)
 *   15     = COUNTY   (32-bit in reg_hi, reg_lo permanently 0)
 *   16..25 = RB0..RB9 (64-bit: reg_hi + reg_lo)
 *   26     = VECTOR   (32-bit in reg_hi, masked 0x0FFFF)
 *   27     = MCADDR   (32-bit in reg_hi, masked 0x1FFFF)
 *   28     = SUBADD0  (32-bit in reg_hi)
 *   29     = SUBADD1  (32-bit in reg_hi)
 *   30     = IRAREG   (32-bit in reg_hi, masked 0x1FFFF)
 *   31     = LOOPCT   (32-bit in reg_hi)
 *   32     = alu_fb   (64-bit)
 *   33     = mul_fb   (64-bit)
 *   34     = 0        (LAD bus unconnected)
 *   35     = 1.0f     (hi=0x3F800000, lo=0)
 *   36     = 1.0      (hi=0x3FF00000, lo=0)
 *   37     = int 1    (hi=1, lo=0)
 */
#define FPU_REG_C            10U
#define FPU_REG_CT           11U
#define FPU_REG_STATUS       12U
#define FPU_REG_CONFIG       13U
#define FPU_REG_COUNTX       14U
#define FPU_REG_COUNTY       15U
#define FPU_REG_RB_BASE      16U
#define FPU_REG_VECTOR       26U
#define FPU_REG_MCADDR       27U
#define FPU_REG_SUBADD0      28U
#define FPU_REG_SUBADD1      29U
#define FPU_REG_IRAREG       30U
#define FPU_REG_LOOPCT       31U
#define FPU_REG_ALU_FB       32U
#define FPU_REG_MUL_FB       33U
#define FPU_REG_ZERO         34U
#define FPU_REG_ONE_F        35U
#define FPU_REG_ONE_D        36U
#define FPU_REG_ONE_I        37U
#define FPU_REG_COUNT        38U

/* Bitmask of the 22 64-bit data registers: bits 0..11 (RA0..9, C, CT) and 16..25 (RB0..9) */
#define FPU_DATA_REG_MASK    UINT32_C(0x03FF0FFF)

/* Immutable constant slots known normal-or-zero as f32 (0.0f, 1.0f, 1.0 hi) */
#define FPU_NORM_CONST_MASK  ((UINT64_C(1) << FPU_REG_ZERO)  | \
                              (UINT64_C(1) << FPU_REG_ONE_F) | \
                              (UINT64_C(1) << FPU_REG_ONE_D))

/* Direct-mapped pre-decoded micro-op cache (4096 entries = 64 KiB) */
#define FPU_UOP_CACHE_SIZE   4096U
#define FPU_UOP_CACHE_MASK   (FPU_UOP_CACHE_SIZE - 1U)

/* Read-only write-mask table for all 32 architectural registers (.rodata) */
static const uint32_t k_reg_wr_mask[32] = {
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0xFFFFFFF0), /* 12: STATUS */
    UINT32_C(0xFFFFFFFF), /* 13: CONFIG */
    UINT32_C(0xFFFFFFFF), /* 14: COUNTX */
    UINT32_C(0xFFFFFFFF), /* 15: COUNTY */
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0xFFFFFFFF), UINT32_C(0xFFFFFFFF),
    UINT32_C(0x0000FFFF), /* 26: VECTOR (bit 16 always 0) */
    UINT32_C(0x0001FFFF), /* 27: MCADDR */
    UINT32_C(0xFFFFFFFF), /* 28: SUBADD0 */
    UINT32_C(0xFFFFFFFF), /* 29: SUBADD1 */
    UINT32_C(0x0001FFFF), /* 30: IRAREG */
    UINT32_C(0xFFFFFFFF)  /* 31: LOOPCT */
};

/* ========================================================================== *
 * 2. Pre-Decoded FpuMicroOp & Opaque PhotonFpu State Structure               *
 * ========================================================================== */

typedef enum FpuUopKind {
    /* 0 MUST be NOP so calloc-zeroed cache entries (raw=0, kind=0) are valid */
    FPU_UOP_NOP = 0,

    /* Hot FP32 2-op ALU & MUL without abs/neg modifiers (flags == 0) */
    FPU_UOP_F32_ADD,         /* op2=0: fa + fb */
    FPU_UOP_F32_SUB,         /* op2=1: fa - fb */
    FPU_UOP_F32_SUBR,        /* op2=3: fb - fa */
    FPU_UOP_F32_CMP,         /* op2=2: cmp fa, fb */
    FPU_UOP_F32_MUL,         /* grp=2: fa * fb */

    /* FP32 2-op ALU & MUL with va/vb/vy/ny modifiers (flags != 0) */
    FPU_UOP_F32_ALU2_MOD,
    FPU_UOP_F32_MUL_MOD,

    /* Hot FP32 Chained MUL+ALU (chain=1, type3=0) */
    FPU_UOP_F32_CHAIN,

    /* Hot FP32 1-op ALU (grp=1, type3=0) */
    FPU_UOP_F32_MOVA,        /* sub4=4: raw copy, no status write */
    FPU_UOP_F32_PASS_NEG,    /* sub4=0/1/5: pass/neg */

    /* FP64 & mixed-precision DP (type3=1..3) */
    FPU_UOP_F64_ALU2,        /* grp=0: add/sub/subr/cmp */
    FPU_UOP_F64_MUL,         /* grp=2: mul */
    FPU_UOP_F64_CHAIN,       /* chain=1: parallel mul + alu */

    /* 32-bit integer ops (type3 >= 4) */
    FPU_UOP_INT_ALU2,        /* grp=0: add/sub/subr/cmp/logic */
    FPU_UOP_INT_ALU1,        /* grp=1: pass/neg/compl/shifts */
    FPU_UOP_INT_MUL,         /* grp=2: mul */
    FPU_UOP_INT_CHAIN,       /* chain=1: parallel int mul + alu */

    /* Conversions, wrap, div/sqrt, rare DP 1-op (cold helper) */
    FPU_UOP_FPU_SLOW,

    /* Scratchpad memory transfers */
    FPU_UOP_LD_DIR_SP1,      /* hi4=6, !is_dp, cnt==1, pure data reg */
    FPU_UOP_LD_DIR_SPN,      /* hi4=6, !is_dp, cnt>1, contiguous RA/RB */
    FPU_UOP_LD_IND_SP1,      /* hi4=4, !is_dp, cnt==1, pure data reg */
    FPU_UOP_LD_IND_SPN,      /* hi4=4, !is_dp, cnt>1, contiguous RA/RB */
    FPU_UOP_LD_SP_GEN,       /* hi4=4/6, !is_dp, ctrl/wrapping */
    FPU_UOP_ST_DIR_SP1,      /* hi4=7, !is_dp, cnt==1, reg!=STATUS */
    FPU_UOP_ST_DIR_SPN,      /* hi4=7, !is_dp, cnt>1, contiguous RA/RB */
    FPU_UOP_ST_IND_SP1,      /* hi4=5, !is_dp, cnt==1, reg!=STATUS */
    FPU_UOP_ST_IND_SPN,      /* hi4=5, !is_dp, cnt>1, contiguous RA/RB */
    FPU_UOP_ST_SP_GEN,       /* hi4=5/7, !is_dp, STATUS/wrapping */
    FPU_UOP_LD_DP,           /* hi4=4/6, is_dp */
    FPU_UOP_ST_DP,           /* hi4=5/7, is_dp */

    /* Sequencer control flow */
    FPU_UOP_BR_ALWAYS,       /* hi4=8, a_bit=1, !m_bit */
    FPU_UOP_BR_LOOP,         /* hi4=8, !a_bit, !c_bit, d_bit=1, !m_bit */
    FPU_UOP_BR_COND,         /* hi4=8/9: general CJMP / CJSR */

    FPU_UOP_RTS,             /* 0x38000000 */
    FPU_UOP_RTI,             /* 0x3C000000 */
    FPU_UOP_MASK,            /* hi4=3, other */

    FPU_UOP_LDLCT,           /* hi4=10, bit25=0 */
    FPU_UOP_LDMCADDR,        /* hi4=10, bit25=1 */
    FPU_UOP_MOVRR,           /* hi4=11 */
    FPU_UOP_NOOP_PIPE        /* hi4=12..15 or unused grp=1 sub4 */
} FpuUopKind;

typedef struct FpuMicroOp {
    uint32_t raw;      /* Raw 32-bit instruction word (validates cache hit) */
    uint8_t  kind;     /* Dense FpuUopKind */
    uint8_t  rd;       /* FPU ops: reg (0..31) | 0x80 if ctrl; LD/ST/MOVRR: 0..31 */
    uint8_t  src_a;    /* Flat reg_hi/lo[] index (0..37) for operand A (or chained mul A) */
    uint8_t  src_b;    /* Flat reg_hi/lo[] index (0..37) for operand B (or chained mul B) */
    uint8_t  src_c;    /* Chained alu A index (0..37) or MOVRR dst reg */
    uint8_t  src_d;    /* Chained alu B index (0..37) */
    uint16_t imm16;    /* Direct addr16 / branch target / LD/ST/MOVRR count */
    uint8_t  flags;    /* Modifier flags (va/vb/vy/ny, p_bit, uns_p, etc.) */
    uint8_t  aux;      /* Subop / chained bits / branch condition bits / LD-ST fast class */
    uint16_t extra;    /* Direct LD/ST addr16 */
} FpuMicroOp;

_Static_assert(sizeof(FpuMicroOp) == 16U, "FpuMicroOp must be 16 bytes");

/* Compile-time verification of ABI offsets & enum values used by ft_fpu_run_arm64 */
_Static_assert(offsetof(FtFpuArm64Ctx, reg_hi)      == FT_FPU_CTX_OFF_REG_HI,      "FT_FPU_CTX_OFF_REG_HI");
_Static_assert(offsetof(FtFpuArm64Ctx, scratchpad)  == FT_FPU_CTX_OFF_SCRATCHPAD,  "FT_FPU_CTX_OFF_SCRATCHPAD");
_Static_assert(offsetof(FtFpuArm64Ctx, bulk_dirty)  == FT_FPU_CTX_OFF_BULK_DIRTY,  "FT_FPU_CTX_OFF_BULK_DIRTY");
_Static_assert(offsetof(FtFpuArm64Ctx, uop_cache)   == FT_FPU_CTX_OFF_UOP_CACHE,   "FT_FPU_CTX_OFF_UOP_CACHE");
_Static_assert(offsetof(FtFpuArm64Ctx, norm_mask)   == FT_FPU_CTX_OFF_NORM_MASK,   "FT_FPU_CTX_OFF_NORM_MASK");
_Static_assert(offsetof(FtFpuArm64Ctx, pc)          == FT_FPU_CTX_OFF_PC,          "FT_FPU_CTX_OFF_PC");
_Static_assert(offsetof(FtFpuArm64Ctx, spent)       == FT_FPU_CTX_OFF_SPENT,       "FT_FPU_CTX_OFF_SPENT");
_Static_assert(offsetof(FtFpuArm64Ctx, cycles)      == FT_FPU_CTX_OFF_CYCLES,      "FT_FPU_CTX_OFF_CYCLES");
_Static_assert(offsetof(FtFpuArm64Ctx, st_arith)    == FT_FPU_CTX_OFF_ST_ARITH,    "FT_FPU_CTX_OFF_ST_ARITH");
_Static_assert(offsetof(FtFpuArm64Ctx, st_lazy_u32) == FT_FPU_CTX_OFF_ST_LAZY_U32, "FT_FPU_CTX_OFF_ST_LAZY_U32");
_Static_assert(offsetof(FtFpuArm64Ctx, st_lazy)     == FT_FPU_CTX_OFF_ST_LAZY,     "FT_FPU_CTX_OFF_ST_LAZY");
_Static_assert(offsetof(FpuMicroOp, raw)   == FT_FPU_UOP_OFF_RAW,   "FT_FPU_UOP_OFF_RAW");
_Static_assert(offsetof(FpuMicroOp, kind)  == FT_FPU_UOP_OFF_KIND,  "FT_FPU_UOP_OFF_KIND");
_Static_assert(offsetof(FpuMicroOp, rd)    == FT_FPU_UOP_OFF_RD,    "FT_FPU_UOP_OFF_RD");
_Static_assert(offsetof(FpuMicroOp, src_a) == FT_FPU_UOP_OFF_SRC_A, "FT_FPU_UOP_OFF_SRC_A");
_Static_assert(offsetof(FpuMicroOp, src_b) == FT_FPU_UOP_OFF_SRC_B, "FT_FPU_UOP_OFF_SRC_B");
_Static_assert(offsetof(FpuMicroOp, src_c) == FT_FPU_UOP_OFF_SRC_C, "FT_FPU_UOP_OFF_SRC_C");
_Static_assert(offsetof(FpuMicroOp, src_d) == FT_FPU_UOP_OFF_SRC_D, "FT_FPU_UOP_OFF_SRC_D");
_Static_assert(offsetof(FpuMicroOp, imm16) == FT_FPU_UOP_OFF_IMM16, "FT_FPU_UOP_OFF_IMM16");
_Static_assert(offsetof(FpuMicroOp, flags) == FT_FPU_UOP_OFF_FLAGS, "FT_FPU_UOP_OFF_FLAGS");
_Static_assert(offsetof(FpuMicroOp, aux)   == FT_FPU_UOP_OFF_AUX,   "FT_FPU_UOP_OFF_AUX");
_Static_assert(offsetof(FpuMicroOp, extra) == FT_FPU_UOP_OFF_EXTRA, "FT_FPU_UOP_OFF_EXTRA");
_Static_assert(FPU_UOP_NOP        == 0,  "FPU_UOP_NOP");
_Static_assert(FPU_UOP_F32_ADD    == 1,  "FPU_UOP_F32_ADD");
_Static_assert(FPU_UOP_F32_SUB    == 2,  "FPU_UOP_F32_SUB");
_Static_assert(FPU_UOP_F32_SUBR   == 3,  "FPU_UOP_F32_SUBR");
_Static_assert(FPU_UOP_F32_CMP    == 4,  "FPU_UOP_F32_CMP");
_Static_assert(FPU_UOP_F32_MUL    == 5,  "FPU_UOP_F32_MUL");
_Static_assert(FPU_UOP_F32_CHAIN  == 8,  "FPU_UOP_F32_CHAIN");
_Static_assert(FPU_UOP_F32_MOVA   == 9,  "FPU_UOP_F32_MOVA");
_Static_assert(FPU_UOP_LD_DIR_SP1 == 19, "FPU_UOP_LD_DIR_SP1");
_Static_assert(FPU_UOP_LD_IND_SP1 == 21, "FPU_UOP_LD_IND_SP1");
_Static_assert(FPU_UOP_ST_DIR_SP1 == 24, "FPU_UOP_ST_DIR_SP1");
_Static_assert(FPU_UOP_ST_IND_SP1 == 26, "FPU_UOP_ST_IND_SP1");
_Static_assert(FPU_UOP_BR_LOOP    == 32, "FPU_UOP_BR_LOOP");
_Static_assert(FPU_UOP_LDLCT      == 37, "FPU_UOP_LDLCT");
_Static_assert(FPU_UOP_LDMCADDR   == 38, "FPU_UOP_LDMCADDR");
_Static_assert(FPU_UOP_NOOP_PIPE  == 40, "FPU_UOP_NOOP_PIPE");

struct PhotonFpu {
    /* Split flat 32-bit upper/lower register & constant file */
    uint32_t reg_hi[FPU_REG_COUNT];
    uint32_t reg_lo[FPU_REG_COUNT];

    /* Sequencer & host-independent pin state */
    uint16_t pc;             /* 16-bit Scratchpad word address (0 on RESET) */
    uint8_t  saved_imask;    /* Saved {INTENHW, INTENED, INTENSW} for MASK D/E */
    bool     reset_asserted; /* true while FPU-CONTROL<20> == 1 */
    bool     coint_low;      /* true when /COINT driven LOW => ASQ FPCN = 1 */
    bool     cordy_low;      /* true when /CORDY driven LOW */

    /* 1-stage internal pipeline register (active when CONFIG.PIPES1 == 0) */
    bool     pipe1_valid;
    bool     pipe1_is_dp;
    bool     pipe1_wr_status;
    uint8_t  pipe1_rd;       /* 0..31 or FPU_RD_NONE (cmp) */
    uint64_t pipe1_val;      /* full 64-bit if DP, or upper 32 bits if SP/int */
    uint32_t pipe1_status;

    /* Telemetry */
    uint64_t cycle_count;

    /* Cached f32 normal-or-zero bitmask across flowthrough step slices */
    uint64_t norm_mask;
    bool     norm_mask_valid;

    /* Pre-decoded 4096-entry micro-op cache (allocated in ft_fpu_create) */
    FpuMicroOp *uop_cache;

#if FPU_JIT_X64_ENABLED
    /* Lazily allocated strict-W^X x86-64 SSE2 JIT state */
    struct FpuJitState *jit;
    bool                jit_init_attempted;
#endif
};

/* ========================================================================== *
 * 3. Bit-Cast, Scratchpad & Register Access Helpers                          *
 * ========================================================================== */

static inline uint32_t fpu_f32_to_u32(float f) {
    uint32_t u = 0U;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static inline float fpu_u32_to_f32(uint32_t u) {
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static inline float fpu_load_f32(const uint32_t *reg_hi, uint8_t idx) {
    float f = 0.0f;
    memcpy(&f, &reg_hi[idx], sizeof(f));
    return f;
}

static inline uint64_t fpu_f64_to_u64(double d) {
    uint64_t u = 0U;
    memcpy(&u, &d, sizeof(u));
    return u;
}

static inline double fpu_u64_to_f64(uint64_t u) {
    double d = 0.0;
    memcpy(&d, &u, sizeof(d));
    return d;
}

static inline bool fpu_u32_is_denorm(uint32_t u) {
    return ((u & UINT32_C(0x7F800000)) == 0U) && ((u & UINT32_C(0x007FFFFF)) != 0U);
}

static inline bool fpu_u32_is_inf(uint32_t u) {
    return (u & UINT32_C(0x7FFFFFFF)) == UINT32_C(0x7F800000);
}

static inline bool fpu_u32_is_nan(uint32_t u) {
    return ((u & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000)) &&
           ((u & UINT32_C(0x007FFFFF)) != 0U);
}

static inline bool fpu_u64_is_denorm(uint64_t u) {
    return ((u & UINT64_C(0x7FF0000000000000)) == 0U) &&
           ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0U);
}

static inline bool fpu_u64_is_inf(uint64_t u) {
    return (u & UINT64_C(0x7FFFFFFFFFFFFFFF)) == UINT64_C(0x7FF0000000000000);
}

static inline bool fpu_u64_is_nan(uint64_t u) {
    return ((u & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000)) &&
           ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0U);
}

static inline bool fpu_u32_mag_is_normal_or_zero(uint32_t mag) {
    return ((mag - UINT32_C(1)) >= UINT32_C(0x007FFFFF)) &
           (mag < UINT32_C(0x7F800000));
}

static inline bool fpu_u32_is_normal_or_zero(uint32_t u) {
    return fpu_u32_mag_is_normal_or_zero(u & UINT32_C(0x7FFFFFFF));
}

static inline bool fpu_u64_mag_is_normal_or_zero(uint64_t mag) {
    return ((mag - UINT64_C(1)) >= UINT64_C(0x000FFFFFFFFFFFFF)) &
           (mag < UINT64_C(0x7FF0000000000000));
}

static inline bool fpu_u64_is_normal_or_zero(uint64_t u) {
    return fpu_u64_mag_is_normal_or_zero(u & UINT64_C(0x7FFFFFFFFFFFFFFF));
}

static inline void fpu_mark_spad_dirty(uint64_t *bulk_dirty, uint32_t w_masked) {
    uint32_t logical_page = FT_PAGE_OFF_SPAD + (w_masked >> 10);
    bulk_dirty[logical_page >> 6] |= (UINT64_C(1) << (logical_page & 63U));
}

static inline void fpu_spad_write(uint32_t *scratchpad, uint64_t *bulk_dirty,
                                  uint32_t word_idx, uint32_t val) {
    uint32_t w = word_idx & (FT_SPAD_WORDS - 1U);
    scratchpad[w] = val;
    if (bulk_dirty != NULL) {
        fpu_mark_spad_dirty(bulk_dirty, w);
    }
}

static inline uint32_t fpu_spad_read(const uint32_t *scratchpad, uint32_t word_idx) {
    return scratchpad[word_idx & (FT_SPAD_WORDS - 1U)];
}

static inline uint8_t fpu_next_move_reg(uint8_t r) {
    r = (uint8_t)((r + 1U) & 31U);
    if (r == 10U) {
        r = 12U; /* Omit C (10) and CT (11) from move ring per Section 4.5 */
    }
    return r;
}

static inline uint32_t fpu_read_reg32(const PhotonFpu *fpu, uint8_t reg) {
    return fpu->reg_hi[reg & 31U];
}

static inline uint64_t fpu_read_reg64(const PhotonFpu *fpu, uint8_t reg) {
    reg &= 31U;
    return ((uint64_t)fpu->reg_hi[reg] << 32) | (uint64_t)fpu->reg_lo[reg];
}

static inline uint64_t fpu_read_slot64(const PhotonFpu *fpu, uint8_t idx) {
    return ((uint64_t)fpu->reg_hi[idx] << 32) | (uint64_t)fpu->reg_lo[idx];
}

static inline void fpu_write_slot64(PhotonFpu *fpu, uint8_t idx, uint64_t val) {
    fpu->reg_hi[idx] = (uint32_t)(val >> 32);
    fpu->reg_lo[idx] = (uint32_t)val;
}

static inline void fpu_write_reg32(PhotonFpu *fpu, uint8_t reg, uint32_t val) {
    reg &= 31U;
    val &= k_reg_wr_mask[reg];
    fpu->reg_hi[reg] = val;
    if (FT_UNLIKELY(((fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_ONEFILE) != 0U) && (reg <= 9U))) {
        fpu->reg_hi[reg + FPU_REG_RB_BASE] = val;
        fpu->reg_lo[reg + FPU_REG_RB_BASE] = fpu->reg_lo[reg];
    }
}

static inline void fpu_write_reg64(PhotonFpu *fpu, uint8_t reg, uint64_t val) {
    reg &= 31U;
    uint32_t hi = (uint32_t)(val >> 32) & k_reg_wr_mask[reg];
    fpu->reg_hi[reg] = hi;
    if (FT_LIKELY(((FPU_DATA_REG_MASK >> reg) & 1U) != 0U)) {
        uint32_t lo = (uint32_t)val;
        fpu->reg_lo[reg] = lo;
        if (FT_UNLIKELY(((fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_ONEFILE) != 0U) && (reg <= 9U))) {
            fpu->reg_hi[reg + FPU_REG_RB_BASE] = hi;
            fpu->reg_lo[reg + FPU_REG_RB_BASE] = lo;
        }
    }
}

static inline void fpu_commit_pipe1_body(PhotonFpu *fpu) {
    uint8_t rd = fpu->pipe1_rd;
    if (FT_LIKELY(rd != FPU_RD_NONE)) {
        if (FT_LIKELY(!fpu->pipe1_is_dp)) {
            fpu_write_reg32(fpu, rd, (uint32_t)(fpu->pipe1_val >> 32));
        } else {
            fpu_write_reg64(fpu, rd, fpu->pipe1_val);
        }
    }
    if (FT_LIKELY(fpu->pipe1_wr_status)) {
        fpu->reg_hi[FPU_REG_STATUS] =
            (fpu->reg_hi[FPU_REG_STATUS] & ~FPU_ST_ARITH_MASK) |
            (fpu->pipe1_status & FPU_ST_ARITH_MASK);
    }
}

static inline void fpu_commit_pipe1(PhotonFpu *fpu) {
    if (fpu->pipe1_valid) {
        fpu_commit_pipe1_body(fpu);
        fpu->pipe1_valid = false;
    }
}

static inline void fpu_retire_result(PhotonFpu *fpu, uint8_t rd, uint64_t val64,
                                     bool is_dp, uint32_t arith_st, bool wr_status) {
    uint32_t pipes1 = fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_PIPES1;
    if (fpu->pipe1_valid) {
        fpu_commit_pipe1_body(fpu);
    }
    if (pipes1 != 0U) {
        fpu->pipe1_valid = false;
        if (rd != FPU_RD_NONE) {
            if (is_dp) {
                fpu_write_reg64(fpu, rd, val64);
            } else {
                fpu_write_reg32(fpu, rd, (uint32_t)(val64 >> 32));
            }
        }
        if (wr_status) {
            fpu->reg_hi[FPU_REG_STATUS] =
                (fpu->reg_hi[FPU_REG_STATUS] & ~FPU_ST_ARITH_MASK) |
                (arith_st & FPU_ST_ARITH_MASK);
        }
    } else {
        fpu->pipe1_valid     = true;
        fpu->pipe1_is_dp     = is_dp;
        fpu->pipe1_wr_status = wr_status;
        fpu->pipe1_rd        = rd;
        fpu->pipe1_val       = val64;
        fpu->pipe1_status    = arith_st;
    }
}

/* ========================================================================== *
 * 4. IEEE-754 Rounding, Status Flags & Arithmetic Helpers                    *
 * ========================================================================== */

static inline uint32_t fpu_finalize_status(const PhotonFpu *fpu, uint32_t st, bool is_mul) {
    st |= (((st >> 17) ^ (st >> 14)) & FPU_ST_NXOROV);
    st |= (((st >> 15) & ~(st >> 16)) & FPU_ST_VANDZB);

    uint32_t cfg = fpu->reg_hi[FPU_REG_CONFIG];
    uint32_t exc_mask;
    if (is_mul) {
        exc_mask = ((st & FPU_ST_I) << 4) |
                   ((st & FPU_ST_V) << 2) |
                   ((st & (FPU_ST_U | FPU_ST_X | FPU_ST_DIV0)) << 3) |
                   ((st & FPU_ST_DENORM) << 5);
    } else {
        exc_mask = ((st & FPU_ST_I) >> 2) |
                   ((st & FPU_ST_V) >> 4) |
                   ((st & (FPU_ST_U | FPU_ST_X)) >> 3) |
                   (st & FPU_ST_DENORM);
    }
    st |= ((uint32_t)((exc_mask & cfg) != 0U)) << 18;
    return st;
}

static double fpu_round_integral(double x, uint32_t rnd_mode) {
    switch (rnd_mode & 3U) {
    case 0U: {
        double fl = floor(x);
        double frac = x - fl;
        if (frac > 0.5) return fl + 1.0;
        if (frac < 0.5) return fl;
        double half = floor(fl * 0.5);
        return ((fl - half * 2.0) != 0.0) ? (fl + 1.0) : fl;
    }
    case 1U: return trunc(x);
    case 2U: return ceil(x);
    case 3U: return floor(x);
    default: return trunc(x);
    }
}

static inline uint32_t fpu_prep_f32_in(uint32_t u, bool fast_mode, uint32_t *st) {
    if (fpu_u32_is_denorm(u)) {
        *st |= FPU_ST_DENIN;
        if (fast_mode) {
            return u & UINT32_C(0x80000000);
        }
    }
    return u;
}

static inline uint32_t fpu_finalize_f32_out(float f, bool fast_mode, bool in_inf, uint32_t *st) {
    uint32_t u = fpu_f32_to_u32(f);
    uint32_t exp = u & UINT32_C(0x7F800000);
    if (exp == 0U) {
        if ((u & UINT32_C(0x007FFFFF)) != 0U) {
            if (fast_mode) {
                u &= UINT32_C(0x80000000);
                *st |= FPU_ST_U | FPU_ST_Z;
                return u;
            }
            *st |= FPU_ST_DENORM | FPU_ST_U | (u & FPU_ST_N);
            return u;
        }
        *st |= FPU_ST_Z;
        return u;
    }
    if (exp == UINT32_C(0x7F800000)) {
        if ((u & UINT32_C(0x007FFFFF)) != 0U) {
            *st |= FPU_ST_I;
            return FPU_SNAN_F32;
        }
        *st |= (u & FPU_ST_N);
        if (!in_inf) {
            *st |= FPU_ST_V;
        }
        return u;
    }
    *st |= (u & FPU_ST_N);
    return u;
}

static inline uint64_t fpu_prep_f64_in(uint64_t u, bool fast_mode, uint32_t *st) {
    if (fpu_u64_is_denorm(u)) {
        *st |= FPU_ST_DENIN;
        if (fast_mode) {
            return u & UINT64_C(0x8000000000000000);
        }
    }
    return u;
}

static inline uint64_t fpu_prep_mixed_f64_in(uint64_t raw, uint8_t fmt,
                                             bool fast_mode, uint32_t *st) {
    if (fmt == 1U) {
        return fpu_prep_f64_in(raw, fast_mode, st);
    }
    uint32_t u32 = fpu_prep_f32_in((uint32_t)(raw >> 32), fast_mode, st);
    if (fpu_u32_is_nan(u32)) {
        return FPU_SNAN_F64;
    }
    return fpu_f64_to_u64((double)fpu_u32_to_f32(u32));
}

static inline uint64_t fpu_finalize_f64_out(double d, bool fast_mode, bool in_inf, uint32_t *st) {
    uint64_t u = fpu_f64_to_u64(d);
    uint64_t exp = u & UINT64_C(0x7FF0000000000000);
    uint32_t sign_bit = (uint32_t)((u >> 32) & FPU_ST_N);
    if (exp == 0U) {
        if ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0U) {
            if (fast_mode) {
                u &= UINT64_C(0x8000000000000000);
                *st |= FPU_ST_U | FPU_ST_Z;
                return u;
            }
            *st |= FPU_ST_DENORM | FPU_ST_U | sign_bit;
            return u;
        }
        *st |= FPU_ST_Z;
        return u;
    }
    if (exp == UINT64_C(0x7FF0000000000000)) {
        if ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0U) {
            *st |= FPU_ST_I;
            return FPU_SNAN_F64;
        }
        *st |= sign_bit;
        if (!in_inf) {
            *st |= FPU_ST_V;
        }
        return u;
    }
    *st |= sign_bit;
    return u;
}

static inline uint8_t fpu_decode_src_a(uint8_t ra4, bool fb_sel,
                                       uint8_t fmt_kind, bool is_mul) {
    if (fb_sel) {
        return is_mul ? (uint8_t)FPU_REG_ALU_FB : (uint8_t)FPU_REG_MUL_FB;
    }
    ra4 &= 15U;
    if (ra4 <= 11U) {
        return ra4; /* 0..9 = RA0..RA9, 10 = C, 11 = CT */
    }
    if (ra4 == 12U) {
        return (uint8_t)FPU_REG_ZERO;
    }
    return (uint8_t)(FPU_REG_ONE_F + fmt_kind);
}

static inline uint8_t fpu_decode_src_b(uint8_t rb4, bool fb_sel,
                                       uint8_t fmt_kind, bool is_mul) {
    if (fb_sel) {
        return is_mul ? (uint8_t)FPU_REG_MUL_FB : (uint8_t)FPU_REG_ALU_FB;
    }
    rb4 &= 15U;
    if (rb4 <= 9U) {
        return (uint8_t)(FPU_REG_RB_BASE + rb4); /* 16..25 = RB0..RB9 */
    }
    if (rb4 <= 11U) {
        return rb4; /* 10 = C, 11 = CT */
    }
    if (rb4 == 12U) {
        return (uint8_t)FPU_REG_ZERO;
    }
    return (uint8_t)(FPU_REG_ONE_F + fmt_kind);
}

static inline uint64_t fpu_read_src_a(const PhotonFpu *fpu, uint8_t ra4,
                                      bool fb_sel, uint8_t fmt_kind, bool is_mul) {
    return fpu_read_slot64(fpu, fpu_decode_src_a(ra4, fb_sel, fmt_kind, is_mul));
}

static inline uint64_t fpu_read_src_b(const PhotonFpu *fpu, uint8_t rb4,
                                      bool fb_sel, uint8_t fmt_kind, bool is_mul) {
    return fpu_read_slot64(fpu, fpu_decode_src_b(rb4, fb_sel, fmt_kind, is_mul));
}

static inline uint32_t fpu_eval_int_status(uint32_t res, bool ovf) {
    uint32_t st = (res & FPU_ST_N);
    st |= ((uint32_t)(res == 0U)) << 29; /* FPU_ST_Z */
    st |= ((uint32_t)ovf) << 28;         /* FPU_ST_V */
    return st;
}

/* Materialize lazy arithmetic STATUS bits (0=exact, 1=f32 norm/zero, 2=int no-ovf) */
static inline uint32_t fpu_materialize_lazy_st(uint8_t lazy, uint32_t u, uint32_t st_arith) {
    if (lazy == 0U) {
        return st_arith;
    }
    uint32_t sgn = u & FPU_ST_N;
    if (lazy == 1U) {
        return ((u & UINT32_C(0x7FFFFFFF)) == 0U) ? FPU_ST_Z : (sgn | (sgn >> 17));
    }
    return sgn | (sgn >> 17) | (((uint32_t)(u == 0U)) << 29);
}

/* ========================================================================== *
 * 5. Micro-Op Decoder (4096-Entry Direct-Mapped Cache)                       *
 * ========================================================================== */

static FPU_NOINLINE void fpu_decode_uop(FpuMicroOp *uop, uint32_t w) {
    memset(uop, 0, sizeof(*uop));
    uop->raw = w;

    if (w == 0U) {
        uop->kind = (uint8_t)FPU_UOP_NOP;
        return;
    }

    uint32_t hi4 = (w >> 28) & 0x0FU;

    if (hi4 <= 2U) {
        uint8_t ra4    = (uint8_t)((w >> 24) & 0x0FU);
        uint8_t rb4    = (uint8_t)((w >> 20) & 0x0FU);
        uint8_t rd5    = (uint8_t)((w >> 15) & 0x1FU);
        uint8_t sel_op = (uint8_t)((w >> 11) & 0x0FU);
        bool    chain  = ((w >> 10) & 1U) != 0U;
        uint8_t type3  = (uint8_t)((w >> 7) & 7U);
        uint8_t grp    = (uint8_t)((w >> 5) & 3U);

        bool mul_a_fb = ((sel_op & 8U) == 0U);
        bool mul_b_fb = ((sel_op & 4U) == 0U);
        bool alu_a_fb = ((sel_op & 2U) == 0U);
        bool alu_b_fb = ((sel_op & 1U) == 0U);

        uint8_t fmt_a = (type3 >= 4U) ? 2U : (((type3 & 2U) != 0U) ? 1U : 0U);
        uint8_t fmt_b = (type3 >= 4U) ? 2U : (((type3 & 1U) != 0U) ? 1U : 0U);
        bool    is_dp = (type3 >= 1U && type3 <= 3U);
        bool    int_p = (type3 >= 4U);

        /* Non-data (control) dest regs route directly to slow path (except CMP which ignores rd) */
        bool rd_is_data = (((FPU_DATA_REG_MASK >> rd5) & 1U) != 0U);
        uop->rd = rd5;

        if (chain) {
            if (!rd_is_data) {
                uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                return;
            }
            bool    alu_h      = ((w >> 5) & 1U) != 0U;
            bool    mul_p      = ((w >> 4) & 1U) != 0U;
            uint8_t alu_l      = (uint8_t)(w & 3U);
            bool    alu_uses_b = (!alu_h && (alu_l != 2U));

            uop->src_a = fpu_decode_src_a(ra4, mul_a_fb, fmt_a, true);
            uop->src_b = mul_p ? (uint8_t)FPU_REG_ZERO
                               : fpu_decode_src_b(rb4, mul_b_fb, fmt_b, true);
            uop->src_c = fpu_decode_src_a(ra4, alu_a_fb, fmt_a, false);
            uop->src_d = alu_uses_b ? fpu_decode_src_b(rb4, alu_b_fb, fmt_b, false)
                                    : (uint8_t)FPU_REG_ZERO;
            uop->aux   = (uint8_t)(w & 0x7FU);
            uop->flags = type3;
            if (int_p) {
                uop->kind = (uint8_t)FPU_UOP_INT_CHAIN;
            } else if (!is_dp) {
                uop->kind = (uint8_t)FPU_UOP_F32_CHAIN;
            } else {
                uop->kind = (uint8_t)FPU_UOP_F64_CHAIN;
            }
            return;
        }

        switch (grp) {
        case 0U: {
            uop->src_a = fpu_decode_src_a(ra4, alu_a_fb, fmt_a, false);
            uop->src_b = fpu_decode_src_b(rb4, alu_b_fb, fmt_b, false);
            uint8_t fl  = (uint8_t)((w >> 2) & 7U); /* va<<2 | vb<<1 | vy */
            uint8_t op2 = (uint8_t)(w & 3U);
            uop->flags  = fl;
            if (int_p) {
                bool va = ((w >> 4) & 1U) != 0U;
                bool vb = ((w >> 3) & 1U) != 0U;
                bool is_cmp = !(vb && !va) && (op2 == 2U);
                if (!rd_is_data && !is_cmp) {
                    uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                    return;
                }
                uop->kind = (uint8_t)FPU_UOP_INT_ALU2;
                uop->aux  = (uint8_t)((w & 7U) |
                                      ((type3 == 5U) ? 0x80U : 0U) |
                                      ((vb && !va) ? 0x40U : 0U));
            } else if (!is_dp) {
                if (op2 == 2U) {
                    uop->kind = ((fl & 6U) == 0U)
                                    ? (uint8_t)FPU_UOP_F32_CMP
                                    : (uint8_t)FPU_UOP_F32_ALU2_MOD;
                    uop->aux  = op2;
                } else if (!rd_is_data) {
                    uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                } else if (fl == 0U) {
                    static const uint8_t k_f32_alu_plain[4] = {
                        (uint8_t)FPU_UOP_F32_ADD,
                        (uint8_t)FPU_UOP_F32_SUB,
                        (uint8_t)FPU_UOP_F32_CMP,
                        (uint8_t)FPU_UOP_F32_SUBR
                    };
                    uop->kind = k_f32_alu_plain[op2];
                } else {
                    uop->kind = (uint8_t)FPU_UOP_F32_ALU2_MOD;
                    uop->aux  = op2;
                }
            } else {
                if (!rd_is_data && op2 != 2U) {
                    uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                    return;
                }
                uop->kind = (uint8_t)FPU_UOP_F64_ALU2;
                uop->aux  = (uint8_t)((type3 << 2) | op2);
            }
            return;
        }

        case 1U: {
            if (!rd_is_data) {
                uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                return;
            }
            uint8_t sub4 = (uint8_t)(w & 0x0FU);
            bool    va   = ((w >> 4) & 1U) != 0U;
            if (int_p) {
                uop->kind  = (uint8_t)FPU_UOP_INT_ALU1;
                uop->src_a = fpu_decode_src_a(ra4, alu_a_fb, fmt_a, false);
                uop->src_b = fpu_decode_src_b(rb4, alu_b_fb, fmt_b, false);
                uop->flags = (uint8_t)((va ? 1U : 0U) | ((type3 == 5U) ? 2U : 0U));
                uop->aux   = sub4;
            } else if (!is_dp && sub4 == 4U) {
                uop->kind  = (uint8_t)FPU_UOP_F32_MOVA;
                uop->src_a = fpu_decode_src_a(ra4, alu_a_fb, fmt_a, false);
                uop->flags = va ? 1U : 0U;
            } else if (!is_dp && (sub4 == 0U || sub4 == 1U || sub4 == 5U)) {
                uop->kind  = (uint8_t)FPU_UOP_F32_PASS_NEG;
                uop->src_a = (sub4 == 5U)
                                 ? fpu_decode_src_b(rb4, alu_b_fb, fmt_b, false)
                                 : fpu_decode_src_a(ra4, alu_a_fb, fmt_a, false);
                uop->flags = (uint8_t)((va ? 4U : 0U) |
                                       ((sub4 == 5U) ? 2U : 0U) |
                                       ((sub4 == 1U) ? 1U : 0U));
            } else {
                uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
            }
            return;
        }

        case 2U: {
            if (!rd_is_data) {
                uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
                return;
            }
            uop->src_a = fpu_decode_src_a(ra4, mul_a_fb, fmt_a, true);
            uop->src_b = fpu_decode_src_b(rb4, mul_b_fb, fmt_b, true);
            uint8_t fl = (uint8_t)((w >> 2) & 7U); /* va<<2 | vb<<1 | ny */
            uop->flags = fl;
            if (int_p) {
                uop->kind = (uint8_t)FPU_UOP_INT_MUL;
                uop->aux  = (type3 == 5U) ? 1U : 0U;
            } else if (!is_dp) {
                uop->kind = (fl == 0U)
                                ? (uint8_t)FPU_UOP_F32_MUL
                                : (uint8_t)FPU_UOP_F32_MUL_MOD;
            } else {
                uop->kind = (uint8_t)FPU_UOP_F64_MUL;
                uop->aux  = type3;
            }
            return;
        }

        default:
            uop->kind = (uint8_t)FPU_UOP_FPU_SLOW;
            return;
        }
    }

    switch (hi4) {
    case 3U:
        if (w == UINT32_C(0x38000000)) {
            uop->kind = (uint8_t)FPU_UOP_RTS;
        } else if (w == UINT32_C(0x3C000000)) {
            uop->kind = (uint8_t)FPU_UOP_RTI;
        } else {
            uop->kind = (uint8_t)FPU_UOP_MASK;
        }
        return;

    case 4U: /* LD indirect */
    case 6U: /* LD direct */ {
        bool     dir_p = (hi4 == 6U);
        bool     is_dp = (((w >> 26) & 3U) == 3U);
        uint32_t cnt   = (w >> 21) & 0x1FU;
        if (cnt == 0U) cnt = 256U;
        uint8_t  reg   = (uint8_t)((w >> 16) & 0x1FU);
        uop->rd    = reg;
        uop->imm16 = (uint16_t)cnt;
        uop->flags = dir_p ? 1U : 0U;
        uop->extra = (uint16_t)(w & 0xFFFFU);
        if (is_dp) {
            uop->kind = (uint8_t)FPU_UOP_LD_DP;
        } else if (cnt == 1U && (((FPU_DATA_REG_MASK >> reg) & 1U) != 0U)) {
            uop->kind = (uint8_t)(dir_p ? FPU_UOP_LD_DIR_SP1 : FPU_UOP_LD_IND_SP1);
        } else if (cnt > 1U && (((uint32_t)reg + cnt <= 10U) ||
                                (reg >= 16U && ((uint32_t)reg + cnt <= 26U)))) {
            uop->kind = (uint8_t)(dir_p ? FPU_UOP_LD_DIR_SPN : FPU_UOP_LD_IND_SPN);
        } else {
            uop->kind = (uint8_t)FPU_UOP_LD_SP_GEN;
            uop->aux  = (cnt == 1U && (reg == FPU_REG_MCADDR || reg == FPU_REG_LOOPCT)) ? 1U : 0U;
        }
        return;
    }

    case 5U: /* ST indirect */
    case 7U: /* ST direct */ {
        bool     dir_p = (hi4 == 7U);
        bool     is_dp = (((w >> 26) & 3U) == 3U);
        uint32_t cnt   = (w >> 21) & 0x1FU;
        if (cnt == 0U) cnt = 256U;
        uint8_t  reg   = (uint8_t)((w >> 16) & 0x1FU);
        uop->rd    = reg;
        uop->imm16 = (uint16_t)cnt;
        uop->flags = dir_p ? 1U : 0U;
        uop->extra = (uint16_t)(w & 0xFFFFU);
        if (is_dp) {
            uop->kind = (uint8_t)FPU_UOP_ST_DP;
        } else if (cnt == 1U && reg != FPU_REG_STATUS) {
            uop->kind = (uint8_t)(dir_p ? FPU_UOP_ST_DIR_SP1 : FPU_UOP_ST_IND_SP1);
        } else if (cnt > 1U && (((uint32_t)reg + cnt <= 10U) ||
                                (reg >= 16U && ((uint32_t)reg + cnt <= 26U)))) {
            uop->kind = (uint8_t)(dir_p ? FPU_UOP_ST_DIR_SPN : FPU_UOP_ST_IND_SPN);
        } else {
            uop->kind = (uint8_t)FPU_UOP_ST_SP_GEN;
        }
        return;
    }

    case 8U: /* CJMP */
    case 9U: /* CJSR */ {
        bool call_p = (hi4 == 9U);
        bool a_bit  = ((w >> 27) & 1U) != 0U;
        bool c_bit  = ((w >> 21) & 1U) != 0U;
        bool p_bit  = ((w >> 20) & 1U) != 0U;
        bool d_bit  = ((w >> 19) & 1U) != 0U;
        bool m_bit  = ((w >> 17) & 1U) != 0U;
        uop->imm16  = (uint16_t)(w & 0xFFFFU);
        uop->aux    = (uint8_t)((w >> 22) & 0x1FU);
        uop->flags  = (uint8_t)((p_bit ? 1U : 0U) |
                                (m_bit ? 2U : 0U) |
                                (call_p ? 4U : 0U) |
                                (a_bit ? 8U : 0U) |
                                (c_bit ? 16U : 0U) |
                                (d_bit ? 32U : 0U));
        if (!call_p && a_bit && !m_bit) {
            uop->kind = (uint8_t)FPU_UOP_BR_ALWAYS;
        } else if (!call_p && !a_bit && !c_bit && d_bit && !m_bit) {
            uop->kind = (uint8_t)FPU_UOP_BR_LOOP;
        } else {
            uop->kind = (uint8_t)FPU_UOP_BR_COND;
        }
        return;
    }

    case 10U:
        if (((w >> 25) & 1U) != 0U) {
            uop->kind = (uint8_t)FPU_UOP_LDMCADDR;
        } else {
            uop->kind  = (uint8_t)FPU_UOP_LDLCT;
            uop->imm16 = (uint16_t)(w & 0xFFFFU);
        }
        return;

    case 11U: {
        bool     is_dp = (((w >> 26) & 3U) == 3U);
        uint32_t cnt   = (w >> 21) & 0x1FU;
        if (cnt == 0U) cnt = 256U;
        uop->kind  = (uint8_t)FPU_UOP_MOVRR;
        uop->rd    = (uint8_t)((w >> 16) & 0x1FU);
        uop->src_c = (uint8_t)(w & 0x1FU);
        uop->imm16 = (uint16_t)cnt;
        uop->flags = is_dp ? 1U : 0U;
        return;
    }

    default:
        uop->kind = (uint8_t)FPU_UOP_NOOP_PIPE;
        return;
    }
}

/* ========================================================================== *
 * 6. Exact Reference Slow Path for FPU Processing Ops                        *
 * ========================================================================== */

static FPU_NOINLINE uint32_t fpu_exec_fpu_op_slow(PhotonFpu *fpu, uint32_t w) {
    if (w == 0U) {
        fpu_commit_pipe1(fpu);
        return 1U;
    }

    uint8_t  ra4    = (uint8_t)((w >> 24) & 0x0FU);
    uint8_t  rb4    = (uint8_t)((w >> 20) & 0x0FU);
    uint8_t  rd5    = (uint8_t)((w >> 15) & 0x1FU);
    uint8_t  sel_op = (uint8_t)((w >> 11) & 0x0FU);
    bool     chain  = ((w >> 10) & 1U) != 0U;
    uint8_t  type3  = (uint8_t)((w >> 7) & 7U);
    uint8_t  grp    = (uint8_t)((w >> 5) & 3U);
    bool     fast   = (fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_FAST) != 0U;
    uint32_t rnd    = fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_RND_MASK;

    bool mul_a_fb = ((sel_op & 8U) == 0U);
    bool mul_b_fb = ((sel_op & 4U) == 0U);
    bool alu_a_fb = ((sel_op & 2U) == 0U);
    bool alu_b_fb = ((sel_op & 1U) == 0U);

    if (chain) {
        uint8_t fmt_a = (type3 >= 4U) ? 2U : (((type3 & 2U) != 0U) ? 1U : 0U);
        uint8_t fmt_b = (type3 >= 4U) ? 2U : (((type3 & 1U) != 0U) ? 1U : 0U);
        bool    is_dp = (type3 >= 1U && type3 <= 3U);
        bool    out_m = ((w >> 6) & 1U) != 0U;
        bool    alu_h = ((w >> 5) & 1U) != 0U;
        bool    mul_p = ((w >> 4) & 1U) != 0U;
        bool    neg_a = ((w >> 3) & 1U) != 0U;
        bool    neg_m = ((w >> 2) & 1U) != 0U;
        uint8_t alu_l = (uint8_t)(w & 3U);

        uint64_t ma_raw = fpu_read_src_a(fpu, ra4, mul_a_fb, fmt_a, true);
        uint64_t mb_raw = fpu_read_src_b(fpu, rb4, mul_b_fb, fmt_b, true);
        uint64_t aa_raw = fpu_read_src_a(fpu, ra4, alu_a_fb, fmt_a, false);
        uint64_t ab_raw = fpu_read_src_b(fpu, rb4, alu_b_fb, fmt_b, false);

        uint64_t m_res = 0U, a_res = 0U;
        uint32_t m_st = 0U, a_st = 0U;

        if (type3 >= 4U) {
            bool uns_p = (type3 == 5U);
            uint32_t ma = (uint32_t)(ma_raw >> 32);
            uint32_t mb = (uint32_t)(mb_raw >> 32);
            uint32_t aa = (uint32_t)(aa_raw >> 32);
            uint32_t ab = (uint32_t)(ab_raw >> 32);
            uint32_t mr = 0U;
            bool m_ovf = false;
            if (mul_p) {
                mr = ma;
                if (neg_m) {
                    m_ovf = (!uns_p && ma == UINT32_C(0x80000000));
                    mr = (uint32_t)(0U - mr);
                }
            } else if (uns_p) {
                uint64_t p = (uint64_t)ma * (uint64_t)mb;
                mr = (uint32_t)p;
                if (neg_m) mr = (uint32_t)(0U - mr);
                m_ovf = (p > UINT32_MAX);
            } else {
                int64_t p = (int64_t)(int32_t)ma * (int64_t)(int32_t)mb;
                if (neg_m) p = -p;
                mr = (uint32_t)p;
                m_ovf = (p < INT32_MIN || p > INT32_MAX);
            }
            uint32_t ar = 0U;
            bool a_ovf = false;
            if (uns_p) {
                if (!alu_h) {
                    switch (alu_l) {
                    case 0U: ar = aa + ab; a_ovf = (ar < aa); break;
                    case 1U: ar = aa - ab; a_ovf = (aa < ab); break;
                    case 2U: ar = 2U - aa; a_ovf = (2U < aa); break;
                    default: ar = ab - aa; a_ovf = (ab < aa); break;
                    }
                } else {
                    ar = (alu_l == 3U) ? (uint32_t)(0U - aa) : aa;
                }
                if (neg_a) ar = (uint32_t)(0U - ar);
            } else {
                int64_t s = 0;
                if (!alu_h) {
                    switch (alu_l) {
                    case 0U: s = (int64_t)(int32_t)aa + (int64_t)(int32_t)ab; break;
                    case 1U: s = (int64_t)(int32_t)aa - (int64_t)(int32_t)ab; break;
                    case 2U: s = 2 - (int64_t)(int32_t)aa; break;
                    default: s = (int64_t)(int32_t)ab - (int64_t)(int32_t)aa; break;
                    }
                } else {
                    s = (alu_l == 3U) ? -(int64_t)(int32_t)aa : (int64_t)(int32_t)aa;
                }
                if (neg_a) s = -s;
                ar = (uint32_t)s;
                a_ovf = (s < INT32_MIN || s > INT32_MAX);
            }
            m_res = ((uint64_t)mr) << 32;
            a_res = ((uint64_t)ar) << 32;
            m_st = fpu_finalize_status(fpu, fpu_eval_int_status(mr, m_ovf), true);
            a_st = fpu_finalize_status(fpu, fpu_eval_int_status(ar, a_ovf), false);
        } else if (!is_dp) {
            uint32_t uma = fpu_prep_f32_in((uint32_t)(ma_raw >> 32), fast, &m_st);
            uint32_t umb = mul_p ? 0U : fpu_prep_f32_in((uint32_t)(mb_raw >> 32), fast, &m_st);
            bool m_in_inf = fpu_u32_is_inf(uma) || (!mul_p && fpu_u32_is_inf(umb));
            bool alu_uses_b = (!alu_h && (alu_l != 2U));
            uint32_t uaa = fpu_prep_f32_in((uint32_t)(aa_raw >> 32), fast, &a_st);
            uint32_t uab = alu_uses_b ? fpu_prep_f32_in((uint32_t)(ab_raw >> 32), fast, &a_st) : 0U;
            bool a_in_inf = fpu_u32_is_inf(uaa) || (alu_uses_b && fpu_u32_is_inf(uab));
            float ma = fpu_u32_to_f32(uma);
            float mb = fpu_u32_to_f32(umb);
            float aa = fpu_u32_to_f32(uaa);
            float ab = fpu_u32_to_f32(uab);
            float mr = mul_p ? ma : (ma * mb);
            if (neg_m) mr = -mr;
            float ar = 0.0f;
            if (!alu_h) {
                switch (alu_l) {
                case 0U: ar = aa + ab; break;
                case 1U: ar = aa - ab; break;
                case 2U: ar = 2.0f - aa; break;
                default: ar = ab - aa; break;
                }
            } else {
                ar = (alu_l == 3U) ? -aa : aa;
            }
            if (neg_a) ar = -ar;
            m_res = ((uint64_t)fpu_finalize_f32_out(mr, fast, m_in_inf, &m_st)) << 32;
            a_res = ((uint64_t)fpu_finalize_f32_out(ar, fast, a_in_inf, &a_st)) << 32;
            m_st = fpu_finalize_status(fpu, m_st, true);
            a_st = fpu_finalize_status(fpu, a_st, false);
        } else {
            uint64_t uma = fpu_prep_mixed_f64_in(ma_raw, fmt_a, fast, &m_st);
            uint64_t umb = mul_p ? 0U : fpu_prep_mixed_f64_in(mb_raw, fmt_b, fast, &m_st);
            bool m_in_inf = fpu_u64_is_inf(uma) || (!mul_p && fpu_u64_is_inf(umb));
            bool alu_uses_b = (!alu_h && (alu_l != 2U));
            uint64_t uaa = fpu_prep_mixed_f64_in(aa_raw, fmt_a, fast, &a_st);
            uint64_t uab = alu_uses_b ? fpu_prep_mixed_f64_in(ab_raw, fmt_b, fast, &a_st) : 0U;
            bool a_in_inf = fpu_u64_is_inf(uaa) || (alu_uses_b && fpu_u64_is_inf(uab));
            double ma = fpu_u64_to_f64(uma);
            double mb = fpu_u64_to_f64(umb);
            double aa = fpu_u64_to_f64(uaa);
            double ab = fpu_u64_to_f64(uab);
            double mr = mul_p ? ma : (ma * mb);
            if (neg_m) mr = -mr;
            double ar = 0.0;
            if (!alu_h) {
                switch (alu_l) {
                case 0U: ar = aa + ab; break;
                case 1U: ar = aa - ab; break;
                case 2U: ar = 2.0 - aa; break;
                default: ar = ab - aa; break;
                }
            } else {
                ar = (alu_l == 3U) ? -aa : aa;
            }
            if (neg_a) ar = -ar;
            m_res = fpu_finalize_f64_out(mr, fast, m_in_inf, &m_st);
            a_res = fpu_finalize_f64_out(ar, fast, a_in_inf, &a_st);
            m_st = fpu_finalize_status(fpu, m_st, true);
            a_st = fpu_finalize_status(fpu, a_st, false);
        }

        fpu_write_slot64(fpu, FPU_REG_MUL_FB, m_res);
        fpu_write_slot64(fpu, FPU_REG_ALU_FB, a_res);
        fpu_retire_result(fpu, rd5, out_m ? m_res : a_res, is_dp,
                          out_m ? m_st : a_st, true);
        return is_dp ? 2U : 1U;
    }

    uint8_t fmt_a = (type3 >= 4U) ? 2U : (((type3 & 2U) != 0U) ? 1U : 0U);
    uint8_t fmt_b = (type3 >= 4U) ? 2U : (((type3 & 1U) != 0U) ? 1U : 0U);
    bool    is_dp = (type3 >= 1U && type3 <= 3U);
    bool    int_p = (type3 >= 4U);
    bool    uns_p = (type3 == 5U);

    switch (grp) {
    case 0U: {
        bool    va  = ((w >> 4) & 1U) != 0U;
        bool    vb  = ((w >> 3) & 1U) != 0U;
        bool    vy  = ((w >> 2) & 1U) != 0U;
        uint8_t op2 = (uint8_t)(w & 3U);

        uint64_t a_raw = fpu_read_src_a(fpu, ra4, alu_a_fb, fmt_a, false);
        uint64_t b_raw = fpu_read_src_b(fpu, rb4, alu_b_fb, fmt_b, false);

        if (int_p) {
            uint32_t ua = (uint32_t)(a_raw >> 32);
            uint32_t ub = (uint32_t)(b_raw >> 32);

            if (vb && !va) {
                uint32_t res = 0U;
                switch (w & 7U) {
                case 0U: res = ua & ub; break;
                case 1U: res = ua & (~ub); break;
                case 2U: res = (~ua) & ub; break;
                case 3U: res = ~(ua | ub); break;
                case 4U: res = ua | ub; break;
                case 5U: res = ua ^ ub; break;
                default: res = 0U; break;
                }
                uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, false), false);
                uint64_t r64 = ((uint64_t)res) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
                return 1U;
            }

            if (op2 == 2U) {
                uint32_t st = 0U;
                if (uns_p) {
                    if (ua < ub) st |= FPU_ST_N;
                    else if (ua > ub) st |= FPU_ST_GT;
                    else st |= FPU_ST_Z;
                } else {
                    int64_t sa = (int64_t)(int32_t)ua;
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (va && sa < 0) sa = -sa;
                    if (vb && sb < 0) sb = -sb;
                    if (sa < sb) st |= FPU_ST_N;
                    else if (sa > sb) st |= FPU_ST_GT;
                    else st |= FPU_ST_Z;
                }
                st = fpu_finalize_status(fpu, st, false);
                fpu_retire_result(fpu, FPU_RD_NONE, 0U, false, st, true);
                return 1U;
            }

            uint32_t res = 0U;
            bool ovf = false;
            if (uns_p) {
                if (op2 == 0U) { res = ua + ub; ovf = (res < ua); }
                else if (op2 == 1U) { res = ua - ub; ovf = (ua < ub); }
                else { res = ub - ua; ovf = (ub < ua); }
            } else {
                int64_t sa = (int64_t)(int32_t)ua;
                int64_t sb = (int64_t)(int32_t)ub;
                if (va && sa < 0) sa = -sa;
                if (vb && sb < 0) sb = -sb;
                int64_t s = (op2 == 0U) ? (sa + sb) : ((op2 == 1U) ? (sa - sb) : (sb - sa));
                if (vy && s < 0) s = -s;
                res = (uint32_t)s;
                ovf = (s < INT32_MIN || s > INT32_MAX);
            }
            uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, ovf), false);
            uint64_t r64 = ((uint64_t)res) << 32;
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        }

        if (!is_dp) {
            uint32_t st = 0U;
            uint32_t ua = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
            uint32_t ub = fpu_prep_f32_in((uint32_t)(b_raw >> 32), fast, &st);
            bool a_nan = fpu_u32_is_nan(ua);
            bool b_nan = fpu_u32_is_nan(ub);
            if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
            if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;

            bool in_inf = fpu_u32_is_inf(ua) || fpu_u32_is_inf(ub);
            if (va) ua &= UINT32_C(0x7FFFFFFF);
            if (vb) ub &= UINT32_C(0x7FFFFFFF);
            float fa = fpu_u32_to_f32(ua);
            float fb = fpu_u32_to_f32(ub);

            if (op2 == 2U) {
                if (a_nan || b_nan) st |= FPU_ST_UNORD;
                else if (fa < fb) st |= FPU_ST_N;
                else if (fa > fb) st |= FPU_ST_GT;
                else st |= FPU_ST_Z;
                st = fpu_finalize_status(fpu, st, false);
                fpu_retire_result(fpu, FPU_RD_NONE, 0U, false, st, true);
                return 1U;
            }

            float fr = (op2 == 0U) ? (fa + fb) : ((op2 == 1U) ? (fa - fb) : (fb - fa));
            if (vy) fr = fabsf(fr);

            uint32_t ur = (a_nan || b_nan) ? FPU_SNAN_F32
                                           : fpu_finalize_f32_out(fr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, false);
            uint64_t r64 = ((uint64_t)ur) << 32;
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        } else {
            uint32_t st = 0U;
            uint64_t ua = fpu_prep_mixed_f64_in(a_raw, fmt_a, fast, &st);
            uint64_t ub = fpu_prep_mixed_f64_in(b_raw, fmt_b, fast, &st);
            bool a_nan = fpu_u64_is_nan(ua);
            bool b_nan = fpu_u64_is_nan(ub);
            if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
            if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;

            bool in_inf = fpu_u64_is_inf(ua) || fpu_u64_is_inf(ub);
            if (va) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            if (vb) ub &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            double da = fpu_u64_to_f64(ua);
            double db = fpu_u64_to_f64(ub);

            if (op2 == 2U) {
                if (a_nan || b_nan) st |= FPU_ST_UNORD;
                else if (da < db) st |= FPU_ST_N;
                else if (da > db) st |= FPU_ST_GT;
                else st |= FPU_ST_Z;
                st = fpu_finalize_status(fpu, st, false);
                fpu_retire_result(fpu, FPU_RD_NONE, 0U, true, st, true);
                return 1U;
            }

            double dr = (op2 == 0U) ? (da + db) : ((op2 == 1U) ? (da - db) : (db - da));
            if (vy) dr = fabs(dr);

            uint64_t ur = (a_nan || b_nan) ? FPU_SNAN_F64
                                           : fpu_finalize_f64_out(dr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, false);
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, ur);
            fpu_retire_result(fpu, rd5, ur, true, st, true);
            return 1U;
        }
    }

    case 1U: {
        bool    va   = ((w >> 4) & 1U) != 0U;
        uint8_t sub4 = (uint8_t)(w & 0x0FU);

        uint64_t a_raw = fpu_read_src_a(fpu, ra4, alu_a_fb, fmt_a, false);
        uint64_t b_raw = fpu_read_src_b(fpu, rb4, alu_b_fb, fmt_b, false);

        if (int_p) {
            uint32_t ua = (uint32_t)(a_raw >> 32);
            uint32_t ub = (uint32_t)(b_raw >> 32);
            uint32_t res = 0U;
            bool ovf = false;
            uint32_t sh = (ub >> 23) & 0x1FU;
            switch (sub4) {
            case 0U:
                if (!uns_p && va) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (sa < 0) sa = -sa;
                    res = (uint32_t)sa;
                    ovf = (sa > INT32_MAX);
                } else {
                    res = ua;
                }
                break;
            case 1U:
                if (!uns_p && va) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (sa < 0) sa = -sa;
                    sa = -sa;
                    res = (uint32_t)sa;
                    ovf = (sa < INT32_MIN || sa > INT32_MAX);
                } else {
                    res = (uint32_t)(0U - ua);
                    ovf = (!uns_p && ua == UINT32_C(0x80000000));
                }
                break;
            case 2U: res = ~ua; break;
            case 5U:
                if (!uns_p && va) {
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (sb < 0) sb = -sb;
                    res = (uint32_t)sb;
                    ovf = (sb > INT32_MAX);
                } else {
                    res = ub;
                }
                break;
            case 8U: res = (sh == 0U) ? ua : (ua << sh); break;
            case 9U: res = (sh == 0U) ? ua : (ua >> sh); break;
            case 13U:
                if (sh == 0U) {
                    res = ua;
                } else {
                    int32_t sa = (int32_t)ua;
                    uint32_t sign_fill = (sa < 0) ? (~UINT32_C(0) << (32U - sh)) : 0U;
                    res = (ua >> sh) | sign_fill;
                }
                break;
            default: res = ua; break;
            }
            uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, ovf), false);
            uint64_t r64 = ((uint64_t)res) << 32;
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        }

        uint32_t st = 0U;
        switch (sub4) {
        case 0U:
        case 1U:
        case 4U:
        case 5U: {
            bool wr_st = (sub4 != 4U);
            uint64_t src_raw = (sub4 == 5U) ? b_raw : a_raw;
            if (!is_dp) {
                uint32_t u = (uint32_t)(src_raw >> 32);
                if (sub4 == 4U) {
                    if (va) u &= UINT32_C(0x7FFFFFFF);
                    uint64_t r64 = ((uint64_t)u) << 32;
                    fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                    fpu_retire_result(fpu, rd5, r64, false, 0U, false);
                    return 1U;
                }
                u = fpu_prep_f32_in(u, fast, &st);
                if (fpu_u32_is_nan(u)) {
                    st |= FPU_ST_I | ((sub4 == 5U) ? FPU_ST_STX0 : FPU_ST_STX1);
                    u = FPU_SNAN_F32;
                } else {
                    bool in_inf = fpu_u32_is_inf(u);
                    if (va) u &= UINT32_C(0x7FFFFFFF);
                    if (sub4 == 1U) u ^= UINT32_C(0x80000000);
                    u = fpu_finalize_f32_out(fpu_u32_to_f32(u), fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, false);
                uint64_t r64 = ((uint64_t)u) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, wr_st);
            } else {
                uint64_t u = src_raw;
                if (sub4 == 4U) {
                    if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                    fpu_write_slot64(fpu, FPU_REG_ALU_FB, u);
                    fpu_retire_result(fpu, rd5, u, true, 0U, false);
                    return 1U;
                }
                u = fpu_prep_f64_in(u, fast, &st);
                if (fpu_u64_is_nan(u)) {
                    st |= FPU_ST_I | ((sub4 == 5U) ? FPU_ST_STX0 : FPU_ST_STX1);
                    u = FPU_SNAN_F64;
                } else {
                    bool in_inf = fpu_u64_is_inf(u);
                    if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                    if (sub4 == 1U) u ^= UINT64_C(0x8000000000000000);
                    u = fpu_finalize_f64_out(fpu_u64_to_f64(u), fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, false);
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, u);
                fpu_retire_result(fpu, rd5, u, true, st, wr_st);
            }
            return 1U;
        }
        case 2U: {
            int32_t sa = (int32_t)(uint32_t)(fpu_read_src_a(fpu, ra4, alu_a_fb, 2U, false) >> 32);
            if (!is_dp) {
                uint32_t ur = fpu_finalize_f32_out((float)sa, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                uint64_t r64 = ((uint64_t)ur) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
            } else {
                uint64_t ur = fpu_finalize_f64_out((double)sa, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, ur);
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            }
            return 1U;
        }
        case 10U: {
            uint32_t ua = (uint32_t)(fpu_read_src_a(fpu, ra4, alu_a_fb, 2U, false) >> 32);
            if (!is_dp) {
                uint32_t ur = fpu_finalize_f32_out((float)ua, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                uint64_t r64 = ((uint64_t)ur) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
            } else {
                uint64_t ur = fpu_finalize_f64_out((double)ua, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, ur);
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            }
            return 1U;
        }
        case 3U: {
            double x = 0.0;
            bool is_nan = false;
            if (!is_dp) {
                uint32_t u = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
                is_nan = fpu_u32_is_nan(u);
                if (va) u &= UINT32_C(0x7FFFFFFF);
                x = (double)fpu_u32_to_f32(u);
            } else {
                uint64_t u = fpu_prep_f64_in(a_raw, fast, &st);
                is_nan = fpu_u64_is_nan(u);
                if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                x = fpu_u64_to_f64(u);
            }
            uint32_t res = 0U;
            bool ovf = false;
            if (is_nan) {
                st |= FPU_ST_I | FPU_ST_STX1;
                res = UINT32_C(0x7FFFFFFF);
            } else {
                double r = fpu_round_integral(x, rnd);
                if (r != x) st |= FPU_ST_X;
                if (r > 2147483647.0) { res = UINT32_C(0x7FFFFFFF); ovf = true; }
                else if (r < -2147483648.0) { res = UINT32_C(0x80000000); ovf = true; }
                else { res = (uint32_t)(int32_t)r; }
            }
            st |= fpu_eval_int_status(res, ovf);
            st = fpu_finalize_status(fpu, st, false);
            uint64_t r64 = ((uint64_t)res) << 32;
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        }
        case 7U: {
            double x = 0.0;
            bool is_nan = false;
            if (!is_dp) {
                uint32_t u = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
                is_nan = fpu_u32_is_nan(u);
                if (va) u &= UINT32_C(0x7FFFFFFF);
                x = (double)fpu_u32_to_f32(u);
            } else {
                uint64_t u = fpu_prep_f64_in(a_raw, fast, &st);
                is_nan = fpu_u64_is_nan(u);
                if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                x = fpu_u64_to_f64(u);
            }
            uint32_t res = 0U;
            bool ovf = false;
            if (is_nan) {
                st |= FPU_ST_I | FPU_ST_STX1;
                res = UINT32_C(0xFFFFFFFF);
            } else {
                double r = fpu_round_integral(x, rnd);
                if (r != x) st |= FPU_ST_X;
                if (r < 0.0) { res = 0U; ovf = true; }
                else if (r > 4294967295.0) { res = UINT32_C(0xFFFFFFFF); ovf = true; }
                else { res = (uint32_t)r; }
            }
            st |= fpu_eval_int_status(res, ovf);
            st = fpu_finalize_status(fpu, st, false);
            uint64_t r64 = ((uint64_t)res) << 32;
            fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        }
        case 6U: {
            if (!is_dp) {
                uint32_t u = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
                uint64_t ur = 0U;
                if (fpu_u32_is_nan(u)) {
                    st |= FPU_ST_I | FPU_ST_STX1;
                    ur = FPU_SNAN_F64;
                } else {
                    bool in_inf = fpu_u32_is_inf(u);
                    if (va) u &= UINT32_C(0x7FFFFFFF);
                    ur = fpu_finalize_f64_out((double)fpu_u32_to_f32(u), fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, false);
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, ur);
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            } else {
                uint64_t u = fpu_prep_f64_in(a_raw, fast, &st);
                uint32_t ur = 0U;
                if (fpu_u64_is_nan(u)) {
                    st |= FPU_ST_I | FPU_ST_STX1;
                    ur = FPU_SNAN_F32;
                } else {
                    bool in_inf = fpu_u64_is_inf(u);
                    if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                    ur = fpu_finalize_f32_out((float)fpu_u64_to_f64(u), fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, false);
                uint64_t r64 = ((uint64_t)ur) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
            }
            return 1U;
        }
        case 8U:
        case 12U:
        case 13U:
        case 14U: {
            if (!is_dp) {
                uint32_t u = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
                bool in_inf = fpu_u32_is_inf(u);
                if (va) u &= UINT32_C(0x7FFFFFFF);
                u = fpu_finalize_f32_out(fpu_u32_to_f32(u), fast, in_inf, &st);
                st = fpu_finalize_status(fpu, st, false);
                uint64_t r64 = ((uint64_t)u) << 32;
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
            } else {
                uint64_t u = fpu_prep_f64_in(a_raw, fast, &st);
                bool in_inf = fpu_u64_is_inf(u);
                if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                u = fpu_finalize_f64_out(fpu_u64_to_f64(u), fast, in_inf, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, u);
                fpu_retire_result(fpu, rd5, u, true, st, true);
            }
            return 1U;
        }
        default:
            fpu_commit_pipe1(fpu);
            return 1U;
        }
    }

    case 2U: {
        bool va = ((w >> 4) & 1U) != 0U;
        bool vb = ((w >> 3) & 1U) != 0U;
        bool ny = ((w >> 2) & 1U) != 0U;

        uint64_t a_raw = fpu_read_src_a(fpu, ra4, mul_a_fb, fmt_a, true);
        uint64_t b_raw = fpu_read_src_b(fpu, rb4, mul_b_fb, fmt_b, true);

        if (int_p) {
            uint32_t ua = (uint32_t)(a_raw >> 32);
            uint32_t ub = (uint32_t)(b_raw >> 32);
            uint32_t res = 0U;
            bool ovf = false;
            if (uns_p) {
                uint64_t p = (uint64_t)ua * (uint64_t)ub;
                res = (uint32_t)p;
                if (ny) res = (uint32_t)(0U - res);
                ovf = (p > UINT32_MAX);
            } else {
                int64_t sa = (int64_t)(int32_t)ua;
                int64_t sb = (int64_t)(int32_t)ub;
                if (va && sa < 0) sa = -sa;
                if (vb && sb < 0) sb = -sb;
                int64_t p = sa * sb;
                if (ny) p = -p;
                res = (uint32_t)p;
                ovf = (p < INT32_MIN || p > INT32_MAX);
            }
            uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, ovf), true);
            uint64_t r64 = ((uint64_t)res) << 32;
            fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        }

        if (!is_dp) {
            uint32_t st = 0U;
            uint32_t ua = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
            uint32_t ub = fpu_prep_f32_in((uint32_t)(b_raw >> 32), fast, &st);
            bool a_nan = fpu_u32_is_nan(ua);
            bool b_nan = fpu_u32_is_nan(ub);
            if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
            if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;
            bool in_inf = fpu_u32_is_inf(ua) || fpu_u32_is_inf(ub);
            if (va) ua &= UINT32_C(0x7FFFFFFF);
            if (vb) ub &= UINT32_C(0x7FFFFFFF);
            float fr = fpu_u32_to_f32(ua) * fpu_u32_to_f32(ub);
            if (ny) fr = -fr;
            uint32_t ur = (a_nan || b_nan) ? FPU_SNAN_F32
                                           : fpu_finalize_f32_out(fr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, true);
            uint64_t r64 = ((uint64_t)ur) << 32;
            fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
            fpu_retire_result(fpu, rd5, r64, false, st, true);
            return 1U;
        } else {
            uint32_t st = 0U;
            uint64_t ua = fpu_prep_mixed_f64_in(a_raw, fmt_a, fast, &st);
            uint64_t ub = fpu_prep_mixed_f64_in(b_raw, fmt_b, fast, &st);
            bool a_nan = fpu_u64_is_nan(ua);
            bool b_nan = fpu_u64_is_nan(ub);
            if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
            if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;
            bool in_inf = fpu_u64_is_inf(ua) || fpu_u64_is_inf(ub);
            if (va) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            if (vb) ub &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            double dr = fpu_u64_to_f64(ua) * fpu_u64_to_f64(ub);
            if (ny) dr = -dr;
            uint64_t ur = (a_nan || b_nan) ? FPU_SNAN_F64
                                           : fpu_finalize_f64_out(dr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, true);
            fpu_write_slot64(fpu, FPU_REG_MUL_FB, ur);
            fpu_retire_result(fpu, rd5, ur, true, st, true);
            return 2U;
        }
    }

    case 3U: {
        bool va     = ((w >> 4) & 1U) != 0U;
        bool sqrt_p = ((w >> 3) & 1U) != 0U;
        bool ny     = ((w >> 2) & 1U) != 0U;

        uint64_t a_raw = fpu_read_src_a(fpu, ra4, mul_a_fb, fmt_a, true);
        uint64_t b_raw = fpu_read_src_b(fpu, rb4, mul_b_fb, fmt_b, true);

        if (int_p) {
            uint32_t ua = (uint32_t)(a_raw >> 32);
            uint32_t ub = (uint32_t)(b_raw >> 32);
            uint32_t res = 0U;
            uint32_t st = 0U;
            fpu_write_slot64(fpu, FPU_REG_CT, 0U);
            if (sqrt_p) {
                if (!uns_p) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (va && sa < 0) sa = -sa;
                    if (sa < 0) { st |= FPU_ST_I; res = 0U; }
                    else { res = (uint32_t)floor(sqrt((double)sa)); }
                } else {
                    res = (uint32_t)floor(sqrt((double)ua));
                }
                if (ny) res = (uint32_t)(0U - res);
                st |= fpu_eval_int_status(res, false);
                st = fpu_finalize_status(fpu, st, true);
                uint64_t r64 = ((uint64_t)res) << 32;
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
                return 20U;
            } else {
                bool ovf = false;
                if (ub == 0U) {
                    st |= FPU_ST_DIV0;
                    res = 0U;
                } else if (uns_p) {
                    res = ua / ub;
                    if (ny) res = (uint32_t)(0U - res);
                } else {
                    int64_t sa = (int64_t)(int32_t)ua;
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (va && sa < 0) sa = -sa;
                    int64_t q = sa / sb;
                    if (ny) q = -q;
                    res = (uint32_t)q;
                    ovf = (q < INT32_MIN || q > INT32_MAX);
                }
                st |= fpu_eval_int_status(res, ovf);
                st = fpu_finalize_status(fpu, st, true);
                uint64_t r64 = ((uint64_t)res) << 32;
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
                return 16U;
            }
        }

        if (!is_dp) {
            uint32_t st = 0U;
            uint32_t ua = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
            if (sqrt_p) {
                bool a_nan = fpu_u32_is_nan(ua);
                if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
                bool in_inf = fpu_u32_is_inf(ua);
                if (va) ua &= UINT32_C(0x7FFFFFFF);
                float fa = fpu_u32_to_f32(ua);
                uint32_t ur = 0U;
                if (a_nan || fa < 0.0f) {
                    st |= FPU_ST_I;
                    ur = FPU_SNAN_F32;
                } else {
                    float fr = sqrtf(fa);
                    if (ny) fr = -fr;
                    ur = fpu_finalize_f32_out(fr, fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, true);
                uint64_t r64 = ((uint64_t)ur) << 32;
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
                return 11U;
            } else {
                uint32_t ub = fpu_prep_f32_in((uint32_t)(b_raw >> 32), fast, &st);
                bool a_nan = fpu_u32_is_nan(ua);
                bool b_nan = fpu_u32_is_nan(ub);
                if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
                if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;
                bool a_inf = fpu_u32_is_inf(ua);
                bool in_inf = a_inf || fpu_u32_is_inf(ub);
                if (va) ua &= UINT32_C(0x7FFFFFFF);
                float fa = fpu_u32_to_f32(ua);
                float fb = fpu_u32_to_f32(ub);
                uint32_t ur = 0U;
                if (a_nan || b_nan) {
                    ur = FPU_SNAN_F32;
                } else if (fb == 0.0f) {
                    if (fa == 0.0f) {
                        st |= FPU_ST_I;
                        ur = FPU_SNAN_F32;
                    } else {
                        if (!a_inf) st |= FPU_ST_DIV0;
                        uint32_t sgn = ((ua ^ ub) & UINT32_C(0x80000000)) ^
                                       (ny ? UINT32_C(0x80000000) : 0U);
                        ur = sgn | UINT32_C(0x7F800000);
                        if (sgn != 0U) st |= FPU_ST_N;
                    }
                } else {
                    float fr = fa / fb;
                    if (ny) fr = -fr;
                    ur = fpu_finalize_f32_out(fr, fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, true);
                uint64_t r64 = ((uint64_t)ur) << 32;
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, r64);
                fpu_retire_result(fpu, rd5, r64, false, st, true);
                return 8U;
            }
        } else {
            uint32_t st = 0U;
            uint64_t ua = fpu_prep_mixed_f64_in(a_raw, fmt_a, fast, &st);
            if (sqrt_p) {
                bool a_nan = fpu_u64_is_nan(ua);
                if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
                bool in_inf = fpu_u64_is_inf(ua);
                if (va) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                double da = fpu_u64_to_f64(ua);
                uint64_t ur = 0U;
                if (a_nan || da < 0.0) {
                    st |= FPU_ST_I;
                    ur = FPU_SNAN_F64;
                } else {
                    double dr = sqrt(da);
                    if (ny) dr = -dr;
                    ur = fpu_finalize_f64_out(dr, fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, true);
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, ur);
                fpu_retire_result(fpu, rd5, ur, true, st, true);
                return 16U;
            } else {
                uint64_t ub = fpu_prep_mixed_f64_in(b_raw, fmt_b, fast, &st);
                bool a_nan = fpu_u64_is_nan(ua);
                bool b_nan = fpu_u64_is_nan(ub);
                if (a_nan) st |= FPU_ST_I | FPU_ST_STX1;
                if (b_nan) st |= FPU_ST_I | FPU_ST_STX0;
                bool a_inf = fpu_u64_is_inf(ua);
                bool in_inf = a_inf || fpu_u64_is_inf(ub);
                if (va) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                double da = fpu_u64_to_f64(ua);
                double db = fpu_u64_to_f64(ub);
                uint64_t ur = 0U;
                if (a_nan || b_nan) {
                    ur = FPU_SNAN_F64;
                } else if (db == 0.0) {
                    if (da == 0.0) {
                        st |= FPU_ST_I;
                        ur = FPU_SNAN_F64;
                    } else {
                        if (!a_inf) st |= FPU_ST_DIV0;
                        uint64_t sgn = ((ua ^ ub) & UINT64_C(0x8000000000000000)) ^
                                       (ny ? UINT64_C(0x8000000000000000) : 0U);
                        ur = sgn | UINT64_C(0x7FF0000000000000);
                        if (sgn != 0U) st |= FPU_ST_N;
                    }
                } else {
                    double dr = da / db;
                    if (ny) dr = -dr;
                    ur = fpu_finalize_f64_out(dr, fast, in_inf, &st);
                }
                st = fpu_finalize_status(fpu, st, true);
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, ur);
                fpu_retire_result(fpu, rd5, ur, true, st, true);
                return 13U;
            }
        }
    }

    default:
        return 1U;
    }
}

/* ========================================================================== *
 * 7. Stack & Cold Sequencer Helpers                                          *
 * ========================================================================== */

static inline void fpu_stack_push(PhotonFpu *fpu, uint32_t ret_addr) {
    uint32_t entry = (ret_addr & UINT32_C(0x1FFFF)) | UINT32_C(0x80000000);
    if ((fpu->reg_hi[FPU_REG_SUBADD0] & UINT32_C(0x80000000)) != 0U) {
        fpu->reg_hi[FPU_REG_SUBADD0] &= ~UINT32_C(0x80000000);
        fpu->reg_hi[FPU_REG_SUBADD1] = entry;
    } else {
        fpu->reg_hi[FPU_REG_SUBADD1] &= ~UINT32_C(0x80000000);
        fpu->reg_hi[FPU_REG_SUBADD0] = entry;
    }
}

static inline uint16_t fpu_stack_pop(PhotonFpu *fpu) {
    if ((fpu->reg_hi[FPU_REG_SUBADD1] & UINT32_C(0x80000000)) != 0U) {
        uint16_t ret = (uint16_t)(fpu->reg_hi[FPU_REG_SUBADD1] & 0xFFFFU);
        fpu->reg_hi[FPU_REG_SUBADD1] &= ~UINT32_C(0x80000000);
        fpu->reg_hi[FPU_REG_SUBADD0] |= UINT32_C(0x80000000);
        return ret;
    }
    uint16_t ret = (uint16_t)(fpu->reg_hi[FPU_REG_SUBADD0] & 0xFFFFU);
    fpu->reg_hi[FPU_REG_SUBADD0] &= ~UINT32_C(0x80000000);
    return ret;
}

static FPU_NOINLINE void fpu_exec_mask_slow(PhotonFpu *fpu, uint32_t w) {
    if (((w >> 27) & 1U) != 0U) {
        return;
    }
    uint32_t st = fpu->reg_hi[FPU_REG_STATUS];
    if (((w >> 26) & 1U) != 0U) {
        st &= ~(FPU_ST_INTENHW | FPU_ST_INTENED | FPU_ST_INTENSW | FPU_ST_HINT);
        if ((fpu->saved_imask & 1U) != 0U) st |= FPU_ST_INTENHW;
        if ((fpu->saved_imask & 2U) != 0U) st |= FPU_ST_INTENED;
        if ((fpu->saved_imask & 4U) != 0U) st |= FPU_ST_INTENSW;
    }
    if (((w >> 25) & 1U) != 0U) {
        fpu->saved_imask = (uint8_t)(
            (((st & FPU_ST_INTENHW) != 0U) ? 1U : 0U) |
            (((st & FPU_ST_INTENED) != 0U) ? 2U : 0U) |
            (((st & FPU_ST_INTENSW) != 0U) ? 4U : 0U));
        st &= ~(FPU_ST_INTENHW | FPU_ST_INTENED | FPU_ST_INTENSW);
    }
    if ((fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_LADCFG) == 0U) {
        if (((w >> 24) & 1U) != 0U) fpu->coint_low = false;
        if (((w >> 23) & 1U) != 0U) fpu->coint_low = true;
    }
    if (((w >> 22) & 1U) != 0U) fpu->cordy_low = false;
    if (((w >> 21) & 1U) != 0U) fpu->cordy_low = true;
    if (((w >> 20) & 1U) != 0U) st |= FPU_ST_INTFLG;
    if (((w >> 19) & 1U) != 0U) st |= FPU_ST_INTENHW;
    if (((w >> 18) & 1U) != 0U) st &= ~FPU_ST_INTENHW;
    if (((w >> 17) & 1U) != 0U) st |= FPU_ST_INTENSW;
    if (((w >> 16) & 1U) != 0U) st &= ~FPU_ST_INTENSW;
    if (((w >> 15) & 1U) != 0U) st |= FPU_ST_INTENED;
    if (((w >> 14) & 1U) != 0U) st &= ~FPU_ST_INTENED;
    fpu->reg_hi[FPU_REG_STATUS] = st;
}

static FPU_NOINLINE uint32_t fpu_exec_ld_dp_slow(PhotonFpu *fpu, const FpuMicroOp *uop,
                                                 const uint32_t *scratchpad) {
    bool     dir_p     = (uop->flags != 0U);
    uint32_t cnt       = (uint32_t)uop->imm16;
    uint8_t  reg       = uop->rd;
    uint32_t addr      = dir_p ? (uint32_t)uop->extra
                               : (fpu->reg_hi[FPU_REG_MCADDR] & 0xFFFFU);
    bool     lsh_first = (fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_LOAD) != 0U;

    for (uint32_t i = 0U; i < cnt; i++) {
        uint32_t w0 = fpu_spad_read(scratchpad, addr);
        uint32_t w1 = fpu_spad_read(scratchpad, addr + 1U);
        uint64_t v64 = lsh_first
                           ? (((uint64_t)w1 << 32) | (uint64_t)w0)
                           : (((uint64_t)w0 << 32) | (uint64_t)w1);
        fpu_write_reg64(fpu, reg, v64);
        addr = (addr + 2U) & 0xFFFFU;
        if (!dir_p) {
            fpu->reg_hi[FPU_REG_MCADDR] =
                (fpu->reg_hi[FPU_REG_MCADDR] + 2U) & UINT32_C(0x1FFFF);
        }
        reg = fpu_next_move_reg(reg);
    }
    return (2U * cnt) + 1U;
}

static FPU_NOINLINE uint32_t fpu_exec_st_dp_slow(PhotonFpu *fpu, const FpuMicroOp *uop,
                                                 uint32_t *scratchpad, uint64_t *bulk_dirty) {
    bool     dir_p     = (uop->flags != 0U);
    uint32_t cnt       = (uint32_t)uop->imm16;
    uint8_t  reg       = uop->rd;
    uint32_t addr      = dir_p ? (uint32_t)uop->extra
                               : (fpu->reg_hi[FPU_REG_MCADDR] & 0xFFFFU);
    bool     lsh_first = (fpu->reg_hi[FPU_REG_CONFIG] & FPU_CFG_LOAD) != 0U;

    for (uint32_t i = 0U; i < cnt; i++) {
        uint64_t v64 = fpu_read_reg64(fpu, reg);
        uint32_t msh = (uint32_t)(v64 >> 32);
        uint32_t lsh = (uint32_t)(v64 & UINT32_C(0xFFFFFFFF));
        fpu_spad_write(scratchpad, bulk_dirty, addr,      lsh_first ? lsh : msh);
        fpu_spad_write(scratchpad, bulk_dirty, addr + 1U, lsh_first ? msh : lsh);
        addr = (addr + 2U) & 0xFFFFU;
        if (!dir_p) {
            fpu->reg_hi[FPU_REG_MCADDR] =
                (fpu->reg_hi[FPU_REG_MCADDR] + 2U) & UINT32_C(0x1FFFF);
        }
        reg = fpu_next_move_reg(reg);
    }
    return (2U * cnt) + 1U;
}

static FPU_NOINLINE uint32_t fpu_exec_movrr_slow(PhotonFpu *fpu, const FpuMicroOp *uop) {
    bool     is_dp = (uop->flags != 0U);
    uint32_t cnt   = (uint32_t)uop->imm16;
    uint8_t  src   = uop->rd;
    uint8_t  dst   = uop->src_c;
    for (uint32_t i = 0U; i < cnt; i++) {
        if (is_dp) {
            fpu_write_reg64(fpu, dst, fpu_read_reg64(fpu, src));
        } else {
            fpu_write_reg32(fpu, dst, fpu_read_reg32(fpu, src));
        }
        src = fpu_next_move_reg(src);
        dst = fpu_next_move_reg(dst);
    }
    return (is_dp ? (2U * cnt) : cnt) + 1U;
}

/* ========================================================================== *
 * 8. Specialized Flowthrough Fast Loop (PIPES1=1, ONEFILE=0, RND=0, !pipe1)  *
 * ========================================================================== */

#define FPU_FLOW_CFG_MASK (FPU_CFG_PIPES1 | FPU_CFG_ONEFILE | FPU_CFG_RND_MASK)

static inline bool fpu_in_flow_fast_mode(const PhotonFpu *fpu) {
    return ((fpu->reg_hi[FPU_REG_CONFIG] & FPU_FLOW_CFG_MASK) == FPU_CFG_PIPES1) &&
           !fpu->pipe1_valid;
}

static FPU_NOINLINE uint32_t fpu_exec_f64_flow_fast(PhotonFpu *fpu, const FpuMicroOp *uop,
                                                    uint32_t *io_st_arith) {
    uint32_t *reg_hi = fpu->reg_hi;
    switch (uop->kind) {
    case FPU_UOP_F64_ALU2: {
        uint8_t type3 = (uint8_t)(uop->aux >> 2);
        uint8_t op2   = (uint8_t)(uop->aux & 3U);
        bool a_ok, b_ok;
        uint64_t ua, ub;
        if ((type3 & 2U) != 0U) {
            ua   = fpu_read_slot64(fpu, uop->src_a);
            a_ok = fpu_u64_is_normal_or_zero(ua);
        } else {
            uint32_t u32 = reg_hi[uop->src_a];
            a_ok = fpu_u32_is_normal_or_zero(u32);
            ua   = a_ok ? fpu_f64_to_u64((double)fpu_u32_to_f32(u32)) : 0U;
        }
        if ((type3 & 1U) != 0U) {
            ub   = fpu_read_slot64(fpu, uop->src_b);
            b_ok = fpu_u64_is_normal_or_zero(ub);
        } else {
            uint32_t u32 = reg_hi[uop->src_b];
            b_ok = fpu_u32_is_normal_or_zero(u32);
            ub   = b_ok ? fpu_f64_to_u64((double)fpu_u32_to_f32(u32)) : 0U;
        }
        if (FT_LIKELY(a_ok & b_ok)) {
            uint8_t fl = uop->flags;
            if (FT_UNLIKELY(fl != 0U)) {
                if ((fl & 4U) != 0U) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                if ((fl & 2U) != 0U) ub &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            }
            double da = fpu_u64_to_f64(ua);
            double db = fpu_u64_to_f64(ub);
            if (op2 == 2U) {
                *io_st_arith = (da < db) ? (FPU_ST_N | FPU_ST_NXOROV)
                                         : ((da > db) ? FPU_ST_GT : FPU_ST_Z);
                return 1U;
            }
            double dr = (op2 == 0U) ? (da + db) : ((op2 == 1U) ? (da - db) : (db - da));
            uint64_t ur = fpu_f64_to_u64(dr);
            if (FT_UNLIKELY((fl & 1U) != 0U)) ur &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            uint64_t mag = ur & UINT64_C(0x7FFFFFFFFFFFFFFF);
            if (FT_LIKELY(fpu_u64_mag_is_normal_or_zero(mag))) {
                fpu_write_slot64(fpu, FPU_REG_ALU_FB, ur);
                fpu_write_slot64(fpu, uop->rd, ur);
                uint32_t sgn = (uint32_t)(ur >> 32) & FPU_ST_N;
                *io_st_arith = (mag == 0U) ? FPU_ST_Z : (sgn | (sgn >> 17));
                return 1U;
            }
        }
        return 0U; /* Fallback to slow path */
    }
    case FPU_UOP_F64_MUL: {
        uint8_t type3 = uop->aux;
        bool a_ok, b_ok;
        uint64_t ua, ub;
        if ((type3 & 2U) != 0U) {
            ua   = fpu_read_slot64(fpu, uop->src_a);
            a_ok = fpu_u64_is_normal_or_zero(ua);
        } else {
            uint32_t u32 = reg_hi[uop->src_a];
            a_ok = fpu_u32_is_normal_or_zero(u32);
            ua   = a_ok ? fpu_f64_to_u64((double)fpu_u32_to_f32(u32)) : 0U;
        }
        if ((type3 & 1U) != 0U) {
            ub   = fpu_read_slot64(fpu, uop->src_b);
            b_ok = fpu_u64_is_normal_or_zero(ub);
        } else {
            uint32_t u32 = reg_hi[uop->src_b];
            b_ok = fpu_u32_is_normal_or_zero(u32);
            ub   = b_ok ? fpu_f64_to_u64((double)fpu_u32_to_f32(u32)) : 0U;
        }
        if (FT_LIKELY(a_ok & b_ok)) {
            uint8_t fl = uop->flags;
            if (FT_UNLIKELY(fl != 0U)) {
                if ((fl & 4U) != 0U) ua &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                if ((fl & 2U) != 0U) ub &= UINT64_C(0x7FFFFFFFFFFFFFFF);
            }
            uint64_t ur = fpu_f64_to_u64(fpu_u64_to_f64(ua) * fpu_u64_to_f64(ub));
            if (FT_UNLIKELY((fl & 1U) != 0U)) ur ^= UINT64_C(0x8000000000000000);
            uint64_t mag = ur & UINT64_C(0x7FFFFFFFFFFFFFFF);
            if (FT_LIKELY(fpu_u64_mag_is_normal_or_zero(mag))) {
                fpu_write_slot64(fpu, FPU_REG_MUL_FB, ur);
                fpu_write_slot64(fpu, uop->rd, ur);
                uint32_t sgn = (uint32_t)(ur >> 32) & FPU_ST_N;
                *io_st_arith = (mag == 0U) ? FPU_ST_Z : (sgn | (sgn >> 17));
                return 2U;
            }
        }
        return 0U;
    }
    case FPU_UOP_F64_CHAIN: {
        if (FT_LIKELY(uop->flags == 3U)) {
            uint64_t uma = fpu_read_slot64(fpu, uop->src_a);
            uint64_t umb = fpu_read_slot64(fpu, uop->src_b);
            uint64_t uaa = fpu_read_slot64(fpu, uop->src_c);
            uint64_t uab = fpu_read_slot64(fpu, uop->src_d);
            if (FT_LIKELY(fpu_u64_is_normal_or_zero(uma) &
                          fpu_u64_is_normal_or_zero(umb) &
                          fpu_u64_is_normal_or_zero(uaa) &
                          fpu_u64_is_normal_or_zero(uab))) {
                uint8_t aux = uop->aux;
                double ma = fpu_u64_to_f64(uma);
                double mb = fpu_u64_to_f64(umb);
                double aa = fpu_u64_to_f64(uaa);
                double ab = fpu_u64_to_f64(uab);
                double mr = ((aux & 0x10U) != 0U) ? ma : (ma * mb);
                double ar;
                if (FT_LIKELY((aux & 0x20U) == 0U)) {
                    switch (aux & 3U) {
                    case 0U: ar = aa + ab; break;
                    case 1U: ar = aa - ab; break;
                    case 2U: ar = 2.0 - aa; break;
                    default: ar = ab - aa; break;
                    }
                } else {
                    ar = ((aux & 3U) == 3U) ? -aa : aa;
                }
                uint64_t umr = fpu_f64_to_u64(mr);
                uint64_t uar = fpu_f64_to_u64(ar);
                if (FT_UNLIKELY((aux & 0x04U) != 0U)) umr ^= UINT64_C(0x8000000000000000);
                if (FT_UNLIKELY((aux & 0x08U) != 0U)) uar ^= UINT64_C(0x8000000000000000);
                uint64_t mmag = umr & UINT64_C(0x7FFFFFFFFFFFFFFF);
                uint64_t amag = uar & UINT64_C(0x7FFFFFFFFFFFFFFF);
                if (FT_LIKELY(fpu_u64_mag_is_normal_or_zero(mmag) &
                              fpu_u64_mag_is_normal_or_zero(amag))) {
                    fpu_write_slot64(fpu, FPU_REG_MUL_FB, umr);
                    fpu_write_slot64(fpu, FPU_REG_ALU_FB, uar);
                    bool out_m = ((aux & 0x40U) != 0U);
                    uint64_t sel_u   = out_m ? umr : uar;
                    uint64_t sel_mag = out_m ? mmag : amag;
                    fpu_write_slot64(fpu, uop->rd, sel_u);
                    uint32_t sgn = (uint32_t)(sel_u >> 32) & FPU_ST_N;
                    *io_st_arith = (sel_mag == 0U) ? FPU_ST_Z : (sgn | (sgn >> 17));
                    return 2U;
                }
            }
        }
        return 0U;
    }
    default:
        return 0U;
    }
}

static inline uint64_t fpu_compute_norm_mask(const uint32_t *reg_hi) {
    uint64_t m = FPU_NORM_CONST_MASK;
    for (uint32_t i = 0U; i < 12U; i++) {
        m |= ((uint64_t)fpu_u32_is_normal_or_zero(reg_hi[i]) << i);
    }
    for (uint32_t i = FPU_REG_RB_BASE; i < FPU_REG_RB_BASE + 10U; i++) {
        m |= ((uint64_t)fpu_u32_is_normal_or_zero(reg_hi[i]) << i);
    }
    m |= ((uint64_t)fpu_u32_is_normal_or_zero(reg_hi[FPU_REG_ALU_FB]) << FPU_REG_ALU_FB);
    m |= ((uint64_t)fpu_u32_is_normal_or_zero(reg_hi[FPU_REG_MUL_FB]) << FPU_REG_MUL_FB);
    return m;
}

#if FPU_JIT_X64_ENABLED
#  include "ft_fpu_jit_x64.inc"
#endif

#if FPU_ASM_ARM64_ENABLED
static inline bool fpu_arm64_enabled(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
        return false;
    }
    const char *ft_asm = getenv("XL1200_FT_ASQ_ASM");
    if (ft_asm != NULL && strcmp(ft_asm, "0") == 0) {
        return false;
    }
    return true;
}
#endif

static uint32_t ft_fpu_step_flowthrough(PhotonFpu *fpu, uint32_t *scratchpad,
                                        uint64_t *bulk_dirty, uint32_t cycles,
                                        uint32_t spent) {
    uint32_t   *reg_hi      = fpu->reg_hi;
    FpuMicroOp *cache       = fpu->uop_cache;
    uint32_t    pc          = (uint32_t)fpu->pc;
    uint32_t    start_spent = spent;
    uint32_t    st_ctrl     = reg_hi[FPU_REG_STATUS] & ~FPU_ST_ARITH_MASK;
    uint32_t    st_arith    = reg_hi[FPU_REG_STATUS] & FPU_ST_ARITH_MASK;
    uint32_t    st_lazy_u32 = 0U;
    uint8_t     st_lazy     = 0U;
    uint64_t    norm_mask   = fpu->norm_mask_valid ? fpu->norm_mask
                                                   : fpu_compute_norm_mask(reg_hi);
#if FPU_JIT_X64_ENABLED
    bool        jit_try     = true;
    bool        jit_val     = true;
#elif FPU_ASM_ARM64_ENABLED
    bool        arm64_try   = fpu_arm64_enabled();
#endif

    while (spent < cycles) {
#if FPU_JIT_X64_ENABLED
        if (FT_LIKELY(jit_try)) {
            int jrc = fpu_jit_run_flowthrough(fpu, scratchpad, bulk_dirty, cycles,
                                              &pc, &spent, st_ctrl, &st_arith,
                                              &st_lazy_u32, &st_lazy, &norm_mask, jit_val);
            jit_val = false;
            if (FT_LIKELY(jrc == 0)) {
                goto exit_to_general;
            }
            if (jrc == 1) {
                st_arith = fpu_materialize_lazy_st(st_lazy, st_lazy_u32, st_arith);
                reg_hi[FPU_REG_STATUS] = st_ctrl | st_arith;
                fpu->norm_mask       = norm_mask;
                fpu->norm_mask_valid = true;
                fpu->pc = (uint16_t)pc;
                fpu->cycle_count += (uint64_t)(cycles - start_spent);
                return cycles;
            }
            if (jrc == 2) {
                jit_try = false;
            } else {
                jit_val = true; /* Re-validate only if C step below could write scratchpad */
            }
        }
#elif FPU_ASM_ARM64_ENABLED
        if (FT_LIKELY(arm64_try)) {
            FtFpuArm64Ctx actx;
            actx.reg_hi      = reg_hi;
            actx.scratchpad  = scratchpad;
            actx.bulk_dirty  = bulk_dirty;
            actx.uop_cache   = cache;
            actx.norm_mask   = norm_mask;
            actx.pc          = pc;
            actx.spent       = spent;
            actx.cycles      = cycles;
            actx.st_arith    = st_arith;
            actx.st_lazy_u32 = st_lazy_u32;
            actx.st_lazy     = (uint32_t)st_lazy;
            ft_fpu_run_arm64(&actx);
            norm_mask   = actx.norm_mask;
            pc          = actx.pc;
            spent       = actx.spent;
            st_arith    = actx.st_arith;
            st_lazy_u32 = actx.st_lazy_u32;
            st_lazy     = (uint8_t)actx.st_lazy;
            if (FT_LIKELY(spent >= cycles)) {
                goto exit_to_general;
            }
        }
#endif
        fpu->norm_mask_valid = false;
        uint32_t    w   = scratchpad[pc & (FT_SPAD_WORDS - 1U)];
        FpuMicroOp *uop = &cache[pc & FPU_UOP_CACHE_MASK];
        if (FT_UNLIKELY(uop->raw != w)) {
            fpu_decode_uop(uop, w);
        }

        switch (uop->kind) {
        case FPU_UOP_NOP:
        case FPU_UOP_NOOP_PIPE:
            pc += 1U;
            spent += 1U;
            continue;

        case FPU_UOP_F32_ADD: {
            uint8_t sa = uop->src_a;
            uint8_t sb = uop->src_b;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            uint32_t ur = fpu_f32_to_u32(fpu_load_f32(reg_hi, sa) + fpu_load_f32(reg_hi, sb));
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                uint8_t rd = uop->rd;
                reg_hi[FPU_REG_ALU_FB] = ur;
                reg_hi[rd]             = ur;
                norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
                st_lazy     = 1U;
                st_lazy_u32 = ur;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_SUB: {
            uint8_t sa = uop->src_a;
            uint8_t sb = uop->src_b;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            uint32_t ur = fpu_f32_to_u32(fpu_load_f32(reg_hi, sa) - fpu_load_f32(reg_hi, sb));
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                uint8_t rd = uop->rd;
                reg_hi[FPU_REG_ALU_FB] = ur;
                reg_hi[rd]             = ur;
                norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
                st_lazy     = 1U;
                st_lazy_u32 = ur;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_SUBR: {
            uint8_t sa = uop->src_a;
            uint8_t sb = uop->src_b;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            uint32_t ur = fpu_f32_to_u32(fpu_load_f32(reg_hi, sb) - fpu_load_f32(reg_hi, sa));
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                uint8_t rd = uop->rd;
                reg_hi[FPU_REG_ALU_FB] = ur;
                reg_hi[rd]             = ur;
                norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
                st_lazy     = 1U;
                st_lazy_u32 = ur;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_MUL: {
            uint8_t sa = uop->src_a;
            uint8_t sb = uop->src_b;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            uint32_t ur = fpu_f32_to_u32(fpu_load_f32(reg_hi, sa) * fpu_load_f32(reg_hi, sb));
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                uint8_t rd = uop->rd;
                reg_hi[FPU_REG_MUL_FB] = ur;
                reg_hi[rd]             = ur;
                norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB);
                st_lazy     = 1U;
                st_lazy_u32 = ur;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_CMP: {
            uint8_t sa = uop->src_a;
            uint8_t sb = uop->src_b;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            float fa = fpu_load_f32(reg_hi, sa);
            float fb = fpu_load_f32(reg_hi, sb);
            st_lazy  = 0U;
            st_arith = (fa < fb) ? (FPU_ST_N | FPU_ST_NXOROV)
                                 : ((fa > fb) ? FPU_ST_GT : FPU_ST_Z);
            pc += 1U;
            spent += 1U;
            continue;
        }

        case FPU_UOP_F32_ALU2_MOD: {
            uint32_t ua = reg_hi[uop->src_a];
            uint32_t ub = reg_hi[uop->src_b];
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ua) &
                          fpu_u32_is_normal_or_zero(ub))) {
                uint8_t fl = uop->flags;
                if ((fl & 4U) != 0U) ua &= UINT32_C(0x7FFFFFFF);
                if ((fl & 2U) != 0U) ub &= UINT32_C(0x7FFFFFFF);
                float fa = fpu_u32_to_f32(ua);
                float fb = fpu_u32_to_f32(ub);
                uint8_t op2 = uop->aux;
                if (op2 == 2U) {
                    st_lazy  = 0U;
                    st_arith = (fa < fb) ? (FPU_ST_N | FPU_ST_NXOROV)
                                         : ((fa > fb) ? FPU_ST_GT : FPU_ST_Z);
                    pc += 1U;
                    spent += 1U;
                    continue;
                }
                float fr = (op2 == 0U) ? (fa + fb) : ((op2 == 1U) ? (fa - fb) : (fb - fa));
                uint32_t ur = fpu_f32_to_u32(fr);
                if ((fl & 1U) != 0U) ur &= UINT32_C(0x7FFFFFFF);
                if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                    uint8_t rd = uop->rd;
                    reg_hi[FPU_REG_ALU_FB] = ur;
                    reg_hi[rd]             = ur;
                    norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
                    st_lazy     = 1U;
                    st_lazy_u32 = ur;
                    pc += 1U;
                    spent += 1U;
                    continue;
                }
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_MUL_MOD: {
            uint32_t ua = reg_hi[uop->src_a];
            uint32_t ub = reg_hi[uop->src_b];
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(ua) &
                          fpu_u32_is_normal_or_zero(ub))) {
                uint8_t fl = uop->flags;
                if ((fl & 4U) != 0U) ua &= UINT32_C(0x7FFFFFFF);
                if ((fl & 2U) != 0U) ub &= UINT32_C(0x7FFFFFFF);
                uint32_t ur = fpu_f32_to_u32(fpu_u32_to_f32(ua) * fpu_u32_to_f32(ub));
                if ((fl & 1U) != 0U) ur ^= UINT32_C(0x80000000);
                if (FT_LIKELY(fpu_u32_is_normal_or_zero(ur))) {
                    uint8_t rd = uop->rd;
                    reg_hi[FPU_REG_MUL_FB] = ur;
                    reg_hi[rd]             = ur;
                    norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB);
                    st_lazy     = 1U;
                    st_lazy_u32 = ur;
                    pc += 1U;
                    spent += 1U;
                    continue;
                }
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_CHAIN: {
            uint8_t sa = uop->src_a, sb = uop->src_b;
            uint8_t sc = uop->src_c, sd = uop->src_d;
            if (FT_UNLIKELY((((norm_mask >> sa) & (norm_mask >> sb) &
                              (norm_mask >> sc) & (norm_mask >> sd)) & 1U) == 0U)) {
                goto slow_fpu;
            }
            float ma = fpu_load_f32(reg_hi, sa);
            float mb = fpu_load_f32(reg_hi, sb);
            float aa = fpu_load_f32(reg_hi, sc);
            float ab = fpu_load_f32(reg_hi, sd);
            uint8_t aux = uop->aux;
            float mr = ((aux & 0x10U) != 0U) ? ma : (ma * mb);
            float ar;
            if (FT_LIKELY((aux & 0x20U) == 0U)) {
                switch (aux & 3U) {
                case 0U: ar = aa + ab; break;
                case 1U: ar = aa - ab; break;
                case 2U: ar = 2.0f - aa; break;
                default: ar = ab - aa; break;
                }
            } else {
                ar = ((aux & 3U) == 3U) ? -aa : aa;
            }
            uint32_t umr = fpu_f32_to_u32(mr);
            uint32_t uar = fpu_f32_to_u32(ar);
            if (FT_UNLIKELY((aux & 0x04U) != 0U)) umr ^= UINT32_C(0x80000000);
            if (FT_UNLIKELY((aux & 0x08U) != 0U)) uar ^= UINT32_C(0x80000000);
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(umr) &
                          fpu_u32_is_normal_or_zero(uar))) {
                uint8_t rd = uop->rd;
                reg_hi[FPU_REG_MUL_FB] = umr;
                reg_hi[FPU_REG_ALU_FB] = uar;
                uint32_t sel_u = ((aux & 0x40U) != 0U) ? umr : uar;
                reg_hi[rd] = sel_u;
                norm_mask |= (UINT64_C(1) << rd) |
                             (UINT64_C(1) << FPU_REG_MUL_FB) |
                             (UINT64_C(1) << FPU_REG_ALU_FB);
                st_lazy     = 1U;
                st_lazy_u32 = sel_u;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_F32_MOVA: {
            uint8_t  rd = uop->rd;
            uint32_t u  = reg_hi[uop->src_a];
            if (FT_UNLIKELY(uop->flags != 0U)) u &= UINT32_C(0x7FFFFFFF);
            reg_hi[FPU_REG_ALU_FB] = u;
            reg_hi[rd]             = u;
            uint64_t is_n = (norm_mask >> uop->src_a) & UINT64_C(1);
            uint64_t clr  = (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
            norm_mask = (norm_mask & ~clr) | (is_n << rd) | (is_n << FPU_REG_ALU_FB);
            pc += 1U;
            spent += 1U;
            continue;
        }

        case FPU_UOP_F32_PASS_NEG: {
            uint32_t u = reg_hi[uop->src_a];
            if (FT_LIKELY(fpu_u32_is_normal_or_zero(u))) {
                uint8_t fl = uop->flags;
                uint8_t rd = uop->rd;
                if ((fl & 4U) != 0U) u &= UINT32_C(0x7FFFFFFF);
                if ((fl & 1U) != 0U) u ^= UINT32_C(0x80000000);
                reg_hi[FPU_REG_ALU_FB] = u;
                reg_hi[rd]             = u;
                norm_mask |= (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
                st_lazy     = 1U;
                st_lazy_u32 = u;
                pc += 1U;
                spent += 1U;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_INT_ALU2: {
            uint32_t ua  = reg_hi[uop->src_a];
            uint32_t ub  = reg_hi[uop->src_b];
            uint8_t  aux = uop->aux;
            if ((aux & 0x40U) != 0U) {
                uint8_t  rd  = uop->rd;
                uint32_t res = 0U;
                switch (aux & 7U) {
                case 0U: res = ua & ub; break;
                case 1U: res = ua & (~ub); break;
                case 2U: res = (~ua) & ub; break;
                case 3U: res = ~(ua | ub); break;
                case 4U: res = ua | ub; break;
                case 5U: res = ua ^ ub; break;
                default: res = 0U; break;
                }
                reg_hi[FPU_REG_ALU_FB] = res;
                reg_hi[rd]             = res;
                norm_mask &= ~((UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
                st_lazy     = 2U;
                st_lazy_u32 = res;
                pc += 1U;
                spent += 1U;
                continue;
            }
            bool    uns_p = ((aux & 0x80U) != 0U);
            uint8_t op2   = (uint8_t)(aux & 3U);
            uint8_t fl    = uop->flags;
            if (op2 == 2U) {
                st_lazy = 0U;
                if (uns_p) {
                    st_arith = (ua < ub) ? (FPU_ST_N | FPU_ST_NXOROV)
                                         : ((ua > ub) ? FPU_ST_GT : FPU_ST_Z);
                } else {
                    int64_t sa = (int64_t)(int32_t)ua;
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (FT_UNLIKELY((fl & 4U) != 0U) && sa < 0) sa = -sa;
                    if (FT_UNLIKELY((fl & 2U) != 0U) && sb < 0) sb = -sb;
                    st_arith = (sa < sb) ? (FPU_ST_N | FPU_ST_NXOROV)
                                         : ((sa > sb) ? FPU_ST_GT : FPU_ST_Z);
                }
                pc += 1U;
                spent += 1U;
                continue;
            }
            uint8_t  rd  = uop->rd;
            uint32_t res = 0U;
            bool     ovf = false;
            if (uns_p) {
                if (op2 == 0U) { res = ua + ub; ovf = (res < ua); }
                else if (op2 == 1U) { res = ua - ub; ovf = (ua < ub); }
                else { res = ub - ua; ovf = (ub < ua); }
            } else {
                int64_t sa = (int64_t)(int32_t)ua;
                int64_t sb = (int64_t)(int32_t)ub;
                if (FT_UNLIKELY((fl & 4U) != 0U) && sa < 0) sa = -sa;
                if (FT_UNLIKELY((fl & 2U) != 0U) && sb < 0) sb = -sb;
                int64_t s = (op2 == 0U) ? (sa + sb) : ((op2 == 1U) ? (sa - sb) : (sb - sa));
                if (FT_UNLIKELY((fl & 1U) != 0U) && s < 0) s = -s;
                res = (uint32_t)s;
                ovf = (s < INT32_MIN || s > INT32_MAX);
            }
            reg_hi[FPU_REG_ALU_FB] = res;
            reg_hi[rd]             = res;
            norm_mask &= ~((UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            if (FT_UNLIKELY(ovf)) {
                st_lazy  = 0U;
                st_arith = fpu_finalize_status(fpu, fpu_eval_int_status(res, true), false);
            } else {
                st_lazy     = 2U;
                st_lazy_u32 = res;
            }
            pc += 1U;
            spent += 1U;
            continue;
        }

        case FPU_UOP_INT_ALU1: {
            uint8_t  rd  = uop->rd;
            uint32_t ua  = reg_hi[uop->src_a];
            uint32_t ub  = reg_hi[uop->src_b];
            bool va      = ((uop->flags & 1U) != 0U);
            bool uns_p   = ((uop->flags & 2U) != 0U);
            uint32_t sh  = (ub >> 23) & 0x1FU;
            uint32_t res = 0U;
            bool ovf     = false;
            switch (uop->aux) {
            case 0U:
                if (!uns_p && va) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (sa < 0) sa = -sa;
                    res = (uint32_t)sa;
                    ovf = (sa > INT32_MAX);
                } else { res = ua; }
                break;
            case 1U:
                if (!uns_p && va) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (sa < 0) sa = -sa;
                    sa = -sa;
                    res = (uint32_t)sa;
                    ovf = (sa < INT32_MIN || sa > INT32_MAX);
                } else {
                    res = (uint32_t)(0U - ua);
                    ovf = (!uns_p && ua == UINT32_C(0x80000000));
                }
                break;
            case 2U: res = ~ua; break;
            case 5U:
                if (!uns_p && va) {
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (sb < 0) sb = -sb;
                    res = (uint32_t)sb;
                    ovf = (sb > INT32_MAX);
                } else { res = ub; }
                break;
            case 8U: res = (sh == 0U) ? ua : (ua << sh); break;
            case 9U: res = (sh == 0U) ? ua : (ua >> sh); break;
            case 13U:
                if (sh == 0U) { res = ua; }
                else {
                    int32_t sa = (int32_t)ua;
                    uint32_t sign_fill = (sa < 0) ? (~UINT32_C(0) << (32U - sh)) : 0U;
                    res = (ua >> sh) | sign_fill;
                }
                break;
            default: res = ua; break;
            }
            reg_hi[FPU_REG_ALU_FB] = res;
            reg_hi[rd]             = res;
            norm_mask &= ~((UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            if (FT_UNLIKELY(ovf)) {
                st_lazy  = 0U;
                st_arith = fpu_finalize_status(fpu, fpu_eval_int_status(res, true), false);
            } else {
                st_lazy     = 2U;
                st_lazy_u32 = res;
            }
            pc += 1U;
            spent += 1U;
            continue;
        }

        case FPU_UOP_INT_MUL: {
            uint8_t  rd  = uop->rd;
            uint32_t ua  = reg_hi[uop->src_a];
            uint32_t ub  = reg_hi[uop->src_b];
            uint8_t  fl  = uop->flags;
            uint32_t res = 0U;
            bool     ovf = false;
            if (uop->aux != 0U) {
                uint64_t p = (uint64_t)ua * (uint64_t)ub;
                res = (uint32_t)p;
                if ((fl & 1U) != 0U) res = (uint32_t)(0U - res);
                ovf = (p > UINT32_MAX);
            } else {
                int64_t sa = (int64_t)(int32_t)ua;
                int64_t sb = (int64_t)(int32_t)ub;
                if (FT_UNLIKELY((fl & 4U) != 0U) && sa < 0) sa = -sa;
                if (FT_UNLIKELY((fl & 2U) != 0U) && sb < 0) sb = -sb;
                int64_t p = sa * sb;
                if (FT_UNLIKELY((fl & 1U) != 0U)) p = -p;
                res = (uint32_t)p;
                ovf = (p < INT32_MIN || p > INT32_MAX);
            }
            reg_hi[FPU_REG_MUL_FB] = res;
            reg_hi[rd]             = res;
            norm_mask &= ~((UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
            if (FT_UNLIKELY(ovf)) {
                st_lazy  = 0U;
                st_arith = fpu_finalize_status(fpu, fpu_eval_int_status(res, true), true);
            } else {
                st_lazy     = 2U;
                st_lazy_u32 = res;
            }
            pc += 1U;
            spent += 1U;
            continue;
        }

        case FPU_UOP_LD_DIR_SP1: {
            uint8_t  reg = uop->rd;
            uint32_t v   = scratchpad[(uint32_t)uop->extra & (FT_SPAD_WORDS - 1U)];
            reg_hi[reg]  = v;
            uint64_t bit = UINT64_C(1) << reg;
            norm_mask = (norm_mask & ~bit) | ((uint64_t)fpu_u32_is_normal_or_zero(v) << reg);
            pc += 1U;
            spent += 2U;
            continue;
        }

        case FPU_UOP_LD_DIR_SPN: {
            uint8_t   reg  = uop->rd;
            uint32_t  cnt  = (uint32_t)uop->imm16;
            uint32_t  base = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
            uint32_t *dst  = &reg_hi[reg];
            uint64_t  set_bits = 0U;
            if (FT_LIKELY(base + cnt <= FT_SPAD_WORDS)) {
                const uint32_t *sp = &scratchpad[base];
                for (uint32_t i = 0U; i < cnt; i++) {
                    uint32_t v = sp[i];
                    dst[i] = v;
                    set_bits |= ((uint64_t)fpu_u32_is_normal_or_zero(v) << i);
                }
            } else {
                for (uint32_t i = 0U; i < cnt; i++) {
                    uint32_t v = scratchpad[(base + i) & (FT_SPAD_WORDS - 1U)];
                    dst[i] = v;
                    set_bits |= ((uint64_t)fpu_u32_is_normal_or_zero(v) << i);
                }
            }
            uint64_t clr = ((UINT64_C(1) << cnt) - UINT64_C(1)) << reg;
            norm_mask = (norm_mask & ~clr) | (set_bits << reg);
            pc += 1U;
            spent += cnt + 1U;
            continue;
        }

        case FPU_UOP_LD_IND_SP1: {
            uint8_t  reg = uop->rd;
            uint32_t mc  = reg_hi[FPU_REG_MCADDR];
            uint32_t v   = scratchpad[mc & (FT_SPAD_WORDS - 1U)];
            reg_hi[reg]            = v;
            reg_hi[FPU_REG_MCADDR] = (mc + 1U) & UINT32_C(0x1FFFF);
            uint64_t bit = UINT64_C(1) << reg;
            norm_mask = (norm_mask & ~bit) | ((uint64_t)fpu_u32_is_normal_or_zero(v) << reg);
            pc += 1U;
            spent += 2U;
            continue;
        }

        case FPU_UOP_LD_IND_SPN: {
            uint8_t   reg  = uop->rd;
            uint32_t  cnt  = (uint32_t)uop->imm16;
            uint32_t  mc   = reg_hi[FPU_REG_MCADDR];
            uint32_t  base = mc & (FT_SPAD_WORDS - 1U);
            uint32_t *dst  = &reg_hi[reg];
            uint64_t  set_bits = 0U;
            if (FT_LIKELY(base + cnt <= FT_SPAD_WORDS)) {
                const uint32_t *sp = &scratchpad[base];
                for (uint32_t i = 0U; i < cnt; i++) {
                    uint32_t v = sp[i];
                    dst[i] = v;
                    set_bits |= ((uint64_t)fpu_u32_is_normal_or_zero(v) << i);
                }
            } else {
                for (uint32_t i = 0U; i < cnt; i++) {
                    uint32_t v = scratchpad[(base + i) & (FT_SPAD_WORDS - 1U)];
                    dst[i] = v;
                    set_bits |= ((uint64_t)fpu_u32_is_normal_or_zero(v) << i);
                }
            }
            reg_hi[FPU_REG_MCADDR] = (mc + cnt) & UINT32_C(0x1FFFF);
            uint64_t clr = ((UINT64_C(1) << cnt) - UINT64_C(1)) << reg;
            norm_mask = (norm_mask & ~clr) | (set_bits << reg);
            pc += 1U;
            spent += cnt + 1U;
            continue;
        }

        case FPU_UOP_LD_SP_GEN: {
            if (FT_LIKELY(uop->aux != 0U)) {
                uint8_t  reg  = uop->rd;
                uint32_t addr = (uop->flags != 0U)
                                    ? (uint32_t)uop->extra
                                    : (reg_hi[FPU_REG_MCADDR] & 0xFFFFU);
                uint32_t v    = scratchpad[addr & (FT_SPAD_WORDS - 1U)] & k_reg_wr_mask[reg];
                reg_hi[reg]   = v;
                if (uop->flags == 0U) {
                    reg_hi[FPU_REG_MCADDR] = (reg_hi[FPU_REG_MCADDR] + 1U) & UINT32_C(0x1FFFF);
                }
                pc += 1U;
                spent += 2U;
                continue;
            }
            goto exit_to_general;
        }

        case FPU_UOP_ST_DIR_SP1: {
            fpu_spad_write(scratchpad, bulk_dirty, (uint32_t)uop->extra, reg_hi[uop->rd]);
            pc += 1U;
            spent += 2U;
            continue;
        }

        case FPU_UOP_ST_DIR_SPN: {
            uint32_t        cnt  = (uint32_t)uop->imm16;
            uint32_t        base = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
            const uint32_t *src  = &reg_hi[uop->rd];
            if (FT_LIKELY(base + cnt <= FT_SPAD_WORDS)) {
                uint32_t *sp = &scratchpad[base];
                for (uint32_t i = 0U; i < cnt; i++) sp[i] = src[i];
            } else {
                for (uint32_t i = 0U; i < cnt; i++) {
                    scratchpad[(base + i) & (FT_SPAD_WORDS - 1U)] = src[i];
                }
            }
            if (bulk_dirty != NULL) {
                fpu_mark_spad_dirty(bulk_dirty, base);
                fpu_mark_spad_dirty(bulk_dirty, (base + cnt - 1U) & (FT_SPAD_WORDS - 1U));
            }
            pc += 1U;
            spent += cnt + 1U;
            continue;
        }

        case FPU_UOP_ST_IND_SP1: {
            uint32_t mc  = reg_hi[FPU_REG_MCADDR];
            uint32_t v32 = reg_hi[uop->rd];
            fpu_spad_write(scratchpad, bulk_dirty, mc, v32);
            reg_hi[FPU_REG_MCADDR] = (mc + 1U) & UINT32_C(0x1FFFF);
            pc += 1U;
            spent += 2U;
            continue;
        }

        case FPU_UOP_ST_IND_SPN: {
            uint32_t        cnt  = (uint32_t)uop->imm16;
            uint32_t        mc   = reg_hi[FPU_REG_MCADDR];
            uint32_t        base = mc & (FT_SPAD_WORDS - 1U);
            const uint32_t *src  = &reg_hi[uop->rd];
            if (FT_LIKELY(base + cnt <= FT_SPAD_WORDS)) {
                uint32_t *sp = &scratchpad[base];
                for (uint32_t i = 0U; i < cnt; i++) sp[i] = src[i];
            } else {
                for (uint32_t i = 0U; i < cnt; i++) {
                    scratchpad[(base + i) & (FT_SPAD_WORDS - 1U)] = src[i];
                }
            }
            if (bulk_dirty != NULL) {
                fpu_mark_spad_dirty(bulk_dirty, base);
                fpu_mark_spad_dirty(bulk_dirty, (base + cnt - 1U) & (FT_SPAD_WORDS - 1U));
            }
            reg_hi[FPU_REG_MCADDR] = (mc + cnt) & UINT32_C(0x1FFFF);
            pc += 1U;
            spent += cnt + 1U;
            continue;
        }

        case FPU_UOP_BR_ALWAYS: {
            uint16_t cur16  = (uint16_t)pc;
            uint16_t target = uop->imm16;
            if (FT_UNLIKELY(target == cur16 ||
                            (target == (uint16_t)(cur16 - 1U) &&
                             fpu->coint_low &&
                             scratchpad[target & (FT_SPAD_WORDS - 1U)] == UINT32_C(0x30800000)))) {
                st_arith = fpu_materialize_lazy_st(st_lazy, st_lazy_u32, st_arith);
                reg_hi[FPU_REG_STATUS] = st_ctrl | st_arith;
                fpu->norm_mask       = norm_mask;
                fpu->norm_mask_valid = true;
                fpu->pc = target;
                fpu->cycle_count += (uint64_t)(cycles - start_spent);
                return cycles;
            }
            pc = (uint32_t)target;
            spent += 1U;
            continue;
        }

        case FPU_UOP_BR_LOOP: {
            uint32_t lct = (reg_hi[FPU_REG_LOOPCT] - 1U) & 0xFFFFU;
            reg_hi[FPU_REG_LOOPCT] = (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | lct;
            bool taken = ((lct != 0U) != ((uop->flags & 1U) != 0U));
            pc = taken ? (uint32_t)uop->imm16 : (pc + 1U);
            spent += 1U;
            continue;
        }

        case FPU_UOP_BR_COND: {
            uint8_t fl    = uop->flags;
            bool    p_bit = ((fl & 1U) != 0U);
            bool    taken;
            if ((fl & 8U) != 0U) {
                taken = true;
            } else if ((fl & 16U) != 0U) {
                taken = p_bit;
            } else if ((fl & 32U) != 0U) {
                uint32_t lct = (reg_hi[FPU_REG_LOOPCT] - 1U) & 0xFFFFU;
                reg_hi[FPU_REG_LOOPCT] = (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | lct;
                taken = ((lct != 0U) != p_bit);
            } else {
                if (st_lazy != 0U) {
                    st_arith = fpu_materialize_lazy_st(st_lazy, st_lazy_u32, st_arith);
                    st_lazy  = 0U;
                }
                uint32_t bits = (uint32_t)uop->aux;
                uint32_t mask = (((bits & 0x1EU) << 27) | ((bits & 1U) << 18));
                uint32_t st   = p_bit ? ~(st_ctrl | st_arith) : (st_ctrl | st_arith);
                taken = ((st & mask) != 0U);
            }
            if (taken) {
                if ((fl & 4U) != 0U) {
                    fpu_stack_push(fpu, (uint32_t)(uint16_t)(pc + 1U));
                }
                pc = ((fl & 2U) != 0U)
                         ? (reg_hi[FPU_REG_MCADDR] & 0xFFFFU)
                         : (uint32_t)uop->imm16;
            } else {
                pc += 1U;
            }
            spent += 1U;
            continue;
        }

        case FPU_UOP_RTS:
            pc = (uint32_t)fpu_stack_pop(fpu);
            spent += 1U;
            continue;

        case FPU_UOP_RTI:
            pc = reg_hi[FPU_REG_IRAREG] & 0xFFFFU;
            spent += 1U;
            continue;

        case FPU_UOP_LDLCT:
            reg_hi[FPU_REG_LOOPCT] =
                (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | (uint32_t)uop->imm16;
            pc += 1U;
            spent += 1U;
            continue;

        case FPU_UOP_LDMCADDR:
            reg_hi[FPU_REG_MCADDR] = w & UINT32_C(0x1FFFF);
            pc += 1U;
            spent += 1U;
            continue;

        case FPU_UOP_F64_ALU2:
        case FPU_UOP_F64_MUL:
        case FPU_UOP_F64_CHAIN: {
            uint32_t dp_cost = fpu_exec_f64_flow_fast(fpu, uop, &st_arith);
            if (FT_LIKELY(dp_cost != 0U)) {
                st_lazy   = 0U;
                norm_mask = fpu_compute_norm_mask(reg_hi);
                pc += 1U;
                spent += dp_cost;
                continue;
            }
            goto slow_fpu;
        }

        case FPU_UOP_FPU_SLOW:
        case FPU_UOP_INT_CHAIN:
        slow_fpu: {
            st_arith = fpu_materialize_lazy_st(st_lazy, st_lazy_u32, st_arith);
            st_lazy  = 0U;
            reg_hi[FPU_REG_STATUS] = st_ctrl | st_arith;
            uint32_t cost = fpu_exec_fpu_op_slow(fpu, w);
            pc += 1U;
            spent += cost;
            if (FT_UNLIKELY(!fpu_in_flow_fast_mode(fpu))) {
                fpu->norm_mask_valid = false;
                fpu->pc = (uint16_t)pc;
                fpu->cycle_count += (uint64_t)(spent - start_spent);
                return spent;
            }
            st_ctrl   = reg_hi[FPU_REG_STATUS] & ~FPU_ST_ARITH_MASK;
            st_arith  = reg_hi[FPU_REG_STATUS] & FPU_ST_ARITH_MASK;
            norm_mask = fpu_compute_norm_mask(reg_hi);
            continue;
        }

        default:
            goto exit_to_general;
        }
    }

exit_to_general:
    st_arith = fpu_materialize_lazy_st(st_lazy, st_lazy_u32, st_arith);
    reg_hi[FPU_REG_STATUS] = st_ctrl | st_arith;
    fpu->norm_mask       = norm_mask;
    fpu->norm_mask_valid = true;
    fpu->pc = (uint16_t)pc;
    fpu->cycle_count += (uint64_t)(spent - start_spent);
    return spent;
}

/* ========================================================================== *
 * 9. Public Core Interface (Declared in emu/src/ft_internal.h)               *
 * ========================================================================== */

PhotonFpu *ft_fpu_create(void) {
    PhotonFpu *fpu = (PhotonFpu *)calloc(1U, sizeof(PhotonFpu));
    if (fpu == NULL) {
        return NULL;
    }
    fpu->uop_cache = (FpuMicroOp *)calloc(FPU_UOP_CACHE_SIZE, sizeof(FpuMicroOp));
    if (fpu->uop_cache == NULL) {
        free(fpu);
        return NULL;
    }
    /* Read-only constant operand slots in flat reg_hi/reg_lo */
    fpu->reg_hi[FPU_REG_ZERO]  = UINT32_C(0);
    fpu->reg_lo[FPU_REG_ZERO]  = UINT32_C(0);
    fpu->reg_hi[FPU_REG_ONE_F] = UINT32_C(0x3F800000);
    fpu->reg_lo[FPU_REG_ONE_F] = UINT32_C(0);
    fpu->reg_hi[FPU_REG_ONE_D] = UINT32_C(0x3FF00000);
    fpu->reg_lo[FPU_REG_ONE_D] = UINT32_C(0);
    fpu->reg_hi[FPU_REG_ONE_I] = UINT32_C(1);
    fpu->reg_lo[FPU_REG_ONE_I] = UINT32_C(0);

    ft_fpu_reset(fpu, true);
    return fpu;
}

void ft_fpu_destroy(PhotonFpu *fpu) {
    if (fpu != NULL) {
#if FPU_JIT_X64_ENABLED
        fpu_jit_destroy(fpu->jit);
#endif
        free(fpu->uop_cache);
        free(fpu);
    }
}

void ft_fpu_invalidate_jit(PhotonFpu *fpu) {
    if (fpu == NULL) {
        return;
    }
#if FPU_JIT_X64_ENABLED
    if (fpu->jit != NULL) {
        fpu_jit_destroy(fpu->jit);
        fpu->jit = NULL;
    }
#endif
}

void ft_fpu_reset(PhotonFpu *fpu, bool asserted) {
    if (fpu == NULL) {
        return;
    }
    fpu->reset_asserted = asserted;
    if (asserted) {
        /* Per TMS34082 Sections 4.7 & 6.4 (Table 4-10):
         * Reset clears internal states, pipeline, and control registers,
         * sets CONFIG = 0xFFE00020 and /COINT = HIGH (coint_low = false),
         * and PRESERVES RA0..RA9, RB0..RB9, C, CT, and IRAREG!
         * Note: uop_cache stays warm across resets (validated per-fetch by raw). */
        fpu->pc                      = 0U;
        fpu->reg_hi[FPU_REG_STATUS]  = 0U;
        fpu->reg_hi[FPU_REG_CONFIG]  = FPU_CONFIG_RESET;
        fpu->reg_hi[FPU_REG_COUNTX]  = 0U;
        fpu->reg_hi[FPU_REG_COUNTY]  = 0U;
        fpu->reg_hi[FPU_REG_VECTOR]  = 0U;
        fpu->reg_hi[FPU_REG_MCADDR]  = 0U;
        fpu->reg_hi[FPU_REG_SUBADD0] = 0U;
        fpu->reg_hi[FPU_REG_SUBADD1] = 0U;
        fpu->reg_hi[FPU_REG_LOOPCT]  = 0U;
        fpu->saved_imask             = 0U;
        fpu->coint_low               = false;
        fpu->cordy_low               = false;
        fpu->pipe1_valid             = false;
        fpu->pipe1_is_dp             = false;
        fpu->pipe1_wr_status         = false;
        fpu->pipe1_rd                = FPU_RD_NONE;
        fpu->pipe1_val               = 0U;
        fpu->pipe1_status            = 0U;
        fpu->reg_hi[FPU_REG_ALU_FB]  = 0U;
        fpu->reg_lo[FPU_REG_ALU_FB]  = 0U;
        fpu->reg_hi[FPU_REG_MUL_FB]  = 0U;
        fpu->reg_lo[FPU_REG_MUL_FB]  = 0U;
        fpu->norm_mask_valid         = false;
    }
}

bool ft_fpu_coint(const PhotonFpu *fpu) {
    /* Photon ASQ FPCN (cop #xF80000) reads 1 when TMS34082 /COINT is LOW. */
    return (fpu != NULL) && fpu->coint_low;
}

void ft_fpu_get_status(const PhotonFpu *fpu,
                       bool *out_running, bool *out_coint,
                       uint32_t *out_pc, uint32_t *out_cr, uint32_t *out_st) {
    if (fpu == NULL) {
        if (out_running != NULL) *out_running = false;
        if (out_coint   != NULL) *out_coint   = false;
        if (out_pc      != NULL) *out_pc      = 0U;
        if (out_cr      != NULL) *out_cr      = 0U;
        if (out_st      != NULL) *out_st      = 0U;
        return;
    }
    if (out_running != NULL) *out_running = !fpu->reset_asserted;
    if (out_coint   != NULL) *out_coint   = fpu->coint_low;
    if (out_pc      != NULL) *out_pc      = (uint32_t)fpu->pc;
    if (out_cr      != NULL) *out_cr      = fpu->reg_hi[FPU_REG_CONFIG];
    if (out_st      != NULL) *out_st      = fpu->reg_hi[FPU_REG_STATUS];
}

void ft_fpu_step(PhotonFpu *fpu, uint32_t *scratchpad,
                 uint64_t *bulk_dirty, uint32_t cycles) {
    if (FT_UNLIKELY(fpu == NULL || scratchpad == NULL ||
                    fpu->reset_asserted || cycles == 0U)) {
        return;
    }

    uint32_t spent = 0U;

    /* Hot entry: specialized flowthrough loop when PIPES1=1, ONEFILE=0, RND=0, !pipe1 */
    if (FT_LIKELY(fpu_in_flow_fast_mode(fpu))) {
        spent = ft_fpu_step_flowthrough(fpu, scratchpad, bulk_dirty, cycles, 0U);
        if (FT_LIKELY(spent >= cycles)) {
            return;
        }
    }

    uint32_t   *reg_hi = fpu->reg_hi;
    FpuMicroOp *cache  = fpu->uop_cache;
    uint16_t    pc     = fpu->pc;

    while (spent < cycles) {
        fpu->norm_mask_valid = false;
        uint32_t    w   = scratchpad[pc & (FT_SPAD_WORDS - 1U)];
        FpuMicroOp *uop = &cache[pc & FPU_UOP_CACHE_MASK];
        if (FT_UNLIKELY(uop->raw != w)) {
            fpu_decode_uop(uop, w);
        }

        uint32_t cost = 1U;
        uint16_t next_pc = (uint16_t)(pc + 1U);

        switch (uop->kind) {
        case FPU_UOP_NOP:
        case FPU_UOP_NOOP_PIPE:
            fpu_commit_pipe1(fpu);
            break;

        case FPU_UOP_F32_ADD:
        case FPU_UOP_F32_SUB:
        case FPU_UOP_F32_SUBR:
        case FPU_UOP_F32_CMP:
        case FPU_UOP_F32_MUL:
        case FPU_UOP_F32_ALU2_MOD:
        case FPU_UOP_F32_MUL_MOD:
        case FPU_UOP_F32_CHAIN:
        case FPU_UOP_F32_MOVA:
        case FPU_UOP_F32_PASS_NEG:
        case FPU_UOP_F64_ALU2:
        case FPU_UOP_F64_MUL:
        case FPU_UOP_F64_CHAIN:
        case FPU_UOP_INT_ALU2:
        case FPU_UOP_INT_ALU1:
        case FPU_UOP_INT_MUL:
        case FPU_UOP_INT_CHAIN:
        case FPU_UOP_FPU_SLOW:
            cost = fpu_exec_fpu_op_slow(fpu, w);
            break;

        case FPU_UOP_LD_DIR_SP1:
        case FPU_UOP_LD_DIR_SPN:
        case FPU_UOP_LD_IND_SP1:
        case FPU_UOP_LD_IND_SPN:
        case FPU_UOP_LD_SP_GEN: {
            fpu_commit_pipe1(fpu);
            bool     dir_p = (uop->flags != 0U);
            uint32_t cnt   = (uint32_t)uop->imm16;
            uint8_t  reg   = uop->rd;
            uint32_t addr  = dir_p ? (uint32_t)uop->extra : (reg_hi[FPU_REG_MCADDR] & 0xFFFFU);
            for (uint32_t i = 0U; i < cnt; i++) {
                fpu_write_reg32(fpu, reg, scratchpad[addr & (FT_SPAD_WORDS - 1U)]);
                addr = (addr + 1U) & 0xFFFFU;
                if (!dir_p) {
                    reg_hi[FPU_REG_MCADDR] = (reg_hi[FPU_REG_MCADDR] + 1U) & UINT32_C(0x1FFFF);
                }
                reg = fpu_next_move_reg(reg);
            }
            cost = cnt + 1U;
            break;
        }

        case FPU_UOP_ST_DIR_SP1:
        case FPU_UOP_ST_DIR_SPN:
        case FPU_UOP_ST_IND_SP1:
        case FPU_UOP_ST_IND_SPN:
        case FPU_UOP_ST_SP_GEN: {
            fpu_commit_pipe1(fpu);
            bool     dir_p = (uop->flags != 0U);
            uint32_t cnt   = (uint32_t)uop->imm16;
            uint8_t  reg   = uop->rd;
            uint32_t addr  = dir_p ? (uint32_t)uop->extra : (reg_hi[FPU_REG_MCADDR] & 0xFFFFU);
            for (uint32_t i = 0U; i < cnt; i++) {
                uint32_t v32 = reg_hi[reg];
                fpu_spad_write(scratchpad, bulk_dirty, addr, v32);
                addr = (addr + 1U) & 0xFFFFU;
                if (!dir_p) {
                    reg_hi[FPU_REG_MCADDR] = (reg_hi[FPU_REG_MCADDR] + 1U) & UINT32_C(0x1FFFF);
                }
                reg = fpu_next_move_reg(reg);
            }
            cost = cnt + 1U;
            break;
        }

        case FPU_UOP_LD_DP:
            fpu_commit_pipe1(fpu);
            cost = fpu_exec_ld_dp_slow(fpu, uop, scratchpad);
            break;

        case FPU_UOP_ST_DP:
            fpu_commit_pipe1(fpu);
            cost = fpu_exec_st_dp_slow(fpu, uop, scratchpad, bulk_dirty);
            break;

        case FPU_UOP_BR_ALWAYS: {
            fpu_commit_pipe1(fpu);
            uint16_t target = uop->imm16;
            if (FT_UNLIKELY(target == pc ||
                            (target == (uint16_t)(pc - 1U) &&
                             fpu->coint_low &&
                             scratchpad[target & (FT_SPAD_WORDS - 1U)] == UINT32_C(0x30800000)))) {
                fpu->pc = target;
                fpu->cycle_count += (uint64_t)(cycles - spent);
                return;
            }
            next_pc = target;
            break;
        }

        case FPU_UOP_BR_LOOP: {
            fpu_commit_pipe1(fpu);
            uint32_t lct = (reg_hi[FPU_REG_LOOPCT] - 1U) & 0xFFFFU;
            reg_hi[FPU_REG_LOOPCT] = (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | lct;
            if ((lct != 0U) != ((uop->flags & 1U) != 0U)) {
                next_pc = uop->imm16;
            }
            break;
        }

        case FPU_UOP_BR_COND: {
            fpu_commit_pipe1(fpu);
            uint8_t fl    = uop->flags;
            bool    p_bit = ((fl & 1U) != 0U);
            bool    taken;
            if ((fl & 8U) != 0U) {
                taken = true;
            } else if ((fl & 16U) != 0U) {
                taken = p_bit;
            } else if ((fl & 32U) != 0U) {
                uint32_t lct = (reg_hi[FPU_REG_LOOPCT] - 1U) & 0xFFFFU;
                reg_hi[FPU_REG_LOOPCT] = (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | lct;
                taken = ((lct != 0U) != p_bit);
            } else {
                uint32_t bits = (uint32_t)uop->aux;
                uint32_t mask = (((bits & 0x1EU) << 27) | ((bits & 1U) << 18));
                uint32_t st   = p_bit ? ~reg_hi[FPU_REG_STATUS] : reg_hi[FPU_REG_STATUS];
                taken = ((st & mask) != 0U);
            }
            if (taken) {
                if ((fl & 4U) != 0U) {
                    fpu_stack_push(fpu, (uint32_t)next_pc);
                }
                next_pc = ((fl & 2U) != 0U)
                              ? (uint16_t)(reg_hi[FPU_REG_MCADDR] & 0xFFFFU)
                              : uop->imm16;
            }
            break;
        }

        case FPU_UOP_RTS:
            fpu_commit_pipe1(fpu);
            next_pc = fpu_stack_pop(fpu);
            break;

        case FPU_UOP_RTI:
            fpu_commit_pipe1(fpu);
            next_pc = (uint16_t)(reg_hi[FPU_REG_IRAREG] & 0xFFFFU);
            break;

        case FPU_UOP_MASK:
            fpu_commit_pipe1(fpu);
            fpu_exec_mask_slow(fpu, w);
            break;

        case FPU_UOP_LDLCT:
            fpu_commit_pipe1(fpu);
            reg_hi[FPU_REG_LOOPCT] =
                (reg_hi[FPU_REG_LOOPCT] & UINT32_C(0xFFFF0000)) | (uint32_t)uop->imm16;
            break;

        case FPU_UOP_LDMCADDR:
            fpu_commit_pipe1(fpu);
            reg_hi[FPU_REG_MCADDR] = w & UINT32_C(0x1FFFF);
            break;

        case FPU_UOP_MOVRR:
            fpu_commit_pipe1(fpu);
            cost = fpu_exec_movrr_slow(fpu, uop);
            break;

        default:
            fpu_commit_pipe1(fpu);
            break;
        }

        pc = next_pc;
        spent += cost;
        fpu->cycle_count += (uint64_t)cost;

        /* Re-enter specialized flowthrough loop as soon as CONFIG enters PIPES1=1 */
        if (spent < cycles && fpu_in_flow_fast_mode(fpu)) {
            fpu->pc = pc;
            spent = ft_fpu_step_flowthrough(fpu, scratchpad, bulk_dirty, cycles, spent);
            pc = fpu->pc;
            if (FT_LIKELY(spent >= cycles)) {
                return;
            }
        }
    }

    fpu->pc = pc;
}

/* ========================================================================== *
 * 10. Deterministic Little-Endian TLV Codec ("FPU0" Critical Sub-Chunk)      *
 * ========================================================================== */

static inline void fpu_emit_u32(uint8_t **p, uint32_t v) {
    ft_le32_write(*p, v);
    *p += 4U;
}

static inline void fpu_emit_u64(uint8_t **p, uint64_t v) {
    ft_le64_write(*p, v);
    *p += 8U;
}

static inline uint32_t fpu_take_u32(const uint8_t **p) {
    uint32_t v = ft_le32_read(*p);
    *p += 4U;
    return v;
}

static inline uint64_t fpu_take_u64(const uint8_t **p) {
    uint64_t v = ft_le64_read(*p);
    *p += 8U;
    return v;
}

size_t ft_fpu_save_tlv(const PhotonFpu *fpu, uint8_t *dst, size_t cap) {
    if (fpu == NULL) {
        return 0U;
    }
    if (dst == NULL) {
        return FPU_TLV_BYTES;
    }
    if (cap < FPU_TLV_BYTES) {
        return 0U;
    }

    uint8_t *p = dst;
    /* Header: magic(4) + version(4) = 8 B */
    fpu_emit_u32(&p, FPU_TLV_MAGIC);
    fpu_emit_u32(&p, FPU_TLV_VERSION);

    /* Register files + C/CT: 22 * 8 = 176 B (running total 184 B) */
    for (uint32_t i = 0U; i < 10U; i++) fpu_emit_u64(&p, fpu_read_slot64(fpu, (uint8_t)i));
    for (uint32_t i = 0U; i < 10U; i++) fpu_emit_u64(&p, fpu_read_slot64(fpu, (uint8_t)(FPU_REG_RB_BASE + i)));
    fpu_emit_u64(&p, fpu_read_slot64(fpu, FPU_REG_C));
    fpu_emit_u64(&p, fpu_read_slot64(fpu, FPU_REG_CT));

    /* Control registers: 10 * 4 = 40 B (running total 224 B) */
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_STATUS]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_CONFIG]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_COUNTX]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_COUNTY]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_VECTOR]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_MCADDR]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_SUBADD0]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_SUBADD1]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_IRAREG]);
    fpu_emit_u32(&p, fpu->reg_hi[FPU_REG_LOOPCT]);

    /* Sequencer + flags + pipeline + feedback + cycles: 60 B (total 284 B) */
    uint32_t pc_flags = (uint32_t)fpu->pc |
                        ((uint32_t)(fpu->saved_imask & 7U) << 16) |
                        (fpu->reset_asserted  ? (UINT32_C(1) << 20) : 0U) |
                        (fpu->coint_low       ? (UINT32_C(1) << 21) : 0U) |
                        (fpu->cordy_low       ? (UINT32_C(1) << 22) : 0U) |
                        (fpu->pipe1_valid     ? (UINT32_C(1) << 24) : 0U) |
                        (fpu->pipe1_is_dp     ? (UINT32_C(1) << 25) : 0U) |
                        (fpu->pipe1_wr_status ? (UINT32_C(1) << 26) : 0U);
    fpu_emit_u32(&p, pc_flags);                                   /* +4  = 228 */
    fpu_emit_u32(&p, (uint32_t)fpu->pipe1_rd);                    /* +4  = 232 */
    fpu_emit_u64(&p, fpu->pipe1_val);                             /* +8  = 240 */
    fpu_emit_u32(&p, fpu->pipe1_status);                          /* +4  = 244 */
    fpu_emit_u32(&p, 0U);                                         /* +4  = 248 (reserved) */
    fpu_emit_u64(&p, fpu_read_slot64(fpu, FPU_REG_ALU_FB));       /* +8  = 256 */
    fpu_emit_u64(&p, fpu_read_slot64(fpu, FPU_REG_MUL_FB));       /* +8  = 264 */
    fpu_emit_u64(&p, fpu->cycle_count);                           /* +8  = 272 */
    fpu_emit_u64(&p, 0U);                                         /* +8  = 280 (reserved) */
    fpu_emit_u32(&p, 0U);                                         /* +4  = 284 (reserved) */

    return (size_t)(p - dst);
}

IvoryStatus ft_fpu_load_tlv(PhotonFpu *fpu, const uint8_t *src, size_t len) {
    if (fpu == NULL || src == NULL || len != FPU_TLV_BYTES) {
        return IVORY_ERR_INVALID_ARG;
    }

    const uint8_t *p = src;
    uint32_t magic   = fpu_take_u32(&p);
    uint32_t version = fpu_take_u32(&p);
    if (magic != FPU_TLV_MAGIC || version != FPU_TLV_VERSION) {
        return IVORY_ERR_INVALID_ARG;
    }

    for (uint32_t i = 0U; i < 10U; i++) fpu_write_slot64(fpu, (uint8_t)i, fpu_take_u64(&p));
    for (uint32_t i = 0U; i < 10U; i++) fpu_write_slot64(fpu, (uint8_t)(FPU_REG_RB_BASE + i), fpu_take_u64(&p));
    fpu_write_slot64(fpu, FPU_REG_C,  fpu_take_u64(&p));
    fpu_write_slot64(fpu, FPU_REG_CT, fpu_take_u64(&p));

    fpu->reg_hi[FPU_REG_STATUS]  = fpu_take_u32(&p) & UINT32_C(0xFFFFFFF0);
    fpu->reg_hi[FPU_REG_CONFIG]  = fpu_take_u32(&p);
    fpu->reg_hi[FPU_REG_COUNTX]  = fpu_take_u32(&p);
    fpu->reg_hi[FPU_REG_COUNTY]  = fpu_take_u32(&p);
    fpu->reg_hi[FPU_REG_VECTOR]  = fpu_take_u32(&p) & UINT32_C(0x0FFFF);
    fpu->reg_hi[FPU_REG_MCADDR]  = fpu_take_u32(&p) & UINT32_C(0x1FFFF);
    fpu->reg_hi[FPU_REG_SUBADD0] = fpu_take_u32(&p);
    fpu->reg_hi[FPU_REG_SUBADD1] = fpu_take_u32(&p);
    fpu->reg_hi[FPU_REG_IRAREG]  = fpu_take_u32(&p) & UINT32_C(0x1FFFF);
    fpu->reg_hi[FPU_REG_LOOPCT]  = fpu_take_u32(&p);

    uint32_t pc_flags    = fpu_take_u32(&p);
    fpu->pc              = (uint16_t)(pc_flags & 0xFFFFU);
    fpu->saved_imask     = (uint8_t)((pc_flags >> 16) & 7U);
    fpu->reset_asserted  = ((pc_flags & (UINT32_C(1) << 20)) != 0U);
    fpu->coint_low       = ((pc_flags & (UINT32_C(1) << 21)) != 0U);
    fpu->cordy_low       = ((pc_flags & (UINT32_C(1) << 22)) != 0U);
    fpu->pipe1_valid     = ((pc_flags & (UINT32_C(1) << 24)) != 0U);
    fpu->pipe1_is_dp     = ((pc_flags & (UINT32_C(1) << 25)) != 0U);
    fpu->pipe1_wr_status = ((pc_flags & (UINT32_C(1) << 26)) != 0U);

    uint32_t p1_rd       = fpu_take_u32(&p);
    fpu->pipe1_rd        = (p1_rd <= 31U) ? (uint8_t)p1_rd : FPU_RD_NONE;
    fpu->pipe1_val       = fpu_take_u64(&p);
    fpu->pipe1_status    = fpu_take_u32(&p);
    (void)fpu_take_u32(&p); /* reserved */
    fpu_write_slot64(fpu, FPU_REG_ALU_FB, fpu_take_u64(&p));
    fpu_write_slot64(fpu, FPU_REG_MUL_FB, fpu_take_u64(&p));
    fpu->cycle_count     = fpu_take_u64(&p);
    (void)fpu_take_u64(&p); /* reserved */
    (void)fpu_take_u32(&p); /* reserved */
    fpu->norm_mask_valid = false;

    return IVORY_OK;
}
