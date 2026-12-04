/*
 * SPDX-License-Identifier: MIT
 *
 * vme_univision.c — Univision UDC-3400 VMEbus Color Graphics Board (Milestone 3a)
 *
 * From-scratch C11 implementation cross-checked against:
 *   - docs/color-graphics-plan.md (Section 5, Milestone 3a)
 *   - genera-original/sys.sct/color/univision.lisp.~249~
 *   - genera-original/sys.sct/color/univision-82786.lisp.~194~
 *   - genera-original/sys.sct/color/imach-common-color.lisp.~32~
 *   - genera-original/sys.sct/color/vme-color.lisp.~130~
 *
 * Zero writable .data/.bss globals; zero OS/SDL headers.
 */

#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

#define UNIVISION_VBLANK_PERIOD_US UINT64_C(16667) /* ~60 Hz vertical sync */
#define UNIVISION_OVL_STRIDE_BYTES 256U            /* 2048 px / 8 bits     */

typedef struct Bt458Dac {
    uint8_t addr;         /* 8-bit auto-incrementing address register           */
    uint8_t sub_idx;      /* 0=R, 1=G, 2=B sub-cycle counter                    */
    uint8_t rmask;        /* CR 0x04 Read Mask (default 0xFF)                   */
    uint8_t bmask;        /* CR 0x05 Blink Mask (default 0x00)                  */
    uint8_t cmd;          /* CR 0x06 Command Reg (default 0x40: RAM_ENABLE=1)   */
    uint8_t test;         /* CR 0x07 Test Reg (default 0x00)                    */
    uint8_t pal[256][3];  /* 256 x RGB main color palette                       */
    uint8_t ovl[4][3];    /* 4 x RGB overlay color palette                      */
} Bt458Dac;

typedef struct UnivisionCard {
    uint32_t  base_addr;
    uint32_t  width;
    uint32_t  height;
    uint8_t   default_bpp;
    uint8_t   irq_level;
    uint8_t   irq_vector;
    uint8_t   _pad;
    uint32_t  status;          /* Low 16 bits; <31:16> always reads 0xC000 */
    uint32_t  control;
    uint32_t  plane_mask;
    uint32_t  dirty_seq;
    uint64_t  vblank_accum_us;
    Bt458Dac  dacs[3];         /* 0=Red (+0x100), 1=Green (+0x110), 2=Blue (+0x120) */
    uint8_t   regs_82786[UNIVISION_REG_82786_SIZE];
    uint8_t  *ovl0;            /* 256 KiB (+0x100000, big-endian bytes) */
    uint8_t  *ovl1;            /* 256 KiB (+0x140000, big-endian bytes) */
    uint8_t  *dlist;           /* 512 KiB (+0x180000, big-endian bytes) */
    uint8_t  *fb;              /* 8 MiB   (+0x800000, big-endian bytes) */
} UnivisionCard;

static void bt458_reset(Bt458Dac *dac) {
    memset(dac, 0, sizeof(*dac));
    dac->rmask = 0xFFU;
    dac->cmd   = UNIVISION_BT458_CMD_RAM_ENABLE;
    for (uint32_t i = 0U; i < 256U; i++) {
        dac->pal[i][0] = (uint8_t)i;
        dac->pal[i][1] = (uint8_t)i;
        dac->pal[i][2] = (uint8_t)i;
    }
}

static uint8_t bt458_read_reg(Bt458Dac *dac, uint32_t reg) {
    switch (reg) {
    case 0U: /* Address register */
        return dac->addr;
    case 1U: { /* Color palette data (auto-increments every 3 RGB reads) */
        uint8_t v = dac->pal[dac->addr][dac->sub_idx];
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return v;
    }
    case 2U: /* Control registers indexed by addr */
        switch (dac->addr) {
        case UNIVISION_BT458_CR_READ_MASK:
            return dac->rmask;
        case UNIVISION_BT458_CR_BLINK_MASK:
            return dac->bmask;
        case UNIVISION_BT458_CR_COMMAND:
            return dac->cmd;
        case UNIVISION_BT458_CR_TEST:
            return dac->test;
        default:
            return 0xFFU;
        }
    case 3U: { /* Overlay palette data (4 entries x 3 RGB) */
        uint8_t v = dac->ovl[dac->addr & 3U][dac->sub_idx];
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return v;
    }
    default:
        return 0xFFU;
    }
}

