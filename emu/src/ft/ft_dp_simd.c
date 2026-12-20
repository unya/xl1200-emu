/*
 * SPDX-License-Identifier: MIT
 *
 * ft_dp_simd.c — Isolated x86-64-v3 (AVX2) & ARMv8.0-A AdvSIMD (NEON) Drawing
 *                Processor & Planar VRAM SIMD Leaf Translation Unit +
 *                Portable ISO C11 Fallbacks
 *
 * On x86-64, compiled as an isolated leaf TU with $(V3_TU_FLAGS) (-mavx2 -mbmi
 * -mbmi2 -mlzcnt -mpopcnt -mmovbe) and -fno-lto under ISA_MODE=runtime so
 * AVX/VEX/BMI instructions NEVER leak into baseline FrameThrower TUs.
 * On AArch64 (Android, ARM64 Linux, Apple Silicon), uses mandatory ARMv8.0-A
 * AdvSIMD (NEON) intrinsics (<arm_neon.h>) with 4x-unrolled scalar RAMDAC LUT
 * lookups (zero gather, zero SVE/ARMv8.2+ instructions).
 *
 * Pure ISO C11: ZERO OS/POSIX/Win32/SDL headers; ZERO writable .data/.bss.
 */

#include "ft_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && defined(__AVX2__) && !defined(IVORY_FORCE_PORTABLE)
#define FT_HAVE_AVX2_TU 1
#define FT_HAVE_NEON_TU 0
#include <cpuid.h>
#include <immintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define FT_BASELINE_X64 \
    __attribute__((target("arch=x86-64,no-bmi,no-bmi2,no-avx,no-avx2,no-lzcnt,no-popcnt,no-movbe")))
#else
#define FT_BASELINE_X64
#endif
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
#define FT_HAVE_AVX2_TU 0
#define FT_HAVE_NEON_TU 1
#define FT_BASELINE_X64
#include <arm_neon.h>
#else
#define FT_HAVE_AVX2_TU 0
#define FT_HAVE_NEON_TU 0
#define FT_BASELINE_X64
#endif

/* ========================================================================== *
 * 1. Baseline-Safe Runtime SIMD Capability Probe (AVX2 / ARMv8.0-A NEON)     *
 * ========================================================================== */

#if FT_HAVE_AVX2_TU
FT_BASELINE_X64 bool ft_dp_detect_avx2(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
        return false;
    }
    const char *ft_simd = getenv("XL1200_FT_SIMD");
    if (ft_simd != NULL && strcmp(ft_simd, "0") == 0) {
        return false;
    }

    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    unsigned int max_leaf = __get_cpuid_max(0U, NULL);
    if (max_leaf < 7U) {
        return false;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }

    /* Leaf 1 ECX: SSE3(0), SSSE3(9), FMA(12), CX16(13), SSE4.1(19), SSE4.2(20),
     * MOVBE(22), POPCNT(23), XSAVE(26), OSXSAVE(27), AVX(28), F16C(29) */
    const uint32_t req_l1_ecx = (1U << 0)  | (1U << 9)  | (1U << 12) | (1U << 13) |
                                (1U << 19) | (1U << 20) | (1U << 22) | (1U << 23) |
                                (1U << 26) | (1U << 27) | (1U << 28) | (1U << 29);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return false;
    }

    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    /* Verify OS saves XMM (bit 1) and YMM (bit 2) register state */
    if ((xcr0_lo & UINT32_C(0x06)) != UINT32_C(0x06)) {
        return false;
    }

    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* Leaf 7.0 EBX: BMI1(3), AVX2(5), BMI2(8) */
    const uint32_t req_l7_ebx = (1U << 3) | (1U << 5) | (1U << 8);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return false;
    }

    unsigned int max_ext = __get_cpuid_max(0x80000000U, NULL);
    if (max_ext < 0x80000001U) {
        return false;
    }
    if (!__get_cpuid(0x80000001U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }
    /* Extended leaf 0x80000001 ECX: LAHF/SAHF(0), ABM/LZCNT(5) */
    const uint32_t req_ext_ecx = (1U << 0) | (1U << 5);
    return (ecx & req_ext_ecx) == req_ext_ecx;
}
#elif FT_HAVE_NEON_TU
bool ft_dp_detect_avx2(void) {
    /* AdvSIMD (NEON) is architectural on all ARMv8.0-A CPUs (Android, Linux, Apple Silicon).
     * Honor IVORY_ACCEL=portable and XL1200_FT_SIMD=0 for bit-exact differential testing. */
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
        return false;
    }
    const char *ft_simd = getenv("XL1200_FT_SIMD");
    if (ft_simd != NULL && strcmp(ft_simd, "0") == 0) {
        return false;
    }
    return true;
}
#else
bool ft_dp_detect_avx2(void) {
    return false;
}
#endif

/* ========================================================================== *
 * 2. Baseline ISO C11 Scalar Helpers (Zero AVX/VEX/BMI Instructions)         *
 * ========================================================================== */

