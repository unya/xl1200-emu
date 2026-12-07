/*
 * SPDX-License-Identifier: MIT
 *
 * test_vme_color.c — Unit tests for Univision UDC-3400 (Milestone 3a) and
 *                    IVPV Idle Yield (Wave 1B) VMEbus expansion cards.
 *
 * Verifies:
 *   Univision UDC-3400:
 *     - Board ID 0xC000 probe at 0x90000000 via both polled (0x88000100) and
 *       direct (0xC0000000+ with 0x88000040 = 2) VME cycles.
 *     - 0x59595959 valid-byte-mask framebuffer probe + plane-mask (+0x0C) gating.
 *     - Bt458 ramdac-type floating-high 0xF01 (#o7401) probe via BOTH 32-bit
 *       direct read and 16-bit polled read.
 *     - 8-bit indexed (XMODE=1) compositor: :shuffle :byte direct FB writes,
 *       Green Bt458 RGB LUT ownership (Red/Blue zeroed), rmask masking,
 *       Overlay 0 & Overlay 1 (:shuffle :bit) compositing, and green.cmd<6>=0
 *       opaque overlay fallback (ovl[0]).
 *     - 24/32-bit truecolor (XMODE=0) compositor: :shuffle :none FB writes,
 *       Red/Green/Blue Bt458 LUT mapping, exact 0xFFRRGGBB output + overlays.
 *     - Intel 82786 +0x226 POLL=1, 60 Hz sticky VBLANK (<9>) write-1-to-clear,
 *       and VME IRQ/IACK vector readback (incl. 0x5F vector rejection).
 *     - vme_bus_rebind_ops hot-reload parity for VME_CARD_UNIVISION.
 *   IVPV Idle Yield (Wave 1B):
 *     - PV_REG_MAGIC (0x49565056), PV_REG_VERSION, PV_REG_FEATURES at 0xFE000000.
 *     - PV_REG_IDLE_YIELD write sets & clamps board->pv_idle_yield_us and
 *       increments PV_REG_IDLE_COUNT.
 *     - ivory_cpu_run() breaks out of slice immediately on PV_REG_IDLE_YIELD
 *       without faulting, and vme_bus_rebind_ops works for VME_CARD_IVPV.
 */

#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Local VME & Instruction Helpers                                            *
 * ========================================================================== */

static uint32_t io_read32(MerlinBoard *board, uint32_t pma) {
    IvoryWord w = {0};
    assert(merlin_io_read(board, pma, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return w.q.pointer;
}

static void io_write32(MerlinBoard *board, uint32_t pma, uint32_t val) {
    assert(merlin_io_write(board, pma,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static uint32_t make_polled_am(uint8_t size, bool ia_data, bool mwb) {
    uint32_t siz = (size == 4U) ? 0U : ((uint32_t)size & 3U);
    return (siz << 14) | (ia_data ? (1U << 13) : 0U) | (mwb ? (1U << 12) : 0U);
}

static uint32_t vme_polled_read(MerlinBoard *board, uint32_t vme_addr, uint8_t size) {
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(size, true, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, vme_addr);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                  : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
    return (io_read32(board, MERLIN_VME_POLLED_DATA_PMA) >> shift) & mask;
}

static void vme_polled_write(MerlinBoard *board, uint32_t vme_addr, uint8_t size, uint32_t val) {
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(size, true, false));
    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, val << shift);
    io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, vme_addr);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);
}

static uint32_t vme_direct_pma(uint32_t vme_addr, uint32_t shuffle_mode) {
    return MERLIN_VME_DIRECT_BASE_PMA |
           ((shuffle_mode & 3U) << 28) |
           ((vme_addr & UINT32_C(0x3FFFFFFF)) >> 2);
}

static uint32_t direct_read32(IvoryMem *mem, uint32_t vme_addr, uint32_t shuffle_mode) {
    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(mem, vme_direct_pma(vme_addr, shuffle_mode), &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return w.q.pointer;
}

static void direct_write32(IvoryMem *mem, uint32_t vme_addr, uint32_t shuffle_mode, uint32_t val) {
    assert(ivory_mem_raw_write_pma(mem, vme_direct_pma(vme_addr, shuffle_mode),
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static void bt458_write_ctrl_direct(IvoryMem *mem, uint32_t dac_vme_base,
                                    uint8_t cr_idx, uint8_t val) {
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_ADDR_OFF, VME_SHUFFLE_NONE, cr_idx);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_CTRL_OFF, VME_SHUFFLE_NONE, val);
}

static void bt458_write_pal_entry(IvoryMem *mem, uint32_t dac_vme_base,
                                  uint8_t idx, uint8_t r, uint8_t g, uint8_t b) {
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_ADDR_OFF, VME_SHUFFLE_NONE, idx);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_DATA_OFF, VME_SHUFFLE_NONE, r);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_DATA_OFF, VME_SHUFFLE_NONE, g);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_DATA_OFF, VME_SHUFFLE_NONE, b);
}

static void bt458_write_ovl_entry(IvoryMem *mem, uint32_t dac_vme_base,
                                  uint8_t idx, uint8_t r, uint8_t g, uint8_t b) {
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_ADDR_OFF, VME_SHUFFLE_NONE, idx);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_OVL_OFF, VME_SHUFFLE_NONE, r);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_OVL_OFF, VME_SHUFFLE_NONE, g);
    direct_write32(mem, dac_vme_base + UNIVISION_RAMDAC_OVL_OFF, VME_SHUFFLE_NONE, b);
}

static IvoryWord pack_pair(IvoryCdrCode seq, uint32_t even_hw, uint32_t odd_hw) {
    IvoryWord w;
    w.raw = ((uint64_t)(seq & 3U) << 38) |
            (UINT64_C(0x30) << 32) |
            ((uint64_t)(odd_hw & 0x3FFFFU) << 18) |
            (uint64_t)(even_hw & 0x3FFFFU);
    return w;
}

static uint32_t hw_enc(uint8_t op, uint8_t mode, uint8_t off) {
    return ((uint32_t)op << 10) | ((uint32_t)(mode & 3U) << 8) | (uint32_t)off;
}

/* ========================================================================== *
 * 1. Univision Board ID Probe, 0x59595959 Byte Mask & Plane-Mask Gating      *
 * ========================================================================== */

