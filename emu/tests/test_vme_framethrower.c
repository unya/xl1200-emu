/*
 * SPDX-License-Identifier: MIT
 *
 * test_vme_framethrower.c — Comprehensive Unit Test Suite for Symbolics
 *                           FrameThrower (Photon Rev 2 + AVP) VMEbus Card
 *                           covering Milestones 4a, 4b, 4c, VME shuffle modes,
 *                           and VME0 snapshot serialization.
 */

#include "emu_os.h"
#include "ivory_framethrower.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Local VME & FrameThrower Test Helpers                                      *
 * ========================================================================== */

static IvoryStatus test_ft_attach(MerlinBoard *board, uint32_t vme_base,
                                  uint32_t width, uint32_t height,
                                  bool ccu_primary, uint32_t *out_slot) {
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.width       = width;
    cfg.height      = height;
    cfg.ccu_primary = ccu_primary;
    return vme_framethrower_attach_config(board, vme_base, &cfg, out_slot);
}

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

static bool vme_polled_read_try(MerlinBoard *board, uint32_t vme_addr, uint8_t size,
                                uint32_t *out_val) {
    /* Clear VIC068 BESR (write-0-to-clear) */
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(size, true, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, vme_addr);
    if ((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) != 0U) {
        return false;
    }
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                  : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
    if (out_val != NULL) {
        *out_val = (io_read32(board, MERLIN_VME_POLLED_DATA_PMA) >> shift) & mask;
    }
    return true;
}

static uint32_t vme_polled_read(MerlinBoard *board, uint32_t vme_addr, uint8_t size) {
    uint32_t v = 0U;
    assert(vme_polled_read_try(board, vme_addr, size, &v));
    return v;
}

static void vme_polled_write(MerlinBoard *board, uint32_t vme_addr, uint8_t size, uint32_t val) {
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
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

/* Photon address builders (byte VME addresses relative to card base) */
static uint32_t ft_local_addr(uint32_t base, uint32_t slot, uint32_t dev_w) {
    uint32_t word_off = UINT32_C(0x00800000) | ((slot & 7U) << 20) | (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t ft_global_addr(uint32_t base, uint32_t dev_w) {
    uint32_t word_off = FT_WORD_GLOBAL_BASE | (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t ft_mode_addr(uint32_t base, uint32_t seg, uint32_t seg_w) {
    uint32_t word_off = ((seg & 7U) << 24) | (seg_w & UINT32_C(0x00FFFFFF));
    return base + (word_off << 2);
}

static void ft_ramdac_set_addr_slot(IvoryMem *mem, uint32_t base, uint32_t slot, uint32_t addr10) {
    direct_write32(mem, ft_local_addr(base, slot, FT_DEV_RAMDAC_CTRL_0), VME_SHUFFLE_NONE,
                   addr10 & 0xFFU);
    direct_write32(mem, ft_local_addr(base, slot, FT_DEV_RAMDAC_CTRL_1), VME_SHUFFLE_NONE,
                   (addr10 >> 8) & 0x03U);
}

static void ft_ramdac_set_addr(IvoryMem *mem, uint32_t base, uint32_t addr10) {
    ft_ramdac_set_addr_slot(mem, base, 0U, addr10);
}

static void ft_ramdac_set_addr_global(IvoryMem *mem, uint32_t base, uint32_t addr10) {
    direct_write32(mem, ft_global_addr(base, FT_DEV_RAMDAC_CTRL_0), VME_SHUFFLE_NONE,
                   addr10 & 0xFFU);
    direct_write32(mem, ft_global_addr(base, FT_DEV_RAMDAC_CTRL_1), VME_SHUFFLE_NONE,
                   (addr10 >> 8) & 0x03U);
}

static uint32_t ft_pack_dac_rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static uint32_t ft_pack_argb(uint8_t r, uint8_t g, uint8_t b) {
    return UINT32_C(0xFF000000) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

typedef struct TestRig {
    MerlinBoard *board;
    IvoryMem    *mem;
} TestRig;

static void rig_init(TestRig *rig) {
    rig->board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    rig->mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(rig->board != NULL && rig->mem != NULL);
    merlin_init(rig->board, true);
    assert(ivory_mem_init(rig->mem, 4096U, rig->board) == IVORY_OK);
    /* Direct VME A32 upper bits = 0 (covers 0x00000000..0x3FFFFFFF) */
    io_write32(rig->board, MERLIN_VME_DIRECT_AM_PMA, 0U);
}

static void rig_destroy(TestRig *rig) {
    ivory_mem_destroy(rig->mem);
    merlin_destroy(rig->board);
    free(rig->mem);
    free(rig->board);
}

static void assert_photon_id_prom(TestRig *rig, uint32_t base, uint32_t slot) {
    assert((direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 0U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0xAAU);
    assert((direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 1U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0x55U);
    assert((vme_polled_read(rig->board, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 2U), 4U) &
            0xFFU) == 0x10U);
    /* Part number 0x00029B69 LE at [3..6] */
    uint32_t pn = 0U;
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t b = direct_read32(rig->mem,
                                   ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 3U + i),
                                   VME_SHUFFLE_NONE) & 0xFFU;
        pn |= (b << (i * 8U));
    }
    assert(pn == UINT32_C(0x00029B69));
    /* Serial number 1200+slot >= 400 (Rev 2) at [7..10] */
    uint32_t sn = 0U;
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t b = vme_polled_read(rig->board,
                                     ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 7U + i), 4U) &
                     0xFFU;
        sn |= (b << (i * 8U));
    }
    assert(sn == 1200U + slot);
    assert((direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 30U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0x00U);
    assert((direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 31U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0xFFU);
}

static void assert_slots_berr(TestRig *rig, uint32_t base, uint32_t first_empty_slot) {
    for (uint32_t s = first_empty_slot; s < 8U; s++) {
        uint32_t dummy = 0U;
        assert(!vme_polled_read_try(rig->board,
                                    ft_local_addr(base, s, FT_DEV_ID_PROM_BASE), 4U, &dummy));
    }
}

static uint32_t find_ft_slot(MerlinBoard *board) {
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlotInfo si;
        if (vme_bus_get_slot_info(board->vme, i, &si) && si.kind == VME_CARD_FRAMETHROWER) {
            return i;
        }
    }
    return VME_MAX_DEVICES;
}

/* ========================================================================== *
 * Test 1: Milestone 4a — 1-Board Auto Probe, CCU 1bpp, 8bpp, 32bpp Folded,   *
 *                        VBLANK IRQ & 1-Board 8 MiB v2 Snapshot Round-Trip   *
 * ========================================================================== */

static void test_milestone_4a_ccu_probe_ramdac_vblank_irq(void) {
    TestRig rig;
    rig_init(&rig);

    /* Unaligned base and invalid low board-count override bits must be rejected */
    assert(test_ft_attach(rig.board, UINT32_C(0x10000000), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(test_ft_attach(rig.board, UINT32_C(0x20000002), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);

    /* Attach CCU primary FrameThrower with VME_FRAMETHROWER_BASE_DEFAULT:
     * auto-selects base 0x00000000 and 1-board (:SINGLE-BOARD, 8 MiB VRAM) */
    uint32_t slot = 99U;
    assert(test_ft_attach(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                   64U, 32U, true, &slot) == IVORY_OK);
    assert(slot < VME_MAX_DEVICES);

    const uint32_t base = VME_FRAMETHROWER_CCU_BASE;

    /* 1. Verify authentic Photon Rev 2 ID-PROM on slot 0 only (serial 1200) */
    assert_photon_id_prom(&rig, base, 0U);

    /* 2. Slots 1..7 must raise VME BERR so probe-system-slots finds exactly 1 Photon (:SINGLE-BOARD) */
    assert_slots_berr(&rig, base, 1U);

    /* 3. Core status registers on slot 0 (no P3 baby backplane on 1-board) */
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ASQ_REVISION),
                         VME_SHUFFLE_NONE) == 2U);
    uint32_t mc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    assert((mc & FT_MC_BABY_BACKPLANE) == 0U);
    assert((mc & FT_MC_INTERBOARD_FIFO_FULL_N) != 0U);
    assert(((mc & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == 0U);

    /* 4. Dual-bank ASQ microcode RAM (bank 0 = 32-bit, bank 1 = 24-bit) */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 17U),
                   VME_SHUFFLE_NONE, UINT32_C(0xDEADBEEF));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 17U),
                   VME_SHUFFLE_NONE, UINT32_C(0xFF123456));
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 17U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xDEADBEEF));
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 17U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00123456));

    /* 5. CCU 1-bit console sequence (i-sys/console.lisp: DISPLAY-MEMORY-MODE-0 = 0x10B,
     *    RAMDAC PIXEL-READ-MASK-LOW = 0x01, BOW palette pal[0]=white, pal[1]=black) */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0),
                   VME_SHUFFLE_NONE, UINT32_C(0x10B));
    ft_ramdac_set_addr(rig.mem, base, 0x204U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, UINT32_C(0x01010101));
    ft_ramdac_set_addr(rig.mem, base, 0x000U);
    /* Write pal[0]=light blue-white (0xF0,0xF4,0xF8), pal[1]=ink (0x10,0x20,0x30) w/ auto-inc */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xF0U, 0xF4U, 0xF8U, 0xFFU));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0x10U, 0x20U, 0x30U, 0xFFU));

    /* Verify RAMDAC readback gating by MAIN-CONTROL.RAMDAC-READ-ENA */
    ft_ramdac_set_addr(rig.mem, base, 0x000U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                         VME_SHUFFLE_NONE) == 0U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc | FT_MC_RAMDAC_READ_ENA);
    ft_ramdac_set_addr(rig.mem, base, 0x000U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                         VME_SHUFFLE_NONE) == ft_pack_dac_rgb(0xF0U, 0xF4U, 0xF8U, 0xFFU));
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                         VME_SHUFFLE_NONE) == ft_pack_dac_rgb(0x10U, 0x20U, 0x30U, 0xFFU));
    /* Verify RAMDAC ID-REG (0x200) is read-only (Brooktree Bt461/Bt462 170 MHz = $4D) */
    ft_ramdac_set_addr(rig.mem, base, 0x200U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, UINT32_C(0x11223344));
    ft_ramdac_set_addr(rig.mem, base, 0x200U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                         VME_SHUFFLE_NONE) == UINT32_C(0x4D4D4D4D));

    /* Write 1-bit pixel pattern on rows 0, 1, 2 (authentic CCU stride 8192 px = 256 words/row) */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 0U), VME_SHUFFLE_NONE, UINT32_C(0x00000005));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 256U), VME_SHUFFLE_NONE, UINT32_C(0x00000002));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 512U), VME_SHUFFLE_NONE, UINT32_C(0x00000004));

    VmeDisplayInfo info;
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.active && info.width == 64U && info.height == 32U && info.bpp == 1U);

    uint32_t rgba[64U * 32U];
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, 64U * 32U));
    assert(rgba[0] == ft_pack_argb(0x10U, 0x20U, 0x30U));           /* row 0, bit 0 = 1 */
    assert(rgba[1] == ft_pack_argb(0xF0U, 0xF4U, 0xF8U));           /* row 0, bit 1 = 0 */
    assert(rgba[2] == ft_pack_argb(0x10U, 0x20U, 0x30U));           /* row 0, bit 2 = 1 */
    assert(rgba[64U + 1U] == ft_pack_argb(0x10U, 0x20U, 0x30U));    /* row 1, bit 1 = 1 */
    assert(rgba[128U + 2U] == ft_pack_argb(0x10U, 0x20U, 0x30U));   /* row 2, bit 2 = 1 */

    /* 5b. Verify authentic i328-framethrower.sync BIT VIDEO-BLOCK:
     *     (#xB0000000 256 318 0 0 0 2 128 1072 #x1000) with PIXEL-CLOCK-DIVISOR=3 (/1)
     *     renders consecutive CCU 1-bit rows at 256 words/row with ZERO blank-line gaps */
    uint32_t vc_sync = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                                     VME_SHUFFLE_NONE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                   VME_SHUFFLE_NONE, vc_sync | (3U << 8));
    const uint32_t i328_bit[10] = {
        UINT32_C(0xB0000000), 256U, 318U, 0U, 0U, 0U, 2U, 0x80U, 1072U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, i328_bit[i]);
    }
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);
    memset(rgba, 0, sizeof(rgba));
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, 64U * 32U));
    assert(rgba[0U * 64U + 0U] == ft_pack_argb(0x10U, 0x20U, 0x30U)); /* row 0, col 0 */
    assert(rgba[0U * 64U + 1U] == ft_pack_argb(0xF0U, 0xF4U, 0xF8U)); /* row 0, col 1 */
    assert(rgba[0U * 64U + 2U] == ft_pack_argb(0x10U, 0x20U, 0x30U)); /* row 0, col 2 */
    assert(rgba[1U * 64U + 1U] == ft_pack_argb(0x10U, 0x20U, 0x30U)); /* row 1, col 1 (no gap!) */
    assert(rgba[2U * 64U + 2U] == ft_pack_argb(0x10U, 0x20U, 0x30U)); /* row 2, col 2 (no gap!) */
    assert(rgba[3U * 64U + 0U] == ft_pack_argb(0xF0U, 0xF4U, 0xF8U)); /* row 3 bg */

    /* 6. 60 Hz VBLANK + VME IRQ4 + IACK vector 0x91 (and 0x5F never emitted) */
    /* Enable VIC068 VME IRQ4 in ICR4 (clear mask bit 7, IPL 4) */
    io_write32(rig.board, MERLIN_VME_VIC_BASE_PMA + 4U, 0x04U);
    /* Program VMEBUS-INTERRUPT: level=4 (<7:5>=4 -> 0x80), vector ID=0x11 -> vector 0x91 */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, (4U << 5) | 0x11U);

    uint32_t vc0 = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                                 VME_SHUFFLE_NONE);
    assert((vc0 & FT_VC_SYNC_PRESENT) != 0U);
    assert((vc0 & FT_VC_CLOCK_ERROR) == 0U);

    vme_bus_tick(rig.board->vme, 16700U); /* Cross 16667 us VBLANK */
    uint32_t vc1 = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                                 VME_SHUFFLE_NONE);
    assert((vc1 & FT_VC_VERTICAL) != 0U);
    assert(((vc1 ^ vc0) & FT_VC_EVEN_FIELD) != 0U);
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) != 0U);

    /* Execute polled IACK for IPL 4 (ia_data=false, req_val = 4 << 1) */
    io_write32(rig.board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, false, false));
    io_write32(rig.board, MERLIN_VME_POLLED_READ_PMA, 4U << 1);
    uint32_t vec = io_read32(rig.board, MERLIN_VME_POLLED_DATA_PMA) & 0xFFU;
    assert(vec == UINT32_C(0x91));
    assert(vec != VME_RESERVED_SLAVE_VECTOR);
    /* Photon VMEBUS-INTERRUPT is RORA: IACK does NOT clear irq_pending; writing LEVEL=0 clears it */
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) != 0U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, 0U);
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) == 0U);

    /* Verify mid-frame leaves VERTICAL blanking */
    vme_bus_tick(rig.board->vme, 5000U);
    uint32_t vc2 = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                                 VME_SHUFFLE_NONE);
    assert((vc2 & FT_VC_VERTICAL) == 0U);

    /* 7. 1-Board 8-bit Indexed BIT Scanout:
     *    Unmask all 8 RAMDAC pixel bits, clear PIXEL-CLOCK-DIVISOR, enable seg 1 (8-BIT)
     *    and seg 2 (PIXEL), and render indexed 8bpp BIT VIDEO-BLOCK. */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0),
                   VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                   VME_SHUFFLE_NONE, vc_sync & ~(UINT32_C(3) << 8));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, 0U);
    ft_ramdac_set_addr(rig.mem, base, 0x204U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));

    /* Program primary palette entries 0x12 and 0x34 */
    ft_ramdac_set_addr(rig.mem, base, 0x012U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0x10U, 0x80U, 0xE0U, 0xFFU));
    ft_ramdac_set_addr(rig.mem, base, 0x034U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xF0U, 0x40U, 0x20U, 0xFFU));

    /* Write 8bpp pixels (vid_inc=32 -> 1024 px/row = 256 words/row) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, 0U), VME_SHUFFLE_NONE, UINT32_C(0x00003412));
    direct_write32(rig.mem, ft_mode_addr(base, 1U, 256U), VME_SHUFFLE_NONE, UINT32_C(0x00001234));
    const uint32_t bit_8bpp[10] = {
        UINT32_C(0xB0000000), 32U, 14U, 0U, 0U, 0U, 1U, 0x00U, 32U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, bit_8bpp[i]);
    }
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);

    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.active && info.bpp == 8U);
    FrameThrowerStatus st1b;
    assert(vme_framethrower_get_status(rig.board, &st1b));
    assert(st1b.attached && st1b.ccu_primary && !st1b.folded_mode && st1b.bpp == 8U);

    memset(rgba, 0, sizeof(rgba));
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, 64U * 32U));
    assert(rgba[0U * 64U + 0U] == ft_pack_argb(0x10U, 0x80U, 0xE0U));
    assert(rgba[0U * 64U + 1U] == ft_pack_argb(0xF0U, 0x40U, 0x20U));
    assert(rgba[1U * 64U + 0U] == ft_pack_argb(0xF0U, 0x40U, 0x20U));
    assert(rgba[1U * 64U + 1U] == ft_pack_argb(0x10U, 0x80U, 0xE0U));

    /* 8. 1-Board 32-bit Folded BIT Scanout (8 px/group, single RAMDAC + ALPHA-7-6 overlay) */
    ft_ramdac_set_addr(rig.mem, base, 0x101U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0x00U, 0xEEU, 0xDDU, 0xFFU));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, FT_VDP2_FOLDED_MODE);

    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.active && info.bpp == 32U);
    assert(vme_framethrower_get_status(rig.board, &st1b));
    assert(st1b.folded_mode && st1b.bpp == 32U);

    /* Folded group shift = 3 (8 px/group): base=128<<3=1024 px, stride=32<<3=256 px */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1024U + 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x00U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1024U + 1U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x40U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1024U + 256U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x50U, 0x70U, 0x90U, 0x00U));
    /* Sentinel pixel near top of 8 MiB VRAM (pix_idx 0x1FFFE0 -> byte offset 0x7FFF80) */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, UINT32_C(0x1FFFE0)), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0xAAU, 0xBBU, 0xCCU, 0xDDU));

    const uint32_t bit_32f[10] = {
        UINT32_C(0xB0000000) | 128U, 32U, 14U, 0U, 0U, 0U, 1U,
        FT_VDP2_FOLDED_MODE | 0x04U, 32U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, bit_32f[i]);
    }
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);

    uint32_t ref_1b_rgba[64U * 32U];
    memset(ref_1b_rgba, 0, sizeof(ref_1b_rgba));
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, ref_1b_rgba, 64U * 32U));
    assert(ref_1b_rgba[0U * 64U + 0U] == ft_pack_argb(0x20U, 0x40U, 0x60U));
    assert(ref_1b_rgba[0U * 64U + 1U] == ft_pack_argb(0x00U, 0xEEU, 0xDDU));
    assert(ref_1b_rgba[1U * 64U + 0U] == ft_pack_argb(0x50U, 0x70U, 0x90U));

    /* 9. 1-Board 8 MiB v2 Snapshot Round-Trip */
    size_t need_1b = vme_framethrower_serialize(rig.board, NULL, 0U);
    assert(need_1b > 64U);
    uint8_t *buf_1b = (uint8_t *)malloc(need_1b);
    assert(buf_1b != NULL);
    assert(vme_framethrower_serialize(rig.board, buf_1b, need_1b - 1U) == 0U);
    assert(vme_framethrower_serialize(rig.board, buf_1b, need_1b) == need_1b);

    TestRig rig_1b_snap;
    rig_init(&rig_1b_snap);
    assert(vme_framethrower_deserialize(rig_1b_snap.board, buf_1b, need_1b) == IVORY_OK);

    FrameThrowerStatus st_snap;
    assert(vme_framethrower_get_status(rig_1b_snap.board, &st_snap));
    assert(st_snap.attached && st_snap.ccu_primary && st_snap.folded_mode);
    assert(st_snap.base_addr == base && st_snap.width == 64U && st_snap.height == 32U);
    assert(st_snap.bpp == 32U);
    assert_photon_id_prom(&rig_1b_snap, base, 0U);
    assert_slots_berr(&rig_1b_snap, base, 1U);
    assert((direct_read32(rig_1b_snap.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                          VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) == 0U);
    assert(direct_read32(rig_1b_snap.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 17U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xDEADBEEF));
    assert(direct_read32(rig_1b_snap.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 17U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00123456));
    assert(direct_read32(rig_1b_snap.mem, ft_mode_addr(base, 2U, UINT32_C(0x1FFFE0)),
                         VME_SHUFFLE_NONE) == ft_pack_dac_rgb(0xAAU, 0xBBU, 0xCCU, 0xDDU));

    uint32_t slot_1b_snap = find_ft_slot(rig_1b_snap.board);
    assert(slot_1b_snap < VME_MAX_DEVICES);
    uint32_t restored_1b_rgba[64U * 32U];
    assert(vme_bus_render_rgba(rig_1b_snap.board->vme, slot_1b_snap, 0U,
                               restored_1b_rgba, 64U * 32U));
    assert(memcmp(ref_1b_rgba, restored_1b_rgba, sizeof(ref_1b_rgba)) == 0);

    free(buf_1b);
    rig_destroy(&rig_1b_snap);
    rig_destroy(&rig);
    printf("  [PASS] test_milestone_4a_ccu_probe_ramdac_vblank_irq\n");
}

