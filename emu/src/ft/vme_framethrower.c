/*
 * SPDX-License-Identifier: MIT
 *
 * vme_framethrower.c — VME dispatch, 12 MHz scheduler, IRQ/IACK & VmeDeviceOps
 */

#include "ft_vme_internal.h"

/* ========================================================================== *
 * 2. IRQ Notification, RAMDAC Init, Storage Lifecycle & Reset Domains        *
 * ========================================================================== */

void ft_notify_irq_change(FrameThrowerCard *card) {
    if (card == NULL || card->board == NULL || card->board->vme == NULL) {
        return;
    }
    vme_bus_refresh_irqs(card->board);
    uint32_t vme_bits = vme_bus_pending_merlin_irqs(card->board->vme);
    if ((card->board->vme_int_req_vec & UINT32_C(0x80000000)) != 0U) {
        vme_bits |= UINT32_C(0x08);
    }
    card->board->irq_active_cached =
        (card->board->irq_active_cached & ~UINT32_C(0x0C)) |
        (vme_bits & card->board->irq_ctrl.raw & UINT32_C(0x0C));
}

void ft_init_board_ramdac(PhotonBoard *pb, bool ccu_primary) {
    if (pb == NULL) {
        return;
    }
    for (uint32_t seg = 0U; seg < 4U; seg++) {
        for (uint32_t i = 0U; i < 256U; i++) {
            uint32_t idx = seg * 256U + i;
            uint32_t v = i;
            if (ccu_primary && i == 1U) {
                v = 0xFFU;
            }
            pb->ramdac_primary[idx] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
        }
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        pb->ramdac_alt[i] = (UINT32_C(0xFF) << 24) | (i << 16) | (i << 8) | i;
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        uint32_t v = (i == 0U) ? 0U : 0xFFU;
        pb->ramdac_ovl[i] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
    }

    memset(pb->ramdac_ctrl, 0, sizeof(pb->ramdac_ctrl));
    /* 0x200 ID-REG: Brooktree Bt461/Bt462 170 MHz high-speed grade ($4D per
     * 1989 Brooktree Databook p. 5-144; 4 parallel 8-bit RAMDAC lanes) */
    pb->ramdac_ctrl[0] = UINT32_C(0x4D4D4D4D); /* 0x200 ID-REG */
    pb->ramdac_ctrl[1] = UINT32_C(0x50505050); /* 0x201 CR0 */
    pb->ramdac_ctrl[2] = UINT32_C(0x00000000); /* 0x202 CR1 */
    pb->ramdac_ctrl[3] = UINT32_C(0xC8C8C8C8); /* 0x203 CR2 */
    if (ccu_primary) {
        pb->ramdac_ctrl[4] = UINT32_C(0x01010101); /* 0x204 PIXEL-READ-MASK-LOW */
        pb->ramdac_ctrl[5] = UINT32_C(0x00000000); /* 0x205 PIXEL-READ-MASK-HIGH */
    } else {
        pb->ramdac_ctrl[4] = UINT32_C(0xFFFFFFFF); /* 0x204 PIXEL-READ-MASK-LOW */
        pb->ramdac_ctrl[5] = UINT32_C(0x03030303); /* 0x205 PIXEL-READ-MASK-HIGH */
    }
    pb->ramdac_ctrl[8] = UINT32_C(0x1F1F1F1F); /* 0x208 OVERLAY-READ-MASK */
}

static void ft_reset_board_dp(PhotonBoard *pb, uint32_t slot) {
    memset(&pb->dp, 0, sizeof(pb->dp));
    for (uint32_t i = 0U; i < 4U; i++) {
        pb->dp.plane_mask[i]  = UINT32_C(0xFFFFFFFF);
        pb->dp.dp_alu[i]      = UINT32_C(0x00000055); /* 3-ARG-ALU(TV:ALU-SETA) */
        pb->dp.fill_data_a[i] = UINT32_C(0xFFFFFFFF);
        pb->dp.fill_data_b[i] = UINT32_C(0x00000000);
    }
    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        uint32_t bp = ((slot & 3U) * 8U + d) & FT_DP_CFG_BITPLANE_MASK;
        pb->dp.dp_config[d] = bp |
                              ((d == 0U) ? FT_DP_CFG_REG_READ_ENA : 0U) |
                              FT_DP_CFG_DPS_8; /* 0x100 = 8 DPs/board */
        pb->dp.draw_data_inc[d] = 1U;
        pb->dp.draw_data[d]     = 0U;
    }
    pb->dp.draw_ctrl  = 0U;
    pb->dp.src_shift  = 0U;
    pb->dp.mask_shift = 0U;
}

/* Reset Domain 1: SOFT-RESET (SYSRESET) — clears VME interface & VMEBUS-INTERRUPT only */
static void ft_board_soft_reset(FrameThrowerCard *card, uint32_t slot) {
    PhotonBoard *pb = &card->boards[slot];
    pb->vme_interrupt = 0U;
    pb->irq_level     = 0U;
    pb->irq_vector    = VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
    pb->irq_pending   = false;
}

/* Reset Domain 2: HARD-RESET — clears MAIN-CONTROL (except RUN), INTERBOARD, sets FPU-RESET=1 */
static void ft_board_hard_reset(FrameThrowerCard *card, uint32_t slot) {
    PhotonBoard *pb = &card->boards[slot];
    uint32_t keep_run = pb->main_control & FT_MC_RUN;
    pb->main_control = keep_run |
                       ((card->num_photons > 1U) ? FT_MC_BABY_BACKPLANE : 0U) |
                       FT_MC_INTERBOARD_FIFO_FULL_N;
    pb->interboard_ctrl = 0U;
    pb->fpu_control     = FT_FPU_CTRL_RESET;
    if (pb->fpu != NULL) {
        ft_fpu_reset(pb->fpu, true);
    }
    ft_reset_board_dp(pb, slot);
}

/* Reset Domain 3: VIDEO-CONTROL-RESET — clears VIDEO-CONFIGURATION<23:0> & resets VDP regs */
static void ft_board_video_reset(FrameThrowerCard *card, uint32_t slot, bool cold_init) {
    PhotonBoard *pb = &card->boards[slot];
    pb->pan              = 0U;
    pb->zoom             = 0U;
    pb->vdp_ctrl2        = cold_init ? 0U : FT_VDP2_FOLDED_MODE;
    pb->vdp_ctrl3        = 0U;
    pb->line_start_0     = 0U;
    pb->line_start_1     = 0U;
    pb->line_length_0    = cold_init ? (uint32_t)(((card->width >> 2) - 2U) & 0xFFU) : 0U;
    pb->line_length_1    = cold_init ? (uint32_t)((((card->width >> 2) - 2U) >> 8) & 0xFFU) : 0x03U;
    pb->vdp_line_count   = 0U;
    pb->video_backtiming = 0U;
    if (cold_init) {
        pb->video_config = FT_VC_RESET_VIDEO_N | FT_VC_SYNC_PRESENT;
    } else {
        pb->video_config = (pb->video_config & UINT32_C(0x3F000000)) | FT_VC_SYNC_PRESENT;
        pb->video_config &= ~FT_VC_CLOCK_ERROR;
    }
}

/* Reset Domain 4: ASQ-RUN-ENA-RESET — clears MAIN-CONTROL.RUN<18> & FRAMEGRABBER-ENA<20> */
static void ft_board_asq_run_reset(FrameThrowerCard *card, uint32_t slot) {
    PhotonBoard *pb = &card->boards[slot];
    pb->main_control      &= ~FT_MC_RUN;
    pb->framegrabber_ctrl &= ~FT_FG_CTRL_ENABLE;
}