static void test_univision_probe_and_plane_mask(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    uint32_t slot = 99U;
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 1280U, 1024U, 32U, &slot) == IVORY_OK);
    assert(slot == 0U);

    /* Probe Board ID 0xC000 via POLLED VME read at 0x90000000 */
    uint32_t status_polled = vme_polled_read(board, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_STATUS, 4U);
    assert((status_polled >> UNIVISION_STATUS_ID_SHIFT) == UNIVISION_BOARD_ID);
    uint32_t id16_polled = vme_polled_read(board, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_STATUS, 2U);
    assert(id16_polled == UNIVISION_BOARD_ID);

    /* Probe Board ID 0xC000 via DIRECT VME window with 0x88000040 = 2 (A31:30 = 2 -> 0x80000000+) */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);
    uint32_t status_direct = direct_read32(mem, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_STATUS,
                                           VME_SHUFFLE_NONE);
    assert((status_direct >> UNIVISION_STATUS_ID_SHIFT) == UNIVISION_BOARD_ID);

    /* 0x59595959 valid-byte-mask framebuffer probe (univision.lisp:390-401) */
    const uint32_t fb0 = VME_UNIVISION_DEFAULT_BASE + UNIVISION_FB_OFFSET;
    assert(direct_read32(mem, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_PLANE_MASK,
                         VME_SHUFFLE_NONE) == UINT32_C(0xFFFFFFFF));
    direct_write32(mem, fb0, VME_SHUFFLE_NONE, UINT32_C(0x59595959));
    uint32_t rb = direct_read32(mem, fb0, VME_SHUFFLE_NONE);
    assert(rb == UINT32_C(0x59595959));
    uint32_t valid_byte_mask = 0U;
    for (uint32_t b = 0U; b < 4U; b++) {
        uint8_t bv = (uint8_t)((rb >> (b * 8U)) & 0xFFU);
        if (bv != 0x00U && bv != 0xFFU) {
            valid_byte_mask |= (1U << b);
        }
    }
    assert(valid_byte_mask == 0x0FU);

    /* Plane-mask (+0x0C) write gating: only enabled bits are modified */
    direct_write32(mem, fb0 + 4U, VME_SHUFFLE_NONE, UINT32_C(0x11223344));
    assert(direct_read32(mem, fb0 + 4U, VME_SHUFFLE_NONE) == UINT32_C(0x11223344));

    direct_write32(mem, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_PLANE_MASK,
                   VME_SHUFFLE_NONE, UINT32_C(0x00FF0F0F));
    direct_write32(mem, fb0 + 4U, VME_SHUFFLE_NONE, UINT32_C(0xAABBCCDD));
    /* Expected: (0x11223344 & ~0x00FF0F0F) | (0xAABBCCDD & 0x00FF0F0F) = 0x11BB3C4D */
    assert(direct_read32(mem, fb0 + 4U, VME_SHUFFLE_NONE) == UINT32_C(0x11BB3C4D));

    /* Zero plane mask blocks all changes */
    direct_write32(mem, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_PLANE_MASK,
                   VME_SHUFFLE_NONE, 0U);
    direct_write32(mem, fb0 + 4U, VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
    assert(direct_read32(mem, fb0 + 4U, VME_SHUFFLE_NONE) == UINT32_C(0x11BB3C4D));

    /* Restore full mask and verify writes succeed again */
    direct_write32(mem, VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_PLANE_MASK,
                   VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
    direct_write32(mem, fb0 + 4U, VME_SHUFFLE_NONE, UINT32_C(0xCAFEBABE));
    assert(direct_read32(mem, fb0 + 4U, VME_SHUFFLE_NONE) == UINT32_C(0xCAFEBABE));

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_probe_and_plane_mask\n");
}

/* ========================================================================== *
 * 2. Bt458 ramdac-type Floating-High 0xF01 Probe (32-bit Direct & 16-bit)    *
 * ========================================================================== */

static void test_univision_bt458_ramdac_probe(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 1280U, 1024U, 32U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    static const uint32_t k_dac_bases[3] = {
        VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_RED_LUT,
        VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_GREEN_LUT,
        VME_UNIVISION_DEFAULT_BASE + UNIVISION_REG_BLUE_LUT
    };

    for (size_t d = 0U; d < 3U; d++) {
        uint32_t base = k_dac_bases[d];
        uint32_t addr_reg = base + UNIVISION_RAMDAC_ADDR_OFF;
        uint32_t data_reg = base + UNIVISION_RAMDAC_DATA_OFF;

        /* 1. 32-bit direct ramdac-type probe (imach-common-color.lisp:351-372) */
        direct_write32(mem, addr_reg, VME_SHUFFLE_NONE, 0U);
        for (int i = 0; i < 4; i++) {
            uint32_t r = direct_read32(mem, data_reg, VME_SHUFFLE_NONE);
            assert((r & UINT32_C(0xFFFFFF00)) == UINT32_C(0xFFFFFF00));
        }
        uint32_t dat32 = direct_read32(mem, addr_reg, VME_SHUFFLE_NONE);
        assert(dat32 == UINT32_C(0xFFFFFF01));
        assert((dat32 & 0xFFFU) == 0xF01U); /* #o7401 => :triple */

        /* 2. 16-bit polled ramdac-type probe (low halfword at +2 or aligned +0) */
        vme_polled_write(board, addr_reg + 2U, 2U, 0U);
        for (int i = 0; i < 4; i++) {
            uint32_t r16 = vme_polled_read(board, data_reg + 2U, 2U);
            assert((r16 & 0xFF00U) == 0xFF00U);
        }
        uint32_t dat16 = vme_polled_read(board, addr_reg + 2U, 2U);
        assert(dat16 == 0xFF01U);
        assert((dat16 & 0xFFFU) == 0xF01U); /* #o7401 => :triple */

        /* Aligned 16-bit read at +0 also floats high -> 0xFF01 */
        vme_polled_write(board, addr_reg, 2U, 0U);
        for (int i = 0; i < 4; i++) {
            (void)vme_polled_read(board, data_reg, 2U);
        }
        uint32_t dat16_hi = vme_polled_read(board, addr_reg, 2U);
        assert(dat16_hi == 0xFF01U);
        assert((dat16_hi & 0xFFFU) == 0xF01U);
    }

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_bt458_ramdac_probe\n");
}

/* ========================================================================== *
 * 3. 8-Bit Indexed (XMODE=1) Compositor, Green Bt458, rmask & Overlays       *
 * ========================================================================== */

static void test_univision_8bit_indexed_compositor(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    uint32_t slot = 99U;
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 16U, 4U, 8U, &slot) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base  = VME_UNIVISION_DEFAULT_BASE;
    const uint32_t r_dac = base + UNIVISION_REG_RED_LUT;
    const uint32_t g_dac = base + UNIVISION_REG_GREEN_LUT;
    const uint32_t b_dac = base + UNIVISION_REG_BLUE_LUT;

    /* Enable video & confirm XMODE=1 (8 bpp) */
    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE, UNIVISION_STATUS_VIDEO_ENB);
    VmeDisplayInfo dinfo;
    assert(vme_bus_get_display_info(board->vme, slot, 0U, &dinfo));
    assert(dinfo.active && dinfo.width == 16U && dinfo.height == 4U && dinfo.bpp == 8U);

    /* Zero Red and Blue Bt458 LUTs (matching Genera :triple 8-bit mode), load Green Bt458 RGB */
    for (uint32_t i = 0U; i < 16U; i++) {
        bt458_write_pal_entry(mem, r_dac, (uint8_t)i, 0U, 0U, 0U);
        bt458_write_pal_entry(mem, b_dac, (uint8_t)i, 0U, 0U, 0U);
    }
    bt458_write_pal_entry(mem, g_dac, 1U, 0xAAU, 0x11U, 0x22U);
    bt458_write_pal_entry(mem, g_dac, 2U, 0x33U, 0xBBU, 0x44U);
    bt458_write_pal_entry(mem, g_dac, 3U, 0x55U, 0x66U, 0xCCU);
    bt458_write_pal_entry(mem, g_dac, 5U, 0xF0U, 0x80U, 0x40U);

    /* Load Green Bt458 overlay LUT entries 0..3 */
    bt458_write_ovl_entry(mem, g_dac, 0U, 0x10U, 0x20U, 0x30U); /* opaque fallback */
    bt458_write_ovl_entry(mem, g_dac, 1U, 0xFFU, 0x00U, 0x00U); /* ov0 only */
    bt458_write_ovl_entry(mem, g_dac, 2U, 0x00U, 0xFFU, 0x00U); /* ov1 only */
    bt458_write_ovl_entry(mem, g_dac, 3U, 0xFFU, 0xFFU, 0x00U); /* ov0 | ov1 */

    /* Write 4 sequential 8-bit pixels [1, 2, 3, 5] at row 0 x=0..3 via VME :shuffle :byte */
    uint32_t packed4 = (1U) | (2U << 8) | (3U << 16) | (5U << 24);
    direct_write32(mem, base + UNIVISION_FB_OFFSET, VME_SHUFFLE_BYTES, packed4);
    /* Write pixel [5, 1, 2, 3] at row 1 x=0..3 (stride = 2048 bytes/row) */
    uint32_t packed_r1 = (5U) | (1U << 8) | (2U << 16) | (3U << 24);
    direct_write32(mem, base + UNIVISION_FB_OFFSET + UNIVISION_FB_STRIDE_PIXELS,
                   VME_SHUFFLE_BYTES, packed_r1);

    uint32_t rgba[16U * 4U];
    memset(rgba, 0, sizeof(rgba));
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFAA1122));
    assert(rgba[1] == UINT32_C(0xFF33BB44));
    assert(rgba[2] == UINT32_C(0xFF5566CC));
    assert(rgba[3] == UINT32_C(0xFFF08040));
    assert(rgba[16] == UINT32_C(0xFFF08040)); /* row 1, x=0 */
    assert(rgba[17] == UINT32_C(0xFFAA1122)); /* row 1, x=1 */

    /* Test green.rmask masking: mask 0x03 folds pixel 5 (0b101) -> index 1 */
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_READ_MASK, 0x03U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[3] == UINT32_C(0xFFAA1122));
    assert(rgba[16] == UINT32_C(0xFFAA1122));
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_READ_MASK, 0xFFU);

    /* Write Overlay 0 (x=0, x=2 -> bits 0, 2) & Overlay 1 (x=1, x=2 -> bits 1, 2) via :shuffle :bit */
    direct_write32(mem, base + UNIVISION_OVERLAY_0_OFFSET, VME_SHUFFLE_BITS, (1U << 0) | (1U << 2));
    direct_write32(mem, base + UNIVISION_OVERLAY_1_OFFSET, VME_SHUFFLE_BITS, (1U << 1) | (1U << 2));

    /* Overlays disabled in green.cmd<1:0> (0x40): main FB still shows through */
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, UNIVISION_BT458_CMD_RAM_ENABLE);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFAA1122));
    assert(rgba[1] == UINT32_C(0xFF33BB44));
    assert(rgba[2] == UINT32_C(0xFF5566CC));

    /* Enable Overlay 0 only (cmd = 0x41): x=0 & x=2 take ovl[1]; x=1 & x=3 stay main FB */
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, 0x41U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFFF0000));
    assert(rgba[1] == UINT32_C(0xFF33BB44));
    assert(rgba[2] == UINT32_C(0xFFFF0000));
    assert(rgba[3] == UINT32_C(0xFFF08040));

    /* Enable both Overlay 0 & 1 (cmd = 0x43): x=0->ovl[1], x=1->ovl[2], x=2->ovl[3], x=3->main */
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, 0x43U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFFF0000));
    assert(rgba[1] == UINT32_C(0xFF00FF00));
    assert(rgba[2] == UINT32_C(0xFFFFFF00));
    assert(rgba[3] == UINT32_C(0xFFF08040));

    /* Opaque overlay mode: green.cmd<6> == 0 (cmd = 0x03) -> x=3 (ov==0) falls back to ovl[0]! */
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, 0x03U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFFF0000));
    assert(rgba[1] == UINT32_C(0xFF00FF00));
    assert(rgba[2] == UINT32_C(0xFFFFFF00));
    assert(rgba[3] == UINT32_C(0xFF102030)); /* ovl[0] */

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_8bit_indexed_compositor\n");
}

/* ========================================================================== *
 * 4. 24/32-Bit Truecolor (XMODE=0) Compositor & Per-Channel Bt458 LUTs       *
 * ========================================================================== */

static void test_univision_truecolor_compositor(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    uint32_t slot = 99U;
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 16U, 4U, 32U, &slot) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base  = VME_UNIVISION_DEFAULT_BASE;
    const uint32_t r_dac = base + UNIVISION_REG_RED_LUT;
    const uint32_t g_dac = base + UNIVISION_REG_GREEN_LUT;
    const uint32_t b_dac = base + UNIVISION_REG_BLUE_LUT;

    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE, UNIVISION_STATUS_VIDEO_ENB);
    VmeDisplayInfo dinfo;
    assert(vme_bus_get_display_info(board->vme, slot, 0U, &dinfo));
    assert(dinfo.active && dinfo.bpp == 32U);

    /* Custom per-channel gamma/LUT entries: R[0x12]=0xE1, G[0x34]=0xC2, B[0x56]=0xA3 */
    bt458_write_pal_entry(mem, r_dac, 0x12U, 0xE1U, 0x00U, 0x00U);
    bt458_write_pal_entry(mem, g_dac, 0x34U, 0x00U, 0xC2U, 0x00U);
    bt458_write_pal_entry(mem, b_dac, 0x56U, 0x00U, 0x00U, 0xA3U);

    /* Overlay entries per channel for ov=1 and ov=0 (opaque fallback) */
    bt458_write_ovl_entry(mem, r_dac, 0U, 0x11U, 0x00U, 0x00U);
    bt458_write_ovl_entry(mem, g_dac, 0U, 0x00U, 0x22U, 0x00U);
    bt458_write_ovl_entry(mem, b_dac, 0U, 0x00U, 0x00U, 0x33U);
    bt458_write_ovl_entry(mem, r_dac, 1U, 0xDEU, 0x00U, 0x00U);
    bt458_write_ovl_entry(mem, g_dac, 1U, 0x00U, 0xADU, 0x00U);
    bt458_write_ovl_entry(mem, b_dac, 1U, 0x00U, 0x00U, 0xBEU);

    /* Write 32-bit pixels via :shuffle :none: <7:0>=R, <15:8>=G, <23:16>=B */
    const uint32_t pix0 = UINT32_C(0x00563412);
    const uint32_t pix1 = UINT32_C(0x00030201); /* identity LUT -> R=0x01, G=0x02, B=0x03 */
    direct_write32(mem, base + UNIVISION_FB_OFFSET + 0U, VME_SHUFFLE_NONE, pix0);
    direct_write32(mem, base + UNIVISION_FB_OFFSET + 4U, VME_SHUFFLE_NONE, pix1);

    /* Overlay 0 bit on x=1 only */
    direct_write32(mem, base + UNIVISION_OVERLAY_0_OFFSET, VME_SHUFFLE_BITS, (1U << 1));

    /* Enable overlay plane 0 + palette RAM across all 3 DACs */
    bt458_write_ctrl_direct(mem, r_dac, UNIVISION_BT458_CR_COMMAND, 0x41U);
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, 0x41U);
    bt458_write_ctrl_direct(mem, b_dac, UNIVISION_BT458_CR_COMMAND, 0x41U);

    uint32_t rgba[16U * 4U];
    memset(rgba, 0, sizeof(rgba));
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFFE1C2A3));
    assert(rgba[1] == UINT32_C(0xFFDEADBE));

    /* Disable palette RAM (cmd<6>=0) on all 3 DACs -> x=0 falls back to ovl[0] (0x112233) */
    bt458_write_ctrl_direct(mem, r_dac, UNIVISION_BT458_CR_COMMAND, 0x01U);
    bt458_write_ctrl_direct(mem, g_dac, UNIVISION_BT458_CR_COMMAND, 0x01U);
    bt458_write_ctrl_direct(mem, b_dac, UNIVISION_BT458_CR_COMMAND, 0x01U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 64U));
    assert(rgba[0] == UINT32_C(0xFF112233));
    assert(rgba[1] == UINT32_C(0xFFDEADBE));

    /* Verify vme_univision_set_sync_size updates visible dimensions cleanly */
    assert(vme_univision_set_sync_size(board, 1152U, 880U) == 1U);
    assert(vme_bus_get_display_info(board->vme, slot, 0U, &dinfo));
    assert(dinfo.width == 1152U && dinfo.height == 880U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_truecolor_compositor\n");
}

