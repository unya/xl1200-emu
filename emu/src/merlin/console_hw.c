/*
 * SPDX-License-Identifier: MIT
 *
 * console_hw.c — Symbolics XL1200 Console, Dual-Channel SCN68562 DUSCC (Ch. A/B),
 *                4-Channel Intel 8237A DMAC, Signetics SCN2674 AVDC Video Timing,
 *                Video/Audio Control, and SLB Input Hardware
 *
 * From-scratch implementation documented from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/l-sys/wired-console.lisp
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 *   - genera-original/sys.sct/serial/{channel-defs.lisp, channels.lisp, interrupt-vectors.lisp}
 */

#include "ivory_emu.h"

#include <ctype.h>
#include <stdlib.h>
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
#define SERIAL_CTRL_DMAC_BANK_L   UINT32_C(0x0020) /* <5> DMAC bank addr bit  */
#define SERIAL_CTRL_DTR_L         UINT32_C(0x0008) /* <3> active-low DTR out  */
#define SERIAL_CTRL_NMI_DISABLE_L UINT32_C(0x0004) /* <2> active-low NMI dis  */
#define SERIAL_CTRL_DEFAULT       UINT32_C(0x00CC) /* reset=1,irq=1,dtr=1,nmi=1 */

/* SCN68562 DUSCC register indices (bits <5:0>, bit <5> = channel A/B) */
#define DUSCC_REG_MASK            UINT32_C(0x3F)
#define DUSCC_CHAN_BIT            UINT32_C(0x20)
#define DUSCC_LOCAL_MASK          UINT32_C(0x1F)

#define DUSCC_REG_CMR1            0x00U /* Channel Mode Register 1            */
#define DUSCC_REG_CMR2            0x01U /* Channel Mode Register 2            */
#define DUSCC_REG_S1R             0x02U /* SYN 1 / Secondary Address 1        */
#define DUSCC_REG_S2R             0x03U /* SYN 2 / Secondary Address 2        */
#define DUSCC_REG_TPR             0x04U /* Transmitter Parameter Register     */
#define DUSCC_REG_TTR             0x05U /* Transmitter Timing Register        */
#define DUSCC_REG_RPR             0x06U /* Receiver Parameter Register        */
#define DUSCC_REG_RTR             0x07U /* Receiver Timing Register           */
#define DUSCC_REG_CTPRH           0x08U /* Counter/Timer Preset High          */
#define DUSCC_REG_CTPRL           0x09U /* Counter/Timer Preset Low           */
#define DUSCC_REG_CTCR            0x0AU /* Counter/Timer Control Register     */
#define DUSCC_REG_OMR             0x0BU /* Output and Miscellaneous Register  */
#define DUSCC_REG_CTH             0x0CU /* Counter/Timer High                 */
#define DUSCC_REG_CTL             0x0DU /* Counter/Timer Low                  */
#define DUSCC_REG_PCR             0x0EU /* Pin Configuration Register         */
#define DUSCC_REG_CCR             0x0FU /* Channel Command Register           */
#define DUSCC_REG_TXFIFO          0x10U /* Transmitter FIFO (0x10..0x13)      */
#define DUSCC_REG_RXFIFO          0x14U /* Receiver FIFO (0x14..0x17)         */
#define DUSCC_REG_RSR             0x18U /* Receiver Status Register           */
#define DUSCC_REG_TRSR            0x19U /* Transmitter/Receiver Status Reg    */
#define DUSCC_REG_ICTSR           0x1AU /* Input and Counter/Timer Status Reg */
#define DUSCC_REG_GSR             0x1BU /* General Status Register (shared)   */
#define DUSCC_REG_IER             0x1CU /* Interrupt Enable Register          */
#define DUSCC_REG_IVR             0x1EU /* Interrupt Vector Unmodified (shared) */
#define DUSCC_REG_ICR             0x1FU /* Interrupt Control Register (shared)*/
#define DUSCC_REG_IVRM            0x3EU /* Interrupt Vector Modified (shared) */

#define DUSCC_TPR_TEOM_ON_DONE    0x10U /* TPR<4> :teom-on-zero-done          */
#define DUSCC_TPR_TX_RTS_CTRL     0x08U /* TPR<3> :tx-rts-control             */
#define DUSCC_TPR_CTS_ENABLE_TX   0x04U /* TPR<2> :cts-enable-tx              */
#define DUSCC_RPR_SYN_STRIP       0x80U /* RPR<7> :syn-strip (COP)            */
#define DUSCC_RPR_FCS_TO_FIFO     0x40U /* RPR<6> :fcs-to-fifo (BOP/COP)      */
#define DUSCC_RPR_ALL_PARTY       0x08U /* RPR<3> :all-party-address (BOP)    */
#define DUSCC_RPR_DCD_ENABLE_RX   0x04U /* RPR<2> :dcd-enable-rx              */
#define DUSCC_OMR_RTS             0x01U /* OMR<0> :rts                        */

#define DUSCC_GSR_RXRDY_A         0x01U
#define DUSCC_GSR_TXRDY_A         0x02U
#define DUSCC_GSR_STATUS_A        0x04U
#define DUSCC_GSR_EXT_CT_A        0x08U
#define DUSCC_GSR_RXRDY_B         0x10U
#define DUSCC_GSR_TXRDY_B         0x20U
#define DUSCC_GSR_STATUS_B        0x40U
#define DUSCC_GSR_EXT_CT_B        0x80U

#define DUSCC_RSR_EOM_DETECT      0x80U /* RSR<7> :eom-detect (sync/BOP/COP)  */
#define DUSCC_RSR_ABORT_DETECT    0x40U /* RSR<6> :abort-detect (BOP)         */
#define DUSCC_RSR_OVERRUN         0x20U /* RSR<5> :overrun-error              */
#define DUSCC_RSR_SYN_FLAG_DETECT 0x04U /* RSR<2> :syn-detect / :flag-detect  */
#define DUSCC_RSR_CRC_ERROR       0x02U /* RSR<1> :crc-error (sync)           */
#define DUSCC_TRSR_TX_EMPTY       0x80U
#define DUSCC_TRSR_LOOP_SENDING   0x40U /* TRSR<6> :loop-sending (BOP loop)   */
#define DUSCC_TRSR_FRAME_COMPLETE 0x20U /* TRSR<5> :frame-complete (sync/BOP) */
#define DUSCC_TRSR_SEND_SOM_ACK   0x10U /* TRSR<4> :send-som-abort-ack / brk  */
#define DUSCC_ICTSR_CT_RUNNING    0x80U
#define DUSCC_ICTSR_CT_ZERO       0x40U /* ICTSR<6> :c-t-zero-count (W1C)     */
#define DUSCC_ICTSR_DELTA_DCD     0x20U /* ICTSR<5> :delta-dcd (W1C)          */
#define DUSCC_ICTSR_DELTA_CTS     0x10U /* ICTSR<4> :delta-cts-lc (W1C)       */
#define DUSCC_ICTSR_EVENT_MASK    0x70U /* C/T zero count + delta DCD/CTS     */

/* DUSCC IER bits (channel-defs.lisp:431-438) */
#define DUSCC_IER_DCD_CTS         0x80U
#define DUSCC_IER_TXRDY           0x40U
#define DUSCC_IER_TRSR_7_3        0x20U
#define DUSCC_IER_RXRDY           0x10U
#define DUSCC_IER_RSR_7_6         0x08U
#define DUSCC_IER_RSR_5_4         0x04U
#define DUSCC_IER_RSR_3_2         0x02U
#define DUSCC_IER_RSR_1_0         0x01U

/* DUSCC ICR bits (channel-defs.lisp:449-456) */
#define DUSCC_ICR_MASTER_EN_B     0x01U
#define DUSCC_ICR_MASTER_EN_A     0x02U
#define DUSCC_ICR_VEC_INCL_STAT   0x04U
#define DUSCC_ICR_BITS_4_2        0x08U

/* DUSCC CCR commands (channel-defs.lisp:466-494) */
#define DUSCC_CMD_XMIT_RESET      0x00U
#define DUSCC_CMD_XMIT_RESET_CRC  0x01U
#define DUSCC_CMD_XMIT_ENABLE     0x02U
#define DUSCC_CMD_XMIT_DISABLE    0x03U
#define DUSCC_CMD_XMIT_SOM        0x04U
#define DUSCC_CMD_XMIT_SOM_PAD    0x05U
#define DUSCC_CMD_XMIT_EOM        0x06U
#define DUSCC_CMD_XMIT_ABORT      0x07U
#define DUSCC_CMD_XMIT_GO_ON_LOOP 0x0BU
#define DUSCC_CMD_XMIT_GO_OFF_LOOP 0x0CU
#define DUSCC_CMD_RECV_RESET      0x40U
#define DUSCC_CMD_RECV_ENABLE     0x42U
#define DUSCC_CMD_RECV_DISABLE    0x43U
#define DUSCC_CMD_CT_START        0x80U
#define DUSCC_CMD_CT_STOP         0x81U
#define DUSCC_CMD_CT_PRESET_FFFF  0x82U
#define DUSCC_CMD_CT_PRESET_REGS  0x83U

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
#define XL1200_VRAM_STRIDE_WORDS  UINT32_C(64)         /* 2048-px power-of-two HW stride */
#define VIDEO_CTRL_BOW_MODE       UINT32_C(0x01)       /* <0>: 0=BOW, 1=WOB         */
#define VIDEO_CTRL_ENABLE         UINT32_C(0x02)       /* <1>: 1=enabled            */
#define VIDEO_CTRL_BLACK_MODE     UINT32_C(0x04)       /* <2>: 1=forced black       */
#define VIDEO_CTRL_AUDIO_ENABLE   UINT32_C(0x08)       /* <3>: audio enable         */
#define VIDEO_CTRL_AUDIO_FREQ     UINT32_C(0x10)       /* <4>: audio frequency      */
#define VIDEO_CTRL_VRETRACE       UINT32_C(0x80000000) /* <31> (RO): vertical retrace */
#define VIDEO_CTRL_MASK           UINT32_C(0x1F)
#define VIDEO_CTRL_RENDER_MASK    (VIDEO_CTRL_BOW_MODE | VIDEO_CTRL_ENABLE | VIDEO_CTRL_BLACK_MODE)

/* SLB host->console TX command state & defaults (packed in con->slb_cmd_state) */
#define SLB_CMD_STATE_MASK        0x0FU /* bits <3:0>: Ch.A TX parser state  */
#define SLB_CMD_IDLE              0x00U
#define SLB_CMD_BRIGHTNESS_LO     0x01U /* 0x90 waiting for 7-bit data byte  */
#define SLB_CMD_BRIGHTNESS_HI     0x02U /* 0x91 waiting for 7-bit data byte  */
#define SLB_CMD_VOLUME            0x03U /* 0x92 waiting for 6-bit data byte  */
#define SLB_CMD_SERIAL_DATA_LO    0x04U /* 0xB0 waiting for 7-bit serial data */
#define SLB_CMD_SERIAL_DATA_HI    0x05U /* 0xB1 waiting for 7-bit serial data */
#define SLB_CMD_SERIAL_PARAM_0    0x06U /* 0xC0 waiting for baud param       */
#define SLB_CMD_SERIAL_PARAM_1    0x07U /* 0xC1 waiting for async param      */
#define SLB_CMD_SERIAL_PARAM_2    0x08U /* 0xC2 waiting for mode param       */
#define SLB_CMD_SERIAL_PARAM_3    0x09U /* 0xC3 waiting for command param    */
#define SLB_SWITCHPACK_DEFAULT    XL1200_SLB_SWITCHPACK_BW /* 80 MHz B&W monitor switchpack */
#define SLB_PKT_ALL_KEYS_UP       UINT16_C(0xA000)

/* Unused audio_flags bits <4:1> track SLB console serial CD/CTS & explicit CMR1 programming */
#define CONSOLE_FLAG_SLB_PREV_CD    0x02U
#define CONSOLE_FLAG_SLB_PREV_CTS   0x04U
#define CONSOLE_FLAG_CMR1_WRITTEN_A 0x08U
#define CONSOLE_FLAG_CMR1_WRITTEN_B 0x10U

/* Heap-allocated HDLC/COP/SLB/C-T extended state (stored in MerlinBoard.serial_ext
 * or MerlinIoBoard.serial_ext). */
#define DUSCC_HDLC_MAX_FRAME      4096U
#define DUSCC_SEXT_SNAP_MAGIC     UINT32_C(0x54584553) /* "SEXT" LE */
#define DUSCC_SEXT_SNAP_VERSION   1U

typedef struct ConsoleSerialExt {
    uint8_t  hdlc_tx_buf[2][DUSCC_HDLC_MAX_FRAME];
    uint16_t hdlc_tx_len[2];
    bool     hdlc_tx_som[2];
    uint8_t  hdlc_rx_buf[2][DUSCC_HDLC_MAX_FRAME];
    uint16_t hdlc_rx_len[2];
    bool     hdlc_rx_pending[2];
    uint8_t  slb_serial_params[4]; /* 0xC0..0xC3 param bytes */
    uint8_t  slb_modem_ctrl;       /* 0xA0..0xA3 bit0=DTR, bit1=RTS */
    bool     tx_disabled[2];       /* Explicit CCR XMIT_DISABLE latch */
    bool     rx_disabled[2];       /* Explicit CCR RECV_DISABLE latch */
    bool     hdlc_loop_on[2];      /* BOP Loop mode active-on-loop */
    uint64_t ct_accum_ns[2];       /* Sub-tick accumulator for DUSCC Counter/Timer */
    Xl1200SerialLineParams last_params[3];
    bool     last_params_valid[3];
} ConsoleSerialExt;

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

