/*
 * SPDX-License-Identifier: MIT
 *
 * ft_fpu_jit_x64.inc — Strict-W^X x86-64 SSE2 + Runtime-Gated EVEX AVX-512VL+DQ
 *                      JIT for TI TMS34082 FPU
 *
 * Included directly by emu/src/ft_fpu_34082.c inside:
 *   #if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
 *
 * Architectural & Hygiene Invariants:
 *   - Compiled TU (ft_fpu_34082.o) is 100% baseline x86-64 GPR + SSE2 ONLY
 *     (ZERO AVX/VEX/EVEX/BMI2/ymm/zmm in compiled object code).
 *   - Runtime-gated EVEX AVX-512VL+DQ machine code is emitted strictly as raw
 *     bytes into the strict-W^X RX slab when CPUID leaf 7.0 EBX reports
 *     AVX512F|AVX512DQ|AVX512VL and XGETBV(0) & 0xE6 == 0xE6 (and not disabled
 *     via IVORY_ACCEL=portable|avx2|baseline).
 *   - Strict W^X slab via emu_os_jit_{reserve,commit_rw,protect_rx,protect_rw,release}:
 *     NO memory page is ever simultaneously writable and executable.
 *   - ZERO writable static globals (.data == 0, .bss == 0).
 *   - Win64 & SysV AMD64 ABI compliant:
 *       - Volatile XMM set restricted strictly to xmm0..xmm5 (6) + xmm16..xmm31
 *         (16 EVEX-only) = 22 volatile XMM regs on BOTH ABIs, plus k1..k7.
 *       - NEVER touches Win64 callee-saved xmm6..xmm15 (zero XMM prologue saves).
 *       - Callee-saved GPRs rbx, rbp, r12..r15 (+ rdi, rsi on _WIN32) preserved.
 *       - 16-byte stack alignment + 40-byte stack frame on entry.
 *   - 100% cycle-exact & bit-exact with the C flowthrough interpreter:
 *       - Never fuses chained mul+alu into FMA (TMS34082 rounds mul before alu).
 *       - Exact per-block budget guard (rem_cycles >= C_before_last + 1).
 *       - Exact word-level code snapshot validation + ST self-modification guard.
 *       - Exact bailout (flushing dirty XMM cache in cold stubs) before any
 *         state mutation on denorm/Inf/NaN/overflow/slow ops.
 *
 * Pinned GPRs inside JIT code:
 *   rbx  : PhotonFpu *fpu  (reg_hi[0] at [rbx + 0], reg_lo[0] at [rbx + 152])
 *   rbp  : FpuJitCtx *ctx
 *   r12  : uint32_t *scratchpad
 *   r13  : uint64_t norm_mask
 *   r14d : int32_t rem_cycles (cycles - spent)
 *   r15  : uint64_t st_packed:
 *            bits <33:32> == 0 -> lazy f32 u32 in r15d (1-insn update: mov r15d, reg!)
 *            bits <33:32> == 1 -> exact st_arith in r15d
 *            bits <33:32> == 2 -> lazy int u32 in r15d
 */

/* ========================================================================== *
 * 1. Constants, Structures & Compile-Time Offset Guards                      *
 * ========================================================================== */

#include <cpuid.h>
#include <emmintrin.h>

#define FPU_JIT_SLAB_BYTES      (UINT32_C(256) * 1024U)
#define FPU_JIT_CODE_ALIGN      UINT32_C(16)
#define FPU_JIT_SCRATCH_CAP     UINT32_C(16384)
#define FPU_JIT_MAX_SPANS       UINT32_C(512)
#define FPU_JIT_MAX_SNAP_WORDS  UINT32_C(8192)
#define FPU_JIT_MAX_PATCHES     UINT32_C(2048)
#define FPU_JIT_MAX_RELOCS      UINT32_C(256)
#define FPU_JIT_MAX_BAILS       UINT32_C(256)
#define FPU_JIT_MAX_COLD_JMPS   UINT32_C(16)
#define FPU_JIT_MAX_BLOCK_INSNS UINT32_C(64)

#define FPU_JIT_EXIT_BUDGET     UINT32_C(0)
#define FPU_JIT_EXIT_LOW_BUDGET UINT32_C(1)
#define FPU_JIT_EXIT_COMPILE    UINT32_C(2)
#define FPU_JIT_EXIT_BAIL       UINT32_C(3)
#define FPU_JIT_EXIT_IDLE       UINT32_C(4)

_Static_assert(FT_PAGE_OFF_SPAD == 2048U && FT_SPAD_WORDS == 32768U,
               "FPU JIT bulk_dirty assumes FT_PAGE_OFF_SPAD==2048 and 32K spad");
_Static_assert(offsetof(PhotonFpu, reg_hi) == 0U,
               "FPU JIT assumes PhotonFpu.reg_hi at offset 0");
_Static_assert(offsetof(PhotonFpu, reg_lo) == (FPU_REG_COUNT * sizeof(uint32_t)),
               "FPU JIT assumes PhotonFpu.reg_lo immediately follows reg_hi");

typedef struct FpuJitState FpuJitState;

typedef struct FpuJitCtx {
    PhotonFpu   *fpu;
    uint32_t    *scratchpad;
    uint64_t    *bulk_dirty;
    FpuJitState *jit;
    uint64_t     norm_mask;
    uint64_t     st_packed;
    uint32_t     st_ctrl;
    uint32_t     pc;
    int32_t      rem_cycles;
    uint32_t     exit_reason;
} FpuJitCtx;

typedef int (*FpuJitEnterFn)(FpuJitCtx *ctx, const void *entry_code);

typedef struct FpuJitSpan {
    uint16_t start;
    uint16_t end;
    uint32_t snap_off;
} FpuJitSpan;

typedef struct FpuJitPatch {
    uint32_t patch_off;
    uint16_t target_pc;
    uint16_t _pad;
} FpuJitPatch;

struct FpuJitState {
    _Alignas(16) uint32_t vec_255[4];
    _Alignas(16) uint32_t vec_abs_f32[4];
    _Alignas(16) uint32_t vec_sgn_f32[4];
    _Alignas(16) uint64_t vec_abs_f64[2];
    _Alignas(16) uint64_t vec_sgn_f64[2];
    _Alignas(16) uint32_t vec_two_f32[4];
    _Alignas(16) uint64_t vec_two_f64[2];
    uint8_t       *slab;
    uint32_t       slab_used;
    uint32_t       stub_end;
    uint32_t       max_code_pc;
    bool           has_avx512vl;
    uint8_t        _pad0[3];
    FpuJitEnterFn  enter_fn;
    uint8_t       *stub_dispatch;
    uint8_t       *stub_materialize_st;
    uint8_t       *stub_exit_budget;
    uint8_t       *stub_exit_low_budget;
    uint8_t       *stub_exit_bail;
    uint8_t       *stub_exit_idle;
    uint8_t       *stub_exit_compile;

    uint16_t       pc_off[FT_SPAD_WORDS];
    uint64_t       code_bitmap[FT_SPAD_WORDS / 64U];
    uint32_t       snap_words[FPU_JIT_MAX_SNAP_WORDS];
    uint32_t       snap_used;

    FpuJitSpan     spans[FPU_JIT_MAX_SPANS];
    uint32_t       num_spans;

    FpuJitPatch    patches[FPU_JIT_MAX_PATCHES];
    uint32_t       num_patches;

    uint8_t        scratch[FPU_JIT_SCRATCH_CAP];
};

#define FJ_REG_HI(idx)   ((int32_t)((uint32_t)(idx) * 4U))
#define FJ_REG_LO(idx)   ((int32_t)(offsetof(PhotonFpu, reg_lo) + (uint32_t)(idx) * 4U))
#define FJ_FPU_COINT     ((int32_t)offsetof(PhotonFpu, coint_low))
#define FJ_CTX_FPU       ((int32_t)offsetof(FpuJitCtx, fpu))
#define FJ_CTX_SPAD      ((int32_t)offsetof(FpuJitCtx, scratchpad))
#define FJ_CTX_DIRTY     ((int32_t)offsetof(FpuJitCtx, bulk_dirty))
#define FJ_CTX_JIT       ((int32_t)offsetof(FpuJitCtx, jit))
#define FJ_CTX_NORM      ((int32_t)offsetof(FpuJitCtx, norm_mask))
#define FJ_CTX_ST_PACKED ((int32_t)offsetof(FpuJitCtx, st_packed))
#define FJ_CTX_ST_CTRL   ((int32_t)offsetof(FpuJitCtx, st_ctrl))
#define FJ_CTX_PC        ((int32_t)offsetof(FpuJitCtx, pc))
#define FJ_CTX_REM       ((int32_t)offsetof(FpuJitCtx, rem_cycles))
#define FJ_CTX_EXIT      ((int32_t)offsetof(FpuJitCtx, exit_reason))
#define FJ_JIT_VEC_255   ((int32_t)offsetof(FpuJitState, vec_255))
#define FJ_JIT_ABS_F32   ((int32_t)offsetof(FpuJitState, vec_abs_f32))
#define FJ_JIT_SGN_F32   ((int32_t)offsetof(FpuJitState, vec_sgn_f32))
#define FJ_JIT_ABS_F64   ((int32_t)offsetof(FpuJitState, vec_abs_f64))
#define FJ_JIT_SGN_F64   ((int32_t)offsetof(FpuJitState, vec_sgn_f64))
#define FJ_JIT_TWO_F32   ((int32_t)offsetof(FpuJitState, vec_two_f32))
#define FJ_JIT_TWO_F64   ((int32_t)offsetof(FpuJitState, vec_two_f64))
#define FJ_JIT_SLAB      ((int32_t)offsetof(FpuJitState, slab))
#define FJ_JIT_MAX_PC    ((int32_t)offsetof(FpuJitState, max_code_pc))
#define FJ_JIT_PC_OFF    ((int32_t)offsetof(FpuJitState, pc_off))
#define FJ_JIT_BITMAP    ((int32_t)offsetof(FpuJitState, code_bitmap))
#define FJ_SPAD_DIRTY_OFF ((int32_t)((FT_PAGE_OFF_SPAD >> 6) * 8U))

/* ========================================================================== *
 * 2. Baseline x86-64 GPR, SSE2 & Runtime-Gated EVEX AVX-512VL+DQ Emitters    *
 * ========================================================================== */

/* Volatile XMM set on BOTH SysV AMD64 & Win64: xmm0..5 (6) + xmm16..31 (16).
 * xmm6..15 are callee-saved on Win64 and are NEVER emitted. */
typedef uint8_t FjXmm;
#define FJ_XMM0  UINT8_C(0)
#define FJ_XMM1  UINT8_C(1)
#define FJ_XMM2  UINT8_C(2)
#define FJ_XMM3  UINT8_C(3)
#define FJ_XMM4  UINT8_C(4)
#define FJ_XMM5  UINT8_C(5)

typedef uint8_t FjKreg;
#define FJ_K1 UINT8_C(1)
#define FJ_K2 UINT8_C(2)
#define FJ_K3 UINT8_C(3)
#define FJ_K4 UINT8_C(4)

/* 20-register volatile XMM allocation pool for EVEX mode (xmm0..1 reserved as scratch) */
static const uint8_t k_fj_evex_pool[20] = {
    16U, 17U, 18U, 19U, 20U, 21U, 22U, 23U,
    24U, 25U, 26U, 27U, 28U, 29U, 30U, 31U,
     2U,  3U,  4U,  5U
};
#define FJ_EVEX_POOL_SIZE 20U

/* VFPCLASSSS/SD/PS imm8 masks (Intel SDM Vol. 2C):
 *   bit0=QNaN, bit1=+0.0, bit2=-0.0, bit3=+Inf, bit4=-Inf,
 *   bit5=Denorm, bit6=Negative Finite (<0, excl -0.0/-Inf/NaN), bit7=SNaN */
#define FJ_FPCLASS_NOT_NORM_OR_ZERO UINT8_C(0xB9) /* QNaN|+Inf|-Inf|Denorm|SNaN */
#define FJ_FPCLASS_NEG_FINITE       UINT8_C(0x40) /* strictly < 0.0 finite */
#define FJ_FPCLASS_ZERO             UINT8_C(0x06) /* +0.0 or -0.0 */

static inline void fj_align16(IvoryJitBuf *b) {
    while ((b->pos & 15U) != 0U) {
        jit_nop(b);
    }
}

/* Additional baseline GPR encodings */
static inline void fj_dec_m16(IvoryJitBuf *b, JitReg base, int32_t disp) {
    jb_u8(b, 0x66U); jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xFFU);
    jb_modrm_disp(b, 1U, base, disp);
}

static inline void fj_mov_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xC6U); jb_modrm_disp(b, 0U, base, disp); jb_u8(b, imm);
}

static inline void fj_movzx_rm16_sib(IvoryJitBuf *b, JitReg dst, JitReg base,
                                     JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, false, dst, idx, base); jb_u8(b, 0x0FU); jb_u8(b, 0xB7U);
    jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}

static inline void fj_mov_mr32_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                   unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, false, src, idx, base); jb_u8(b, 0x89U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}

static inline void fj_cmov_rr32(IvoryJitBuf *b, JitCC cc, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src); jb_u8(b, 0x0FU); jb_u8(b, (uint8_t)(0x40U | cc));
    jb_modrm_rr(b, dst, src);
}

static inline void fj_setcc_r8(IvoryJitBuf *b, JitCC cc, JitReg dst) {
    if (dst >= JREG_RSP && dst <= JREG_RDI) {
        jb_rex_force(b, false, 0U, 0U, dst);
    } else {
        jb_rex(b, false, 0U, 0U, dst);
    }
    jb_u8(b, 0x0FU); jb_u8(b, (uint8_t)(0x90U | cc)); jb_modrm_rr(b, 0U, dst);
}

static inline void fj_bts_ri64(IvoryJitBuf *b, JitReg dst, uint8_t bit) {
    jb_rex(b, true, 0U, 0U, dst); jb_u8(b, 0x0FU); jb_u8(b, 0xBAU);
    jb_modrm_rr(b, 5U, dst); jb_u8(b, bit);
}

static inline void fj_btr_ri64(IvoryJitBuf *b, JitReg dst, uint8_t bit) {
    jb_rex(b, true, 0U, 0U, dst); jb_u8(b, 0x0FU); jb_u8(b, 0xBAU);
    jb_modrm_rr(b, 6U, dst); jb_u8(b, bit);
}

static inline void fj_bt_mr64(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg bit_reg) {
    jb_rex(b, true, bit_reg, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xA3U);
    jb_modrm_disp(b, bit_reg, base, disp);
}

static inline void fj_bts_mr32(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg bit_reg) {
    jb_rex(b, false, bit_reg, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xABU);
    jb_modrm_disp(b, bit_reg, base, disp);
}

static inline void fj_test_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xF6U); jb_modrm_disp(b, 0U, base, disp); jb_u8(b, imm);
}

static inline void fj_or_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0x81U); jb_modrm_disp(b, 1U, base, disp); jb_u32(b, imm);
}

static inline void fj_or_rm32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, false, 0x0BU, dst, base, disp);
}

static inline void fj_not_r64(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, true, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 2U, r);
}

static inline void fj_neg_r64(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, true, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 3U, r);
}

static inline void fj_sbb_rr64(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jit_alu_rr(b, true, 0x19U, dst, src);
}

static inline void fj_shl_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xD3U); jb_modrm_rr(b, 4U, r);
}

static inline void fj_shr_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xD3U); jb_modrm_rr(b, 5U, r);
}

static inline void fj_sar_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xD3U); jb_modrm_rr(b, 7U, r);
}

static inline void fj_mul_r32(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 4U, r);
}

static inline void fj_imul_rr64(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, true, dst, 0U, src); jb_u8(b, 0x0FU); jb_u8(b, 0xAFU); jb_modrm_rr(b, dst, src);
}

/* Baseline SSE2 scalar encodings (xmm0..xmm5 only) */
static inline void fj_movss_xm(IvoryJitBuf *b, FjXmm dst, JitReg base, int32_t disp) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)dst, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, 0x10U); jb_modrm_disp(b, (unsigned)dst, base, disp);
}

static inline void fj_movaps_xx(IvoryJitBuf *b, FjXmm dst, FjXmm src) {
    if (dst == src) return;
    jb_rex(b, false, (unsigned)dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x28U); jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

static inline void fj_movd_xr(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)dst, 0U, src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x6EU); jb_modrm_rr(b, (unsigned)dst, src);
}

static inline void fj_movd_rx(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)src, 0U, dst);
    jb_u8(b, 0x0FU); jb_u8(b, 0x7EU); jb_modrm_rr(b, (unsigned)src, dst);
}

static inline void fj_movq_xr(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    jb_u8(b, 0x66U); jb_rex(b, true, (unsigned)dst, 0U, src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x6EU); jb_modrm_rr(b, (unsigned)dst, src);
}

static inline void fj_movq_rx(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    jb_u8(b, 0x66U); jb_rex(b, true, (unsigned)src, 0U, dst);
    jb_u8(b, 0x0FU); jb_u8(b, 0x7EU); jb_modrm_rr(b, (unsigned)src, dst);
}

static inline void fj_sse_ss_xx(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm src) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, op); jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

static inline void fj_sse_ss_xm(IvoryJitBuf *b, uint8_t op, FjXmm dst, JitReg base, int32_t disp) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)dst, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, op); jb_modrm_disp(b, (unsigned)dst, base, disp);
}

static inline void fj_addss_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_ss_xx(b, 0x58U, d, s); }
static inline void fj_subss_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_ss_xx(b, 0x5CU, d, s); }
static inline void fj_mulss_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_ss_xx(b, 0x59U, d, s); }
static inline void fj_divss_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_ss_xx(b, 0x5EU, d, s); }
static inline void fj_sqrtss_xx(IvoryJitBuf *b, FjXmm d, FjXmm s){ fj_sse_ss_xx(b, 0x51U, d, s); }
static inline void fj_addss_xm(IvoryJitBuf *b, FjXmm d, JitReg base, int32_t disp) { fj_sse_ss_xm(b, 0x58U, d, base, disp); }
static inline void fj_subss_xm(IvoryJitBuf *b, FjXmm d, JitReg base, int32_t disp) { fj_sse_ss_xm(b, 0x5CU, d, base, disp); }
static inline void fj_mulss_xm(IvoryJitBuf *b, FjXmm d, JitReg base, int32_t disp) { fj_sse_ss_xm(b, 0x59U, d, base, disp); }
static inline void fj_cvtss2sd_xm(IvoryJitBuf *b, FjXmm d, JitReg base, int32_t disp) { fj_sse_ss_xm(b, 0x5AU, d, base, disp); }

static inline void fj_cvtss2si_rx32(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    jb_u8(b, 0xF3U); jb_rex(b, false, dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2DU); jb_modrm_rr(b, dst, (unsigned)src);
}

static inline void fj_cvtsi2ss_xr32(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)dst, 0U, src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2AU); jb_modrm_rr(b, (unsigned)dst, src);
}

static inline void fj_cvtsi2ss_xr64(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    jb_u8(b, 0xF3U); jb_rex(b, true, (unsigned)dst, 0U, src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2AU); jb_modrm_rr(b, (unsigned)dst, src);
}

static inline void fj_ucomiss_xx(IvoryJitBuf *b, FjXmm a, FjXmm c) {
    jb_rex(b, false, (unsigned)a, 0U, (unsigned)c);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2EU); jb_modrm_rr(b, (unsigned)a, (unsigned)c);
}

static inline void fj_ucomiss_xm(IvoryJitBuf *b, FjXmm a, JitReg base, int32_t disp) {
    jb_rex(b, false, (unsigned)a, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2EU); jb_modrm_disp(b, (unsigned)a, base, disp);
}

static inline void fj_sse_sd_xx(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm src) {
    jb_u8(b, 0xF2U); jb_rex(b, false, (unsigned)dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, op); jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}

static inline void fj_addsd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_sd_xx(b, 0x58U, d, s); }
static inline void fj_subsd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_sd_xx(b, 0x5CU, d, s); }
static inline void fj_mulsd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_sd_xx(b, 0x59U, d, s); }

static inline void fj_ucomisd_xx(IvoryJitBuf *b, FjXmm a, FjXmm c) {
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)a, 0U, (unsigned)c);
    jb_u8(b, 0x0FU); jb_u8(b, 0x2EU); jb_modrm_rr(b, (unsigned)a, (unsigned)c);
}

/* Baseline SSE2 128-bit packed integer helpers (for 4-wide LD norm_mask) */
static inline void fj_movdqu_xm(IvoryJitBuf *b, FjXmm dst, JitReg base, int32_t disp) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)dst, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, 0x6FU); jb_modrm_disp(b, (unsigned)dst, base, disp);
}
static inline void fj_movdqu_mx(IvoryJitBuf *b, JitReg base, int32_t disp, FjXmm src) {
    jb_u8(b, 0xF3U); jb_rex(b, false, (unsigned)src, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, 0x7FU); jb_modrm_disp(b, (unsigned)src, base, disp);
}
static inline void fj_movdqa_xm(IvoryJitBuf *b, FjXmm dst, JitReg base, int32_t disp) {
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)dst, 0U, base);
    jb_u8(b, 0x0FU); jb_u8(b, 0x6FU); jb_modrm_disp(b, (unsigned)dst, base, disp);
}
static inline void fj_movdqa_xx(IvoryJitBuf *b, FjXmm dst, FjXmm src) {
    if (dst == src) return;
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x6FU); jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}
static inline void fj_sse_p_xx(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm src) {
    jb_u8(b, 0x66U); jb_rex(b, false, (unsigned)dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, op); jb_modrm_rr(b, (unsigned)dst, (unsigned)src);
}
static inline void fj_pand_xx(IvoryJitBuf *b, FjXmm d, FjXmm s)    { fj_sse_p_xx(b, 0xDBU, d, s); }
static inline void fj_paddd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s)   { fj_sse_p_xx(b, 0xFEU, d, s); }
static inline void fj_por_xx(IvoryJitBuf *b, FjXmm d, FjXmm s)     { fj_sse_p_xx(b, 0xEBU, d, s); }
static inline void fj_pxor_xx(IvoryJitBuf *b, FjXmm d, FjXmm s)    { fj_sse_p_xx(b, 0xEFU, d, s); }
static inline void fj_pcmpeqd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_p_xx(b, 0x76U, d, s); }
static inline void fj_pcmpgtd_xx(IvoryJitBuf *b, FjXmm d, FjXmm s) { fj_sse_p_xx(b, 0x66U, d, s); }
static inline void fj_psrld_xi(IvoryJitBuf *b, FjXmm d, uint8_t imm) {
    jb_u8(b, 0x66U); jb_rex(b, false, 0U, 0U, (unsigned)d);
    jb_u8(b, 0x0FU); jb_u8(b, 0x72U); jb_modrm_rr(b, 2U, (unsigned)d); jb_u8(b, imm);
}
static inline void fj_movmskps_rx(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    jb_rex(b, false, dst, 0U, (unsigned)src);
    jb_u8(b, 0x0FU); jb_u8(b, 0x50U); jb_modrm_rr(b, dst, (unsigned)src);
}

/* ========================================================================== *
 * 2b. Compact 128-Bit Scalar/Packed EVEX (AVX-512VL+DQ) & VEX Opmask Emitters*
 *     Emitted strictly as raw bytes into the RX slab at runtime (ZERO VEX/   *
 *     EVEX instructions in compiled ft_fpu_34082.o).                         *
 * ========================================================================== */

/* 4-byte EVEX prefix for reg-reg (mod=11):
 *   mm: 1=0F, 2=0F38, 3=0F3A | pp: 0=none, 1=66, 2=F3, 3=F2 | L'L=00 (128-bit/scalar)
 *   For reg-reg: rm[4] -> P0.X (inv), rm[3] -> P0.B (inv); works for XMM(0..31), GPR(0..15), K(0..7). */
static inline void fj_evex_rr(IvoryJitBuf *b, unsigned mm, unsigned pp, bool w,
                              unsigned reg, unsigned vvvv, unsigned rm) {
    uint8_t p0 = (uint8_t)((((reg & 8U)  ? 0U : 1U) << 7) |
                           (((rm  & 16U) ? 0U : 1U) << 6) |
                           (((rm  & 8U)  ? 0U : 1U) << 5) |
                           (((reg & 16U) ? 0U : 1U) << 4) |
                           (mm & 3U));
    uint8_t p1 = (uint8_t)(((w ? 1U : 0U) << 7) |
                           (((~vvvv) & 0x0FU) << 3) |
                           4U | (pp & 3U));
    uint8_t p2 = (uint8_t)((((vvvv & 16U) ? 0U : 1U) << 3));
    jb_u8(b, 0x62U); jb_u8(b, p0); jb_u8(b, p1); jb_u8(b, p2);
}

