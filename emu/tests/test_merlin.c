/*
 * SPDX-License-Identifier: MIT
 *
 * test_merlin.c — Unit tests for merlin.c, nvram_mk48t02.c, and scsi_wd33c93.c
 *
 * Unit tests verifying MK48T02 NVRAM/TOD BCD latching, Merlin-II IRQ
 * enable/pending aggregation, 82C54 timer ticks, WD33C93A SCSI registers and
 * streaming 1,280-byte sector I/O, VIC068/VME routing, and Board 1 bus faults.
 */

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_drive_presets.h"
#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Local console_hw stubs (weak under ELF/GCC so full-workspace builds linking
 * console_hw.c resolve to the real implementation without symbol clash; strong
 * on PE/COFF _WIN32 where ld.bfd does not satisfy undefined refs with weak defs).
 */
#if defined(__GNUC__) && !defined(_WIN32)
#define MERLIN_TEST_WEAK __attribute__((weak))
#else
#define MERLIN_TEST_WEAK
#endif

static uint32_t g_console_dma_calls = 0U;

MERLIN_TEST_WEAK void console_hw_init(Xl1200Console *con, bool headless) {
    memset(con, 0, sizeof(*con));
    con->width = XL1200_CONSOLE_WIDTH;
    con->height = XL1200_CONSOLE_HEIGHT;
    con->words_per_line = XL1200_CONSOLE_WORDS_PER_LINE;
    con->headless = headless;
    con->dmac_mask = 0x0FU;
}

MERLIN_TEST_WEAK void console_hw_reset(Xl1200Console *con) {
    con->video_ctrl = 0U;
    con->video_vpos = 0U;
    memset(con->video_8158_regs, 0, sizeof(con->video_8158_regs));
    con->video_8158_ctrl = 0U;
    con->video_8158_idx = 0U;
    con->serial_ctrl = 0U;
    con->dmac_mask = 0x0FU;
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
    g_console_dma_calls++;
}

MERLIN_TEST_WEAK void console_hw_tick(Xl1200Console *con, uint64_t delta_us) {
    (void)con;
    (void)delta_us;
}

MERLIN_TEST_WEAK void console_hw_set_serial_callbacks(Xl1200Console *con,
                                                      const Xl1200SerialCallbacks *cb) {
    if (con && cb) {
        con->serial_cb = *cb;
    } else if (con) {
        memset(&con->serial_cb, 0, sizeof(con->serial_cb));
    }
}

MERLIN_TEST_WEAK bool console_hw_get_line_params(const Xl1200Console *con, uint8_t channel,
                                                 Xl1200SerialLineParams *out) {
    (void)con;
    (void)channel;
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    return false;
}

#if !defined(_WIN32)
MERLIN_TEST_WEAK void eth_82586_init(Eth82586 *eth, const uint8_t mac_addr[6]) {
    memset(eth, 0, sizeof(*eth));
    eth->fd = -1;
    if (mac_addr != NULL) {
        memcpy(eth->mac_addr, mac_addr, 6U);
    }
}

MERLIN_TEST_WEAK void eth_82586_reset(Eth82586 *eth) {
    eth->in_reset = true;
    eth->initialized = false;
    eth->irq_pending = false;
    memset(eth->ia_addr, 0, 6U);
}

MERLIN_TEST_WEAK void eth_82586_set_mac(Eth82586 *eth, const uint8_t mac_addr[6]) {
    if (mac_addr != NULL) {
        memcpy(eth->mac_addr, mac_addr, 6U);
    }
}

MERLIN_TEST_WEAK void eth_82586_write_ctrl(Eth82586 *eth, uint32_t ctrl_val,
                                           IvoryWord *io_sram, uint32_t io_sram_words) {
    (void)io_sram;
    (void)io_sram_words;
    eth->ctrl_bits = (uint8_t)(ctrl_val & 0xFFU);
    eth->in_reset = (ctrl_val & ETH_82586_CTRL_INHIBIT_RESET) == 0U;
}

MERLIN_TEST_WEAK void eth_82586_poll_rx(Eth82586 *eth, IvoryWord *io_sram,
                                        uint32_t io_sram_words) {
    (void)eth;
    (void)io_sram;
    (void)io_sram_words;
}

MERLIN_TEST_WEAK bool eth_82586_irq_pending(const Eth82586 *eth) {
    return (eth != NULL) ? eth->irq_pending : false;
}
#endif

