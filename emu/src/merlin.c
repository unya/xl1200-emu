/*
 * merlin.c — Merlin-II Motherboard Core, Timers, Interrupts & MMIO Dispatch
 *
 * Clean-room implementation derived from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - docs/hardware-reference/04-merlin-ii-core-and-vmebus.md
 *   - genera-original/sys.sct/i-sys/{io-register-definitions.lisp,
 *     interrupts.lisp,merlin-scsi-hardware.lisp,vme-defs.lisp}
 */

#include "ivory_emu.h"

#include <string.h>

/*
 * 82C54 Programmable Interval Timer state indices inside board->timers[16]
 *   timers[0..2]  : current count for Counter 0, 1, 2
 *   timers[3]     : last 82C54 control word
 *   timers[4]     : armed bitmask (bit 0=c0, bit 1=c1, bit 2=c2)
 *   timers[5]     : two-byte load phase (MSB pending bitmask: bit 0..2)
 *   timers[6..8]  : reload / initial count for Counter 0, 1, 2
 *   timers[9]     : latched timer IRQ pending bits (bit 0=timer0/c2, bit 1=timer1&2/c0+c1)
 *   timers[10..12]: latched read values for Counter 0, 1, 2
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
#define MERLIN_IO0_ID_ROM_BASE   UINT32_C(0x44016000) /* #o10400260000 Primary I/O Board 0 ID ROM (32 bytes, <15:8>) */
#define MERLIN_IO0_ID_ROM_SIZE   UINT32_C(32)
#define MERLIN_SCSI_MMIO_END     UINT32_C(0x4401B8FF)
#define MERLIN_BOARD1_END        UINT32_C(0x5FFFFFFF)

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

    /* I/O Board 0 SCSI & Serial */
    if (board->scsi.irq_pending) {
        pending.bits.scsi_controller = 1U;
    }
    if (board->console.irq_pending) {
        pending.bits.serial_scc = 1U;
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
           !(pma >= MERLIN_IO0_ID_ROM_BASE && pma < (MERLIN_IO0_ID_ROM_BASE + MERLIN_IO0_ID_ROM_SIZE)) &&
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

static uint32_t merlin_timer_read(MerlinBoard *board, uint32_t offset) {
    if (offset < 3U) {
        return board->timers[offset];
    }
    return board->timers[offset];
}

static void merlin_timer_write(MerlinBoard *board, uint32_t offset, uint32_t value) {
    uint32_t val8 = value & 0xFFU;

    if (offset == 3U) {
        uint32_t ch = (val8 >> 6) & 0x03U;
        uint32_t rw = (val8 >> 4) & 0x03U;
        board->timers[TIMER_IDX_CTRL] = val8;
        if (ch < 3U) {
            if (rw == 0U) {
                board->timers[TIMER_IDX_LATCH(ch)] = board->timers[ch];
            } else {
                board->timers[TIMER_IDX_PHASE] &= ~(1U << ch);
                board->timers[TIMER_IDX_ARMED] &= ~(1U << ch);
                if (ch == 2U) {
                    board->timers[TIMER_IDX_IRQ] &= ~0x01U;
                } else {
                    board->timers[TIMER_IDX_IRQ] &= ~0x02U;
                }
            }
        }
        return;
    }

    if (offset < 3U) {
        uint32_t ch = offset;
        uint32_t bit = 1U << ch;
        if ((board->timers[TIMER_IDX_PHASE] & bit) == 0U) {
            /* LSB write */
            board->timers[TIMER_IDX_RELOAD(ch)] =
                (board->timers[TIMER_IDX_RELOAD(ch)] & 0xFF00U) | val8;
            board->timers[TIMER_IDX_PHASE] |= bit;
        } else {
            /* MSB write arms the counter */
            uint32_t count = (board->timers[TIMER_IDX_RELOAD(ch)] & 0x00FFU) | (val8 << 8);
            if (count == 0U) {
                count = 0x10000U;
            }
            board->timers[TIMER_IDX_RELOAD(ch)] = count;
            board->timers[ch] = count;
            board->timers[TIMER_IDX_PHASE] &= ~bit;
            board->timers[TIMER_IDX_ARMED] |= bit;
        }
        return;
    }

    board->timers[offset] = value;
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
    rom[16] = 0x02U; /* 6-byte Ethernet MAC matching nvram_mk48t02.c */
    rom[17] = 0x00U;
    rom[18] = 0x12U;
    rom[19] = 0x00U;
    rom[20] = 0x00U;
    rom[21] = 0x01U;
    rom[22] = 0x00U; /* :monitor-type Philips */

    uint32_t sum = 0U;
    for (uint32_t idx = 0U; idx < 28U; idx++) {
        uint32_t b = rom[idx];
        uint32_t rot = idx & 7U;
        uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
        sum = (sum + r) & 0xFFU;
    }
    rom[28] = (uint8_t)sum; /* #o34 rotated-byte checksum (0xA9) */
    rom[29] = 28U;          /* #o35 :n-checksummed-locs (0x1C) */
    rom[30] = 0x00U;        /* #o36 :checkwords-2 #o000 */
    rom[31] = 0xFFU;        /* #o37 :checkwords-2 #o377 */
}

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

    merlin_init_io0_id_rom(board->io0_id_rom);
    nvram_mk48t02_init(&board->nvram, NULL);
    scsi_wd33c93_init(&board->scsi);
    console_hw_init(&board->console, headless);

    merlin_reset(board);
}