/* 4-byte EVEX + opcode + ModRM/SIB + compressed disp8*tuple_n (or disp32) for [base + disp] */
static inline void fj_evex_mem(IvoryJitBuf *b, unsigned mm, unsigned pp, bool w,
                               unsigned reg, unsigned vvvv, JitReg base, int32_t disp,
                               uint8_t op, int32_t tuple_n) {
    uint8_t p0 = (uint8_t)((((reg  & 8U)  ? 0U : 1U) << 7) |
                           (1U << 6) | /* no index reg -> X=1 */
                           (((base & 8U)  ? 0U : 1U) << 5) |
                           (((reg  & 16U) ? 0U : 1U) << 4) |
                           (mm & 3U));
    uint8_t p1 = (uint8_t)(((w ? 1U : 0U) << 7) |
                           (((~vvvv) & 0x0FU) << 3) |
                           4U | (pp & 3U));
    uint8_t p2 = (uint8_t)((((vvvv & 16U) ? 0U : 1U) << 3));
    jb_u8(b, 0x62U); jb_u8(b, p0); jb_u8(b, p1); jb_u8(b, p2);
    jb_u8(b, op);
    unsigned b3 = (unsigned)base & 7U;
    unsigned r3 = (reg & 7U) << 3;
    if (disp == 0 && b3 != 5U) {
        jb_u8(b, (uint8_t)(r3 | b3));
        if (b3 == 4U) jb_u8(b, 0x24U);
    } else if ((disp % tuple_n) == 0 &&
               (disp / tuple_n) >= -128 && (disp / tuple_n) <= 127) {
        jb_u8(b, (uint8_t)(0x40U | r3 | b3));
        if (b3 == 4U) jb_u8(b, 0x24U);
        jb_u8(b, (uint8_t)(int8_t)(disp / tuple_n));
    } else {
        jb_u8(b, (uint8_t)(0x80U | r3 | b3));
        if (b3 == 4U) jb_u8(b, 0x24U);
        jb_u32(b, (uint32_t)disp);
    }
}

/* 2-byte VEX prefix (0xC5) for opmask instructions (AVX-512DQ: kortestb/korb/kmovb) */
static inline void fj_vex2(IvoryJitBuf *b, unsigned r, unsigned vvvv, bool l_bit, unsigned pp) {
    uint8_t b1 = (uint8_t)((((r & 8U) ? 0U : 1U) << 7) |
                           (((~vvvv) & 0x0FU) << 3) |
                           ((l_bit ? 1U : 0U) << 2) |
                           (pp & 3U));
    jb_u8(b, 0xC5U); jb_u8(b, b1);
}

/* EVEX scalar & 128-bit moves / GPR transfers */
static inline void fj_evex_vmovss_xm(IvoryJitBuf *b, FjXmm dst, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 2U, false, dst, 0U, base, disp, 0x10U, 4);
}
static inline void fj_evex_vmovss_mx(IvoryJitBuf *b, JitReg base, int32_t disp, FjXmm src) {
    fj_evex_mem(b, 1U, 2U, false, src, 0U, base, disp, 0x11U, 4);
}
static inline void fj_evex_vmovaps_xx(IvoryJitBuf *b, FjXmm dst, FjXmm src) {
    if (dst == src) return;
    fj_evex_rr(b, 1U, 0U, false, dst, 0U, src);
    jb_u8(b, 0x28U); jb_modrm_rr(b, dst, src);
}
static inline void fj_evex_vmovd_xr(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    fj_evex_rr(b, 1U, 1U, false, dst, 0U, (unsigned)src);
    jb_u8(b, 0x6EU); jb_modrm_rr(b, dst, (unsigned)src);
}
static inline void fj_evex_vmovd_rx(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    fj_evex_rr(b, 1U, 1U, false, src, 0U, (unsigned)dst);
    jb_u8(b, 0x7EU); jb_modrm_rr(b, src, (unsigned)dst);
}
static inline void fj_evex_vmovq_xr(IvoryJitBuf *b, FjXmm dst, JitReg src) {
    fj_evex_rr(b, 1U, 1U, true, dst, 0U, (unsigned)src);
    jb_u8(b, 0x6EU); jb_modrm_rr(b, dst, (unsigned)src);
}
static inline void fj_evex_vmovq_rx(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    fj_evex_rr(b, 1U, 1U, true, src, 0U, (unsigned)dst);
    jb_u8(b, 0x7EU); jb_modrm_rr(b, src, (unsigned)dst);
}

/* EVEX non-destructive 3-operand FP32 arithmetic */
static inline void fj_evex_ss_xxx(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm s1, FjXmm s2) {
    fj_evex_rr(b, 1U, 2U, false, dst, s1, s2);
    jb_u8(b, op); jb_modrm_rr(b, dst, s2);
}
static inline void fj_evex_ss_xxm(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm s1,
                                  JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 2U, false, dst, s1, base, disp, op, 4);
}
static inline void fj_evex_vaddss_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_ss_xxx(b, 0x58U, d, s1, s2); }
static inline void fj_evex_vsubss_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_ss_xxx(b, 0x5CU, d, s1, s2); }
static inline void fj_evex_vmulss_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_ss_xxx(b, 0x59U, d, s1, s2); }
static inline void fj_evex_vdivss_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_ss_xxx(b, 0x5EU, d, s1, s2); }
static inline void fj_evex_vsqrtss_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2){ fj_evex_ss_xxx(b, 0x51U, d, s1, s2); }
static inline void fj_evex_vaddss_xxm(IvoryJitBuf *b, FjXmm d, FjXmm s1, JitReg base, int32_t disp) { fj_evex_ss_xxm(b, 0x58U, d, s1, base, disp); }
static inline void fj_evex_vsubss_xxm(IvoryJitBuf *b, FjXmm d, FjXmm s1, JitReg base, int32_t disp) { fj_evex_ss_xxm(b, 0x5CU, d, s1, base, disp); }
static inline void fj_evex_vmulss_xxm(IvoryJitBuf *b, FjXmm d, FjXmm s1, JitReg base, int32_t disp) { fj_evex_ss_xxm(b, 0x59U, d, s1, base, disp); }
static inline void fj_evex_vcvtss2sd_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_ss_xxx(b, 0x5AU, d, s1, s2); }
static inline void fj_evex_vcvtss2sd_xxm(IvoryJitBuf *b, FjXmm d, FjXmm s1, JitReg base, int32_t disp) { fj_evex_ss_xxm(b, 0x5AU, d, s1, base, disp); }

static inline void fj_evex_vucomiss_xx(IvoryJitBuf *b, FjXmm a, FjXmm c) {
    fj_evex_rr(b, 1U, 0U, false, a, 0U, c);
    jb_u8(b, 0x2EU); jb_modrm_rr(b, a, c);
}
static inline void fj_evex_vucomiss_xm(IvoryJitBuf *b, FjXmm a, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 0U, false, a, 0U, base, disp, 0x2EU, 4);
}
static inline void fj_evex_vcvtss2si_rx32(IvoryJitBuf *b, JitReg dst, FjXmm src) {
    fj_evex_rr(b, 1U, 2U, false, (unsigned)dst, 0U, src);
    jb_u8(b, 0x2DU); jb_modrm_rr(b, (unsigned)dst, src);
}
static inline void fj_evex_vcvtsi2ss_xr32(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg src) {
    fj_evex_rr(b, 1U, 2U, false, dst, s1, (unsigned)src);
    jb_u8(b, 0x2AU); jb_modrm_rr(b, dst, (unsigned)src);
}
static inline void fj_evex_vcvtsi2ss_xr64(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg src) {
    fj_evex_rr(b, 1U, 2U, true, dst, s1, (unsigned)src);
    jb_u8(b, 0x2AU); jb_modrm_rr(b, dst, (unsigned)src);
}

/* EVEX non-destructive 3-operand FP64 arithmetic */
static inline void fj_evex_sd_xxx(IvoryJitBuf *b, uint8_t op, FjXmm dst, FjXmm s1, FjXmm s2) {
    fj_evex_rr(b, 1U, 3U, true, dst, s1, s2);
    jb_u8(b, op); jb_modrm_rr(b, dst, s2);
}
static inline void fj_evex_vaddsd_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_sd_xxx(b, 0x58U, d, s1, s2); }
static inline void fj_evex_vsubsd_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_sd_xxx(b, 0x5CU, d, s1, s2); }
static inline void fj_evex_vmulsd_xxx(IvoryJitBuf *b, FjXmm d, FjXmm s1, FjXmm s2) { fj_evex_sd_xxx(b, 0x59U, d, s1, s2); }
static inline void fj_evex_vucomisd_xx(IvoryJitBuf *b, FjXmm a, FjXmm c) {
    fj_evex_rr(b, 1U, 1U, true, a, 0U, c);
    jb_u8(b, 0x2EU); jb_modrm_rr(b, a, c);
}

/* EVEX 128-bit FP bitwise ops for in-XMM abs/neg (AVX-512DQ + VL) */
static inline void fj_evex_vandps_xxm(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 0U, false, dst, s1, base, disp, 0x54U, 16);
}
static inline void fj_evex_vxorps_xxm(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 0U, false, dst, s1, base, disp, 0x57U, 16);
}
static inline void fj_evex_vandpd_xxm(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 1U, true, dst, s1, base, disp, 0x54U, 16);
}
static inline void fj_evex_vxorpd_xxm(IvoryJitBuf *b, FjXmm dst, FjXmm s1, JitReg base, int32_t disp) {
    fj_evex_mem(b, 1U, 1U, true, dst, s1, base, disp, 0x57U, 16);
}

/* EVEX 1-instruction FP class checks (AVX-512DQ + VL) */
static inline void fj_evex_vfpclassss_kx(IvoryJitBuf *b, FjKreg kd, FjXmm src, uint8_t imm8) {
    fj_evex_rr(b, 3U, 1U, false, kd, 0U, src);
    jb_u8(b, 0x67U); jb_modrm_rr(b, kd, src); jb_u8(b, imm8);
}
static inline void fj_evex_vfpclasssd_kx(IvoryJitBuf *b, FjKreg kd, FjXmm src, uint8_t imm8) {
    fj_evex_rr(b, 3U, 1U, true, kd, 0U, src);
    jb_u8(b, 0x67U); jb_modrm_rr(b, kd, src); jb_u8(b, imm8);
}
static inline void fj_evex_vfpclassps_km(IvoryJitBuf *b, FjKreg kd, JitReg base, int32_t disp, uint8_t imm8) {
    fj_evex_mem(b, 3U, 1U, false, kd, 0U, base, disp, 0x66U, 16);
    jb_u8(b, imm8);
}

/* VEX2 opmask ops (AVX-512DQ) */
static inline void fj_vex_kortestb(IvoryJitBuf *b, FjKreg k1, FjKreg k2) {
    fj_vex2(b, k1, 0U, false, 1U);
    jb_u8(b, 0x98U); jb_modrm_rr(b, k1, k2);
}
static inline void fj_vex_korb(IvoryJitBuf *b, FjKreg kd, FjKreg ks1, FjKreg ks2) {
    fj_vex2(b, kd, ks1, true, 1U);
    jb_u8(b, 0x45U); jb_modrm_rr(b, kd, ks2);
}
static inline void fj_vex_kmovb_rk(IvoryJitBuf *b, JitReg dst, FjKreg ksrc) {
    fj_vex2(b, (unsigned)dst, 0U, false, 1U);
    jb_u8(b, 0x93U); jb_modrm_rr(b, (unsigned)dst, ksrc);
}

/* ========================================================================== *
 * 2c. Baseline-Safe Runtime CPUID + XGETBV(0) + IVORY_ACCEL Capability Probe *
 * ========================================================================== */

typedef enum FpuJitMode {
    FPU_JIT_MODE_OFF      = 0,
    FPU_JIT_MODE_SSE2     = 1,
    FPU_JIT_MODE_AVX512VL = 2
} FpuJitMode;

static FpuJitMode fpu_jit_detect_mode(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && env[0] != '\0') {
        if (strcmp(env, "portable") == 0) {
            return FPU_JIT_MODE_OFF;
        }
        if (strcmp(env, "avx2") == 0 || strcmp(env, "baseline") == 0 ||
            strcmp(env, "sse2") == 0 || strcmp(env, "v3") == 0) {
            return FPU_JIT_MODE_SSE2;
        }
    }

    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid_max(0U, NULL) < 7U) {
        return FPU_JIT_MODE_SSE2;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return FPU_JIT_MODE_SSE2;
    }
    /* Leaf 1 ECX: XSAVE(26) | OSXSAVE(27) | AVX(28) */
    const uint32_t req_l1_ecx = (UINT32_C(1) << 26) | (UINT32_C(1) << 27) | (UINT32_C(1) << 28);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return FPU_JIT_MODE_SSE2;
    }

    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    /* XCR0: XMM(1)|YMM(2)|opmask(5)|ZMM_Hi256(6)|Hi16_ZMM(7) == 0xE6 */
    if ((xcr0_lo & UINT32_C(0xE6)) != UINT32_C(0xE6)) {
        return FPU_JIT_MODE_SSE2;
    }

    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* Leaf 7.0 EBX: AVX512F(16) | AVX512DQ(17) | AVX512VL(31) */
    const uint32_t req_l7_ebx = (UINT32_C(1) << 16) | (UINT32_C(1) << 17) | (UINT32_C(1) << 31);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return FPU_JIT_MODE_SSE2;
    }
    return FPU_JIT_MODE_AVX512VL;
}

/* ========================================================================== *
 * 3. Shared RX Stubs & W^X Slab Lifecycle                                    *
 * ========================================================================== */

static bool fpu_jit_emit_stubs(FpuJitState *jit) {
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FPU_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* 1. enter_fn(FpuJitCtx *ctx, const void *entry_code) */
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
    jit_sub_ri64(b, JREG_RSP, 40);
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_RBP, JREG_RCX);
    jit_mov_rr64(b, JREG_RAX, JREG_RDX);
#else
    jit_mov_rr64(b, JREG_RBP, JREG_RDI);
    jit_mov_rr64(b, JREG_RAX, JREG_RSI);
#endif
    jit_mov_rm64(b, JREG_RBX, JREG_RBP, FJ_CTX_FPU);
    jit_mov_rm64(b, JREG_R12, JREG_RBP, FJ_CTX_SPAD);
    jit_mov_rm64(b, JREG_R13, JREG_RBP, FJ_CTX_NORM);
    jit_mov_rm32(b, JREG_R14, JREG_RBP, FJ_CTX_REM);
    jit_mov_rm64(b, JREG_R15, JREG_RBP, FJ_CTX_ST_PACKED);
    jit_jmp_r(b, JREG_RAX);

    /* 2. Shared exit epilogue (IN: eax = pc, edx = exit_reason) */
    fj_align16(b);
    uint32_t off_epilogue = b->pos;
    jit_mov_mr64(b, JREG_RBP, FJ_CTX_NORM, JREG_R13);
    jit_mov_mr32(b, JREG_RBP, FJ_CTX_REM, JREG_R14);
    jit_mov_mr64(b, JREG_RBP, FJ_CTX_ST_PACKED, JREG_R15);
    jit_mov_mr32(b, JREG_RBP, FJ_CTX_PC, JREG_RAX);
    jit_mov_mr32(b, JREG_RBP, FJ_CTX_EXIT, JREG_RDX);
    jit_mov_ri32(b, JREG_RAX, 0U);
    jit_add_ri64(b, JREG_RSP, 40);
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

    /* 3. Exit stubs (IN: eax = pc) */
    fj_align16(b);
    uint32_t off_exit_budget = b->pos;
    jit_mov_ri32(b, JREG_RDX, FPU_JIT_EXIT_BUDGET);
    jit_patch_rel32(b, jit_jmp_rel32_ph(b), off_epilogue);

    fj_align16(b);
    uint32_t off_exit_low_budget = b->pos;
    jit_mov_ri32(b, JREG_RDX, FPU_JIT_EXIT_LOW_BUDGET);
    jit_patch_rel32(b, jit_jmp_rel32_ph(b), off_epilogue);

    fj_align16(b);
    uint32_t off_exit_compile = b->pos;
    jit_mov_ri32(b, JREG_RDX, FPU_JIT_EXIT_COMPILE);
    jit_patch_rel32(b, jit_jmp_rel32_ph(b), off_epilogue);

    fj_align16(b);
    uint32_t off_exit_bail = b->pos;
    jit_mov_ri32(b, JREG_RDX, FPU_JIT_EXIT_BAIL);
    jit_patch_rel32(b, jit_jmp_rel32_ph(b), off_epilogue);

    fj_align16(b);
    uint32_t off_exit_idle = b->pos;
    jit_mov_ri32(b, JREG_R14, 0U);
    jit_mov_ri32(b, JREG_RDX, FPU_JIT_EXIT_IDLE);
    jit_patch_rel32(b, jit_jmp_rel32_ph(b), off_epilogue);

    /* 4. stub_dispatch (IN: eax = target_pc 0..0xFFFF) */
    fj_align16(b);
    uint32_t off_dispatch = b->pos;
    jit_test_rr32(b, JREG_R14, JREG_R14);
    jit_patch_rel32(b, jit_jcc_rel32_ph(b, JCC_LE), off_exit_budget);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_SPAD_WORDS);
    jit_patch_rel32(b, jit_jcc_rel32_ph(b, JCC_AE), off_exit_bail);
    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
    fj_movzx_rm16_sib(b, JREG_RDX, JREG_RCX, JREG_RAX, 1U, FJ_JIT_PC_OFF);
    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    jit_patch_rel32(b, jit_jcc_rel32_ph(b, JCC_E), off_exit_compile);
    jit_shl_ri64(b, JREG_RDX, 4U);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, FJ_JIT_SLAB);
    jit_add_rr64(b, JREG_RDX, JREG_RCX);
    jit_jmp_r(b, JREG_RDX);

    /* 5. stub_materialize_st (CALL-invoked: converts r15 to tag=1 exact st_arith in r15d)
     *    CLOBBERS: rax, rcx. PRESERVES: rdx, r8..r14. */
    fj_align16(b);
    uint32_t off_materialize_st = b->pos;
    jit_mov_rr64(b, JREG_RAX, JREG_R15);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_cmp_ri32(b, JREG_RAX, 1);
    uint32_t j_already_exact = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, 2);
    uint32_t j_lazy_int = jit_jcc_rel32_ph(b, JCC_E);

    /* tag == 0: lazy f32 u32 */
    jit_mov_rr32(b, JREG_RCX, JREG_R15);
    jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
    uint32_t j_zero_f32 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_R15);
    jit_and_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 17U);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rr32(b, JREG_R15, JREG_RAX);
    fj_bts_ri64(b, JREG_R15, 32U);
    jit_ret(b);

    /* tag == 2: lazy int u32 */
    jit_patch_rel32(b, j_lazy_int, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R15);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_zero_int = jit_jcc_rel32_ph(b, JCC_E);
    jit_and_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 17U);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rr32(b, JREG_R15, JREG_RAX);
    fj_bts_ri64(b, JREG_R15, 32U);
    jit_ret(b);

    jit_patch_rel32(b, j_zero_f32, b->pos);
    jit_patch_rel32(b, j_zero_int, b->pos);
    jit_mov_ri32(b, JREG_R15, FPU_ST_Z);
    fj_bts_ri64(b, JREG_R15, 32U);
    jit_patch_rel32(b, j_already_exact, b->pos);
    jit_ret(b);

    fj_align16(b);
    if (b->oom || b->pos == 0U || b->pos > FPU_JIT_SLAB_BYTES) {
        return false;
    }

    if (!emu_os_jit_commit_rw(jit->slab, FPU_JIT_SLAB_BYTES)) {
        return false;
    }
    memcpy(jit->slab, jit->scratch, b->pos);
    if (FPU_JIT_SLAB_BYTES > b->pos) {
        memset(jit->slab + b->pos, 0xCCU, FPU_JIT_SLAB_BYTES - b->pos);
    }
    if (!emu_os_jit_protect_rx(jit->slab, FPU_JIT_SLAB_BYTES)) {
        return false;
    }

    jit->stub_end = b->pos;
    jit->slab_used = b->pos;
    void *ep = (void *)(jit->slab + off_enter);
    memcpy(&jit->enter_fn, &ep, sizeof(jit->enter_fn));
    jit->stub_dispatch        = jit->slab + off_dispatch;
    jit->stub_materialize_st  = jit->slab + off_materialize_st;
    jit->stub_exit_budget     = jit->slab + off_exit_budget;
    jit->stub_exit_low_budget = jit->slab + off_exit_low_budget;
    jit->stub_exit_bail       = jit->slab + off_exit_bail;
    jit->stub_exit_idle       = jit->slab + off_exit_idle;
    jit->stub_exit_compile    = jit->slab + off_exit_compile;
    return true;
}

static FpuJitState *fpu_jit_create(void) {
    FpuJitMode mode = fpu_jit_detect_mode();
    if (mode == FPU_JIT_MODE_OFF) {
        return NULL;
    }
    uint8_t *slab = (uint8_t *)emu_os_jit_reserve(FPU_JIT_SLAB_BYTES);
    if (slab == NULL) {
        return NULL;
    }
    FpuJitState *jit = (FpuJitState *)emu_aligned_alloc(64U, sizeof(FpuJitState));
    if (jit == NULL) {
        emu_os_jit_release(slab, FPU_JIT_SLAB_BYTES);
        return NULL;
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        jit->vec_255[i]     = UINT32_C(255);
        jit->vec_abs_f32[i] = UINT32_C(0x7FFFFFFF);
        jit->vec_sgn_f32[i] = UINT32_C(0x80000000);
        jit->vec_two_f32[i] = UINT32_C(0x40000000); /* 2.0f */
    }
    for (uint32_t i = 0U; i < 2U; i++) {
        jit->vec_abs_f64[i] = UINT64_C(0x7FFFFFFFFFFFFFFF);
        jit->vec_sgn_f64[i] = UINT64_C(0x8000000000000000);
        jit->vec_two_f64[i] = UINT64_C(0x4000000000000000); /* 2.0 */
    }
    jit->slab         = slab;
    jit->has_avx512vl = (mode == FPU_JIT_MODE_AVX512VL);
    if (!fpu_jit_emit_stubs(jit)) {
        emu_os_jit_release(slab, FPU_JIT_SLAB_BYTES);
        emu_aligned_free(jit);
        return NULL;
    }
    return jit;
}

static void fpu_jit_destroy(FpuJitState *jit) {
    if (jit == NULL) {
        return;
    }
    if (jit->slab != NULL) {
        emu_os_jit_release(jit->slab, FPU_JIT_SLAB_BYTES);
        jit->slab = NULL;
    }
    emu_aligned_free(jit);
}

static void fpu_jit_flush(FpuJitState *jit) {
    if (jit == NULL) {
        return;
    }
    jit->slab_used   = jit->stub_end;
    jit->max_code_pc = 0U;
    jit->num_spans   = 0U;
    jit->snap_used   = 0U;
    jit->num_patches = 0U;
    memset(jit->pc_off, 0, sizeof(jit->pc_off));
    memset(jit->code_bitmap, 0, sizeof(jit->code_bitmap));
}

/* Record [start, end) into packed snap_words[] + spans[] for fast L1-resident validation */
static bool fpu_jit_record_span(FpuJitState *jit, uint16_t start, uint16_t end,
                                const uint32_t *scratchpad) {
    if ((uint32_t)end > jit->max_code_pc) {
        jit->max_code_pc = (uint32_t)end;
    }
    /* Only snapshot words not already covered by an existing span */
    uint32_t w = start;
    while (w < end) {
        while (w < end && ((jit->code_bitmap[w >> 6] >> (w & 63U)) & 1U) != 0U) {
            w++;
        }
        if (w >= end) {
            break;
        }
        uint32_t run_s = w;
        while (w < end && ((jit->code_bitmap[w >> 6] >> (w & 63U)) & 1U) == 0U) {
            jit->code_bitmap[w >> 6] |= (UINT64_C(1) << (w & 63U));
            w++;
        }
        uint32_t run_len = w - run_s;
        if (jit->num_spans >= FPU_JIT_MAX_SPANS ||
            jit->snap_used + run_len > FPU_JIT_MAX_SNAP_WORDS) {
            return false;
        }
        uint32_t off = jit->snap_used;
        memcpy(&jit->snap_words[off], &scratchpad[run_s], run_len * sizeof(uint32_t));
        jit->snap_used += run_len;
        /* Coalesce with immediately preceding span if contiguous in both spad & snap_words */
        if (jit->num_spans > 0U &&
            jit->spans[jit->num_spans - 1U].end == (uint16_t)run_s &&
            jit->spans[jit->num_spans - 1U].snap_off +
                (uint32_t)(jit->spans[jit->num_spans - 1U].end -
                           jit->spans[jit->num_spans - 1U].start) == off) {
            jit->spans[jit->num_spans - 1U].end = (uint16_t)w;
        } else {
            jit->spans[jit->num_spans].start    = (uint16_t)run_s;
            jit->spans[jit->num_spans].end      = (uint16_t)w;
            jit->spans[jit->num_spans].snap_off = off;
            jit->num_spans++;
        }
    }
    return true;
}

static inline void fpu_jit_validate_code(FpuJitState *jit, const uint32_t *scratchpad) {
    uint32_t n = jit->num_spans;
    const uint32_t *snap_base = jit->snap_words;
    __m128i vdiff = _mm_setzero_si128();
    uint32_t diff32 = 0U;
    for (uint32_t i = 0U; i < n; i++) {
        const uint32_t *sp = &scratchpad[jit->spans[i].start];
        const uint32_t *sn = &snap_base[jit->spans[i].snap_off];
        uint32_t len = (uint32_t)(jit->spans[i].end - jit->spans[i].start);
        if (len == 1U) {
            diff32 |= (sp[0] ^ sn[0]);
            continue;
        }
        uint32_t k = 0U;
        for (; k + 4U <= len; k += 4U) {
            __m128i a = _mm_loadu_si128((const __m128i *)(const void *)&sp[k]);
            __m128i b = _mm_loadu_si128((const __m128i *)(const void *)&sn[k]);
            vdiff = _mm_or_si128(vdiff, _mm_xor_si128(a, b));
        }
        for (; k < len; k++) {
            diff32 |= (sp[k] ^ sn[k]);
        }
    }
    int vmask = _mm_movemask_epi8(_mm_cmpeq_epi8(vdiff, _mm_setzero_si128()));
    if (FT_UNLIKELY(vmask != 0xFFFF || diff32 != 0U)) {
        fpu_jit_flush(jit);
    }
}