static uint8_t to_bcd_u8(int v) {
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static const char *resolve_build_artifact(const char *name, char *buf, size_t buf_sz) {
    char tmp_dir[256];
    if (emu_temp_dir(tmp_dir, sizeof(tmp_dir))) {
        size_t len = strlen(tmp_dir);
        while (len > 1U && (tmp_dir[len - 1U] == '/' || tmp_dir[len - 1U] == '\\')) {
            tmp_dir[--len] = '\0';
        }
        snprintf(buf, buf_sz, "%s/%s", tmp_dir, name);
        return buf;
    }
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

    /* Verify authentic Merlin NVRAM cookies & checksum at +0..+4 (0x55, 0xAA, 1, 16, 0xFF)
     * per sysdef.lisp:2169-2199 */
    IvoryWord w = {0};
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 0U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0x55U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 1U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xAAU);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 2U, &w) == IVORY_OK);
    assert(w.q.pointer == 1U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 3U, &w) == IVORY_OK);
    assert(w.q.pointer == 16U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_BASE_PMA + 4U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xFFU);
    assert(nvram_mk48t02_fep_options_valid(&board.nvram));

    /* Verify FrameThrower Sony CCU NVRAM options & rotated-byte checksum (0xED) */
    nvram_mk48t02_set_fep_color_options(&board.nvram, MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER,
                                        0U, 2U, 1U);
    assert(nvram_mk48t02_fep_options_valid(&board.nvram));
    assert(board.nvram.ram[4] == 0xEDU);
    assert(board.nvram.ram[5] == 2U && board.nvram.ram[6] == 0U &&
           board.nvram.ram[7] == 2U && board.nvram.ram[8] == 1U);
    /* Restore default B&W options */
    nvram_mk48t02_set_fep_color_options(&board.nvram, MERLIN_NVRAM_FEP_COLOR_NONE, 0U, 0U, 0U);
    assert(nvram_mk48t02_fep_options_valid(&board.nvram) && board.nvram.ram[4] == 0xFFU);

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

    /* Verify STOP bit (reg 1 <7>) freezes oscillator and KICK-START (reg 3 <7>) latches */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_SECONDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U | to_bcd_u8(42))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_HOURS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U | to_bcd_u8(11))) == IVORY_OK);
    /* Reading while WRITE=1 returns latched write values */
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_SECONDS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == (0x80U | to_bcd_u8(42)));
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    /* With STOP=1, live read returns frozen values including STOP & START bits */
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_SECONDS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == (0x80U | to_bcd_u8(42)));
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_HOURS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == (0x80U | to_bcd_u8(11)));
    /* Clear STOP & START to resume oscillator */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_SECONDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(42))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_HOURS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, to_bcd_u8(11))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_SECONDS_PMA, &w) == IVORY_OK);
    assert((w.q.pointer & 0x80U) == 0U);
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_HOURS_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == to_bcd_u8(11));

    /* Verify FT bit 6 preservation in 0x7FC (TOD_DAY) and -28y Y2K shift helper */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_DAY_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x45U)) == IVORY_OK); /* FT=1, day=5 */
    assert(merlin_io_write(&board, MERLIN_NVRAM_TOD_CONTROL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_NVRAM_TOD_DAY_PMA, &w) == IVORY_OK);
    assert((w.q.pointer & 0x40U) == 0x40U); /* FT bit 6 preserved */
    nvram_mk48t02_set_y2k_shift(&board.nvram, true);
    assert(board.nvram.time_offset_sec == XL1200_RTC_Y2K_SHIFT_SEC);
    assert(board.nvram.time_offset_sec == -INT64_C(883612800));
    nvram_mk48t02_set_y2k_shift(&board.nvram, false);
    assert(board.nvram.time_offset_sec == 0);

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

    /* Program 82C54 Counter 2 (periodic timer -> timer0 bit 0) at 10 MHz for 500 us (5000 ticks) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5000U & 0xFFU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (5000U >> 8) & 0xFFU)) == IVORY_OK);

    /*
     * Program cascaded Counter 1 (1 MHz, 100 us) -> Counter 0 (3) -> timer1&2 bit 1 (300 us total)
     * using Genera's exact start-82C54-interval-timer Mode 2->0->2 priming sequence
     * (interrupts.lisp:1596-1635) and verify Counter 0's count is not corrupted.
     */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(board.pit.ch[0].count == 3U && board.pit.ch[0].armed);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    /* Verify Ivory microsecond_clock advances in merlin_tick() */
    IvoryCpu mock_cpu;
    memset(&mock_cpu, 0, sizeof(mock_cpu));
    mock_cpu.microsecond_clock = 1000U;

    /* Tick 250 us: Counter 2 = 5000 - 2500 = 2500 (10 MHz); neither timer expired yet */
    merlin_tick(&board, &mock_cpu, 250U);
    assert(mock_cpu.microsecond_clock == 1250U);
    assert(board.pit.ch[2].count == 2500U);

    /* Verify 82C54 Read-Back Command (latch BOTH status & count for Counter 2) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xC8U)) == IVORY_OK);
    IvoryWord rb_stat = {0}, rb_lo = {0}, rb_hi = {0};
    assert(merlin_io_read(&board, MERLIN_TIMER_BASE_PMA + 2U, &rb_stat) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_TIMER_BASE_PMA + 2U, &rb_lo) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_TIMER_BASE_PMA + 2U, &rb_hi) == IVORY_OK);
    /* Status: OUT=0, NULL_COUNT=0, RW=3 (0x30), MODE=0, BCD=0 -> 0x30 */
    assert(rb_stat.q.pointer == 0x30U);
    assert(((rb_hi.q.pointer << 8) | rb_lo.q.pointer) == 2500U);

    IvoryWord irq_w = {0};
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & 0x3U) == 0U);
    assert(!merlin_irq_asserted(&board));

    /* Tick 100 us (total 350 us): interval timer1&2 (bit 1) fires; masked off initially */
    merlin_tick(&board, &mock_cpu, 100U);
    assert(mock_cpu.microsecond_clock == 1350U);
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
    merlin_tick(&board, &mock_cpu, 200U);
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

    /*
     * Regression test for Genera start-82C54-interval-timer cascade wiring (OUT1 -> CLK0):
     * After loading Counter 0 while Counter 1 is stopped (#x70), Counter 0 must NOT
     * count down during intermediate ticks before Counter 1 is primed (#x74/#x70/#x74)
     * and loaded, nor may Counter 1 control writes (#x70) wipe timer1&2 IRQ bit 1.
     */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    merlin_tick(&board, NULL, 50U);
    assert(board.pit.ch[0].count == 3U);
    assert(board.pit.ch[0].armed == true);
    assert((board.timers[9] & 0x02U) == 0U);
    /*
     * Counter 1 Mode 2->0->2 priming (0x74->0x70->0x74) produces an OUT1 falling edge
     * on 0x74->0x70 (which clocks Counter 0's first edge: CR->CE load, keeping count=3).
     */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(board.pit.ch[0].count == 3U && board.pit.ch[0].armed == true);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    merlin_tick(&board, NULL, 29U);
    assert((board.timers[9] & 0x02U) == 0U);
    assert(board.pit.ch[0].armed == true);
    merlin_tick(&board, NULL, 1U);
    assert((board.timers[9] & 0x02U) == 0x02U);
    assert(board.pit.ch[0].out == true);
    /* Mode 0 stays armed and keeps decrementing modulo 65536 after terminal count */
    assert(board.pit.ch[0].armed == true);
    /* Counter 1 control write (#x70) must NOT clear timer1&2 IRQ bit 1; Counter 0 (#x30) does */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert((board.timers[9] & 0x02U) == 0x02U);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert((board.timers[9] & 0x02U) == 0U);

    /* Verify OUT1 falling-edge cascade on repeated 0x74->0x70 control-word toggles clocks Counter 0 */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    /* First 0x74->0x70 falling edge loads CR->CE (count=2); 2nd decrements to 1; 3rd hits 0 -> OUT0=1 */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(board.pit.ch[0].count == 2U && !board.pit.ch[0].out);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(board.pit.ch[0].count == 1U && !board.pit.ch[0].out);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(board.pit.ch[0].count == 0U && board.pit.ch[0].out);
    assert((board.timers[9] & 0x02U) == 0x02U);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert((board.timers[9] & 0x02U) == 0U);

    /* Verify 82C54 MMIO decode is strictly 0x08000000..0x08000003 (offsets 4..15 bus-fault & do NOT corrupt timers[]) */
    board.timers[8] = UINT32_C(0x11223344);
    for (uint32_t off = 4U; off < 16U; off++) {
        IvoryWord tmp = {0};
        assert(merlin_io_read(&board, MERLIN_TIMER_BASE_PMA + off, &tmp) == IVORY_ERR_BUS_FAULT);
        assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + off,
                               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xDEADU)) == IVORY_ERR_BUS_FAULT);
    }
    assert(board.timers[8] == UINT32_C(0x11223344));

    /* Test 82C54 Mode 3 (Square Wave), Mode 4 (Software Strobe), BCD, & Counter Latch */
    /* Counter 2: Mode 3 square wave, LSB-only, count=100 (10 us at 10 MHz) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x96U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100U)) == IVORY_OK);
    merlin_tick(&board, NULL, 3U); /* 30 ticks -> count=70, OUT=1 (>50) */
    assert(board.pit.ch[2].count == 70U && board.pit.ch[2].out == true);
    merlin_tick(&board, NULL, 3U); /* 30 ticks -> count=40, OUT=0 (<=50) */
    assert(board.pit.ch[2].count == 40U && board.pit.ch[2].out == false);
    /* Counter Latch command on Counter 2 (rw=0 -> 0x80) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U)) == IVORY_OK);
    merlin_tick(&board, NULL, 2U); /* advances count to 20, latch holds 40 */
    assert(merlin_io_read(&board, MERLIN_TIMER_BASE_PMA + 2U, &rb_lo) == IVORY_OK);
    assert(rb_lo.q.pointer == 40U);

    /* Counter 2: Mode 4 (Software Strobe) + BCD, count=0x0150 (150 ticks = 15 us at 10 MHz) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB9U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x50U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x01U)) == IVORY_OK);
    merlin_tick(&board, NULL, 6U); /* 60 ticks -> 150 - 60 = 90 -> BCD 0x0090, OUT=1 in Mode 4 */
    assert(board.pit.ch[2].count == 0x0090U);
    assert(board.pit.ch[2].out == true);
    assert((board.timers[9] & 0x01U) != 0U); /* IRQ bit 0 directly wired to OUT2 */
    merlin_tick(&board, NULL, 10U); /* 100 ticks -> expires Mode 4 strobe */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK); /* Mode 0 -> OUT2=0 */
    assert((board.timers[9] & 0x01U) == 0U);

    /* Merlin C-Bus hardware interval timer (0x0A000001 / 0x0A000002) */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 50U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    merlin_tick(&board, NULL, 20U);
    assert(board.interval_timer_count == 30U);
    assert((board.timers[9] & 0x02U) == 0U);
    merlin_tick(&board, NULL, 30U);
    assert(board.interval_timer_count == 0U);
    assert((board.timers[9] & 0x02U) != 0U);
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 0xDU,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    /* Console SCC (<16>), Console DMAC (<17>), Ethernet (<18>), & SCSI (<8>) IRQ aggregation */
    board.scsi.irq_pending = true;
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & (1U << 8)) != 0U);
    assert(!merlin_irq_asserted(&board));

    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 8))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));

    board.scsi.irq_pending = false;
    board.console.scc_irq_pending = true;
    board.console.irq_pending = true;
    assert(!merlin_irq_asserted(&board));
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 16))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & ((1U << 16) | (1U << 17))) == (1U << 16));

    /* Separate DMAC IRQ bit <17> */
    board.console.scc_irq_pending = false;
    board.console.dmac_irq_pending = true;
    board.console.irq_pending = true;
    assert(!merlin_irq_asserted(&board));
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & ((1U << 16) | (1U << 17))) == (1U << 17));
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 17))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));

    /* Intel 82586 Ethernet IRQ bit <18> */
    board.console.dmac_irq_pending = false;
    board.console.irq_pending = false;
    board.eth.irq_pending = true;
    assert(!merlin_irq_asserted(&board));
    assert(merlin_io_read(&board, MERLIN_IRQ_REG_PMA, &irq_w) == IVORY_OK);
    assert((irq_w.q.pointer & (1U << 18)) != 0U);
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (1U << 18))) == IVORY_OK);
    assert(merlin_irq_asserted(&board));
    assert(merlin_high_prio_irq_asserted(&board));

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

    /* Target 0: TEST_UNIT_READY (EDI=0 -> reading 0x16 immediately promotes queued 0x85 DISCONNECT) */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x03U, 0x00U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(merlin_irq_asserted(&board));
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(merlin_irq_asserted(&board));         /* queued 0x85 keeps INT asserted */
    assert(wd_read_reg(&board, 0x17U) == 0x85U); /* DISCONNECT clears INT */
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

    /* Target 0: REZERO_UNIT (0x01) -> GOOD, plus EDI=1 omits queued 0x85 */
    wd_write_reg(&board, 0x01U, 0x08U); /* CONTROL<3> EDI=1 */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x03U, 0x01U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(merlin_irq_asserted(&board));
    assert(wd_read_reg(&board, 0x17U) == 0x16U);
    assert(wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(!merlin_irq_asserted(&board));
    wd_write_reg(&board, 0x01U, 0x00U); /* Restore EDI=0 */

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
    assert(wd_read_reg(&board, 0x17U) == 0x85U); /* Drain queued DISCONNECT (EDI=0) */
    assert(!merlin_irq_asserted(&board));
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
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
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
    /* EDI=0 immediately promotes queued 0x85 DISCONNECT on 0x16 read */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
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
    assert(w.q.pointer == UINT32_C(0xFFF5FFF1));   /* Main=1, mem0..2=0xFFF absent, IO0=5, IO1..2=0xFF */
    assert(((w.q.pointer >> 16) & 0xFU) == 5U);    /* IO Board 0 present ECO 5 */
    assert(((w.q.pointer >> 20) & 0xFU) == 0xFU);  /* IO Board 1 absent */
    assert(((w.q.pointer >> 4) & 0xFFFU) == 0xFFFU); /* No phantom memory expansion boards */
    /* ECO register (0x0A000008) is READ-ONLY on guest writes */
    assert(merlin_io_write(&board, MERLIN_VME_TIMEOUT_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x12345678))) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0xFFF5FFF1));

    /* Ethernet MAC mirror (0x41008000..0x41008005) returns io0_id_rom[16 + off] << 8 */
    for (uint32_t m = 0U; m < 6U; m++) {
        assert(merlin_io_read(&board, MERLIN_IO0_MAC_MIRROR_PMA + m, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM);
        assert(w.q.pointer == ((uint32_t)board.io0_id_rom[16U + m] << 8));
    }

    /* Console Video/Audio Ctrl (0x4402C000 <4:0> only; never touches 82586 Ethernet) */
    assert(merlin_io_write(&board, MERLIN_VIDEO_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x13U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VIDEO_CTRL_PMA, &w) == IVORY_OK);
    assert((w.q.pointer & 0x1FU) == 0x13U);

    /*
     * Primary I/O Board 0 ID ROM (0x44016000..0x4401601F, #o10400260000, bits <15:8>)
     * shared at 0x44016000 <7:5> with Intel 82586 Ethernet Control Register.
     */
    const uint32_t id_rom_base = MERLIN_IO0_ID_ROM_BASE_PMA;
    /* RMW 82586 unreset + CA high + unloopback (0xE0) at 0x44016000 preserves ID_ROM[0] */
    assert(merlin_io_read(&board, id_rom_base + 0U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0xAAU); /* checkword[0] */
    assert(merlin_io_write(&board, id_rom_base,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           (w.q.pointer & ~UINT32_C(0xE0)) | UINT32_C(0xE0))) == IVORY_OK);
    assert(board.eth.in_reset == false);
    assert((board.eth.ctrl_bits & 0xE0U) == 0xE0U);
    assert(merlin_io_read(&board, id_rom_base + 0U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xAAE0U);
    /* Writing MERLIN_VIDEO_CTRL_PMA (0x4402C000) must NOT reset board.eth */
    assert(merlin_io_write(&board, MERLIN_VIDEO_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x05U)) == IVORY_OK);
    assert(board.eth.in_reset == false);
    assert((board.eth.ctrl_bits & 0xE0U) == 0xE0U);
    /* RMW CA falling edge (clear bit 6 -> 0xA0) preserves ID_ROM[0] and unreset state */
    assert(merlin_io_write(&board, id_rom_base,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           w.q.pointer & ~UINT32_C(0x40))) == IVORY_OK);
    assert(merlin_io_read(&board, id_rom_base + 0U, &w) == IVORY_OK);
    assert(w.q.pointer == 0xAAA0U);
    assert(board.eth.in_reset == false);
    /* Writes to read-only ID ROM bytes 1..31 are ignored */
    assert(merlin_io_write(&board, id_rom_base + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_read(&board, id_rom_base + 1U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0x55U); /* checkword[1] */
    /* Verify default Symbolics IEEE OUI 08:00:05:00:00:01 across ID ROM, NVRAM, & Ethernet */
    {
        static const uint8_t default_mac[6] = { 0x08U, 0x00U, 0x05U, 0x00U, 0x00U, 0x01U };
        assert(board.io0_id_rom[16] == 0x08U && board.io0_id_rom[17] == 0x00U &&
               board.io0_id_rom[18] == 0x05U);
        assert(memcmp(&board.io0_id_rom[16], default_mac, 6U) == 0);
        assert(memcmp(&board.nvram.ram[0x20U], default_mac, 6U) == 0);
        assert(memcmp(board.eth.mac_addr, default_mac, 6U) == 0);
    }

    assert(merlin_io_read(&board, id_rom_base + 28U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == 0x7BU); /* rotated-byte checksum */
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

    /* VIC068 & VMEbus registers: non-aliasing (0x88000000 vs 0x88000200) & shuffled polled-data */
    assert(merlin_io_write(&board, MERLIN_VME_SLAVE_TRIGGER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xAAU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIC068_BASE_PMA + 0x200U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x55U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VME_SLAVE_TRIGGER_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == 0xAAU);
    assert(merlin_io_read(&board, MERLIN_VIC068_BASE_PMA + 0x200U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x55U);

    assert(merlin_io_write(&board, MERLIN_VIC068_BASE_PMA + 0x40U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x09U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VIC068_BASE_PMA + 0x215U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x5FU)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VIC068_BASE_PMA + 0x40U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x09U);
    assert(merlin_io_read(&board, MERLIN_VIC068_BASE_PMA + 0x215U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x5FU);

    /* Merlin-II 1 MiB VME Slave Buffer (0x80000000..0x8003FFFF) R/W; OOB & Merlin-I (0x8FF80000) fault */
    assert(merlin_io_write(&board, MERLIN_VME_CTL0_BASE_PMA + 0x03U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12U)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_VME_CTL0_BASE_PMA + 0x03U, &w) == IVORY_OK);
    assert(w.q.pointer == 0x12U);
    assert(merlin_io_read(&board, MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS, &w) ==
           IVORY_ERR_BUS_FAULT);
    assert(merlin_io_write(&board, MERLIN_VME_CTL1_BASE_PMA + 0x07U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x34U)) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_read(&board, MERLIN_VME_CTL1_BASE_PMA + 0x07U, &w) == IVORY_ERR_BUS_FAULT);

    /* Shuffled VME polled-data windows 0x98000080 / 0xA8000080 / 0xB8000080 decode without bus fault */
    static const uint32_t vme_poll_addrs[3] = {
        UINT32_C(0x98000080), UINT32_C(0xA8000080), UINT32_C(0xB8000080)
    };
    for (size_t vi = 0U; vi < 3U; vi++) {
        assert(merlin_io_write(&board, vme_poll_addrs[vi],
                               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x40U + (uint32_t)vi)) == IVORY_OK);
        assert(merlin_io_read(&board, vme_poll_addrs[vi], &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == (0x40U + (uint32_t)vi));
    }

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

    /* Test merlin_set_mac() updates NVRAM, ID ROM + rotated checksum, and Ethernet MAC */
    {
        static const uint8_t new_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
        merlin_set_mac(&board, new_mac);
        assert(memcmp(&board.nvram.ram[0x20U], new_mac, 6U) == 0);
        assert(memcmp(&board.io0_id_rom[16], new_mac, 6U) == 0);
        assert(memcmp(board.eth.mac_addr, new_mac, 6U) == 0);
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

        /* Test merlin_warm_reset() clears board regs while preserving NVRAM, MAC, & io_sram */
        IvoryWord dummy_sram[4];
        memset(dummy_sram, 0, sizeof(dummy_sram));
        board.io_sram = dummy_sram;
        board.leds = 0xAAU;
        board.irq_ctrl.raw = 0xFFFFU;
        merlin_warm_reset(&board);
        assert(board.leds == 0U);
        assert(board.irq_ctrl.raw == 0U);
        assert(board.io_sram == dummy_sram);
        assert(memcmp(&board.nvram.ram[0x20U], new_mac, 6U) == 0);
        assert(memcmp(&board.io0_id_rom[16], new_mac, 6U) == 0);
        board.io_sram = NULL;
    }

    printf("PASS: test_bus_routing_and_faults\n");
}

static void wd_issue_sense(MerlinBoard *board, uint8_t target_id, uint8_t out_sense[18]) {
    wd_write_reg(board, 0x15U, (uint8_t)(0x40U | (target_id & 0x07U)));
    wd_write_reg(board, 0x12U, 0U);
    wd_write_reg(board, 0x13U, 0U);
    wd_write_reg(board, 0x14U, 18U);
    wd_write_reg(board, 0x03U, 0x03U); /* REQUEST_SENSE */
    wd_write_reg(board, 0x04U, 0U);
    wd_write_reg(board, 0x05U, 0U);
    wd_write_reg(board, 0x06U, 0U);
    wd_write_reg(board, 0x07U, 18U);
    wd_write_reg(board, 0x08U, 0U);
    wd_write_reg(board, 0x18U, 0x08U);
    assert(wd_read_reg(board, 0x17U) == 0x16U);
    assert(wd_read_reg(board, 0x0FU) == 0x00U);
    for (int i = 0; i < 18; i++) {
        out_sense[i] = wd_read_reg(board, 0x19U);
    }
}

static void test_scsi_tape_simh_and_multi_device(void) {
    char disk_buf[128], cd_buf[128], tap_buf[128];
    const char *disk_path = resolve_build_artifact("test_multi_disk.img", disk_buf, sizeof(disk_buf));
    const char *cd_path   = resolve_build_artifact("test_multi_cd.iso", cd_buf, sizeof(cd_buf));
    const char *tap_path  = resolve_build_artifact("test_scsi_tape.tap", tap_buf, sizeof(tap_buf));
    remove(tap_path);

    /* Minimal disk & CD-ROM files for simultaneous multi-target test */
    {
        uint8_t z[2048];
        memset(z, 0, sizeof(z));
        FILE *f = fopen(disk_path, "wb");
        assert(f != NULL && fwrite(z, 1U, 1280U, f) == 1280U);
        fclose(f);
        f = fopen(cd_path, "wb");
        assert(f != NULL && fwrite(z, 1U, 2048U, f) == 2048U);
        fclose(f);
    }

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk(&board.scsi, 0U, disk_path, true) == IVORY_OK);
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cd_path) == IVORY_OK);
    assert(scsi_wd33c93_attach_tape(&board.scsi, 5U, tap_path, false) == IVORY_OK);

    assert(board.scsi.targets[0].kind == SCSI_DEV_DISK);
    assert(board.scsi.targets[4].kind == SCSI_DEV_CDROM);
    assert(board.scsi.targets[5].kind == SCSI_DEV_TAPE);
    assert(board.scsi.targets[5].tape_bot == true);
    assert(board.scsi.targets[5].tape_loaded == true);

    /* Target 5: INQUIRY -> type 0x01, RMB 0x80, SYMBOLIC EXABYTE-8200 1.0 */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 36U);
    wd_write_reg(&board, 0x03U, 0x12U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 36U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    uint8_t inq[36];
    for (int i = 0; i < 36; i++) {
        inq[i] = wd_read_reg(&board, 0x19U);
    }
    assert(inq[0] == 0x01U && inq[1] == 0x80U);
    assert(memcmp(&inq[8], IVORY_SCSI_TAPE_VENDOR, 8U) == 0);
    assert(memcmp(&inq[16], IVORY_SCSI_TAPE_PRODUCT, 16U) == 0);
    assert(memcmp(&inq[32], IVORY_SCSI_TAPE_REV, 4U) == 0);

    /* Target 5: READ_BLOCK_LIMITS (0x05) -> max=65536, min=1 */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 6U);
    wd_write_reg(&board, 0x03U, 0x05U);
    for (uint8_t r = 0x04U; r <= 0x08U; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    uint8_t lim[6];
    for (int i = 0; i < 6; i++) {
        lim[i] = wd_read_reg(&board, 0x19U);
    }
    assert(lim[0] == 0x00U && lim[1] == 0x01U && lim[2] == 0x00U &&
           lim[3] == 0x00U && lim[4] == 0x00U && lim[5] == 0x01U);

    /* Target 5: MODE_SENSE_6 default (variable block_len=0, buffered=1, WP=0) */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x1AU);
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    uint8_t ms[12];
    for (int i = 0; i < 12; i++) {
        ms[i] = wd_read_reg(&board, 0x19U);
    }
    assert(ms[0] == 0x0BU && ms[2] == 0x10U && ms[3] == 0x08U);
    assert(ms[9] == 0U && ms[10] == 0U && ms[11] == 0U);

    /* Variable-length WRITE_6: rec0 (17B odd length), rec1 (64B), 1 FM, rec2 (32B), 2 FMs */
    const uint8_t rec0_len = 17U;
    for (uint32_t i = 0U; i < rec0_len; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)(0xA0U + i));
    }
    wd_write_reg(&board, 0x15U, 0x05U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, rec0_len);
    wd_write_reg(&board, 0x03U, 0x0AU); /* WRITE_6 */
    wd_write_reg(&board, 0x04U, 0x00U); /* FIXED=0 */
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, rec0_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    const uint8_t rec1_len = 64U;
    for (uint32_t i = 0U; i < rec1_len; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)(i ^ 0x55U));
    }
    wd_write_reg(&board, 0x14U, rec1_len);
    wd_write_reg(&board, 0x07U, rec1_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* WRITE_FILEMARKS (0x10): 1 filemark */
    wd_write_reg(&board, 0x14U, 0U);
    wd_write_reg(&board, 0x03U, 0x10U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 1U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* Write rec2 (32B) in file 1 */
    const uint8_t rec2_len = 32U;
    for (uint32_t i = 0U; i < rec2_len; i++) {
        wd_write_reg(&board, 0x19U, (uint8_t)(0x30U + i));
    }
    wd_write_reg(&board, 0x14U, rec2_len);
    wd_write_reg(&board, 0x03U, 0x0AU);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, rec2_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* WRITE_FILEMARKS: 2 trailing filemarks */
    wd_write_reg(&board, 0x03U, 0x10U);
    wd_write_reg(&board, 0x07U, 2U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* REWIND (0x01) */
    wd_write_reg(&board, 0x03U, 0x01U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.targets[5].tape_pos == 0U && board.scsi.targets[5].tape_bot == true);

    /* Variable READ_6 exact match for rec0 (17B) */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, rec0_len);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0x00U); /* FIXED=0 */
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, rec0_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < rec0_len; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)(0xA0U + i));
    }

    /* Variable READ_6 requesting 100B for 64B rec1 -> CHECK_CONDITION + ILI residual=+36 */
    wd_write_reg(&board, 0x14U, 100U);
    wd_write_reg(&board, 0x07U, 100U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    for (uint32_t i = 0U; i < rec1_len; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)(i ^ 0x55U));
    }
    uint8_t sense[18];
    wd_issue_sense(&board, 5U, sense);
    assert(sense[0] == 0xF0U); /* valid=1, class=7 */
    assert(sense[2] == 0x20U); /* ILI=1, sense_key=0 */
    uint32_t info = ((uint32_t)sense[3] << 24) | ((uint32_t)sense[4] << 16) |
                    ((uint32_t)sense[5] << 8)  | (uint32_t)sense[6];
    assert(info == 36U);       /* 100 - 64 = +36 */

    /* Next READ_6 hits Filemark -> CHECK_CONDITION + FILEMARK=1, advances past FM */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x14U, 64U);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, 64U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    wd_issue_sense(&board, 5U, sense);
    assert(sense[0] == 0xF0U && sense[2] == 0x80U); /* FILEMARK=1, sense_key=0 */

    /* Next READ_6 reads rec2 (32B) cleanly */
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x14U, rec2_len);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, rec2_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < rec2_len; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)(0x30U + i));
    }

    /* SPACE backward 1 block (code=0, count=-1 = 0xFFFFFF) and re-read rec2 */
    wd_write_reg(&board, 0x03U, 0x11U); /* SPACE */
    wd_write_reg(&board, 0x04U, 0x00U); /* code=0 (blocks) */
    wd_write_reg(&board, 0x05U, 0xFFU);
    wd_write_reg(&board, 0x06U, 0xFFU);
    wd_write_reg(&board, 0x07U, 0xFFU); /* -1 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x14U, rec2_len);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, rec2_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < rec2_len; i++) {
        assert(wd_read_reg(&board, 0x19U) == (uint8_t)(0x30U + i));
    }

    /* SPACE to EOD (code=3) -> subsequent READ_6 hits EOM / BLANK_CHECK (0x08) */
    wd_write_reg(&board, 0x03U, 0x11U);
    wd_write_reg(&board, 0x04U, 0x03U); /* code=3 (EOD) */
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x14U, 16U);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, 16U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    wd_issue_sense(&board, 5U, sense);
    assert(sense[0] == 0xF0U && sense[2] == (0x40U | 0x08U)); /* EOM=1, BLANK_CHECK=8 */

    /* SPACE backward 2 filemarks (code=1, count=-2 = 0xFFFFFE), then forward 1 FM -> lands on rec2 */
    wd_write_reg(&board, 0x03U, 0x11U);
    wd_write_reg(&board, 0x04U, 0x01U); /* code=1 (filemarks) */
    wd_write_reg(&board, 0x05U, 0xFFU);
    wd_write_reg(&board, 0x06U, 0xFFU);
    wd_write_reg(&board, 0x07U, 0xFEU); /* -2 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* SPACE backward 1 more filemark -> BOT side of FM 0; then forward 1 FM -> positioned at rec2 */
    wd_write_reg(&board, 0x07U, 0xFFU); /* -1 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 1U); /* +1 filemark */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x14U, rec2_len);
    wd_write_reg(&board, 0x03U, 0x08U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, rec2_len);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(wd_read_reg(&board, 0x19U) == 0x30U);
    for (uint32_t i = 1U; i < rec2_len; i++) {
        (void)wd_read_reg(&board, 0x19U);
    }

    /* MODE_SELECT_6: set fixed block_len=512 (0x000200), density=0x15, buffered=1 */
    uint8_t mode_sel[12] = {
        0x00U, 0x00U, 0x10U, 0x08U,
        0x15U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x02U, 0x00U
    };
    for (int i = 0; i < 12; i++) {
        wd_write_reg(&board, 0x19U, mode_sel[i]);
    }
    wd_write_reg(&board, 0x15U, 0x05U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x15U); /* MODE_SELECT_6 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(board.scsi.targets[5].tape_block_len == 512U);
    assert(board.scsi.targets[5].tape_density == 0x15U);

    /* REWIND + ERASE (0x19), then Fixed-Block DMA WRITE_6 (2x512B) + DMA READ_6 (2x512B) */
    wd_write_reg(&board, 0x03U, 0x01U); /* REWIND */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x03U, 0x19U); /* ERASE */
    wd_write_reg(&board, 0x04U, 0x01U); /* LONG=1 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);
    for (uint32_t widx = 0U; widx < (1024U / 4U); widx++) {
        uint32_t packed = 0U;
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            packed |= ((uint32_t)((i * 7U + 3U) & 0xFFU)) << (lane * 8U);
        }
        io_sram[0x5000U + widx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, packed);
    }
    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3DU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x77U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x05U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1024U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1024U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x0AU); /* WRITE_6 */
    wd_write_reg(&board, 0x04U, 0x01U); /* FIXED=1 */
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 2U);    /* 2 blocks of 512B */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(board.scsi.dma_pending == true);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* REWIND and Fixed-Block DMA READ_6 (2x512B) back into io_sram */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    wd_write_reg(&board, 0x03U, 0x01U); /* REWIND */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    memset(&io_sram[0x5000U], 0, (1024U / 4U) * sizeof(IvoryWord));
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x37U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (1024U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 1024U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x08U); /* READ_6 */
    wd_write_reg(&board, 0x04U, 0x01U); /* FIXED=1 */
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 2U);    /* 2 blocks of 512B */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(board.scsi.dma_pending == true);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t widx = 0U; widx < (1024U / 4U); widx++) {
        IvoryWord sw_word = io_sram[0x5000U + widx];
        assert(sw_word.q.data_type == DTP_FIXNUM);
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t i = widx * 4U + lane;
            uint8_t got = (uint8_t)((sw_word.q.pointer >> (lane * 8U)) & 0xFFU);
            assert(got == (uint8_t)((i * 7U + 3U) & 0xFFU));
        }
    }

    /* LOAD_UNLOAD unload -> TEST_UNIT_READY fails NOT_READY (0x02), reload -> GOOD */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x03U, 0x1BU); /* LOAD_UNLOAD */
    wd_write_reg(&board, 0x07U, 0x00U); /* load=0 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    wd_issue_sense(&board, 5U, sense);
    assert((sense[2] & 0x0FU) == 0x02U); /* NOT_READY */

    wd_write_reg(&board, 0x03U, 0x1BU); /* LOAD_UNLOAD */
    wd_write_reg(&board, 0x07U, 0x01U); /* load=1 */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);

    /* Re-attach tape read-only -> WP=0x80 and WRITE_6 fails DATA_PROTECT (0x07) */
    assert(scsi_wd33c93_attach_tape(&board.scsi, 5U, tap_path, true) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x45U);
    wd_write_reg(&board, 0x14U, 12U);
    wd_write_reg(&board, 0x03U, 0x1AU); /* MODE_SENSE_6 */
    wd_write_reg(&board, 0x07U, 12U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    (void)wd_read_reg(&board, 0x19U);
    (void)wd_read_reg(&board, 0x19U);
    assert((wd_read_reg(&board, 0x19U) & 0x80U) == 0x80U); /* WP=1 */
    for (int i = 3; i < 12; i++) {
        (void)wd_read_reg(&board, 0x19U);
    }

    wd_write_reg(&board, 0x15U, 0x05U);
    wd_write_reg(&board, 0x14U, 4U);
    wd_write_reg(&board, 0x03U, 0x0AU); /* WRITE_6 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x07U, 4U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    wd_issue_sense(&board, 5U, sense);
    assert((sense[2] & 0x0FU) == 0x07U); /* DATA_PROTECT */

    free(io_sram);
    scsi_wd33c93_detach_all(&board.scsi);
    remove(tap_path);
    remove(cd_path);
    remove(disk_path);
    printf("PASS: test_scsi_tape_simh_and_multi_device\n");
}