void ft_reset_board_state(FrameThrowerCard *card, uint32_t slot) {
    if (card == NULL || slot >= FT_NUM_PHOTONS) {
        return;
    }
    PhotonBoard *pb = &card->boards[slot];
    pb->slot = slot;

    ft_board_soft_reset(card, slot);
    ft_board_hard_reset(card, slot);
    ft_board_asq_run_reset(card, slot);
    ft_board_video_reset(card, slot, true);

    memset(pb->display_mem_mode, 0, sizeof(pb->display_mem_mode));
    if (card->ccu_primary) {
        pb->display_mem_mode[0] = FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE;
    }
    pb->display_mem_config = UINT32_C(0x00000001);
    pb->refresh_period     = 371U;
    pb->refresh_count      = 0U;
    pb->asq_comm           = 0U;

    /* Power-on usable MAIN-CONTROL defaults:
     *   COMPONENT=slot, DP-ENABLE=1, MEM-RESET_N=1, ASQ-RESET_N=1,
     *   GLOBAL-ACCESS-ENA=1 & GLOBAL-READ-ENA=1 (each board drives its own
     *   COMPONENT byte lane on 4B global reads; 1B drives full 32 bits),
     *   BABY-BACKPLANE=1 iff 4-board, INTERBOARD-FIFO-FULL_N=1. */
    pb->main_control = FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N |
                       ((slot & 3U) << FT_MC_COMPONENT_SHIFT) |
                       FT_MC_ASQ_RESET_N | FT_MC_GLOBAL_ACCESS_ENA |
                       FT_MC_GLOBAL_READ_ENA |
                       ((card->num_photons > 1U) ? FT_MC_BABY_BACKPLANE : 0U) |
                       FT_MC_INTERBOARD_FIFO_FULL_N;
    pb->framegrabber_ctrl = 0U;
    pb->interboard_ctrl   = 0U;
    pb->ramdac_addr       = 0U;
    pb->ramdac_addr_lo    = 0U;
    pb->ramdac_addr_hi    = 0U;
    pb->debug_memory        = 0U;
    pb->debug_trace_wr      = 0U;
    pb->debug_trace_rd      = 0U;
    pb->debug_trace_count   = 0U;
    pb->debug_trace_phase   = 0U;
    pb->debug_trace_enabled = card->cfg.strict_hazards;

    ft_init_board_ramdac(pb, card->ccu_primary);

    if (pb->vram != NULL) {
        memset(pb->vram, 0, FT_BOARD_VRAM_BYTES);
    }
    pb->vram_is_planar = false;
    pb->has_avx2       = card->has_avx2;
    if (pb->scratchpad != NULL) {
        memset(pb->scratchpad, 0, (size_t)FT_SPAD_WORDS * sizeof(uint32_t));
        pb->scratchpad[FT_SPAD_FRAME_POINTER] = FT_SPAD_MAIN_QUEUE;
        pb->scratchpad[FT_SPAD_VERTICAL_FP]   = FT_SPAD_VERTICAL_QUEUE;
        pb->scratchpad[FT_SPAD_MAIN_QUEUE]    = FT_OP_EXECUTE_WAIT;
    }
    if (pb->ucode_bank0 != NULL) {
        memset(pb->ucode_bank0, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
    if (pb->ucode_bank1 != NULL) {
        memset(pb->ucode_bank1, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
    if (pb->debug_trace != NULL) {
        memset(pb->debug_trace, 0, (size_t)FT_ASQ_DEBUG_MEM_DEPTH * sizeof(uint32_t));
    }

    memset(pb->uop_dirty, 0xFF, sizeof(pb->uop_dirty));
    pb->uop_any_dirty    = true;
    pb->ucode_hash_dirty = true;
    pb->ucode_gen++;
    if (pb->uop_cache != NULL) {
        memset(pb->uop_cache, 0, (size_t)FT_UCODE_WORDS * sizeof(FtMicroOp));
    }
    ft_board_mark_all_bulk_dirty(pb);

    ft_asq_reset_board(card, slot, true);
    pb->main_hash = FT_UCODE_HASH_ZERO_MAIN;
    pb->sync_hash = FT_UCODE_HASH_ZERO_SYNC;
}

void ft_free_card_storage(FrameThrowerCard *card) {
    if (card == NULL) {
        return;
    }
    if (card->asq_jit != NULL) {
        ft_asq_jit_destroy(card->asq_jit);
        card->asq_jit = NULL;
    }
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        PhotonBoard *pb = &card->boards[b];
        free(pb->vram_raw);
        free(pb->scratchpad);
        free(pb->ucode_bank0);
        free(pb->ucode_bank1);
        free(pb->uop_cache);
        free(pb->debug_trace);
        if (pb->fpu != NULL) {
            ft_fpu_destroy(pb->fpu);
        }
        pb->vram_raw       = NULL;
        pb->vram           = NULL;
        pb->vram_is_planar = false;
        pb->scratchpad     = NULL;
        pb->ucode_bank0    = NULL;
        pb->ucode_bank1    = NULL;
        pb->uop_cache      = NULL;
        pb->debug_trace    = NULL;
        pb->fpu            = NULL;
    }
}

bool ft_alloc_card_storage(FrameThrowerCard *card, uint32_t num_photons) {
    if (card == NULL || num_photons == 0U || num_photons > FT_NUM_PHOTONS) {
        return false;
    }

    uint8_t   *new_vram_raw[FT_NUM_PHOTONS] = { NULL, NULL, NULL, NULL };
    uint8_t   *new_vram[FT_NUM_PHOTONS]     = { NULL, NULL, NULL, NULL };
    uint32_t  *new_spad[FT_NUM_PHOTONS]     = { NULL, NULL, NULL, NULL };
    uint32_t  *new_ucode0[FT_NUM_PHOTONS]   = { NULL, NULL, NULL, NULL };
    uint32_t  *new_ucode1[FT_NUM_PHOTONS]   = { NULL, NULL, NULL, NULL };
    uint32_t  *new_trace[FT_NUM_PHOTONS]    = { NULL, NULL, NULL, NULL };
    PhotonFpu *new_fpu[FT_NUM_PHOTONS]      = { NULL, NULL, NULL, NULL };
    bool       ok = true;

    for (uint32_t b = 0U; b < num_photons; b++) {
        /* Pure ISO C11 32-byte alignment via over-allocation (ZERO OS headers) */
        new_vram_raw[b] = (uint8_t *)calloc(1U, FT_BOARD_VRAM_BYTES + 32U);
        if (new_vram_raw[b] != NULL) {
            uintptr_t aligned = ((uintptr_t)new_vram_raw[b] + (uintptr_t)31U) & ~(uintptr_t)31U;
            new_vram[b] = (uint8_t *)aligned;
        }
        new_spad[b]   = (uint32_t *)calloc(FT_SPAD_WORDS, sizeof(uint32_t));
        new_ucode0[b] = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        new_ucode1[b] = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        new_trace[b]  = (uint32_t *)calloc(FT_ASQ_DEBUG_MEM_DEPTH, sizeof(uint32_t));
        if (card->cfg.fpu_enabled) {
            new_fpu[b] = ft_fpu_create();
            if (new_fpu[b] == NULL) {
                ok = false;
                break;
            }
        }
        if (new_vram_raw[b] == NULL || new_spad[b] == NULL ||
            new_ucode0[b] == NULL || new_ucode1[b] == NULL ||
            new_trace[b] == NULL) {
            ok = false;
            break;
        }
    }

    if (!ok) {
        for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
            free(new_vram_raw[b]);
            free(new_spad[b]);
            free(new_ucode0[b]);
            free(new_ucode1[b]);
            free(new_trace[b]);
            if (new_fpu[b] != NULL) {
                ft_fpu_destroy(new_fpu[b]);
            }
        }
        return false;
    }

    ft_free_card_storage(card);

    for (uint32_t b = 0U; b < num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        pb->slot                = b;
        pb->vram_raw            = new_vram_raw[b];
        pb->vram                = new_vram[b];
        pb->vram_is_planar      = false;
        pb->has_avx2            = card->has_avx2;
        pb->scratchpad          = new_spad[b];
        pb->ucode_bank0         = new_ucode0[b];
        pb->ucode_bank1         = new_ucode1[b];
        pb->debug_trace         = new_trace[b];
        pb->debug_trace_enabled = card->cfg.strict_hazards;
        pb->fpu                 = new_fpu[b];
        memset(pb->uop_dirty, 0xFF, sizeof(pb->uop_dirty));
        pb->uop_any_dirty    = true;
        pb->ucode_hash_dirty = true;
        pb->ucode_gen++;
        ft_board_mark_all_bulk_dirty(pb);
    }
    card->num_photons = num_photons;
    return true;
}

/* ========================================================================== *
 * 3. Hazards, Switchover Log, Mode Latch & Derived State Rebuild             *
 * ========================================================================== */

void ft_record_hazard(FrameThrowerCard *card, uint32_t slot, uint32_t pc,
                      FrameThrowerHazardKind kind, uint32_t detail) {
    if (card == NULL || kind == FT_HAZARD_NONE || kind >= FT_HAZARD_KIND_COUNT) {
        return;
    }
    uint64_t cyc = (slot < card->num_photons) ? card->boards[slot].asq.cycle_count
                                              : card->total_asq_cycles;
    if (slot < card->num_photons) {
        card->boards[slot].asq.hazard_count++;
    }
    card->total_hazards++;

    FrameThrowerHazardEntry *e = &card->hazards[card->hazard_head];
    e->cycle      = cyc;
    e->board_slot = slot;
    e->pc         = pc;
    e->kind       = kind;
    e->detail     = detail;

    card->hazard_head = (card->hazard_head + 1U) % FT_HAZARD_RING_CAP;
    if (card->hazard_count < FT_HAZARD_RING_CAP) {
        card->hazard_count++;
    }

    if (card->cfg.strict_hazards) {
        fprintf(stderr,
                "FrameThrower STRICT hazard: board=%u pc=0x%04X(lvl=%u) kind=%u detail=0x%08X cyc=%" PRIu64 "\n",
                slot, pc & UINT32_C(0x7FFF), (pc >> 31) & 1U, (unsigned)kind, detail, cyc);
    }
}

void ft_record_switchover(FrameThrowerCard *card,
                          FrameThrowerExecMode prev_mode,
                          FrameThrowerExecMode new_mode,
                          uint32_t trigger_board, uint32_t reason,
                          const char *profile) {
    if (card == NULL) {
        return;
    }
    FrameThrowerSwitchEvent *ev = &card->switchover_log[card->switchover_head];
    memset(ev, 0, sizeof(*ev));
    ev->seq           = ++card->switchover_seq;
    ev->prev_mode     = prev_mode;
    ev->new_mode      = new_mode;
    ev->trigger_board = trigger_board;
    ev->reason        = reason;
    ft_board_ensure_ucode_hashes(&card->boards[0]);
    ev->main_hash     = card->boards[0].main_hash;
    ev->sync_hash     = card->boards[0].sync_hash;
    if (profile != NULL) {
        snprintf(ev->profile, sizeof(ev->profile), "%s", profile);
    }

    card->switchover_head = (card->switchover_head + 1U) % FT_SWITCH_LOG_CAP;
    if (card->switchover_count < FT_SWITCH_LOG_CAP) {
        card->switchover_count++;
    }
}

void ft_latch_execution_mode(FrameThrowerCard *card,
                             uint32_t trigger_board, uint32_t reason) {
    if (card == NULL) {
        return;
    }

    FrameThrowerExecMode prev_mode  = card->latched_mode;
    FrameThrowerExecMode new_mode   = FT_EXEC_HLE;
    const char          *profile    = "zero-bank";
    uint32_t             eff_reason = reason;
    uint32_t             eff_board  = trigger_board;
    uint32_t             div_board  = UINT32_C(0xFFFFFFFF);

    if (card->cfg.mode == FT_MODE_HLE) {
        /* Forced HLE: skip 32 KW FNV-1a microcode hashing on hot reset/RUN path */
        new_mode   = FT_EXEC_HLE;
        profile    = "forced-hle";
        eff_reason = (reason == 0U) ? 0U : 4U;
    } else if (card->cfg.mode == FT_MODE_LLE) {
        /* Forced LLE: skip 32 KW FNV-1a microcode hashing on hot reset/RUN path */
        new_mode   = FT_EXEC_LLE;
        profile    = "forced-lle";
        eff_reason = (reason == 0U) ? 0U : 4U;
    } else {
        /* FT_MODE_AUTO: default to 56-bit ASQ LLE (HLE partially retired to
         * explicit --framethrower-mode hle). Still compute FNV-1a hashes for
         * telemetry and profile identification when ucode_hash_dirty is set. */
        bool        all_stock = true;
        const char *matched   = "zero-bank";

        for (uint32_t b = 0U; b < card->num_photons; b++) {
            PhotonBoard *pb = &card->boards[b];
            if (pb->ucode_hash_dirty) {
                pb->main_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_MAIN_START, FT_UCODE_MAIN_END);
                pb->sync_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_SYNC_START, FT_UCODE_SYNC_END);
                pb->ucode_hash_dirty = false;
            }

            const char *m_name = ft_lookup_stock_main(pb->main_hash);
            bool        s_ok   = ft_is_stock_sync(pb->sync_hash);
            if (m_name == NULL || !s_ok) {
                all_stock = false;
                if (div_board == UINT32_C(0xFFFFFFFF)) {
                    div_board = b;
                }
            } else if (b == 0U) {
                if (pb->main_hash == FT_UCODE_HASH_ZERO_MAIN &&
                    pb->sync_hash != FT_UCODE_HASH_ZERO_SYNC) {
                    matched = "PHOTON-SYNC:standalone";
                } else {
                    matched = m_name;
                }
            }
        }

        new_mode = FT_EXEC_LLE;
        if (all_stock) {
            profile = matched;
        } else {
            profile    = "custom-ucode";
            eff_reason = 2U;
            if (eff_board == UINT32_C(0xFFFFFFFF)) {
                eff_board = div_board;
            }
        }
    }

    bool changed = (card->switchover_seq == 0U) ||
                   (new_mode != prev_mode) ||
                   (strcmp(card->matched_profile, profile) != 0);

    card->latched_mode            = new_mode;
    card->lle_active              = (new_mode == FT_EXEC_LLE);
    card->ucode_dirty_since_latch = false;
    card->ucode_dirty_warned      = false;
    snprintf(card->matched_profile, sizeof(card->matched_profile), "%s", profile);

    if (changed) {
        ft_record_switchover(card, prev_mode, new_mode, eff_board, eff_reason, profile);
        if (card->cfg.mode == FT_MODE_AUTO && prev_mode == FT_EXEC_HLE &&
            new_mode == FT_EXEC_LLE && reason != 0U) {
            uint32_t db = (div_board < card->num_photons) ? div_board : 0U;
            fprintf(stderr,
                    "FrameThrower AUTO: custom/modified microcode on board %u "
                    "(main=0x%016" PRIX64 " sync=0x%016" PRIX64 "); latching 56-bit ASQ LLE\n",
                    db, card->boards[db].main_hash, card->boards[db].sync_hash);
        }
    }

    if (card->lle_active) {
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            ft_board_ensure_vram_planar(&card->boards[b]);
            if (ft_asq_ensure_uop_cache(&card->boards[b])) {
                ft_asq_decode_dirty_uops(&card->boards[b]);
            }
        }
    }
}

