/*
 * SPDX-License-Identifier: MIT
 *
 * scsi_wd33c93.c — Western Digital WD33C93A SCSI Controller & Multi-Device Backend
 *                  (1280B Disk, 2048B CD-ROM, Copy-on-Write Overlay, SIMH .tap Tape)
 *
 * From-scratch implementation documented from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp
 *   - genera-original/sys.sct/sys/scsi-tools.lisp
 *   - genera-original/sys.sct/lmtape/scsi-tape.lisp
 */

#include "emu_io.h"
#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

#define WD33C93_BLOCK_SIZE_BYTES  1280U
#define WD33C93_MISTER_VHD_STRIDE 1536U /* MiSTer FPGA .vhd: 1280B FEP page + 256B pad (3x512B) */
#define WD33C93_CDROM_BLOCK_SIZE  2048U
#define WD33C93_CDROM_RAW_2352    2352U
#define WD33C93_CDROM_RAW_2336    2336U
#define SCSI_OVERLAY_HEADER_SIZE 16U
#define SCSI_OVERLAY_INIT_CAP    256U

/* SIMH .tap record markers (little-endian 32-bit words) */
#define SIMH_TAP_MARK_EOF        UINT32_C(0x00000000)
#define SIMH_TAP_MARK_EOM        UINT32_C(0xFFFFFFFF)
#define SIMH_TAP_MARK_ERASE_GAP  UINT32_C(0xFFFFFFFE)
#define SIMH_TAP_LEN_MASK        UINT32_C(0x00FFFFFF)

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
#define WD_REG_COMMAND           0x18U
#define WD_REG_DATA              0x19U
#define WD_REG_INT_STREAM_FLAGS  0x1AU /* Internal streaming/pause flags (not bus-visible) */
#define WD_REG_INT_ACTIVE_TARGET 0x1DU /* Internal active target latch (not bus-visible) */
#define WD_REG_INT_QUEUED_STATUS 0x1EU /* Internal queued follow-up status (not bus-visible) */
#define WD_REG_AUX_STATUS        0x1FU

/* Internal streaming/pause flags stored in WD_REG_INT_STREAM_FLAGS */
#define WD_STREAM_BLOCK_READ     UINT8_C(0x01)
#define WD_STREAM_BLOCK_WRITE    UINT8_C(0x02)
#define WD_STREAM_PAUSED         UINT8_C(0x04)
#define WD_STREAM_DIR_IN         UINT8_C(0x08)
#define WD_STREAM_DIR_OUT        UINT8_C(0x10)
#define WD_STREAM_BLOCK_MASK     (WD_STREAM_BLOCK_READ | WD_STREAM_BLOCK_WRITE)

/* WD33C93 Control Register bits */
#define WD_CTRL_EDI              UINT8_C(0x08) /* CONTROL<3>: Ending Disconnect Interrupt */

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
#define WD_STAT_PAUSED_DATA_OUT  UINT8_C(0x48) /* 0x48 | #b000: paused/unexpected Data-Out */
#define WD_STAT_PAUSED_DATA_IN   UINT8_C(0x49) /* 0x48 | #b001: paused/unexpected Data-In */
#define WD_STAT_DISCONNECT       UINT8_C(0x85)

/* Merlin SCSI Control Register bits (merlin-scsi-hardware.lisp:111-118) */
#define MERLIN_SCSI_CTRL_INHIBIT_WD_RESET UINT32_C(0x01)
#define MERLIN_SCSI_CTRL_RESET_BUS        UINT32_C(0x08)
#define MERLIN_SCSI_CTRL_DMA_TRANSMIT     UINT32_C(0x40)
#define MERLIN_SCSI_CTRL_DMA_DISABLE      UINT32_C(0x80)
#define MERLIN_SCSI_CTRL_DEFAULT          UINT32_C(0xB7)

/* Standard SCSI-1 CDB opcodes (scsi-tools.lisp) */
#define SCSI_OP_TEST_UNIT_READY     0x00U
#define SCSI_OP_REZERO_UNIT         0x01U /* REWIND for sequential tape */
#define SCSI_OP_REQUEST_SENSE       0x03U
#define SCSI_OP_FORMAT_UNIT         0x04U
#define SCSI_OP_READ_BLOCK_LIMITS   0x05U /* Sequential tape */
#define SCSI_OP_READ_6              0x08U
#define SCSI_OP_WRITE_6             0x0AU
#define SCSI_OP_WRITE_FILEMARKS     0x10U /* Sequential tape */
#define SCSI_OP_SPACE               0x11U /* Sequential tape */
#define SCSI_OP_INQUIRY             0x12U
#define SCSI_OP_MODE_SELECT_6       0x15U
#define SCSI_OP_ERASE               0x19U /* Sequential tape */
#define SCSI_OP_MODE_SENSE_6        0x1AU
#define SCSI_OP_START_STOP_UNIT     0x1BU /* LOAD_UNLOAD for sequential tape */
#define SCSI_OP_PREVENT_ALLOW_REMOV 0x1EU
#define SCSI_OP_READ_CAPACITY       0x25U
#define SCSI_OP_READ_10             0x28U
#define SCSI_OP_WRITE_10            0x2AU
#define SCSI_OP_WRITE_AND_VERIFY_10 0x2EU
#define SCSI_OP_VERIFY_10           0x2FU

#define SCSI_STATUS_GOOD            0x00U
#define SCSI_STATUS_CHECK_CONDITION 0x02U

/* Standard SCSI-1 Sense Keys (scsi-tools.lisp:373-377) */
#define SCSI_SK_NO_SENSE            0x00U
#define SCSI_SK_NOT_READY           0x02U
#define SCSI_SK_MEDIUM_ERROR        0x03U
#define SCSI_SK_ILLEGAL_REQUEST     0x05U
#define SCSI_SK_UNIT_ATTENTION      0x06U
#define SCSI_SK_DATA_PROTECT        0x07U
#define SCSI_SK_BLANK_CHECK         0x08U

/* -------------------------------------------------------------------------- *
 * Extended Sense Helpers                                                     *
 * -------------------------------------------------------------------------- */

static void scsi_clear_sense(ScsiDiskTarget *t) {
    t->sense_key = SCSI_SK_NO_SENSE;
    t->sense_asc = 0U;
    t->sense_ascq = 0U;
    t->sense_info = 0U;
    t->sense_filemark = false;
    t->sense_eom = false;
    t->sense_ili = false;
    t->sense_valid = false;
}

static void scsi_set_sense(ScsiDiskTarget *t, uint8_t key, uint8_t asc, uint8_t ascq,
                           bool valid, uint32_t info, bool fm, bool eom, bool ili) {
    t->sense_key = key;
    t->sense_asc = asc;
    t->sense_ascq = ascq;
    t->sense_info = info;
    t->sense_filemark = fm;
    t->sense_eom = eom;
    t->sense_ili = ili;
    t->sense_valid = valid;
}

/* -------------------------------------------------------------------------- *
 * Sparse Copy-On-Write Disk Overlay Helpers                                  *
 * -------------------------------------------------------------------------- */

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
        if (emu_fseek64(t->overlay_fp, 0U, SEEK_END) != 0 ||
            fwrite(lba_le, 1U, 8U, t->overlay_fp) != 8U ||
            fwrite(blk, 1U, blk_sz, t->overlay_fp) != blk_sz) {
            return false;
        }
        fflush(t->overlay_fp);
    }
    return true;
}

static uint32_t target_backing_stride(const ScsiDiskTarget *t, uint32_t blk_sz) {
    if (t != NULL && (uint32_t)t->backing_stride >= blk_sz) {
        return (uint32_t)t->backing_stride;
    }
    return blk_sz;
}

/*
 * Detect MiSTer FPGA XL1200 padded .vhd images: each 1280-byte FEPFS page is
 * stored in a 1536-byte slot (3 x 512B SD sectors, 256 trailing filler bytes),
 * placing consecutive LABL label copies at offsets 0x0000 and 0x0600 rather
 * than 0x0000 and 0x0500.
 */
static uint16_t detect_mister_vhd_stride(FILE *fp, uint64_t file_size) {
    if (fp == NULL || file_size < (uint64_t)WD33C93_MISTER_VHD_STRIDE * 2U ||
        (file_size % (uint64_t)WD33C93_MISTER_VHD_STRIDE) != 0U) {
        return (uint16_t)WD33C93_BLOCK_SIZE_BYTES;
    }
    uint8_t m0[4], m_raw[4], m_vhd[4];
    if (emu_pread(fp, m0, 4U, 0U) == 4 &&
        emu_pread(fp, m_raw, 4U, WD33C93_BLOCK_SIZE_BYTES) == 4 &&
        emu_pread(fp, m_vhd, 4U, WD33C93_MISTER_VHD_STRIDE) == 4 &&
        memcmp(m0, "LABL", 4U) == 0 &&
        memcmp(m_vhd, "LABL", 4U) == 0 &&
        memcmp(m_raw, "LABL", 4U) != 0) {
        return (uint16_t)WD33C93_MISTER_VHD_STRIDE;
    }
    return (uint16_t)WD33C93_BLOCK_SIZE_BYTES;
}

