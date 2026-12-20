/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_jit_arena.c — W^X probes, arena management & shared RX stubs for ASQ JIT
 */

#include "ft_asq_jit_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 3. W^X + CPUID/XGETBV Probes, Arena Management & Shared RX Stubs           *
 * ========================================================================== */

static void ft_asq_jit_probe_host_avx512(bool *out_avx512vl, bool *out_avx512vbmi2) {
    *out_avx512vl    = false;
    *out_avx512vbmi2 = false;

    unsigned int eax = 0U, ebx = 0U, ecx = 0U, edx = 0U;
    if (__get_cpuid_max(0U, NULL) < 7U) {
        return;
    }
    if (!__get_cpuid(1U, &eax, &ebx, &ecx, &edx)) {
        return;
    }
    /* Leaf 1 ECX: XSAVE(26) | OSXSAVE(27) | AVX(28) */
    const uint32_t req_l1_ecx = (UINT32_C(1) << 26) | (UINT32_C(1) << 27) | (UINT32_C(1) << 28);
    if ((ecx & req_l1_ecx) != req_l1_ecx) {
        return;
    }
    uint32_t xcr0_lo = 0U, xcr0_hi = 0U;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0U));
    (void)xcr0_hi;
    /* XCR0: XMM(1) | YMM(2) | OPMASK(5) | ZMM_Hi256(6) | Hi16_ZMM(7) == 0xE6 */
    if ((xcr0_lo & UINT32_C(0xE6)) != UINT32_C(0xE6)) {
        return;
    }
    __cpuid_count(7U, 0U, eax, ebx, ecx, edx);
    /* Leaf 7.0 EBX: AVX512F(16) | AVX512DQ(17) | AVX512BW(30) | AVX512VL(31) */
    const uint32_t req_l7_ebx = (UINT32_C(1) << 16) | (UINT32_C(1) << 17) |
                                (UINT32_C(1) << 30) | (UINT32_C(1) << 31);
    if ((ebx & req_l7_ebx) != req_l7_ebx) {
        return;
    }
    *out_avx512vl    = true;
    *out_avx512vbmi2 = (ecx & (UINT32_C(1) << 6)) != 0U;
}

static void ft_asq_jit_probe_caps(bool *out_jit_allowed,
                                  bool *out_host_avx512vl, bool *out_host_avx512vbmi2,
                                  bool *out_use_avx512vl, bool *out_use_avx512vbmi2) {
    bool host_vl    = false;
    bool host_vbmi2 = false;
    ft_asq_jit_probe_host_avx512(&host_vl, &host_vbmi2);
    *out_host_avx512vl    = host_vl;
    *out_host_avx512vbmi2 = host_vbmi2;

    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && strcmp(env, "portable") == 0) {
        *out_jit_allowed     = false;
        *out_use_avx512vl    = false;
        *out_use_avx512vbmi2 = false;
        return;
    }
    *out_jit_allowed = true;
    if (env != NULL && (strcmp(env, "avx2") == 0 || strcmp(env, "baseline") == 0)) {
        *out_use_avx512vl    = false;
        *out_use_avx512vbmi2 = false;
        return;
    }
    *out_use_avx512vl    = host_vl;
    *out_use_avx512vbmi2 = host_vbmi2;
}

/* Map L1A3686 3-arg alu8(S, D, M) to vpternlogd(A=S, B=D, C=M, imm8):
 *   vpternlogd idx = (S<<2) | (D<<1) | M
 *   L1A3686 bit    = (~(4*M + 2*D + S)) & 7  =  7 - (4*M + 2*D + S) */
static uint8_t ft_jit_alu8_to_ternlog_imm(uint8_t alu8) {
    uint8_t imm = 0U;
    for (uint32_t idx = 0U; idx < 8U; idx++) {
        uint32_t s       = (idx >> 2) & 1U;
        uint32_t d       = (idx >> 1) & 1U;
        uint32_t m       = idx & 1U;
        uint32_t alu_bit = 7U - (4U * m + 2U * d + s);
        if (((alu8 >> alu_bit) & 1U) != 0U) {
            imm |= (uint8_t)(1U << idx);
        }
    }
    return imm;
}

/* Emit pure-GPR in-slab P3 TX stub: IN %eax(low8)=val, %r12=pb, %r13=card, %rbx=asq */
static uint32_t emit_stub_p3_send_byte(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    jb_mov_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.bus_data), JREG_RAX);
    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256);
    uint32_t j_at_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256U);
    jit_patch_rel32(b, j_at_ok, b->pos);

    jit_mov_rm32(b, JREG_R8, JREG_R12, (int32_t)offsetof(PhotonBoard, interboard_ctrl));
    jit_test_ri32(b, JREG_R8, FT_IB_ENABLE);
    uint32_t j_ret_early = jit_jcc_rel32_ph(b, JCC_E);

    /* Pack invariants into r8d: [1:0]=dst_c, [2]=bcast, [7:4]=src_slot, [8]=full_chg(0), [23:16]=val */
    jit_mov_rr32(b, JREG_R10, JREG_R8);
    jit_shr_ri32(b, JREG_R10, (uint8_t)FT_IB_WRITE_ADDR_SHIFT);
    jit_and_ri32(b, JREG_R10, 3);
    jit_test_ri32(b, JREG_R8, FT_IB_BROADCAST);
    uint32_t j_no_bc = jit_jcc_rel32_ph(b, JCC_E);
    jit_or_ri32(b, JREG_R10, 4);
    jit_patch_rel32(b, j_no_bc, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    jit_shl_ri32(b, JREG_RCX, 4U);
    jit_or_rr32(b, JREG_R10, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_shl_ri32(b, JREG_RAX, 16U);
    jit_or_rr32(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_R8, JREG_R10);

    jit_mov_rm32(b, JREG_R9, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons));
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_zero_b = jit_jcc_rel32_ph(b, JCC_E);

    jit_mov_ri32(b, JREG_RDI, 0U);
    jit_lea_disp64(b, JREG_R11, JREG_R13, (int32_t)offsetof(FrameThrowerCard, boards));
    jit_lea_disp64(b, JREG_RDX, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx));

    uint32_t loop_top = b->pos;
    /* Skip src_slot */
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 4U);
    jit_and_ri32(b, JREG_RAX, 0x0F);
    jit_cmp_rr32(b, JREG_RDI, JREG_RAX);
    uint32_t j_next0 = jit_jcc_rel32_ph(b, JCC_E);

    /* Require target board FT_IB_ENABLE */
    jit_test_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, interboard_ctrl), FT_IB_ENABLE);
    uint32_t j_next1 = jit_jcc_rel32_ph(b, JCC_E);

    /* Match broadcast or dst_c == target component */
    jit_test_ri32(b, JREG_R8, 4U);
    uint32_t j_match = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_RAX, JREG_R11, (int32_t)offsetof(PhotonBoard, main_control));
    jit_shr_ri32(b, JREG_RAX, (uint8_t)FT_MC_COMPONENT_SHIFT);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    uint32_t j_next2 = jit_jcc_rel32_ph(b, JCC_NE);

    jit_patch_rel32(b, j_match, b->pos);
    /* Push val into q = (FtP3SlotFifo *)rdx */
    jit_movzx_rm16(b, JREG_RAX, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, tail));
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_shr_ri32(b, JREG_RCX, 16U);
    jb_mov_mr8_sib(b, JREG_RDX, JREG_RAX, 0U, (int32_t)offsetof(FtP3SlotFifo, data), JREG_RCX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, (int32_t)(FT_P3_RX_FIFO_CAP - 1U));
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, tail), JREG_RAX);

    jit_movzx_rm16(b, JREG_RAX, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count));
    jit_add_ri32(b, JREG_RAX, 1);
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count), JREG_RAX);

    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shl_r32_cl(b, JREG_RSI);
    jb_or_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask), JREG_RSI);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_not_full = jit_jcc_rel32_ph(b, JCC_B);
    jb_or_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_full_mask), JREG_RSI);
    jit_or_ri32(b, JREG_R8, 0x100);
    jit_patch_rel32(b, j_not_full, b->pos);

    /* Inline ft_asq_wake_idle(r11) */
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_parked), 0U);
    jit_mov_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_miss), 0U);
    jb_mov_mi8(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.idle_poll_refresh_fp), 0U);
    jit_cmp_mi32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.run_state), (int32_t)FT_RUN_IDLE_PARK);
    uint32_t j_wake_done = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_RAX, JREG_R11, (int32_t)offsetof(PhotonBoard, main_control));
    jit_and_ri32(b, JREG_RAX, (int32_t)(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    jit_cmp_ri32(b, JREG_RAX, (int32_t)(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    jit_mov_ri32(b, JREG_RCX, (uint32_t)FT_RUN_HALTED);
    jit_mov_ri32(b, JREG_RAX, (uint32_t)FT_RUN_RUNNING);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_RAX);
    jit_mov_mr32(b, JREG_R11, (int32_t)offsetof(PhotonBoard, asq.run_state), JREG_RCX);
    jit_patch_rel32(b, j_wake_done, b->pos);

    jit_patch_rel32(b, j_next0, b->pos);
    jit_patch_rel32(b, j_next1, b->pos);
    jit_patch_rel32(b, j_next2, b->pos);
    jit_add_ri64(b, JREG_R11, (int32_t)sizeof(PhotonBoard));
    jit_add_ri64(b, JREG_RDX, (int32_t)sizeof(FtP3SlotFifo));
    jit_add_ri32(b, JREG_RDI, 1);
    jit_cmp_rr32(b, JREG_RDI, JREG_R9);
    uint32_t j_back = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_back, loop_top);

    /* Cold recompute tx_ready only when any target FIFO reached full (64) */
    jit_test_ri32(b, JREG_R8, 0x100U);
    uint32_t j_no_recomp = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jb_call_fn(b, (uintptr_t)ft_p3_recompute_tx_ready);
    jit_add_ri64(b, JREG_RSP, 40);

    jit_patch_rel32(b, j_no_recomp, b->pos);
    jit_patch_rel32(b, j_ret_early, b->pos);
    jit_patch_rel32(b, j_zero_b, b->pos);
    jit_ret(b);
    return off;
}

/* Emit pure-GPR in-slab P3 RX stub: IN %r12=pb, %r13=card, %rbx=asq; OUT %eax=byte */
static uint32_t emit_stub_p3_recv_byte(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256);
    uint32_t j_at_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.active_traffic), 256U);
    jit_patch_rel32(b, j_at_ok, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, slot));
    jb_imul_rri64(b, JREG_RDX, JREG_RCX, (int32_t)sizeof(FtP3SlotFifo));
    jit_lea_sib64(b, JREG_RDX, JREG_R13, JREG_RDX, 0U, (int32_t)offsetof(FrameThrowerCard, p3.rx));

    jit_movzx_rm16(b, JREG_R8, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count));
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_underflow = jit_jcc_rel32_ph(b, JCC_E);

    jit_movzx_rm16(b, JREG_R9, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, head));
    jb_movzx_rm8_sib(b, JREG_RAX, JREG_RDX, JREG_R9, 0U, (int32_t)offsetof(FtP3SlotFifo, data));
    jit_add_ri32(b, JREG_R9, 1);
    jit_and_ri32(b, JREG_R9, (int32_t)(FT_P3_RX_FIFO_CAP - 1U));
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, head), JREG_R9);

    jit_lea_disp32(b, JREG_R10, JREG_R8, -1);
    jb_mov_mr16(b, JREG_RDX, (int32_t)offsetof(FtP3SlotFifo, count), JREG_R10);

    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_ne = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_nonempty_mask), JREG_R11);
    jit_patch_rel32(b, j_ne, b->pos);

    jit_cmp_ri32(b, JREG_R8, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_not_was_full = jit_jcc_rel32_ph(b, JCC_B);
    jit_cmp_ri32(b, JREG_R10, (int32_t)FT_P3_RX_FIFO_CAP);
    uint32_t j_still_full = jit_jcc_rel32_ph(b, JCC_AE);

    /* Cold path: transitioned from full -> non-full */
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, p3.rx_full_mask), JREG_R11);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jb_call_fn(b, (uintptr_t)ft_p3_recompute_tx_ready);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 32);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);

    jit_patch_rel32(b, j_not_was_full, b->pos);
    jit_patch_rel32(b, j_still_full, b->pos);
    jit_ret(b);

    /* Cold underflow path -> exact C hazard recording */
    jit_patch_rel32(b, j_underflow, b->pos);
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jit_mov_rr64(b, C_ARG1, JREG_R12);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_p3_recv_byte);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);
    return off;
}