static void wd_pio_write_sector(MerlinBoard *board, uint8_t target_id, uint32_t lba, uint8_t xor_mask) {
    for (uint32_t i = 0U; i < 1280U; i++) {
        wd_write_reg(board, 0x19U, (uint8_t)((i ^ xor_mask) & 0xFFU));
    }
    wd_write_reg(board, 0x15U, (uint8_t)(target_id & 0x07U));
    wd_write_reg(board, 0x12U, 0U);
    wd_write_reg(board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(board, 0x03U, 0x2AU); /* WRITE_10 */
    wd_write_reg(board, 0x04U, 0U);
    wd_write_reg(board, 0x05U, 0U);
    wd_write_reg(board, 0x06U, 0U);
    wd_write_reg(board, 0x07U, 0U);
    wd_write_reg(board, 0x08U, (uint8_t)(lba & 0xFFU));
    wd_write_reg(board, 0x09U, 0U);
    wd_write_reg(board, 0x0AU, 0U);
    wd_write_reg(board, 0x0BU, 1U);
    wd_write_reg(board, 0x18U, 0x08U);
    assert(wd_read_reg(board, 0x17U) == 0x16U && wd_read_reg(board, 0x0FU) == 0x00U);
}

static void wd_pio_read_sector(MerlinBoard *board, uint8_t target_id, uint32_t lba, uint8_t out[1280]) {
    wd_write_reg(board, 0x15U, (uint8_t)(0x40U | (target_id & 0x07U)));
    wd_write_reg(board, 0x12U, 0U);
    wd_write_reg(board, 0x13U, (1280U >> 8) & 0xFFU);
    wd_write_reg(board, 0x14U, 1280U & 0xFFU);
    wd_write_reg(board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(board, 0x04U, 0U);
    wd_write_reg(board, 0x05U, 0U);
    wd_write_reg(board, 0x06U, 0U);
    wd_write_reg(board, 0x07U, 0U);
    wd_write_reg(board, 0x08U, (uint8_t)(lba & 0xFFU));
    wd_write_reg(board, 0x09U, 0U);
    wd_write_reg(board, 0x0AU, 0U);
    wd_write_reg(board, 0x0BU, 1U);
    wd_write_reg(board, 0x18U, 0x08U);
    assert(wd_read_reg(board, 0x17U) == 0x16U && wd_read_reg(board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < 1280U; i++) {
        out[i] = wd_read_reg(board, 0x19U);
    }
}

static void test_scsi_overlay_export_import(void) {
    char base_buf[128];
    char ovl_buf[128];
    const char *base_path = resolve_build_artifact("test_ovl_exp_base.img",
                                                   base_buf, sizeof(base_buf));
    const char *ovl_path  = resolve_build_artifact("test_ovl_exp_delta.ovl",
                                                   ovl_buf, sizeof(ovl_buf));
    remove(ovl_path);

    /* Create 4-sector base image */
    FILE *bfp = fopen(base_path, "wb");
    assert(bfp != NULL);
    uint8_t sec[1280];
    for (uint32_t s = 0U; s < 4U; s++) {
        for (uint32_t i = 0U; i < 1280U; i++) {
            sec[i] = (uint8_t)((s * 29U + i) & 0xFFU);
        }
        assert(fwrite(sec, 1U, sizeof(sec), bfp) == sizeof(sec));
    }
    fclose(bfp);

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 0U, base_path, ovl_path) == IVORY_OK);

    /* Empty overlay export yields count=0, blocks=NULL */
    ScsiOverlayBlock *blocks = NULL;
    uint32_t count = 99U;
    assert(scsi_wd33c93_export_overlay(&board.scsi, 0U, &blocks, &count) == IVORY_OK);
    assert(blocks == NULL && count == 0U);

    /* Write LBA 2 (0xAA) and LBA 1 (0x55), then export snapshot */
    wd_pio_write_sector(&board, 0U, 2U, 0xAAU);
    wd_pio_write_sector(&board, 0U, 1U, 0x55U);

    assert(scsi_wd33c93_export_overlay(&board.scsi, 0U, &blocks, &count) == IVORY_OK);
    assert(blocks != NULL && count == 2U);
    /* Exported blocks must be sorted by LBA ascending */
    assert(blocks[0].lba == 1U && blocks[0].block_size == 1280U);
    assert(blocks[1].lba == 2U && blocks[1].block_size == 1280U);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(blocks[0].data[i] == (uint8_t)((i ^ 0x55U) & 0xFFU));
        assert(blocks[1].data[i] == (uint8_t)((i ^ 0xAAU) & 0xFFU));
    }

    /* Mutate LBA 2 (0xFF) and dirty LBA 3 (0x33) after snapshot */
    wd_pio_write_sector(&board, 0U, 2U, 0xFFU);
    wd_pio_write_sector(&board, 0U, 3U, 0x33U);
    assert(board.scsi.targets[0].overlay_count == 3U);

    /* Import snapshot -> restores LBA 1 (0x55), LBA 2 (0xAA), reverts LBA 3 to base */
    assert(scsi_wd33c93_import_overlay(&board.scsi, 0U, blocks, count) == IVORY_OK);
    assert(board.scsi.targets[0].overlay_count == 2U);
    assert(board.scsi.targets[0].attached && board.scsi.targets[0].overlay_enabled);
    assert(board.scsi.targets[0].fp != NULL && board.scsi.targets[0].overlay_fp != NULL);

    wd_pio_read_sector(&board, 0U, 0U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((0U * 29U + i) & 0xFFU));
    }
    wd_pio_read_sector(&board, 0U, 1U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((i ^ 0x55U) & 0xFFU));
    }
    wd_pio_read_sector(&board, 0U, 2U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((i ^ 0xAAU) & 0xFFU));
    }
    wd_pio_read_sector(&board, 0U, 3U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((3U * 29U + i) & 0xFFU));
    }

    /* Detach & re-attach persistent .ovl file to verify on-disk file was truncated/rewritten */
    scsi_wd33c93_detach_all(&board.scsi);
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 0U, base_path, ovl_path) == IVORY_OK);
    assert(board.scsi.targets[0].overlay_count == 2U);
    wd_pio_read_sector(&board, 0U, 2U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((i ^ 0xAAU) & 0xFFU));
    }
    wd_pio_read_sector(&board, 0U, 3U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((3U * 29U + i) & 0xFFU));
    }

    /* Empty import clears all overlay entries & reverts all sectors to base */
    assert(scsi_wd33c93_import_overlay(&board.scsi, 0U, NULL, 0U) == IVORY_OK);
    assert(board.scsi.targets[0].overlay_count == 0U);
    wd_pio_read_sector(&board, 0U, 1U, sec);
    for (uint32_t i = 0U; i < 1280U; i++) {
        assert(sec[i] == (uint8_t)((1U * 29U + i) & 0xFFU));
    }

    scsi_wd33c93_free_overlay_blocks(blocks, count);
    scsi_wd33c93_detach_all(&board.scsi);
    remove(ovl_path);
    remove(base_path);
    printf("PASS: test_scsi_overlay_export_import\n");
}