static FT_BASELINE_X64 inline uint64_t ft_simd_le64_read(const uint8_t *p) {
    uint32_t lo = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                  ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    uint32_t hi = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
                  ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static FT_BASELINE_X64 inline void ft_simd_le64_write(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
    p[4] = (uint8_t)((v >> 32) & 0xFFU);
    p[5] = (uint8_t)((v >> 40) & 0xFFU);
    p[6] = (uint8_t)((v >> 48) & 0xFFU);
    p[7] = (uint8_t)((v >> 56) & 0xFFU);
}

static FT_BASELINE_X64 inline uint64_t ft_simd_transpose8x8_u64(uint64_t x) {
    uint64_t t;
    t = (x ^ (x >> 7)) & UINT64_C(0x00AA00AA00AA00AA);
    x = x ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & UINT64_C(0x0000CCCC0000CCCC);
    x = x ^ t ^ (t << 14);
    t = (x ^ (x >> 28)) & UINT64_C(0x00000000F0F0F0F0);
    x = x ^ t ^ (t << 28);
    return x;
}

/* ========================================================================== *
 * 3. 8-Plane 3-Arg DP Boolean ALU + Mask Merge (Scalar & AVX2)               *
 * ========================================================================== */

FT_BASELINE_X64 void ft_dp_alu_merge_8planes_scalar(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all) {
    uint32_t c0 = (alu8 & 0x01U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c1 = (alu8 & 0x02U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c2 = (alu8 & 0x04U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c3 = (alu8 & 0x08U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c4 = (alu8 & 0x10U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c5 = (alu8 & 0x20U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c6 = (alu8 & 0x40U) ? UINT32_C(0xFFFFFFFF) : 0U;
    uint32_t c7 = (alu8 & 0x80U) ? UINT32_C(0xFFFFFFFF) : 0U;

    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        uint32_t s = src_planes[d];
        uint32_t dv = dst_operand[d];
        uint32_t m = msk_planes[d];
        uint32_t out;

        switch (alu8) {
        case 0x55U: out = s; break;
        case 0x33U: out = dv; break;
        case 0x00U: out = 0U; break;
        case 0xFFU: out = UINT32_C(0xFFFFFFFF); break;
        case 0x66U: out = s ^ dv; break;
        case 0x77U: out = s | dv; break;
        case 0x11U: out = s & dv; break;
        case 0xAAU: out = ~s; break;
        case 0x53U: out = (dv & m) | (s & ~m); break;
        case 0x35U: out = (s & m) | (dv & ~m); break;
        default: {
            uint32_t t0 = s & dv;
            uint32_t t1 = (~s) & dv;
            uint32_t t2 = s & (~dv);
            uint32_t t3 = (~s) & (~dv);
            uint32_t m1 = (t0 & c0) | (t1 & c1) | (t2 & c2) | (t3 & c3);
            uint32_t m0 = (t0 & c4) | (t1 & c5) | (t2 & c6) | (t3 & c7);
            out = (m1 & m) | (m0 & (~m));
            break;
        }
        }

        if (overwrite_all) {
            dst_vram[d] = out;
        } else {
            uint32_t wmask = pix_mask & plane_pix_mask[d];
            dst_vram[d] = (dst_vram[d] & ~wmask) | (out & wmask);
        }
    }
}

#if FT_HAVE_AVX2_TU
void ft_dp_alu_merge_8planes_avx2(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all) {
    __m256i vout;
    switch (alu8) {
    case 0x55U:
        vout = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        break;
    case 0x33U:
        vout = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        break;
    case 0x00U:
        vout = _mm256_setzero_si256();
        break;
    case 0xFFU:
        vout = _mm256_set1_epi32(-1);
        break;
    case 0x66U: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        vout = _mm256_xor_si256(vs, vd);
        break;
    }
    case 0x77U: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        vout = _mm256_or_si256(vs, vd);
        break;
    }
    case 0x11U: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        vout = _mm256_and_si256(vs, vd);
        break;
    }
    case 0xAAU: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        vout = _mm256_xor_si256(vs, _mm256_set1_epi32(-1));
        break;
    }
    case 0x53U: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        __m256i vm = _mm256_loadu_si256((const __m256i *)(const void *)msk_planes);
        vout = _mm256_or_si256(_mm256_and_si256(vd, vm), _mm256_andnot_si256(vm, vs));
        break;
    }
    case 0x35U: {
        __m256i vs = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        __m256i vm = _mm256_loadu_si256((const __m256i *)(const void *)msk_planes);
        vout = _mm256_or_si256(_mm256_and_si256(vs, vm), _mm256_andnot_si256(vm, vd));
        break;
    }
    default: {
        /* Branchless 4-minterm SIMD evaluation for arbitrary 3-arg alu8 */
        __m256i vs   = _mm256_loadu_si256((const __m256i *)(const void *)src_planes);
        __m256i vd   = _mm256_loadu_si256((const __m256i *)(const void *)dst_operand);
        __m256i vm   = _mm256_loadu_si256((const __m256i *)(const void *)msk_planes);
        __m256i ones = _mm256_set1_epi32(-1);
        __m256i t0   = _mm256_and_si256(vs, vd);
        __m256i t1   = _mm256_andnot_si256(vs, vd);
        __m256i t2   = _mm256_andnot_si256(vd, vs);
        __m256i t3   = _mm256_andnot_si256(_mm256_or_si256(vs, vd), ones);

        __m256i m1 = _mm256_or_si256(
            _mm256_or_si256(
                _mm256_and_si256(t0, _mm256_set1_epi32(-(int32_t)((alu8 >> 0) & 1U))),
                _mm256_and_si256(t1, _mm256_set1_epi32(-(int32_t)((alu8 >> 1) & 1U)))),
            _mm256_or_si256(
                _mm256_and_si256(t2, _mm256_set1_epi32(-(int32_t)((alu8 >> 2) & 1U))),
                _mm256_and_si256(t3, _mm256_set1_epi32(-(int32_t)((alu8 >> 3) & 1U)))));

        if ((alu8 & 0x0FU) == ((alu8 >> 4) & 0x0FU)) {
            vout = m1;
        } else {
            __m256i m0 = _mm256_or_si256(
                _mm256_or_si256(
                    _mm256_and_si256(t0, _mm256_set1_epi32(-(int32_t)((alu8 >> 4) & 1U))),
                    _mm256_and_si256(t1, _mm256_set1_epi32(-(int32_t)((alu8 >> 5) & 1U)))),
                _mm256_or_si256(
                    _mm256_and_si256(t2, _mm256_set1_epi32(-(int32_t)((alu8 >> 6) & 1U))),
                    _mm256_and_si256(t3, _mm256_set1_epi32(-(int32_t)((alu8 >> 7) & 1U)))));
            vout = _mm256_or_si256(_mm256_and_si256(m1, vm), _mm256_andnot_si256(vm, m0));
        }
        break;
    }
    }

    if (overwrite_all) {
        _mm256_storeu_si256((__m256i *)(void *)dst_vram, vout);
    } else {
        __m256i vpm   = _mm256_set1_epi32((int32_t)pix_mask);
        __m256i vplm  = _mm256_loadu_si256((const __m256i *)(const void *)plane_pix_mask);
        __m256i vw    = _mm256_and_si256(vpm, vplm);
        __m256i vold  = _mm256_loadu_si256((const __m256i *)(const void *)dst_vram);
        __m256i vnew  = _mm256_or_si256(_mm256_andnot_si256(vw, vold),
                                        _mm256_and_si256(vout, vw));
        _mm256_storeu_si256((__m256i *)(void *)dst_vram, vnew);
    }
}
#elif FT_HAVE_NEON_TU
static inline uint32x4_t ft_neon_alu4_u32x4(uint32x4_t vs, uint32x4_t vd, uint32x4_t vm,
                                            uint8_t alu8) {
    switch (alu8) {
    case 0x55U: return vs;
    case 0x33U: return vd;
    case 0x00U: return vdupq_n_u32(0U);
    case 0xFFU: return vdupq_n_u32(UINT32_C(0xFFFFFFFF));
    case 0x66U: return veorq_u32(vs, vd);
    case 0x77U: return vorrq_u32(vs, vd);
    case 0x11U: return vandq_u32(vs, vd);
    case 0xAAU: return vmvnq_u32(vs);
    case 0x53U: return vbslq_u32(vm, vd, vs);
    case 0x35U: return vbslq_u32(vm, vs, vd);
    default: {
        uint32x4_t t0 = vandq_u32(vs, vd);
        uint32x4_t t1 = vbicq_u32(vd, vs);
        uint32x4_t t2 = vbicq_u32(vs, vd);
        uint32x4_t t3 = vmvnq_u32(vorrq_u32(vs, vd));

        uint32x4_t m1 = vorrq_u32(
            vorrq_u32(
                vandq_u32(t0, vdupq_n_u32((alu8 & 0x01U) ? UINT32_C(0xFFFFFFFF) : 0U)),
                vandq_u32(t1, vdupq_n_u32((alu8 & 0x02U) ? UINT32_C(0xFFFFFFFF) : 0U))),
            vorrq_u32(
                vandq_u32(t2, vdupq_n_u32((alu8 & 0x04U) ? UINT32_C(0xFFFFFFFF) : 0U)),
                vandq_u32(t3, vdupq_n_u32((alu8 & 0x08U) ? UINT32_C(0xFFFFFFFF) : 0U))));

        if ((alu8 & 0x0FU) == ((alu8 >> 4) & 0x0FU)) {
            return m1;
        }
        uint32x4_t m0 = vorrq_u32(
            vorrq_u32(
                vandq_u32(t0, vdupq_n_u32((alu8 & 0x10U) ? UINT32_C(0xFFFFFFFF) : 0U)),
                vandq_u32(t1, vdupq_n_u32((alu8 & 0x20U) ? UINT32_C(0xFFFFFFFF) : 0U))),
            vorrq_u32(
                vandq_u32(t2, vdupq_n_u32((alu8 & 0x40U) ? UINT32_C(0xFFFFFFFF) : 0U)),
                vandq_u32(t3, vdupq_n_u32((alu8 & 0x80U) ? UINT32_C(0xFFFFFFFF) : 0U))));
        return vbslq_u32(vm, m1, m0);
    }
    }
}

static void ft_dp_alu_merge_8planes_neon(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all) {
    uint32x4_t vs0 = vld1q_u32(src_planes + 0U);
    uint32x4_t vs1 = vld1q_u32(src_planes + 4U);
    uint32x4_t vd0 = vld1q_u32(dst_operand + 0U);
    uint32x4_t vd1 = vld1q_u32(dst_operand + 4U);
    uint32x4_t vm0 = vld1q_u32(msk_planes + 0U);
    uint32x4_t vm1 = vld1q_u32(msk_planes + 4U);

    uint32x4_t vout0 = ft_neon_alu4_u32x4(vs0, vd0, vm0, alu8);
    uint32x4_t vout1 = ft_neon_alu4_u32x4(vs1, vd1, vm1, alu8);

    if (overwrite_all) {
        vst1q_u32(dst_vram + 0U, vout0);
        vst1q_u32(dst_vram + 4U, vout1);
    } else {
        uint32x4_t vpm   = vdupq_n_u32(pix_mask);
        uint32x4_t vw0   = vandq_u32(vpm, vld1q_u32(plane_pix_mask + 0U));
        uint32x4_t vw1   = vandq_u32(vpm, vld1q_u32(plane_pix_mask + 4U));
        uint32x4_t vold0 = vld1q_u32(dst_vram + 0U);
        uint32x4_t vold1 = vld1q_u32(dst_vram + 4U);
        vst1q_u32(dst_vram + 0U, vbslq_u32(vw0, vout0, vold0));
        vst1q_u32(dst_vram + 4U, vbslq_u32(vw1, vout1, vold1));
    }
}

void ft_dp_alu_merge_8planes_avx2(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all) {
    ft_dp_alu_merge_8planes_neon(dst_vram, src_planes, dst_operand, msk_planes,
                                 plane_pix_mask, pix_mask, alu8, overwrite_all);
}
#else
void ft_dp_alu_merge_8planes_avx2(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all) {
    ft_dp_alu_merge_8planes_scalar(dst_vram, src_planes, dst_operand, msk_planes,
                                   plane_pix_mask, pix_mask, alu8, overwrite_all);
}
#endif

FT_BASELINE_X64 void ft_dp_alu_merge_8planes(
    uint32_t dst_vram[FT_DP_PER_BOARD],
    const uint32_t src_planes[FT_DP_PER_BOARD],
    const uint32_t dst_operand[FT_DP_PER_BOARD],
    const uint32_t msk_planes[FT_DP_PER_BOARD],
    const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
    uint32_t pix_mask, uint8_t alu8, bool overwrite_all, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_alu_merge_8planes_avx2(dst_vram, src_planes, dst_operand, msk_planes,
                                     plane_pix_mask, pix_mask, alu8, overwrite_all);
        return;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_alu_merge_8planes_neon(dst_vram, src_planes, dst_operand, msk_planes,
                                     plane_pix_mask, pix_mask, alu8, overwrite_all);
        return;
    }
#else
    (void)has_avx2;
#endif
    ft_dp_alu_merge_8planes_scalar(dst_vram, src_planes, dst_operand, msk_planes,
                                   plane_pix_mask, pix_mask, alu8, overwrite_all);
}

