/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_analysis.c — Pass 1 reachability leaders & Pass 2 basic-block bounds
 */

#include "cpu_jit_x64_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 3. OPCODE CLASSIFICATION & PASS 2 STACK-CACHE BOUNDS ANALYSIS              *
 * ========================================================================== */

static inline bool jit_is_supported_rir(uint32_t reg_no) {
    if (reg_no >= 01000U && reg_no <= 01077U) {
        return true;
    }
    if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
        return true; /* BAR0..3 */
    }
    switch (reg_no) {
    case 0001U: case 0002U: case 0003U: case 0005U:
    case 0012U: case 0013U: case 0014U: case 0015U:
    case 0016U: case 0017U: case 0034U: case 0044U:
    case 0046U: case 0050U:
        return true;
    default:
        return false;
    }
}

static inline bool jit_is_supported_wir(uint32_t reg_no) {
    if (reg_no >= 01001U && reg_no <= 01077U) {
        return (reg_no != ASM_REG_PHT_BASE && reg_no != ASM_REG_PHT_MASK);
    }
    if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
        return true; /* BAR0..3 */
    }
    return (reg_no == 0012U || reg_no == 0013U || reg_no == 0046U);
}

static inline bool jit_can_compile_slot(const IvoryDecodedSlot *s, uint16_t hid) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    bool is_ea_valid = (mode <= 1U) || (mode == 2U && off != 0U);

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST:
        case HANDLER_FW_PUSH_EVCP:
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH:
            return true;
        default:
            return false;
        }
    }

    switch (hid) {
    /* Stack & Constants */
    case OP_PUSH:
    case OP_PUSH_ADDRESS_SP_RELATIVE:
    case OP_PUSH_INSTANCE_VARIABLE:
    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7:
    case OP_TAKE_VALUES:
    case OP_NO_OP:
        return true;
    case OP_PUSH_N_NILS:
        return (mode == 3U && off <= 16U);
    case OP_POP:
    case OP_MOVEM:
    case OP_PUSH_ADDRESS:
    case OP_SET_SP_TO_ADDRESS:
    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
    case OP_SET_TO_CAR:
    case OP_SET_TO_CDR:
    case OP_SET_TO_CDR_PUSH_CAR:
    case OP_FAST_AREF_1:
    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU:
        return is_ea_valid;

    /* Control Flow & Calls */
    case OP_START_CALL:
    case OP_BRANCH:
    case OP_LOOP_DECREMENT_TOS:
    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
    case OP_JUMP:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
        return true;
    case 0060U: case 0061U: case 0062U: case 0063U:
    case 0064U: case 0065U: case 0066U: case 0067U:
    case 0070U: case 0071U: case 0072U: case 0073U:
    case 0074U: case 0075U: case 0076U: case 0077U:
        return true;

    /* Predicates */
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TAG:
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP:
        return true;

    /* Arith & Bitfields */
    case OP_ADD:
    case OP_SUB:
    case OP_UNARY_MINUS:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_PLUS:
    case OP_POINTER_DIFFERENCE:
    case OP_SET_TAG:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_P_LDB:
    case OP_DPB:
    case OP_P_DPB:
    case OP_LOGAND:
    case OP_LOGXOR:
    case OP_LOGIOR:
    case OP_LSH:
    case OP_ASH:
        return true;

    /* Memory / List / Array / Internal Regs / Block Ops */
    case OP_CAR:
    case OP_CDR:
    case OP_RPLACA:
    case OP_RPLACD:
    case OP_RGETF:
    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS:
    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS:
    case OP_STORE_CONDITIONAL:
    case OP_AREF_1:
    case OP_ASET_1:
    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE:
    case OP_BLOCK_0_READ:  case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ:  case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST:
        return true;
    case OP_READ_INTERNAL_REGISTER:
        return jit_is_supported_rir(s->imm & 0x3FFU);
    case OP_WRITE_INTERNAL_REGISTER:
        return jit_is_supported_wir(s->imm & 0x3FFU);
    case OP_COPROCESSOR_READ:
        return ((s->imm & 0x3FFU) == ASM_COPROC_CLOCK_REG);

    default:
        return false;
    }
}

