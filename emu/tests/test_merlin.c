/*
 * test_merlin.c — Unit tests for merlin.c, nvram_mk48t02.c, and scsi_wd33c93.c
 *
 * Clean-room tests verifying MK48T02 NVRAM/TOD BCD latching, Merlin-II IRQ
 * enable/pending aggregation, 82C54 timer ticks, WD33C93A SCSI registers and
 * streaming 1,280-byte sector I/O, VIC068/VME routing, and Board 1 bus faults.
 */

#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Local console_hw stubs (weak under GCC so full-workspace `make test`
 * linking console_hw.c resolves to the real implementation without symbol clash).
 */
#if defined(__GNUC__)
#define MERLIN_TEST_WEAK __attribute__((weak))
#else
#define MERLIN_TEST_WEAK
#endif

MERLIN_TEST_WEAK void console_hw_init(Xl1200Console *con, bool headless) {
    memset(con, 0, sizeof(*con));
    con->width = XL1200_CONSOLE_WIDTH;
    con->height = XL1200_CONSOLE_HEIGHT;
    con->words_per_line = XL1200_CONSOLE_WORDS_PER_LINE;
    con->headless = headless;
}

MERLIN_TEST_WEAK void console_hw_reset(Xl1200Console *con) {
    con->video_ctrl = 0U;
    con->video_vpos = 0U;
    memset(con->video_8158_regs, 0, sizeof(con->video_8158_regs));
    con->video_8158_ctrl = 0U;
    con->video_8158_idx = 0U;
    con->serial_ctrl = 0U;
    con->irq_pending = false;
}

MERLIN_TEST_WEAK uint32_t console_hw_read(Xl1200Console *con, uint32_t pma) {
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        return con->video_ctrl;
    }
    if (pma == MERLIN_VIDEO_VPOS_PMA) {
        con->video_vpos = (con->video_vpos + 1U) & 0x3FFU;
        return con->video_vpos;
    }
    if (pma == MERLIN_VIDEO_8158_CTRL_PMA) {
        return con->video_8158_ctrl;
    }
    if (pma == MERLIN_VIDEO_8158_DATA_PMA) {
        return con->video_8158_regs[con->video_8158_idx & 0x0FU];
    }
    if (pma == MERLIN_SERIAL_CTRL_PMA) {
        return con->serial_ctrl;
    }
    return con->duscc_poll_val & 0xFFU;
}

MERLIN_TEST_WEAK void console_hw_write(Xl1200Console *con, uint32_t pma, uint32_t value) {
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        con->video_ctrl = value;
    } else if (pma == MERLIN_VIDEO_8158_CTRL_PMA) {
        con->video_8158_ctrl = (uint8_t)(value & 0xFFU);
        con->video_8158_idx = 0U;
    } else if (pma == MERLIN_VIDEO_8158_DATA_PMA) {
        con->video_8158_regs[con->video_8158_idx & 0x0FU] = (uint8_t)(value & 0xFFU);
        con->video_8158_idx = (uint8_t)((con->video_8158_idx + 1U) & 0x0FU);
    } else if (pma == MERLIN_SERIAL_CTRL_PMA) {
        con->serial_ctrl = value;
    } else if (pma >= MERLIN_DUSCC_WRITE_PMA && pma < (MERLIN_DUSCC_WRITE_PMA + 64U)) {
        con->duscc_regs[pma - MERLIN_DUSCC_WRITE_PMA] = (uint8_t)(value & 0xFFU);
        con->duscc_poll_val = value & 0xFFU;
    }
}

MERLIN_TEST_WEAK void console_hw_service_dma(Xl1200Console *con, IvoryWord *io_sram,
                                             uint32_t io_sram_words) {
    (void)con;
    (void)io_sram;
    (void)io_sram_words;
}

