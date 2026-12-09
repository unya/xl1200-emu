/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_lle.c — Symbolics FrameThrower (Photon Rev 2) 56-Bit ASQ LLE Engine
 *
 * Implements pure ISO C11, cycle-accurate execution of the Photon Rev 2
 * Accelerated Sequence/Queue (ASQ) subsystem:
 *   - Weitek XL-8136 Program Sequencing Unit (PSU): 2-stage fetch/execute
 *     pipeline, CA<14:0> + CA<31> (ASQ INTR LEVEL), 32-deep hardware call/loop
 *     stack with SOV/SUN flags, .ssr/.tim/.iea/.ifa/.brk/.ibr/.ila, exact
 *     delay-slot neutralization (ovneut/ovneuti/revneut), rfi0/rfi1, and
 *     equal-priority EXT1 (Sync) / EXT2 (Framegrabber) / EXT4 (Host Bus) IRQs.
 *   - Weitek XL-8137 Integer Processing Unit (IPU): R0..R31 + R28P..R31P
 *     bank-switched shadow regs, .psr/.adr/.am/.al/.flr/.sar, full arithmetic/
 *     logical/field/align/bmrg/pexch/prienc/mul/div ISA, and 4-way Photon FPCN
 *     coprocessor mux (uCBUS<20:19>).
 *   - Dual CA<31>-indexed 3-word Read FIFOs (+3 cyc fast / +4 cyc slow local).
 *   - PHOTON ASQ Companion ASIC: all 38 AD-bus registers with 1-cycle write
 *     pipeline, Sync/Blank Timing Engine, Difference Engine, Memory Address
 *     Generator (Auto-Stop / Auto-Strip), DP Address Generator (including RAS
 *     increment quirk), 5 double-buffered Framegrabber counters, Pixel Path
 *     Multiplier + exact /254 pix-mult-prod-fudged + Soft Matte to D-Bus.
 *   - 8x L1A3686 Drawing Processors (ASQ Processes 2-3): all 16 ASQ display
 *     memory modes including Strip Mode 5, 3-arg boolean ALU, 64->32 funnel
 *     barrel shifters + IGNORE-FIRST-PUSH, 3x 8-word RAM/FIFOs, 16-bit Draw
 *     Data & Increment, elastic Pixel Path Buffer FIFOs, COW VRAM dirty marks.
 *   - FtP3Fabric 8-bit interboard bus RX/TX FIFOs & lockstep multi-board
 *     cooperative scheduler, Phase 2 optional TMS34082 FPU stepping hooks,
 *     non-invasive hardware hazard auditing (--framethrower-strict), and
 *     side-effect-free 56-bit C disassembler (ft_asq_disasm_words).
 *
 * Pure ISO C11: ZERO OS/POSIX/Win32/SDL includes; ZERO writable .data/.bss.
 */

#include "ft_internal.h"

#include <stdio.h>
#include <stdlib.h>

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

/* ========================================================================== *
 * 2. Pure C11 Bit Manipulation, Register & Stack Helpers                     *
 * ========================================================================== */

static inline int32_t ft_sext32(uint32_t v, unsigned bits) {
    uint32_t shift = 32U - bits;
    return (int32_t)(v << shift) >> (int32_t)shift;
}

static inline uint32_t ft_asq_reg_read(const PhotonAsq *asq, uint32_t r) {
    r &= 31U;
    if (r >= 28U && asq->bank_sel) {
        return asq->rp[r - 28U];
    }
    return asq->r[r];
}

static inline void ft_asq_reg_write(PhotonAsq *asq, uint32_t r, uint32_t val) {
    r &= 31U;
    if (r >= 28U && asq->bank_sel) {
        asq->rp[r - 28U] = val;
    } else {
        asq->r[r] = val;
    }
}

static inline uint32_t ft_asq_pack_psr(const PhotonAsq *asq) {
    uint32_t p = asq->psr & ~(XL8137_PSR_SAR_MASK | XL8137_PSR_FLR_MASK | XL8137_PSR_Z);
    p |= (asq->sar & 31U);
    p |= ((asq->flr & 31U) << XL8137_PSR_FLR_SHIFT);
    if (asq->bank_sel) {
        p |= XL8137_PSR_Z;
    }
    return p;
}

static inline void ft_asq_unpack_psr(PhotonAsq *asq, uint32_t val) {
    asq->psr      = val;
    asq->sar      = val & 31U;
    asq->flr      = (val >> XL8137_PSR_FLR_SHIFT) & 31U;
    asq->bank_sel = (val & XL8137_PSR_Z) != 0U;
}

static inline uint32_t ft_asq_get_tos(const PhotonAsq *asq) {
    return (asq->ssr >> XL8136_SSR_TOS_SHIFT) & 31U;
}

static inline void ft_asq_set_tos(PhotonAsq *asq, uint32_t tos) {
    tos &= 31U;
    asq->ssr = (asq->ssr & ~XL8136_SSR_TOS_MASK) | (tos << XL8136_SSR_TOS_SHIFT);
    /* Maintain human-friendly stack_depth in asq->sp (tos==31 => empty => 0) */
    asq->sp = (tos + 1U) & 31U;
}

static inline void ft_asq_stack_push(FrameThrowerCard *card, PhotonBoard *pb,
                                     uint32_t pc, uint32_t val) {
    PhotonAsq *asq = &pb->asq;
    uint32_t   tos = (ft_asq_get_tos(asq) + 1U) & 31U;
    ft_asq_set_tos(asq, tos);
    asq->stack[tos] = val;
    /* Weitek XL-8236 p.9: SOV asserted when push reaches tos==29 (30 entries deep) */
    if (tos == 29U) {
        asq->ssr |= XL8136_SSR_SOVFLG;
        ft_record_hazard(card, pb->slot, pc, FT_HAZARD_CALL_STACK_OVERFLOW, tos);
    }
}

static inline uint32_t ft_asq_stack_pop(FrameThrowerCard *card, PhotonBoard *pb,
                                        uint32_t pc) {
    PhotonAsq *asq = &pb->asq;
    uint32_t   tos = ft_asq_get_tos(asq);
    uint32_t   val = asq->stack[tos];
    /* Weitek XL-8236 p.9: SUN when popping with tos in {0, 1, 31} (note tos==31 is empty) */
    if (tos == 31U) {
        asq->ssr |= XL8136_SSR_SUNFLG;
        ft_record_hazard(card, pb->slot, pc, FT_HAZARD_CALL_STACK_UNDERFLOW, tos);
    }
    ft_asq_set_tos(asq, (tos - 1U) & 31U);
    return val;
}

static inline uint32_t ft_asq_stack_peek(const PhotonAsq *asq) {
    return asq->stack[ft_asq_get_tos(asq)];
}

static inline uint32_t ft_asq_full_pc(const PhotonAsq *asq) {
    return ((asq->intr_level & 1U) << 31) | (asq->ca & 0x7FFFU);
}

/* ========================================================================== *
 * 3. Read FIFO (+3/+4 Cycle Latency) & AD-Bus 1-Cycle Write Pipeline         *
 * ========================================================================== */

static void ft_asq_read_fifo_push(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint8_t lvl, uint32_t val) {
    PhotonAsq  *asq = &pb->asq;
    FtReadFifo *f   = &asq->read_fifo[lvl & 1U];
    if (f->count >= FT_ASQ_READ_FIFO_CAP) {
        ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                         FT_HAZARD_READ_FIFO_OVERFLOW, (uint32_t)f->count);
        /* Overwrite oldest entry on hardware overflow */
        f->head = (uint8_t)((f->head + 1U) % FT_ASQ_READ_FIFO_CAP);
        f->count--;
    }
    f->data[f->tail] = val;
    f->tail          = (uint8_t)((f->tail + 1U) % FT_ASQ_READ_FIFO_CAP);
    f->count++;
}

static uint32_t ft_asq_read_fifo_pop(FrameThrowerCard *card, PhotonBoard *pb,
                                     uint8_t lvl) {
    PhotonAsq  *asq = &pb->asq;
    FtReadFifo *f   = &asq->read_fifo[lvl & 1U];
    if (f->count == 0U) {
        ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                         FT_HAZARD_READ_FIFO_UNDERFLOW, (uint32_t)lvl);
        return f->last_popped;
    }
    uint32_t val   = f->data[f->head];
    f->head        = (uint8_t)((f->head + 1U) % FT_ASQ_READ_FIFO_CAP);
    f->count--;
    f->last_popped = val;
    return val;
}

static void ft_asq_read_pipe_enqueue(FrameThrowerCard *card, PhotonBoard *pb,
                                     uint32_t val, uint32_t latency, bool is_slow) {
    PhotonAsq *asq = &pb->asq;
    uint64_t   rdy = asq->cycle_count + (uint64_t)latency;
    uint8_t    lvl = (uint8_t)(asq->intr_level & 1U);

    for (uint32_t i = 0U; i < FT_ASQ_READ_PIPE_SLOTS; i++) {
        if (!asq->read_pipe[i].valid) {
            asq->read_pipe[i].valid       = true;
            asq->read_pipe[i].ready_cycle = rdy;
            asq->read_pipe[i].value       = val;
            asq->read_pipe[i].intr_lvl    = lvl;
            asq->read_pipe[i].is_slow     = is_slow;
            asq->read_pipe_count++;
            return;
        }
    }
    /* Saturated pipeline: flush earliest slot into FIFO immediately */
    uint32_t oldest = 0U;
    for (uint32_t i = 1U; i < FT_ASQ_READ_PIPE_SLOTS; i++) {
        if (asq->read_pipe[i].ready_cycle < asq->read_pipe[oldest].ready_cycle) {
            oldest = i;
        }
    }
    ft_asq_read_fifo_push(card, pb, asq->read_pipe[oldest].intr_lvl,
                          asq->read_pipe[oldest].value);
    asq->read_pipe[oldest].valid       = true;
    asq->read_pipe[oldest].ready_cycle = rdy;
    asq->read_pipe[oldest].value       = val;
    asq->read_pipe[oldest].intr_lvl    = lvl;
    asq->read_pipe[oldest].is_slow     = is_slow;
}

static void ft_asq_read_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb) {
    PhotonAsq *asq = &pb->asq;
    uint64_t   now = asq->cycle_count;
    for (uint32_t i = 0U; i < FT_ASQ_READ_PIPE_SLOTS && asq->read_pipe_count > 0U; i++) {
        if (asq->read_pipe[i].valid && asq->read_pipe[i].ready_cycle <= now) {
            asq->read_pipe[i].valid = false;
            asq->read_pipe_count--;
            ft_asq_read_fifo_push(card, pb, asq->read_pipe[i].intr_lvl,
                                  asq->read_pipe[i].value);
        }
    }
}

/* ========================================================================== *
 * 4. Dirty-Tagged Micro-Op Cache Decoder                                     *
 * ========================================================================== */

static void ft_asq_decode_one_uop(FtMicroOp *uop, uint32_t b0, uint32_t b1) {
    uint32_t hi8  = (b0 >> 24) & 0xFFU;
    uint32_t hi4  = (b0 >> 28) & 0x0FU;
    uint32_t hi3  = (b0 >> 29) & 0x07U;
    uint32_t hi2  = (b0 >> 30) & 0x03U;
    uint32_t lo24 = b0 & UINT32_C(0x00FFFFFF);

    uop->bank0 = b0;
    uop->bank1 = b1 & UINT32_C(0x00FFFFFF);

    uint8_t flags = 0U;
    if (uop->bank1 != 0U) {
        flags |= FT_B1F_HAS_SIDE_EFFECT;
    }
    if ((b1 & (UINT32_C(1) << 6)) != 0U) {
        flags |= FT_B1F_NO_PREEMPT;
    }
    if ((b1 & (UINT32_C(1) << 16)) != 0U) {
        flags |= FT_B1F_DP_ADDR_GEN;
    }
    if ((b1 & (UINT32_C(1) << 17)) != 0U) {
        flags |= FT_B1F_DIFF_ENG;
    }
    if ((b1 & (UINT32_C(1) << 21)) != 0U) {
        flags |= FT_B1F_ADDR_GEN;
    }
    if ((b1 & (UINT32_C(1) << 22)) != 0U) {
        flags |= FT_B1F_SPARE22;
    }
    if ((b1 & (UINT32_C(1) << 23)) != 0U) {
        flags |= FT_B1F_ALT_AD_BUS_ADDR;
    }

    uop->b1_mem_dp   = (uint8_t)(b1 & 0x3FU);
    uop->b1_pix_path = (uint8_t)((b1 >> 7) & 0x7FU);
    uop->b1_misc     = (uint8_t)(((b1 >> 18) & 0x07U) | (((b1 >> 14) & 0x03U) << 4));

    if (hi4 == 1U) {
        uop->kind   = (uint8_t)FT_UOP_LONG_BSR;
        uop->psu_op = 0x10U;
        uop->ipu_op = 0U;
        flags |= FT_B1F_CTRL_TRANSFER;
    } else if (hi8 == 0x00U) {
        uop->kind   = (uint8_t)FT_UOP_INTRA;
        uop->psu_op = (uint8_t)((b0 >> 11) & 0x1FU); /* ext2 */
        uop->ipu_op = (uint8_t)((b0 >> 21) & 0x07U); /* op3 */
        if (uop->psu_op == 0x05U || ((b0 >> 22) == 3U && uop->psu_op == 0x02U)) {
            flags |= FT_B1F_CTRL_TRANSFER;
        }
    } else if (hi8 == 0x01U) {
        uop->kind   = (uint8_t)FT_UOP_LONG_SOB;
        uop->psu_op = 0x01U;
        uop->ipu_op = 0U;
        flags |= FT_B1F_CTRL_TRANSFER;
    } else if (hi8 == 0x02U) {
        uop->kind   = (uint8_t)FT_UOP_LONG_BR;
        uop->psu_op = 0x02U;
        uop->ipu_op = 0U;
        flags |= FT_B1F_CTRL_TRANSFER;
    } else if (hi8 == 0x03U) {
        uop->kind   = (uint8_t)FT_UOP_LONG_BRP;
        uop->psu_op = 0x03U;
        uop->ipu_op = 0U;
        flags |= FT_B1F_CTRL_TRANSFER;
    } else {
        uop->kind   = (uint8_t)FT_UOP_SHORT;
        uop->psu_op = (uint8_t)hi8;
        uop->ipu_op = (uint8_t)((lo24 >> 21) & 0x07U);
        if (hi2 == 1U || hi3 == 1U || hi3 == 4U ||
            hi8 == 0x04U || hi8 == 0x08U || hi8 == 0x0AU ||
            hi8 == 0x0CU || hi8 == 0x0DU || hi8 == 0x0EU) {
            flags |= FT_B1F_CTRL_TRANSFER;
        }
    }

    uop->b1_flags = flags;
    uop->valid    = 1U;
}

bool ft_asq_ensure_uop_cache(PhotonBoard *pb) {
    if (pb == NULL) {
        return false;
    }
    if (pb->uop_cache == NULL) {
        pb->uop_cache = (FtMicroOp *)calloc(FT_UCODE_WORDS, sizeof(FtMicroOp));
        if (pb->uop_cache == NULL) {
            return false;
        }
        for (uint32_t i = 0U; i < FT_UOP_DIRTY_WORDS; i++) {
            pb->uop_dirty[i] = UINT64_C(0xFFFFFFFFFFFFFFFF);
        }
        pb->uop_any_dirty = true;
    }
    return true;
}

void ft_asq_decode_dirty_uops(PhotonBoard *pb) {
    if (pb == NULL || pb->ucode_bank0 == NULL || pb->ucode_bank1 == NULL) {
        return;
    }
    if (pb->uop_cache != NULL && !pb->uop_any_dirty) {
        return;
    }
    if (!ft_asq_ensure_uop_cache(pb)) {
        return;
    }
    if (!pb->uop_any_dirty) {
        return;
    }
    for (uint32_t w = 0U; w < FT_UOP_DIRTY_WORDS; w++) {
        uint64_t mask = pb->uop_dirty[w];
        if (mask == 0U) {
            continue;
        }
        uint32_t base = w << 6;
        for (uint32_t bit = 0U; bit < 64U && mask != 0U; bit++) {
            if ((mask & (UINT64_C(1) << bit)) != 0U) {
                uint32_t idx = base + bit;
                ft_asq_decode_one_uop(&pb->uop_cache[idx],
                                      pb->ucode_bank0[idx],
                                      pb->ucode_bank1[idx]);
                mask &= ~(UINT64_C(1) << bit);
            }
        }
        pb->uop_dirty[w] = 0U;
    }
    pb->uop_any_dirty = false;
}

/* ========================================================================== *
 * 5. Reset & PHOTON ASQ Companion ASIC (AD-Bus, Sync, Diff, Pixel Mult)      *
 * ========================================================================== */

void ft_asq_reset_board(FrameThrowerCard *card, uint32_t slot, bool hard_reset) {
    if (card == NULL || slot >= card->num_photons) {
        return;
    }
    PhotonBoard *pb  = &card->boards[slot];
    PhotonAsq   *asq = &pb->asq;

    if (hard_reset) {
        memset(asq, 0, sizeof(*asq));
        asq->sync_control      = ASQ_SYNC_RESET;
        asq->sync_control_next = ASQ_SYNC_RESET;
        asq->sync_countdown    = UINT32_C(0x80000000);
    } else {
        /* Soft ASQ-RESET: reset XL-8136 execution pipeline & FIFOs, keep sync/telemetry */
        asq->neut_next          = false;
        asq->delay_slot         = false;
        asq->delay_target       = 0U;
        asq->delay_target_valid = false;
        asq->in_abort           = false;
        asq->abort_wait_cycles  = 0U;
        asq->no_preempt_run     = 0U;
        asq->single_step_armed  = false;
        asq->idle_parked        = false;
        asq->p3_stalled         = false;
        asq->rfi0_guard         = 0U;
        asq->idle_poll_hits     = 0U;
        asq->idle_poll_pc       = 0U;
        asq->idle_poll_fp       = 0U;
        asq->idle_poll_had_write  = false;
        asq->idle_poll_miss       = 0U;
        asq->idle_poll_refresh_fp = false;
        asq->mul_state          = 0U;
        asq->div_state          = 0U;
        asq->div_active         = false;
        asq->read_pipe_count    = 0U;
        asq->sync_countdown     = 1U;
        memset(asq->read_fifo, 0, sizeof(asq->read_fifo));
        memset(asq->read_pipe, 0, sizeof(asq->read_pipe));
        memset(asq->ad_pipe, 0, sizeof(asq->ad_pipe));
    }

    asq->ca         = 0U;
    asq->next_ca    = 1U;
    asq->intr_level = 0U;
    asq->ssr        = XL8136_SSR_RESET_VAL;
    asq->sp         = 0U;
    asq->run_state  = ft_board_asq_is_running(pb) ? FT_RUN_RUNNING : FT_RUN_HALTED;
}

static uint32_t ft_asq_fudge_prod(int32_t prod) {
    /* Exact Photon /254 rounding formula (pixel §13.3):
     *   (ldb (byte 8 8) (+ (if (minusp p) #o177400 0) p (ldb (byte 9 7) p))) */
    int32_t  corr     = (int32_t)(((uint32_t)prod >> 7) & 0x1FFU);
    int32_t  neg_bias = (prod < 0) ? 0xFF00 : 0;
    uint32_t sign_bit = (prod < 0) ? UINT32_C(0x80000000) : 0U;
    int32_t  fudged   = ((prod + corr + neg_bias) >> 8) & 0xFF;
    return (uint32_t)fudged | sign_bit;
}

static void ft_asq_recompute_pixel_mult(PhotonAsq *asq) {
    /* pixel §13.3: 17-bit non-rounded product is available 1 pipestage earlier (s1);
     * rounded /254 product and soft-matte sum are available 2 pipestages later (s2). */
    int32_t  prod1     = asq->pix_prod_s1;
    uint32_t sign1     = (prod1 < 0) ? UINT32_C(0x80000000) : 0U;
    asq->pix_mult_prod = ((uint32_t)prod1 & 0xFFFFU) | sign1;

    uint32_t fudged2          = ft_asq_fudge_prod(asq->pix_prod_s2);
    asq->pix_mult_prod_fudged = fudged2;
    asq->soft_matte_sum       = (uint32_t)(((int32_t)(fudged2 & 0xFFU) +
                                            (int32_t)asq->pix_bg_d2) & 0xFF);
}

static void ft_asq_ad_commit_write(FrameThrowerCard *card, PhotonBoard *pb,
                                   uint8_t reg5, uint32_t val) {
    (void)card;
    PhotonAsq *asq = &pb->asq;
    switch (reg5 & 0x1FU) {
    case 0x00U: /* asq:sync-control */
        asq->sync_control_next = val & 0x1FFFU;
        if ((val & ASQ_SYNC_RESET) != 0U) {
            asq->sync_control   = asq->sync_control_next;
            asq->sync_counter   = 0U;
            asq->sync_out       = false;
            asq->blank_out      = false;
            asq->intr_out       = false;
            asq->sync_countdown = UINT32_C(0x80000000);
        } else if ((asq->sync_control & ASQ_SYNC_RESET) != 0U) {
            /* Coming out of sync reset: latch double-buffered timing immediately */
            asq->sync_control   = asq->sync_control_next;
            asq->sync_timing    = asq->sync_timing_next;
            asq->blank_timing   = asq->blank_timing_next;
            asq->sync_countdown = 1U;
        } else {
            asq->sync_countdown = 1U;
        }
        break;
    case 0x01U: /* asq:sync-test */
        asq->sync_test = val & 0x3FFU;
        if ((asq->sync_control & ASQ_SYNC_TEST_ENA) != 0U) {
            asq->sync_counter   = asq->sync_test;
            asq->sync_countdown = 1U;
        }
        break;
    case 0x02U: /* asq:sync-timing */
        asq->sync_timing_next = val & UINT32_C(0x03FF03FF);
        if ((asq->sync_control & ASQ_SYNC_RESET) != 0U) {
            asq->sync_timing = asq->sync_timing_next;
        } else {
            asq->sync_countdown = 1U;
        }
        break;
    case 0x04U: /* asq:blank-timing */
        asq->blank_timing_next = val & UINT32_C(0x03FF03FF);
        if ((asq->sync_control & ASQ_SYNC_RESET) != 0U) {
            asq->blank_timing = asq->blank_timing_next;
        } else {
            asq->sync_countdown = 1U;
        }
        break;
    case 0x05U: /* asq:diff-op0 */
        asq->diff_op0 = (uint16_t)(val & 0xFFFFU);
        break;
    case 0x06U: /* asq:diff-acc */
        asq->diff_acc = (uint16_t)(val & 0xFFFFU);
        break;
    case 0x07U: /* asq:diff-op1 */
        asq->diff_op1 = (uint16_t)(val & 0xFFFFU);
        break;
    case 0x09U: /* asq:addr-gen-op0 */
        asq->addr_gen_op0 = val;
        break;
    case 0x0AU: /* asq:addr-gen-ctrl (<31> + <23:0>, verified by Ucode-Asq-Data-Test) */
        asq->addr_gen_ctrl = val & UINT32_C(0x80FFFFFF);
        break;
    case 0x0BU: /* asq:addr-gen-op1 */
        asq->addr_gen_op1 = val;
        break;
    case 0x0CU: /* asq:addr-gen-acc */
        asq->addr_gen_acc = val;
        break;
    case 0x0EU: /* asq:addr-gen-last-edge */
        asq->addr_gen_last_edge = val & 0x1FU;
        break;
    case 0x10U: /* asq:dp-addr-acc */
        asq->dp_addr_acc = (uint8_t)(val & 0xFFU);
        break;
    case 0x11U: /* asq:dp-addr-inc */
        asq->dp_addr_inc = (uint8_t)(val & 0xFFU);
        break;
    case 0x12U: /* asq:fg-inc */
        asq->fg_inc = val & 0x1FU;
        break;
    case 0x14U: /* asq:fg-curr-addr */
        asq->fg_curr_addr = val & UINT32_C(0x07FFFFFF);
        break;
    case 0x15U: /* asq:fg-next-addr */
        asq->fg_next_addr = val;
        break;
    case 0x16U: /* asq:fg-curr-count */
        asq->fg_curr_count = val & 0x3FU;
        break;
    case 0x17U: /* asq:fg-next-count */
        asq->fg_next_count = val & 0x3FU;
        break;
    case 0x18U: /* asq:pix-mult-in */
        asq->pix_mult_in               = val & 0xFFU;
        asq->pix_mult_prod_to_in_active = false;
        break;
    case 0x19U: /* asq:pix-mult-prod-to-in (1 stage earlier tap from s1 per pixel §13.3) */
        asq->pix_mult_prod_to_in_active = true;
        asq->pix_mult_prod_to_in_val    = (uint8_t)(ft_asq_fudge_prod(asq->pix_prod_s1) & 0xFFU);
        break;
    case 0x1EU: /* asq:bus-comm (ASQ-STATUS<3:0>) */
        pb->asq_comm = (pb->asq_comm & ~UINT32_C(0x0F)) | (val & UINT32_C(0x0F));
        break;
    case 0x1FU: /* asq:refresh-cnt-reset (#o137) */
        pb->refresh_count = 0U;
        break;
    default:
        break;
    }
}

static void ft_asq_ad_queue_write(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint8_t reg5, uint32_t val) {
    PhotonAsq *asq = &pb->asq;
    reg5 &= 0x1FU;
    /* #x19 pix-mult-prod-to-in takes effect immediately without 1-cycle AD pipeline delay */
    if (reg5 == 0x19U) {
        ft_asq_ad_commit_write(card, pb, reg5, val);
        return;
    }
    /* Exact 1-cycle AD-bus write pipeline: commits at start of next ASQ cycle */
    asq->ad_pipe[0].valid   = true;
    asq->ad_pipe[0].reg_idx = reg5;
    asq->ad_pipe[0].value   = val;
}

