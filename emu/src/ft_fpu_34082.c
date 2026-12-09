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
 *
 * Derived from:
 *   - Texas Instruments TMS34082 Designer's Handbook (2564007-9721 Rev A, May 1991)
 *   - Symbolics Photon hardware documentation (fpu, local §6.8/§6.17, asq_proc)
 *   - Empirical verification against Genera 8.3 CHECK-FOR-FPU and all 20
 *     PHOTON-FPU:* records [76..95] in microload-74.ibin.
 */

#include "ft_internal.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

/* ========================================================================== *
 * 2. Opaque PhotonFpu State Structure                                        *
 * ========================================================================== */

struct PhotonFpu {
    /* 64-bit register files (32-bit int/SP stored in upper half <63:32>) */
    uint64_t ra[10];         /* 0x00..0x09 (preserved across RESET) */
    uint64_t rb[10];         /* 0x10..0x19 (preserved across RESET) */
    uint64_t c;              /* 0x0A feedback register (preserved across RESET) */
    uint64_t ct;             /* 0x0B feedback register (preserved across RESET) */

    /* Control registers */
    uint32_t status;         /* 0x0C STATUS (cleared on RESET) */
    uint32_t config;         /* 0x0D CONFIG (0xFFE00020 on RESET) */
    uint32_t countx;         /* 0x0E COUNTX (cleared on RESET) */
    uint32_t county;         /* 0x0F COUNTY (cleared on RESET) */
    uint32_t vector;         /* 0x1A VECTOR 17-bit (cleared on RESET) */
    uint32_t mcaddr;         /* 0x1B MCADDR 17-bit (cleared on RESET) */
    uint32_t subadd[2];      /* 0x1C..0x1D 2-deep LIFO stack (cleared on RESET) */
    uint32_t irareg;         /* 0x1E IRAREG 17-bit (preserved across RESET) */
    uint32_t loopct;         /* 0x1F MIN-MAX/LOOPCT (cleared on RESET) */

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

    /* FPU core output feedback latches (for ALUFB / MULFB if ever used) */
    uint64_t alu_fb;
    uint64_t mul_fb;

