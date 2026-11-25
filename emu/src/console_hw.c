/*
 * console_hw.c — Symbolics XL1200 Console, SCN68562 DUSCC, Intel 8237 DMAC,
 *                Am8158 Video Timing, Video/Audio Control, and SLB Input HW
 *
 * Clean-room implementation derived from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/l-sys/wired-console.lisp
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 *   - genera-original/sys.sct/serial/{channel-defs.lisp, channels.lisp}
 */

#include "ivory_emu.h"

#include <ctype.h>
#include <string.h>

/* ========================================================================== *
 * Hardware Register Sub-Offsets & Bitmasks                                   *
 * ========================================================================== */

#define MERLIN_DUSCC_WINDOW_SIZE  UINT32_C(0x100)
#define MERLIN_DMAC_WINDOW_SIZE   UINT32_C(0x100)

/* %merlin-serial-control-register (channel-defs.lisp:231-238) */
#define SERIAL_CTRL_RO_MASK       UINT32_C(0x0300) /* <9> DSR, <8> RI         */
#define SERIAL_CTRL_RW_MASK       UINT32_C(0x00FF) /* <7:2> R/W control bits  */
#define SERIAL_CTRL_RESET_L       UINT32_C(0x0080) /* <7> active-low reset    */
#define SERIAL_CTRL_DMAC_IRQ_CLR  UINT32_C(0x0040) /* <6> active-low IRQ clr  */
#define SERIAL_CTRL_DMAC_BANK_L   UINT32_C(0x0020) /* <5> active-low bank bit */
#define SERIAL_CTRL_DEFAULT       UINT32_C(0x00CC) /* reset=1,irq=1,dtr=1,nmi=1 */

/* SCN68562 DUSCC register indices (bits <5:0>, bit <5> = channel A/B) */
#define DUSCC_REG_MASK            UINT32_C(0x3F)
#define DUSCC_CHAN_BIT            UINT32_C(0x20)
#define DUSCC_LOCAL_MASK          UINT32_C(0x1F)

#define DUSCC_REG_CCR             0x0FU /* Channel Command Register           */
#define DUSCC_REG_TXFIFO          0x10U /* Transmitter FIFO                   */
#define DUSCC_REG_RXFIFO          0x14U /* Receiver FIFO                      */
#define DUSCC_REG_RSR             0x18U /* Receiver Status Register           */
#define DUSCC_REG_TRSR            0x19U /* Transmitter/Receiver Status Reg    */
#define DUSCC_REG_ICTSR           0x1AU /* Input and Counter/Timer Status Reg */
#define DUSCC_REG_GSR             0x1BU /* General Status Register (shared)   */
#define DUSCC_REG_IER             0x1CU /* Interrupt Enable Register          */
#define DUSCC_REG_IVR             0x1EU /* Interrupt Vector Unmodified (shared) */
#define DUSCC_REG_ICR             0x1FU /* Interrupt Control Register (shared)*/
#define DUSCC_REG_IVRM            0x3EU /* Interrupt Vector Modified (shared) */

#define DUSCC_GSR_RXRDY_A         0x01U
#define DUSCC_GSR_TXRDY_A         0x02U
#define DUSCC_GSR_RXRDY_B         0x10U
#define DUSCC_GSR_TXRDY_B         0x20U
#define DUSCC_TRSR_TX_EMPTY       0x80U

/* DUSCC CCR commands (channel-defs.lisp:466-494) */
#define DUSCC_CMD_XMIT_RESET      0x00U
#define DUSCC_CMD_RECV_RESET      0x40U

/* Intel 8237 DMAC register indices (bits <3:0>) */
#define DMAC_REG_MASK             UINT32_C(0x0F)
#define DMAC_REG_COMMAND_STATUS   0x08U
#define DMAC_REG_REQUEST          0x09U
#define DMAC_REG_SINGLE_MASK      0x0AU
#define DMAC_REG_MODE             0x0BU
#define DMAC_REG_CLEAR_BP         0x0CU
#define DMAC_REG_TEMP_MASTER_CLR  0x0DU
#define DMAC_REG_CLEAR_MASK       0x0EU
#define DMAC_REG_WRITE_ALL_MASK   0x0FU

/* Video / Audio control bits (console.lisp:117-121) */
#define XL1200_VRAM_STRIDE_WORDS  UINT32_C(64)   /* 2048-px power-of-two HW stride */
#define VIDEO_CTRL_BOW_MODE       UINT32_C(0x01) /* <0>: 0=BOW, 1=WOB         */
#define VIDEO_CTRL_ENABLE         UINT32_C(0x02) /* <1>: 1=enabled            */
#define VIDEO_CTRL_BLACK_MODE     UINT32_C(0x04) /* <2>: 1=forced black       */
#define VIDEO_CTRL_AUDIO_ENABLE   UINT32_C(0x08) /* <3>: audio enable         */
#define VIDEO_CTRL_AUDIO_FREQ     UINT32_C(0x10) /* <4>: audio frequency      */
#define VIDEO_CTRL_MASK           UINT32_C(0x1F)
#define VIDEO_CTRL_RENDER_MASK    (VIDEO_CTRL_BOW_MODE | VIDEO_CTRL_ENABLE | VIDEO_CTRL_BLACK_MODE)

/* SLB 16-bit console input packet types (wired-console.lisp:275-283) */
#define SLB_TYPE_MOUSE_SWITCH     0U
#define SLB_TYPE_MOUSE_MOVE       1U
#define SLB_TYPE_ALL_KEYS_UP      2U
#define SLB_TYPE_STATUS           3U
#define SLB_TYPE_KEY_DOWN         4U
#define SLB_TYPE_KEY_UP           5U
#define SLB_TYPE_SERIAL_WINDOW    6U
#define SLB_TYPE_SERIAL_IN        7U

