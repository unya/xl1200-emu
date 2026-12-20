/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_lle_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_FT_ASQ_LLE_INTERNAL_H
#define IVORY_FT_ASQ_LLE_INTERNAL_H

#include "ft_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* Compile-time verification of every ABI struct offset used by ft_asq_arm64.S */
_Static_assert(offsetof(PhotonAsq, ca)              == FT_ASQ_OFF_CA,              "FT_ASQ_OFF_CA");
_Static_assert(offsetof(PhotonAsq, next_ca)         == FT_ASQ_OFF_NEXT_CA,         "FT_ASQ_OFF_NEXT_CA");
_Static_assert(offsetof(PhotonAsq, intr_level)      == FT_ASQ_OFF_INTR_LEVEL,      "FT_ASQ_OFF_INTR_LEVEL");
_Static_assert(offsetof(PhotonAsq, stack)           == FT_ASQ_OFF_STACK,           "FT_ASQ_OFF_STACK");
_Static_assert(offsetof(PhotonAsq, sp)              == FT_ASQ_OFF_SP,              "FT_ASQ_OFF_SP");
_Static_assert(offsetof(PhotonAsq, ssr)             == FT_ASQ_OFF_SSR,             "FT_ASQ_OFF_SSR");
_Static_assert(offsetof(PhotonAsq, tim)             == FT_ASQ_OFF_TIM,             "FT_ASQ_OFF_TIM");
_Static_assert(offsetof(PhotonAsq, neut_next)       == FT_ASQ_OFF_NEUT_NEXT,       "FT_ASQ_OFF_NEUT_NEXT");
_Static_assert(offsetof(PhotonAsq, delay_slot)      == FT_ASQ_OFF_DELAY_SLOT,      "FT_ASQ_OFF_DELAY_SLOT");
_Static_assert(offsetof(PhotonAsq, ext_pending)     == FT_ASQ_OFF_EXT_PENDING,     "FT_ASQ_OFF_EXT_PENDING");
_Static_assert(offsetof(PhotonAsq, in_abort)        == FT_ASQ_OFF_IN_ABORT,        "FT_ASQ_OFF_IN_ABORT");
_Static_assert(offsetof(PhotonAsq, no_preempt_run)  == FT_ASQ_OFF_NO_PREEMPT_RUN,  "FT_ASQ_OFF_NO_PREEMPT_RUN");
_Static_assert(offsetof(PhotonAsq, idle_parked)     == FT_ASQ_OFF_IDLE_PARKED,     "FT_ASQ_OFF_IDLE_PARKED");
_Static_assert(offsetof(PhotonAsq, p3_stalled)      == FT_ASQ_OFF_P3_STALLED,      "FT_ASQ_OFF_P3_STALLED");
_Static_assert(offsetof(PhotonAsq, rfi0_guard)      == FT_ASQ_OFF_RFI0_GUARD,      "FT_ASQ_OFF_RFI0_GUARD");
_Static_assert(offsetof(PhotonAsq, r)               == FT_ASQ_OFF_R,               "FT_ASQ_OFF_R");
_Static_assert(offsetof(PhotonAsq, bank_sel)        == FT_ASQ_OFF_BANK_SEL,        "FT_ASQ_OFF_BANK_SEL");
_Static_assert(offsetof(PhotonAsq, psr)             == FT_ASQ_OFF_PSR,             "FT_ASQ_OFF_PSR");
_Static_assert(offsetof(PhotonAsq, adr)             == FT_ASQ_OFF_ADR,             "FT_ASQ_OFF_ADR");
_Static_assert(offsetof(PhotonAsq, mul_state)       == FT_ASQ_OFF_MUL_STATE,       "FT_ASQ_OFF_MUL_STATE");
_Static_assert(offsetof(PhotonAsq, div_state)       == FT_ASQ_OFF_DIV_STATE,       "FT_ASQ_OFF_DIV_STATE");
_Static_assert(offsetof(PhotonAsq, read_pipe_count) == FT_ASQ_OFF_READ_PIPE_COUNT, "FT_ASQ_OFF_READ_PIPE_COUNT");
_Static_assert(offsetof(PhotonAsq, ad_pipe[0].valid)== FT_ASQ_OFF_AD_PIPE0_VALID,  "FT_ASQ_OFF_AD_PIPE0_VALID");
_Static_assert(offsetof(PhotonAsq, ad_pipe[1].valid)== FT_ASQ_OFF_AD_PIPE1_VALID,  "FT_ASQ_OFF_AD_PIPE1_VALID");
_Static_assert(offsetof(PhotonAsq, sync_counter)    == FT_ASQ_OFF_SYNC_COUNTER,    "FT_ASQ_OFF_SYNC_COUNTER");
_Static_assert(offsetof(PhotonAsq, sync_countdown)  == FT_ASQ_OFF_SYNC_COUNTDOWN,  "FT_ASQ_OFF_SYNC_COUNTDOWN");
_Static_assert(offsetof(PhotonAsq, ad_reg)          == FT_ASQ_OFF_AD_REG,          "FT_ASQ_OFF_AD_REG");
_Static_assert(offsetof(PhotonAsq, cycle_count)     == FT_ASQ_OFF_CYCLE_COUNT,     "FT_ASQ_OFF_CYCLE_COUNT");
_Static_assert(offsetof(PhotonBoard, main_control)  == FT_PB_OFF_MAIN_CONTROL,     "FT_PB_OFF_MAIN_CONTROL");
_Static_assert(sizeof(FtMicroOp)                    == FT_UOP_SIZE,                "FT_UOP_SIZE");
_Static_assert(offsetof(FtMicroOp, bank0)           == FT_UOP_OFF_BANK0,           "FT_UOP_OFF_BANK0");
_Static_assert(offsetof(FtMicroOp, bank1)           == FT_UOP_OFF_BANK1,           "FT_UOP_OFF_BANK1");
_Static_assert(offsetof(FtMicroOp, kind)            == FT_UOP_OFF_KIND,            "FT_UOP_OFF_KIND");
_Static_assert(offsetof(FtMicroOp, psu_op)          == FT_UOP_OFF_PSU_OP,          "FT_UOP_OFF_PSU_OP");
_Static_assert(offsetof(FtMicroOp, ipu_op)          == FT_UOP_OFF_IPU_OP,          "FT_UOP_OFF_IPU_OP");
_Static_assert(offsetof(FtMicroOp, b1_flags)        == FT_UOP_OFF_B1_FLAGS,        "FT_UOP_OFF_B1_FLAGS");
_Static_assert(offsetof(FtMicroOp, valid)           == FT_UOP_OFF_VALID,           "FT_UOP_OFF_VALID");

