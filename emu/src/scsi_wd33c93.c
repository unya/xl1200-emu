/*
 * scsi_wd33c93.c — Western Digital WD33C93A SCSI Controller & 1280B Sector Disk Backend
 *
 * Clean-room implementation derived from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp
 */

#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

#define WD33C93_BLOCK_SIZE_BYTES 1280U
#define WD33C93_CDROM_BLOCK_SIZE 2048U
#define SCSI_OVERLAY_HEADER_SIZE 16U
#define SCSI_OVERLAY_INIT_CAP    256U

/* WD33C93 register indices (merlin-scsi-hardware.lisp:149-164) */
#define WD_REG_OWN_ID        0x00U
#define WD_REG_CONTROL       0x01U
#define WD_REG_TIMEOUT       0x02U
#define WD_REG_CDB0          0x03U
#define WD_REG_TARGET_LUN    0x0FU
#define WD_REG_CMD_PHASE     0x10U
#define WD_REG_SYNC_XFER     0x11U
#define WD_REG_XFER_CNT_2    0x12U
#define WD_REG_XFER_CNT_1    0x13U
#define WD_REG_XFER_CNT_0    0x14U
#define WD_REG_DEST_ID       0x15U
#define WD_REG_SOURCE_ID     0x16U
#define WD_REG_STATUS        0x17U
#define WD_REG_COMMAND       0x18U
#define WD_REG_DATA          0x19U
#define WD_REG_AUX_STATUS    0x1FU

/* WD33C93 commands (merlin-scsi-hardware.lisp:168-180) */
#define WD_CMD_RESET                  0x00U
#define WD_CMD_ABORT                  0x01U
#define WD_CMD_ASSERT_ATN             0x02U
#define WD_CMD_NEGATE_ACK             0x03U
#define WD_CMD_DISCONNECT             0x04U
#define WD_CMD_SELECT_WITH_ATN        0x06U
#define WD_CMD_SELECT_WITHOUT_ATN     0x07U
#define WD_CMD_SELECT_ATN_AND_XFER    0x08U
#define WD_CMD_SELECT_NO_ATN_AND_XFER 0x09U
#define WD_CMD_TRANSFER_INFO          0x20U
#define WD_CMD_TRANSFER_PAD           0x21U

/* WD33C93 Auxiliary Status bits */
#define WD_AUX_DBR UINT8_C(0x01)
#define WD_AUX_CIP UINT8_C(0x10)
#define WD_AUX_INT UINT8_C(0x80)

/* WD33C93 Interrupt Status codes (merlin-scsi-hardware.lisp:1002-1054) */
#define WD_STAT_RESET_PLAIN      UINT8_C(0x00)
#define WD_STAT_RESET_EAF        UINT8_C(0x01)
#define WD_STAT_SELECT_OK        UINT8_C(0x11)
#define WD_STAT_SELECT_XFER_OK   UINT8_C(0x16)
#define WD_STAT_SELECT_TIMEOUT   UINT8_C(0x42)
#define WD_STAT_DISCONNECT       UINT8_C(0x85)

/* Merlin SCSI Control Register bits (merlin-scsi-hardware.lisp:111-118) */
#define MERLIN_SCSI_CTRL_INHIBIT_WD_RESET UINT32_C(0x01)
#define MERLIN_SCSI_CTRL_RESET_BUS        UINT32_C(0x08)
#define MERLIN_SCSI_CTRL_DMA_TRANSMIT     UINT32_C(0x40)
#define MERLIN_SCSI_CTRL_DMA_DISABLE      UINT32_C(0x80)
#define MERLIN_SCSI_CTRL_DEFAULT          UINT32_C(0xB7)

/* Standard SCSI CDB opcodes & status bytes */
#define SCSI_OP_TEST_UNIT_READY     0x00U
#define SCSI_OP_REZERO_UNIT         0x01U
#define SCSI_OP_REQUEST_SENSE       0x03U
#define SCSI_OP_FORMAT_UNIT         0x04U
#define SCSI_OP_READ_6              0x08U
#define SCSI_OP_WRITE_6             0x0AU
#define SCSI_OP_INQUIRY             0x12U
#define SCSI_OP_MODE_SELECT_6       0x15U
#define SCSI_OP_MODE_SENSE_6        0x1AU
#define SCSI_OP_START_STOP_UNIT     0x1BU
#define SCSI_OP_PREVENT_ALLOW_REMOV 0x1EU
#define SCSI_OP_READ_CAPACITY       0x25U
#define SCSI_OP_READ_10             0x28U
#define SCSI_OP_WRITE_10            0x2AU
#define SCSI_OP_WRITE_AND_VERIFY_10 0x2EU
#define SCSI_OP_VERIFY_10           0x2FU

#define SCSI_STATUS_GOOD            0x00U
#define SCSI_STATUS_CHECK_CONDITION 0x02U

static uint64_t overlay_hash_lba(uint64_t lba) {
    uint64_t h = lba * UINT64_C(11400714819323198485);
    return h ^ (h >> 32);
}

static void overlay_free(ScsiDiskTarget *t) {
    if (t == NULL) {
        return;
    }
    if (t->overlay_table != NULL) {
        for (uint32_t i = 0U; i < t->overlay_cap; i++) {
            if (t->overlay_table[i].state == 1U && t->overlay_table[i].data != NULL) {
                free(t->overlay_table[i].data);
            }
        }
        free(t->overlay_table);
        t->overlay_table = NULL;
    }
    if (t->overlay_fp != NULL) {
        fclose(t->overlay_fp);
        t->overlay_fp = NULL;
    }
    t->overlay_cap = 0U;
    t->overlay_count = 0U;
    t->overlay_enabled = false;
}