/* ========================================================================== *
 * 5. Intel 82786 POLL=1, 60 Hz Sticky VBLANK W1C, VME IRQ/IACK & Hot-Reload  *
 * ========================================================================== */

static void test_univision_82786_vblank_irq_and_rebind(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    uint32_t slot = 99U;
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 1280U, 1024U, 32U, &slot) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /* Intel 82786 +0x226 Status: POLL bit (0x0080) always reads 1 even after writes/reset */
    uint32_t st82786 = vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((st82786 & UNIVISION_82786_STAT_POLL) == UNIVISION_82786_STAT_POLL);
    vme_polled_write(board, base + UNIVISION_82786_STATUS, 2U, 0x0000U);
    st82786 = vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((st82786 & UNIVISION_82786_STAT_POLL) == UNIVISION_82786_STAT_POLL);

    /* 786_RESET pulse keeps POLL=1 */
    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE, UNIVISION_STATUS_786_RESET);
    st82786 = vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((st82786 & UNIVISION_82786_STAT_POLL) == UNIVISION_82786_STAT_POLL);

    /* Configure IRQ vector 0x74; verify reserved 0x5F is rejected */
    direct_write32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE, 0x74U);
    assert(direct_read32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE) == 0x74U);
    direct_write32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE, VME_RESERVED_SLAVE_VECTOR);
    assert(direct_read32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE) == 0x74U);

    /* Enable Univision INT_ENB + Merlin-II VME IRQ4 (VIC ICR4 = 0x04 -> local IPL 4) */
    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE,
                   UNIVISION_STATUS_INT_ENB | UNIVISION_STATUS_VIDEO_ENB);
    io_write32(board, MERLIN_VME_VIC_ICR4_PMA, 0x04U);
    io_write32(board, MERLIN_IRQ_REG_PMA, UINT32_C(0x08)); /* vme_hp enable */

    /* Before 16,667 us: VBLANK not yet set, no IRQ pending */
    merlin_tick(board, NULL, 10000U);
    uint32_t st = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((st & UNIVISION_STATUS_VBLANK) == 0U);
    assert((st & UNIVISION_STATUS_INT) == 0U);
    assert(!merlin_irq_asserted(board));

    /* Advance past 16,667 us (60 Hz): sticky VBLANK & INT latch, Merlin vme_hp asserts */
    merlin_tick(board, NULL, 7000U);
    st = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((st & UNIVISION_STATUS_VBLANK) == UNIVISION_STATUS_VBLANK);
    assert((st & UNIVISION_STATUS_INT) == UNIVISION_STATUS_INT);
    assert(merlin_irq_asserted(board));
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x08)) == UINT32_C(0x08));

    /* VME IACK cycle (IA=0, val=8) returns vector 0x74 and clears INT while VBLANK stays sticky */
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(1U, false, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x74U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);
    st = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((st & UNIVISION_STATUS_INT) == 0U);
    assert((st & UNIVISION_STATUS_VBLANK) == UNIVISION_STATUS_VBLANK);

    /* Writing 0 to VBLANK does NOT clear sticky VBLANK; writing 1 clears it */
    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE,
                   UNIVISION_STATUS_INT_ENB | UNIVISION_STATUS_VIDEO_ENB);
    st = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((st & UNIVISION_STATUS_VBLANK) == UNIVISION_STATUS_VBLANK);

    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE,
                   UNIVISION_STATUS_VBLANK | UNIVISION_STATUS_INT_ENB | UNIVISION_STATUS_VIDEO_ENB);
    st = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((st & UNIVISION_STATUS_VBLANK) == 0U);

    /* Hot-reload parity: vme_bus_rebind_ops preserves VME_CARD_UNIVISION ops & state */
    vme_bus_rebind_ops(board->vme);
    VmeSlotInfo sinfo;
    assert(vme_bus_get_slot_info(board->vme, slot, &sinfo));
    assert(sinfo.occupied && sinfo.kind == VME_CARD_UNIVISION);
    assert(direct_read32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE) == 0x74U);
    VmeDisplayInfo dinfo;
    assert(vme_bus_get_display_info(board->vme, slot, 0U, &dinfo));
    assert(dinfo.active && dinfo.width == 1280U && dinfo.height == 1024U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_82786_vblank_irq_and_rebind\n");
}

/* ========================================================================== *
 * 6. IVPV Wave 1B Idle Yield MMIO, Clamping, CPU Early Slice Exit & Rebind   *
 * ========================================================================== */