void ft_rebuild_derived_state(FrameThrowerCard *card, bool relatch_mode) {
    if (card == NULL) {
        return;
    }
    card->has_avx2 = ft_dp_detect_avx2();
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        pb->has_avx2 = card->has_avx2;
        ft_dp_invalidate_all_ctx(pb);
        if (card->cfg.mode == FT_MODE_AUTO) {
            pb->main_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_MAIN_START, FT_UCODE_MAIN_END);
            pb->sync_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_SYNC_START, FT_UCODE_SYNC_END);
            pb->ucode_hash_dirty = false;
        } else {
            pb->ucode_hash_dirty = true;
        }
        memset(pb->uop_dirty, 0xFF, sizeof(pb->uop_dirty));
        pb->uop_any_dirty = true;
        pb->ucode_gen++;
        if (pb->uop_cache != NULL) {
            for (uint32_t i = 0U; i < FT_UCODE_WORDS; i++) {
                pb->uop_cache[i].valid = 0U;
            }
        }
    }
    ft_asq_jit_invalidate_all(card);

    if (relatch_mode) {
        ft_latch_execution_mode(card, UINT32_C(0xFFFFFFFF), 3U);
    } else {
        card->lle_active = (card->latched_mode == FT_EXEC_LLE);
        if (card->lle_active) {
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                ft_board_ensure_vram_planar(&card->boards[b]);
                if (ft_asq_ensure_uop_cache(&card->boards[b])) {
                    ft_asq_decode_dirty_uops(&card->boards[b]);
                }
            }
        }
    }

    (void)ft_p3_update_handshakes(card);
    ft_p3_recompute_masks(card);
    card->dirty_seq++;
    ft_notify_irq_change(card);
}

