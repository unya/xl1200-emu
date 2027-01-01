/*
 * SPDX-License-Identifier: MIT
 *
 * merlin_io_board.c — Secondary Merlin-II I/O Boards (Slots 1 & 2) & Board-Level Attach APIs
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - genera-original/sys.sct/i-sys/{configuration.lisp,interrupts.lisp,io-register-definitions.lisp}
 *   - genera-original/sys.sct/storage/merlin-esdi-disk-driver.lisp
 *
 * Slot 1 (0x50000000..0x5FFFFFFF, extra_io[0]):
 *   64 KW SRAM, 32-byte ID ROM + MAC mirror, WD33C93A SCSI #1 (IRQs <20:23>),
 *   DP8466 ESDI #1 (IRQs <24:27>), Intel 82586 Ethernet #1 (IRQ <30>), ECO <23:20>=5.
 * Slot 2 (0x60000000..0x6FFFFFFF, extra_io[1]):
 *   64 KW SRAM, 32-byte ID ROM + MAC mirror, Intel 82586 Ethernet #2 (IRQ <19>).
 *
 * Zero writable .data/.bss globals; all state lives in heap-allocated MerlinIoBoard.
 */

#include "ivory_emu.h"
#include "block_overlay.h"

#include <stdlib.h>
#include <string.h>

#define IO_OFF_MAC_MIRROR    UINT32_C(0x01008000)
#define IO_OFF_SERIAL_CTRL   UINT32_C(0x04014800)
#define IO_OFF_SCSI_CTRL     UINT32_C(0x04015000)
#define IO_OFF_ID_ROM_BASE   UINT32_C(0x04016000)
#define IO_OFF_SERIAL_BASE   UINT32_C(0x04017000)
#define IO_OFF_SERIAL_END    UINT32_C(0x040173FF)
#define IO_OFF_SCSI_POLL_W   UINT32_C(0x04017800)
#define IO_OFF_SCSI_POLL_R   UINT32_C(0x04017900)
#define IO_OFF_SCSI_START_W  UINT32_C(0x0401A000)
#define IO_OFF_SCSI_MMIO_END UINT32_C(0x0401B8FF)

struct MerlinIoBoard {
    uint8_t      slot; /* 1 or 2 */
    bool         has_scsi;
    bool         has_esdi;
    uint8_t      id_rom[MERLIN_IO0_ID_ROM_SIZE];
    uint32_t     polled_latch;
    uint32_t     eth_rx_poll_div;
    uint32_t     serial_poll_accum_us;
    IvoryWord   *io_sram;
    Eth82586     eth;
    Wd33c93Scsi  scsi;
    MerlinEsdi  *esdi;
    Xl1200Console            serial;
    Xl1200SerialExtCallbacks serial_ext_cb;
    void                    *serial_ext;
    Xl1200ConsoleExtHost     serial_ext_host;
};

static bool io_is_serial_offset(uint32_t off) {
    return (off == IO_OFF_SERIAL_CTRL) ||
           (off >= IO_OFF_SERIAL_BASE && off <= IO_OFF_SERIAL_END);
}

static bool io_is_scsi_offset(uint32_t off) {
    return (off == IO_OFF_SCSI_CTRL) ||
           (off >= IO_OFF_SCSI_POLL_W && off <= (IO_OFF_SCSI_POLL_R + 0xFFU)) ||
           (off >= IO_OFF_SCSI_START_W && off <= IO_OFF_SCSI_MMIO_END);
}

static bool io_serial_needs_dma(const Xl1200Console *con) {
    if ((con->dmac_regs[0x08] & 0x04U) != 0U) {
        return false;
    }
    uint8_t mask = con->dmac_mask & 0x0FU;
    if (mask == 0x0FU) {
        return false;
    }
    if ((mask & 0x0AU) != 0x0AU) {
        return true; /* TX Ch.1 or Ch.3 unmasked */
    }
    if (((mask & 0x01U) == 0U && con->rx_head != con->rx_tail) ||
        ((mask & 0x04U) == 0U && con->ch_b_rx_head != con->ch_b_rx_tail)) {
        return true;
    }
    return false;
}

