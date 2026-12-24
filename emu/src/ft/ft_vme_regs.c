/*
 * SPDX-License-Identifier: MIT
 *
 * ft_vme_regs.c — Photon Rev 2 ID-PROM, DP regs, RAMDAC & local/global device access
 */

#include "ft_vme_internal.h"

/* ========================================================================== *
 * 1. Read-Only Photon Rev 2 ID-PROM                                          *
 * ========================================================================== */

static const uint8_t k_photon_id_prom[32] = {
    0xAAU, 0x55U, 0x10U,
    0x69U, 0x9BU, 0x02U, 0x00U,
    0xB0U, 0x04U, 0x00U, 0x00U, /* Serial 1200..1203 (>= 400 -> Photon Rev 2) */
    0x02U, 0x02U, 0x00U,        /* Manufactured Rev 2, Major Rev 2, Minor 'A' */
    0x60U, 0x0EU,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0xFFU
};

static inline uint32_t ft_id_prom_byte(uint32_t slot, uint32_t idx) {
    if (idx >= 32U) {
        return 0U;
    }
    uint32_t b = (uint32_t)k_photon_id_prom[idx];
    if (idx == 7U) {
        b = (b + (slot & 3U)) & 0xFFU; /* Serial 1200..1203 (>= 400 -> Rev 2) */
    }
    return b;
}

