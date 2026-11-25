/*
 * merlin.c — Merlin-II Motherboard Core, 82C54 Timers, Interrupts & MMIO Dispatch
 *
 * Clean-room implementation derived from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - docs/hardware-reference/04-merlin-ii-core-and-vmebus.md
 *   - genera-original/sys.sct/i-sys/{io-register-definitions.lisp,
 *     interrupts.lisp,i-clocks.lisp,merlin-scsi-hardware.lisp,vme-defs.lisp}
 */

#include "ivory_emu.h"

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

#define MERLIN_ECO_DEFAULT       UINT32_C(0x0FF4FF11) /* Main=1, Mem0=1, IO0=4 (upgraded XL1200); IO1/IO2=0xF absent */
#define MERLIN_IRQ_HP_MASK       UINT32_C(0x4FF7FF0D) /* High-priority sequence break sources (interrupts.lisp:1236) */
#define MERLIN_IRQ_LP_MASK       UINT32_C(0x00000002) /* Low-priority sequence break source (timer1&2 bit 1) */
#define MERLIN_SCSI_MMIO_END     UINT32_C(0x4401B8FF)
#define MERLIN_BOARD1_END        UINT32_C(0x5FFFFFFF)
#define MERLIN_NVRAM_MAC_OFFSET  0x20U

/*
 * Lightweight non-owning cache mapping active MerlinBoard* -> io_sram so
 * synchronous MERLIN_IO0_ID_ROM_BASE_PMA (0x44016000) writes can pulse Intel
 * 82586 Channel Attention immediately without altering merlin_io_write()'s signature.
 */
#define MERLIN_SRAM_CACHE_CAP 8U
typedef struct MerlinSramBinding {
    const MerlinBoard *board;
    IvoryWord         *io_sram;
} MerlinSramBinding;

static MerlinSramBinding g_sram_cache[MERLIN_SRAM_CACHE_CAP];

static void merlin_bind_io_sram(const MerlinBoard *board, IvoryWord *io_sram) {
    if (board == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < MERLIN_SRAM_CACHE_CAP; i++) {
        if (g_sram_cache[i].board == board) {
            g_sram_cache[i].io_sram = io_sram;
            return;
        }
    }
    if (io_sram == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < MERLIN_SRAM_CACHE_CAP; i++) {
        if (g_sram_cache[i].board == NULL || g_sram_cache[i].io_sram == NULL) {
            g_sram_cache[i].board = board;
            g_sram_cache[i].io_sram = io_sram;
            return;
        }
    }
    g_sram_cache[0].board = board;
    g_sram_cache[0].io_sram = io_sram;
}

static IvoryWord *merlin_lookup_io_sram(const MerlinBoard *board) {
    if (board == NULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < MERLIN_SRAM_CACHE_CAP; i++) {
        if (g_sram_cache[i].board == board) {
            return g_sram_cache[i].io_sram;
        }
    }
    return NULL;
}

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

static uint32_t pit_effective_count(uint16_t raw, bool bcd) {
    if (bcd) {
        uint32_t v = pit_bcd_to_bin(raw);
        return (v == 0U) ? 10000U : v;
    }
    return (raw == 0U) ? 65536U : (uint32_t)raw;
}