/* Emit pure-GPR in-slab 3-stage Photon pixel multiplier & soft-matte advance stub:
 *   IN: %eax = val (0..255), %ecx = mult_dst (1=fg, 2=bg, 3=matte), %rbx = &pb->asq
 *   Clobbers: %rax, %rcx, %rdx, %r8, %r9, %r10, %r11
 *   Matches ft_dp_execute_pixel_path + ft_asq_recompute_pixel_mult + ft_asq_fudge_prod bit-exactly. */
static uint32_t emit_stub_pix_mult_advance(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;

    /* Stage 2 <- Stage 1 */
    jit_mov_rm32(b, JREG_R8, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s1));
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s2), JREG_R8);
    jit_movzx_rm8(b, JREG_R9, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d1));
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d2), JREG_R9);

    /* Stage 1 <- (fg - bg) * matte; pix_bg_d1 <- bg */
    jit_movzx_rm8(b, JREG_RDX, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_fg));
    jit_movzx_rm8(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg));
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg_d1), JREG_R10);
    jit_sub_rr32(b, JREG_RDX, JREG_R10);
    jit_movzx_rm8(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_matte));
    jb_imul_rr32(b, JREG_RDX, JREG_R11);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_prod_s1), JREG_RDX);

    /* Stage 0 <- new operand (fg / bg / matte) */
    jit_cmp_ri32(b, JREG_RCX, 1);
    uint32_t j_not_fg = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_fg), JREG_RAX);
    uint32_t j_dst0 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_fg, b->pos);
    jit_cmp_ri32(b, JREG_RCX, 2);
    uint32_t j_not_bg = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_bg), JREG_RAX);
    uint32_t j_dst1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_bg, b->pos);
    jb_mov_mr8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_matte), JREG_RAX);

    jit_patch_rel32(b, j_dst0, b->pos);
    jit_patch_rel32(b, j_dst1, b->pos);

    /* pix_mult_prod = ((uint32_t)prod1 & 0xFFFFU) | ((prod1 < 0) ? 0x80000000U : 0U) */
    jit_mov_rr32(b, JREG_R10, JREG_RDX);
    jit_and_ri32(b, JREG_R10, (int32_t)UINT32_C(0x80000000));
    jit_and_ri32(b, JREG_RDX, 0xFFFF);
    jit_or_rr32(b, JREG_RDX, JREG_R10);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod), JREG_RDX);

    /* fudged2 = ft_asq_fudge_prod(prod2 = r8d); soft_matte_sum = (fudged2 + bg_d2) & 0xFF */
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 7U);
    jit_and_ri32(b, JREG_RAX, 0x1FF); /* corr */
    jit_mov_ri32(b, JREG_RCX, 0U);
    jit_mov_ri32(b, JREG_RDX, 0xFF00U);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_L, JREG_RCX, JREG_RDX); /* neg_bias = (prod2 < 0) ? 0xFF00 : 0 */
    jit_add_rr32(b, JREG_RAX, JREG_R8);
    jit_add_rr32(b, JREG_RAX, JREG_RCX);
    jit_sar_ri32(b, JREG_RAX, 8U);
    jit_and_ri32(b, JREG_RAX, 0xFF); /* fudged & 0xFF */

    jit_mov_rr32(b, JREG_R10, JREG_R8);
    jit_and_ri32(b, JREG_R10, (int32_t)UINT32_C(0x80000000));
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_or_rr32(b, JREG_RDX, JREG_R10);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, pix_mult_prod_fudged), JREG_RDX);

    jit_add_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_mr32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, soft_matte_sum), JREG_RAX);
    jit_ret(b);
    return off;
}

/* Inline helper: push 8-bit val_reg into 2-entry elastic pix_buf ring (clobbers rcx, r10) */
static void emit_pix_ring_push(IvoryJitBuf *b, int32_t off_buf, int32_t off_wr,
                               int32_t off_rd, int32_t off_cnt,
                               JitReg val_reg, JitReg ram_mode_reg) {
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, off_wr);
    jit_movzx_rm8(b, JREG_R10, JREG_R12, off_cnt);
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_no_init0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_no_init1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_R10, ram_mode_reg);
    jit_xor_ri32(b, JREG_R10, 1);
    jb_mov_mr8(b, JREG_R12, off_rd, JREG_R10);
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_patch_rel32(b, j_no_init0, b->pos);
    jit_patch_rel32(b, j_no_init1, b->pos);

    jit_and_ri32(b, JREG_RCX, 1);
    jb_mov_mr8_sib(b, JREG_R12, JREG_RCX, 0U, off_buf, val_reg);
    jit_xor_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, off_wr, JREG_RCX);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_cnt_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_R10, 1);
    jb_mov_mr8(b, JREG_R12, off_cnt, JREG_R10);
    jit_patch_rel32(b, j_cnt_ok, b->pos);
}

/* Emit AVX-512VL FIFO pop + vptestmd 8-plane extract + elastic pixel ring push stub.
 * IN: %eax = pop_sd(1) | (pop_msk<<1) | (req_row_open<<2) | (dp_addr_byte<<8) | (detail<<16) */