static void test_ivpv_idle_yield_and_cpu_slice_exit(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
    assert(board != NULL && mem != NULL && cpu != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 8192U, board) == IVORY_OK);

    uint32_t slot = 99U;
    assert(vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &slot) == IVORY_OK);
    assert(slot == 0U);

    /* Window 3 (A31:30 = 3 -> 0xC0000000..0xFFFFFFFF) for IVPV at 0xFE000000 */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, VME_IVPV_DEFAULT_BASE >> 30);

    const uint32_t base = VME_IVPV_DEFAULT_BASE;
    assert(direct_read32(mem, base + PV_REG_MAGIC, VME_SHUFFLE_NONE) == IVPV_MAGIC);
    assert(direct_read32(mem, base + PV_REG_VERSION, VME_SHUFFLE_NONE) == IVPV_VERSION);
    assert((direct_read32(mem, base + PV_REG_FEATURES, VME_SHUFFLE_NONE) & PV_FEAT_IDLE_YIELD) ==
           PV_FEAT_IDLE_YIELD);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 0U);

    /* Also probe via polled VME read */
    assert(vme_polled_read(board, base + PV_REG_MAGIC, 4U) == IVPV_MAGIC);

    /* Write PV_REG_IDLE_YIELD -> sets board->pv_idle_yield_us, clamps [1, 100000], increments count */
    direct_write32(mem, base + PV_REG_IDLE_YIELD, VME_SHUFFLE_NONE, 0U);
    assert(board->pv_idle_yield_us == IVPV_IDLE_MIN_US);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 1U);

    direct_write32(mem, base + PV_REG_IDLE_YIELD, VME_SHUFFLE_NONE, 999999U);
    assert(board->pv_idle_yield_us == IVPV_IDLE_MAX_US);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 2U);

    direct_write32(mem, base + PV_REG_IDLE_YIELD, VME_SHUFFLE_NONE, 12345U);
    assert(board->pv_idle_yield_us == 12345U);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 3U);

    /* Clear before CPU slice-exit micro-test */
    board->pv_idle_yield_us = 0U;

    /*
     * Narrow micro-unit test of CPU slice-exit contract:
     *   0xF8001000: fullword constant DTP_PHYSICAL_ADDRESS (direct PMA of PV_REG_IDLE_YIELD)
     *   0xF8001001: fullword constant DTP_FIXNUM 16000
     *   0xF8001002: even = OP_MEMORY_WRITE(SP, 0), odd = OP_NO_OP
     *   0xF8001003..0xF8001010: OP_NO_OP pairs
     */
    const uint32_t code_pma = UINT32_C(0x00001000);
    const uint32_t code_vma = IVORY_VMA_EQUALS_PMA_BASE + code_pma;
    const uint32_t yield_pma = vme_direct_pma(base + PV_REG_IDLE_YIELD, VME_SHUFFLE_NONE);

    mem->ram[code_pma + 0U] = ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, yield_pma);
    mem->ram[code_pma + 1U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 16000U);
    mem->ram[code_pma + 2U] = pack_pair(IVORY_CDR_NEXT,
                                        hw_enc(OP_MEMORY_WRITE, IVORY_ADDR_SP, 0U),
                                        hw_enc(OP_NO_OP, 0U, 0U));
    for (uint32_t i = 3U; i <= 16U; i++) {
        mem->ram[code_pma + i] = pack_pair(IVORY_CDR_NEXT,
                                           hw_enc(OP_NO_OP, 0U, 0U),
                                           hw_enc(OP_NO_OP, 0U, 0U));
    }

    ivory_cpu_init(cpu, mem);
    ivory_cpu_reset(cpu, code_vma);
    /* Run with large step budget (1000): must break out immediately after OP_MEMORY_WRITE! */
    IvoryStatus st = ivory_cpu_run(cpu, 1000U, 0U, false);
    assert(st == IVORY_OK);
    assert(!cpu->halted);
    assert(board->pv_idle_yield_us == 16000U);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 4U);
    assert(cpu->instr_count == 3U);

    /* Clearing pv_idle_yield_us allows subsequent instructions to run cleanly without faulting */
    board->pv_idle_yield_us = 0U;
    st = ivory_cpu_run(cpu, 5U, 0U, false);
    assert(st == IVORY_OK);
    assert(!cpu->halted);
    assert(cpu->instr_count == 8U);

    /* Hot-reload parity: vme_bus_rebind_ops preserves VME_CARD_IVPV ops & state */
    vme_bus_rebind_ops(board->vme);
    VmeSlotInfo sinfo;
    assert(vme_bus_get_slot_info(board->vme, slot, &sinfo));
    assert(sinfo.occupied && sinfo.kind == VME_CARD_IVPV);
    assert(direct_read32(mem, base + PV_REG_MAGIC, VME_SHUFFLE_NONE) == IVPV_MAGIC);
    assert(direct_read32(mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 4U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(cpu);
    free(mem);
    free(board);
    printf("PASS: test_ivpv_idle_yield_and_cpu_slice_exit\n");
}

/* ========================================================================== *
 * 7. Intel 82786 GP & DP Helpers for Univision UDC-3400 (Milestone 3b)       *
 * ========================================================================== */

#define GP_DLIST_BASE        UINT32_C(0x280000)
#define GP_FB_BASE           UINT32_C(0x000000)
#define GP_OVL0_BASE         UINT32_C(0x200000)
#define GP_OVL1_BASE         UINT32_C(0x240000)

#define GP_GSTAT_POLL        UINT16_C(0x0080)
#define GP_GSTAT_ILL_OP      UINT16_C(0x0040)
#define GP_GSTAT_GINT        UINT16_C(0x0020)
#define GP_GSTAT_GPSC        UINT16_C(0x0010)
#define GP_GSTAT_GBCOV       UINT16_C(0x0008)
#define GP_GSTAT_GBMOV       UINT16_C(0x0004)

#define GP_OP_WORD(op, halt) ((uint16_t)(((uint16_t)(op) << 8) | ((halt) ? 1U : 0U)))

typedef struct GpListBuilder {
    uint16_t words[2048];
    uint32_t count;
} GpListBuilder;

static void gpb_emit(GpListBuilder *b, uint16_t w) {
    assert(b->count < 2048U);
    b->words[b->count++] = w;
}

static void gpb_emit_addr(GpListBuilder *b, uint32_t addr22) {
    gpb_emit(b, (uint16_t)(addr22 & 0xFFFFU));
    gpb_emit(b, (uint16_t)((addr22 >> 16) & 0x3FU));
}

/*
 * Write halfword array into Display List SRAM (+0x180000) using Genera's
 * 32-bit :shuffle :none layout with (logxor index 1) halfword placement:
 *   even index (2k)   -> bits <31:16> (BE bytes 0..1)
 *   odd  index (2k+1) -> bits <15:0>  (BE bytes 2..3)
 */
static void gp_upload_dlist_words(IvoryMem *mem, uint32_t vme_base,
                                  uint32_t dl_byte_off, const uint16_t *words,
                                  uint32_t nwords) {
    assert((dl_byte_off & 3U) == 0U);
    for (uint32_t i = 0U; i < nwords; i += 2U) {
        uint16_t w_even = words[i];
        uint16_t w_odd  = (i + 1U < nwords) ? words[i + 1U] : 0U;
        uint32_t packed = ((uint32_t)w_even << 16) | (uint32_t)w_odd;
        direct_write32(mem, vme_base + UNIVISION_DLIST_OFFSET + dl_byte_off + (i * 2U),
                       VME_SHUFFLE_NONE, packed);
    }
}

static uint16_t gp_read_dlist_word(MerlinBoard *board, uint32_t vme_base, uint32_t dl_byte_off) {
    return (uint16_t)vme_polled_read(board, vme_base + UNIVISION_DLIST_OFFSET + dl_byte_off, 2U);
}

static void gp_kick(MerlinBoard *board, uint32_t vme_base, uint32_t start_addr22) {
    vme_polled_write(board, vme_base + UNIVISION_82786_LINK_L, 2U, start_addr22 & 0xFFFFU);
    vme_polled_write(board, vme_base + UNIVISION_82786_LINK_H, 2U, (start_addr22 >> 16) & 0x3FU);
    vme_polled_write(board, vme_base + UNIVISION_82786_OPCODE, 2U, GP_OP_WORD(0x02U, false));
}

static uint8_t fb8_get(MerlinBoard *board, uint32_t vme_base, uint32_t x, uint32_t y) {
    uint32_t off = y * UNIVISION_FB_STRIDE_PIXELS + x;
    return (uint8_t)vme_polled_read(board, vme_base + UNIVISION_FB_OFFSET + off, 1U);
}

static void fb8_set(MerlinBoard *board, uint32_t vme_base, uint32_t x, uint32_t y, uint8_t val) {
    uint32_t off = y * UNIVISION_FB_STRIDE_PIXELS + x;
    vme_polled_write(board, vme_base + UNIVISION_FB_OFFSET + off, 1U, val);
}

static uint8_t ovl_get_bit(MerlinBoard *board, uint32_t vme_base, uint32_t ovl_off,
                           uint32_t x, uint32_t y) {
    uint32_t byte_off = y * 256U + (x >> 3);
    uint8_t  b = (uint8_t)vme_polled_read(board, vme_base + ovl_off + byte_off, 1U);
    return (uint8_t)((b >> (7U - (x & 7U))) & 1U);
}

static void ovl_set_bit(MerlinBoard *board, uint32_t vme_base, uint32_t ovl_off,
                        uint32_t x, uint32_t y, uint8_t bit) {
    uint32_t byte_off = y * 256U + (x >> 3);
    uint8_t  b = (uint8_t)vme_polled_read(board, vme_base + ovl_off + byte_off, 1U);
    uint8_t  m = (uint8_t)(1U << (7U - (x & 7U)));
    b = bit ? (uint8_t)(b | m) : (uint8_t)(b & ~m);
    vme_polled_write(board, vme_base + ovl_off + byte_off, 1U, b);
}

static void gpb_define_fb8(GpListBuilder *b) {
    gpb_emit(b, GP_OP_WORD(0x1AU, false)); /* DEFINE_BITMAP */
    gpb_emit_addr(b, GP_FB_BASE);
    gpb_emit(b, 2047U); /* xmax = 2048 - 1 */
    gpb_emit(b, 1023U); /* ymax = 1024 - 1 */
    gpb_emit(b, 8U);    /* 8 bpp */
}

/* ========================================================================== *
 * 8. 82786 GP: Clipping, ROPs, Masking, Textures (Opaque & Transparent)      *
 * ========================================================================== */

static void test_univision_gp_state_clip_rop_texture(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 64U, 64U, 8U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /* Pre-seed sentinel pixel values outside clip and under ROP/texture tests */
    fb8_set(board, base, 9U, 10U, 0x77U);  /* outside clip left */
    fb8_set(board, base, 21U, 10U, 0x88U); /* outside clip right */
    fb8_set(board, base, 18U, 9U, 0x99U);  /* outside clip top */
    fb8_set(board, base, 18U, 21U, 0x66U); /* outside clip bottom */

    /* ROP test pixels at y=12, x=10..16 initialized to 0xA5 (x=16 -> 0x33 for NOT_SRC) */
    for (uint32_t x = 10U; x <= 15U; x++) {
        fb8_set(board, base, x, 12U, 0xA5U);
    }
    fb8_set(board, base, 16U, 12U, 0x33U);
    /* Texture test rows y=14 (opaque) and y=15 (transparent) initialized to 0x33 */
    for (uint32_t x = 10U; x <= 17U; x++) {
        fb8_set(board, base, x, 14U, 0x33U);
        fb8_set(board, base, x, 15U, 0x33U);
    }

    GpListBuilder b;
    b.count = 0U;
    gpb_define_fb8(&b);

    /* DEFINE_CLIP_RECTANGLE (10,10)..(20,20) */
    gpb_emit(&b, GP_OP_WORD(0x46U, false));
    gpb_emit(&b, 10U);
    gpb_emit(&b, 10U);
    gpb_emit(&b, 20U);
    gpb_emit(&b, 20U);

    /* DEFINE_COLORS fg=0x5A, bg=0x11 */
    gpb_emit(&b, GP_OP_WORD(0x3DU, false));
    gpb_emit(&b, 0x5A5AU);
    gpb_emit(&b, 0x1111U);

    /* DEFINE_MASK_AND_BOOLEAN mask=0xFF, ROP=SRC (0x5) */
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU);
    gpb_emit(&b, 0x0005U);

    /* Draw line crossing clip left->right at y=10: (8,10) -> (22,10) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false)); /* MOVE (8,10) */
    gpb_emit(&b, 8U);
    gpb_emit(&b, 10U);
    gpb_emit(&b, GP_OP_WORD(0x54U, false)); /* DRAW_LINE dx=14, dy=0 */
    gpb_emit(&b, 14U);
    gpb_emit(&b, 0U);

    /* Draw vertical line crossing clip top->bottom at x=18: (18,8) -> (18,22) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 18U);
    gpb_emit(&b, 8U);
    gpb_emit(&b, GP_OP_WORD(0x54U, false));
    gpb_emit(&b, 0U);
    gpb_emit(&b, 14U);

    /* ROP tests on y=12 with dst=0xA5, fg=0x5A:
     *   x=10: SRC (0x5)        -> 0x5A
     *   x=11: XOR (0x6)        -> 0xA5 ^ 0x5A = 0xFF
     *   x=12: OR  (0x7)        -> 0xA5 | 0x5A = 0xFF
     *   x=13: AND (0x1)        -> 0xA5 & 0x5A = 0x00
     *   x=14: NOT_DST (0xC)    -> ~0xA5 = 0x5A
     *   x=15: SRC w/ mask=0x0F -> (0xA5 & 0xF0) | (0x5A & 0x0F) = 0xAA
     */
    const uint16_t rops[5] = { 0x5U, 0x6U, 0x7U, 0x1U, 0xCU };
    for (uint32_t i = 0U; i < 5U; i++) {
        gpb_emit(&b, GP_OP_WORD(0x41U, false));
        gpb_emit(&b, 0xFFFFU);
        gpb_emit(&b, rops[i]);
        gpb_emit(&b, GP_OP_WORD(0x4FU, false));
        gpb_emit(&b, (uint16_t)(10U + i));
        gpb_emit(&b, 12U);
        gpb_emit(&b, GP_OP_WORD(0x53U, false)); /* DRAW_POINT (0,0) */
        gpb_emit(&b, 0U);
        gpb_emit(&b, 0U);
    }
    /* x=15: mask=0x0F0F, SRC */
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0x0F0FU);
    gpb_emit(&b, 0x0005U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 15U);
    gpb_emit(&b, 12U);
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 0U);
    gpb_emit(&b, 0U);

    /* x=16: mask=0xFFFF, NOT_SRC (0xA) on dst=0x33, fg=0x5A -> ~0x5A = 0xA5 */
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU);
    gpb_emit(&b, 0x000AU);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 16U);
    gpb_emit(&b, 12U);
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 0U);
    gpb_emit(&b, 0U);

    /* Restore mask=0xFFFF, SRC */
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU);
    gpb_emit(&b, 0x0005U);

    /* DEFINE_TEXTURE_OPAQUE (0x06) pattern=0xAAAA (MSB=1,0,1,0...) on line y=14 x=10..17 */
    gpb_emit(&b, GP_OP_WORD(0x06U, false));
    gpb_emit(&b, 0xAAAAU);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 10U);
    gpb_emit(&b, 14U);
    gpb_emit(&b, GP_OP_WORD(0x54U, false));
    gpb_emit(&b, 7U);
    gpb_emit(&b, 0U);

    /* DEFINE_TEXTURE_TRANSPARENT (0x07) pattern=0xAAAA on line y=15 x=10..17 */
    gpb_emit(&b, GP_OP_WORD(0x07U, false));
    gpb_emit(&b, 0xAAAAU);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 10U);
    gpb_emit(&b, 15U);
    gpb_emit(&b, GP_OP_WORD(0x54U, false));
    gpb_emit(&b, 7U);
    gpb_emit(&b, 0U);

    /* Halt cleanly via halt-noop (0x0301) */
    gpb_emit(&b, GP_OP_WORD(0x03U, true));

    gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
    gp_kick(board, base, GP_DLIST_BASE);

    uint16_t gstat = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((gstat & GP_GSTAT_POLL) != 0U);
    assert((gstat & GP_GSTAT_ILL_OP) == 0U);
    assert((gstat & GP_GSTAT_GBMOV) != 0U); /* Clip boundary was crossed */

    /* Verify out-of-clip sentinels completely untouched! */
    assert(fb8_get(board, base, 9U, 10U) == 0x77U);
    assert(fb8_get(board, base, 21U, 10U) == 0x88U);
    assert(fb8_get(board, base, 18U, 9U) == 0x99U);
    assert(fb8_get(board, base, 18U, 21U) == 0x66U);
    /* Verify inside-clip pixels drawn */
    assert(fb8_get(board, base, 10U, 10U) == 0x5AU);
    assert(fb8_get(board, base, 20U, 10U) == 0x5AU);
    assert(fb8_get(board, base, 18U, 10U) == 0x5AU);
    assert(fb8_get(board, base, 18U, 20U) == 0x5AU);

    /* Verify ROP & mask results at y=12 */
    assert(fb8_get(board, base, 10U, 12U) == 0x5AU); /* SRC */
    assert(fb8_get(board, base, 11U, 12U) == 0xFFU); /* XOR */
    assert(fb8_get(board, base, 12U, 12U) == 0xFFU); /* OR */
    assert(fb8_get(board, base, 13U, 12U) == 0x00U); /* AND */
    assert(fb8_get(board, base, 14U, 12U) == 0x5AU); /* NOT_DST */
    assert(fb8_get(board, base, 15U, 12U) == 0xAAU); /* SRC w/ mask 0x0F */
    assert(fb8_get(board, base, 16U, 12U) == 0xA5U); /* NOT_SRC */

    /* Verify Opaque texture (fg=0x5A, bg=0x11) vs Transparent texture (fg=0x5A, untouched=0x33) */
    for (uint32_t i = 0U; i < 8U; i++) {
        uint8_t exp_op = ((i & 1U) == 0U) ? 0x5AU : 0x11U;
        uint8_t exp_tr = ((i & 1U) == 0U) ? 0x5AU : 0x33U;
        assert(fb8_get(board, base, 10U + i, 14U) == exp_op);
        assert(fb8_get(board, base, 10U + i, 15U) == exp_tr);
    }

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_gp_state_clip_rop_texture\n");
}