static inline PhotonBoard *ft_board_for_component_mut(FrameThrowerCard *card, uint32_t comp) {
    if (!ft_is_multiboard(card)) {
        return &card->boards[0];
    }
    comp &= 3U;
    if (((card->boards[comp].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
        return &card->boards[comp];
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (((card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
            return &card->boards[b];
        }
    }
    return &card->boards[comp];
}

uint32_t ft_spad_get(const FrameThrowerCard *card, uint32_t idx) {
    if (card->boards[0].scratchpad == NULL) {
        return 0U;
    }
    return card->boards[0].scratchpad[idx & (FT_SPAD_WORDS - 1U)];
}

static inline uint8_t ft_pb_vram_read_byte(const PhotonBoard *pb, uint32_t off) {
    off &= (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t w   = off >> 5;
    uint32_t bit = off & 31U;
    const uint32_t *planes = (const uint32_t *)(const void *)(pb->vram + (size_t)(w << 5));
    uint8_t val = 0U;
    for (uint32_t d = 0U; d < 8U; d++) {
        val |= (uint8_t)(((planes[d] >> bit) & 1U) << d);
    }
    return val;
}

static inline void ft_pb_vram_write_byte(PhotonBoard *pb, uint32_t off, uint8_t val) {
    off &= (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t w    = off >> 5;
    uint32_t bit  = off & 31U;
    uint32_t mask = UINT32_C(1) << bit;
    uint32_t *planes = (uint32_t *)(void *)(pb->vram + (size_t)(w << 5));
    for (uint32_t d = 0U; d < 8U; d++) {
        if (((val >> d) & 1U) != 0U) {
            planes[d] |= mask;
        } else {
            planes[d] &= ~mask;
        }
    }
    ft_vram_mark_dirty_byte(pb, off);
}

static inline uint32_t ft_pb_vram_read_u32(const PhotonBoard *pb, uint32_t off) {
    off &= (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t b0 = ft_pb_vram_read_byte(pb, off + 0U);
    uint32_t b1 = ft_pb_vram_read_byte(pb, off + 1U);
    uint32_t b2 = ft_pb_vram_read_byte(pb, off + 2U);
    uint32_t b3 = ft_pb_vram_read_byte(pb, off + 3U);
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static inline void ft_pb_vram_write_u32(PhotonBoard *pb, uint32_t off, uint32_t val) {
    off &= (FT_BOARD_VRAM_BYTES - 1U);
    ft_pb_vram_write_byte(pb, off + 0U, (uint8_t)(val & 0xFFU));
    ft_pb_vram_write_byte(pb, off + 1U, (uint8_t)((val >> 8) & 0xFFU));
    ft_pb_vram_write_byte(pb, off + 2U, (uint8_t)((val >> 16) & 0xFFU));
    ft_pb_vram_write_byte(pb, off + 3U, (uint8_t)((val >> 24) & 0xFFU));
}

static inline uint8_t ft_vram_read_comp(const FrameThrowerCard *card, uint32_t pix_idx,
                                        uint32_t comp) {
    const PhotonBoard *pb = ft_is_multiboard(card)
                                ? ft_board_for_component(card, comp)
                                : &card->boards[0];
    if (pb->vram == NULL) {
        return 0U;
    }
    return ft_pb_vram_read_byte(pb, pix_idx);
}

static inline void ft_vram_write_comp(FrameThrowerCard *card, uint32_t pix_idx,
                                      uint32_t comp, uint8_t val) {
    PhotonBoard *pb = ft_is_multiboard(card)
                          ? ft_board_for_component_mut(card, comp)
                          : &card->boards[0];
    if (pb->vram == NULL) {
        return;
    }
    ft_pb_vram_write_byte(pb, pix_idx, val);
}

uint32_t ft_vram_read_pix32(const FrameThrowerCard *card, uint32_t pix_idx) {
    if (ft_is_multiboard(card)) {
        uint32_t off = pix_idx & (FT_VRAM_PIXELS - 1U);
        uint32_t r = (uint32_t)ft_pb_vram_read_byte(ft_board_for_component(card, 0U), off);
        uint32_t g = (uint32_t)ft_pb_vram_read_byte(ft_board_for_component(card, 1U), off);
        uint32_t b = (uint32_t)ft_pb_vram_read_byte(ft_board_for_component(card, 2U), off);
        uint32_t a = (uint32_t)ft_pb_vram_read_byte(ft_board_for_component(card, 3U), off);
        return r | (g << 8) | (b << 16) | (a << 24);
    }
    uint32_t off = (pix_idx & (FT_VRAM_PIXELS_1B_FOLDED - 1U)) * 4U;
    return ft_pb_vram_read_u32(&card->boards[0], off);
}

static inline void ft_vram_write_pix32(FrameThrowerCard *card, uint32_t pix_idx, uint32_t val) {
    if (ft_is_multiboard(card)) {
        uint32_t off = pix_idx & (FT_VRAM_PIXELS - 1U);
        for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
            PhotonBoard *pb = ft_board_for_component_mut(card, c);
            if (pb->vram != NULL) {
                ft_pb_vram_write_byte(pb, off, (uint8_t)((val >> (c * 8U)) & 0xFFU));
            }
        }
        return;
    }
    PhotonBoard *pb0 = &card->boards[0];
    if (pb0->vram != NULL) {
        uint32_t off = (pix_idx & (FT_VRAM_PIXELS_1B_FOLDED - 1U)) * 4U;
        ft_pb_vram_write_u32(pb0, off, val);
    }
}

/* Always planar VRAM & always 56-bit ASQ LLE. */

/* ========================================================================== *
 * 5. Per-Board 32-Reg PhotonDpState & Hardware-Accurate VME VRAM / Fill      *
 * ========================================================================== */

static uint32_t ft_dp_find_read_dp(const PhotonBoard *pb) {
    for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
        if ((pb->dp.dp_config[d] & FT_DP_CFG_REG_READ_ENA) != 0U) {
            return d;
        }
    }
    return 0U;
}

uint32_t ft_dp_reg_read_board(const FrameThrowerCard *card, uint32_t slot, uint32_t reg_idx) {
    if (card == NULL || slot >= card->num_photons) {
        return 0U;
    }
    const PhotonBoard *pb = &card->boards[slot];
    if (reg_idx < 16U) {
        uint32_t proc = reg_idx >> 2;
        switch (reg_idx & 3U) {
        case 0U: return pb->dp.plane_mask[proc];
        case 1U: return pb->dp.dp_alu[proc];
        case 2U: return pb->dp.fill_data_a[proc];
        case 3U: return pb->dp.fill_data_b[proc];
        default: return 0U;
        }
    }
    uint32_t rd_dp = ft_dp_find_read_dp(pb);
    if (reg_idx >= 16U && reg_idx <= 19U) {
        uint32_t comp = reg_idx - 16U;
        if (((pb->dp.dp_config[rd_dp] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
            return (uint32_t)pb->dp.draw_data_inc[rd_dp] & 0xFFU;
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
                return (uint32_t)pb->dp.draw_data_inc[d] & 0xFFU;
            }
        }
        return (uint32_t)pb->dp.draw_data_inc[rd_dp] & 0xFFU;
    }
    if (reg_idx == 20U || reg_idx == 21U) {
        uint32_t half = reg_idx - 20U;
        if (((pb->dp.dp_config[rd_dp] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
            return (uint32_t)pb->dp.draw_data_inc[rd_dp];
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
                return (uint32_t)pb->dp.draw_data_inc[d];
            }
        }
        return (uint32_t)pb->dp.draw_data_inc[rd_dp];
    }
    if (reg_idx == 22U) {
        return pb->dp.dp_config[rd_dp] & UINT32_C(0x00FFFFFF);
    }
    if (reg_idx == 23U) {
        return pb->dp.draw_ctrl;
    }
    if (reg_idx >= 24U && reg_idx <= 27U) {
        uint32_t comp = reg_idx - 24U;
        if (((pb->dp.dp_config[rd_dp] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
            return (uint32_t)pb->dp.draw_data[rd_dp] & 0xFFU;
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
                return (uint32_t)pb->dp.draw_data[d] & 0xFFU;
            }
        }
        return (uint32_t)pb->dp.draw_data[rd_dp] & 0xFFU;
    }
    if (reg_idx == 28U || reg_idx == 29U) {
        uint32_t half = reg_idx - 28U;
        if (((pb->dp.dp_config[rd_dp] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
            return (uint32_t)pb->dp.draw_data[rd_dp];
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
                return (uint32_t)pb->dp.draw_data[d];
            }
        }
        return (uint32_t)pb->dp.draw_data[rd_dp];
    }
    if (reg_idx == 30U) {
        return pb->dp.src_shift;
    }
    if (reg_idx == 31U) {
        return pb->dp.mask_shift;
    }
    return 0U;
}

void ft_dp_reg_write_board(FrameThrowerCard *card, uint32_t slot, uint32_t reg_idx,
                           uint32_t val, bool from_asq) {
    if (card == NULL || slot >= card->num_photons) {
        return;
    }
    PhotonBoard *pb = &card->boards[slot];
    if (reg_idx < 16U) {
        uint32_t proc = reg_idx >> 2;
        pb->dp.cached_ctx[proc].valid = false;
        switch (reg_idx & 3U) {
        case 0U:
            pb->dp.plane_mask[proc] = val;
            return;
        case 1U:
            /* VME processes 0..1 hardwire DP-ALU<12:8> to 0 (no VME RMW/FIFO src) */
            if (proc < 2U) {
                pb->dp.dp_alu[proc] = val & UINT32_C(0x20FF);
            } else {
                pb->dp.dp_alu[proc] = val & UINT32_C(0x3FFF);
            }
            return;
        case 2U:
            pb->dp.fill_data_a[proc] = val;
            return;
        case 3U:
            pb->dp.fill_data_b[proc] = val;
            return;
        default:
            return;
        }
    }

    if (reg_idx >= 16U && reg_idx <= 19U) {
        uint32_t comp = reg_idx - 16U;
        uint16_t v8   = (uint16_t)(val & 0xFFU);
        bool     any  = false;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
                pb->dp.draw_data_inc[d] = v8;
                any = true;
            }
        }
        if (!any && !ft_is_multiboard(card)) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                pb->dp.draw_data_inc[d] = v8;
            }
        }
        return;
    }
    if (reg_idx == 20U || reg_idx == 21U) {
        uint32_t half = reg_idx - 20U;
        uint16_t v16  = (uint16_t)(val & 0xFFFFU);
        bool     any  = false;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
                pb->dp.draw_data_inc[d] = v16;
                any = true;
            }
        }
        if (!any && !ft_is_multiboard(card)) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                pb->dp.draw_data_inc[d] = v16;
            }
        }
        return;
    }
    if (reg_idx == 22U) {
        /* DP-CONFIGURATION: writable ONLY when MAIN-CONTROL<0> (DP-ENABLE) == 0 */
        if ((pb->main_control & FT_MC_DP_ENABLE) != 0U) {
            uint32_t hpc = from_asq ? (pb->asq.ca | (pb->asq.intr_level << 31)) : 0U;
            ft_record_hazard(card, slot, hpc, FT_HAZARD_DP_CONFIG_WHILE_ENABLED, val);
            return;
        }
        uint32_t wr_ena = (val & FT_DP_CFG_WR_ENA_MASK) >> FT_DP_CFG_WR_ENA_SHIFT;
        uint32_t cfg_lo = val & (FT_DP_CFG_BITPLANE_MASK | FT_DP_CFG_REG_READ_ENA |
                                 FT_DP_CFG_DPS_PER_BOARD_MASK);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if ((wr_ena & (1U << d)) != 0U) {
                uint32_t rev = pb->dp.dp_config[d] & FT_DP_CFG_REV_MASK;
                pb->dp.dp_config[d] = cfg_lo | rev;
            }
        }
        return;
    }
    if (reg_idx == 23U) {
        pb->dp.draw_ctrl = val & 0x07U;
        return;
    }
    if (reg_idx >= 24U && reg_idx <= 27U) {
        uint32_t comp = reg_idx - 24U;
        uint16_t v8   = (uint16_t)(val & 0xFFU);
        bool     any  = false;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 3) == comp) {
                pb->dp.draw_data[d] = v8;
                any = true;
            }
        }
        if (!any && !ft_is_multiboard(card)) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                pb->dp.draw_data[d] = v8;
            }
        }
        return;
    }
    if (reg_idx == 28U || reg_idx == 29U) {
        uint32_t half = reg_idx - 28U;
        uint16_t v16  = (uint16_t)(val & 0xFFFFU);
        bool     any  = false;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            if (((pb->dp.dp_config[d] & FT_DP_CFG_BITPLANE_MASK) >> 4) == half) {
                pb->dp.draw_data[d] = v16;
                any = true;
            }
        }
        if (!any && !ft_is_multiboard(card)) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                pb->dp.draw_data[d] = v16;
            }
        }
        return;
    }
    if (reg_idx == 30U) {
        pb->dp.src_shift = val & 0x7FU;
        pb->dp.src_ignore_first = ((val & 0x40U) != 0U);
        return;
    }
    if (reg_idx == 31U) {
        pb->dp.mask_shift = val & 0x7FU;
        pb->dp.mask_ignore_first = ((val & 0x40U) != 0U);
        return;
    }
}

/* Gather 32-bit distributed DP reg (plane_mask / fill_data_a / fill_data_b) across boards */
static uint32_t ft_vme_gather_dp_dist(const FrameThrowerCard *card, uint32_t reg_idx) {
    if (!ft_is_multiboard(card)) {
        return ft_dp_reg_read_board(card, 0U, reg_idx);
    }
    uint32_t out = 0U;
    for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
        const PhotonBoard *pb = ft_board_for_component(card, c);
        uint32_t v = ft_dp_reg_read_board(card, pb->slot, reg_idx);
        out |= (v & (UINT32_C(0xFF) << (c * 8U)));
    }
    return out;
}

