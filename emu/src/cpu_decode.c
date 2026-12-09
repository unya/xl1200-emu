/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_decode.c — Decoded Instruction Page Cache (IvoryDcache) & Scalar Decoder
 *
 * Pure leaf compilation unit (zero dependencies on cpu.c, mem.c, or core_api.c)
 * so test_mem, test_cpu_core, and libivory_core.so all link cleanly with zero
 * mutable static globals (.data == 0, .bss == 0).
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - docs/cpu-acceleration-plan.md
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 */

#include "emu_os.h"
#include "ivory_emu.h"
#include "ivory_jit_x64.h"

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define DC_LIKELY(x)   __builtin_expect(!!(x), 1)
#define DC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define DC_LIKELY(x)   (x)
#define DC_UNLIKELY(x) (x)
#endif

/*
 * Exact 1:1 mirror of the 219 implemented packed opcodes routed in cpu.c.
 * Unlisted opcodes decode to HANDLER_TRAP_UNIMP_OPCODE (post-trap to
 * IVORY_TRAP_INSTR_EXCEPTION_BASE + op).
 */
static const uint8_t k_implemented_opcode[256] = {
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

#define K_DC_NON_NULL_POINTER_DTP_MASK (                    \
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |     \
    (UINT64_C(1) << DTP_HEADER_P)                     |     \
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |     \
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |     \
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |     \
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |     \
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |     \
    (UINT64_C(1) << DTP_BIGNUM)                       |     \
    (UINT64_C(1) << DTP_BIG_RATIO)                    |     \
    (UINT64_C(1) << DTP_COMPLEX)                      |     \
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |     \
    (UINT64_C(1) << DTP_INSTANCE)                     |     \
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |     \
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |     \
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |     \
    (UINT64_C(1) << DTP_NIL)                          |     \
    (UINT64_C(1) << DTP_LIST)                         |     \
    (UINT64_C(1) << DTP_ARRAY)                        |     \
    (UINT64_C(1) << DTP_STRING)                       |     \
    (UINT64_C(1) << DTP_SYMBOL)                       |     \
    (UINT64_C(1) << DTP_LOCATIVE)                     |     \
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |     \
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |     \
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |     \
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |     \
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |     \
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |     \
    (UINT64_C(1) << DTP_EVEN_PC)                      |     \
    (UINT64_C(1) << DTP_ODD_PC)                       |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |     \
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |     \
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH)              \
)

static inline bool dc_is_oldspace_vma(uint32_t zone_oldspace,
                                      uint32_t ephemeral_oldspace,
                                      uint32_t ptr) {
    uint32_t zone = (ptr >> 27) & 0x1FU;
    if (zone == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        return false;
    }
    if (zone == IVORY_EPHEMERAL_ZONE) {
        if ((zone_oldspace & 1U) != 0U) {
            return true;
        }
        uint32_t level = (ptr >> 21) & 0x1FU;
        uint32_t half = (ptr >> 26) & 1U;
        return ((ephemeral_oldspace >> level) & 1U) == half;
    }
    return ((zone_oldspace >> zone) & 1U) != 0U;
}

static inline uint16_t dc_specialize_packed_hid(uint8_t op, uint32_t hw) {
    uint32_t mode = (hw >> 8) & 0x03U;
    uint32_t off  = hw & 0xFFU;
    if (op == OP_PUSH) {
        return (uint16_t)((mode == IVORY_ADDR_SP && off == 0U)
                              ? HANDLER_PUSH_SP_POP
                              : (HANDLER_PUSH_FP + mode));
    }
    if (op == OP_POP) {
        if (mode < IVORY_ADDR_SP || (mode == IVORY_ADDR_SP && off != 0U)) {
            return (uint16_t)(HANDLER_POP_FP + mode);
        }
    } else if (op == OP_MOVEM) {
        if (mode < IVORY_ADDR_SP || (mode == IVORY_ADDR_SP && off != 0U)) {
            return (uint16_t)(HANDLER_MOVEM_FP + mode);
        }
    }
    return (uint16_t)(HANDLER_OP_BASE + op);
}

