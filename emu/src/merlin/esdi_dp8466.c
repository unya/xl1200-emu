/*
 * SPDX-License-Identifier: MIT
 *
 * esdi_dp8466.c — National DP8466 ESDI Disk Controller & 17-Bit Serial Drive Interface
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - genera-original/sys.sct/storage/merlin-esdi-disk-driver.lisp
 *   - National Semiconductor DP8466A Disk Data Controller Datasheet
 *
 * Zero writable .data/.bss globals; all state lives in heap-allocated MerlinEsdi.
 */

#include "block_overlay.h"
#include "emu_io.h"
#include "ivory_drive_presets.h"
#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

/* Board-relative MMIO offsets from 0x44000000 (IO0) or 0x54000000 (IO1) */
#define ESDI_OFF_CABLE_STATUS  UINT32_C(0x04014000)
#define ESDI_OFF_CTRL          UINT32_C(0x04015800)
#define ESDI_OFF_IRQ           UINT32_C(0x04016800)
#define ESDI_OFF_START_WRAP    UINT32_C(0x04018000)
#define ESDI_OFF_OVERRUN       UINT32_C(0x04018800)
#define ESDI_OFF_TRIGGER       UINT32_C(0x04019000)
#define ESDI_OFF_DMA_COUNTER   UINT32_C(0x04019800)
#define ESDI_OFF_DP8466_BASE   UINT32_C(0x04020000)
#define ESDI_OFF_IFACE         UINT32_C(0x04028000)
#define ESDI_OFF_HEAD_SEL      UINT32_C(0x04030000)

/* ESDI Control Register (+0x04015800) bits */
#define ESDI_CTRL_DMA_TRANSMIT       UINT32_C(0x80)
#define ESDI_CTRL_CLR_TRIGGER_IRQ_L  UINT32_C(0x40)
#define ESDI_CTRL_CLR_OVERRUN_IRQ_L  UINT32_C(0x20)
#define ESDI_CTRL_EN_HEAD_SEL_BUF    UINT32_C(0x10)
#define ESDI_CTRL_RESET_DP8466_L     UINT32_C(0x08)
#define ESDI_CTRL_CLR_DP8466_IRQ_L   UINT32_C(0x04)

/* ESDI Interface Control Register (+0x04028000) fields */
#define ESDI_IFACE_CABLE_EN_SHIFT    14U
#define ESDI_IFACE_CABLE_EN_MASK     UINT32_C(0x03)
#define ESDI_IFACE_CABLE_INTERNAL    UINT32_C(0x01)
#define ESDI_IFACE_CABLE_EXTERNAL    UINT32_C(0x02)
#define ESDI_IFACE_TRANSFER_REQ      (UINT32_C(1) << 13)
#define ESDI_IFACE_COMMAND_DATA      (UINT32_C(1) << 12)
#define ESDI_IFACE_INTERNAL_XFER     (UINT32_C(1) << 11)
#define ESDI_IFACE_DRIVE_SEL_SHIFT   8U
#define ESDI_IFACE_DRIVE_SEL_MASK    UINT32_C(0x07)

/* ESDI Cable Status Register (+0x04014000) bits */
#define ESDI_STAT_EXT_XFER_ACK       (UINT32_C(1) << 15)
#define ESDI_STAT_EXT_STATUS         (UINT32_C(1) << 14)
#define ESDI_STAT_EXT_INDEX          (UINT32_C(1) << 13)
#define ESDI_STAT_EXT_ATTENTION      (UINT32_C(1) << 12)
#define ESDI_STAT_EXT_SECTOR         (UINT32_C(1) << 11)
#define ESDI_STAT_EXT_READY          (UINT32_C(1) << 10)
#define ESDI_STAT_INT_XFER_ACK       (UINT32_C(1) << 9)
#define ESDI_STAT_INT_STATUS         (UINT32_C(1) << 8)
#define ESDI_STAT_INT_INDEX          (UINT32_C(1) << 3)
#define ESDI_STAT_INT_ATTENTION      (UINT32_C(1) << 2)
#define ESDI_STAT_INT_SECTOR         (UINT32_C(1) << 1)
#define ESDI_STAT_INT_READY          (UINT32_C(1) << 0)

/* ESDI Serial Command Function Codes (4-bit MSB of 16-bit command) */
#define ESDI_CMD_SEEK                0x0U
#define ESDI_CMD_RECALIBRATE         0x1U
#define ESDI_CMD_REQUEST_STATUS      0x2U
#define ESDI_CMD_REQUEST_CONFIG      0x3U
#define ESDI_CMD_CONTROL             0x5U
#define ESDI_CMD_TRACK_OFFSET        0x7U
#define ESDI_CMD_SET_SECTOR_SIZE     0x9U

/* ESDI Drive Status Bits (0..11 assert Attention; 12..15 are state bits) */
#define ESDI_DRV_STAT_WRITE_FAULT    UINT16_C(0x0002)
#define ESDI_DRV_STAT_SEEK_FAULT     UINT16_C(0x0010)
#define ESDI_DRV_STAT_INVALID_CMD    UINT16_C(0x0020)
#define ESDI_DRV_STAT_PARITY_FAULT   UINT16_C(0x0080)
#define ESDI_DRV_STAT_WRITE_PROT     UINT16_C(0x1000)

/* National DP8466 Registers & Commands */
#define DP8466_REG_STATUS            0x00U
#define DP8466_REG_ERROR             0x01U
#define DP8466_REG_COMMAND           0x10U
#define DP8466_REG_OPERATION         0x11U
#define DP8466_REG_SECTOR_CNT        0x12U
#define DP8466_REG_NSO               0x13U
#define DP8466_REG_CYL_HI            0x14U
#define DP8466_REG_CYL_LO            0x15U
#define DP8466_REG_HEAD              0x16U
#define DP8466_REG_SEC_SIZE_LO       0x38U
#define DP8466_REG_SEC_SIZE_HI       0x39U

#define DP8466_STAT_ERROR            UINT8_C(0x80)
#define DP8466_STAT_CORR_ACTIVE      UINT8_C(0x40)
#define DP8466_STAT_HDR_MATCH        UINT8_C(0x04)
#define DP8466_STAT_NDC              UINT8_C(0x02)

#define DP8466_ERR_DATA_FIELD        UINT8_C(0x02)
#define DP8466_ERR_SEC_NOT_FOUND     UINT8_C(0x04)

#define DP8466_OP_RESET              UINT8_C(0x01)
#define DP8466_OP_IE                 UINT8_C(0x02)
#define DP8466_OP_ECC_CORR           UINT8_C(0x40)

#define DP8466_CMD_REENABLE          UINT8_C(0x03)
#define DP8466_CMD_READ_SECTORS      UINT8_C(0xD6)
#define DP8466_CMD_WRITE_SECTORS     UINT8_C(0x96)
#define DP8466_CMD_FORMAT_TRACK      UINT8_C(0xAC)
#define DP8466_CMD_READ_DEFECT_DATA  UINT8_C(0xC0)