static void test_merlin_cache_control(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    IvoryWord w = {0};

    /* Verify register PMA and reset defaults (sysdef.lisp:2147-2163, command-loop.lisp:256-259) */
    assert(MERLIN_CACHE_CTRL_PMA == UINT32_C(0x0A000004));
    assert(board.proc_control.bits.disable_cache == 0U);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    assert(w.q.pointer == MERLIN_CACHE_MODE_ENABLED);
    assert((w.q.pointer & MERLIN_CACHE_MODE_MASK) == 2U);

    /* Genera with-merlin-II-cache-disabled RMW sequence (debugger/itrap-dispatch.lisp:300-311) */
    uint32_t saved = w.q.pointer;
    uint32_t disabled = (saved & ~MERLIN_CACHE_MODE_MASK) | MERLIN_CACHE_MODE_DISABLED;
    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, disabled)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == MERLIN_CACHE_MODE_DISABLED);

    uint32_t restored = (w.q.pointer & ~MERLIN_CACHE_MODE_MASK) | (saved & MERLIN_CACHE_MODE_MASK);
    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, restored)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == MERLIN_CACHE_MODE_ENABLED);

    /* All 2-bit mode values round-trip cleanly */
    const uint32_t modes[4] = {
        MERLIN_CACHE_MODE_RESERVED,
        MERLIN_CACHE_MODE_INST_ENABLED,
        MERLIN_CACHE_MODE_ENABLED,
        MERLIN_CACHE_MODE_DISABLED,
    };
    for (uint32_t i = 0U; i < 4U; i++) {
        assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, modes[i])) == IVORY_OK);
        assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
        assert(w.q.pointer == modes[i]);
    }

    /* DIAGNOSTIC-MODE (<2>) persists; CLEAR-TAGS (<3>) and reserved high bits self-clear */
    uint32_t diag_enabled = MERLIN_CACHE_MODE_ENABLED | MERLIN_CACHE_DIAG_MODE_BIT;
    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, diag_enabled)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == diag_enabled);

    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           diag_enabled | MERLIN_CACHE_CLEAR_TAGS_BIT)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == diag_enabled);
    assert((w.q.pointer & MERLIN_CACHE_CLEAR_TAGS_BIT) == 0U);

    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           UINT32_C(0xFFFFFFF8) | MERLIN_CACHE_MODE_ENABLED)) == IVORY_OK);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == MERLIN_CACHE_MODE_ENABLED);

    /* Cold and warm resets restore MERLIN_CACHE_MODE_ENABLED (2) */
    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           MERLIN_CACHE_MODE_DISABLED | MERLIN_CACHE_DIAG_MODE_BIT)) == IVORY_OK);
    merlin_reset(&board);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == MERLIN_CACHE_MODE_ENABLED);

    assert(merlin_io_write(&board, MERLIN_CACHE_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                           MERLIN_CACHE_MODE_DISABLED | MERLIN_CACHE_DIAG_MODE_BIT)) == IVORY_OK);
    merlin_warm_reset(&board);
    assert(merlin_io_read(&board, MERLIN_CACHE_CTRL_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == MERLIN_CACHE_MODE_ENABLED);

    printf("PASS: test_merlin_cache_control\n");
}

static void test_dma_fastpath_irq_cache_and_idle_helpers(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    static IvoryWord fake_io_sram[MERLIN_IO_SRAM_WORDS];
    memset(fake_io_sram, 0, sizeof(fake_io_sram));
    board.io_sram = fake_io_sram;

    IvoryWord w = {0};

    /* 1. Initial state */
    assert(board.dma_service_pending == 0U);
    assert(board.run_light_seen_active == false);
    assert(board.irq_active_cached == 0U);
    assert(board.mmio_activity_count == 0U);
    assert(merlin_us_until_next_timer_irq(NULL) == 0U);
    assert(merlin_us_until_next_timer_irq(&board) == UINT64_MAX);

    /* 2. Hardware run-light tracking (0x0A000000 U1 bit 0x02 ONLY; ignore U0 heartbeat 0x01 and RUN 0x04) */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x04U)) == IVORY_OK);
    assert(board.run_light_seen_active == false);
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x05U)) == IVORY_OK);
    assert(board.run_light_seen_active == false);
    /* Bit 1 (U1, 0x02) latches run_light_seen_active */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x02U)) == IVORY_OK);
    assert(board.run_light_seen_active == true);
    /* Turning bit 1 back off (0x00 / 0x04 / 0x05) must NOT clear run_light_seen_active */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(board.run_light_seen_active == true);
    merlin_warm_reset(&board);
    assert(board.run_light_seen_active == false);

    /* 3. Event-driven DMA & MMIO activity tracking */
    board.io_sram = fake_io_sram;
    g_console_dma_calls = 0U;
    merlin_service_dma(&board, NULL);
    assert(g_console_dma_calls == 0U);

    /* Console MMIO write sets pending bit 0x01 and increments mmio_activity_count */
    assert(merlin_io_write(&board, MERLIN_DUSCC_WRITE_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x41U)) == IVORY_OK);
    assert((board.dma_service_pending & 0x01U) != 0U);
    assert(board.mmio_activity_count == 1U);

    /* With all DMAC channels masked, one merlin_service_dma services & clears bit 0x01 */
    merlin_service_dma(&board, NULL);
    assert(g_console_dma_calls == 1U);
    assert((board.dma_service_pending & 0x01U) == 0U);
    merlin_service_dma(&board, NULL);
    assert(g_console_dma_calls == 1U);

    /* Unmasked TX channel (Ch.1) keeps bit 0x01 set until masked again */
    board.console.dmac_mask = 0x0DU;
    assert(merlin_io_write(&board, MERLIN_SERIAL_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCCU)) == IVORY_OK);
    assert((board.dma_service_pending & 0x01U) != 0U);
    assert(board.mmio_activity_count == 2U);
    merlin_service_dma(&board, NULL);
    assert(g_console_dma_calls == 2U);
    assert((board.dma_service_pending & 0x01U) != 0U);
    board.console.dmac_mask = 0x0FU;
    merlin_service_dma(&board, NULL);
    assert(g_console_dma_calls == 3U);
    assert((board.dma_service_pending & 0x01U) == 0U);

    /* Unmasked RX channel (Ch.0) with queued RX bytes keeps bit 0x01 set until drained */
    board.console.dmac_mask = 0x0EU;
    board.console.rx_head = 1U;
    board.console.rx_tail = 0U;
    assert(merlin_io_write(&board, MERLIN_VIDEO_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x02U)) == IVORY_OK);
    assert(board.mmio_activity_count == 3U);
    merlin_service_dma(&board, NULL);
    assert((board.dma_service_pending & 0x01U) != 0U);
    board.console.rx_tail = 1U;
    merlin_service_dma(&board, NULL);
    assert((board.dma_service_pending & 0x01U) == 0U);

    /* Ethernet ctrl MMIO write increments mmio_activity_count */
    assert(merlin_io_write(&board, MERLIN_IO0_ID_ROM_BASE_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xAAE0U)) == IVORY_OK);
    assert(board.mmio_activity_count == 4U);

    /* SCSI MMIO write/read sets bit 0x02 when pending_disconnect or dma_pending is active */
    board.scsi.pending_disconnect = true;
    board.scsi.aux_status = 0U; /* WD_AUX_INT clear -> service_dma will post disconnect */
    assert(merlin_io_read(&board, MERLIN_SCSI_CTRL_PMA, &w) == IVORY_OK);
    assert((board.dma_service_pending & 0x02U) != 0U);
    merlin_service_dma(&board, NULL);
    assert(board.scsi.pending_disconnect == false);
    assert((board.dma_service_pending & 0x02U) == 0U);
    /* SCSI write increments mmio_activity_count */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U)) == IVORY_OK);
    assert(board.mmio_activity_count == 5U);

    /* 4. Cached IRQ mask (irq_active_cached) */
    merlin_reset(&board);
    board.io_sram = fake_io_sram;
    assert(board.irq_active_cached == 0U);
    /* Enable timer0 (bit 0) + timer1&2 (bit 1) + SCSI (bit 8) */
    const uint32_t irq_mask = 0x00000103U;
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, irq_mask)) == IVORY_OK);
    assert(board.irq_active_cached == 0U);

    /* External SCSI IRQ refresh via merlin_refresh_irq_cache */
    board.scsi.irq_pending = true;
    merlin_refresh_irq_cache(&board);
    assert(board.irq_active_cached == 0x00000100U);
    assert(merlin_high_prio_irq_asserted(&board));
    board.scsi.irq_pending = false;
    merlin_refresh_irq_cache(&board);
    assert(board.irq_active_cached == 0U);

    /* 5. merlin_us_until_next_timer_irq across Counter 2, Cascaded 1+0, and C-Bus interval timer */
    /* Arm Counter 2 (10 MHz, Mode 0, LSB+MSB, OUT2=0) with count = 101 -> ceil(101/10) = 11 us */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 101U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_us_until_next_timer_irq(&board) == 11U);

    /* Disarm Counter 2 via gate=false -> UINT64_MAX */
    board.pit.ch[2].gate = false;
    assert(merlin_us_until_next_timer_irq(&board) == UINT64_MAX);
    board.pit.ch[2].gate = true;

    /* Count = 1 -> min 1 us */
    board.pit.ch[2].count = 1U;
    assert(merlin_us_until_next_timer_irq(&board) == 1U);

    /* Reset timers and test cascaded Counter 1 (1 MHz, reload 1000) -> Counter 0 (count 16) = 16000 us */
    merlin_reset(&board);
    board.io_sram = fake_io_sram;
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x03U)) == IVORY_OK);
    /* Counter 0 mode 0 (count = 16) + Genera priming edge (0x74->0x70->0x74) -> Counter 1 mode 2 (1000 us) */
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x30U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 16U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 0U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x70U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 3U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x74U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xE8U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_TIMER_BASE_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x03U)) == IVORY_OK);
    assert(merlin_us_until_next_timer_irq(&board) == 16000U);

    /* Add C-Bus interval timer (count = 250, ctrl = 1) -> min(16000, 250) = 250 us */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 1U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 250U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    assert(merlin_us_until_next_timer_irq(&board) == 250U);

    /* Disable C-Bus interval timer -> back to 16000 us */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 2U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(merlin_us_until_next_timer_irq(&board) == 16000U);

    /* Tick 15999 us -> 1 us remaining, no IRQ yet */
    merlin_tick(&board, NULL, 15999U);
    assert(board.irq_active_cached == 0U);
    assert(merlin_us_until_next_timer_irq(&board) == 1U);

    /* Tick 1 more us -> timer1&2 fires, cached IRQ updated, remaining == 0 */
    merlin_tick(&board, NULL, 1U);
    assert(board.irq_active_cached == 0x02U);
    assert(merlin_low_prio_irq_asserted(&board));
    assert(merlin_us_until_next_timer_irq(&board) == 0U);

    /* Ack timer IRQ via 0x0A00000D -> clears irq_active_cached immediately */
    assert(merlin_io_write(&board, MERLIN_LEDS_PMA + 0xDU,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(board.irq_active_cached == 0U);

    printf("PASS: test_dma_fastpath_irq_cache_and_idle_helpers\n");
}

static void test_scsi_lun_filtering_multidisk_and_detach(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    static IvoryWord io_sram[MERLIN_IO_SRAM_WORDS];
    memset(io_sram, 0, sizeof(io_sram));
    board.io_sram = io_sram;

    char p0_buf[512], p1_buf[512], p2_buf[512];
    const char *p0 = resolve_build_artifact("test_merlin_multi0.raw", p0_buf, sizeof(p0_buf));
    const char *p1 = resolve_build_artifact("test_merlin_multi1.raw", p1_buf, sizeof(p1_buf));
    const char *p2 = resolve_build_artifact("test_merlin_multi2.raw", p2_buf, sizeof(p2_buf));

    uint8_t sec0[1280], sec1[1280], sec2[1280];
    memset(sec0, 0x10, sizeof(sec0));
    memset(sec1, 0x21, sizeof(sec1));
    memset(sec2, 0x32, sizeof(sec2));
    FILE *f0 = fopen(p0, "wb"); assert(f0 != NULL);
    assert(fwrite(sec0, 1U, sizeof(sec0), f0) == sizeof(sec0));
    assert(fwrite(sec0, 1U, sizeof(sec0), f0) == sizeof(sec0));
    fclose(f0);
    FILE *f1 = fopen(p1, "wb"); assert(f1 != NULL);
    assert(fwrite(sec1, 1U, sizeof(sec1), f1) == sizeof(sec1));
    assert(fwrite(sec1, 1U, sizeof(sec1), f1) == sizeof(sec1));
    fclose(f1);
    FILE *f2 = fopen(p2, "wb"); assert(f2 != NULL);
    assert(fwrite(sec2, 1U, sizeof(sec2), f2) == sizeof(sec2));
    assert(fwrite(sec2, 1U, sizeof(sec2), f2) == sizeof(sec2));
    fclose(f2);

    assert(scsi_wd33c93_attach_disk(&board.scsi, 0U, p0, true) == IVORY_OK);
    assert(scsi_wd33c93_attach_disk_overlay(&board.scsi, 1U, p1, NULL) == IVORY_OK);
    assert(scsi_wd33c93_attach_disk(&board.scsi, 2U, p2, false) == IVORY_OK);

    /* LUN 0 INQUIRY on target 1 -> device type 0x00 (direct-access disk) */
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x15U, 1U); /* DEST_ID = 1 */
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x01U, 0U); /* CONTROL = 0 (polled) */
    board.scsi.merlin_ctrl = 0xB7U;       /* DMA_DISABLE=1 (polled FIFO) */
    board.scsi.regs[0x03] = 0x12U;        /* INQUIRY */
    board.scsi.regs[0x04] = 0x00U;        /* LUN 0 */
    board.scsi.regs[0x05] = 0U;
    board.scsi.regs[0x06] = 0U;
    board.scsi.regs[0x07] = 36U;
    board.scsi.regs[0x08] = 0U;
    board.scsi.regs[0x12] = 0U;
    board.scsi.regs[0x13] = 0U;
    board.scsi.regs[0x14] = 36U;
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x18U, 0x09U);
    assert(board.scsi.regs[0x0FU] == 0x00U); /* GOOD */
    assert(scsi_wd33c93_read_port(&board.scsi, MERLIN_SCSI_POLL_READ_PMA + 0x19U) == 0x00U);
    (void)scsi_wd33c93_read_port(&board.scsi, MERLIN_SCSI_POLL_READ_PMA + 0x17U);

    /* LUN 1 INQUIRY on target 1 -> 0x7F (LUN not present; prevents 8x LUN aliasing!) */
    board.scsi.fifo_pos = 0U;
    board.scsi.fifo_len = 0U;
    board.scsi.regs[0x03] = 0x12U;        /* INQUIRY */
    board.scsi.regs[0x04] = 0x20U;        /* LUN 1 (bits <7:5> = 1) */
    board.scsi.regs[0x07] = 36U;
    board.scsi.regs[0x12] = 0U;
    board.scsi.regs[0x13] = 0U;
    board.scsi.regs[0x14] = 36U;
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x18U, 0x09U);
    assert(board.scsi.regs[0x0FU] == 0x00U); /* GOOD */
    assert(scsi_wd33c93_read_port(&board.scsi, MERLIN_SCSI_POLL_READ_PMA + 0x19U) == 0x7FU);
    (void)scsi_wd33c93_read_port(&board.scsi, MERLIN_SCSI_POLL_READ_PMA + 0x17U);

    /* LUN 2 READ_6 on target 1 -> CHECK CONDITION + Sense Key 0x05 / ASC 0x25 */
    board.scsi.fifo_pos = 0U;
    board.scsi.fifo_len = 0U;
    board.scsi.regs[0x03] = 0x08U;        /* READ_6 */
    board.scsi.regs[0x04] = 0x40U;        /* LUN 2 */
    board.scsi.regs[0x05] = 0U;
    board.scsi.regs[0x06] = 0U;
    board.scsi.regs[0x07] = 1U;
    board.scsi.regs[0x14] = 0U;
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x18U, 0x09U);
    assert(board.scsi.regs[0x0FU] == 0x02U); /* CHECK CONDITION */
    assert(board.scsi.targets[1].sense_key == 0x05U);
    assert(board.scsi.targets[1].sense_asc == 0x25U);
    (void)scsi_wd33c93_read_port(&board.scsi, MERLIN_SCSI_POLL_READ_PMA + 0x17U);

    /* Detached target 1 times out, leaving targets 0 and 2 attached */
    scsi_wd33c93_detach_target(&board.scsi, 1U);
    assert(!board.scsi.targets[1].attached);
    assert(board.scsi.targets[0].attached && board.scsi.targets[2].attached);
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x15U, 1U);
    scsi_wd33c93_write_port(&board.scsi, MERLIN_SCSI_POLL_WRITE_PMA + 0x18U, 0x06U); /* SELECT_WITH_ATN */
    assert(board.scsi.regs[0x17] == 0x42U); /* SELECT_TIMEOUT */

    scsi_wd33c93_detach_all(&board.scsi);
    remove(p0);
    remove(p1);
    remove(p2);
    printf("PASS: test_scsi_lun_filtering_multidisk_and_detach\n");
}

