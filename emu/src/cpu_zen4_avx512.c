/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_zen4_avx512.c — Stateless Runtime CPUID/XGETBV Dispatch & Zen 4 AVX-512 C Kernels
 *
 * Compiled with explicit BMI1/BMI2/AVX-512 feature flags under ISA_MODE=runtime
 * on x86_64 (Linux GCC & Windows MinGW-w64) matching cpu_detect_zen4_avx512().
 * ivory_host_select_tier() and cpu_detect_zen4_avx512() are pinned to baseline
 * x86-64 (arch=x86-64) so capability detection never executes BMI/AVX/AVX-512
 * instructions on older CPUs. Under ISA_MODE=portable (-DIVORY_FORCE_PORTABLE=1)
 * or non-x86_64 hosts, every entry point compiles cleanly to pure C11 fallbacks.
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

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
#include <cpuid.h>
#include <immintrin.h>

#if defined(__GNUC__) || defined(__clang__)
#define IVORY_BASELINE_X64 __attribute__((target("arch=x86-64,no-bmi,no-bmi2,no-avx,no-avx2,no-avx512f,no-avx512dq,no-avx512bw,no-avx512vl,no-avx512vbmi,no-avx512vbmi2,no-avx512bitalg")))
#else
#define IVORY_BASELINE_X64
#endif

/*
 * Exact 1:1 mirror of cpu_decode.c's 219 implemented packed opcodes, 64B-aligned
 * in pure .rodata for 4-ZMM _mm512_permutex2var_epi8 lookup (zero vpgatherdd).
 */
