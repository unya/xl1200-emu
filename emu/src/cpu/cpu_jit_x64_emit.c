/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_emit.c — Pass 3 predicate, instruction & basic-block codegen emitters
 */

#include "cpu_jit_x64_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 6. PASS 3: LOW-LEVEL EMITTER BUILDING BLOCKS                               *
 * ========================================================================== */

static inline void emit_write_through_tos(IvoryJitBuf *b) {
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
}

static inline void emit_reload_tos(IvoryJitBuf *b) {
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
}

static inline void emit_commit_push(IvoryJitBuf *b, JitReg val_reg, bool do_wt) {
    jit_add_ri32(b, JREG_R13, 1);
    if (val_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, val_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_adjust_sp_and_reload(IvoryJitBuf *b, int32_t delta) {
    if (delta != 0) {
        jit_add_ri32(b, JREG_R13, delta);
        emit_reload_tos(b);
    }
}

static inline void emit_compute_ea(IvoryJitBuf *b, JitReg dst, uint32_t imm) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 0U) {
        if (off == 0U) {
            jit_mov_rr32(b, dst, JREG_R14);
        } else {
            jit_lea_disp32(b, dst, JREG_R14, (int32_t)off);
        }
    } else if (mode == 1U) {
        jit_mov_rm32(b, dst, JREG_RBX, CPU_OFF_LP);
        if (off != 0U) {
            jit_add_ri32(b, dst, (int32_t)off);
        }
    } else {
        int32_t sp_off = (int32_t)off - 255;
        if (sp_off == 0) {
            jit_mov_rr32(b, dst, JREG_R13);
        } else {
            jit_lea_disp32(b, dst, JREG_R13, sp_off);
        }
    }
}

static inline void emit_load_ea_word(IvoryJitBuf *b, JitReg dst, JitReg tmp, uint32_t imm) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 2U && off == 255U) {
        jit_mov_rr64(b, dst, JREG_R12);
        return;
    }
    emit_compute_ea(b, tmp, imm);
    jit_and_ri32(b, tmp, 127);
    jit_mov_rm64_sib(b, dst, JREG_RBX, tmp, 3U, CPU_OFF_STACK_CACHE);
}

static inline void emit_load_val_op(IvoryJitBuf *b, JitReg dst, JitReg tmp,
                                    uint32_t imm, bool signed_imm, bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    *out_sp_pop = false;

    if (mode == 3U) {
        uint32_t payload = signed_imm ? (uint32_t)(int32_t)(int8_t)off : off;
        uint64_t word = (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)payload;
        jit_mov_ri64(b, dst, word);
    } else if (mode == 2U && off == 0U) {
        *out_sp_pop = true;
        jit_mov_rr64(b, dst, JREG_R12);
    } else {
        emit_load_ea_word(b, dst, tmp, imm);
    }
}

static inline void emit_load_bin_args(IvoryJitBuf *b, uint32_t imm, bool signed_imm,
                                      bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 2U && off == 0U) {
        *out_sp_pop = true;
        jit_mov_rr64(b, JREG_R10, JREG_R12);
        jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    } else {
        *out_sp_pop = false;
        jit_mov_rr64(b, JREG_R9, JREG_R12);
        emit_load_val_op(b, JREG_R10, JREG_RAX, imm, signed_imm, out_sp_pop);
    }
}

static inline void emit_commit_bin_pop(IvoryJitBuf *b, JitReg res_reg, bool sp_pop, bool do_wt) {
    if (sp_pop) {
        jit_sub_ri32(b, JREG_R13, 1);
    }
    if (res_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, res_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_commit_unary(IvoryJitBuf *b, JitReg res_reg, bool sp_pop, bool do_wt) {
    if (!sp_pop) {
        jit_add_ri32(b, JREG_R13, 1);
    }
    if (res_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, res_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_check_dtp(JitPageCtx *pc, JitReg reg, uint32_t dtp,
                                  uint32_t k, uint32_t slot) {
    IvoryJitBuf *b = &pc->jb;
    jit_mov_rr64(b, JREG_RAX, reg);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_al_i8(b, 0x3FU);
    jit_cmp_al_i8(b, (uint8_t)dtp);
    jit_emit_jcc_bail(pc, JCC_NE, k, slot);
}

/* Single-branch check that BOTH %r9 and %r10 have DTP_FIXNUM (8), skipping
 * any operand already statically proven to be DTP_FIXNUM! */
static inline void emit_check_bin_fixnum(JitPageCtx *pc, uint32_t imm, bool sp_pop,
                                         bool tos_is_fixnum, uint32_t k, uint32_t slot) {
    bool arg1_known = (!sp_pop && tos_is_fixnum);
    bool arg2_known = (((imm >> 8) & 3U) == 3U) || (sp_pop && tos_is_fixnum);
    if (arg1_known && arg2_known) {
        return;
    }
    if (arg1_known) {
        emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        return;
    }
    if (arg2_known) {
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        return;
    }
    /* Combined 1-branch check: (((r9>>32)^8) | ((r10>>32)^8)) & 0x3F == 0 */
    IvoryJitBuf *b = &pc->jb;
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_xor_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jit_mov_rr64(b, JREG_RCX, JREG_R10);
    jit_shr_ri64(b, JREG_RCX, 32U);
    jit_xor_ri32(b, JREG_RCX, ASM_DTP_FIXNUM);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_test_ri32(b, JREG_RAX, 0x3FU);
    jit_emit_jcc_bail(pc, JCC_NE, k, slot);
}

static void emit_branch_to_slot(JitPageCtx *pc, int32_t target_slot, uint32_t L,
                                bool check_back_irq, int32_t fallthrough_slot) {
    IvoryJitBuf *b = &pc->jb;
    jit_sub_ri64(b, JREG_R15, (int32_t)L);

    if (target_slot >= 0 && target_slot < 512) {
        jit_emit_jcc_bexit(pc, JCC_E, target_slot);
        if (check_back_irq) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x00400000)); /* CR.call_started */
            uint32_t j_cs = jit_jcc_rel8_ph(b, JCC_NE);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x38000000)); /* trace bits */
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            /* CR.trap_mode >= 2 (TRAP/FEP): neither IRQ nor preempt_reg can fire */
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x80000000));
            uint32_t j_tm2 = jit_jcc_rel8_ph(b, JCC_NE);
            /* CR.trap_mode == 1 (EXTRA_STACK): skip preempt & low-prio IRQ, check HP IRQ only */
            jit_mov_rm64(b, JREG_RCX, JREG_RBP, CTX_OFF_IRQ_ACTIVE_PTR);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x40000000));
            uint32_t j_extra = jit_jcc_rel8_ph(b, JCC_NE);
            /* EMULATOR mode (trap_mode == 0): check preempt_reg & any IRQ */
            jit_test_mi8(b, JREG_RBX, CPU_OFF_PREEMPT_REG, 1U);
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            jit_cmp_mi32(b, JREG_RCX, 0, 0);
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            uint32_t j_done = jit_jmp_rel8_ph(b);
            jit_patch_rel8(b, j_extra, b->pos);
            jit_test_mi32(b, JREG_RCX, 0, UINT32_C(0x4FF7FF0D)); /* MERLIN_IRQ_HP_MASK */
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            jit_patch_rel8(b, j_cs, b->pos);
            jit_patch_rel8(b, j_tm2, b->pos);
            jit_patch_rel8(b, j_done, b->pos);
        }
        if (target_slot != fallthrough_slot) {
            jit_emit_jmp_intra(pc, (uint16_t)target_slot);
        }
    } else {
        int32_t word_off = 0;
        uint32_t phase = 0U;
        jit_slot_to_word_phase(target_slot, &word_off, &phase);
        jit_mov_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
        if (word_off != 0) {
            jit_add_ri32(b, JREG_RAX, word_off);
        }
        jit_mov_ri32(b, JREG_RCX, phase);
        jit_emit_jmp_stub(pc,
                          check_back_irq ? pc->stubs->cross_page_chk_irq : pc->stubs->cross_page,
                          check_back_irq ? pc->isl_cross_page_chk_irq : pc->isl_cross_page);
    }
}

/* ========================================================================== *
 * 7. PASS 3: PREDICATE CONDITION EVALUATOR (SHARED BY STANDALONE & FUSED)    *
 * ========================================================================== */

