/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_jit_x64.c — ASQ superblock/4-board lockstep compilers & runtime drivers
 */

#include "ft_asq_jit_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 5. Superblock / Trace Compiler (Canonical Sequential Entry State)          *
 * ========================================================================== */

/* Check if a delay slot (with b_bit == 1 statically known) is active or neutralized */
static bool ds_is_active_when_taken(const FtMicroOp *ds) {
    return (ds->kind == (uint8_t)FT_UOP_SHORT) &&
           (ds->psu_op == 0x0BU || ds->psu_op == 0x0FU ||
            ds->psu_op == 0x05U || ds->psu_op == 0x04U);
}

static bool ds_is_fusable_when_taken(const FtMicroOp *ds) {
    if (ds->valid == 0U) {
        return false;
    }
    if ((ds->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) != 0U) {
        return false;
    }
    if (!ds_is_active_when_taken(ds)) {
        return true; /* Neutralized NOP: compiles to 0 instructions, +1 cycle! */
    }
    if (ds->psu_op == 0x04U || (ds->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U) {
        return false; /* rfi1 or illegal delay-slot control transfer */
    }
    if (uop_is_p3_op(ds) || uop_enqueues_pipe(ds)) {
        return false; /* Keep P3/pipe delay slots in exact C path */
    }
    if ((ds->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (ds->b1_misc & 7U) == 1U) {
        return false; /* Local write in delay slot -> let C check exit_fast */
    }
    if (((ds->bank0 >> 29) & 7U) == 6U) {
        return false; /* ld_rip in delay slot */
    }
    return ipu_op_supported(ds->bank0 & UINT32_C(0x00FFFFFF));
}

/* Emit delay slot body for a TAKEN branch (b_bit == 1 statically known). */
static void emit_taken_delay_slot(IvoryJitBuf *b, const FtAsqJit *jit,
                                  const FtMicroOp *ds, uint32_t ds_pc, uint32_t k_in_blk) {
    if (!ds_is_active_when_taken(ds)) {
        return; /* Neutralized! Zero instructions! */
    }
    FtFixList dummy = { {0}, 0U, false };
    bool may_exit = false;
    emit_insn_body(b, jit, ds, ds_pc, false, k_in_blk, &dummy, &may_exit);
    if (ds->psu_op == 0x0FU) {
        /* ovneuti: stack[tos]++ */
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
        jit_add_ri32(b, JREG_RAX, 1);
        jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
    }
}

/* Helper to emit superblock exit to static or dynamic target PC with cycle delta `k_done` */
static void emit_block_jump_static(IvoryJitBuf *b, const FtAsqJit *jit,
                                   uint32_t start_pc, uint32_t loop_body_off,
                                   uint32_t l_max, uint32_t k_done, uint32_t target_pc,
                                   bool force_exit, uint32_t force_reason) {
    if (k_done != 0U) {
        jit_sub_ri32(b, JREG_R14, (int32_t)k_done);
        jit_add_ri32(b, JREG_R15, (int32_t)k_done);
    }
    if (force_exit) {
        jit_mov_ri32(b, JREG_RCX, target_pc & 0x7FFFU);
        jit_mov_ri32(b, JREG_RAX, force_reason);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        return;
    }
    if (target_pc == start_pc) {
        /* Direct tight backward loop chaining! Zero indirect dispatch! */
        jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
        uint32_t j_loop = jit_jcc_rel32_ph(b, JCC_AE);
        jit_patch_rel32(b, j_loop, loop_body_off);
        jit_mov_ri32(b, JREG_RCX, start_pc & 0x7FFFU);
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        return;
    }
    jit_mov_ri32(b, JREG_RCX, target_pc & 0x7FFFU);
    jb_jmp_stub(b, jit, jit->stub_dispatch_off);
}

/* Emit idle-poll check on a loop-closing backward branch (br/brp/endloop/rts/bsrstk/brstk)
 * when the block may have had NO VRAM/DP/P3/local write.
 * If idle_poll_had_write != 0: fast-clear idle_poll state inline!
 * If idle_poll_had_write == 0 && intr_lvl == 0: call ft_asq_jit_idle_poll_check; if parked, exit! */
static void emit_loop_closer_idle_check(IvoryJitBuf *b, const FtAsqJit *jit,
                                        const FtMicroOp *uop, uint32_t exec_idx,
                                        JitReg target_reg, uint32_t target_imm, bool target_is_reg,
                                        uint32_t k_done, bool blk_had_write,
                                        FtFixList *park_exits) {
    if (blk_had_write) {
        /* Fast path: active draw/P3 loop already set idle_poll_had_write=1 -> just clear it! */
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_pc), 0U);
        jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_fp), 0U);
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
        jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_refresh_fp), 0U);
        return;
    }

    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
    uint32_t j_isr = jit_jcc_rel32_ph(b, JCC_NE);

    jit_cmp_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
    uint32_t j_no_wr = jit_jcc_rel32_ph(b, JCC_E);
    /* Had write earlier before this block -> clear and continue */
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_pc), 0U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_fp), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_refresh_fp), 0U);
    uint32_t j_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_no_wr, b->pos);
    if (target_is_reg) {
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, target_reg);
        jit_mov_rr32(b, C_ARG2, target_reg);
    } else {
        jit_mov_ri32(b, C_ARG2, target_imm & 0x7FFFU);
    }
    jit_mov_rr64(b, C_ARG0, JREG_R12);
    jit_mov_ri32(b, C_ARG1, exec_idx);
    jit_mov_ri32(b, C_ARG3, (uint32_t)uop->kind);
    jb_set_c_arg4_i32(b, uop->bank0);
    jb_set_c_arg5_i32(b, uop->bank1);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_idle_poll_check);
    if (target_is_reg) {
        jit_mov_rm32(b, target_reg, JREG_RSP, LSLOT_TMP_TARGET);
    }
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    if (park_exits != NULL) {
        ft_fl_add(park_exits, jit_jcc_rel32_ph(b, JCC_NE));
    } else {
        uint32_t j_not_parked = jit_jcc_rel32_ph(b, JCC_E);
        if (k_done != 0U) {
            jit_sub_ri32(b, JREG_R14, (int32_t)k_done);
            jit_add_ri32(b, JREG_R15, (int32_t)k_done);
        }
        if (target_is_reg) {
            jit_mov_rr32(b, JREG_RCX, target_reg);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
        } else {
            jit_mov_ri32(b, JREG_RCX, target_imm & 0x7FFFU);
        }
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        jit_patch_rel32(b, j_not_parked, b->pos);
    }

    jit_patch_rel32(b, j_done, b->pos);
    jit_patch_rel32(b, j_isr, b->pos);
}

/* Classify whether a micro-op enqueues ONLY a non-sync 1-cycle ad_pipe write
 * (safe to drain inline at the start of the next instruction in the same superblock). */