static inline void dc_plru_touch(uint8_t *plru, uint32_t way) {
    uint8_t b = *plru;
    switch (way) {
    case 0U: b = (uint8_t)((b | 0x01U) | 0x02U); break;
    case 1U: b = (uint8_t)((b | 0x01U) & ~0x02U); break;
    case 2U: b = (uint8_t)((b & ~0x01U) | 0x04U); break;
    default: b = (uint8_t)((b & ~0x01U) & ~0x04U); break;
    }
    *plru = b;
}

static inline uint32_t dc_plru_victim(uint8_t b) {
    if ((b & 0x01U) == 0U) {
        return (b & 0x02U) ? 1U : 0U;
    }
    return (b & 0x04U) ? 3U : 2U;
}

IvoryDcache *ivory_dcache_init(void) {
    IvoryDcache *dcache = (IvoryDcache *)emu_aligned_alloc(64U, sizeof(IvoryDcache));
    if (!dcache) {
        return NULL;
    }
    dcache->inval_epoch = 0U;
    dcache->cached_zone_oldspace = 0U;
    dcache->cached_ephemeral_oldspace = 0U;
    dcache->next_zero_epoch = UINT64_C(0x8000000000000000);
    dcache->jit = NULL;
    ivory_dcache_flush(dcache);
    return dcache;
}

void ivory_dcache_destroy(IvoryDcache *dcache) {
    if (dcache != NULL && dcache->jit != NULL) {
        ivory_jit_destroy(dcache->jit);
        dcache->jit = NULL;
    }
    emu_aligned_free(dcache);
}

static uint8_t dc_scan_tt_fw_flags(uint32_t ppn_tag, const IvoryWord *raw_page) {
    if ((ppn_tag & IVORY_DCACHE_TT_FLAG) == 0U) {
        return 0U;
    }
    uint8_t flags = 0U;
    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w++) {
        uint64_t raw = raw_page[w].raw;
        uint32_t dtp = (uint32_t)((raw >> 32) & 0x3FU);
        if (dtp < 060U && (((K_DC_NON_NULL_POINTER_DTP_MASK >> dtp) & UINT64_C(1)) != 0U)) {
            uint32_t zone = (uint32_t)((raw >> 27) & 0x1FU);
            if (zone != IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
                flags |= IVORY_DCACHE_FW_ZONE_PTR;
                if (zone == IVORY_EPHEMERAL_ZONE) {
                    flags |= IVORY_DCACHE_FW_EPH_PTR;
                    break;
                }
            }
        }
    }
    return flags;
}

void ivory_dcache_flush(IvoryDcache *dcache) {
    if (!dcache) {
        return;
    }
    memset(dcache->ppn_tags, 0xFF, sizeof(dcache->ppn_tags));
    memset(dcache->plru, 0, sizeof(dcache->plru));
    memset(dcache->tt_fw_flags, 0, sizeof(dcache->tt_fw_flags));
    dcache->accel_tier = ivory_host_select_tier();
    dcache->decode_tier = ivory_host_select_decode_tier();
    dcache->core_cookie = (uintptr_t)&ivory_dcache_flush;
    dcache->inval_epoch++;
    dcache->asm_l0_gen = 1U;
    dcache->asm_l0_inval_epoch = dcache->inval_epoch;
    dcache->asm_l0_code_map_epoch = UINT64_MAX;
    if (dcache->jit != NULL) {
        ivory_jit_flush(dcache->jit);
    }
    for (uint32_t i = 0U; i < IVORY_ASM_L0_PAGES_COUNT; i++) {
        dcache->asm_l0[i].vpn = UINT32_MAX;
        dcache->asm_l0[i].gen = 0U;
        dcache->asm_l0[i].dpage = NULL;
    }
    for (uint32_t i = 0U; i < IVORY_IC_L0_PAGES_COUNT; i++) {
        dcache->ic_l0[i].vpn = UINT32_MAX;
        dcache->ic_l0[i].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        dcache->ic_l0[i].epoch = UINT64_MAX;
        dcache->ic_l0[i].page = NULL;
    }
    for (uint32_t i = 0U; i < IVORY_DCACHE_PAGES; i++) {
        dcache->pages[i].raw_page = NULL;
        dcache->pages[i].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        dcache->pages[i].lru_bit = 0U;
    }
}

