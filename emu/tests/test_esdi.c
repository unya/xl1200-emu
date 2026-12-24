/*
 * SPDX-License-Identifier: MIT
 *
 * test_esdi.c — National DP8466 ESDI Disk Controller Unit Tests
 *
 * Verifies:
 *   1. 17-bit MSB-first odd-parity ESDI serial command/status handshake
 *      (Seek, Recalibrate, Request Configuration mods 0,1,3,4,7,8, Set Sector Size,
 *      parity fault -> Attention -> esdi_cable IRQ <15> + Reset Attention).
 *   2. ECO != 0/15 3-bit drive-ID un-twiddle (IO0 ECO=5 vs ECO=0).
 *   3. DP8466 Read (0xD6), Write (0x96), Format (0xAC) 1,280-byte sector transfers
 *      with DMA ring [start, wrap) wraparound and IRQs <12> / <15>.
 *   4. RO, RW, and sparse-overlay persistence across detach/re-attach.
 */

#include "../src/merlin/block_overlay.h"
#include "emu_io.h"
#include "emu_os.h"
#include "ivory_drive_presets.h"
#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Board-relative register bits matching esdi_dp8466.c */
#define ESDI_CTRL_DMA_TRANSMIT      UINT32_C(0x80)
#define ESDI_CTRL_CLR_TRIGGER_IRQ_L UINT32_C(0x40)
#define ESDI_CTRL_CLR_OVERRUN_IRQ_L UINT32_C(0x20)
#define ESDI_CTRL_EN_HEAD_SEL_BUF   UINT32_C(0x10)
#define ESDI_CTRL_RESET_DP8466_L    UINT32_C(0x08)
#define ESDI_CTRL_CLR_DP8466_IRQ_L  UINT32_C(0x04)
#define ESDI_CTRL_IDLE              (ESDI_CTRL_CLR_TRIGGER_IRQ_L | ESDI_CTRL_CLR_OVERRUN_IRQ_L | \
                                     ESDI_CTRL_EN_HEAD_SEL_BUF   | ESDI_CTRL_RESET_DP8466_L   | \
                                     ESDI_CTRL_CLR_DP8466_IRQ_L)

#define ESDI_IFACE_CABLE_INT        (UINT32_C(1) << 14)
#define ESDI_IFACE_TRANSFER_REQ     (UINT32_C(1) << 13)
#define ESDI_IFACE_COMMAND_DATA     (UINT32_C(1) << 12)
#define ESDI_IFACE_INTERNAL_XFER    (UINT32_C(1) << 11)
#define ESDI_IFACE_DRIVE_SHIFT      8U

#define ESDI_STAT_INT_XFER_ACK      (UINT32_C(1) << 9)
#define ESDI_STAT_INT_STATUS        (UINT32_C(1) << 8)
#define ESDI_STAT_INT_ATTENTION     (UINT32_C(1) << 2)
#define ESDI_STAT_INT_READY         (UINT32_C(1) << 0)

#define DP8466_REG_STATUS           0x00U
#define DP8466_REG_ERROR            0x01U
#define DP8466_REG_COMMAND          0x10U
#define DP8466_REG_OPERATION        0x11U
#define DP8466_REG_SECTOR_CNT       0x12U
#define DP8466_REG_NSO              0x13U
#define DP8466_REG_CYL_HI           0x14U
#define DP8466_REG_CYL_LO           0x15U
#define DP8466_REG_HEAD             0x16U
#define DP8466_REG_SEC_SIZE_LO      0x38U
#define DP8466_REG_SEC_SIZE_HI      0x39U

#define DP8466_STAT_ERROR           UINT8_C(0x80)
#define DP8466_OP_IE                UINT8_C(0x02)
#define DP8466_CMD_READ_SECTORS     UINT8_C(0xD6)
#define DP8466_CMD_WRITE_SECTORS    UINT8_C(0x96)
#define DP8466_CMD_FORMAT_TRACK     UINT8_C(0xAC)

