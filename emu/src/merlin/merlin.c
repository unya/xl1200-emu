/*
 * SPDX-License-Identifier: MIT
 *
 * merlin.c — Merlin-II Motherboard Core, 82C54 Timers, Interrupts & MMIO Dispatch
 *
 * From-scratch implementation documented from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - docs/hardware-reference/04-merlin-ii-core-and-vmebus.md
 *   - genera-original/sys.sct/i-sys/{io-register-definitions.lisp,
 *     interrupts.lisp,i-clocks.lisp,merlin-scsi-hardware.lisp,vme-defs.lisp}
 */

#include "ivory_emu.h"
#include "ivory_framethrower.h"

#include <stdlib.h>
#include <string.h>

/*
 * Mirror indices inside board->timers[16] kept coherent with board->pit for
 * diagnostic inspection (debug_ctl.c) and IRQ latching:
 *   timers[0..2]  : current count for Counter 0, 1, 2
 *   timers[3]     : last 82C54 control word
 *   timers[4]     : armed bitmask (bit 0=c0, bit 1=c1, bit 2=c2)
 *   timers[5]     : write-high phase bitmask (bit 0..2)
 *   timers[6..8]  : reload / initial count for Counter 0, 1, 2
 *   timers[9]     : latched timer IRQ pending bits (bit 0=timer0/c2, bit 1=timer1&2/c0+c1)
 *   timers[10..12]: latched count values for Counter 0, 1, 2
 */
#define TIMER_IDX_CTRL       3U
#define TIMER_IDX_ARMED      4U
#define TIMER_IDX_PHASE      5U
#define TIMER_IDX_RELOAD(c)  (6U + (c))
#define TIMER_IDX_IRQ        9U
#define TIMER_IDX_LATCH(c)   (10U + (c))

#define MERLIN_IRQ_HP_MASK       UINT32_C(0x4FFFFF0D) /* High-priority sequence break sources (incl. IO2 Eth bit 19) */
#define MERLIN_IRQ_LP_MASK       UINT32_C(0x00000002) /* Low-priority sequence break source (timer1&2 bit 1) */
#define MERLIN_SCSI_MMIO_END       UINT32_C(0x4401B8FF)
#define MERLIN_BOARD1_END          MERLIN_IO_BOARD1_END_PMA
#define MERLIN_NVRAM_MAC_OFFSET    0x20U
#define MERLIN_DMA_PENDING_CONSOLE     0x01U
#define MERLIN_DMA_PENDING_SCSI        0x02U
#define MERLIN_SERIAL_POLL_INTERVAL_US UINT32_C(64)

/* -------------------------------------------------------------------------- *
 * Intel 82C54 Programmable Interval Timer                                    *
 * -------------------------------------------------------------------------- */

static uint32_t pit_bcd_to_bin(uint16_t raw) {
    uint32_t d0 = (uint32_t)(raw & 0x000FU);
    uint32_t d1 = (uint32_t)((raw >> 4) & 0x000FU);
    uint32_t d2 = (uint32_t)((raw >> 8) & 0x000FU);
    uint32_t d3 = (uint32_t)((raw >> 12) & 0x000FU);
    if (d0 > 9U) d0 = 9U;
    if (d1 > 9U) d1 = 9U;
    if (d2 > 9U) d2 = 9U;
    if (d3 > 9U) d3 = 9U;
    return d3 * 1000U + d2 * 100U + d1 * 10U + d0;
}

static uint16_t pit_bin_to_bcd(uint32_t val) {
    uint32_t v = val % 10000U;
    uint32_t d0 = v % 10U;
    uint32_t d1 = (v / 10U) % 10U;
    uint32_t d2 = (v / 100U) % 10U;
    uint32_t d3 = (v / 1000U) % 10U;
    return (uint16_t)((d3 << 12) | (d2 << 8) | (d1 << 4) | d0);
}

static inline uint32_t pit_effective_count(uint16_t raw, bool bcd) {
    if (bcd) {
        uint32_t v = pit_bcd_to_bin(raw);
        return (v == 0U) ? 10000U : v;
    }
    return (raw == 0U) ? 65536U : (uint32_t)raw;
}

static inline uint16_t pit_encode_count(uint32_t val, bool bcd) {
    if (bcd) {
        return pit_bin_to_bcd(val);
    }
    return (uint16_t)(val & 0xFFFFU);
}

static void pit_sync_mirror(MerlinBoard *board) {
    uint32_t armed = 0U;
    uint32_t phase = 0U;
    for (uint32_t c = 0U; c < 3U; c++) {
        const Pit8254Channel *ch = &board->pit.ch[c];
        board->timers[c] = ch->count;
        board->timers[TIMER_IDX_RELOAD(c)] = ch->reload;
        board->timers[TIMER_IDX_LATCH(c)] = ch->latch;
        if (ch->armed) {
            armed |= (1U << c);
        }
        if (ch->write_hi) {
            phase |= (1U << c);
        }
    }
    board->timers[TIMER_IDX_CTRL] = board->pit.ctrl_word;
    board->timers[TIMER_IDX_ARMED] = armed;
    board->timers[TIMER_IDX_PHASE] = phase;
    /*
     * Merlin-II wires 82C54 OUT2 -> timer0 IRQ (bit 0) and OUT0 -> timer1&2 IRQ (bit 1).
     * Bit 2 (0x04) is reserved internally for legacy C-Bus interval_timer_count expiry.
     */
    uint32_t legacy_cbus = board->timers[TIMER_IDX_IRQ] & 0x04U;
    uint32_t irq_bits = legacy_cbus;
    if (board->pit.ch[2].out) {
        irq_bits |= 0x01U;
    }
    if (board->pit.ch[0].out || legacy_cbus != 0U) {
        irq_bits |= 0x02U;
    }
    board->timers[TIMER_IDX_IRQ] = irq_bits;
    board->pit.irq_pending = ((irq_bits & 0x03U) != 0U);
}

static void pit_reset(MerlinBoard *board) {
    memset(&board->pit, 0, sizeof(board->pit));
    for (uint32_t c = 0U; c < 3U; c++) {
        board->pit.ch[c].gate = true;
        board->pit.ch[c].null_count = true;
        board->pit.ch[c].rw_mode = 3U;
    }
    board->timers[TIMER_IDX_IRQ] = 0U;
    pit_sync_mirror(board);
}

static uint8_t pit_build_status_byte(const Pit8254Channel *ch) {
    return (uint8_t)((ch->out ? 0x80U : 0x00U) |
                     (ch->null_count ? 0x40U : 0x00U) |
                     ((uint32_t)(ch->rw_mode & 0x03U) << 4) |
                     ((uint32_t)(ch->mode & 0x07U) << 1) |
                     (ch->bcd ? 0x01U : 0x00U));
}