bool ivory_dcache_invalidate_oldspace(IvoryDcache *dcache, bool zone_changed, bool eph_changed) {
    if (!dcache || (!zone_changed && !eph_changed)) {
        return false;
    }
    uint8_t mask = (uint8_t)((zone_changed ? IVORY_DCACHE_FW_ZONE_PTR : 0U) |
                             (eph_changed  ? IVORY_DCACHE_FW_EPH_PTR  : 0U));
    uint32_t mask32 = (uint32_t)mask * UINT32_C(0x01010101);
    bool invalidated_any = false;
    for (uint32_t set = 0U; set < IVORY_DCACHE_SETS; set++) {
        uint8_t *fwf = dcache->tt_fw_flags[set];
        uint32_t set_flags = 0U;
        memcpy(&set_flags, fwf, sizeof(set_flags));
        if ((set_flags & mask32) == 0U) {
            continue;
        }
        uint32_t *tags = dcache->ppn_tags[set];
        uint32_t base_idx = set * IVORY_DCACHE_WAYS;
        for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
            if ((fwf[w] & mask) != 0U && tags[w] != IVORY_DCACHE_EMPTY_PPN) {
                IvoryDecodedPage *dp = &dcache->pages[base_idx + w];
                tags[w] = IVORY_DCACHE_EMPTY_PPN;
                fwf[w] = 0U;
                dp->raw_page = NULL;
                dp->ppn_tag = IVORY_DCACHE_EMPTY_PPN;
                dp->lru_bit = 0U;
                for (uint32_t i = 0U; i < IVORY_ASM_L0_PAGES_COUNT; i++) {
                    if (dcache->asm_l0[i].dpage == dp) {
                        dcache->asm_l0[i].gen = 0U;
                        dcache->asm_l0[i].dpage = NULL;
                    }
                }
                if (dcache->jit != NULL) {
                    ivory_jit_invalidate_slot(dcache->jit, set, w);
                }
                invalidated_any = true;
            }
        }
    }
    if (invalidated_any) {
        dcache->inval_epoch++;
    }
    return invalidated_any;
}