static uint32_t io_rd(MerlinBoard *b, uint32_t pma) {
    IvoryWord w = {0};
    assert(merlin_io_read(b, pma, &w) == IVORY_OK);
    return w.q.pointer;
}

static void io_wr(MerlinBoard *b, uint32_t pma, uint32_t val) {
    assert(merlin_io_write(b, pma, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static uint8_t twiddle3(uint8_t id) {
    id &= 0x07U;
    return (uint8_t)(((id & 1U) << 2) | (id & 2U) | ((id >> 2) & 1U));
}

static uint32_t make_odd_parity_17(uint16_t cmd16) {
    uint32_t v = ((uint32_t)cmd16) << 1;
    uint32_t p = cmd16;
    p ^= (p >> 8);
    p ^= (p >> 4);
    p ^= (p >> 2);
    p ^= (p >> 1);
    /* Odd parity: if popcount(cmd16) is even, set LSB = 1 */
    if ((p & 1U) == 0U) {
        v |= 1U;
    }
    return v;
}

/* Select internal drive on IO0 and shift a 17-bit serial command MSB-first */
static void esdi_send_raw17(MerlinBoard *b, uint8_t raw_sel_id, uint32_t word17) {
    uint32_t base = ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER |
                    (((uint32_t)(raw_sel_id & 7U)) << ESDI_IFACE_DRIVE_SHIFT);
    io_wr(b, MERLIN_ESDI_IFACE_PMA, base);
    for (int bit = 16; bit >= 0; bit--) {
        uint32_t dbit = ((word17 >> (unsigned)bit) & 1U) ? ESDI_IFACE_COMMAND_DATA : 0U;
        io_wr(b, MERLIN_ESDI_IFACE_PMA, base | dbit | ESDI_IFACE_TRANSFER_REQ);
        assert((io_rd(b, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_XFER_ACK) != 0U);
        io_wr(b, MERLIN_ESDI_IFACE_PMA, base | dbit);
        assert((io_rd(b, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_XFER_ACK) == 0U);
    }
}

static void esdi_send_cmd(MerlinBoard *b, uint8_t raw_sel_id, uint16_t cmd16) {
    esdi_send_raw17(b, raw_sel_id, make_odd_parity_17(cmd16));
}

/* Clock out 17-bit MSB-first odd-parity status response; returns 16-bit payload */
static uint16_t esdi_recv_status(MerlinBoard *b, uint8_t raw_sel_id) {
    uint32_t base = ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER |
                    (((uint32_t)(raw_sel_id & 7U)) << ESDI_IFACE_DRIVE_SHIFT);
    uint32_t acc = 0U;
    for (int bit = 16; bit >= 0; bit--) {
        io_wr(b, MERLIN_ESDI_IFACE_PMA, base | ESDI_IFACE_TRANSFER_REQ);
        uint32_t st = io_rd(b, MERLIN_ESDI_CABLE_STATUS_PMA);
        assert((st & ESDI_STAT_INT_XFER_ACK) != 0U);
        acc = (acc << 1) | ((st & ESDI_STAT_INT_STATUS) ? 1U : 0U);
        io_wr(b, MERLIN_ESDI_IFACE_PMA, base);
    }
    /* Verify odd parity across all 17 bits */
    uint32_t p = acc & UINT32_C(0x1FFFF);
    p ^= (p >> 16); p ^= (p >> 8); p ^= (p >> 4); p ^= (p >> 2); p ^= (p >> 1);
    assert((p & 1U) == 1U);
    return (uint16_t)(acc >> 1);
}

static void create_test_disk(const char *path, uint32_t num_sectors) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    uint8_t sec[MERLIN_ESDI_SECTOR_BYTES];
    for (uint32_t s = 0U; s < num_sectors; s++) {
        for (uint32_t i = 0U; i < MERLIN_ESDI_SECTOR_BYTES; i++) {
            sec[i] = (uint8_t)((s * 37U + i * 3U + 0x11U) & 0xFFU);
        }
        assert(fwrite(sec, 1U, sizeof(sec), fp) == sizeof(sec));
    }
    fclose(fp);
}

static void test_serial_handshake_and_eco_twiddle(const char *disk_path) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Attach drive 1 (internal port 0) */
    assert(merlin_esdi_attach_disk(board, 0U, 0U, 1U, disk_path, false) == IVORY_OK);

    /* Default ECO has IO0 nibble = 5 (twiddle active): drive 1 is selected via twiddle3(1)=4 */
    uint8_t sel_twid = twiddle3(1U);
    assert(sel_twid == 4U);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel_twid << ESDI_IFACE_DRIVE_SHIFT));
    assert((io_rd(board, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_READY) != 0U);

    /* Selecting untwiddled 1 when ECO=5 actually selects unattached drive 4 -> not ready */
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | (1U << ESDI_IFACE_DRIVE_SHIFT));
    assert((io_rd(board, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_READY) == 0U);

    /* Request Configuration mods 0, 1, 3, 4, 7, 8 on twiddled drive 1 */
    static const uint8_t k_mods[6] = { 0U, 1U, 3U, 4U, 7U, 8U };
    uint16_t cfg_vals[6] = {0};
    for (size_t i = 0U; i < 6U; i++) {
        uint16_t cmd = (uint16_t)((0x3U << 12) | ((uint16_t)k_mods[i] << 8));
        esdi_send_cmd(board, sel_twid, cmd);
        cfg_vals[i] = esdi_recv_status(board, sel_twid);
    }
    /* Mod 0: general config (0x4040 hard-sectored fixed disk); Mod 1: cylinders > 0;
     * Mod 3: heads > 0; Mod 4: unformatted bytes/track > 1280;
     * Mod 7: ISG after index / ISG bytes; Mod 8: PLO sync bytes (12) */
    assert(cfg_vals[0] == UINT16_C(0x4040));
    assert(cfg_vals[1] > 0U);
    assert((cfg_vals[2] & 0xFFU) > 0U);
    assert(cfg_vals[3] >= MERLIN_ESDI_SECTOR_BYTES);
    assert(cfg_vals[4] != 0U);
    assert(cfg_vals[5] == 12U);

    /* Set Sector Size (0x9), Seek (0x0) to cyl 1, Recalibrate (0x1) */
    esdi_send_cmd(board, sel_twid, (uint16_t)((0x9U << 12) | MERLIN_ESDI_SECTOR_BYTES));
    esdi_send_cmd(board, sel_twid, (uint16_t)((0x0U << 12) | 1U));
    esdi_send_cmd(board, sel_twid, (uint16_t)(0x1U << 12));
    esdi_send_cmd(board, sel_twid, (uint16_t)(0x2U << 12)); /* Request Status */
    uint16_t drv_st = esdi_recv_status(board, sel_twid);
    assert((drv_st & 0x0FFFU) == 0U); /* No fault bits set */

    /* Bad parity command -> sets Parity Fault (0x0080), Attention, and esdi_cable IRQ <15> */
    uint32_t bad_word17 = make_odd_parity_17(0x2000U) ^ 1U;
    esdi_send_raw17(board, sel_twid, bad_word17);
    assert((io_rd(board, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_ATTENTION) != 0U);
    merlin_refresh_irq_cache(board);
    assert((io_rd(board, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 15)) != 0U);

    /* Request Status reports parity fault; Control/Reset Attention (0x5) + IRQ write clears it */
    esdi_send_cmd(board, sel_twid, (uint16_t)(0x2U << 12));
    assert((esdi_recv_status(board, sel_twid) & 0x0080U) != 0U);
    esdi_send_cmd(board, sel_twid, (uint16_t)(0x5U << 12));
    io_wr(board, MERLIN_ESDI_IRQ_PMA, 0U);
    merlin_refresh_irq_cache(board);
    assert((io_rd(board, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_ATTENTION) == 0U);
    assert((io_rd(board, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 15)) == 0U);

    /* Flip IO0 ECO nibble to 0 (disable twiddle) -> raw drive ID 1 is now ready */
    board->vme_timeout &= ~(UINT32_C(0xF) << MERLIN_ECO_IO0_SHIFT);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | (1U << ESDI_IFACE_DRIVE_SHIFT));
    assert((io_rd(board, MERLIN_ESDI_CABLE_STATUS_PMA) & ESDI_STAT_INT_READY) != 0U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_esdi_serial_handshake_and_eco_twiddle\n");
}

#define ESDI_SECTOR_WORDS           (MERLIN_ESDI_SECTOR_BYTES / 4U)

static void dp8466_wr(MerlinBoard *b, uint32_t reg, uint8_t val) {
    io_wr(b, MERLIN_ESDI_DP8466_BASE_PMA + reg, (uint32_t)val);
}

static uint8_t dp8466_rd(MerlinBoard *b, uint32_t reg) {
    return (uint8_t)(io_rd(b, MERLIN_ESDI_DP8466_BASE_PMA + reg) & 0xFFU);
}

static void test_dp8466_dma_ring_and_persistence(const char *ro_path,
                                                 const char *rw_path,
                                                 const char *ovl_path) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Drive 1 = RW, Drive 2 = RO, Drive 3 = Overlay */
    assert(merlin_esdi_attach_disk(board, 0U, 0U, 1U, rw_path, false) == IVORY_OK);
    assert(merlin_esdi_attach_disk(board, 0U, 0U, 2U, ro_path, true) == IVORY_OK);
    assert(merlin_esdi_attach_disk_overlay(board, 0U, 0U, 3U, ro_path, ovl_path) == IVORY_OK);

    /* 1. Read sector 0 from Drive 1 across a DMA ring wraparound boundary!
     * Set start_seg=1 (0x1000), wrap_seg=2 (0x2000), dma_ptr=0x1F80 (128 words before wrap).
     * One 1,280-byte sector = 320 words -> writes 0x1F80..0x1FFF (128 words), wraps to 0x1000..0x10BF (192 words). */
    uint8_t sel1 = twiddle3(1U);
    io_wr(board, MERLIN_ESDI_CTRL_PMA, ESDI_CTRL_IDLE);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel1 << ESDI_IFACE_DRIVE_SHIFT));
    io_wr(board, MERLIN_ESDI_START_WRAP_PMA, (2U << 3) | 1U);
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x1F80U);
    io_wr(board, MERLIN_ESDI_HEAD_SEL_PMA, 0U);
    dp8466_wr(board, DP8466_REG_OPERATION, DP8466_OP_IE);
    dp8466_wr(board, DP8466_REG_SEC_SIZE_LO, (uint8_t)(MERLIN_ESDI_SECTOR_BYTES & 0xFFU));
    dp8466_wr(board, DP8466_REG_SEC_SIZE_HI, (uint8_t)(MERLIN_ESDI_SECTOR_BYTES >> 8));
    dp8466_wr(board, DP8466_REG_CYL_HI, 0U);
    dp8466_wr(board, DP8466_REG_CYL_LO, 0U);
    dp8466_wr(board, DP8466_REG_HEAD, 0U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_READ_SECTORS);

    assert((dp8466_rd(board, DP8466_REG_STATUS) & DP8466_STAT_ERROR) == 0U);
    assert(io_rd(board, MERLIN_ESDI_DMA_COUNTER_PMA) == 0x10C0U);

    /* Verify controller IRQ <12> is raised and cleared by ESDI_CTRL_CLR_DP8466_IRQ_L=0 */
    merlin_refresh_irq_cache(board);
    assert((io_rd(board, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 12)) != 0U);
    io_wr(board, MERLIN_ESDI_CTRL_PMA, ESDI_CTRL_IDLE & ~ESDI_CTRL_CLR_DP8466_IRQ_L);
    io_wr(board, MERLIN_ESDI_CTRL_PMA, ESDI_CTRL_IDLE);
    merlin_refresh_irq_cache(board);
    assert((io_rd(board, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 12)) == 0U);

    /* Verify wrapped sector bytes in IO0 SRAM */
    for (uint32_t w = 0U; w < ESDI_SECTOR_WORDS; w++) {
        uint32_t sram_idx = (w < 128U) ? (0x1F80U + w) : (0x1000U + (w - 128U));
        uint32_t got = mem->io_sram[sram_idx].q.pointer;
        uint32_t exp = 0U;
        for (uint32_t b = 0U; b < 4U; b++) {
            uint8_t eb = (uint8_t)(((w * 4U + b) * 3U + 0x11U) & 0xFFU);
            exp |= ((uint32_t)eb) << (b * 8U);
        }
        assert(got == exp);
    }

    /* 2. Write a custom pattern to Drive 1 (RW) sector 1, then Format track on sector 2 */
    for (uint32_t w = 0U; w < ESDI_SECTOR_WORDS; w++) {
        mem->io_sram[0x2000U + w] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                                    UINT32_C(0xA5000000) | w);
    }
    io_wr(board, MERLIN_ESDI_CTRL_PMA, ESDI_CTRL_IDLE | ESDI_CTRL_DMA_TRANSMIT);
    io_wr(board, MERLIN_ESDI_START_WRAP_PMA, (3U << 3) | 2U);
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2000U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 1U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_WRITE_SECTORS);
    assert((dp8466_rd(board, DP8466_REG_STATUS) & DP8466_STAT_ERROR) == 0U);

    /* Format Track (0xAC) on cyl 1 head 0 succeeds on RW drive */
    esdi_send_cmd(board, sel1, (uint16_t)((0x0U << 12) | 1U)); /* Seek cyl 1 */
    dp8466_wr(board, DP8466_REG_CYL_LO, 1U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_FORMAT_TRACK);
    assert((dp8466_rd(board, DP8466_REG_STATUS) & DP8466_STAT_ERROR) == 0U);

    /* 3. Write to Drive 2 (RO) must fail with DP8466_STAT_ERROR */
    uint8_t sel2 = twiddle3(2U);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel2 << ESDI_IFACE_DRIVE_SHIFT));
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2000U);
    dp8466_wr(board, DP8466_REG_CYL_LO, 0U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_WRITE_SECTORS);
    assert((dp8466_rd(board, DP8466_REG_STATUS) & DP8466_STAT_ERROR) != 0U);

    /* 4. Write to Drive 3 (Overlay) sector 0 -> persists in ovl_path without altering ro_path */
    uint8_t sel3 = twiddle3(3U);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel3 << ESDI_IFACE_DRIVE_SHIFT));
    for (uint32_t w = 0U; w < ESDI_SECTOR_WORDS; w++) {
        mem->io_sram[0x2000U + w] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                                    UINT32_C(0x5EED0000) | w);
    }
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2000U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_WRITE_SECTORS);
    assert((dp8466_rd(board, DP8466_REG_STATUS) & DP8466_STAT_ERROR) == 0U);

    /* Detach & re-attach to verify persistence */
    merlin_esdi_detach_disk(board, 0U, 1U);
    merlin_esdi_detach_disk(board, 0U, 2U);
    merlin_esdi_detach_disk(board, 0U, 3U);

    assert(merlin_esdi_attach_disk(board, 0U, 0U, 1U, rw_path, true) == IVORY_OK);
    assert(merlin_esdi_attach_disk(board, 0U, 0U, 2U, ro_path, true) == IVORY_OK);
    assert(merlin_esdi_attach_disk_overlay(board, 0U, 0U, 3U, ro_path, ovl_path) == IVORY_OK);

    /* Read back RW drive 1 sector 1 */
    io_wr(board, MERLIN_ESDI_CTRL_PMA, ESDI_CTRL_IDLE);
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel1 << ESDI_IFACE_DRIVE_SHIFT));
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2400U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 1U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_READ_SECTORS);
    assert(mem->io_sram[0x2400U].q.pointer == UINT32_C(0xA5000000));
    assert(mem->io_sram[0x2400U + 319U].q.pointer == UINT32_C(0xA500013F));

    /* Base ro_path sector 0 is untouched */
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel2 << ESDI_IFACE_DRIVE_SHIFT));
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2800U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_READ_SECTORS);
    assert((mem->io_sram[0x2800U].q.pointer & 0xFFU) == 0x11U);

    /* Overlay drive 3 sector 0 persisted across detach/re-attach */
    io_wr(board, MERLIN_ESDI_IFACE_PMA,
          ESDI_IFACE_CABLE_INT | ESDI_IFACE_INTERNAL_XFER | ((uint32_t)sel3 << ESDI_IFACE_DRIVE_SHIFT));
    io_wr(board, MERLIN_ESDI_DMA_COUNTER_PMA, 0x2C00U);
    dp8466_wr(board, DP8466_REG_SECTOR_CNT, 0U);
    dp8466_wr(board, DP8466_REG_NSO, 1U);
    dp8466_wr(board, DP8466_REG_COMMAND, DP8466_CMD_READ_SECTORS);
    assert(mem->io_sram[0x2C00U].q.pointer == UINT32_C(0x5EED0000));
    assert(mem->io_sram[0x2C00U + 319U].q.pointer == UINT32_C(0x5EED013F));

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_esdi_dp8466_dma_ring_and_persistence\n");
}