/* Authentic Symbolics SLB key numbers (sys/console.lisp:1137-1226, octal) */
#define SLB_KEY_LOCAL             0000U
#define SLB_KEY_CAPS_LOCK         0001U
#define SLB_KEY_LEFT_HYPER        0002U
#define SLB_KEY_LEFT_META         0003U
#define SLB_KEY_RIGHT_CONTROL     0004U
#define SLB_KEY_RIGHT_SUPER       0005U
#define SLB_KEY_SCROLL            0006U
#define SLB_KEY_MODE_LOCK         0007U
#define SLB_KEY_SELECT            0010U
#define SLB_KEY_LEFT_SYMBOL       0011U
#define SLB_KEY_LEFT_SUPER        0012U
#define SLB_KEY_LEFT_CONTROL      0013U
#define SLB_KEY_SPACE             0014U
#define SLB_KEY_RIGHT_META        0015U
#define SLB_KEY_RIGHT_HYPER       0016U
#define SLB_KEY_END               0017U
#define SLB_KEY_RIGHT_SHIFT       0025U
#define SLB_KEY_REPEAT            0026U
#define SLB_KEY_ABORT             0027U
#define SLB_KEY_LEFT_SHIFT        0030U
#define SLB_KEY_RIGHT_SYMBOL      0036U
#define SLB_KEY_HELP              0037U
#define SLB_KEY_RUBOUT            0040U
#define SLB_KEY_RETURN            0046U
#define SLB_KEY_COMPLETE          0047U
#define SLB_KEY_NETWORK           0050U
#define SLB_KEY_LINE              0057U
#define SLB_KEY_FUNCTION          0060U
#define SLB_KEY_PAGE              0067U
#define SLB_KEY_TAB               0070U
#define SLB_KEY_BACKSPACE         0077U
#define SLB_KEY_ESCAPE            0120U
#define SLB_KEY_REFRESH           0121U
#define SLB_KEY_SQUARE            0122U
#define SLB_KEY_CIRCLE            0123U
#define SLB_KEY_TRIANGLE          0124U
#define SLB_KEY_CLEAR_INPUT       0125U
#define SLB_KEY_SUSPEND           0126U
#define SLB_KEY_RESUME            0127U

#define SLB_PKT_KEY_DOWN(k)       ((uint16_t)(0xC000U | ((uint16_t)(k) & 0x7FU)))
#define SLB_PKT_KEY_UP(k)         ((uint16_t)(0xD000U | ((uint16_t)(k) & 0x7FU)))

/* ========================================================================== *
 * Internal FIFO & Serial Helpers                                             *
 * ========================================================================== */

static bool rx_fifo_empty(const Xl1200Console *con) {
    return con->rx_head == con->rx_tail;
}

static void rx_fifo_push(Xl1200Console *con, uint8_t byte_val) {
    uint16_t next_head = (uint16_t)((con->rx_head + 1U) % XL1200_RX_FIFO_CAP);
    if (next_head == con->rx_tail) {
        return;
    }
    con->rx_fifo[con->rx_head] = byte_val;
    con->rx_head = next_head;
}

static bool rx_fifo_pop(Xl1200Console *con, uint8_t *out) {
    if (rx_fifo_empty(con)) {
        return false;
    }
    *out = con->rx_fifo[con->rx_tail];
    con->rx_tail = (uint16_t)((con->rx_tail + 1U) % XL1200_RX_FIFO_CAP);
    return true;
}

static void console_reset_serial_chips(Xl1200Console *con) {
    memset(con->duscc_regs, 0, sizeof(con->duscc_regs));
    /* TX FIFOs and transmitters start ready so polled console output never stalls. */
    con->duscc_regs[DUSCC_REG_TRSR] = DUSCC_TRSR_TX_EMPTY;
    con->duscc_regs[DUSCC_REG_TRSR | DUSCC_CHAN_BIT] = DUSCC_TRSR_TX_EMPTY;
    con->duscc_regs[DUSCC_REG_GSR] = (uint8_t)(DUSCC_GSR_TXRDY_A | DUSCC_GSR_TXRDY_B);
    con->duscc_poll_val = 0U;
    con->duscc_poll_ready = false;
    con->serial_poll = 0U;

    memset(con->rx_fifo, 0, sizeof(con->rx_fifo));
    con->rx_head = 0U;
    con->rx_tail = 0U;

    memset(con->dmac_regs, 0, sizeof(con->dmac_regs));
    memset(con->dmac_ch_addr, 0, sizeof(con->dmac_ch_addr));
    memset(con->dmac_ch_count, 0, sizeof(con->dmac_ch_count));
    memset(con->dmac_ch_base_addr, 0, sizeof(con->dmac_ch_base_addr));
    memset(con->dmac_ch_base_count, 0, sizeof(con->dmac_ch_base_count));
    memset(con->dmac_ch_mode, 0, sizeof(con->dmac_ch_mode));
    con->dmac_mask = 0x0FU;
    con->dmac_status = 0U;
    con->dmac_flipflop = false;
    /* All 4 DMA channels start masked after 8237 master clear. */
    con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x0FU;
}

static void kbd_queue_push(Xl1200Console *con, uint16_t packet) {
    uint16_t next_head = (uint16_t)((con->kbd_head + 1U) % XL1200_KBD_QUEUE_CAP);
    if (next_head == con->kbd_tail) {
        return;
    }
    con->kbd_queue[con->kbd_head] = packet;
    con->kbd_head = next_head;
}