/* Held SLB modifier bits for hardware c-[m-]h-Function NMI detection */
#define SLB_MOD_LCTRL             0x01U
#define SLB_MOD_RCTRL             0x02U
#define SLB_MOD_LHYPER            0x04U
#define SLB_MOD_RHYPER            0x08U
#define SLB_MOD_LMETA             0x10U
#define SLB_MOD_RMETA             0x20U
#define SLB_MOD_CTRL_MASK         (SLB_MOD_LCTRL | SLB_MOD_RCTRL)
#define SLB_MOD_HYPER_MASK        (SLB_MOD_LHYPER | SLB_MOD_RHYPER)

/* ========================================================================== *
 * Internal FIFO & Serial Helpers                                             *
 * ========================================================================== */

static bool fifo_empty(uint16_t head, uint16_t tail) {
    return head == tail;
}

static bool fifo_push_u8(uint8_t *buf, uint16_t cap, uint16_t *head, uint16_t tail, uint8_t val) {
    uint16_t next = (uint16_t)((*head + 1U) % cap);
    if (next == tail) {
        return false;
    }
    buf[*head] = val;
    *head = next;
    return true;
}

static bool fifo_pop_u8(const uint8_t *buf, uint16_t cap, uint16_t head, uint16_t *tail, uint8_t *out) {
    if (head == *tail) {
        return false;
    }
    *out = buf[*tail];
    *tail = (uint16_t)((*tail + 1U) % cap);
    return true;
}

static uint16_t rx_ch_count(const Xl1200Console *con, uint8_t ch) {
    uint16_t head = (ch == 0U) ? con->rx_head : con->ch_b_rx_head;
    uint16_t tail = (ch == 0U) ? con->rx_tail : con->ch_b_rx_tail;
    return (uint16_t)((head + XL1200_RX_FIFO_CAP - tail) % XL1200_RX_FIFO_CAP);
}

static uint16_t rx_ch_free(const Xl1200Console *con, uint8_t ch) {
    return (uint16_t)((XL1200_RX_FIFO_CAP - 1U) - rx_ch_count(con, ch));
}

static bool rx_ch_empty(const Xl1200Console *con, uint8_t ch) {
    if (ch == 0U) {
        return fifo_empty(con->rx_head, con->rx_tail);
    }
    return fifo_empty(con->ch_b_rx_head, con->ch_b_rx_tail);
}

static bool rx_ch_push(Xl1200Console *con, uint8_t ch, uint8_t byte_val) {
    bool ok;
    if (ch == 0U) {
        ok = fifo_push_u8(con->rx_fifo, XL1200_RX_FIFO_CAP, &con->rx_head, con->rx_tail, byte_val);
    } else {
        ok = fifo_push_u8(con->ch_b_rx_fifo, XL1200_RX_FIFO_CAP,
                          &con->ch_b_rx_head, con->ch_b_rx_tail, byte_val);
    }
    if (ok) {
        con->serial_rx_count[ch & 1U]++;
    }
    return ok;
}

static bool rx_ch_pop(Xl1200Console *con, uint8_t ch, uint8_t *out) {
    if (ch == 0U) {
        return fifo_pop_u8(con->rx_fifo, XL1200_RX_FIFO_CAP, con->rx_head, &con->rx_tail, out);
    }
    return fifo_pop_u8(con->ch_b_rx_fifo, XL1200_RX_FIFO_CAP,
                       con->ch_b_rx_head, &con->ch_b_rx_tail, out);
}

static bool tx_ch_push(Xl1200Console *con, uint8_t ch, uint8_t byte_val) {
    uint8_t idx = ch & 1U;
    return fifo_push_u8(con->tx_fifo[idx], XL1200_RX_FIFO_CAP,
                        &con->tx_head[idx], con->tx_tail[idx], byte_val);
}

static void sync_legacy_irq(Xl1200Console *con) {
    con->irq_pending = (con->scc_irq_pending || con->dmac_irq_pending);
}

/*
 * Check whether DUSCC interrupt source code (0..7) is both active and enabled:
 *   0: Ch.A RXRDY     4: Ch.B RXRDY
 *   1: Ch.A TXRDY     5: Ch.B TXRDY
 *   2: Ch.A RX/TX St  6: Ch.B RX/TX St
 *   3: Ch.A Ext/C-T   7: Ch.B Ext/C-T
 */
