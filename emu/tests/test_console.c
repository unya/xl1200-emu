/*
 * test_console.c — Unit Tests for XL1200 Console HW, DUSCC, DMAC, Video & Headless SDL3
 */

#include "ivory_core_api.h"
#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t polled_duscc_read(Xl1200Console *con, uint8_t reg) {
    console_hw_write(con, MERLIN_DUSCC_READ_PMA + (uint32_t)reg, 0U);
    return (uint8_t)(console_hw_read(con, MERLIN_DUSCC_WRITE_PMA) & 0xFFU);
}

static void polled_duscc_write(Xl1200Console *con, uint8_t reg, uint8_t val) {
    console_hw_write(con, MERLIN_DUSCC_WRITE_PMA + (uint32_t)reg, (uint32_t)val);
    (void)console_hw_read(con, MERLIN_DUSCC_WRITE_PMA);
}

static uint8_t polled_dmac_read(Xl1200Console *con, uint8_t reg) {
    console_hw_write(con, MERLIN_DMAC_READ_PMA + (uint32_t)reg, 0U);
    return (uint8_t)(console_hw_read(con, MERLIN_DUSCC_WRITE_PMA) & 0xFFU);
}

static void polled_dmac_write(Xl1200Console *con, uint8_t reg, uint8_t val) {
    console_hw_write(con, MERLIN_DMAC_WRITE_PMA + (uint32_t)reg, (uint32_t)val);
    (void)console_hw_read(con, MERLIN_DUSCC_WRITE_PMA);
}

static void test_duscc_polled_rw_and_channels(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* Initial GSR (0x1B) must report TXRDY-A (bit 1) and TXRDY-B (bit 5) ready. */
    uint8_t gsr = polled_duscc_read(&con, 0x1BU);
    assert((gsr & 0x22U) == 0x22U);
    assert(con.duscc_poll_ready);

    /* Channel A (bit<5>=0) vs Channel B (bit<5>=1) independent registers (CMR1 = 0x00). */
    polled_duscc_write(&con, 0x00U, 0xA5U);
    polled_duscc_write(&con, 0x20U, 0x5AU);
    assert(polled_duscc_read(&con, 0x00U) == 0xA5U);
    assert(polled_duscc_read(&con, 0x20U) == 0x5AU);

    /* Direct read at MERLIN_DUSCC_READ_PMA + reg matches polled read. */
    assert(console_hw_read(&con, MERLIN_DUSCC_READ_PMA + 0x00U) == 0xA5U);
    assert(console_hw_read(&con, MERLIN_DUSCC_READ_PMA + 0x20U) == 0x5AU);

    /* Shared IVR (0x1E) visible via IVRM (0x3E). */
    polled_duscc_write(&con, 0x1EU, 0x4CU);
    assert(polled_duscc_read(&con, 0x3EU) == 0x4CU);

    /* Serial control register active-low reset (<7>=0) resets DUSCC & DMAC. */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x0040U); /* bit 7 = 0 */
    assert(polled_duscc_read(&con, 0x00U) == 0x00U);
    assert(polled_duscc_read(&con, 0x20U) == 0x00U);
    assert((polled_duscc_read(&con, 0x1BU) & 0x22U) == 0x22U);

    printf("PASS: test_duscc_polled_rw_and_channels\n");
}

static void test_dmac_8237_latching(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* Master clear masks all 4 channels. */
    polled_dmac_write(&con, 0x0DU, 0x00U);
    assert(con.dmac_regs[0x0FU] == 0x0FU);
    assert(!con.dmac_flipflop);

    /* Clear byte pointer, then write 16-bit base addr for Ch.1 (reg 0x02): 0x8420. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x02U, 0x20U);
    polled_dmac_write(&con, 0x02U, 0x84U);
    assert(con.dmac_ch_addr[1] == 0x8420U);

    /* Read back 16-bit base addr via clear-bp + two polled reads. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    uint8_t lo = polled_dmac_read(&con, 0x02U);
    uint8_t hi = polled_dmac_read(&con, 0x02U);
    assert(lo == 0x20U && hi == 0x84U);

    /* Write 16-bit count for Ch.2 (reg 0x05): 0x1234. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x05U, 0x34U);
    polled_dmac_write(&con, 0x05U, 0x12U);
    assert(con.dmac_ch_count[2] == 0x1234U);

    /* Single channel mask set/clear (0x0A) and mode register (0x0B). */
    polled_dmac_write(&con, 0x0AU, 0x01U); /* clear mask on ch 1 */
    assert((con.dmac_regs[0x0FU] & 0x02U) == 0U);
    polled_dmac_write(&con, 0x0AU, 0x05U); /* set mask on ch 1 */
    assert((con.dmac_regs[0x0FU] & 0x02U) == 0x02U);
    polled_dmac_write(&con, 0x0BU, 0x49U);
    assert(con.dmac_regs[0x0BU] == 0x49U);

    printf("PASS: test_dmac_8237_latching\n");
}

static void test_video_ctrl_and_raster_vpos(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* XL1200 monochrome geometry: 1152x896 visible, 64-word (2048-px) HW stride. */
    assert(con.width == XL1200_CONSOLE_WIDTH);
    assert(con.height == XL1200_CONSOLE_HEIGHT);
    assert(con.words_per_line == 64U);

    assert(console_hw_read(&con, MERLIN_VIDEO_CTRL_PMA) == 0x02U); /* enable=1, bow=0 (BOW) */
    assert(!con.speaker_bit);

    /* Set WOB (<0>=1), enable (<1>=1), black (<2>=1), audio (<3>=1). */
    console_hw_write(&con, MERLIN_VIDEO_CTRL_PMA, 0x0FU);
    assert(console_hw_read(&con, MERLIN_VIDEO_CTRL_PMA) == 0x0FU);
    assert(con.speaker_bit);
    assert(con.vram_dirty);

    /* Toggle audio off. */
    console_hw_write(&con, MERLIN_VIDEO_CTRL_PMA, 0x02U);
    assert(!con.speaker_bit);

    /* Vertical raster position toggles cleanly across <9:0> so retrace loops exit. */
    uint32_t v0 = console_hw_read(&con, MERLIN_VIDEO_VPOS_PMA) & 0x3FFU;
    uint32_t v1 = console_hw_read(&con, MERLIN_VIDEO_VPOS_PMA) & 0x3FFU;
    uint32_t v2 = console_hw_read(&con, MERLIN_VIDEO_VPOS_PMA) & 0x3FFU;
    assert(v0 == 0U);
    assert(v1 != 0U);
    assert(v2 == 0U);

    /* Am8158 Video Timing Controller (0x4402D000 data, 0x4402D001 ctrl). */
    static const uint8_t fep_sync[10] = {
        0x38U, 0x0EU, 0x09U, 0x04U, 0x6DU, 0x23U, 0x00U, 0xC0U, 0x00U, 0x00U
    };
    console_hw_write(&con, MERLIN_VIDEO_8158_CTRL_PMA, 0x00U);
    assert(console_hw_read(&con, MERLIN_VIDEO_8158_CTRL_PMA) == 0x00U);
    assert(con.video_8158_idx == 0U);

    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        console_hw_write(&con, MERLIN_VIDEO_8158_DATA_PMA, fep_sync[i]);
    }
    assert(con.video_8158_idx == 10U);
    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        assert(con.video_8158_regs[i] == fep_sync[i]);
    }

    /* Reset index via ctrl write and verify sequential data read-back. */
    console_hw_write(&con, MERLIN_VIDEO_8158_CTRL_PMA, 0x29U);
    assert(console_hw_read(&con, MERLIN_VIDEO_8158_CTRL_PMA) == 0x29U);
    assert(con.video_8158_idx == 0U);
    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        assert(console_hw_read(&con, MERLIN_VIDEO_8158_DATA_PMA) == fep_sync[i]);
    }

    /* Verify wrap-around mod 16 and reset clearing. */
    for (size_t i = 0U; i < 6U; i++) {
        console_hw_write(&con, MERLIN_VIDEO_8158_DATA_PMA, (uint32_t)(0xA0U + i));
    }
    assert(con.video_8158_idx == 0U);
    console_hw_reset(&con);
    assert(con.video_8158_ctrl == 0U);
    assert(con.video_8158_idx == 0U);
    assert(con.video_8158_regs[0] == 0U);

    printf("PASS: test_video_ctrl_and_raster_vpos\n");
}