static void ft_asq_ad_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb) {
    PhotonAsq *asq = &pb->asq;
    if (asq->ad_pipe[0].valid) {
        asq->ad_pipe[0].valid = false;
        ft_asq_ad_commit_write(card, pb, asq->ad_pipe[0].reg_idx, asq->ad_pipe[0].value);
    }
    if (asq->ad_pipe[1].valid) {
        asq->ad_pipe[0]       = asq->ad_pipe[1];
        asq->ad_pipe[1].valid = false;
    }
}

static uint32_t ft_asq_ad_read_reg(const PhotonBoard *pb, uint8_t reg5) {
    const PhotonAsq *asq = &pb->asq;
    switch (reg5 & 0x1FU) {
    case 0x00U: return asq->sync_control_next;
    case 0x02U: return asq->sync_timing_next;
    case 0x04U: return asq->blank_timing_next;
    case 0x06U: return (uint32_t)asq->diff_acc;
    case 0x08U: return asq->ad_reg;
    case 0x0AU: return asq->addr_gen_ctrl;
    case 0x0CU: return asq->addr_gen_acc;
    case 0x0EU: return asq->addr_gen_last_edge;
    case 0x10U: return (uint32_t)asq->dp_addr_acc;
    case 0x12U: return asq->fg_inc;
    case 0x14U: return asq->fg_curr_addr;
    case 0x16U: return asq->fg_curr_count;
    case 0x18U: return asq->soft_matte_sum;
    case 0x1AU: return asq->pix_mult_prod;
    case 0x1CU: return asq->pix_mult_prod_fudged;
    case 0x1EU: return pb->asq_comm & 0xFFU;
    default:    return 0U;
    }
}

static inline void ft_asq_recompute_sync_countdown(PhotonAsq *asq) {
    if ((asq->sync_control & ASQ_SYNC_RESET) != 0U) {
        asq->sync_countdown = UINT32_C(0x80000000);
        return;
    }
    uint32_t sync_on = asq->sync_timing & 0x3FFU;
    if (sync_on == 0U) {
        asq->sync_countdown = UINT32_C(0x80000000);
        return;
    }
    uint32_t c = asq->sync_counter;
    if (c >= sync_on) {
        asq->sync_countdown = 1U;
        return;
    }
    uint32_t min_steps = sync_on - c;
    uint32_t sync_off  = (asq->sync_timing >> 16) & 0x3FFU;
    uint32_t blank_on  = asq->blank_timing & 0x3FFU;
    uint32_t blank_off = (asq->blank_timing >> 16) & 0x3FFU;
    uint32_t intr_on   = asq->sync_control & ASQ_SYNC_INTR_ON_MASK;

    if (!asq->intr_out && intr_on >= c && (intr_on - c) < min_steps) {
        min_steps = intr_on - c;
    }
    if (sync_off >= c && (sync_off - c) < min_steps) {
        min_steps = sync_off - c;
    }
    if (blank_on >= c && (blank_on - c) < min_steps) {
        min_steps = blank_on - c;
    }
    if (blank_off >= c && (blank_off - c) < min_steps) {
        min_steps = blank_off - c;
    }
    asq->sync_countdown = (min_steps >> 1) + 1U;
}

static void ft_asq_tick_sync_engine(FrameThrowerCard *card, PhotonBoard *pb) {
    PhotonAsq *asq = &pb->asq;
    if ((asq->sync_control & ASQ_SYNC_RESET) != 0U) {
        asq->sync_countdown = UINT32_C(0x80000000);
        return;
    }
    uint32_t sync_on   = asq->sync_timing & 0x3FFU;
    uint32_t sync_off  = (asq->sync_timing >> 16) & 0x3FFU;
    uint32_t blank_on  = asq->blank_timing & 0x3FFU;
    uint32_t blank_off = (asq->blank_timing >> 16) & 0x3FFU;
    uint32_t intr_on   = asq->sync_control & ASQ_SYNC_INTR_ON_MASK;

    if (sync_on == 0U) {
        asq->sync_countdown = UINT32_C(0x80000000);
        return;
    }

    /* Advance 10-bit sync counter (approx 2 video-clock/4 ticks per 12 MHz ASQ cycle).
     * Per 07-vme-color-graphics.md §7.4 & sync spec: counter resets to 0 and latches
     * double-buffered timing registers on the leading edge of SYNC (c == SYNC ON). */
    for (uint32_t step = 0U; step < 2U; step++) {
        uint32_t c = asq->sync_counter;
        if (c == intr_on && !asq->intr_out) {
            asq->intr_out     = true;
            asq->ext_pending |= FT_ASQ_EXT1_SYNC;
            asq->idle_parked  = false;
            if (asq->run_state == FT_RUN_IDLE_PARK) {
                asq->run_state = FT_RUN_RUNNING;
            }
        }
        if (c == sync_off) {
            asq->sync_out = false;
        }
        if (c == blank_on) {
            asq->blank_out = true;
        } else if (c == blank_off) {
            asq->blank_out = false;
        }
        if (c >= sync_on) {
            asq->sync_counter = 0U;
            asq->sync_out     = true;
            asq->intr_out     = false;
            /* Latch double-buffered sync registers at leading edge of SYNC ON */
            bool prev_v       = (asq->sync_control & ASQ_SYNC_VERT_FLAG) != 0U;
            asq->sync_control = asq->sync_control_next;
            asq->sync_timing  = asq->sync_timing_next;
            asq->blank_timing = asq->blank_timing_next;
            bool cur_v        = (asq->sync_control & ASQ_SYNC_VERT_FLAG) != 0U;
            if (cur_v) {
                pb->video_config |= FT_VC_VERTICAL;
            } else {
                pb->video_config &= ~FT_VC_VERTICAL;
            }
            pb->video_config |= FT_VC_SYNC_PRESENT;
            if (!prev_v && cur_v) {
                /* Rising edge of vertical blanking: toggle field & assert frame reset */
                pb->video_config ^= FT_VC_EVEN_FIELD;
                pb->video_config |= FT_VC_FRAME_RESET;
                if (pb->slot == 0U) {
                    card->vblank_count++;
                    card->frame_counter++;
                }
            } else if (prev_v && !cur_v) {
                /* Falling edge of vertical blanking: clear frame reset */
                pb->video_config &= ~FT_VC_FRAME_RESET;
            }
            /* Refresh cached thresholds if double-buffered regs changed mid-cycle */
            sync_on   = asq->sync_timing & 0x3FFU;
            sync_off  = (asq->sync_timing >> 16) & 0x3FFU;
            blank_on  = asq->blank_timing & 0x3FFU;
            blank_off = (asq->blank_timing >> 16) & 0x3FFU;
            intr_on   = asq->sync_control & ASQ_SYNC_INTR_ON_MASK;
            if ((asq->sync_control & ASQ_SYNC_RESET) != 0U || sync_on == 0U) {
                break;
            }
        } else {
            asq->sync_counter = c + 1U;
        }
    }
    ft_asq_recompute_sync_countdown(asq);
}

static inline void ft_asq_step_sync_fast(FrameThrowerCard *card, PhotonBoard *pb) {
    PhotonAsq *asq = &pb->asq;
    uint32_t   cd  = asq->sync_countdown;
    if (cd > 1U) {
        if (cd != UINT32_C(0x80000000)) {
            asq->sync_countdown = cd - 1U;
            asq->sync_counter  += 2U;
        }
    } else {
        ft_asq_tick_sync_engine(card, pb);
    }
}

/* ========================================================================== *
 * 6. FtP3Fabric Interboard 8-Bit Bus (TX / RX / Handshakes)                  *
 * ========================================================================== */

static bool ft_p3_rx_ready(const FrameThrowerCard *card, uint32_t slot) {
    if (slot >= card->num_photons) {
        return false;
    }
    return card->p3.rx[slot].count > 0U;
}

static bool ft_p3_tx_ready(const FrameThrowerCard *card, uint32_t src_slot) {
    if (src_slot >= card->num_photons) {
        return false;
    }
    const PhotonBoard *pb = &card->boards[src_slot];
    if ((pb->interboard_ctrl & FT_IB_ENABLE) == 0U) {
        return true;
    }
    bool     bcast = (pb->interboard_ctrl & FT_IB_BROADCAST) != 0U;
    uint32_t dst_c = (pb->interboard_ctrl & FT_IB_WRITE_ADDR_MASK) >> FT_IB_WRITE_ADDR_SHIFT;

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (b == src_slot) {
            continue;
        }
        if ((card->boards[b].interboard_ctrl & FT_IB_ENABLE) == 0U) {
            continue;
        }
        uint32_t comp = (card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
        if (bcast || comp == (dst_c & 3U)) {
            if (card->p3.rx[b].count >= FT_P3_RX_FIFO_CAP) {
                return false;
            }
        }
    }
    return true;
}

static void ft_p3_send_byte(FrameThrowerCard *card, uint32_t src_slot, uint8_t val) {
    if (src_slot >= card->num_photons) {
        return;
    }
    PhotonBoard *pb = &card->boards[src_slot];
    card->p3.bus_data = val;
    if (card->p3.active_traffic < 256U) {
        card->p3.active_traffic = 256U;
    }
    if ((pb->interboard_ctrl & FT_IB_ENABLE) == 0U) {
        return;
    }
    bool     bcast = (pb->interboard_ctrl & FT_IB_BROADCAST) != 0U;
    uint32_t dst_c = (pb->interboard_ctrl & FT_IB_WRITE_ADDR_MASK) >> FT_IB_WRITE_ADDR_SHIFT;

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (b == src_slot) {
            continue;
        }
        if ((card->boards[b].interboard_ctrl & FT_IB_ENABLE) == 0U) {
            continue;
        }
        uint32_t comp = (card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
        if (bcast || comp == (dst_c & 3U)) {
            FtP3SlotFifo *q = &card->p3.rx[b];
            if (q->count >= FT_P3_RX_FIFO_CAP) {
                q->tx_stalls++;
                ft_record_hazard(card, src_slot, ft_asq_full_pc(&pb->asq),
                                 FT_HAZARD_P3_FIFO_OVERFLOW, b);
                q->head = (uint16_t)((q->head + 1U) % FT_P3_RX_FIFO_CAP);
                q->count--;
            }
            q->data[q->tail] = val;
            q->tail          = (uint16_t)((q->tail + 1U) % FT_P3_RX_FIFO_CAP);
            q->count++;
            ft_asq_wake_idle(&card->boards[b]);
        }
    }
    (void)ft_p3_update_handshakes(card);
}

static uint8_t ft_p3_recv_byte(FrameThrowerCard *card, uint32_t dst_slot) {
    if (dst_slot >= card->num_photons) {
        return 0U;
    }
    FtP3SlotFifo *q = &card->p3.rx[dst_slot];
    if (card->p3.active_traffic < 256U) {
        card->p3.active_traffic = 256U;
    }
    if (q->count == 0U) {
        q->rx_stalls++;
        ft_record_hazard(card, dst_slot, ft_asq_full_pc(&card->boards[dst_slot].asq),
                         FT_HAZARD_P3_FIFO_UNDERFLOW, dst_slot);
        return card->p3.bus_data;
    }
    uint8_t val = q->data[q->head];
    q->head     = (uint16_t)((q->head + 1U) % FT_P3_RX_FIFO_CAP);
    q->count--;
    (void)ft_p3_update_handshakes(card);
    return val;
}

/* ========================================================================== *
 * 7. 8x L1A3686 Drawing Processor Execution (ASQ Processes 2-3)              *
 * ========================================================================== */

/* Portable ISO C11 64-bit SWAR 8x8 bit-matrix transpose (self-inverse):
 * Maps bit (8*i + d) <-> bit (8*d + i), ZERO branches, ZERO lookup tables. */
static inline uint64_t ft_transpose8x8_u64(uint64_t x) {
    uint64_t t;
    t = (x ^ (x >> 7)) & UINT64_C(0x00AA00AA00AA00AA);
    x = x ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & UINT64_C(0x0000CCCC0000CCCC);
    x = x ^ t ^ (t << 14);
    t = (x ^ (x >> 28)) & UINT64_C(0x00000000F0F0F0F0);
    x = x ^ t ^ (t << 28);
    return x;
}

static void ft_dp_read_vram_word(const PhotonBoard *pb, uint32_t mem_word_idx,
                                 uint32_t out_planes[FT_DP_PER_BOARD]) {
    if (pb->vram == NULL) {
        memset(out_planes, 0, sizeof(uint32_t) * FT_DP_PER_BOARD);
        return;
    }
    uint32_t       base = (mem_word_idx & UINT32_C(0x0003FFFF)) << 5; /* 32 pixels/word */
    const uint8_t *p    = &pb->vram[base];

    uint64_t t0 = ft_transpose8x8_u64(ft_le64_read(p + 0U));
    uint64_t t1 = ft_transpose8x8_u64(ft_le64_read(p + 8U));
    uint64_t t2 = ft_transpose8x8_u64(ft_le64_read(p + 16U));
    uint64_t t3 = ft_transpose8x8_u64(ft_le64_read(p + 24U));

    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        uint32_t sh = d * 8U;
        out_planes[d] = (uint32_t)((t0 >> sh) & 0xFFU) |
                        ((uint32_t)((t1 >> sh) & 0xFFU) << 8) |
                        ((uint32_t)((t2 >> sh) & 0xFFU) << 16) |
                        ((uint32_t)((t3 >> sh) & 0xFFU) << 24);
    }
}

static void ft_dp_write_vram_word(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint32_t mem_word_idx,
                                  const uint32_t new_planes[FT_DP_PER_BOARD],
                                  uint32_t pix_mask, uint8_t plane_ena_mask) {
    if (pb->vram == NULL || pix_mask == 0U || plane_ena_mask == 0U) {
        return;
    }
    uint32_t base = (mem_word_idx & UINT32_C(0x0003FFFF)) << 5;
    uint8_t *p    = &pb->vram[base];
    uint64_t pe64 = (uint64_t)plane_ena_mask * UINT64_C(0x0101010101010101);

    for (uint32_t blk = 0U; blk < 4U; blk++) {
        uint32_t sh  = blk * 8U;
        uint8_t  pm8 = (uint8_t)((pix_mask >> sh) & 0xFFU);
        if (pm8 == 0U) {
            continue;
        }
        uint64_t p64 =
            ((uint64_t)((new_planes[0] >> sh) & 0xFFU) << 0) |
            ((uint64_t)((new_planes[1] >> sh) & 0xFFU) << 8) |
            ((uint64_t)((new_planes[2] >> sh) & 0xFFU) << 16) |
            ((uint64_t)((new_planes[3] >> sh) & 0xFFU) << 24) |
            ((uint64_t)((new_planes[4] >> sh) & 0xFFU) << 32) |
            ((uint64_t)((new_planes[5] >> sh) & 0xFFU) << 40) |
            ((uint64_t)((new_planes[6] >> sh) & 0xFFU) << 48) |
            ((uint64_t)((new_planes[7] >> sh) & 0xFFU) << 56);
        uint64_t px8 = ft_transpose8x8_u64(p64);

        if (pm8 == 0xFFU && plane_ena_mask == 0xFFU) {
            ft_le64_write(p + sh, px8);
        } else {
            /* Branchless 8-bit pixel mask -> 8x 0xFF/0x00 byte-lane mask */
            uint64_t b      = ((uint64_t)pm8 * UINT64_C(0x0101010101010101)) &
                              UINT64_C(0x8040201008040201);
            uint64_t inv_hi = (UINT64_C(0x8080808080808080) - b) &
                              UINT64_C(0x8080808080808080);
            uint64_t ones   = ((~inv_hi) & UINT64_C(0x8080808080808080)) >> 7;
            uint64_t wmask  = (ones * UINT64_C(0xFF)) & pe64;
            uint64_t old8   = ft_le64_read(p + sh);
            ft_le64_write(p + sh, (old8 & ~wmask) | (px8 & wmask));
        }
    }

    ft_vram_mark_dirty_range(pb, base, 32U);
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

static uint32_t ft_dp_funnel_shift(uint32_t prev_word, uint32_t cur_word, uint32_t rot_left6) {
    /* Exact 64-in 32-out barrel shifter (dp §7.9):
     *   (ldb (byte 32 32) (rot64 (dpb cur (byte 32 32) prev) shift6)) */
    uint64_t op64 = ((uint64_t)cur_word << 32) | (uint64_t)prev_word;
    uint32_t sh   = rot_left6 & 63U;
    uint64_t rot  = (sh == 0U) ? op64 : ((op64 << sh) | (op64 >> (64U - sh)));
    return (uint32_t)(rot >> 32);
}

static inline uint32_t ft_dp_draw_data_bit(const PhotonDpState *dp, uint32_t d) {
    /* dp §7.8: each DP picks bit (bitplane & 7) in 8-bit mode or (bitplane & 15) in 16-bit mode */
    uint32_t bp  = dp->dp_config[d] & FT_DP_CFG_BITPLANE_MASK;
    uint32_t sel = ((dp->draw_ctrl & FT_DP_DRAW_16BIT_ENA) != 0U) ? (bp & 15U) : (bp & 7U);
    return ((uint32_t)dp->draw_data[d] >> sel) & 1U;
}

static uint32_t ft_dp_strip_pixel_mask(uint32_t first_edge, uint32_t last_edge,
                                       bool x_back, bool en_first, bool en_last) {
    uint32_t f = en_first ? (first_edge & 31U) : (x_back ? 31U : 0U);
    uint32_t l = en_last  ? (last_edge & 31U)  : (x_back ? 0U  : 31U);
    uint32_t lo = x_back ? l : f;
    uint32_t hi = x_back ? f : l;
    if (lo > hi) {
        return 0U;
    }
    uint32_t width = hi - lo + 1U;
    if (width >= 32U) {
        return UINT32_C(0xFFFFFFFF);
    }
    return ((UINT32_C(1) << width) - 1U) << lo;
}

/* Exact 2-entry circular elastic pixel-path ring (pixel §13.2, [243], [246],
 * and INTERBOARD-MOVE):
 *   - ring_sz = 2 (buf[0..1], wr/rd wrap mod 2, PIX executes before PIPE, POP after PIPE).
 *   - RAM mode (DRAW-DATA-CONTROL<0>==1): RAM address decode adds 1 cycle -> init_rd = 0
 *     (2-POP latency before PIPE reads P0, matching [243], INTERBOARD-MOVE, SOFT-MATTE).
 *   - FIFO mode (DRAW-DATA-CONTROL<0>==0): head word is pre-read at SRAM output -> init_rd = 1
 *     (1-POP latency and 2-entry circular wrap on drain, matching [246] Pixel-Pipe-Test 10/10). */
static inline void ft_dp_pix_ring_push(uint8_t buf[4], uint8_t *wr, uint8_t *rd,
                                       uint8_t *cnt, uint8_t v, bool ram_mode) {
    if (*cnt == 0U && *wr == 0U) {
        *rd = ram_mode ? 0U : 1U;
    }
    buf[*wr & 1U] = v;
    *wr           = (uint8_t)((*wr + 1U) & 1U);
    if (*cnt < 2U) {
        (*cnt)++;
    }
}

static inline uint8_t ft_dp_pix_ring_pop(const uint8_t buf[4], uint8_t *rd) {
    uint8_t v = buf[*rd & 1U];
    *rd       = (uint8_t)((*rd + 1U) & 1U);
    return v;
}

static inline bool ft_dp_any_recent_push(uint8_t valid_mask, const uint64_t cyc[FT_DP_FIFO_DEPTH],
                                         uint64_t now) {
    if (valid_mask == 0U) {
        return false;
    }
    for (uint32_t s = 0U; s < FT_DP_FIFO_DEPTH; s++) {
        if (((valid_mask >> s) & 1U) != 0U && now < cyc[s] + 3U) {
            return true;
        }
    }
    return false;
}

static inline void ft_dp_check_pop_timing(FrameThrowerCard *card, PhotonBoard *pb,
                                          bool pop_sd, bool pop_msk,
                                          uint8_t dp_addr_byte, uint32_t detail) {
    PhotonAsq     *asq      = &pb->asq;
    PhotonDpState *dp       = &pb->dp;
    bool           ram_mode = (dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U;
    uint8_t        ram_word = (dp_addr_byte >> 5) & 7U;
    uint64_t       now      = asq->cycle_count;

    if (pop_sd) {
        uint8_t s_slot = ram_mode ? ram_word : (dp->src_rd_ptr & 7U);
        uint8_t d_slot = ram_mode ? ram_word : (dp->dst_rd_ptr & 7U);
        bool s_bad = (((dp->src_push_valid >> s_slot) & 1U) != 0U) &&
                     (now < dp->src_push_cyc[s_slot] + 3U);
        bool d_bad = (((dp->dst_push_valid >> d_slot) & 1U) != 0U) &&
                     (now < dp->dst_push_cyc[d_slot] + 3U);
        if (s_bad || d_bad) {
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_FIFO_PUSH_POP_TIMING, detail);
        }
        if (!ram_mode) {
            dp->src_push_valid &= (uint8_t)(~(1U << s_slot));
            dp->dst_push_valid &= (uint8_t)(~(1U << d_slot));
        }
    }
    if (pop_msk) {
        uint8_t m_slot = ram_mode ? ram_word : (dp->mask_rd_ptr & 7U);
        bool m_bad = (((dp->mask_push_valid >> m_slot) & 1U) != 0U) &&
                     (now < dp->mask_push_cyc[m_slot] + 3U);
        if (m_bad) {
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_FIFO_PUSH_POP_TIMING, detail);
        }
        if (!ram_mode) {
            dp->mask_push_valid &= (uint8_t)(~(1U << m_slot));
        }
    }
}

/* Extract the 8-bit pixel across all 8 DPs from the selected FIFO/RAM word & bit */
static uint8_t ft_dp_extract_fifo_byte(const uint32_t fifo[FT_DP_PER_BOARD][FT_DP_FIFO_DEPTH],
                                       uint8_t idx, uint32_t bit_pos) {
    uint32_t mask = UINT32_C(1) << (bit_pos & 31U);
    uint8_t  out  = 0U;
    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        if ((fifo[d][idx & 7U] & mask) != 0U) {
            out |= (uint8_t)(1U << d);
        }
    }
    return out;
}

static void ft_dp_pop_to_pix_buf(PhotonDpState *dp, bool pop_sd, bool pop_msk,
                                 uint8_t dp_addr_byte) {
    bool     ram_mode = (dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U;
    uint32_t bit_pos  = dp_addr_byte & 31U;
    uint8_t  ram_word = (dp_addr_byte >> 5) & 7U;

    if (pop_sd) {
        uint8_t s_word = ram_mode ? ram_word : (dp->src_rd_ptr & 7U);
        uint8_t d_word = ram_mode ? ram_word : (dp->dst_rd_ptr & 7U);
        uint8_t s_byte = ft_dp_extract_fifo_byte(dp->src_fifo, s_word, bit_pos);
        uint8_t d_byte = ft_dp_extract_fifo_byte(dp->dst_fifo, d_word, bit_pos);
        ft_dp_pix_ring_push(dp->pix_buf_src, &dp->pix_buf_src_wr, &dp->pix_buf_src_rd,
                            &dp->pix_buf_src_cnt, s_byte, ram_mode);
        ft_dp_pix_ring_push(dp->pix_buf_dst, &dp->pix_buf_dst_wr, &dp->pix_buf_dst_rd,
                            &dp->pix_buf_dst_cnt, d_byte, ram_mode);
        if (!ram_mode) {
            dp->src_rd_ptr = (uint8_t)((dp->src_rd_ptr + 1U) & 7U);
            dp->dst_rd_ptr = (uint8_t)((dp->dst_rd_ptr + 1U) & 7U);
            if (dp->src_count > 0U) dp->src_count--;
            if (dp->dst_count > 0U) dp->dst_count--;
        }
    }
    if (pop_msk) {
        uint8_t m_word = ram_mode ? ram_word : (dp->mask_rd_ptr & 7U);
        uint8_t m_byte = ft_dp_extract_fifo_byte(dp->mask_fifo, m_word, bit_pos);
        ft_dp_pix_ring_push(dp->pix_buf_mask, &dp->pix_buf_mask_wr, &dp->pix_buf_mask_rd,
                            &dp->pix_buf_mask_cnt, m_byte, ram_mode);
        if (!ram_mode) {
            dp->mask_rd_ptr = (uint8_t)((dp->mask_rd_ptr + 1U) & 7U);
            if (dp->mask_count > 0U) dp->mask_count--;
        }
    }
}

static void ft_dp_advance_pixel_pipe(PhotonBoard *pb, uint8_t pipe_ctl) {
    PhotonDpState *dp = &pb->dp;
    if ((pipe_ctl & 1U) != 0U) {
        dp->pix_out_src = ft_dp_pix_ring_pop(dp->pix_buf_src, &dp->pix_buf_src_rd);
        dp->pix_out_dst = ft_dp_pix_ring_pop(dp->pix_buf_dst, &dp->pix_buf_dst_rd);
    }
    if ((pipe_ctl & 2U) != 0U) {
        dp->pix_out_mask = ft_dp_pix_ring_pop(dp->pix_buf_mask, &dp->pix_buf_mask_rd);
    }
}

static void ft_dp_execute_pixel_path(FrameThrowerCard *card, PhotonBoard *pb,
                                     uint8_t pp7) {
    if (pp7 == 0U) {
        return;
    }
    PhotonAsq     *asq      = &pb->asq;
    PhotonDpState *dp       = &pb->dp;
    uint32_t       src_code = (pp7 >> 4) & 7U;
    bool           dp_msk   = (pp7 & (1U << 3)) != 0U;
    bool           p3_tx    = (pp7 & (1U << 2)) != 0U;
    uint32_t       mult_dst = pp7 & 3U;

    /* 8:1 Multiplier Input Bus Mux (uPIXEL-PATH<6:4>):
     *   0=ad(pix-mult-in / prod-to-in), 1=src, 2=msk, 3=dst, 4=zero, 5=ones, 6=draw, 7=p3-rx */
    uint8_t val = 0U;
    switch (src_code) {
    case 0U:
        if (asq->pix_mult_prod_to_in_active) {
            val = asq->pix_mult_prod_to_in_val;
        } else {
            val = (uint8_t)(asq->pix_mult_in & 0xFFU);
        }
        break;
    case 1U:
        val = dp->pix_out_src;
        break;
    case 2U:
        val = dp->pix_out_mask;
        break;
    case 3U:
        val = dp->pix_out_dst;
        break;
    case 4U:
        val = 0x00U;
        break;
    case 5U:
        val = 0xFFU;
        break;
    case 6U: {
        /* 8-bit Draw Data (dp §7.8 bit mux across all 8 DPs) */
        uint8_t d8 = 0U;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (ft_dp_draw_data_bit(dp, d) != 0U) {
                d8 |= (uint8_t)(1U << d);
            }
        }
        val = d8;
        break;
    }
    case 7U:
        val = ft_p3_recv_byte(card, pb->slot);
        break;
    default:
        val = 0U;
        break;
    }

    if (dp_msk) {
        dp->ext_mask_reg = val;
    }
    if (p3_tx) {
        ft_p3_send_byte(card, pb->slot, val);
    }
    if (mult_dst != 0U) {
        /* Exact 3-stage Photon multiplier pipeline (pixel §13.3):
         *   Stage 2 <- Stage 1 (soft_matte_sum / pix_mult_prod_fudged)
         *   Stage 1 <- Stage 0 ((fg - bg) * matte -> pix_mult_prod)
         *   Stage 0 <- new input operand (fg / bg / matte) */
        asq->pix_prod_s2 = asq->pix_prod_s1;
        asq->pix_bg_d2   = asq->pix_bg_d1;
        asq->pix_prod_s1 = ((int32_t)asq->pix_fg - (int32_t)asq->pix_bg) * (int32_t)asq->pix_matte;
        asq->pix_bg_d1   = asq->pix_bg;
        if (mult_dst == 1U) {
            asq->pix_fg = val;
        } else if (mult_dst == 2U) {
            asq->pix_bg = val;
        } else {
            asq->pix_matte = val;
        }
        ft_asq_recompute_pixel_mult(asq);
    }
}