/* ESDI formatting timing constants matching Merlin-ESDI-drive-query */
#define ESDI_DEFAULT_PLO_SYNC_BYTES  12U
#define ESDI_DEFAULT_ISG_AFTER_IDX   12U
#define ESDI_DEFAULT_ISG_BYTES       24U
/* 1280 data + 56 overhead + 16 slop = 1352 unformatted bytes/sector */
#define ESDI_UNFORMATTED_B_PER_SEC   1352U

#define ESDI_OVERLAY_INIT_CAP        256U
static const uint8_t k_esdi_ovl_magic[4] = { 'I', 'V', 'O', 'V' };
static const MerlinOverlayFormat k_esdi_ovl_fmt = {
    .magic           = k_esdi_ovl_magic,
    .magic_len       = 4U,
    .header_size     = 12U,
    .version_off     = 4U,
    .version_val     = 1U,
    .block_size_off  = 8U,
    .strict_existing = false,
};

typedef struct EsdiDrive {
    FILE             *fp;
    uint64_t          size_bytes;
    uint64_t          total_sectors;
    uint16_t          cylinders;
    uint16_t          heads;
    uint16_t          sectors_per_track;
    uint16_t          unformatted_bpt;
    uint16_t          unformatted_sector_size;
    uint8_t           port; /* 0..1 internal, 2..3 external */
    uint8_t           plo_sync_bytes;
    uint8_t           isg_after_index;
    uint8_t           isg_bytes;
    bool              attached;
    bool              read_only;

    /* Sparse copy-on-write overlay */
    MerlinBlockOverlay overlay;

    /* Live drive & 17-bit serial protocol state */
    uint16_t          cur_cyl;
    uint16_t          status_reg;
    uint8_t           track_offset;
    bool              ready;
    bool              attention;
    bool              command_complete;

    uint32_t          cmd_shift;
    uint8_t           cmd_bits_rx;
    uint32_t          status_shift;
    uint8_t           status_bits_left;
    bool              status_pending;
    bool              xfer_ack;
    bool              status_line;
} EsdiDrive;

struct MerlinEsdi {
    uint8_t   dp8466[MERLIN_ESDI_DP8466_REGS];
    uint32_t  ctrl_reg;
    uint32_t  iface_reg;
    uint32_t  head_sel;
    uint32_t  start_wrap;
    uint32_t  overrun_reg;
    uint32_t  trigger_reg;
    uint32_t  dma_ptr;
    bool      irq_controller;
    bool      irq_trigger;
    bool      irq_overrun;
    bool      irq_cable;
    uint32_t  index_pulse_div;
    EsdiDrive drives[MERLIN_ESDI_MAX_DRIVES + 1U]; /* indexed by drive_id 1..7 */
};

/* Overlay operations are shared via block_overlay.{h,c} (fixes tombstone reuse). */

/* -------------------------------------------------------------------------- *
 * Geometry, Parity & Drive Selection Helpers                                 *
 * -------------------------------------------------------------------------- */

static void esdi_compute_geometry(EsdiDrive *d) {
    uint64_t total = d->size_bytes / MERLIN_ESDI_SECTOR_BYTES;
    if (total == 0U) {
        total = 1U;
    }
    d->total_sectors = total;

    const IvoryDrivePreset *preset =
        ivory_drive_preset_by_bytes(d->size_bytes, IVORY_DRIVE_BUS_ESDI);
    if (preset != NULL) {
        d->cylinders = preset->cylinders;
        d->heads = preset->heads;
        d->sectors_per_track = preset->sectors_per_track;
        d->plo_sync_bytes = ESDI_DEFAULT_PLO_SYNC_BYTES;
        d->isg_after_index = ESDI_DEFAULT_ISG_AFTER_IDX;
        d->isg_bytes = ESDI_DEFAULT_ISG_BYTES;
        d->unformatted_bpt = (uint16_t)((uint32_t)preset->sectors_per_track *
                                        ESDI_UNFORMATTED_B_PER_SEC);
        d->unformatted_sector_size = (uint16_t)ESDI_UNFORMATTED_B_PER_SEC;
        return;
    }

    uint16_t spt = 32U;
    uint16_t heads = 8U;
    if (total < 32U) {
        spt = (uint16_t)total;
        heads = 1U;
    } else if (total < 256U) {
        spt = 32U;
        heads = 1U;
    } else {
        uint64_t cyls = total / ((uint64_t)heads * (uint64_t)spt);
        if (cyls > 4095U) {
            heads = 15U;
            cyls = total / ((uint64_t)heads * (uint64_t)spt);
        }
        if (cyls > 4095U) {
            spt = 48U;
        }
    }

    uint64_t cyls = total / ((uint64_t)heads * (uint64_t)spt);
    if (cyls == 0U) {
        cyls = 1U;
    }
    if (cyls > 4095U) {
        cyls = 4095U;
    }

    d->cylinders = (uint16_t)cyls;
    d->heads = heads;
    d->sectors_per_track = spt;
    d->plo_sync_bytes = ESDI_DEFAULT_PLO_SYNC_BYTES;
    d->isg_after_index = ESDI_DEFAULT_ISG_AFTER_IDX;
    d->isg_bytes = ESDI_DEFAULT_ISG_BYTES;
    d->unformatted_bpt = (uint16_t)((uint32_t)spt * ESDI_UNFORMATTED_B_PER_SEC);
    d->unformatted_sector_size = (uint16_t)ESDI_UNFORMATTED_B_PER_SEC;
}

static uint32_t esdi_odd_parity_bit(uint16_t val16) {
    uint32_t p = (uint32_t)val16;
    p ^= (p >> 8);
    p ^= (p >> 4);
    p ^= (p >> 2);
    p ^= (p >> 1);
    return (p ^ 1U) & 1U;
}

static bool esdi_check_odd_parity17(uint32_t word17) {
    uint32_t p = word17 & UINT32_C(0x1FFFF);
    p ^= (p >> 16);
    p ^= (p >> 8);
    p ^= (p >> 4);
    p ^= (p >> 2);
    p ^= (p >> 1);
    return (p & 1U) == 1U;
}

/* 3-bit bit-reversal matching twiddle-Merlin-ESDI-drive-id (merlin-esdi-disk-driver.lisp:449) */
static uint8_t esdi_untwiddle_id(uint8_t raw_id, bool twiddle_ids) {
    uint8_t id = (uint8_t)(raw_id & 0x07U);
    if (!twiddle_ids) {
        return id;
    }
    return (uint8_t)(((id & 1U) << 2) | (id & 2U) | ((id >> 2) & 1U));
}