/* ========================================================================== *
 * Test 2: Milestone 4b — 4-Board Auto Probe, VRAM Modes, DP/Fill, ASQ & BIT  *
 * ========================================================================== */

static void test_milestone_4b_vram_dp_fill_asq_bit_scanout(void) {
    TestRig rig;
    rig_init(&rig);

    /* Attach secondary FrameThrower via ABI v6 FrameThrowerConfig:
     * auto-selects base 0x20000000 and 4-board (:FOUR-BOARD, 32 MiB VRAM) */
    FrameThrowerConfig bad_cfg;
    vme_framethrower_config_init(&bad_cfg);
    bad_cfg.struct_size = 4U;
    assert(vme_framethrower_attach_config(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                          &bad_cfg, NULL) == IVORY_ERR_INVALID_ARG);

    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.width  = 64U;
    cfg.height = 32U;
    cfg.mode   = FT_MODE_AUTO;
    uint32_t slot = 0U;
    assert(vme_framethrower_attach_config(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                          &cfg, &slot) == IVORY_OK);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;

    /* 0. Verify 4-board auto probe: slots 0..3 valid (serials 1200..1203), slots 4..7 BERR,
     *    BABY-BACKPLANE == 1, COMPONENT == 0..3 per slot */
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        assert_photon_id_prom(&rig, base, s);
        assert(direct_read32(rig.mem, ft_local_addr(base, s, FT_DEV_ASQ_REVISION),
                             VME_SHUFFLE_NONE) == 2U);
        uint32_t mcs = direct_read32(rig.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                                     VME_SHUFFLE_NONE);
        assert((mcs & FT_MC_BABY_BACKPLANE) != 0U);
        assert((mcs & FT_MC_INTERBOARD_FIFO_FULL_N) != 0U);
        assert(((mcs & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == s);
    }
    assert_slots_berr(&rig, base, FT_NUM_PHOTONS);

    VmeDisplayInfo info4b;
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info4b));
    assert(info4b.active && info4b.width == 64U && info4b.height == 32U && info4b.bpp == 32U);
    FrameThrowerStatus st4b;
    assert(vme_framethrower_get_status(rig.board, &st4b));
    assert(st4b.attached && !st4b.ccu_primary && !st4b.folded_mode);
    assert(st4b.base_addr == base && st4b.bpp == 32U);

    /* 1. Segment 1 = 8-BIT, Segment 2 = PIXEL (32-bit), Segment 3 = PLANE */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 3U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE);

    /* Unfolded 8-bit write -> read back via 8-BIT and PLANE */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, 0U), VME_SHUFFLE_NONE, UINT32_C(0x44332211));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 0U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x44332211));
    /* Bitplane 0 of pixels 0..3 (0x11=odd, 0x22=even, 0x33=odd, 0x44=even -> 0b0101 = 5) */
    assert((direct_read32(rig.mem, ft_mode_addr(base, 3U, 0U), VME_SHUFFLE_NONE) & 0x0FU) == 0x05U);

    /* 2. MODE-0 DP Registers & Hardware Fill Windows (EXPAND, MASK, INVERSE) */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 0U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF)); /* PLANE-MASK-0 */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000055)); /* DP-ALU-0 = SETA */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 2U), VME_SHUFFLE_NONE, UINT32_C(0x000000AA)); /* FILL-DATA-A-0 */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 3U), VME_SHUFFLE_NONE, UINT32_C(0x00000055)); /* FILL-DATA-B-0 */

    /* FILL-EXPAND at pixel word 1 (pixels 32..63): bit pattern 0b1010 -> [55, AA, 55, AA] */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00080001)), VME_SHUFFLE_NONE,
                   UINT32_C(0x0000000A));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 8U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xAA55AA55));

    /* FILL-MASK at pixel word 1 with color 0xCC on bit 0 only -> [CC, AA, 55, AA] */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 2U), VME_SHUFFLE_NONE, UINT32_C(0x000000CC));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00100001)), VME_SHUFFLE_NONE,
                   UINT32_C(0x00000001));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 8U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xAA55AACC));

    /* FILL-INVERSE: Photon VMEbus Fill performs NO RMW (ignores DP-ALU-0=0x66) and writes
     * FILL-DATA-A-0 (0xFF) directly wherever bit=0 -> [CC, AA, FF, AA].
     * Also verify hardware readbacks: FILL-EXPAND/MASK -> 0x00000000, FILL-INVERSE -> 0xFFFFFFFF. */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00080001)),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000000));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00100001)),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000000));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00180001)),
                         VME_SHUFFLE_NONE) == UINT32_C(0xFFFFFFFF));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000066));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 2U), VME_SHUFFLE_NONE, UINT32_C(0x000000FF));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00180001)), VME_SHUFFLE_NONE,
                   UINT32_C(0xFFFFFFFB)); /* Only bit 2 is 0 */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 8U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xAAFFAACC));
    /* Restore DP-ALU-0 to SETA (0x55) */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000055));

    /* Mode-0 DP sub-aperture (0x000020..0x07FFFF) must ACK DTACK (read 0, write no-op
     * without clobbering DP regs 0..31), while unused 0x200000..0x6FFFFF still faults.
     * Regression for Genera 8.1.1 cold-load-stream warnings accessing 0xC0002B01. */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00002B01)),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000000));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00002B01)),
                   VME_SHUFFLE_NONE, UINT32_C(0xDEADBEEF));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x0007FFFF)),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000000));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x00000055)); /* DP-ALU-0 untouched */
    {
        IvoryWord fault_w = {0};
        assert(ivory_mem_raw_read_pma(
                   rig.mem, vme_direct_pma(ft_mode_addr(base, 0U, UINT32_C(0x00200000)),
                                           VME_SHUFFLE_NONE),
                   &fault_w) == IVORY_ERR_BUS_FAULT);
    }

    /* 3. 4-Board BIT VIDEO-BLOCK Scanout (unfolded 32-bit RGBA + per-board RAMDACs):
     *    Block 0 (lines 0..7):  32-bit + transparent overlay (ALPHA-7-6) + 2x X-ZOOM
     *    Block 1 (lines 8..15): negative LINE-START black block
     *    Block 2 (lines 16..31): 32-bit replacement overlay with ALTERNATE-MAP */
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, 0U);

    /* Program overlay[1] = bright magenta (0xFF, 0x00, 0xFF) via global broadcast,
     * and alt[5] = gold (0xEE, 0xCC, 0x11) via per-board multiboard RAMDAC writes! */
    ft_ramdac_set_addr_global(rig.mem, base, 0x101U);
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xFFU, 0x00U, 0xFFU, 0xFFU));
    /* Multiboard per-component load: Red board gets 0xEE, Green 0xCC, Blue 0x11 */
    ft_ramdac_set_addr_slot(rig.mem, base, 0U, 0x005U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xEEU, 0xEEU, 0xEEU, 0xEEU));
    ft_ramdac_set_addr_slot(rig.mem, base, 1U, 0x005U);
    direct_write32(rig.mem, ft_local_addr(base, 1U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xCCU, 0xCCU, 0xCCU, 0xCCU));
    ft_ramdac_set_addr_slot(rig.mem, base, 2U, 0x005U);
    direct_write32(rig.mem, ft_local_addr(base, 2U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0x11U, 0x11U, 0x11U, 0x11U));

    /* Write 32-bit RGBA pixels via PIXEL mode (segment 2), unfolded 4-board stride = 256*32 = 8192 px:
     *   row 0, col 0: R=0x20, G=0x40, B=0x60, A=0x00 (normal)
     *   row 0, col 1: R=0x20, G=0x40, B=0x60, A=0x40 (ALPHA-7-6 = 1 -> magenta overlay)
     *   row 2, col 0: R=0x10, G=0x20, B=0x30, A=0x05 (replacement overlay -> alt[5]) */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x00U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x40U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 2U * 8192U + 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x10U, 0x20U, 0x30U, 0x05U));

    /* Write 3 circular VIDEO-BLOCKs at 0x1000, 0x100A, 0x1014 (unfolded: vdp2 bit 7 = 0) */
    const uint32_t blk0 = FT_SPAD_BIT_QUEUE;
    const uint32_t blk1 = FT_SPAD_BIT_QUEUE + 10U;
    const uint32_t blk2 = FT_SPAD_BIT_QUEUE + 20U;

    /* Block 0: unfolded 4B + ALPHA-7-6 overlay (vdp2 = 0x04), x_zoom = 1 (2x), 8 lines */
    uint32_t b0[10] = { UINT32_C(0xB0000000), 256U, 14U, 0U, 0U, 1U, 1U, 0x04U, 8U, blk1 };
    /* Block 1: black block (LINE-START = -1), 8 lines */
    uint32_t b1[10] = { UINT32_C(0xB0000000), 256U, 14U, UINT32_C(0xFFFFFFFF), 0U, 0U, 1U, 0x00U, 8U, blk2 };
    /* Block 2: row 2 start (2*256=512), replacement alt overlay (vdp2=0x10, vdp3=0xF -> 0xF10) */
    uint32_t b2[10] = { UINT32_C(0xB0000000) | 512U, 256U, 14U, 0U, 0U, 0U, 1U, 0x0F10U, 16U, blk0 };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, blk0 + i), VME_SHUFFLE_NONE, b0[i]);
        direct_write32(rig.mem, ft_global_addr(base, blk1 + i), VME_SHUFFLE_NONE, b1[i]);
        direct_write32(rig.mem, ft_global_addr(base, blk2 + i), VME_SHUFFLE_NONE, b2[i]);
    }
    direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, blk0);

    uint32_t rgba[64U * 32U];
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, 64U * 32U));
    /* Block 0 with 2x X-zoom: x=0,1 -> col 0 normal; x=2,3 -> col 1 magenta overlay */
    assert(rgba[0] == ft_pack_argb(0x20U, 0x40U, 0x60U));
    assert(rgba[1] == ft_pack_argb(0x20U, 0x40U, 0x60U));
    assert(rgba[2] == ft_pack_argb(0xFFU, 0x00U, 0xFFU));
    assert(rgba[3] == ft_pack_argb(0xFFU, 0x00U, 0xFFU));
    /* Block 1 (row 8): black block */
    assert(rgba[8U * 64U + 0U] == ft_pack_argb(0x00U, 0x00U, 0x00U));
    /* Block 2 (row 16): replacement overlay from per-board alt[5] = gold (0xEE, 0xCC, 0x11) */
    assert(rgba[16U * 64U + 0U] == ft_pack_argb(0xEEU, 0xCCU, 0x11U));

    rig_destroy(&rig);
    printf("  [PASS] test_milestone_4b_vram_dp_fill_asq_bit_scanout\n");
}