/* ========================================================================== *
 * 4. P3 Interboard Open-Collector Wired-OR Handshakes & Incremental Masks    *
 * ========================================================================== */

void ft_p3_recompute_tx_ready(FrameThrowerCard *card) {
    if (card == NULL) {
        return;
    }
    uint8_t full_mask = card->p3.rx_full_mask;
    uint8_t tx_mask   = 0U;
    uint32_t n_b      = card->num_photons;

    for (uint32_t src = 0U; src < n_b; src++) {
        uint32_t ib = card->boards[src].interboard_ctrl;
        if ((ib & FT_IB_ENABLE) == 0U || full_mask == 0U) {
            tx_mask |= (uint8_t)(1U << src);
            continue;
        }
        bool     bcast = (ib & FT_IB_BROADCAST) != 0U;
        uint32_t dst_c = (ib & FT_IB_WRITE_ADDR_MASK) >> FT_IB_WRITE_ADDR_SHIFT;
        bool     ready = true;
        for (uint32_t b = 0U; b < n_b; b++) {
            if (b == src || ((full_mask >> b) & 1U) == 0U) {
                continue;
            }
            if ((card->boards[b].interboard_ctrl & FT_IB_ENABLE) == 0U) {
                continue;
            }
            uint32_t comp = (card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
            if (bcast || comp == (dst_c & 3U)) {
                ready = false;
                break;
            }
        }
        if (ready) {
            tx_mask |= (uint8_t)(1U << src);
        }
    }
    card->p3.tx_ready_mask = tx_mask;
}

void ft_p3_recompute_masks(FrameThrowerCard *card) {
    if (card == NULL) {
        return;
    }
    uint8_t ne = 0U;
    uint8_t fl = 0U;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        uint16_t cnt = card->p3.rx[b].count;
        if (cnt > 0U) {
            ne |= (uint8_t)(1U << b);
        }
        if (cnt >= FT_P3_RX_FIFO_CAP) {
            fl |= (uint8_t)(1U << b);
        }
    }
    card->p3.rx_nonempty_mask = ne;
    card->p3.rx_full_mask     = fl;
    ft_p3_recompute_tx_ready(card);
}

uint32_t ft_p3_update_handshakes(FrameThrowerCard *card) {
    if (card == NULL) {
        return 0U;
    }
    uint8_t wired = 0U;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        uint32_t ib = card->boards[b].interboard_ctrl;
        for (uint32_t k = 0U; k < 4U; k++) {
            if ((ib & (UINT32_C(1) << (21U + k * 2U))) != 0U) {
                wired |= (uint8_t)(1U << k);
            }
        }
    }
    card->p3.handshake_wired = wired;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        uint32_t ib = card->boards[b].interboard_ctrl;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t in_bit = UINT32_C(1) << (22U + k * 2U);
            if ((wired & (1U << k)) != 0U) {
                ib |= in_bit;
            } else {
                ib &= ~in_bit;
            }
        }
        card->boards[b].interboard_ctrl = ib;
    }
    return (uint32_t)wired;
}

/* ========================================================================== *
 * 8. Full 512 MiB VME Window Dispatch (Read / Peek / Write)                  *
 * ========================================================================== */

static bool ft_read_word32_ex(FrameThrowerCard *card, uint32_t word_off,
                              uint32_t *out, bool is_peek) {
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);

    if (seg == 0U) {
        /* Local device space: 0x00800000..0x00FFFFFF (slots 0..7) */
        if (seg_w >= FT_WORD_LOCAL_SLOT0_BASE) {
            uint32_t slot = (seg_w >> 20) & 7U;
            if (slot < card->num_photons) {
                return ft_board_dev_read_word(card, slot, seg_w & UINT32_C(0x000FFFFF),
                                              out, false, is_peek);
            }
            if (slot >= FT_AVP_SLOT_NTSC && slot < FT_MAX_LOCAL_SLOTS) {
                return ft_avp_dev_read_word(card, slot, seg_w & UINT32_C(0x000FFFFF),
                                            out, is_peek);
            }
            return false;
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF
         * Byte-lane-sliced on 4-board: every board with GLOBAL-ACCESS-ENA<12>=1
         * AND GLOBAL-READ-ENA<13>=1 drives byte lane COMPONENT<4:3>. */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            uint32_t dev_w = seg_w & UINT32_C(0x000FFFFF);
            if (!ft_is_multiboard(card)) {
                const PhotonBoard *pb0 = &card->boards[0];
                if ((pb0->main_control & (FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA)) !=
                    (FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA)) {
                    return false;
                }
                return ft_board_dev_read_word(card, 0U, dev_w, out, false, is_peek);
            }
            uint32_t combined = 0U;
            bool     any      = false;
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                uint32_t mc = card->boards[b].main_control;
                if ((mc & (FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA)) ==
                    (FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA)) {
                    uint32_t bw = 0U;
                    if (ft_board_dev_read_word(card, b, dev_w, &bw, false, is_peek)) {
                        uint32_t comp = (mc & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
                        combined |= (bw & (UINT32_C(0xFF) << (comp * 8U)));
                        any = true;
                    }
                }
            }
            if (!any) {
                return false;
            }
            *out = combined;
            return true;
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->boards[0].display_mem_mode[0];
        if ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) != 0U) {
            return ft_mode0_dp_read(card, seg_w, out);
        }
        if ((m0 & FT_DMM_MODE_ENABLE_BIT) == 0U) {
            return false;
        }
        *out = ft_vram_mode_read(card, m0, seg_w);
        return true;
    }

    /* Segments 1..7: controlled by DISPLAY-MEMORY-MODE-1..7 */
    uint32_t m = card->boards[0].display_mem_mode[seg];
    if ((m & FT_DMM_MODE_ENABLE_BIT) == 0U) {
        return false;
    }
    *out = ft_vram_mode_read(card, m, seg_w);
    return true;
}

