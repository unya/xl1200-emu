/*
 * SPDX-License-Identifier: MIT
 *
 * ft_hle.c — Symbolics FrameThrower 41-Opcode *MAIN-QUEUE* Command-Queue HLE
 *
 * Developed from scratch in pure ISO C11 (zero OS/POSIX/Win32/SDL headers;
 * zero writable .data/.bss globals). Operates on per-board 8 MiB planar VRAM
 * and per-board Scratchpad through ft_internal.h choke-point dirty helpers so
 * COW checkpoints (Ctrl+F5) and VFT0 v3 snapshots stay bit-exact.
 */

#include "ft_internal.h"

#include <stdio.h>

/* ========================================================================== *
 * 1. Planar Per-Board VRAM & Scratchpad Helpers (Choke-Point Dirty Tracking) *
 * ========================================================================== */

static inline uint32_t ft_hle_spad_get(const FrameThrowerCard *card, uint32_t idx) {
    if (card->boards[0].scratchpad == NULL) {
        return 0U;
    }
    return card->boards[0].scratchpad[idx & (FT_SPAD_WORDS - 1U)];
}

static inline void ft_hle_spad_set_all(FrameThrowerCard *card, uint32_t idx, uint32_t val) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        ft_spad_write_word(&card->boards[b], idx, val);
    }
}

static inline PhotonBoard *ft_hle_board_for_comp(FrameThrowerCard *card, uint32_t comp) {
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

static inline uint8_t ft_hle_vram_read_comp(const FrameThrowerCard *card, uint32_t pix_idx,
                                            uint32_t comp) {
    const PhotonBoard *pb = ft_is_multiboard(card)
                                ? ft_board_for_component(card, comp)
                                : &card->boards[0];
    if (pb->vram == NULL) {
        return 0U;
    }
    return pb->vram[pix_idx & (FT_BOARD_VRAM_BYTES - 1U)];
}

static inline void ft_hle_vram_write_comp(FrameThrowerCard *card, uint32_t pix_idx,
                                          uint32_t comp, uint8_t val) {
    PhotonBoard *pb = ft_is_multiboard(card)
                          ? ft_hle_board_for_comp(card, comp)
                          : &card->boards[0];
    if (pb->vram == NULL) {
        return;
    }
    uint32_t off = pix_idx & (FT_BOARD_VRAM_BYTES - 1U);
    pb->vram[off] = val;
    ft_vram_mark_dirty_byte(pb, off);
}

static inline uint32_t ft_hle_vram_read_pix32(const FrameThrowerCard *card, uint32_t pix_idx) {
    if (ft_is_multiboard(card)) {
        uint32_t off = pix_idx & (FT_VRAM_PIXELS - 1U);
        uint32_t r = (uint32_t)ft_board_for_component(card, 0U)->vram[off];
        uint32_t g = (uint32_t)ft_board_for_component(card, 1U)->vram[off];
        uint32_t b = (uint32_t)ft_board_for_component(card, 2U)->vram[off];
        uint32_t a = (uint32_t)ft_board_for_component(card, 3U)->vram[off];
        return r | (g << 8) | (b << 16) | (a << 24);
    }
    uint32_t off = (pix_idx & (FT_VRAM_PIXELS_1B_FOLDED - 1U)) * 4U;
    return ft_le32_read(&card->boards[0].vram[off]);
}

static inline void ft_hle_vram_write_pix32(FrameThrowerCard *card, uint32_t pix_idx, uint32_t val) {
    if (ft_is_multiboard(card)) {
        uint32_t off = pix_idx & (FT_VRAM_PIXELS - 1U);
        for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
            PhotonBoard *pb = ft_hle_board_for_comp(card, c);
            if (pb->vram != NULL) {
                pb->vram[off] = (uint8_t)((val >> (c * 8U)) & 0xFFU);
                ft_vram_mark_dirty_byte(pb, off);
            }
        }
        return;
    }
    PhotonBoard *pb0 = &card->boards[0];
    if (pb0->vram != NULL) {
        uint32_t off = (pix_idx & (FT_VRAM_PIXELS_1B_FOLDED - 1U)) * 4U;
        ft_le32_write(&pb0->vram[off], val);
        ft_vram_mark_dirty_byte(pb0, off);
    }
}

static inline bool ft_hle_is_32bit(const FrameThrowerCard *card, uint32_t alu_word,
                                   bool force_folded) {
    if (ft_is_multiboard(card)) {
        return true;
    }
    return force_folded || ((alu_word & FT_DP_ALU_FOLDED) != 0U);
}

static inline uint32_t ft_hle_read_pix(const FrameThrowerCard *card, uint32_t loc, bool pix32) {
    if (pix32) {
        return ft_hle_vram_read_pix32(card, loc);
    }
    return (uint32_t)ft_hle_vram_read_comp(card, loc, 0U);
}

/* Authentic Photon ADD-* arithmetic: per-byte wrap modulo 256, masked by plane mask */
static inline uint32_t ft_hle_add_wrap8_lanes(uint32_t dst, uint32_t src, uint32_t mask) {
    uint32_t out = 0U;
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t sh  = i * 8U;
        uint32_t d   = (dst >> sh) & 0xFFU;
        uint32_t s   = (src >> sh) & 0xFFU;
        uint32_t m   = (mask >> sh) & 0xFFU;
        uint32_t sum = (d + s) & 0xFFU;
        uint32_t res = (d & ~m) | (sum & m);
        out |= (res << sh);
    }
    return out;
}