static JitCC emit_pred_cond(JitPageCtx *pc, const IvoryDecodedSlot *s, uint16_t hid,
                            uint32_t k, uint32_t slot, bool tos_is_fixnum,
                            int32_t *out_pred_delta) {
    IvoryJitBuf *b = &pc->jb;
    bool sp_pop = false;

    switch (hid) {
    case OP_PUSH: {
        emit_load_ea_word(b, JREG_RAX, JREG_RAX, s->imm);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        *out_pred_delta = 1;
        return JCC_NE;
    }

    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t field = ((hid & 3U) << 2) | ((imm10 >> 8) & 3U);
        uint32_t bit_base = field * 4U;
        uint32_t mask = imm10 & 0xFFU;
        uint64_t dtp_mask64 = 0ULL;
        for (uint32_t dtp = 0U; dtp < 64U; dtp++) {
            uint32_t bi = (dtp - bit_base) & 63U;
            if (bi < 8U && ((mask >> bi) & 1U) != 0U) {
                dtp_mask64 |= (UINT64_C(1) << dtp);
            }
        }
        jit_mov_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_ri64(b, JREG_RCX, dtp_mask64);
        jit_bt_rr64(b, JREG_RCX, JREG_RAX);
        *out_pred_delta = ((hid & 4U) != 0U) ? 1 : 0;
        return JCC_B;
    }

    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP: {
        uint32_t mode = (s->imm >> 8) & 3U;
        uint32_t off  = s->imm & 0xFFU;
        if (mode == 2U && off == 0U) {
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            jit_test_rr32(b, JREG_R12, JREG_R12);
            *out_pred_delta = 0;
        } else {
            emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
            if (mode != 3U) {
                emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
            }
            jit_test_rr32(b, JREG_R10, JREG_R10);
            *out_pred_delta = 1;
        }
        if (hid == OP_ZEROP)  { return JCC_E; }
        if (hid == OP_MINUSP) { return JCC_S; }
        return JCC_G;
    }

    case OP_ENDP: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_sub_ri32(b, JREG_RAX, ASM_DTP_NIL);
        jit_cmp_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_A, k, slot);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        *out_pred_delta = sp_pop ? 0 : 1;
        return JCC_E;
    }

    case OP_EQ:
    case OP_EQ_NO_POP: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            *out_pred_delta = (hid == OP_EQ_NO_POP) ? 1 : 0;
            if (tos_is_fixnum) {
                jit_cmp_ri32(b, JREG_R12, imm8);
                return JCC_E;
            }
            uint64_t word = (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)(uint32_t)imm8;
            jit_mov_ri64(b, JREG_RAX, word);
            jit_xor_rr64(b, JREG_RAX, JREG_R12);
            jit_shl_ri64(b, JREG_RAX, 26U);
            return JCC_E;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_xor_rr64(b, JREG_R9, JREG_R10);
        jit_shl_ri64(b, JREG_R9, 26U);
        *out_pred_delta = (hid == OP_EQ_NO_POP) ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        return JCC_E;
    }

    case OP_EQL:
    case OP_EQL_NO_POP: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RAX, JREG_R9);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
        uint32_t j_diff_dtp = jit_jcc_rel8_ph(b, JCC_NE);
        jit_cmp_rr32(b, JREG_R9, JREG_R10);
        uint32_t j_eq_ptr = jit_jcc_rel8_ph(b, JCC_E);
        jit_sub_ri32(b, JREG_RAX, ASM_DTP_DOUBLE_FLOAT);
        jit_cmp_ri32(b, JREG_RAX, 4);
        jit_emit_jcc_bail(pc, JCC_BE, k, slot);
        jit_patch_rel8(b, j_diff_dtp, b->pos);
        jit_mov_ri32(b, JREG_RAX, 1U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_done = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_eq_ptr, b->pos);
        jit_xor_rr32(b, JREG_RAX, JREG_RAX);
        jit_patch_rel8(b, j_done, b->pos);
        *out_pred_delta = (hid == OP_EQL_NO_POP) ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        return JCC_E;
    }

    case OP_LESSP:
    case OP_LESSP_NO_POP:
    case OP_GREATERP:
    case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER:
    case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST:
    case OP_LOGTEST_NO_POP: {
        bool is_np = (hid == OP_LESSP_NO_POP || hid == OP_GREATERP_NO_POP ||
                      hid == OP_EQUAL_NUMBER_NO_POP || hid == OP_LOGTEST_NO_POP);
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            *out_pred_delta = is_np ? 1 : 0;
            if (hid == OP_LOGTEST || hid == OP_LOGTEST_NO_POP) {
                jit_test_ri32(b, JREG_R12, (uint32_t)imm8);
                return JCC_NE;
            }
            jit_cmp_ri32(b, JREG_R12, imm8);
            if (hid == OP_LESSP || hid == OP_LESSP_NO_POP)       { return JCC_L; }
            if (hid == OP_GREATERP || hid == OP_GREATERP_NO_POP) { return JCC_G; }
            return JCC_E;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        *out_pred_delta = is_np ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        if (hid == OP_LOGTEST || hid == OP_LOGTEST_NO_POP) {
            jit_test_rr32(b, JREG_R9, JREG_R10);
            return JCC_NE;
        }
        jit_cmp_rr32(b, JREG_R9, JREG_R10);
        if (hid == OP_LESSP || hid == OP_LESSP_NO_POP)       { return JCC_L; }
        if (hid == OP_GREATERP || hid == OP_GREATERP_NO_POP) { return JCC_G; }
        return JCC_E;
    }

    default:
        *out_pred_delta = 0;
        return JCC_E;
    }
}

/* ========================================================================== *
 * 8. PASS 3: COMPACT SINGLE-INSTRUCTION EMITTER                              *
 * ========================================================================== */

/* True iff op (next_slot, next_hid) CANNOT bail, reads ONLY %r12/IMM (never stack_cache
 * via FP/LP/SP-idx), and overwrites stack_cache[sp] at the exact same sp — allowing the
 * immediately preceding op to safely elide its dead emit_write_through_tos()! */
static inline bool jit_next_overwrites_tos_safely(const IvoryDecodedSlot *ns, uint16_t nhid,
                                                  bool next_tos_is_fixnum) {
    uint32_t mode = (ns->imm >> 8) & 3U;
    uint32_t off  = ns->imm & 0xFFU;
    switch (nhid) {
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
        return true;
    case OP_SET_TAG:
    case OP_POINTER_PLUS:
    case OP_POINTER_DIFFERENCE:
    case OP_EQ:
        return (mode == 3U);
    case OP_TAG:
        return (mode == 2U && off == 0U);
    case OP_LDB:
        return next_tos_is_fixnum;
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_LOGAND:
    case OP_LOGIOR:
    case OP_LOGXOR:
    case OP_LESSP:
    case OP_GREATERP:
    case OP_EQUAL_NUMBER:
    case OP_LOGTEST:
        return next_tos_is_fixnum && (mode == 3U);
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
        return next_tos_is_fixnum && (mode == 2U && off == 0U);
    default:
        return false;
    }
}

/* Predict statically whether emitting (s, hid) with tos_is_fixnum produces a DTP_FIXNUM TOS */
static inline bool jit_op_produces_fixnum(const IvoryDecodedSlot *s, uint16_t hid,
                                          bool tos_is_fixnum) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    bool sp_pop = (mode == 2U && off == 0U);
    if (hid >= 256U) {
        if (hid == HANDLER_FW_PUSH_CONST) {
            return ((s->aux & 0x3FU) == ASM_DTP_FIXNUM);
        }
        return (hid == HANDLER_FW_CALL_COMPILED_EVEN ||
                hid == HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH ||
                hid == HANDLER_FW_CALL_COMPILED_ODD ||
                hid == HANDLER_FW_CALL_COMPILED_ODD_PREFETCH);
    }
    switch (hid) {
    case OP_NO_OP:
    case OP_MOVEM:
    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
        return tos_is_fixnum;
    case OP_PUSH:
        return (mode == 3U) || (sp_pop && tos_is_fixnum);
    case OP_TAG:
    case OP_ADD:
    case OP_SUB:
    case OP_UNARY_MINUS:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_DIFFERENCE:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_P_LDB:
    case OP_DPB:
    case OP_LOGAND:
    case OP_LOGIOR:
    case OP_LOGXOR:
    case OP_LSH:
    case OP_ASH:
        return true;
    case OP_POINTER_PLUS:
        return (!sp_pop && tos_is_fixnum);
    case OP_SET_TAG:
        return (mode == 3U) && ((s->imm & 0x3FU) == ASM_DTP_FIXNUM);
    case OP_MEMORY_READ:
    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
        return (((s->imm >> 5) & 1U) != 0U);
    default:
        return false;
    }
}

