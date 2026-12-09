/*
 * SPDX-License-Identifier: MIT
 *
 * vme_ivfb.c — Decoupled XL1200 VMEbus Linear Color Framebuffer Card (IVFB)
 *
 * Pure ISO C11 implementation (CORE_SRCS) of the optional IVFB VME A32 card
 * specified in docs/genera-pv.md §3.5 & docs/vme-bus-plan.md §4:
 *   - Default VME A32 base 0xF8000000, window size 0x02010000 (32 MiB VRAM + 64 KiB ctrl)
 *   - 1..4 independent linear color heads (screen_id = 1..4, 8 MiB lazy VRAM each)
 *   - 8-bpp pseudocolor (256-entry RGB CLUT per head) & 32-bpp truecolor (0x00RRGGBB)
 *   - Per-head 32x32 ARGB32 hardware cursor sprite SRAM with hotspot & alpha blending
 *   - VmeDisplayInfo / ARGB8888 (0xFFRRGGBB) scanout matching sdl_console.c
 *   - Sparse 4 KiB page-encoded VME0 snapshot save/load & hot-reload rebind_ops parity
 *
 * Zero writable .data/.bss globals; zero OS/POSIX/Win32/SDL/socket headers.
 */

#include "ivory_pv_host.h"

#include <stdlib.h>
#include <string.h>

extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

#define IVFB_SNAP_MAGIC       UINT32_C(0x42465649) /* "IVFB" LE */
#define IVFB_SNAP_VERSION     UINT32_C(1)
#define IVFB_SNAP_PAGE_BYTES  4096U
#define IVFB_SNAP_PAGES_HEAD  (VME_IVFB_HEAD_VRAM_SIZE / IVFB_SNAP_PAGE_BYTES) /* 2048 */

typedef struct IvfbHead {
    uint32_t  mode_raw;
    uint32_t  width;
    uint32_t  height;
    uint8_t   fmt;          /* IVFB_FMT_OFF / 8BPP / 32BPP */
    bool      enabled;
    uint8_t   clut_idx;
    uint8_t   _pad;
    uint32_t  cur_ctl;      /* <0>vis | <12:1>x | <24:13>y */
    uint32_t  cur_hotspot;  /* <4:0>hot_x | <12:8>hot_y */
    uint32_t  cur_pma;      /* Guest metadata PMA */
    uint32_t  dirty_seq;
    uint32_t  clut[256];    /* 0x00RRGGBB palette entries */
    uint32_t  cursor_rgba[IVFB_CURSOR_WORDS]; /* 32x32 0xAARRGGBB sprite */
    uint8_t  *vram;         /* Lazy 8 MiB big-endian VME byte buffer */
} IvfbHead;

typedef struct IvfbCard {
    MerlinBoard *board;
    uint32_t     base_addr;
    uint32_t     num_heads;   /* 1..VME_IVFB_MAX_HEADS */
    uint32_t     head_select; /* 1-based screen_id (1..num_heads) */
    IvfbHead     heads[VME_IVFB_MAX_HEADS];
} IvfbCard;

/* ========================================================================== *
 * Little-Endian Snapshot Encoding Helpers                                    *
 * ========================================================================== */

static inline void ivfb_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t ivfb_get_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint32_t ivfb_load_be32(const uint8_t *p) {
#if (defined(__GNUC__) || defined(__clang__)) && \
    defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    uint32_t raw;
    memcpy(&raw, p, sizeof(raw));
    return __builtin_bswap32(raw);
#elif defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint32_t raw;
    memcpy(&raw, p, sizeof(raw));
    return raw;
#else
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
#endif
}

static inline void ivfb_store_be32(uint8_t *p, uint32_t v) {
#if (defined(__GNUC__) || defined(__clang__)) && \
    defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    uint32_t raw = __builtin_bswap32(v);
    memcpy(p, &raw, sizeof(raw));
#elif defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    memcpy(p, &v, sizeof(v));
#else
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
#endif
}

static bool ivfb_page_is_zero(const uint8_t *page) {
    for (uint32_t i = 0U; i < IVFB_SNAP_PAGE_BYTES; i++) {
        if (page[i] != 0U) {
            return false;
        }
    }
    return true;
}

/* ========================================================================== *
 * Per-Head Geometry, Stride, VRAM & CLUT Helpers                             *
 * ========================================================================== */

static uint32_t ivfb_head_stride_words(const IvfbHead *h) {
    if (h == NULL || !h->enabled || h->fmt == IVFB_FMT_OFF) {
        return 0U;
    }
    if (h->fmt == IVFB_FMT_8BPP) {
        return (h->width + 3U) >> 2;
    }
    if (h->fmt == IVFB_FMT_32BPP) {
        return h->width;
    }
    return 0U;
}

