/*
 * SPDX-License-Identifier: MIT
 *
 * ft_scanout.c — 4-board planar BIT VIDEO-BLOCK & CCU console scanout
 */

#include "ft_vme_internal.h"

/* ========================================================================== *
 * 10. 4-Board Planar BIT VIDEO-BLOCK & CCU Console Scanout (ARGB8888)        *
 * ========================================================================== */

static inline uint32_t ft_dac_pack_argb(uint32_t dac_word) {
    uint32_t r = dac_word & 0xFFU;
    uint32_t g = (dac_word >> 8) & 0xFFU;
    uint32_t b = (dac_word >> 16) & 0xFFU;
    return UINT32_C(0xFF000000) | (r << 16) | (g << 8) | b;
}

typedef struct FtScanLut4b {
    uint32_t lut_r[256];
    uint32_t lut_g[256];
    uint32_t lut_b[256];
    uint32_t ovl_argb[4];
    uint32_t ovl_mode;
    uint8_t  ovl_mask;
    bool     alt_rep;
    bool     linear_rgb;
} FtScanLut4b;

static void ft_build_lut8(const PhotonBoard *pb0, uint32_t vdp2, uint32_t lut8[256]) {
    uint8_t         rmask    = (uint8_t)(pb0->ramdac_ctrl[4] & 0xFFU);
    uint32_t        cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    const uint32_t *dac_src  = ((vdp2 & FT_VDP2_ALT_MAP) != 0U)
                                   ? pb0->ramdac_alt
                                   : (pb0->ramdac_primary + cmap_seg);
    for (uint32_t i = 0U; i < 256U; i++) {
        lut8[i] = ft_dac_pack_argb(dac_src[i & rmask]);
    }
}

static void ft_build_lut4b(const PhotonBoard *pb_r, const PhotonBoard *pb_g,
                           const PhotonBoard *pb_b, uint32_t vdp2, FtScanLut4b *out) {
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    bool     alt_map  = ((vdp2 & FT_VDP2_ALT_MAP) != 0U);
    uint8_t  rmask_r  = (uint8_t)(pb_r->ramdac_ctrl[4] & 0xFFU);
    uint8_t  rmask_g  = (uint8_t)((pb_g->ramdac_ctrl[4] >> 8) & 0xFFU);
    uint8_t  rmask_b  = (uint8_t)((pb_b->ramdac_ctrl[4] >> 16) & 0xFFU);
    const uint32_t *dac_r = alt_map ? pb_r->ramdac_alt : (pb_r->ramdac_primary + cmap_seg);
    const uint32_t *dac_g = alt_map ? pb_g->ramdac_alt : (pb_g->ramdac_primary + cmap_seg);
    const uint32_t *dac_b = alt_map ? pb_b->ramdac_alt : (pb_b->ramdac_primary + cmap_seg);

    bool linear = (rmask_r == 0xFFU && rmask_g == 0xFFU && rmask_b == 0xFFU);
    for (uint32_t i = 0U; i < 256U; i++) {
        uint32_t rv = dac_r[i & rmask_r] & 0xFFU;
        uint32_t gv = (dac_g[i & rmask_g] >> 8) & 0xFFU;
        uint32_t bv = (dac_b[i & rmask_b] >> 16) & 0xFFU;
        out->lut_r[i] = UINT32_C(0xFF000000) | (rv << 16);
        out->lut_g[i] = gv << 8;
        out->lut_b[i] = bv;
        if (linear && (rv != i || gv != i || bv != i)) {
            linear = false;
        }
    }

    out->ovl_mode   = (vdp2 & FT_VDP2_OVERLAY_MASK) >> FT_VDP2_OVERLAY_SHIFT;
    out->ovl_mask   = (uint8_t)(pb_r->ramdac_ctrl[8] & 0x1FU);
    out->alt_rep    = ((vdp2 & FT_VDP2_ALT_REPLACEMENT) != 0U);
    out->linear_rgb = linear;
    for (uint32_t ov = 0U; ov < 4U; ov++) {
        uint32_t rr = pb_r->ramdac_ovl[ov] & 0xFFU;
        uint32_t gg = (pb_g->ramdac_ovl[ov] >> 8) & 0xFFU;
        uint32_t bb = (pb_b->ramdac_ovl[ov] >> 16) & 0xFFU;
        out->ovl_argb[ov] = UINT32_C(0xFF000000) | (rr << 16) | (gg << 8) | bb;
    }
}