static uint8_t to_bcd_u8(int v) {
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static const char *resolve_build_artifact(const char *name, char *buf, size_t buf_sz) {
    snprintf(buf, buf_sz, "build/%s", name);
    FILE *probe = fopen(buf, "wb");
    if (probe != NULL) {
        fclose(probe);
        remove(buf);
        return buf;
    }
    snprintf(buf, buf_sz, "emu/build/%s", name);
    return buf;
}

static void test_nvram_and_tod(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    /* Verify authentic Merlin NVRAM cookies at +1..+4 (0x55, 0xAA, 1, 16) */
    IvoryWord w = {0};
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 1U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0x55U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 2U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xAAU);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 3U, &w) == IVORY_OK);
    assert(w.q.pointer == 1U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 4U, &w) == IVORY_OK);
    assert(w.q.pointer == 16U);

    /* Verify byte-wide NVRAM read/write masks to <7:0> */
    assert(merlin_io_write(&board, MERLIN_NVRAM_BASE_PMA + 0x10U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1234ABCDU)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 0x10U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xCDU);

    /* TOD WRITE<7> latch protocol: set 1993-07-15 14:25:36 UTC */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_SECONDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(36))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_MINUTES_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(25))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_HOURS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(14))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_DAY_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(5))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_DATE_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(15))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_MONTH_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(7))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_YEAR_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(93))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);

    /* TOD READ<6> latch protocol */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x40U)) == IVORY_OK);
    assert(board.nvram.read_frozen == true);

    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_YEAR_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(93));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_MONTH_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(7));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_DATE_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(15));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_HOURS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(14));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_MINUTES_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(25));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_SECONDS_PMA, &w) == IVORY_OK);
    assert((w.q.pointer & 0x7FU) >= to_bcd_u8(36));

    /* Unfreeze READ<6> */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(board.nvram.read_frozen == false);

    /* Save and load roundtrip */
    char nv_path_buf[128];
    const char *nv_path = resolve_build_artifact("test_nvram.bin", nv_path_buf, sizeof(nv_path_buf));
    assert(nvram_mk48t02_save_file(&board.nvram, nv_path) == IVORY_OK);
    Mk48t02Nvram loaded;
    nvram_mk48t02_init(&loaded, NULL);
    loaded.ram[0x10U] = 0U;
    assert(nvram_mk48t02_load_file(&loaded, nv_path) == IVORY_OK);
    assert(nvram_mk48t02_read(&loaded, 0x10U) == 0xCDU);
    remove(nv_path);

    printf("PASS: test_nvram_and_tod\n");
}

static void test_timers_and_irq_aggregation(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    assert(!merlin_irq_asserted(&board));

    /* Program 82C54 Counter 2 (periodic timer -> timer0 bit 0) for 500 us */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 500U & 0xFFU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (500U >> 8) & 0xFFU)) == IVORY_OK);

    /* Program cascaded Counter 1 (100 us) -> Counter 0 (3) -> timer1&2 bit 1 (300 us total) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    /* Tick 250 us: neither timer has expired yet */
    merlin_tick(&board, NULL, 250U);
    IvoryWord irq_w = {0};
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & 0x3U) == 0U);
    assert(!merlin_irq_asserted(&board));

    /* Tick 100 us (total 350 us): interval timer1&2 (bit 1) fires; masked off initially */
    merlin_tick(&board, NULL, 100U);
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & 0x3U) == 0x2U);
    assert(!merlin_irq_asserted(&board));

    /* Enable bit 0 only -> still not asserted; enable bit 1 -> asserted */
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1U)) == IVORY_OK);
    assert(!merlin_irq_asserted(&board));

    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3U)) == IVORY_OK);
    assert(merlin_irq_asserted(&board));
    assert(merlin_low_prio_irq_asserted(&board));
    assert(!merlin_high_prio_irq_asserted(&board));

    /* Tick 200 us (total 550 us): periodic timer0 (bit 0) also fires -> both HP & LP */
    merlin_tick(&board, NULL, 200U);
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & 0x3U) == 0x3U);
    assert(merlin_high_prio_irq_asserted(&board));
    assert(merlin_low_prio_irq_asserted(&board));

    /* Stopping Counter 2 clears timer0 pending bit -> LP only */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & 0x3U) == 0x2U);
    assert(!merlin_high_prio_irq_asserted(&board));
    assert(merlin_low_prio_irq_asserted(&board));

    /* Clear interval timer via 0x0A00000D */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 0xDU,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(!merlin_irq_asserted(&board));

    /* Console & SCSI IRQ aggregation (bits 16 and 8) */
    board.scsi.irq_pending = true;
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & (1U << 8)) != 0U);
    assert(!merlin_irq_asserted(&board));

    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 8))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));

    board.scsi.irq_pending = false;
    board.console.irq_pending = true;
    assert(!merlin_irq_asserted(&board));
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 16))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));

    printf("PASS: test_timers_and_irq_aggregation\n");
}

