/*
 * SPDX-License-Identifier: MIT
 *
 * test_vme_framethrower.c — Comprehensive Unit Test Suite for Symbolics
 *                           FrameThrower (Photon Rev 2 + AVP) VMEbus Card
 *                           covering Milestones 4a, 4b, 4c, VME shuffle modes,
 *                           and VME0 snapshot serialization.
 */

#include "ivory_framethrower.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Local VME & FrameThrower Test Helpers                                      *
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

/* Helper to enqueue a *MAIN-QUEUE* packet using authentic lock-free doorbell order */
static uint32_t ft_enqueue_cmd(IvoryMem *mem, uint32_t base, uint32_t qfp,
                               uint32_t opcode, const uint32_t *args, uint32_t n_args) {
    uint32_t next_qfp = qfp + 1U + n_args;
    for (uint32_t i = 0U; i < n_args; i++) {
        direct_write32(mem, ft_local_addr(base, 0U, qfp + 1U + i), VME_SHUFFLE_NONE, args[i]);
    }
    direct_write32(mem, ft_local_addr(base, 0U, next_qfp), VME_SHUFFLE_NONE, FT_OP_EXECUTE_WAIT);
    direct_write32(mem, ft_local_addr(base, 0U, qfp), VME_SHUFFLE_NONE, opcode);
    return next_qfp;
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
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x10000000), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x20000002), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);

    /* Attach CCU primary FrameThrower with VME_FRAMETHROWER_BASE_DEFAULT:
     * auto-selects base 0x00000000 and 1-board (:SINGLE-BOARD, 8 MiB VRAM) */
    uint32_t slot = 99U;
    assert(vme_framethrower_attach(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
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
    /* Verify RAMDAC ID-REG (0x200) is read-only */
    ft_ramdac_set_addr(rig.mem, base, 0x200U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, UINT32_C(0x11223344));
    ft_ramdac_set_addr(rig.mem, base, 0x200U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                         VME_SHUFFLE_NONE) == UINT32_C(0x4A4A4A4A));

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

    /* Attach secondary FrameThrower with VME_FRAMETHROWER_BASE_DEFAULT:
     * auto-selects base 0x20000000 and 4-board (:FOUR-BOARD, 32 MiB VRAM) */
    uint32_t slot = 0U;
    assert(vme_framethrower_attach(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                   64U, 32U, false, &slot) == IVORY_OK);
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

    /* FILL-INVERSE with ALU-XOR (0x66) & color 0xFF on bit 2=0 -> [CC, AA, 55^FF=AA, AA] */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000066));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 2U), VME_SHUFFLE_NONE, UINT32_C(0x000000FF));
    direct_write32(rig.mem, ft_mode_addr(base, 0U, UINT32_C(0x00180001)), VME_SHUFFLE_NONE,
                   UINT32_C(0xFFFFFFFB)); /* Only bit 2 is 0 */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 8U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xAAAAAACC));
    /* Restore DP-ALU-0 to SETA (0x55) */
    direct_write32(rig.mem, ft_mode_addr(base, 0U, 1U), VME_SHUFFLE_NONE, UINT32_C(0x00000055));

    /* 3. 5-Opcode ASQ Handshake: SOFT-SPARE cleared by SYNC-INTR-INIT (3),
     *    EXECUTE-INDIRECT (2) wrap, and WAIT-VSYNC-RISING (7) */
    uint32_t vc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                                VME_SHUFFLE_NONE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                   VME_SHUFFLE_NONE, vc | FT_VC_SOFT_SPARE);
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                          VME_SHUFFLE_NONE) & FT_VC_SOFT_SPARE) != 0U);

    /* Start ASQ: RUN=1, ASQ-RESET=1 */
    uint32_t mc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc | FT_MC_RUN | FT_MC_ASQ_RESET_N);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == FT_SPAD_MAIN_QUEUE);

    /* Enqueue SYNC-INTR-INIT (3) + sync_pc arg -> must clear SOFT-SPARE immediately */
    uint32_t sync_arg = 0x100U;
    uint32_t qfp = ft_enqueue_cmd(rig.mem, base, FT_SPAD_MAIN_QUEUE,
                                  FT_OP_SYNC_INTR_INIT, &sync_arg, 1U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == qfp);
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VIDEO_CONFIG),
                          VME_SHUFFLE_NONE) & FT_VC_SOFT_SPARE) == 0U);

    /* Enqueue WAIT-VSYNC-RISING (7): parks until 60 Hz tick fires VBLANK */
    uint32_t next_qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_WAIT_VSYNC_RISING, NULL, 0U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == qfp);
    vme_bus_tick(rig.board->vme, 17000U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == next_qfp);
    qfp = next_qfp;

    /* Enqueue EXECUTE-INDIRECT (2) wrapping back to *MAIN-QUEUE* */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_MAIN_QUEUE), VME_SHUFFLE_NONE,
                   FT_OP_EXECUTE_WAIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, qfp + 1U), VME_SHUFFLE_NONE,
                   FT_SPAD_MAIN_QUEUE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, qfp), VME_SHUFFLE_NONE,
                   FT_OP_EXECUTE_INDIRECT);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == FT_SPAD_MAIN_QUEUE);

    /* 4. 4-Board BIT VIDEO-BLOCK Scanout (unfolded 32-bit RGBA + per-board RAMDACs):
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

static void test_milestone_4c_command_queue_hle(void) {
    TestRig rig;
    rig_init(&rig);

    uint32_t slot = 0U;
    assert(vme_framethrower_attach(rig.board, VME_FRAMETHROWER_DEFAULT_BASE,
                                   128U, 128U, false, &slot) == IVORY_OK);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    const uint32_t span = 128U;

    /* Enable segment 1 = 8-BIT, segment 2 = PIXEL, segment 3 = PLANE; start ASQ */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 3U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE);
    uint32_t mc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc | FT_MC_RUN | FT_MC_ASQ_RESET_N);

    uint32_t qfp = FT_SPAD_MAIN_QUEUE;

    /* 1. DRAW-RECTANGLE (11): 8-bit unfolded 10x6 fill at (4, 2) color=0x5A, ALU-SETA (0x55) */
    uint32_t rect1[8] = { 10U, 6U, 4U, 2U, 0x5AU, span, 0x55U, 0xFFU };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_RECTANGLE, rect1, 8U);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == qfp);
    /* Verify pixels (4,2)..(7,2) via 8-bit VRAM word (2*128+4)/4 = 65 */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 65U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x5A5A5A5A));

    /* 2. DRAW-RECTANGLE with ALU-XOR (0x66) over (4, 2) 4x1 with 0xFF -> 0xA5 */
    uint32_t rect_xor[8] = { 4U, 1U, 4U, 2U, 0xFFU, span, 0x66U, 0xFFU };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_RECTANGLE, rect_xor, 8U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, 65U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xA5A5A5A5));

    /* 3. DRAW-LINE-UNFOLDED (9): horizontal line (0, 20) -> (7, 20) color=0x77, draw_end=0 */
    uint32_t line_u[9] = { 0U, 20U, 7U, 20U, 0x77U, span, 0x55U, 0xFFU, 0U };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_LINE_UNFOLDED, line_u, 9U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (20U * span + 0U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x77777777));
    /* Pixel 7 was skipped because draw_endpoint == 0 */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (20U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00777777));

    /* 4. ADD-LINE-UNFOLDED (260): saturating add 0xA0 to (0, 20)..(3, 20) -> 0x77+0xA0 = 0xFF */
    uint32_t add_line[9] = { 0U, 20U, 3U, 20U, 0xA0U, span, 0x55U, 0xFFU, 1U };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_ADD_LINE_UNFOLDED, add_line, 9U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (20U * span + 0U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xFFFFFFFF));

    /* 5. DRAW-TRIANGLE (12): authentic 27-word Photon ASQ 2-pass DDA format
     *    5a. 1-pass right triangle (y=35..30, x_l=10, x_r=16..11), color=0x33 */
    uint32_t tri[27];
    memset(tri, 0, sizeof(tri));
    tri[0]  = 6U;  tri[1]  = 10U; /* Edge L: denom=6, x_l=10, dx=0 */
    tri[5]  = 6U;  tri[6]  = 16U; tri[7] = 1U; /* Edge R: denom=6, x_r=16, dx_int=1 */
    tri[10] = 0x33U;              /* color */
    tri[11] = 0x55U;              /* alu */
    tri[12] = 0xFFU;              /* mask */
    tri[13] = span;               /* span */
    tri[14] = 0U;                 /* which_edge = 0 (single pass) */
    tri[15] = 36U; tri[16] = 30U; tri[17] = 30U; /* y_top=36, y_mid=30, y_bot=30 */
    tri[18] = 0U;  tri[19] = 128U;/* clip xmin, xmax (exclusive) */
    tri[20] = 0U;  tri[21] = 128U;/* clip ymin, ymax (exclusive) */
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_TRIANGLE, tri, 27U);
    /* Interior point (12, 35) must be 0x33; outside point (15, 31) must be 0x00 */
    uint32_t tri_w_in  = direct_read32(rig.mem, ft_mode_addr(base, 1U, (35U * span + 12U) / 4U),
                                       VME_SHUFFLE_NONE);
    uint32_t tri_w_out = direct_read32(rig.mem, ft_mode_addr(base, 1U, (31U * span + 12U) / 4U),
                                       VME_SHUFFLE_NONE);
    assert((tri_w_in & 0xFFU) == 0x33U);
    assert(((tri_w_out >> 24) & 0xFFU) == 0x00U);

    /*    5b. 2-pass split triangle (which_edge=-1 reloads Edge R at y_mid=33) */
    uint32_t tri2[27];
    memset(tri2, 0, sizeof(tri2));
    tri2[0]  = 6U;  tri2[1]  = 24U;                             /* Edge L: vertical x=24 */
    tri2[5]  = 3U;  tri2[6]  = 25U; tri2[7] = (uint32_t)-1;     /* Edge R pass 1: x=25,26,27 */
    tri2[10] = 0x44U; tri2[11] = 0x55U; tri2[12] = 0xFFU; tri2[13] = span;
    tri2[14] = (uint32_t)-1;                                    /* replace Edge R for pass 2 */
    tri2[15] = 36U; tri2[16] = 33U; tri2[17] = 30U;             /* y: 35..33, then 32..30 */
    tri2[18] = 0U;  tri2[19] = 27U; tri2[20] = 0U; tri2[21] = 128U; /* clip xmax=27 exclusive */
    tri2[22] = 3U;  tri2[23] = 27U; tri2[24] = 1U;              /* Edge 3 pass 2: x=27,26,25 */
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_TRIANGLE, tri2, 27U);
    /* y=33: [24..27) -> 24,25,26=0x44, 27=0x00; y=30: [24..25) -> 24=0x44, 25..27=0x00 */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (33U * span + 24U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00444444));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (32U * span + 24U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00444444));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (30U * span + 24U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000044));

    /* 6. BITBLT (13): overlapping copies with positive AND negative width/height
     *    6a. Overlapping shift right by +2 pixels on row 40 with negative w=-4 (authentic R-to-L) */
    /* First write distinct bytes [0x11, 0x22, 0x33, 0x44] at (4, 40) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0x44332211));
    uint32_t blt[17] = {
        0x55U, (uint32_t)-4, 4U, 40U, 0U, 0U, 6U, 40U, 1U, span, 0xFFU,
        (uint32_t)-4, 1U, 0U, 0U, 0U, span
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT, blt, 17U);
    /* Pixels 4..9 on row 40 must now be [0x11, 0x22, 0x11, 0x22, 0x33, 0x44] */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x22112211));
    assert((direct_read32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 8U) / 4U),
                          VME_SHUFFLE_NONE) & 0xFFFFU) == UINT32_C(0x00004433));

    /*    6b. Overlapping scroll down by +1 row with negative h=-2 (authentic B-to-T, no smear) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (42U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0xAAAAAAAA));
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (43U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0xBBBBBBBB));
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (44U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0x00000000));
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (45U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0x00000000));
    uint32_t blt_down[17] = {
        0x55U, 4U, 4U, 42U, 0U, 0U, 4U, 43U, (uint32_t)-2, span, 0xFFU,
        4U, (uint32_t)-2, 0U, 0U, 0U, span
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT, blt_down, 17U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (43U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xAAAAAAAA));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (44U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xBBBBBBBB));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (45U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x00000000));

    /*    6c. Positive h=+3 overlapping downward propagation (sy=46 -> dy=47, TV:BITBLT idiom
     *        used by color:reverse-ramps to fill rows 47..49 from row 46 in a single blit) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (46U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0x12345678));
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (47U * span + 4U) / 4U), VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (48U * span + 4U) / 4U), VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (49U * span + 4U) / 4U), VME_SHUFFLE_NONE, 0U);
    uint32_t blt_prop[17] = {
        0x55U, 4U, 4U, 46U, 0U, 0U, 4U, 47U, 3U, span, 0xFFU,
        4U, 3U, 0U, 0U, 0U, span
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT, blt_prop, 17U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (47U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x12345678));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (48U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x12345678));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (49U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x12345678));

    /* 7. BITBLT-CHAR (15), BITBLT-STIPPLE (17), and DRAW-STRING (19) with PUSH-DATA-ARRAY */
    /* Authentic Photon font layout (photon.lisp.~119~):
     *   - 1-bit stipple pattern in plane 0 at pixel offset 60*span (word 240):
     *     row 0 = 0b0000_1101 (bits 0, 2, 3 set)
     *   - 32-bit word font at word index font_origin = 58*span/4 (row stride font_span = span/4):
     *     header[0..4] = {format=1, n_chars=4, table_off=5, row_len=16, char_height=1}
     *     desc[ch=0] at index 5: exists=1, width=4, kern=0, offset=10 -> (10<<12)|(4<<1)|1
     *     glyph word at index 10: 0x0000000D (bits 0, 2, 3 set) */
    direct_write32(rig.mem, ft_mode_addr(base, 3U, (60U * span) / 32U), VME_SHUFFLE_NONE,
                   UINT32_C(0x0000000D));
    uint32_t font_origin = (58U * span) / 4U;
    uint32_t font_span   = span / 4U;
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 0U), VME_SHUFFLE_NONE, 1U);  /* format=1 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 1U), VME_SHUFFLE_NONE, 4U);  /* n_chars=4 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 2U), VME_SHUFFLE_NONE, 5U);  /* tbl_off=5 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 3U), VME_SHUFFLE_NONE, 16U); /* row_len=16 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 4U), VME_SHUFFLE_NONE, 1U);  /* height=1 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 5U), VME_SHUFFLE_NONE,
                   (10U << 12) | (4U << 1) | 1U); /* ch 0: exists=1, w=4, kern=0, off=10 */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, font_origin + 10U), VME_SHUFFLE_NONE,
                   UINT32_C(0x0000000D)); /* glyph bits: 0, 2, 3 */

    uint32_t ch_args[7] = { 0x55U, font_origin + 10U, 62U * span, 1U, span, 0xFFU, 0xE1U };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT_CHAR, ch_args, 7U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (62U * span) / 4U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xE1E100E1));

    /* BITBLT-STIPPLE (17) in FILL-EXPAND mode (13): 1->0xC1, 0->0x09 */
    uint32_t stip_args[15] = {
        60U * span, 63U * span, 4U, 1U, 0xC1U, 0x55U, 13U, 0x09U, 4U, 1U, 0U, 0U, span, span, 0xFFU
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT_STIPPLE, stip_args, 15U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (63U * span) / 4U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xC1C109C1));

    /* DRAW-STRING (19) with authentic PUSH-DATA-ARRAY inline jump & top_kern=0:
     *   2 chars {0, 0}, top_kern=0, char_height=1, s_origin=font_origin -> d_loc=64*span */
    uint32_t str_addr = qfp + 14U; /* qfp+12 = INDIRECT, qfp+13 = after_str, qfp+14..15 = data */
    uint32_t after_str = str_addr + 2U;
    direct_write32(rig.mem, ft_local_addr(base, 0U, str_addr + 0U), VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, str_addr + 1U), VME_SHUFFLE_NONE, 0U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, after_str), VME_SHUFFLE_NONE,
                   FT_OP_EXECUTE_WAIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, qfp + 13U), VME_SHUFFLE_NONE, after_str);
    direct_write32(rig.mem, ft_local_addr(base, 0U, qfp + 12U), VME_SHUFFLE_NONE,
                   FT_OP_EXECUTE_INDIRECT);
    uint32_t str_args[11] = {
        0x55U, 0xFFU, 0xB2U, font_origin, 64U * span, font_span, span, 0U, 1U, 2U, str_addr
    };
    for (uint32_t i = 0U; i < 11U; i++) {
        direct_write32(rig.mem, ft_local_addr(base, 0U, qfp + 1U + i), VME_SHUFFLE_NONE,
                       str_args[i]);
    }
    direct_write32(rig.mem, ft_local_addr(base, 0U, qfp), VME_SHUFFLE_NONE, FT_OP_DRAW_STRING);
    qfp = after_str;
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                         VME_SHUFFLE_NONE) == qfp);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (64U * span) / 4U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xB2B200B2));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (64U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xB2B200B2));

    /* 8. Folded 32-bit DRAW-CIRCLE-FOLDED (253) with exclusive clip bounds & ADD-RECTANGLE-FOLDED (257) */
    uint32_t circ_args[11] = {
        FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF102030),
        40U, 80U, 4U, span, 0U, 0U, 45U, 82U
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_CIRCLE_FOLDED, circ_args, 11U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 40U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFF102030));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 44U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFF102030));
    /* Exclusive clip bottom cb=82 must NOT plot (40, 82) */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 82U * span + 40U), VME_SHUFFLE_NONE) ==
           0U);

    uint32_t add_rect_f[8] = {
        1U, 1U, 40U, 80U, UINT32_C(0x00F51020), span, FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0x00FFFFFF)
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_ADD_RECTANGLE_FOLDED, add_rect_f, 8U);
    /* Per-lane saturating add: R=0x30+0x20=0x50, G=0x20+0x10=0x30, B=0x10+0xF5=0xFF, A=0xFF */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 40U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFFFF3050));

    /* 9. 4-Board P3 Interboard Bus Ops: INTERBOARD-TEST (4,5,6) & INTERBOARD-MOVE (14) */
    const uint32_t ib_ops[3] = {
        FT_OP_INTERBOARD_TEST, FT_OP_INTERBOARD_TEST_SLOW_SRC, FT_OP_INTERBOARD_TEST_SLOW_DST
    };
    for (uint32_t k = 0U; k < 3U; k++) {
        uint32_t src_comp = k & 3U;
        for (uint32_t addr = 0U; addr < 256U; addr++) {
            uint32_t pat = (addr & 0xFFU) << (src_comp * 8U);
            direct_write32(rig.mem, ft_mode_addr(base, 2U, addr), VME_SHUFFLE_NONE, pat);
        }
        qfp = ft_enqueue_cmd(rig.mem, base, qfp, ib_ops[k], &src_comp, 1U);
        assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                             VME_SHUFFLE_NONE) == qfp);
        for (uint32_t addr = 0U; addr < 256U; addr++) {
            uint32_t exp = addr | (addr << 8) | (addr << 16) | (addr << 24);
            assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, addr), VME_SHUFFLE_NONE) == exp);
        }
    }

    /* INTERBOARD-MOVE (14): authentic 11-word packet copying Red board (0) -> Blue board (2)
     * via plane_mask = 0x00FF0000 on 2x2 rect at (10, 90) */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 90U * span + 10U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0xABU, 0x11U, 0x00U, 0x00U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 91U * span + 11U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0xCDU, 0x22U, 0x00U, 0x00U));
    uint32_t ib_move[10] = {
        90U * span + 10U, 90U * span + 10U, 2U, 2U, span, span, 1U, 1U, 0U, UINT32_C(0x00FF0000)
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_INTERBOARD_MOVE, ib_move, 10U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 90U * span + 10U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0xABU, 0x11U, 0xABU, 0x00U));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 91U * span + 11U), VME_SHUFFLE_NONE) ==
           ft_pack_dac_rgb(0xCDU, 0x22U, 0xCDU, 0x00U));

    /* Verify status counters */
    FrameThrowerStatus st;
    assert(vme_framethrower_get_status(rig.board, &st));
    assert(st.attached && st.asq_running);
    assert(st.frame_pointer == qfp);
    assert(st.hle_cmds_executed >= 15U);

    rig_destroy(&rig);
    printf("  [PASS] test_milestone_4c_command_queue_hle\n");
}