/* ========================================================================== *
 * 4. 8-Plane 64->32 Funnel Barrel Shifter (Scalar & AVX2)                    *
 * ========================================================================== */

FT_BASELINE_X64 void ft_dp_funnel_shift_8planes_scalar(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6) {
    uint32_t sh = rot_left6 & 63U;
    if (sh == 0U) {
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            out_planes[d] = cur_planes[d];
        }
    } else if (sh == 32U) {
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            out_planes[d] = prev_planes[d];
        }
    } else if (sh < 32U) {
        uint32_t rsh = 32U - sh;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            out_planes[d] = (cur_planes[d] << sh) | (prev_planes[d] >> rsh);
        }
    } else {
        uint32_t k   = sh - 32U;
        uint32_t rsh = 32U - k;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            out_planes[d] = (prev_planes[d] << k) | (cur_planes[d] >> rsh);
        }
    }
}

#if FT_HAVE_AVX2_TU
void ft_dp_funnel_shift_8planes_avx2(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6) {
    uint32_t sh = rot_left6 & 63U;
    __m256i vprev = _mm256_loadu_si256((const __m256i *)(const void *)prev_planes);
    __m256i vcur  = _mm256_loadu_si256((const __m256i *)(const void *)cur_planes);
    __m256i vres;

    if (sh == 0U) {
        vres = vcur;
    } else if (sh == 32U) {
        vres = vprev;
    } else if (sh < 32U) {
        __m128i sl = _mm_cvtsi32_si128((int)sh);
        __m128i sr = _mm_cvtsi32_si128((int)(32U - sh));
        vres = _mm256_or_si256(_mm256_sll_epi32(vcur, sl),
                               _mm256_srl_epi32(vprev, sr));
    } else {
        uint32_t k = sh - 32U;
        __m128i sl = _mm_cvtsi32_si128((int)k);
        __m128i sr = _mm_cvtsi32_si128((int)(32U - k));
        vres = _mm256_or_si256(_mm256_sll_epi32(vprev, sl),
                               _mm256_srl_epi32(vcur, sr));
    }
    _mm256_storeu_si256((__m256i *)(void *)out_planes, vres);
}
#elif FT_HAVE_NEON_TU
static void ft_dp_funnel_shift_8planes_neon(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6) {
    uint32_t   sh    = rot_left6 & 63U;
    uint32x4_t prev0 = vld1q_u32(prev_planes + 0U);
    uint32x4_t prev1 = vld1q_u32(prev_planes + 4U);
    uint32x4_t cur0  = vld1q_u32(cur_planes + 0U);
    uint32x4_t cur1  = vld1q_u32(cur_planes + 4U);
    uint32x4_t res0, res1;

    if (sh == 0U) {
        res0 = cur0;
        res1 = cur1;
    } else if (sh == 32U) {
        res0 = prev0;
        res1 = prev1;
    } else if (sh < 32U) {
        int32x4_t vsl = vdupq_n_s32((int32_t)sh);
        int32x4_t vsr = vdupq_n_s32(-(int32_t)(32U - sh));
        res0 = vorrq_u32(vshlq_u32(cur0, vsl), vshlq_u32(prev0, vsr));
        res1 = vorrq_u32(vshlq_u32(cur1, vsl), vshlq_u32(prev1, vsr));
    } else {
        uint32_t  k   = sh - 32U;
        int32x4_t vsl = vdupq_n_s32((int32_t)k);
        int32x4_t vsr = vdupq_n_s32(-(int32_t)(32U - k));
        res0 = vorrq_u32(vshlq_u32(prev0, vsl), vshlq_u32(cur0, vsr));
        res1 = vorrq_u32(vshlq_u32(prev1, vsl), vshlq_u32(cur1, vsr));
    }
    vst1q_u32(out_planes + 0U, res0);
    vst1q_u32(out_planes + 4U, res1);
}

void ft_dp_funnel_shift_8planes_avx2(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6) {
    ft_dp_funnel_shift_8planes_neon(out_planes, prev_planes, cur_planes, rot_left6);
}
#else
void ft_dp_funnel_shift_8planes_avx2(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6) {
    ft_dp_funnel_shift_8planes_scalar(out_planes, prev_planes, cur_planes, rot_left6);
}
#endif

FT_BASELINE_X64 void ft_dp_funnel_shift_8planes(
    uint32_t out_planes[FT_DP_PER_BOARD],
    const uint32_t prev_planes[FT_DP_PER_BOARD],
    const uint32_t cur_planes[FT_DP_PER_BOARD],
    uint32_t rot_left6, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_funnel_shift_8planes_avx2(out_planes, prev_planes, cur_planes, rot_left6);
        return;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_funnel_shift_8planes_neon(out_planes, prev_planes, cur_planes, rot_left6);
        return;
    }
#else
    (void)has_avx2;
#endif
    ft_dp_funnel_shift_8planes_scalar(out_planes, prev_planes, cur_planes, rot_left6);
}

/* ========================================================================== *
 * 5. 32-Pixel Chunky <-> Planar 8x8 Bit-Matrix Transpose (Scalar & AVX2)     *
 * ========================================================================== */

FT_BASELINE_X64 void ft_dp_chunky_to_planar_word_scalar(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD]) {
    uint64_t t0 = ft_simd_transpose8x8_u64(ft_simd_le64_read(chunky_px + 0U));
    uint64_t t1 = ft_simd_transpose8x8_u64(ft_simd_le64_read(chunky_px + 8U));
    uint64_t t2 = ft_simd_transpose8x8_u64(ft_simd_le64_read(chunky_px + 16U));
    uint64_t t3 = ft_simd_transpose8x8_u64(ft_simd_le64_read(chunky_px + 24U));

    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        uint32_t sh = d * 8U;
        out_planes[d] = (uint32_t)((t0 >> sh) & 0xFFU) |
                        ((uint32_t)((t1 >> sh) & 0xFFU) << 8) |
                        ((uint32_t)((t2 >> sh) & 0xFFU) << 16) |
                        ((uint32_t)((t3 >> sh) & 0xFFU) << 24);
    }
}

FT_BASELINE_X64 void ft_dp_planar_to_chunky_word_scalar(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32]) {
    uint32_t p[FT_DP_PER_BOARD];
    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        p[d] = planes[d]; /* Alias-safe when out_chunky_px == (uint8_t *)planes */
    }

    for (uint32_t blk = 0U; blk < 4U; blk++) {
        uint32_t sh = blk * 8U;
        uint64_t p64 =
            ((uint64_t)((p[0] >> sh) & 0xFFU) << 0)  |
            ((uint64_t)((p[1] >> sh) & 0xFFU) << 8)  |
            ((uint64_t)((p[2] >> sh) & 0xFFU) << 16) |
            ((uint64_t)((p[3] >> sh) & 0xFFU) << 24) |
            ((uint64_t)((p[4] >> sh) & 0xFFU) << 32) |
            ((uint64_t)((p[5] >> sh) & 0xFFU) << 40) |
            ((uint64_t)((p[6] >> sh) & 0xFFU) << 48) |
            ((uint64_t)((p[7] >> sh) & 0xFFU) << 56);
        ft_simd_le64_write(out_chunky_px + sh, ft_simd_transpose8x8_u64(p64));
    }
}