/* ========================================================================== *
 * 9. 82786 GP: All Geometric Primitives                                      *
 * ========================================================================== */

static void test_univision_gp_drawing_primitives(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 128U, 128U, 8U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /* Put auxiliary arrays in Display List SRAM starting at offset 0x4000 */
    const uint32_t aux_off = UINT32_C(0x4000);
    const uint32_t aux_addr = GP_DLIST_BASE + aux_off;

    /* Incremental points array (aux + 0x00): 4 nibbles: (+1,0)=0x4, (0,+1)=0x1, (-1,0)=0x8, (0,-1)=0x2 */
    const uint16_t incr_arr[2] = { (uint16_t)(0x4U | (0x1U << 4) | (0x8U << 8) | (0x2U << 12)), 0U };
    gp_upload_dlist_words(mem, base, aux_off + 0x00U, incr_arr, 2U);

    /* Polygon array (aux + 0x10): 2 delta segments (dx=6,dy=0), (dx=0,dy=4) -> closes back to start */
    const uint16_t poly_arr[4] = { 6U, 0U, 0U, 4U };
    gp_upload_dlist_words(mem, base, aux_off + 0x10U, poly_arr, 4U);

    /* Polyline array (aux + 0x20): 2 delta segments (dx=4,dy=0), (dx=0,dy=3) -> stays open */
    const uint16_t pline_arr[4] = { 4U, 0U, 0U, 3U };
    gp_upload_dlist_words(mem, base, aux_off + 0x20U, pline_arr, 4U);

    /* Scan lines array (aux + 0x30): 2 triples (dx,dy,deltax): (0,0,4) and (1,1,2) */
    const uint16_t scan_arr[6] = { 0U, 0U, 4U, 1U, 1U, 2U };
    gp_upload_dlist_words(mem, base, aux_off + 0x30U, scan_arr, 6U);

    GpListBuilder b;
    b.count = 0U;
    gpb_define_fb8(&b);

    /* Use XOR (0x6) with fg=0xEE to prove ZERO double-drawn corners/vertices/circle pixels! */
    gpb_emit(&b, GP_OP_WORD(0x3DU, false)); /* DEFINE_COLORS fg=0xEE */
    gpb_emit(&b, 0xEEEEU);
    gpb_emit(&b, 0x0000U);
    gpb_emit(&b, GP_OP_WORD(0x41U, false)); /* DEFINE_MASK_AND_BOOLEAN mask=0xFF, XOR=6 */
    gpb_emit(&b, 0xFFFFU);
    gpb_emit(&b, 0x0006U);

    /* 1. MOVE (2,2) + RELATIVE_MOVE (+3,+4) -> (5,6), DRAW_POINT (+1,+1) -> (6,7) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 2U); gpb_emit(&b, 2U);
    gpb_emit(&b, GP_OP_WORD(0x52U, false));
    gpb_emit(&b, 3U); gpb_emit(&b, 4U);
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 1U); gpb_emit(&b, 1U);

    /* 2. DRAW_INCREMENTAL_POINTS from (20,5): plots (21,5), (21,6), (20,6), (20,5) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 20U); gpb_emit(&b, 5U);
    gpb_emit(&b, GP_OP_WORD(0xB4U, false));
    gpb_emit_addr(&b, aux_addr + 0x00U);
    gpb_emit(&b, 4U);

    /* 3. DRAW_RECTANGLE at (30,5) dx=5, dy=4 (XOR proves corners drawn exactly once!) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 30U); gpb_emit(&b, 5U);
    gpb_emit(&b, GP_OP_WORD(0x58U, false));
    gpb_emit(&b, 5U); gpb_emit(&b, 4U);

    /* 4. DRAW_POLYGON at (45,5): triangle (45,5)->(51,5)->(51,9)->(45,5) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 45U); gpb_emit(&b, 5U);
    gpb_emit(&b, GP_OP_WORD(0x73U, false));
    gpb_emit_addr(&b, aux_addr + 0x10U);
    gpb_emit(&b, 2U);

    /* 5. DRAW_POLYLINE at (60,5): (60,5)->(64,5)->(64,8) (open) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 60U); gpb_emit(&b, 5U);
    gpb_emit(&b, GP_OP_WORD(0x74U, false));
    gpb_emit_addr(&b, aux_addr + 0x20U);
    gpb_emit(&b, 2U);

    /* 6. DRAW_CIRCLE at center (20,30), radius=6 (XOR proves zero duplicate octant joins!) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 20U); gpb_emit(&b, 30U);
    gpb_emit(&b, GP_OP_WORD(0x8EU, false));
    gpb_emit(&b, 6U);

    /* 7. ARC_INCLUSION at (45,30), r=6, delta rect [0..6, -6..0] (top-right quadrant only) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 45U); gpb_emit(&b, 30U);
    gpb_emit(&b, GP_OP_WORD(0x69U, false));
    gpb_emit(&b, 0U); gpb_emit(&b, (uint16_t)(int16_t)-6);
    gpb_emit(&b, 6U); gpb_emit(&b, 0U);
    gpb_emit(&b, 6U);

    /* 8. ARC_EXCLUSION at (70,30), r=6, delta rect [0..6, -6..0] (all EXCEPT top-right quadrant) */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 70U); gpb_emit(&b, 30U);
    gpb_emit(&b, GP_OP_WORD(0x68U, false));
    gpb_emit(&b, 0U); gpb_emit(&b, (uint16_t)(int16_t)-6);
    gpb_emit(&b, 6U); gpb_emit(&b, 0U);
    gpb_emit(&b, 6U);

    /* 9. SCAN_LINES at (10,50): row 50 x=10..14, row 51 x=11..13 */
    gpb_emit(&b, GP_OP_WORD(0x41U, false)); /* SRC */
    gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 10U); gpb_emit(&b, 50U);
    gpb_emit(&b, GP_OP_WORD(0xBAU, false));
    gpb_emit_addr(&b, aux_addr + 0x30U);
    gpb_emit(&b, 2U);

    gpb_emit(&b, GP_OP_WORD(0x03U, true)); /* halt-noop */

    gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
    gp_kick(board, base, GP_DLIST_BASE);

    uint16_t gstat = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((gstat & GP_GSTAT_POLL) != 0U && (gstat & GP_GSTAT_ILL_OP) == 0U);

    /* 1. DRAW_POINT at (6,7) */
    assert(fb8_get(board, base, 6U, 7U) == 0xEEU);
    assert(fb8_get(board, base, 5U, 6U) == 0x00U);

    /* 2. DRAW_INCREMENTAL_POINTS 2x2 ring at (20..21, 5..6) */
    assert(fb8_get(board, base, 21U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 21U, 6U) == 0xEEU);
    assert(fb8_get(board, base, 20U, 6U) == 0xEEU);
    assert(fb8_get(board, base, 20U, 5U) == 0xEEU);

    /* 3. DRAW_RECTANGLE corners & edges (under XOR, double-draw would be 0x00!) */
    assert(fb8_get(board, base, 30U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 35U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 35U, 9U) == 0xEEU);
    assert(fb8_get(board, base, 30U, 9U) == 0xEEU);
    assert(fb8_get(board, base, 32U, 7U) == 0x00U); /* interior empty */

    /* 4. DRAW_POLYGON vertices (45,5), (51,5), (51,9) all 0xEE (no double-drawn vertices) */
    assert(fb8_get(board, base, 45U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 51U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 51U, 9U) == 0xEEU);
    assert(fb8_get(board, base, 48U, 7U) == 0xEEU); /* closing hypotenuse midpoint */

    /* 5. DRAW_POLYLINE open: (60,5), (64,5), (64,8) drawn; hypotenuse (62,6) NOT drawn */
    assert(fb8_get(board, base, 60U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 64U, 5U) == 0xEEU);
    assert(fb8_get(board, base, 64U, 8U) == 0xEEU);
    assert(fb8_get(board, base, 62U, 6U) == 0x00U);

    /* 6. DRAW_CIRCLE cardinal points at (20,30) r=6 */
    assert(fb8_get(board, base, 26U, 30U) == 0xEEU);
    assert(fb8_get(board, base, 14U, 30U) == 0xEEU);
    assert(fb8_get(board, base, 20U, 24U) == 0xEEU);
    assert(fb8_get(board, base, 20U, 36U) == 0xEEU);
    assert(fb8_get(board, base, 20U, 30U) == 0x00U); /* center untouched */

    /* 7. ARC_INCLUSION at (45,30): top-right drawn, bottom-left NOT drawn */
    assert(fb8_get(board, base, 51U, 30U) == 0xEEU); /* (+6, 0) in rect */
    assert(fb8_get(board, base, 45U, 24U) == 0xEEU); /* (0, -6) in rect */
    assert(fb8_get(board, base, 39U, 30U) == 0x00U); /* (-6, 0) excluded */
    assert(fb8_get(board, base, 45U, 36U) == 0x00U); /* (0, +6) excluded */

    /* 8. ARC_EXCLUSION at (70,30): top-right NOT drawn, bottom-left drawn */
    assert(fb8_get(board, base, 76U, 30U) == 0x00U); /* (+6, 0) excluded */
    assert(fb8_get(board, base, 70U, 24U) == 0x00U); /* (0, -6) excluded */
    assert(fb8_get(board, base, 64U, 30U) == 0xEEU); /* (-6, 0) drawn */
    assert(fb8_get(board, base, 70U, 36U) == 0xEEU); /* (0, +6) drawn */

    /* 9. SCAN_LINES */
    for (uint32_t x = 10U; x <= 14U; x++) {
        assert(fb8_get(board, base, x, 50U) == 0xEEU);
    }
    assert(fb8_get(board, base, 9U, 50U) == 0x00U);
    assert(fb8_get(board, base, 15U, 50U) == 0x00U);
    assert(fb8_get(board, base, 10U, 51U) == 0x00U);
    for (uint32_t x = 11U; x <= 13U; x++) {
        assert(fb8_get(board, base, x, 51U) == 0xEEU);
    }
    assert(fb8_get(board, base, 14U, 51U) == 0x00U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_gp_drawing_primitives\n");
}