bool jit_is_terminator(uint16_t hid) {
    if (jit_is_cond_branch(hid)) {
        return true;
    }
    switch (hid) {
    case OP_BRANCH:
    case OP_LOOP_DECREMENT_TOS:
    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
    case OP_JUMP:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
    case OP_BLOCK_0_READ_TEST:
    case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST:
    case OP_BLOCK_3_READ_TEST:
    /* Ops with variable/arbitrary SP deltas terminate the block so SC delta stays exact */
    case OP_START_CALL:
    case OP_TAKE_VALUES:
    case OP_SET_SP_TO_ADDRESS:
    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
        return true;
    default:
        return false;
    }
}

static inline bool jit_is_fusable_pred(uint16_t hid, const IvoryDecodedSlot *s) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    switch (hid) {
    case OP_PUSH:
        return (mode <= 1U) || (mode == 2U && off != 0U);
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP:
        return true;
    default:
        return false;
    }
}

/* ========================================================================== *
 * 4. PASS 1: REACHABILITY-BFS LEADER IDENTIFICATION (COMPACT & ZERO CASCADE) *
 * ========================================================================== */

static inline void jit_enqueue_leader(JitPageCtx *pc, uint16_t *queue,
                                      uint32_t *q_tail, int32_t slot) {
    if (slot >= 0 && slot < 512 && pc->is_leader[slot] == 0U) {
        pc->is_leader[slot] = 1U;
        queue[(*q_tail)++] = (uint16_t)slot;
    }
}