bool ft_mode0_dp_read(const FrameThrowerCard *card, uint32_t seg_w, uint32_t *out) {
    /* Hardware Fill-Mode window reads return fixed constants */
    if (seg_w >= FT_MODE0_FILL_EXPAND_BASE &&
        seg_w < FT_MODE0_FILL_EXPAND_BASE + FT_MODE0_FILL_SIZE) {
        *out = UINT32_C(0x00000000);
        return true;
    }
    if (seg_w >= FT_MODE0_FILL_MASK_BASE &&
        seg_w < FT_MODE0_FILL_MASK_BASE + FT_MODE0_FILL_SIZE) {
        *out = UINT32_C(0x00000000);
        return true;
    }
    if (seg_w >= FT_MODE0_FILL_INVERSE_BASE &&
        seg_w < FT_MODE0_FILL_INVERSE_BASE + FT_MODE0_FILL_SIZE) {
        *out = UINT32_C(0xFFFFFFFF);
        return true;
    }

    if (seg_w < 16U) {
        uint32_t sub = seg_w & 3U;
        if (sub == 1U) {
            /* Full-copy DP-ALU: driven onto VMEbus by board with COMPONENT == 0 */
            const PhotonBoard *pb0 = ft_board_for_component(card, 0U);
            *out = ft_dp_reg_read_board(card, pb0->slot, seg_w);
            return true;
        }
        /* Distributed PLANE-MASK / FILL-DATA-A / FILL-DATA-B */
        *out = ft_vme_gather_dp_dist(card, seg_w);
        return true;
    }
    if (seg_w < 32U) {
        /* Full-copy regs (22, 23, 30, 31) driven by COMPONENT == 0;
         * component-scoped DRAW-DATA / DRAW-DATA-INC driven by matching component board. */
        if (seg_w == 22U || seg_w == 23U || seg_w == 30U || seg_w == 31U) {
            const PhotonBoard *pb0 = ft_board_for_component(card, 0U);
            *out = ft_dp_reg_read_board(card, pb0->slot, seg_w);
            return true;
        }
        uint32_t comp = 0U;
        if (seg_w >= 16U && seg_w <= 19U) {
            comp = seg_w - 16U;
        } else if (seg_w == 20U || seg_w == 21U) {
            comp = (seg_w - 20U) * 2U;
        } else if (seg_w >= 24U && seg_w <= 27U) {
            comp = seg_w - 24U;
        } else if (seg_w == 28U || seg_w == 29U) {
            comp = (seg_w - 28U) * 2U;
        }
        const PhotonBoard *pb = ft_board_for_component(card, comp);
        *out = ft_dp_reg_read_board(card, pb->slot, seg_w);
        return true;
    }
    /* Mode-0 DP register sub-aperture spans 0x000000..0x07FFFF (512 KW, A<20:19> == 0);
     * offsets >= 32 inside that range acknowledge DTACK as 0 without asserting VME BERR
     * (only the unused 0x200000..0x6FFFFF gap goes unclaimed). */
    if (seg_w < FT_MODE0_FILL_EXPAND_BASE) {
        *out = 0U;
        return true;
    }
    return false;
}