static bool emit_single_op(JitPageCtx *pc, const IvoryDecodedSlot *s, uint16_t hid,
                           uint32_t k, uint32_t slot, uint32_t L,
                           bool tos_is_fixnum, int32_t fallthrough_slot, bool do_wt) {
    IvoryJitBuf *b = &pc->jb;
    bool sp_pop = false;

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST: {
            uint64_t w = ((uint64_t)s->aux << 32) | (uint64_t)s->imm;
            jit_mov_ri64(b, JREG_R12, w);
            emit_commit_push(b, JREG_R12, do_wt);
            return ((s->aux & 0x3FU) == ASM_DTP_FIXNUM);
        }
        case HANDLER_FW_PUSH_EVCP: {
            jit_mov_ri32(b, JREG_RAX, s->imm);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
            jit_clear_cdr64(b, JREG_R10);
            emit_commit_push(b, JREG_R10, do_wt);
            return false;
        }
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH: {
            jit_mov_ri32(b, JREG_RAX, s->imm);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_fw_call_indirect, pc->isl_stub_fw_call_indirect);
            return false;
        }
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH: {
            uint64_t tag = (hid == HANDLER_FW_CALL_COMPILED_EVEN ||
                            hid == HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH)
                               ? (uint64_t)(ASM_TAG_EVEN_PC_HI)
                               : (uint64_t)(ASM_TAG_ODD_PC_HI);
            jit_mov_ri64(b, JREG_R10, tag | (uint64_t)s->imm);
            /* saved_cont = (continuation & NO_CDR) | CDR_JUMP */
            jit_mov_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CONT);
            jit_clear_cdr64(b, JREG_RAX);
            jit_bts_ri64(b, JREG_RAX, 38U);
            jit_bts_ri64(b, JREG_RAX, 39U);
            jit_lea_disp32(b, JREG_RDX, JREG_R13, 1);
            jit_and_ri32(b, JREG_RDX, 127);
            jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
            /* saved_cr = CDR_JUMP | DTP_FIXNUM | cr.raw */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_CDR_JUMP_HI) | (uint64_t)(ASM_TAG_FIXNUM_HI));
            jit_or_rr64(b, JREG_RAX, JREG_RCX);
            jit_add_ri32(b, JREG_R13, 2);
            jit_mov_rr64(b, JREG_R12, JREG_RAX);
            emit_write_through_tos(b);
            /* CR.call_started = 1 (bit 22), CR.extra_argument = 0 (bit 8); continuation = %r10 */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000100));
            jit_or_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x00400000));
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R10);
            return true; /* saved_cr is DTP_FIXNUM */
        }
        default:
            return false;
        }
    }

    switch (hid) {
    case OP_NO_OP:
        return tos_is_fixnum;

    case OP_PUSH: {
        bool is_imm = (((s->imm >> 8) & 3U) == 3U);
        emit_load_val_op(b, JREG_R12, JREG_RAX, s->imm, false, &sp_pop);
        if (!is_imm) {
            jit_clear_cdr64(b, JREG_R12);
        }
        emit_commit_unary(b, JREG_R12, sp_pop, do_wt);
        return is_imm || (sp_pop && tos_is_fixnum);
    }

    case OP_PUSH_N_NILS: {
        uint32_t n = s->imm & 0xFFU;
        if (n == 0U) {
            return tos_is_fixnum;
        }
        jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_WORD_NIL));
        for (uint32_t i = 1U; i <= n; i++) {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, (int32_t)i);
            jit_and_ri32(b, JREG_RAX, 127);
            jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        }
        jit_add_ri32(b, JREG_R13, (int32_t)n);
        return false;
    }

    case OP_PUSH_ADDRESS: {
        emit_compute_ea(b, JREG_R12, s->imm);
        jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
        jit_or_rr64(b, JREG_R12, JREG_RCX);
        emit_commit_push(b, JREG_R12, do_wt);
        return false;
    }

    case OP_PUSH_ADDRESS_SP_RELATIVE: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop);
        if (((s->imm >> 8) & 3U) != 3U && !(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R13);
        jit_sub_rr32(b, JREG_RAX, JREG_R10);
        jit_sub_ri32(b, JREG_RAX, 1);
        jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
        jit_or_rr64(b, JREG_RAX, JREG_RCX);
        emit_commit_unary(b, JREG_RAX, sp_pop, do_wt);
        return false;
    }

    case OP_PUSH_INSTANCE_VARIABLE: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0xFFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_push_instance_var, pc->isl_stub_push_instance_var);
        return false;
    }

    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 7U));
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_push_lexical_var, pc->isl_stub_push_lexical_var);
        return false;
    }

    case OP_TAKE_VALUES: {
        jit_mov_ri32(b, JREG_RDI, s->imm & 0xFFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_take_values, pc->isl_stub_take_values);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_POP: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_sub_ri32(b, JREG_R13, 1);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        emit_reload_tos(b);
        return false;
    }

    case OP_MOVEM: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        return tos_is_fixnum;
    }

    case OP_SET_SP_TO_ADDRESS: {
        emit_compute_ea(b, JREG_R13, s->imm);
        emit_reload_tos(b);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_SET_SP_TO_ADDRESS_SAVE_TOS: {
        emit_compute_ea(b, JREG_R13, s->imm);
        emit_write_through_tos(b);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_STACK_BLT_ADDRESS: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_stack_blt_address, pc->isl_stub_stack_blt_address);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    /* --- Control Flow & Call Terminators --- */
    case OP_START_CALL: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_start_call, pc->isl_stub_start_call);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_BRANCH: {
        int32_t delta = jit_sign_ext10(s->imm);
        if (delta == 0) {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, fallthrough_slot);
        return false;
    }

    case 0060U: case 0061U: case 0062U: case 0063U:
    case 0064U: case 0065U: case 0066U: case 0067U:
    case 0070U: case 0071U: case 0072U: case 0073U:
    case 0074U: case 0075U: case 0076U: case 0077U: {
        bool on_true;
        uint32_t tp, ep;
        jit_cond_branch_info(hid, &on_true, &tp, &ep);
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;

        jit_mov_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        uint32_t j_nt = jit_jcc_rel8_ph(b, on_true ? JCC_E : JCC_NE);

        if (delta == 0) {
            jit_emit_jmp_bail(pc, k, slot);
        } else {
            emit_adjust_sp_and_reload(b, -(int32_t)tp);
            emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        }

        jit_patch_rel8(b, j_nt, b->pos);
        emit_adjust_sp_and_reload(b, -(int32_t)ep);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_LOOP_DECREMENT_TOS: {
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R12);
        jit_sub_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_mov_rr32(b, JREG_R8, JREG_RAX);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        emit_write_through_tos(b);
        jit_test_rr32(b, JREG_R8, JREG_R8);
        uint32_t j_nt = jit_jcc_rel8_ph(b, JCC_LE);
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        jit_patch_rel8(b, j_nt, b->pos);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_LOOP_INCREMENT_TOS_LESS_THAN: {
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R12);
        jit_add_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_mov_rr32(b, JREG_R8, JREG_R12);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        emit_write_through_tos(b);
        jit_cmp_rr32(b, JREG_R8, JREG_R9);
        uint32_t j_nt = jit_jcc_rel8_ph(b, JCC_GE);
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        jit_patch_rel8(b, j_nt, b->pos);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_JUMP: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_cmp_ri32(b, JREG_RCX, 1);
        jit_emit_jcc_bail(pc, JCC_A, k, slot);
        if (sp_pop) {
            emit_adjust_sp_and_reload(b, -1);
        }
        jit_bt_ri64(b, JREG_R10, 39U);
        uint32_t j_no_cdr = jit_jcc_rel8_ph(b, JCC_AE);
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
        jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00800000));
        jit_bt_ri64(b, JREG_R10, 38U);
        uint32_t j_no_b38 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_or_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x00800000));
        jit_patch_rel8(b, j_no_b38, b->pos);
        jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
        jit_patch_rel8(b, j_no_cdr, b->pos);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_sub_ri64(b, JREG_R15, (int32_t)L);
        jit_emit_jmp_stub(pc, pc->stubs->cross_page_chk_irq, pc->isl_cross_page_chk_irq);
        return false;
    }

    case OP_FINISH_CALL_N: {
        int32_t next_slot = (int32_t)slot + (int32_t)s->stride;
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_RSI, (uint32_t)next_slot);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_finish_call_n, pc->isl_stub_finish_call_n);
        return false;
    }

    case OP_RETURN_SINGLE: {
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_return_single, pc->isl_stub_return_single);
        return false;
    }

    case OP_RETURN_MULTIPLE: {
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_return_multiple, pc->isl_stub_return_multiple);
        return false;
    }

    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED: {
        bool rest_acc = (hid == OP_ENTRY_REST_ACCEPTED);
        uint32_t min_b = s->imm & 0xFFU;
        uint32_t max_b = (uint32_t)s->aux;
        uint32_t even_slot = slot & ~UINT32_C(1);
        if (max_b < min_b) {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_CR);
        jit_test_ri32(b, JREG_RCX, UINT32_C(0x00020000));
        uint32_t j_apply = 0U;
        if (rest_acc) {
            j_apply = jit_jcc_rel32_ph(b, JCC_NE);
        } else {
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        }
        jit_and_ri32(b, JREG_RCX, 0xFF);
        if (!rest_acc && min_b == max_b) {
            /* Fixed-arity non-rest fast path (>75% of Lisp functions): direct branch/fall-through */
            jit_cmp_ri32(b, JREG_RCX, (int32_t)min_b);
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
            emit_branch_to_slot(pc, (int32_t)even_slot + 2, L, false, fallthrough_slot);
            return false;
        }
        if (min_b > 0U) {
            jit_cmp_ri32(b, JREG_RCX, (int32_t)min_b);
            jit_emit_jcc_bail(pc, JCC_B, k, slot);
        }
        jit_cmp_ri32(b, JREG_RCX, (int32_t)max_b);
        uint32_t j_rest_no_apply = 0U;
        if (rest_acc) {
            j_rest_no_apply = jit_jcc_rel32_ph(b, JCC_A);
        } else {
            jit_emit_jcc_bail(pc, JCC_A, k, slot);
        }

        if (min_b == max_b) {
            /* OP_ENTRY_REST_ACCEPTED with nargs == min_b == max_b (no rest args passed) */
            emit_branch_to_slot(pc, (int32_t)even_slot + 2, L, false, -1);
        } else {
            int32_t base_slot = (int32_t)even_slot + 2 - 2 * (int32_t)min_b;
            jit_lea_sib32(b, JREG_RAX, JREG_RCX, JREG_RCX, 0U, base_slot);
            jit_sub_ri64(b, JREG_R15, (int32_t)L);
            jit_cmp_ri32(b, JREG_RAX, 512);
            uint32_t j_oob = jit_jcc_rel8_ph(b, JCC_AE);
            jit_test_rr64(b, JREG_R15, JREG_R15);
            jit_jcc_to(b, JCC_E, pc->isl_exit_budget_slot);
            jit_mov_rm64(b, JREG_RCX, JREG_RBP, JCTX_OFF_CUR_SLOTS);
            jit_mov_rm64_sib(b, JREG_RCX, JREG_RCX, JREG_RAX, 3U, 0);
            jit_jmp_r(b, JREG_RCX);
            jit_patch_rel8(b, j_oob, b->pos);
            jit_shr_ri32(b, JREG_RAX, 1U);
            jit_add_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
            jit_mov_ri32(b, JREG_RCX, 0U);
            jit_emit_jmp_stub(pc, pc->stubs->cross_page, pc->isl_cross_page);
        }

        if (rest_acc) {
            int32_t rest_slot = (int32_t)even_slot + 2 * ((int32_t)(max_b - min_b) + 2);

            /* !apply && nargs > max_b (isa_call.c:954-973): set TOS.cdr=CDR_NIL,
             * push DTP_LIST(fp + max_b), branch to rest_slot */
            jit_patch_rel32(b, j_rest_no_apply, b->pos);
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
            jit_cmp_ri32(b, JREG_RAX, 111); /* checks BOTH sp in SC and (sp+1)-sc_lower < 112 */
            jit_emit_jcc_bail(pc, JCC_AE, k, slot);
            jit_lea_disp32(b, JREG_RAX, JREG_R13, 1);
            jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_test_ri32(b, JREG_RAX, 0x7CU);
            jit_emit_jcc_bail(pc, JCC_E, k, slot);
            jit_clear_cdr64(b, JREG_R12);
            jit_bts_ri64(b, JREG_R12, 38U); /* IVORY_CDR_NIL (1) */
            emit_write_through_tos(b);
            if (max_b == 0U) {
                jit_mov_rr32(b, JREG_R12, JREG_R14);
            } else {
                jit_lea_disp32(b, JREG_R12, JREG_R14, (int32_t)max_b);
            }
            jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_TAG_LIST_HI));
            jit_or_rr64(b, JREG_R12, JREG_RAX);
            jit_add_ri32(b, JREG_R13, 1);
            emit_write_through_tos(b);
            emit_branch_to_slot(pc, rest_slot, L, false, -1);

            /* apply && nargs == max_b (isa_call.c:981-996): set TOS.cdr=CDR_NIL, branch to rest_slot */
            jit_patch_rel32(b, j_apply, b->pos);
            jit_and_ri32(b, JREG_RCX, 0xFF);
            jit_cmp_ri32(b, JREG_RCX, (int32_t)max_b);
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
            jit_cmp_ri32(b, JREG_RAX, 128);
            jit_emit_jcc_bail(pc, JCC_AE, k, slot);
            jit_clear_cdr64(b, JREG_R12);
            jit_bts_ri64(b, JREG_R12, 38U); /* IVORY_CDR_NIL (1) */
            emit_write_through_tos(b);
            emit_branch_to_slot(pc, rest_slot, L, false, fallthrough_slot);
        }
        return false;
    }

    /* --- Standalone Predicates --- */
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP: {
        int32_t p_delta = 0;
        JitCC cc_true = emit_pred_cond(pc, s, hid, k, slot, tos_is_fixnum, &p_delta);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_mov_ri64(b, JREG_R8,  (uint64_t)(ASM_WORD_T));
        jit_cmov_rr64(b, cc_true, JREG_RAX, JREG_R8);
        if (p_delta != 0) {
            jit_add_ri32(b, JREG_R13, p_delta);
        }
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return false;
    }

    case OP_TAG: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_shr_ri64(b, JREG_R10, 32U);
        jit_and_ri32(b, JREG_R10, 0xFF);
        jit_tag_fixnum64(b, JREG_R10);
        emit_commit_unary(b, JREG_R10, sp_pop, do_wt);
        return true;
    }

    /* --- Arithmetic & Bitfields --- */
    case OP_ADD:
    case OP_SUB:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE: {
        if (((s->imm >> 8) & 3U) == 3U) {
            uint32_t imm8 = s->imm & 0xFFU; /* UNSIGNED imm (isa_arith.c:705/792) */
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (hid == OP_ADD || hid == OP_SUB) {
                jit_mov_rr32(b, JREG_RAX, JREG_R12);
                if (imm8 != 0U) {
                    if (hid == OP_ADD) { jit_add_ri32(b, JREG_RAX, (int32_t)imm8); }
                    else               { jit_sub_ri32(b, JREG_RAX, (int32_t)imm8); }
                    jit_emit_jcc_bail(pc, JCC_O, k, slot);
                }
                jit_tag_fixnum64(b, JREG_RAX);
                jit_mov_rr64(b, JREG_R12, JREG_RAX);
            } else {
                if (imm8 != 0U) {
                    if (hid == OP_32_BIT_PLUS) { jit_add_ri32(b, JREG_R12, (int32_t)imm8); }
                    else                       { jit_sub_ri32(b, JREG_R12, (int32_t)imm8); }
                } else {
                    jit_mov_rr32(b, JREG_R12, JREG_R12);
                }
                jit_tag_fixnum64(b, JREG_R12);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, false, &sp_pop); /* UNSIGNED imm (isa_arith.c:705/792) */
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_ADD || hid == OP_32_BIT_PLUS) {
            jit_add_rr32(b, JREG_RAX, JREG_R10);
        } else {
            jit_sub_rr32(b, JREG_RAX, JREG_R10);
        }
        if (hid == OP_ADD || hid == OP_SUB) {
            jit_emit_jcc_bail(pc, JCC_O, k, slot);
        }
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_UNARY_MINUS: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop); /* UNSIGNED imm */
        if (((s->imm >> 8) & 3U) != 3U && !(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_neg_r32(b, JREG_RAX);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_unary(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_LOGAND:
    case OP_LOGXOR:
    case OP_LOGIOR: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (hid == OP_LOGAND)      { jit_and_ri32(b, JREG_R12, imm8); }
            else if (hid == OP_LOGXOR) { jit_xor_ri32(b, JREG_R12, imm8); }
            else                       { jit_or_ri32(b, JREG_R12, imm8); }
            jit_tag_fixnum64(b, JREG_R12);
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_LOGAND)      { jit_and_rr32(b, JREG_RAX, JREG_R10); }
        else if (hid == OP_LOGXOR) { jit_xor_rr32(b, JREG_RAX, JREG_R10); }
        else                       { jit_or_rr32(b, JREG_RAX, JREG_R10); }
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_LSH: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t sh = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (sh >= 32 || sh <= -32) {
                jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_TAG_FIXNUM_HI));
            } else {
                if (sh > 0)      { jit_shl_ri32(b, JREG_R12, (uint8_t)sh); }
                else if (sh < 0) { jit_shr_ri32(b, JREG_R12, (uint8_t)(-sh)); }
                else             { jit_mov_rr32(b, JREG_R12, JREG_R12); }
                jit_tag_fixnum64(b, JREG_R12);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_right = jit_jcc_rel8_ph(b, JCC_S);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_z1 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_shlx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d1 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_right, b->pos);
        jit_neg_r32(b, JREG_R10);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_z2 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_shrx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d2 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_z1, b->pos);
        jit_patch_rel8(b, j_z2, b->pos);
        jit_mov_ri32(b, JREG_RAX, 0U);
        jit_patch_rel8(b, j_d1, b->pos);
        jit_patch_rel8(b, j_d2, b->pos);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_ASH: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t sh = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (sh <= 0) {
                if (sh == 0) {
                    jit_mov_rr32(b, JREG_R12, JREG_R12);
                } else {
                    jit_sar_ri32(b, JREG_R12, (sh <= -32) ? 31U : (uint8_t)(-sh));
                }
                jit_tag_fixnum64(b, JREG_R12);
            } else if (sh < 32) {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_R12);
                jit_shl_ri64(b, JREG_RAX, (uint8_t)sh);
                jit_movsx_r64_r32(b, JREG_RCX, JREG_RAX);
                jit_cmp_rr64(b, JREG_RAX, JREG_RCX);
                jit_emit_jcc_bail(pc, JCC_NE, k, slot);
                jit_mov_rr32(b, JREG_R12, JREG_RAX);
                jit_tag_fixnum64(b, JREG_R12);
            } else {
                jit_test_rr32(b, JREG_R12, JREG_R12);
                jit_emit_jcc_bail(pc, JCC_NE, k, slot);
                jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_TAG_FIXNUM_HI));
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        jit_test_rr32(b, JREG_R9, JREG_R9);
        uint32_t j_d1 = jit_jcc_rel8_ph(b, JCC_E);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_d2 = jit_jcc_rel8_ph(b, JCC_E);
        uint32_t j_right = jit_jcc_rel8_ph(b, JCC_S);
        jit_cmp_ri32(b, JREG_R10, 32);
        jit_emit_jcc_bail(pc, JCC_AE, k, slot);
        jit_movsx_r64_r32(b, JREG_RAX, JREG_R9);
        jit_mov_rr32(b, JREG_RCX, JREG_R10);
        jit_shlx64(b, JREG_RAX, JREG_RAX, JREG_RCX);
        jit_movsx_r64_r32(b, JREG_RCX, JREG_RAX);
        jit_cmp_rr64(b, JREG_RAX, JREG_RCX);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_d3 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_right, b->pos);
        jit_neg_r32(b, JREG_R10);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_rsat = jit_jcc_rel8_ph(b, JCC_AE);
        jit_sarx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d4 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_rsat, b->pos);
        jit_sar_ri32(b, JREG_RAX, 31U);
        jit_patch_rel8(b, j_d1, b->pos);
        jit_patch_rel8(b, j_d2, b->pos);
        jit_patch_rel8(b, j_d3, b->pos);
        jit_patch_rel8(b, j_d4, b->pos);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT: {
        emit_compute_ea(b, JREG_RDI, s->imm);
        jit_mov_rr32(b, JREG_RCX, JREG_RDI);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        if (hid != OP_POINTER_INCREMENT) {
            emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_DECREMENT) {
            jit_sub_ri32(b, JREG_RAX, 1);
        } else {
            jit_add_ri32(b, JREG_RAX, 1);
        }
        if (hid != OP_POINTER_INCREMENT) {
            jit_emit_jcc_bail(pc, JCC_O, k, slot);
        }
        jit_shr_ri64(b, JREG_R9, 32U);
        jit_shl_ri64(b, JREG_R9, 32U);
        jit_or_rr64(b, JREG_R9, JREG_RAX);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R9);
        jit_cmp_rr32(b, JREG_RDI, JREG_R13);
        jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_R9);
        return tos_is_fixnum; /* DTP of TOS unchanged */
    }

    case OP_POINTER_PLUS: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (imm8 == 0) {
                jit_clear_cdr64(b, JREG_R12);
            } else {
                jit_lea_disp32(b, JREG_RAX, JREG_R12, imm8);
                jit_mov_ri64(b, JREG_RCX, UINT64_C(0x0000003F00000000));
                jit_and_rr64(b, JREG_R12, JREG_RCX);
                jit_or_rr64(b, JREG_R12, JREG_RAX);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return tos_is_fixnum;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_lea_sib32(b, JREG_RAX, JREG_R9, JREG_R10, 0U, 0);
        jit_mov_ri64(b, JREG_RCX, UINT64_C(0x0000003F00000000));
        jit_and_rr64(b, JREG_R9, JREG_RCX);
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return (!sp_pop && tos_is_fixnum);
    }

    case OP_POINTER_DIFFERENCE: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (imm8 != 0) {
                jit_sub_ri32(b, JREG_R12, imm8);
            } else {
                jit_mov_rr32(b, JREG_R12, JREG_R12);
            }
            jit_tag_fixnum64(b, JREG_R12);
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        jit_sub_rr32(b, JREG_RAX, JREG_R10);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_SET_TAG: {
        if (((s->imm >> 8) & 3U) == 3U) {
            uint64_t tag_byte = (uint64_t)(s->imm & 0xFFU);
            jit_mov_rr32(b, JREG_R12, JREG_R12); /* zero-extend low 32-bit ptr */
            if (tag_byte != 0U) {
                jit_mov_ri64(b, JREG_RAX, tag_byte << 32);
                jit_or_rr64(b, JREG_R12, JREG_RAX);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return ((tag_byte & 0x3FU) == ASM_DTP_FIXNUM);
        }
        emit_load_bin_args(b, s->imm, false, &sp_pop);
        if (!(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_movzx_r32_r8(b, JREG_RAX, JREG_R10);
        jit_shl_ri64(b, JREG_RAX, 32U);
        jit_mov_rr32(b, JREG_R9, JREG_R9);
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return false;
    }

    case OP_LDB:
    case OP_CHAR_LDB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t rot   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        if (!(hid == OP_LDB && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R12,
                           (hid == OP_LDB) ? ASM_DTP_FIXNUM : ASM_DTP_CHARACTER, k, slot);
        }
        if (rot != 0U) {
            jit_rorx32(b, JREG_R12, JREG_R12, (uint8_t)((32U - rot) & 31U));
        } else {
            jit_mov_rr32(b, JREG_R12, JREG_R12);
        }
        if (size < 32U) {
            jit_and_ri32(b, JREG_R12, (int32_t)((UINT32_C(1) << size) - 1U));
        }
        jit_tag_fixnum64(b, JREG_R12);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_P_LDB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t rot   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        jit_mov_ri32(b, JREG_RSI, UINT32_C(11) << 6); /* IVORY_MEM_RAW_READ */
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read, pc->isl_stub_memory_read);
        if (rot != 0U) {
            jit_rorx32(b, JREG_R12, JREG_R12, (uint8_t)((32U - rot) & 31U));
        } else {
            jit_mov_rr32(b, JREG_R12, JREG_R12);
        }
        if (size < 32U) {
            jit_and_ri32(b, JREG_R12, (int32_t)((UINT32_C(1) << size) - 1U));
        }
        jit_tag_fixnum64(b, JREG_R12);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_DPB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t pos   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        uint32_t mask32 = (size == 32U) ? UINT32_MAX : ((UINT32_C(1) << size) - 1U);
        uint32_t shifted_mask = mask32 << pos;

        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);

        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (size < 32U) {
            jit_and_ri32(b, JREG_RAX, (int32_t)mask32);
        }
        if (pos > 0U) {
            jit_shl_ri32(b, JREG_RAX, (uint8_t)pos);
        }
        jit_mov_rr32(b, JREG_RCX, JREG_R12);
        jit_and_ri32(b, JREG_RCX, (int32_t)~shifted_mask);
        jit_or_rr32(b, JREG_RAX, JREG_RCX);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_sub_ri32(b, JREG_R13, 1);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_P_DPB: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_p_dpb, pc->isl_stub_p_dpb);
        return false;
    }

    /* --- Compact Shared-Stub Memory, List, Array & Block Operations --- */
    case OP_CAR: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_car, pc->isl_stub_car);
        return false;
    }

    case OP_CDR: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_cdr, pc->isl_stub_cdr);
        return false;
    }

    case OP_RPLACA: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rplaca, pc->isl_stub_rplaca);
        return false;
    }

    case OP_RPLACD: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rplacd, pc->isl_stub_rplacd);
        return false;
    }

    case OP_RGETF: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rgetf, pc->isl_stub_rgetf);
        return false;
    }

    case OP_SET_TO_CAR: {
        emit_compute_ea(b, JREG_RCX, s->imm);
        jit_mov_rr32(b, JREG_RAX, JREG_RCX);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
        jit_mov_rr64(b, JREG_RAX, JREG_R11);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        uint32_t j_nil = jit_jcc_rel8_ph(b, JCC_E);
        jit_cmp_al_i8(b, ASM_DTP_LIST);
        uint32_t j_rd = jit_jcc_rel8_ph(b, JCC_E);
        jit_cmp_al_i8(b, ASM_DTP_LOCATIVE);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_patch_rel8(b, j_rd, b->pos);
        jit_mov_rr32(b, JREG_RAX, JREG_R11);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_clear_cdr64(b, JREG_RAX);
        uint32_t j_done = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_nil, b->pos);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_patch_rel8(b, j_done, b->pos);
        jit_mov_ri64(b, JREG_RDX, (uint64_t)(ASM_CDR_JUMP_HI));
        jit_and_rr64(b, JREG_R11, JREG_RDX);
        jit_or_rr64(b, JREG_RAX, JREG_R11);
        jit_mov_rr32(b, JREG_RDX, JREG_RCX);
        jit_and_ri32(b, JREG_RDX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
        jit_cmp_rr32(b, JREG_RCX, JREG_R13);
        jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_RAX);
        return false;
    }

    case OP_SET_TO_CDR:
    case OP_SET_TO_CDR_PUSH_CAR: {
        bool push_car = (hid == OP_SET_TO_CDR_PUSH_CAR);
        emit_compute_ea(b, JREG_RCX, s->imm);
        jit_mov_rr32(b, JREG_RAX, JREG_RCX);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_RDX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
        jit_mov_rr64(b, JREG_RAX, JREG_RDX);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
        uint32_t j_nil1 = jit_jcc_rel32_ph(b, JCC_E);
        uint32_t j_loc = 0U;
        if (!push_car) {
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
            j_loc = jit_jcc_rel32_ph(b, JCC_E);
        }
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_RDX);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        if (push_car) {
            jit_mov_rr64(b, JREG_R11, JREG_R10);
            jit_clear_cdr64(b, JREG_R11);
        }
        jit_shr_ri64(b, JREG_R10, 38U);
        jit_and_ri32(b, JREG_R10, 3);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_cnext = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_R10, 1);
        uint32_t j_nil2 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_R10, 2);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_lea_disp32(b, JREG_RAX, JREG_RDX, 1);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_clear_cdr64(b, JREG_RAX);
        uint32_t j_d1 = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_cnext, b->pos);
        jit_lea_disp32(b, JREG_RAX, JREG_RDX, 1);
        jit_mov_ri64(b, JREG_R9, (uint64_t)(ASM_TAG_LIST_HI));
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        uint32_t j_d2 = jit_jmp_rel32_ph(b);
        uint32_t j_d3 = 0U;
        if (!push_car) {
            jit_patch_rel32(b, j_loc, b->pos);
            jit_mov_rr32(b, JREG_RAX, JREG_RDX);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
            jit_mov_rr64(b, JREG_RAX, JREG_R10);
            jit_clear_cdr64(b, JREG_RAX);
            j_d3 = jit_jmp_rel32_ph(b);
        }
        jit_patch_rel32(b, j_nil1, b->pos);
        if (push_car) {
            jit_mov_ri64(b, JREG_R11, (uint64_t)(ASM_WORD_NIL));
        }
        jit_patch_rel32(b, j_nil2, b->pos);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_patch_rel32(b, j_d1, b->pos);
        jit_patch_rel32(b, j_d2, b->pos);
        if (!push_car) {
            jit_patch_rel32(b, j_d3, b->pos);
        }
        jit_mov_ri64(b, JREG_R9, (uint64_t)(ASM_CDR_JUMP_HI));
        jit_and_rr64(b, JREG_RDX, JREG_R9);
        jit_or_rr64(b, JREG_RAX, JREG_RDX);
        jit_mov_rr32(b, JREG_RDX, JREG_RCX);
        jit_and_ri32(b, JREG_RDX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
        if (push_car) {
            emit_commit_push(b, JREG_R11, do_wt);
        } else {
            jit_cmp_rr32(b, JREG_RCX, JREG_R13);
            jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_RAX);
        }
        return false;
    }

    case OP_MEMORY_READ: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read, pc->isl_stub_memory_read);
        return (((s->imm >> 5) & 1U) != 0U); /* fixnum_only => TOS is DTP_FIXNUM */
    }

    case OP_MEMORY_READ_ADDRESS: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read_address, pc->isl_stub_memory_read_address);
        return false;
    }

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_RDI, (hid == OP_P_STORE_CONTENTS) ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_write, pc->isl_stub_memory_write);
        return false;
    }

    case OP_STORE_CONDITIONAL: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_store_conditional, pc->isl_stub_store_conditional);
        return false;
    }

    case OP_AREF_1: {
        emit_load_bin_args(b, s->imm, false, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_aref_1, pc->isl_stub_aref_1);
        return false;
    }

    case OP_ASET_1: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_aset_1, pc->isl_stub_aset_1);
        return false;
    }

    case OP_FAST_AREF_1: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_fast_aref_1, pc->isl_stub_fast_aref_1);
        return false;
    }

    case OP_READ_INTERNAL_REGISTER: {
        uint32_t reg_no = s->imm & 0x3FFU;
        bool ret_fix = false;
        if (reg_no == ASM_REG_TOS) {
            jit_mov_rr64(b, JREG_R10, JREG_R12);
            jit_clear_cdr64(b, JREG_R10);
            ret_fix = tos_is_fixnum;
        } else if (reg_no >= 01001U && reg_no <= 01077U) {
            int32_t off = CPU_OFF_SCRATCHPAD + (int32_t)(reg_no - 01000U) * 8;
            jit_mov_rm64(b, JREG_R10, JREG_RBX, off);
            jit_clear_cdr64(b, JREG_R10);
        } else if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
            uint32_t bar_idx = (reg_no >> 7) & 3U;
            jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_BAR0 + (int32_t)bar_idx * 8);
            jit_mov_rr64(b, JREG_RAX, JREG_R10);
            jit_shr_ri64(b, JREG_RAX, 32U);
            jit_and_ri32(b, JREG_RAX, 0x3F);
            jit_mov_rr32(b, JREG_R10, JREG_R10);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
            jit_mov_ri64(b, JREG_RDI, (uint64_t)(ASM_TAG_PHYS_HI));
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
            jit_cmov_rr64(b, JCC_E, JREG_RCX, JREG_RDI);
            jit_or_rr64(b, JREG_R10, JREG_RCX);
        } else {
            bool is_loc = false;
            bool is_fix = false;
            switch (reg_no) {
            case 0001U: jit_mov_rr32(b, JREG_R10, JREG_R14); is_loc = true; break;
            case 0002U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_LP); is_loc = true; break;
            case 0003U: jit_mov_rr32(b, JREG_R10, JREG_R13); is_loc = true; break;
            case 0005U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_SC_LOWER); is_loc = true; break;
            case 0034U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_SC_OVERFLOW); is_loc = true; break;
            case 0012U:
                jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_CONT);
                jit_clear_cdr64(b, JREG_R10);
                break;
            case 0013U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_ALU_CTRL); is_fix = true; break;
            case 0014U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_CR); is_fix = true; break;
            case 0015U:
                jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_CR);
                jit_and_ri32(b, JREG_R10, 0xFF);
                is_fix = true;
                break;
            case 0016U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_EPH_OLDSPACE); is_fix = true; break;
            case 0017U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_ZONE_OLDSPACE); is_fix = true; break;
            case 0044U:
                jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_MEMORY_DATA);
                jit_clear_cdr64(b, JREG_R10);
                break;
            case 0046U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_EXTENSION_REG); is_fix = true; break;
            case 0050U:
                jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_MEMORY_DATA);
                jit_and_ri32(b, JREG_R10, 0x7FFF);
                is_fix = true;
                break;
            default:
                jit_emit_jmp_bail(pc, k, slot);
                return false;
            }
            if (is_loc) {
                jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
                jit_or_rr64(b, JREG_R10, JREG_RCX);
            } else if (is_fix) {
                jit_tag_fixnum64(b, JREG_R10);
                ret_fix = true;
            }
        }
        emit_commit_push(b, JREG_R10, do_wt);
        return ret_fix;
    }

    case OP_WRITE_INTERNAL_REGISTER: {
        uint32_t reg_no = s->imm & 0x3FFU;
        if (reg_no >= 01001U && reg_no <= 01077U) {
            int32_t off = CPU_OFF_SCRATCHPAD + (int32_t)(reg_no - 01000U) * 8;
            jit_mov_mr64(b, JREG_RBX, off, JREG_R12);
        } else if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
            uint32_t bar_idx = (reg_no >> 7) & 3U;
            jit_mov_rr64(b, JREG_RAX, JREG_R12);
            jit_shr_ri64(b, JREG_RAX, 32U);
            jit_and_ri32(b, JREG_RAX, 0x3F);
            jit_mov_rr32(b, JREG_R10, JREG_R12);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
            jit_mov_ri64(b, JREG_RDI, (uint64_t)(ASM_TAG_PHYS_HI));
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
            jit_cmov_rr64(b, JCC_E, JREG_RCX, JREG_RDI);
            jit_or_rr64(b, JREG_R10, JREG_RCX);
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_BAR0 + (int32_t)bar_idx * 8, JREG_R10);
        } else if (reg_no == 0013U) {
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_ALU_CTRL, JREG_R12);
        } else if (reg_no == 0012U) {
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R12);
        } else if (reg_no == 0046U) {
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_EXTENSION_REG, JREG_R12);
        } else {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        emit_adjust_sp_and_reload(b, -1);
        return false;
    }

    case OP_COPROCESSOR_READ: {
        jit_cmp_mi8(b, JREG_RBX, CPU_OFF_EXTERNAL_CLOCK, 0U);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_REM_BUDGET);
        jit_sub_rr64(b, JREG_RAX, JREG_R15);
        if (k > 0U) {
            jit_add_ri64(b, JREG_RAX, (int32_t)k);
        }
        jit_add_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CYCLE_COUNT);
        jit_shr_ri64(b, JREG_RAX, 2U);
        jit_sub_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_FLUSHED_US);
        jit_add_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_US_CLOCK);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_push(b, JREG_RAX, do_wt);
        return true;
    }

    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, 0U);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_write, pc->isl_stub_block_write);
        return (!sp_pop && tos_is_fixnum);
    }

    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ: {
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read, pc->isl_stub_block_read);
        return (((s->imm >> 5) & 1U) != 0U);
    }

    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT: {
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_shift, pc->isl_stub_block_read_shift);
        return (((s->imm >> 5) & 1U) != 0U);
    }

    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_alu, pc->isl_stub_block_read_alu);
        return false;
    }

    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST: {
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_test, pc->isl_stub_block_read_test);
        /* Stub returns via RET only on not-taken (taken tail-chains directly inside stub!) */
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    default:
        jit_emit_jmp_bail(pc, k, slot);
        return false;
    }
}