static uint32_t ivfb_head_direct_vram_pma(const IvfbCard *card, uint32_t h_idx) {
    uint32_t vme_addr = card->base_addr + h_idx * VME_IVFB_HEAD_VRAM_SIZE;
    return MERLIN_VME_DIRECT_BASE_PMA | ((vme_addr & UINT32_C(0x3FFFFFFF)) >> 2);
}

static bool ivfb_ensure_vram(IvfbHead *h) {
    if (h == NULL) {
        return false;
    }
    if (h->vram != NULL) {
        return true;
    }
    h->vram = (uint8_t *)calloc(1U, VME_IVFB_HEAD_VRAM_SIZE);
    return (h->vram != NULL);
}

static void ivfb_head_reset(IvfbHead *h) {
    uint8_t *saved_vram = h->vram;
    memset(h, 0, sizeof(*h));
    h->vram = saved_vram;
    if (h->vram != NULL) {
        memset(h->vram, 0, VME_IVFB_HEAD_VRAM_SIZE);
    }
    h->width  = IVFB_DEFAULT_WIDTH;
    h->height = IVFB_DEFAULT_HEIGHT;
    h->fmt    = IVFB_FMT_OFF;
    h->enabled = false;
    /* Default linear greyscale CLUT so 8-bpp draws visibly before custom LUT load */
    for (uint32_t i = 0U; i < 256U; i++) {
        h->clut[i] = (i << 16) | (i << 8) | i;
    }
    h->dirty_seq = 1U;
}

static void ivfb_apply_mode(IvfbHead *h, uint32_t mode_val) {
    bool     en  = (mode_val & IVFB_MODE_ENABLE) != 0U;
    uint32_t fmt = (mode_val & IVFB_MODE_FMT_MASK) >> IVFB_MODE_FMT_SHIFT;
    uint32_t w   = (mode_val & IVFB_MODE_WIDTH_MASK) >> IVFB_MODE_WIDTH_SHIFT;
    uint32_t ht  = (mode_val & IVFB_MODE_HEIGHT_MASK) >> IVFB_MODE_HEIGHT_SHIFT;

    if (fmt != IVFB_FMT_8BPP && fmt != IVFB_FMT_32BPP) {
        fmt = IVFB_FMT_OFF;
        en  = false;
    }
    if (w == 0U) {
        w = IVFB_DEFAULT_WIDTH;
    }
    if (ht == 0U) {
        ht = IVFB_DEFAULT_HEIGHT;
    }
    if (w < IVFB_MIN_WIDTH) {
        w = IVFB_MIN_WIDTH;
    } else if (w > IVFB_MAX_WIDTH) {
        w = IVFB_MAX_WIDTH;
    }
    if (ht < IVFB_MIN_HEIGHT) {
        ht = IVFB_MIN_HEIGHT;
    } else if (ht > IVFB_MAX_HEIGHT) {
        ht = IVFB_MAX_HEIGHT;
    }

    uint32_t stride_bytes = (fmt == IVFB_FMT_32BPP) ? (w * 4U) : ((w + 3U) & ~UINT32_C(3));
    if (stride_bytes > 0U && (uint64_t)stride_bytes * (uint64_t)ht > (uint64_t)VME_IVFB_HEAD_VRAM_SIZE) {
        ht = VME_IVFB_HEAD_VRAM_SIZE / stride_bytes;
        if (ht < IVFB_MIN_HEIGHT) {
            ht = IVFB_MIN_HEIGHT;
            w  = (fmt == IVFB_FMT_32BPP) ? (VME_IVFB_HEAD_VRAM_SIZE / (ht * 4U))
                                         : (VME_IVFB_HEAD_VRAM_SIZE / ht);
        }
    }

    h->enabled  = en;
    h->fmt      = (uint8_t)fmt;
    h->width    = w;
    h->height   = ht;
    h->mode_raw = (en ? IVFB_MODE_ENABLE : 0U) |
                  ((fmt & 7U) << IVFB_MODE_FMT_SHIFT) |
                  ((w & 0x0FFFU) << IVFB_MODE_WIDTH_SHIFT) |
                  ((ht & 0x0FFFU) << IVFB_MODE_HEIGHT_SHIFT);
    if (en) {
        (void)ivfb_ensure_vram(h);
    }
    h->dirty_seq++;
}

/* ========================================================================== *
 * Per-Head Register Read / Write                                             *
 * ========================================================================== */

static uint32_t ivfb_head_read_reg32(const IvfbCard *card, uint32_t h_idx, uint32_t hreg) {
    if (h_idx >= card->num_heads) {
        return 0U;
    }
    const IvfbHead *h = &card->heads[h_idx];
    switch (hreg) {
    case IVFB_HREG_MODE:
        return h->mode_raw & UINT32_C(0x0FFFFFFF);
    case IVFB_HREG_STRIDE:
        return ivfb_head_stride_words(h);
    case IVFB_HREG_VRAM_PMA:
        return ivfb_head_direct_vram_pma(card, h_idx);
    case IVFB_HREG_CLUT_IDX:
        return (uint32_t)h->clut_idx;
    case IVFB_HREG_CLUT_RGB:
        return h->clut[h->clut_idx] & UINT32_C(0x00FFFFFF);
    case IVFB_HREG_CUR_CTL:
        return h->cur_ctl & UINT32_C(0x01FFFFFF);
    case IVFB_HREG_CUR_HOTSPOT:
        return h->cur_hotspot & UINT32_C(0x00001F1F);
    case IVFB_HREG_CUR_PMA:
        return h->cur_pma;
    default:
        return 0U;
    }
}

