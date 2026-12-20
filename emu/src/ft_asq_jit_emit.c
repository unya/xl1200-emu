/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_jit_emit.c — ASQ register, stack, IPU & Bank-1 codegen emitters
 */

#include "ft_asq_jit_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 4. Shared ASQ Register, Stack, IPU & Bank-1 Codegen Emitters               *
 * ========================================================================== */

static void emit_load_asq_reg(IvoryJitBuf *b, JitReg dst, uint32_t r, JitReg tmp) {
    r &= 31U;
    int32_t off = (int32_t)offsetof(PhotonAsq, r) + (int32_t)(r * 4U);
    if (r < 28U) {
        jit_mov_rm32(b, dst, JREG_RBX, off);
    } else {
        jit_movzx_rm8(b, tmp, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
        jit_shl_ri32(b, tmp, 4U);
        jit_mov_rm32_sib(b, dst, JREG_RBX, tmp, 0U, off);
    }
}

static void emit_store_asq_reg(IvoryJitBuf *b, uint32_t r, JitReg src, JitReg tmp) {
    r &= 31U;
    int32_t off = (int32_t)offsetof(PhotonAsq, r) + (int32_t)(r * 4U);
    if (r < 28U) {
        jit_mov_mr32(b, JREG_RBX, off, src);
    } else {
        jit_movzx_rm8(b, tmp, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
        jit_shl_ri32(b, tmp, 4U);
        jb_mov_mr32_sib(b, JREG_RBX, tmp, 0U, off, src);
    }
}

static void emit_sync_cycle_count(IvoryJitBuf *b, bool is_step1, uint32_t k_in_blk) {
    if (is_step1) {
        return;
    }
    jit_mov_rm64(b, JREG_R10, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, base_cycle));
    jit_mov_rr32(b, JREG_R11, JREG_R15);
    if (k_in_blk != 0U) {
        jit_add_ri32(b, JREG_R11, (int32_t)k_in_blk);
    }
    jit_add_rr64(b, JREG_R10, JREG_R11);
    jit_mov_mr64(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count), JREG_R10);
}



void ft_fl_add(FtFixList *fl, uint32_t ph) {
    if (fl->count < 64U) {
        fl->offs[fl->count++] = ph;
    } else {
        fl->overflow = true;
    }
}

void ft_fl_patch_all(IvoryJitBuf *b, const FtFixList *fl, uint32_t target) {
    if (fl->overflow) {
        b->oom = true;
    }
    for (uint32_t i = 0U; i < fl->count; i++) {
        jit_patch_rel32(b, fl->offs[i], target);
    }
}

/* Instruction classification helpers */
bool ipu_op_supported(uint32_t op24) {
    uint32_t top3 = (op24 >> 21) & 7U;
    if (top3 == 7U && ((op24 >> 10) & 1U) != 0U &&
        ((op24 >> 7) & 0x0FU) == 0x0FU && ((op24 >> 5) & 3U) == 3U) {
        uint32_t f2 = (op24 >> 11) & 31U;
        if (f2 == 0x00U || f2 == 0x02U) {
            return false; /* mul / div */
        }
    }
    return true;
}

static bool psu_uses_cond(const FtMicroOp *uop) {
    if (uop->kind != (uint8_t)FT_UOP_SHORT) {
        return false;
    }
    uint32_t hi2 = (uop->bank0 >> 30) & 3U;
    return (hi2 == 1U) || (uop->psu_op == 0x08U) || (uop->psu_op == 0x0CU);
}

static bool ipu_drives_ad(uint32_t op24) {
    uint32_t top3 = (op24 >> 21) & 7U;
    if (top3 == 6U) {
        return true;
    }
    if (top3 == 7U && ((op24 >> 10) & 1U) != 0U) {
        uint32_t ext4 = (op24 >> 7) & 0x0FU;
        if (ext4 == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            uint32_t f2  = (op24 >> 11) & 31U;
            return (sub == 3U) && (f2 == 0x18U || f2 == 0x19U);
        }
        uint32_t ext = (op24 >> 7) & 7U;
        return ext <= 5U;
    }
    return false;
}

bool uop_is_p3_op(const FtMicroOp *uop) {
    if (uop->b1_pix_path == 0U) {
        return false;
    }
    return (((uop->b1_pix_path >> 4) & 7U) == 7U) || ((uop->b1_pix_path & (1U << 2)) != 0U);
}