static ScsiOverlayEntry *overlay_find(const ScsiDiskTarget *t, uint64_t lba) {
    if (t == NULL || t->overlay_table == NULL || t->overlay_cap == 0U) {
        return NULL;
    }
    uint32_t mask = t->overlay_cap - 1U;
    uint32_t slot = (uint32_t)(overlay_hash_lba(lba) & mask);
    for (uint32_t probe = 0U; probe < t->overlay_cap; probe++) {
        ScsiOverlayEntry *e = &t->overlay_table[slot];
        if (e->state == 0U) {
            return NULL;
        }
        if (e->state == 1U && e->lba == lba) {
            return e;
        }
        slot = (slot + 1U) & mask;
    }
    return NULL;
}

static bool overlay_grow(ScsiDiskTarget *t) {
    uint32_t new_cap = (t->overlay_cap == 0U) ? SCSI_OVERLAY_INIT_CAP : (t->overlay_cap * 2U);
    ScsiOverlayEntry *new_tbl = (ScsiOverlayEntry *)calloc(new_cap, sizeof(ScsiOverlayEntry));
    if (new_tbl == NULL) {
        return false;
    }
    uint32_t mask = new_cap - 1U;
    if (t->overlay_table != NULL) {
        for (uint32_t i = 0U; i < t->overlay_cap; i++) {
            if (t->overlay_table[i].state == 1U) {
                uint32_t slot = (uint32_t)(overlay_hash_lba(t->overlay_table[i].lba) & mask);
                while (new_tbl[slot].state == 1U) {
                    slot = (slot + 1U) & mask;
                }
                new_tbl[slot] = t->overlay_table[i];
            }
        }
        free(t->overlay_table);
    }
    t->overlay_table = new_tbl;
    t->overlay_cap = new_cap;
    return true;
}

static bool overlay_put_mem(ScsiDiskTarget *t, uint64_t lba, const uint8_t *blk, uint32_t blk_sz) {
    if (t->overlay_cap == 0U || ((t->overlay_count + 1U) * 2U >= t->overlay_cap)) {
        if (!overlay_grow(t)) {
            return false;
        }
    }
    uint32_t mask = t->overlay_cap - 1U;
    uint32_t slot = (uint32_t)(overlay_hash_lba(lba) & mask);
    for (uint32_t probe = 0U; probe < t->overlay_cap; probe++) {
        ScsiOverlayEntry *e = &t->overlay_table[slot];
        if (e->state == 0U || e->state == 2U) {
            uint8_t *buf = (uint8_t *)malloc(blk_sz);
            if (buf == NULL) {
                return false;
            }
            memcpy(buf, blk, blk_sz);
            e->lba = lba;
            e->data = buf;
            e->state = 1U;
            t->overlay_count++;
            return true;
        }
        if (e->state == 1U && e->lba == lba) {
            memcpy(e->data, blk, blk_sz);
            return true;
        }
        slot = (slot + 1U) & mask;
    }
    return false;
}