/* ========================================================================== *
 * 9. PASS 3: BASIC-BLOCK EMITTER (PROLOGUE + BODY + FUSED TAIL)              *
 * ========================================================================== */

void jit_emit_block(JitPageCtx *pc, const JitBlock *blk, int32_t fallthrough_slot) {
    IvoryJitBuf *b = &pc->jb;
    uint16_t s0 = blk->slots[0];

    pc->slot_offs[s0] = (int32_t)b->pos;

    if (blk->first_uncompiled || blk->impossible_bounds) {
        jit_mov_ri32(b, JREG_R8, (uint32_t)s0);
        jit_jmp_to(b, pc->isl_slow_bail);
        return;
    }

    if (blk->len > 1U) {
        jit_cmp_ri64(b, JREG_R15, (int32_t)blk->len);
        jit_emit_jb_low_budget(pc, s0);
    }

    /* Skip redundant entry SC checks on 1-op blocks whose shared stub checks ALL its own SC bounds */
    bool skip_sc_checks = false;
    if (blk->len == 1U) {
        uint16_t h0 = blk->hids[0];
        if (h0 == OP_MEMORY_READ || h0 == OP_MEMORY_READ_ADDRESS ||
            h0 == OP_P_LDB || h0 == OP_P_DPB || h0 == OP_TAKE_VALUES ||
            h0 == OP_PUSH_INSTANCE_VARIABLE || h0 == OP_STACK_BLT_ADDRESS ||
            (h0 >= OP_BLOCK_0_READ && h0 <= OP_BLOCK_3_READ) ||
            (h0 >= OP_BLOCK_0_READ_SHIFT && h0 <= OP_BLOCK_3_READ_SHIFT) ||
            (h0 >= OP_BLOCK_0_READ_ALU && h0 <= OP_BLOCK_3_READ_ALU) ||
            (h0 >= OP_BLOCK_0_READ_TEST && h0 <= OP_BLOCK_3_READ_TEST) ||
            h0 == HANDLER_FW_CALL_INDIRECT || h0 == HANDLER_FW_CALL_INDIRECT_PREFETCH) {
            skip_sc_checks = true;
        }
    }

    bool coalesce_sp_push = (!skip_sc_checks && blk->has_sp_ref && blk->has_push &&
                             blk->min_sp_ref <= blk->min_push_d &&
                             blk->max_sp_ref <= blk->max_push_d &&
                             (blk->max_push_d - blk->min_sp_ref) < 112);

    bool need_sp_chk   = (!skip_sc_checks && blk->has_sp_ref && !coalesce_sp_push &&
                          !(blk->has_push && blk->min_sp_ref >= blk->min_push_d &&
                            blk->max_sp_ref <= blk->max_push_d));
    bool need_push_chk = (!skip_sc_checks && blk->has_push);
    bool need_fp_chk   = (!skip_sc_checks && blk->has_fp_ref);
    bool need_lp_chk   = (!skip_sc_checks && blk->has_lp_ref);
    uint32_t sc_chk_cnt = (need_sp_chk ? 1U : 0U) + (need_push_chk ? 1U : 0U) +
                          (need_fp_chk ? 1U : 0U) + (need_lp_chk ? 1U : 0U);
    bool cached_sc_lower = (sc_chk_cnt >= 2U);
    if (cached_sc_lower) {
        jit_mov_rm32(b, JREG_RDX, JREG_RBX, CPU_OFF_SC_LOWER);
    }

    if (need_sp_chk) {
        int32_t span = blk->max_sp_ref - blk->min_sp_ref;
        if (blk->min_sp_ref == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, blk->min_sp_ref);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - span);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }
    if (need_push_chk) {
        int32_t pspan = blk->max_push_d - blk->min_push_d;
        int32_t rbase = coalesce_sp_push ? blk->min_sp_ref : blk->min_push_d;
        int32_t rspan = blk->max_push_d - rbase;
        if (rbase == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, rbase);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 112 - rspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);

        if (pspan == 0) {
            /* Compact 4-instruction single-watermark overflow check (85% of pushing blocks!) */
            if (blk->max_push_d == 0) {
                jit_mov_rr32(b, JREG_RAX, JREG_R13);
            } else {
                jit_lea_disp32(b, JREG_RAX, JREG_R13, blk->max_push_d);
            }
            jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_test_ri32(b, JREG_RAX, 0x7CU);
            jit_emit_jcc_bail(pc, JCC_E, 0U, s0);
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_and_ri32(b, JREG_RAX, 0x7C);
            if (blk->max_push_d == 0) {
                jit_mov_rr32(b, JREG_RCX, JREG_R13);
            } else {
                jit_lea_disp32(b, JREG_RCX, JREG_R13, blk->max_push_d);
            }
            jit_sub_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, 0x7F);
            jit_cmp_ri32(b, JREG_RCX, 4 + pspan);
            jit_emit_jcc_bail(pc, JCC_B, 0U, s0);
        }
    }
    if (need_fp_chk) {
        int32_t fspan = blk->max_fp_off - blk->min_fp_off;
        if (blk->min_fp_off == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R14);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R14, blk->min_fp_off);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - fspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }
    if (need_lp_chk) {
        int32_t lspan = blk->max_lp_off - blk->min_lp_off;
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_LP);
        if (blk->min_lp_off != 0) {
            jit_add_ri32(b, JREG_RAX, blk->min_lp_off);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - lspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }

    uint32_t body_end = blk->fused_tail ? (blk->len - 2U) : blk->len;
    bool tos_is_fixnum = false;
    for (uint32_t k = 0U; k < body_end; k++) {
        uint16_t slot = blk->slots[k];
        uint16_t hid  = blk->hids[k];
        const IvoryDecodedSlot *s1 = &pc->slots[slot];

        /* Peephole fusion: consecutive same-BAR OP_BLOCK_N_WRITE pair -> stub_block_write_pair
         * (shares 1 Map-Cache/Z31/Bank/io_sram lookup, 1 dcache check, 1 dirty mark!) */
        if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
            k + 1U < body_end && blk->hids[k + 1U] == hid) {
            const IvoryDecodedSlot *s2 = &pc->slots[blk->slots[k + 1U]];
            uint32_t m1 = (s1->imm >> 8) & 3U, o1 = s1->imm & 0xFFU;
            uint32_t m2 = (s2->imm >> 8) & 3U, o2 = s2->imm & 0xFFU;
            bool pop1 = (m1 == 2U && o1 == 0U);
            bool pop2 = (m2 == 2U && o2 == 0U);
            bool dummy_pop = false;

            /* Load val1 into %r9 (SIGNED imm) */
            emit_load_val_op(b, JREG_R9, JREG_RAX, s1->imm, true, &dummy_pop);

            /* Load val2 into %r10 (SIGNED imm, seeing sp_after_1 = cur_sp - pop1) */
            if (m2 == 3U) {
                uint32_t payload = (uint32_t)(int32_t)(int8_t)o2;
                jit_mov_ri64(b, JREG_R10, (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)payload);
            } else if (m2 <= 1U) {
                emit_load_ea_word(b, JREG_R10, JREG_RAX, s2->imm);
            } else if (pop2) {
                if (!pop1) {
                    jit_mov_rr64(b, JREG_R10, JREG_R12);
                } else {
                    jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
                    jit_and_ri32(b, JREG_RAX, 127);
                    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
                }
            } else {
                int32_t sp_off = (int32_t)o2 - 255 - (pop1 ? 1 : 0);
                if (sp_off == 0) {
                    jit_mov_rr64(b, JREG_R10, JREG_R12);
                } else {
                    jit_lea_disp32(b, JREG_RAX, JREG_R13, sp_off);
                    jit_and_ri32(b, JREG_RAX, 127);
                    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
                }
            }

            uint32_t total_pops = (pop1 ? 1U : 0U) + (pop2 ? 1U : 0U);
            jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
            jit_mov_ri32(b, JREG_RSI, 2U); /* bar_inc = 2 */
            jit_mov_ri32(b, JREG_R11, total_pops);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_block_write_pair, pc->isl_stub_block_write_pair);
            if (total_pops != 0U) {
                tos_is_fixnum = false;
            }
            k++;
            continue;
        }

        /* Peephole fusion: OP_PUSH (non-SP-pop) + OP_PUSH (FP/LP/IMM) -> single SP += 2 */
        if (hid == OP_PUSH && k + 1U < body_end && blk->hids[k + 1U] == OP_PUSH) {
            const IvoryDecodedSlot *s2 = &pc->slots[blk->slots[k + 1U]];
            uint32_t m1 = (s1->imm >> 8) & 3U, o1 = s1->imm & 0xFFU;
            uint32_t m2 = (s2->imm >> 8) & 3U;
            if (!(m1 == 2U && o1 == 0U) && (m2 <= 1U || m2 == 3U)) {
                bool dummy_pop = false;
                emit_load_val_op(b, JREG_R10, JREG_RAX, s1->imm, false, &dummy_pop);
                if (m1 != 3U) {
                    jit_clear_cdr64(b, JREG_R10);
                }
                jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
                jit_and_ri32(b, JREG_RCX, 127);
                jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);

                emit_load_val_op(b, JREG_R12, JREG_RAX, s2->imm, false, &dummy_pop);
                if (m2 != 3U) {
                    jit_clear_cdr64(b, JREG_R12);
                }
                jit_add_ri32(b, JREG_R13, 2);
                bool next_fix = (m2 == 3U);
                bool do_wt2 = true;
                if (k + 2U < body_end &&
                    jit_next_overwrites_tos_safely(&pc->slots[blk->slots[k + 2U]],
                                                   blk->hids[k + 2U], next_fix)) {
                    do_wt2 = false;
                }
                if (do_wt2) {
                    emit_write_through_tos(b);
                }
                tos_is_fixnum = next_fix;
                k++;
                continue;
            }
        }

        bool next_fix = jit_op_produces_fixnum(s1, hid, tos_is_fixnum);
        bool do_wt = true;
        if (k + 1U < body_end) {
            if (jit_next_overwrites_tos_safely(&pc->slots[blk->slots[k + 1U]],
                                               blk->hids[k + 1U], next_fix)) {
                do_wt = false;
            }
        } else if (blk->fused_tail &&
                   jit_sign_ext10(pc->slots[blk->slots[blk->len - 1U]].imm) != 0 &&
                   jit_next_overwrites_tos_safely(&pc->slots[blk->slots[blk->len - 2U]],
                                                  blk->hids[blk->len - 2U], next_fix)) {
            do_wt = false;
        }
        int32_t ft = (k + 1U == blk->len) ? fallthrough_slot : -1;
        tos_is_fixnum = emit_single_op(pc, s1, hid, k, slot, blk->len,
                                       tos_is_fixnum, ft, do_wt);
    }

    if (blk->fused_tail) {
        uint32_t k_pred  = blk->len - 2U;
        uint16_t s_pred  = blk->slots[k_pred];
        uint16_t h_pred  = blk->hids[k_pred];
        uint16_t s_br    = blk->slots[blk->len - 1U];
        uint16_t h_br    = blk->hids[blk->len - 1U];
        const IvoryDecodedSlot *br_slot = &pc->slots[s_br];

        bool on_true;
        uint32_t tp, ep;
        jit_cond_branch_info(h_br, &on_true, &tp, &ep);
        int32_t delta = jit_sign_ext10(br_slot->imm);
        int32_t nt_slot = (int32_t)s_br + (int32_t)br_slot->stride;

        int32_t p_delta = 0;
        JitCC cc_true = emit_pred_cond(pc, &pc->slots[s_pred], h_pred, k_pred, s_pred,
                                       tos_is_fixnum, &p_delta);
        JitCC cc_nt = on_true ? (JitCC)(cc_true ^ 1U) : cc_true;
        uint32_t j_nt = jit_jcc_rel8_ph(b, cc_nt);

        if (delta == 0) {
            jit_emit_jmp_bail(pc, k_pred, s_pred);
        } else {
            emit_adjust_sp_and_reload(b, p_delta - (int32_t)tp);
            emit_branch_to_slot(pc, (int32_t)s_br + delta, blk->len, delta <= 0, -1);
        }

        jit_patch_rel8(b, j_nt, b->pos);
        emit_adjust_sp_and_reload(b, p_delta - (int32_t)ep);
        emit_branch_to_slot(pc, nt_slot, blk->len, false, fallthrough_slot);
        return;
    }

    uint16_t last_slot = blk->slots[blk->len - 1U];
    uint16_t last_hid  = blk->hids[blk->len - 1U];
    if (!jit_is_terminator(last_hid)) {
        int32_t next_slot = (int32_t)last_slot + (int32_t)pc->slots[last_slot].stride;
        emit_branch_to_slot(pc, next_slot, blk->len, false, fallthrough_slot);
    }
}


#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