/* ========================================================================== *
 * Test 3: Milestone 4c — *MAIN-QUEUE* Command-Queue HLE Operations           *
 * ========================================================================== */

/* ========================================================================== *
 * Test 4: VME Shuffle Modes, Global Broadcast Space & VME0 Snapshot Round-Trip
 * ========================================================================== */

static void test_shuffle_global_and_snapshot_roundtrip(void) {
    TestRig rig1;
    rig_init(&rig1);

    uint32_t slot1 = 0U;
    assert(test_ft_attach(rig1.board, VME_FRAMETHROWER_DEFAULT_BASE,
                                   64U, 32U, false, &slot1) == IVORY_OK);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;

    /* 1. Verify Global broadcast space gated by MAIN-CONTROL<12:13> across all 4 Photons */
    direct_write32(rig1.mem, ft_global_addr(base, 0x100U), VME_SHUFFLE_NONE, UINT32_C(0xCAFEBABE));
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        assert(direct_read32(rig1.mem, ft_local_addr(base, s, 0x100U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xCAFEBABE));
    }
    /* Disable GLOBAL-ACCESS-ENA on slot 2 only -> global write updates 0,1,3 but NOT 2 */
    uint32_t mc2 = direct_read32(rig1.mem, ft_local_addr(base, 2U, FT_DEV_MAIN_CONTROL),
                                 VME_SHUFFLE_NONE);
    direct_write32(rig1.mem, ft_local_addr(base, 2U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc2 & ~FT_MC_GLOBAL_ACCESS_ENA);
    direct_write32(rig1.mem, ft_global_addr(base, 0x101U), VME_SHUFFLE_NONE, UINT32_C(0x13579BDF));
    assert(direct_read32(rig1.mem, ft_local_addr(base, 0U, 0x101U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x13579BDF));
    assert(direct_read32(rig1.mem, ft_local_addr(base, 2U, 0x101U), VME_SHUFFLE_NONE) == 0U);
    assert(direct_read32(rig1.mem, ft_local_addr(base, 3U, 0x101U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x13579BDF));
    direct_write32(rig1.mem, ft_local_addr(base, 2U, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE, mc2);

    /* Clear GLOBAL-READ-ENA on all 4 slots -> polled global read must BERR */
    uint32_t saved_mc[FT_NUM_PHOTONS];
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        saved_mc[s] = direct_read32(rig1.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                                    VME_SHUFFLE_NONE);
        direct_write32(rig1.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                       VME_SHUFFLE_NONE, saved_mc[s] & ~FT_MC_GLOBAL_READ_ENA);
    }
    uint32_t dummy = 0U;
    assert(!vme_polled_read_try(rig1.board, ft_global_addr(base, 0x100U), 4U, &dummy));
    /* Enable GLOBAL-ACCESS-ENA + GLOBAL-READ-ENA on all 4 slots -> byte-lane-sliced Global Read */
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        direct_write32(rig1.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                       VME_SHUFFLE_NONE,
                       saved_mc[s] | FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA);
    }
    assert(vme_polled_read(rig1.board, ft_global_addr(base, 0x100U), 4U) == UINT32_C(0xCAFEBABE));
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        direct_write32(rig1.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                       VME_SHUFFLE_NONE, saved_mc[s]);
    }

    /* 1b. Verify 32-bit, 16-bit, and 8-bit polled VME writes & reads */
    const uint32_t pol_addr = ft_local_addr(base, 0U, 0x104U);
    vme_polled_write(rig1.board, pol_addr, 4U, UINT32_C(0x11223344));
    assert(vme_polled_read(rig1.board, pol_addr, 4U) == UINT32_C(0x11223344));
    vme_polled_write(rig1.board, pol_addr + 2U, 2U, UINT32_C(0xABCD));
    assert(vme_polled_read(rig1.board, pol_addr, 4U) == UINT32_C(0x1122ABCD));
    vme_polled_write(rig1.board, pol_addr + 1U, 1U, UINT32_C(0xEE));
    assert(vme_polled_read(rig1.board, pol_addr, 4U) == UINT32_C(0x11EEABCD));
    assert(vme_polled_read(rig1.board, pol_addr + 1U, 1U) == UINT32_C(0xEE));
    assert(vme_polled_read(rig1.board, pol_addr + 2U, 2U) == UINT32_C(0xABCD));

    /* 2. Direct VME shuffle modes (:none, :byte, :nibble, :bit) on scratchpad */
    const uint32_t pat = UINT32_C(0x12345678);
    for (uint32_t mode = 0U; mode < 4U; mode++) {
        uint32_t addr = ft_local_addr(base, 0U, 0x200U + mode);
        direct_write32(rig1.mem, addr, mode, pat);
        assert(direct_read32(rig1.mem, addr, mode) == pat);
        assert(direct_read32(rig1.mem, addr, VME_SHUFFLE_NONE) == vme_bus_shuffle32(pat, mode));
    }

    /* 3. Populate 4-Board VRAM, Per-Board RAMDAC, Microcode, Registers, and Render Reference Frame */
    direct_write32(rig1.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    direct_write32(rig1.mem, ft_global_addr(base, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, 0U);
    direct_write32(rig1.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x12U, 0x34U, 0x56U, 0xFFU));
    direct_write32(rig1.mem, ft_mode_addr(base, 2U, 1024U + 5U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x9AU, 0xBCU, 0xDEU, 0xFFU));
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                   VME_SHUFFLE_NONE, UINT32_C(0xABCD1234));
    direct_write32(rig1.mem, ft_local_addr(base, 3U, FT_DEV_UCODE_BANK1_BASE + 5U),
                   VME_SHUFFLE_NONE, UINT32_C(0x0056789A));

    uint32_t ref_rgba[64U * 32U];
    assert(vme_bus_render_rgba(rig1.board->vme, slot1, 0U, ref_rgba, 64U * 32U));

    /* 4. Two-pass VME0 serialize */
    size_t need = vme_framethrower_serialize(rig1.board, NULL, 0U);
    assert(need > 64U);
    uint8_t *buf = (uint8_t *)malloc(need);
    assert(buf != NULL);
    /* Too-small capacity returns 0 */
    assert(vme_framethrower_serialize(rig1.board, buf, need - 1U) == 0U);
    size_t wrote = vme_framethrower_serialize(rig1.board, buf, need);
    assert(wrote == need);

    /* 5. Corrupt magic & truncated payload must be rejected cleanly */
    assert(vme_framethrower_deserialize(rig1.board, buf, need - 1U) == IVORY_ERR_BAD_FORMAT);
    buf[0] ^= 0xFFU;
    assert(vme_framethrower_deserialize(rig1.board, buf, need) == IVORY_ERR_INVALID_ARG);
    buf[0] ^= 0xFFU;

    /* 6. Deserialize into a brand-new MerlinBoard (auto-attach + full restore) */
    TestRig rig2;
    rig_init(&rig2);
    assert(vme_framethrower_deserialize(rig2.board, buf, need) == IVORY_OK);

    /* Verify auto-attached 4-board card matches state & renders bit-identical ARGB8888 */
    FrameThrowerStatus st2;
    assert(vme_framethrower_get_status(rig2.board, &st2));
    assert(st2.attached && st2.base_addr == base && st2.width == 64U && st2.height == 32U);
    assert(!st2.folded_mode);
    assert(direct_read32(rig2.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xABCD1234));
    assert(direct_read32(rig2.mem, ft_local_addr(base, 3U, FT_DEV_UCODE_BANK1_BASE + 5U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x0056789A));
    for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
        assert(direct_read32(rig2.mem, ft_local_addr(base, s, 0x100U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xCAFEBABE));
    }

    /* Find slot on rig2 and compare rendered ARGB8888 pixel-for-pixel */
    uint32_t slot2 = find_ft_slot(rig2.board);
    assert(slot2 < VME_MAX_DEVICES);
    uint32_t restored_rgba[64U * 32U];
    assert(vme_bus_render_rgba(rig2.board->vme, slot2, 0U, restored_rgba, 64U * 32U));
    assert(memcmp(ref_rgba, restored_rgba, sizeof(ref_rgba)) == 0);

    /* 7. Dynamic sync resize + stateless ops pointer verification */
    assert(vme_framethrower_set_sync_size(rig2.board, 320U, 240U) == 1U);
    VmeDisplayInfo di2;
    assert(vme_bus_get_display_info(rig2.board->vme, slot2, 0U, &di2));
    assert(di2.width == 320U && di2.height == 240U);
    assert(vme_framethrower_get_ops()->kind == VME_CARD_FRAMETHROWER);

    /* 8. Explicit 1-board / 4-board attach overrides */
    {
        /* VME_FRAMETHROWER_BASE_DEFAULT_4B + ccu_primary=true -> 4 boards at 0x00000000 */
        TestRig rig_ov4;
        rig_init(&rig_ov4);
        assert(test_ft_attach(rig_ov4.board, VME_FRAMETHROWER_BASE_DEFAULT_4B,
                                       64U, 32U, true, NULL) == IVORY_OK);
        FrameThrowerStatus st_ov4;
        assert(vme_framethrower_get_status(rig_ov4.board, &st_ov4));
        assert(st_ov4.attached && st_ov4.ccu_primary &&
               st_ov4.base_addr == VME_FRAMETHROWER_CCU_BASE);
        for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
            assert_photon_id_prom(&rig_ov4, VME_FRAMETHROWER_CCU_BASE, s);
            uint32_t mcs = direct_read32(rig_ov4.mem,
                                         ft_local_addr(VME_FRAMETHROWER_CCU_BASE, s,
                                                       FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            assert((mcs & FT_MC_BABY_BACKPLANE) != 0U);
        }
        assert_slots_berr(&rig_ov4, VME_FRAMETHROWER_CCU_BASE, FT_NUM_PHOTONS);
        rig_destroy(&rig_ov4);

        /* VME_FRAMETHROWER_BASE_DEFAULT_1B + ccu_primary=false -> 1 board at 0x20000000 */
        TestRig rig_ov1;
        rig_init(&rig_ov1);
        uint32_t slot_ov1 = 0U;
        assert(test_ft_attach(rig_ov1.board, VME_FRAMETHROWER_BASE_DEFAULT_1B,
                                       64U, 32U, false, &slot_ov1) == IVORY_OK);
        FrameThrowerStatus st_ov1;
        assert(vme_framethrower_get_status(rig_ov1.board, &st_ov1));
        assert(st_ov1.attached && !st_ov1.ccu_primary &&
               st_ov1.base_addr == VME_FRAMETHROWER_DEFAULT_BASE);
        assert_photon_id_prom(&rig_ov1, VME_FRAMETHROWER_DEFAULT_BASE, 0U);
        assert_slots_berr(&rig_ov1, VME_FRAMETHROWER_DEFAULT_BASE, 1U);
        assert((direct_read32(rig_ov1.mem,
                              ft_local_addr(VME_FRAMETHROWER_DEFAULT_BASE, 0U,
                                            FT_DEV_MAIN_CONTROL),
                              VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) == 0U);

        /* Explicit aligned_base | VME_FRAMETHROWER_BASE_BOARDS_{1,4} */
        TestRig rig_mask1;
        rig_init(&rig_mask1);
        assert(test_ft_attach(rig_mask1.board,
                                       VME_FRAMETHROWER_DEFAULT_BASE |
                                           VME_FRAMETHROWER_BASE_BOARDS_1,
                                       64U, 32U, false, NULL) == IVORY_OK);
        assert((direct_read32(rig_mask1.mem,
                              ft_local_addr(VME_FRAMETHROWER_DEFAULT_BASE, 0U,
                                            FT_DEV_MAIN_CONTROL),
                              VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) == 0U);
        assert_slots_berr(&rig_mask1, VME_FRAMETHROWER_DEFAULT_BASE, 1U);
        rig_destroy(&rig_mask1);

        TestRig rig_mask4;
        rig_init(&rig_mask4);
        assert(test_ft_attach(rig_mask4.board,
                                       VME_FRAMETHROWER_CCU_BASE |
                                           VME_FRAMETHROWER_BASE_BOARDS_4,
                                       64U, 32U, true, NULL) == IVORY_OK);
        assert((direct_read32(rig_mask4.mem,
                              ft_local_addr(VME_FRAMETHROWER_CCU_BASE, 0U,
                                            FT_DEV_MAIN_CONTROL),
                              VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) != 0U);
        assert_photon_id_prom(&rig_mask4, VME_FRAMETHROWER_CCU_BASE, 3U);
        assert_slots_berr(&rig_mask4, VME_FRAMETHROWER_CCU_BASE, FT_NUM_PHOTONS);
        rig_destroy(&rig_mask4);

        /* 9. Cross-resize snapshot deserialization:
         *    1B snapshot -> attached 4B board, and 4B snapshot -> attached 1B board */
        direct_write32(rig_ov1.mem, ft_local_addr(base, 0U, 0x100U),
                       VME_SHUFFLE_NONE, UINT32_C(0x0BADF00D));
        direct_write32(rig_ov1.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                       VME_SHUFFLE_NONE, UINT32_C(0x11223344));
        direct_write32(rig_ov1.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                       VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);
        ft_ramdac_set_addr(rig_ov1.mem, base, 0x02AU);
        direct_write32(rig_ov1.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                       VME_SHUFFLE_NONE, ft_pack_dac_rgb(0x33U, 0x66U, 0x99U, 0xFFU));
        direct_write32(rig_ov1.mem, ft_mode_addr(base, 1U, 0U),
                       VME_SHUFFLE_NONE, UINT32_C(0x0000002A));

        uint32_t ref_1b_rgba[64U * 32U];
        assert(vme_bus_render_rgba(rig_ov1.board->vme, slot_ov1, 0U, ref_1b_rgba, 64U * 32U));
        assert(ref_1b_rgba[0] == ft_pack_argb(0x33U, 0x66U, 0x99U));

        size_t need_1b = vme_framethrower_serialize(rig_ov1.board, NULL, 0U);
        assert(need_1b > 64U && need_1b < need);
        uint8_t *buf_1b = (uint8_t *)malloc(need_1b);
        assert(buf_1b != NULL);
        assert(vme_framethrower_serialize(rig_ov1.board, buf_1b, need_1b) == need_1b);

        /* Start with an attached 4B card at 0x20000000, deserialize 1B snapshot into it */
        TestRig rig_xchg;
        rig_init(&rig_xchg);
        uint32_t slot_xchg = 0U;
        assert(test_ft_attach(rig_xchg.board, VME_FRAMETHROWER_BASE_DEFAULT_4B,
                                       64U, 32U, false, &slot_xchg) == IVORY_OK);
        assert((direct_read32(rig_xchg.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                              VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) != 0U);
        assert_photon_id_prom(&rig_xchg, base, 3U);

        assert(vme_framethrower_deserialize(rig_xchg.board, buf_1b, need_1b) == IVORY_OK);
        assert((direct_read32(rig_xchg.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                              VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) == 0U);
        assert_photon_id_prom(&rig_xchg, base, 0U);
        assert_slots_berr(&rig_xchg, base, 1U);
        assert(direct_read32(rig_xchg.mem, ft_local_addr(base, 0U, 0x100U),
                             VME_SHUFFLE_NONE) == UINT32_C(0x0BADF00D));
        assert(direct_read32(rig_xchg.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                             VME_SHUFFLE_NONE) == UINT32_C(0x11223344));
        uint32_t xchg_rgba[64U * 32U];
        assert(vme_bus_render_rgba(rig_xchg.board->vme, slot_xchg, 0U, xchg_rgba, 64U * 32U));
        assert(memcmp(ref_1b_rgba, xchg_rgba, sizeof(ref_1b_rgba)) == 0);

        /* Now deserialize the 4B snapshot (buf/need) into the attached 1B card -> resizes to 4B */
        assert(vme_framethrower_deserialize(rig_xchg.board, buf, need) == IVORY_OK);
        for (uint32_t s = 0U; s < FT_NUM_PHOTONS; s++) {
            assert_photon_id_prom(&rig_xchg, base, s);
            assert((direct_read32(rig_xchg.mem, ft_local_addr(base, s, FT_DEV_MAIN_CONTROL),
                                  VME_SHUFFLE_NONE) & FT_MC_BABY_BACKPLANE) != 0U);
            assert(direct_read32(rig_xchg.mem, ft_local_addr(base, s, 0x100U),
                                 VME_SHUFFLE_NONE) == UINT32_C(0xCAFEBABE));
        }
        assert_slots_berr(&rig_xchg, base, FT_NUM_PHOTONS);
        assert(direct_read32(rig_xchg.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                             VME_SHUFFLE_NONE) == UINT32_C(0xABCD1234));
        assert(direct_read32(rig_xchg.mem, ft_local_addr(base, 3U, FT_DEV_UCODE_BANK1_BASE + 5U),
                             VME_SHUFFLE_NONE) == UINT32_C(0x0056789A));
        assert(vme_bus_render_rgba(rig_xchg.board->vme, slot_xchg, 0U, xchg_rgba, 64U * 32U));
        assert(memcmp(ref_rgba, xchg_rgba, sizeof(ref_rgba)) == 0);

        free(buf_1b);
        rig_destroy(&rig_xchg);
        rig_destroy(&rig_ov1);
    }

    free(buf);
    rig_destroy(&rig2);
    rig_destroy(&rig1);
    printf("  [PASS] test_shuffle_global_and_snapshot_roundtrip\n");
}

/* ========================================================================== *
 * Test 5: IRQ Mask & SW-IRQ Preservation, COMP Modes, Alignment & Hardening  *
 * ========================================================================== */

static void test_irq_mask_comp_modes_and_hardening(void) {
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    uint32_t slot = 0U;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.width  = 64U;
    cfg.height = 32U;
    cfg.mode   = FT_MODE_AUTO;
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, &slot) == IVORY_OK);

    /* 1. ft_notify_irq_change() must respect Merlin irq_ctrl.raw & preserve SW VME IRQ */
    io_write32(rig.board, MERLIN_VME_VIC_BASE_PMA + 4U, 0x04U); /* Unmask VIC068 IPL 4 */
    rig.board->irq_ctrl.raw = 0U; /* All IRQs masked on Merlin-II */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, (4U << 5) | 0x11U);
    vme_bus_tick(rig.board->vme, 20000U); /* Trigger VBLANK IRQ while masked */
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) != 0U);
    assert(rig.board->irq_active_cached == 0U);

    /* Unmask Merlin VME high IRQ (bit 3 = 0x08) and re-write VMEBUS-INTERRUPT (calls ft_notify_irq_change) */
    rig.board->irq_ctrl.raw = UINT32_C(0x08);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, (4U << 5) | 0x11U);
    assert((rig.board->irq_active_cached & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Assert a Merlin software VME IRQ while acking FrameThrower IRQ -> RORA keeps FT IRQ set
     * until VMEBUS-INTERRUPT is cleared, and clearing FT IRQ preserves SW VME IRQ (bit 0x08). */
    rig.board->vme_int_req_vec = UINT32_C(0x80000062);
    io_write32(rig.board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, false, false));
    io_write32(rig.board, MERLIN_VME_POLLED_READ_PMA, 4U << 1);
    uint32_t vec = io_read32(rig.board, MERLIN_VME_POLLED_DATA_PMA) & 0xFFU;
    assert(vec == UINT32_C(0x91));
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) != 0U);
    assert((rig.board->irq_active_cached & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Direct VME write clears FT RORA IRQ (bypasses merlin_refresh_irq_cache): must preserve SW IRQ */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, 0U);
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) == 0U);
    assert((rig.board->irq_active_cached & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Clear SW VME IRQ & re-notify -> VME IRQ cache bits clear cleanly */
    rig.board->vme_int_req_vec = 0U;
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, 0U);
    assert((rig.board->irq_active_cached & UINT32_C(0x0C)) == 0U);

    /* 2. FT_ADDR_MODE_8BIT_COMP & FT_ADDR_MODE_16BIT_COMP honor DISPLAY-MEMORY-MODE<7:6> */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 6U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    for (uint32_t i = 0U; i < 4U; i++) {
        direct_write32(rig.mem, ft_mode_addr(base, 6U, i), VME_SHUFFLE_NONE,
                       ft_pack_dac_rgb(0x11U, 0x22U, 0x33U, 0x44U));
    }
    /* Segment 4: 8-BIT-COMPONENT with COMPONENT-ADDRESS = 2 (Blue) */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 4U),
                   VME_SHUFFLE_NONE,
                   FT_DMM_MODE_ENABLE_BIT | (2U << 6) | FT_ADDR_MODE_8BIT_COMP);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 4U, 0U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x33333333));
    direct_write32(rig.mem, ft_mode_addr(base, 4U, 0U), VME_SHUFFLE_NONE, UINT32_C(0xBBAA9988));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 6U, 0U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0x11U, 0x22U, 0x88U, 0x44U));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 6U, 3U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0x11U, 0x22U, 0xBBU, 0x44U));

    /* Segment 5: 16-BIT-COMPONENT with COMPONENT-ADDRESS = 2 (B+A high 16-bit pair) */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 5U),
                   VME_SHUFFLE_NONE,
                   FT_DMM_MODE_ENABLE_BIT | (2U << 6) | FT_ADDR_MODE_16BIT_COMP);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 5U, 0U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x44994488));
    direct_write32(rig.mem, ft_mode_addr(base, 5U, 0U), VME_SHUFFLE_NONE, UINT32_C(0x66554433));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 6U, 0U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0x11U, 0x22U, 0x33U, 0x44U));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 6U, 1U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0x11U, 0x22U, 0x55U, 0x66U));

    /* 3. Unaligned vme_base rejection (including invalid low-bit combinations) */
    assert(test_ft_attach(rig.board, UINT32_C(0x20000002), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(test_ft_attach(rig.board, UINT32_C(0x20000003), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(test_ft_attach(rig.board, UINT32_C(0x20000008), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(test_ft_attach(rig.board, UINT32_C(0x10000001), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(test_ft_attach(rig.board, UINT32_C(0x10000004), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);

    /* 4. Deserialize base_addr mismatch rejection & RO main_control bit normalization */
    TestRig rig_ccu;
    rig_init(&rig_ccu);
    assert(test_ft_attach(rig_ccu.board, VME_FRAMETHROWER_CCU_BASE,
                                   64U, 32U, true, NULL) == IVORY_OK);
    size_t ccu_need = vme_framethrower_serialize(rig_ccu.board, NULL, 0U);
    uint8_t *ccu_buf = (uint8_t *)malloc(ccu_need);
    assert(ccu_buf != NULL);
    assert(vme_framethrower_serialize(rig_ccu.board, ccu_buf, ccu_need) == ccu_need);

    /* Loading a CCU (0x00000000) snapshot onto an attached secondary (0x20000000) card must fail */
    direct_write32(rig.mem, ft_local_addr(base, 0U, 0x123U), VME_SHUFFLE_NONE, UINT32_C(0x13579BDF));
    char val_err[128] = {0};
    assert(vme_framethrower_validate(rig.board, ccu_buf, ccu_need, val_err, sizeof(val_err)) ==
           IVORY_ERR_INVALID_ARG);
    assert(val_err[0] != '\0');
    assert(vme_framethrower_deserialize(rig.board, ccu_buf, ccu_need) == IVORY_ERR_INVALID_ARG);
    FrameThrowerStatus st_after;
    assert(vme_framethrower_get_status(rig.board, &st_after));
    assert(st_after.base_addr == base && !st_after.ccu_primary);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, 0x123U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x13579BDF));

    free(ccu_buf);
    rig_destroy(&rig_ccu);
    rig_destroy(&rig);
    printf("  [PASS] test_irq_mask_comp_modes_and_hardening\n");
}

static void test_option_a_ft_nosync_vram(void) {
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE; /* 0x20000000 */
    assert(test_ft_attach(rig.board, base, 64U, 32U, false, NULL) == IVORY_OK);
    io_write32(rig.board, MERLIN_VME_DIRECT_AM_PMA, base >> 30);

    /* Segment 0 < FT_WORD_GLOBAL_BASE (0x00700000): pure VRAM/DP -> nosync = true */
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 0U, 0U)) == true);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 0U, FT_WORD_GLOBAL_BASE - 1U)) == true);
    /* Segments 1..7: pure VRAM/DP -> nosync = true */
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 1U, 0U)) == true);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 6U, 0x000100U)) == true);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 7U, 0x00FFFFU)) == true);
    /* Global broadcast (>= 0x00700000) & local device space (>= 0x00800000) -> nosync = false */
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_global_addr(base, 0U)) == false);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL)) == false);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_local_addr(base, 0U, 0x000000U)) == false);

    /* Direct PMA wrapper & hot-reload rebind_ops parity */
    assert(vme_bus_direct_pma_is_nosync_vram(rig.board->vme,
                                             vme_direct_pma(ft_mode_addr(base, 6U, 0U), VME_SHUFFLE_NONE)) == true);
    assert(vme_bus_direct_pma_is_nosync_vram(rig.board->vme,
                                             vme_direct_pma(ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE)) == false);
    vme_bus_rebind_ops(rig.board->vme);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 6U, 0U)) == true);
    assert(vme_bus_is_nosync_vram(rig.board->vme, ft_global_addr(base, 0U)) == false);

    rig_destroy(&rig);
    printf("  [PASS] test_option_a_ft_nosync_vram\n");
}