static bool ft_write_word32(FrameThrowerCard *card, uint32_t word_off, uint32_t val) {
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);

    if (seg == 0U) {
        /* Local device space: 0x00800000..0x00FFFFFF (slots 0..7) */
        if (seg_w >= FT_WORD_LOCAL_SLOT0_BASE) {
            uint32_t slot = (seg_w >> 20) & 7U;
            if (slot < card->num_photons) {
                return ft_board_dev_write_word(card, slot, seg_w & UINT32_C(0x000FFFFF),
                                               val, false, true);
            }
            if (slot >= FT_AVP_SLOT_NTSC && slot < FT_MAX_LOCAL_SLOTS) {
                return ft_avp_dev_write_word(card, slot, seg_w & UINT32_C(0x000FFFFF), val);
            }
            return false;
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            uint32_t dev_w = seg_w & UINT32_C(0x000FFFFF);
            ft_avp_global_write_word(card, dev_w, val);
            bool any_ok      = false;
            bool started_any = false;
            bool released_any = false;
            bool step_any    = false;
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                if ((card->boards[b].main_control & FT_MC_GLOBAL_ACCESS_ENA) != 0U) {
                    uint32_t prev_mc = card->boards[b].main_control;
                    bool was_run = ft_board_asq_is_running(&card->boards[b]);
                    if (ft_board_dev_write_word(card, b, dev_w, val, false, false)) {
                        any_ok = true;
                    }
                    if (((prev_mc & FT_MC_ASQ_RESET_N) == 0U) &&
                        ((card->boards[b].main_control & FT_MC_ASQ_RESET_N) != 0U)) {
                        released_any = true;
                    }
                    if (!was_run && ft_board_asq_is_running(&card->boards[b])) {
                        started_any = true;
                    }
                    if (card->boards[b].asq.single_step_armed) {
                        step_any = true;
                    }
                }
            }
            if (!any_ok) {
                return false;
            }
            if (dev_w == FT_DEV_MAIN_CONTROL && (released_any || started_any)) {
                ft_latch_execution_mode(card, UINT32_C(0xFFFFFFFF), 1U);
            }
            if (ft_asq_is_running(card)) {
                if (!card->lle_active) {
                    if (started_any ||
                        (dev_w < FT_SPAD_WORDS &&
                         dev_w == (ft_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U)) &&
                         val != FT_OP_EXECUTE_WAIT)) {
                        ft_hle_drain_main_queue_chunky(card);
                    }
                } else if (step_any && dev_w == FT_DEV_MAIN_CONTROL) {
                    (void)ft_asq_debug_step(card, -1, 1U);
                }
            }
            return true;
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->boards[0].display_mem_mode[0];
        if ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) != 0U) {
            return ft_mode0_dp_write(card, seg_w, val);
        }
        if ((m0 & FT_DMM_MODE_ENABLE_BIT) == 0U) {
            return false;
        }
        ft_vram_mode_write(card, m0, seg_w, val);
        return true;
    }

    /* Segments 1..7 */
    uint32_t m = card->boards[0].display_mem_mode[seg];
    if ((m & FT_DMM_MODE_ENABLE_BIT) == 0U) {
        return false;
    }
    ft_vram_mode_write(card, m, seg_w, val);
    return true;
}

static bool ft_vme_read_common(FrameThrowerCard *card, uint32_t vme_addr,
                               uint8_t size, uint32_t *out, bool is_peek) {
    if (card == NULL || out == NULL || vme_addr < card->base_addr) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }
    uint32_t word_off = rel >> 2;
    uint32_t word_val = 0U;
    if (!ft_read_word32_ex(card, word_off, &word_val, is_peek)) {
        return false;
    }
    if (size == 4U) {
        *out = word_val;
        return true;
    }
    if (size == 1U || size == 2U) {
        uint32_t lane  = rel & 3U;
        uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                             ? (8U * (4U - (uint32_t)size - lane))
                             : 0U;
        uint32_t mask  = (UINT32_C(1) << ((uint32_t)size * 8U)) - 1U;
        *out = (word_val >> shift) & mask;
        return true;
    }
    return false;
}

static bool ft_vme_read(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out) {
    (void)amod;
    return ft_vme_read_common((FrameThrowerCard *)ctx, vme_addr, size, out, false);
}

static bool ft_vme_peek(const void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out) {
    (void)amod;
    /* Side-effect-free peek: casts away const solely to share non-mutating decode path */
    return ft_vme_read_common((FrameThrowerCard *)ctx, vme_addr, size, out, true);
}

static bool ft_vme_write(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t val) {
    (void)amod;
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }
    uint32_t word_off = rel >> 2;
    if (size == 4U) {
        return ft_write_word32(card, word_off, val);
    }
    if (size == 1U || size == 2U) {
        uint32_t cur = 0U;
        if (!ft_read_word32_ex(card, word_off, &cur, true)) {
            return false;
        }
        uint32_t lane  = rel & 3U;
        uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                             ? (8U * (4U - (uint32_t)size - lane))
                             : 0U;
        uint32_t mask  = (UINT32_C(1) << ((uint32_t)size * 8U)) - 1U;
        uint32_t merged = (cur & ~(mask << shift)) | ((val & mask) << shift);
        return ft_write_word32(card, word_off, merged);
    }
    return false;
}

/* ========================================================================== *
 * 9. Deterministic 12 MHz Scheduler, RORA VME IRQ/IACK, Reset & Destroy      *
 * ========================================================================== */