bool ft_mode0_dp_write(FrameThrowerCard *card, uint32_t seg_w, uint32_t val) {
    if (seg_w < 32U) {
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            ft_dp_reg_write_board(card, b, seg_w, val, false);
        }
        return true;
    }

    /* Hardware Fill-Mode VRAM write windows (+0x080000, +0x100000, +0x180000).
     * NO VMEbus-initiated RMW: applies Plane Mask & Fill write-enables ONLY. */
    uint32_t fill_kind = 0U; /* 1=EXPAND, 2=MASK, 3=INVERSE */
    uint32_t widx = 0U;
    if (seg_w >= FT_MODE0_FILL_EXPAND_BASE &&
        seg_w < FT_MODE0_FILL_EXPAND_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 1U;
        widx = seg_w - FT_MODE0_FILL_EXPAND_BASE;
    } else if (seg_w >= FT_MODE0_FILL_MASK_BASE &&
               seg_w < FT_MODE0_FILL_MASK_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 2U;
        widx = seg_w - FT_MODE0_FILL_MASK_BASE;
    } else if (seg_w >= FT_MODE0_FILL_INVERSE_BASE &&
               seg_w < FT_MODE0_FILL_INVERSE_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 3U;
        widx = seg_w - FT_MODE0_FILL_INVERSE_BASE;
    } else {
        /* Remaining Mode-0 DP sub-aperture (32..0x07FFFF) acknowledges DTACK without
         * aliasing onto DP registers 0..31; unused 0x200000..0x6FFFFF still faults. */
        return (seg_w < FT_MODE0_FILL_EXPAND_BASE);
    }

    uint32_t proc  = (card->boards[0].display_mem_mode[0] & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    uint32_t pmask = ft_vme_gather_dp_dist(card, proc * 4U + 0U);
    uint32_t col_a = ft_vme_gather_dp_dist(card, proc * 4U + 2U);
    uint32_t col_b = ft_vme_gather_dp_dist(card, proc * 4U + 3U);
    bool     mb    = ft_is_multiboard(card);

    if (!mb && ft_board_is_folded(card, &card->boards[0], proc)) {
        /* 1-board folded Fill: consumes ONLY 8 bits selected by addr<1:0>,
         * replicated across 4 adjacent byte planes (8 logical 32bpp pixels = 32 bytes). */
        uint32_t byte_bits = (val >> ((widx & 3U) * 8U)) & 0xFFU;
        uint32_t base_p    = (widx * 8U) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
        PhotonBoard *pb0   = &card->boards[0];
        if (pb0->vram != NULL) {
            for (uint32_t b = 0U; b < 8U; b++) {
                uint32_t bit = (byte_bits >> b) & 1U;
                if (fill_kind == 2U && bit == 0U) {
                    continue;
                }
                if (fill_kind == 3U && bit != 0U) {
                    continue;
                }
                uint32_t src = (fill_kind == 1U) ? ((bit != 0U) ? col_a : col_b) : col_a;
                uint32_t p   = (base_p + b) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
                uint32_t off = p * 4U;
                uint32_t dst = ft_pb_vram_read_u32(pb0, off);
                uint32_t out = (dst & ~pmask) | (src & pmask);
                ft_pb_vram_write_u32(pb0, off, out);
            }
        }
    } else if (mb) {
        /* 4-board unfolded Fill: 32 pixels per VME word across R/G/B/A boards */
        uint32_t base_p = (widx * 32U) & (FT_VRAM_PIXELS - 1U);
        uint32_t pword  = base_p >> 5;
        uint32_t pmask32 = (fill_kind == 2U) ? val : (fill_kind == 3U) ? ~val : UINT32_C(0xFFFFFFFF);
        for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
            uint32_t cmask = (pmask >> (c * 8U)) & 0xFFU;
            if (cmask == 0U) {
                continue;
            }
            uint32_t ca = (col_a >> (c * 8U)) & 0xFFU;
            uint32_t cb = (col_b >> (c * 8U)) & 0xFFU;
            PhotonBoard *pb = ft_board_for_component_mut(card, c);
            if (pb->vram == NULL) {
                continue;
            }
            uint32_t *planes = (uint32_t *)(void *)(pb->vram + (size_t)(pword << 5));
            for (uint32_t d = 0U; d < 8U; d++) {
                if (((cmask >> d) & 1U) == 0U) {
                    continue;
                }
                uint32_t fa  = ((ca >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                uint32_t fb  = ((cb >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                uint32_t src = (fill_kind == 1U) ? ((fa & val) | (fb & ~val)) : fa;
                planes[d] = (planes[d] & ~pmask32) | (src & pmask32);
            }
            ft_vram_mark_dirty_range(pb, base_p, 32U);
        }
    } else {
        /* 1-board unfolded 8bpp Fill: 32 pixels per VME word */
        uint32_t cmask  = pmask & 0xFFU;
        uint32_t ca     = col_a & 0xFFU;
        uint32_t cb     = col_b & 0xFFU;
        uint32_t base_p = (widx * 32U) & (FT_BOARD_VRAM_BYTES - 1U);
        PhotonBoard *pb0 = &card->boards[0];
        if (pb0->vram != NULL && cmask != 0U) {
            uint32_t  pword   = base_p >> 5;
            uint32_t  pmask32 = (fill_kind == 2U) ? val : (fill_kind == 3U) ? ~val : UINT32_C(0xFFFFFFFF);
            uint32_t *planes  = (uint32_t *)(void *)(pb0->vram + (size_t)(pword << 5));
            for (uint32_t d = 0U; d < 8U; d++) {
                if (((cmask >> d) & 1U) == 0U) {
                    continue;
                }
                uint32_t fa  = ((ca >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                uint32_t fb  = ((cb >> d) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                uint32_t src = (fill_kind == 1U) ? ((fa & val) | (fb & ~val)) : fa;
                planes[d] = (planes[d] & ~pmask32) | (src & pmask32);
            }
            ft_vram_mark_dirty_range(pb0, base_p, 32U);
        }
    }

    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
    return true;
}

uint32_t ft_vram_mode_read(const FrameThrowerCard *card, uint32_t mode_reg,
                                  uint32_t seg_w) {
    uint32_t addr_mode = mode_reg & FT_DMM_ADDR_MODE_MASK;
    bool     mb        = ft_is_multiboard(card);

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL: {
        uint32_t proc = (mode_reg & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
        if (!mb && !ft_board_is_folded(card, &card->boards[0], proc)) {
            return (uint32_t)ft_vram_read_comp(card, seg_w, 0U);
        }
        return ft_vram_read_pix32(card, seg_w);
    }

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        if (!mb) {
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            return ft_pb_vram_read_u32(&card->boards[0], off);
        }
        uint32_t comp = (addr_mode == FT_ADDR_MODE_8BIT_COMP)
                            ? ((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT)
                            : ((seg_w >> 22) & 3U);
        uint32_t widx = seg_w & UINT32_C(0x3FFFFF);
        uint32_t base = widx * 4U;
        uint32_t res  = 0U;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t byte = ft_vram_read_comp(card, base + k, comp);
            res |= (byte << (k * 8U));
        }
        return res;
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = mb ? ((seg_w >> 19) & 31U) : ((seg_w >> 19) & 7U);
        uint32_t comp  = mb ? (plane >> 3) : 0U;
        const PhotonBoard *pb = mb ? ft_board_for_component(card, comp) : &card->boards[0];
        if (pb->vram == NULL) {
            return 0U;
        }
        uint32_t widx = seg_w & UINT32_C(0x7FFFF);
        uint32_t pword = widx & UINT32_C(0x3FFFF);
        const uint32_t *planes = (const uint32_t *)(const void *)(pb->vram + (size_t)(pword << 5));
        return planes[plane & 7U];
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        if (!mb) {
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            return ft_pb_vram_read_u32(&card->boards[0], off);
        }
        uint32_t half = (addr_mode == FT_ADDR_MODE_16BIT_COMP)
                            ? ((((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT) >> 1) & 1U)
                            : ((seg_w >> 23) & 1U);
        uint32_t widx = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base = widx * 2U;
        uint32_t res  = 0U;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p  = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint32_t lo = ft_vram_read_comp(card, p, half * 2U);
            uint32_t hi = ft_vram_read_comp(card, p, half * 2U + 1U);
            res |= ((lo | (hi << 8)) << (k * 16U));
        }
        return res;
    }

    case FT_ADDR_MODE_4BIT: {
        uint32_t grp   = mb ? ((seg_w >> 21) & 7U) : ((seg_w >> 21) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base  = widx * 8U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = mb ? (grp >> 1) : 0U;
        uint32_t res   = 0U;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint8_t val = ft_vram_read_comp(card, base + k, comp);
            res |= (((uint32_t)((val >> shift) & 0x0FU)) << (k * 4U));
        }
        return res;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = mb ? ((seg_w >> 20) & 15U) : ((seg_w >> 20) & 3U);
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = mb ? (grp >> 2) : 0U;
        uint32_t res   = 0U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint8_t val = ft_vram_read_comp(card, base + k, comp);
            res |= (((uint32_t)((val >> shift) & 0x03U)) << (k * 2U));
        }
        return res;
    }

    default:
        return 0U;
    }
}

/* VMEbus display write: NO VMEbus-initiated RMW — applies Plane Mask ONLY. */
void ft_vram_mode_write(FrameThrowerCard *card, uint32_t mode_reg,
                               uint32_t seg_w, uint32_t val) {
    uint32_t addr_mode = mode_reg & FT_DMM_ADDR_MODE_MASK;
    uint32_t proc      = (mode_reg & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    uint32_t pmask     = ft_vme_gather_dp_dist(card, proc * 4U + 0U);
    bool     mb        = ft_is_multiboard(card);

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL: {
        if (!mb && !ft_board_is_folded(card, &card->boards[0], proc)) {
            uint32_t p     = seg_w & (FT_BOARD_VRAM_BYTES - 1U);
            uint32_t cmask = pmask & 0xFFU;
            uint32_t d8    = ft_vram_read_comp(card, p, 0U);
            uint32_t out   = (d8 & ~cmask) | ((val & 0xFFU) & cmask);
            ft_vram_write_comp(card, p, 0U, (uint8_t)out);
            break;
        }
        uint32_t p   = seg_w & (mb ? (FT_VRAM_PIXELS - 1U) : (FT_VRAM_PIXELS_1B_FOLDED - 1U));
        uint32_t dst = ft_vram_read_pix32(card, p);
        uint32_t out = (dst & ~pmask) | (val & pmask);
        ft_vram_write_pix32(card, p, out);
        break;
    }

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        uint32_t comp  = mb ? ((addr_mode == FT_ADDR_MODE_8BIT_COMP)
                                   ? ((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT)
                                   : ((seg_w >> 22) & 3U))
                            : 0U;
        uint32_t widx  = mb ? (seg_w & UINT32_C(0x3FFFFF)) : (seg_w & UINT32_C(0x1FFFFF));
        uint32_t base  = widx * 4U;
        uint32_t cmask = (pmask >> (comp * 8U)) & 0xFFU;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t s8  = (val >> (k * 8U)) & 0xFFU;
            uint32_t d8  = ft_vram_read_comp(card, base + k, comp);
            uint32_t out = (d8 & ~cmask) | (s8 & cmask);
            ft_vram_write_comp(card, base + k, comp, (uint8_t)out);
        }
        break;
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = mb ? ((seg_w >> 19) & 31U) : ((seg_w >> 19) & 7U);
        if (((pmask >> plane) & 1U) == 0U) {
            break;
        }
        uint32_t comp = mb ? (plane >> 3) : 0U;
        uint32_t widx = seg_w & UINT32_C(0x7FFFF);
        uint32_t base = widx * 32U;
        PhotonBoard *pb = mb ? ft_board_for_component_mut(card, comp) : &card->boards[0];
        if (pb->vram == NULL) {
            break;
        }
        uint32_t pword = widx & UINT32_C(0x3FFFF);
        uint32_t *planes = (uint32_t *)(void *)(pb->vram + (size_t)(pword << 5));
        planes[plane & 7U] = val;
        ft_vram_mark_dirty_range(pb, base & (FT_BOARD_VRAM_BYTES - 1U), 32U);
        break;
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        if (!mb) {
            PhotonBoard *pb0 = &card->boards[0];
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            uint32_t dst = ft_pb_vram_read_u32(pb0, off);
            uint32_t out = (dst & ~pmask) | (val & pmask);
            ft_pb_vram_write_u32(pb0, off, out);
            break;
        }
        uint32_t half  = (addr_mode == FT_ADDR_MODE_16BIT_COMP)
                             ? ((((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT) >> 1) & 1U)
                             : ((seg_w >> 23) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base  = widx * 2U;
        uint32_t hmask = (pmask >> (half * 16U)) & 0xFFFFU;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint32_t s16 = (val >> (k * 16U)) & 0xFFFFU;
            uint32_t d16 = (uint32_t)ft_vram_read_comp(card, p, half * 2U) |
                           ((uint32_t)ft_vram_read_comp(card, p, half * 2U + 1U) << 8);
            uint32_t out = (d16 & ~hmask) | (s16 & hmask);
            ft_vram_write_comp(card, p, half * 2U,      (uint8_t)(out & 0xFFU));
            ft_vram_write_comp(card, p, half * 2U + 1U, (uint8_t)((out >> 8) & 0xFFU));
        }
        break;
    }

    case FT_ADDR_MODE_4BIT: {
        uint32_t grp   = mb ? ((seg_w >> 21) & 7U) : ((seg_w >> 21) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base  = widx * 8U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = mb ? (grp >> 1) : 0U;
        uint32_t nmask = (pmask >> (grp * 4U)) & 0x0FU;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint32_t s4  = (val >> (k * 4U)) & 0x0FU;
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint8_t  cv  = ft_vram_read_comp(card, p, comp);
            uint32_t d4  = (cv >> shift) & 0x0FU;
            uint32_t out = (d4 & ~nmask) | (s4 & nmask);
            cv = (uint8_t)((cv & ~(0x0FU << shift)) | (out << shift));
            ft_vram_write_comp(card, p, comp, cv);
        }
        break;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = mb ? ((seg_w >> 20) & 15U) : ((seg_w >> 20) & 3U);
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = mb ? (grp >> 2) : 0U;
        uint32_t gmask = (pmask >> (grp * 2U)) & 0x03U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint32_t s2  = (val >> (k * 2U)) & 0x03U;
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint8_t  cv  = ft_vram_read_comp(card, p, comp);
            uint32_t d2  = (cv >> shift) & 0x03U;
            uint32_t out = (d2 & ~gmask) | (s2 & gmask);
            cv = (uint8_t)((cv & ~(0x03U << shift)) | (out << shift));
            ft_vram_write_comp(card, p, comp, cv);
        }
        break;
    }

    default:
        return;
    }

    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* ========================================================================== *
 * 6. Per-Board RAMDAC, Debug Memory Trace FIFO & Local/Global Device Access  *
 * ========================================================================== */

static void ft_ramdac_inc_addr(PhotonBoard *pb) {
    uint32_t new_lo = 0U;
    uint32_t new_hi = 0U;
    for (uint32_t k = 0U; k < 4U; k++) {
        uint32_t sh = k * 8U;
        uint32_t lo = (pb->ramdac_addr_lo >> sh) & 0xFFU;
        uint32_t hi = (pb->ramdac_addr_hi >> sh) & 0x03U;
        uint32_t a  = (((hi << 8) | lo) + 1U) & 0x3FFU;
        new_lo |= (a & 0xFFU) << sh;
        new_hi |= ((a >> 8) & 0x03U) << sh;
    }
    pb->ramdac_addr_lo = new_lo;
    pb->ramdac_addr_hi = new_hi;
    pb->ramdac_addr    = (new_lo & 0xFFU) | ((new_hi & 0x03U) << 8);
}

static uint32_t ft_ramdac_read_port(PhotonBoard *pb, bool primary_port,
                                    bool from_asq, bool is_peek) {
    uint32_t addr = pb->ramdac_addr & 0x3FFU;
    uint32_t out  = 0U;
    if (from_asq || ((pb->main_control & FT_MC_RAMDAC_READ_ENA) != 0U)) {
        if (primary_port) {
            out = pb->ramdac_primary[addr];
        } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
            out = pb->ramdac_alt[addr];
        } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
            out = pb->ramdac_ovl[addr - 0x100U];
        } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
            out = pb->ramdac_ctrl[addr - 0x200U];
        }
    }
    /* Bt461/Bt462 Table 1: Color/Alt/Overlay palettes (primary or addr < 0x200)
     * auto-increment the address register; Control regs (0x200..0x20C) do NOT. */
    if (!is_peek && (primary_port || addr < 0x200U)) {
        ft_ramdac_inc_addr(pb);
    }
    return out;
}

static void ft_ramdac_write_port(FrameThrowerCard *card, PhotonBoard *pb,
                                 bool primary_port, uint32_t val) {
    uint32_t addr = pb->ramdac_addr & 0x3FFU;
    if (primary_port) {
        pb->ramdac_primary[addr] = val;
    } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
        pb->ramdac_alt[addr] = val;
    } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
        pb->ramdac_ovl[addr - 0x100U] = val;
    } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
        uint32_t idx = addr - 0x200U;
        if (idx != 0U) { /* 0x200 ID-REG is read-only */
            pb->ramdac_ctrl[idx] = val;
        }
    }
    if (primary_port || addr < 0x200U) {
        ft_ramdac_inc_addr(pb);
    }
    card->dirty_seq++;
}

