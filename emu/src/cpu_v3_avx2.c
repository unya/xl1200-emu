/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_v3_avx2.c — Stateless Runtime CPUID/XGETBV Dispatch & x86-64-v3 (AVX2) Page Decoder
 *
 * Compiled as an isolated leaf TU with -mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe
 * (and -fno-lto on ELF) under ISA_MODE=runtime so AVX2 instructions never leak into
 * baseline CORE_OBJS. ivory_host_select_tier(), ivory_host_select_decode_tier(), and
 * cpu_detect_x64_v3() are pinned to baseline x86-64 (arch=x86-64) so capability
 * detection never executes BMI/AVX/AVX2 instructions on older CPUs. Under
 * ISA_MODE=portable (-DIVORY_FORCE_PORTABLE=1) or non-x86_64 hosts, every entry
 * point compiles cleanly to pure C11 fallbacks.
 *
 * Pure leaf compilation unit with ZERO mutable static globals (.data == 0, .bss == 0).
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - docs/cpu-acceleration-plan.md
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 */

#include "emu_os.h"
#include "ivory_emu.h"
#include "ivory_jit_x64.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
#include <cpuid.h>
#include <immintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define IVORY_BASELINE_X64 __attribute__((target("arch=x86-64,no-bmi,no-bmi2,no-avx,no-avx2,no-lzcnt,no-popcnt,no-movbe")))
#else
#define IVORY_BASELINE_X64
#endif

/*
 * Exact 1:1 256-bit mirror of cpu_decode.c's 219 implemented packed opcodes
 * packed into 32 bytes (bit (op & 7) of byte (op >> 3)) for zero-gather
 * 2-half vpshufb lookup in ivory_decode_page_avx2().
 */
static const uint8_t k_avx2_impl_bits[32] __attribute__((aligned(32))) = {
    0xFFU, 0x3FU, 0xFFU, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xF7U, 0x0FU, 0xFFU,
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x99U,
    0xFFU, 0xFFU, 0xFFU, 0x22U, 0x07U, 0x07U, 0x00U, 0xEFU,
};

/*
 * 64-bit legality bitmask for fullword inline constants (matches ivory_is_fullword_constant()).
 */
static const uint64_t K_AVX2_FW_CONST_DTP_MASK =
    ((UINT64_C(1) << 050) - UINT64_C(1)) & ~(
        (UINT64_C(1) << DTP_NULL) |
        (UINT64_C(1) << DTP_MONITOR_FORWARD) |
        (UINT64_C(1) << DTP_HEADER_P) |
        (UINT64_C(1) << DTP_HEADER_I) |
        (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER) |
        (UINT64_C(1) << DTP_ONE_Q_FORWARD) |
        (UINT64_C(1) << DTP_HEADER_FORWARD) |
        (UINT64_C(1) << DTP_ELEMENT_FORWARD) |
        (UINT64_C(1) << DTP_BOUND_LOCATION) |
        (UINT64_C(1) << DTP_LOGIC_VARIABLE) |
        (UINT64_C(1) << DTP_GC_FORWARD));

static const uint64_t K_AVX2_NON_NULL_PTR_DTP_MASK =
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |
    (UINT64_C(1) << DTP_HEADER_P)                     |
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |
    (UINT64_C(1) << DTP_BIGNUM)                       |
    (UINT64_C(1) << DTP_BIG_RATIO)                    |
    (UINT64_C(1) << DTP_COMPLEX)                      |
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |
    (UINT64_C(1) << DTP_INSTANCE)                     |
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |
    (UINT64_C(1) << DTP_NIL)                          |
    (UINT64_C(1) << DTP_LIST)                         |
    (UINT64_C(1) << DTP_ARRAY)                        |
    (UINT64_C(1) << DTP_STRING)                       |
    (UINT64_C(1) << DTP_SYMBOL)                       |
    (UINT64_C(1) << DTP_LOCATIVE)                     |
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |
    (UINT64_C(1) << DTP_EVEN_PC)                      |
    (UINT64_C(1) << DTP_ODD_PC)                       |
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH);