/*
 * Serialize a 16-bit SLB console packet onto the 8-bit serial wire format
 * (l-sys/wired-console.lisp:272-337):
 *   - Byte 1 (command): bit 7 = 1, bits <6:4> = packet type, bits <3:0> = cmd low
 *   - Byte 2 (data, for 2-byte types 2,3,4,5,7): bit 7 = 0, bits <6:0> = payload
 */
static void slb_enqueue_wire_bytes(Xl1200Console *con, uint16_t packet) {
    uint8_t pkt_type = (uint8_t)((packet >> 12) & 0x07U);
    uint8_t cmd_byte = (uint8_t)(0x80U | ((packet >> 8) & 0x7FU));
    rx_fifo_push(con, cmd_byte);

    switch (pkt_type) {
    case SLB_TYPE_ALL_KEYS_UP:
    case SLB_TYPE_STATUS:
    case SLB_TYPE_KEY_DOWN:
    case SLB_TYPE_KEY_UP:
    case SLB_TYPE_SERIAL_IN:
        rx_fifo_push(con, (uint8_t)(packet & 0x7FU));
        break;
    default:
        /* 1-byte commands: MOUSE-SWITCH, MOUSE-MOVE, SERIAL-WINDOW */
        break;
    }
}

static uint8_t duscc_read_reg(Xl1200Console *con, uint32_t reg) {
    uint32_t r = reg & DUSCC_REG_MASK;
    uint32_t local = r & DUSCC_LOCAL_MASK;

    if (r == DUSCC_REG_IVRM) {
        return con->duscc_regs[DUSCC_REG_IVR];
    }
    if (local == DUSCC_REG_GSR) {
        uint8_t gsr = (uint8_t)(con->duscc_regs[DUSCC_REG_GSR] |
                                DUSCC_GSR_TXRDY_A | DUSCC_GSR_TXRDY_B);
        if (!rx_fifo_empty(con)) {
            gsr |= DUSCC_GSR_RXRDY_A;
        }
        return gsr;
    }
    if (local == DUSCC_REG_IVR || local == DUSCC_REG_ICR) {
        return con->duscc_regs[local];
    }
    if (local == DUSCC_REG_TRSR) {
        return (uint8_t)(con->duscc_regs[r] | DUSCC_TRSR_TX_EMPTY);
    }
    if (r == DUSCC_REG_RXFIFO) {
        uint8_t byte_val = 0U;
        if (rx_fifo_pop(con, &byte_val)) {
            con->duscc_regs[DUSCC_REG_RXFIFO] = byte_val;
            return byte_val;
        }
        return con->duscc_regs[DUSCC_REG_RXFIFO];
    }
    return con->duscc_regs[r];
}

static void duscc_write_reg(Xl1200Console *con, uint32_t reg, uint8_t val) {
    uint32_t r = reg & DUSCC_REG_MASK;
    uint32_t local = r & DUSCC_LOCAL_MASK;
    uint32_t ch_base = r & DUSCC_CHAN_BIT;

    if (r == DUSCC_REG_IVRM) {
        /* IVRM is read-only modified vector; ignore writes. */
        return;
    }
    if (local == DUSCC_REG_GSR || local == DUSCC_REG_IVR || local == DUSCC_REG_ICR) {
        con->duscc_regs[local] = val;
        con->duscc_regs[local | DUSCC_CHAN_BIT] = val;
        return;
    }
    if (local == DUSCC_REG_CCR) {
        con->duscc_regs[r] = val;
        if (val == DUSCC_CMD_XMIT_RESET) {
            con->duscc_regs[ch_base | DUSCC_REG_TRSR] = DUSCC_TRSR_TX_EMPTY;
        } else if (val == DUSCC_CMD_RECV_RESET) {
            con->duscc_regs[ch_base | DUSCC_REG_RSR] = 0U;
            con->duscc_regs[ch_base | DUSCC_REG_RXFIFO] = 0U;
            if (ch_base == 0U) {
                con->rx_head = 0U;
                con->rx_tail = 0U;
            }
        }
        return;
    }
    if (local == DUSCC_REG_TXFIFO) {
        con->duscc_regs[r] = val;
        con->duscc_regs[ch_base | DUSCC_REG_TRSR] |= DUSCC_TRSR_TX_EMPTY;
        return;
    }

    con->duscc_regs[r] = val;
}

static uint8_t dmac_read_reg(Xl1200Console *con, uint32_t reg) {
    uint32_t r = reg & DMAC_REG_MASK;

    if (r <= 0x07U) {
        uint32_t ch = r >> 1;
        uint16_t val16 = ((r & 1U) == 0U) ? con->dmac_ch_addr[ch] : con->dmac_ch_count[ch];
        uint8_t byte_val = con->dmac_flipflop
                               ? (uint8_t)((val16 >> 8) & 0xFFU)
                               : (uint8_t)(val16 & 0xFFU);
        con->dmac_flipflop = !con->dmac_flipflop;
        return byte_val;
    }
    if (r == DMAC_REG_COMMAND_STATUS) {
        uint8_t status = (uint8_t)(con->dmac_status & 0x0FU);
        if (!rx_fifo_empty(con) && (con->dmac_mask & 0x01U) == 0U) {
            status |= 0x10U; /* Channel 0 DREQ pending (<4>) */
        }
        con->dmac_status &= (uint8_t)~0x0FU; /* Reading status clears TC bits <3:0> */
        return status;
    }
    if (r == DMAC_REG_TEMP_MASTER_CLR) {
        return con->dmac_regs[DMAC_REG_TEMP_MASTER_CLR];
    }
    return con->dmac_regs[r];
}

