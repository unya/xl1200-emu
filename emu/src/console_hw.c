/*
 * console_hw.c — Symbolics XL1200 Console, SCN68562 DUSCC, Intel 8237 DMAC,
 *                Video/Audio Control, and SLB Keyboard/Mouse Hardware
 *
 * Clean-room implementation derived from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/serial/{channel-defs.lisp, channels.lisp}
 */

#include "ivory_emu.h"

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

/* ========================================================================== *
 * Internal Helpers                                                           *
 * ========================================================================== */

static void console_reset_serial_chips(Xl1200Console *con) {
    memset(con->duscc_regs, 0, sizeof(con->duscc_regs));
    /* TX FIFOs and transmitters start ready so polled console output never stalls. */
    con->duscc_regs[DUSCC_REG_TRSR] = DUSCC_TRSR_TX_EMPTY;
    con->duscc_regs[DUSCC_REG_TRSR | DUSCC_CHAN_BIT] = DUSCC_TRSR_TX_EMPTY;
    con->duscc_regs[DUSCC_REG_GSR] = (uint8_t)(DUSCC_GSR_TXRDY_A | DUSCC_GSR_TXRDY_B);
    con->duscc_poll_val = 0U;
    con->duscc_poll_ready = false;
    con->serial_poll = 0U;

    memset(con->dmac_regs, 0, sizeof(con->dmac_regs));
    memset(con->dmac_ch_addr, 0, sizeof(con->dmac_ch_addr));
    memset(con->dmac_ch_count, 0, sizeof(con->dmac_ch_count));
    con->dmac_flipflop = false;
    /* All 4 DMA channels start masked after 8237 master clear. */
    con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x0FU;
}

static bool kbd_queue_empty(const Xl1200Console *con) {
    return con->kbd_head == con->kbd_tail;
}

static void kbd_queue_push(Xl1200Console *con, uint16_t packet) {
    uint16_t next_head = (uint16_t)((con->kbd_head + 1U) % XL1200_KBD_QUEUE_CAP);
    if (next_head == con->kbd_tail) {
        return;
    }
    con->kbd_queue[con->kbd_head] = packet;
    con->kbd_head = next_head;
}

static uint8_t duscc_read_reg(const Xl1200Console *con, uint32_t reg) {
    uint32_t r = reg & DUSCC_REG_MASK;
    uint32_t local = r & DUSCC_LOCAL_MASK;

    if (r == DUSCC_REG_IVRM) {
        return con->duscc_regs[DUSCC_REG_IVR];
    }
    if (local == DUSCC_REG_GSR) {
        uint8_t gsr = (uint8_t)(con->duscc_regs[DUSCC_REG_GSR] |
                                DUSCC_GSR_TXRDY_A | DUSCC_GSR_TXRDY_B);
        if (!kbd_queue_empty(con)) {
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
        /* Status register: TC bits <3:0> and REQ bits <7:4>; reading clears TC. */
        return 0U;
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
        uint16_t *target = ((r & 1U) == 0U) ? &con->dmac_ch_addr[ch] : &con->dmac_ch_count[ch];
        if (!con->dmac_flipflop) {
            *target = (uint16_t)((*target & 0xFF00U) | val);
        } else {
            *target = (uint16_t)((*target & 0x00FFU) | ((uint16_t)val << 8));
        }
        con->dmac_flipflop = !con->dmac_flipflop;
        con->dmac_regs[r] = val;
        return;
    }

    switch (r) {
    case DMAC_REG_COMMAND_STATUS:
    case DMAC_REG_REQUEST:
    case DMAC_REG_MODE:
        con->dmac_regs[r] = val;
        break;
    case DMAC_REG_SINGLE_MASK: {
        uint8_t ch_bit = (uint8_t)(1U << (val & 0x03U));
        if ((val & 0x04U) != 0U) {
            con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] |= ch_bit;
        } else {
            con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] &= (uint8_t)~ch_bit;
        }
        con->dmac_regs[DMAC_REG_SINGLE_MASK] = val;
        break;
    }
    case DMAC_REG_CLEAR_BP:
        con->dmac_flipflop = false;
        con->dmac_regs[DMAC_REG_CLEAR_BP] = val;
        break;
    case DMAC_REG_TEMP_MASTER_CLR:
        memset(con->dmac_regs, 0, sizeof(con->dmac_regs));
        memset(con->dmac_ch_addr, 0, sizeof(con->dmac_ch_addr));
        memset(con->dmac_ch_count, 0, sizeof(con->dmac_ch_count));
        con->dmac_flipflop = false;
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x0FU;
        break;
    case DMAC_REG_CLEAR_MASK:
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = 0x00U;
        con->dmac_regs[DMAC_REG_CLEAR_MASK] = val;
        break;
    case DMAC_REG_WRITE_ALL_MASK:
        con->dmac_regs[DMAC_REG_WRITE_ALL_MASK] = (uint8_t)(val & 0x0FU);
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
    uint8_t pkt_type = (uint8_t)((key_packet >> 12) & 0x07U);
    if (pkt_type != SLB_TYPE_ALL_KEYS_UP &&
        pkt_type != SLB_TYPE_KEY_DOWN &&
        pkt_type != SLB_TYPE_KEY_UP &&
        pkt_type != SLB_TYPE_STATUS &&
        pkt_type != SLB_TYPE_SERIAL_WINDOW &&
        pkt_type != SLB_TYPE_SERIAL_IN &&
        pkt_type != SLB_TYPE_MOUSE_SWITCH &&
        pkt_type != SLB_TYPE_MOUSE_MOVE) {
        return;
    }
    kbd_queue_push(con, key_packet);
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
         * Bit 15 is set to guarantee a non-zero 16-bit SLB packet even when all
         * buttons are released (wired-slb-console-handler stops on 0).
         */
        uint16_t rev_buttons = (uint16_t)(((masked_buttons & 0x01U) << 2) |
                                          (masked_buttons & 0x02U) |
                                          ((masked_buttons & 0x04U) >> 2));
        uint16_t sw_pkt = (uint16_t)(0x8000U |
                                     (SLB_TYPE_MOUSE_SWITCH << 12) |
                                     ((rev_buttons & 0x07U) << 8));
        kbd_queue_push(con, sw_pkt);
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
            uint16_t mv_pkt = (uint16_t)((SLB_TYPE_MOUSE_MOVE << 12) |
                                         (xm << 10) |
                                         (ym << 8));
            kbd_queue_push(con, mv_pkt);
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