/* ========================================================================== *
 * 10. 82786 GP: BITBLT_WITHIN_BITMAP (All 4 Overlaps) & BITBLT_BETWEEN       *
 * ========================================================================== */

static void test_univision_gp_bitblt_within_and_between(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 128U, 128U, 8U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /* Helper: test all 4 overlapping shift directions of a unique 4x4 block */
    static const int32_t k_shifts[4][2] = {
        {  2,  0 }, /* Right overlap */
        { -2,  0 }, /* Left overlap */
        {  2,  2 }, /* Down-Right overlap */
        { -2, -2 }  /* Up-Left overlap */
    };

    for (size_t dir = 0U; dir < 4U; dir++) {
        const uint32_t sx = 20U;
        const uint32_t sy = 20U;
        const uint32_t dx = (uint32_t)((int32_t)sx + k_shifts[dir][0]);
        const uint32_t dy = (uint32_t)((int32_t)sy + k_shifts[dir][1]);

        /* Clear 16x16 work area and paint unique 4x4 pattern at (sx, sy) */
        for (uint32_t y = 12U; y < 32U; y++) {
            for (uint32_t x = 12U; x < 32U; x++) {
                fb8_set(board, base, x, y, 0U);
            }
        }
        for (uint32_t r = 0U; r < 4U; r++) {
            for (uint32_t c = 0U; c < 4U; c++) {
                fb8_set(board, base, sx + c, sy + r, (uint8_t)(0x10U + r * 4U + c));
            }
        }

        GpListBuilder b;
        b.count = 0U;
        gpb_define_fb8(&b);
        gpb_emit(&b, GP_OP_WORD(0x41U, false));
        gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U); /* SRC */
        gpb_emit(&b, GP_OP_WORD(0x4FU, false));      /* MOVE (dx, dy) */
        gpb_emit(&b, (uint16_t)dx); gpb_emit(&b, (uint16_t)dy);
        gpb_emit(&b, GP_OP_WORD(0x64U, false));      /* BITBLT_WITHIN_BITMAP */
        gpb_emit(&b, (uint16_t)sx); gpb_emit(&b, (uint16_t)sy);
        gpb_emit(&b, 3U); gpb_emit(&b, 3U);          /* width-1=3, height-1=3 (4x4) */
        gpb_emit(&b, GP_OP_WORD(0x03U, true));

        gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
        gp_kick(board, base, GP_DLIST_BASE);

        for (uint32_t r = 0U; r < 4U; r++) {
            for (uint32_t c = 0U; c < 4U; c++) {
                uint8_t exp = (uint8_t)(0x10U + r * 4U + c);
                assert(fb8_get(board, base, dx + c, dy + r) == exp);
            }
        }
    }

    /* BITBLT_BETWEEN_BITMAPS (0xAE):
     *   (a) Copy 4x2 8bpp sprite from Display List SRAM (0x290000, width=8) -> Main FB (50, 50)
     *   (b) Copy 8x2 1bpp pattern from Overlay 0 (0x200000) -> Overlay 1 (0x240000)
     */
    const uint32_t src_bm_off = UINT32_C(0x10000);
    const uint32_t src_bm_addr = GP_DLIST_BASE + src_bm_off;
    /* 8 pixels/row (4 words/row) x 2 rows */
    const uint16_t sprite_words[8] = {
        0x1122U, 0x3344U, 0x0000U, 0x0000U,
        0x5566U, 0x7788U, 0x0000U, 0x0000U
    };
    gp_upload_dlist_words(mem, base, src_bm_off, sprite_words, 8U);

    /* Seed Overlay 0 at (8..15, 2..3) with diagonal bits */
    ovl_set_bit(board, base, UNIVISION_OVERLAY_0_OFFSET, 8U, 2U, 1U);
    ovl_set_bit(board, base, UNIVISION_OVERLAY_0_OFFSET, 10U, 2U, 1U);
    ovl_set_bit(board, base, UNIVISION_OVERLAY_0_OFFSET, 9U, 3U, 1U);
    ovl_set_bit(board, base, UNIVISION_OVERLAY_0_OFFSET, 15U, 3U, 1U);

    GpListBuilder b;
    b.count = 0U;
    /* (a) Main FB 8bpp target */
    gpb_define_fb8(&b);
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 50U); gpb_emit(&b, 50U);
    gpb_emit(&b, GP_OP_WORD(0xAEU, false)); /* BITBLT_BETWEEN_BITMAPS */
    gpb_emit_addr(&b, src_bm_addr);
    gpb_emit(&b, 7U); gpb_emit(&b, 1U);     /* src_xmax=7, src_ymax=1 */
    gpb_emit(&b, 0U); gpb_emit(&b, 0U);     /* src_x=0, src_y=0 */
    gpb_emit(&b, 3U); gpb_emit(&b, 1U);     /* dx=3 (4 px), dy=1 (2 px) */

    /* (b) Overlay 1 1bpp target copying from Overlay 0 */
    gpb_emit(&b, GP_OP_WORD(0x1AU, false)); /* DEFINE_BITMAP Overlay 1 */
    gpb_emit_addr(&b, GP_OVL1_BASE);
    gpb_emit(&b, 2047U); gpb_emit(&b, 1023U); gpb_emit(&b, 1U);
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 16U); gpb_emit(&b, 4U);
    gpb_emit(&b, GP_OP_WORD(0xAEU, false)); /* BITBLT_BETWEEN_BITMAPS OVL0 -> OVL1 */
    gpb_emit_addr(&b, GP_OVL0_BASE);
    gpb_emit(&b, 2047U); gpb_emit(&b, 1023U);
    gpb_emit(&b, 8U); gpb_emit(&b, 2U);
    gpb_emit(&b, 7U); gpb_emit(&b, 1U);
    gpb_emit(&b, GP_OP_WORD(0x03U, true));

    gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
    gp_kick(board, base, GP_DLIST_BASE);

    /* Verify 8bpp sprite copied into Main FB (50..53, 50..51) */
    assert(fb8_get(board, base, 50U, 50U) == 0x11U);
    assert(fb8_get(board, base, 51U, 50U) == 0x22U);
    assert(fb8_get(board, base, 52U, 50U) == 0x33U);
    assert(fb8_get(board, base, 53U, 50U) == 0x44U);
    assert(fb8_get(board, base, 50U, 51U) == 0x55U);
    assert(fb8_get(board, base, 51U, 51U) == 0x66U);
    assert(fb8_get(board, base, 52U, 51U) == 0x77U);
    assert(fb8_get(board, base, 53U, 51U) == 0x88U);

    /* Verify 1bpp overlay bits copied OVL0(8..15,2..3) -> OVL1(16..23,4..5) */
    assert(ovl_get_bit(board, base, UNIVISION_OVERLAY_1_OFFSET, 16U, 4U) == 1U);
    assert(ovl_get_bit(board, base, UNIVISION_OVERLAY_1_OFFSET, 17U, 4U) == 0U);
    assert(ovl_get_bit(board, base, UNIVISION_OVERLAY_1_OFFSET, 18U, 4U) == 1U);
    assert(ovl_get_bit(board, base, UNIVISION_OVERLAY_1_OFFSET, 17U, 5U) == 1U);
    assert(ovl_get_bit(board, base, UNIVISION_OVERLAY_1_OFFSET, 23U, 5U) == 1U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_gp_bitblt_within_and_between\n");
}

/* ========================================================================== *
 * 11. 82786 GP: Character Sets (Word/Byte Mode), Orientation, Space, Strings *
 * ========================================================================== */