/* ========================================================================== *
 * 4. Basic-Block Compiler (SSE2 FP32/FP64, Int, LD/ST, Control Flow)         *
 * ========================================================================== */

typedef struct FjReloc {
    uint32_t patch_off;
    uint8_t *target;
} FjReloc;

typedef struct FjBailSite {
    uint32_t patch_off;
    uint16_t snap_idx;
    uint16_t _pad;
} FjBailSite;

typedef struct FjBailSnap {
    uint16_t insn_idx;
    uint16_t prefix_cost;
    int8_t   dirty_xmm[FPU_REG_COUNT];
} FjBailSnap;

typedef struct FjColdTarget {
    uint32_t patch_off;
    uint16_t target_pc;
    uint16_t _pad;
} FjColdTarget;

typedef struct FjBlockCtx {
    FpuJitState *jit;
    IvoryJitBuf *b;
    uint16_t     start_pc;
    bool         has_avx512vl;
    bool         cur_st_live;
    uint32_t     num_insns;
    uint32_t     total_cost;
    uint32_t     prefix_cost;
    uint32_t     cur_insn;
    uint64_t     known_norm;
    uint64_t     cur_norm_live;
    int          known_st_tag; /* -1=unknown, 0=lazy f32, 1=exact st_arith, 2=lazy int */

    /* Wave 4 baseline SSE2 4-slot write-through XMM cache (xmm2..xmm5) */
    int8_t       xcache[4];    /* xmm2..xmm5 -> FPU reg slot 0..37, or -1 if empty */
    uint8_t      xcache_rr;

    /* Wave 5 EVEX 20-slot write-back XMM cache (xmm16..xmm31 + xmm2..xmm5) */
    int8_t       reg_xmm[FPU_REG_COUNT];
    uint8_t      reg_dirty[FPU_REG_COUNT];
    uint32_t     xmm_lru[FJ_EVEX_POOL_SIZE];
    uint32_t     xmm_tick;
    FjBailSnap   bail_snaps[FPU_JIT_MAX_BAILS];
    uint32_t     num_bail_snaps;

    /* Wave 5 EVEX 3-slot write-through GPR forwarding cache (rsi, rdi, r11) */
    int8_t       gcache_reg[3];
    uint8_t      gcache_rr;

    FjReloc      relocs[FPU_JIT_MAX_RELOCS];
    uint32_t     num_relocs;

    FjBailSite   bails[FPU_JIT_MAX_BAILS];
    uint32_t     num_bails;

    FjColdTarget colds[FPU_JIT_MAX_COLD_JMPS];
    uint32_t     num_colds;
} FjBlockCtx;

static inline void fj_xcache_invalidate_all(FjBlockCtx *bc) {
    bc->xcache[0] = -1;
    bc->xcache[1] = -1;
    bc->xcache[2] = -1;
    bc->xcache[3] = -1;
}

static inline void fj_xcache_invalidate_reg(FjBlockCtx *bc, uint8_t reg) {
    for (uint32_t i = 0U; i < 4U; i++) {
        if (bc->xcache[i] == (int8_t)reg) {
            bc->xcache[i] = -1;
        }
    }
}

static inline int fj_xcache_find(const FjBlockCtx *bc, uint8_t reg) {
    for (uint32_t i = 0U; i < 4U; i++) {
        if (bc->xcache[i] == (int8_t)reg) {
            return (int)(FJ_XMM2 + i);
        }
    }
    return -1;
}

static inline void fj_xcache_assign(FjBlockCtx *bc, uint8_t reg, FjXmm src_xmm) {
    uint32_t slot = 4U;
    for (uint32_t i = 0U; i < 4U; i++) {
        if (bc->xcache[i] == (int8_t)reg) {
            slot = i;
            break;
        }
    }
    if (slot == 4U) {
        for (uint32_t i = 0U; i < 4U; i++) {
            if (bc->xcache[i] < 0) {
                slot = i;
                break;
            }
        }
    }
    if (slot == 4U) {
        slot = bc->xcache_rr & 3U;
        bc->xcache_rr++;
    }
    fj_movaps_xx(bc->b, (FjXmm)(FJ_XMM2 + slot), src_xmm);
    bc->xcache[slot] = (int8_t)reg;
}

/* --- Wave 5 EVEX 3-Slot Write-Through GPR Forwarding Cache (rsi, rdi, r11) --- */

static const JitReg k_fj_gcache_regs[3] = { JREG_RSI, JREG_RDI, JREG_R11 };

static inline void fj_gcache_invalidate_all(FjBlockCtx *bc) {
    bc->gcache_reg[0] = -1;
    bc->gcache_reg[1] = -1;
    bc->gcache_reg[2] = -1;
    bc->gcache_rr     = 0U;
}

static inline void fj_gcache_invalidate(FjBlockCtx *bc, uint8_t r) {
    for (uint32_t i = 0U; i < 3U; i++) {
        if (bc->gcache_reg[i] == (int8_t)r) {
            bc->gcache_reg[i] = -1;
        }
    }
}

static inline int fj_gcache_find(const FjBlockCtx *bc, uint8_t r) {
    if (!bc->has_avx512vl) {
        return -1;
    }
    for (uint32_t i = 0U; i < 3U; i++) {
        if (bc->gcache_reg[i] == (int8_t)r) {
            return (int)k_fj_gcache_regs[i];
        }
    }
    return -1;
}

static inline void fj_gcache_store(FjBlockCtx *bc, uint8_t r, JitReg src) {
    if (!bc->has_avx512vl) {
        return;
    }
    uint32_t slot = 3U;
    for (uint32_t i = 0U; i < 3U; i++) {
        if (bc->gcache_reg[i] == (int8_t)r) {
            slot = i;
            break;
        }
    }
    if (slot == 3U) {
        for (uint32_t i = 0U; i < 3U; i++) {
            if (bc->gcache_reg[i] < 0) {
                slot = i;
                break;
            }
        }
    }
    if (slot == 3U) {
        slot = bc->gcache_rr % 3U;
        bc->gcache_rr++;
    }
    jit_mov_rr32(bc->b, k_fj_gcache_regs[slot], src);
    bc->gcache_reg[slot] = (int8_t)r;
}

/* --- Wave 5 EVEX 20-Slot Write-Back XMM Cache (xmm16..31 + xmm2..5) --- */

static inline void fj_evex_cache_init(FjBlockCtx *bc) {
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        bc->reg_xmm[r]   = -1;
        bc->reg_dirty[r] = 0U;
    }
    for (uint32_t p = 0U; p < FJ_EVEX_POOL_SIZE; p++) {
        bc->xmm_lru[p] = 0U;
    }
    bc->xmm_tick = 0U;
    fj_gcache_invalidate_all(bc);
}

static inline void fj_evex_touch_xmm(FjBlockCtx *bc, FjXmm x) {
    for (uint32_t p = 0U; p < FJ_EVEX_POOL_SIZE; p++) {
        if (k_fj_evex_pool[p] == x) {
            bc->xmm_lru[p] = ++bc->xmm_tick;
            return;
        }
    }
}

/* Flush single dirty FPU reg to fpu->reg_hi[r] (keeps clean copy in XMM cache). */
static inline void fj_evex_flush_reg(FjBlockCtx *bc, uint8_t r) {
    if (!bc->has_avx512vl) {
        return;
    }
    if (bc->reg_dirty[r] != 0U && bc->reg_xmm[r] >= 0) {
        fj_evex_vmovss_mx(bc->b, JREG_RBX, FJ_REG_HI(r), (FjXmm)bc->reg_xmm[r]);
        bc->reg_dirty[r] = 0U;
    }
}

/* Flush all dirty FPU regs to fpu->reg_hi[] (called before block exit / terminators). */
static inline void fj_evex_flush_all_dirty(FjBlockCtx *bc) {
    if (!bc->has_avx512vl) {
        return;
    }
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        if (bc->reg_dirty[r] != 0U && bc->reg_xmm[r] >= 0) {
            fj_evex_vmovss_mx(bc->b, JREG_RBX, FJ_REG_HI(r), (FjXmm)bc->reg_xmm[r]);
            bc->reg_dirty[r] = 0U;
        }
    }
}

/* Discard FPU reg from XMM cache (called after overwriting memory via int/F64/LD). */
static inline void fj_evex_discard_reg(FjBlockCtx *bc, uint8_t r) {
    fj_gcache_invalidate(bc, r);
    if (!bc->has_avx512vl) {
        fj_xcache_invalidate_reg(bc, r);
        return;
    }
    bc->reg_xmm[r]   = -1;
    bc->reg_dirty[r] = 0U;
}

/* Allocate a physical XMM register from the 20-reg volatile pool (not in pinned_xmm_mask).
 * Guarantees zero clobbering of any live/dirty register; flushes evicted dirty regs first. */
static FjXmm fj_evex_alloc_pool_slot(FjBlockCtx *bc, uint32_t pinned_xmm_mask) {
    uint32_t in_use = pinned_xmm_mask;
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        if (bc->reg_xmm[r] >= 0) {
            in_use |= (UINT32_C(1) << (uint32_t)bc->reg_xmm[r]);
        }
    }
    /* Pass 1: Completely free unreferenced pool slot (0 insns) */
    for (uint32_t p = 0U; p < FJ_EVEX_POOL_SIZE; p++) {
        FjXmm x = k_fj_evex_pool[p];
        if (((in_use >> x) & 1U) == 0U) {
            bc->xmm_lru[p] = ++bc->xmm_tick;
            return x;
        }
    }
    /* Pass 2: Unpinned clean LRU slot (0 stores) */
    uint32_t dirty_mask = 0U;
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        if (bc->reg_dirty[r] != 0U && bc->reg_xmm[r] >= 0) {
            dirty_mask |= (UINT32_C(1) << (uint32_t)bc->reg_xmm[r]);
        }
    }
    uint32_t best_p   = FJ_EVEX_POOL_SIZE;
    uint32_t best_lru = UINT32_MAX;
    for (uint32_t p = 0U; p < FJ_EVEX_POOL_SIZE; p++) {
        FjXmm x = k_fj_evex_pool[p];
        if (((pinned_xmm_mask >> x) & 1U) != 0U) continue;
        if (((dirty_mask >> x) & 1U) != 0U) continue;
        if (bc->xmm_lru[p] < best_lru) {
            best_lru = bc->xmm_lru[p];
            best_p   = p;
        }
    }
    /* Pass 3: Unpinned dirty LRU slot (flush dirty regs before reuse) */
    if (best_p == FJ_EVEX_POOL_SIZE) {
        for (uint32_t p = 0U; p < FJ_EVEX_POOL_SIZE; p++) {
            FjXmm x = k_fj_evex_pool[p];
            if (((pinned_xmm_mask >> x) & 1U) != 0U) continue;
            if (bc->xmm_lru[p] < best_lru) {
                best_lru = bc->xmm_lru[p];
                best_p   = p;
            }
        }
    }
    FjXmm x = k_fj_evex_pool[best_p];
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        if (bc->reg_xmm[r] == (int8_t)x) {
            if (bc->reg_dirty[r] != 0U) {
                fj_evex_vmovss_mx(bc->b, JREG_RBX, FJ_REG_HI(r), x);
                bc->reg_dirty[r] = 0U;
            }
            bc->reg_xmm[r] = -1;
        }
    }
    bc->xmm_lru[best_p] = ++bc->xmm_tick;
    return x;
}

/* Ensure FPU reg `r` is loaded into the EVEX 20-reg XMM cache and return its XMM reg. */
static FjXmm fj_evex_load_f32(FjBlockCtx *bc, uint8_t r, uint32_t pinned_xmm_mask) {
    if (bc->reg_xmm[r] >= 0) {
        FjXmm x = (FjXmm)bc->reg_xmm[r];
        fj_evex_touch_xmm(bc, x);
        return x;
    }
    FjXmm x = fj_evex_alloc_pool_slot(bc, pinned_xmm_mask);
    fj_evex_vmovss_xm(bc->b, x, JREG_RBX, FJ_REG_HI(r));
    bc->reg_xmm[r]   = (int8_t)x;
    bc->reg_dirty[r] = 0U;
    return x;
}

/* Bind FPU reg `r` to physical XMM `x` (dirty write-back) */
static inline void fj_evex_bind_dirty(FjBlockCtx *bc, uint8_t r, FjXmm x) {
    fj_gcache_invalidate(bc, r);
    bc->reg_xmm[r]   = (int8_t)x;
    bc->reg_dirty[r] = 1U;
    fj_evex_touch_xmm(bc, x);
}

/* Load 32-bit integer value of FPU reg `r` into `dst`, using gcache / XMM / memory */
static inline void fj_evex_load_i32(FjBlockCtx *bc, JitReg dst, uint8_t r) {
    int g = fj_gcache_find(bc, r);
    if (g >= 0) {
        jit_mov_rr32(bc->b, dst, (JitReg)g);
        return;
    }
    if (bc->has_avx512vl && bc->reg_xmm[r] >= 0) {
        fj_evex_vmovd_rx(bc->b, dst, (FjXmm)bc->reg_xmm[r]);
        return;
    }
    jit_mov_rm32(bc->b, dst, JREG_RBX, FJ_REG_HI(r));
}

static void fj_add_reloc(FjBlockCtx *bc, uint32_t patch_off, uint8_t *target) {
    if (bc->num_relocs < FPU_JIT_MAX_RELOCS) {
        bc->relocs[bc->num_relocs].patch_off = patch_off;
        bc->relocs[bc->num_relocs].target    = target;
        bc->num_relocs++;
    } else {
        bc->b->oom = true;
    }
}

static void fj_add_bail(FjBlockCtx *bc, uint32_t patch_off) {
    if (bc->num_bails >= FPU_JIT_MAX_BAILS) {
        bc->b->oom = true;
        return;
    }
    int8_t cur_dirty[FPU_REG_COUNT];
    for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
        cur_dirty[r] = (bc->has_avx512vl && bc->reg_dirty[r] != 0U) ? bc->reg_xmm[r] : -1;
    }
    uint32_t snap_idx = UINT32_MAX;
    for (uint32_t s = bc->num_bail_snaps; s > 0U; s--) {
        const FjBailSnap *sn = &bc->bail_snaps[s - 1U];
        if (sn->insn_idx != (uint16_t)bc->cur_insn) {
            break;
        }
        if (memcmp(sn->dirty_xmm, cur_dirty, FPU_REG_COUNT) == 0) {
            snap_idx = s - 1U;
            break;
        }
    }
    if (snap_idx == UINT32_MAX) {
        if (bc->num_bail_snaps >= FPU_JIT_MAX_BAILS) {
            bc->b->oom = true;
            return;
        }
        snap_idx = bc->num_bail_snaps++;
        FjBailSnap *sn  = &bc->bail_snaps[snap_idx];
        sn->insn_idx    = (uint16_t)bc->cur_insn;
        sn->prefix_cost = (uint16_t)bc->prefix_cost;
        memcpy(sn->dirty_xmm, cur_dirty, FPU_REG_COUNT);
    }
    bc->bails[bc->num_bails].patch_off = patch_off;
    bc->bails[bc->num_bails].snap_idx  = (uint16_t)snap_idx;
    bc->bails[bc->num_bails]._pad      = 0U;
    bc->num_bails++;
}

static void fj_add_cold_target(FjBlockCtx *bc, uint32_t patch_off, uint16_t target_pc) {
    if (bc->num_colds < FPU_JIT_MAX_COLD_JMPS) {
        bc->colds[bc->num_colds].patch_off = patch_off;
        bc->colds[bc->num_colds].target_pc = target_pc;
        bc->colds[bc->num_colds]._pad      = 0U;
        bc->num_colds++;
    } else {
        bc->b->oom = true;
    }
}

/* Emit jump/jcc to static PC (direct self-loop, direct compiled target, or patchable cold target) */
static void fj_emit_branch_to_pc(FjBlockCtx *bc, bool is_jcc, JitCC cc, uint16_t target_pc) {
    IvoryJitBuf *b = bc->b;
    uint32_t ph = is_jcc ? jit_jcc_rel32_ph(b, cc) : jit_jmp_rel32_ph(b);
    if (target_pc == bc->start_pc) {
        jit_patch_rel32(b, ph, 0U);
    } else if (target_pc < FT_SPAD_WORDS && bc->jit->pc_off[target_pc] != 0U) {
        uint8_t *dst = bc->jit->slab + ((uint32_t)bc->jit->pc_off[target_pc] << 4);
        fj_add_reloc(bc, ph, dst);
    } else {
        fj_add_cold_target(bc, ph, target_pc);
    }
}

/* Check all bits in `need_mask` are 1 in r13 (norm_mask); bail if any is 0.
 * Clobbers: rax (only if 2+ low bits need checking). */
static void fj_emit_check_norm_mask(FjBlockCtx *bc, uint64_t need_mask) {
    IvoryJitBuf *b = bc->b;
    need_mask &= ~bc->known_norm;
    if (need_mask == 0U) {
        return;
    }
    uint32_t lo = (uint32_t)(need_mask & UINT64_C(0x7FFFFFFF));
    uint64_t hi = need_mask & ~UINT64_C(0x7FFFFFFF);

    if (lo != 0U) {
        if ((lo & (lo - 1U)) == 0U) {
            /* Single bit: 1-insn bt r13, bit */
            uint8_t bit = 0U;
            while (((lo >> bit) & 1U) == 0U) bit++;
            jit_bt_ri64(b, JREG_R13, bit);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_AE)); /* JNC -> bit was 0 */
        } else {
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
            jit_and_ri32(b, JREG_RAX, (int32_t)lo);
            jit_cmp_ri32(b, JREG_RAX, (int32_t)lo);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
        }
    }
    while (hi != 0U) {
        uint8_t bit = 31U;
        while (bit < 64U && ((hi >> bit) & 1U) == 0U) bit++;
        jit_bt_ri64(b, JREG_R13, bit);
        fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_AE)); /* JNC -> bit was 0 */
        hi &= ~(UINT64_C(1) << bit);
    }
}

/* Check f32 bits in `val_reg` are normal or +/-0.0f; bail if denorm/Inf/NaN.
 * Clobbers: r8, r9. Preserves: val_reg (typically rax or rdx). */
static void fj_emit_check_f32_norm(FjBlockCtx *bc, JitReg val_reg) {
    IvoryJitBuf *b = bc->b;
    jit_lea_sib32(b, JREG_R8, val_reg, val_reg, 0U, 0); /* r8d = val << 1 (drops sign) */
    jit_lea_disp32(b, JREG_R9, JREG_R8, -1);
    jit_cmp_ri32(b, JREG_R9, 0x00FFFFFF);
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_ri32(b, JREG_R8, (int32_t)UINT32_C(0xFF000000));
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_AE));
}

/* Check f64 bits in `val_reg` (64-bit) are normal or +/-0.0; bail if denorm/Inf/NaN.
 * Clobbers: r8, r9, r10. Preserves: val_reg. */
static void fj_emit_check_f64_norm(FjBlockCtx *bc, JitReg val_reg) {
    IvoryJitBuf *b = bc->b;
    jit_mov_rr64(b, JREG_R8, val_reg);
    jit_shl_ri64(b, JREG_R8, 1U);
    jit_shr_ri64(b, JREG_R8, 1U);
    jit_lea_disp64(b, JREG_R9, JREG_R8, -1);
    jit_mov_ri64(b, JREG_R10, UINT64_C(0x000FFFFFFFFFFFFF));
    jit_cmp_rr64(b, JREG_R9, JREG_R10);
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_ri64(b, JREG_R10, UINT64_C(0x7FF0000000000000));
    jit_cmp_rr64(b, JREG_R8, JREG_R10);
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_AE));
}

/* Set bits in r13 (norm_mask) that are not already in known_norm */
static void fj_emit_set_norm_bits(FjBlockCtx *bc, uint64_t set_mask) {
    IvoryJitBuf *b = bc->b;
    uint64_t delta = set_mask & ~bc->known_norm;
    if (delta == 0U) {
        return;
    }
    uint32_t lo = (uint32_t)(delta & UINT64_C(0x7FFFFFFF));
    uint64_t hi = delta & ~UINT64_C(0x7FFFFFFF);
    if (lo != 0U) {
        if ((lo & (lo - 1U)) == 0U) {
            uint8_t bit = 0U;
            while (((lo >> bit) & 1U) == 0U) bit++;
            fj_bts_ri64(b, JREG_R13, bit);
        } else {
            jit_or_ri64(b, JREG_R13, (int32_t)lo);
        }
    }
    while (hi != 0U) {
        uint8_t bit = 31U;
        while (bit < 64U && ((hi >> bit) & 1U) == 0U) bit++;
        fj_bts_ri64(b, JREG_R13, bit);
        hi &= ~(UINT64_C(1) << bit);
    }
    bc->known_norm |= set_mask;
}

/* Clear bits in r13 (norm_mask), skipping dead bits in EVEX mode */
static void fj_emit_clr_norm_bits(FjBlockCtx *bc, uint64_t clr_mask) {
    IvoryJitBuf *b = bc->b;
    bc->known_norm &= ~clr_mask;
    clr_mask &= bc->cur_norm_live;
    if (clr_mask == 0U) {
        return;
    }
    uint32_t lo = (uint32_t)(clr_mask & UINT64_C(0x7FFFFFFF));
    uint64_t hi = clr_mask & ~UINT64_C(0x7FFFFFFF);
    if (lo != 0U) {
        if ((lo & (lo - 1U)) == 0U) {
            uint8_t bit = 0U;
            while (((lo >> bit) & 1U) == 0U) bit++;
            fj_btr_ri64(b, JREG_R13, bit);
        } else {
            jit_and_ri64(b, JREG_R13, (int32_t)(~lo));
        }
    }
    while (hi != 0U) {
        uint8_t bit = 31U;
        while (bit < 64U && ((hi >> bit) & 1U) == 0U) bit++;
        fj_btr_ri64(b, JREG_R13, bit);
        hi &= ~(UINT64_C(1) << bit);
    }
}

/* 1-instruction EVEX vfpclassss guard: bail if `x` is denorm/Inf/NaN (0 XMM->GPR crossings!) */
static inline void fj_evex_check_f32_norm(FjBlockCtx *bc, FjXmm x) {
    IvoryJitBuf *b = bc->b;
    fj_evex_vfpclassss_kx(b, FJ_K1, x, FJ_FPCLASS_NOT_NORM_OR_ZERO);
    fj_vex_kortestb(b, FJ_K1, FJ_K1);
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
}

/* 1-instruction EVEX vfpclasssd guard: bail if `x` is denorm/Inf/NaN */
static inline void fj_evex_check_f64_norm(FjBlockCtx *bc, FjXmm x) {
    IvoryJitBuf *b = bc->b;
    fj_evex_vfpclasssd_kx(b, FJ_K1, x, FJ_FPCLASS_NOT_NORM_OR_ZERO);
    fj_vex_kortestb(b, FJ_K1, FJ_K1);
    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
}

/* EVEX 4-wide load [base+disp] -> reg_hi[rd..rd+3] + 1-insn vfpclassps norm_mask update
 * (preserves ALL other registers in the 20-slot XMM cache!). Clobbers: rax. */
static void fj_emit_ld4_evex(FjBlockCtx *bc, JitReg base, int32_t disp, uint8_t rd) {
    IvoryJitBuf *b = bc->b;
    for (uint32_t k = 0U; k < 4U; k++) {
        fj_evex_discard_reg(bc, (uint8_t)(rd + k));
        jit_mov_rm32(b, JREG_RAX, base, disp + (int32_t)(k * 4U));
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd + k), JREG_RAX);
    }
    uint64_t bits4 = UINT64_C(0xF) << rd;
    if ((bc->cur_norm_live & bits4) != 0U) {
        fj_evex_vfpclassps_km(b, FJ_K1, base, disp, FJ_FPCLASS_NOT_NORM_OR_ZERO);
        fj_vex_kmovb_rk(b, JREG_RAX, FJ_K1);
        jit_xor_ri32(b, JREG_RAX, 0x0F); /* invert bad-mask -> 4-bit normal_or_zero mask */
        jit_and_ri64(b, JREG_R13, (int32_t)(~(UINT32_C(0xF) << rd)));
        if (rd != 0U) {
            jit_shl_ri64(b, JREG_RAX, rd);
        }
        jit_or_rr64(b, JREG_R13, JREG_RAX);
    }
    bc->known_norm &= ~bits4;
}

/* EVEX 1-word norm_mask update directly from XMM via vfpclassss. Clobbers: rax. */
static void fj_emit_update_norm_bit_from_xmm(FjBlockCtx *bc, FjXmm src_x, uint8_t bit_idx) {
    IvoryJitBuf *b = bc->b;
    if (((bc->cur_norm_live >> bit_idx) & 1U) != 0U) {
        fj_evex_vfpclassss_kx(b, FJ_K1, src_x, FJ_FPCLASS_NOT_NORM_OR_ZERO);
        fj_vex_kmovb_rk(b, JREG_RAX, FJ_K1);
        jit_xor_ri32(b, JREG_RAX, 1); /* 1 iff normal_or_zero */
        fj_btr_ri64(b, JREG_R13, bit_idx);
        if (bit_idx != 0U) {
            jit_shl_ri64(b, JREG_RAX, bit_idx);
        }
        jit_or_rr64(b, JREG_R13, JREG_RAX);
    }
    bc->known_norm &= ~(UINT64_C(1) << bit_idx);
}