static EsdiDrive *esdi_selected_drive(MerlinEsdi *esdi, bool twiddle_ids, uint8_t *out_cable) {
    uint32_t cable_en = (esdi->iface_reg >> ESDI_IFACE_CABLE_EN_SHIFT) & ESDI_IFACE_CABLE_EN_MASK;
    uint8_t raw_id = (uint8_t)((esdi->iface_reg >> ESDI_IFACE_DRIVE_SEL_SHIFT) &
                               ESDI_IFACE_DRIVE_SEL_MASK);
    uint8_t id = esdi_untwiddle_id(raw_id, twiddle_ids);

    if (out_cable != NULL) {
        *out_cable = (uint8_t)cable_en;
    }
    if (cable_en == 0U || id == 0U || id > MERLIN_ESDI_MAX_DRIVES) {
        return NULL;
    }
    EsdiDrive *d = &esdi->drives[id];
    if (!d->attached) {
        return NULL;
    }
    bool drv_ext = (d->port >= 2U);
    if (cable_en == ESDI_IFACE_CABLE_INTERNAL && !drv_ext) {
        return d;
    }
    if (cable_en == ESDI_IFACE_CABLE_EXTERNAL && drv_ext) {
        return d;
    }
    return NULL;
}

static void esdi_drive_reset_state(EsdiDrive *d) {
    d->cur_cyl = 0U;
    d->status_reg = d->read_only ? ESDI_DRV_STAT_WRITE_PROT : 0U;
    d->track_offset = 0U;
    d->ready = d->attached;
    d->attention = false;
    d->command_complete = true;
    d->cmd_shift = 0U;
    d->cmd_bits_rx = 0U;
    d->status_shift = 0U;
    d->status_bits_left = 0U;
    d->status_pending = false;
    d->xfer_ack = false;
    d->status_line = false;
}

/* -------------------------------------------------------------------------- *
 * Sector I/O & SRAM DMA Ring Helpers                                         *
 * -------------------------------------------------------------------------- */

static bool esdi_read_sector(EsdiDrive *d, uint64_t lba, uint8_t dst[MERLIN_ESDI_SECTOR_BYTES]) {
    if (d == NULL || !d->attached) {
        return false;
    }
    if (d->overlay.enabled) {
        MerlinOverlayEntry *e = merlin_overlay_find(&d->overlay, lba);
        if (e != NULL && e->data != NULL) {
            memcpy(dst, e->data, MERLIN_ESDI_SECTOR_BYTES);
            return true;
        }
    }
    uint64_t byte_off = lba * (uint64_t)MERLIN_ESDI_SECTOR_BYTES;
    if (d->fp == NULL || byte_off >= d->size_bytes) {
        memset(dst, 0, MERLIN_ESDI_SECTOR_BYTES);
        return true;
    }
    if (emu_fseek64(d->fp, byte_off, SEEK_SET) != 0) {
        return false;
    }
    size_t got = fread(dst, 1U, MERLIN_ESDI_SECTOR_BYTES, d->fp);
    if (got < MERLIN_ESDI_SECTOR_BYTES) {
        memset(dst + got, 0, MERLIN_ESDI_SECTOR_BYTES - got);
    }
    return true;
}

static bool esdi_write_sector(EsdiDrive *d, uint64_t lba,
                              const uint8_t src[MERLIN_ESDI_SECTOR_BYTES]) {
    if (d == NULL || !d->attached) {
        return false;
    }
    if (d->overlay.enabled) {
        return merlin_overlay_write_block(&d->overlay, lba, src, MERLIN_ESDI_SECTOR_BYTES);
    }
    if (d->read_only || d->fp == NULL) {
        return false;
    }
    uint64_t byte_off = lba * (uint64_t)MERLIN_ESDI_SECTOR_BYTES;
    if (emu_fseek64(d->fp, byte_off, SEEK_SET) != 0) {
        return false;
    }
    if (fwrite(src, 1U, MERLIN_ESDI_SECTOR_BYTES, d->fp) != MERLIN_ESDI_SECTOR_BYTES) {
        return false;
    }
    fflush(d->fp);
    return true;
}

static void esdi_dma_advance_word(MerlinEsdi *esdi) {
    uint32_t start_seg = esdi->start_wrap & 0x07U;
    uint32_t wrap_seg = (esdi->start_wrap >> 3) & 0x07U;
    uint32_t idx = (esdi->dma_ptr + 1U) & UINT32_C(0x7FFF);
    if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
        idx = start_seg << 12;
    }
    esdi->dma_ptr = idx;
    if (esdi->trigger_reg != UINT32_C(0x7FFF) && idx == (esdi->trigger_reg & UINT32_C(0x7FFF))) {
        esdi->irq_trigger = true;
    }
    if (esdi->overrun_reg != UINT32_C(0x7FFF) && idx == (esdi->overrun_reg & UINT32_C(0x7FFF))) {
        esdi->irq_overrun = true;
    }
}

static void esdi_sram_write_bytes(MerlinEsdi *esdi, IvoryWord *io_sram, uint32_t io_sram_words,
                                  const uint8_t *src, uint32_t nbytes) {
    uint32_t nwords = (nbytes + 3U) >> 2;
    for (uint32_t w = 0U; w < nwords; w++) {
        uint32_t off = w << 2;
        uint32_t val = 0U;
        for (uint32_t b = 0U; b < 4U && (off + b) < nbytes; b++) {
            val |= ((uint32_t)src[off + b]) << (b * 8U);
        }
        if (io_sram != NULL && esdi->dma_ptr < io_sram_words) {
            io_sram[esdi->dma_ptr] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        }
        esdi_dma_advance_word(esdi);
    }
}

static void esdi_sram_read_bytes(MerlinEsdi *esdi, const IvoryWord *io_sram,
                                 uint32_t io_sram_words, uint8_t *dst, uint32_t nbytes) {
    uint32_t nwords = (nbytes + 3U) >> 2;
    for (uint32_t w = 0U; w < nwords; w++) {
        uint32_t val = (io_sram != NULL && esdi->dma_ptr < io_sram_words)
                           ? io_sram[esdi->dma_ptr].q.pointer
                           : 0U;
        uint32_t off = w << 2;
        for (uint32_t b = 0U; b < 4U && (off + b) < nbytes; b++) {
            dst[off + b] = (uint8_t)((val >> (b * 8U)) & 0xFFU);
        }
        esdi_dma_advance_word(esdi);
    }
}

/* -------------------------------------------------------------------------- *
 * 17-Bit Serial ESDI Command Execution                                       *
 * -------------------------------------------------------------------------- */

static void esdi_load_status_reply(EsdiDrive *d, uint16_t word16) {
    uint32_t parity = esdi_odd_parity_bit(word16);
    d->status_shift = (((uint32_t)word16) << 1) | parity;
    d->status_bits_left = 17U;
    d->status_pending = true;
    d->command_complete = false;
}