#if FT_HAVE_AVX2_TU
void ft_dp_chunky_to_planar_word_avx2(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD]) {
    /* _mm256_movemask_epi8 extracts bit 7 of all 32 pixel bytes directly into
     * bits <31:0> of one bitplane word; 7x vpaddb shifts bits 6..0 into bit 7. */
    __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)chunky_px);
    out_planes[7] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[6] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[5] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[4] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[3] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[2] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[1] = (uint32_t)_mm256_movemask_epi8(v);
    v = _mm256_add_epi8(v, v);
    out_planes[0] = (uint32_t)_mm256_movemask_epi8(v);
}

void ft_dp_planar_to_chunky_word_avx2(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32]) {
    /* Gather byte k of planes[0..7] into 64-bit lane k (k=0..3), then execute
     * 4 parallel 8x8 SWAR bit-matrix transposes across all four 64-bit lanes. */
    const __m256i shuf = _mm256_setr_epi8(
        0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15,
        0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15);
    const __m256i perm = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    const __m256i m1   = _mm256_set1_epi64x((long long)UINT64_C(0x00AA00AA00AA00AA));
    const __m256i m2   = _mm256_set1_epi64x((long long)UINT64_C(0x0000CCCC0000CCCC));
    const __m256i m3   = _mm256_set1_epi64x((long long)UINT64_C(0x00000000F0F0F0F0));

    __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)planes);
    __m256i s = _mm256_shuffle_epi8(v, shuf);
    __m256i x = _mm256_permutevar8x32_epi32(s, perm);

    __m256i t;
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 7)), m1);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 7));
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 14)), m2);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 14));
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 28)), m3);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 28));

    _mm256_storeu_si256((__m256i *)(void *)out_chunky_px, x);
}

static bool ft_dp_vram_convert_page_avx2(uint8_t page_4k[FT_PAGE_BYTES], bool to_planar) {
    bool any_nonzero = false;
    if (to_planar) {
        for (uint32_t off = 0U; off < FT_PAGE_BYTES; off += 32U) {
            uint8_t *wp = page_4k + off;
            __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)wp);
            if (_mm256_testz_si256(v, v)) {
                continue;
            }
            any_nonzero = true;
            uint32_t *out = (uint32_t *)(void *)wp;
            out[7] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[6] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[5] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[4] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[3] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[2] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[1] = (uint32_t)_mm256_movemask_epi8(v);
            v = _mm256_add_epi8(v, v);
            out[0] = (uint32_t)_mm256_movemask_epi8(v);
        }
    } else {
        const __m256i shuf = _mm256_setr_epi8(
            0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15,
            0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15);
        const __m256i perm = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
        const __m256i m1   = _mm256_set1_epi64x((long long)UINT64_C(0x00AA00AA00AA00AA));
        const __m256i m2   = _mm256_set1_epi64x((long long)UINT64_C(0x0000CCCC0000CCCC));
        const __m256i m3   = _mm256_set1_epi64x((long long)UINT64_C(0x00000000F0F0F0F0));
        for (uint32_t off = 0U; off < FT_PAGE_BYTES; off += 32U) {
            uint8_t *wp = page_4k + off;
            __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)wp);
            if (_mm256_testz_si256(v, v)) {
                continue;
            }
            any_nonzero = true;
            __m256i s = _mm256_shuffle_epi8(v, shuf);
            __m256i x = _mm256_permutevar8x32_epi32(s, perm);
            __m256i t;
            t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 7)), m1);
            x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 7));
            t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 14)), m2);
            x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 14));
            t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 28)), m3);
            x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 28));
            _mm256_storeu_si256((__m256i *)(void *)wp, x);
        }
    }
    return any_nonzero;
}

/* ========================================================================== *
 * 4. Fused AVX2 Scanline Renderers (Planar Transpose + RAMDAC LUT + Overlay) *
 * ========================================================================== */

static inline __m256i ft_avx2_load_board32(const uint8_t *vram, uint32_t word_idx,
                                           bool is_planar) {
    __m256i v = _mm256_loadu_si256(
        (const __m256i *)(const void *)(vram + (size_t)(word_idx << 5)));
    if (!is_planar || _mm256_testz_si256(v, v)) {
        return v;
    }
    const __m256i shuf = _mm256_setr_epi8(
        0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15,
        0, 4, 8, 12,  1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15);
    const __m256i perm = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    const __m256i m1   = _mm256_set1_epi64x((long long)UINT64_C(0x00AA00AA00AA00AA));
    const __m256i m2   = _mm256_set1_epi64x((long long)UINT64_C(0x0000CCCC0000CCCC));
    const __m256i m3   = _mm256_set1_epi64x((long long)UINT64_C(0x00000000F0F0F0F0));

    __m256i s = _mm256_shuffle_epi8(v, shuf);
    __m256i x = _mm256_permutevar8x32_epi32(s, perm);
    __m256i t;
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 7)), m1);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 7));
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 14)), m2);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 14));
    t = _mm256_and_si256(_mm256_xor_si256(x, _mm256_srli_epi64(x, 28)), m3);
    x = _mm256_xor_si256(_mm256_xor_si256(x, t), _mm256_slli_epi64(t, 28));
    return x;
}

static inline void ft_avx2_store_linear32(__m256i rv, __m256i gv, __m256i bv,
                                          uint32_t *out) {
    const __m256i ff = _mm256_set1_epi8((char)-1);
    /* Lane 0: pixels 0..7, Lane 1: pixels 16..23 */
    __m256i bg_lo = _mm256_unpacklo_epi8(bv, gv);
    __m256i ra_lo = _mm256_unpacklo_epi8(rv, ff);
    __m256i p0_16 = _mm256_unpacklo_epi16(bg_lo, ra_lo); /* 0..3  | 16..19 */
    __m256i p4_20 = _mm256_unpackhi_epi16(bg_lo, ra_lo); /* 4..7  | 20..23 */
    /* Lane 0: pixels 8..15, Lane 1: pixels 24..31 */
    __m256i bg_hi = _mm256_unpackhi_epi8(bv, gv);
    __m256i ra_hi = _mm256_unpackhi_epi8(rv, ff);
    __m256i p8_24 = _mm256_unpacklo_epi16(bg_hi, ra_hi); /* 8..11 | 24..27 */
    __m256i p12_28 = _mm256_unpackhi_epi16(bg_hi, ra_hi); /* 12..15 | 28..31 */

    _mm256_storeu_si256((__m256i *)(void *)(out + 0U),
                        _mm256_permute2x128_si256(p0_16, p4_20, 0x20));
    _mm256_storeu_si256((__m256i *)(void *)(out + 8U),
                        _mm256_permute2x128_si256(p8_24, p12_28, 0x20));
    _mm256_storeu_si256((__m256i *)(void *)(out + 16U),
                        _mm256_permute2x128_si256(p0_16, p4_20, 0x31));
    _mm256_storeu_si256((__m256i *)(void *)(out + 24U),
                        _mm256_permute2x128_si256(p8_24, p12_28, 0x31));
}

static inline void ft_avx2_store_lut32(__m256i rv, __m256i gv, __m256i bv,
                                       const uint32_t *lut_r,
                                       const uint32_t *lut_g,
                                       const uint32_t *lut_b,
                                       uint32_t *out) {
    uint8_t r32[32], g32[32], b32[32];
    _mm256_storeu_si256((__m256i *)(void *)r32, rv);
    _mm256_storeu_si256((__m256i *)(void *)g32, gv);
    _mm256_storeu_si256((__m256i *)(void *)b32, bv);
    for (uint32_t i = 0U; i < 32U; i += 4U) {
        out[i + 0U] = lut_r[r32[i + 0U]] | lut_g[g32[i + 0U]] | lut_b[b32[i + 0U]];
        out[i + 1U] = lut_r[r32[i + 1U]] | lut_g[g32[i + 1U]] | lut_b[b32[i + 1U]];
        out[i + 2U] = lut_r[r32[i + 2U]] | lut_g[g32[i + 2U]] | lut_b[b32[i + 2U]];
        out[i + 3U] = lut_r[r32[i + 3U]] | lut_g[g32[i + 3U]] | lut_b[b32[i + 3U]];
    }
}