    /* Telemetry */
    uint64_t cycle_count;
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

static inline void fpu_spad_write(uint32_t *scratchpad, uint64_t *bulk_dirty,
                                  uint32_t word_idx, uint32_t val) {
    uint32_t w = word_idx & (FT_SPAD_WORDS - 1U);
    scratchpad[w] = val;
    if (bulk_dirty != NULL) {
        uint32_t logical_page = FT_PAGE_OFF_SPAD + (w >> 10);
        bulk_dirty[logical_page >> 6] |= (UINT64_C(1) << (logical_page & 63U));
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

static uint32_t fpu_read_reg32(const PhotonFpu *fpu, uint8_t reg) {
    reg &= 31U;
    if (reg <= 9U) {
        return (uint32_t)(fpu->ra[reg] >> 32);
    }
    if (reg >= 16U && reg <= 25U) {
        return (uint32_t)(fpu->rb[reg - 16U] >> 32);
    }
    switch (reg) {
    case 10U: return (uint32_t)(fpu->c >> 32);
    case 11U: return (uint32_t)(fpu->ct >> 32);
    case 12U: return fpu->status;
    case 13U: return fpu->config;
    case 14U: return fpu->countx;
    case 15U: return fpu->county;
    case 26U: return fpu->vector & UINT32_C(0x1FFFF);
    case 27U: return fpu->mcaddr & UINT32_C(0x1FFFF);
    case 28U: return fpu->subadd[0];
    case 29U: return fpu->subadd[1];
    case 30U: return fpu->irareg & UINT32_C(0x1FFFF);
    case 31U: return fpu->loopct;
    default:  return 0U;
    }
}

static uint64_t fpu_read_reg64(const PhotonFpu *fpu, uint8_t reg) {
    reg &= 31U;
    if (reg <= 9U) {
        return fpu->ra[reg];
    }
    if (reg >= 16U && reg <= 25U) {
        return fpu->rb[reg - 16U];
    }
    if (reg == 10U) {
        return fpu->c;
    }
    if (reg == 11U) {
        return fpu->ct;
    }
    return ((uint64_t)fpu_read_reg32(fpu, reg)) << 32;
}

static void fpu_write_reg32(PhotonFpu *fpu, uint8_t reg, uint32_t val) {
    reg &= 31U;
    if (reg <= 9U) {
        uint64_t v64 = ((uint64_t)val << 32) | (fpu->ra[reg] & UINT64_C(0xFFFFFFFF));
        fpu->ra[reg] = v64;
        if ((fpu->config & FPU_CFG_ONEFILE) != 0U) {
            fpu->rb[reg] = v64;
        }
        return;
    }
    if (reg >= 16U && reg <= 25U) {
        uint8_t idx = (uint8_t)(reg - 16U);
        fpu->rb[idx] = ((uint64_t)val << 32) | (fpu->rb[idx] & UINT64_C(0xFFFFFFFF));
        return;
    }
    switch (reg) {
    case 10U: fpu->c         = ((uint64_t)val << 32) | (fpu->c & UINT64_C(0xFFFFFFFF)); break;
    case 11U: fpu->ct        = ((uint64_t)val << 32) | (fpu->ct & UINT64_C(0xFFFFFFFF)); break;
    case 12U: fpu->status    = val & UINT32_C(0xFFFFFFF0); break;
    case 13U: fpu->config    = val; break;
    case 14U: fpu->countx    = val; break;
    case 15U: fpu->county    = val; break;
    case 26U: fpu->vector    = val & UINT32_C(0x0FFFF); break; /* bit 16 always 0 */
    case 27U: fpu->mcaddr    = val & UINT32_C(0x1FFFF); break;
    case 28U: fpu->subadd[0] = val; break;
    case 29U: fpu->subadd[1] = val; break;
    case 30U: fpu->irareg    = val & UINT32_C(0x1FFFF); break;
    case 31U: fpu->loopct    = val; break;
    default:  break;
    }
}

static void fpu_write_reg64(PhotonFpu *fpu, uint8_t reg, uint64_t val) {
    reg &= 31U;
    if (reg <= 9U) {
        fpu->ra[reg] = val;
        if ((fpu->config & FPU_CFG_ONEFILE) != 0U) {
            fpu->rb[reg] = val;
        }
        return;
    }
    if (reg >= 16U && reg <= 25U) {
        fpu->rb[reg - 16U] = val;
        return;
    }
    if (reg == 10U) {
        fpu->c = val;
        return;
    }
    if (reg == 11U) {
        fpu->ct = val;
        return;
    }
    /* 32-bit control registers receive the second half written (LSH/MSH) */
    fpu_write_reg32(fpu, reg, (uint32_t)(val >> 32));
}

static void fpu_commit_pipe1(PhotonFpu *fpu) {
    if (!fpu->pipe1_valid) {
        return;
    }
    if (fpu->pipe1_rd != FPU_RD_NONE) {
        if (fpu->pipe1_is_dp) {
            fpu_write_reg64(fpu, fpu->pipe1_rd, fpu->pipe1_val);
        } else {
            fpu_write_reg32(fpu, fpu->pipe1_rd, (uint32_t)(fpu->pipe1_val >> 32));
        }
    }
    if (fpu->pipe1_wr_status) {
        fpu->status = (fpu->status & ~FPU_ST_ARITH_MASK) |
                      (fpu->pipe1_status & FPU_ST_ARITH_MASK);
    }
    fpu->pipe1_valid = false;
}

static void fpu_retire_result(PhotonFpu *fpu, uint8_t rd, uint64_t val64,
                              bool is_dp, uint32_t arith_st, bool wr_status) {
    if ((fpu->config & FPU_CFG_PIPES1) != 0U) {
        /* PIPES1 == 1: flowthrough mode — commit immediately */
        fpu_commit_pipe1(fpu);
        if (rd != FPU_RD_NONE) {
            if (is_dp) {
                fpu_write_reg64(fpu, rd, val64);
            } else {
                fpu_write_reg32(fpu, rd, (uint32_t)(val64 >> 32));
            }
        }
        if (wr_status) {
            fpu->status = (fpu->status & ~FPU_ST_ARITH_MASK) |
                          (arith_st & FPU_ST_ARITH_MASK);
        }
    } else {
        /* PIPES1 == 0: 1-stage internal pipeline register enabled.
         * Commit previous instruction's latched result now (after this
         * instruction already read its source operands), then latch ours. */
        fpu_commit_pipe1(fpu);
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
    /* Derived integer status combinations (Table 4-9 bits 14 & 13) — branchless:
     *   NXOROV (bit 14) = N (bit 31) ^ V (bit 28)
     *   VANDZB (bit 13) = V (bit 28) & !Z (bit 29) */
    st |= (((st >> 17) ^ (st >> 14)) & FPU_ST_NXOROV);
    st |= (((st >> 15) & ~(st >> 16)) & FPU_ST_VANDZB);

    /* Compute ED (bit 18) branchlessly from exception mask bits CONFIG<31:21>:
     *   mul: I<27>->cfg<31>, V<28>->cfg<30>, U<26>->cfg<29>, X<25>->cfg<28>,
     *        DIV0<24>->cfg<27>, DENORM<21>->cfg<26>
     *   alu: I<27>->cfg<25>, V<28>->cfg<24>, U<26>->cfg<23>, X<25>->cfg<22>,
     *        DENORM<21>->cfg<21> */
    uint32_t cfg = fpu->config;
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
    case 0U: { /* Round to nearest, ties to even */
        double fl = floor(x);
        double frac = x - fl;
        if (frac > 0.5) {
            return fl + 1.0;
        }
        if (frac < 0.5) {
            return fl;
        }
        double half = floor(fl * 0.5);
        return ((fl - half * 2.0) != 0.0) ? (fl + 1.0) : fl;
    }
    case 1U: return trunc(x); /* Round toward zero */
    case 2U: return ceil(x);  /* Round toward +Inf */
    case 3U: return floor(x); /* Round toward -Inf */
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

/* Read 4-bit source operand A or B according to type (0=f, 1=d, 2=i/u) */
static uint64_t fpu_read_src_a(const PhotonFpu *fpu, uint8_t ra4,
                               bool fb_sel, uint8_t fmt_kind, bool is_mul) {
    if (fb_sel) {
        return is_mul ? fpu->alu_fb : fpu->mul_fb;
    }
    ra4 &= 15U;
    if (ra4 <= 9U) {
        return fpu->ra[ra4];
    }
    if (ra4 == 10U) {
        return fpu->c;
    }
    if (ra4 == 11U) {
        return fpu->ct;
    }
    if (ra4 == 12U) {
        return 0U; /* LAD bus unconnected on Photon */
    }
    /* 13..15 = constant ONE in requested format */
    if (fmt_kind == 0U) {
        return ((uint64_t)UINT32_C(0x3F800000)) << 32; /* 1.0f */
    }
    if (fmt_kind == 1U) {
        return UINT64_C(0x3FF0000000000000); /* 1.0 */
    }
    return ((uint64_t)UINT32_C(1)) << 32; /* integer 1 */
}

static uint64_t fpu_read_src_b(const PhotonFpu *fpu, uint8_t rb4,
                               bool fb_sel, uint8_t fmt_kind, bool is_mul) {
    if (fb_sel) {
        return is_mul ? fpu->mul_fb : fpu->alu_fb;
    }
    rb4 &= 15U;
    if (rb4 <= 9U) {
        return fpu->rb[rb4];
    }
    if (rb4 == 10U) {
        return fpu->c;
    }
    if (rb4 == 11U) {
        return fpu->ct;
    }
    if (rb4 == 12U) {
        return 0U; /* LAD bus unconnected on Photon */
    }
    if (fmt_kind == 0U) {
        return ((uint64_t)UINT32_C(0x3F800000)) << 32;
    }
    if (fmt_kind == 1U) {
        return UINT64_C(0x3FF0000000000000);
    }
    return ((uint64_t)UINT32_C(1)) << 32;
}

static inline uint32_t fpu_eval_int_status(uint32_t res, bool ovf) {
    uint32_t st = (res & FPU_ST_N);
    st |= ((uint32_t)(res == 0U)) << 29; /* FPU_ST_Z */
    st |= ((uint32_t)ovf) << 28;         /* FPU_ST_V */
    return st;
}

/* ========================================================================== *
 * 5. FPU Processing Execution (Sequencer op 0000 / 0001 / 0010)              *
 * ========================================================================== */

static uint32_t fpu_exec_fpu_op(PhotonFpu *fpu, uint32_t w) {
    if (w == 0U) {
        /* nop: advance pipeline by 1 cycle */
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
    bool     fast   = (fpu->config & FPU_CFG_FAST) != 0U;
    uint32_t rnd    = fpu->config & FPU_CFG_RND_MASK;

    bool mul_a_fb = ((sel_op & 8U) == 0U);
    bool mul_b_fb = ((sel_op & 4U) == 0U);
    bool alu_a_fb = ((sel_op & 2U) == 0U);
    bool alu_b_fb = ((sel_op & 1U) == 0U);

    if (chain) {
        /* Chained mode (bit 10 = 1): parallel multiplier + ALU */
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

        fpu->mul_fb = m_res;
        fpu->alu_fb = a_res;
        fpu_retire_result(fpu, rd5, out_m ? m_res : a_res, is_dp,
                          out_m ? m_st : a_st, true);
        return is_dp ? 2U : 1U;
    }

    /* Non-chained mode (bit 10 = 0) */
    uint8_t fmt_a = (type3 >= 4U) ? 2U : (((type3 & 2U) != 0U) ? 1U : 0U);
    uint8_t fmt_b = (type3 >= 4U) ? 2U : (((type3 & 1U) != 0U) ? 1U : 0U);
    bool    is_dp = (type3 >= 1U && type3 <= 3U);
    bool    int_p = (type3 >= 4U);
    bool    uns_p = (type3 == 5U);

    switch (grp) {
    /* ---------------------------------------------------------------------- *
     * grp = 0: 2-operand ALU arithmetic, compare, and integer logic          *
     * ---------------------------------------------------------------------- */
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
                /* Logical ops: and/andnb/andna/nor/or/xor */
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
                fpu->alu_fb = ((uint64_t)res) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
                return 1U;
            }

            if (op2 == 2U) {
                /* Integer compare (ra - rb); rd is IGNORED! */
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
                if (op2 == 0U) {
                    res = ua + ub;
                    ovf = (res < ua);
                } else if (op2 == 1U) {
                    res = ua - ub;
                    ovf = (ua < ub);
                } else { /* op2 == 3: subrl (rb - ra) */
                    res = ub - ua;
                    ovf = (ub < ua);
                }
            } else {
                int64_t sa = (int64_t)(int32_t)ua;
                int64_t sb = (int64_t)(int32_t)ub;
                if (va && sa < 0) sa = -sa;
                if (vb && sb < 0) sb = -sb;
                int64_t s = 0;
                if (op2 == 0U) s = sa + sb;
                else if (op2 == 1U) s = sa - sb;
                else s = sb - sa;
                if (vy && s < 0) s = -s;
                res = (uint32_t)s;
                ovf = (s < INT32_MIN || s > INT32_MAX);
            }
            uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, ovf), false);
            fpu->alu_fb = ((uint64_t)res) << 32;
            fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            return 1U;
        }

        /* Floating-point 2-op ALU */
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
                /* FP single-precision compare; rd IGNORED */
                if (a_nan || b_nan) {
                    st |= FPU_ST_UNORD;
                } else if (fa < fb) {
                    st |= FPU_ST_N;
                } else if (fa > fb) {
                    st |= FPU_ST_GT;
                } else {
                    st |= FPU_ST_Z;
                }
                st = fpu_finalize_status(fpu, st, false);
                fpu_retire_result(fpu, FPU_RD_NONE, 0U, false, st, true);
                return 1U;
            }

            float fr = 0.0f;
            if (op2 == 0U) fr = fa + fb;
            else if (op2 == 1U) fr = fa - fb;
            else fr = fb - fa;
            if (vy) fr = fabsf(fr);

            uint32_t ur = (a_nan || b_nan) ? FPU_SNAN_F32
                                           : fpu_finalize_f32_out(fr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, false);
            fpu->alu_fb = ((uint64_t)ur) << 32;
            fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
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

            double dr = 0.0;
            if (op2 == 0U) dr = da + db;
            else if (op2 == 1U) dr = da - db;
            else dr = db - da;
            if (vy) dr = fabs(dr);

            uint64_t ur = (a_nan || b_nan) ? FPU_SNAN_F64
                                           : fpu_finalize_f64_out(dr, fast, in_inf, &st);
            st = fpu_finalize_status(fpu, st, false);
            fpu->alu_fb = ur;
            fpu_retire_result(fpu, rd5, ur, true, st, true);
            return 1U;
        }
    }