static void test_block_overlay_tombstone_reuse(void) {
    MerlinBlockOverlay ovl;
    memset(&ovl, 0, sizeof(ovl));
    ovl.block_size = 16U;
    ovl.enabled = true;

    uint8_t blk_a[16];
    uint8_t blk_b[16];
    uint8_t blk_c[16];
    memset(blk_a, 0xAA, sizeof(blk_a));
    memset(blk_b, 0xBB, sizeof(blk_b));
    memset(blk_c, 0xCC, sizeof(blk_c));

    /* Find two distinct LBAs whose initial hash slots collide (cap == 64). */
    const uint64_t lba_a = 1U;
    uint32_t target_slot = (uint32_t)(((lba_a * UINT64_C(11400714819323198485)) ^
                                       ((lba_a * UINT64_C(11400714819323198485)) >> 32)) & 63U);
    uint64_t lba_b = 2U;
    for (; lba_b < 100000U; lba_b++) {
        uint64_t h = lba_b * UINT64_C(11400714819323198485);
        h ^= (h >> 32);
        if ((uint32_t)(h & 63U) == target_slot) {
            break;
        }
    }
    uint64_t lba_c = lba_b + 1U;
    for (; lba_c < 200000U; lba_c++) {
        uint64_t h = lba_c * UINT64_C(11400714819323198485);
        h ^= (h >> 32);
        if ((uint32_t)(h & 63U) == target_slot) {
            break;
        }
    }

    assert(merlin_overlay_put_mem(&ovl, lba_a, blk_a, 16U));
    assert(merlin_overlay_put_mem(&ovl, lba_b, blk_b, 16U));
    assert(ovl.cap == MERLIN_OVERLAY_INIT_CAP);
    assert(ovl.count == 2U);

    /* Convert slot of lba_a into a tombstone (state=2), leaving lba_b behind it. */
    MerlinOverlayEntry *ea = merlin_overlay_find(&ovl, lba_a);
    assert(ea != NULL);
    free(ea->data);
    ea->data = NULL;
    ea->state = 2U;
    ovl.count--;
    assert(ovl.count == 1U);

    /* Updating lba_b (after tombstone) must update in place without duplicating. */
    uint8_t blk_b2[16];
    memset(blk_b2, 0x77, sizeof(blk_b2));
    assert(merlin_overlay_put_mem(&ovl, lba_b, blk_b2, 16U));
    assert(ovl.count == 1U);
    assert(ovl.table[target_slot].state == 2U);
    MerlinOverlayEntry *eb = merlin_overlay_find(&ovl, lba_b);
    assert(eb != NULL && memcmp(eb->data, blk_b2, 16U) == 0);

    /* Inserting new colliding lba_c must reuse the tombstone slot at target_slot. */
    assert(merlin_overlay_put_mem(&ovl, lba_c, blk_c, 16U));
    assert(ovl.count == 2U);
    assert(ovl.table[target_slot].state == 1U && ovl.table[target_slot].lba == lba_c);
    assert(memcmp(ovl.table[target_slot].data, blk_c, 16U) == 0);

    /* Export must contain exactly 2 unique entries (lba_b and lba_c). */
    ScsiOverlayBlock *blocks = NULL;
    uint32_t count = 0U;
    assert(merlin_overlay_export(&ovl, &blocks, &count) == IVORY_OK);
    assert(count == 2U);
    assert(blocks[0].lba != blocks[1].lba);
    for (uint32_t i = 0U; i < count; i++) {
        free(blocks[i].data);
    }
    free(blocks);

    merlin_overlay_free(&ovl);
    printf("PASS: test_block_overlay_tombstone_reuse\n");
}

