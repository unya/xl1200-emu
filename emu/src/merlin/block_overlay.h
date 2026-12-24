/*
 * SPDX-License-Identifier: MIT
 *
 * block_overlay.h — Shared Sparse Copy-On-Write Block Overlay Table
 *
 * Used by both WD33C93/WD33C93A SCSI and DP8466 ESDI controllers.
 * Open-addressed hash table with power-of-two capacity and tombstone reuse
 * (state 0=empty, 1=occupied, 2=tombstone).
 */

#ifndef MERLIN_BLOCK_OVERLAY_H
#define MERLIN_BLOCK_OVERLAY_H

#include "ivory_emu.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define MERLIN_OVERLAY_INIT_CAP 64U

typedef struct MerlinOverlayEntry {
    uint64_t lba;
    uint8_t *data;  /* block_size bytes */
    uint8_t  state; /* 0=empty, 1=occupied, 2=tombstone */
} MerlinOverlayEntry;

typedef struct MerlinBlockOverlay {
    MerlinOverlayEntry *table;
    uint32_t            cap;
    uint32_t            count;
    FILE               *fp;
    uint32_t            block_size;
    bool                enabled;
} MerlinBlockOverlay;

/* On-disk header layout descriptor so SCSI ("IVOVL001", 16B) and ESDI ("IVOV", 12B)
 * preserve exact backward compatibility with existing .ovl files. */
typedef struct MerlinOverlayFormat {
    const uint8_t *magic;
    uint32_t       magic_len;
    uint32_t       header_size;
    uint32_t       version_off;      /* 0 if unused */
    uint32_t       version_val;
    uint32_t       block_size_off;
    bool           strict_existing;  /* fail with BAD_FORMAT on short/corrupt header */
} MerlinOverlayFormat;

/* Binary compatibility with frozen ScsiDiskTarget layout inside MerlinBoard. */
_Static_assert(sizeof(MerlinOverlayEntry) == sizeof(ScsiOverlayEntry),
               "MerlinOverlayEntry must match ScsiOverlayEntry size");

void                merlin_overlay_free(MerlinBlockOverlay *ovl);
void                merlin_overlay_clear_mem(MerlinBlockOverlay *ovl);
MerlinOverlayEntry *merlin_overlay_find(const MerlinBlockOverlay *ovl, uint64_t lba);
bool                merlin_overlay_put_mem(MerlinBlockOverlay *ovl, uint64_t lba,
                                           const uint8_t *blk, uint32_t blk_sz);
bool                merlin_overlay_write_block(MerlinBlockOverlay *ovl, uint64_t lba,
                                               const uint8_t *blk, uint32_t blk_sz);
IvoryStatus         merlin_overlay_open_file(MerlinBlockOverlay *ovl,
                                             const char *overlay_path,
                                             uint32_t block_size,
                                             const MerlinOverlayFormat *fmt);
IvoryStatus         merlin_overlay_export(const MerlinBlockOverlay *ovl,
                                          ScsiOverlayBlock **out_blocks,
                                          uint32_t *out_count);
IvoryStatus         merlin_overlay_import(MerlinBlockOverlay *ovl,
                                          const ScsiOverlayBlock *blocks,
                                          uint32_t count,
                                          const MerlinOverlayFormat *fmt);

static inline void merlin_ovl_put_le32(uint8_t dst[4], uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t merlin_ovl_get_le32(const uint8_t src[4]) {
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static inline void merlin_ovl_put_le64(uint8_t dst[8], uint64_t v) {
    for (uint32_t i = 0U; i < 8U; i++) {
        dst[i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static inline uint64_t merlin_ovl_get_le64(const uint8_t src[8]) {
    uint64_t v = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        v |= ((uint64_t)src[i]) << (i * 8U);
    }
    return v;
}

#endif /* MERLIN_BLOCK_OVERLAY_H */