static MerlinIoBoard *merlin_io_board_create(uint8_t slot) {
    if (slot != 1U && slot != 2U) {
        return NULL;
    }
    MerlinIoBoard *io = (MerlinIoBoard *)calloc(1U, sizeof(MerlinIoBoard));
    if (io == NULL) {
        return NULL;
    }
    io->io_sram = (IvoryWord *)calloc(MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    if (io->io_sram == NULL) {
        free(io);
        return NULL;
    }
    io->slot = slot;
    io->has_scsi = (slot == 1U);
    io->has_esdi = (slot == 1U);

    merlin_build_id_rom(io->id_rom, slot);
    eth_82586_init(&io->eth, &io->id_rom[16]);
    console_hw_init(&io->serial, true);
    io->serial_ext_host.ext_cb = &io->serial_ext_cb;
    io->serial_ext_host.ext_state_ptr = &io->serial_ext;
    io->serial_ext_host.channel_base = (slot == 1U) ? 3U : 5U;
    io->serial.sdl_handle = &io->serial_ext_host;
    io->serial.audio_flags |= XL1200_CONSOLE_FLAG_IO_BOARD_EXT;
    if (io->has_scsi) {
        scsi_wd33c93_init(&io->scsi);
    }
    if (io->has_esdi) {
        io->esdi = esdi_dp8466_create();
        if (io->esdi == NULL) {
            merlin_io_board_destroy(io);
            return NULL;
        }
    }
    merlin_io_board_reset(io);
    return io;
}

void merlin_io_board_destroy(MerlinIoBoard *io) {
    if (io == NULL) {
        return;
    }
    if (io->esdi != NULL) {
        esdi_dp8466_destroy(io->esdi);
        io->esdi = NULL;
    }
    if (io->has_scsi) {
        scsi_wd33c93_detach_all(&io->scsi);
    }
    eth_82586_close(&io->eth);
    free(io->serial_ext);
    io->serial_ext = NULL;
    free(io->io_sram);
    io->io_sram = NULL;
    free(io);
}

void merlin_io_board_reset(MerlinIoBoard *io) {
    if (io == NULL) {
        return;
    }
    io->polled_latch = 0U;
    io->eth_rx_poll_div = 0U;
    io->serial_poll_accum_us = 0U;
    eth_82586_reset(&io->eth);
    console_hw_reset(&io->serial);
    io->serial.sdl_handle = &io->serial_ext_host;
    io->serial.audio_flags |= XL1200_CONSOLE_FLAG_IO_BOARD_EXT;
    if (io->has_scsi) {
        scsi_wd33c93_reset(&io->scsi);
    }
    if (io->esdi != NULL) {
        esdi_dp8466_reset(io->esdi);
    }
}

void merlin_io_board_service_dma(MerlinIoBoard *io) {
    if (io == NULL) {
        return;
    }
    if (io->has_scsi && (io->scsi.dma_pending || io->scsi.pending_disconnect)) {
        scsi_wd33c93_service_dma(&io->scsi, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
    if (io_serial_needs_dma(&io->serial)) {
        console_hw_service_dma(&io->serial, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
}

void merlin_io_board_tick(MerlinIoBoard *io, uint64_t delta_us) {
    if (io == NULL) {
        return;
    }
    if (io->has_scsi && (io->scsi.dma_pending || io->scsi.pending_disconnect)) {
        scsi_wd33c93_service_dma(&io->scsi, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
    if (delta_us > 0U &&
        (((io->serial.duscc_regs[0x1AU] | io->serial.duscc_regs[0x3AU]) & 0x80U) != 0U)) {
        console_hw_tick(&io->serial, delta_us);
    }
    bool need_ser_dma = io_serial_needs_dma(&io->serial);
    bool poll_ser = false;
    if (io->serial.serial_cb.poll_rx_byte != NULL) {
        if (need_ser_dma || delta_us == 0U) {
            poll_ser = true;
        } else {
            uint64_t accum = (uint64_t)io->serial_poll_accum_us + delta_us;
            if (accum >= 64U) {
                poll_ser = true;
                io->serial_poll_accum_us = 0U;
            } else {
                io->serial_poll_accum_us = (uint32_t)accum;
            }
        }
    }
    if (need_ser_dma || poll_ser) {
        console_hw_service_dma(&io->serial, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
    if (io->eth.host_cb.poll_rx_frame != NULL &&
        (delta_us >= 2U || (delta_us == 1U && (++io->eth_rx_poll_div & 0xFFU) == 0U))) {
        eth_82586_poll_rx(&io->eth, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
}

uint32_t merlin_io_board_pending_irqs(const MerlinIoBoard *io, uint32_t mask) {
    if (io == NULL) {
        return 0U;
    }
    uint32_t bits = 0U;
    /* Secondary I/O board DUSCC/DMAC share the Merlin-II serial IRQ lines when enabled */
    if (io->serial.scc_irq_pending && (mask & (UINT32_C(1) << 16)) != 0U) {
        bits |= (UINT32_C(1) << 16);
    }
    if (io->serial.dmac_irq_pending && (mask & (UINT32_C(1) << 17)) != 0U) {
        bits |= (UINT32_C(1) << 17);
    }
    if (io->slot == 1U) {
        if (io->has_scsi && io->scsi.irq_pending) {
            bits |= (UINT32_C(1) << 20); /* IO1 SCSI controller */
        }
        if (io->esdi != NULL) {
            bits |= (esdi_dp8466_pending_irqs(io->esdi) << 24); /* IO1 ESDI <24:27> */
        }
        if ((mask & (UINT32_C(1) << 30)) != 0U && eth_82586_irq_pending(&io->eth)) {
            bits |= (UINT32_C(1) << 30); /* IO1 Ethernet */
        }
    } else if (io->slot == 2U) {
        if ((mask & (UINT32_C(1) << 19)) != 0U && eth_82586_irq_pending(&io->eth)) {
            bits |= (UINT32_C(1) << 19); /* IO2 Ethernet */
        }
    }
    return bits;
}

IvoryStatus merlin_io_board_read(MerlinIoBoard *io, uint32_t pma, bool twiddle_ids,
                                 IvoryWord *out) {
    if (io == NULL || out == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t off = pma & UINT32_C(0x0FFFFFFF);

    /* 64 KW DMA SRAM */
    if (off < MERLIN_IO_SRAM_WORDS) {
        IvoryWord w = io->io_sram[off];
        w.raw &= IVORY_WORD_MASK;
        *out = w;
        return IVORY_OK;
    }

    /* 6-byte MAC address mirror (0x51008000 / 0x61008000, bits <15:8>) */
    if (off >= IO_OFF_MAC_MIRROR && off < (IO_OFF_MAC_MIRROR + 6U)) {
        uint32_t idx = off - IO_OFF_MAC_MIRROR;
        uint32_t val = (uint32_t)io->id_rom[16U + idx] << 8;
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* 32-byte ID ROM (<15:8>) + Intel 82586 Ethernet Control (<7:5> at offset 0) */
    if (off >= IO_OFF_ID_ROM_BASE && off < (IO_OFF_ID_ROM_BASE + MERLIN_IO0_ID_ROM_SIZE)) {
        uint32_t idx = off - IO_OFF_ID_ROM_BASE;
        uint32_t val = ((uint32_t)io->id_rom[idx] << 8) |
                       ((idx == 0U) ? ((uint32_t)io->eth.ctrl_bits & 0xE0U) : 0U);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* Secondary I/O Board Serial Control, SCN68562 DUSCC & Intel 8237A DMAC */
    if (io_is_serial_offset(off)) {
        uint32_t norm_pma = MERLIN_IO_BOARD0_BASE_PMA | off;
        uint32_t val;
        if (off == IO_OFF_SERIAL_BASE && (io->polled_latch & UINT32_C(0x100)) != 0U) {
            val = io->polled_latch & 0xFFU;
            io->polled_latch &= ~UINT32_C(0x100);
        } else {
            val = console_hw_read(&io->serial, norm_pma);
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* Slot 1 ESDI DP8466 */
    if (io->has_esdi && io->esdi != NULL && esdi_dp8466_is_mmio_offset(off)) {
        uint32_t val = esdi_dp8466_read(io->esdi, off, twiddle_ids);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* Slot 1 WD33C93A SCSI */
    if (io->has_scsi && io_is_scsi_offset(off)) {
        uint32_t norm_pma = MERLIN_IO_BOARD0_BASE_PMA | off;
        uint32_t val;
        if (off >= IO_OFF_SCSI_POLL_R && off <= (IO_OFF_SCSI_POLL_R + 0xFFU)) {
            if ((io->polled_latch & UINT32_C(0x100)) != 0U) {
                val = io->polled_latch & 0xFFU;
                io->polled_latch &= ~UINT32_C(0x100);
            } else {
                val = scsi_wd33c93_read_port(&io->scsi, norm_pma);
            }
        } else {
            val = scsi_wd33c93_read_port(&io->scsi, norm_pma);
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    /* Populated I/O board undecoded space returns 0 cleanly */
    *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    return IVORY_OK;
}

IvoryStatus merlin_io_board_write(MerlinIoBoard *io, uint32_t pma, bool twiddle_ids,
                                  IvoryWord val) {
    if (io == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t off = pma & UINT32_C(0x0FFFFFFF);
    uint32_t data = val.q.pointer;

    /* 64 KW DMA SRAM */
    if (off < MERLIN_IO_SRAM_WORDS) {
        IvoryWord w = val;
        w.raw &= IVORY_WORD_MASK;
        io->io_sram[off] = w;
        return IVORY_OK;
    }

    /* Intel 82586 Ethernet Control (<7:5> at ID ROM base) */
    if (off == IO_OFF_ID_ROM_BASE) {
        eth_82586_write_ctrl(&io->eth, data, io->io_sram, MERLIN_IO_SRAM_WORDS);
        return IVORY_OK;
    }
    if (off > IO_OFF_ID_ROM_BASE && off < (IO_OFF_ID_ROM_BASE + MERLIN_IO0_ID_ROM_SIZE)) {
        return IVORY_OK;
    }

    /* Secondary I/O Board Serial Control, SCN68562 DUSCC & Intel 8237A DMAC */
    if (io_is_serial_offset(off)) {
        uint32_t norm_pma = MERLIN_IO_BOARD0_BASE_PMA | off;
        console_hw_write(&io->serial, norm_pma, data);
        if (off >= IO_OFF_SERIAL_BASE && off <= IO_OFF_SERIAL_END) {
            io->polled_latch = UINT32_C(0x100) | (io->serial.duscc_poll_val & 0xFFU);
        }
        if (io_serial_needs_dma(&io->serial)) {
            console_hw_service_dma(&io->serial, io->io_sram, MERLIN_IO_SRAM_WORDS);
        }
        return IVORY_OK;
    }

    /* Slot 1 ESDI DP8466 */
    if (io->has_esdi && io->esdi != NULL && esdi_dp8466_is_mmio_offset(off)) {
        esdi_dp8466_write(io->esdi, off, data, twiddle_ids, io->io_sram, MERLIN_IO_SRAM_WORDS);
        return IVORY_OK;
    }

    /* Slot 1 WD33C93A SCSI */
    if (io->has_scsi && io_is_scsi_offset(off)) {
        uint32_t norm_pma = MERLIN_IO_BOARD0_BASE_PMA | off;
        if (off >= IO_OFF_SCSI_POLL_R && off <= (IO_OFF_SCSI_POLL_R + 0xFFU)) {
            scsi_wd33c93_write_port(&io->scsi, norm_pma, data);
            uint32_t polled = scsi_wd33c93_read_port(&io->scsi, norm_pma);
            io->polled_latch = UINT32_C(0x100) | (polled & 0xFFU);
        } else {
            scsi_wd33c93_write_port(&io->scsi, norm_pma, data);
            if (off >= IO_OFF_SCSI_POLL_W && off <= (IO_OFF_SCSI_POLL_W + 0xFFU)) {
                io->polled_latch = data & 0xFFU;
            }
        }
        return IVORY_OK;
    }

    return IVORY_OK;
}

/* -------------------------------------------------------------------------- *
 * Public Board-Level Multi-IO & ESDI Management APIs                         *
 * -------------------------------------------------------------------------- */

IvoryStatus merlin_io_enable_slot(MerlinBoard *board, uint8_t slot, bool enable) {
    if (board == NULL || (slot != 1U && slot != 2U)) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t idx = (uint32_t)(slot - 1U);
    if (enable) {
        if (board->extra_io[idx] == NULL) {
            MerlinIoBoard *io = merlin_io_board_create(slot);
            if (io == NULL) {
                return IVORY_ERR_OOM;
            }
            board->extra_io[idx] = io;
        }
        if (slot == 1U) {
            board->main_id_flags |= MERLIN_ID_FLAG_IO1;
            if ((board->main_id_flags & MERLIN_ID_FLAG_CUSTOM_ECO) == 0U) {
                board->vme_timeout = merlin_compute_eco_from_flags(board->main_id_flags);
            }
        }
    } else {
        if (board->extra_io[idx] != NULL) {
            merlin_io_board_destroy(board->extra_io[idx]);
            board->extra_io[idx] = NULL;
        }
        if (slot == 1U) {
            board->main_id_flags &= (uint16_t)~MERLIN_ID_FLAG_IO1;
            if ((board->main_id_flags & MERLIN_ID_FLAG_CUSTOM_ECO) == 0U) {
                board->vme_timeout = merlin_compute_eco_from_flags(board->main_id_flags);
            }
        }
    }
    merlin_refresh_irq_cache(board);
    return IVORY_OK;
}

bool merlin_io_slot_enabled(const MerlinBoard *board, uint8_t slot) {
    if (board == NULL) {
        return false;
    }
    if (slot == 0U) {
        return true;
    }
    if (slot == 1U || slot == 2U) {
        return board->extra_io[slot - 1U] != NULL;
    }
    return false;
}

void merlin_io_set_mac(MerlinBoard *board, uint8_t slot, const uint8_t mac[6]) {
    if (board == NULL || mac == NULL) {
        return;
    }
    if (slot == 0U) {
        merlin_set_mac(board, mac);
        return;
    }
    if (slot != 1U && slot != 2U) {
        return;
    }
    if (board->extra_io[slot - 1U] == NULL &&
        merlin_io_enable_slot(board, slot, true) != IVORY_OK) {
        return;
    }
    MerlinIoBoard *io = board->extra_io[slot - 1U];
    memcpy(&io->id_rom[16], mac, 6U);
    merlin_recompute_id_checksum(io->id_rom);
    eth_82586_set_mac(&io->eth, mac);
    memcpy(io->eth.ia_addr, mac, 6U);
}

void merlin_io_set_eth_callbacks(MerlinBoard *board, uint8_t slot,
                                 const EthHostCallbacks *cb, const char *label) {
    if (board == NULL) {
        return;
    }
    if (slot == 0U) {
        eth_82586_set_callbacks(&board->eth, cb, label);
        return;
    }
    if (slot != 1U && slot != 2U) {
        return;
    }
    if (board->extra_io[slot - 1U] == NULL &&
        merlin_io_enable_slot(board, slot, true) != IVORY_OK) {
        return;
    }
    eth_82586_set_callbacks(&board->extra_io[slot - 1U]->eth, cb, label);
}

void merlin_io_set_serial_callbacks(MerlinBoard *board, uint8_t slot,
                                    const Xl1200SerialCallbacks *cb,
                                    const Xl1200SerialExtCallbacks *ext_cb) {
    if (board == NULL) {
        return;
    }
    if (slot == 0U) {
        console_hw_set_serial_callbacks(&board->console, cb);
        merlin_set_serial_ext_callbacks(board, ext_cb);
        return;
    }
    if (slot != 1U && slot != 2U) {
        return;
    }
    if (board->extra_io[slot - 1U] == NULL &&
        merlin_io_enable_slot(board, slot, true) != IVORY_OK) {
        return;
    }
    MerlinIoBoard *io = board->extra_io[slot - 1U];
    console_hw_set_serial_callbacks(&io->serial, cb);
    if (ext_cb != NULL) {
        io->serial_ext_cb = *ext_cb;
    } else {
        memset(&io->serial_ext_cb, 0, sizeof(io->serial_ext_cb));
    }
}

bool merlin_io_get_serial_line_params(const MerlinBoard *board, uint8_t slot,
                                      uint8_t local_ch, Xl1200SerialLineParams *out) {
    if (board == NULL || out == NULL) {
        return false;
    }
    if (slot == 0U) {
        return console_hw_get_line_params(&board->console, local_ch, out);
    }
    if ((slot == 1U || slot == 2U) && board->extra_io[slot - 1U] != NULL && local_ch < 2U) {
        return console_hw_get_line_params(&board->extra_io[slot - 1U]->serial, local_ch, out);
    }
    return false;
}

static Wd33c93Scsi *merlin_resolve_scsi(MerlinBoard *board, uint8_t slot) {
    if (board == NULL) {
        return NULL;
    }
    if (slot == 0U) {
        return &board->scsi;
    }
    if (slot == 1U) {
        if (board->extra_io[0] == NULL &&
            merlin_io_enable_slot(board, 1U, true) != IVORY_OK) {
            return NULL;
        }
        return &board->extra_io[0]->scsi;
    }
    return NULL;
}

IvoryStatus merlin_io_attach_scsi_disk(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                       const char *image_path, bool read_only) {
    Wd33c93Scsi *scsi = merlin_resolve_scsi(board, slot);
    if (scsi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return scsi_wd33c93_attach_disk(scsi, target_id, image_path, read_only);
}

IvoryStatus merlin_io_attach_scsi_disk_overlay(MerlinBoard *board, uint8_t slot,
                                               uint8_t target_id,
                                               const char *base_path,
                                               const char *overlay_path) {
    Wd33c93Scsi *scsi = merlin_resolve_scsi(board, slot);
    if (scsi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return scsi_wd33c93_attach_disk_overlay(scsi, target_id, base_path, overlay_path);
}

IvoryStatus merlin_io_attach_scsi_cdrom(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                        const char *image_path) {
    Wd33c93Scsi *scsi = merlin_resolve_scsi(board, slot);
    if (scsi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return scsi_wd33c93_attach_cdrom(scsi, target_id, image_path);
}

IvoryStatus merlin_io_attach_scsi_tape(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                       const char *image_path, bool read_only) {
    Wd33c93Scsi *scsi = merlin_resolve_scsi(board, slot);
    if (scsi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return scsi_wd33c93_attach_tape(scsi, target_id, image_path, read_only);
}

static MerlinEsdi *merlin_resolve_esdi(MerlinBoard *board, uint8_t io_slot, bool create) {
    if (board == NULL) {
        return NULL;
    }
    if (io_slot == 0U) {
        if (board->esdi == NULL && create) {
            board->esdi = esdi_dp8466_create();
        }
        return board->esdi;
    }
    if (io_slot == 1U) {
        if (board->extra_io[0] == NULL) {
            if (!create || merlin_io_enable_slot(board, 1U, true) != IVORY_OK) {
                return NULL;
            }
        }
        return board->extra_io[0]->esdi;
    }
    return NULL;
}

IvoryStatus merlin_esdi_attach_disk(MerlinBoard *board, uint8_t io_slot,
                                    uint8_t port, uint8_t drive_id,
                                    const char *image_path, bool read_only) {
    MerlinEsdi *esdi = merlin_resolve_esdi(board, io_slot, true);
    if (esdi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return esdi_dp8466_attach_disk(esdi, port, drive_id, image_path, read_only);
}

IvoryStatus merlin_esdi_attach_disk_overlay(MerlinBoard *board, uint8_t io_slot,
                                            uint8_t port, uint8_t drive_id,
                                            const char *base_path, const char *overlay_path) {
    MerlinEsdi *esdi = merlin_resolve_esdi(board, io_slot, true);
    if (esdi == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    return esdi_dp8466_attach_disk_overlay(esdi, port, drive_id, base_path, overlay_path);
}

void merlin_esdi_detach_disk(MerlinBoard *board, uint8_t io_slot, uint8_t drive_id) {
    MerlinEsdi *esdi = merlin_resolve_esdi(board, io_slot, false);
    if (esdi != NULL) {
        esdi_dp8466_detach_disk(esdi, drive_id);
    }
}

size_t merlin_esdi_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap) {
    if (!board || !board->esdi) {
        return 0U;
    }
    return esdi_dp8466_save_state(board->esdi, buf, cap);
}

IvoryStatus merlin_esdi_load_state(MerlinBoard *board, const uint8_t *buf, size_t len) {
    if (!board) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (!buf || len == 0U) {
        if (board->esdi) {
            esdi_dp8466_reset(board->esdi);
        }
        return IVORY_OK;
    }
    if (!board->esdi) {
        board->esdi = esdi_dp8466_create();
        if (!board->esdi) {
            return IVORY_ERR_OOM;
        }
    }
    return esdi_dp8466_load_state(board->esdi, buf, len);
}

#define XIO_SNAP_MAGIC   UINT32_C(0x304F4958) /* "XIO0" LE */
#define XIO_SNAP_VERSION 1U

#define xio_put_u32 merlin_ovl_put_le32
#define xio_get_u32 merlin_ovl_get_le32

static size_t xio_save_one(const MerlinIoBoard *io, uint8_t *buf, size_t cap) {
    if (!io) {
        return 0U;
    }
    size_t sram_bytes = (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord);
    size_t esdi_len = (io->esdi != NULL) ? esdi_dp8466_save_state(io->esdi, NULL, 0U) : 0U;

    /* Measure SCSI overlays for slot 1 */
    ScsiOverlayBlock *ovl_blocks[WD33C93_MAX_TARGETS];
    uint32_t ovl_counts[WD33C93_MAX_TARGETS];
    memset(ovl_blocks, 0, sizeof(ovl_blocks));
    memset(ovl_counts, 0, sizeof(ovl_counts));
    size_t ovl_bytes = 0U;
    if (io->has_scsi) {
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            ovl_bytes += 4U;
            if (scsi_wd33c93_export_overlay(&io->scsi, t, &ovl_blocks[t], &ovl_counts[t]) == IVORY_OK) {
                for (uint32_t b = 0U; b < ovl_counts[t]; b++) {
                    ovl_bytes += 12U + (size_t)ovl_blocks[t][b].block_size;
                }
            }
        }
    }

    size_t needed = 4U + MERLIN_IO0_ID_ROM_SIZE + 12U + sram_bytes +
                    sizeof(Eth82586) + sizeof(Xl1200Console) +
                    (io->has_scsi ? sizeof(Wd33c93Scsi) : 0U) +
                    4U + esdi_len + ovl_bytes;
    if (!buf) {
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            scsi_wd33c93_free_overlay_blocks(ovl_blocks[t], ovl_counts[t]);
        }
        return needed;
    }
    if (cap < needed) {
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            scsi_wd33c93_free_overlay_blocks(ovl_blocks[t], ovl_counts[t]);
        }
        return 0U;
    }

    size_t pos = 0U;
    buf[pos++] = io->slot;
    buf[pos++] = io->has_scsi ? 1U : 0U;
    buf[pos++] = io->has_esdi ? 1U : 0U;
    buf[pos++] = 0U;
    memcpy(buf + pos, io->id_rom, MERLIN_IO0_ID_ROM_SIZE); pos += MERLIN_IO0_ID_ROM_SIZE;
    xio_put_u32(buf + pos, io->polled_latch); pos += 4U;
    xio_put_u32(buf + pos, io->eth_rx_poll_div); pos += 4U;
    xio_put_u32(buf + pos, io->serial_poll_accum_us); pos += 4U;
    memcpy(buf + pos, io->io_sram, sram_bytes); pos += sram_bytes;

    /* Sanitize host pointers before writing structs */
    Eth82586 eth_copy = io->eth;
    memset(&eth_copy.host_cb, 0, sizeof(eth_copy.host_cb));
    memcpy(buf + pos, &eth_copy, sizeof(eth_copy)); pos += sizeof(eth_copy);

    Xl1200Console ser_copy = io->serial;
    memset(&ser_copy.serial_cb, 0, sizeof(ser_copy.serial_cb));
    memset(&ser_copy.input_sink, 0, sizeof(ser_copy.input_sink));
    ser_copy.sdl_handle = NULL;
    memcpy(buf + pos, &ser_copy, sizeof(ser_copy)); pos += sizeof(ser_copy);

    if (io->has_scsi) {
        Wd33c93Scsi scsi_copy = io->scsi;
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            scsi_copy.targets[t].fp = NULL;
            scsi_copy.targets[t].overlay_fp = NULL;
            scsi_copy.targets[t].overlay_table = NULL;
            scsi_copy.targets[t].overlay_cap = 0U;
            scsi_copy.targets[t].overlay_count = 0U;
            scsi_copy.targets[t].overlay_enabled = false;
        }
        memcpy(buf + pos, &scsi_copy, sizeof(scsi_copy)); pos += sizeof(scsi_copy);
    }

    xio_put_u32(buf + pos, (uint32_t)esdi_len); pos += 4U;
    if (esdi_len > 0U) {
        (void)esdi_dp8466_save_state(io->esdi, buf + pos, esdi_len);
        pos += esdi_len;
    }

    if (io->has_scsi) {
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            xio_put_u32(buf + pos, ovl_counts[t]); pos += 4U;
            for (uint32_t b = 0U; b < ovl_counts[t]; b++) {
                for (uint32_t k = 0U; k < 8U; k++) {
                    buf[pos + k] = (uint8_t)((ovl_blocks[t][b].lba >> (k * 8U)) & 0xFFU);
                }
                pos += 8U;
                xio_put_u32(buf + pos, ovl_blocks[t][b].block_size); pos += 4U;
                memcpy(buf + pos, ovl_blocks[t][b].data, ovl_blocks[t][b].block_size);
                pos += ovl_blocks[t][b].block_size;
            }
            scsi_wd33c93_free_overlay_blocks(ovl_blocks[t], ovl_counts[t]);
        }
    }
    return pos;
}

static IvoryStatus xio_load_one(MerlinBoard *board, const uint8_t *buf, size_t len, size_t *consumed) {
    size_t sram_bytes = (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord);
    size_t min_base = 4U + MERLIN_IO0_ID_ROM_SIZE + 12U + sram_bytes +
                      sizeof(Eth82586) + sizeof(Xl1200Console) + 4U;
    if (!board || !buf || len < min_base) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint8_t slot = buf[0];
    bool has_scsi = buf[1] != 0U;
    if (slot != 1U && slot != 2U) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (board->extra_io[slot - 1U] == NULL) {
        IvoryStatus st = merlin_io_enable_slot(board, slot, true);
        if (st != IVORY_OK) {
            return st;
        }
    }
    MerlinIoBoard *io = board->extra_io[slot - 1U];
    size_t pos = 4U;
    memcpy(io->id_rom, buf + pos, MERLIN_IO0_ID_ROM_SIZE); pos += MERLIN_IO0_ID_ROM_SIZE;
    io->polled_latch         = xio_get_u32(buf + pos); pos += 4U;
    io->eth_rx_poll_div      = xio_get_u32(buf + pos); pos += 4U;
    io->serial_poll_accum_us = xio_get_u32(buf + pos); pos += 4U;
    memcpy(io->io_sram, buf + pos, sram_bytes); pos += sram_bytes;

    /* Preserve host callbacks & live handles */
    EthHostCallbacks saved_eth_cb = io->eth.host_cb;
    memcpy(&io->eth, buf + pos, sizeof(Eth82586)); pos += sizeof(Eth82586);
    io->eth.host_cb = saved_eth_cb;

    Xl1200SerialCallbacks saved_ser_cb = io->serial.serial_cb;
    memcpy(&io->serial, buf + pos, sizeof(Xl1200Console)); pos += sizeof(Xl1200Console);
    io->serial.serial_cb = saved_ser_cb;
    io->serial.sdl_handle = &io->serial_ext_host;
    io->serial.audio_flags |= XL1200_CONSOLE_FLAG_IO_BOARD_EXT;

    if (has_scsi) {
        if (pos + sizeof(Wd33c93Scsi) > len) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (io->has_scsi) {
            FILE *saved_fp[WD33C93_MAX_TARGETS];
            FILE *saved_ovl_fp[WD33C93_MAX_TARGETS];
            ScsiOverlayEntry *saved_ovl_tbl[WD33C93_MAX_TARGETS];
            uint32_t saved_ovl_cap[WD33C93_MAX_TARGETS];
            uint32_t saved_ovl_cnt[WD33C93_MAX_TARGETS];
            bool saved_ovl_en[WD33C93_MAX_TARGETS];
            bool saved_att[WD33C93_MAX_TARGETS];
            for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
                saved_fp[t]      = io->scsi.targets[t].fp;
                saved_ovl_fp[t]  = io->scsi.targets[t].overlay_fp;
                saved_ovl_tbl[t] = io->scsi.targets[t].overlay_table;
                saved_ovl_cap[t] = io->scsi.targets[t].overlay_cap;
                saved_ovl_cnt[t] = io->scsi.targets[t].overlay_count;
                saved_ovl_en[t]  = io->scsi.targets[t].overlay_enabled;
                saved_att[t]     = io->scsi.targets[t].attached;
            }
            memcpy(&io->scsi, buf + pos, sizeof(Wd33c93Scsi));
            for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
                io->scsi.targets[t].fp              = saved_fp[t];
                io->scsi.targets[t].overlay_fp      = saved_ovl_fp[t];
                io->scsi.targets[t].overlay_table   = saved_ovl_tbl[t];
                io->scsi.targets[t].overlay_cap     = saved_ovl_cap[t];
                io->scsi.targets[t].overlay_count   = saved_ovl_cnt[t];
                io->scsi.targets[t].overlay_enabled = saved_ovl_en[t];
                io->scsi.targets[t].attached        = saved_att[t];
            }
        }
        pos += sizeof(Wd33c93Scsi);
    }

    if (pos + 4U > len) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t esdi_len = xio_get_u32(buf + pos); pos += 4U;
    if (pos + esdi_len > len) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (esdi_len > 0U && io->esdi != NULL) {
        IvoryStatus st = esdi_dp8466_load_state(io->esdi, buf + pos, esdi_len);
        if (st != IVORY_OK) {
            return st;
        }
    }
    pos += esdi_len;

    if (has_scsi) {
        for (uint8_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            if (pos + 4U > len) {
                return IVORY_ERR_INVALID_ARG;
            }
            uint32_t cnt = xio_get_u32(buf + pos); pos += 4U;
            if (cnt > 65536U) {
                return IVORY_ERR_INVALID_ARG;
            }
            if (io->has_scsi && io->scsi.targets[t].attached && io->scsi.targets[t].overlay_enabled) {
                ScsiOverlayBlock *blocks = NULL;
                if (cnt > 0U) {
                    blocks = (ScsiOverlayBlock *)calloc(cnt, sizeof(ScsiOverlayBlock));
                    if (!blocks) {
                        return IVORY_ERR_OOM;
                    }
                }
                for (uint32_t b = 0U; b < cnt; b++) {
                    if (pos + 12U > len) {
                        free(blocks);
                        return IVORY_ERR_INVALID_ARG;
                    }
                    uint64_t lba = 0U;
                    for (uint32_t k = 0U; k < 8U; k++) {
                        lba |= ((uint64_t)buf[pos + k] << (k * 8U));
                    }
                    pos += 8U;
                    uint32_t bsz = xio_get_u32(buf + pos); pos += 4U;
                    if (bsz == 0U || bsz > 65536U || pos + bsz > len) {
                        free(blocks);
                        return IVORY_ERR_INVALID_ARG;
                    }
                    blocks[b].lba = lba;
                    blocks[b].block_size = bsz;
                    blocks[b].data = (uint8_t *)(buf + pos);
                    pos += bsz;
                }
                IvoryStatus st = scsi_wd33c93_import_overlay(&io->scsi, t, blocks, cnt);
                free(blocks);
                if (st != IVORY_OK) {
                    return st;
                }
            } else {
                for (uint32_t b = 0U; b < cnt; b++) {
                    if (pos + 12U > len) {
                        return IVORY_ERR_INVALID_ARG;
                    }
                    pos += 8U;
                    uint32_t bsz = xio_get_u32(buf + pos); pos += 4U;
                    if (bsz == 0U || bsz > 65536U || pos + bsz > len) {
                        return IVORY_ERR_INVALID_ARG;
                    }
                    pos += bsz;
                }
            }
        }
    }

    if (consumed) {
        *consumed = pos;
    }
    return IVORY_OK;
}

size_t merlin_extra_io_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap) {
    if (!board || (board->extra_io[0] == NULL && board->extra_io[1] == NULL)) {
        return 0U;
    }
    uint32_t count = (board->extra_io[0] != NULL ? 1U : 0U) +
                     (board->extra_io[1] != NULL ? 1U : 0U);
    size_t sz0 = board->extra_io[0] ? xio_save_one(board->extra_io[0], NULL, 0U) : 0U;
    size_t sz1 = board->extra_io[1] ? xio_save_one(board->extra_io[1], NULL, 0U) : 0U;
    size_t total = 12U + (sz0 > 0U ? 4U + sz0 : 0U) + (sz1 > 0U ? 4U + sz1 : 0U);
    if (!buf) {
        return total;
    }
    if (cap < total) {
        return 0U;
    }
    size_t pos = 0U;
    xio_put_u32(buf + pos, XIO_SNAP_MAGIC); pos += 4U;
    xio_put_u32(buf + pos, XIO_SNAP_VERSION); pos += 4U;
    xio_put_u32(buf + pos, count); pos += 4U;
    if (sz0 > 0U) {
        xio_put_u32(buf + pos, (uint32_t)sz0); pos += 4U;
        (void)xio_save_one(board->extra_io[0], buf + pos, sz0);
        pos += sz0;
    }
    if (sz1 > 0U) {
        xio_put_u32(buf + pos, (uint32_t)sz1); pos += 4U;
        (void)xio_save_one(board->extra_io[1], buf + pos, sz1);
        pos += sz1;
    }
    return pos;
}

IvoryStatus merlin_extra_io_load_state(MerlinBoard *board, const uint8_t *buf, size_t len) {
    if (!board) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (!buf || len == 0U) {
        for (size_t i = 0U; i < 2U; i++) {
            MerlinIoBoard *io = board->extra_io[i];
            if (!io) {
                continue;
            }
            if (io->io_sram) {
                memset(io->io_sram, 0, (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
            }
            io->polled_latch = 0U;
            if (io->esdi) {
                esdi_dp8466_reset(io->esdi);
            }
            free(io->serial_ext);
            io->serial_ext = NULL;
        }
        merlin_refresh_irq_cache(board);
        return IVORY_OK;
    }
    if (len < 12U || xio_get_u32(buf) != XIO_SNAP_MAGIC ||
        xio_get_u32(buf + 4U) != XIO_SNAP_VERSION) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t count = xio_get_u32(buf + 8U);
    if (count > 2U) {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t pos = 12U;
    for (uint32_t i = 0U; i < count; i++) {
        if (pos + 4U > len) {
            return IVORY_ERR_INVALID_ARG;
        }
        uint32_t blen = xio_get_u32(buf + pos); pos += 4U;
        if (pos + blen > len) {
            return IVORY_ERR_INVALID_ARG;
        }
        size_t consumed = 0U;
        IvoryStatus st = xio_load_one(board, buf + pos, blen, &consumed);
        if (st != IVORY_OK) {
            return st;
        }
        pos += blen;
    }
    merlin_refresh_irq_cache(board);
    return IVORY_OK;
}