void jit_find_leaders(JitPageCtx *pc, const uint64_t ext_leaders[8],
                             bool seed_entries, uint32_t page_base_vma) {
    uint16_t queue[512];
    uint32_t q_head = 0U;
    uint32_t q_tail = 0U;

    memset(pc->is_leader, 0, sizeof(pc->is_leader));

    /* Seed from dynamically discovered external entry leaders */
    for (uint32_t w = 0U; w < 8U; w++) {
        uint64_t mask = ext_leaders[w];
        while (mask != 0U) {
            uint32_t bit = (uint32_t)__builtin_ctzll(mask);
            jit_enqueue_leader(pc, queue, &q_tail, (int32_t)((w << 6) | bit));
            mask &= mask - 1U;
        }
    }

    /* Also seed all Lisp function entry headers (OP_ENTRY_REST_*) on the page so
     * sibling functions sharing a 256-word code page compile in ONE pass instead
     * of triggering repeated NEW_LEADER recompiles & bump-arena resets! */
    if (seed_entries) {
        for (uint32_t s = 0U; s < 512U; s++) {
            const IvoryDecodedSlot *cur = &pc->slots[s];
            uint16_t hid = jit_unmask_hid(cur);
            if ((hid == OP_ENTRY_REST_ACCEPTED || hid == OP_ENTRY_REST_NOT_ACCEPTED) &&
                (cur->imm & 0xFFU) <= (uint32_t)cur->aux) {
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s);
            }
        }
    }

    if (q_tail == 0U) {
        jit_enqueue_leader(pc, queue, &q_tail, 0);
    }

    /* BFS over reachable basic blocks ONLY — skips dead data/fence/odd-fullword slots! */
    while (q_head < q_tail) {
        uint16_t start = queue[q_head++];
        uint16_t s = start;
        uint32_t len = 0U;
        uint16_t seen_slots[JIT_MAX_BLOCK_LEN];

        while (len < JIT_MAX_BLOCK_LEN) {
            const IvoryDecodedSlot *cur = &pc->slots[s];
            uint16_t hid = jit_unmask_hid(cur);
            int32_t next_s = (int32_t)s + (int32_t)cur->stride;

            if (!jit_can_compile_slot(cur, hid)) {
                /* Mark s itself as a leader so the preceding block falls through to
                 * its 1-op slow_bail stub instead of Cold Tail 1 (exit_new_leader)! */
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s);
                /* Valid fall-through after slow_bail (packed op or FW_CALL_GENERIC with stride > 0) */
                if (cur->stride > 0 &&
                    (hid < 256U || hid == HANDLER_FW_CALL_GENERIC ||
                     hid == HANDLER_FW_CALL_GENERIC_PREFETCH)) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }

            seen_slots[len++] = s;

            if (hid == OP_BRANCH) {
                int32_t delta = jit_sign_ext10(cur->imm);
                if (delta != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s + delta);
                }
                break;
            }
            if (jit_is_cond_branch(hid) ||
                hid == OP_LOOP_DECREMENT_TOS || hid == OP_LOOP_INCREMENT_TOS_LESS_THAN) {
                int32_t delta = jit_sign_ext10(cur->imm);
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s + delta);
                if (cur->stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }
            if (hid == OP_ENTRY_REST_ACCEPTED || hid == OP_ENTRY_REST_NOT_ACCEPTED) {
                uint32_t min_b = cur->imm & 0xFFU;
                uint32_t max_b = (uint32_t)cur->aux;
                uint32_t even_s = (uint32_t)s & ~UINT32_C(1);
                if (max_b >= min_b) {
                    uint32_t span = (max_b - min_b) + ((hid == OP_ENTRY_REST_ACCEPTED) ? 1U : 0U);
                    for (uint32_t d = 0U; d <= span; d++) {
                        jit_enqueue_leader(pc, queue, &q_tail, (int32_t)(even_s + 2U * (1U + d)));
                    }
                }
                break;
            }
            if (hid == OP_FINISH_CALL_N || hid == OP_START_CALL || hid == OP_TAKE_VALUES ||
                (hid >= OP_BLOCK_0_READ_TEST && hid <= OP_BLOCK_3_READ_TEST) ||
                hid == OP_SET_SP_TO_ADDRESS || hid == OP_SET_SP_TO_ADDRESS_SAVE_TOS ||
                hid == OP_STACK_BLT_ADDRESS) {
                if (cur->stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }
            if (hid == OP_RETURN_SINGLE || hid == OP_RETURN_MULTIPLE || hid == OP_JUMP) {
                break;
            }
            if (hid == HANDLER_FW_PUSH_CONST) {
                uint32_t dtp = (uint32_t)cur->aux & 0x3FU;
                if ((dtp == DTP_EVEN_PC || dtp == DTP_ODD_PC) &&
                    (cur->imm & ~UINT32_C(0xFF)) == page_base_vma) {
                    int32_t tgt = (int32_t)(((cur->imm & 0xFFU) << 1) | ((dtp == DTP_ODD_PC) ? 1U : 0U));
                    jit_enqueue_leader(pc, queue, &q_tail, tgt);
                }
            }

            if (cur->stride == 0 || next_s < 0 || next_s >= 512) {
                break;
            }
            if (pc->is_leader[next_s]) {
                /* If next_s is a same-BAR OP_BLOCK_N_WRITE leader (e.g. from a mid-pair
                 * page-boundary bailout), ensure its successor is a leader so jit_build_block
                 * can still pair (s, next_s) without bouncing to Cold Tail 1! */
                if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
                    jit_unmask_hid(&pc->slots[next_s]) == hid &&
                    pc->slots[next_s].stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail,
                                       next_s + (int32_t)pc->slots[next_s].stride);
                }
                break;
            }
            bool cycle = false;
            for (uint32_t i = 0U; i < len; i++) {
                if (seen_slots[i] == (uint16_t)next_s) {
                    cycle = true;
                    break;
                }
            }
            if (cycle) {
                jit_enqueue_leader(pc, queue, &q_tail, next_s);
                break;
            }
            if (len == JIT_MAX_BLOCK_LEN) {
                jit_enqueue_leader(pc, queue, &q_tail, next_s);
                break;
            }
            s = (uint16_t)next_s;
        }
    }
}