static void test_slb_packets_and_irq(void) {
    Xl1200Console con;
    console_hw_init(&con, true);
    assert(!con.irq_pending);

    /* Key down, key up, all-keys-up 16-bit SLB packets. */
    console_hw_push_key(&con, 0xC029U); /* %TYPE-KEY-DOWN (4), key 0o51 ('a') */
    console_hw_push_key(&con, 0xD029U); /* %TYPE-KEY-UP (5), key 0o51 ('a') */
    console_hw_push_key(&con, 0xA000U); /* %TYPE-ALL-KEYS-UP (2), shifts=0 */
    assert(con.irq_pending);
    assert(con.kbd_head == 3U);
    assert(con.kbd_tail == 0U);
    assert(con.kbd_queue[0] == 0xC029U);
    assert(con.kbd_queue[1] == 0xD029U);
    assert(con.kbd_queue[2] == 0xA000U);

    /* GSR RXRDY-A bit (0x01) reflects queued SLB wire bytes, and RXFIFO drains them. */
    assert((polled_duscc_read(&con, 0x1BU) & 0x01U) == 0x01U);
    assert(polled_duscc_read(&con, 0x14U) == 0xC0U);
    assert(polled_duscc_read(&con, 0x14U) == 0x29U);
    assert(polled_duscc_read(&con, 0x14U) == 0xD0U);
    assert(polled_duscc_read(&con, 0x14U) == 0x29U);
    assert(polled_duscc_read(&con, 0x14U) == 0xA0U);
    assert(polled_duscc_read(&con, 0x14U) == 0x00U);
    assert((polled_duscc_read(&con, 0x1BU) & 0x01U) == 0x00U);

    /* Clear IRQ via serial control bit <6> active-low. */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x0080U);
    assert(!con.irq_pending);

    /* Mouse button press (Left=bit 0 -> bit-reversed <10:8> = 0b100 = 4) + motion (+1, -1). */
    console_hw_push_mouse(&con, 1, -1, 0x01U);
    assert(con.irq_pending);
    assert(con.mouse_buttons == 0x01U);
    assert(con.mouse_dx == 1);
    assert(con.mouse_dy == -1);
    assert(con.kbd_head == 5U);

    uint16_t sw_pkt = con.kbd_queue[3];
    assert(((sw_pkt >> 12) & 0x07U) == 0U);   /* %TYPE-MOUSE-SWITCH */
    assert(((sw_pkt >> 8) & 0x07U) == 0x04U); /* bit-reversed Left=0x01 -> 0x04 */

    uint16_t mv_pkt = con.kbd_queue[4];
    assert(((mv_pkt >> 12) & 0x07U) == 1U);   /* %TYPE-MOUSE-MOVE */
    assert(((mv_pkt >> 10) & 0x03U) == 1U);   /* dx = +1 -> 1 */
    assert(((mv_pkt >> 8) & 0x03U) == 2U);    /* dy = -1 -> 2 */

    /* Mouse packets are 1-byte SLB wire commands (0x84, 0x96). */
    assert(polled_duscc_read(&con, 0x14U) == 0x84U);
    assert(polled_duscc_read(&con, 0x14U) == 0x96U);
    assert((polled_duscc_read(&con, 0x1BU) & 0x01U) == 0x00U);

    printf("PASS: test_slb_packets_and_irq\n");
}