static inline uint32_t ft_shade_pixel_4b(const PhotonBoard *pb_r,
                                         const PhotonBoard *pb_g,
                                         const PhotonBoard *pb_b,
                                         uint32_t px, uint32_t vdp2, uint32_t vdp3) {
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    uint32_t ovl_mode = (vdp2 & FT_VDP2_OVERLAY_MASK) >> FT_VDP2_OVERLAY_SHIFT;
    bool     alt_map  = ((vdp2 & FT_VDP2_ALT_MAP) != 0U);
    bool     alt_rep  = ((vdp2 & FT_VDP2_ALT_REPLACEMENT) != 0U);

    uint8_t rmask_r  = (uint8_t)(pb_r->ramdac_ctrl[4] & 0xFFU);
    uint8_t rmask_g  = (uint8_t)((pb_g->ramdac_ctrl[4] >> 8) & 0xFFU);
    uint8_t rmask_b  = (uint8_t)((pb_b->ramdac_ctrl[4] >> 16) & 0xFFU);
    uint8_t ovl_mask = (uint8_t)(pb_r->ramdac_ctrl[8] & 0x1FU);

    uint8_t r_idx = (uint8_t)(px & rmask_r);
    uint8_t g_idx = (uint8_t)((px >> 8) & rmask_g);
    uint8_t b_idx = (uint8_t)((px >> 16) & rmask_b);
    uint8_t alpha = (uint8_t)((px >> 24) & 0xFFU);

    uint32_t rr, gg, bb;
    if (alt_map) {
        rr = pb_r->ramdac_alt[r_idx] & 0xFFU;
        gg = (pb_g->ramdac_alt[g_idx] >> 8) & 0xFFU;
        bb = (pb_b->ramdac_alt[b_idx] >> 16) & 0xFFU;
    } else {
        rr = pb_r->ramdac_primary[cmap_seg + r_idx] & 0xFFU;
        gg = (pb_g->ramdac_primary[cmap_seg + g_idx] >> 8) & 0xFFU;
        bb = (pb_b->ramdac_primary[cmap_seg + b_idx] >> 16) & 0xFFU;
    }

    if (ovl_mode == 1U || ovl_mode == 2U) {
        uint8_t ov = (ovl_mode == 1U) ? (uint8_t)((alpha >> 6) & 0x03U)
                                      : (uint8_t)((alpha >> 4) & 0x03U);
        ov &= ovl_mask;
        if (ov != 0U) {
            rr = pb_r->ramdac_ovl[ov] & 0xFFU;
            gg = (pb_g->ramdac_ovl[ov] >> 8) & 0xFFU;
            bb = (pb_b->ramdac_ovl[ov] >> 16) & 0xFFU;
        }
    } else if (ovl_mode == 3U || alt_rep) {
        bool cond = ((vdp3 & FT_VDP3_REPLACE_NONZERO) != 0U) ? (alpha != 0U) : (alpha == 0U);
        if (cond) {
            if ((vdp3 & FT_VDP3_OVL_RED) != 0U) {
                rr = (alt_rep ? pb_r->ramdac_alt[alpha]
                              : pb_r->ramdac_primary[cmap_seg + alpha]) & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_GREEN) != 0U) {
                gg = ((alt_rep ? pb_g->ramdac_alt[alpha]
                               : pb_g->ramdac_primary[cmap_seg + alpha]) >> 8) & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_BLUE) != 0U) {
                bb = ((alt_rep ? pb_b->ramdac_alt[alpha]
                               : pb_b->ramdac_primary[cmap_seg + alpha]) >> 16) & 0xFFU;
            }
        }
    }

    return UINT32_C(0xFF000000) | (rr << 16) | (gg << 8) | bb;
}

static inline void ft_scan_decode_board_word(const PhotonBoard *pb, uint32_t word_idx,
                                             uint8_t out_px[32]) {
    const uint8_t *wp = pb->vram + (size_t)((word_idx & UINT32_C(0x0003FFFF)) << 5);
    if (pb->vram_is_planar) {
        ft_dp_planar_to_chunky_word((const uint32_t *)(const void *)wp, out_px, pb->has_avx2);
    } else {
        memcpy(out_px, wp, 32U);
    }
}

static void ft_render_row_8b(const PhotonBoard *pb0, const uint32_t lut8[256],
                             uint32_t row_px, uint32_t pan_x, uint32_t x_zoom,
                             uint32_t w, uint32_t *dst_row) {
    const uint8_t *vr = pb0->vram;
    if (x_zoom == 1U &&
        ft_dp_scan_row_8b_fast(vr, pb0->vram_is_planar, lut8,
                               row_px, pan_x, w, dst_row, pb0->has_avx2)) {
        return;
    }
    if (!pb0->vram_is_planar) {
        if (x_zoom == 1U) {
            uint32_t start = (row_px + pan_x) & (FT_BOARD_VRAM_BYTES - 1U);
            if (start + w <= FT_BOARD_VRAM_BYTES) {
                const uint8_t *src = vr + start;
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = lut8[src[x]];
                }
            } else {
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = lut8[vr[(start + x) & (FT_BOARD_VRAM_BYTES - 1U)]];
                }
            }
            return;
        }
        uint32_t sx = pan_x;
        uint32_t zc = 0U;
        for (uint32_t x = 0U; x < w; x++) {
            dst_row[x] = lut8[vr[(row_px + sx) & (FT_BOARD_VRAM_BYTES - 1U)]];
            if (++zc == x_zoom) {
                zc = 0U;
                sx++;
            }
        }
        return;
    }

    /* Native planar VRAM scanout: transpose 32-pixel words on the fly with AVX2/SWAR */
    bool has_avx2 = pb0->has_avx2;
    if (x_zoom == 1U) {
        uint32_t pos = (row_px + pan_x) & (FT_BOARD_VRAM_BYTES - 1U);
        uint32_t x   = 0U;
        while (x < w) {
            uint32_t word_idx = pos >> 5;
            uint32_t sub      = pos & 31U;
            uint32_t take     = 32U - sub;
            if (take > w - x) {
                take = w - x;
            }
            uint8_t px32[32];
            ft_dp_planar_to_chunky_word(
                (const uint32_t *)(const void *)(vr + (size_t)(word_idx << 5)),
                px32, has_avx2);
            uint32_t *out = dst_row + x;
            const uint8_t *in = px32 + sub;
            for (uint32_t i = 0U; i < take; i++) {
                out[i] = lut8[in[i]];
            }
            x += take;
            pos = (pos + take) & (FT_BOARD_VRAM_BYTES - 1U);
        }
        return;
    }

    uint32_t sx       = pan_x;
    uint32_t zc       = 0U;
    uint32_t cached_w = UINT32_C(0xFFFFFFFF);
    uint8_t  px32[32];
    for (uint32_t x = 0U; x < w; x++) {
        uint32_t idx = (row_px + sx) & (FT_BOARD_VRAM_BYTES - 1U);
        uint32_t wi  = idx >> 5;
        if (wi != cached_w) {
            cached_w = wi;
            ft_dp_planar_to_chunky_word(
                (const uint32_t *)(const void *)(vr + (size_t)(wi << 5)),
                px32, has_avx2);
        }
        dst_row[x] = lut8[px32[idx & 31U]];
        if (++zc == x_zoom) {
            zc = 0U;
            sx++;
        }
    }
}

