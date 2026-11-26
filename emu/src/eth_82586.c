#define _GNU_SOURCE

/*
 * eth_82586.c — Clean-room C11 Intel 82586 Ethernet Controller Emulation
 *
 * Ground-truth sources:
 *   - genera-original/sys.sct/network/82586-ethernet-driver.lisp
 *   - genera-original/sys.sct/i-sys/io-register-definitions.lisp
 *   - Intel 82586 LAN Coprocessor Hardware Specification
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *
 * Merlin I/O Board 0 shared SRAM view:
 *   - 64 KWords = 256 KiB (0x40000 bytes), 4 bytes per IvoryWord in
 *     little-endian byte order inside DTP_FIXNUM words.
 *   - Default SCP byte address: 0x01FFF4 (Merlin alias of 0xFFFFF4 / 0xFFFFF6).
 *   - Control port (MERLIN_IO0_ID_ROM_BASE_PMA = 0x44016000, #o10400260000 bits <7:5>):
 *       bit <7>: INHIBIT-RESET    (0 = reset, 1 = run)
 *       bit <6>: CHANNEL-ATTENTION (1 -> 0 falling edge pulses CA)
 *       bit <5>: INHIBIT-LOOPBACK (0 = external loopback, 1 = normal)
 */

#include "ivory_emu.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* ========================================================================== *
 * Intel 82586 Architectural Constants                                        *
 * ========================================================================== */

#define ETH_82586_DEFAULT_SCP_BYTE  UINT32_C(0x01FFF4)
#define ETH_82586_NULL_OFFSET       UINT16_C(0xFFFF)

/* SCB Status Bits (Word 0 <15:0>) */
#define SCB_STAT_RNR                UINT16_C(0x1000)
#define SCB_STAT_CNA                UINT16_C(0x2000)
#define SCB_STAT_FR                 UINT16_C(0x4000)
#define SCB_STAT_CX                 UINT16_C(0x8000)
#define SCB_STAT_IRQ_MASK           UINT16_C(0xF000)

/* SCB Command Bits (Word 0 <31:16>) */
#define SCB_CMD_RESET               UINT16_C(0x0080)

/* SCB CUS Values (Status <10:8>) */
#define SCB_CUS_IDLE                0U
#define SCB_CUS_SUSPENDED           1U
#define SCB_CUS_ACTIVE              2U

/* SCB RUS Values (Status <6:4>) */
#define SCB_RUS_IDLE                0U
#define SCB_RUS_SUSPENDED           1U
#define SCB_RUS_NO_RESOURCES        2U
#define SCB_RUS_READY               4U

/* SCB CUC / RUC Command Values */
#define SCB_OP_NOP                  0U
#define SCB_OP_START                1U
#define SCB_OP_RESUME               2U
#define SCB_OP_SUSPEND              3U
#define SCB_OP_ABORT                4U

/* Command Block (CB) Status & Command Bits */
#define CB_STAT_A                   UINT16_C(0x1000)
#define CB_STAT_OK                  UINT16_C(0x2000)
#define CB_STAT_B                   UINT16_C(0x4000)
#define CB_STAT_C                   UINT16_C(0x8000)

#define CB_CMD_MASK                 UINT16_C(0x0007)
#define CB_CMD_I                    UINT16_C(0x2000)
#define CB_CMD_S                    UINT16_C(0x4000)
#define CB_CMD_EL                   UINT16_C(0x8000)

/* Command Block Operations (82586-CB-CMD <2:0>) */
#define CB_OP_NOP                   0U
#define CB_OP_IA_SETUP              1U
#define CB_OP_CONFIGURE             2U
#define CB_OP_MC_SETUP              3U
#define CB_OP_TRANSMIT              4U
#define CB_OP_TDR                   5U
#define CB_OP_DUMP                  6U
#define CB_OP_DIAGNOSE              7U

/* TDR Status Bits */
#define TDR_LNK_OK                  UINT16_C(0x8000)

/* DUMP Area Size */
#define ETH_82586_DUMP_SIZE_BYTES   170U

/* Receive Frame Descriptor (RFD) Status & Command Bits */
#define RFD_STAT_NO_EOF             UINT16_C(0x0040)
#define RFD_STAT_TOO_FEW_BYTES      UINT16_C(0x0080)
#define RFD_STAT_OVRN_ERR           UINT16_C(0x0100)
#define RFD_STAT_RESOURCES_ERR      UINT16_C(0x0200)
#define RFD_STAT_ALN_ERR            UINT16_C(0x0400)
#define RFD_STAT_CRC_ERR            UINT16_C(0x0800)
#define RFD_STAT_OK                 UINT16_C(0x2000)
#define RFD_STAT_B                  UINT16_C(0x4000)
#define RFD_STAT_C                  UINT16_C(0x8000)

#define RFD_CMD_S                   UINT16_C(0x4000)
#define RFD_CMD_EL                  UINT16_C(0x8000)

/* Receive Buffer Descriptor (RBD) Bits */
#define RBD_ACT_COUNT_MASK          UINT16_C(0x3FFF)
#define RBD_STAT_F                  UINT16_C(0x4000)
#define RBD_STAT_EOF                UINT16_C(0x8000)
#define RBD_SIZE_MASK               UINT16_C(0x3FFF)
#define RBD_EL                      UINT16_C(0x8000)

/* Transmit Buffer Descriptor (TBD) Bits */
#define TBD_ACT_COUNT_MASK          UINT16_C(0x3FFF)
#define TBD_EOF                     UINT16_C(0x8000)

/* Safety limits to prevent infinite descriptor loops */
#define ETH_82586_MAX_FRAME_BYTES   2048U
#define ETH_82586_MAX_CB_PER_CA     1024U
#define ETH_82586_MAX_TBDS          64U
#define ETH_82586_MAX_RBDS          64U
#define ETH_82586_MAX_RX_PER_POLL   16U

/* ========================================================================== *
 * Shared SRAM Byte/Halfword/Word Access Helpers                              *
 * ========================================================================== */

static uint8_t sram_read8(const IvoryWord *sram, uint32_t sram_words, uint32_t byte_addr) {
    uint32_t word_idx = byte_addr >> 2;
    if (sram == NULL || word_idx >= sram_words) {
        return 0U;
    }
    uint32_t shift = (byte_addr & 3U) * 8U;
    return (uint8_t)((sram[word_idx].tagged_u32.u32 >> shift) & 0xFFU);
}