static void dmac_write_reg(Xl1200Console *con, uint32_t reg, uint8_t val) {
    uint32_t r = reg & DMAC_REG_MASK;

    if (r <= 0x07U) {
        uint32_t ch = r >> 1;
        uint16_t *cur = ((r & 1U) == 0U) ? &con->dmac_ch_addr[ch] : &con->dmac_ch_count[ch];
        uint16_t *base = ((r & 1U) == 0U) ? &con->dmac_ch_base_addr[ch] : &con->dmac_ch_base_count[ch];
        uint16_t next_val = !con->dmac_flipflop
                                ? (uint16_t)((*cur & 0xFF00U) | val)
                                : (uint16_t)((*cur & 0x00FFU) | ((uint16_t)val << 8));
        *cur = next_val;
        *base = next_val;
        con->dmac_flipflop = !con->dmac_flipflop;
        con->dmac_regs[r] = val;
        return;
    }

    switch (r) {
    case DMAC_REG_COMMAND_STATUS:
    case DMAC_REG_REQUEST:
        con->dmac_regs[r] = val;
        break;
    case DMAC_REG_MODE:
        con->dmac_regs[r] = val;
        con->dmac_ch_mode[val & 0x03U] = val;
        break;
    case DMAC_REG_SINGLE_MASK: {
        uint8_t ch_bit = (uint8_t)(1U << (val & 0x03U));
        if ((val & 0x04U) != 0U) {
            con->dmac_mask |= ch_bit;
        } else {
            con->dmac_mask &= (uint8_t)~ch_bit;
        }
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
        con->dmac_regs[DMAC_REG_SINGLE_MASK] = val;
        break;
    }
    case DMAC_REG_CLEAR_BP:
        con->dmac_flipflop = false;
        con->dmac_regs[DMAC_REG_CLEAR_BP] = val;
        break;
    case DMAC_REG_TEMP_MASTER_CLR:
        /*
         * Per the Intel 8237A datasheet, Master Clear (0x0D) clears Command,
         * Status, Request, Temporary, and the First/Last Flip-Flop and sets
         * all 4 Mask bits (0x0F). It preserves Mode and Base/Current registers
         * (relied on by fep330/rom.dump 0xF8001A2A..0xF8001A30).
         */
        con->dmac_regs[DMAC_REG_COMMAND_STATUS] = 0U;
        con->dmac_regs[DMAC_REG_REQUEST] = 0U;
        con->dmac_regs[DMAC_REG_TEMP_MASTER_CLR] = 0U;
        con->dmac_status = 0U;
        con->dmac_flipflop = false;
        con->dmac_mask = 0x0FU;
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x0FU;
        break;
    case DMAC_REG_CLEAR_MASK:
        con->dmac_mask = 0x00U;
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x00U;
        con->dmac_regs[DMAC_REG_CLEAR_MASK] = val;
        break;
    case DMAC_REG_WRITE_ALL_MASK:
        con->dmac_mask = (uint8_t)(val & 0x0FU);
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
        break;
    default:
        con->dmac_regs[r] = val;
        break;
    }
}

static void latch_serial_poll(Xl1200Console *con, uint8_t byte_val) {
    con->duscc_poll_val = (uint32_t)byte_val;
    con->serial_poll = (uint32_t)byte_val;
    con->duscc_poll_ready = true;
}

/* ========================================================================== *
 * Authentic Symbolics SLB Keymap Lookup (sys/console.lisp:1137-1226)         *
 * ========================================================================== */