static bool uop_enqueues_inline_ad_pipe(const FtMicroOp *uop) {
    bool has_b1 = (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U;
    if (has_b1) {
        if ((uop->b1_misc & 7U) == 2U) {
            return false; /* read_pipe */
        }
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) == 0U && uop->b1_mem_dp != 0U) {
            uint8_t grp = (uop->b1_mem_dp >> 4) & 3U;
            uint8_t sub = uop->b1_mem_dp & 0x0FU;
            if ((grp == 0U && sub == 2U) || (grp == 2U && sub >= 8U)) {
                return false; /* read_pipe */
            }
        }
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            uint8_t reg5 = uop->b1_mem_dp & 0x1FU;
            return (reg5 >= 0x06U && reg5 != 0x19U);
        }
    }
    if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        uint32_t cop2 = (uop->bank0 >> 22) & 3U;
        if ((op3 == 1U || (cop2 == 3U && (ext2 & 0x18U) == 0x18U)) &&
            (ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            if (extn >= 8U && extn <= 11U) {
                uint8_t reg5 = (uint8_t)(((extn - 8U) << 3) | ((uop->bank0 >> 8) & 7U));
                return (reg5 >= 0x06U && reg5 != 0x19U);
            }
        }
    }
    return false;
}

static bool uop_has_pre_bail(const FtMicroOp *uop) {
    if (uop_is_p3_op(uop)) {
        return true;
    }
    if (uop->kind == (uint8_t)FT_UOP_SHORT) {
        if (((uop->bank0 >> 29) & 7U) == 6U) {
            return true; /* ld_rip FIFO check */
        }
        if (uop->psu_op == 0x07U) {
            return true; /* loop stack push */
        }
        if (((uop->bank0 >> 29) & 7U) == 1U ||
            uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
            uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
            uop->psu_op == 0x0EU) {
            return true; /* stack check */
        }
    } else if (uop->kind == (uint8_t)FT_UOP_LONG_BSR ||
               uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
               uop->kind == (uint8_t)FT_UOP_LONG_SOB) {
        return true;
    } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        if ((op3 == 0U || op3 == 4U || op3 == 2U || op3 == 5U) && ext2 == 0U) {
            return true; /* push / pop */
        }
    }
    return false;
}

/* Compile a canonical superblock starting at `start_pc` for microcode group `g`.
 * Returns the arena offset (> 1), or FT_ASQ_ENTRY_BAIL (1) if instruction 0 must bail. */