static inline void ft_avx2_store_lut_ovl32(__m256i rv, __m256i gv, __m256i bv,
                                           __m256i ov_v,
                                           const uint32_t *lut_r,
                                           const uint32_t *lut_g,
                                           const uint32_t *lut_b,
                                           const uint32_t ovl_argb[4],
                                           uint32_t *out) {
    uint8_t r32[32], g32[32], b32[32], o32[32];
    _mm256_storeu_si256((__m256i *)(void *)r32, rv);
    _mm256_storeu_si256((__m256i *)(void *)g32, gv);
    _mm256_storeu_si256((__m256i *)(void *)b32, bv);
    _mm256_storeu_si256((__m256i *)(void *)o32, ov_v);
    for (uint32_t i = 0U; i < 32U; i++) {
        uint8_t ov = o32[i];
        out[i] = (ov != 0U)
                     ? ovl_argb[ov]
                     : (lut_r[r32[i]] | lut_g[g32[i]] | lut_b[b32[i]]);
    }
}

static void ft_dp_scan_row_8b_avx2(const uint8_t *v0, bool is_planar,
                                   const uint32_t lut8[256],
                                   uint32_t row_px, uint32_t pan_x,
                                   uint32_t w, uint32_t *dst_row) {
    uint32_t pos = (row_px + pan_x) & (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t x   = 0U;
    while (x < w) {
        uint32_t wi   = pos >> 5;
        uint32_t sub  = pos & 31U;
        uint32_t take = 32U - sub;
        if (take > w - x) {
            take = w - x;
        }
        __m256i pv = ft_avx2_load_board32(v0, wi, is_planar);
        uint8_t px32[32];
        _mm256_storeu_si256((__m256i *)(void *)px32, pv);
        if (take == 32U) {
            for (uint32_t i = 0U; i < 32U; i += 4U) {
                dst_row[x + i + 0U] = lut8[px32[i + 0U]];
                dst_row[x + i + 1U] = lut8[px32[i + 1U]];
                dst_row[x + i + 2U] = lut8[px32[i + 2U]];
                dst_row[x + i + 3U] = lut8[px32[i + 3U]];
            }
        } else {
            for (uint32_t i = 0U; i < take; i++) {
                dst_row[x + i] = lut8[px32[sub + i]];
            }
        }
        x += take;
        pos = (pos + take) & (FT_BOARD_VRAM_BYTES - 1U);
    }
}

static void ft_dp_scan_row_4b_avx2(const uint8_t *vr, const uint8_t *vg,
                                   const uint8_t *vb, const uint8_t *va,
                                   bool r_planar, bool g_planar,
                                   bool b_planar, bool a_planar,
                                   const uint32_t lut_r[256], const uint32_t lut_g[256],
                                   const uint32_t lut_b[256], bool linear_rgb,
                                   uint32_t ovl_mode, uint8_t ovl_mask,
                                   const uint32_t ovl_argb[4],
                                   uint32_t row_px, uint32_t pan_x,
                                   uint32_t w, uint32_t *dst_row) {
    uint32_t pos       = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
    uint32_t x         = 0U;
    uint32_t ovl_shift = (ovl_mode == 1U) ? 6U : 4U;
    __m256i  ovl_mvec  = _mm256_set1_epi8((char)(0x03U & ovl_mask));

    while (x < w) {
        uint32_t wi   = pos >> 5;
        uint32_t sub  = pos & 31U;
        uint32_t take = 32U - sub;
        if (take > w - x) {
            take = w - x;
        }
        __m256i rv = ft_avx2_load_board32(vr, wi, r_planar);
        __m256i gv = ft_avx2_load_board32(vg, wi, g_planar);
        __m256i bv = ft_avx2_load_board32(vb, wi, b_planar);

        if (take == 32U) {
            if (ovl_mode == 0U) {
                if (linear_rgb) {
                    ft_avx2_store_linear32(rv, gv, bv, dst_row + x);
                } else {
                    ft_avx2_store_lut32(rv, gv, bv, lut_r, lut_g, lut_b, dst_row + x);
                }
            } else {
                __m256i av   = ft_avx2_load_board32(va, wi, a_planar);
                __m256i ov_v = _mm256_and_si256(_mm256_srli_epi16(av, (int)ovl_shift), ovl_mvec);
                if (_mm256_testz_si256(ov_v, ov_v)) {
                    if (linear_rgb) {
                        ft_avx2_store_linear32(rv, gv, bv, dst_row + x);
                    } else {
                        ft_avx2_store_lut32(rv, gv, bv, lut_r, lut_g, lut_b, dst_row + x);
                    }
                } else {
                    ft_avx2_store_lut_ovl32(rv, gv, bv, ov_v, lut_r, lut_g, lut_b,
                                            ovl_argb, dst_row + x);
                }
            }
        } else {
            uint8_t r32[32], g32[32], b32[32], a32[32];
            _mm256_storeu_si256((__m256i *)(void *)r32, rv);
            _mm256_storeu_si256((__m256i *)(void *)g32, gv);
            _mm256_storeu_si256((__m256i *)(void *)b32, bv);
            if (ovl_mode == 0U) {
                for (uint32_t i = 0U; i < take; i++) {
                    uint32_t s = sub + i;
                    dst_row[x + i] = lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]];
                }
            } else {
                __m256i av = ft_avx2_load_board32(va, wi, a_planar);
                _mm256_storeu_si256((__m256i *)(void *)a32, av);
                for (uint32_t i = 0U; i < take; i++) {
                    uint32_t s  = sub + i;
                    uint32_t ov = (((uint32_t)a32[s] >> ovl_shift) & 0x03U) & (uint32_t)ovl_mask;
                    dst_row[x + i] = (ov != 0U)
                                         ? ovl_argb[ov]
                                         : (lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]]);
                }
            }
        }
        x += take;
        pos = (pos + take) & (FT_VRAM_PIXELS - 1U);
    }
}

static void ft_dp_scan_row_1b_folded_avx2(const uint8_t *v0, bool is_planar,
                                          const uint32_t lut_r[256], const uint32_t lut_g[256],
                                          const uint32_t lut_b[256], bool linear_rgb,
                                          uint32_t row_px, uint32_t pan_x,
                                          uint32_t w, uint32_t *dst_row) {
    uint32_t pos = (row_px + pan_x) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    uint32_t x   = 0U;
    const __m256i shuf_lin = _mm256_setr_epi8(
        2, 1, 0, -1,  6, 5, 4, -1,  10, 9, 8, -1,  14, 13, 12, -1,
        2, 1, 0, -1,  6, 5, 4, -1,  10, 9, 8, -1,  14, 13, 12, -1);
    const __m256i alpha_ff = _mm256_set1_epi32((int)UINT32_C(0xFF000000));
    const __m256i mask_ff  = _mm256_set1_epi32(0xFF);

    while (x < w) {
        uint32_t wi   = pos >> 3;
        uint32_t sub  = pos & 7U;
        uint32_t take = 8U - sub;
        if (take > w - x) {
            take = w - x;
        }
        __m256i pv = ft_avx2_load_board32(v0, wi, is_planar);
        if (take == 8U) {
            if (linear_rgb) {
                __m256i out = _mm256_or_si256(_mm256_shuffle_epi8(pv, shuf_lin), alpha_ff);
                _mm256_storeu_si256((__m256i *)(void *)(dst_row + x), out);
            } else {
                __m256i ri = _mm256_and_si256(pv, mask_ff);
                __m256i gi = _mm256_and_si256(_mm256_srli_epi32(pv, 8), mask_ff);
                __m256i bi = _mm256_and_si256(_mm256_srli_epi32(pv, 16), mask_ff);
                __m256i pr = _mm256_i32gather_epi32((const int *)(const void *)lut_r, ri, 4);
                __m256i pg = _mm256_i32gather_epi32((const int *)(const void *)lut_g, gi, 4);
                __m256i pb = _mm256_i32gather_epi32((const int *)(const void *)lut_b, bi, 4);
                _mm256_storeu_si256((__m256i *)(void *)(dst_row + x),
                                    _mm256_or_si256(_mm256_or_si256(pr, pg), pb));
            }
        } else {
            uint8_t px32[32];
            _mm256_storeu_si256((__m256i *)(void *)px32, pv);
            const uint8_t *p = px32 + (sub * 4U);
            for (uint32_t i = 0U; i < take; i++, p += 4U) {
                dst_row[x + i] = lut_r[p[0]] | lut_g[p[1]] | lut_b[p[2]];
            }
        }
        x += take;
        pos = (pos + take) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    }
}
#elif FT_HAVE_NEON_TU
static inline uint64x2_t ft_neon_transpose8x8_u64x2(uint64x2_t x) {
    const uint64x2_t m1 = vdupq_n_u64(UINT64_C(0x00AA00AA00AA00AA));
    const uint64x2_t m2 = vdupq_n_u64(UINT64_C(0x0000CCCC0000CCCC));
    const uint64x2_t m3 = vdupq_n_u64(UINT64_C(0x00000000F0F0F0F0));
    uint64x2_t t;
    t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 7)), m1);
    x = veorq_u64(veorq_u64(x, t), vshlq_n_u64(t, 7));
    t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 14)), m2);
    x = veorq_u64(veorq_u64(x, t), vshlq_n_u64(t, 14));
    t = vandq_u64(veorq_u64(x, vshrq_n_u64(x, 28)), m3);
    x = veorq_u64(veorq_u64(x, t), vshlq_n_u64(t, 28));
    return x;
}

