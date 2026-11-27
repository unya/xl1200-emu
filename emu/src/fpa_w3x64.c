/*
 * SPDX-License-Identifier: MIT
 *
 * fpa_w3x64.c — Weitek W3164/W3364 Floating-Point Coprocessor (FPA)
 *
 * Clean-room C11 implementation derived exclusively from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/float.lisp
 *   - genera-original/sys.sct/i-sys/sysdef.lisp
 *
 * Zero mutable static/global state: all FPA registers live in cpu->fpa.
 */

#include "ivory_emu.h"

#include <fenv.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <string.h>

#define FPA_CANONICAL_NIL_VMA UINT32_C(0xF8041200)
#define FPA_CANONICAL_T_VMA   UINT32_C(0xF8041208)

/* SR2 (Trap Enables) and SR3 (Sticky Flags) bit masks (sysdef.lisp:2092-2100) */
#define FPA_FLAG_NAN  UINT8_C(0x80)
#define FPA_FLAG_INV  UINT8_C(0x40)
#define FPA_FLAG_DVZ  UINT8_C(0x20)
#define FPA_FLAG_DNRM UINT8_C(0x10)
#define FPA_FLAG_OVF  UINT8_C(0x08)
#define FPA_FLAG_UNF  UINT8_C(0x04)
#define FPA_FLAG_INX  UINT8_C(0x02)
#define FPA_FLAG_IOVF UINT8_C(0x01)

/* SR0 (Modes 0) bit masks (sysdef.lisp:2072-2078) */
#define FPA_SR0_FPEX_STICKY UINT8_C(0x40)

/* SR11 (FPEX / Divide Status) bit masks (sysdef.lisp:2123-2128) */
#define FPA_SR11_FPEX_TAKEN      UINT8_C(0x80)
#define FPA_SR11_DSR_IN_PROGRESS UINT8_C(0x40)
#define FPA_SR11_FPCN            UINT8_C(0x20)

/* *W3X64-STATUS-CODES* nibble values (float.lisp:313-329) */
#define FPA_STAT_NORM_EXACT_32    UINT8_C(0)
#define FPA_STAT_NORM_INEXACT_32  UINT8_C(1)
#define FPA_STAT_UNORM_EXACT_32   UINT8_C(2)
#define FPA_STAT_UNORM_INEXACT_32 UINT8_C(3)
#define FPA_STAT_OVF_32           UINT8_C(4)
#define FPA_STAT_NORM_EXACT_64    UINT8_C(8)
#define FPA_STAT_NORM_INEXACT_64  UINT8_C(9)
#define FPA_STAT_UNORM_EXACT_64   UINT8_C(10)
#define FPA_STAT_UNORM_INEXACT_64 UINT8_C(11)
#define FPA_STAT_OVF_64           UINT8_C(12)
#define FPA_STAT_OVF_64_TO_32     UINT8_C(13)
#define FPA_STAT_UNF_64_TO_32     UINT8_C(14)
#define FPA_STAT_INT_OVF          UINT8_C(15)

typedef enum FpaUnit {
    FPA_UNIT_ADD = 0,
    FPA_UNIT_MUL = 1,
    FPA_UNIT_DIV = 2,
} FpaUnit;

static float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static double u64_to_f64(uint32_t hi, uint32_t lo) {
    uint64_t u = ((uint64_t)hi << 32) | (uint64_t)lo;
    double d;
    memcpy(&d, &u, sizeof(d));
    return d;
}

static void f64_to_u64(double d, uint32_t *hi, uint32_t *lo) {
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    *hi = (uint32_t)(u >> 32);
    *lo = (uint32_t)u;
}

static bool is_f32_subnormal(uint32_t u) {
    return ((u & UINT32_C(0x7F800000)) == 0U) && ((u & UINT32_C(0x007FFFFF)) != 0U);
}

static bool is_f32_nan(uint32_t u) {
    return ((u & UINT32_C(0x7F800000)) == UINT32_C(0x7F800000)) &&
           ((u & UINT32_C(0x007FFFFF)) != 0U);
}

static bool is_f32_inf(uint32_t u) {
    return (u & UINT32_C(0x7FFFFFFF)) == UINT32_C(0x7F800000);
}

static bool is_f64_subnormal(uint32_t hi, uint32_t lo) {
    return ((hi & UINT32_C(0x7FF00000)) == 0U) &&
           (((hi & UINT32_C(0x000FFFFF)) != 0U) || (lo != 0U));
}