/* SSE2 4-wide load [base+disp] -> reg_hi[rd..rd+3] (4x32B stores for 0-stall 4B forwarding)
 * + parallel 4-lane SSE2 norm_mask update. Clobbers: rax, rcx, rdx, xmm0..xmm5. */
static void fj_emit_ld4_sse2(FjBlockCtx *bc, JitReg base, int32_t disp, uint8_t rd) {
    IvoryJitBuf *b = bc->b;
    fj_xcache_invalidate_all(bc);
    fj_movdqu_xm(b, FJ_XMM0, base, disp);
    for (uint32_t k = 0U; k < 4U; k++) {
        jit_mov_rm32(b, JREG_RAX, base, disp + (int32_t)(k * 4U));
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd + k), JREG_RAX);
    }
    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
    fj_movdqa_xx(b, FJ_XMM1, FJ_XMM0);
    fj_paddd_xx(b, FJ_XMM1, FJ_XMM1);             /* xmm1 = x << 1 (drops sign) */
    fj_pxor_xx(b, FJ_XMM2, FJ_XMM2);              /* xmm2 = 0 */
    fj_movdqa_xx(b, FJ_XMM3, FJ_XMM1);
    fj_psrld_xi(b, FJ_XMM3, 24U);                 /* xmm3 = exp (0..255) */
    fj_pcmpeqd_xx(b, FJ_XMM1, FJ_XMM2);           /* xmm1 = (mag == 0) */
    fj_movdqa_xx(b, FJ_XMM4, FJ_XMM3);
    fj_pcmpgtd_xx(b, FJ_XMM4, FJ_XMM2);           /* xmm4 = (exp > 0) */
    fj_movdqa_xm(b, FJ_XMM5, JREG_RCX, FJ_JIT_VEC_255);
    fj_pcmpgtd_xx(b, FJ_XMM5, FJ_XMM3);           /* xmm5 = (255 > exp) */
    fj_pand_xx(b, FJ_XMM4, FJ_XMM5);              /* xmm4 = normal */
    fj_por_xx(b, FJ_XMM1, FJ_XMM4);               /* xmm1 = normal_or_zero */
    fj_movmskps_rx(b, JREG_RAX, FJ_XMM1);         /* eax = 4-bit mask */
    jit_and_ri64(b, JREG_R13, (int32_t)(~(UINT32_C(0xF) << rd)));
    if (rd != 0U) {
        jit_shl_ri64(b, JREG_RAX, rd);
    }
    jit_or_rr64(b, JREG_R13, JREG_RAX);
    bc->known_norm &= ~(UINT64_C(0xF) << rd);
}

/* Branchless: set bit `bit_idx` of r13 to fpu_u32_is_normal_or_zero(val_reg).
 * Clobbers: rcx, rdx. Preserves: val_reg (e.g. rax). */
static void fj_emit_update_norm_bit_from_u32(FjBlockCtx *bc, JitReg val_reg, uint8_t bit_idx) {
    IvoryJitBuf *b = bc->b;
    jit_lea_sib32(b, JREG_RCX, val_reg, val_reg, 0U, 0);
    jit_lea_disp32(b, JREG_RDX, JREG_RCX, -1);
    jit_cmp_ri32(b, JREG_RDX, 0x00FFFFFF);
    fj_setcc_r8(b, JCC_AE, JREG_RDX);
    jit_cmp_ri32(b, JREG_RCX, (int32_t)UINT32_C(0xFF000000));
    fj_setcc_r8(b, JCC_B, JREG_RCX);
    jit_and_rr32(b, JREG_RDX, JREG_RCX);
    jit_and_ri32(b, JREG_RDX, 1); /* edx = 0 or 1 */
    fj_btr_ri64(b, JREG_R13, bit_idx);
    if (bit_idx != 0U) {
        jit_shl_ri64(b, JREG_RDX, bit_idx);
    }
    jit_or_rr64(b, JREG_R13, JREG_RDX);
    bc->known_norm &= ~(UINT64_C(1) << bit_idx);
}

/* Load 64-bit register slot `idx` into `dst64` (hi32<<32 | lo32). Clobbers rcx (if dst != rcx). */
static void fj_emit_load_slot64(IvoryJitBuf *b, JitReg dst64, JitReg tmp, uint8_t idx) {
    jit_mov_rm32(b, dst64, JREG_RBX, FJ_REG_HI(idx));
    jit_shl_ri64(b, dst64, 32U);
    jit_mov_rm32(b, tmp, JREG_RBX, FJ_REG_LO(idx));
    jit_or_rr64(b, dst64, tmp);
}

/* Store 64-bit value `val64` into register slot `idx`. Clobbers `tmp`. */
static void fj_emit_store_slot64(IvoryJitBuf *b, uint8_t idx, JitReg val64, JitReg tmp) {
    jit_mov_mr32(b, JREG_RBX, FJ_REG_LO(idx), val64);
    jit_mov_rr64(b, tmp, val64);
    jit_shr_ri64(b, tmp, 32U);
    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(idx), tmp);
}

/* Emit exact st_arith from f64 result in `ur64` into r15 (tag=1). Clobbers rax, rcx. */
static void fj_emit_f64_status(FjBlockCtx *bc, JitReg ur64) {
    IvoryJitBuf *b = bc->b;
    jit_mov_rr64(b, JREG_RAX, ur64);
    jit_shl_ri64(b, JREG_RAX, 1U);
    uint32_t j_zero = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr64(b, JREG_RAX, ur64);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 17U);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    uint32_t j_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_zero, b->pos);
    jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
    jit_patch_rel32(b, j_done, b->pos);
    jit_mov_rr32(b, JREG_R15, JREG_RAX);
    fj_bts_ri64(b, JREG_R15, 32U);
    bc->known_st_tag = 1;
}

/* Emit fpu_stack_push(fpu, ret_addr16). Clobbers rax, rcx. */
static void fj_emit_stack_push(IvoryJitBuf *b, uint16_t ret_addr) {
    uint32_t entry = ((uint32_t)ret_addr & UINT32_C(0x1FFFF)) | UINT32_C(0x80000000);
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0));
    jit_test_ri32(b, JREG_RAX, UINT32_C(0x80000000));
    uint32_t j_s0_empty = jit_jcc_rel32_ph(b, JCC_E);
    jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0), JREG_RAX);
    jit_mov_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD1), entry);
    uint32_t j_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_s0_empty, b->pos);
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD1));
    jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD1), JREG_RCX);
    jit_mov_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0), entry);
    jit_patch_rel32(b, j_done, b->pos);
}

/* Emit fpu_stack_pop(fpu) -> eax (0..0xFFFF). Clobbers rcx. */
static void fj_emit_stack_pop(IvoryJitBuf *b) {
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD1));
    jit_test_ri32(b, JREG_RAX, UINT32_C(0x80000000));
    uint32_t j_s1_empty = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD1), JREG_RCX);
    fj_or_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0), UINT32_C(0x80000000));
    jit_and_ri32(b, JREG_RAX, 0xFFFF);
    uint32_t j_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_s1_empty, b->pos);
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0));
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_SUBADD0), JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 0xFFFF);
    jit_patch_rel32(b, j_done, b->pos);
}

/* Extended SP FP ops decoded from FPU_UOP_FPU_SLOW for native SSE2 emission */
typedef enum FjSlowExtKind {
    FJ_EXT_NONE = 0,
    FJ_EXT_F32_SQRT,
    FJ_EXT_F32_DIV,
    FJ_EXT_F32_FTOI,
    FJ_EXT_F32_ITOF,
    FJ_EXT_F32_UTOF,
    FJ_EXT_INT_PASS_CTRL
} FjSlowExtKind;

typedef struct FjSlowExtOp {
    FjSlowExtKind kind;
    uint8_t       rd;
    uint8_t       src_a;
    uint8_t       src_b;
    uint8_t       va;
    uint8_t       ny;
} FjSlowExtOp;

static FjSlowExtOp fj_decode_slow_ext(uint32_t w) {
    FjSlowExtOp op;
    memset(&op, 0, sizeof(op));
    uint32_t hi4 = (w >> 28) & 0x0FU;
    if (hi4 > 2U || (((w >> 10) & 1U) != 0U)) {
        return op;
    }
    uint8_t type3  = (uint8_t)((w >> 7) & 7U);
    uint8_t rd5    = (uint8_t)((w >> 15) & 0x1FU);
    uint8_t ra4    = (uint8_t)((w >> 24) & 0x0FU);
    uint8_t rb4    = (uint8_t)((w >> 20) & 0x0FU);
    uint8_t sel_op = (uint8_t)((w >> 11) & 0x0FU);
    uint8_t grp    = (uint8_t)((w >> 5) & 3U);

    op.rd = rd5;
    op.va = (uint8_t)((w >> 4) & 1U);
    op.ny = (uint8_t)((w >> 2) & 1U);

    if (type3 >= 4U) {
        /* Integer pass to control register (LOOPCT / MCADDR / COUNTX / COUNTY) */
        bool uns_p = (type3 == 5U);
        if (grp == 1U && (op.va == 0U || uns_p) &&
            (rd5 == FPU_REG_LOOPCT || rd5 == FPU_REG_MCADDR ||
             rd5 == FPU_REG_COUNTX || rd5 == FPU_REG_COUNTY)) {
            uint8_t sub4 = (uint8_t)(w & 0x0FU);
            if (sub4 == 0U) {
                bool alu_a_fb = ((sel_op & 2U) == 0U);
                op.src_a = fpu_decode_src_a(ra4, alu_a_fb, 2U, false);
                op.kind  = FJ_EXT_INT_PASS_CTRL;
            } else if (sub4 == 5U) {
                bool alu_b_fb = ((sel_op & 1U) == 0U);
                op.src_a = fpu_decode_src_b(rb4, alu_b_fb, 2U, false);
                op.kind  = FJ_EXT_INT_PASS_CTRL;
            }
        }
        return op;
    }
    if (type3 != 0U) {
        return op;
    }
    if (((FPU_DATA_REG_MASK >> rd5) & 1U) == 0U) {
        return op;
    }

    if (grp == 3U) {
        bool mul_a_fb = ((sel_op & 8U) == 0U);
        bool mul_b_fb = ((sel_op & 4U) == 0U);
        bool sqrt_p   = ((w >> 3) & 1U) != 0U;
        op.src_a = fpu_decode_src_a(ra4, mul_a_fb, 0U, true);
        if (sqrt_p) {
            op.kind = FJ_EXT_F32_SQRT;
        } else {
            op.src_b = fpu_decode_src_b(rb4, mul_b_fb, 0U, true);
            op.kind  = FJ_EXT_F32_DIV;
        }
        return op;
    }
    if (grp == 1U) {
        bool alu_a_fb = ((sel_op & 2U) == 0U);
        uint8_t sub4  = (uint8_t)(w & 0x0FU);
        if (sub4 == 3U) {
            op.src_a = fpu_decode_src_a(ra4, alu_a_fb, 0U, false);
            op.kind  = FJ_EXT_F32_FTOI;
        } else if (sub4 == 2U) {
            op.src_a = fpu_decode_src_a(ra4, alu_a_fb, 2U, false);
            op.kind  = FJ_EXT_F32_ITOF;
        } else if (sub4 == 10U) {
            op.src_a = fpu_decode_src_a(ra4, alu_a_fb, 2U, false);
            op.kind  = FJ_EXT_F32_UTOF;
        }
    }
    return op;
}

/* Classify whether uop is supported in JIT and return its exact cycle cost (0 = unsupported) */
static uint32_t fj_uop_cost_if_supported(const FpuMicroOp *uop, bool *out_terminates) {
    *out_terminates = false;
    switch (uop->kind) {
    case FPU_UOP_FPU_SLOW: {
        FjSlowExtOp ext = fj_decode_slow_ext(uop->raw);
        switch (ext.kind) {
        case FJ_EXT_F32_SQRT: return 11U;
        case FJ_EXT_F32_DIV:  return 8U;
        case FJ_EXT_F32_FTOI:
        case FJ_EXT_F32_ITOF:
        case FJ_EXT_F32_UTOF:
        case FJ_EXT_INT_PASS_CTRL: return 1U;
        default:              return 0U;
        }
    }
    case FPU_UOP_NOP:
    case FPU_UOP_NOOP_PIPE:
    case FPU_UOP_F32_ADD:
    case FPU_UOP_F32_SUB:
    case FPU_UOP_F32_SUBR:
    case FPU_UOP_F32_MUL:
    case FPU_UOP_F32_CMP:
    case FPU_UOP_F32_ALU2_MOD:
    case FPU_UOP_F32_MUL_MOD:
    case FPU_UOP_F32_CHAIN:
    case FPU_UOP_F32_MOVA:
    case FPU_UOP_F32_PASS_NEG:
    case FPU_UOP_F64_ALU2:
    case FPU_UOP_INT_ALU2:
    case FPU_UOP_INT_ALU1:
    case FPU_UOP_INT_MUL:
    case FPU_UOP_LDLCT:
    case FPU_UOP_LDMCADDR:
        return 1U;

    case FPU_UOP_F64_MUL:
        return 2U;

    case FPU_UOP_F64_CHAIN:
        return (uop->flags == 3U) ? 2U : 0U;

    case FPU_UOP_LD_DIR_SP1:
    case FPU_UOP_LD_IND_SP1:
    case FPU_UOP_ST_DIR_SP1:
    case FPU_UOP_ST_IND_SP1:
        return 2U;

    case FPU_UOP_LD_DIR_SPN:
    case FPU_UOP_LD_IND_SPN:
    case FPU_UOP_ST_DIR_SPN:
    case FPU_UOP_ST_IND_SPN:
        return (uint32_t)uop->imm16 + 1U;

    case FPU_UOP_LD_SP_GEN:
        return (uop->aux != 0U) ? 2U : 0U;

    case FPU_UOP_MASK:
        return (uop->raw == UINT32_C(0x30800000) || uop->raw == UINT32_C(0x31000000)) ? 1U : 0U;

    case FPU_UOP_BR_ALWAYS:
    case FPU_UOP_BR_LOOP:
    case FPU_UOP_BR_COND:
    case FPU_UOP_RTS:
    case FPU_UOP_RTI:
        *out_terminates = true;
        return 1U;

    default:
        return 0U;
    }
}

/* --- Backward Block Liveness Analysis (Dead STATUS & Dead norm_mask Elimination) --- */

static bool fj_uop_can_bail(const FpuMicroOp *uop) {
    switch (uop->kind) {
    case FPU_UOP_F32_ADD:
    case FPU_UOP_F32_SUB:
    case FPU_UOP_F32_SUBR:
    case FPU_UOP_F32_MUL:
    case FPU_UOP_F32_CMP:
    case FPU_UOP_F32_ALU2_MOD:
    case FPU_UOP_F32_MUL_MOD:
    case FPU_UOP_F32_CHAIN:
    case FPU_UOP_F32_PASS_NEG:
    case FPU_UOP_F64_ALU2:
    case FPU_UOP_F64_MUL:
    case FPU_UOP_F64_CHAIN:
    case FPU_UOP_INT_MUL:
    case FPU_UOP_ST_DIR_SP1:
    case FPU_UOP_ST_DIR_SPN:
    case FPU_UOP_ST_IND_SP1:
    case FPU_UOP_ST_IND_SPN:
        return true;
    case FPU_UOP_FPU_SLOW: {
        FjSlowExtOp ext = fj_decode_slow_ext(uop->raw);
        return (ext.kind == FJ_EXT_F32_SQRT ||
                ext.kind == FJ_EXT_F32_DIV  ||
                ext.kind == FJ_EXT_F32_FTOI);
    }
    case FPU_UOP_INT_ALU2:
        if ((uop->aux & 0x40U) != 0U) return false; /* bitwise logic never bails */
        if ((uop->aux & 3U) == 2U)    return false; /* cmp never bails */
        return true; /* add/sub can overflow */
    case FPU_UOP_INT_ALU1: {
        bool va    = ((uop->flags & 1U) != 0U);
        bool uns_p = ((uop->flags & 2U) != 0U);
        if (uop->aux == 0U || uop->aux == 5U) return (!uns_p && va);
        if (uop->aux == 1U)                   return (!uns_p && !va);
        return false; /* not, shifts, -abs, unsigned neg never bail */
    }
    default:
        return false;
    }
}

static bool fj_uop_reads_status(const FpuMicroOp *uop) {
    if (uop->kind == FPU_UOP_BR_COND) {
        return ((uop->flags & (8U | 16U | 32U)) == 0U);
    }
    return false;
}

static bool fj_uop_always_writes_status(const FpuMicroOp *uop) {
    switch (uop->kind) {
    case FPU_UOP_F32_ADD:
    case FPU_UOP_F32_SUB:
    case FPU_UOP_F32_SUBR:
    case FPU_UOP_F32_MUL:
    case FPU_UOP_F32_CMP:
    case FPU_UOP_F32_ALU2_MOD:
    case FPU_UOP_F32_MUL_MOD:
    case FPU_UOP_F32_CHAIN:
    case FPU_UOP_F32_PASS_NEG:
    case FPU_UOP_F64_ALU2:
    case FPU_UOP_F64_MUL:
    case FPU_UOP_F64_CHAIN:
    case FPU_UOP_INT_ALU2:
    case FPU_UOP_INT_ALU1:
    case FPU_UOP_INT_MUL:
        return true;
    case FPU_UOP_FPU_SLOW: {
        FjSlowExtOp ext = fj_decode_slow_ext(uop->raw);
        return (ext.kind != FJ_EXT_NONE);
    }
    default:
        return false;
    }
}