static void put_le32(uint8_t dst[4], uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t get_le32(const uint8_t src[4]) {
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static void put_le64(uint8_t dst[8], uint64_t v) {
    for (uint32_t i = 0U; i < 8U; i++) {
        dst[i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static uint64_t get_le64(const uint8_t src[8]) {
    uint64_t v = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        v |= ((uint64_t)src[i]) << (i * 8U);
    }
    return v;
}

static bool overlay_write_block(ScsiDiskTarget *t, uint64_t lba, const uint8_t *blk, uint32_t blk_sz) {
    if (!overlay_put_mem(t, lba, blk, blk_sz)) {
        return false;
    }
    if (t->overlay_fp != NULL) {
        uint8_t lba_le[8];
        put_le64(lba_le, lba);
        if (fseek(t->overlay_fp, 0L, SEEK_END) != 0 ||
            fwrite(lba_le, 1U, 8U, t->overlay_fp) != 8U ||
            fwrite(blk, 1U, blk_sz, t->overlay_fp) != blk_sz) {
            return false;
        }
        fflush(t->overlay_fp);
    }
    return true;
}

static bool target_read_bytes(ScsiDiskTarget *t, uint64_t lba, uint32_t total_bytes,
                              uint32_t blk_sz, uint8_t *dst) {
    if (!t->overlay_enabled) {
        uint64_t byte_off = lba * (uint64_t)blk_sz;
        return (fseek(t->fp, (long)byte_off, SEEK_SET) == 0) &&
               (fread(dst, 1U, total_bytes, t->fp) == total_bytes);
    }

    uint32_t done = 0U;
    uint64_t cur_lba = lba;
    while (done < total_bytes) {
        uint32_t chunk = total_bytes - done;
        if (chunk > blk_sz) {
            chunk = blk_sz;
        }
        ScsiOverlayEntry *e = overlay_find(t, cur_lba);
        if (e != NULL) {
            memcpy(dst + done, e->data, chunk);
        } else {
            uint64_t byte_off = cur_lba * (uint64_t)blk_sz;
            if (fseek(t->fp, (long)byte_off, SEEK_SET) != 0 ||
                fread(dst + done, 1U, chunk, t->fp) != chunk) {
                return false;
            }
        }
        done += chunk;
        cur_lba++;
    }
    return true;
}

static bool target_write_bytes(ScsiDiskTarget *t, uint64_t lba, uint32_t total_bytes,
                               uint32_t blk_sz, const uint8_t *src) {
    if (!t->overlay_enabled) {
        uint64_t byte_off = lba * (uint64_t)blk_sz;
        if (fseek(t->fp, (long)byte_off, SEEK_SET) != 0 ||
            fwrite(src, 1U, total_bytes, t->fp) != total_bytes) {
            return false;
        }
        fflush(t->fp);
        return true;
    }

    uint32_t done = 0U;
    uint64_t cur_lba = lba;
    while (done < total_bytes) {
        uint32_t chunk = total_bytes - done;
        if (chunk >= blk_sz) {
            if (!overlay_write_block(t, cur_lba, src + done, blk_sz)) {
                return false;
            }
            done += blk_sz;
        } else {
            uint8_t *tmp = (uint8_t *)malloc(blk_sz);
            if (tmp == NULL) {
                return false;
            }
            bool ok = target_read_bytes(t, cur_lba, blk_sz, blk_sz, tmp);
            if (ok) {
                memcpy(tmp, src + done, chunk);
                ok = overlay_write_block(t, cur_lba, tmp, blk_sz);
            }
            free(tmp);
            if (!ok) {
                return false;
            }
            done += chunk;
        }
        cur_lba++;
    }
    return true;
}

static uint32_t wd_get_xfer_count(const Wd33c93Scsi *scsi) {
    return ((uint32_t)scsi->regs[WD_REG_XFER_CNT_2] << 16) |
           ((uint32_t)scsi->regs[WD_REG_XFER_CNT_1] << 8)  |
           (uint32_t)scsi->regs[WD_REG_XFER_CNT_0];
}

static void wd_set_xfer_count(Wd33c93Scsi *scsi, uint32_t count) {
    scsi->regs[WD_REG_XFER_CNT_2] = (uint8_t)((count >> 16) & 0xFFU);
    scsi->regs[WD_REG_XFER_CNT_1] = (uint8_t)((count >> 8) & 0xFFU);
    scsi->regs[WD_REG_XFER_CNT_0] = (uint8_t)(count & 0xFFU);
}

static void wd_raise_irq(Wd33c93Scsi *scsi, uint8_t status_code) {
    scsi->regs[WD_REG_STATUS] = status_code;
    scsi->aux_status = (uint8_t)((scsi->aux_status & ~WD_AUX_CIP) | WD_AUX_INT);
    if (scsi->fifo_pos < scsi->fifo_len) {
        scsi->aux_status |= WD_AUX_DBR;
    } else {
        scsi->aux_status &= (uint8_t)~WD_AUX_DBR;
    }
    scsi->irq_pending = true;
}

static void wd_execute_cdb(Wd33c93Scsi *scsi, ScsiDiskTarget *target) {
    const uint8_t *cdb = &scsi->regs[WD_REG_CDB0];
    uint8_t op = cdb[0];
    uint32_t xfer_req = wd_get_xfer_count(scsi);
    uint8_t scsi_status = SCSI_STATUS_GOOD;
    bool dma_enabled = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_DISABLE) == 0U;
    bool dma_transmit = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_TRANSMIT) != 0U;

    scsi->dma_pending = false;

    switch (op) {
    case SCSI_OP_TEST_UNIT_READY:
    case SCSI_OP_REZERO_UNIT:
    case SCSI_OP_START_STOP_UNIT:
    case SCSI_OP_PREVENT_ALLOW_REMOV:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;

    case SCSI_OP_FORMAT_UNIT:
        if (target->read_only && !target->overlay_enabled) {
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        wd_set_xfer_count(scsi, 0U);
        break;

    case SCSI_OP_MODE_SELECT_6: {
        uint32_t param_len = cdb[4];
        if (xfer_req > 0U && xfer_req < param_len) {
            param_len = xfer_req;
        }
        if (param_len > WD33C93_FIFO_SIZE) {
            param_len = WD33C93_FIFO_SIZE;
        }
        if (dma_enabled && dma_transmit && scsi->fifo_len == 0U && param_len > 0U) {
            scsi->dma_pending = true;
            return;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        wd_set_xfer_count(scsi, (xfer_req > param_len) ? (xfer_req - param_len) : 0U);
        break;
    }

    case SCSI_OP_REQUEST_SENSE: {
        uint32_t len = cdb[4];
        if (xfer_req > 0U && xfer_req < len) {
            len = xfer_req;
        }
        if (len > 18U) {
            len = 18U;
        }
        memset(scsi->fifo, 0, len);
        if (len > 0U) {
            scsi->fifo[0] = 0x70U;
        }
        if (len > 7U) {
            scsi->fifo[7] = 10U;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        break;
    }

    case SCSI_OP_INQUIRY: {
        uint8_t inquiry_data[36] = {
            0x00U, 0x00U, 0x02U, 0x02U, 31U, 0x00U, 0x00U, 0x00U,
            'S', 'Y', 'M', 'B', 'O', 'L', 'I', 'C',
            'X', 'L', '1', '2', '0', '0', ' ', 'D',
            'I', 'S', 'K', ' ', ' ', ' ', ' ', ' ',
            '0', '0', '0', '1'
        };
        if (target->is_cdrom) {
            static const char cdrom_prod[] = "XL1200 CD-ROM   ";
            inquiry_data[0] = 0x05U; /* CD-ROM peripheral device type */
            inquiry_data[1] = 0x80U; /* RMB = removable medium */
            memcpy(&inquiry_data[16], cdrom_prod, 16U);
        }
        uint32_t len = cdb[4];
        if (xfer_req > 0U && xfer_req < len) {
            len = xfer_req;
        }
        if (len > (uint32_t)sizeof(inquiry_data)) {
            len = (uint32_t)sizeof(inquiry_data);
        }
        memcpy(scsi->fifo, inquiry_data, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        break;
    }

    case SCSI_OP_MODE_SENSE_6: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t total_blocks = target->size_bytes / blk_sz;
        uint32_t desc_blocks = (total_blocks > 0xFFFFFFU) ? 0xFFFFFFU : (uint32_t)total_blocks;
        uint8_t mode[12];
        mode[0]  = 0x0BU; /* Mode data length = 11 bytes following */
        mode[1]  = 0x00U; /* Medium type */
        mode[2]  = (target->read_only && !target->overlay_enabled) ? 0x80U : 0x00U; /* WP bit */
        mode[3]  = 0x08U; /* Block descriptor length = 8 bytes */
        mode[4]  = 0x00U; /* Density code */
        mode[5]  = (uint8_t)((desc_blocks >> 16) & 0xFFU);
        mode[6]  = (uint8_t)((desc_blocks >> 8) & 0xFFU);
        mode[7]  = (uint8_t)(desc_blocks & 0xFFU);
        mode[8]  = 0x00U; /* Reserved */
        mode[9]  = (uint8_t)((blk_sz >> 16) & 0xFFU);
        mode[10] = (uint8_t)((blk_sz >> 8) & 0xFFU);
        mode[11] = (uint8_t)(blk_sz & 0xFFU);

        uint32_t len = cdb[4];
        if (xfer_req > 0U && xfer_req < len) {
            len = xfer_req;
        }
        if (len > (uint32_t)sizeof(mode)) {
            len = (uint32_t)sizeof(mode);
        }
        memcpy(scsi->fifo, mode, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        break;
    }

    case SCSI_OP_READ_CAPACITY: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t total_blocks = target->size_bytes / blk_sz;
        uint32_t last_lba = (total_blocks > 0U) ? (uint32_t)(total_blocks - 1U) : 0U;
        uint8_t cap[8];
        cap[0] = (uint8_t)((last_lba >> 24) & 0xFFU);
        cap[1] = (uint8_t)((last_lba >> 16) & 0xFFU);
        cap[2] = (uint8_t)((last_lba >> 8) & 0xFFU);
        cap[3] = (uint8_t)(last_lba & 0xFFU);
        cap[4] = (uint8_t)((blk_sz >> 24) & 0xFFU);
        cap[5] = (uint8_t)((blk_sz >> 16) & 0xFFU);
        cap[6] = (uint8_t)((blk_sz >> 8) & 0xFFU);
        cap[7] = (uint8_t)(blk_sz & 0xFFU);

        uint32_t len = (xfer_req > 0U && xfer_req < 8U) ? xfer_req : 8U;
        memcpy(scsi->fifo, cap, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        break;
    }

    case SCSI_OP_READ_6:
    case SCSI_OP_READ_10: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t lba = 0U;
        uint32_t blocks = 0U;

        if (op == SCSI_OP_READ_6) {
            lba = ((uint64_t)(cdb[1] & 0x1FU) << 16) |
                  ((uint64_t)cdb[2] << 8) |
                  (uint64_t)cdb[3];
            blocks = (cdb[4] == 0U) ? 256U : (uint32_t)cdb[4];
        } else {
            lba = ((uint64_t)cdb[2] << 24) |
                  ((uint64_t)cdb[3] << 16) |
                  ((uint64_t)cdb[4] << 8)  |
                  (uint64_t)cdb[5];
            blocks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
        }

        uint64_t byte_off = lba * (uint64_t)blk_sz;
        uint64_t total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;
        if (xfer_req > 0U && (uint64_t)xfer_req < total_bytes) {
            total_bytes = xfer_req;
        }
        if (total_bytes > WD33C93_FIFO_SIZE) {
            total_bytes = WD33C93_FIFO_SIZE;
        }

        if (target->fp == NULL || byte_off > target->size_bytes ||
            total_bytes > (target->size_bytes - byte_off)) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else if (total_bytes > 0U) {
            if (!target_read_bytes(target, lba, (uint32_t)total_bytes, blk_sz, scsi->fifo)) {
                scsi->fifo_pos = 0U;
                scsi->fifo_len = 0U;
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
            } else {
                uint32_t done = (uint32_t)total_bytes;
                scsi->fifo_pos = 0U;
                scsi->fifo_len = done;
                wd_set_xfer_count(scsi, (xfer_req > done) ? (xfer_req - done) : 0U);
            }
        } else {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
        }
        break;
    }

    case SCSI_OP_WRITE_6:
    case SCSI_OP_WRITE_10:
    case SCSI_OP_WRITE_AND_VERIFY_10: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t lba = 0U;
        uint32_t blocks = 0U;

        if (op == SCSI_OP_WRITE_6) {
            lba = ((uint64_t)(cdb[1] & 0x1FU) << 16) |
                  ((uint64_t)cdb[2] << 8) |
                  (uint64_t)cdb[3];
            blocks = (cdb[4] == 0U) ? 256U : (uint32_t)cdb[4];
        } else {
            lba = ((uint64_t)cdb[2] << 24) |
                  ((uint64_t)cdb[3] << 16) |
                  ((uint64_t)cdb[4] << 8)  |
                  (uint64_t)cdb[5];
            blocks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
        }

        uint64_t byte_off = lba * (uint64_t)blk_sz;
        uint64_t total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;
        if (xfer_req > 0U && (uint64_t)xfer_req < total_bytes) {
            total_bytes = xfer_req;
        }
        if (total_bytes > WD33C93_FIFO_SIZE) {
            total_bytes = WD33C93_FIFO_SIZE;
        }

        if (dma_enabled && dma_transmit && scsi->fifo_len == 0U && total_bytes > 0U &&
            (!target->read_only || target->overlay_enabled) && target->fp != NULL &&
            byte_off <= target->size_bytes &&
            total_bytes <= (target->size_bytes - byte_off)) {
            /* Wait for scsi_wd33c93_service_dma() to pull write payload from io_sram */
            scsi->dma_pending = true;
            return;
        }

        if ((target->read_only && !target->overlay_enabled) || target->fp == NULL ||
            byte_off > target->size_bytes ||
            total_bytes > (target->size_bytes - byte_off) ||
            total_bytes > (uint64_t)scsi->fifo_len) {
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else if (total_bytes > 0U) {
            if (!target_write_bytes(target, lba, (uint32_t)total_bytes, blk_sz, scsi->fifo)) {
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
            } else {
                uint32_t done = (uint32_t)total_bytes;
                scsi->fifo_pos = 0U;
                scsi->fifo_len = 0U;
                wd_set_xfer_count(scsi, (xfer_req > done) ? (xfer_req - done) : 0U);
            }
        }
        break;
    }

    case SCSI_OP_VERIFY_10: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t lba = ((uint64_t)cdb[2] << 24) |
                       ((uint64_t)cdb[3] << 16) |
                       ((uint64_t)cdb[4] << 8)  |
                       (uint64_t)cdb[5];
        uint32_t blocks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
        uint64_t byte_off = lba * (uint64_t)blk_sz;
        uint64_t total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        if (target->fp == NULL || byte_off > target->size_bytes ||
            total_bytes > (target->size_bytes - byte_off)) {
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        break;
    }

    default:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi_status = SCSI_STATUS_CHECK_CONDITION;
        break;
    }

    scsi->activity_count++;
    scsi->last_was_write = (op == SCSI_OP_WRITE_6 ||
                            op == SCSI_OP_WRITE_10 ||
                            op == SCSI_OP_WRITE_AND_VERIFY_10);

    scsi->regs[WD_REG_TARGET_LUN] = scsi_status;
    scsi->regs[WD_REG_CMD_PHASE] = 0x60U;

    if (dma_enabled && !dma_transmit && scsi->fifo_len > 0U && scsi_status == SCSI_STATUS_GOOD) {
        /* Defer INT until scsi_wd33c93_service_dma() finishes copying into io_sram */
        scsi->dma_pending = true;
        return;
    }

    scsi->pending_disconnect = true;
    wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
}

static void wd_execute_command(Wd33c93Scsi *scsi, uint8_t cmd) {
    uint8_t opcode = (uint8_t)(cmd & 0x7FU);

    switch (opcode) {
    case WD_CMD_RESET: {
        uint8_t own_id = scsi->regs[WD_REG_OWN_ID];
        uint8_t rst_status = (own_id & 0x08U) ? WD_STAT_RESET_EAF : WD_STAT_RESET_PLAIN;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi->dma_pending = false;
        scsi->pending_disconnect = false;
        scsi->regs[WD_REG_CMD_PHASE] = 0x00U;
        wd_raise_irq(scsi, rst_status);
        break;
    }

    case WD_CMD_ABORT:
    case WD_CMD_ASSERT_ATN:
    case WD_CMD_NEGATE_ACK:
        scsi->aux_status &= (uint8_t)~WD_AUX_CIP;
        break;

    case WD_CMD_DISCONNECT:
        scsi->pending_disconnect = false;
        wd_raise_irq(scsi, WD_STAT_DISCONNECT);
        break;

    case WD_CMD_SELECT_WITH_ATN:
    case WD_CMD_SELECT_WITHOUT_ATN: {
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_DEST_ID] & 0x07U);
        scsi->pending_disconnect = false;
        if (!scsi->targets[target_id].attached) {
            wd_raise_irq(scsi, WD_STAT_SELECT_TIMEOUT);
        } else {
            wd_raise_irq(scsi, WD_STAT_SELECT_OK);
        }
        break;
    }

    case WD_CMD_SELECT_ATN_AND_XFER:
    case WD_CMD_SELECT_NO_ATN_AND_XFER: {
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_DEST_ID] & 0x07U);
        scsi->pending_disconnect = false;
        if (!scsi->targets[target_id].attached) {
            wd_raise_irq(scsi, WD_STAT_SELECT_TIMEOUT);
        } else {
            wd_execute_cdb(scsi, &scsi->targets[target_id]);
        }
        break;
    }

    case WD_CMD_TRANSFER_INFO:
    case WD_CMD_TRANSFER_PAD:
        wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
        break;

    default:
        scsi->aux_status &= (uint8_t)~WD_AUX_CIP;
        break;
    }
}

void scsi_wd33c93_init(Wd33c93Scsi *scsi) {
    if (scsi == NULL) {
        return;
    }
    memset(scsi, 0, sizeof(*scsi));
    scsi_wd33c93_reset(scsi);
}

void scsi_wd33c93_reset(Wd33c93Scsi *scsi) {
    if (scsi == NULL) {
        return;
    }

    scsi->addr_reg = 0U;
    memset(scsi->regs, 0, sizeof(scsi->regs));
    scsi->merlin_ctrl = MERLIN_SCSI_CTRL_DEFAULT;
    scsi->start_wrap = 0U;
    scsi->dma_counter = 0U;
    scsi->overrun_reg = 0x7F80U;
    scsi->trigger_reg = 0x7F80U;
    scsi->fifo_pos = 0U;
    scsi->fifo_len = 0U;
    scsi->regs[WD_REG_STATUS] = WD_STAT_RESET_PLAIN;
    scsi->aux_status = WD_AUX_INT;
    scsi->irq_pending = false;
    scsi->dma_pending = false;
    scsi->pending_disconnect = false;
    scsi->activity_count = 0U;
    scsi->last_was_write = false;
}

IvoryStatus scsi_wd33c93_attach_disk(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS || image_path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    ScsiDiskTarget *t = &scsi->targets[target_id];
    overlay_free(t);
    if (t->fp != NULL) {
        fclose(t->fp);
        t->fp = NULL;
    }
    t->attached = false;
    t->size_bytes = 0U;
    t->is_cdrom = false;

    FILE *fp = fopen(image_path, read_only ? "rb" : "r+b");
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }

    if (fseek(fp, 0L, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    long sz = ftell(fp);
    if (sz < 0L) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    rewind(fp);

    t->fp = fp;
    t->size_bytes = (uint64_t)sz;
    t->block_size = WD33C93_BLOCK_SIZE_BYTES;
    t->attached = true;
    t->read_only = read_only;
    t->is_cdrom = false;
    return IVORY_OK;
}

IvoryStatus scsi_wd33c93_attach_cdrom(Wd33c93Scsi *scsi, uint8_t target_id,
                                      const char *image_path) {
    IvoryStatus st = scsi_wd33c93_attach_disk(scsi, target_id, image_path, true);
    if (st != IVORY_OK) {
        return st;
    }
    scsi->targets[target_id].block_size = WD33C93_CDROM_BLOCK_SIZE;
    scsi->targets[target_id].is_cdrom = true;
    return IVORY_OK;
}

IvoryStatus scsi_wd33c93_attach_disk_overlay(Wd33c93Scsi *scsi, uint8_t target_id,
                                             const char *base_path, const char *overlay_path) {
    IvoryStatus st = scsi_wd33c93_attach_disk(scsi, target_id, base_path, true);
    if (st != IVORY_OK) {
        return st;
    }

    ScsiDiskTarget *t = &scsi->targets[target_id];
    t->read_only = false;
    t->overlay_enabled = true;

    if (overlay_path == NULL) {
        return IVORY_OK;
    }

    static const uint8_t magic[8] = { 'I', 'V', 'O', 'V', 'L', '0', '0', '1' };
    FILE *ofp = fopen(overlay_path, "r+b");
    bool need_header = false;
    if (ofp == NULL) {
        ofp = fopen(overlay_path, "w+b");
        if (ofp == NULL) {
            overlay_free(t);
            fclose(t->fp);
            memset(t, 0, sizeof(*t));
            return IVORY_ERR_IO;
        }
        need_header = true;
    } else {
        if (fseek(ofp, 0L, SEEK_END) != 0) {
            fclose(ofp);
            overlay_free(t);
            fclose(t->fp);
            memset(t, 0, sizeof(*t));
            return IVORY_ERR_IO;
        }
        long osz = ftell(ofp);
        rewind(ofp);
        if (osz == 0L) {
            need_header = true;
        } else if (osz < (long)SCSI_OVERLAY_HEADER_SIZE) {
            fclose(ofp);
            overlay_free(t);
            fclose(t->fp);
            memset(t, 0, sizeof(*t));
            return IVORY_ERR_BAD_FORMAT;
        } else {
            uint8_t hdr[SCSI_OVERLAY_HEADER_SIZE];
            if (fread(hdr, 1U, SCSI_OVERLAY_HEADER_SIZE, ofp) != SCSI_OVERLAY_HEADER_SIZE ||
                memcmp(hdr, magic, 8U) != 0 ||
                get_le32(&hdr[8]) != t->block_size) {
                fclose(ofp);
                overlay_free(t);
                fclose(t->fp);
                memset(t, 0, sizeof(*t));
                return IVORY_ERR_BAD_FORMAT;
            }
            uint8_t *blk_buf = (uint8_t *)malloc(t->block_size);
            if (blk_buf == NULL) {
                fclose(ofp);
                overlay_free(t);
                fclose(t->fp);
                memset(t, 0, sizeof(*t));
                return IVORY_ERR_OOM;
            }
            uint8_t lba_le[8];
            while (fread(lba_le, 1U, 8U, ofp) == 8U) {
                if (fread(blk_buf, 1U, t->block_size, ofp) != t->block_size) {
                    break;
                }
                if (!overlay_put_mem(t, get_le64(lba_le), blk_buf, t->block_size)) {
                    free(blk_buf);
                    fclose(ofp);
                    overlay_free(t);
                    fclose(t->fp);
                    memset(t, 0, sizeof(*t));
                    return IVORY_ERR_OOM;
                }
            }
            free(blk_buf);
            if (fseek(ofp, 0L, SEEK_END) != 0) {
                fclose(ofp);
                overlay_free(t);
                fclose(t->fp);
                memset(t, 0, sizeof(*t));
                return IVORY_ERR_IO;
            }
        }
    }

    if (need_header) {
        uint8_t hdr[SCSI_OVERLAY_HEADER_SIZE];
        memcpy(hdr, magic, 8U);
        put_le32(&hdr[8], t->block_size);
        put_le32(&hdr[12], 0U);
        if (fwrite(hdr, 1U, SCSI_OVERLAY_HEADER_SIZE, ofp) != SCSI_OVERLAY_HEADER_SIZE) {
            fclose(ofp);
            overlay_free(t);
            fclose(t->fp);
            memset(t, 0, sizeof(*t));
            return IVORY_ERR_IO;
        }
        fflush(ofp);
    }

    t->overlay_fp = ofp;
    return IVORY_OK;
}

void scsi_wd33c93_detach_all(Wd33c93Scsi *scsi) {
    if (scsi == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        overlay_free(&scsi->targets[i]);
        if (scsi->targets[i].fp != NULL) {
            fclose(scsi->targets[i].fp);
        }
        memset(&scsi->targets[i], 0, sizeof(scsi->targets[i]));
    }
}

uint32_t scsi_wd33c93_read_port(Wd33c93Scsi *scsi, uint32_t pma) {
    if (scsi == NULL) {
        return 0U;
    }

    if (pma == MERLIN_SCSI_CTRL_PMA) {
        return scsi->merlin_ctrl;
    }
    if (pma == MERLIN_SCSI_START_WRAP_PMA) {
        return scsi->start_wrap;
    }
    if (pma == MERLIN_SCSI_OVERRUN_PMA) {
        return scsi->overrun_reg;
    }
    if (pma == MERLIN_SCSI_TRIGGER_PMA) {
        return scsi->trigger_reg;
    }
    if (pma == MERLIN_SCSI_DMA_COUNTER_PMA) {
        return scsi->dma_counter;
    }

    if (pma >= MERLIN_SCSI_POLL_WRITE_PMA && pma <= (MERLIN_SCSI_POLL_WRITE_PMA + 0x1FU)) {
        uint32_t reg = pma - MERLIN_SCSI_POLL_WRITE_PMA;
        return scsi->regs[reg];
    }

    if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0x1FU)) {
        uint32_t reg = pma - MERLIN_SCSI_POLL_READ_PMA;
        if (reg == WD_REG_AUX_STATUS) {
            return scsi->aux_status;
        }
        if (reg == WD_REG_STATUS) {
            uint8_t stat = scsi->regs[WD_REG_STATUS];
            scsi->aux_status &= (uint8_t)~WD_AUX_INT;
            scsi->irq_pending = false;
            return stat;
        }
        if (reg == WD_REG_DATA) {
            if (scsi->fifo_pos < scsi->fifo_len) {
                uint8_t b = scsi->fifo[scsi->fifo_pos++];
                if (scsi->fifo_pos >= scsi->fifo_len) {
                    scsi->fifo_pos = 0U;
                    scsi->fifo_len = 0U;
                    scsi->aux_status &= (uint8_t)~WD_AUX_DBR;
                }
                return b;
            }
            return scsi->regs[WD_REG_DATA];
        }
        return scsi->regs[reg];
    }

    return 0U;
}