static uint32_t emit_stub_avx512_pop_pix_buf(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t off = b->pos;
    uint32_t slow_jumps[8];
    uint32_t n_slow = 0U;

    jit_test_ri32(b, JREG_RAX, 4U);
    uint32_t j_no_ro = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.row_open), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_no_ro, b->pos);

    /* r8d = ram_mode (0|1), r9d = ram_word (0..7), r10 = now */
    jit_mov_rm32(b, JREG_R8, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl));
    jit_and_ri32(b, JREG_R8, (int32_t)FT_DP_DRAW_RAM_MODE);
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_shr_ri32(b, JREG_R9, 13U);
    jit_and_ri32(b, JREG_R9, 7);
    jit_mov_rm64(b, JREG_R10, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count));

    /* Timing hazard pre-checks (NEVER mutate state before all checks pass!) */
    jit_test_ri32(b, JREG_RAX, 1U);
    uint32_t j_chk_no_sd = jit_jcc_rel32_ph(b, JCC_E);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
    jit_and_ri32(b, JREG_RDX, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RDX, JREG_R9); /* edx = s_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RDX);
    uint32_t j_s_ok = jit_jcc_rel32_ph(b, JCC_AE); /* CF==0 -> not valid */
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RDX, 3U, (int32_t)offsetof(PhotonBoard, dp.src_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_s_ok, b->pos);

    jit_movzx_rm8(b, JREG_RSI, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr));
    jit_and_ri32(b, JREG_RSI, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RSI, JREG_R9); /* esi = d_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RSI);
    uint32_t j_d_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RSI, 3U, (int32_t)offsetof(PhotonBoard, dp.dst_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_d_ok, b->pos);
    jit_patch_rel32(b, j_chk_no_sd, b->pos);

    jit_test_ri32(b, JREG_RAX, 2U);
    uint32_t j_chk_no_msk = jit_jcc_rel32_ph(b, JCC_E);
    jit_movzx_rm8(b, JREG_RDI, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr));
    jit_and_ri32(b, JREG_RDI, 7);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    jb_cmov_rr32(b, JCC_NE, JREG_RDI, JREG_R9); /* edi = m_slot */
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_push_valid));
    jit_bt_rr32(b, JREG_RCX, JREG_RDI);
    uint32_t j_m_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64_sib(b, JREG_R11, JREG_R12, JREG_RDI, 3U, (int32_t)offsetof(PhotonBoard, dp.mask_push_cyc));
    jit_add_ri64(b, JREG_R11, 3);
    jit_cmp_rr64(b, JREG_R10, JREG_R11);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_m_ok, b->pos);
    jit_patch_rel32(b, j_chk_no_msk, b->pos);

    /* Broadcast (1U << (dp_addr_byte & 31)) into ymm20 for 1-insn vptestmd bitplane gather! */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 8U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    evex_vpbroadcastd_rkz(b, JYMM_20, JK_0, false, JREG_R11);

    /* Execute pop_sd */
    jit_test_ri32(b, JREG_RAX, 1U);
    uint32_t j_do_no_sd = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_sd_ram0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_push_valid), JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid), JREG_R11);
    jit_patch_rel32(b, j_sd_ram0, b->pos);

    jit_mov_rr32(b, JREG_R10, JREG_RDX);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.src_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_src_cnt),
                       JREG_R11, JREG_R8);

    jit_mov_rr32(b, JREG_R10, JREG_RSI);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.dst_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_dst_cnt),
                       JREG_R11, JREG_R8);

    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_sd_ram1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_RDX, 1);
    jit_and_ri32(b, JREG_RDX, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr), JREG_RDX);
    jit_add_ri32(b, JREG_RSI, 1);
    jit_and_ri32(b, JREG_RSI, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr), JREG_RSI);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_sc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_count), JREG_RCX);
    jit_patch_rel32(b, j_sc0, b->pos);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_dc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count), JREG_RCX);
    jit_patch_rel32(b, j_dc0, b->pos);
    jit_patch_rel32(b, j_sd_ram1, b->pos);
    jit_patch_rel32(b, j_do_no_sd, b->pos);

    /* Execute pop_msk */
    jit_test_ri32(b, JREG_RAX, 2U);
    uint32_t j_do_no_msk = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_msk_ram0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r32_cl(b, JREG_R11);
    jit_not_r32(b, JREG_R11);
    jb_and_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_push_valid), JREG_R11);
    jit_patch_rel32(b, j_msk_ram0, b->pos);

    jit_mov_rr32(b, JREG_R10, JREG_RDI);
    jit_shl_ri32(b, JREG_R10, 5U);
    evex_vptestmd_km_sib(b, JK_1, JYMM_20, JREG_R12, JREG_R10, 0U,
                         (int32_t)offsetof(PhotonBoard, dp.mask_fifo));
    vex_kmovb_rk(b, JREG_R11, JK_1);
    emit_pix_ring_push(b,
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_wr),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_rd),
                       (int32_t)offsetof(PhotonBoard, dp.pix_buf_mask_cnt),
                       JREG_R11, JREG_R8);

    jit_test_rr32(b, JREG_R8, JREG_R8);
    uint32_t j_msk_ram1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_and_ri32(b, JREG_RDI, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr), JREG_RDI);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_count));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_mc0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_ri32(b, JREG_RCX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_count), JREG_RCX);
    jit_patch_rel32(b, j_mc0, b->pos);
    jit_patch_rel32(b, j_msk_ram1, b->pos);
    jit_patch_rel32(b, j_do_no_msk, b->pos);
    jit_ret(b);

    /* Cold hazard path -> exact C recording + pop */
    for (uint32_t i = 0U; i < n_slow; i++) {
        jit_patch_rel32(b, slow_jumps[i], b->pos);
    }
    jit_sub_ri64(b, JREG_RSP, 40);
    jit_mov_rr32(b, C_ARG2, JREG_RAX);
    jit_mov_rr64(b, C_ARG0, JREG_R13);
    jit_mov_rr64(b, C_ARG1, JREG_R12);
    jb_call_fn(b, (uintptr_t)ft_asq_jit_pop_pix_buf_slow);
    jit_add_ri64(b, JREG_RSP, 40);
    jit_ret(b);
    return off;
}

/* Emit universal AVX-512VL CAS-write stub (PIXEL, STRIP, 8BIT_COMP, FILL-*, all 256 alu8).
 * IN: %eax=dp_mem_addr (u_dp_agen applied), %ecx=bus_data, %edx=sub_flags (bit 0x10==0),
 *     %esi=dp_addr_byte, %r12=pb, %r13=card, %rbx=asq. */