static uint16_t pit_encode_count(uint32_t val, bool bcd) {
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
    board->pit.irq_pending = ((board->timers[TIMER_IDX_IRQ] & 0x03U) != 0U);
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
    uint32_t rel = pit_effective_count(ch->reload, ch->bcd);

    switch (ch->mode) {
    case 0U: /* Interrupt on Terminal Count (one-shot; OUT 0 -> 1 on TC) */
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
        if (rel < 1U) {
            rel = 1U;
        }
        if (ticks < cur) {
            uint32_t next = cur - (uint32_t)ticks;
            ch->count = pit_encode_count(next, ch->bcd);
            ch->out = (next != 1U);
            return 0U;
        } else {
            uint64_t after_first = ticks - cur;
            uint64_t pulses = 1U + (after_first / rel);
            uint32_t rem = rel - (uint32_t)(after_first % rel);
            ch->count = pit_encode_count(rem, ch->bcd);
            ch->out = (rem != 1U);
            return pulses;
        }

    case 3U: /* Square Wave Generator (periodic; OUT HIGH first half, LOW second half) */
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

    default:
        return 0U;
    }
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
    return board->timers[offset];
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
             * Per interrupts.lisp:1537-1635:
             * - Counter 2 drives periodic timer0 IRQ (bit 0).
             * - Counter 0 (cascaded from Counter 1) drives interval timer1&2 IRQ (bit 1).
             * - Writing Counter 1's Mode 2->0->2 priming sequence primes Counter 0's
             *   CLK edge without corrupting Counter 0's loaded count or armed state.
             */
            if (sc == 2U) {
                board->timers[TIMER_IDX_IRQ] &= ~0x01U;
            } else if (sc == 0U) {
                board->timers[TIMER_IDX_IRQ] &= ~0x02U;
            } else if (sc == 1U && mode == 0U && !board->pit.ch[0].armed) {
                board->timers[TIMER_IDX_IRQ] &= ~0x02U;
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
            ch->null_count = false;
            ch->armed = true;
            ch->out = (ch->mode != 0U);
        }
        pit_sync_mirror(board);
        return;
    }

    board->timers[offset] = value;
}

/* -------------------------------------------------------------------------- *
 * Interrupt Aggregation & Address Classifiers                                *
 * -------------------------------------------------------------------------- */

static uint32_t merlin_pending_irqs(const MerlinBoard *board) {
    MerlinInterruptControlReg pending;
    pending.raw = 0U;

    /* Timer0 = periodic (82C54 counter 2); Timer1&2 = interval (82C54 counters 0&1) */
    if ((board->timers[TIMER_IDX_IRQ] & 0x01U) != 0U) {
        pending.bits.timer0 = 1U;
    }
    if ((board->timers[TIMER_IDX_IRQ] & 0x02U) != 0U) {
        pending.bits.timer1_2 = 1U;
    }

    /* VME / VIC068 / Host doorbell */
    if ((board->vme_int_req_vec & UINT32_C(0x80000000)) != 0U) {
        pending.bits.vme_hp = 1U;
    }

    /* I/O Board 0 SCSI, Serial (SCC <16> / DMAC <17>), and Intel 82586 Ethernet (<18>) */
    if (board->scsi.irq_pending) {
        pending.bits.scsi_controller = 1U;
    }
    if (board->console.scc_irq_pending ||
        (board->console.irq_pending && !board->console.dmac_irq_pending)) {
        pending.bits.serial_scc = 1U;
    }
    if (board->console.dmac_irq_pending) {
        pending.bits.serial_dmac = 1U;
    }
    if (eth_82586_irq_pending(&board->eth)) {
        pending.bits.net_controller = 1U;
    }

    return pending.raw;
}

static bool merlin_is_console_pma(uint32_t pma) {
    return (pma == MERLIN_SERIAL_CTRL_PMA) ||
           (pma >= MERLIN_DUSCC_WRITE_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU)) ||
           (pma == MERLIN_VIDEO_VPOS_PMA) ||
           (pma == MERLIN_VIDEO_CTRL_PMA) ||
           (pma == MERLIN_VIDEO_8158_DATA_PMA) ||
           (pma == MERLIN_VIDEO_8158_CTRL_PMA);
}

static bool merlin_is_scsi_pma(uint32_t pma) {
    return (pma >= MERLIN_SCSI_CTRL_PMA && pma <= MERLIN_SCSI_MMIO_END) &&
           !(pma >= MERLIN_IO0_ID_ROM_BASE_PMA &&
             pma < (MERLIN_IO0_ID_ROM_BASE_PMA + MERLIN_IO0_ID_ROM_SIZE)) &&
           !(pma >= MERLIN_DUSCC_WRITE_PMA && pma <= (MERLIN_DMAC_READ_PMA + 0xFFU));
}