bool uop_enqueues_pipe(const FtMicroOp *uop) {
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U) {
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            if ((uop->b1_mem_dp & 0x1FU) != 0x19U) {
                return true; /* 1-cycle AD write pipeline */
            }
        } else if (uop->b1_mem_dp != 0U) {
            uint8_t grp = (uop->b1_mem_dp >> 4) & 3U;
            uint8_t sub = uop->b1_mem_dp & 0x0FU;
            if ((grp == 0U && sub == 2U) || (grp == 2U && sub >= 8U)) {
                return true; /* +3 cycle read_pipe */
            }
        }
        if ((uop->b1_misc & 7U) == 2U) {
            return true; /* Local Device Read -> +3/+4 cycle read_pipe */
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
                if (reg5 != 0x19U) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool uop_writes_activity(const FtMicroOp *uop) {
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U) {
        if ((uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U) {
            return true;
        }
        if (uop->b1_mem_dp != 0U) {
            return true;
        }
        if (uop_is_p3_op(uop)) {
            return true;
        }
    }
    return false;
}

/* Check if an INTRA op is handled inline or must bail to C */
static bool intra_op_supported(const FtMicroOp *uop) {
    uint32_t op3   = (uop->bank0 >> 21) & 7U;
    uint32_t ext2  = (uop->bank0 >> 11) & 31U;
    uint32_t cop2  = (uop->bank0 >> 22) & 3U;
    if (ext2 == 0x05U) {
        return false; /* rfi0 */
    }
    if (cop2 == 3U && ext2 == 0x02U) {
        return false; /* trap */
    }
    if ((op3 == 0U || op3 == 4U || op3 == 2U || op3 == 5U) && ext2 == 0U) {
        return true; /* push / pop */
    }
    if ((op3 == 2U || op3 == 5U) && ext2 == 1U) {
        return true; /* peek */
    }
    /* Write to PSU regs (.tim/.ssr/.iea/.ifa/.brk/.ibr) -> bail so timer/IRQ/brk updates cleanly */
    if (op3 == 1U || (cop2 == 3U && ((ext2 & 0x18U) == 0x18U ||
        ext2 == 0x06U || ext2 == 0x08U || ext2 == 0x0AU ||
        ext2 == 0x0CU || ext2 == 0x0EU || ext2 == 0x0FU))) {
        if ((ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            return (extn >= 8U && extn <= 11U);
        }
        return false; /* .tim/.ssr/.iea/.ifa/.brk/.ibr write -> bail */
    }
    /* Read from ext regs or .ssr/.iea/.ifa/.ila (NOT .tim, which is lazy-batched!) */
    if (op3 == 3U || cop2 == 3U) {
        if ((ext2 & 0x10U) == 0U && ext2 == 0x07U) {
            return false; /* .tim read -> bail for exact cycle tim */
        }
        return true;
    }
    return false;
}

/* Check if a single instruction (assuming active / non-neutralized) can be JIT-compiled */
bool uop_is_compilable(const FtMicroOp *uop) {
    if (uop->valid == 0U) {
        return false;
    }
    if ((uop->b1_flags & (FT_B1F_SPARE22 | FT_B1F_NO_PREEMPT)) != 0U) {
        return false; /* hazard / no_preempt tracking -> exact C path */
    }
    switch ((FtMicroOpKind)uop->kind) {
    case FT_UOP_SHORT:
        if (uop->psu_op == 0x04U) {
            return false; /* rfi1 */
        }
        return ipu_op_supported(uop->bank0 & UINT32_C(0x00FFFFFF));
    case FT_UOP_LONG_BSR:
    case FT_UOP_LONG_SOB:
    case FT_UOP_LONG_BR:
    case FT_UOP_LONG_BRP:
        return true;
    case FT_UOP_INTRA:
        return intra_op_supported(uop);
    default:
        return false;
    }
}

/* Emit XL-8137 24-bit IPU operation.
 * Always writes LSLOT_IPU_RESULT if (need_res || is_st),
 * LSLOT_IPU_AD_VAL if need_ad, LSLOT_IPU_COND if need_cond.
 * NEVER clobbers flags before jb_setcc_r8! */
static void emit_ipu_op(IvoryJitBuf *b, uint32_t op24,
                        bool need_res, bool need_ad, bool need_cond,
                        bool is_st, bool latch_ras_dbus,
                        bool is_cop_poll_psu, bool is_step1) {
    uint32_t top3 = (op24 >> 21) & 7U;
    uint32_t ra   = (op24 >> 16) & 31U;
    uint32_t f2   = (op24 >> 11) & 31U;
    uint32_t rb   = op24 & 31U;

    bool wrote_res  = false;
    bool wrote_ad   = false;
    bool wrote_cond = false;

    if (need_ad && !ipu_drives_ad(op24)) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
        wrote_ad = true;
    }

    switch (top3) {
    case 0U: { /* Deposit / Merge */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     merge = ((op24 >> 5) & 1U) != 0U;
        uint32_t l     = (f2 == 0U) ? 32U : f2;
        if (shf + l > 32U) {
            l = 32U - shf;
        }
        uint32_t mask = (l >= 32U) ? UINT32_C(0xFFFFFFFF) : ((UINT32_C(1) << l) - 1U);
        emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
        if (mask != UINT32_C(0xFFFFFFFF)) {
            jit_and_ri32(b, JREG_RAX, (int32_t)mask);
        }
        if (shf != 0U) {
            jit_shl_ri32(b, JREG_RAX, (uint8_t)shf);
        }
        if (merge) {
            uint32_t clr_mask = ~(mask << shf);
            if (clr_mask != 0U) {
                emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                if (clr_mask != UINT32_C(0xFFFFFFFF)) {
                    jit_and_ri32(b, JREG_RCX, (int32_t)clr_mask);
                }
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
            }
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 1U: { /* Extract / Merge Immediate */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     imm_p = ((op24 >> 5) & 1U) != 0U;
        if (!imm_p) {
            uint32_t l = (f2 == 0U) ? 32U : f2;
            emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
            if (shf != 0U) {
                jit_sar_ri32(b, JREG_RAX, (uint8_t)shf);
            }
            if (l < 32U) {
                jit_and_ri32(b, JREG_RAX, (int32_t)((UINT32_C(1) << l) - 1U));
            }
        } else {
            uint32_t l = (f2 == 0U) ? 32U : f2;
            if (shf + l > 32U) {
                l = 32U - shf;
            }
            uint32_t mask     = (l >= 32U) ? UINT32_C(0xFFFFFFFF) : ((UINT32_C(1) << l) - 1U);
            uint32_t imm      = (uint32_t)ft_jit_sext32(rb, 5U);
            uint32_t ins      = (imm & mask) << shf;
            uint32_t clr_mask = ~(mask << shf);
            if (clr_mask == 0U) {
                jit_mov_ri32(b, JREG_RAX, ins);
            } else {
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                if (clr_mask != UINT32_C(0xFFFFFFFF)) {
                    jit_and_ri32(b, JREG_RAX, (int32_t)clr_mask);
                }
                if (ins != 0U) {
                    jit_or_ri32(b, JREG_RAX, (int32_t)ins);
                }
            }
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 2U: { /* ldhi ra, imm16 */
        uint32_t res = (uint32_t)ft_jit_sext32(op24 & 0xFFFFU, 16U);
        jit_mov_ri32(b, JREG_RAX, res);
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, (res != 0U) ? 1U : 0U);
            wrote_cond = true;
        }
        break;
    }
    case 3U: { /* mhwhi ra, imm16 */
        uint32_t hi16 = (op24 & 0xFFFFU) << 16;
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        jit_and_ri32(b, JREG_RAX, 0xFFFF);
        if (hi16 != 0U) {
            jit_or_ri32(b, JREG_RAX, (int32_t)hi16);
        }
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_cond) {
            jit_test_rr32(b, JREG_RAX, JREG_RAX);
            jb_setcc_r8(b, JCC_NE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        break;
    }
    case 4U: { /* Dynamic Field OR Arithmetic */
        if (((op24 >> 8) & 7U) == 7U) {
            jit_mov_rr64(b, C_ARG0, JREG_RBX);
            jit_mov_ri32(b, C_ARG1, op24);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_dyn_field);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
        } else {
            uint32_t ext      = (op24 >> 7) & 0x0FU;
            uint32_t cn       = (op24 >> 5) & 3U;
            bool     is_sub   = (ext == 1U || ext == 3U || ext == 5U || ext == 7U ||
                                 ext == 9U || ext == 0xBU || ext == 0xDU);
            bool     upd_c    = (ext <= 3U || (ext >= 8U && ext <= 0xDU));
            bool     is_uns   = ((ext & 0x0CU) == 0U);
            bool     uses_cin = (ext == 2U || ext == 3U || ext == 0xAU || ext == 0xBU);
            bool     uses_imm = (ext == 4U || ext == 5U || ext == 0xCU || ext == 0xDU);
            int32_t  imm      = ft_jit_sext32(rb, 5U);

            if (!uses_cin) {
                if (!is_sub) {
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                    if (uses_imm) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    } else {
                        emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                        jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    }
                    /* Extract all needed flags BEFORE any flag-clobbering op! */
                    if (upd_c) {
                        jb_setcc_r8(b, JCC_B, JREG_R9); /* c32 = CF */
                    }
                    if (need_cond) {
                        if (is_uns) {
                            if (cn == 0U || cn == 3U) {
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jb_setcc_r8(b, JCC_B, JREG_R8);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_R8, JREG_R8);
                                jit_or_rr32(b, JREG_RDX, JREG_R8);
                            } else if (cn == 1U) {
                                jit_mov_ri32(b, JREG_RDX, 1U);
                            } else {
                                jb_setcc_r8(b, JCC_B, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            }
                        } else {
                            if (cn == 0U) {
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jb_setcc_r8(b, JCC_O, JREG_R8);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_R8, JREG_R8);
                                jit_or_rr32(b, JREG_RDX, JREG_R8);
                            } else if (cn == 1U) {
                                jb_setcc_r8(b, JCC_GE, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            } else if (cn == 2U) {
                                jb_setcc_r8(b, JCC_O, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            } else {
                                jb_setcc_r8(b, JCC_G, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            }
                        }
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    if (upd_c) {
                        jit_movzx_r32_r8(b, JREG_R9, JREG_R9);
                        jit_shl_ri32(b, JREG_R9, 10U);
                        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                        jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                    }
                } else {
                    if (uses_imm) {
                        jit_mov_ri32(b, JREG_RAX, (uint32_t)imm);
                    } else {
                        emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    }
                    emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
                    /* For sub(op_l, a_val): CF = !c32, OF = tcovf, SF = sign, ZF = (res==0) */
                    if (upd_c) {
                        jb_setcc_r8(b, JCC_AE, JREG_R9); /* c32 = !CF */
                    }
                    if (need_cond) {
                        static const JitCC k_sub_u[4] = { JCC_NE, JCC_AE, JCC_B, JCC_A };
                        static const JitCC k_sub_s[4] = { JCC_NE, JCC_GE, JCC_O, JCC_G };
                        jb_setcc_r8(b, is_uns ? k_sub_u[cn] : k_sub_s[cn], JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    if (upd_c) {
                        jit_movzx_r32_r8(b, JREG_R9, JREG_R9);
                        jit_shl_ri32(b, JREG_R9, 10U);
                        jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                        jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                    }
                }
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
            } else {
                /* Exact 64-bit mirror of ft_xl8137_exec for addcu/subbu/addc/subb */
                if (!is_sub) {
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);  /* op_l (zero-ext 64) */
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);  /* op_r (zero-ext 64) */
                } else {
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);  /* op_l = b_val */
                    emit_load_asq_reg(b, JREG_RCX, ra, JREG_R10);
                    jit_not_r32(b, JREG_RCX);                      /* op_r = ~a_val (zero-ext 64) */
                }
                jit_mov_rm32(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                jit_shr_ri32(b, JREG_RDX, 10U);
                jit_and_ri32(b, JREG_RDX, 1);                      /* cin */

                /* Save op_l & op_r for c31 if signed cond needed */
                if (need_cond && !is_uns) {
                    jit_mov_rr32(b, JREG_R8, JREG_RAX);
                    jit_and_ri32(b, JREG_R8, 0x7FFFFFFF);
                    jit_mov_rr32(b, JREG_R9, JREG_RCX);
                    jit_and_ri32(b, JREG_R9, 0x7FFFFFFF);
                    jit_add_rr32(b, JREG_R8, JREG_R9);
                    jit_add_rr32(b, JREG_R8, JREG_RDX);
                    jit_shr_ri32(b, JREG_R8, 31U);                 /* r8d = c31 */
                }

                jit_add_rr64(b, JREG_RAX, JREG_RCX);
                jit_add_rr64(b, JREG_RAX, JREG_RDX);               /* rax = sum64 */
                jit_mov_rr64(b, JREG_RCX, JREG_RAX);
                jit_shr_ri64(b, JREG_RCX, 32U);
                jit_and_ri32(b, JREG_RCX, 1);                      /* ecx = c32 */
                jit_mov_rr32(b, JREG_RAX, JREG_RAX);               /* eax = res */

                if (upd_c) {
                    jit_mov_rr32(b, JREG_R9, JREG_RCX);
                    jit_shl_ri32(b, JREG_R9, 10U);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~JIT_PSR_C);
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_R9);
                }
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    if (is_uns) {
                        /* usovf = is_sub ^ c32; ge = !is_sub || c32; ne = (res!=0) || usovf */
                        jit_mov_rr32(b, JREG_R9, JREG_RCX);
                        if (is_sub) {
                            jit_xor_ri32(b, JREG_R9, 1);           /* r9d = usovf */
                        }
                        if (cn == 2U) {
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R9);
                        } else if (cn == 1U) {
                            if (!is_sub) {
                                jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, 1U);
                            } else {
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RCX);
                            }
                        } else {
                            jit_test_rr32(b, JREG_RAX, JREG_RAX);
                            jb_setcc_r8(b, JCC_NE, JREG_RDX);
                            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                            jit_or_rr32(b, JREG_RDX, JREG_R9);     /* edx = ne */
                            if (cn == 3U && is_sub) {
                                jit_and_rr32(b, JREG_RDX, JREG_RCX);
                            }
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        }
                    } else {
                        /* tcovf = c32 ^ c31 (r8d); sign = res>>31; ge = (sign==tcovf); ne = (res!=0)||tcovf */
                        jit_xor_rr32(b, JREG_R8, JREG_RCX);        /* r8d = tcovf */
                        if (cn == 2U) {
                            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R8);
                        } else {
                            jit_mov_rr32(b, JREG_R9, JREG_RAX);
                            jit_shr_ri32(b, JREG_R9, 31U);         /* r9d = sign */
                            jit_xor_rr32(b, JREG_R9, JREG_R8);
                            jit_xor_ri32(b, JREG_R9, 1);           /* r9d = ge */
                            if (cn == 1U) {
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_R9);
                            } else {
                                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                                jit_or_rr32(b, JREG_RDX, JREG_R8); /* edx = ne */
                                if (cn == 3U) {
                                    jit_and_rr32(b, JREG_RDX, JREG_R9);
                                }
                                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                            }
                        }
                    }
                    wrote_cond = true;
                }
            }
        }
        break;
    }
    case 5U: { /* Add Immediate 10 OR Logical */
        if (((op24 >> 10) & 1U) != 0U) {
            int32_t imm10 = ft_jit_sext32(op24 & 0x3FFU, 10U);
            emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
            if (imm10 != 0) {
                jit_add_ri32(b, JREG_RAX, imm10);
            }
            emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                jit_test_rr32(b, JREG_RAX, JREG_RAX);
                jb_setcc_r8(b, JCC_NE, JREG_RDX);
                jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
        } else {
            uint32_t ext = (op24 >> 6) & 0x0FU;
            bool     bnz = ((op24 >> 5) & 1U) != 0U;
            switch (ext) {
            case 0xFU: jit_mov_ri32(b, JREG_RAX, 0U); break;
            case 0x0U: jit_mov_ri32(b, JREG_RAX, UINT32_C(0xFFFFFFFF)); break;
            case 0xCU: emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10); break;
            case 0xAU: emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10); break;
            case 0x3U: emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10); jit_not_r32(b, JREG_RAX); break;
            case 0x5U: emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10); jit_not_r32(b, JREG_RAX); break;
            case 0xEU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0xDU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RCX);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0xBU:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RAX);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x9U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_xor_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x8U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x7U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            case 0x6U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_xor_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            case 0x4U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RCX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x2U:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_not_r32(b, JREG_RAX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                break;
            case 0x1U:
            default:
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_and_rr32(b, JREG_RAX, JREG_RCX);
                jit_not_r32(b, JREG_RAX);
                break;
            }
            emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
            if (need_res || is_st) {
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                wrote_res = true;
            }
            if (need_cond) {
                if (!bnz) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                } else {
                    /* All 4 bytes non-zero */
                    jit_mov_ri32(b, JREG_RDX, 0U);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0xFF000000));
                    uint32_t jz0 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x00FF0000));
                    uint32_t jz1 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x0000FF00));
                    uint32_t jz2 = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_RAX, UINT32_C(0x000000FF));
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_patch_rel32(b, jz0, b->pos);
                    jit_patch_rel32(b, jz1, b->pos);
                    jit_patch_rel32(b, jz2, b->pos);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                }
                wrote_cond = true;
            }
        }
        break;
    }
    case 6U: { /* adr ra, disp16 */
        int32_t disp16 = ft_jit_sext32(op24 & 0xFFFFU, 16U);
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        jit_add_ri32(b, JREG_RAX, disp16);
        if (need_cond) {
            jb_setcc_r8(b, ((op24 & 0x8000U) == 0U) ? JCC_B : JCC_AE, JREG_RDX);
            jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
            wrote_cond = true;
        }
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        if (need_res || is_st) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
            wrote_res = true;
        }
        if (need_ad) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
            wrote_ad = true;
        }
        break;
    }
    case 7U: {
        if (((op24 >> 10) & 1U) == 0U) {
            /* Coprocessor / Photon 4-way FPCN Mux */
            uint32_t fpcn_sel = (op24 >> 19) & 3U;
            if (is_cop_poll_psu) {
                /* Active P3/Diff/FPU poll at intr_level==0: suppress idle-park */
                if (!is_step1) {
                    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                } else {
                    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                }
                uint32_t j_skip_ip = jit_jcc_rel32_ph(b, JCC_NE);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
                jit_patch_rel32(b, j_skip_ip, b->pos);
            }
            if (need_cond) {
                if (fpcn_sel == 0U || fpcn_sel == 1U) {
                    int32_t m_off = (fpcn_sel == 0U)
                                        ? (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask)
                                        : (int32_t)offsetof(FrameThrowerCard, p3.tx_ready_mask);
                    jit_movzx_rm8(b, JREG_RAX, JREG_R13, m_off);
                    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
                    jb_shr_r32_cl(b, JREG_RAX);
                    jit_and_ri32(b, JREG_RAX, 1);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                } else if (fpcn_sel == 2U) {
                    jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
                    jit_shr_ri32(b, JREG_RAX, 15U);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                } else {
                    jit_mov_rr64(b, C_ARG0, JREG_R12);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_fpu_coint);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RAX);
                }
                wrote_cond = true;
            }
        } else if (((op24 >> 7) & 0x0FU) == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            if (sub == 0U) {
                /* Byte Align -> C leaf helper */
                jit_mov_rr64(b, C_ARG0, JREG_RBX);
                jit_mov_ri32(b, C_ARG1, op24);
                jit_lea_disp64(b, C_ARG2, JREG_RSP, LSLOT_IPU_COND);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_align);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                wrote_cond = true;
            } else if (sub == 1U) {
                /* Bitwise Merge: f2 = (ra & ~al) | (rb & al) */
                emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                jit_mov_rm32(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                jit_and_rr32(b, JREG_RCX, JREG_RDX);
                jit_not_r32(b, JREG_RDX);
                jit_and_rr32(b, JREG_RAX, JREG_RDX);
                jit_or_rr32(b, JREG_RAX, JREG_RCX);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                    wrote_cond = true;
                }
            } else if (sub == 2U) {
                /* Perfect Exchange -> C leaf helper */
                jit_mov_rr64(b, C_ARG0, JREG_RBX);
                jit_mov_ri32(b, C_ARG1, ra);
                jit_mov_ri32(b, C_ARG2, f2);
                jit_mov_ri32(b, C_ARG3, rb);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_pexch);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_cond) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                    wrote_cond = true;
                }
            } else {
                /* sub == 3: Housekeeping (mul/div already excluded) */
                switch (f2) {
                case 0x03U: /* ldamal ra, rb */
                    emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, al), JREG_RAX);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, am), JREG_RCX);
                    break;
                case 0x04U: /* mov ra, .al */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x05U: /* amadd ra, rb */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                case 0x06U: { /* amaddis ra, imm5 */
                    int32_t imm = ft_jit_sext32(rb, 5U);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, al));
                    jit_shr_ri32(b, JREG_RCX, 31U);
                    jit_add_rr32(b, JREG_RAX, JREG_RCX);
                    if (imm != 0) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    }
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x07U: { /* amaddi ra, imm5 */
                    int32_t imm = ft_jit_sext32(rb, 5U);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, am));
                    if (imm != 0) {
                        jit_add_ri32(b, JREG_RAX, imm);
                    }
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RAX, JREG_RAX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x08U: { /* prienc ra, rb (baseline BSR!) */
                    emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                    jit_mov_ri32(b, JREG_RAX, 32U);
                    jit_test_rr32(b, JREG_RCX, JREG_RCX);
                    uint32_t j_zero = jit_jcc_rel32_ph(b, JCC_E);
                    jb_bsr_rr32(b, JREG_RDX, JREG_RCX);
                    jit_mov_ri32(b, JREG_RAX, 31U);
                    jit_sub_rr32(b, JREG_RAX, JREG_RDX);
                    jit_patch_rel32(b, j_zero, b->pos);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_cond) {
                        jit_test_rr32(b, JREG_RCX, JREG_RCX);
                        jb_setcc_r8(b, JCC_NE, JREG_RDX);
                        jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                        wrote_cond = true;
                    }
                    break;
                }
                case 0x0AU: /* mov .flr, rb */
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    jit_and_ri32(b, JREG_RAX, 31);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr), JREG_RAX);
                    jit_shl_ri32(b, JREG_RAX, 5U);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~UINT32_C(0x000003E0));
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                case 0x0BU: /* mov .sar, rb */
                    emit_load_asq_reg(b, JREG_RAX, rb, JREG_R10);
                    jit_and_ri32(b, JREG_RAX, 31);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar), JREG_RAX);
                    jb_and_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), ~UINT32_C(0x0000001F));
                    jit_alu_mr(b, false, 0x09U, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                case 0x10U: /* mov ra, .psr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000BFF));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_shl_ri32(b, JREG_RCX, 5U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_shl_ri32(b, JREG_RCX, 11U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x11U: /* mov ra, .adr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x12U: /* swpsr ra, rb */
                    jit_mov_rr64(b, C_ARG0, JREG_RBX);
                    jit_mov_ri32(b, C_ARG1, ra);
                    jit_mov_ri32(b, C_ARG2, rb);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_swpsr);
                    if (need_res || is_st) {
                        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x13U: /* ldpsrad ra, rb */
                    jit_mov_rr64(b, C_ARG0, JREG_RBX);
                    jit_mov_ri32(b, C_ARG1, ra);
                    jit_mov_ri32(b, C_ARG2, rb);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ipu_ldpsrad);
                    break;
                case 0x18U:
                case 0x19U: /* ad.adr */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    if (need_ad) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                        wrote_ad = true;
                    }
                    break;
                case 0x1CU: /* swbank ra */
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000BFF));
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, sar));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, flr));
                    jit_and_ri32(b, JREG_RCX, 31);
                    jit_shl_ri32(b, JREG_RCX, 5U);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri32(b, JREG_RDX, 11U);
                    jit_or_rr32(b, JREG_RAX, JREG_RDX);
                    jit_xor_ri32(b, JREG_RCX, 1);
                    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel), JREG_RCX);
                    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
                    jit_xor_ri32(b, JREG_RDX, (int32_t)JIT_PSR_Z);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RDX);
                    emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
                    if (need_res || is_st) {
                        jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                        wrote_res = true;
                    }
                    break;
                case 0x1DU: /* swbank */
                    jit_movzx_rm8(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel));
                    jit_xor_ri32(b, JREG_RCX, 1);
                    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, bank_sel), JREG_RCX);
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr));
                    jit_xor_ri32(b, JREG_RAX, (int32_t)JIT_PSR_Z);
                    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, psr), JREG_RAX);
                    break;
                default:
                    break;
                }
            }
        } else {
            /* Address Generation: adra/adrai/adrb/adrbi/adr/adri/addx */
            uint32_t ext = (op24 >> 7) & 7U;
            uint32_t ixs = (op24 >> 5) & 3U;
            bool     imm = (ext & 1U) != 0U;

            emit_load_asq_reg(b, JREG_R8, ra, JREG_R10);   /* a_val */
            jit_mov_rr32(b, JREG_RAX, JREG_R8);
            if (imm) {
                uint32_t delta = (uint32_t)ft_jit_sext32(rb, 5U) << ixs;
                jit_add_ri32(b, JREG_RAX, (int32_t)delta);
            } else {
                emit_load_asq_reg(b, JREG_RCX, rb, JREG_R10);
                if (ixs != 0U) {
                    jit_shl_ri32(b, JREG_RCX, (uint8_t)ixs);
                }
                jit_add_rr32(b, JREG_RAX, JREG_RCX);
            }
            /* CF = usovf, eax = sum, r8d = a_val */
            if (need_cond) {
                if (ext <= 5U) {
                    bool neg_imm = imm && ((rb & 0x10U) != 0U);
                    jb_setcc_r8(b, neg_imm ? JCC_AE : JCC_B, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                } else if (ext == 6U) {
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    jb_setcc_r8(b, JCC_NE, JREG_RDX);
                    jit_movzx_r32_r8(b, JREG_RDX, JREG_RDX);
                } else {
                    jit_mov_ri32(b, JREG_RDX, 0U);
                }
                jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_COND, JREG_RDX);
                wrote_cond = true;
            }
            if (ext <= 1U) { /* adra / adrai */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_R8);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_R8);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_R8);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_R8);
                    wrote_ad = true;
                }
            } else if (ext <= 3U) { /* adrb / adrbi */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                    wrote_ad = true;
                }
            } else if (ext <= 5U) { /* adr / adri */
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr), JREG_RAX);
                jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
                if (need_ad) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
                    wrote_ad = true;
                }
            } else if (ext == 6U) { /* addx */
                emit_store_asq_reg(b, f2, JREG_RAX, JREG_R10);
                if (need_res || is_st) {
                    jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_RESULT, JREG_RAX);
                    wrote_res = true;
                }
            }
        }
        break;
    }
    default:
        break;
    }

    if ((need_res || is_st) && !wrote_res) {
        jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_RESULT, 0U);
    }
    if (is_st) {
        jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_IPU_RESULT);
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
        if (latch_ras_dbus) {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, last_ad_bus_val), JREG_RAX);
        }
    }
    if (need_cond && !wrote_cond) {
        jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_COND, 0U);
    }
    (void)wrote_ad;
}