static void ft_render_row_4b(const PhotonBoard *pb_r, const PhotonBoard *pb_g,
                             const PhotonBoard *pb_b, const PhotonBoard *pb_a,
                             const FtScanLut4b *lut, uint32_t vdp2, uint32_t vdp3,
                             uint32_t row_px, uint32_t pan_x, uint32_t x_zoom,
                             uint32_t w, uint32_t *dst_row) {
    const uint8_t *vr = pb_r->vram;
    const uint8_t *vg = pb_g->vram;
    const uint8_t *vb = pb_b->vram;
    const uint8_t *va = pb_a->vram;
    const uint32_t *lut_r = lut->lut_r;
    const uint32_t *lut_g = lut->lut_g;
    const uint32_t *lut_b = lut->lut_b;
    if (x_zoom == 1U && !lut->alt_rep && lut->ovl_mode <= 2U &&
        ft_dp_scan_row_4b_fast(vr, vg, vb, va,
                               pb_r->vram_is_planar, pb_g->vram_is_planar,
                               pb_b->vram_is_planar, pb_a->vram_is_planar,
                               lut_r, lut_g, lut_b, lut->linear_rgb,
                               lut->ovl_mode, lut->ovl_mask, lut->ovl_argb,
                               row_px, pan_x, w, dst_row, pb_r->has_avx2)) {
        return;
    }
    bool any_planar = pb_r->vram_is_planar || pb_g->vram_is_planar ||
                      pb_b->vram_is_planar || pb_a->vram_is_planar;

    if (any_planar) {
        if (x_zoom == 1U) {
            uint32_t pos = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
            uint32_t x   = 0U;
            while (x < w) {
                uint32_t wi   = pos >> 5;
                uint32_t sub  = pos & 31U;
                uint32_t take = 32U - sub;
                if (take > w - x) {
                    take = w - x;
                }
                uint8_t r32[32], g32[32], b32[32], a32[32];
                ft_scan_decode_board_word(pb_r, wi, r32);
                ft_scan_decode_board_word(pb_g, wi, g32);
                ft_scan_decode_board_word(pb_b, wi, b32);
                uint32_t *out = dst_row + x;

                if (lut->ovl_mode == 0U && !lut->alt_rep) {
                    if (lut->linear_rgb) {
                        for (uint32_t i = 0U; i < take; i++) {
                            uint32_t s = sub + i;
                            out[i] = UINT32_C(0xFF000000) |
                                     ((uint32_t)r32[s] << 16) |
                                     ((uint32_t)g32[s] << 8) |
                                     (uint32_t)b32[s];
                        }
                    } else {
                        for (uint32_t i = 0U; i < take; i++) {
                            uint32_t s = sub + i;
                            out[i] = lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]];
                        }
                    }
                } else if (lut->ovl_mode == 1U || lut->ovl_mode == 2U) {
                    uint32_t ovl_shift = (lut->ovl_mode == 1U) ? 6U : 4U;
                    uint32_t ovl_mask  = (uint32_t)lut->ovl_mask;
                    ft_scan_decode_board_word(pb_a, wi, a32);
                    for (uint32_t i = 0U; i < take; i++) {
                        uint32_t s  = sub + i;
                        uint32_t ov = (((uint32_t)a32[s] >> ovl_shift) & 0x03U) & ovl_mask;
                        out[i] = (ov != 0U)
                                     ? lut->ovl_argb[ov]
                                     : (lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]]);
                    }
                } else {
                    ft_scan_decode_board_word(pb_a, wi, a32);
                    for (uint32_t i = 0U; i < take; i++) {
                        uint32_t s  = sub + i;
                        uint32_t px = (uint32_t)r32[s] | ((uint32_t)g32[s] << 8) |
                                      ((uint32_t)b32[s] << 16) | ((uint32_t)a32[s] << 24);
                        out[i] = ft_shade_pixel_4b(pb_r, pb_g, pb_b, px, vdp2, vdp3);
                    }
                }
                x += take;
                pos = (pos + take) & (FT_VRAM_PIXELS - 1U);
            }
            return;
        }

        uint32_t sx       = pan_x;
        uint32_t zc       = 0U;
        uint32_t cached_w = UINT32_C(0xFFFFFFFF);
        uint8_t  r32[32], g32[32], b32[32], a32[32];
        bool     need_a   = !(lut->ovl_mode == 0U && !lut->alt_rep);
        uint32_t ovl_shift = (lut->ovl_mode == 1U) ? 6U : 4U;
        uint32_t ovl_mask  = (uint32_t)lut->ovl_mask;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t idx = (row_px + sx) & (FT_VRAM_PIXELS - 1U);
            uint32_t wi  = idx >> 5;
            if (wi != cached_w) {
                cached_w = wi;
                ft_scan_decode_board_word(pb_r, wi, r32);
                ft_scan_decode_board_word(pb_g, wi, g32);
                ft_scan_decode_board_word(pb_b, wi, b32);
                if (need_a) {
                    ft_scan_decode_board_word(pb_a, wi, a32);
                }
            }
            uint32_t s = idx & 31U;
            if (!need_a) {
                dst_row[x] = lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]];
            } else if (lut->ovl_mode == 1U || lut->ovl_mode == 2U) {
                uint32_t ov = (((uint32_t)a32[s] >> ovl_shift) & 0x03U) & ovl_mask;
                dst_row[x] = (ov != 0U)
                                 ? lut->ovl_argb[ov]
                                 : (lut_r[r32[s]] | lut_g[g32[s]] | lut_b[b32[s]]);
            } else {
                uint32_t px = (uint32_t)r32[s] | ((uint32_t)g32[s] << 8) |
                              ((uint32_t)b32[s] << 16) | ((uint32_t)a32[s] << 24);
                dst_row[x] = ft_shade_pixel_4b(pb_r, pb_g, pb_b, px, vdp2, vdp3);
            }
            if (++zc == x_zoom) {
                zc = 0U;
                sx++;
            }
        }
        return;
    }

    if (lut->ovl_mode == 0U && !lut->alt_rep) {
        if (x_zoom == 1U) {
            uint32_t start = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
            if (start + w <= FT_VRAM_PIXELS) {
                const uint8_t *r_row = vr + start;
                const uint8_t *g_row = vg + start;
                const uint8_t *b_row = vb + start;
                if (lut->linear_rgb) {
                    for (uint32_t x = 0U; x < w; x++) {
                        dst_row[x] = UINT32_C(0xFF000000) |
                                     ((uint32_t)r_row[x] << 16) |
                                     ((uint32_t)g_row[x] << 8) |
                                     (uint32_t)b_row[x];
                    }
                } else {
                    for (uint32_t x = 0U; x < w; x++) {
                        dst_row[x] = lut_r[r_row[x]] | lut_g[g_row[x]] | lut_b[b_row[x]];
                    }
                }
            } else {
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t idx = (start + x) & (FT_VRAM_PIXELS - 1U);
                    dst_row[x] = lut_r[vr[idx]] | lut_g[vg[idx]] | lut_b[vb[idx]];
                }
            }
            return;
        }
        uint32_t sx = pan_x;
        uint32_t zc = 0U;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t idx = (row_px + sx) & (FT_VRAM_PIXELS - 1U);
            dst_row[x] = lut_r[vr[idx]] | lut_g[vg[idx]] | lut_b[vb[idx]];
            if (++zc == x_zoom) {
                zc = 0U;
                sx++;
            }
        }
        return;
    }

    if (lut->ovl_mode == 1U || lut->ovl_mode == 2U) {
        uint32_t ovl_shift = (lut->ovl_mode == 1U) ? 6U : 4U;
        uint32_t ovl_mask  = (uint32_t)lut->ovl_mask;
        if (x_zoom == 1U) {
            uint32_t start = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
            if (start + w <= FT_VRAM_PIXELS) {
                const uint8_t *r_row = vr + start;
                const uint8_t *g_row = vg + start;
                const uint8_t *b_row = vb + start;
                const uint8_t *a_row = va + start;
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t ov = (((uint32_t)a_row[x] >> ovl_shift) & 0x03U) & ovl_mask;
                    dst_row[x] = (ov != 0U)
                                     ? lut->ovl_argb[ov]
                                     : (lut_r[r_row[x]] | lut_g[g_row[x]] | lut_b[b_row[x]]);
                }
                return;
            }
        }
        uint32_t sx = pan_x;
        uint32_t zc = 0U;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t idx = (row_px + sx) & (FT_VRAM_PIXELS - 1U);
            uint32_t ov  = (((uint32_t)va[idx] >> ovl_shift) & 0x03U) & ovl_mask;
            dst_row[x] = (ov != 0U)
                             ? lut->ovl_argb[ov]
                             : (lut_r[vr[idx]] | lut_g[vg[idx]] | lut_b[vb[idx]]);
            if (++zc == x_zoom) {
                zc = 0U;
                sx++;
            }
        }
        return;
    }

    /* Overlay compare (ovl_mode == 3) or alternate replacement */
    if (x_zoom == 1U) {
        uint32_t start = (row_px + pan_x) & (FT_VRAM_PIXELS - 1U);
        if (start + w <= FT_VRAM_PIXELS) {
            const uint8_t *r_row = vr + start;
            const uint8_t *g_row = vg + start;
            const uint8_t *b_row = vb + start;
            const uint8_t *a_row = va + start;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t px = (uint32_t)r_row[x] | ((uint32_t)g_row[x] << 8) |
                              ((uint32_t)b_row[x] << 16) | ((uint32_t)a_row[x] << 24);
                dst_row[x] = ft_shade_pixel_4b(pb_r, pb_g, pb_b, px, vdp2, vdp3);
            }
            return;
        }
    }
    uint32_t sx = pan_x;
    uint32_t zc = 0U;
    for (uint32_t x = 0U; x < w; x++) {
        uint32_t idx = (row_px + sx) & (FT_VRAM_PIXELS - 1U);
        uint32_t px  = (uint32_t)vr[idx] | ((uint32_t)vg[idx] << 8) |
                       ((uint32_t)vb[idx] << 16) | ((uint32_t)va[idx] << 24);
        dst_row[x] = ft_shade_pixel_4b(pb_r, pb_g, pb_b, px, vdp2, vdp3);
        if (++zc == x_zoom) {
            zc = 0U;
            sx++;
        }
    }
}