void scsi_wd33c93_write_port(Wd33c93Scsi *scsi, uint32_t pma, uint32_t value) {
    if (scsi == NULL) {
        return;
    }

    if (pma == MERLIN_SCSI_CTRL_PMA) {
        uint32_t prev = scsi->merlin_ctrl;
        scsi->merlin_ctrl = value & 0xFFU;
        if ((value & MERLIN_SCSI_CTRL_RESET_BUS) != 0U ||
            (value & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) == 0U) {
            scsi->regs[WD_REG_STATUS] = WD_STAT_RESET_PLAIN;
            scsi->aux_status = WD_AUX_INT;
            scsi->irq_pending = false;
            scsi->dma_pending = false;
            scsi->pending_disconnect = false;
        } else if ((prev & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) == 0U &&
                   (value & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) != 0U) {
            /* Releasing hardware reset sets WD33C93 reset-complete interrupt */
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi->dma_pending = false;
            scsi->pending_disconnect = false;
            wd_raise_irq(scsi, WD_STAT_RESET_PLAIN);
        }
        return;
    }
    if (pma == MERLIN_SCSI_START_WRAP_PMA) {
        scsi->start_wrap = value;
        scsi->dma_counter = ((value & 0x07U) << 12) | (scsi->dma_counter & 0x0FFFU);
        return;
    }
    if (pma == MERLIN_SCSI_OVERRUN_PMA) {
        scsi->overrun_reg = value;
        return;
    }
    if (pma == MERLIN_SCSI_TRIGGER_PMA) {
        scsi->trigger_reg = value;
        return;
    }
    if (pma == MERLIN_SCSI_DMA_COUNTER_PMA) {
        uint32_t start_seg = scsi->start_wrap & 0x07U;
        scsi->dma_counter = (start_seg << 12) | (value & 0x0FFFU);
        return;
    }

    if (pma >= MERLIN_SCSI_POLL_WRITE_PMA && pma <= (MERLIN_SCSI_POLL_WRITE_PMA + 0x1FU)) {
        uint32_t reg = pma - MERLIN_SCSI_POLL_WRITE_PMA;
        uint8_t val8 = (uint8_t)(value & 0xFFU);
        scsi->addr_reg = (uint8_t)reg;
        if (reg == WD_REG_COMMAND) {
            scsi->regs[WD_REG_COMMAND] = val8;
            wd_execute_command(scsi, val8);
        } else if (reg == WD_REG_DATA) {
            scsi->regs[WD_REG_DATA] = val8;
            if (scsi->fifo_len < WD33C93_FIFO_SIZE) {
                scsi->fifo[scsi->fifo_len++] = val8;
            }
        } else if (reg < 32U) {
            scsi->regs[reg] = val8;
        }
        return;
    }

    if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0x1FU)) {
        scsi->addr_reg = (uint8_t)(pma - MERLIN_SCSI_POLL_READ_PMA);
        return;
    }
}