/* Inline 2-entry elastic pixel-path ring pop (uPIXEL-PIPE<1:0>) in pure GPRs */
static void emit_advance_pixel_pipe_inline(IvoryJitBuf *b, uint8_t pipe_ctl) {
    if ((pipe_ctl & 1U) != 0U) {
        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_src));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_src), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd), JREG_RCX);

        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_dst), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd), JREG_RCX);
    }
    if ((pipe_ctl & 2U) != 0U) {
        jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd));
        jit_and_ri32(b, JREG_RCX, 1);
        jb_movzx_rm8_sib(b, JREG_RAX, JREG_R12, JREG_RCX, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask));
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_mask), JREG_RAX);
        jit_xor_ri32(b, JREG_RCX, 1);
        jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd), JREG_RCX);
    }
}

/* Emit statically specialized Bank-1 horizontal control fields.
 * Sets `*out_may_exit_fast = true` if uMISC==1 was emitted (returns exit_fast in LSLOT_TMP_TARGET). */
static void emit_bank1_op(IvoryJitBuf *b, const FtAsqJit *jit, const FtMicroOp *uop,
                          uint32_t exec_idx, bool is_step1, uint32_t k_in_blk,
                          bool *out_may_exit_fast) {
    *out_may_exit_fast = false;
    if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) == 0U) {
        return;
    }

    uint8_t u_misc     = uop->b1_misc & 7U;
    uint8_t u_pix_pipe = (uop->b1_misc >> 4) & 3U;
    bool    u_dp_agen  = (uop->b1_flags & FT_B1F_DP_ADDR_GEN) != 0U;
    bool    u_diff_eng = (uop->b1_flags & FT_B1F_DIFF_ENG) != 0U;
    bool    u_addr_gen = (uop->b1_flags & FT_B1F_ADDR_GEN) != 0U;
    bool    u_alt_ad   = (uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U;
    uint8_t mem_dp     = uop->b1_mem_dp;
    uint8_t pp7        = uop->b1_pix_path;

    if (u_misc == 6U) {
        jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_SOFT_MATTE);
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
    }

    /* Step B1.1a & B1.1b: uPIXEL-PATH & uPIXEL-PIPE (inline P3 TX/RX + elastic ring!) */
    if (pp7 != 0U || u_pix_pipe != 0U) {
        if (pp7 == 0U) {
            emit_advance_pixel_pipe_inline(b, u_pix_pipe);
        } else {
            uint32_t src_code = (pp7 >> 4) & 7U;
            bool     dp_msk   = (pp7 & (1U << 3)) != 0U;
            bool     p3_tx    = (pp7 & (1U << 2)) != 0U;
            uint32_t mult_dst = pp7 & 3U;

            if (src_code != 6U) {
                if (src_code == 7U || p3_tx) {
                    emit_sync_cycle_count(b, is_step1, k_in_blk);
                    if (!is_step1) {
                        jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                    } else {
                        jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                    }
                    uint32_t j_sk_p3ip = jit_jcc_rel32_ph(b, JCC_NE);
                    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                    jit_patch_rel32(b, j_sk_p3ip, b->pos);
                }

                switch (src_code) {
                case 0U: {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_in));
                    jit_and_ri32(b, JREG_RAX, 0xFF);
                    jit_cmp_mi8(b, JREG_RBX,
                                (int32_t)offsetof(PhotonAsq, pix_mult_prod_to_in_active), 0U);
                    uint32_t j_no_p2i = jit_jcc_rel32_ph(b, JCC_E);
                    jit_movzx_rm8(b, JREG_RAX, JREG_RBX,
                                  (int32_t)offsetof(PhotonAsq, pix_mult_prod_to_in_val));
                    jit_patch_rel32(b, j_no_p2i, b->pos);
                    break;
                }
                case 1U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_src));
                    break;
                case 2U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_mask));
                    break;
                case 3U:
                    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.pix_out_dst));
                    break;
                case 4U:
                    jit_mov_ri32(b, JREG_RAX, 0U);
                    break;
                case 5U:
                    jit_mov_ri32(b, JREG_RAX, 0xFFU);
                    break;
                case 7U:
                    jb_call_stub(b, jit, jit->stub_p3_recv_off);
                    break;
                default:
                    jit_mov_ri32(b, JREG_RAX, 0U);
                    break;
                }

                if (dp_msk) {
                    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.ext_mask_reg), JREG_RAX);
                }
                if (p3_tx) {
                    if (mult_dst != 0U) {
                        jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);
                    }
                    jb_call_stub(b, jit, jit->stub_p3_send_off);
                    if (mult_dst != 0U) {
                        jit_mov_rm32(b, JREG_RAX, JREG_RSP, 32);
                    }
                }
                if (mult_dst != 0U) {
                    jit_mov_ri32(b, JREG_RCX, mult_dst);
                    jb_call_stub(b, jit, jit->stub_pix_mult_off);
                }
                if (u_pix_pipe != 0U) {
                    emit_advance_pixel_pipe_inline(b, u_pix_pipe);
                }
            } else {
                if (uop_is_p3_op(uop)) {
                    emit_sync_cycle_count(b, is_step1, k_in_blk);
                }
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jit_mov_ri32(b, C_ARG2, (uint32_t)pp7);
                jit_mov_ri32(b, C_ARG3, (uint32_t)u_pix_pipe);
                jb_set_c_arg4_i32(b, 0U); /* no_preempt is 0 in JIT blocks */
                jb_call_fn(b, (uintptr_t)ft_asq_jit_pix_path_pipe);
            }
        }
    }

    /* Step B1.2: uDIFF-ENG inline in x86-64 GPRs! */
    if (u_diff_eng) {
        jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
        if (u_addr_gen) {
            jit_mov_mr32(b, JREG_RSP, LSLOT_OLD_DIFF, JREG_RAX);
        }
        jit_movzx_rm16(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_op0));
        jit_movzx_rm16(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_op1));
        jit_test_ri32(b, JREG_RAX, 0x8000U);
        jb_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_RDX);
        jit_lea_sib32(b, JREG_RDX, JREG_RAX, JREG_RCX, 0U, 0);
        jb_mov_mr16(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc), JREG_RDX);

        /* Rare FT_DP_DRAW_INC_ENA check -> leaf call only when armed */
        jit_test_mi32(b, JREG_R12,
                      (int32_t)offsetof(PhotonBoard, dp.draw_ctrl),
                      FT_DP_DRAW_INC_ENA);
        uint32_t j_no_dinc = jit_jcc_rel32_ph(b, JCC_E);
        jit_shr_ri32(b, JREG_RAX, 15U);
        jit_mov_rr64(b, C_ARG0, JREG_R12);
        jit_mov_rr32(b, C_ARG1, JREG_RAX);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_diff_draw_inc);
        jit_patch_rel32(b, j_no_dinc, b->pos);
    } else if (u_addr_gen) {
        jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
        jit_mov_mr32(b, JREG_RSP, LSLOT_OLD_DIFF, JREG_RAX);
    }

    /* Step B1.3..B1.5: AUTO-STOP guard + uALT-AD / uMEM/DP + uADDR-GEN */
    uint32_t j_auto_stop = 0U;
    bool     has_auto_stop_chk = u_addr_gen && (!u_alt_ad);
    if (has_auto_stop_chk) {
        /* auto_stop = (addr_gen_ctrl & (AUTO_STOP_ENA | COUNT_SIGN)) == (AUTO_STOP_ENA | COUNT_SIGN) */
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
        jit_and_ri32(b, JREG_RAX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
        jit_cmp_ri32(b, JREG_RAX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
        j_auto_stop = jit_jcc_rel32_ph(b, JCC_E);
    }

    bool static_cas_wr = false;
    bool static_cas_rd = false;

    if (u_alt_ad) {
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jit_mov_ri32(b, C_ARG2, (uint32_t)(mem_dp & 0x1FU));
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_RESULT);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_alt_ad_write);
    } else if (mem_dp != 0U) {
        uint8_t grp = (mem_dp >> 4) & 3U;
        uint8_t sub = mem_dp & 0x0FU;

        if (grp == 3U) {
            /* Group 3: CAS-write (#o60..#o77) — HOTTEST BANK-1 OP! */
            static_cas_wr = true;
            uint32_t j_cas_done = 0U;
            bool     has_inline_fast_cas = (sub == 0U && !u_dp_agen);

            /* Inline zero-call fast path for interior STRIP + SETA(0x55)! */
            if (has_inline_fast_cas) {
                FtFixList slow_cas = { {0}, 0U, false };

                if (u_addr_gen) {
                    /* Bail to slow/stub path if auto_strip_end is active */
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_as_ok = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_patch_rel32(b, j_as_ok, b->pos);
                    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_PRE_AD_REG);
                }

                /* Check mode == FT_ADDR_MODE_STRIP (5) */
                jit_mov_rr32(b, JREG_RAX, JREG_RCX);
                jit_shr_ri32(b, JREG_RAX, 28U);
                jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_ADDR_MODE_STRIP);
                ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));

                /* Select &pb->dp.cached_ctx[proc] (proc = 2 or 3) -> %r8 */
                jit_lea_disp64(b, JREG_R8, JREG_R12,
                               (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 2U * sizeof(FtDpCachedCtx)));
                jit_lea_disp64(b, JREG_R9, JREG_R12,
                               (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 3U * sizeof(FtDpCachedCtx)));
                jit_test_ri32(b, JREG_RCX, UINT32_C(1) << 27);
                jit_cmov_rr64(b, JCC_NE, JREG_R8, JREG_R9);

                if (jit->has_avx512vl) {
                    /* AVX-512VL interior STRIP + SETA(0x55): covers fill_b, src_fifo (BITBLT!), AND bus color! */
                    jit_mov_rm32(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8));
                    /* Check alu8==0x55, plane_ena==0xFF, folded==0 (mask out src_sel byte!) */
                    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
                    jit_and_ri32(b, JREG_RDX, (int32_t)UINT32_C(0xFF00FFFF));
                    jit_cmp_ri32(b, JREG_RDX, 0x0000FF55);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
                    jit_test_rr64(b, JREG_R9, JREG_R9);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));

                    /* Dispatch src_sel (bits 23:16 of eax): 0 = fill_b/bus, 3 = src_fifo (BITBLT) */
                    jit_shr_ri32(b, JREG_RAX, 16U);
                    jit_and_ri32(b, JREG_RAX, 0xFF);
                    jit_test_rr32(b, JREG_RAX, JREG_RAX);
                    uint32_t j_not_s0 = jit_jcc_rel32_ph(b, JCC_NE);

                    /* src_sel == 0 */
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
                    uint32_t j_s0_bus = jit_jcc_rel32_ph(b, JCC_E);
                    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
                    uint32_t j_vload_done0 = jit_jmp_rel32_ph(b);

                    jit_patch_rel32(b, j_s0_bus, b->pos);
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_ST_DATA);
                    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons), 1);
                    uint32_t j_s0_1b = jit_jcc_rel32_ph(b, JCC_BE);
                    jit_mov_rr32(b, JREG_R10, JREG_RCX); /* save mem_addr */
                    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control));
                    jit_shr_ri32(b, JREG_RCX, (uint8_t)FT_MC_COMPONENT_SHIFT);
                    jit_and_ri32(b, JREG_RCX, 3);
                    jit_shl_ri32(b, JREG_RCX, 3U);
                    jb_shr_r32_cl(b, JREG_RAX);
                    jit_mov_rr32(b, JREG_RCX, JREG_R10);
                    jit_patch_rel32(b, j_s0_1b, b->pos);
                    vex_kmovb_kr(b, JK_1, JREG_RAX);
                    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
                    uint32_t j_vload_done1 = jit_jmp_rel32_ph(b);

                    /* src_sel == 3 (BITBLT src_fifo[idx]) */
                    jit_patch_rel32(b, j_not_s0, b->pos);
                    jit_cmp_ri32(b, JREG_RAX, 3);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_movzx_rm8(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                    jit_shr_ri32(b, JREG_RAX, 5U);
                    jit_and_ri32(b, JREG_RAX, 7);
                    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
                    jit_and_ri32(b, JREG_RDX, 7);
                    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl),
                                  FT_DP_DRAW_RAM_MODE);
                    jb_cmov_rr32(b, JCC_E, JREG_RAX, JREG_RDX);
                    jit_shl_ri32(b, JREG_RAX, 5U);
                    evex_vmovdqa32_rm_sib(b, JYMM_16, JREG_R12, JREG_RAX, 0U,
                                         (int32_t)offsetof(PhotonBoard, dp.src_fifo));

                    jit_patch_rel32(b, j_vload_done0, b->pos);
                    jit_patch_rel32(b, j_vload_done1, b->pos);

                    /* word_idx = (mem_addr >> 5) & 0x3FFFF; single 32B EVEX store! */
                    jit_shr_ri32(b, JREG_RCX, 5U);
                    jit_and_ri32(b, JREG_RCX, 0x0003FFFF);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri64(b, JREG_RDX, 5U);
                    jit_add_rr64(b, JREG_R9, JREG_RDX);
                    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_16);
                } else {
                    /* Baseline Wave 4 GPR path (ZERO AVX/VEX/EVEX!) */
                    jit_cmp_mi32(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8), 0x0000FF55);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_NE));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));
                    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
                    jit_test_rr64(b, JREG_R9, JREG_R9);
                    ft_fl_add(&slow_cas, jit_jcc_rel32_ph(b, JCC_E));

                    jit_shr_ri32(b, JREG_RCX, 5U);
                    jit_and_ri32(b, JREG_RCX, 0x0003FFFF);
                    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                    jit_shl_ri64(b, JREG_RDX, 5U);
                    jit_add_rr64(b, JREG_R9, JREG_RDX);

                    int32_t fb_off = (int32_t)offsetof(FtDpCachedCtx, fill_b_planes);
                    for (int32_t qw = 0; qw < 32; qw += 8) {
                        jit_mov_rm64(b, JREG_RAX, JREG_R8, fb_off + qw);
                        jit_mov_mr64(b, JREG_R9, qw, JREG_RAX);
                    }
                }

                /* Mark dirty page: logical_page = FT_PAGE_OFF_VRAM + (word_idx >> 7) */
                jit_shr_ri32(b, JREG_RCX, 7U);
                jit_mov_rr32(b, JREG_RDX, JREG_RCX);
                jit_shr_ri32(b, JREG_RDX, 6U);
                jit_mov_ri32(b, JREG_R10, 1U);
                jb_shl_r64_cl(b, JREG_R10);
                jb_or_mr64_sib(b, JREG_R12, JREG_RDX, 3U,
                               (int32_t)offsetof(PhotonBoard, bulk_dirty), JREG_R10);

                /* Card telemetry + dirty flags */
                jb_add_mi64_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_writes), 1);
                jb_mov_mi8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_dirty), 1U);
                jb_add_mi32_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, dirty_seq), 1);

                if (!is_step1) {
                    jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
                } else {
                    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
                }
                uint32_t j_sk_ip = jit_jcc_rel32_ph(b, JCC_NE);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
                jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
                jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
                jit_patch_rel32(b, j_sk_ip, b->pos);

                j_cas_done = jit_jmp_rel32_ph(b);
                ft_fl_patch_all(b, &slow_cas, b->pos);
            }

            if ((sub & 0x0CU) != 0U) {
                /* Has pop_sd or pop_msk -> needs exact cycle_count for push-to-pop check */
                emit_sync_cycle_count(b, is_step1, k_in_blk);
            }

            if (jit->has_avx512vl) {
                /* Dispatch ALL general CAS-writes to in-slab AVX-512VL stub!
                 * IN: eax=dp_mem_addr (u_dp_agen applied), ecx=bus_data, edx=sub_flags (bit4=0), esi=dp_addr_byte */
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_RSI, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_RSI, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                if (u_dp_agen) {
                    jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x1F));
                    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
                    jit_and_ri32(b, JREG_RCX, 0x1F);
                    jit_or_rr32(b, JREG_RAX, JREG_RCX);
                }
                jit_mov_ri32(b, JREG_RDX, (uint32_t)sub);
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_no_as = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    uint32_t j_no_as2 = jit_jcc_rel32_ph(b, JCC_NE);
                    jit_or_ri32(b, JREG_RDX, 0x20);
                    jit_patch_rel32(b, j_no_as, b->pos);
                    jit_patch_rel32(b, j_no_as2, b->pos);
                }
                jit_mov_rm32(b, JREG_RCX, JREG_RSP, LSLOT_ST_DATA);
                jb_call_stub(b, jit, jit->stub_avx512_cas_write_off);
            } else {
                /* Baseline Wave 4 C leaf helper fallback */
                uint32_t base_fs = (uint32_t)sub | (u_dp_agen ? 0x10U : 0U);
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                    jit_mov_ri32(b, JREG_R11, base_fs);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_AUTO_STRIP_ENA);
                    uint32_t j_no_as = jit_jcc_rel32_ph(b, JCC_E);
                    jit_test_ri32(b, JREG_R10, JIT_AGC_COUNT_MASK);
                    uint32_t j_no_as2 = jit_jcc_rel32_ph(b, JCC_NE);
                    jit_or_ri32(b, JREG_R11, 0x20);
                    jit_patch_rel32(b, j_no_as, b->pos);
                    jit_patch_rel32(b, j_no_as2, b->pos);
                    jb_set_c_arg4_r32(b, JREG_R11);
                } else {
                    jb_set_c_arg4_i32(b, base_fs);
                }

                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jb_set_c_arg5_r32(b, JREG_R10);

                if (u_addr_gen) {
                    jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, C_ARG2, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_ST_DATA);
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_write);
            }

            if (has_inline_fast_cas) {
                jit_patch_rel32(b, j_cas_done, b->pos);
            }
        } else if (grp == 2U) {
            /* Group 2: CAS-read (#o40..#o57) */
            static_cas_rd = true;
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (jit->has_avx512vl && (sub == 1U || sub == 2U || sub == 3U)) {
                /* Native AVX-512VL Src/Mask/Dst FIFO push with vpshldvd funnel barrel shift! */
                if (u_addr_gen) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, JREG_RCX, (uint32_t)sub);
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_RDX, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, JREG_RSI, u_dp_agen ? 1U : 0U);
                jb_call_stub(b, jit, jit->stub_avx512_cas_read_push_off);
            } else {
                if (u_dp_agen) {
                    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
                } else {
                    jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jb_set_c_arg4_r32(b, JREG_R10);
                jb_set_c_arg5_i32(b, u_dp_agen ? 1U : 0U);
                if (u_addr_gen) {
                    jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else {
                    jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_PRE_AD_REG);
                }
                jit_mov_ri32(b, C_ARG2, (uint32_t)mem_dp);
                jit_mov_rr64(b, C_ARG0, JREG_R13);
                jit_mov_rr64(b, C_ARG1, JREG_R12);
                jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_read);
            }
        } else if (grp == 0U && jit->has_avx512vl && (sub == 10U || sub == 11U || sub == 12U)) {
            /* Pop Src&Dst / Pop Mask / Pop All (#o12..#o14) via AVX-512VL vptestmd stub! */
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (u_dp_agen) {
                jit_movzx_rm8(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
            } else {
                jit_movzx_rm8(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_shl_ri32(b, JREG_RAX, 8U);
            uint32_t pflags = ((sub == 10U || sub == 12U) ? 1U : 0U) |
                              ((sub == 11U || sub == 12U) ? 2U : 0U) |
                              ((uint32_t)sub << 16);
            jit_or_ri32(b, JREG_RAX, (int32_t)pflags);
            jb_call_stub(b, jit, jit->stub_avx512_pop_pix_buf_off);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else if (grp == 0U && sub == 5U) {
            /* Precharge: inline 1 byte store! */
            jb_mov_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 0U);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else if (grp == 0U && (sub == 3U || sub == 4U) && !u_dp_agen) {
            /* RAS for Read / Write (no u_dp_agen hazard): inline! */
            if (u_addr_gen) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
            } else {
                jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_mov_mr32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_addr), JREG_RAX);
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_shr_ri32(b, JREG_RCX, 28U);
            jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_mode), JREG_RCX);
            jit_shr_ri32(b, JREG_RAX, 27U);
            jit_and_ri32(b, JREG_RAX, 1);
            jit_add_ri32(b, JREG_RAX, 2);
            jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.open_row_proc), JREG_RAX);
            jb_mov_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 1U);
            if (!is_step1) {
                jit_cmp_mi32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl), 0);
            } else {
                jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
            }
            uint32_t j_sk = jit_jcc_rel32_ph(b, JCC_NE);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
            jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
            jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
            jit_patch_rel32(b, j_sk, b->pos);
        } else {
            /* Remaining Group 0 / Group 1 ops -> direct C leaf helper */
            emit_sync_cycle_count(b, is_step1, k_in_blk);
            if (u_dp_agen) {
                jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc));
            } else {
                jit_movzx_rm8(b, JREG_R10, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jb_set_c_arg4_r32(b, JREG_R10);
            jit_mov_rm32(b, JREG_R11, JREG_RSP, LSLOT_ST_DATA);
            jb_set_c_arg5_r32(b, JREG_R11);
            if (u_addr_gen) {
                jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
            } else {
                jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_PRE_AD_REG);
            }
            jit_mov_ri32(b, C_ARG2, (uint32_t)mem_dp | (u_dp_agen ? 0x100U : 0U));
            jit_mov_rr64(b, C_ARG0, JREG_R13);
            jit_mov_rr64(b, C_ARG1, JREG_R12);
            jb_call_fn(b, (uintptr_t)ft_asq_jit_umem_dp_misc);
        }
    }

    /* Step B1.5: Address Generator Accumulator & Count Update INLINE! */
    if (u_addr_gen) {
        /* If u_alt_ad is set, check auto_stop here before advancing */
        uint32_t j_alt_stop = 0U;
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
        if (u_alt_ad) {
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
            jit_cmp_ri32(b, JREG_RCX, (int32_t)(JIT_AGC_AUTO_STOP_ENA | JIT_AGC_COUNT_SIGN));
            j_alt_stop = jit_jcc_rel32_ph(b, JCC_E);
        }
        /* Check adv mode statically specialized on static_cas_wr / static_cas_rd */
        uint32_t j_no_adv = 0U;
        if (static_cas_wr) {
            /* adv == 1 || adv == 3  <=>  bit 16 set */
            jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 16);
            j_no_adv = jit_jcc_rel32_ph(b, JCC_E);
        } else if (static_cas_rd) {
            /* adv == 2 || adv == 3  <=>  bit 17 set */
            jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 17);
            j_no_adv = jit_jcc_rel32_ph(b, JCC_E);
        } else {
            /* adv == 3  <=>  bits 17:16 == 3 */
            jit_mov_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, UINT32_C(0x00030000));
            jit_cmp_ri32(b, JREG_RCX, UINT32_C(0x00030000));
            j_no_adv = jit_jcc_rel32_ph(b, JCC_NE);
        }
        /* use_op1 = (ctrl & DIFF_CTRL_ENA) && (old_diff_acc & 0x8000) */
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_op0));
        jit_test_ri32(b, JREG_RAX, JIT_AGC_DIFF_CTRL_ENA);
        uint32_t j_op0 = jit_jcc_rel32_ph(b, JCC_E);
        jit_test_mi32(b, JREG_RSP, LSLOT_OLD_DIFF, 0x8000U);
        uint32_t j_op0b = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_op1));
        jit_patch_rel32(b, j_op0, b->pos);
        jit_patch_rel32(b, j_op0b, b->pos);
        jb_add_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc), JREG_RCX);
        /* Decrement low 16 bits of addr_gen_ctrl without disturbing upper 16 bits! */
        jit_sub_ri32(b, JREG_RAX, 1);
        jb_mov_mr16(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl), JREG_RAX);
        jit_patch_rel32(b, j_no_adv, b->pos);
        if (u_alt_ad) {
            jit_patch_rel32(b, j_alt_stop, b->pos);
        }
    }

    if (has_auto_stop_chk) {
        jit_patch_rel32(b, j_auto_stop, b->pos);
    }

    /* Step B1.6: DP Address Generator increment INLINE! */
    if (u_dp_agen) {
        jit_movzx_rm8(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_inc));
        jb_add_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, dp_addr_acc), JREG_RAX);
    }

    /* Step B1.7: uMISC<2:0> Local Devices & IRQ Acknowledges */
    switch (u_misc) {
    case 1U: { /* Local Device Write */
        emit_sync_cycle_count(b, is_step1, k_in_blk);
        jit_mov_rm32(b, JREG_R10, JREG_RSP, LSLOT_ST_DATA);
        jb_set_c_arg4_r32(b, JREG_R10);
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_AD_VAL);
        if (!is_step1) {
            jit_mov_rm32(b, C_ARG2, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_shl_ri32(b, C_ARG2, 31U);
        jit_or_ri32(b, C_ARG2, (int32_t)(exec_idx & 0x7FFFU));
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_local_write);
        jit_mov_mr32(b, JREG_RSP, LSLOT_TMP_TARGET, JREG_RAX);
        *out_may_exit_fast = true;
        break;
    }
    case 2U: { /* Local Device Read */
        emit_sync_cycle_count(b, is_step1, k_in_blk);
        jit_mov_rm32(b, C_ARG3, JREG_RSP, LSLOT_IPU_AD_VAL);
        if (!is_step1) {
            jit_mov_rm32(b, C_ARG2, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, C_ARG2, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_shl_ri32(b, C_ARG2, 31U);
        jit_or_ri32(b, C_ARG2, (int32_t)(exec_idx & 0x7FFFU));
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_local_read);
        break;
    }
    case 3U: /* Sync IRQ Ack (EXT1) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT1_SYNC));
        break;
    case 4U: /* Bus IRQ Ack (EXT4 + clears MAIN-CONTROL<19>) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT4_BUS));
        jb_and_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control), ~FT_MC_INTERRUPT);
        break;
    case 7U: /* FG IRQ Ack (EXT2) */
        jb_and_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ext_pending),
                   (uint8_t)(~FT_ASQ_EXT2_FG));
        break;
    default:
        break;
    }
}

