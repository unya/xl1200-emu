/*
 * SPDX-License-Identifier: MIT
 *
 * block_overlay.c — Shared Sparse Copy-On-Write Block Overlay Table
 *
 * Zero writable .data/.bss globals.
 */

#include "block_overlay.h"
#include "emu_io.h"

#include <stdlib.h>
#include <string.h>

static uint64_t merlin_overlay_hash_lba(uint64_t lba) {
    uint64_t h = lba * UINT64_C(11400714819323198485);
    return h ^ (h >> 32);
}

void merlin_overlay_clear_mem(MerlinBlockOverlay *ovl) {
    if (ovl == NULL) {
        return;
    }
    if (ovl->table != NULL) {
        for (uint32_t i = 0U; i < ovl->cap; i++) {
            if (ovl->table[i].state == 1U && ovl->table[i].data != NULL) {
                free(ovl->table[i].data);
            }
        }
        free(ovl->table);
        ovl->table = NULL;
    }
    ovl->cap = 0U;
    ovl->count = 0U;
}

void merlin_overlay_free(MerlinBlockOverlay *ovl) {
    if (ovl == NULL) {
        return;
    }
    merlin_overlay_clear_mem(ovl);
    if (ovl->fp != NULL) {
        fclose(ovl->fp);
        ovl->fp = NULL;
    }
    ovl->enabled = false;
}

