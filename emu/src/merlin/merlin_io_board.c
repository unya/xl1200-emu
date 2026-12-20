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

#include <stdlib.h>
#include <string.h>

#define IO_OFF_MAC_MIRROR    UINT32_C(0x01008000)
#define IO_OFF_SCSI_CTRL     UINT32_C(0x04015000)
#define IO_OFF_ID_ROM_BASE   UINT32_C(0x04016000)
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
    IvoryWord   *io_sram;
    Eth82586     eth;
    Wd33c93Scsi  scsi;
    MerlinEsdi  *esdi;
};

static void io_recompute_id_checksum(uint8_t rom[MERLIN_IO0_ID_ROM_SIZE]) {
    uint32_t sum = 0U;
    for (uint32_t idx = 0U; idx < 28U; idx++) {
        uint32_t b = rom[idx];
        uint32_t rot = idx & 7U;
        uint32_t r = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
        sum = (sum + r) & 0xFFU;
    }
    rom[28] = (uint8_t)sum;
}

static void io_init_id_rom(uint8_t rom[MERLIN_IO0_ID_ROM_SIZE], uint8_t slot) {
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
    rom[14] = 0x42U; /* mfg date 3650 days since 1982-01-01 LE */
    rom[15] = 0x0EU;
    rom[16] = 0x08U; /* Symbolics OUI 08:00:05 */
    rom[17] = 0x00U;
    rom[18] = 0x05U;
    rom[19] = 0x00U;
    rom[20] = 0x00U;
    rom[21] = (uint8_t)(1U + slot); /* 02 for slot 1, 03 for slot 2 */
    rom[22] = 0x00U;

    io_recompute_id_checksum(rom);
    rom[29] = 28U;
    rom[30] = 0x00U;
    rom[31] = 0xFFU;
}

static bool io_is_scsi_offset(uint32_t off) {
    return (off == IO_OFF_SCSI_CTRL) ||
           (off >= IO_OFF_SCSI_POLL_W && off <= (IO_OFF_SCSI_POLL_R + 0xFFU)) ||
           (off >= IO_OFF_SCSI_START_W && off <= IO_OFF_SCSI_MMIO_END);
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

    io_init_id_rom(io->id_rom, slot);
    eth_82586_init(&io->eth, &io->id_rom[16]);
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
    eth_82586_reset(&io->eth);
    if (io->has_scsi) {
        scsi_wd33c93_reset(&io->scsi);
    }
    if (io->esdi != NULL) {
        esdi_dp8466_reset(io->esdi);
    }
}

void merlin_io_board_service_dma(MerlinIoBoard *io) {
    if (io == NULL || !io->has_scsi) {
        return;
    }
    if (io->scsi.dma_pending || io->scsi.pending_disconnect) {
        scsi_wd33c93_service_dma(&io->scsi, io->io_sram, MERLIN_IO_SRAM_WORDS);
    }
}

void merlin_io_board_tick(MerlinIoBoard *io, uint64_t delta_us) {
    if (io == NULL) {
        return;
    }
    if (io->has_scsi && (io->scsi.dma_pending || io->scsi.pending_disconnect)) {
        scsi_wd33c93_service_dma(&io->scsi, io->io_sram, MERLIN_IO_SRAM_WORDS);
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
    io_recompute_id_checksum(io->id_rom);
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