static void test_slb_ascii_named_keys_and_dma(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* Unshifted lowercase 'a' -> 0o51 (0x29): KEY_DOWN + KEY_UP. */
    assert(console_hw_push_ascii(&con, 'a'));
    assert(con.kbd_head == 2U);
    assert(con.kbd_queue[0] == 0xC029U);
    assert(con.kbd_queue[1] == 0xD029U);

    /* Shifted uppercase 'A' -> Left-Shift (0o30 = 0x18) wrap around 0o51. */
    assert(console_hw_push_ascii(&con, 'A'));
    assert(con.kbd_head == 6U);
    assert(con.kbd_queue[2] == 0xC018U);
    assert(con.kbd_queue[3] == 0xC029U);
    assert(con.kbd_queue[4] == 0xD029U);
    assert(con.kbd_queue[5] == 0xD018U);

    /* Symbolics unshifted '(' (0o76 = 0x3E) and shifted '[' (0o76 with Shift). */
    assert(console_hw_push_ascii(&con, '('));
    assert(con.kbd_head == 8U);
    assert(con.kbd_queue[6] == 0xC03EU);
    assert(con.kbd_queue[7] == 0xD03EU);

    assert(console_hw_push_ascii(&con, '['));
    assert(con.kbd_head == 12U);
    assert(con.kbd_queue[8] == 0xC018U);
    assert(con.kbd_queue[9] == 0xC03EU);
    assert(con.kbd_queue[10] == 0xD03EU);
    assert(con.kbd_queue[11] == 0xD018U);

    /* Named keys: Return (0o46 = 0x26), Help (0o37 = 0x1F), Abort (0o27 = 0x17). */
    assert(console_hw_push_named_key(&con, "Return", true, true));
    assert(con.kbd_queue[12] == 0xC026U);
    assert(con.kbd_queue[13] == 0xD026U);

    assert(console_hw_push_named_key(&con, "HELP", true, false));
    assert(console_hw_push_named_key(&con, "help", false, true));
    assert(con.kbd_queue[14] == 0xC01FU);
    assert(con.kbd_queue[15] == 0xD01FU);

    assert(console_hw_push_named_key(&con, "Clear-Input", true, true));
    assert(con.kbd_queue[16] == 0xC055U);
    assert(con.kbd_queue[17] == 0xD055U);

    assert(!console_hw_push_named_key(&con, "NoSuchKey", true, true));
    assert(!console_hw_push_ascii(&con, 0x01));

    /* Test 8237 DMAC Ch.0 auto-init RX DMA into Board 0 io_sram at 0x4000 (bank bit 5 = 1). */
    console_hw_reset(&con);
    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Set serial_ctrl bit <5> = 1 (byte base 0x10000 -> word 0x4000), reset/irq inactive. */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ECU);
    /* Program 8237 Ch.0: auto-init write mode (0x54), base addr = 0x0000, count = 0x0003 (4 bytes). */
    polled_dmac_write(&con, 0x0BU, 0x54U);
    assert(con.dmac_ch_mode[0] == 0x54U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x03U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    assert(con.dmac_ch_base_addr[0] == 0x0000U);
    assert(con.dmac_ch_base_count[0] == 0x0003U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */
    assert((con.dmac_mask & 0x01U) == 0U);
    polled_dmac_write(&con, 0x08U, 0x40U); /* DMAC enabled (bit 2 = 0) */

    /*
     * Push Space (0o14 = 0x0C): 4 wire bytes [0xC0, 0x0C, 0xD0, 0x0C].
     * Standard little-endian lane shift = (idx & 3) * 8 (channels.lisp:426-430):
     *   idx 0 (0xC0) -> <7:0>, idx 1 (0x0C) -> <15:8>,
     *   idx 2 (0xD0) -> <23:16>, idx 3 (0x0C) -> <31:24>  =>  0x0CD00CC0!
     */
    assert(console_hw_push_named_key(&con, "Space", true, true));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4000U].q.data_type == DTP_FIXNUM);
    assert(io_sram[0x4000U].q.cdr_code == IVORY_CDR_NEXT);
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x0CD00CC0));
    /* Auto-init reloads base addr (0x0000) and base count (0x0003) on TC! */
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0003U);
    assert((con.dmac_mask & 0x01U) == 0U);
    assert(con.irq_pending);
    /* Auto-init TC also latches DMAC status bit 0; reading clears TC bits <3:0>. */
    assert((con.dmac_status & 0x01U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /* Push 1-byte mouse move (+1, 0 -> 0x94): wraps cleanly to byte 0 (<7:0>), hw_idx = 1. */
    console_hw_push_mouse(&con, 1, 0, 0U);
    /* Before DMA services it, status bit 4 (Ch.0 DREQ) reflects pending rx_fifo data. */
    assert(polled_dmac_read(&con, 0x08U) == 0x10U);
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x0CD00C94));
    assert(con.dmac_ch_addr[0] == 0x0001U);
    assert(con.dmac_ch_count[0] == 0x0002U);
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /*
     * Single-shot Ch.0 DMA hitting TC: latches dmac_status bit 0 (0x01),
     * masks Ch.0, leaves extra queued bytes intact in rx_fifo, and re-arming
     * Ch.0 drains the remaining bytes cleanly.
     */
    io_sram[0x4000U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4001U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    polled_dmac_write(&con, 0x0BU, 0x44U); /* single-shot write mode (auto-init bit 4 = 0) */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x03U); /* 4 bytes to TC */
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */

    /* Queue 8 bytes (shifted 'H': [0xC0, 0x18, 0xC0, 0x23] + [0xD0, 0x23, 0xD0, 0x18]). */
    assert(console_hw_push_ascii(&con, 'H'));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x23C018C0));
    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x00000000)); /* 2nd half still queued */
    assert((con.dmac_mask & 0x01U) == 0x01U); /* Masked on single-shot TC */
    assert((con.dmac_status & 0x01U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x01U); /* TC bit 0 set once */
    assert(polled_dmac_read(&con, 0x08U) == 0x00U); /* Cleared on read */

    /* Re-arm single-shot Ch.0 at byte offset 4, count 3 -> drains remaining 4 bytes. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x04U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x03U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U);
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x18D023D0));
    assert(polled_dmac_read(&con, 0x08U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /*
     * Shifted ASCII 'H' (Shift=0o30=0x18, H=0o43=0x23) over 8-byte auto-init ring:
     * Wire stream must land in exact LE order without byte-pair swapping:
     *   word 0 (bytes 0..3): [0xC0, 0x18, 0xC0, 0x23] => 0x23C018C0
     *   word 1 (bytes 4..7): [0xD0, 0x23, 0xD0, 0x18] => 0x18D023D0
     */
    io_sram[0x4000U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4001U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    polled_dmac_write(&con, 0x0BU, 0x54U); /* Restore auto-init write mode */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x07U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */
    assert(console_hw_push_ascii(&con, 'H'));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x23C018C0));
    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x18D023D0));
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0007U);
    assert(polled_dmac_read(&con, 0x08U) == 0x01U);

    /*
     * Reproduce fep330/rom.dump init order (0xF8001A2A..0xF8001A30):
     *   1. DMAC_REG_MODE (0x0B) = 0x54 (Ch.0 Auto-Init Write)
     *   2. DMAC_REG_MODE (0x0B) = 0x49 (Ch.1)
     *   3. DMAC_REG_TEMP_MASTER_CLR (0x0D) = 0x00
     * Master Clear must preserve dmac_ch_mode[] while masking channels and
     * clearing status/flip-flop, so streaming >2x ring size wraps continuously.
     */
    console_hw_reset(&con);
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ECU); /* bank bit 5 = 1 */
    polled_dmac_write(&con, 0x0BU, 0x54U);
    polled_dmac_write(&con, 0x0BU, 0x49U);
    con.dmac_status = 0x03U;
    con.dmac_flipflop = true;
    polled_dmac_write(&con, 0x0DU, 0x00U); /* Master Clear */
    assert(con.dmac_ch_mode[0] == 0x54U);
    assert(con.dmac_ch_mode[1] == 0x49U);
    assert(con.dmac_mask == 0x0FU);
    assert(con.dmac_status == 0x00U);
    assert(!con.dmac_flipflop);

    /* Program 4-byte ring (base=0, count=3), unmask Ch.0, enable DMAC. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x03U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U);
    polled_dmac_write(&con, 0x08U, 0x40U);

    /* Stream 12 bytes (3 full wraps: Space + 'a' + Return) and confirm continuous auto-init! */
    assert(console_hw_push_named_key(&con, "Space", true, true));
    assert(console_hw_push_ascii(&con, 'a'));
    assert(console_hw_push_named_key(&con, "Return", true, true));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    /* Last 4 bytes (Return = 0o46 = 0x26 -> [0xC0, 0x26, 0xD0, 0x26]) land in io_sram[0x4000]. */
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x26D026C0));
    assert((con.dmac_mask & 0x01U) == 0U);
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0003U);
    assert(con.rx_head == con.rx_tail);
    assert(polled_dmac_read(&con, 0x08U) == 0x01U);

    free(io_sram);
    printf("PASS: test_slb_ascii_named_keys_and_dma\n");
}