static void ft_tick(void *ctx, uint64_t delta_us) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || delta_us == 0U) {
        return;
    }

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if ((pb->main_control & FT_MC_MEM_RESET_N) != 0U) {
            uint32_t period = pb->refresh_period & 0x1FFU;
            uint32_t span   = (512U > period) ? (512U - period) : 1U;
            uint32_t off    = (pb->refresh_count >= period) ? (pb->refresh_count - period) : 0U;
            off = (off + (uint32_t)(delta_us & 0xFFFFU)) % span;
            pb->refresh_count = (period + off) & 0x1FFU;
        }
    }

    if (card->lle_active) {
        uint64_t add_cycles = delta_us * (uint64_t)FT_ASQ_CYCLES_PER_US;
        uint64_t max_credit = (uint64_t)FT_MAX_TICK_CYCLES;
        if (card->virtual_cycle_credit + add_cycles > max_credit) {
            card->virtual_cycle_credit = max_credit;
        } else {
            card->virtual_cycle_credit += add_cycles;
        }

        uint32_t budget = (card->virtual_cycle_credit > (uint64_t)FT_MAX_TICK_CYCLES)
                              ? FT_MAX_TICK_CYCLES
                              : (uint32_t)card->virtual_cycle_credit;
        if (card->avp != NULL) {
            uint32_t lines = (uint32_t)(delta_us / 32U);
            if (lines == 0U && delta_us > 0U) {
                lines = 1U;
            }
            if (lines > 64U) {
                lines = 64U;
            }
            bool interlaced = ft_card_is_interlaced(card);
            uint32_t field_lines = interlaced ? (card->height / 2U) : card->height;
            uint32_t cyc_per_line = (lines > 0U) ? (budget / lines) : budget;
            uint32_t spent = 0U;
            for (uint32_t li = 0U; li < lines; li++) {
                ft_avp_tick_scanline(card, field_lines, interlaced);
                if (cyc_per_line > 0U) {
                    (void)ft_step_lle_and_fpu(card, cyc_per_line);
                    spent += cyc_per_line;
                }
            }
            if (budget > spent) {
                (void)ft_step_lle_and_fpu(card, budget - spent);
            }
            card->virtual_cycle_credit -= (uint64_t)budget;
        } else if (budget > 0U) {
            (void)ft_step_lle_and_fpu(card, budget);
            card->virtual_cycle_credit -= (uint64_t)budget;
        }

        /* Fallback VBLANK heartbeat when Sync Engine is held in reset */
        bool sync_running = false;
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            if (ft_board_asq_is_running(&card->boards[b]) &&
                (card->boards[b].asq.sync_control & (UINT32_C(1) << 11)) == 0U) {
                sync_running = true;
                break;
            }
        }
        if (!sync_running) {
            bool vblank_changed = false;
            card->vblank_accum_us += delta_us;
            while (card->vblank_accum_us >= FT_VBLANK_PERIOD_US) {
                card->vblank_accum_us -= FT_VBLANK_PERIOD_US;
                card->vblank_count++;
                vblank_changed = true;
                for (uint32_t b = 0U; b < card->num_photons; b++) {
                    card->boards[b].video_config ^= FT_VC_EVEN_FIELD;
                }
            }
            bool in_vb = (card->vblank_accum_us < FT_VBLANK_ACTIVE_US);
            if (in_vb != card->prev_vertical) {
                vblank_changed = true;
            }
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                PhotonBoard *pb = &card->boards[b];
                if (in_vb) {
                    pb->video_config |= (FT_VC_VERTICAL | FT_VC_FRAME_RESET);
                } else {
                    pb->video_config &= ~(FT_VC_VERTICAL | FT_VC_FRAME_RESET);
                }
                if (vblank_changed && pb->asq.idle_parked) {
                    pb->asq.idle_parked = false;
                    if (pb->asq.idle_poll_hits > 14U) {
                        pb->asq.idle_poll_hits = 14U;
                    }
                    pb->asq.idle_poll_miss = 0U;
                    if (pb->asq.run_state == FT_RUN_IDLE_PARK) {
                        pb->asq.run_state = FT_RUN_RUNNING;
                    }
                }
            }
            card->prev_vertical = in_vb;
        }
        return;
    }

    /* Non-LLE / HLE AVP scanline cadence */
    if (card->avp != NULL) {
        uint32_t lines = (uint32_t)(delta_us / 32U);
        if (lines == 0U && delta_us > 0U) {
            lines = 1U;
        }
        if (lines > 64U) {
            lines = 64U;
        }
        bool interlaced = ft_card_is_interlaced(card);
        uint32_t field_lines = interlaced ? (card->height / 2U) : card->height;
        for (uint32_t li = 0U; li < lines; li++) {
            ft_avp_tick_scanline(card, field_lines, interlaced);
        }
    }

    /* HLE 60 Hz VBLANK cadence + optional FPU cooperative stepping */
    uint32_t fpu_budget = (delta_us * FT_ASQ_CYCLES_PER_US > FT_MAX_TICK_CYCLES)
                              ? FT_MAX_TICK_CYCLES
                              : (uint32_t)(delta_us * FT_ASQ_CYCLES_PER_US);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if (pb->fpu != NULL && (pb->fpu_control & FT_FPU_CTRL_RESET) == 0U && fpu_budget > 0U) {
            ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, fpu_budget);
        }
    }

    card->vblank_accum_us += delta_us;
    bool vblank_rose = false;
    while (card->vblank_accum_us >= FT_VBLANK_PERIOD_US) {
        card->vblank_accum_us -= FT_VBLANK_PERIOD_US;
        card->vblank_count++;
        vblank_rose = true;
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            card->boards[b].video_config ^= FT_VC_EVEN_FIELD;
        }
    }

    bool in_vblank = (card->vblank_accum_us < FT_VBLANK_ACTIVE_US);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (in_vblank) {
            card->boards[b].video_config |= (FT_VC_VERTICAL | FT_VC_FRAME_RESET);
        } else {
            card->boards[b].video_config &= ~(FT_VC_VERTICAL | FT_VC_FRAME_RESET);
        }
    }

    if (vblank_rose) {
        card->prev_vertical = false; /* Signal rising edge to WAIT_VSYNC_RISING */
        if (card->vsync_wait_pending && ft_asq_is_running(card)) {
            ft_hle_drain_main_queue_chunky(card);
        }
    }
    card->prev_vertical = in_vblank;
}

static uint8_t ft_pending_irq_mask(const void *ctx) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL) {
        return 0U;
    }
    uint8_t mask = 0U;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        if (pb->irq_pending && pb->irq_level >= 1U && pb->irq_level <= 7U) {
            mask |= (uint8_t)(1U << (pb->irq_level - 1U));
        }
    }
    return mask;
}

/* RORA IACK: returns {LEVEL<2:0>, ID<4:0>} and does NOT clear irq_pending */
static bool ft_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || out_vector == NULL) {
        return false;
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if (pb->irq_pending && pb->irq_level == level &&
            pb->irq_vector != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            *out_vector = pb->irq_vector;
            return true;
        }
    }
    return false;
}

static void ft_reset(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }

    memset(&card->p3, 0, sizeof(card->p3));
    card->virtual_cycle_credit    = 0U;
    card->total_asq_cycles        = 0U;
    card->vblank_accum_us         = 0U;
    card->vblank_count            = 0U;
    card->scanline_accum          = 0U;
    card->frame_counter           = 0U;
    card->vram_writes             = 0U;
    card->hle_cmds_executed       = 0U;
    card->hle_unimpl_count        = 0U;
    card->hle_last_unimpl_op      = 0U;
    card->hle_last_unimpl_fp      = 0U;
    card->vram_dirty              = false;
    card->vsync_wait_pending      = false;
    card->prev_vertical           = false;
    card->ucode_dirty_since_latch = false;
    card->ucode_dirty_warned      = false;

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        ft_reset_board_state(card, b);
    }
    if (card->avp != NULL) {
        ft_avp_reset(card->avp);
    }
    ft_asq_jit_invalidate_all(card);

    (void)ft_p3_update_handshakes(card);
    ft_p3_recompute_masks(card);
    ft_latch_execution_mode(card, UINT32_C(0xFFFFFFFF), 0U);
    card->dirty_seq++;
    ft_notify_irq_change(card);
}

static void ft_destroy(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }
    if (card->avp != NULL) {
        ft_avp_destroy(card->avp);
        card->avp = NULL;
    }
    void *raw = card->self_raw;
    ft_free_card_storage(card);
    free(raw != NULL ? raw : (void *)card);
}

static void ft_on_rebind(void *ctx, uintptr_t core_cookie) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }
    card->core_cookie = core_cookie;
    /* Destroy ASQ and FPU JIT arenas so shared helper stubs are re-emitted
     * against the newly dlopen()'d libivory_core.so symbol addresses. */
    if (card->asq_jit != NULL) {
        ft_asq_jit_destroy(card->asq_jit);
        card->asq_jit = NULL;
    }
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        ft_fpu_invalidate_jit(card->boards[b].fpu);
    }
    ft_rebuild_derived_state(card, false);
}