static uint32_t emit_stub_avx512_cas_write(IvoryJitBuf *b, const FtAsqJit *jit,
                                           uint32_t off_ternlog_tbl, uint32_t off_pop_pix_buf) {
    jb_align16(b);
    uint32_t off = b->pos;
    uint32_t slow_jumps[12];
    uint32_t n_slow = 0U;

    /* Phase 1: Bail checks (MUST NOT modify eax, ecx, edx, esi!) */
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jb_cmp_mi64_zero(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);

    /* Select &pb->dp.cached_ctx[proc] -> %r8 */
    jit_lea_disp64(b, JREG_R8, JREG_R12,
                   (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 2U * sizeof(FtDpCachedCtx)));
    jit_lea_disp64(b, JREG_R9, JREG_R12,
                   (int32_t)(offsetof(PhotonBoard, dp.cached_ctx) + 3U * sizeof(FtDpCachedCtx)));
    jit_test_ri32(b, JREG_RAX, UINT32_C(1) << 27);
    jit_cmov_rr64(b, JCC_NE, JREG_R8, JREG_R9);

    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, valid), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, folded), 0U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 2U);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_E);

    /* Mode dispatch check: allow {PIXEL(4), STRIP(5), 8BIT_COMP(6)} and {FILL_*(13..15)} */
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_shr_ri32(b, JREG_R9, 28U);
    jit_lea_disp32(b, JREG_R10, JREG_R9, -4);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_mode_ok0 = jit_jcc_rel32_ph(b, JCC_BE);
    jit_cmp_ri32(b, JREG_R9, 13);
    slow_jumps[n_slow++] = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_mode_ok0, b->pos);

    /* Phase 2: Mode-specific word_idx (rdi), pix_mask (r10d), and src (ymm16) */
    uint32_t j_src_ready[8];
    uint32_t n_src_ready = 0U;
    uint32_t j_src_nonzero[6];
    uint32_t n_src_nonzero = 0U;

    /* Check STRIP (5) first (hottest) */
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_STRIP);
    uint32_t j_not_strip = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_ri32(b, JREG_R10, UINT32_C(0xFFFFFFFF));
    jit_test_ri32(b, JREG_RDX, 0x23U);
    uint32_t j_strip_interior = jit_jcc_rel32_ph(b, JCC_E);
    /* Edge-masked STRIP: exact ft_dp_strip_pixel_mask */
    jit_mov_rr32(b, JREG_R9, JREG_RCX); /* save bus_data */
    jit_and_ri32(b, JREG_RAX, 31);
    jit_mov_rm32(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
    jit_and_ri32(b, JREG_R11, (int32_t)(UINT32_C(1) << 19)); /* x_back */
    jit_test_ri32(b, JREG_RDX, 2U);
    uint32_t j_have_f = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RAX, 0U);
    jit_mov_ri32(b, JREG_RCX, 31U);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    jb_cmov_rr32(b, JCC_NE, JREG_RAX, JREG_RCX);
    jit_patch_rel32(b, j_have_f, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_last_edge));
    jit_and_ri32(b, JREG_RCX, 31);
    jit_test_ri32(b, JREG_RDX, 0x21U);
    uint32_t j_have_l = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RCX, 31U);
    jit_mov_ri32(b, JREG_R10, 0U);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    jb_cmov_rr32(b, JCC_NE, JREG_RCX, JREG_R10);
    jit_patch_rel32(b, j_have_l, b->pos);

    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_no_xswap = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_patch_rel32(b, j_no_xswap, b->pos);

    jit_mov_ri32(b, JREG_R10, 0U);
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    uint32_t j_strip_empty = jit_jcc_rel32_ph(b, JCC_A);
    jit_sub_rr32(b, JREG_RCX, JREG_RAX);
    jit_add_ri32(b, JREG_RCX, 1); /* width in 1..32 */
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r64_cl(b, JREG_R10);
    jit_sub_ri64(b, JREG_R10, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX); /* lo */
    jb_shl_r32_cl(b, JREG_R10);
    jit_patch_rel32(b, j_strip_empty, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_R9); /* restore bus_data */
    jit_patch_rel32(b, j_strip_interior, b->pos);
    uint32_t j_strip_src = jit_jmp_rel32_ph(b);

    /* PIXEL (4) */
    jit_patch_rel32(b, j_not_strip, b->pos);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_PIXEL);
    uint32_t j_not_pixel = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r32_cl(b, JREG_R10);
    jit_mov_rr32(b, JREG_RCX, JREG_R9);

    /* Shared src_sel==0 loader for PIXEL & STRIP */
    jit_patch_rel32(b, j_strip_src, b->pos);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
    uint32_t j_ps_bus = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ps_bus, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_cmp_mi32(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, num_photons), 1);
    uint32_t j_ps_1b = jit_jcc_rel32_ph(b, JCC_BE);
    jit_mov_rm32(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, main_control));
    jit_shr_ri32(b, JREG_RCX, (uint8_t)FT_MC_COMPONENT_SHIFT);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_shl_ri32(b, JREG_RCX, 3U);
    jb_shr_r32_cl(b, JREG_RAX);
    jit_patch_rel32(b, j_ps_1b, b->pos);
    vex_kmovb_kr(b, JK_1, JREG_RAX);
    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* 8BIT_COMP (6) */
    jit_patch_rel32(b, j_not_pixel, b->pos);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_8BIT_COMP);
    uint32_t j_not_8comp = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_ri32(b, JREG_R10, 1U);
    jb_shl_r32_cl(b, JREG_R10);
    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, bus_fill_b), 0U);
    uint32_t j_8c_bus = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_8c_bus, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, (int32_t)offsetof(PhotonAsq, addr_gen_ctrl));
    jit_shr_ri32(b, JREG_RCX, 22U);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_shl_ri32(b, JREG_RCX, 3U);
    jb_shr_r32_cl(b, JREG_RAX);
    vex_kmovb_kr(b, JK_1, JREG_RAX);
    evex_vpmovm2d_rk(b, JYMM_16, JK_1);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* FILL_EXPAND (13), FILL_MASK (14), FILL_INVERSE (15) (all !folded) */
    jit_patch_rel32(b, j_not_8comp, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_FILL_EXPAND);
    uint32_t j_not_fexp = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_R10, UINT32_C(0xFFFFFFFF));
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vpbroadcastd_rkz(b, JYMM_16, JK_0, false, JREG_RCX);
    evex_vmovdqa32_rm(b, JYMM_17, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_a_planes));
    evex_vpternlogd_rrm(b, JYMM_16, JYMM_17, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_b_planes), 0xCAU);
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_not_fexp, b->pos);
    jit_mov_rr32(b, JREG_R10, JREG_RCX);
    jit_cmp_ri32(b, JREG_R9, (int32_t)FT_ADDR_MODE_FILL_INVERSE);
    uint32_t j_fmask = jit_jcc_rel32_ph(b, JCC_NE);
    jit_not_r32(b, JREG_R10);
    jit_patch_rel32(b, j_fmask, b->pos);
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 0U);
    j_src_nonzero[n_src_nonzero++] = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, fill_a_planes));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);

    /* src_sel != 0 (either 3 = src_fifo[idx] or 1 = zeros) */
    for (uint32_t i = 0U; i < n_src_nonzero; i++) {
        jit_patch_rel32(b, j_src_nonzero[i], b->pos);
    }
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, src_sel), 3U);
    uint32_t j_src_zero = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 5U);
    jit_and_ri32(b, JREG_RAX, 7);
    jit_movzx_rm8(b, JREG_RCX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.src_rd_ptr));
    jit_and_ri32(b, JREG_RCX, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RAX, JREG_RCX);
    jit_shl_ri32(b, JREG_RAX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_16, JREG_R12, JREG_RAX, 0U, (int32_t)offsetof(PhotonBoard, dp.src_fifo));
    j_src_ready[n_src_ready++] = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_src_zero, b->pos);
    evex_vpxord_rrr(b, JYMM_16, JYMM_16, JYMM_16);

    /* Phase 3: ALU + Masked/Overwrite VRAM store + Dirty + Telemetry + Optional Post-Pop */
    for (uint32_t i = 0U; i < n_src_ready; i++) {
        jit_patch_rel32(b, j_src_ready[i], b->pos);
    }
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_pix_mask_zero = jit_jcc_rel32_ph(b, JCC_E);

    /* r9 = pb->vram + (word_idx << 5) */
    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_R9, JREG_RAX);

    /* Evaluate 3-arg alu8 via 2 KiB 256-entry vpternlogd RX stub table (skip if SETA 0x55!) */
    jit_movzx_rm8(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, alu8));
    jit_cmp_ri32(b, JREG_RAX, 0x55);
    uint32_t j_alu_seta = jit_jcc_rel32_ph(b, JCC_E);

    /* ymm18 = dst_operand (vram_word or dst_fifo[dst_idx]) */
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, dst_sel), 0U);
    uint32_t j_dst_fifo = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_rm(b, JYMM_18, JREG_R9, 0);
    uint32_t j_dst_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dst_fifo, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 5U);
    jit_and_ri32(b, JREG_RCX, 7);
    jit_movzx_rm8(b, JREG_R11, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_rd_ptr));
    jit_and_ri32(b, JREG_R11, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_R11);
    jit_shl_ri32(b, JREG_RCX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_18, JREG_R12, JREG_RCX, 0U, (int32_t)offsetof(PhotonBoard, dp.dst_fifo));
    jit_patch_rel32(b, j_dst_done, b->pos);

    /* ymm19 = msk_operand (mask_fifo[msk_idx] or expanded ext_mask_reg) */
    jit_cmp_mi8(b, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, mask_sel), 0U);
    uint32_t j_msk_fifo = jit_jcc_rel32_ph(b, JCC_NE);
    vex_kmovb_km(b, JK_1, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.ext_mask_reg));
    evex_vpmovm2d_rk(b, JYMM_19, JK_1);
    uint32_t j_msk_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_msk_fifo, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 5U);
    jit_and_ri32(b, JREG_RCX, 7);
    jit_movzx_rm8(b, JREG_R11, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.mask_rd_ptr));
    jit_and_ri32(b, JREG_R11, 7);
    jit_test_mi32(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.draw_ctrl), FT_DP_DRAW_RAM_MODE);
    jb_cmov_rr32(b, JCC_E, JREG_RCX, JREG_R11);
    jit_shl_ri32(b, JREG_RCX, 5U);
    evex_vmovdqa32_rm_sib(b, JYMM_19, JREG_R12, JREG_RCX, 0U, (int32_t)offsetof(PhotonBoard, dp.mask_fifo));
    jit_patch_rel32(b, j_msk_done, b->pos);

    /* Call 8-byte stub at stub_ternlog_tbl[alu8 * 8]: vpternlogd ymm16, ymm18, ymm19, perm(alu8); ret */
    jit_mov_ri64(b, JREG_R11, (uint64_t)(uintptr_t)(jit->arena_base + off_ternlog_tbl));
    jit_lea_sib64(b, JREG_R11, JREG_R11, JREG_RAX, 3U, 0);
    jit_call_r(b, JREG_R11);

    jit_patch_rel32(b, j_alu_seta, b->pos);

    /* Store ymm16 to [r9]: direct store if overwrite_all, else fused 1-insn vpternlogd 0xCA RMW! */
    jit_movzx_rm8(b, JREG_RAX, JREG_R8, (int32_t)offsetof(FtDpCachedCtx, plane_ena));
    jit_cmp_ri32(b, JREG_R10, -1);
    uint32_t j_rmw0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_ri32(b, JREG_RAX, 0xFF);
    uint32_t j_rmw1 = jit_jcc_rel32_ph(b, JCC_NE);
    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_16);
    uint32_t j_store_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_rmw0, b->pos);
    jit_patch_rel32(b, j_rmw1, b->pos);
    vex_kmovb_kr(b, JK_2, JREG_RAX);
    evex_vpbroadcastd_rkz(b, JYMM_17, JK_2, true, JREG_R10);
    evex_vpternlogd_rrm(b, JYMM_17, JYMM_16, JREG_R9, 0, 0xCAU);
    evex_vmovdqa32_mr(b, JREG_R9, 0, JYMM_17);

    jit_patch_rel32(b, j_store_done, b->pos);

    /* Mark dirty page: vram_page = word_idx >> 7 (FT_PAGE_OFF_VRAM == 0) */
    jit_shr_ri32(b, JREG_RDI, 7U);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_shr_ri32(b, JREG_RDI, 6U);
    jit_mov_ri32(b, JREG_R11, 1U);
    jb_shl_r64_cl(b, JREG_R11);
    jb_or_mr64_sib(b, JREG_R12, JREG_RDI, 3U, (int32_t)offsetof(PhotonBoard, bulk_dirty), JREG_R11);
    jb_add_mi64_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_writes), 1);
    jb_mov_mi8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, vram_dirty), 1U);
    jb_add_mi32_imm8(b, JREG_R13, (int32_t)offsetof(FrameThrowerCard, dirty_seq), 1);

    jit_patch_rel32(b, j_pix_mask_zero, b->pos);

    /* Idle-poll clear if intr_level == 0 */
    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
    uint32_t j_no_ip = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jit_patch_rel32(b, j_no_ip, b->pos);

    /* Optional post-write pop_sd/pop_msk -> tail-jump to stub_avx512_pop_pix_buf! */
    jit_test_ri32(b, JREG_RDX, 0x0CU);
    uint32_t j_ret_ok = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_shr_ri32(b, JREG_RAX, 3U);
    jit_and_ri32(b, JREG_RAX, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_shr_ri32(b, JREG_RCX, 1U);
    jit_and_ri32(b, JREG_RCX, 2);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_or_ri32(b, JREG_RAX, 4); /* require_row_open */
    jit_shl_ri32(b, JREG_RSI, 8U);
    jit_or_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RDX, 0x0F);
    jit_shl_ri32(b, JREG_RDX, 16U);
    jit_or_rr32(b, JREG_RAX, JREG_RDX);
    uint32_t j_tail_pop = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_tail_pop, off_pop_pix_buf);

    jit_patch_rel32(b, j_ret_ok, b->pos);
    jit_ret(b);

    /* Cold C fallback for folded / src_sel==2 / invalid ctx / exotic modes */
    for (uint32_t i = 0U; i < n_slow; i++) {
        jit_patch_rel32(b, slow_jumps[i], b->pos);
    }
    jit_sub_ri64(b, JREG_RSP, 56);
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDX);
    jit_mov_mr32(b, JREG_RSP, 40, JREG_RSI);
    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_mov_rr64(b, JREG_RDX, JREG_R12);
    jit_mov_rr64(b, JREG_RCX, JREG_R13);