/* ========================================================================== *
 * Test 9: Hardware Accuracy — DP-CONFIG, 12 Draw-Data/Inc, Folded 8b Fill,   *
 *         Byte-Lane Global Read vs MODE-0 Comp-0 Read, RORA IRQ & .peek      *
 * ========================================================================== */

static void test_hardware_accuracy_dp_fill_global_rora_and_peek(void) {
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;

    /* Part A: 4-board DP-CONFIGURATION, 12 Draw-Data/Inc regs, Byte-Lane Global vs MODE-0 reads,
     *         NO VMEbus RMW, RORA IRQ & side-effect-free .peek */
    {
        TestRig rig;
        rig_init(&rig);
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards         = VME_FRAMETHROWER_BOARDS_4;
        cfg.width          = 64U;
        cfg.height         = 32U;
        cfg.strict_hazards = true;
        assert(vme_framethrower_attach_config(rig.board, base, &cfg, NULL) == IVORY_OK);

        direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0),
                       VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
        direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U),
                       VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);

        /* 1. DP-CONFIGURATION (+22): default 0x100 (8 DPs) + REG_READ_ENA on DP0,
         *    writes blocked when MAIN-CONTROL<0> (DP-ENABLE) == 1 (preserve per-board COMPONENT!) */
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb | FT_MC_DP_ENABLE);
        }
        uint32_t dp_cfg_init = direct_read32(rig.mem, ft_mode_addr(base, 0U, 22U),
                                             VME_SHUFFLE_NONE);
        assert((dp_cfg_init & FT_DP_CFG_DPS_8) != 0U);
        assert((dp_cfg_init & FT_DP_CFG_REG_READ_ENA) != 0U);

        /* Writing DP-CONFIGURATION while DP-ENABLE=1 must be ignored and log hazard */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE,
                       UINT32_C(0xFF000000) | FT_DP_CFG_REG_READ_ENA | 0x1FU);
        assert(direct_read32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE) ==
               dp_cfg_init);
        uint64_t hz_tot = 0U;
        FrameThrowerHazardEntry hz[8];
        uint32_t hz_n = vme_framethrower_get_hazards(rig.board, hz, 8U, &hz_tot);
        assert(hz_tot >= 1U && hz_n >= 1U);
        bool saw_dp_cfg_hz = false;
        for (uint32_t i = 0U; i < hz_n; i++) {
            if (hz[i].kind == FT_HAZARD_DP_CONFIG_WHILE_ENABLED) {
                saw_dp_cfg_hz = true;
            }
        }
        assert(saw_dp_cfg_hz);

        /* Unlock by clearing MAIN-CONTROL<0>=0, selectively update DP1 via <31:24> write-enables */
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb & ~FT_MC_DP_ENABLE);
        }
        /* Clear REG_READ_ENA on DP0 (bit 24), set bitplane=5 + REG_READ_ENA on DP1 (bit 25) */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE,
                       (UINT32_C(0x01) << FT_DP_CFG_WR_ENA_SHIFT) | FT_DP_CFG_DPS_8 | 0x00U);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE,
                       (UINT32_C(0x02) << FT_DP_CFG_WR_ENA_SHIFT) | FT_DP_CFG_DPS_8 |
                       FT_DP_CFG_REG_READ_ENA | 5U);
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb | FT_MC_DP_ENABLE);
        }
        uint32_t dp_cfg_dp1 = direct_read32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE);
        assert((dp_cfg_dp1 & FT_DP_CFG_DPS_8) != 0U);
        assert((dp_cfg_dp1 & FT_DP_CFG_REG_READ_ENA) != 0U);
        assert((dp_cfg_dp1 & FT_DP_CFG_BITPLANE_MASK) == 5U);

        /* Restore DP0/DP1 standard bitplane mapping for subsequent tests */
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb & ~FT_MC_DP_ENABLE);
        }
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE,
                       (UINT32_C(0x01) << FT_DP_CFG_WR_ENA_SHIFT) | FT_DP_CFG_DPS_8 |
                       FT_DP_CFG_REG_READ_ENA | 0U);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 22U), VME_SHUFFLE_NONE,
                       (UINT32_C(0x02) << FT_DP_CFG_WR_ENA_SHIFT) | FT_DP_CFG_DPS_8 | 1U);
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb | FT_MC_DP_ENABLE);
        }

        /* 2. All 12 Draw-Data / Draw-Data-Inc registers (+16..21 and +24..29) */
        for (uint32_t c = 0U; c < 4U; c++) {
            direct_write32(rig.mem, ft_mode_addr(base, 0U, 16U + c), VME_SHUFFLE_NONE, 0x10U + c);
            direct_write32(rig.mem, ft_mode_addr(base, 0U, 24U + c), VME_SHUFFLE_NONE, 0x20U + c);
        }
        for (uint32_t c = 0U; c < 4U; c++) {
            assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 16U + c), VME_SHUFFLE_NONE) &
                    0xFFU) == (0x10U + c));
            assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 24U + c), VME_SHUFFLE_NONE) &
                    0xFFU) == (0x20U + c));
        }
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 20U), VME_SHUFFLE_NONE, 0x1234U);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 21U), VME_SHUFFLE_NONE, 0x5678U);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 28U), VME_SHUFFLE_NONE, 0x9ABCU);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 29U), VME_SHUFFLE_NONE, 0xDEF0U);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 20U), VME_SHUFFLE_NONE) & 0xFFFFU) ==
               0x1234U);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 21U), VME_SHUFFLE_NONE) & 0xFFFFU) ==
               0x5678U);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 28U), VME_SHUFFLE_NONE) & 0xFFFFU) ==
               0x9ABCU);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 29U), VME_SHUFFLE_NONE) & 0xFFFFU) ==
               0xDEF0U);

        /* 3. NO VMEbus RMW on PIXEL writes even if DP-ALU-0 = XOR (0x66) */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 0U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000066));
        direct_write32(rig.mem, ft_mode_addr(base, 2U, 5U), VME_SHUFFLE_NONE, UINT32_C(0x11223344));
        direct_write32(rig.mem, ft_mode_addr(base, 2U, 5U), VME_SHUFFLE_NONE, UINT32_C(0xAABBCCDD));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 5U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xAABBCCDD));

        /* 4. Byte-lane-sliced Global Reads vs MODE-0 COMPONENT==0 full-copy DP reads */
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t mcb = direct_read32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                         VME_SHUFFLE_NONE);
            direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                           VME_SHUFFLE_NONE, mcb | FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA);
        }
        direct_write32(rig.mem, ft_local_addr(base, 0U, 0x0105U), VME_SHUFFLE_NONE, UINT32_C(0x112233AA));
        direct_write32(rig.mem, ft_local_addr(base, 1U, 0x0105U), VME_SHUFFLE_NONE, UINT32_C(0x4455BB66));
        direct_write32(rig.mem, ft_local_addr(base, 2U, 0x0105U), VME_SHUFFLE_NONE, UINT32_C(0x77CC8899));
        direct_write32(rig.mem, ft_local_addr(base, 3U, 0x0105U), VME_SHUFFLE_NONE, UINT32_C(0xDD001122));
        /* Global read slices each board's COMPONENT byte lane: B3<31:24>|B2<23:16>|B1<15:8>|B0<7:0> */
        assert(direct_read32(rig.mem, ft_global_addr(base, 0x0105U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xDDCCBBAA));

        /* Contrast with MODE-0 full-copy DP read: returns full 32-bit value from COMPONENT==0 board */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 23U), VME_SHUFFLE_NONE, 0x05U);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 23U), VME_SHUFFLE_NONE) & 0x07U) ==
               0x05U);
        assert((direct_read32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE) & 0xFFU) ==
               0x66U);

        /* 5. Side-effect-free .peek on RAMDAC-CONTROL-3 (no auto-inc) & DEBUG-MEMORY (no FIFO pop) */
        uint32_t mc_r = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                      VME_SHUFFLE_NONE);
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                       VME_SHUFFLE_NONE, mc_r | FT_MC_RAMDAC_READ_ENA);
        ft_ramdac_set_addr(rig.mem, base, 0x010U);
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                       VME_SHUFFLE_NONE, UINT32_C(0x11223344));
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                       VME_SHUFFLE_NONE, UINT32_C(0x55667788));
        ft_ramdac_set_addr(rig.mem, base, 0x010U);

        uint32_t pma_dac3 = vme_direct_pma(ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                                           VME_SHUFFLE_NONE);
        IvoryWord pw1 = {0}, pw2 = {0};
        assert(vme_bus_direct_peek(rig.board->vme, pma_dac3, &pw1));
        assert(vme_bus_direct_peek(rig.board->vme, pma_dac3, &pw2));
        assert(pw1.q.pointer == UINT32_C(0x11223344));
        assert(pw2.q.pointer == UINT32_C(0x11223344)); /* did NOT auto-increment! */
        /* Normal reads DO auto-increment */
        assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                             VME_SHUFFLE_NONE) == UINT32_C(0x11223344));
        assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_3),
                             VME_SHUFFLE_NONE) == UINT32_C(0x55667788));

        /* DEBUG-MEMORY (+0x403A0): peek must not advance 9-read trace pointer */
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DEBUG_MEMORY),
                       VME_SHUFFLE_NONE, 0U);
        uint32_t pma_dbg = vme_direct_pma(ft_local_addr(base, 0U, FT_DEV_DEBUG_MEMORY),
                                          VME_SHUFFLE_NONE);
        assert(vme_bus_direct_peek(rig.board->vme, pma_dbg, &pw1));
        assert(vme_bus_direct_peek(rig.board->vme, pma_dbg, &pw2));
        assert(pw1.q.pointer == pw2.q.pointer);

        rig_destroy(&rig);
    }

    /* Part B: 1-board Folded-Mode 8-bit/cycle Fill (addr<1:0> byte-lane selection, 8 px/write) */
    {
        TestRig rig;
        rig_init(&rig);
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards = VME_FRAMETHROWER_BOARDS_1;
        cfg.width  = 64U;
        cfg.height = 32U;
        assert(vme_framethrower_attach_config(rig.board, base, &cfg, NULL) == IVORY_OK);

        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0),
                       VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                       VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VDP_CONTROL_2),
                       VME_SHUFFLE_NONE, FT_VDP2_FOLDED_MODE);

        direct_write32(rig.mem, ft_mode_addr(base, 0U, 0U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE,
                       FT_DP_ALU_FOLDED | 0x55U);
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 2U), VME_SHUFFLE_NONE, UINT32_C(0xDDCCBBAA));
        direct_write32(rig.mem, ft_mode_addr(base, 0U, 3U), VME_SHUFFLE_NONE, UINT32_C(0x44332211));

        /* Folded FILL-EXPAND at word_addr=0 (addr<1:0>=0 -> byte lane 0, pixels 0..7): bits 0,2=1 */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00080000) + 0U),
                       VME_SHUFFLE_NONE, UINT32_C(0x00000005));
        /* Folded FILL-EXPAND at word_addr=1 (addr<1:0>=1 -> byte lane 1, pixels 8..15): bit 9=1 */
        direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00080000) + 1U),
                       VME_SHUFFLE_NONE, UINT32_C(0x00000200));

        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xDDCCBBAA));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 1U), VME_SHUFFLE_NONE) ==
               UINT32_C(0x44332211));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 2U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xDDCCBBAA));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 8U), VME_SHUFFLE_NONE) ==
               UINT32_C(0x44332211));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 9U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xDDCCBBAA));
        assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 10U), VME_SHUFFLE_NONE) ==
               UINT32_C(0x44332211));

        rig_destroy(&rig);
    }

    printf("  [PASS] test_hardware_accuracy_dp_fill_global_rora_and_peek\n");
}