void ivory_decode_page_scalar(IvoryDecodedPage *dp, uint32_t ppn_tag,
                              const IvoryWord *raw_page,
                              uint32_t zone_oldspace,
                              uint32_t ephemeral_oldspace) {
    if (!dp || !raw_page) {
        return;
    }

    dp->raw_page = raw_page;
    dp->ppn_tag = ppn_tag;

    /* Populate boundary sentinels: slot -1 (raw_slots[0]) and slots 512..514 (raw_slots[513..515]) */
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

    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);
    const bool tt_active = (ppn_tag & IVORY_DCACHE_TT_FLAG) != 0U;

    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w++) {
        IvoryWord word = raw_page[w];
        word.raw &= IVORY_WORD_MASK;

        IvoryInstructionSequenceCode seq = (IvoryInstructionSequenceCode)word.q.cdr_code;
        uint32_t dtp = (uint32_t)word.q.data_type;
        IvoryDecodedSlot *even_s = &slots[2U * w];
        IvoryDecodedSlot *odd_s  = &slots[2U * w + 1U];

        /*
         * Instruction-fetch transport trap (matches cpu_step_internal priority):
         * checked before fence/odd-fullword/illegal checks. Packed instructions
         * (DTP 0o60..0o77) are never pointer types and never transport-trap.
         */
        if (DC_UNLIKELY(tt_active && !ivory_is_packed_instruction(word))) {
            if ((((K_DC_NON_NULL_POINTER_DTP_MASK >> dtp) & UINT64_C(1)) != 0U) &&
                dc_is_oldspace_vma(zone_oldspace, ephemeral_oldspace, (uint32_t)word.q.pointer)) {
                even_s->handler_id = (uint16_t)HANDLER_TRAP_FETCH_TRANSPORT;
                even_s->stride     = 0;
                even_s->aux        = (uint8_t)dtp;
                even_s->imm        = 0U;

                odd_s->handler_id  = (uint16_t)HANDLER_TRAP_FETCH_TRANSPORT;
                odd_s->stride      = 0;
                odd_s->aux         = (uint8_t)dtp;
                odd_s->imm         = 0U;
                continue;
            }
        }

        if (DC_UNLIKELY(seq == IVORY_SEQ_FENCE)) {
            /* CDR=1 (SEQUENCING-FENCE): non-executable at both Even and Odd PCs */
            even_s->handler_id = (uint16_t)HANDLER_TRAP_FENCE;
            even_s->stride     = 0;
            even_s->aux        = (uint8_t)dtp;
            even_s->imm        = 0U;

            odd_s->handler_id  = (uint16_t)HANDLER_TRAP_FENCE;
            odd_s->stride      = 0;
            odd_s->aux         = (uint8_t)dtp;
            odd_s->imm         = 0U;
            continue;
        }

        if (DC_LIKELY(ivory_is_packed_instruction(word))) {
            int8_t even_stride;
            int8_t odd_stride;
            if (DC_LIKELY(seq == IVORY_SEQ_PC_PLUS_1)) {
                even_stride = 1;
                odd_stride  = 1;
            } else if (seq == IVORY_SEQ_PC_EVEN_2_ODD_3) {
                even_stride = 2;
                odd_stride  = 3;
            } else {
                /* IVORY_SEQ_PC_MINUS_1 (CDR=2) */
                even_stride = -1;
                odd_stride  = -1;
            }

            uint32_t hw_e = (uint32_t)word.packed_instr.even_instr & IVORY_HALFWORD_MASK;
            uint32_t hw_o = (uint32_t)word.packed_instr.odd_instr & IVORY_HALFWORD_MASK;
            uint8_t op_e = (uint8_t)((hw_e >> 10) & 0xFFU);
            even_s->stride = even_stride;
            even_s->imm    = hw_e;
            if (DC_LIKELY(k_implemented_opcode[op_e] != 0U)) {
                even_s->handler_id = dc_specialize_packed_hid(op_e, hw_e);
                if (DC_UNLIKELY(op_e == OP_ENTRY_REST_ACCEPTED ||
                                op_e == OP_ENTRY_REST_NOT_ACCEPTED)) {
                    /* Pre-pair ENTRY max_args (bits <25:18> = hw_o & 0xFF) into aux */
                    even_s->aux = (uint8_t)(hw_o & 0xFFU);
                } else {
                    even_s->aux = (uint8_t)((hw_e >> 8) & 0x03U);
                }
            } else {
                even_s->handler_id = (uint16_t)HANDLER_TRAP_UNIMP_OPCODE;
                even_s->aux        = op_e;
            }

            uint8_t op_o = (uint8_t)((hw_o >> 10) & 0xFFU);
            odd_s->stride = odd_stride;
            odd_s->imm    = hw_o;
            if (DC_LIKELY(k_implemented_opcode[op_o] != 0U)) {
                odd_s->handler_id = dc_specialize_packed_hid(op_o, hw_o);
                odd_s->aux        = (uint8_t)((hw_o >> 8) & 0x03U);
            } else {
                odd_s->handler_id = (uint16_t)HANDLER_TRAP_UNIMP_OPCODE;
                odd_s->aux        = op_o;
            }
            continue;
        }

        /* Non-packed fullword: Odd slot is always illegal (I_STAGE_ERROR) */
        odd_s->handler_id = (uint16_t)HANDLER_TRAP_ODD_FULLWORD;
        odd_s->stride     = 0;
        odd_s->aux        = (uint8_t)dtp;
        odd_s->imm        = 0U;

        int8_t fw_stride = (seq == IVORY_SEQ_PC_MINUS_1) ? -1 : 2;
        uint32_t payload = (uint32_t)word.q.pointer;

        if (ivory_is_call_starter(word)) {
            even_s->handler_id =
                (uint16_t)(HANDLER_FW_CALL_COMPILED_EVEN + (dtp - (uint32_t)DTP_CALL_COMPILED_EVEN));
            even_s->stride = fw_stride;
            even_s->aux    = (uint8_t)dtp;
            even_s->imm    = payload;
        } else if (dtp == (uint32_t)DTP_EXTERNAL_VALUE_CELL_POINTER) {
            even_s->handler_id = (uint16_t)HANDLER_FW_PUSH_EVCP;
            even_s->stride     = fw_stride;
            even_s->aux        = (uint8_t)dtp;
            even_s->imm        = payload;
        } else if (ivory_is_fullword_constant(word)) {
            even_s->handler_id = (uint16_t)HANDLER_FW_PUSH_CONST;
            even_s->stride     = fw_stride;
            even_s->aux        = (uint8_t)dtp;
            even_s->imm        = payload;
        } else {
            even_s->handler_id = (uint16_t)HANDLER_TRAP_ILLEGAL_FULLWORD;
            even_s->stride     = 0;
            even_s->aux        = (uint8_t)dtp;
            even_s->imm        = payload;
        }
    }

    ivory_decode_fuse_superinsns(dp);
}