static uint32_t ft_dp_cas_read_bus(const FrameThrowerCard *card, const PhotonBoard *pb,
                                   uint32_t addr, uint32_t planes[FT_DP_PER_BOARD]) {
    uint32_t mode = (addr >> 28) & 0x0FU;
    uint32_t a27  = addr & UINT32_C(0x07FFFFFF);
    uint32_t comp = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    bool     mb   = ft_is_multiboard(card);

    switch (mode) {
    case FT_ADDR_MODE_PIXEL:
    case FT_ADDR_MODE_STRIP: {
        uint32_t pix = a27 & 31U;
        uint32_t bit = UINT32_C(1) << pix;
        uint8_t  b8  = 0U;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if ((planes[d] & bit) != 0U) {
                b8 |= (uint8_t)(1U << d);
            }
        }
        if (mb) {
            return (uint32_t)b8 << (comp * 8U);
        }
        return (uint32_t)b8;
    }
    case FT_ADDR_MODE_8BIT_COMP: {
        /* asq_mem_dp §9.1: each Photon board's ASQ independently accesses its own
         * 8-bit VRAM component via local D-bus (replicated across all 4 byte lanes). */
        uint32_t pix = a27 & 31U;
        uint32_t bit = UINT32_C(1) << pix;
        uint8_t  b8  = 0U;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if ((planes[d] & bit) != 0U) {
                b8 |= (uint8_t)(1U << d);
            }
        }
        return (uint32_t)b8 | ((uint32_t)b8 << 8) | ((uint32_t)b8 << 16) | ((uint32_t)b8 << 24);
    }
    case FT_ADDR_MODE_16BIT_COMP: {
        uint32_t pix = a27 & 31U;
        uint32_t bit = UINT32_C(1) << pix;
        uint8_t  b8  = 0U;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if ((planes[d] & bit) != 0U) {
                b8 |= (uint8_t)(1U << d);
            }
        }
        uint32_t shift = (mb && ((comp & 1U) != 0U)) ? 8U : 0U;
        return ((uint32_t)b8 << shift) | ((uint32_t)b8 << (shift + 16U));
    }
    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = (a27 >> 22) & 31U;
        if (mb && (plane >> 3) != comp) {
            return 0U;
        }
        return planes[plane & 7U];
    }
    case FT_ADDR_MODE_8BIT: {
        uint32_t base_pix = (a27 & 7U) * 4U;
        uint32_t res      = 0U;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t bit = UINT32_C(1) << ((base_pix + k) & 31U);
            uint8_t  b8  = 0U;
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                if ((planes[d] & bit) != 0U) {
                    b8 |= (uint8_t)(1U << d);
                }
            }
            res |= ((uint32_t)b8 << (k * 8U));
        }
        return res;
    }
    case FT_ADDR_MODE_16BIT: {
        uint32_t base_pix = (a27 & 15U) * 2U;
        uint32_t res      = 0U;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t bit = UINT32_C(1) << ((base_pix + k) & 31U);
            uint8_t  b8  = 0U;
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                if ((planes[d] & bit) != 0U) {
                    b8 |= (uint8_t)(1U << d);
                }
            }
            res |= ((uint32_t)b8 << (k * 16U));
        }
        return res;
    }
    case FT_ADDR_MODE_4BIT: {
        uint32_t base_pix = (a27 & 3U) * 8U;
        uint32_t plane_lo = ((a27 >> 24) & 1U) * 4U;
        uint32_t res      = 0U;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint32_t bit = UINT32_C(1) << ((base_pix + k) & 31U);
            uint32_t nib = 0U;
            for (uint32_t d = 0U; d < 4U; d++) {
                if ((planes[plane_lo + d] & bit) != 0U) {
                    nib |= (UINT32_C(1) << d);
                }
            }
            res |= (nib << (k * 4U));
        }
        return res;
    }
    case FT_ADDR_MODE_2BIT: {
        uint32_t base_pix = (a27 & 1U) * 16U;
        uint32_t plane_lo = ((a27 >> 23) & 3U) * 2U;
        uint32_t res      = 0U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint32_t bit = UINT32_C(1) << ((base_pix + k) & 31U);
            uint32_t p2  = 0U;
            if ((planes[plane_lo] & bit) != 0U) p2 |= 1U;
            if ((planes[plane_lo + 1U] & bit) != 0U) p2 |= 2U;
            res |= (p2 << (k * 2U));
        }
        return res;
    }
    default:
        return planes[0];
    }
}

static uint32_t ft_dp_addr_to_mem_word(uint32_t addr) {
    uint32_t mode = (addr >> 28) & 0x0FU;
    uint32_t a27  = addr & UINT32_C(0x07FFFFFF);
    switch (mode) {
    case FT_ADDR_MODE_PIXEL:
    case FT_ADDR_MODE_STRIP:
    case FT_ADDR_MODE_8BIT_COMP:
    case FT_ADDR_MODE_16BIT_COMP:
        return (a27 >> 5) & UINT32_C(0x0003FFFF);
    case FT_ADDR_MODE_16BIT:
        return (a27 >> 4) & UINT32_C(0x0003FFFF);
    case FT_ADDR_MODE_8BIT:
        return (a27 >> 3) & UINT32_C(0x0003FFFF);
    case FT_ADDR_MODE_4BIT:
        return (a27 >> 2) & UINT32_C(0x0003FFFF);
    case FT_ADDR_MODE_2BIT:
        return (a27 >> 1) & UINT32_C(0x0003FFFF);
    case FT_ADDR_MODE_PLANE:
    case FT_ADDR_MODE_FILL_EXPAND:
    case FT_ADDR_MODE_FILL_MASK:
    case FT_ADDR_MODE_FILL_INVERSE:
    default:
        return a27 & UINT32_C(0x0003FFFF);
    }
}

static void ft_dp_execute_cas_write(FrameThrowerCard *card, PhotonBoard *pb,
                                    uint32_t addr, uint32_t bus_data,
                                    uint8_t sub_op, uint8_t dp_addr_byte,
                                    bool auto_strip_last) {
    PhotonAsq     *asq  = &pb->asq;
    PhotonDpState *dp   = &pb->dp;
    uint32_t       mode = (addr >> 28) & 0x0FU;
    uint32_t       proc = ((addr >> 27) & 1U) ? 3U : 2U; /* ASQ processes 2 and 3 */
    uint32_t       a27  = addr & UINT32_C(0x07FFFFFF);
    uint32_t       word = ft_dp_addr_to_mem_word(addr);

    uint32_t dp_alu_reg = dp->dp_alu[proc];
    uint8_t  alu8       = (uint8_t)(dp_alu_reg & 0xFFU);
    uint32_t src_sel    = (dp_alu_reg & FT_DP_ALU_SRC_SEL_MASK) >> FT_DP_ALU_SRC_SEL_SHIFT;
    bool     bus_fill_b = (dp_alu_reg & FT_DP_ALU_BUS_FROM_FILL_B) != 0U;
    bool     mask_sel   = (dp_alu_reg & FT_DP_ALU_MASK_SEL) != 0U; /* 0=ext pin, 1=Mask FIFO */
    bool     dst_sel    = (dp_alu_reg & FT_DP_ALU_DST_SEL) != 0U;  /* 0=prev/VRAM, 1=Dst FIFO */
    bool     folded     = !ft_is_multiboard(card) && ((dp_alu_reg & FT_DP_ALU_FOLDED) != 0U);
    uint32_t pmask_reg  = dp->plane_mask[proc];
    uint32_t comp       = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    bool     mb         = ft_is_multiboard(card);
    uint8_t  plane_ena  = (uint8_t)(mb ? ((pmask_reg >> (comp * 8U)) & 0xFFU)
                                       : (pmask_reg & 0xFFU));
    /* Per-plane pixel write mask (used for folded mode where each 4 physical pixels map to R,G,B,A) */
    uint32_t folded_plane_pix_mask[FT_DP_PER_BOARD];
    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        if (folded) {
            uint32_t pm = 0U;
            if (((pmask_reg >> d) & 1U) != 0U)        pm |= UINT32_C(0x11111111);
            if (((pmask_reg >> (8U + d)) & 1U) != 0U) pm |= UINT32_C(0x22222222);
            if (((pmask_reg >> (16U + d)) & 1U) != 0U)pm |= UINT32_C(0x44444444);
            if (((pmask_reg >> (24U + d)) & 1U) != 0U)pm |= UINT32_C(0x88888888);
            folded_plane_pix_mask[d] = pm;
        } else {
            folded_plane_pix_mask[d] = (((plane_ena >> d) & 1U) != 0U) ? UINT32_C(0xFFFFFFFF) : 0U;
        }
    }

    /* Determine active pixel mask & per-plane bus data expansion */
    uint32_t pix_mask = UINT32_C(0xFFFFFFFF);
    uint32_t bus_planes[FT_DP_PER_BOARD];
    uint32_t eff_bus = bus_fill_b ? dp->fill_data_b[proc] : bus_data;

    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        if (bus_fill_b && folded) {
            uint32_t fv = 0U;
            if (((dp->fill_data_b[proc] >> d) & 1U) != 0U)         fv |= UINT32_C(0x11111111);
            if (((dp->fill_data_b[proc] >> (8U + d)) & 1U) != 0U)  fv |= UINT32_C(0x22222222);
            if (((dp->fill_data_b[proc] >> (16U + d)) & 1U) != 0U) fv |= UINT32_C(0x44444444);
            if (((dp->fill_data_b[proc] >> (24U + d)) & 1U) != 0U) fv |= UINT32_C(0x88888888);
            bus_planes[d] = fv;
        } else if (bus_fill_b) {
            uint32_t bit = (dp->fill_data_b[proc] >> ((mb ? comp * 8U : 0U) + d)) & 1U;
            bus_planes[d] = bit ? UINT32_C(0xFFFFFFFF) : 0U;
        } else {
            bus_planes[d] = eff_bus;
        }
    }

    switch (mode) {
    case FT_ADDR_MODE_PIXEL: {
        uint32_t pix = a27 & 31U;
        pix_mask     = UINT32_C(1) << pix;
        if (!bus_fill_b) {
            uint8_t c8 = (uint8_t)(mb ? ((eff_bus >> (comp * 8U)) & 0xFFU) : (eff_bus & 0xFFU));
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                bus_planes[d] = ((c8 >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
        }
        break;
    }
    case FT_ADDR_MODE_STRIP: {
        bool x_back   = (asq->addr_gen_ctrl & ASQ_AGC_X_BACKWARDS) != 0U;
        bool en_first = (sub_op & 2U) != 0U;
        bool en_last  = ((sub_op & 1U) != 0U) || auto_strip_last;
        pix_mask      = ft_dp_strip_pixel_mask(a27 & 31U, asq->addr_gen_last_edge,
                                               x_back, en_first, en_last);
        if (!bus_fill_b) {
            uint8_t c8 = (uint8_t)(mb ? ((eff_bus >> (comp * 8U)) & 0xFFU) : (eff_bus & 0xFFU));
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                bus_planes[d] = ((c8 >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
        }
        break;
    }
    case FT_ADDR_MODE_8BIT_COMP: {
        /* addr_gen_ctrl<23:22> selects the D-bus byte lane on this board's local bus;
         * each Photon board executes its own ASQ independently on its own 8 bitplanes. */
        uint32_t c_sel = (asq->addr_gen_ctrl & ASQ_AGC_COMP_MASK) >> ASQ_AGC_COMP_SHIFT;
        uint32_t pix   = a27 & 31U;
        pix_mask       = UINT32_C(1) << pix;
        if (!bus_fill_b) {
            uint8_t c8 = (uint8_t)((eff_bus >> ((c_sel & 3U) * 8U)) & 0xFFU);
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                bus_planes[d] = ((c8 >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
        }
        break;
    }
    case FT_ADDR_MODE_16BIT_COMP: {
        uint32_t c_sel = (asq->addr_gen_ctrl & ASQ_AGC_COMP_MASK) >> ASQ_AGC_COMP_SHIFT;
        uint32_t pix   = a27 & 31U;
        pix_mask       = UINT32_C(1) << pix;
        if (!bus_fill_b) {
            uint32_t h16 = (eff_bus >> (((c_sel >> 1) & 1U) * 16U)) & 0xFFFFU;
            uint8_t  c8  = (uint8_t)((mb && ((comp & 1U) != 0U)) ? (h16 >> 8) : (h16 & 0xFFU));
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                bus_planes[d] = ((c8 >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
        }
        break;
    }
    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = (a27 >> 22) & 31U;
        if (mb && (plane >> 3) != comp) {
            plane_ena = 0U;
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) folded_plane_pix_mask[d] = 0U;
        } else {
            uint8_t keep = (uint8_t)(1U << (plane & 7U));
            plane_ena &= keep;
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                if (d != (plane & 7U)) folded_plane_pix_mask[d] = 0U;
            }
        }
        break;
    }
    case FT_ADDR_MODE_8BIT: {
        uint32_t base_pix = (a27 & 7U) * 4U;
        pix_mask          = UINT32_C(0x0000000F) << base_pix;
        if (mb) {
            uint32_t c_sel = (a27 >> 25) & 3U;
            if (c_sel != comp) {
                plane_ena = 0U;
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) folded_plane_pix_mask[d] = 0U;
            }
        }
        if (!bus_fill_b) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 4U; k++) {
                    uint8_t byte = (uint8_t)((eff_bus >> (k * 8U)) & 0xFFU);
                    if (((byte >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                bus_planes[d] = w;
            }
        }
        break;
    }
    case FT_ADDR_MODE_16BIT: {
        uint32_t base_pix = (a27 & 15U) * 2U;
        pix_mask          = UINT32_C(0x00000003) << base_pix;
        if (!bus_fill_b) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 2U; k++) {
                    uint32_t h16  = (eff_bus >> (k * 16U)) & 0xFFFFU;
                    uint8_t  byte = (uint8_t)(((comp & 1U) != 0U) ? (h16 >> 8) : (h16 & 0xFFU));
                    if (((byte >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                bus_planes[d] = w;
            }
        }
        break;
    }
    case FT_ADDR_MODE_4BIT: {
        uint32_t base_pix = (a27 & 3U) * 8U;
        uint32_t plane_lo = ((a27 >> 24) & 1U) * 4U;
        pix_mask          = UINT32_C(0x000000FF) << base_pix;
        plane_ena        &= (uint8_t)(0x0FU << plane_lo);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (d < plane_lo || d >= plane_lo + 4U) folded_plane_pix_mask[d] = 0U;
        }
        if (!bus_fill_b) {
            for (uint32_t d = 0U; d < 4U; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 8U; k++) {
                    uint32_t nib = (eff_bus >> (k * 4U)) & 0x0FU;
                    if (((nib >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                bus_planes[plane_lo + d] = w;
            }
        }
        break;
    }
    case FT_ADDR_MODE_2BIT: {
        uint32_t base_pix = (a27 & 1U) * 16U;
        uint32_t plane_lo = ((a27 >> 23) & 3U) * 2U;
        pix_mask          = UINT32_C(0x0000FFFF) << base_pix;
        plane_ena        &= (uint8_t)(0x03U << plane_lo);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (d < plane_lo || d >= plane_lo + 2U) folded_plane_pix_mask[d] = 0U;
        }
        if (!bus_fill_b) {
            for (uint32_t d = 0U; d < 2U; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 16U; k++) {
                    uint32_t p2 = (eff_bus >> (k * 2U)) & 0x03U;
                    if (((p2 >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                bus_planes[plane_lo + d] = w;
            }
        }
        break;
    }
    case FT_ADDR_MODE_FILL_EXPAND:
    case FT_ADDR_MODE_FILL_MASK:
    case FT_ADDR_MODE_FILL_INVERSE: {
        uint32_t fill_bits = bus_data;
        if (folded) {
            /* dp §7.10: select byte (a27 & 3) and replicate each of its 8 bits 4x */
            uint8_t  b8  = (uint8_t)((bus_data >> ((a27 & 3U) * 8U)) & 0xFFU);
            uint32_t exp = 0U;
            for (uint32_t k = 0U; k < 8U; k++) {
                if (((b8 >> k) & 1U) != 0U) {
                    exp |= (UINT32_C(0x0F) << (k * 4U));
                }
            }
            fill_bits = exp;
        }
        if (mode == FT_ADDR_MODE_FILL_MASK) {
            pix_mask = fill_bits;
        } else if (mode == FT_ADDR_MODE_FILL_INVERSE) {
            pix_mask = ~fill_bits;
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            uint32_t fa = 0U;
            uint32_t fb = 0U;
            if (folded) {
                if (((dp->fill_data_a[proc] >> d) & 1U) != 0U)         fa |= UINT32_C(0x11111111);
                if (((dp->fill_data_a[proc] >> (8U + d)) & 1U) != 0U)  fa |= UINT32_C(0x22222222);
                if (((dp->fill_data_a[proc] >> (16U + d)) & 1U) != 0U) fa |= UINT32_C(0x44444444);
                if (((dp->fill_data_a[proc] >> (24U + d)) & 1U) != 0U) fa |= UINT32_C(0x88888888);
                if (((dp->fill_data_b[proc] >> d) & 1U) != 0U)         fb |= UINT32_C(0x11111111);
                if (((dp->fill_data_b[proc] >> (8U + d)) & 1U) != 0U)  fb |= UINT32_C(0x22222222);
                if (((dp->fill_data_b[proc] >> (16U + d)) & 1U) != 0U) fb |= UINT32_C(0x44444444);
                if (((dp->fill_data_b[proc] >> (24U + d)) & 1U) != 0U) fb |= UINT32_C(0x88888888);
            } else {
                uint32_t shift = mb ? (comp * 8U + d) : d;
                fa = ((dp->fill_data_a[proc] >> shift) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                fb = ((dp->fill_data_b[proc] >> shift) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
            if (mode == FT_ADDR_MODE_FILL_EXPAND) {
                bus_planes[d] = (fa & fill_bits) | (fb & ~fill_bits);
            } else {
                bus_planes[d] = fa;
            }
        }
        break;
    }
    default:
        break;
    }

    uint32_t old_planes[FT_DP_PER_BOARD];
    uint32_t new_planes[FT_DP_PER_BOARD];
    /* Skip full VRAM read + transpose when overwriting all 32 pixels across all 8 planes
     * and the ALU truth table is independent of old D (e.g. 0x55 SETA, 0x00, 0xFF, 0xAA)
     * or D comes from Dst FIFO (dst_sel == 1). */
    bool overwrite_all = (pix_mask == UINT32_C(0xFFFFFFFF)) &&
                         (plane_ena == 0xFFU) &&
                         !folded &&
                         (dst_sel || (((alu8 ^ (alu8 >> 2)) & 0x33U) == 0U));
    if (!overwrite_all) {
        ft_dp_read_vram_word(pb, word, old_planes);
    }

    bool     ram_mode = (dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U;
    uint8_t  src_idx  = ram_mode ? ((dp_addr_byte >> 5) & 7U) : (dp->src_rd_ptr & 7U);
    uint8_t  msk_idx  = ram_mode ? ((dp_addr_byte >> 5) & 7U) : (dp->mask_rd_ptr & 7U);
    uint8_t  dst_idx  = ram_mode ? ((dp_addr_byte >> 5) & 7U) : (dp->dst_rd_ptr & 7U);

    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        uint32_t s_word = 0U;
        switch (src_sel) {
        case 0U: s_word = bus_planes[d]; break;
        case 1U: s_word = 0U; break; /* Framegrabber serial input */
        case 2U: s_word = ft_dp_draw_data_bit(dp, d) ? UINT32_C(0xFFFFFFFF) : 0U; break;
        case 3U:
        default: s_word = dp->src_fifo[d][src_idx]; break;
        }

        /* dp §7.4: MASK-SEL<11>: 0 = external mask pin, 1 = Mask RAM/FIFO */
        uint32_t m_word = mask_sel
                              ? dp->mask_fifo[d][msk_idx]
                              : (((dp->ext_mask_reg >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U);
        uint32_t d_word = dst_sel ? dp->dst_fifo[d][dst_idx]
                                  : (overwrite_all ? 0U : old_planes[d]);

        uint32_t alu_out = ft_alu3_eval(alu8, s_word, d_word, m_word);
        if (overwrite_all) {
            new_planes[d] = alu_out;
        } else {
            uint32_t wmask = pix_mask & folded_plane_pix_mask[d];
            new_planes[d]  = (old_planes[d] & ~wmask) | (alu_out & wmask);
        }
    }

    ft_dp_write_vram_word(card, pb, word, new_planes, pix_mask, 0xFFU);

    /* Optional post-write FIFO/RAM pops from uMEM/DP<3:2> */
    bool pop_sd  = (sub_op & 8U) != 0U;
    bool pop_msk = (sub_op & 4U) != 0U;
    if (pop_sd || pop_msk) {
        if (!dp->row_open) {
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_POP_DURING_RAS, sub_op);
            dp->row_open = true;
        }
        ft_dp_check_pop_timing(card, pb, pop_sd, pop_msk, dp_addr_byte, sub_op);
        ft_dp_pop_to_pix_buf(dp, pop_sd, pop_msk, dp_addr_byte);
    }
}

static void ft_dp_execute_umem_dp(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint8_t mem_dp, uint32_t mem_addr,
                                  uint8_t dp_addr_byte, uint32_t bus_data,
                                  bool u_dp_agen, bool auto_strip_last,
                                  bool *out_was_cas_rd, bool *out_was_cas_wr) {
    PhotonAsq     *asq = &pb->asq;
    PhotonDpState *dp  = &pb->dp;
    uint8_t        grp = (mem_dp >> 4) & 3U;
    uint8_t        sub = mem_dp & 0x0FU;

    *out_was_cas_rd = false;
    *out_was_cas_wr = false;

    if (grp == 0U) {
        /* Miscellaneous display memory & DP control */
        switch (sub) {
        case 0U: /* nop */
            break;
        case 1U: /* Write DP Register */
            ft_dp_reg_write_board(card, pb->slot, dp_addr_byte & 0x3FU, bus_data, true);
            break;
        case 2U: { /* Read DP Register (+3 cyc) */
            uint32_t rv = ft_dp_reg_read_board(card, pb->slot, dp_addr_byte & 0x3FU);
            ft_asq_read_pipe_enqueue(card, pb, rv, 3U, false);
            asq->last_mem_dp_read_cycle = asq->cycle_count;
            break;
        }
        case 3U: /* RAS for Read */
        case 4U: /* RAS for Write */
            dp->open_row_addr = mem_addr;
            dp->open_row_mode = (uint8_t)((mem_addr >> 28) & 0x0FU);
            dp->open_row_proc = (uint8_t)(((mem_addr >> 27) & 1U) ? 3U : 2U);
            dp->row_open      = true;
            if (u_dp_agen) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_DP_ADDR_GEN_DURING_RAS, mem_dp);
            }
            break;
        case 5U: /* Precharge */
            dp->row_open = false;
            break;
        case 6U: { /* Reset Src FIFO & Src pixel path elastic buffer */
            if (ft_dp_any_recent_push(dp->src_push_valid, dp->src_push_cyc, asq->cycle_count)) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_FIFO_PUSH_POP_TIMING, sub);
            }
            uint8_t init_rd      = ((dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U) ? 0U : 1U;
            dp->src_wr_ptr       = 0U;
            dp->src_rd_ptr       = 0U;
            dp->src_count        = 0U;
            dp->src_push_valid   = 0U;
            dp->src_ignore_first = (dp->src_shift & (1U << 6)) != 0U;
            memset(dp->pix_buf_src, 0, sizeof(dp->pix_buf_src));
            dp->pix_buf_src_rd   = init_rd;
            dp->pix_buf_src_wr   = 0U;
            dp->pix_buf_src_cnt  = 0U;
            dp->pix_out_src      = 0U;
            break;
        }
        case 7U: { /* Reset Mask FIFO & Mask pixel path elastic buffer */
            if (ft_dp_any_recent_push(dp->mask_push_valid, dp->mask_push_cyc, asq->cycle_count)) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_FIFO_PUSH_POP_TIMING, sub);
            }
            uint8_t init_rd       = ((dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U) ? 0U : 1U;
            dp->mask_wr_ptr       = 0U;
            dp->mask_rd_ptr       = 0U;
            dp->mask_count        = 0U;
            dp->mask_push_valid   = 0U;
            dp->mask_ignore_first = (dp->mask_shift & (1U << 6)) != 0U;
            memset(dp->pix_buf_mask, 0, sizeof(dp->pix_buf_mask));
            dp->pix_buf_mask_rd   = init_rd;
            dp->pix_buf_mask_wr   = 0U;
            dp->pix_buf_mask_cnt  = 0U;
            dp->pix_out_mask      = 0U;
            break;
        }
        case 8U: { /* Reset Dst FIFO (#o10) & Dst pixel path elastic buffer */
            if (ft_dp_any_recent_push(dp->dst_push_valid, dp->dst_push_cyc, asq->cycle_count)) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_FIFO_PUSH_POP_TIMING, sub);
            }
            uint8_t init_rd     = ((dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U) ? 0U : 1U;
            dp->dst_wr_ptr      = 0U;
            dp->dst_rd_ptr      = 0U;
            dp->dst_count       = 0U;
            dp->dst_push_valid  = 0U;
            memset(dp->pix_buf_dst, 0, sizeof(dp->pix_buf_dst));
            dp->pix_buf_dst_rd  = init_rd;
            dp->pix_buf_dst_wr  = 0U;
            dp->pix_buf_dst_cnt = 0U;
            dp->pix_out_dst     = 0U;
            break;
        }
        case 9U: { /* Reset All FIFOs (#o11) & all pixel path elastic buffers */
            if (ft_dp_any_recent_push(dp->src_push_valid, dp->src_push_cyc, asq->cycle_count) ||
                ft_dp_any_recent_push(dp->mask_push_valid, dp->mask_push_cyc, asq->cycle_count) ||
                ft_dp_any_recent_push(dp->dst_push_valid, dp->dst_push_cyc, asq->cycle_count)) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_FIFO_PUSH_POP_TIMING, sub);
            }
            uint8_t init_rd       = ((dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U) ? 0U : 1U;
            dp->src_wr_ptr        = 0U;
            dp->src_rd_ptr        = 0U;
            dp->src_count         = 0U;
            dp->src_push_valid    = 0U;
            dp->mask_wr_ptr       = 0U;
            dp->mask_rd_ptr       = 0U;
            dp->mask_count        = 0U;
            dp->mask_push_valid   = 0U;
            dp->dst_wr_ptr        = 0U;
            dp->dst_rd_ptr        = 0U;
            dp->dst_count         = 0U;
            dp->dst_push_valid    = 0U;
            dp->src_ignore_first  = (dp->src_shift & (1U << 6)) != 0U;
            dp->mask_ignore_first = (dp->mask_shift & (1U << 6)) != 0U;
            memset(dp->pix_buf_src, 0, sizeof(dp->pix_buf_src));
            dp->pix_buf_src_rd    = init_rd;
            dp->pix_buf_src_wr    = 0U;
            dp->pix_buf_src_cnt   = 0U;
            dp->pix_out_src       = 0U;
            memset(dp->pix_buf_mask, 0, sizeof(dp->pix_buf_mask));
            dp->pix_buf_mask_rd   = init_rd;
            dp->pix_buf_mask_wr   = 0U;
            dp->pix_buf_mask_cnt  = 0U;
            dp->pix_out_mask      = 0U;
            memset(dp->pix_buf_dst, 0, sizeof(dp->pix_buf_dst));
            dp->pix_buf_dst_rd    = init_rd;
            dp->pix_buf_dst_wr    = 0U;
            dp->pix_buf_dst_cnt   = 0U;
            dp->pix_out_dst       = 0U;
            break;
        }
        case 10U: /* Pop Src & Dst (#o12) */
            ft_dp_check_pop_timing(card, pb, true, false, dp_addr_byte, sub);
            ft_dp_pop_to_pix_buf(dp, true, false, dp_addr_byte);
            break;
        case 11U: /* Pop Mask (#o13) */
            ft_dp_check_pop_timing(card, pb, false, true, dp_addr_byte, sub);
            ft_dp_pop_to_pix_buf(dp, false, true, dp_addr_byte);
            break;
        case 12U: /* Pop All (#o14) */
            ft_dp_check_pop_timing(card, pb, true, true, dp_addr_byte, sub);
            ft_dp_pop_to_pix_buf(dp, true, true, dp_addr_byte);
            break;
        default:
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_UNDECODED_BANK1_OP, mem_dp);
            break;
        }
    } else if (grp == 1U) {
        /* Explicit-RAS (#o20..#o37): <3>=CAS, <2>=WE/WB, <1>=DT/OE.
         * Shift-register transfers (#o22/#o32) reload VDRAM serial shift registers
         * for video scanout; planar VRAM already holds the authentic pixel data. */
        dp->open_row_addr = mem_addr;
        dp->row_open      = true;
        if (u_dp_agen) {
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_DP_ADDR_GEN_DURING_RAS, mem_dp);
        }
    } else if (grp == 2U) {
        /* CAS-read (#o40..#o57) */
        *out_was_cas_rd = true;
        uint32_t word = ft_dp_addr_to_mem_word(mem_addr);
        uint32_t planes[FT_DP_PER_BOARD];
        ft_dp_read_vram_word(pb, word, planes);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            dp->prev_read[d] = planes[d];
        }

        if (sub == 1U) {
            /* Push Src FIFO via 64->32 funnel barrel shifter (6-bit shift <5:0>) */
            uint32_t rot = dp->src_shift & 63U;
            if (dp->src_ignore_first) {
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                    dp->src_saved[d] = planes[d];
                }
                dp->src_ignore_first = false;
            } else {
                uint8_t idx = dp->src_wr_ptr & 7U;
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                    dp->src_fifo[d][idx] = ft_dp_funnel_shift(dp->src_saved[d], planes[d], rot);
                    dp->src_saved[d]     = planes[d];
                }
                dp->src_push_cyc[idx] = asq->cycle_count;
                dp->src_push_valid   |= (uint8_t)(1U << idx);
                dp->src_wr_ptr = (uint8_t)((dp->src_wr_ptr + 1U) & 7U);
                if (dp->src_count < FT_DP_FIFO_DEPTH) {
                    dp->src_count++;
                }
            }
            dp->last_src_push_cycle = asq->cycle_count;
        } else if (sub == 2U) {
            /* Push Mask FIFO via 64->32 funnel barrel shifter (6-bit shift <5:0>) */
            uint32_t rot = dp->mask_shift & 63U;
            if (dp->mask_ignore_first) {
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                    dp->mask_saved[d] = planes[d];
                }
                dp->mask_ignore_first = false;
            } else {
                uint8_t idx = dp->mask_wr_ptr & 7U;
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                    dp->mask_fifo[d][idx] = ft_dp_funnel_shift(dp->mask_saved[d], planes[d], rot);
                    dp->mask_saved[d]     = planes[d];
                }
                dp->mask_push_cyc[idx] = asq->cycle_count;
                dp->mask_push_valid   |= (uint8_t)(1U << idx);
                dp->mask_wr_ptr = (uint8_t)((dp->mask_wr_ptr + 1U) & 7U);
                if (dp->mask_count < FT_DP_FIFO_DEPTH) {
                    dp->mask_count++;
                }
            }
            dp->last_mask_push_cycle = asq->cycle_count;
        } else if (sub == 3U) {
            /* Push Dst FIFO directly */
            uint8_t idx = dp->dst_wr_ptr & 7U;
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                dp->dst_fifo[d][idx] = planes[d];
            }
            dp->dst_push_cyc[idx] = asq->cycle_count;
            dp->dst_push_valid   |= (uint8_t)(1U << idx);
            dp->dst_wr_ptr = (uint8_t)((dp->dst_wr_ptr + 1U) & 7U);
            if (dp->dst_count < FT_DP_FIFO_DEPTH) {
                dp->dst_count++;
            }
            dp->last_dst_push_cycle = asq->cycle_count;
        } else if (sub >= 8U) {
            /* CAS-read Drive Bus (+3 cycles into active read_fifo) */
            uint32_t dp_mem_addr = mem_addr;
            if (u_dp_agen) {
                /* pixel §13.6: uDP-ADDR-GEN supplies low DP pixel-select bits on non-RAS cycles */
                dp_mem_addr = (mem_addr & ~UINT32_C(0x1F)) | (uint32_t)(dp_addr_byte & 0x1FU);
            }
            uint32_t bus_val = ft_dp_cas_read_bus(card, pb, dp_mem_addr, planes);
            ft_asq_read_pipe_enqueue(card, pb, bus_val, 3U, false);
            asq->last_mem_dp_read_cycle = asq->cycle_count;
        } else {
            ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                             FT_HAZARD_UNDECODED_BANK1_OP, mem_dp);
        }
    } else {
        /* Group 3: CAS-write (#o60..#o77) */
        *out_was_cas_wr = true;
        uint32_t dp_mem_addr = mem_addr;
        if (u_dp_agen) {
            dp_mem_addr = (mem_addr & ~UINT32_C(0x1F)) | (uint32_t)(dp_addr_byte & 0x1FU);
        }
        ft_dp_execute_cas_write(card, pb, dp_mem_addr, bus_data, sub, dp_addr_byte, auto_strip_last);
    }
}

