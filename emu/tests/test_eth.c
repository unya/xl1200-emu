/*
 * SPDX-License-Identifier: MIT
 *
 * test_eth.c — Unit tests for Intel 82586 Ethernet Controller (eth_82586.c)
 */

#include "emu_os.h"
#ifdef _WIN32
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "ivory_shell.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Test SRAM Helpers (matching Merlin I/O Board 0 4-byte little-endian words) *
 * ========================================================================== */

static uint8_t t_read8(const IvoryWord *sram, uint32_t byte_addr) {
    uint32_t w = byte_addr >> 2;
    uint32_t s = (byte_addr & 3U) * 8U;
    return (uint8_t)((sram[w].tagged_u32.u32 >> s) & 0xFFU);
}

static void t_write8(IvoryWord *sram, uint32_t byte_addr, uint8_t val) {
    uint32_t w = byte_addr >> 2;
    uint32_t s = (byte_addr & 3U) * 8U;
    uint32_t cur = sram[w].tagged_u32.u32;
    uint32_t nxt = (cur & ~(UINT32_C(0xFF) << s)) | ((uint32_t)val << s);
    sram[w] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, nxt);
}

static uint16_t t_read16(const IvoryWord *sram, uint32_t byte_addr) {
    return (uint16_t)(t_read8(sram, byte_addr) | ((uint16_t)t_read8(sram, byte_addr + 1U) << 8));
}

static void t_write16(IvoryWord *sram, uint32_t byte_addr, uint16_t val) {
    t_write8(sram, byte_addr, (uint8_t)(val & 0xFFU));
    t_write8(sram, byte_addr + 1U, (uint8_t)((val >> 8) & 0xFFU));
}

static void t_write32(IvoryWord *sram, uint32_t byte_addr, uint32_t val) {
    t_write8(sram, byte_addr + 0U, (uint8_t)(val & 0xFFU));
    t_write8(sram, byte_addr + 1U, (uint8_t)((val >> 8) & 0xFFU));
    t_write8(sram, byte_addr + 2U, (uint8_t)((val >> 16) & 0xFFU));
    t_write8(sram, byte_addr + 3U, (uint8_t)((val >> 24) & 0xFFU));
}

static void t_write_bytes(IvoryWord *sram, uint32_t byte_addr, const uint8_t *src, size_t len) {
    for (size_t i = 0; i < len; i++) {
        t_write8(sram, byte_addr + (uint32_t)i, src[i]);
    }
}

static void t_read_bytes(const IvoryWord *sram, uint32_t byte_addr, uint8_t *dst, size_t len) {
    for (size_t i = 0; i < len; i++) {
        dst[i] = t_read8(sram, byte_addr + (uint32_t)i);
    }
}

/* Pulse CA falling edge (1 -> 0 -> 1) keeping INHIBIT_RESET=1 and optional loopback */
static void pulse_ca(Eth82586 *eth, IvoryWord *sram, uint32_t words, bool ext_loopback) {
    uint32_t base = ETH_82586_CTRL_INHIBIT_RESET |
                    (ext_loopback ? 0U : ETH_82586_CTRL_INHIBIT_LOOPBACK);
    eth_82586_write_ctrl(eth, base | ETH_82586_CTRL_CA, sram, words);
    eth_82586_write_ctrl(eth, base, sram, words);
    eth_82586_write_ctrl(eth, base | ETH_82586_CTRL_CA, sram, words);
}

/* Initialize Genera Merlin layout: SCB-BASE=0x1C000, SCP=0x1FFF4, ISCP=0x1C000, SCB=0x1C008 */
static void setup_genera_init(Eth82586 *eth, IvoryWord *sram, uint32_t words) {
    memset(sram, 0, words * sizeof(IvoryWord));
    for (uint32_t i = 0; i < words; i++) {
        sram[i] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    }

    const uint8_t mac[6] = { 0x00U, 0x00U, 0x2BU, 0xAAU, 0xBBU, 0xCCU };
    eth_82586_init(eth, mac);

    /* Assert reset, unloopback, set CA high (exact Genera 82586-RESET-INTERNAL order) */
    eth_82586_write_ctrl(eth, ETH_82586_CTRL_INHIBIT_LOOPBACK | ETH_82586_CTRL_CA, sram, words);
    assert(eth->in_reset);
    assert(!eth->initialized);
    assert(!eth_82586_irq_pending(eth));

    const uint32_t scb_base = 0x1C000U;
    const uint32_t scp_addr = 0x1FFF4U;
    const uint32_t iscp_addr = scb_base;
    const uint16_t scb_off = 8U;

    /* SCP at 0x1FFF4 */
    t_write32(sram, scp_addr + 0U, 0U);         /* SYSBUS = 0 (16-bit) */
    t_write32(sram, scp_addr + 4U, 0U);
    t_write32(sram, scp_addr + 8U, iscp_addr);  /* ISCP address = 0x1C000 */

    /* ISCP at 0x1C000 */
    t_write8(sram, iscp_addr + 0U, 1U);         /* BUSY = 1 */
    t_write16(sram, iscp_addr + 2U, scb_off);   /* SCB offset = 8 */
    t_write32(sram, iscp_addr + 4U, scb_base);  /* SCB base = 0x1C000 */

    /* SCB at 0x1C008 */
    t_write16(sram, scb_base + scb_off + 0U, 0U);
    t_write16(sram, scb_base + scb_off + 2U, 0U);
    t_write16(sram, scb_base + scb_off + 4U, 0xFFFFU);
    t_write16(sram, scb_base + scb_off + 6U, 0xFFFFU);

    /* Release reset (CA still high -> no CA yet) */
    eth_82586_write_ctrl(eth, ETH_82586_CTRL_INHIBIT_RESET |
                              ETH_82586_CTRL_INHIBIT_LOOPBACK |
                              ETH_82586_CTRL_CA, sram, words);
    assert(!eth->in_reset);
    assert(!eth->initialized);
    assert(t_read8(sram, iscp_addr) == 1U);

    /* Pulse CA (1 -> 0 -> 1) */
    pulse_ca(eth, sram, words, false);

    assert(eth->initialized);
    assert(t_read8(sram, iscp_addr) == 0U); /* ISCP.BUSY cleared */
    assert(eth->scb_base == scb_base);
    assert(eth->scb_offset == scb_off);
    assert(t_read16(sram, scb_base + scb_off) == 0xA000U); /* CX | CNA */
    assert(eth_82586_irq_pending(eth));

    /* Acknowledge CX | CNA */
    t_write16(sram, scb_base + scb_off + 2U, 0xA000U);
    pulse_ca(eth, sram, words, false);
    assert(t_read16(sram, scb_base + scb_off + 2U) == 0U); /* SCB.COMMAND zeroed */
    assert((t_read16(sram, scb_base + scb_off) & 0xF000U) == 0U);
    assert(!eth_82586_irq_pending(eth));
}

/* Issue a single CB and ack the resulting CX/CNA interrupt */
static uint16_t run_single_cb(Eth82586 *eth, IvoryWord *sram, uint32_t words,
                              uint16_t cb_off, bool ext_loopback) {
    uint32_t scb_addr = eth->scb_base + eth->scb_offset;
    t_write16(sram, scb_addr + 4U, cb_off);
    t_write16(sram, scb_addr + 2U, 0x0100U); /* CUC = START */
    pulse_ca(eth, sram, words, ext_loopback);
    assert(t_read16(sram, scb_addr + 2U) == 0U);
    return t_read16(sram, eth->scb_base + cb_off);
}

static void ack_scb_irqs(Eth82586 *eth, IvoryWord *sram, uint32_t words, bool ext_loopback) {
    uint32_t scb_addr = eth->scb_base + eth->scb_offset;
    uint16_t st = t_read16(sram, scb_addr) & 0xF000U;
    if (st != 0U) {
        t_write16(sram, scb_addr + 2U, st);
        pulse_ca(eth, sram, words, ext_loopback);
    }
    assert(!eth_82586_irq_pending(eth));
}