static void ft_render_row_1b_folded(const FrameThrowerCard *card,
                                    const PhotonBoard *pb_r, const PhotonBoard *pb_g,
                                    const PhotonBoard *pb_b, const FtScanLut4b *lut,
                                    uint32_t vdp2, uint32_t vdp3,
                                    uint32_t row_px, uint32_t pan_x, uint32_t x_zoom,
                                    uint32_t w, uint32_t *dst_row) {
    const PhotonBoard *pb0 = &card->boards[0];
    if (x_zoom == 1U && lut->ovl_mode == 0U && !lut->alt_rep) {
        if (ft_dp_scan_row_1b_folded_fast(pb0->vram, pb0->vram_is_planar,
                                          lut->lut_r, lut->lut_g, lut->lut_b,
                                          lut->linear_rgb, row_px, pan_x, w, dst_row,
                                          pb0->has_avx2)) {
            return;
        }
        if (!pb0->vram_is_planar) {
            const uint8_t *v0 = pb0->vram;
            uint32_t start = (row_px + pan_x) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
            if (start + w <= FT_VRAM_PIXELS_1B_FOLDED) {
                const uint8_t *p = v0 + (size_t)start * 4U;
                for (uint32_t x = 0U; x < w; x++, p += 4U) {
                    dst_row[x] = lut->lut_r[p[0]] | lut->lut_g[p[1]] | lut->lut_b[p[2]];
                }
                return;
            }
            for (uint32_t x = 0U; x < w; x++) {
                const uint8_t *p = v0 + (size_t)((start + x) & (FT_VRAM_PIXELS_1B_FOLDED - 1U)) * 4U;
                dst_row[x] = lut->lut_r[p[0]] | lut->lut_g[p[1]] | lut->lut_b[p[2]];
            }
            return;
        }
        /* Native planar 1B folded scanout: 8 logical 32bpp pixels per 32B display word */
        uint32_t pos = (row_px + pan_x) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
        uint32_t x   = 0U;
        while (x < w) {
            uint32_t wi   = pos >> 3; /* 8 folded pixels per 32-byte display word */
            uint32_t sub  = pos & 7U;
            uint32_t take = 8U - sub;
            if (take > w - x) {
                take = w - x;
            }
            uint8_t px32[32];
            ft_scan_decode_board_word(pb0, wi, px32);
            const uint8_t *p = px32 + (sub * 4U);
            for (uint32_t i = 0U; i < take; i++, p += 4U) {
                dst_row[x + i] = lut->lut_r[p[0]] | lut->lut_g[p[1]] | lut->lut_b[p[2]];
            }
            x += take;
            pos = (pos + take) & (FT_VRAM_PIXELS_1B_FOLDED - 1U);
        }
        return;
    }
    uint32_t sx = pan_x;
    uint32_t zc = 0U;
    for (uint32_t x = 0U; x < w; x++) {
        uint32_t px = ft_vram_read_pix32(card, row_px + sx);
        dst_row[x] = ft_shade_pixel_4b(pb_r, pb_g, pb_b, px, vdp2, vdp3);
        if (++zc == x_zoom) {
            zc = 0U;
            sx++;
        }
    }
}