static inline void ft_neon_chunky32_to_planar(uint8x16_t c0, uint8x16_t c1,
                                              uint32x4_t *out_p03, uint32x4_t *out_p47) {
    uint8x16_t v0   = vreinterpretq_u8_u64(ft_neon_transpose8x8_u64x2(vreinterpretq_u64_u8(c0)));
    uint8x16_t v1   = vreinterpretq_u8_u64(ft_neon_transpose8x8_u64x2(vreinterpretq_u64_u8(c1)));
    uint8x8_t  t0   = vget_low_u8(v0);
    uint8x8_t  t1   = vget_high_u8(v0);
    uint8x8_t  t2   = vget_low_u8(v1);
    uint8x8_t  t3   = vget_high_u8(v1);
    uint16x8_t lo01 = vreinterpretq_u16_u8(vcombine_u8(vzip1_u8(t0, t1), vzip2_u8(t0, t1)));
    uint16x8_t hi23 = vreinterpretq_u16_u8(vcombine_u8(vzip1_u8(t2, t3), vzip2_u8(t2, t3)));
    *out_p03 = vreinterpretq_u32_u16(vzip1q_u16(lo01, hi23));
    *out_p47 = vreinterpretq_u32_u16(vzip2q_u16(lo01, hi23));
}

static inline void ft_neon_planar_to_chunky32(uint8x16_t p03, uint8x16_t p47,
                                              uint8x16_t *out_c0, uint8x16_t *out_c1) {
    /* 4-instruction UZP gather of byte k of planes[0..7] into 64-bit lane k (k=0..3) */
    uint8x16_t t0 = vuzp1q_u8(p03, p47);
    uint8x16_t t1 = vuzp2q_u8(p03, p47);
    uint8x16_t b0 = vuzp1q_u8(t0, t1);
    uint8x16_t b1 = vuzp2q_u8(t0, t1);
    *out_c0 = vreinterpretq_u8_u64(ft_neon_transpose8x8_u64x2(vreinterpretq_u64_u8(b0)));
    *out_c1 = vreinterpretq_u8_u64(ft_neon_transpose8x8_u64x2(vreinterpretq_u64_u8(b1)));
}

static void ft_dp_chunky_to_planar_word_neon(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD]) {
    uint8x16_t c0 = vld1q_u8(chunky_px + 0U);
    uint8x16_t c1 = vld1q_u8(chunky_px + 16U);
    uint32x4_t p03, p47;
    ft_neon_chunky32_to_planar(c0, c1, &p03, &p47);
    vst1q_u32(out_planes + 0U, p03);
    vst1q_u32(out_planes + 4U, p47);
}

static void ft_dp_planar_to_chunky_word_neon(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32]) {
    uint8x16_t p03 = vreinterpretq_u8_u32(vld1q_u32(planes + 0U));
    uint8x16_t p47 = vreinterpretq_u8_u32(vld1q_u32(planes + 4U));
    uint8x16_t c0, c1;
    ft_neon_planar_to_chunky32(p03, p47, &c0, &c1);
    vst1q_u8(out_chunky_px + 0U, c0);
    vst1q_u8(out_chunky_px + 16U, c1);
}

static inline bool ft_neon_is_zero32(uint8x16_t v0, uint8x16_t v1) {
    uint64x2_t vor = vreinterpretq_u64_u8(vorrq_u8(v0, v1));
    return (vgetq_lane_u64(vor, 0) | vgetq_lane_u64(vor, 1)) == 0U;
}

static bool ft_dp_vram_convert_page_neon(uint8_t page_4k[FT_PAGE_BYTES], bool to_planar) {
    bool any_nonzero = false;
    if (to_planar) {
        for (uint32_t off = 0U; off < FT_PAGE_BYTES; off += 32U) {
            uint8_t   *wp = page_4k + off;
            uint8x16_t c0 = vld1q_u8(wp + 0U);
            uint8x16_t c1 = vld1q_u8(wp + 16U);
            if (ft_neon_is_zero32(c0, c1)) {
                continue;
            }
            any_nonzero = true;
            uint32x4_t p03, p47;
            ft_neon_chunky32_to_planar(c0, c1, &p03, &p47);
            vst1q_u32((uint32_t *)(void *)(wp + 0U), p03);
            vst1q_u32((uint32_t *)(void *)(wp + 16U), p47);
        }
    } else {
        for (uint32_t off = 0U; off < FT_PAGE_BYTES; off += 32U) {
            uint8_t   *wp  = page_4k + off;
            uint8x16_t p03 = vld1q_u8(wp + 0U);
            uint8x16_t p47 = vld1q_u8(wp + 16U);
            if (ft_neon_is_zero32(p03, p47)) {
                continue;
            }
            any_nonzero = true;
            uint8x16_t c0, c1;
            ft_neon_planar_to_chunky32(p03, p47, &c0, &c1);
            vst1q_u8(wp + 0U, c0);
            vst1q_u8(wp + 16U, c1);
        }
    }
    return any_nonzero;
}

static inline void ft_neon_load_board32(const uint8_t *vram, uint32_t word_idx,
                                        bool is_planar,
                                        uint8x16_t *out_lo, uint8x16_t *out_hi) {
    const uint8_t *p  = vram + (size_t)(word_idx << 5);
    uint8x16_t     v0 = vld1q_u8(p + 0U);
    uint8x16_t     v1 = vld1q_u8(p + 16U);
    if (!is_planar || ft_neon_is_zero32(v0, v1)) {
        *out_lo = v0;
        *out_hi = v1;
        return;
    }
    ft_neon_planar_to_chunky32(v0, v1, out_lo, out_hi);
}

static inline void ft_neon_store_linear32(uint8x16_t r_lo, uint8x16_t r_hi,
                                          uint8x16_t g_lo, uint8x16_t g_hi,
                                          uint8x16_t b_lo, uint8x16_t b_hi,
                                          uint32_t *out) {
    const uint8x16_t ff = vdupq_n_u8(0xFFU);
    uint8x16x4_t px_lo, px_hi;
    px_lo.val[0] = b_lo;
    px_lo.val[1] = g_lo;
    px_lo.val[2] = r_lo;
    px_lo.val[3] = ff;
    px_hi.val[0] = b_hi;
    px_hi.val[1] = g_hi;
    px_hi.val[2] = r_hi;
    px_hi.val[3] = ff;
    vst4q_u8((uint8_t *)(void *)(out + 0U), px_lo);
    vst4q_u8((uint8_t *)(void *)(out + 16U), px_hi);
}

static inline void ft_neon_store_lut32(uint8x16_t r_lo, uint8x16_t r_hi,
                                       uint8x16_t g_lo, uint8x16_t g_hi,
                                       uint8x16_t b_lo, uint8x16_t b_hi,
                                       const uint32_t *lut_r,
                                       const uint32_t *lut_g,
                                       const uint32_t *lut_b,
                                       uint32_t *out) {
    uint8_t r32[32], g32[32], b32[32];
    vst1q_u8(r32 + 0U, r_lo);
    vst1q_u8(r32 + 16U, r_hi);
    vst1q_u8(g32 + 0U, g_lo);
    vst1q_u8(g32 + 16U, g_hi);
    vst1q_u8(b32 + 0U, b_lo);
    vst1q_u8(b32 + 16U, b_hi);
    for (uint32_t i = 0U; i < 32U; i += 4U) {
        out[i + 0U] = lut_r[r32[i + 0U]] | lut_g[g32[i + 0U]] | lut_b[b32[i + 0U]];
        out[i + 1U] = lut_r[r32[i + 1U]] | lut_g[g32[i + 1U]] | lut_b[b32[i + 1U]];
        out[i + 2U] = lut_r[r32[i + 2U]] | lut_g[g32[i + 2U]] | lut_b[b32[i + 2U]];
        out[i + 3U] = lut_r[r32[i + 3U]] | lut_g[g32[i + 3U]] | lut_b[b32[i + 3U]];
    }
}