static void ivfb_head_write_reg32(IvfbCard *card, uint32_t h_idx, uint32_t hreg, uint32_t wval) {
    if (h_idx >= card->num_heads) {
        return;
    }
    IvfbHead *h = &card->heads[h_idx];
    switch (hreg) {
    case IVFB_HREG_MODE:
        ivfb_apply_mode(h, wval);
        break;
    case IVFB_HREG_CLUT_IDX:
        h->clut_idx = (uint8_t)(wval & 0xFFU);
        break;
    case IVFB_HREG_CLUT_RGB:
        h->clut[h->clut_idx] = wval & UINT32_C(0x00FFFFFF);
        h->clut_idx = (uint8_t)(h->clut_idx + 1U);
        h->dirty_seq++;
        break;
    case IVFB_HREG_CUR_CTL:
        h->cur_ctl = wval & UINT32_C(0x01FFFFFF);
        h->dirty_seq++;
        break;
    case IVFB_HREG_CUR_HOTSPOT:
        h->cur_hotspot = wval & UINT32_C(0x00001F1F);
        h->dirty_seq++;
        break;
    case IVFB_HREG_CUR_PMA:
        h->cur_pma = wval;
        break;
    default:
        break;
    }
}

static uint32_t ivfb_ctrl_read32(const IvfbCard *card, uint32_t ctrl_reg_off) {
    if (ctrl_reg_off < IVFB_HEAD_BANK_BASE) {
        switch (ctrl_reg_off) {
        case IVFB_REG_MAGIC:
            return IVFB_MAGIC;
        case IVFB_REG_VERSION:
            return IVFB_VERSION;
        case IVFB_REG_HEAD_COUNT:
            return card->num_heads;
        case IVFB_REG_HEAD_SELECT:
            return card->head_select;
        case IVFB_REG_BANK_MODE:
        case IVFB_REG_BANK_STRIDE:
        case IVFB_REG_BANK_VRAM_PMA:
        case IVFB_REG_BANK_CLUT_IDX:
        case IVFB_REG_BANK_CLUT_RGB:
        case IVFB_REG_BANK_CUR_CTL:
        case IVFB_REG_BANK_CUR_HOTSPOT:
        case IVFB_REG_BANK_CUR_PMA: {
            uint32_t sel_idx = (card->head_select >= 1U && card->head_select <= card->num_heads)
                                   ? (card->head_select - 1U)
                                   : 0U;
            return ivfb_head_read_reg32(card, sel_idx, ctrl_reg_off - IVFB_REG_BANK_MODE);
        }
        default:
            return 0U;
        }
    }

    if (ctrl_reg_off >= IVFB_HEAD_BANK_BASE &&
        ctrl_reg_off < IVFB_HEAD_BANK_BASE + VME_IVFB_MAX_HEADS * IVFB_HEAD_BANK_STRIDE) {
        uint32_t rel   = ctrl_reg_off - IVFB_HEAD_BANK_BASE;
        uint32_t h_idx = rel / IVFB_HEAD_BANK_STRIDE;
        uint32_t hreg  = rel % IVFB_HEAD_BANK_STRIDE;
        return ivfb_head_read_reg32(card, h_idx, hreg);
    }

    if (ctrl_reg_off >= IVFB_CURSOR_RAM_BASE &&
        ctrl_reg_off < IVFB_CURSOR_RAM_BASE + VME_IVFB_MAX_HEADS * IVFB_CURSOR_RAM_STRIDE) {
        uint32_t rel   = ctrl_reg_off - IVFB_CURSOR_RAM_BASE;
        uint32_t h_idx = rel / IVFB_CURSOR_RAM_STRIDE;
        uint32_t w_idx = (rel % IVFB_CURSOR_RAM_STRIDE) >> 2;
        if (h_idx < card->num_heads && w_idx < IVFB_CURSOR_WORDS) {
            return card->heads[h_idx].cursor_rgba[w_idx];
        }
    }

    return 0U;
}