static bool is_f64_nan(uint32_t hi, uint32_t lo) {
    return ((hi & UINT32_C(0x7FF00000)) == UINT32_C(0x7FF00000)) &&
           (((hi & UINT32_C(0x000FFFFF)) != 0U) || (lo != 0U));
}

static bool is_f64_inf(uint32_t hi, uint32_t lo) {
    return ((hi & UINT32_C(0x7FFFFFFF)) == UINT32_C(0x7FF00000)) && (lo == 0U);
}

static int sr0_to_fenv_round(uint8_t sr0) {
    switch ((sr0 >> 1) & 0x03U) {
    case 0U: return FE_TONEAREST;
    case 1U: return FE_TOWARDZERO;
    case 2U: return FE_UPWARD;
    case 3U: return FE_DOWNWARD;
    default: return FE_TONEAREST;
    }
}

static uint8_t fenv_to_fpa_flags(int fe) {
    uint8_t fl = 0U;
    if ((fe & FE_INVALID) != 0)   fl |= FPA_FLAG_INV;
    if ((fe & FE_DIVBYZERO) != 0) fl |= FPA_FLAG_DVZ;
    if ((fe & FE_OVERFLOW) != 0)  fl |= FPA_FLAG_OVF;
    if ((fe & FE_UNDERFLOW) != 0) fl |= FPA_FLAG_UNF;
    if ((fe & FE_INEXACT) != 0)   fl |= FPA_FLAG_INX;
    return fl;
}

/*
 * Encode a finite non-zero underflowing double value into W3164 wrapped
 * single-float format (8-bit two's-complement biased exponent in <30:23>,
 * normalized fraction in <22:0>) expected by SINGLE-FLOAT-UNWRAP (float.lisp:1403).
 */
static uint32_t wrap_f32_from_double(double d, bool *inexact_out) {
    uint32_t sign = signbit(d) ? UINT32_C(0x80000000) : 0U;
    double ad = fabs(d);
    int exp2 = 0;
    double m = frexp(ad, &exp2); /* 0.5 <= m < 1.0, ad = m * 2^exp2 = (2*m) * 2^(exp2-1) */
    int biased = exp2 + 126;     /* <= 0 for subnormal/underflow */
    /* Scale (2*m) into [1.0, 2.0) and round to 24-bit significand using active rounding mode */
    double scaled = ldexp(m, 1); /* 1.0 <= scaled < 2.0 */
    feclearexcept(FE_INEXACT);
    volatile float norm_f = (float)scaled;
    bool inx = (fetestexcept(FE_INEXACT) != 0);
    uint32_t norm_u = f32_to_u32(norm_f);
    int norm_exp_adj = (int)((norm_u >> 23) & 0xFFU) - 127; /* 0 or +1 if rounded to 2.0 */
    biased += norm_exp_adj;
    uint32_t frac = norm_u & UINT32_C(0x007FFFFF);
    if (biased < -128) {
        biased = -128;
        frac = 0U;
        inx = true;
    }
    if (inexact_out) {
        *inexact_out = inx;
    }
    return sign | (((uint32_t)biased & 0xFFU) << 23) | frac;
}

#if LDBL_MAX_EXP > DBL_MAX_EXP
/*
 * Encode a finite non-zero underflowing long double value into W3164 wrapped
 * double-float format (11-bit two's-complement biased exponent in hi<30:20>,
 * normalized 52-bit fraction) expected by DOUBLE-FLOAT-UNWRAP (float.lisp:2291).
 */
static void wrap_f64_from_ldouble(long double ld, uint32_t *hi_out, uint32_t *lo_out,
                                  bool *inexact_out) {
    uint32_t sign = signbit(ld) ? UINT32_C(0x80000000) : 0U;
    long double ald = fabsl(ld);
    int exp2 = 0;
    long double m = frexpl(ald, &exp2);
    int biased = exp2 + 1022;
    long double scaled = ldexpl(m, 1); /* 1.0 <= scaled < 2.0 */
    feclearexcept(FE_INEXACT);
    volatile double norm_d = (double)scaled;
    bool inx = (fetestexcept(FE_INEXACT) != 0);
    uint32_t nhi = 0U, nlo = 0U;
    f64_to_u64(norm_d, &nhi, &nlo);
    int norm_exp_adj = (int)((nhi >> 20) & 0x7FFU) - 1023;
    biased += norm_exp_adj;
    uint32_t frac_hi = nhi & UINT32_C(0x000FFFFF);
    uint32_t frac_lo = nlo;
    if (biased < -1024) {
        biased = -1024;
        frac_hi = 0U;
        frac_lo = 0U;
        inx = true;
    }
    if (inexact_out) {
        *inexact_out = inx;
    }
    *hi_out = sign | (((uint32_t)biased & 0x7FFU) << 20) | frac_hi;
    *lo_out = frac_lo;
}
#endif