void ivory_decode_fuse_superinsns(IvoryDecodedPage *dp) {
    if (!dp) {
        return;
    }
    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);
    /*
     * Forward scan i = 0..510: fuse strictly forward intra-page pairs
     * (s1 = slots[i].stride > 0, j = i + s1 < 512). Mutates ONLY
     * slots[i].handler_id; slots[i].stride/aux/imm and slots[j] remain intact
     * so jumps targeting j execute normally (and j may independently fuse with
     * j + s2 without affecting slot[i], which reads only slot[j].imm/stride).
     */
    for (uint32_t i = 0U; i < 511U; i++) {
        int8_t s1 = slots[i].stride;
        if (s1 <= 0) {
            continue;
        }
        uint32_t j = i + (uint32_t)s1;
        if (j >= 512U) {
            continue;
        }
        uint16_t h1 = slots[i].handler_id;
        uint16_t h2 = slots[j].handler_id;
        uint16_t fused = 0U;

        switch (h1) {
        case HANDLER_PUSH_FP:
            switch (h2) {
            case HANDLER_PUSH_FP:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_PUSH_FP;
                break;
            case OP_LDB:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_LDB;
                break;
            case OP_POINTER_PLUS:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_PTR_PLUS;
                break;
            case OP_TYPE_MEMBER_0:
            case OP_TYPE_MEMBER_1:
            case OP_TYPE_MEMBER_2:
            case OP_TYPE_MEMBER_3:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_TYPE_MEMBER;
                break;
            case OP_BRANCH_FALSE:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_BR_FALSE;
                break;
            case OP_SET_TAG:
                fused = (uint16_t)HANDLER_SUPER_PUSH_FP_SET_TAG;
                break;
            default:
                break;
            }
            break;

        case OP_TYPE_MEMBER_0:
        case OP_TYPE_MEMBER_1:
        case OP_TYPE_MEMBER_2:
        case OP_TYPE_MEMBER_3:
            if (h2 == OP_BRANCH_FALSE) {
                fused = (uint16_t)HANDLER_SUPER_TYPE_MEMBER_BR_FALSE;
            }
            break;

        case OP_EQ:
            if (h2 == OP_BRANCH_FALSE) {
                fused = (uint16_t)HANDLER_SUPER_EQ_BR_FALSE;
            }
            break;

        case OP_LESSP:
            if (h2 == OP_BRANCH_FALSE) {
                fused = (uint16_t)HANDLER_SUPER_LESSP_BR_FALSE;
            } else if (h2 == OP_BRANCH_TRUE) {
                fused = (uint16_t)HANDLER_SUPER_LESSP_BR_TRUE;
            }
            break;

        case OP_EQ_NO_POP:
            if (h2 == OP_BRANCH_TRUE_AND_EXTRA_POP) {
                fused = (uint16_t)HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP;
            }
            break;

        case OP_ZEROP:
            if (h2 == OP_BRANCH_FALSE) {
                fused = (uint16_t)HANDLER_SUPER_ZEROP_BR_FALSE;
            }
            break;

        case OP_BLOCK_1_WRITE:
            if (h2 == OP_BLOCK_1_WRITE) {
                fused = (uint16_t)HANDLER_SUPER_BLOCK1_WRITE_PAIR;
            }
            break;

        default:
            break;
        }

        if (fused != 0U) {
            slots[i].handler_id = fused;
        }
    }
}

