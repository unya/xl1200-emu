/*
 * SPDX-License-Identifier: MIT
 *
 * fpa_w3x64.c — Weitek W3164/W3364 Floating-Point Coprocessor (FPA)
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/float.lisp
 *   - genera-original/sys.sct/i-sys/sysdef.lisp
 *   - genera-original/sys.sct/sys2/bignum.lisp
 *   - genera-original/sys.sct/sys/istack.lisp
 *   - datasheets/weitek_WTL1164_1165_64bit_ieee_1986.pdf
 *
 * Pure integer IEEE-754 + WTL3164 soft-float arithmetic for bit-exact,
 * host-independent behavior across Linux x86-64, Windows MinGW/MSVC, and ARM64.
 * Zero mutable static/global state: all FPA registers live in cpu->fpa.
 */

#include "ivory_emu.h"

#include <limits.h>
#include <string.h>

/* SR2 (Trap Enables) and SR3 (Sticky Flags) bit masks (sysdef.lisp:2092-2100) */
#define FPA_FLAG_NAN  UINT8_C(0x80)
#define FPA_FLAG_INV  UINT8_C(0x40)
#define FPA_FLAG_DVZ  UINT8_C(0x20)
#define FPA_FLAG_DNRM UINT8_C(0x10)
#define FPA_FLAG_OVF  UINT8_C(0x08)
#define FPA_FLAG_UNF  UINT8_C(0x04)
#define FPA_FLAG_INX  UINT8_C(0x02)
#define FPA_FLAG_IOVF UINT8_C(0x01)

/* SR0 (Modes 0) bit masks (float.lisp:271-275) */
#define FPA_SR0_FPEX_STICKY UINT8_C(0x40)

/* SR0<2:1> rounding modes (sysdef.lisp:444-448) */
#define FPA_RM_NEAREST UINT32_C(0)
#define FPA_RM_ZERO    UINT32_C(1)
#define FPA_RM_PLUS    UINT32_C(2)
#define FPA_RM_MINUS   UINT32_C(3)

/* SR11 (FPEX / Divide Status) bit masks (float.lisp:306-311) */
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

/* Weitek W3164 default NaN bit patterns (all-ones fraction, sign=0) */
#define FPA_DEFAULT_NAN_32    UINT32_C(0x7FFFFFFF)
#define FPA_DEFAULT_NAN_64    UINT64_C(0x7FFFFFFFFFFFFFFF)

typedef enum FpaUnit {
    FPA_UNIT_ADD = 0,
    FPA_UNIT_MUL = 1,
    FPA_UNIT_DIV = 2,
} FpaUnit;

/* -------------------------------------------------------------------------- *
 * Bit & Integer Helpers (Portable C11)                                       *
 * -------------------------------------------------------------------------- */

static int fpa_clz32(uint32_t x) {
    if (x == 0U) {
        return 32;
    }
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clz(x);
#else
    int n = 0;
    if ((x & UINT32_C(0xFFFF0000)) == 0U) { n += 16; x <<= 16; }
    if ((x & UINT32_C(0xFF000000)) == 0U) { n += 8;  x <<= 8;  }
    if ((x & UINT32_C(0xF0000000)) == 0U) { n += 4;  x <<= 4;  }
    if ((x & UINT32_C(0xC0000000)) == 0U) { n += 2;  x <<= 2;  }
    if ((x & UINT32_C(0x80000000)) == 0U) { n += 1; }
    return n;
#endif
}

static int fpa_clz64(uint64_t x) {
    if (x == 0ULL) {
        return 64;
    }
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_clzll(x);
#else
    uint32_t hi = (uint32_t)(x >> 32);
    if (hi != 0U) {
        return fpa_clz32(hi);
    }
    return 32 + fpa_clz32((uint32_t)x);
#endif
}

static void fpa_mul64x64(uint64_t a, uint64_t b, uint64_t *hi_out, uint64_t *lo_out) {
    uint64_t a_lo = (uint32_t)a;
    uint64_t a_hi = a >> 32;
    uint64_t b_lo = (uint32_t)b;
    uint64_t b_hi = b >> 32;

    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;

    uint64_t mid1 = p1 + (p0 >> 32);
    uint64_t mid2 = mid1 + p2;
    uint64_t carry = (mid2 < mid1) ? (UINT64_C(1) << 32) : 0ULL;

    *lo_out = (p0 & UINT64_C(0xFFFFFFFF)) | (mid2 << 32);
    *hi_out = p3 + (mid2 >> 32) + carry;
}

static uint32_t fpa_unpack_int(uint32_t hi, uint32_t lo) {
    return (hi << 11) | (lo >> 21);
}

static void fpa_pack_r0_int(IvoryFpaState *fpa, uint32_t v) {
    fpa->r0_hi = v >> 11;
    fpa->r0_lo = v << 21;
    fpa->res_hi = fpa->r0_hi;
    fpa->res_lo = fpa->r0_lo;
}

static void fpa_pack_r0_f32(IvoryFpaState *fpa, uint32_t u) {
    fpa->r0_hi = u;
    fpa->r0_lo = 0U;
    fpa->res_hi = u;
    fpa->res_lo = 0U;
}

static void fpa_pack_r0_f64(IvoryFpaState *fpa, uint64_t u) {
    uint32_t hi = (uint32_t)(u >> 32);
    uint32_t lo = (uint32_t)u;
    fpa->r0_hi = hi;
    fpa->r0_lo = lo;
    fpa->res_hi = hi;
    fpa->res_lo = lo;
}

static uint64_t fpa_r0_u64(const IvoryFpaState *fpa) {
    return ((uint64_t)fpa->r0_hi << 32) | (uint64_t)fpa->r0_lo;
}

static uint64_t fpa_r1_u64(const IvoryFpaState *fpa) {
    return ((uint64_t)fpa->r1_hi << 32) | (uint64_t)fpa->r1_lo;
}

/* -------------------------------------------------------------------------- *
 * IEEE-754 Classification Helpers                                            *
 * -------------------------------------------------------------------------- */