static uint64_t fj_uop_norm_kill(const FpuMicroOp *uop) {
    switch (uop->kind) {
    case FPU_UOP_F32_MOVA:
    case FPU_UOP_INT_ALU1:
        return (UINT64_C(1) << uop->rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
    case FPU_UOP_INT_ALU2:
        if ((uop->aux & 0x40U) != 0U || (uop->aux & 3U) != 2U) {
            return (UINT64_C(1) << uop->rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
        }
        return 0U;
    case FPU_UOP_FPU_SLOW: {
        FjSlowExtOp ext = fj_decode_slow_ext(uop->raw);
        if (ext.kind == FJ_EXT_F32_ITOF || ext.kind == FJ_EXT_F32_UTOF) {
            return (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
        }
        if (ext.kind == FJ_EXT_INT_PASS_CTRL) {
            return (UINT64_C(1) << FPU_REG_ALU_FB);
        }
        return 0U;
    }
    case FPU_UOP_LD_DIR_SP1:
    case FPU_UOP_LD_IND_SP1:
        return (UINT64_C(1) << uop->rd);
    case FPU_UOP_LD_DIR_SPN:
    case FPU_UOP_LD_IND_SPN:
        return (((UINT64_C(1) << uop->imm16) - UINT64_C(1)) << uop->rd);
    default:
        return 0U;
    }
}

static void fj_analyze_block_liveness(const FpuMicroOp *insns, uint32_t n,
                                      bool *st_live_out, uint64_t *norm_live_out) {
    bool     slive = true;
    uint64_t nlive = ~UINT64_C(0);
    for (int32_t i = (int32_t)n - 1; i >= 0; i--) {
        st_live_out[i]   = slive;
        norm_live_out[i] = nlive;

        const FpuMicroOp *u = &insns[i];
        if (fj_uop_reads_status(u)) {
            slive = true;
        } else if (fj_uop_always_writes_status(u)) {
            slive = false;
        } else if (fj_uop_can_bail(u)) {
            slive = true;
        }

        if (fj_uop_can_bail(u)) {
            nlive = ~UINT64_C(0);
        } else {
            nlive &= ~fj_uop_norm_kill(u);
            if (u->kind == FPU_UOP_F32_MOVA) {
                nlive |= (UINT64_C(1) << u->src_a);
            }
        }
    }
}

/* Emit a single non-terminating or terminating instruction */
static void fj_emit_insn(FjBlockCtx *bc, const FpuMicroOp *uop,
                         uint16_t cur_pc, const uint32_t *scratchpad) {
    IvoryJitBuf *b = bc->b;
    const bool evex = bc->has_avx512vl;
    switch (uop->kind) {
    case FPU_UOP_FPU_SLOW: {
        FjSlowExtOp ext = fj_decode_slow_ext(uop->raw);
        switch (ext.kind) {
        case FJ_EXT_F32_SQRT: {
            fj_emit_check_norm_mask(bc, UINT64_C(1) << ext.src_a);
            bc->known_norm |= (UINT64_C(1) << ext.src_a);
            if (evex) {
                FjXmm xa = fj_evex_load_f32(bc, ext.src_a, 0U);
                FjXmm src_x = xa;
                if (ext.va != 0U) {
                    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                    fj_evex_vandps_xxm(b, FJ_XMM0, xa, JREG_RCX, FJ_JIT_ABS_F32);
                    src_x = FJ_XMM0;
                } else {
                    /* 1-insn vfpclassss: bail iff strictly negative finite (< 0.0f; -0.0f is OK) */
                    fj_evex_vfpclassss_kx(b, FJ_K1, xa, FJ_FPCLASS_NEG_FINITE);
                    fj_vex_kortestb(b, FJ_K1, FJ_K1);
                    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
                }
                FjXmm dst_x = fj_evex_alloc_pool_slot(bc, UINT32_C(1) << xa);
                fj_evex_vsqrtss_xxx(b, dst_x, src_x, src_x);
                if (ext.ny != 0U) {
                    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                    fj_evex_vxorps_xxm(b, dst_x, dst_x, JREG_RCX, FJ_JIT_SGN_F32);
                }
                /* sqrt of non-negative normal-or-zero f32 is mathematically normal-or-zero */
                fj_evex_bind_dirty(bc, FPU_REG_MUL_FB, dst_x);
                fj_evex_bind_dirty(bc, ext.rd, dst_x);
                fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
                if (bc->cur_st_live) {
                    fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                    bc->known_st_tag = 0;
                }
                break;
            }
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(ext.src_a));
            if (ext.va != 0U) {
                jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
            } else {
                /* Bail if negative non-zero (> 0x80000000 unsigned) */
                jit_cmp_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_A));
            }
            fj_movd_xr(b, FJ_XMM0, JREG_RAX);
            fj_sqrtss_xx(b, FJ_XMM0, FJ_XMM0);
            fj_movd_rx(b, JREG_RAX, FJ_XMM0);
            if (ext.ny != 0U) {
                jit_xor_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
            }
            fj_emit_check_f32_norm(bc, JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MUL_FB), JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
            fj_xcache_invalidate_reg(bc, FPU_REG_MUL_FB);
            if (ext.ny == 0U) {
                fj_xcache_assign(bc, ext.rd, FJ_XMM0);
            } else {
                fj_xcache_invalidate_reg(bc, ext.rd);
            }
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            bc->known_st_tag = 0;
            break;
        }
        case FJ_EXT_F32_DIV: {
            fj_emit_check_norm_mask(bc, (UINT64_C(1) << ext.src_a) | (UINT64_C(1) << ext.src_b));
            bc->known_norm |= (UINT64_C(1) << ext.src_a) | (UINT64_C(1) << ext.src_b);
            if (evex) {
                FjXmm xa = fj_evex_load_f32(bc, ext.src_a, 0U);
                FjXmm xb = fj_evex_load_f32(bc, ext.src_b, UINT32_C(1) << xa);
                fj_evex_vfpclassss_kx(b, FJ_K1, xb, FJ_FPCLASS_ZERO);
                fj_vex_kortestb(b, FJ_K1, FJ_K1);
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE)); /* fb == +/-0.0f -> slow path */
                FjXmm dst_x = fj_evex_alloc_pool_slot(bc, (UINT32_C(1) << xa) | (UINT32_C(1) << xb));
                FjXmm lhs = xa;
                if (ext.va != 0U) {
                    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                    fj_evex_vandps_xxm(b, FJ_XMM0, xa, JREG_RCX, FJ_JIT_ABS_F32);
                    lhs = FJ_XMM0;
                }
                fj_evex_vdivss_xxx(b, dst_x, lhs, xb);
                if (ext.ny != 0U) {
                    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                    fj_evex_vxorps_xxm(b, dst_x, dst_x, JREG_RCX, FJ_JIT_SGN_F32);
                }
                fj_evex_check_f32_norm(bc, dst_x);
                fj_evex_bind_dirty(bc, FPU_REG_MUL_FB, dst_x);
                fj_evex_bind_dirty(bc, ext.rd, dst_x);
                fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
                if (bc->cur_st_live) {
                    fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                    bc->known_st_tag = 0;
                }
                break;
            }
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(ext.src_b));
            jit_test_ri32(b, JREG_RCX, UINT32_C(0x7FFFFFFF));
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_E)); /* fb == +/-0.0f -> slow path */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(ext.src_a));
            if (ext.va != 0U) {
                jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
            }
            fj_movd_xr(b, FJ_XMM0, JREG_RAX);
            fj_movd_xr(b, FJ_XMM1, JREG_RCX);
            fj_divss_xx(b, FJ_XMM0, FJ_XMM1);
            fj_movd_rx(b, JREG_RAX, FJ_XMM0);
            if (ext.ny != 0U) {
                jit_xor_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
            }
            fj_emit_check_f32_norm(bc, JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MUL_FB), JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
            fj_xcache_invalidate_reg(bc, FPU_REG_MUL_FB);
            if (ext.ny == 0U) {
                fj_xcache_assign(bc, ext.rd, FJ_XMM0);
            } else {
                fj_xcache_invalidate_reg(bc, ext.rd);
            }
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            bc->known_st_tag = 0;
            break;
        }
        case FJ_EXT_F32_FTOI: {
            fj_emit_check_norm_mask(bc, UINT64_C(1) << ext.src_a);
            bc->known_norm |= (UINT64_C(1) << ext.src_a);
            if (evex) {
                FjXmm xa = fj_evex_load_f32(bc, ext.src_a, 0U);
                FjXmm src_x = xa;
                if (ext.va != 0U) {
                    jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                    fj_evex_vandps_xxm(b, FJ_XMM0, xa, JREG_RCX, FJ_JIT_ABS_F32);
                    src_x = FJ_XMM0;
                }
                fj_evex_vcvtss2si_rx32(b, JREG_RAX, src_x);
                jit_cmp_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_E)); /* overflow/underflow/-2^31 */
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
                fj_emit_clr_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
                fj_evex_discard_reg(bc, ext.rd);
                fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
                fj_gcache_store(bc, ext.rd, JREG_RAX);

                if (bc->cur_st_live) {
                    fj_evex_vcvtsi2ss_xr32(b, FJ_XMM1, FJ_XMM1, JREG_RAX);
                    fj_evex_vucomiss_xx(b, FJ_XMM1, src_x);
                    uint32_t j_exact = jit_jcc_rel32_ph(b, JCC_E);

                    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
                    jit_and_ri32(b, JREG_RCX, (int32_t)UINT32_C(0x80000000));
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shr_ri32(b, JREG_RDX, 17U);
                    jit_or_rr32(b, JREG_RCX, JREG_RDX);
                    jit_or_ri32(b, JREG_RCX, (int32_t)FPU_ST_X);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_or_ri32(b, JREG_RDX, (int32_t)FPU_ST_Z);
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    fj_cmov_rr32(b, JCC_E, JREG_RCX, JREG_RDX);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_or_ri32(b, JREG_RDX, (int32_t)FPU_ST_ED);
                    jit_test_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_CONFIG), FPU_ST_X >> 3);
                    fj_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_RDX);
                    jit_mov_rr32(b, JREG_R15, JREG_RCX);
                    fj_bts_ri64(b, JREG_R15, 32U);
                    uint32_t j_done = jit_jmp_rel32_ph(b);

                    jit_patch_rel32(b, j_exact, b->pos);
                    jit_mov_rr32(b, JREG_R15, JREG_RAX);
                    fj_bts_ri64(b, JREG_R15, 33U);
                    jit_patch_rel32(b, j_done, b->pos);
                    bc->known_st_tag = -1;
                }
                break;
            }
            FjXmm src_x = FJ_XMM0;
            if (ext.va != 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(ext.src_a));
                jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
                fj_movd_xr(b, FJ_XMM0, JREG_RAX);
            } else {
                int xa = fj_xcache_find(bc, ext.src_a);
                if (xa >= 0) {
                    src_x = (FjXmm)xa;
                } else {
                    fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(ext.src_a));
                }
            }
            fj_cvtss2si_rx32(b, JREG_RAX, src_x);
            jit_cmp_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_E)); /* overflow/underflow/-2^31 */
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
            fj_emit_clr_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            fj_xcache_invalidate_reg(bc, ext.rd);
            fj_xcache_invalidate_reg(bc, FPU_REG_ALU_FB);

            /* Branchless exact vs inexact STATUS (FPU_ST_X + FPU_ST_ED) */
            fj_cvtsi2ss_xr32(b, FJ_XMM1, JREG_RAX);
            fj_ucomiss_xx(b, FJ_XMM1, src_x);
            uint32_t j_exact = jit_jcc_rel32_ph(b, JCC_E);

            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, (int32_t)UINT32_C(0x80000000));
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_shr_ri32(b, JREG_RDX, 17U);
            jit_or_rr32(b, JREG_RCX, JREG_RDX);
            jit_or_ri32(b, JREG_RCX, (int32_t)FPU_ST_X);
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_or_ri32(b, JREG_RDX, (int32_t)FPU_ST_Z);
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            fj_cmov_rr32(b, JCC_E, JREG_RCX, JREG_RDX);
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_or_ri32(b, JREG_RDX, (int32_t)FPU_ST_ED);
            jit_test_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_CONFIG), FPU_ST_X >> 3);
            fj_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_RDX);
            jit_mov_rr32(b, JREG_R15, JREG_RCX);
            fj_bts_ri64(b, JREG_R15, 32U);
            uint32_t j_done = jit_jmp_rel32_ph(b);

            jit_patch_rel32(b, j_exact, b->pos);
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 33U);
            jit_patch_rel32(b, j_done, b->pos);
            bc->known_st_tag = -1;
            break;
        }
        case FJ_EXT_F32_ITOF:
        case FJ_EXT_F32_UTOF: {
            if (evex) {
                fj_evex_load_i32(bc, JREG_RAX, ext.src_a);
                FjXmm dst_x = fj_evex_alloc_pool_slot(bc, 0U);
                if (ext.kind == FJ_EXT_F32_ITOF) {
                    fj_evex_vcvtsi2ss_xr32(b, dst_x, dst_x, JREG_RAX);
                } else {
                    fj_evex_vcvtsi2ss_xr64(b, dst_x, dst_x, JREG_RAX);
                }
                fj_evex_bind_dirty(bc, FPU_REG_ALU_FB, dst_x);
                fj_evex_bind_dirty(bc, ext.rd, dst_x);
                fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
                if (bc->cur_st_live) {
                    fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                    bc->known_st_tag = 0;
                }
                break;
            }
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(ext.src_a));
            if (ext.kind == FJ_EXT_F32_ITOF) {
                fj_cvtsi2ss_xr32(b, FJ_XMM0, JREG_RAX);
            } else {
                fj_cvtsi2ss_xr64(b, FJ_XMM0, JREG_RAX); /* rax zero-extended u32 */
            }
            fj_movd_rx(b, JREG_RAX, FJ_XMM0);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << ext.rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            fj_xcache_invalidate_reg(bc, FPU_REG_ALU_FB);
            fj_xcache_assign(bc, ext.rd, FJ_XMM0);
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            bc->known_st_tag = 0;
            break;
        }
        case FJ_EXT_INT_PASS_CTRL: {
            fj_evex_load_i32(bc, JREG_RAX, ext.src_a);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
            fj_emit_clr_norm_bits(bc, UINT64_C(1) << FPU_REG_ALU_FB);
            fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
            if (ext.rd == FPU_REG_MCADDR) {
                jit_mov_rr32(b, JREG_RCX, JREG_RAX);
                jit_and_ri32(b, JREG_RCX, 0x0001FFFF);
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_RCX);
            } else {
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(ext.rd), JREG_RAX);
            }
            if (bc->cur_st_live) {
                jit_mov_rr32(b, JREG_R15, JREG_RAX);
                fj_bts_ri64(b, JREG_R15, 33U);
                bc->known_st_tag = 2;
            }
            break;
        }
        default:
            break;
        }
        break;
    }

    case FPU_UOP_NOP:
    case FPU_UOP_NOOP_PIPE:
        break;

    case FPU_UOP_F32_ADD:
    case FPU_UOP_F32_SUB:
    case FPU_UOP_F32_SUBR:
    case FPU_UOP_F32_MUL: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd;
        bool is_mul = (uop->kind == FPU_UOP_F32_MUL);
        uint8_t fb = is_mul ? (uint8_t)FPU_REG_MUL_FB : (uint8_t)FPU_REG_ALU_FB;
        fj_emit_check_norm_mask(bc, (UINT64_C(1) << sa) | (UINT64_C(1) << sb));
        bc->known_norm |= (UINT64_C(1) << sa) | (UINT64_C(1) << sb);

        if (evex) {
            FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
            FjXmm xb = fj_evex_load_f32(bc, sb, UINT32_C(1) << xa);
            FjXmm dst_x = fj_evex_alloc_pool_slot(bc, (UINT32_C(1) << xa) | (UINT32_C(1) << xb));
            if (uop->kind == FPU_UOP_F32_ADD) {
                fj_evex_vaddss_xxx(b, dst_x, xa, xb);
            } else if (uop->kind == FPU_UOP_F32_SUB) {
                fj_evex_vsubss_xxx(b, dst_x, xa, xb);
            } else if (uop->kind == FPU_UOP_F32_SUBR) {
                fj_evex_vsubss_xxx(b, dst_x, xb, xa);
            } else {
                fj_evex_vmulss_xxx(b, dst_x, xa, xb);
            }
            fj_evex_check_f32_norm(bc, dst_x);
            fj_evex_bind_dirty(bc, fb, dst_x);
            fj_evex_bind_dirty(bc, rd, dst_x);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << fb));
            if (bc->cur_st_live) {
                fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                bc->known_st_tag = 0;
            }
            break;
        }

        int xa = fj_xcache_find(bc, sa);
        int xb = fj_xcache_find(bc, sb);
        if (uop->kind == FPU_UOP_F32_SUBR) {
            if (xb >= 0) fj_movaps_xx(b, FJ_XMM0, (FjXmm)xb);
            else         fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sb));
            if (xa >= 0) fj_subss_xx(b, FJ_XMM0, (FjXmm)xa);
            else         fj_subss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
        } else {
            if (xa >= 0) fj_movaps_xx(b, FJ_XMM0, (FjXmm)xa);
            else         fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
            if (uop->kind == FPU_UOP_F32_ADD) {
                if (xb >= 0) fj_addss_xx(b, FJ_XMM0, (FjXmm)xb);
                else         fj_addss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sb));
            } else if (uop->kind == FPU_UOP_F32_SUB) {
                if (xb >= 0) fj_subss_xx(b, FJ_XMM0, (FjXmm)xb);
                else         fj_subss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sb));
            } else {
                if (xb >= 0) fj_mulss_xx(b, FJ_XMM0, (FjXmm)xb);
                else         fj_mulss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sb));
            }
        }
        fj_movd_rx(b, JREG_RAX, FJ_XMM0);
        fj_emit_check_f32_norm(bc, JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(fb), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << fb));
        fj_xcache_invalidate_reg(bc, fb);
        fj_xcache_assign(bc, rd, FJ_XMM0);
        jit_mov_rr32(b, JREG_R15, JREG_RAX); /* tag=0 (lazy f32) */
        bc->known_st_tag = 0;
        break;
    }

    case FPU_UOP_F32_CMP: {
        uint8_t sa = uop->src_a, sb = uop->src_b;
        fj_emit_check_norm_mask(bc, (UINT64_C(1) << sa) | (UINT64_C(1) << sb));
        bc->known_norm |= (UINT64_C(1) << sa) | (UINT64_C(1) << sb);
        if (evex) {
            if (bc->cur_st_live) {
                FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
                FjXmm xb = fj_evex_load_f32(bc, sb, UINT32_C(1) << xa);
                fj_evex_vucomiss_xx(b, xa, xb);
                jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
                jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
                jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
                fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
                fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
                jit_mov_rr32(b, JREG_R15, JREG_RAX);
                fj_bts_ri64(b, JREG_R15, 32U);
                bc->known_st_tag = 1;
            }
            break;
        }
        int xa = fj_xcache_find(bc, sa);
        int xb = fj_xcache_find(bc, sb);
        FjXmm lhs = FJ_XMM0;
        if (xa >= 0) {
            lhs = (FjXmm)xa;
        } else {
            fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
        }
        if (xb >= 0) fj_ucomiss_xx(b, lhs, (FjXmm)xb);
        else         fj_ucomiss_xm(b, lhs, JREG_RBX, FJ_REG_HI(sb));
        jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
        jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
        jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
        fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
        fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
        jit_mov_rr32(b, JREG_R15, JREG_RAX);
        fj_bts_ri64(b, JREG_R15, 32U); /* tag=1 (exact st_arith) */
        bc->known_st_tag = 1;
        break;
    }

    case FPU_UOP_F32_ALU2_MOD: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd;
        uint8_t fl = uop->flags, op2 = uop->aux;
        fj_emit_check_norm_mask(bc, (UINT64_C(1) << sa) | (UINT64_C(1) << sb));
        bc->known_norm |= (UINT64_C(1) << sa) | (UINT64_C(1) << sb);
        if (evex) {
            FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
            FjXmm xb = fj_evex_load_f32(bc, sb, UINT32_C(1) << xa);
            if (fl != 0U) {
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
            }
            FjXmm lhs = xa;
            if ((fl & 4U) != 0U) {
                fj_evex_vandps_xxm(b, FJ_XMM0, xa, JREG_RCX, FJ_JIT_ABS_F32);
                lhs = FJ_XMM0;
            }
            FjXmm rhs = xb;
            if ((fl & 2U) != 0U) {
                fj_evex_vandps_xxm(b, FJ_XMM1, xb, JREG_RCX, FJ_JIT_ABS_F32);
                rhs = FJ_XMM1;
            }
            if (op2 == 2U) {
                if (bc->cur_st_live) {
                    fj_evex_vucomiss_xx(b, lhs, rhs);
                    jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
                    jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
                    jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
                    fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
                    fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
                    jit_mov_rr32(b, JREG_R15, JREG_RAX);
                    fj_bts_ri64(b, JREG_R15, 32U);
                    bc->known_st_tag = 1;
                }
                break;
            }
            FjXmm dst_x = fj_evex_alloc_pool_slot(bc, (UINT32_C(1) << xa) | (UINT32_C(1) << xb));
            if (op2 == 0U)      fj_evex_vaddss_xxx(b, dst_x, lhs, rhs);
            else if (op2 == 1U) fj_evex_vsubss_xxx(b, dst_x, lhs, rhs);
            else                fj_evex_vsubss_xxx(b, dst_x, rhs, lhs);
            if ((fl & 1U) != 0U) {
                fj_evex_vandps_xxm(b, dst_x, dst_x, JREG_RCX, FJ_JIT_ABS_F32);
            }
            fj_evex_check_f32_norm(bc, dst_x);
            fj_evex_bind_dirty(bc, FPU_REG_ALU_FB, dst_x);
            fj_evex_bind_dirty(bc, rd, dst_x);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            if (bc->cur_st_live) {
                fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                bc->known_st_tag = 0;
            }
            break;
        }
        if ((fl & 4U) != 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
            jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
            fj_movd_xr(b, FJ_XMM0, JREG_RAX);
        } else {
            fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
        }
        if ((fl & 2U) != 0U) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(sb));
            jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
            fj_movd_xr(b, FJ_XMM1, JREG_RCX);
        } else {
            fj_movss_xm(b, FJ_XMM1, JREG_RBX, FJ_REG_HI(sb));
        }
        if (op2 == 2U) {
            fj_ucomiss_xx(b, FJ_XMM0, FJ_XMM1);
            jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
            jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
            jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
            fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
            fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 32U);
            bc->known_st_tag = 1;
            break;
        }
        if (op2 == 0U) {
            fj_addss_xx(b, FJ_XMM0, FJ_XMM1);
            fj_movd_rx(b, JREG_RAX, FJ_XMM0);
        } else if (op2 == 1U) {
            fj_subss_xx(b, FJ_XMM0, FJ_XMM1);
            fj_movd_rx(b, JREG_RAX, FJ_XMM0);
        } else {
            fj_subss_xx(b, FJ_XMM1, FJ_XMM0);
            fj_movd_rx(b, JREG_RAX, FJ_XMM1);
        }
        if ((fl & 1U) != 0U) {
            jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
        }
        fj_emit_check_f32_norm(bc, JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
        fj_xcache_invalidate_reg(bc, rd);
        fj_xcache_invalidate_reg(bc, FPU_REG_ALU_FB);
        jit_mov_rr32(b, JREG_R15, JREG_RAX);
        bc->known_st_tag = 0;
        break;
    }

    case FPU_UOP_F32_MUL_MOD: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd, fl = uop->flags;
        fj_emit_check_norm_mask(bc, (UINT64_C(1) << sa) | (UINT64_C(1) << sb));
        bc->known_norm |= (UINT64_C(1) << sa) | (UINT64_C(1) << sb);
        if (evex) {
            FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
            FjXmm xb = fj_evex_load_f32(bc, sb, UINT32_C(1) << xa);
            if (fl != 0U) {
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
            }
            FjXmm lhs = xa;
            if ((fl & 4U) != 0U) {
                fj_evex_vandps_xxm(b, FJ_XMM0, xa, JREG_RCX, FJ_JIT_ABS_F32);
                lhs = FJ_XMM0;
            }
            FjXmm rhs = xb;
            if ((fl & 2U) != 0U) {
                fj_evex_vandps_xxm(b, FJ_XMM1, xb, JREG_RCX, FJ_JIT_ABS_F32);
                rhs = FJ_XMM1;
            }
            FjXmm dst_x = fj_evex_alloc_pool_slot(bc, (UINT32_C(1) << xa) | (UINT32_C(1) << xb));
            fj_evex_vmulss_xxx(b, dst_x, lhs, rhs);
            if ((fl & 1U) != 0U) {
                fj_evex_vxorps_xxm(b, dst_x, dst_x, JREG_RCX, FJ_JIT_SGN_F32);
            }
            fj_evex_check_f32_norm(bc, dst_x);
            fj_evex_bind_dirty(bc, FPU_REG_MUL_FB, dst_x);
            fj_evex_bind_dirty(bc, rd, dst_x);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
            if (bc->cur_st_live) {
                fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                bc->known_st_tag = 0;
            }
            break;
        }
        if ((fl & 4U) != 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
            jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
            fj_movd_xr(b, FJ_XMM0, JREG_RAX);
        } else {
            fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
        }
        if ((fl & 2U) != 0U) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(sb));
            jit_and_ri32(b, JREG_RCX, 0x7FFFFFFF);
            fj_movd_xr(b, FJ_XMM1, JREG_RCX);
        } else {
            fj_movss_xm(b, FJ_XMM1, JREG_RBX, FJ_REG_HI(sb));
        }
        fj_mulss_xx(b, FJ_XMM0, FJ_XMM1);
        fj_movd_rx(b, JREG_RAX, FJ_XMM0);
        if ((fl & 1U) != 0U) {
            jit_xor_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
        }
        fj_emit_check_f32_norm(bc, JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MUL_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
        fj_xcache_invalidate_reg(bc, rd);
        fj_xcache_invalidate_reg(bc, FPU_REG_MUL_FB);
        jit_mov_rr32(b, JREG_R15, JREG_RAX);
        bc->known_st_tag = 0;
        break;
    }

    case FPU_UOP_F32_CHAIN: {
        uint8_t sa = uop->src_a, sb = uop->src_b, sc = uop->src_c, sd = uop->src_d;
        uint8_t rd = uop->rd, aux = uop->aux;
        uint64_t need = (UINT64_C(1) << sa) | (UINT64_C(1) << sb) |
                        (UINT64_C(1) << sc) | (UINT64_C(1) << sd);
        fj_emit_check_norm_mask(bc, need);
        bc->known_norm |= need;

        if (evex) {
            /* NEVER fuse mul+alu into FMA: separate EVEX vmulss + vaddss/vsubss! */
            uint32_t pin = 0U;
            FjXmm xa = fj_evex_load_f32(bc, sa, pin); pin |= (UINT32_C(1) << xa);
            FjXmm xb = ((aux & 0x10U) == 0U) ? fj_evex_load_f32(bc, sb, pin) : FJ_XMM0;
            if ((aux & 0x10U) == 0U) pin |= (UINT32_C(1) << xb);
            FjXmm xc = fj_evex_load_f32(bc, sc, pin); pin |= (UINT32_C(1) << xc);
            bool need_sd = ((aux & 0x20U) == 0U && (aux & 3U) != 2U);
            FjXmm xd = need_sd ? fj_evex_load_f32(bc, sd, pin) : FJ_XMM0;
            if (need_sd) pin |= (UINT32_C(1) << xd);

            FjXmm xm_dst = fj_evex_alloc_pool_slot(bc, pin); pin |= (UINT32_C(1) << xm_dst);
            FjXmm xa_dst = fj_evex_alloc_pool_slot(bc, pin);

            bool need_jit_ptr = ((aux & 0x04U) != 0U) ||
                                ((aux & 0x08U) != 0U) ||
                                ((aux & 0x20U) != 0U && (aux & 3U) == 3U) ||
                                ((aux & 0x20U) == 0U && (aux & 3U) == 2U);
            if (need_jit_ptr) {
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
            }

            if ((aux & 0x10U) == 0U) {
                fj_evex_vmulss_xxx(b, xm_dst, xa, xb);
            } else {
                fj_evex_vmovaps_xx(b, xm_dst, xa);
            }
            if ((aux & 0x04U) != 0U) {
                fj_evex_vxorps_xxm(b, xm_dst, xm_dst, JREG_RCX, FJ_JIT_SGN_F32);
            }

            bool neg_alu = ((aux & 0x08U) != 0U) ^ (((aux & 0x20U) != 0U) && ((aux & 3U) == 3U));
            if ((aux & 0x20U) == 0U) {
                switch (aux & 3U) {
                case 0U: fj_evex_vaddss_xxx(b, xa_dst, xc, xd); break;
                case 1U: fj_evex_vsubss_xxx(b, xa_dst, xc, xd); break;
                case 2U:
                    fj_evex_vmovss_xm(b, FJ_XMM0, JREG_RCX, FJ_JIT_TWO_F32);
                    fj_evex_vsubss_xxx(b, xa_dst, FJ_XMM0, xc);
                    break;
                default:
                    fj_evex_vsubss_xxx(b, xa_dst, xd, xc);
                    break;
                }
            } else {
                fj_evex_vmovaps_xx(b, xa_dst, xc);
            }
            if (neg_alu) {
                fj_evex_vxorps_xxm(b, xa_dst, xa_dst, JREG_RCX, FJ_JIT_SGN_F32);
            }

            /* Combined 2-result vfpclassss guard -> 1 branch! */
            fj_evex_vfpclassss_kx(b, FJ_K1, xm_dst, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            fj_evex_vfpclassss_kx(b, FJ_K2, xa_dst, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            fj_vex_kortestb(b, FJ_K1, FJ_K1);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));

            fj_evex_bind_dirty(bc, FPU_REG_MUL_FB, xm_dst);
            fj_evex_bind_dirty(bc, FPU_REG_ALU_FB, xa_dst);
            FjXmm sel_x = ((aux & 0x40U) != 0U) ? xm_dst : xa_dst;
            fj_evex_bind_dirty(bc, rd, sel_x);
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) |
                                      (UINT64_C(1) << FPU_REG_MUL_FB) |
                                      (UINT64_C(1) << FPU_REG_ALU_FB));
            if (bc->cur_st_live) {
                fj_evex_vmovd_rx(b, JREG_R15, sel_x);
                bc->known_st_tag = 0;
            }
            break;
        }

        fj_xcache_invalidate_all(bc);
        /* Read all inputs before writing MUL_FB / ALU_FB / rd */
        fj_movss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
        if ((aux & 0x10U) == 0U) {
            fj_mulss_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sb));
        }
        fj_movss_xm(b, FJ_XMM2, JREG_RBX, FJ_REG_HI(sc));
        if ((aux & 0x20U) == 0U) {
            switch (aux & 3U) {
            case 0U: fj_addss_xm(b, FJ_XMM2, JREG_RBX, FJ_REG_HI(sd)); break;
            case 1U: fj_subss_xm(b, FJ_XMM2, JREG_RBX, FJ_REG_HI(sd)); break;
            case 2U:
                jit_mov_ri32(b, JREG_RAX, UINT32_C(0x40000000)); /* 2.0f */
                fj_movd_xr(b, FJ_XMM3, JREG_RAX);
                fj_subss_xx(b, FJ_XMM3, FJ_XMM2);
                fj_movaps_xx(b, FJ_XMM2, FJ_XMM3);
                break;
            default:
                fj_movss_xm(b, FJ_XMM3, JREG_RBX, FJ_REG_HI(sd));
                fj_subss_xx(b, FJ_XMM3, FJ_XMM2);
                fj_movaps_xx(b, FJ_XMM2, FJ_XMM3);
                break;
            }
        }
        fj_movd_rx(b, JREG_RAX, FJ_XMM0); /* umr */
        fj_movd_rx(b, JREG_RDX, FJ_XMM2); /* uar */
        if ((aux & 0x20U) != 0U && (aux & 3U) == 3U) {
            jit_xor_ri32(b, JREG_RDX, (int32_t)UINT32_C(0x80000000));
        }
        if ((aux & 0x04U) != 0U) {
            jit_xor_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
        }
        if ((aux & 0x08U) != 0U) {
            jit_xor_ri32(b, JREG_RDX, (int32_t)UINT32_C(0x80000000));
        }
        fj_emit_check_f32_norm(bc, JREG_RAX);
        fj_emit_check_f32_norm(bc, JREG_RDX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MUL_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RDX);
        JitReg sel = ((aux & 0x40U) != 0U) ? JREG_RAX : JREG_RDX;
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), sel);
        fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) |
                                  (UINT64_C(1) << FPU_REG_MUL_FB) |
                                  (UINT64_C(1) << FPU_REG_ALU_FB));
        jit_mov_rr32(b, JREG_R15, sel);
        bc->known_st_tag = 0;
        break;
    }

    case FPU_UOP_F32_MOVA: {
        uint8_t sa = uop->src_a, rd = uop->rd;
        if (evex) {
            FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
            FjXmm dst_x = xa;
            if (uop->flags != 0U) {
                dst_x = fj_evex_alloc_pool_slot(bc, UINT32_C(1) << xa);
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                fj_evex_vandps_xxm(b, dst_x, xa, JREG_RCX, FJ_JIT_ABS_F32);
            }
            fj_evex_bind_dirty(bc, FPU_REG_ALU_FB, dst_x);
            if (rd != sa || uop->flags != 0U) {
                fj_evex_bind_dirty(bc, rd, dst_x);
            }
            uint64_t dst_bits = (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
            if (((bc->known_norm >> sa) & 1U) != 0U) {
                fj_emit_set_norm_bits(bc, dst_bits);
            } else if ((bc->cur_norm_live & dst_bits) != 0U) {
                jit_bt_ri64(b, JREG_R13, sa);
                fj_sbb_rr64(b, JREG_RCX, JREG_RCX);
                jit_mov_ri64(b, JREG_RAX, dst_bits);
                jit_and_rr64(b, JREG_RCX, JREG_RAX);
                fj_not_r64(b, JREG_RAX);
                jit_and_rr64(b, JREG_R13, JREG_RAX);
                jit_or_rr64(b, JREG_R13, JREG_RCX);
                bc->known_norm &= ~dst_bits;
            } else {
                bc->known_norm &= ~dst_bits;
            }
            break;
        }
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
        if (uop->flags != 0U) {
            jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_xcache_invalidate_reg(bc, rd);
        fj_xcache_invalidate_reg(bc, FPU_REG_ALU_FB);
        uint64_t dst_bits = (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB);
        if (((bc->known_norm >> sa) & 1U) != 0U) {
            fj_emit_set_norm_bits(bc, dst_bits);
        } else {
            jit_bt_ri64(b, JREG_R13, sa);
            fj_sbb_rr64(b, JREG_RCX, JREG_RCX); /* -1 if sa normal else 0 */
            jit_mov_ri64(b, JREG_RAX, dst_bits);
            jit_and_rr64(b, JREG_RCX, JREG_RAX);
            fj_not_r64(b, JREG_RAX);
            jit_and_rr64(b, JREG_R13, JREG_RAX);
            jit_or_rr64(b, JREG_R13, JREG_RCX);
            bc->known_norm &= ~dst_bits;
        }
        break;
    }

    case FPU_UOP_F32_PASS_NEG: {
        uint8_t sa = uop->src_a, rd = uop->rd, fl = uop->flags;
        fj_emit_check_norm_mask(bc, UINT64_C(1) << sa);
        bc->known_norm |= (UINT64_C(1) << sa);
        if (evex) {
            FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
            FjXmm dst_x = xa;
            if ((fl & 5U) != 0U) {
                dst_x = fj_evex_alloc_pool_slot(bc, UINT32_C(1) << xa);
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                if ((fl & 4U) != 0U && (fl & 1U) != 0U) {
                    fj_evex_vandps_xxm(b, dst_x, xa, JREG_RCX, FJ_JIT_ABS_F32);
                    fj_evex_vxorps_xxm(b, dst_x, dst_x, JREG_RCX, FJ_JIT_SGN_F32);
                } else if ((fl & 4U) != 0U) {
                    fj_evex_vandps_xxm(b, dst_x, xa, JREG_RCX, FJ_JIT_ABS_F32);
                } else {
                    fj_evex_vxorps_xxm(b, dst_x, xa, JREG_RCX, FJ_JIT_SGN_F32);
                }
            }
            fj_evex_bind_dirty(bc, FPU_REG_ALU_FB, dst_x);
            if (rd != sa || (fl & 5U) != 0U) {
                fj_evex_bind_dirty(bc, rd, dst_x);
            }
            fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            if (bc->cur_st_live) {
                fj_evex_vmovd_rx(b, JREG_R15, dst_x);
                bc->known_st_tag = 0;
            }
            break;
        }
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
        if ((fl & 4U) != 0U) {
            jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
        }
        if ((fl & 1U) != 0U) {
            jit_xor_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x80000000));
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_set_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
        fj_xcache_invalidate_reg(bc, rd);
        fj_xcache_invalidate_reg(bc, FPU_REG_ALU_FB);
        jit_mov_rr32(b, JREG_R15, JREG_RAX);
        bc->known_st_tag = 0;
        break;
    }

    case FPU_UOP_F64_ALU2:
    case FPU_UOP_F64_MUL: {
        bool is_mul = (uop->kind == FPU_UOP_F64_MUL);
        uint8_t type3 = is_mul ? uop->aux : (uint8_t)(uop->aux >> 2);
        uint8_t op2   = is_mul ? 0U : (uint8_t)(uop->aux & 3U);
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd, fl = uop->flags;

        if (evex) {
            bool a_dp = ((type3 & 2U) != 0U);
            bool b_dp = ((type3 & 1U) != 0U);
            if (!a_dp) {
                fj_emit_check_norm_mask(bc, UINT64_C(1) << sa);
                bc->known_norm |= (UINT64_C(1) << sa);
            } else {
                fj_evex_flush_reg(bc, sa);
            }
            if (!b_dp) {
                fj_emit_check_norm_mask(bc, UINT64_C(1) << sb);
                bc->known_norm |= (UINT64_C(1) << sb);
            } else {
                fj_evex_flush_reg(bc, sb);
            }

            if (a_dp) {
                fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sa);
                fj_evex_vmovq_xr(b, FJ_XMM0, JREG_RAX);
                fj_evex_vfpclasssd_kx(b, FJ_K1, FJ_XMM0, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            } else {
                FjXmm xa = fj_evex_load_f32(bc, sa, 0U);
                fj_evex_vcvtss2sd_xxx(b, FJ_XMM0, FJ_XMM0, xa);
            }
            if (b_dp) {
                fj_emit_load_slot64(b, JREG_RDX, JREG_RCX, sb);
                fj_evex_vmovq_xr(b, FJ_XMM1, JREG_RDX);
                fj_evex_vfpclasssd_kx(b, a_dp ? FJ_K2 : FJ_K1, FJ_XMM1, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            } else {
                FjXmm xb = fj_evex_load_f32(bc, sb, 0U);
                fj_evex_vcvtss2sd_xxx(b, FJ_XMM1, FJ_XMM1, xb);
            }
            if (a_dp && b_dp) {
                fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            }
            if (a_dp || b_dp) {
                fj_vex_kortestb(b, FJ_K1, FJ_K1);
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
            }
            if (fl != 0U) {
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
                if ((fl & 4U) != 0U) fj_evex_vandpd_xxm(b, FJ_XMM0, FJ_XMM0, JREG_RCX, FJ_JIT_ABS_F64);
                if ((fl & 2U) != 0U) fj_evex_vandpd_xxm(b, FJ_XMM1, FJ_XMM1, JREG_RCX, FJ_JIT_ABS_F64);
            }
            if (!is_mul && op2 == 2U) {
                if (bc->cur_st_live) {
                    fj_evex_vucomisd_xx(b, FJ_XMM0, FJ_XMM1);
                    jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
                    jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
                    jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
                    fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
                    fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
                    jit_mov_rr32(b, JREG_R15, JREG_RAX);
                    fj_bts_ri64(b, JREG_R15, 32U);
                    bc->known_st_tag = 1;
                }
                break;
            }
            if (is_mul) {
                fj_evex_vmulsd_xxx(b, FJ_XMM0, FJ_XMM0, FJ_XMM1);
                if ((fl & 1U) != 0U) {
                    fj_evex_vxorpd_xxm(b, FJ_XMM0, FJ_XMM0, JREG_RCX, FJ_JIT_SGN_F64);
                }
            } else {
                if (op2 == 0U)      fj_evex_vaddsd_xxx(b, FJ_XMM0, FJ_XMM0, FJ_XMM1);
                else if (op2 == 1U) fj_evex_vsubsd_xxx(b, FJ_XMM0, FJ_XMM0, FJ_XMM1);
                else                fj_evex_vsubsd_xxx(b, FJ_XMM0, FJ_XMM1, FJ_XMM0);
                if ((fl & 1U) != 0U) {
                    fj_evex_vandpd_xxm(b, FJ_XMM0, FJ_XMM0, JREG_RCX, FJ_JIT_ABS_F64);
                }
            }
            fj_evex_check_f64_norm(bc, FJ_XMM0);
            fj_evex_vmovq_rx(b, JREG_RAX, FJ_XMM0);
            uint8_t fb = is_mul ? (uint8_t)FPU_REG_MUL_FB : (uint8_t)FPU_REG_ALU_FB;
            fj_emit_store_slot64(b, fb, JREG_RAX, JREG_RCX);
            fj_emit_store_slot64(b, rd, JREG_RAX, JREG_RCX);
            fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << fb));
            fj_evex_discard_reg(bc, rd);
            fj_evex_discard_reg(bc, fb);
            if (bc->cur_st_live) {
                fj_emit_f64_status(bc, JREG_RAX);
            }
            break;
        }

        if ((type3 & 2U) != 0U) {
            fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sa);
            fj_emit_check_f64_norm(bc, JREG_RAX);
            if ((fl & 4U) != 0U) {
                jit_shl_ri64(b, JREG_RAX, 1U);
                jit_shr_ri64(b, JREG_RAX, 1U);
            }
            fj_movq_xr(b, FJ_XMM0, JREG_RAX);
        } else {
            fj_emit_check_norm_mask(bc, UINT64_C(1) << sa);
            bc->known_norm |= (UINT64_C(1) << sa);
            if ((fl & 4U) != 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
                jit_and_ri32(b, JREG_RAX, 0x7FFFFFFF);
                fj_movd_xr(b, FJ_XMM0, JREG_RAX);
                fj_sse_ss_xx(b, 0x5AU, FJ_XMM0, FJ_XMM0); /* cvtss2sd xmm0, xmm0 */
            } else {
                fj_cvtss2sd_xm(b, FJ_XMM0, JREG_RBX, FJ_REG_HI(sa));
            }
        }
        if ((type3 & 1U) != 0U) {
            fj_emit_load_slot64(b, JREG_RDX, JREG_RCX, sb);
            fj_emit_check_f64_norm(bc, JREG_RDX);
            if ((fl & 2U) != 0U) {
                jit_shl_ri64(b, JREG_RDX, 1U);
                jit_shr_ri64(b, JREG_RDX, 1U);
            }
            fj_movq_xr(b, FJ_XMM1, JREG_RDX);
        } else {
            fj_emit_check_norm_mask(bc, UINT64_C(1) << sb);
            bc->known_norm |= (UINT64_C(1) << sb);
            if ((fl & 2U) != 0U) {
                jit_mov_rm32(b, JREG_RDX, JREG_RBX, FJ_REG_HI(sb));
                jit_and_ri32(b, JREG_RDX, 0x7FFFFFFF);
                fj_movd_xr(b, FJ_XMM1, JREG_RDX);
                fj_sse_ss_xx(b, 0x5AU, FJ_XMM1, FJ_XMM1);
            } else {
                fj_cvtss2sd_xm(b, FJ_XMM1, JREG_RBX, FJ_REG_HI(sb));
            }
        }

        if (!is_mul && op2 == 2U) {
            fj_ucomisd_xx(b, FJ_XMM0, FJ_XMM1);
            jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
            jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
            jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
            fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
            fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 32U);
            bc->known_st_tag = 1;
            break;
        }

        if (is_mul) {
            fj_mulsd_xx(b, FJ_XMM0, FJ_XMM1);
            fj_movq_rx(b, JREG_RAX, FJ_XMM0);
            if ((fl & 1U) != 0U) {
                jit_mov_ri64(b, JREG_RCX, UINT64_C(0x8000000000000000));
                jit_xor_rr64(b, JREG_RAX, JREG_RCX);
            }
        } else {
            if (op2 == 0U) {
                fj_addsd_xx(b, FJ_XMM0, FJ_XMM1);
                fj_movq_rx(b, JREG_RAX, FJ_XMM0);
            } else if (op2 == 1U) {
                fj_subsd_xx(b, FJ_XMM0, FJ_XMM1);
                fj_movq_rx(b, JREG_RAX, FJ_XMM0);
            } else {
                fj_subsd_xx(b, FJ_XMM1, FJ_XMM0);
                fj_movq_rx(b, JREG_RAX, FJ_XMM1);
            }
            if ((fl & 1U) != 0U) {
                jit_shl_ri64(b, JREG_RAX, 1U);
                jit_shr_ri64(b, JREG_RAX, 1U);
            }
        }
        fj_emit_check_f64_norm(bc, JREG_RAX);
        uint8_t fb = is_mul ? (uint8_t)FPU_REG_MUL_FB : (uint8_t)FPU_REG_ALU_FB;
        fj_emit_store_slot64(b, fb, JREG_RAX, JREG_RCX);
        fj_emit_store_slot64(b, rd, JREG_RAX, JREG_RCX);
        fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << fb));
        fj_xcache_invalidate_reg(bc, rd);
        fj_xcache_invalidate_reg(bc, fb);
        fj_emit_f64_status(bc, JREG_RAX);
        break;
    }

    case FPU_UOP_F64_CHAIN: {
        /* Guaranteed flags == 3 (pure DP) */
        uint8_t sa = uop->src_a, sb = uop->src_b, sc = uop->src_c, sd = uop->src_d;
        uint8_t rd = uop->rd, aux = uop->aux;
        if (evex) {
            bool need_sb = ((aux & 0x10U) == 0U);
            bool need_sd = ((aux & 0x20U) == 0U && (aux & 3U) != 2U);
            fj_evex_flush_reg(bc, sa);
            if (need_sb) fj_evex_flush_reg(bc, sb);
            fj_evex_flush_reg(bc, sc);
            if (need_sd) fj_evex_flush_reg(bc, sd);

            FjXmm xm_tmp = fj_evex_alloc_pool_slot(bc, 0U);
            FjXmm xa_tmp = fj_evex_alloc_pool_slot(bc, UINT32_C(1) << xm_tmp);

            fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sa);
            fj_evex_vmovq_xr(b, xm_tmp, JREG_RAX);
            fj_evex_vfpclasssd_kx(b, FJ_K1, xm_tmp, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            if (need_sb) {
                fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sb);
                fj_evex_vmovq_xr(b, FJ_XMM0, JREG_RAX);
                fj_evex_vfpclasssd_kx(b, FJ_K2, FJ_XMM0, FJ_FPCLASS_NOT_NORM_OR_ZERO);
                fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            }
            fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sc);
            fj_evex_vmovq_xr(b, xa_tmp, JREG_RAX);
            fj_evex_vfpclasssd_kx(b, FJ_K2, xa_tmp, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            if (need_sd) {
                fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sd);
                fj_evex_vmovq_xr(b, FJ_XMM1, JREG_RAX);
                fj_evex_vfpclasssd_kx(b, FJ_K2, FJ_XMM1, FJ_FPCLASS_NOT_NORM_OR_ZERO);
                fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            }
            fj_vex_kortestb(b, FJ_K1, FJ_K1);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));

            bool need_jit_ptr = ((aux & 0x04U) != 0U) ||
                                ((aux & 0x08U) != 0U) ||
                                ((aux & 0x20U) != 0U && (aux & 3U) == 3U) ||
                                ((aux & 0x20U) == 0U && (aux & 3U) == 2U);
            if (need_jit_ptr) {
                jit_mov_rm64(b, JREG_RCX, JREG_RBP, FJ_CTX_JIT);
            }
            if (need_sb) {
                fj_evex_vmulsd_xxx(b, xm_tmp, xm_tmp, FJ_XMM0);
            }
            if ((aux & 0x04U) != 0U) {
                fj_evex_vxorpd_xxm(b, xm_tmp, xm_tmp, JREG_RCX, FJ_JIT_SGN_F64);
            }
            if ((aux & 0x20U) == 0U) {
                uint8_t alu_l = aux & 3U;
                if (alu_l == 0U) {
                    fj_evex_vaddsd_xxx(b, xa_tmp, xa_tmp, FJ_XMM1);
                } else if (alu_l == 1U) {
                    fj_evex_vsubsd_xxx(b, xa_tmp, xa_tmp, FJ_XMM1);
                } else if (alu_l == 2U) {
                    jit_mov_rm64(b, JREG_RAX, JREG_RCX, FJ_JIT_TWO_F64);
                    fj_evex_vmovq_xr(b, FJ_XMM1, JREG_RAX);
                    fj_evex_vsubsd_xxx(b, xa_tmp, FJ_XMM1, xa_tmp);
                } else {
                    fj_evex_vsubsd_xxx(b, xa_tmp, FJ_XMM1, xa_tmp);
                }
            }
            bool neg_alu = ((aux & 0x08U) != 0U) ^ (((aux & 0x20U) != 0U) && ((aux & 3U) == 3U));
            if (neg_alu) {
                fj_evex_vxorpd_xxm(b, xa_tmp, xa_tmp, JREG_RCX, FJ_JIT_SGN_F64);
            }
            fj_evex_vfpclasssd_kx(b, FJ_K1, xm_tmp, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            fj_evex_vfpclasssd_kx(b, FJ_K2, xa_tmp, FJ_FPCLASS_NOT_NORM_OR_ZERO);
            fj_vex_korb(b, FJ_K1, FJ_K1, FJ_K2);
            fj_vex_kortestb(b, FJ_K1, FJ_K1);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));

            fj_evex_vmovq_rx(b, JREG_RAX, xm_tmp);
            fj_evex_vmovq_rx(b, JREG_RDX, xa_tmp);
            fj_emit_store_slot64(b, FPU_REG_MUL_FB, JREG_RAX, JREG_RCX);
            fj_emit_store_slot64(b, FPU_REG_ALU_FB, JREG_RDX, JREG_RCX);
            JitReg sel = ((aux & 0x40U) != 0U) ? JREG_RAX : JREG_RDX;
            fj_emit_store_slot64(b, rd, sel, JREG_RCX);
            fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) |
                                      (UINT64_C(1) << FPU_REG_MUL_FB) |
                                      (UINT64_C(1) << FPU_REG_ALU_FB));
            fj_evex_discard_reg(bc, rd);
            fj_evex_discard_reg(bc, FPU_REG_MUL_FB);
            fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
            if (bc->cur_st_live) {
                fj_emit_f64_status(bc, sel);
            }
            break;
        }

        fj_xcache_invalidate_all(bc);
        fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sa);
        fj_emit_check_f64_norm(bc, JREG_RAX);
        fj_movq_xr(b, FJ_XMM0, JREG_RAX);
        if ((aux & 0x10U) == 0U) {
            fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sb);
            fj_emit_check_f64_norm(bc, JREG_RAX);
            fj_movq_xr(b, FJ_XMM1, JREG_RAX);
            fj_mulsd_xx(b, FJ_XMM0, FJ_XMM1);
        }
        fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sc);
        fj_emit_check_f64_norm(bc, JREG_RAX);
        fj_movq_xr(b, FJ_XMM2, JREG_RAX);
        if ((aux & 0x20U) == 0U) {
            uint8_t alu_l = aux & 3U;
            if (alu_l == 2U) {
                jit_mov_ri64(b, JREG_RAX, UINT64_C(0x4000000000000000)); /* 2.0 */
                fj_movq_xr(b, FJ_XMM3, JREG_RAX);
                fj_subsd_xx(b, FJ_XMM3, FJ_XMM2);
                fj_movaps_xx(b, FJ_XMM2, FJ_XMM3);
            } else {
                fj_emit_load_slot64(b, JREG_RAX, JREG_RCX, sd);
                fj_emit_check_f64_norm(bc, JREG_RAX);
                fj_movq_xr(b, FJ_XMM3, JREG_RAX);
                if (alu_l == 0U) {
                    fj_addsd_xx(b, FJ_XMM2, FJ_XMM3);
                } else if (alu_l == 1U) {
                    fj_subsd_xx(b, FJ_XMM2, FJ_XMM3);
                } else {
                    fj_subsd_xx(b, FJ_XMM3, FJ_XMM2);
                    fj_movaps_xx(b, FJ_XMM2, FJ_XMM3);
                }
            }
        }
        fj_movq_rx(b, JREG_RAX, FJ_XMM0); /* umr */
        fj_movq_rx(b, JREG_RDX, FJ_XMM2); /* uar */
        if ((aux & 0x20U) != 0U && (aux & 3U) == 3U) {
            jit_mov_ri64(b, JREG_RCX, UINT64_C(0x8000000000000000));
            jit_xor_rr64(b, JREG_RDX, JREG_RCX);
        }
        if ((aux & 0x04U) != 0U) {
            jit_mov_ri64(b, JREG_RCX, UINT64_C(0x8000000000000000));
            jit_xor_rr64(b, JREG_RAX, JREG_RCX);
        }
        if ((aux & 0x08U) != 0U) {
            jit_mov_ri64(b, JREG_RCX, UINT64_C(0x8000000000000000));
            jit_xor_rr64(b, JREG_RDX, JREG_RCX);
        }
        fj_emit_check_f64_norm(bc, JREG_RAX);
        fj_emit_check_f64_norm(bc, JREG_RDX);
        fj_emit_store_slot64(b, FPU_REG_MUL_FB, JREG_RAX, JREG_RCX);
        fj_emit_store_slot64(b, FPU_REG_ALU_FB, JREG_RDX, JREG_RCX);
        JitReg sel = ((aux & 0x40U) != 0U) ? JREG_RAX : JREG_RDX;
        fj_emit_store_slot64(b, rd, sel, JREG_RCX);
        fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) |
                                  (UINT64_C(1) << FPU_REG_MUL_FB) |
                                  (UINT64_C(1) << FPU_REG_ALU_FB));
        fj_emit_f64_status(bc, sel);
        break;
    }

    case FPU_UOP_INT_ALU2: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd, aux = uop->aux, fl = uop->flags;
        int ga = fj_gcache_find(bc, sa);
        int gb = fj_gcache_find(bc, sb);
        if (ga < 0) fj_evex_flush_reg(bc, sa);
        if (gb < 0) fj_evex_flush_reg(bc, sb);
        if ((aux & 0x40U) != 0U) {
            fj_evex_load_i32(bc, JREG_RAX, sa);
            switch (aux & 7U) {
            case 0U:
                if (gb >= 0) jit_and_rr32(b, JREG_RAX, (JitReg)gb);
                else { jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(sb)); jit_and_rr32(b, JREG_RAX, JREG_RCX); }
                break;
            case 1U:
                fj_evex_load_i32(bc, JREG_RCX, sb);
                jit_not_r32(b, JREG_RCX);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 2U:
                jit_not_r32(b, JREG_RAX);
                if (gb >= 0) jit_and_rr32(b, JREG_RAX, (JitReg)gb);
                else { jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(sb)); jit_and_rr32(b, JREG_RAX, JREG_RCX); }
                break;
            case 3U:
                if (gb >= 0) jit_or_rr32(b, JREG_RAX, (JitReg)gb);
                else         fj_or_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
                jit_not_r32(b, JREG_RAX);
                break;
            case 4U:
                if (gb >= 0) jit_or_rr32(b, JREG_RAX, (JitReg)gb);
                else         fj_or_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
                break;
            case 5U:
                if (gb >= 0) jit_xor_rr32(b, JREG_RAX, (JitReg)gb);
                else         jit_xor_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
                break;
            default:
                jit_mov_ri32(b, JREG_RAX, 0U);
                break;
            }
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
            fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
            fj_evex_discard_reg(bc, rd);
            fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
            fj_gcache_store(bc, rd, JREG_RAX);
            if (bc->cur_st_live) {
                jit_mov_rr32(b, JREG_R15, JREG_RAX);
                fj_bts_ri64(b, JREG_R15, 33U); /* tag=2 (lazy int) */
                bc->known_st_tag = 2;
            }
            break;
        }
        bool uns_p = ((aux & 0x80U) != 0U);
        uint8_t op2 = aux & 3U;
        if (op2 == 2U) {
            if (!bc->cur_st_live) {
                break;
            }
            fj_evex_load_i32(bc, JREG_RAX, sa);
            fj_evex_load_i32(bc, JREG_RCX, sb);
            if (uns_p) {
                jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
                jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
                jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
                jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
                fj_cmov_rr32(b, JCC_B, JREG_RAX, JREG_RCX);
                fj_cmov_rr32(b, JCC_A, JREG_RAX, JREG_RDX);
            } else {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
                jit_movsx_r64_r32(b, JREG_RCX, JREG_RCX);
                if ((fl & 4U) != 0U) {
                    jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                    fj_neg_r64(b, JREG_RDX);
                    jit_test_rr64(b, JREG_RAX, JREG_RAX);
                    jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
                }
                if ((fl & 2U) != 0U) {
                    jit_mov_rr64(b, JREG_RDX, JREG_RCX);
                    fj_neg_r64(b, JREG_RDX);
                    jit_test_rr64(b, JREG_RCX, JREG_RCX);
                    jit_cmov_rr64(b, JCC_S, JREG_RCX, JREG_RDX);
                }
                jit_cmp_rr64(b, JREG_RAX, JREG_RCX);
                jit_mov_ri32(b, JREG_RAX, FPU_ST_Z);
                jit_mov_ri32(b, JREG_RCX, FPU_ST_N | FPU_ST_NXOROV);
                jit_mov_ri32(b, JREG_RDX, FPU_ST_GT);
                fj_cmov_rr32(b, JCC_L, JREG_RAX, JREG_RCX);
                fj_cmov_rr32(b, JCC_G, JREG_RAX, JREG_RDX);
            }
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 32U);
            bc->known_st_tag = 1;
            break;
        }
        if (uns_p) {
            if (op2 == 0U) {
                fj_evex_load_i32(bc, JREG_RAX, sa);
                if (gb >= 0) jit_add_rr32(b, JREG_RAX, (JitReg)gb);
                else         jit_add_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
            } else if (op2 == 1U) {
                fj_evex_load_i32(bc, JREG_RAX, sa);
                if (gb >= 0) jit_sub_rr32(b, JREG_RAX, (JitReg)gb);
                else         jit_sub_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
            } else {
                fj_evex_load_i32(bc, JREG_RAX, sb);
                if (ga >= 0) jit_sub_rr32(b, JREG_RAX, (JitReg)ga);
                else         jit_sub_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
            }
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_B)); /* CF=1 -> unsigned overflow */
        } else if (fl == 0U) {
            if (op2 == 0U) {
                fj_evex_load_i32(bc, JREG_RAX, sa);
                if (gb >= 0) jit_add_rr32(b, JREG_RAX, (JitReg)gb);
                else         jit_add_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
            } else if (op2 == 1U) {
                fj_evex_load_i32(bc, JREG_RAX, sa);
                if (gb >= 0) jit_sub_rr32(b, JREG_RAX, (JitReg)gb);
                else         jit_sub_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sb));
            } else {
                fj_evex_load_i32(bc, JREG_RAX, sb);
                if (ga >= 0) jit_sub_rr32(b, JREG_RAX, (JitReg)ga);
                else         jit_sub_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(sa));
            }
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_O)); /* OF=1 -> signed overflow */
        } else {
            fj_evex_load_i32(bc, JREG_RAX, sa);
            fj_evex_load_i32(bc, JREG_RCX, sb);
            jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
            jit_movsx_r64_r32(b, JREG_RCX, JREG_RCX);
            if ((fl & 4U) != 0U) {
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
            }
            if ((fl & 2U) != 0U) {
                jit_mov_rr64(b, JREG_RDX, JREG_RCX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RCX, JREG_RCX);
                jit_cmov_rr64(b, JCC_S, JREG_RCX, JREG_RDX);
            }
            if (op2 == 0U) {
                jit_add_rr64(b, JREG_RAX, JREG_RCX);
            } else if (op2 == 1U) {
                jit_sub_rr64(b, JREG_RAX, JREG_RCX);
            } else {
                jit_sub_rr64(b, JREG_RCX, JREG_RAX);
                jit_mov_rr64(b, JREG_RAX, JREG_RCX);
            }
            if ((fl & 1U) != 0U) {
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
            }
            jit_movsx_r64_r32(b, JREG_RDX, JREG_RAX);
            jit_cmp_rr64(b, JREG_RDX, JREG_RAX);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
        fj_evex_discard_reg(bc, rd);
        fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
        fj_gcache_store(bc, rd, JREG_RAX);
        if (bc->cur_st_live) {
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 33U);
            bc->known_st_tag = 2;
        }
        break;
    }

    case FPU_UOP_INT_ALU1: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd;
        bool va = ((uop->flags & 1U) != 0U);
        bool uns_p = ((uop->flags & 2U) != 0U);
        uint8_t sub4 = uop->aux;
        if (sub4 == 5U) {
            if (fj_gcache_find(bc, sb) < 0) fj_evex_flush_reg(bc, sb);
        } else if (sub4 == 8U || sub4 == 9U || sub4 == 13U) {
            if (fj_gcache_find(bc, sa) < 0) fj_evex_flush_reg(bc, sa);
            if (fj_gcache_find(bc, sb) < 0) fj_evex_flush_reg(bc, sb);
        } else {
            if (fj_gcache_find(bc, sa) < 0) fj_evex_flush_reg(bc, sa);
        }
        switch (sub4) {
        case 0U:
            fj_evex_load_i32(bc, JREG_RAX, sa);
            if (!uns_p && va) {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
                jit_movsx_r64_r32(b, JREG_RDX, JREG_RAX);
                jit_cmp_rr64(b, JREG_RDX, JREG_RAX);
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
            }
            break;
        case 1U:
            fj_evex_load_i32(bc, JREG_RAX, sa);
            if (!uns_p && va) {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_NS, JREG_RAX, JREG_RDX); /* -abs(sa) */
                /* Note: -abs(INT32_MIN) == INT32_MIN, never overflows! */
            } else {
                jit_neg_r32(b, JREG_RAX);
                if (!uns_p) {
                    fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_O));
                }
            }
            break;
        case 2U:
            fj_evex_load_i32(bc, JREG_RAX, sa);
            jit_not_r32(b, JREG_RAX);
            break;
        case 5U:
            fj_evex_load_i32(bc, JREG_RAX, sb);
            if (!uns_p && va) {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
                jit_movsx_r64_r32(b, JREG_RDX, JREG_RAX);
                jit_cmp_rr64(b, JREG_RDX, JREG_RAX);
                fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
            }
            break;
        case 8U:
        case 9U:
        case 13U:
            fj_evex_load_i32(bc, JREG_RAX, sa);
            fj_evex_load_i32(bc, JREG_RCX, sb);
            jit_shr_ri32(b, JREG_RCX, 23U);
            if (sub4 == 8U)      fj_shl_r32_cl(b, JREG_RAX);
            else if (sub4 == 9U) fj_shr_r32_cl(b, JREG_RAX);
            else                 fj_sar_r32_cl(b, JREG_RAX);
            break;
        default:
            fj_evex_load_i32(bc, JREG_RAX, sa);
            break;
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_ALU_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_ALU_FB));
        fj_evex_discard_reg(bc, rd);
        fj_evex_discard_reg(bc, FPU_REG_ALU_FB);
        fj_gcache_store(bc, rd, JREG_RAX);
        if (bc->cur_st_live) {
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 33U);
            bc->known_st_tag = 2;
        }
        break;
    }

    case FPU_UOP_INT_MUL: {
        uint8_t sa = uop->src_a, sb = uop->src_b, rd = uop->rd, fl = uop->flags;
        if (fj_gcache_find(bc, sa) < 0) fj_evex_flush_reg(bc, sa);
        if (fj_gcache_find(bc, sb) < 0) fj_evex_flush_reg(bc, sb);
        fj_evex_load_i32(bc, JREG_RAX, sa);
        fj_evex_load_i32(bc, JREG_RCX, sb);
        if (uop->aux != 0U) {
            fj_mul_r32(b, JREG_RCX); /* edx:eax = eax * ecx */
            jit_test_rr32(b, JREG_RDX, JREG_RDX);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
            if ((fl & 1U) != 0U) {
                jit_neg_r32(b, JREG_RAX);
            }
        } else {
            jit_movsx_r64_r32(b, JREG_RAX, JREG_RAX);
            jit_movsx_r64_r32(b, JREG_RCX, JREG_RCX);
            if ((fl & 4U) != 0U) {
                jit_mov_rr64(b, JREG_RDX, JREG_RAX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RAX, JREG_RAX);
                jit_cmov_rr64(b, JCC_S, JREG_RAX, JREG_RDX);
            }
            if ((fl & 2U) != 0U) {
                jit_mov_rr64(b, JREG_RDX, JREG_RCX);
                fj_neg_r64(b, JREG_RDX);
                jit_test_rr64(b, JREG_RCX, JREG_RCX);
                jit_cmov_rr64(b, JCC_S, JREG_RCX, JREG_RDX);
            }
            fj_imul_rr64(b, JREG_RAX, JREG_RCX);
            if ((fl & 1U) != 0U) {
                fj_neg_r64(b, JREG_RAX);
            }
            jit_movsx_r64_r32(b, JREG_RDX, JREG_RAX);
            jit_cmp_rr64(b, JREG_RDX, JREG_RAX);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MUL_FB), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_clr_norm_bits(bc, (UINT64_C(1) << rd) | (UINT64_C(1) << FPU_REG_MUL_FB));
        fj_evex_discard_reg(bc, rd);
        fj_evex_discard_reg(bc, FPU_REG_MUL_FB);
        fj_gcache_store(bc, rd, JREG_RAX);
        if (bc->cur_st_live) {
            jit_mov_rr32(b, JREG_R15, JREG_RAX);
            fj_bts_ri64(b, JREG_R15, 33U);
            bc->known_st_tag = 2;
        }
        break;
    }

    case FPU_UOP_LD_DIR_SP1: {
        uint8_t rd = uop->rd;
        uint32_t w = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
        if (evex) {
            fj_evex_discard_reg(bc, rd);
            if (((bc->cur_norm_live >> rd) & 1U) != 0U) {
                FjXmm dst_x = fj_evex_alloc_pool_slot(bc, 0U);
                fj_evex_vmovss_xm(b, dst_x, JREG_R12, (int32_t)(w * 4U));
                fj_evex_vmovss_mx(b, JREG_RBX, FJ_REG_HI(rd), dst_x);
                bc->reg_xmm[rd]   = (int8_t)dst_x;
                bc->reg_dirty[rd] = 0U;
                fj_emit_update_norm_bit_from_xmm(bc, dst_x, rd);
            } else {
                jit_mov_rm32(b, JREG_RAX, JREG_R12, (int32_t)(w * 4U));
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
                fj_gcache_store(bc, rd, JREG_RAX);
                bc->known_norm &= ~(UINT64_C(1) << rd);
            }
            break;
        }
        jit_mov_rm32(b, JREG_RAX, JREG_R12, (int32_t)(w * 4U));
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        fj_emit_update_norm_bit_from_u32(bc, JREG_RAX, rd);
        fj_xcache_invalidate_reg(bc, rd);
        break;
    }

    case FPU_UOP_LD_DIR_SPN: {
        uint8_t rd = uop->rd;
        uint32_t cnt = (uint32_t)uop->imm16;
        uint32_t base = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
        uint32_t i = 0U;
        if (base + cnt <= FT_SPAD_WORDS) {
            for (; i + 4U <= cnt; i += 4U) {
                if (evex) {
                    fj_emit_ld4_evex(bc, JREG_R12, (int32_t)((base + i) * 4U), (uint8_t)(rd + i));
                } else {
                    fj_emit_ld4_sse2(bc, JREG_R12, (int32_t)((base + i) * 4U), (uint8_t)(rd + i));
                }
            }
        }
        for (; i < cnt; i++) {
            uint32_t w = (base + i) & (FT_SPAD_WORDS - 1U);
            uint8_t dst_r = (uint8_t)(rd + i);
            if (evex) {
                fj_evex_discard_reg(bc, dst_r);
                if (((bc->cur_norm_live >> dst_r) & 1U) != 0U) {
                    FjXmm dst_x = fj_evex_alloc_pool_slot(bc, 0U);
                    fj_evex_vmovss_xm(b, dst_x, JREG_R12, (int32_t)(w * 4U));
                    fj_evex_vmovss_mx(b, JREG_RBX, FJ_REG_HI(dst_r), dst_x);
                    bc->reg_xmm[dst_r]   = (int8_t)dst_x;
                    bc->reg_dirty[dst_r] = 0U;
                    fj_emit_update_norm_bit_from_xmm(bc, dst_x, dst_r);
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_R12, (int32_t)(w * 4U));
                    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(dst_r), JREG_RAX);
                    bc->known_norm &= ~(UINT64_C(1) << dst_r);
                }
            } else {
                jit_mov_rm32(b, JREG_RAX, JREG_R12, (int32_t)(w * 4U));
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(dst_r), JREG_RAX);
                fj_emit_update_norm_bit_from_u32(bc, JREG_RAX, dst_r);
                fj_xcache_invalidate_reg(bc, dst_r);
            }
        }
        break;
    }

    case FPU_UOP_LD_IND_SP1: {
        uint8_t rd = uop->rd;
        jit_mov_rm32(b, JREG_R8, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
        jit_mov_rr32(b, JREG_R9, JREG_R8);
        jit_and_ri32(b, JREG_R9, (int32_t)(FT_SPAD_WORDS - 1U));
        if (evex) {
            jit_add_ri32(b, JREG_R8, 1);
            jit_and_ri32(b, JREG_R8, 0x1FFFF);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_R8);
            fj_evex_discard_reg(bc, rd);
            if (((bc->cur_norm_live >> rd) & 1U) != 0U) {
                FjXmm dst_x = fj_evex_alloc_pool_slot(bc, 0U);
                jit_lea_sib64(b, JREG_R10, JREG_R12, JREG_R9, 2U, 0);
                fj_evex_vmovss_xm(b, dst_x, JREG_R10, 0);
                fj_evex_vmovss_mx(b, JREG_RBX, FJ_REG_HI(rd), dst_x);
                bc->reg_xmm[rd]   = (int8_t)dst_x;
                bc->reg_dirty[rd] = 0U;
                fj_emit_update_norm_bit_from_xmm(bc, dst_x, rd);
            } else {
                jit_mov_rm32_sib(b, JREG_RAX, JREG_R12, JREG_R9, 2U, 0);
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
                bc->known_norm &= ~(UINT64_C(1) << rd);
            }
            break;
        }
        jit_mov_rm32_sib(b, JREG_RAX, JREG_R12, JREG_R9, 2U, 0);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        jit_add_ri32(b, JREG_R8, 1);
        jit_and_ri32(b, JREG_R8, 0x1FFFF);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_R8);
        fj_emit_update_norm_bit_from_u32(bc, JREG_RAX, rd);
        fj_xcache_invalidate_reg(bc, rd);
        break;
    }

    case FPU_UOP_LD_IND_SPN: {
        uint8_t rd = uop->rd;
        uint32_t cnt = (uint32_t)uop->imm16; /* guaranteed 2..10 */
        jit_mov_rm32(b, JREG_R8, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
        jit_mov_rr32(b, JREG_R9, JREG_R8);
        jit_and_ri32(b, JREG_R9, (int32_t)(FT_SPAD_WORDS - 1U));
        jit_add_ri32(b, JREG_R8, (int32_t)cnt);
        jit_and_ri32(b, JREG_R8, 0x1FFFF);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_R8);

        if (evex) {
            for (uint32_t k = 0U; k < cnt; k++) {
                fj_evex_discard_reg(bc, (uint8_t)(rd + k));
            }
        }

        jit_cmp_ri32(b, JREG_R9, (int32_t)(FT_SPAD_WORDS - cnt));
        uint32_t j_wrap = jit_jcc_rel32_ph(b, JCC_A);
        jit_lea_sib64(b, JREG_R10, JREG_R12, JREG_R9, 2U, 0);
        uint32_t i = 0U;
        for (; i + 4U <= cnt; i += 4U) {
            if (evex) {
                fj_emit_ld4_evex(bc, JREG_R10, (int32_t)(i * 4U), (uint8_t)(rd + i));
            } else {
                fj_emit_ld4_sse2(bc, JREG_R10, (int32_t)(i * 4U), (uint8_t)(rd + i));
            }
        }
        for (; i < cnt; i++) {
            uint8_t dst_r = (uint8_t)(rd + i);
            if (evex) {
                if (((bc->cur_norm_live >> dst_r) & 1U) != 0U) {
                    fj_evex_vmovss_xm(b, FJ_XMM0, JREG_R10, (int32_t)(i * 4U));
                    fj_evex_vmovss_mx(b, JREG_RBX, FJ_REG_HI(dst_r), FJ_XMM0);
                    fj_emit_update_norm_bit_from_xmm(bc, FJ_XMM0, dst_r);
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_R10, (int32_t)(i * 4U));
                    jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(dst_r), JREG_RAX);
                    bc->known_norm &= ~(UINT64_C(1) << dst_r);
                }
            } else {
                jit_mov_rm32(b, JREG_RAX, JREG_R10, (int32_t)(i * 4U));
                jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(dst_r), JREG_RAX);
                fj_emit_update_norm_bit_from_u32(bc, JREG_RAX, dst_r);
                fj_xcache_invalidate_reg(bc, dst_r);
            }
        }
        uint32_t j_done = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_wrap, b->pos);
        for (uint32_t k = 0U; k < cnt; k++) {
            uint8_t dst_r = (uint8_t)(rd + k);
            jit_lea_disp32(b, JREG_R10, JREG_R9, (int32_t)k);
            jit_and_ri32(b, JREG_R10, (int32_t)(FT_SPAD_WORDS - 1U));
            jit_mov_rm32_sib(b, JREG_RAX, JREG_R12, JREG_R10, 2U, 0);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(dst_r), JREG_RAX);
            if (!evex || ((bc->cur_norm_live >> dst_r) & 1U) != 0U) {
                fj_emit_update_norm_bit_from_u32(bc, JREG_RAX, dst_r);
            } else {
                bc->known_norm &= ~(UINT64_C(1) << dst_r);
            }
        }
        jit_patch_rel32(b, j_done, b->pos);
        break;
    }

    case FPU_UOP_LD_SP_GEN: {
        /* Guaranteed aux != 0: cnt == 1, rd == MCADDR or LOOPCT */
        uint8_t rd = uop->rd;
        uint32_t mask = k_reg_wr_mask[rd];
        if (uop->flags != 0U) {
            uint32_t w = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
            jit_mov_rm32(b, JREG_RAX, JREG_R12, (int32_t)(w * 4U));
            if (mask != UINT32_C(0xFFFFFFFF)) {
                jit_and_ri32(b, JREG_RAX, (int32_t)mask);
            }
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
        } else {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
            jit_and_ri32(b, JREG_RCX, (int32_t)(FT_SPAD_WORDS - 1U));
            jit_mov_rm32_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 2U, 0);
            if (mask != UINT32_C(0xFFFFFFFF)) {
                jit_and_ri32(b, JREG_RAX, (int32_t)mask);
            }
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(rd), JREG_RAX);
            /* Match C lines 2672-2675: reload MCADDR after reg write, then +1 & 0x1FFFF */
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
            jit_add_ri32(b, JREG_RCX, 1);
            jit_and_ri32(b, JREG_RCX, 0x1FFFF);
            jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_RCX);
        }
        break;
    }

    case FPU_UOP_ST_DIR_SP1: {
        uint8_t rd = uop->rd;
        uint32_t w = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
        fj_evex_flush_reg(bc, rd);
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_JIT);
        fj_test_mi8(b, JREG_R10, FJ_JIT_BITMAP + (int32_t)(w >> 3), (uint8_t)(1U << (w & 7U)));
        fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));

        if (evex && bc->reg_xmm[rd] >= 0) {
            fj_evex_vmovss_mx(b, JREG_R12, (int32_t)(w * 4U), (FjXmm)bc->reg_xmm[rd]);
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(rd));
            jit_mov_mr32(b, JREG_R12, (int32_t)(w * 4U), JREG_RAX);
        }
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_DIRTY);
        jit_test_rr64(b, JREG_R10, JREG_R10);
        uint32_t j_nod = jit_jcc_rel32_ph(b, JCC_E);
        fj_or_mi32(b, JREG_R10, FJ_SPAD_DIRTY_OFF, UINT32_C(1) << (w >> 10));
        jit_patch_rel32(b, j_nod, b->pos);
        break;
    }

    case FPU_UOP_ST_DIR_SPN: {
        uint8_t rd = uop->rd;
        uint32_t cnt = (uint32_t)uop->imm16;
        uint32_t base = (uint32_t)uop->extra & (FT_SPAD_WORDS - 1U);
        for (uint32_t i = 0U; i < cnt; i++) {
            fj_evex_flush_reg(bc, (uint8_t)(rd + i));
        }
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_JIT);
        for (uint32_t i = 0U; i < cnt; i++) {
            uint32_t w = (base + i) & (FT_SPAD_WORDS - 1U);
            fj_test_mi8(b, JREG_R10, FJ_JIT_BITMAP + (int32_t)(w >> 3), (uint8_t)(1U << (w & 7U)));
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_NE));
        }
        for (uint32_t i = 0U; i < cnt; i++) {
            uint32_t w = (base + i) & (FT_SPAD_WORDS - 1U);
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(rd + i));
            jit_mov_mr32(b, JREG_R12, (int32_t)(w * 4U), JREG_RAX);
        }
        uint32_t p0 = base >> 10;
        uint32_t p1 = ((base + cnt - 1U) & (FT_SPAD_WORDS - 1U)) >> 10;
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_DIRTY);
        jit_test_rr64(b, JREG_R10, JREG_R10);
        uint32_t j_nod = jit_jcc_rel32_ph(b, JCC_E);
        fj_or_mi32(b, JREG_R10, FJ_SPAD_DIRTY_OFF, (UINT32_C(1) << p0) | (UINT32_C(1) << p1));
        jit_patch_rel32(b, j_nod, b->pos);
        break;
    }

    case FPU_UOP_ST_IND_SP1: {
        uint8_t rd = uop->rd;
        fj_evex_flush_reg(bc, rd);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
        jit_mov_rr32(b, JREG_RDX, JREG_RCX);
        jit_and_ri32(b, JREG_RDX, (int32_t)(FT_SPAD_WORDS - 1U));
        /* Fast max_code_pc bypass: data writes above compiled code skip bitmap lookup! */
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_JIT);
        jit_cmp_rm32(b, JREG_RDX, JREG_R10, FJ_JIT_MAX_PC);
        uint32_t j_above = jit_jcc_rel32_ph(b, JCC_AE);
        jit_mov_rr32(b, JREG_R8, JREG_RDX);
        jit_shr_ri32(b, JREG_R8, 6U);
        jit_mov_rm64_sib(b, JREG_R8, JREG_R10, JREG_R8, 3U, FJ_JIT_BITMAP);
        jit_bt_rr64(b, JREG_R8, JREG_RDX);
        fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_B)); /* CF=1 -> compiled code word! */
        jit_patch_rel32(b, j_above, b->pos);

        int gr = fj_gcache_find(bc, rd);
        if (gr >= 0) {
            fj_mov_mr32_sib(b, JREG_R12, JREG_RDX, 2U, 0, (JitReg)gr);
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(rd));
            fj_mov_mr32_sib(b, JREG_R12, JREG_RDX, 2U, 0, JREG_RAX);
        }
        jit_add_ri32(b, JREG_RCX, 1);
        jit_and_ri32(b, JREG_RCX, 0x1FFFF);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_RCX);

        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_DIRTY);
        jit_test_rr64(b, JREG_R10, JREG_R10);
        uint32_t j_nod = jit_jcc_rel32_ph(b, JCC_E);
        /* Fast 1-uop shift+or (avoid 12-uop microcoded bts [mem], r32!) */
        jit_mov_rr32(b, JREG_RCX, JREG_RDX);
        jit_shr_ri32(b, JREG_RCX, 10U);
        jit_mov_ri32(b, JREG_RAX, 1U);
        fj_shl_r32_cl(b, JREG_RAX);
        jit_alu_mr(b, false, 0x09U, JREG_R10, FJ_SPAD_DIRTY_OFF, JREG_RAX);
        jit_patch_rel32(b, j_nod, b->pos);
        break;
    }

    case FPU_UOP_ST_IND_SPN: {
        uint8_t rd = uop->rd;
        uint32_t cnt = (uint32_t)uop->imm16; /* 2..10 */
        for (uint32_t i = 0U; i < cnt; i++) {
            fj_evex_flush_reg(bc, (uint8_t)(rd + i));
        }
        jit_mov_rm32(b, JREG_R8, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
        jit_mov_rr32(b, JREG_R9, JREG_R8);
        jit_and_ri32(b, JREG_R9, (int32_t)(FT_SPAD_WORDS - 1U));
        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_JIT);
        /* Pre-check ALL target words against code_bitmap using fast register bt */
        for (uint32_t i = 0U; i < cnt; i++) {
            jit_lea_disp32(b, JREG_RDX, JREG_R9, (int32_t)i);
            jit_and_ri32(b, JREG_RDX, (int32_t)(FT_SPAD_WORDS - 1U));
            jit_mov_rr32(b, JREG_RCX, JREG_RDX);
            jit_shr_ri32(b, JREG_RCX, 6U);
            jit_mov_rm64_sib(b, JREG_RCX, JREG_R10, JREG_RCX, 3U, FJ_JIT_BITMAP);
            jit_bt_rr64(b, JREG_RCX, JREG_RDX);
            fj_add_bail(bc, jit_jcc_rel32_ph(b, JCC_B));
        }

        jit_cmp_ri32(b, JREG_R9, (int32_t)(FT_SPAD_WORDS - cnt));
        uint32_t j_wrap = jit_jcc_rel32_ph(b, JCC_A);
        jit_lea_sib64(b, JREG_R10, JREG_R12, JREG_R9, 2U, 0);
        for (uint32_t i = 0U; i < cnt; i++) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(rd + i));
            jit_mov_mr32(b, JREG_R10, (int32_t)(i * 4U), JREG_RAX);
        }
        uint32_t j_copied = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_wrap, b->pos);
        for (uint32_t i = 0U; i < cnt; i++) {
            jit_lea_disp32(b, JREG_RDX, JREG_R9, (int32_t)i);
            jit_and_ri32(b, JREG_RDX, (int32_t)(FT_SPAD_WORDS - 1U));
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(rd + i));
            fj_mov_mr32_sib(b, JREG_R12, JREG_RDX, 2U, 0, JREG_RAX);
        }
        jit_patch_rel32(b, j_copied, b->pos);

        jit_add_ri32(b, JREG_R8, (int32_t)cnt);
        jit_and_ri32(b, JREG_R8, 0x1FFFF);
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), JREG_R8);

        jit_mov_rm64(b, JREG_R10, JREG_RBP, FJ_CTX_DIRTY);
        jit_test_rr64(b, JREG_R10, JREG_R10);
        uint32_t j_nod = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rr32(b, JREG_RCX, JREG_R9);
        jit_shr_ri32(b, JREG_RCX, 10U);
        jit_mov_ri32(b, JREG_RAX, 1U);
        fj_shl_r32_cl(b, JREG_RAX);
        jit_lea_disp32(b, JREG_RCX, JREG_R9, (int32_t)(cnt - 1U));
        jit_and_ri32(b, JREG_RCX, (int32_t)(FT_SPAD_WORDS - 1U));
        jit_shr_ri32(b, JREG_RCX, 10U);
        jit_mov_ri32(b, JREG_RDX, 1U);
        fj_shl_r32_cl(b, JREG_RDX);
        jit_or_rr32(b, JREG_RAX, JREG_RDX);
        jit_alu_mr(b, false, 0x09U, JREG_R10, FJ_SPAD_DIRTY_OFF, JREG_RAX);
        jit_patch_rel32(b, j_nod, b->pos);
        break;
    }

    case FPU_UOP_LDLCT:
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_LOOPCT));
        jit_and_ri32(b, JREG_RAX, (int32_t)UINT32_C(0xFFFF0000));
        if (uop->imm16 != 0U) {
            jit_or_ri32(b, JREG_RAX, (int32_t)(uint32_t)uop->imm16);
        }
        jit_mov_mr32(b, JREG_RBX, FJ_REG_HI(FPU_REG_LOOPCT), JREG_RAX);
        break;

    case FPU_UOP_LDMCADDR:
        jit_mov_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR), uop->raw & UINT32_C(0x1FFFF));
        break;

    case FPU_UOP_MASK: {
        /* Supported subset: 0x30800000 (coint_low = true) and 0x31000000 (coint_low = false) */
        uint8_t val = (uop->raw == UINT32_C(0x30800000)) ? 1U : 0U;
        jit_test_mi32(b, JREG_RBX, FJ_REG_HI(FPU_REG_CONFIG), FPU_CFG_LADCFG);
        uint32_t j_skip = jit_jcc_rel32_ph(b, JCC_NE);
        fj_mov_mi8(b, JREG_RBX, FJ_FPU_COINT, val);
        jit_patch_rel32(b, j_skip, b->pos);
        break;
    }

    case FPU_UOP_BR_ALWAYS: {
        uint16_t target = uop->imm16;
        int32_t dec_cost = evex ? (int32_t)bc->total_cost : 1;
        fj_evex_flush_all_dirty(bc);
        if (target == cur_pc) {
            jit_mov_ri32(b, JREG_RAX, (uint32_t)target);
            fj_add_reloc(bc, jit_jmp_rel32_ph(b), bc->jit->stub_exit_idle);
            break;
        }
        if (target == (uint16_t)(cur_pc - 1U) &&
            scratchpad[target & (FT_SPAD_WORDS - 1U)] == UINT32_C(0x30800000)) {
            jit_cmp_mi8(b, JREG_RBX, FJ_FPU_COINT, 0U);
            uint32_t j_not_idle1 = jit_jcc_rel32_ph(b, JCC_E);
            jit_cmp_mi32(b, JREG_R12, (int32_t)((target & (FT_SPAD_WORDS - 1U)) * 4U),
                         (int32_t)UINT32_C(0x30800000));
            uint32_t j_not_idle2 = jit_jcc_rel32_ph(b, JCC_NE);
            jit_mov_ri32(b, JREG_RAX, (uint32_t)target);
            fj_add_reloc(bc, jit_jmp_rel32_ph(b), bc->jit->stub_exit_idle);
            jit_patch_rel32(b, j_not_idle1, b->pos);
            jit_patch_rel32(b, j_not_idle2, b->pos);
        }
        jit_sub_ri32(b, JREG_R14, dec_cost);
        fj_emit_branch_to_pc(bc, false, JCC_E, target);
        break;
    }

    case FPU_UOP_BR_LOOP: {
        uint16_t target = uop->imm16;
        uint16_t fall   = (uint16_t)(cur_pc + 1U);
        bool p_bit = ((uop->flags & 1U) != 0U);
        int32_t dec_cost = evex ? (int32_t)bc->total_cost : 1;
        fj_evex_flush_all_dirty(bc);
        jit_sub_ri32(b, JREG_R14, dec_cost);
        fj_dec_m16(b, JREG_RBX, FJ_REG_HI(FPU_REG_LOOPCT));
        fj_emit_branch_to_pc(bc, true, p_bit ? JCC_E : JCC_NE, target);
        fj_emit_branch_to_pc(bc, false, JCC_E, fall);
        break;
    }

    case FPU_UOP_BR_COND: {
        uint8_t fl = uop->flags;
        bool p_bit  = ((fl & 1U) != 0U);
        bool m_bit  = ((fl & 2U) != 0U);
        bool call_p = ((fl & 4U) != 0U);
        bool a_bit  = ((fl & 8U) != 0U);
        bool c_bit  = ((fl & 16U) != 0U);
        bool d_bit  = ((fl & 32U) != 0U);
        uint16_t target = uop->imm16;
        uint16_t fall   = (uint16_t)(cur_pc + 1U);
        int32_t dec_cost = evex ? (int32_t)bc->total_cost : 1;
        fj_evex_flush_all_dirty(bc);

        uint32_t j_not_taken = UINT32_MAX;
        if (a_bit) {
            /* Always taken */
        } else if (c_bit) {
            if (!p_bit) {
                /* Never taken */
                jit_sub_ri32(b, JREG_R14, dec_cost);
                fj_emit_branch_to_pc(bc, false, JCC_E, fall);
                break;
            }
        } else if (d_bit) {
            fj_dec_m16(b, JREG_RBX, FJ_REG_HI(FPU_REG_LOOPCT));
            j_not_taken = jit_jcc_rel32_ph(b, p_bit ? JCC_NE : JCC_E);
        } else {
            if (bc->known_st_tag != 1) {
                fj_add_reloc(bc, jit_call_rel32_ph(b), bc->jit->stub_materialize_st);
                bc->known_st_tag = 1;
            }
            uint32_t bits = (uint32_t)uop->aux;
            uint32_t mask = (((bits & 0x1EU) << 27) | ((bits & 1U) << 18));
            /* All 5 testable bits (N, GT, Z, V, ED) are inside FPU_ST_ARITH_MASK, so st_ctrl & mask == 0 */
            if (p_bit) {
                if ((mask & (mask - 1U)) == 0U) {
                    /* Single-bit polarity flip: (~r15 & bit) != 0 <==> (r15 & bit) == 0 */
                    jit_test_ri32(b, JREG_R15, mask);
                    j_not_taken = jit_jcc_rel32_ph(b, JCC_NE);
                } else {
                    jit_mov_rr32(b, JREG_RAX, JREG_R15);
                    jit_not_r32(b, JREG_RAX);
                    jit_test_ri32(b, JREG_RAX, mask);
                    j_not_taken = jit_jcc_rel32_ph(b, JCC_E);
                }
            } else {
                jit_test_ri32(b, JREG_R15, mask);
                j_not_taken = jit_jcc_rel32_ph(b, JCC_E);
            }
        }

        /* Taken path */
        if (call_p) {
            fj_emit_stack_push(b, fall);
        }
        jit_sub_ri32(b, JREG_R14, dec_cost);
        if (m_bit) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_MCADDR));
            jit_and_ri32(b, JREG_RAX, 0xFFFF);
            fj_add_reloc(bc, jit_jmp_rel32_ph(b), bc->jit->stub_dispatch);
        } else {
            fj_emit_branch_to_pc(bc, false, JCC_E, target);
        }

        if (j_not_taken != UINT32_MAX) {
            jit_patch_rel32(b, j_not_taken, b->pos);
            jit_sub_ri32(b, JREG_R14, dec_cost);
            fj_emit_branch_to_pc(bc, false, JCC_E, fall);
        }
        break;
    }

    case FPU_UOP_RTS:
        fj_evex_flush_all_dirty(bc);
        fj_emit_stack_pop(b);
        jit_sub_ri32(b, JREG_R14, evex ? (int32_t)bc->total_cost : 1);
        fj_add_reloc(bc, jit_jmp_rel32_ph(b), bc->jit->stub_dispatch);
        break;

    case FPU_UOP_RTI:
        fj_evex_flush_all_dirty(bc);
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, FJ_REG_HI(FPU_REG_IRAREG));
        jit_and_ri32(b, JREG_RAX, 0xFFFF);
        jit_sub_ri32(b, JREG_R14, evex ? (int32_t)bc->total_cost : 1);
        fj_add_reloc(bc, jit_jmp_rel32_ph(b), bc->jit->stub_dispatch);
        break;

    default:
        break;
    }
}