static void ivfb_ctrl_write32(IvfbCard *card, uint32_t ctrl_reg_off, uint32_t wval) {
    if (ctrl_reg_off < IVFB_HEAD_BANK_BASE) {
        if (ctrl_reg_off == IVFB_REG_HEAD_SELECT) {
            if (wval >= 1U && wval <= card->num_heads) {
                card->head_select = wval;
            }
            return;
        }
        if (ctrl_reg_off >= IVFB_REG_BANK_MODE && ctrl_reg_off <= IVFB_REG_BANK_CUR_PMA) {
            uint32_t sel_idx = (card->head_select >= 1U && card->head_select <= card->num_heads)
                                   ? (card->head_select - 1U)
                                   : 0U;
            ivfb_head_write_reg32(card, sel_idx, ctrl_reg_off - IVFB_REG_BANK_MODE, wval);
            return;
        }
        return;
    }

    if (ctrl_reg_off >= IVFB_HEAD_BANK_BASE &&
        ctrl_reg_off < IVFB_HEAD_BANK_BASE + VME_IVFB_MAX_HEADS * IVFB_HEAD_BANK_STRIDE) {
        uint32_t rel   = ctrl_reg_off - IVFB_HEAD_BANK_BASE;
        uint32_t h_idx = rel / IVFB_HEAD_BANK_STRIDE;
        uint32_t hreg  = rel % IVFB_HEAD_BANK_STRIDE;
        ivfb_head_write_reg32(card, h_idx, hreg, wval);
        return;
    }

    if (ctrl_reg_off >= IVFB_CURSOR_RAM_BASE &&
        ctrl_reg_off < IVFB_CURSOR_RAM_BASE + VME_IVFB_MAX_HEADS * IVFB_CURSOR_RAM_STRIDE) {
        uint32_t rel   = ctrl_reg_off - IVFB_CURSOR_RAM_BASE;
        uint32_t h_idx = rel / IVFB_CURSOR_RAM_STRIDE;
        uint32_t w_idx = (rel % IVFB_CURSOR_RAM_STRIDE) >> 2;
        if (h_idx < card->num_heads && w_idx < IVFB_CURSOR_WORDS) {
            card->heads[h_idx].cursor_rgba[w_idx] = wval;
            card->heads[h_idx].dirty_seq++;
        }
    }
}

/* ========================================================================== *
 * VmeDeviceOps Implementation                                                *
 * ========================================================================== */

static bool ivfb_read(void *ctx, uint32_t vme_addr, uint8_t size,
                      uint8_t amod, uint32_t *out) {
    (void)amod;
    IvfbCard *card = (IvfbCard *)ctx;
    if (card == NULL || out == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_IVFB_WINDOW_SIZE) {
        return false;
    }

    /* Linear VRAM aperture (0x00000000 .. 0x01FFFFFF) */
    if (off < VME_IVFB_VRAM_TOTAL_SIZE) {
        uint32_t h_idx = off / VME_IVFB_HEAD_VRAM_SIZE;
        uint32_t h_off = off % VME_IVFB_HEAD_VRAM_SIZE;
        if (h_idx >= card->num_heads ||
            (uint64_t)h_off + (uint64_t)size > (uint64_t)VME_IVFB_HEAD_VRAM_SIZE) {
            return false;
        }
        const uint8_t *vram = card->heads[h_idx].vram;
        if (vram == NULL) {
            *out = 0U;
            return true;
        }
        if (size == 4U) {
            *out = ivfb_load_be32(vram + h_off);
        } else if (size == 2U) {
            *out = ((uint32_t)vram[h_off] << 8) | (uint32_t)vram[h_off + 1U];
        } else {
            *out = (uint32_t)vram[h_off];
        }
        return true;
    }

    /* Control & cursor SRAM aperture (0x02000000 .. 0x0200FFFF) */
    uint32_t ctrl_off = off - VME_IVFB_CTRL_OFFSET;
    uint32_t reg_off  = ctrl_off & ~UINT32_C(3);
    uint32_t lane     = ctrl_off & 3U;
    if (lane + (uint32_t)size > 4U) {
        return false;
    }
    uint32_t word  = ivfb_ctrl_read32(card, reg_off);
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                  : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
    *out = (word >> shift) & mask;
    return true;
}

static bool ivfb_write(void *ctx, uint32_t vme_addr, uint8_t size,
                       uint8_t amod, uint32_t val) {
    (void)amod;
    IvfbCard *card = (IvfbCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_IVFB_WINDOW_SIZE) {
        return false;
    }

    /* Linear VRAM aperture */
    if (off < VME_IVFB_VRAM_TOTAL_SIZE) {
        uint32_t h_idx = off / VME_IVFB_HEAD_VRAM_SIZE;
        uint32_t h_off = off % VME_IVFB_HEAD_VRAM_SIZE;
        if (h_idx >= card->num_heads ||
            (uint64_t)h_off + (uint64_t)size > (uint64_t)VME_IVFB_HEAD_VRAM_SIZE) {
            return false;
        }
        IvfbHead *h = &card->heads[h_idx];
        if (!ivfb_ensure_vram(h)) {
            return false;
        }
        if (size == 4U) {
            ivfb_store_be32(h->vram + h_off, val);
        } else if (size == 2U) {
            h->vram[h_off]      = (uint8_t)((val >> 8) & 0xFFU);
            h->vram[h_off + 1U] = (uint8_t)(val & 0xFFU);
        } else {
            h->vram[h_off] = (uint8_t)(val & 0xFFU);
        }
        h->dirty_seq++;
        return true;
    }

    /* Control & cursor SRAM aperture */
    uint32_t ctrl_off = off - VME_IVFB_CTRL_OFFSET;
    uint32_t reg_off  = ctrl_off & ~UINT32_C(3);
    uint32_t lane     = ctrl_off & 3U;
    if (lane + (uint32_t)size > 4U) {
        return false;
    }

    uint32_t wval = val;
    if (size < 4U) {
        uint32_t shift = 8U * (4U - (uint32_t)size - lane);
        uint32_t mask  = ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U) << shift;
        uint32_t cur   = ivfb_ctrl_read32(card, reg_off);
        wval = (cur & ~mask) | ((val << shift) & mask);
    }
    ivfb_ctrl_write32(card, reg_off, wval);
    return true;
}