/* ========================================================================== *
 * 8. Weitek XL-8137 IPU 24-Bit Operation Execution                           *
 * ========================================================================== */

typedef struct FtIpuResult {
    uint32_t result;
    uint32_t ad_val;
    bool     ad_driven;
    bool     cond;
    bool     is_cop;
    bool     fpcn;
} FtIpuResult;

static bool ft_asq_eval_fpcn(const FrameThrowerCard *card, const PhotonBoard *pb,
                             uint32_t fpcn_sel) {
    switch (fpcn_sel & 3U) {
    case 0U: return ft_p3_rx_ready(card, pb->slot);              /* P3 RX non-empty */
    case 1U: return ft_p3_tx_ready(card, pb->slot);              /* P3 TX ready */
    case 2U: return (pb->asq.diff_acc & 0x8000U) != 0U;          /* Diff Engine sign */
    case 3U: return (pb->fpu != NULL) ? ft_fpu_coint(pb->fpu) : false; /* FPU COINT */
    default: return false;
    }
}

static uint32_t ft_xl8137_prienc(uint32_t v) {
    if (v == 0U) {
        return 32U;
    }
    uint32_t n = 0U;
    while ((v & UINT32_C(0x80000000)) == 0U) {
        n++;
        v <<= 1;
    }
    return n;
}

static uint32_t ft_xl8137_pexch(uint32_t v, uint32_t p) {
    if ((p & 16U) != 0U) {
        v = ((v & UINT32_C(0x0000FFFF)) << 16) | ((v & UINT32_C(0xFFFF0000)) >> 16);
    }
    if ((p & 8U) != 0U) {
        v = ((v & UINT32_C(0x00FF00FF)) << 8) | ((v & UINT32_C(0xFF00FF00)) >> 8);
    }
    if ((p & 4U) != 0U) {
        v = ((v & UINT32_C(0x0F0F0F0F)) << 4) | ((v & UINT32_C(0xF0F0F0F0)) >> 4);
    }
    if ((p & 2U) != 0U) {
        v = ((v & UINT32_C(0x33333333)) << 2) | ((v & UINT32_C(0xCCCCCCCC)) >> 2);
    }
    if ((p & 1U) != 0U) {
        v = ((v & UINT32_C(0x55555555)) << 1) | ((v & UINT32_C(0xAAAAAAAA)) >> 1);
    }
    return v;
}

static uint32_t ft_xl8137_field_dep_mrg(uint32_t ra_val, uint32_t rb_val,
                                        uint32_t shf, uint32_t len_raw, bool merge) {
    uint32_t l = (len_raw == 0U) ? 32U : len_raw;
    shf &= 31U;
    if (shf + l > 32U) {
        l = 32U - shf;
    }
    uint32_t mask = (l >= 32U) ? UINT32_C(0xFFFFFFFF) : ((UINT32_C(1) << l) - 1U);
    uint32_t ins  = (rb_val & mask) << shf;
    if (!merge) {
        return ins;
    }
    return (ra_val & ~(mask << shf)) | ins;
}

static uint32_t ft_xl8137_field_ext(uint32_t rb_val, uint32_t shf, uint32_t len_raw) {
    uint32_t l = (len_raw == 0U) ? 32U : len_raw;
    shf &= 31U;
    /* XL-8237 p.21: arithmetic right-shift by shf, then mask to l bits.
     * If shf + l > 32, sign bits from arithmetic shift fill the upper bits;
     * if shf + l <= 32, upper bits are zero-filled. */
    uint32_t shifted = (uint32_t)((int32_t)rb_val >> (int32_t)shf);
    if (l >= 32U) {
        return shifted;
    }
    return shifted & ((UINT32_C(1) << l) - 1U);
}

static void ft_xl8137_exec(const FrameThrowerCard *card, PhotonBoard *pb,
                           uint32_t op24, FtIpuResult *out) {
    PhotonAsq *asq  = &pb->asq;
    uint32_t   top3 = (op24 >> 21) & 7U;
    uint32_t   ra   = (op24 >> 16) & 31U;
    uint32_t   f2   = (op24 >> 11) & 31U;
    uint32_t   rb   = op24 & 31U;

    out->result    = 0U;
    out->ad_val    = asq->adr;
    out->ad_driven = false;
    out->cond      = false;
    out->is_cop    = false;
    out->fpcn      = false;

    switch (top3) {
    case 0U: { /* Deposit / Merge */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     merge = ((op24 >> 5) & 1U) != 0U;
        uint32_t res   = ft_xl8137_field_dep_mrg(ft_asq_reg_read(asq, ra),
                                                 ft_asq_reg_read(asq, rb), shf, f2, merge);
        ft_asq_reg_write(asq, ra, res);
        out->result = res;
        out->cond   = (res != 0U);
        break;
    }
    case 1U: { /* Extract / Merge Immediate */
        uint32_t shf   = (op24 >> 6) & 31U;
        bool     imm_p = ((op24 >> 5) & 1U) != 0U;
        uint32_t res;
        if (!imm_p) {
            res = ft_xl8137_field_ext(ft_asq_reg_read(asq, rb), shf, f2);
        } else {
            uint32_t imm = (uint32_t)ft_sext32(rb, 5U);
            res          = ft_xl8137_field_dep_mrg(ft_asq_reg_read(asq, ra), imm, shf, f2, true);
        }
        ft_asq_reg_write(asq, ra, res);
        out->result = res;
        out->cond   = (res != 0U);
        break;
    }
    case 2U: { /* ldhi ra, imm16 (sign-extended) */
        uint32_t res = (uint32_t)ft_sext32(op24 & 0xFFFFU, 16U);
        ft_asq_reg_write(asq, ra, res);
        out->result = res;
        out->cond   = (res != 0U);
        break;
    }
    case 3U: { /* mhwhi ra, imm16 */
        uint32_t cur = ft_asq_reg_read(asq, ra);
        uint32_t res = ((op24 & 0xFFFFU) << 16) | (cur & 0xFFFFU);
        ft_asq_reg_write(asq, ra, res);
        out->result = res;
        out->cond   = (res != 0U);
        break;
    }
    case 4U: { /* Dynamic Field (bits 10..8 == 7) OR Arithmetic */
        if (((op24 >> 8) & 7U) == 7U) {
            uint32_t ext = (op24 >> 5) & 7U;
            uint32_t shf = asq->sar & 31U;
            uint32_t len = ((ext & 1U) != 0U) ? (asq->flr & 31U) : f2;
            uint32_t res = 0U;
            if (ext <= 1U) {
                res = ft_xl8137_field_dep_mrg(0U, ft_asq_reg_read(asq, rb), shf, len, false);
            } else if (ext <= 3U) {
                res = ft_xl8137_field_dep_mrg(ft_asq_reg_read(asq, ra),
                                              ft_asq_reg_read(asq, rb), shf, len, true);
            } else if (ext <= 5U) {
                res = ft_xl8137_field_ext(ft_asq_reg_read(asq, rb), shf, len);
            }
            ft_asq_reg_write(asq, ra, res);
            out->result = res;
            out->cond   = (res != 0U);
        } else {
            /* Arithmetic instructions (XL-8237 p.15-17) */
            uint32_t ext      = (op24 >> 7) & 0x0FU;
            uint32_t cn       = (op24 >> 5) & 3U;
            uint32_t a_val    = ft_asq_reg_read(asq, ra);
            uint32_t b_val    = ft_asq_reg_read(asq, rb);
            uint32_t imm      = (uint32_t)ft_sext32(rb, 5U);
            uint32_t c_in_old = (asq->psr & XL8137_PSR_C) ? 1U : 0U;
            uint32_t op_l     = 0U;
            uint32_t op_r     = 0U;
            uint32_t cin      = 0U;
            bool     is_sub   = false;
            bool     upd_c    = false;
            bool     is_uns   = ((ext & 0x0CU) == 0U);

            switch (ext) {
            case 0x0U: /* addu */   op_l = a_val; op_r = b_val; cin = 0U;       upd_c = true;  break;
            case 0x1U: /* subu */   op_l = b_val; op_r = ~a_val; cin = 1U;      upd_c = true;  is_sub = true; break;
            case 0x2U: /* addcu */  op_l = a_val; op_r = b_val; cin = c_in_old; upd_c = true;  break;
            case 0x3U: /* subbu */  op_l = b_val; op_r = ~a_val; cin = c_in_old;upd_c = true;  is_sub = true; break;
            case 0x4U: /* addi */   op_l = a_val; op_r = imm;   cin = 0U;       upd_c = false; break;
            case 0x5U: /* rsubi */  op_l = imm;   op_r = ~a_val; cin = 1U;      upd_c = false; is_sub = true; break;
            case 0x6U: /* add */    op_l = a_val; op_r = b_val; cin = 0U;       upd_c = false; break;
            case 0x7U: /* sub */    op_l = b_val; op_r = ~a_val; cin = 1U;      upd_c = false; is_sub = true; break;
            case 0x8U: /* addc0 */  op_l = a_val; op_r = b_val; cin = 0U;       upd_c = true;  break;
            case 0x9U: /* subc0 */  op_l = b_val; op_r = ~a_val; cin = 1U;      upd_c = true;  is_sub = true; break;
            case 0xAU: /* addc */   op_l = a_val; op_r = b_val; cin = c_in_old; upd_c = true;  break;
            case 0xBU: /* subb */   op_l = b_val; op_r = ~a_val; cin = c_in_old;upd_c = true;  is_sub = true; break;
            case 0xCU: /* addic */  op_l = a_val; op_r = imm;   cin = 0U;       upd_c = true;  break;
            case 0xDU: /* rsubic */ op_l = imm;   op_r = ~a_val; cin = 1U;      upd_c = true;  is_sub = true; break;
            default:                op_l = a_val; op_r = b_val; cin = 0U;       upd_c = false; break;
            }

            uint64_t sum64 = (uint64_t)op_l + (uint64_t)op_r + (uint64_t)cin;
            uint32_t res   = (uint32_t)(sum64 & UINT64_C(0xFFFFFFFF));
            uint32_t c32   = (uint32_t)((sum64 >> 32) & 1U);
            uint32_t c31   = ((op_l & UINT32_C(0x7FFFFFFF)) +
                              (op_r & UINT32_C(0x7FFFFFFF)) + cin) >> 31;

            if (upd_c) {
                if (c32 != 0U) {
                    asq->psr |= XL8137_PSR_C;
                } else {
                    asq->psr &= ~XL8137_PSR_C;
                }
            }
            ft_asq_reg_write(asq, f2, res);
            out->result = res;

            if (is_uns) {
                bool usovf = ((is_sub ? 1U : 0U) ^ c32) != 0U;
                bool ge    = (!is_sub) || (c32 != 0U);
                bool ne    = (res != 0U) || usovf;
                switch (cn) {
                case 0U: out->cond = ne; break;
                case 1U: out->cond = ge; break;
                case 2U: out->cond = usovf; break;
                case 3U: out->cond = ne && ge; break;
                default: break;
                }
            } else {
                bool tcovf = (c32 ^ c31) != 0U;
                bool sign  = (res >> 31) != 0U;
                bool ge    = (sign == tcovf);
                bool ne    = (res != 0U) || tcovf;
                switch (cn) {
                case 0U: out->cond = ne; break;
                case 1U: out->cond = ge; break;
                case 2U: out->cond = tcovf; break;
                case 3U: out->cond = ne && ge; break;
                default: break;
                }
            }
        }
        break;
    }
    case 5U: { /* Add Immediate 10 (bit10=1) OR Logical (bit10=0) */
        if (((op24 >> 10) & 1U) != 0U) {
            uint32_t a_val = ft_asq_reg_read(asq, ra);
            uint32_t imm10 = (uint32_t)ft_sext32(op24 & 0x3FFU, 10U);
            uint32_t res   = a_val + imm10;
            ft_asq_reg_write(asq, f2, res);
            out->result = res;
            out->cond   = (res != 0U);
        } else {
            uint32_t ext   = (op24 >> 6) & 0x0FU;
            bool     bnz   = ((op24 >> 5) & 1U) != 0U;
            uint32_t a_val = ft_asq_reg_read(asq, ra);
            uint32_t b_val = ft_asq_reg_read(asq, rb);
            uint32_t res   = 0U;
            switch (ext) {
            case 0xFU: res = 0U; break;
            case 0xEU: res = a_val & b_val; break;
            case 0xDU: res = a_val & (~b_val); break;
            case 0xCU: res = a_val; break;
            case 0xBU: res = (~a_val) & b_val; break;
            case 0xAU: res = b_val; break;
            case 0x9U: res = a_val ^ b_val; break;
            case 0x8U: res = a_val | b_val; break;
            case 0x7U: res = (~a_val) & (~b_val); break;
            case 0x6U: res = ~(a_val ^ b_val); break;
            case 0x5U: res = ~b_val; break;
            case 0x4U: res = a_val | (~b_val); break;
            case 0x3U: res = ~a_val; break;
            case 0x2U: res = (~a_val) | b_val; break;
            case 0x1U: res = (~a_val) | (~b_val); break;
            case 0x0U: res = UINT32_C(0xFFFFFFFF); break;
            default:   break;
            }
            ft_asq_reg_write(asq, f2, res);
            out->result = res;
            if (!bnz) {
                out->cond = (res != 0U);
            } else {
                out->cond = ((res & UINT32_C(0xFF000000)) != 0U) &&
                            ((res & UINT32_C(0x00FF0000)) != 0U) &&
                            ((res & UINT32_C(0x0000FF00)) != 0U) &&
                            ((res & UINT32_C(0x000000FF)) != 0U);
            }
        }
        break;
    }
    case 6U: { /* Load/Store Address with Signed 16-bit Displacement */
        uint32_t a_val  = ft_asq_reg_read(asq, ra);
        uint32_t disp16 = (uint32_t)ft_sext32(op24 & 0xFFFFU, 16U);
        uint64_t sum64  = (uint64_t)a_val + (uint64_t)disp16;
        uint32_t res    = (uint32_t)(sum64 & UINT64_C(0xFFFFFFFF));
        bool     usovf  = ((sum64 >> 32) & 1U) != 0U;
        asq->adr       = res;
        asq->ad_reg    = res;
        out->result    = res;
        out->ad_val    = res;
        out->ad_driven = true;
        out->cond      = ((op24 & 0x8000U) == 0U) ? usovf : !usovf;
        break;
    }
    case 7U: {
        if (((op24 >> 10) & 1U) == 0U) {
            /* Coprocessor / Photon 4-way FPCN Mux (uCBUS<20:19>) */
            out->is_cop = true;
            out->fpcn   = ft_asq_eval_fpcn(card, pb, (op24 >> 19) & 3U);
        } else if (((op24 >> 7) & 0x0FU) == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            if (sub == 0U) {
                /* Byte Align for Load / Store */
                bool     st_p  = ((op24 >> 14) & 1U) != 0U;
                bool     raw_e = ((op24 >> 15) & 1U) != 0U;
                bool     sgn   = ((op24 >> 13) & 1U) != 0U;
                uint32_t siz   = (op24 >> 11) & 3U;
                uint32_t a_sh  = (asq->adr & 3U) * 8U;
                uint32_t nbits = (siz + 1U) * 8U;
                uint32_t b_val = ft_asq_reg_read(asq, rb);
                if (!st_p) {
                    uint32_t v = b_val >> a_sh;
                    uint32_t res;
                    if (nbits >= 32U) {
                        res = v;
                    } else if (sgn) {
                        res = (uint32_t)ft_sext32(v, nbits);
                    } else {
                        res = v & ((UINT32_C(1) << nbits) - 1U);
                    }
                    ft_asq_reg_write(asq, ra, res);
                    out->result = res;
                } else {
                    if (raw_e) {
                        out->result = ft_asq_reg_read(asq, ra);
                    } else {
                        uint32_t mask = (nbits >= 32U) ? UINT32_C(0xFFFFFFFF)
                                                       : ((UINT32_C(1) << nbits) - 1U);
                        out->result   = (b_val & mask) << a_sh;
                        if (nbits >= 32U) {
                            out->cond = true;
                        } else if (!sgn) {
                            out->cond = ((b_val >> nbits) == 0U);
                        } else {
                            uint32_t hi   = b_val >> nbits;
                            uint32_t sbit = (b_val >> (nbits - 1U)) & 1U;
                            uint32_t exp  = sbit ? ((UINT32_C(1) << (32U - nbits)) - 1U) : 0U;
                            out->cond     = (hi == exp);
                        }
                    }
                }
            } else if (sub == 1U) {
                /* Bitwise Merge: rc = (ra & ~al) | (rb & al) */
                uint32_t res = (ft_asq_reg_read(asq, ra) & ~asq->al) |
                               (ft_asq_reg_read(asq, rb) & asq->al);
                ft_asq_reg_write(asq, f2, res);
                out->result = res;
                out->cond   = (res != 0U);
            } else if (sub == 2U) {
                /* Perfect Exchange */
                uint32_t res = ft_xl8137_pexch(ft_asq_reg_read(asq, rb), f2);
                ft_asq_reg_write(asq, ra, res);
                out->result = res;
                out->cond   = (res != 0U);
            } else {
                /* Multiply / Divide / Priority Encode / Housekeeping */
                uint32_t a_val = ft_asq_reg_read(asq, ra);
                uint32_t b_val = ft_asq_reg_read(asq, rb);
                switch (f2) {
                case 0x00U: { /* mul ra, rb (32x32 signed -> am:al) */
                    int64_t prod   = (int64_t)(int32_t)a_val * (int64_t)(int32_t)b_val;
                    asq->al        = (uint32_t)((uint64_t)prod & UINT64_C(0xFFFFFFFF));
                    asq->am        = (uint32_t)((uint64_t)prod >> 32);
                    asq->mul_state = XL8137_MUL_CYCLES;
                    break;
                }
                case 0x02U: { /* div ra, rb (64/32 unsigned: (am:ra) / rb -> al=q, am=r) */
                    uint64_t num = ((uint64_t)asq->am << 32) | (uint64_t)a_val;
                    if (b_val != 0U) {
                        uint64_t q = num / (uint64_t)b_val;
                        uint64_t r = num % (uint64_t)b_val;
                        asq->al    = (uint32_t)(q & UINT64_C(0xFFFFFFFF));
                        asq->am    = (uint32_t)(r & UINT64_C(0xFFFFFFFF));
                    } else {
                        asq->al = UINT32_C(0xFFFFFFFF);
                        asq->am = a_val;
                    }
                    asq->div_state  = XL8137_DIV_CYCLES;
                    asq->div_active = true;
                    break;
                }
                case 0x03U: /* ldamal ra, rb */
                    asq->am = b_val;
                    asq->al = a_val;
                    break;
                case 0x04U: /* mov ra, .al */
                    ft_asq_reg_write(asq, ra, asq->al);
                    out->result = asq->al;
                    break;
                case 0x05U: { /* amadd ra, rb */
                    uint32_t res = asq->am + b_val;
                    ft_asq_reg_write(asq, ra, res);
                    out->result = res;
                    out->cond   = (res != 0U);
                    break;
                }
                case 0x06U: { /* amaddis ra, imm5 */
                    uint32_t imm = (uint32_t)ft_sext32(rb, 5U);
                    uint32_t res = asq->am + imm + ((asq->al >> 31) & 1U);
                    ft_asq_reg_write(asq, ra, res);
                    out->result = res;
                    out->cond   = (res != 0U);
                    break;
                }
                case 0x07U: { /* amaddi ra, imm5 / mov ra, .am */
                    uint32_t imm = (uint32_t)ft_sext32(rb, 5U);
                    uint32_t res = asq->am + imm;
                    ft_asq_reg_write(asq, ra, res);
                    out->result = res;
                    out->cond   = (res != 0U);
                    break;
                }
                case 0x08U: { /* prienc ra, rb */
                    uint32_t lz = ft_xl8137_prienc(b_val);
                    ft_asq_reg_write(asq, ra, lz);
                    out->result = lz;
                    out->cond   = (b_val != 0U);
                    break;
                }
                case 0x0AU: /* mov .flr, rb */
                    asq->flr = b_val & 31U;
                    asq->psr = ft_asq_pack_psr(asq);
                    break;
                case 0x0BU: /* mov .sar, rb */
                    asq->sar = b_val & 31U;
                    asq->psr = ft_asq_pack_psr(asq);
                    break;
                case 0x10U: /* mov ra, .psr */
                    out->result = ft_asq_pack_psr(asq);
                    ft_asq_reg_write(asq, ra, out->result);
                    break;
                case 0x11U: /* mov ra, .adr */
                    out->result = asq->adr;
                    ft_asq_reg_write(asq, ra, out->result);
                    break;
                case 0x12U: /* swpsr ra, rb */
                    out->result = ft_asq_pack_psr(asq);
                    ft_asq_reg_write(asq, ra, out->result);
                    ft_asq_unpack_psr(asq, b_val);
                    break;
                case 0x13U: /* ldpsrad ra, rb */
                    ft_asq_unpack_psr(asq, b_val);
                    asq->adr = a_val;
                    break;
                case 0x18U: /* ad.adr */
                case 0x19U:
                    asq->ad_reg    = asq->adr;
                    out->result    = asq->adr;
                    out->ad_val    = asq->adr;
                    out->ad_driven = true;
                    break;
                case 0x1CU: /* swbank ra */
                    out->result   = ft_asq_pack_psr(asq);
                    asq->bank_sel = !asq->bank_sel;
                    asq->psr      = ft_asq_pack_psr(asq);
                    ft_asq_reg_write(asq, ra, out->result);
                    break;
                case 0x1DU: /* swbank */
                    asq->bank_sel = !asq->bank_sel;
                    asq->psr      = ft_asq_pack_psr(asq);
                    break;
                default:
                    break;
                }
            }
        } else {
            /* Address Generation: adra/adrai/adrb/adrbi/adr/adri/addx */
            uint32_t ext   = (op24 >> 7) & 7U;
            uint32_t ixs   = (op24 >> 5) & 3U;
            uint32_t a_val = ft_asq_reg_read(asq, ra);
            uint32_t delta = ((ext & 1U) != 0U)
                                 ? ((uint32_t)ft_sext32(rb, 5U) << ixs)
                                 : (ft_asq_reg_read(asq, rb) << ixs);
            uint64_t sum64 = (uint64_t)a_val + (uint64_t)delta;
            uint32_t sum   = (uint32_t)(sum64 & UINT64_C(0xFFFFFFFF));
            bool     usovf = ((sum64 >> 32) & 1U) != 0U;

            switch (ext) {
            case 0U: /* adra: adr := ra, rc := ra + (rb<<ixs) */
            case 1U: /* adrai */
                asq->adr       = a_val;
                asq->ad_reg    = a_val;
                ft_asq_reg_write(asq, f2, sum);
                out->result    = a_val;
                out->ad_val    = a_val;
                out->ad_driven = true;
                out->cond      = (((ext & 1U) != 0U) && ((rb & 0x10U) != 0U)) ? !usovf : usovf;
                break;
            case 2U: /* adrb: adr := rc := ra + (rb<<ixs) */
            case 3U: /* adrbi */
                asq->adr       = sum;
                asq->ad_reg    = sum;
                ft_asq_reg_write(asq, f2, sum);
                out->result    = sum;
                out->ad_val    = sum;
                out->ad_driven = true;
                out->cond      = (((ext & 1U) != 0U) && ((rb & 0x10U) != 0U)) ? !usovf : usovf;
                break;
            case 4U: /* adr: adr := ra + (rb<<ixs) */
            case 5U: /* adri */
                asq->adr       = sum;
                asq->ad_reg    = sum;
                out->result    = sum;
                out->ad_val    = sum;
                out->ad_driven = true;
                out->cond      = (((ext & 1U) != 0U) && ((rb & 0x10U) != 0U)) ? !usovf : usovf;
                break;
            case 6U: /* addx: rc := ra + (rb<<ixs) */
                ft_asq_reg_write(asq, f2, sum);
                out->result = sum;
                out->cond   = (sum != 0U);
                break;
            default:
                break;
            }
        }
        break;
    }
    default:
        break;
    }
}