static void wd_port_write_reg(Wd33c93Scsi *scsi, uint8_t reg, uint8_t val) {
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_POLL_WRITE_PMA + reg, val);
    (void)scsi_wd33c93_read_port(scsi, MERLIN_SCSI_POLL_WRITE_PMA + reg);
}

static uint8_t wd_port_read_reg(Wd33c93Scsi *scsi, uint8_t reg) {
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_POLL_READ_PMA + reg, 0U);
    return (uint8_t)(scsi_wd33c93_read_port(scsi, MERLIN_SCSI_POLL_READ_PMA + reg) & 0xFFU);
}

static void wd_port_set_xfer_count(Wd33c93Scsi *scsi, uint32_t count) {
    wd_port_write_reg(scsi, 0x12U, (uint8_t)((count >> 16) & 0xFFU));
    wd_port_write_reg(scsi, 0x13U, (uint8_t)((count >> 8) & 0xFFU));
    wd_port_write_reg(scsi, 0x14U, (uint8_t)(count & 0xFFU));
}

static uint32_t wd_port_get_xfer_count(Wd33c93Scsi *scsi) {
    uint32_t b2 = wd_port_read_reg(scsi, 0x12U);
    uint32_t b1 = wd_port_read_reg(scsi, 0x13U);
    uint32_t b0 = wd_port_read_reg(scsi, 0x14U);
    return (b2 << 16) | (b1 << 8) | b0;
}

static void wd_port_write_cdb6(Wd33c93Scsi *scsi, const uint8_t cdb[6]) {
    for (uint8_t i = 0U; i < 6U; i++) {
        wd_port_write_reg(scsi, (uint8_t)(0x03U + i), cdb[i]);
    }
    for (uint8_t i = 6U; i < 12U; i++) {
        wd_port_write_reg(scsi, (uint8_t)(0x03U + i), 0U);
    }
}

static void wd_port_write_cdb10(Wd33c93Scsi *scsi, const uint8_t cdb[10]) {
    for (uint8_t i = 0U; i < 10U; i++) {
        wd_port_write_reg(scsi, (uint8_t)(0x03U + i), cdb[i]);
    }
    wd_port_write_reg(scsi, 0x0DU, 0U);
    wd_port_write_reg(scsi, 0x0EU, 0U);
}

static void wd_fill_sram_bytes(IvoryWord *io_sram, uint32_t word_base,
                               const uint8_t *src, uint32_t nbytes) {
    for (uint32_t off = 0U; off < nbytes; off += 4U) {
        uint32_t packed = 0U;
        for (uint32_t lane = 0U; lane < 4U && (off + lane) < nbytes; lane++) {
            packed |= ((uint32_t)src[off + lane]) << (lane * 8U);
        }
        io_sram[word_base + (off >> 2)] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, packed);
    }
}

static void wd_verify_sram_bytes(const IvoryWord *io_sram, uint32_t word_base,
                                 const uint8_t *expected, uint32_t nbytes) {
    for (uint32_t off = 0U; off < nbytes; off += 4U) {
        IvoryWord sw = io_sram[word_base + (off >> 2)];
        assert(sw.q.data_type == DTP_FIXNUM);
        for (uint32_t lane = 0U; lane < 4U && (off + lane) < nbytes; lane++) {
            uint8_t got = (uint8_t)((sw.q.pointer >> (lane * 8U)) & 0xFFU);
            assert(got == expected[off + lane]);
        }
    }
}

static void write_simh_tap_u32(FILE *fp, uint32_t val) {
    uint8_t le[4];
    le[0] = (uint8_t)(val & 0xFFU);
    le[1] = (uint8_t)((val >> 8) & 0xFFU);
    le[2] = (uint8_t)((val >> 16) & 0xFFU);
    le[3] = (uint8_t)((val >> 24) & 0xFFU);
    assert(fwrite(le, 1U, 4U, fp) == 4U);
}

static void write_simh_tap_record(FILE *fp, const uint8_t *data, uint32_t len) {
    write_simh_tap_u32(fp, len);
    if (len > 0U) {
        assert(fwrite(data, 1U, len, fp) == len);
        if ((len & 1U) != 0U) {
            uint8_t pad = 0U;
            assert(fwrite(&pad, 1U, 1U, fp) == 1U);
        }
    }
    write_simh_tap_u32(fp, len);
}

static void wd_dma_begin_chunk(Wd33c93Scsi *scsi, uint32_t ctrl_val) {
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_CTRL_PMA, 0xB7U);
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_DMA_COUNTER_PMA, 0U);
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_CTRL_PMA, ctrl_val);
}

static void wd_dma_expect_disconnect(Wd33c93Scsi *scsi, IvoryWord *io_sram) {
    /* With EDI==0, reading 0x16 immediately promoted queued 0x85 DISCONNECT into WD_REG_STATUS */
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_CTRL_PMA, 0xB7U);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->pending_disconnect == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x85U);
}

static void wd_dma_read_10_multichunk(Wd33c93Scsi *scsi, IvoryWord *io_sram,
                                      uint8_t target_id, uint32_t lba, uint16_t blocks,
                                      const uint32_t *chunks, uint32_t num_chunks,
                                      const uint8_t *expected) {
    uint32_t done = 0U;
    for (uint32_t c = 0U; c < num_chunks; c++) {
        uint32_t chunk = chunks[c];
        memset(&io_sram[0x5000U], 0, MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
        wd_dma_begin_chunk(scsi, 0x37U);
        wd_port_set_xfer_count(scsi, chunk);

        if (c == 0U) {
            uint8_t cdb[10] = {
                0x28U, 0x00U,
                (uint8_t)((lba >> 24) & 0xFFU),
                (uint8_t)((lba >> 16) & 0xFFU),
                (uint8_t)((lba >> 8) & 0xFFU),
                (uint8_t)(lba & 0xFFU),
                0x00U,
                (uint8_t)((blocks >> 8) & 0xFFU),
                (uint8_t)(blocks & 0xFFU),
                0x00U
            };
            wd_port_write_reg(scsi, 0x15U, (uint8_t)(0x40U | (target_id & 0x07U)));
            wd_port_write_reg(scsi, 0x0FU, 0x00U);
            wd_port_write_reg(scsi, 0x10U, 0x00U);
            wd_port_write_cdb10(scsi, cdb);
            wd_port_write_reg(scsi, 0x18U, 0x08U); /* SELECT_ATN_AND_XFER */
        } else {
            /* Mimic Genera's scsi-transfer-reconnect: low 3 bits of DEST_ID zeroed */
            wd_port_write_reg(scsi, 0x15U, 0x40U);
            wd_port_write_reg(scsi, 0x10U, 0x45U);
            wd_port_write_reg(scsi, 0x18U, 0x09U); /* SELECT_NO_ATN_AND_XFER */
        }

        assert(scsi->dma_pending == true);
        scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
        assert(scsi->dma_pending == false);
        assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);

        if ((c + 1U) < num_chunks) {
            assert(wd_port_read_reg(scsi, 0x17U) == 0x49U); /* WD_STAT_PAUSED_DATA_IN (0x49) */
            assert(wd_port_read_reg(scsi, 0x10U) == 0x46U); /* CMD_PHASE = 0x46 */
            assert(wd_port_get_xfer_count(scsi) == 0U);
            assert(scsi->pending_disconnect == false);
        } else {
            assert(wd_port_read_reg(scsi, 0x17U) == 0x16U); /* WD_STAT_SELECT_XFER_OK */
            assert(wd_port_read_reg(scsi, 0x10U) == 0x60U);
            assert(wd_port_read_reg(scsi, 0x0FU) == 0x00U);
            assert(wd_port_get_xfer_count(scsi) == 0U);
            wd_dma_expect_disconnect(scsi, io_sram);
        }

        wd_verify_sram_bytes(io_sram, 0x5000U, expected + done, chunk);
        done += chunk;
    }
}

