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
    cfg.mode   = FT_MODE_HLE;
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

    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = VME_FRAMETHROWER_BOARDS_4;
    cfg.width  = 128U;
    cfg.height = 128U;
    cfg.mode   = FT_MODE_HLE;
    uint32_t slot = 0U;
    assert(vme_framethrower_attach_config(rig.board, VME_FRAMETHROWER_DEFAULT_BASE,
                                          &cfg, &slot) == IVORY_OK);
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

    /* 4. ADD-LINE-UNFOLDED (260): authentic mod-256 wrap add 0xA0 to (0, 20)..(3, 20) -> 0x77+0xA0 = 0x17 */
    uint32_t add_line[9] = { 0U, 20U, 3U, 20U, 0xA0U, span, 0x55U, 0xFFU, 1U };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_ADD_LINE_UNFOLDED, add_line, 9U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (20U * span + 0U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x17171717));

    /* 5. DRAW-TRIANGLE (12): authentic Photon ASQ DDA format (22 args / 23 words for 1-pass,
     *    27 args / 28 words for 2-pass)
     *    5a. 1-pass right triangle (y=35..30, x_l=10, x_r=16..11), color=0x33 */
    uint32_t tri[22];
    memset(tri, 0, sizeof(tri));
    tri[0]  = 6U;  tri[1]  = 10U; /* Edge L: denom=6, x_l=10, dx=0 */
    tri[5]  = 6U;  tri[6]  = 16U; tri[7] = 1U; /* Edge R: denom=6, x_r=16, dx_int=1 */
    tri[10] = 0x33U;              /* color */
    tri[11] = 0x55U;              /* alu */
    tri[12] = 0xFFU;              /* mask */
    tri[13] = span;               /* span */
    tri[14] = 0U;                 /* which_edge = 0 (single pass -> 23 words total) */
    tri[15] = 36U; tri[16] = 30U; tri[17] = 30U; /* y_top=36, y_mid=30, y_bot=30 */
    tri[18] = 0U;  tri[19] = 128U;/* clip xmin, xmax (exclusive) */
    tri[20] = 0U;  tri[21] = 128U;/* clip ymin, ymax (exclusive) */
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_TRIANGLE, tri, 22U);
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
    /* Authentic Photon stipple & font layout (microload-74.ibin):
     *   - 1-bit stipple pattern packed in FT_ADDR_MODE_8BIT (seg 1) at word 60*span/32 (word 240):
     *     row 0 = 0b0000_1101 (bits 0, 2, 3 set)
     *   - 32-bit word font at word index font_origin = 58*span/4 (row stride font_span = span/4):
     *     header[0..4] = {format=1, n_chars=4, table_off=5, row_len=16, char_height=1}
     *     desc[ch=0] at index 5: exists=1, width=4, kern=0, offset=10 -> (10<<12)|(4<<1)|1
     *     glyph word at index 10: 0x0000000D (bits 0, 2, 3 set) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (60U * span) / 32U), VME_SHUFFLE_NONE,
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
    /* Per-lane mod-256 wrap add: R=0x30+0x20=0x50, G=0x20+0x10=0x30, B=(0x10+0xF5)&0xFF=0x05, A=0xFF */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 40U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFF053050));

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
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.width  = 64U;
    cfg.height = 32U;
    cfg.mode   = FT_MODE_HLE;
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

/* ========================================================================== *
 * Test 7: Frozen VFT0 v2 Upgrade Fixture & Pass-1 TLV Dry-Run Validation     *
 * ========================================================================== */