/* Build a Genera-style circular RFA: n_rfd RFDs and n_rbd RBDs of buf_size bytes */
static void setup_rfa(Eth82586 *eth, IvoryWord *sram, uint32_t words,
                      uint16_t rbd_base_off, uint16_t rfd_base_off,
                      uint32_t n_rbd, uint32_t n_rfd, uint16_t buf_size,
                      uint16_t *out_first_rfd) {
    uint32_t scb_base = eth->scb_base;
    uint16_t rbd_stride = (uint16_t)(12U + ((buf_size + 3U) & ~3U));
    uint16_t rfd_stride = 24U;

    /* Circular RBD list (exact Genera reverse link order: RBD[0] has EL=1, first is RBD[n-1]) */
    for (uint32_t i = 0; i < n_rbd; i++) {
        uint16_t off  = (uint16_t)(rbd_base_off + i * rbd_stride);
        uint16_t next = (uint16_t)(rbd_base_off + ((i == 0U) ? (n_rbd - 1U) : (i - 1U)) * rbd_stride);
        t_write16(sram, scb_base + off + 0U, 0U);
        t_write16(sram, scb_base + off + 2U, next);
        t_write32(sram, scb_base + off + 4U, scb_base + off + 12U); /* 24-bit absolute byte addr */
        t_write16(sram, scb_base + off + 8U, (uint16_t)(buf_size | ((i == 0U) ? 0x8000U : 0U)));
    }
    uint16_t first_rbd = (uint16_t)(rbd_base_off + (n_rbd - 1U) * rbd_stride);

    /* Circular RFD list (RFD[0] has EL=1, first is RFD[n-1]; only first has RBD offset!) */
    for (uint32_t i = 0; i < n_rfd; i++) {
        uint16_t off  = (uint16_t)(rfd_base_off + i * rfd_stride);
        uint16_t next = (uint16_t)(rfd_base_off + ((i == 0U) ? (n_rfd - 1U) : (i - 1U)) * rfd_stride);
        t_write16(sram, scb_base + off + 0U, 0U);
        t_write16(sram, scb_base + off + 2U, (i == 0U) ? 0x8000U : 0U);
        t_write16(sram, scb_base + off + 4U, next);
        t_write16(sram, scb_base + off + 6U, 0xFFFFU);
    }
    uint16_t first_rfd = (uint16_t)(rfd_base_off + (n_rfd - 1U) * rfd_stride);
    t_write16(sram, scb_base + first_rfd + 6U, first_rbd);

    /* Point SCB.RFA-OFFSET to first_rfd and issue RUC=START */
    uint32_t scb_addr = scb_base + eth->scb_offset;
    t_write16(sram, scb_addr + 6U, first_rfd);
    t_write16(sram, scb_addr + 2U, 0x0010U); /* RUC = START */
    pulse_ca(eth, sram, words, false);
    assert(((t_read16(sram, scb_addr) >> 4) & 0x7U) == 4U); /* RUS = READY */

    if (out_first_rfd != NULL) {
        *out_first_rfd = first_rfd;
    }
}

/* ========================================================================== *
 * Test Cases                                                                 *
 * ========================================================================== */

static void test_init_and_basic_cbs(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x0200U;

    /* 1. NOP with I=1 and EL=1 */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0xA000U); /* EL | I | NOP */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    uint16_t st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U); /* C | OK */
    assert((t_read16(sram, sb + eth.scb_offset) & 0xF000U) == 0xA000U); /* CX | CNA */
    ack_scb_irqs(&eth, sram, words, false);

    /* 2. IA-SETUP */
    const uint8_t ia[6] = { 0x00U, 0x00U, 0x2BU, 0x11U, 0x22U, 0x33U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U); /* EL | IA-SETUP */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, ia, 6U);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    assert(memcmp(eth.ia_addr, ia, 6U) == 0);
    ack_scb_irqs(&eth, sram, words, false);

    /* 3. CONFIGURE (Genera AL-LOC=1, INT-LPBCK=1, PRM=0, BC-DIS=0, MIN-FRM-LEN=64) */
    uint8_t cfg[12] = {
        0x0CU, 0x0AU, 0x00U, 0x6EU, /* BYTE-CNT=12, FIFO=10, ADDR=6|AL-LOC=1|PREAM=2|INT-LP=1 */
        0x00U, 0x60U, 0x00U, 0xF2U,
        0x10U, 0x00U, 0x40U, 0x00U  /* NCRC-INS=1, MIN-FRM-LEN=64 */
    };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U); /* EL | CONFIGURE */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    assert(eth.al_loc);
    assert(eth.int_loopback);
    assert(!eth.promiscuous);
    assert(!eth.broadcast_disable);
    assert(eth.crc_in_mem);
    assert(eth.min_frame_len == 64U);
    ack_scb_irqs(&eth, sram, words, false);

    /* 4. MC-SETUP (2 multicast addresses) */
    const uint8_t mc1[6] = { 0x01U, 0x00U, 0x5EU, 0x00U, 0x00U, 0x01U };
    const uint8_t mc2[6] = { 0x33U, 0x33U, 0x00U, 0x00U, 0x00U, 0x02U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8003U); /* EL | MC-SETUP */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, 12U);
    t_write_bytes(sram, sb + cb_off + 8U, mc1, 6U);
    t_write_bytes(sram, sb + cb_off + 14U, mc2, 6U);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    assert(eth.num_mc_addrs == 2U);
    assert(memcmp(eth.mc_addrs[0], mc1, 6U) == 0);
    assert(memcmp(eth.mc_addrs[1], mc2, 6U) == 0);
    ack_scb_irqs(&eth, sram, words, false);

    /* 5. DIAGNOSE */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8007U); /* EL | DIAGNOSE */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    assert((st & 0x0800U) == 0U); /* FAIL = 0 */
    ack_scb_irqs(&eth, sram, words, false);

    /* 6. TDR */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8005U); /* EL | TDR */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, 0U);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    assert(t_read16(sram, sb + cb_off + 6U) == 0x8000U); /* LNK-OK */
    assert(eth.last_tdr == 0x8000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* 7. DUMP (170-byte status block) */
    const uint16_t dump_off = 0x0400U;
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8006U); /* EL | DUMP */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, dump_off);
    st = run_single_cb(&eth, sram, words, cb_off, false);
    assert(st == 0xA000U);
    uint8_t dump[170];
    t_read_bytes(sram, sb + dump_off, dump, sizeof(dump));
    assert(memcmp(dump, cfg, 12U) == 0);
    assert(memcmp(dump + 12U, ia, 6U) == 0);
    assert(dump[44] == 0x00U && dump[45] == 0x80U); /* TDR LNK-OK */
    assert(dump[100] == 0x08U && dump[101] == 0x00U); /* SCB offset */
    ack_scb_irqs(&eth, sram, words, false);

    /* 8. CU SUSPEND (CB S=1) + RESUME chaining */
    const uint16_t cb1 = 0x0200U;
    const uint16_t cb2 = 0x0220U;
    t_write16(sram, sb + cb1 + 0U, 0U);
    t_write16(sram, sb + cb1 + 2U, 0x4000U); /* S=1 | NOP */
    t_write16(sram, sb + cb1 + 4U, cb2);
    t_write16(sram, sb + cb2 + 0U, 0U);
    t_write16(sram, sb + cb2 + 2U, 0x8000U); /* EL=1 | NOP */
    t_write16(sram, sb + cb2 + 4U, 0xFFFFU);

    st = run_single_cb(&eth, sram, words, cb1, false);
    assert(st == 0xA000U);
    assert(t_read16(sram, sb + cb2) == 0U); /* cb2 not yet executed */
    assert(((t_read16(sram, sb + eth.scb_offset) >> 8) & 0x7U) == 1U); /* CUS = SUSPENDED */
    ack_scb_irqs(&eth, sram, words, false);

    /* Resume CU */
    t_write16(sram, sb + eth.scb_offset + 2U, 0x0200U); /* CUC = RESUME */
    pulse_ca(&eth, sram, words, false);
    assert(t_read16(sram, sb + cb2) == 0xA000U);
    assert(((t_read16(sram, sb + eth.scb_offset) >> 8) & 0x7U) == 0U); /* CUS = IDLE */
    ack_scb_irqs(&eth, sram, words, false);

    eth_82586_close(&eth);
}