    /* ---------------------------------------------------------------------- *
     * grp = 1: 1-op ALU (pass, neg, mova, compl, shifts, conversions, wrap)  *
     * ---------------------------------------------------------------------- */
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
            /* CRITICAL: Shift count is right-aligned in SP exponent field: (rb >> 23) & 0x1F! */
            uint32_t sh = (ub >> 23) & 0x1FU;
            switch (sub4) {
            case 0U: /* pass ra */
                if (!uns_p && va) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (sa < 0) sa = -sa;
                    res = (uint32_t)sa;
                    ovf = (sa > INT32_MAX);
                } else {
                    res = ua;
                }
                break;
            case 1U: /* neg ra */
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
            case 2U: /* compl ra */
                res = ~ua;
                break;
            case 5U: /* pass rb */
                if (!uns_p && va) {
                    int64_t sb = (int64_t)(int32_t)ub;
                    if (sb < 0) sb = -sb;
                    res = (uint32_t)sb;
                    ovf = (sb > INT32_MAX);
                } else {
                    res = ub;
                }
                break;
            case 8U: /* sll */
                res = (sh == 0U) ? ua : (ua << sh);
                break;
            case 9U: /* srl */
                res = (sh == 0U) ? ua : (ua >> sh);
                break;
            case 13U: /* sra */
                if (sh == 0U) {
                    res = ua;
                } else {
                    int32_t sa = (int32_t)ua;
                    /* Portable arithmetic right shift without implementation-defined >> on negative */
                    uint32_t sign_fill = (sa < 0) ? (~UINT32_C(0) << (32U - sh)) : 0U;
                    res = (ua >> sh) | sign_fill;
                }
                break;
            default:
                res = ua;
                break;
            }
            uint32_t st = fpu_finalize_status(fpu, fpu_eval_int_status(res, ovf), false);
            fpu->alu_fb = ((uint64_t)res) << 32;
            fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            return 1U;
        }

        /* Floating-point 1-op ALU & conversions */
        uint32_t st = 0U;
        switch (sub4) {
        case 0U: /* pass ra */
        case 1U: /* neg ra */
        case 4U: /* mova ra (no status write!) */
        case 5U: /* pass rb */ {
            bool wr_st = (sub4 != 4U);
            uint64_t src_raw = (sub4 == 5U) ? b_raw : a_raw;
            if (!is_dp) {
                uint32_t u = (uint32_t)(src_raw >> 32);
                if (sub4 == 4U) {
                    /* mova: raw copy (only clears sign if va), no NaN canonicalization or status */
                    if (va) u &= UINT32_C(0x7FFFFFFF);
                    fpu->alu_fb = ((uint64_t)u) << 32;
                    fpu_retire_result(fpu, rd5, fpu->alu_fb, false, 0U, false);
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
                fpu->alu_fb = ((uint64_t)u) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, wr_st);
            } else {
                uint64_t u = src_raw;
                if (sub4 == 4U) {
                    if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                    fpu->alu_fb = u;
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
                fpu->alu_fb = u;
                fpu_retire_result(fpu, rd5, u, true, st, wr_st);
            }
            return 1U;
        }
        case 2U: { /* itof (type3=0) / itod (type3=3) */
            int32_t sa = (int32_t)(uint32_t)(fpu_read_src_a(fpu, ra4, alu_a_fb, 2U, false) >> 32);
            if (!is_dp) {
                float fr = (float)sa;
                uint32_t ur = fpu_finalize_f32_out(fr, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = ((uint64_t)ur) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            } else {
                double dr = (double)sa;
                uint64_t ur = fpu_finalize_f64_out(dr, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = ur;
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            }
            return 1U;
        }
        case 10U: { /* utof (type3=0) / utod (type3=3) */
            uint32_t ua = (uint32_t)(fpu_read_src_a(fpu, ra4, alu_a_fb, 2U, false) >> 32);
            if (!is_dp) {
                float fr = (float)ua;
                uint32_t ur = fpu_finalize_f32_out(fr, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = ((uint64_t)ur) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            } else {
                double dr = (double)ua;
                uint64_t ur = fpu_finalize_f64_out(dr, fast, false, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = ur;
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            }
            return 1U;
        }
        case 3U: { /* ftoi (type3=0) / dtoi (type3=3) */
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
                if (r > 2147483647.0) {
                    res = UINT32_C(0x7FFFFFFF);
                    ovf = true;
                } else if (r < -2147483648.0) {
                    res = UINT32_C(0x80000000);
                    ovf = true;
                } else {
                    res = (uint32_t)(int32_t)r;
                }
            }
            st |= fpu_eval_int_status(res, ovf);
            st = fpu_finalize_status(fpu, st, false);
            fpu->alu_fb = ((uint64_t)res) << 32;
            fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            return 1U;
        }
        case 7U: { /* ftou (type3=0) / dtou (type3=3) */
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
                if (r < 0.0) {
                    res = 0U;
                    ovf = true;
                } else if (r > 4294967295.0) {
                    res = UINT32_C(0xFFFFFFFF);
                    ovf = true;
                } else {
                    res = (uint32_t)r;
                }
            }
            st |= fpu_eval_int_status(res, ovf);
            st = fpu_finalize_status(fpu, st, false);
            fpu->alu_fb = ((uint64_t)res) << 32;
            fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            return 1U;
        }
        case 6U: { /* ftod (type3=0) / dtof (type3=3) */
            if (!is_dp) {
                /* ftod: SP -> DP */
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
                fpu->alu_fb = ur;
                fpu_retire_result(fpu, rd5, ur, true, st, true);
            } else {
                /* dtof: DP -> SP */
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
                fpu->alu_fb = ((uint64_t)ur) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            }
            return 1U;
        }
        case 8U:  /* wrap */
        case 12U: /* uwrapx */
        case 13U: /* uwrapi */
        case 14U: /* uwrapr */ {
            /* Pass-through (denormals flushed in fast mode) */
            if (!is_dp) {
                uint32_t u = fpu_prep_f32_in((uint32_t)(a_raw >> 32), fast, &st);
                bool in_inf = fpu_u32_is_inf(u);
                if (va) u &= UINT32_C(0x7FFFFFFF);
                u = fpu_finalize_f32_out(fpu_u32_to_f32(u), fast, in_inf, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = ((uint64_t)u) << 32;
                fpu_retire_result(fpu, rd5, fpu->alu_fb, false, st, true);
            } else {
                uint64_t u = fpu_prep_f64_in(a_raw, fast, &st);
                bool in_inf = fpu_u64_is_inf(u);
                if (va) u &= UINT64_C(0x7FFFFFFFFFFFFFFF);
                u = fpu_finalize_f64_out(fpu_u64_to_f64(u), fast, in_inf, &st);
                st = fpu_finalize_status(fpu, st, false);
                fpu->alu_fb = u;
                fpu_retire_result(fpu, rd5, u, true, st, true);
            }
            return 1U;
        }
        default:
            fpu_commit_pipe1(fpu);
            return 1U;
        }
    }

    /* ---------------------------------------------------------------------- *
     * grp = 2: Multiplier (mult)                                             *
     * ---------------------------------------------------------------------- */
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
                if (ny) {
                    res = (uint32_t)(0U - res);
                }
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
            fpu->mul_fb = ((uint64_t)res) << 32;
            fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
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
            fpu->mul_fb = ((uint64_t)ur) << 32;
            fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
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
            fpu->mul_fb = ur;
            fpu_retire_result(fpu, rd5, ur, true, st, true);
            return 2U;
        }
    }

    /* ---------------------------------------------------------------------- *
     * grp = 3: Multi-cycle Multiplier (div / sqrt)                           *
     * ---------------------------------------------------------------------- */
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
            if (sqrt_p) {
                /* CT is used as temporary holding register per Section 4.5.2 */
                fpu->ct = 0U;
                if (!uns_p) {
                    int64_t sa = (int64_t)(int32_t)ua;
                    if (va && sa < 0) sa = -sa;
                    if (sa < 0) {
                        st |= FPU_ST_I;
                        res = 0U;
                    } else {
                        res = (uint32_t)floor(sqrt((double)sa));
                    }
                } else {
                    res = (uint32_t)floor(sqrt((double)ua));
                }
                if (ny) res = (uint32_t)(0U - res);
                st |= fpu_eval_int_status(res, false);
                st = fpu_finalize_status(fpu, st, true);
                fpu->mul_fb = ((uint64_t)res) << 32;
                fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
                return 20U;
            } else {
                fpu->ct = 0U;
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
                fpu->mul_fb = ((uint64_t)res) << 32;
                fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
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
                fpu->mul_fb = ((uint64_t)ur) << 32;
                fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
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
                        if (!a_inf) {
                            st |= FPU_ST_DIV0;
                        }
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
                fpu->mul_fb = ((uint64_t)ur) << 32;
                fpu_retire_result(fpu, rd5, fpu->mul_fb, false, st, true);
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
                fpu->mul_fb = ur;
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
                        if (!a_inf) {
                            st |= FPU_ST_DIV0;
                        }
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
                fpu->mul_fb = ur;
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
 * 6. Stack Helpers (SUBADD0 / SUBADD1 2-Deep LIFO, Section 4.5.6)            *
 * ========================================================================== */

static void fpu_stack_push(PhotonFpu *fpu, uint32_t ret_addr) {
    uint32_t entry = (ret_addr & UINT32_C(0x1FFFF)) | UINT32_C(0x80000000);
    if ((fpu->subadd[0] & UINT32_C(0x80000000)) != 0U) {
        fpu->subadd[0] &= ~UINT32_C(0x80000000);
        fpu->subadd[1] = entry;
    } else {
        fpu->subadd[1] &= ~UINT32_C(0x80000000);
        fpu->subadd[0] = entry;
    }
}

static uint16_t fpu_stack_pop(PhotonFpu *fpu) {
    if ((fpu->subadd[1] & UINT32_C(0x80000000)) != 0U) {
        uint16_t ret = (uint16_t)(fpu->subadd[1] & 0xFFFFU);
        fpu->subadd[1] &= ~UINT32_C(0x80000000);
        fpu->subadd[0] |= UINT32_C(0x80000000);
        return ret;
    }
    uint16_t ret = (uint16_t)(fpu->subadd[0] & 0xFFFFU);
    fpu->subadd[0] &= ~UINT32_C(0x80000000);
    return ret;
}

/* ========================================================================== *
 * 7. Public Core Interface (Declared in emu/src/ft_internal.h)               *
 * ========================================================================== */

PhotonFpu *ft_fpu_create(void) {
    PhotonFpu *fpu = (PhotonFpu *)calloc(1U, sizeof(PhotonFpu));
    if (fpu == NULL) {
        return NULL;
    }
    ft_fpu_reset(fpu, true);
    return fpu;
}

void ft_fpu_destroy(PhotonFpu *fpu) {
    free(fpu);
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
         * and PRESERVES RA0..RA9, RB0..RB9, C, CT, and IRAREG! */
        fpu->pc              = 0U;
        fpu->status          = 0U;
        fpu->config          = FPU_CONFIG_RESET;
        fpu->countx          = 0U;
        fpu->county          = 0U;
        fpu->vector          = 0U;
        fpu->mcaddr          = 0U;
        fpu->subadd[0]       = 0U;
        fpu->subadd[1]       = 0U;
        fpu->loopct          = 0U;
        fpu->saved_imask     = 0U;
        fpu->coint_low       = false;
        fpu->cordy_low       = false;
        fpu->pipe1_valid     = false;
        fpu->pipe1_is_dp     = false;
        fpu->pipe1_wr_status = false;
        fpu->pipe1_rd        = FPU_RD_NONE;
        fpu->pipe1_val       = 0U;
        fpu->pipe1_status    = 0U;
        fpu->alu_fb          = 0U;
        fpu->mul_fb          = 0U;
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
    if (out_cr      != NULL) *out_cr      = fpu->config;
    if (out_st      != NULL) *out_st      = fpu->status;
}

void ft_fpu_step(PhotonFpu *fpu, uint32_t *scratchpad,
                 uint64_t *bulk_dirty, uint32_t cycles) {
    if (fpu == NULL || scratchpad == NULL || fpu->reset_asserted || cycles == 0U) {
        return;
    }

    uint32_t spent = 0U;
    while (spent < cycles) {
        uint16_t cur_pc = fpu->pc;
        uint32_t w      = fpu_spad_read(scratchpad, cur_pc);
        uint32_t hi4    = (w >> 28) & 0x0FU;
        uint32_t cost   = 1U;
        uint16_t next_pc = (uint16_t)(cur_pc + 1U);

        switch (hi4) {
        case 0U:
        case 1U:
        case 2U:
            cost = fpu_exec_fpu_op(fpu, w);
            break;

        case 3U: /* MASK / RTS / RTI */
            fpu_commit_pipe1(fpu);
            if (w == UINT32_C(0x38000000)) {
                next_pc = fpu_stack_pop(fpu);
            } else if (w == UINT32_C(0x3C000000)) {
                next_pc = (uint16_t)(fpu->irareg & 0xFFFFU);
            } else if (((w >> 27) & 1U) == 0U) {
                /* MASK prog_mask (p. 8-37) */
                if (((w >> 26) & 1U) != 0U) { /* E: restore interrupt mask */
                    fpu->status &= ~(FPU_ST_INTENHW | FPU_ST_INTENED | FPU_ST_INTENSW | FPU_ST_HINT);
                    if ((fpu->saved_imask & 1U) != 0U) fpu->status |= FPU_ST_INTENHW;
                    if ((fpu->saved_imask & 2U) != 0U) fpu->status |= FPU_ST_INTENED;
                    if ((fpu->saved_imask & 4U) != 0U) fpu->status |= FPU_ST_INTENSW;
                }
                if (((w >> 25) & 1U) != 0U) { /* D: save & disable interrupts */
                    fpu->saved_imask = (uint8_t)(
                        (((fpu->status & FPU_ST_INTENHW) != 0U) ? 1U : 0U) |
                        (((fpu->status & FPU_ST_INTENED) != 0U) ? 2U : 0U) |
                        (((fpu->status & FPU_ST_INTENSW) != 0U) ? 4U : 0U));
                    fpu->status &= ~(FPU_ST_INTENHW | FPU_ST_INTENED | FPU_ST_INTENSW);
                }
                if ((fpu->config & FPU_CFG_LADCFG) == 0U) {
                    if (((w >> 24) & 1U) != 0U) fpu->coint_low = false; /* S: /COINT HIGH */
                    if (((w >> 23) & 1U) != 0U) fpu->coint_low = true;  /* C: /COINT LOW  */
                }
                if (((w >> 22) & 1U) != 0U) fpu->cordy_low = false; /* H: /CORDY HIGH */
                if (((w >> 21) & 1U) != 0U) fpu->cordy_low = true;  /* L: /CORDY LOW  */
                if (((w >> 20) & 1U) != 0U) fpu->status |= FPU_ST_INTFLG;
                if (((w >> 19) & 1U) != 0U) fpu->status |= FPU_ST_INTENHW;
                if (((w >> 18) & 1U) != 0U) fpu->status &= ~FPU_ST_INTENHW;
                if (((w >> 17) & 1U) != 0U) fpu->status |= FPU_ST_INTENSW;
                if (((w >> 16) & 1U) != 0U) fpu->status &= ~FPU_ST_INTENSW;
                if (((w >> 15) & 1U) != 0U) fpu->status |= FPU_ST_INTENED;
                if (((w >> 14) & 1U) != 0U) fpu->status &= ~FPU_ST_INTENED;
            }
            break;

        case 4U: /* LD indirect via MCADDR (post-increment) */
        case 6U: /* LD direct from MSD */ {
            fpu_commit_pipe1(fpu);
            bool     dir_p = (hi4 == 6U);
            bool     is_dp = (((w >> 26) & 3U) == 3U);
            uint32_t cnt   = (w >> 21) & 0x1FU;
            if (cnt == 0U) cnt = 256U;
            uint8_t  reg   = (uint8_t)((w >> 16) & 0x1FU);
            uint32_t addr  = dir_p ? (w & 0xFFFFU) : (fpu->mcaddr & 0xFFFFU);
            bool     lsh_first = (fpu->config & FPU_CFG_LOAD) != 0U;

            for (uint32_t i = 0U; i < cnt; i++) {
                if (is_dp) {
                    uint32_t w0 = fpu_spad_read(scratchpad, addr);
                    uint32_t w1 = fpu_spad_read(scratchpad, addr + 1U);
                    uint64_t v64 = lsh_first
                                       ? (((uint64_t)w1 << 32) | (uint64_t)w0)
                                       : (((uint64_t)w0 << 32) | (uint64_t)w1);
                    fpu_write_reg64(fpu, reg, v64);
                    addr = (addr + 2U) & 0xFFFFU;
                    if (!dir_p) {
                        fpu->mcaddr = (fpu->mcaddr + 2U) & UINT32_C(0x1FFFF);
                    }
                } else {
                    uint32_t v32 = fpu_spad_read(scratchpad, addr);
                    fpu_write_reg32(fpu, reg, v32);
                    addr = (addr + 1U) & 0xFFFFU;
                    if (!dir_p) {
                        fpu->mcaddr = (fpu->mcaddr + 1U) & UINT32_C(0x1FFFF);
                    }
                }
                reg = fpu_next_move_reg(reg);
            }
            cost = (is_dp ? (2U * cnt) : cnt) + 1U;
            break;
        }

        case 5U: /* ST indirect via MCADDR (post-increment) */
        case 7U: /* ST direct to MSD */ {
            fpu_commit_pipe1(fpu);
            bool     dir_p = (hi4 == 7U);
            bool     is_dp = (((w >> 26) & 3U) == 3U);
            uint32_t cnt   = (w >> 21) & 0x1FU;
            if (cnt == 0U) cnt = 256U;
            uint8_t  reg   = (uint8_t)((w >> 16) & 0x1FU);
            uint32_t addr  = dir_p ? (w & 0xFFFFU) : (fpu->mcaddr & 0xFFFFU);
            bool     lsh_first = (fpu->config & FPU_CFG_LOAD) != 0U;

            for (uint32_t i = 0U; i < cnt; i++) {
                if (is_dp) {
                    uint64_t v64 = fpu_read_reg64(fpu, reg);
                    uint32_t msh = (uint32_t)(v64 >> 32);
                    uint32_t lsh = (uint32_t)(v64 & UINT32_C(0xFFFFFFFF));
                    fpu_spad_write(scratchpad, bulk_dirty, addr,      lsh_first ? lsh : msh);
                    fpu_spad_write(scratchpad, bulk_dirty, addr + 1U, lsh_first ? msh : lsh);
                    addr = (addr + 2U) & 0xFFFFU;
                    if (!dir_p) {
                        fpu->mcaddr = (fpu->mcaddr + 2U) & UINT32_C(0x1FFFF);
                    }
                } else {
                    /* NOTE: reads reg BEFORE incrementing MCADDR (critical for st MCADDR, MCADDR!) */
                    uint32_t v32 = fpu_read_reg32(fpu, reg);
                    fpu_spad_write(scratchpad, bulk_dirty, addr, v32);
                    addr = (addr + 1U) & 0xFFFFU;
                    if (!dir_p) {
                        fpu->mcaddr = (fpu->mcaddr + 1U) & UINT32_C(0x1FFFF);
                    }
                }
                reg = fpu_next_move_reg(reg);
            }
            cost = (is_dp ? (2U * cnt) : cnt) + 1U;
            break;
        }

        case 8U: /* CJMP */
        case 9U: /* CJSR */ {
            fpu_commit_pipe1(fpu);
            bool     call_p = (hi4 == 9U);
            bool     a_bit  = ((w >> 27) & 1U) != 0U;
            bool     n_bit  = ((w >> 26) & 1U) != 0U;
            bool     g_bit  = ((w >> 25) & 1U) != 0U;
            bool     z_bit  = ((w >> 24) & 1U) != 0U;
            bool     v_bit  = ((w >> 23) & 1U) != 0U;
            bool     e_bit  = ((w >> 22) & 1U) != 0U;
            bool     c_bit  = ((w >> 21) & 1U) != 0U;
            bool     p_bit  = ((w >> 20) & 1U) != 0U;
            bool     d_bit  = ((w >> 19) & 1U) != 0U;
            bool     m_bit  = ((w >> 17) & 1U) != 0U;
            uint16_t addr16 = (uint16_t)(w & 0xFFFFU);

            bool taken = false;
            if (a_bit) {
                taken = true;
            } else if (c_bit) {
                /* External CC pin (not connected on Photon -> 0) */
                taken = (false != p_bit);
            } else if (d_bit) {
                uint32_t lct = (fpu->loopct - 1U) & 0xFFFFU;
                fpu->loopct = (fpu->loopct & UINT32_C(0xFFFF0000)) | lct;
                bool nz = (lct != 0U);
                taken = (nz != p_bit);
            } else {
                uint32_t st = fpu->status;
                if (n_bit && (((st & FPU_ST_N)  != 0U) != p_bit)) taken = true;
                if (g_bit && (((st & FPU_ST_GT) != 0U) != p_bit)) taken = true;
                if (z_bit && (((st & FPU_ST_Z)  != 0U) != p_bit)) taken = true;
                if (v_bit && (((st & FPU_ST_V)  != 0U) != p_bit)) taken = true;
                if (e_bit && (((st & FPU_ST_ED) != 0U) != p_bit)) taken = true;
            }

            if (taken) {
                if (call_p) {
                    fpu_stack_push(fpu, (uint32_t)(uint16_t)(cur_pc + 1U));
                }
                next_pc = m_bit ? (uint16_t)(fpu->mcaddr & 0xFFFFU) : addr16;

                /* Detect tight idle spin loops so stepping doesn't burn host CPU:
                 *  (1) 1-word unconditional self-loop: `br cur_pc` (CHECK-FOR-FPU)
                 *  (2) 2-word post-COINT loop: `mask C; br cur_pc-1` (all diagnostics/Fpu-Routine) */
                if (!call_p && a_bit && !m_bit) {
                    if (next_pc == cur_pc) {
                        uint32_t rem = cycles - spent;
                        fpu->pc = next_pc;
                        fpu->cycle_count += (uint64_t)rem;
                        return;
                    }
                    if (next_pc == (uint16_t)(cur_pc - 1U) &&
                        fpu->coint_low &&
                        fpu_spad_read(scratchpad, next_pc) == UINT32_C(0x30800000)) {
                        uint32_t rem = cycles - spent;
                        fpu->pc = next_pc;
                        fpu->cycle_count += (uint64_t)rem;
                        return;
                    }
                }
            }
            break;
        }

        case 10U: /* LDLCT / LDMCADDR */
            fpu_commit_pipe1(fpu);
            if (((w >> 25) & 1U) != 0U) {
                fpu->mcaddr = w & UINT32_C(0x1FFFF);
            } else {
                fpu->loopct = (fpu->loopct & UINT32_C(0xFFFF0000)) | (w & 0xFFFFU);
            }
            break;

        case 11U: /* MOVRR */ {
            fpu_commit_pipe1(fpu);
            bool     is_dp = (((w >> 26) & 3U) == 3U);
            uint32_t cnt   = (w >> 21) & 0x1FU;
            if (cnt == 0U) cnt = 256U;
            uint8_t  src   = (uint8_t)((w >> 16) & 0x1FU);
            uint8_t  dst   = (uint8_t)(w & 0x1FU);
            for (uint32_t i = 0U; i < cnt; i++) {
                if (is_dp) {
                    fpu_write_reg64(fpu, dst, fpu_read_reg64(fpu, src));
                } else {
                    fpu_write_reg32(fpu, dst, fpu_read_reg32(fpu, src));
                }
                src = fpu_next_move_reg(src);
                dst = fpu_next_move_reg(dst);
            }
            cost = (is_dp ? (2U * cnt) : cnt) + 1U;
            break;
        }

        case 12U: /* MOVLM (LAD -> MSD, LAD unconnected on Photon) */
        case 13U: /* MOVML (MSD -> LAD, LAD unconnected on Photon) */
        case 14U: /* LD from LAD (unconnected on Photon) */
        case 15U: /* ST to LAD (unconnected on Photon) */
            fpu_commit_pipe1(fpu);
            break;

        default:
            break;
        }

        fpu->pc = next_pc;
        spent += cost;
        fpu->cycle_count += (uint64_t)cost;
    }
}

/* ========================================================================== *
 * 8. Deterministic Little-Endian TLV Codec ("FPU0" Critical Sub-Chunk)       *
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
    for (uint32_t i = 0U; i < 10U; i++) fpu_emit_u64(&p, fpu->ra[i]);
    for (uint32_t i = 0U; i < 10U; i++) fpu_emit_u64(&p, fpu->rb[i]);
    fpu_emit_u64(&p, fpu->c);
    fpu_emit_u64(&p, fpu->ct);

    /* Control registers: 10 * 4 = 40 B (running total 224 B) */
    fpu_emit_u32(&p, fpu->status);
    fpu_emit_u32(&p, fpu->config);
    fpu_emit_u32(&p, fpu->countx);
    fpu_emit_u32(&p, fpu->county);
    fpu_emit_u32(&p, fpu->vector);
    fpu_emit_u32(&p, fpu->mcaddr);
    fpu_emit_u32(&p, fpu->subadd[0]);
    fpu_emit_u32(&p, fpu->subadd[1]);
    fpu_emit_u32(&p, fpu->irareg);
    fpu_emit_u32(&p, fpu->loopct);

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
    fpu_emit_u64(&p, fpu->alu_fb);                                /* +8  = 256 */
    fpu_emit_u64(&p, fpu->mul_fb);                                /* +8  = 264 */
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

    for (uint32_t i = 0U; i < 10U; i++) fpu->ra[i] = fpu_take_u64(&p);
    for (uint32_t i = 0U; i < 10U; i++) fpu->rb[i] = fpu_take_u64(&p);
    fpu->c  = fpu_take_u64(&p);
    fpu->ct = fpu_take_u64(&p);

    fpu->status    = fpu_take_u32(&p) & UINT32_C(0xFFFFFFF0);
    fpu->config    = fpu_take_u32(&p);
    fpu->countx    = fpu_take_u32(&p);
    fpu->county    = fpu_take_u32(&p);
    fpu->vector    = fpu_take_u32(&p) & UINT32_C(0x0FFFF);
    fpu->mcaddr    = fpu_take_u32(&p) & UINT32_C(0x1FFFF);
    fpu->subadd[0] = fpu_take_u32(&p);
    fpu->subadd[1] = fpu_take_u32(&p);
    fpu->irareg    = fpu_take_u32(&p) & UINT32_C(0x1FFFF);
    fpu->loopct    = fpu_take_u32(&p);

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
    fpu->alu_fb          = fpu_take_u64(&p);
    fpu->mul_fb          = fpu_take_u64(&p);
    fpu->cycle_count     = fpu_take_u64(&p);
    (void)fpu_take_u64(&p); /* reserved */
    (void)fpu_take_u32(&p); /* reserved */

    return IVORY_OK;
}
