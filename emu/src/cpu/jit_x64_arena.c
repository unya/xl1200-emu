/*
 * SPDX-License-Identifier: MIT
 *
 * jit_x64_arena.c — Shared x86-64 CPUID/XGETBV Probes, W^X Slab Allocator &
 *                   Baseline CPU Tier Selector
 *
 * Zero writable static globals (.data == 0, .bss == 0).
 * Compiled with baseline flags only (zero AVX/AVX2/AVX-512/BMI codegen).
 */

#include "emu_os.h"
#include "jit_x64_common.h"
#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
#include <cpuid.h>

bool ivory_host_has_x64_v3(void) {
    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid_max(0U, NULL) < 7U) {
        return false;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }
    const uint32_t req_l1_ecx = (1U << 0)  | (1U << 9)  | (1U << 12) | (1U << 13) |
                                (1U << 19) | (1U << 20) | (1U << 22) | (1U << 23) |
                                (1U << 26) | (1U << 27) | (1U << 28) | (1U << 29);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return false;
    }
    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    if ((xcr0_lo & UINT32_C(0x06)) != UINT32_C(0x06)) {
        return false;
    }
    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    const uint32_t req_l7_ebx = (1U << 3) | (1U << 5) | (1U << 8);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return false;
    }
    if (__get_cpuid_max(0x80000000U, NULL) < 0x80000001U) {
        return false;
    }
    if (!__get_cpuid(0x80000001U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }
    const uint32_t req_ext_ecx = (1U << 0) | (1U << 5);
    return (ecx & req_ext_ecx) == req_ext_ecx;
}

void ivory_host_probe_avx512(bool *out_avx512vl, bool *out_avx512vbmi2) {
    if (out_avx512vl) {
        *out_avx512vl = false;
    }
    if (out_avx512vbmi2) {
        *out_avx512vbmi2 = false;
    }
    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid_max(0U, NULL) < 7U) {
        return;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return;
    }
    const uint32_t req_l1_ecx = (UINT32_C(1) << 26) | (UINT32_C(1) << 27) | (UINT32_C(1) << 28);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return;
    }
    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    if ((xcr0_lo & UINT32_C(0xE6)) != UINT32_C(0xE6)) {
        return;
    }
    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    const uint32_t req_l7_ebx = (UINT32_C(1) << 16) | (UINT32_C(1) << 17) |
                                (UINT32_C(1) << 30) | (UINT32_C(1) << 31);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return;
    }
    if (out_avx512vl) {
        *out_avx512vl = true;
    }
    if (out_avx512vbmi2) {
        *out_avx512vbmi2 = (ecx & (UINT32_C(1) << 6)) != 0U;
    }
}

bool ivory_jit_probe_wx(void) {
    void *p = emu_os_jit_reserve(4096U);
    if (!p) {
        return false;
    }
    if (!emu_os_jit_commit_rw(p, 4096U)) {
        emu_os_jit_release(p, 4096U);
        return false;
    }
    static const uint8_t k_probe_code[6] = { 0xB8U, 0x5AU, 0x00U, 0x00U, 0x00U, 0xC3U };
    memcpy(p, k_probe_code, sizeof(k_probe_code));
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

uint8_t *ivory_jit_alloc_arena(size_t arena_size, size_t align,
                               uint8_t **out_raw_base, size_t *out_raw_size) {
    if (!out_raw_base || !out_raw_size || arena_size == 0U) {
        return NULL;
    }
#if defined(__linux__)
    size_t raw_sz = (align > 4096U) ? (arena_size + align) : arena_size;
#else
    (void)align;
    size_t raw_sz = arena_size;
#endif
    uint8_t *raw = (uint8_t *)emu_os_jit_reserve(raw_sz);
    if (!raw) {
        return NULL;
    }
#if defined(__linux__)
    uintptr_t mask = (align > 4096U) ? (uintptr_t)(align - 1U) : (uintptr_t)0U;
    uint8_t *arena = (uint8_t *)(((uintptr_t)raw + mask) & ~mask);
#else
    uint8_t *arena = raw;
#endif
    emu_os_jit_advise_hugepage(arena, arena_size);
    *out_raw_base = raw;
    *out_raw_size = raw_sz;
    return arena;
}

#else /* !__x86_64__ || IVORY_FORCE_PORTABLE */

bool ivory_host_has_x64_v3(void) {
    return false;
}

void ivory_host_probe_avx512(bool *out_avx512vl, bool *out_avx512vbmi2) {
    if (out_avx512vl) {
        *out_avx512vl = false;
    }
    if (out_avx512vbmi2) {
        *out_avx512vbmi2 = false;
    }
}

bool ivory_jit_probe_wx(void) {
    return false;
}

uint8_t *ivory_jit_alloc_arena(size_t arena_size, size_t align,
                               uint8_t **out_raw_base, size_t *out_raw_size) {
    (void)arena_size;
    (void)align;
    (void)out_raw_base;
    (void)out_raw_size;
    return NULL;
}

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */

/* Canonical scalar cold-page decoder is always used for all tiers. */
uint8_t ivory_host_select_decode_tier(void) {
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

uint8_t ivory_host_select_tier(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && env[0] != '\0') {
        if (strcmp(env, "portable") == 0 ||
            strcmp(env, "avx2_c") == 0 || strcmp(env, "v3_c") == 0 ||
            strcmp(env, "avx512_c") == 0 || strcmp(env, "neon_c") == 0) {
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
#if defined(__aarch64__) || defined(_M_ARM64)
#  if !defined(IVORY_FORCE_PORTABLE)
        if (strcmp(env, "arm64_asm") == 0 || strcmp(env, "asm") == 0 ||
            strcmp(env, "auto") == 0) {
            return (uint8_t)IVORY_ACCEL_ARM64_ASM;
        }
#  endif
#elif defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
        if (strcmp(env, "jit") == 0 || strcmp(env, "auto") == 0 ||
            strcmp(env, "avx2") == 0 || strcmp(env, "v3") == 0 ||
            strcmp(env, "avx512") == 0) {
            if (ivory_host_has_x64_v3() && ivory_jit_probe_wx()) {
                return (uint8_t)IVORY_ACCEL_JIT_X64;
            }
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
#endif
    }
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
    if (ivory_host_has_x64_v3() && ivory_jit_probe_wx()) {
        return (uint8_t)IVORY_ACCEL_JIT_X64;
    }
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
    return (uint8_t)IVORY_ACCEL_ARM64_ASM;
#endif
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}