static const uint8_t k_avx512_impl_op[256] __attribute__((aligned(64))) = {
    /* Call, frame, binding & catch instructions (19) */
    [OP_BIND_LOCATIVE]                                 = 1U,
    [OP_RESTORE_BINDING_STACK]                         = 1U,
    [OP_START_CALL]                                    = 1U,
    [OP_JUMP]                                          = 1U,
    [OP_LOCATE_LOCALS]                                 = 1U,
    [OP_CATCH_CLOSE]                                   = 1U,
    [OP_RETURN_MULTIPLE]                               = 1U,
    [OP_RETURN_KLUDGE]                                 = 1U,
    [OP_TAKE_VALUES]                                   = 1U,
    [OP_UNBIND_N]                                      = 1U,
    [OP_RETURN_SINGLE]                                 = 1U,
    [OP_FINISH_CALL_N]                                 = 1U,
    [OP_FINISH_CALL_N_APPLY]                           = 1U,
    [OP_FINISH_CALL_TOS]                               = 1U,
    [OP_FINISH_CALL_TOS_APPLY]                         = 1U,
    [OP_ENTRY_REST_ACCEPTED]                           = 1U,
    [OP_ENTRY_REST_NOT_ACCEPTED]                       = 1U,
    [OP_BIND_LOCATIVE_TO_VALUE]                        = 1U,
    [OP_CATCH_OPEN]                                    = 1U,

    /* System, BAR, internal reg, memory & subprimitive instructions (46) */
    [OP_EPHEMERALP]                                    = 1U,
    [OP_TAG]                                           = 1U,
    [OP_PROC_BREAKPOINT]                               = 1U,
    [OP_BLOCK_0_WRITE]                                 = 1U,
    [OP_BLOCK_1_WRITE]                                 = 1U,
    [OP_BLOCK_2_WRITE]                                 = 1U,
    [OP_BLOCK_3_WRITE]                                 = 1U,
    [OP_CHECK_PREEMPT_REQUEST]                         = 1U,
    [OP_NO_OP]                                         = 1U,
    [OP_HALT]                                          = 1U,
    [OP_MEMORY_READ]                                   = 1U,
    [OP_MEMORY_READ_ADDRESS]                           = 1U,
    [OP_BLOCK_0_READ]                                  = 1U,
    [OP_BLOCK_1_READ]                                  = 1U,
    [OP_BLOCK_2_READ]                                  = 1U,
    [OP_BLOCK_3_READ]                                  = 1U,
    [OP_BLOCK_0_READ_SHIFT]                            = 1U,
    [OP_BLOCK_1_READ_SHIFT]                            = 1U,
    [OP_BLOCK_2_READ_SHIFT]                            = 1U,
    [OP_BLOCK_3_READ_SHIFT]                            = 1U,
    [OP_BLOCK_0_READ_TEST]                             = 1U,
    [OP_BLOCK_1_READ_TEST]                             = 1U,
    [OP_BLOCK_2_READ_TEST]                             = 1U,
    [OP_BLOCK_3_READ_TEST]                             = 1U,
    [OP_POINTER_INCREMENT]                             = 1U,
    [OP_SET_CDR_CODE_1]                                = 1U,
    [OP_SET_CDR_CODE_2]                                = 1U,
    [OP_READ_INTERNAL_REGISTER]                        = 1U,
    [OP_WRITE_INTERNAL_REGISTER]                       = 1U,
    [OP_COPROCESSOR_READ]                              = 1U,
    [OP_COPROCESSOR_WRITE]                             = 1U,
    [OP_BLOCK_0_READ_ALU]                              = 1U,
    [OP_BLOCK_1_READ_ALU]                              = 1U,
    [OP_BLOCK_2_READ_ALU]                              = 1U,
    [OP_BLOCK_3_READ_ALU]                              = 1U,
    [OP_P_LDB]                                         = 1U,
    [OP_P_TAG_LDB]                                     = 1U,
    [OP_POINTER_PLUS]                                  = 1U,
    [OP_POINTER_DIFFERENCE]                            = 1U,
    [OP_STORE_CONDITIONAL]                             = 1U,
    [OP_MEMORY_WRITE]                                  = 1U,
    [OP_P_STORE_CONTENTS]                              = 1U,
    [OP_MERGE_CDR_NO_POP]                              = 1U,
    [OP_P_DPB]                                         = 1U,
    [OP_P_TAG_DPB]                                     = 1U,
    [OP_HACK]                                          = 1U,

    /* Stack movement, predicates, branches & loops (54) */
    [OP_ZEROP]                                         = 1U,
    [OP_MINUSP]                                        = 1U,
    [OP_PLUSP]                                         = 1U,
    [OP_TYPE_MEMBER_0]                                 = 1U,
    [OP_TYPE_MEMBER_1]                                 = 1U,
    [OP_TYPE_MEMBER_2]                                 = 1U,
    [OP_TYPE_MEMBER_3]                                 = 1U,
    [OP_TYPE_MEMBER_NO_POP_0]                          = 1U,
    [OP_TYPE_MEMBER_NO_POP_1]                          = 1U,
    [OP_TYPE_MEMBER_NO_POP_2]                          = 1U,
    [OP_TYPE_MEMBER_NO_POP_3]                          = 1U,
    [OP_BRANCH_TRUE]                                   = 1U,
    [OP_BRANCH_TRUE_ELSE_EXTRA_POP]                    = 1U,
    [OP_BRANCH_TRUE_AND_EXTRA_POP]                     = 1U,
    [OP_BRANCH_TRUE_EXTRA_POP]                         = 1U,
    [OP_BRANCH_TRUE_NO_POP]                            = 1U,
    [OP_BRANCH_TRUE_AND_NO_POP]                        = 1U,
    [OP_BRANCH_TRUE_ELSE_NO_POP]                       = 1U,
    [OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP]  = 1U,
    [OP_BRANCH_FALSE]                                  = 1U,
    [OP_BRANCH_FALSE_ELSE_EXTRA_POP]                   = 1U,
    [OP_BRANCH_FALSE_AND_EXTRA_POP]                    = 1U,
    [OP_BRANCH_FALSE_EXTRA_POP]                        = 1U,
    [OP_BRANCH_FALSE_NO_POP]                           = 1U,
    [OP_BRANCH_FALSE_AND_NO_POP]                       = 1U,
    [OP_BRANCH_FALSE_ELSE_NO_POP]                      = 1U,
    [OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP] = 1U,
    [OP_PUSH]                                          = 1U,
    [OP_PUSH_N_NILS]                                   = 1U,
    [OP_PUSH_ADDRESS_SP_RELATIVE]                      = 1U,
    [OP_PUSH_ADDRESS]                                  = 1U,
    [OP_SET_SP_TO_ADDRESS]                             = 1U,
    [OP_SET_SP_TO_ADDRESS_SAVE_TOS]                    = 1U,
    [OP_BRANCH]                                        = 1U,
    [OP_LOOP_DECREMENT_TOS]                            = 1U,
    [OP_STACK_BLT]                                     = 1U,
    [OP_EQUAL_NUMBER]                                  = 1U,
    [OP_LESSP]                                         = 1U,
    [OP_GREATERP]                                      = 1U,
    [OP_EQL]                                           = 1U,
    [OP_EQUAL_NUMBER_NO_POP]                           = 1U,
    [OP_LESSP_NO_POP]                                  = 1U,
    [OP_GREATERP_NO_POP]                               = 1U,
    [OP_EQL_NO_POP]                                    = 1U,
    [OP_EQ]                                            = 1U,
    [OP_LOGTEST]                                       = 1U,
    [OP_EQ_NO_POP]                                     = 1U,
    [OP_LOGTEST_NO_POP]                                = 1U,
    [OP_UNSIGNED_LESSP]                                = 1U,
    [OP_UNSIGNED_LESSP_NO_POP]                         = 1U,
    [OP_POP]                                           = 1U,
    [OP_MOVEM]                                         = 1U,
    [OP_STACK_BLT_ADDRESS]                             = 1U,
    [OP_LOOP_INCREMENT_TOS_LESS_THAN]                  = 1U,

    /* Arithmetic, ALU, bitwise, shifts & field extraction (34) */
    [OP_UNARY_MINUS]                                   = 1U,
    [OP_INCREMENT]                                     = 1U,
    [OP_DECREMENT]                                     = 1U,
    [OP_LDB]                                           = 1U,
    [OP_CHAR_LDB]                                      = 1U,
    [OP_MULTIPLY]                                      = 1U,
    [OP_QUOTIENT]                                      = 1U,
    [OP_CEILING]                                       = 1U,
    [OP_FLOOR]                                         = 1U,
    [OP_TRUNCATE]                                      = 1U,
    [OP_ROUND]                                         = 1U,
    [OP_REMAINDER]                                     = 1U,
    [OP_RATIONAL_QUOTIENT]                             = 1U,
    [OP_MIN]                                           = 1U,
    [OP_MAX]                                           = 1U,
    [OP_ALU]                                           = 1U,
    [OP_LOGAND]                                        = 1U,
    [OP_LOGXOR]                                        = 1U,
    [OP_LOGIOR]                                        = 1U,
    [OP_ROT]                                           = 1U,
    [OP_LSH]                                           = 1U,
    [OP_MULTIPLY_DOUBLE]                               = 1U,
    [OP_LSHC_BIGNUM_STEP]                              = 1U,
    [OP_ASH]                                           = 1U,
    [OP_ADD]                                           = 1U,
    [OP_SUB]                                           = 1U,
    [OP_32_BIT_PLUS]                                   = 1U,
    [OP_32_BIT_DIFFERENCE]                             = 1U,
    [OP_ADD_BIGNUM_STEP]                               = 1U,
    [OP_SUB_BIGNUM_STEP]                               = 1U,
    [OP_MULTIPLY_BIGNUM_STEP]                          = 1U,
    [OP_DIVIDE_BIGNUM_STEP]                            = 1U,
    [OP_DPB]                                           = 1U,
    [OP_CHAR_DPB]                                      = 1U,

    /* Lists, arrays, lexical/instance vars, logic & dispatch (66) */
    [OP_CAR]                                           = 1U,
    [OP_CDR]                                           = 1U,
    [OP_ENDP]                                          = 1U,
    [OP_SETUP_1D_ARRAY]                                = 1U,
    [OP_SETUP_FORCE_1D_ARRAY]                          = 1U,
    [OP_DEREFERENCE]                                   = 1U,
    [OP_LOGIC_TAIL_TEST]                               = 1U,
    [OP_PUSH_LEXICAL_VAR_0]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_1]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_2]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_3]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_4]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_5]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_6]                            = 1U,
    [OP_PUSH_LEXICAL_VAR_7]                            = 1U,
    [OP_GENERIC_DISPATCH]                              = 1U,
    [OP_MESSAGE_DISPATCH]                              = 1U,
    [OP_PUSH_GLOBAL_LOGIC_VARIABLE]                    = 1U,
    [OP_PUSH_LOCAL_LOGIC_VARIABLES]                    = 1U,
    [OP_PUSH_INSTANCE_VARIABLE]                        = 1U,
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE]                = 1U,
    [OP_PUSH_INSTANCE_VARIABLE_ORDERED]                = 1U,
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED]        = 1U,
    [OP_SET_TO_CAR]                                    = 1U,
    [OP_SET_TO_CDR]                                    = 1U,
    [OP_SET_TO_CDR_PUSH_CAR]                           = 1U,
    [OP_RPLACA]                                        = 1U,
    [OP_RPLACD]                                        = 1U,
    [OP_RGETF]                                         = 1U,
    [OP_MEMBER]                                        = 1U,
    [OP_ASSOC]                                         = 1U,
    [OP_UNIFY]                                         = 1U,
    [OP_POP_LEXICAL_VAR_0]                             = 1U,
    [OP_POP_LEXICAL_VAR_1]                             = 1U,
    [OP_POP_LEXICAL_VAR_2]                             = 1U,
    [OP_POP_LEXICAL_VAR_3]                             = 1U,
    [OP_POP_LEXICAL_VAR_4]                             = 1U,
    [OP_POP_LEXICAL_VAR_5]                             = 1U,
    [OP_POP_LEXICAL_VAR_6]                             = 1U,
    [OP_POP_LEXICAL_VAR_7]                             = 1U,
    [OP_MOVEM_LEXICAL_VAR_0]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_1]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_2]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_3]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_4]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_5]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_6]                           = 1U,
    [OP_MOVEM_LEXICAL_VAR_7]                           = 1U,
    [OP_ASET_1]                                        = 1U,
    [OP_ALLOCATE_LIST_BLOCK]                           = 1U,
    [OP_AREF_1]                                        = 1U,
    [OP_ALOC_1]                                        = 1U,
    [OP_STORE_ARRAY_LEADER]                            = 1U,
    [OP_ALLOCATE_STRUCTURE_BLOCK]                      = 1U,
    [OP_ARRAY_LEADER]                                  = 1U,
    [OP_ALOC_LEADER]                                   = 1U,
    [OP_POP_INSTANCE_VARIABLE]                         = 1U,
    [OP_MOVEM_INSTANCE_VARIABLE]                       = 1U,
    [OP_POP_INSTANCE_VARIABLE_ORDERED]                 = 1U,
    [OP_MOVEM_INSTANCE_VARIABLE_ORDERED]               = 1U,
    [OP_INSTANCE_REF]                                  = 1U,
    [OP_INSTANCE_SET]                                  = 1U,
    [OP_INSTANCE_LOC]                                  = 1U,
    [OP_SET_TAG]                                       = 1U,
    [OP_FAST_AREF_1]                                   = 1U,
    [OP_FAST_ASET_1]                                   = 1U,
};