static uint32_t ft_asq_jit_compile_block(FtAsqJit *jit, const PhotonBoard *pb,
                                         uint32_t group_id, uint32_t start_pc) {
    start_pc &= 0x7FFFU;
    uint32_t *entry_tbl = jit->groups[group_id].entry_off;
    const FtMicroOp *uops = pb->uop_cache;
    if (entry_tbl == NULL || uops == NULL) {
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Pass 1: Scan superblock instructions (with mid-block bf/bt fall-through & inline ad_pipe drain) */
    uint32_t n_insns         = 0U;
    uint32_t l_max           = 0U;
    bool     has_term        = false;
    bool     ends_pipe       = false;
    bool     blk_had_write   = false;
    bool     ad_pipe_pending = false;
    bool     is_mid_bf[FT_ASQ_JIT_MAX_BLK_INSNS];
    bool     drain_ad_before[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t mid_bf_count    = 0U;
    memset(is_mid_bf, 0, sizeof(is_mid_bf));
    memset(drain_ad_before, 0, sizeof(drain_ad_before));

    while (n_insns < FT_ASQ_JIT_MAX_BLK_INSNS) {
        uint32_t pc = (start_pc + n_insns) & 0x7FFFU;
        const FtMicroOp *uop = &uops[pc];

        /* revneut in canonical state (b_bit == 0) is statically neutralized! */
        bool is_canon_revneut = (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U &&
                                 uop->valid != 0U &&
                                 (uop->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) == 0U);
        if (!is_canon_revneut && !uop_is_compilable(uop)) {
            if (ad_pipe_pending) {
                ends_pipe = true;
            }
            break;
        }

        /* If previous instruction enqueued a 1-cycle ad_pipe write, ensure this instruction
         * cannot bail before draining it (otherwise stop block before this instruction). */
        if (ad_pipe_pending) {
            if (!is_canon_revneut && (uop_has_pre_bail(uop) ||
                                      ((uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U))) {
                ends_pipe = true;
                break;
            }
            drain_ad_before[n_insns] = true;
            ad_pipe_pending          = false;
        }

        if (is_canon_revneut) {
            n_insns++;
            if (n_insns > l_max) {
                l_max = n_insns;
            }
            continue;
        }

        /* Check if this is a control-transfer instruction */
        bool is_ctrl = (uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U;
        if (is_ctrl) {
            /* Check br . self-spin -> bail so idle-park triggers immediately */
            if ((uop->kind == (uint8_t)FT_UOP_LONG_BR ||
                 (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 4U)) &&
                (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) == 0U) {
                int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_BR)
                                   ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                                   : ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
                if ((((uint32_t)((int32_t)pc + disp)) & 0x7FFFU) == pc) {
                    break;
                }
            }
            /* Check if taken delay slot is fusable and branch itself doesn't enqueue pipe/P3 */
            uint32_t ds_pc = (pc + 1U) & 0x7FFFU;
            if (uop_enqueues_pipe(uop) || uop_is_p3_op(uop) ||
                ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U) ||
                !ds_is_fusable_when_taken(&uops[ds_pc])) {
                break;
            }
            if (uop_writes_activity(uop)) {
                blk_had_write = true;
            }

            /* Superblock trace fall-through across short conditional bf/bt when next insn is compilable! */
            bool is_short_bf_bt = (uop->kind == (uint8_t)FT_UOP_SHORT &&
                                   ((uop->bank0 >> 30) & 3U) == 1U);
            if (is_short_bf_bt && mid_bf_count < 8U &&
                (n_insns + 1U) < FT_ASQ_JIT_MAX_BLK_INSNS) {
                const FtMicroOp *nxt = &uops[ds_pc];
                bool nxt_rev = (nxt->kind == (uint8_t)FT_UOP_SHORT && nxt->psu_op == 0x05U &&
                                nxt->valid != 0U &&
                                (nxt->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) == 0U);
                if (nxt_rev || uop_is_compilable(nxt)) {
                    is_mid_bf[n_insns] = true;
                    mid_bf_count++;
                    uint32_t taken_len = n_insns + 2U;
                    if (taken_len > l_max) {
                        l_max = taken_len;
                    }
                    n_insns++;
                    continue;
                }
            }

            n_insns++;
            if (n_insns + 1U > l_max) {
                l_max = n_insns + 1U; /* Branch + fused delay slot */
            }
            has_term = true;
            break;
        }

        if (uop_writes_activity(uop)) {
            blk_had_write = true;
        }
        n_insns++;
        if (n_insns > l_max) {
            l_max = n_insns;
        }

        /* End block on read_pipe / sync-ad_pipe / P3; continue on inline non-sync ad_pipe! */
        if (uop_is_p3_op(uop)) {
            ends_pipe = true;
            break;
        }
        if (uop_enqueues_pipe(uop)) {
            if (uop_enqueues_inline_ad_pipe(uop) &&
                !((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U) &&
                n_insns < FT_ASQ_JIT_MAX_BLK_INSNS) {
                ad_pipe_pending = true;
            } else {
                ends_pipe = true;
                break;
            }
        }
    }
    if (ad_pipe_pending) {
        ends_pipe = true;
    }

    if (n_insns == 0U) {
        entry_tbl[start_pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Pass 2: Emit baseline x86-64 GPR machine code */
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* Block entry budget guard: safe_rem >= l_max */
    jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
    uint32_t j_entry_low = jit_jcc_rel32_ph(b, JCC_B);

    uint32_t loop_body_off = b->pos;

    /* Track per-instruction mid-block bailouts & out-of-line cold taken bf/bt exits */
    uint32_t  bail_pc_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t  bail_k_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    FtFixList bail_fl_list[FT_ASQ_JIT_MAX_BLK_INSNS];
    uint32_t  num_bail_sites = 0U;

    uint32_t  mid_bf_j_taken[8];
    uint32_t  mid_bf_idx[8];
    uint32_t  num_mid_bf_emitted = 0U;

    for (uint32_t i = 0U; i < n_insns; i++) {
        uint32_t         pc       = (start_pc + i) & 0x7FFFU;
        const FtMicroOp *uop      = &uops[pc];
        bool             is_last  = (i + 1U == n_insns);
        bool             is_term  = is_last && has_term;

        /* Drain 1-cycle ad_pipe write enqueued by previous instruction inside this superblock */
        if (drain_ad_before[i]) {
            jit_mov_rr64(b, C_ARG0, JREG_R13);
            jit_mov_rr64(b, C_ARG1, JREG_R12);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_ad_pipe_advance);
        }

        /* Statically neutralized revneut in canonical state -> emit 0 bytes! */
        if (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U) {
            continue;
        }

        FtFixList pre_bails = { {0}, 0U, false };
        bool may_exit_fast  = false;

        /* Mid-block short conditional bf/bt: hot NOT-taken falls straight through! */
        if (is_mid_bf[i]) {
            uint32_t c_bit = (uop->bank0 >> 29) & 1U;
            emit_insn_body(b, jit, uop, pc, false, i, &pre_bails, &may_exit_fast);
            if (pre_bails.count > 0U) {
                bail_pc_list[num_bail_sites] = pc;
                bail_k_list[num_bail_sites]  = i;
                bail_fl_list[num_bail_sites] = pre_bails;
                num_bail_sites++;
            }
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            mid_bf_j_taken[num_mid_bf_emitted] = jit_jcc_rel32_ph(b, JCC_E);
            mid_bf_idx[num_mid_bf_emitted]     = i;
            num_mid_bf_emitted++;
            continue;
        }

        /* Pre-check stack overflow/underflow for control transfers BEFORE running body! */
        if (is_term) {
            if (uop->kind == (uint8_t)FT_UOP_LONG_BSR) {
                /* Pre-check push won't hit tos==29 */
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 28);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
                       uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
                       (uop->kind == (uint8_t)FT_UOP_SHORT &&
                        (((uop->bank0 >> 29) & 7U) == 1U ||
                         uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
                         uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
                         uop->psu_op == 0x0EU))) {
                /* Pre-check stack not empty (tos == 31 -> SUN hazard -> bail) */
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 31);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            }
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x07U) {
            /* loop: pre-check push won't hit tos==29 */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 28);
            ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
        } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
            uint32_t op3  = (uop->bank0 >> 21) & 7U;
            uint32_t ext2 = (uop->bank0 >> 11) & 31U;
            if ((op3 == 0U || op3 == 4U) && ext2 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 28);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            } else if ((op3 == 2U || op3 == 5U) && ext2 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
                jit_cmp_ri32(b, JREG_RAX, 31);
                ft_fl_add(&pre_bails, jit_jcc_rel32_ph(b, JCC_E));
            }
        }

        emit_insn_body(b, jit, uop, pc, false, i, &pre_bails, &may_exit_fast);

        if (pre_bails.count > 0U) {
            bail_pc_list[num_bail_sites] = pc;
            bail_k_list[num_bail_sites]  = i;
            bail_fl_list[num_bail_sites] = pre_bails;
            num_bail_sites++;
        }

        if (!is_term) {
            /* Non-branching PSU actions */
            if (uop->kind == (uint8_t)FT_UOP_SHORT) {
                if (uop->psu_op == 0x07U) { /* loop: push fetch_addr = (intr_lvl<<31) | (pc+1) */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                    jit_shl_ri32(b, JREG_RAX, 31U);
                    jit_or_ri32(b, JREG_RAX, (int32_t)((pc + 1U) & 0x7FFFU));
                    FtFixList dummy = { {0}, 0U, false };
                    emit_stack_push(b, JREG_RAX, &dummy);
                } else if (uop->psu_op == 0x0FU) { /* ovneuti: stack[tos]++ */
                    jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
                    jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
                    jit_add_ri32(b, JREG_RAX, 1);
                    jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
                }
            } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
                FtFixList dummy = { {0}, 0U, false };
                emit_intra_psu(b, uop, &dummy);
            }

            /* Check runtime exit_fast after uMISC==1 (local write) */
            if (may_exit_fast) {
                jit_cmp_mi32(b, JREG_RSP, LSLOT_TMP_TARGET, 0);
                uint32_t j_no_ex = jit_jcc_rel32_ph(b, JCC_E);
                emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                       i + 1U, (pc + 1U) & 0x7FFFU, true, FT_JIT_EXIT_BREAK);
                jit_patch_rel32(b, j_no_ex, b->pos);
            }

            /* Check multi-board P3 traffic break */
            if (uop_is_p3_op(uop)) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, p3_break), 0);
                uint32_t j_no_p3 = jit_jcc_rel32_ph(b, JCC_E);
                emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                       i + 1U, (pc + 1U) & 0x7FFFU, true, FT_JIT_EXIT_BREAK);
                jit_patch_rel32(b, j_no_p3, b->pos);
            }
            continue;
        }

        /* ----- Control-Transfer Terminator with Static Delay-Slot Fusion ----- */
        uint32_t         ds_pc   = (pc + 1U) & 0x7FFFU;
        const FtMicroOp *ds_uop  = &uops[ds_pc];
        uint32_t         k_taken = i + 2U;
        uint32_t         k_nt    = i + 1U;

        if (uop->kind == (uint8_t)FT_UOP_LONG_BR ||
            (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 4U)) {
            int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_BR)
                               ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                               : ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            if (target <= pc) {
                emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RAX, target, false,
                                            k_taken, blk_had_write, NULL);
            }
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP) {
            int32_t  disp   = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            if (target <= pc) {
                emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RAX, target, false,
                                            k_taken, blk_had_write, NULL);
            }
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_BSR) {
            int32_t  disp   = ft_jit_sext32(uop->bank0 & UINT32_C(0x0FFFFFFF), 28U);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;
            jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            jit_shl_ri32(b, JREG_RAX, 31U);
            jit_or_ri32(b, JREG_RAX, (int32_t)ds_pc);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_push(b, JREG_RAX, &dummy);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
                   (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 1U)) {
            /* Hardware loop counter decrement: sob (LONG or SHORT) */
            int32_t disp = (uop->kind == (uint8_t)FT_UOP_LONG_SOB)
                               ? ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U)
                               : ((int32_t)((uop->bank0 >> 24) & 31U) - 32);
            uint32_t target = ((uint32_t)((int32_t)pc + disp)) & 0x7FFFU;

            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_sub_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            uint32_t j_exit_loop = jit_jcc_rel32_ph(b, JCC_E);

            /* TAKEN (hot fall-through!) */
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);

            /* NOT TAKEN (nv == 0): pop stack, canonical state at ds_pc! */
            jit_patch_rel32(b, j_exit_loop, b->pos);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 30) & 3U) == 1U) {
            /* Short conditional branch: bf (c_bit=0) / bt (c_bit=1) */
            uint32_t c_bit  = (uop->bank0 >> 29) & 1U;
            uint32_t imm5   = (uop->bank0 >> 24) & 31U;
            uint32_t target = (pc + imm5) & 0x7FFFU;

            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_nt = jit_jcc_rel32_ph(b, JCC_NE);

            /* TAKEN */
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_taken, target, false, 0U);

            /* NOT TAKEN -> canonical state at ds_pc */
            jit_patch_rel32(b, j_nt, b->pos);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT &&
                   (uop->psu_op == 0x08U || uop->psu_op == 0x0CU)) {
            /* endloop.f (0x08, exit if cond==0) / endloop.t (0x0C, exit if cond==1) */
            uint32_t c_bit = (uop->psu_op == 0x0CU) ? 1U : 0U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_exit_loop = jit_jcc_rel32_ph(b, JCC_E);

            /* LOOP BACK (TAKEN): target = stack[tos] */
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RCX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RCX);

            emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RCX, 0U, true,
                                        k_taken, blk_had_write, NULL);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            jit_sub_ri32(b, JREG_R14, (int32_t)k_taken);
            jit_add_ri32(b, JREG_R15, (int32_t)k_taken);
            jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_TMP_TARGET);
            /* Verify intr_lvl unchanged */
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_shr_ri32(b, JREG_RDX, 31U);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
            jit_cmp_rm32(b, JREG_RDX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            uint32_t j_lvl_chg = jit_jcc_rel32_ph(b, JCC_NE);
            /* Fast self-loop compare: if target == start_pc && r14d >= l_max -> loop_body_off! */
            jit_cmp_ri32(b, JREG_RCX, (int32_t)start_pc);
            uint32_t j_not_self = jit_jcc_rel32_ph(b, JCC_NE);
            jit_cmp_ri32(b, JREG_R14, (int32_t)l_max);
            uint32_t j_self_ok = jit_jcc_rel32_ph(b, JCC_AE);
            jit_patch_rel32(b, j_self_ok, loop_body_off);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);

            jit_patch_rel32(b, j_not_self, b->pos);
            jb_jmp_stub(b, jit, jit->stub_dispatch_off);

            jit_patch_rel32(b, j_lvl_chg, b->pos);
            jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), JREG_RDX);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);

            /* EXIT LOOP (NOT TAKEN): pop stack, canonical state at ds_pc */
            jit_patch_rel32(b, j_exit_loop, b->pos);
            FtFixList dummy = { {0}, 0U, false };
            emit_stack_pop(b, JREG_RAX, &dummy);
            emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                                   k_nt, ds_pc, false, 0U);
        } else if (uop->kind == (uint8_t)FT_UOP_SHORT &&
                   (uop->psu_op == 0x0AU || uop->psu_op == 0x0DU || uop->psu_op == 0x0EU)) {
            /* Indirect stack transfers: bsrstk (0x0A), rts (0x0D), brstk (0x0E) */
            if (uop->psu_op == 0x0AU) {
                jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
                jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
                jit_mov_rm32_sib(b, JREG_RCX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
                jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                jit_shl_ri32(b, JREG_RAX, 31U);
                jit_or_ri32(b, JREG_RAX, (int32_t)ds_pc);
                jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            } else if (uop->psu_op == 0x0DU) {
                FtFixList dummy = { {0}, 0U, false };
                emit_stack_pop(b, JREG_RCX, &dummy);
            } else { /* 0x0E brstk */
                FtFixList dummy = { {0}, 0U, false };
                emit_stack_pop(b, JREG_RCX, &dummy);
                jit_add_ri32(b, JREG_RCX, (int32_t)pc);
                jit_and_ri32(b, JREG_RCX, 0x7FFF);
                jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
                jit_shl_ri32(b, JREG_RAX, 31U);
                jit_or_rr32(b, JREG_RCX, JREG_RAX);
            }
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RCX);
            emit_loop_closer_idle_check(b, jit, uop, pc, JREG_RCX, 0U, true,
                                        k_taken, blk_had_write, NULL);
            emit_taken_delay_slot(b, jit, ds_uop, ds_pc, i + 1U);
            jit_sub_ri32(b, JREG_R14, (int32_t)k_taken);
            jit_add_ri32(b, JREG_R15, (int32_t)k_taken);
            jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_TMP_TARGET);
            jit_mov_rr32(b, JREG_RDX, JREG_RCX);
            jit_shr_ri32(b, JREG_RDX, 31U);
            jit_and_ri32(b, JREG_RCX, 0x7FFF);
            jit_cmp_rm32(b, JREG_RDX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
            uint32_t j_lvl_chg = jit_jcc_rel32_ph(b, JCC_NE);
            jb_jmp_stub(b, jit, jit->stub_dispatch_off);

            jit_patch_rel32(b, j_lvl_chg, b->pos);
            jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), JREG_RDX);
            jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BREAK);
            jb_jmp_stub(b, jit, jit->stub_exit_common_off);
        }
    }

    /* Fall-through block exit (when block did not end on a control transfer) */
    if (!has_term) {
        uint32_t fall_pc = (start_pc + n_insns) & 0x7FFFU;
        emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                               n_insns, fall_pc, ends_pipe, FT_JIT_EXIT_BREAK);
    }

    /* Out-of-line cold taken exits for mid-block bf/bt instructions */
    for (uint32_t m = 0U; m < num_mid_bf_emitted; m++) {
        uint32_t         bi     = mid_bf_idx[m];
        uint32_t         b_pc   = (start_pc + bi) & 0x7FFFU;
        uint32_t         ds_pc  = (b_pc + 1U) & 0x7FFFU;
        const FtMicroOp *b_uop  = &uops[b_pc];
        const FtMicroOp *ds_uop = &uops[ds_pc];
        uint32_t         imm5   = (b_uop->bank0 >> 24) & 31U;
        uint32_t         target = (b_pc + imm5) & 0x7FFFU;
        jit_patch_rel32(b, mid_bf_j_taken[m], b->pos);
        emit_taken_delay_slot(b, jit, ds_uop, ds_pc, bi + 1U);
        emit_block_jump_static(b, jit, start_pc, loop_body_off, l_max,
                               bi + 2U, target, false, 0U);
    }

    /* Entry low-budget exit (0 cycles of this block executed) */
    jit_patch_rel32(b, j_entry_low, b->pos);
    jit_mov_ri32(b, JREG_RCX, start_pc);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
    jb_jmp_stub(b, jit, jit->stub_exit_common_off);

    /* Mid-block runtime bailout landing pads (exact pc = start_pc + i, exact spent += i) */
    for (uint32_t s = 0U; s < num_bail_sites; s++) {
        ft_fl_patch_all(b, &bail_fl_list[s], b->pos);
        if (bail_k_list[s] != 0U) {
            jit_sub_ri32(b, JREG_R14, (int32_t)bail_k_list[s]);
            jit_add_ri32(b, JREG_R15, (int32_t)bail_k_list[s]);
        }
        jit_mov_ri32(b, JREG_RCX, bail_pc_list[s]);
        jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BAIL);
        jb_jmp_stub(b, jit, jit->stub_exit_common_off);
    }

    if (b->oom) {
        entry_tbl[start_pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    uint32_t off = ft_asq_jit_publish_code(jit, jit->scratch, b->pos);
    if (off == 0U) {
        return FT_ASQ_ENTRY_BAIL;
    }
    entry_tbl[start_pc] = off;
    jit->blocks_compiled++;
    return off;
}

/* ========================================================================== *
 * 6. 1-Cycle Step Compiler for Fast 4-Board P3 Lockstep (`active4_ib`)       *
 * ========================================================================== */

/* Compiles a 1-cycle native x86-64 step function for `pc` (handles both b_bit==0 and b_bit==1).
 * Returns arena offset (> 1), or FT_ASQ_ENTRY_BAIL if `pc` must execute in C.
 * Calling convention (inside step1_enter_fn):
 *   IN : %r13 = card, %r12 = pb, %rbx = &pb->asq
 *   OUT: %eax = 1 (executed 1 cycle, updated ca/intr_level/next_ca/ssr.B),
 *        %eax = 0 (bail to C with ZERO architectural state mutated!) */
static uint32_t ft_asq_jit_compile_step1(FtAsqJit *jit, const PhotonBoard *pb,
                                         uint32_t group_id, uint32_t pc) {
    pc &= 0x7FFFU;
    uint32_t *step1_tbl = jit->groups[group_id].step1_off;
    const FtMicroOp *uop = (pb->uop_cache != NULL) ? &pb->uop_cache[pc] : NULL;
    if (step1_tbl == NULL || uop == NULL || !uop_is_compilable(uop)) {
        if (step1_tbl != NULL) {
            step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        }
        return FT_ASQ_ENTRY_BAIL;
    }

    /* Exclude uMISC==1/2, alt_ad, and illegal-delay-slot candidates from step1 for simplicity */
    if (uop_enqueues_pipe(uop) ||
        ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U && (uop->b1_misc & 7U) == 1U)) {
        step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }

    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* Private 16-byte-aligned scratch/shadow frame above CALL return address */
    jit_sub_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);

    FtFixList bails = { {0}, 0U, false };

    /* 1. Evaluate neutralization from asq->ssr & JIT_SSR_B */
    bool always_active = (uop->kind == (uint8_t)FT_UOP_SHORT &&
                          (uop->psu_op == 0x0BU || uop->psu_op == 0x0FU));
    bool is_revneut    = (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x05U);
    bool is_ctrl       = (uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U;

    uint32_t j_neut = 0U;
    bool     has_neut_path = false;
    if (!always_active) {
        jit_test_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
        j_neut = jit_jcc_rel32_ph(b, is_revneut ? JCC_E : JCC_NE);
        has_neut_path = true;
    } else if (is_ctrl) {
        /* Illegal control transfer in delay slot -> bail if b_bit==1 */
        jit_test_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    }

    /* Pre-check stack overflow/underflow for PSU ops BEFORE running body */
    if (uop->kind == (uint8_t)FT_UOP_LONG_BSR ||
        (uop->kind == (uint8_t)FT_UOP_SHORT && uop->psu_op == 0x07U)) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
        jit_cmp_ri32(b, JREG_RAX, 28);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    } else if (uop->kind == (uint8_t)FT_UOP_LONG_BRP ||
               uop->kind == (uint8_t)FT_UOP_LONG_SOB ||
               (uop->kind == (uint8_t)FT_UOP_SHORT &&
                (((uop->bank0 >> 29) & 7U) == 1U ||
                 uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
                 uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
                 uop->psu_op == 0x0EU))) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
        jit_cmp_ri32(b, JREG_RAX, 31);
        ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    } else if (uop->kind == (uint8_t)FT_UOP_INTRA) {
        uint32_t op3  = (uop->bank0 >> 21) & 7U;
        uint32_t ext2 = (uop->bank0 >> 11) & 31U;
        if ((op3 == 0U || op3 == 4U) && ext2 == 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 28);
            ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
        } else if ((op3 == 2U || op3 == 5U) && ext2 == 0U) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RAX, JIT_SSR_TOS_SHIFT);
            jit_cmp_ri32(b, JREG_RAX, 31);
            ft_fl_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
        }
    }

    /* Active instruction body (IPU + Bank1 + ld_rip) */
    bool may_exit_fast = false;
    emit_insn_body(b, jit, uop, pc, true, 0U, &bails, &may_exit_fast);
    (void)may_exit_fast;

    /* Default next_exec = asq->next_ca; new_fetch = (next_ca & 0x80000000) | ((next_ca+1)&0x7FFF); b_next = 0 */
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca)); /* fetch_addr */
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_and_ri32(b, JREG_R9, (int32_t)UINT32_C(0x80000000));
    jit_lea_disp32(b, JREG_R10, JREG_R8, 1);
    jit_and_ri32(b, JREG_R10, 0x7FFF);
    jit_or_rr32(b, JREG_R9, JREG_R10);                                         /* new_fetch */
    jit_mov_ri32(b, JREG_R11, 0U);                                             /* b_next = 0 */

    /* Execute PSU for 1 cycle (updates r9d = new_fetch, r11d = b_next) */
    FtFixList dummy = { {0}, 0U, false };
    switch ((FtMicroOpKind)uop->kind) {
    case FT_UOP_LONG_BSR: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x0FFFFFFF), 28U);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_rr32(b, JREG_RAX, JREG_R8);
        emit_stack_push(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_LONG_SOB: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
        jit_sub_ri32(b, JREG_RAX, 1);
        jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_z = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        uint32_t j_e = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_z, b->pos);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
        emit_stack_pop(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
        jit_patch_rel32(b, j_e, b->pos);
        break;
    }
    case FT_UOP_LONG_BR: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_LONG_BRP: {
        int32_t disp = ft_jit_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
        emit_stack_pop(b, JREG_RAX, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        jit_shl_ri32(b, JREG_R9, 31U);
        jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
        jit_mov_ri32(b, JREG_R11, 1U);
        break;
    }
    case FT_UOP_INTRA:
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
        jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
        emit_intra_psu(b, uop, &dummy);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
        jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
        jit_mov_ri32(b, JREG_R11, 0U);
        break;
    case FT_UOP_SHORT: {
        uint32_t hi2 = (uop->bank0 >> 30) & 3U;
        uint32_t hi3 = (uop->bank0 >> 29) & 7U;
        uint32_t hi8 = uop->psu_op;
        if (hi2 == 1U) {
            uint32_t c_bit = (uop->bank0 >> 29) & 1U;
            uint32_t imm5  = (uop->bank0 >> 24) & 31U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_nt = jit_jcc_rel32_ph(b, JCC_NE);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)((pc + imm5) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
            jit_patch_rel32(b, j_nt, b->pos);
        } else if (hi3 == 1U) {
            int32_t disp = (int32_t)((uop->bank0 >> 24) & 31U) - 32;
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_sub_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            uint32_t j_z = jit_jcc_rel32_ph(b, JCC_E);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
            uint32_t j_e = jit_jmp_rel32_ph(b);
            jit_patch_rel32(b, j_z, b->pos);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_patch_rel32(b, j_e, b->pos);
        } else if (hi3 == 4U) {
            int32_t disp = ft_jit_sext32((uop->bank0 >> 24) & 31U, 5U);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_ri32(b, JREG_R9, (int32_t)(((uint32_t)((int32_t)pc + disp)) & 0x7FFFU));
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x07U) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            jit_mov_rr32(b, JREG_RAX, JREG_R8);
            emit_stack_push(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_mov_ri32(b, JREG_R11, 0U);
        } else if (hi8 == 0x08U || hi8 == 0x0CU) {
            uint32_t c_bit = (hi8 == 0x0CU) ? 1U : 0U;
            jit_cmp_mi32(b, JREG_RSP, LSLOT_IPU_COND, (int32_t)c_bit);
            uint32_t j_exit = jit_jcc_rel32_ph(b, JCC_E);
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_mov_ri32(b, JREG_R11, 1U);
            uint32_t j_e = jit_jmp_rel32_ph(b);
            jit_patch_rel32(b, j_exit, b->pos);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R8, JREG_R8);
            jit_mov_mr32(b, JREG_RSP, LSLOT_STEP1_R9, JREG_R9);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_STEP1_R8);
            jit_mov_rm32(b, JREG_R9, JREG_RSP, LSLOT_STEP1_R9);
            jit_patch_rel32(b, j_e, b->pos);
        } else if (hi8 == 0x0AU) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_R8);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0DU) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rr32(b, JREG_R9, JREG_RAX);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0EU) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_R8);
            emit_stack_pop(b, JREG_RAX, &dummy);
            jit_mov_rm32(b, JREG_R8, JREG_RSP, LSLOT_TMP_TARGET);
            jit_add_ri32(b, JREG_RAX, (int32_t)pc);
            jit_and_ri32(b, JREG_RAX, 0x7FFF);
            jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
            jit_shl_ri32(b, JREG_R9, 31U);
            jit_or_rr32(b, JREG_R9, JREG_RAX);
            jit_mov_ri32(b, JREG_R11, 1U);
        } else if (hi8 == 0x0FU) {
            jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
            jit_shr_ri32(b, JREG_RCX, JIT_SSR_TOS_SHIFT);
            jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack));
            jit_add_ri32(b, JREG_RAX, 1);
            jb_mov_mr32_sib(b, JREG_RBX, JREG_RCX, 2U, (int32_t)offsetof(PhotonAsq, stack), JREG_RAX);
        }
        break;
    }
    default:
        break;
    }

    /* Update ssr.B from r11d */
    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), ~JIT_SSR_B);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_b0 = jit_jcc_rel32_ph(b, JCC_E);
    jb_or_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JIT_SSR_B);
    jit_patch_rel32(b, j_b0, b->pos);

    /* Commit pipeline registers: ca = r8&0x7FFF, intr_level = r8>>31, next_ca = r9, neut/delay = r11 */
    uint32_t off_commit = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_and_ri32(b, JREG_RAX, 0x7FFF);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ca), JREG_RAX);
    jit_shr_ri32(b, JREG_R8, 31U);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), JREG_R8);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca), JREG_R9);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, neut_next), JREG_R11);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, delay_slot), JREG_R11);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, p3_stalled), 0U);
    jit_mov_ri32(b, JREG_RAX, 1U);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
    jit_ret(b);

    /* Neutralized cycle path */
    if (has_neut_path) {
        jit_patch_rel32(b, j_neut, b->pos);
        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), ~JIT_SSR_B);
        jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, next_ca));
        jit_mov_rr32(b, JREG_R9, JREG_R8);
        jit_and_ri32(b, JREG_R9, (int32_t)UINT32_C(0x80000000));
        jit_lea_disp32(b, JREG_R10, JREG_R8, 1);
        jit_and_ri32(b, JREG_R10, 0x7FFF);
        jit_or_rr32(b, JREG_R9, JREG_R10);
        jit_mov_ri32(b, JREG_R11, 0U);
        uint32_t j_c = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_c, off_commit);
    }

    /* Bailout path (zero state mutated) */
    ft_fl_patch_all(b, &bails, b->pos);
    jit_mov_ri32(b, JREG_RAX, 0U);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
    jit_ret(b);

    if (b->oom) {
        step1_tbl[pc] = FT_ASQ_ENTRY_BAIL;
        return FT_ASQ_ENTRY_BAIL;
    }
    uint32_t off = ft_asq_jit_publish_code(jit, jit->scratch, b->pos);
    if (off == 0U) {
        return FT_ASQ_ENTRY_BAIL;
    }
    step1_tbl[pc] = off;
    jit->step1_compiled++;
    return off;
}