static void test_univision_gp_char_strings(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 128U, 128U, 8U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /*
     * Build a tiny font table at Display List SRAM + 0x8000:
     *   - Words 0..255: byte-mode index table (char 1 -> word_off 256, char 2 -> word_off 260)
     *   - Word 256: CDB for glyph 'A' (w=3 -> cw_m1=2, h=2 -> ch_m1=1 -> hdr=0x0201)
     *       row 0: 0b101 (0x0005)
     *       row 1: 0b010 (0x0002)
     *   - Word 260: CDB for glyph 'B' (w=2 -> cw_m1=1, h=2 -> ch_m1=1 -> hdr=0x0101)
     *       row 0: 0b11  (0x0003)
     *       row 1: 0b01  (0x0001)
     */
    const uint32_t font_off = UINT32_C(0x8000);
    const uint32_t font_addr = GP_DLIST_BASE + font_off;
    uint16_t font_tbl[264];
    memset(font_tbl, 0, sizeof(font_tbl));
    font_tbl[1] = 256U;
    font_tbl[2] = 260U;
    font_tbl[256] = 0x0201U; /* 3x2 */
    font_tbl[257] = 0x0005U; /* 101 */
    font_tbl[258] = 0x0002U; /* 010 */
    font_tbl[260] = 0x0101U; /* 2x2 */
    font_tbl[261] = 0x0003U; /* 11 */
    font_tbl[262] = 0x0001U; /* 01 */
    gp_upload_dlist_words(mem, base, font_off, font_tbl, 264U);

    /* String buffers at +0x9000 (word mode: [256, 260]) and +0x9010 (byte mode: [1, 2]) */
    const uint32_t w_str_off = UINT32_C(0x9000);
    const uint32_t b_str_off = UINT32_C(0x9010);
    const uint16_t word_str[2] = { 256U, 260U };
    const uint16_t byte_str[2] = { (uint16_t)(1U | (2U << 8)), 0U };
    gp_upload_dlist_words(mem, base, w_str_off, word_str, 2U);
    gp_upload_dlist_words(mem, base, b_str_off, byte_str, 2U);

    /* Pre-fill target area with 0x44 to distinguish opaque vs transparent background */
    for (uint32_t y = 8U; y < 30U; y++) {
        for (uint32_t x = 8U; x < 30U; x++) {
            fb8_set(board, base, x, y, 0x44U);
        }
    }

    GpListBuilder b;
    b.count = 0U;
    gpb_define_fb8(&b);
    gpb_emit(&b, GP_OP_WORD(0x3DU, false)); /* fg=0xAA, bg=0x22 */
    gpb_emit(&b, 0xAAAAU); gpb_emit(&b, 0x2222U);
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U);

    /* 1. Word mode + char_space=2 + orient=0 + DRAW_STRING_OPAQUE (0xA6) at (10,10) */
    gpb_emit(&b, GP_OP_WORD(0x0AU, false)); /* DEFINE_CHAR_SET_WORD_MODE */
    gpb_emit_addr(&b, font_addr);
    gpb_emit(&b, GP_OP_WORD(0x4EU, false)); /* DEFINE_CHAR_ORIENTATION rot=0, path=0 */
    gpb_emit(&b, 0x0000U);
    gpb_emit(&b, GP_OP_WORD(0x4DU, false)); /* DEFINE_CHARACTER_SPACE = 2 (1 px gap) */
    gpb_emit(&b, 2U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 10U); gpb_emit(&b, 10U);
    gpb_emit(&b, GP_OP_WORD(0xA6U, false)); /* DRAW_STRING_OPAQUE */
    gpb_emit_addr(&b, GP_DLIST_BASE + w_str_off);
    gpb_emit(&b, 2U);

    /* 2. Byte mode + char_space=1 (tight) + DRAW_STRING transparent (0xA7) at (10,16) */
    gpb_emit(&b, GP_OP_WORD(0x0BU, false)); /* DEFINE_CHAR_SET_BYTE_MODE */
    gpb_emit_addr(&b, font_addr);
    gpb_emit(&b, GP_OP_WORD(0x4DU, false)); /* char_space = 1 -> advance = (3-1)+1 = 3 */
    gpb_emit(&b, 1U);
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 10U); gpb_emit(&b, 16U);
    gpb_emit(&b, GP_OP_WORD(0xA7U, false)); /* DRAW_STRING (transparent) */
    gpb_emit_addr(&b, GP_DLIST_BASE + b_str_off);
    gpb_emit(&b, 2U);

    /* 3. Orientation path=3 (down +Y, 0x0300) + rot=0 at (22,10) */
    gpb_emit(&b, GP_OP_WORD(0x4EU, false));
    gpb_emit(&b, 0x0300U);
    gpb_emit(&b, GP_OP_WORD(0x4DU, false));
    gpb_emit(&b, 2U); /* advance_v = (2-1)+2 = 3 -> 2nd glyph at y=13 */
    gpb_emit(&b, GP_OP_WORD(0x4FU, false));
    gpb_emit(&b, 22U); gpb_emit(&b, 10U);
    gpb_emit(&b, GP_OP_WORD(0xA7U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + b_str_off);
    gpb_emit(&b, 2U);

    gpb_emit(&b, GP_OP_WORD(0x03U, true));

    gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
    gp_kick(board, base, GP_DLIST_BASE);

    /* 1. Word mode opaque at (10,10): glyph A (3x2: 101/010), gap at x=13 (untouched 0x44), glyph B at x=14 (2x2: 11/01) */
    assert(fb8_get(board, base, 10U, 10U) == 0xAAU);
    assert(fb8_get(board, base, 11U, 10U) == 0x22U); /* opaque bg */
    assert(fb8_get(board, base, 12U, 10U) == 0xAAU);
    assert(fb8_get(board, base, 10U, 11U) == 0x22U);
    assert(fb8_get(board, base, 11U, 11U) == 0xAAU);
    assert(fb8_get(board, base, 12U, 11U) == 0x22U);
    assert(fb8_get(board, base, 13U, 10U) == 0x44U); /* char_space=2 gap */
    assert(fb8_get(board, base, 14U, 10U) == 0xAAU);
    assert(fb8_get(board, base, 15U, 10U) == 0xAAU);
    assert(fb8_get(board, base, 14U, 11U) == 0x22U);
    assert(fb8_get(board, base, 15U, 11U) == 0xAAU);

    /* 2. Byte mode transparent at (10,16): glyph A at x=10..12, glyph B at x=13..14, 0-bits keep 0x44 */
    assert(fb8_get(board, base, 10U, 16U) == 0xAAU);
    assert(fb8_get(board, base, 11U, 16U) == 0x44U); /* transparent! */
    assert(fb8_get(board, base, 12U, 16U) == 0xAAU);
    assert(fb8_get(board, base, 13U, 16U) == 0xAAU); /* B starts immediately at x=13 */
    assert(fb8_get(board, base, 14U, 16U) == 0xAAU);
    assert(fb8_get(board, base, 13U, 17U) == 0x44U);
    assert(fb8_get(board, base, 14U, 17U) == 0xAAU);

    /* 3. Downward path at (22,10): glyph A at y=10..11, glyph B at y=13..14 */
    assert(fb8_get(board, base, 22U, 10U) == 0xAAU);
    assert(fb8_get(board, base, 23U, 11U) == 0xAAU);
    assert(fb8_get(board, base, 22U, 13U) == 0xAAU);
    assert(fb8_get(board, base, 23U, 13U) == 0xAAU);
    assert(fb8_get(board, base, 23U, 14U) == 0xAAU);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_gp_char_strings\n");
}

/* ========================================================================== *
 * 12. 82786 GP: CALL/RETURN, LOAD/DUMP_REG, PICK, GEN_INT/IRQ, Custom Halts  *
 * ========================================================================== */