static bool duscc_source_active(const Xl1200Console *con, uint8_t src) {
    uint8_t icr = con->duscc_regs[DUSCC_REG_ICR];
    uint8_t ch = (src >= 4U) ? 1U : 0U;
    uint8_t master_bit = (ch == 0U) ? DUSCC_ICR_MASTER_EN_A : DUSCC_ICR_MASTER_EN_B;
    if ((icr & master_bit) == 0U) {
        return false;
    }

    uint32_t ch_base = (ch == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t ier = con->duscc_regs[ch_base | DUSCC_REG_IER];
    uint8_t kind = src & 3U;

    switch (kind) {
    case 0U: /* RXRDY */
        return ((ier & DUSCC_IER_RXRDY) != 0U) && !rx_ch_empty(con, ch);
    case 1U: /* TXRDY */
        return (ier & DUSCC_IER_TXRDY) != 0U;
    case 2U: { /* RX/TX status (RSR / TRSR<7:3>) */
        uint8_t rsr = con->duscc_regs[ch_base | DUSCC_REG_RSR];
        uint8_t trsr = (uint8_t)(con->duscc_regs[ch_base | DUSCC_REG_TRSR] | DUSCC_TRSR_TX_EMPTY);
        if (((ier & DUSCC_IER_RSR_7_6) != 0U) && ((rsr & 0xC0U) != 0U)) {
            return true;
        }
        if (((ier & DUSCC_IER_RSR_5_4) != 0U) && ((rsr & 0x30U) != 0U)) {
            return true;
        }
        if (((ier & DUSCC_IER_RSR_3_2) != 0U) && ((rsr & 0x0CU) != 0U)) {
            return true;
        }
        if (((ier & DUSCC_IER_RSR_1_0) != 0U) && ((rsr & 0x03U) != 0U)) {
            return true;
        }
        if (((ier & DUSCC_IER_TRSR_7_3) != 0U) && ((trsr & 0xF8U) != 0U)) {
            return true;
        }
        return false;
    }
    case 3U: { /* External / Counter-Timer (ICTSR delta DCD/CTS or C/T zero) */
        uint8_t ictsr = con->duscc_regs[ch_base | DUSCC_REG_ICTSR];
        return ((ier & DUSCC_IER_DCD_CTS) != 0U) && ((ictsr & DUSCC_ICTSR_EVENT_MASK) != 0U);
    }
    default:
        return false;
    }
}

/*
 * Return highest-priority enabled pending SCN68562 source code (0..7), or -1 if none.
 * Priority follows ICR<7:6> (:a, :b, :interleaved-a, :interleaved-b).
 */
static int duscc_highest_pending_source(const Xl1200Console *con) {
    static const uint8_t prio_orders[4][8] = {
        { 0, 1, 2, 3, 4, 5, 6, 7 }, /* 0: Ch. A > Ch. B */
        { 4, 5, 6, 7, 0, 1, 2, 3 }, /* 1: Ch. B > Ch. A */
        { 0, 4, 1, 5, 2, 6, 3, 7 }, /* 2: Interleaved A first */
        { 4, 0, 5, 1, 6, 2, 7, 3 }  /* 3: Interleaved B first */
    };
    uint8_t mode = (uint8_t)((con->duscc_regs[DUSCC_REG_ICR] >> 6) & 3U);
    for (size_t i = 0U; i < 8U; i++) {
        uint8_t src = prio_orders[mode][i];
        if (duscc_source_active(con, src)) {
            return (int)src;
        }
    }
    return -1;
}

static void duscc_update_irqs(Xl1200Console *con) {
    con->scc_irq_pending = (duscc_highest_pending_source(con) >= 0);
    sync_legacy_irq(con);
}

static uint8_t duscc_compute_ivrm(const Xl1200Console *con) {
    uint8_t ivr = con->duscc_regs[DUSCC_REG_IVR];
    uint8_t icr = con->duscc_regs[DUSCC_REG_ICR];
    if ((icr & DUSCC_ICR_VEC_INCL_STAT) == 0U) {
        return ivr;
    }
    int src = duscc_highest_pending_source(con);
    if (src < 0) {
        return ivr;
    }
    if ((icr & DUSCC_ICR_BITS_4_2) != 0U) {
        return (uint8_t)((ivr & (uint8_t)~0x1CU) | (((uint8_t)src & 0x07U) << 2));
    }
    return (uint8_t)((ivr & (uint8_t)~0x07U) | ((uint8_t)src & 0x07U));
}

static uint8_t duscc_compute_gsr(const Xl1200Console *con) {
    uint8_t gsr = (uint8_t)(DUSCC_GSR_TXRDY_A | DUSCC_GSR_TXRDY_B);

    if (!rx_ch_empty(con, 0U)) {
        gsr |= DUSCC_GSR_RXRDY_A;
    }
    if ((con->duscc_regs[DUSCC_REG_RSR] != 0U) ||
        ((con->duscc_regs[DUSCC_REG_TRSR] & 0x78U) != 0U)) {
        gsr |= DUSCC_GSR_STATUS_A;
    }
    if ((con->duscc_regs[DUSCC_REG_ICTSR] & DUSCC_ICTSR_EVENT_MASK) != 0U) {
        gsr |= DUSCC_GSR_EXT_CT_A;
    }

    if (!rx_ch_empty(con, 1U)) {
        gsr |= DUSCC_GSR_RXRDY_B;
    }
    if ((con->duscc_regs[DUSCC_CHAN_BIT | DUSCC_REG_RSR] != 0U) ||
        ((con->duscc_regs[DUSCC_CHAN_BIT | DUSCC_REG_TRSR] & 0x78U) != 0U)) {
        gsr |= DUSCC_GSR_STATUS_B;
    }
    if ((con->duscc_regs[DUSCC_CHAN_BIT | DUSCC_REG_ICTSR] & DUSCC_ICTSR_EVENT_MASK) != 0U) {
        gsr |= DUSCC_GSR_EXT_CT_B;
    }

    return (uint8_t)(gsr | con->duscc_regs[DUSCC_REG_GSR]);
}

static uint8_t slb_get_cmd_state(const Xl1200Console *con) {
    return (uint8_t)(con->slb_cmd_state & SLB_CMD_STATE_MASK);
}

static void slb_set_cmd_state(Xl1200Console *con, uint8_t st) {
    con->slb_cmd_state = (uint8_t)((con->slb_cmd_state & (uint8_t)~SLB_CMD_STATE_MASK) |
                                   (st & SLB_CMD_STATE_MASK));
}

static bool console_is_io_board_ext(const Xl1200Console *con) {
    return (con != NULL && (con->audio_flags & XL1200_CONSOLE_FLAG_IO_BOARD_EXT) != 0U &&
            con->sdl_handle != NULL);
}

static uint8_t console_host_ch(const Xl1200Console *con, uint8_t local_ch) {
    if (console_is_io_board_ext(con)) {
        const Xl1200ConsoleExtHost *host = (const Xl1200ConsoleExtHost *)con->sdl_handle;
        return (uint8_t)(host->channel_base + (local_ch & 1U));
    }
    return local_ch;
}

static Xl1200SerialProto duscc_proto_mode(const Xl1200Console *con, uint8_t ch) {
    uint8_t idx = ch & 1U;
    uint8_t written_bit = (idx == 0U) ? CONSOLE_FLAG_CMR1_WRITTEN_A : CONSOLE_FLAG_CMR1_WRITTEN_B;
    if ((con->audio_flags & written_bit) == 0U) {
        return XL1200_SERIAL_PROTO_ASYNC;
    }
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t proto = con->duscc_regs[ch_base | DUSCC_REG_CMR1] & 0x07U;
    switch (proto) {
    case 0U:
    case 1U:
        return XL1200_SERIAL_PROTO_BOP;
    case 2U:
    case 3U:
        return XL1200_SERIAL_PROTO_LOOP;
    case 4U:
    case 5U:
    case 6U:
        return XL1200_SERIAL_PROTO_COP;
    default:
        return XL1200_SERIAL_PROTO_ASYNC;
    }
}

static bool duscc_is_frame_mode(const Xl1200Console *con, uint8_t ch) {
    return duscc_proto_mode(con, ch) != XL1200_SERIAL_PROTO_ASYNC;
}

static uint16_t duscc_compute_fcs(uint8_t fcs_sel, const uint8_t *data, size_t len) {
    /* CMR2<2:0>: 4/5 = CRC-16 (poly 0xA001), 6/7 = CRC-CCITT (poly 0x8408) */
    uint16_t init = ((fcs_sel & 1U) != 0U) ? 0xFFFFU : 0x0000U;
    uint16_t poly = (fcs_sel >= 6U) ? 0x8408U : 0xA001U;
    uint16_t crc = init;
    for (size_t i = 0U; i < len; i++) {
        crc ^= (uint16_t)data[i];
        for (uint32_t b = 0U; b < 8U; b++) {
            if ((crc & 1U) != 0U) {
                crc = (uint16_t)((crc >> 1) ^ poly);
            } else {
                crc >>= 1;
            }
        }
    }
    return ((fcs_sel & 1U) != 0U) ? (uint16_t)(~crc) : crc;
}

static const Xl1200SerialExtCallbacks *console_get_ext_cb(const Xl1200Console *con) {
    if (!con) {
        return NULL;
    }
    if (console_is_io_board_ext(con)) {
        const Xl1200ConsoleExtHost *host = (const Xl1200ConsoleExtHost *)con->sdl_handle;
        return host->ext_cb;
    }
    if ((con->audio_flags & XL1200_CONSOLE_FLAG_SERIAL_EXT_CB) == 0U) {
        return NULL;
    }
    const MerlinBoard *board = (const MerlinBoard *)((const uint8_t *)con - offsetof(MerlinBoard, console));
    const Xl1200SerialExtCallbacks *cb = &board->serial_ext_cb;
    uintptr_t fn_bits = (uintptr_t)cb->set_modem_ctrl ^
                        (uintptr_t)cb->tx_frame ^
                        (uintptr_t)cb->rx_frame ^
                        (uintptr_t)cb->on_line_params ^
                        (uintptr_t)cb->send_break ^
                        (uintptr_t)cb->tx_abort;
    if (cb->board_cookie != ((uintptr_t)board ^ fn_bits)) {
        return NULL;
    }
    return cb;
}

static ConsoleSerialExt *console_get_ext_state(Xl1200Console *con, bool allocate) {
    if (!con) {
        return NULL;
    }
    if (console_is_io_board_ext(con)) {
        Xl1200ConsoleExtHost *host = (Xl1200ConsoleExtHost *)con->sdl_handle;
        if (host->ext_state_ptr == NULL) {
            return NULL;
        }
        if (*host->ext_state_ptr == NULL && allocate) {
            *host->ext_state_ptr = calloc(1U, sizeof(ConsoleSerialExt));
        }
        return (ConsoleSerialExt *)(*host->ext_state_ptr);
    }
    if ((con->audio_flags & (XL1200_CONSOLE_FLAG_SERIAL_EXT_CB |
                             XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB)) == 0U) {
        return NULL;
    }
    MerlinBoard *board = (MerlinBoard *)((uint8_t *)con - offsetof(MerlinBoard, console));
    if (board->serial_ext == NULL && allocate) {
        board->serial_ext = calloc(1U, sizeof(ConsoleSerialExt));
    }
    return (ConsoleSerialExt *)board->serial_ext;
}

static const ConsoleSerialExt *console_get_ext_state_const(const Xl1200Console *con) {
    if (!con) {
        return NULL;
    }
    if (console_is_io_board_ext(con)) {
        const Xl1200ConsoleExtHost *host = (const Xl1200ConsoleExtHost *)con->sdl_handle;
        return (host->ext_state_ptr != NULL) ? (const ConsoleSerialExt *)(*host->ext_state_ptr) : NULL;
    }
    if ((con->audio_flags & (XL1200_CONSOLE_FLAG_SERIAL_EXT_CB |
                             XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB)) == 0U) {
        return NULL;
    }
    const MerlinBoard *board = (const MerlinBoard *)((const uint8_t *)con - offsetof(MerlinBoard, console));
    return (const ConsoleSerialExt *)board->serial_ext;
}

static void duscc_decode_line_params(const Xl1200Console *con, uint8_t ch,
                                     Xl1200SerialLineParams *out) {
    static const uint32_t k_baud_table[16] = {
        50U, 75U, 110U, 134U, 150U, 200U, 300U, 600U,
        1050U, 1200U, 2000U, 2400U, 4800U, 9600U, 19200U, 38400U
    };
    uint8_t idx = ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t cmr1 = con->duscc_regs[ch_base | DUSCC_REG_CMR1];
    uint8_t tpr  = con->duscc_regs[ch_base | DUSCC_REG_TPR];
    uint8_t ttr  = con->duscc_regs[ch_base | DUSCC_REG_TTR];
    uint8_t rtr  = con->duscc_regs[ch_base | DUSCC_REG_RTR];

    memset(out, 0, sizeof(*out));
    out->proto = (uint8_t)duscc_proto_mode(con, idx);
    /* BRG clock select: TTR<6:4> == 3 (:brg) or RTR<6:4> == 2 (:brg) */
    uint8_t tclk = (uint8_t)((ttr >> 4) & 0x07U);
    uint8_t rclk = (uint8_t)((rtr >> 4) & 0x07U);
    if (tclk == 3U) {
        out->baud = k_baud_table[ttr & 0x0FU];
    } else if (rclk == 2U) {
        out->baud = k_baud_table[rtr & 0x0FU];
    } else {
        out->baud = k_baud_table[ttr & 0x0FU];
    }
    out->data_bits = (uint8_t)(5U + (tpr & 0x03U));
    if (out->proto == XL1200_SERIAL_PROTO_ASYNC || out->proto == XL1200_SERIAL_PROTO_COP) {
        uint8_t pmode = (uint8_t)((cmr1 >> 3) & 0x03U);
        bool podd = ((cmr1 & 0x20U) != 0U);
        if (pmode == 2U) {
            out->parity = podd ? (uint8_t)XL1200_SERIAL_PARITY_ODD : (uint8_t)XL1200_SERIAL_PARITY_EVEN;
        } else if (pmode == 3U) {
            out->parity = podd ? (uint8_t)XL1200_SERIAL_PARITY_MARK : (uint8_t)XL1200_SERIAL_PARITY_SPACE;
        } else {
            out->parity = (uint8_t)XL1200_SERIAL_PARITY_NONE;
        }
    } else {
        out->parity = (uint8_t)XL1200_SERIAL_PARITY_NONE;
    }
    uint8_t sb_nib = (uint8_t)((tpr >> 4) & 0x0FU);
    if (sb_nib >= 0x0FU) {
        out->stop_bits_x2 = 4U; /* 2 stop bits */
    } else if (sb_nib >= 0x08U) {
        out->stop_bits_x2 = 3U; /* 1.5 stop bits */
    } else {
        out->stop_bits_x2 = 2U; /* 1 stop bit */
    }
    out->rts_cts = ((tpr & (DUSCC_TPR_CTS_ENABLE_TX | DUSCC_TPR_TX_RTS_CTRL)) != 0U);
}

static void slb_decode_line_params(const ConsoleSerialExt *ext, Xl1200SerialLineParams *out) {
    static const uint32_t k_slb_baud[16] = {
        0U, 50U, 75U, 110U, 134U, 150U, 300U, 600U,
        1200U, 1800U, 2400U, 3600U, 4800U, 7200U, 9600U, 19200U
    };
    static const uint8_t k_slb_dbits[4] = { 5U, 7U, 6U, 8U };
    memset(out, 0, sizeof(*out));
    out->proto = (uint8_t)XL1200_SERIAL_PROTO_ASYNC;
    out->baud = 9600U;
    out->data_bits = 8U;
    out->parity = (uint8_t)XL1200_SERIAL_PARITY_NONE;
    out->stop_bits_x2 = 2U;
    if (!ext) {
        return;
    }
    uint8_t bcode = ext->slb_serial_params[0] & 0x0FU;
    if (bcode != 0U) {
        out->baud = k_slb_baud[bcode];
    }
    uint8_t async = ext->slb_serial_params[1];
    if (async != 0U) {
        bool pen = (async & 0x01U) != 0U;
        bool podd = (async & 0x02U) != 0U;
        out->parity = !pen ? (uint8_t)XL1200_SERIAL_PARITY_NONE
                           : (podd ? (uint8_t)XL1200_SERIAL_PARITY_ODD
                                   : (uint8_t)XL1200_SERIAL_PARITY_EVEN);
        uint8_t sb = (uint8_t)((async >> 2) & 0x03U);
        out->stop_bits_x2 = (sb == 3U) ? 4U : ((sb == 2U) ? 3U : 2U);
        out->data_bits = k_slb_dbits[(async >> 5) & 0x03U];
    }
}

static void console_notify_line_params(Xl1200Console *con, uint8_t local_ch) {
    const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
    if (!ext_cb || ext_cb->on_line_params == NULL) {
        return;
    }
    Xl1200SerialLineParams lp;
    if (local_ch == 2U) {
        const ConsoleSerialExt *ext = console_get_ext_state_const(con);
        slb_decode_line_params(ext, &lp);
    } else {
        duscc_decode_line_params(con, local_ch & 1U, &lp);
    }
    ConsoleSerialExt *ext = console_get_ext_state(con, true);
    if (ext != NULL && local_ch < 3U) {
        if (ext->last_params_valid[local_ch] &&
            memcmp(&ext->last_params[local_ch], &lp, sizeof(lp)) == 0) {
            return;
        }
        ext->last_params[local_ch] = lp;
        ext->last_params_valid[local_ch] = true;
    }
    uint8_t host_ch = (local_ch == 2U) ? 2U : console_host_ch(con, local_ch);
    ext_cb->on_line_params(ext_cb->ctx, host_ch, &lp);
}

static void console_notify_modem_ctrl(Xl1200Console *con, uint8_t ch) {
    const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
    if (!ext_cb || ext_cb->set_modem_ctrl == NULL) {
        return;
    }
    uint8_t idx = ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    /* Ch.B DTR comes from active-low MERLIN_SERIAL_CTRL_PMA<3>; Ch.A has no DTR pin */
    bool dtr = (idx == 1U) ? ((con->serial_ctrl & SERIAL_CTRL_DTR_L) == 0U) : true;
    bool rts = (con->duscc_regs[ch_base | DUSCC_REG_OMR] & DUSCC_OMR_RTS) != 0U;
    ext_cb->set_modem_ctrl(ext_cb->ctx, console_host_ch(con, idx), dtr, rts);
}

static bool duscc_refresh_modem_status(Xl1200Console *con, uint8_t ch) {
    if (!con || con->serial_cb.modem_status == NULL) {
        return false;
    }
    uint8_t idx = ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t prev = con->duscc_regs[ch_base | DUSCC_REG_ICTSR];
    uint8_t live = con->serial_cb.modem_status(con->serial_cb.ctx, console_host_ch(con, idx)) & 0x0FU;
    uint8_t delta = (uint8_t)((prev ^ live) & 0x0CU);
    uint8_t next = (uint8_t)((prev & 0xF0U) | live);
    if ((delta & 0x04U) != 0U) {
        next |= DUSCC_ICTSR_DELTA_CTS;
    }
    if ((delta & 0x08U) != 0U) {
        next |= DUSCC_ICTSR_DELTA_DCD;
    }
    con->duscc_regs[ch_base | DUSCC_REG_ICTSR] = next;
    return delta != 0U;
}

static uint8_t slb_get_held_keys(const Xl1200Console *con) {
    return (uint8_t)((con->slb_cmd_state >> 4) & 0x0FU);
}

static void slb_set_held_keys(Xl1200Console *con, uint8_t count) {
    if (count > 15U) {
        count = 15U;
    }
    con->slb_cmd_state = (uint8_t)((con->slb_cmd_state & SLB_CMD_STATE_MASK) |
                                   (uint8_t)(count << 4));
}

static void console_notify_audio_change(Xl1200Console *con) {
    bool enabled = con->speaker_bit;
    bool freq_hi = ((con->video_ctrl & VIDEO_CTRL_AUDIO_FREQ) != 0U);
    uint8_t slb_vol = (uint8_t)(con->slb_volume & 0x3FU);

    if (freq_hi) {
        con->audio_flags |= XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI;
    } else {
        con->audio_flags &= (uint8_t)~XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI;
    }
    con->audio_event_seq++;

    if ((con->audio_flags & XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB) != 0U) {
        MerlinBoard *board = (MerlinBoard *)((uint8_t *)con - offsetof(MerlinBoard, console));
        const Xl1200AudioCallback *cb = &board->audio_cb;
        if (cb->on_audio_change != NULL &&
            cb->board_cookie == ((uintptr_t)board ^ (uintptr_t)cb->on_audio_change)) {
            uint64_t guest_us = (cb->get_guest_us != NULL)
                                    ? cb->get_guest_us(cb->ctx)
                                    : (uint64_t)con->audio_guest_us;
            con->audio_guest_us = (uint32_t)guest_us;
            cb->on_audio_change(cb->ctx, guest_us, enabled, freq_hi, slb_vol);
        }
    }
}

/*
 * SLB Console Command Responder (Ch. A TX -> Ch. A RX status packets & Console Serial ch.2).
 * Verified against genera-original/sys.sct/i-sys/console.lisp:237-244,350-364,
 * genera-original/sys.sct/l-sys/wired-console.lisp:311-334, and
 * genera-original/sys.sct/serial/console-interface.lisp:101-180:
 *   - 0x80 (%CONSOLE-INITIALIZE-CONSOLE): queue 2-byte STATUS subtype 2 (switchpack)
 *   - 0x90/0x91 + val (%CONSOLE-SET-BRIGHTNESS): store brightness, reply subtype 0
 *   - 0x92 + val (%CONSOLE-SET-VOLUME): store volume (val & 0x3F), reply subtype 1
 *   - 0xA0..0xA3 (%CONSOLE-SET-MODEM-STATUS): bit 0 = DTR, bit 1 = RTS -> ch 2
 *   - 0xB0/0xB1 + val (%CONSOLE-SEND-SERIAL-DATA): 8-bit byte -> ch 2, reply 0xE4 (window=4)
 *   - 0xC0..0xC3 + val (SERIAL-PARAM baud/async/mode/cmd): latch console serial params
 *   - 0xD0 (%CONSOLE-RESET-SERIAL-SILO): reset console serial silo, reply 0xE4 (window=4)
 */
static void slb_handle_tx_byte(Xl1200Console *con, uint8_t val) {
    if ((val & 0x80U) != 0U) {
        slb_set_cmd_state(con, SLB_CMD_IDLE);
        if (val == 0x80U) {
            uint8_t sp = con->slb_switchpack;
            (void)rx_ch_push(con, 0U, (uint8_t)(0xB4U | ((sp >> 7) & 1U)));
            (void)rx_ch_push(con, 0U, (uint8_t)(sp & 0x7FU));
        } else if (val == 0x90U) {
            slb_set_cmd_state(con, SLB_CMD_BRIGHTNESS_LO);
        } else if (val == 0x91U) {
            slb_set_cmd_state(con, SLB_CMD_BRIGHTNESS_HI);
        } else if (val == 0x92U) {
            slb_set_cmd_state(con, SLB_CMD_VOLUME);
        } else if (val >= 0xA0U && val <= 0xA3U) {
            bool dtr = (val & 0x01U) != 0U;
            bool rts = (val & 0x02U) != 0U;
            ConsoleSerialExt *ext = console_get_ext_state(con, false);
            if (ext != NULL) {
                ext->slb_modem_ctrl = (uint8_t)(val & 0x03U);
            }
            const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
            if (ext_cb != NULL && ext_cb->set_modem_ctrl != NULL) {
                ext_cb->set_modem_ctrl(ext_cb->ctx, 2U, dtr, rts);
            }
        } else if (val == 0xB0U) {
            slb_set_cmd_state(con, SLB_CMD_SERIAL_DATA_LO);
        } else if (val == 0xB1U) {
            slb_set_cmd_state(con, SLB_CMD_SERIAL_DATA_HI);
        } else if (val >= 0xC0U && val <= 0xC3U) {
            slb_set_cmd_state(con, (uint8_t)(SLB_CMD_SERIAL_PARAM_0 + (val - 0xC0U)));
        } else if (val == 0xD0U) {
            /* Reset console serial silo and restore full 4-byte TX window (0xE4). */
            (void)rx_ch_push(con, 0U, 0xE4U);
        }
        return;
    }

    uint8_t st = slb_get_cmd_state(con);
    slb_set_cmd_state(con, SLB_CMD_IDLE);
    if (st == SLB_CMD_BRIGHTNESS_LO || st == SLB_CMD_BRIGHTNESS_HI) {
        uint8_t b = (uint8_t)(((st == SLB_CMD_BRIGHTNESS_HI) ? 0x80U : 0x00U) | (val & 0x7FU));
        con->slb_brightness = b;
        (void)rx_ch_push(con, 0U, (uint8_t)(0xB0U | ((b >> 7) & 1U)));
        (void)rx_ch_push(con, 0U, (uint8_t)(b & 0x7FU));
    } else if (st == SLB_CMD_VOLUME) {
        uint8_t v = (uint8_t)(val & 0x3FU);
        con->slb_volume = v;
        (void)rx_ch_push(con, 0U, 0xB2U);
        (void)rx_ch_push(con, 0U, v);
        console_notify_audio_change(con);
    } else if (st == SLB_CMD_SERIAL_DATA_LO || st == SLB_CMD_SERIAL_DATA_HI) {
        uint8_t b = (uint8_t)(((st == SLB_CMD_SERIAL_DATA_HI) ? 0x80U : 0x00U) | (val & 0x7FU));
        if (con->serial_cb.on_tx_byte != NULL) {
            con->serial_cb.on_tx_byte(con->serial_cb.ctx, 2U, b);
        }
        /* Replenish console serial TX window (SERIAL-WINDOW = 4 -> 0xE4). */
        (void)rx_ch_push(con, 0U, 0xE4U);
    } else if (st >= SLB_CMD_SERIAL_PARAM_0 && st <= SLB_CMD_SERIAL_PARAM_3) {
        uint8_t pidx = (uint8_t)(st - SLB_CMD_SERIAL_PARAM_0);
        ConsoleSerialExt *ext = console_get_ext_state(con, true);
        if (ext != NULL) {
            ext->slb_serial_params[pidx] = (uint8_t)(val & 0x7FU);
        }
        if (pidx == 0U || pidx == 1U) {
            console_notify_line_params(con, 2U);
        } else if (pidx == 3U && (val & 0x01U) == 0U) {
            /* SLB command 0xC3 val=0 asserts break (val=1 clears break). */
            const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
            if (ext_cb != NULL && ext_cb->send_break != NULL) {
                ext_cb->send_break(ext_cb->ctx, 2U);
            }
        }
    }
}

/*
 * Decode Signetics SCN2674 AVDC raster geometry from IR0..IR7
 * (docs/hardware-reference/05-xl1200-workstation-peripherals.md §2.2):
 *   width  = (IR5 + 1) * 32
 *   height = (IR4 + 1) * ((IR0 >> 3) + 1)
 * e.g. :80MHZ (56 14 9 2 109 35 0 192) & :MONITERM (56 14 9 4 109 35 0 192) -> 1152x880.
 */
static void scn2674_update_raster(Xl1200Console *con) {
    uint8_t ir0 = con->video_8158_regs[0];
    uint8_t ir4 = con->video_8158_regs[4];
    uint8_t ir5 = con->video_8158_regs[5];
    if (ir0 == 0U || ir4 == 0U || ir5 == 0U) {
        return;
    }
    uint32_t lines_per_row = (((uint32_t)ir0 >> 3) & 0x0FU) + 1U;
    uint32_t active_rows = ((uint32_t)ir4 & 0x7FU) + 1U;
    uint32_t active_chars = (uint32_t)ir5 + 1U;
    uint32_t w = active_chars * 32U;
    uint32_t h = active_rows * lines_per_row;
    if (w >= 64U && w <= 2048U && h >= 64U && h <= 1024U) {
        con->width = w;
        con->height = h;
        if (!con->overscan_trim) {
            con->view_x = 0U;
            con->view_y = 0U;
            con->view_w = w;
            con->view_h = h;
        }
        con->vram_dirty = true;
    }
}

static void duscc_hdlc_reset_tx(Xl1200Console *con, uint8_t ch) {
    uint8_t idx = ch & 1U;
    ConsoleSerialExt *ext = console_get_ext_state(con, false);
    if (ext != NULL) {
        ext->hdlc_tx_len[idx] = 0U;
        ext->hdlc_tx_som[idx] = false;
    }
    con->tx_head[idx] = 0U;
    con->tx_tail[idx] = 0U;
}

static void duscc_hdlc_reset_rx(Xl1200Console *con, uint8_t ch) {
    uint8_t idx = ch & 1U;
    ConsoleSerialExt *ext = console_get_ext_state(con, false);
    if (ext != NULL) {
        ext->hdlc_rx_len[idx] = 0U;
        ext->hdlc_rx_pending[idx] = false;
    }
}

static void duscc_hdlc_finish_tx_frame(Xl1200Console *con, uint8_t ch) {
    uint8_t idx = ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t conn_mode = (uint8_t)((con->duscc_regs[ch_base | DUSCC_REG_CMR2] >> 6) & 3U);
    ConsoleSerialExt *ext = console_get_ext_state(con, true);

    if (ext != NULL) {
        uint16_t flen = ext->hdlc_tx_len[idx];
        if (flen > 0U) {
            if (conn_mode == 2U) {
                memcpy(ext->hdlc_rx_buf[idx], ext->hdlc_tx_buf[idx], flen);
                ext->hdlc_rx_len[idx] = flen;
                ext->hdlc_rx_pending[idx] = true;
            } else {
                const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
                if (ext_cb != NULL && ext_cb->tx_frame != NULL) {
                    ext_cb->tx_frame(ext_cb->ctx, console_host_ch(con, idx),
                                     ext->hdlc_tx_buf[idx], (size_t)flen);
                }
            }
        }
        ext->hdlc_tx_len[idx] = 0U;
        ext->hdlc_tx_som[idx] = false;
    } else {
        /* Standalone Xl1200Console fallback (up to XL1200_RX_FIFO_CAP - 1 bytes). */
        uint8_t tmp[XL1200_RX_FIFO_CAP];
        uint16_t flen = 0U;
        uint8_t b = 0U;
        while (flen < (XL1200_RX_FIFO_CAP - 1U) &&
               fifo_pop_u8(con->tx_fifo[idx], XL1200_RX_FIFO_CAP,
                           con->tx_head[idx], &con->tx_tail[idx], &b)) {
            tmp[flen++] = b;
        }
        if (flen > 0U && conn_mode == 2U) {
            for (uint16_t i = 0U; i < flen; i++) {
                (void)rx_ch_push(con, idx, tmp[i]);
            }
        }
    }

    con->duscc_regs[ch_base | DUSCC_REG_TRSR] |=
        (uint8_t)(DUSCC_TRSR_TX_EMPTY | DUSCC_TRSR_FRAME_COMPLETE);
    duscc_update_irqs(con);
}

static void duscc_tx_byte(Xl1200Console *con, uint8_t ch, uint8_t val) {
    uint8_t idx = ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;

    con->duscc_regs[ch_base | DUSCC_REG_TXFIFO] = val;
    con->duscc_regs[ch_base | DUSCC_REG_TRSR] |= DUSCC_TRSR_TX_EMPTY;

    const ConsoleSerialExt *ext_c = console_get_ext_state_const(con);
    if (ext_c != NULL && ext_c->tx_disabled[idx]) {
        duscc_update_irqs(con);
        return;
    }

    /* CTS-gated transmit (TPR<2>) when a live modem status callback is attached */
    if ((con->duscc_regs[ch_base | DUSCC_REG_TPR] & DUSCC_TPR_CTS_ENABLE_TX) != 0U &&
        con->serial_cb.modem_status != NULL) {
        uint8_t mstat = con->serial_cb.modem_status(con->serial_cb.ctx, console_host_ch(con, idx));
        if ((mstat & 0x04U) == 0U) {
            duscc_update_irqs(con);
            return;
        }
    }

    con->serial_tx_count[idx]++;

    if (duscc_is_frame_mode(con, idx)) {
        ConsoleSerialExt *ext = console_get_ext_state(con, true);
        if (ext != NULL) {
            if (ext->hdlc_tx_len[idx] < DUSCC_HDLC_MAX_FRAME) {
                ext->hdlc_tx_buf[idx][ext->hdlc_tx_len[idx]++] = val;
            }
        } else {
            (void)tx_ch_push(con, idx, val);
        }
        duscc_update_irqs(con);
        return;
    }

    /* Mask async character to programmed data width (5..8 bits) when CMR1 was written */
    uint8_t written_bit = (idx == 0U) ? CONSOLE_FLAG_CMR1_WRITTEN_A : CONSOLE_FLAG_CMR1_WRITTEN_B;
    if ((con->audio_flags & written_bit) != 0U) {
        uint8_t dbits = (uint8_t)(5U + (con->duscc_regs[ch_base | DUSCC_REG_TPR] & 0x03U));
        uint8_t mask = (uint8_t)((1U << dbits) - 1U);
        val &= mask;
    }

    (void)tx_ch_push(con, idx, val);

    if (con->serial_cb.on_tx_byte != NULL) {
        con->serial_cb.on_tx_byte(con->serial_cb.ctx, console_host_ch(con, idx), val);
    }

    /*
     * CMR2<7:6> (:channel-conn, channel-defs.lisp:311):
     *   0 = :normal, 1 = :auto-echo, 2 = :local loopback.
     * In local loopback mode, transmitted bytes loop straight back into RX FIFO.
     * Otherwise on IO0 Ch. A, feed the SLB host->console command responder.
     */
    uint8_t conn_mode = (uint8_t)((con->duscc_regs[ch_base | DUSCC_REG_CMR2] >> 6) & 3U);
    if (conn_mode == 2U) {
        (void)rx_ch_push(con, idx, val);
    } else if (idx == 0U && !console_is_io_board_ext(con)) {
        slb_handle_tx_byte(con, val);
    }

    duscc_update_irqs(con);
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
    memset(con->ch_b_rx_fifo, 0, sizeof(con->ch_b_rx_fifo));
    con->ch_b_rx_head = 0U;
    con->ch_b_rx_tail = 0U;
    memset(con->tx_fifo, 0, sizeof(con->tx_fifo));
    con->tx_head[0] = 0U;
    con->tx_tail[0] = 0U;
    con->tx_head[1] = 0U;
    con->tx_tail[1] = 0U;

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

    con->scc_irq_pending = false;
    con->dmac_irq_pending = false;
    con->audio_flags &= (uint8_t)~(CONSOLE_FLAG_SLB_PREV_CD | CONSOLE_FLAG_SLB_PREV_CTS |
                                   CONSOLE_FLAG_CMR1_WRITTEN_A | CONSOLE_FLAG_CMR1_WRITTEN_B);
    ConsoleSerialExt *ext = console_get_ext_state(con, false);
    if (ext != NULL) {
        ext->tx_disabled[0] = false;
        ext->tx_disabled[1] = false;
        ext->rx_disabled[0] = false;
        ext->rx_disabled[1] = false;
        ext->hdlc_loop_on[0] = false;
        ext->hdlc_loop_on[1] = false;
        ext->ct_accum_ns[0] = 0U;
        ext->ct_accum_ns[1] = 0U;
        ext->last_params_valid[0] = false;
        ext->last_params_valid[1] = false;
        ext->last_params_valid[2] = false;
    }
    duscc_hdlc_reset_tx(con, 0U);
    duscc_hdlc_reset_tx(con, 1U);
    duscc_hdlc_reset_rx(con, 0U);
    duscc_hdlc_reset_rx(con, 1U);
    slb_set_cmd_state(con, SLB_CMD_IDLE);
    sync_legacy_irq(con);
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
    (void)rx_ch_push(con, 0U, cmd_byte);

    switch (pkt_type) {
    case SLB_TYPE_ALL_KEYS_UP:
    case SLB_TYPE_STATUS:
    case SLB_TYPE_KEY_DOWN:
    case SLB_TYPE_KEY_UP:
    case SLB_TYPE_SERIAL_IN:
        (void)rx_ch_push(con, 0U, (uint8_t)(packet & 0x7FU));
        break;
    default:
        /* 1-byte commands: MOUSE-SWITCH, MOUSE-MOVE, SERIAL-WINDOW */
        break;
    }
}

static uint8_t duscc_read_reg(Xl1200Console *con, uint32_t reg) {
    uint32_t r = reg & DUSCC_REG_MASK;
    uint32_t local = r & DUSCC_LOCAL_MASK;
    uint8_t ch = ((r & DUSCC_CHAN_BIT) != 0U) ? 1U : 0U;
    uint32_t ch_base = (ch == 0U) ? 0U : DUSCC_CHAN_BIT;

    if (r == DUSCC_REG_IVRM) {
        return duscc_compute_ivrm(con);
    }
    if (local == DUSCC_REG_GSR) {
        return duscc_compute_gsr(con);
    }
    if (local == DUSCC_REG_IVR || local == DUSCC_REG_ICR) {
        return con->duscc_regs[local];
    }
    if (local == DUSCC_REG_TRSR) {
        return (uint8_t)(con->duscc_regs[ch_base | DUSCC_REG_TRSR] | DUSCC_TRSR_TX_EMPTY);
    }
    if (local == DUSCC_REG_ICTSR) {
        if (duscc_refresh_modem_status(con, ch)) {
            duscc_update_irqs(con);
        }
        return con->duscc_regs[ch_base | DUSCC_REG_ICTSR];
    }
    if (local >= DUSCC_REG_RXFIFO && local <= (DUSCC_REG_RXFIFO + 3U)) {
        uint8_t byte_val = 0U;
        if (rx_ch_pop(con, ch, &byte_val)) {
            con->duscc_regs[ch_base | DUSCC_REG_RXFIFO] = byte_val;
            duscc_update_irqs(con);
            return byte_val;
        }
        return con->duscc_regs[ch_base | DUSCC_REG_RXFIFO];
    }
    return con->duscc_regs[r];
}

static void duscc_write_reg(Xl1200Console *con, uint32_t reg, uint8_t val) {
    uint32_t r = reg & DUSCC_REG_MASK;
    uint32_t local = r & DUSCC_LOCAL_MASK;
    uint8_t ch = ((r & DUSCC_CHAN_BIT) != 0U) ? 1U : 0U;
    uint32_t ch_base = (ch == 0U) ? 0U : DUSCC_CHAN_BIT;

    if (r == DUSCC_REG_IVRM) {
        /* IVRM is read-only modified vector; ignore writes. */
        return;
    }
    if (local == DUSCC_REG_GSR || local == DUSCC_REG_IVR || local == DUSCC_REG_ICR) {
        con->duscc_regs[local] = val;
        con->duscc_regs[local | DUSCC_CHAN_BIT] = val;
        duscc_update_irqs(con);
        return;
    }
    if (local == DUSCC_REG_CCR) {
        con->duscc_regs[r] = val;
        switch (val) {
        case DUSCC_CMD_XMIT_RESET:
            duscc_hdlc_reset_tx(con, ch);
            {
                ConsoleSerialExt *ext = console_get_ext_state(con, false);
                if (ext != NULL) {
                    ext->tx_disabled[ch] = false;
                }
            }
            con->duscc_regs[ch_base | DUSCC_REG_TRSR] = DUSCC_TRSR_TX_EMPTY;
            break;
        case DUSCC_CMD_XMIT_ENABLE: {
            ConsoleSerialExt *ext = console_get_ext_state(con, false);
            if (ext != NULL) {
                ext->tx_disabled[ch] = false;
            }
            break;
        }
        case DUSCC_CMD_XMIT_DISABLE: {
            ConsoleSerialExt *ext = console_get_ext_state(con, true);
            if (ext != NULL) {
                ext->tx_disabled[ch] = true;
            }
            break;
        }
        case DUSCC_CMD_XMIT_SOM:
        case DUSCC_CMD_XMIT_SOM_PAD:
            duscc_hdlc_reset_tx(con, ch);
            if (duscc_is_frame_mode(con, ch)) {
                ConsoleSerialExt *ext = console_get_ext_state(con, true);
                if (ext != NULL) {
                    ext->hdlc_tx_som[ch] = true;
                }
            }
            con->duscc_regs[ch_base | DUSCC_REG_TRSR] |=
                (uint8_t)(DUSCC_TRSR_TX_EMPTY | DUSCC_TRSR_SEND_SOM_ACK);
            break;
        case DUSCC_CMD_XMIT_EOM:
            if (duscc_is_frame_mode(con, ch)) {
                duscc_hdlc_finish_tx_frame(con, ch);
                return;
            }
            break;
        case DUSCC_CMD_XMIT_ABORT:
            if (duscc_is_frame_mode(con, ch)) {
                uint8_t conn_mode = (uint8_t)((con->duscc_regs[ch_base | DUSCC_REG_CMR2] >> 6) & 3U);
                duscc_hdlc_reset_tx(con, ch);
                if (conn_mode == 2U) {
                    con->duscc_regs[ch_base | DUSCC_REG_RSR] |= DUSCC_RSR_ABORT_DETECT;
                } else {
                    const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
                    if (ext_cb != NULL && ext_cb->tx_abort != NULL) {
                        ext_cb->tx_abort(ext_cb->ctx, console_host_ch(con, ch));
                    }
                }
            } else {
                /* Async mode: 0x07 is :xmit-transmit-abort/break -> send line break */
                const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
                if (ext_cb != NULL && ext_cb->send_break != NULL) {
                    ext_cb->send_break(ext_cb->ctx, console_host_ch(con, ch));
                }
            }
            con->duscc_regs[ch_base | DUSCC_REG_TRSR] |=
                (uint8_t)(DUSCC_TRSR_TX_EMPTY | DUSCC_TRSR_SEND_SOM_ACK);
            break;
        case DUSCC_CMD_XMIT_GO_ON_LOOP: {
            ConsoleSerialExt *ext = console_get_ext_state(con, true);
            if (ext != NULL) {
                ext->hdlc_loop_on[ch] = true;
            }
            if (duscc_proto_mode(con, ch) == XL1200_SERIAL_PROTO_LOOP) {
                con->duscc_regs[ch_base | DUSCC_REG_TRSR] |= DUSCC_TRSR_LOOP_SENDING;
            }
            break;
        }
        case DUSCC_CMD_XMIT_GO_OFF_LOOP: {
            ConsoleSerialExt *ext = console_get_ext_state(con, false);
            if (ext != NULL) {
                ext->hdlc_loop_on[ch] = false;
            }
            con->duscc_regs[ch_base | DUSCC_REG_TRSR] &= (uint8_t)~DUSCC_TRSR_LOOP_SENDING;
            break;
        }
        case DUSCC_CMD_RECV_RESET:
            duscc_hdlc_reset_rx(con, ch);
            {
                ConsoleSerialExt *ext = console_get_ext_state(con, false);
                if (ext != NULL) {
                    ext->rx_disabled[ch] = false;
                }
            }
            con->duscc_regs[ch_base | DUSCC_REG_RSR] = 0U;
            con->duscc_regs[ch_base | DUSCC_REG_RXFIFO] = 0U;
            if (ch == 0U) {
                con->rx_head = 0U;
                con->rx_tail = 0U;
            } else {
                con->ch_b_rx_head = 0U;
                con->ch_b_rx_tail = 0U;
            }
            break;
        case DUSCC_CMD_RECV_ENABLE: {
            ConsoleSerialExt *ext = console_get_ext_state(con, false);
            if (ext != NULL) {
                ext->rx_disabled[ch] = false;
            }
            break;
        }
        case DUSCC_CMD_RECV_DISABLE: {
            ConsoleSerialExt *ext = console_get_ext_state(con, true);
            if (ext != NULL) {
                ext->rx_disabled[ch] = true;
            }
            break;
        }
        case DUSCC_CMD_CT_START:
            con->duscc_regs[ch_base | DUSCC_REG_ICTSR] |= DUSCC_ICTSR_CT_RUNNING;
            break;
        case DUSCC_CMD_CT_STOP:
            con->duscc_regs[ch_base | DUSCC_REG_ICTSR] &= (uint8_t)~DUSCC_ICTSR_CT_RUNNING;
            break;
        case DUSCC_CMD_CT_PRESET_FFFF:
            con->duscc_regs[ch_base | DUSCC_REG_CTH] = 0xFFU;
            con->duscc_regs[ch_base | DUSCC_REG_CTL] = 0xFFU;
            break;
        case DUSCC_CMD_CT_PRESET_REGS:
            con->duscc_regs[ch_base | DUSCC_REG_CTH] = con->duscc_regs[ch_base | DUSCC_REG_CTPRH];
            con->duscc_regs[ch_base | DUSCC_REG_CTL] = con->duscc_regs[ch_base | DUSCC_REG_CTPRL];
            break;
        default:
            /* TX/RX enable/disable and DPLL commands latched in CCR. */
            break;
        }
        duscc_update_irqs(con);
        return;
    }
    if (local >= DUSCC_REG_TXFIFO && local <= (DUSCC_REG_TXFIFO + 3U)) {
        duscc_tx_byte(con, ch, val);
        return;
    }
    if (local == DUSCC_REG_RSR) {
        /* Write-1-to-clear status bits. */
        con->duscc_regs[r] &= (uint8_t)~val;
        duscc_update_irqs(con);
        return;
    }
    if (local == DUSCC_REG_TRSR) {
        /* Write-1-to-clear status bits (transmitter-empty remains live when idle). */
        con->duscc_regs[r] = (uint8_t)((con->duscc_regs[r] & (uint8_t)~val) | DUSCC_TRSR_TX_EMPTY);
        duscc_update_irqs(con);
        return;
    }
    if (local == DUSCC_REG_ICTSR) {
        /* Write-1-to-clear latched event bits <6:4>. */
        con->duscc_regs[r] &= (uint8_t)~(val & DUSCC_ICTSR_EVENT_MASK);
        duscc_update_irqs(con);
        return;
    }

    con->duscc_regs[r] = val;
    if (local == DUSCC_REG_CMR1) {
        con->audio_flags |= (ch == 0U) ? CONSOLE_FLAG_CMR1_WRITTEN_A : CONSOLE_FLAG_CMR1_WRITTEN_B;
        console_notify_line_params(con, ch);
    } else if (local == DUSCC_REG_TPR || local == DUSCC_REG_TTR ||
               local == DUSCC_REG_RPR || local == DUSCC_REG_RTR) {
        console_notify_line_params(con, ch);
    } else if (local == DUSCC_REG_OMR) {
        console_notify_modem_ctrl(con, ch);
    } else if (local == DUSCC_REG_IER) {
        duscc_update_irqs(con);
    }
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
        if (!rx_ch_empty(con, 0U) && (con->dmac_mask & 0x01U) == 0U) {
            status |= 0x10U; /* Channel 0 DREQ pending (<4>) */
        }
        if (!rx_ch_empty(con, 1U) && (con->dmac_mask & 0x04U) == 0U) {
            status |= 0x40U; /* Channel 2 DREQ pending (<6>) */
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

static void dmac_step_channel_rx(Xl1200Console *con, uint8_t dmac_ch, uint8_t scc_ch,
                                 uint32_t bank_byte_base, IvoryWord *io_sram,
                                 uint32_t io_sram_words) {
    uint8_t mask_bit = (uint8_t)(1U << dmac_ch);
    if ((con->dmac_mask & mask_bit) != 0U || rx_ch_empty(con, scc_ch)) {
        return;
    }

    uint8_t mode = con->dmac_ch_mode[dmac_ch];
    bool auto_init = (mode & 0x10U) != 0U;
    bool addr_dec  = (mode & 0x20U) != 0U;

    uint8_t byte_val = 0U;
    while (rx_ch_pop(con, scc_ch, &byte_val)) {
        uint32_t byte_addr = bank_byte_base + (uint32_t)con->dmac_ch_addr[dmac_ch];
        uint32_t word_idx = byte_addr >> 2;
        if (word_idx < io_sram_words) {
            uint32_t shift = (byte_addr & 3U) * 8U;
            uint32_t ptr = io_sram[word_idx].q.pointer;
            ptr = (ptr & ~(UINT32_C(0xFF) << shift)) | ((uint32_t)byte_val << shift);
            io_sram[word_idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ptr);
        }

        uint16_t prev_cnt = con->dmac_ch_count[dmac_ch];
        if (prev_cnt == 0U) {
            /* Terminal count reached on RX channel. */
            con->dmac_status |= mask_bit;
            con->dmac_irq_pending = true;
            sync_legacy_irq(con);
            if (auto_init) {
                con->dmac_ch_addr[dmac_ch] = con->dmac_ch_base_addr[dmac_ch];
                con->dmac_ch_count[dmac_ch] = con->dmac_ch_base_count[dmac_ch];
            } else {
                con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                                 : (con->dmac_ch_addr[dmac_ch] + 1U));
                con->dmac_ch_count[dmac_ch] = 0xFFFFU;
                con->dmac_mask |= mask_bit;
                con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
                break;
            }
        } else {
            con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                             : (con->dmac_ch_addr[dmac_ch] + 1U));
            con->dmac_ch_count[dmac_ch] = (uint16_t)(prev_cnt - 1U);
        }
    }
    duscc_update_irqs(con);
}

static void dmac_step_channel_tx(Xl1200Console *con, uint8_t dmac_ch, uint8_t scc_ch,
                                 uint32_t bank_byte_base, const IvoryWord *io_sram,
                                 uint32_t io_sram_words) {
    uint8_t mask_bit = (uint8_t)(1U << dmac_ch);
    if ((con->dmac_mask & mask_bit) != 0U) {
        return;
    }

    uint8_t mode = con->dmac_ch_mode[dmac_ch];
    bool auto_init = (mode & 0x10U) != 0U;
    bool addr_dec  = (mode & 0x20U) != 0U;

    /* Bound a single service pass to prevent runaway loops in auto-init TX mode. */
    uint32_t max_bytes = (uint32_t)con->dmac_ch_count[dmac_ch] + 1U;
    if (max_bytes > 65536U) {
        max_bytes = 65536U;
    }

    for (uint32_t n = 0U; n < max_bytes; n++) {
        uint32_t byte_addr = bank_byte_base + (uint32_t)con->dmac_ch_addr[dmac_ch];
        uint32_t word_idx = byte_addr >> 2;
        uint8_t byte_val = 0U;
        if (word_idx < io_sram_words) {
            uint32_t shift = (byte_addr & 3U) * 8U;
            byte_val = (uint8_t)((io_sram[word_idx].q.pointer >> shift) & 0xFFU);
        }
        duscc_tx_byte(con, scc_ch, byte_val);

        uint16_t prev_cnt = con->dmac_ch_count[dmac_ch];
        if (prev_cnt == 0U) {
            con->dmac_status |= mask_bit;
            con->dmac_irq_pending = true;
            sync_legacy_irq(con);
            if (auto_init) {
                con->dmac_ch_addr[dmac_ch] = con->dmac_ch_base_addr[dmac_ch];
                con->dmac_ch_count[dmac_ch] = con->dmac_ch_base_count[dmac_ch];
            } else {
                con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                                 : (con->dmac_ch_addr[dmac_ch] + 1U));
                con->dmac_ch_count[dmac_ch] = 0xFFFFU;
                con->dmac_mask |= mask_bit;
                con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
            }
            uint32_t ch_base = ((scc_ch & 1U) == 0U) ? 0U : DUSCC_CHAN_BIT;
            if (duscc_is_frame_mode(con, scc_ch) &&
                (con->duscc_regs[ch_base | DUSCC_REG_TPR] & DUSCC_TPR_TEOM_ON_DONE) != 0U) {
                duscc_hdlc_finish_tx_frame(con, scc_ch);
            }
            break;
        }
        con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                         : (con->dmac_ch_addr[dmac_ch] + 1U));
        con->dmac_ch_count[dmac_ch] = (uint16_t)(prev_cnt - 1U);
    }
}