static bool bt458_write_reg(Bt458Dac *dac, uint32_t reg, uint8_t val) {
    switch (reg) {
    case 0U: /* Address register */
        dac->addr    = val;
        dac->sub_idx = 0U;
        return false;
    case 1U: /* Color palette data */
        dac->pal[dac->addr][dac->sub_idx] = val;
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return true;
    case 2U: /* Control registers (does not auto-increment addr) */
        switch (dac->addr) {
        case UNIVISION_BT458_CR_READ_MASK:
            dac->rmask = val;
            return true;
        case UNIVISION_BT458_CR_BLINK_MASK:
            dac->bmask = val;
            return true;
        case UNIVISION_BT458_CR_COMMAND:
            dac->cmd = val;
            return true;
        case UNIVISION_BT458_CR_TEST:
            dac->test = val;
            return false;
        default:
            return false;
        }
    case 3U: /* Overlay palette data */
        dac->ovl[dac->addr & 3U][dac->sub_idx] = val;
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return true;
    default:
        return false;
    }
}

static void univision_reset_82786(UnivisionCard *card) {
    memset(card->regs_82786, 0, sizeof(card->regs_82786));
    /* Status reg at +0x226 (16-bit BE: [0x26]=hi, [0x27]=lo): POLL bit (#o200) always 1 */
    card->regs_82786[0x27U] = (uint8_t)UNIVISION_82786_STAT_POLL;
}

static uint32_t univision_read_ctrl_reg32(const UnivisionCard *card, uint32_t reg_off) {
    switch (reg_off) {
    case UNIVISION_REG_STATUS:
        return (UNIVISION_BOARD_ID << UNIVISION_STATUS_ID_SHIFT) |
               (card->status & UINT32_C(0x0000FFFF));
    case UNIVISION_REG_INT_VECTOR:
        return (uint32_t)card->irq_vector;
    case UNIVISION_REG_CONTROL:
        return card->control;
    case UNIVISION_REG_PLANE_MASK:
        return card->plane_mask;
    default:
        return 0U;
    }
}

static void univision_write_ctrl_reg32(UnivisionCard *card, uint32_t reg_off, uint32_t wval) {
    switch (reg_off) {
    case UNIVISION_REG_STATUS: {
        uint32_t old_status = card->status;
        uint32_t vblank = old_status & UNIVISION_STATUS_VBLANK;
        if ((wval & UNIVISION_STATUS_VBLANK) != 0U) {
            vblank = 0U; /* Sticky VBLANK: write-1-to-clear (univision.lisp:454-458) */
        }
        const uint32_t rw_mask = UNIVISION_STATUS_INT_ENB |
                                 UNIVISION_STATUS_INT |
                                 UNIVISION_STATUS_VIDEO_ENB |
                                 UNIVISION_STATUS_786_RESET;
        card->status = (wval & rw_mask) | vblank;
        if ((wval & UNIVISION_STATUS_786_RESET) != 0U) {
            univision_reset_82786(card);
        }
        if (((old_status ^ card->status) & UNIVISION_STATUS_VIDEO_ENB) != 0U) {
            card->dirty_seq++;
        }
        break;
    }
    case UNIVISION_REG_INT_VECTOR: {
        uint8_t vec = (uint8_t)(wval & 0xFFU);
        if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            card->irq_vector = vec;
        }
        break;
    }
    case UNIVISION_REG_CONTROL:
        card->control = wval;
        card->dirty_seq++;
        break;
    case UNIVISION_REG_PLANE_MASK:
        card->plane_mask = wval;
        break;
    default:
        break;
    }
}

static bool buf_read_be(const uint8_t *buf, uint32_t buf_size,
                        uint32_t off, uint8_t size, uint32_t *out) {
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }
    if ((uint64_t)off + (uint64_t)size > (uint64_t)buf_size) {
        return false;
    }
    uint32_t v = 0U;
    for (uint8_t i = 0U; i < size; i++) {
        v = (v << 8) | (uint32_t)buf[off + i];
    }
    *out = v;
    return true;
}