static void esdi_execute_serial_cmd(MerlinEsdi *esdi, EsdiDrive *d, uint32_t word17) {
    if (!esdi_check_odd_parity17(word17)) {
        d->status_reg |= ESDI_DRV_STAT_PARITY_FAULT;
        d->attention = true;
        d->command_complete = true;
        esdi->irq_cable = true;
        return;
    }

    uint16_t cmd16 = (uint16_t)((word17 >> 1) & 0xFFFFU);
    uint8_t func = (uint8_t)((cmd16 >> 12) & 0x0FU);
    uint8_t mod  = (uint8_t)((cmd16 >> 8) & 0x0FU);
    uint16_t data = (uint16_t)(cmd16 & 0x0FFFU);

    switch (func) {
    case ESDI_CMD_SEEK:
        if (data >= d->cylinders) {
            d->status_reg |= ESDI_DRV_STAT_SEEK_FAULT;
            d->attention = true;
        } else {
            d->cur_cyl = data;
            d->track_offset = 0U;
        }
        d->command_complete = true;
        esdi->irq_cable = true;
        break;

    case ESDI_CMD_RECALIBRATE:
        d->cur_cyl = 0U;
        d->track_offset = 0U;
        d->command_complete = true;
        esdi->irq_cable = true;
        break;

    case ESDI_CMD_REQUEST_STATUS:
        esdi_load_status_reply(d, d->status_reg);
        break;

    case ESDI_CMD_REQUEST_CONFIG: {
        uint16_t resp = 0U;
        switch (mod) {
        case 0U:
            /* Bit 6 = 1: Fixed disk drive; Bit 14 = 1: Hard-sectored */
            resp = UINT16_C(0x4040);
            break;
        case 1U:
            resp = d->cylinders;
            break;
        case 3U:
            resp = d->heads;
            break;
        case 4U:
            resp = d->unformatted_bpt;
            break;
        case 7U:
            resp = (uint16_t)(((uint16_t)d->isg_after_index << 8) | (uint16_t)d->isg_bytes);
            break;
        case 8U:
            resp = (uint16_t)d->plo_sync_bytes;
            break;
        default:
            resp = 0U;
            break;
        }
        esdi_load_status_reply(d, resp);
        break;
    }

    case ESDI_CMD_CONTROL:
        /* Reset Attention & latched error bits <11:0>, preserving state bits <15:12> */
        d->attention = false;
        d->status_reg &= UINT16_C(0xF000);
        d->command_complete = true;
        esdi->irq_cable = true;
        break;

    case ESDI_CMD_TRACK_OFFSET:
        d->track_offset = mod;
        d->command_complete = true;
        esdi->irq_cable = true;
        break;

    case ESDI_CMD_SET_SECTOR_SIZE:
        d->unformatted_sector_size = data;
        d->command_complete = true;
        esdi->irq_cable = true;
        break;

    default:
        d->status_reg |= ESDI_DRV_STAT_INVALID_CMD;
        d->attention = true;
        d->command_complete = true;
        esdi->irq_cable = true;
        break;
    }
}

/* -------------------------------------------------------------------------- *
 * National DP8466 Command Execution                                          *
 * -------------------------------------------------------------------------- */