static uint32_t ft_debug_mem_read(PhotonBoard *pb, bool is_peek) {
    uint32_t entry = 0U;
    if (pb->debug_trace != NULL && pb->debug_trace_count > 0U) {
        entry = pb->debug_trace[pb->debug_trace_rd & (FT_ASQ_DEBUG_MEM_DEPTH - 1U)];
    }
    /* 9 sequential reads per trace entry on bits <31:29>:
     *   0: unused, 1: {VALID, INTR_LVL, STALLED_N}, 2: {ABORTED_N, ABORT_N, NEUT_N},
     *   3: {STALL, sp2, sp3}, 4..8: uADDR<14:0> 3 bits/read MSB-first. */
    uint32_t shift = (8U - (uint32_t)(pb->debug_trace_phase % 9U)) * 3U;
    uint32_t bits3 = (pb->debug_trace_phase == 0U) ? 0U : ((entry >> shift) & 0x07U);
    uint32_t word  = (bits3 << 29) | (pb->debug_memory & UINT32_C(0x1FFFFFFF));

    if (!is_peek) {
        pb->debug_trace_enabled = true;
        pb->debug_trace_phase++;
        if (pb->debug_trace_phase >= 9U) {
            pb->debug_trace_phase = 0U;
            if (pb->debug_trace_count > 0U) {
                pb->debug_trace_rd = (pb->debug_trace_rd + 1U) & (FT_ASQ_DEBUG_MEM_DEPTH - 1U);
                pb->debug_trace_count--;
            }
        }
    }
    return word;
}

uint32_t ft_step_lle_and_fpu(FrameThrowerCard *card, uint32_t budget) {
    if (card == NULL || budget == 0U) {
        return 0U;
    }
    /* ft_asq_step_cycles() already steps pb->fpu alongside ASQ (both while
     * running and while halted). Chunk at FT_MAX_TICK_CYCLES so explicit
     * large vme_framethrower_step_cycles() requests run to completion. */
    uint32_t total_ran = 0U;
    uint32_t rem       = budget;
    while (rem > 0U) {
        uint32_t q   = (rem > FT_MAX_TICK_CYCLES) ? FT_MAX_TICK_CYCLES : rem;
        uint32_t ran = ft_asq_step_cycles(card, q);
        total_ran += ran;
        rem -= q;
    }
    return total_ran;
}

static void ft_step_lle_catchup(FrameThrowerCard *card, uint32_t cycles) {
    if (card == NULL || !card->lle_active || !ft_asq_is_running(card) || cycles == 0U) {
        return;
    }
    (void)ft_step_lle_and_fpu(card, cycles);
    if (card->virtual_cycle_credit >= (uint64_t)cycles) {
        card->virtual_cycle_credit -= (uint64_t)cycles;
    } else {
        card->virtual_cycle_credit = 0U;
    }
}