static void test_sdl_headless_lifecycle(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    assert(mem.vram != NULL);

    /* Headless open/present/poll/close must be safe no-ops without SDL init. */
    assert(sdl_console_open(&con, "XL1200 Headless Test") == IVORY_OK);
    assert(con.sdl_handle == NULL);
    sdl_console_present(&con, &mem);
    sdl_console_poll_events(&con);
    assert(!con.quit_requested);
    sdl_console_close(&con);

    /* Invalid NULL argument check. */
    assert(sdl_console_open(NULL, "bad") == IVORY_ERR_INVALID_ARG);
    sdl_console_present(NULL, &mem);
    sdl_console_poll_events(NULL);
    sdl_console_close(NULL);

    free(mem.vram);
    printf("PASS: test_sdl_headless_lifecycle\n");
}

static size_t count_color_in_bar(const uint32_t *fb, uint32_t w, uint32_t bar_y,
                                 uint32_t x0, uint32_t x1, uint32_t color) {
    size_t n = 0U;
    for (uint32_t y = bar_y; y < bar_y + XL1200_STATUS_BAR_HEIGHT; y++) {
        for (uint32_t x = x0; x < x1; x++) {
            if (fb[(size_t)y * (size_t)w + (size_t)x] == color) {
                n++;
            }
        }
    }
    return n;
}

static void test_status_led_strip_composition(void) {
    const uint32_t w = XL1200_CONSOLE_WIDTH;
    const uint32_t h_vram = XL1200_CONSOLE_HEIGHT;
    const uint32_t h_total = h_vram + XL1200_STATUS_BAR_HEIGHT;
    const uint32_t cy = h_vram + 14U;

    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    console_hw_init(&board.console, true);
    assert(board.console.status_bar_enabled);
    assert(!board.console.cpu_halted);
    assert(!board.console.cpu_paused);
    assert(board.console.last_scsi_activity == 0U);
    assert(board.console.scsi_led_hold == 0U);

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    mem.board = &board;
    assert(mem.vram != NULL);

    /* Populate distinctive pattern in VRAM and snapshot it to verify immutability. */
    mem.vram[0] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xA5A55A5A));
    mem.vram[64] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000001));
    mem.vram[895U * 64U + 35U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x80000000));

    uint32_t *fb_no_bar = (uint32_t *)calloc((size_t)w * (size_t)h_vram, sizeof(uint32_t));
    uint32_t *fb_with_bar = (uint32_t *)calloc((size_t)w * (size_t)h_total, sizeof(uint32_t));
    assert(fb_no_bar != NULL && fb_with_bar != NULL);

    /* 1. Top 1152x896 VRAM region must be identical at height 896 and 924, and VRAM untouched. */
    sdl_console_compose_frame(&board.console, &mem, fb_no_bar, w, h_vram);
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(memcmp(fb_no_bar, fb_with_bar, (size_t)w * (size_t)h_vram * sizeof(uint32_t)) == 0);
    assert(mem.vram[0].q.pointer == UINT32_C(0xA5A55A5A));
    assert(mem.vram[64].q.pointer == UINT32_C(0x00000001));
    assert(mem.vram[895U * 64U + 35U].q.pointer == UINT32_C(0x80000000));

    /* Panel PWR (x=58) and I/O +12V (x=438) are always lit green; NMI/RST buttons visible. */
    assert(fb_with_bar[(size_t)cy * (size_t)w + 58U] == UINT32_C(0xFF2EE86C));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 438U] == UINT32_C(0xFF2EE86C));
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 90U, 130U, UINT32_C(0xFFD97706)) > 30U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 124U, 164U, UINT32_C(0xFFDC2626)) > 30U);

    /* 2. Main Board LED dot centers: FAULT=218, RUN=274, U1=318, U0=356. */
    board.leds = 0x00U;
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 218U] == UINT32_C(0xFF3D1917));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 274U] == UINT32_C(0xFF163822));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 318U] == UINT32_C(0xFF3D3314));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 356U] == UINT32_C(0xFF3D3314));

    board.leds = 0x08U; /* FAULT red */
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 218U] == UINT32_C(0xFFFF3B30));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 274U] == UINT32_C(0xFF163822));

    board.leds = 0x04U; /* RUN green */
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 218U] == UINT32_C(0xFF3D1917));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 274U] == UINT32_C(0xFF2EE86C));

    board.leds = 0x02U; /* U1 yellow */
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 318U] == UINT32_C(0xFFFFD426));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 356U] == UINT32_C(0xFF3D3314));

    board.leds = 0x01U; /* U0 yellow */
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 318U] == UINT32_C(0xFF3D3314));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 356U] == UINT32_C(0xFFFFD426));

    /* 3. Live Ethernet I/O LEDs (RCV=488, CD=532, XMT=570) + SCSI LED (614). */
    assert(fb_with_bar[(size_t)cy * (size_t)w + 488U] == UINT32_C(0xFF362A14));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 532U] == UINT32_C(0xFF3D1917));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 570U] == UINT32_C(0xFF362A14));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 614U] == UINT32_C(0xFF26A65B));

    board.eth.rx_packets = 1U;
    board.eth.cd_events = 1U;
    board.eth.tx_packets = 1U;
    board.scsi.activity_count = 1U;
    board.scsi.last_was_write = false;
    for (int f = 0; f < 6; f++) {
        sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
        assert(fb_with_bar[(size_t)cy * (size_t)w + 488U] == UINT32_C(0xFFFFB020));
        assert(fb_with_bar[(size_t)cy * (size_t)w + 532U] == UINT32_C(0xFFFF3B30));
        assert(fb_with_bar[(size_t)cy * (size_t)w + 570U] == UINT32_C(0xFFFFB020));
        assert(fb_with_bar[(size_t)cy * (size_t)w + 614U] == UINT32_C(0xFFFFB020));
    }
    /* 7th frame (after 6 held frames) decays Ethernet LEDs off and SCSI back to green. */
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 488U] == UINT32_C(0xFF362A14));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 532U] == UINT32_C(0xFF3D1917));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 570U] == UINT32_C(0xFF362A14));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 614U] == UINT32_C(0xFF26A65B));
    assert(board.console.scsi_led_hold == 0U);
    assert(board.console.eth_rx_hold == 0U);
    assert(board.console.eth_cd_hold == 0U);
    assert(board.console.eth_tx_hold == 0U);

    /* Write activity lights bright orange-amber. */
    board.scsi.activity_count = 2U;
    board.scsi.last_was_write = true;
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(fb_with_bar[(size_t)cy * (size_t)w + 614U] == UINT32_C(0xFFFF8C1A));

    /* 4. Right-side DISK:OVL (cyan), CD (green), PAUSED (amber), and HALT (red) badges. */
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFF38BDF8)) == 0U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFF59E0B)) == 0U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFFF3B30)) == 0U);

    board.scsi.targets[0].attached = true;
    board.scsi.targets[0].overlay_enabled = true;
    board.scsi.targets[4].attached = true;
    board.console.cpu_paused = true;
    board.console.cpu_halted = false;
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFF38BDF8)) > 50U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFF34D399)) > 50U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFF59E0B)) > 200U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFFF3B30)) == 0U);
    assert(mem.vram[0].q.pointer == UINT32_C(0xA5A55A5A));

    /* HALT takes precedence over PAUSED when both are set. */
    board.console.cpu_halted = true;
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFFF3B30)) > 50U);
    assert(count_color_in_bar(fb_with_bar, w, h_vram, 800U, w, UINT32_C(0xFFF59E0B)) == 0U);

    /* console_hw_reset preserves status_bar_enabled while resetting cpu_halted/cpu_paused/scsi. */
    board.console.status_bar_enabled = false;
    console_hw_reset(&board.console);
    assert(!board.console.status_bar_enabled);
    assert(!board.console.cpu_halted);
    assert(!board.console.cpu_paused);
    assert(board.console.last_scsi_activity == 0U);
    assert(board.console.scsi_led_hold == 0U);

    free(fb_no_bar);
    free(fb_with_bar);
    free(mem.vram);
    printf("PASS: test_status_led_strip_composition\n");
}