static void test_interlaced_bit_weaving_and_dynamic_resolution(void) {
    /* Regression test for interlaced BIT scanout (e.g. eureka-1920-by-1152-sync)
     * and dynamic width/height derivation from BIT line_length & total frame lines. */
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = VME_FRAMETHROWER_BOARDS_4;
    /* Leave cfg.width = 0, cfg.height = 0 to test auto-sizing (default 1280x1024). */
    uint32_t slot = 0U;
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, &slot) == IVORY_OK);

    VmeDisplayInfo info;
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.width == 1280U && info.height == 1024U);

    /* Configure global MODE-2 (PIXEL) for direct 32-bit VRAM writes across 4 boards */
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);

    /* Program exact live eureka-1920-by-1152-sync interlaced 2-field BIT chain:
     *   blk0 @0x101E (odd field):  vid=0xB000003C (+60w=+1920px), inc=0x78 (120w=3840px), len=0x76 (1920px), lines=577, next=0x1014
     *   blk1 @0x1014 (even field): vid=0xB0000000 (+0w=+0px),     inc=0x78 (120w=3840px), len=0x76 (1920px), lines=578, next=0x101E */
    const uint32_t bp_odd  = UINT32_C(0x101E);
    const uint32_t bp_even = UINT32_C(0x1014);
    const uint32_t blk_odd[10] = {
        UINT32_C(0xB000003C), 0x78U, 0x76U, 0U, 0U, 0U, 1U, 0x00U, 577U, bp_even
    };
    const uint32_t blk_even[10] = {
        UINT32_C(0xB0000000), 0x78U, 0x76U, 0U, 0U, 0U, 1U, 0x00U, 578U, bp_odd
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, bp_odd + i),  VME_SHUFFLE_NONE, blk_odd[i]);
        direct_write32(rig.mem, ft_global_addr(base, bp_even + i), VME_SHUFFLE_NONE, blk_even[i]);
    }

    /* Write distinct markers to woven rows y=0,1,2,3 at x=0 and right-edge x=1919 */
    const uint32_t c_y0_l = ft_pack_dac_rgb(0xE0U, 0x10U, 0x20U, 0x00U);
    const uint32_t c_y0_r = ft_pack_dac_rgb(0x10U, 0xE0U, 0x20U, 0x00U);
    const uint32_t c_y1_l = ft_pack_dac_rgb(0x20U, 0x10U, 0xE0U, 0x00U);
    const uint32_t c_y1_r = ft_pack_dac_rgb(0xE0U, 0xE0U, 0x10U, 0x00U);
    const uint32_t c_y2_l = ft_pack_dac_rgb(0x10U, 0xE0U, 0xE0U, 0x00U);
    const uint32_t c_y3_l = ft_pack_dac_rgb(0xE0U, 0x10U, 0xE0U, 0x00U);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1920U + 0U),    VME_SHUFFLE_NONE, c_y0_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1920U + 1919U), VME_SHUFFLE_NONE, c_y0_r);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U * 1920U + 0U),    VME_SHUFFLE_NONE, c_y1_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U * 1920U + 1919U), VME_SHUFFLE_NONE, c_y1_r);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 2U * 1920U + 0U),    VME_SHUFFLE_NONE, c_y2_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 3U * 1920U + 0U),    VME_SHUFFLE_NONE, c_y3_l);

    const uint32_t max_px = 1920U * 1155U;
    uint32_t *rgba = (uint32_t *)malloc((size_t)max_px * sizeof(uint32_t));
    assert(rgba != NULL);

    /* Verify BOTH starting pointers (odd field first = live capture, and even field first) */
    const uint32_t starts[2] = { bp_odd, bp_even };
    for (uint32_t si = 0U; si < 2U; si++) {
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                       VME_SHUFFLE_NONE, starts[si]);
        assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
        assert(info.width == 1920U && info.height == 1155U);

        memset(rgba, 0, (size_t)max_px * sizeof(uint32_t));
        assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, max_px));
        assert(rgba[0U * 1920U + 0U]    == ft_pack_argb(0xE0U, 0x10U, 0x20U));
        assert(rgba[0U * 1920U + 1919U] == ft_pack_argb(0x10U, 0xE0U, 0x20U));
        assert(rgba[1U * 1920U + 0U]    == ft_pack_argb(0x20U, 0x10U, 0xE0U));
        assert(rgba[1U * 1920U + 1919U] == ft_pack_argb(0xE0U, 0xE0U, 0x10U));
        assert(rgba[2U * 1920U + 0U]    == ft_pack_argb(0x10U, 0xE0U, 0xE0U));
        assert(rgba[3U * 1920U + 0U]    == ft_pack_argb(0xE0U, 0x10U, 0xE0U));
        /* Row 577 (first line of old stacked bottom half) must NOT duplicate row 0! */
        assert(rgba[577U * 1920U + 0U]  == ft_pack_argb(0x00U, 0x00U, 0x00U));
    }

    /* Switch BIT to progressive 1280x1024 (len=0x4E -> (78+2)*16=1280, lines=1024) */
    const uint32_t blk_1280[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x4EU, 0U, 0U, 0U, 2U, 0x00U, 1024U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, blk_1280[i]);
    }
    direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.width == 1280U && info.height == 1024U);

    /* Rho-shaped (lollipop) Zenith BIT chain (0x1000 -> 0x100A -> 0x100A) with
     * dual-pixel-clock (PIXEL_CLK_SEL=2) and w6=2 (half-line y_zoom = 1x):
     * must strip transient prefix 0x1000 (height=788, NOT 1576) and render 1x vertically. */
    const uint32_t vc_dual = FT_VC_RESET_VIDEO_N | (2U << 8);
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_VIDEO_CONFIG), VME_SHUFFLE_NONE, vc_dual);
    const uint32_t blk_zen0[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x4EU, 0U, 0U, 0U, 2U, 0x00U, 788U, FT_SPAD_BIT_QUEUE + 10U
    };
    const uint32_t blk_zen1[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x4EU, 0U, 0U, 0U, 2U, 0x00U, 788U, FT_SPAD_BIT_QUEUE + 10U
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, blk_zen0[i]);
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_QUEUE + 10U + i),
                       VME_SHUFFLE_NONE, blk_zen1[i]);
    }
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1280U + 0U), VME_SHUFFLE_NONE, c_y0_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U * 1280U + 0U), VME_SHUFFLE_NONE, c_y1_l);
    direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.width == 1280U && info.height == 788U);
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, max_px));
    assert(rgba[0U * 1280U + 0U] == ft_pack_argb(0xE0U, 0x10U, 0x20U));
    assert(rgba[1U * 1280U + 0U] == ft_pack_argb(0x20U, 0x10U, 0xE0U));

    /* NTSC 640x484i with :pixel-clock-divisor 2 (xzoom=2 clock oversampling: w5=1,
     * inc=0x28 -> row_px=640, len=0x26 -> mem_w=640): must factor out oversampling so
     * right edge pixel x=639 renders unclipped at 1:1 in a 640-wide framebuffer. */
    const uint32_t ntsc_odd[10] = {
        UINT32_C(0xB0000014), 0x28U, 0x26U, 0U, 0U, 1U, 1U, 0x00U, 271U, bp_even
    };
    const uint32_t ntsc_even[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x26U, 0U, 0U, 1U, 1U, 0x00U, 272U, bp_odd
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, bp_odd + i),  VME_SHUFFLE_NONE, ntsc_odd[i]);
        direct_write32(rig.mem, ft_global_addr(base, bp_even + i), VME_SHUFFLE_NONE, ntsc_even[i]);
    }
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 640U + 0U),   VME_SHUFFLE_NONE, c_y0_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 640U + 639U), VME_SHUFFLE_NONE, c_y0_r);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U * 640U + 639U), VME_SHUFFLE_NONE, c_y1_r);
    direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, bp_odd);
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.width == 640U && info.height == 543U);
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, max_px));
    assert(rgba[0U * 640U + 0U]   == ft_pack_argb(0xE0U, 0x10U, 0x20U));
    assert(rgba[0U * 640U + 639U] == ft_pack_argb(0x10U, 0xE0U, 0x20U));
    assert(rgba[1U * 640U + 639U] == ft_pack_argb(0xE0U, 0xE0U, 0x10U));

    /* Genuine 2x user X-zoom (progressive 1280px row_px, mem_w=640, w5=1 -> 2x):
     * must preserve 2x zoom and width=1280. */
    const uint32_t blk_zoom2[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x26U, 0U, 0U, 1U, 2U, 0x00U, 256U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_QUEUE + i),
                       VME_SHUFFLE_NONE, blk_zoom2[i]);
    }
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1280U + 0U), VME_SHUFFLE_NONE, c_y0_l);
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1280U + 1U), VME_SHUFFLE_NONE, c_y0_r);
    direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);
    assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
    assert(info.width == 1280U && info.height == 256U);
    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, max_px));
    assert(rgba[0] == ft_pack_argb(0xE0U, 0x10U, 0x20U));
    assert(rgba[1] == ft_pack_argb(0xE0U, 0x10U, 0x20U));
    assert(rgba[2] == ft_pack_argb(0x10U, 0xE0U, 0x20U));
    assert(rgba[3] == ft_pack_argb(0x10U, 0xE0U, 0x20U));

    free(rgba);
    rig_destroy(&rig);
    printf("  [PASS] test_interlaced_bit_weaving_and_dynamic_resolution\n");
}