static bool fpu_jit_compile_block(FpuJitState *jit, uint16_t start_pc,
                                  const uint32_t *scratchpad) {
    if (start_pc >= FT_SPAD_WORDS) {
        return false;
    }
    if (jit->pc_off[start_pc] != 0U) {
        return true;
    }

    /* Pass 1: Scan basic block */
    FpuMicroOp insns[FPU_JIT_MAX_BLOCK_INSNS];
    uint32_t   costs[FPU_JIT_MAX_BLOCK_INSNS];
    uint32_t   n = 0U;
    uint32_t   total_cost = 0U;
    bool       terminated = false;
    bool       stopped_at_unsupported = false;

    while (n < FPU_JIT_MAX_BLOCK_INSNS) {
        uint32_t pc = (uint32_t)start_pc + n;
        if (pc >= FT_SPAD_WORDS) {
            break;
        }
        if (n > 0U && jit->pc_off[pc] != 0U) {
            break;
        }
        fpu_decode_uop(&insns[n], scratchpad[pc]);
        bool term = false;
        uint32_t c = fj_uop_cost_if_supported(&insns[n], &term);
        if (c == 0U) {
            stopped_at_unsupported = true;
            break;
        }
        costs[n] = c;
        total_cost += c;
        n++;
        if (term) {
            terminated = true;
            break;
        }
    }

    if (n == 0U) {
        return false;
    }

    bool     st_live_out[FPU_JIT_MAX_BLOCK_INSNS];
    uint64_t norm_live_out[FPU_JIT_MAX_BLOCK_INSNS];
    if (jit->has_avx512vl) {
        fj_analyze_block_liveness(insns, n, st_live_out, norm_live_out);
    } else {
        for (uint32_t i = 0U; i < n; i++) {
            st_live_out[i]   = true;
            norm_live_out[i] = ~UINT64_C(0);
        }
    }

    /* Pass 2: Emit machine code into scratch */
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FPU_JIT_SCRATCH_CAP);

    FjBlockCtx bc;
    bc.jit           = jit;
    bc.b             = &buf;
    bc.start_pc      = start_pc;
    bc.has_avx512vl  = jit->has_avx512vl;
    bc.cur_st_live   = true;
    bc.num_insns     = n;
    bc.total_cost    = total_cost;
    bc.prefix_cost   = 0U;
    bc.cur_insn      = 0U;
    bc.known_norm    = FPU_NORM_CONST_MASK;
    bc.cur_norm_live = ~UINT64_C(0);
    bc.known_st_tag  = -1;
    bc.xcache_rr     = 0U;
    fj_xcache_invalidate_all(&bc);
    fj_evex_cache_init(&bc);
    bc.num_relocs     = 0U;
    bc.num_bails      = 0U;
    bc.num_bail_snaps = 0U;
    bc.num_colds      = 0U;

    uint32_t bud_exits[FPU_JIT_MAX_BLOCK_INSNS + 2U];
    uint16_t bud_exit_pcs[FPU_JIT_MAX_BLOCK_INSNS + 2U];
    uint32_t num_bud_exits = 0U;
    uint32_t j_low_budget  = UINT32_MAX;

    if (jit->has_avx512vl) {
        /* Single exact per-block budget guard (rem_cycles >= C_before_last + 1):
         * eliminates all per-instruction sub/jle chains inside hot blocks! */
        uint32_t c_before_last = total_cost - costs[n - 1U];
        if (c_before_last == 0U) {
            jit_test_rr32(&buf, JREG_R14, JREG_R14);
            bud_exits[num_bud_exits]    = jit_jcc_rel32_ph(&buf, JCC_LE);
            bud_exit_pcs[num_bud_exits] = start_pc;
            num_bud_exits++;
        } else {
            jit_cmp_ri32(&buf, JREG_R14, (int32_t)c_before_last);
            j_low_budget = jit_jcc_rel32_ph(&buf, JCC_LE);
        }

        for (uint32_t i = 0U; i < n; i++) {
            bc.cur_insn      = i;
            bc.cur_st_live   = st_live_out[i];
            bc.cur_norm_live = norm_live_out[i];
            fj_emit_insn(&bc, &insns[i], (uint16_t)(start_pc + i), scratchpad);
            bc.prefix_cost += costs[i];
        }

        if (!terminated) {
            uint16_t fall_pc = (uint16_t)(start_pc + n);
            fj_evex_flush_all_dirty(&bc);
            jit_sub_ri32(&buf, JREG_R14, (int32_t)total_cost);
            if (stopped_at_unsupported) {
                jit_test_rr32(&buf, JREG_R14, JREG_R14);
                uint32_t j_done = jit_jcc_rel32_ph(&buf, JCC_LE);
                bud_exits[num_bud_exits]    = j_done;
                bud_exit_pcs[num_bud_exits] = fall_pc;
                num_bud_exits++;
                jit_mov_ri32(&buf, JREG_RAX, (uint32_t)fall_pc);
                fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_exit_bail);
            } else {
                fj_emit_branch_to_pc(&bc, false, JCC_E, fall_pc);
            }
        }
    } else {
        /* Wave 4 baseline SSE2 per-instruction budget check */
        jit_test_rr32(&buf, JREG_R14, JREG_R14);
        bud_exits[num_bud_exits]    = jit_jcc_rel32_ph(&buf, JCC_LE);
        bud_exit_pcs[num_bud_exits] = start_pc;
        num_bud_exits++;

        for (uint32_t i = 0U; i < n; i++) {
            bc.cur_insn = i;
            fj_emit_insn(&bc, &insns[i], (uint16_t)(start_pc + i), scratchpad);
            if (i + 1U < n) {
                jit_sub_ri32(&buf, JREG_R14, (int32_t)costs[i]);
                bud_exits[num_bud_exits]    = jit_jcc_rel32_ph(&buf, JCC_LE);
                bud_exit_pcs[num_bud_exits] = (uint16_t)(start_pc + i + 1U);
                num_bud_exits++;
            }
        }

        if (!terminated) {
            uint16_t fall_pc = (uint16_t)(start_pc + n);
            jit_sub_ri32(&buf, JREG_R14, (int32_t)costs[n - 1U]);
            if (stopped_at_unsupported) {
                jit_test_rr32(&buf, JREG_R14, JREG_R14);
                uint32_t j_done = jit_jcc_rel32_ph(&buf, JCC_LE);
                bud_exits[num_bud_exits]    = j_done;
                bud_exit_pcs[num_bud_exits] = fall_pc;
                num_bud_exits++;
                jit_mov_ri32(&buf, JREG_RAX, (uint32_t)fall_pc);
                fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_exit_bail);
            } else {
                fj_emit_branch_to_pc(&bc, false, JCC_E, fall_pc);
            }
        }
    }

    /* Cold low-budget / zero-budget entry exit (EVEX per-block budget mode) */
    if (j_low_budget != UINT32_MAX) {
        jit_patch_rel32(&buf, j_low_budget, buf.pos);
        jit_test_rr32(&buf, JREG_R14, JREG_R14);
        bud_exits[num_bud_exits]    = jit_jcc_rel32_ph(&buf, JCC_LE);
        bud_exit_pcs[num_bud_exits] = start_pc;
        num_bud_exits++;
        jit_mov_ri32(&buf, JREG_RAX, (uint32_t)start_pc);
        fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_exit_low_budget);
    }

    /* Cold exact budget exits */
    for (uint32_t k = 0U; k < num_bud_exits; k++) {
        jit_patch_rel32(&buf, bud_exits[k], buf.pos);
        jit_mov_ri32(&buf, JREG_RAX, (uint32_t)bud_exit_pcs[k]);
        fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_exit_budget);
    }

    /* Cold per-bail-snapshot stubs (exact dirty EVEX XMM flush + prefix_cost subtract) */
    uint32_t bail_stub_off[FPU_JIT_MAX_BAILS];
    for (uint32_t s = 0U; s < bc.num_bail_snaps; s++) {
        const FjBailSnap *sn = &bc.bail_snaps[s];
        bail_stub_off[s] = buf.pos;
        if (jit->has_avx512vl) {
            for (uint32_t r = 0U; r < FPU_REG_COUNT; r++) {
                if (sn->dirty_xmm[r] >= 0) {
                    fj_evex_vmovss_mx(&buf, JREG_RBX, FJ_REG_HI(r), (FjXmm)sn->dirty_xmm[r]);
                }
            }
            if (sn->prefix_cost != 0U) {
                jit_sub_ri32(&buf, JREG_R14, (int32_t)sn->prefix_cost);
            }
        }
        jit_mov_ri32(&buf, JREG_RAX, (uint32_t)(uint16_t)(start_pc + sn->insn_idx));
        fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_exit_bail);
    }
    for (uint32_t k = 0U; k < bc.num_bails; k++) {
        jit_patch_rel32(&buf, bc.bails[k].patch_off, bail_stub_off[bc.bails[k].snap_idx]);
    }

    /* Cold uncompiled-target dispatch trampolines (patched when target compiles!) */
    for (uint32_t k = 0U; k < bc.num_colds; k++) {
        jit_patch_rel32(&buf, bc.colds[k].patch_off, buf.pos);
        jit_mov_ri32(&buf, JREG_RAX, (uint32_t)bc.colds[k].target_pc);
        fj_add_reloc(&bc, jit_jmp_rel32_ph(&buf), jit->stub_dispatch);
    }

    if (buf.oom || buf.pos == 0U || buf.pos > FPU_JIT_SCRATCH_CAP) {
        return false;
    }

    uint32_t code_len = buf.pos;
    uint32_t aligned  = (code_len + (FPU_JIT_CODE_ALIGN - 1U)) & ~(FPU_JIT_CODE_ALIGN - 1U);

    /* If slab or span table is full, flush and retry cleanly */
    if (jit->slab_used + aligned > FPU_JIT_SLAB_BYTES || jit->num_spans >= FPU_JIT_MAX_SPANS) {
        fpu_jit_flush(jit);
        /* Re-validate any relocs pointing to flushed blocks: if any reloc pointed into
         * flushed code (>= stub_end), recompile cleanly once with empty pc_off! */
        for (uint32_t r = 0U; r < bc.num_relocs; r++) {
            if (bc.relocs[r].target >= jit->slab + jit->stub_end) {
                return fpu_jit_compile_block(jit, start_pc, scratchpad);
            }
        }
    }

    if (jit->slab_used + aligned > FPU_JIT_SLAB_BYTES) {
        return false;
    }

    uint32_t dst_off = jit->slab_used;
    uint8_t *dst     = jit->slab + dst_off;

    /* Strict W^X publish: RX -> RW -> copy/reloc/patch -> RX */
    if (!emu_os_jit_protect_rw(jit->slab, FPU_JIT_SLAB_BYTES)) {
        return false;
    }
    memcpy(dst, jit->scratch, code_len);
    if (aligned > code_len) {
        memset(dst + code_len, 0xCCU, aligned - code_len);
    }

    for (uint32_t r = 0U; r < bc.num_relocs; r++) {
        uint32_t poff = bc.relocs[r].patch_off;
        int64_t delta = (int64_t)(uintptr_t)bc.relocs[r].target -
                        (int64_t)(uintptr_t)(dst + poff + 4U);
        int32_t rel32 = (int32_t)delta;
        memcpy(dst + poff, &rel32, 4U);
    }

    /* Patch any previously emitted jumps waiting for start_pc! */
    uint32_t p_idx = 0U;
    while (p_idx < jit->num_patches) {
        if (jit->patches[p_idx].target_pc == start_pc) {
            uint32_t poff = jit->patches[p_idx].patch_off;
            int64_t delta = (int64_t)(uintptr_t)dst -
                            (int64_t)(uintptr_t)(jit->slab + poff + 4U);
            int32_t rel32 = (int32_t)delta;
            memcpy(jit->slab + poff, &rel32, 4U);
            jit->num_patches--;
            jit->patches[p_idx] = jit->patches[jit->num_patches];
        } else {
            p_idx++;
        }
    }

    if (!emu_os_jit_protect_rx(jit->slab, FPU_JIT_SLAB_BYTES)) {
        return false;
    }

    /* Register new pending patches for any uncompiled targets in this block */
    for (uint32_t k = 0U; k < bc.num_colds; k++) {
        if (bc.colds[k].target_pc < FT_SPAD_WORDS &&
            jit->num_patches < FPU_JIT_MAX_PATCHES) {
            jit->patches[jit->num_patches].patch_off = dst_off + bc.colds[k].patch_off;
            jit->patches[jit->num_patches].target_pc = bc.colds[k].target_pc;
            jit->patches[jit->num_patches]._pad      = 0U;
            jit->num_patches++;
        }
    }

    jit->slab_used        = dst_off + aligned;
    jit->pc_off[start_pc] = (uint16_t)(dst_off >> 4);
    if (!fpu_jit_record_span(jit, start_pc, (uint16_t)(start_pc + n), scratchpad)) {
        fpu_jit_flush(jit);
        return false;
    }
    return true;
}