static bool ft_has_valid_bit(const FrameThrowerCard *card, uint32_t *out_bp) {
    uint32_t bp = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER) & (FT_SPAD_WORDS - 1U);
    if (bp == 0U || bp + 10U > FT_SPAD_WORDS) {
        return false;
    }
    uint32_t nlines = ft_spad_get(card, bp + 8U);
    uint32_t next   = ft_spad_get(card, bp + 9U) & (FT_SPAD_WORDS - 1U);
    if (nlines == 0U || nlines > 4096U || next < FT_SPAD_BIT_QUEUE || next >= FT_SPAD_VERTICAL_QUEUE) {
        return false;
    }
    if (out_bp != NULL) {
        *out_bp = bp;
    }
    return true;
}

static bool ft_is_ccu_1bit_mode(const FrameThrowerCard *card) {
    const PhotonBoard *pb0 = &card->boards[0];
    uint32_t m0 = pb0->display_mem_mode[0];
    bool plane_mode0 = ((m0 & FT_DMM_MODE_ENABLE_BIT) != 0U) &&
                       ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) == 0U) &&
                       ((m0 & FT_DMM_ADDR_MODE_MASK) == FT_ADDR_MODE_PLANE);
    bool mask_1bit = ((pb0->ramdac_ctrl[4] & 0xFFU) == 0x01U);
    return (plane_mode0 && mask_1bit);
}

uint32_t ft_active_bpp(const FrameThrowerCard *card) {
    if (ft_is_ccu_1bit_mode(card)) {
        return 1U;
    }
    if (ft_is_multiboard(card)) {
        return 32U;
    }
    return ft_board_is_folded(card, &card->boards[0], 0U) ? 32U : 8U;
}

typedef struct FtBitBlockDesc {
    uint32_t vid_addr;
    uint32_t vid_inc;
    uint32_t line_len;
    int32_t  lstart;
    uint32_t pan_x;
    uint32_t x_zoom;
    uint32_t y_zoom;
    uint32_t vdp2;
    uint32_t vdp3;
    uint32_t nlines;
    bool     folded;
    bool     is_black;
} FtBitBlockDesc;

typedef struct FtBitChain {
    FtBitBlockDesc blocks[64];
    uint32_t       count;
    bool           interlaced;
    uint32_t       even_start;
    uint32_t       odd_start;
    uint32_t       field_count;
    uint32_t       frame_width;
    uint32_t       frame_height;
} FtBitChain;