static bool buf_write_be(uint8_t *buf, uint32_t buf_size,
                         uint32_t off, uint8_t size, uint32_t val) {
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }
    if ((uint64_t)off + (uint64_t)size > (uint64_t)buf_size) {
        return false;
    }
    for (uint8_t i = 0U; i < size; i++) {
        uint32_t shift = 8U * (uint32_t)(size - 1U - i);
        buf[off + i] = (uint8_t)((val >> shift) & 0xFFU);
    }
    return true;
}

static bool univision_read(void *ctx, uint32_t vme_addr, uint8_t size,
                           uint8_t amod, uint32_t *out) {
    (void)amod;
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || out == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_UNIVISION_WINDOW_SIZE) {
        return false;
    }

    /* Main Framebuffer (+0x800000, 8 MiB) */
    if (off >= UNIVISION_FB_OFFSET) {
        return buf_read_be(card->fb, UNIVISION_FB_SIZE, off - UNIVISION_FB_OFFSET, size, out);
    }

    /* 82786 Display List SRAM (+0x180000, 512 KiB) */
    if (off >= UNIVISION_DLIST_OFFSET && off < (UNIVISION_DLIST_OFFSET + UNIVISION_DLIST_SIZE)) {
        return buf_read_be(card->dlist, UNIVISION_DLIST_SIZE, off - UNIVISION_DLIST_OFFSET, size, out);
    }

    /* Overlay 1 (+0x140000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_1_OFFSET &&
        off < (UNIVISION_OVERLAY_1_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        return buf_read_be(card->ovl1, UNIVISION_OVERLAY_SIZE,
                           off - UNIVISION_OVERLAY_1_OFFSET, size, out);
    }

    /* Overlay 0 (+0x100000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_0_OFFSET &&
        off < (UNIVISION_OVERLAY_0_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        return buf_read_be(card->ovl0, UNIVISION_OVERLAY_SIZE,
                           off - UNIVISION_OVERLAY_0_OFFSET, size, out);
    }

    /* Control / Status / Vector / Plane Mask (+0x000000..+0x00000F) */
    if (off < 0x10U) {
        uint32_t reg_off = off & ~UINT32_C(3);
        uint32_t lane    = off & 3U;
        if (lane + (uint32_t)size > 4U) {
            return false;
        }
        uint32_t word  = univision_read_ctrl_reg32(card, reg_off);
        uint32_t shift = 8U * (4U - (uint32_t)size - lane);
        uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                      : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
        *out = (word >> shift) & mask;
        return true;
    }

    /* Brooktree Bt458 RAMDACs: Red (+0x100), Green (+0x110), Blue (+0x120) */
    if (off >= UNIVISION_REG_RED_LUT && off < (UNIVISION_REG_BLUE_LUT + 0x10U)) {
        uint32_t dac_idx = (off - UNIVISION_REG_RED_LUT) >> 4;
        uint32_t reg     = (off & 0x0FU) >> 2;
        uint8_t  byte_v  = bt458_read_reg(&card->dacs[dac_idx], reg);
        /* Upper byte lanes float HIGH (0xFFFFFF00 | byte) for 0xF01 ramdac-type probe */
        uint32_t mask    = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                        : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
        *out = (UINT32_C(0xFFFFFF00) | (uint32_t)byte_v) & mask;
        return true;
    }

    /* Intel 82786 Registers (+0x000200..+0x00023F) */
    if (off >= UNIVISION_REG_82786_BASE &&
        off < (UNIVISION_REG_82786_BASE + UNIVISION_REG_82786_SIZE)) {
        card->regs_82786[0x27U] |= (uint8_t)UNIVISION_82786_STAT_POLL;
        return buf_read_be(card->regs_82786, UNIVISION_REG_82786_SIZE,
                           off - UNIVISION_REG_82786_BASE, size, out);
    }

    /* Unassigned gaps inside the 16 MiB window read 0 cleanly */
    *out = 0U;
    return true;
}