static void wd_write_reg(MerlinBoard *board, uint8_t reg, uint8_t val) {
    assert(merlin_io_write(board, MERLIN_SCSI_POLL_WRITE_PMA + reg,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
    IvoryWord ack = {0};
    assert(merlin_io_read(board, MERLIN_SCSI_POLL_WRITE_PMA + reg, &ack) == IVORY_OK);
    assert(ack.q.data_type == DTP_FIXNUM);
}

static uint8_t wd_read_reg(MerlinBoard *board, uint8_t reg) {
    assert(merlin_io_write(board, MERLIN_SCSI_POLL_READ_PMA + reg,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    IvoryWord w = {0};
    assert(merlin_io_read(board, MERLIN_SCSI_POLL_READ_PMA + reg, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return (uint8_t)(w.q.pointer & 0xFFU);
}

static void test_scsi_registers_and_streaming_disk(void) {
    char disk_path_buf[128];
    const char *disk_path = resolve_build_artifact("test_scsi_disk.img",
                                                   disk_path_buf, sizeof(disk_path_buf));
    FILE *fp = fopen(disk_path, "wb");
    assert(fp != NULL);

    /* Create 4 sectors of 1,280 bytes each with recognizable sector patterns */
    uint8_t sec[1280];
    for (uint32_t s = 0U; s < 4U; s++) {
        for (uint32_t i = 0U; i < 1280U; i++) {
            sec[i] = (uint8_t)((s * 37U + i) & 0xFFU);
        }
        assert(fwrite(sec, 1U, sizeof(sec), fp) == sizeof(sec));
    }
    fclose(fp);

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk(&board.scsi, 0U, disk_path, false) == IVORY_OK);

    /* Enable SCSI IRQ bit 8 */
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U << 8)) == IVORY_OK);

    /* Merlin SCSI control & DMA register roundtrip */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB6U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) != 0U);
    assert(wd_read_reg(&board, 0x17U) == 0x00U); /* Reading status clears INT */
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) == 0U);

    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x15U)) == IVORY_OK);
    IvoryWord sw = {0};
    assert(merlin_io_read(&board, MERLIN_SCSI_START_WRAP_PMA, &sw) == IVORY_OK);
    assert(sw.q.pointer == 0x15U);

    /* WD33C93A EAF detection reset */
    wd_write_reg(&board, 0x00U, 0x8FU);
    wd_write_reg(&board, 0x18U, 0x00U);
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) != 0U);
    assert(wd_read_reg(&board, 0x17U) == 0x01U);

    /* Missing target 3 -> Selection Timeout (0x42); must not bump activity_count */
    assert(board.scsi.activity_count == 0U);
    assert(board.scsi.last_was_write == false);
    wd_write_reg(&board, 0x15U, 0x43U);
    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x42U);
    assert(board.scsi.activity_count == 0U);
    assert(board.scsi.last_was_write == false);

    /* Target 0: TEST_UNIT_READY */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x03U, 0x00U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(merlin_irq_asserted(&board));
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(!merlin_irq_asserted(&board));
    assert(board.scsi.activity_count == 1U);
    assert(board.scsi.last_was_write == false);

    /* Target 0: INQUIRY (36 bytes) */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 36U);
    wd_write_reg(&board, 0x03U, 0x12U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 36U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(wd_read_reg(&board, 0x19U) == 0x00U);
    for (int i = 1; i < 8; i++) {
        (void)wd_read_reg(&board, 0x19U);
    }
    char vendor[9] = {0};
    for (int i = 0; i < 8; i++) {
        vendor[i] = (char)wd_read_reg(&board, 0x19U);
    }
    assert(strcmp(vendor, "SYMBOLIC") == 0);

    /* Target 0: READ_CAPACITY -> 4 blocks of 1280 bytes (last LBA = 3) */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 8U);
    wd_write_reg(&board, 0x03U, 0x25U);
    for (uint8_t r = 0x04U; r <= 0x0CU; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    uint32_t last_lba = ((uint32_t)wd_read_reg(&board, 0x19U) << 24) |
                        ((uint32_t)wd_read_reg(&board, 0x19U) << 16) |
                        ((uint32_t)wd_read_reg(&board, 0x19U) << 8)  |
                        (uint32_t)wd_read_reg(&board, 0x19U);
    uint32_t blk_sz = ((uint32_t)wd_read_reg(&board, 0x19U) << 24) |
                      ((uint32_t)wd_read_reg(&board, 0x19U) << 16) |
                      ((uint32_t)wd_read_reg(&board, 0x19U) << 8)  |
                      (uint32_t)wd_read_reg(&board, 0x19U);
    assert(last_lba == 3U);
    assert(blk_sz == 1280U);

    /* Target 0: READ_6 sector 2 (1,280 bytes) */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 2U); /* LBA 2 */
    wd_write_reg(&board, 0x07U, 1U); /* 1 sector */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < 1280U; i++) {
        uint8_t b = wd_read_reg(&board, 0x19U);
        assert(b == (uint8_t)((2U * 37U + i) & 0xFFU));
    }

    /* Target 0: WRITE_10 sector 3, then READ_10 sector 3 to verify persistence */
    for (uint32_t i = 0U; i < 1280U; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)((i ^ 0x5AU) & 0xFFU));
    }
    wd_write_reg(&board, 0x15U, 0x00U); /* Target 0, out/write */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x2AU); /* WRITE_10 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 3U); /* LBA 3 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 1U); /* 1 sector */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.activity_count == 5U);
    assert(board.scsi.last_was_write == true);

    wd_write_reg(&board, 0x15U, 0x40U); /* Target 0, in/read */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(&board, 0x08U, 3U);
    wd_write_reg(&board, 0x0BU, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.activity_count == 6U);
    assert(board.scsi.last_was_write == false);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)((i ^ 0x5AU) & 0xFFU));
    }

    /* Target 0: REZERO_UNIT (0x01) -> GOOD */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x03U, 0x01U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(merlin_irq_asserted(&board));
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(!merlin_irq_asserted(&board));

    /* DMA READ_6 and WRITE_10 via scsi_wd33c93_service_dma into mock Board 0 SRAM */
    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Configure ROM-style start=4, wrap=7 (0x3C) with non-zero dma_counter=0x200 -> 0x4200 */
    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3CU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x200U)) == IVORY_OK);
    /* Enable DMA read (bit 7 DMA_DISABLE=0, bit 6 DMA_TRANSMIT=0 -> 0x37) */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x37U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x40U); /* Target 0, read */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x08U); /* READ_6 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 2U); /* LBA 2 */
    wd_write_reg(&board, 0x07U, 1U); /* 1 sector */
    wd_write_reg(&board, 0x18U, 0x08U);
    /* IRQ must be deferred until scsi_wd33c93_service_dma() completes */
    assert(board.scsi.dma_pending == true);
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) == 0U);
    assert(!merlin_irq_asserted(&board));
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(board.scsi.dma_pending == false);
    assert(merlin_irq_asserted(&board));
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) != 0U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    {
        IvoryWord cnt_w = {0};
        assert(merlin_io_read(&board, MERLIN_SCSI_DMA_COUNTER_PMA, &cnt_w) == IVORY_OK);
        assert(cnt_w.q.pointer == (0x4200U + (1280U / 4U)));
    }
    for (uint32_t widx = 0U; widx < (1280U / 4U); widx++) {
        IvoryWord sw_word = io_sram[0x4200U + widx];
        assert(sw_word.q.data_type == DTP_FIXNUM);
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            uint8_t got = (uint8_t)((sw_word.q.pointer >> (lane * 8U)) & 0xFFU);
            assert(got == (uint8_t)((2U * 37U + i) & 0xFFU));
        }
    }

    /* Switch to Genera-style start=5, wrap=7 (0x3D), dma_counter=0 -> 0x5000 for DMA WRITE_10 */
    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3DU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    for (uint32_t widx = 0U; widx < (1280U / 4U); widx++) {
        uint32_t packed = 0U;
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            packed |= ((uint32_t)((i ^ 0xA5U) & 0xFFU)) << (lane * 8U);
        }
        io_sram[0x5000U + widx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, packed);
    }
    /* Enable DMA transmit (bit 7 DMA_DISABLE=0, bit 6 DMA_TRANSMIT=1 -> 0x77) */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x77U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x00U); /* Target 0, write */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x2AU); /* WRITE_10 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 1U); /* LBA 1 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 1U); /* 1 sector */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(board.scsi.dma_pending == true);
    assert(!merlin_irq_asserted(&board));
    assert(board.scsi.activity_count == 8U);
    assert(board.scsi.last_was_write == false);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(board.scsi.dma_pending == false);
    assert(merlin_irq_asserted(&board));
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.activity_count == 9U);
    assert(board.scsi.last_was_write == true);

    memset(&io_sram[0x5000U], 0, (1280U / 4U) * sizeof(IvoryWord));
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x37U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x40U); /* Target 0, read */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(&board, 0x08U, 1U);
    wd_write_reg(&board, 0x0BU, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    /* Disable DMA (0xB7) as ROM does, then verify follow-up 0x85 DISCONNECT IRQ */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    assert(board.scsi.pending_disconnect == true);
    assert(!merlin_irq_asserted(&board));
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(board.scsi.pending_disconnect == false);
    assert(merlin_irq_asserted(&board));
    assert((wd_read_reg(&board, 0x1FU) & 0x80U) != 0U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    assert(!merlin_irq_asserted(&board));
    for (uint32_t widx = 0U; widx < (1280U / 4U); widx++) {
        IvoryWord sw_word = io_sram[0x5000U + widx];
        assert(sw_word.q.data_type == DTP_FIXNUM);
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            uint8_t got = (uint8_t)((sw_word.q.pointer >> (lane * 8U)) & 0xFFU);
            assert(got == (uint8_t)((i ^ 0xA5U) & 0xFFU));
        }
    }

    /* Target 4: CD-ROM (2048-byte sectors, INQUIRY 0x05/0x80, MODE_SENSE_6, READ_CAPACITY, READ_10 DMA) */
    char cd_path_buf[128];
    const char *cd_path = resolve_build_artifact("test_scsi_cdrom.iso",
                                                 cd_path_buf, sizeof(cd_path_buf));
    FILE *cdfp = fopen(cd_path, "wb");
    assert(cdfp != NULL);
    uint8_t cd_sec[2048];
    for (uint32_t s = 0U; s < 3U; s++) {
        for (uint32_t i = 0U; i < 2048U; i++) {
            cd_sec[i] = (uint8_t)((s * 73U + i) & 0xFFU);
        }
        assert(fwrite(cd_sec, 1U, sizeof(cd_sec), cdfp) == sizeof(cd_sec));
    }
    fclose(cdfp);

    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cd_path) == IVORY_OK);
    assert(board.scsi.targets[4].is_cdrom == true);
    assert(board.scsi.targets[4].read_only == true);
    assert(board.scsi.targets[4].block_size == 2048U);

    /* CD-ROM INQUIRY via PIO -> type 0x05, RMB 0x80 */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x44U); /* Target 4, read */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 36U);
    wd_write_reg(&board, 0x03U, 0x12U); /* INQUIRY */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 36U);
    wd_write_reg(&board, 0x18U, 0x09U); /* SELECT_NO_ATN_AND_XFER */
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(wd_read_reg(&board, 0x19U) == 0x05U);
    assert(wd_read_reg(&board, 0x19U) == 0x80U);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);

    /* CD-ROM MODE_SENSE_6 (0x1A, 12 bytes) -> WP=0x80, block_size=2048 (0x000800) */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x1AU);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x09U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    uint8_t mode_resp[12];
    for (int i = 0; i < 12; i++) {
        mode_resp[i] = wd_read_reg(&board, 0x19U);
    }
    assert(mode_resp[0] == 0x0BU);
    assert(mode_resp[2] == 0x80U);
    assert(mode_resp[3] == 0x08U);
    assert(mode_resp[7] == 3U); /* 3 blocks */
    assert(mode_resp[9] == 0x00U && mode_resp[10] == 0x08U && mode_resp[11] == 0x00U); /* 2048 */
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);

    /* CD-ROM READ_CAPACITY -> last_lba=2, blk_sz=2048 */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 8U);
    wd_write_reg(&board, 0x03U, 0x25U);
    for (uint8_t r = 0x04U; r <= 0x0CU; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x09U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    uint32_t cd_last_lba = ((uint32_t)wd_read_reg(&board, 0x19U) << 24) |
                           ((uint32_t)wd_read_reg(&board, 0x19U) << 16) |
                           ((uint32_t)wd_read_reg(&board, 0x19U) << 8)  |
                           (uint32_t)wd_read_reg(&board, 0x19U);
    uint32_t cd_blk_sz = ((uint32_t)wd_read_reg(&board, 0x19U) << 24) |
                         ((uint32_t)wd_read_reg(&board, 0x19U) << 16) |
                         ((uint32_t)wd_read_reg(&board, 0x19U) << 8)  |
                         (uint32_t)wd_read_reg(&board, 0x19U);
    assert(cd_last_lba == 2U);
    assert(cd_blk_sz == 2048U);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);

    /* CD-ROM READ_10 DMA (sector 1, 2048B) -> io_sram[0x4200..] + 0x16 -> 0x85 */
    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3CU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x200U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x37U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (2048U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 2048U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 1U); /* LBA 1 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 1U); /* 1 sector (2048B) */
    wd_write_reg(&board, 0x18U, 0x09U);
    assert(board.scsi.dma_pending == true);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    for (uint32_t widx = 0U; widx < (2048U / 4U); widx++) {
        IvoryWord sw_word = io_sram[0x4200U + widx];
        assert(sw_word.q.data_type == DTP_FIXNUM);
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            uint8_t got = (uint8_t)((sw_word.q.pointer >> (lane * 8U)) & 0xFFU);
            assert(got == (uint8_t)((1U * 73U + i) & 0xFFU));
        }
    }

    assert(board.scsi.activity_count == 14U);
    assert(board.scsi.last_was_write == false);

    /* Verify WRITE_6 sets last_was_write=true, and scsi_wd33c93_reset() clears activity telemetry */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    for (uint32_t i = 0U; i < 1280U; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)(i & 0xFFU));
    }
    wd_write_reg(&board, 0x15U, 0x00U); /* Target 0, write */
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x0AU); /* WRITE_6 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U); /* LBA 0 */
    wd_write_reg(&board, 0x07U, 1U); /* 1 sector */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.activity_count == 15U);
    assert(board.scsi.last_was_write == true);

    scsi_wd33c93_reset(&board.scsi);
    assert(board.scsi.activity_count == 0U);
    assert(board.scsi.last_was_write == false);

    free(io_sram);
    scsi_wd33c93_detach_all(&board.scsi);
    remove(cd_path);
    remove(disk_path);
    printf("PASS: test_scsi_registers_and_streaming_disk\n");
}