static bool fpa_is_valid_opcode(uint32_t opcode) {
    switch (opcode) {
    case 0000U: case 0004U: case 0010U: case 0014U: case 0044U: case 0060U:
    case 0100U: case 0104U: case 0110U: case 0120U: case 0124U: case 0130U:
    case 0160U: case 0164U: case 0170U:
    case 0200U: case 0204U: case 0210U: case 0214U: case 0244U: case 0260U:
    case 0300U: case 0304U: case 0310U: case 0320U: case 0324U: case 0330U:
    case 0360U: case 0364U: case 0370U: case 0374U:
    case 0400U: case 0404U: case 0410U: case 0414U:
    case 0430U: case 0434U: case 0440U: case 0450U:
    case 0500U: case 0510U: case 0544U: case 0554U:
        return true;
    default:
        return false;
    }
}

static bool fpa_is_compare_read_reg(uint32_t reg) {
    if (reg < 0102U || reg > 0372U || (reg & 3U) != 2U) {
        return false;
    }
    uint32_t opcode = reg - 2U;
    switch (opcode) {
    case 0100U: case 0104U: case 0110U: case 0120U: case 0124U: case 0130U:
    case 0160U: case 0164U: case 0170U:
    case 0300U: case 0304U: case 0310U: case 0320U: case 0324U: case 0330U:
    case 0360U: case 0364U: case 0370U:
        return true;
    default:
        return false;
    }
}