#else
    jit_mov_rr32(b, JREG_R9, JREG_RSI);
    jit_mov_rr32(b, JREG_R8, JREG_RDX);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_mov_rr64(b, JREG_RSI, JREG_R12);
    jit_mov_rr64(b, JREG_RDI, JREG_R13);
#endif
    jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_write);
    jit_add_ri64(b, JREG_RSP, 56);
    jit_ret(b);
    return off;
}

/* Emit Src or Mask 64->32 8-plane funnel shift + FIFO push helper inside cas_read_push stub.
 * IN: ymm16 = cur_planes, r11 = asq->cycle_count, r12 = pb. */
static void emit_avx512_funnel_fifo_push(IvoryJitBuf *b, bool has_vbmi2,
                                         int32_t off_ignore, int32_t off_saved,
                                         int32_t off_shift, int32_t off_fifo,
                                         int32_t off_push_cyc, int32_t off_push_valid,
                                         int32_t off_wr_ptr, int32_t off_count,
                                         int32_t off_last_push) {
    jit_cmp_mi8(b, JREG_R12, off_ignore, 0U);
    uint32_t j_no_ign = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_mr(b, JREG_R12, off_saved, JYMM_16);
    jb_mov_mi8(b, JREG_R12, off_ignore, 0U);
    jit_mov_mr64(b, JREG_R12, off_last_push, JREG_R11);
    uint32_t j_ign_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_no_ign, b->pos);
    evex_vmovdqa32_rm(b, JYMM_17, JREG_R12, off_saved); /* ymm17 = prev */
    evex_vmovdqa32_mr(b, JREG_R12, off_saved, JYMM_16); /* saved = cur */

    jit_mov_rm32(b, JREG_RAX, JREG_R12, off_shift);
    jit_and_ri32(b, JREG_RAX, 63);
    jit_test_ri32(b, JREG_RAX, 32U);
    uint32_t j_no_swap = jit_jcc_rel32_ph(b, JCC_E);
    evex_vmovdqa32_rr(b, JYMM_20, JYMM_16);
    evex_vmovdqa32_rr(b, JYMM_16, JYMM_17);
    evex_vmovdqa32_rr(b, JYMM_17, JYMM_20);
    jit_patch_rel32(b, j_no_swap, b->pos);

    if (has_vbmi2) {
        /* 1-instruction 64->32 8-plane funnel shift for all 64 shifts (0..63)! */
        evex_vpbroadcastd_rkz(b, JYMM_18, JK_0, false, JREG_RAX);
        evex_vpshldvd_rrr(b, JYMM_16, JYMM_17, JYMM_18);
    } else {
        jit_and_ri32(b, JREG_RAX, 31);
        jit_mov_ri32(b, JREG_RDX, 32U);
        jit_sub_rr32(b, JREG_RDX, JREG_RAX);
        evex_vpbroadcastd_rkz(b, JYMM_18, JK_0, false, JREG_RAX);
        evex_vpbroadcastd_rkz(b, JYMM_19, JK_0, false, JREG_RDX);
        evex_vpsllvd_rrr(b, JYMM_16, JYMM_16, JYMM_18);
        evex_vpsrlvd_rrr(b, JYMM_17, JYMM_17, JYMM_19);
        evex_vpord_rrr(b, JYMM_16, JYMM_16, JYMM_17);
    }

    jit_movzx_rm8(b, JREG_RAX, JREG_R12, off_wr_ptr);
    jit_and_ri32(b, JREG_RAX, 7);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shl_ri32(b, JREG_RDX, 5U);
    evex_vmovdqa32_mr_sib(b, JREG_R12, JREG_RDX, 0U, off_fifo, JYMM_16);
    jit_mov_mr64_sib(b, JREG_R12, JREG_RAX, 3U, off_push_cyc, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_ri32(b, JREG_RDX, 1U);
    jb_shl_r32_cl(b, JREG_RDX);
    jb_or_mr8(b, JREG_R12, off_push_valid, JREG_RDX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, 7);
    jb_mov_mr8(b, JREG_R12, off_wr_ptr, JREG_RAX);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, off_count);
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_DP_FIFO_DEPTH);
    uint32_t j_cnt_ok = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_RDX, 1);
    jb_mov_mr8(b, JREG_R12, off_count, JREG_RDX);
    jit_patch_rel32(b, j_cnt_ok, b->pos);
    jit_mov_mr64(b, JREG_R12, off_last_push, JREG_R11);

    jit_patch_rel32(b, j_ign_done, b->pos);
}

/* Emit AVX-512VL CAS-read FIFO push stub (sub == 1 Src, 2 Mask, 3 Dst).
 * IN: %eax=mem_addr, %ecx=sub(1..3), %edx=dp_addr_byte, %esi=u_dp_agen, %r12=pb, %r13=card, %rbx=asq */