/* ========================================================================== *
 * Test 4: VME Shuffle Modes, Global Broadcast Space & VME0 Snapshot Round-Trip
 * ========================================================================== */

static void test_shuffle_global_and_snapshot_roundtrip(void) {
    TestRig rig1;
    rig_init(&rig1);

    uint32_t slot1 = 0U;
    assert(vme_framethrower_attach(rig1.board, VME_FRAMETHROWER_DEFAULT_BASE,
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

    uint32_t mc = direct_read32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    /* Clear GLOBAL-READ-ENA on slot 0 -> polled global read must BERR */
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc & ~FT_MC_GLOBAL_READ_ENA);
    uint32_t dummy = 0U;
    assert(!vme_polled_read_try(rig1.board, ft_global_addr(base, 0x100U), 4U, &dummy));
    /* Restore GLOBAL-READ-ENA on slot 0 */
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc);
    assert(vme_polled_read(rig1.board, ft_global_addr(base, 0x100U), 4U) == UINT32_C(0xCAFEBABE));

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
    assert(vme_framethrower_deserialize(rig1.board, buf, need - 1U) == IVORY_ERR_INVALID_ARG);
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
        assert(vme_framethrower_attach(rig_ov4.board, VME_FRAMETHROWER_BASE_DEFAULT_4B,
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
        assert(vme_framethrower_attach(rig_ov1.board, VME_FRAMETHROWER_BASE_DEFAULT_1B,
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
        assert(vme_framethrower_attach(rig_mask1.board,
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
        assert(vme_framethrower_attach(rig_mask4.board,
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
        assert(vme_framethrower_attach(rig_xchg.board, VME_FRAMETHROWER_BASE_DEFAULT_4B,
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
    assert(vme_framethrower_attach(rig.board, base, 64U, 32U, false, &slot) == IVORY_OK);

    /* 1. ft_notify_irq_change() must respect Merlin irq_ctrl.raw & preserve SW VME IRQ */
    io_write32(rig.board, MERLIN_VME_VIC_BASE_PMA + 4U, 0x04U); /* Unmask VIC068 IPL 4 */
    rig.board->irq_ctrl.raw = 0U; /* All IRQs masked on Merlin-II */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, (4U << 5) | 0x11U);
    vme_bus_tick(rig.board->vme, 20000U); /* Trigger VBLANK IRQ while masked */
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) != 0U);
    assert(rig.board->irq_active_cached == 0U);

    /* Unmask Merlin VME high IRQ (bit 3 = 0x08) and trigger VBLANK */
    rig.board->irq_ctrl.raw = UINT32_C(0x08);
    vme_bus_tick(rig.board->vme, 20000U);
    assert((rig.board->irq_active_cached & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Assert a Merlin software VME IRQ while acking/disabling FrameThrower IRQ -> bit 0x08 stays set */
    rig.board->vme_int_req_vec = UINT32_C(0x80000062);
    io_write32(rig.board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, false, false));
    io_write32(rig.board, MERLIN_VME_POLLED_READ_PMA, 4U << 1);
    uint32_t vec = io_read32(rig.board, MERLIN_VME_POLLED_DATA_PMA) & 0xFFU;
    assert(vec == UINT32_C(0x91));
    assert((vme_bus_pending_merlin_irqs(rig.board->vme) & UINT32_C(0x08)) == 0U);
    assert((rig.board->irq_active_cached & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Direct VME write (bypasses merlin_refresh_irq_cache): ft_notify_irq_change must preserve SW IRQ */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VMEBUS_INTERRUPT),
                   VME_SHUFFLE_NONE, 0U);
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
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x20000002), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x20000003), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x20000008), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x10000001), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x10000004), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);

    /* 4. HLE 64-bit pixel offset wraparound guard (d_loc + row*span >= 2^32 must NOT wrap to 0) */
    direct_write32(rig.mem, ft_mode_addr(base, 6U, 0U), VME_SHUFFLE_NONE, UINT32_C(0xDEADBEEF));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE);
    direct_write32(rig.mem, ft_mode_addr(base, 1U, 100U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
    direct_write32(rig.mem, ft_mode_addr(base, 6U, 200U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
    direct_write32(rig.mem, ft_mode_addr(base, 6U, 201U), VME_SHUFFLE_NONE, UINT32_C(0xFFFFFFFF));
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_MAIN_QUEUE),
                   VME_SHUFFLE_NONE, FT_OP_EXECUTE_WAIT);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_FRAME_POINTER),
                   VME_SHUFFLE_NONE, FT_SPAD_MAIN_QUEUE);
    uint32_t mc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc | FT_MC_RUN);
    uint32_t qfp = FT_SPAD_MAIN_QUEUE;
    uint32_t char_wrap[7] = {
        0x55U, 200U, UINT32_C(0xFFFFFFFC), 2U, 4U, UINT32_C(0xFFFFFFFF), UINT32_C(0x11223344)
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT_CHAR, char_wrap, 7U);
    uint32_t stip_wrap[15] = {
        100U * 32U, UINT32_C(0xFFFFFFFC), 4U, 2U, UINT32_C(0x55667788), 0x55U, 13U,
        UINT32_C(0x99AABBCC), 0U, 0U, 0U, 0U, 32U, 4U, UINT32_C(0xFFFFFFFF)
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT_STIPPLE, stip_wrap, 15U);
    (void)qfp;
    assert(direct_read32(rig.mem, ft_mode_addr(base, 6U, 0U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xDEADBEEF));

    /* 5. Deserialize base_addr mismatch rejection & RO main_control bit normalization */
    TestRig rig_ccu;
    rig_init(&rig_ccu);
    assert(vme_framethrower_attach(rig_ccu.board, VME_FRAMETHROWER_CCU_BASE,
                                   64U, 32U, true, NULL) == IVORY_OK);
    size_t ccu_need = vme_framethrower_serialize(rig_ccu.board, NULL, 0U);
    uint8_t *ccu_buf = (uint8_t *)malloc(ccu_need);
    assert(ccu_buf != NULL);
    assert(vme_framethrower_serialize(rig_ccu.board, ccu_buf, ccu_need) == ccu_need);

    /* Loading a CCU (0x00000000) snapshot onto an attached secondary (0x20000000) card must fail */
    direct_write32(rig.mem, ft_local_addr(base, 0U, 0x123U), VME_SHUFFLE_NONE, UINT32_C(0x13579BDF));
    assert(vme_framethrower_deserialize(rig.board, ccu_buf, ccu_need) == IVORY_ERR_INVALID_ARG);
    FrameThrowerStatus st_after;
    assert(vme_framethrower_get_status(rig.board, &st_after));
    assert(st_after.base_addr == base && !st_after.ccu_primary);
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, 0x123U), VME_SHUFFLE_NONE) ==
           UINT32_C(0x13579BDF));

    /* Corrupt RO bits in 1B snapshot's board[0].main_control (offset 24 + 100 + 32 + 13*4 = 208) */
    uint32_t bad_mc = FT_MC_BABY_BACKPLANE; /* BABY_BACKPLANE=1 (wrong for 1B), FIFO_FULL_N=0 */
    ccu_buf[208] = (uint8_t)(bad_mc & 0xFFU);
    ccu_buf[209] = (uint8_t)((bad_mc >> 8) & 0xFFU);
    ccu_buf[210] = (uint8_t)((bad_mc >> 16) & 0xFFU);
    ccu_buf[211] = (uint8_t)((bad_mc >> 24) & 0xFFU);

    TestRig rig_norm;
    rig_init(&rig_norm);
    assert(vme_framethrower_deserialize(rig_norm.board, ccu_buf, ccu_need) == IVORY_OK);
    FrameThrowerStatus st_norm;
    assert(vme_framethrower_get_status(rig_norm.board, &st_norm));
    assert((st_norm.main_control & FT_MC_BABY_BACKPLANE) == 0U);
    assert((st_norm.main_control & FT_MC_INTERBOARD_FIFO_FULL_N) != 0U);

    free(ccu_buf);
    rig_destroy(&rig_norm);
    rig_destroy(&rig_ccu);
    rig_destroy(&rig);
    printf("  [PASS] test_irq_mask_comp_modes_and_hardening\n");
}

static void test_option_a_ft_nosync_vram(void) {
    TestRig rig;
    rig_init(&rig);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE; /* 0x20000000 */
    assert(vme_framethrower_attach(rig.board, base, 64U, 32U, false, NULL) == IVORY_OK);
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

int main(void) {
    printf("Running Symbolics FrameThrower (Photon Rev 2 + AVP) unit tests...\n");
    test_milestone_4a_ccu_probe_ramdac_vblank_irq();
    test_milestone_4b_vram_dp_fill_asq_bit_scanout();
    test_milestone_4c_command_queue_hle();
    test_shuffle_global_and_snapshot_roundtrip();
    test_irq_mask_comp_modes_and_hardening();
    test_option_a_ft_nosync_vram();
    printf("All FrameThrower unit tests PASSED.\n");
    return 0;
}