IvoryDecodedPage *ivory_dcache_lookup_or_decode(IvoryDcache *dcache, uint32_t ppn_tag,
                                                const IvoryWord *raw_page,
                                                uint32_t zone_oldspace,
                                                uint32_t ephemeral_oldspace) {
    if (DC_UNLIKELY(!dcache || !raw_page || ppn_tag == IVORY_DCACHE_EMPTY_PPN)) {
        return NULL;
    }

    if (DC_UNLIKELY(dcache->core_cookie != (uintptr_t)&ivory_dcache_flush)) {
        if (dcache->jit != NULL) {
            ivory_jit_destroy(dcache->jit);
            dcache->jit = NULL;
        }
        ivory_dcache_flush(dcache);
        dcache->cached_zone_oldspace = zone_oldspace;
        dcache->cached_ephemeral_oldspace = ephemeral_oldspace;
    } else if (DC_UNLIKELY(dcache->cached_zone_oldspace != zone_oldspace ||
                           dcache->cached_ephemeral_oldspace != ephemeral_oldspace)) {
        bool zone_ch = (dcache->cached_zone_oldspace != zone_oldspace);
        bool eph_ch  = (dcache->cached_ephemeral_oldspace != ephemeral_oldspace);
        (void)ivory_dcache_invalidate_oldspace(dcache, zone_ch, eph_ch);
        dcache->cached_zone_oldspace = zone_oldspace;
        dcache->cached_ephemeral_oldspace = ephemeral_oldspace;
    }

    uint32_t set = ivory_dcache_set_idx(ppn_tag);
    uint32_t *tags = dcache->ppn_tags[set];
    uint32_t base_idx = set * IVORY_DCACHE_WAYS;

    for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
        if (tags[w] == ppn_tag) {
            IvoryDecodedPage *dp = &dcache->pages[base_idx + w];
            if (DC_LIKELY(dp->raw_page == raw_page)) {
                dc_plru_touch(&dcache->plru[set], w);
                return dp;
            }
        }
    }

    uint32_t victim_way = IVORY_DCACHE_WAYS;
    for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
        if (tags[w] == IVORY_DCACHE_EMPTY_PPN) {
            victim_way = w;
            break;
        }
    }
    if (victim_way >= IVORY_DCACHE_WAYS) {
        victim_way = dc_plru_victim(dcache->plru[set]);
    }

    IvoryDecodedPage *dp = &dcache->pages[base_idx + victim_way];
    if (tags[victim_way] != IVORY_DCACHE_EMPTY_PPN) {
        /* Evicting a live page: invalidate only matching ASM L0 slots pointing to dp */
        for (uint32_t i = 0U; i < IVORY_ASM_L0_PAGES_COUNT; i++) {
            if (dcache->asm_l0[i].dpage == dp) {
                dcache->asm_l0[i].gen = 0U;
                dcache->asm_l0[i].dpage = NULL;
            }
        }
    }

    if (dcache->jit != NULL) {
        ivory_jit_invalidate_slot(dcache->jit, set, victim_way);
    }

    uint8_t dec_tier = ivory_dcache_effective_decode_tier(dcache);
    if (ivory_accel_uses_avx512(dec_tier)) {
        ivory_decode_page_avx512(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
    } else if (ivory_accel_uses_avx2(dec_tier)) {
        ivory_decode_page_avx2(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
    } else {
        ivory_decode_page_scalar(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
    }

    tags[victim_way] = ppn_tag;
    dcache->tt_fw_flags[set][victim_way] = dc_scan_tt_fw_flags(ppn_tag, raw_page);
    dc_plru_touch(&dcache->plru[set], victim_way);
    return dp;
}