MerlinOverlayEntry *merlin_overlay_find(const MerlinBlockOverlay *ovl, uint64_t lba) {
    if (ovl == NULL || ovl->table == NULL || ovl->cap == 0U) {
        return NULL;
    }
    uint32_t mask = ovl->cap - 1U;
    uint32_t slot = (uint32_t)(merlin_overlay_hash_lba(lba) & mask);
    for (uint32_t probe = 0U; probe < ovl->cap; probe++) {
        MerlinOverlayEntry *e = &ovl->table[slot];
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

static bool merlin_overlay_grow(MerlinBlockOverlay *ovl) {
    uint32_t new_cap = (ovl->cap == 0U) ? MERLIN_OVERLAY_INIT_CAP : (ovl->cap * 2U);
    MerlinOverlayEntry *new_tbl = (MerlinOverlayEntry *)calloc(new_cap, sizeof(MerlinOverlayEntry));
    if (new_tbl == NULL) {
        return false;
    }
    uint32_t mask = new_cap - 1U;
    if (ovl->table != NULL) {
        for (uint32_t i = 0U; i < ovl->cap; i++) {
            if (ovl->table[i].state == 1U) {
                uint32_t slot = (uint32_t)(merlin_overlay_hash_lba(ovl->table[i].lba) & mask);
                while (new_tbl[slot].state == 1U) {
                    slot = (slot + 1U) & mask;
                }
                new_tbl[slot] = ovl->table[i];
            }
        }
        free(ovl->table);
    }
    ovl->table = new_tbl;
    ovl->cap = new_cap;
    return true;
}

bool merlin_overlay_put_mem(MerlinBlockOverlay *ovl, uint64_t lba,
                            const uint8_t *blk, uint32_t blk_sz) {
    if (ovl == NULL || blk == NULL || blk_sz == 0U) {
        return false;
    }
    if (ovl->cap == 0U || ((ovl->count + 1U) * 2U >= ovl->cap)) {
        if (!merlin_overlay_grow(ovl)) {
            return false;
        }
    }
    uint32_t mask = ovl->cap - 1U;
    uint32_t slot = (uint32_t)(merlin_overlay_hash_lba(lba) & mask);
    uint32_t first_tomb = UINT32_MAX;
    for (uint32_t probe = 0U; probe < ovl->cap; probe++) {
        MerlinOverlayEntry *e = &ovl->table[slot];
        if (e->state == 0U) {
            uint32_t dst_slot = (first_tomb != UINT32_MAX) ? first_tomb : slot;
            MerlinOverlayEntry *dst = &ovl->table[dst_slot];
            uint8_t *buf = (uint8_t *)malloc(blk_sz);
            if (buf == NULL) {
                return false;
            }
            memcpy(buf, blk, blk_sz);
            dst->lba = lba;
            dst->data = buf;
            dst->state = 1U;
            ovl->count++;
            return true;
        }
        if (e->state == 2U) {
            if (first_tomb == UINT32_MAX) {
                first_tomb = slot;
            }
        } else if (e->state == 1U && e->lba == lba) {
            memcpy(e->data, blk, blk_sz);
            return true;
        }
        slot = (slot + 1U) & mask;
    }
    if (first_tomb != UINT32_MAX) {
        MerlinOverlayEntry *dst = &ovl->table[first_tomb];
        uint8_t *buf = (uint8_t *)malloc(blk_sz);
        if (buf == NULL) {
            return false;
        }
        memcpy(buf, blk, blk_sz);
        dst->lba = lba;
        dst->data = buf;
        dst->state = 1U;
        ovl->count++;
        return true;
    }
    return false;
}

bool merlin_overlay_write_block(MerlinBlockOverlay *ovl, uint64_t lba,
                                const uint8_t *blk, uint32_t blk_sz) {
    if (!merlin_overlay_put_mem(ovl, lba, blk, blk_sz)) {
        return false;
    }
    if (ovl->fp != NULL) {
        uint8_t lba_le[8];
        merlin_ovl_put_le64(lba_le, lba);
        if (emu_fseek64(ovl->fp, 0U, SEEK_END) != 0 ||
            fwrite(lba_le, 1U, 8U, ovl->fp) != 8U ||
            fwrite(blk, 1U, blk_sz, ovl->fp) != blk_sz) {
            return false;
        }
        fflush(ovl->fp);
    }
    return true;
}

static bool merlin_overlay_write_header(FILE *fp, uint32_t block_size,
                                        const MerlinOverlayFormat *fmt) {
    uint8_t hdr[32];
    if (fmt == NULL || fmt->header_size > sizeof(hdr)) {
        return false;
    }
    memset(hdr, 0, fmt->header_size);
    memcpy(hdr, fmt->magic, fmt->magic_len);
    if (fmt->version_off != 0U) {
        merlin_ovl_put_le32(&hdr[fmt->version_off], fmt->version_val);
    }
    merlin_ovl_put_le32(&hdr[fmt->block_size_off], block_size);
    return fwrite(hdr, 1U, fmt->header_size, fp) == fmt->header_size;
}

IvoryStatus merlin_overlay_open_file(MerlinBlockOverlay *ovl,
                                     const char *overlay_path,
                                     uint32_t block_size,
                                     const MerlinOverlayFormat *fmt) {
    if (ovl == NULL || overlay_path == NULL || fmt == NULL ||
        block_size == 0U || fmt->header_size > 32U) {
        return IVORY_ERR_INVALID_ARG;
    }

    ovl->block_size = block_size;
    FILE *ofp = fopen(overlay_path, "r+b");
    bool need_header = false;
    if (ofp == NULL) {
        ofp = fopen(overlay_path, "w+b");
        if (ofp == NULL) {
            return IVORY_ERR_IO;
        }
        need_header = true;
    } else {
        if (emu_fseek64(ofp, 0U, SEEK_END) != 0) {
            fclose(ofp);
            return IVORY_ERR_IO;
        }
        int64_t osz = emu_ftell64(ofp);
        if (osz < 0 || emu_fseek64(ofp, 0U, SEEK_SET) != 0) {
            fclose(ofp);
            return IVORY_ERR_IO;
        }
        if (osz == 0) {
            need_header = true;
        } else if (osz < (int64_t)fmt->header_size) {
            if (fmt->strict_existing) {
                fclose(ofp);
                return IVORY_ERR_BAD_FORMAT;
            }
        } else {
            uint8_t hdr[32];
            bool hdr_ok =
                (fread(hdr, 1U, fmt->header_size, ofp) == fmt->header_size) &&
                (memcmp(hdr, fmt->magic, fmt->magic_len) == 0) &&
                (merlin_ovl_get_le32(&hdr[fmt->block_size_off]) == block_size);
            if (!hdr_ok) {
                if (fmt->strict_existing) {
                    fclose(ofp);
                    return IVORY_ERR_BAD_FORMAT;
                }
            } else {
                uint8_t *blk_buf = (uint8_t *)malloc(block_size);
                if (blk_buf == NULL) {
                    fclose(ofp);
                    return IVORY_ERR_OOM;
                }
                uint8_t lba_le[8];
                while (fread(lba_le, 1U, 8U, ofp) == 8U) {
                    if (fread(blk_buf, 1U, block_size, ofp) != block_size) {
                        break;
                    }
                    if (!merlin_overlay_put_mem(ovl, merlin_ovl_get_le64(lba_le), blk_buf, block_size)) {
                        free(blk_buf);
                        fclose(ofp);
                        return IVORY_ERR_OOM;
                    }
                }
                free(blk_buf);
            }
            if (emu_fseek64(ofp, 0U, SEEK_END) != 0) {
                fclose(ofp);
                return IVORY_ERR_IO;
            }
        }
    }

    if (need_header) {
        if (!merlin_overlay_write_header(ofp, block_size, fmt)) {
            fclose(ofp);
            return IVORY_ERR_IO;
        }
        fflush(ofp);
    }

    ovl->fp = ofp;
    return IVORY_OK;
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

IvoryStatus merlin_overlay_export(const MerlinBlockOverlay *ovl,
                                  ScsiOverlayBlock **out_blocks,
                                  uint32_t *out_count) {
    if (ovl == NULL || out_blocks == NULL || out_count == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    *out_blocks = NULL;
    *out_count = 0U;

    if (!ovl->enabled || ovl->table == NULL || ovl->count == 0U || ovl->block_size == 0U) {
        return IVORY_OK;
    }

    ScsiOverlayBlock *blocks = (ScsiOverlayBlock *)calloc(ovl->count, sizeof(ScsiOverlayBlock));
    if (blocks == NULL) {
        return IVORY_ERR_OOM;
    }

    uint32_t filled = 0U;
    for (uint32_t i = 0U; i < ovl->cap && filled < ovl->count; i++) {
        const MerlinOverlayEntry *e = &ovl->table[i];
        if (e->state == 1U && e->data != NULL) {
            uint8_t *copy = (uint8_t *)malloc(ovl->block_size);
            if (copy == NULL) {
                for (uint32_t j = 0U; j < filled; j++) {
                    free(blocks[j].data);
                }
                free(blocks);
                return IVORY_ERR_OOM;
            }
            memcpy(copy, e->data, ovl->block_size);
            blocks[filled].lba = e->lba;
            blocks[filled].block_size = ovl->block_size;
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

IvoryStatus merlin_overlay_import(MerlinBlockOverlay *ovl,
                                  const ScsiOverlayBlock *blocks,
                                  uint32_t count,
                                  const MerlinOverlayFormat *fmt) {
    if (ovl == NULL || (count > 0U && blocks == NULL) || ovl->block_size == 0U) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t blk_sz = ovl->block_size;
    for (uint32_t i = 0U; i < count; i++) {
        if (blocks[i].data == NULL) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (blocks[i].block_size != blk_sz) {
            return IVORY_ERR_BAD_FORMAT;
        }
    }

    merlin_overlay_clear_mem(ovl);
    for (uint32_t i = 0U; i < count; i++) {
        if (!merlin_overlay_put_mem(ovl, blocks[i].lba, blocks[i].data, blk_sz)) {
            return IVORY_ERR_OOM;
        }
    }

    if (ovl->fp != NULL && fmt != NULL) {
        if (emu_fseek64(ovl->fp, 0U, SEEK_SET) != 0 ||
            emu_ftruncate64(ovl->fp, 0U) != 0 ||
            !merlin_overlay_write_header(ovl->fp, blk_sz, fmt)) {
            return IVORY_ERR_IO;
        }
        for (uint32_t i = 0U; i < count; i++) {
            uint8_t lba_le[8];
            merlin_ovl_put_le64(lba_le, blocks[i].lba);
            if (fwrite(lba_le, 1U, 8U, ovl->fp) != 8U ||
                fwrite(blocks[i].data, 1U, blk_sz, ovl->fp) != blk_sz) {
                return IVORY_ERR_IO;
            }
        }
        fflush(ovl->fp);
    }

    return IVORY_OK;
}