/* Pack C lazy status state -> r15 representation */
static inline uint64_t fpu_jit_pack_st(uint8_t st_lazy, uint32_t st_lazy_u32, uint32_t st_arith) {
    if (st_lazy == 1U) {
        return (uint64_t)st_lazy_u32;                      /* tag=0: lazy f32 */
    }
    if (st_lazy == 2U) {
        return (UINT64_C(2) << 32) | (uint64_t)st_lazy_u32; /* tag=2: lazy int */
    }
    return (UINT64_C(1) << 32) | (uint64_t)st_arith;       /* tag=1: exact st_arith */
}

/* Unpack r15 representation -> C lazy status state */
static inline void fpu_jit_unpack_st(uint64_t packed, uint8_t *out_lazy,
                                     uint32_t *out_lazy_u32, uint32_t *out_arith) {
    uint32_t tag = (uint32_t)(packed >> 32);
    uint32_t val = (uint32_t)packed;
    if (tag == 0U) {
        *out_lazy     = 1U;
        *out_lazy_u32 = val;
    } else if (tag == 2U) {
        *out_lazy     = 2U;
        *out_lazy_u32 = val;
    } else {
        *out_lazy  = 0U;
        *out_arith = val;
    }
}

/*
 * Run the x86-64 SSE2 JIT inside ft_fpu_step_flowthrough until budget expires,
 * idle fast-forward triggers, low-budget tail is reached, or an instruction bails.
 * Returns:
 *   0 = finished budget (spent >= cycles)
 *   1 = idle fast-forward (return cycles immediately)
 *   2 = low-budget tail or bailout (continue in C interpreter at *io_pc / *io_spent)
 */