/* ========================================================================== *
 * 5. PASS 2: BASIC-BLOCK FORMATION & COALESCED BOUNDS                        *
 * ========================================================================== */



static inline void blk_touch_sp(JitBlock *blk, int32_t d) {
    if (!blk->has_sp_ref) {
        blk->has_sp_ref = true;
        blk->min_sp_ref = d;
        blk->max_sp_ref = d;
    } else {
        if (d < blk->min_sp_ref) { blk->min_sp_ref = d; }
        if (d > blk->max_sp_ref) { blk->max_sp_ref = d; }
    }
}

static inline void blk_touch_push(JitBlock *blk, int32_t d) {
    blk_touch_sp(blk, d);
    if (!blk->has_push) {
        blk->has_push = true;
        blk->min_push_d = d;
        blk->max_push_d = d;
    } else {
        if (d < blk->min_push_d) { blk->min_push_d = d; }
        if (d > blk->max_push_d) { blk->max_push_d = d; }
    }
}

static inline void blk_touch_fp(JitBlock *blk, int32_t off) {
    if (!blk->has_fp_ref) {
        blk->has_fp_ref = true;
        blk->min_fp_off = off;
        blk->max_fp_off = off;
    } else {
        if (off < blk->min_fp_off) { blk->min_fp_off = off; }
        if (off > blk->max_fp_off) { blk->max_fp_off = off; }
    }
}

static inline void blk_touch_lp(JitBlock *blk, int32_t off) {
    if (!blk->has_lp_ref) {
        blk->has_lp_ref = true;
        blk->min_lp_off = off;
        blk->max_lp_off = off;
    } else {
        if (off < blk->min_lp_off) { blk->min_lp_off = off; }
        if (off > blk->max_lp_off) { blk->max_lp_off = off; }
    }
}

static inline void blk_touch_val_op(JitBlock *blk, int32_t cur_d, uint32_t imm,
                                    bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    *out_sp_pop = false;
    if (mode == 0U) {
        blk_touch_fp(blk, (int32_t)off);
    } else if (mode == 1U) {
        blk_touch_lp(blk, (int32_t)off);
    } else if (mode == 2U) {
        if (off == 0U) {
            blk_touch_sp(blk, cur_d);
            *out_sp_pop = true;
        } else {
            blk_touch_sp(blk, cur_d + (int32_t)off - 255);
        }
    }
}

static inline void blk_touch_ea(JitBlock *blk, int32_t cur_d, uint32_t imm, int32_t extra_words) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 0U) {
        blk_touch_fp(blk, (int32_t)off);
        if (extra_words > 0) {
            blk_touch_fp(blk, (int32_t)off + extra_words);
        }
    } else if (mode == 1U) {
        blk_touch_lp(blk, (int32_t)off);
        if (extra_words > 0) {
            blk_touch_lp(blk, (int32_t)off + extra_words);
        }
    } else if (mode == 2U) {
        int32_t base_d = cur_d + (int32_t)off - 255;
        blk_touch_sp(blk, base_d);
        if (extra_words > 0) {
            blk_touch_sp(blk, base_d + extra_words);
        }
    }
}