/* ========================================================================== *
 * 9. Single-Cycle 56-Bit ASQ Execution (XL-8136 + XL-8137 + Bank 1)          *
 * ========================================================================== */

static void ft_asq_record_debug_trace(PhotonBoard *pb, uint32_t exec_addr,
                                      bool stalled, bool aborted,
                                      bool in_abort, bool neut) {
    if (!pb->debug_trace_enabled || pb->debug_trace == NULL) {
        return;
    }
    uint32_t wr        = pb->debug_trace_wr & (FT_ASQ_DEBUG_MEM_DEPTH - 1U);
    uint32_t intr_lvl  = (exec_addr >> 31) & 1U;
    uint32_t stalled_n = stalled  ? 0U : 1U;
    uint32_t aborted_n = aborted  ? 0U : 1U;
    uint32_t abort_n   = in_abort ? 0U : 1U;
    uint32_t neut_n    = neut     ? 0U : 1U;
    uint32_t stall_bit = stalled  ? 1U : 0U;

    /* Exact 9-read DEBUG-MEMORY entry layout matching ft_debug_mem_read():
     *   phase 1 (<23:21>): {VALID=1, INTR_LVL, STALLED_N}
     *   phase 2 (<20:18>): {ABORTED_N, ABORT_N, NEUT_N}
     *   phase 3 (<17:15>): {STALL, sp2=0, sp3=0}
     *   phases 4..8 (<14:0>): uADDR<14:0> (3 bits/read MSB-first) */
    pb->debug_trace[wr] = (exec_addr & 0x7FFFU) |
                          (stall_bit << 17) |
                          (neut_n << 18) |
                          (abort_n << 19) |
                          (aborted_n << 20) |
                          (stalled_n << 21) |
                          (intr_lvl << 22) |
                          (UINT32_C(1) << 23);
    pb->debug_trace_wr = (wr + 1U) & (FT_ASQ_DEBUG_MEM_DEPTH - 1U);
    if (pb->debug_trace_count < FT_ASQ_DEBUG_MEM_DEPTH) {
        pb->debug_trace_count++;
    } else {
        pb->debug_trace_rd = pb->debug_trace_wr;
    }
}

static inline uint32_t ft_asq_idle_state_fp(const PhotonBoard *pb) {
    const PhotonAsq *asq = &pb->asq;
    uint32_t h = UINT32_C(0x811C9DC5);
    for (uint32_t i = 0U; i < 32U; i++) {
        h ^= asq->r[i];
        h *= UINT32_C(0x01000193);
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        h ^= asq->rp[i];
        h *= UINT32_C(0x01000193);
    }
    uint32_t tos = ft_asq_get_tos(asq);
    h ^= asq->sp;             h *= UINT32_C(0x01000193);
    h ^= tos;                 h *= UINT32_C(0x01000193);
    h ^= asq->stack[tos];     h *= UINT32_C(0x01000193);
    h ^= asq->psr;            h *= UINT32_C(0x01000193);
    h ^= asq->bank_sel ? 1U : 0U; h *= UINT32_C(0x01000193);
    h ^= asq->adr;            h *= UINT32_C(0x01000193);
    h ^= asq->am;             h *= UINT32_C(0x01000193);
    h ^= asq->al;             h *= UINT32_C(0x01000193);
    h ^= (uint32_t)asq->read_fifo[0].count; h *= UINT32_C(0x01000193);
    h ^= (uint32_t)asq->diff_acc; h *= UINT32_C(0x01000193);
    h ^= asq->addr_gen_acc;   h *= UINT32_C(0x01000193);
    h ^= asq->addr_gen_ctrl;  h *= UINT32_C(0x01000193);
    h ^= (uint32_t)asq->dp_addr_acc; h *= UINT32_C(0x01000193);
    if (pb->scratchpad != NULL) {
        h ^= pb->scratchpad[FT_SPAD_FRAME_POINTER];
        h *= UINT32_C(0x01000193);
    }
    return h;
}

static inline bool ft_board_fpu_is_idle(const PhotonBoard *pb) {
    if (pb->fpu == NULL || (pb->fpu_control & FT_FPU_CTRL_RESET) != 0U) {
        return true;
    }
    bool     running = false;
    bool     coint   = false;
    uint32_t fpu_pc  = 0U;
    ft_fpu_get_status(pb->fpu, &running, &coint, &fpu_pc, NULL, NULL);
    if (!running || pb->scratchpad == NULL) {
        return true;
    }
    uint32_t pc16 = fpu_pc & 0xFFFFU;
    uint32_t w0   = pb->scratchpad[pc16 & (FT_SPAD_WORDS - 1U)];
    /* Pattern 1: 1-word unconditional self-loop `br pc` (CJMP A=1, M=0) */
    if ((w0 & UINT32_C(0xF802FFFF)) == (UINT32_C(0x88000000) | pc16)) {
        return true;
    }
    /* Pattern 2: 2-word post-COINT idle loop `mask C (0x30800000); br pc` */
    if (coint) {
        if (w0 == UINT32_C(0x30800000)) {
            uint32_t w1 = pb->scratchpad[(pc16 + 1U) & (FT_SPAD_WORDS - 1U)];
            if ((w1 & UINT32_C(0xF802FFFF)) == (UINT32_C(0x88000000) | pc16)) {
                return true;
            }
        } else {
            uint32_t prev16 = (pc16 - 1U) & 0xFFFFU;
            if ((w0 & UINT32_C(0xF802FFFF)) == (UINT32_C(0x88000000) | prev16) &&
                pb->scratchpad[prev16 & (FT_SPAD_WORDS - 1U)] == UINT32_C(0x30800000)) {
                return true;
            }
        }
    }
    return false;
}