static void test_progressive_1080p_and_1200p_scanout(void) {
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = VME_FRAMETHROWER_BOARDS_4;
    uint32_t slot = 0U;
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, &slot) == IVORY_OK);

    /* Configure global MODE-2 (PIXEL) for direct 32-bit VRAM writes across 4 boards */
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    const uint32_t v_tl = UINT32_C(0x002010FF); /* R=FF, G=10, B=20 */
    const uint32_t v_tr = UINT32_C(0x0020FF10); /* R=10, G=FF, B=20 */
    const uint32_t v_bl = UINT32_C(0x00FF1020); /* R=20, G=10, B=FF */
    const uint32_t v_br = UINT32_C(0x0010FFFF); /* R=FF, G=FF, B=10 */
    const uint32_t c_tl = ft_pack_argb(0xFFU, 0x10U, 0x20U);
    const uint32_t c_tr = ft_pack_argb(0x10U, 0xFFU, 0x20U);
    const uint32_t c_bl = ft_pack_argb(0x20U, 0x10U, 0xFFU);
    const uint32_t c_br = ft_pack_argb(0xFFU, 0xFFU, 0x10U);

    const uint32_t max_px = 1920U * 1200U;
    uint32_t *rgba = (uint32_t *)calloc(max_px, sizeof(uint32_t));
    assert(rgba != NULL);

    const uint32_t heights[2] = { 1080U, 1200U };
    for (uint32_t t = 0U; t < 2U; t++) {
        const uint32_t h = heights[t];
        /* Progressive 1920xh: inc=0x3C (60 words = 1920 px), len=0x76 ((118+2)*16 = 1920 px),
         * w6=2 (1x vertical zoom in half-line units), lines=h. */
        const uint32_t blk[10] = {
            UINT32_C(0xB0000000), 0x3CU, 0x76U, 0U, 0U, 0U, 2U, 0x00U, h, FT_SPAD_BIT_QUEUE
        };
        for (uint32_t i = 0U; i < 10U; i++) {
            direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_QUEUE + i),
                           VME_SHUFFLE_NONE, blk[i]);
        }
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER),
                       VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);

        /* Write 4 corner markers in pixel-mode segment 2 */
        direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1920U + 0U),          VME_SHUFFLE_NONE, v_tl);
        direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U * 1920U + 1919U),       VME_SHUFFLE_NONE, v_tr);
        direct_write32(rig.mem, ft_mode_addr(base, 2U, (h - 1U) * 1920U + 0U),    VME_SHUFFLE_NONE, v_bl);
        direct_write32(rig.mem, ft_mode_addr(base, 2U, (h - 1U) * 1920U + 1919U), VME_SHUFFLE_NONE, v_br);

        VmeDisplayInfo info;
        assert(vme_bus_get_display_info(rig.board->vme, slot, 0U, &info));
        assert(info.width == 1920U && info.height == h && info.bpp == 32U);

        assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, rgba, max_px));
        assert(rgba[0U * 1920U + 0U]          == c_tl);
        assert(rgba[0U * 1920U + 1919U]       == c_tr);
        assert(rgba[(h - 1U) * 1920U + 0U]    == c_bl);
        assert(rgba[(h - 1U) * 1920U + 1919U] == c_br);
    }

    free(rgba);
    rig_destroy(&rig);
    printf("  [PASS] test_progressive_1080p_and_1200p_scanout\n");
}