static inline void ft_neon_store_lut_ovl32(uint8x16_t r_lo, uint8x16_t r_hi,
                                           uint8x16_t g_lo, uint8x16_t g_hi,
                                           uint8x16_t b_lo, uint8x16_t b_hi,
                                           uint8x16_t o_lo, uint8x16_t o_hi,
                                           const uint32_t *lut_r,
                                           const uint32_t *lut_g,
                                           const uint32_t *lut_b,
                                           const uint32_t ovl_argb[4],
                                           uint32_t *out) {
    uint8_t r32[32], g32[32], b32[32], o32[32];
    vst1q_u8(r32 + 0U, r_lo);
    vst1q_u8(r32 + 16U, r_hi);
    vst1q_u8(g32 + 0U, g_lo);
    vst1q_u8(g32 + 16U, g_hi);
    vst1q_u8(b32 + 0U, b_lo);
    vst1q_u8(b32 + 16U, b_hi);
    vst1q_u8(o32 + 0U, o_lo);
    vst1q_u8(o32 + 16U, o_hi);
    for (uint32_t i = 0U; i < 32U; i++) {
        uint8_t ov = o32[i];
        out[i] = (ov != 0U)
                     ? ovl_argb[ov]
                     : (lut_r[r32[i]] | lut_g[g32[i]] | lut_b[b32[i]]);
    }
}

static void ft_dp_scan_row_8b_neon(const uint8_t *v0, bool is_planar,
                                   const uint32_t lut8[256],
                                   uint32_t row_px, uint32_t pan_x,
                                   uint32_t w, uint32_t *dst_row) {
    uint32_t pos = (row_px + pan_x) & (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t x   = 0U;
    while (x < w) {
        uint32_t wi   = pos >> 5;
        uint32_t sub  = pos & 31U;
        uint32_t take = 32U - sub;
        if (take > w - x) {
            take = w - x;
        }
        uint8x16_t p_lo, p_hi;
        ft_neon_load_board32(v0, wi, is_planar, &p_lo, &p_hi);
        uint8_t px32[32];
        vst1q_u8(px32 + 0U, p_lo);
        vst1q_u8(px32 + 16U, p_hi);
        if (take == 32U) {
            for (uint32_t i = 0U; i < 32U; i += 4U) {
                dst_row[x + i + 0U] = lut8[px32[i + 0U]];
                dst_row[x + i + 1U] = lut8[px32[i + 1U]];
                dst_row[x + i + 2U] = lut8[px32[i + 2U]];
                dst_row[x + i + 3U] = lut8[px32[i + 3U]];
            }
        } else {
            for (uint32_t i = 0U; i < take; i++) {
                dst_row[x + i] = lut8[px32[sub + i]];
            }
        }
        x += take;
        pos = (pos + take) & (FT_BOARD_VRAM_BYTES - 1U);
    }
}

static void ft_dp_scan_row_4b_neon(const uint8_t *vr, const uint8_t *vg,
                                   const uint8_t *vb, const uint8_t *va,
                                   bool r_planar, bool g_planar,
                                   bool b_planar, bool a_planar,
                                   const uint32_t lut_r[256], const uint32_t lut_g[256],
                                   const uint32_t lut_b[256], bool linear_rgb,
                                   uint32_t ovl_mode, uint8_t ovl_mask,
                                   const uint32_t ovl_argb[4],
                                   uint32_t row_px, uint32_t pan_x,
                                   uint32_t w, uint32_t *dst_row) {
    uint32_t         pos       = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
    uint32_t         x         = 0U;
    uint32_t         ovl_shift = (ovl_mode == 1U) ? 6U : 4U;
    const uint8x16_t ovl_mvec  = vdupq_n_u8((uint8_t)(0x03U & ovl_mask));

    while (x < w) {
        uint32_t wi   = pos >> 5;
        uint32_t sub  = pos & 31U;
        uint32_t take = 32U - sub;
        if (take > w - x) {
            take = w - x;
        }
        uint8x16_t r_lo, r_hi, g_lo, g_hi, b_lo, b_hi;
        ft_neon_load_board32(vr, wi, r_planar, &r_lo, &r_hi);
        ft_neon_load_board32(vg, wi, g_planar, &g_lo, &g_hi);
        ft_neon_load_board32(vb, wi, b_planar, &b_lo, &b_hi);

        if (take == 32U) {
            if (ovl_mode == 0U) {
                if (linear_rgb) {
                    ft_neon_store_linear32(r_lo, r_hi, g_lo, g_hi, b_lo, b_hi, dst_row + x);
                } else {
                    ft_neon_store_lut32(r_lo, r_hi, g_lo, g_hi, b_lo, b_hi,
                                        lut_r, lut_g, lut_b, dst_row + x);
                }
            } else {
                uint8x16_t a_lo, a_hi;
                ft_neon_load_board32(va, wi, a_planar, &a_lo, &a_hi);
                uint8x16_t ov_lo = vandq_u8(
                    (ovl_mode == 1U) ? vshrq_n_u8(a_lo, 6) : vshrq_n_u8(a_lo, 4), ovl_mvec);
                uint8x16_t ov_hi = vandq_u8(
                    (ovl_mode == 1U) ? vshrq_n_u8(a_hi, 6) : vshrq_n_u8(a_hi, 4), ovl_mvec);
                if (ft_neon_is_zero32(ov_lo, ov_hi)) {
                    if (linear_rgb) {
                        ft_neon_store_linear32(r_lo, r_hi, g_lo, g_hi, b_lo, b_hi, dst_row + x);
                    } else {
                        ft_neon_store_lut32(r_lo, r_hi, g_lo, g_hi, b_lo, b_hi,
                                            lut_r, lut_g, lut_b, dst_row + x);
                    }
                } else {
                    ft_neon_store_lut_ovl32(r_lo, r_hi, g_lo, g_hi, b_lo, b_hi, ov_lo, ov_hi,
                                            lut_r, lut_g, lut_b, ovl_argb, dst_row + x);
                }
            }
        } else {
            uint8_t r32[32], g32[32], b32[32], a32[32];
            vst1q_u8(r32 + 0U, r_lo);
            vst1q_u8(r32 + 16U, r_hi);
            vst1q_u8(g32 + 0U, g_lo);
            vst1q_u8(g32 + 16U, g_hi);
            vst1q_u8(b32 + 0U, b_lo);
            vst1q_u8(b32 + 16U, b_hi);
            if (ovl_mode == 0U) {
                for (uint32_t i = 0U; i < take; i++) {
                    uint32_t s = sub + i;
                    dst_row[x + i] = lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]];
                }
            } else {
                uint8x16_t a_lo, a_hi;
                ft_neon_load_board32(va, wi, a_planar, &a_lo, &a_hi);
                vst1q_u8(a32 + 0U, a_lo);
                vst1q_u8(a32 + 16U, a_hi);
                for (uint32_t i = 0U; i < take; i++) {
                    uint32_t s  = sub + i;
                    uint32_t ov = (((uint32_t)a32[s] >> ovl_shift) & 0x03U) & (uint32_t)ovl_mask;
                    dst_row[x + i] = (ov != 0U)
                                         ? ovl_argb[ov]
                                         : (lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]]);
                }
            }
        }
        x += take;
        pos = (pos + take) & (FT_VRAM_PIXELS - 1U);
    }
}