static bool univision_write(void *ctx, uint32_t vme_addr, uint8_t size,
                            uint8_t amod, uint32_t val) {
    (void)amod;
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_UNIVISION_WINDOW_SIZE) {
        return false;
    }

    /* Main Framebuffer (+0x800000, 8 MiB) with 32-bit plane-mask gating */
    if (off >= UNIVISION_FB_OFFSET) {
        uint32_t fb_off = off - UNIVISION_FB_OFFSET;
        if ((uint64_t)fb_off + (uint64_t)size > (uint64_t)UNIVISION_FB_SIZE) {
            return false;
        }
        uint32_t pm = card->plane_mask;
        for (uint8_t i = 0U; i < size; i++) {
            uint32_t vshift = 8U * (uint32_t)(size - 1U - i);
            uint8_t  new_b  = (uint8_t)((val >> vshift) & 0xFFU);
            uint32_t lane   = (fb_off + (uint32_t)i) & 3U;
            uint8_t  pm_b   = (uint8_t)((pm >> (8U * (3U - lane))) & 0xFFU);
            uint8_t  old_b  = card->fb[fb_off + i];
            card->fb[fb_off + i] = (uint8_t)((old_b & (uint8_t)~pm_b) | (new_b & pm_b));
        }
        card->dirty_seq++;
        return true;
    }

    /* 82786 Display List SRAM (+0x180000, 512 KiB) */
    if (off >= UNIVISION_DLIST_OFFSET && off < (UNIVISION_DLIST_OFFSET + UNIVISION_DLIST_SIZE)) {
        return buf_write_be(card->dlist, UNIVISION_DLIST_SIZE,
                            off - UNIVISION_DLIST_OFFSET, size, val);
    }

    /* Overlay 1 (+0x140000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_1_OFFSET &&
        off < (UNIVISION_OVERLAY_1_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        if (!buf_write_be(card->ovl1, UNIVISION_OVERLAY_SIZE,
                          off - UNIVISION_OVERLAY_1_OFFSET, size, val)) {
            return false;
        }
        card->dirty_seq++;
        return true;
    }

    /* Overlay 0 (+0x100000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_0_OFFSET &&
        off < (UNIVISION_OVERLAY_0_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        if (!buf_write_be(card->ovl0, UNIVISION_OVERLAY_SIZE,
                          off - UNIVISION_OVERLAY_0_OFFSET, size, val)) {
            return false;
        }
        card->dirty_seq++;
        return true;
    }

    /* Control / Status / Vector / Plane Mask (+0x000000..+0x00000F) */
    if (off < 0x10U) {
        uint32_t reg_off = off & ~UINT32_C(3);
        uint32_t lane    = off & 3U;
        if (lane + (uint32_t)size > 4U) {
            return false;
        }
        uint32_t wval = val;
        if (size < 4U) {
            uint32_t shift = 8U * (4U - (uint32_t)size - lane);
            uint32_t mask  = ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U) << shift;
            uint32_t cur   = univision_read_ctrl_reg32(card, reg_off);
            if (reg_off == UNIVISION_REG_STATUS) {
                /* Preserve W1C semantics: do not re-assert VBLANK from existing status */
                cur &= ~UNIVISION_STATUS_VBLANK;
            }
            wval = (cur & ~mask) | ((val << shift) & mask);
        }
        univision_write_ctrl_reg32(card, reg_off, wval);
        return true;
    }

    /* Brooktree Bt458 RAMDACs (+0x100..+0x12F) */
    if (off >= UNIVISION_REG_RED_LUT && off < (UNIVISION_REG_BLUE_LUT + 0x10U)) {
        uint32_t dac_idx = (off - UNIVISION_REG_RED_LUT) >> 4;
        uint32_t reg     = (off & 0x0FU) >> 2;
        if (bt458_write_reg(&card->dacs[dac_idx], reg, (uint8_t)(val & 0xFFU))) {
            card->dirty_seq++;
        }
        return true;
    }

    /* Intel 82786 Registers (+0x000200..+0x00023F) */
    if (off >= UNIVISION_REG_82786_BASE &&
        off < (UNIVISION_REG_82786_BASE + UNIVISION_REG_82786_SIZE)) {
        if (!buf_write_be(card->regs_82786, UNIVISION_REG_82786_SIZE,
                          off - UNIVISION_REG_82786_BASE, size, val)) {
            return false;
        }
        /* Zero-GP Milestone 3a: POLL (#o200) always remains set */
        card->regs_82786[0x27U] |= (uint8_t)UNIVISION_82786_STAT_POLL;
        return true;
    }

    /* Unassigned gaps inside the 16 MiB window ignore writes cleanly */
    return true;
}