/*
 * 64-bit legality bitmask for fullword inline constants (matches ivory_is_fullword_constant()).
 */
static const uint64_t K_FW_CONST_DTP_MASK =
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

static const uint64_t K_AVX512_NON_NULL_PTR_DTP_MASK =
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

/*
 * Bit-select tables for 4-instruction vpshufbitqmb PHT hash (ivory_pht_hash_avx512).
 * Index 32 selects bit 32 of zero-extended (uint64_t)vma, which is always 0.
 */
static const uint8_t k_pht_hash_a[32] __attribute__((aligned(32))) = {
    32, 32, 32,                 /* h<2:0>   = 0              */
    27, 28, 29, 30, 31,         /* h<7:3>   = vma<31:27>     */
    13, 14, 15, 16, 17, 18, 19, /* h<14:8>  = vma<19:13>     */
    16, 17, 18, 19, 20,         /* h<19:15> = vma<20:16>     */
    25, 26, 27,                 /* h<22:20> = vma<27:25>     */
    21, 22, 23,                 /* h<25:23> = vma<23:21>     */
    32, 32, 32, 32, 32, 32      /* h<31:26> = 0              */
};

static const uint8_t k_pht_hash_b[32] __attribute__((aligned(32))) = {
    32, 32, 32,                 /* h<2:0>   = 0              */
    12, 11, 10,  9,  8,         /* h<7:3>   = rev(vma<12:8>) */
    20,                         /* h<8>     = vma<20>        */
    22, 21,                     /* h<10:9>  = {vma<21>,22}   */
    26, 25, 24, 23,             /* h<14:11> = rev(vma<26:23>)*/
    12, 11, 10,  9,  8,         /* h<19:15> = rev(vma<12:8>) */
    13, 14, 15,                 /* h<22:20> = vma<15:13>     */
    31, 30, 29,                 /* h<25:23> = rev(vma<31:29>)*/
    32, 32, 32, 32, 32, 32      /* h<31:26> = 0              */
};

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