static void ivfb_reset(void *ctx) {
    IvfbCard *card = (IvfbCard *)ctx;
    if (card == NULL) {
        return;
    }
    card->head_select = 1U;
    for (uint32_t i = 0U; i < card->num_heads; i++) {
        ivfb_head_reset(&card->heads[i]);
    }
}

static void ivfb_destroy(void *ctx) {
    IvfbCard *card = (IvfbCard *)ctx;
    if (card == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < VME_IVFB_MAX_HEADS; i++) {
        free(card->heads[i].vram);
        card->heads[i].vram = NULL;
    }
    free(card);
}

static bool ivfb_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    const IvfbCard *card = (const IvfbCard *)ctx;
    if (card == NULL || out == NULL || head_idx >= card->num_heads) {
        return false;
    }
    const IvfbHead *h = &card->heads[head_idx];
    out->active    = h->enabled && (h->fmt != IVFB_FMT_OFF);
    out->width     = h->width;
    out->height    = h->height;
    out->bpp       = (h->fmt == IVFB_FMT_32BPP) ? 32U : 8U;
    out->dirty_seq = h->dirty_seq;

    static const char k_prefix[] = "IVFB Head ";
    memcpy(out->label, k_prefix, sizeof(k_prefix) - 1U);
    out->label[sizeof(k_prefix) - 1U] = (char)('1' + head_idx);
    out->label[sizeof(k_prefix)]      = '\0';
    return true;
}

static bool ivfb_render_rgba(const void *ctx, uint32_t head_idx,
                             uint32_t *rgba_out, uint32_t max_pixels) {
    const IvfbCard *card = (const IvfbCard *)ctx;
    if (card == NULL || rgba_out == NULL || head_idx >= card->num_heads) {
        return false;
    }
    const IvfbHead *h = &card->heads[head_idx];
    if (!h->enabled || h->fmt == IVFB_FMT_OFF) {
        return false;
    }
    uint64_t total_px = (uint64_t)h->width * (uint64_t)h->height;
    if (total_px == 0U || total_px > (uint64_t)max_pixels) {
        return false;
    }

    const uint32_t w = h->width;
    const uint32_t ht = h->height;
    const uint8_t *vram = h->vram;

    if (vram == NULL) {
        uint32_t blank = (h->fmt == IVFB_FMT_8BPP)
                             ? (UINT32_C(0xFF000000) | (h->clut[0] & UINT32_C(0x00FFFFFF)))
                             : UINT32_C(0xFF000000);
        for (uint64_t i = 0U; i < total_px; i++) {
            rgba_out[i] = blank;
        }
    } else if (h->fmt == IVFB_FMT_8BPP) {
        uint32_t stride_bytes = (w + 3U) & ~UINT32_C(3);
        for (uint32_t y = 0U; y < ht; y++) {
            const uint8_t *src_row = vram + (size_t)y * (size_t)stride_bytes;
            uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;
            for (uint32_t x = 0U; x < w; x++) {
                dst_row[x] = UINT32_C(0xFF000000) | (h->clut[src_row[x]] & UINT32_C(0x00FFFFFF));
            }
        }
    } else if (h->fmt == IVFB_FMT_32BPP) {
        uint32_t stride_bytes = w * 4U;
        for (uint32_t y = 0U; y < ht; y++) {
            const uint8_t *src_row = vram + (size_t)y * (size_t)stride_bytes;
            uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;
            for (uint32_t x = 0U; x < w; x++) {
                const uint8_t *px = src_row + (size_t)x * 4U;
                dst_row[x] = UINT32_C(0xFF000000) |
                             ((uint32_t)px[1] << 16) |
                             ((uint32_t)px[2] << 8)  |
                             (uint32_t)px[3];
            }
        }
    } else {
        return false;
    }

    /* Composite 32x32 ARGB32 hardware cursor sprite when visible */
    if ((h->cur_ctl & IVFB_CUR_VISIBLE) != 0U) {
        int32_t cx    = (int32_t)((h->cur_ctl & IVFB_CUR_X_MASK) >> IVFB_CUR_X_SHIFT);
        int32_t cy    = (int32_t)((h->cur_ctl & IVFB_CUR_Y_MASK) >> IVFB_CUR_Y_SHIFT);
        int32_t hot_x = (int32_t)(h->cur_hotspot & IVFB_CUR_HOTX_MASK);
        int32_t hot_y = (int32_t)((h->cur_hotspot & IVFB_CUR_HOTY_MASK) >> IVFB_CUR_HOTY_SHIFT);
        int32_t ox    = cx - hot_x;
        int32_t oy    = cy - hot_y;

        for (uint32_t sy = 0U; sy < IVFB_CURSOR_DIM; sy++) {
            int32_t dy = oy + (int32_t)sy;
            if (dy < 0 || dy >= (int32_t)ht) {
                continue;
            }
            uint32_t *dst_row = rgba_out + (size_t)dy * (size_t)w;
            const uint32_t *cur_row = &h->cursor_rgba[sy * IVFB_CURSOR_DIM];
            for (uint32_t sx = 0U; sx < IVFB_CURSOR_DIM; sx++) {
                int32_t dx = ox + (int32_t)sx;
                if (dx < 0 || dx >= (int32_t)w) {
                    continue;
                }
                uint32_t sp = cur_row[sx];
                uint32_t a  = (sp >> 24) & 0xFFU;
                if (a == 0U) {
                    continue;
                }
                if (a == 255U) {
                    dst_row[dx] = UINT32_C(0xFF000000) | (sp & UINT32_C(0x00FFFFFF));
                } else {
                    uint32_t dp  = dst_row[dx];
                    uint32_t inv = 255U - a;
                    uint32_t rr  = (((sp >> 16) & 0xFFU) * a + ((dp >> 16) & 0xFFU) * inv + 127U) / 255U;
                    uint32_t gg  = (((sp >> 8) & 0xFFU)  * a + ((dp >> 8) & 0xFFU)  * inv + 127U) / 255U;
                    uint32_t bb  = ((sp & 0xFFU)         * a + (dp & 0xFFU)         * inv + 127U) / 255U;
                    dst_row[dx]  = UINT32_C(0xFF000000) | (rr << 16) | (gg << 8) | bb;
                }
            }
        }
    }

    return true;
}