bool ft_board_dev_read_word(FrameThrowerCard *card, uint32_t slot,
                                   uint32_t dev_w, uint32_t *out,
                                   bool from_asq, bool is_peek) {
    PhotonBoard *pb = &card->boards[slot];

    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        if (!from_asq && !is_peek && card->lle_active && ft_asq_is_running(card) &&
            (dev_w == FT_SPAD_FRAME_POINTER || dev_w == FT_SPAD_ERROR_FLAG ||
             dev_w == FT_SPAD_RETURN_VALUE_PTR)) {
            ft_step_lle_catchup(card, FT_POLL_CATCHUP_CYCLES);
        }
        *out = (pb->scratchpad != NULL) ? pb->scratchpad[dev_w] : 0U;
        return true;
    }

    /* ID-PROM (0x40000..0x4001F, 32 bytes in <7:0>) */
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_ID_PROM_BASE + 32U) {
        *out = ft_id_prom_byte(slot, dev_w - FT_DEV_ID_PROM_BASE);
        return true;
    }

    /* MEM-RESET<1> == 0 gates reads of +0x40200..+0x4020F */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w <= FT_DEV_ASQ_REVISION) {
        if ((pb->main_control & FT_MC_MEM_RESET_N) == 0U) {
            *out = 0U;
            return true;
        }
    }

    /* DISPLAY-MEMORY-MODE-0..7 (0x40200..0x40207) */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w < FT_DEV_DISP_MEM_MODE_0 + 8U) {
        *out = pb->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0];
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        if (!from_asq && !is_peek && card->lle_active && ft_board_asq_is_running(pb)) {
            pb->asq.abort_wait_cycles += 2U;
        }
        *out = (pb->ucode_bank0 != NULL) ? pb->ucode_bank0[dev_w - FT_DEV_UCODE_BANK0_BASE] : 0U;
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        if (!from_asq && !is_peek && card->lle_active && ft_board_asq_is_running(pb)) {
            pb->asq.abort_wait_cycles += 2U;
        }
        *out = (pb->ucode_bank1 != NULL)
                   ? (pb->ucode_bank1[dev_w - FT_DEV_UCODE_BANK1_BASE] & UINT32_C(0x00FFFFFF))
                   : 0U;
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT:
        *out = pb->vme_interrupt;
        return true;
    case FT_DEV_DISP_MEM_CONFIG:
        *out = pb->display_mem_config;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        *out = pb->refresh_period;
        return true;
    case FT_DEV_REFRESH_COUNT:
        *out = pb->refresh_count & 0x1FFU;
        return true;
    case FT_DEV_ASQ_COMM:
        if (!from_asq && !is_peek && card->lle_active && ft_asq_is_running(card)) {
            ft_step_lle_catchup(card, FT_POLL_CATCHUP_CYCLES);
        }
        *out = pb->asq_comm;
        return true;
    case FT_DEV_ASQ_REVISION:
        *out = UINT32_C(0x00000002); /* ASQ Rev 2 */
        return true;
    case FT_DEV_MAIN_CONTROL: {
        bool p3_full = (card->p3.rx[slot].count >= FT_P3_RX_FIFO_CAP);
        uint32_t ro_bits = (p3_full ? 0U : FT_MC_INTERBOARD_FIFO_FULL_N) |
                           (ft_is_multiboard(card) ? FT_MC_BABY_BACKPLANE : 0U);
        *out = (pb->main_control & ~(FT_MC_BABY_BACKPLANE | FT_MC_INTERBOARD_FIFO_FULL_N)) | ro_bits;
        return true;
    }
    case FT_DEV_FRAMEGRABBER_CTRL:
        *out = pb->framegrabber_ctrl;
        return true;
    case FT_DEV_INTERBOARD_CTRL:
        if (from_asq && card->num_photons > 1U && card->p3.active_traffic < 256U) {
            card->p3.active_traffic = 256U;
        }
        *out = pb->interboard_ctrl;
        return true;
    case FT_DEV_RAMDAC_CTRL_0:
        *out = pb->ramdac_addr_lo;
        return true;
    case FT_DEV_RAMDAC_CTRL_1:
        *out = pb->ramdac_addr_hi & UINT32_C(0x03030303);
        return true;
    case FT_DEV_RAMDAC_CTRL_2:
        *out = ft_ramdac_read_port(pb, false, from_asq, is_peek);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        *out = ft_ramdac_read_port(pb, true, from_asq, is_peek);
        return true;
    case FT_DEV_PAN:
        *out = pb->pan;
        return true;
    case FT_DEV_ZOOM:
        *out = pb->zoom;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        *out = pb->vdp_ctrl2;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        *out = pb->vdp_ctrl3;
        return true;
    case FT_DEV_LINE_START_0:
        *out = pb->line_start_0;
        return true;
    case FT_DEV_LINE_START_1:
        *out = pb->line_start_1;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        *out = ((pb->line_start_1 & 0x80U) != 0U)
                   ? (pb->vdp_line_count & 0xFFU)
                   : pb->line_length_0;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        *out = ((pb->line_start_1 & 0x80U) != 0U)
                   ? ((pb->vdp_line_count >> 8) & 0x07U)
                   : pb->line_length_1;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        *out = pb->video_backtiming;
        return true;
    case FT_DEV_VIDEO_CONFIG: {
        if (!from_asq && !is_peek && card->lle_active && ft_asq_is_running(card)) {
            ft_step_lle_catchup(card, FT_POLL_CATCHUP_CYCLES);
        }
        uint32_t vc = (pb->video_config | FT_VC_SYNC_PRESENT) & ~FT_VC_CLOCK_ERROR;
        /* Per Photon local §6.10: when SYNC SOURCE SELECT (<1>) selects P3 backplane
         * composite sync, status bits <28:24> mirror the board asserting BACKPLANE SYNC
         * OUTPUT ENA (<2>) (Board 1 on 4-board setups). */
        if (card->num_photons > 1U && (vc & FT_VC_SYNC_SRC_BACKPLANE) != 0U) {
            const PhotonBoard *master = NULL;
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                if ((card->boards[b].video_config & FT_VC_BP_SYNC_OUT_ENA) != 0U) {
                    master = &card->boards[b];
                    break;
                }
            }
            if (master != NULL) {
                uint32_t bp_bits = (master->video_config &
                                    (FT_VC_EVEN_FIELD | FT_VC_VERTICAL |
                                     FT_VC_FRAME_RESET | FT_VC_SYNC_PRESENT));
                if ((master->video_config & FT_VC_XSYNC_OUT) != 0U) {
                    bp_bits |= FT_VC_BACKPLANE_XSYNC;
                }
                vc = (vc & ~(FT_VC_EVEN_FIELD | FT_VC_VERTICAL |
                             FT_VC_FRAME_RESET | FT_VC_SYNC_PRESENT |
                             FT_VC_BACKPLANE_XSYNC)) | bp_bits;
            }
        }
        *out = vc;
        return true;
    }
    case FT_DEV_DEBUG_MEMORY:
        *out = ft_debug_mem_read(pb, is_peek);
        return true;
    case FT_DEV_FPU_CONTROL:
        *out = pb->fpu_control;
        return true;
    default:
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            *out = 0U;
            return true;
        }
        return false;
    }
}

