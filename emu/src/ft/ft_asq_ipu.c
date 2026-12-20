/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_ipu.c — PHOTON ASQ companion ASIC, P3 fabric & XL-8137 IPU execution
 */

#include "ft_asq_lle_internal.h"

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

void ft_asq_recompute_pixel_mult(PhotonAsq *asq) {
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
            asq->sync_clk_frac  = 0U;
            asq->sync_out       = false;
            asq->blank_out      = false;
            asq->intr_out       = false;
            asq->sync_countdown = UINT32_C(0x80000000);
            if (card != NULL && pb->slot == 0U) {
                card->scanline_accum = 0U;
            }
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
    case 0x14U: /* asq:fg-curr-addr: write loads fg_next_addr<26:0> per §12.2 */
        asq->fg_curr_addr = asq->fg_next_addr & UINT32_C(0x07FFFFFF);
        break;
    case 0x15U: /* asq:fg-next-addr */
        asq->fg_next_addr = val;
        break;
    case 0x16U: /* asq:fg-curr-count: write loads fg_next_count<5:0> per §12.2 */
        asq->fg_curr_count = asq->fg_next_count & 0x3FU;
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

void ft_asq_ad_queue_write(FrameThrowerCard *card, PhotonBoard *pb,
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

void ft_asq_ad_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb) {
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

uint32_t ft_asq_ad_read_reg(const PhotonBoard *pb, uint8_t reg5) {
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
    case 0x14U: return (asq->fg_next_addr & UINT32_C(0xF8000000)) |
                       (asq->fg_curr_addr & UINT32_C(0x07FFFFFF));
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

void ft_asq_tick_sync_engine(FrameThrowerCard *card, PhotonBoard *pb) {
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
            uint32_t prev_blk_tim = asq->blank_timing;
            uint32_t scf          = asq->sync_clk_frac;
            uint32_t vis_cur      = scf & FT_SCF_VIS_CUR_MASK;
            uint32_t vis_last     = (scf & FT_SCF_VIS_LAST_MASK) >> FT_SCF_VIS_LAST_SHIFT;
            uint32_t freset_pipe  = (scf & FT_SCF_FRESET_MASK) >> FT_SCF_FRESET_SHIFT;
            bool     prev_broad   = (scf & FT_SCF_PREV_BROAD) != 0U;
            bool     prev_unblk   = (scf & FT_SCF_PREV_UNBLANK) != 0U;
            bool     prev_v       = ((scf & FT_SCF_PREV_VS_ANY) != 0U) ||
                                    ((asq->sync_control & ASQ_SYNC_VERT_FLAG) != 0U);
            asq->sync_control = asq->sync_control_next;
            asq->sync_timing  = asq->sync_timing_next;
            asq->blank_timing = asq->blank_timing_next;
            if (asq->blank_timing != prev_blk_tim && asq->idle_parked) {
                ft_asq_wake_idle(pb);
            }
            /* Refresh cached thresholds if double-buffered regs changed mid-cycle */
            sync_on   = asq->sync_timing & 0x3FFU;
            sync_off  = (asq->sync_timing >> 16) & 0x3FFU;
            blank_on  = asq->blank_timing & 0x3FFU;
            blank_off = (asq->blank_timing >> 16) & 0x3FFU;
            intr_on   = asq->sync_control & ASQ_SYNC_INTR_ON_MASK;

            /* Composite sync separator (local §6.10 & sync §11.2/11.3):
             * Detect vertical sync from either broad composite sync serration pulses
             * (sync_off > sync_on / 2, e.g. Zenith 0x16A/0x18E) OR ASQ_SYNC_VERT_FLAG. */
            bool cur_broad = (sync_on > 0U) && (sync_off * 2U > sync_on);
            bool cur_vflag = (asq->sync_control & ASQ_SYNC_VERT_FLAG) != 0U;
            bool cur_v     = cur_broad || cur_vflag;
            bool cur_unblk = (blank_on != blank_off);

            if (cur_broad) {
                freset_pipe = 0U;
            } else if (prev_broad) {
                freset_pipe = 1U;
            } else if (freset_pipe > 0U && freset_pipe < 15U) {
                freset_pipe++;
            }

            if (cur_v) {
                pb->video_config |= FT_VC_VERTICAL;
            } else {
                pb->video_config &= ~FT_VC_VERTICAL;
            }
            pb->video_config |= FT_VC_SYNC_PRESENT;
            if (!prev_v && cur_v) {
                /* Rising edge of vertical sync: toggle field & advance frame counters */
                pb->video_config ^= FT_VC_EVEN_FIELD;
                if (pb->slot == 0U ||
                    ((pb->video_config & FT_VC_BP_SYNC_OUT_ENA) != 0U &&
                     (card->boards[0].video_config & FT_VC_BP_SYNC_OUT_ENA) == 0U)) {
                    card->vblank_count++;
                    card->frame_counter++;
                }
            }
            /* Per local §6.10: FRAME RESET IN (<26>) pulses on the 2nd hsync period
             * after the last vertical serration pulse (and remains asserted across the
             * 3rd hsync for sync programs like zenith with a 3-line post-serration wait,
             * as well as during post-serration ASQ_SYNC_VERT_FLAG equalization). */
            bool frame_reset = (freset_pipe == 2U || freset_pipe == 3U) ||
                               (cur_vflag && !cur_broad) ||
                               (!prev_v && cur_v);
            if (frame_reset) {
                pb->video_config |= FT_VC_FRAME_RESET;
            } else {
                pb->video_config &= ~FT_VC_FRAME_RESET;
            }

            /* Track exact unblanked active video lines per field (sync §11.3:
             * blank_on == blank_off asserts continuous vertical blanking). */
            if (cur_unblk) {
                if (vis_cur < 4095U) {
                    vis_cur++;
                }
            } else {
                if (prev_unblk && vis_cur >= 64U) {
                    vis_last = vis_cur;
                    bool is_master = (pb->video_config & FT_VC_BP_SYNC_OUT_ENA) != 0U;
                    bool any_master = false;
                    for (uint32_t b = 0U; b < card->num_photons; b++) {
                        if ((card->boards[b].video_config & FT_VC_BP_SYNC_OUT_ENA) != 0U) {
                            any_master = true;
                            break;
                        }
                    }
                    if (is_master || (!any_master && pb->slot == 0U)) {
                        uint32_t old_last = (uint32_t)(card->scanline_accum & FT_SLA_VIS_LAST_MASK);
                        uint32_t old_prev = (uint32_t)((card->scanline_accum & FT_SLA_VIS_PREV_MASK) >>
                                                       FT_SLA_VIS_PREV_SHIFT);
                        card->scanline_accum = ((uint64_t)old_last << FT_SLA_VIS_PREV_SHIFT) |
                                               (uint64_t)vis_last;
                        if (vis_last != old_last || old_last != old_prev) {
                            card->dirty_seq++;
                        }
                    }
                }
                vis_cur = 0U;
            }

            asq->sync_clk_frac =
                (vis_cur & FT_SCF_VIS_CUR_MASK) |
                ((vis_last << FT_SCF_VIS_LAST_SHIFT) & FT_SCF_VIS_LAST_MASK) |
                ((freset_pipe << FT_SCF_FRESET_SHIFT) & FT_SCF_FRESET_MASK) |
                (cur_broad ? FT_SCF_PREV_BROAD : 0U) |
                (cur_unblk ? FT_SCF_PREV_UNBLANK : 0U) |
                (cur_v ? FT_SCF_PREV_VS_ANY : 0U);

            if ((asq->sync_control & ASQ_SYNC_RESET) != 0U || sync_on == 0U) {
                break;
            }
        } else {
            asq->sync_counter = c + 1U;
        }
    }
    ft_asq_recompute_sync_countdown(asq);
}

void ft_asq_step_sync_fast(FrameThrowerCard *card, PhotonBoard *pb) {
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
 * 6. FtP3Fabric Interboard 8-Bit Bus (TX / RX / Incremental Bitmasks)        *
 * ========================================================================== */

bool ft_p3_rx_ready(const FrameThrowerCard *card, uint32_t slot) {
    return (slot < card->num_photons) && (((card->p3.rx_nonempty_mask >> slot) & 1U) != 0U);
}

bool ft_p3_tx_ready(const FrameThrowerCard *card, uint32_t src_slot) {
    return (src_slot < card->num_photons) && (((card->p3.tx_ready_mask >> src_slot) & 1U) != 0U);
}

void ft_p3_send_byte(FrameThrowerCard *card, uint32_t src_slot, uint8_t val) {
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
    bool     bcast        = (pb->interboard_ctrl & FT_IB_BROADCAST) != 0U;
    uint32_t dst_c        = (pb->interboard_ctrl & FT_IB_WRITE_ADDR_MASK) >> FT_IB_WRITE_ADDR_SHIFT;
    bool     full_changed = false;

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (b == src_slot) {
            continue;
        }
        if ((card->boards[b].interboard_ctrl & FT_IB_ENABLE) == 0U) {
            continue;
        }
        uint32_t comp = (card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
        if (bcast || comp == (dst_c & 3U)) {
            FtP3SlotFifo *q        = &card->p3.rx[b];
            uint16_t      prev_cnt = q->count;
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
            card->p3.rx_nonempty_mask |= (uint8_t)(1U << b);
            if (prev_cnt < FT_P3_RX_FIFO_CAP && q->count >= FT_P3_RX_FIFO_CAP) {
                card->p3.rx_full_mask |= (uint8_t)(1U << b);
                full_changed = true;
            }
            ft_asq_wake_idle(&card->boards[b]);
        }
    }
    if (FT_UNLIKELY(full_changed)) {
        ft_p3_recompute_tx_ready(card);
    }
}

uint8_t ft_p3_recv_byte(FrameThrowerCard *card, uint32_t dst_slot) {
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
    bool    was_full = (q->count >= FT_P3_RX_FIFO_CAP);
    uint8_t val      = q->data[q->head];
    q->head          = (uint16_t)((q->head + 1U) % FT_P3_RX_FIFO_CAP);
    q->count--;
    if (q->count == 0U) {
        card->p3.rx_nonempty_mask &= (uint8_t)(~(1U << dst_slot));
    }
    if (FT_UNLIKELY(was_full && q->count < FT_P3_RX_FIFO_CAP)) {
        card->p3.rx_full_mask &= (uint8_t)(~(1U << dst_slot));
        ft_p3_recompute_tx_ready(card);
    }
    return val;
}

/* ========================================================================== *
 * 8. Weitek XL-8137 IPU 24-Bit Operation Execution                           *
 * ========================================================================== */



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

uint32_t ft_xl8137_pexch(uint32_t v, uint32_t p) {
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

uint32_t ft_xl8137_field_dep_mrg(uint32_t ra_val, uint32_t rb_val,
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

uint32_t ft_xl8137_field_ext(uint32_t rb_val, uint32_t shf, uint32_t len_raw) {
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

void ft_xl8137_exec(const FrameThrowerCard *card, PhotonBoard *pb,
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