void merlin_reset(MerlinBoard *board) {
    if (board == NULL) {
        return;
    }

    board->leds = 0U;
    memset(board->timers, 0, sizeof(board->timers));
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
}

void merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us) {
    if (board == NULL) {
        return;
    }

    if (cpu != NULL && cpu->mem != NULL && cpu->mem->io_sram != NULL) {
        console_hw_service_dma(&board->console, cpu->mem->io_sram, MERLIN_IO_SRAM_WORDS);
        scsi_wd33c93_service_dma(&board->scsi, cpu->mem->io_sram, MERLIN_IO_SRAM_WORDS);
    }

    if (delta_us == 0U) {
        return;
    }

    /* Periodic timer: 82C54 Counter 2 -> %%merlin-interrupt-timer0 (bit 0) */
    if ((board->timers[TIMER_IDX_ARMED] & 0x04U) != 0U) {
        uint64_t rem = board->timers[2];
        if (delta_us >= rem) {
            board->timers[2] = 0U;
            board->timers[TIMER_IDX_ARMED] &= ~0x04U;
            board->timers[TIMER_IDX_IRQ] |= 0x01U;
        } else {
            board->timers[2] = (uint32_t)(rem - delta_us);
        }
    }

    /* Interval timer: 82C54 Counter 1 cascaded into Counter 0 -> timer1&2 (bit 1) */
    if ((board->timers[TIMER_IDX_ARMED] & 0x03U) == 0x03U) {
        uint64_t c1_rem = board->timers[1];
        uint64_t c1_reload = board->timers[TIMER_IDX_RELOAD(1)];
        if (c1_reload == 0U) {
            c1_reload = 1U;
        }
        if (delta_us < c1_rem) {
            board->timers[1] = (uint32_t)(c1_rem - delta_us);
        } else {
            uint64_t after_first = delta_us - c1_rem;
            uint64_t c0_decrements = 1U + (after_first / c1_reload);
            uint64_t c1_mod = after_first % c1_reload;
            board->timers[1] = (uint32_t)(c1_reload - c1_mod);

            if (c0_decrements >= board->timers[0]) {
                board->timers[0] = 0U;
                board->timers[TIMER_IDX_ARMED] &= ~0x03U;
                board->timers[TIMER_IDX_IRQ] |= 0x02U;
            } else {
                board->timers[0] -= (uint32_t)c0_decrements;
            }
        }
    } else if ((board->timers[TIMER_IDX_ARMED] & 0x01U) != 0U) {
        uint64_t rem = board->timers[0];
        if (delta_us >= rem) {
            board->timers[0] = 0U;
            board->timers[TIMER_IDX_ARMED] &= ~0x01U;
            board->timers[TIMER_IDX_IRQ] |= 0x02U;
        } else {
            board->timers[0] = (uint32_t)(rem - delta_us);
        }
    }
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

    /* I/O Board 0 Primary ID ROM (0x44016000..0x4401601F, #o10400260000, bits <15:8>) */
    if (pma >= MERLIN_IO0_ID_ROM_BASE && pma < (MERLIN_IO0_ID_ROM_BASE + MERLIN_IO0_ID_ROM_SIZE)) {
        uint32_t idx = pma - MERLIN_IO0_ID_ROM_BASE;
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)board->io0_id_rom[idx] << 8);
        return IVORY_OK;
    }

    /* I/O Board 0 Video/Audio/Ethernet Control (0x4402C000 <7:0>) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        uint32_t ctrl = (console_hw_read(&board->console, pma) & 0x1FU) |
                        (board->io0_ctrl_latch & 0xE0U);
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

    /* I/O Board 0 Primary ID ROM (0x44016000..0x4401601F, read-only) */
    if (pma >= MERLIN_IO0_ID_ROM_BASE && pma < (MERLIN_IO0_ID_ROM_BASE + MERLIN_IO0_ID_ROM_SIZE)) {
        return IVORY_OK;
    }

    /* I/O Board 0 Video/Audio/Ethernet Control (0x4402C000 <7:0>) */
    if (pma == MERLIN_VIDEO_CTRL_PMA) {
        board->io0_ctrl_latch = data & 0xFFU;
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