/* Emit inline read_fifo[intr_lvl] pop for `ld rd` (hi3 == 6).
 * Bails to `bails` if FIFO is empty (underflow hazard -> C interpreter!). */
static void emit_ld_rip(IvoryJitBuf *b, uint32_t ld_rd, bool is_step1, FtFixList *bails) {
    /* Locate &asq->read_fifo[intr_lvl] -> %r9 */
    if (!is_step1) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
    } else {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
    }
    jit_mov_ri32(b, JREG_RCX, (uint32_t)sizeof(FtReadFifo));
    /* Multiply by sizeof(FtReadFifo) using shift/lea or conditional select */
    jit_lea_disp64(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[0]));
    jit_lea_disp64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[1]));
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    jit_cmov_rr64(b, JCC_NE, JREG_R9, JREG_R10);

    jit_movzx_rm8(b, JREG_RCX, JREG_R9, (int32_t)offsetof(FtReadFifo, count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* underflow -> bail */

    jit_movzx_rm8(b, JREG_RDX, JREG_R9, (int32_t)offsetof(FtReadFifo, head));
    jit_mov_rm32_sib(b, JREG_RAX, JREG_R9, JREG_RDX, 2U, (int32_t)offsetof(FtReadFifo, data));
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_add_ri32(b, JREG_RDX, 1);
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_ASQ_READ_FIFO_CAP);
    jb_cmov_rr32(b, JCC_AE, JREG_RDX, JREG_R10);
    jb_mov_mr8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, head), JREG_RDX);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, count), JREG_RCX);
    jit_mov_mr32(b, JREG_R9, (int32_t)offsetof(FtReadFifo, last_popped), JREG_RAX);
    emit_store_asq_reg(b, ld_rd, JREG_RAX, JREG_R10);
}