static bool slb_lookup_ascii(int ch, uint8_t *out_key, bool *out_shift) {
    uint8_t key = 0U;
    bool shift = false;

    if (ch >= 'a' && ch <= 'z') {
        static const uint8_t lower_keys[26] = {
            0051U, /* a */ 0022U, /* b */ 0021U, /* c */ 0052U, /* d */
            0072U, /* e */ 0042U, /* f */ 0053U, /* g */ 0043U, /* h */
            0064U, /* i */ 0054U, /* j */ 0044U, /* k */ 0055U, /* l */
            0023U, /* m */ 0033U, /* n */ 0075U, /* o */ 0065U, /* p */
            0071U, /* q */ 0062U, /* r */ 0041U, /* s */ 0073U, /* t */
            0074U, /* u */ 0032U, /* v */ 0061U, /* w */ 0031U, /* x */
            0063U, /* y */ 0020U  /* z */
        };
        key = lower_keys[ch - 'a'];
        shift = false;
    } else if (ch >= 'A' && ch <= 'Z') {
        if (!slb_lookup_ascii(ch + ('a' - 'A'), out_key, out_shift)) {
            return false;
        }
        *out_shift = true;
        return true;
    } else {
        switch (ch) {
        case ' ':  key = SLB_KEY_SPACE; break;
        case '\r':
        case '\n': key = SLB_KEY_RETURN; break;
        case '\t': key = SLB_KEY_TAB; break;
        case '\b': key = SLB_KEY_BACKSPACE; break;
        case '\f': key = SLB_KEY_PAGE; break;
        case 0x1B: key = SLB_KEY_ESCAPE; break;
        case 0x7F: key = SLB_KEY_RUBOUT; break;

        case '0':  key = 0105U; break;
        case '1':  key = 0110U; break;
        case '!':  key = 0110U; shift = true; break;
        case '2':  key = 0101U; break;
        case '@':  key = 0101U; shift = true; break;
        case '3':  key = 0111U; break;
        case '#':  key = 0111U; shift = true; break;
        case '4':  key = 0102U; break;
        case '$':  key = 0102U; shift = true; break;
        case '5':  key = 0112U; break;
        case '%':  key = 0112U; shift = true; break;
        case '6':  key = 0103U; break;
        case '^':  key = 0103U; shift = true; break;
        case '7':  key = 0113U; break;
        case '&':  key = 0113U; shift = true; break;
        case '8':  key = 0104U; break;
        case '*':  key = 0104U; shift = true; break;
        case '9':  key = 0114U; break;

        /* Symbolics new keyboard layout (sys/console.lisp:1158-1217) */
        case '.':  key = 0024U; break;
        case '>':  key = 0024U; shift = true; break;
        case ',':  key = 0034U; break;
        case '<':  key = 0034U; shift = true; break;
        case '/':  key = 0035U; break;
        case '?':  key = 0035U; shift = true; break;
        case ';':  key = 0045U; break;
        case ':':  key = 0100U; break; /* Dedicated unshifted Colon key */
        case '\'': key = 0056U; break;
        case '"':  key = 0056U; shift = true; break;
        case ')':  key = 0066U; break; /* Unshifted ) / shifted ] */
        case ']':  key = 0066U; shift = true; break;
        case '(':  key = 0076U; break; /* Unshifted ( / shifted [ */
        case '[':  key = 0076U; shift = true; break;
        case '=':  key = 0106U; break;
        case '+':  key = 0106U; shift = true; break;
        case '\\': key = 0107U; break; /* Unshifted \ / shifted { */
        case '{':  key = 0107U; shift = true; break;
        case '-':  key = 0115U; break;
        case '_':  key = 0115U; shift = true; break;
        case '`':  key = 0116U; break;
        case '~':  key = 0116U; shift = true; break;
        case '|':  key = 0117U; break; /* Unshifted | / shifted } */
        case '}':  key = 0117U; shift = true; break;

        default:
            return false;
        }
    }

    *out_key = key;
    *out_shift = shift;
    return true;
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

typedef struct SlbNamedKeyEntry {
    const char *name;
    uint8_t     key;
} SlbNamedKeyEntry;

static const SlbNamedKeyEntry g_slb_named_keys[] = {
    { "return",        SLB_KEY_RETURN },
    { "enter",         SLB_KEY_RETURN },
    { "ret",           SLB_KEY_RETURN },
    { "space",         SLB_KEY_SPACE },
    { "sp",            SLB_KEY_SPACE },
    { "escape",        SLB_KEY_ESCAPE },
    { "esc",           SLB_KEY_ESCAPE },
    { "tab",           SLB_KEY_TAB },
    { "rubout",        SLB_KEY_RUBOUT },
    { "delete",        SLB_KEY_RUBOUT },
    { "del",           SLB_KEY_RUBOUT },
    { "backspace",     SLB_KEY_BACKSPACE },
    { "bs",            SLB_KEY_BACKSPACE },
    { "help",          SLB_KEY_HELP },
    { "abort",         SLB_KEY_ABORT },
    { "suspend",       SLB_KEY_SUSPEND },
    { "resume",        SLB_KEY_RESUME },
    { "clear-input",   SLB_KEY_CLEAR_INPUT },
    { "clearinput",    SLB_KEY_CLEAR_INPUT },
    { "clear",         SLB_KEY_CLEAR_INPUT },
    { "refresh",       SLB_KEY_REFRESH },
    { "complete",      SLB_KEY_COMPLETE },
    { "end",           SLB_KEY_END },
    { "select",        SLB_KEY_SELECT },
    { "network",       SLB_KEY_NETWORK },
    { "function",      SLB_KEY_FUNCTION },
    { "func",          SLB_KEY_FUNCTION },
    { "line",          SLB_KEY_LINE },
    { "page",          SLB_KEY_PAGE },
    { "scroll",        SLB_KEY_SCROLL },
    { "local",         SLB_KEY_LOCAL },
    { "square",        SLB_KEY_SQUARE },
    { "circle",        SLB_KEY_CIRCLE },
    { "triangle",      SLB_KEY_TRIANGLE },
    { "shift",         SLB_KEY_LEFT_SHIFT },
    { "left-shift",    SLB_KEY_LEFT_SHIFT },
    { "lshift",        SLB_KEY_LEFT_SHIFT },
    { "right-shift",   SLB_KEY_RIGHT_SHIFT },
    { "rshift",        SLB_KEY_RIGHT_SHIFT },
    { "control",       SLB_KEY_LEFT_CONTROL },
    { "ctrl",          SLB_KEY_LEFT_CONTROL },
    { "left-control",  SLB_KEY_LEFT_CONTROL },
    { "lctrl",         SLB_KEY_LEFT_CONTROL },
    { "right-control", SLB_KEY_RIGHT_CONTROL },
    { "rctrl",         SLB_KEY_RIGHT_CONTROL },
    { "meta",          SLB_KEY_LEFT_META },
    { "alt",           SLB_KEY_LEFT_META },
    { "left-meta",     SLB_KEY_LEFT_META },
    { "lmeta",         SLB_KEY_LEFT_META },
    { "right-meta",    SLB_KEY_RIGHT_META },
    { "rmeta",         SLB_KEY_RIGHT_META },
    { "super",         SLB_KEY_LEFT_SUPER },
    { "left-super",    SLB_KEY_LEFT_SUPER },
    { "lsuper",        SLB_KEY_LEFT_SUPER },
    { "right-super",   SLB_KEY_RIGHT_SUPER },
    { "rsuper",        SLB_KEY_RIGHT_SUPER },
    { "hyper",         SLB_KEY_LEFT_HYPER },
    { "left-hyper",    SLB_KEY_LEFT_HYPER },
    { "lhyper",        SLB_KEY_LEFT_HYPER },
    { "right-hyper",   SLB_KEY_RIGHT_HYPER },
    { "rhyper",        SLB_KEY_RIGHT_HYPER },
    { "symbol",        SLB_KEY_LEFT_SYMBOL },
    { "left-symbol",   SLB_KEY_LEFT_SYMBOL },
    { "lsymbol",       SLB_KEY_LEFT_SYMBOL },
    { "right-symbol",  SLB_KEY_RIGHT_SYMBOL },
    { "rsymbol",       SLB_KEY_RIGHT_SYMBOL },
    { "caps-lock",     SLB_KEY_CAPS_LOCK },
    { "capslock",      SLB_KEY_CAPS_LOCK },
    { "mode-lock",     SLB_KEY_MODE_LOCK },
    { "modelock",      SLB_KEY_MODE_LOCK },
    { "repeat",        SLB_KEY_REPEAT }
};

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

void console_hw_init(Xl1200Console *con, bool headless) {
    if (!con) {
        return;
    }
    memset(con, 0, sizeof(*con));
    con->width = XL1200_CONSOLE_WIDTH;
    con->height = XL1200_CONSOLE_HEIGHT;
    con->words_per_line = XL1200_VRAM_STRIDE_WORDS;
    con->headless = headless;
    con->status_bar_enabled = true;
    con->cpu_halted = false;
    con->cpu_paused = false;
    con->last_scsi_activity = 0U;
    con->scsi_led_hold = 0U;
    console_hw_reset(con);
}

void console_hw_reset(Xl1200Console *con) {
    if (!con) {
        return;
    }
    if (con->width == 0U) {
        con->width = XL1200_CONSOLE_WIDTH;
    }
    if (con->height == 0U) {
        con->height = XL1200_CONSOLE_HEIGHT;
    }
    if (con->words_per_line == 0U) {
        con->words_per_line = XL1200_VRAM_STRIDE_WORDS;
    }

    con->video_ctrl = VIDEO_CTRL_ENABLE; /* BOW=0 (Black-on-White), enable=1 */
    con->video_vpos = 0U;
    memset(con->video_8158_regs, 0, sizeof(con->video_8158_regs));
    con->video_8158_ctrl = 0U;
    con->video_8158_idx = 0U;
    con->vram_dirty = true;

    con->serial_ctrl = SERIAL_CTRL_DEFAULT;
    console_reset_serial_chips(con);

    memset(con->kbd_queue, 0, sizeof(con->kbd_queue));
    con->kbd_head = 0U;
    con->kbd_tail = 0U;

    con->mouse_dx = 0;
    con->mouse_dy = 0;
    con->mouse_buttons = 0U;

    con->speaker_bit = false;
    con->irq_pending = false;
    con->cpu_halted = false;
    con->cpu_paused = false;
    con->last_scsi_activity = 0U;
    con->scsi_led_hold = 0U;
}

uint32_t console_hw_read(Xl1200Console *con, uint32_t pma) {
    if (!con) {
        return 0U;
    }

    if (pma == MERLIN_SERIAL_CTRL_PMA) {
        return con->serial_ctrl & (SERIAL_CTRL_RO_MASK | SERIAL_CTRL_RW_MASK);
    }

    /*
     * Polled serial status/data read register (%merlin-serial-poll-register =
     * 0x44017000). Returns the latched 8-bit result in <7:0>; merlin_io_read
     * wraps it as DTP_FIXNUM (never DTP_SINGLE_FLOAT) so polled loops finish.
     */
    if (pma == MERLIN_DUSCC_WRITE_PMA) {
        return con->duscc_poll_val & 0xFFU;
    }

    if (pma >= MERLIN_DUSCC_READ_PMA && pma < (MERLIN_DUSCC_READ_PMA + MERLIN_DUSCC_WINDOW_SIZE)) {
        return (uint32_t)duscc_read_reg(con, pma - MERLIN_DUSCC_READ_PMA);
    }

    if (pma >= MERLIN_DMAC_READ_PMA && pma < (MERLIN_DMAC_READ_PMA + MERLIN_DMAC_WINDOW_SIZE)) {
        return (uint32_t)dmac_read_reg(con, pma - MERLIN_DMAC_READ_PMA);
    }

    if (pma == MERLIN_VIDEO_VPOS_PMA) {
        /*
         * Toggle <9:0> cleanly between 0 (vertical retrace) and active raster
         * so both retrace-wait and active-wait loops make immediate progress.
         */
        uint32_t pos = con->video_vpos & 0x3FFU;
        con->video_vpos = (pos == 0U) ? 1U : 0U;
        return pos;
    }

    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        return con->video_ctrl & VIDEO_CTRL_MASK;
    }

    if (pma == MERLIN_VIDEO_8158_DATA_PMA) {
        uint8_t idx = (uint8_t)(con->video_8158_idx & 0x0FU);
        uint8_t val = con->video_8158_regs[idx];
        con->video_8158_idx = (uint8_t)((idx + 1U) & 0x0FU);
        return (uint32_t)val;
    }

    if (pma == MERLIN_VIDEO_8158_CTRL_PMA) {
        return (uint32_t)con->video_8158_ctrl;
    }

    return 0U;
}