/* ========================================================================== *
 * 7. Runtime Drivers: Single-Board Superblock & 4-Board P3 Lockstep          *
 * ========================================================================== */

static inline uint32_t ft_asq_jit_compute_safe_cycles(const PhotonAsq *asq, uint32_t limit) {
    uint32_t safe = limit;
    uint32_t cd   = asq->sync_countdown;
    if (cd != UINT32_C(0x80000000)) {
        if (cd <= 1U) {
            return 0U;
        }
        if (cd - 1U < safe) {
            safe = cd - 1U;
        }
    }
    uint32_t ssr = asq->ssr;
    bool tim_armed = (ssr & (JIT_SSR_MEN | JIT_SSR_TIMEN)) == (JIT_SSR_MEN | JIT_SSR_TIMEN);
    if (tim_armed) {
        if ((ssr & JIT_SSR_TIMFLG) != 0U ||
            (asq->tim & UINT32_C(0x80000000)) != 0U ||
            asq->tim == 0U) {
            return 0U;
        }
        if (asq->tim < safe) {
            safe = asq->tim;
        }
    } else if ((ssr & JIT_SSR_TIMFLG) == 0U) {
        if ((asq->tim & UINT32_C(0x80000000)) != 0U || asq->tim == 0U) {
            return 0U;
        }
        if (asq->tim < safe) {
            safe = asq->tim;
        }
    }
    return safe;
}

