/*
 * SPDX-License-Identifier: MIT
 *
 * ft_dp_simd.c — Isolated x86-64-v3 (AVX2) Drawing Processor & Planar VRAM
 *                SIMD Leaf Translation Unit + Portable ISO C11 Fallbacks
 *
 * Compiled as an isolated leaf TU with $(V3_TU_FLAGS) (-mavx2 -mbmi -mbmi2
 * -mlzcnt -mpopcnt -mmovbe) and -fno-lto under ISA_MODE=runtime so AVX/VEX/BMI
 * instructions NEVER leak into baseline FrameThrower TUs. All capability
 * detection, scalar fallbacks, and runtime dispatch entry points are pinned to
 * baseline x86-64 so pre-AVX2 CPUs never execute unsupported instructions.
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
#include <cpuid.h>
#include <immintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define FT_BASELINE_X64 \
    __attribute__((target("arch=x86-64,no-bmi,no-bmi2,no-avx,no-avx2,no-lzcnt,no-popcnt,no-movbe")))
#else
#define FT_BASELINE_X64
#endif
#else
#define FT_HAVE_AVX2_TU 0
#define FT_BASELINE_X64
#endif

/* ========================================================================== *
 * 1. Baseline-Safe Runtime CPUID/XGETBV x86-64-v3 (AVX2) Capability Probe    *
 * ========================================================================== */

#if FT_HAVE_AVX2_TU
FT_BASELINE_X64 bool ft_dp_detect_avx2(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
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