void console_hw_write(Xl1200Console *con, uint32_t pma, uint32_t value) {
    if (!con) {
        return;
    }

    if (pma == MERLIN_SERIAL_CTRL_PMA) {
        uint32_t next_ctrl = (con->serial_ctrl & SERIAL_CTRL_RO_MASK) |
                             (value & SERIAL_CTRL_RW_MASK);
        con->serial_ctrl = next_ctrl;
        if ((next_ctrl & SERIAL_CTRL_RESET_L) == 0U) {
            console_reset_serial_chips(con);
        }
        if ((next_ctrl & SERIAL_CTRL_DMAC_IRQ_CLR) == 0U) {
            con->irq_pending = false;
        }
        return;
    }

    /* SCN68562 DUSCC polled write (0x44017000..0x440170FF) */
    if (pma >= MERLIN_DUSCC_WRITE_PMA && pma < (MERLIN_DUSCC_WRITE_PMA + MERLIN_DUSCC_WINDOW_SIZE)) {
        uint8_t byte_val = (uint8_t)(value & 0xFFU);
        duscc_write_reg(con, pma - MERLIN_DUSCC_WRITE_PMA, byte_val);
        latch_serial_poll(con, byte_val);
        return;
    }

    /* SCN68562 DUSCC polled read request (0x44017100..0x440171FF) */
    if (pma >= MERLIN_DUSCC_READ_PMA && pma < (MERLIN_DUSCC_READ_PMA + MERLIN_DUSCC_WINDOW_SIZE)) {
        uint8_t byte_val = duscc_read_reg(con, pma - MERLIN_DUSCC_READ_PMA);
        latch_serial_poll(con, byte_val);
        return;
    }

    /* Intel 8237 DMAC polled write (0x44017200..0x440172FF) */
    if (pma >= MERLIN_DMAC_WRITE_PMA && pma < (MERLIN_DMAC_WRITE_PMA + MERLIN_DMAC_WINDOW_SIZE)) {
        uint8_t byte_val = (uint8_t)(value & 0xFFU);
        dmac_write_reg(con, pma - MERLIN_DMAC_WRITE_PMA, byte_val);
        latch_serial_poll(con, byte_val);
        return;
    }

    /* Intel 8237 DMAC polled read request (0x44017300..0x440173FF) */
    if (pma >= MERLIN_DMAC_READ_PMA && pma < (MERLIN_DMAC_READ_PMA + MERLIN_DMAC_WINDOW_SIZE)) {
        uint8_t byte_val = dmac_read_reg(con, pma - MERLIN_DMAC_READ_PMA);
        latch_serial_poll(con, byte_val);
        return;
    }

    if (pma == MERLIN_VIDEO_VPOS_PMA) {
        con->video_vpos = value & 0x3FFU;
        return;
    }

    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        uint32_t next_ctrl = value & VIDEO_CTRL_MASK;
        if (((con->video_ctrl ^ next_ctrl) & VIDEO_CTRL_RENDER_MASK) != 0U) {
            con->vram_dirty = true;
        }
        con->video_ctrl = next_ctrl;
        con->speaker_bit = ((next_ctrl & VIDEO_CTRL_AUDIO_ENABLE) != 0U);
        return;
    }

    if (pma == MERLIN_VIDEO_8158_DATA_PMA) {
        uint8_t idx = (uint8_t)(con->video_8158_idx & 0x0FU);
        con->video_8158_regs[idx] = (uint8_t)(value & 0xFFU);
        con->video_8158_idx = (uint8_t)((idx + 1U) & 0x0FU);
        return;
    }

    if (pma == MERLIN_VIDEO_8158_CTRL_PMA) {
        con->video_8158_ctrl = (uint8_t)(value & 0xFFU);
        con->video_8158_idx = 0U;
        return;
    }
}