static void ft_dp_scan_row_1b_folded_neon(const uint8_t *v0, bool is_planar,
                                          const uint32_t lut_r[256], const uint32_t lut_g[256],
                                          const uint32_t lut_b[256], bool linear_rgb,
                                          uint32_t row_px, uint32_t pan_x,
                                          uint32_t w, uint32_t *dst_row) {
    static const uint8_t k_shuf_lin[16] = {
        2, 1, 0, 16,  6, 5, 4, 16,  10, 9, 8, 16,  14, 13, 12, 16
    };
    const uint8x16_t shuf_lin = vld1q_u8(k_shuf_lin);
    const uint32x4_t alpha_ff = vdupq_n_u32(UINT32_C(0xFF000000));
    uint32_t pos = (row_px + pan_x) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    uint32_t x   = 0U;

    while (x < w) {
        uint32_t wi   = pos >> 3;
        uint32_t sub  = pos & 7U;
        uint32_t take = 8U - sub;
        if (take > w - x) {
            take = w - x;
        }
        uint8x16_t p_lo, p_hi;
        ft_neon_load_board32(v0, wi, is_planar, &p_lo, &p_hi);
        if (take == 8U) {
            if (linear_rgb) {
                uint32x4_t o0 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(p_lo, shuf_lin)), alpha_ff);
                uint32x4_t o1 = vorrq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(p_hi, shuf_lin)), alpha_ff);
                vst1q_u32(dst_row + x + 0U, o0);
                vst1q_u32(dst_row + x + 4U, o1);
            } else {
                /* 4x-unrolled scalar RAMDAC LUT lookups (ARMv8.0-A has no gather) */
                uint8_t px32[32];
                vst1q_u8(px32 + 0U, p_lo);
                vst1q_u8(px32 + 16U, p_hi);
                const uint8_t *p = px32;
                dst_row[x + 0U] = lut_r[p[0]]  | lut_g[p[1]]  | lut_b[p[2]];
                dst_row[x + 1U] = lut_r[p[4]]  | lut_g[p[5]]  | lut_b[p[6]];
                dst_row[x + 2U] = lut_r[p[8]]  | lut_g[p[9]]  | lut_b[p[10]];
                dst_row[x + 3U] = lut_r[p[12]] | lut_g[p[13]] | lut_b[p[14]];
                dst_row[x + 4U] = lut_r[p[16]] | lut_g[p[17]] | lut_b[p[18]];
                dst_row[x + 5U] = lut_r[p[20]] | lut_g[p[21]] | lut_b[p[22]];
                dst_row[x + 6U] = lut_r[p[24]] | lut_g[p[25]] | lut_b[p[26]];
                dst_row[x + 7U] = lut_r[p[28]] | lut_g[p[29]] | lut_b[p[30]];
            }
        } else {
            uint8_t px32[32];
            vst1q_u8(px32 + 0U, p_lo);
            vst1q_u8(px32 + 16U, p_hi);
            const uint8_t *p = px32 + (sub * 4U);
            for (uint32_t i = 0U; i < take; i++, p += 4U) {
                dst_row[x + i] = lut_r[p[0]] | lut_g[p[1]] | lut_b[p[2]];
            }
        }
        x += take;
        pos = (pos + take) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    }
}

void ft_dp_chunky_to_planar_word_avx2(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD]) {
    ft_dp_chunky_to_planar_word_neon(chunky_px, out_planes);
}

void ft_dp_planar_to_chunky_word_avx2(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32]) {
    ft_dp_planar_to_chunky_word_neon(planes, out_chunky_px);
}
#else
void ft_dp_chunky_to_planar_word_avx2(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD]) {
    ft_dp_chunky_to_planar_word_scalar(chunky_px, out_planes);
}

void ft_dp_planar_to_chunky_word_avx2(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32]) {
    ft_dp_planar_to_chunky_word_scalar(planes, out_chunky_px);
}
#endif

FT_BASELINE_X64 void ft_dp_chunky_to_planar_word(
    const uint8_t chunky_px[32], uint32_t out_planes[FT_DP_PER_BOARD], bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_chunky_to_planar_word_avx2(chunky_px, out_planes);
        return;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_chunky_to_planar_word_neon(chunky_px, out_planes);
        return;
    }
#else
    (void)has_avx2;
#endif
    ft_dp_chunky_to_planar_word_scalar(chunky_px, out_planes);
}

FT_BASELINE_X64 void ft_dp_planar_to_chunky_word(
    const uint32_t planes[FT_DP_PER_BOARD], uint8_t out_chunky_px[32], bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_planar_to_chunky_word_avx2(planes, out_chunky_px);
        return;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_planar_to_chunky_word_neon(planes, out_chunky_px);
        return;
    }
#else
    (void)has_avx2;
#endif
    ft_dp_planar_to_chunky_word_scalar(planes, out_chunky_px);
}

FT_BASELINE_X64 bool ft_dp_vram_convert_page(uint8_t page_4k[FT_PAGE_BYTES],
                                             bool to_planar, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        return ft_dp_vram_convert_page_avx2(page_4k, to_planar);
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        return ft_dp_vram_convert_page_neon(page_4k, to_planar);
    }
#else
    (void)has_avx2;
#endif
    bool any_nonzero = false;
    for (uint32_t off = 0U; off < FT_PAGE_BYTES; off += 32U) {
        uint8_t *wp = page_4k + off;
        uint64_t q0 = ft_simd_le64_read(wp + 0U);
        uint64_t q1 = ft_simd_le64_read(wp + 8U);
        uint64_t q2 = ft_simd_le64_read(wp + 16U);
        uint64_t q3 = ft_simd_le64_read(wp + 24U);
        if ((q0 | q1 | q2 | q3) == 0U) {
            continue;
        }
        any_nonzero = true;
        if (to_planar) {
            ft_dp_chunky_to_planar_word_scalar(wp, (uint32_t *)(void *)wp);
        } else {
            ft_dp_planar_to_chunky_word_scalar((const uint32_t *)(const void *)wp, wp);
        }
    }
    return any_nonzero;
}

FT_BASELINE_X64 bool ft_dp_scan_row_8b_fast(const uint8_t *v0, bool is_planar,
                                            const uint32_t lut8[256],
                                            uint32_t row_px, uint32_t pan_x,
                                            uint32_t w, uint32_t *dst_row, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_scan_row_8b_avx2(v0, is_planar, lut8, row_px, pan_x, w, dst_row);
        return true;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_scan_row_8b_neon(v0, is_planar, lut8, row_px, pan_x, w, dst_row);
        return true;
    }
#else
    (void)v0; (void)is_planar; (void)lut8;
    (void)row_px; (void)pan_x; (void)w; (void)dst_row; (void)has_avx2;
#endif
    return false;
}

FT_BASELINE_X64 bool ft_dp_scan_row_4b_fast(const uint8_t *vr, const uint8_t *vg,
                                            const uint8_t *vb, const uint8_t *va,
                                            bool r_planar, bool g_planar,
                                            bool b_planar, bool a_planar,
                                            const uint32_t lut_r[256], const uint32_t lut_g[256],
                                            const uint32_t lut_b[256], bool linear_rgb,
                                            uint32_t ovl_mode, uint8_t ovl_mask,
                                            const uint32_t ovl_argb[4],
                                            uint32_t row_px, uint32_t pan_x,
                                            uint32_t w, uint32_t *dst_row, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2 && ovl_mode <= 2U) {
        ft_dp_scan_row_4b_avx2(vr, vg, vb, va, r_planar, g_planar, b_planar, a_planar,
                               lut_r, lut_g, lut_b, linear_rgb, ovl_mode, ovl_mask,
                               ovl_argb, row_px, pan_x, w, dst_row);
        return true;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2 && ovl_mode <= 2U) {
        ft_dp_scan_row_4b_neon(vr, vg, vb, va, r_planar, g_planar, b_planar, a_planar,
                               lut_r, lut_g, lut_b, linear_rgb, ovl_mode, ovl_mask,
                               ovl_argb, row_px, pan_x, w, dst_row);
        return true;
    }
#else
    (void)vr; (void)vg; (void)vb; (void)va;
    (void)r_planar; (void)g_planar; (void)b_planar; (void)a_planar;
    (void)lut_r; (void)lut_g; (void)lut_b; (void)linear_rgb;
    (void)ovl_mode; (void)ovl_mask; (void)ovl_argb;
    (void)row_px; (void)pan_x; (void)w; (void)dst_row; (void)has_avx2;
#endif
    return false;
}

FT_BASELINE_X64 bool ft_dp_scan_row_1b_folded_fast(const uint8_t *v0, bool is_planar,
                                                   const uint32_t lut_r[256], const uint32_t lut_g[256],
                                                   const uint32_t lut_b[256], bool linear_rgb,
                                                   uint32_t row_px, uint32_t pan_x,
                                                   uint32_t w, uint32_t *dst_row, bool has_avx2) {
#if FT_HAVE_AVX2_TU
    if (has_avx2) {
        ft_dp_scan_row_1b_folded_avx2(v0, is_planar, lut_r, lut_g, lut_b, linear_rgb,
                                      row_px, pan_x, w, dst_row);
        return true;
    }
#elif FT_HAVE_NEON_TU
    if (has_avx2) {
        ft_dp_scan_row_1b_folded_neon(v0, is_planar, lut_r, lut_g, lut_b, linear_rgb,
                                      row_px, pan_x, w, dst_row);
        return true;
    }
#else
    (void)v0; (void)is_planar; (void)lut_r; (void)lut_g; (void)lut_b; (void)linear_rgb;
    (void)row_px; (void)pan_x; (void)w; (void)dst_row; (void)has_avx2;
#endif
    return false;
}