/* ========================================================================== *
 * 11. Stateless VmeDeviceOps & Public C11 API                                *
 * ========================================================================== */

static bool ft_is_nosync_vram(const void *ctx, uint32_t vme_addr) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    /* While LLE ASQ is running, host direct VRAM accesses stay synchronized */
    if (card->lle_active && ft_asq_is_running(card)) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }
    uint32_t word_off = rel >> 2;
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);
    return (seg >= 1U) || (seg_w < FT_WORD_GLOBAL_BASE);
}

static const VmeDeviceOps k_framethrower_ops = {
    .kind             = VME_CARD_FRAMETHROWER,
    .name             = "Symbolics FrameThrower",
    .read             = ft_vme_read,
    .write            = ft_vme_write,
    .tick             = ft_tick,
    .reset            = ft_reset,
    .destroy          = ft_destroy,
    .pending_irq_mask = ft_pending_irq_mask,
    .ack_irq          = ft_ack_irq,
    .get_display_info = ft_get_display_info,
    .render_rgba      = ft_render_rgba,
    .is_nosync_vram   = ft_is_nosync_vram,
    .peek             = ft_vme_peek,
    .on_rebind        = ft_on_rebind
};

const VmeDeviceOps *vme_framethrower_get_ops(void) {
    return &k_framethrower_ops;
}

IvoryStatus vme_framethrower_attach_config(MerlinBoard *board, uint32_t vme_base,
                                           const FrameThrowerConfig *cfg,
                                           uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    FrameThrowerConfig eff;
    vme_framethrower_config_init(&eff);
    if (cfg != NULL) {
        if (cfg->struct_size != 0U && cfg->struct_size != (uint32_t)sizeof(FrameThrowerConfig)) {
            return IVORY_ERR_INVALID_ARG;
        }
        eff = *cfg;
        eff.struct_size = (uint32_t)sizeof(FrameThrowerConfig);
    }

    uint32_t base = vme_base;
    if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT) {
        base = eff.ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
    } else if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT_1B) {
        base = eff.ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
        if (eff.boards == VME_FRAMETHROWER_BOARDS_AUTO) {
            eff.boards = VME_FRAMETHROWER_BOARDS_1;
        }
    } else if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT_4B) {
        base = eff.ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
        if (eff.boards == VME_FRAMETHROWER_BOARDS_AUTO) {
            eff.boards = VME_FRAMETHROWER_BOARDS_4;
        }
    } else {
        uint32_t low = vme_base & VME_FRAMETHROWER_BASE_BOARDS_MASK;
        if (low == VME_FRAMETHROWER_BASE_BOARDS_1) {
            if (eff.boards == VME_FRAMETHROWER_BOARDS_AUTO) {
                eff.boards = VME_FRAMETHROWER_BOARDS_1;
            }
            base = vme_base & ~VME_FRAMETHROWER_BASE_BOARDS_MASK;
        } else if (low == VME_FRAMETHROWER_BASE_BOARDS_4) {
            if (eff.boards == VME_FRAMETHROWER_BOARDS_AUTO) {
                eff.boards = VME_FRAMETHROWER_BOARDS_4;
            }
            base = vme_base & ~VME_FRAMETHROWER_BASE_BOARDS_MASK;
        } else if (low != 0U) {
            return IVORY_ERR_INVALID_ARG;
        }
    }
    if ((base & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (eff.boards != VME_FRAMETHROWER_BOARDS_AUTO &&
        eff.boards != VME_FRAMETHROWER_BOARDS_1 &&
        eff.boards != VME_FRAMETHROWER_BOARDS_4) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t num_photons = (eff.boards == VME_FRAMETHROWER_BOARDS_1) ? 1U :
                           (eff.boards == VME_FRAMETHROWER_BOARDS_4) ? 4U :
                           (eff.ccu_primary ? 1U : 4U);

    uint32_t w = (eff.width != 0U) ? eff.width : VME_FRAMETHROWER_DEFAULT_WIDTH;
    uint32_t h = (eff.height != 0U) ? eff.height : VME_FRAMETHROWER_DEFAULT_HEIGHT;
    if (w > FT_MAX_WIDTH) {
        w = FT_MAX_WIDTH;
    }
    if (h > FT_MAX_HEIGHT) {
        h = FT_MAX_HEIGHT;
    }

    /* Pure ISO C11 32-byte alignment via over-allocation so _Alignas(32) DP FIFOs are aligned */
    void *raw_card = calloc(1U, sizeof(FrameThrowerCard) + 32U);
    if (raw_card == NULL) {
        return IVORY_ERR_OOM;
    }
    uintptr_t aligned_card = ((uintptr_t)raw_card + (uintptr_t)31U) & ~(uintptr_t)31U;
    FrameThrowerCard *card = (FrameThrowerCard *)aligned_card;
    card->ctx_magic   = FT_CTX_MAGIC;
    card->ctx_version = FT_CTX_VERSION;
    card->ctx_size    = (uint32_t)sizeof(FrameThrowerCard);
    card->self_raw    = raw_card;
    card->board       = board;
    card->vme_bus     = board->vme;
    card->base_addr   = base;
    card->has_avx2    = ft_dp_detect_avx2();
    card->fixed_size  = (eff.width != 0U || eff.height != 0U);
    card->width       = w;
    card->height      = h;
    card->ccu_primary = eff.ccu_primary;
    card->cfg         = eff;
    card->cfg.width   = w;
    card->cfg.height  = h;

    if (!ft_alloc_card_storage(card, num_photons)) {
        ft_destroy(card);
        return IVORY_ERR_OOM;
    }
    if (eff.avp_mask != FT_AVP_MASK_NONE) {
        card->avp = ft_avp_create(eff.avp_mask, eff.video_pattern);
        if (card->avp == NULL) {
            ft_destroy(card);
            return IVORY_ERR_OOM;
        }
    }

    ft_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_FRAMETHROWER_WINDOW_SIZE,
                                      VME_ASPACE_A32, 0U, card, &k_framethrower_ops, out_slot);
    if (st != IVORY_OK) {
        ft_destroy(card);
        return st;
    }
    return IVORY_OK;
}

IvoryStatus vme_framethrower_attach(MerlinBoard *board, uint32_t vme_base,
                                    uint32_t width, uint32_t height,
                                    bool ccu_primary, uint32_t *out_slot) {
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.width       = width;
    cfg.height      = height;
    cfg.ccu_primary = ccu_primary;
    return vme_framethrower_attach_config(board, vme_base, &cfg, out_slot);
}

uint32_t vme_framethrower_set_sync_size(MerlinBoard *board, uint32_t width, uint32_t height) {
    if (board == NULL || board->vme == NULL || width == 0U || height == 0U) {
        return 0U;
    }
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL) {
        return 0U;
    }
    if (width > FT_MAX_WIDTH) {
        width = FT_MAX_WIDTH;
    }
    if (height > FT_MAX_HEIGHT) {
        height = FT_MAX_HEIGHT;
    }
    card->width      = width;
    card->height     = height;
    card->fixed_size = true;
    card->dirty_seq++;
    return 1U;
}

bool vme_framethrower_has_active_lle(const MerlinBoard *board) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || !card->lle_active) {
        return false;
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        if (ft_board_asq_is_running(pb) && !pb->asq.idle_parked) {
            return true;
        }
    }
    return false;
}

bool vme_framethrower_ctx_meta(const MerlinBoard *board,
                               uint32_t *out_version, uint32_t *out_size) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || card->ctx_magic != FT_CTX_MAGIC) {
        return false;
    }
    if (out_version != NULL) {
        *out_version = card->ctx_version;
    }
    if (out_size != NULL) {
        *out_size = card->ctx_size;
    }
    return true;
}