static uint64_t pit_advance_channel(Pit8254Channel *ch, uint64_t ticks) {
    if (!ch->armed || !ch->gate || ticks == 0U) {
        return 0U;
    }

    uint32_t cur = pit_effective_count(ch->count, ch->bcd);

    switch (ch->mode) {
    case 0U: { /* Interrupt on Terminal Count: OUT 0->1 on TC, counter keeps decrementing */
        if (ticks < cur) {
            ch->count = pit_encode_count(cur - (uint32_t)ticks, ch->bcd);
            return 0U;
        }
        uint32_t modulus = ch->bcd ? 10000U : 65536U;
        bool was_out = ch->out;
        uint32_t after = (uint32_t)((ticks - cur) % modulus);
        uint32_t next = (after == 0U) ? 0U : (modulus - after);
        ch->count = pit_encode_count(next, ch->bcd);
        ch->out = true;
        return was_out ? 0U : 1U;
    }

    case 1U: /* Hardware Retriggerable One-Shot */
    case 4U: /* Software Triggered Strobe (OUT pulses LOW for 1 cycle on TC) */
    case 5U: /* Hardware Triggered Strobe */
        if (ticks >= cur) {
            ch->count = 0U;
            ch->armed = false;
            ch->out = true;
            return 1U;
        }
        ch->count = pit_encode_count(cur - (uint32_t)ticks, ch->bcd);
        return 0U;

    case 2U: /* Rate Generator (periodic; OUT LOW for 1 cycle at count==1) */
        if (ticks < cur) {
            uint32_t next = cur - (uint32_t)ticks;
            ch->count = pit_encode_count(next, ch->bcd);
            ch->out = (next != 1U);
            return 0U;
        } else {
            uint32_t rel = pit_effective_count(ch->reload, ch->bcd);
            if (rel < 1U) {
                rel = 1U;
            }
            uint64_t after_first = ticks - cur;
            uint64_t pulses = 1U + (after_first / rel);
            uint32_t rem = rel - (uint32_t)(after_first % rel);
            ch->count = pit_encode_count(rem, ch->bcd);
            ch->out = (rem != 1U);
            return pulses;
        }

    case 3U: { /* Square Wave Generator (periodic; OUT HIGH first half, LOW second half) */
        uint32_t rel = pit_effective_count(ch->reload, ch->bcd);
        if (rel < 2U) {
            rel = 2U;
        }
        if (ticks < cur) {
            uint32_t next = cur - (uint32_t)ticks;
            ch->count = pit_encode_count(next, ch->bcd);
            ch->out = (next > (rel / 2U));
            return 0U;
        } else {
            uint64_t after_first = ticks - cur;
            uint64_t pulses = 1U + (after_first / rel);
            uint32_t rem = rel - (uint32_t)(after_first % rel);
            ch->count = pit_encode_count(rem, ch->bcd);
            ch->out = (rem > (rel / 2U));
            return pulses;
        }
    }

    default:
        return 0U;
    }
}

static void pit_clock_ch0_edge(MerlinBoard *board) {
    Pit8254Channel *ch0 = &board->pit.ch[0];
    if (!ch0->armed || !ch0->gate) {
        return;
    }
    if (ch0->null_count) {
        /* First CLK0 falling edge latches CR into CE without decrementing */
        ch0->count = ch0->reload;
        ch0->null_count = false;
        return;
    }
    (void)pit_advance_channel(ch0, 1U);
}

static uint32_t merlin_timer_read(MerlinBoard *board, uint32_t offset) {
    if (offset < 3U) {
        Pit8254Channel *ch = &board->pit.ch[offset];
        if (ch->status_latched) {
            ch->status_latched = false;
            return ch->status_latch;
        }

        uint16_t val = ch->count_latched ? ch->latch : ch->count;
        uint32_t out = 0U;
        switch (ch->rw_mode) {
        case 1U: /* LSB only */
            ch->count_latched = false;
            out = (uint32_t)(val & 0xFFU);
            break;
        case 2U: /* MSB only */
            ch->count_latched = false;
            out = (uint32_t)((val >> 8) & 0xFFU);
            break;
        case 3U: /* LSB then MSB */
            if (!ch->read_hi) {
                ch->read_hi = true;
                out = (uint32_t)(val & 0xFFU);
            } else {
                ch->read_hi = false;
                ch->count_latched = false;
                out = (uint32_t)((val >> 8) & 0xFFU);
            }
            break;
        default:
            out = (uint32_t)(val & 0xFFU);
            break;
        }
        pit_sync_mirror(board);
        return out;
    }
    return board->pit.ctrl_word;
}

static void merlin_timer_write(MerlinBoard *board, uint32_t offset, uint32_t value) {
    uint8_t val8 = (uint8_t)(value & 0xFFU);

    if (offset == 3U) {
        uint8_t sc = (uint8_t)((val8 >> 6) & 0x03U);
        uint8_t rw = (uint8_t)((val8 >> 4) & 0x03U);
        board->pit.ctrl_word = val8;

        if (sc == 3U) {
            /* Intel 82C54 Read-Back Command */
            bool latch_count  = (val8 & 0x20U) == 0U;
            bool latch_status = (val8 & 0x10U) == 0U;
            for (uint32_t c = 0U; c < 3U; c++) {
                if ((val8 & (1U << (c + 1U))) != 0U) {
                    Pit8254Channel *ch = &board->pit.ch[c];
                    if (latch_count && !ch->count_latched) {
                        ch->latch = ch->count;
                        ch->count_latched = true;
                        ch->read_hi = false;
                    }
                    if (latch_status && !ch->status_latched) {
                        ch->status_latch = pit_build_status_byte(ch);
                        ch->status_latched = true;
                    }
                }
            }
            pit_sync_mirror(board);
            return;
        }

        Pit8254Channel *ch = &board->pit.ch[sc];
        if (rw == 0U) {
            /* Counter Latch Command */
            if (!ch->count_latched) {
                ch->latch = ch->count;
                ch->count_latched = true;
                ch->read_hi = false;
            }
        } else {
            uint8_t mode = (uint8_t)((val8 >> 1) & 0x07U);
            if (mode >= 6U) {
                mode = (uint8_t)(mode - 4U); /* 6->2, 7->3 per Intel 82C54 */
            }
            bool prev_out = ch->out;
            ch->rw_mode = rw;
            ch->mode = mode;
            ch->bcd = (val8 & 0x01U) != 0U;
            ch->write_hi = false;
            ch->read_hi = false;
            ch->count_latched = false;
            ch->status_latched = false;
            ch->null_count = true;
            ch->armed = false;
            ch->frac_accum = 0U;
            ch->out = (mode != 0U);

            /*
             * Per interrupts.lisp:1589-1635: OUT1 is wired directly to CLK0.
             * A Counter 1 control-word write that forces OUT1 HIGH -> LOW
             * (e.g., 0x74 -> 0x70) delivers a real falling clock edge to Counter 0.
             */
            if (sc == 1U && prev_out && !ch->out) {
                pit_clock_ch0_edge(board);
            }
        }
        pit_sync_mirror(board);
        return;
    }

    if (offset < 3U) {
        Pit8254Channel *ch = &board->pit.ch[offset];
        bool load_complete = false;

        switch (ch->rw_mode) {
        case 1U: /* LSB only */
            ch->reload = (uint16_t)val8;
            load_complete = true;
            break;
        case 2U: /* MSB only */
            ch->reload = (uint16_t)((uint32_t)val8 << 8);
            load_complete = true;
            break;
        case 3U: /* LSB then MSB */
        default:
            if (!ch->write_hi) {
                ch->reload = (uint16_t)((ch->reload & 0xFF00U) | (uint16_t)val8);
                ch->write_hi = true;
                if (ch->mode == 0U) {
                    ch->armed = false;
                    ch->out = false;
                }
            } else {
                ch->reload = (uint16_t)((ch->reload & 0x00FFU) | ((uint16_t)val8 << 8));
                ch->write_hi = false;
                load_complete = true;
            }
            break;
        }

        if (load_complete) {
            ch->count = ch->reload;
            /*
             * Counter 0 is clocked by OUT1 (not a free-running MHz clock), so it
             * remains null_count=true until the first CLK0 falling edge latches CR->CE.
             */
            ch->null_count = (offset == 0U);
            ch->armed = true;
            ch->out = (ch->mode != 0U);
        }
        pit_sync_mirror(board);
        return;
    }
}

/* -------------------------------------------------------------------------- *
 * Interrupt Aggregation & Address Classifiers                                *
 * -------------------------------------------------------------------------- */