static void dmac_write_single_rx_byte(Xl1200Console *con, uint8_t dmac_ch,
                                      uint32_t bank_byte_base, IvoryWord *io_sram,
                                      uint32_t io_sram_words, uint8_t byte_val,
                                      bool *stopped_tc) {
    uint8_t mask_bit = (uint8_t)(1U << dmac_ch);
    uint8_t mode = con->dmac_ch_mode[dmac_ch];
    bool auto_init = (mode & 0x10U) != 0U;
    bool addr_dec  = (mode & 0x20U) != 0U;

    uint32_t byte_addr = bank_byte_base + (uint32_t)con->dmac_ch_addr[dmac_ch];
    uint32_t word_idx = byte_addr >> 2;
    if (word_idx < io_sram_words) {
        uint32_t shift = (byte_addr & 3U) * 8U;
        uint32_t ptr = io_sram[word_idx].q.pointer;
        ptr = (ptr & ~(UINT32_C(0xFF) << shift)) | ((uint32_t)byte_val << shift);
        io_sram[word_idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ptr);
    }

    uint16_t prev_cnt = con->dmac_ch_count[dmac_ch];
    if (prev_cnt == 0U) {
        con->dmac_status |= mask_bit;
        con->dmac_irq_pending = true;
        sync_legacy_irq(con);
        if (auto_init) {
            con->dmac_ch_addr[dmac_ch] = con->dmac_ch_base_addr[dmac_ch];
            con->dmac_ch_count[dmac_ch] = con->dmac_ch_base_count[dmac_ch];
        } else {
            con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                             : (con->dmac_ch_addr[dmac_ch] + 1U));
            con->dmac_ch_count[dmac_ch] = 0xFFFFU;
            con->dmac_mask |= mask_bit;
            con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = con->dmac_mask;
            *stopped_tc = true;
        }
    } else {
        con->dmac_ch_addr[dmac_ch] = (uint16_t)(addr_dec ? (con->dmac_ch_addr[dmac_ch] - 1U)
                                                         : (con->dmac_ch_addr[dmac_ch] + 1U));
        con->dmac_ch_count[dmac_ch] = (uint16_t)(prev_cnt - 1U);
    }
}