static void test_esdi_preset_request_config(const char *tmp_dir) {
    char xt_path[320];
    snprintf(xt_path, sizeof(xt_path), "%s/ivory-esdi-xt8760e-%u.img", tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(xt_path);

    const IvoryDrivePreset *xt = ivory_drive_preset_by_id("xt8760e");
    assert(xt != NULL);
    uint64_t disk_bytes = xt->total_pages * IVORY_DRIVE_SECTOR_BYTES;
    FILE *fp = fopen(xt_path, "wb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, disk_bytes - 1U, SEEK_SET) == 0 && fputc(0, fp) != EOF);
    assert(fclose(fp) == 0);

    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    merlin_init(board, true);
    assert(merlin_esdi_attach_disk(board, 0U, 0U, 1U, xt_path, true) == IVORY_OK);

    uint8_t sel = twiddle3(1U);
    esdi_send_cmd(board, sel, (uint16_t)((0x3U << 12) | (0U << 8)));
    uint16_t cfg0 = esdi_recv_status(board, sel);
    esdi_send_cmd(board, sel, (uint16_t)((0x3U << 12) | (1U << 8)));
    uint16_t cyl = esdi_recv_status(board, sel);
    esdi_send_cmd(board, sel, (uint16_t)((0x3U << 12) | (3U << 8)));
    uint16_t heads = esdi_recv_status(board, sel);
    esdi_send_cmd(board, sel, (uint16_t)((0x3U << 12) | (4U << 8)));
    uint16_t unfmt_bpt = esdi_recv_status(board, sel);

    assert(cfg0 == UINT16_C(0x4040));
    assert(cyl == 1632U);
    assert((heads & 0xFFU) == 15U);
    assert(unfmt_bpt == 31096U); /* 23 sectors/track * 1352 unformatted B/sec */

    merlin_destroy(board);
    free(board);
    (void)emu_unlink_file(xt_path);
    printf("PASS: test_esdi_preset_request_config\n");
}

int main(void) {
    char tmp[200];
    assert(emu_temp_dir(tmp, sizeof(tmp)));
    size_t len = strlen(tmp);
    while (len > 1U && (tmp[len - 1U] == '/' || tmp[len - 1U] == '\\')) {
        tmp[--len] = '\0';
    }
    char ro_path[256], rw_path[256], ovl_path[256];
    snprintf(ro_path, sizeof(ro_path), "%s/ivory-esdi-ro-%u.img", tmp, (unsigned)emu_pid());
    snprintf(rw_path, sizeof(rw_path), "%s/ivory-esdi-rw-%u.img", tmp, (unsigned)emu_pid());
    snprintf(ovl_path, sizeof(ovl_path), "%s/ivory-esdi-%u.ovl", tmp, (unsigned)emu_pid());
    emu_unlink_file(ro_path);
    emu_unlink_file(rw_path);
    emu_unlink_file(ovl_path);

    create_test_disk(ro_path, 2048U);
    create_test_disk(rw_path, 2048U);

    test_serial_handshake_and_eco_twiddle(rw_path);
    test_dp8466_dma_ring_and_persistence(ro_path, rw_path, ovl_path);
    test_block_overlay_tombstone_reuse();
    test_esdi_preset_request_config(tmp);

    emu_unlink_file(ro_path);
    emu_unlink_file(rw_path);
    emu_unlink_file(ovl_path);

    printf("ALL ESDI DP8466 TESTS PASSED\n");
    return 0;
}