static IVORY_BASELINE_X64 bool cpu_detect_zen4_avx512(void) {
    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    unsigned int max_leaf = __get_cpuid_max(0U, NULL);
    if (max_leaf < 7U) {
        return false;
    }

    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return false;
    }
    /* Require XSAVE (bit 26) and OSXSAVE (bit 27) before executing XGETBV */
    if ((ecx & ((1U << 26) | (1U << 27))) != ((1U << 26) | (1U << 27))) {
        return false;
    }

    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    /* Verify OS saves XMM (1), YMM (2), opmask (5), ZMM_Hi256 (6), Hi16_ZMM (7) */
    if ((xcr0_lo & UINT32_C(0xE6)) != UINT32_C(0xE6)) {
        return false;
    }

    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* EBX: BMI1(3), BMI2(8), AVX512F(16), AVX512DQ(17), AVX512BW(30), AVX512VL(31) */
    const uint32_t req_ebx = (1U << 3) | (1U << 8) | (1U << 16) | (1U << 17) |
                             (1U << 30) | (1U << 31);
    /* ECX: AVX512_VBMI(1), AVX512_VBMI2(6), AVX512_BITALG(12) */
    const uint32_t req_ecx = (1U << 1) | (1U << 6) | (1U << 12);

    return ((ebx & req_ebx) == req_ebx) && ((ecx & req_ecx) == req_ecx);
}