static void sram_write8(IvoryWord *sram, uint32_t sram_words, uint32_t byte_addr, uint8_t val) {
    uint32_t word_idx = byte_addr >> 2;
    if (sram == NULL || word_idx >= sram_words) {
        return;
    }
    uint32_t shift = (byte_addr & 3U) * 8U;
    uint32_t cur = sram[word_idx].tagged_u32.u32;
    uint32_t next = (cur & ~(UINT32_C(0xFF) << shift)) | ((uint32_t)val << shift);
    sram[word_idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, next);
}

static uint16_t sram_read16(const IvoryWord *sram, uint32_t sram_words, uint32_t byte_addr) {
    uint16_t lo = sram_read8(sram, sram_words, byte_addr);
    uint16_t hi = sram_read8(sram, sram_words, byte_addr + 1U);
    return (uint16_t)(lo | (uint16_t)(hi << 8));
}

static void sram_write16(IvoryWord *sram, uint32_t sram_words, uint32_t byte_addr, uint16_t val) {
    sram_write8(sram, sram_words, byte_addr, (uint8_t)(val & 0xFFU));
    sram_write8(sram, sram_words, byte_addr + 1U, (uint8_t)((val >> 8) & 0xFFU));
}

static uint32_t sram_read32(const IvoryWord *sram, uint32_t sram_words, uint32_t byte_addr) {
    uint32_t b0 = sram_read8(sram, sram_words, byte_addr);
    uint32_t b1 = sram_read8(sram, sram_words, byte_addr + 1U);
    uint32_t b2 = sram_read8(sram, sram_words, byte_addr + 2U);
    uint32_t b3 = sram_read8(sram, sram_words, byte_addr + 3U);
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static void sram_read_bytes(const IvoryWord *sram, uint32_t sram_words,
                            uint32_t byte_addr, uint8_t *dst, size_t len) {
    for (size_t i = 0; i < len; i++) {
        dst[i] = sram_read8(sram, sram_words, byte_addr + (uint32_t)i);
    }
}

static void sram_write_bytes(IvoryWord *sram, uint32_t sram_words,
                             uint32_t byte_addr, const uint8_t *src, size_t len) {
    for (size_t i = 0; i < len; i++) {
        sram_write8(sram, sram_words, byte_addr + (uint32_t)i, src[i]);
    }
}

/* ========================================================================== *
 * Internal Helpers: Config, SCB Sync, Multicast Hash, RX Delivery            *
 * ========================================================================== */

static void eth_apply_default_config(Eth82586 *eth) {
    static const uint8_t k_default_cfg[12] = {
        0x0CU, /* Byte 0: byte count = 12 */
        0x08U, /* Byte 1: FIFO limit = 8 */
        0x00U, /* Byte 2: SRDY/ARDY=0, SAV-BF=0 */
        0x2EU, /* Byte 3: ADDR-LEN=6, AL-LOC=0, PREAM-LEN=2, INT-LP=0, EXT-LP=0 */
        0x00U, /* Byte 4: LIN-PRIO=0, ACR=0, BOF-MET=0 */
        0x60U, /* Byte 5: IFS = 96 */
        0x00U, /* Byte 6: SLOT-TIME low = 0 */
        0xF2U, /* Byte 7: SLOT-TIME hi = 2 (512), RETRY-NUM = 15 */
        0x00U, /* Byte 8: PRM=0, BC-DIS=0, NCRC-INS=0, PAD=0 */
        0x00U, /* Byte 9: CRSF/CDTF/SRC = 0 */
        0x40U, /* Byte 10: MIN-FRM-LEN = 64 */
        0x00U  /* Byte 11: reserved */
    };
    memcpy(eth->cfg_bytes, k_default_cfg, sizeof(eth->cfg_bytes));
    eth->al_loc            = false;
    eth->int_loopback      = false;
    eth->promiscuous       = false;
    eth->broadcast_disable = false;
    eth->crc_in_mem        = false;
    eth->min_frame_len     = 64U;
    eth->ext_loopback      = ((eth->ctrl_bits & ETH_82586_CTRL_INHIBIT_LOOPBACK) == 0U);
}

static void eth_decode_config(Eth82586 *eth) {
    eth->al_loc            = (eth->cfg_bytes[3] & 0x08U) != 0U;
    eth->int_loopback      = (eth->cfg_bytes[3] & 0x40U) != 0U;
    eth->ext_loopback      = ((eth->ctrl_bits & ETH_82586_CTRL_INHIBIT_LOOPBACK) == 0U) ||
                             ((eth->cfg_bytes[3] & 0x80U) != 0U);
    eth->promiscuous       = (eth->cfg_bytes[8] & 0x01U) != 0U;
    eth->broadcast_disable = (eth->cfg_bytes[8] & 0x02U) != 0U;
    eth->crc_in_mem        = (eth->cfg_bytes[8] & 0x10U) != 0U;
    eth->min_frame_len     = eth->cfg_bytes[10];
}

static void eth_sync_scb_status(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words) {
    eth->scb_status = (uint16_t)((eth->scb_status & SCB_STAT_IRQ_MASK) |
                                 ((uint16_t)(eth->cu_state & 0x7U) << 8) |
                                 ((uint16_t)(eth->ru_state & 0x7U) << 4));
    if (eth->initialized && io_sram != NULL) {
        uint32_t scb_addr = eth->scb_base + eth->scb_offset;
        sram_write16(io_sram, io_sram_words, scb_addr, eth->scb_status);
    }
    eth->irq_pending = ((eth->scb_status & SCB_STAT_IRQ_MASK) != 0U);
}

static void eth_inc_scb_counter(const Eth82586 *eth, IvoryWord *io_sram,
                                uint32_t io_sram_words, uint32_t field_off) {
    if (!eth->initialized || io_sram == NULL) {
        return;
    }
    uint32_t addr = eth->scb_base + eth->scb_offset + field_off;
    uint16_t cur = sram_read16(io_sram, io_sram_words, addr);
    if (cur != UINT16_C(0xFFFF)) {
        sram_write16(io_sram, io_sram_words, addr, (uint16_t)(cur + 1U));
    }
}

/* Compute Intel 82586 6-bit multicast hash index (top 6 bits of Ethernet CRC-32) */
static uint8_t eth_mc_hash_index(const uint8_t mac[6]) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    for (size_t i = 0; i < 6; i++) {
        uint8_t b = mac[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t feedback = ((crc >> 31) ^ (uint32_t)(b & 1U)) & 1U;
            crc <<= 1;
            if (feedback) {
                crc ^= UINT32_C(0x04C11DB7);
            }
            b >>= 1;
        }
    }
    return (uint8_t)((crc >> 26) & 0x3FU);
}

