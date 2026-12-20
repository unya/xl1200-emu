/*
 * SPDX-License-Identifier: MIT
 *
 * ft_asq_dp.c — 8x L1A3686 Drawing Processor execution for FrameThrower ASQ LLE
 */

#include "ft_asq_lle_internal.h"

/* ========================================================================== *
 * 7. 8x L1A3686 Drawing Processor Execution (ASQ Processes 2-3)              *
 * ========================================================================== */

static inline void ft_dp_read_vram_word(const PhotonBoard *pb, uint32_t mem_word_idx,
                                        uint32_t out_planes[FT_DP_PER_BOARD]) {
    if (FT_UNLIKELY(pb->vram == NULL)) {
        memset(out_planes, 0, sizeof(uint32_t) * FT_DP_PER_BOARD);
        return;
    }
    uint32_t base = (mem_word_idx & UINT32_C(0x0003FFFF)) << 5; /* 32 bytes/word */
    if (FT_LIKELY(pb->vram_is_planar)) {
        memcpy(out_planes, pb->vram + base, sizeof(uint32_t) * FT_DP_PER_BOARD);
        return;
    }
    ft_dp_chunky_to_planar_word(pb->vram + base, out_planes, pb->has_avx2);
}

static void ft_dp_build_cached_ctx(const FrameThrowerCard *card, const PhotonBoard *pb,
                                   uint32_t proc, FtDpCachedCtx *ctx) {
    const PhotonDpState *dp         = &pb->dp;
    uint32_t             dp_alu_reg = dp->dp_alu[proc];
    uint32_t             pmask_reg  = dp->plane_mask[proc];
    uint32_t             fill_a     = dp->fill_data_a[proc];
    uint32_t             fill_b     = dp->fill_data_b[proc];
    uint32_t             comp       = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    bool                 mb         = ft_is_multiboard(card);
    bool                 folded     = !mb && ((dp_alu_reg & FT_DP_ALU_FOLDED) != 0U);
    uint8_t              alu8       = (uint8_t)(dp_alu_reg & 0xFFU);
    uint8_t              plane_ena  = (uint8_t)(mb ? ((pmask_reg >> (comp * 8U)) & 0xFFU)
                                                   : (pmask_reg & 0xFFU));

    ctx->alu8           = alu8;
    ctx->plane_ena      = plane_ena;
    ctx->src_sel        = (uint8_t)((dp_alu_reg & FT_DP_ALU_SRC_SEL_MASK) >> FT_DP_ALU_SRC_SEL_SHIFT);
    ctx->folded         = folded;
    ctx->bus_fill_b     = (dp_alu_reg & FT_DP_ALU_BUS_FROM_FILL_B) != 0U;
    ctx->mask_sel       = (dp_alu_reg & FT_DP_ALU_MASK_SEL) != 0U;
    ctx->dst_sel        = (dp_alu_reg & FT_DP_ALU_DST_SEL) != 0U;
    ctx->alu_indep_of_d = (((alu8 ^ (alu8 >> 2)) & 0x33U) == 0U);

    if (folded) {
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            uint32_t pm = 0U;
            uint32_t fa = 0U;
            uint32_t fb = 0U;
            if (((pmask_reg >> d) & 1U) != 0U)         pm |= UINT32_C(0x11111111);
            if (((pmask_reg >> (8U + d)) & 1U) != 0U)  pm |= UINT32_C(0x22222222);
            if (((pmask_reg >> (16U + d)) & 1U) != 0U) pm |= UINT32_C(0x44444444);
            if (((pmask_reg >> (24U + d)) & 1U) != 0U) pm |= UINT32_C(0x88888888);
            ctx->folded_plane_pix_mask[d] = pm;

            if (((fill_a >> d) & 1U) != 0U)            fa |= UINT32_C(0x11111111);
            if (((fill_a >> (8U + d)) & 1U) != 0U)     fa |= UINT32_C(0x22222222);
            if (((fill_a >> (16U + d)) & 1U) != 0U)    fa |= UINT32_C(0x44444444);
            if (((fill_a >> (24U + d)) & 1U) != 0U)    fa |= UINT32_C(0x88888888);
            ctx->fill_a_planes[d] = fa;

            if (((fill_b >> d) & 1U) != 0U)            fb |= UINT32_C(0x11111111);
            if (((fill_b >> (8U + d)) & 1U) != 0U)     fb |= UINT32_C(0x22222222);
            if (((fill_b >> (16U + d)) & 1U) != 0U)    fb |= UINT32_C(0x44444444);
            if (((fill_b >> (24U + d)) & 1U) != 0U)    fb |= UINT32_C(0x88888888);
            ctx->fill_b_planes[d] = fb;
        }
    } else {
        uint32_t base_sh = mb ? (comp * 8U) : 0U;
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            ctx->folded_plane_pix_mask[d] = (((plane_ena >> d) & 1U) != 0U) ? UINT32_C(0xFFFFFFFF) : 0U;
            ctx->fill_a_planes[d]         = (((fill_a >> (base_sh + d)) & 1U) != 0U) ? UINT32_C(0xFFFFFFFF) : 0U;
            ctx->fill_b_planes[d]         = (((fill_b >> (base_sh + d)) & 1U) != 0U) ? UINT32_C(0xFFFFFFFF) : 0U;
        }
    }
    ctx->valid = true;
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