static void fpa_exec_op(IvoryFpaState *fpa, uint32_t opcode) {
    int saved_round = fegetround();
    (void)fesetround(sr0_to_fenv_round(fpa->status_regs[0]));
    feclearexcept(FE_ALL_EXCEPT);

    uint8_t op_flags = 0U;
    uint8_t unit_stat = FPA_STAT_NORM_EXACT_32;
    FpaUnit unit = FPA_UNIT_ADD;
    bool is_compare = false;

    switch (opcode) {
    /* Single-precision binary arithmetic */
    case 0000U: /* SINGLE-ADD */
    case 0004U: /* SINGLE-SUB */
    case 0010U: /* SINGLE-MULTIPLY */
    case 0014U: /* SINGLE-QUOTIENT */
    case 0044U: /* SINGLE-RATIONAL-QUOTIENT */ {
        if (opcode == 0010U) {
            unit = FPA_UNIT_MUL;
        } else if (opcode == 0014U || opcode == 0044U) {
            unit = FPA_UNIT_DIV;
        } else {
            unit = FPA_UNIT_ADD;
        }
        uint32_t au = fpa->r0_hi;
        uint32_t bu = fpa->r1_hi;
        if (is_f32_nan(au) || is_f32_nan(bu)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f32_subnormal(au) || is_f32_subnormal(bu)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile float va = u32_to_f32(au);
        volatile float vb = u32_to_f32(bu);
        volatile float vr = 0.0f;
        switch (opcode) {
        case 0000U: vr = va + vb; break;
        case 0004U: vr = va - vb; break;
        case 0010U: vr = va * vb; break;
        case 0014U:
        case 0044U: vr = va / vb; break;
        default:    break;
        }
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        uint32_t ru = f32_to_u32(vr);
        if (is_f32_subnormal(ru)) {
            op_flags |= FPA_FLAG_UNF;
        }
        if ((op_flags & FPA_FLAG_OVF) != 0U) {
            unit_stat = FPA_STAT_OVF_32;
        } else if ((op_flags & FPA_FLAG_UNF) != 0U &&
                   (fpa->status_regs[2] & FPA_FLAG_UNF) != 0U &&
                   (op_flags & FPA_FLAG_DNRM) == 0U) {
            double da = (double)va;
            double db = (double)vb;
            double dr = 0.0;
            switch (opcode) {
            case 0000U: dr = da + db; break;
            case 0004U: dr = da - db; break;
            case 0010U: dr = da * db; break;
            case 0014U:
            case 0044U: dr = da / db; break;
            default:    break;
            }
            if (dr != 0.0 && isfinite(dr)) {
                bool inx_wrap = false;
                ru = wrap_f32_from_double(dr, &inx_wrap);
                unit_stat = (((op_flags & FPA_FLAG_INX) != 0U) || inx_wrap)
                                ? FPA_STAT_UNORM_INEXACT_32
                                : FPA_STAT_UNORM_EXACT_32;
            } else {
                unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                                ? FPA_STAT_NORM_INEXACT_32
                                : FPA_STAT_NORM_EXACT_32;
            }
        } else {
            unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                            ? FPA_STAT_NORM_INEXACT_32
                            : FPA_STAT_NORM_EXACT_32;
        }
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    /* Single-precision unary arithmetic (arg in r1_hi) */
    case 0060U: /* SINGLE-UNARY-MINUS */
    case 0554U: /* SINGLE-ABS */ {
        unit = (opcode == 0060U) ? FPA_UNIT_ADD : FPA_UNIT_MUL;
        uint32_t bu = fpa->r1_hi;
        if (is_f32_nan(bu)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f32_subnormal(bu)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        uint32_t ru = (opcode == 0060U)
                          ? (bu ^ UINT32_C(0x80000000))
                          : (bu & UINT32_C(0x7FFFFFFF));
        unit_stat = FPA_STAT_NORM_EXACT_32;
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    case 0510U: /* SINGLE-SQRT */ {
        unit = FPA_UNIT_DIV;
        uint32_t bu = fpa->r1_hi;
        if (is_f32_nan(bu)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f32_subnormal(bu)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile float vb = u32_to_f32(bu);
        volatile float vr = sqrtf(vb);
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        if (!isnan(vb) && vb < 0.0f) {
            op_flags |= FPA_FLAG_INV;
        }
        uint32_t ru = f32_to_u32(vr);
        unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                        ? FPA_STAT_NORM_INEXACT_32
                        : FPA_STAT_NORM_EXACT_32;
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    /* Single-precision comparisons */
    case 0100U: case 0120U: /* SINGLE-EQUAL-NUMBER */
    case 0104U: case 0124U: /* SINGLE-LESSP */
    case 0110U: case 0130U: /* SINGLE-GREATERP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint32_t au = fpa->r0_hi;
        uint32_t bu = fpa->r1_hi;
        bool has_nan = is_f32_nan(au) || is_f32_nan(bu);
        if (has_nan) {
            op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            if (is_f32_subnormal(au) || is_f32_subnormal(bu)) {
                op_flags |= FPA_FLAG_DNRM;
            }
            float fa = u32_to_f32(au);
            float fb = u32_to_f32(bu);
            bool c = false;
            if (opcode == 0100U || opcode == 0120U) {
                c = (fa == fb);
            } else if (opcode == 0104U || opcode == 0124U) {
                c = (fa < fb);
            } else {
                c = (fa > fb);
            }
            fpa->last_cond = c ? 1U : 0U;
        }
        unit_stat = FPA_STAT_NORM_EXACT_32;
        break;
    }

    case 0160U: /* SINGLE-ZEROP */
    case 0164U: /* SINGLE-MINUSP */
    case 0170U: /* SINGLE-PLUSP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint32_t bu = fpa->r1_hi;
        if (is_f32_nan(bu)) {
            op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            if (is_f32_subnormal(bu)) {
                op_flags |= FPA_FLAG_DNRM;
            }
            float fb = u32_to_f32(bu);
            bool c = (opcode == 0160U) ? (fb == 0.0f)
                   : (opcode == 0164U) ? (fb < 0.0f)
                                       : (fb > 0.0f);
            fpa->last_cond = c ? 1U : 0U;
        }
        unit_stat = FPA_STAT_NORM_EXACT_32;
        break;
    }

    /* Double-precision binary arithmetic */
    case 0200U: /* DOUBLE-ADD */
    case 0204U: /* DOUBLE-SUB */
    case 0210U: /* DOUBLE-MULTIPLY */
    case 0214U: /* DOUBLE-QUOTIENT */
    case 0244U: /* DOUBLE-RATIONAL-QUOTIENT */ {
        if (opcode == 0210U) {
            unit = FPA_UNIT_MUL;
        } else if (opcode == 0214U || opcode == 0244U) {
            unit = FPA_UNIT_DIV;
        } else {
            unit = FPA_UNIT_ADD;
        }
        if (is_f64_nan(fpa->r0_hi, fpa->r0_lo) || is_f64_nan(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f64_subnormal(fpa->r0_hi, fpa->r0_lo) || is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile double va = u64_to_f64(fpa->r0_hi, fpa->r0_lo);
        volatile double vb = u64_to_f64(fpa->r1_hi, fpa->r1_lo);
        volatile double vr = 0.0;
        switch (opcode) {
        case 0200U: vr = va + vb; break;
        case 0204U: vr = va - vb; break;
        case 0210U: vr = va * vb; break;
        case 0214U:
        case 0244U: vr = va / vb; break;
        default:    break;
        }
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        uint32_t rhi = 0U, rlo = 0U;
        f64_to_u64(vr, &rhi, &rlo);
        if (is_f64_subnormal(rhi, rlo)) {
            op_flags |= FPA_FLAG_UNF;
        }
        if ((op_flags & FPA_FLAG_OVF) != 0U) {
            unit_stat = FPA_STAT_OVF_64;
        } else if ((op_flags & FPA_FLAG_UNF) != 0U &&
                   (fpa->status_regs[2] & FPA_FLAG_UNF) != 0U &&
                   (op_flags & FPA_FLAG_DNRM) == 0U) {
#if LDBL_MAX_EXP > DBL_MAX_EXP
            long double lda = (long double)va;
            long double ldb = (long double)vb;
            long double ldr = 0.0L;
            switch (opcode) {
            case 0200U: ldr = lda + ldb; break;
            case 0204U: ldr = lda - ldb; break;
            case 0210U: ldr = lda * ldb; break;
            case 0214U:
            case 0244U: ldr = lda / ldb; break;
            default:    break;
            }
            if (ldr != 0.0L && isfinite(ldr)) {
                bool inx_wrap = false;
                wrap_f64_from_ldouble(ldr, &rhi, &rlo, &inx_wrap);
                unit_stat = (((op_flags & FPA_FLAG_INX) != 0U) || inx_wrap)
                                ? FPA_STAT_UNORM_INEXACT_64
                                : FPA_STAT_UNORM_EXACT_64;
            } else {
                unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                                ? FPA_STAT_NORM_INEXACT_64
                                : FPA_STAT_NORM_EXACT_64;
            }
#else
            op_flags |= FPA_FLAG_DNRM;
            unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                            ? FPA_STAT_NORM_INEXACT_64
                            : FPA_STAT_NORM_EXACT_64;
#endif
        } else {
            unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                            ? FPA_STAT_NORM_INEXACT_64
                            : FPA_STAT_NORM_EXACT_64;
        }
        fpa->res_hi = rhi;
        fpa->res_lo = rlo;
        fpa->r0_hi = rhi;
        fpa->r0_lo = rlo;
        break;
    }

    /* Double-precision unary arithmetic (arg in r1_hi, r1_lo) */
    case 0260U: /* DOUBLE-UNARY-MINUS */
    case 0544U: /* DOUBLE-ABS */ {
        unit = FPA_UNIT_MUL;
        if (is_f64_nan(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        uint32_t rhi = (opcode == 0260U)
                           ? (fpa->r1_hi ^ UINT32_C(0x80000000))
                           : (fpa->r1_hi & UINT32_C(0x7FFFFFFF));
        uint32_t rlo = fpa->r1_lo;
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa->res_hi = rhi;
        fpa->res_lo = rlo;
        fpa->r0_hi = rhi;
        fpa->r0_lo = rlo;
        break;
    }

    case 0500U: /* DOUBLE-SQRT */ {
        unit = FPA_UNIT_DIV;
        if (is_f64_nan(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile double vb = u64_to_f64(fpa->r1_hi, fpa->r1_lo);
        volatile double vr = sqrt(vb);
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        if (!isnan(vb) && vb < 0.0) {
            op_flags |= FPA_FLAG_INV;
        }
        uint32_t rhi = 0U, rlo = 0U;
        f64_to_u64(vr, &rhi, &rlo);
        unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                        ? FPA_STAT_NORM_INEXACT_64
                        : FPA_STAT_NORM_EXACT_64;
        fpa->res_hi = rhi;
        fpa->res_lo = rlo;
        fpa->r0_hi = rhi;
        fpa->r0_lo = rlo;
        break;
    }

    /* Double-precision comparisons */
    case 0300U: case 0320U: /* DOUBLE-EQUAL-NUMBER */
    case 0304U: case 0324U: /* DOUBLE-LESSP */
    case 0310U: case 0330U: /* DOUBLE-GREATERP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        bool has_nan = is_f64_nan(fpa->r0_hi, fpa->r0_lo) || is_f64_nan(fpa->r1_hi, fpa->r1_lo);
        if (has_nan) {
            op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            if (is_f64_subnormal(fpa->r0_hi, fpa->r0_lo) ||
                is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
                op_flags |= FPA_FLAG_DNRM;
            }
            double da = u64_to_f64(fpa->r0_hi, fpa->r0_lo);
            double db = u64_to_f64(fpa->r1_hi, fpa->r1_lo);
            bool c = false;
            if (opcode == 0300U || opcode == 0320U) {
                c = (da == db);
            } else if (opcode == 0304U || opcode == 0324U) {
                c = (da < db);
            } else {
                c = (da > db);
            }
            fpa->last_cond = c ? 1U : 0U;
        }
        unit_stat = FPA_STAT_NORM_EXACT_64;
        break;
    }

    case 0360U: /* DOUBLE-ZEROP */
    case 0364U: /* DOUBLE-MINUSP */
    case 0370U: /* DOUBLE-PLUSP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        if (is_f64_nan(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            if (is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
                op_flags |= FPA_FLAG_DNRM;
            }
            double db = u64_to_f64(fpa->r1_hi, fpa->r1_lo);
            bool c = (opcode == 0360U) ? (db == 0.0)
                   : (opcode == 0364U) ? (db < 0.0)
                                       : (db > 0.0);
            fpa->last_cond = c ? 1U : 0U;
        }
        unit_stat = FPA_STAT_NORM_EXACT_64;
        break;
    }

    /* Integer multiply */
    case 0374U: /* FIXNUM-MULTIPLY */ {
        unit = FPA_UNIT_MUL;
        int64_t p = (int64_t)(int32_t)fpa->r0_hi * (int64_t)(int32_t)fpa->r1_hi;
        uint32_t ru = (uint32_t)(uint64_t)p;
        if (p < (int64_t)INT32_MIN || p > (int64_t)INT32_MAX) {
            op_flags |= FPA_FLAG_IOVF;
            unit_stat = FPA_STAT_INT_OVF;
        } else {
            unit_stat = FPA_STAT_NORM_EXACT_32;
        }
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    /* Conversions: Float -> Fixnum */
    case 0400U: /* CONVERT-DOUBLE-TO-FIXNUM-ROUNDING */
    case 0404U: /* CONVERT-DOUBLE-TO-FIXNUM-TRUNCATING */
    case 0410U: /* CONVERT-SINGLE-TO-FIXNUM-ROUNDING */
    case 0414U: /* CONVERT-SINGLE-TO-FIXNUM-TRUNCATING */ {
        unit = FPA_UNIT_ADD;
        bool is_dbl = (opcode == 0400U || opcode == 0404U);
        bool is_trunc = (opcode == 0404U || opcode == 0414U);
        bool in_nan = is_dbl ? is_f64_nan(fpa->r1_hi, fpa->r1_lo) : is_f32_nan(fpa->r1_hi);
        bool in_inf = is_dbl ? is_f64_inf(fpa->r1_hi, fpa->r1_lo) : is_f32_inf(fpa->r1_hi);
        bool in_dnrm = is_dbl ? is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)
                              : is_f32_subnormal(fpa->r1_hi);
        uint32_t ru = 0U;
        if (in_nan) {
            op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            unit_stat = FPA_STAT_INT_OVF;
        } else if (in_inf) {
            op_flags |= FPA_FLAG_IOVF;
            unit_stat = FPA_STAT_INT_OVF;
            ru = ((fpa->r1_hi & UINT32_C(0x80000000)) != 0U)
                     ? UINT32_C(0x80000000)
                     : UINT32_C(0x7FFFFFFF);
        } else {
            if (in_dnrm) {
                op_flags |= FPA_FLAG_DNRM;
            }
            double val = is_dbl ? u64_to_f64(fpa->r1_hi, fpa->r1_lo)
                                : (double)u32_to_f32(fpa->r1_hi);
            volatile double rounded = is_trunc ? trunc(val) : rint(val);
            if (rounded != val) {
                op_flags |= FPA_FLAG_INX;
            }
            if (rounded < -2147483648.0 || rounded > 2147483647.0) {
                op_flags |= FPA_FLAG_IOVF;
                unit_stat = FPA_STAT_INT_OVF;
                ru = (rounded < 0.0) ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
            } else {
                int32_t iv = (int32_t)(int64_t)rounded;
                ru = (uint32_t)iv;
                unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                                ? FPA_STAT_NORM_INEXACT_32
                                : FPA_STAT_NORM_EXACT_32;
            }
        }
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    /* Conversions: Fixnum -> Float */
    case 0430U: /* CONVERT-FIXNUM-TO-DOUBLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        volatile double vd = (double)(int32_t)fpa->r1_hi;
        uint32_t rhi = 0U, rlo = 0U;
        f64_to_u64(vd, &rhi, &rlo);
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa->res_hi = rhi;
        fpa->res_lo = rlo;
        fpa->r0_hi = rhi;
        fpa->r0_lo = rlo;
        break;
    }

    case 0434U: /* CONVERT-FIXNUM-TO-SINGLE-TRUNCATING */ {
        unit = FPA_UNIT_ADD;
        (void)fesetround(FE_TOWARDZERO);
        feclearexcept(FE_ALL_EXCEPT);
        volatile int32_t iv = (int32_t)fpa->r1_hi;
        volatile float vr = (float)iv;
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        uint32_t ru = f32_to_u32(vr);
        unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                        ? FPA_STAT_NORM_INEXACT_32
                        : FPA_STAT_NORM_EXACT_32;
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    /* Conversions: Double <-> Single */
    case 0440U: /* CONVERT-DOUBLE-TO-SINGLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        if (is_f64_nan(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f64_subnormal(fpa->r1_hi, fpa->r1_lo)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile double vd = u64_to_f64(fpa->r1_hi, fpa->r1_lo);
        volatile float vr = (float)vd;
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        uint32_t ru = f32_to_u32(vr);
        if (is_f32_subnormal(ru)) {
            op_flags |= FPA_FLAG_UNF;
        }
        if ((op_flags & FPA_FLAG_OVF) != 0U) {
            unit_stat = FPA_STAT_OVF_64_TO_32;
        } else if ((op_flags & FPA_FLAG_UNF) != 0U &&
                   (fpa->status_regs[2] & FPA_FLAG_UNF) != 0U &&
                   (op_flags & FPA_FLAG_DNRM) == 0U &&
                   vd != 0.0 && isfinite(vd)) {
            bool inx_wrap = false;
            ru = wrap_f32_from_double(vd, &inx_wrap);
            unit_stat = (((op_flags & FPA_FLAG_INX) != 0U) || inx_wrap)
                            ? FPA_STAT_UNORM_INEXACT_32
                            : FPA_STAT_UNORM_EXACT_32;
        } else {
            unit_stat = ((op_flags & FPA_FLAG_INX) != 0U)
                            ? FPA_STAT_NORM_INEXACT_32
                            : FPA_STAT_NORM_EXACT_32;
        }
        fpa->res_hi = ru;
        fpa->r0_hi = ru;
        break;
    }

    case 0450U: /* CONVERT-SINGLE-TO-DOUBLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        if (is_f32_nan(fpa->r1_hi)) {
            op_flags |= FPA_FLAG_NAN;
        }
        if (is_f32_subnormal(fpa->r1_hi)) {
            op_flags |= FPA_FLAG_DNRM;
        }
        volatile float vf = u32_to_f32(fpa->r1_hi);
        volatile double vd = (double)vf;
        op_flags |= fenv_to_fpa_flags(fetestexcept(FE_ALL_EXCEPT));
        uint32_t rhi = 0U, rlo = 0U;
        f64_to_u64(vd, &rhi, &rlo);
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa->res_hi = rhi;
        fpa->res_lo = rlo;
        fpa->r0_hi = rhi;
        fpa->r0_lo = rlo;
        break;
    }

    default:
        break;
    }

    (void)fesetround(saved_round);

    /* Accumulate sticky flags into SR3 */
    fpa->status_regs[3] |= op_flags;

    /* Update unit status nibble (SR6<7:4> adder, SR6<3:0> mul, SR11<3:0> div) */
    if (unit == FPA_UNIT_ADD) {
        fpa->status_regs[6] = (uint8_t)((fpa->status_regs[6] & 0x0FU) | ((unit_stat & 0x0FU) << 4));
    } else if (unit == FPA_UNIT_MUL) {
        fpa->status_regs[6] = (uint8_t)((fpa->status_regs[6] & 0xF0U) | (unit_stat & 0x0FU));
    } else {
        fpa->status_regs[11] = (uint8_t)((fpa->status_regs[11] & 0xF0U) | (unit_stat & 0x0FU));
    }

    /* Synchronous completion: DSR-IN-PROGRESS is always 0 */
    fpa->status_regs[11] &= (uint8_t)~FPA_SR11_DSR_IN_PROGRESS;
    if (is_compare) {
        if (fpa->last_cond != 0U) {
            fpa->status_regs[11] |= FPA_SR11_FPCN;
        } else {
            fpa->status_regs[11] &= (uint8_t)~FPA_SR11_FPCN;
        }
    }

    bool trapped = (op_flags & fpa->status_regs[2]) != 0U;
    fpa->last_fpex = trapped ? 1U : 0U;
    if (trapped) {
        fpa->status_regs[11] |= FPA_SR11_FPEX_TAKEN;
    } else if ((fpa->status_regs[0] & FPA_SR0_FPEX_STICKY) == 0U) {
        fpa->status_regs[11] &= (uint8_t)~FPA_SR11_FPEX_TAKEN;
    }
}

void ivory_fpa_reset(IvoryFpaState *fpa) {
    if (!fpa) {
        return;
    }
    memset(fpa, 0, sizeof(*fpa));
}

IvoryWord ivory_fpa_read(IvoryCpu *cpu, uint32_t reg) {
    if (!cpu) {
        return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    }
    const IvoryFpaState *fpa = &cpu->fpa;

    if (reg == 0001U) {
        return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, fpa->r1_lo);
    }
    if (reg == 0002U || reg == 0400U) {
        IvoryDataType dtp = (fpa->last_fpex == 0U) ? DTP_SINGLE_FLOAT : DTP_FIXNUM;
        return ivory_make_word(IVORY_CDR_NEXT, dtp, fpa->res_hi);
    }
    if (reg == 0003U) {
        return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, fpa->res_lo);
    }
    if (reg >= 0600U && reg <= 0613U) {
        uint32_t idx = reg - 0600U;
        return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                               (uint32_t)fpa->status_regs[idx] << 24);
    }
    if (fpa_is_compare_read_reg(reg)) {
        if (fpa->last_fpex != 0U) {
            return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        }
        return (fpa->last_cond != 0U)
                   ? ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, FPA_CANONICAL_T_VMA)
                   : ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, FPA_CANONICAL_NIL_VMA);
    }
    return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
}

void ivory_fpa_write(IvoryCpu *cpu, uint32_t reg, IvoryWord val) {
    if (!cpu) {
        return;
    }
    IvoryFpaState *fpa = &cpu->fpa;
    uint32_t raw = (uint32_t)val.q.pointer;

    switch (reg) {
    case 0000U: /* %FPA-R0-HIGH / first single or double high arg */
        fpa->r0_hi = raw;
        fpa->res_hi = raw;
        return;
    case 0002U: /* %FPA-R0-LOW / first double low arg */
        fpa->r0_lo = raw;
        fpa->res_lo = raw;
        return;
    case 0003U: /* R1 low arg */
        fpa->r1_lo = raw;
        return;
    case 0200U: /* %FPA-SET-R2-HIGH-ADDRESS */
        fpa->r2_hi = raw;
        return;
    case 0202U: /* %FPA-SET-R2-LOW-ADDRESS */
        fpa->r2_lo = raw;
        return;
    case 0374U: /* FIXNUM-MULTIPLY first arg */
        fpa->r0_hi = raw;
        fpa->res_hi = raw;
        return;
    case 0624U: /* %FPA-RESET-ADDRESS */
        ivory_fpa_reset(fpa);
        return;
    default:
        break;
    }

    if (reg >= 0600U && reg <= 0613U) {
        uint32_t idx = reg - 0600U;
        fpa->status_regs[idx] = (uint8_t)((raw >> 24) & 0xFFU);
        if (idx == 11U) {
            fpa->status_regs[11] &= (uint8_t)~FPA_SR11_DSR_IN_PROGRESS;
            fpa->last_fpex =
                ((fpa->status_regs[11] & FPA_SR11_FPEX_TAKEN) != 0U) ? 1U : 0U;
        }
        return;
    }

    if ((reg & 3U) == 1U && reg <= 0555U) {
        uint32_t opcode = reg - 1U;
        if (fpa_is_valid_opcode(opcode)) {
            fpa->r1_hi = raw;
            fpa->last_op = (uint16_t)opcode;
            fpa_exec_op(fpa, opcode);
        }
    }
}

bool ivory_fpa_exec_single_op(IvoryCpu *cpu, uint32_t fpa_opcode,
                              IvoryWord a, IvoryWord b, IvoryWord *out) {
    if (!cpu) {
        return false;
    }
    IvoryFpaState *fpa = &cpu->fpa;
    fpa->r0_hi = (uint32_t)a.q.pointer;
    fpa->r1_hi = (uint32_t)b.q.pointer;
    fpa->last_op = (uint16_t)fpa_opcode;
    fpa_exec_op(fpa, fpa_opcode);

    if (fpa->last_fpex != 0U) {
        return false;
    }
    if (out) {
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, fpa->res_hi);
    }
    return true;
}