static void test_scsi_multichunk_dma(void) {
    char cd_buf[512], disk_buf[512], tap_buf[512];
    const char *cd_path   = resolve_build_artifact("test_merlin_cd64k.iso", cd_buf, sizeof(cd_buf));
    const char *disk_path = resolve_build_artifact("test_merlin_disk96k.img", disk_buf, sizeof(disk_buf));
    const char *tap_path  = resolve_build_artifact("test_merlin_tape64k.tap", tap_buf, sizeof(tap_buf));
    remove(cd_path);
    remove(disk_path);
    remove(tap_path);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    MerlinBoard board;
    merlin_init(&board, true);
    board.io_sram = io_sram;
    Wd33c93Scsi *scsi = &board.scsi;

    /* Configure Merlin 32 KiB SCSI DMA ring (start=5, wrap=7 -> 0x5000..0x6FFF) and DMA mode */
    scsi_wd33c93_write_port(scsi, MERLIN_SCSI_START_WRAP_PMA, 0x3DU);
    wd_port_write_reg(scsi, 0x01U, 0x85U);

    /*
     * 1. 64 KiB CD-ROM READ_10 (32 x 2048 B = 65,536 bytes on target 4, 2 x 32,768 B chunks)
     */
    const uint32_t cd_bytes = 32U * 2048U;
    uint8_t *cd_truth = (uint8_t *)malloc(cd_bytes);
    assert(cd_truth != NULL);
    for (uint32_t s = 0U; s < 32U; s++) {
        for (uint32_t i = 0U; i < 2048U; i++) {
            cd_truth[s * 2048U + i] =
                (uint8_t)(((s + 1U) * 73U + (i * 13U) + (i >> 8)) & 0xFFU);
        }
    }
    FILE *cdfp = fopen(cd_path, "wb");
    assert(cdfp != NULL);
    assert(fwrite(cd_truth, 1U, cd_bytes, cdfp) == cd_bytes);
    fclose(cdfp);

    assert(scsi_wd33c93_attach_cdrom(scsi, 4U, cd_path) == IVORY_OK);
    static const uint32_t cd_chunks[2] = { 32768U, 32768U };
    wd_dma_read_10_multichunk(scsi, io_sram, 4U, 0U, 32U, cd_chunks, 2U, cd_truth);

    /*
     * 2. 96 KiB Disk READ_10 (75 x 1280 B = 96,000 bytes on target 1 across 3 chunks:
     *    32,768 + 32,768 + 30,464)
     */
    const uint32_t disk_sectors = 80U;
    const uint32_t disk_total_bytes = disk_sectors * 1280U;
    uint8_t *disk_truth = (uint8_t *)malloc(disk_total_bytes);
    assert(disk_truth != NULL);
    for (uint32_t s = 0U; s < disk_sectors; s++) {
        for (uint32_t i = 0U; i < 1280U; i++) {
            disk_truth[s * 1280U + i] =
                (uint8_t)(((s + 3U) * 41U + (i * 7U) + (i >> 7)) & 0xFFU);
        }
    }
    FILE *dfp = fopen(disk_path, "wb");
    assert(dfp != NULL);
    assert(fwrite(disk_truth, 1U, disk_total_bytes, dfp) == disk_total_bytes);
    fclose(dfp);

    assert(scsi_wd33c93_attach_disk(scsi, 1U, disk_path, false) == IVORY_OK);
    static const uint32_t disk_read_chunks[3] = { 32768U, 32768U, 30464U };
    wd_dma_read_10_multichunk(scsi, io_sram, 1U, 2U, 75U, disk_read_chunks, 3U,
                              disk_truth + (2U * 1280U));

    /*
     * 3. 64 KiB Disk WRITE_10 (50 x 1280 B = 64,000 bytes on target 1 across 2 chunks:
     *    32,768 + 31,232, with DEST_ID = 0x00 on chunk 2 reconnect) + READ_10 verify
     */
    const uint32_t write_bytes = 50U * 1280U;
    uint8_t *write_truth = (uint8_t *)malloc(write_bytes);
    assert(write_truth != NULL);
    for (uint32_t s = 0U; s < 50U; s++) {
        for (uint32_t i = 0U; i < 1280U; i++) {
            write_truth[s * 1280U + i] =
                (uint8_t)((((s + 11U) * 59U) + (i * 3U)) ^ 0xA5U);
        }
    }

    /* Write chunk 1 (32,768 B) */
    wd_fill_sram_bytes(io_sram, 0x5000U, write_truth, 32768U);
    wd_dma_begin_chunk(scsi, 0x77U); /* DMA_DISABLE=0, DMA_TRANSMIT=1 */
    wd_port_set_xfer_count(scsi, 32768U);
    {
        static const uint8_t write_cdb[10] = {
            0x2AU, 0x00U,
            0x00U, 0x00U, 0x00U, 0x04U, /* LBA 4 */
            0x00U,
            0x00U, 50U,                 /* 50 blocks = 64,000 bytes */
            0x00U
        };
        wd_port_write_reg(scsi, 0x15U, 0x01U); /* Target 1, Data-Out */
        wd_port_write_reg(scsi, 0x0FU, 0x00U);
        wd_port_write_reg(scsi, 0x10U, 0x00U);
        wd_port_write_cdb10(scsi, write_cdb);
        wd_port_write_reg(scsi, 0x18U, 0x08U); /* SELECT_ATN_AND_XFER */
    }
    assert(scsi->dma_pending == true);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->dma_pending == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x48U); /* WD_STAT_PAUSED_DATA_OUT (0x48) */
    assert(wd_port_read_reg(scsi, 0x10U) == 0x46U); /* CMD_PHASE = 0x46 */
    assert(wd_port_get_xfer_count(scsi) == 0U);
    assert(scsi->pending_disconnect == false);

    /* Write chunk 2 (31,232 B) with DEST_ID = 0x00 */
    memset(&io_sram[0x5000U], 0, MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    wd_fill_sram_bytes(io_sram, 0x5000U, write_truth + 32768U, 31232U);
    wd_dma_begin_chunk(scsi, 0x77U);
    wd_port_set_xfer_count(scsi, 31232U);
    wd_port_write_reg(scsi, 0x15U, 0x00U); /* low 3 bits zeroed on reconnect */
    wd_port_write_reg(scsi, 0x10U, 0x45U);
    wd_port_write_reg(scsi, 0x18U, 0x09U); /* SELECT_NO_ATN_AND_XFER */
    assert(scsi->dma_pending == true);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->dma_pending == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x16U);
    assert(wd_port_read_reg(scsi, 0x10U) == 0x60U);
    assert(wd_port_read_reg(scsi, 0x0FU) == 0x00U);
    assert(wd_port_get_xfer_count(scsi) == 0U);
    wd_dma_expect_disconnect(scsi, io_sram);

    /* Read back all 64,000 bytes via 2-chunk DMA READ_10 to verify persistence */
    static const uint32_t disk_verify_chunks[2] = { 32768U, 31232U };
    wd_dma_read_10_multichunk(scsi, io_sram, 1U, 4U, 50U, disk_verify_chunks, 2U, write_truth);

    /*
     * 4. 64 KiB Variable-Length Tape READ_6 (65,536-byte SIMH .tap record in
     *    2 x 32,768-byte DMA chunks) + short-record xfer_count residual check
     */
    const uint32_t tape_rec0_len = 65536U;
    const uint32_t tape_rec1_len = 1024U;
    uint8_t *tape_rec0 = (uint8_t *)malloc(tape_rec0_len);
    uint8_t *tape_rec1 = (uint8_t *)malloc(tape_rec1_len);
    assert(tape_rec0 != NULL && tape_rec1 != NULL);
    for (uint32_t i = 0U; i < tape_rec0_len; i++) {
        tape_rec0[i] = (uint8_t)(((i * 17U) + (i >> 9) + 0x2DU) & 0xFFU);
    }
    for (uint32_t i = 0U; i < tape_rec1_len; i++) {
        tape_rec1[i] = (uint8_t)(((i * 9U) ^ 0x6BU) & 0xFFU);
    }
    FILE *tfp = fopen(tap_path, "wb");
    assert(tfp != NULL);
    write_simh_tap_record(tfp, tape_rec0, tape_rec0_len);
    write_simh_tap_record(tfp, tape_rec1, tape_rec1_len);
    write_simh_tap_u32(tfp, 0x00000000U); /* Filemark */
    write_simh_tap_u32(tfp, 0xFFFFFFFFU); /* EOM */
    fclose(tfp);

    assert(scsi_wd33c93_attach_tape(scsi, 5U, tap_path, false) == IVORY_OK);

    /* Chunk 1 of 65,536-byte variable-length tape READ_6 */
    memset(&io_sram[0x5000U], 0, MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    wd_dma_begin_chunk(scsi, 0x37U);
    wd_port_set_xfer_count(scsi, 32768U);
    {
        static const uint8_t tap_cdb6[6] = {
            0x08U, /* READ_6 */
            0x00U, /* FIXED=0 (variable-length) */
            0x01U, 0x00U, 0x00U, /* 65,536 bytes */
            0x00U
        };
        wd_port_write_reg(scsi, 0x15U, 0x45U); /* Target 5, Data-In */
        wd_port_write_reg(scsi, 0x0FU, 0x00U);
        wd_port_write_reg(scsi, 0x10U, 0x00U);
        wd_port_write_cdb6(scsi, tap_cdb6);
        wd_port_write_reg(scsi, 0x18U, 0x08U); /* SELECT_ATN_AND_XFER */
    }
    assert(scsi->dma_pending == true);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->dma_pending == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x49U);
    assert(wd_port_read_reg(scsi, 0x10U) == 0x46U);
    assert(wd_port_get_xfer_count(scsi) == 0U);
    assert(scsi->pending_disconnect == false);
    wd_verify_sram_bytes(io_sram, 0x5000U, tape_rec0, 32768U);

    /* Chunk 2 of 65,536-byte variable-length tape READ_6 */
    memset(&io_sram[0x5000U], 0, MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    wd_dma_begin_chunk(scsi, 0x37U);
    wd_port_set_xfer_count(scsi, 32768U);
    wd_port_write_reg(scsi, 0x15U, 0x40U); /* low 3 bits zeroed on reconnect */
    wd_port_write_reg(scsi, 0x10U, 0x45U);
    wd_port_write_reg(scsi, 0x18U, 0x09U); /* SELECT_NO_ATN_AND_XFER */
    assert(scsi->dma_pending == true);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->dma_pending == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x16U);
    assert(wd_port_read_reg(scsi, 0x10U) == 0x60U);
    assert(wd_port_read_reg(scsi, 0x0FU) == 0x00U);
    assert(wd_port_get_xfer_count(scsi) == 0U);
    wd_dma_expect_disconnect(scsi, io_sram);
    wd_verify_sram_bytes(io_sram, 0x5000U, tape_rec0 + 32768U, 32768U);

    /* Short-record variable-length tape READ_6: request 4096 B, record is 1024 B -> residual 3072 */
    memset(&io_sram[0x5000U], 0, MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    wd_dma_begin_chunk(scsi, 0x37U);
    wd_port_set_xfer_count(scsi, 4096U);
    {
        static const uint8_t short_cdb6[6] = {
            0x08U, /* READ_6 */
            0x00U, /* FIXED=0 */
            0x00U, 0x10U, 0x00U, /* 4096 bytes requested */
            0x00U
        };
        wd_port_write_reg(scsi, 0x15U, 0x45U);
        wd_port_write_reg(scsi, 0x0FU, 0x00U);
        wd_port_write_reg(scsi, 0x10U, 0x00U);
        wd_port_write_cdb6(scsi, short_cdb6);
        wd_port_write_reg(scsi, 0x18U, 0x08U);
    }
    assert(scsi->dma_pending == true);
    scsi_wd33c93_service_dma(scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(scsi->dma_pending == false);
    assert((wd_port_read_reg(scsi, 0x1FU) & 0x80U) != 0U);
    assert(wd_port_read_reg(scsi, 0x17U) == 0x16U);
    assert(wd_port_read_reg(scsi, 0x10U) == 0x60U);
    assert(wd_port_read_reg(scsi, 0x0FU) == 0x02U); /* CHECK_CONDITION (ILI) */
    assert(wd_port_get_xfer_count(scsi) == (4096U - tape_rec1_len));
    wd_dma_expect_disconnect(scsi, io_sram);
    wd_verify_sram_bytes(io_sram, 0x5000U, tape_rec1, tape_rec1_len);

    /* Confirm extended sense ILI=1 and residual=3072 */
    {
        uint8_t sense[18];
        wd_issue_sense(&board, 5U, sense);
        assert(sense[0] == 0xF0U);
        assert(sense[2] == 0x20U);
        uint32_t info = ((uint32_t)sense[3] << 24) | ((uint32_t)sense[4] << 16) |
                        ((uint32_t)sense[5] << 8)  | (uint32_t)sense[6];
        assert(info == (4096U - tape_rec1_len));
    }

    free(tape_rec1);
    free(tape_rec0);
    free(write_truth);
    free(disk_truth);
    free(cd_truth);
    free(io_sram);
    scsi_wd33c93_detach_all(scsi);
    remove(tap_path);
    remove(disk_path);
    remove(cd_path);
    printf("PASS: test_scsi_multichunk_dma\n");
}

static void test_merlin_identity(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    /* Verify initial hardware defaults */
    assert(board.main_serial == 1200U);
    assert(board.main_mfg_days == 3650U);
    assert(board.main_id_flags == 0U);
    assert(board.vme_timeout == UINT32_C(0xFFF5FFF1));

    static const uint8_t custom_mac[6] = { 0x08U, 0x00U, 0x05U, 0x12U, 0x34U, 0x56U };
    MerlinIdentityConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.main_serial       = 12042U;
    cfg.main_mfg_days     = 4000U;
    cfg.io0_serial        = 12043U;
    cfg.io0_part_number   = 170099U;
    cfg.io0_mfg_rev       = 2U;
    cfg.io0_func_rev      = 3U;
    cfg.io0_minor_rev     = 4U;
    cfg.io0_mfg_days      = 4001U;
    cfg.monitor_type      = 1U; /* Sony */
    memcpy(cfg.mac_addr, custom_mac, 6U);
    cfg.eco_reg           = UINT32_C(0x0FF4FF22);
    cfg.rtc_offset_sec    = -1000000;
    cfg.update_rtc_offset = true;

    merlin_set_identity(&board, &cfg);

    /* Verify Main Board fields */
    assert(board.main_serial == 12042U);
    assert(board.main_mfg_days == 4000U);
    assert((board.main_id_flags & 1U) == 1U);

    /* Verify I/O Board 0 ID ROM layout & rotated-byte checksum via MMIO */
    assert(board.io0_id_rom[0] == 0xAAU && board.io0_id_rom[1] == 0x55U &&
           board.io0_id_rom[2] == 0x01U);
    uint32_t part = (uint32_t)board.io0_id_rom[3] |
                    ((uint32_t)board.io0_id_rom[4] << 8) |
                    ((uint32_t)board.io0_id_rom[5] << 16) |
                    ((uint32_t)board.io0_id_rom[6] << 24);
    uint32_t io_ser = (uint32_t)board.io0_id_rom[7] |
                      ((uint32_t)board.io0_id_rom[8] << 8) |
                      ((uint32_t)board.io0_id_rom[9] << 16) |
                      ((uint32_t)board.io0_id_rom[10] << 24);
    uint16_t io_days = (uint16_t)((uint16_t)board.io0_id_rom[14] |
                                  ((uint16_t)board.io0_id_rom[15] << 8));
    assert(part == 170099U);
    assert(io_ser == 12043U);
    assert(board.io0_id_rom[11] == 2U);
    assert(board.io0_id_rom[12] == 3U);
    assert(board.io0_id_rom[13] == 4U);
    assert(io_days == 4001U);
    assert(board.io0_id_rom[22] == 1U);
    assert(board.io0_id_rom[29] == 28U && board.io0_id_rom[30] == 0x00U &&
           board.io0_id_rom[31] == 0xFFU);

    uint32_t sum = 0U;
    IvoryWord w = {0};
    for (uint32_t idx = 0U; idx < 28U; idx++) {
        assert(merlin_io_read(&board, MERLIN_IO0_ID_ROM_BASE_PMA + idx, &w) == IVORY_OK);
        uint32_t b = (w.q.pointer >> 8) & 0xFFU;
        uint32_t rot = idx & 7U;
        uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
        sum = (sum + r) & 0xFFU;
    }
    assert(merlin_io_read(&board, MERLIN_IO0_ID_ROM_BASE_PMA + 28U, &w) == IVORY_OK);
    assert(((w.q.pointer >> 8) & 0xFFU) == sum);

    /* Verify MAC sync across ID ROM, MK48T02 NVRAM, and 82586 Ethernet */
    assert(memcmp(&board.io0_id_rom[16], custom_mac, 6U) == 0);
    assert(memcmp(&board.nvram.ram[0x20U], custom_mac, 6U) == 0);
    assert(memcmp(board.eth.mac_addr, custom_mac, 6U) == 0);
    assert(memcmp(board.eth.ia_addr, custom_mac, 6U) == 0);

    /* Verify ECO register & RTC offset */
    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0x0FF4FF22));
    assert(board.nvram.time_offset_sec == -1000000);

    /* Verify merlin_reset() and merlin_warm_reset() preserve full custom identity
     * (82586 reset preserves burned-in mac_addr while clearing volatile ia_addr) */
    static const uint8_t zero_mac[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
    merlin_reset(&board);
    assert(board.main_serial == 12042U);
    assert(board.main_mfg_days == 4000U);
    assert((board.main_id_flags & 1U) == 1U);
    assert(memcmp(&board.io0_id_rom[16], custom_mac, 6U) == 0);
    assert(memcmp(&board.nvram.ram[0x20U], custom_mac, 6U) == 0);
    assert(memcmp(board.eth.mac_addr, custom_mac, 6U) == 0);
    assert(memcmp(board.eth.ia_addr, zero_mac, 6U) == 0);
    assert(board.vme_timeout == UINT32_C(0x0FF4FF22));
    assert(board.nvram.time_offset_sec == -1000000);

    merlin_warm_reset(&board);
    assert(board.main_serial == 12042U);
    assert(board.main_mfg_days == 4000U);
    assert((board.main_id_flags & 1U) == 1U);
    assert(board.io0_id_rom[22] == 1U);
    assert(board.vme_timeout == UINT32_C(0x0FF4FF22));
    assert(board.nvram.time_offset_sec == -1000000);

    /* Verify update_rtc_offset=false & eco_reg=0 preserve prior RTC offset & ECO reg */
    cfg.eco_reg = 0U;
    cfg.rtc_offset_sec = 999999;
    cfg.update_rtc_offset = false;
    merlin_set_identity(&board, &cfg);
    assert(board.vme_timeout == UINT32_C(0x0FF4FF22));
    assert(board.nvram.time_offset_sec == -1000000);

    printf("PASS: test_merlin_identity\n");
}