/* Emit inline XL-8136 stack push of 32-bit value in `val_reg`.
 * Bails to `bails` BEFORE modifying state if new_tos == 29 (SOV overflow hazard!). */
void emit_stack_push(IvoryJitBuf *b, JitReg val_reg, FtFixList *bails) {
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_add_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, 31);
    jit_cmp_ri32(b, JREG_R9, 29);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* SOV -> bail */

    jb_mov_mr32_sib(b, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack), val_reg);
    jit_mov_rr32(b, JREG_R10, JREG_R9);
    jit_add_ri32(b, JREG_R10, 1);
    jit_and_ri32(b, JREG_R10, 31);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sp), JREG_R10);
    jit_and_ri32(b, JREG_R8, (int32_t)~JIT_SSR_TOS_MASK);
    jit_shl_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_or_rr32(b, JREG_R8, JREG_R9);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JREG_R8);
}

/* Emit inline XL-8136 stack pop into `dst_reg` (may be JREG_RAX/RCX/RDX).
 * Bails to `bails` BEFORE modifying state if tos == 31 (SUN underflow hazard!). */
void emit_stack_pop(IvoryJitBuf *b, JitReg dst_reg, FtFixList *bails) {
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_cmp_ri32(b, JREG_R9, 31);
    ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E)); /* SUN -> bail */

    jit_mov_rm32_sib(b, dst_reg, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, sp), JREG_R9); /* new_sp = (new_tos+1)&31 == old_tos */
    jit_sub_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, 31);
    jit_and_ri32(b, JREG_R8, (int32_t)~JIT_SSR_TOS_MASK);
    jit_shl_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
    jit_or_rr32(b, JREG_R8, JREG_R9);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr), JREG_R8);
}