typedef struct TestSerialMock {
    uint8_t tx_log[2][64];
    size_t  tx_len[2];
    uint8_t rx_feed[2][64];
    size_t  rx_pos[2];
    size_t  rx_len[2];
    uint8_t modem[2];
} TestSerialMock;

static void mock_on_tx(void *ctx, uint8_t ch, uint8_t byte_val) {
    TestSerialMock *m = (TestSerialMock *)ctx;
    if (ch < 2U && m->tx_len[ch] < sizeof(m->tx_log[ch])) {
        m->tx_log[ch][m->tx_len[ch]++] = byte_val;
    }
}

static bool mock_poll_rx(void *ctx, uint8_t ch, uint8_t *out_byte) {
    TestSerialMock *m = (TestSerialMock *)ctx;
    if (ch < 2U && m->rx_pos[ch] < m->rx_len[ch]) {
        *out_byte = m->rx_feed[ch][m->rx_pos[ch]++];
        return true;
    }
    return false;
}

static uint8_t mock_modem_status(void *ctx, uint8_t ch) {
    TestSerialMock *m = (TestSerialMock *)ctx;
    return (ch < 2U) ? m->modem[ch] : 0U;
}

static void test_duscc_ch_b_dmac_ch23_loopback_and_irqs(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    TestSerialMock mock;
    memset(&mock, 0, sizeof(mock));
    mock.modem[1] = 0x0CU; /* DCD + CTS active on Ch. B */
    Xl1200SerialCallbacks cb = {
        .ctx = &mock,
        .on_tx_byte = mock_on_tx,
        .poll_rx_byte = mock_poll_rx,
        .modem_status = mock_modem_status
    };
    console_hw_set_serial_callbacks(&con, &cb);

    /* 1. DUSCC Ch. B local loopback (CMR2<7:6> = 2 -> 0x80) + 8237 DMAC Ch. 3 TX -> Ch. 2 RX. */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ECU); /* bank bit 5 = 1 (+0x10000 -> word 0x4000) */
    polled_duscc_write(&con, 0x21U, 0x90U); /* Ch. B CMR2: local loopback (0x80) + full-single DMA */
    assert((polled_duscc_read(&con, 0x3AU) & 0x0FU) == 0x0CU); /* Live modem status in ICTSR B */

    /* Stage 4 TX bytes ("IVRY" = 0x59525649 LE) at io_sram[0x4200] (byte offset 0x0800). */
    io_sram[0x4200U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x59525649));
    io_sram[0x4201U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);

    /* Program DMAC Ch. 3 (Ch. B TX): addr=0x0800, count=3 (4 bytes), single-shot read mode. */
    polled_dmac_write(&con, 0x0BU, 0x4BU); /* Ch. 3 single inc read */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x06U, 0x00U);
    polled_dmac_write(&con, 0x06U, 0x08U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x07U, 0x03U);
    polled_dmac_write(&con, 0x07U, 0x00U);

    /* Program DMAC Ch. 2 (Ch. B RX): addr=0x0804 (word 0x4201), count=3 (4 bytes), single-shot write. */
    polled_dmac_write(&con, 0x0BU, 0x46U); /* Ch. 2 single inc write */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x04U, 0x04U);
    polled_dmac_write(&con, 0x04U, 0x08U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x05U, 0x03U);
    polled_dmac_write(&con, 0x05U, 0x00U);

    polled_dmac_write(&con, 0x08U, 0x00U); /* DMAC enabled */
    polled_dmac_write(&con, 0x0AU, 0x02U); /* Unmask Ch. 2 */
    polled_dmac_write(&con, 0x0AU, 0x03U); /* Unmask Ch. 3 */

    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    /* Verify loopback landed intact in io_sram[0x4201], TX callback fired, and TC/IRQ latched. */
    assert(io_sram[0x4201U].q.data_type == DTP_FIXNUM);
    assert(io_sram[0x4201U].q.pointer == UINT32_C(0x59525649));
    assert(con.serial_tx_count[1] == 4U);
    assert(con.serial_rx_count[1] == 4U);
    assert(mock.tx_len[1] == 4U && memcmp(mock.tx_log[1], "IVRY", 4U) == 0);
    assert(con.dmac_irq_pending);
    assert(!con.scc_irq_pending);
    assert(con.irq_pending);
    assert(polled_dmac_read(&con, 0x08U) == 0x0CU); /* Ch. 2 (bit 2) + Ch. 3 (bit 3) TC */
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /* Pop TX bytes via host API. */
    uint8_t tb = 0U;
    assert(console_hw_pop_serial_tx(&con, 1U, &tb) && tb == 'I');
    assert(console_hw_pop_serial_tx(&con, 1U, &tb) && tb == 'V');
    assert(console_hw_pop_serial_tx(&con, 1U, &tb) && tb == 'R');
    assert(console_hw_pop_serial_tx(&con, 1U, &tb) && tb == 'Y');
    assert(!console_hw_pop_serial_tx(&con, 1U, &tb));

    /* Clear DMAC IRQ via SERIAL_CTRL_DMAC_IRQ_CLR (bit <6> = 0). */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ACU);
    assert(!con.dmac_irq_pending);
    assert(!con.irq_pending);

    /* 2. IVRM dynamic vector computation & scc_irq_pending separation. */
    polled_duscc_write(&con, 0x1EU, 0x40U); /* IVR = 0x40 */
    polled_duscc_write(&con, 0x1FU, 0x05U); /* ICR: vector-includes-status (0x04) + master-en-B (0x01) */
    polled_duscc_write(&con, 0x3CU, 0x10U); /* Ch. B IER: RXRDY (0x10) */
    assert(!con.scc_irq_pending);

    /* Push Ch. B RX byte via host API -> RXRDY-B (source code 4) -> IVRM = 0x40 | 4 = 0x44! */
    assert(console_hw_push_serial_rx(&con, 1U, 0x5AU));
    assert(con.scc_irq_pending);
    assert(!con.dmac_irq_pending);
    assert(con.irq_pending);
    assert((polled_duscc_read(&con, 0x1BU) & 0x10U) == 0x10U); /* GSR RXRDY-B */
    assert(polled_duscc_read(&con, 0x3EU) == 0x44U);           /* IVRM = IVR + src 4 */

    /* ICR bits-to-modify=<4:2> (bit 3 = 0x08): IVRM = 0x40 | (4 << 2) = 0x50. */
    polled_duscc_write(&con, 0x1FU, 0x0DU);
    assert(polled_duscc_read(&con, 0x3EU) == 0x50U);

    /* Clearing DMAC IRQ must NOT clear scc_irq_pending! */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ACU);
    assert(con.scc_irq_pending);
    assert(con.irq_pending);

    /* Reading Ch. B RXFIFO (0x34) drains byte and deasserts scc_irq_pending. */
    assert(polled_duscc_read(&con, 0x34U) == 0x5AU);
    assert(!con.scc_irq_pending);
    assert(!con.irq_pending);

    /* 3. Host poll_rx_byte callback feeds Ch. B RX during console_hw_service_dma. */
    mock.rx_feed[1][0] = 0xA7U;
    mock.rx_len[1] = 1U;
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(con.scc_irq_pending);
    assert(polled_duscc_read(&con, 0x34U) == 0xA7U);
    assert(!con.scc_irq_pending);

    /* Clear callbacks cleanly. */
    console_hw_set_serial_callbacks(&con, NULL);

    free(io_sram);
    printf("PASS: test_duscc_ch_b_dmac_ch23_loopback_and_irqs\n");
}

