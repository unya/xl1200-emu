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

IvoryDcache *ivory_dcache_init(void) {
    IvoryDcache *dcache = (IvoryDcache *)emu_aligned_alloc(64U, sizeof(IvoryDcache));
    if (!dcache) {
        return NULL;
    }
    ivory_dcache_flush(dcache);
    return dcache;
}

void ivory_dcache_destroy(IvoryDcache *dcache) {
    emu_aligned_free(dcache);
}

void ivory_dcache_flush(IvoryDcache *dcache) {
    if (!dcache) {
        return;
    }
    memset(dcache->ppn_pair, 0xFF, sizeof(dcache->ppn_pair));
    dcache->accel_tier = ivory_host_select_tier();
    dcache->core_cookie = (uintptr_t)&ivory_dcache_flush;
    for (uint32_t i = 0U; i < IVORY_DCACHE_PAGES; i++) {
        dcache->pages[i].raw_page = NULL;
        dcache->pages[i].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        dcache->pages[i].lru_bit = 0U;
    }
}

void ivory_decode_page_scalar(IvoryDecodedPage *dp, uint32_t ppn_tag,
                              const IvoryWord *raw_page) {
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

    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w++) {
        IvoryWord word = raw_page[w];
        word.raw &= IVORY_WORD_MASK;

        IvoryInstructionSequenceCode seq = (IvoryInstructionSequenceCode)word.q.cdr_code;
        uint32_t dtp = (uint32_t)word.q.data_type;
        IvoryDecodedSlot *even_s = &slots[2U * w];
        IvoryDecodedSlot *odd_s  = &slots[2U * w + 1U];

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
                even_s->handler_id = (uint16_t)(HANDLER_OP_BASE + op_e);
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
                odd_s->handler_id = (uint16_t)(HANDLER_OP_BASE + op_o);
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
}

IvoryDecodedPage *ivory_dcache_lookup_or_decode(IvoryDcache *dcache, uint32_t ppn_tag,
                                                const IvoryWord *raw_page) {
    if (DC_UNLIKELY(!dcache || !raw_page || ppn_tag == IVORY_DCACHE_EMPTY_PPN)) {
        return NULL;
    }

    if (DC_UNLIKELY(dcache->core_cookie != (uintptr_t)&ivory_dcache_flush)) {
        ivory_dcache_flush(dcache);
    }

    uint32_t set = ivory_dcache_set_idx(ppn_tag);
    uint64_t pair = dcache->ppn_pair[set];
    uint32_t base_idx = set * IVORY_DCACHE_WAYS;
    IvoryDecodedPage *way0 = &dcache->pages[base_idx];
    IvoryDecodedPage *way1 = &dcache->pages[base_idx + 1U];

    if (DC_LIKELY((uint32_t)pair == ppn_tag && way0->raw_page == raw_page)) {
        way0->lru_bit = 1U;
        return way0;
    }
    if (DC_LIKELY((uint32_t)(pair >> 32) == ppn_tag && way1->raw_page == raw_page)) {
        way0->lru_bit = 0U;
        return way1;
    }

    uint32_t victim_way;
    if ((uint32_t)pair == IVORY_DCACHE_EMPTY_PPN) {
        victim_way = 0U;
    } else if ((uint32_t)(pair >> 32) == IVORY_DCACHE_EMPTY_PPN) {
        victim_way = 1U;
    } else {
        victim_way = (uint32_t)(way0->lru_bit & 1U);
    }

    IvoryDecodedPage *dp = (victim_way == 0U) ? way0 : way1;
    if (dcache->accel_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
        ivory_decode_page_avx512(dp, ppn_tag, raw_page);
    } else {
        ivory_decode_page_scalar(dp, ppn_tag, raw_page);
    }

    if (victim_way == 0U) {
        dcache->ppn_pair[set] = (pair & UINT64_C(0xFFFFFFFF00000000)) | (uint64_t)ppn_tag;
        way0->lru_bit = 1U;
    } else {
        dcache->ppn_pair[set] = (pair & UINT64_C(0x00000000FFFFFFFF)) | ((uint64_t)ppn_tag << 32);
        way0->lru_bit = 0U;
    }
    return dp;
}