static bool ivfb_is_nosync_vram(const void *ctx, uint32_t vme_addr) {
    const IvfbCard *card = (const IvfbCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    uint32_t off = vme_addr - card->base_addr;
    return (off < VME_IVFB_VRAM_TOTAL_SIZE);
}

static const VmeDeviceOps k_ivfb_ops = {
    .kind             = VME_CARD_IVFB,
    .name             = "IVFB Linear Color",
    .read             = ivfb_read,
    .write            = ivfb_write,
    .tick             = NULL,
    .reset            = ivfb_reset,
    .destroy          = ivfb_destroy,
    .pending_irq_mask = NULL,
    .ack_irq          = NULL,
    .get_display_info = ivfb_get_display_info,
    .render_rgba      = ivfb_render_rgba,
    .is_nosync_vram   = ivfb_is_nosync_vram
};

const VmeDeviceOps *vme_ivfb_get_ops(void) {
    return &k_ivfb_ops;
}

/* ========================================================================== *
 * Public Core API (vme_ivfb_*)                                               *
 * ========================================================================== */

static IvfbCard *ivfb_find_card(const MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return NULL;
    }
    return (IvfbCard *)vme_bus_find_card_ctx_internal(board->vme, VME_CARD_IVFB);
}

IvoryStatus vme_ivfb_attach(MerlinBoard *board, uint32_t vme_base,
                            uint32_t num_heads, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t base  = (vme_base != 0U) ? vme_base : VME_IVFB_DEFAULT_BASE;
    uint32_t heads = (num_heads == 0U) ? 1U : num_heads;
    if (heads > VME_IVFB_MAX_HEADS) {
        heads = VME_IVFB_MAX_HEADS;
    }

    IvfbCard *card = (IvfbCard *)calloc(1U, sizeof(IvfbCard));
    if (card == NULL) {
        return IVORY_ERR_OOM;
    }
    card->board       = board;
    card->base_addr   = base;
    card->num_heads   = heads;
    card->head_select = 1U;
    ivfb_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_IVFB_WINDOW_SIZE,
                                      VME_ASPACE_A32, 0U, card, &k_ivfb_ops, out_slot);
    if (st != IVORY_OK) {
        ivfb_destroy(card);
        return st;
    }
    return IVORY_OK;
}

uint32_t vme_ivfb_head_count(const MerlinBoard *board) {
    const IvfbCard *card = ivfb_find_card(board);
    return (card != NULL) ? card->num_heads : 0U;
}

/* ========================================================================== *
 * VME0 Sparse Snapshot Save / Load (Two-Pass, Zero Cross-DLL Heap Alloc)     *
 * ========================================================================== */