static bool ft_asq_step_one_cycle(FrameThrowerCard *card, PhotonBoard *pb) {
    uint32_t   slot = pb->slot;
    PhotonAsq *asq  = &pb->asq;

    if (pb->uop_cache == NULL) {
        if (!ft_asq_ensure_uop_cache(pb)) {
            return false;
        }
    }

    uint32_t exec_idx   = asq->ca & 0x7FFFU;
    uint32_t exec_addr  = ((asq->intr_level & 1U) << 31) | exec_idx;
    uint32_t fetch_addr = asq->next_ca;

    /* 0. Wire abort_wait_cycles (including XL-8137 silicon erratum: div during ABORT) */
    if (asq->abort_wait_cycles > 0U) {
        if (asq->div_active) {
            ft_record_hazard(card, slot, exec_addr,
                             FT_HAZARD_DIV_DURING_ABORT, asq->div_state);
        }
        asq->abort_wait_cycles--;
        asq->in_abort  = (asq->abort_wait_cycles > 0U);
        asq->run_state = FT_RUN_STALLED;
        if (FT_UNLIKELY(pb->debug_trace_enabled && pb->debug_trace != NULL)) {
            ft_asq_record_debug_trace(pb, exec_addr, true, true, true, false);
        }
        asq->cycle_count++;
        card->total_asq_cycles++;
        ft_asq_step_sync_fast(card, pb);
        return true;
    }
    asq->in_abort = false;

    /* 1. Fetch decoded micro-op at current execution address */
    FtMicroOp *uop = &pb->uop_cache[exec_idx];
    if (uop->valid == 0U && pb->ucode_bank0 != NULL && pb->ucode_bank1 != NULL) {
        ft_asq_decode_one_uop(uop, pb->ucode_bank0[exec_idx], pb->ucode_bank1[exec_idx]);
        pb->uop_dirty[exec_idx >> 6] &= ~(UINT64_C(1) << (exec_idx & 63U));
    }

    /* 2. Evaluate delay-slot neutralization (pure read) so P3 stall check runs BEFORE
     *    advancing read_pipe, ad_pipe, mul/div, .tim, rfi0_guard, or no_preempt_run! */
    bool b_bit = (asq->ssr & XL8136_SSR_B) != 0U;
    bool neut  = b_bit;
    if (uop->kind == (uint8_t)FT_UOP_SHORT) {
        if (uop->psu_op == 0x0BU || uop->psu_op == 0x0FU) { /* ovneut / ovneuti */
            neut = false;
        } else if (uop->psu_op == 0x05U) { /* revneut */
            neut = !b_bit;
        } else if (uop->psu_op == 0x04U) { /* rfi1 never neutralizes RIP op */
            neut = false;
        }
    }

    /* 3. Check P3 interboard wait states BEFORE any pipeline / timer / counter side effects */
    if (!neut && (pb->interboard_ctrl & FT_IB_ENABLE) != 0U && uop->b1_pix_path != 0U) {
        bool want_rx = (((uop->b1_pix_path >> 4) & 7U) == 7U);
        bool want_tx = ((uop->b1_pix_path & (1U << 2)) != 0U);
        if (want_rx && !ft_p3_rx_ready(card, slot)) {
            asq->p3_stalled = true;
            asq->run_state  = FT_RUN_P3_WAIT_RX;
            card->p3.rx[slot].rx_stalls++;
            if (card->p3.active_traffic < 256U) {
                card->p3.active_traffic = 256U;
            }
            if (FT_UNLIKELY(pb->debug_trace_enabled && pb->debug_trace != NULL)) {
                ft_asq_record_debug_trace(pb, exec_addr, true, false, false, false);
            }
            asq->cycle_count++;
            card->total_asq_cycles++;
            ft_asq_step_sync_fast(card, pb);
            return true;
        }
        if (want_tx && !ft_p3_tx_ready(card, slot)) {
            asq->p3_stalled = true;
            asq->run_state  = FT_RUN_P3_WAIT_TX;
            card->p3.rx[slot].tx_stalls++;
            if (card->p3.active_traffic < 256U) {
                card->p3.active_traffic = 256U;
            }
            if (FT_UNLIKELY(pb->debug_trace_enabled && pb->debug_trace != NULL)) {
                ft_asq_record_debug_trace(pb, exec_addr, true, false, false, false);
            }
            asq->cycle_count++;
            card->total_asq_cycles++;
            ft_asq_step_sync_fast(card, pb);
            return true;
        }
    }
    asq->p3_stalled = false;

    /* 4. Advance read latency pipeline (fast-gated) & 1-cycle AD-bus write pipeline */
    if (asq->read_pipe_count != 0U) {
        ft_asq_read_pipe_advance(card, pb);
    }
    if (asq->ad_pipe[0].valid || asq->ad_pipe[1].valid) {
        ft_asq_ad_pipe_advance(card, pb);
    }

    /* 5. Advance iterative XL-8137 mul/div timers (fast-gated) */
    if ((asq->mul_state | asq->div_state) != 0U) {
        if (asq->mul_state > 0U) {
            asq->mul_state--;
        }
        if (asq->div_state > 0U) {
            asq->div_state--;
            if (asq->div_state == 0U) {
                asq->div_active = false;
            }
        }
    }

    /* 6. Decrement XL-8136 internal timer (.tim) */
    uint32_t new_tim = asq->tim - 1U;
    asq->tim = new_tim;
    if ((new_tim & UINT32_C(0x80000000)) != 0U) {
        asq->ssr |= XL8136_SSR_TIMFLG;
    }

    /* 7. Sync host MAIN-CONTROL<19> into EXT4 pending & check breakpoint */
    if ((pb->main_control & FT_MC_INTERRUPT) != 0U) {
        asq->ext_pending |= FT_ASQ_EXT4_BUS;
    }
    if ((asq->ssr & XL8136_SSR_BRKENC) != 0U && exec_idx == (asq->brk & 0x7FFFU)) {
        asq->ssr |= XL8136_SSR_BRKFLG;
    }

    uint8_t ep = asq->ext_pending;
    if (ep != 0U) {
        if ((ep & FT_ASQ_EXT1_SYNC) != 0U) {
            asq->ssr |= XL8136_SSR_EXT1FLG;
        }
        if ((ep & FT_ASQ_EXT2_FG) != 0U) {
            asq->ssr |= XL8136_SSR_EXT2FLG;
        }
        if ((ep & FT_ASQ_EXT4_BUS) != 0U) {
            asq->ssr |= XL8136_SSR_EXT4FLG;
        }
    }

    /* 8. Check interrupt approval (XL-8236 p.10-15), honoring 1-cycle rfi0 -> rfi1 guard */
    bool rfi0_guarded = (asq->rfi0_guard != 0U);
    if (rfi0_guarded) {
        asq->rfi0_guard = 0U;
    }
    bool no_preempt = (uop->b1_flags & FT_B1F_NO_PREEMPT) != 0U;
    if (!rfi0_guarded && (asq->ssr & XL8136_SSR_MEN) != 0U &&
        (ep != 0U || (asq->ssr & (XL8136_SSR_TRPFLG | XL8136_SSR_TIMFLG |
                                  XL8136_SSR_BRKFLG | XL8136_SSR_SOVFLG |
                                  XL8136_SSR_SUNFLG)) != 0U)) {
        uint32_t c1 = (!no_preempt && ((ep & FT_ASQ_EXT1_SYNC) != 0U) &&
                       ((asq->ssr & XL8136_SSR_EXT1EN) != 0U)) ? 1U : 0U;
        uint32_t c2 = (!no_preempt && ((ep & FT_ASQ_EXT2_FG) != 0U) &&
                       ((asq->ssr & XL8136_SSR_EXT23EN) != 0U)) ? 1U : 0U;
        uint32_t c3 = (((asq->ssr & XL8136_SSR_TRPFLG) != 0U) &&
                       ((asq->ssr & XL8136_SSR_TRPEN) != 0U)) ? 1U : 0U;
        uint32_t c4 = ((!no_preempt && ((ep & FT_ASQ_EXT4_BUS) != 0U) &&
                        ((asq->ssr & XL8136_SSR_EXT4EN) != 0U)) ||
                       (((asq->ssr & XL8136_SSR_TIMFLG) != 0U) && ((asq->ssr & XL8136_SSR_TIMEN) != 0U)) ||
                       (((asq->ssr & XL8136_SSR_BRKFLG) != 0U) && ((asq->ssr & XL8136_SSR_BRKENC) != 0U)) ||
                       (((asq->ssr & XL8136_SSR_SOVFLG) != 0U) && ((asq->ssr & XL8136_SSR_SOVEN) != 0U)) ||
                       (((asq->ssr & XL8136_SSR_SUNFLG) != 0U) && ((asq->ssr & XL8136_SSR_SUNEN) != 0U))) ? 1U : 0U;

        if ((c1 | c2 | c3 | c4) != 0U) {
            /* Save interrupted pipeline context and vector to .ibr | (C4:C1 << 2) */
            asq->iea = exec_addr;
            asq->ifa = fetch_addr;
            if ((asq->ssr & XL8136_SSR_B) != 0U) {
                asq->ssr |= XL8136_SSR_BI;
            } else {
                asq->ssr &= ~XL8136_SSR_BI;
            }
            if ((asq->ssr & XL8136_SSR_S) != 0U) {
                asq->ssr |= XL8136_SSR_SI;
            } else {
                asq->ssr &= ~XL8136_SSR_SI;
            }
            asq->ssr &= ~(XL8136_SSR_MEN | XL8136_SSR_B);
            asq->ssr |= XL8136_SSR_S;

            uint32_t vec = asq->ibr | (c1 << 2) | (c2 << 3) | (c3 << 4) | (c4 << 5);
            if (c1 != 0U) asq->sync_irq_count++;
            if (c2 != 0U) asq->ext2_irq_count++;
            if (c4 != 0U && (ep & FT_ASQ_EXT4_BUS) != 0U) asq->ext4_irq_count++;

            asq->ca          = vec & 0x7FFFU;
            asq->intr_level  = (vec >> 31) & 1U;
            asq->next_ca     = (vec & UINT32_C(0x80000000)) | ((vec + 1U) & 0x7FFFU);
            asq->neut_next   = false;
            asq->delay_slot  = false;
            asq->idle_parked = false;
            if (asq->idle_poll_hits > 14U) {
                asq->idle_poll_hits = 14U;
            }
            asq->idle_poll_miss       = 0U;
            asq->idle_poll_refresh_fp = true;
            asq->run_state            = FT_RUN_RUNNING;
            if (FT_UNLIKELY(pb->debug_trace_enabled && pb->debug_trace != NULL)) {
                ft_asq_record_debug_trace(pb, exec_addr, false, true, false, false);
            }
            asq->cycle_count++;
            card->total_asq_cycles++;
            ft_asq_step_sync_fast(card, pb);
            return true;
        }
    }

    /* 9. Track uNO-PREEMPT consecutive streak */
    if (no_preempt) {
        asq->no_preempt_run++;
        if (asq->no_preempt_run > 4U) {
            ft_record_hazard(card, slot, exec_addr,
                             FT_HAZARD_NO_PREEMPT_TOO_LONG, asq->no_preempt_run);
        }
    } else {
        asq->no_preempt_run = 0U;
    }

    /* 10. Check illegal control transfer inside branch delay slot (unless neutralized) */
    if (b_bit && !neut && (uop->b1_flags & FT_B1F_CTRL_TRANSFER) != 0U) {
        ft_record_hazard(card, slot, exec_addr, FT_HAZARD_ILLEGAL_DELAY_SLOT, uop->bank0);
    }

    uint32_t next_exec = fetch_addr;
    uint32_t new_fetch = (fetch_addr & UINT32_C(0x80000000)) | ((fetch_addr + 1U) & 0x7FFFU);
    bool     b_next    = false;

    if (neut) {
        /* Neutralized shadow cycle: clear .ssr.b and advance fetch */
        asq->ssr &= ~XL8136_SSR_B;
    } else {
        /* Active execution cycle */
        FtIpuResult ipu;
        ipu.result    = 0U;
        ipu.ad_val    = asq->adr;
        ipu.ad_driven = false;
        ipu.cond      = false;
        ipu.is_cop    = false;
        ipu.fpcn      = false;

        bool     is_ld_rip = false;
        uint32_t ld_rd     = 0U;
        uint32_t st_data   = asq->last_ad_bus_val;

        /* Snapshot ASQ AD register & multiplier outputs BEFORE this cycle's IPU/uPIXEL-PATH
         * updates them:
         *   - asq_mem_dp §9.1: display memory/DP accesses read the latched ASQ AD Register
         *     (loaded by previous cycle's 8137 address instruction), while uMISC local
         *     device accesses sit directly on the 8137 AD bus (same-cycle ipu.ad_val).
         *   - Pixel-Mult-Test reads asq:soft-matte-sum on the same cycle as pix(zero->matte). */
        uint32_t pre_ad_reg     = asq->ad_reg;
        uint32_t pre_pix_prod   = asq->pix_mult_prod;
        uint32_t pre_pix_fudged = asq->pix_mult_prod_fudged;
        uint32_t pre_soft_matte = asq->soft_matte_sum;

        /* 10a. Execute XL-8137 IPU for short instructions.
         * Default st_data to the D-Bus latch (asq->last_ad_bus_val) so a `st` driven
         * during `ras-wr` (e.g. BLT-CHAR FILL-MASK at #x6BF5/#x6BFD) stays latched
         * into the immediately following `cas-wr()` cycle when no new `st` is issued. */
        if (uop->kind == (uint8_t)FT_UOP_SHORT) {
            uint32_t hi3 = (uop->bank0 >> 29) & 7U;
            if (hi3 == 6U) {
                is_ld_rip = true;
                ld_rd     = (uop->bank0 >> 24) & 31U;
            }
            ft_xl8137_exec(card, pb, uop->bank0 & UINT32_C(0x00FFFFFF), &ipu);
            if (uop->psu_op == 0x09U) { /* st: drive IPU result onto D-bus & latch */
                st_data              = ipu.result;
                asq->last_ad_bus_val = st_data;
            }
            if (ipu.is_cop && asq->intr_level == 0U) {
                uint32_t hi2_c = (uop->bank0 >> 30) & 3U;
                if (hi2_c == 1U || uop->psu_op == 0x08U || uop->psu_op == 0x0CU) {
                    /* Actively polling P3 RX/TX, Diff sign, or FPU COINT: do not idle-park */
                    asq->idle_poll_had_write = true;
                    asq->idle_poll_hits      = 0U;
                    asq->idle_poll_miss      = 0U;
                }
            }
        }

        /* 10b. Execute Bank 1 <23:0> horizontal control fields (fast-gated) */
        if ((uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) != 0U) {
            if ((uop->b1_flags & FT_B1F_SPARE22) != 0U) {
                ft_record_hazard(card, slot, exec_addr, FT_HAZARD_UNDECODED_BANK1_OP, uop->bank1);
            }

            uint8_t u_misc     = uop->b1_misc & 7U;
            uint8_t u_pix_pipe = (uop->b1_misc >> 4) & 3U;
            bool    u_dp_agen  = (uop->b1_flags & FT_B1F_DP_ADDR_GEN) != 0U;
            bool    u_diff_eng = (uop->b1_flags & FT_B1F_DIFF_ENG) != 0U;
            bool    u_addr_gen = (uop->b1_flags & FT_B1F_ADDR_GEN) != 0U;
            bool    u_alt_ad   = (uop->b1_flags & FT_B1F_ALT_AD_BUS_ADDR) != 0U;

            if (u_misc == 6U) {
                /* uMISC = 6: Soft Matte sum driven onto D-Bus (pre-update value) */
                st_data = pre_soft_matte;
            }

            /* Hazard check: P3 interboard access with uNO-PREEMPT */
            if (uop->b1_pix_path != 0U) {
                bool is_p3_op = (((uop->b1_pix_path >> 4) & 7U) == 7U) ||
                                ((uop->b1_pix_path & (1U << 2)) != 0U);
                if (is_p3_op) {
                    if (no_preempt) {
                        ft_record_hazard(card, slot, exec_addr,
                                         FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT, uop->b1_pix_path);
                    }
                    if (asq->intr_level == 0U) {
                        asq->idle_poll_had_write = true;
                        asq->idle_poll_hits      = 0U;
                    }
                }
                /* Step B1.1a: Execute uPIXEL-PATH FIRST (reading current pix_out_* BEFORE
                 * uPIXEL-PIPE advances them and BEFORE uDIFF-ENG updates draw_data). */
                ft_dp_execute_pixel_path(card, pb, uop->b1_pix_path);
            }
            /* Step B1.1b: Advance uPIXEL-PIPE 2-entry circular elastic ring for next cycle */
            if (u_pix_pipe != 0U) {
                ft_dp_advance_pixel_pipe(pb, u_pix_pipe);
            }

            /* Step B1.2: Difference Engine & DP Draw Data update (BEFORE VRAM write!) */
            uint16_t old_diff_acc = asq->diff_acc;
            if (u_diff_eng) {
                uint16_t old_sign = (old_diff_acc & 0x8000U) ? 1U : 0U;
                uint16_t delta    = old_sign ? asq->diff_op1 : asq->diff_op0;
                asq->diff_acc     = (uint16_t)(old_diff_acc + delta);
                if ((pb->dp.draw_ctrl & FT_DP_DRAW_INC_ENA) != 0U) {
                    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                        pb->dp.draw_data[d] = (uint16_t)(pb->dp.draw_data[d] +
                                                         pb->dp.draw_data_inc[d] + old_sign);
                    }
                }
            }

            /* Step B1.3: Determine effective Memory Address, DP Address & Auto-Stop
             * (Display memory/DP uses latched pre_ad_reg unless uADDR-GEN / uDP-ADDR-GEN) */
            uint32_t eff_mem_addr   = u_addr_gen ? asq->addr_gen_acc : pre_ad_reg;
            uint8_t  eff_dp_addr    = u_dp_agen ? asq->dp_addr_acc : (uint8_t)(pre_ad_reg & 0xFFU);
            bool     auto_stop      = u_addr_gen &&
                                      ((asq->addr_gen_ctrl & ASQ_AGC_AUTO_STOP_ENA) != 0U) &&
                                      ((asq->addr_gen_ctrl & ASQ_AGC_COUNT_SIGN) != 0U);
            bool     auto_strip_end = u_addr_gen &&
                                      ((asq->addr_gen_ctrl & ASQ_AGC_AUTO_STRIP_ENA) != 0U) &&
                                      ((asq->addr_gen_ctrl & ASQ_AGC_COUNT_MASK) == 0U);

            bool was_cas_rd = false;
            bool was_cas_wr = false;

            /* Step B1.4: uALT-AD-BUS-ADDR OR uMEM/DP<5:0> */
            if (u_alt_ad) {
                ft_asq_ad_queue_write(card, pb, uop->b1_mem_dp & 0x1FU, ipu.result);
                if (asq->intr_level == 0U) {
                    asq->idle_poll_had_write = true;
                    asq->idle_poll_hits      = 0U;
                }
            } else if (uop->b1_mem_dp != 0U && !auto_stop) {
                ft_dp_execute_umem_dp(card, pb, uop->b1_mem_dp, eff_mem_addr,
                                      eff_dp_addr, st_data, u_dp_agen, auto_strip_end,
                                      &was_cas_rd, &was_cas_wr);
                if (asq->intr_level == 0U) {
                    asq->idle_poll_had_write = true;
                    asq->idle_poll_hits      = 0U;
                    asq->idle_poll_miss      = 0U;
                }
            }

            /* Step B1.5: Address Generator Accumulator & Count Update */
            if (u_addr_gen && !auto_stop) {
                uint32_t adv = (asq->addr_gen_ctrl & ASQ_AGC_ADV_MASK) >> ASQ_AGC_ADV_SHIFT;
                bool     do_adv = (adv == 3U) ||
                                  (adv == 1U && was_cas_wr) ||
                                  (adv == 2U && was_cas_rd);
                if (do_adv) {
                    bool     use_op1 = ((asq->addr_gen_ctrl & ASQ_AGC_DIFF_CTRL_ENA) != 0U) &&
                                       ((old_diff_acc & 0x8000U) != 0U);
                    uint32_t inc     = use_op1 ? asq->addr_gen_op1 : asq->addr_gen_op0;
                    asq->addr_gen_acc += inc;
                    uint32_t cnt = (asq->addr_gen_ctrl - 1U) & ASQ_AGC_COUNT_MASK;
                    asq->addr_gen_ctrl = (asq->addr_gen_ctrl & ~ASQ_AGC_COUNT_MASK) | cnt;
                }
            }

            /* Step B1.6: DP Address Generator increment (always increments when uDP-ADDR-GEN=1) */
            if (u_dp_agen) {
                asq->dp_addr_acc = (uint8_t)(asq->dp_addr_acc + asq->dp_addr_inc);
            }

            /* Step B1.7: uMISC<2:0> Local Devices & IRQ Acknowledges */
            if (u_misc != 0U) {
                if (asq->cycle_count == asq->last_slow_local_cycle + 1U &&
                    (u_misc == 1U || u_misc == 2U)) {
                    ft_record_hazard(card, slot, exec_addr,
                                     FT_HAZARD_SLOW_LOCAL_BACK_TO_BACK, u_misc);
                }
                switch (u_misc) {
                case 1U: { /* Local Device Write */
                    bool     is_slow = false;
                    uint32_t a27     = ipu.ad_val & UINT32_C(0x07FFFFFF);
                    /* Stock PHOTON-MAIN <MAIN-EXEC> (#x711C) idempotently writes unchanged FP
                     * back to Spad[0x403D] on every *EXECUTE-WAIT* iteration. Preserve
                     * idle_poll_hits across identical FP stores while marking real writes. */
                    bool idempotent_fp = (asq->intr_level == 0U) &&
                                         ((a27 & UINT32_C(0x06000000)) == 0U) &&
                                         ((a27 & UINT32_C(0x000FFFFF)) == FT_SPAD_FRAME_POINTER) &&
                                         (pb->scratchpad != NULL) &&
                                         (pb->scratchpad[FT_SPAD_FRAME_POINTER] == st_data);
                    uint32_t saved_hits    = asq->idle_poll_hits;
                    uint8_t  saved_miss    = asq->idle_poll_miss;
                    bool     saved_refresh = asq->idle_poll_refresh_fp;
                    ft_local_dev_write_asq(card, slot, ipu.ad_val, st_data, &is_slow);
                    if (idempotent_fp) {
                        asq->idle_poll_hits       = saved_hits;
                        asq->idle_poll_miss       = saved_miss;
                        asq->idle_poll_refresh_fp = saved_refresh;
                    } else if (asq->intr_level == 0U) {
                        asq->idle_poll_had_write  = true;
                        asq->idle_poll_hits       = 0U;
                        asq->idle_poll_miss       = 0U;
                        asq->idle_poll_refresh_fp = false;
                    } else {
                        /* Level-1 ISR Scratchpad write: cap warm count at 14 so level-0
                         * completes >= 2 full post-ISR polling iterations before re-parking. */
                        asq->idle_poll_hits       = (saved_hits > 14U) ? 14U : saved_hits;
                        asq->idle_poll_miss       = 0U;
                        asq->idle_poll_refresh_fp = true;
                    }
                    if (is_slow) {
                        asq->last_slow_local_cycle = asq->cycle_count;
                    }
                    break;
                }
                case 2U: { /* Local Device Read (+3 fast / +4 slow) */
                    if (asq->cycle_count == asq->last_mem_dp_read_cycle + 1U) {
                        ft_record_hazard(card, slot, exec_addr,
                                         FT_HAZARD_LOCAL_READ_AFTER_MEM_READ, ipu.ad_val);
                    }
                    if (asq->intr_level == 0U &&
                        (ipu.ad_val & UINT32_C(0x07FFFFFF)) >= FT_SPAD_WORDS) {
                        /* Non-Scratchpad device poll (e.g. VIDEO-CONFIG in WAIT-VSYNC) */
                        asq->idle_poll_had_write = true;
                        asq->idle_poll_hits      = 0U;
                    }
                    bool     is_slow = false;
                    uint32_t rv      = ft_local_dev_read_asq(card, slot, ipu.ad_val, &is_slow);
                    ft_asq_read_pipe_enqueue(card, pb, rv, is_slow ? 4U : 3U, is_slow);
                    if (is_slow) {
                        asq->last_slow_local_cycle = asq->cycle_count;
                    }
                    break;
                }
                case 3U: /* Sync Interrupt Acknowledge (EXT1) */
                    asq->ext_pending &= (uint8_t)(~FT_ASQ_EXT1_SYNC);
                    break;
                case 4U: /* Bus Interrupt Acknowledge (EXT4 + clears MAIN-CONTROL<19>) */
                    asq->ext_pending &= (uint8_t)(~FT_ASQ_EXT4_BUS);
                    pb->main_control &= ~FT_MC_INTERRUPT;
                    break;
                case 5U: /* Display Memory DSF (split shift-register transfer strobe) */
                    break;
                case 6U: /* Soft Matte to D-Bus (handled before write path) */
                    break;
                case 7U: /* Framegrabber Interrupt Acknowledge (EXT2) */
                    asq->ext_pending &= (uint8_t)(~FT_ASQ_EXT2_FG);
                    break;
                default:
                    break;
                }
            }
        }

        /* 10c. Commit ld rd from active CA<31> Read FIFO AFTER concurrent RIP op */
        if (is_ld_rip) {
            uint32_t popped = ft_asq_read_fifo_pop(card, pb, (uint8_t)(asq->intr_level & 1U));
            ft_asq_reg_write(asq, ld_rd, popped);
        }

        /* 10d. Execute XL-8136 PSU control transfer / intrasystem operation */
        uint32_t intr_hi = exec_addr & UINT32_C(0x80000000);

        switch ((FtMicroOpKind)uop->kind) {
        case FT_UOP_LONG_BSR: {
            int32_t disp = ft_sext32(uop->bank0 & UINT32_C(0x0FFFFFFF), 28U);
            ft_asq_stack_push(card, pb, exec_addr, fetch_addr);
            new_fetch = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
            b_next    = true;
            break;
        }
        case FT_UOP_LONG_SOB: {
            uint32_t tos = ft_asq_get_tos(asq);
            uint32_t nv  = asq->stack[tos] - 1U;
            asq->stack[tos] = nv;
            if (nv == 0U) {
                (void)ft_asq_stack_pop(card, pb, exec_addr);
                b_next = false;
            } else {
                int32_t disp = ft_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
                new_fetch    = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
                b_next       = true;
            }
            break;
        }
        case FT_UOP_LONG_BR: {
            int32_t disp = ft_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
            new_fetch    = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
            b_next       = true;
            break;
        }
        case FT_UOP_LONG_BRP: {
            int32_t disp = ft_sext32(uop->bank0 & UINT32_C(0x00FFFFFF), 24U);
            (void)ft_asq_stack_pop(card, pb, exec_addr);
            new_fetch = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
            b_next    = true;
            break;
        }
        case FT_UOP_INTRA: {
            uint32_t op3   = (uop->bank0 >> 21) & 7U;
            uint32_t ra    = (uop->bank0 >> 16) & 31U;
            uint32_t ext2  = (uop->bank0 >> 11) & 31U;
            uint32_t sub11 = uop->bank0 & 0x7FFU;
            uint32_t cop2  = (uop->bank0 >> 22) & 3U;

            if (ext2 == 0x05U) {
                /* rfi0: restore cfa := .iea, enable interrupts, and guard rfi1 for 1 cycle */
                new_fetch       = asq->iea;
                asq->ssr       |= XL8136_SSR_MEN;
                asq->rfi0_guard = 1U;
                b_next          = false;
            } else if (cop2 == 3U && ext2 == 0x02U) {
                /* trap imm11 */
                asq->ssr |= XL8136_SSR_TRPFLG;
                asq->ila  = sub11;
            } else if (op3 == 0U && ext2 == 0U) {
                /* push ra */
                ft_asq_stack_push(card, pb, exec_addr, ft_asq_reg_read(asq, ra));
            } else if (op3 == 4U && ext2 == 0U) {
                /* push .adbus */
                ft_asq_stack_push(card, pb, exec_addr, asq->ad_reg);
            } else if (op3 == 2U && ext2 == 0U) {
                /* pop ra */
                ft_asq_reg_write(asq, ra, ft_asq_stack_pop(card, pb, exec_addr));
            } else if (op3 == 5U && ext2 == 0U) {
                /* pop .adbus */
                asq->ad_reg = ft_asq_stack_pop(card, pb, exec_addr);
            } else if (op3 == 2U && ext2 == 1U) {
                /* peek ra */
                ft_asq_reg_write(asq, ra, ft_asq_stack_peek(asq));
            } else if (op3 == 5U && ext2 == 1U) {
                /* peek .adbus */
                asq->ad_reg = ft_asq_stack_peek(asq);
            } else if (op3 == 1U || (cop2 == 3U && ((ext2 & 0x18U) == 0x18U ||
                       ext2 == 0x06U || ext2 == 0x08U || ext2 == 0x0AU ||
                       ext2 == 0x0CU || ext2 == 0x0EU || ext2 == 0x0FU))) {
                /* RIP (or .adbus) -> RCS internal or Photon ASQ external register */
                uint32_t src_v = (op3 == 1U) ? ft_asq_reg_read(asq, ra) : asq->ad_reg;
                if ((ext2 & 0x10U) != 0U) {
                    uint32_t extn = ext2 & 0x0FU;
                    if (extn >= 8U && extn <= 11U) {
                        uint8_t reg5 = (uint8_t)(((extn - 8U) << 3) | ((sub11 >> 8) & 7U));
                        ft_asq_ad_queue_write(card, pb, reg5, src_v);
                        if (asq->intr_level == 0U) {
                            asq->idle_poll_had_write = true;
                            asq->idle_poll_hits      = 0U;
                        }
                    }
                } else {
                    switch (ext2) {
                    case 0x06U: asq->tim = src_v; break;
                    case 0x08U:
                        asq->ssr = src_v;
                        asq->sp  = (ft_asq_get_tos(asq) + 1U) & 31U;
                        break;
                    case 0x0AU: asq->iea = src_v; break;
                    case 0x0CU: asq->ifa = src_v; break;
                    case 0x0EU: asq->brk = src_v; break;
                    case 0x0FU: asq->ibr = src_v; break;
                    default:    break;
                    }
                }
            } else if (op3 == 3U || cop2 == 3U) {
                /* RCS internal or Photon ASQ external register -> RIP (or .adbus) */
                uint32_t dst_v = 0U;
                if ((ext2 & 0x10U) != 0U) {
                    uint32_t extn = ext2 & 0x0FU;
                    if (extn == 15U && sub11 == 0U) {
                        dst_v = asq->ila;
                    } else if (extn <= 3U) {
                        uint8_t reg5 = (uint8_t)((extn << 3) | ((sub11 >> 8) & 7U));
                        if (reg5 == 0x18U) {
                            dst_v = pre_soft_matte;
                        } else if (reg5 == 0x1AU) {
                            dst_v = pre_pix_prod;
                        } else if (reg5 == 0x1CU) {
                            dst_v = pre_pix_fudged;
                        } else {
                            dst_v = ft_asq_ad_read_reg(pb, reg5);
                        }
                    }
                } else {
                    switch (ext2) {
                    case 0x07U: dst_v = asq->tim; break;
                    case 0x09U: dst_v = asq->ssr; break;
                    case 0x0BU: dst_v = asq->iea; break;
                    case 0x0DU: dst_v = asq->ifa; break;
                    default:    break;
                    }
                }
                if (op3 == 3U) {
                    ft_asq_reg_write(asq, ra, dst_v);
                } else {
                    asq->ad_reg = dst_v;
                }
            }
            break;
        }
        case FT_UOP_SHORT: {
            uint32_t hi2 = (uop->bank0 >> 30) & 3U;
            uint32_t hi3 = (uop->bank0 >> 29) & 7U;
            uint32_t hi8 = uop->psu_op;
            bool     ev_cond = ipu.is_cop ? ipu.fpcn : ipu.cond;

            if (hi2 == 1U) {
                /* brc (bf/bt/bfpf/bfpt): branch if c == cond */
                bool     c_bit = ((uop->bank0 >> 29) & 1U) != 0U;
                uint32_t imm5  = (uop->bank0 >> 24) & 31U;
                if (c_bit == ev_cond) {
                    new_fetch = intr_hi | ((exec_idx + imm5) & 0x7FFFU);
                    b_next    = true;
                }
            } else if (hi3 == 1U) {
                /* shsob imm5: decrement stack, backward branch (-32..-1) if != 0 */
                uint32_t tos = ft_asq_get_tos(asq);
                uint32_t nv  = asq->stack[tos] - 1U;
                asq->stack[tos] = nv;
                if (nv == 0U) {
                    (void)ft_asq_stack_pop(card, pb, exec_addr);
                    b_next = false;
                } else {
                    int32_t disp = (int32_t)((uop->bank0 >> 24) & 31U) - 32;
                    new_fetch    = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
                    b_next       = true;
                }
            } else if (hi3 == 4U) {
                /* shbr imm5 (signed -16..+15) */
                int32_t disp = ft_sext32((uop->bank0 >> 24) & 31U, 5U);
                new_fetch    = intr_hi | (((uint32_t)((int32_t)exec_idx + disp)) & 0x7FFFU);
                b_next       = true;
            } else if (hi8 == 0x04U) {
                /* rfi1: restore cfa := .ifa, .ssr.b := .ssr.bi, .ssr.s := .ssr.si */
                if (!b_bit) {
                    new_fetch = asq->ifa;
                    b_next    = (asq->ssr & XL8136_SSR_BI) != 0U;
                    if ((asq->ssr & XL8136_SSR_SI) != 0U) {
                        asq->ssr |= XL8136_SSR_S;
                    } else {
                        asq->ssr &= ~XL8136_SSR_S;
                    }
                } else {
                    b_next = false;
                }
            } else if (hi8 == 0x07U) {
                /* loop: push cfa */
                ft_asq_stack_push(card, pb, exec_addr, fetch_addr);
            } else if (hi8 == 0x08U || hi8 == 0x0CU) {
                /* endloop.f (0x08, c=0) / endloop.t (0x0C, c=1):
                 * XL-8236 p.30: if c == cond -> EXIT loop (pop & fall through);
                 *               else -> branch back to stack(tos) with b=1! */
                bool c_bit = (hi8 == 0x0CU);
                if (c_bit == ev_cond) {
                    (void)ft_asq_stack_pop(card, pb, exec_addr);
                    b_next = false;
                } else {
                    new_fetch = ft_asq_stack_peek(asq);
                    b_next    = true;
                }
            } else if (hi8 == 0x0AU) {
                /* bsrstk: swap TOS with cfa and branch to old TOS */
                uint32_t tos    = ft_asq_get_tos(asq);
                uint32_t target = asq->stack[tos];
                if (tos == 31U) {
                    asq->ssr |= XL8136_SSR_SUNFLG;
                    ft_record_hazard(card, slot, exec_addr, FT_HAZARD_CALL_STACK_UNDERFLOW, tos);
                }
                asq->stack[tos] = fetch_addr;
                new_fetch       = target;
                b_next          = true;
            } else if (hi8 == 0x0DU) {
                /* rts */
                new_fetch = ft_asq_stack_pop(card, pb, exec_addr);
                b_next    = true;
            } else if (hi8 == 0x0EU) {
                /* brstkp */
                uint32_t off = ft_asq_stack_pop(card, pb, exec_addr);
                new_fetch    = intr_hi | ((exec_idx + off) & 0x7FFFU);
                b_next       = true;
            } else if (hi8 == 0x0FU) {
                /* ovneuti: override neutralization + increment TOS */
                uint32_t tos = ft_asq_get_tos(asq);
                asq->stack[tos] += 1U;
            }
            break;
        }
        default:
            break;
        }

        if (b_next) {
            asq->ssr |= XL8136_SSR_B;
        } else {
            asq->ssr &= ~XL8136_SSR_B;
        }
    }

    /* 11. Commit pipeline registers & trace */
    asq->ca         = next_exec & 0x7FFFU;
    asq->intr_level = (next_exec >> 31) & 1U;
    asq->next_ca    = new_fetch;
    asq->neut_next  = (asq->ssr & XL8136_SSR_B) != 0U;
    asq->delay_slot = asq->neut_next;

    if (FT_UNLIKELY(pb->debug_trace_enabled && pb->debug_trace != NULL)) {
        ft_asq_record_debug_trace(pb, exec_addr, false, false, false, neut);
    }
    asq->cycle_count++;
    card->total_asq_cycles++;

    /* 12. Tick Sync/Blank Engine (countdown fast path) & update run state */
    ft_asq_step_sync_fast(card, pb);
    asq->run_state = FT_RUN_RUNNING;

    /* 13. Check tight self-spin (`br .`) & multi-instruction `*EXECUTE-WAIT*` idle-park */
    if (!neut && b_next && asq->intr_level == 0U &&
        asq->ext_pending == 0U &&
        asq->read_pipe_count == 0U &&
        !asq->ad_pipe[0].valid && !asq->ad_pipe[1].valid &&
        (asq->mul_state | asq->div_state) == 0U &&
        (pb->main_control & (FT_MC_INTERRUPT | FT_MC_SINGLE_STEP)) == 0U &&
        ft_board_fpu_is_idle(pb)) {
        uint32_t target_pc = new_fetch & 0x7FFFU;
        bool     is_br     = (uop->kind == (uint8_t)FT_UOP_LONG_BR) ||
                             (uop->kind == (uint8_t)FT_UOP_SHORT && ((uop->bank0 >> 29) & 7U) == 4U);
        /* 13a. Tight 1-instruction `br .` self-spin (neutralized delay slot) */
        if (is_br && target_pc == exec_idx && (uop->b1_flags & FT_B1F_HAS_SIDE_EFFECT) == 0U) {
            uint32_t   ds_idx = asq->ca & 0x7FFFU;
            FtMicroOp *ds_uop = &pb->uop_cache[ds_idx];
            if (ds_uop->valid == 0U && pb->ucode_bank0 != NULL && pb->ucode_bank1 != NULL) {
                ft_asq_decode_one_uop(ds_uop, pb->ucode_bank0[ds_idx], pb->ucode_bank1[ds_idx]);
                pb->uop_dirty[ds_idx >> 6] &= ~(UINT64_C(1) << (ds_idx & 63U));
            }
            bool ds_neutralized = !(ds_uop->kind == (uint8_t)FT_UOP_SHORT &&
                                    (ds_uop->psu_op == 0x0BU || ds_uop->psu_op == 0x0FU ||
                                     ds_uop->psu_op == 0x05U || ds_uop->psu_op == 0x04U));
            if (ds_neutralized) {
                asq->idle_parked = true;
                asq->run_state   = FT_RUN_IDLE_PARK;
                return true;
            }
        }
        /* 13b. Multi-instruction Scratchpad polling loop (e.g. PHOTON-MAIN *EXECUTE-WAIT*):
         * Accept backward br/shbr/brp as well as endloop.f/t, bsrstk, rts, and brstkp.
         * Anchor on one canonical target_pc so multi-branch loops do not ping-pong, and
         * verify zero real VRAM/DP/local/P3/cop writes AND identical architectural state
         * fingerprint across >= 16 consecutive iterations. */
        bool is_loop_closer = ((is_br || uop->kind == (uint8_t)FT_UOP_LONG_BRP) &&
                               target_pc <= exec_idx) ||
                              (uop->kind == (uint8_t)FT_UOP_SHORT &&
                               (uop->psu_op == 0x08U || uop->psu_op == 0x0CU ||
                                uop->psu_op == 0x0AU || uop->psu_op == 0x0DU ||
                                uop->psu_op == 0x0EU));
        if (is_loop_closer) {
            if (!asq->idle_poll_had_write) {
                if (asq->idle_poll_hits == 0U) {
                    asq->idle_poll_pc         = target_pc;
                    asq->idle_poll_fp         = ft_asq_idle_state_fp(pb);
                    asq->idle_poll_hits       = 1U;
                    asq->idle_poll_miss       = 0U;
                    asq->idle_poll_refresh_fp = false;
                } else if (asq->idle_poll_pc == target_pc) {
                    asq->idle_poll_miss = 0U;
                    uint32_t fp_sig = ft_asq_idle_state_fp(pb);
                    if (asq->idle_poll_refresh_fp) {
                        /* First level-0 anchor hit after an ISR: re-baseline fp_sig
                         * (ISRs legitimately mutate ISR-private regs / shadow bank)
                         * without advancing idle_poll_hits yet. */
                        asq->idle_poll_fp         = fp_sig;
                        asq->idle_poll_refresh_fp = false;
                    } else if (asq->idle_poll_fp == fp_sig) {
                        if (asq->idle_poll_hits < 64U) {
                            asq->idle_poll_hits++;
                        }
                        if (asq->idle_poll_hits >= 16U) {
                            asq->idle_parked = true;
                            asq->run_state   = FT_RUN_IDLE_PARK;
                        }
                    } else {
                        asq->idle_poll_fp   = fp_sig;
                        asq->idle_poll_hits = 1U;
                    }
                } else {
                    if (asq->idle_poll_miss < 16U) {
                        asq->idle_poll_miss++;
                    } else {
                        asq->idle_poll_pc         = target_pc;
                        asq->idle_poll_fp         = ft_asq_idle_state_fp(pb);
                        asq->idle_poll_hits       = 1U;
                        asq->idle_poll_miss       = 0U;
                        asq->idle_poll_refresh_fp = false;
                    }
                }
            } else {
                asq->idle_poll_had_write  = false;
                asq->idle_poll_pc         = 0U;
                asq->idle_poll_fp         = 0U;
                asq->idle_poll_hits       = 0U;
                asq->idle_poll_miss       = 0U;
                asq->idle_poll_refresh_fp = false;
            }
        }
    }

    return true;
}