IVORY_BASELINE_X64 uint8_t ivory_host_select_decode_tier(void) {
    if (cpu_detect_zen4_avx512()) {
        return (uint8_t)IVORY_ACCEL_AVX512_C;
    }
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
        if (strcmp(env, "avx2_c") == 0 || strcmp(env, "v3_c") == 0) {
            return cpu_detect_x64_v3() ? (uint8_t)IVORY_ACCEL_AVX2_C
                                       : (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "avx2") == 0 || strcmp(env, "v3") == 0) {
            return cpu_detect_x64_v3() ? (uint8_t)IVORY_ACCEL_AVX2_ASM
                                       : (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "avx512_c") == 0) {
            if (cpu_detect_zen4_avx512()) {
                return (uint8_t)IVORY_ACCEL_AVX512_C;
            }
            if (cpu_detect_x64_v3()) {
                return (uint8_t)IVORY_ACCEL_AVX2_C;
            }
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "avx512") == 0) {
            if (cpu_detect_zen4_avx512()) {
                return (uint8_t)IVORY_ACCEL_AVX512_ASM;
            }
            if (cpu_detect_x64_v3()) {
                return (uint8_t)IVORY_ACCEL_AVX2_ASM;
            }
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "jit") == 0 || strcmp(env, "auto") == 0) {
            if (cpu_detect_x64_v3() && ivory_jit_probe_wx()) {
                return (uint8_t)IVORY_ACCEL_JIT_X64;
            }
            if (cpu_detect_zen4_avx512()) {
                return (uint8_t)IVORY_ACCEL_AVX512_ASM;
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
    if (cpu_detect_zen4_avx512()) {
        return (uint8_t)IVORY_ACCEL_AVX512_ASM;
    }
    if (cpu_detect_x64_v3()) {
        return (uint8_t)IVORY_ACCEL_AVX2_ASM;
    }
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

uint32_t ivory_pht_hash_avx512(uint32_t vma) {
    __m256i v = _mm256_set1_epi64x((long long)(uint64_t)vma);
    __mmask32 ma = _mm256_bitshuffle_epi64_mask(v, _mm256_load_si256((const __m256i *)k_pht_hash_a));
    __mmask32 mb = _mm256_bitshuffle_epi64_mask(v, _mm256_load_si256((const __m256i *)k_pht_hash_b));
    return (uint32_t)_kxor_mask32(ma, mb);
}

int ivory_pht_probe_bucket_avx512(const IvoryWord *bucket, uint32_t vpn,
                                  uint32_t *out_lane_idx, IvoryPhtEntry *out_entry) {
    if (!bucket) {
        return 0;
    }
    __m512i vbucket = _mm512_loadu_si512((const __m512i *)bucket);
    __m512i vmask   = _mm512_set1_epi64((long long)UINT64_C(0x00000000FFFFFF00));
    __m512i vtarget = _mm512_set1_epi64((long long)((uint64_t)(vpn & UINT32_C(0x00FFFFFF)) << 8));
    __m512i vpns    = _mm512_and_si512(vbucket, vmask);
    __mmask8 hit    = _mm512_mask_cmpeq_epi64_mask((__mmask8)0x55U, vpns, vtarget);

    if (hit != 0U) {
        uint32_t bit_idx = (uint32_t)__builtin_ctz((unsigned)hit); /* 0, 2, 4, or 6 */
        if (out_lane_idx) {
            *out_lane_idx = bit_idx >> 1;
        }
        if (out_entry) {
            out_entry->pht0.raw = bucket[bit_idx].raw & IVORY_WORD_MASK;
            out_entry->pht1.raw = bucket[bit_idx + 1U].raw & IVORY_WORD_MASK;
        }
        return 1;
    }

    IvoryPhtEntry last;
    last.pht0.raw = bucket[6].raw & IVORY_WORD_MASK;
    return (last.pht0.bits.end_collision_chain != 0U) ? 2 : 0;
}

void ivory_decode_page_avx512(IvoryDecodedPage *dp, uint32_t ppn_tag,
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

    /* 4 ZMM register-resident 256-byte implemented-opcode LUT (VBMI permutex2var_epi8) */
    const __m512i v_lut0 = _mm512_load_si512((const __m512i *)&k_avx512_impl_op[0]);
    const __m512i v_lut1 = _mm512_load_si512((const __m512i *)&k_avx512_impl_op[64]);
    const __m512i v_lut2 = _mm512_load_si512((const __m512i *)&k_avx512_impl_op[128]);
    const __m512i v_lut3 = _mm512_load_si512((const __m512i *)&k_avx512_impl_op[192]);

    const __m512i v_word_mask  = _mm512_set1_epi64((long long)IVORY_WORD_MASK);
    const __m512i v_hw_mask    = _mm512_set1_epi64((long long)IVORY_HALFWORD_MASK);
    const __m512i v_ptr_mask   = _mm512_set1_epi64((long long)IVORY_POINTER_MASK);
    const __m512i v_63         = _mm512_set1_epi64(63);
    const __m512i v_3          = _mm512_set1_epi64(3);
    const __m512i v_2          = _mm512_set1_epi64(2);
    const __m512i v_1          = _mm512_set1_epi64(1);
    const __m512i v_0          = _mm512_setzero_si512();
    const __m512i v_0xFF       = _mm512_set1_epi64(0xFF);
    const __m512i v_0x100      = _mm512_set1_epi64(0x100);
    const __m512i v_0x80_b     = _mm512_set1_epi8((char)0x80);
    const __m512i v_48         = _mm512_set1_epi64(060); /* packed DTP threshold */
    const __m512i v_40         = _mm512_set1_epi64(050); /* call starter threshold */
    const __m512i v_evcp       = _mm512_set1_epi64((long long)DTP_EXTERNAL_VALUE_CELL_POINTER);
    const __m512i v_fw_const_m = _mm512_set1_epi64((long long)K_FW_CONST_DTP_MASK);

    const __m512i v_op_entry_acc = _mm512_set1_epi64((long long)OP_ENTRY_REST_ACCEPTED);
    const __m512i v_op_entry_not = _mm512_set1_epi64((long long)OP_ENTRY_REST_NOT_ACCEPTED);
    const __m512i v_op_push      = _mm512_set1_epi64((long long)OP_PUSH);
    const __m512i v_op_pop       = _mm512_set1_epi64((long long)OP_POP);
    const __m512i v_op_movem     = _mm512_set1_epi64((long long)OP_MOVEM);

    /* Stride constants pre-shifted into slot bits <23:16> */
    const __m512i v_str_p1 = _mm512_set1_epi64((long long)(UINT64_C(0x01) << 16));
    const __m512i v_str_p2 = _mm512_set1_epi64((long long)(UINT64_C(0x02) << 16));
    const __m512i v_str_p3 = _mm512_set1_epi64((long long)(UINT64_C(0x03) << 16));
    const __m512i v_str_m1 = _mm512_set1_epi64((long long)(UINT64_C(0xFF) << 16));

    /* Handler ID constants (bits <15:0>) */
    const __m512i v_h_fw_const    = _mm512_set1_epi64((long long)HANDLER_FW_PUSH_CONST);
    const __m512i v_h_fw_evcp     = _mm512_set1_epi64((long long)HANDLER_FW_PUSH_EVCP);
    const __m512i v_h_fw_call_b   = _mm512_set1_epi64((long long)(HANDLER_FW_CALL_COMPILED_EVEN - DTP_CALL_COMPILED_EVEN));
    const __m512i v_h_trap_fence  = _mm512_set1_epi64((long long)HANDLER_TRAP_FENCE);
    const __m512i v_h_trap_odd    = _mm512_set1_epi64((long long)HANDLER_TRAP_ODD_FULLWORD);
    const __m512i v_h_trap_ill    = _mm512_set1_epi64((long long)HANDLER_TRAP_ILLEGAL_FULLWORD);
    const __m512i v_h_trap_unimp  = _mm512_set1_epi64((long long)HANDLER_TRAP_UNIMP_OPCODE);
    const __m512i v_h_trap_tt     = _mm512_set1_epi64((long long)HANDLER_TRAP_FETCH_TRANSPORT);
    const __m512i v_h_push_fp     = _mm512_set1_epi64((long long)HANDLER_PUSH_FP);
    const __m512i v_h_push_sp_pop = _mm512_set1_epi64((long long)HANDLER_PUSH_SP_POP);
    const __m512i v_h_pop_fp      = _mm512_set1_epi64((long long)HANDLER_POP_FP);
    const __m512i v_h_movem_fp    = _mm512_set1_epi64((long long)HANDLER_MOVEM_FP);

    const bool tt_active         = (ppn_tag & IVORY_DCACHE_TT_FLAG) != 0U;
    const bool z0_all_old        = (zone_oldspace & 1U) != 0U;
    const __m512i v_ptr_dtp_m    = _mm512_set1_epi64((long long)K_AVX512_NON_NULL_PTR_DTP_MASK);
    const __m512i v_zone_os      = _mm512_set1_epi64((long long)(uint64_t)zone_oldspace);
    const __m512i v_eph_os       = _mm512_set1_epi64((long long)(uint64_t)ephemeral_oldspace);
    const __m512i v_31           = _mm512_set1_epi64(31);

    /* Interleave indices for merging 8 Even + 8 Odd 64-bit slots -> 16 contiguous slots */
    const __m512i v_int_lo = _mm512_setr_epi64(0, 8, 1, 9, 2, 10, 3, 11);
    const __m512i v_int_hi = _mm512_setr_epi64(4, 12, 5, 13, 6, 14, 7, 15);

    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);

    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w += 8U) {
        __m512i vwords = _mm512_and_si512(_mm512_loadu_si512((const __m512i *)&raw_page[w]),
                                          v_word_mask);

        __m512i v_seq = _mm512_srli_epi64(vwords, 38);
        __m512i v_dtp = _mm512_and_si512(_mm512_srli_epi64(vwords, 32), v_63);
        __m512i v_hwe = _mm512_and_si512(vwords, v_hw_mask);
        __m512i v_hwo = _mm512_and_si512(_mm512_srli_epi64(vwords, 18), v_hw_mask);
        __m512i v_ope = _mm512_srli_epi64(v_hwe, 10);
        __m512i v_opo = _mm512_srli_epi64(v_hwo, 10);

        __mmask8 m_fence  = _mm512_cmpeq_epi64_mask(v_seq, v_1);
        __mmask8 m_cdr2   = _mm512_cmpeq_epi64_mask(v_seq, v_2);
        __mmask8 m_cdr3   = _mm512_cmpeq_epi64_mask(v_seq, v_3);
        __mmask8 m_packed = _mm512_cmpge_epu64_mask(v_dtp, v_48);

        __mmask8 m_packed_ok = (__mmask8)(m_packed & ~m_fence);
        __mmask8 m_fw_ok     = (__mmask8)(~m_packed & ~m_fence);

        /* Lookup all 16 opcodes (8 Even + 8 Odd) via 4-ZMM VBMI permutex2var_epi8 */
        __m512i v_op_idx = _mm512_or_si512(v_ope, _mm512_slli_epi64(v_opo, 8));
        __m512i v_imp_lo = _mm512_permutex2var_epi8(v_lut0, v_op_idx, v_lut1);
        __m512i v_imp_hi = _mm512_permutex2var_epi8(v_lut2, v_op_idx, v_lut3);
        __mmask64 m_hi   = _mm512_test_epi8_mask(v_op_idx, v_0x80_b);
        __m512i v_imp    = _mm512_mask_mov_epi8(v_imp_lo, m_hi, v_imp_hi);

        __mmask8 m_e_imp = _mm512_test_epi64_mask(v_imp, v_1);
        __mmask8 m_o_imp = _mm512_test_epi64_mask(v_imp, v_0x100);

        /* Packed strides (pre-shifted into bits <23:16>) */
        __m512i v_estr = _mm512_mask_mov_epi64(_mm512_mask_mov_epi64(v_str_p1, m_cdr3, v_str_p2),
                                               m_cdr2, v_str_m1);
        __m512i v_ostr = _mm512_mask_mov_epi64(_mm512_mask_mov_epi64(v_str_p1, m_cdr3, v_str_p3),
                                               m_cdr2, v_str_m1);

        /* --- Build Packed Even slot (+ Wave 3.2 addressing-mode specialization) --- */
        __m512i v_mode_e   = _mm512_and_si512(_mm512_srli_epi64(v_hwe, 8), v_3);
        __m512i v_off_e    = _mm512_and_si512(v_hwe, v_0xFF);
        __mmask8 m_sp_e    = (__mmask8)(_mm512_cmpeq_epi64_mask(v_mode_e, v_2) &
                                        _mm512_cmpeq_epi64_mask(v_off_e, v_0));
        __mmask8 m_ea_e    = (__mmask8)(_mm512_cmplt_epu64_mask(v_mode_e, v_3) & ~m_sp_e);
        __mmask8 m_push_e  = _mm512_cmpeq_epi64_mask(v_ope, v_op_push);
        __mmask8 m_pop_e   = (__mmask8)(_mm512_cmpeq_epi64_mask(v_ope, v_op_pop) & m_ea_e);
        __mmask8 m_movem_e = (__mmask8)(_mm512_cmpeq_epi64_mask(v_ope, v_op_movem) & m_ea_e);

        /* Pre-pair ENTRY (0176/0177) max_args = hw_o & 0xFF into aux */
        __mmask8 m_entry = (__mmask8)(_mm512_cmpeq_epi64_mask(v_ope, v_op_entry_acc) |
                                      _mm512_cmpeq_epi64_mask(v_ope, v_op_entry_not));
        __m512i v_aux_e  = _mm512_mask_mov_epi64(v_mode_e, m_entry,
                                                 _mm512_and_si512(v_hwo, v_0xFF));
        __mmask8 m_e_unimp = (__mmask8)(m_packed_ok & ~m_e_imp);
        __m512i v_hid_e  = _mm512_mask_add_epi64(v_ope, m_push_e, v_h_push_fp, v_mode_e);
        v_hid_e          = _mm512_mask_mov_epi64(v_hid_e, (__mmask8)(m_push_e & m_sp_e), v_h_push_sp_pop);
        v_hid_e          = _mm512_mask_add_epi64(v_hid_e, m_pop_e, v_h_pop_fp, v_mode_e);
        v_hid_e          = _mm512_mask_add_epi64(v_hid_e, m_movem_e, v_h_movem_fp, v_mode_e);
        v_hid_e          = _mm512_mask_mov_epi64(v_hid_e, m_e_unimp, v_h_trap_unimp);
        v_aux_e          = _mm512_mask_mov_epi64(v_aux_e, m_e_unimp, v_ope);
        __m512i v_even   = _mm512_or_si512(
            _mm512_or_si512(v_hid_e, v_estr),
            _mm512_or_si512(_mm512_slli_epi64(v_aux_e, 24), _mm512_slli_epi64(v_hwe, 32)));

        /* --- Build Packed Odd slot (+ Wave 3.2 addressing-mode specialization) --- */
        __m512i v_mode_o   = _mm512_and_si512(_mm512_srli_epi64(v_hwo, 8), v_3);
        __m512i v_off_o    = _mm512_and_si512(v_hwo, v_0xFF);
        __mmask8 m_sp_o    = (__mmask8)(_mm512_cmpeq_epi64_mask(v_mode_o, v_2) &
                                        _mm512_cmpeq_epi64_mask(v_off_o, v_0));
        __mmask8 m_ea_o    = (__mmask8)(_mm512_cmplt_epu64_mask(v_mode_o, v_3) & ~m_sp_o);
        __mmask8 m_push_o  = _mm512_cmpeq_epi64_mask(v_opo, v_op_push);
        __mmask8 m_pop_o   = (__mmask8)(_mm512_cmpeq_epi64_mask(v_opo, v_op_pop) & m_ea_o);
        __mmask8 m_movem_o = (__mmask8)(_mm512_cmpeq_epi64_mask(v_opo, v_op_movem) & m_ea_o);

        __mmask8 m_o_unimp = (__mmask8)(m_packed_ok & ~m_o_imp);
        __m512i v_hid_o  = _mm512_mask_add_epi64(v_opo, m_push_o, v_h_push_fp, v_mode_o);
        v_hid_o          = _mm512_mask_mov_epi64(v_hid_o, (__mmask8)(m_push_o & m_sp_o), v_h_push_sp_pop);
        v_hid_o          = _mm512_mask_add_epi64(v_hid_o, m_pop_o, v_h_pop_fp, v_mode_o);
        v_hid_o          = _mm512_mask_add_epi64(v_hid_o, m_movem_o, v_h_movem_fp, v_mode_o);
        v_hid_o          = _mm512_mask_mov_epi64(v_hid_o, m_o_unimp, v_h_trap_unimp);
        __m512i v_aux_o  = _mm512_mask_mov_epi64(v_mode_o, m_o_unimp, v_opo);
        __m512i v_odd    = _mm512_or_si512(
            _mm512_or_si512(v_hid_o, v_ostr),
            _mm512_or_si512(_mm512_slli_epi64(v_aux_o, 24), _mm512_slli_epi64(v_hwo, 32)));

        /* --- Overlay Fullword slots (m_fw_ok) --- */
        if (m_fw_ok != 0U) {
            __mmask8 m_fw_call = (__mmask8)(_mm512_cmpge_epu64_mask(v_dtp, v_40) & m_fw_ok);
            __mmask8 m_fw_evcp = (__mmask8)(_mm512_cmpeq_epi64_mask(v_dtp, v_evcp) & m_fw_ok);
            __mmask8 m_fw_cbit = _mm512_test_epi64_mask(_mm512_srlv_epi64(v_fw_const_m, v_dtp), v_1);
            __mmask8 m_fw_const = (__mmask8)(m_fw_cbit & m_fw_ok);
            __mmask8 m_fw_ill   = (__mmask8)(m_fw_ok & ~(m_fw_call | m_fw_evcp | m_fw_const));

            __m512i v_fw_hid = v_h_trap_ill;
            v_fw_hid = _mm512_mask_mov_epi64(v_fw_hid, m_fw_const, v_h_fw_const);
            v_fw_hid = _mm512_mask_mov_epi64(v_fw_hid, m_fw_evcp, v_h_fw_evcp);
            v_fw_hid = _mm512_mask_mov_epi64(v_fw_hid, m_fw_call,
                                             _mm512_add_epi64(v_dtp, v_h_fw_call_b));

            __m512i v_fw_str = _mm512_mask_mov_epi64(v_str_p2, m_cdr2, v_str_m1);
            v_fw_str = _mm512_mask_mov_epi64(v_fw_str, m_fw_ill, v_0);

            __m512i v_payload = _mm512_and_si512(vwords, v_ptr_mask);
            __m512i v_dtp_aux = _mm512_slli_epi64(v_dtp, 24);
            __m512i v_fw_even = _mm512_or_si512(
                _mm512_or_si512(v_fw_hid, v_fw_str),
                _mm512_or_si512(v_dtp_aux, _mm512_slli_epi64(v_payload, 32)));
            __m512i v_fw_odd  = _mm512_or_si512(v_h_trap_odd, v_dtp_aux);

            v_even = _mm512_mask_mov_epi64(v_even, m_fw_ok, v_fw_even);
            v_odd  = _mm512_mask_mov_epi64(v_odd,  m_fw_ok, v_fw_odd);
        }

        /* --- Overlay Fence slots (CDR=1: overrides both packed & fullword) --- */
        if (m_fence != 0U) {
            __m512i v_fence_slot = _mm512_or_si512(v_h_trap_fence, _mm512_slli_epi64(v_dtp, 24));
            v_even = _mm512_mask_mov_epi64(v_even, m_fence, v_fence_slot);
            v_odd  = _mm512_mask_mov_epi64(v_odd,  m_fence, v_fence_slot);
        }

        /* --- Overlay Fetch Transport Trap slots (highest priority, matches cpu_step_internal) --- */
        if (tt_active) {
            __mmask8 m_non_packed = (__mmask8)(~m_packed);
            if (m_non_packed != 0U) {
                __mmask8 m_ptr = (__mmask8)(
                    _mm512_test_epi64_mask(_mm512_srlv_epi64(v_ptr_dtp_m, v_dtp), v_1) &
                    m_non_packed);
                if (m_ptr != 0U) {
                    __m512i v_ptr   = _mm512_and_si512(vwords, v_ptr_mask);
                    __m512i v_zone  = _mm512_srli_epi64(v_ptr, 27);
                    __mmask8 m_z31  = _mm512_cmpeq_epi64_mask(v_zone, v_31);
                    __mmask8 m_z0   = _mm512_cmpeq_epi64_mask(v_zone, v_0);
                    __mmask8 m_zold = _mm512_test_epi64_mask(
                        _mm512_srlv_epi64(v_zone_os, v_zone), v_1);
                    __mmask8 m_eph;
                    if (z0_all_old) {
                        m_eph = (__mmask8)0xFFU;
                    } else {
                        __m512i v_level = _mm512_and_si512(_mm512_srli_epi64(v_ptr, 21), v_31);
                        __m512i v_half  = _mm512_and_si512(_mm512_srli_epi64(v_ptr, 26), v_1);
                        __m512i v_ebit  = _mm512_and_si512(_mm512_srlv_epi64(v_eph_os, v_level), v_1);
                        m_eph = _mm512_cmpeq_epi64_mask(v_ebit, v_half);
                    }
                    __mmask8 m_old = (__mmask8)((~m_z31) & ((m_z0 & m_eph) | ((~m_z0) & m_zold)));
                    __mmask8 m_tt  = (__mmask8)(m_ptr & m_old);
                    if (m_tt != 0U) {
                        __m512i v_tt_slot = _mm512_or_si512(v_h_trap_tt,
                                                            _mm512_slli_epi64(v_dtp, 24));
                        v_even = _mm512_mask_mov_epi64(v_even, m_tt, v_tt_slot);
                        v_odd  = _mm512_mask_mov_epi64(v_odd,  m_tt, v_tt_slot);
                    }
                }
            }
        }

        /* Interleave 8 Even + 8 Odd slots -> 16 contiguous IvoryDecodedSlots (2 x 64B stores) */
        __m512i v_out0 = _mm512_permutex2var_epi64(v_even, v_int_lo, v_odd);
        __m512i v_out1 = _mm512_permutex2var_epi64(v_even, v_int_hi, v_odd);
        _mm512_storeu_si512((__m512i *)&slots[2U * w],      v_out0);
        _mm512_storeu_si512((__m512i *)&slots[2U * w + 8U], v_out1);
    }

    ivory_decode_fuse_superinsns(dp);
}