static void test_scsi_disk_overlay(void) {
    char base_buf[128];
    char ovl_buf[128];
    const char *base_path = resolve_build_artifact("test_scsi_ovl_base.img",
                                                   base_buf, sizeof(base_buf));
    const char *ovl_path  = resolve_build_artifact("test_scsi_ovl_delta.ovl",
                                                   ovl_buf, sizeof(ovl_buf));
    remove(ovl_path);

    /* Create 4-sector read-only base image */
    FILE *bfp = fopen(base_path, "wb");
    assert(bfp != NULL);
    uint8_t sec[1280];
    for (uint32_t s = 0U; s < 4U; s++) {
        for (uint32_t i = 0U; i < 1280U; i++) {
            sec[i] = (uint8_t)((s * 19U + i) & 0xFFU);
        }
        assert(fwrite(sec, 1U, sizeof(sec), bfp) == sizeof(sec));
    }
    fclose(bfp);

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 0U, base_path, ovl_path) == IVORY_OK);

    /* Verify MODE_SENSE_6 reports writable (WP bit 7 == 0) under overlay */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x1AU); /* MODE_SENSE_6 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    (void)wd_read_reg(&board, 0x19U); /* [0] */
    (void)wd_read_reg(&board, 0x19U); /* [1] */
    assert((wd_read_reg(&board, 0x19U) & 0x80U) == 0x00U); /* [2] WP=0 */
    for (int i = 3; i < 12; i++) {
        (void)wd_read_reg(&board, 0x19U);
    }

    /* Verify clean-install SCSI CDBs: FORMAT_UNIT, MODE_SELECT_6, START_STOP, PREVENT_ALLOW, VERIFY_10 */
    wd_write_reg(&board, 0x15U, 0x00U);
    wd_write_reg(&board, 0x03U, 0x04U); /* FORMAT_UNIT */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x03U, 0x1BU); /* START_STOP_UNIT */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x03U, 0x1EU); /* PREVENT_ALLOW_MEDIUM_REMOVAL */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    for (int i = 0; i < 12; i++) {
        wd_write_reg(&board, 0x19U, 0U);
    }
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x15U); /* MODE_SELECT_6 */
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* VERIFY_10 in-bounds -> GOOD; out-of-bounds -> CHECK_CONDITION */
    wd_write_reg(&board, 0x03U, 0x2FU);
    for (uint8_t r = 0x04U; r <= 0x0CU; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x08U, 2U); /* LBA 2 */
    wd_write_reg(&board, 0x0BU, 2U); /* 2 sectors (2..3) */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x08U, 3U); /* LBA 3 */
    wd_write_reg(&board, 0x0BU, 2U); /* past end (4 sectors) */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);

    /* Write sector 2 via PIO WRITE_AND_VERIFY_10 (0x2E) into persistent overlay */
    for (uint32_t i = 0U; i < 1280U; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)((i ^ 0xCCU) & 0xFFU));
    }
    wd_write_reg(&board, 0x15U, 0x00U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x2EU); /* WRITE_AND_VERIFY_10 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 2U); /* LBA 2 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    scsi_wd33c93_detach_all(&board.scsi);

    /* Verify base image on disk was NEVER modified */
    bfp = fopen(base_path, "rb");
    assert(bfp != NULL);
    assert(fseek(bfp, (long)(2U * 1280U), SEEK_SET) == 0);
    assert(fread(sec, 1U, sizeof(sec), bfp) == sizeof(sec));
    fclose(bfp);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((2U * 19U + i) & 0xFFU));
    }

    /* Re-attach persistent overlay and verify sector 2 persists while sector 1 reads base */
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 0U, base_path, ovl_path) == IVORY_OK);

    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (2560U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 2560U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x28U); /* READ_10 sectors 1..2 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 1U); /* LBA 1 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 2U); /* 2 sectors */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)((1U * 19U + i) & 0xFFU));
    }
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)((i ^ 0xCCU) & 0xFFU));
    }
    scsi_wd33c93_detach_all(&board.scsi);

    /* RAM-only overlay (overlay_path == NULL): writes visible in session, base untouched */
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 0U, base_path, NULL) == IVORY_OK);
    for (uint32_t i = 0U; i < 1280U; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)((i ^ 0x33U) & 0xFFU));
    }
    wd_write_reg(&board, 0x15U, 0x00U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x0AU); /* WRITE_6 sector 0 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);

    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x08U); /* READ_6 sector 0 */
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)((i ^ 0x33U) & 0xFFU));
    }
    scsi_wd33c93_detach_all(&board.scsi);

    remove(ovl_path);
    remove(base_path);
    printf("PASS: test_scsi_disk_overlay\n");
}