void scsi_wd33c93_service_dma(Wd33c93Scsi *scsi, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (scsi == NULL) {
        return;
    }

    /*
     * Stage 2 of WD33C93A SELECT_AND_TRANSFER: after guest reads WD_REG_STATUS
     * (0x16) clearing AUX_STATUS.INT, raise follow-up WD_STAT_DISCONNECT (0x85)
     * even if guest has already restored DMA_DISABLE=1 (0xB7).
     */
    if (scsi->pending_disconnect && (scsi->aux_status & WD_AUX_INT) == 0U) {
        scsi->pending_disconnect = false;
        wd_raise_irq(scsi, WD_STAT_DISCONNECT);
        return;
    }

    if (io_sram == NULL || io_sram_words == 0U || !scsi->dma_pending) {
        return;
    }
    if ((scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_DISABLE) != 0U) {
        return;
    }

    uint32_t start_seg = scsi->start_wrap & 0x07U;
    uint32_t wrap_seg = (scsi->start_wrap >> 3) & 0x07U;
    uint32_t idx = scsi->dma_counter & 0x7FFFU;
    bool dma_transmit = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_TRANSMIT) != 0U;

    if (!dma_transmit) {
        /*
         * SCSI -> Board 0 SRAM DMA read:
         * Pack bytes in standard little-endian 32-bit DTP_FIXNUM words per
         * merlin-scsi-disk-driver.lisp:244-254,518-536; dma_counter is a
         * 15-bit 32-bit word offset into io_sram[0..0x7FFF].
         */
        uint32_t n = (scsi->fifo_len > scsi->fifo_pos) ? (scsi->fifo_len - scsi->fifo_pos) : 0U;
        uint32_t off = 0U;

        while (off < n) {
            uint32_t w = 0U;
            for (uint32_t lane = 0U; lane < 4U && (off + lane) < n; lane++) {
                w |= ((uint32_t)scsi->fifo[scsi->fifo_pos + off + lane]) << (lane * 8U);
            }
            if (idx < io_sram_words) {
                io_sram[idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, w);
            }
            idx = (idx + 1U) & 0x7FFFU;
            if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
                idx = start_seg << 12;
            }
            off += 4U;
        }

        scsi->dma_counter = idx;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi->aux_status &= (uint8_t)~WD_AUX_DBR;
        scsi->dma_pending = false;
        scsi->pending_disconnect = true;
        wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
    } else {
        /*
         * Board 0 SRAM -> SCSI DMA write:
         * Pull write payload from io_sram[dma_counter..] into fifo and complete CDB.
         */
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_DEST_ID] & 0x07U);
        ScsiDiskTarget *target = &scsi->targets[target_id];
        const uint8_t *cdb = &scsi->regs[WD_REG_CDB0];
        uint8_t op = cdb[0];
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t total_bytes = 0U;
        if (op == SCSI_OP_MODE_SELECT_6) {
            total_bytes = cdb[4];
        } else {
            uint32_t blocks = 0U;
            if (op == SCSI_OP_WRITE_6) {
                blocks = (cdb[4] == 0U) ? 256U : (uint32_t)cdb[4];
            } else if (op == SCSI_OP_WRITE_10 || op == SCSI_OP_WRITE_AND_VERIFY_10) {
                blocks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
            }
            total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;
        }
        uint32_t xfer_req = wd_get_xfer_count(scsi);
        if (xfer_req > 0U && (uint64_t)xfer_req < total_bytes) {
            total_bytes = xfer_req;
        }
        if (total_bytes > WD33C93_FIFO_SIZE) {
            total_bytes = WD33C93_FIFO_SIZE;
        }

        uint32_t n = (uint32_t)total_bytes;
        uint32_t off = 0U;
        while (off < n) {
            uint32_t w = (idx < io_sram_words) ? io_sram[idx].q.pointer : 0U;
            for (uint32_t lane = 0U; lane < 4U && (off + lane) < n; lane++) {
                scsi->fifo[off + lane] = (uint8_t)((w >> (lane * 8U)) & 0xFFU);
            }
            idx = (idx + 1U) & 0x7FFFU;
            if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
                idx = start_seg << 12;
            }
            off += 4U;
        }

        scsi->dma_counter = idx;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = n;
        scsi->dma_pending = false;
        if (target->attached) {
            wd_execute_cdb(scsi, target);
        }
    }
}