static uint32_t merlin_pending_irqs_masked(const MerlinBoard *board, uint32_t mask) {
    MerlinInterruptControlReg pending;
    pending.raw = 0U;

    /* Timer0 = periodic (82C54 OUT2); Timer1&2 = interval (82C54 OUT0) */
    if (board->pit.ch[2].out) {
        pending.bits.timer0 = 1U;
    }
    if (board->pit.ch[0].out || ((board->timers[TIMER_IDX_IRQ] & 0x04U) != 0U)) {
        pending.bits.timer1_2 = 1U;
    }

    /* VME / VIC068 / Host doorbell */
    if ((mask & UINT32_C(0x0C)) != 0U) {
        if ((board->vme_int_req_vec & UINT32_C(0x80000000)) != 0U) {
            pending.bits.vme_hp = 1U;
        }
        if (board->vme != NULL) {
            pending.raw |= vme_bus_pending_merlin_irqs(board->vme);
        }
    }

    /* I/O Board 0 SCSI, ESDI (<12:15>), Serial (SCC <16> / DMAC <17>), and Ethernet (<18>) */
    if (board->scsi.irq_pending) {
        pending.bits.scsi_controller = 1U;
    }
    if (board->esdi != NULL) {
        pending.raw |= (esdi_dp8466_pending_irqs(board->esdi) << 12);
    }
    if (board->console.scc_irq_pending ||
        (board->console.irq_pending && !board->console.dmac_irq_pending)) {
        pending.bits.serial_scc = 1U;
    }
    if (board->console.dmac_irq_pending) {
        pending.bits.serial_dmac = 1U;
    }
    if ((mask & (UINT32_C(1) << 18)) != 0U && eth_82586_irq_pending(&board->eth)) {
        pending.bits.net_controller = 1U;
    }

    /* Secondary I/O Boards: Slot 1 (<20:27>, <30>) and Slot 2 (<19>) */
    if (board->extra_io[0] != NULL) {
        pending.raw |= merlin_io_board_pending_irqs(board->extra_io[0], mask);
    }
    if (board->extra_io[1] != NULL) {
        pending.raw |= merlin_io_board_pending_irqs(board->extra_io[1], mask);
    }

    return pending.raw;
}

static uint32_t merlin_pending_irqs(const MerlinBoard *board) {
    return merlin_pending_irqs_masked(board, UINT32_C(0xFFFFFFFF));
}

static inline bool merlin_console_needs_dma(const Xl1200Console *con) {
    /* Intel 8237A Command Register bit <2> == 1 disables the DMAC controller */
    if ((con->dmac_regs[0x08U] & 0x04U) != 0U) {
        return false;
    }
    uint8_t mask = con->dmac_mask & 0x0FU;
    if (mask == 0x0FU) {
        return false;
    }
    /* Active unmasked TX channels (Ch.1 = Console Ch.A TX, Ch.3 = Bulkhead Ch.B TX) */
    if ((mask & 0x0AU) != 0x0AU) {
        return true;
    }
    /* Active unmasked RX channels (Ch.0 = Console Ch.A RX, Ch.2 = Bulkhead Ch.B RX) with queued bytes */
    if (((mask & 0x01U) == 0U) && (con->rx_head != con->rx_tail)) {
        return true;
    }
    if (((mask & 0x04U) == 0U) && (con->ch_b_rx_head != con->ch_b_rx_tail)) {
        return true;
    }
    return false;
}

static bool merlin_is_console_pma(uint32_t pma) {
    return (pma == MERLIN_SERIAL_CTRL_PMA) ||
           (pma >= MERLIN_DUSCC_WRITE_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU)) ||
           (pma == MERLIN_VIDEO_VPOS_PMA) ||
           (pma == MERLIN_VIDEO_CTRL_PMA) ||
           (pma == MERLIN_VIDEO_SCN2674_DATA_PMA) ||
           (pma == MERLIN_VIDEO_SCN2674_CTRL_PMA);
}

static bool merlin_is_scsi_pma(uint32_t pma) {
    return (pma >= MERLIN_SCSI_CTRL_PMA && pma <= MERLIN_SCSI_MMIO_END) &&
           !(pma >= MERLIN_IO0_ID_ROM_BASE_PMA &&
             pma < (MERLIN_IO0_ID_ROM_BASE_PMA + MERLIN_IO0_ID_ROM_SIZE)) &&
           !(pma >= MERLIN_DUSCC_WRITE_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU));
}

static bool merlin_is_vme_slave_buf_pma(uint32_t pma) {
    uint32_t unshuffled = pma & UINT32_C(0xCFFFFFFF);
    return unshuffled >= MERLIN_VME_SLAVE_BUF_BASE_PMA &&
           unshuffled < (MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS);
}

static bool merlin_is_vme_polled_pma(uint32_t pma) {
    return (pma & UINT32_C(0xCFFFF000)) == MERLIN_VIC068_BASE_PMA;
}

static inline bool merlin_esdi_twiddle_ids(const MerlinBoard *board) {
    uint32_t eco_io0 = (board->vme_timeout >> MERLIN_ECO_IO0_SHIFT) & 0x0FU;
    return (eco_io0 != 0x0U) && (eco_io0 != 0xFU);
}

/* -------------------------------------------------------------------------- *
 * Primary I/O Board 0 ID ROM                                                 *
 * -------------------------------------------------------------------------- */

void merlin_recompute_id_checksum(uint8_t rom[MERLIN_IO0_ID_ROM_SIZE]) {
    uint32_t sum = 0U;
    for (uint32_t idx = 0U; idx < 28U; idx++) {
        uint32_t b = rom[idx];
        uint32_t rot = idx & 7U;
        uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
        sum = (sum + r) & 0xFFU;
    }
    rom[28] = (uint8_t)sum; /* #o34 rotated-byte checksum */
}

void merlin_build_id_rom(uint8_t rom[MERLIN_IO0_ID_ROM_SIZE], uint8_t slot) {
    memset(rom, 0, MERLIN_IO0_ID_ROM_SIZE);
    rom[0]  = 0xAAU; /* :checkwords-1 #o252 */
    rom[1]  = 0x55U; /* :checkwords-1 #o125 */
    rom[2]  = 0x01U; /* :id-type */
    rom[3]  = 0x62U; /* part number 170082 (0x00029862) LE */
    rom[4]  = 0x98U;
    rom[5]  = 0x02U;
    rom[6]  = 0x00U;
    uint32_t serial = 1200U + (uint32_t)slot;
    rom[7]  = (uint8_t)(serial & 0xFFU);
    rom[8]  = (uint8_t)((serial >> 8) & 0xFFU);
    rom[9]  = (uint8_t)((serial >> 16) & 0xFFU);
    rom[10] = (uint8_t)((serial >> 24) & 0xFFU);
    rom[11] = 0x01U; /* manufactured rev */
    rom[12] = 0x01U; /* functional rev */
    rom[13] = 0x00U; /* minor rev */
    rom[14] = 0x42U; /* mfg date 3650 (0x0E42) days since 1982-01-01 LE */
    rom[15] = 0x0EU;
    rom[16] = 0x08U; /* Symbolics IEEE OUI 08:00:05 (required by i328-loaders.flod) */
    rom[17] = 0x00U;
    rom[18] = 0x05U;
    rom[19] = 0x00U;
    rom[20] = 0x00U;
    rom[21] = (uint8_t)(1U + slot); /* 01 for slot 0, 02 for slot 1, 03 for slot 2 */
    rom[22] = 0x00U; /* :monitor-type Philips */

    merlin_recompute_id_checksum(rom);
    rom[29] = 28U;   /* #o35 :n-checksummed-locs (0x1C) */
    rom[30] = 0x00U; /* #o36 :checkwords-2 #o000 */
    rom[31] = 0xFFU; /* #o37 :checkwords-2 #o377 */
}

/* -------------------------------------------------------------------------- *
 * Public Lifecycle & Configuration API                                       *
 * -------------------------------------------------------------------------- */