void console_hw_push_key(Xl1200Console *con, uint16_t key_packet) {
    if (!con) {
        return;
    }
    kbd_queue_push(con, key_packet);
    slb_enqueue_wire_bytes(con, key_packet);
    con->irq_pending = true;
}

void console_hw_push_mouse(Xl1200Console *con, int32_t dx, int32_t dy, uint8_t buttons) {
    if (!con) {
        return;
    }

    uint8_t masked_buttons = (uint8_t)(buttons & 0x07U);
    bool queued = false;

    if (masked_buttons != con->mouse_buttons) {
        con->mouse_buttons = masked_buttons;
        /*
         * wired-console.lisp:307-312 bit-reverses bits <10:8> of %TYPE-MOUSE-SWITCH
         * when loading wired-mouse-buttons, so pre-reverse <2:0> here.
         * Bit 15 is set to match the authentic SLB wire command byte (0x80..0x87).
         */
        uint16_t rev_buttons = (uint16_t)(((masked_buttons & 0x01U) << 2) |
                                          (masked_buttons & 0x02U) |
                                          ((masked_buttons & 0x04U) >> 2));
        uint16_t sw_pkt = (uint16_t)(0x8000U |
                                     (SLB_TYPE_MOUSE_SWITCH << 12) |
                                     ((rev_buttons & 0x07U) << 8));
        kbd_queue_push(con, sw_pkt);
        slb_enqueue_wire_bytes(con, sw_pkt);
        queued = true;
    }

    if (dx != 0 || dy != 0) {
        con->mouse_dx += dx;
        con->mouse_dy += dy;

        int32_t rem_x = dx;
        int32_t rem_y = dy;
        /* Emit unit %TYPE-MOUSE-MOVE packets (dx/dy in {-1, 0, +1}) up to queue bound. */
        uint32_t steps = 0U;
        while ((rem_x != 0 || rem_y != 0) && steps < (XL1200_KBD_QUEUE_CAP - 1U)) {
            int32_t sx = (rem_x > 0) ? 1 : ((rem_x < 0) ? -1 : 0);
            int32_t sy = (rem_y > 0) ? 1 : ((rem_y < 0) ? -1 : 0);
            uint16_t xm = (sx > 0) ? 1U : ((sx < 0) ? 2U : 0U);
            uint16_t ym = (sy > 0) ? 1U : ((sy < 0) ? 2U : 0U);
            uint16_t mv_pkt = (uint16_t)(0x8000U |
                                         (SLB_TYPE_MOUSE_MOVE << 12) |
                                         (xm << 10) |
                                         (ym << 8));
            kbd_queue_push(con, mv_pkt);
            slb_enqueue_wire_bytes(con, mv_pkt);
            rem_x -= sx;
            rem_y -= sy;
            steps++;
            queued = true;
        }
    }

    if (queued) {
        con->irq_pending = true;
    }
}