static void put_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t get_le32(const uint8_t *src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static void put_le64(uint8_t *dst, uint64_t v) {
    put_le32(dst, (uint32_t)(v & UINT64_C(0xFFFFFFFF)));
    put_le32(dst + 4U, (uint32_t)(v >> 32));
}

typedef struct FrozenV2Spec {
    uint32_t num_photons; /* 1 or 4 */
    bool     ccu_primary;
    uint32_t base_addr;
    uint32_t width;
    uint32_t height;
    uint32_t main_control[4];
    uint32_t plane_mask0;
    uint32_t dp_alu0;
    uint32_t fill_data_a0;
    uint32_t draw_inc16;
    uint32_t draw_data16;
    uint32_t draw_ctrl;
    uint32_t src_shift;
    uint32_t mask_shift;
    bool     include_vram_chunk0;
    uint8_t  vram_chunk0[4096];
} FrozenV2Spec;

static uint8_t *build_frozen_vft0_v2(const FrozenV2Spec *sp, size_t *out_len) {
    const uint32_t n_b = sp->num_photons;
    const size_t board_fixed = (32U + 1328U) * 4U;
    const size_t pre_bytes = 24U + 25U * 4U + 4U * 8U + (size_t)n_b * board_fixed;
    const size_t sparse_hdrs = ((size_t)n_b * 3U + 1U) * 4U;
    const size_t vram_extra = sp->include_vram_chunk0 ? (4U + 4096U) : 0U;
    const size_t total = pre_bytes + sparse_hdrs + vram_extra;

    uint8_t *buf = (uint8_t *)calloc(1U, total);
    assert(buf != NULL);
    uint8_t *p = buf;

    uint32_t flags = (sp->ccu_primary ? 1U : 0U) | ((n_b == 1U) ? 16U : 0U);
    put_le32(p, VME_FRAMETHROWER_SNAP_MAGIC); p += 4U;
    put_le32(p, 2U);                          p += 4U; /* VFT0 v2 */
    put_le32(p, flags);                       p += 4U;
    put_le32(p, sp->base_addr);               p += 4U;
    put_le32(p, sp->width);                   p += 4U;
    put_le32(p, sp->height);                  p += 4U;

    /* Shared DP regs (25 u32) */
    for (uint32_t i = 0U; i < 4U; i++) {
        put_le32(p, (i == 0U) ? sp->plane_mask0  : UINT32_C(0xFFFFFFFF)); p += 4U;
        put_le32(p, (i == 0U) ? sp->dp_alu0      : UINT32_C(0x55));       p += 4U;
        put_le32(p, (i == 0U) ? sp->fill_data_a0 : 0U);                   p += 4U;
        put_le32(p, 0U);                                                  p += 4U; /* fill_data_b */
    }
    put_le32(p, sp->draw_inc16 & 0xFFU); p += 4U; /* draw_inc8 */
    put_le32(p, sp->draw_inc16);         p += 4U; /* draw_inc16 */
    put_le32(p, FT_DP_CFG_DPS_8);        p += 4U; /* dp_config */
    put_le32(p, sp->draw_ctrl);          p += 4U;
    put_le32(p, sp->draw_data16 & 0xFFU);p += 4U; /* draw_data8 */
    put_le32(p, sp->draw_data16);        p += 4U; /* draw_data16 */
    put_le32(p, sp->src_shift);          p += 4U;
    put_le32(p, sp->mask_shift);         p += 4U;
    put_le32(p, 1U);                     p += 4U; /* dirty_seq */

    /* 4 shared u64 counters */
    put_le64(p, 0U); p += 8U;
    put_le64(p, 7U); p += 8U; /* vblank_count */
    put_le64(p, 11U); p += 8U; /* vram_writes */
    put_le64(p, 3U); p += 8U; /* hle_cmds_executed */

    /* Per-board fixed regs (32 u32) + RAMDAC (1328 u32) */
    for (uint32_t b = 0U; b < n_b; b++) {
        uint8_t *bp = p;
        put_le32(bp + 1U * 4U, FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT); /* DMM0 */
        put_le32(bp + 2U * 4U, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);         /* DMM1 */
        put_le32(bp + 3U * 4U, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);        /* DMM2 */
        put_le32(bp + 13U * 4U, sp->main_control[b]);                               /* MAIN-CONTROL */
        put_le32(bp + 26U * 4U, FT_VC_RESET_VIDEO_N | FT_VC_SYNC_PRESENT);          /* VIDEO-CONFIG */
        put_le32(bp + 30U * 4U, VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR);               /* irq_vector */
        /* Linear identity RAMDAC primary palette */
        uint8_t *ramdac = bp + 32U * 4U;
        for (uint32_t i = 0U; i < 1024U; i++) {
            uint32_t c = i & 0xFFU;
            put_le32(ramdac + i * 4U, c | (c << 8) | (c << 16) | UINT32_C(0xFF000000));
        }
        p += board_fixed;
    }

    /* Per-board spad/bank0/bank1 sparse sections (0 chunks each) */
    for (uint32_t b = 0U; b < n_b; b++) {
        put_le32(p, 0U); p += 4U;
        put_le32(p, 0U); p += 4U;
        put_le32(p, 0U); p += 4U;
    }

    /* Interleaved VRAM sparse section */
    if (sp->include_vram_chunk0) {
        put_le32(p, 1U); p += 4U;
        put_le32(p, 0U); p += 4U; /* chunk index 0 */
        memcpy(p, sp->vram_chunk0, 4096U);
        p += 4096U;
    } else {
        put_le32(p, 0U); p += 4U;
    }

    assert((size_t)(p - buf) == total);
    *out_len = total;
    return buf;
}

static size_t find_vft0_v3_tlv_offset(const uint8_t *buf, size_t len) {
    assert(len >= 24U);
    assert(get_le32(buf + 0U) == VME_FRAMETHROWER_SNAP_MAGIC);
    assert(get_le32(buf + 4U) == 3U);
    uint32_t flags = get_le32(buf + 8U);
    uint32_t n_b   = ((flags & 16U) != 0U) ? 1U : FT_NUM_PHOTONS;
    size_t off = 24U + (4U * 4U + 6U * 8U) + (size_t)n_b * ((33U + 1328U) * 4U);
    for (uint32_t s = 0U; s < n_b * 4U; s++) {
        assert(off + 4U <= len);
        uint32_t cnt = get_le32(buf + off);
        off += 4U + (size_t)cnt * (4U + 4096U);
    }
    assert(off + 4U <= len);
    return off;
}

static void test_vft0_v2_upgrade_and_pass1_tlv_validation(void) {
    /* A. Frozen 1-board VFT0 v2 with corrupt RO main_control bits -> normalized on upgrade */
    {
        FrozenV2Spec sp;
        memset(&sp, 0, sizeof(sp));
        sp.num_photons     = 1U;
        sp.ccu_primary     = true;
        sp.base_addr       = VME_FRAMETHROWER_CCU_BASE;
        sp.width           = 64U;
        sp.height          = 32U;
        sp.main_control[0] = FT_MC_BABY_BACKPLANE | FT_MC_DP_ENABLE; /* wrong BABY=1, FIFO_FULL_N=0 */
        sp.plane_mask0     = UINT32_C(0xFFFFFFFF);
        sp.dp_alu0         = 0x55U;

        size_t v2_len = 0U;
        uint8_t *v2_buf = build_frozen_vft0_v2(&sp, &v2_len);

        TestRig rig;
        rig_init(&rig);
        char err[128] = {0};
        assert(vme_framethrower_validate(NULL, v2_buf, v2_len, err, sizeof(err)) == IVORY_OK);
        assert(vme_framethrower_deserialize(rig.board, v2_buf, v2_len) == IVORY_OK);

        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.attached && st.num_photons == 1U && st.ccu_primary);
        assert((st.main_control & FT_MC_BABY_BACKPLANE) == 0U);
        assert((st.main_control & FT_MC_INTERBOARD_FIFO_FULL_N) != 0U);

        free(v2_buf);
        rig_destroy(&rig);
    }

    /* B. Frozen 4-board VFT0 v2: VRAM de-interleaving, shared DP splitting & live-ASQ upgrade */
    {
        FrozenV2Spec sp;
        memset(&sp, 0, sizeof(sp));
        sp.num_photons  = 4U;
        sp.ccu_primary  = false;
        sp.base_addr    = VME_FRAMETHROWER_DEFAULT_BASE;
        sp.width        = 64U;
        sp.height       = 32U;
        for (uint32_t b = 0U; b < 4U; b++) {
            sp.main_control[b] = FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N |
                                 (b << FT_MC_COMPONENT_SHIFT) |
                                 FT_MC_ASQ_RESET_N | FT_MC_RUN |
                                 FT_MC_GLOBAL_ACCESS_ENA | FT_MC_GLOBAL_READ_ENA |
                                 FT_MC_BABY_BACKPLANE | FT_MC_INTERBOARD_FIFO_FULL_N;
        }
        sp.plane_mask0  = UINT32_C(0xDEADBEEF);
        sp.dp_alu0      = 0x55U;
        sp.fill_data_a0 = UINT32_C(0xAABBCCDD);
        sp.draw_inc16   = 0x1234U;
        sp.draw_data16  = 0x5678U;
        sp.draw_ctrl    = 0x05U;
        sp.src_shift    = 0x15U;
        sp.mask_shift   = 0x2AU;
        sp.include_vram_chunk0 = true;
        /* Interleaved RGBA pixel 0=(0x11,0x22,0x33,0x44), pixel 1=(0x55,0x66,0x77,0x88) */
        sp.vram_chunk0[0] = 0x11U; sp.vram_chunk0[1] = 0x22U;
        sp.vram_chunk0[2] = 0x33U; sp.vram_chunk0[3] = 0x44U;
        sp.vram_chunk0[4] = 0x55U; sp.vram_chunk0[5] = 0x66U;
        sp.vram_chunk0[6] = 0x77U; sp.vram_chunk0[7] = 0x88U;

        size_t v2_len = 0U;
        uint8_t *v2_buf = build_frozen_vft0_v2(&sp, &v2_len);

        /* Under AUTO mode: loads cleanly, de-interleaves 4-board planar VRAM, splits DP regs,
         * and latches HLE because ASQ was running without ASQ0 state. */
        TestRig rig_auto;
        rig_init(&rig_auto);
        assert(vme_framethrower_deserialize(rig_auto.board, v2_buf, v2_len) == IVORY_OK);

        FrameThrowerStatus st_auto;
        assert(vme_framethrower_get_status(rig_auto.board, &st_auto));
        assert(st_auto.attached && st_auto.num_photons == 4U);
        assert(st_auto.asq_running && st_auto.latched_mode == FT_EXEC_HLE && !st_auto.lle_active);

        /* Verify de-interleaved 4-board planar VRAM via PIXEL mode (seg 2) & 8-BIT-COMP (seg 4) */
        const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
        assert(direct_read32(rig_auto.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE) ==
               ft_pack_dac_rgb(0x11U, 0x22U, 0x33U, 0x44U));
        assert(direct_read32(rig_auto.mem, ft_mode_addr(base, 2U, 1U), VME_SHUFFLE_NONE) ==
               ft_pack_dac_rgb(0x55U, 0x66U, 0x77U, 0x88U));

        const uint8_t exp_c0[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
        for (uint32_t c = 0U; c < 4U; c++) {
            direct_write32(rig_auto.mem, ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 4U),
                           VME_SHUFFLE_NONE,
                           FT_DMM_MODE_ENABLE_BIT | (c << 6) | FT_ADDR_MODE_8BIT_COMP);
            uint32_t w = direct_read32(rig_auto.mem, ft_mode_addr(base, 4U, 0U), VME_SHUFFLE_NONE);
            assert((w & 0xFFU) == exp_c0[c]);
        }

        /* Verify shared v2 DP registers were split onto every board */
        for (uint32_t b = 0U; b < 4U; b++) {
            FrameThrowerBoardRegs regs;
            assert(vme_framethrower_get_board_regs(rig_auto.board, b, &regs));
            assert(regs.present && regs.slot == b);
            assert(regs.dp_plane_mask[0] == UINT32_C(0xDEADBEEF));
            assert(regs.dp_fill_data_a[0] == UINT32_C(0xAABBCCDD));
            assert(regs.dp_draw_ctrl == 0x05U);
            assert(regs.dp_src_shift == 0x15U);
            assert(regs.dp_mask_shift == 0x2AU);
            assert((regs.dp_config[0] & FT_DP_CFG_DPS_8) != 0U);
            assert((regs.dp_config[0] & FT_DP_CFG_REG_READ_ENA) != 0U);
        }

        /* Under forced FT_MODE_LLE: live-ASQ v2 snapshot MUST be rejected without mutating state */
        TestRig rig_lle;
        rig_init(&rig_lle);
        FrameThrowerConfig cfg_lle;
        vme_framethrower_config_init(&cfg_lle);
        cfg_lle.boards = VME_FRAMETHROWER_BOARDS_4;
        cfg_lle.width  = 64U;
        cfg_lle.height = 32U;
        cfg_lle.mode   = FT_MODE_LLE;
        assert(vme_framethrower_attach_config(rig_lle.board, base, &cfg_lle, NULL) == IVORY_OK);
        direct_write32(rig_lle.mem, ft_local_addr(base, 0U, 0x0020U), VME_SHUFFLE_NONE,
                       UINT32_C(0x5A5A5A5A));

        char err[256] = {0};
        assert(vme_framethrower_validate(rig_lle.board, v2_buf, v2_len, err, sizeof(err)) ==
               IVORY_ERR_BAD_FORMAT);
        assert(err[0] != '\0');
        assert(vme_framethrower_deserialize(rig_lle.board, v2_buf, v2_len) == IVORY_ERR_BAD_FORMAT);
        assert(direct_read32(rig_lle.mem, ft_local_addr(base, 0U, 0x0020U), VME_SHUFFLE_NONE) ==
               UINT32_C(0x5A5A5A5A));

        free(v2_buf);
        rig_destroy(&rig_lle);
        rig_destroy(&rig_auto);
    }

    /* C. Pass-1 VFT0 v3 TLV validation: unknown non-critical skip vs unknown critical & corrupt reject */
    {
        TestRig rig_src, rig_dst;
        rig_init(&rig_src);
        rig_init(&rig_dst);
        const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards = VME_FRAMETHROWER_BOARDS_4;
        cfg.width  = 64U;
        cfg.height = 32U;
        assert(vme_framethrower_attach_config(rig_src.board, base, &cfg, NULL) == IVORY_OK);
        assert(vme_framethrower_attach_config(rig_dst.board, base, &cfg, NULL) == IVORY_OK);

        direct_write32(rig_src.mem, ft_local_addr(base, 0U, 0x0021U), VME_SHUFFLE_NONE,
                       UINT32_C(0xCAFE0001));
        direct_write32(rig_dst.mem, ft_local_addr(base, 0U, 0x0021U), VME_SHUFFLE_NONE,
                       UINT32_C(0xBEEF9999));

        size_t need = vme_framethrower_serialize(rig_src.board, NULL, 0U);
        assert(need > 64U);
        uint8_t *v3 = (uint8_t *)malloc(need + 32U);
        assert(v3 != NULL);
        assert(vme_framethrower_serialize(rig_src.board, v3, need) == need);

        char err[256] = {0};
        assert(vme_framethrower_validate(rig_dst.board, v3, need, err, sizeof(err)) == IVORY_OK);

        size_t tlv_off = find_vft0_v3_tlv_offset(v3, need);
        uint32_t orig_tlv_cnt = get_le32(v3 + tlv_off);
        assert(orig_tlv_cnt >= 4U);

        /* 1. Append unknown CRITICAL TLV ("BAD!", flags=0x80000000, len=4) -> MUST fail cleanly */
        uint8_t *crit_buf = (uint8_t *)malloc(need + 16U);
        assert(crit_buf != NULL);
        memcpy(crit_buf, v3, need);
        put_le32(crit_buf + tlv_off, orig_tlv_cnt + 1U);
        put_le32(crit_buf + need + 0U, UINT32_C(0x21444142)); /* "BAD!" */
        put_le32(crit_buf + need + 4U, UINT32_C(0x80000000)); /* CRITICAL */
        put_le32(crit_buf + need + 8U, 4U);
        put_le32(crit_buf + need + 12U, UINT32_C(0x12345678));

        err[0] = '\0';
        assert(vme_framethrower_validate(rig_dst.board, crit_buf, need + 16U, err, sizeof(err)) ==
               IVORY_ERR_BAD_FORMAT);
        assert(strstr(err, "BAD!") != NULL);
        assert(vme_framethrower_deserialize(rig_dst.board, crit_buf, need + 16U) ==
               IVORY_ERR_BAD_FORMAT);
        /* Live destination state must remain completely untouched */
        assert(direct_read32(rig_dst.mem, ft_local_addr(base, 0U, 0x0021U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xBEEF9999));

        /* 2. Corrupt first TLV length to overflow payload -> Pass-1 rejects without mutation */
        uint8_t *corrupt_buf = (uint8_t *)malloc(need);
        assert(corrupt_buf != NULL);
        memcpy(corrupt_buf, v3, need);
        put_le32(corrupt_buf + tlv_off + 4U + 8U, UINT32_C(0x00FFFFFF));
        err[0] = '\0';
        assert(vme_framethrower_validate(rig_dst.board, corrupt_buf, need, err, sizeof(err)) ==
               IVORY_ERR_BAD_FORMAT);
        assert(err[0] != '\0');
        assert(vme_framethrower_deserialize(rig_dst.board, corrupt_buf, need) ==
               IVORY_ERR_BAD_FORMAT);
        assert(direct_read32(rig_dst.mem, ft_local_addr(base, 0U, 0x0021U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xBEEF9999));

        /* 3. Append unknown NON-CRITICAL TLV ("FUT0", flags=0, len=8) -> skips cleanly */
        uint8_t *opt_buf = (uint8_t *)malloc(need + 20U);
        assert(opt_buf != NULL);
        memcpy(opt_buf, v3, need);
        put_le32(opt_buf + tlv_off, orig_tlv_cnt + 1U);
        put_le32(opt_buf + need + 0U, UINT32_C(0x30545546)); /* "FUT0" */
        put_le32(opt_buf + need + 4U, 0U);                   /* non-critical */
        put_le32(opt_buf + need + 8U, 8U);
        put_le64(opt_buf + need + 12U, UINT64_C(0x0102030405060708));

        err[0] = '\0';
        assert(vme_framethrower_validate(rig_dst.board, opt_buf, need + 20U, err, sizeof(err)) ==
               IVORY_OK);
        assert(vme_framethrower_deserialize(rig_dst.board, opt_buf, need + 20U) == IVORY_OK);
        assert(direct_read32(rig_dst.mem, ft_local_addr(base, 0U, 0x0021U), VME_SHUFFLE_NONE) ==
               UINT32_C(0xCAFE0001));

        free(opt_buf);
        free(corrupt_buf);
        free(crit_buf);
        free(v3);
        rig_destroy(&rig_dst);
        rig_destroy(&rig_src);
    }

    printf("  [PASS] test_vft0_v2_upgrade_and_pass1_tlv_validation\n");
}

/* ========================================================================== *
 * Test 8: Mode-Latch Truth Table, Switchover Log & Option 1B HLE Fault       *
 * ========================================================================== */

static void pulse_asq_reset_and_run(IvoryMem *mem, uint32_t base, uint32_t num_photons) {
    for (uint32_t b = 0U; b < num_photons; b++) {
        uint32_t mc = direct_read32(mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                    VME_SHUFFLE_NONE);
        /* STOP + assert ASQ-RESET=0 */
        direct_write32(mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE,
                       mc & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    }
    for (uint32_t b = 0U; b < num_photons; b++) {
        uint32_t mc = direct_read32(mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                                    VME_SHUFFLE_NONE);
        /* Release ASQ-RESET=1 + RUN=1 */
        direct_write32(mem, ft_local_addr(base, b, FT_DEV_MAIN_CONTROL), VME_SHUFFLE_NONE,
                       mc | FT_MC_ASQ_RESET_N | FT_MC_RUN);
    }
}

static void test_mode_latch_truth_table_and_option1b_fault(void) {
    const uint64_t k_zero_main = UINT64_C(0xFD34D715663FA325);
    const uint64_t k_zero_sync = UINT64_C(0xB9D103FD6854A325);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;

    /* 1. {AUTO, HLE, LLE} x {zero-bank, custom-main, custom-sync} truth table */
    const FrameThrowerMode policies[3] = { FT_MODE_AUTO, FT_MODE_HLE, FT_MODE_LLE };
    for (uint32_t pi = 0U; pi < 3U; pi++) {
        TestRig rig;
        rig_init(&rig);
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards = VME_FRAMETHROWER_BOARDS_4;
        cfg.width  = 64U;
        cfg.height = 32U;
        cfg.mode   = policies[pi];
        assert(vme_framethrower_attach_config(rig.board, base, &cfg, NULL) == IVORY_OK);

        /* Case A: all-zero microcode banks (AUTO now defaults to LLE; HLE requires explicit FT_MODE_HLE) */
        pulse_asq_reset_and_run(rig.mem, base, 4U);
        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.mode_policy == policies[pi]);
        assert(st.main_hash == k_zero_main);
        assert(st.sync_hash == k_zero_sync);
        FrameThrowerExecMode exp_zero = (policies[pi] == FT_MODE_HLE) ? FT_EXEC_HLE : FT_EXEC_LLE;
        assert(st.latched_mode == exp_zero);
        assert(st.lle_active == (exp_zero == FT_EXEC_LLE));
        /* Option A nosync_vram must be false when LLE is active & running, true in HLE */
        assert(vme_bus_is_nosync_vram(rig.board->vme, ft_mode_addr(base, 6U, 0U)) ==
               !st.lle_active);

        /* Transition-only switchover check: re-pulsing reset with same banks must NOT add event */
        uint32_t sw_before = st.switch_count;
        pulse_asq_reset_and_run(rig.mem, base, 4U);
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.switch_count == sw_before);

        /* Case B: custom Main word on board 0 (0x06E00000 = nop, 0x02FFFFFE = br 0) */
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0U),
                       VME_SHUFFLE_NONE, UINT32_C(0x06E00000));
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 1U),
                       VME_SHUFFLE_NONE, UINT32_C(0x02FFFFFE));
        pulse_asq_reset_and_run(rig.mem, base, 4U);
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.main_hash != k_zero_main);
        FrameThrowerExecMode exp_custom = (policies[pi] == FT_MODE_HLE) ? FT_EXEC_HLE : FT_EXEC_LLE;
        assert(st.latched_mode == exp_custom);
        assert(st.lle_active == (exp_custom == FT_EXEC_LLE));
        if (policies[pi] == FT_MODE_AUTO) {
            assert(st.switch_count == sw_before + 1U);
            assert(strcmp(st.matched_profile, "custom-ucode") == 0);
            FrameThrowerSwitchEvent evs[FT_SWITCH_LOG_CAP];
            uint32_t n_ev = vme_framethrower_get_switch_log(rig.board, evs, FT_SWITCH_LOG_CAP);
            assert(n_ev >= 1U);
            assert(evs[n_ev - 1U].prev_mode == FT_EXEC_LLE &&
                   evs[n_ev - 1U].new_mode == FT_EXEC_LLE);
        }

        /* Case C: clear Main back to zero, write custom Sync word at 0x7C00 on board 2 */
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0U),
                       VME_SHUFFLE_NONE, 0U);
        direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 1U),
                       VME_SHUFFLE_NONE, 0U);
        direct_write32(rig.mem, ft_local_addr(base, 2U, FT_DEV_UCODE_BANK0_BASE + 0x7C00U),
                       VME_SHUFFLE_NONE, UINT32_C(0x06E00000));
        pulse_asq_reset_and_run(rig.mem, base, 4U);
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.latched_mode == exp_custom);

        /* Case D: restore all-zero -> AUTO profile transitions back to zero-bank (still LLE) */
        direct_write32(rig.mem, ft_local_addr(base, 2U, FT_DEV_UCODE_BANK0_BASE + 0x7C00U),
                       VME_SHUFFLE_NONE, 0U);
        uint32_t sw_pre_back = st.switch_count;
        pulse_asq_reset_and_run(rig.mem, base, 4U);
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.latched_mode == exp_zero);
        if (policies[pi] == FT_MODE_AUTO) {
            assert(st.switch_count == sw_pre_back + 1U);
            assert(strcmp(st.matched_profile, "zero-bank") == 0);
        }

        rig_destroy(&rig);
    }

    /* 2. Option 1B unimplemented HLE opcode fault contract (OQ3 command-queue.ibin handshake) */
    {
        TestRig rig;
        rig_init(&rig);
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards = VME_FRAMETHROWER_BOARDS_4;
        cfg.width  = 64U;
        cfg.height = 32U;
        cfg.mode   = FT_MODE_HLE;
        assert(vme_framethrower_attach_config(rig.board, base, &cfg, NULL) == IVORY_OK);

        pulse_asq_reset_and_run(rig.mem, base, 4U);
        /* Enqueue unimplemented stock opcode 42 (>= 3) at FP=0x2000 */
        const uint32_t unimpl_op = 42U;
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_MAIN_QUEUE + 1U),
                       VME_SHUFFLE_NONE, FT_OP_EXECUTE_WAIT);
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_MAIN_QUEUE),
                       VME_SHUFFLE_NONE, unimpl_op);

        /* Verify OQ3 contract across all 4 boards */
        for (uint32_t b = 0U; b < 4U; b++) {
            assert(direct_read32(rig.mem, ft_local_addr(base, b, FT_SPAD_ERROR_FLAG),
                                 VME_SHUFFLE_NONE) == unimpl_op);
            assert(direct_read32(rig.mem, ft_local_addr(base, b, FT_SPAD_ERROR_PC),
                                 VME_SHUFFLE_NONE) == FT_SPAD_MAIN_QUEUE);
            assert(direct_read32(rig.mem, ft_local_addr(base, b, FT_SPAD_FRAME_POINTER),
                                 VME_SHUFFLE_NONE) == FT_SPAD_MAIN_QUEUE);
            assert(direct_read32(rig.mem, ft_local_addr(base, b, FT_SPAD_MAIN_QUEUE),
                                 VME_SHUFFLE_NONE) == unimpl_op);
        }
        /* Must NOT assert any VMEbus IRQ */
        assert(vme_bus_pending_merlin_irqs(rig.board->vme) == 0U);

        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.hle_unimpl_count >= 1U);
        assert(st.hle_last_unimpl_op == unimpl_op);
        assert(st.hle_last_unimpl_fp == FT_SPAD_MAIN_QUEUE);

        /* Re-trigger same (op, fp) to exercise rate-limiting path without crashing or corrupting */
        uint64_t cnt1 = st.hle_unimpl_count;
        direct_write32(rig.mem, ft_global_addr(base, FT_SPAD_MAIN_QUEUE),
                       VME_SHUFFLE_NONE, unimpl_op);
        assert(vme_framethrower_get_status(rig.board, &st));
        assert(st.hle_unimpl_count >= cnt1);
        assert(st.hle_last_unimpl_op == unimpl_op);

        rig_destroy(&rig);
    }

    printf("  [PASS] test_mode_latch_truth_table_and_option1b_fault\n");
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
    test_milestone_4c_command_queue_hle();
    test_shuffle_global_and_snapshot_roundtrip();
    test_irq_mask_comp_modes_and_hardening();
    test_option_a_ft_nosync_vram();
    test_vft0_v2_upgrade_and_pass1_tlv_validation();
    test_mode_latch_truth_table_and_option1b_fault();
    test_hardware_accuracy_dp_fill_global_rora_and_peek();
    test_interlaced_bit_weaving_and_dynamic_resolution();
    test_progressive_1080p_and_1200p_scanout();
    test_avx2_vs_scalar_scanout_parity();
    test_avp_boards_probe_regs_and_dvc_framegrab();
    test_avp_dvc_loopback_dp_ctx3_and_am2910();
    printf("All FrameThrower unit tests PASSED.\n");
    return 0;
}