void merlin_init(MerlinBoard *board, bool headless) {
    if (board == NULL) {
        return;
    }

    memset(board, 0, sizeof(*board));

    board->proc_config.bits.board_eco_jumper = 0x1U;
    board->proc_config.bits.board_revision   = 0x2U;
    board->proc_config.bits.clock_period_code = 0x1U;
    board->proc_config.bits.console_present_l = headless ? 1U : 0U;
    board->proc_config.bits.vme_syscon       = 1U;

    board->proc_control.bits.run_light         = 1U;
    board->proc_control.bits.fast_clock_enable = 1U;
    board->main_serial                         = 1200U;
    board->main_mfg_days                       = 3650U;
    board->main_id_flags                       = 0U;

    merlin_build_id_rom(board->io0_id_rom, 0U);
    nvram_mk48t02_init(&board->nvram, &board->io0_id_rom[16]);
    scsi_wd33c93_init(&board->scsi);
    console_hw_init(&board->console, headless);
    eth_82586_init(&board->eth, &board->io0_id_rom[16]);
    board->vme = vme_bus_create();

    merlin_reset(board);
}

void merlin_destroy(MerlinBoard *board) {
    if (board == NULL) {
        return;
    }
    esdi_dp8466_destroy(board->esdi);
    board->esdi = NULL;
    merlin_io_board_destroy(board->extra_io[0]);
    board->extra_io[0] = NULL;
    merlin_io_board_destroy(board->extra_io[1]);
    board->extra_io[1] = NULL;
    free(board->serial_ext);
    board->serial_ext = NULL;
    vme_bus_destroy(board->vme);
    board->vme = NULL;
    board->pv_idle_yield_us = 0U;
}

void merlin_reset(MerlinBoard *board) {
    if (board == NULL) {
        return;
    }

    board->leds = 0U;
    memset(board->timers, 0, sizeof(board->timers));
    pit_reset(board);
    memset(board->vic068, 0, sizeof(board->vic068));
    memset(board->esdi_dp8466, 0, sizeof(board->esdi_dp8466));
    board->esdi_cable_status = 0U;
    board->io0_ctrl_latch = 0U;
    board->io0_polled_latch = 0U;
    board->_ext_pad0 = 0U; /* Emulated-us accumulator for serial RX polling */

    board->interval_timer_count = 0U;
    board->interval_timer_ctrl = 0U;
    board->audio_reg = 0U;
    memset(board->b_to_c_latch, 0, sizeof(board->b_to_c_latch));
    memset(board->c_to_b_latch, 0, sizeof(board->c_to_b_latch));

    if ((board->main_id_flags & MERLIN_ID_FLAG_CUSTOM_ECO) == 0U || board->vme_timeout == 0U) {
        board->vme_timeout = merlin_compute_eco_from_flags(board->main_id_flags);
    }
    board->vme_int_req_vec = 0U;
    board->vme_ownership = 0U;
    board->bbus_lock = 0U;
    board->irq_ctrl.raw = 0U;
    board->eth_rx_poll_div = 0U;
    board->cache_control = MERLIN_CACHE_MODE_ENABLED;
    board->dma_service_pending = 0U;
    board->run_light_seen_active = false;
    board->irq_active_cached = 0U;
    board->vram_write_count = 0U;
    board->mmio_activity_count = 0U;
    board->pv_idle_yield_us = 0U;
    /* Note: board->io_sram, board->vme (plugged VME cards), and board identity
     * (main_serial/mfg_days/id_flags, io0_id_rom, nvram) are preserved across
     * merlin_reset & merlin_warm_reset. */

    scsi_wd33c93_reset(&board->scsi);
    if (board->esdi != NULL) {
        esdi_dp8466_reset(board->esdi);
    }
    if (board->extra_io[0] != NULL) {
        merlin_io_board_reset(board->extra_io[0]);
    }
    if (board->extra_io[1] != NULL) {
        merlin_io_board_reset(board->extra_io[1]);
    }
    console_hw_reset(&board->console);
    eth_82586_reset(&board->eth);
    vme_bus_reset(board->vme);
    merlin_refresh_irq_cache(board);
}

void merlin_warm_reset(MerlinBoard *board) {
    /*
     * Hardware warm reset (VMEbus SYSRESET* / front-panel RST):
     * Resets board peripherals, timers, IRQ mask, and controller chips while
     * preserving NVRAM contents, attached SCSI media, and open Ethernet backend.
     */
    merlin_reset(board);
}

void merlin_set_mac(MerlinBoard *board, const uint8_t mac[6]) {
    if (board == NULL || mac == NULL) {
        return;
    }

    memcpy(&board->nvram.ram[MERLIN_NVRAM_MAC_OFFSET], mac, 6U);
    memcpy(&board->io0_id_rom[16], mac, 6U);
    merlin_recompute_id_checksum(board->io0_id_rom);
    eth_82586_set_mac(&board->eth, mac);
    memcpy(board->eth.ia_addr, mac, 6U);
}

void merlin_set_identity(MerlinBoard *board, const MerlinIdentityConfig *cfg) {
    if (board == NULL || cfg == NULL) {
        return;
    }

    board->main_serial = (cfg->main_serial != 0U) ? cfg->main_serial : 1200U;
    board->main_mfg_days = (cfg->main_mfg_days != 0U) ? cfg->main_mfg_days : 3650U;
    board->main_id_flags |= MERLIN_ID_FLAG_CUSTOM_MAIN;

    uint8_t *rom = board->io0_id_rom;
    rom[0] = 0xAAU; /* :checkwords-1 #o252 */
    rom[1] = 0x55U; /* :checkwords-1 #o125 */
    rom[2] = 0x01U; /* :id-type */

    uint32_t part = (cfg->io0_part_number != 0U) ? cfg->io0_part_number : UINT32_C(170082);
    rom[3] = (uint8_t)(part & 0xFFU);
    rom[4] = (uint8_t)((part >> 8) & 0xFFU);
    rom[5] = (uint8_t)((part >> 16) & 0xFFU);
    rom[6] = (uint8_t)((part >> 24) & 0xFFU);

    uint32_t io_serial = (cfg->io0_serial != 0U) ? cfg->io0_serial : board->main_serial;
    rom[7]  = (uint8_t)(io_serial & 0xFFU);
    rom[8]  = (uint8_t)((io_serial >> 8) & 0xFFU);
    rom[9]  = (uint8_t)((io_serial >> 16) & 0xFFU);
    rom[10] = (uint8_t)((io_serial >> 24) & 0xFFU);

    rom[11] = (cfg->io0_mfg_rev != 0U) ? cfg->io0_mfg_rev : 1U;
    rom[12] = (cfg->io0_func_rev != 0U) ? cfg->io0_func_rev : 1U;
    rom[13] = cfg->io0_minor_rev;

    uint16_t io_days = (cfg->io0_mfg_days != 0U) ? cfg->io0_mfg_days : 3650U;
    rom[14] = (uint8_t)(io_days & 0xFFU);
    rom[15] = (uint8_t)((io_days >> 8) & 0xFFU);

    rom[22] = cfg->monitor_type;

    bool has_mac = false;
    for (uint32_t i = 0U; i < 6U; i++) {
        if (cfg->mac_addr[i] != 0U) {
            has_mac = true;
            break;
        }
    }
    if (has_mac) {
        merlin_set_mac(board, cfg->mac_addr);
    } else {
        merlin_recompute_id_checksum(rom);
    }

    rom[29] = 28U;   /* #o35 :n-checksummed-locs (0x1C) */
    rom[30] = 0x00U; /* #o36 :checkwords-2 #o000 */
    rom[31] = 0xFFU; /* #o37 :checkwords-2 #o377 */

    if (cfg->eco_reg != 0U) {
        board->vme_timeout = cfg->eco_reg;
        board->main_id_flags |= MERLIN_ID_FLAG_CUSTOM_ECO;
    }

    if (cfg->update_rtc_offset) {
        board->nvram.time_offset_sec = cfg->rtc_offset_sec;
    }
}

