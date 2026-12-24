/*
 * SPDX-License-Identifier: MIT
 *
 * test_console.c — Unit Tests for XL1200 Console HW, DUSCC, DMAC, Video & Headless SDL3
 */

#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_shell.h"
#include "ivory_keymap.h"
#include "ivory_ui.h"

#include <SDL3/SDL_scancode.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

_Static_assert(sizeof(MerlinBoard) == 278528U, "MerlinBoard ABI size must stay 278528U");

extern int32_t sdl_console_last_right_badge_left_x(void);
extern void    sdl_console_test_compute_rect(float area_w, float area_h,
                                             uint32_t fb_w, uint32_t fb_h,
                                             Xl1200ScaleMode mode,
                                             float *out_x, float *out_y,
                                             float *out_w, float *out_h);
extern bool    sdl_console_test_apply_crt(Xl1200CrtMode mode, uint32_t *argb,
                                          uint8_t *phosphor, uint32_t width,
                                          uint32_t vram_h);
extern bool    sdl_console_test_release_hotkey_step(Xl1200ReleaseHotkey hk, bool reset,
                                                    uint32_t scancode, bool is_down,
                                                    bool is_repeat, bool mouse_down);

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

    /* XL1200 monochrome geometry: 1152x880 visible, 64-word (2048-px) HW stride. */
    assert(con.width == XL1200_CONSOLE_WIDTH);
    assert(con.height == XL1200_CONSOLE_HEIGHT);
    assert(con.height == 880U);
    assert(con.words_per_line == 64U);

    /* Initial vpos=0 (vertical retrace) sets VIDEO_CTRL<31> on read and flips vpos to 1. */
    assert(console_hw_read(&con, MERLIN_VIDEO_CTRL_PMA) == UINT32_C(0x80000002));
    assert(!con.speaker_bit);

    /* Set WOB (<0>=1), enable (<1>=1), black (<2>=1), audio (<3>=1). vpos=1 -> <31>=0. */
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

    /* Signetics SCN2674 AVDC (0x4402D000 IR data, 0x4402D001 cmd): :80MHZ & :MONITERM -> 1152x880. */
    static const uint8_t fep_sync[10] = {
        0x38U, 0x0EU, 0x09U, 0x04U, 0x6DU, 0x23U, 0x00U, 0xC0U, 0x00U, 0x00U
    };
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x00U);
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x00U);
    assert(console_hw_read(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA) == 0x00U);
    assert(con.video_8158_idx == 0U);

    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        console_hw_write(&con, MERLIN_VIDEO_SCN2674_DATA_PMA, fep_sync[i]);
    }
    assert(con.video_8158_idx == 10U);
    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        assert(con.video_8158_regs[i] == fep_sync[i]);
    }
    assert(con.width == 1152U && con.height == 880U);

    /* Display On (0x29) applies IR0..IR7 and resets IR pointer for read-back. */
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x29U);
    assert(console_hw_read(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA) == 0x29U);
    assert(con.video_8158_idx == 0U);
    for (size_t i = 0U; i < sizeof(fep_sync); i++) {
        assert(console_hw_read(&con, MERLIN_VIDEO_SCN2674_DATA_PMA) == fep_sync[i]);
    }
    assert(con.width == 1152U && con.height == 880U);

    /* SCN2674 0x10|n Load IR Pointer + dynamic raster decode: IR0=0x78(16), IR4=59(60), IR5=39(40) -> 1280x960. */
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x10U); /* IR0 */
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_DATA_PMA, 0x78U);
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x14U); /* IR4 */
    assert(con.video_8158_idx == 4U);
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_DATA_PMA, 59U);   /* IR4 -> active_rows=60 */
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_DATA_PMA, 39U);   /* IR5 -> active_chars=40 */
    console_hw_write(&con, MERLIN_VIDEO_SCN2674_CTRL_PMA, 0x29U);
    assert(con.width == 1280U && con.height == 960U);

    /* Reset restores authentic 1152x880 default and clears SCN2674 regs. */
    console_hw_reset(&con);
    assert(con.video_8158_ctrl == 0U);
    assert(con.video_8158_idx == 0U);
    assert(con.video_8158_regs[0] == 0U);
    assert(con.width == 1152U && con.height == 880U);

    printf("PASS: test_video_ctrl_and_raster_vpos\n");
}