static uint32_t emit_stub_avx512_cas_read_push(IvoryJitBuf *b, bool has_vbmi2) {
    jb_align16(b);
    uint32_t off = b->pos;

    /* Bail checks (MUST NOT modify eax, ecx, edx, esi!) */
    jit_cmp_mi8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram_is_planar), 0U);
    uint32_t j_slow0 = jit_jcc_rel32_ph(b, JCC_E);
    jb_cmp_mi64_zero(b, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    uint32_t j_slow1 = jit_jcc_rel32_ph(b, JCC_E);

    /* Compute word_idx = (mem_addr >> sh) & 0x3FFFF via mode shift nibble table 0x55551234 */
    jit_mov_rr32(b, JREG_R10, JREG_RCX); /* save sub */
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_shr_ri32(b, JREG_R8, 28U);
    jit_mov_ri32(b, JREG_R9, 0U);
    jit_cmp_ri32(b, JREG_R8, 8);
    uint32_t j_sh_zero = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_shl_ri32(b, JREG_RCX, 2U);
    jit_mov_ri32(b, JREG_R9, UINT32_C(0x55551234));
    jb_shr_r32_cl(b, JREG_R9);
    jit_and_ri32(b, JREG_R9, 7);
    jit_patch_rel32(b, j_sh_zero, b->pos);

    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jb_shr_r32_cl(b, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 0x0003FFFF);

    /* Load 8-plane VRAM word -> ymm16 and update dp->prev_read */
    jit_mov_rm64(b, JREG_R9, JREG_R12, (int32_t)offsetof(PhotonBoard, vram));
    jit_shl_ri64(b, JREG_RDI, 5U);
    jit_add_rr64(b, JREG_R9, JREG_RDI);
    evex_vmovdqa32_rm(b, JYMM_16, JREG_R9, 0);
    evex_vmovdqa32_mr(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.prev_read), JYMM_16);

    jit_mov_rm64(b, JREG_R11, JREG_RBX, (int32_t)offsetof(PhotonAsq, cycle_count));

    jit_cmp_ri32(b, JREG_R10, 3);
    uint32_t j_dst = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 2);
    uint32_t j_mask = jit_jcc_rel32_ph(b, JCC_E);

    /* sub == 1: Src FIFO push */
    emit_avx512_funnel_fifo_push(b, has_vbmi2,
                                 (int32_t)offsetof(PhotonBoard, dp.src_ignore_first),
                                 (int32_t)offsetof(PhotonBoard, dp.src_saved),
                                 (int32_t)offsetof(PhotonBoard, dp.src_shift),
                                 (int32_t)offsetof(PhotonBoard, dp.src_fifo),
                                 (int32_t)offsetof(PhotonBoard, dp.src_push_cyc),
                                 (int32_t)offsetof(PhotonBoard, dp.src_push_valid),
                                 (int32_t)offsetof(PhotonBoard, dp.src_wr_ptr),
                                 (int32_t)offsetof(PhotonBoard, dp.src_count),
                                 (int32_t)offsetof(PhotonBoard, dp.last_src_push_cycle));
    uint32_t j_fin0 = jit_jmp_rel32_ph(b);

    /* sub == 2: Mask FIFO push */
    jit_patch_rel32(b, j_mask, b->pos);
    emit_avx512_funnel_fifo_push(b, has_vbmi2,
                                 (int32_t)offsetof(PhotonBoard, dp.mask_ignore_first),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_saved),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_shift),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_fifo),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_push_cyc),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_push_valid),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_wr_ptr),
                                 (int32_t)offsetof(PhotonBoard, dp.mask_count),
                                 (int32_t)offsetof(PhotonBoard, dp.last_mask_push_cycle));
    uint32_t j_fin1 = jit_jmp_rel32_ph(b);

    /* sub == 3: Dst FIFO direct push */
    jit_patch_rel32(b, j_dst, b->pos);
    jit_movzx_rm8(b, JREG_RAX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_wr_ptr));
    jit_and_ri32(b, JREG_RAX, 7);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shl_ri32(b, JREG_RDX, 5U);
    evex_vmovdqa32_mr_sib(b, JREG_R12, JREG_RDX, 0U, (int32_t)offsetof(PhotonBoard, dp.dst_fifo), JYMM_16);
    jit_mov_mr64_sib(b, JREG_R12, JREG_RAX, 3U, (int32_t)offsetof(PhotonBoard, dp.dst_push_cyc), JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_ri32(b, JREG_RDX, 1U);
    jb_shl_r32_cl(b, JREG_RDX);
    jb_or_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_push_valid), JREG_RDX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, 7);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_wr_ptr), JREG_RAX);
    jit_movzx_rm8(b, JREG_RDX, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count));
    jit_cmp_ri32(b, JREG_RDX, (int32_t)FT_DP_FIFO_DEPTH);
    uint32_t j_dcnt = jit_jcc_rel32_ph(b, JCC_AE);
    jit_add_ri32(b, JREG_RDX, 1);
    jb_mov_mr8(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.dst_count), JREG_RDX);
    jit_patch_rel32(b, j_dcnt, b->pos);
    jit_mov_mr64(b, JREG_R12, (int32_t)offsetof(PhotonBoard, dp.last_dst_push_cycle), JREG_R11);

    jit_patch_rel32(b, j_fin0, b->pos);
    jit_patch_rel32(b, j_fin1, b->pos);
    jit_cmp_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, intr_level), 0);
    uint32_t j_no_ip = jit_jcc_rel32_ph(b, JCC_NE);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_had_write), 1U);
    jit_mov_mi32(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_hits), 0U);
    jb_mov_mi8(b, JREG_RBX, (int32_t)offsetof(PhotonAsq, idle_poll_miss), 0U);
    jit_patch_rel32(b, j_no_ip, b->pos);
    jit_ret(b);

    /* Cold C fallback if VRAM not planar / NULL */
    jit_patch_rel32(b, j_slow0, b->pos);
    jit_patch_rel32(b, j_slow1, b->pos);
    jit_sub_ri64(b, JREG_RSP, 56);
    jit_or_ri32(b, JREG_RCX, 0x20);
#if defined(_WIN32)
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDX);
    jit_mov_mr32(b, JREG_RSP, 40, JREG_RSI);
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_mov_rr32(b, JREG_R8, JREG_RCX);
    jit_mov_rr64(b, JREG_RDX, JREG_R12);
    jit_mov_rr64(b, JREG_RCX, JREG_R13);
#else
    jit_mov_rr32(b, JREG_R9, JREG_RSI);
    jit_mov_rr32(b, JREG_R8, JREG_RDX);
    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr64(b, JREG_RSI, JREG_R12);
    jit_mov_rr64(b, JREG_RDI, JREG_R13);
#endif
    jb_call_fn(b, (uintptr_t)ft_asq_jit_cas_read);
    jit_add_ri64(b, JREG_RSP, 56);
    jit_ret(b);
    return off;
}

static bool ft_asq_jit_probe_wx(void) {
    void *p = emu_os_jit_reserve(4096U);
    if (p == NULL) {
        return false;
    }
    if (!emu_os_jit_commit_rw(p, 4096U)) {
        emu_os_jit_release(p, 4096U);
        return false;
    }
    static const uint8_t k_probe[6] = { 0xB8U, 0x5AU, 0x00U, 0x00U, 0x00U, 0xC3U };
    memcpy(p, k_probe, sizeof(k_probe));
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

static bool ft_asq_jit_emit_stubs(FtAsqJit *jit) {
    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, FT_ASQ_JIT_SCRATCH_CAP);
    IvoryJitBuf *b = &buf;

    /* 1. enter_fn(FtAsqJitCtx *ctx, const void *entry_code) */
    uint32_t off_enter = b->pos;
    jit_push(b, JREG_RBX);
    jit_push(b, JREG_RBP);
    jit_push(b, JREG_R12);
    jit_push(b, JREG_R13);
    jit_push(b, JREG_R14);
    jit_push(b, JREG_R15);
#if defined(_WIN32)
    jit_push(b, JREG_RDI);
    jit_push(b, JREG_RSI);
#endif
    jit_sub_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_RBP, JREG_RCX);
    jit_mov_rr64(b, JREG_RAX, JREG_RDX);
#else
    jit_mov_rr64(b, JREG_RBP, JREG_RDI);
    jit_mov_rr64(b, JREG_RAX, JREG_RSI);
#endif
    jit_mov_rm64(b, JREG_R13, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, card));
    jit_mov_rm64(b, JREG_R12, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, pb));
    jit_lea_disp64(b, JREG_RBX, JREG_R12, (int32_t)offsetof(PhotonBoard, asq));
    jit_mov_rm32(b, JREG_R14, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, safe_cycles));
    jit_mov_ri32(b, JREG_R15, 0U);
    jit_jmp_r(b, JREG_RAX);

    /* 2. Shared exit_common (%eax = exit_reason, %ecx = exit_pc) */
    jb_align16(b);
    uint32_t off_exit_common = b->pos;
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, spent), JREG_R15);
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, exit_pc), JREG_RCX);
    jit_mov_mr32(b, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, exit_reason), JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_R15);
    jit_add_ri64(b, JREG_RSP, FT_JIT_FRAME_BYTES);
#if defined(_WIN32)
    jit_pop(b, JREG_RSI);
    jit_pop(b, JREG_RDI);
#endif
    jit_pop(b, JREG_R15);
    jit_pop(b, JREG_R14);
    jit_pop(b, JREG_R13);
    jit_pop(b, JREG_R12);
    jit_pop(b, JREG_RBP);
    jit_pop(b, JREG_RBX);
    jit_ret(b);

    /* 3. Shared dispatch (%ecx = target_pc & 0x7FFF) */
    jb_align16(b);
    uint32_t off_dispatch = b->pos;
    jit_test_rr32(b, JREG_R14, JREG_R14);
    uint32_t j_bud = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm64(b, JREG_R8, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, entry_tbl));
    jit_mov_rm32_sib(b, JREG_RAX, JREG_R8, JREG_RCX, 2U, 0);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)FT_ASQ_ENTRY_BAIL);
    uint32_t j_miss_or_bail = jit_jcc_rel32_ph(b, JCC_BE);
    jb_add_rm64(b, JREG_RAX, JREG_RBP, (int32_t)offsetof(FtAsqJitCtx, arena_base));
    jit_jmp_r(b, JREG_RAX);

    jit_patch_rel32(b, j_bud, b->pos);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BUDGET);
    uint32_t j_ex1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex1, off_exit_common);

    jit_patch_rel32(b, j_miss_or_bail, b->pos);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_is_bail = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_COMPILE_MISS);
    uint32_t j_ex2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex2, off_exit_common);

    jit_patch_rel32(b, j_is_bail, b->pos);
    jit_mov_ri32(b, JREG_RAX, FT_JIT_EXIT_BAIL);
    uint32_t j_ex3 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex3, off_exit_common);

    /* 4. step1_batch4_fn(card, fns[4]) -> uint32_t (4 = all ok, 0..3 = first board that bailed) */
    jb_align16(b);
    uint32_t off_step1_batch4 = b->pos;
    jit_push(b, JREG_RBX);
    jit_push(b, JREG_RBP);
    jit_push(b, JREG_R12);
    jit_push(b, JREG_R13);
    jit_push(b, JREG_R14);
    jit_push(b, JREG_R15);