static void ft_parse_bit_chain(const FrameThrowerCard *card, uint32_t start_bp,
                               FtBitChain *out) {
    memset(out, 0, sizeof(*out));
    bool ccu_1bit = ft_is_ccu_1bit_mode(card);
    bool mb       = ft_is_multiboard(card);

    uint32_t addrs[64];
    uint32_t bp = start_bp;
    for (uint32_t blk = 0U; blk < 64U; blk++) {
        if (bp + 10U > FT_SPAD_WORDS) {
            break;
        }
        FtBitBlockDesc *d = &out->blocks[out->count];
        addrs[out->count] = bp;
        d->vid_addr = ft_spad_get(card, bp + 0U);
        d->vid_inc  = ft_spad_get(card, bp + 1U);
        d->line_len = ft_spad_get(card, bp + 2U);
        d->lstart   = (int32_t)ft_spad_get(card, bp + 3U);
        d->pan_x    = ft_spad_get(card, bp + 4U) & 0x1FU;
        d->x_zoom   = (ft_spad_get(card, bp + 5U) & 0xFFU) + 1U;
        /* BIT word 6 stores y_zoom in half-lines: Photon sync microcode decrements
         * r22 by 2 per scanline (`addic.gt r22, r22, -2`), advancing VRAM when <= 0
         * (so w6=1 interlaced and w6=2 progressive are both 1x, regardless of pixel clock). */
        uint32_t yz = ft_spad_get(card, bp + 6U);
        d->y_zoom   = (yz == 0U) ? 2U : yz;
        uint32_t mm = ft_spad_get(card, bp + 7U);
        d->vdp2     = mm & 0xFFU;
        d->vdp3     = (mm >> 8) & 0x0FU;
        d->folded   = (!mb) && ((d->vdp2 & FT_VDP2_FOLDED_MODE) != 0U) && !ccu_1bit;
        d->is_black = (d->lstart < 0);
        d->nlines   = ft_spad_get(card, bp + 8U);
        uint32_t next_bp = ft_spad_get(card, bp + 9U) & (FT_SPAD_WORDS - 1U);

        out->count++;
        if (next_bp < FT_SPAD_BIT_QUEUE) {
            break;
        }
        /* Detect cycle closure (including rho-shaped transition chains such as
         * 0x1000 -> 0x100A -> 0x100A): strip any transient non-cycle prefix so only
         * the steady-state display frame cycle is scanned out. */
        bool found_loop = false;
        for (uint32_t prev = 0U; prev < out->count; prev++) {
            if (addrs[prev] == next_bp) {
                if (prev > 0U) {
                    uint32_t keep = out->count - prev;
                    memmove(&out->blocks[0], &out->blocks[prev],
                            (size_t)keep * sizeof(out->blocks[0]));
                    out->count = keep;
                }
                found_loop = true;
                break;
            }
        }
        if (found_loop) {
            break;
        }
        bp = next_bp;
    }

    /* Detect symmetric 2-field interlaced BIT chains (e.g. eureka-1920-by-1152-sync,
     * 240m-1920-1035-sync, 1280-by-1024-interlaced-sync, NTSC/PAL interlaced):
     *   - Even block count N >= 2 (half = N / 2)
     *   - Paired blocks match on black/inc/len/zoom/vdp, |nlines_a - nlines_b| <= 4
     *   - Every non-black pair has even vid_inc >= 2 and |addr_a - addr_b| == vid_inc / 2
     *     with consistent even/odd field ordering (smaller addr = even scanlines 0,2,4,...). */
    if (out->count >= 2U && (out->count & 1U) == 0U) {
        uint32_t half         = out->count >> 1;
        bool     ok           = true;
        bool     any_nonblack = false;
        bool     first_even   = false;
        for (uint32_t i = 0U; i < half; i++) {
            const FtBitBlockDesc *a = &out->blocks[i];
            const FtBitBlockDesc *b = &out->blocks[i + half];
            if (a->is_black != b->is_black ||
                a->vid_inc  != b->vid_inc  ||
                a->line_len != b->line_len ||
                a->x_zoom   != b->x_zoom   ||
                a->y_zoom   != b->y_zoom   ||
                a->vdp2     != b->vdp2     ||
                a->vdp3     != b->vdp3     ||
                a->folded   != b->folded) {
                ok = false;
                break;
            }
            uint32_t ldiff = (a->nlines >= b->nlines) ? (a->nlines - b->nlines)
                                                      : (b->nlines - a->nlines);
            if (ldiff > 4U) {
                ok = false;
                break;
            }
            if (!a->is_black) {
                if (a->vid_inc < 2U || (a->vid_inc & 1U) != 0U) {
                    ok = false;
                    break;
                }
                uint32_t aa   = a->vid_addr & UINT32_C(0x0003FFFF);
                uint32_t ab   = b->vid_addr & UINT32_C(0x0003FFFF);
                uint32_t step = a->vid_inc >> 1;
                bool     a_lt = false;
                if (ab == aa + step) {
                    a_lt = true;
                } else if (aa == ab + step) {
                    a_lt = false;
                } else {
                    ok = false;
                    break;
                }
                if (!any_nonblack) {
                    any_nonblack = true;
                    first_even   = a_lt;
                } else if (first_even != a_lt) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok && any_nonblack) {
            out->interlaced  = true;
            out->field_count = half;
            out->even_start  = first_even ? 0U : half;
            out->odd_start   = first_even ? half : 0U;
        }
    }

    /* Derive visible frame dimensions from BIT line_length (local §6.11: (LL+2) groups,
     * 4 px/group folded or 16 px/group unfolded) and total frame lines. */
    uint32_t max_w   = 0U;
    uint32_t total_h = 0U;
    for (uint32_t i = 0U; i < out->count; i++) {
        FtBitBlockDesc *d = &out->blocks[i];
        total_h += d->nlines;
        if (!d->is_black) {
            uint32_t ll = d->line_len & 0x3FFU;
            if (ll < 0x300U) {
                uint32_t grp_px    = d->folded ? 4U : 16U;
                uint32_t grp_shift = d->folded ? 3U : 5U;
                uint32_t mem_w     = (ll + 2U) * grp_px;
                uint32_t row_words = out->interlaced ? (d->vid_inc >> 1) : d->vid_inc;
                uint32_t row_px    = row_words << grp_shift;
                /* Low-frequency formats (NTSC/PAL :pixel-clock-divisor 2 or 1) run the
                 * DAC/VCO at 2x or 4x the logical pixel clock and set VDP X-ZOOM as a
                 * clock divider (mem_w * x_zoom > row_px). Factor out clock oversampling
                 * while preserving genuine user zoom (mem_w * x_zoom <= row_px). */
                if (d->x_zoom > 1U && mem_w >= 64U && row_px >= 64U &&
                    mem_w * d->x_zoom > row_px) {
                    uint32_t eff_z = row_px / mem_w;
                    if (eff_z < 1U) {
                        eff_z = 1U;
                    }
                    if (eff_z < d->x_zoom) {
                        d->x_zoom = eff_z;
                    }
                }
                uint32_t lstart_px = (d->lstart > 0) ? ((uint32_t)d->lstart * grp_px) : 0U;
                uint32_t vis_w     = lstart_px + mem_w * d->x_zoom;
                if (vis_w >= 64U && vis_w <= FT_MAX_WIDTH && vis_w > max_w) {
                    max_w = vis_w;
                }
            }
        }
    }
    out->frame_width = max_w;
    /* BIT nlines includes vertical blanking/2H sync ticks (e.g. 1072 for 1280x1024p,
     * 577+578=1155 for 1920x1024i, 788 for 1280x720p). When the LLE Sync Engine has
     * measured exact unblanked active lines (blank_on != blank_off) in scanline_accum,
     * clamp frame height to the true visible active raster height. */
    uint32_t vis_h = total_h;
    if (card->lle_active) {
        uint32_t vis_last = (uint32_t)(card->scanline_accum & FT_SLA_VIS_LAST_MASK);
        uint32_t vis_prev = (uint32_t)((card->scanline_accum & FT_SLA_VIS_PREV_MASK) >>
                                       FT_SLA_VIS_PREV_SHIFT);
        if (vis_last >= 64U && vis_last <= FT_MAX_HEIGHT) {
            uint32_t active_h = vis_last;
            if (out->interlaced) {
                active_h = (vis_prev >= 64U && vis_prev <= FT_MAX_HEIGHT)
                               ? (vis_prev + vis_last)
                               : (vis_last * 2U);
            }
            if (active_h >= 64U && active_h <= FT_MAX_HEIGHT &&
                (total_h == 0U || active_h <= total_h)) {
                vis_h = active_h;
            }
        }
    }
    out->frame_height = (vis_h >= 64U && vis_h <= FT_MAX_HEIGHT) ? vis_h : 0U;
}

bool ft_card_is_interlaced(const FrameThrowerCard *card) {
    uint32_t start_bp = 0U;
    if (card == NULL || !ft_has_valid_bit(card, &start_bp)) {
        return false;
    }
    FtBitChain chain;
    ft_parse_bit_chain(card, start_bp, &chain);
    return chain.interlaced;
}

void ft_active_display_dims(const FrameThrowerCard *card,
                                   uint32_t *out_w, uint32_t *out_h) {
    uint32_t w = card->width;
    uint32_t h = card->height;
    uint32_t start_bp = 0U;
    if (!card->fixed_size && ft_has_valid_bit(card, &start_bp)) {
        FtBitChain chain;
        ft_parse_bit_chain(card, start_bp, &chain);
        if (chain.frame_width >= 64U && chain.frame_width <= FT_MAX_WIDTH) {
            w = chain.frame_width;
        }
        if (chain.frame_height >= 64U && chain.frame_height <= FT_MAX_HEIGHT) {
            h = chain.frame_height;
        }
    }
    *out_w = w;
    *out_h = h;
}

bool ft_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || out == NULL || head_idx != 0U) {
        return false;
    }
    uint32_t w = 0U, h = 0U;
    ft_active_display_dims(card, &w, &h);
    memset(out, 0, sizeof(*out));
    out->active    = true;
    out->width     = w;
    out->height    = h;
    out->bpp       = ft_active_bpp(card);
    out->dirty_seq = card->dirty_seq;
    if (card->ccu_primary) {
        if (ft_is_multiboard(card)) {
            memcpy(out->label, "FrameThrower 4B (CCU)", 22U);
        } else {
            memcpy(out->label, "FrameThrower 1B (CCU)", 22U);
        }
    } else {
        if (ft_is_multiboard(card)) {
            memcpy(out->label, "FrameThrower (4-Board)", 23U);
        } else {
            memcpy(out->label, "FrameThrower (1-Board)", 23U);
        }
    }
    return true;
}