/* ========================================================================== *
 * 10. Cooperative Multi-Board Scheduler & Debug Stepper                      *
 * ========================================================================== */

/* Compute max event-free cycles an idle-parked board can jump in O(1). */
static inline uint32_t ft_asq_idle_safe_skip(const PhotonAsq *asq, uint32_t limit) {
    uint32_t skip = limit;
    uint32_t cd   = asq->sync_countdown;
    if (cd != UINT32_C(0x80000000)) {
        if (cd <= 1U) {
            return 0U;
        }
        uint32_t sync_safe = cd - 1U;
        if (sync_safe < skip) {
            skip = sync_safe;
        }
    }
    /* If internal timer IRQ is armed, never skip past .tim crossing bit 31 */
    if ((asq->ssr & (XL8136_SSR_MEN | XL8136_SSR_TIMEN)) ==
        (XL8136_SSR_MEN | XL8136_SSR_TIMEN)) {
        if ((asq->tim & UINT32_C(0x80000000)) != 0U || asq->tim == 0U) {
            return 0U;
        }
        if (asq->tim < skip) {
            skip = asq->tim;
        }
    }
    return skip;
}

/* Fast-forward an idle-parked board up to `budget` cycles in O(1) per sync segment.
 * Returns cycles consumed (may be < budget if woken mid-burst by EXT1 or TIM). */
static uint32_t ft_asq_idle_fast_forward(FrameThrowerCard *card, PhotonBoard *pb,
                                         uint32_t budget) {
    PhotonAsq *asq = &pb->asq;
    uint32_t   k   = 0U;

    while (k < budget) {
        uint32_t rem  = budget - k;
        uint32_t skip = ft_asq_idle_safe_skip(asq, rem);
        if (skip > 0U) {
            if (asq->sync_countdown != UINT32_C(0x80000000)) {
                asq->sync_counter   += skip * 2U;
                asq->sync_countdown -= skip;
            }
            asq->cycle_count      += (uint64_t)skip;
            card->total_asq_cycles += (uint64_t)skip;
            asq->tim              -= skip;
            k                     += skip;
            continue;
        }

        /* Single sync/timer boundary cycle */
        asq->cycle_count++;
        card->total_asq_cycles++;
        uint32_t nt = asq->tim - 1U;
        asq->tim = nt;
        if ((nt & UINT32_C(0x80000000)) != 0U) {
            asq->ssr |= XL8136_SSR_TIMFLG;
            if ((asq->ssr & (XL8136_SSR_MEN | XL8136_SSR_TIMEN)) ==
                (XL8136_SSR_MEN | XL8136_SSR_TIMEN)) {
                asq->idle_parked = false;
            }
        }
        ft_asq_step_sync_fast(card, pb);
        k++;
        if (asq->ext_pending != 0U || !asq->idle_parked) {
            asq->idle_parked = false;
            if (asq->run_state == FT_RUN_IDLE_PARK) {
                asq->run_state = FT_RUN_RUNNING;
            }
            break;
        }
    }
    return k;
}

uint32_t ft_asq_step_cycles(FrameThrowerCard *card, uint32_t max_cycles) {
    if (card == NULL || max_cycles == 0U) {
        return 0U;
    }
    if (max_cycles > FT_MAX_TICK_CYCLES) {
        max_cycles = FT_MAX_TICK_CYCLES;
    }

    uint32_t n_b         = card->num_photons;
    bool     any_running = false;

    for (uint32_t b = 0U; b < n_b; b++) {
        PhotonBoard *pb = &card->boards[b];
        if (ft_board_asq_is_running(pb)) {
            any_running = true;
            ft_asq_decode_dirty_uops(pb);
        } else {
            pb->asq.run_state = FT_RUN_HALTED;
        }
    }

    if (!any_running) {
        /* Still step optional Phase 2 FPU if host released FPU-RESET with ASQ halted */
        for (uint32_t b = 0U; b < n_b; b++) {
            PhotonBoard *pb = &card->boards[b];
            if (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U) {
                ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, max_cycles);
            }
        }
        return 0U;
    }

    uint32_t executed = 0U;
    while (executed < max_cycles) {
        uint32_t rem = max_cycles - executed;

        /* Only enter 1-cycle P3 lockstep when actual P3 traffic/stalls/RX bytes exist! */
        bool p3_lock = false;
        if (n_b > 1U) {
            if (card->p3.active_traffic > 0U) {
                p3_lock = true;
            } else {
                for (uint32_t b = 0U; b < n_b; b++) {
                    if (card->boards[b].asq.p3_stalled || card->p3.rx[b].count > 0U) {
                        p3_lock = true;
                        break;
                    }
                }
            }
        }

        /* O(1) whole-card fast-forward when every running board is idle-parked */
        if (!p3_lock) {
            bool     all_parked = true;
            uint32_t running_cnt = 0U;
            uint32_t min_skip   = rem;
            for (uint32_t b = 0U; b < n_b; b++) {
                PhotonBoard *pb = &card->boards[b];
                if (!ft_board_asq_is_running(pb)) {
                    continue;
                }
                running_cnt++;
                if (!pb->asq.idle_parked ||
                    pb->asq.ext_pending != 0U ||
                    (pb->main_control & (FT_MC_INTERRUPT | FT_MC_SINGLE_STEP)) != 0U ||
                    !ft_board_fpu_is_idle(pb)) {
                    all_parked = false;
                    break;
                }
                uint32_t s = ft_asq_idle_safe_skip(&pb->asq, min_skip);
                if (s < min_skip) {
                    min_skip = s;
                }
                if (min_skip == 0U) {
                    all_parked = false;
                    break;
                }
            }
            if (running_cnt == 0U) {
                break;
            }
            if (all_parked && min_skip > 0U) {
                for (uint32_t b = 0U; b < n_b; b++) {
                    PhotonBoard *pb = &card->boards[b];
                    if (!ft_board_asq_is_running(pb)) {
                        continue;
                    }
                    if (pb->asq.sync_countdown != UINT32_C(0x80000000)) {
                        pb->asq.sync_counter   += min_skip * 2U;
                        pb->asq.sync_countdown -= min_skip;
                    }
                    pb->asq.cycle_count    += (uint64_t)min_skip;
                    card->total_asq_cycles += (uint64_t)min_skip;
                    pb->asq.tim            -= min_skip;
                    if (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U) {
                        ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, min_skip);
                    }
                }
                executed += min_skip;
                continue;
            }
        }

        uint32_t burst = p3_lock ? 1U : ((rem < FT_SCHED_BURST_CYCLES) ? rem : FT_SCHED_BURST_CYCLES);

        uint32_t active_boards  = 0U;
        uint32_t stalled_boards = 0U;

        for (uint32_t b = 0U; b < n_b; b++) {
            PhotonBoard *pb = &card->boards[b];
            if (!ft_board_asq_is_running(pb)) {
                pb->asq.run_state = FT_RUN_HALTED;
                continue;
            }
            active_boards++;

            uint32_t k = 0U;
            if (pb->asq.idle_parked && pb->asq.ext_pending == 0U &&
                (pb->main_control & (FT_MC_INTERRUPT | FT_MC_SINGLE_STEP)) == 0U &&
                ft_board_fpu_is_idle(pb)) {
                k = ft_asq_idle_fast_forward(card, pb, burst);
            }

            while (k < burst) {
                if (!ft_asq_step_one_cycle(card, pb)) {
                    break;
                }
                k++;
                if ((pb->main_control & FT_MC_SINGLE_STEP) != 0U &&
                    (pb->asq.no_preempt_run == 0U)) {
                    pb->main_control &= ~FT_MC_RUN;
                    pb->asq.run_state = FT_RUN_SINGLE_STEP;
                    break;
                }
                /* If P3 activity starts mid-burst on a multi-board system, break immediately
                 * so sibling boards catch up and lockstep engages on the next cycle. */
                if (!p3_lock && n_b > 1U &&
                    (card->p3.active_traffic > 0U || pb->asq.p3_stalled)) {
                    if (b == 0U && k < burst) {
                        burst = k;
                    }
                    break;
                }
                if (pb->asq.idle_parked) {
                    if (k < burst && pb->asq.ext_pending == 0U &&
                        (pb->main_control & (FT_MC_INTERRUPT | FT_MC_SINGLE_STEP)) == 0U &&
                        ft_board_fpu_is_idle(pb)) {
                        k += ft_asq_idle_fast_forward(card, pb, burst - k);
                    }
                    if (pb->asq.idle_parked) {
                        break;
                    }
                }
            }

            /* Step optional Phase 2 TMS34082 FPU alongside ASQ for exact cycles run */
            if (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U && k > 0U) {
                ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, k);
            }

            if (pb->asq.p3_stalled) {
                stalled_boards++;
            }
        }

        if (card->p3.active_traffic > 0U) {
            card->p3.active_traffic = (card->p3.active_traffic > burst)
                                          ? (card->p3.active_traffic - burst) : 0U;
        }

        if (active_boards > 1U && stalled_boards == active_boards) {
            card->p3.deadlock_cycles += burst;
            if (card->p3.deadlock_cycles >= FT_P3_DEADLOCK_LIMIT) {
                ft_record_hazard(card, 0U, ft_asq_full_pc(&card->boards[0].asq),
                                 FT_HAZARD_P3_DEADLOCK, card->p3.deadlock_cycles);
                card->p3.deadlock_cycles = 0U;
                executed += burst;
                break;
            }
        } else {
            card->p3.deadlock_cycles = 0U;
        }

        executed += burst;
        if (active_boards == 0U) {
            break;
        }
    }

    return executed;
}

uint32_t ft_asq_debug_step(FrameThrowerCard *card, int32_t slot_or_neg1_all,
                           uint32_t steps) {
    if (card == NULL || steps == 0U) {
        return 0U;
    }
    uint32_t start_slot = 0U;
    uint32_t end_slot   = card->num_photons;
    if (slot_or_neg1_all >= 0) {
        if ((uint32_t)slot_or_neg1_all >= card->num_photons) {
            return 0U;
        }
        start_slot = (uint32_t)slot_or_neg1_all;
        end_slot   = start_slot + 1U;
    }

    for (uint32_t b = start_slot; b < end_slot; b++) {
        ft_asq_decode_dirty_uops(&card->boards[b]);
        ft_asq_wake_idle(&card->boards[b]);
    }

    uint32_t done = 0U;
    for (uint32_t s = 0U; s < steps; s++) {
        bool progressed = false;
        for (uint32_t b = start_slot; b < end_slot; b++) {
            PhotonBoard *pb = &card->boards[b];
            if (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U) {
                ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, 1U);
            }
            if (ft_asq_step_one_cycle(card, pb)) {
                progressed = true;
            }
        }
        if (!progressed) {
            break;
        }
        done++;
    }
    return done;
}

/* ========================================================================== *
 * 11. Live Board Diagnostics & Full Register Readout (Side-Effect-Free)      *
 * ========================================================================== */

void ft_asq_fill_board_status(const FrameThrowerCard *card, uint32_t slot,
                              FrameThrowerBoardStatus *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (card == NULL || slot >= card->num_photons) {
        return;
    }
    const PhotonBoard *pb  = &card->boards[slot];
    const PhotonAsq   *asq = &pb->asq;

    out->present           = true;
    out->slot              = slot;
    out->component         = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    out->pc                = asq->ca & 0x7FFFU;
    out->intr_level        = asq->intr_level & 1U;
    out->stack_depth       = asq->sp;
    out->asq_running       = ft_board_asq_is_running(pb);
    out->asq_stalled       = asq->in_abort || asq->p3_stalled;
    out->idle_parked       = asq->idle_parked;
    out->p3_stalled        = asq->p3_stalled;
    out->run_state         = asq->run_state;
    out->main_control      = pb->main_control;
    out->video_config      = pb->video_config;
    out->interboard_ctrl   = pb->interboard_ctrl;
    out->asq_comm          = pb->asq_comm;
    out->fpu_control       = pb->fpu_control;
    out->frame_pointer     = (pb->scratchpad != NULL) ? pb->scratchpad[FT_SPAD_FRAME_POINTER] : 0U;
    out->bit_frame_pointer = (pb->scratchpad != NULL) ? pb->scratchpad[FT_SPAD_BIT_FRAME_POINTER] : 0U;
    out->p3_rx_depth       = card->p3.rx[slot].count;
    out->p3_tx_stalls      = card->p3.rx[slot].tx_stalls;
    out->fpu_present       = (pb->fpu != NULL);
    if (pb->fpu != NULL) {
        uint32_t cr = 0U;
        uint32_t st = 0U;
        ft_fpu_get_status(pb->fpu, &out->fpu_running, &out->fpu_coint, &out->fpu_pc, &cr, &st);
    }
    out->cycle_count    = asq->cycle_count;
    out->sync_irq_count = asq->sync_irq_count;
    out->ext2_irq_count = asq->ext2_irq_count;
    out->ext4_irq_count = asq->ext4_irq_count;
    out->hazard_count   = asq->hazard_count;
    out->main_hash      = pb->main_hash;
    out->sync_hash      = pb->sync_hash;
    out->latched_mode   = card->latched_mode;
}

void ft_asq_fill_board_regs(const FrameThrowerCard *card, uint32_t slot,
                            FrameThrowerBoardRegs *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (card == NULL || slot >= card->num_photons) {
        return;
    }
    const PhotonBoard *pb  = &card->boards[slot];
    const PhotonAsq   *asq = &pb->asq;

    out->present     = true;
    out->slot        = slot;
    out->ca          = asq->ca & 0x7FFFU;
    out->next_ca     = asq->next_ca;
    out->intr_level  = asq->intr_level & 1U;
    out->sp          = asq->sp;
    out->ssr         = asq->ssr;
    out->tim         = asq->tim;
    out->iea         = asq->iea;
    out->ifa         = asq->ifa;
    out->brk         = asq->brk;
    out->ibr         = asq->ibr;
    out->ext_pending = asq->ext_pending;
    out->neut_next   = asq->neut_next;
    out->delay_slot  = asq->delay_slot;

    memcpy(out->r, asq->r, sizeof(out->r));
    memcpy(out->rp, asq->rp, sizeof(out->rp));
    out->bank_sel = asq->bank_sel;
    out->psr      = ft_asq_pack_psr(asq);
    out->adr      = asq->adr;
    out->am       = asq->am;
    out->al       = asq->al;
    out->flr      = asq->flr;
    out->sar      = asq->sar;

    out->sync_control         = asq->sync_control;
    out->sync_timing          = asq->sync_timing;
    out->blank_timing         = asq->blank_timing;
    out->diff_op0             = asq->diff_op0;
    out->diff_acc             = asq->diff_acc;
    out->diff_op1             = asq->diff_op1;
    out->addr_gen_op0         = asq->addr_gen_op0;
    out->addr_gen_ctrl        = asq->addr_gen_ctrl;
    out->addr_gen_op1         = asq->addr_gen_op1;
    out->addr_gen_acc         = asq->addr_gen_acc;
    out->addr_gen_last_edge   = asq->addr_gen_last_edge;
    out->dp_addr_acc          = asq->dp_addr_acc;
    out->dp_addr_inc          = asq->dp_addr_inc;
    out->fg_inc               = asq->fg_inc;
    out->fg_curr_addr         = asq->fg_curr_addr;
    out->fg_next_addr         = asq->fg_next_addr;
    out->fg_curr_count        = asq->fg_curr_count;
    out->fg_next_count        = asq->fg_next_count;
    out->pix_mult_in          = asq->pix_mult_in;
    out->pix_mult_prod        = asq->pix_mult_prod;
    out->pix_mult_prod_fudged = asq->pix_mult_prod_fudged;
    out->soft_matte_sum       = asq->soft_matte_sum;
    out->bus_comm             = pb->asq_comm & 0xFFU;

    out->main_control    = pb->main_control;
    out->video_config    = pb->video_config;
    out->interboard_ctrl = pb->interboard_ctrl;
    memcpy(out->display_mem_mode, pb->display_mem_mode, sizeof(out->display_mem_mode));
    memcpy(out->dp_plane_mask, pb->dp.plane_mask, sizeof(out->dp_plane_mask));
    memcpy(out->dp_alu, pb->dp.dp_alu, sizeof(out->dp_alu));
    memcpy(out->dp_fill_data_a, pb->dp.fill_data_a, sizeof(out->dp_fill_data_a));
    memcpy(out->dp_fill_data_b, pb->dp.fill_data_b, sizeof(out->dp_fill_data_b));
    memcpy(out->dp_config, pb->dp.dp_config, sizeof(out->dp_config));
    out->dp_draw_ctrl  = pb->dp.draw_ctrl;
    out->dp_src_shift  = pb->dp.src_shift;
    out->dp_mask_shift = pb->dp.mask_shift;

    out->fpu_present = (pb->fpu != NULL);
    if (pb->fpu != NULL) {
        ft_fpu_get_status(pb->fpu, &out->fpu_running, &out->fpu_coint,
                          &out->fpu_pc, &out->fpu_cr, &out->fpu_st);
    }
}

/* ========================================================================== *
 * 12. Side-Effect-Free 56-Bit ASQ Disassembler (C11 Port of xl8000.lisp)     *
 * ========================================================================== */

static const char *ft_dis_rcs_wreg(uint32_t ext2) {
    switch (ext2) {
    case 0x06U: return ".tim";
    case 0x08U: return ".ssr";
    case 0x0AU: return ".iea";
    case 0x0CU: return ".ifa";
    case 0x0EU: return ".brk";
    case 0x0FU: return ".ibr";
    default:    return NULL;
    }
}

static const char *ft_dis_rcs_rreg(uint32_t ext2) {
    switch (ext2) {
    case 0x07U: return ".tim";
    case 0x09U: return ".ssr";
    case 0x0BU: return ".iea";
    case 0x0DU: return ".ifa";
    default:    return NULL;
    }
}

static const char *ft_dis_ad_wreg(uint32_t reg5) {
    switch (reg5 & 0x1FU) {
    case 0x00U: return "asq:sync-control";
    case 0x01U: return "asq:sync-test";
    case 0x02U: return "asq:sync-timing";
    case 0x04U: return "asq:blank-timing";
    case 0x05U: return "asq:diff-op0";
    case 0x06U: return "asq:diff-acc";
    case 0x07U: return "asq:diff-op1";
    case 0x09U: return "asq:addr-gen-op0";
    case 0x0AU: return "asq:addr-gen-ctrl";
    case 0x0BU: return "asq:addr-gen-op1";
    case 0x0CU: return "asq:addr-gen-acc";
    case 0x0EU: return "asq:addr-gen-last-edge";
    case 0x10U: return "asq:dp-addr-acc";
    case 0x11U: return "asq:dp-addr-inc";
    case 0x12U: return "asq:fg-inc";
    case 0x14U: return "asq:fg-curr-addr";
    case 0x15U: return "asq:fg-next-addr";
    case 0x16U: return "asq:fg-curr-count";
    case 0x17U: return "asq:fg-next-count";
    case 0x18U: return "asq:pix-mult-in";
    case 0x19U: return "asq:pix-mult-prod-to-in";
    case 0x1EU: return "asq:bus-comm";
    case 0x1FU: return "asq:refresh-cnt-reset";
    default:    return NULL;
    }
}

static const char *ft_dis_ad_rreg(uint32_t reg5) {
    switch (reg5 & 0x1FU) {
    case 0x00U: return "asq:sync-control";
    case 0x02U: return "asq:sync-timing";
    case 0x04U: return "asq:blank-timing";
    case 0x06U: return "asq:diff-acc";
    case 0x08U: return "asq:ad";
    case 0x0AU: return "asq:addr-gen-ctrl";
    case 0x0CU: return "asq:addr-gen-acc";
    case 0x0EU: return "asq:addr-gen-last-edge";
    case 0x10U: return "asq:dp-addr-acc";
    case 0x12U: return "asq:fg-inc";
    case 0x14U: return "asq:fg-curr-addr";
    case 0x16U: return "asq:fg-curr-count";
    case 0x18U: return "asq:soft-matte-sum";
    case 0x1AU: return "asq:pix-mult-prod";
    case 0x1CU: return "asq:pix-mult-prod-fudged";
    case 0x1EU: return "asq:bus-comm";
    default:    return NULL;
    }
}

