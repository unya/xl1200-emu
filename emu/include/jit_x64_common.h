/*
 * SPDX-License-Identifier: MIT
 *
 * jit_x64_common.h — Shared x86-64 CPUID/XGETBV Probes & Strict-W^X Slab Helpers
 *
 * Used by Ivory CPU JIT, FrameThrower ASQ JIT, and FrameThrower TMS34082 FPU JIT.
 * Baseline-compiled only (zero AVX/BMI/EVEX instructions emitted by compiler).
 */

#ifndef IVORY_JIT_X64_COMMON_H
#define IVORY_JIT_X64_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true if the host executes baseline x86-64-v3 (AVX2, BMI1/2, FMA, F16C, LZCNT, POPCNT, MOVBE). */
bool ivory_host_has_x64_v3(void);

/* Probes OS + CPU support for AVX-512VL/DQ/BW (and optionally VBMI2). */
void ivory_host_probe_avx512(bool *out_avx512vl, bool *out_avx512vbmi2);

/* Strict-W^X runtime probe (reserve -> commit RW -> emit stub -> protect RX -> execute -> release). */
bool ivory_jit_probe_wx(void);

/* Allocate a 2 MiB-aligned THP-advised virtual arena (returns raw base/size for release). */
uint8_t *ivory_jit_alloc_arena(size_t arena_size, size_t align,
                               uint8_t **out_raw_base, size_t *out_raw_size);

/* Unified CPU execution tier selector (replaces deleted cpu_v3_avx2.c / cpu_arm64_neon.c). */
uint8_t ivory_host_select_tier(void);
uint8_t ivory_host_select_decode_tier(void);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_JIT_X64_COMMON_H */