static void test_bus_routing_and_faults(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    IvoryWord w = {0};

    /* LEDs & ECO register */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x5U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_LEDS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == 0x5U);

    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0x0FF4FF11));   /* Upgraded XL1200 IO-0 ECO == 4 */
    assert(((w.q.pointer >> 16) & 0xFU) == 4U);    /* IO Board 0 present & upgraded */
    assert(((w.q.pointer >> 20) & 0xFU) == 0xFU);  /* IO Board 1 absent */

    /* Console Video/Audio/Ethernet Ctrl (0x4402C000 <7:0>, clean without ID ROM bits) */
    assert(merlin_io_write(&board, MERLIN_VIDEO_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xA3U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VIDEO_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == 0xA3U);

    /* Primary I/O Board 0 ID ROM (0x44016000..0x4401601F, #o10400260000, bits <15:8>) */
    const uint32_t id_rom_base = UINT32_C(0x44016000);
    /* Writes to read-only ID ROM are ignored */
    assert(merlin_io_write(&board, id_rom_base,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_read(&board, id_rom_base + 0U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0xAAU); /* checkword[0] */
    assert(merlin_io_read(&board, id_rom_base + 1U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0x55U); /* checkword[1] */
    assert(merlin_io_read(&board, id_rom_base + 28U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0xA9U); /* rotated-byte checksum */
    assert(merlin_io_read(&board, id_rom_base + 29U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 28U);   /* n-checksummed-locs */
    assert(merlin_io_read(&board, id_rom_base + 30U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0x00U); /* checkwords-2 low */
    assert(merlin_io_read(&board, id_rom_base + 31U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0xFFU); /* checkwords-2 high */
    /* Verify rotated-byte checksum independently across bytes 0..27 */
    {
        uint32_t sum = 0U;
        for (uint32_t idx = 0U; idx < 28U; idx++) {
            assert(merlin_io_read(&board, id_rom_base + idx, &w) == IVORY_OK);
            uint32_t b = (w.q.pointer >> 8) & 0xFFU;
            uint32_t rot = idx & 7U;
            uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
            sum = (sum + r) & 0xFFU;
        }
        assert(merlin_io_read(&board, id_rom_base + 28U, &w) == IVORY_OK);
        assert(((w.q.pointer >> 8) & 0xFFU) == sum);
    }

    assert(merlin_io_write(&board, MERLIN_VIDEO_8158_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIDEO_8158_DATA_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x38U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIDEO_8158_DATA_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0EU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIDEO_8158_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x29U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VIDEO_8158_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == 0x29U);
    assert(board.console.video_8158_regs[0] == 0x38U);
    assert(board.console.video_8158_regs[1] == 0x0EU);
    assert(merlin_io_read(&board, MERLIN_VIDEO_8158_DATA_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);

    /* VIC068 & VMEbus registers */
    assert(merlin_io_write(&board, MERLIN_VIC068_BASE_PMA + 0x40U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x09U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIC068_BASE_PMA + 0x215U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x5FU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VME_CTL0_BASE_PMA + 0x03U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VME_CTL1_BASE_PMA + 0x07U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x34U)) == IVORY_OK);

    assert(merlin_io_read(&board, MERLIN_VIC068_BASE_PMA + 0x40U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x09U);
    assert(merlin_io_read(&board, MERLIN_VIC068_BASE_PMA + 0x215U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x5FU);
    assert(merlin_io_read(&board, MERLIN_VME_CTL0_BASE_PMA + 0x03U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x12U);
    assert(merlin_io_read(&board, MERLIN_VME_CTL1_BASE_PMA + 0x07U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x34U);

    /* ESDI cable status & DP8466 controller (reenable + self-test) */
    assert(merlin_io_read(&board, MERLIN_ESDI_CABLE_STATUS_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0U);

    assert(merlin_io_write(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x11U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x01U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x00U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x00U);

    assert(merlin_io_write(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x10U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x03U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x00U, &w) == IVORY_OK);
    assert((w.q.pointer & 0x02U) != 0U);

    assert(merlin_io_write(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x11U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x40U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x00U, &w) == IVORY_OK);
    assert((w.q.pointer & 0x42U) == 0x42U);

    assert(merlin_io_write(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x11U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x01U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_ESDI_DP8466_BASE_PMA + 0x00U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x00U);

    /* Populated I/O Board 0 undecoded space (0x47FFFF7F CRT guard) ACKs cleanly */
    assert(merlin_io_read(&board, UINT32_C(0x47FFFF7F), &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0U);
    assert(merlin_io_write(&board, UINT32_C(0x47FFFF7F),
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xDEADBEEFU)) == IVORY_OK);

    /* Unpopulated I/O Board 1 -> IVORY_ERR_BUS_FAULT */
    assert(merlin_io_read(&board, MERLIN_IO_BOARD1_BASE_PMA + 0x4200U, &w) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_write(&board, MERLIN_IO_BOARD1_BASE_PMA + 0x4A00U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_ERR_BUS_FAULT);

    /* Unmapped MMIO -> IVORY_ERR_BUS_FAULT */
    assert(merlin_io_read(&board, UINT32_C(0x60000000), &w) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_write(&board, UINT32_C(0x60000000),
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_ERR_BUS_FAULT);

    printf("PASS: test_bus_routing_and_faults\n");
}

int main(void) {
    test_nvram_and_tod();
    test_timers_and_irq_aggregation();
    test_scsi_registers_and_streaming_disk();
    test_scsi_disk_overlay();
    test_bus_routing_and_faults();
    printf("ALL MERLIN TESTS PASSED\n");
    return 0;
}