bool ft_board_dev_write_word(FrameThrowerCard *card, uint32_t slot,
                                    uint32_t dev_w, uint32_t val,
                                    bool from_asq, bool allow_doorbell) {
    PhotonBoard *pb = &card->boards[slot];

    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        ft_spad_write_word(pb, dev_w, val);
        if (dev_w >= FT_SPAD_BIT_QUEUE && dev_w < FT_SPAD_VERTICAL_QUEUE) {
            card->dirty_seq++;
        } else if (dev_w == FT_SPAD_BIT_FRAME_POINTER) {
            card->dirty_seq++;
        }
        return true;
    }

    /* ID-PROM is read-only */
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_ID_PROM_BASE + 32U) {
        return true;
    }

    /* Wake idle-parked LLE ASQ on any host VME write to local regs or microcode */
    if (!from_asq) {
        ft_asq_wake_idle(pb);
    }

    /* DISPLAY-MEMORY-MODE-0..7 (0x40200..0x40207) */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w < FT_DEV_DISP_MEM_MODE_0 + 8U) {
        pb->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0] = val;
        card->dirty_seq++;
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        ft_ucode_write_word(pb, 0U, dev_w - FT_DEV_UCODE_BANK0_BASE, val);
        if (!from_asq && ft_board_asq_is_running(pb)) {
            if (card->lle_active) {
                pb->asq.abort_wait_cycles += 2U;
            } else {
                card->ucode_dirty_since_latch = true;
                if (!card->ucode_dirty_warned) {
                    card->ucode_dirty_warned = true;
                    fprintf(stderr,
                            "FrameThrower: microcode bank 0 written on board %u while RUN=1 in HLE; "
                            "mode will re-evaluate on next ASQ-RESET/RUN boundary\n", slot);
                }
            }
        }
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        ft_ucode_write_word(pb, 1U, dev_w - FT_DEV_UCODE_BANK1_BASE, val);
        if (!from_asq && ft_board_asq_is_running(pb)) {
            if (card->lle_active) {
                pb->asq.abort_wait_cycles += 2U;
            } else {
                card->ucode_dirty_since_latch = true;
                if (!card->ucode_dirty_warned) {
                    card->ucode_dirty_warned = true;
                    fprintf(stderr,
                            "FrameThrower: microcode bank 1 written on board %u while RUN=1 in HLE; "
                            "mode will re-evaluate on next ASQ-RESET/RUN boundary\n", slot);
                }
            }
        }
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT: {
        /* RORA VMEbus Interrupter: {LEVEL<2:0>, ID<4:0>}; non-zero LEVEL asserts IRQ
         * until cleared by writing LEVEL == 0 or SOFT-RESET (NOT cleared by IACK). */
        pb->vme_interrupt = val & 0xFFU;
        uint8_t lvl = (uint8_t)((val >> 5) & 0x07U);
        uint8_t vec = (uint8_t)(val & 0xFFU);
        pb->irq_level = lvl;
        if (lvl != 0U) {
            if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
                pb->irq_vector = vec;
            }
            pb->irq_pending = true;
        } else {
            pb->irq_pending = false;
        }
        ft_notify_irq_change(card);
        return true;
    }
    case FT_DEV_DISP_MEM_CONFIG:
        pb->display_mem_config = val;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        pb->refresh_period = val & 0x1FFU;
        return true;
    case FT_DEV_REFRESH_COUNT:
    case FT_DEV_ASQ_REVISION:
        return true; /* Read-only */
    case FT_DEV_ASQ_COMM:
        /* Local-device-bus writes to 0x0004020C ALWAYS target BUS-STATUS<7:4>
         * (even from ASQ, per Rec[275] Ucode-Asq-Communication-Data-Test);
         * ASQ updates ASQ-STATUS<3:0> via internal AD-bus reg #x1E (asq:bus-comm). */
        pb->asq_comm = (pb->asq_comm & 0x0FU) | (val & 0xF0U);
        return true;

    case FT_DEV_MAIN_CONTROL: {
        uint32_t prev = pb->main_control;
        bool was_running = ft_board_asq_is_running(pb);
        bool p3_full = (card->p3.rx[slot].count >= FT_P3_RX_FIFO_CAP);
        uint32_t ro_bits = (p3_full ? 0U : FT_MC_INTERBOARD_FIFO_FULL_N) |
                           (ft_is_multiboard(card) ? FT_MC_BABY_BACKPLANE : 0U);
        pb->main_control = (val & ~(FT_MC_BABY_BACKPLANE | FT_MC_INTERBOARD_FIFO_FULL_N)) | ro_bits;
        if ((prev & FT_MC_COMPONENT_MASK) != (pb->main_control & FT_MC_COMPONENT_MASK)) {
            ft_dp_invalidate_all_ctx(pb);
            ft_p3_recompute_masks(card);
        }

        /* Active-low MEM-RESET<1> == 0 resets refresh & Sync Engine */
        if ((pb->main_control & FT_MC_MEM_RESET_N) == 0U) {
            pb->refresh_count = 0U;
            pb->asq.sync_control |= (UINT32_C(1) << 11); /* RESET-SYNC = 1 */
        }

        /* Active-low ASQ-RESET<8> == 0 resets ASQ PC to 0 & clears HLE error flags */
        if ((pb->main_control & FT_MC_ASQ_RESET_N) == 0U) {
            card->vsync_wait_pending = false;
            ft_spad_write_word(pb, FT_SPAD_ERROR_FLAG, 0U);
            ft_spad_write_word(pb, FT_SPAD_ERROR_PC, 0U);
            ft_asq_reset_board(card, slot, false);
        }

        /* MAIN-CONTROL<19> (INTERRUPT) = level-triggered EXT4 from host to ASQ (NOT VME IRQ) */
        if ((pb->main_control & FT_MC_INTERRUPT) != 0U) {
            pb->asq.ext_pending |= FT_ASQ_EXT4_BUS;
            ft_asq_wake_idle(pb);
        } else {
            pb->asq.ext_pending &= (uint8_t)~FT_ASQ_EXT4_BUS;
        }

        /* Single-step arming (MAIN-CONTROL.SINGLE-STEP<9> + RUN<18>) */
        if ((pb->main_control & FT_MC_SINGLE_STEP) != 0U &&
            (pb->main_control & FT_MC_RUN) != 0U &&
            (pb->main_control & FT_MC_ASQ_RESET_N) != 0U) {
            pb->asq.single_step_armed = true;
            ft_asq_wake_idle(pb);
        }

        /* Clean reset boundary: ASQ-RESET_N 0->1 or RUN 0->1 */
        bool reset_released = ((prev & FT_MC_ASQ_RESET_N) == 0U) &&
                              ((pb->main_control & FT_MC_ASQ_RESET_N) != 0U);
        bool now_running    = ft_board_asq_is_running(pb);
        if ((reset_released || (!was_running && now_running)) && allow_doorbell && !from_asq) {
            ft_latch_execution_mode(card, slot, 1U);
        }

        if (!was_running && now_running) {
            ft_asq_wake_idle(pb);
            if (pb->asq.single_step_armed && allow_doorbell && !from_asq) {
                (void)ft_asq_debug_step(card, (int32_t)slot, 1U);
            }
        }
        return true;
    }

    case FT_DEV_FRAMEGRABBER_CTRL:
        pb->framegrabber_ctrl = (pb->framegrabber_ctrl & (FT_FG_CTRL_TRIGGER | FT_FG_CTRL_SOF)) |
                                (val & ~(FT_FG_CTRL_TRIGGER | FT_FG_CTRL_SOF));
        return true;
    case FT_DEV_INTERBOARD_CTRL: {
        uint32_t prev_ib = pb->interboard_ctrl;
        /* Preserve RO HANDSHAKE-0..3-IN bits <22,24,26,28> */
        const uint32_t ro_in = (UINT32_C(1) << 22) | (UINT32_C(1) << 24) |
                               (UINT32_C(1) << 26) | (UINT32_C(1) << 28);
        pb->interboard_ctrl = (pb->interboard_ctrl & ro_in) | (val & ~ro_in);
        if ((prev_ib & FT_IB_ENABLE) != 0U && (pb->interboard_ctrl & FT_IB_ENABLE) == 0U) {
            /* Disabling interboard bus resets this board's RX FIFO & clears stall */
            card->p3.rx[slot].head  = 0U;
            card->p3.rx[slot].tail  = 0U;
            card->p3.rx[slot].count = 0U;
            pb->asq.p3_stalled      = false;
        }
        (void)ft_p3_update_handshakes(card);
        ft_p3_recompute_masks(card);
        if (from_asq && card->num_photons > 1U && card->p3.active_traffic < 256U) {
            card->p3.active_traffic = 256U;
        }
        if (!from_asq) {
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                ft_asq_wake_idle(&card->boards[b]);
            }
        }
        return true;
    }
    case FT_DEV_RAMDAC_CTRL_0:
        pb->ramdac_addr_lo = val;
        pb->ramdac_addr    = (pb->ramdac_addr & 0x300U) | (val & 0xFFU);
        return true;
    case FT_DEV_RAMDAC_CTRL_1:
        pb->ramdac_addr_hi = val & UINT32_C(0x03030303);
        pb->ramdac_addr    = (pb->ramdac_addr & 0x0FFU) | ((val & 0x03U) << 8);
        return true;
    case FT_DEV_RAMDAC_CTRL_2:
        ft_ramdac_write_port(card, pb, false, val);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        ft_ramdac_write_port(card, pb, true, val);
        return true;
    case FT_DEV_PAN:
        pb->pan = val & 0x1FU;
        card->dirty_seq++;
        return true;
    case FT_DEV_ZOOM:
        pb->zoom = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        pb->vdp_ctrl2 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        pb->vdp_ctrl3 = val & 0xFFU;
        /* Self-clearing update strobes <7:6> */
        pb->vdp_ctrl3 &= ~(FT_VDP3_UPDATE_NOW | FT_VDP3_UPDATE_ON_VSYNC);
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_0:
        pb->line_start_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_1:
        pb->line_start_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        pb->line_length_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        pb->line_length_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        pb->video_backtiming = val;
        return true;
    case FT_DEV_VIDEO_CONFIG: {
        uint32_t ro = pb->video_config & UINT32_C(0x3F000000);
        pb->video_config = ro | (val & UINT32_C(0x00FFFFFF));
        pb->video_config |= FT_VC_SYNC_PRESENT;
        pb->video_config &= ~FT_VC_CLOCK_ERROR;
        if ((val & FT_VC_RESET_VIDEO_N) == 0U) {
            pb->pan           = 0U;
            pb->zoom          = 0U;
            pb->vdp_ctrl2     = FT_VDP2_FOLDED_MODE;
            pb->vdp_ctrl3     = 0U;
            pb->line_start_0  = 0U;
            pb->line_start_1  = 0U;
            pb->line_length_0 = 0U;
            pb->line_length_1 = 0x03U;
            card->scanline_accum = 0U;
        }
        return true;
    }
    case FT_DEV_DEBUG_MEMORY:
        pb->debug_memory        = val;
        pb->debug_trace_wr      = 0U;
        pb->debug_trace_rd      = 0U;
        pb->debug_trace_count   = 0U;
        pb->debug_trace_phase   = 0U;
        pb->debug_trace_enabled = true;
        if (pb->debug_trace != NULL) {
            memset(pb->debug_trace, 0, (size_t)FT_ASQ_DEBUG_MEM_DEPTH * sizeof(uint32_t));
        }
        return true;
    case FT_DEV_FPU_CONTROL: {
        uint32_t prev = pb->fpu_control;
        pb->fpu_control = val & FT_FPU_CTRL_RESET;
        ft_asq_wake_idle(pb);
        if (pb->fpu != NULL) {
            bool prev_rst = ((prev & FT_FPU_CTRL_RESET) != 0U);
            bool new_rst  = ((pb->fpu_control & FT_FPU_CTRL_RESET) != 0U);
            if (prev_rst && !new_rst) {
                /* Release FPU-RESET (1 -> 0): step 64 cycles synchronously so
                 * Genera's non-polling CHECK-FOR-FPU probe completes immediately. */
                ft_fpu_reset(pb->fpu, false);
                ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, 64U);
            } else if (!prev_rst && new_rst) {
                /* Complete any short in-flight FPU burst before asserting reset */
                ft_fpu_step(pb->fpu, pb->scratchpad, pb->bulk_dirty, 64U);
                ft_fpu_reset(pb->fpu, true);
            }
        }
        return true;
    }
    default:
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            return true;
        }
        return false;
    }
}