static int32_t blk_analyze_op(JitBlock *blk, const IvoryDecodedSlot *s, uint16_t hid,
                              int32_t cur_d) {
    bool sp_pop = false;

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST:
        case HANDLER_FW_PUSH_EVCP:
            blk_touch_push(blk, cur_d + 1);
            return 1;
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH:
            blk_touch_push(blk, cur_d + 1);
            blk_touch_push(blk, cur_d + 2);
            return 2;
        default:
            return 0;
        }
    }

    switch (hid) {
    case OP_NO_OP:
    case OP_BRANCH:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
        return 0;

    case OP_START_CALL:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        /* stub_start_call itself validates 2- or 3-word push & terminates block */
        return 0;

    case OP_TAKE_VALUES:
        blk_touch_sp(blk, cur_d);
        /* stub_take_values itself validates trim/pad bounds & terminates block */
        return 0;

    case OP_PUSH:
    case OP_PUSH_ADDRESS_SP_RELATIVE:
    case OP_UNARY_MINUS:
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TAG:
    case OP_CAR:
    case OP_CDR:
    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_PUSH_INSTANCE_VARIABLE:
        blk_touch_fp(blk, 2);
        blk_touch_fp(blk, 3);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_PUSH_N_NILS: {
        uint32_t n = s->imm & 0xFFU;
        for (uint32_t i = 1U; i <= n; i++) {
            blk_touch_push(blk, cur_d + (int32_t)i);
        }
        return (int32_t)n;
    }

    case OP_PUSH_ADDRESS:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_POP:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return -1;

    case OP_MOVEM:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_SET_SP_TO_ADDRESS:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        return 0;

    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
    case OP_SET_TO_CAR:
    case OP_SET_TO_CDR:
    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        return 0;

    case OP_SET_TO_CDR_PUSH_CAR:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_LOOP_DECREMENT_TOS:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
        blk_touch_sp(blk, cur_d);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return 0;

    case OP_DPB:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        blk_touch_sp(blk, cur_d - 2);
        blk_touch_push(blk, cur_d - 1);
        return -1;

    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS:
    case OP_P_LDB:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_P_DPB:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        blk_touch_sp(blk, cur_d - 2);
        return -2;

    case OP_FAST_AREF_1:
        blk_touch_sp(blk, cur_d);
        blk_touch_ea(blk, cur_d, s->imm, 2);
        return 0;

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS:
    case OP_RPLACA:
    case OP_RPLACD:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 2);
            return -2;
        }
        return -1;

    case OP_RGETF:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            blk_touch_push(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_STORE_CONDITIONAL:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 2);
            return -2;
        }
        return -1;

    case OP_ASET_1:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - (sp_pop ? 3 : 2));
        return sp_pop ? -3 : -2;

    /* Binary popping ops */
    case OP_EQ: case OP_EQL: case OP_LESSP: case OP_GREATERP:
    case OP_EQUAL_NUMBER: case OP_LOGTEST:
    case OP_ADD: case OP_SUB: case OP_32_BIT_PLUS: case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_PLUS: case OP_POINTER_DIFFERENCE: case OP_SET_TAG:
    case OP_LOGAND: case OP_LOGXOR: case OP_LOGIOR: case OP_LSH: case OP_ASH:
    case OP_AREF_1:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    /* Binary no-pop ops */
    case OP_EQ_NO_POP: case OP_EQL_NO_POP: case OP_LESSP_NO_POP:
    case OP_GREATERP_NO_POP: case OP_EQUAL_NUMBER_NO_POP: case OP_LOGTEST_NO_POP:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            blk_touch_push(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_READ_INTERNAL_REGISTER:
        if ((s->imm & 0x3FFU) == ASM_REG_TOS) {
            blk_touch_sp(blk, cur_d);
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_WRITE_INTERNAL_REGISTER:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return -1;

    case OP_COPROCESSOR_READ:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_JUMP:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    default:
        if (jit_is_cond_branch(hid)) {
            bool on_true;
            uint32_t tp, ep;
            jit_cond_branch_info(hid, &on_true, &tp, &ep);
            blk_touch_sp(blk, cur_d);
            uint32_t maxp = (tp > ep) ? tp : ep;
            if (maxp > 0U) {
                blk_touch_sp(blk, cur_d - (int32_t)maxp);
            }
        }
        return 0;
    }
}