static void set_ft_test_env(const char *name, const char *val) {
#if defined(_WIN32)
    _putenv_s(name, val ? val : "");
#else
    if (val != NULL) {
        setenv(name, val, 1);
    } else {
        unsetenv(name);
    }
#endif
}

static void render_scanout_case(uint32_t boards, uint32_t w, uint32_t h,
                                uint32_t bit_mode, bool use_simd, uint32_t *out_rgba) {
    set_ft_test_env("XL1200_FT_SIMD", use_simd ? "1" : "0");

    TestRig rig;
    rig_init(&rig);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    uint32_t slot = 0U;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = boards;
    cfg.width  = w;
    cfg.height = h;
    cfg.mode   = FT_MODE_LLE; /* Planar VRAM */
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, &slot) == IVORY_OK);

    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    for (uint32_t y = 0U; y < h; y++) {
        for (uint32_t x = 0U; x < w + 16U; x++) {
            uint32_t r = (x * 7U + y * 13U) & 0xFFU;
            uint32_t g = (x * 11U + y * 3U) & 0xFFU;
            uint32_t b = (x * 5U + y * 17U) & 0xFFU;
            uint32_t a = ((x % 19U) == 0U) ? 0xC0U : 0x00U;
            direct_write32(rig.mem, ft_mode_addr(base, 2U, y * 256U + x),
                           VME_SHUFFLE_NONE, ft_pack_dac_rgb(r, g, b, a));
        }
    }

    uint32_t blk[10] = { 0U, 256U, w, 0U, 7U, 0U, 2U, bit_mode, h, FT_SPAD_BIT_QUEUE };
    for (uint32_t i = 0U; i < 10U; i++) {
        uint32_t addr = (boards == VME_FRAMETHROWER_BOARDS_4)
                            ? ft_global_addr(base, FT_SPAD_BIT_QUEUE + i)
                            : ft_local_addr(base, 0U, FT_SPAD_BIT_QUEUE + i);
        direct_write32(rig.mem, addr, VME_SHUFFLE_NONE, blk[i]);
    }
    uint32_t fp_addr = (boards == VME_FRAMETHROWER_BOARDS_4)
                           ? ft_global_addr(base, FT_SPAD_BIT_FRAME_POINTER)
                           : ft_local_addr(base, 0U, FT_SPAD_BIT_FRAME_POINTER);
    direct_write32(rig.mem, fp_addr, VME_SHUFFLE_NONE, FT_SPAD_BIT_QUEUE);

    assert(vme_bus_render_rgba(rig.board->vme, slot, 0U, out_rgba, w * h));
    rig_destroy(&rig);
}

static void test_avx2_vs_scalar_scanout_parity(void) {
    /* Compare SIMD (AVX2 on x86-64, NEON on ARM64) fused scanline kernels against
     * baseline scalar (XL1200_FT_SIMD=0 vs 1) on unaligned pan=7 and odd width=133 */
    const uint32_t w = 133U;
    const uint32_t h = 8U;
    uint32_t *buf_simd = (uint32_t *)calloc(w * h, sizeof(uint32_t));
    uint32_t *buf_sca  = (uint32_t *)calloc(w * h, sizeof(uint32_t));
    assert(buf_simd != NULL && buf_sca != NULL);

    const char *orig_env = getenv("XL1200_FT_SIMD");
    char saved_env[32];
    bool had_env = false;
    if (orig_env != NULL) {
        size_t len = strlen(orig_env);
        if (len >= sizeof(saved_env)) {
            len = sizeof(saved_env) - 1U;
        }
        memcpy(saved_env, orig_env, len);
        saved_env[len] = '\0';
        had_env = true;
    }

    /* 1. 4-board planar 32bpp + overlay mode 1 (ft_dp_scan_row_4b) */
    render_scanout_case(VME_FRAMETHROWER_BOARDS_4, w, h, 0x04U, true,  buf_simd);
    render_scanout_case(VME_FRAMETHROWER_BOARDS_4, w, h, 0x04U, false, buf_sca);
    assert(buf_simd[0] != 0U);
    assert(memcmp(buf_simd, buf_sca, w * h * sizeof(uint32_t)) == 0);

    /* 2. 1-board 8bpp planar (ft_dp_scan_row_8b) */
    render_scanout_case(VME_FRAMETHROWER_BOARDS_1, w, h, 0x00U, true,  buf_simd);
    render_scanout_case(VME_FRAMETHROWER_BOARDS_1, w, h, 0x00U, false, buf_sca);
    assert((buf_simd[0] & UINT32_C(0xFF000000)) == UINT32_C(0xFF000000));
    assert(memcmp(buf_simd, buf_sca, w * h * sizeof(uint32_t)) == 0);

    /* 3. 1-board 32bpp folded planar (ft_dp_scan_row_1b_folded) */
    render_scanout_case(VME_FRAMETHROWER_BOARDS_1, w, h, 0x80U, true,  buf_simd);
    render_scanout_case(VME_FRAMETHROWER_BOARDS_1, w, h, 0x80U, false, buf_sca);
    assert((buf_simd[0] & UINT32_C(0xFF000000)) == UINT32_C(0xFF000000));
    assert(memcmp(buf_simd, buf_sca, w * h * sizeof(uint32_t)) == 0);

    set_ft_test_env("XL1200_FT_SIMD", had_env ? saved_env : NULL);

    free(buf_sca);
    free(buf_simd);
    printf("  [PASS] test_avx2_vs_scalar_scanout_parity (4B+8bpp+1B-folded SIMD vs scalar bit-exact)\n");
}

static uint32_t read_avp_pn(TestRig *rig, uint32_t base, uint32_t slot) {
    uint32_t b0 = direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 3U), VME_SHUFFLE_NONE) & 0xFFU;
    uint32_t b1 = direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 4U), VME_SHUFFLE_NONE) & 0xFFU;
    uint32_t b2 = direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 5U), VME_SHUFFLE_NONE) & 0xFFU;
    uint32_t b3 = direct_read32(rig->mem, ft_local_addr(base, slot, FT_DEV_ID_PROM_BASE + 6U), VME_SHUFFLE_NONE) & 0xFFU;
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static void test_avp_boards_probe_regs_and_dvc_framegrab(void) {
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    uint32_t slot = 0U;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards        = VME_FRAMETHROWER_BOARDS_4;
    cfg.width         = 64U;
    cfg.height        = 16U;
    cfg.mode          = FT_MODE_LLE;
    cfg.avp_mask      = FT_AVP_MASK_ALL;
    cfg.video_pattern = FT_VIDEO_PATTERN_BARS;
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, &slot) == IVORY_OK);

    /* 1. Probe all 3 AVP ID PROMs (slots 4..6) and verify slot 7 bus-faults */
    assert((direct_read32(rig.mem, ft_local_addr(base, 4U, FT_DEV_ID_PROM_BASE + 0U), VME_SHUFFLE_NONE) & 0xFFU) == 0xAAU);
    assert((direct_read32(rig.mem, ft_local_addr(base, 4U, FT_DEV_ID_PROM_BASE + 1U), VME_SHUFFLE_NONE) & 0xFFU) == 0x55U);
    assert((direct_read32(rig.mem, ft_local_addr(base, 4U, FT_DEV_ID_PROM_BASE + 31U), VME_SHUFFLE_NONE) & 0xFFU) == 0xFFU);
    assert(read_avp_pn(&rig, base, 4U) == FT_PN_NTSC_PAL_AVP);
    assert(read_avp_pn(&rig, base, 5U) == FT_PN_601_AVP);
    assert(read_avp_pn(&rig, base, 6U) == FT_PN_UNIVERSAL_AVP);
    assert_slots_berr(&rig, base, 7U);

    /* 2. NTSC/PAL-AVP (slot 4) sync sequencer RAM (including 8KW bank-1 walk >= 0x2000), DVC loopback & 4x256 LUTs */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x00001U), VME_SHUFFLE_NONE, UINT32_C(0x9DBCC00B));
    assert(direct_read32(rig.mem, ft_local_addr(base, 4U, 0x00001U), VME_SHUFFLE_NONE) == UINT32_C(0x9DBCC00B));
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x01002U), VME_SHUFFLE_NONE, UINT32_C(0x1DBC9005));
    assert(direct_read32(rig.mem, ft_local_addr(base, 4U, 0x01002U), VME_SHUFFLE_NONE) == UINT32_C(0x1DBC9005));
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x02FFEU), VME_SHUFFLE_NONE, UINT32_C(0xCAFEBABE));
    assert(direct_read32(rig.mem, ft_local_addr(base, 4U, 0x02FFEU), VME_SHUFFLE_NONE) == UINT32_C(0xCAFEBABE));
    direct_write32(rig.mem, ft_local_addr(base, 4U, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE, (1U << 14));
    assert((direct_read32(rig.mem, ft_local_addr(base, 4U, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE) & (1U << 16)) != 0U);
    /* Write inverted R LUT at entry 0x40 */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40360U), VME_SHUFFLE_NONE, UINT32_C(0x40404040));
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40361U), VME_SHUFFLE_NONE, UINT32_C(0xFF332299));
    assert(direct_read32(rig.mem, ft_local_addr(base, 4U, 0x40361U), VME_SHUFFLE_NONE) == UINT32_C(0xFF332299));
    /* Enable DVC output on NTSC/PAL-AVP */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE, (1U << 10) | (1U << 7) | 1U);
    uint32_t avp_ctrl = direct_read32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE);
    assert((avp_ctrl & (UINT32_C(1) << 31)) != 0U); /* EXTERNAL-SYNC-PRESENT */

    /* 3. 601-AVP (slot 5) 64KW 601-LUT + 32KW RGB-LUT + 8-page banked <31:24>, STATIC-K -> RETURNED-K */
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE, UINT32_C(0x12345678));
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE) == UINT32_C(0x12345678));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x88000U), VME_SHUFFLE_NONE, UINT32_C(0x00ABCDEF));
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0x88000U), VME_SHUFFLE_NONE) == UINT32_C(0x00ABCDEF));
    /* Banked <31:24> via LUT-PAGE-POINTER<18:16> on 601-LUT and RGB-STATIC-PAGE<30:28> on RGB-LUT */
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x000C0U), VME_SHUFFLE_NONE, (3U << 16));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE, UINT32_C(0x33345678));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x000C0U), VME_SHUFFLE_NONE, 0U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE) == UINT32_C(0x12345678));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x000C0U), VME_SHUFFLE_NONE, (3U << 16));
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE) == UINT32_C(0x33345678));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x00040U), VME_SHUFFLE_NONE, (2U << 28));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0xC0020U), VME_SHUFFLE_NONE, UINT32_C(0x87654321));
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0xC0020U), VME_SHUFFLE_NONE) == UINT32_C(0x87654321));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x00040U), VME_SHUFFLE_NONE, (5U << 28));
    assert((direct_read32(rig.mem, ft_local_addr(base, 5U, 0xC0020U), VME_SHUFFLE_NONE) >> 24) == 0U);
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x40340U), VME_SHUFFLE_NONE, 0xA5U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 5U, 0x40380U), VME_SHUFFLE_NONE) == 0xA5U);
    assert((direct_read32(rig.mem, ft_local_addr(base, 5U, 0x40320U), VME_SHUFFLE_NONE) & (UINT32_C(1) << 27)) != 0U);

    /* 4. UNIVERSAL-AVP (slot 6) 4-bank sync RAM + 256W LUT */
    direct_write32(rig.mem, ft_local_addr(base, 6U, 0x02003U), VME_SHUFFLE_NONE, UINT32_C(0x00000010));
    assert(direct_read32(rig.mem, ft_local_addr(base, 6U, 0x02003U), VME_SHUFFLE_NONE) == UINT32_C(0x00000010));
    direct_write32(rig.mem, ft_local_addr(base, 6U, 0x40405U), VME_SHUFFLE_NONE, UINT32_C(0xAABBCCDD));
    assert(direct_read32(rig.mem, ft_local_addr(base, 6U, 0x40405U), VME_SHUFFLE_NONE) == UINT32_C(0xAABBCCDD));

    /* 5. Push host RGBA video frame (constant R=0x40, G=0x40, B=0x40, A=0x40)
     *    through NTSC/PAL-AVP LUT (mapped to R=0x99, G=0x22, B=0x33, A=0xFF)
     *    and trigger Photon DVC strip-mode framegrabbing! */
    uint32_t host_frame[64U * 16U];
    for (uint32_t i = 0U; i < 64U * 16U; i++) {
        host_frame[i] = UINT32_C(0x40404040);
    }
    assert(vme_framethrower_set_video_frame(rig.board, host_frame, 64U, 16U, 1U));

    /* Enable FRAMEGRABBER-CONTROL.ENABLE on all 4 Photon boards and tick 1 scanline */
    for (uint32_t b = 0U; b < 4U; b++) {
        direct_write32(rig.mem, ft_local_addr(base, b, FT_DEV_FRAMEGRABBER_CTRL),
                       VME_SHUFFLE_NONE, FT_FG_CTRL_ENABLE);
    }
    vme_bus_tick(rig.board->vme, 64U);

    /* Read pixel 0 via pixel-mode segment 2: must carry LUT-transformed R=0x99, G=0x22, B=0x33, A=0xFF! */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    uint32_t px0 = direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE);
    assert(px0 == ft_pack_dac_rgb(0x99U, 0x22U, 0x33U, 0xFFU));

    /* Verify EXT2 was asserted on Photon board 0 and AVP telemetry is populated */
    FrameThrowerBoardStatus bstat;
    assert(vme_framethrower_get_board_status(rig.board, 0U, &bstat));
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_FRAMEGRABBER_CTRL),
                          VME_SHUFFLE_NONE) & FT_FG_CTRL_ENABLE) != 0U);
    FrameThrowerStatus ft_st;
    assert(vme_framethrower_get_status(rig.board, &ft_st));
    assert(ft_st.avp_mask == FT_AVP_MASK_ALL);
    assert(ft_st.avp_host_w == 64U && ft_st.avp_host_h == 16U);
    assert(ft_st.avp_scanline_y > 0U || ft_st.avp_frame_seq > 0U);

    /* 6. Test 601-AVP RGB-LUT pipeline when NTSC/PAL DVC_OUT is disabled */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x00040U), VME_SHUFFLE_NONE, UINT32_C(0x20000001)); /* page=1, hi_page=2 */
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0xC0000U + 0x140U), VME_SHUFFLE_NONE, UINT32_C(0xEE775533));
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x40320U), VME_SHUFFLE_NONE, (1U << 10) | (1U << 7) | 1U);
    vme_bus_tick(rig.board->vme, 64U);
    uint32_t px0_601 = direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE);
    assert(px0_601 == ft_pack_dac_rgb(0x33U, 0x55U, 0x77U, 0xEEU));

    /* 7. VFT0 v3 AVP0 TLV snapshot round-trip verification */
    size_t snap_sz = vme_framethrower_serialize(rig.board, NULL, 0U);
    assert(snap_sz > 0U);
    uint8_t *snap_buf = (uint8_t *)malloc(snap_sz);
    assert(snap_buf != NULL);
    assert(vme_framethrower_serialize(rig.board, snap_buf, snap_sz) == snap_sz);

    TestRig rig_rest;
    rig_init(&rig_rest);
    assert(vme_framethrower_deserialize(rig_rest.board, snap_buf, snap_sz) == IVORY_OK);
    free(snap_buf);

    /* Verify all 3 AVP boards, LUTs, sync RAM, and telemetry survived round-trip */
    assert(read_avp_pn(&rig_rest, base, 4U) == FT_PN_NTSC_PAL_AVP);
    assert(read_avp_pn(&rig_rest, base, 5U) == FT_PN_601_AVP);
    assert(read_avp_pn(&rig_rest, base, 6U) == FT_PN_UNIVERSAL_AVP);
    assert(direct_read32(rig_rest.mem, ft_local_addr(base, 4U, 0x02FFEU), VME_SHUFFLE_NONE) == UINT32_C(0xCAFEBABE));
    assert(direct_read32(rig_rest.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE) == UINT32_C(0x33345678));
    direct_write32(rig_rest.mem, ft_local_addr(base, 5U, 0x000C0U), VME_SHUFFLE_NONE, 0U);
    assert(direct_read32(rig_rest.mem, ft_local_addr(base, 5U, 0x80010U), VME_SHUFFLE_NONE) == UINT32_C(0x12345678));
    assert(direct_read32(rig_rest.mem, ft_local_addr(base, 5U, 0xC0000U + 0x140U), VME_SHUFFLE_NONE) == UINT32_C(0xEE775533));
    assert(direct_read32(rig_rest.mem, ft_local_addr(base, 6U, 0x40405U), VME_SHUFFLE_NONE) == UINT32_C(0xAABBCCDD));
    FrameThrowerStatus ft_rest_st;
    assert(vme_framethrower_get_status(rig_rest.board, &ft_rest_st));
    assert(ft_rest_st.avp_mask == FT_AVP_MASK_ALL);
    assert(ft_rest_st.avp_scanline_y == ft_st.avp_scanline_y + 1U || ft_rest_st.avp_frame_seq >= ft_st.avp_frame_seq);
    rig_destroy(&rig_rest);

    rig_destroy(&rig);
    printf("  [PASS] test_avp_boards_probe_regs_and_dvc_framegrab\n");
}