static inline void ft_hle_write_pix(FrameThrowerCard *card, uint32_t loc,
                                    uint32_t color, uint8_t alu4, uint32_t mask,
                                    bool pix32, bool additive) {
    if (pix32) {
        uint32_t lim = ft_is_multiboard(card) ? FT_VRAM_PIXELS : FT_VRAM_PIXELS_1B_FOLDED;
        if (loc >= lim) {
            return;
        }
        uint32_t dst = ft_hle_vram_read_pix32(card, loc);
        uint32_t out = additive
                           ? ft_hle_add_wrap8_lanes(dst, color, mask)
                           : ((dst & ~mask) | (ft_alu4_eval(alu4, color, dst) & mask));
        ft_hle_vram_write_pix32(card, loc, out);
    } else {
        if (loc >= FT_BOARD_VRAM_BYTES) {
            return;
        }
        uint32_t m8  = mask & 0xFFU;
        uint32_t c8  = color & 0xFFU;
        uint32_t dst = (uint32_t)ft_hle_vram_read_comp(card, loc, 0U);
        uint32_t out = additive
                           ? ft_hle_add_wrap8_lanes(dst, c8, m8)
                           : ((dst & ~m8) | (ft_alu4_eval(alu4, c8, dst) & m8));
        ft_hle_vram_write_comp(card, loc, 0U, (uint8_t)(out & 0xFFU));
    }
}

static inline void ft_hle_plot_xy(FrameThrowerCard *card,
                                  int32_t x, int32_t y, uint32_t span,
                                  uint32_t color, uint8_t alu4, uint32_t mask,
                                  bool pix32, bool additive) {
    if (x < 0 || y < 0 || span == 0U) {
        return;
    }
    uint64_t loc = (uint64_t)(uint32_t)y * (uint64_t)span + (uint64_t)(uint32_t)x;
    uint64_t lim = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                      : (uint64_t)FT_VRAM_PIXELS;
    if (loc >= lim) {
        return;
    }
    ft_hle_write_pix(card, (uint32_t)loc, color, alu4, mask, pix32, additive);
}

static inline uint32_t ft_hle_read_plane_bit(const FrameThrowerCard *card, uint32_t bit_offset) {
    if (bit_offset >= FT_VRAM_PIXELS) {
        return 0U;
    }
    return (uint32_t)(ft_hle_vram_read_comp(card, bit_offset, 0U) & 1U);
}

/* Authentic Photon STIPPLE bit read: FT_ADDR_MODE_8BIT word (bit_offset >> 5), bit (bit_offset & 31) */
static inline uint32_t ft_hle_read_stipple_bit(const FrameThrowerCard *card, uint64_t bit_offset) {
    uint32_t widx   = (uint32_t)(bit_offset >> 5);
    uint32_t bit_i  = (uint32_t)(bit_offset & 31U);
    uint32_t byte_i = bit_i >> 3;
    uint32_t bit_b  = bit_i & 7U;
    bool     mb     = ft_is_multiboard(card);
    uint32_t comp   = mb ? ((widx >> 22) & 3U) : 0U;
    uint32_t baddr  = ((widx & (mb ? UINT32_C(0x3FFFFF) : UINT32_C(0x1FFFFF))) * 4U) + byte_i;
    return (uint32_t)((ft_hle_vram_read_comp(card, baddr, comp) >> bit_b) & 1U);
}

/* ========================================================================== *
 * 2. 41 *MAIN-QUEUE* Command Handlers                                        *
 * ========================================================================== */

/*
 * HLE: INTERBOARD-TEST / SLOW-SOURCE / SLOW-DESTINATION (opcodes 4, 5, 6 — 2 words)
 * Replicates pixels 0..255 from source component board to all 4 Photon boards.
 */