void jit_build_block(const JitPageCtx *pc, uint16_t start_slot, JitBlock *blk) {
    memset(blk, 0, sizeof(*blk));

    uint16_t s = start_slot;
    int32_t cur_d = 0;

    while (blk->len < JIT_MAX_BLOCK_LEN) {
        const IvoryDecodedSlot *cur = &pc->slots[s];
        uint16_t hid = jit_unmask_hid(cur);

        if (!jit_can_compile_slot(cur, hid)) {
            if (blk->len == 0U) {
                blk->slots[0] = s;
                blk->hids[0] = hid;
                blk->len = 1U;
                blk->first_uncompiled = true;
            }
            break;
        }

        blk->slots[blk->len] = s;
        blk->hids[blk->len] = hid;
        cur_d += blk_analyze_op(blk, cur, hid, cur_d);
        blk->len++;

        if (jit_is_terminator(hid)) {
            break;
        }

        int32_t next_s = (int32_t)s + (int32_t)cur->stride;
        if (next_s < 0 || next_s >= 512) {
            break;
        }
        if (pc->is_leader[next_s]) {
            /* Keep an unpaired trailing OP_BLOCK_N_WRITE fused with a matching next_s
             * even if next_s became a leader from a mid-pair bailout. */
            if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
                blk->len < JIT_MAX_BLOCK_LEN &&
                jit_unmask_hid(&pc->slots[next_s]) == hid &&
                jit_can_compile_slot(&pc->slots[next_s], hid)) {
                uint32_t run = 0U;
                while (run < blk->len && blk->hids[blk->len - 1U - run] == hid) {
                    run++;
                }
                int32_t after2 = next_s + (int32_t)pc->slots[next_s].stride;
                bool ok_after = (after2 < 0 || after2 >= 512 || pc->is_leader[after2]);
                bool seen2 = false;
                for (uint32_t i = 0U; i < blk->len; i++) {
                    if (blk->slots[i] == (uint16_t)next_s) {
                        seen2 = true;
                        break;
                    }
                }
                if ((run & 1U) != 0U && ok_after && !seen2) {
                    const IvoryDecodedSlot *nxt = &pc->slots[next_s];
                    blk->slots[blk->len] = (uint16_t)next_s;
                    blk->hids[blk->len] = hid;
                    cur_d += blk_analyze_op(blk, nxt, hid, cur_d);
                    blk->len++;
                }
            }
            break;
        }
        bool seen = false;
        for (uint32_t i = 0U; i < blk->len; i++) {
            if (blk->slots[i] == (uint16_t)next_s) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        s = (uint16_t)next_s;
    }

    if (!blk->first_uncompiled && blk->len >= 2U) {
        uint16_t h_pred = blk->hids[blk->len - 2U];
        uint16_t h_br   = blk->hids[blk->len - 1U];
        if (jit_is_cond_branch(h_br) &&
            jit_is_fusable_pred(h_pred, &pc->slots[blk->slots[blk->len - 2U]])) {
            bool on_true;
            uint32_t tp, ep;
            jit_cond_branch_info(h_br, &on_true, &tp, &ep);
            if (tp >= 1U && ep >= 1U) {
                blk->fused_tail = true;
            }
        }
    }

    if (blk->has_sp_ref && (blk->max_sp_ref - blk->min_sp_ref) >= 128) {
        blk->impossible_bounds = true;
    }
    if (blk->has_push && (blk->max_push_d - blk->min_push_d) >= 112) {
        blk->impossible_bounds = true;
    }
    if (blk->has_fp_ref && (blk->max_fp_off - blk->min_fp_off) >= 128) {
        blk->impossible_bounds = true;
    }
    if (blk->has_lp_ref && (blk->max_lp_off - blk->min_lp_off) >= 128) {
        blk->impossible_bounds = true;
    }
}


#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