static void esdi_dp8466_exec_cmd(MerlinEsdi *esdi, uint8_t cmd, bool twiddle_ids,
                                 IvoryWord *io_sram, uint32_t io_sram_words) {
    if (cmd == DP8466_CMD_REENABLE) {
        esdi->dp8466[DP8466_REG_ERROR] = 0U;
        esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_NDC;
        return;
    }

    EsdiDrive *d = esdi_selected_drive(esdi, twiddle_ids, NULL);
    uint32_t cyl = (((uint32_t)esdi->dp8466[DP8466_REG_CYL_HI] & 0x0FU) << 8) |
                   (uint32_t)esdi->dp8466[DP8466_REG_CYL_LO];
    uint32_t head = (uint32_t)esdi->dp8466[DP8466_REG_HEAD];
    uint32_t sector = (uint32_t)esdi->dp8466[DP8466_REG_SECTOR_CNT];
    uint32_t nso = (uint32_t)esdi->dp8466[DP8466_REG_NSO];
    uint32_t sec_size = (uint32_t)esdi->dp8466[DP8466_REG_SEC_SIZE_LO] |
                        ((uint32_t)esdi->dp8466[DP8466_REG_SEC_SIZE_HI] << 8);
    if (sec_size == 0U || sec_size > MERLIN_ESDI_SECTOR_BYTES) {
        sec_size = MERLIN_ESDI_SECTOR_BYTES;
    }

    if (d == NULL || !d->attached) {
        esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_SEC_NOT_FOUND;
        esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
        if ((esdi->dp8466[DP8466_REG_OPERATION] & DP8466_OP_IE) != 0U) {
            esdi->irq_controller = true;
        }
        return;
    }

    uint8_t sec_buf[MERLIN_ESDI_SECTOR_BYTES];

    switch (cmd) {
    case DP8466_CMD_READ_SECTORS: {
        if (cyl >= d->cylinders || head >= d->heads ||
            sector >= d->sectors_per_track || (sector + nso) > d->sectors_per_track) {
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_SEC_NOT_FOUND;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
            break;
        }
        uint64_t track_lba = ((uint64_t)cyl * (uint64_t)d->heads + (uint64_t)head) *
                             (uint64_t)d->sectors_per_track;
        bool ok = true;
        for (uint32_t i = 0U; i < nso; i++) {
            if (!esdi_read_sector(d, track_lba + (uint64_t)(sector + i), sec_buf)) {
                ok = false;
                break;
            }
            esdi_sram_write_bytes(esdi, io_sram, io_sram_words, sec_buf, sec_size);
        }
        if (ok) {
            esdi->dp8466[DP8466_REG_SECTOR_CNT] = (uint8_t)((sector + nso) & 0xFFU);
            esdi->dp8466[DP8466_REG_NSO] = 0U;
            esdi->dp8466[DP8466_REG_ERROR] = 0U;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_HDR_MATCH | DP8466_STAT_NDC;
        } else {
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_DATA_FIELD;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
        }
        break;
    }

    case DP8466_CMD_WRITE_SECTORS: {
        if (cyl >= d->cylinders || head >= d->heads ||
            sector >= d->sectors_per_track || (sector + nso) > d->sectors_per_track) {
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_SEC_NOT_FOUND;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
            break;
        }
        if (d->read_only && !d->overlay.enabled) {
            d->status_reg |= ESDI_DRV_STAT_WRITE_FAULT;
            d->attention = true;
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_DATA_FIELD;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
            break;
        }
        uint64_t track_lba = ((uint64_t)cyl * (uint64_t)d->heads + (uint64_t)head) *
                             (uint64_t)d->sectors_per_track;
        bool ok = true;
        for (uint32_t i = 0U; i < nso; i++) {
            memset(sec_buf, 0, sizeof(sec_buf));
            esdi_sram_read_bytes(esdi, io_sram, io_sram_words, sec_buf, sec_size);
            if (!esdi_write_sector(d, track_lba + (uint64_t)(sector + i), sec_buf)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            esdi->dp8466[DP8466_REG_SECTOR_CNT] = (uint8_t)((sector + nso) & 0xFFU);
            esdi->dp8466[DP8466_REG_NSO] = 0U;
            esdi->dp8466[DP8466_REG_ERROR] = 0U;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_HDR_MATCH | DP8466_STAT_NDC;
        } else {
            d->status_reg |= ESDI_DRV_STAT_WRITE_FAULT;
            d->attention = true;
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_DATA_FIELD;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
        }
        break;
    }

    case DP8466_CMD_FORMAT_TRACK: {
        /* Consume nso 32-bit header words from SRAM (merlin-esdi-disk-driver.lisp:776-788) */
        for (uint32_t i = 0U; i < nso; i++) {
            esdi_dma_advance_word(esdi);
        }
        if (d->read_only && !d->overlay.enabled) {
            d->status_reg |= ESDI_DRV_STAT_WRITE_FAULT;
            d->attention = true;
            esdi->dp8466[DP8466_REG_ERROR] = DP8466_ERR_DATA_FIELD;
            esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_ERROR | DP8466_STAT_NDC;
            break;
        }
        if (cyl < d->cylinders && head < d->heads) {
            memset(sec_buf, 0, sizeof(sec_buf));
            uint64_t track_lba = ((uint64_t)cyl * (uint64_t)d->heads + (uint64_t)head) *
                                 (uint64_t)d->sectors_per_track;
            for (uint32_t s = 0U; s < d->sectors_per_track; s++) {
                (void)esdi_write_sector(d, track_lba + (uint64_t)s, sec_buf);
            }
        }
        esdi->dp8466[DP8466_REG_NSO] = 0U;
        esdi->dp8466[DP8466_REG_ERROR] = 0U;
        esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_HDR_MATCH | DP8466_STAT_NDC;
        break;
    }

    case DP8466_CMD_READ_DEFECT_DATA: {
        /* 256 bytes (64 words) of empty manufacturer defect list */
        uint8_t zeros[256];
        memset(zeros, 0, sizeof(zeros));
        esdi_sram_write_bytes(esdi, io_sram, io_sram_words, zeros, 256U);
        esdi->dp8466[DP8466_REG_NSO] = 0U;
        esdi->dp8466[DP8466_REG_ERROR] = 0U;
        esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_HDR_MATCH | DP8466_STAT_NDC;
        break;
    }

    default:
        esdi->dp8466[DP8466_REG_ERROR] = 0U;
        esdi->dp8466[DP8466_REG_STATUS] = DP8466_STAT_NDC;
        break;
    }

    if ((esdi->dp8466[DP8466_REG_OPERATION] & DP8466_OP_IE) != 0U) {
        esdi->irq_controller = true;
    }
}

/* -------------------------------------------------------------------------- *
 * Public Lifecycle & Media Attachment API                                    *
 * -------------------------------------------------------------------------- */

MerlinEsdi *esdi_dp8466_create(void) {
    MerlinEsdi *esdi = (MerlinEsdi *)calloc(1U, sizeof(MerlinEsdi));
    if (esdi != NULL) {
        esdi_dp8466_reset(esdi);
    }
    return esdi;
}

void esdi_dp8466_destroy(MerlinEsdi *esdi) {
    if (esdi == NULL) {
        return;
    }
    esdi_dp8466_detach_all(esdi);
    free(esdi);
}

void esdi_dp8466_reset(MerlinEsdi *esdi) {
    if (esdi == NULL) {
        return;
    }
    memset(esdi->dp8466, 0, sizeof(esdi->dp8466));
    esdi->dp8466[DP8466_REG_SEC_SIZE_LO] = (uint8_t)(MERLIN_ESDI_SECTOR_BYTES & 0xFFU);
    esdi->dp8466[DP8466_REG_SEC_SIZE_HI] = (uint8_t)((MERLIN_ESDI_SECTOR_BYTES >> 8) & 0xFFU);
    esdi->ctrl_reg = ESDI_CTRL_CLR_TRIGGER_IRQ_L | ESDI_CTRL_CLR_OVERRUN_IRQ_L |
                     ESDI_CTRL_EN_HEAD_SEL_BUF | ESDI_CTRL_RESET_DP8466_L |
                     ESDI_CTRL_CLR_DP8466_IRQ_L;
    esdi->iface_reg = 0U;
    esdi->head_sel = 0U;
    esdi->start_wrap = 0U;
    esdi->overrun_reg = UINT32_C(0x7FFF);
    esdi->trigger_reg = UINT32_C(0x7FFF);
    esdi->dma_ptr = 0U;
    esdi->irq_controller = false;
    esdi->irq_trigger = false;
    esdi->irq_overrun = false;
    esdi->irq_cable = false;
    esdi->index_pulse_div = 0U;

    for (uint32_t i = 1U; i <= MERLIN_ESDI_MAX_DRIVES; i++) {
        if (esdi->drives[i].attached) {
            esdi_drive_reset_state(&esdi->drives[i]);
        }
    }
}

void esdi_dp8466_detach_disk(MerlinEsdi *esdi, uint8_t drive_id) {
    if (esdi == NULL || drive_id == 0U || drive_id > MERLIN_ESDI_MAX_DRIVES) {
        return;
    }
    EsdiDrive *d = &esdi->drives[drive_id];
    merlin_overlay_free(&d->overlay);
    if (d->fp != NULL) {
        fclose(d->fp);
        d->fp = NULL;
    }
    memset(d, 0, sizeof(*d));
}

void esdi_dp8466_detach_all(MerlinEsdi *esdi) {
    if (esdi == NULL) {
        return;
    }
    for (uint8_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        esdi_dp8466_detach_disk(esdi, id);
    }
}

IvoryStatus esdi_dp8466_attach_disk(MerlinEsdi *esdi, uint8_t port, uint8_t drive_id,
                                    const char *image_path, bool read_only) {
    if (esdi == NULL || image_path == NULL || image_path[0] == '\0' ||
        port >= MERLIN_ESDI_MAX_PORTS ||
        drive_id == 0U || drive_id > MERLIN_ESDI_MAX_DRIVES) {
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(image_path, read_only ? "rb" : "r+b");
    if (fp == NULL && !read_only) {
        fp = fopen(image_path, "rb");
        if (fp != NULL) {
            read_only = true;
        }
    }
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }

    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    uint64_t sz = emu_ftell64(fp);
    if (emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    esdi_dp8466_detach_disk(esdi, drive_id);
    EsdiDrive *d = &esdi->drives[drive_id];
    d->fp = fp;
    d->size_bytes = sz;
    d->port = port;
    d->attached = true;
    d->read_only = read_only;
    esdi_compute_geometry(d);
    esdi_drive_reset_state(d);
    return IVORY_OK;
}

IvoryStatus esdi_dp8466_attach_disk_overlay(MerlinEsdi *esdi, uint8_t port, uint8_t drive_id,
                                            const char *base_path, const char *overlay_path) {
    IvoryStatus st = esdi_dp8466_attach_disk(esdi, port, drive_id, base_path, true);
    if (st != IVORY_OK) {
        return st;
    }
    EsdiDrive *d = &esdi->drives[drive_id];
    d->overlay.enabled = true;
    d->overlay.block_size = MERLIN_ESDI_SECTOR_BYTES;
    d->status_reg &= (uint16_t)~ESDI_DRV_STAT_WRITE_PROT;

    if (overlay_path != NULL && overlay_path[0] != '\0') {
        st = merlin_overlay_open_file(&d->overlay, overlay_path,
                                      MERLIN_ESDI_SECTOR_BYTES, &k_esdi_ovl_fmt);
        if (st != IVORY_OK) {
            esdi_dp8466_detach_disk(esdi, drive_id);
            return st;
        }
    }
    return IVORY_OK;
}

bool esdi_dp8466_get_drive_geometry(const MerlinEsdi *esdi, uint8_t drive_id,
                                    uint16_t *out_cyls, uint16_t *out_heads,
                                    uint16_t *out_spt, uint8_t *out_port) {
    if (esdi == NULL || drive_id == 0U || drive_id > MERLIN_ESDI_MAX_DRIVES) {
        return false;
    }
    const EsdiDrive *d = &esdi->drives[drive_id];
    if (!d->attached) {
        return false;
    }
    if (out_cyls != NULL)  *out_cyls  = d->cylinders;
    if (out_heads != NULL) *out_heads = d->heads;
    if (out_spt != NULL)   *out_spt   = d->sectors_per_track;
    if (out_port != NULL)  *out_port  = d->port;
    return true;
}

/* -------------------------------------------------------------------------- *
 * MMIO Dispatch & Interrupt Output                                           *
 * -------------------------------------------------------------------------- */

bool esdi_dp8466_is_mmio_offset(uint32_t board_off) {
    if (board_off >= ESDI_OFF_DP8466_BASE &&
        board_off < (ESDI_OFF_DP8466_BASE + MERLIN_ESDI_DP8466_REGS)) {
        return true;
    }
    switch (board_off) {
    case ESDI_OFF_CABLE_STATUS:
    case ESDI_OFF_CTRL:
    case ESDI_OFF_IRQ:
    case ESDI_OFF_START_WRAP:
    case ESDI_OFF_OVERRUN:
    case ESDI_OFF_TRIGGER:
    case ESDI_OFF_DMA_COUNTER:
    case ESDI_OFF_IFACE:
    case ESDI_OFF_HEAD_SEL:
        return true;
    default:
        return false;
    }
}

uint32_t esdi_dp8466_pending_irqs(const MerlinEsdi *esdi) {
    if (esdi == NULL) {
        return 0U;
    }
    uint32_t bits = 0U;
    if (esdi->irq_controller) bits |= UINT32_C(0x01); /* <12> / <24> */
    if (esdi->irq_trigger)    bits |= UINT32_C(0x02); /* <13> / <25> */
    if (esdi->irq_overrun)    bits |= UINT32_C(0x04); /* <14> / <26> */
    if (esdi->irq_cable)      bits |= UINT32_C(0x08); /* <15> / <27> */
    return bits;
}

uint32_t esdi_dp8466_read(MerlinEsdi *esdi, uint32_t board_off, bool twiddle_ids) {
    if (esdi == NULL) {
        return 0U;
    }

    if (board_off >= ESDI_OFF_DP8466_BASE &&
        board_off < (ESDI_OFF_DP8466_BASE + MERLIN_ESDI_DP8466_REGS)) {
        uint32_t reg = board_off - ESDI_OFF_DP8466_BASE;
        return (uint32_t)esdi->dp8466[reg];
    }

    switch (board_off) {
    case ESDI_OFF_CABLE_STATUS: {
        uint32_t st = 0U;
        uint8_t cable = 0U;
        EsdiDrive *d = esdi_selected_drive(esdi, twiddle_ids, &cable);
        if (d != NULL) {
            bool ext = (d->port >= 2U);
            if (!ext) {
                if (d->xfer_ack)    st |= ESDI_STAT_INT_XFER_ACK;
                if (d->status_line) st |= ESDI_STAT_INT_STATUS;
                if (d->attention)   st |= ESDI_STAT_INT_ATTENTION;
                if (d->ready)       st |= ESDI_STAT_INT_READY;
                if ((++esdi->index_pulse_div & 0x3FU) == 0U) {
                    st |= ESDI_STAT_INT_INDEX;
                }
                if ((esdi->index_pulse_div & 0x03U) == 0U) {
                    st |= ESDI_STAT_INT_SECTOR;
                }
            } else {
                if (d->xfer_ack)    st |= ESDI_STAT_EXT_XFER_ACK;
                if (d->status_line) st |= ESDI_STAT_EXT_STATUS;
                if (d->attention)   st |= ESDI_STAT_EXT_ATTENTION;
                if (d->ready)       st |= ESDI_STAT_EXT_READY;
                if ((++esdi->index_pulse_div & 0x3FU) == 0U) {
                    st |= ESDI_STAT_EXT_INDEX;
                }
                if ((esdi->index_pulse_div & 0x03U) == 0U) {
                    st |= ESDI_STAT_EXT_SECTOR;
                }
            }
        }
        return st;
    }

    case ESDI_OFF_CTRL:
        return esdi->ctrl_reg & UINT32_C(0xFF);

    case ESDI_OFF_IRQ: {
        uint32_t val = 0U;
        uint32_t cable_en = (esdi->iface_reg >> ESDI_IFACE_CABLE_EN_SHIFT) &
                            ESDI_IFACE_CABLE_EN_MASK;
        uint8_t raw_id = (uint8_t)((esdi->iface_reg >> ESDI_IFACE_DRIVE_SEL_SHIFT) &
                                   ESDI_IFACE_DRIVE_SEL_MASK);
        uint8_t sel_id = esdi_untwiddle_id(raw_id, twiddle_ids);

        for (uint8_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
            const EsdiDrive *d = &esdi->drives[id];
            if (!d->attached) {
                continue;
            }
            uint32_t port_bit = UINT32_C(1) << (d->port & 3U);
            if (d->command_complete) {
                val |= (port_bit << 2); /* <5:2> command-complete-responses */
            }
            if (id == sel_id) {
                bool drv_ext = (d->port >= 2U);
                if ((cable_en == ESDI_IFACE_CABLE_INTERNAL && !drv_ext) ||
                    (cable_en == ESDI_IFACE_CABLE_EXTERNAL && drv_ext)) {
                    val |= (port_bit << 6); /* <9:6> drive-select-responses */
                }
            }
        }
        return val;
    }

    case ESDI_OFF_START_WRAP:
        return esdi->start_wrap & UINT32_C(0x3F);

    case ESDI_OFF_OVERRUN:
        return esdi->overrun_reg & UINT32_C(0x7FFF);

    case ESDI_OFF_TRIGGER:
        return esdi->trigger_reg & UINT32_C(0x7FFF);

    case ESDI_OFF_DMA_COUNTER:
        return esdi->dma_ptr & UINT32_C(0x7FFF);

    case ESDI_OFF_IFACE:
        return esdi->iface_reg & UINT32_C(0xFFFF);

    case ESDI_OFF_HEAD_SEL:
        return esdi->head_sel & UINT32_C(0x0F);

    default:
        return 0U;
    }
}

void esdi_dp8466_write(MerlinEsdi *esdi, uint32_t board_off, uint32_t value,
                       bool twiddle_ids, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (esdi == NULL) {
        return;
    }

    if (board_off >= ESDI_OFF_DP8466_BASE &&
        board_off < (ESDI_OFF_DP8466_BASE + MERLIN_ESDI_DP8466_REGS)) {
        uint32_t reg = board_off - ESDI_OFF_DP8466_BASE;
        uint8_t val8 = (uint8_t)(value & 0xFFU);
        esdi->dp8466[reg] = val8;
        if (reg == DP8466_REG_OPERATION) {
            if ((val8 & DP8466_OP_RESET) != 0U) {
                esdi->dp8466[DP8466_REG_STATUS] = 0U;
                esdi->dp8466[DP8466_REG_ERROR] = 0U;
                esdi->irq_controller = false;
            }
            if ((val8 & DP8466_OP_ECC_CORR) != 0U) {
                /* Instantaneous ECC correction cycle completion */
                esdi->dp8466[DP8466_REG_STATUS] &= (uint8_t)~DP8466_STAT_CORR_ACTIVE;
                esdi->dp8466[DP8466_REG_ERROR] &= (uint8_t)~UINT8_C(0x40);
            }
        } else if (reg == DP8466_REG_COMMAND) {
            esdi_dp8466_exec_cmd(esdi, val8, twiddle_ids, io_sram, io_sram_words);
        }
        return;
    }

    switch (board_off) {
    case ESDI_OFF_CABLE_STATUS:
        /* Read-only status register */
        break;

    case ESDI_OFF_CTRL:
        esdi->ctrl_reg = value & UINT32_C(0xFF);
        if ((value & ESDI_CTRL_CLR_TRIGGER_IRQ_L) == 0U) {
            esdi->irq_trigger = false;
        }
        if ((value & ESDI_CTRL_CLR_OVERRUN_IRQ_L) == 0U) {
            esdi->irq_overrun = false;
        }
        if ((value & ESDI_CTRL_CLR_DP8466_IRQ_L) == 0U) {
            esdi->irq_controller = false;
        }
        if ((value & ESDI_CTRL_RESET_DP8466_L) == 0U) {
            esdi->dp8466[DP8466_REG_STATUS] = 0U;
            esdi->dp8466[DP8466_REG_ERROR] = 0U;
            esdi->irq_controller = false;
        }
        break;

    case ESDI_OFF_IRQ:
        /* Any write clears the latched esdi_cable interrupt */
        esdi->irq_cable = false;
        break;

    case ESDI_OFF_START_WRAP:
        esdi->start_wrap = value & UINT32_C(0x3F);
        esdi->dma_ptr = ((esdi->start_wrap & 0x07U) << 12) | (esdi->dma_ptr & UINT32_C(0x0FFF));
        break;

    case ESDI_OFF_OVERRUN:
        esdi->overrun_reg = value & UINT32_C(0x7FFF);
        break;

    case ESDI_OFF_TRIGGER:
        esdi->trigger_reg = value & UINT32_C(0x7FFF);
        break;

    case ESDI_OFF_DMA_COUNTER:
        esdi->dma_ptr = ((esdi->start_wrap & 0x07U) << 12) | (value & UINT32_C(0x0FFF));
        break;

    case ESDI_OFF_IFACE: {
        bool prev_req = (esdi->iface_reg & ESDI_IFACE_TRANSFER_REQ) != 0U;
        esdi->iface_reg = value & UINT32_C(0xFFFF);
        bool new_req = (esdi->iface_reg & ESDI_IFACE_TRANSFER_REQ) != 0U;

        EsdiDrive *d = esdi_selected_drive(esdi, twiddle_ids, NULL);
        if (d == NULL) {
            break;
        }

        if (!prev_req && new_req) {
            /* Rising edge of TRANSFER-REQ */
            if (d->status_pending && d->status_bits_left > 0U) {
                d->status_line = ((d->status_shift >> 16) & 1U) != 0U;
                d->status_shift = (d->status_shift << 1) & UINT32_C(0x1FFFF);
                d->status_bits_left--;
                d->xfer_ack = true;
            } else {
                uint32_t bit = (esdi->iface_reg & ESDI_IFACE_COMMAND_DATA) ? 1U : 0U;
                d->cmd_shift = ((d->cmd_shift << 1) | bit) & UINT32_C(0x1FFFF);
                d->cmd_bits_rx++;
                d->xfer_ack = true;
            }
        } else if (prev_req && !new_req) {
            /* Falling edge of TRANSFER-REQ */
            d->xfer_ack = false;
            if (d->status_pending) {
                if (d->status_bits_left == 0U) {
                    d->status_pending = false;
                    d->command_complete = true;
                    d->status_line = false;
                    esdi->irq_cable = true;
                }
            } else if (d->cmd_bits_rx >= 17U) {
                uint32_t word17 = d->cmd_shift;
                d->cmd_shift = 0U;
                d->cmd_bits_rx = 0U;
                esdi_execute_serial_cmd(esdi, d, word17);
            }
        }
        break;
    }

    case ESDI_OFF_HEAD_SEL:
        esdi->head_sel = value & UINT32_C(0x0F);
        break;

    default:
        break;
    }
}

#define ESDI_SNAP_MAGIC   UINT32_C(0x49445345) /* "ESDI" LE */
#define ESDI_SNAP_VERSION 1U

typedef struct EsdiDriveWireState {
    uint16_t cur_cyl;
    uint16_t status_reg;
    uint8_t  track_offset;
    uint8_t  flags; /* bit0=ready,1=attention,2=cmd_complete,3=status_pending,4=xfer_ack,5=status_line */
    uint8_t  cmd_bits_rx;
    uint8_t  status_bits_left;
    uint32_t cmd_shift;
    uint32_t status_shift;
} EsdiDriveWireState;

size_t esdi_dp8466_save_state(const MerlinEsdi *esdi, uint8_t *buf, size_t cap) {
    if (!esdi) {
        return 0U;
    }
    /* Compute size: header(8) + regs(64) + 8*u32(32) + irqs(4) + 7*EsdiDriveWireState + overlays */
    size_t hdr_size = 8U + MERLIN_ESDI_DP8466_REGS + 32U + 4U +
                      (size_t)MERLIN_ESDI_MAX_DRIVES * sizeof(EsdiDriveWireState);
    size_t total = hdr_size;
    for (uint32_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        const EsdiDrive *d = &esdi->drives[id];
        total += 4U; /* overlay block count */
        if (d->attached && d->overlay.enabled && d->overlay.count > 0U && d->overlay.table != NULL) {
            for (uint32_t i = 0U; i < d->overlay.cap; i++) {
                if (d->overlay.table[i].state == 1U && d->overlay.table[i].data != NULL) {
                    total += 12U + (size_t)d->overlay.block_size;
                }
            }
        }
    }
    if (!buf) {
        return total;
    }
    if (cap < total) {
        return 0U;
    }
    size_t pos = 0U;
    merlin_ovl_put_le32(buf + pos, ESDI_SNAP_MAGIC); pos += 4U;
    merlin_ovl_put_le32(buf + pos, ESDI_SNAP_VERSION); pos += 4U;
    memcpy(buf + pos, esdi->dp8466, MERLIN_ESDI_DP8466_REGS); pos += MERLIN_ESDI_DP8466_REGS;
    merlin_ovl_put_le32(buf + pos, esdi->ctrl_reg); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->iface_reg); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->head_sel); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->start_wrap); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->overrun_reg); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->trigger_reg); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->dma_ptr); pos += 4U;
    merlin_ovl_put_le32(buf + pos, esdi->index_pulse_div); pos += 4U;
    buf[pos++] = esdi->irq_controller ? 1U : 0U;
    buf[pos++] = esdi->irq_trigger ? 1U : 0U;
    buf[pos++] = esdi->irq_overrun ? 1U : 0U;
    buf[pos++] = esdi->irq_cable ? 1U : 0U;

    for (uint32_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        const EsdiDrive *d = &esdi->drives[id];
        EsdiDriveWireState ws;
        memset(&ws, 0, sizeof(ws));
        ws.cur_cyl = d->cur_cyl;
        ws.status_reg = d->status_reg;
        ws.track_offset = d->track_offset;
        ws.flags = (uint8_t)((d->ready ? 1U : 0U) |
                             (d->attention ? 2U : 0U) |
                             (d->command_complete ? 4U : 0U) |
                             (d->status_pending ? 8U : 0U) |
                             (d->xfer_ack ? 16U : 0U) |
                             (d->status_line ? 32U : 0U));
        ws.cmd_bits_rx = d->cmd_bits_rx;
        ws.status_bits_left = d->status_bits_left;
        ws.cmd_shift = d->cmd_shift;
        ws.status_shift = d->status_shift;
        memcpy(buf + pos, &ws, sizeof(ws));
        pos += sizeof(ws);
    }

    for (uint32_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        const EsdiDrive *d = &esdi->drives[id];
        uint32_t cnt = (d->attached && d->overlay.enabled && d->overlay.table != NULL)
                           ? d->overlay.count : 0U;
        merlin_ovl_put_le32(buf + pos, cnt); pos += 4U;
        if (cnt > 0U) {
            for (uint32_t i = 0U; i < d->overlay.cap; i++) {
                if (d->overlay.table[i].state == 1U && d->overlay.table[i].data != NULL) {
                    merlin_ovl_put_le64(buf + pos, d->overlay.table[i].lba); pos += 8U;
                    merlin_ovl_put_le32(buf + pos, d->overlay.block_size); pos += 4U;
                    memcpy(buf + pos, d->overlay.table[i].data, d->overlay.block_size);
                    pos += d->overlay.block_size;
                }
            }
        }
    }
    return pos;
}