static void ft_hle_interboard_test(FrameThrowerCard *card, uint32_t fp) {
    if (!ft_is_multiboard(card)) {
        return;
    }
    uint32_t src_comp = ft_hle_spad_get(card, fp + 1U) & 3U;
    const PhotonBoard *src_pb = ft_board_for_component(card, src_comp);
    if (src_pb->vram == NULL) {
        return;
    }
    uint8_t tmp[256];
    memcpy(tmp, src_pb->vram, sizeof(tmp));
    for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
        PhotonBoard *dst_pb = ft_hle_board_for_comp(card, c);
        if (dst_pb->vram != NULL) {
            memcpy(dst_pb->vram, tmp, sizeof(tmp));
            ft_vram_mark_dirty_range(dst_pb, 0U, (uint32_t)sizeof(tmp));
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: DRAW-LINE / ADD-LINE (opcodes 9, 10, 259, 260 — 10 words) */
static void ft_hle_draw_line(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                             bool additive) {
    int32_t  x1       = (int32_t)ft_hle_spad_get(card, fp + 1U);
    int32_t  y1       = (int32_t)ft_hle_spad_get(card, fp + 2U);
    int32_t  x2       = (int32_t)ft_hle_spad_get(card, fp + 3U);
    int32_t  y2       = (int32_t)ft_hle_spad_get(card, fp + 4U);
    uint32_t color    = ft_hle_spad_get(card, fp + 5U);
    uint32_t span     = ft_hle_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_hle_spad_get(card, fp + 7U);
    uint32_t mask     = ft_hle_spad_get(card, fp + 8U);
    uint32_t draw_end = ft_hle_spad_get(card, fp + 9U);

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    int32_t dx = (x2 >= x1) ? (x2 - x1) : (x1 - x2);
    int32_t dy = (y2 >= y1) ? (y2 - y1) : (y1 - y2);
    int32_t sx = (x1 < x2) ? 1 : -1;
    int32_t sy = (y1 < y2) ? 1 : -1;
    int32_t err = dx - dy;

    int32_t x = x1;
    int32_t y = y1;
    const uint32_t max_steps = 65536U;

    for (uint32_t guard = 0U; guard < max_steps; guard++) {
        bool at_end = (x == x2 && y == y2);
        if (!at_end || draw_end != 0U) {
            ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
        }
        if (at_end) {
            break;
        }
        int32_t e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x += sx;
        }
        if (e2 < dx) {
            err += dx;
            y += sy;
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: DRAW-RECTANGLE / ADD-RECTANGLE (opcodes 11, 257, 258 — 9 words) */
static void ft_hle_draw_rect(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                             bool additive) {
    int32_t  w_s      = (int32_t)ft_hle_spad_get(card, fp + 1U);
    int32_t  h_s      = (int32_t)ft_hle_spad_get(card, fp + 2U);
    int32_t  rx       = (int32_t)ft_hle_spad_get(card, fp + 3U);
    int32_t  ry       = (int32_t)ft_hle_spad_get(card, fp + 4U);
    uint32_t color    = ft_hle_spad_get(card, fp + 5U);
    uint32_t span     = ft_hle_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_hle_spad_get(card, fp + 7U);
    uint32_t mask     = ft_hle_spad_get(card, fp + 8U);

    if (w_s <= 0 || h_s <= 0 || span == 0U) {
        return;
    }
    uint32_t w = (uint32_t)w_s;
    uint32_t h = (uint32_t)h_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    mb    = ft_is_multiboard(card);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);
    uint64_t lim  = (pix32 && !mb) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                   : (uint64_t)FT_VRAM_PIXELS;

    /* Fast path: solid opaque fill with TV:ALU-SETA (5) and full plane mask */
    bool fast_seta = (!additive) && (alu4 == 5U) &&
                     (pix32 ? (mask == UINT32_C(0xFFFFFFFF)) : ((mask & 0xFFU) == 0xFFU));

    for (uint32_t row = 0U; row < h; row++) {
        int32_t y = ry + (int32_t)row;
        if (y < 0) {
            continue;
        }
        uint64_t row_base = (uint64_t)(uint32_t)y * (uint64_t)span;
        if (fast_seta && rx >= 0) {
            uint64_t start = row_base + (uint64_t)(uint32_t)rx;
            if (start < lim) {
                uint32_t count = w;
                if (start + count > lim) {
                    count = (uint32_t)(lim - start);
                }
                if (mb) {
                    for (uint32_t c = 0U; c < FT_NUM_PHOTONS; c++) {
                        PhotonBoard *pb = ft_hle_board_for_comp(card, c);
                        if (pb->vram != NULL) {
                            memset(&pb->vram[(size_t)start],
                                   (int)((color >> (c * 8U)) & 0xFFU), count);
                            ft_vram_mark_dirty_range(pb, (uint32_t)start, count);
                        }
                    }
                } else if (pix32) {
                    PhotonBoard *pb0 = &card->boards[0];
                    if (pb0->vram != NULL) {
                        for (uint32_t col = 0U; col < count; col++) {
                            ft_le32_write(&pb0->vram[((size_t)start + col) * 4U], color);
                        }
                        ft_vram_mark_dirty_range(pb0, (uint32_t)(start * 4U), count * 4U);
                    }
                } else {
                    PhotonBoard *pb0 = &card->boards[0];
                    if (pb0->vram != NULL) {
                        memset(&pb0->vram[(size_t)start], (int)(color & 0xFFU), count);
                        ft_vram_mark_dirty_range(pb0, (uint32_t)start, count);
                    }
                }
            }
            continue;
        }
        for (uint32_t col = 0U; col < w; col++) {
            ft_hle_plot_xy(card, rx + (int32_t)col, y, span, color, alu4, mask, pix32, additive);
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: DRAW-TRIANGLE / ADD-TRIANGLE (opcodes 12, 255, 256 — 28 words) */
static void ft_hle_draw_triangle(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                                 bool additive) {
    int32_t  denom_l   = (int32_t)ft_hle_spad_get(card, fp + 1U);
    int32_t  x_l       = (int32_t)ft_hle_spad_get(card, fp + 2U);
    int32_t  dx_i_l    = (int32_t)ft_hle_spad_get(card, fp + 3U);
    int32_t  dx_r_l    = (int32_t)ft_hle_spad_get(card, fp + 4U);
    int32_t  err_l     = (int32_t)ft_hle_spad_get(card, fp + 5U);
    int32_t  denom_r   = (int32_t)ft_hle_spad_get(card, fp + 6U);
    int32_t  x_r       = (int32_t)ft_hle_spad_get(card, fp + 7U);
    int32_t  dx_i_r    = (int32_t)ft_hle_spad_get(card, fp + 8U);
    int32_t  dx_r_r    = (int32_t)ft_hle_spad_get(card, fp + 9U);
    int32_t  err_r     = (int32_t)ft_hle_spad_get(card, fp + 10U);
    uint32_t color     = ft_hle_spad_get(card, fp + 11U);
    uint32_t alu_word  = ft_hle_spad_get(card, fp + 12U);
    uint32_t mask      = ft_hle_spad_get(card, fp + 13U);
    uint32_t span      = ft_hle_spad_get(card, fp + 14U);
    int32_t  which     = (int32_t)ft_hle_spad_get(card, fp + 15U);
    int32_t  y_top     = (int32_t)ft_hle_spad_get(card, fp + 16U);
    int32_t  y_mid     = (int32_t)ft_hle_spad_get(card, fp + 17U);
    int32_t  y_bot     = (int32_t)ft_hle_spad_get(card, fp + 18U);
    int32_t  clip_xmin = (int32_t)ft_hle_spad_get(card, fp + 19U);
    int32_t  clip_xmax = (int32_t)ft_hle_spad_get(card, fp + 20U);
    int32_t  clip_ymin = (int32_t)ft_hle_spad_get(card, fp + 21U);
    int32_t  clip_ymax = (int32_t)ft_hle_spad_get(card, fp + 22U);

    if (span == 0U || clip_xmax <= clip_xmin || clip_ymax <= clip_ymin) {
        return;
    }
    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    int32_t  y          = y_top - 1;
    int32_t  y_target   = y_mid;
    uint32_t total_rows = 0U;

    for (int pass = 0; pass < 2; pass++) {
        if (y < y_bot) {
            break;
        }
        while (y >= y_target && total_rows < 4096U) {
            if (y >= clip_ymin && y < clip_ymax && y >= 0) {
                int32_t xs = (x_l >= clip_xmin) ? x_l : clip_xmin;
                int32_t xe = (x_r <= clip_xmax) ? x_r : clip_xmax;
                if (xs < 0) {
                    xs = 0;
                }
                if (xe > 4096) {
                    xe = 4096;
                }
                for (int32_t x = xs; x < xe; x++) {
                    ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
                }
            }

            y--;
            total_rows++;

            x_l -= dx_i_l;
            err_l -= dx_r_l;
            if (denom_l > 0) {
                if (err_l < 0) {
                    err_l += denom_l;
                    x_l -= 1;
                } else if (err_l >= denom_l) {
                    err_l -= denom_l;
                    x_l += 1;
                }
            }

            x_r -= dx_i_r;
            err_r -= dx_r_r;
            if (denom_r > 0) {
                if (err_r < 0) {
                    err_r += denom_r;
                    x_r -= 1;
                } else if (err_r >= denom_r) {
                    err_r -= denom_r;
                    x_r += 1;
                }
            }
        }

        y_target = y_bot;
        if (which == 0) {
            break;
        }
        if (which > 0) {
            denom_l = (int32_t)ft_hle_spad_get(card, fp + 23U);
            x_l     = (int32_t)ft_hle_spad_get(card, fp + 24U);
            dx_i_l  = (int32_t)ft_hle_spad_get(card, fp + 25U);
            dx_r_l  = (int32_t)ft_hle_spad_get(card, fp + 26U);
            err_l   = (int32_t)ft_hle_spad_get(card, fp + 27U);
        } else {
            denom_r = (int32_t)ft_hle_spad_get(card, fp + 23U);
            x_r     = (int32_t)ft_hle_spad_get(card, fp + 24U);
            dx_i_r  = (int32_t)ft_hle_spad_get(card, fp + 25U);
            dx_r_r  = (int32_t)ft_hle_spad_get(card, fp + 26U);
            err_r   = (int32_t)ft_hle_spad_get(card, fp + 27U);
        }
        which = 0;
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: BITBLT (op 13 — 18 words) / ADD-BITBLT (op 267 — 15 words, no mask coords/span) */
static void ft_hle_bitblt(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t alu_word  = ft_hle_spad_get(card, fp + 1U);
    int32_t  w_s       = (int32_t)ft_hle_spad_get(card, fp + 2U);
    int32_t  sx        = (int32_t)ft_hle_spad_get(card, fp + 3U);
    int32_t  sy        = (int32_t)ft_hle_spad_get(card, fp + 4U);
    int32_t  mx        = 0;
    int32_t  my        = 0;
    int32_t  dx        = 0;
    int32_t  dy        = 0;
    int32_t  h_s       = 0;
    uint32_t d_span    = 0U;
    uint32_t mask      = 0U;
    int32_t  sw_s      = 0;
    int32_t  sh_s      = 0;
    uint32_t s_phase_x = 0U;
    uint32_t s_phase_y = 0U;
    uint32_t m_span    = 0U;
    uint32_t s_span    = 0U;

    if (additive) {
        dx        = (int32_t)ft_hle_spad_get(card, fp + 5U);
        dy        = (int32_t)ft_hle_spad_get(card, fp + 6U);
        h_s       = (int32_t)ft_hle_spad_get(card, fp + 7U);
        d_span    = ft_hle_spad_get(card, fp + 8U);
        mask      = ft_hle_spad_get(card, fp + 9U);
        sw_s      = (int32_t)ft_hle_spad_get(card, fp + 10U);
        sh_s      = (int32_t)ft_hle_spad_get(card, fp + 11U);
        s_phase_x = ft_hle_spad_get(card, fp + 12U);
        s_phase_y = ft_hle_spad_get(card, fp + 13U);
        s_span    = ft_hle_spad_get(card, fp + 14U);
    } else {
        mx        = (int32_t)ft_hle_spad_get(card, fp + 5U);
        my        = (int32_t)ft_hle_spad_get(card, fp + 6U);
        dx        = (int32_t)ft_hle_spad_get(card, fp + 7U);
        dy        = (int32_t)ft_hle_spad_get(card, fp + 8U);
        h_s       = (int32_t)ft_hle_spad_get(card, fp + 9U);
        d_span    = ft_hle_spad_get(card, fp + 10U);
        mask      = ft_hle_spad_get(card, fp + 11U);
        sw_s      = (int32_t)ft_hle_spad_get(card, fp + 12U);
        sh_s      = (int32_t)ft_hle_spad_get(card, fp + 13U);
        s_phase_x = ft_hle_spad_get(card, fp + 14U);
        s_phase_y = ft_hle_spad_get(card, fp + 15U);
        m_span    = ft_hle_spad_get(card, fp + 16U);
        s_span    = ft_hle_spad_get(card, fp + 17U);
    }

    if (w_s == 0 || h_s == 0 || d_span == 0U || s_span == 0U) {
        return;
    }
    uint32_t w   = (w_s < 0) ? (uint32_t)(-(int64_t)w_s) : (uint32_t)w_s;
    uint32_t h   = (h_s < 0) ? (uint32_t)(-(int64_t)h_s) : (uint32_t)h_s;
    uint32_t s_w = (sw_s < 0) ? (uint32_t)(-(int64_t)sw_s) : (uint32_t)sw_s;
    uint32_t s_h = (sh_s < 0) ? (uint32_t)(-(int64_t)sh_s) : (uint32_t)sh_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    uint8_t alu_m1   = (uint8_t)(alu_word & 0xFU);
    uint8_t alu_m0   = (uint8_t)((alu_word >> 4) & 0xFU);
    bool    pix32    = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim     = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                          : (uint64_t)FT_VRAM_PIXELS;
    bool    use_mask = (alu_m1 != alu_m0) && (m_span != 0U);
    bool    tile_x   = (s_w > 0U) && (s_w < w || s_phase_x != 0U);
    bool    tile_y   = (s_h > 0U) && (s_h < h || s_phase_y != 0U);

    bool rev_y = (h_s < 0);
    bool rev_x = (w_s < 0);

    for (uint32_t yi = 0U; yi < h; yi++) {
        uint32_t row = rev_y ? (h - 1U - yi) : yi;
        int32_t  dst_y = dy + (int32_t)row;
        if (dst_y < 0) {
            continue;
        }
        uint32_t src_row = tile_y ? ((row + s_phase_y) % s_h) : row;
        int32_t  src_y = sy + (int32_t)src_row;
        if (src_y < 0) {
            continue;
        }

        for (uint32_t xi = 0U; xi < w; xi++) {
            uint32_t col = rev_x ? (w - 1U - xi) : xi;
            int32_t  dst_x = dx + (int32_t)col;
            if (dst_x < 0) {
                continue;
            }
            uint32_t src_col = tile_x ? ((col + s_phase_x) % s_w) : col;
            int32_t  src_x = sx + (int32_t)src_col;
            if (src_x < 0) {
                continue;
            }

            uint64_t s_loc = (uint64_t)(uint32_t)src_y * (uint64_t)s_span + (uint64_t)(uint32_t)src_x;
            uint64_t d_loc = (uint64_t)(uint32_t)dst_y * (uint64_t)d_span + (uint64_t)(uint32_t)dst_x;
            if (s_loc >= lim || d_loc >= lim) {
                continue;
            }

            uint8_t eff_alu = alu_m1;
            if (use_mask) {
                int32_t mask_x = mx + (int32_t)col;
                int32_t mask_y = my + (int32_t)row;
                uint32_t mbit = 0U;
                if (mask_x >= 0 && mask_y >= 0) {
                    uint64_t m_loc = (uint64_t)(uint32_t)mask_y * (uint64_t)m_span +
                                     (uint64_t)(uint32_t)mask_x;
                    if (m_loc < (uint64_t)FT_VRAM_PIXELS) {
                        mbit = ft_hle_read_plane_bit(card, (uint32_t)m_loc);
                    }
                }
                eff_alu = (mbit != 0U) ? alu_m1 : alu_m0;
            }

            uint32_t spix = ft_hle_read_pix(card, (uint32_t)s_loc, pix32);
            ft_hle_write_pix(card, (uint32_t)d_loc, spix, eff_alu, mask, pix32, additive);
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: INTERBOARD-MOVE (opcode 14 — 11 words, authentic P3 inter-board copy) */
static void ft_hle_interboard_move(FrameThrowerCard *card, uint32_t fp) {
    if (!ft_is_multiboard(card)) {
        return;
    }
    uint32_t s_addr    = ft_hle_spad_get(card, fp + 1U);
    uint32_t d_addr    = ft_hle_spad_get(card, fp + 2U);
    uint32_t width     = ft_hle_spad_get(card, fp + 3U);
    uint32_t height    = ft_hle_spad_get(card, fp + 4U);
    uint32_t s_span    = ft_hle_spad_get(card, fp + 5U);
    uint32_t d_span    = ft_hle_spad_get(card, fp + 6U);
    uint32_t s_inc     = ft_hle_spad_get(card, fp + 7U);
    uint32_t d_inc     = ft_hle_spad_get(card, fp + 8U);
    uint32_t src_board = ft_hle_spad_get(card, fp + 9U) & 3U;
    uint32_t mask      = ft_hle_spad_get(card, fp + 10U);

    if (width == 0U || height == 0U || s_span == 0U || d_span == 0U || mask == 0U) {
        return;
    }
    if (s_inc == 0U) {
        s_inc = 1U;
    }
    if (d_inc == 0U) {
        d_inc = 1U;
    }
    if (width > 4096U) {
        width = 4096U;
    }
    if (height > 4096U) {
        height = 4096U;
    }

    for (uint32_t row = 0U; row < height; row++) {
        uint64_t sr = (uint64_t)s_addr + (uint64_t)row * (uint64_t)s_span;
        uint64_t dr = (uint64_t)d_addr + (uint64_t)row * (uint64_t)d_span;
        for (uint32_t col = 0U; col < width; col++) {
            uint64_t sp = sr + (uint64_t)col * (uint64_t)s_inc;
            uint64_t dp = dr + (uint64_t)col * (uint64_t)d_inc;
            if (sp >= (uint64_t)FT_VRAM_PIXELS || dp >= (uint64_t)FT_VRAM_PIXELS) {
                continue;
            }
            uint32_t b     = (uint32_t)ft_hle_vram_read_comp(card, (uint32_t)sp, src_board);
            uint32_t bcast = b | (b << 8) | (b << 16) | (b << 24);
            uint32_t dval  = ft_hle_vram_read_pix32(card, (uint32_t)dp);
            ft_hle_vram_write_pix32(card, (uint32_t)dp, (dval & ~mask) | (bcast & mask));
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

static inline uint32_t ft_hle_read_font_word(const FrameThrowerCard *card,
                                             uint32_t s_origin, uint32_t s_span,
                                             uint32_t row, uint32_t col,
                                             bool four_board) {
    if (four_board && ft_is_multiboard(card)) {
        uint64_t p = (uint64_t)s_origin +
                     (uint64_t)row * (uint64_t)s_span * 4U +
                     (uint64_t)col * 4U;
        if (p + 3U >= (uint64_t)FT_VRAM_PIXELS) {
            return 0U;
        }
        uint32_t b0 = (uint32_t)ft_hle_vram_read_comp(card, (uint32_t)p + 0U, 3U);
        uint32_t b1 = (uint32_t)ft_hle_vram_read_comp(card, (uint32_t)p + 1U, 3U);
        uint32_t b2 = (uint32_t)ft_hle_vram_read_comp(card, (uint32_t)p + 2U, 3U);
        uint32_t b3 = (uint32_t)ft_hle_vram_read_comp(card, (uint32_t)p + 3U, 3U);
        return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    }
    uint64_t widx = (uint64_t)s_origin + (uint64_t)row * (uint64_t)s_span + (uint64_t)col;
    uint64_t lim  = ft_is_multiboard(card) ? (uint64_t)FT_VRAM_PIXELS
                                           : (uint64_t)FT_VRAM_PIXELS_1B_FOLDED;
    if (widx >= lim) {
        return 0U;
    }
    return ft_hle_vram_read_pix32(card, (uint32_t)widx);
}

/* HLE: BITBLT-CHAR / ADD-CHAR (opcodes 15, 16, 261, 262 — 8 words) */
static void ft_hle_bitblt_char(FrameThrowerCard *card, uint32_t fp,
                               bool four_board, bool additive) {
    uint32_t alu_word = ft_hle_spad_get(card, fp + 1U);
    uint32_t s_loc    = ft_hle_spad_get(card, fp + 2U);
    uint32_t d_loc    = ft_hle_spad_get(card, fp + 3U);
    uint32_t height   = ft_hle_spad_get(card, fp + 4U);
    uint32_t span     = ft_hle_spad_get(card, fp + 5U);
    uint32_t mask     = ft_hle_spad_get(card, fp + 6U);
    uint32_t color    = ft_hle_spad_get(card, fp + 7U);

    if (height == 0U || span == 0U) {
        return;
    }
    if (height > 1024U) {
        height = 1024U;
    }
    uint8_t  alu4  = (uint8_t)(alu_word & 0xFU);
    bool     pix32 = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                        : (uint64_t)FT_VRAM_PIXELS;
    uint32_t base  = (four_board && ft_is_multiboard(card)) ? (s_loc << 2) : s_loc;

    for (uint32_t row = 0U; row < height; row++) {
        uint32_t bits = ft_hle_read_font_word(card, base, 1U, 0U, row, four_board);
        if (bits == 0U) {
            continue;
        }
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)span;
        for (uint32_t col = 0U; bits != 0U; col++, bits >>= 1) {
            if ((bits & 1U) != 0U) {
                uint64_t dst_p = d_row + (uint64_t)col;
                if (dst_p < lim) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color, alu4, mask, pix32, additive);
                }
            }
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: BITBLT-STIPPLE / ADD-STIPPLE (opcodes 17, 18, 263, 264 — 16 words) */
static void ft_hle_bitblt_stipple(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t s_loc        = ft_hle_spad_get(card, fp + 1U);
    uint32_t d_loc        = ft_hle_spad_get(card, fp + 2U);
    int32_t  w_s          = (int32_t)ft_hle_spad_get(card, fp + 3U);
    int32_t  h_s          = (int32_t)ft_hle_spad_get(card, fp + 4U);
    uint32_t color_a      = ft_hle_spad_get(card, fp + 5U);
    uint32_t alu_word     = ft_hle_spad_get(card, fp + 6U);
    uint32_t stipple_mode = ft_hle_spad_get(card, fp + 7U); /* 13=EXPAND, 14=MASK, 15=INVERSE */
    uint32_t color_b      = ft_hle_spad_get(card, fp + 8U);
    uint32_t s_w          = ft_hle_spad_get(card, fp + 9U);
    uint32_t s_h          = ft_hle_spad_get(card, fp + 10U);
    uint32_t s_phase_x    = ft_hle_spad_get(card, fp + 11U);
    uint32_t s_phase_y    = ft_hle_spad_get(card, fp + 12U);
    uint32_t s_span       = ft_hle_spad_get(card, fp + 13U);
    uint32_t d_span       = ft_hle_spad_get(card, fp + 14U);
    uint32_t mask         = ft_hle_spad_get(card, fp + 15U);

    if (w_s <= 0 || h_s <= 0 || d_span == 0U || s_span == 0U) {
        return;
    }
    uint32_t w = (uint32_t)w_s;
    uint32_t h = (uint32_t)h_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }
    uint8_t  alu4  = (uint8_t)(alu_word & 0xFU);
    bool     pix32 = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                        : (uint64_t)FT_VRAM_PIXELS;
    bool     tile  = (s_w > 0U && s_h > 0U);

    for (uint32_t row = 0U; row < h; row++) {
        uint32_t sr = tile ? ((row + s_phase_y) % s_h) : row;
        uint64_t s_row = (uint64_t)s_loc + (uint64_t)sr * (uint64_t)s_span;
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)d_span;
        for (uint32_t col = 0U; col < w; col++) {
            uint64_t dst_p = d_row + (uint64_t)col;
            if (dst_p >= lim) {
                continue;
            }
            uint32_t sc = tile ? ((col + s_phase_x) % s_w) : col;
            uint64_t src_p = s_row + (uint64_t)sc;
            uint32_t bit = ft_hle_read_stipple_bit(card, src_p);
            if (stipple_mode == FT_ADDR_MODE_FILL_EXPAND) {
                uint32_t c = (bit != 0U) ? color_a : color_b;
                ft_hle_write_pix(card, (uint32_t)dst_p, c, alu4, mask, pix32, additive);
            } else if (stipple_mode == FT_ADDR_MODE_FILL_INVERSE) {
                if (bit == 0U) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color_a, alu4, mask, pix32, additive);
                }
            } else {
                if (bit != 0U) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color_a, alu4, mask, pix32, additive);
                }
            }
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* HLE: DRAW-STRING / ADD-STRING (opcodes 19, 20, 265, 266 — 12 words + PUSH-DATA-ARRAY) */
static void ft_hle_draw_string(FrameThrowerCard *card, uint32_t fp,
                               bool four_board, bool additive) {
    uint32_t alu_word    = ft_hle_spad_get(card, fp + 1U);
    uint32_t mask        = ft_hle_spad_get(card, fp + 2U);
    uint32_t color       = ft_hle_spad_get(card, fp + 3U);
    uint32_t s_origin    = ft_hle_spad_get(card, fp + 4U);
    uint32_t d_loc       = ft_hle_spad_get(card, fp + 5U);
    uint32_t s_span      = ft_hle_spad_get(card, fp + 6U);
    uint32_t d_span      = ft_hle_spad_get(card, fp + 7U);
    uint32_t top_kern    = ft_hle_spad_get(card, fp + 8U);
    uint32_t char_height = ft_hle_spad_get(card, fp + 9U);
    uint32_t n_chars     = ft_hle_spad_get(card, fp + 10U);
    uint32_t str_ptr     = ft_hle_spad_get(card, fp + 11U);

    if (n_chars == 0U || char_height == 0U || s_span == 0U || d_span == 0U) {
        return;
    }
    if (n_chars > 4096U) {
        n_chars = 4096U;
    }
    if (char_height > 256U) {
        char_height = 256U;
    }

    uint32_t s_base  = (four_board && ft_is_multiboard(card)) ? (s_origin << 2) : s_origin;
    uint32_t fmt     = ft_hle_read_font_word(card, s_base, s_span, 0U, 0U, four_board);
    uint32_t n_font  = ft_hle_read_font_word(card, s_base, s_span, 0U, 1U, four_board);
    uint32_t tbl_off = ft_hle_read_font_word(card, s_base, s_span, 0U, 2U, four_board);
    uint32_t row_len = ft_hle_read_font_word(card, s_base, s_span, 0U, 3U, four_board);
    if (fmt != 1U || row_len == 0U || row_len > 65536U) {
        return;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, false);
    int64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (int64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                       : (int64_t)FT_VRAM_PIXELS;
    int32_t cur_x = 0;

    for (uint32_t i = 0U; i < n_chars; i++) {
        uint32_t ch = ft_hle_spad_get(card, str_ptr + i) & 0xFFFFU;
        if (n_font > 0U && ch >= n_font) {
            continue;
        }
        uint32_t d_idx = tbl_off + ch;
        uint32_t desc  = ft_hle_read_font_word(card, s_base, s_span,
                                               d_idx / row_len, d_idx % row_len, four_board);
        if ((desc & 1U) == 0U) {
            continue;
        }
        uint32_t char_w   = (desc >> 1) & 0x3FU;
        uint32_t kern_raw = (desc >> 7) & 0x1FU;
        int32_t  kern     = (int32_t)(kern_raw & 0x0FU) - (int32_t)(kern_raw & 0x10U);
        uint32_t g_base   = ((desc >> 12) & UINT32_C(0x000FFFFF)) + top_kern;

        for (uint32_t y = 0U; y < char_height; y++) {
            uint32_t g_idx = g_base + y;
            uint32_t bits  = ft_hle_read_font_word(card, s_base, s_span,
                                                   g_idx / row_len, g_idx % row_len, four_board);
            if (bits == 0U) {
                continue;
            }
            int64_t row_dst = (int64_t)d_loc + (int64_t)y * (int64_t)d_span +
                              (int64_t)cur_x + (int64_t)kern;
            for (uint32_t col = 0U; bits != 0U; col++, bits >>= 1) {
                if ((bits & 1U) != 0U) {
                    int64_t dst_p = row_dst + (int64_t)col;
                    if (dst_p >= 0 && dst_p < lim) {
                        ft_hle_write_pix(card, (uint32_t)dst_p, color, alu4, mask, pix32, additive);
                    }
                }
            }
        }
        cur_x += (int32_t)char_w;
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

static void ft_hle_circle_span(FrameThrowerCard *card, int32_t x0, int32_t x1,
                               int32_t y, int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                               uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                               bool pix32, bool additive) {
    if (y < ct || y >= cb || y < 0) {
        return;
    }
    if (x0 < cl) {
        x0 = cl;
    }
    if (x1 >= cr) {
        x1 = cr - 1;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    for (int32_t x = x0; x <= x1; x++) {
        ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
    }
}

static void ft_hle_circle_pt(FrameThrowerCard *card, int32_t x, int32_t y,
                             int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                             uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                             bool pix32, bool additive) {
    if (x < cl || x >= cr || y < ct || y >= cb) {
        return;
    }
    ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
}

/* HLE: DRAW-CIRCLE / DRAW-CIRCLE-OUTLINE / ADD-CIRCLE* (opcodes 251..254, 275..278 — 12 words) */
static void ft_hle_draw_circle(FrameThrowerCard *card, uint32_t fp, bool filled,
                               bool force_folded, bool additive) {
    uint32_t alu_word = ft_hle_spad_get(card, fp + 1U);
    uint32_t mask     = ft_hle_spad_get(card, fp + 2U);
    uint32_t color    = ft_hle_spad_get(card, fp + 3U);
    int32_t  cx       = (int32_t)ft_hle_spad_get(card, fp + 4U);
    int32_t  cy       = (int32_t)ft_hle_spad_get(card, fp + 5U);
    int32_t  radius   = (int32_t)ft_hle_spad_get(card, fp + 6U);
    uint32_t span     = ft_hle_spad_get(card, fp + 7U);
    int32_t  cl       = (int32_t)ft_hle_spad_get(card, fp + 8U);
    int32_t  ct       = (int32_t)ft_hle_spad_get(card, fp + 9U);
    int32_t  cr       = (int32_t)ft_hle_spad_get(card, fp + 10U);
    int32_t  cb       = (int32_t)ft_hle_spad_get(card, fp + 11U);

    if (span == 0U || radius < 0 || cr <= cl || cb <= ct) {
        return;
    }
    if (radius > 4096) {
        radius = 4096;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    if (filled) {
        /* Exact Photon DRAW-CIRCLE-* / ADD-CIRCLE-* overlap-free midpoint band algorithm
         * (microload-74.ibin Rev-2 #x31BE..#x336D): every interior pixel touched once. */
        int32_t x      = radius;
        int32_t y      = 0;
        int32_t err    = 1;
        int32_t last_y = -1;
        while (y <= x) {
            if (err >= x) {
                if (last_y < 0) {
                    for (int32_t ry = cy - y; ry <= cy + y; ry++) {
                        ft_hle_circle_span(card, cx - x, cx + x, ry, cl, ct, cr, cb,
                                           span, color, alu4, mask, pix32, additive);
                    }
                } else {
                    for (int32_t ry = cy - y; ry < cy - last_y; ry++) {
                        ft_hle_circle_span(card, cx - x, cx + x, ry, cl, ct, cr, cb,
                                           span, color, alu4, mask, pix32, additive);
                    }
                    for (int32_t ry = cy + last_y + 1; ry <= cy + y; ry++) {
                        ft_hle_circle_span(card, cx - x, cx + x, ry, cl, ct, cr, cb,
                                           span, color, alu4, mask, pix32, additive);
                    }
                }
                last_y = y;
                if (x != y) {
                    ft_hle_circle_span(card, cx - y, cx + y, cy + x, cl, ct, cr, cb,
                                       span, color, alu4, mask, pix32, additive);
                    ft_hle_circle_span(card, cx - y, cx + y, cy - x, cl, ct, cr, cb,
                                       span, color, alu4, mask, pix32, additive);
                }
                err = err - 2 * x + 1;
                x--;
            }
            y++;
            err += 2 * y + 1;
        }
    } else if (radius == 0) {
        ft_hle_circle_pt(card, cx, cy, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
    } else {
        /* Exact Photon DRAW-CIRCLE-OUTLINE-* / ADD-CIRCLE-OUTLINE-* overlap-free midpoint
         * algorithm (microload-74.ibin Rev-2 #x3127..#x31AD): every outline pixel touched once. */
        int32_t x   = radius;
        int32_t y   = 0;
        int32_t err = 0;
        for (;;) {
            ft_hle_circle_pt(card, cx + x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx - x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx + y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx - y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            err += 2 * y + 1;
            y++;
            if (err >= x) {
                err = err - 2 * x + 1;
                x--;
            }
            if (y > x) {
                break;
            }
            ft_hle_circle_pt(card, cx + x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx - x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx + y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            ft_hle_circle_pt(card, cx - y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            if (y == x) {
                break;
            }
        }
    }
    card->vram_writes++;
    card->vram_dirty = true;
    card->dirty_seq++;
}

/* ========================================================================== *
 * 3. *MAIN-QUEUE* Drain Loop & Option 1B Unimplemented-Opcode Fault Contract *
 * ========================================================================== */

void ft_hle_drain_main_queue(FrameThrowerCard *card) {
    if (card == NULL || card->lle_active || !ft_asq_is_running(card)) {
        return;
    }

    uint32_t fp = ft_hle_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U);
    if (fp < FT_SPAD_MAIN_QUEUE || fp > FT_SPAD_MAIN_QUEUE_END) {
        fp = FT_SPAD_MAIN_QUEUE;
        ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
    }

    bool vblank_rising = card->vsync_wait_pending && !card->prev_vertical &&
                         ((card->boards[0].video_config & FT_VC_VERTICAL) != 0U);

    for (uint32_t step = 0U; step < FT_MAX_HLE_STEPS_PER_DRAIN; step++) {
        uint32_t op = ft_hle_spad_get(card, fp);

        switch (op) {
        case FT_OP_EXECUTE_WAIT:
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_EXECUTE_INDIRECT: {
            uint32_t target = ft_hle_spad_get(card, fp + 1U) & (FT_SPAD_WORDS - 1U);
            fp = target;
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_SYNC_INTR_INIT: {
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                card->boards[b].video_config &= ~FT_VC_SOFT_SPARE;
            }
            uint32_t bfp = ft_hle_spad_get(card, FT_SPAD_BIT_FRAME_POINTER);
            if (bfp == 0U && ft_hle_spad_get(card, FT_SPAD_BIT_QUEUE) != 0U) {
                ft_hle_spad_set_all(card, FT_SPAD_BIT_FRAME_POINTER, FT_SPAD_BIT_QUEUE);
            }
            fp = (fp + 2U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            card->dirty_seq++;
            break;
        }

        case FT_OP_INTERBOARD_TEST:
        case FT_OP_INTERBOARD_TEST_SLOW_SRC:
        case FT_OP_INTERBOARD_TEST_SLOW_DST:
            ft_hle_interboard_test(card, fp);
            fp = (fp + 2U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_WAIT_VSYNC_RISING:
            if (vblank_rising) {
                vblank_rising = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_WAIT_VSYNC_ON:
            if (vblank_rising || ((card->boards[0].video_config & FT_VC_VERTICAL) != 0U)) {
                vblank_rising = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_DRAW_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_RECTANGLE:
            ft_hle_draw_rect(card, fp, false, false);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_FOLDED:
            ft_hle_draw_rect(card, fp, true, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_UNFOLDED:
            ft_hle_draw_rect(card, fp, false, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_TRIANGLE: {
            uint32_t tri_words = (ft_hle_spad_get(card, fp + 15U) != 0U) ? 28U : 23U;
            ft_hle_draw_triangle(card, fp, false, false);
            fp = (fp + tri_words) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_ADD_TRIANGLE_FOLDED: {
            uint32_t tri_words = (ft_hle_spad_get(card, fp + 15U) != 0U) ? 28U : 23U;
            ft_hle_draw_triangle(card, fp, true, true);
            fp = (fp + tri_words) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_ADD_TRIANGLE_UNFOLDED: {
            uint32_t tri_words = (ft_hle_spad_get(card, fp + 15U) != 0U) ? 28U : 23U;
            ft_hle_draw_triangle(card, fp, false, true);
            fp = (fp + tri_words) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_BITBLT:
            ft_hle_bitblt(card, fp, false);
            fp = (fp + 18U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_BITBLT:
            ft_hle_bitblt(card, fp, true);
            fp = (fp + 15U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_INTERBOARD_MOVE:
            ft_hle_interboard_move(card, fp);
            fp = (fp + 11U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_CHAR:
            ft_hle_bitblt_char(card, fp, false, false);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_CHAR_4B:
            ft_hle_bitblt_char(card, fp, true, false);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CHAR:
            ft_hle_bitblt_char(card, fp, false, true);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CHAR_4B:
            ft_hle_bitblt_char(card, fp, true, true);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_STIPPLE:
        case FT_OP_BITBLT_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, false);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STIPPLE:
        case FT_OP_ADD_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, true);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_STRING:
            ft_hle_draw_string(card, fp, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_STRING_4B:
            ft_hle_draw_string(card, fp, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STRING:
            ft_hle_draw_string(card, fp, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STRING_4B:
            ft_hle_draw_string(card, fp, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, false, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, true, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, true, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, false, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        default:
            if (op != 0U) {
                /* Option 1B unimplemented-opcode fault contract (rate-limited per (op, fp)) */
                bool emit_diag = (card->hle_unimpl_count == 0U) ||
                                 (op != card->hle_last_unimpl_op) ||
                                 (fp != card->hle_last_unimpl_fp);
                card->hle_unimpl_count++;
                card->hle_last_unimpl_op = op;
                card->hle_last_unimpl_fp = fp;

                ft_hle_spad_set_all(card, FT_SPAD_ERROR_FLAG, op);
                ft_hle_spad_set_all(card, FT_SPAD_ERROR_PC, fp);

                if (emit_diag) {
                    fprintf(stderr,
                            "FrameThrower HLE: unimplemented *MAIN-QUEUE* opcode %u at fp=0x%04X "
                            "(board 0); run with --framethrower-mode lle to execute in 56-bit ASQ LLE\n",
                            op, fp);
                }
            }
            ft_hle_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;
        }
    }
}