bool vme_framethrower_get_status(const MerlinBoard *board, FrameThrowerStatus *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return false;
    }
    out->attached                = true;
    out->ccu_primary             = card->ccu_primary;
    out->asq_running             = ft_asq_is_running(card);
    out->folded_mode             = ft_board_is_folded(card, &card->boards[0], 0U);
    uint32_t act_w = 0U, act_h = 0U;
    ft_active_display_dims(card, &act_w, &act_h);
    out->base_addr               = card->base_addr;
    out->width                   = act_w;
    out->height                  = act_h;
    out->bpp                     = ft_active_bpp(card);
    out->frame_pointer           = ft_spad_get(card, FT_SPAD_FRAME_POINTER);
    out->bit_frame_pointer       = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER);
    out->main_control            = card->boards[0].main_control;
    out->video_config            = card->boards[0].video_config;
    out->mode0                   = card->boards[0].display_mem_mode[0];
    out->dirty_seq               = card->dirty_seq;
    out->vram_writes             = card->vram_writes;
    out->hle_cmds_executed       = card->hle_cmds_executed;
    out->vblank_count            = card->vblank_count;
    out->num_photons             = card->num_photons;
    out->mode_policy             = card->cfg.mode;
    out->latched_mode            = card->latched_mode;
    out->lle_active              = card->lle_active;
    out->strict_hazards          = card->cfg.strict_hazards;
    out->fpu_enabled             = card->cfg.fpu_enabled;
    out->ucode_dirty_since_latch = card->ucode_dirty_since_latch;
    out->total_asq_cycles        = card->total_asq_cycles;
    out->total_hazards           = card->total_hazards;
    out->hle_unimpl_count        = card->hle_unimpl_count;
    out->hle_last_unimpl_op      = card->hle_last_unimpl_op;
    out->hle_last_unimpl_fp      = card->hle_last_unimpl_fp;
    out->switch_count            = card->switchover_count;
    ft_board_ensure_ucode_hashes(&card->boards[0]);
    out->main_hash               = card->boards[0].main_hash;
    out->sync_hash               = card->boards[0].sync_hash;
    snprintf(out->matched_profile, sizeof(out->matched_profile), "%s", card->matched_profile);
    ft_avp_get_telemetry(card->avp,
                         &out->avp_mask, &out->video_pattern,
                         &out->avp_field_id, &out->avp_scanline_y,
                         &out->avp_frame_seq,
                         &out->avp_host_w, &out->avp_host_h);
    return true;
}

bool vme_framethrower_get_board_status(const MerlinBoard *board, uint32_t slot,
                                       FrameThrowerBoardStatus *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || slot >= card->num_photons) {
        return false;
    }
    ft_asq_fill_board_status(card, slot, out);
    return true;
}

bool vme_framethrower_get_board_regs(const MerlinBoard *board, uint32_t slot,
                                     FrameThrowerBoardRegs *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || slot >= card->num_photons) {
        return false;
    }
    ft_asq_fill_board_regs(card, slot, out);
    return true;
}

uint32_t vme_framethrower_get_hazards(const MerlinBoard *board,
                                      FrameThrowerHazardEntry *out_entries,
                                      uint32_t max_entries,
                                      uint64_t *out_total_count) {
    if (out_total_count != NULL) {
        *out_total_count = 0U;
    }
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return 0U;
    }
    if (out_total_count != NULL) {
        *out_total_count = card->total_hazards;
    }
    uint32_t avail = card->hazard_count;
    if (out_entries == NULL || max_entries == 0U || avail == 0U) {
        return 0U;
    }
    uint32_t n = (avail < max_entries) ? avail : max_entries;
    uint32_t start = (card->hazard_head + FT_HAZARD_RING_CAP - avail) % FT_HAZARD_RING_CAP;
    /* Copy most-recent n entries in chronological order */
    uint32_t skip = avail - n;
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t idx = (start + skip + i) % FT_HAZARD_RING_CAP;
        out_entries[i] = card->hazards[idx];
    }
    return n;
}

uint32_t vme_framethrower_get_switch_log(const MerlinBoard *board,
                                         FrameThrowerSwitchEvent *out_events,
                                         uint32_t max_events) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || out_events == NULL || max_events == 0U || card->switchover_count == 0U) {
        return 0U;
    }
    uint32_t avail = card->switchover_count;
    uint32_t n     = (avail < max_events) ? avail : max_events;
    uint32_t start = (card->switchover_head + FT_SWITCH_LOG_CAP - avail) % FT_SWITCH_LOG_CAP;
    uint32_t skip  = avail - n;
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t idx = (start + skip + i) % FT_SWITCH_LOG_CAP;
        out_events[i] = card->switchover_log[idx];
    }
    return n;
}

size_t vme_framethrower_disasm_words(uint32_t addr, uint32_t bank0, uint32_t bank1,
                                     char *out_buf, size_t out_cap) {
    return ft_asq_disasm_words(addr, bank0, bank1, out_buf, out_cap);
}

bool vme_framethrower_disasm_asq(const MerlinBoard *board, uint32_t slot, uint32_t addr,
                                 char *out_buf, size_t out_cap,
                                 uint32_t *out_bank0, uint32_t *out_bank1) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || slot >= card->num_photons) {
        return false;
    }
    const PhotonBoard *pb = &card->boards[slot];
    uint32_t a  = addr & (FT_UCODE_WORDS - 1U);
    uint32_t b0 = (pb->ucode_bank0 != NULL) ? pb->ucode_bank0[a] : 0U;
    uint32_t b1 = (pb->ucode_bank1 != NULL) ? (pb->ucode_bank1[a] & UINT32_C(0x00FFFFFF)) : 0U;
    if (out_bank0 != NULL) {
        *out_bank0 = b0;
    }
    if (out_bank1 != NULL) {
        *out_bank1 = b1;
    }
    if (out_buf != NULL && out_cap > 0U) {
        (void)ft_asq_disasm_words(a, b0, b1, out_buf, out_cap);
    }
    return true;
}

bool vme_framethrower_read_spad(const MerlinBoard *board, uint32_t slot,
                                uint32_t spad_addr, uint32_t *out_words, uint32_t count) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || slot >= card->num_photons || out_words == NULL) {
        return false;
    }
    const PhotonBoard *pb = &card->boards[slot];
    if (pb->scratchpad == NULL) {
        return false;
    }
    for (uint32_t i = 0U; i < count; i++) {
        out_words[i] = pb->scratchpad[(spad_addr + i) & (FT_SPAD_WORDS - 1U)];
    }
    return true;
}

uint32_t vme_framethrower_debug_step(MerlinBoard *board, int32_t slot_or_neg1_all,
                                     uint32_t steps) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL || steps == 0U) {
        return 0U;
    }
    /* ft_asq_debug_step() already steps pb->fpu by 1 cycle per step. */
    return ft_asq_debug_step(card, slot_or_neg1_all, steps);
}

uint32_t vme_framethrower_step_cycles(MerlinBoard *board, uint32_t cycles) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL || cycles == 0U) {
        return 0U;
    }
    return ft_step_lle_and_fpu(card, cycles);
}

bool vme_framethrower_set_video_frame(MerlinBoard *board, const uint32_t *rgba,
                                      uint32_t width, uint32_t height,
                                      uint32_t frame_seq) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL || card->avp == NULL) {
        return false;
    }
    return ft_avp_set_video_frame(card->avp, rgba, width, height, frame_seq);
}