#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

uint8_t ivory_host_select_decode_tier(void) {
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

uint8_t ivory_host_select_tier(void) {
    return (uint8_t)IVORY_ACCEL_PORTABLE64;
}

uint32_t ivory_pht_hash_avx512(uint32_t vma) {
    return ivory_pht_hash(vma);
}

int ivory_pht_probe_bucket_avx512(const IvoryWord *bucket, uint32_t vpn,
                                  uint32_t *out_lane_idx, IvoryPhtEntry *out_entry) {
    if (!bucket) {
        return 0;
    }
    uint32_t target_vpn = vpn & UINT32_C(0x00FFFFFF);
    for (uint32_t i = 0U; i < 4U; i++) {
        IvoryPhtEntry entry;
        entry.pht0.raw = bucket[i * 2U].raw & IVORY_WORD_MASK;
        if ((uint32_t)entry.pht0.bits.vpn == target_vpn) {
            entry.pht1.raw = bucket[i * 2U + 1U].raw & IVORY_WORD_MASK;
            if (out_lane_idx) {
                *out_lane_idx = i;
            }
            if (out_entry) {
                *out_entry = entry;
            }
            return 1;
        }
        if (i == 3U && entry.pht0.bits.end_collision_chain != 0U) {
            return 2;
        }
    }
    return 0;
}

void ivory_decode_page_avx512(IvoryDecodedPage *dp, uint32_t ppn_tag,
                              const IvoryWord *raw_page,
                              uint32_t zone_oldspace,
                              uint32_t ephemeral_oldspace) {
    ivory_decode_page_scalar(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
}

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