/*
 * DUSCC Synchronous BOP / HDLC RX delivery (serial/channels.lisp:631-667):
 *   - Wait until any previous EOM byte has been read and RSR<7> cleared.
 *   - Transfer bytes 0..len-2 via 8237 DMAC into I/O SRAM.
 *   - Hold the final byte buf[len-1] in RXFIFO, set RSR<7> (:eom-detect),
 *     and raise SCC IRQ so Genera's handler reads the last byte from RXFIFO.
 */
static void dmac_step_hdlc_rx(Xl1200Console *con, uint8_t dmac_ch, uint8_t scc_ch,
                              uint32_t bank_byte_base, IvoryWord *io_sram,
                              uint32_t io_sram_words) {
    uint8_t idx = scc_ch & 1U;
    uint32_t ch_base = (idx == 0U) ? 0U : DUSCC_CHAN_BIT;
    uint8_t mask_bit = (uint8_t)(1U << dmac_ch);
    if ((con->dmac_mask & mask_bit) != 0U) {
        return;
    }
    if ((con->duscc_regs[ch_base | DUSCC_REG_RSR] & DUSCC_RSR_EOM_DETECT) != 0U) {
        return;
    }

    ConsoleSerialExt *ext = console_get_ext_state(con, true);
    if (ext != NULL) {
        if (ext->rx_disabled[idx] || !rx_ch_empty(con, idx)) {
            return;
        }
        if (!ext->hdlc_rx_pending[idx]) {
            const Xl1200SerialExtCallbacks *ext_cb = console_get_ext_cb(con);
            if (ext_cb != NULL && ext_cb->rx_frame != NULL) {
                size_t flen = 0U;
                if (ext_cb->rx_frame(ext_cb->ctx, console_host_ch(con, idx),
                                     ext->hdlc_rx_buf[idx],
                                     DUSCC_HDLC_MAX_FRAME, &flen) &&
                    flen > 0U && flen <= DUSCC_HDLC_MAX_FRAME) {
                    ext->hdlc_rx_len[idx] = (uint16_t)flen;
                    ext->hdlc_rx_pending[idx] = true;
                }
            }
        }
        if (!ext->hdlc_rx_pending[idx] || ext->hdlc_rx_len[idx] == 0U) {
            return;
        }

        uint8_t cmr1 = con->duscc_regs[ch_base | DUSCC_REG_CMR1];
        uint8_t cmr2 = con->duscc_regs[ch_base | DUSCC_REG_CMR2];
        uint8_t rpr  = con->duscc_regs[ch_base | DUSCC_REG_RPR];
        uint8_t s1r  = con->duscc_regs[ch_base | DUSCC_REG_S1R];
        uint8_t s2r  = con->duscc_regs[ch_base | DUSCC_REG_S2R];
        uint8_t proto_raw = cmr1 & 0x07U;
        uint16_t start_off = 0U;
        uint16_t flen = ext->hdlc_rx_len[idx];

        /* BOP Secondary address filter (CMR1<2:0> == 1, unless RPR<3> all-party is set) */
        if (proto_raw == 1U && (rpr & DUSCC_RPR_ALL_PARTY) == 0U) {
            uint8_t addr = ext->hdlc_rx_buf[idx][0];
            bool match = (addr == 0xFFU) || (addr == s1r) || (s2r != 0U && addr == s2r);
            if (!match) {
                ext->hdlc_rx_pending[idx] = false;
                ext->hdlc_rx_len[idx] = 0U;
                return;
            }
        }

        /* COP SYN stripping (RPR<7>) & SYN-detect status */
        if (duscc_proto_mode(con, idx) == XL1200_SERIAL_PROTO_COP) {
            con->duscc_regs[ch_base | DUSCC_REG_RSR] |= DUSCC_RSR_SYN_FLAG_DETECT;
            if ((rpr & DUSCC_RPR_SYN_STRIP) != 0U) {
                while (start_off + 1U < flen) {
                    uint8_t b = ext->hdlc_rx_buf[idx][start_off];
                    if (b == s1r || (proto_raw != 6U && b == s2r)) {
                        start_off++;
                    } else {
                        break;
                    }
                }
            }
        }

        /* Optional FCS-to-FIFO append (RPR<6>) when CRC-16/CRC-CCITT is selected in CMR2<2:0> */
        uint8_t fcs_sel = cmr2 & 0x07U;
        if ((rpr & DUSCC_RPR_FCS_TO_FIFO) != 0U && fcs_sel >= 4U &&
            (uint32_t)flen + 2U <= DUSCC_HDLC_MAX_FRAME) {
            uint16_t fcs = duscc_compute_fcs(fcs_sel, &ext->hdlc_rx_buf[idx][start_off],
                                             (size_t)(flen - start_off));
            ext->hdlc_rx_buf[idx][flen++] = (uint8_t)(fcs & 0xFFU);
            ext->hdlc_rx_buf[idx][flen++] = (uint8_t)((fcs >> 8) & 0xFFU);
        }

        bool stopped_tc = false;
        for (uint16_t i = start_off; i + 1U < flen && !stopped_tc; i++) {
            dmac_write_single_rx_byte(con, dmac_ch, bank_byte_base, io_sram, io_sram_words,
                                      ext->hdlc_rx_buf[idx][i], &stopped_tc);
        }
        uint8_t last_byte = ext->hdlc_rx_buf[idx][flen - 1U];
        (void)rx_ch_push(con, idx, last_byte);
        con->duscc_regs[ch_base | DUSCC_REG_RXFIFO] = last_byte;
        con->duscc_regs[ch_base | DUSCC_REG_RSR] |= DUSCC_RSR_EOM_DETECT;
        ext->hdlc_rx_pending[idx] = false;
        ext->hdlc_rx_len[idx] = 0U;
        duscc_update_irqs(con);
    } else {
        /* Standalone Xl1200Console loopback fallback: DMA 0..count-2, hold last byte in RXFIFO. */
        uint16_t avail = rx_ch_count(con, idx);
        if (avail == 0U) {
            return;
        }
        bool stopped_tc = false;
        for (uint16_t i = 0U; i + 1U < avail && !stopped_tc; i++) {
            uint8_t b = 0U;
            if (!rx_ch_pop(con, idx, &b)) {
                break;
            }
            dmac_write_single_rx_byte(con, dmac_ch, bank_byte_base, io_sram, io_sram_words,
                                      b, &stopped_tc);
        }
        uint16_t tail = (idx == 0U) ? con->rx_tail : con->ch_b_rx_tail;
        uint8_t last_byte = (idx == 0U) ? con->rx_fifo[tail] : con->ch_b_rx_fifo[tail];
        con->duscc_regs[ch_base | DUSCC_REG_RXFIFO] = last_byte;
        con->duscc_regs[ch_base | DUSCC_REG_RSR] |= DUSCC_RSR_EOM_DETECT;
        duscc_update_irqs(con);
    }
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
    con->overscan_trim = true;
    con->view_x = XL1200_OVERSCAN_TRIM_X;
    con->view_y = XL1200_OVERSCAN_TRIM_Y;
    con->view_w = XL1200_OVERSCAN_TRIM_W;
    con->view_h = XL1200_OVERSCAN_TRIM_H;
    con->slb_brightness = 70U;
    con->slb_volume = XL1200_SLB_VOLUME_DEFAULT;
    con->slb_switchpack = SLB_SWITCHPACK_DEFAULT;
    con->console_typematic = false;
    console_hw_reset(con);
}