static void univision_tick(void *ctx, uint64_t delta_us) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || delta_us == 0U) {
        return;
    }
    card->vblank_accum_us += delta_us;
    if (card->vblank_accum_us >= UNIVISION_VBLANK_PERIOD_US) {
        card->vblank_accum_us %= UNIVISION_VBLANK_PERIOD_US;
        card->status |= UNIVISION_STATUS_VBLANK;
        if ((card->status & UNIVISION_STATUS_INT_ENB) != 0U) {
            card->status |= UNIVISION_STATUS_INT;
        }
    }
}

static void univision_reset(void *ctx) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL) {
        return;
    }
    uint8_t def_vec = (uint8_t)((card->base_addr >> 24) & 0xFFU);
    if (def_vec == 0U || def_vec == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
        def_vec = UNIVISION_DEFAULT_IRQ_VECTOR;
    }
    card->irq_vector      = def_vec;
    card->status          = 0U;
    card->control         = (card->default_bpp == 8U)
                                ? (UNIVISION_CTRL_XMODE | (4U << UNIVISION_CTRL_BUFSEL_SHIFT))
                                : 0U;
    card->plane_mask      = UINT32_C(0xFFFFFFFF);
    card->vblank_accum_us = 0U;
    for (uint32_t i = 0U; i < 3U; i++) {
        bt458_reset(&card->dacs[i]);
    }
    univision_reset_82786(card);
    if (card->ovl0 != NULL) {
        memset(card->ovl0, 0, UNIVISION_OVERLAY_SIZE);
    }
    if (card->ovl1 != NULL) {
        memset(card->ovl1, 0, UNIVISION_OVERLAY_SIZE);
    }
    if (card->dlist != NULL) {
        memset(card->dlist, 0, UNIVISION_DLIST_SIZE);
    }
    if (card->fb != NULL) {
        memset(card->fb, 0, UNIVISION_FB_SIZE);
    }
    card->dirty_seq++;
}

static void univision_destroy(void *ctx) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL) {
        return;
    }
    free(card->ovl0);
    free(card->ovl1);
    free(card->dlist);
    free(card->fb);
    free(card);
}

static uint8_t univision_pending_irq_mask(const void *ctx) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL) {
        return 0U;
    }
    if ((card->status & (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) ==
        (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) {
        return (uint8_t)(1U << (card->irq_level - 1U));
    }
    return 0U;
}

static bool univision_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || level != card->irq_level) {
        return false;
    }
    if ((card->status & (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) !=
        (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) {
        return false;
    }
    card->status &= ~UNIVISION_STATUS_INT;
    if (out_vector != NULL) {
        *out_vector = card->irq_vector;
    }
    return true;
}

static bool univision_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL || out == NULL || head_idx != 0U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->active    = (card->status & UNIVISION_STATUS_VIDEO_ENB) != 0U;
    out->width     = card->width;
    out->height    = card->height;
    out->bpp       = ((card->control & UNIVISION_CTRL_XMODE) != 0U) ? 8U : 32U;
    out->dirty_seq = card->dirty_seq;
    static const char k_label[] = "Univision UDC-3400";
    memcpy(out->label, k_label, sizeof(k_label));
    return true;
}