/* Emit P3 wait-state pre-check BEFORE any side effect on an instruction that uses P3.
 * Jumps to `bails` if stalled (so C interpreter handles exact stall + deadlock counters). */
static void emit_p3_stall_check(IvoryJitBuf *b, const FtMicroOp *uop, FtFixList *bails) {
    if (!uop_is_p3_op(uop)) {
        return;
    }
    bool want_rx = (((uop->b1_pix_path >> 4) & 7U) == 7U);
    bool want_tx = ((uop->b1_pix_path & (1U << 2)) != 0U);

    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, interboard_ctrl), FT_IB_ENABLE);
    uint32_t j_ib_off = jit_jcc_rel32_ph(b, JCC_E);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    if (want_rx) {
        jit_movzx_rm8(b, JREG_RAX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask));
        jb_shr_r32_cl(b, JREG_RAX);
        jit_test_ri32(b, JREG_RAX, 1U);
        ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    }
    if (want_tx) {
        jit_movzx_rm8(b, JREG_RAX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.tx_ready_mask));
        jb_shr_r32_cl(b, JREG_RAX);
        jit_test_ri32(b, JREG_RAX, 1U);
        ft_fl_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    }
    jit_patch_rel32(b, j_ib_off, b->pos);
}

/* Emit the active body of a non-branching instruction (or the IPU + Bank1 + ld_rip part
 * of any instruction). Does NOT execute control transfer or advance PC. */