static inline bool ft_asq_jit_board_eligible(const FrameThrowerCard *card,
                                             const PhotonBoard *pb) {
    const PhotonAsq *asq = &pb->asq;
    if (card->jit_disabled || card->asq_jit == NULL || !card->asq_jit->wx_ok ||
        card->cfg.strict_hazards || pb->debug_trace_enabled || pb->uop_cache == NULL) {
        return false;
    }
    if (!ft_board_asq_is_running(pb) || asq->idle_parked || asq->p3_stalled ||
        asq->abort_wait_cycles != 0U ||
        (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U) {
        return false;
    }
    uint32_t ssr = asq->ssr;
    if ((ssr & (JIT_SSR_B | JIT_SSR_BRKENC)) != 0U) {
        return false;
    }
    if ((ssr & JIT_SSR_MEN) != 0U &&
        (asq->ext_pending != 0U ||
         (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                 JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U)) {
        return false;
    }
    if (asq->ext_pending != 0U || asq->read_pipe_count != 0U ||
        asq->ad_pipe[0].valid || asq->ad_pipe[1].valid ||
        (asq->mul_state | asq->div_state) != 0U ||
        asq->rfi0_guard != 0U || asq->no_preempt_run != 0U) {
        return false;
    }
    /* Canonical sequential state required: next_ca == (intr_level<<31) | ((ca+1)&0x7FFF) */
    uint32_t expected_next = ((asq->intr_level & 1U) << 31) | ((asq->ca + 1U) & 0x7FFFU);
    return asq->next_ca == expected_next;
}

uint32_t ft_asq_jit_run_board(FrameThrowerCard *card, PhotonBoard *pb,
                              uint32_t max_steps, bool p3_break) {
    if (card == NULL || pb == NULL || max_steps == 0U || !ft_asq_jit_board_eligible(card, pb)) {
        return 0U;
    }

    FtAsqJit  *jit      = card->asq_jit;
    PhotonAsq *asq      = &pb->asq;
    uint32_t   group_id = jit->board_group[pb->slot & 3U];
    uint32_t  *entry_tbl = jit->groups[group_id].entry_off;
    if (entry_tbl == NULL) {
        return 0U;
    }

    uint32_t total_spent = 0U;
    asq->in_abort = false;

    while (total_spent < max_steps) {
        uint32_t rem  = max_steps - total_spent;
        uint32_t safe = ft_asq_jit_compute_safe_cycles(asq, rem);
        if (safe == 0U) {
            break;
        }

        uint32_t pc  = asq->ca & 0x7FFFU;
        uint32_t off = entry_tbl[pc];
        if (off == FT_ASQ_ENTRY_UNCOMPILED) {
            off = ft_asq_jit_compile_block(jit, pb, group_id, pc);
        }
        if (off <= FT_ASQ_ENTRY_BAIL) {
            break;
        }

        FtAsqJitCtx ctx;
        ctx.card        = card;
        ctx.pb          = pb;
        ctx.entry_tbl   = entry_tbl;
        ctx.arena_base  = jit->arena_base;
        ctx.base_cycle  = asq->cycle_count;
        ctx.safe_cycles = safe;
        ctx.spent       = 0U;
        ctx.exit_pc     = pc;
        ctx.exit_reason = FT_JIT_EXIT_BUDGET;
        ctx.intr_lvl    = asq->intr_level & 1U;
        ctx.p3_break    = p3_break ? 1U : 0U;

        uint32_t ran = jit->enter_fn(&ctx, (const void *)(jit->arena_base + off));
        if (ran > 0U) {
            asq->cycle_count       = ctx.base_cycle + (uint64_t)ran;
            card->total_asq_cycles += (uint64_t)ran;
            jit->jit_cycles        += (uint64_t)ran;
            asq->tim               -= ran;
            if (asq->sync_countdown != UINT32_C(0x80000000)) {
                asq->sync_countdown -= ran;
                asq->sync_counter   += ran * 2U;
            }
            asq->ca         = ctx.exit_pc & 0x7FFFU;
            asq->intr_level = ctx.intr_lvl & 1U;
            asq->next_ca    = ((asq->intr_level & 1U) << 31) | ((asq->ca + 1U) & 0x7FFFU);
            asq->neut_next  = false;
            asq->delay_slot = false;
            if (!asq->idle_parked && !asq->p3_stalled) {
                asq->run_state = ft_board_asq_is_running(pb) ? FT_RUN_RUNNING : FT_RUN_HALTED;
            }
            total_spent += ran;
        }

        if (ctx.exit_reason == FT_JIT_EXIT_COMPILE_MISS) {
            /* Demand-compile missed target PC and immediately re-enter JIT! */
            uint32_t miss_pc = ctx.exit_pc & 0x7FFFU;
            if (entry_tbl[miss_pc] == FT_ASQ_ENTRY_UNCOMPILED) {
                uint32_t noff = ft_asq_jit_compile_block(jit, pb, group_id, miss_pc);
                if (noff <= FT_ASQ_ENTRY_BAIL) {
                    break;
                }
            }
            if (!ft_asq_jit_board_eligible(card, pb)) {
                break;
            }
            continue;
        }

        /* BUDGET, BAIL, or BREAK: return to scheduler / C interpreter cleanly */
        break;
    }

    return total_spent;
}

uint32_t ft_asq_jit_run_p3_lockstep(FrameThrowerCard *card, uint32_t max_cycles) {
    if (card == NULL || max_cycles == 0U || card->num_photons != 4U ||
        card->jit_disabled || card->asq_jit == NULL || !card->asq_jit->wx_ok ||
        card->cfg.strict_hazards) {
        return 0U;
    }

    FtAsqJit *jit = card->asq_jit;
    uint32_t  safe = max_cycles;

    for (uint32_t b = 0U; b < 4U; b++) {
        PhotonBoard *pb  = &card->boards[b];
        PhotonAsq   *asq = &pb->asq;
        uint32_t     ssr = asq->ssr;
        if (!ft_board_asq_is_running(pb) || pb->debug_trace_enabled ||
            pb->uop_cache == NULL || asq->abort_wait_cycles != 0U ||
            (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U ||
            (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U) ||
            (ssr & JIT_SSR_BRKENC) != 0U ||
            ((ssr & JIT_SSR_MEN) != 0U &&
             (asq->ext_pending != 0U ||
              (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                      JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U)) ||
            asq->ext_pending != 0U || asq->rfi0_guard != 0U ||
            asq->no_preempt_run != 0U || (asq->mul_state | asq->div_state) != 0U ||
            asq->read_pipe_count != 0U || asq->ad_pipe[0].valid || asq->ad_pipe[1].valid) {
            return 0U;
        }
        uint32_t bs = ft_asq_jit_compute_safe_cycles(asq, safe);
        if (bs < safe) {
            safe = bs;
        }
        if (safe == 0U) {
            return 0U;
        }
    }

    uint32_t done = 0U;
    while (done < safe) {
        /* Exit P3 lockstep back to 4B superblock lockstep as soon as P3 goes quiet */
        if (card->p3.active_traffic == 0U && card->p3.rx_nonempty_mask == 0U) {
            bool any_stalled = false;
            for (uint32_t b = 0U; b < 4U; b++) {
                if (card->boards[b].asq.p3_stalled) {
                    any_stalled = true;
                    break;
                }
            }
            if (!any_stalled) {
                break;
            }
        }

        /* Pre-verify all 4 active boards have compiled step1 code & clean pipes before advancing cycle */
        const void *fns[4] = { NULL, NULL, NULL, NULL };
        bool        can_step = true;
        for (uint32_t b = 0U; b < 4U; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            if (asq->idle_parked) {
                continue;
            }
            uint32_t ssr = asq->ssr;
            if (!ft_board_asq_is_running(pb) ||
                (pb->main_control & (FT_MC_SINGLE_STEP | FT_MC_INTERRUPT)) != 0U ||
                asq->read_pipe_count != 0U || asq->ad_pipe[0].valid || asq->ad_pipe[1].valid ||
                asq->ext_pending != 0U || (ssr & JIT_SSR_BRKENC) != 0U ||
                ((ssr & JIT_SSR_MEN) != 0U &&
                 (ssr & (JIT_SSR_TRPFLG | JIT_SSR_TIMFLG | JIT_SSR_BRKFLG |
                         JIT_SSR_SOVFLG | JIT_SSR_SUNFLG)) != 0U) ||
                (asq->mul_state | asq->div_state) != 0U ||
                asq->p3_stalled) {
                can_step = false;
                break;
            }
            uint32_t  g   = jit->board_group[b];
            uint32_t *tbl = jit->groups[g].step1_off;
            uint32_t  pc  = asq->ca & 0x7FFFU;
            uint32_t  off = tbl[pc];
            if (off == FT_ASQ_ENTRY_UNCOMPILED) {
                off = ft_asq_jit_compile_step1(jit, pb, g, pc);
            }
            if (off <= FT_ASQ_ENTRY_BAIL) {
                can_step = false;
                break;
            }
            fns[b] = (const void *)(jit->arena_base + off);
        }
        if (!can_step) {
            break;
        }

        /* Execute 1 synchronized cycle across all 4 boards in ONE C->JIT transition! */
        uint32_t ran_boards = jit->step1_batch4_fn(card, fns);
        if (ran_boards == 0U) {
            break;
        }
        for (uint32_t b = 0U; b < ran_boards; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            asq->cycle_count++;
            card->total_asq_cycles++;
            asq->tim--;
            if (asq->sync_countdown != UINT32_C(0x80000000)) {
                asq->sync_countdown--;
                asq->sync_counter += 2U;
            }
            if (fns[b] != NULL) {
                jit->jit_cycles++;
            }
        }
        for (uint32_t b = ran_boards; b < 4U; b++) {
            PhotonBoard *pb  = &card->boards[b];
            PhotonAsq   *asq = &pb->asq;
            if (fns[b] == NULL) {
                asq->cycle_count++;
                card->total_asq_cycles++;
                asq->tim--;
                if (asq->sync_countdown != UINT32_C(0x80000000)) {
                    asq->sync_countdown--;
                    asq->sync_counter += 2U;
                }
            } else {
                (void)ft_asq_jit_step_one_c(card, pb);
            }
        }

        if (card->p3.active_traffic > 0U) {
            card->p3.active_traffic--;
        }
        done++;
    }

    return done;
}


#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

FtAsqJit *ft_asq_jit_create(void) {
    return NULL;
}

void ft_asq_jit_destroy(FtAsqJit *jit) {
    (void)jit;
}

void ft_asq_jit_invalidate_all(FrameThrowerCard *card) {
    (void)card;
}

bool ft_asq_jit_sync_ucode(FrameThrowerCard *card) {
    if (card == NULL) {
        return false;
    }
    return card->all_ucode_identical;
}

uint32_t ft_asq_jit_run_board(FrameThrowerCard *card, PhotonBoard *pb,
                              uint32_t max_steps, bool p3_break) {
    (void)card;
    (void)pb;
    (void)max_steps;
    (void)p3_break;
    return 0U;
}

uint32_t ft_asq_jit_run_p3_lockstep(FrameThrowerCard *card, uint32_t max_cycles) {
    (void)card;
    (void)max_cycles;
    return 0U;
}

void ft_asq_jit_get_stats(const FrameThrowerCard *card,
                          uint64_t *out_jit_cycles,
                          uint32_t *out_blocks_compiled) {
    (void)card;
    if (out_jit_cycles != NULL) {
        *out_jit_cycles = 0U;
    }
    if (out_blocks_compiled != NULL) {
        *out_blocks_compiled = 0U;
    }
}

void ft_asq_jit_set_avx512_mode(FrameThrowerCard *card, bool enable_avx512) {
    (void)card;
    (void)enable_avx512;
}

void ft_asq_jit_get_caps(const FrameThrowerCard *card,
                         bool *out_avx512vl, bool *out_avx512vbmi2) {
    (void)card;
    if (out_avx512vl != NULL) {
        *out_avx512vl = false;
    }
    if (out_avx512vbmi2 != NULL) {
        *out_avx512vbmi2 = false;
    }
}

#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