IvoryStatus esdi_dp8466_load_state(MerlinEsdi *esdi, const uint8_t *buf, size_t len) {
    if (!esdi || !buf) {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t hdr_size = 8U + MERLIN_ESDI_DP8466_REGS + 32U + 4U +
                      (size_t)MERLIN_ESDI_MAX_DRIVES * sizeof(EsdiDriveWireState);
    if (len < hdr_size) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (merlin_ovl_get_le32(buf) != ESDI_SNAP_MAGIC ||
        merlin_ovl_get_le32(buf + 4U) != ESDI_SNAP_VERSION) {
        return IVORY_ERR_INVALID_ARG;
    }
    size_t pos = 8U;
    memcpy(esdi->dp8466, buf + pos, MERLIN_ESDI_DP8466_REGS); pos += MERLIN_ESDI_DP8466_REGS;
    esdi->ctrl_reg        = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->iface_reg       = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->head_sel        = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->start_wrap      = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->overrun_reg     = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->trigger_reg     = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->dma_ptr         = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->index_pulse_div = merlin_ovl_get_le32(buf + pos); pos += 4U;
    esdi->irq_controller  = buf[pos++] != 0U;
    esdi->irq_trigger     = buf[pos++] != 0U;
    esdi->irq_overrun     = buf[pos++] != 0U;
    esdi->irq_cable       = buf[pos++] != 0U;

    for (uint32_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        EsdiDrive *d = &esdi->drives[id];
        EsdiDriveWireState ws;
        memcpy(&ws, buf + pos, sizeof(ws));
        pos += sizeof(ws);
        d->cur_cyl          = ws.cur_cyl;
        d->status_reg       = ws.status_reg;
        d->track_offset     = ws.track_offset;
        d->ready            = (ws.flags & 1U) != 0U;
        d->attention        = (ws.flags & 2U) != 0U;
        d->command_complete = (ws.flags & 4U) != 0U;
        d->status_pending   = (ws.flags & 8U) != 0U;
        d->xfer_ack         = (ws.flags & 16U) != 0U;
        d->status_line      = (ws.flags & 32U) != 0U;
        d->cmd_bits_rx      = ws.cmd_bits_rx;
        d->status_bits_left = ws.status_bits_left;
        d->cmd_shift        = ws.cmd_shift;
        d->status_shift     = ws.status_shift;
    }

    for (uint32_t id = 1U; id <= MERLIN_ESDI_MAX_DRIVES; id++) {
        if (pos + 4U > len) {
            return IVORY_ERR_INVALID_ARG;
        }
        uint32_t cnt = merlin_ovl_get_le32(buf + pos); pos += 4U;
        EsdiDrive *d = &esdi->drives[id];
        if (cnt > 65536U) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (d->attached && d->overlay.enabled) {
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
                uint32_t bsz = merlin_ovl_get_le32(buf + pos); pos += 4U;
                if (bsz == 0U || bsz > 65536U || pos + bsz > len) {
                    free(blocks);
                    return IVORY_ERR_INVALID_ARG;
                }
                blocks[b].lba = lba;
                blocks[b].block_size = bsz;
                blocks[b].data = (uint8_t *)(buf + pos);
                pos += bsz;
            }
            IvoryStatus st = merlin_overlay_import(&d->overlay, blocks, cnt, &k_esdi_ovl_fmt);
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
                uint32_t bsz = merlin_ovl_get_le32(buf + pos); pos += 4U;
                if (bsz == 0U || bsz > 65536U || pos + bsz > len) {
                    return IVORY_ERR_INVALID_ARG;
                }
                pos += bsz;
            }
        }
    }
    return IVORY_OK;
}
