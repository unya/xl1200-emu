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

static void ft_ramdac_set_addr(IvoryMem *mem, uint32_t base, uint32_t addr10) {
    direct_write32(mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_0), VME_SHUFFLE_NONE,
                   addr10 & 0xFFU);
    direct_write32(mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_1), VME_SHUFFLE_NONE,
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

/* ========================================================================== *
 * Test 1: Milestone 4a — Probe, ID-PROM, CCU 1-bit Console, Microcode, IRQ   *
 * ========================================================================== */

static void test_milestone_4a_ccu_probe_ramdac_vblank_irq(void) {
    TestRig rig;
    rig_init(&rig);

    /* Unaligned base must be rejected */
    assert(vme_framethrower_attach(rig.board, UINT32_C(0x10000000), 64U, 32U, false, NULL) ==
           IVORY_ERR_INVALID_ARG);

    /* Attach CCU primary FrameThrower at VME_FRAMETHROWER_CCU_BASE (0x00000000) */
    uint32_t slot = 99U;
    assert(vme_framethrower_attach(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                   64U, 32U, true, &slot) == IVORY_OK);
    assert(slot < VME_MAX_DEVICES);

    const uint32_t base = VME_FRAMETHROWER_CCU_BASE;

    /* 1. Verify authentic Photon Rev 2 ID-PROM at slot 0 via direct & polled VME */
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 0U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0xAAU);
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 1U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0x55U);
    assert((vme_polled_read(rig.board, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 2U), 4U) &
            0xFFU) == 0x10U);
    /* Part number 0x00029B69 LE at [3..6] */
    uint32_t pn = 0U;
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t b = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 3U + i),
                                   VME_SHUFFLE_NONE) & 0xFFU;
        pn |= (b << (i * 8U));
    }
    assert(pn == UINT32_C(0x00029B69));
    /* Serial number 1200 >= 400 (Rev 2) at [7..10] */
    uint32_t sn = 0U;
    for (uint32_t i = 0U; i < 4U; i++) {
        uint32_t b = vme_polled_read(rig.board,
                                     ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 7U + i), 4U) &
                     0xFFU;
        sn |= (b << (i * 8U));
    }
    assert(sn == 1200U);
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 30U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0x00U);
    assert((direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ID_PROM_BASE + 31U),
                          VME_SHUFFLE_NONE) & 0xFFU) == 0xFFU);

    /* 2. Slots 1..7 must raise VME BERR so probe-system-slots finds exactly 1 Photon */
    for (uint32_t s = 1U; s < 8U; s++) {
        uint32_t dummy = 0U;
        assert(!vme_polled_read_try(rig.board,
                                    ft_local_addr(base, s, FT_DEV_ID_PROM_BASE), 4U, &dummy));
    }

    /* 3. Core status registers */
    assert(direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_ASQ_REVISION),
                         VME_SHUFFLE_NONE) == 2U);
    uint32_t mc = direct_read32(rig.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    assert((mc & FT_MC_BABY_BACKPLANE) == 0U);
    assert((mc & FT_MC_INTERBOARD_FIFO_FULL_N) != 0U);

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

    rig_destroy(&rig);
    printf("  [PASS] test_milestone_4a_ccu_probe_ramdac_vblank_irq\n");
}

/* ========================================================================== *
 * Test 2: Milestone 4b — VRAM Modes, DP/Fill Windows, ASQ Stub & BIT Scanout *
 * ========================================================================== */