static bool univision_render_rgba(const void *ctx, uint32_t head_idx,
                                  uint32_t *rgba_out, uint32_t max_pixels) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL || rgba_out == NULL || head_idx != 0U) {
        return false;
    }
    uint32_t w = card->width;
    uint32_t h = card->height;
    if (w == 0U || h == 0U || w > UNIVISION_FB_STRIDE_PIXELS || h > UNIVISION_FB_MAX_HEIGHT) {
        return false;
    }
    uint64_t total = (uint64_t)w * (uint64_t)h;
    if (total > (uint64_t)max_pixels) {
        return false;
    }

    const Bt458Dac *r_dac = &card->dacs[0];
    const Bt458Dac *g_dac = &card->dacs[1];
    const Bt458Dac *b_dac = &card->dacs[2];
    const uint8_t  *fb    = card->fb;
    const uint8_t  *ovl0  = card->ovl0;
    const uint8_t  *ovl1  = card->ovl1;

    if ((card->control & UNIVISION_CTRL_XMODE) != 0U) {
        /* 8-bit indexed mode: Green Bt458 owns full 256xRGB palette + 4xRGB overlays */
        const uint8_t g_ov_mask  = (uint8_t)(g_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const bool    g_ram_en   = (g_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const uint8_t g_rmask    = g_dac->rmask;
        const uint32_t opaque_px = UINT32_C(0xFF000000) |
                                   ((uint32_t)g_dac->ovl[0][0] << 16) |
                                   ((uint32_t)g_dac->ovl[0][1] << 8)  |
                                   (uint32_t)g_dac->ovl[0][2];

        for (uint32_t y = 0U; y < h; y++) {
            const uint8_t *fb_row  = fb + (size_t)y * UNIVISION_FB_STRIDE_PIXELS;
            const uint8_t *ov0_row = ovl0 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
            const uint8_t *ov1_row = ovl1 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
            uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;

            for (uint32_t x = 0U; x < w; x++) {
                uint32_t bshift = 7U - (x & 7U);
                uint32_t bidx   = x >> 3;
                uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                uint8_t  ov     = (uint8_t)(((ov1 << 1) | ov0) & g_ov_mask);

                if (ov != 0U) {
                    dst_row[x] = UINT32_C(0xFF000000) |
                                 ((uint32_t)g_dac->ovl[ov][0] << 16) |
                                 ((uint32_t)g_dac->ovl[ov][1] << 8)  |
                                 (uint32_t)g_dac->ovl[ov][2];
                } else if (!g_ram_en) {
                    dst_row[x] = opaque_px;
                } else {
                    uint8_t pix = (uint8_t)(fb_row[x] & g_rmask);
                    dst_row[x] = UINT32_C(0xFF000000) |
                                 ((uint32_t)g_dac->pal[pix][0] << 16) |
                                 ((uint32_t)g_dac->pal[pix][1] << 8)  |
                                 (uint32_t)g_dac->pal[pix][2];
                }
            }
        }
    } else {
        /* 24/32-bit truecolor mode: pixel word <7:0>=R, <15:8>=G, <23:16>=B (BE: [3]=R,[2]=G,[1]=B) */
        const uint8_t r_ov_mask = (uint8_t)(r_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const uint8_t g_ov_mask = (uint8_t)(g_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const uint8_t b_ov_mask = (uint8_t)(b_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const bool    r_ram_en  = (r_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const bool    g_ram_en  = (g_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const bool    b_ram_en  = (b_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const uint8_t r_rmask   = r_dac->rmask;
        const uint8_t g_rmask   = g_dac->rmask;
        const uint8_t b_rmask   = b_dac->rmask;

        for (uint32_t y = 0U; y < h; y++) {
            const uint8_t *fb_row  = fb + (size_t)y * (size_t)UNIVISION_FB_STRIDE_PIXELS * 4U;
            const uint8_t *ov0_row = ovl0 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
            const uint8_t *ov1_row = ovl1 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
            uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;

            for (uint32_t x = 0U; x < w; x++) {
                uint32_t bshift = 7U - (x & 7U);
                uint32_t bidx   = x >> 3;
                uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                uint8_t  raw_ov = (uint8_t)((ov1 << 1) | ov0);

                const uint8_t *px = fb_row + (size_t)x * 4U;
                uint8_t ov_r = (uint8_t)(raw_ov & r_ov_mask);
                uint8_t ov_g = (uint8_t)(raw_ov & g_ov_mask);
                uint8_t ov_b = (uint8_t)(raw_ov & b_ov_mask);

                uint8_t rr = (ov_r != 0U) ? r_dac->ovl[ov_r][0]
                                          : (r_ram_en ? r_dac->pal[px[3] & r_rmask][0]
                                                      : r_dac->ovl[0][0]);
                uint8_t gg = (ov_g != 0U) ? g_dac->ovl[ov_g][1]
                                          : (g_ram_en ? g_dac->pal[px[2] & g_rmask][1]
                                                      : g_dac->ovl[0][1]);
                uint8_t bb = (ov_b != 0U) ? b_dac->ovl[ov_b][2]
                                          : (b_ram_en ? b_dac->pal[px[1] & b_rmask][2]
                                                      : b_dac->ovl[0][2]);

                dst_row[x] = UINT32_C(0xFF000000) |
                             ((uint32_t)rr << 16) |
                             ((uint32_t)gg << 8)  |
                             (uint32_t)bb;
            }
        }
    }
    return true;
}

static const VmeDeviceOps k_univision_ops = {
    .kind             = VME_CARD_UNIVISION,
    .name             = "Univision UDC-3400",
    .read             = univision_read,
    .write            = univision_write,
    .tick             = univision_tick,
    .reset            = univision_reset,
    .destroy          = univision_destroy,
    .pending_irq_mask = univision_pending_irq_mask,
    .ack_irq          = univision_ack_irq,
    .get_display_info = univision_get_display_info,
    .render_rgba      = univision_render_rgba
};

const VmeDeviceOps *vme_univision_get_ops(void) {
    return &k_univision_ops;
}

IvoryStatus vme_univision_attach(MerlinBoard *board, uint32_t vme_base,
                                 uint32_t width, uint32_t height,
                                 uint8_t default_bpp, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t base = (vme_base != 0U) ? vme_base : VME_UNIVISION_DEFAULT_BASE;
    uint32_t w    = (width != 0U) ? width : UNIVISION_DEFAULT_WIDTH;
    uint32_t h    = (height != 0U) ? height : UNIVISION_DEFAULT_HEIGHT;
    if (w > UNIVISION_FB_STRIDE_PIXELS) {
        w = UNIVISION_FB_STRIDE_PIXELS;
    }
    if (h > UNIVISION_FB_MAX_HEIGHT) {
        h = UNIVISION_FB_MAX_HEIGHT;
    }

    UnivisionCard *card = (UnivisionCard *)calloc(1U, sizeof(UnivisionCard));
    if (card == NULL) {
        return IVORY_ERR_OOM;
    }
    card->ovl0  = (uint8_t *)calloc(1U, UNIVISION_OVERLAY_SIZE);
    card->ovl1  = (uint8_t *)calloc(1U, UNIVISION_OVERLAY_SIZE);
    card->dlist = (uint8_t *)calloc(1U, UNIVISION_DLIST_SIZE);
    card->fb    = (uint8_t *)calloc(1U, UNIVISION_FB_SIZE);
    if (card->ovl0 == NULL || card->ovl1 == NULL || card->dlist == NULL || card->fb == NULL) {
        univision_destroy(card);
        return IVORY_ERR_OOM;
    }

    card->base_addr   = base;
    card->width       = w;
    card->height      = h;
    card->default_bpp = (default_bpp == 8U) ? 8U : 32U;
    card->irq_level   = UNIVISION_DEFAULT_IRQ_LEVEL;
    univision_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_UNIVISION_WINDOW_SIZE,
                                      VME_ASPACE_A32, 0U, card, &k_univision_ops, out_slot);
    if (st != IVORY_OK) {
        univision_destroy(card);
        return st;
    }
    return IVORY_OK;
}

uint32_t vme_univision_set_sync_size(MerlinBoard *board, uint32_t width, uint32_t height) {
    if (board == NULL || board->vme == NULL || width == 0U || height == 0U) {
        return 0U;
    }
    UnivisionCard *card = (UnivisionCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_UNIVISION);
    if (card == NULL) {
        return 0U;
    }
    if (width > UNIVISION_FB_STRIDE_PIXELS) {
        width = UNIVISION_FB_STRIDE_PIXELS;
    }
    if (height > UNIVISION_FB_MAX_HEIGHT) {
        height = UNIVISION_FB_MAX_HEIGHT;
    }
    card->width  = width;
    card->height = height;
    card->dirty_seq++;
    return 1U;
}