static uint32_t *merlin_vic068_slot(MerlinBoard *board, uint32_t pma) {
    if (pma >= MERLIN_VIC068_BASE_PMA && pma <= (MERLIN_VIC068_BASE_PMA + 0x7FU)) {
        return &board->vic068[pma - MERLIN_VIC068_BASE_PMA];
    }
    if (pma >= (MERLIN_VIC068_BASE_PMA + 0x80U) && pma <= (MERLIN_VIC068_BASE_PMA + 0x1FFU)) {
        uint32_t idx = 0xA0U + ((pma - MERLIN_VIC068_BASE_PMA) >> 3);
        return &board->vic068[idx];
    }
    if (pma >= (MERLIN_VIC068_BASE_PMA + 0x200U) && pma <= (MERLIN_VIC068_BASE_PMA + 0x27FU)) {
        return &board->vic068[pma - (MERLIN_VIC068_BASE_PMA + 0x200U)];
    }
    if (pma >= (MERLIN_VIC068_BASE_PMA + 0x280U) && pma <= (MERLIN_VIC068_BASE_PMA + 0x2FFU)) {
        uint32_t idx = 0x80U + ((pma - (MERLIN_VIC068_BASE_PMA + 0x280U)) & 0x1FU);
        return &board->vic068[idx];
    }
    if (pma >= MERLIN_VME_CTL0_BASE_PMA && pma <= (MERLIN_VME_CTL0_BASE_PMA + 0x0FU)) {
        return &board->vic068[0xE0U + (pma - MERLIN_VME_CTL0_BASE_PMA)];
    }
    if (pma >= MERLIN_VME_CTL1_BASE_PMA && pma <= (MERLIN_VME_CTL1_BASE_PMA + 0x0FU)) {
        return &board->vic068[0xF0U + (pma - MERLIN_VME_CTL1_BASE_PMA)];
    }
    return NULL;
}

/* -------------------------------------------------------------------------- *
 * Primary I/O Board 0 ID ROM                                                 *
 * -------------------------------------------------------------------------- */

static void merlin_recompute_io0_id_checksum(uint8_t rom[32]) {
    uint32_t sum = 0U;
    for (uint32_t idx = 0U; idx < 28U; idx++) {
        uint32_t b = rom[idx];
        uint32_t rot = idx & 7U;
        uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
        sum = (sum + r) & 0xFFU;
    }
    rom[28] = (uint8_t)sum; /* #o34 rotated-byte checksum */
}

static void merlin_init_io0_id_rom(uint8_t rom[32]) {
    memset(rom, 0, 32U);
    rom[0]  = 0xAAU; /* :checkwords-1 #o252 */
    rom[1]  = 0x55U; /* :checkwords-1 #o125 */
    rom[2]  = 0x01U; /* :id-type */
    rom[3]  = 0x62U; /* part number 170082 (0x00029862) LE */
    rom[4]  = 0x98U;
    rom[5]  = 0x02U;
    rom[6]  = 0x00U;
    rom[7]  = 0xB0U; /* serial number 1200 (0x000004B0) LE */
    rom[8]  = 0x04U;
    rom[9]  = 0x00U;
    rom[10] = 0x00U;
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
    rom[21] = 0x01U;
    rom[22] = 0x00U; /* :monitor-type Philips */

    merlin_recompute_io0_id_checksum(rom);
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
    merlin_bind_io_sram(board, NULL);

    board->proc_config.bits.board_eco_jumper = 0x1U;
    board->proc_config.bits.board_revision   = 0x2U;
    board->proc_config.bits.clock_period_code = 0x1U;
    board->proc_config.bits.console_present_l = headless ? 1U : 0U;
    board->proc_config.bits.vme_syscon       = 1U;

    board->proc_control.bits.run_light         = 1U;
    board->proc_control.bits.fast_clock_enable = 1U;

    merlin_init_io0_id_rom(board->io0_id_rom);
    nvram_mk48t02_init(&board->nvram, &board->io0_id_rom[16]);
    scsi_wd33c93_init(&board->scsi);
    console_hw_init(&board->console, headless);
    eth_82586_init(&board->eth, &board->io0_id_rom[16]);

    merlin_reset(board);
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

    board->interval_timer_count = 0U;
    board->interval_timer_ctrl = 0U;
    board->audio_reg = 0U;
    memset(board->b_to_c_latch, 0, sizeof(board->b_to_c_latch));
    memset(board->c_to_b_latch, 0, sizeof(board->c_to_b_latch));

    board->vme_timeout = MERLIN_ECO_DEFAULT;
    board->vme_int_req_vec = 0U;
    board->vme_ownership = 0U;
    board->bbus_lock = 0U;
    board->irq_ctrl.raw = 0U;

    scsi_wd33c93_reset(&board->scsi);
    console_hw_reset(&board->console);
    eth_82586_reset(&board->eth);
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
    merlin_recompute_io0_id_checksum(board->io0_id_rom);
    eth_82586_set_mac(&board->eth, mac);
}

void merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us) {
    if (board == NULL) {
        return;
    }

    if (cpu != NULL && cpu->mem != NULL && cpu->mem->io_sram != NULL) {
        static uint32_t eth_rx_poll_div = 0U;
        IvoryWord *io_sram = cpu->mem->io_sram;
        merlin_bind_io_sram(board, io_sram);
        console_hw_service_dma(&board->console, io_sram, MERLIN_IO_SRAM_WORDS);
        scsi_wd33c93_service_dma(&board->scsi, io_sram, MERLIN_IO_SRAM_WORDS);
        if (delta_us >= 2U || (delta_us == 1U && (++eth_rx_poll_div & 0xFFU) == 0U)) {
            eth_82586_poll_rx(&board->eth, io_sram, MERLIN_IO_SRAM_WORDS);
        }
    }

    if (delta_us == 0U) {
        return;
    }

    /* Advance Ivory Rev 4 microsecond clock register */
    if (cpu != NULL) {
        cpu->microsecond_clock += (uint32_t)delta_us;
    }

    /*
     * Periodic timer: 82C54 Counter 2 clocked at 10 MHz (interrupts.lisp:1526-1528)
     * -> %%merlin-interrupt-timer0 (bit 0, high-priority sequence break)
     */
    if (pit_advance_channel(&board->pit.ch[2], delta_us * 10U) > 0U) {
        board->timers[TIMER_IDX_IRQ] |= 0x01U;
    }

    /*
     * Interval timer: 82C54 Counter 1 clocked at 1 MHz (mode 2 rate generator)
     * cascaded into Counter 0 (mode 0) -> %%merlin-interrupt-timer1&2 (bit 1)
     */
    if (board->pit.ch[1].armed) {
        uint64_t c1_pulses = pit_advance_channel(&board->pit.ch[1], delta_us);
        if (c1_pulses > 0U && board->pit.ch[0].armed) {
            if (pit_advance_channel(&board->pit.ch[0], c1_pulses) > 0U) {
                board->timers[TIMER_IDX_IRQ] |= 0x02U;
            }
        }
    } else if (board->pit.ch[0].armed) {
        if (pit_advance_channel(&board->pit.ch[0], delta_us) > 0U) {
            board->timers[TIMER_IDX_IRQ] |= 0x02U;
        }
    }

    /* Merlin C-Bus hardware interval timer (0x0A000001 / 0x0A000002) */
    if ((board->interval_timer_ctrl & 0x01U) != 0U && board->interval_timer_count > 0U) {
        if (delta_us >= (uint64_t)board->interval_timer_count) {
            board->interval_timer_count = 0U;
            board->timers[TIMER_IDX_IRQ] |= 0x02U;
        } else {
            board->interval_timer_count -= (uint32_t)delta_us;
        }
    }

    pit_sync_mirror(board);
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
    return ((merlin_pending_irqs(board) & board->irq_ctrl.raw) & MERLIN_IRQ_HP_MASK) != 0U;
}

bool merlin_low_prio_irq_asserted(const MerlinBoard *board) {
    if (board == NULL) {
        return false;
    }
    return ((merlin_pending_irqs(board) & board->irq_ctrl.raw) & MERLIN_IRQ_LP_MASK) != 0U;
}

/* -------------------------------------------------------------------------- *
 * MMIO Read / Write Dispatch                                                 *
 * -------------------------------------------------------------------------- */