static void test_scsi_cdrom_cue_bin(void) {
    char bin_buf[256];
    char cue_buf[256];
    char cue2_buf[256];
    char bad_cue_buf[256];
    const char *bin_path = resolve_build_artifact("test_cdrom_raw.bin", bin_buf, sizeof(bin_buf));
    const char *cue_path = resolve_build_artifact("test_cdrom_raw.cue", cue_buf, sizeof(cue_buf));
    const char *cue2_path = resolve_build_artifact("test_cdrom_pregap.cue", cue2_buf, sizeof(cue2_buf));
    const char *bad_cue_path = resolve_build_artifact("test_cdrom_bad.cue", bad_cue_buf, sizeof(bad_cue_buf));

    /* Write a 20-sector MODE1/2352 raw .bin with valid sync+header and unique 2048B user data */
    static const uint8_t sync[12] = {
        0x00U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U
    };
    {
        FILE *f = fopen(bin_path, "wb");
        assert(f != NULL);
        uint8_t raw[2352];
        for (uint32_t s = 0U; s < 20U; s++) {
            memset(raw, 0xEE, sizeof(raw));
            memcpy(raw, sync, sizeof(sync));
            raw[12] = 0x00U;
            raw[13] = 0x02U;
            raw[14] = (uint8_t)s;
            raw[15] = 0x01U; /* MODE 1 */
            for (uint32_t i = 0U; i < 2048U; i++) {
                raw[16U + i] = (uint8_t)((s * 37U + i) & 0xFFU);
            }
            assert(fwrite(raw, 1U, sizeof(raw), f) == sizeof(raw));
        }
        fclose(f);
    }

    /* 1. Standard MODE1/2352 .cue matching Symbolics CD-ROM dump layout */
    {
        FILE *f = fopen(cue_path, "wb");
        assert(f != NULL);
        fprintf(f, "FILE \"test_cdrom_raw.bin\" BINARY\r\n");
        fprintf(f, "  TRACK 01 MODE1/2352\r\n");
        fprintf(f, "    INDEX 01 00:00:00\r\n");
        fclose(f);
    }

    MerlinBoard board;
    merlin_init(&board, true);
    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);
    board.io_sram = io_sram;
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cue_path) == IVORY_OK);
    assert(board.scsi.targets[4].kind == SCSI_DEV_CDROM);
    assert(board.scsi.targets[4].block_size == 2048U);
    assert(board.scsi.targets[4].backing_stride == 2352U);
    assert(board.scsi.targets[4].backing_data_offset == 16U);
    assert(board.scsi.targets[4].backing_start_lba == 0U);
    assert(board.scsi.targets[4].size_bytes == 20U * 2048U);

    /* READ_CAPACITY -> last_lba=19, blk_sz=2048 */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 8U);
    wd_write_reg(&board, 0x03U, 0x25U);
    for (uint8_t r = 0x04U; r <= 0x0CU; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    uint8_t cap[8];
    for (int i = 0; i < 8; i++) {
        cap[i] = wd_read_reg(&board, 0x19U);
    }
    uint32_t last_lba = ((uint32_t)cap[0] << 24) | ((uint32_t)cap[1] << 16) |
                        ((uint32_t)cap[2] << 8) | (uint32_t)cap[3];
    uint32_t blk_sz = ((uint32_t)cap[4] << 24) | ((uint32_t)cap[5] << 16) |
                      ((uint32_t)cap[6] << 8) | (uint32_t)cap[7];
    assert(last_lba == 19U);
    assert(blk_sz == 2048U);

    /* READ_10 DMA: 2 sectors starting at LBA 16 -> verify exact 2048B user data */
    assert(merlin_io_write(&board, MERLIN_SCSI_START_WRAP_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x3CU)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_DMA_COUNTER_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x200U)) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x37U)) == IVORY_OK);
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, (4096U >> 8) & 0xFFU);
    wd_write_reg(&board, 0x14U, 4096U & 0xFFU);
    wd_write_reg(&board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0U);
    wd_write_reg(&board, 0x08U, 16U);   /* LBA 16 */
    wd_write_reg(&board, 0x09U, 0U);
    wd_write_reg(&board, 0x0AU, 0U);
    wd_write_reg(&board, 0x0BU, 2U);    /* 2 sectors = 4096B */
    wd_write_reg(&board, 0x0CU, 0U);
    wd_write_reg(&board, 0x18U, 0x09U);
    assert(board.scsi.dma_pending == true);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (uint32_t sec = 0U; sec < 2U; sec++) {
        for (uint32_t widx = 0U; widx < (2048U / 4U); widx++) {
            uint32_t word = io_sram[0x4200U + sec * 512U + widx].q.pointer;
            uint32_t base = widx * 4U;
            uint32_t s = 16U + sec;
            uint32_t exp = ((uint32_t)((s * 37U + base + 0U) & 0xFFU)) |
                           ((uint32_t)((s * 37U + base + 1U) & 0xFFU) << 8) |
                           ((uint32_t)((s * 37U + base + 2U) & 0xFFU) << 16) |
                           ((uint32_t)((s * 37U + base + 3U) & 0xFFU) << 24);
            assert(word == exp);
        }
    }

    /* 2. CUE with non-zero INDEX 01 pregap (LBA 2) and Track 02 AUDIO boundary (LBA 12) */
    {
        FILE *f = fopen(cue2_path, "wb");
        assert(f != NULL);
        fprintf(f, "FILE \"test_cdrom_raw.bin\" BINARY\n");
        fprintf(f, "  TRACK 01 MODE1/2352\n");
        fprintf(f, "    INDEX 00 00:00:00\n");
        fprintf(f, "    INDEX 01 00:00:02\n");
        fprintf(f, "  TRACK 02 AUDIO\n");
        fprintf(f, "    INDEX 00 00:00:12\n");
        fclose(f);
    }
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cue2_path) == IVORY_OK);
    assert(board.scsi.targets[4].backing_start_lba == 2U);
    assert(board.scsi.targets[4].size_bytes == 10U * 2048U);
    /* Live CD-ROM swap raises UNIT ATTENTION (0x06/0x28) on the first post-swap command! */
    assert(board.scsi.targets[4].unit_attention == true);
    assert(board.scsi.targets[4].ua_asc == 0x28U);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK); /* PIO */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY -> CHECK_CONDITION (UA) */
    for (uint8_t r = 0x04U; r <= 0x08U; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    {
        uint8_t ua_sense[18];
        wd_issue_sense(&board, 4U, ua_sense);
        assert((ua_sense[2] & 0x0FU) == 0x06U); /* UNIT ATTENTION */
        assert(ua_sense[12] == 0x28U);          /* MEDIUM MAY HAVE CHANGED */
    }
    assert(board.scsi.targets[4].unit_attention == false);

    /* READ_10 logical LBA 0 -> must return raw sector 2 user data */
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
    wd_write_reg(&board, 0x03U, 0x28U);
    for (uint8_t r = 0x04U; r <= 0x0CU; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x0BU, 1U);
    wd_write_reg(&board, 0x18U, 0x09U);
    assert(board.scsi.dma_pending == true);
    scsi_wd33c93_service_dma(&board.scsi, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    {
        uint32_t word0 = io_sram[0x4200U].q.pointer;
        uint32_t exp0 = ((uint32_t)((2U * 37U + 0U) & 0xFFU)) |
                        ((uint32_t)((2U * 37U + 1U) & 0xFFU) << 8) |
                        ((uint32_t)((2U * 37U + 2U) & 0xFFU) << 16) |
                        ((uint32_t)((2U * 37U + 3U) & 0xFFU) << 24);
        assert(word0 == exp0);
    }

    /* 3. Direct raw 2352-byte .bin auto-detection without .cue */
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, bin_path) == IVORY_OK);
    assert(board.scsi.targets[4].backing_stride == 2352U);
    assert(board.scsi.targets[4].backing_data_offset == 16U);
    assert(board.scsi.targets[4].backing_start_lba == 0U);
    assert(board.scsi.targets[4].size_bytes == 20U * 2048U);

    /* 4. Error handling: missing .bin and audio-only .cue */
    {
        FILE *f = fopen(bad_cue_path, "wb");
        assert(f != NULL);
        fprintf(f, "FILE \"nonexistent_disc.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
        fclose(f);
    }
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, bad_cue_path) == IVORY_ERR_IO);

    {
        FILE *f = fopen(bad_cue_path, "wb");
        assert(f != NULL);
        fprintf(f, "FILE \"test_cdrom_raw.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
        fclose(f);
    }
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, bad_cue_path) == IVORY_ERR_IO);

    scsi_wd33c93_detach_all(&board.scsi);
    free(io_sram);
    remove(bin_path);
    remove(cue_path);
    remove(cue2_path);
    remove(bad_cue_path);
    printf("PASS: test_scsi_cdrom_cue_bin\n");
}