static void test_milestone_4b_vram_dp_fill_asq_bit_scanout(void) {
    TestRig rig;
    rig_init(&rig);

    uint32_t slot = 0U;
    assert(vme_framethrower_attach(rig.board, VME_FRAMETHROWER_BASE_DEFAULT,
                                   64U, 32U, false, &slot) == IVORY_OK);
    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;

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

    /* 4. Folded 32-bit BIT VIDEO-BLOCK Scanout:
     *    Block 0 (lines 0..7):  32-bit folded + transparent overlay (ALPHA-7-6) + 2x X-ZOOM
     *    Block 1 (lines 8..15): negative LINE-START black block
     *    Block 2 (lines 16..31): 32-bit folded replacement overlay with ALTERNATE-MAP */
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, FT_VDP2_FOLDED_MODE);

    /* Program overlay[1] = bright magenta (0xFF, 0x00, 0xFF), alt[5] = gold (0xEE, 0xCC, 0x11) */
    ft_ramdac_set_addr(rig.mem, base, 0x101U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xFFU, 0x00U, 0xFFU, 0xFFU));
    ft_ramdac_set_addr(rig.mem, base, 0x005U);
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_DEV_RAMDAC_CTRL_2),
                   VME_SHUFFLE_NONE, ft_pack_dac_rgb(0xEEU, 0xCCU, 0x11U, 0xFFU));

    /* Write folded pixels via PIXEL mode (segment 2), stride = 256*8 = 2048 px:
     *   row 0, col 0: R=0x20, G=0x40, B=0x60, A=0x00 (normal)
     *   row 0, col 1: R=0x20, G=0x40, B=0x60, A=0x40 (ALPHA-7-6 = 1 -> magenta overlay)
     *   row 2, col 0: R=0x10, G=0x20, B=0x30, A=0x05 (replacement overlay -> alt[5]) */
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x00U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 1U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x20U, 0x40U, 0x60U, 0x40U));
    direct_write32(rig.mem, ft_mode_addr(base, 2U, 2U * 2048U + 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x10U, 0x20U, 0x30U, 0x05U));

    /* Write 3 circular VIDEO-BLOCKs at 0x1000, 0x100A, 0x1014 */
    const uint32_t blk0 = FT_SPAD_BIT_QUEUE;
    const uint32_t blk1 = FT_SPAD_BIT_QUEUE + 10U;
    const uint32_t blk2 = FT_SPAD_BIT_QUEUE + 20U;

    /* Block 0: folded + ALPHA-7-6 overlay (vdp2 = 0x80 | (1<<2) = 0x84), x_zoom = 1 (2x), 8 lines */
    uint32_t b0[10] = { UINT32_C(0xB0000000), 256U, 14U, 0U, 0U, 1U, 1U, 0x84U, 8U, blk1 };
    /* Block 1: black block (LINE-START = -1), 8 lines */
    uint32_t b1[10] = { UINT32_C(0xB0000000), 256U, 14U, UINT32_C(0xFFFFFFFF), 0U, 0U, 1U, 0x80U, 8U, blk2 };
    /* Block 2: row 2 start (2*256=512), replacement alt overlay (vdp2=0x90, vdp3=0xF -> 0xF90) */
    uint32_t b2[10] = { UINT32_C(0xB0000000) | 512U, 256U, 14U, 0U, 0U, 0U, 1U, 0x0F90U, 16U, blk0 };
    for (uint32_t i = 0U; i < 10U; i++) {
        direct_write32(rig.mem, ft_local_addr(base, 0U, blk0 + i), VME_SHUFFLE_NONE, b0[i]);
        direct_write32(rig.mem, ft_local_addr(base, 0U, blk1 + i), VME_SHUFFLE_NONE, b1[i]);
        direct_write32(rig.mem, ft_local_addr(base, 0U, blk2 + i), VME_SHUFFLE_NONE, b2[i]);
    }
    direct_write32(rig.mem, ft_local_addr(base, 0U, FT_SPAD_BIT_FRAME_POINTER),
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
    /* Block 2 (row 16): replacement overlay from alt[5] = gold (0xEE, 0xCC, 0x11) */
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

    /* 5. DRAW-TRIANGLE (12): right triangle (10,30)-(10,36)-(16,36), color=0x33 */
    uint32_t tri[27];
    memset(tri, 0, sizeof(tri));
    tri[3]  = 10U; tri[4]  = 36U; /* x2, y2 */
    tri[8]  = 16U; tri[9]  = 36U; /* x3, y3 */
    tri[10] = 0x33U;              /* color */
    tri[11] = 0x55U;              /* alu */
    tri[12] = 0xFFU;              /* mask */
    tri[13] = span;               /* span */
    tri[14] = 10U; tri[15] = 30U; /* x1, y1 */
    tri[18] = 0U;  tri[19] = 127U;/* clip xmin, xmax */
    tri[20] = 0U;  tri[21] = 127U;/* clip ymin, ymax */
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_TRIANGLE, tri, 27U);
    /* Interior point (12, 35) must be 0x33; outside point (15, 31) must be 0x00 */
    uint32_t tri_w_in  = direct_read32(rig.mem, ft_mode_addr(base, 1U, (35U * span + 12U) / 4U),
                                       VME_SHUFFLE_NONE);
    uint32_t tri_w_out = direct_read32(rig.mem, ft_mode_addr(base, 1U, (31U * span + 12U) / 4U),
                                       VME_SHUFFLE_NONE);
    assert((tri_w_in & 0xFFU) == 0x33U);
    assert(((tri_w_out >> 24) & 0xFFU) == 0x00U);

    /* 6. BITBLT (13): overlapping shift right by +2 pixels on row 2 (sx=4 -> dx=6, w=4, h=1) */
    /* First write distinct bytes [0x11, 0x22, 0x33, 0x44] at (4, 40) */
    direct_write32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 4U) / 4U), VME_SHUFFLE_NONE,
                   UINT32_C(0x44332211));
    uint32_t blt[17] = {
        0x55U, 4U, 4U, 40U, 0U, 0U, 6U, 40U, 1U, span, 0xFFU, 4U, 1U, 0U, 0U, 0U, span
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_BITBLT, blt, 17U);
    /* Pixels 4..9 on row 40 must now be [0x11, 0x22, 0x11, 0x22, 0x33, 0x44] */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 4U) / 4U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x22112211));
    assert((direct_read32(rig.mem, ft_mode_addr(base, 1U, (40U * span + 8U) / 4U),
                          VME_SHUFFLE_NONE) & 0xFFFFU) == UINT32_C(0x00004433));

    /* 7. BITBLT-CHAR (15), BITBLT-STIPPLE (17), and DRAW-STRING (19) with PUSH-DATA-ARRAY */
    /* Place a 1-bit font/stipple pattern in plane 0 at offset 60*128 = 7680 (word 240):
     *   glyph row 0 = 0b0000_1101 (bits 0, 2, 3 set) */
    direct_write32(rig.mem, ft_mode_addr(base, 3U, (60U * span) / 32U), VME_SHUFFLE_NONE,
                   UINT32_C(0x0000000D));
    uint32_t ch_args[7] = { 0x55U, 60U * span, 62U * span, 1U, span, 0xFFU, 0xE1U };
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

    /* DRAW-STRING (19) with authentic PUSH-DATA-ARRAY inline jump:
     *   2 chars {0, 0}, char_space=4, char_height=1, s_origin=60*span -> d_loc=64*span */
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
        0x55U, 0xFFU, 0xB2U, 60U * span, 64U * span, span, span, 4U, 1U, 2U, str_addr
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

    /* 8. Folded 32-bit DRAW-CIRCLE-FOLDED (253) & ADD-RECTANGLE-FOLDED (257) */
    uint32_t circ_args[11] = {
        FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF102030),
        40U, 80U, 4U, span, 0U, 0U, 127U, 127U
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_DRAW_CIRCLE_FOLDED, circ_args, 11U);
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 40U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFF102030));
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 44U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFF102030));

    uint32_t add_rect_f[8] = {
        1U, 1U, 40U, 80U, UINT32_C(0x00F51020), span, FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0x00FFFFFF)
    };
    qfp = ft_enqueue_cmd(rig.mem, base, qfp, FT_OP_ADD_RECTANGLE_FOLDED, add_rect_f, 8U);
    /* Per-lane saturating add: R=0x30+0x20=0x50, G=0x20+0x10=0x30, B=0x10+0xF5=0xFF, A=0xFF */
    assert(direct_read32(rig.mem, ft_mode_addr(base, 2U, 80U * span + 40U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xFFFF3050));

    /* Verify status counters */
    FrameThrowerStatus st;
    assert(vme_framethrower_get_status(rig.board, &st));
    assert(st.attached && st.asq_running);
    assert(st.frame_pointer == qfp);
    assert(st.hle_cmds_executed >= 11U);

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

    /* 1. Verify Global broadcast space gated by MAIN-CONTROL<12:13> */
    direct_write32(rig1.mem, ft_global_addr(base, 0x100U), VME_SHUFFLE_NONE, UINT32_C(0xCAFEBABE));
    assert(direct_read32(rig1.mem, ft_local_addr(base, 0U, 0x100U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xCAFEBABE));
    uint32_t mc = direct_read32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                                VME_SHUFFLE_NONE);
    /* Clear GLOBAL-READ-ENA -> polled global read must BERR */
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                   VME_SHUFFLE_NONE, mc & ~FT_MC_GLOBAL_READ_ENA);
    uint32_t dummy = 0U;
    assert(!vme_polled_read_try(rig1.board, ft_global_addr(base, 0x100U), 4U, &dummy));
    /* Restore GLOBAL-READ-ENA */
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

    /* 3. Populate VRAM, RAMDAC, Microcode, Registers, and Render Reference Frame */
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_DISP_MEM_MODE_0 + 2U),
                   VME_SHUFFLE_NONE, FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_VDP_CONTROL_2),
                   VME_SHUFFLE_NONE, FT_VDP2_FOLDED_MODE);
    direct_write32(rig1.mem, ft_mode_addr(base, 2U, 0U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x12U, 0x34U, 0x56U, 0xFFU));
    direct_write32(rig1.mem, ft_mode_addr(base, 2U, 1024U + 5U), VME_SHUFFLE_NONE,
                   ft_pack_dac_rgb(0x9AU, 0xBCU, 0xDEU, 0xFFU));
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                   VME_SHUFFLE_NONE, UINT32_C(0xABCD1234));
    direct_write32(rig1.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 5U),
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

    /* Verify auto-attached card matches state & renders bit-identical ARGB8888 */
    FrameThrowerStatus st2;
    assert(vme_framethrower_get_status(rig2.board, &st2));
    assert(st2.attached && st2.base_addr == base && st2.width == 64U && st2.height == 32U);
    assert(st2.folded_mode);
    assert(direct_read32(rig2.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 5U),
                         VME_SHUFFLE_NONE) == UINT32_C(0xABCD1234));
    assert(direct_read32(rig2.mem, ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 5U),
                         VME_SHUFFLE_NONE) == UINT32_C(0x0056789A));
    assert(direct_read32(rig2.mem, ft_local_addr(base, 0U, 0x100U), VME_SHUFFLE_NONE) ==
           UINT32_C(0xCAFEBABE));

    /* Find slot on rig2 and compare rendered ARGB8888 pixel-for-pixel */
    uint32_t slot2 = VME_MAX_DEVICES;
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlotInfo si;
        if (vme_bus_get_slot_info(rig2.board->vme, i, &si) && si.kind == VME_CARD_FRAMETHROWER) {
            slot2 = i;
            break;
        }
    }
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

    free(buf);
    rig_destroy(&rig2);
    rig_destroy(&rig1);
    printf("  [PASS] test_shuffle_global_and_snapshot_roundtrip\n");
}

int main(void) {
    printf("Running Symbolics FrameThrower (Photon Rev 2 + AVP) unit tests...\n");
    test_milestone_4a_ccu_probe_ramdac_vblank_irq();
    test_milestone_4b_vram_dp_fill_asq_bit_scanout();
    test_milestone_4c_command_queue_hle();
    test_shuffle_global_and_snapshot_roundtrip();
    printf("All FrameThrower unit tests PASSED.\n");
    return 0;
}