static bool ft_dis_xl8137(uint32_t op24, char *buf, size_t cap) {
    static const char *const k_cn[4]     = { "", ".ge", ".ov", ".gt" };
    static const char *const k_siz[4]    = { "b", "h", "t", "w" };
    static const char *const k_fpcn[4]   = { "p3-src", "p3-dst", "diff-sign", "fpu-coint" };
    static const char *const k_arith[14] = {
        "addu", "subu", "addcu", "subbu", "addi", "rsubi", "add",
        "sub",  "addc0", "subc0", "addc", "subb", "addic", "rsubic"
    };
    static const char *const k_logic[16] = {
        "set1", "nand", "orn2", "not", "orn", "not", "xnor", "nor",
        "or",   "xor",  "mov",  "nand2", "mov", "andn", "and", "clr"
    };

    uint32_t top3   = (op24 >> 21) & 7U;
    uint32_t ra     = (op24 >> 16) & 31U;
    uint32_t f2     = (op24 >> 11) & 31U;
    uint32_t rb     = op24 & 31U;
    int32_t  imm5   = ft_sext32(rb, 5U);
    uint32_t uimm16 = op24 & 0xFFFFU;
    int32_t  imm16  = ft_sext32(uimm16, 16U);

    switch (top3) {
    case 0U: {
        uint32_t len = (f2 == 0U) ? 32U : f2;
        uint32_t shf = (op24 >> 6) & 31U;
        bool     m   = ((op24 >> 5) & 1U) != 0U;
        (void)snprintf(buf, cap, "%s r%u, r%u[%u,%u]", m ? "mrg" : "dep", ra, rb, shf, len);
        return false;
    }
    case 1U: {
        uint32_t len = (f2 == 0U) ? 32U : f2;
        uint32_t shf = (op24 >> 6) & 31U;
        if (((op24 >> 5) & 1U) == 0U) {
            (void)snprintf(buf, cap, "ext r%u, r%u[%u,%u]", ra, rb, shf, len);
        } else {
            (void)snprintf(buf, cap, "mrgi r%u, %d[%u,%u]", ra, imm5, shf, len);
        }
        return false;
    }
    case 2U:
        (void)snprintf(buf, cap, "ldhi r%u, #x%04X", ra, uimm16);
        return false;
    case 3U:
        (void)snprintf(buf, cap, "mhwhi r%u, #x%04X", ra, uimm16);
        return false;
    case 4U:
        if (((op24 >> 8) & 7U) == 7U) {
            uint32_t ext = (op24 >> 5) & 7U;
            uint32_t len = (f2 == 0U) ? 32U : f2;
            switch (ext) {
            case 0U: (void)snprintf(buf, cap, "ddep r%u, r%u[.sar,%u]", ra, rb, len); break;
            case 1U: (void)snprintf(buf, cap, "ddep r%u, r%u[.sar,.flr]", ra, rb); break;
            case 2U: (void)snprintf(buf, cap, "dmrg r%u, r%u[.sar,%u]", ra, rb, len); break;
            case 3U: (void)snprintf(buf, cap, "dmrg r%u, r%u[.sar,.flr]", ra, rb); break;
            case 4U: (void)snprintf(buf, cap, "dext r%u, r%u[.sar,%u]", ra, rb, len); break;
            case 5U: (void)snprintf(buf, cap, "dext r%u, r%u[.sar,.flr]", ra, rb); break;
            default: (void)snprintf(buf, cap, "dfld?%u r%u, r%u", ext, ra, rb); break;
            }
        } else {
            uint32_t ext = (op24 >> 7) & 0x0FU;
            uint32_t cn  = (op24 >> 5) & 3U;
            if (ext < 14U) {
                if (ext == 4U || ext == 12U) {
                    (void)snprintf(buf, cap, "%s%s r%u, r%u, %d", k_arith[ext], k_cn[cn], f2, ra, imm5);
                } else if (ext == 5U || ext == 13U) {
                    (void)snprintf(buf, cap, "%s%s r%u, %d, r%u", k_arith[ext], k_cn[cn], f2, imm5, ra);
                } else if (ext == 1U || ext == 3U || ext == 7U || ext == 9U || ext == 11U) {
                    (void)snprintf(buf, cap, "%s%s r%u, r%u, r%u", k_arith[ext], k_cn[cn], f2, rb, ra);
                } else {
                    (void)snprintf(buf, cap, "%s%s r%u, r%u, r%u", k_arith[ext], k_cn[cn], f2, ra, rb);
                }
            } else {
                (void)snprintf(buf, cap, "arith?%u r%u, r%u, r%u", ext, f2, ra, rb);
            }
        }
        return false;
    case 5U:
        if (((op24 >> 10) & 1U) != 0U) {
            int32_t imm10 = ft_sext32(op24 & 0x3FFU, 10U);
            (void)snprintf(buf, cap, "addi10 r%u, r%u, %d", f2, ra, imm10);
        } else {
            uint32_t    ext = (op24 >> 6) & 0x0FU;
            const char *suf = (((op24 >> 5) & 1U) != 0U) ? ".bnz" : "";
            if (ext == 0x0FU || ext == 0x00U) {
                (void)snprintf(buf, cap, "%s%s r%u", k_logic[ext], suf, f2);
            } else if (ext == 0x0CU || ext == 0x03U) {
                (void)snprintf(buf, cap, "%s%s r%u, r%u", k_logic[ext], suf, f2, ra);
            } else if (ext == 0x0AU || ext == 0x05U) {
                (void)snprintf(buf, cap, "%s%s r%u, r%u", k_logic[ext], suf, f2, rb);
            } else if (ext == 0x0BU || ext == 0x02U) {
                (void)snprintf(buf, cap, "%s%s r%u, r%u, r%u", k_logic[ext], suf, f2, rb, ra);
            } else {
                (void)snprintf(buf, cap, "%s%s r%u, r%u, r%u", k_logic[ext], suf, f2, ra, rb);
            }
        }
        return false;
    case 6U:
        if (imm16 >= 0) {
            (void)snprintf(buf, cap, "adr r%u+#x%X", ra, (uint32_t)imm16);
        } else {
            (void)snprintf(buf, cap, "adr r%u-#x%X", ra, (uint32_t)(-imm16));
        }
        return false;
    case 7U:
    default:
        if (((op24 >> 10) & 1U) == 0U) {
            uint32_t sel = (op24 >> 19) & 3U;
            if (op24 == UINT32_C(0xE00000)) {
                (void)snprintf(buf, cap, "nop");
            } else if ((op24 & UINT32_C(0xE7FFFF)) == UINT32_C(0xE00000)) {
                (void)snprintf(buf, cap, "fpcn:%s", k_fpcn[sel]);
            } else {
                (void)snprintf(buf, cap, "cop #x%06X (fpcn:%s)", op24, k_fpcn[sel]);
            }
            return true;
        }
        if (((op24 >> 7) & 0x0FU) == 0x0FU) {
            uint32_t sub = (op24 >> 5) & 3U;
            if (sub == 0U) {
                bool     st_p = ((op24 >> 14) & 1U) != 0U;
                bool     e    = ((op24 >> 15) & 1U) != 0U;
                bool     s    = ((op24 >> 13) & 1U) != 0U;
                uint32_t siz  = (op24 >> 11) & 3U;
                if (!st_p) {
                    (void)snprintf(buf, cap, "algnl.%s%s r%u, r%u", s ? "s" : "u", k_siz[siz], ra, rb);
                } else if (e) {
                    (void)snprintf(buf, cap, "algns.raw.%s r%u", k_siz[siz], ra);
                } else {
                    (void)snprintf(buf, cap, "algns.%s%s r%u", s ? "s" : "u", k_siz[siz], rb);
                }
            } else if (sub == 1U) {
                (void)snprintf(buf, cap, "bmrg r%u, r%u, r%u", f2, ra, rb);
            } else if (sub == 2U) {
                (void)snprintf(buf, cap, "pexch r%u, r%u, %u", ra, rb, f2);
            } else {
                switch (f2) {
                case 0x00U: (void)snprintf(buf, cap, "mul r%u, r%u", ra, rb); break;
                case 0x02U: (void)snprintf(buf, cap, "div r%u, r%u", ra, rb); break;
                case 0x03U: (void)snprintf(buf, cap, "ldamal r%u, r%u", ra, rb); break;
                case 0x04U: (void)snprintf(buf, cap, "mov r%u, .al", ra); break;
                case 0x05U: (void)snprintf(buf, cap, "amadd r%u, r%u", ra, rb); break;
                case 0x06U: (void)snprintf(buf, cap, "amaddis r%u, %d", ra, imm5); break;
                case 0x07U:
                    if (imm5 == 0) {
                        (void)snprintf(buf, cap, "mov r%u, .am", ra);
                    } else {
                        (void)snprintf(buf, cap, "amaddi r%u, %d", ra, imm5);
                    }
                    break;
                case 0x08U: (void)snprintf(buf, cap, "prienc r%u, r%u", ra, rb); break;
                case 0x0AU: (void)snprintf(buf, cap, "mov .flr, r%u", rb); break;
                case 0x0BU: (void)snprintf(buf, cap, "mov .sar, r%u", rb); break;
                case 0x10U: (void)snprintf(buf, cap, "mov r%u, .psr", ra); break;
                case 0x11U: (void)snprintf(buf, cap, "mov r%u, .adr", ra); break;
                case 0x12U: (void)snprintf(buf, cap, "swpsr r%u, r%u", ra, rb); break;
                case 0x13U: (void)snprintf(buf, cap, "ldpsrad r%u, r%u", ra, rb); break;
                case 0x18U: (void)snprintf(buf, cap, "ad.adr"); break;
                case 0x1CU: (void)snprintf(buf, cap, "swbank r%u", ra); break;
                case 0x1DU: (void)snprintf(buf, cap, "swbank"); break;
                default:    (void)snprintf(buf, cap, "misc?%u r%u, r%u", f2, ra, rb); break;
                }
            }
        } else {
            static const char *const k_adr[7] = {
                "adra", "adrai", "adrb", "adrbi", "adr", "adri", "addx"
            };
            uint32_t ext = (op24 >> 7) & 7U;
            uint32_t ixs = (op24 >> 5) & 3U;
            char     shb[24];
            if ((ext & 1U) != 0U) {
                if (ixs == 0U) {
                    (void)snprintf(shb, sizeof(shb), "(%d)", imm5);
                } else {
                    (void)snprintf(shb, sizeof(shb), "(%d<<%u)", imm5, ixs);
                }
            } else {
                if (ixs == 0U) {
                    (void)snprintf(shb, sizeof(shb), "r%u", rb);
                } else {
                    (void)snprintf(shb, sizeof(shb), "r%u<<%u", rb, ixs);
                }
            }
            if (ext <= 3U) {
                (void)snprintf(buf, cap, "%s r%u, r%u+%s", k_adr[ext], f2, ra, shb);
            } else if (ext <= 5U) {
                (void)snprintf(buf, cap, "%s r%u+%s", k_adr[ext], ra, shb);
            } else if (ext == 6U) {
                (void)snprintf(buf, cap, "addx r%u, r%u, %s", f2, ra, shb);
            } else {
                (void)snprintf(buf, cap, "adr?%u #x%06X", ext, op24);
            }
        }
        return false;
    }
}

static void ft_dis_append(char *dst, size_t cap, size_t *pos, const char *s) {
    if (*pos + 1U >= cap || s == NULL) {
        return;
    }
    int n = snprintf(dst + *pos, cap - *pos, "%s", s);
    if (n > 0) {
        size_t adv = (size_t)n;
        *pos = (*pos + adv < cap) ? (*pos + adv) : (cap - 1U);
    }
}

static void ft_dis_bank1(uint32_t b1, char *buf, size_t cap) {
    static const char *const k_misc_md[13] = {
        NULL, "dp-wr", "dp-rd", "ras-rd", "ras-wr", "precharge",
        "rst-src", "rst-msk", "rst-dst", "rst-all", "pop-sd", "pop-msk", "pop-all"
    };
    static const char *const k_pix_src[8] = {
        "ad", "src", "msk", "dst", "zero", "ones", "draw", "p3-rx"
    };
    static const char *const k_umisc[8] = {
        NULL, "loc-wr", "loc-rd", "sync-ack", "bus-irq-ack", "dsf", "soft-matte-dbus", "fg-ack"
    };

    buf[0] = '\0';
    b1 &= UINT32_C(0x00FFFFFF);
    if (b1 == 0U) {
        return;
    }

    size_t pos = 0U;
    bool   any = false;
    char   tmp[64];

#define FT_DIS_TAG(str)                                  \
    do {                                                 \
        if (any) {                                       \
            ft_dis_append(buf, cap, &pos, " ");          \
        }                                                \
        ft_dis_append(buf, cap, &pos, (str));            \
        any = true;                                      \
    } while (0)

    uint32_t md = b1 & 0x3FU;
    if ((b1 & (UINT32_C(1) << 23)) != 0U) {
        const char *rn = ft_dis_ad_wreg(md & 0x1FU);
        if (rn != NULL) {
            (void)snprintf(tmp, sizeof(tmp), "alt-ad-wr:%s", rn);
        } else {
            (void)snprintf(tmp, sizeof(tmp), "alt-ad-wr:#o%03o", (unsigned)(0100U + (md & 0x1FU)));
        }
        FT_DIS_TAG(tmp);
    } else if (md != 0U) {
        uint32_t grp = (md >> 4) & 3U;
        uint32_t sub = md & 0x0FU;
        if (grp == 0U) {
            if (sub < 13U && k_misc_md[sub] != NULL) {
                FT_DIS_TAG(k_misc_md[sub]);
            } else {
                (void)snprintf(tmp, sizeof(tmp), "mem-spare=#o%02o", (unsigned)md);
                FT_DIS_TAG(tmp);
            }
        } else if (grp == 1U) {
            (void)snprintf(tmp, sizeof(tmp), "eras(%s%s%s)",
                           (sub & 8U) ? "cas," : "",
                           (sub & 4U) ? "we," : "",
                           (sub & 2U) ? "dtoe" : "");
            FT_DIS_TAG(tmp);
        } else if (grp == 2U) {
            if (sub == 1U)      FT_DIS_TAG("cas-rd:push-src");
            else if (sub == 2U) FT_DIS_TAG("cas-rd:push-msk");
            else if (sub == 3U) FT_DIS_TAG("cas-rd:push-dst");
            else if (sub == 8U) FT_DIS_TAG("cas-rd:bus");
            else if (sub > 8U) {
                (void)snprintf(tmp, sizeof(tmp), "cas-rd:bus+%u", sub - 8U);
                FT_DIS_TAG(tmp);
            } else {
                (void)snprintf(tmp, sizeof(tmp), "cas-rd:#o%02o", (unsigned)md);
                FT_DIS_TAG(tmp);
            }
        } else {
            (void)snprintf(tmp, sizeof(tmp), "cas-wr(%s%s%s%s)",
                           (sub & 8U) ? "pop-sd," : "",
                           (sub & 4U) ? "pop-msk," : "",
                           (sub & 2U) ? "e1," : "",
                           (sub & 1U) ? "e2" : "");
            FT_DIS_TAG(tmp);
        }
    }

    if ((b1 & (UINT32_C(1) << 6)) != 0U) {
        FT_DIS_TAG("no-preempt");
    }

    uint32_t pp7 = (b1 >> 7) & 0x7FU;
    if (pp7 != 0U) {
        uint32_t sc = (pp7 >> 4) & 7U;
        uint32_t mdst = pp7 & 3U;
        const char *mname = (mdst == 1U) ? "fg" : (mdst == 2U) ? "bg" : (mdst == 3U) ? "matte" : "";
        (void)snprintf(tmp, sizeof(tmp), "pix(%s->%s%s%s)",
                       k_pix_src[sc], mname,
                       (pp7 & 8U) ? ",dp-msk" : "",
                       (pp7 & 4U) ? ",p3-tx" : "");
        FT_DIS_TAG(tmp);
    }

    uint32_t pipe = (b1 >> 14) & 3U;
    if (pipe == 1U)      FT_DIS_TAG("pipe-sd");
    else if (pipe == 2U) FT_DIS_TAG("pipe-msk");
    else if (pipe == 3U) FT_DIS_TAG("pipe-all");

    if ((b1 & (UINT32_C(1) << 16)) != 0U) FT_DIS_TAG("dp-agen");
    if ((b1 & (UINT32_C(1) << 17)) != 0U) FT_DIS_TAG("diff-eng");

    uint32_t um = (b1 >> 18) & 7U;
    if (um != 0U && k_umisc[um] != NULL) {
        FT_DIS_TAG(k_umisc[um]);
    }
    if ((b1 & (UINT32_C(1) << 21)) != 0U) FT_DIS_TAG("addr-gen");
    if ((b1 & (UINT32_C(1) << 22)) != 0U) FT_DIS_TAG("spare-b22");

#undef FT_DIS_TAG
}

size_t ft_asq_disasm_words(uint32_t addr, uint32_t bank0, uint32_t bank1,
                           char *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0U) {
        return 0U;
    }
    out_buf[0] = '\0';

    char seq_buf[80];
    char ipu_buf[80];
    char b1_buf[128];
    seq_buf[0] = '\0';
    ipu_buf[0] = '\0';
    b1_buf[0]  = '\0';

    uint32_t hi8  = (bank0 >> 24) & 0xFFU;
    uint32_t hi4  = (bank0 >> 28) & 0x0FU;
    uint32_t hi3  = (bank0 >> 29) & 7U;
    uint32_t hi2  = (bank0 >> 30) & 3U;
    uint32_t lo24 = bank0 & UINT32_C(0x00FFFFFF);
    uint32_t pc15 = addr & 0x7FFFU;

    if (hi4 == 1U) {
        uint32_t tgt = (uint32_t)((int32_t)pc15 + ft_sext32(bank0 & UINT32_C(0x0FFFFFFF), 28U)) & 0x7FFFU;
        (void)snprintf(seq_buf, sizeof(seq_buf), "bsr #x%04X", tgt);
    } else if (hi8 == 0x00U) {
        uint32_t op3   = (bank0 >> 21) & 7U;
        uint32_t ra    = (bank0 >> 16) & 31U;
        uint32_t ext2  = (bank0 >> 11) & 31U;
        uint32_t sub11 = bank0 & 0x7FFU;
        uint32_t cop2  = (bank0 >> 22) & 3U;
        if (ext2 == 0x05U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "rfi0");
        } else if (cop2 == 3U && ext2 == 0x02U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "trap #x%03X", sub11);
        } else if (op3 == 0U && ext2 == 0U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "push r%u", ra);
        } else if (op3 == 4U && ext2 == 0U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "push .adbus");
        } else if (op3 == 2U && ext2 == 0U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "pop r%u", ra);
        } else if (op3 == 5U && ext2 == 0U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "pop .adbus");
        } else if (op3 == 2U && ext2 == 1U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "peek r%u", ra);
        } else if (op3 == 5U && ext2 == 1U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "peek .adbus");
        } else if (op3 == 1U) {
            if ((ext2 & 0x10U) != 0U) {
                uint32_t    extn = ext2 & 15U;
                const char *rn   = (extn >= 8U && extn <= 11U)
                                       ? ft_dis_ad_wreg(((extn - 8U) << 3) | ((sub11 >> 8) & 7U))
                                       : NULL;
                if (rn != NULL) {
                    (void)snprintf(seq_buf, sizeof(seq_buf), "mov r%u, %s", ra, rn);
                } else {
                    (void)snprintf(seq_buf, sizeof(seq_buf), "mov r%u, ext-w%u:#x%03X", ra, extn, sub11);
                }
            } else {
                const char *rn = ft_dis_rcs_wreg(ext2);
                (void)snprintf(seq_buf, sizeof(seq_buf), "mov r%u, %s", ra, rn ? rn : "rcs?");
            }
        } else if (op3 == 3U) {
            if ((ext2 & 0x10U) != 0U) {
                uint32_t    extn = ext2 & 15U;
                const char *rn   = (extn == 15U && sub11 == 0U)
                                       ? "asq:ila"
                                       : ((extn <= 3U)
                                              ? ft_dis_ad_rreg((extn << 3) | ((sub11 >> 8) & 7U))
                                              : NULL);
                if (rn != NULL) {
                    (void)snprintf(seq_buf, sizeof(seq_buf), "mov %s, r%u", rn, ra);
                } else {
                    (void)snprintf(seq_buf, sizeof(seq_buf), "mov ext-r%u:#x%03X, r%u", extn, sub11, ra);
                }
            } else {
                const char *rn = ft_dis_rcs_rreg(ext2);
                (void)snprintf(seq_buf, sizeof(seq_buf), "mov %s, r%u", rn ? rn : "rcs?", ra);
            }
        } else {
            (void)snprintf(seq_buf, sizeof(seq_buf), "rcs00 #x%08X", bank0);
        }
    } else if (hi8 == 0x01U || hi8 == 0x02U || hi8 == 0x03U) {
        const char *mn  = (hi8 == 0x01U) ? "sob" : (hi8 == 0x02U) ? "br" : "brp";
        uint32_t    tgt = (uint32_t)((int32_t)pc15 + ft_sext32(lo24, 24U)) & 0x7FFFU;
        (void)snprintf(seq_buf, sizeof(seq_buf), "%s #x%04X", mn, tgt);
    } else {
        bool cop_p = ft_dis_xl8137(lo24, ipu_buf, sizeof(ipu_buf));
        if (hi2 == 1U) {
            bool     c_bit = ((bank0 >> 29) & 1U) != 0U;
            uint32_t tgt   = (pc15 + ((bank0 >> 24) & 31U)) & 0x7FFFU;
            const char *mn = cop_p ? (c_bit ? "bfpt" : "bfpf") : (c_bit ? "bt" : "bf");
            (void)snprintf(seq_buf, sizeof(seq_buf), "%s #x%04X", mn, tgt);
        } else if (hi3 == 1U) {
            int32_t  disp = (int32_t)((bank0 >> 24) & 31U) - 32;
            uint32_t tgt  = (uint32_t)((int32_t)pc15 + disp) & 0x7FFFU;
            (void)snprintf(seq_buf, sizeof(seq_buf), "shsob #x%04X", tgt);
        } else if (hi3 == 4U) {
            int32_t  disp = ft_sext32((bank0 >> 24) & 31U, 5U);
            uint32_t tgt  = (uint32_t)((int32_t)pc15 + disp) & 0x7FFFU;
            (void)snprintf(seq_buf, sizeof(seq_buf), "shbr #x%04X", tgt);
        } else if (hi3 == 5U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "stc c%u", (bank0 >> 24) & 31U);
        } else if (hi3 == 6U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "ld r%u", (bank0 >> 24) & 31U);
        } else if (hi3 == 7U) {
            (void)snprintf(seq_buf, sizeof(seq_buf), "ldc c%u", (bank0 >> 24) & 31U);
        } else {
            switch (hi8) {
            case 0x04U: (void)snprintf(seq_buf, sizeof(seq_buf), "rfi1"); break;
            case 0x05U: (void)snprintf(seq_buf, sizeof(seq_buf), "revneut"); break;
            case 0x06U: (void)snprintf(seq_buf, sizeof(seq_buf), "cont"); break;
            case 0x07U: (void)snprintf(seq_buf, sizeof(seq_buf), "loop"); break;
            case 0x08U: (void)snprintf(seq_buf, sizeof(seq_buf), "%s", cop_p ? "endloop.fpf" : "endloop.f"); break;
            case 0x09U: (void)snprintf(seq_buf, sizeof(seq_buf), "st"); break;
            case 0x0AU: (void)snprintf(seq_buf, sizeof(seq_buf), "bsrstk"); break;
            case 0x0BU: (void)snprintf(seq_buf, sizeof(seq_buf), "ovneut"); break;
            case 0x0CU: (void)snprintf(seq_buf, sizeof(seq_buf), "%s", cop_p ? "endloop.fpt" : "endloop.t"); break;
            case 0x0DU: (void)snprintf(seq_buf, sizeof(seq_buf), "rts"); break;
            case 0x0EU: (void)snprintf(seq_buf, sizeof(seq_buf), "brstkp"); break;
            case 0x0FU: (void)snprintf(seq_buf, sizeof(seq_buf), "ovneuti"); break;
            default:    (void)snprintf(seq_buf, sizeof(seq_buf), "seq?#x%02X", hi8); break;
            }
        }
    }

    ft_dis_bank1(bank1, b1_buf, sizeof(b1_buf));

    int n = 0;
    if (ipu_buf[0] != '\0' && strcmp(seq_buf, "cont") == 0) {
        if (b1_buf[0] != '\0') {
            n = snprintf(out_buf, out_cap, "%s  [%s]", ipu_buf, b1_buf);
        } else {
            n = snprintf(out_buf, out_cap, "%s", ipu_buf);
        }
    } else if (ipu_buf[0] != '\0' && strcmp(ipu_buf, "nop") != 0) {
        if (b1_buf[0] != '\0') {
            n = snprintf(out_buf, out_cap, "%s ; %s  [%s]", seq_buf, ipu_buf, b1_buf);
        } else {
            n = snprintf(out_buf, out_cap, "%s ; %s", seq_buf, ipu_buf);
        }
    } else {
        if (b1_buf[0] != '\0') {
            n = snprintf(out_buf, out_cap, "%s  [%s]", seq_buf, b1_buf);
        } else {
            n = snprintf(out_buf, out_cap, "%s", seq_buf);
        }
    }

    if (n < 0) {
        out_buf[0] = '\0';
        return 0U;
    }
    size_t len = (size_t)n;
    return (len < out_cap) ? len : (out_cap - 1U);
}
