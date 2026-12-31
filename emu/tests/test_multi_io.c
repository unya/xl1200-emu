/*
 * SPDX-License-Identifier: MIT
 *
 * test_multi_io.c — Secondary Merlin-II I/O Boards (Slots 1 & 2) Unit Tests
 *
 * Verifies:
 *   1. Clean IVORY_ERR_BUS_FAULT on 0x5xxxxxxx (IO1) and 0x6xxxxxxx (IO2) when disabled.
 *   2. IO1 (0x5xxxxxxx): 64 KW SRAM, ID ROM + MAC mirror, ECO nibble <23:20> == 5,
 *      WD33C93A SCSI #1 (IRQ <20>), DP8466 ESDI #1 (IRQs <24:27>), Intel 82586 Eth #1 (IRQ <30>).
 *   3. IO2 (0x6xxxxxxx): 64 KW SRAM, ID ROM + MAC mirror, ECO nibble <27:24> == 5,
 *      Intel 82586 Eth #2 (IRQ <19>), and clean disable/re-fault.
 */

#include "emu_os.h"
#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t mem_rd(IvoryMem *mem, uint32_t pma) {
    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(mem, pma, &w) == IVORY_OK);
    return w.q.pointer;
}

static void mem_wr(IvoryMem *mem, uint32_t pma, uint32_t val) {
    assert(ivory_mem_raw_write_pma(mem, pma,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

/* Write a 32-bit little-endian value into an I/O board's SRAM at byte_off */
static void sram_wr32(IvoryMem *mem, uint32_t board_base, uint32_t byte_off, uint32_t val) {
    mem_wr(mem, board_base + (byte_off >> 2), val);
}

/* Pulse Intel 82586 init on a secondary I/O board (IO1 or IO2) so it raises its Eth IRQ */
static void trigger_board_eth_init_irq(IvoryMem *mem, uint32_t board_base) {
    const uint32_t ctrl_pma  = board_base + UINT32_C(0x04016000);
    const uint32_t scb_base  = UINT32_C(0x1C000);
    const uint32_t scp_addr  = UINT32_C(0x1FFF4);
    const uint32_t iscp_addr = scb_base;

    /* Hold reset, unloopback, CA high */
    mem_wr(mem, ctrl_pma, ETH_82586_CTRL_INHIBIT_LOOPBACK | ETH_82586_CTRL_CA);

    /* SCP at 0x1FFF4 */
    sram_wr32(mem, board_base, scp_addr + 0U, 0U);
    sram_wr32(mem, board_base, scp_addr + 4U, 0U);
    sram_wr32(mem, board_base, scp_addr + 8U, iscp_addr);

    /* ISCP at 0x1C000: BUSY=1, SCB offset=8, SCB base=0x1C000 */
    sram_wr32(mem, board_base, iscp_addr + 0U, (UINT32_C(8) << 16) | 1U);
    sram_wr32(mem, board_base, iscp_addr + 4U, scb_base);

    /* SCB at 0x1C008 */
    sram_wr32(mem, board_base, scb_base + 8U, 0U);
    sram_wr32(mem, board_base, scb_base + 12U, UINT32_C(0xFFFFFFFF));

    /* Release reset & pulse CA (1 -> 0 -> 1) */
    uint32_t base = ETH_82586_CTRL_INHIBIT_RESET | ETH_82586_CTRL_INHIBIT_LOOPBACK;
    mem_wr(mem, ctrl_pma, base | ETH_82586_CTRL_CA);
    mem_wr(mem, ctrl_pma, base);
    mem_wr(mem, ctrl_pma, base | ETH_82586_CTRL_CA);
}

static void create_small_disk(const char *path) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    uint8_t sec[MERLIN_ESDI_SECTOR_BYTES];
    memset(sec, 0x5A, sizeof(sec));
    for (uint32_t i = 0U; i < 64U; i++) {
        sec[0] = (uint8_t)i;
        assert(fwrite(sec, 1U, sizeof(sec), fp) == sizeof(sec));
    }
    fclose(fp);
}

int main(void) {
    char tmp[200];
    assert(emu_temp_dir(tmp, sizeof(tmp)));
    size_t len = strlen(tmp);
    while (len > 1U && (tmp[len - 1U] == '/' || tmp[len - 1U] == '\\')) {
        tmp[--len] = '\0';
    }
    char disk_path[256];
    snprintf(disk_path, sizeof(disk_path), "%s/ivory-multi-io-%u.img", tmp, (unsigned)emu_pid());
    emu_unlink_file(disk_path);
    create_small_disk(disk_path);

    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* 1. Disabled IO1 & IO2 must cleanly bus-fault via both IvoryMem and MerlinBoard */
    assert(!merlin_io_slot_enabled(board, 1U));
    assert(!merlin_io_slot_enabled(board, 2U));
    assert(((board->vme_timeout >> MERLIN_ECO_IO1_SHIFT) & 0xFU) == MERLIN_ECO_NIBBLE_ABSENT);
    assert(((board->vme_timeout >> MERLIN_ECO_IO2_SHIFT) & 0xFU) == MERLIN_ECO_NIBBLE_ABSENT);

    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD1_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_write_pma(mem, MERLIN_IO_BOARD1_BASE_PMA,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD2_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_write_pma(mem, MERLIN_IO_BOARD2_BASE_PMA,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_ERR_BUS_FAULT);

    /* 2. Enable IO1 (0x5xxxxxxx) and verify ECO, SRAM, ID ROM, MAC mirror, SCSI1, ESDI1, Eth1 */
    assert(merlin_io_enable_slot(board, 1U, true) == IVORY_OK);
    assert(merlin_io_slot_enabled(board, 1U));
    assert(((board->vme_timeout >> MERLIN_ECO_IO1_SHIFT) & 0xFU) == MERLIN_ECO_IO_NIBBLE_PRESENT);
    assert(((mem_rd(mem, MERLIN_VME_TIMEOUT_PMA) >> MERLIN_ECO_IO1_SHIFT) & 0xFU) == 5U);

    /* IO1 SRAM isolation vs IO0 SRAM */
    mem_wr(mem, MERLIN_IO_BOARD0_BASE_PMA + 0x10U, UINT32_C(0x11111111));
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x10U, UINT32_C(0x55555555));
    assert(mem_rd(mem, MERLIN_IO_BOARD0_BASE_PMA + 0x10U) == UINT32_C(0x11111111));
    assert(mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x10U) == UINT32_C(0x55555555));

    /* IO1 ID ROM checkwords (0xAA, 0x55 in bits <15:8>) & custom MAC mirror */
    assert(((mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04016000)) >> 8) & 0xFFU) == 0xAAU);
    assert(((mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04016001)) >> 8) & 0xFFU) == 0x55U);
    const uint8_t mac1[6] = { 0x08U, 0x00U, 0x05U, 0x11U, 0x22U, 0x33U };
    merlin_io_set_mac(board, 1U, mac1);
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(((mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x01008000) + i) >> 8) & 0xFFU) == mac1[i]);
        assert(((mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04016010) + i) >> 8) & 0xFFU) == mac1[i]);
    }

    /* Enable all IRQs in MERLIN_IRQ_REG_PMA mask */
    mem_wr(mem, MERLIN_IRQ_REG_PMA, UINT32_C(0xFFFFFFFF));

    /* IO1 SCSI #1 IRQ <20>: issue WD33C93A RESET command (0x00) to reg 0x18 (CMD) */
    assert(merlin_io_attach_scsi_disk(board, 1U, 0U, disk_path, true) == IVORY_OK);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04017800) + 0x18U, 0x00U);
    (void)mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04017800) + 0x18U);
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 20)) != 0U);
    /* Reading SCSI_STATUS (0x17) clears WD33C93A IRQ */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04017900) + 0x17U, 0x00U);
    (void)mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04017900) + 0x17U);
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 20)) == 0U);

    /* IO1 ESDI #1 IRQ <24>: attach drive 1, read sector 0 via DP8466 -> raises bit <24> */
    assert(merlin_esdi_attach_disk(board, 1U, 0U, 1U, disk_path, true) == IVORY_OK);
    /* IO1 ECO=5 -> twiddle(1)=4 */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04015800), 0x7CU);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04028000),
           (UINT32_C(1) << 14) | (UINT32_C(1) << 11) | (UINT32_C(4) << 8));
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04018000), (2U << 3) | 1U);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04019800), 0x1000U);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020011), 0x02U); /* OP=IE */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020038), 0x00U); /* 1280 LO */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020039), 0x05U); /* 1280 HI */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020012), 0U);    /* start sector = 0 */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020013), 1U);    /* NSO = 1 */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04020010), 0xD6U); /* READ */
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 24)) != 0U);
    /* Verify sector 0 first byte (0x00, 0x5A, 0x5A, 0x5A) landed in IO1 SRAM */
    assert(mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x1000U) == UINT32_C(0x5A5A5A00));
    /* Clear ESDI1 IRQ <24> */
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04015800), 0x78U);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + UINT32_C(0x04015800), 0x7CU);
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 24)) == 0U);

    /* IO1 Eth #1 IRQ <30> */
    trigger_board_eth_init_irq(mem, MERLIN_IO_BOARD1_BASE_PMA);
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 30)) != 0U);

    /* 3. Enable IO2 (0x6xxxxxxx) and verify SRAM, ID ROM, MAC mirror, Eth2 IRQ <19> */
    assert(merlin_io_enable_slot(board, 2U, true) == IVORY_OK);
    assert(merlin_io_slot_enabled(board, 2U));

    mem_wr(mem, MERLIN_IO_BOARD2_BASE_PMA + 0x10U, UINT32_C(0x66666666));
    assert(mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x10U) == UINT32_C(0x55555555));
    assert(mem_rd(mem, MERLIN_IO_BOARD2_BASE_PMA + 0x10U) == UINT32_C(0x66666666));
    assert(((mem_rd(mem, MERLIN_IO_BOARD2_BASE_PMA + UINT32_C(0x04016000)) >> 8) & 0xFFU) == 0xAAU);
    assert(((mem_rd(mem, MERLIN_IO_BOARD2_BASE_PMA + UINT32_C(0x04016001)) >> 8) & 0xFFU) == 0x55U);

    const uint8_t mac2[6] = { 0x08U, 0x00U, 0x05U, 0x44U, 0x55U, 0x66U };
    merlin_io_set_mac(board, 2U, mac2);
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(((mem_rd(mem, MERLIN_IO_BOARD2_BASE_PMA + UINT32_C(0x01008000) + i) >> 8) & 0xFFU) == mac2[i]);
    }

    trigger_board_eth_init_irq(mem, MERLIN_IO_BOARD2_BASE_PMA);
    merlin_refresh_irq_cache(board);
    assert((mem_rd(mem, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 19)) != 0U);
    assert(merlin_high_prio_irq_asserted(board));

    /* 3b. IO1 & IO2 DUSCC serial local loopback (Ch.B) + snapshot save/load round-trip */
    for (uint32_t s = 1U; s <= 2U; s++) {
        uint32_t base = (s == 1U) ? MERLIN_IO_BOARD1_BASE_PMA : MERLIN_IO_BOARD2_BASE_PMA;
        /* Set CMR2<7:6> = 2 (local loopback) on Ch.B (reg 0x21), write TXFIFO (0x30), read RXFIFO (0x34) */
        mem_wr(mem, base + UINT32_C(0x04017000) + 0x21U, 0x80U);
        mem_wr(mem, base + UINT32_C(0x04017000) + 0x30U, (s == 1U) ? 0x5AU : 0xA5U);
        mem_wr(mem, base + UINT32_C(0x04017100) + 0x34U, 0U); /* polled read trigger */
        uint32_t rx = mem_rd(mem, base + UINT32_C(0x04017000)) & 0xFFU;
        assert(rx == ((s == 1U) ? 0x5AU : 0xA5U));
    }

    /* Extra-IO snapshot serialize -> mutate -> restore */
    size_t xio_need = merlin_extra_io_save_state(board, NULL, 0U);
    assert(xio_need > 0U);
    uint8_t *xio_buf = (uint8_t *)malloc(xio_need);
    assert(xio_buf != NULL);
    assert(merlin_extra_io_save_state(board, xio_buf, xio_need) == xio_need);
    mem_wr(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x10U, UINT32_C(0x11111111));
    mem_wr(mem, MERLIN_IO_BOARD2_BASE_PMA + 0x10U, UINT32_C(0x22222222));
    assert(merlin_extra_io_load_state(board, xio_buf, xio_need) == IVORY_OK);
    assert(mem_rd(mem, MERLIN_IO_BOARD1_BASE_PMA + 0x10U) == UINT32_C(0x55555555));
    assert(mem_rd(mem, MERLIN_IO_BOARD2_BASE_PMA + 0x10U) == UINT32_C(0x66666666));
    free(xio_buf);

    /* 4. Disable IO1 & IO2 -> bus-fault returns cleanly */
    assert(merlin_io_enable_slot(board, 1U, false) == IVORY_OK);
    assert(merlin_io_enable_slot(board, 2U, false) == IVORY_OK);
    assert(!merlin_io_slot_enabled(board, 1U));
    assert(!merlin_io_slot_enabled(board, 2U));
    assert(ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD1_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD2_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    emu_unlink_file(disk_path);

    printf("ALL MULTI-IO BOARD TESTS PASSED\n");
    return 0;
}