static int fpu_jit_run_flowthrough(PhotonFpu *fpu, uint32_t *scratchpad,
                                   uint64_t *bulk_dirty, uint32_t cycles,
                                   uint32_t *io_pc, uint32_t *io_spent,
                                   uint32_t st_ctrl, uint32_t *io_st_arith,
                                   uint32_t *io_st_lazy_u32, uint8_t *io_st_lazy,
                                   uint64_t *io_norm_mask, bool need_validate) {
    if (!fpu->jit_init_attempted) {
        if ((cycles - *io_spent) < 16U) {
            return 2;
        }
        fpu->jit_init_attempted = true;
        fpu->jit = fpu_jit_create();
    }
    FpuJitState *jit = fpu->jit;
    if (jit == NULL) {
        return 2;
    }

    if (need_validate) {
        fpu_jit_validate_code(jit, scratchpad);
    }

    FpuJitCtx ctx;
    ctx.fpu         = fpu;
    ctx.scratchpad  = scratchpad;
    ctx.bulk_dirty  = bulk_dirty;
    ctx.jit         = jit;
    ctx.norm_mask   = *io_norm_mask;
    ctx.st_packed   = fpu_jit_pack_st(*io_st_lazy, *io_st_lazy_u32, *io_st_arith);
    ctx.st_ctrl     = st_ctrl;
    ctx.pc          = *io_pc;
    ctx.rem_cycles  = (int32_t)(cycles - *io_spent);
    ctx.exit_reason = FPU_JIT_EXIT_BUDGET;

    for (;;) {
        if (ctx.rem_cycles <= 0) {
            ctx.exit_reason = FPU_JIT_EXIT_BUDGET;
            break;
        }
        if (ctx.pc >= FT_SPAD_WORDS) {
            ctx.exit_reason = FPU_JIT_EXIT_BAIL;
            break;
        }
        uint16_t off16 = jit->pc_off[ctx.pc];
        if (off16 == 0U) {
            if (!fpu_jit_compile_block(jit, (uint16_t)ctx.pc, scratchpad)) {
                ctx.exit_reason = FPU_JIT_EXIT_BAIL;
                break;
            }
            off16 = jit->pc_off[ctx.pc];
            if (off16 == 0U) {
                ctx.exit_reason = FPU_JIT_EXIT_BAIL;
                break;
            }
        }
        const void *entry = (const void *)(jit->slab + ((uint32_t)off16 << 4));
        (void)jit->enter_fn(&ctx, entry);

        if (ctx.exit_reason == FPU_JIT_EXIT_COMPILE) {
            continue;
        }
        break;
    }

    *io_pc        = ctx.pc;
    *io_spent     = (uint32_t)((int32_t)cycles - ctx.rem_cycles);
    *io_norm_mask = ctx.norm_mask;
    fpu_jit_unpack_st(ctx.st_packed, io_st_lazy, io_st_lazy_u32, io_st_arith);

    if (ctx.exit_reason == FPU_JIT_EXIT_IDLE) {
        return 1;
    }
    if (ctx.exit_reason == FPU_JIT_EXIT_BUDGET) {
        return 0;
    }
    if (ctx.exit_reason == FPU_JIT_EXIT_BAIL) {
        return 3;
    }
    return 2;
}