static bool eth_accept_frame(const Eth82586 *eth, const uint8_t *frame, size_t frame_len) {
    if (frame_len < 14U) {
        return false;
    }
    if (eth->promiscuous) {
        return true;
    }
    static const uint8_t k_bcast[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    if (memcmp(frame, k_bcast, 6) == 0) {
        return !eth->broadcast_disable;
    }
    if ((frame[0] & 0x01U) != 0U) {
        /* Multicast destination: check configured MC address list */
        for (uint32_t i = 0; i < eth->num_mc_addrs && i < ETH_82586_MAX_MC_ADDRS; i++) {
            if (memcmp(frame, eth->mc_addrs[i], 6) == 0) {
                return true;
            }
        }
        return false;
    }
    /* Unicast destination: check programmed Individual Address */
    return memcmp(frame, eth->ia_addr, 6) == 0;
}

static void eth_deliver_rx_frame(Eth82586 *eth, const uint8_t *frame, size_t frame_len,
                                 IvoryWord *io_sram, uint32_t io_sram_words) {
    if (eth == NULL || io_sram == NULL || io_sram_words == 0U) {
        return;
    }
    if (eth->in_reset || !eth->initialized) {
        return;
    }
    if (!eth_accept_frame(eth, frame, frame_len)) {
        return;
    }
    if (eth->ru_state != SCB_RUS_READY) {
        if (eth->ru_state == SCB_RUS_NO_RESOURCES) {
            eth_inc_scb_counter(eth, io_sram, io_sram_words, 12U); /* SCB.RSCERRS */
            eth->rx_errors++;
        }
        return;
    }

    uint32_t sram_bytes = io_sram_words * 4U;
    if (eth->ru_cur_rfd_off == ETH_82586_NULL_OFFSET) {
        eth->ru_state = SCB_RUS_NO_RESOURCES;
        eth->scb_status |= SCB_STAT_RNR;
        eth_inc_scb_counter(eth, io_sram, io_sram_words, 12U);
        eth->rx_errors++;
        eth_sync_scb_status(eth, io_sram, io_sram_words);
        return;
    }

    uint32_t rfd_addr = eth->scb_base + eth->ru_cur_rfd_off;
    if (rfd_addr + 24U > sram_bytes) {
        eth->ru_state = SCB_RUS_NO_RESOURCES;
        eth->scb_status |= SCB_STAT_RNR;
        eth_inc_scb_counter(eth, io_sram, io_sram_words, 12U);
        eth->rx_errors++;
        eth_sync_scb_status(eth, io_sram, io_sram_words);
        return;
    }

    uint16_t rfd_cmd  = sram_read16(io_sram, io_sram_words, rfd_addr + 2U);
    uint16_t rfd_link = sram_read16(io_sram, io_sram_words, rfd_addr + 4U);
    uint16_t rbd_off  = sram_read16(io_sram, io_sram_words, rfd_addr + 6U);
    bool     rfd_s    = (rfd_cmd & RFD_CMD_S) != 0U;
    bool     rfd_el   = (rfd_cmd & RFD_CMD_EL) != 0U;

    /* Determine payload source slice depending on AL-LOC */
    const uint8_t *rbd_src = frame;
    size_t         rbd_len = frame_len;
    if (!eth->al_loc) {
        /* AL-LOC=0: store 14-byte Ethernet header in RFD (+8..+21), payload in RBDs */
        sram_write_bytes(io_sram, io_sram_words, rfd_addr + 8U, frame, 14U);
        rbd_src = frame + 14U;
        rbd_len = (frame_len >= 14U) ? (frame_len - 14U) : 0U;
    }

    if (rbd_off == ETH_82586_NULL_OFFSET) {
        if (rbd_len == 0U && !eth->al_loc) {
            /* Zero-payload frame in AL-LOC=0 mode without RBDs */
            sram_write16(io_sram, io_sram_words, rfd_addr, (uint16_t)(RFD_STAT_C | RFD_STAT_OK));
            eth->rx_packets++;
            eth->scb_status |= SCB_STAT_FR;
            if (rfd_el || rfd_link == ETH_82586_NULL_OFFSET) {
                eth->ru_state = SCB_RUS_NO_RESOURCES;
                eth->scb_status |= SCB_STAT_RNR;
                eth->ru_cur_rfd_off = ETH_82586_NULL_OFFSET;
            } else if (rfd_s) {
                eth->ru_state = SCB_RUS_SUSPENDED;
                eth->scb_status |= SCB_STAT_RNR;
                eth->ru_cur_rfd_off = rfd_link;
            } else {
                eth->ru_cur_rfd_off = rfd_link;
            }
            eth_sync_scb_status(eth, io_sram, io_sram_words);
            return;
        }
        /* No RBD available */
        sram_write16(io_sram, io_sram_words, rfd_addr,
                     (uint16_t)(RFD_STAT_C | RFD_STAT_RESOURCES_ERR));
        eth->ru_state = SCB_RUS_NO_RESOURCES;
        eth->scb_status |= SCB_STAT_RNR | SCB_STAT_FR;
        eth_inc_scb_counter(eth, io_sram, io_sram_words, 12U);
        eth->rx_errors++;
        eth_sync_scb_status(eth, io_sram, io_sram_words);
        return;
    }

    /* Record first RBD offset into current RFD */
    sram_write16(io_sram, io_sram_words, rfd_addr + 6U, rbd_off);

    size_t   copied       = 0U;
    uint16_t cur_rbd_off  = rbd_off;
    uint16_t next_rbd_off = ETH_82586_NULL_OFFSET;
    bool     last_rbd_el  = false;
    bool     out_of_rbds  = false;

    for (uint32_t step = 0; step < ETH_82586_MAX_RBDS; step++) {
        uint32_t rbd_addr = eth->scb_base + cur_rbd_off;
        if (rbd_addr + 10U > sram_bytes) {
            out_of_rbds = true;
            break;
        }
        next_rbd_off = sram_read16(io_sram, io_sram_words, rbd_addr + 2U);
        uint32_t buf_addr    = sram_read32(io_sram, io_sram_words, rbd_addr + 4U) & UINT32_C(0x00FFFFFF);
        uint16_t size_el     = sram_read16(io_sram, io_sram_words, rbd_addr + 8U);
        uint16_t buf_size    = size_el & RBD_SIZE_MASK;
        bool     rbd_el      = (size_el & RBD_EL) != 0U;

        if (buf_size == 0U && rbd_len > copied) {
            out_of_rbds = true;
            break;
        }

        size_t rem   = rbd_len - copied;
        size_t chunk = (rem > (size_t)buf_size) ? (size_t)buf_size : rem;
        if (chunk > 0U) {
            sram_write_bytes(io_sram, io_sram_words, buf_addr, rbd_src + copied, chunk);
            copied += chunk;
        }

        bool done = (copied >= rbd_len);
        last_rbd_el = rbd_el;

        if (done) {
            uint16_t rbd_stat = (uint16_t)((chunk & RBD_ACT_COUNT_MASK) | RBD_STAT_F | RBD_STAT_EOF);
            sram_write16(io_sram, io_sram_words, rbd_addr, rbd_stat);
            break;
        }

        /* More bytes remain: check whether another RBD is available */
        if (rbd_el || next_rbd_off == ETH_82586_NULL_OFFSET || step + 1U == ETH_82586_MAX_RBDS) {
            /* Terminate RBD chain with EOF so driver can safely free consumed RBDs */
            uint16_t rbd_stat = (uint16_t)((chunk & RBD_ACT_COUNT_MASK) | RBD_STAT_F | RBD_STAT_EOF);
            sram_write16(io_sram, io_sram_words, rbd_addr, rbd_stat);
            out_of_rbds = true;
            break;
        }

        uint16_t rbd_stat = (uint16_t)((chunk & RBD_ACT_COUNT_MASK) | RBD_STAT_F);
        sram_write16(io_sram, io_sram_words, rbd_addr, rbd_stat);
        cur_rbd_off = next_rbd_off;
    }

    if (out_of_rbds) {
        sram_write16(io_sram, io_sram_words, rfd_addr,
                     (uint16_t)(RFD_STAT_C | RFD_STAT_RESOURCES_ERR));
        eth->ru_state = SCB_RUS_NO_RESOURCES;
        eth->scb_status |= SCB_STAT_RNR | SCB_STAT_FR;
        eth_inc_scb_counter(eth, io_sram, io_sram_words, 12U);
        eth->rx_errors++;
        eth_sync_scb_status(eth, io_sram, io_sram_words);
        return;
    }

    /* Frame received cleanly */
    sram_write16(io_sram, io_sram_words, rfd_addr, (uint16_t)(RFD_STAT_C | RFD_STAT_OK));
    eth->rx_packets++;
    eth->scb_status |= SCB_STAT_FR;

    /* Advance RFA pointers and check EL / S / RBD-EL conditions */
    if (rfd_el || rfd_link == ETH_82586_NULL_OFFSET) {
        eth->ru_state = SCB_RUS_NO_RESOURCES;
        eth->scb_status |= SCB_STAT_RNR;
        eth->ru_cur_rfd_off = ETH_82586_NULL_OFFSET;
    } else {
        eth->ru_cur_rfd_off = rfd_link;
        if (last_rbd_el) {
            eth->ru_state = SCB_RUS_NO_RESOURCES;
            eth->scb_status |= SCB_STAT_RNR;
        } else {
            /* Propagate next free RBD offset to the next free RFD (82586 RFA chaining) */
            if (next_rbd_off != ETH_82586_NULL_OFFSET) {
                uint32_t next_rfd_addr = eth->scb_base + rfd_link;
                if (next_rfd_addr + 8U <= sram_bytes) {
                    uint16_t next_rfd_stat = sram_read16(io_sram, io_sram_words, next_rfd_addr);
                    if ((next_rfd_stat & RFD_STAT_C) == 0U) {
                        sram_write16(io_sram, io_sram_words, next_rfd_addr + 6U, next_rbd_off);
                    }
                }
            }
            if (rfd_s) {
                eth->ru_state = SCB_RUS_SUSPENDED;
                eth->scb_status |= SCB_STAT_RNR;
            }
        }
    }

    eth_sync_scb_status(eth, io_sram, io_sram_words);
}

/* ========================================================================== *
 * Command Block Handlers (CB 0..7)                                           *
 * ========================================================================== */

static uint16_t eth_exec_cb_ia_setup(Eth82586 *eth, uint32_t cb_addr,
                                     const IvoryWord *io_sram, uint32_t io_sram_words) {
    sram_read_bytes(io_sram, io_sram_words, cb_addr + 6U, eth->ia_addr, 6U);
    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static uint16_t eth_exec_cb_configure(Eth82586 *eth, uint32_t cb_addr,
                                      const IvoryWord *io_sram, uint32_t io_sram_words) {
    uint8_t byte0 = sram_read8(io_sram, io_sram_words, cb_addr + 6U);
    uint8_t cnt = (uint8_t)(byte0 & 0x0FU);
    if (cnt < 4U) {
        cnt = 4U;
    } else if (cnt > 12U) {
        cnt = 12U;
    }
    sram_read_bytes(io_sram, io_sram_words, cb_addr + 6U, eth->cfg_bytes, cnt);
    eth_decode_config(eth);
    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static uint16_t eth_exec_cb_mc_setup(Eth82586 *eth, uint32_t cb_addr,
                                     const IvoryWord *io_sram, uint32_t io_sram_words) {
    uint16_t mc_bytes = (uint16_t)(sram_read16(io_sram, io_sram_words, cb_addr + 6U) & 0x3FFFU);
    uint32_t count = mc_bytes / 6U;
    if (count > ETH_82586_MAX_MC_ADDRS) {
        count = ETH_82586_MAX_MC_ADDRS;
    }
    for (uint32_t i = 0; i < count; i++) {
        sram_read_bytes(io_sram, io_sram_words, cb_addr + 8U + i * 6U, eth->mc_addrs[i], 6U);
    }
    eth->num_mc_addrs = count;
    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static uint16_t eth_exec_cb_transmit(Eth82586 *eth, uint32_t cb_addr,
                                     IvoryWord *io_sram, uint32_t io_sram_words) {
    uint8_t frame[ETH_82586_MAX_FRAME_BYTES];
    size_t  frame_len = 0U;

    if (!eth->al_loc) {
        /* AL-LOC=0: prepend destination MAC (+8..+13), source IA, and type/length (+14..+15) */
        sram_read_bytes(io_sram, io_sram_words, cb_addr + 8U, frame, 6U);
        memcpy(frame + 6U, eth->ia_addr, 6U);
        sram_read_bytes(io_sram, io_sram_words, cb_addr + 14U, frame + 12U, 2U);
        frame_len = 14U;
    }

    uint16_t tbd_off = sram_read16(io_sram, io_sram_words, cb_addr + 6U);
    for (uint32_t step = 0; step < ETH_82586_MAX_TBDS && tbd_off != ETH_82586_NULL_OFFSET; step++) {
        uint32_t tbd_addr = eth->scb_base + tbd_off;
        uint16_t tbd_ctrl = sram_read16(io_sram, io_sram_words, tbd_addr);
        uint16_t act_cnt  = tbd_ctrl & TBD_ACT_COUNT_MASK;
        bool     eof      = (tbd_ctrl & TBD_EOF) != 0U;
        uint16_t next_tbd = sram_read16(io_sram, io_sram_words, tbd_addr + 2U);
        uint32_t buf_addr = sram_read32(io_sram, io_sram_words, tbd_addr + 4U) & UINT32_C(0x00FFFFFF);

        size_t space = sizeof(frame) - frame_len;
        size_t take  = ((size_t)act_cnt > space) ? space : (size_t)act_cnt;
        if (take > 0U) {
            sram_read_bytes(io_sram, io_sram_words, buf_addr, frame + frame_len, take);
            frame_len += take;
        }
        if (eof) {
            break;
        }
        tbd_off = next_tbd;
    }

    /* Optional hardware padding if PAD bit (cfg_bytes[8] bit 7) is configured */
    if ((eth->cfg_bytes[8] & 0x80U) != 0U && eth->min_frame_len > 4U) {
        size_t min_no_fcs = (size_t)(eth->min_frame_len - 4U);
        if (min_no_fcs > sizeof(frame)) {
            min_no_fcs = sizeof(frame);
        }
        if (frame_len < min_no_fcs) {
            memset(frame + frame_len, 0, min_no_fcs - frame_len);
            frame_len = min_no_fcs;
        }
    }

    eth->tx_packets++;

    if (eth->int_loopback || eth->ext_loopback) {
        if (frame_len >= 14U) {
            eth_deliver_rx_frame(eth, frame, frame_len, io_sram, io_sram_words);
        }
    } else if (eth->backend == ETH_BACKEND_TAP && eth->fd >= 0) {
        if (frame_len >= 14U) {
            ssize_t n = write(eth->fd, frame, frame_len);
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                eth->tx_errors++;
            }
        }
    } else if (eth->backend == ETH_BACKEND_PACKET && eth->fd >= 0) {
        if (frame_len >= 14U) {
            struct sockaddr_ll sll;
            memset(&sll, 0, sizeof(sll));
            sll.sll_family   = AF_PACKET;
            sll.sll_ifindex  = eth->if_index;
            sll.sll_halen    = 6U;
            memcpy(sll.sll_addr, frame, 6U);
            ssize_t n = sendto(eth->fd, frame, frame_len, 0,
                               (const struct sockaddr *)&sll, sizeof(sll));
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                eth->tx_errors++;
            }
        }
    } else if (eth->backend == ETH_BACKEND_USER && eth->host_cb.on_tx_frame != NULL) {
        if (frame_len >= 14U) {
            if (!eth->host_cb.on_tx_frame(eth->host_cb.ctx, frame, frame_len)) {
                eth->tx_errors++;
            }
        }
    }

    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static uint16_t eth_exec_cb_tdr(Eth82586 *eth, uint32_t cb_addr,
                                IvoryWord *io_sram, uint32_t io_sram_words) {
    uint16_t result = TDR_LNK_OK;
    eth->last_tdr = result;
    sram_write16(io_sram, io_sram_words, cb_addr + 6U, result);
    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static uint16_t eth_exec_cb_dump(const Eth82586 *eth, uint32_t cb_addr,
                                 IvoryWord *io_sram, uint32_t io_sram_words) {
    uint16_t buf_off  = sram_read16(io_sram, io_sram_words, cb_addr + 6U);
    uint32_t dump_addr = eth->scb_base + buf_off;

    uint8_t dump[ETH_82586_DUMP_SIZE_BYTES];
    memset(dump, 0, sizeof(dump));

    /* Bytes 0..11: Configuration parameters (82586-DUMP-AREA-CONTENTS Words 0..2) */
    memcpy(dump, eth->cfg_bytes, 12U);

    /* Bytes 12..17: Individual Address Register (Words 3..4) */
    memcpy(dump + 12U, eth->ia_addr, 6U);

    /* Bytes 36..43: 64-bit Multicast Hash Table (Words 9..10) */
    for (uint32_t i = 0; i < eth->num_mc_addrs && i < ETH_82586_MAX_MC_ADDRS; i++) {
        uint8_t idx = eth_mc_hash_index(eth->mc_addrs[i]);
        dump[36U + (idx >> 3)] |= (uint8_t)(1U << (idx & 7U));
    }

    /* Bytes 44..45: Last TDR Result (Word 11 <15:0>) */
    dump[44] = (uint8_t)(eth->last_tdr & 0xFFU);
    dump[45] = (uint8_t)((eth->last_tdr >> 8) & 0xFFU);

    /* Bytes 80..83: Next/Current RFD address (Word 20) */
    dump[80] = (uint8_t)(eth->ru_cur_rfd_off & 0xFFU);
    dump[81] = (uint8_t)((eth->ru_cur_rfd_off >> 8) & 0xFFU);
    dump[82] = dump[80];
    dump[83] = dump[81];

    /* Bytes 100..101: SCB Offset (Word 25 <15:0>) */
    dump[100] = (uint8_t)(eth->scb_offset & 0xFFU);
    dump[101] = (uint8_t)((eth->scb_offset >> 8) & 0xFFU);

    sram_write_bytes(io_sram, io_sram_words, dump_addr, dump, sizeof(dump));
    return (uint16_t)(CB_STAT_C | CB_STAT_OK);
}

static void eth_run_cu(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words) {
    uint32_t sram_bytes = io_sram_words * 4U;
    uint32_t cb_off = eth->cu_next_cb_off;

    if (cb_off == ETH_82586_NULL_OFFSET) {
        eth->cu_state = SCB_CUS_IDLE;
        eth->scb_status |= SCB_STAT_CNA;
        return;
    }

    eth->cu_state = SCB_CUS_ACTIVE;

    for (uint32_t step = 0; step < ETH_82586_MAX_CB_PER_CA; step++) {
        if (cb_off == ETH_82586_NULL_OFFSET) {
            eth->cu_state = SCB_CUS_IDLE;
            eth->scb_status |= SCB_STAT_CNA;
            eth->cu_next_cb_off = ETH_82586_NULL_OFFSET;
            return;
        }

        uint32_t cb_addr = eth->scb_base + cb_off;
        if (cb_addr + 6U > sram_bytes) {
            eth->cu_state = SCB_CUS_IDLE;
            eth->scb_status |= SCB_STAT_CNA;
            eth->cu_next_cb_off = ETH_82586_NULL_OFFSET;
            return;
        }

        uint16_t cb_cmd_word = sram_read16(io_sram, io_sram_words, cb_addr + 2U);
        uint16_t next_cb     = sram_read16(io_sram, io_sram_words, cb_addr + 4U);
        uint8_t  op          = (uint8_t)(cb_cmd_word & CB_CMD_MASK);
        bool     cb_i        = (cb_cmd_word & CB_CMD_I) != 0U;
        bool     cb_s        = (cb_cmd_word & CB_CMD_S) != 0U;
        bool     cb_el       = (cb_cmd_word & CB_CMD_EL) != 0U;

        uint16_t status;
        switch (op) {
        case CB_OP_NOP:
            status = (uint16_t)(CB_STAT_C | CB_STAT_OK);
            break;
        case CB_OP_IA_SETUP:
            status = eth_exec_cb_ia_setup(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_CONFIGURE:
            status = eth_exec_cb_configure(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_MC_SETUP:
            status = eth_exec_cb_mc_setup(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_TRANSMIT:
            status = eth_exec_cb_transmit(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_TDR:
            status = eth_exec_cb_tdr(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_DUMP:
            status = eth_exec_cb_dump(eth, cb_addr, io_sram, io_sram_words);
            break;
        case CB_OP_DIAGNOSE:
            status = (uint16_t)(CB_STAT_C | CB_STAT_OK);
            break;
        default:
            status = (uint16_t)(CB_STAT_C | CB_STAT_A);
            break;
        }

        sram_write16(io_sram, io_sram_words, cb_addr, status);

        if (cb_i) {
            eth->scb_status |= SCB_STAT_CX;
        }

        if (cb_el) {
            eth->cu_state = SCB_CUS_IDLE;
            eth->scb_status |= SCB_STAT_CNA;
            eth->cu_next_cb_off = next_cb;
            return;
        }

        if (cb_s) {
            eth->cu_state = SCB_CUS_SUSPENDED;
            eth->scb_status |= SCB_STAT_CNA;
            eth->cu_next_cb_off = next_cb;
            return;
        }

        cb_off = next_cb;
    }

    /* Safety bound hit */
    eth->cu_state = SCB_CUS_IDLE;
    eth->scb_status |= SCB_STAT_CNA;
    eth->cu_next_cb_off = ETH_82586_NULL_OFFSET;
}

static void eth_handle_ca(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (io_sram == NULL || io_sram_words == 0U) {
        return;
    }
    uint32_t sram_bytes = io_sram_words * 4U;

    /* First CA after reset: read SCP -> read ISCP -> clear BUSY -> raise CX|CNA */
    if (!eth->initialized) {
        uint32_t scp_addr = eth->scp_byte_addr;
        if (scp_addr + 12U > sram_bytes) {
            return;
        }

        uint32_t scp_w0    = sram_read32(io_sram, io_sram_words, scp_addr);
        uint8_t  sysbus    = (uint8_t)((scp_w0 >> 16) & 0xFFU);
        (void)sysbus; /* 82586 16-bit bus mode (0) or 8-bit bus mode (1) */
        uint32_t iscp_addr = sram_read32(io_sram, io_sram_words, scp_addr + 8U) & UINT32_C(0x00FFFFFF);

        if (iscp_addr + 8U > sram_bytes) {
            return;
        }

        uint16_t scb_offset = sram_read16(io_sram, io_sram_words, iscp_addr + 2U);
        uint32_t scb_base   = sram_read32(io_sram, io_sram_words, iscp_addr + 4U) & UINT32_C(0x00FFFFFF);

        if (scb_base + scb_offset + 16U > sram_bytes) {
            return;
        }

        eth->scb_base   = scb_base;
        eth->scb_offset = scb_offset;

        /* Clear ISCP.BUSY (byte 0) to signal initialization complete */
        sram_write8(io_sram, io_sram_words, iscp_addr, 0U);

        eth->cu_state    = SCB_CUS_IDLE;
        eth->ru_state    = SCB_RUS_IDLE;
        eth->scb_status  = (uint16_t)(SCB_STAT_CX | SCB_STAT_CNA);
        eth->initialized = true;

        /* Zero SCB.COMMAND and publish SCB.STATUS + IRQ */
        sram_write16(io_sram, io_sram_words, scb_base + scb_offset + 2U, 0U);
        eth_sync_scb_status(eth, io_sram, io_sram_words);
        return;
    }

    /* Subsequent CAs: read and immediately zero SCB.COMMAND */
    uint32_t scb_addr = eth->scb_base + eth->scb_offset;
    if (scb_addr + 16U > sram_bytes) {
        return;
    }

    uint16_t cmd = sram_read16(io_sram, io_sram_words, scb_addr + 2U);
    sram_write16(io_sram, io_sram_words, scb_addr + 2U, 0U);

    /* Acknowledge status bits matching ACK<15:12> */
    eth->scb_status &= (uint16_t)~(cmd & SCB_STAT_IRQ_MASK);

    /* Software RESET bit (bit 7 of SCB.COMMAND) */
    if ((cmd & SCB_CMD_RESET) != 0U) {
        eth_82586_reset(eth);
        eth->in_reset = false;
        sram_write16(io_sram, io_sram_words, scb_addr, 0U);
        return;
    }

    /* Service RUC first so simultaneous RUC=START + CUC=START loopback works */
    uint8_t ruc = (uint8_t)((cmd >> 4) & 0x7U);
    switch (ruc) {
    case SCB_OP_NOP:
        break;
    case SCB_OP_START:
        if (eth->ru_state != SCB_RUS_READY) {
            uint16_t rfa_off = sram_read16(io_sram, io_sram_words, scb_addr + 6U);
            if (rfa_off != ETH_82586_NULL_OFFSET) {
                eth->ru_cur_rfd_off = rfa_off;
                eth->ru_state       = SCB_RUS_READY;
            } else {
                eth->ru_cur_rfd_off = ETH_82586_NULL_OFFSET;
                eth->ru_state       = SCB_RUS_NO_RESOURCES;
                eth->scb_status    |= SCB_STAT_RNR;
            }
        }
        break;
    case SCB_OP_RESUME:
        if (eth->ru_state == SCB_RUS_SUSPENDED) {
            eth->ru_state = SCB_RUS_READY;
        }
        break;
    case SCB_OP_SUSPEND:
        if (eth->ru_state == SCB_RUS_READY) {
            eth->ru_state    = SCB_RUS_SUSPENDED;
            eth->scb_status |= SCB_STAT_RNR;
        }
        break;
    case SCB_OP_ABORT:
        if (eth->ru_state != SCB_RUS_IDLE) {
            eth->ru_state    = SCB_RUS_IDLE;
            eth->scb_status |= SCB_STAT_RNR;
        }
        break;
    default:
        break;
    }

    /* Service CUC */
    uint8_t cuc = (uint8_t)((cmd >> 8) & 0x7U);
    switch (cuc) {
    case SCB_OP_NOP:
        break;
    case SCB_OP_START:
        eth->cu_next_cb_off = sram_read16(io_sram, io_sram_words, scb_addr + 4U);
        eth_run_cu(eth, io_sram, io_sram_words);
        break;
    case SCB_OP_RESUME:
        if (eth->cu_state == SCB_CUS_SUSPENDED) {
            eth_run_cu(eth, io_sram, io_sram_words);
        }
        break;
    case SCB_OP_SUSPEND:
        if (eth->cu_state == SCB_CUS_ACTIVE) {
            eth->cu_state    = SCB_CUS_SUSPENDED;
            eth->scb_status |= SCB_STAT_CNA;
        }
        break;
    case SCB_OP_ABORT:
        if (eth->cu_state != SCB_CUS_IDLE) {
            eth->cu_state    = SCB_CUS_IDLE;
            eth->scb_status |= SCB_STAT_CNA;
        }
        break;
    default:
        break;
    }

    eth_sync_scb_status(eth, io_sram, io_sram_words);
}

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

void eth_82586_init(Eth82586 *eth, const uint8_t mac_addr[6]) {
    if (eth == NULL) {
        return;
    }
    memset(eth, 0, sizeof(*eth));
    eth->backend       = ETH_BACKEND_NONE;
    eth->fd            = -1;
    eth->if_index      = -1;
    eth->ctrl_bits     = (uint8_t)ETH_82586_CTRL_INHIBIT_LOOPBACK;
    eth->scp_byte_addr = ETH_82586_DEFAULT_SCP_BYTE;

    if (mac_addr != NULL) {
        memcpy(eth->mac_addr, mac_addr, 6U);
    } else {
        /* Symbolics IEEE OUI 08:00:05 required by i328-loaders.flod */
        static const uint8_t k_default_mac[6] = { 0x08U, 0x00U, 0x05U, 0x00U, 0x00U, 0x01U };
        memcpy(eth->mac_addr, k_default_mac, 6U);
    }

    eth_82586_reset(eth);
}

void eth_82586_reset(Eth82586 *eth) {
    if (eth == NULL) {
        return;
    }
    eth->in_reset       = true;
    eth->initialized    = false;
    eth->irq_pending    = false;
    eth->scb_base       = 0U;
    eth->scb_offset     = 0U;
    eth->scb_status     = 0U;
    eth->cu_state       = SCB_CUS_IDLE;
    eth->ru_state       = SCB_RUS_IDLE;
    eth->cu_next_cb_off = ETH_82586_NULL_OFFSET;
    eth->ru_cur_rfd_off = ETH_82586_NULL_OFFSET;
    eth->num_mc_addrs   = 0U;
    eth->last_tdr       = 0U;
    memset(eth->ia_addr, 0, sizeof(eth->ia_addr));
    memset(eth->mc_addrs, 0, sizeof(eth->mc_addrs));

    if (eth->scp_byte_addr == 0U) {
        eth->scp_byte_addr = ETH_82586_DEFAULT_SCP_BYTE;
    }
    eth_apply_default_config(eth);
}

void eth_82586_close(Eth82586 *eth) {
    if (eth == NULL) {
        return;
    }
    if (eth->fd >= 0) {
        close(eth->fd);
        eth->fd = -1;
    }
    eth->backend   = ETH_BACKEND_NONE;
    eth->if_index  = -1;
    eth->ifname[0] = '\0';
    memset(&eth->host_cb, 0, sizeof(eth->host_cb));
}

IvoryStatus eth_82586_open_tap(Eth82586 *eth, const char *ifname) {
    if (eth == NULL || ifname == NULL || ifname[0] == '\0') {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t name_len = strlen(ifname);
    if (name_len >= IFNAMSIZ) {
        return IVORY_ERR_INVALID_ARG;
    }

    eth_82586_close(eth);

    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return IVORY_ERR_IO;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    ifr.ifr_flags = (short)(IFF_TAP | IFF_NO_PI);
    memcpy(ifr.ifr_name, ifname, name_len + 1U);

    if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
        close(fd);
        return IVORY_ERR_IO;
    }

    eth->fd       = fd;
    eth->backend  = ETH_BACKEND_TAP;
    eth->if_index = -1;
    snprintf(eth->ifname, sizeof(eth->ifname), "%s", ifr.ifr_name);
    return IVORY_OK;
}

IvoryStatus eth_82586_open_packet(Eth82586 *eth, const char *ifname) {
    if (eth == NULL || ifname == NULL || ifname[0] == '\0') {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t name_len = strlen(ifname);
    if (name_len >= IFNAMSIZ) {
        return IVORY_ERR_INVALID_ARG;
    }

    eth_82586_close(eth);

    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (fd < 0) {
        return IVORY_ERR_IO;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return IVORY_ERR_IO;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    memcpy(ifr.ifr_name, ifname, name_len + 1U);
    if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
        close(fd);
        return IVORY_ERR_IO;
    }

    struct sockaddr_ll sll;
    memset(&sll, 0, sizeof(sll));
    sll.sll_family   = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex  = ifr.ifr_ifindex;
    if (bind(fd, (const struct sockaddr *)&sll, sizeof(sll)) < 0) {
        close(fd);
        return IVORY_ERR_IO;
    }

    /* Best-effort promiscuous membership + ignore outgoing echoes */
    struct packet_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = ifr.ifr_ifindex;
    mreq.mr_type    = PACKET_MR_PROMISC;
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

#ifdef PACKET_IGNORE_OUTGOING
    int ignore_out = 1;
    (void)setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &ignore_out, sizeof(ignore_out));
#endif

    eth->fd       = fd;
    eth->backend  = ETH_BACKEND_PACKET;
    eth->if_index = ifr.ifr_ifindex;
    snprintf(eth->ifname, sizeof(eth->ifname), "%s", ifname);
    return IVORY_OK;
}

void eth_82586_set_callbacks(Eth82586 *eth, const EthHostCallbacks *cb, const char *label) {
    if (eth == NULL) {
        return;
    }
    eth_82586_close(eth);
    if (cb != NULL && (cb->on_tx_frame != NULL || cb->poll_rx_frame != NULL)) {
        eth->host_cb  = *cb;
        eth->backend  = ETH_BACKEND_USER;
        eth->fd       = -1;
        eth->if_index = -1;
        snprintf(eth->ifname, sizeof(eth->ifname), "%s",
                 (label != NULL && label[0] != '\0') ? label : "slirp");
    }
}

void eth_82586_set_mac(Eth82586 *eth, const uint8_t mac_addr[6]) {
    if (eth == NULL || mac_addr == NULL) {
        return;
    }
    memcpy(eth->mac_addr, mac_addr, 6U);
}

void eth_82586_write_ctrl(Eth82586 *eth, uint32_t ctrl_val,
                          IvoryWord *io_sram, uint32_t io_sram_words) {
    if (eth == NULL) {
        return;
    }

    bool inhibit_reset = (ctrl_val & ETH_82586_CTRL_INHIBIT_RESET) != 0U;
    bool ca_now        = (ctrl_val & ETH_82586_CTRL_CA) != 0U;

    eth->ctrl_bits = (uint8_t)(ctrl_val & 0xFFU);

    if (!inhibit_reset) {
        /* Hardware reset held active */
        eth_82586_reset(eth);
        eth->ca_prev = ca_now;
        return;
    }

    /* Release hardware reset if previously asserted */
    if (eth->in_reset) {
        eth->in_reset = false;
    }

    /* Update external loopback state from hardware pin + CONFIGURE bit */
    eth->ext_loopback = ((eth->ctrl_bits & ETH_82586_CTRL_INHIBIT_LOOPBACK) == 0U) ||
                        ((eth->cfg_bytes[3] & 0x80U) != 0U);

    /* Channel Attention is triggered on 1 -> 0 falling edge (Merlin inverter) */
    bool ca_pulse = eth->ca_prev && !ca_now;
    eth->ca_prev  = ca_now;

    if (ca_pulse) {
        eth_handle_ca(eth, io_sram, io_sram_words);
    }
}

void eth_82586_poll_rx(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (eth == NULL || io_sram == NULL || io_sram_words == 0U) {
        return;
    }
    if (eth->in_reset || !eth->initialized) {
        return;
    }
    if (eth->backend == ETH_BACKEND_NONE) {
        return;
    }
    if (eth->backend == ETH_BACKEND_USER) {
        if (eth->host_cb.poll_rx_frame == NULL) {
            return;
        }
    } else if (eth->fd < 0) {
        return;
    }
    if (eth->ru_state != SCB_RUS_READY) {
        return;
    }

    uint8_t frame[ETH_82586_MAX_FRAME_BYTES];
    for (uint32_t i = 0; i < ETH_82586_MAX_RX_PER_POLL; i++) {
        if (eth->ru_state != SCB_RUS_READY) {
            break;
        }
        ssize_t n;
        if (eth->backend == ETH_BACKEND_USER) {
            int got = eth->host_cb.poll_rx_frame(eth->host_cb.ctx, frame, sizeof(frame));
            if (got <= 0) {
                break;
            }
            n = (ssize_t)got;
        } else if (eth->backend == ETH_BACKEND_TAP) {
            n = read(eth->fd, frame, sizeof(frame));
        } else {
            struct sockaddr_ll sll;
            socklen_t slen = sizeof(sll);
            memset(&sll, 0, sizeof(sll));
            n = recvfrom(eth->fd, frame, sizeof(frame), 0, (struct sockaddr *)&sll, &slen);
            if (n > 0 && sll.sll_pkttype == PACKET_OUTGOING) {
                continue;
            }
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            eth->rx_errors++;
            break;
        }
        if (n < 14) {
            continue;
        }
        eth_deliver_rx_frame(eth, frame, (size_t)n, io_sram, io_sram_words);
    }
}

bool eth_82586_irq_pending(const Eth82586 *eth) {
    return eth != NULL && eth->irq_pending;
}