static void test_polled_latch_and_scsi_ua_and_empty_tray(void) {
    char cd_buf[256];
    const char *cd_path = resolve_build_artifact("test_ua_cdrom.iso", cd_buf, sizeof(cd_buf));
    FILE *fp = fopen(cd_path, "wb");
    assert(fp != NULL);
    uint8_t blk[2048];
    memset(blk, 0x5A, sizeof(blk));
    for (int i = 0; i < 4; i++) {
        assert(fwrite(blk, 1U, sizeof(blk), fp) == sizeof(blk));
    }
    fclose(fp);

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cd_path) == IVORY_OK);

    /* 1. Shared io0_polled_latch two-step read does NOT double-read WD_REG_STATUS */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY */
    wd_write_reg(&board, 0x18U, 0x08U);
    /* Step 1: write to 0x44017917 performs the single WD_REG_STATUS read (0x16) & latches it */
    assert(merlin_io_write(&board, MERLIN_SCSI_POLL_READ_PMA + 0x17U,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert((board.io0_polled_latch & 0x1FFU) == (0x100U | 0x16U));
    /* Step 2: reading 0x44017000 returns latched 0x16 WITHOUT consuming queued 0x85! */
    IvoryWord w = {0};
    assert(merlin_io_read(&board, MERLIN_DUSCC_WRITE_PMA, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0x16U);
    /* Queued 0x85 must STILL be waiting in WD_REG_STATUS (proving zero double-read!) */
    assert(wd_read_reg(&board, 0x17U) == 0x85U);

    /* 2. SCSI Bus Reset via 0x44015000 <3> = 1 (active-high) -> CD-ROM Unit Attention 0x06/0x29 */
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U | UINT32_C(0x08))) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_SCSI_CTRL_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    assert(board.scsi.targets[4].unit_attention == true);
    assert(board.scsi.targets[4].ua_asc == 0x29U);
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY -> CHECK_CONDITION (UA 0x29) */
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    {
        uint8_t s[18];
        wd_issue_sense(&board, 4U, s);
        assert((s[2] & 0x0FU) == 0x06U && s[12] == 0x29U);
    }

    /* 3. REQUEST SENSE with cdb[4]==0 returns 4 bytes (SCSI-1/2 non-extended sense) */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 4U);
    wd_write_reg(&board, 0x03U, 0x03U); /* REQUEST_SENSE */
    for (uint8_t r = 0x04U; r <= 0x08U; r++) {
        wd_write_reg(&board, r, 0U); /* cdb[4] = 0 */
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    assert(board.scsi.fifo_len == 4U);
    for (int i = 0; i < 4; i++) {
        (void)wd_read_reg(&board, 0x19U);
    }

    /* 4. CD-ROM empty-tray NOT READY (0x02/0x3A) via START_STOP_UNIT eject (LoEj=1, Start=0) */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x03U, 0x1BU); /* START_STOP_UNIT */
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 0x02U); /* LoEj=1, Start=0 -> eject tray */
    wd_write_reg(&board, 0x08U, 0U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    assert(board.scsi.targets[4].tray_empty == true);

    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x03U, 0x00U); /* TEST_UNIT_READY -> NOT READY 0x02/0x3A */
    for (uint8_t r = 0x04U; r <= 0x08U; r++) {
        wd_write_reg(&board, r, 0U);
    }
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x02U);
    assert(wd_read_reg(&board, 0x17U) == 0x85U);
    {
        uint8_t s[18];
        wd_issue_sense(&board, 4U, s);
        assert((s[2] & 0x0FU) == 0x02U && s[12] == 0x3AU); /* NOT READY / MEDIUM NOT PRESENT */
    }

    scsi_wd33c93_detach_all(&board.scsi);
    remove(cd_path);
    printf("PASS: test_polled_latch_and_scsi_ua_and_empty_tray\n");
}

static void setup_mock_mem_for_mw(IvoryMem *mem, IvoryMemBanks *banks, uint32_t mw) {
    memset(mem, 0, sizeof(*mem));
    memset(banks, 0, sizeof(*banks));
    uint32_t split[IVORY_MERLIN_NUM_MEM_BANKS];
    ivory_mem_compute_bank_split(mw * UINT32_C(1048576), split);
    static const uint32_t k_bases[IVORY_MERLIN_NUM_MEM_BANKS] = {
        UINT32_C(0x00000000),
        MERLIN_MEM_BOARD0_BASE_PMA,
        MERLIN_MEM_BOARD1_BASE_PMA,
        MERLIN_MEM_BOARD2_BASE_PMA
    };
    for (uint32_t b = 0U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
        banks->bank[b].base_pma = k_bases[b];
        banks->bank[b].word_count = split[b];
        banks->total_words += (uint64_t)split[b];
    }
    mem->ram_words = split[0];
    mem->banks = banks;
}

static void test_merlin_eco_expansion_synthesis(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    IvoryMem mock_mem;
    IvoryMemBanks mock_banks;
    IvoryWord w = {0};

    /* 1. Automatic RO ECO nibble synthesis: 8 -> 12 -> 16 -> 20 -> 64 -> back to 8 MW */
    const struct {
        uint32_t mw;
        uint32_t expected_eco;
    } cases[] = {
        {  8U, UINT32_C(0xFFF5FFF1) },
        { 12U, UINT32_C(0xFFF5FF11) },
        { 16U, UINT32_C(0xFFF5F111) },
        { 20U, UINT32_C(0xFFF51111) },
        { 64U, UINT32_C(0xFFF51111) },
        {  8U, UINT32_C(0xFFF5FFF1) }
    };

    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup_mock_mem_for_mw(&mock_mem, &mock_banks, cases[i].mw);
        merlin_sync_eco_from_mem(&board, &mock_mem);
        assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == cases[i].expected_eco);

        /* RO register: guest writes to MERLIN_VME_TIMEOUT_PMA must NOT mutate ECO */
        assert(merlin_io_write(&board, MERLIN_VME_TIMEOUT_PMA,
                               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x12345678))) == IVORY_OK);
        assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
        assert(w.q.pointer == cases[i].expected_eco);

        /* Cold and warm resets preserve synthesized expansion ECO nibbles */
        merlin_reset(&board);
        assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
        assert(w.q.pointer == cases[i].expected_eco);
        merlin_warm_reset(&board);
        assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
        assert(w.q.pointer == cases[i].expected_eco);
    }

    /* 2. Explicit :eco override via merlin_set_identity is respected across sync & resets */
    MerlinIdentityConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.eco_reg = UINT32_C(0xFFF52341);
    merlin_set_identity(&board, &cfg);
    assert((board.main_id_flags & MERLIN_ID_FLAG_CUSTOM_ECO) != 0U);
    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0xFFF52341));

    setup_mock_mem_for_mw(&mock_mem, &mock_banks, 20U);
    merlin_sync_eco_from_mem(&board, &mock_mem);
    assert((board.main_id_flags & MERLIN_ID_FLAG_EXP_MEM0) != 0U);
    assert((board.main_id_flags & MERLIN_ID_FLAG_EXP_MEM1) != 0U);
    assert((board.main_id_flags & MERLIN_ID_FLAG_EXP_MEM2) != 0U);
    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0xFFF52341));

    merlin_reset(&board);
    assert(merlin_io_read(&board, MERLIN_VME_TIMEOUT_PMA, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0xFFF52341));

    /* 3. Expansion memory board PMA ranges are never intercepted as Merlin MMIO */
    assert(merlin_io_read(&board, MERLIN_MEM_BOARD0_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_read(&board, MERLIN_MEM_BOARD1_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_read(&board, MERLIN_MEM_BOARD2_BASE_PMA, &w) == IVORY_ERR_BUS_FAULT);
    assert(merlin_io_write(&board, MERLIN_MEM_BOARD0_BASE_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_ERR_BUS_FAULT);

    printf("PASS: test_merlin_eco_expansion_synthesis\n");
}

static uint8_t phase_a_dummy_vme_pending_irq(const void *ctx) {
    return *(const uint8_t *)ctx;
}

static const VmeDeviceOps k_phase_a_vme_ops = {
    .name = "phase_a_irq_probe",
    .pending_irq_mask = phase_a_dummy_vme_pending_irq
};

static void test_phase_a_vme_fastpath_and_irq_cache_coherence(void) {
    MerlinBoard board;
    merlin_init(&board, true);

    /* 1. Empty VME bus IRQ fast path returns 0 immediately */
    assert(board.vme != NULL);
    assert(vme_bus_pending_merlin_irqs(board.vme) == 0U);
    assert(!merlin_high_prio_irq_asserted(&board));
    assert(!merlin_low_prio_irq_asserted(&board));

    /* 2. Cached merlin_{high,low}_prio_irq_asserted coherence across SW IRQ, VME IRQ, mask writes, reset */
    /* Enable VME LP (bit 2), VME HP (bit 3), and SW IRQ (bit 13 = 0x2000) */
    assert(merlin_io_write(&board, MERLIN_IRQ_REG_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x200C))) == IVORY_OK);
    assert(!merlin_high_prio_irq_asserted(&board));
    assert(!merlin_low_prio_irq_asserted(&board));

    /* Register a VME IRQ device asserting IRQ3 (bit 2) and enable VIC ICR3 at local IPL 2 (vme_lp -> HP on Merlin) */
    uint8_t card_irq_mask = 0U;
    uint32_t slot_idx = 0U;
    assert(vme_bus_register(board.vme, UINT32_C(0x20000000), UINT32_C(0x1000),
                            VME_ASPACE_A32, 0x63U, &card_irq_mask, &k_phase_a_vme_ops,
                            &slot_idx) == IVORY_OK);
    assert(merlin_io_write(&board, MERLIN_VME_VIC_ICR3_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x02U)) == IVORY_OK);
    assert(vme_bus_pending_merlin_irqs(board.vme) == 0U);
    assert(!merlin_high_prio_irq_asserted(&board));

    card_irq_mask = (uint8_t)(1U << (3U - 1U));
    assert((vme_bus_pending_merlin_irqs(board.vme) & 0x04U) == 0x04U);
    merlin_refresh_irq_cache(&board);
    assert(merlin_high_prio_irq_asserted(&board));
    assert(!merlin_low_prio_irq_asserted(&board));

    /* Masking ICR3 (bit 7 = 1) must drop cached high-prio IRQ immediately */
    assert(merlin_io_write(&board, MERLIN_VME_VIC_ICR3_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x82U)) == IVORY_OK);
    assert(!merlin_high_prio_irq_asserted(&board));

    /* Unregistering VME device restores empty-bus fast path */
    vme_bus_unregister(board.vme, slot_idx);
    assert(vme_bus_pending_merlin_irqs(board.vme) == 0U);

    /* 3. Disarmed PIT ticking preserves microsecond_clock & doesn't falsely assert timer IRQs */
    IvoryCpu mock_cpu;
    memset(&mock_cpu, 0, sizeof(mock_cpu));
    merlin_tick(&board, &mock_cpu, 1000U);
    assert(mock_cpu.microsecond_clock == 1000U);
    assert(!merlin_high_prio_irq_asserted(&board));
    assert(!merlin_low_prio_irq_asserted(&board));

    /* Reset clears IRQ cache */
    merlin_reset(&board);
    assert(board.irq_active_cached == 0U);
    assert(!merlin_high_prio_irq_asserted(&board));
    assert(!merlin_low_prio_irq_asserted(&board));

    merlin_destroy(&board);
    printf("PASS: test_phase_a_vme_fastpath_and_irq_cache_coherence\n");
}

static void test_scsi_preset_inquiry_ids(void) {
    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    char disk_path[384], cd_path[384];
    snprintf(disk_path, sizeof(disk_path), "%s/ivory_test_maxtor4000s_%u.raw",
             tmp_dir, (unsigned)emu_pid());
    snprintf(cd_path, sizeof(cd_path), "%s/ivory_test_cd_id_%u.iso",
             tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(disk_path);
    (void)emu_unlink_file(cd_path);

    const IvoryDrivePreset *mx = ivory_drive_preset_by_id("maxtor4000s");
    assert(mx != NULL);
    uint64_t disk_bytes = mx->total_pages * IVORY_DRIVE_SECTOR_BYTES;
    FILE *fp = fopen(disk_path, "wb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, disk_bytes - 1U, SEEK_SET) == 0 && fputc(0, fp) != EOF);
    assert(fclose(fp) == 0);

    fp = fopen(cd_path, "wb");
    assert(fp != NULL);
    uint8_t cd_sec[2048] = {0};
    assert(fwrite(cd_sec, 1U, sizeof(cd_sec), fp) == sizeof(cd_sec));
    assert(fclose(fp) == 0);

    MerlinBoard board;
    merlin_init(&board, true);
    assert(scsi_wd33c93_attach_disk(&board.scsi, 0U, disk_path, true) == IVORY_OK);
    assert(scsi_wd33c93_attach_cdrom(&board.scsi, 4U, cd_path) == IVORY_OK);

    /* Target 0: maxtor4000s -> MAXTOR / PANTHER P0-12S / 1.00 */
    wd_write_reg(&board, 0x15U, 0x40U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 36U);
    wd_write_reg(&board, 0x03U, 0x12U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 36U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    uint8_t inq[36];
    for (int i = 0; i < 36; i++) {
        inq[i] = wd_read_reg(&board, 0x19U);
    }
    assert(inq[0] == 0x00U && inq[1] == 0x00U);
    assert(memcmp(&inq[8],  "MAXTOR  ", 8U) == 0);
    assert(memcmp(&inq[16], "PANTHER P0-12S  ", 16U) == 0);
    assert(memcmp(&inq[32], "1.00", 4U) == 0);

    /* Target 4: CD-ROM -> TOSHIBA / CD-ROM XM-3301TA / 0272 */
    wd_write_reg(&board, 0x15U, 0x44U);
    wd_write_reg(&board, 0x12U, 0U);
    wd_write_reg(&board, 0x13U, 0U);
    wd_write_reg(&board, 0x14U, 36U);
    wd_write_reg(&board, 0x03U, 0x12U);
    wd_write_reg(&board, 0x04U, 0U);
    wd_write_reg(&board, 0x05U, 0U);
    wd_write_reg(&board, 0x06U, 0U);
    wd_write_reg(&board, 0x07U, 36U);
    wd_write_reg(&board, 0x18U, 0x08U);
    assert(wd_read_reg(&board, 0x17U) == 0x16U && wd_read_reg(&board, 0x0FU) == 0x00U);
    for (int i = 0; i < 36; i++) {
        inq[i] = wd_read_reg(&board, 0x19U);
    }
    assert(inq[0] == 0x05U && inq[1] == 0x80U);
    assert(memcmp(&inq[8],  IVORY_SCSI_CDROM_VENDOR, 8U) == 0);
    assert(memcmp(&inq[16], IVORY_SCSI_CDROM_PRODUCT, 16U) == 0);
    assert(memcmp(&inq[32], IVORY_SCSI_CDROM_REV, 4U) == 0);

    merlin_destroy(&board);
    (void)emu_unlink_file(disk_path);
    (void)emu_unlink_file(cd_path);
    printf("PASS: test_scsi_preset_inquiry_ids\n");
}

int main(void) {
    test_nvram_and_tod();
    test_timers_and_irq_aggregation();
    test_scsi_registers_and_streaming_disk();
    test_scsi_disk_overlay();
    test_bus_routing_and_faults();
    test_scsi_tape_simh_and_multi_device();
    test_scsi_overlay_export_import();
    test_merlin_cache_control();
    test_dma_fastpath_irq_cache_and_idle_helpers();
    test_scsi_lun_filtering_multidisk_and_detach();
    test_scsi_multichunk_dma();
    test_merlin_identity();
    test_scsi_cdrom_cue_bin();
    test_polled_latch_and_scsi_ua_and_empty_tray();
    test_merlin_eco_expansion_synthesis();
    test_phase_a_vme_fastpath_and_irq_cache_coherence();
    test_scsi_preset_inquiry_ids();
    printf("ALL MERLIN TESTS PASSED\n");
    return 0;
}