#if defined(_WIN32)
    jit_push(b, JREG_RDI);
    jit_push(b, JREG_RSI);
#endif
    jit_sub_ri64(b, JREG_RSP, 8); /* 16-byte align before CALL; step1 sub rsp, 104 re-aligns after CALL */
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_R13, JREG_RCX);
    jit_mov_rr64(b, JREG_RBP, JREG_RDX);
#else
    jit_mov_rr64(b, JREG_R13, JREG_RDI);
    jit_mov_rr64(b, JREG_RBP, JREG_RSI);
#endif
    uint32_t j_bail_b[4];
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_mov_rm64(b, JREG_RAX, JREG_RBP, (int32_t)(bi * 8U));
        jit_test_rr64(b, JREG_RAX, JREG_RAX);
        uint32_t j_idle = jit_jcc_rel32_ph(b, JCC_E);
        jit_lea_disp64(b, JREG_R12, JREG_R13,
                       (int32_t)(offsetof(FrameThrowerCard, boards) + bi * sizeof(PhotonBoard)));
        jit_lea_disp64(b, JREG_RBX, JREG_R12, (int32_t)offsetof(PhotonBoard, asq));
        jit_call_r(b, JREG_RAX);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        j_bail_b[bi] = jit_jcc_rel32_ph(b, JCC_E);
        jit_patch_rel32(b, j_idle, b->pos);
    }
    jit_mov_ri32(b, JREG_RAX, 4U);
    uint32_t j_b4_done = jit_jmp_rel32_ph(b);

    uint32_t j_b4_bail_end[4];
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_patch_rel32(b, j_bail_b[bi], b->pos);
        jit_mov_ri32(b, JREG_RAX, bi);
        j_b4_bail_end[bi] = jit_jmp_rel32_ph(b);
    }

    jit_patch_rel32(b, j_b4_done, b->pos);
    for (uint32_t bi = 0U; bi < 4U; bi++) {
        jit_patch_rel32(b, j_b4_bail_end[bi], b->pos);
    }
    jit_add_ri64(b, JREG_RSP, 8);
#if defined(_WIN32)
    jit_pop(b, JREG_RSI);
    jit_pop(b, JREG_RDI);
#endif
    jit_pop(b, JREG_R15);
    jit_pop(b, JREG_R14);
    jit_pop(b, JREG_R13);
    jit_pop(b, JREG_R12);
    jit_pop(b, JREG_RBP);
    jit_pop(b, JREG_RBX);
    jit_ret(b);

    /* 5. Pure-GPR P3 Send / Recv & Pixel Multiplier stubs (used by BOTH baseline & AVX-512VL JIT) */
    uint32_t off_p3_send  = emit_stub_p3_send_byte(b);
    uint32_t off_p3_recv  = emit_stub_p3_recv_byte(b);
    uint32_t off_pix_mult = emit_stub_pix_mult_advance(b);

    /* 6. Runtime-gated AVX-512VL 2 KiB vpternlogd stub table + DP CAS-write/read/pop stubs */
    uint32_t off_ternlog_tbl        = 0U;
    uint32_t off_avx512_pop_pix_buf = 0U;
    uint32_t off_avx512_cas_write   = 0U;
    uint32_t off_avx512_cas_read    = 0U;

    if (jit->has_avx512vl) {
        jb_align64(b);
        off_ternlog_tbl = b->pos;
        for (uint32_t alu8 = 0U; alu8 < 256U; alu8++) {
            uint32_t e_start = b->pos;
            uint8_t  imm     = ft_jit_alu8_to_ternlog_imm((uint8_t)alu8);
            evex_vpternlogd_rrr(b, JYMM_16, JYMM_18, JYMM_19, imm);
            jit_ret(b);
            while (b->pos - e_start < 8U) {
                jit_nop(b);
            }
            if (b->pos - e_start != 8U) {
                b->oom = true;
            }
        }
        off_avx512_pop_pix_buf = emit_stub_avx512_pop_pix_buf(b);
        off_avx512_cas_write   = emit_stub_avx512_cas_write(b, jit,
                                                            off_ternlog_tbl,
                                                            off_avx512_pop_pix_buf);
        off_avx512_cas_read    = emit_stub_avx512_cas_read_push(b, jit->has_avx512vbmi2);
    }

    if (b->oom || b->pos > FT_ASQ_JIT_STUB_BYTES) {
        return false;
    }

    if (jit->arena_committed < FT_ASQ_JIT_STUB_BYTES) {
        if (!emu_os_jit_commit_rw(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
            return false;
        }
        jit->arena_committed = FT_ASQ_JIT_STUB_BYTES;
    } else if (!emu_os_jit_protect_rw(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
        return false;
    }

    memcpy(jit->arena_base, jit->scratch, b->pos);
    if (FT_ASQ_JIT_STUB_BYTES > b->pos) {
        memset(jit->arena_base + b->pos, 0xCCU, FT_ASQ_JIT_STUB_BYTES - b->pos);
    }
    if (!emu_os_jit_protect_rx(jit->arena_base, FT_ASQ_JIT_STUB_BYTES)) {
        return false;
    }

    void *p_enter = (void *)(jit->arena_base + off_enter);
    void *p_b4    = (void *)(jit->arena_base + off_step1_batch4);
    memcpy(&jit->enter_fn, &p_enter, sizeof(jit->enter_fn));
    memcpy(&jit->step1_batch4_fn, &p_b4, sizeof(jit->step1_batch4_fn));
    jit->stub_exit_common_off         = off_exit_common;
    jit->stub_dispatch_off            = off_dispatch;
    jit->stub_p3_send_off             = off_p3_send;
    jit->stub_p3_recv_off             = off_p3_recv;
    jit->stub_pix_mult_off            = off_pix_mult;
    jit->stub_ternlog_tbl_off         = off_ternlog_tbl;
    jit->stub_avx512_pop_pix_buf_off  = off_avx512_pop_pix_buf;
    jit->stub_avx512_cas_write_off    = off_avx512_cas_write;
    jit->stub_avx512_cas_read_push_off = off_avx512_cas_read;
    return true;
}

static void ft_asq_jit_flush_code(FtAsqJit *jit) {
    if (jit == NULL) {
        return;
    }
    if (jit->arena_used > FT_ASQ_JIT_STUB_BYTES && jit->arena_base != NULL) {
        uint32_t span = jit->arena_used - FT_ASQ_JIT_STUB_BYTES;
        (void)emu_os_jit_protect_rw(jit->arena_base + FT_ASQ_JIT_STUB_BYTES, span);
    }
    jit->arena_used     = FT_ASQ_JIT_STUB_BYTES;
    jit->chunk_base_off = 0U;
    jit->chunk_end_off  = 0U;
    jit->chunk_cursor   = 0U;
    for (uint32_t g = 0U; g < FT_NUM_PHOTONS; g++) {
        if (jit->groups[g].entry_off != NULL) {
            memset(jit->groups[g].entry_off, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
        }
        if (jit->groups[g].step1_off != NULL) {
            memset(jit->groups[g].step1_off, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
        }
    }
    jit->arena_resets++;
}

uint32_t ft_asq_jit_publish_code(FtAsqJit *jit, const uint8_t *code, uint32_t code_len) {
    if (jit == NULL || !jit->wx_ok || code == NULL || code_len == 0U ||
        code_len > FT_ASQ_JIT_SCRATCH_CAP) {
        return 0U;
    }
    uint32_t aligned = (code_len + (FT_ASQ_JIT_CODE_ALIGN - 1U)) & ~(FT_ASQ_JIT_CODE_ALIGN - 1U);
    if (aligned > (jit->arena_cap - FT_ASQ_JIT_STUB_BYTES)) {
        return 0U;
    }

    uint32_t chunk_off = 0U;
    uint32_t chunk_sz  = 0U;
    uint32_t off       = 0U;
    bool     new_chunk = false;

    if (jit->chunk_end_off > jit->chunk_base_off &&
        jit->chunk_cursor + aligned <= jit->chunk_end_off) {
        chunk_off = jit->chunk_base_off;
        chunk_sz  = jit->chunk_end_off - jit->chunk_base_off;
        off       = jit->chunk_cursor;
        if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
            return 0U;
        }
    } else {
        new_chunk = true;
        chunk_sz  = (aligned <= FT_ASQ_JIT_CHUNK_SIZE)
                        ? FT_ASQ_JIT_CHUNK_SIZE
                        : ((aligned + (FT_ASQ_JIT_CHUNK_SIZE - 1U)) & ~(FT_ASQ_JIT_CHUNK_SIZE - 1U));
        if (jit->arena_used + chunk_sz > jit->arena_cap) {
            ft_asq_jit_flush_code(jit);
        }
        chunk_off = jit->arena_used;
        off       = chunk_off;
        if (chunk_off + chunk_sz > jit->arena_committed) {
            uint32_t c_start = (chunk_off > jit->arena_committed) ? jit->arena_committed : chunk_off;
            uint32_t c_len   = (chunk_off + chunk_sz) - c_start;
            if (!emu_os_jit_commit_rw(jit->arena_base + c_start, c_len)) {
                return 0U;
            }
            jit->arena_committed = chunk_off + chunk_sz;
            if (chunk_off < c_start) {
                if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, c_start - chunk_off)) {
                    return 0U;
                }
            }
        } else if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
            return 0U;
        }
    }

    uint8_t *chunk_ptr = jit->arena_base + chunk_off;
    uint8_t *dst       = jit->arena_base + off;
    memcpy(dst, code, code_len);
    if (new_chunk) {
        if (chunk_sz > code_len) {
            memset(dst + code_len, 0xCCU, chunk_sz - code_len);
        }
    } else if (aligned > code_len) {
        memset(dst + code_len, 0xCCU, aligned - code_len);
    }

    if (!emu_os_jit_protect_rx(chunk_ptr, chunk_sz)) {
        return 0U;
    }

    if (new_chunk) {
        jit->chunk_base_off = chunk_off;
        jit->chunk_end_off  = chunk_off + chunk_sz;
        jit->chunk_cursor   = off + aligned;
        jit->arena_used     = chunk_off + chunk_sz;
    } else {
        jit->chunk_cursor = off + aligned;
    }
    return off;
}