static void ft_render_bit_field(const FrameThrowerCard *card, const FtBitChain *chain,
                                uint32_t first_idx, uint32_t blk_count,
                                uint32_t y_start, uint32_t y_step,
                                uint32_t w, uint32_t h, uint32_t *rgba_out) {
    bool ccu_1bit = ft_is_ccu_1bit_mode(card);
    bool mb       = ft_is_multiboard(card);

    const PhotonBoard *pb_r = ft_board_for_component(card, 0U);
    const PhotonBoard *pb_g = ft_board_for_component(card, 1U);
    const PhotonBoard *pb_b = ft_board_for_component(card, 2U);
    const PhotonBoard *pb_a = ft_board_for_component(card, 3U);

    uint32_t y_out = y_start;
    for (uint32_t bi = 0U; bi < blk_count && y_out < h; bi++) {
        const FtBitBlockDesc *d = &chain->blocks[first_idx + bi];

        uint32_t grp_shift = d->folded ? 3U : 5U;
        uint32_t raw_base  = (d->vid_addr & UINT32_C(0x0003FFFF)) << grp_shift;
        uint32_t stride_px = d->vid_inc << grp_shift;
        if (stride_px == 0U) {
            stride_px = d->folded ? 2048U : 8192U;
        }

        bool indexed_8b = ccu_1bit || (!mb && !d->folded);

        uint32_t    lut8[256];
        FtScanLut4b lut4b;
        if (!d->is_black) {
            if (indexed_8b) {
                ft_build_lut8(&card->boards[0], d->vdp2, lut8);
            } else {
                ft_build_lut4b(pb_r, pb_g, pb_b, d->vdp2, &lut4b);
            }
        }

        uint32_t grp_px    = d->folded ? 4U : 16U;
        uint32_t lstart_px = (d->lstart > 0) ? ((uint32_t)d->lstart * grp_px) : 0U;
        if (lstart_px > w) {
            lstart_px = w;
        }
        uint32_t draw_w = w - lstart_px;
        if (!d->is_black && lstart_px > 0U) {
            uint32_t ll = d->line_len & 0x3FFU;
            if (ll < 0x300U) {
                uint32_t vis_px = (ll + 2U) * grp_px;
                if (vis_px < draw_w) {
                    draw_w = vis_px;
                }
            }
        }

        int32_t  y_acc = (int32_t)d->y_zoom;
        uint32_t sy    = 0U;
        for (uint32_t ly = 0U; ly < d->nlines && y_out < h; ly++, y_out += y_step) {
            uint32_t *dst_row = rgba_out + (size_t)y_out * (size_t)w;
            if (d->is_black || draw_w == 0U) {
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = UINT32_C(0xFF000000);
                }
                continue;
            }
            for (uint32_t x = 0U; x < lstart_px; x++) {
                dst_row[x] = UINT32_C(0xFF000000);
            }
            uint32_t  row_px = raw_base + sy * stride_px;
            uint32_t *vis_dst = dst_row + lstart_px;
            if (indexed_8b) {
                ft_render_row_8b(&card->boards[0], lut8, row_px, d->pan_x, d->x_zoom,
                                 draw_w, vis_dst);
            } else if (mb) {
                ft_render_row_4b(pb_r, pb_g, pb_b, pb_a, &lut4b, d->vdp2, d->vdp3,
                                 row_px, d->pan_x, d->x_zoom, draw_w, vis_dst);
            } else {
                ft_render_row_1b_folded(card, pb_r, pb_g, pb_b, &lut4b, d->vdp2, d->vdp3,
                                        row_px, d->pan_x, d->x_zoom, draw_w, vis_dst);
            }
            for (uint32_t x = lstart_px + draw_w; x < w; x++) {
                dst_row[x] = UINT32_C(0xFF000000);
            }
            y_acc -= 2;
            if (y_acc <= 0) {
                sy++;
                y_acc += (int32_t)d->y_zoom;
                if (d->y_zoom < 2U) {
                    y_acc = (int32_t)d->y_zoom;
                }
            }
        }
    }

    for (; y_out < h; y_out += y_step) {
        uint32_t *dst_row = rgba_out + (size_t)y_out * (size_t)w;
        for (uint32_t x = 0U; x < w; x++) {
            dst_row[x] = UINT32_C(0xFF000000);
        }
    }
}