static bool target_read_bytes(ScsiDiskTarget *t, uint64_t lba, uint32_t total_bytes,
                              uint32_t blk_sz, uint8_t *dst) {
    if (t == NULL || t->fp == NULL) {
        return false;
    }
    uint32_t stride = target_backing_stride(t, blk_sz);
    uint32_t data_off = (uint32_t)t->backing_data_offset;
    uint64_t start_lba = (uint64_t)t->backing_start_lba;
    if (!t->overlay_enabled && stride == blk_sz && data_off == 0U && start_lba == 0U) {
        uint64_t byte_off = lba * (uint64_t)blk_sz;
        return emu_pread(t->fp, dst, (size_t)total_bytes, byte_off) == (int64_t)total_bytes;
    }

    uint32_t done = 0U;
    uint64_t cur_lba = lba;
    while (done < total_bytes) {
        uint32_t chunk = total_bytes - done;
        if (chunk > blk_sz) {
            chunk = blk_sz;
        }
        ScsiOverlayEntry *e = t->overlay_enabled ? overlay_find(t, cur_lba) : NULL;
        if (e != NULL) {
            memcpy(dst + done, e->data, chunk);
        } else {
            uint64_t byte_off = (start_lba + cur_lba) * (uint64_t)stride + (uint64_t)data_off;
            if (emu_pread(t->fp, dst + done, (size_t)chunk, byte_off) != (int64_t)chunk) {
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
    if (t == NULL || t->fp == NULL) {
        return false;
    }
    uint32_t stride = target_backing_stride(t, blk_sz);
    if (!t->overlay_enabled) {
        if (stride == blk_sz) {
            uint64_t byte_off = lba * (uint64_t)blk_sz;
            return emu_pwrite(t->fp, src, (size_t)total_bytes, byte_off) == (int64_t)total_bytes;
        }
        uint32_t done = 0U;
        uint64_t cur_lba = lba;
        while (done < total_bytes) {
            uint32_t chunk = total_bytes - done;
            if (chunk > blk_sz) {
                chunk = blk_sz;
            }
            uint64_t byte_off = cur_lba * (uint64_t)stride;
            if (emu_pwrite(t->fp, src + done, (size_t)chunk, byte_off) != (int64_t)chunk) {
                return false;
            }
            done += chunk;
            cur_lba++;
        }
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

static bool target_read_byte_range(ScsiDiskTarget *t, uint64_t base_lba,
                                   uint64_t rel_byte_off, uint32_t len,
                                   uint32_t blk_sz, uint8_t *dst) {
    uint8_t stack_blk[WD33C93_CDROM_BLOCK_SIZE];
    uint32_t done = 0U;
    uint64_t cur_off = rel_byte_off;

    while (done < len) {
        uint64_t cur_lba = base_lba + (cur_off / (uint64_t)blk_sz);
        uint32_t in_blk = (uint32_t)(cur_off % (uint64_t)blk_sz);
        uint32_t take = len - done;

        if (in_blk == 0U && take >= blk_sz) {
            uint32_t run_bytes = (take / blk_sz) * blk_sz;
            if (!target_read_bytes(t, cur_lba, run_bytes, blk_sz, dst + done)) {
                return false;
            }
            done += run_bytes;
            cur_off += (uint64_t)run_bytes;
        } else {
            uint32_t avail = blk_sz - in_blk;
            if (take > avail) {
                take = avail;
            }
            uint8_t *tmp = (blk_sz <= sizeof(stack_blk)) ? stack_blk : (uint8_t *)malloc(blk_sz);
            if (tmp == NULL) {
                return false;
            }
            bool ok = target_read_bytes(t, cur_lba, blk_sz, blk_sz, tmp);
            if (ok) {
                memcpy(dst + done, tmp + in_blk, take);
            }
            if (tmp != stack_blk) {
                free(tmp);
            }
            if (!ok) {
                return false;
            }
            done += take;
            cur_off += (uint64_t)take;
        }
    }
    return true;
}

static bool target_write_byte_range(ScsiDiskTarget *t, uint64_t base_lba,
                                    uint64_t rel_byte_off, uint32_t len,
                                    uint32_t blk_sz, const uint8_t *src) {
    uint8_t stack_blk[WD33C93_CDROM_BLOCK_SIZE];
    uint32_t done = 0U;
    uint64_t cur_off = rel_byte_off;

    while (done < len) {
        uint64_t cur_lba = base_lba + (cur_off / (uint64_t)blk_sz);
        uint32_t in_blk = (uint32_t)(cur_off % (uint64_t)blk_sz);
        uint32_t take = len - done;

        if (in_blk == 0U && take >= blk_sz) {
            uint32_t run_bytes = (take / blk_sz) * blk_sz;
            if (!target_write_bytes(t, cur_lba, run_bytes, blk_sz, src + done)) {
                return false;
            }
            done += run_bytes;
            cur_off += (uint64_t)run_bytes;
        } else {
            uint32_t avail = blk_sz - in_blk;
            if (take > avail) {
                take = avail;
            }
            uint8_t *tmp = (blk_sz <= sizeof(stack_blk)) ? stack_blk : (uint8_t *)malloc(blk_sz);
            if (tmp == NULL) {
                return false;
            }
            bool ok = target_read_bytes(t, cur_lba, blk_sz, blk_sz, tmp);
            if (ok) {
                memcpy(tmp + in_blk, src + done, take);
                ok = target_write_bytes(t, cur_lba, blk_sz, blk_sz, tmp);
            }
            if (tmp != stack_blk) {
                free(tmp);
            }
            if (!ok) {
                return false;
            }
            done += take;
            cur_off += (uint64_t)take;
        }
    }
    return true;
}

/* -------------------------------------------------------------------------- *
 * SIMH .tap Sequential Tape Helpers                                          *
 * -------------------------------------------------------------------------- */

static bool tap_write_u32_at(FILE *fp, uint64_t pos, uint32_t val) {
    uint8_t buf[4];
    put_le32(buf, val);
    return (emu_fseek64(fp, pos, SEEK_SET) == 0) &&
           (fwrite(buf, 1U, 4U, fp) == 4U);
}

static bool tap_read_u32_at(FILE *fp, uint64_t pos, uint32_t *out) {
    uint8_t buf[4];
    if (emu_fseek64(fp, pos, SEEK_SET) != 0 || fread(buf, 1U, 4U, fp) != 4U) {
        return false;
    }
    *out = get_le32(buf);
    return true;
}

static bool tap_write_eom_and_truncate(ScsiDiskTarget *t) {
    if (t->fp == NULL) {
        return false;
    }
    if (!tap_write_u32_at(t->fp, t->tape_pos, SIMH_TAP_MARK_EOM)) {
        return false;
    }
    if (emu_ftruncate64(t->fp, t->tape_pos + 4U) != 0) {
        return false;
    }
    t->size_bytes = t->tape_pos + 4U;
    return true;
}

static bool tap_write_record(ScsiDiskTarget *t, const uint8_t *data, uint32_t len) {
    if (t->fp == NULL || len == 0U || len > SIMH_TAP_LEN_MASK) {
        return false;
    }
    uint8_t hdr[4];
    put_le32(hdr, len);
    if (emu_fseek64(t->fp, t->tape_pos, SEEK_SET) != 0 ||
        fwrite(hdr, 1U, 4U, t->fp) != 4U ||
        fwrite(data, 1U, len, t->fp) != len) {
        return false;
    }
    uint32_t padded = (len + 1U) & ~1U;
    if (padded > len) {
        uint8_t pad = 0U;
        if (fwrite(&pad, 1U, 1U, t->fp) != 1U) {
            return false;
        }
    }
    if (fwrite(hdr, 1U, 4U, t->fp) != 4U) {
        return false;
    }
    t->tape_pos += 8U + (uint64_t)padded;
    t->tape_bot = false;
    t->tape_eom = false;
    return true;
}

typedef enum TapNextKind {
    TAP_NEXT_EOM  = 0,
    TAP_NEXT_MARK = 1,
    TAP_NEXT_DATA = 2
} TapNextKind;

/*
 * Inspect next SIMH .tap record at t->tape_pos (skipping any erase gaps).
 * For TAP_NEXT_DATA, fills *out_len (exact record bytes) and *out_data_pos
 * (file offset of first data byte), and *out_next_pos (file offset after trailer).
 * For TAP_NEXT_MARK, fills *out_next_pos = file offset after the 4-byte tape mark.
 */
static TapNextKind tap_peek_next(ScsiDiskTarget *t, uint32_t *out_len,
                                 uint64_t *out_data_pos, uint64_t *out_next_pos) {
    if (t->fp == NULL) {
        return TAP_NEXT_EOM;
    }
    for (;;) {
        uint32_t hdr = 0U;
        if (!tap_read_u32_at(t->fp, t->tape_pos, &hdr)) {
            return TAP_NEXT_EOM;
        }
        if (hdr == SIMH_TAP_MARK_ERASE_GAP) {
            t->tape_pos += 4U;
            continue;
        }
        if (hdr == SIMH_TAP_MARK_EOM) {
            return TAP_NEXT_EOM;
        }
        if (hdr == SIMH_TAP_MARK_EOF) {
            if (out_len != NULL) *out_len = 0U;
            if (out_data_pos != NULL) *out_data_pos = t->tape_pos;
            if (out_next_pos != NULL) *out_next_pos = t->tape_pos + 4U;
            return TAP_NEXT_MARK;
        }
        uint32_t rec_len = hdr & SIMH_TAP_LEN_MASK;
        uint32_t padded = (rec_len + 1U) & ~1U;
        if (out_len != NULL) *out_len = rec_len;
        if (out_data_pos != NULL) *out_data_pos = t->tape_pos + 4U;
        if (out_next_pos != NULL) *out_next_pos = t->tape_pos + 8U + (uint64_t)padded;
        return TAP_NEXT_DATA;
    }
}

/*
 * Step backward one SIMH .tap element from t->tape_pos.
 * Returns TAP_NEXT_EOM if already at BOT (tape_pos == 0), TAP_NEXT_MARK if stepped
 * backward over a tape mark, or TAP_NEXT_DATA if stepped backward over a data record.
 */
static TapNextKind tap_step_prev(ScsiDiskTarget *t) {
    if (t->fp == NULL || t->tape_pos < 4U) {
        t->tape_pos = 0U;
        t->tape_bot = true;
        return TAP_NEXT_EOM;
    }
    for (;;) {
        if (t->tape_pos < 4U) {
            t->tape_pos = 0U;
            t->tape_bot = true;
            return TAP_NEXT_EOM;
        }
        uint32_t trl = 0U;
        if (!tap_read_u32_at(t->fp, t->tape_pos - 4U, &trl)) {
            t->tape_pos = 0U;
            t->tape_bot = true;
            return TAP_NEXT_EOM;
        }
        if (trl == SIMH_TAP_MARK_ERASE_GAP || trl == SIMH_TAP_MARK_EOM) {
            t->tape_pos -= 4U;
            t->tape_bot = (t->tape_pos == 0U);
            continue;
        }
        if (trl == SIMH_TAP_MARK_EOF) {
            t->tape_pos -= 4U;
            t->tape_bot = (t->tape_pos == 0U);
            t->tape_eom = false;
            return TAP_NEXT_MARK;
        }
        uint32_t rec_len = trl & SIMH_TAP_LEN_MASK;
        uint32_t padded = (rec_len + 1U) & ~1U;
        uint64_t step = 8U + (uint64_t)padded;
        if (t->tape_pos <= step) {
            t->tape_pos = 0U;
            t->tape_bot = true;
        } else {
            t->tape_pos -= step;
            t->tape_bot = false;
        }
        t->tape_eom = false;
        return TAP_NEXT_DATA;
    }
}

/* -------------------------------------------------------------------------- *
 * WD33C93A Register & CDB Execution                                          *
 * -------------------------------------------------------------------------- */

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
    if ((scsi->regs[WD_REG_INT_STREAM_FLAGS] & WD_STREAM_BLOCK_MASK) == 0U &&
        scsi->fifo_pos < scsi->fifo_len) {
        scsi->aux_status |= WD_AUX_DBR;
    } else {
        scsi->aux_status &= (uint8_t)~WD_AUX_DBR;
    }
    scsi->irq_pending = true;
}

static void wd_finish_select_xfer(Wd33c93Scsi *scsi, uint8_t scsi_status) {
    scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
    scsi->regs[WD_REG_TARGET_LUN] = scsi_status;
    scsi->regs[WD_REG_CMD_PHASE] = 0x60U;
    if ((scsi->regs[WD_REG_CONTROL] & WD_CTRL_EDI) == 0U) {
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = WD_STAT_DISCONNECT;
        scsi->pending_disconnect = true;
    } else {
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
        scsi->pending_disconnect = false;
    }
    wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
}

static void wd_decode_block_cdb(const uint8_t *cdb, uint64_t *out_lba, uint32_t *out_blocks) {
    uint8_t op = cdb[0];
    if (op == SCSI_OP_READ_6 || op == SCSI_OP_WRITE_6) {
        *out_lba = ((uint64_t)(cdb[1] & 0x1FU) << 16) |
                   ((uint64_t)cdb[2] << 8) |
                   (uint64_t)cdb[3];
        *out_blocks = (cdb[4] == 0U) ? 256U : (uint32_t)cdb[4];
    } else {
        *out_lba = ((uint64_t)cdb[2] << 24) |
                   ((uint64_t)cdb[3] << 16) |
                   ((uint64_t)cdb[4] << 8)  |
                   (uint64_t)cdb[5];
        *out_blocks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
    }
}

static uint8_t wd_execute_tape_cdb(Wd33c93Scsi *scsi, ScsiDiskTarget *target,
                                   bool dma_enabled, bool dma_transmit,
                                   uint32_t xfer_req, bool *out_deferred) {
    const uint8_t *cdb = &scsi->regs[WD_REG_CDB0];
    uint8_t op = cdb[0];
    uint8_t scsi_status = SCSI_STATUS_GOOD;
    *out_deferred = false;

    if (op != SCSI_OP_REQUEST_SENSE && op != SCSI_OP_INQUIRY) {
        scsi_clear_sense(target);
    }

    /* Offline / unloaded media check for media-accessing commands */
    if (!target->tape_loaded &&
        op != SCSI_OP_INQUIRY && op != SCSI_OP_REQUEST_SENSE &&
        op != SCSI_OP_START_STOP_UNIT && op != SCSI_OP_PREVENT_ALLOW_REMOV) {
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi_set_sense(target, SCSI_SK_NOT_READY, 0x3AU, 0x00U, false, 0U, false, false, false);
        return SCSI_STATUS_CHECK_CONDITION;
    }

    switch (op) {
    case SCSI_OP_TEST_UNIT_READY:
    case SCSI_OP_PREVENT_ALLOW_REMOV:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;

    case SCSI_OP_REZERO_UNIT: /* REWIND (0x01) */
        target->tape_pos = 0U;
        target->tape_bot = true;
        target->tape_eom = false;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;

    case SCSI_OP_START_STOP_UNIT: { /* LOAD_UNLOAD (0x1B) */
        bool load = (cdb[4] & 0x01U) != 0U;
        target->tape_loaded = load;
        if (load) {
            target->tape_pos = 0U;
            target->tape_bot = true;
            target->tape_eom = false;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;
    }

    case SCSI_OP_READ_BLOCK_LIMITS: {
        static const uint8_t limits[6] = {
            0x00U,
            0x01U, 0x00U, 0x00U, /* max block length = 65536 */
            0x00U, 0x01U         /* min block length = 1 */
        };
        uint32_t len = (xfer_req > 0U && xfer_req < 6U) ? xfer_req : 6U;
        memcpy(scsi->fifo, limits, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        if (!(dma_enabled && !dma_transmit)) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
        break;
    }

    case SCSI_OP_INQUIRY: {
        static const uint8_t tape_inquiry[36] = {
            0x01U, 0x80U, 0x02U, 0x02U, 31U, 0x00U, 0x00U, 0x00U,
            'S', 'Y', 'M', 'B', 'O', 'L', 'I', 'C',
            'E', 'X', 'A', 'B', 'Y', 'T', 'E', '-',
            '8', '2', '0', '0', ' ', ' ', ' ', ' ',
            '1', '.', '0', ' '
        };
        uint32_t len = cdb[4];
        if (xfer_req > 0U && xfer_req < len) {
            len = xfer_req;
        }
        if (len > (uint32_t)sizeof(tape_inquiry)) {
            len = (uint32_t)sizeof(tape_inquiry);
        }
        memcpy(scsi->fifo, tape_inquiry, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        if (!(dma_enabled && !dma_transmit)) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
        break;
    }

    case SCSI_OP_MODE_SENSE_6: {
        uint8_t mode[12];
        mode[0]  = 0x0BU; /* Mode data length = 11 bytes following */
        mode[1]  = 0x00U; /* Medium type */
        mode[2]  = (uint8_t)((target->read_only ? 0x80U : 0x00U) |
                             ((target->tape_buffered_mode & 0x07U) << 4));
        mode[3]  = 0x08U; /* Block descriptor length = 8 bytes */
        mode[4]  = target->tape_density;
        mode[5]  = 0x00U; /* Number of blocks (0 = sequential / unspecified) */
        mode[6]  = 0x00U;
        mode[7]  = 0x00U;
        mode[8]  = 0x00U; /* Reserved */
        mode[9]  = (uint8_t)((target->tape_block_len >> 16) & 0xFFU);
        mode[10] = (uint8_t)((target->tape_block_len >> 8) & 0xFFU);
        mode[11] = (uint8_t)(target->tape_block_len & 0xFFU);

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
        if (!(dma_enabled && !dma_transmit)) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
        break;
    }

    case SCSI_OP_MODE_SELECT_6: {
        uint32_t param_len = cdb[4];
        if (param_len > WD33C93_FIFO_SIZE) {
            param_len = WD33C93_FIFO_SIZE;
        }
        if (dma_enabled && dma_transmit && scsi->fifo_len == 0U && param_len > 0U) {
            scsi->dma_pending = true;
            *out_deferred = true;
            return SCSI_STATUS_GOOD;
        }
        uint32_t avail = (param_len < scsi->fifo_len) ? param_len : scsi->fifo_len;
        if (avail >= 4U) {
            target->tape_buffered_mode = (uint8_t)((scsi->fifo[2] >> 4) & 0x07U);
            uint8_t bd_len = scsi->fifo[3];
            if (bd_len >= 8U && avail >= 12U) {
                target->tape_density = scsi->fifo[4];
                target->tape_block_len = ((uint32_t)scsi->fifo[9] << 16) |
                                         ((uint32_t)scsi->fifo[10] << 8) |
                                         (uint32_t)scsi->fifo[11];
            }
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        if (!dma_enabled) {
            wd_set_xfer_count(scsi, (xfer_req > param_len) ? (xfer_req - param_len) : 0U);
        }
        break;
    }

    case SCSI_OP_READ_6: {
        bool fixed = (cdb[1] & 0x01U) != 0U;
        uint32_t tlen = ((uint32_t)cdb[2] << 16) |
                        ((uint32_t)cdb[3] << 8)  |
                        (uint32_t)cdb[4];
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;

        if (tlen == 0U) {
            break;
        }

        if (fixed) {
            uint32_t blk_len = target->tape_block_len;
            if (blk_len == 0U) {
                scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x24U, 0x00U,
                               false, 0U, false, false, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
                break;
            }
            uint32_t bytes_done = 0U;
            for (uint32_t b = 0U; b < tlen; b++) {
                uint32_t rec_len = 0U;
                uint64_t data_pos = 0U;
                uint64_t next_pos = 0U;
                TapNextKind kind = tap_peek_next(target, &rec_len, &data_pos, &next_pos);

                if (kind == TAP_NEXT_EOM) {
                    target->tape_eom = true;
                    scsi_set_sense(target, SCSI_SK_BLANK_CHECK, 0x00U, 0x05U,
                                   true, tlen - b, false, true, false);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }
                if (kind == TAP_NEXT_MARK) {
                    target->tape_pos = next_pos;
                    target->tape_bot = false;
                    scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x01U,
                                   true, tlen - b, true, false, false);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }

                target->tape_pos = next_pos;
                target->tape_bot = false;

                if (rec_len != blk_len) {
                    uint32_t copy_len = (rec_len < blk_len) ? rec_len : blk_len;
                    if (bytes_done + copy_len > WD33C93_FIFO_SIZE) {
                        copy_len = WD33C93_FIFO_SIZE - bytes_done;
                    }
                    if (copy_len > 0U && emu_fseek64(target->fp, data_pos, SEEK_SET) == 0) {
                        size_t got = fread(&scsi->fifo[bytes_done], 1U, copy_len, target->fp);
                        bytes_done += (uint32_t)got;
                    }
                    scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x00U,
                                   true, tlen - b, false, false, true);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }

                if (bytes_done + blk_len > WD33C93_FIFO_SIZE) {
                    scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x24U, 0x00U,
                                   true, tlen - b, false, false, false);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }
                if (emu_fseek64(target->fp, data_pos, SEEK_SET) != 0 ||
                    fread(&scsi->fifo[bytes_done], 1U, blk_len, target->fp) != blk_len) {
                    scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x11U, 0x00U,
                                   true, tlen - b, false, false, false);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }
                bytes_done += blk_len;
            }
            scsi->fifo_len = bytes_done;
            if (!(dma_enabled && !dma_transmit)) {
                wd_set_xfer_count(scsi, (xfer_req > bytes_done) ? (xfer_req - bytes_done) : 0U);
            }
        } else {
            /* Variable-length single record read */
            uint32_t rec_len = 0U;
            uint64_t data_pos = 0U;
            uint64_t next_pos = 0U;
            TapNextKind kind = tap_peek_next(target, &rec_len, &data_pos, &next_pos);

            if (kind == TAP_NEXT_EOM) {
                target->tape_eom = true;
                scsi_set_sense(target, SCSI_SK_BLANK_CHECK, 0x00U, 0x05U,
                               true, tlen, false, true, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
                break;
            }
            if (kind == TAP_NEXT_MARK) {
                target->tape_pos = next_pos;
                target->tape_bot = false;
                scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x01U,
                               true, tlen, true, false, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
                break;
            }

            uint32_t copy_len = (rec_len < tlen) ? rec_len : tlen;
            if (copy_len > WD33C93_FIFO_SIZE) {
                copy_len = WD33C93_FIFO_SIZE;
            }
            if (copy_len > 0U) {
                if (emu_fseek64(target->fp, data_pos, SEEK_SET) != 0 ||
                    fread(scsi->fifo, 1U, copy_len, target->fp) != copy_len) {
                    scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x11U, 0x00U,
                                   true, tlen, false, false, false);
                    scsi_status = SCSI_STATUS_CHECK_CONDITION;
                    break;
                }
            }
            target->tape_pos = next_pos;
            target->tape_bot = false;
            scsi->fifo_len = copy_len;
            if (!(dma_enabled && !dma_transmit)) {
                wd_set_xfer_count(scsi, (xfer_req > copy_len) ? (xfer_req - copy_len) : 0U);
            }

            if (rec_len != tlen) {
                /* Signed 32-bit residual: requested - actual (SCSI-1 ILI contract) */
                int32_t residual = (int32_t)tlen - (int32_t)rec_len;
                scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x00U,
                               true, (uint32_t)residual, false, false, true);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
            }
        }
        break;
    }

    case SCSI_OP_WRITE_6: {
        bool fixed = (cdb[1] & 0x01U) != 0U;
        uint32_t tlen = ((uint32_t)cdb[2] << 16) |
                        ((uint32_t)cdb[3] << 8)  |
                        (uint32_t)cdb[4];

        if (target->read_only) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_DATA_PROTECT, 0x27U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }
        if (fixed && target->tape_block_len == 0U) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x24U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }

        uint64_t total_bytes = fixed ? ((uint64_t)tlen * (uint64_t)target->tape_block_len)
                                     : (uint64_t)tlen;
        if (total_bytes > WD33C93_FIFO_SIZE) {
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x24U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }

        if (dma_enabled && dma_transmit && scsi->fifo_len == 0U && total_bytes > 0U) {
            scsi->dma_pending = true;
            *out_deferred = true;
            return SCSI_STATUS_GOOD;
        }

        if (total_bytes == 0U) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            break;
        }
        if (total_bytes > (uint64_t)scsi->fifo_len) {
            scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }

        bool ok = true;
        if (fixed) {
            uint32_t blk_len = target->tape_block_len;
            for (uint32_t b = 0U; b < tlen; b++) {
                if (!tap_write_record(target, &scsi->fifo[b * blk_len], blk_len)) {
                    ok = false;
                    break;
                }
            }
        } else {
            ok = tap_write_record(target, scsi->fifo, (uint32_t)total_bytes);
        }

        if (ok) {
            ok = tap_write_eom_and_truncate(target);
        }
        if (!ok) {
            scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else if (!dma_enabled) {
            uint32_t done = (uint32_t)total_bytes;
            wd_set_xfer_count(scsi, (xfer_req > done) ? (xfer_req - done) : 0U);
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;
    }

    case SCSI_OP_WRITE_FILEMARKS: {
        uint32_t count = ((uint32_t)cdb[2] << 16) |
                         ((uint32_t)cdb[3] << 8)  |
                         (uint32_t)cdb[4];
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;

        if (target->read_only) {
            scsi_set_sense(target, SCSI_SK_DATA_PROTECT, 0x27U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }
        bool ok = true;
        for (uint32_t i = 0U; i < count; i++) {
            if (!tap_write_u32_at(target->fp, target->tape_pos, SIMH_TAP_MARK_EOF)) {
                ok = false;
                break;
            }
            target->tape_pos += 4U;
            target->tape_bot = false;
        }
        if (ok) {
            ok = tap_write_eom_and_truncate(target);
        }
        if (!ok) {
            scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        break;
    }

    case SCSI_OP_SPACE: {
        uint8_t code = (uint8_t)(cdb[1] & 0x03U);
        uint32_t raw_cnt = ((uint32_t)cdb[2] << 16) |
                           ((uint32_t)cdb[3] << 8)  |
                           (uint32_t)cdb[4];
        int32_t count = ((raw_cnt & 0x800000U) != 0U)
                            ? (int32_t)(raw_cnt | 0xFF000000U)
                            : (int32_t)raw_cnt;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;

        if (code == 3U) {
            /* Space to End-of-Data (EOD) */
            for (;;) {
                uint64_t next_pos = 0U;
                TapNextKind kind = tap_peek_next(target, NULL, NULL, &next_pos);
                if (kind == TAP_NEXT_EOM) {
                    target->tape_eom = true;
                    break;
                }
                target->tape_pos = next_pos;
                target->tape_bot = false;
            }
        } else if (code == 0U) {
            /* Space blocks (forward > 0 or backward < 0) */
            if (count > 0) {
                uint32_t rem = (uint32_t)count;
                while (rem > 0U) {
                    uint64_t next_pos = 0U;
                    TapNextKind kind = tap_peek_next(target, NULL, NULL, &next_pos);
                    if (kind == TAP_NEXT_EOM) {
                        target->tape_eom = true;
                        scsi_set_sense(target, SCSI_SK_BLANK_CHECK, 0x00U, 0x05U,
                                       true, rem, false, true, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    target->tape_pos = next_pos;
                    target->tape_bot = false;
                    if (kind == TAP_NEXT_MARK) {
                        scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x01U,
                                       true, rem, true, false, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    rem--;
                }
            } else if (count < 0) {
                uint32_t rem = (uint32_t)(-count);
                while (rem > 0U) {
                    TapNextKind kind = tap_step_prev(target);
                    if (kind == TAP_NEXT_EOM) {
                        /* Reached BOM (Beginning of Medium) */
                        scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x04U,
                                       true, rem, false, true, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    if (kind == TAP_NEXT_MARK) {
                        scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x01U,
                                       true, rem, true, false, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    rem--;
                }
            }
        } else if (code == 1U) {
            /* Space filemarks (forward > 0 or backward < 0) */
            if (count > 0) {
                uint32_t rem = (uint32_t)count;
                while (rem > 0U) {
                    uint64_t next_pos = 0U;
                    TapNextKind kind = tap_peek_next(target, NULL, NULL, &next_pos);
                    if (kind == TAP_NEXT_EOM) {
                        target->tape_eom = true;
                        scsi_set_sense(target, SCSI_SK_BLANK_CHECK, 0x00U, 0x05U,
                                       true, rem, false, true, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    target->tape_pos = next_pos;
                    target->tape_bot = false;
                    if (kind == TAP_NEXT_MARK) {
                        rem--;
                    }
                }
            } else if (count < 0) {
                uint32_t rem = (uint32_t)(-count);
                while (rem > 0U) {
                    TapNextKind kind = tap_step_prev(target);
                    if (kind == TAP_NEXT_EOM) {
                        /* Reached BOM */
                        scsi_set_sense(target, SCSI_SK_NO_SENSE, 0x00U, 0x04U,
                                       true, rem, false, true, false);
                        scsi_status = SCSI_STATUS_CHECK_CONDITION;
                        break;
                    }
                    if (kind == TAP_NEXT_MARK) {
                        rem--;
                    }
                }
            }
        } else {
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x24U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        break;
    }

    case SCSI_OP_ERASE: {
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        if (target->read_only) {
            scsi_set_sense(target, SCSI_SK_DATA_PROTECT, 0x27U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            break;
        }
        if ((cdb[1] & 0x01U) != 0U) {
            /* Long erase from BOT */
            target->tape_pos = 0U;
            target->tape_bot = true;
        }
        if (!tap_write_eom_and_truncate(target)) {
            scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else {
            target->tape_eom = true;
        }
        break;
    }

    default:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x20U, 0x00U,
                       false, 0U, false, false, false);
        scsi_status = SCSI_STATUS_CHECK_CONDITION;
        break;
    }

    return scsi_status;
}

static void wd_execute_cdb(Wd33c93Scsi *scsi, ScsiDiskTarget *target) {
    const uint8_t *cdb = &scsi->regs[WD_REG_CDB0];
    uint8_t op = cdb[0];
    uint32_t xfer_req = wd_get_xfer_count(scsi);
    uint8_t scsi_status = SCSI_STATUS_GOOD;
    bool dma_enabled = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_DISABLE) == 0U;
    bool dma_transmit = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_TRANSMIT) != 0U;
    bool defer_dma_read = dma_enabled && !dma_transmit;

    if (target >= scsi->targets && target < &scsi->targets[WD33C93_MAX_TARGETS]) {
        scsi->regs[WD_REG_INT_ACTIVE_TARGET] = (uint8_t)(target - scsi->targets);
    }

    scsi->dma_pending = false;
    scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
    scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;

    /* Common Extended REQUEST_SENSE (0x03) for all device kinds (scsi-tools.lisp:57-80) */
    if (op == SCSI_OP_REQUEST_SENSE) {
        if (target->sense_key == SCSI_SK_NO_SENSE && target->unit_attention) {
            uint8_t asc = target->ua_asc ? target->ua_asc : 0x29U;
            scsi_set_sense(target, SCSI_SK_UNIT_ATTENTION, asc, 0x00U,
                           false, 0U, false, false, false);
            target->unit_attention = false;
            target->ua_asc = 0U;
        }
        uint8_t sense[18];
        memset(sense, 0, sizeof(sense));
        sense[0]  = target->sense_valid ? 0xF0U : 0x70U;
        sense[1]  = 0x00U;
        sense[2]  = (uint8_t)((target->sense_key & 0x0FU) |
                              (target->sense_ili ? 0x20U : 0x00U) |
                              (target->sense_eom ? 0x40U : 0x00U) |
                              (target->sense_filemark ? 0x80U : 0x00U));
        sense[3]  = (uint8_t)((target->sense_info >> 24) & 0xFFU);
        sense[4]  = (uint8_t)((target->sense_info >> 16) & 0xFFU);
        sense[5]  = (uint8_t)((target->sense_info >> 8)  & 0xFFU);
        sense[6]  = (uint8_t)(target->sense_info & 0xFFU);
        sense[7]  = 10U; /* additional sense length */
        sense[12] = target->sense_asc;
        sense[13] = target->sense_ascq;

        /* SCSI-1: REQUEST SENSE allocation length 0 returns 4 bytes */
        uint32_t len = (cdb[4] == 0U) ? 4U : (uint32_t)cdb[4];
        if (xfer_req > 0U && xfer_req < len) {
            len = xfer_req;
        }
        if (len > (uint32_t)sizeof(sense)) {
            len = (uint32_t)sizeof(sense);
        }
        memcpy(scsi->fifo, sense, len);
        scsi->fifo_pos = 0U;
        scsi->fifo_len = len;
        if (!defer_dma_read) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
        scsi_clear_sense(target);
        goto finish_cdb;
    }

    /* Logical Unit > 0 filtering so multi-target probing does not alias LUN 0 across LUNs 1..7 */
    uint8_t lun = (uint8_t)((cdb[1] >> 5) & 0x07U);
    if (lun != 0U) {
        if (op == SCSI_OP_INQUIRY) {
            uint8_t bad_inq[36];
            memset(bad_inq, 0, sizeof(bad_inq));
            bad_inq[0] = 0x7FU; /* Peripheral Qualifier 011b (not capable/present), DevType 0x1F */
            bad_inq[2] = 0x02U;
            bad_inq[3] = 0x02U;
            bad_inq[4] = 31U;
            uint32_t len = cdb[4];
            if (xfer_req > 0U && xfer_req < len) {
                len = xfer_req;
            }
            if (len > (uint32_t)sizeof(bad_inq)) {
                len = (uint32_t)sizeof(bad_inq);
            }
            memcpy(scsi->fifo, bad_inq, len);
            scsi->fifo_pos = 0U;
            scsi->fifo_len = len;
            if (!defer_dma_read) {
                wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
            }
        } else {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x25U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        goto finish_cdb;
    }

    /* Sequential-access tape target dispatch */
    if (target->kind == SCSI_DEV_TAPE) {
        bool deferred = false;
        scsi_status = wd_execute_tape_cdb(scsi, target, dma_enabled, dma_transmit,
                                          xfer_req, &deferred);
        if (deferred) {
            return;
        }
        goto finish_cdb;
    }

    /* Direct-access disk & CD-ROM target dispatch */
    if (op != SCSI_OP_INQUIRY) {
        if (target->unit_attention) {
            uint8_t asc = target->ua_asc ? target->ua_asc : 0x29U;
            target->unit_attention = false;
            target->ua_asc = 0U;
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_UNIT_ATTENTION, asc, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            goto finish_cdb;
        }
        scsi_clear_sense(target);
        if ((target->kind == SCSI_DEV_CDROM || target->is_cdrom) &&
            (target->tray_empty || target->fp == NULL) &&
            op != SCSI_OP_START_STOP_UNIT &&
            op != SCSI_OP_PREVENT_ALLOW_REMOV) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_NOT_READY, 0x3AU, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
            goto finish_cdb;
        }
    }

    switch (op) {
    case SCSI_OP_TEST_UNIT_READY:
    case SCSI_OP_REZERO_UNIT:
    case SCSI_OP_PREVENT_ALLOW_REMOV:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;

    case SCSI_OP_START_STOP_UNIT:
        if (target->kind == SCSI_DEV_CDROM || target->is_cdrom) {
            if ((cdb[4] & 0x02U) != 0U) { /* LoEj=1 */
                bool load = (cdb[4] & 0x01U) != 0U;
                target->tray_empty = !load || (target->fp == NULL);
            }
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        break;

    case SCSI_OP_FORMAT_UNIT:
        if (target->read_only && !target->overlay_enabled) {
            scsi_set_sense(target, SCSI_SK_DATA_PROTECT, 0x27U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        wd_set_xfer_count(scsi, 0U);
        break;

    case SCSI_OP_MODE_SELECT_6: {
        uint32_t param_len = cdb[4];
        if (param_len > WD33C93_FIFO_SIZE) {
            param_len = WD33C93_FIFO_SIZE;
        }
        if (dma_enabled && dma_transmit && scsi->fifo_len == 0U && param_len > 0U) {
            scsi->dma_pending = true;
            return;
        }
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        if (!dma_enabled) {
            wd_set_xfer_count(scsi, (xfer_req > param_len) ? (xfer_req - param_len) : 0U);
        }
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
        if (target->kind == SCSI_DEV_CDROM || target->is_cdrom) {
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
        if (!defer_dma_read) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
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
        if (!defer_dma_read) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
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
        if (!defer_dma_read) {
            wd_set_xfer_count(scsi, (xfer_req > len) ? (xfer_req - len) : 0U);
        }
        break;
    }

    case SCSI_OP_READ_6:
    case SCSI_OP_READ_10: {
        uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
        uint64_t lba = 0U;
        uint32_t blocks = 0U;
        wd_decode_block_cdb(cdb, &lba, &blocks);

        uint64_t byte_off = lba * (uint64_t)blk_sz;
        uint64_t total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;

        if (target->fp == NULL || byte_off > target->size_bytes ||
            total_bytes > (target->size_bytes - byte_off) ||
            total_bytes > UINT32_MAX) {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x21U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else if (total_bytes > 0U && defer_dma_read) {
            /* Stream DMA reads directly from target blocks without 256 KiB FIFO cap */
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = WD_STREAM_BLOCK_READ | WD_STREAM_DIR_IN;
            scsi->fifo_pos = 0U;
            scsi->fifo_len = (uint32_t)total_bytes;
            scsi->activity_count++;
            scsi->last_was_write = false;
            scsi->regs[WD_REG_TARGET_LUN] = SCSI_STATUS_GOOD;
            scsi->regs[WD_REG_CMD_PHASE] = 0x45U;
            scsi->dma_pending = true;
            return;
        } else if (total_bytes > 0U) {
            uint32_t pio_bytes = (total_bytes > WD33C93_FIFO_SIZE)
                                     ? WD33C93_FIFO_SIZE
                                     : (uint32_t)total_bytes;
            if (!target_read_bytes(target, lba, pio_bytes, blk_sz, scsi->fifo)) {
                scsi->fifo_pos = 0U;
                scsi->fifo_len = 0U;
                scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x11U, 0x00U,
                               false, 0U, false, false, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
            } else {
                scsi->fifo_pos = 0U;
                scsi->fifo_len = pio_bytes;
                wd_set_xfer_count(scsi, (xfer_req > pio_bytes) ? (xfer_req - pio_bytes) : 0U);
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
        wd_decode_block_cdb(cdb, &lba, &blocks);

        uint64_t byte_off = lba * (uint64_t)blk_sz;
        uint64_t total_bytes = (uint64_t)blocks * (uint64_t)blk_sz;

        if (dma_enabled && dma_transmit && total_bytes > 0U) {
            if ((target->read_only && !target->overlay_enabled) || target->fp == NULL ||
                byte_off > target->size_bytes ||
                total_bytes > (target->size_bytes - byte_off) ||
                total_bytes > UINT32_MAX) {
                uint8_t sk = (target->read_only && !target->overlay_enabled)
                                 ? SCSI_SK_DATA_PROTECT
                                 : SCSI_SK_ILLEGAL_REQUEST;
                uint8_t asc = (sk == SCSI_SK_DATA_PROTECT) ? 0x27U : 0x21U;
                scsi_set_sense(target, sk, asc, 0x00U, false, 0U, false, false, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
                break;
            }
            /* Stream DMA writes directly to target blocks without 256 KiB FIFO cap */
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = WD_STREAM_BLOCK_WRITE | WD_STREAM_DIR_OUT;
            scsi->fifo_pos = 0U;
            scsi->fifo_len = (uint32_t)total_bytes;
            scsi->regs[WD_REG_CMD_PHASE] = 0x45U;
            scsi->dma_pending = true;
            return;
        }

        if (total_bytes > WD33C93_FIFO_SIZE) {
            total_bytes = WD33C93_FIFO_SIZE;
        }

        if ((target->read_only && !target->overlay_enabled) || target->fp == NULL ||
            byte_off > target->size_bytes ||
            total_bytes > (target->size_bytes - byte_off) ||
            total_bytes > (uint64_t)scsi->fifo_len) {
            uint8_t sk = (target->read_only && !target->overlay_enabled)
                             ? SCSI_SK_DATA_PROTECT
                             : SCSI_SK_ILLEGAL_REQUEST;
            uint8_t asc = (sk == SCSI_SK_DATA_PROTECT) ? 0x27U : 0x21U;
            scsi_set_sense(target, sk, asc, 0x00U, false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        } else if (total_bytes > 0U) {
            if (!target_write_bytes(target, lba, (uint32_t)total_bytes, blk_sz, scsi->fifo)) {
                scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                               false, 0U, false, false, false);
                scsi_status = SCSI_STATUS_CHECK_CONDITION;
            } else {
                uint32_t done = (uint32_t)total_bytes;
                scsi->fifo_pos = 0U;
                scsi->fifo_len = 0U;
                if (!dma_enabled) {
                    wd_set_xfer_count(scsi, (xfer_req > done) ? (xfer_req - done) : 0U);
                }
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
            scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x21U, 0x00U,
                           false, 0U, false, false, false);
            scsi_status = SCSI_STATUS_CHECK_CONDITION;
        }
        break;
    }

    default:
        scsi->fifo_pos = 0U;
        scsi->fifo_len = 0U;
        scsi_set_sense(target, SCSI_SK_ILLEGAL_REQUEST, 0x20U, 0x00U,
                       false, 0U, false, false, false);
        scsi_status = SCSI_STATUS_CHECK_CONDITION;
        break;
    }

finish_cdb:
    scsi->activity_count++;
    scsi->last_was_write = (op == SCSI_OP_WRITE_6 ||
                            op == SCSI_OP_WRITE_10 ||
                            op == SCSI_OP_WRITE_AND_VERIFY_10 ||
                            op == SCSI_OP_WRITE_FILEMARKS ||
                            op == SCSI_OP_ERASE);

    scsi->regs[WD_REG_TARGET_LUN] = scsi_status;
    scsi->regs[WD_REG_CMD_PHASE] = 0x60U;

    if (dma_enabled && !dma_transmit && scsi->fifo_len > 0U) {
        /* Defer INT until scsi_wd33c93_service_dma() finishes copying into io_sram */
        scsi->dma_pending = true;
        return;
    }

    wd_finish_select_xfer(scsi, scsi_status);
}

static bool wd_try_continue_dma_phase(Wd33c93Scsi *scsi, bool is_select_and_xfer) {
    uint8_t flags = scsi->regs[WD_REG_INT_STREAM_FLAGS];
    uint8_t phase = scsi->regs[WD_REG_CMD_PHASE];
    bool dma_enabled = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_DISABLE) == 0U;
    bool dma_transmit = (scsi->merlin_ctrl & MERLIN_SCSI_CTRL_DMA_TRANSMIT) != 0U;

    if ((flags & WD_STREAM_PAUSED) != 0U) {
        uint8_t expected_stat = ((flags & WD_STREAM_DIR_OUT) != 0U)
                                    ? WD_STAT_PAUSED_DATA_OUT
                                    : WD_STAT_PAUSED_DATA_IN;
        if (is_select_and_xfer && phase == 0x00U) {
            /* New CDB starting at phase 0x00 clears any stale paused state */
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
            return false;
        }
        if (is_select_and_xfer && phase != 0x45U && phase != 0x41U) {
            scsi->regs[WD_REG_CMD_PHASE] = 0x46U;
            scsi->pending_disconnect = false;
            wd_raise_irq(scsi, expected_stat);
            return true;
        }
        bool dir_mismatch = dma_enabled &&
                            ((((flags & WD_STREAM_DIR_IN) != 0U) && dma_transmit) ||
                             (((flags & WD_STREAM_DIR_OUT) != 0U) && !dma_transmit));
        if (dir_mismatch || (dma_enabled && wd_get_xfer_count(scsi) == 0U)) {
            scsi->regs[WD_REG_CMD_PHASE] = 0x46U;
            scsi->pending_disconnect = false;
            wd_raise_irq(scsi, expected_stat);
            return true;
        }
        scsi->regs[WD_REG_INT_STREAM_FLAGS] = (uint8_t)(flags & ~WD_STREAM_PAUSED);
        scsi->pending_disconnect = false;
        if (dma_enabled) {
            scsi->dma_pending = true;
        }
        return true;
    }

    if (phase == 0x45U || phase == 0x41U) {
        if (!dma_transmit && scsi->fifo_pos < scsi->fifo_len) {
            scsi->pending_disconnect = false;
            if (dma_enabled) {
                scsi->dma_pending = true;
            }
            return true;
        }
        if (dma_transmit && scsi->fifo_len > 0U) {
            scsi->pending_disconnect = false;
            if (dma_enabled) {
                scsi->dma_pending = true;
            }
            return true;
        }
    }
    return false;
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
        scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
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
        scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
        wd_raise_irq(scsi, WD_STAT_DISCONNECT);
        break;

    case WD_CMD_SELECT_WITH_ATN:
    case WD_CMD_SELECT_WITHOUT_ATN: {
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_DEST_ID] & 0x07U);
        scsi->pending_disconnect = false;
        scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
        if (!scsi->targets[target_id].attached) {
            wd_raise_irq(scsi, WD_STAT_SELECT_TIMEOUT);
        } else {
            wd_raise_irq(scsi, WD_STAT_SELECT_OK);
        }
        break;
    }

    case WD_CMD_SELECT_ATN_AND_XFER:
    case WD_CMD_SELECT_NO_ATN_AND_XFER: {
        /*
         * Multi-chunk DMA continuation (command-phase = 0x45 or 0x41): must run
         * BEFORE checking DEST_ID because Genera zeroes DEST_ID<2:0> on reconnect!
         */
        if (wd_try_continue_dma_phase(scsi, true)) {
            break;
        }
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_DEST_ID] & 0x07U);
        scsi->pending_disconnect = false;
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
        if (!scsi->targets[target_id].attached) {
            wd_raise_irq(scsi, WD_STAT_SELECT_TIMEOUT);
        } else {
            wd_execute_cdb(scsi, &scsi->targets[target_id]);
        }
        break;
    }

    case WD_CMD_TRANSFER_INFO:
        if (wd_try_continue_dma_phase(scsi, false)) {
            break;
        }
        wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
        break;

    case WD_CMD_TRANSFER_PAD:
        wd_raise_irq(scsi, WD_STAT_SELECT_XFER_OK);
        break;

    default:
        scsi->aux_status &= (uint8_t)~WD_AUX_CIP;
        break;
    }
}

/* -------------------------------------------------------------------------- *
 * Public API                                                                 *
 * -------------------------------------------------------------------------- */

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

void scsi_wd33c93_notify_bus_reset(Wd33c93Scsi *scsi) {
    if (scsi == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        ScsiDiskTarget *t = &scsi->targets[i];
        if (t->attached && (t->kind == SCSI_DEV_CDROM || t->is_cdrom)) {
            t->unit_attention = true;
            t->ua_asc = 0x29U; /* POWER ON, RESET, OR BUS DEVICE RESET OCCURRED */
        }
    }
}

static void scsi_detach_target(ScsiDiskTarget *t) {
    overlay_free(t);
    if (t->fp != NULL) {
        fclose(t->fp);
        t->fp = NULL;
    }
    memset(t, 0, sizeof(*t));
}

IvoryStatus scsi_wd33c93_attach_disk(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS || image_path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    ScsiDiskTarget *t = &scsi->targets[target_id];
    scsi_detach_target(t);

    FILE *fp = fopen(image_path, read_only ? "rb" : "r+b");
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }

    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    int64_t sz = emu_ftell64(fp);
    if (sz < 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    if (emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    uint16_t stride = detect_mister_vhd_stride(fp, (uint64_t)sz);

    t->fp = fp;
    t->block_size = WD33C93_BLOCK_SIZE_BYTES;
    t->backing_stride = stride;
    t->backing_data_offset = 0U;
    t->backing_start_lba = 0U;
    t->size_bytes = (stride == WD33C93_MISTER_VHD_STRIDE)
                        ? (((uint64_t)sz / (uint64_t)WD33C93_MISTER_VHD_STRIDE) *
                           (uint64_t)WD33C93_BLOCK_SIZE_BYTES)
                        : (uint64_t)sz;
    t->kind = SCSI_DEV_DISK;
    t->attached = true;
    t->read_only = read_only;
    t->is_cdrom = false;
    scsi_clear_sense(t);
    return IVORY_OK;
}

/* -------------------------------------------------------------------------- *
 * CD-ROM .CUE / .BIN Parser & Raw 2352-Byte Sector Auto-Detection            *
 * -------------------------------------------------------------------------- */

static int cd_ascii_tolower(int c) {
    return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static bool cd_ascii_isspace(int c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static bool cd_ascii_ieq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (cd_ascii_tolower((unsigned char)*a) != cd_ascii_tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool cd_ends_with_ci(const char *s, const char *suffix) {
    if (s == NULL || suffix == NULL) {
        return false;
    }
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    return cd_ascii_ieq(s + (slen - suflen), suffix);
}

static const char *cd_skip_ws(const char *p) {
    while (*p != '\0' && cd_ascii_isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

static const char *cd_next_token(const char *p, char *out, size_t out_cap) {
    p = cd_skip_ws(p);
    if (*p == '\0') {
        if (out_cap > 0U) {
            out[0] = '\0';
        }
        return p;
    }
    size_t n = 0U;
    if (*p == '"') {
        p++;
        while (*p != '\0' && *p != '"') {
            if (n + 1U < out_cap) {
                out[n++] = *p;
            }
            p++;
        }
        if (*p == '"') {
            p++;
        }
    } else {
        while (*p != '\0' && !cd_ascii_isspace((unsigned char)*p)) {
            if (n + 1U < out_cap) {
                out[n++] = *p;
            }
            p++;
        }
    }
    if (out_cap > 0U) {
        out[n] = '\0';
    }
    return p;
}

static bool cd_parse_msf(const char *s, uint32_t *out_lba) {
    if (s == NULL || out_lba == NULL) {
        return false;
    }
    uint32_t parts[3] = { 0U, 0U, 0U };
    const char *p = s;
    for (uint32_t idx = 0U; idx < 3U; idx++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        uint32_t val = 0U;
        while (*p >= '0' && *p <= '9') {
            if (val > 10000U) {
                return false;
            }
            val = val * 10U + (uint32_t)(*p - '0');
            p++;
        }
        parts[idx] = val;
        if (idx < 2U) {
            if (*p != ':') {
                return false;
            }
            p++;
        }
    }
    if (*p != '\0' || parts[1] >= 60U || parts[2] >= 75U) {
        return false;
    }
    *out_lba = ((parts[0] * 60U) + parts[1]) * 75U + parts[2];
    return true;
}

static bool cd_parse_track_mode(const char *mode, uint16_t *out_stride, uint16_t *out_data_off) {
    if (cd_ascii_ieq(mode, "MODE1/2352")) {
        *out_stride = WD33C93_CDROM_RAW_2352;
        *out_data_off = 16U;
        return true;
    }
    if (cd_ascii_ieq(mode, "MODE1/2048")) {
        *out_stride = WD33C93_CDROM_BLOCK_SIZE;
        *out_data_off = 0U;
        return true;
    }
    if (cd_ascii_ieq(mode, "MODE1/2336")) {
        *out_stride = WD33C93_CDROM_RAW_2336;
        *out_data_off = 0U;
        return true;
    }
    if (cd_ascii_ieq(mode, "MODE2/2352")) {
        *out_stride = WD33C93_CDROM_RAW_2352;
        *out_data_off = 24U;
        return true;
    }
    if (cd_ascii_ieq(mode, "MODE2/2336")) {
        *out_stride = WD33C93_CDROM_RAW_2336;
        *out_data_off = 8U;
        return true;
    }
    return false;
}

typedef struct CdCueTrackInfo {
    char     bin_name[1024];
    uint16_t stride;
    uint16_t data_offset;
    uint32_t start_lba;
    uint32_t end_lba;
    bool     has_end_lba;
} CdCueTrackInfo;

static bool parse_cue_first_data_track(const char *cue_path, CdCueTrackInfo *out) {
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(cue_path, "rb");
    if (fp == NULL) {
        return false;
    }

    char line[1024];
    char cur_file[1024];
    cur_file[0] = '\0';
    bool found_data = false;
    bool in_data_track = false;
    bool awaiting_next_idx = false;
    bool first_line = true;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        const char *p = line;
        if (first_line) {
            first_line = false;
            if ((unsigned char)p[0] == 0xEFU &&
                (unsigned char)p[1] == 0xBBU &&
                (unsigned char)p[2] == 0xBFU) {
                p += 3;
            }
        }
        char kw[64];
        p = cd_next_token(p, kw, sizeof(kw));
        if (kw[0] == '\0' || cd_ascii_ieq(kw, "REM")) {
            continue;
        }

        if (cd_ascii_ieq(kw, "FILE")) {
            if (found_data) {
                break;
            }
            (void)cd_next_token(p, cur_file, sizeof(cur_file));
            in_data_track = false;
        } else if (cd_ascii_ieq(kw, "TRACK")) {
            char tnum[32];
            char tmode[64];
            p = cd_next_token(p, tnum, sizeof(tnum));
            (void)cd_next_token(p, tmode, sizeof(tmode));
            if (!found_data) {
                uint16_t stride = 0U;
                uint16_t data_off = 0U;
                if (cur_file[0] != '\0' && cd_parse_track_mode(tmode, &stride, &data_off)) {
                    size_t flen = strlen(cur_file);
                    if (flen >= sizeof(out->bin_name)) {
                        flen = sizeof(out->bin_name) - 1U;
                    }
                    memcpy(out->bin_name, cur_file, flen);
                    out->bin_name[flen] = '\0';
                    out->stride = stride;
                    out->data_offset = data_off;
                    out->start_lba = 0U;
                    found_data = true;
                    in_data_track = true;
                }
            } else {
                in_data_track = false;
                awaiting_next_idx = true;
            }
        } else if (cd_ascii_ieq(kw, "INDEX")) {
            char idx_str[32];
            char msf_str[32];
            p = cd_next_token(p, idx_str, sizeof(idx_str));
            (void)cd_next_token(p, msf_str, sizeof(msf_str));
            uint32_t lba = 0U;
            if (!cd_parse_msf(msf_str, &lba)) {
                continue;
            }
            if (in_data_track && (strcmp(idx_str, "01") == 0 || strcmp(idx_str, "1") == 0)) {
                out->start_lba = lba;
            } else if (awaiting_next_idx) {
                if (strcmp(idx_str, "00") == 0 || strcmp(idx_str, "0") == 0) {
                    out->end_lba = lba;
                    out->has_end_lba = true;
                    break;
                } else if (strcmp(idx_str, "01") == 0 || strcmp(idx_str, "1") == 0) {
                    out->end_lba = lba;
                    out->has_end_lba = true;
                    break;
                }
            }
        }
    }

    fclose(fp);
    return found_data && out->bin_name[0] != '\0' && out->stride >= WD33C93_CDROM_BLOCK_SIZE;
}

static bool cd_path_is_abs(const char *p) {
    if (p == NULL || p[0] == '\0') {
        return false;
    }
    if (p[0] == '/' || p[0] == '\\') {
        return true;
    }
    int c0 = cd_ascii_tolower((unsigned char)p[0]);
    return (c0 >= 'a' && c0 <= 'z' && p[1] == ':');
}

static bool cd_join_dir_and_name(const char *base_file, const char *rel_name,
                                 char *out, size_t out_cap) {
    size_t rlen = strlen(rel_name);
    if (cd_path_is_abs(rel_name)) {
        if (rlen + 1U > out_cap) {
            return false;
        }
        memcpy(out, rel_name, rlen + 1U);
        return true;
    }
    const char *last_sep = NULL;
    for (const char *q = base_file; *q != '\0'; q++) {
        if (*q == '/' || *q == '\\') {
            last_sep = q;
        }
    }
    size_t dlen = (last_sep != NULL) ? (size_t)(last_sep - base_file + 1) : 0U;
    if (dlen + rlen + 1U > out_cap) {
        return false;
    }
    if (dlen > 0U) {
        memcpy(out, base_file, dlen);
    }
    memcpy(out + dlen, rel_name, rlen + 1U);
    return true;
}

static FILE *cd_open_cue_bin(const char *cue_path, const char *bin_name) {
    char resolved[2048];
    if (cd_join_dir_and_name(cue_path, bin_name, resolved, sizeof(resolved))) {
        FILE *fp = fopen(resolved, "rb");
        if (fp != NULL) {
            return fp;
        }
    }
    /* Fallback: if the CUE embeds a foreign directory (e.g. C:\foo\disc.bin), try sibling basename */
    const char *base = bin_name;
    for (const char *q = bin_name; *q != '\0'; q++) {
        if (*q == '/' || *q == '\\') {
            base = q + 1;
        }
    }
    if (base != bin_name && *base != '\0' &&
        cd_join_dir_and_name(cue_path, base, resolved, sizeof(resolved))) {
        return fopen(resolved, "rb");
    }
    return NULL;
}

static bool detect_raw_cdrom_2352(FILE *fp, uint64_t file_size, uint16_t *out_data_off) {
    static const uint8_t sync[12] = {
        0x00U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U
    };
    if (fp == NULL || file_size < (uint64_t)WD33C93_CDROM_RAW_2352 * 17U ||
        (file_size % (uint64_t)WD33C93_CDROM_RAW_2352) != 0U) {
        return false;
    }
    uint8_t h0[16];
    uint8_t h16[16];
    if (emu_pread(fp, h0, sizeof(h0), 0U) != (int64_t)sizeof(h0) ||
        emu_pread(fp, h16, sizeof(h16), (uint64_t)WD33C93_CDROM_RAW_2352 * 16U) != (int64_t)sizeof(h16)) {
        return false;
    }
    if (memcmp(h0, sync, sizeof(sync)) != 0 || memcmp(h16, sync, sizeof(sync)) != 0) {
        return false;
    }
    if (h0[15] == 1U && h16[15] == 1U) {
        *out_data_off = 16U;
        return true;
    }
    if (h0[15] == 2U && h16[15] == 2U) {
        *out_data_off = 24U;
        return true;
    }
    return false;
}

IvoryStatus scsi_wd33c93_attach_cdrom(Wd33c93Scsi *scsi, uint8_t target_id,
                                      const char *image_path) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS || image_path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    bool was_cdrom = scsi->targets[target_id].attached &&
                     (scsi->targets[target_id].kind == SCSI_DEV_CDROM ||
                      scsi->targets[target_id].is_cdrom);

    if (cd_ends_with_ci(image_path, ".cue")) {
        CdCueTrackInfo info;
        if (!parse_cue_first_data_track(image_path, &info)) {
            return IVORY_ERR_IO;
        }
        FILE *fp = cd_open_cue_bin(image_path, info.bin_name);
        if (fp == NULL) {
            return IVORY_ERR_IO;
        }
        if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
            fclose(fp);
            return IVORY_ERR_IO;
        }
        int64_t sz = emu_ftell64(fp);
        if (sz <= 0 || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
            fclose(fp);
            return IVORY_ERR_IO;
        }
        uint64_t total_raw_sectors = (uint64_t)sz / (uint64_t)info.stride;
        if (total_raw_sectors == 0U || (uint64_t)info.start_lba >= total_raw_sectors) {
            fclose(fp);
            return IVORY_ERR_IO;
        }
        uint64_t end_lba = total_raw_sectors;
        if (info.has_end_lba && (uint64_t)info.end_lba > (uint64_t)info.start_lba &&
            (uint64_t)info.end_lba < end_lba) {
            end_lba = (uint64_t)info.end_lba;
        }
        uint64_t track_sectors = end_lba - (uint64_t)info.start_lba;

        ScsiDiskTarget *t = &scsi->targets[target_id];
        scsi_detach_target(t);
        t->fp = fp;
        t->block_size = WD33C93_CDROM_BLOCK_SIZE;
        t->backing_stride = info.stride;
        t->backing_data_offset = info.data_offset;
        t->backing_start_lba = info.start_lba;
        t->size_bytes = track_sectors * (uint64_t)WD33C93_CDROM_BLOCK_SIZE;
        t->kind = SCSI_DEV_CDROM;
        t->attached = true;
        t->read_only = true;
        t->is_cdrom = true;
        t->tray_empty = false;
        scsi_clear_sense(t);
        if (was_cdrom) {
            t->unit_attention = true;
            t->ua_asc = 0x28U; /* NOT READY TO READY CHANGE, MEDIUM MAY HAVE CHANGED */
        }
        return IVORY_OK;
    }

    IvoryStatus st = scsi_wd33c93_attach_disk(scsi, target_id, image_path, true);
    if (st != IVORY_OK) {
        return st;
    }
    ScsiDiskTarget *t = &scsi->targets[target_id];
    uint16_t raw_data_off = 0U;
    if (detect_raw_cdrom_2352(t->fp, t->size_bytes, &raw_data_off)) {
        t->backing_stride = WD33C93_CDROM_RAW_2352;
        t->backing_data_offset = raw_data_off;
        t->backing_start_lba = 0U;
        t->size_bytes = (t->size_bytes / (uint64_t)WD33C93_CDROM_RAW_2352) *
                        (uint64_t)WD33C93_CDROM_BLOCK_SIZE;
    } else {
        t->backing_stride = (uint16_t)WD33C93_CDROM_BLOCK_SIZE;
        t->backing_data_offset = 0U;
        t->backing_start_lba = 0U;
    }
    t->block_size = WD33C93_CDROM_BLOCK_SIZE;
    t->kind = SCSI_DEV_CDROM;
    t->is_cdrom = true;
    t->tray_empty = false;
    if (was_cdrom) {
        t->unit_attention = true;
        t->ua_asc = 0x28U; /* NOT READY TO READY CHANGE, MEDIUM MAY HAVE CHANGED */
    }
    return IVORY_OK;
}

IvoryStatus scsi_wd33c93_attach_tape(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS || image_path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    ScsiDiskTarget *t = &scsi->targets[target_id];
    scsi_detach_target(t);

    FILE *fp = NULL;
    bool newly_created = false;
    if (read_only) {
        fp = fopen(image_path, "rb");
        if (fp == NULL) {
            return IVORY_ERR_IO;
        }
    } else {
        fp = fopen(image_path, "r+b");
        if (fp == NULL) {
            fp = fopen(image_path, "w+b");
            if (fp == NULL) {
                return IVORY_ERR_IO;
            }
            newly_created = true;
        }
    }

    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    int64_t sz = emu_ftell64(fp);
    if (sz < 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    if (!read_only && (newly_created || sz == 0)) {
        if (!tap_write_u32_at(fp, 0U, SIMH_TAP_MARK_EOM)) {
            fclose(fp);
            return IVORY_ERR_IO;
        }
        fflush(fp);
        sz = 4;
    }
    if (emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    t->fp = fp;
    t->size_bytes = (uint64_t)sz;
    t->block_size = 0U;
    t->kind = SCSI_DEV_TAPE;
    t->attached = true;
    t->read_only = read_only;
    t->is_cdrom = false;
    t->tape_pos = 0U;
    t->tape_block_len = 0U;      /* Variable-length mode default (MODE_SELECT sets fixed) */
    t->tape_density = 0x14U;     /* Exabyte 8mm sequential density */
    t->tape_buffered_mode = 1U;
    t->tape_bot = true;
    t->tape_eom = false;
    t->tape_loaded = true;
    scsi_clear_sense(t);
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
            scsi_detach_target(t);
            return IVORY_ERR_IO;
        }
        need_header = true;
    } else {
        if (emu_fseek64(ofp, 0U, SEEK_END) != 0) {
            fclose(ofp);
            scsi_detach_target(t);
            return IVORY_ERR_IO;
        }
        int64_t osz = emu_ftell64(ofp);
        if (osz < 0 || emu_fseek64(ofp, 0U, SEEK_SET) != 0) {
            fclose(ofp);
            scsi_detach_target(t);
            return IVORY_ERR_IO;
        }
        if (osz == 0) {
            need_header = true;
        } else if (osz < (int64_t)SCSI_OVERLAY_HEADER_SIZE) {
            fclose(ofp);
            scsi_detach_target(t);
            return IVORY_ERR_BAD_FORMAT;
        } else {
            uint8_t hdr[SCSI_OVERLAY_HEADER_SIZE];
            if (fread(hdr, 1U, SCSI_OVERLAY_HEADER_SIZE, ofp) != SCSI_OVERLAY_HEADER_SIZE ||
                memcmp(hdr, magic, 8U) != 0 ||
                get_le32(&hdr[8]) != t->block_size) {
                fclose(ofp);
                scsi_detach_target(t);
                return IVORY_ERR_BAD_FORMAT;
            }
            uint8_t *blk_buf = (uint8_t *)malloc(t->block_size);
            if (blk_buf == NULL) {
                fclose(ofp);
                scsi_detach_target(t);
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
                    scsi_detach_target(t);
                    return IVORY_ERR_OOM;
                }
            }
            free(blk_buf);
            if (emu_fseek64(ofp, 0U, SEEK_END) != 0) {
                fclose(ofp);
                scsi_detach_target(t);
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
            scsi_detach_target(t);
            return IVORY_ERR_IO;
        }
        fflush(ofp);
    }

    t->overlay_fp = ofp;
    return IVORY_OK;
}

void scsi_wd33c93_detach_target(Wd33c93Scsi *scsi, uint8_t target_id) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS) {
        return;
    }
    scsi_detach_target(&scsi->targets[target_id]);
}

void scsi_wd33c93_detach_all(Wd33c93Scsi *scsi) {
    if (scsi == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        scsi_detach_target(&scsi->targets[i]);
    }
}

static int cmp_overlay_block_lba(const void *a, const void *b) {
    const ScsiOverlayBlock *ba = (const ScsiOverlayBlock *)a;
    const ScsiOverlayBlock *bb = (const ScsiOverlayBlock *)b;
    if (ba->lba < bb->lba) {
        return -1;
    }
    if (ba->lba > bb->lba) {
        return 1;
    }
    return 0;
}

IvoryStatus scsi_wd33c93_export_overlay(const Wd33c93Scsi *scsi, uint8_t target_id,
                                        ScsiOverlayBlock **out_blocks, uint32_t *out_count) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS ||
        out_blocks == NULL || out_count == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    *out_blocks = NULL;
    *out_count = 0U;

    const ScsiDiskTarget *t = &scsi->targets[target_id];
    if (!t->attached || !t->overlay_enabled || t->overlay_table == NULL || t->overlay_count == 0U) {
        return IVORY_OK;
    }

    uint32_t blk_sz = t->block_size ? t->block_size : WD33C93_BLOCK_SIZE_BYTES;
    ScsiOverlayBlock *blocks = (ScsiOverlayBlock *)calloc(t->overlay_count, sizeof(ScsiOverlayBlock));
    if (blocks == NULL) {
        return IVORY_ERR_OOM;
    }

    uint32_t filled = 0U;
    for (uint32_t i = 0U; i < t->overlay_cap && filled < t->overlay_count; i++) {
        const ScsiOverlayEntry *e = &t->overlay_table[i];
        if (e->state == 1U && e->data != NULL) {
            uint8_t *copy = (uint8_t *)malloc(blk_sz);
            if (copy == NULL) {
                scsi_wd33c93_free_overlay_blocks(blocks, filled);
                return IVORY_ERR_OOM;
            }
            memcpy(copy, e->data, blk_sz);
            blocks[filled].lba = e->lba;
            blocks[filled].block_size = blk_sz;
            blocks[filled].data = copy;
            filled++;
        }
    }

    if (filled > 1U) {
        qsort(blocks, filled, sizeof(ScsiOverlayBlock), cmp_overlay_block_lba);
    }

    *out_blocks = blocks;
    *out_count = filled;
    return IVORY_OK;
}

void scsi_wd33c93_free_overlay_blocks(ScsiOverlayBlock *blocks, uint32_t count) {
    if (blocks == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        free(blocks[i].data);
    }
    free(blocks);
}

IvoryStatus scsi_wd33c93_import_overlay(Wd33c93Scsi *scsi, uint8_t target_id,
                                        const ScsiOverlayBlock *blocks, uint32_t count) {
    if (scsi == NULL || target_id >= WD33C93_MAX_TARGETS || (count > 0U && blocks == NULL)) {
        return IVORY_ERR_INVALID_ARG;
    }

    ScsiDiskTarget *t = &scsi->targets[target_id];
    if (!t->attached || !t->overlay_enabled) {
        return (count == 0U) ? IVORY_OK : IVORY_ERR_INVALID_ARG;
    }

    uint32_t blk_sz = t->block_size ? t->block_size : WD33C93_BLOCK_SIZE_BYTES;
    for (uint32_t i = 0U; i < count; i++) {
        if (blocks[i].data == NULL) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (blocks[i].block_size != blk_sz) {
            return IVORY_ERR_BAD_FORMAT;
        }
    }

    /* Replace in-memory overlay_table while preserving fp, overlay_fp, and target metadata */
    if (t->overlay_table != NULL) {
        for (uint32_t i = 0U; i < t->overlay_cap; i++) {
            if (t->overlay_table[i].state == 1U && t->overlay_table[i].data != NULL) {
                free(t->overlay_table[i].data);
            }
        }
        free(t->overlay_table);
        t->overlay_table = NULL;
    }
    t->overlay_cap = 0U;
    t->overlay_count = 0U;

    for (uint32_t i = 0U; i < count; i++) {
        if (!overlay_put_mem(t, blocks[i].lba, blocks[i].data, blk_sz)) {
            return IVORY_ERR_OOM;
        }
    }

    /* Keep persistent on-disk overlay file coherent with imported snapshot */
    if (t->overlay_fp != NULL) {
        static const uint8_t magic[8] = { 'I', 'V', 'O', 'V', 'L', '0', '0', '1' };
        uint8_t hdr[SCSI_OVERLAY_HEADER_SIZE];
        memcpy(hdr, magic, 8U);
        put_le32(&hdr[8], blk_sz);
        put_le32(&hdr[12], 0U);

        if (emu_fseek64(t->overlay_fp, 0U, SEEK_SET) != 0 ||
            emu_ftruncate64(t->overlay_fp, 0U) != 0) {
            return IVORY_ERR_IO;
        }
        if (fwrite(hdr, 1U, SCSI_OVERLAY_HEADER_SIZE, t->overlay_fp) != SCSI_OVERLAY_HEADER_SIZE) {
            return IVORY_ERR_IO;
        }
        for (uint32_t i = 0U; i < count; i++) {
            uint8_t lba_le[8];
            put_le64(lba_le, blocks[i].lba);
            if (fwrite(lba_le, 1U, 8U, t->overlay_fp) != 8U ||
                fwrite(blocks[i].data, 1U, blk_sz, t->overlay_fp) != blk_sz) {
                return IVORY_ERR_IO;
            }
        }
        fflush(t->overlay_fp);
    }

    return IVORY_OK;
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
        return (reg >= 0x1AU && reg <= 0x1EU) ? 0U : scsi->regs[reg];
    }

    if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0x1FU)) {
        uint32_t reg = pma - MERLIN_SCSI_POLL_READ_PMA;
        if (reg >= 0x1AU && reg <= 0x1EU) {
            return 0U;
        }
        if (reg == WD_REG_AUX_STATUS) {
            return scsi->aux_status;
        }
        if (reg == WD_REG_STATUS) {
            uint8_t stat = scsi->regs[WD_REG_STATUS];
            if (scsi->regs[WD_REG_INT_QUEUED_STATUS] != 0U) {
                uint8_t next_stat = scsi->regs[WD_REG_INT_QUEUED_STATUS];
                scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
                scsi->pending_disconnect = false;
                wd_raise_irq(scsi, next_stat);
            } else {
                scsi->aux_status &= (uint8_t)~WD_AUX_INT;
                scsi->irq_pending = false;
            }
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
        if ((value & MERLIN_SCSI_CTRL_RESET_BUS) != 0U) {
            scsi_wd33c93_notify_bus_reset(scsi);
        }
        if ((value & MERLIN_SCSI_CTRL_RESET_BUS) != 0U ||
            (value & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) == 0U) {
            scsi->regs[WD_REG_STATUS] = WD_STAT_RESET_PLAIN;
            scsi->regs[WD_REG_CMD_PHASE] = 0x00U;
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
            scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi->aux_status = WD_AUX_INT;
            scsi->irq_pending = false;
            scsi->dma_pending = false;
            scsi->pending_disconnect = false;
        } else if ((prev & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) == 0U &&
                   (value & MERLIN_SCSI_CTRL_INHIBIT_WD_RESET) != 0U) {
            /* Releasing hardware reset sets WD33C93 reset-complete interrupt */
            scsi->regs[WD_REG_CMD_PHASE] = 0x00U;
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = 0U;
            scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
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
        } else if (reg <= 0x19U) {
            scsi->regs[reg] = val8;
        }
        return;
    }

    if (pma >= MERLIN_SCSI_POLL_READ_PMA && pma <= (MERLIN_SCSI_POLL_READ_PMA + 0x1FU)) {
        scsi->addr_reg = (uint8_t)(pma - MERLIN_SCSI_POLL_READ_PMA);
        return;
    }
}

static void wd_sram_write_bytes(IvoryWord *io_sram, uint32_t io_sram_words,
                                uint32_t start_seg, uint32_t wrap_seg,
                                uint32_t *io_idx, const uint8_t *src, uint32_t chunk) {
    uint32_t idx = *io_idx;
    uint32_t off = 0U;
    uint32_t full_bytes = chunk & ~UINT32_C(3);

    while (off < full_bytes) {
        uint32_t words_rem = (full_bytes - off) >> 2;
        uint32_t seg_words = (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg)
                                 ? 1U
                                 : (4096U - (idx & 0x0FFFU));
        uint32_t run = (words_rem < seg_words) ? words_rem : seg_words;
        if (idx < io_sram_words) {
            uint32_t avail_sram = io_sram_words - idx;
            if (run > avail_sram) {
                run = avail_sram;
            }
            const uint8_t *p = src + off;
            IvoryWord *dst_w = &io_sram[idx];
            for (uint32_t k = 0U; k < run; k++) {
                uint32_t w = (uint32_t)p[0] |
                             ((uint32_t)p[1] << 8) |
                             ((uint32_t)p[2] << 16) |
                             ((uint32_t)p[3] << 24);
                dst_w[k] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, w);
                p += 4;
            }
        }
        off += run << 2;
        idx = (idx + run) & 0x7FFFU;
        if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
            idx = start_seg << 12;
        }
    }
    if (off < chunk) {
        uint32_t w = 0U;
        for (uint32_t lane = 0U; (off + lane) < chunk; lane++) {
            w |= ((uint32_t)src[off + lane]) << (lane * 8U);
        }
        if (idx < io_sram_words) {
            io_sram[idx] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, w);
        }
        idx = (idx + 1U) & 0x7FFFU;
        if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
            idx = start_seg << 12;
        }
    }
    *io_idx = idx;
}

static void wd_sram_read_bytes(const IvoryWord *io_sram, uint32_t io_sram_words,
                               uint32_t start_seg, uint32_t wrap_seg,
                               uint32_t *io_idx, uint8_t *dst, uint32_t chunk) {
    uint32_t idx = *io_idx;
    uint32_t off = 0U;
    uint32_t full_bytes = chunk & ~UINT32_C(3);

    while (off < full_bytes) {
        uint32_t words_rem = (full_bytes - off) >> 2;
        uint32_t seg_words = (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg)
                                 ? 1U
                                 : (4096U - (idx & 0x0FFFU));
        uint32_t run = (words_rem < seg_words) ? words_rem : seg_words;
        if (idx < io_sram_words) {
            uint32_t avail_sram = io_sram_words - idx;
            if (run > avail_sram) {
                run = avail_sram;
            }
            const IvoryWord *src_w = &io_sram[idx];
            uint8_t *p = dst + off;
            for (uint32_t k = 0U; k < run; k++) {
                uint32_t w = src_w[k].q.pointer;
                p[0] = (uint8_t)(w & 0xFFU);
                p[1] = (uint8_t)((w >> 8) & 0xFFU);
                p[2] = (uint8_t)((w >> 16) & 0xFFU);
                p[3] = (uint8_t)((w >> 24) & 0xFFU);
                p += 4;
            }
        } else {
            memset(dst + off, 0, (size_t)run << 2);
        }
        off += run << 2;
        idx = (idx + run) & 0x7FFFU;
        if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
            idx = start_seg << 12;
        }
    }
    if (off < chunk) {
        uint32_t w = (idx < io_sram_words) ? io_sram[idx].q.pointer : 0U;
        for (uint32_t lane = 0U; (off + lane) < chunk; lane++) {
            dst[off + lane] = (uint8_t)((w >> (lane * 8U)) & 0xFFU);
        }
        idx = (idx + 1U) & 0x7FFFU;
        if (wrap_seg != start_seg && ((idx >> 12) & 0x07U) == wrap_seg) {
            idx = start_seg << 12;
        }
    }
    *io_idx = idx;
}

void scsi_wd33c93_service_dma(Wd33c93Scsi *scsi, IvoryWord *io_sram, uint32_t io_sram_words) {
    if (scsi == NULL) {
        return;
    }

    /*
     * Stage 2 of WD33C93A SELECT_AND_TRANSFER fallback: if a disconnect is still
     * pending after AUX_STATUS.INT cleared (e.g. legacy state), present 0x85.
     */
    if (scsi->pending_disconnect && (scsi->aux_status & WD_AUX_INT) == 0U) {
        scsi->pending_disconnect = false;
        scsi->regs[WD_REG_INT_QUEUED_STATUS] = 0U;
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
    uint8_t stream_flags = scsi->regs[WD_REG_INT_STREAM_FLAGS];

    if (!dma_transmit) {
        /*
         * SCSI -> Board 0 SRAM DMA read:
         * Multi-chunk transfers pause with authentic CMD_PHASE=0x46 and
         * WD_STAT_PAUSED_DATA_IN (0x49) when xfer_count expires before total length.
         */
        uint32_t avail = (scsi->fifo_len > scsi->fifo_pos)
                             ? (scsi->fifo_len - scsi->fifo_pos)
                             : 0U;
        uint32_t xfer_req = wd_get_xfer_count(scsi);
        uint32_t chunk = (xfer_req > 0U && xfer_req < avail) ? xfer_req : avail;

        if ((stream_flags & WD_STREAM_BLOCK_READ) != 0U) {
            uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_INT_ACTIVE_TARGET] & 0x07U);
            ScsiDiskTarget *target = &scsi->targets[target_id];
            uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
            uint64_t base_lba = 0U;
            uint32_t blocks = 0U;
            wd_decode_block_cdb(&scsi->regs[WD_REG_CDB0], &base_lba, &blocks);
            (void)blocks;

            uint32_t streamed = 0U;
            while (streamed < chunk) {
                uint32_t slice = chunk - streamed;
                if (slice > WD33C93_FIFO_SIZE) {
                    slice = WD33C93_FIFO_SIZE;
                }
                if (!target_read_byte_range(target, base_lba,
                                            (uint64_t)scsi->fifo_pos, slice,
                                            blk_sz, scsi->fifo)) {
                    scsi->dma_counter = idx;
                    scsi->dma_pending = false;
                    scsi->fifo_pos = 0U;
                    scsi->fifo_len = 0U;
                    scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x11U, 0x00U,
                                   false, 0U, false, false, false);
                    wd_finish_select_xfer(scsi, SCSI_STATUS_CHECK_CONDITION);
                    return;
                }
                wd_sram_write_bytes(io_sram, io_sram_words, start_seg, wrap_seg,
                                    &idx, scsi->fifo, slice);
                scsi->fifo_pos += slice;
                streamed += slice;
            }
        } else {
            wd_sram_write_bytes(io_sram, io_sram_words, start_seg, wrap_seg,
                                &idx, &scsi->fifo[scsi->fifo_pos], chunk);
            scsi->fifo_pos += chunk;
        }

        scsi->dma_counter = idx;
        wd_set_xfer_count(scsi, (xfer_req > chunk) ? (xfer_req - chunk) : 0U);
        scsi->dma_pending = false;

        if (scsi->fifo_pos < scsi->fifo_len) {
            scsi->regs[WD_REG_CMD_PHASE] = 0x46U;
            scsi->regs[WD_REG_INT_STREAM_FLAGS] =
                (uint8_t)((stream_flags & WD_STREAM_BLOCK_MASK) | WD_STREAM_PAUSED | WD_STREAM_DIR_IN);
            scsi->pending_disconnect = false;
            wd_raise_irq(scsi, WD_STAT_PAUSED_DATA_IN);
        } else {
            scsi->fifo_pos = 0U;
            scsi->fifo_len = 0U;
            scsi->aux_status &= (uint8_t)~WD_AUX_DBR;
            wd_finish_select_xfer(scsi, scsi->regs[WD_REG_TARGET_LUN]);
        }
    } else {
        /*
         * Board 0 SRAM -> SCSI DMA write:
         * Multi-chunk writes pause with authentic CMD_PHASE=0x46 and
         * WD_STAT_PAUSED_DATA_OUT (0x48) when xfer_count expires before total length.
         */
        uint8_t target_id = (uint8_t)(scsi->regs[WD_REG_INT_ACTIVE_TARGET] & 0x07U);
        ScsiDiskTarget *target = &scsi->targets[target_id];

        if ((stream_flags & WD_STREAM_BLOCK_WRITE) != 0U) {
            uint32_t blk_sz = target->block_size ? target->block_size : WD33C93_BLOCK_SIZE_BYTES;
            uint64_t base_lba = 0U;
            uint32_t blocks = 0U;
            wd_decode_block_cdb(&scsi->regs[WD_REG_CDB0], &base_lba, &blocks);
            (void)blocks;

            uint32_t rem = (scsi->fifo_len > scsi->fifo_pos)
                               ? (scsi->fifo_len - scsi->fifo_pos)
                               : 0U;
            uint32_t xfer_req = wd_get_xfer_count(scsi);
            uint32_t chunk = (xfer_req > 0U && xfer_req < rem) ? xfer_req : rem;

            uint32_t streamed = 0U;
            while (streamed < chunk) {
                uint32_t slice = chunk - streamed;
                if (slice > WD33C93_FIFO_SIZE) {
                    slice = WD33C93_FIFO_SIZE;
                }
                wd_sram_read_bytes(io_sram, io_sram_words, start_seg, wrap_seg,
                                   &idx, scsi->fifo, slice);
                if (!target_write_byte_range(target, base_lba,
                                             (uint64_t)scsi->fifo_pos, slice,
                                             blk_sz, scsi->fifo)) {
                    scsi->dma_counter = idx;
                    scsi->dma_pending = false;
                    scsi->fifo_pos = 0U;
                    scsi->fifo_len = 0U;
                    scsi->activity_count++;
                    scsi->last_was_write = true;
                    scsi_set_sense(target, SCSI_SK_MEDIUM_ERROR, 0x0CU, 0x00U,
                                   false, 0U, false, false, false);
                    wd_finish_select_xfer(scsi, SCSI_STATUS_CHECK_CONDITION);
                    return;
                }
                scsi->fifo_pos += slice;
                streamed += slice;
            }

            scsi->dma_counter = idx;
            wd_set_xfer_count(scsi, (xfer_req > chunk) ? (xfer_req - chunk) : 0U);
            scsi->dma_pending = false;

            if (scsi->fifo_pos < scsi->fifo_len) {
                scsi->regs[WD_REG_CMD_PHASE] = 0x46U;
                scsi->regs[WD_REG_INT_STREAM_FLAGS] =
                    (uint8_t)(WD_STREAM_BLOCK_WRITE | WD_STREAM_PAUSED | WD_STREAM_DIR_OUT);
                scsi->pending_disconnect = false;
                wd_raise_irq(scsi, WD_STAT_PAUSED_DATA_OUT);
            } else {
                scsi->fifo_pos = 0U;
                scsi->fifo_len = 0U;
                scsi->activity_count++;
                scsi->last_was_write = true;
                wd_finish_select_xfer(scsi, SCSI_STATUS_GOOD);
            }
            return;
        }

        const uint8_t *cdb = &scsi->regs[WD_REG_CDB0];
        uint8_t op = cdb[0];
        uint64_t cmd_total_bytes = 0U;
        if (op == SCSI_OP_MODE_SELECT_6) {
            cmd_total_bytes = cdb[4];
        } else if (target->kind == SCSI_DEV_TAPE && op == SCSI_OP_WRITE_6) {
            bool fixed = (cdb[1] & 0x01U) != 0U;
            uint32_t tlen = ((uint32_t)cdb[2] << 16) |
                            ((uint32_t)cdb[3] << 8)  |
                            (uint32_t)cdb[4];
            cmd_total_bytes = fixed ? ((uint64_t)tlen * (uint64_t)target->tape_block_len)
                                    : (uint64_t)tlen;
        }
        if (cmd_total_bytes > WD33C93_FIFO_SIZE) {
            cmd_total_bytes = WD33C93_FIFO_SIZE;
        }

        uint32_t rem = (cmd_total_bytes > (uint64_t)scsi->fifo_len)
                           ? (uint32_t)(cmd_total_bytes - (uint64_t)scsi->fifo_len)
                           : 0U;
        uint32_t xfer_req = wd_get_xfer_count(scsi);
        uint32_t chunk = (xfer_req > 0U && xfer_req < rem) ? xfer_req : rem;
        uint32_t dst_base = scsi->fifo_len;
        wd_sram_read_bytes(io_sram, io_sram_words, start_seg, wrap_seg,
                           &idx, &scsi->fifo[dst_base], chunk);

        scsi->dma_counter = idx;
        scsi->fifo_pos = 0U;
        scsi->fifo_len = dst_base + chunk;
        wd_set_xfer_count(scsi, (xfer_req > chunk) ? (xfer_req - chunk) : 0U);
        scsi->dma_pending = false;

        if ((uint64_t)scsi->fifo_len < cmd_total_bytes) {
            scsi->regs[WD_REG_CMD_PHASE] = 0x46U;
            scsi->regs[WD_REG_INT_STREAM_FLAGS] = WD_STREAM_PAUSED | WD_STREAM_DIR_OUT;
            scsi->pending_disconnect = false;
            wd_raise_irq(scsi, WD_STAT_PAUSED_DATA_OUT);
        } else if (target->attached) {
            wd_execute_cdb(scsi, target);
        }
    }
}