IvoryStatus merlin_io_read(MerlinBoard *board, uint32_t pma, IvoryWord *out) {
    if (board == NULL || out == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Unpopulated I/O Board 1 */
    if (pma >= MERLIN_IO_BOARD1_BASE_PMA && pma <= MERLIN_BOARD1_END) {
        return IVORY_ERR_BUS_FAULT;
    }

    /* Merlin-II 82C54 Timers (0x08000000..0x0800000F) */
    if (pma >= MERLIN_TIMER_BASE_PMA && pma <= (MERLIN_TIMER_BASE_PMA + 0x0FU)) {
        uint32_t val = merlin_timer_read(board, pma - MERLIN_TIMER_BASE_PMA);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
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

    /* I/O Board 0 ESDI Cable Status & DP8466 Controller */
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

    /* I/O Board 0 Video/Audio Control (0x4402C000 <4:0>) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        uint32_t ctrl = console_hw_read(&board->console, pma) & 0x1FU;
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ctrl);
        return IVORY_OK;
    }

    /* I/O Board 0 Console / Serial / Video */
    if (merlin_is_console_pma(pma)) {
        uint32_t val = console_hw_read(&board->console, pma);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* I/O Board 0 WD33C93A SCSI */
    if (merlin_is_scsi_pma(pma)) {
        uint32_t val = scsi_wd33c93_read_port(&board->scsi, pma);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* VIC068 & VMEbus registers */
    {
        uint32_t *slot = merlin_vic068_slot(board, pma);
        if (slot != NULL) {
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, *slot);
            return IVORY_OK;
        }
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

    /* Unpopulated I/O Board 1 */
    if (pma >= MERLIN_IO_BOARD1_BASE_PMA && pma <= MERLIN_BOARD1_END) {
        return IVORY_ERR_BUS_FAULT;
    }

    /* Merlin-II 82C54 Timers (0x08000000..0x0800000F) */
    if (pma >= MERLIN_TIMER_BASE_PMA && pma <= (MERLIN_TIMER_BASE_PMA + 0x0FU)) {
        merlin_timer_write(board, pma - MERLIN_TIMER_BASE_PMA, data);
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
            board->b_to_c_latch[board->proc_control.bits.quad_latch_select & 0x3U] = val;
            break;
        case 0x6U:
            board->c_to_b_latch[board->proc_control.bits.quad_latch_select & 0x3U] = val;
            break;
        case 0x8U:
            board->vme_timeout = data;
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
            board->timers[TIMER_IDX_IRQ] &= ~0x03U;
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
        return IVORY_OK;
    }

    /* I/O Board 0 ESDI Cable Status & DP8466 Controller */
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

    /*
     * I/O Board 0 Primary ID ROM (0x44016000..0x4401601F, read-only <15:8>)
     * and Intel 82586 Ethernet Control Register at 0x44016000 <7:5>
     * (82586-ethernet-driver.lisp:462-533,836,860).
     */
    if (pma == MERLIN_IO0_ID_ROM_BASE_PMA) {
        IvoryWord *io_sram = merlin_lookup_io_sram(board);
        eth_82586_write_ctrl(&board->eth, data, io_sram,
                             io_sram != NULL ? MERLIN_IO_SRAM_WORDS : 0U);
        return IVORY_OK;
    }
    if (pma > MERLIN_IO0_ID_ROM_BASE_PMA &&
        pma < (MERLIN_IO0_ID_ROM_BASE_PMA + MERLIN_IO0_ID_ROM_SIZE)) {
        return IVORY_OK;
    }

    /* I/O Board 0 Video/Audio Control (0x4402C000 <4:0> only; does not touch 82586) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        board->io0_ctrl_latch = data & 0x1FU;
        console_hw_write(&board->console, pma, data);
        return IVORY_OK;
    }

    /* I/O Board 0 Console / Serial / Video */
    if (merlin_is_console_pma(pma)) {
        console_hw_write(&board->console, pma, data);
        return IVORY_OK;
    }

    /* I/O Board 0 WD33C93A SCSI */
    if (merlin_is_scsi_pma(pma)) {
        scsi_wd33c93_write_port(&board->scsi, pma, data);
        return IVORY_OK;
    }

    /* VIC068 & VMEbus registers */
    {
        uint32_t *slot = merlin_vic068_slot(board, pma);
        if (slot != NULL) {
            *slot = data;
            return IVORY_OK;
        }
    }

    /* Populated I/O Board 0 undecoded space ACKs cleanly (writes ignored) */
    if (pma >= MERLIN_IO_BOARD0_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA) {
        return IVORY_OK;
    }

    return IVORY_ERR_BUS_FAULT;
}