static bool test_mock_peek_pma(const IvoryMem *mem, uint32_t pma, IvoryWord *out) {
    if (!mem || !mem->ram || !out || pma >= mem->ram_words) {
        return false;
    }
    *out = mem->ram[pma];
    return true;
}

static bool test_mock_peek_vma(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out,
                               uint32_t *out_pma) {
    if (!cpu || !cpu->mem || !cpu->mem->ram || !out) {
        return false;
    }
    uint32_t pma = vma & UINT32_C(0x07FFFFFF);
    if (pma >= cpu->mem->ram_words) {
        return false;
    }
    *out = cpu->mem->ram[pma];
    if (out_pma) {
        *out_pma = pma;
    }
    return true;
}

static int32_t test_ash_right_10(int64_t v) {
    if (v >= 0) {
        return (int32_t)(v >> 10);
    }
    return (int32_t)(-(((-v) + 1023) >> 10));
}

static void test_guest_scale_one(int32_t *coord, int32_t fep_coord, int32_t *last_fep,
                                 int32_t *speed, const int32_t scale[16], int32_t *frac) {
    int32_t delta = fep_coord - *last_fep;
    *last_fep = fep_coord;
    int32_t sp = *speed;
    if (sp != 0) {
        sp = sp - (int32_t)(((uint32_t)sp >> 4) & UINT32_C(0x07FFFFFF)) - 1;
        if (sp < 0) {
            sp = 0;
        }
    }
    int32_t ad = (delta < 0) ? -delta : delta;
    sp += ad * 4;
    *speed = sp;
    if (delta != 0) {
        int32_t mult = scale[15];
        for (int i = 0; i < 14; i += 2) {
            if (scale[i] > sp) {
                mult = scale[i + 1];
                break;
            }
        }
        int64_t val = (int64_t)(*frac) + (int64_t)mult * (int64_t)delta;
        *frac = (int32_t)(val & 1023);
        *coord += test_ash_right_10(val);
    }
}