static bool is_f32_zero(uint32_t u) {
    return (u & UINT32_C(0x7FFFFFFF)) == 0U;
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

static bool is_f64_zero(uint64_t u) {
    return (u & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0ULL;
}

static bool is_f64_subnormal(uint64_t u) {
    return ((u & UINT64_C(0x7FF0000000000000)) == 0ULL) &&
           ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0ULL);
}

static bool is_f64_nan(uint64_t u) {
    return ((u & UINT64_C(0x7FF0000000000000)) == UINT64_C(0x7FF0000000000000)) &&
           ((u & UINT64_C(0x000FFFFFFFFFFFFF)) != 0ULL);
}

static bool is_f64_inf(uint64_t u) {
    return (u & UINT64_C(0x7FFFFFFFFFFFFFFF)) == UINT64_C(0x7FF0000000000000);
}

/*
 * Flush denormal operand to signed zero and flag FPA_FLAG_DNRM.
 * WTL3164 has no denormal input normalizer: subnormal inputs are treated as
 * signed zero while latching SR3.DNRM (trapping via FPEX when SR2.DNRM == 1).
 */
static uint32_t fpa_flush_dnrm_f32(uint32_t u, uint8_t *op_flags) {
    if (is_f32_subnormal(u)) {
        *op_flags |= FPA_FLAG_DNRM;
        return u & UINT32_C(0x80000000);
    }
    return u;
}

static uint64_t fpa_flush_dnrm_f64(uint64_t u, uint8_t *op_flags) {
    if (is_f64_subnormal(u)) {
        *op_flags |= FPA_FLAG_DNRM;
        return u & UINT64_C(0x8000000000000000);
    }
    return u;
}

/* -------------------------------------------------------------------------- *
 * Portable Soft-Float Rounding, Packing & WTL3164 UNRM Finalization          *
 * -------------------------------------------------------------------------- */

static bool fpa_should_round_up(uint32_t sign, uint32_t rm, uint32_t lsb,
                                uint32_t guard, uint32_t sticky) {
    if (guard == 0U && sticky == 0U) {
        return false;
    }
    switch (rm) {
    case FPA_RM_NEAREST:
        return (guard != 0U) && ((sticky != 0U) || (lsb != 0U));
    case FPA_RM_ZERO:
        return false;
    case FPA_RM_PLUS:
        return (sign == 0U);
    case FPA_RM_MINUS:
        return (sign != 0U);
    default:
        return false;
    }
}

static uint32_t fpa_overflow_f32(uint32_t sign, uint32_t rm) {
    bool to_inf = (rm == FPA_RM_NEAREST) ||
                  (rm == FPA_RM_PLUS && sign == 0U) ||
                  (rm == FPA_RM_MINUS && sign != 0U);
    return (sign << 31) | (to_inf ? UINT32_C(0x7F800000) : UINT32_C(0x7F7FFFFF));
}

static uint64_t fpa_overflow_f64(uint32_t sign, uint32_t rm) {
    bool to_inf = (rm == FPA_RM_NEAREST) ||
                  (rm == FPA_RM_PLUS && sign == 0U) ||
                  (rm == FPA_RM_MINUS && sign != 0U);
    return ((uint64_t)sign << 63) |
           (to_inf ? UINT64_C(0x7FF0000000000000) : UINT64_C(0x7FEFFFFFFFFFFFFF));
}

/*
 * Pack a normalized single-precision significand (bit 26 = N, <25:3> = frac,
 * <2:0> = G,R,S) into IEEE-754 single or WTL3164 wrapped-exponent UNRM format.
 *
 * When biased_exp <= 0 (underflow):
 *   - SR2.UNF == 1 selects rounded UNRM significand (per SR0 rounding mode).
 *   - SR2.UNF == 0 selects truncated UNRM significand (so SINGLE-FLOAT-UNWRAP
 *     performs single-step gradual underflow rounding without double-rounding).
 *   - Underflow ALWAYS produces UNRM, sets FPA_FLAG_UNF, and raises FPEX.
 *   - For 0440 (double->single), writes FPA_STAT_UNF_64_TO_32 (14).
 */
static uint32_t fpa_pack_f32(uint32_t sign, int32_t biased_exp, uint32_t sig,
                             uint32_t rm, bool unf_trap_en, bool is_64_to_32,
                             uint8_t *op_flags, uint8_t *unit_stat) {
    uint32_t lsb = (sig >> 3) & 1U;
    uint32_t guard = (sig >> 2) & 1U;
    uint32_t sticky = ((sig & 3U) != 0U) ? 1U : 0U;
    bool inexact = (guard != 0U) || (sticky != 0U);
    uint32_t frac24 = sig >> 3;

    if (biased_exp <= 0) {
        if (unf_trap_en && fpa_should_round_up(sign, rm, lsb, guard, sticky)) {
            frac24 += 1U;
            if ((frac24 & (UINT32_C(1) << 24)) != 0U) {
                frac24 >>= 1;
                biased_exp += 1;
            }
        }
        if (biased_exp <= 0) {
            *op_flags |= FPA_FLAG_UNF;
            if (biased_exp < -128) {
                biased_exp = -128;
                frac24 = UINT32_C(1) << 23;
                inexact = true;
            }
            if (inexact) {
                *op_flags |= FPA_FLAG_INX;
            }
            if (is_64_to_32) {
                *unit_stat = FPA_STAT_UNF_64_TO_32;
            } else {
                *unit_stat = inexact ? FPA_STAT_UNORM_INEXACT_32 : FPA_STAT_UNORM_EXACT_32;
            }
            return (sign << 31) |
                   (((uint32_t)biased_exp & 0xFFU) << 23) |
                   (frac24 & UINT32_C(0x007FFFFF));
        }
        /*
         * Rounded up to minimum normal (biased_exp == 1): per Weitek after-rounding
         * tininess (WTL3167 p. 43) and Genera SINGLE-FLOAT-UNWRAP (which expects
         * signed-wrapped exponent <= 0 on UNRM), this is a normalized inexact
         * result (FPA_FLAG_INX only, no FPA_FLAG_UNF).
         */
        if (inexact) {
            *op_flags |= FPA_FLAG_INX;
        }
        *unit_stat = inexact ? FPA_STAT_NORM_INEXACT_32 : FPA_STAT_NORM_EXACT_32;
        return (sign << 31) | ((uint32_t)biased_exp << 23) | (frac24 & UINT32_C(0x007FFFFF));
    }

    if (fpa_should_round_up(sign, rm, lsb, guard, sticky)) {
        frac24 += 1U;
        if ((frac24 & (UINT32_C(1) << 24)) != 0U) {
            frac24 >>= 1;
            biased_exp += 1;
        }
    }

    if (biased_exp >= 255) {
        *op_flags |= (uint8_t)(FPA_FLAG_OVF | FPA_FLAG_INX);
        *unit_stat = is_64_to_32 ? FPA_STAT_OVF_64_TO_32 : FPA_STAT_OVF_32;
        return fpa_overflow_f32(sign, rm);
    }

    if (inexact) {
        *op_flags |= FPA_FLAG_INX;
    }
    *unit_stat = inexact ? FPA_STAT_NORM_INEXACT_32 : FPA_STAT_NORM_EXACT_32;
    return (sign << 31) | ((uint32_t)biased_exp << 23) | (frac24 & UINT32_C(0x007FFFFF));
}

/*
 * Pack a normalized double-precision significand (bit 55 = N, <54:3> = frac,
 * <2:0> = G,R,S) into IEEE-754 double or WTL3164 wrapped-exponent UNRM format.
 */
static uint64_t fpa_pack_f64(uint32_t sign, int32_t biased_exp, uint64_t sig,
                             uint32_t rm, bool unf_trap_en,
                             uint8_t *op_flags, uint8_t *unit_stat) {
    uint32_t lsb = (uint32_t)((sig >> 3) & 1ULL);
    uint32_t guard = (uint32_t)((sig >> 2) & 1ULL);
    uint32_t sticky = ((sig & 3ULL) != 0ULL) ? 1U : 0U;
    bool inexact = (guard != 0U) || (sticky != 0U);
    uint64_t frac53 = sig >> 3;

    if (biased_exp <= 0) {
        if (unf_trap_en && fpa_should_round_up(sign, rm, lsb, guard, sticky)) {
            frac53 += 1ULL;
            if ((frac53 & (UINT64_C(1) << 53)) != 0ULL) {
                frac53 >>= 1;
                biased_exp += 1;
            }
        }
        if (biased_exp <= 0) {
            *op_flags |= FPA_FLAG_UNF;
            if (biased_exp < -1024) {
                biased_exp = -1024;
                frac53 = UINT64_C(1) << 52;
                inexact = true;
            }
            if (inexact) {
                *op_flags |= FPA_FLAG_INX;
            }
            *unit_stat = inexact ? FPA_STAT_UNORM_INEXACT_64 : FPA_STAT_UNORM_EXACT_64;
            return ((uint64_t)sign << 63) |
                   (((uint64_t)((uint32_t)biased_exp & 0x7FFU)) << 52) |
                   (frac53 & UINT64_C(0x000FFFFFFFFFFFFF));
        }
        if (inexact) {
            *op_flags |= FPA_FLAG_INX;
        }
        *unit_stat = inexact ? FPA_STAT_NORM_INEXACT_64 : FPA_STAT_NORM_EXACT_64;
        return ((uint64_t)sign << 63) |
               ((uint64_t)(uint32_t)biased_exp << 52) |
               (frac53 & UINT64_C(0x000FFFFFFFFFFFFF));
    }

    if (fpa_should_round_up(sign, rm, lsb, guard, sticky)) {
        frac53 += 1ULL;
        if ((frac53 & (UINT64_C(1) << 53)) != 0ULL) {
            frac53 >>= 1;
            biased_exp += 1;
        }
    }

    if (biased_exp >= 2047) {
        *op_flags |= (uint8_t)(FPA_FLAG_OVF | FPA_FLAG_INX);
        *unit_stat = FPA_STAT_OVF_64;
        return fpa_overflow_f64(sign, rm);
    }

    if (inexact) {
        *op_flags |= FPA_FLAG_INX;
    }
    *unit_stat = inexact ? FPA_STAT_NORM_INEXACT_64 : FPA_STAT_NORM_EXACT_64;
    return ((uint64_t)sign << 63) |
           ((uint64_t)(uint32_t)biased_exp << 52) |
           (frac53 & UINT64_C(0x000FFFFFFFFFFFFF));
}

/* -------------------------------------------------------------------------- *
 * Soft-Float Single-Precision Operations                                     *
 * -------------------------------------------------------------------------- */

static uint32_t fpa_f32_add_sub(uint32_t a, uint32_t b, bool is_sub,
                                uint32_t rm, bool unf_trap_en,
                                uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f32(a, op_flags);
    b = fpa_flush_dnrm_f32(b, op_flags);
    if (is_f32_nan(a) || is_f32_nan(b)) {
        /*
         * WTL3164 separates SR3.NAN (bit 7) from SR3.INV (bit 6): NaN operands
         * propagate quietly with FPA_FLAG_NAN only (no FPA_FLAG_INV) when
         * SR2.NAN == 0, matching Genera float.lisp:1711-1736 & 2488-2504.
         */
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }
    if (is_sub) {
        b ^= UINT32_C(0x80000000);
    }

    uint32_t sa = a >> 31;
    uint32_t sb = b >> 31;

    if (is_f32_inf(a) || is_f32_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        if (is_f32_inf(a) && is_f32_inf(b) && sa != sb) {
            *op_flags |= FPA_FLAG_INV;
            return FPA_DEFAULT_NAN_32;
        }
        return is_f32_inf(a) ? a : b;
    }

    if (is_f32_zero(a) && is_f32_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        uint32_t sz = (rm == FPA_RM_MINUS) ? (sa | sb) : (sa & sb);
        return sz << 31;
    }
    if (is_f32_zero(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return b;
    }
    if (is_f32_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return a;
    }

    int32_t ea = (int32_t)((a >> 23) & 0xFFU);
    int32_t eb = (int32_t)((b >> 23) & 0xFFU);
    uint32_t siga = ((UINT32_C(1) << 23) | (a & UINT32_C(0x007FFFFF))) << 3;
    uint32_t sigb = ((UINT32_C(1) << 23) | (b & UINT32_C(0x007FFFFF))) << 3;

    if (ea < eb || (ea == eb && siga < sigb)) {
        int32_t te = ea; ea = eb; eb = te;
        uint32_t ts = siga; siga = sigb; sigb = ts;
        uint32_t tsg = sa; sa = sb; sb = tsg;
    }

    uint32_t diff = (uint32_t)(ea - eb);
    if (diff >= 31U) {
        sigb = 1U;
    } else if (diff > 0U) {
        uint32_t lost = sigb & ((UINT32_C(1) << diff) - 1U);
        sigb = (sigb >> diff) | ((lost != 0U) ? 1U : 0U);
    }

    uint32_t sig = 0U;
    int32_t exp = ea;
    if (sa == sb) {
        sig = siga + sigb;
        if ((sig & (UINT32_C(1) << 27)) != 0U) {
            sig = (sig >> 1) | (sig & 1U);
            exp += 1;
        }
    } else {
        sig = siga - sigb;
        if (sig == 0U) {
            *unit_stat = FPA_STAT_NORM_EXACT_32;
            return (rm == FPA_RM_MINUS) ? UINT32_C(0x80000000) : 0U;
        }
        int lead = fpa_clz32(sig);
        if (lead > 5) {
            int shift = lead - 5;
            sig <<= (unsigned)shift;
            exp -= shift;
        }
    }

    return fpa_pack_f32(sa, exp, sig, rm, unf_trap_en, false, op_flags, unit_stat);
}

static uint32_t fpa_f32_mul(uint32_t a, uint32_t b, uint32_t rm, bool unf_trap_en,
                            uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f32(a, op_flags);
    b = fpa_flush_dnrm_f32(b, op_flags);
    if (is_f32_nan(a) || is_f32_nan(b)) {
        /*
         * WTL3164 separates SR3.NAN (bit 7) from SR3.INV (bit 6): NaN operands
         * propagate quietly with FPA_FLAG_NAN only (no FPA_FLAG_INV) when
         * SR2.NAN == 0, matching Genera float.lisp:1711-1736 & 2488-2504.
         */
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }

    uint32_t sign = (a ^ b) >> 31;
    if ((is_f32_inf(a) && is_f32_zero(b)) || (is_f32_zero(a) && is_f32_inf(b))) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }
    if (is_f32_inf(a) || is_f32_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return (sign << 31) | UINT32_C(0x7F800000);
    }
    if (is_f32_zero(a) || is_f32_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return sign << 31;
    }

    int32_t ea = (int32_t)((a >> 23) & 0xFFU);
    int32_t eb = (int32_t)((b >> 23) & 0xFFU);
    uint64_t ma = (UINT64_C(1) << 23) | (uint64_t)(a & UINT32_C(0x007FFFFF));
    uint64_t mb = (UINT64_C(1) << 23) | (uint64_t)(b & UINT32_C(0x007FFFFF));
    uint64_t p = ma * mb;
    int32_t exp = ea + eb - 127;

    uint32_t sig = 0U;
    if ((p & (UINT64_C(1) << 47)) != 0ULL) {
        exp += 1;
        uint64_t lost = p & ((UINT64_C(1) << 21) - 1ULL);
        sig = (uint32_t)((p >> 21) | ((lost != 0ULL) ? 1ULL : 0ULL));
    } else {
        uint64_t lost = p & ((UINT64_C(1) << 20) - 1ULL);
        sig = (uint32_t)((p >> 20) | ((lost != 0ULL) ? 1ULL : 0ULL));
    }

    return fpa_pack_f32(sign, exp, sig, rm, unf_trap_en, false, op_flags, unit_stat);
}

static uint32_t fpa_f32_div(uint32_t a, uint32_t b, uint32_t rm, bool unf_trap_en,
                            uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f32(a, op_flags);
    b = fpa_flush_dnrm_f32(b, op_flags);
    if (is_f32_nan(a) || is_f32_nan(b)) {
        /*
         * WTL3164 separates SR3.NAN (bit 7) from SR3.INV (bit 6): NaN operands
         * propagate quietly with FPA_FLAG_NAN only (no FPA_FLAG_INV) when
         * SR2.NAN == 0, matching Genera float.lisp:1711-1736 & 2488-2504.
         */
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }

    uint32_t sign = (a ^ b) >> 31;
    if ((is_f32_inf(a) && is_f32_inf(b)) || (is_f32_zero(a) && is_f32_zero(b))) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }
    if (is_f32_inf(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return (sign << 31) | UINT32_C(0x7F800000);
    }
    if (is_f32_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return sign << 31;
    }
    if (is_f32_zero(b)) {
        *op_flags |= FPA_FLAG_DVZ;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return (sign << 31) | UINT32_C(0x7F800000);
    }
    if (is_f32_zero(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return sign << 31;
    }

    int32_t ea = (int32_t)((a >> 23) & 0xFFU);
    int32_t eb = (int32_t)((b >> 23) & 0xFFU);
    uint64_t ma = (UINT64_C(1) << 23) | (uint64_t)(a & UINT32_C(0x007FFFFF));
    uint64_t mb = (UINT64_C(1) << 23) | (uint64_t)(b & UINT32_C(0x007FFFFF));
    int32_t exp = ea - eb + 127;

    if (ma < mb) {
        ma <<= 1;
        exp -= 1;
    }

    uint64_t num = ma << 26;
    uint64_t q = num / mb;
    uint64_t rem = num % mb;
    uint32_t sig = (uint32_t)(q | ((rem != 0ULL) ? 1ULL : 0ULL));

    return fpa_pack_f32(sign, exp, sig, rm, unf_trap_en, false, op_flags, unit_stat);
}

static uint32_t fpa_f32_sqrt(uint32_t b, uint32_t rm, uint8_t *op_flags, uint8_t *unit_stat) {
    b = fpa_flush_dnrm_f32(b, op_flags);
    if (is_f32_nan(b)) {
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }
    if (is_f32_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return b;
    }
    if ((b & UINT32_C(0x80000000)) != 0U) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return FPA_DEFAULT_NAN_32;
    }
    if (is_f32_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_32;
        return b;
    }

    int32_t e = (int32_t)((b >> 23) & 0xFFU) - 127;
    uint32_t odd = (uint32_t)(e & 1);
    int32_t out_e = (e >= 0) ? (e / 2) : ((e - 1) / 2);
    int32_t out_biased = out_e + 127;

    uint64_t m = (UINT64_C(1) << 23) | (uint64_t)(b & UINT32_C(0x007FFFFF));
    uint64_t rad_hi = (m << odd) << 1; /* MSB in bits <25:24> */

    uint64_t q = 0ULL;
    uint64_t rem = 0ULL;
    for (int k = 24; k >= 0; k--) {
        uint64_t two_bits = (k >= 12) ? ((rad_hi >> (unsigned)(2 * (k - 12))) & 3ULL) : 0ULL;
        rem = (rem << 2) | two_bits;
        uint64_t trial = (q << 2) | 1ULL;
        if (rem >= trial) {
            rem -= trial;
            q = (q << 1) | 1ULL;
        } else {
            q <<= 1;
        }
    }

    uint32_t sig = (uint32_t)((q << 2) | ((rem != 0ULL) ? 1ULL : 0ULL));
    return fpa_pack_f32(0U, out_biased, sig, rm, false, false, op_flags, unit_stat);
}

static int fpa_f32_cmp(uint32_t a, uint32_t b) {
    if (is_f32_zero(a) && is_f32_zero(b)) {
        return 0;
    }
    uint32_t sa = a >> 31;
    uint32_t sb = b >> 31;
    if (sa != sb) {
        return (sa != 0U) ? -1 : 1;
    }
    if (a == b) {
        return 0;
    }
    uint32_t ma = a & UINT32_C(0x7FFFFFFF);
    uint32_t mb = b & UINT32_C(0x7FFFFFFF);
    if (sa == 0U) {
        return (ma < mb) ? -1 : 1;
    }
    return (ma < mb) ? 1 : -1;
}

/* -------------------------------------------------------------------------- *
 * Soft-Float Double-Precision Operations                                     *
 * -------------------------------------------------------------------------- */

static uint64_t fpa_f64_add_sub(uint64_t a, uint64_t b, bool is_sub,
                                uint32_t rm, bool unf_trap_en,
                                uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f64(a, op_flags);
    b = fpa_flush_dnrm_f64(b, op_flags);
    if (is_f64_nan(a) || is_f64_nan(b)) {
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }
    if (is_sub) {
        b ^= UINT64_C(0x8000000000000000);
    }

    uint32_t sa = (uint32_t)(a >> 63);
    uint32_t sb = (uint32_t)(b >> 63);

    if (is_f64_inf(a) || is_f64_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        if (is_f64_inf(a) && is_f64_inf(b) && sa != sb) {
            *op_flags |= FPA_FLAG_INV;
            return FPA_DEFAULT_NAN_64;
        }
        return is_f64_inf(a) ? a : b;
    }

    if (is_f64_zero(a) && is_f64_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        uint32_t sz = (rm == FPA_RM_MINUS) ? (sa | sb) : (sa & sb);
        return (uint64_t)sz << 63;
    }
    if (is_f64_zero(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return b;
    }
    if (is_f64_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return a;
    }

    int32_t ea = (int32_t)((a >> 52) & 0x7FFULL);
    int32_t eb = (int32_t)((b >> 52) & 0x7FFULL);
    uint64_t siga = ((UINT64_C(1) << 52) | (a & UINT64_C(0x000FFFFFFFFFFFFF))) << 3;
    uint64_t sigb = ((UINT64_C(1) << 52) | (b & UINT64_C(0x000FFFFFFFFFFFFF))) << 3;

    if (ea < eb || (ea == eb && siga < sigb)) {
        int32_t te = ea; ea = eb; eb = te;
        uint64_t ts = siga; siga = sigb; sigb = ts;
        uint32_t tsg = sa; sa = sb; sb = tsg;
    }

    uint32_t diff = (uint32_t)(ea - eb);
    if (diff >= 63U) {
        sigb = 1ULL;
    } else if (diff > 0U) {
        uint64_t lost = sigb & ((UINT64_C(1) << diff) - 1ULL);
        sigb = (sigb >> diff) | ((lost != 0ULL) ? 1ULL : 0ULL);
    }

    uint64_t sig = 0ULL;
    int32_t exp = ea;
    if (sa == sb) {
        sig = siga + sigb;
        if ((sig & (UINT64_C(1) << 56)) != 0ULL) {
            sig = (sig >> 1) | (sig & 1ULL);
            exp += 1;
        }
    } else {
        sig = siga - sigb;
        if (sig == 0ULL) {
            *unit_stat = FPA_STAT_NORM_EXACT_64;
            return (rm == FPA_RM_MINUS) ? UINT64_C(0x8000000000000000) : 0ULL;
        }
        int lead = fpa_clz64(sig);
        if (lead > 8) {
            int shift = lead - 8;
            sig <<= (unsigned)shift;
            exp -= shift;
        }
    }

    return fpa_pack_f64(sa, exp, sig, rm, unf_trap_en, op_flags, unit_stat);
}

static uint64_t fpa_f64_mul(uint64_t a, uint64_t b, uint32_t rm, bool unf_trap_en,
                            uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f64(a, op_flags);
    b = fpa_flush_dnrm_f64(b, op_flags);
    if (is_f64_nan(a) || is_f64_nan(b)) {
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }

    uint32_t sign = (uint32_t)((a ^ b) >> 63);
    if ((is_f64_inf(a) && is_f64_zero(b)) || (is_f64_zero(a) && is_f64_inf(b))) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }
    if (is_f64_inf(a) || is_f64_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return ((uint64_t)sign << 63) | UINT64_C(0x7FF0000000000000);
    }
    if (is_f64_zero(a) || is_f64_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return (uint64_t)sign << 63;
    }

    int32_t ea = (int32_t)((a >> 52) & 0x7FFULL);
    int32_t eb = (int32_t)((b >> 52) & 0x7FFULL);
    uint64_t ma = (UINT64_C(1) << 52) | (a & UINT64_C(0x000FFFFFFFFFFFFF));
    uint64_t mb = (UINT64_C(1) << 52) | (b & UINT64_C(0x000FFFFFFFFFFFFF));
    uint64_t p_hi = 0ULL, p_lo = 0ULL;
    fpa_mul64x64(ma, mb, &p_hi, &p_lo);
    int32_t exp = ea + eb - 1023;

    uint64_t sig = 0ULL;
    if ((p_hi & (UINT64_C(1) << 41)) != 0ULL) {
        exp += 1;
        uint64_t lost = p_lo & ((UINT64_C(1) << 50) - 1ULL);
        sig = (p_hi << 14) | (p_lo >> 50) | ((lost != 0ULL) ? 1ULL : 0ULL);
    } else {
        uint64_t lost = p_lo & ((UINT64_C(1) << 49) - 1ULL);
        sig = (p_hi << 15) | (p_lo >> 49) | ((lost != 0ULL) ? 1ULL : 0ULL);
    }

    return fpa_pack_f64(sign, exp, sig, rm, unf_trap_en, op_flags, unit_stat);
}

static uint64_t fpa_f64_div(uint64_t a, uint64_t b, uint32_t rm, bool unf_trap_en,
                            uint8_t *op_flags, uint8_t *unit_stat) {
    a = fpa_flush_dnrm_f64(a, op_flags);
    b = fpa_flush_dnrm_f64(b, op_flags);
    if (is_f64_nan(a) || is_f64_nan(b)) {
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }

    uint32_t sign = (uint32_t)((a ^ b) >> 63);
    if ((is_f64_inf(a) && is_f64_inf(b)) || (is_f64_zero(a) && is_f64_zero(b))) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }
    if (is_f64_inf(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return ((uint64_t)sign << 63) | UINT64_C(0x7FF0000000000000);
    }
    if (is_f64_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return (uint64_t)sign << 63;
    }
    if (is_f64_zero(b)) {
        *op_flags |= FPA_FLAG_DVZ;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return ((uint64_t)sign << 63) | UINT64_C(0x7FF0000000000000);
    }
    if (is_f64_zero(a)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return (uint64_t)sign << 63;
    }

    int32_t ea = (int32_t)((a >> 52) & 0x7FFULL);
    int32_t eb = (int32_t)((b >> 52) & 0x7FFULL);
    uint64_t ma = (UINT64_C(1) << 52) | (a & UINT64_C(0x000FFFFFFFFFFFFF));
    uint64_t mb = (UINT64_C(1) << 52) | (b & UINT64_C(0x000FFFFFFFFFFFFF));
    int32_t exp = ea - eb + 1023;

    if (ma < mb) {
        ma <<= 1;
        exp -= 1;
    }

    uint64_t q = 0ULL;
    uint64_t rem = ma;
    for (int i = 55; i >= 0; i--) {
        if (rem >= mb) {
            rem -= mb;
            q |= (UINT64_C(1) << (unsigned)i);
        }
        if (i > 0) {
            rem <<= 1;
        }
    }
    uint64_t sig = q | ((rem != 0ULL) ? 1ULL : 0ULL);

    return fpa_pack_f64(sign, exp, sig, rm, unf_trap_en, op_flags, unit_stat);
}

static uint64_t fpa_f64_sqrt(uint64_t b, uint32_t rm, uint8_t *op_flags, uint8_t *unit_stat) {
    b = fpa_flush_dnrm_f64(b, op_flags);
    if (is_f64_nan(b)) {
        *op_flags |= FPA_FLAG_NAN;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }
    if (is_f64_zero(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return b;
    }
    if ((b & UINT64_C(0x8000000000000000)) != 0ULL) {
        *op_flags |= FPA_FLAG_INV;
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return FPA_DEFAULT_NAN_64;
    }
    if (is_f64_inf(b)) {
        *unit_stat = FPA_STAT_NORM_EXACT_64;
        return b;
    }

    int32_t e = (int32_t)((b >> 52) & 0x7FFULL) - 1023;
    uint32_t odd = (uint32_t)(e & 1);
    int32_t out_e = (e >= 0) ? (e / 2) : ((e - 1) / 2);
    int32_t out_biased = out_e + 1023;

    uint64_t m_odd = ((UINT64_C(1) << 52) | (b & UINT64_C(0x000FFFFFFFFFFFFF))) << odd;

    uint64_t q = 0ULL;
    uint64_t rem = 0ULL;
    for (int k = 53; k >= 0; k--) {
        uint64_t two_bits = (k >= 27) ? ((m_odd >> (unsigned)(2 * (k - 27))) & 3ULL) : 0ULL;
        rem = (rem << 2) | two_bits;
        uint64_t trial = (q << 2) | 1ULL;
        if (rem >= trial) {
            rem -= trial;
            q = (q << 1) | 1ULL;
        } else {
            q <<= 1;
        }
    }

    uint64_t sig = (q << 2) | ((rem != 0ULL) ? 1ULL : 0ULL);
    return fpa_pack_f64(0U, out_biased, sig, rm, false, op_flags, unit_stat);
}

static int fpa_f64_cmp(uint64_t a, uint64_t b) {
    if (is_f64_zero(a) && is_f64_zero(b)) {
        return 0;
    }
    uint32_t sa = (uint32_t)(a >> 63);
    uint32_t sb = (uint32_t)(b >> 63);
    if (sa != sb) {
        return (sa != 0U) ? -1 : 1;
    }
    if (a == b) {
        return 0;
    }
    uint64_t ma = a & UINT64_C(0x7FFFFFFFFFFFFFFF);
    uint64_t mb = b & UINT64_C(0x7FFFFFFFFFFFFFFF);
    if (sa == 0U) {
        return (ma < mb) ? -1 : 1;
    }
    return (ma < mb) ? 1 : -1;
}

/* -------------------------------------------------------------------------- *
 * Soft-Float Conversions                                                     *
 * -------------------------------------------------------------------------- */

static uint32_t fpa_float_to_i32(uint32_t sign, int32_t e, uint64_t m, int frac_bits,
                                 uint32_t eff_rm, uint8_t *op_flags, uint8_t *unit_stat) {
    if (e >= 32) {
        *op_flags |= FPA_FLAG_IOVF;
        *unit_stat = FPA_STAT_INT_OVF;
        return sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
    }

    uint64_t imag = 0ULL;
    uint32_t guard = 0U;
    uint32_t sticky = 0U;

    if (e >= frac_bits) {
        imag = m << (unsigned)(e - frac_bits);
    } else if (e >= 0) {
        unsigned shift = (unsigned)(frac_bits - e);
        imag = m >> shift;
        guard = (uint32_t)((m >> (shift - 1U)) & 1ULL);
        sticky = ((m & ((UINT64_C(1) << (shift - 1U)) - 1ULL)) != 0ULL) ? 1U : 0U;
    } else if (e == -1) {
        imag = 0ULL;
        guard = 1U;
        sticky = ((m & ((UINT64_C(1) << (unsigned)frac_bits) - 1ULL)) != 0ULL) ? 1U : 0U;
    } else {
        imag = 0ULL;
        guard = 0U;
        sticky = 1U;
    }

    bool inexact = (guard != 0U) || (sticky != 0U);
    if (fpa_should_round_up(sign, eff_rm, (uint32_t)(imag & 1ULL), guard, sticky)) {
        imag += 1ULL;
    }

    if ((sign == 0U && imag > UINT64_C(0x7FFFFFFF)) ||
        (sign != 0U && imag > UINT64_C(0x80000000))) {
        *op_flags |= FPA_FLAG_IOVF;
        *unit_stat = FPA_STAT_INT_OVF;
        return sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
    }

    if (inexact) {
        *op_flags |= FPA_FLAG_INX;
    }
    *unit_stat = inexact ? FPA_STAT_NORM_INEXACT_32 : FPA_STAT_NORM_EXACT_32;
    return sign ? (uint32_t)(0ULL - imag) : (uint32_t)imag;
}

/* -------------------------------------------------------------------------- *
 * Opcode Tables & Execution                                                  *
 * -------------------------------------------------------------------------- */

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

static bool fpa_is_int_input_opcode(uint32_t opcode) {
    return (opcode == 0374U) || (opcode == 0430U) || (opcode == 0434U);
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
    uint32_t rm = ((uint32_t)fpa->status_regs[0] >> 1) & 0x03U;
    bool unf_trap_en = (fpa->status_regs[2] & FPA_FLAG_UNF) != 0U;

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
        uint32_t a = fpa->r0_hi;
        uint32_t b = fpa->r1_hi;
        uint32_t ru = 0U;
        if (opcode == 0000U) {
            unit = FPA_UNIT_ADD;
            ru = fpa_f32_add_sub(a, b, false, rm, unf_trap_en, &op_flags, &unit_stat);
        } else if (opcode == 0004U) {
            unit = FPA_UNIT_ADD;
            ru = fpa_f32_add_sub(a, b, true, rm, unf_trap_en, &op_flags, &unit_stat);
        } else if (opcode == 0010U) {
            unit = FPA_UNIT_MUL;
            ru = fpa_f32_mul(a, b, rm, unf_trap_en, &op_flags, &unit_stat);
        } else {
            unit = FPA_UNIT_DIV;
            ru = fpa_f32_div(a, b, rm, unf_trap_en, &op_flags, &unit_stat);
        }
        fpa_pack_r0_f32(fpa, ru);
        break;
    }

    /* Single-precision sign-bit ops (pure logical: no exceptions, NaN preserved) */
    case 0060U: /* SINGLE-UNARY-MINUS */
    case 0554U: /* SINGLE-ABS */ {
        unit = (opcode == 0060U) ? FPA_UNIT_ADD : FPA_UNIT_MUL;
        uint32_t bu = fpa->r1_hi;
        uint32_t ru = (opcode == 0060U)
                          ? (bu ^ UINT32_C(0x80000000))
                          : (bu & UINT32_C(0x7FFFFFFF));
        unit_stat = FPA_STAT_NORM_EXACT_32;
        fpa_pack_r0_f32(fpa, ru);
        break;
    }

    case 0510U: /* SINGLE-SQRT */ {
        unit = FPA_UNIT_DIV;
        uint32_t ru = fpa_f32_sqrt(fpa->r1_hi, rm, &op_flags, &unit_stat);
        fpa_pack_r0_f32(fpa, ru);
        break;
    }

    /* Single-precision binary comparisons */
    case 0100U: case 0120U: /* SINGLE-EQUAL-NUMBER */
    case 0104U: case 0124U: /* SINGLE-LESSP */
    case 0110U: case 0130U: /* SINGLE-GREATERP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint32_t au = fpa_flush_dnrm_f32(fpa->r0_hi, &op_flags);
        uint32_t bu = fpa_flush_dnrm_f32(fpa->r1_hi, &op_flags);
        bool is_eq = (opcode == 0100U || opcode == 0120U);
        if (is_f32_nan(au) || is_f32_nan(bu)) {
            op_flags |= is_eq ? FPA_FLAG_NAN : (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            int cmp = fpa_f32_cmp(au, bu);
            bool c = is_eq ? (cmp == 0)
                   : (opcode == 0104U || opcode == 0124U) ? (cmp < 0)
                                                          : (cmp > 0);
            fpa->last_cond = c ? 1U : 0U;
        }
        break;
    }

    /* Single-precision unary comparisons */
    case 0160U: /* SINGLE-ZEROP */
    case 0164U: /* SINGLE-MINUSP */
    case 0170U: /* SINGLE-PLUSP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint32_t bu = fpa_flush_dnrm_f32(fpa->r1_hi, &op_flags);
        if (is_f32_nan(bu)) {
            op_flags |= (opcode == 0160U) ? FPA_FLAG_NAN : (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            bool c = false;
            if (opcode == 0160U) {
                c = is_f32_zero(bu);
            } else if (opcode == 0164U) {
                c = !is_f32_zero(bu) && ((bu & UINT32_C(0x80000000)) != 0U);
            } else {
                c = !is_f32_zero(bu) && ((bu & UINT32_C(0x80000000)) == 0U);
            }
            fpa->last_cond = c ? 1U : 0U;
        }
        break;
    }

    /* Double-precision binary arithmetic */
    case 0200U: /* DOUBLE-ADD */
    case 0204U: /* DOUBLE-SUB */
    case 0210U: /* DOUBLE-MULTIPLY */
    case 0214U: /* DOUBLE-QUOTIENT */
    case 0244U: /* DOUBLE-RATIONAL-QUOTIENT */ {
        uint64_t a = fpa_r0_u64(fpa);
        uint64_t b = fpa_r1_u64(fpa);
        uint64_t ru = 0ULL;
        if (opcode == 0200U) {
            unit = FPA_UNIT_ADD;
            ru = fpa_f64_add_sub(a, b, false, rm, unf_trap_en, &op_flags, &unit_stat);
        } else if (opcode == 0204U) {
            unit = FPA_UNIT_ADD;
            ru = fpa_f64_add_sub(a, b, true, rm, unf_trap_en, &op_flags, &unit_stat);
        } else if (opcode == 0210U) {
            unit = FPA_UNIT_MUL;
            ru = fpa_f64_mul(a, b, rm, unf_trap_en, &op_flags, &unit_stat);
        } else {
            unit = FPA_UNIT_DIV;
            ru = fpa_f64_div(a, b, rm, unf_trap_en, &op_flags, &unit_stat);
        }
        fpa_pack_r0_f64(fpa, ru);
        break;
    }

    /* Double-precision sign-bit ops (pure logical: no exceptions, NaN preserved) */
    case 0260U: /* DOUBLE-UNARY-MINUS */
    case 0544U: /* DOUBLE-ABS */ {
        unit = FPA_UNIT_MUL;
        uint64_t bu = fpa_r1_u64(fpa);
        uint64_t ru = (opcode == 0260U)
                          ? (bu ^ UINT64_C(0x8000000000000000))
                          : (bu & UINT64_C(0x7FFFFFFFFFFFFFFF));
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa_pack_r0_f64(fpa, ru);
        break;
    }

    case 0500U: /* DOUBLE-SQRT */ {
        unit = FPA_UNIT_DIV;
        uint64_t ru = fpa_f64_sqrt(fpa_r1_u64(fpa), rm, &op_flags, &unit_stat);
        fpa_pack_r0_f64(fpa, ru);
        break;
    }

    /* Double-precision binary comparisons */
    case 0300U: case 0320U: /* DOUBLE-EQUAL-NUMBER */
    case 0304U: case 0324U: /* DOUBLE-LESSP */
    case 0310U: case 0330U: /* DOUBLE-GREATERP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint64_t au = fpa_flush_dnrm_f64(fpa_r0_u64(fpa), &op_flags);
        uint64_t bu = fpa_flush_dnrm_f64(fpa_r1_u64(fpa), &op_flags);
        bool is_eq = (opcode == 0300U || opcode == 0320U);
        if (is_f64_nan(au) || is_f64_nan(bu)) {
            op_flags |= is_eq ? FPA_FLAG_NAN : (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            int cmp = fpa_f64_cmp(au, bu);
            bool c = is_eq ? (cmp == 0)
                   : (opcode == 0304U || opcode == 0324U) ? (cmp < 0)
                                                          : (cmp > 0);
            fpa->last_cond = c ? 1U : 0U;
        }
        break;
    }

    /* Double-precision unary comparisons */
    case 0360U: /* DOUBLE-ZEROP */
    case 0364U: /* DOUBLE-MINUSP */
    case 0370U: /* DOUBLE-PLUSP */ {
        unit = FPA_UNIT_MUL;
        is_compare = true;
        uint64_t bu = fpa_flush_dnrm_f64(fpa_r1_u64(fpa), &op_flags);
        if (is_f64_nan(bu)) {
            op_flags |= (opcode == 0360U) ? FPA_FLAG_NAN : (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_INV);
            fpa->last_cond = 0U;
        } else {
            bool c = false;
            if (opcode == 0360U) {
                c = is_f64_zero(bu);
            } else if (opcode == 0364U) {
                c = !is_f64_zero(bu) && ((bu & UINT64_C(0x8000000000000000)) != 0ULL);
            } else {
                c = !is_f64_zero(bu) && ((bu & UINT64_C(0x8000000000000000)) == 0ULL);
            }
            fpa->last_cond = c ? 1U : 0U;
        }
        break;
    }

    /* Integer multiply (32-bit integers packed in R0<52:21> and R1<52:21>) */
    case 0374U: /* FIXNUM-MULTIPLY */ {
        unit = FPA_UNIT_MUL;
        int32_t a = (int32_t)fpa_unpack_int(fpa->r0_hi, fpa->r0_lo);
        int32_t b = (int32_t)fpa_unpack_int(fpa->r1_hi, fpa->r1_lo);
        int64_t p = (int64_t)a * (int64_t)b;
        uint32_t ru = (uint32_t)(uint64_t)p;
        if (p < (int64_t)INT32_MIN || p > (int64_t)INT32_MAX) {
            op_flags |= FPA_FLAG_IOVF;
            unit_stat = FPA_STAT_INT_OVF;
        } else {
            unit_stat = FPA_STAT_NORM_EXACT_32;
        }
        fpa_pack_r0_int(fpa, ru);
        break;
    }

    /* Conversions: Float -> Fixnum (result packed in R0<52:21>) */
    case 0400U: /* CONVERT-DOUBLE-TO-FIXNUM-ROUNDING */
    case 0404U: /* CONVERT-DOUBLE-TO-FIXNUM-TRUNCATING */
    case 0410U: /* CONVERT-SINGLE-TO-FIXNUM-ROUNDING */
    case 0414U: /* CONVERT-SINGLE-TO-FIXNUM-TRUNCATING */ {
        unit = FPA_UNIT_ADD;
        bool is_dbl = (opcode == 0400U || opcode == 0404U);
        bool is_trunc = (opcode == 0404U || opcode == 0414U);
        uint32_t eff_rm = is_trunc ? FPA_RM_ZERO : rm;
        uint32_t ru = 0U;

        if (is_dbl) {
            uint64_t bu = fpa_flush_dnrm_f64(fpa_r1_u64(fpa), &op_flags);
            uint32_t sign = (uint32_t)(bu >> 63);
            if (is_f64_nan(bu)) {
                op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_IOVF);
                unit_stat = FPA_STAT_INT_OVF;
                ru = sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
            } else if (is_f64_inf(bu)) {
                op_flags |= FPA_FLAG_IOVF;
                unit_stat = FPA_STAT_INT_OVF;
                ru = sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
            } else if (is_f64_zero(bu)) {
                unit_stat = FPA_STAT_NORM_EXACT_32;
                ru = 0U;
            } else {
                int32_t e = (int32_t)((bu >> 52) & 0x7FFULL) - 1023;
                uint64_t m = (UINT64_C(1) << 52) | (bu & UINT64_C(0x000FFFFFFFFFFFFF));
                ru = fpa_float_to_i32(sign, e, m, 52, eff_rm, &op_flags, &unit_stat);
            }
        } else {
            uint32_t bu = fpa_flush_dnrm_f32(fpa->r1_hi, &op_flags);
            uint32_t sign = bu >> 31;
            if (is_f32_nan(bu)) {
                op_flags |= (uint8_t)(FPA_FLAG_NAN | FPA_FLAG_IOVF);
                unit_stat = FPA_STAT_INT_OVF;
                ru = sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
            } else if (is_f32_inf(bu)) {
                op_flags |= FPA_FLAG_IOVF;
                unit_stat = FPA_STAT_INT_OVF;
                ru = sign ? UINT32_C(0x80000000) : UINT32_C(0x7FFFFFFF);
            } else if (is_f32_zero(bu)) {
                unit_stat = FPA_STAT_NORM_EXACT_32;
                ru = 0U;
            } else {
                int32_t e = (int32_t)((bu >> 23) & 0xFFU) - 127;
                uint64_t m = (UINT64_C(1) << 23) | (uint64_t)(bu & UINT32_C(0x007FFFFF));
                ru = fpa_float_to_i32(sign, e, m, 23, eff_rm, &op_flags, &unit_stat);
            }
        }
        fpa_pack_r0_int(fpa, ru);
        break;
    }

    /* Conversions: Fixnum -> Float (input unpacked from R1<52:21>) */
    case 0430U: /* CONVERT-FIXNUM-TO-DOUBLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        int32_t iv = (int32_t)fpa_unpack_int(fpa->r1_hi, fpa->r1_lo);
        uint64_t ru = 0ULL;
        if (iv != 0) {
            uint32_t sign = (iv < 0) ? 1U : 0U;
            uint32_t mag = (iv < 0) ? (uint32_t)(0U - (uint32_t)iv) : (uint32_t)iv;
            int msb = 31 - fpa_clz32(mag);
            uint64_t shifted = ((uint64_t)mag) << (unsigned)(52 - msb);
            ru = ((uint64_t)sign << 63) |
                 ((uint64_t)(uint32_t)(1023 + msb) << 52) |
                 (shifted & UINT64_C(0x000FFFFFFFFFFFFF));
        }
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa_pack_r0_f64(fpa, ru);
        break;
    }

    case 0434U: /* CONVERT-FIXNUM-TO-SINGLE-TRUNCATING */ {
        unit = FPA_UNIT_ADD;
        int32_t iv = (int32_t)fpa_unpack_int(fpa->r1_hi, fpa->r1_lo);
        uint32_t ru = 0U;
        if (iv == 0) {
            unit_stat = FPA_STAT_NORM_EXACT_32;
        } else {
            uint32_t sign = (iv < 0) ? 1U : 0U;
            uint32_t mag = (iv < 0) ? (uint32_t)(0U - (uint32_t)iv) : (uint32_t)iv;
            int msb = 31 - fpa_clz32(mag);
            int32_t biased = 127 + msb;
            uint32_t sig = 0U;
            if (msb <= 26) {
                sig = mag << (unsigned)(26 - msb);
            } else {
                unsigned sh = (unsigned)(msb - 26);
                uint32_t lost = mag & ((UINT32_C(1) << sh) - 1U);
                sig = (mag >> sh) | ((lost != 0U) ? 1U : 0U);
            }
            ru = fpa_pack_f32(sign, biased, sig, FPA_RM_ZERO, false, false,
                              &op_flags, &unit_stat);
        }
        fpa_pack_r0_f32(fpa, ru);
        break;
    }

    /* Conversions: Double <-> Single */
    case 0440U: /* CONVERT-DOUBLE-TO-SINGLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        uint64_t bu = fpa_flush_dnrm_f64(fpa_r1_u64(fpa), &op_flags);
        uint32_t sign = (uint32_t)(bu >> 63);
        uint32_t ru = 0U;
        if (is_f64_nan(bu)) {
            op_flags |= FPA_FLAG_NAN;
            unit_stat = FPA_STAT_NORM_EXACT_32;
            ru = FPA_DEFAULT_NAN_32;
        } else if (is_f64_inf(bu)) {
            unit_stat = FPA_STAT_NORM_EXACT_32;
            ru = (sign << 31) | UINT32_C(0x7F800000);
        } else if (is_f64_zero(bu)) {
            unit_stat = FPA_STAT_NORM_EXACT_32;
            ru = sign << 31;
        } else {
            int32_t d_exp = (int32_t)((bu >> 52) & 0x7FFULL);
            int32_t s_biased = d_exp - 1023 + 127;
            uint64_t m = (UINT64_C(1) << 52) | (bu & UINT64_C(0x000FFFFFFFFFFFFF));
            uint64_t lost = m & ((UINT64_C(1) << 26) - 1ULL);
            uint32_t sig = (uint32_t)((m >> 26) | ((lost != 0ULL) ? 1ULL : 0ULL));
            ru = fpa_pack_f32(sign, s_biased, sig, rm, unf_trap_en, true,
                              &op_flags, &unit_stat);
        }
        fpa_pack_r0_f32(fpa, ru);
        break;
    }

    case 0450U: /* CONVERT-SINGLE-TO-DOUBLE-ROUNDING */ {
        unit = FPA_UNIT_ADD;
        uint32_t bu = fpa_flush_dnrm_f32(fpa->r1_hi, &op_flags);
        uint32_t sign = bu >> 31;
        uint64_t ru = 0ULL;
        if (is_f32_nan(bu)) {
            op_flags |= FPA_FLAG_NAN;
            ru = FPA_DEFAULT_NAN_64;
        } else if (is_f32_inf(bu)) {
            ru = ((uint64_t)sign << 63) | UINT64_C(0x7FF0000000000000);
        } else if (is_f32_zero(bu)) {
            ru = (uint64_t)sign << 63;
        } else {
            uint32_t s_exp = (bu >> 23) & 0xFFU;
            uint32_t s_frac = bu & UINT32_C(0x007FFFFF);
            uint32_t d_exp = s_exp + (1023U - 127U);
            ru = ((uint64_t)sign << 63) |
                 ((uint64_t)d_exp << 52) |
                 ((uint64_t)s_frac << 29);
        }
        unit_stat = FPA_STAT_NORM_EXACT_64;
        fpa_pack_r0_f64(fpa, ru);
        break;
    }

    default:
        break;
    }

    /* Accumulate sticky flags into SR3 */
    fpa->status_regs[3] |= op_flags;

    /*
     * Advance internal status queue on every non-compare op (SR6 -> SR10,
     * SR5 -> SR9, SR4 -> SR8, clearing SR4/SR5/SR7) and write active unit
     * status nibble. Compares leave SR4..SR10 and SR6 untouched, updating
     * only SR11<5> (FPCN).
     */
    if (!is_compare) {
        fpa->status_regs[10] = fpa->status_regs[6];
        fpa->status_regs[9]  = fpa->status_regs[5];
        fpa->status_regs[8]  = fpa->status_regs[4];
        fpa->status_regs[4]  = 0U;
        fpa->status_regs[5]  = 0U;
        fpa->status_regs[7]  = 0U;

        if (unit == FPA_UNIT_ADD) {
            fpa->status_regs[6] =
                (uint8_t)((fpa->status_regs[6] & 0x0FU) | ((unit_stat & 0x0FU) << 4));
        } else if (unit == FPA_UNIT_MUL) {
            fpa->status_regs[6] =
                (uint8_t)((fpa->status_regs[6] & 0xF0U) | (unit_stat & 0x0FU));
        } else {
            fpa->status_regs[11] =
                (uint8_t)((fpa->status_regs[11] & 0xF0U) | (unit_stat & 0x0FU));
        }
    } else {
        if (fpa->last_cond != 0U) {
            fpa->status_regs[11] |= FPA_SR11_FPCN;
        } else {
            fpa->status_regs[11] &= (uint8_t)~FPA_SR11_FPCN;
        }
    }

    /* Synchronous completion: DSR-IN-PROGRESS is always 0 */
    fpa->status_regs[11] &= (uint8_t)~FPA_SR11_DSR_IN_PROGRESS;

    /*
     * Underflow ALWAYS raises FPEX (even when SR2.UNF == 0) so software can
     * unwrap WTL3164 UNRM results into IEEE subnormals. Other exceptions raise
     * FPEX only when enabled in SR2. Sticky FPEX stays set in SR11<7> until
     * software clears SR11 when SR0.FPEX_STICKY is set.
     */
    bool trapped = ((op_flags & fpa->status_regs[2]) != 0U) ||
                   ((op_flags & FPA_FLAG_UNF) != 0U);
    if (trapped) {
        fpa->status_regs[11] |= FPA_SR11_FPEX_TAKEN;
    } else if ((fpa->status_regs[0] & FPA_SR0_FPEX_STICKY) == 0U) {
        fpa->status_regs[11] &= (uint8_t)~FPA_SR11_FPEX_TAKEN;
    }
    fpa->last_fpex = ((fpa->status_regs[11] & FPA_SR11_FPEX_TAKEN) != 0U) ? 1U : 0U;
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

    /*
     * Every FPA coprocessor read drives its Ivory data-type tag directly from
     * SR11<7> (FPEX_TAKEN): DTP_FIXNUM when FPEX is asserted, else DTP_SINGLE_FLOAT.
     */
    IvoryDataType dtp = ((fpa->status_regs[11] & FPA_SR11_FPEX_TAKEN) != 0U)
                            ? DTP_FIXNUM
                            : DTP_SINGLE_FLOAT;

    if (reg == 0001U) {
        return ivory_make_word(IVORY_CDR_NEXT, dtp, fpa->r1_lo);
    }
    if (reg == 0002U) {
        return ivory_make_word(IVORY_CDR_NEXT, dtp, fpa->r0_hi);
    }
    if (reg == 0003U) {
        return ivory_make_word(IVORY_CDR_NEXT, dtp, fpa->r0_lo);
    }
    if (reg == 0400U) {
        return ivory_make_word(IVORY_CDR_NEXT, dtp, fpa_unpack_int(fpa->r0_hi, fpa->r0_lo));
    }
    if (reg >= 0600U && reg <= 0613U) {
        uint32_t idx = reg - 0600U;
        return ivory_make_word(IVORY_CDR_NEXT, dtp,
                               (uint32_t)fpa->status_regs[idx] << 24);
    }
    if (fpa_is_compare_read_reg(reg)) {
        uint32_t cond_bit = ((fpa->status_regs[11] & FPA_SR11_FPCN) != 0U) ? 1U : 0U;
        return ivory_make_word(IVORY_CDR_NEXT, dtp, cond_bit);
    }
    return ivory_make_word(IVORY_CDR_NEXT, dtp, 0U);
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
    case 0374U: /* FIXNUM-MULTIPLY first arg packed in R0<52:21> */
        fpa_pack_r0_int(fpa, raw);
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
            fpa->last_cond =
                ((fpa->status_regs[11] & FPA_SR11_FPCN) != 0U) ? 1U : 0U;
        }
        return;
    }

    if ((reg & 3U) == 1U && reg <= 0555U) {
        uint32_t opcode = reg - 1U;
        if (fpa_is_valid_opcode(opcode)) {
            if (fpa_is_int_input_opcode(opcode)) {
                fpa->r1_hi = raw >> 11;
                fpa->r1_lo = raw << 21;
            } else {
                fpa->r1_hi = raw;
            }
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
    ivory_fpa_write(cpu, 0000U, a);
    ivory_fpa_write(cpu, fpa_opcode + 1U, b);

    IvoryWord res = ivory_fpa_read(cpu, 0002U);
    if (res.q.data_type != DTP_SINGLE_FLOAT) {
        return false;
    }
    if (out) {
        *out = res;
    }
    return true;
}