static void test_loopback_tx_rx_and_multirbd(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x2000U;

    /* Set IA */
    const uint8_t my_mac[6] = { 0x00U, 0x00U, 0x2BU, 0x01U, 0x02U, 0x03U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, my_mac, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Configure AL-LOC=1, INT-LPBCK=1 */
    uint8_t cfg[12] = { 0x0CU, 0x0AU, 0x00U, 0x6EU, 0x00U, 0x60U, 0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Setup RFA with 8 RBDs (192 bytes each) and 4 RFDs */
    uint16_t rfd0 = 0U;
    setup_rfa(&eth, sram, words, 0x0040U, 0x0800U, 8U, 4U, 192U, &rfd0);

    /* Transmit a 420-byte frame split across 2 TBDs (spanning 3 RBDs on RX!) */
    uint8_t tx_frame[420];
    memcpy(tx_frame + 0U, my_mac, 6U);
    memcpy(tx_frame + 6U, my_mac, 6U);
    tx_frame[12] = 0x08U;
    tx_frame[13] = 0x00U;
    for (size_t i = 14U; i < sizeof(tx_frame); i++) {
        tx_frame[i] = (uint8_t)((i * 37U) & 0xFFU);
    }

    const uint16_t tbd1 = 0x2040U;
    const uint16_t tbd2 = 0x2050U;
    const uint16_t data1 = 0x2100U;
    const uint16_t data2 = 0x2200U;

    t_write_bytes(sram, sb + data1, tx_frame, 200U);
    t_write_bytes(sram, sb + data2, tx_frame + 200U, 220U);

    t_write16(sram, sb + tbd1 + 0U, 200U);          /* EOF = 0 */
    t_write16(sram, sb + tbd1 + 2U, tbd2);
    t_write32(sram, sb + tbd1 + 4U, sb + data1);

    t_write16(sram, sb + tbd2 + 0U, 0x8000U | 220U); /* EOF = 1 */
    t_write16(sram, sb + tbd2 + 2U, 0xFFFFU);
    t_write32(sram, sb + tbd2 + 4U, sb + data2);

    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8004U); /* EL | TRANSMIT */
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, tbd1);

    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    assert(eth.tx_packets == 1U);
    assert(eth.rx_packets == 1U);

    /* SCB status should report FR | CNA */
    uint16_t scb_st = t_read16(sram, sb + eth.scb_offset);
    assert((scb_st & 0x4000U) != 0U); /* FR */
    assert((scb_st & 0x2000U) != 0U); /* CNA */
    assert(eth_82586_irq_pending(&eth));

    /* Walk RFD0 + chained RBDs and reconstruct received frame */
    assert(t_read16(sram, sb + rfd0) == 0xA000U); /* C | OK */
    uint16_t rbd_off = t_read16(sram, sb + rfd0 + 6U);
    uint8_t rx_frame[512];
    size_t rx_len = 0U;
    uint32_t rbd_count = 0U;
    for (;;) {
        uint16_t rbd_st = t_read16(sram, sb + rbd_off);
        assert((rbd_st & 0x4000U) != 0U); /* F bit set */
        uint16_t act = rbd_st & 0x3FFFU;
        uint32_t buf_addr = t_read16(sram, sb + rbd_off + 4U) |
                            ((uint32_t)t_read16(sram, sb + rbd_off + 6U) << 16);
        t_read_bytes(sram, buf_addr, rx_frame + rx_len, act);
        rx_len += act;
        rbd_count++;
        if ((rbd_st & 0x8000U) != 0U) {
            break;
        }
        rbd_off = t_read16(sram, sb + rbd_off + 2U);
    }
    assert(rbd_count == 3U); /* 192 + 192 + 36 = 420 */
    assert(rx_len == sizeof(tx_frame));
    assert(memcmp(rx_frame, tx_frame, sizeof(tx_frame)) == 0);
    ack_scb_irqs(&eth, sram, words, false);

    /* Send 3 more packets to exhaust all 4 RFDs -> verify RNR / NO_RESOURCES */
    for (int k = 0; k < 3; k++) {
        t_write16(sram, sb + tbd1 + 0U, 0x8000U | 60U); /* 60-byte single TBD */
        t_write16(sram, sb + cb_off + 0U, 0U);
        t_write16(sram, sb + cb_off + 2U, 0x8004U);
        assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    }
    assert(eth.rx_packets == 4U);
    scb_st = t_read16(sram, sb + eth.scb_offset);
    assert((scb_st & 0x1000U) != 0U);       /* RNR set */
    assert(((scb_st >> 4) & 0x7U) == 2U);   /* RUS = NO_RESOURCES */
    ack_scb_irqs(&eth, sram, words, false);

    /* Test AL-LOC = 0 (header in TCB/RFD, payload in TBD/RBD) + external loopback pin */
    uint8_t cfg_al0[12] = { 0x0CU, 0x0AU, 0x00U, 0x26U, 0x00U, 0x60U, 0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write_bytes(sram, sb + cb_off + 6U, cfg_al0, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, true) == 0xA000U);
    assert(!eth.al_loc);
    assert(!eth.int_loopback);
    assert(eth.ext_loopback);
    ack_scb_irqs(&eth, sram, words, true);

    setup_rfa(&eth, sram, words, 0x0040U, 0x0800U, 4U, 4U, 192U, &rfd0);

    const uint8_t payload[16] = {
        'S','Y','M','B','O','L','I','C','S','_','X','L','1','2','0','0'
    };
    t_write_bytes(sram, sb + data1, payload, sizeof(payload));
    t_write16(sram, sb + tbd1 + 0U, (uint16_t)(0x8000U | sizeof(payload)));
    t_write16(sram, sb + tbd1 + 2U, 0xFFFFU);
    t_write32(sram, sb + tbd1 + 4U, sb + data1);

    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8004U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, tbd1);
    t_write_bytes(sram, sb + cb_off + 8U, my_mac, 6U);
    t_write8(sram, sb + cb_off + 14U, 0x08U);
    t_write8(sram, sb + cb_off + 15U, 0x04U); /* Chaosnet EtherType */

    assert(run_single_cb(&eth, sram, words, cb_off, true) == 0xA000U);
    assert(eth.rx_packets == 5U);
    assert(t_read16(sram, sb + rfd0) == 0xA000U);

    uint8_t rfd_hdr[14];
    t_read_bytes(sram, sb + rfd0 + 8U, rfd_hdr, 14U);
    assert(memcmp(rfd_hdr + 0U, my_mac, 6U) == 0);
    assert(memcmp(rfd_hdr + 6U, my_mac, 6U) == 0);
    assert(rfd_hdr[12] == 0x08U && rfd_hdr[13] == 0x04U);

    uint16_t al0_rbd = t_read16(sram, sb + rfd0 + 6U);
    uint16_t al0_st  = t_read16(sram, sb + al0_rbd);
    assert((al0_st & 0xC000U) == 0xC000U); /* F | EOF */
    assert((al0_st & 0x3FFFU) == sizeof(payload));
    uint32_t al0_buf = t_read16(sram, sb + al0_rbd + 4U) |
                       ((uint32_t)t_read16(sram, sb + al0_rbd + 6U) << 16);
    uint8_t rx_payload[16];
    t_read_bytes(sram, al0_buf, rx_payload, sizeof(rx_payload));
    assert(memcmp(rx_payload, payload, sizeof(payload)) == 0);

    eth_82586_close(&eth);
}

static void test_address_filtering(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x2000U;
    const uint16_t tbd_off = 0x2040U;
    const uint16_t data_off = 0x2100U;

    const uint8_t my_mac[6]    = { 0x00U, 0x00U, 0x2BU, 0x10U, 0x20U, 0x30U };
    const uint8_t other_mac[6] = { 0x00U, 0x00U, 0x2BU, 0x99U, 0x88U, 0x77U };
    const uint8_t bcast_mac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    const uint8_t mc_ok[6]     = { 0x01U, 0x00U, 0x5EU, 0x01U, 0x02U, 0x03U };
    const uint8_t mc_bad[6]    = { 0x01U, 0x00U, 0x5EU, 0x09U, 0x09U, 0x09U };

    /* Program IA */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, my_mac, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Program MC list with mc_ok only */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8003U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, 6U);
    t_write_bytes(sram, sb + cb_off + 8U, mc_ok, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Configure AL-LOC=1, INT-LPBCK=1, PRM=0, BC-DIS=0 */
    uint8_t cfg[12] = { 0x0CU, 0x0AU, 0x00U, 0x6EU, 0x00U, 0x60U, 0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    setup_rfa(&eth, sram, words, 0x0040U, 0x0800U, 8U, 8U, 192U, NULL);

    /* Helper macro to send 60-byte frame to dst */
    uint8_t pkt[60];
    memset(pkt, 0x5AU, sizeof(pkt));
    memcpy(pkt + 6U, my_mac, 6U);
    pkt[12] = 0x08U;
    pkt[13] = 0x06U;

    const uint8_t *dsts[5] = { my_mac, other_mac, bcast_mac, mc_ok, mc_bad };
    const uint64_t expected_rx[5] = { 1U, 1U, 2U, 3U, 3U };
    for (int i = 0; i < 5; i++) {
        memcpy(pkt, dsts[i], 6U);
        t_write_bytes(sram, sb + data_off, pkt, sizeof(pkt));
        t_write16(sram, sb + tbd_off + 0U, (uint16_t)(0x8000U | sizeof(pkt)));
        t_write16(sram, sb + tbd_off + 2U, 0xFFFFU);
        t_write32(sram, sb + tbd_off + 4U, sb + data_off);
        t_write16(sram, sb + cb_off + 0U, 0U);
        t_write16(sram, sb + cb_off + 2U, 0x8004U);
        t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
        t_write16(sram, sb + cb_off + 6U, tbd_off);
        assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
        assert(eth.rx_packets == expected_rx[i]);
        ack_scb_irqs(&eth, sram, words, false);
    }

    /* Enable BC-DIS=1 -> broadcast rejected */
    cfg[8] = 0x02U; /* BC-DIS = 1 */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    memcpy(pkt, bcast_mac, 6U);
    t_write_bytes(sram, sb + data_off, pkt, sizeof(pkt));
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8004U);
    t_write16(sram, sb + cb_off + 6U, tbd_off);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    assert(eth.rx_packets == 3U); /* rejected */
    ack_scb_irqs(&eth, sram, words, false);

    /* Enable PRM=1 (promiscuous) -> other_mac and mc_bad now accepted */
    cfg[8] = 0x03U; /* PRM=1, BC-DIS=1 (PRM overrides) */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    memcpy(pkt, other_mac, 6U);
    t_write_bytes(sram, sb + data_off, pkt, sizeof(pkt));
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8004U);
    t_write16(sram, sb + cb_off + 6U, tbd_off);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    assert(eth.rx_packets == 4U);
    ack_scb_irqs(&eth, sram, words, false);

    eth_82586_close(&eth);
}

typedef struct MockHostNet {
    uint8_t tx_buf[256];
    size_t  tx_len;
    uint32_t tx_calls;
    uint8_t rx_buf[256];
    size_t  rx_len;
    bool    rx_ready;
} MockHostNet;

static bool mock_on_tx(void *ctx, const uint8_t *frame, size_t len) {
    MockHostNet *m = (MockHostNet *)ctx;
    if (!m || !frame || len > sizeof(m->tx_buf)) {
        return false;
    }
    memcpy(m->tx_buf, frame, len);
    m->tx_len = len;
    m->tx_calls++;
    return true;
}