static void test_mouse_sync_closed_loop(void) {
    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    console_hw_init(&board.console, true);

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.ram_words = 4096U;
    mem.ram = (IvoryWord *)calloc(mem.ram_words, sizeof(IvoryWord));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.board = &board;
    assert(mem.ram != NULL);

    IvoryCpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = &mem;
    cpu.instr_count = UINT64_C(100000);

    /* Build authentic WIRED-MOUSE layout at PMA 0x0200 with DTP_ONE_Q_FORWARD cells at 0x0400. */
    const uint32_t wm_base = 0x0200U;
    const uint32_t sym_base = 0x0400U;
    const uint32_t x_arr_pma = 0x0500U;
    const uint32_t y_arr_pma = 0x0540U;
    const uint32_t z31 = UINT32_C(0xF8000000);

    const int32_t x_scale_vals[16] = {
        80, 682, INT32_MAX, 1365, 2000, 2000, 2000, 2000,
        2000, 2000, 2000, 2000, 2000, 2000, 2000, 2000
    };
    const int32_t y_scale_vals[16] = {
        80, 614, INT32_MAX, 1228, 2000, 2000, 2000, 2000,
        2000, 2000, 2000, 2000, 2000, 2000, 2000, 2000
    };

    IvoryWord arr_hdr;
    arr_hdr.raw = 0U;
    arr_hdr.array_header.short_length = 16U;
    arr_hdr.array_header.long_prefix_bit = 0U;
    arr_hdr.array_header.byte_packing = 0U;
    arr_hdr.array_header.element_type = IVORY_ARRAY_ELT_FIXNUM;
    arr_hdr.array_header.data_type = DTP_HEADER_I;
    arr_hdr.array_header.header_type = IVORY_HEADER_I_ARRAY;

    mem.ram[x_arr_pma] = arr_hdr;
    mem.ram[y_arr_pma] = arr_hdr;
    for (uint32_t i = 0U; i < 16U; i++) {
        mem.ram[x_arr_pma + 1U + i] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)x_scale_vals[i]);
        mem.ram[y_arr_pma + 1U + i] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)y_scale_vals[i]);
    }

    /* Forwarded symbol cells */
    const uint32_t cell_fep_x = sym_base + 0U;
    const uint32_t cell_fep_y = sym_base + 1U;
    const uint32_t cell_x_pos = sym_base + 2U;
    const uint32_t cell_y_pos = sym_base + 3U;
    const uint32_t cell_x_spd = sym_base + 4U;
    const uint32_t cell_y_spd = sym_base + 5U;
    const uint32_t cell_x_scl = sym_base + 6U;
    const uint32_t cell_y_scl = sym_base + 7U;

    mem.ram[cell_fep_x] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    mem.ram[cell_fep_y] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    mem.ram[cell_x_pos] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100U);
    mem.ram[cell_y_pos] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100U);
    mem.ram[cell_x_spd] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    mem.ram[cell_y_spd] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    mem.ram[cell_x_scl] = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, z31 | x_arr_pma);
    mem.ram[cell_y_scl] = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, z31 | y_arr_pma);

    /* WIRED-MOUSE forwarded slots */
    mem.ram[wm_base + 0U]  = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_fep_x);
    mem.ram[wm_base + 1U]  = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_fep_y);
    mem.ram[wm_base + 4U]  = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_x_pos);
    mem.ram[wm_base + 5U]  = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_y_pos);
    mem.ram[wm_base + 12U] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_x_spd);
    mem.ram[wm_base + 13U] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_y_spd);
    mem.ram[wm_base + 14U] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_x_scl);
    mem.ram[wm_base + 15U] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, z31 | cell_y_scl);

    /* Non-forwarded internal slots + live Genera SI:WIRED-MOUSE screen descriptor words (2048x789) */
    mem.ram[wm_base + 22U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);    /* last-fep-x */
    mem.ram[wm_base + 23U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);    /* last-fep-y */
    mem.ram[wm_base + 25U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);    /* x-fraction */
    mem.ram[wm_base + 26U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);    /* y-fraction */
    mem.ram[wm_base + 28U] = ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, MERLIN_VRAM_BASE_PMA);
    mem.ram[wm_base + 29U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 64U);   /* screen-locations-per-line */
    mem.ram[wm_base + 30U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);    /* screen-buffer-bit-offset */
    mem.ram[wm_base + 31U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2048U); /* screen-width (live Genera) */
    mem.ram[wm_base + 32U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 789U);  /* screen-height (live Genera) */
    mem.ram[wm_base + 33U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U);    /* screen-bits-per-pixel */

    IvoryCoreApi mock_api;
    memset(&mock_api, 0, sizeof(mock_api));
    mock_api.ivory_mem_peek_pma = test_mock_peek_pma;
    mock_api.ivory_mem_peek_vma = test_mock_peek_vma;
    mock_api.console_hw_push_mouse = console_hw_push_mouse;

    Xl1200MouseSync ms;
    mouse_sync_init(&ms, false);

    int32_t gx = -1;
    int32_t gy = -1;
    assert(mouse_sync_get_guest_pos(&ms, &cpu, &board, &mem, &mock_api, &gx, &gy));
    assert(ms.valid && ms.struct_pma == wm_base);
    assert(gx == 100 && gy == 100);

    const int32_t targets[3][2] = { { 731, 419 }, { 730, 420 }, { 0, 0 } };
    uint8_t guest_buttons = 0U;

    for (int t = 0; t < 3; t++) {
        ms.target_x = targets[t][0];
        ms.target_y = targets[t][1];
        ms.pending = true;
        if (t == 0) {
            ms.pending_btn_valid = true;
            ms.pending_buttons = 0x01U; /* Left click deferred until convergence */
        }

        int iters = 0;
        while ((ms.pending || ms.pending_btn_valid) && iters < 64) {
            cpu.instr_count += UINT64_C(25000);
            mouse_sync_step(&ms, &cpu, &board, &mem, &mock_api, NULL);

            /* Simulate guest draining SLB Ch.A RX FIFO + running wired-mouse-handle-motion */
            int32_t fx = mem.ram[cell_fep_x].fixnum.value;
            int32_t fy = mem.ram[cell_fep_y].fixnum.value;
            while (board.console.rx_head != board.console.rx_tail) {
                uint8_t b = polled_duscc_read(&board.console, 0x14U);
                uint8_t ptype = (uint8_t)((b >> 4) & 0x07U);
                if (ptype == 1U) { /* %TYPE-MOUSE-MOVE */
                    uint8_t xm = (uint8_t)((b >> 2) & 0x03U);
                    uint8_t ym = (uint8_t)(b & 0x03U);
                    fx += (xm == 2U) ? -1 : (int32_t)xm;
                    fy += (ym == 2U) ? -1 : (int32_t)ym;
                } else if (ptype == 0U) { /* %TYPE-MOUSE-SWITCH (bit-reversed) */
                    uint8_t rb = (uint8_t)(b & 0x07U);
                    guest_buttons = (uint8_t)(((rb & 0x01U) << 2) | (rb & 0x02U) | ((rb & 0x04U) >> 2));
                    /* Deferred click must only arrive once cursor has reached (731, 419)! */
                    if (t == 0) {
                        assert(mem.ram[cell_x_pos].fixnum.value == 731);
                        assert(mem.ram[cell_y_pos].fixnum.value == 419);
                    }
                }
            }
            mem.ram[cell_fep_x] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)fx);
            mem.ram[cell_fep_y] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)fy);

            int32_t cx = mem.ram[cell_x_pos].fixnum.value;
            int32_t cy = mem.ram[cell_y_pos].fixnum.value;
            int32_t lfx = mem.ram[wm_base + 22U].fixnum.value;
            int32_t lfy = mem.ram[wm_base + 23U].fixnum.value;
            int32_t xsp = mem.ram[cell_x_spd].fixnum.value;
            int32_t ysp = mem.ram[cell_y_spd].fixnum.value;
            int32_t xfr = mem.ram[wm_base + 25U].fixnum.value;
            int32_t yfr = mem.ram[wm_base + 26U].fixnum.value;

            test_guest_scale_one(&cx, fx, &lfx, &xsp, x_scale_vals, &xfr);
            test_guest_scale_one(&cy, fy, &lfy, &ysp, y_scale_vals, &yfr);

            mem.ram[cell_x_pos]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)cx);
            mem.ram[cell_y_pos]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)cy);
            mem.ram[wm_base + 22U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)lfx);
            mem.ram[wm_base + 23U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)lfy);
            mem.ram[cell_x_spd]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)xsp);
            mem.ram[cell_y_spd]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)ysp);
            mem.ram[wm_base + 25U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)xfr);
            mem.ram[wm_base + 26U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)yfr);
            iters++;
        }

        assert(!ms.pending && !ms.pending_btn_valid);
        assert(mouse_sync_get_guest_pos(&ms, &cpu, &board, &mem, &mock_api, &gx, &gy));
        assert(gx == targets[t][0] && gy == targets[t][1]);
        if (t == 0) {
            assert(guest_buttons == 0x01U);
        }
    }
    assert(ms.packets_sent > 0U);

    /*
     * Edge-clamp / stall termination test: simulate Genera clamping tv:mouse-y <= 788
     * while target_y = 850 with a pending right-click (0x04). Must converge in x, stop
     * retrying after 3 zero-progress ticks, clear pending, and deliver the right-click!
     */
    ms.target_x = 400;
    ms.target_y = 850;
    ms.pending = true;
    ms.pending_btn_valid = true;
    ms.pending_buttons = 0x04U;
    ms.stall_count = 0U;
    ms.servo_armed = false;

    int clamp_iters = 0;
    while ((ms.pending || ms.pending_btn_valid) && clamp_iters < 128) {
        cpu.instr_count += UINT64_C(25000);
        mouse_sync_step(&ms, &cpu, &board, &mem, &mock_api, NULL);

        int32_t fx = mem.ram[cell_fep_x].fixnum.value;
        int32_t fy = mem.ram[cell_fep_y].fixnum.value;
        while (board.console.rx_head != board.console.rx_tail) {
            uint8_t b = polled_duscc_read(&board.console, 0x14U);
            uint8_t ptype = (uint8_t)((b >> 4) & 0x07U);
            if (ptype == 1U) {
                uint8_t xm = (uint8_t)((b >> 2) & 0x03U);
                uint8_t ym = (uint8_t)(b & 0x03U);
                fx += (xm == 2U) ? -1 : (int32_t)xm;
                fy += (ym == 2U) ? -1 : (int32_t)ym;
            } else if (ptype == 0U) {
                uint8_t rb = (uint8_t)(b & 0x07U);
                guest_buttons = (uint8_t)(((rb & 0x01U) << 2) | (rb & 0x02U) | ((rb & 0x04U) >> 2));
            }
        }
        mem.ram[cell_fep_x] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)fx);
        mem.ram[cell_fep_y] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)fy);

        int32_t cx = mem.ram[cell_x_pos].fixnum.value;
        int32_t cy = mem.ram[cell_y_pos].fixnum.value;
        int32_t lfx = mem.ram[wm_base + 22U].fixnum.value;
        int32_t lfy = mem.ram[wm_base + 23U].fixnum.value;
        int32_t xsp = mem.ram[cell_x_spd].fixnum.value;
        int32_t ysp = mem.ram[cell_y_spd].fixnum.value;
        int32_t xfr = mem.ram[wm_base + 25U].fixnum.value;
        int32_t yfr = mem.ram[wm_base + 26U].fixnum.value;

        test_guest_scale_one(&cx, fx, &lfx, &xsp, x_scale_vals, &xfr);
        test_guest_scale_one(&cy, fy, &lfy, &ysp, y_scale_vals, &yfr);
        if (cy > 788) {
            cy = 788; /* Simulated sheet/screen boundary clamp */
        }

        mem.ram[cell_x_pos]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)cx);
        mem.ram[cell_y_pos]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)cy);
        mem.ram[wm_base + 22U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)lfx);
        mem.ram[wm_base + 23U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)lfy);
        mem.ram[cell_x_spd]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)xsp);
        mem.ram[cell_y_spd]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)ysp);
        mem.ram[wm_base + 25U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)xfr);
        mem.ram[wm_base + 26U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)yfr);
        clamp_iters++;
    }
    /* Drain final deferred click byte from rx_fifo */
    while (board.console.rx_head != board.console.rx_tail) {
        uint8_t b = polled_duscc_read(&board.console, 0x14U);
        if (((b >> 4) & 0x07U) == 0U) {
            uint8_t rb = (uint8_t)(b & 0x07U);
            guest_buttons = (uint8_t)(((rb & 0x01U) << 2) | (rb & 0x02U) | ((rb & 0x04U) >> 2));
        }
    }
    assert(!ms.pending && !ms.pending_btn_valid && clamp_iters < 128);
    assert(mouse_sync_get_guest_pos(&ms, &cpu, &board, &mem, &mock_api, &gx, &gy));
    assert(gx == 400 && gy == 788);
    assert(guest_buttons == 0x04U);

    free(mem.ram);
    printf("PASS: test_mouse_sync_closed_loop\n");
}