void merlin_refresh_irq_cache(MerlinBoard *board) {
    if (board == NULL) {
        return;
    }
    uint32_t mask = board->irq_ctrl.raw;
    if (mask == 0U) {
        board->irq_active_cached = 0U;
        return;
    }
    board->irq_active_cached = merlin_pending_irqs_masked(board, mask) & mask;
}

void merlin_service_dma(MerlinBoard *board, IvoryCpu *cpu) {
    if (board == NULL) {
        return;
    }

    IvoryWord *io_sram = board->io_sram;
    if (cpu != NULL && cpu->mem != NULL && cpu->mem->io_sram != NULL) {
        io_sram = cpu->mem->io_sram;
        board->io_sram = io_sram;
    }

    if ((board->dma_service_pending & MERLIN_DMA_PENDING_CONSOLE) != 0U) {
        if (io_sram != NULL) {
            uint64_t rx_before = board->console.serial_rx_count[0] +
                                 board->console.serial_rx_count[1];
            console_hw_service_dma(&board->console, io_sram, MERLIN_IO_SRAM_WORDS);
            uint64_t rx_after = board->console.serial_rx_count[0] +
                                board->console.serial_rx_count[1];
            if (rx_after != rx_before) {
                board->_ext_pad0 = MERLIN_SERIAL_POLL_INTERVAL_US;
            }
        }
        if (!merlin_console_needs_dma(&board->console)) {
            board->dma_service_pending &= (uint8_t)~MERLIN_DMA_PENDING_CONSOLE;
        }
    }

    if ((board->dma_service_pending & MERLIN_DMA_PENDING_SCSI) != 0U) {
        scsi_wd33c93_service_dma(&board->scsi, io_sram,
                                 (io_sram != NULL) ? MERLIN_IO_SRAM_WORDS : 0U);
        if (!board->scsi.dma_pending && !board->scsi.pending_disconnect) {
            board->dma_service_pending &= (uint8_t)~MERLIN_DMA_PENDING_SCSI;
        }
    }
    if (board->extra_io[0] != NULL) {
        merlin_io_board_service_dma(board->extra_io[0]);
    }

    merlin_refresh_irq_cache(board);
}

uint64_t merlin_us_until_next_timer_irq(const MerlinBoard *board) {
    if (board == NULL ||
        board->pit.ch[2].out ||
        board->pit.ch[0].out ||
        (board->timers[TIMER_IDX_IRQ] & 0x03U) != 0U) {
        return 0U;
    }
    if (board->vme != NULL && vme_framethrower_has_active_lle(board)) {
        return 0U;
    }

    uint64_t best = UINT64_MAX;

    /* 82C54 Counter 2 (10 MHz clock -> OUT2 -> timer0 bit 0) */
    const Pit8254Channel *ch2 = &board->pit.ch[2];
    if (ch2->armed && ch2->gate && !ch2->out) {
        uint32_t cur2 = pit_effective_count(ch2->count, ch2->bcd);
        uint64_t us = ((uint64_t)cur2 + 9U) / 10U;
        if (us == 0U) {
            us = 1U;
        }
        if (us < best) {
            best = us;
        }
    }

    /* Cascaded 82C54 Counter 1 (1 MHz) -> Counter 0 -> OUT0 -> timer1&2 bit 1 */
    const Pit8254Channel *ch1 = &board->pit.ch[1];
    const Pit8254Channel *ch0 = &board->pit.ch[0];
    if (ch1->armed && ch1->gate && ch0->armed && ch0->gate && !ch0->out) {
        uint32_t cur1 = pit_effective_count(ch1->count, ch1->bcd);
        uint32_t rel1 = pit_effective_count(ch1->reload, ch1->bcd);
        if (ch1->mode == 3U && rel1 < 2U) {
            rel1 = 2U;
        }
        uint32_t cur0 = pit_effective_count(ch0->count, ch0->bcd) + (ch0->null_count ? 1U : 0U);
        uint64_t us = (uint64_t)cur1 +
                      ((cur0 > 1U) ? (uint64_t)(cur0 - 1U) * (uint64_t)rel1 : 0U);
        if (us < best) {
            best = us;
        }
    }

    /* C-Bus hardware interval timer (0x0A000001 / 0x0A000002 -> timer1&2 bit 1) */
    if ((board->interval_timer_ctrl & 0x01U) != 0U && board->interval_timer_count > 0U) {
        uint64_t us = (uint64_t)board->interval_timer_count;
        if (us < best) {
            best = us;
        }
    }

    return best;
}

void merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us) {
    if (board == NULL) {
        return;
    }

    IvoryWord *io_sram = board->io_sram;
    if (cpu != NULL && cpu->mem != NULL && cpu->mem->io_sram != NULL) {
        io_sram = cpu->mem->io_sram;
        board->io_sram = io_sram;
    }

    if (io_sram != NULL) {
        bool need_console_dma =
            ((board->dma_service_pending & MERLIN_DMA_PENDING_CONSOLE) != 0U) ||
            merlin_console_needs_dma(&board->console);
        bool poll_serial = false;
        if (board->console.serial_cb.poll_rx_byte != NULL) {
            if (need_console_dma || delta_us == 0U) {
                poll_serial = true;
            } else {
                uint64_t accum = (uint64_t)board->_ext_pad0 + delta_us;
                if (accum >= MERLIN_SERIAL_POLL_INTERVAL_US) {
                    poll_serial = true;
                    board->_ext_pad0 = 0U;
                } else {
                    board->_ext_pad0 = (uint32_t)accum;
                }
            }
        }
        if (need_console_dma || poll_serial) {
            uint64_t rx_before = board->console.serial_rx_count[0] +
                                 board->console.serial_rx_count[1];
            console_hw_service_dma(&board->console, io_sram, MERLIN_IO_SRAM_WORDS);
            uint64_t rx_after = board->console.serial_rx_count[0] +
                                board->console.serial_rx_count[1];
            if (rx_after != rx_before) {
                /* Burst received: keep accumulator primed so the next tick drains immediately. */
                board->_ext_pad0 = MERLIN_SERIAL_POLL_INTERVAL_US;
            } else if (poll_serial) {
                board->_ext_pad0 = 0U;
            }
            if (!merlin_console_needs_dma(&board->console)) {
                board->dma_service_pending &= (uint8_t)~MERLIN_DMA_PENDING_CONSOLE;
            }
        }
        if ((board->dma_service_pending & MERLIN_DMA_PENDING_SCSI) != 0U ||
            board->scsi.dma_pending || board->scsi.pending_disconnect) {
            scsi_wd33c93_service_dma(&board->scsi, io_sram, MERLIN_IO_SRAM_WORDS);
            if (!board->scsi.dma_pending && !board->scsi.pending_disconnect) {
                board->dma_service_pending &= (uint8_t)~MERLIN_DMA_PENDING_SCSI;
            }
        }
        if (board->eth.host_cb.poll_rx_frame != NULL &&
            (delta_us >= 2U || (delta_us == 1U && (++board->eth_rx_poll_div & 0xFFU) == 0U))) {
            eth_82586_poll_rx(&board->eth, io_sram, MERLIN_IO_SRAM_WORDS);
        }
    }

    if (delta_us > 0U &&
        (((board->console.duscc_regs[0x1AU] | board->console.duscc_regs[0x3AU]) & 0x80U) != 0U)) {
        console_hw_tick(&board->console, delta_us);
    }

    if (board->extra_io[0] != NULL) {
        merlin_io_board_tick(board->extra_io[0], delta_us);
    }
    if (board->extra_io[1] != NULL) {
        merlin_io_board_tick(board->extra_io[1], delta_us);
    }

    if (delta_us == 0U) {
        merlin_refresh_irq_cache(board);
        return;
    }

    /* Advance Ivory Rev 4 microsecond clock register */
    if (cpu != NULL) {
        cpu->microsecond_clock += (uint32_t)delta_us;
    }

    bool pit_sync_needed = false;

    /*
     * Periodic timer: 82C54 Counter 2 clocked at 10 MHz (interrupts.lisp:1526-1528)
     * -> OUT2 wired directly to %%merlin-interrupt-timer0 (bit 0, HP sequence break)
     */
    Pit8254Channel *ch2 = &board->pit.ch[2];
    if (ch2->armed && ch2->gate) {
        bool prev_out = ch2->out;
        bool prev_armed = ch2->armed;
        (void)pit_advance_channel(ch2, delta_us * 10U);
        board->timers[2] = ch2->count;
        if (ch2->out != prev_out || ch2->armed != prev_armed) {
            pit_sync_needed = true;
        }
    }

    /*
     * Interval timer: 82C54 Counter 1 clocked at 1 MHz (mode 2 rate generator)
     * physically cascaded into Counter 0 (OUT1 -> CLK0, mode 0) -> OUT0 -> timer1&2 (bit 1).
     * Counter 0 never advances when Counter 1 is disarmed.
     */
    Pit8254Channel *ch1 = &board->pit.ch[1];
    if (ch1->armed && ch1->gate) {
        bool prev_armed1 = ch1->armed;
        uint64_t c1_pulses = pit_advance_channel(ch1, delta_us);
        board->timers[1] = ch1->count;
        if (ch1->armed != prev_armed1) {
            pit_sync_needed = true;
        }
        Pit8254Channel *ch0 = &board->pit.ch[0];
        if (c1_pulses > 0U && ch0->armed && ch0->gate) {
            bool prev_out0 = ch0->out;
            bool prev_armed0 = ch0->armed;
            if (ch0->null_count) {
                ch0->count = ch0->reload;
                ch0->null_count = false;
                c1_pulses--;
            }
            if (c1_pulses > 0U) {
                (void)pit_advance_channel(ch0, c1_pulses);
            }
            board->timers[0] = ch0->count;
            if (ch0->out != prev_out0 || ch0->armed != prev_armed0) {
                pit_sync_needed = true;
            }
        }
    }

    /* Merlin C-Bus hardware interval timer (0x0A000001 / 0x0A000002) */
    if ((board->interval_timer_ctrl & 0x01U) != 0U && board->interval_timer_count > 0U) {
        if (delta_us >= (uint64_t)board->interval_timer_count) {
            board->interval_timer_count = 0U;
            board->timers[TIMER_IDX_IRQ] |= 0x04U;
            pit_sync_needed = true;
        } else {
            board->interval_timer_count -= (uint32_t)delta_us;
        }
    }

    if (pit_sync_needed) {
        pit_sync_mirror(board);
    }
    vme_bus_tick(board->vme, delta_us);
    merlin_refresh_irq_cache(board);
}

