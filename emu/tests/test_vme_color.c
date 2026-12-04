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
 *     - PV_REG_MAGIC (0x49565056), PV_REG_VERSION, PV_REG_FEATURES at 0x10000000.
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

    /* Window 0 (A31:30 = 0 -> 0x00000000..0x3FFFFFFF) for IVPV at 0x10000000 */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 0U);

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

int main(void) {
    test_univision_probe_and_plane_mask();
    test_univision_bt458_ramdac_probe();
    test_univision_8bit_indexed_compositor();
    test_univision_truecolor_compositor();
    test_univision_82786_vblank_irq_and_rebind();
    test_ivpv_idle_yield_and_cpu_slice_exit();
    printf("ALL VME COLOR & IVPV TESTS PASSED\n");
    return 0;
}