static void test_video_rec_y4m(void) {
    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    console_hw_init(&board.console, true);
    board.leds = 0x05U;

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    mem.board = &board;
    assert(mem.vram != NULL);
    mem.vram[0] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xF0F0F0F0));

    char y4m_path[128];
    snprintf(y4m_path, sizeof(y4m_path), "/tmp/test_console_rec_%ld.y4m", (long)getpid());

    Xl1200VideoRec rec;
    memset(&rec, 0, sizeof(rec));
    assert(video_rec_start(&rec, y4m_path, 10U, &board.console, &mem, UINT32_C(1000000)) == IVORY_OK);
    assert(rec.active);
    assert(rec.fps == 10U);
    assert(rec.width == 1152U && rec.height == 924U);
    assert(rec.frames_written == 1U);

    /* +50 ms (< 100 ms interval): no new frame */
    video_rec_maybe_capture(&rec, &board.console, &mem, UINT32_C(1050000));
    assert(rec.frames_written == 1U);

    /* +100 ms total: 2nd frame */
    video_rec_maybe_capture(&rec, &board.console, &mem, UINT32_C(1100000));
    assert(rec.frames_written == 2U);

    /* +250 ms jump: 2 catch-up frames (frames 3 & 4) */
    video_rec_maybe_capture(&rec, &board.console, &mem, UINT32_C(1350000));
    assert(rec.frames_written == 4U);

    /* Wild jump > 1s: 1 resync frame (frame 5) */
    video_rec_maybe_capture(&rec, &board.console, &mem, UINT32_C(6000000));
    assert(rec.frames_written == 5U);

    /* Stop writes 1 final frame (frame 6) and frees buffers */
    video_rec_stop(&rec, &board.console, &mem);
    assert(!rec.active && rec.fp == NULL && rec.argb_buf == NULL);
    assert(rec.frames_written == 6U);

    /* Verify exact YUV4MPEG2 header, FRAME tags, and byte size */
    FILE *fp = fopen(y4m_path, "rb");
    assert(fp != NULL);
    char hdr[64];
    memset(hdr, 0, sizeof(hdr));
    const char *exp_hdr = "YUV4MPEG2 W1152 H924 F10:1 Ip A1:1 C420mpeg2\n";
    size_t exp_hdr_len = strlen(exp_hdr);
    assert(fread(hdr, 1U, exp_hdr_len, fp) == exp_hdr_len);
    assert(memcmp(hdr, exp_hdr, exp_hdr_len) == 0);

    char ftag[6];
    assert(fread(ftag, 1U, 6U, fp) == 6U);
    assert(memcmp(ftag, "FRAME\n", 6U) == 0);

    assert(fseek(fp, 0, SEEK_END) == 0);
    long fsize = ftell(fp);
    fclose(fp);
    unlink(y4m_path);

    size_t per_frame = 6U + ((size_t)1152U * (size_t)924U * 3U) / 2U;
    size_t exp_size = exp_hdr_len + 6U * per_frame;
    assert(fsize == (long)exp_size);

    free(mem.vram);
    printf("PASS: test_video_rec_y4m\n");
}

int main(void) {
    test_duscc_polled_rw_and_channels();
    test_dmac_8237_latching();
    test_video_ctrl_and_raster_vpos();
    test_slb_packets_and_irq();
    test_slb_ascii_named_keys_and_dma();
    test_sdl_headless_lifecycle();
    test_status_led_strip_composition();
    test_duscc_ch_b_dmac_ch23_loopback_and_irqs();
    test_mouse_sync_closed_loop();
    test_video_rec_y4m();
    printf("ALL CONSOLE TESTS PASSED\n");
    return 0;
}