#define IVFB_SNAP_GLOBAL_HDR_BYTES  20U
#define IVFB_SNAP_HEAD_FIXED_BYTES  (44U + 256U * 4U + IVFB_CURSOR_WORDS * 4U)

size_t vme_ivfb_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap) {
    const IvfbCard *card = ivfb_find_card(board);
    if (card == NULL) {
        return 0U;
    }

    size_t needed = IVFB_SNAP_GLOBAL_HDR_BYTES;
    for (uint32_t hi = 0U; hi < card->num_heads; hi++) {
        const IvfbHead *h = &card->heads[hi];
        needed += IVFB_SNAP_HEAD_FIXED_BYTES;
        if (h->vram != NULL) {
            for (uint32_t p = 0U; p < IVFB_SNAP_PAGES_HEAD; p++) {
                if (!ivfb_page_is_zero(h->vram + (size_t)p * IVFB_SNAP_PAGE_BYTES)) {
                    needed += 4U + IVFB_SNAP_PAGE_BYTES;
                }
            }
        }
    }

    if (buf == NULL) {
        return needed;
    }
    if (cap < needed) {
        return 0U;
    }

    size_t pos = 0U;
    ivfb_put_le32(buf + pos, IVFB_SNAP_MAGIC);   pos += 4U;
    ivfb_put_le32(buf + pos, IVFB_SNAP_VERSION); pos += 4U;
    ivfb_put_le32(buf + pos, card->base_addr);   pos += 4U;
    ivfb_put_le32(buf + pos, card->num_heads);   pos += 4U;
    ivfb_put_le32(buf + pos, card->head_select); pos += 4U;

    for (uint32_t hi = 0U; hi < card->num_heads; hi++) {
        const IvfbHead *h = &card->heads[hi];
        uint32_t nz_pages = 0U;
        if (h->vram != NULL) {
            for (uint32_t p = 0U; p < IVFB_SNAP_PAGES_HEAD; p++) {
                if (!ivfb_page_is_zero(h->vram + (size_t)p * IVFB_SNAP_PAGE_BYTES)) {
                    nz_pages++;
                }
            }
        }

        ivfb_put_le32(buf + pos, h->mode_raw);    pos += 4U;
        ivfb_put_le32(buf + pos, h->width);       pos += 4U;
        ivfb_put_le32(buf + pos, h->height);      pos += 4U;
        ivfb_put_le32(buf + pos, ((uint32_t)h->fmt << 16) |
                                 ((uint32_t)(h->enabled ? 1U : 0U) << 8) |
                                 (uint32_t)h->clut_idx);
        pos += 4U;
        ivfb_put_le32(buf + pos, h->cur_ctl);     pos += 4U;
        ivfb_put_le32(buf + pos, h->cur_hotspot); pos += 4U;
        ivfb_put_le32(buf + pos, h->cur_pma);     pos += 4U;
        ivfb_put_le32(buf + pos, h->dirty_seq);   pos += 4U;
        ivfb_put_le32(buf + pos, 0U);             pos += 4U; /* reserved */
        ivfb_put_le32(buf + pos, 0U);             pos += 4U; /* reserved */
        ivfb_put_le32(buf + pos, nz_pages);       pos += 4U;

        for (uint32_t i = 0U; i < 256U; i++) {
            ivfb_put_le32(buf + pos, h->clut[i]);
            pos += 4U;
        }
        for (uint32_t i = 0U; i < IVFB_CURSOR_WORDS; i++) {
            ivfb_put_le32(buf + pos, h->cursor_rgba[i]);
            pos += 4U;
        }
        if (h->vram != NULL) {
            for (uint32_t p = 0U; p < IVFB_SNAP_PAGES_HEAD; p++) {
                const uint8_t *page = h->vram + (size_t)p * IVFB_SNAP_PAGE_BYTES;
                if (!ivfb_page_is_zero(page)) {
                    ivfb_put_le32(buf + pos, p);
                    pos += 4U;
                    memcpy(buf + pos, page, IVFB_SNAP_PAGE_BYTES);
                    pos += IVFB_SNAP_PAGE_BYTES;
                }
            }
        }
    }
    return pos;
}