void ft_dp_check_pop_timing(FrameThrowerCard *card, PhotonBoard *pb,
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

/* Branchless 8-bit color/mask expansion into 8x 32-bit plane masks */
static inline void ft_dp_expand_byte_to_planes(uint8_t c8, uint32_t out[FT_DP_PER_BOARD]) {
    out[0] = (uint32_t)-(int32_t)((c8 >> 0) & 1U);
    out[1] = (uint32_t)-(int32_t)((c8 >> 1) & 1U);
    out[2] = (uint32_t)-(int32_t)((c8 >> 2) & 1U);
    out[3] = (uint32_t)-(int32_t)((c8 >> 3) & 1U);
    out[4] = (uint32_t)-(int32_t)((c8 >> 4) & 1U);
    out[5] = (uint32_t)-(int32_t)((c8 >> 5) & 1U);
    out[6] = (uint32_t)-(int32_t)((c8 >> 6) & 1U);
    out[7] = (uint32_t)-(int32_t)((c8 >> 7) & 1U);
}

/* Extract the 8-bit pixel across all 8 DPs from the selected transposed FIFO/RAM slot & bit */
static inline uint8_t ft_dp_extract_fifo_byte(const uint32_t fifo[FT_DP_FIFO_DEPTH][FT_DP_PER_BOARD],
                                              uint8_t idx, uint32_t bit_pos) {
    const uint32_t *slot = fifo[idx & 7U];
    uint32_t        sh   = bit_pos & 31U;
    return (uint8_t)(((slot[0] >> sh) & 1U) |
                     (((slot[1] >> sh) & 1U) << 1) |
                     (((slot[2] >> sh) & 1U) << 2) |
                     (((slot[3] >> sh) & 1U) << 3) |
                     (((slot[4] >> sh) & 1U) << 4) |
                     (((slot[5] >> sh) & 1U) << 5) |
                     (((slot[6] >> sh) & 1U) << 6) |
                     (((slot[7] >> sh) & 1U) << 7));
}

void ft_dp_pop_to_pix_buf(PhotonDpState *dp, bool pop_sd, bool pop_msk,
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

void ft_dp_advance_pixel_pipe(PhotonBoard *pb, uint8_t pipe_ctl) {
    PhotonDpState *dp = &pb->dp;
    if ((pipe_ctl & 1U) != 0U) {
        dp->pix_out_src = ft_dp_pix_ring_pop(dp->pix_buf_src, &dp->pix_buf_src_rd);
        dp->pix_out_dst = ft_dp_pix_ring_pop(dp->pix_buf_dst, &dp->pix_buf_dst_rd);
    }
    if ((pipe_ctl & 2U) != 0U) {
        dp->pix_out_mask = ft_dp_pix_ring_pop(dp->pix_buf_mask, &dp->pix_buf_mask_rd);
    }
}

void ft_dp_execute_pixel_path(FrameThrowerCard *card, PhotonBoard *pb,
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

void ft_dp_execute_cas_write(FrameThrowerCard *card, PhotonBoard *pb,
                                    uint32_t addr, uint32_t bus_data,
                                    uint8_t sub_op, uint8_t dp_addr_byte,
                                    bool auto_strip_last) {
    PhotonAsq     *asq  = &pb->asq;
    PhotonDpState *dp   = &pb->dp;
    uint32_t       mode = (addr >> 28) & 0x0FU;
    uint32_t       proc = ((addr >> 27) & 1U) ? 3U : 2U; /* ASQ processes 2 and 3 */
    uint32_t       a27  = addr & UINT32_C(0x07FFFFFF);
    uint32_t       word = ft_dp_addr_to_mem_word(addr);

    if (FT_UNLIKELY(!pb->vram_is_planar)) {
        ft_board_ensure_vram_planar(pb);
    }

    FtDpCachedCtx *ctx = &dp->cached_ctx[proc];
    if (FT_UNLIKELY(!ctx->valid)) {
        ft_dp_build_cached_ctx(card, pb, proc, ctx);
    }

    /* Ultra-fast interior strip SETA (0x55) direct-copy path (DRAW-RECTANGLE / BITBLT / FILL) */
    if (FT_LIKELY(mode == FT_ADDR_MODE_STRIP && (sub_op & 3U) == 0U && !auto_strip_last &&
                  pb->vram != NULL && !ctx->folded && ctx->plane_ena == 0xFFU &&
                  ctx->alu8 == 0x55U && (ctx->src_sel == 0U || ctx->src_sel == 3U))) {
        uint32_t  word_idx  = (a27 >> 5) & UINT32_C(0x0003FFFF);
        uint32_t *vram_word = (uint32_t *)(void *)(pb->vram + ((size_t)word_idx << 5));
        if (ctx->src_sel == 0U) {
            if (ctx->bus_fill_b) {
                memcpy(vram_word, ctx->fill_b_planes, sizeof(uint32_t) * FT_DP_PER_BOARD);
            } else {
                uint32_t comp = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
                uint8_t  c8   = (uint8_t)(ft_is_multiboard(card)
                                              ? ((bus_data >> (comp * 8U)) & 0xFFU)
                                              : (bus_data & 0xFFU));
                ft_dp_expand_byte_to_planes(c8, vram_word);
            }
        } else {
            bool    ram_mode = (dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U;
            uint8_t src_idx  = ram_mode ? ((dp_addr_byte >> 5) & 7U) : (dp->src_rd_ptr & 7U);
            memcpy(vram_word, dp->src_fifo[src_idx], sizeof(uint32_t) * FT_DP_PER_BOARD);
        }
        ft_vram_mark_dirty_page(pb, word_idx >> 7);
        card->vram_writes++;
        card->vram_dirty = true;
        card->dirty_seq++;
        if (FT_UNLIKELY((sub_op & 0x0CU) != 0U)) {
            bool pop_sd  = (sub_op & 8U) != 0U;
            bool pop_msk = (sub_op & 4U) != 0U;
            if (!dp->row_open) {
                ft_record_hazard(card, pb->slot, ft_asq_full_pc(asq),
                                 FT_HAZARD_POP_DURING_RAS, sub_op);
                dp->row_open = true;
            }
            ft_dp_check_pop_timing(card, pb, pop_sd, pop_msk, dp_addr_byte, sub_op);
            ft_dp_pop_to_pix_buf(dp, pop_sd, pop_msk, dp_addr_byte);
        }
        return;
    }

    uint32_t        comp           = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    bool            mb             = ft_is_multiboard(card);
    bool            folded         = ctx->folded;
    bool            bus_fill_b     = ctx->bus_fill_b;
    uint8_t         alu8           = ctx->alu8;
    uint8_t         src_sel        = ctx->src_sel;
    uint8_t         plane_ena      = ctx->plane_ena;
    uint32_t        pix_mask       = UINT32_C(0xFFFFFFFF);
    const uint32_t *plane_mask_ptr = ctx->folded_plane_pix_mask;
    uint32_t        adj_plane_mask[FT_DP_PER_BOARD];
    uint32_t        tmp_src[FT_DP_PER_BOARD];
    const uint32_t *src_ptr = NULL;

    if (src_sel == 0U) {
        if (bus_fill_b) {
            src_ptr = ctx->fill_b_planes;
        } else if (mode == FT_ADDR_MODE_PLANE || mode > FT_ADDR_MODE_FILL_INVERSE) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                tmp_src[d] = bus_data;
            }
            src_ptr = tmp_src;
        }
    }

    switch (mode) {
    case FT_ADDR_MODE_PIXEL: {
        uint32_t pix = a27 & 31U;
        pix_mask     = UINT32_C(1) << pix;
        if (src_sel == 0U && !bus_fill_b) {
            uint8_t c8 = (uint8_t)(mb ? ((bus_data >> (comp * 8U)) & 0xFFU) : (bus_data & 0xFFU));
            ft_dp_expand_byte_to_planes(c8, tmp_src);
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_STRIP: {
        bool x_back   = (asq->addr_gen_ctrl & ASQ_AGC_X_BACKWARDS) != 0U;
        bool en_first = (sub_op & 2U) != 0U;
        bool en_last  = ((sub_op & 1U) != 0U) || auto_strip_last;
        pix_mask      = ft_dp_strip_pixel_mask(a27 & 31U, asq->addr_gen_last_edge,
                                               x_back, en_first, en_last);
        if (src_sel == 0U && !bus_fill_b) {
            uint8_t c8 = (uint8_t)(mb ? ((bus_data >> (comp * 8U)) & 0xFFU) : (bus_data & 0xFFU));
            ft_dp_expand_byte_to_planes(c8, tmp_src);
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_8BIT_COMP: {
        uint32_t c_sel = (asq->addr_gen_ctrl & ASQ_AGC_COMP_MASK) >> ASQ_AGC_COMP_SHIFT;
        uint32_t pix   = a27 & 31U;
        pix_mask       = UINT32_C(1) << pix;
        if (src_sel == 0U && !bus_fill_b) {
            uint8_t c8 = (uint8_t)((bus_data >> ((c_sel & 3U) * 8U)) & 0xFFU);
            ft_dp_expand_byte_to_planes(c8, tmp_src);
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_16BIT_COMP: {
        uint32_t c_sel = (asq->addr_gen_ctrl & ASQ_AGC_COMP_MASK) >> ASQ_AGC_COMP_SHIFT;
        uint32_t pix   = a27 & 31U;
        pix_mask       = UINT32_C(1) << pix;
        if (src_sel == 0U && !bus_fill_b) {
            uint32_t h16 = (bus_data >> (((c_sel >> 1) & 1U) * 16U)) & 0xFFFFU;
            uint8_t  c8  = (uint8_t)((mb && ((comp & 1U) != 0U)) ? (h16 >> 8) : (h16 & 0xFFU));
            ft_dp_expand_byte_to_planes(c8, tmp_src);
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = (a27 >> 22) & 31U;
        memset(adj_plane_mask, 0, sizeof(adj_plane_mask));
        if (mb && (plane >> 3) != comp) {
            plane_ena = 0U;
        } else {
            uint32_t p = plane & 7U;
            plane_ena &= (uint8_t)(1U << p);
            adj_plane_mask[p] = ctx->folded_plane_pix_mask[p];
        }
        plane_mask_ptr = adj_plane_mask;
        break;
    }
    case FT_ADDR_MODE_8BIT: {
        uint32_t base_pix = (a27 & 7U) * 4U;
        pix_mask          = UINT32_C(0x0000000F) << base_pix;
        if (mb) {
            uint32_t c_sel = (a27 >> 25) & 3U;
            if (c_sel != comp) {
                plane_ena = 0U;
                memset(adj_plane_mask, 0, sizeof(adj_plane_mask));
                plane_mask_ptr = adj_plane_mask;
            }
        }
        if (src_sel == 0U && !bus_fill_b) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 4U; k++) {
                    uint8_t byte = (uint8_t)((bus_data >> (k * 8U)) & 0xFFU);
                    if (((byte >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                tmp_src[d] = w;
            }
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_16BIT: {
        uint32_t base_pix = (a27 & 15U) * 2U;
        pix_mask          = UINT32_C(0x00000003) << base_pix;
        if (src_sel == 0U && !bus_fill_b) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 2U; k++) {
                    uint32_t h16  = (bus_data >> (k * 16U)) & 0xFFFFU;
                    uint8_t  byte = (uint8_t)(((comp & 1U) != 0U) ? (h16 >> 8) : (h16 & 0xFFU));
                    if (((byte >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                tmp_src[d] = w;
            }
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_4BIT: {
        uint32_t base_pix = (a27 & 3U) * 8U;
        uint32_t plane_lo = ((a27 >> 24) & 1U) * 4U;
        pix_mask          = UINT32_C(0x000000FF) << base_pix;
        plane_ena        &= (uint8_t)(0x0FU << plane_lo);
        memset(adj_plane_mask, 0, sizeof(adj_plane_mask));
        for (uint32_t d = plane_lo; d < plane_lo + 4U; d++) {
            adj_plane_mask[d] = ctx->folded_plane_pix_mask[d];
        }
        plane_mask_ptr = adj_plane_mask;
        if (src_sel == 0U && !bus_fill_b) {
            for (uint32_t d = 0U; d < 4U; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 8U; k++) {
                    uint32_t nib = (bus_data >> (k * 4U)) & 0x0FU;
                    if (((nib >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                tmp_src[plane_lo + d] = w;
            }
            src_ptr = tmp_src;
        }
        break;
    }
    case FT_ADDR_MODE_2BIT: {
        uint32_t base_pix = (a27 & 1U) * 16U;
        uint32_t plane_lo = ((a27 >> 23) & 3U) * 2U;
        pix_mask          = UINT32_C(0x0000FFFF) << base_pix;
        plane_ena        &= (uint8_t)(0x03U << plane_lo);
        memset(adj_plane_mask, 0, sizeof(adj_plane_mask));
        adj_plane_mask[plane_lo]      = ctx->folded_plane_pix_mask[plane_lo];
        adj_plane_mask[plane_lo + 1U] = ctx->folded_plane_pix_mask[plane_lo + 1U];
        plane_mask_ptr = adj_plane_mask;
        if (src_sel == 0U && !bus_fill_b) {
            for (uint32_t d = 0U; d < 2U; d++) {
                uint32_t w = 0U;
                for (uint32_t k = 0U; k < 16U; k++) {
                    uint32_t p2 = (bus_data >> (k * 2U)) & 0x03U;
                    if (((p2 >> d) & 1U) != 0U) {
                        w |= (UINT32_C(1) << ((base_pix + k) & 31U));
                    }
                }
                tmp_src[plane_lo + d] = w;
            }
            src_ptr = tmp_src;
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
        if (src_sel == 0U) {
            if (mode == FT_ADDR_MODE_FILL_EXPAND) {
                for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                    tmp_src[d] = (ctx->fill_a_planes[d] & fill_bits) |
                                 (ctx->fill_b_planes[d] & ~fill_bits);
                }
                src_ptr = tmp_src;
            } else {
                src_ptr = ctx->fill_a_planes;
            }
        }
        break;
    }
    default:
        break;
    }

    bool    ram_mode = (dp->draw_ctrl & FT_DP_DRAW_RAM_MODE) != 0U;
    uint8_t ram_slot = (dp_addr_byte >> 5) & 7U;
    uint8_t src_idx  = ram_mode ? ram_slot : (dp->src_rd_ptr & 7U);
    uint8_t msk_idx  = ram_mode ? ram_slot : (dp->mask_rd_ptr & 7U);
    uint8_t dst_idx  = ram_mode ? ram_slot : (dp->dst_rd_ptr & 7U);

    if (src_sel != 0U) {
        if (src_sel == 3U) {
            src_ptr = dp->src_fifo[src_idx];
        } else if (src_sel == 2U) {
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                tmp_src[d] = ft_dp_draw_data_bit(dp, d) ? UINT32_C(0xFFFFFFFF) : 0U;
            }
            src_ptr = tmp_src;
        } else {
            memset(tmp_src, 0, sizeof(tmp_src));
            src_ptr = tmp_src;
        }
    }

    uint32_t        tmp_msk[FT_DP_PER_BOARD];
    const uint32_t *msk_ptr;
    if (ctx->mask_sel) {
        msk_ptr = dp->mask_fifo[msk_idx];
    } else if ((alu8 & 0x0FU) == ((alu8 >> 4) & 0x0FU)) {
        /* Mask-independent ALU: avoid expanding ext_mask_reg */
        msk_ptr = ctx->fill_a_planes;
    } else {
        ft_dp_expand_byte_to_planes(dp->ext_mask_reg, tmp_msk);
        msk_ptr = tmp_msk;
    }

    if (FT_LIKELY(pb->vram != NULL && pix_mask != 0U)) {
        uint32_t        word_idx  = word & UINT32_C(0x0003FFFF);
        uint32_t       *vram_word = (uint32_t *)(void *)(pb->vram + ((size_t)word_idx << 5));
        const uint32_t *dst_ptr   = ctx->dst_sel ? dp->dst_fifo[dst_idx] : vram_word;
        bool            overwrite = (pix_mask == UINT32_C(0xFFFFFFFF)) &&
                                    (plane_ena == 0xFFU) &&
                                    !folded;
        ft_dp_alu_merge_8planes(vram_word, src_ptr, dst_ptr, msk_ptr,
                                plane_mask_ptr, pix_mask, alu8, overwrite,
                                pb->has_avx2);
        ft_vram_mark_dirty_page(pb, word_idx >> 7);
        card->vram_writes++;
        card->vram_dirty = true;
        card->dirty_seq++;
    }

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

void ft_dp_execute_umem_dp(FrameThrowerCard *card, PhotonBoard *pb,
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
        memcpy(dp->prev_read, planes, sizeof(dp->prev_read));

        if (sub == 1U) {
            /* Push Src FIFO via 8-plane 64->32 funnel barrel shifter (6-bit shift <5:0>) */
            uint32_t rot = dp->src_shift & 63U;
            if (dp->src_ignore_first) {
                memcpy(dp->src_saved, planes, sizeof(dp->src_saved));
                dp->src_ignore_first = false;
            } else {
                uint8_t idx = dp->src_wr_ptr & 7U;
                ft_dp_funnel_shift_8planes(dp->src_fifo[idx], dp->src_saved, planes, rot, pb->has_avx2);
                memcpy(dp->src_saved, planes, sizeof(dp->src_saved));
                dp->src_push_cyc[idx] = asq->cycle_count;
                dp->src_push_valid   |= (uint8_t)(1U << idx);
                dp->src_wr_ptr = (uint8_t)((dp->src_wr_ptr + 1U) & 7U);
                if (dp->src_count < FT_DP_FIFO_DEPTH) {
                    dp->src_count++;
                }
            }
            dp->last_src_push_cycle = asq->cycle_count;
        } else if (sub == 2U) {
            /* Push Mask FIFO via 8-plane 64->32 funnel barrel shifter (6-bit shift <5:0>) */
            uint32_t rot = dp->mask_shift & 63U;
            if (dp->mask_ignore_first) {
                memcpy(dp->mask_saved, planes, sizeof(dp->mask_saved));
                dp->mask_ignore_first = false;
            } else {
                uint8_t idx = dp->mask_wr_ptr & 7U;
                ft_dp_funnel_shift_8planes(dp->mask_fifo[idx], dp->mask_saved, planes, rot, pb->has_avx2);
                memcpy(dp->mask_saved, planes, sizeof(dp->mask_saved));
                dp->mask_push_cyc[idx] = asq->cycle_count;
                dp->mask_push_valid   |= (uint8_t)(1U << idx);
                dp->mask_wr_ptr = (uint8_t)((dp->mask_wr_ptr + 1U) & 7U);
                if (dp->mask_count < FT_DP_FIFO_DEPTH) {
                    dp->mask_count++;
                }
            }
            dp->last_mask_push_cycle = asq->cycle_count;
        } else if (sub == 3U) {
            /* Push Dst FIFO directly (transposed 32-byte vector copy) */
            uint8_t idx = dp->dst_wr_ptr & 7U;
            memcpy(dp->dst_fifo[idx], planes, sizeof(uint32_t) * FT_DP_PER_BOARD);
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