/* ========================================================================== *
 * 1. Weitek XL-8136 / XL-8137 & PHOTON ASQ Bitfield Constants                *
 * ========================================================================== */

/* XL-8136 .ssr bitfields (Weitek XL-8236 Oct 1988 Fig 5) */
#define XL8136_SSR_B            (UINT32_C(1) << 2)
#define XL8136_SSR_BI           (UINT32_C(1) << 3)
#define XL8136_SSR_S            (UINT32_C(1) << 4)
#define XL8136_SSR_SI           (UINT32_C(1) << 5)
#define XL8136_SSR_BRKFLG       (UINT32_C(1) << 6)
#define XL8136_SSR_BRKENC       (UINT32_C(1) << 7)
#define XL8136_SSR_TIMFLG       (UINT32_C(1) << 9)
#define XL8136_SSR_TIMEN        (UINT32_C(1) << 10)
#define XL8136_SSR_SOVFLG       (UINT32_C(1) << 11)
#define XL8136_SSR_SOVEN        (UINT32_C(1) << 12)
#define XL8136_SSR_SUNFLG       (UINT32_C(1) << 13)
#define XL8136_SSR_SUNEN        (UINT32_C(1) << 14)
#define XL8136_SSR_TRPFLG       (UINT32_C(1) << 15)
#define XL8136_SSR_TRPEN        (UINT32_C(1) << 16)
#define XL8136_SSR_EXT4FLG      (UINT32_C(1) << 19)
#define XL8136_SSR_EXT4EN       (UINT32_C(1) << 20)
#define XL8136_SSR_EXT23EN      (UINT32_C(1) << 21)
#define XL8136_SSR_EXT2FLG      (UINT32_C(1) << 22)
#define XL8136_SSR_EXT1FLG      (UINT32_C(1) << 24)
#define XL8136_SSR_EXT1EN       (UINT32_C(1) << 25)
#define XL8136_SSR_MEN          (UINT32_C(1) << 26)
#define XL8136_SSR_TOS_SHIFT    27U
#define XL8136_SSR_TOS_MASK     UINT32_C(0xF8000000)
#define XL8136_SSR_RESET_VAL    UINT32_C(0xF8000030) /* tos=31 (empty), si=1, s=1 */

/* XL-8137 .psr bitfields (Weitek XL-8237 Oct 1988 Fig 7/8) */
#define XL8137_PSR_SAR_MASK     UINT32_C(0x0000001F) /* <4:0> */
#define XL8137_PSR_FLR_SHIFT    5U
#define XL8137_PSR_FLR_MASK     UINT32_C(0x000003E0) /* <9:5> */
#define XL8137_PSR_C            (UINT32_C(1) << 10)  /* <10> carry */
#define XL8137_PSR_Z            (UINT32_C(1) << 11)  /* <11> reg bank select */