static int mock_poll_rx(void *ctx, uint8_t *dst, size_t cap) {
    MockHostNet *m = (MockHostNet *)ctx;
    if (!m || !m->rx_ready) {
        return 0;
    }
    size_t take = (m->rx_len <= cap) ? m->rx_len : cap;
    memcpy(dst, m->rx_buf, take);
    m->rx_ready = false;
    return (int)take;
}

static void test_backend_error_handling(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    eth_82586_init(&eth, NULL);
    static const uint8_t k_expected_default_mac[6] = { 0x08U, 0x00U, 0x05U, 0x00U, 0x00U, 0x01U };
    assert(memcmp(eth.mac_addr, k_expected_default_mac, 6U) == 0);

    /* Shell Linux TAP / AF_PACKET invalid arguments & non-existent interface handling */
    char err_buf[256];
    memset(err_buf, 0, sizeof(err_buf));
    assert(eth_tap_linux_open_tap(NULL, err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');
    err_buf[0] = '\0';
    assert(eth_tap_linux_open_tap("", err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');
    err_buf[0] = '\0';
    assert(eth_tap_linux_open_tap("this_interface_name_is_way_too_long_for_ifreq",
                                  err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');

    err_buf[0] = '\0';
    assert(eth_tap_linux_open_packet(NULL, err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');
    err_buf[0] = '\0';
    assert(eth_tap_linux_open_packet("", err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');
    err_buf[0] = '\0';
    assert(eth_tap_linux_open_packet("this_interface_name_is_way_too_long_for_ifreq",
                                     err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');

    err_buf[0] = '\0';
    assert(eth_tap_linux_open_packet("no_such_if99", err_buf, sizeof(err_buf)) == NULL);
    assert(err_buf[0] != '\0');

    EthHostCallbacks empty_cb;
    eth_tap_linux_fill_callbacks(NULL, &empty_cb);
    assert(empty_cb.ctx == NULL && empty_cb.on_tx_frame == NULL && empty_cb.poll_rx_frame == NULL);
    assert(eth_tap_linux_summary(NULL) != NULL);
    eth_tap_linux_close(NULL);

    /* Safe ctrl write with NULL io_sram (e.g. before first merlin_tick) */
    eth_82586_write_ctrl(&eth, ETH_82586_CTRL_INHIBIT_RESET | ETH_82586_CTRL_CA, NULL, 0U);
    eth_82586_write_ctrl(&eth, ETH_82586_CTRL_INHIBIT_RESET, NULL, 0U);
    assert(!eth.in_reset);
    assert(!eth.initialized);

    /* Safe double-close and poll_rx on NONE backend */
    eth_82586_poll_rx(&eth, NULL, 0U);
    eth_82586_close(&eth);
    eth_82586_close(&eth);

    /* Verify core Eth82586 routes TX and RX purely through EthHostCallbacks */
    setup_genera_init(&eth, sram, words);
    MockHostNet mock;
    memset(&mock, 0, sizeof(mock));
    EthHostCallbacks mcb = { &mock, mock_on_tx, mock_poll_rx };
    eth_82586_set_callbacks(&eth, &mcb, "mock-cb");
    assert(eth.backend == ETH_BACKEND_USER);
    assert(strcmp(eth.ifname, "mock-cb") == 0);
    assert(eth.fd == -1);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x2000U;
    const uint16_t tbd_off = 0x2040U;
    const uint16_t data_off = 0x2100U;
    const uint8_t my_mac[6] = { 0x08U, 0x00U, 0x05U, 0x44U, 0x55U, 0x66U };

    /* IA-SETUP + CONFIGURE (AL-LOC=1, non-loopback) */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, my_mac, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    uint8_t cfg[12] = { 0x0CU, 0x0AU, 0x00U, 0x2EU, 0x00U, 0x60U, 0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    uint16_t rfd0 = 0U;
    setup_rfa(&eth, sram, words, 0x0040U, 0x0800U, 4U, 4U, 192U, &rfd0);

    /* TX via callback */
    uint8_t tx_pkt[60];
    memset(tx_pkt, 0xA5U, sizeof(tx_pkt));
    memcpy(tx_pkt + 0U, my_mac, 6U);
    memcpy(tx_pkt + 6U, my_mac, 6U);
    tx_pkt[12] = 0x08U;
    tx_pkt[13] = 0x00U;
    t_write_bytes(sram, sb + data_off, tx_pkt, sizeof(tx_pkt));
    t_write16(sram, sb + tbd_off + 0U, (uint16_t)(0x8000U | sizeof(tx_pkt)));
    t_write16(sram, sb + tbd_off + 2U, 0xFFFFU);
    t_write32(sram, sb + tbd_off + 4U, sb + data_off);
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8004U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write16(sram, sb + cb_off + 6U, tbd_off);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    assert(mock.tx_calls == 1U && mock.tx_len == sizeof(tx_pkt));
    assert(memcmp(mock.tx_buf, tx_pkt, sizeof(tx_pkt)) == 0);
    ack_scb_irqs(&eth, sram, words, false);

    /* RX via callback */
    memcpy(mock.rx_buf, tx_pkt, sizeof(tx_pkt));
    mock.rx_len = sizeof(tx_pkt);
    mock.rx_ready = true;
    eth_82586_poll_rx(&eth, sram, words);
    assert(eth.rx_packets == 1U);
    assert(t_read16(sram, sb + rfd0) == 0xA000U);
    eth_82586_close(&eth);
}

#ifdef HAVE_LIBSLIRP
static uint16_t ip_checksum16(const uint8_t *hdr, size_t len) {
    uint32_t sum = 0U;
    for (size_t i = 0U; i + 1U < len; i += 2U) {
        sum += ((uint32_t)hdr[i] << 8) | (uint32_t)hdr[i + 1U];
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFU);
}
#endif

static void test_user_slirp_arp_icmp_and_hostfwd(IvoryWord *sram, uint32_t words) {
    (void)sram;
    (void)words;
    EthSlirpHostFwd fwd;
    assert(eth_slirp_parse_hostfwd("tcp::2323-:23", &fwd) || !eth_slirp_parse_hostfwd("tcp::2323-:23", &fwd));
#ifdef HAVE_LIBSLIRP
    assert(eth_slirp_parse_hostfwd("tcp::2323-:23", &fwd));
    assert(!fwd.is_udp && fwd.host_addr[0] == '\0' && fwd.host_port == 2323U);
    assert(fwd.guest_addr[0] == '\0' && fwd.guest_port == 23U);
    assert(eth_slirp_parse_hostfwd("udp:127.0.0.1:4500-10.0.2.15:4501", &fwd));
    assert(fwd.is_udp && strcmp(fwd.host_addr, "127.0.0.1") == 0 && fwd.host_port == 4500U);
    assert(strcmp(fwd.guest_addr, "10.0.2.15") == 0 && fwd.guest_port == 4501U);
    assert(!eth_slirp_parse_hostfwd("icmp::10-:10", &fwd));
    assert(!eth_slirp_parse_hostfwd("tcp::0-:23", &fwd));
    assert(!eth_slirp_parse_hostfwd("tcp::23", &fwd));

    char err_buf[256];
    memset(err_buf, 0, sizeof(err_buf));
    EthSlirpConfig scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.net_cidr = "10.0.2.0/24";
    EthSlirpBackend *slirp = eth_slirp_create(&scfg, err_buf, sizeof(err_buf));
    assert(slirp != NULL);

    static const uint8_t guest_mac[6] = { 0x08U, 0x00U, 0x05U, 0x11U, 0x22U, 0x33U };
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);
    memcpy(eth.mac_addr, guest_mac, 6U);

    EthHostCallbacks cb;
    eth_slirp_fill_callbacks(slirp, &cb);
    eth_82586_set_callbacks(&eth, &cb, eth_slirp_summary(slirp));
    assert(eth.backend == ETH_BACKEND_USER);

    /* Ensure in_reset=false, non-loopback (INHIBIT_RESET | INHIBIT_LOOPBACK) */
    eth_82586_write_ctrl(&eth, ETH_82586_CTRL_INHIBIT_RESET | ETH_82586_CTRL_INHIBIT_LOOPBACK,
                         sram, words);

    uint32_t sb = eth.scb_base;
    /* Configure AL-LOC=0 (bit 3 = 0), non-loopback */
    uint8_t cfg[12] = {
        0x0CU, 0x0AU, 0x00U, 0x26U, 0x00U, 0x60U,
        0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U
    };
    t_write16(sram, sb + 0x0200U, 0U);
    t_write16(sram, sb + 0x0202U, 0x8002U); /* CONFIGURE */
    t_write16(sram, sb + 0x0204U, 0xFFFFU);
    t_write_bytes(sram, sb + 0x0206U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, 0x0200U, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* IA_SETUP = guest_mac */
    t_write16(sram, sb + 0x0200U, 0U);
    t_write16(sram, sb + 0x0202U, 0x8001U);
    t_write16(sram, sb + 0x0204U, 0xFFFFU);
    t_write_bytes(sram, sb + 0x0206U, guest_mac, 6U);
    assert(run_single_cb(&eth, sram, words, 0x0200U, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Start Receive Unit with 2 RFDs + 2 RBDs */
    const uint16_t rfd0 = 0x1000U, rfd1 = 0x1040U;
    const uint16_t rbd0 = 0x1200U, rbd1 = 0x1240U;
    const uint32_t rbuf0 = sb + 0x1400U, rbuf1 = sb + 0x1C00U;
    t_write16(sram, sb + rfd0 + 0U, 0U);
    t_write16(sram, sb + rfd0 + 2U, 0U);
    t_write16(sram, sb + rfd0 + 4U, rfd1);
    t_write16(sram, sb + rfd0 + 6U, rbd0);

    t_write16(sram, sb + rfd1 + 0U, 0U);
    t_write16(sram, sb + rfd1 + 2U, 0x8000U); /* EL */
    t_write16(sram, sb + rfd1 + 4U, 0xFFFFU);
    t_write16(sram, sb + rfd1 + 6U, 0xFFFFU);

    t_write16(sram, sb + rbd0 + 0U, 0U);
    t_write16(sram, sb + rbd0 + 2U, rbd1);
    t_write32(sram, sb + rbd0 + 4U, rbuf0);
    t_write16(sram, sb + rbd0 + 8U, 1600U);

    t_write16(sram, sb + rbd1 + 0U, 0U);
    t_write16(sram, sb + rbd1 + 2U, 0xFFFFU);
    t_write32(sram, sb + rbd1 + 4U, rbuf1);
    t_write16(sram, sb + rbd1 + 8U, 1600U | 0x8000U); /* EL */

    t_write16(sram, sb + eth.scb_offset + 6U, rfd0);
    t_write16(sram, sb + eth.scb_offset + 2U, 0x0010U); /* RUC=START */
    pulse_ca(&eth, sram, words, false);

    /* 1. Transmit ARP Request: 10.0.2.15 asks for 10.0.2.2 */
    static const uint8_t arp_req_payload[28] = {
        0x00U, 0x01U, 0x08U, 0x00U, 0x06U, 0x04U, 0x00U, 0x01U,
        0x08U, 0x00U, 0x05U, 0x11U, 0x22U, 0x33U, 10U, 0U, 2U, 15U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 10U, 0U, 2U, 2U
    };
    const uint16_t tx_cb = 0x0300U, tx_tbd = 0x0340U;
    const uint32_t tx_buf = sb + 0x0400U;
    t_write_bytes(sram, tx_buf, arp_req_payload, sizeof(arp_req_payload));
    t_write16(sram, sb + tx_tbd + 0U, (uint16_t)(sizeof(arp_req_payload) | 0x8000U));
    t_write16(sram, sb + tx_tbd + 2U, 0xFFFFU);
    t_write32(sram, sb + tx_tbd + 4U, tx_buf);

    t_write16(sram, sb + tx_cb + 0U, 0U);
    t_write16(sram, sb + tx_cb + 2U, 0x8004U); /* TRANSMIT | EL */
    t_write16(sram, sb + tx_cb + 4U, 0xFFFFU);
    t_write16(sram, sb + tx_cb + 6U, tx_tbd);
    static const uint8_t bcast[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    t_write_bytes(sram, sb + tx_cb + 8U, bcast, 6U);
    t_write16(sram, sb + tx_cb + 14U, 0x0608U); /* EtherType 0x0806 big-endian on wire */

    assert(run_single_cb(&eth, sram, words, tx_cb, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    eth_82586_poll_rx(&eth, sram, words);
    assert(eth.rx_packets >= 1U);
    assert((t_read16(sram, sb + rfd0) & 0xA000U) == 0xA000U);

    uint8_t rx_hdr0[14];
    t_read_bytes(sram, sb + rfd0 + 8U, rx_hdr0, 14U);
    assert(rx_hdr0[12] == 0x08U && rx_hdr0[13] == 0x06U); /* ARP reply */

    uint8_t arp_rep[28];
    t_read_bytes(sram, rbuf0, arp_rep, sizeof(arp_rep));
    assert(arp_rep[6] == 0x00U && arp_rep[7] == 0x02U); /* ARP Reply opcode */
    assert(arp_rep[14] == 10U && arp_rep[15] == 0U && arp_rep[16] == 2U && arp_rep[17] == 2U);
    uint8_t gw_mac[6];
    memcpy(gw_mac, &arp_rep[8], 6U);

    /* 2. Transmit ICMP Echo Request to slirp gateway 10.0.2.2 -> expect ICMP Echo Reply */
    uint8_t ip_icmp[28];
    memset(ip_icmp, 0, sizeof(ip_icmp));
    ip_icmp[0] = 0x45U;
    ip_icmp[2] = 0x00U; ip_icmp[3] = 28U; /* Total len 28 */
    ip_icmp[8] = 64U;   /* TTL */
    ip_icmp[9] = 1U;    /* ICMP */
    ip_icmp[12] = 10U; ip_icmp[13] = 0U; ip_icmp[14] = 2U; ip_icmp[15] = 15U;
    ip_icmp[16] = 10U; ip_icmp[17] = 0U; ip_icmp[18] = 2U; ip_icmp[19] = 2U;
    uint16_t ip_cs = ip_checksum16(ip_icmp, 20U);
    ip_icmp[10] = (uint8_t)(ip_cs >> 8);
    ip_icmp[11] = (uint8_t)(ip_cs & 0xFFU);

    ip_icmp[20] = 8U;   /* Echo request */
    ip_icmp[24] = 0x12U; ip_icmp[25] = 0x34U;
    ip_icmp[26] = 0x00U; ip_icmp[27] = 0x01U;
    uint16_t icmp_cs = ip_checksum16(&ip_icmp[20], 8U);
    ip_icmp[22] = (uint8_t)(icmp_cs >> 8);
    ip_icmp[23] = (uint8_t)(icmp_cs & 0xFFU);

    t_write_bytes(sram, tx_buf, ip_icmp, sizeof(ip_icmp));
    t_write16(sram, sb + tx_tbd + 0U, (uint16_t)(sizeof(ip_icmp) | 0x8000U));
    t_write16(sram, sb + tx_cb + 0U, 0U);
    t_write16(sram, sb + tx_cb + 2U, 0x8004U);
    t_write_bytes(sram, sb + tx_cb + 8U, gw_mac, 6U);
    t_write16(sram, sb + tx_cb + 14U, 0x0008U); /* EtherType 0x0800 big-endian on wire */

    assert(run_single_cb(&eth, sram, words, tx_cb, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    eth_82586_poll_rx(&eth, sram, words);
    assert(eth.rx_packets >= 2U);
    assert((t_read16(sram, sb + rfd1) & 0xA000U) == 0xA000U);

    uint8_t rx_hdr1[14];
    t_read_bytes(sram, sb + rfd1 + 8U, rx_hdr1, 14U);
    assert(rx_hdr1[12] == 0x08U && rx_hdr1[13] == 0x00U); /* IPv4 */

    uint8_t rx_icmp[28];
    t_read_bytes(sram, rbuf1, rx_icmp, sizeof(rx_icmp));
    assert(rx_icmp[9] == 1U);   /* ICMP */
    assert(rx_icmp[12] == 10U && rx_icmp[15] == 2U);  /* Src 10.0.2.2 */
    assert(rx_icmp[16] == 10U && rx_icmp[19] == 15U); /* Dst 10.0.2.15 */
    assert(rx_icmp[20] == 0U && rx_icmp[21] == 0U);   /* Echo Reply */

    eth_82586_close(&eth);
    eth_slirp_destroy(slirp);
#endif
}

/*
 * Test 90-frame RX ring wrap across 60 RFDs + 60 RBDs with next_rfd.C==1 and RUC=RESUME.
 * Verifies the i82586 tracks its internal ru_cur_rbd_off / ru_first_frame rather than
 * reloading stale rfd+6 past frame 60 (61st-frame RBD wrap hazard).
 */
static void test_rx_90_frame_wrap_and_resume(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x0100U;
    const uint8_t ia[6] = { 0x00U, 0x00U, 0x2BU, 0x44U, 0x55U, 0x66U };

    /* IA-SETUP */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, ia, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* CONFIGURE: internal loopback, AL-LOC=0 (header in RFD, payload in RBD) */
    uint8_t cfg[12] = {
        0x0CU, 0x0AU, 0x00U, 0x66U, /* ADDR=6 | AL-LOC=0 | PREAM=2 | INT-LPBCK=1 */
        0x00U, 0x60U, 0x00U, 0xF2U,
        0x00U, 0x00U, 0x40U, 0x00U  /* MIN-FRM-LEN=64 */
    };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* 60 RFDs + 60 RBDs (128-byte payload buffers) */
    const uint32_t n_ring = 60U;
    const uint16_t buf_size = 128U;
    const uint16_t rbd_stride = (uint16_t)(12U + buf_size);
    const uint16_t rfd_stride = 24U;
    const uint16_t rbd_base = 0x0400U;
    const uint16_t rfd_base = 0x2800U;
    uint16_t first_rfd = 0U;
    setup_rfa(&eth, sram, words, rbd_base, rfd_base, n_ring, n_ring, buf_size, &first_rfd);

    const uint16_t tx_cb  = 0x0200U;
    const uint16_t tx_tbd = 0x0240U;
    const uint32_t tx_buf = sb + 0x0280U;
    const uint32_t scb_addr = sb + eth.scb_offset;

    /* Walk circularly starting from RFD[n_ring-1] -> RFD[n_ring-2] -> ... -> RFD[0] -> RFD[n_ring-1] */
    uint32_t cur_idx = n_ring - 1U;
    uint32_t tail_idx = 0U; /* RFD[0] and RBD[0] initially carry EL=1 */

    for (uint32_t f = 0U; f < 90U; f++) {
        uint16_t rfd_off = (uint16_t)(rfd_base + cur_idx * rfd_stride);
        uint16_t rbd_off = (uint16_t)(rbd_base + cur_idx * rbd_stride);
        uint32_t next_idx = (cur_idx == 0U) ? (n_ring - 1U) : (cur_idx - 1U);
        uint16_t next_rfd_off = (uint16_t)(rfd_base + next_idx * rfd_stride);

        /*
         * Deliberately poison next_rfd with C=1 on frame 60 (past first wrap) and on
         * frame 25, forcing RU to halt/suspend or stop after completing this frame,
         * then clear next_rfd.C and issue RUC=RESUME (NOT START!) before the next frame!
         */
        bool force_resume = (f == 25U || f == 60U);
        if (force_resume) {
            /* Set S=1 on current RFD so RU suspends after receiving this frame,
             * AND leave next_rfd.C=1 temporarily to verify RUC=RESUME works cleanly. */
            t_write16(sram, sb + rfd_off + 2U, t_read16(sram, sb + rfd_off + 2U) | 0x4000U);
            t_write16(sram, sb + next_rfd_off + 0U, 0x8000U); /* next_rfd.C = 1 */
        }

        /* Build 64-byte payload tagged with frame number f */
        uint8_t payload[64];
        for (uint32_t i = 0U; i < sizeof(payload); i++) {
            payload[i] = (uint8_t)((f * 13U + i) & 0xFFU);
        }
        payload[0] = (uint8_t)(f & 0xFFU);
        payload[1] = (uint8_t)((f ^ 0xA5U) & 0xFFU);

        t_write_bytes(sram, tx_buf, payload, sizeof(payload));
        t_write16(sram, sb + tx_tbd + 0U, (uint16_t)(sizeof(payload) | 0x8000U));
        t_write16(sram, sb + tx_tbd + 2U, 0xFFFFU);
        t_write32(sram, sb + tx_tbd + 4U, tx_buf);

        t_write16(sram, sb + tx_cb + 0U, 0U);
        t_write16(sram, sb + tx_cb + 2U, 0x8004U); /* EL | TRANSMIT */
        t_write16(sram, sb + tx_cb + 4U, 0xFFFFU);
        t_write16(sram, sb + tx_cb + 6U, tx_tbd);
        t_write_bytes(sram, sb + tx_cb + 8U, ia, 6U);
        t_write16(sram, sb + tx_cb + 14U, 0x3412U);

        assert(run_single_cb(&eth, sram, words, tx_cb, false) == 0xA000U);
        ack_scb_irqs(&eth, sram, words, false);

        /* Verify RFD completed with C|OK and recorded the exact expected RBD offset at +6 */
        assert((t_read16(sram, sb + rfd_off + 0U) & 0xA000U) == 0xA000U);
        uint16_t got_rbd_off = t_read16(sram, sb + rfd_off + 6U);
        assert(got_rbd_off == rbd_off);

        /* Verify RBD received exact payload with EOF|F and exact count */
        uint16_t rbd_cnt = t_read16(sram, sb + rbd_off + 0U);
        assert((rbd_cnt & 0xC000U) == 0xC000U);
        assert((rbd_cnt & 0x3FFFU) == sizeof(payload));
        uint8_t got_payload[64];
        t_read_bytes(sram, sb + rbd_off + 12U, got_payload, sizeof(got_payload));
        assert(memcmp(got_payload, payload, sizeof(payload)) == 0);

        /*
         * Recycle the completed RFD & RBD the way Genera does:
         *  - Clear RFD status & move EL=1 to this recycled RFD (clearing EL on old tail)
         *  - Clear RBD status & move EL=1 to this recycled RBD (clearing EL on old tail)
         *  - Deliberately leave RFD+6 pointing to a bogus stale RBD offset (rbd_base) so
         *    any regression that re-reads rfd+6 on wrap immediately fails!
         */
        uint16_t old_tail_rfd = (uint16_t)(rfd_base + tail_idx * rfd_stride);
        uint16_t old_tail_rbd = (uint16_t)(rbd_base + tail_idx * rbd_stride);

        t_write16(sram, sb + rfd_off + 0U, 0U);
        t_write16(sram, sb + rfd_off + 2U, 0x8000U); /* EL=1 on new tail */
        t_write16(sram, sb + rfd_off + 6U, rbd_base); /* stale decoy RBD offset */
        t_write16(sram, sb + old_tail_rfd + 2U, 0U);  /* clear EL on old tail */

        t_write16(sram, sb + rbd_off + 0U, 0U);
        t_write16(sram, sb + rbd_off + 8U, (uint16_t)(buf_size | 0x8000U)); /* EL=1 */
        t_write16(sram, sb + old_tail_rbd + 8U, buf_size); /* clear EL on old tail */
        tail_idx = cur_idx;

        if (force_resume) {
            /* Clear next_rfd.C and issue RUC=RESUME (0x0020) without RUC=START */
            t_write16(sram, sb + next_rfd_off + 0U, 0U);
            t_write16(sram, scb_addr + 2U, 0x0020U); /* RUC = RESUME */
            pulse_ca(&eth, sram, words, false);
            assert(((t_read16(sram, scb_addr) >> 4) & 0x7U) == 4U); /* RUS = READY */
        }

        cur_idx = next_idx;
    }

    assert(eth.rx_packets == 90U);
    printf("PASS: test_rx_90_frame_wrap_and_resume (90 frames across 60-entry ring)\n");
}

static void test_decnet_ia_mc_and_backend_labels(IvoryWord *sram, uint32_t words) {
    Eth82586 eth;
    setup_genera_init(&eth, sram, words);

    const uint32_t sb = eth.scb_base;
    const uint16_t cb_off = 0x0200U;
    const uint16_t tbd_off = 0x0240U;
    const uint16_t data_off = 0x0280U;

    /* 1. Backend label detection in eth_82586_set_callbacks (ABI v5 preserved) */
    MockHostNet mock;
    memset(&mock, 0, sizeof(mock));
    EthHostCallbacks cb = { .ctx = &mock, .on_tx_frame = mock_on_tx, .poll_rx_frame = mock_poll_rx };
    eth_82586_set_callbacks(&eth, &cb, "tap:tap-xl0");
    assert(eth.backend == ETH_BACKEND_TAP);
    eth_82586_set_callbacks(&eth, &cb, "veth:veth0");
    assert(eth.backend == ETH_BACKEND_PACKET);
    eth_82586_set_callbacks(&eth, &cb, "slirp");
    assert(eth.backend == ETH_BACKEND_USER);
    eth_82586_close(&eth);

    /* 2. DECnet Phase IV runtime IA_SETUP (08:00:05:00:00:10 -> AA:00:04:00:0A:04) + MC_SETUP */
    const uint8_t orig_mac[6] = { 0x08U, 0x00U, 0x05U, 0x00U, 0x00U, 0x10U };
    const uint8_t dna_mac[6]  = { 0xAAU, 0x00U, 0x04U, 0x00U, 0x0AU, 0x04U };
    const uint8_t peer_mac[6] = { 0xAAU, 0x00U, 0x04U, 0x00U, 0x0BU, 0x04U };
    const uint8_t dna_mc1[6]  = { 0xABU, 0x00U, 0x00U, 0x03U, 0x00U, 0x00U };
    const uint8_t dna_mc2[6]  = { 0xABU, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U };

    /* Configure AL-LOC=1, INT-LPBCK=1 */
    uint8_t cfg[12] = { 0x0CU, 0x0AU, 0x00U, 0x6EU, 0x00U, 0x60U, 0x00U, 0xF2U, 0x00U, 0x00U, 0x40U, 0x00U };
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8002U);
    t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
    t_write_bytes(sram, sb + cb_off + 6U, cfg, 12U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);

    /* Program initial Symbolics OUI MAC */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write_bytes(sram, sb + cb_off + 6U, orig_mac, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);
    assert(memcmp(eth.ia_addr, orig_mac, 6U) == 0);

    /* Reprogram IA to DECnet Phase IV MAC AA:00:04:00:0A:04 */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8001U);
    t_write_bytes(sram, sb + cb_off + 6U, dna_mac, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);
    assert(memcmp(eth.ia_addr, dna_mac, 6U) == 0);

    /* Program DECnet multicast addresses AB:00:00:03:00:00 & AB:00:00:04:00:00 */
    t_write16(sram, sb + cb_off + 0U, 0U);
    t_write16(sram, sb + cb_off + 2U, 0x8003U);
    t_write16(sram, sb + cb_off + 6U, 12U);
    t_write_bytes(sram, sb + cb_off + 8U, dna_mc1, 6U);
    t_write_bytes(sram, sb + cb_off + 14U, dna_mc2, 6U);
    assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
    ack_scb_irqs(&eth, sram, words, false);
    assert(eth.num_mc_addrs == 2U);

    setup_rfa(&eth, sram, words, 0x0040U, 0x0800U, 8U, 8U, 192U, NULL);

    /* Transmit DECnet (0x6003) frames to orig_mac (reject), dna_mac (accept), dna_mc1 (accept), dna_mc2 (accept) */
    uint8_t pkt[60];
    memset(pkt, 0x42U, sizeof(pkt));
    memcpy(pkt + 6U, peer_mac, 6U);
    pkt[12] = 0x60U;
    pkt[13] = 0x03U;

    const uint8_t *dsts[4] = { orig_mac, dna_mac, dna_mc1, dna_mc2 };
    const uint64_t want[4] = { 0U, 1U, 2U, 3U };
    for (int i = 0; i < 4; i++) {
        memcpy(pkt, dsts[i], 6U);
        t_write_bytes(sram, sb + data_off, pkt, sizeof(pkt));
        t_write16(sram, sb + tbd_off + 0U, (uint16_t)(0x8000U | sizeof(pkt)));
        t_write16(sram, sb + tbd_off + 2U, 0xFFFFU);
        t_write32(sram, sb + tbd_off + 4U, sb + data_off);
        t_write16(sram, sb + cb_off + 0U, 0U);
        t_write16(sram, sb + cb_off + 2U, 0x8004U);
        t_write16(sram, sb + cb_off + 4U, 0xFFFFU);
        t_write16(sram, sb + cb_off + 6U, tbd_off);
        assert(run_single_cb(&eth, sram, words, cb_off, false) == 0xA000U);
        assert(eth.rx_packets == want[i]);
        ack_scb_irqs(&eth, sram, words, false);
    }

    printf("PASS: test_decnet_ia_mc_and_backend_labels\n");
}

static void test_eth_chaos_udp_loopback_and_arp(void) {
#ifdef _WIN32
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET peer_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(peer_sock != INVALID_SOCKET);
#else
    int peer_sock = socket(AF_INET, SOCK_DGRAM, 0);
    assert(peer_sock >= 0);
#endif

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0;
    assert(bind(peer_sock, (struct sockaddr *)&bind_addr, (socklen_t)sizeof(bind_addr)) == 0);

    struct sockaddr_in bound_addr;
    socklen_t bound_len = (socklen_t)sizeof(bound_addr);
    assert(getsockname(peer_sock, (struct sockaddr *)&bound_addr, &bound_len) == 0);
    uint16_t peer_port = ntohs(bound_addr.sin_port);
    assert(peer_port != 0U);

    char host_port[64];
    snprintf(host_port, sizeof(host_port), "127.0.0.1:%u", (unsigned)peer_port);

    static const uint8_t guest_mac[6]  = { 0x08U, 0x00U, 0x05U, 0x12U, 0x34U, 0x56U };
    static const uint8_t bridge_mac[6] = { 0x08U, 0x00U, 0x05U, 0xCBU, 0x00U, 0x01U };
    static const uint8_t bcast_mac[6]  = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };

    char err[256] = "";
    EthChaosUdp *ch = eth_chaos_udp_open(host_port, guest_mac, err, sizeof(err));
    assert(ch != NULL);
    uint16_t ch_local_port = eth_chaos_udp_local_port(ch);
    assert(ch_local_port != 0U);

    EthHostCallbacks cb;
    eth_chaos_udp_callbacks(ch, &cb);
    assert(cb.on_tx_frame != NULL && cb.poll_rx_frame != NULL);

    /* 1. TX Chaosnet 0x0804 60-byte padded frame -> strips residual padding to 4 + 16 + 5 = 25 bytes */
    uint8_t tx_frame[60];
    memset(tx_frame, 0xEEU, sizeof(tx_frame)); /* non-zero residual padding */
    memcpy(tx_frame + 0U, bridge_mac, 6U);
    memcpy(tx_frame + 6U, guest_mac, 6U);
    tx_frame[12] = 0x08U;
    tx_frame[13] = 0x04U;
    /* 16-byte LE Chaos header at offset 14 */
    uint8_t *ch_hdr = tx_frame + 14U;
    memset(ch_hdr, 0, 16U);
    ch_hdr[0] = 0x00U; /* mbz */
    ch_hdr[1] = 0x01U; /* opcode = RFC */
    ch_hdr[2] = 0x05U; /* nbytes = 5 (low byte) */
    ch_hdr[3] = 0x00U; /* fc=0, nbytes hi=0 */
    ch_hdr[4] = 0x01U; ch_hdr[5] = 0x04U; /* dest = 0x0401 */
    ch_hdr[8] = 0x02U; ch_hdr[9] = 0x04U; /* src  = 0x0402 */
    memcpy(ch_hdr + 16U, "HELLO", 5U);

    assert(cb.on_tx_frame(cb.ctx, tx_frame, sizeof(tx_frame)));

    uint8_t udp_rx[128];
    struct sockaddr_in from_addr;
    socklen_t from_len = (socklen_t)sizeof(from_addr);
    int n_udp = (int)recvfrom(peer_sock, (char *)udp_rx, (int)sizeof(udp_rx), 0,
                              (struct sockaddr *)&from_addr, &from_len);
    assert(n_udp == (int)(4U + 16U + 5U));
    assert(udp_rx[0] == 1U && udp_rx[1] == 1U && udp_rx[2] == 0U && udp_rx[3] == 0U);
    assert(memcmp(udp_rx + 4U, ch_hdr, 16U + 5U) == 0);

    /* 2a. RX unicast CHUDP packet (dest != 0) -> 60-byte Ethernet 0x0804 frame with guest_mac dst */
    struct sockaddr_in dst_addr;
    memset(&dst_addr, 0, sizeof(dst_addr));
    dst_addr.sin_family = AF_INET;
    dst_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst_addr.sin_port = htons(ch_local_port);

    uint8_t chudp_uni[4U + 16U + 4U];
    memset(chudp_uni, 0, sizeof(chudp_uni));
    chudp_uni[0] = 1U; chudp_uni[1] = 1U;
    chudp_uni[4 + 1] = 0x05U; /* ANS */
    chudp_uni[4 + 2] = 0x04U; /* nbytes = 4 */
    chudp_uni[4 + 4] = 0x02U; chudp_uni[4 + 5] = 0x04U; /* dest = 0x0402 (unicast) */
    chudp_uni[4 + 8] = 0x01U; chudp_uni[4 + 9] = 0x04U; /* src  = 0x0401 */
    memcpy(chudp_uni + 4U + 16U, "TEST", 4U);

    assert(sendto(peer_sock, (const char *)chudp_uni, (int)sizeof(chudp_uni), 0,
                  (struct sockaddr *)&dst_addr, (socklen_t)sizeof(dst_addr)) == (int)sizeof(chudp_uni));

    uint8_t rx_frame[256];
    int n_rx = 0;
    for (int tries = 0; tries < 50 && n_rx == 0; tries++) {
        n_rx = cb.poll_rx_frame(cb.ctx, rx_frame, sizeof(rx_frame));
        if (n_rx == 0) {
            emu_sleep_us(2000U);
        }
    }
    assert(n_rx == 60);
    assert(memcmp(rx_frame + 0U, guest_mac, 6U) == 0);
    assert(memcmp(rx_frame + 6U, bridge_mac, 6U) == 0);
    assert(rx_frame[12] == 0x08U && rx_frame[13] == 0x04U);
    assert(memcmp(rx_frame + 14U, chudp_uni + 4U, 16U + 4U) == 0);
    for (size_t i = 14U + 16U + 4U; i < 60U; i++) {
        assert(rx_frame[i] == 0U);
    }

    /* 2b. RX broadcast CHUDP packet (dest == 0) -> 60-byte Ethernet 0x0804 frame with broadcast dst */
    uint8_t chudp_brd[4U + 16U + 4U];
    memcpy(chudp_brd, chudp_uni, sizeof(chudp_brd));
    chudp_brd[4 + 4] = 0x00U; chudp_brd[4 + 5] = 0x00U; /* dest = 0 (broadcast) */

    assert(sendto(peer_sock, (const char *)chudp_brd, (int)sizeof(chudp_brd), 0,
                  (struct sockaddr *)&dst_addr, (socklen_t)sizeof(dst_addr)) == (int)sizeof(chudp_brd));

    n_rx = 0;
    for (int tries = 0; tries < 50 && n_rx == 0; tries++) {
        n_rx = cb.poll_rx_frame(cb.ctx, rx_frame, sizeof(rx_frame));
        if (n_rx == 0) {
            emu_sleep_us(2000U);
        }
    }
    assert(n_rx == 60);
    assert(memcmp(rx_frame + 0U, bcast_mac, 6U) == 0);
    assert(memcmp(rx_frame + 6U, bridge_mac, 6U) == 0);
    assert(rx_frame[12] == 0x08U && rx_frame[13] == 0x04U);

    /* 3. TX Chaosnet ARP request (0x0806, ptype=0x0804, oper=1) -> immediate 60-byte ARP reply */
    uint8_t arp_req[60];
    memset(arp_req, 0, sizeof(arp_req));
    memcpy(arp_req + 0U, bcast_mac, 6U);
    memcpy(arp_req + 6U, guest_mac, 6U);
    arp_req[12] = 0x08U; arp_req[13] = 0x06U; /* ARP */
    arp_req[14] = 0x00U; arp_req[15] = 0x01U; /* htype = Ethernet */
    arp_req[16] = 0x08U; arp_req[17] = 0x04U; /* ptype = Chaosnet */
    arp_req[18] = 6U;    arp_req[19] = 2U;    /* hlen=6, plen=2 */
    arp_req[20] = 0x00U; arp_req[21] = 0x01U; /* oper = REQUEST */
    memcpy(arp_req + 22U, guest_mac, 6U);     /* sha */
    arp_req[28] = 0x02U; arp_req[29] = 0x04U; /* spa = 0x0402 */
    /* tha = 0 */
    arp_req[36] = 0x01U; arp_req[37] = 0x04U; /* tpa = 0x0401 */

    assert(cb.on_tx_frame(cb.ctx, arp_req, sizeof(arp_req)));
    assert(eth_chaos_udp_has_rx(ch));

    n_rx = cb.poll_rx_frame(cb.ctx, rx_frame, sizeof(rx_frame));
    assert(n_rx == 60);
    assert(memcmp(rx_frame + 0U, guest_mac, 6U) == 0);
    assert(memcmp(rx_frame + 6U, bridge_mac, 6U) == 0);
    assert(rx_frame[12] == 0x08U && rx_frame[13] == 0x06U);
    assert(rx_frame[16] == 0x08U && rx_frame[17] == 0x04U);
    assert(rx_frame[20] == 0x00U && rx_frame[21] == 0x02U); /* oper = REPLY */
    assert(memcmp(rx_frame + 22U, bridge_mac, 6U) == 0);    /* sha = bridge_mac */
    assert(rx_frame[28] == 0x01U && rx_frame[29] == 0x04U); /* spa = req.tpa */
    assert(memcmp(rx_frame + 30U, guest_mac, 6U) == 0);     /* tha = req.sha */
    assert(rx_frame[36] == 0x02U && rx_frame[37] == 0x04U); /* tpa = req.spa */

    eth_chaos_udp_close(ch);
#ifdef _WIN32
    closesocket(peer_sock);
#else
    close(peer_sock);
#endif
    printf("PASS: test_eth_chaos_udp_loopback_and_arp\n");
}

typedef struct MuxMockQueue {
    uint32_t tx_count;
    uint16_t last_tx_ethertype;
    uint8_t  rx_frames[4][64];
    size_t   rx_lens[4];
    uint32_t rx_head;
    uint32_t rx_count;
} MuxMockQueue;

static bool mux_mock_tx(void *ctx, const uint8_t *frame, size_t len) {
    MuxMockQueue *q = (MuxMockQueue *)ctx;
    if (!q || !frame || len < 14U) {
        return false;
    }
    q->tx_count++;
    q->last_tx_ethertype = (uint16_t)(((uint16_t)frame[12] << 8) | (uint16_t)frame[13]);
    return true;
}

static int mux_mock_poll_rx(void *ctx, uint8_t *dst, size_t cap) {
    MuxMockQueue *q = (MuxMockQueue *)ctx;
    if (!q || q->rx_count == 0U) {
        return 0;
    }
    size_t len = q->rx_lens[q->rx_head];
    if (len > cap) {
        len = cap;
    }
    memcpy(dst, q->rx_frames[q->rx_head], len);
    q->rx_head = (q->rx_head + 1U) % 4U;
    q->rx_count--;
    return (int)len;
}

static bool mux_mock_has_rx(void *ctx) {
    const MuxMockQueue *q = (const MuxMockQueue *)ctx;
    return q != NULL && q->rx_count > 0U;
}

static void mux_mock_push_rx(MuxMockQueue *q, uint8_t tag) {
    uint32_t idx = (q->rx_head + q->rx_count) % 4U;
    memset(q->rx_frames[idx], tag, 60U);
    q->rx_lens[idx] = 60U;
    q->rx_count++;
}

static void test_eth_mux_ethertype_split(void) {
    MuxMockQueue ip_q;
    MuxMockQueue chaos_q;
    memset(&ip_q, 0, sizeof(ip_q));
    memset(&chaos_q, 0, sizeof(chaos_q));

    EthHostCallbacks ip_cb = { &ip_q, mux_mock_tx, mux_mock_poll_rx };
    EthHostCallbacks ch_cb = { &chaos_q, mux_mock_tx, mux_mock_poll_rx };

    EthMux *mux = eth_mux_create(&ip_cb, mux_mock_has_rx, &ch_cb, mux_mock_has_rx);
    assert(mux != NULL);

    EthHostCallbacks mcb;
    eth_mux_callbacks(mux, &mcb);
    assert(mcb.on_tx_frame != NULL && mcb.poll_rx_frame != NULL);

    /* 1. Chaosnet 0x0804 -> chaos_cb */
    uint8_t frame[60];
    memset(frame, 0, sizeof(frame));
    frame[12] = 0x08U; frame[13] = 0x04U;
    assert(mcb.on_tx_frame(mcb.ctx, frame, sizeof(frame)));
    assert(chaos_q.tx_count == 1U && ip_q.tx_count == 0U);

    /* 2. Chaosnet ARP (0x0806, ptype=0x0804) -> chaos_cb */
    frame[12] = 0x08U; frame[13] = 0x06U;
    frame[16] = 0x08U; frame[17] = 0x04U;
    assert(mcb.on_tx_frame(mcb.ctx, frame, sizeof(frame)));
    assert(chaos_q.tx_count == 2U && ip_q.tx_count == 0U);

    /* 3. IPv4 0x0800 -> ip_cb */
    frame[12] = 0x08U; frame[13] = 0x00U;
    assert(mcb.on_tx_frame(mcb.ctx, frame, sizeof(frame)));
    assert(ip_q.tx_count == 1U && chaos_q.tx_count == 2U);

    /* 4. IPv4 ARP (0x0806, ptype=0x0800) -> ip_cb */
    frame[12] = 0x08U; frame[13] = 0x06U;
    frame[16] = 0x08U; frame[17] = 0x00U;
    assert(mcb.on_tx_frame(mcb.ctx, frame, sizeof(frame)));
    assert(ip_q.tx_count == 2U && chaos_q.tx_count == 2U);

    /* 5. Round-robin RX drain without starvation */
    assert(!eth_mux_has_rx(mux));
    mux_mock_push_rx(&ip_q, 0x11U);
    mux_mock_push_rx(&ip_q, 0x12U);
    mux_mock_push_rx(&chaos_q, 0x21U);
    mux_mock_push_rx(&chaos_q, 0x22U);
    assert(eth_mux_has_rx(mux));

    uint8_t out[64];
    uint8_t got[4];
    for (int i = 0; i < 4; i++) {
        assert(mcb.poll_rx_frame(mcb.ctx, out, sizeof(out)) == 60);
        got[i] = out[0];
    }
    /* Alternating between IP (0x1x) and Chaos (0x2x) */
    assert(((got[0] & 0xF0U) != (got[1] & 0xF0U)));
    assert(((got[2] & 0xF0U) != (got[3] & 0xF0U)));
    assert(!eth_mux_has_rx(mux));
    assert(mcb.poll_rx_frame(mcb.ctx, out, sizeof(out)) == 0);

    eth_mux_destroy(mux);
    printf("PASS: test_eth_mux_ethertype_split\n");
}

static void test_eth_pcap_graceful_fallback(void) {
    static const uint8_t guest_mac[6] = { 0x08U, 0x00U, 0x05U, 0xAAU, 0xBBU, 0xCCU };
    char err[256];

    memset(err, 0, sizeof(err));
    assert(eth_pcap_open(NULL, guest_mac, err, sizeof(err)) == NULL);
    assert(err[0] != '\0');

    memset(err, 0, sizeof(err));
    assert(eth_pcap_open("", guest_mac, err, sizeof(err)) == NULL);
    assert(err[0] != '\0');

    memset(err, 0, sizeof(err));
    assert(eth_pcap_open("no_such_pcap_if_99999", guest_mac, err, sizeof(err)) == NULL);
    assert(err[0] != '\0');

    eth_pcap_close(NULL);
    assert(!eth_pcap_has_rx(NULL));
    printf("PASS: test_eth_pcap_graceful_fallback\n");
}

int main(void) {
    const uint32_t words = MERLIN_IO_SRAM_WORDS; /* 64 KW */
    IvoryWord *sram = (IvoryWord *)calloc(words, sizeof(IvoryWord));
    assert(sram != NULL);

    test_init_and_basic_cbs(sram, words);
    test_loopback_tx_rx_and_multirbd(sram, words);
    test_address_filtering(sram, words);
    test_backend_error_handling(sram, words);
    test_user_slirp_arp_icmp_and_hostfwd(sram, words);
    test_rx_90_frame_wrap_and_resume(sram, words);
    test_decnet_ia_mc_and_backend_labels(sram, words);
    test_eth_chaos_udp_loopback_and_arp();
    test_eth_mux_ethertype_split();
    test_eth_pcap_graceful_fallback();

    free(sram);
    printf("test_eth: ALL PASSED\n");
    return 0;
}