static void test_univision_gp_control_irq_and_custom_halts(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 64U, 64U, 8U, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;

    /* Scratch locations in Display List SRAM */
    const uint32_t stack_top = GP_DLIST_BASE + UINT32_C(0x3000);
    const uint32_t reg_in_off = UINT32_C(0x3100);
    const uint32_t reg_out_off = UINT32_C(0x3120);
    const uint32_t sub_off = UINT32_C(0x3200);

    /* Stage GSP value (0x283000) & TEMP value (0xBEEF) for LOAD_REGISTER */
    const uint16_t reg_in_words[4] = {
        (uint16_t)(stack_top & 0xFFFFU), (uint16_t)((stack_top >> 16) & 0x3FU),
        0xBEEFU, 0U
    };
    gp_upload_dlist_words(mem, base, reg_in_off, reg_in_words, 4U);

    /* Subroutine at +0x3200: draw point at (5,5), then RETURN (0x17) */
    GpListBuilder sub;
    sub.count = 0U;
    gpb_emit(&sub, GP_OP_WORD(0x4FU, false)); /* MOVE (5,5) */
    gpb_emit(&sub, 5U); gpb_emit(&sub, 5U);
    gpb_emit(&sub, GP_OP_WORD(0x53U, false)); /* DRAW_POINT (0,0) */
    gpb_emit(&sub, 0U); gpb_emit(&sub, 0U);
    gpb_emit(&sub, GP_OP_WORD(0x17U, false)); /* RETURN */
    gp_upload_dlist_words(mem, base, sub_off, sub.words, sub.count);

    /* Main program: LOAD_REG(GSP, TEMP), CALL sub, DUMP_REG(TEMP, GSP, GCX), PICK test, NOOP, halt-noop */
    GpListBuilder b;
    b.count = 0U;
    gpb_define_fb8(&b);
    gpb_emit(&b, GP_OP_WORD(0x3DU, false));
    gpb_emit(&b, 0xCCCU); gpb_emit(&b, 0x0000U); /* fg=0xCC */
    gpb_emit(&b, GP_OP_WORD(0x41U, false));
    gpb_emit(&b, 0xFFFFU); gpb_emit(&b, 0x0005U);
    gpb_emit(&b, GP_OP_WORD(0x03U, false)); /* NOOP */

    /* LOAD_REGISTER GSP (0x10C) from reg_in+0 */
    gpb_emit(&b, GP_OP_WORD(0x34U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + reg_in_off);
    gpb_emit(&b, 0x010CU);
    /* LOAD_REGISTER TEMP (0x019) from reg_in+4 */
    gpb_emit(&b, GP_OP_WORD(0x34U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + reg_in_off + 4U);
    gpb_emit(&b, 0x0019U);

    /* CALL sub */
    gpb_emit(&b, GP_OP_WORD(0x0FU, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + sub_off);

    /* After RETURN, draw point at (6,6) */
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 1U); gpb_emit(&b, 1U);

    /* DUMP_REGISTER TEMP -> reg_out+0, GSP -> reg_out+4, GCX -> reg_out+8 */
    gpb_emit(&b, GP_OP_WORD(0x29U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + reg_out_off + 0U);
    gpb_emit(&b, 0x0019U);
    gpb_emit(&b, GP_OP_WORD(0x29U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + reg_out_off + 4U);
    gpb_emit(&b, 0x010CU);
    gpb_emit(&b, GP_OP_WORD(0x29U, false));
    gpb_emit_addr(&b, GP_DLIST_BASE + reg_out_off + 8U);
    gpb_emit(&b, 0x0010U);

    /* ENTER_PICK (0x44): draw point at (7,7) inside clip -> sets GPSC without modifying FB! */
    gpb_emit(&b, GP_OP_WORD(0x44U, false));
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 1U); gpb_emit(&b, 1U);
    gpb_emit(&b, GP_OP_WORD(0x45U, false)); /* EXIT_PICK */
    /* After EXIT_PICK, draw point at (8,8) -> DOES modify FB! */
    gpb_emit(&b, GP_OP_WORD(0x53U, false));
    gpb_emit(&b, 1U); gpb_emit(&b, 1U);

    gpb_emit(&b, GP_OP_WORD(0x03U, true)); /* halt-noop */

    gp_upload_dlist_words(mem, base, 0U, b.words, b.count);
    gp_kick(board, base, GP_DLIST_BASE);

    uint16_t gstat = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((gstat & GP_GSTAT_POLL) != 0U && (gstat & GP_GSTAT_ILL_OP) == 0U);
    assert((gstat & GP_GSTAT_GPSC) != 0U); /* Pick succeeded! */

    /* Verify CALL + RETURN drew (5,5) and (6,6); PICK skipped (7,7); EXIT_PICK drew (8,8) */
    assert(fb8_get(board, base, 5U, 5U) == 0xCCU);
    assert(fb8_get(board, base, 6U, 6U) == 0xCCU);
    assert(fb8_get(board, base, 7U, 7U) == 0x00U); /* Pick mode must NOT paint FB */
    assert(fb8_get(board, base, 8U, 8U) == 0xCCU);

    /* Verify DUMP_REGISTER values */
    assert(gp_read_dlist_word(board, base, reg_out_off + 0U) == 0xBEEFU);
    uint32_t dumped_gsp = (uint32_t)gp_read_dlist_word(board, base, reg_out_off + 4U) |
                          ((uint32_t)gp_read_dlist_word(board, base, reg_out_off + 6U) << 16);
    assert(dumped_gsp == stack_top); /* Stack balanced after CALL + RETURN */
    assert(gp_read_dlist_word(board, base, reg_out_off + 8U) == 6U); /* GCX == 6 */

    /* GENERATE_INTERRUPT (0x0E) -> Univision INT + VME IRQ4 + IACK vector + ack */
    direct_write32(mem, base + UNIVISION_REG_INT_VECTOR, VME_SHUFFLE_NONE, 0x7AU);
    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE,
                   UNIVISION_STATUS_INT_ENB | UNIVISION_STATUS_VIDEO_ENB);
    io_write32(board, MERLIN_VME_VIC_ICR4_PMA, 0x04U);
    io_write32(board, MERLIN_IRQ_REG_PMA, UINT32_C(0x08)); /* vme_hp enable */
    assert(!merlin_irq_asserted(board));

    GpListBuilder gi;
    gi.count = 0U;
    gpb_emit(&gi, GP_OP_WORD(0x0EU, false)); /* GENERATE_INTERRUPT */
    gpb_emit(&gi, GP_OP_WORD(0x03U, true));  /* halt-noop */
    gp_upload_dlist_words(mem, base, 0x200U, gi.words, gi.count);
    gp_kick(board, base, GP_DLIST_BASE + 0x200U);

    gstat = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((gstat & GP_GSTAT_GINT) != 0U);
    uint32_t ust = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((ust & UNIVISION_STATUS_INT) == UNIVISION_STATUS_INT);
    assert(merlin_irq_asserted(board));

    /* VME IACK clears Univision INT and returns vector 0x7A */
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(1U, false, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x7AU);
    ust = direct_read32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE);
    assert((ust & UNIVISION_STATUS_INT) == 0U);
    assert(!merlin_irq_asserted(board));

    /* Reading BIU_CTRL after GSTAT clears GINT in 82786 GSTAT (Manual 2.3.4) */
    (void)vme_polled_read(board, base + UNIVISION_82786_BIU_CTRL, 2U);
    gstat = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
    assert((gstat & GP_GSTAT_GINT) == 0U);

    /* Symbolics custom halt opcodes 0xFF, 0xFE, 0xFD -> POLL (0x80) + ILL_OP (0x40) + exact PC */
    static const uint8_t k_sym_ops[3] = { 0xFFU, 0xFEU, 0xFDU };
    for (size_t i = 0U; i < 3U; i++) {
        uint32_t off = 0x400U + (uint32_t)i * 16U;
        GpListBuilder ch;
        ch.count = 0U;
        gpb_emit(&ch, GP_OP_WORD(0x03U, false));         /* NOOP at off+0 */
        gpb_emit(&ch, GP_OP_WORD(k_sym_ops[i], true));   /* custom halt at off+2 */
        gpb_emit(&ch, 0x1234U);
        gp_upload_dlist_words(mem, base, off, ch.words, ch.count);
        gp_kick(board, base, GP_DLIST_BASE + off);

        uint16_t st = (uint16_t)vme_polled_read(board, base + UNIVISION_82786_STATUS, 2U);
        assert((st & (GP_GSTAT_POLL | GP_GSTAT_ILL_OP)) == (GP_GSTAT_POLL | GP_GSTAT_ILL_OP));
        uint32_t pc_l = vme_polled_read(board, base + UNIVISION_82786_PC_L, 2U);
        uint32_t pc_h = vme_polled_read(board, base + UNIVISION_82786_PC_H, 2U);
        uint32_t pc = ((pc_h & 0x3FU) << 16) | pc_l;
        assert(pc == GP_DLIST_BASE + off + 2U);
    }

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_gp_control_irq_and_custom_halts\n");
}

/* ========================================================================== *
 * 13. 82786 Display Processor (DP): Pan, Zoom & Wraparound in render_rgba    *
 * ========================================================================== */

static void test_univision_dp_pan_zoom_wrap(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    uint32_t slot = 99U;
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE, 8U, 4U, 8U, &slot) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 2U);

    const uint32_t base = VME_UNIVISION_DEFAULT_BASE;
    const uint32_t g_dac = base + UNIVISION_REG_GREEN_LUT;

    direct_write32(mem, base + UNIVISION_REG_STATUS, VME_SHUFFLE_NONE, UNIVISION_STATUS_VIDEO_ENB);
    bt458_write_pal_entry(mem, g_dac, 1U, 0xFFU, 0x00U, 0x00U); /* Red */
    bt458_write_pal_entry(mem, g_dac, 2U, 0x00U, 0xFFU, 0x00U); /* Green */
    bt458_write_pal_entry(mem, g_dac, 3U, 0x00U, 0x00U, 0xFFU); /* Blue */
    bt458_write_pal_entry(mem, g_dac, 4U, 0xFFU, 0xFFU, 0x00U); /* Yellow */

    /* Paint distinct markers:
     *   (10, 5)    = 1 (Red)
     *   (11, 5)    = 2 (Green)
     *   (10, 6)    = 3 (Blue)
     *   (0, 1023)  = 4 (Yellow)
     *   (0, 0)     = 2 (Green)
     */
    fb8_set(board, base, 10U, 5U, 1U);
    fb8_set(board, base, 11U, 5U, 2U);
    fb8_set(board, base, 10U, 6U, 3U);
    fb8_set(board, base, 0U, 1023U, 4U);
    fb8_set(board, base, 0U, 0U, 2U);

    /* DP Control Block (42 words at DL + 0x1000) and Strip 0 Descriptor (at DL + 0x1100) */
    const uint32_t dcb_off  = UINT32_C(0x1000);
    const uint32_t desc_off = UINT32_C(0x1100);
    const uint32_t dcb_addr  = GP_DLIST_BASE + dcb_off;
    const uint32_t desc_addr = GP_DLIST_BASE + desc_off;

    uint16_t dcb[42];
    memset(dcb, 0, sizeof(dcb));
    dcb[0x0EU] = (uint16_t)(desc_addr & 0xFFFFU);
    dcb[0x0FU] = (uint16_t)((desc_addr >> 16) & 0x3FU);
    dcb[0x11U] = 0x0000U; /* ZoomX=1x, ZoomY=1x */
    gp_upload_dlist_words(mem, base, dcb_off, dcb, 42U);

    /* Strip 0 Descriptor: pan to (x_pan=10, y_pan=5) -> start_addr = 5*2048 + 10, C=0 (y_wrap=true) */
    uint32_t sa_pan = 5U * UNIVISION_FB_STRIDE_PIXELS + 10U;
    uint16_t desc[10];
    memset(desc, 0, sizeof(desc));
    desc[3] = 0x0000U; /* C=0 -> y_wrap=true */
    desc[4] = UNIVISION_FB_STRIDE_PIXELS;
    desc[5] = (uint16_t)(sa_pan & 0xFFFFU);
    desc[6] = (uint16_t)((sa_pan >> 16) & 0x3FU);
    gp_upload_dlist_words(mem, base, desc_off, desc, 10U);

    /* Execute DP LD_ALL (0x0500) via +0x240..+0x244 */
    vme_polled_write(board, base + UNIVISION_REG_82786_BASE + 0x42U, 2U, dcb_addr & 0xFFFFU);
    vme_polled_write(board, base + UNIVISION_REG_82786_BASE + 0x44U, 2U, (dcb_addr >> 16) & 0x3FU);
    vme_polled_write(board, base + UNIVISION_REG_82786_BASE + 0x40U, 2U, 0x0500U);

    /* 1. Pan check (1x zoom): screen (0,0)->FB(10,5)=Red, (1,0)->FB(11,5)=Green, (0,1)->FB(10,6)=Blue */
    uint32_t rgba[8U * 4U];
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 32U));
    assert(rgba[0] == UINT32_C(0xFFFF0000));
    assert(rgba[1] == UINT32_C(0xFF00FF00));
    assert(rgba[8] == UINT32_C(0xFF0000FF));

    /* 2. 2x X-zoom (Control <7:4> = 1) + 2x Y-zoom (DP reg 0x11 <5:0> = 1):
     *    FB(10,5) Red expands to screen (0..1, 0..1); FB(11,5) Green -> (2..3, 0..1); FB(10,6) Blue -> (0..1, 2..3)
     */
    direct_write32(mem, base + UNIVISION_REG_CONTROL, VME_SHUFFLE_NONE,
                   UNIVISION_CTRL_XMODE | (1U << UNIVISION_CTRL_ZOOM_SHIFT));
    dcb[0x11U] = 0x0001U; /* y_zoom = 1 + 1 = 2x */
    gp_upload_dlist_words(mem, base, dcb_off, dcb, 42U);
    vme_polled_write(board, base + UNIVISION_REG_82786_BASE + 0x40U, 2U, 0x0500U);

    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 32U));
    assert(rgba[0] == UINT32_C(0xFFFF0000) && rgba[1] == UINT32_C(0xFFFF0000));
    assert(rgba[8] == UINT32_C(0xFFFF0000) && rgba[9] == UINT32_C(0xFFFF0000));
    assert(rgba[2] == UINT32_C(0xFF00FF00) && rgba[3] == UINT32_C(0xFF00FF00));
    assert(rgba[16] == UINT32_C(0xFF0000FF) && rgba[17] == UINT32_C(0xFF0000FF));

    /* 3. Y-wrap check at y_pan=1023, 1x zoom:
     *    - y_wrap=true (C=0): row 0 = FB(0,1023) Yellow, row 1 wraps to FB(0,0) Green!
     *    - y_wrap=false (C=1): row 0 = FB(0,1023) Yellow, row 1 does NOT wrap (0xFF000000 black)!
     */
    direct_write32(mem, base + UNIVISION_REG_CONTROL, VME_SHUFFLE_NONE, UNIVISION_CTRL_XMODE);
    dcb[0x11U] = 0x0000U;
    gp_upload_dlist_words(mem, base, dcb_off, dcb, 42U);
    vme_polled_write(board, base + UNIVISION_REG_82786_BASE + 0x40U, 2U, 0x0500U);

    uint32_t sa_wrap = 1023U * UNIVISION_FB_STRIDE_PIXELS;
    desc[3] = 0x0000U; /* C=0 -> y_wrap=true */
    desc[5] = (uint16_t)(sa_wrap & 0xFFFFU);
    desc[6] = (uint16_t)((sa_wrap >> 16) & 0x3FU);
    gp_upload_dlist_words(mem, base, desc_off, desc, 10U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 32U));
    assert(rgba[0] == UINT32_C(0xFFFFFF00)); /* y=1023 Yellow */
    assert(rgba[8] == UINT32_C(0xFF00FF00)); /* wrapped to y=0 Green */

    desc[3] = 0x8000U; /* C=1 -> y_wrap=false */
    gp_upload_dlist_words(mem, base, desc_off, desc, 10U);
    assert(vme_bus_render_rgba(board->vme, slot, 0U, rgba, 32U));
    assert(rgba[0] == UINT32_C(0xFFFFFF00)); /* y=1023 Yellow */
    assert(rgba[8] == UINT32_C(0xFF000000)); /* out-of-bounds black when y_wrap=false */

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_univision_dp_pan_zoom_wrap\n");
}

int main(void) {
    test_univision_probe_and_plane_mask();
    test_univision_bt458_ramdac_probe();
    test_univision_8bit_indexed_compositor();
    test_univision_truecolor_compositor();
    test_univision_82786_vblank_irq_and_rebind();
    test_ivpv_idle_yield_and_cpu_slice_exit();
    test_univision_gp_state_clip_rop_texture();
    test_univision_gp_drawing_primitives();
    test_univision_gp_bitblt_within_and_between();
    test_univision_gp_char_strings();
    test_univision_gp_control_irq_and_custom_halts();
    test_univision_dp_pan_zoom_wrap();
    printf("ALL VME COLOR & IVPV TESTS PASSED\n");
    return 0;
}