void emit_insn_body(IvoryJitBuf *b, const FtAsqJit *jit, const FtMicroOp *uop,
                           uint32_t exec_idx, bool is_step1, uint32_t k_in_blk,
                           FtFixList *pre_bails, bool *out_may_exit_fast) {
    *out_may_exit_fast = false;

    /* P3 stall pre-check BEFORE mutating any architectural state! */
    emit_p3_stall_check(b, uop, pre_bails);

    bool has_b1      = (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U;
    bool u_addr_gen  = (uop->b1_flags & FT_B1F_ADDR_GEN) != 0U;
    bool u_dp_agen   = (uop->b1_flags & FT_B1F_DP_ADDR_GEN) != 0U;
    bool u_alt_ad    = (uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U;
    uint8_t u_misc   = uop->b1_misc & 7U;
    uint8_t mem_dp   = uop->b1_mem_dp;

    bool need_pre_ad = has_b1 && !u_alt_ad && (mem_dp != 0U) && (!u_addr_gen || !u_dp_agen);
    bool need_pre_sm = (has_b1 && u_misc == 6U) || (uop->kind == (uint8_t)FT_UOP_INTRA);
    bool need_st     = has_b1 && ((mem_dp != 0U && !u_alt_ad) || u_misc == 1U);
    bool need_res    = has_b1 && u_alt_ad;
    bool need_ad     = has_b1 && (u_misc == 1U || u_misc == 2U);
    bool need_cond   = psu_uses_cond(uop);
    bool is_short    = (uop->kind == (uint8_t)FT_UOP_SHORT);
    bool is_st       = is_short && (uop->psu_op == 0x09U);
    bool is_ld_rip   = is_short && (((uop->bank0 >> 29) & 7U) == 6U);
    uint32_t ld_rd   = (uop->bank0 >> 24) & 31U;

    /* Pre-check ld_rip FIFO non-empty BEFORE mutating IPU/Bank1! */
    if (is_ld_rip) {
        if (!is_step1) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, intr_lvl));
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level));
        }
        jit_lea_disp64(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[0]));
        jit_lea_disp64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, read_fifo[1]));
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jit_cmov_rr64(b, JCC_NE, JREG_R9, JREG_R10);
        jit_cmp_mi8(b, JREG_R9, (int32_t)offsetof(FtReadFifo, count), 0U);
        ft_fl_add(pre_bails, jit_jcc_rel32_ph(b, JCC_E));
    }

    if (need_pre_ad) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_AD_REG, JREG_RAX);
    }
    if (need_pre_sm) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, soft_matte_sum));
        jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_SOFT_MATTE, JREG_RAX);
        if (uop->kind == (uint8_t)FT_UOP_INTRA) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod));
            jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_PIX_PROD, JREG_RAX);
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod_fudged));
            jit_mov_mr32(b, JREG_RSP, LSLOT_PRE_PIX_FUDGED, JREG_RAX);
        }
    }
    if (need_st && !is_st) {
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, last_ad_bus_val));
        jit_mov_mr32(b, JREG_RSP, LSLOT_ST_DATA, JREG_RAX);
    }

    if (is_short) {
        bool latch_ras_dbus = is_st && !u_alt_ad && (mem_dp == 4U);
        emit_ipu_op(b, uop->bank0 & UINT32_C(0x00FFFFFF),
                    need_res, need_ad, need_cond, is_st, latch_ras_dbus,
                    need_cond, is_step1);
    } else {
        if (need_res) {
            jit_mov_mi32(b, JREG_RSP, LSLOT_IPU_RESULT, 0U);
        }
        if (need_ad) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, adr));
            jit_mov_mr32(b, JREG_RSP, LSLOT_IPU_AD_VAL, JREG_RAX);
        }
    }

    if (has_b1) {
        emit_bank1_op(b, jit, uop, exec_idx, is_step1, k_in_blk, out_may_exit_fast);
    }

    if (is_ld_rip) {
        FtFixList dummy = { {0}, 0U, false };
        emit_ld_rip(b, ld_rd, is_step1, &dummy);
    }
}