void console_hw_reset(Xl1200Console *con) {
    if (!con) {
        return;
    }
    bool was_zero_init = (con->width == 0U && con->height == 0U);
    con->width = XL1200_CONSOLE_WIDTH;
    con->height = XL1200_CONSOLE_HEIGHT;
    if (con->words_per_line == 0U) {
        con->words_per_line = XL1200_VRAM_STRIDE_WORDS;
    }
    if (was_zero_init && con->slb_switchpack == 0U) {
        con->slb_switchpack = SLB_SWITCHPACK_DEFAULT;
        con->slb_brightness = 70U;
        con->slb_volume = XL1200_SLB_VOLUME_DEFAULT;
    }
    if (con->view_w == 0U || con->view_h == 0U) {
        if (con->overscan_trim) {
            con->view_x = XL1200_OVERSCAN_TRIM_X;
            con->view_y = XL1200_OVERSCAN_TRIM_Y;
            con->view_w = XL1200_OVERSCAN_TRIM_W;
            con->view_h = XL1200_OVERSCAN_TRIM_H;
        } else {
            con->view_x = 0U;
            con->view_y = 0U;
            con->view_w = con->width;
            con->view_h = con->height;
        }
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

    con->serial_tx_count[0] = 0U;
    con->serial_tx_count[1] = 0U;
    con->serial_rx_count[0] = 0U;
    con->serial_rx_count[1] = 0U;

    con->mouse_dx = 0;
    con->mouse_dy = 0;
    con->mouse_buttons = 0U;

    con->speaker_bit = false;
    con->audio_flags &= (uint8_t)~XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI;
    con->reset_requested = false;
    con->nmi_requested = false;
    con->cpu_halted = false;
    con->cpu_paused = false;
    con->last_scsi_activity = 0U;
    con->scsi_led_hold = 0U;
    con->kbd_mod_mask = 0U;
    con->kbd_nmi_pending = false;
    con->slb_cmd_state = 0U;
    con->last_eth_tx = 0U;
    con->last_eth_rx = 0U;
    con->last_eth_cd = 0U;
    con->eth_tx_hold = 0U;
    con->eth_rx_hold = 0U;
    con->eth_cd_hold = 0U;

    /* Notify host audio callback on reset so any active tone is silenced cleanly. */
    if ((con->audio_flags & XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB) != 0U) {
        console_notify_audio_change(con);
    }
}

uint32_t console_hw_read(Xl1200Console *con, uint32_t pma) {
    if (!con) {
        return 0U;
    }

    if (pma == MERLIN_SERIAL_CTRL_PMA) {
        /*
         * Bits <9> DSR and <8> RI are read-only active-low RS-232 bulkhead (Ch. B)
         * modem status inputs (channel-defs.lisp:231-232, merlin-interface.lisp:240-248):
         *   0 = asserted (true), 1 = deasserted (false).
         */
        uint32_t ro_bits = SERIAL_CTRL_RO_MASK;
        if (con->serial_cb.modem_status != NULL) {
            uint8_t mstat = con->serial_cb.modem_status(con->serial_cb.ctx,
                                                        console_host_ch(con, 1U));
            if ((mstat & 0x02U) != 0U) {
                ro_bits &= ~UINT32_C(0x0200); /* <9> DSR asserted (active-low) */
            }
            if ((mstat & 0x01U) != 0U) {
                ro_bits &= ~UINT32_C(0x0100); /* <8> RI asserted (active-low) */
            }
        }
        return (con->serial_ctrl & SERIAL_CTRL_RW_MASK) | ro_bits;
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
        uint32_t ret = con->video_ctrl & VIDEO_CTRL_MASK;
        uint32_t vpos = con->video_vpos & 0x3FFU;
        if (vpos == 0U || (con->height != 0U && vpos >= con->height)) {
            ret |= VIDEO_CTRL_VRETRACE;
            con->video_vpos = 1U;
        } else {
            con->video_vpos = 0U;
        }
        return ret;
    }

    if (pma == MERLIN_VIDEO_SCN2674_DATA_PMA) {
        uint8_t idx = (uint8_t)(con->video_8158_idx & 0x0FU);
        uint8_t val = con->video_8158_regs[idx];
        con->video_8158_idx = (uint8_t)((idx + 1U) & 0x0FU);
        return (uint32_t)val;
    }

    if (pma == MERLIN_VIDEO_SCN2674_CTRL_PMA) {
        return (uint32_t)con->video_8158_ctrl;
    }

    return 0U;
}

void console_hw_write(Xl1200Console *con, uint32_t pma, uint32_t value) {
    if (!con) {
        return;
    }

    if (pma == MERLIN_SERIAL_CTRL_PMA) {
        uint32_t prev_ctrl = con->serial_ctrl;
        uint32_t next_ctrl = (con->serial_ctrl & SERIAL_CTRL_RO_MASK) |
                             (value & SERIAL_CTRL_RW_MASK);
        con->serial_ctrl = next_ctrl;
        if ((next_ctrl & SERIAL_CTRL_RESET_L) == 0U) {
            console_reset_serial_chips(con);
        }
        if ((next_ctrl & SERIAL_CTRL_DMAC_IRQ_CLR) == 0U) {
            con->dmac_irq_pending = false;
            sync_legacy_irq(con);
        }
        if (((prev_ctrl ^ next_ctrl) & SERIAL_CTRL_DTR_L) != 0U) {
            console_notify_modem_ctrl(con, 1U);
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
        uint32_t prev_ctrl = con->video_ctrl;
        uint32_t next_ctrl = value & VIDEO_CTRL_MASK;
        if (((prev_ctrl ^ next_ctrl) & VIDEO_CTRL_RENDER_MASK) != 0U) {
            con->vram_dirty = true;
        }
        con->video_ctrl = next_ctrl;
        con->speaker_bit = ((next_ctrl & VIDEO_CTRL_AUDIO_ENABLE) != 0U);
        if (((prev_ctrl ^ next_ctrl) & (VIDEO_CTRL_AUDIO_ENABLE | VIDEO_CTRL_AUDIO_FREQ)) != 0U) {
            console_notify_audio_change(con);
        }
        return;
    }

    if (pma == MERLIN_VIDEO_SCN2674_DATA_PMA) {
        uint8_t idx = (uint8_t)(con->video_8158_idx & 0x0FU);
        con->video_8158_regs[idx] = (uint8_t)(value & 0xFFU);
        con->video_8158_idx = (uint8_t)((idx + 1U) & 0x0FU);
        if (idx == 0U || idx == 4U || idx == 5U) {
            scn2674_update_raster(con);
        }
        return;
    }

    if (pma == MERLIN_VIDEO_SCN2674_CTRL_PMA) {
        uint8_t cmd = (uint8_t)(value & 0xFFU);
        con->video_8158_ctrl = cmd;
        if ((cmd & 0xF0U) == 0x10U) {
            /* SCN2674 Load Initialization Register Pointer (0x10 | n) */
            con->video_8158_idx = (uint8_t)(cmd & 0x0FU);
        } else if (cmd == 0x00U) {
            /* SCN2674 Master Reset (written twice by IFEP/PROM) */
            con->video_8158_idx = 0U;
        } else if (cmd == 0x29U) {
            /* SCN2674 Display On: apply programmed IR0..IR7 raster geometry */
            scn2674_update_raster(con);
            con->video_8158_idx = 0U;
        } else {
            con->video_8158_idx = 0U;
        }
        return;
    }
}

void console_hw_push_key(Xl1200Console *con, uint16_t key_packet) {
    if (!con) {
        return;
    }
    kbd_queue_push(con, key_packet);
    slb_enqueue_wire_bytes(con, key_packet);

    /*
     * Track held SLB Control/Hyper/Meta modifiers and latch hardware NMI
     * when c-h-Function or c-m-h-Function is pressed (unless disabled via
     * active-low %%merlin-serial-ctl-nmi-disable bit <2>).
     */
    uint16_t pkt_type = (uint16_t)((key_packet >> 12) & 0x07U);
    uint8_t key_num = (uint8_t)(key_packet & 0x7FU);
    if (pkt_type == SLB_TYPE_ALL_KEYS_UP) {
        con->kbd_mod_mask = 0U;
        slb_set_held_keys(con, 0U);
    } else if (pkt_type == SLB_TYPE_KEY_DOWN || pkt_type == SLB_TYPE_KEY_UP) {
        uint8_t mod_bit = 0U;
        switch (key_num) {
        case SLB_KEY_LEFT_CONTROL:  mod_bit = SLB_MOD_LCTRL;  break;
        case SLB_KEY_RIGHT_CONTROL: mod_bit = SLB_MOD_RCTRL;  break;
        case SLB_KEY_LEFT_HYPER:    mod_bit = SLB_MOD_LHYPER; break;
        case SLB_KEY_RIGHT_HYPER:   mod_bit = SLB_MOD_RHYPER; break;
        case SLB_KEY_LEFT_META:     mod_bit = SLB_MOD_LMETA;  break;
        case SLB_KEY_RIGHT_META:    mod_bit = SLB_MOD_RMETA;  break;
        default: break;
        }
        if (pkt_type == SLB_TYPE_KEY_DOWN) {
            con->kbd_mod_mask |= mod_bit;
            uint8_t held = slb_get_held_keys(con);
            if (held < 15U) {
                slb_set_held_keys(con, (uint8_t)(held + 1U));
            }
            if (key_num == SLB_KEY_FUNCTION &&
                (con->kbd_mod_mask & SLB_MOD_CTRL_MASK) != 0U &&
                (con->kbd_mod_mask & SLB_MOD_HYPER_MASK) != 0U &&
                (con->serial_ctrl & SERIAL_CTRL_NMI_DISABLE_L) != 0U) {
                con->kbd_nmi_pending = true;
            }
        } else {
            con->kbd_mod_mask &= (uint8_t)~mod_bit;
            uint8_t held = slb_get_held_keys(con);
            if (held > 0U) {
                held--;
                slb_set_held_keys(con, held);
                if (held == 0U) {
                    /* Authentic SLB keyboards emit ALL-KEYS-UP (0xA0 0x00) when idle. */
                    con->kbd_mod_mask = 0U;
                    kbd_queue_push(con, SLB_PKT_ALL_KEYS_UP);
                    slb_enqueue_wire_bytes(con, SLB_PKT_ALL_KEYS_UP);
                }
            }
        }
    }

    con->dmac_irq_pending = true;
    duscc_update_irqs(con);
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
        con->dmac_irq_pending = true;
        duscc_update_irqs(con);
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

void console_hw_set_serial_callbacks(Xl1200Console *con, const Xl1200SerialCallbacks *cb) {
    if (!con) {
        return;
    }
    if (cb) {
        con->serial_cb = *cb;
    } else {
        memset(&con->serial_cb, 0, sizeof(con->serial_cb));
    }
}

bool console_hw_push_serial_rx(Xl1200Console *con, uint8_t channel, uint8_t byte_val) {
    if (!con || channel > 1U) {
        return false;
    }
    if (!rx_ch_push(con, channel, byte_val)) {
        return false;
    }
    duscc_update_irqs(con);
    return true;
}

bool console_hw_pop_serial_tx(Xl1200Console *con, uint8_t channel, uint8_t *out_byte) {
    if (!con || !out_byte || channel > 1U) {
        return false;
    }
    return fifo_pop_u8(con->tx_fifo[channel], XL1200_RX_FIFO_CAP,
                       con->tx_head[channel], &con->tx_tail[channel], out_byte);
}

void console_hw_service_dma(Xl1200Console *con, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (!con || !io_sram || io_sram_words == 0U) {
        return;
    }

    bool irq_dirty = false;

    bool is_io_ext = console_is_io_board_ext(con);
    const ConsoleSerialExt *ext_c = console_get_ext_state_const(con);

    /* Poll host serial RX callbacks into channel A (0) and channel B (1) FIFOs (async mode),
     * plus Console SLB multiplexed serial port (channel 2 -> 2-byte SERIAL-IN on IO0 Ch. A RX). */
    if (con->serial_cb.poll_rx_byte != NULL) {
        for (uint8_t ch = 0U; ch < 2U; ch++) {
            if (duscc_is_frame_mode(con, ch)) {
                continue;
            }
            if (ext_c != NULL && ext_c->rx_disabled[ch]) {
                continue;
            }
            uint32_t ch_base = (ch == 0U) ? 0U : DUSCC_CHAN_BIT;
            uint8_t hch = console_host_ch(con, ch);
            if ((con->duscc_regs[ch_base | DUSCC_REG_RPR] & DUSCC_RPR_DCD_ENABLE_RX) != 0U &&
                con->serial_cb.modem_status != NULL) {
                uint8_t mstat = con->serial_cb.modem_status(con->serial_cb.ctx, hch);
                if ((mstat & 0x08U) == 0U) {
                    continue;
                }
            }
            bool auto_echo = (((con->duscc_regs[ch_base | DUSCC_REG_CMR2] >> 6) & 3U) == 1U);
            uint8_t b = 0U;
            uint32_t polled = 0U;
            while (polled < (XL1200_RX_FIFO_CAP - 1U) &&
                   con->serial_cb.poll_rx_byte(con->serial_cb.ctx, hch, &b)) {
                if (!rx_ch_push(con, ch, b)) {
                    con->duscc_regs[ch_base | DUSCC_REG_RSR] |= DUSCC_RSR_OVERRUN;
                    break;
                }
                if (auto_echo && con->serial_cb.on_tx_byte != NULL) {
                    con->serial_cb.on_tx_byte(con->serial_cb.ctx, hch, b);
                }
                polled++;
            }
            if (polled > 0U) {
                irq_dirty = true;
            }
        }

        /* Console SLB Serial (channel 2) -> 2-byte SERIAL-IN [0xF0|(b>>7), b&0x7F] on IO0 Ch. A RX */
        if (!is_io_ext && !duscc_is_frame_mode(con, 0U)) {
            uint8_t b = 0U;
            uint32_t polled = 0U;
            while (polled < 64U && rx_ch_free(con, 0U) >= 2U &&
                   con->serial_cb.poll_rx_byte(con->serial_cb.ctx, 2U, &b)) {
                (void)rx_ch_push(con, 0U, (uint8_t)(0xF0U | ((b >> 7) & 1U)));
                (void)rx_ch_push(con, 0U, (uint8_t)(b & 0x7FU));
                polled++;
            }
            if (polled > 0U) {
                irq_dirty = true;
            }
        }
    }

    /* Poll live CTS/DCD modem status for Ch. A/B (latching W1C delta bits) and Console Serial ch.2. */
    if (con->serial_cb.modem_status != NULL) {
        if (duscc_refresh_modem_status(con, 0U)) {
            irq_dirty = true;
        }
        if (duscc_refresh_modem_status(con, 1U)) {
            irq_dirty = true;
        }
        if (!is_io_ext && !duscc_is_frame_mode(con, 0U) && rx_ch_free(con, 0U) >= 2U) {
            uint8_t m2 = con->serial_cb.modem_status(con->serial_cb.ctx, 2U);
            uint8_t next_flags = (uint8_t)(((m2 & 0x08U) != 0U ? CONSOLE_FLAG_SLB_PREV_CD : 0U) |
                                           ((m2 & 0x04U) != 0U ? CONSOLE_FLAG_SLB_PREV_CTS : 0U));
            uint8_t prev_flags = (uint8_t)(con->audio_flags &
                                           (CONSOLE_FLAG_SLB_PREV_CD | CONSOLE_FLAG_SLB_PREV_CTS));
            if (next_flags != prev_flags) {
                con->audio_flags = (uint8_t)((con->audio_flags &
                                              (uint8_t)~(CONSOLE_FLAG_SLB_PREV_CD | CONSOLE_FLAG_SLB_PREV_CTS)) |
                                             next_flags);
                uint8_t payload = (uint8_t)(((m2 & 0x08U) != 0U ? 0x08U : 0U) |
                                            ((m2 & 0x04U) != 0U ? 0x20U : 0U));
                (void)rx_ch_push(con, 0U, 0xB8U);
                (void)rx_ch_push(con, 0U, payload);
                irq_dirty = true;
            }
        }
    }

    if (irq_dirty) {
        duscc_update_irqs(con);
    }

    /* Check Intel 8237 controller enable (command bit <2> == 0) and active channels. */
    uint8_t mask = con->dmac_mask & 0x0FU;
    if ((con->dmac_regs[DMAC_REG_COMMAND_STATUS] & 0x04U) != 0U || mask == 0x0FU) {
        return;
    }

    /*
     * Merlin I/O Board 8237 maps its 16-bit byte address plus bit 16 from
     * %merlin-serial-control-register bit <5> (0x20U -> +0x10000 byte offset =
     * word 0x4000 in io_sram). Standard little-endian byte lanes:
     *   shift = (byte_addr & 3U) * 8U (serial/channels.lisp:426-430).
     *
     * Channel map (serial/channels.lisp:78-88):
     *   Ch. 0 = Console (Ch. A) RX   Ch. 1 = Console (Ch. A) TX
     *   Ch. 2 = Bulkhead (Ch. B) RX  Ch. 3 = Bulkhead (Ch. B) TX
     *
     * Fast-exit when no TX channel is unmasked and no unmasked RX channel has pending data.
     * Service TX channels (1, 3) before RX channels (0, 2) so local-loopback and SLB
     * TX->RX transfers complete cleanly in a single DMA tick.
     */
    bool bop_a = duscc_is_frame_mode(con, 0U);
    bool bop_b = duscc_is_frame_mode(con, 1U);
    bool tx_a = (mask & 0x02U) == 0U;
    bool tx_b = (mask & 0x08U) == 0U;
    bool rx_a = ((mask & 0x01U) == 0U) && (bop_a || con->rx_head != con->rx_tail);
    bool rx_b = ((mask & 0x04U) == 0U) && (bop_b || con->ch_b_rx_head != con->ch_b_rx_tail);
    if (!tx_a && !tx_b && !rx_a && !rx_b) {
        return;
    }

    uint32_t bank_byte_base = ((con->serial_ctrl & SERIAL_CTRL_DMAC_BANK_L) != 0U)
                                  ? UINT32_C(0x10000)
                                  : UINT32_C(0x00000);

    if (tx_a) {
        dmac_step_channel_tx(con, 1U, 0U, bank_byte_base, io_sram, io_sram_words);
    }
    if (tx_b) {
        dmac_step_channel_tx(con, 3U, 1U, bank_byte_base, io_sram, io_sram_words);
    }
    if (tx_a || tx_b) {
        rx_a = ((mask & 0x01U) == 0U) && (bop_a || con->rx_head != con->rx_tail);
        rx_b = ((mask & 0x04U) == 0U) && (bop_b || con->ch_b_rx_head != con->ch_b_rx_tail);
    }
    if (rx_a) {
        if (bop_a) {
            dmac_step_hdlc_rx(con, 0U, 0U, bank_byte_base, io_sram, io_sram_words);
        } else {
            dmac_step_channel_rx(con, 0U, 0U, bank_byte_base, io_sram, io_sram_words);
        }
    }
    if (rx_b) {
        if (bop_b) {
            dmac_step_hdlc_rx(con, 2U, 1U, bank_byte_base, io_sram, io_sram_words);
        } else {
            dmac_step_channel_rx(con, 2U, 1U, bank_byte_base, io_sram, io_sram_words);
        }
    }
}

void console_hw_tick(Xl1200Console *con, uint64_t delta_us) {
    static const uint32_t k_prescalers[4] = { 1U, 16U, 32U, 64U };
    if (!con || delta_us == 0U) {
        return;
    }

    bool irq_dirty = false;
    for (uint8_t ch = 0U; ch < 2U; ch++) {
        uint32_t ch_base = (ch == 0U) ? 0U : DUSCC_CHAN_BIT;
        uint8_t ictsr = con->duscc_regs[ch_base | DUSCC_REG_ICTSR];
        if ((ictsr & DUSCC_ICTSR_CT_RUNNING) == 0U) {
            continue;
        }
        uint8_t ctcr = con->duscc_regs[ch_base | DUSCC_REG_CTCR];
        uint32_t prescale = k_prescalers[(ctcr >> 3) & 0x03U];
        uint8_t clk_src = ctcr & 0x07U;
        uint64_t clk_hz = UINT64_C(921600); /* 3.6864 MHz X1/CLK / 4 */
        if (clk_src == 4U || clk_src == 5U) {
            Xl1200SerialLineParams lp;
            duscc_decode_line_params(con, ch, &lp);
            if (lp.baud > 0U) {
                clk_hz = (uint64_t)lp.baud * 16U;
            }
        }
        uint64_t eff_hz = clk_hz / prescale;
        if (eff_hz == 0U) {
            eff_hz = 1U;
        }

        ConsoleSerialExt *ext = console_get_ext_state(con, true);
        uint64_t accum = (ext != NULL) ? ext->ct_accum_ns[ch] : 0U;
        /* Convert delta_us into scaled ticks: (delta_us * eff_hz) / 1,000,000 */
        uint64_t numer = accum + delta_us * eff_hz;
        uint64_t ticks = numer / UINT64_C(1000000);
        if (ext != NULL) {
            ext->ct_accum_ns[ch] = numer % UINT64_C(1000000);
        }
        if (ticks == 0U) {
            continue;
        }

        uint32_t cur = ((uint32_t)con->duscc_regs[ch_base | DUSCC_REG_CTH] << 8) |
                       (uint32_t)con->duscc_regs[ch_base | DUSCC_REG_CTL];
        uint32_t preset = ((uint32_t)con->duscc_regs[ch_base | DUSCC_REG_CTPRH] << 8) |
                          (uint32_t)con->duscc_regs[ch_base | DUSCC_REG_CTPRL];
        if (ticks > cur) {
            con->duscc_regs[ch_base | DUSCC_REG_ICTSR] |= DUSCC_ICTSR_CT_ZERO;
            irq_dirty = true;
            uint64_t rem = ticks - (uint64_t)cur - 1U;
            if ((ctcr & 0x40U) == 0U) {
                /* :preset reload mode */
                uint32_t period = preset + 1U;
                cur = preset - (uint32_t)(rem % (uint64_t)period);
            } else {
                /* :continue wrap-around mode */
                cur = (uint32_t)((UINT64_C(0xFFFF) - (rem & UINT64_C(0xFFFF))) & UINT64_C(0xFFFF));
            }
        } else {
            cur -= (uint32_t)ticks;
        }
        con->duscc_regs[ch_base | DUSCC_REG_CTH] = (uint8_t)((cur >> 8) & 0xFFU);
        con->duscc_regs[ch_base | DUSCC_REG_CTL] = (uint8_t)(cur & 0xFFU);
    }

    if (irq_dirty) {
        duscc_update_irqs(con);
    }
}

bool console_hw_get_line_params(const Xl1200Console *con, uint8_t channel,
                                Xl1200SerialLineParams *out) {
    if (!con || !out || channel > 2U) {
        return false;
    }
    if (channel == 2U) {
        slb_decode_line_params(console_get_ext_state_const(con), out);
        return true;
    }
    duscc_decode_line_params(con, channel, out);
    return true;
}

static void sext_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void sext_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint16_t sext_get_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t sext_get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t console_ext_serialize(const ConsoleSerialExt *ext, uint8_t *buf, size_t cap) {
    if (!ext) {
        return 0U;
    }
    uint16_t tx0 = (ext->hdlc_tx_len[0] <= DUSCC_HDLC_MAX_FRAME) ? ext->hdlc_tx_len[0] : 0U;
    uint16_t tx1 = (ext->hdlc_tx_len[1] <= DUSCC_HDLC_MAX_FRAME) ? ext->hdlc_tx_len[1] : 0U;
    uint16_t rx0 = (ext->hdlc_rx_pending[0] && ext->hdlc_rx_len[0] <= DUSCC_HDLC_MAX_FRAME) ? ext->hdlc_rx_len[0] : 0U;
    uint16_t rx1 = (ext->hdlc_rx_pending[1] && ext->hdlc_rx_len[1] <= DUSCC_HDLC_MAX_FRAME) ? ext->hdlc_rx_len[1] : 0U;
    size_t needed = 8U + 12U + 8U + (size_t)tx0 + (size_t)tx1 + (size_t)rx0 + (size_t)rx1;
    if (!buf) {
        return needed;
    }
    if (cap < needed) {
        return 0U;
    }
    size_t pos = 0U;
    sext_put_u32(buf + pos, DUSCC_SEXT_SNAP_MAGIC); pos += 4U;
    sext_put_u32(buf + pos, DUSCC_SEXT_SNAP_VERSION); pos += 4U;
    memcpy(buf + pos, ext->slb_serial_params, 4U); pos += 4U;
    buf[pos++] = ext->slb_modem_ctrl;
    uint8_t flags = 0U;
    if (ext->hdlc_tx_som[0])  flags |= 0x01U;
    if (ext->hdlc_tx_som[1])  flags |= 0x02U;
    if (ext->hdlc_rx_pending[0]) flags |= 0x04U;
    if (ext->hdlc_rx_pending[1]) flags |= 0x08U;
    if (ext->tx_disabled[0])  flags |= 0x10U;
    if (ext->tx_disabled[1])  flags |= 0x20U;
    if (ext->rx_disabled[0])  flags |= 0x40U;
    if (ext->rx_disabled[1])  flags |= 0x80U;
    buf[pos++] = flags;
    buf[pos++] = (uint8_t)((ext->hdlc_loop_on[0] ? 1U : 0U) | (ext->hdlc_loop_on[1] ? 2U : 0U));
    buf[pos++] = 0U;
    sext_put_u32(buf + pos, (uint32_t)ext->ct_accum_ns[0]); pos += 4U;
    sext_put_u16(buf + pos, tx0); pos += 2U;
    sext_put_u16(buf + pos, tx1); pos += 2U;
    sext_put_u16(buf + pos, rx0); pos += 2U;
    sext_put_u16(buf + pos, rx1); pos += 2U;
    if (tx0 > 0U) { memcpy(buf + pos, ext->hdlc_tx_buf[0], tx0); pos += tx0; }
    if (tx1 > 0U) { memcpy(buf + pos, ext->hdlc_tx_buf[1], tx1); pos += tx1; }
    if (rx0 > 0U) { memcpy(buf + pos, ext->hdlc_rx_buf[0], rx0); pos += rx0; }
    if (rx1 > 0U) { memcpy(buf + pos, ext->hdlc_rx_buf[1], rx1); pos += rx1; }
    return pos;
}

static IvoryStatus console_ext_deserialize(ConsoleSerialExt *ext, const uint8_t *buf, size_t len) {
    if (!ext || !buf || len < 28U) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (sext_get_u32(buf) != DUSCC_SEXT_SNAP_MAGIC ||
        sext_get_u32(buf + 4U) != DUSCC_SEXT_SNAP_VERSION) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint16_t tx0 = sext_get_u16(buf + 20U);
    uint16_t tx1 = sext_get_u16(buf + 22U);
    uint16_t rx0 = sext_get_u16(buf + 24U);
    uint16_t rx1 = sext_get_u16(buf + 26U);
    if (tx0 > DUSCC_HDLC_MAX_FRAME || tx1 > DUSCC_HDLC_MAX_FRAME ||
        rx0 > DUSCC_HDLC_MAX_FRAME || rx1 > DUSCC_HDLC_MAX_FRAME) {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t needed = 28U + (size_t)tx0 + (size_t)tx1 + (size_t)rx0 + (size_t)rx1;
    if (len < needed) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(ext, 0, sizeof(*ext));
    memcpy(ext->slb_serial_params, buf + 8U, 4U);
    ext->slb_modem_ctrl = buf[12U];
    uint8_t flags = buf[13U];
    ext->hdlc_tx_som[0]     = (flags & 0x01U) != 0U;
    ext->hdlc_tx_som[1]     = (flags & 0x02U) != 0U;
    ext->hdlc_rx_pending[0] = (flags & 0x04U) != 0U && rx0 > 0U;
    ext->hdlc_rx_pending[1] = (flags & 0x08U) != 0U && rx1 > 0U;
    ext->tx_disabled[0]     = (flags & 0x10U) != 0U;
    ext->tx_disabled[1]     = (flags & 0x20U) != 0U;
    ext->rx_disabled[0]     = (flags & 0x40U) != 0U;
    ext->rx_disabled[1]     = (flags & 0x80U) != 0U;
    ext->hdlc_loop_on[0]    = (buf[14U] & 0x01U) != 0U;
    ext->hdlc_loop_on[1]    = (buf[14U] & 0x02U) != 0U;
    ext->ct_accum_ns[0]     = (uint64_t)sext_get_u32(buf + 16U);
    ext->hdlc_tx_len[0]     = tx0;
    ext->hdlc_tx_len[1]     = tx1;
    ext->hdlc_rx_len[0]     = rx0;
    ext->hdlc_rx_len[1]     = rx1;
    size_t pos = 28U;
    if (tx0 > 0U) { memcpy(ext->hdlc_tx_buf[0], buf + pos, tx0); pos += tx0; }
    if (tx1 > 0U) { memcpy(ext->hdlc_tx_buf[1], buf + pos, tx1); pos += tx1; }
    if (rx0 > 0U) { memcpy(ext->hdlc_rx_buf[0], buf + pos, rx0); pos += rx0; }
    if (rx1 > 0U) { memcpy(ext->hdlc_rx_buf[1], buf + pos, rx1); pos += rx1; }
    return IVORY_OK;
}

size_t console_hw_save_ext_state(const MerlinBoard *board, uint8_t *buf, size_t cap) {
    if (!board || !board->serial_ext) {
        return 0U;
    }
    return console_ext_serialize((const ConsoleSerialExt *)board->serial_ext, buf, cap);
}

IvoryStatus console_hw_load_ext_state(MerlinBoard *board, const uint8_t *buf, size_t len) {
    if (!board) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (!buf || len == 0U) {
        free(board->serial_ext);
        board->serial_ext = NULL;
        return IVORY_OK;
    }
    if (!board->serial_ext) {
        board->serial_ext = calloc(1U, sizeof(ConsoleSerialExt));
        if (!board->serial_ext) {
            return IVORY_ERR_OOM;
        }
    }
    return console_ext_deserialize((ConsoleSerialExt *)board->serial_ext, buf, len);
}