static void test_slb_packets_and_irq(void) {
    Xl1200Console con;
    console_hw_init(&con, true);
    assert(!con.irq_pending);

    /* Key down + key up automatically emits ALL-KEYS-UP (0xA000 -> 0xA0 0x00) on last release. */
    console_hw_push_key(&con, 0xC029U); /* %TYPE-KEY-DOWN (4), key 0o51 ('a') */
    console_hw_push_key(&con, 0xD029U); /* %TYPE-KEY-UP (5), key 0o51 ('a') -> auto 0xA000 */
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

    /* Unshifted lowercase 'a' -> 0o51 (0x29): KEY_DOWN + KEY_UP + auto ALL-KEYS-UP. */
    assert(console_hw_push_ascii(&con, 'a'));
    assert(con.kbd_head == 3U);
    assert(con.kbd_queue[0] == 0xC029U);
    assert(con.kbd_queue[1] == 0xD029U);
    assert(con.kbd_queue[2] == 0xA000U);

    /* Shifted uppercase 'A' -> Left-Shift (0o30 = 0x18) wrap around 0o51 + auto ALL-KEYS-UP. */
    assert(console_hw_push_ascii(&con, 'A'));
    assert(con.kbd_head == 8U);
    assert(con.kbd_queue[3] == 0xC018U);
    assert(con.kbd_queue[4] == 0xC029U);
    assert(con.kbd_queue[5] == 0xD029U);
    assert(con.kbd_queue[6] == 0xD018U);
    assert(con.kbd_queue[7] == 0xA000U);

    /* Symbolics unshifted '(' (0o76 = 0x3E) and shifted '[' (0o76 with Shift). */
    assert(console_hw_push_ascii(&con, '('));
    assert(con.kbd_head == 11U);
    assert(con.kbd_queue[8] == 0xC03EU);
    assert(con.kbd_queue[9] == 0xD03EU);
    assert(con.kbd_queue[10] == 0xA000U);

    assert(console_hw_push_ascii(&con, '['));
    assert(con.kbd_head == 16U);
    assert(con.kbd_queue[11] == 0xC018U);
    assert(con.kbd_queue[12] == 0xC03EU);
    assert(con.kbd_queue[13] == 0xD03EU);
    assert(con.kbd_queue[14] == 0xD018U);
    assert(con.kbd_queue[15] == 0xA000U);

    /* Named keys: Return (0o46 = 0x26), Help (0o37 = 0x1F), Clear-Input (0o125 = 0x55). */
    assert(console_hw_push_named_key(&con, "Return", true, true));
    assert(con.kbd_queue[16] == 0xC026U);
    assert(con.kbd_queue[17] == 0xD026U);
    assert(con.kbd_queue[18] == 0xA000U);

    assert(console_hw_push_named_key(&con, "HELP", true, false));
    assert(console_hw_push_named_key(&con, "help", false, true));
    assert(con.kbd_queue[19] == 0xC01FU);
    assert(con.kbd_queue[20] == 0xD01FU);
    assert(con.kbd_queue[21] == 0xA000U);

    assert(console_hw_push_named_key(&con, "Clear-Input", true, true));
    assert(con.kbd_queue[22] == 0xC055U);
    assert(con.kbd_queue[23] == 0xD055U);
    assert(con.kbd_queue[24] == 0xA000U);

    assert(!console_hw_push_named_key(&con, "NoSuchKey", true, true));
    assert(!console_hw_push_ascii(&con, 0x01));

    /* Test 8237 DMAC Ch.0 auto-init RX DMA into Board 0 io_sram at 0x4000 (bank bit 5 = 1). */
    console_hw_reset(&con);
    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Set serial_ctrl bit <5> = 1 (byte base 0x10000 -> word 0x4000), reset/irq inactive. */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, 0x00ECU);
    /* Program 8237 Ch.0: auto-init write mode (0x54), base addr = 0x0000, count = 0x0005 (6 bytes). */
    polled_dmac_write(&con, 0x0BU, 0x54U);
    assert(con.dmac_ch_mode[0] == 0x54U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x05U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    assert(con.dmac_ch_base_addr[0] == 0x0000U);
    assert(con.dmac_ch_base_count[0] == 0x0005U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */
    assert((con.dmac_mask & 0x01U) == 0U);
    polled_dmac_write(&con, 0x08U, 0x40U); /* DMAC enabled (bit 2 = 0) */

    /*
     * Push Space (0o14 = 0x0C): 6 wire bytes [0xC0, 0x0C, 0xD0, 0x0C, 0xA0, 0x00].
     * Standard little-endian lane shift = (idx & 3) * 8 (channels.lisp:426-430):
     *   word 0 (bytes 0..3): [0xC0, 0x0C, 0xD0, 0x0C] => 0x0CD00CC0
     *   word 1 (bytes 4..5): [0xA0, 0x00]             => 0x000000A0
     */
    assert(console_hw_push_named_key(&con, "Space", true, true));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4000U].q.data_type == DTP_FIXNUM);
    assert(io_sram[0x4000U].q.cdr_code == IVORY_CDR_NEXT);
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x0CD00CC0));
    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x000000A0));
    /* Auto-init reloads base addr (0x0000) and base count (0x0005) on TC! */
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0005U);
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
    assert(con.dmac_ch_count[0] == 0x0004U);
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /*
     * Single-shot Ch.0 DMA hitting TC: latches dmac_status bit 0 (0x01),
     * masks Ch.0, leaves extra queued bytes intact in rx_fifo, and re-arming
     * Ch.0 drains the remaining bytes cleanly.
     */
    io_sram[0x4000U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4001U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4002U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    polled_dmac_write(&con, 0x0BU, 0x44U); /* single-shot write mode (auto-init bit 4 = 0) */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x03U); /* 4 bytes to TC */
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */

    /* Queue 10 bytes (shifted 'H': [0xC0, 0x18, 0xC0, 0x23] + [0xD0, 0x23, 0xD0, 0x18] + [0xA0, 0x00]). */
    assert(console_hw_push_ascii(&con, 'H'));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x23C018C0));
    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x00000000)); /* 2nd half still queued */
    assert((con.dmac_mask & 0x01U) == 0x01U); /* Masked on single-shot TC */
    assert((con.dmac_status & 0x01U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x01U); /* TC bit 0 set once */
    assert(polled_dmac_read(&con, 0x08U) == 0x00U); /* Cleared on read */

    /* Re-arm single-shot Ch.0 at byte offset 4, count 5 (6 bytes) -> drains remaining 6 bytes. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x04U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x05U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U);
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x18D023D0));
    assert(io_sram[0x4002U].q.pointer == UINT32_C(0x000000A0));
    assert(polled_dmac_read(&con, 0x08U) == 0x01U);
    assert(polled_dmac_read(&con, 0x08U) == 0x00U);

    /*
     * Shifted ASCII 'H' (Shift=0o30=0x18, H=0o43=0x23) over 10-byte auto-init ring:
     * Wire stream must land in exact LE order without byte-pair swapping:
     *   word 0 (bytes 0..3): [0xC0, 0x18, 0xC0, 0x23] => 0x23C018C0
     *   word 1 (bytes 4..7): [0xD0, 0x23, 0xD0, 0x18] => 0x18D023D0
     *   word 2 (bytes 8..9): [0xA0, 0x00]             => 0x000000A0
     */
    io_sram[0x4000U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4001U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    io_sram[0x4002U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    polled_dmac_write(&con, 0x0BU, 0x54U); /* Restore auto-init write mode */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x09U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U); /* Unmask Ch.0 */
    assert(console_hw_push_ascii(&con, 'H'));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x23C018C0));
    assert(io_sram[0x4001U].q.pointer == UINT32_C(0x18D023D0));
    assert(io_sram[0x4002U].q.pointer == UINT32_C(0x000000A0));
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0009U);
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

    /* Program 6-byte ring (base=0, count=5), unmask Ch.0, enable DMAC. */
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x00U, 0x00U);
    polled_dmac_write(&con, 0x0CU, 0x00U);
    polled_dmac_write(&con, 0x01U, 0x05U);
    polled_dmac_write(&con, 0x01U, 0x00U);
    polled_dmac_write(&con, 0x0AU, 0x00U);
    polled_dmac_write(&con, 0x08U, 0x40U);

    /* Stream 18 bytes (3 full wraps: Space + 'a' + Return, 6 B each) and confirm continuous auto-init! */
    assert(console_hw_push_named_key(&con, "Space", true, true));
    assert(console_hw_push_ascii(&con, 'a'));
    assert(console_hw_push_named_key(&con, "Return", true, true));
    console_hw_service_dma(&con, io_sram, MERLIN_IO_SRAM_WORDS);

    /* Last 6 bytes (Return = 0o46 = 0x26 -> [0xC0, 0x26, 0xD0, 0x26, 0xA0, 0x00]) land in io_sram[0x4000..4001]. */
    assert(io_sram[0x4000U].q.pointer == UINT32_C(0x26D026C0));
    assert((io_sram[0x4001U].q.pointer & 0xFFFFU) == UINT32_C(0x00A0));
    assert((con.dmac_mask & 0x01U) == 0U);
    assert(con.dmac_ch_addr[0] == 0x0000U);
    assert(con.dmac_ch_count[0] == 0x0005U);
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

    /* Headless open/prepare/flush/present/poll/close must be safe no-ops without SDL init. */
    assert(sdl_console_open(&con, "XL1200 Headless Test") == IVORY_OK);
    assert(con.sdl_handle == NULL);
    assert(!sdl_console_prepare_frame(&con, &mem));
    sdl_console_flush_present(&con, false);
    sdl_console_flush_present(&con, true);
    sdl_console_present(&con, &mem);
    sdl_console_poll_events(&con);
    assert(!con.quit_requested);
    sdl_console_close(&con);

    /* Invalid NULL argument check. */
    assert(sdl_console_open(NULL, "bad") == IVORY_ERR_INVALID_ARG);
    assert(!sdl_console_prepare_frame(NULL, &mem));
    assert(!sdl_console_prepare_frame(&con, NULL));
    sdl_console_flush_present(NULL, true);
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
    assert(board.console.overscan_trim);
    assert(board.console.view_x == XL1200_OVERSCAN_TRIM_X);
    assert(board.console.view_y == XL1200_OVERSCAN_TRIM_Y);
    assert(board.console.view_w == XL1200_OVERSCAN_TRIM_W);
    assert(board.console.view_h == XL1200_OVERSCAN_TRIM_H);
    assert(!board.console.cpu_halted);
    assert(!board.console.cpu_paused);
    assert(board.console.last_scsi_activity == 0U);
    assert(board.console.scsi_led_hold == 0U);

    /* Test full 1152x908 composition first with overscan_trim=false */
    board.console.overscan_trim = false;

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    mem.board = &board;
    assert(mem.vram != NULL);

    /* Populate distinctive pattern in VRAM and snapshot it to verify immutability. */
    mem.vram[0] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xA5A55A5A));
    mem.vram[64] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000001));
    mem.vram[879U * 64U + 35U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x80000000));

    uint32_t *fb_no_bar = (uint32_t *)calloc((size_t)w * (size_t)h_vram, sizeof(uint32_t));
    uint32_t *fb_with_bar = (uint32_t *)calloc((size_t)w * (size_t)h_total, sizeof(uint32_t));
    assert(fb_no_bar != NULL && fb_with_bar != NULL);

    /* 1. Top 1152x880 VRAM region must be identical at height 880 and 908, and VRAM untouched. */
    sdl_console_compose_frame(&board.console, &mem, fb_no_bar, w, h_vram);
    sdl_console_compose_frame(&board.console, &mem, fb_with_bar, w, h_total);
    assert(memcmp(fb_no_bar, fb_with_bar, (size_t)w * (size_t)h_vram * sizeof(uint32_t)) == 0);
    assert(mem.vram[0].q.pointer == UINT32_C(0xA5A55A5A));
    assert(mem.vram[64].q.pointer == UINT32_C(0x00000001));
    assert(mem.vram[879U * 64U + 35U].q.pointer == UINT32_C(0x80000000));

    /* Panel PWR (x=58) and I/O +12V (x=438) are always lit green (passive hardware bezel). */
    assert(fb_with_bar[(size_t)cy * (size_t)w + 58U] == UINT32_C(0xFF2EE86C));
    assert(fb_with_bar[(size_t)cy * (size_t)w + 438U] == UINT32_C(0xFF2EE86C));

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

    /* 5. Overscan-trimmed 1024x874 composition + PAUSE/RESUME, OFF/SURE?, CAP badge. */
    {
        const uint32_t tw = XL1200_OVERSCAN_TRIM_W;
        const uint32_t th_vram = XL1200_OVERSCAN_TRIM_H;
        const uint32_t th_total = th_vram + XL1200_STATUS_BAR_HEIGHT;
        uint32_t *fb_trim = (uint32_t *)calloc((size_t)tw * (size_t)th_total, sizeof(uint32_t));
        assert(fb_trim != NULL);

        board.console.overscan_trim = true;
        board.console.cpu_halted = false;
        board.console.cpu_paused = false;
        board.console.shutdown_armed = false;
        board.console.mouse_captured = false;
        /* Set pixel (TRIM_X, TRIM_Y) in VRAM -> maps to trimmed (0, 0) (BOW: black = 0xFF000000). */
        mem.vram[XL1200_OVERSCAN_TRIM_Y * 64U + (XL1200_OVERSCAN_TRIM_X >> 5)] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                            UINT32_C(1) << (XL1200_OVERSCAN_TRIM_X & 31U));
        sdl_console_compose_frame(&board.console, &mem, fb_trim, tw, th_total);
        assert(fb_trim[0] == UINT32_C(0xFF000000));
        assert(fb_trim[1] == UINT32_C(0xFFFFFFFF));

        /* Passive hardware bezel: PAUSED (amber), CAP (cyan), DISK:OVL (cyan), CD (green) */
        board.console.cpu_paused = true;
        board.console.mouse_captured = true;
        sdl_console_compose_frame(&board.console, &mem, fb_trim, tw, th_total);
        assert(count_color_in_bar(fb_trim, tw, th_vram, 700U, tw, UINT32_C(0xFFF59E0B)) > 200U);
        assert(count_color_in_bar(fb_trim, tw, th_vram, 700U, tw, UINT32_C(0xFF38BDF8)) > 150U);

        /* Multi-drive (2xDISK) + TAPE + NET:USR status badges */
        board.scsi.targets[1].attached = true;
        board.scsi.targets[1].kind = SCSI_DEV_DISK;
        board.scsi.targets[2].attached = true;
        board.scsi.targets[2].kind = SCSI_DEV_TAPE;
        board.eth.backend = ETH_BACKEND_USER;
        board.console.cpu_paused = false;
        board.console.mouse_captured = false;
        sdl_console_compose_frame(&board.console, &mem, fb_trim, tw, th_total);
        assert(count_color_in_bar(fb_trim, tw, th_vram, 700U, tw, UINT32_C(0xFF38BDF8)) > 120U);
        assert(count_color_in_bar(fb_trim, tw, th_vram, 700U, tw, UINT32_C(0xFFF59E0B)) > 40U);
        assert(count_color_in_bar(fb_trim, tw, th_vram, 700U, tw, UINT32_C(0xFF34D399)) > 50U);

        free(fb_trim);
    }

    /* console_hw_reset preserves status_bar_enabled & overscan_trim while resetting halted/paused/scsi. */
    board.console.status_bar_enabled = false;
    board.console.overscan_trim = false;
    console_hw_reset(&board.console);
    assert(!board.console.status_bar_enabled);
    assert(!board.console.overscan_trim);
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

static void verify_y4m_recording(MerlinBoard *board, IvoryMem *mem,
                                 bool overscan_trim, uint32_t exp_w, uint32_t exp_h,
                                 const char *exp_hdr) {
    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    char y4m_path[384];
    snprintf(y4m_path, sizeof(y4m_path), "%s/test_console_rec_%u_%u.y4m",
             tmp_dir, (unsigned)emu_pid(), overscan_trim ? 1U : 0U);

    board->console.overscan_trim = overscan_trim;
    Xl1200VideoRec rec;
    memset(&rec, 0, sizeof(rec));
    assert(video_rec_start(&rec, y4m_path, 10U, &board->console, mem, UINT32_C(1000000)) == IVORY_OK);
    assert(rec.active);
    assert(rec.worker != NULL);
    assert(rec.fps == 10U);
    assert(rec.width == exp_w && rec.height == exp_h);
    assert(rec.frames_written == 1U);

    /* +50 ms (< 100 ms interval): no new frame */
    video_rec_maybe_capture(&rec, &board->console, mem, UINT32_C(1050000));
    assert(rec.frames_written == 1U);

    /* +100 ms total: 2nd frame */
    video_rec_maybe_capture(&rec, &board->console, mem, UINT32_C(1100000));
    assert(rec.frames_written == 2U);

    /* +250 ms jump: 2 catch-up frames (frames 3 & 4) */
    video_rec_maybe_capture(&rec, &board->console, mem, UINT32_C(1350000));
    assert(rec.frames_written == 4U);

    /* Wild jump > 1s: 1 resync frame (frame 5) */
    video_rec_maybe_capture(&rec, &board->console, mem, UINT32_C(6000000));
    assert(rec.frames_written == 5U);

    /* Stop enqueues 1 final frame (frame 6), joins async worker, flushes & frees buffers */
    video_rec_stop(&rec, &board->console, mem);
    assert(!rec.active && rec.fp == NULL && rec.argb_buf == NULL && rec.worker == NULL);
    assert(rec.frames_written == 6U);

    /* Verify exact YUV4MPEG2 header, FRAME tags, and byte size */
    FILE *fp = fopen(y4m_path, "rb");
    assert(fp != NULL);
    char hdr[64];
    memset(hdr, 0, sizeof(hdr));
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

    size_t per_frame = 6U + ((size_t)exp_w * (size_t)exp_h * 3U) / 2U;
    size_t exp_size = exp_hdr_len + 6U * per_frame;
    assert(fsize == (long)exp_size);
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
    mem.vram[34U * 64U + 1U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xA5A55A5A));

    /* Default overscan_trim=true -> 1024x874 */
    verify_y4m_recording(&board, &mem, true, 1024U, 874U,
                         "YUV4MPEG2 W1024 H874 F10:1 Ip A1:1 C420mpeg2\n");

    /* Full overscan_trim=false -> 1152x908 */
    verify_y4m_recording(&board, &mem, false, 1152U, 908U,
                         "YUV4MPEG2 W1152 H908 F10:1 Ip A1:1 C420mpeg2\n");

    /* Y4M + synchronized .wav virtual-clock audio sidecar */
    {
        char tmp_dir[256];
        assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
        char y4m_path[384];
        char wav_path[384];
        snprintf(y4m_path, sizeof(y4m_path), "%s/test_console_rec_wav_%u.y4m",
                 tmp_dir, (unsigned)emu_pid());
        snprintf(wav_path, sizeof(wav_path), "%s/test_console_rec_wav_%u.wav",
                 tmp_dir, (unsigned)emu_pid());
        (void)remove(y4m_path);
        (void)remove(wav_path);

        Xl1200AudioConfig acfg = {
            .enabled = false,
            .headless = true,
            .muted = false,
            .host_volume = 100U
        };
        Xl1200Audio *audio = sdl_audio_create(&acfg);
        assert(audio != NULL);

        board.console.overscan_trim = true;
        Xl1200VideoRec rec;
        memset(&rec, 0, sizeof(rec));
        rec.audio_host = audio;
        rec.record_audio = true;

        assert(video_rec_start(&rec, y4m_path, 10U, &board.console, &mem, UINT32_C(1000000)) == IVORY_OK);
        assert(rec.active && sdl_audio_wav_is_active(audio));
        assert(strcmp(rec.wav_path, wav_path) == 0);

        /* Advance virtual clock by 200 ms -> 9600 PCM samples at 48 kHz */
        video_rec_maybe_capture(&rec, &board.console, &mem, UINT32_C(1200000));
        assert(sdl_audio_wav_samples_written(audio) == 9600U);

        video_rec_stop(&rec, &board.console, &mem);
        assert(!rec.active && !sdl_audio_wav_is_active(audio));

        FILE *wfp = fopen(wav_path, "rb");
        assert(wfp != NULL);
        assert(fseek(wfp, 0, SEEK_END) == 0);
        assert(ftell(wfp) == (long)(44U + 9600U * 2U));
        fclose(wfp);
        unlink(y4m_path);
        unlink(wav_path);
        sdl_audio_destroy(audio);
    }

    free(mem.vram);
    printf("PASS: test_video_rec_y4m\n");
}

static void test_sdl_keyboard_completeness(void) {
    bool seen[0130];
    memset(seen, 0, sizeof(seen));

    for (uint32_t sc = 0U; sc < (uint32_t)SDL_SCANCODE_COUNT; sc++) {
        if (sc == (uint32_t)SDL_SCANCODE_LGUI ||
            sc == (uint32_t)SDL_SCANCODE_RGUI ||
            sc == (uint32_t)SDL_SCANCODE_PRINTSCREEN ||
            sc == (uint32_t)SDL_SCANCODE_NONUSBACKSLASH ||
            sc == (uint32_t)SDL_SCANCODE_F13 ||
            sc == (uint32_t)SDL_SCANCODE_F14 ||
            sc == (uint32_t)SDL_SCANCODE_F15) {
            continue;
        }
        int keynum = sdl_console_scancode_to_symbolics_key(sc);
        if (keynum >= 0) {
            assert(keynum < 0130);
            seen[keynum] = true;
        }
    }

    for (int k = 0; k < 0130; k++) {
        if (!seen[k]) {
            fprintf(stderr, "Missing Symbolics SLB key 0o%03o (%d) without WM-blocked keys\n", k, k);
        }
        assert(seen[k]);
    }

    /* Zephyrus G14 / unified laptop + Realforce core bindings */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_RALT) == 0005);     /* Right-Super */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_RCTRL) == 0016);    /* Right-Hyper */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_LEFT) == 0011);     /* Left-Symbol */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_RIGHT) == 0117);    /* | / } */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_UP) == 0007);       /* Mode-Lock */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_DOWN) == 0026);     /* Repeat */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_HOME) == 0057);     /* Line */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_END) == 0017);      /* End */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_F10) == 0017);      /* End */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_PAGEUP) == 0067);   /* Page */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_PAGEDOWN) == 0006); /* Scroll */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_BACKSPACE) == 0040);/* Rubout */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_DELETE) == 0077);   /* Backspace */

    /* Realforce 104UG-HiPro Nav + Numpad completeness */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_APPLICATION) == 0036); /* Right-Symbol */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_INSERT) == 0117);      /* | / } */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_SCROLLLOCK) == 0007);  /* Mode-Lock */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_PAUSE) == 0026);       /* Repeat */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_DIVIDE) == 0117);   /* | / } */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_MULTIPLY) == 0100); /* ':' */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_MINUS) == 0125);    /* Clear-Input */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_PLUS) == 0026);     /* Repeat */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_ENTER) == 0057);    /* Line */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_0) == 0014);        /* Space */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_PERIOD) == 0077);   /* Backspace */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_1) == 0122);        /* Square */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_2) == 0123);        /* Circle */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_3) == 0124);        /* Triangle */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_4) == 0002);        /* Left-Hyper */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_5) == 0012);        /* Left-Super */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_6) == 0015);        /* Right-Meta */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_7) == 0011);        /* Left-Symbol */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_8) == 0036);        /* Right-Symbol */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_KP_9) == 0004);        /* Right-Control */

    /* WM-reserved/unmapped checks + LGUI/RGUI fallbacks */
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_PRINTSCREEN) == -1);
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_NUMLOCKCLEAR) == -1);
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_LGUI) == 0012);
    assert(sdl_console_scancode_to_symbolics_key((uint32_t)SDL_SCANCODE_RGUI) == 0005);

    printf("PASS: test_sdl_keyboard_completeness (88/88 SLB keys reachable)\n");
}

static void dummy_media_cb(void *ctx, Xl1200MediaOp op, uint8_t target_id, const char *path) {
    (void)ctx;
    (void)op;
    (void)target_id;
    (void)path;
}

static void dummy_keymap_cb(void *ctx, uint32_t profile_id) {
    (void)ctx;
    (void)profile_id;
}

static void dummy_power_reset_cb(void *ctx) {
    (void)ctx;
}

static void test_passive_led_strip_and_overlay_hooks(void) {
    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    console_hw_init(&board.console, true);

    /* 1. Keymap API + UI callbacks + media labels + overlay hook work cleanly headless. */
    assert(sdl_console_get_keymap(&board.console) == (uint32_t)IVORY_KEYMAP_XL1200);
    sdl_console_set_keymap(&board.console, (uint32_t)IVORY_KEYMAP_SUN_TYPE4);
    assert(sdl_console_get_keymap(&board.console) == (uint32_t)IVORY_KEYMAP_SUN_TYPE4);
    /* Invalid profile ID is safely ignored. */
    sdl_console_set_keymap(&board.console, 999U);
    assert(sdl_console_get_keymap(&board.console) == (uint32_t)IVORY_KEYMAP_SUN_TYPE4);
    sdl_console_set_keymap(&board.console, (uint32_t)IVORY_KEYMAP_NXP_DEFAULT);
    assert(sdl_console_get_keymap(&board.console) == (uint32_t)IVORY_KEYMAP_NXP_DEFAULT);
    sdl_console_set_keymap(&board.console, (uint32_t)IVORY_KEYMAP_SUN_TYPE4);

    Xl1200UiCallbacks ui_cb = {
        .ctx = &board,
        .on_media_request = dummy_media_cb,
        .on_keymap_changed = dummy_keymap_cb,
        .on_power_reset = dummy_power_reset_cb,
    };
    sdl_console_set_ui_callbacks(&board.console, &ui_cb);
    sdl_console_set_media_label(&board.console, 4U, "/images/genera-8-3-dist.iso");
    sdl_console_set_media_label(&board.console, 5U, "/images/backup-tape.tap");

    Xl1200UiOverlay empty_ov = { 0 };
    sdl_console_set_overlay(&board.console, &empty_ov);
    assert(!sdl_console_get_vram_rect(&board.console, NULL, NULL, NULL, NULL));

    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    mem.board = &board;
    assert(mem.vram != NULL);

    const uint32_t tw = XL1200_OVERSCAN_TRIM_W;
    const uint32_t th_vram = XL1200_OVERSCAN_TRIM_H;
    const uint32_t th_total = th_vram + XL1200_STATUS_BAR_HEIGHT;
    uint32_t *fb = (uint32_t *)calloc((size_t)tw * (size_t)th_total, sizeof(uint32_t));
    assert(fb != NULL);

    /* 2. Worst-case 1024x874 right-side passive badge layout stays clear of SCSI LED (x~652). */
    board.console.overscan_trim = true;
    board.console.status_bar_enabled = true;
    board.console.cpu_paused = true;
    board.console.cpu_halted = false;
    board.console.mouse_captured = false;
    board.leds = 0x0FU;
    board.eth.backend = ETH_BACKEND_USER;
    board.scsi.targets[0].attached = true;
    board.scsi.targets[0].kind = SCSI_DEV_DISK;
    board.scsi.targets[0].overlay_enabled = true;
    board.scsi.targets[4].attached = false;
    board.scsi.targets[5].attached = true;
    board.scsi.targets[5].kind = SCSI_DEV_TAPE;

    sdl_console_compose_frame(&board.console, &mem, fb, tw, th_total);
    int32_t left_case1 = sdl_console_last_right_badge_left_x();
    assert(left_case1 >= 700);

    /* Worst-case #2: CAP + PAUSED + LED:0xF + NET:USR + TAPE + CD + 7xDISK + KM:SUN4 */
    board.console.mouse_captured = true;
    for (int t = 0; t < 7; t++) {
        if (t == 4) {
            board.scsi.targets[t].attached = true;
            board.scsi.targets[t].kind = SCSI_DEV_CDROM;
        } else if (t == 5) {
            board.scsi.targets[t].attached = true;
            board.scsi.targets[t].kind = SCSI_DEV_TAPE;
        } else {
            board.scsi.targets[t].attached = true;
            board.scsi.targets[t].kind = SCSI_DEV_DISK;
        }
    }
    sdl_console_compose_frame(&board.console, &mem, fb, tw, th_total);
    int32_t left_case2 = sdl_console_last_right_badge_left_x();
    assert(left_case2 >= 700);

    /* 3. Verify VRAM area (rows 0..th_vram-1) is 100% pure monochrome white (zero legacy popovers). */
    for (uint32_t y = 0U; y < th_vram; y++) {
        for (uint32_t x = 0U; x < tw; x++) {
            assert(fb[(size_t)y * (size_t)tw + (size_t)x] == UINT32_C(0xFFFFFFFF));
        }
    }

    sdl_console_set_keymap(&board.console, (uint32_t)IVORY_KEYMAP_XL1200);
    sdl_console_set_media_label(&board.console, 4U, NULL);
    sdl_console_set_media_label(&board.console, 5U, NULL);
    sdl_console_set_ui_callbacks(&board.console, NULL);
    sdl_console_set_overlay(&board.console, NULL);

    free(fb);
    free(mem.vram);
    printf("PASS: test_passive_led_strip_and_overlay_hooks (worst-case badge left_x=%d/%d >= 700)\n",
           left_case1, left_case2);
}

static void test_slb_nmi_chord_detection(void) {
    Xl1200Console con;
    console_hw_init(&con, true);
    assert(!con.kbd_nmi_pending);
    assert(con.kbd_mod_mask == 0U);

    /* Control + Function without Hyper must NOT latch NMI */
    assert(console_hw_push_named_key(&con, "left-control", true, false));
    assert(console_hw_push_named_key(&con, "function", true, true));
    assert(!con.kbd_nmi_pending);
    assert(console_hw_push_named_key(&con, "left-control", false, true));

    /* c-h-Function (Control + Right-Hyper + Function) MUST latch hardware NMI */
    assert(console_hw_push_named_key(&con, "left-control", true, false));
    assert(console_hw_push_named_key(&con, "right-hyper", true, false));
    assert(!con.kbd_nmi_pending);
    assert(console_hw_push_named_key(&con, "function", true, false));
    assert(con.kbd_nmi_pending);
    con.kbd_nmi_pending = false;
    assert(console_hw_push_named_key(&con, "function", false, true));
    assert(!con.kbd_nmi_pending);
    assert(console_hw_push_named_key(&con, "right-hyper", false, true));
    assert(console_hw_push_named_key(&con, "left-control", false, true));
    assert(con.kbd_mod_mask == 0U);

    /* c-m-h-Function (Control + Meta + Hyper + Function) MUST also latch NMI */
    assert(console_hw_push_named_key(&con, "right-control", true, false));
    assert(console_hw_push_named_key(&con, "left-meta", true, false));
    assert(console_hw_push_named_key(&con, "left-hyper", true, false));
    assert(console_hw_push_named_key(&con, "function", true, true));
    assert(con.kbd_nmi_pending);
    con.kbd_nmi_pending = false;

    /* ALL-KEYS-UP clears tracked modifiers so subsequent Function does not latch NMI */
    console_hw_push_key(&con, 0xA000U);
    assert(con.kbd_mod_mask == 0U);
    assert(console_hw_push_named_key(&con, "function", true, true));
    assert(!con.kbd_nmi_pending);

    /* Clearing active-low %%merlin-serial-ctl-nmi-disable bit <2> suppresses NMI */
    console_hw_write(&con, MERLIN_SERIAL_CTRL_PMA, con.serial_ctrl & ~UINT32_C(0x0004));
    assert(console_hw_push_named_key(&con, "left-control", true, false));
    assert(console_hw_push_named_key(&con, "left-hyper", true, false));
    assert(console_hw_push_named_key(&con, "function", true, true));
    assert(!con.kbd_nmi_pending);
    assert(console_hw_push_named_key(&con, "left-hyper", false, true));
    assert(console_hw_push_named_key(&con, "left-control", false, true));

    printf("PASS: test_slb_nmi_chord_detection\n");
}

static void test_slb_command_responder_and_modem_status(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* 1. SLB 0x80 (%CONSOLE-INITIALIZE-CONSOLE) -> subtype 2 status reply (0xB4, 0x06) */
    assert(con.slb_switchpack == 0x06U);
    polled_duscc_write(&con, 0x10U, 0x80U); /* Ch.A TXFIFO */
    assert((polled_duscc_read(&con, 0x1BU) & 0x01U) == 0x01U);
    assert(polled_duscc_read(&con, 0x14U) == 0xB4U);
    assert(polled_duscc_read(&con, 0x14U) == 0x06U);
    assert((polled_duscc_read(&con, 0x1BU) & 0x01U) == 0x00U);

    /* 2. SLB 0x90/0x91 brightness -> subtype 0 reply */
    polled_duscc_write(&con, 0x10U, 0x90U);
    polled_duscc_write(&con, 0x10U, 0x55U);
    assert(con.slb_brightness == 0x55U);
    assert(polled_duscc_read(&con, 0x14U) == 0xB0U);
    assert(polled_duscc_read(&con, 0x14U) == 0x55U);

    polled_duscc_write(&con, 0x10U, 0x91U);
    polled_duscc_write(&con, 0x10U, 0x2AU);
    assert(con.slb_brightness == 0xAAU);
    assert(polled_duscc_read(&con, 0x14U) == 0xB1U);
    assert(polled_duscc_read(&con, 0x14U) == 0x2AU);

    /* 3. SLB 0x92 volume -> masked to 6 bits (val & 0x3F), subtype 1 reply */
    polled_duscc_write(&con, 0x10U, 0x92U);
    polled_duscc_write(&con, 0x10U, 0x75U);
    assert(con.slb_volume == 0x35U);
    assert(polled_duscc_read(&con, 0x14U) == 0xB2U);
    assert(polled_duscc_read(&con, 0x14U) == 0x35U);

    /* 4. SERIAL_CTRL<9:8> RO active-low DSR/RI from serial_cb.modem_status */
    assert((console_hw_read(&con, MERLIN_SERIAL_CTRL_PMA) & 0x0300U) == 0x0300U); /* both deasserted */
    TestSerialMock mock;
    memset(&mock, 0, sizeof(mock));
    Xl1200SerialCallbacks cb = {
        .ctx = &mock,
        .on_tx_byte = mock_on_tx,
        .poll_rx_byte = mock_poll_rx,
        .modem_status = mock_modem_status
    };
    console_hw_set_serial_callbacks(&con, &cb);
    mock.modem[1] = 0x02U; /* DSR asserted -> bit <9> = 0, bit <8> = 1 */
    assert((console_hw_read(&con, MERLIN_SERIAL_CTRL_PMA) & 0x0300U) == 0x0100U);
    mock.modem[1] = 0x01U; /* RI asserted -> bit <9> = 1, bit <8> = 0 */
    assert((console_hw_read(&con, MERLIN_SERIAL_CTRL_PMA) & 0x0300U) == 0x0200U);
    mock.modem[1] = 0x03U; /* Both asserted -> bits <9:8> = 0 */
    assert((console_hw_read(&con, MERLIN_SERIAL_CTRL_PMA) & 0x0300U) == 0x0000U);
    console_hw_set_serial_callbacks(&con, NULL);

    printf("PASS: test_slb_command_responder_and_modem_status\n");
}

typedef struct MockAudioEvent {
    uint64_t guest_us;
    bool     enabled;
    bool     freq_hi;
    uint8_t  slb_vol;
} MockAudioEvent;

typedef struct MockAudioSink {
    uint64_t       now_us;
    bool           use_clock_cb;
    MockAudioEvent events[16];
    size_t         count;
} MockAudioSink;

static void mock_audio_change(void *ctx, uint64_t guest_us,
                              bool enabled, bool freq_hi, uint8_t slb_vol) {
    MockAudioSink *s = (MockAudioSink *)ctx;
    if (s && s->count < 16U) {
        s->events[s->count].guest_us = guest_us;
        s->events[s->count].enabled = enabled;
        s->events[s->count].freq_hi = freq_hi;
        s->events[s->count].slb_vol = slb_vol;
        s->count++;
    }
}

static uint64_t mock_audio_get_guest_us(void *ctx) {
    MockAudioSink *s = (MockAudioSink *)ctx;
    return s ? s->now_us : 0U;
}

static void test_console_audio_callback_and_reset(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    console_hw_init(&board->console, true);

    assert(board->console.slb_volume == XL1200_SLB_VOLUME_DEFAULT);
    assert(!board->console.speaker_bit);
    assert((board->console.audio_flags & XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI) == 0U);

    MockAudioSink sink;
    memset(&sink, 0, sizeof(sink));
    sink.now_us = UINT64_C(123456);

    Xl1200AudioCallback cb = {
        .ctx = &sink,
        .on_audio_change = mock_audio_change,
        .get_guest_us = mock_audio_get_guest_us,
        .board_cookie = 0U
    };
    merlin_set_audio_callback(board, &cb);

    /* 1. VIDEO_CTRL <3>=1, <4>=0 (880 Hz enable) */
    console_hw_write(&board->console, MERLIN_VIDEO_CTRL_PMA, 0x0AU);
    assert(board->console.speaker_bit);
    assert((board->console.audio_flags & XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI) == 0U);
    assert(sink.count == 1U);
    assert(sink.events[0].guest_us == UINT64_C(123456));
    assert(sink.events[0].enabled == true);
    assert(sink.events[0].freq_hi == false);
    assert(sink.events[0].slb_vol == XL1200_SLB_VOLUME_DEFAULT);

    /* 2. Switch pitch VIDEO_CTRL <4>=1 (1320 Hz) while enabled */
    sink.now_us = UINT64_C(200000);
    console_hw_write(&board->console, MERLIN_VIDEO_CTRL_PMA, 0x1AU);
    assert(board->console.speaker_bit);
    assert((board->console.audio_flags & XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI) != 0U);
    assert(sink.count == 2U);
    assert(sink.events[1].guest_us == UINT64_C(200000));
    assert(sink.events[1].enabled == true);
    assert(sink.events[1].freq_hi == true);

    /* 3. SLB 0x92 (%console-set-volume) updates slb_volume (masked to 6 bits) and fires callback */
    sink.now_us = UINT64_C(250000);
    polled_duscc_write(&board->console, 0x10U, 0x92U);
    polled_duscc_write(&board->console, 0x10U, 0x6AU); /* 0x6A & 0x3F = 0x2A (42) */
    assert(board->console.slb_volume == 0x2AU);
    assert(sink.count == 3U);
    assert(sink.events[2].guest_us == UINT64_C(250000));
    assert(sink.events[2].enabled == true);
    assert(sink.events[2].freq_hi == true);
    assert(sink.events[2].slb_vol == 0x2AU);

    /* 4. Reset silences active tone, clears freq_hi, preserves SLB monitor volume, and notifies callback */
    sink.now_us = UINT64_C(300000);
    console_hw_reset(&board->console);
    assert(!board->console.speaker_bit);
    assert((board->console.audio_flags & XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI) == 0U);
    assert(board->console.slb_volume == 0x2AU);
    assert(sink.count == 4U);
    assert(sink.events[3].guest_us == UINT64_C(300000));
    assert(sink.events[3].enabled == false);
    assert(sink.events[3].freq_hi == false);
    assert(sink.events[3].slb_vol == 0x2AU);

    /* 5. Fallback guest_us via console_hw_set_audio_guest_us when get_guest_us is NULL */
    cb.get_guest_us = NULL;
    merlin_set_audio_callback(board, &cb);
    console_hw_set_audio_guest_us(&board->console, UINT32_C(777777));
    console_hw_write(&board->console, MERLIN_VIDEO_CTRL_PMA, 0x0AU);
    assert(sink.count == 5U);
    assert(sink.events[4].guest_us == UINT64_C(777777));
    assert(sink.events[4].enabled == true);

    merlin_set_audio_callback(board, NULL);
    free(board);
    printf("PASS: test_console_audio_callback_and_reset\n");
}

static void test_display_scaling_modes(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* Default scale mode + headless setter/getter + invalid rejection */
    assert(sdl_console_get_scale_mode(&con) == XL1200_SCALE_LINEAR);
    sdl_console_set_scale_mode(&con, XL1200_SCALE_NEAREST);
    assert(sdl_console_get_scale_mode(&con) == XL1200_SCALE_NEAREST);
    sdl_console_set_scale_mode(&con, XL1200_SCALE_INTEGER);
    assert(sdl_console_get_scale_mode(&con) == XL1200_SCALE_INTEGER);
    sdl_console_set_scale_mode(&con, (Xl1200ScaleMode)99);
    assert(sdl_console_get_scale_mode(&con) == XL1200_SCALE_INTEGER);
    sdl_console_resize_native_1x(&con); /* headless safe no-op */
    sdl_console_resize_native_1x(NULL);

    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    /* NEAREST / LINEAR aspect-fit on 2560x1900 for 1024x874 */
    sdl_console_test_compute_rect(2560.0f, 1900.0f, 1024U, 874U,
                                  XL1200_SCALE_NEAREST, &x, &y, &w, &h);
    assert(w > 2225.0f && w < 2227.0f);
    assert(h > 1899.5f && h < 1900.5f);

    /* INTEGER mode: floor(min(2560/1024, 1900/874)) = 2 -> exact 2048x1748 centered */
    sdl_console_test_compute_rect(2560.0f, 1900.0f, 1024U, 874U,
                                  XL1200_SCALE_INTEGER, &x, &y, &w, &h);
    assert(w == 2048.0f && h == 1748.0f);
    assert(x == 256.0f && y == 76.0f);

    /* INTEGER mode: 1500x1200 -> 1x centered (1024x874) */
    sdl_console_test_compute_rect(1500.0f, 1200.0f, 1024U, 874U,
                                  XL1200_SCALE_INTEGER, &x, &y, &w, &h);
    assert(w == 1024.0f && h == 874.0f);
    assert(x == 238.0f && y == 163.0f);

    /* INTEGER mode fallback when window < native (800x600 < 1024x874): aspect-fit */
    float lx = 0.0f, ly = 0.0f, lw = 0.0f, lh = 0.0f;
    sdl_console_test_compute_rect(800.0f, 600.0f, 1024U, 874U,
                                  XL1200_SCALE_LINEAR, &lx, &ly, &lw, &lh);
    sdl_console_test_compute_rect(800.0f, 600.0f, 1024U, 874U,
                                  XL1200_SCALE_INTEGER, &x, &y, &w, &h);
    assert(w == lw && h == lh && x == lx && y == ly);

    /* Restore default */
    sdl_console_set_scale_mode(&con, XL1200_SCALE_LINEAR);
    printf("PASS: test_display_scaling_modes\n");
}

static void test_bw_crt_emulation_and_capture_isolation(void) {
    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    console_hw_init(&board.console, true);

    /* 1. Default OFF + setter/getter + invalid rejection */
    assert(sdl_console_get_crt_mode(&board.console) == XL1200_CRT_OFF);
    sdl_console_set_crt_mode(&board.console, XL1200_CRT_SUBTLE);
    assert(sdl_console_get_crt_mode(&board.console) == XL1200_CRT_SUBTLE);
    sdl_console_set_crt_mode(&board.console, XL1200_CRT_AUTHENTIC);
    assert(sdl_console_get_crt_mode(&board.console) == XL1200_CRT_AUTHENTIC);
    sdl_console_set_crt_mode(&board.console, (Xl1200CrtMode)42);
    assert(sdl_console_get_crt_mode(&board.console) == XL1200_CRT_AUTHENTIC);

    /* 2. Authentic P4/P104 paper-white palette, persistence decay, beam softness, scanlines, vignette */
    const uint32_t w = 64U;
    const uint32_t h = 64U;
    uint32_t *fb = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint8_t *phos = (uint8_t *)calloc((size_t)w * (size_t)h, sizeof(uint8_t));
    assert(fb != NULL && phos != NULL);

    /* Fill with pure white -> CRT authentic pass */
    for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
        fb[i] = UINT32_C(0xFFFFFFFF);
    }
    bool decaying = sdl_console_test_apply_crt(XL1200_CRT_AUTHENTIC, fb, phos, w, h);
    assert(!decaying);
    assert(phos[(size_t)(h / 2U) * w + (w / 2U)] == 255U);

    /* Center pixel (even row): warm paper-white #F3F2EC (neutral warm, NOT green/amber) */
    uint32_t center_px = fb[(size_t)(h / 2U) * w + (w / 2U)];
    uint32_t cr = (center_px >> 16) & 0xFFU;
    uint32_t cg = (center_px >> 8) & 0xFFU;
    uint32_t cb = center_px & 0xFFU;
    assert(cr >= 235U && cr <= 245U);
    assert(cg >= 234U && cg <= 244U);
    assert(cb >= 228U && cb <= 238U);
    assert(cr >= cg && cg >= cb);

    /* Vertical scanline modulation: odd row (h/2 + 1) slightly dimmer than even row (h/2) */
    uint32_t odd_px = fb[(size_t)(h / 2U + 1U) * w + (w / 2U)];
    assert(((odd_px >> 16) & 0xFFU) < cr);

    /* Corner vignette: corner (0, 0) slightly dimmer than center (w/2, h/2) */
    uint32_t corner_px = fb[0];
    assert(((corner_px >> 16) & 0xFFU) < cr);

    /* Phosphor decay when screen goes black: authentic decays at ~185/256 */
    for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
        fb[i] = UINT32_C(0xFF000000);
    }
    decaying = sdl_console_test_apply_crt(XL1200_CRT_AUTHENTIC, fb, phos, w, h);
    assert(decaying);
    uint8_t after1 = phos[(size_t)(h / 2U) * w + (w / 2U)];
    assert(after1 == (uint8_t)((255U * 185U) >> 8));
    uint32_t decay_px = fb[(size_t)(h / 2U) * w + (w / 2U)];
    assert(((decay_px >> 16) & 0xFFU) > 25U); /* Still glowing above dark glass */

    /* Converges to 0 within 32 frames, reaching dark glass #141518 */
    for (int f = 0; f < 32 && decaying; f++) {
        for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
            fb[i] = UINT32_C(0xFF000000);
        }
        decaying = sdl_console_test_apply_crt(XL1200_CRT_AUTHENTIC, fb, phos, w, h);
    }
    assert(!decaying);
    assert(phos[(size_t)(h / 2U) * w + (w / 2U)] == 0U);
    uint32_t dark_px = fb[(size_t)(h / 2U) * w + (w / 2U)];
    assert(((dark_px >> 16) & 0xFFU) <= 22U);
    assert((dark_px & 0xFFU) >= ((dark_px >> 16) & 0xFFU)); /* #141518 subtle cool dark glass */

    /* Subtle mode decays faster (~140/256) and horizontal 3-tap softens isolated pixel */
    memset(phos, 0, (size_t)w * (size_t)h);
    for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
        fb[i] = UINT32_C(0xFF000000);
    }
    fb[(size_t)(h / 2U) * w + (w / 2U)] = UINT32_C(0xFFFFFFFF);
    (void)sdl_console_test_apply_crt(XL1200_CRT_SUBTLE, fb, phos, w, h);
    uint32_t left_nb = fb[(size_t)(h / 2U) * w + (w / 2U - 1U)];
    uint32_t far_nb = fb[(size_t)(h / 2U) * w + (w / 2U - 2U)];
    assert(((left_nb >> 16) & 0xFFU) > ((far_nb >> 16) & 0xFFU)); /* 3-tap horizontal bleed */

    for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
        fb[i] = UINT32_C(0xFF000000);
    }
    decaying = sdl_console_test_apply_crt(XL1200_CRT_SUBTLE, fb, phos, w, h);
    assert(decaying);
    assert(phos[(size_t)(h / 2U) * w + (w / 2U)] == (uint8_t)((255U * 140U) >> 8));

    free(fb);
    free(phos);

    /* 3. Pure capture isolation: sdl_console_compose_frame MUST ignore CRT mode */
    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.vram_words = IVORY_EMU_VRAM_WORDS;
    mem.vram = (IvoryWord *)calloc(mem.vram_words, sizeof(IvoryWord));
    mem.board = &board;
    assert(mem.vram != NULL);
    board.console.overscan_trim = false;
    mem.vram[0] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000001));

    uint32_t *raw_fb = (uint32_t *)calloc((size_t)XL1200_CONSOLE_WIDTH * 16U, sizeof(uint32_t));
    assert(raw_fb != NULL);
    sdl_console_set_crt_mode(&board.console, XL1200_CRT_AUTHENTIC);
    sdl_console_compose_frame(&board.console, &mem, raw_fb, XL1200_CONSOLE_WIDTH, 16U);
    assert(raw_fb[0] == UINT32_C(0xFF000000)); /* Pure black, zero CRT dark-glass lift */
    assert(raw_fb[1] == UINT32_C(0xFFFFFFFF)); /* Pure white, zero CRT paper-white tint */
    free(raw_fb);
    free(mem.vram);

    sdl_console_set_crt_mode(&board.console, XL1200_CRT_OFF);
    printf("PASS: test_bw_crt_emulation_and_capture_isolation\n");
}

static void test_configurable_release_hotkeys(void) {
    Xl1200Console con;
    console_hw_init(&con, true);

    /* Default + setter/getter + labels + invalid rejection */
    assert(sdl_console_get_release_hotkey(&con) == XL1200_RELEASE_RCTRL);
    assert(strcmp(sdl_console_release_hotkey_label(XL1200_RELEASE_RCTRL), "Right-Ctrl") == 0);
    assert(strcmp(sdl_console_release_hotkey_label(XL1200_RELEASE_RALT), "Right-Alt") == 0);
    assert(strcmp(sdl_console_release_hotkey_label(XL1200_RELEASE_CTRL_ALT), "Ctrl+Alt") == 0);
    assert(strcmp(sdl_console_release_hotkey_label(XL1200_RELEASE_F12), "F12") == 0);
    assert(strcmp(sdl_console_release_hotkey_label(XL1200_RELEASE_SCROLLLOCK), "Scroll Lock") == 0);

    sdl_console_set_release_hotkey(&con, XL1200_RELEASE_F12);
    assert(sdl_console_get_release_hotkey(&con) == XL1200_RELEASE_F12);
    sdl_console_set_release_hotkey(&con, (Xl1200ReleaseHotkey)77);
    assert(sdl_console_get_release_hotkey(&con) == XL1200_RELEASE_F12);

    /* 1. RCTRL: solo tap releases on key-up; chord with key or mouse does NOT release */
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, true,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, true, false, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                (uint32_t)SDL_SCANCODE_RCTRL, false, false, false));

    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, true,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                 (uint32_t)SDL_SCANCODE_A, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                 (uint32_t)SDL_SCANCODE_A, false, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, false, false, false));

    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, true,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                 0U, false, false, true));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RCTRL, false,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, false, false, false));

    /* 2. RALT: solo tap releases on key-up; chord with key or mouse does NOT release */
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RALT, true,
                                                 (uint32_t)SDL_SCANCODE_RALT, true, false, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_RALT, false,
                                                (uint32_t)SDL_SCANCODE_RALT, false, false, false));

    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RALT, true,
                                                 (uint32_t)SDL_SCANCODE_RALT, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RALT, false,
                                                 (uint32_t)SDL_SCANCODE_X, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_RALT, false,
                                                 (uint32_t)SDL_SCANCODE_RALT, false, false, false));

    /* 3. CTRL_ALT: LCTRL+LALT and RCTRL+RALT trigger on chord completion; sequential does not */
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, true,
                                                 (uint32_t)SDL_SCANCODE_LCTRL, true, false, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, false,
                                                (uint32_t)SDL_SCANCODE_LALT, true, false, false));

    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, true,
                                                 (uint32_t)SDL_SCANCODE_RALT, true, false, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, false,
                                                (uint32_t)SDL_SCANCODE_RCTRL, true, false, false));

    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, true,
                                                 (uint32_t)SDL_SCANCODE_LCTRL, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, false,
                                                 (uint32_t)SDL_SCANCODE_LCTRL, false, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_CTRL_ALT, false,
                                                 (uint32_t)SDL_SCANCODE_LALT, true, false, false));

    /* 4. F12: immediate on non-repeat key-down */
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_F12, true,
                                                 (uint32_t)SDL_SCANCODE_F11, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_F12, false,
                                                 (uint32_t)SDL_SCANCODE_F12, true, true, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_F12, false,
                                                (uint32_t)SDL_SCANCODE_F12, true, false, false));

    /* 5. SCROLLLOCK: immediate on non-repeat key-down */
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_SCROLLLOCK, true,
                                                 (uint32_t)SDL_SCANCODE_RCTRL, true, false, false));
    assert(!sdl_console_test_release_hotkey_step(XL1200_RELEASE_SCROLLLOCK, false,
                                                 (uint32_t)SDL_SCANCODE_SCROLLLOCK, true, true, false));
    assert(sdl_console_test_release_hotkey_step(XL1200_RELEASE_SCROLLLOCK, false,
                                                (uint32_t)SDL_SCANCODE_SCROLLLOCK, true, false, false));

    sdl_console_set_release_hotkey(&con, XL1200_RELEASE_RCTRL);
    printf("PASS: test_configurable_release_hotkeys\n");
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
    test_video_rec_y4m();
    test_sdl_keyboard_completeness();
    test_passive_led_strip_and_overlay_hooks();
    test_slb_nmi_chord_detection();
    test_slb_command_responder_and_modem_status();
    test_console_audio_callback_and_reset();
    test_display_scaling_modes();
    test_bw_crt_emulation_and_capture_isolation();
    test_configurable_release_hotkeys();
    printf("ALL CONSOLE TESTS PASSED\n");
    return 0;
}