/* Emit non-branching FT_UOP_INTRA action (push/pop/peek/ext read/write/reg read) */
void emit_intra_psu(IvoryJitBuf *b, const FtMicroOp *uop, FtFixList *pre_bails) {
    uint32_t op3   = (uop->bank0 >> 21) & 7U;
    uint32_t ra    = (uop->bank0 >> 16) & 31U;
    uint32_t ext2  = (uop->bank0 >> 11) & 31U;
    uint32_t sub11 = uop->bank0 & 0x7FFU;
    uint32_t cop2  = (uop->bank0 >> 22) & 3U;

    if (op3 == 0U && ext2 == 0U) { /* push ra */
        emit_load_asq_reg(b, JREG_RAX, ra, JREG_R10);
        emit_stack_push(b, JREG_RAX, pre_bails);
    } else if (op3 == 4U && ext2 == 0U) { /* push ad */
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        emit_stack_push(b, JREG_RAX, pre_bails);
    } else if (op3 == 2U && ext2 == 0U) { /* pop ra */
        emit_stack_pop(b, JREG_RAX, pre_bails);
        emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
    } else if (op3 == 5U && ext2 == 0U) { /* pop ad */
        emit_stack_pop(b, JREG_RAX, pre_bails);
        jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
    } else if ((op3 == 2U || op3 == 5U) && ext2 == 1U) { /* peek ra / ad */
        jit_mov_rm32(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr));
        jit_shr_ri32(b, JREG_R9, JIT_SSR_TOS_SHIFT);
        jit_mov_rm32_sib(b, JREG_RAX, JREG_RBX, JREG_R9, 2U, (int32_t)offsetof(PhotonAsq, stack));
        if (op3 == 2U) {
            emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        } else {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        }
    } else if (op3 == 1U || (cop2 == 3U && (ext2 & 0x18U) == 0x18U)) {
        uint32_t extn = ext2 & 0x0FU;
        uint8_t  reg5 = (uint8_t)(((extn - 8U) << 3) | ((sub11 >> 8) & 7U));
        if (op3 == 1U) {
            emit_load_asq_reg(b, C_ARG3, ra, JREG_R10);
        } else {
            jit_mov_rm32(b, C_ARG3, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
        }
        jit_mov_ri32(b, C_ARG2, (uint32_t)reg5);
        jit_mov_rr64(b, C_ARG0, JREG_R13);
        jit_mov_rr64(b, C_ARG1, JREG_R12);
        jb_call_fn(b, (uintptr_t)ft_asq_jit_alt_ad_write);
    } else if (op3 == 3U || cop2 == 3U) {
        if ((ext2 & 0x10U) != 0U) {
            uint32_t extn = ext2 & 0x0FU;
            if (extn == 15U && sub11 == 0U) {
                jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ila));
            } else if (extn <= 3U) {
                uint8_t reg5 = (uint8_t)((extn << 3) | ((sub11 >> 8) & 7U));
                if (reg5 == 0x06U) {
                    jit_movzx_rm16(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, diff_acc));
                } else if (reg5 == 0x08U) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg));
                } else if (reg5 == 0x0AU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
                } else if (reg5 == 0x0CU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_acc));
                } else if (reg5 == 0x18U) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_SOFT_MATTE);
                } else if (reg5 == 0x1AU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_PIX_PROD);
                } else if (reg5 == 0x1CU) {
                    jit_mov_rm32(b, JREG_RAX, JREG_RSP, LSLOT_PRE_PIX_FUDGED);
                } else {
                    jit_mov_rr64(b, C_ARG0, JREG_R12);
                    jit_mov_ri32(b, C_ARG1, (uint32_t)reg5);
                    jb_call_fn(b, (uintptr_t)ft_asq_jit_ad_read);
                }
            } else {
                jit_mov_ri32(b, JREG_RAX, 0U);
            }
        } else {
            switch (ext2) {
            case 0x09U: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ssr)); break;
            case 0x0BU: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, iea)); break;
            case 0x0DU: jit_mov_rm32(b, JREG_RAX, JREG_RBX, (int32_t)offsetof(PhotonAsq, ifa)); break;
            default:    jit_mov_ri32(b, JREG_RAX, 0U); break;
            }
        }
        if (op3 == 3U) {
            emit_store_asq_reg(b, ra, JREG_RAX, JREG_R10);
        } else {
            jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, ad_reg), JREG_RAX);
        }
    }
}


#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