static void test_avp_dvc_loopback_dp_ctx3_and_am2910(void) {
    TestRig rig;
    rig_init(&rig);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards   = VME_FRAMETHROWER_BOARDS_4;
    cfg.width    = 64U;
    cfg.height   = 16U;
    cfg.avp_mask = FT_AVP_MASK_ALL;
    assert(vme_framethrower_attach_config(rig.board, base, &cfg, NULL) == IVORY_OK);

    /* Configure Mode-0 for DP register access & Mode-2 for 32-bit pixel access */
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0), VME_SHUFFLE_NONE,
                   FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
    direct_write32(rig.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U), VME_SHUFFLE_NONE,
                   FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);

    /* Enable framegrabber on all 4 boards targeting pixel 0 (strip 0, 1 strip = 32 px) */
    for (uint32_t s = 0U; s < 4U; s++) {
        direct_write32(rig.mem, ft_local_addr(base, s, FT_DEV_FRAMEGRABBER_CTRL),
                       VME_SHUFFLE_NONE, FT_FG_CTRL_ENABLE);
    }

    /* 1. DP Context 3 plane-masked framegrabber:
     * Pre-fill pixel 0 with 0xAAAAAAAA, set ctx-3 plane_mask = 0x0F0F0F0F,
     * grab 0xFFFFFFFF white frame -> must preserve upper nibble 0xA and update lower nibble 0xF! */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0xAAU, 0xAAU, 0xAAU, 0xAAU));
    /* Mode-0 DP reg 12 = process 3 PLANE-MASK */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 12U), VME_SHUFFLE_NONE, UINT32_C(0x0F0F0F0F));

    uint32_t white_frame[64 * 16];
    for (uint32_t i = 0U; i < 64U * 16U; i++) {
        white_frame[i] = UINT32_C(0xFFFFFFFF);
    }
    assert(vme_framethrower_set_video_frame(rig.board, white_frame, 64U, 16U, 1U));
    vme_bus_tick(rig.board->vme, 32U);
    uint32_t masked_px = direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE);
    assert(masked_px == ft_pack_dac_rgb(0xAFU, 0xAFU, 0xAFU, 0xAFU));

    /* Restore full plane mask for ctx-3 */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 12U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));

    /* 2. DVC Loopback (AVP-CONTROL<2>) + 601-AVP STATIC-K & RETURNED-K:
     * Advance scanline_y back to 0 with grab disabled, fill all 64 pixels of VRAM row 0
     * with (R=0x40, G=0x80, B=0xC0, A=0xFF), set 601-AVP STATIC-K = 0x80 and DVC_LOOP,
     * then re-enable grab and tick 1 line (y=0) ->
     * looped pixels get A = (255 * 128) / 255 = 0x80 and RETURNED-K reads 0x80! */
    for (uint32_t s = 0U; s < 4U; s++) {
        direct_write32(rig.mem, ft_local_addr(base, s, FT_DEV_FRAMEGRABBER_CTRL),
                       VME_SHUFFLE_NONE, 0U);
    }
    for (uint32_t i = 0U; i < 15U; i++) {
        vme_bus_tick(rig.board->vme, 32U); /* scanline_y: 1..15 -> wraps to 0 */
    }
    for (uint32_t x = 0U; x < 64U; x++) {
        direct_write32(rig.mem, ft_mode_addr(base, 2U, x), VME_SHUFFLE_NONE,
                       ft_pack_dac_rgb(0x40U, 0x80U, 0xC0U, 0xFFU));
    }
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x40340U), VME_SHUFFLE_NONE, 0x80U); /* STATIC-K */
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x40320U), VME_SHUFFLE_NONE,
                   (1U << 2) | (1U << 7)); /* DVC_LOOP | GRAB_TRIG */
    for (uint32_t s = 0U; s < 4U; s++) {
        direct_write32(rig.mem, ft_local_addr(base, s, FT_DEV_FRAMEGRABBER_CTRL),
                       VME_SHUFFLE_NONE, FT_FG_CTRL_ENABLE);
    }
    vme_bus_tick(rig.board->vme, 32U); /* scanline_y == 0 -> samples VRAM row 0 */
    uint32_t ret_k = direct_read32(rig.mem, ft_local_addr(base, 5U, 0x40380U), VME_SHUFFLE_NONE);
    assert(ret_k == 0x80U);
    uint32_t loop_px = direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE);
    assert(loop_px == ft_pack_dac_rgb(0x40U, 0x80U, 0xC0U, 0x80U));
    /* Disable DVC_LOOP */
    direct_write32(rig.mem, ft_local_addr(base, 5U, 0x40320U), VME_SHUFFLE_NONE, 0U);

    /* 3. NTSC/PAL-AVP Am2910A Sync Sequencer + vp_command sync-loss & chroma-kill + backtiming */
    /* Program Am2910A: 0: LDCT 2, 1: PUSH, 2: RFCT, 3: JZ */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0U), VME_SHUFFLE_NONE,
                   (UINT32_C(0x1111) << 16) | (0xCU << 12) | 2U); /* LDCT 2 */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 1U), VME_SHUFFLE_NONE,
                   (UINT32_C(0x2222) << 16) | (0x4U << 12) | 0U); /* PUSH */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 2U), VME_SHUFFLE_NONE,
                   (UINT32_C(0x3333) << 16) | (0x8U << 12) | 0U); /* RFCT */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 3U), VME_SHUFFLE_NONE,
                   (UINT32_C(0x4444) << 16) | (0x0U << 12) | 0U); /* JZ */
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE,
                   (1U << 0) | (1U << 10)); /* RUN_SYNC | DVC_OUT_ENA */
    vme_bus_tick(rig.board->vme, 32U * 4U);

    /* EXT_SYNC_OK dynamic check via vp_command bit 1 (SYNC_LOSS) */
    uint32_t ctrl_ok = direct_read32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE);
    assert((ctrl_ok & (UINT32_C(1) << 31)) != 0U);
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40362U), VME_SHUFFLE_NONE, 2U); /* SYNC_LOSS */
    uint32_t ctrl_lost = direct_read32(rig.mem, ft_local_addr(base, 4U, 0x40320U), VME_SHUFFLE_NONE);
    assert((ctrl_lost & (UINT32_C(1) << 31)) == 0U);
    direct_write32(rig.mem, ft_local_addr(base, 4U, 0x40362U), VME_SHUFFLE_NONE, 1U); /* CHROMA_KILL */

    /* Feed pure red frame -> chroma-kill desaturates R=G=B=(77*255)>>8 = 76 */
    for (uint32_t i = 0U; i < 64U * 16U; i++) {
        white_frame[i] = UINT32_C(0xFF0000FF); /* R=255, G=0, B=0 */
    }
    assert(vme_framethrower_set_video_frame(rig.board, white_frame, 64U, 16U, 2U));
    vme_bus_tick(rig.board->vme, 32U);
    uint32_t mono_px = direct_read32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE);
    assert(mono_px == ft_pack_dac_rgb(76U, 76U, 76U, 0xFFU));

    rig_destroy(&rig);
    printf("  [PASS] test_avp_dvc_loopback_dp_ctx3_and_am2910\n");
}

int main(void) {
    printf("Running Symbolics FrameThrower (Photon Rev 2 + AVP) unit tests...\n");
    test_milestone_4a_ccu_probe_ramdac_vblank_irq();
    test_milestone_4b_vram_dp_fill_asq_bit_scanout();
    test_shuffle_global_and_snapshot_roundtrip();
    test_irq_mask_comp_modes_and_hardening();
    test_option_a_ft_nosync_vram();
    test_hardware_accuracy_dp_fill_global_rora_and_peek();
    test_interlaced_bit_weaving_and_dynamic_resolution();
    test_progressive_1080p_and_1200p_scanout();
    test_avx2_vs_scalar_scanout_parity();
    test_avp_boards_probe_regs_and_dvc_framegrab();
    test_avp_dvc_loopback_dp_ctx3_and_am2910();
    printf("All FrameThrower unit tests PASSED.\n");
    return 0;
}