IvoryStatus vme_ivfb_load_state(MerlinBoard *board, const uint8_t *buf, size_t len) {
    if (board == NULL || buf == NULL || len < IVFB_SNAP_GLOBAL_HDR_BYTES) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t magic       = ivfb_get_le32(buf + 0U);
    uint32_t ver         = ivfb_get_le32(buf + 4U);
    uint32_t base_addr   = ivfb_get_le32(buf + 8U);
    uint32_t num_heads   = ivfb_get_le32(buf + 12U);
    uint32_t head_select = ivfb_get_le32(buf + 16U);

    if (magic != IVFB_SNAP_MAGIC || ver != IVFB_SNAP_VERSION ||
        num_heads < 1U || num_heads > VME_IVFB_MAX_HEADS) {
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Pass 1: validate full structure before mutating state */
    size_t pos = IVFB_SNAP_GLOBAL_HDR_BYTES;
    for (uint32_t hi = 0U; hi < num_heads; hi++) {
        if (pos + IVFB_SNAP_HEAD_FIXED_BYTES > len) {
            return IVORY_ERR_BAD_FORMAT;
        }
        uint32_t nz_pages = ivfb_get_le32(buf + pos + 40U);
        pos += IVFB_SNAP_HEAD_FIXED_BYTES;
        if (nz_pages > IVFB_SNAP_PAGES_HEAD) {
            return IVORY_ERR_BAD_FORMAT;
        }
        for (uint32_t i = 0U; i < nz_pages; i++) {
            if (pos + 4U + IVFB_SNAP_PAGE_BYTES > len) {
                return IVORY_ERR_BAD_FORMAT;
            }
            uint32_t p = ivfb_get_le32(buf + pos);
            if (p >= IVFB_SNAP_PAGES_HEAD) {
                return IVORY_ERR_BAD_FORMAT;
            }
            pos += 4U + IVFB_SNAP_PAGE_BYTES;
        }
    }
    if (pos != len) {
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Attach card if not already present; reject mismatched VME base on existing card */
    uint32_t eff_base = (base_addr != 0U) ? base_addr : VME_IVFB_DEFAULT_BASE;
    IvfbCard *card = ivfb_find_card(board);
    if (card == NULL) {
        IvoryStatus st = vme_ivfb_attach(board, eff_base, num_heads, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        card = ivfb_find_card(board);
        if (card == NULL) {
            return IVORY_ERR_INVALID_ARG;
        }
    } else if (card->base_addr != eff_base) {
        return IVORY_ERR_INVALID_ARG;
    }

    card->num_heads   = num_heads;
    card->head_select = (head_select >= 1U && head_select <= num_heads) ? head_select : 1U;

    /* Pass 2: restore all heads */
    pos = IVFB_SNAP_GLOBAL_HDR_BYTES;
    for (uint32_t hi = 0U; hi < num_heads; hi++) {
        IvfbHead *h = &card->heads[hi];
        uint32_t mode_raw    = ivfb_get_le32(buf + pos + 0U);
        uint32_t width       = ivfb_get_le32(buf + pos + 4U);
        uint32_t height      = ivfb_get_le32(buf + pos + 8U);
        uint32_t packed_meta = ivfb_get_le32(buf + pos + 12U);
        uint32_t cur_ctl     = ivfb_get_le32(buf + pos + 16U);
        uint32_t cur_hotspot = ivfb_get_le32(buf + pos + 20U);
        uint32_t cur_pma     = ivfb_get_le32(buf + pos + 24U);
        uint32_t dirty_seq   = ivfb_get_le32(buf + pos + 28U);
        uint32_t nz_pages    = ivfb_get_le32(buf + pos + 40U);
        pos += 44U;

        for (uint32_t i = 0U; i < 256U; i++) {
            h->clut[i] = ivfb_get_le32(buf + pos) & UINT32_C(0x00FFFFFF);
            pos += 4U;
        }
        for (uint32_t i = 0U; i < IVFB_CURSOR_WORDS; i++) {
            h->cursor_rgba[i] = ivfb_get_le32(buf + pos);
            pos += 4U;
        }

        h->mode_raw    = mode_raw;
        h->width       = (width >= IVFB_MIN_WIDTH && width <= IVFB_MAX_WIDTH)
                             ? width : IVFB_DEFAULT_WIDTH;
        h->height      = (height >= IVFB_MIN_HEIGHT && height <= IVFB_MAX_HEIGHT)
                             ? height : IVFB_DEFAULT_HEIGHT;
        h->fmt         = (uint8_t)((packed_meta >> 16) & 0xFFU);
        h->enabled     = (((packed_meta >> 8) & 1U) != 0U) && (h->fmt != IVFB_FMT_OFF);
        h->clut_idx    = (uint8_t)(packed_meta & 0xFFU);
        h->cur_ctl     = cur_ctl & UINT32_C(0x01FFFFFF);
        h->cur_hotspot = cur_hotspot & UINT32_C(0x00001F1F);
        h->cur_pma     = cur_pma;
        h->dirty_seq   = dirty_seq + 1U;

        if (h->vram != NULL) {
            memset(h->vram, 0, VME_IVFB_HEAD_VRAM_SIZE);
        }
        if ((nz_pages > 0U || h->enabled) && !ivfb_ensure_vram(h)) {
            return IVORY_ERR_OOM;
        }
        for (uint32_t i = 0U; i < nz_pages; i++) {
            uint32_t p = ivfb_get_le32(buf + pos);
            pos += 4U;
            memcpy(h->vram + (size_t)p * IVFB_SNAP_PAGE_BYTES,
                   buf + pos, IVFB_SNAP_PAGE_BYTES);
            pos += IVFB_SNAP_PAGE_BYTES;
        }
    }

    return IVORY_OK;
}