bool merlin_irq_asserted(const MerlinBoard *board) {
    if (board == NULL) {
        return false;
    }
    return (merlin_pending_irqs(board) & board->irq_ctrl.raw) != 0U;
}

bool merlin_high_prio_irq_asserted(const MerlinBoard *board) {
    if (board == NULL) {
        return false;
    }
    return (board->irq_active_cached & MERLIN_IRQ_HP_MASK) != 0U;
}

bool merlin_low_prio_irq_asserted(const MerlinBoard *board) {
    if (board == NULL) {
        return false;
    }
    return (board->irq_active_cached & MERLIN_IRQ_LP_MASK) != 0U;
}

/* -------------------------------------------------------------------------- *
 * MMIO Read / Write Dispatch                                                 *
 * -------------------------------------------------------------------------- */

IvoryStatus merlin_io_read(MerlinBoard *board, uint32_t pma, IvoryWord *out) {
    if (board == NULL || out == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Expansion Memory Boards #0-#2 (0x10000000..0x3FFFFFFF) are RAM, never MMIO */
    if (pma >= MERLIN_MEM_BOARD0_BASE_PMA && pma <= MERLIN_MEM_EXP_END_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    /* Secondary I/O Board 1 (0x50000000..0x5FFFFFFF) */
    if (pma >= MERLIN_IO_BOARD1_BASE_PMA && pma <= MERLIN_IO_BOARD1_END_PMA) {
        if (board->extra_io[0] == NULL) {
            return IVORY_ERR_BUS_FAULT;
        }
        IvoryStatus st = merlin_io_board_read(board->extra_io[0], pma,
                                              merlin_esdi_twiddle_ids(board), out);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Secondary I/O Board 2 (0x60000000..0x6FFFFFFF) */
    if (pma >= MERLIN_IO_BOARD2_BASE_PMA && pma <= MERLIN_IO_BOARD2_END_PMA) {
        if (board->extra_io[1] == NULL) {
            return IVORY_ERR_BUS_FAULT;
        }
        IvoryStatus st = merlin_io_board_read(board->extra_io[1], pma,
                                              merlin_esdi_twiddle_ids(board), out);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Merlin-II 82C54 Timers (0x08000000..0x08000003 ONLY; offsets 4..15 unmapped) */
    if (pma >= MERLIN_TIMER_BASE_PMA && pma <= (MERLIN_TIMER_BASE_PMA + 0x03U)) {
        uint32_t val = merlin_timer_read(board, pma - MERLIN_TIMER_BASE_PMA);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* MK48T02 NVRAM & TOD (0x09000000..0x090007FF) */
    if (pma >= MERLIN_NVRAM_BASE_PMA && pma < (MERLIN_NVRAM_BASE_PMA + MK48T02_SIZE_BYTES)) {
        uint32_t val = nvram_mk48t02_read(&board->nvram, pma - MERLIN_NVRAM_BASE_PMA);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* Merlin-II C-Bus Core Registers (0x0A000000..0x0A00000F) */
    if (pma >= MERLIN_LEDS_PMA && pma <= (MERLIN_LEDS_PMA + 0x0FU)) {
        uint32_t val = 0U;
        uint32_t reg = pma - MERLIN_LEDS_PMA;
        switch (reg) {
        case 0x0U:
            val = board->leds;
            break;
        case 0x1U:
            val = board->interval_timer_count;
            break;
        case 0x2U:
            val = board->interval_timer_ctrl;
            break;
        case 0x3U:
            val = board->audio_reg;
            break;
        case 0x4U:
            /*
             * Merlin-II On-Board Memory Cache Control Register (0x0A000004):
             * <1:0> MODE, <2> DIAGNOSTIC-MODE; <3> CLEAR-TAGS is write-only (reads 0).
             */
            val = board->cache_control & (MERLIN_CACHE_MODE_MASK | MERLIN_CACHE_DIAG_MODE_BIT);
            break;
        case 0x5U:
            *out = board->b_to_c_latch[board->proc_control.bits.quad_latch_select & 0x3U];
            return IVORY_OK;
        case 0x7U:
            *out = board->c_to_b_latch[board->proc_control.bits.quad_latch_select & 0x3U];
            return IVORY_OK;
        case 0x8U:
            val = board->vme_timeout;
            break;
        case 0x9U:
            val = board->vme_int_req_vec;
            break;
        case 0xAU:
            val = board->vme_ownership;
            break;
        case 0xBU:
            val = board->bbus_lock;
            break;
        case 0xCU:
            val = merlin_pending_irqs(board);
            break;
        default:
            val = 0U;
            break;
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* I/O Board 0 Ethernet MAC Address Mirror (0x41008000..0x41008005, bits <15:8>) */
    if (pma >= MERLIN_IO0_MAC_MIRROR_PMA && pma < (MERLIN_IO0_MAC_MIRROR_PMA + 6U)) {
        uint32_t idx = pma - MERLIN_IO0_MAC_MIRROR_PMA;
        uint32_t val = (uint32_t)board->io0_id_rom[16U + idx] << 8;
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* I/O Board 0 ESDI Cable Status, Control, DMA Ring, Interface & DP8466 Controller */
    if (pma >= MERLIN_IO_BOARD0_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA &&
        esdi_dp8466_is_mmio_offset(pma & UINT32_C(0x0FFFFFFF))) {
        if (board->esdi != NULL) {
            uint32_t val = esdi_dp8466_read(board->esdi, pma & UINT32_C(0x0FFFFFFF),
                                            merlin_esdi_twiddle_ids(board));
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
            merlin_refresh_irq_cache(board);
            return IVORY_OK;
        }
        if (pma == MERLIN_ESDI_CABLE_STATUS_PMA) {
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, board->esdi_cable_status);
            return IVORY_OK;
        }
        if (pma >= MERLIN_ESDI_DP8466_BASE_PMA &&
            pma < (MERLIN_ESDI_DP8466_BASE_PMA + MERLIN_ESDI_DP8466_REGS)) {
            uint32_t reg = pma - MERLIN_ESDI_DP8466_BASE_PMA;
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, board->esdi_dp8466[reg]);
            return IVORY_OK;
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        return IVORY_OK;
    }

    /*
     * I/O Board 0 Primary ID ROM (0x44016000..0x4401601F, #o10400260000, bits <15:8>)
     * shared at 0x44016000 <7:5> with Intel 82586 Ethernet Control Register
     * (82586-ethernet-driver.lisp:462-533,836,860).
     */
    if (pma >= MERLIN_IO0_ID_ROM_BASE_PMA &&
        pma < (MERLIN_IO0_ID_ROM_BASE_PMA + MERLIN_IO0_ID_ROM_SIZE)) {
        uint32_t idx = pma - MERLIN_IO0_ID_ROM_BASE_PMA;
        uint32_t val = ((uint32_t)board->io0_id_rom[idx] << 8) |
                       ((idx == 0U) ? ((uint32_t)board->eth.ctrl_bits & 0xE0U) : 0U);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* I/O Board 0 Video/Audio Control (0x4402C000 <4:0> + <31> vertical retrace) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        uint32_t ctrl = console_hw_read(&board->console, pma) &
                        (UINT32_C(0x80000000) | UINT32_C(0x1F));
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ctrl);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /*
     * Shared 8-bit I/O Board 0 polled read latch (0x44017000..0x44017FFF):
     *   - Read of 0x44017000 returns io0_polled_latch<7:0> and clears valid bit 8.
     *   - Read of 0x44017100..0x440173FF (DUSCC/DMAC) or 0x44017900..0x440179FF
     *     (WD33C93) returns the latched byte without re-triggering side effects
     *     when bit 8 is set; falls back to single-step read for legacy callers.
     */
    if (pma == MERLIN_DUSCC_WRITE_PMA) {
        uint32_t val = board->io0_polled_latch & 0xFFU;
        board->io0_polled_latch &= ~UINT32_C(0x100);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }
    if (pma >= MERLIN_DUSCC_READ_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU)) {
        uint32_t val;
        if ((board->io0_polled_latch & UINT32_C(0x100)) != 0U) {
            val = board->io0_polled_latch & 0xFFU;
            board->io0_polled_latch &= ~UINT32_C(0x100);
        } else {
            val = console_hw_read(&board->console, pma);
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }
    if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0xFFU)) {
        uint32_t val;
        if ((board->io0_polled_latch & UINT32_C(0x100)) != 0U) {
            val = board->io0_polled_latch & 0xFFU;
            board->io0_polled_latch &= ~UINT32_C(0x100);
        } else {
            val = scsi_wd33c93_read_port(&board->scsi, pma);
        }
        if (board->scsi.dma_pending || board->scsi.pending_disconnect) {
            board->dma_service_pending |= MERLIN_DMA_PENDING_SCSI;
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* I/O Board 0 Console / Serial / Video */
    if (merlin_is_console_pma(pma)) {
        uint32_t val = console_hw_read(&board->console, pma);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* I/O Board 0 WD33C93A SCSI */
    if (merlin_is_scsi_pma(pma)) {
        uint32_t val = scsi_wd33c93_read_port(&board->scsi, pma);
        if (board->scsi.dma_pending || board->scsi.pending_disconnect) {
            board->dma_service_pending |= MERLIN_DMA_PENDING_SCSI;
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* Merlin-II 1 MiB VME Slave Buffer (0x80000000..0x8003FFFF + shuffle aliases) */
    if (merlin_is_vme_slave_buf_pma(pma)) {
        return vme_bus_slave_buf_read(board->vme, pma, out);
    }

    /* Merlin-II Polled VMEbus & VIC068 (0x88000000..0x880002FF + 0x98/A8/B8_000080) */
    if (merlin_is_vme_polled_pma(pma)) {
        IvoryStatus st = vme_bus_polled_read(board->vme, pma, out);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Populated I/O Board 0 undecoded space (e.g., CRT alignment guard 0x47FFFF7F..0x47FFFFFF) */
    if (pma >= MERLIN_IO_BOARD0_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA) {
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        return IVORY_OK;
    }

    return IVORY_ERR_BUS_FAULT;
}

IvoryStatus merlin_io_write(MerlinBoard *board, uint32_t pma, IvoryWord val) {
    if (board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t data = val.q.pointer;

    /* Expansion Memory Boards #0-#2 (0x10000000..0x3FFFFFFF) are RAM, never MMIO */
    if (pma >= MERLIN_MEM_BOARD0_BASE_PMA && pma <= MERLIN_MEM_EXP_END_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    /* Secondary I/O Board 1 (0x50000000..0x5FFFFFFF) */
    if (pma >= MERLIN_IO_BOARD1_BASE_PMA && pma <= MERLIN_IO_BOARD1_END_PMA) {
        if (board->extra_io[0] == NULL) {
            return IVORY_ERR_BUS_FAULT;
        }
        board->mmio_activity_count++;
        IvoryStatus st = merlin_io_board_write(board->extra_io[0], pma,
                                               merlin_esdi_twiddle_ids(board), val);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Secondary I/O Board 2 (0x60000000..0x6FFFFFFF) */
    if (pma >= MERLIN_IO_BOARD2_BASE_PMA && pma <= MERLIN_IO_BOARD2_END_PMA) {
        if (board->extra_io[1] == NULL) {
            return IVORY_ERR_BUS_FAULT;
        }
        board->mmio_activity_count++;
        IvoryStatus st = merlin_io_board_write(board->extra_io[1], pma,
                                               merlin_esdi_twiddle_ids(board), val);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Merlin-II 82C54 Timers (0x08000000..0x08000003 ONLY; offsets 4..15 unmapped) */
    if (pma >= MERLIN_TIMER_BASE_PMA && pma <= (MERLIN_TIMER_BASE_PMA + 0x03U)) {
        merlin_timer_write(board, pma - MERLIN_TIMER_BASE_PMA, data);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* MK48T02 NVRAM & TOD (0x09000000..0x090007FF) */
    if (pma >= MERLIN_NVRAM_BASE_PMA && pma < (MERLIN_NVRAM_BASE_PMA + MK48T02_SIZE_BYTES)) {
        nvram_mk48t02_write(&board->nvram, pma - MERLIN_NVRAM_BASE_PMA, data);
        return IVORY_OK;
    }

    /* Merlin-II C-Bus Core Registers (0x0A000000..0x0A00000F) */
    if (pma >= MERLIN_LEDS_PMA && pma <= (MERLIN_LEDS_PMA + 0x0FU)) {
        uint32_t reg = pma - MERLIN_LEDS_PMA;
        switch (reg) {
        case 0x0U:
            board->leds = data;
            if ((data & UINT32_C(0x02)) != 0U) {
                board->run_light_seen_active = true;
            }
            break;
        case 0x1U:
            board->interval_timer_count = data;
            break;
        case 0x2U:
            board->interval_timer_ctrl = data;
            break;
        case 0x3U:
            board->audio_reg = data;
            break;
        case 0x4U:
            /*
             * Merlin-II On-Board Memory Cache Control Register (0x0A000004,
             * sysdef.lisp:2147-2163, itrap-dispatch.lisp:300-311):
             *   <1:0> MODE (0=reserved, 1=inst-only, 2=enabled, 3=disabled)
             *   <2>   DIAGNOSTIC-MODE
             *   <3>   CLEAR-TAGS (self-clearing write-only pulse; reads 0)
             */
            board->cache_control = data & (MERLIN_CACHE_MODE_MASK | MERLIN_CACHE_DIAG_MODE_BIT);
            break;
        case 0x6U:
            board->c_to_b_latch[board->proc_control.bits.quad_latch_select & 0x3U] = val;
            break;
        case 0x8U:
            /* Merlin-II ECO register (0x0A000008) is read-only to guest software */
            break;
        case 0x9U:
            board->vme_int_req_vec = data;
            break;
        case 0xAU:
            board->vme_ownership = data;
            break;
        case 0xBU:
            board->bbus_lock = data;
            break;
        case 0xCU:
            /* Writing 0x0A00000C updates the interrupt enable mask */
            board->irq_ctrl.raw = data;
            break;
        case 0xDU:
            board->pit.ch[0].out = false;
            board->pit.ch[2].out = false;
            board->timers[TIMER_IDX_IRQ] = 0U;
            board->pit.irq_pending = false;
            break;
        case 0xEU:
            board->vme_int_req_vec &= ~UINT32_C(0x80000000);
            break;
        case 0xFU:
            board->vme_int_req_vec |= UINT32_C(0x80000000);
            break;
        default:
            break;
        }
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* I/O Board 0 ESDI Cable Status, Control, DMA Ring, Interface & DP8466 Controller */
    if (pma >= MERLIN_IO_BOARD0_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA &&
        esdi_dp8466_is_mmio_offset(pma & UINT32_C(0x0FFFFFFF))) {
        board->mmio_activity_count++;
        if (board->esdi != NULL) {
            esdi_dp8466_write(board->esdi, pma & UINT32_C(0x0FFFFFFF), data,
                              merlin_esdi_twiddle_ids(board),
                              board->io_sram,
                              board->io_sram != NULL ? MERLIN_IO_SRAM_WORDS : 0U);
            merlin_refresh_irq_cache(board);
            return IVORY_OK;
        }
        if (pma == MERLIN_ESDI_CABLE_STATUS_PMA) {
            board->esdi_cable_status = data;
            return IVORY_OK;
        }
        if (pma >= MERLIN_ESDI_DP8466_BASE_PMA &&
            pma < (MERLIN_ESDI_DP8466_BASE_PMA + MERLIN_ESDI_DP8466_REGS)) {
            uint32_t reg = pma - MERLIN_ESDI_DP8466_BASE_PMA;
            uint8_t val8 = (uint8_t)(data & 0xFFU);
            board->esdi_dp8466[reg] = val8;
            if (reg == 0x11U) {
                if ((val8 & 0x01U) != 0U) {
                    board->esdi_dp8466[0x00U] = 0U;
                }
                if ((val8 & 0x40U) != 0U) {
                    board->esdi_dp8466[0x00U] |= 0x40U;
                }
            } else if (reg == 0x10U) {
                if (val8 == 0x03U) {
                    board->esdi_dp8466[0x00U] |= 0x02U;
                }
            }
            return IVORY_OK;
        }
        return IVORY_OK;
    }

    /*
     * I/O Board 0 Primary ID ROM (0x44016000..0x4401601F, read-only <15:8>)
     * and Intel 82586 Ethernet Control Register at 0x44016000 <7:5>
     * (82586-ethernet-driver.lisp:462-533,836,860).
     */
    if (pma == MERLIN_IO0_ID_ROM_BASE_PMA) {
        IvoryWord *io_sram = board->io_sram;
        board->mmio_activity_count++;
        eth_82586_write_ctrl(&board->eth, data, io_sram,
                             io_sram != NULL ? MERLIN_IO_SRAM_WORDS : 0U);
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }
    if (pma > MERLIN_IO0_ID_ROM_BASE_PMA &&
        pma < (MERLIN_IO0_ID_ROM_BASE_PMA + MERLIN_IO0_ID_ROM_SIZE)) {
        return IVORY_OK;
    }

    /* I/O Board 0 Video/Audio Control (0x4402C000 <4:0> only; does not touch 82586) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        board->io0_ctrl_latch = data & 0x1FU;
        board->mmio_activity_count++;
        console_hw_write(&board->console, pma, data);
        board->dma_service_pending |= MERLIN_DMA_PENDING_CONSOLE;
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* I/O Board 0 Console / Serial / Video */
    if (merlin_is_console_pma(pma)) {
        board->mmio_activity_count++;
        console_hw_write(&board->console, pma, data);
        if ((pma >= MERLIN_DUSCC_READ_PMA && pma <= (MERLIN_DUSCC_READ_PMA + 0xFFU)) ||
            (pma >= MERLIN_DMAC_READ_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU))) {
            /* Latch single side-effecting chip read for two-step polled read */
            board->io0_polled_latch = UINT32_C(0x100) | (board->console.duscc_poll_val & 0xFFU);
        } else if ((pma >= MERLIN_DUSCC_WRITE_PMA && pma <= (MERLIN_DUSCC_WRITE_PMA + 0xFFU)) ||
                   (pma >= MERLIN_DMAC_WRITE_PMA && pma <= (MERLIN_DMAC_WRITE_PMA + 0xFFU))) {
            board->io0_polled_latch = data & 0xFFU;
        }
        board->dma_service_pending |= MERLIN_DMA_PENDING_CONSOLE;
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* I/O Board 0 WD33C93A SCSI */
    if (merlin_is_scsi_pma(pma)) {
        board->mmio_activity_count++;
        if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0xFFU)) {
            scsi_wd33c93_write_port(&board->scsi, pma, data);
            uint32_t polled = scsi_wd33c93_read_port(&board->scsi, pma);
            board->io0_polled_latch = UINT32_C(0x100) | (polled & 0xFFU);
        } else {
            scsi_wd33c93_write_port(&board->scsi, pma, data);
            if (pma >= MERLIN_SCSI_POLL_WRITE_PMA && pma <= (MERLIN_SCSI_POLL_WRITE_PMA + 0xFFU)) {
                board->io0_polled_latch = data & 0xFFU;
            }
        }
        if (board->scsi.dma_pending || board->scsi.pending_disconnect) {
            board->dma_service_pending |= MERLIN_DMA_PENDING_SCSI;
        }
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }

    /* Merlin-II 1 MiB VME Slave Buffer (0x80000000..0x8003FFFF + shuffle aliases) */
    if (merlin_is_vme_slave_buf_pma(pma)) {
        return vme_bus_slave_buf_write(board->vme, pma, val);
    }

    /* Merlin-II Polled VMEbus & VIC068 (0x88000000..0x880002FF + 0x98/A8/B8_000080) */
    if (merlin_is_vme_polled_pma(pma)) {
        IvoryStatus st = vme_bus_polled_write(board->vme, pma, val);
        merlin_refresh_irq_cache(board);
        return st;
    }

    /* Populated I/O Board 0 undecoded space ACKs cleanly (writes ignored) */
    if (pma >= MERLIN_IO_BOARD0_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA) {
        return IVORY_OK;
    }

    return IVORY_ERR_BUS_FAULT;
}