static IVORY_BASELINE_X64 bool cpu_detect_x64_v3(void) {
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
    /* Verify OS saves XMM (1) and YMM (2) state */
    if ((xcr0_lo & UINT32_C(0x06)) != UINT32_C(0x06)) {
        return false;
    }

    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* Leaf 7.0 EBX: BMI1(3), AVX2(5), BMI2(8) */
    const uint32_t req_l7_ebx = (1U << 3) | (1U << 5) | (1U << 8);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return false;
    }

    /* Extended leaf 0x80000001 ECX: LAHF/SAHF(0), ABM/LZCNT(5) */
    unsigned int max_ext = __get_cpuid_max(0x80000000U, NULL);
    if (max_ext < 0x80000001U) {
        return false;
    }
    if (!__get_cpuid(0x80000001U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }
    const uint32_t req_ext_ecx = (1U << 0) | (1U << 5);
    return (ecx & req_ext_ecx) == req_ext_ecx;
}

IVORY_BASELINE_X64 uint8_t ivory_host_select_decode_tier(void) {
    if (cpu_detect_x64_v3()) {
        return (uint8_t)IVORY_ACCEL_AVX2_C;
    }
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

IVORY_BASELINE_X64 uint8_t ivory_host_select_tier(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && env[0] != '\0') {
        if (strcmp(env, "portable") == 0) {
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "avx2_c") == 0 || strcmp(env, "v3_c") == 0 ||
            strcmp(env, "avx512_c") == 0) {
            return cpu_detect_x64_v3() ? (uint8_t)IVORY_ACCEL_AVX2_C
                                       : (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "avx2") == 0 || strcmp(env, "v3") == 0 ||
            strcmp(env, "avx512") == 0) {
            return cpu_detect_x64_v3() ? (uint8_t)IVORY_ACCEL_AVX2_ASM
                                       : (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "jit") == 0 || strcmp(env, "auto") == 0) {
            if (cpu_detect_x64_v3() && ivory_jit_probe_wx()) {
                return (uint8_t)IVORY_ACCEL_JIT_X64;
            }
            if (cpu_detect_x64_v3()) {
                return (uint8_t)IVORY_ACCEL_AVX2_ASM;
            }
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
    }
    if (cpu_detect_x64_v3() && ivory_jit_probe_wx()) {
        return (uint8_t)IVORY_ACCEL_JIT_X64;
    }
    if (cpu_detect_x64_v3()) {
        return (uint8_t)IVORY_ACCEL_AVX2_ASM;
    }
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

void ivory_decode_page_avx2(IvoryDecodedPage *dp, uint32_t ppn_tag,
                            const IvoryWord *raw_page,
                            uint32_t zone_oldspace,
                            uint32_t ephemeral_oldspace) {
    if (!dp || !raw_page) {
        return;
    }

    dp->raw_page = raw_page;
    dp->ppn_tag = ppn_tag;

    const IvoryDecodedSlot exit_slot = {
        .handler_id = (uint16_t)HANDLER_PAGE_EXIT,
        .stride     = 0,
        .aux        = 0U,
        .imm        = 0U,
    };
    dp->raw_slots[0]   = exit_slot;
    dp->raw_slots[513] = exit_slot;
    dp->raw_slots[514] = exit_slot;
    dp->raw_slots[515] = exit_slot;

    /* 2-half register-resident 256-bit implemented-opcode LUT (vpshufb) */
    const __m256i v_lut_lo  = _mm256_broadcastsi128_si256(
        _mm_load_si128((const __m128i *)&k_avx2_impl_bits[0]));
    const __m256i v_lut_hi  = _mm256_broadcastsi128_si256(
        _mm_load_si128((const __m128i *)&k_avx2_impl_bits[16]));
    const __m256i v_bit_tbl = _mm256_setr_epi8(
        1, 2, 4, 8, 16, 32, 64, (char)0x80, 0, 0, 0, 0, 0, 0, 0, 0,
        1, 2, 4, 8, 16, 32, 64, (char)0x80, 0, 0, 0, 0, 0, 0, 0, 0);

    const __m256i v_word_mask  = _mm256_set1_epi64x((long long)IVORY_WORD_MASK);
    const __m256i v_hw_mask    = _mm256_set1_epi64x((long long)IVORY_HALFWORD_MASK);
    const __m256i v_ptr_mask   = _mm256_set1_epi64x((long long)IVORY_POINTER_MASK);
    const __m256i v_all1       = _mm256_set1_epi64x(-1LL);
    const __m256i v_63         = _mm256_set1_epi64x(63);
    const __m256i v_47         = _mm256_set1_epi64x(057); /* packed DTP > 47 (i.e. >= 060) */
    const __m256i v_39         = _mm256_set1_epi64x(047); /* call starter > 39 (i.e. >= 050) */
    const __m256i v_31         = _mm256_set1_epi64x(31);
    const __m256i v_3          = _mm256_set1_epi64x(3);
    const __m256i v_2          = _mm256_set1_epi64x(2);
    const __m256i v_1          = _mm256_set1_epi64x(1);
    const __m256i v_0          = _mm256_setzero_si256();
    const __m256i v_0xFF       = _mm256_set1_epi64x(0xFF);
    const __m256i v_0xFF00     = _mm256_set1_epi64x(0xFF00);
    const __m256i v_0x0F_b     = _mm256_set1_epi8(0x0F);
    const __m256i v_0x07_b     = _mm256_set1_epi8(0x07);
    const __m256i v_0x80_b     = _mm256_set1_epi8((char)0x80);
    const __m256i v_evcp       = _mm256_set1_epi64x((long long)DTP_EXTERNAL_VALUE_CELL_POINTER);
    const __m256i v_fw_const_m = _mm256_set1_epi64x((long long)K_AVX2_FW_CONST_DTP_MASK);

    const __m256i v_op_entry_acc = _mm256_set1_epi64x((long long)OP_ENTRY_REST_ACCEPTED);
    const __m256i v_op_entry_not = _mm256_set1_epi64x((long long)OP_ENTRY_REST_NOT_ACCEPTED);
    const __m256i v_op_push      = _mm256_set1_epi64x((long long)OP_PUSH);
    const __m256i v_op_pop       = _mm256_set1_epi64x((long long)OP_POP);
    const __m256i v_op_movem     = _mm256_set1_epi64x((long long)OP_MOVEM);

    /* Stride constants pre-shifted into slot bits <23:16> */
    const __m256i v_str_p1 = _mm256_set1_epi64x((long long)(UINT64_C(0x01) << 16));
    const __m256i v_str_p2 = _mm256_set1_epi64x((long long)(UINT64_C(0x02) << 16));
    const __m256i v_str_p3 = _mm256_set1_epi64x((long long)(UINT64_C(0x03) << 16));
    const __m256i v_str_m1 = _mm256_set1_epi64x((long long)(UINT64_C(0xFF) << 16));

    /* Handler ID constants (bits <15:0>) */
    const __m256i v_h_fw_const    = _mm256_set1_epi64x((long long)HANDLER_FW_PUSH_CONST);
    const __m256i v_h_fw_evcp     = _mm256_set1_epi64x((long long)HANDLER_FW_PUSH_EVCP);
    const __m256i v_h_fw_call_b   = _mm256_set1_epi64x((long long)(HANDLER_FW_CALL_COMPILED_EVEN - DTP_CALL_COMPILED_EVEN));
    const __m256i v_h_trap_fence  = _mm256_set1_epi64x((long long)HANDLER_TRAP_FENCE);
    const __m256i v_h_trap_odd    = _mm256_set1_epi64x((long long)HANDLER_TRAP_ODD_FULLWORD);
    const __m256i v_h_trap_ill    = _mm256_set1_epi64x((long long)HANDLER_TRAP_ILLEGAL_FULLWORD);
    const __m256i v_h_trap_unimp  = _mm256_set1_epi64x((long long)HANDLER_TRAP_UNIMP_OPCODE);
    const __m256i v_h_trap_tt     = _mm256_set1_epi64x((long long)HANDLER_TRAP_FETCH_TRANSPORT);
    const __m256i v_h_push_fp     = _mm256_set1_epi64x((long long)HANDLER_PUSH_FP);
    const __m256i v_h_push_sp_pop = _mm256_set1_epi64x((long long)HANDLER_PUSH_SP_POP);
    const __m256i v_h_pop_fp      = _mm256_set1_epi64x((long long)HANDLER_POP_FP);
    const __m256i v_h_movem_fp    = _mm256_set1_epi64x((long long)HANDLER_MOVEM_FP);

    const bool tt_active      = (ppn_tag & IVORY_DCACHE_TT_FLAG) != 0U;
    const bool z0_all_old     = (zone_oldspace & 1U) != 0U;
    const __m256i v_ptr_dtp_m = _mm256_set1_epi64x((long long)K_AVX2_NON_NULL_PTR_DTP_MASK);
    const __m256i v_zone_os   = _mm256_set1_epi64x((long long)(uint64_t)zone_oldspace);
    const __m256i v_eph_os    = _mm256_set1_epi64x((long long)(uint64_t)ephemeral_oldspace);

    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);

    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w += 4U) {
        __m256i vwords = _mm256_and_si256(_mm256_loadu_si256((const __m256i *)&raw_page[w]),
                                          v_word_mask);

        __m256i v_seq = _mm256_srli_epi64(vwords, 38);
        __m256i v_dtp = _mm256_and_si256(_mm256_srli_epi64(vwords, 32), v_63);
        __m256i v_hwe = _mm256_and_si256(vwords, v_hw_mask);
        __m256i v_hwo = _mm256_and_si256(_mm256_srli_epi64(vwords, 18), v_hw_mask);
        __m256i v_ope = _mm256_srli_epi64(v_hwe, 10);
        __m256i v_opo = _mm256_srli_epi64(v_hwo, 10);

        __m256i m_fence  = _mm256_cmpeq_epi64(v_seq, v_1);
        __m256i m_cdr2   = _mm256_cmpeq_epi64(v_seq, v_2);
        __m256i m_cdr3   = _mm256_cmpeq_epi64(v_seq, v_3);
        __m256i m_packed = _mm256_cmpgt_epi64(v_dtp, v_47);

        __m256i m_packed_ok = _mm256_andnot_si256(m_fence, m_packed);
        __m256i m_fw_ok     = _mm256_andnot_si256(_mm256_or_si256(m_packed, m_fence), v_all1);

        /* Lookup all 8 opcodes (4 Even + 4 Odd) via zero-gather 2-half vpshufb bitset */
        __m256i v_op_idx = _mm256_or_si256(v_ope, _mm256_slli_epi64(v_opo, 8));
        __m256i v_bhalf  = _mm256_and_si256(_mm256_srli_epi16(v_op_idx, 3), v_0x0F_b);
        __m256i v_hiflag = _mm256_and_si256(v_op_idx, v_0x80_b);
        __m256i v_idx_lo = _mm256_or_si256(v_bhalf, v_hiflag);
        __m256i v_idx_hi = _mm256_or_si256(v_bhalf, _mm256_xor_si256(v_hiflag, v_0x80_b));
        __m256i v_bytes  = _mm256_or_si256(_mm256_shuffle_epi8(v_lut_lo, v_idx_lo),
                                           _mm256_shuffle_epi8(v_lut_hi, v_idx_hi));
        __m256i v_bmask  = _mm256_shuffle_epi8(v_bit_tbl, _mm256_and_si256(v_op_idx, v_0x07_b));
        __m256i v_hit    = _mm256_and_si256(v_bytes, v_bmask);

        __m256i m_e_unimp = _mm256_and_si256(
            m_packed_ok, _mm256_cmpeq_epi64(_mm256_and_si256(v_hit, v_0xFF), v_0));
        __m256i m_o_unimp = _mm256_and_si256(
            m_packed_ok, _mm256_cmpeq_epi64(_mm256_and_si256(v_hit, v_0xFF00), v_0));

        /* Packed strides (pre-shifted into bits <23:16>) */
        __m256i v_estr = _mm256_blendv_epi8(
            _mm256_blendv_epi8(v_str_p1, v_str_p2, m_cdr3), v_str_m1, m_cdr2);
        __m256i v_ostr = _mm256_blendv_epi8(
            _mm256_blendv_epi8(v_str_p1, v_str_p3, m_cdr3), v_str_m1, m_cdr2);

        /* --- Build Packed Even slot (+ Wave 3.2 addressing-mode specialization) --- */
        __m256i v_mode_e = _mm256_and_si256(_mm256_srli_epi64(v_hwe, 8), v_3);
        __m256i v_off_e  = _mm256_and_si256(v_hwe, v_0xFF);
        __m256i m_sp_e   = _mm256_and_si256(_mm256_cmpeq_epi64(v_mode_e, v_2),
                                            _mm256_cmpeq_epi64(v_off_e, v_0));
        __m256i m_ea_e   = _mm256_andnot_si256(
            _mm256_or_si256(_mm256_cmpeq_epi64(v_mode_e, v_3), m_sp_e), v_all1);
        __m256i m_push_e = _mm256_cmpeq_epi64(v_ope, v_op_push);
        __m256i m_pop_e  = _mm256_and_si256(_mm256_cmpeq_epi64(v_ope, v_op_pop), m_ea_e);
        __m256i m_mov_e  = _mm256_and_si256(_mm256_cmpeq_epi64(v_ope, v_op_movem), m_ea_e);

        __m256i v_hid_e = v_ope;
        v_hid_e = _mm256_blendv_epi8(v_hid_e, _mm256_add_epi64(v_h_push_fp, v_mode_e), m_push_e);
        v_hid_e = _mm256_blendv_epi8(v_hid_e, v_h_push_sp_pop, _mm256_and_si256(m_push_e, m_sp_e));
        v_hid_e = _mm256_blendv_epi8(v_hid_e, _mm256_add_epi64(v_h_pop_fp, v_mode_e), m_pop_e);
        v_hid_e = _mm256_blendv_epi8(v_hid_e, _mm256_add_epi64(v_h_movem_fp, v_mode_e), m_mov_e);
        v_hid_e = _mm256_blendv_epi8(v_hid_e, v_h_trap_unimp, m_e_unimp);

        /* Pre-pair ENTRY (0176/0177) max_args = hw_o & 0xFF into aux */
        __m256i m_entry = _mm256_or_si256(_mm256_cmpeq_epi64(v_ope, v_op_entry_acc),
                                          _mm256_cmpeq_epi64(v_ope, v_op_entry_not));
        __m256i v_aux_e = _mm256_blendv_epi8(v_mode_e, _mm256_and_si256(v_hwo, v_0xFF), m_entry);
        v_aux_e         = _mm256_blendv_epi8(v_aux_e, v_ope, m_e_unimp);
        __m256i v_even  = _mm256_or_si256(
            _mm256_or_si256(v_hid_e, v_estr),
            _mm256_or_si256(_mm256_slli_epi64(v_aux_e, 24), _mm256_slli_epi64(v_hwe, 32)));

        /* --- Build Packed Odd slot (+ Wave 3.2 addressing-mode specialization) --- */
        __m256i v_mode_o = _mm256_and_si256(_mm256_srli_epi64(v_hwo, 8), v_3);
        __m256i v_off_o  = _mm256_and_si256(v_hwo, v_0xFF);
        __m256i m_sp_o   = _mm256_and_si256(_mm256_cmpeq_epi64(v_mode_o, v_2),
                                            _mm256_cmpeq_epi64(v_off_o, v_0));
        __m256i m_ea_o   = _mm256_andnot_si256(
            _mm256_or_si256(_mm256_cmpeq_epi64(v_mode_o, v_3), m_sp_o), v_all1);
        __m256i m_push_o = _mm256_cmpeq_epi64(v_opo, v_op_push);
        __m256i m_pop_o  = _mm256_and_si256(_mm256_cmpeq_epi64(v_opo, v_op_pop), m_ea_o);
        __m256i m_mov_o  = _mm256_and_si256(_mm256_cmpeq_epi64(v_opo, v_op_movem), m_ea_o);

        __m256i v_hid_o = v_opo;
        v_hid_o = _mm256_blendv_epi8(v_hid_o, _mm256_add_epi64(v_h_push_fp, v_mode_o), m_push_o);
        v_hid_o = _mm256_blendv_epi8(v_hid_o, v_h_push_sp_pop, _mm256_and_si256(m_push_o, m_sp_o));
        v_hid_o = _mm256_blendv_epi8(v_hid_o, _mm256_add_epi64(v_h_pop_fp, v_mode_o), m_pop_o);
        v_hid_o = _mm256_blendv_epi8(v_hid_o, _mm256_add_epi64(v_h_movem_fp, v_mode_o), m_mov_o);
        v_hid_o = _mm256_blendv_epi8(v_hid_o, v_h_trap_unimp, m_o_unimp);

        __m256i v_aux_o = _mm256_blendv_epi8(v_mode_o, v_opo, m_o_unimp);
        __m256i v_odd   = _mm256_or_si256(
            _mm256_or_si256(v_hid_o, v_ostr),
            _mm256_or_si256(_mm256_slli_epi64(v_aux_o, 24), _mm256_slli_epi64(v_hwo, 32)));

        /* --- Overlay Fullword slots (m_fw_ok) --- */
        if (_mm256_movemask_pd(_mm256_castsi256_pd(m_fw_ok)) != 0) {
            __m256i m_fw_call  = _mm256_and_si256(_mm256_cmpgt_epi64(v_dtp, v_39), m_fw_ok);
            __m256i m_fw_evcp  = _mm256_and_si256(_mm256_cmpeq_epi64(v_dtp, v_evcp), m_fw_ok);
            __m256i m_fw_cbit  = _mm256_cmpeq_epi64(
                _mm256_and_si256(_mm256_srlv_epi64(v_fw_const_m, v_dtp), v_1), v_1);
            __m256i m_fw_const = _mm256_and_si256(m_fw_cbit, m_fw_ok);
            __m256i m_fw_ill   = _mm256_andnot_si256(
                _mm256_or_si256(_mm256_or_si256(m_fw_call, m_fw_evcp), m_fw_const), m_fw_ok);

            __m256i v_fw_hid = v_h_trap_ill;
            v_fw_hid = _mm256_blendv_epi8(v_fw_hid, v_h_fw_const, m_fw_const);
            v_fw_hid = _mm256_blendv_epi8(v_fw_hid, v_h_fw_evcp, m_fw_evcp);
            v_fw_hid = _mm256_blendv_epi8(v_fw_hid, _mm256_add_epi64(v_dtp, v_h_fw_call_b),
                                          m_fw_call);

            __m256i v_fw_str = _mm256_blendv_epi8(v_str_p2, v_str_m1, m_cdr2);
            v_fw_str = _mm256_blendv_epi8(v_fw_str, v_0, m_fw_ill);

            __m256i v_payload = _mm256_and_si256(vwords, v_ptr_mask);
            __m256i v_dtp_aux = _mm256_slli_epi64(v_dtp, 24);
            __m256i v_fw_even = _mm256_or_si256(
                _mm256_or_si256(v_fw_hid, v_fw_str),
                _mm256_or_si256(v_dtp_aux, _mm256_slli_epi64(v_payload, 32)));
            __m256i v_fw_odd  = _mm256_or_si256(v_h_trap_odd, v_dtp_aux);

            v_even = _mm256_blendv_epi8(v_even, v_fw_even, m_fw_ok);
            v_odd  = _mm256_blendv_epi8(v_odd,  v_fw_odd,  m_fw_ok);
        }

        /* --- Overlay Fence slots (CDR=1: overrides both packed & fullword) --- */
        if (_mm256_movemask_pd(_mm256_castsi256_pd(m_fence)) != 0) {
            __m256i v_fence_slot = _mm256_or_si256(v_h_trap_fence, _mm256_slli_epi64(v_dtp, 24));
            v_even = _mm256_blendv_epi8(v_even, v_fence_slot, m_fence);
            v_odd  = _mm256_blendv_epi8(v_odd,  v_fence_slot, m_fence);
        }

        /* --- Overlay Fetch Transport Trap slots (highest priority, matches cpu_step_internal) --- */
        if (tt_active) {
            __m256i m_non_packed = _mm256_andnot_si256(m_packed, v_all1);
            if (_mm256_movemask_pd(_mm256_castsi256_pd(m_non_packed)) != 0) {
                __m256i m_ptr = _mm256_and_si256(
                    _mm256_cmpeq_epi64(
                        _mm256_and_si256(_mm256_srlv_epi64(v_ptr_dtp_m, v_dtp), v_1), v_1),
                    m_non_packed);
                if (_mm256_movemask_pd(_mm256_castsi256_pd(m_ptr)) != 0) {
                    __m256i v_ptr  = _mm256_and_si256(vwords, v_ptr_mask);
                    __m256i v_zone = _mm256_srli_epi64(v_ptr, 27);
                    __m256i m_z31  = _mm256_cmpeq_epi64(v_zone, v_31);
                    __m256i m_z0   = _mm256_cmpeq_epi64(v_zone, v_0);
                    __m256i m_zold = _mm256_cmpeq_epi64(
                        _mm256_and_si256(_mm256_srlv_epi64(v_zone_os, v_zone), v_1), v_1);
                    __m256i m_eph;
                    if (z0_all_old) {
                        m_eph = v_all1;
                    } else {
                        __m256i v_level = _mm256_and_si256(_mm256_srli_epi64(v_ptr, 21), v_31);
                        __m256i v_half  = _mm256_and_si256(_mm256_srli_epi64(v_ptr, 26), v_1);
                        __m256i v_ebit  = _mm256_and_si256(_mm256_srlv_epi64(v_eph_os, v_level), v_1);
                        m_eph = _mm256_cmpeq_epi64(v_ebit, v_half);
                    }
                    __m256i m_old = _mm256_andnot_si256(
                        m_z31,
                        _mm256_or_si256(_mm256_and_si256(m_z0, m_eph),
                                        _mm256_andnot_si256(m_z0, m_zold)));
                    __m256i m_tt = _mm256_and_si256(m_ptr, m_old);
                    if (_mm256_movemask_pd(_mm256_castsi256_pd(m_tt)) != 0) {
                        __m256i v_tt_slot = _mm256_or_si256(v_h_trap_tt,
                                                            _mm256_slli_epi64(v_dtp, 24));
                        v_even = _mm256_blendv_epi8(v_even, v_tt_slot, m_tt);
                        v_odd  = _mm256_blendv_epi8(v_odd,  v_tt_slot, m_tt);
                    }
                }
            }
        }

        /* Interleave 4 Even + 4 Odd slots -> 8 contiguous IvoryDecodedSlots (2 x 32B stores) */
        __m256i t_lo = _mm256_unpacklo_epi64(v_even, v_odd); /* [e0, o0 | e2, o2] */
        __m256i t_hi = _mm256_unpackhi_epi64(v_even, v_odd); /* [e1, o1 | e3, o3] */
        __m256i out0 = _mm256_permute2x128_si256(t_lo, t_hi, 0x20); /* [e0, o0, e1, o1] */
        __m256i out1 = _mm256_permute2x128_si256(t_lo, t_hi, 0x31); /* [e2, o2, e3, o3] */
        _mm256_storeu_si256((__m256i *)&slots[2U * w],      out0);
        _mm256_storeu_si256((__m256i *)&slots[2U * w + 4U], out1);
    }

    ivory_decode_fuse_superinsns(dp);
}

#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

#if (!defined(__aarch64__) && !defined(_M_ARM64)) || defined(IVORY_FORCE_PORTABLE)
uint8_t ivory_host_select_decode_tier(void) {
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

uint8_t ivory_host_select_tier(void) {
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}
#endif

void ivory_decode_page_avx2(IvoryDecodedPage *dp, uint32_t ppn_tag,
                            const IvoryWord *raw_page,
                            uint32_t zone_oldspace,
                            uint32_t ephemeral_oldspace) {
    ivory_decode_page_scalar(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
}

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