static void ft_render_bit_blocks(const FrameThrowerCard *card, uint32_t start_bp,
                                 uint32_t w, uint32_t h, uint32_t *rgba_out) {
    FtBitChain chain;
    ft_parse_bit_chain(card, start_bp, &chain);
    if (chain.interlaced) {
        ft_render_bit_field(card, &chain, chain.even_start, chain.field_count,
                            0U, 2U, w, h, rgba_out);
        ft_render_bit_field(card, &chain, chain.odd_start, chain.field_count,
                            1U, 2U, w, h, rgba_out);
    } else {
        ft_render_bit_field(card, &chain, 0U, chain.count,
                            0U, 1U, w, h, rgba_out);
    }
}

bool ft_render_rgba(const void *ctx, uint32_t head_idx,
                           uint32_t *rgba_out, uint32_t max_pixels) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || rgba_out == NULL || head_idx != 0U) {
        return false;
    }
    uint32_t w = 0U, h = 0U;
    ft_active_display_dims(card, &w, &h);
    if ((uint64_t)w * (uint64_t)h > (uint64_t)max_pixels) {
        return false;
    }

    uint32_t start_bp = 0U;
    if (ft_has_valid_bit(card, &start_bp)) {
        ft_render_bit_blocks(card, start_bp, w, h, rgba_out);
        return true;
    }

    const PhotonBoard *pb0 = &card->boards[0];
    uint32_t vdp2    = pb0->vdp_ctrl2;
    uint32_t vdp3    = pb0->vdp_ctrl3;
    uint32_t pan_x   = pb0->pan & 0x1FU;
    uint32_t x_zoom  = (pb0->zoom & 0xFFU) + 1U;
    bool     ccu1    = ft_is_ccu_1bit_mode(card);
    bool     mb      = ft_is_multiboard(card);
    bool     folded  = (!mb) && ((vdp2 & FT_VDP2_FOLDED_MODE) != 0U) && !ccu1;
    bool     idx8    = ccu1 || (!mb && !folded);
    uint32_t stride_px = ccu1 ? 8192U : ((w <= 1024U) ? 1024U : 2048U);

    if (idx8) {
        uint32_t lut8[256];
        ft_build_lut8(pb0, vdp2, lut8);
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            ft_render_row_8b(pb0, lut8, y * stride_px, pan_x, x_zoom, w, dst_row);
        }
    } else {
        const PhotonBoard *pb_r = ft_board_for_component(card, 0U);
        const PhotonBoard *pb_g = ft_board_for_component(card, 1U);
        const PhotonBoard *pb_b = ft_board_for_component(card, 2U);
        const PhotonBoard *pb_a = ft_board_for_component(card, 3U);
        FtScanLut4b lut4b;
        ft_build_lut4b(pb_r, pb_g, pb_b, vdp2, &lut4b);
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  row_px  = y * stride_px;
            if (mb) {
                ft_render_row_4b(pb_r, pb_g, pb_b, pb_a, &lut4b, vdp2, vdp3,
                                 row_px, pan_x, x_zoom, w, dst_row);
            } else {
                ft_render_row_1b_folded(card, pb_r, pb_g, pb_b, &lut4b, vdp2, vdp3,
                                        row_px, pan_x, x_zoom, w, dst_row);
            }
        }
    }
    return true;
}