/* PHOTON ASQ ADDR-GEN-CTRL bitfields (asq_mem_dp §9.6.2) */
#define ASQ_AGC_COUNT_MASK      UINT32_C(0x0000FFFF)
#define ASQ_AGC_COUNT_SIGN      UINT32_C(0x00008000)
#define ASQ_AGC_ADV_SHIFT       16U
#define ASQ_AGC_ADV_MASK        UINT32_C(0x00030000)
#define ASQ_AGC_DIFF_CTRL_ENA   (UINT32_C(1) << 18)
#define ASQ_AGC_X_BACKWARDS     (UINT32_C(1) << 19)
#define ASQ_AGC_AUTO_STOP_ENA   (UINT32_C(1) << 20)
#define ASQ_AGC_AUTO_STRIP_ENA  (UINT32_C(1) << 21)
#define ASQ_AGC_COMP_SHIFT      22U
#define ASQ_AGC_COMP_MASK       UINT32_C(0x00C00000)

/* PHOTON ASQ SYNC-CONTROL bitfields (sync §10) */
#define ASQ_SYNC_INTR_ON_MASK   UINT32_C(0x000003FF)
#define ASQ_SYNC_VERT_FLAG      (UINT32_C(1) << 10)
#define ASQ_SYNC_RESET          (UINT32_C(1) << 11)
#define ASQ_SYNC_TEST_ENA       (UINT32_C(1) << 12)

/* Iterative XL-8137 mul/div latency (CLK cycles; MDCLK = 2*CLK) */
#define XL8137_MUL_CYCLES       5U
#define XL8137_DIV_CYCLES       16U

/* Cooperative multi-board scheduler burst parameters */
#define FT_SCHED_BURST_CYCLES   64U
#define FT_P3_DEADLOCK_LIMIT    4096U



typedef struct FtIpuResult {
    uint32_t result;
    uint32_t ad_val;
    bool     ad_driven;
    bool     cond;
    bool     is_cop;
    bool     fpcn;
} FtIpuResult;

/* Cross-TU internal helpers */
void ft_xl8137_exec(const FrameThrowerCard *card, PhotonBoard *pb,
                           uint32_t op24, FtIpuResult *out);
void ft_asq_ad_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb);
void ft_asq_ad_queue_write(FrameThrowerCard *card, PhotonBoard *pb, uint8_t reg5, uint32_t val);
uint32_t ft_asq_ad_read_reg(const PhotonBoard *pb, uint8_t reg5);
uint32_t ft_asq_full_pc(const PhotonAsq *asq);
uint32_t ft_asq_pack_psr(const PhotonAsq *asq);
void ft_asq_read_pipe_enqueue(FrameThrowerCard *card, PhotonBoard *pb, uint32_t val, uint32_t latency, bool is_slow);
void ft_asq_recompute_pixel_mult(PhotonAsq *asq);
uint32_t ft_asq_reg_read(const PhotonAsq *asq, uint32_t r);
void ft_asq_reg_write(PhotonAsq *asq, uint32_t r, uint32_t val);
void ft_asq_step_sync_fast(FrameThrowerCard *card, PhotonBoard *pb);
void ft_asq_tick_sync_engine(FrameThrowerCard *card, PhotonBoard *pb);
void ft_asq_unpack_psr(PhotonAsq *asq, uint32_t val);
void ft_dp_advance_pixel_pipe(PhotonBoard *pb, uint8_t pipe_ctl);
void ft_dp_check_pop_timing(FrameThrowerCard *card, PhotonBoard *pb, bool pop_sd, bool pop_msk, uint8_t dp_addr_byte, uint32_t detail);
void ft_dp_execute_cas_write(FrameThrowerCard *card, PhotonBoard *pb, uint32_t addr, uint32_t bus_data, uint8_t sub_op, uint8_t dp_addr_byte, bool auto_strip_last);
void ft_dp_execute_pixel_path(FrameThrowerCard *card, PhotonBoard *pb, uint8_t pp7);
void ft_dp_execute_umem_dp(FrameThrowerCard *card, PhotonBoard *pb, uint8_t mem_dp, uint32_t mem_addr, uint8_t dp_addr_byte, uint32_t bus_data, bool u_dp_agen, bool auto_strip_last, bool *out_was_cas_rd, bool *out_was_cas_wr);
void ft_dp_pop_to_pix_buf(PhotonDpState *dp, bool pop_sd, bool pop_msk, uint8_t dp_addr_byte);
uint8_t ft_p3_recv_byte(FrameThrowerCard *card, uint32_t dst_slot);
bool ft_p3_rx_ready(const FrameThrowerCard *card, uint32_t slot);
void ft_p3_send_byte(FrameThrowerCard *card, uint32_t src_slot, uint8_t val);
bool ft_p3_tx_ready(const FrameThrowerCard *card, uint32_t src_slot);
int32_t ft_sext32(uint32_t v, unsigned bits);
uint32_t ft_xl8137_field_dep_mrg(uint32_t ra_val, uint32_t rb_val, uint32_t shf, uint32_t len_raw, bool merge);
uint32_t ft_xl8137_field_ext(uint32_t rb_val, uint32_t shf, uint32_t len_raw);
uint32_t ft_xl8137_pexch(uint32_t v, uint32_t p);

#endif /* IVORY_FT_ASQ_LLE_INTERNAL_H */