FtAsqJit *ft_asq_jit_create(void) {
    bool jit_allowed   = false;
    bool host_vl       = false;
    bool host_vbmi2    = false;
    bool use_vl        = false;
    bool use_vbmi2     = false;
    ft_asq_jit_probe_caps(&jit_allowed, &host_vl, &host_vbmi2, &use_vl, &use_vbmi2);
    if (!jit_allowed) {
        return NULL;
    }
    if (!ft_asq_jit_probe_wx()) {
        return NULL;
    }
    uint8_t *arena = (uint8_t *)emu_os_jit_reserve(FT_ASQ_JIT_ARENA_SIZE);
    if (arena == NULL) {
        return NULL;
    }
    FtAsqJit *jit = (FtAsqJit *)emu_aligned_alloc(64U, sizeof(FtAsqJit));
    if (jit == NULL) {
        emu_os_jit_release(arena, FT_ASQ_JIT_ARENA_SIZE);
        return NULL;
    }
    jit->arena_base       = arena;
    jit->arena_cap        = FT_ASQ_JIT_ARENA_SIZE;
    jit->arena_used       = FT_ASQ_JIT_STUB_BYTES;
    jit->wx_ok            = true;
    jit->host_avx512vl    = host_vl;
    jit->host_avx512vbmi2 = host_vbmi2;
    jit->has_avx512vl     = use_vl;
    jit->has_avx512vbmi2  = use_vbmi2;

    if (!ft_asq_jit_emit_stubs(jit)) {
        ft_asq_jit_destroy(jit);
        return NULL;
    }
    return jit;
}

void ft_asq_jit_set_avx512_mode(FrameThrowerCard *card, bool enable_avx512) {
    if (card == NULL || card->jit_disabled) {
        return;
    }
    if (card->asq_jit == NULL) {
        card->asq_jit = ft_asq_jit_create();
        if (card->asq_jit == NULL) {
            return;
        }
    }
    FtAsqJit *jit      = card->asq_jit;
    bool      want_vl  = enable_avx512 && jit->host_avx512vl;
    bool      want_v2  = enable_avx512 && jit->host_avx512vbmi2;
    if (jit->has_avx512vl != want_vl || jit->has_avx512vbmi2 != want_v2) {
        jit->has_avx512vl    = want_vl;
        jit->has_avx512vbmi2 = want_v2;
        (void)ft_asq_jit_emit_stubs(jit);
        ft_asq_jit_flush_code(jit);
    }
}

void ft_asq_jit_get_caps(const FrameThrowerCard *card,
                         bool *out_avx512vl, bool *out_avx512vbmi2) {
    if (out_avx512vl != NULL) {
        *out_avx512vl = (card != NULL && card->asq_jit != NULL)
                            ? card->asq_jit->has_avx512vl : false;
    }
    if (out_avx512vbmi2 != NULL) {
        *out_avx512vbmi2 = (card != NULL && card->asq_jit != NULL)
                               ? card->asq_jit->has_avx512vbmi2 : false;
    }
}

void ft_asq_jit_destroy(FtAsqJit *jit) {
    if (jit == NULL) {
        return;
    }
    for (uint32_t g = 0U; g < FT_NUM_PHOTONS; g++) {
        free(jit->groups[g].entry_off);
        free(jit->groups[g].step1_off);
        jit->groups[g].entry_off = NULL;
        jit->groups[g].step1_off = NULL;
    }
    if (jit->arena_base != NULL) {
        emu_os_jit_release(jit->arena_base, jit->arena_cap);
        jit->arena_base = NULL;
    }
    emu_aligned_free(jit);
}

void ft_asq_jit_invalidate_all(FrameThrowerCard *card) {
    if (card == NULL || card->asq_jit == NULL) {
        return;
    }
    FtAsqJit *jit = card->asq_jit;
    ft_asq_jit_flush_code(jit);
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        jit->seen_ucode_gen[b] = 0U;
    }
}

static bool ft_asq_jit_ensure_group_tables(FtAsqJit *jit, uint32_t g) {
    if (g >= FT_NUM_PHOTONS) {
        return false;
    }
    if (jit->groups[g].entry_off == NULL) {
        jit->groups[g].entry_off = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        if (jit->groups[g].entry_off == NULL) {
            return false;
        }
    }
    if (jit->groups[g].step1_off == NULL) {
        jit->groups[g].step1_off = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        if (jit->groups[g].step1_off == NULL) {
            return false;
        }
    }
    return true;
}

bool ft_asq_jit_sync_ucode(FrameThrowerCard *card) {
    if (card == NULL || card->jit_disabled) {
        return false;
    }
    if (card->asq_jit == NULL) {
        card->asq_jit = ft_asq_jit_create();
        if (card->asq_jit == NULL) {
            card->jit_disabled = true;
            return false;
        }
    }
    FtAsqJit *jit     = card->asq_jit;
    uint32_t  n_b     = card->num_photons;
    bool      changed = false;
    for (uint32_t b = 0U; b < n_b; b++) {
        uint32_t g = card->boards[b].ucode_gen;
        if (g == 0U) {
            g = 1U;
            card->boards[b].ucode_gen = 1U;
        }
        if (jit->seen_ucode_gen[b] != g) {
            jit->seen_ucode_gen[b] = g;
            changed = true;
        }
    }
    if (!changed && jit->num_groups > 0U) {
        return jit->all_ucode_identical;
    }

    ft_asq_jit_flush_code(jit);

    uint32_t rep_board[FT_NUM_PHOTONS];
    uint32_t ng = 0U;
    for (uint32_t b = 0U; b < n_b; b++) {
        const PhotonBoard *pb    = &card->boards[b];
        uint32_t           found = UINT32_MAX;
        for (uint32_t g = 0U; g < ng; g++) {
            const PhotonBoard *rb = &card->boards[rep_board[g]];
            if (pb->ucode_bank0 != NULL && rb->ucode_bank0 != NULL &&
                pb->ucode_bank1 != NULL && rb->ucode_bank1 != NULL &&
                memcmp(pb->ucode_bank0, rb->ucode_bank0,
                       (size_t)FT_UCODE_WORDS * sizeof(uint32_t)) == 0 &&
                memcmp(pb->ucode_bank1, rb->ucode_bank1,
                       (size_t)FT_UCODE_WORDS * sizeof(uint32_t)) == 0) {
                found = g;
                break;
            }
        }
        if (found == UINT32_MAX) {
            found = ng++;
            rep_board[found] = b;
            (void)ft_asq_jit_ensure_group_tables(jit, found);
        }
        jit->board_group[b] = (uint8_t)found;
    }
    jit->num_groups          = ng;
    jit->all_ucode_identical = (ng == 1U);
    return jit->all_ucode_identical;
}

void ft_asq_jit_get_stats(const FrameThrowerCard *card,
                          uint64_t *out_jit_cycles,
                          uint32_t *out_blocks_compiled) {
    if (out_jit_cycles != NULL) {
        *out_jit_cycles = (card != NULL && card->asq_jit != NULL)
                              ? card->asq_jit->jit_cycles : 0U;
    }
    if (out_blocks_compiled != NULL) {
        *out_blocks_compiled = (card != NULL && card->asq_jit != NULL)
                                   ? card->asq_jit->blocks_compiled : 0U;
    }
}


#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */
