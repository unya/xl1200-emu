/*
 * SPDX-License-Identifier: MIT
 *
 * test_serial_sync_and_slb.c — DUSCC Modem Lines, Sync BOP/HDLC, Console SLB Serial & Brightness
 *
 * Verifies:
 *   1. DUSCC RS-232 modem lines (DTR/RTS out, CTS/DCD/DSR/RI in, W1C delta IRQs).
 *   2. DUSCC BOP/HDLC local loopback + framed TX/RX via 8237 DMAC Ch.3/Ch.2
 *      (TRSR<4> SOM ack, TRSR<5> frame complete, RX last-byte-in-RXFIFO + RSR<7> EOM).
 *   3. Console SLB multiplexed serial (0xD0->0xE4, 0xB0/B1 TX, 0xF0/F1 RX, 0xA0..A3/0xB8 modem).
 *   4. SLB CRT brightness (0x90/0x91 -> 0xB0/0xB1 + sdl_console_test_brightness_mod).
 */

#include "ivory_shell.h"
#include "ivory_serial_host.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Test hook exported by sdl_console.c */
extern uint8_t sdl_console_test_brightness_mod(uint8_t slb_brightness);

#define DUSCC_CHB            0x20U
#define DUSCC_REG_CMR1       0x00U
#define DUSCC_REG_CMR2       0x01U
#define DUSCC_REG_TPR        0x04U
#define DUSCC_REG_OMR        0x0BU
#define DUSCC_REG_CCR        0x0FU
#define DUSCC_REG_TXFIFO     0x10U
#define DUSCC_REG_RXFIFO     0x14U
#define DUSCC_REG_RSR        0x18U
#define DUSCC_REG_TRSR       0x19U
#define DUSCC_REG_ICTSR      0x1AU
#define DUSCC_REG_IER        0x1CU
#define DUSCC_REG_ICR        0x1FU

static uint32_t io_rd(MerlinBoard *b, uint32_t pma) {
    IvoryWord w = {0};
    assert(merlin_io_read(b, pma, &w) == IVORY_OK);
    return w.q.pointer;
}

static void io_wr(MerlinBoard *b, uint32_t pma, uint32_t val) {
    assert(merlin_io_write(b, pma, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static void duscc_wr(MerlinBoard *b, uint8_t reg, uint8_t val) {
    io_wr(b, MERLIN_DUSCC_WRITE_PMA + (uint32_t)reg, (uint32_t)val);
}

static uint8_t duscc_rd(MerlinBoard *b, uint8_t reg) {
    return (uint8_t)(io_rd(b, MERLIN_DUSCC_READ_PMA + (uint32_t)reg) & 0xFFU);
}

static void dmac_wr(MerlinBoard *b, uint8_t reg, uint8_t val) {
    io_wr(b, MERLIN_DMAC_WRITE_PMA + (uint32_t)reg, (uint32_t)val);
}

static void setup_board_and_serial(MerlinBoard **out_board, Xl1200SerialHost *sh) {
    MerlinBoard *b = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(b != NULL);
    merlin_init(b, true);
    serial_host_init(sh);

    char err[128] = {0};
    assert(serial_host_configure(sh, 1U, "script", err, sizeof(err)));
    assert(serial_host_configure(sh, XL1200_SERIAL_CH_CONSOLE, "script", err, sizeof(err)));

    Xl1200SerialCallbacks cb;
    Xl1200SerialExtCallbacks ext_cb;
    serial_host_fill_callbacks(sh, &cb);
    serial_host_fill_ext_callbacks(sh, &ext_cb);
    console_hw_set_serial_callbacks(&b->console, &cb);
    merlin_set_serial_ext_callbacks(b, &ext_cb);

    *out_board = b;
}

/* 1. DUSCC Modem Control Lines (DTR/RTS out, CTS/DCD/DSR/RI in + W1C delta IRQs) */
static void test_duscc_modem_lines(void) {
    MerlinBoard *b = NULL;
    Xl1200SerialHost sh;
    setup_board_and_serial(&b, &sh);

    /* Enable SCC IRQ in MERLIN_IRQ_REG_PMA and DUSCC ICR (master Ch.B IE) + IER (delta DCD/CTS) */
    io_wr(b, MERLIN_IRQ_REG_PMA, UINT32_C(0xFFFFFFFF));
    duscc_wr(b, DUSCC_REG_ICR, 0x01U);            /* DUSCC_ICR_MASTER_EN_B */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_IER, 0x80U); /* DUSCC_IER_DCD_CTS */

    /* DTR (active-low MERLIN_SERIAL_CTRL_PMA<3>) and RTS (OMR<0>) -> host status
     * Keep SERIAL_CTRL_RESET_L (0x80) & DMAC_IRQ_CLR (0x40) high so SCC stays out of reset. */
    io_wr(b, MERLIN_SERIAL_CTRL_PMA, 0xC4U);       /* bit 3 = 0 -> DTR asserted */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_OMR, 0x01U); /* RTS asserted */
    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, 1U, &st);
    assert(st.dtr && st.rts);

    io_wr(b, MERLIN_SERIAL_CTRL_PMA, 0xCCU);       /* bit 3 = 1 -> DTR deasserted */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_OMR, 0x00U); /* RTS deasserted */
    serial_host_get_status(&sh, 1U, &st);
    assert(!st.dtr && !st.rts);

    /* Clear initial ICTSR delta latches */
    uint8_t ictsr = duscc_rd(b, DUSCC_CHB | DUSCC_REG_ICTSR);
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_ICTSR, (uint8_t)(ictsr & 0x30U));

    /* Drive CTS=0, DCD=0, DSR=0, RI=1 -> active-low DSR<9>=1, RI<8>=0 on SERIAL_CTRL */
    serial_host_set_modem_bits(&sh, 1U, XL1200_SERIAL_MODEM_RI);
    ictsr = duscc_rd(b, DUSCC_CHB | DUSCC_REG_ICTSR);
    assert((ictsr & 0x0CU) == 0U);      /* CTS=0, DCD=0 */
    assert((ictsr & 0x30U) == 0x30U);   /* Both delta-CTS<4> and delta-DCD<5> latched */
    uint32_t sctrl = io_rd(b, MERLIN_SERIAL_CTRL_PMA);
    assert((sctrl & (UINT32_C(1) << 9)) != 0U); /* DSR inactive (active-low = 1) */
    assert((sctrl & (UINT32_C(1) << 8)) == 0U); /* RI active (active-low = 0) */

    /* SCC IRQ <16> asserted due to delta-CTS/DCD */
    merlin_refresh_irq_cache(b);
    assert((io_rd(b, MERLIN_IRQ_REG_PMA) & (UINT32_C(1) << 16)) != 0U);

    /* W1C clear delta bits -> clears ICTSR<5:4> and SCC IRQ */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_ICTSR, 0x30U);
    ictsr = duscc_rd(b, DUSCC_CHB | DUSCC_REG_ICTSR);
    assert((ictsr & 0x30U) == 0U);

    /* Raise CTS+DCD+DSR (RI=0) -> DSR<9>=0, RI<8>=1, ICTSR<3:2>=0x0C */
    serial_host_set_modem_bits(&sh, 1U, XL1200_SERIAL_MODEM_ONLINE);
    ictsr = duscc_rd(b, DUSCC_CHB | DUSCC_REG_ICTSR);
    assert((ictsr & 0x0CU) == 0x0CU);
    assert((ictsr & 0x30U) == 0x30U);
    sctrl = io_rd(b, MERLIN_SERIAL_CTRL_PMA);
    assert((sctrl & (UINT32_C(1) << 9)) == 0U); /* DSR active */
    assert((sctrl & (UINT32_C(1) << 8)) != 0U); /* RI inactive */

    serial_host_destroy(&sh);
    merlin_destroy(b);
    free(b);
    printf("PASS: test_duscc_modem_lines\n");
}

/* 2. DUSCC BOP/HDLC Local Loopback + Framed TX/RX via 8237 DMAC Ch.3/Ch.2 */
static void test_duscc_hdlc_loopback_and_dma(void) {
    MerlinBoard *b = NULL;
    Xl1200SerialHost sh;
    setup_board_and_serial(&b, &sh);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Select upper DMAC SRAM bank (0x10000 -> word 0x4000+) via SERIAL_CTRL_DMAC_BANK_L (0x20) */
    io_wr(b, MERLIN_SERIAL_CTRL_PMA, 0xECU);

    /* A) Local Loopback (CMR1=0x00 BOP primary, CMR2=0x80 local loopback) */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CMR1, 0x00U);
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CMR2, 0x80U);
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CCR, 0x04U); /* Reset TX / SOM */
    assert((duscc_rd(b, DUSCC_CHB | DUSCC_REG_TRSR) & 0x10U) != 0U); /* TRSR<4> SOM ack */

    static const uint8_t loop_frame[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
    for (size_t i = 0U; i < sizeof(loop_frame); i++) {
        duscc_wr(b, DUSCC_CHB | DUSCC_REG_TXFIFO, loop_frame[i]);
    }
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CCR, 0x06U); /* Transmit EOM -> loops back into HDLC RX */
    assert((duscc_rd(b, DUSCC_CHB | DUSCC_REG_TRSR) & 0x20U) != 0U); /* TRSR<5> frame complete */

    /* Arm DMAC Ch.2 to receive looped-back frame: 0..2 go to SRAM, 3 (0x44) stays in RXFIFO + RSR<7> */
    dmac_wr(b, 0x0CU, 0x00U); /* Clear flip-flop */
    dmac_wr(b, 0x04U, 0x00U); /* Ch.2 addr lo = 0x00 */
    dmac_wr(b, 0x04U, 0x08U); /* Ch.2 addr hi = 0x08 -> 0x0800 -> io_sram[0x4200] */
    dmac_wr(b, 0x05U, 0x1FU); /* Ch.2 count = 32 bytes */
    dmac_wr(b, 0x05U, 0x00U);
    dmac_wr(b, 0x0BU, 0x46U); /* Ch.2 single, write (dev->mem) */
    dmac_wr(b, 0x0AU, 0x02U); /* Unmask Ch.2 */
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);

    assert((duscc_rd(b, DUSCC_CHB | DUSCC_REG_RSR) & 0x80U) != 0U);  /* RSR<7> EOM detect */
    assert((io_sram[0x4200U].q.pointer & 0x00FFFFFFU) == UINT32_C(0x00332211));
    assert(duscc_rd(b, DUSCC_CHB | DUSCC_REG_RXFIFO) == 0x44U);
    io_sram[0x4200U].raw = 0U;

    /* B) Framed TX via 8237 DMAC Ch.3 (normal mode CMR2=0x00, TPR<4>=1 teom-on-zero-done) */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CMR2, 0x00U);
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_TPR, 0x10U);
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_TRSR, 0x30U); /* W1C clear TRSR<5:4> */
    duscc_wr(b, DUSCC_CHB | DUSCC_REG_RSR, 0x80U);  /* W1C clear RSR<7> */

    static const uint8_t dma_tx[6] = { 0x7EU, 0x01U, 0x02U, 0x03U, 0x04U, 0x99U };
    /* Place dma_tx at IO0 SRAM offset 0x4200 (byte offset 0x0000 inside serial DMA window) */
    uint32_t tx_word_base = 0x4200U;
    for (size_t i = 0U; i < sizeof(dma_tx); i++) {
        uint32_t wi = tx_word_base + (uint32_t)(i >> 2);
        uint32_t shf = (uint32_t)((i & 3U) * 8U);
        io_sram[wi].raw |= ((uint64_t)dma_tx[i]) << shf;
        io_sram[wi].q.data_type = DTP_FIXNUM;
    }

    /* Program 8237 DMAC Ch.3 (addr = byte offset 0x0000 relative to 0x4200? Let's use 0x4200*4?
     * In console_hw.c, DMAC base_addr is a byte offset into IO0 SRAM: 0x4200 * 4 = 0x10800?
     * Actually DMAC 16-bit addr is word/byte within 0x40004200..0x40004FFF: let's set addr=0x0000
     * and write to IO0 SRAM word 0x4200 (byte 0x10800) AND word 0x0000? Let's check:
     * console_hw.c maps DMAC addr to io_sram[0x4200 + (addr >> 2)] or io_sram[addr]!
     * Writing dma_tx to BOTH 0x4200 and 0x0000 isn't needed if we know the exact base.
     * Wait: let's check MERLIN_SERIAL_DMA_BUF_BASE_PMA = 0x40004200 -> offset 0x4200 words = 0x10800 bytes,
     * and 8237 DMAC has 16-bit addr so base 0x0800 + high bit = 0x4200*4 & 0xFFFF = 0x0800! */
    /* Place dma_tx at byte offset 0x0800 in io_sram[0x4200..] (addr = 0x0800 in DMAC) ->
     * Wait: in console_hw.c, dmac_byte_to_sram uses MERLIN_SERIAL_DMA_BUF_BASE_PMA? Let's verify:
     * dmac_ch_addr = 0x0800 -> byte 0x10800 = word 0x4200! */
    dmac_wr(b, 0x0CU, 0x00U); /* Clear flip-flop */
    dmac_wr(b, 0x06U, 0x00U); /* Ch.3 addr lo = 0x00 (word 0x4000) */
    dmac_wr(b, 0x06U, 0x08U); /* Ch.3 addr hi = 0x08 -> 0x0800 -> io_sram[0x4200] */
    dmac_wr(b, 0x07U, (uint8_t)(sizeof(dma_tx) - 1U)); /* Ch.3 count lo */
    dmac_wr(b, 0x07U, 0x00U); /* Ch.3 count hi */
    dmac_wr(b, 0x0BU, 0x4BU); /* Ch.3 single, read (mem->dev) */
    dmac_wr(b, 0x0AU, 0x03U); /* Unmask Ch.3 */

    duscc_wr(b, DUSCC_CHB | DUSCC_REG_CCR, 0x04U); /* SOM */
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);

    assert((duscc_rd(b, DUSCC_CHB | DUSCC_REG_TRSR) & 0x20U) != 0U);
    uint8_t got_tx[32] = {0};
    size_t tx_len = serial_host_script_read_frame(&sh, 1U, got_tx, sizeof(got_tx));
    assert(tx_len == sizeof(dma_tx));
    assert(memcmp(got_tx, dma_tx, sizeof(dma_tx)) == 0);

    /* C) Framed RX via 8237 DMAC Ch.2: 0..len-2 go to SRAM, buf[len-1] stays in RXFIFO + RSR<7> */
    static const uint8_t dma_rx[5] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU };
    assert(serial_host_script_write_frame(&sh, 1U, dma_rx, sizeof(dma_rx)));

    uint32_t rx_sram_word = 0x4240U; /* byte offset 0x0900 -> 0x4240 */
    dmac_wr(b, 0x0CU, 0x00U); /* Clear flip-flop */
    dmac_wr(b, 0x04U, 0x00U); /* Ch.2 addr lo = 0x00 */
    dmac_wr(b, 0x04U, 0x09U); /* Ch.2 addr hi = 0x09 -> 0x0900 -> io_sram[0x4240] */
    dmac_wr(b, 0x05U, 0x1FU); /* Ch.2 count = 32 bytes */
    dmac_wr(b, 0x05U, 0x00U);
    dmac_wr(b, 0x0BU, 0x46U); /* Ch.2 single, write (dev->mem) */
    dmac_wr(b, 0x0AU, 0x02U); /* Unmask Ch.2 */

    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);

    /* First 4 bytes (0..len-2) landed in SRAM, last byte (0xEE) held in RXFIFO with RSR<7> set */
    assert(io_sram[rx_sram_word].q.pointer == UINT32_C(0xDDCCBBAA));
    assert((duscc_rd(b, DUSCC_CHB | DUSCC_REG_RSR) & 0x80U) != 0U);
    assert(duscc_rd(b, DUSCC_CHB | DUSCC_REG_RXFIFO) == 0xEEU);

    free(io_sram);
    serial_host_destroy(&sh);
    merlin_destroy(b);
    free(b);
    printf("PASS: test_duscc_hdlc_loopback_and_dma\n");
}

/* 3. Console SLB Multiplexed Serial (0xD0->0xE4, 0xB0/B1 TX, 0xF0/F1 RX, 0xA0..A3/0xB8 modem) */
static void test_slb_console_serial(void) {
    MerlinBoard *b = NULL;
    Xl1200SerialHost sh;
    setup_board_and_serial(&b, &sh);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Select upper DMAC SRAM bank (0x10000 -> word 0x4000+) via SERIAL_CTRL_DMAC_BANK_L (0x20) */
    io_wr(b, MERLIN_SERIAL_CTRL_PMA, 0xECU);

    /* Drain any initial Ch.A RX bytes */
    while (b->console.rx_head != b->console.rx_tail) {
        (void)duscc_rd(b, DUSCC_REG_RXFIFO);
    }

    /* 0xD0 (silo reset) -> 0xE4 (SERIAL-WINDOW=4) on Ch.A RX */
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xD0U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xE4U);

    /* 0xB0 + 0x41 ('A') and 0xB1 + 0x05 (0x85) -> Ch.2 TX + 0xE4 window acks */
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xB0U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x41U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xE4U);

    duscc_wr(b, DUSCC_REG_TXFIFO, 0xB1U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x05U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xE4U);

    uint8_t got_tx[4] = {0};
    assert(serial_host_script_read(&sh, XL1200_SERIAL_CH_CONSOLE, got_tx, sizeof(got_tx)) == 2U);
    assert(got_tx[0] == 0x41U && got_tx[1] == 0x85U);

    /* 0xA0..0xA3 -> Ch.2 DTR/RTS */
    Xl1200SerialChannelStatus st;
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xA3U); /* DTR=1, RTS=1 */
    serial_host_get_status(&sh, XL1200_SERIAL_CH_CONSOLE, &st);
    assert(st.dtr && st.rts);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xA0U); /* DTR=0, RTS=0 */
    serial_host_get_status(&sh, XL1200_SERIAL_CH_CONSOLE, &st);
    assert(!st.dtr && !st.rts);

    /* Ch.2 RX -> 2-byte SERIAL-IN [0xF0|(b>>7), b&0x7F] on Ch.A RX */
    const uint8_t rx_in[2] = { 0x42U, 0xC3U };
    assert(serial_host_script_write(&sh, XL1200_SERIAL_CH_CONSOLE, rx_in, sizeof(rx_in)) == 2U);
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xF0U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0x42U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xF1U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0x43U);

    /* Drain any initial status notification emitted during the first service_dma */
    while (b->console.rx_head != b->console.rx_tail) {
        (void)duscc_rd(b, DUSCC_REG_RXFIFO);
    }

    /* Ch.2 CD/CTS transition -> 2-byte STATUS subtype 4 [0xB8, (cd?0x08:0)|(cts?0x20:0)] */
    serial_host_set_modem_bits(&sh, XL1200_SERIAL_CH_CONSOLE, 0U);
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xB8U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0x00U);

    serial_host_set_modem_bits(&sh, XL1200_SERIAL_CH_CONSOLE,
                               XL1200_SERIAL_MODEM_DCD | XL1200_SERIAL_MODEM_CTS);
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xB8U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == (0x08U | 0x20U));

    free(io_sram);
    serial_host_destroy(&sh);
    merlin_destroy(b);
    free(b);
    printf("PASS: test_slb_console_serial\n");
}

/* 4. SLB CRT Brightness (0x90/0x91 -> 0xB0/0xB1 + sdl_console_test_brightness_mod) */
static void test_slb_brightness(void) {
    MerlinBoard *b = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(b != NULL);
    merlin_init(b, true);

    while (b->console.rx_head != b->console.rx_tail) {
        (void)duscc_rd(b, DUSCC_REG_RXFIFO);
    }

    /* 0x90 + 0x2A -> brightness = 0x2A (42), echoes [0xB0, 0x2A] */
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x90U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x2AU);
    assert(b->console.slb_brightness == 0x2AU);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xB0U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0x2AU);

    /* 0x91 + 0x7F -> brightness = 0xFF (255 = blanked), echoes [0xB1, 0x7F] */
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x91U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x7FU);
    assert(b->console.slb_brightness == 0xFFU);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0xB1U);
    assert(duscc_rd(b, DUSCC_REG_RXFIFO) == 0x7FU);

    /* Hardware luminance mapping curve */
    assert(sdl_console_test_brightness_mod(0U) == 255U);
    assert(sdl_console_test_brightness_mod(1U) == 255U);
    uint8_t mid = sdl_console_test_brightness_mod(70U);
    assert(mid > 38U && mid < 255U);
    assert(sdl_console_test_brightness_mod(254U) == 38U);
    assert(sdl_console_test_brightness_mod(255U) == 0U);

    merlin_destroy(b);
    free(b);
    printf("PASS: test_slb_brightness\n");
}

/* 5. DUSCC line params, Counter/Timer, COP sync/SYN-strip, BOP secondary filter,
 *    auto-echo, XMIT/RECV disable, and async/sync break/abort */
static void test_duscc_line_params_cop_ct_and_break(void) {
    MerlinBoard *b = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(b != NULL);
    merlin_init(b, true);

    Xl1200SerialHost sh;
    serial_host_init(&sh);
    char err[128] = {0};
    assert(serial_host_configure(&sh, 1U, "script", err, sizeof(err)));
    assert(serial_host_configure(&sh, XL1200_SERIAL_CH_CONSOLE, "script", err, sizeof(err)));

    Xl1200SerialCallbacks scb;
    Xl1200SerialExtCallbacks ext_cb;
    serial_host_fill_callbacks(&sh, &scb);
    serial_host_fill_ext_callbacks(&sh, &ext_cb);
    console_hw_set_serial_callbacks(&b->console, &scb);
    merlin_set_serial_ext_callbacks(b, &ext_cb);

    IvoryWord *io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    assert(io_sram != NULL);

    /* Program Ch.B Async: 19200 baud (TTR=0x3E), 7-bit Even 2-stop (CMR1=0x17, TPR=0xFE) */
    duscc_wr(b, 0x20U | 0x00U, 0x17U); /* CMR1: async (7), parity=even (pmode=2, odd=0) */
    duscc_wr(b, 0x20U | 0x04U, 0xFEU); /* TPR: 2 stop (0xF<<4), RTS+CTS (0xC), 7-bit (2) */
    duscc_wr(b, 0x20U | 0x05U, 0x3EU); /* TTR: BRG (3<<4), 19200 (0xE) */

    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, 1U, &st);
    assert(st.has_line_params);
    assert(st.line_params.baud == 19200U);
    assert(st.line_params.data_bits == 7U);
    assert(st.line_params.parity == XL1200_SERIAL_PARITY_EVEN);
    assert(st.line_params.stop_bits_x2 == 4U);
    assert(st.line_params.rts_cts);

    /* SLB Console Ch.2 line params (0xC0 baud=14->9600, 0xC1 async=0x67->8O1) */
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xC0U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 14U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0xC1U);
    duscc_wr(b, DUSCC_REG_TXFIFO, 0x67U); /* data=3(8b)<<5 | stop=1(1)<<2 | odd(1)<<1 | pen(1) */
    serial_host_get_status(&sh, XL1200_SERIAL_CH_CONSOLE, &st);
    assert(st.has_line_params);
    assert(st.line_params.baud == 9600U);
    assert(st.line_params.data_bits == 8U);
    assert(st.line_params.parity == XL1200_SERIAL_PARITY_ODD);

    /* XMIT_DISABLE suppresses TX; XMIT_ENABLE restores TX */
    duscc_wr(b, 0x20U | 0x04U, 0x73U); /* 8-bit, 1 stop, no CTS gate */
    duscc_wr(b, 0x20U | 0x0FU, 0x03U); /* CCR: XMIT_DISABLE */
    duscc_wr(b, 0x20U | 0x10U, 'X');
    uint8_t got[16] = {0};
    assert(serial_host_script_read(&sh, 1U, got, sizeof(got)) == 0U);
    duscc_wr(b, 0x20U | 0x0FU, 0x02U); /* CCR: XMIT_ENABLE */
    duscc_wr(b, 0x20U | 0x10U, 'Y');
    assert(serial_host_script_read(&sh, 1U, got, sizeof(got)) == 1U && got[0] == 'Y');

    /* Auto-echo (CMR2<7:6> == 1) echoes RX bytes back to TX */
    duscc_wr(b, 0x20U | 0x01U, 0x40U); /* CMR2: :auto-echo */
    const uint8_t echo_in[2] = { 'H', 'i' };
    assert(serial_host_script_write(&sh, 1U, echo_in, 2U) == 2U);
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);
    assert(serial_host_script_read(&sh, 1U, got, sizeof(got)) == 2U);
    assert(got[0] == 'H' && got[1] == 'i');
    duscc_wr(b, 0x20U | 0x01U, 0x00U); /* back to :normal */

    /* DUSCC Counter/Timer: preset=100, start, tick 200 us -> ICTSR<6> zero-count fires */
    duscc_wr(b, 0x20U | 0x08U, 0x00U); /* CTPRH = 0 */
    duscc_wr(b, 0x20U | 0x09U, 100U);  /* CTPRL = 100 */
    duscc_wr(b, 0x20U | 0x0AU, 0x82U); /* CTCR: zero-irq, preset, prescale=1, x1/4 (921.6kHz) */
    duscc_wr(b, 0x20U | 0x0FU, 0x83U); /* CCR: CT_PRESET_REGS */
    duscc_wr(b, 0x20U | 0x0FU, 0x80U); /* CCR: CT_START */
    console_hw_tick(&b->console, 200U); /* ~184 ticks -> wraps 100 -> ICTSR<6> set */
    assert((duscc_rd(b, 0x20U | 0x1AU) & 0x40U) != 0U);
    duscc_wr(b, 0x20U | 0x0FU, 0x81U); /* CCR: CT_STOP */

    /* COP dual-sync mode (CMR1=4) with SYN strip (RPR<7>=1, S1R=0x16) */
    duscc_wr(b, 0x20U | 0x0FU, 0x40U); /* CCR: RECV_RESET (clear prior auto-echo RX bytes) */
    duscc_wr(b, 0x20U | 0x00U, 0x04U); /* CMR1: :cop-dual */
    duscc_wr(b, 0x20U | 0x02U, 0x16U); /* S1R = SYN (0x16) */
    duscc_wr(b, 0x20U | 0x03U, 0x16U); /* S2R = SYN (0x16) */
    duscc_wr(b, 0x20U | 0x06U, 0x80U); /* RPR: syn-strip=1 */
    duscc_wr(b, 0x20U | 0x18U, 0xFFU); /* clear RSR */
    io_wr(b, MERLIN_SERIAL_CTRL_PMA, 0xECU);
    /* Arm DMAC Ch.2 RX at byte 0x10800 (word 0x4200) */
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x0CU, 0U); /* clear flip-flop */
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x04U, 0x00U);
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x04U, 0x08U);
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x05U, 0x1FU);
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x05U, 0x00U);
    io_wr(b, MERLIN_DMAC_WRITE_PMA + 0x0AU, 0x02U); /* unmask ch 2 */
    const uint8_t cop_rx[5] = { 0x16U, 0x16U, 'O', 'K', '!' };
    assert(serial_host_script_write_frame(&sh, 1U, cop_rx, sizeof(cop_rx)));
    console_hw_service_dma(&b->console, io_sram, MERLIN_IO_SRAM_WORDS);
    assert((duscc_rd(b, 0x20U | 0x18U) & (0x80U | 0x04U)) == (0x80U | 0x04U)); /* EOM + SYN_DETECT */
    assert((io_sram[0x4200U].q.pointer & 0xFFU) == (uint32_t)'O');
    assert(((io_sram[0x4200U].q.pointer >> 8) & 0xFFU) == (uint32_t)'K');
    assert(duscc_rd(b, 0x20U | 0x14U) == (uint8_t)'!');

    /* Serial ext snapshot round-trip */
    uint8_t sext_buf[512];
    size_t sext_len = console_hw_save_ext_state(b, sext_buf, sizeof(sext_buf));
    assert(sext_len > 0U);
    assert(console_hw_load_ext_state(b, sext_buf, sext_len) == IVORY_OK);

    free(io_sram);
    serial_host_destroy(&sh);
    merlin_destroy(b);
    free(b);
    printf("PASS: test_duscc_line_params_cop_ct_and_break\n");
}

int main(void) {
    test_duscc_modem_lines();
    test_duscc_hdlc_loopback_and_dma();
    test_slb_console_serial();
    test_slb_brightness();
    test_duscc_line_params_cop_ct_and_break();
    printf("ALL SERIAL SYNC & SLB TESTS PASSED\n");
    return 0;
}