bool console_hw_push_ascii(Xl1200Console *con, int ch) {
    if (!con) {
        return false;
    }
    uint8_t key = 0U;
    bool shift = false;
    if (!slb_lookup_ascii(ch, &key, &shift)) {
        return false;
    }
    if (shift) {
        console_hw_push_key(con, SLB_PKT_KEY_DOWN(SLB_KEY_LEFT_SHIFT));
    }
    console_hw_push_key(con, SLB_PKT_KEY_DOWN(key));
    console_hw_push_key(con, SLB_PKT_KEY_UP(key));
    if (shift) {
        console_hw_push_key(con, SLB_PKT_KEY_UP(SLB_KEY_LEFT_SHIFT));
    }
    return true;
}

bool console_hw_push_named_key(Xl1200Console *con, const char *name, bool down, bool up) {
    if (!con || !name || name[0] == '\0') {
        return false;
    }

    uint8_t key = 0U;
    bool shift = false;
    bool found = false;

    for (size_t i = 0U; i < (sizeof(g_slb_named_keys) / sizeof(g_slb_named_keys[0])); i++) {
        if (ascii_ieq(name, g_slb_named_keys[i].name)) {
            key = g_slb_named_keys[i].key;
            shift = false;
            found = true;
            break;
        }
    }

    if (!found && name[1] == '\0') {
        found = slb_lookup_ascii((unsigned char)name[0], &key, &shift);
    }

    if (!found) {
        return false;
    }

    if (down) {
        if (shift) {
            console_hw_push_key(con, SLB_PKT_KEY_DOWN(SLB_KEY_LEFT_SHIFT));
        }
        console_hw_push_key(con, SLB_PKT_KEY_DOWN(key));
    }
    if (up) {
        console_hw_push_key(con, SLB_PKT_KEY_UP(key));
        if (shift) {
            console_hw_push_key(con, SLB_PKT_KEY_UP(SLB_KEY_LEFT_SHIFT));
        }
    }
    return true;
}

void console_hw_service_dma(Xl1200Console *con, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (!con || !io_sram || io_sram_words == 0U || rx_fifo_empty(con)) {
        return;
    }

    /* Check Intel 8237 controller enable (command bit <2> == 0) and Ch.0 unmasked (<0> == 0). */
    if ((con->dmac_regs[DMAC_REG_COMMAND_STATUS] & 0x04U) != 0U) {
        return;
    }
    if ((con->dmac_mask & 0x01U) != 0U) {
        return;
    }

    /*
     * Merlin I/O Board 0 8237 Ch.0 (console RX) maps its 16-bit byte address
     * plus bit 16 from %merlin-serial-control-register bit <5> (0x20U -> +0x10000
     * byte offset = word 0x4000 in io_sram).
     *
     * Byte lane within each 32-bit DTP_FIXNUM SRAM word (standard little-endian
     * per serial/channels.lisp:426-430):
     *   idx&3 == 0 -> <7:0>, 1 -> <15:8>, 2 -> <23:16>, 3 -> <31:24>,
     *   i.e., shift = (byte_addr & 3U) * 8U.
     */
    uint32_t bank_byte_base = ((con->serial_ctrl & SERIAL_CTRL_DMAC_BANK_L) != 0U)
                                  ? UINT32_C(0x10000)
                                  : UINT32_C(0x00000);
    bool auto_init = (con->dmac_ch_mode[0] & 0x10U) != 0U;

    uint8_t byte_val = 0U;
    while (rx_fifo_pop(con, &byte_val)) {
        uint32_t byte_addr = bank_byte_base + (uint32_t)con->dmac_ch_addr[0];
        uint32_t word_idx = byte_addr >> 2;
        if (word_idx < io_sram_words) {
            uint32_t shift = (byte_addr & 3U) * 8U;
            uint32_t ptr = io_sram[word_idx].q.pointer;
            ptr = (ptr & ~(UINT32_C(0xFF) << shift)) | ((uint32_t)byte_val << shift);
            io_sram[word_idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ptr);
        }

        uint16_t prev_cnt = con->dmac_ch_count[0];
        if (prev_cnt == 0U) {
            /* Terminal count reached on Channel 0. */
            con->dmac_status |= 0x01U;
            con->irq_pending = true;
            if (auto_init) {
                con->dmac_ch_addr[0] = con->dmac_ch_base_addr[0];
                con->dmac_ch_count[0] = con->dmac_ch_base_count[0];
            } else {
                con->dmac_ch_addr[0] = (uint16_t)(con->dmac_ch_addr[0] + 1U);
                con->dmac_ch_count[0] = 0xFFFFU;
                con->dmac_mask |= 0x01U;
                con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
                break;
            }
        } else {
            con->dmac_ch_addr[0] = (uint16_t)(con->dmac_ch_addr[0] + 1U);
            con->dmac_ch_count[0] = (uint16_t)(prev_cnt - 1U);
        }
    }
}