/* ========================================================================== *
 * 7. ASQ 27-Bit Local Device & VDP/RAMDAC DMA Bus (Called by ft_asq_lle.c)   *
 * ========================================================================== */

static bool ft_dev_is_slow_local(uint32_t dev_w) {
    return (dev_w >= FT_DEV_RAMDAC_CTRL_0 && dev_w <= FT_DEV_VIDEO_CONFIG);
}

uint32_t ft_local_dev_read_asq(FrameThrowerCard *card, uint32_t slot,
                               uint32_t asq_addr, bool *out_is_slow) {
    if (out_is_slow != NULL) {
        *out_is_slow = false;
    }
    if (card == NULL || slot >= card->num_photons) {
        return 0U;
    }
    PhotonBoard *pb = &card->boards[slot];
    uint32_t a27 = asq_addr & UINT32_C(0x07FFFFFF);

    /* VDP DMA space: #o200000000 (0x02000000..0x02007FFF) — slow (+4 cyc) */
    if ((a27 & UINT32_C(0x06000000)) == UINT32_C(0x02000000)) {
        if (out_is_slow != NULL) {
            *out_is_slow = true;
        }
        uint32_t sp_idx = a27 & (FT_SPAD_WORDS - 1U);
        uint32_t w      = (pb->scratchpad != NULL) ? pb->scratchpad[sp_idx] : 0U;
        uint32_t vdp_w  = FT_DEV_PAN + (a27 & 7U);
        (void)ft_board_dev_write_word(card, slot, vdp_w, w & 0xFFU, true, false);
        return w;
    }

    /* RAMDAC DMA space (Gate 0 #144 empirical verification):
     *   0x04000000 (addr<25>=0 -> C1=1, C0=0) -> RAMDAC-CONTROL-2 (Alt/Overlay/Ctrl)
     *   0x06000000 (addr<25>=1 -> C1=1, C0=1) -> RAMDAC-CONTROL-3 (Primary Color Palette) */
    if ((a27 & UINT32_C(0x04000000)) != 0U) {
        if (out_is_slow != NULL) {
            *out_is_slow = true;
        }
        uint32_t sp_idx     = a27 & (FT_SPAD_WORDS - 1U);
        uint32_t w          = (pb->scratchpad != NULL) ? pb->scratchpad[sp_idx] : 0U;
        bool     c0_primary = ((a27 & UINT32_C(0x02000000)) != 0U);
        ft_ramdac_write_port(card, pb, c0_primary, w);
        return w;
    }

    uint32_t dev_w = a27 & UINT32_C(0x000FFFFF);
    if (out_is_slow != NULL) {
        *out_is_slow = ft_dev_is_slow_local(dev_w);
    }
    uint32_t val = 0U;
    (void)ft_board_dev_read_word(card, slot, dev_w, &val, true, false);
    return val;
}

void ft_local_dev_write_asq(FrameThrowerCard *card, uint32_t slot,
                            uint32_t asq_addr, uint32_t val, bool *out_is_slow) {
    if (out_is_slow != NULL) {
        *out_is_slow = false;
    }
    if (card == NULL || slot >= card->num_photons) {
        return;
    }
    uint32_t a27 = asq_addr & UINT32_C(0x07FFFFFF);
    /* Writes to VDP/RAMDAC DMA spaces (#o200000000/#o400000000/#o600000000) have no effect */
    if ((a27 & UINT32_C(0x06000000)) != 0U) {
        if (out_is_slow != NULL) {
            *out_is_slow = true;
        }
        return;
    }
    uint32_t dev_w = a27 & UINT32_C(0x000FFFFF);
    if (out_is_slow != NULL) {
        *out_is_slow = ft_dev_is_slow_local(dev_w);
    }
    (void)ft_board_dev_write_word(card, slot, dev_w, val, true, false);
}

