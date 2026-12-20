/*
 * SPDX-License-Identifier: MIT
 *
 * ft_snapshot.c — Symbolics FrameThrower VFT0 v3/v2 Snapshot Codec,
 *                 Pass-1 Dry-Run Validator & Cross-DLL COW Checkpoint Bridge
 *
 * Pure ISO C11: ZERO OS/POSIX/Win32/SDL headers; ZERO writable .data/.bss
 * globals; ZERO cross-DLL malloc/free (operates strictly on caller buffers).
 */

#include "ft_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ========================================================================== *
 * 1. Format Constants & Error/Cursor Helpers                                 *
 * ========================================================================== */

#define FT_CKPT_CTRL_MAGIC           UINT32_C(0x4B435446) /* "FTCK" */
#define FT_CKPT_CTRL_VERSION         UINT32_C(1)
#define FT_CKPT_FLAG_PLANAR_SHIFT    8U /* Bits <11:8>: per-board vram_is_planar for COW rewind */

/* VFT0 v2 fixed-section sizing (preserved bit-for-bit for read-only v2 upgrade) */
#define FT_V2_HEADER_U32_COUNT       6U   /* magic, ver, flags, base, w, h */
#define FT_V2_SHARED_DP_U32_COUNT    25U  /* 16 DP proc + 8 DP global + dirty_seq */
#define FT_V2_SHARED_U64_COUNT       4U   /* vblank_accum, vblank_cnt, vram_wr, hle_cnt */
#define FT_V2_BOARD_REG_U32_COUNT    32U  /* 29 board regs + irq_level + irq_vec + irq_pend */
#define FT_V2_RAMDAC_U32_COUNT \
    (FT_RAMDAC_PRIMARY_ENTRIES + FT_RAMDAC_ALT_ENTRIES + \
     FT_RAMDAC_OVL_ENTRIES + FT_RAMDAC_CTRL_ENTRIES) /* 1328 x u32 */
#define FT_V2_BOARD_FIXED_BYTES \
    (((size_t)FT_V2_BOARD_REG_U32_COUNT + (size_t)FT_V2_RAMDAC_U32_COUNT) * 4U)

/* VFT0 v3 card counters & per-board fixed sizing */
#define FT_V3_CARD_U32_COUNT         4U   /* dirty_seq, hle_last_op, hle_last_fp, reserved */
#define FT_V3_CARD_U64_COUNT         6U   /* vblank_accum, vblank_cnt, vram_wr, hle_cnt, cycles, unimpl */
#define FT_V3_BOARD_REG_U32_COUNT    33U  /* V2 32 u32 + vdp_line_count */
#define FT_V3_BOARD_FIXED_BYTES \
    (((size_t)FT_V3_BOARD_REG_U32_COUNT + (size_t)FT_V2_RAMDAC_U32_COUNT) * 4U)

#define FT_TLV_HDR_BYTES             12U  /* tag(u32) + flags(u32) + len(u32) */
#define FT_TLV_TAG_RAM0              UINT32_C(0x304D4152) /* "RAM0" (non-critical: per-lane RAMDAC addr) */
#define FT_TLV_TAG_AVP0              UINT32_C(0x30505641) /* "AVP0" (non-critical: AVP boards & LUT/sync RAM) */

static void ft_set_err(char *err_buf, size_t err_cap, const char *fmt, ...) {
    if (err_buf == NULL || err_cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err_buf, err_cap, fmt, ap);
    va_end(ap);
}

static inline void ft_emit_u32(uint8_t **p, uint32_t v) {
    ft_le32_write(*p, v);
    *p += 4U;
}

static inline void ft_emit_u64(uint8_t **p, uint64_t v) {
    ft_le64_write(*p, v);
    *p += 8U;
}

static inline void ft_emit_bytes(uint8_t **p, const void *src, size_t len) {
    if (len > 0U) {
        memcpy(*p, src, len);
        *p += len;
    }
}

static inline uint32_t ft_take_u32(const uint8_t **p) {
    uint32_t v = ft_le32_read(*p);
    *p += 4U;
    return v;
}

static inline uint64_t ft_take_u64(const uint8_t **p) {
    uint64_t v = ft_le64_read(*p);
    *p += 8U;
    return v;
}

static inline void ft_take_bytes(const uint8_t **p, void *dst, size_t len) {
    if (len > 0U) {
        memcpy(dst, *p, len);
        *p += len;
    }
}

static inline bool ft_mem_is_nonzero_u32(const uint32_t *words, uint32_t count) {
    for (uint32_t i = 0U; i < count; i++) {
        if (words[i] != 0U) {
            return true;
        }
    }
    return false;
}

static inline bool ft_mem_is_nonzero_u8(const uint8_t *bytes, uint32_t count) {
    for (uint32_t i = 0U; i < count; i++) {
        if (bytes[i] != 0U) {
            return true;
        }
    }
    return false;
}

static uint32_t ft_count_nonzero_word_chunks(const uint32_t *buf, uint32_t num_chunks) {
    uint32_t n = 0U;
    if (buf == NULL) {
        return 0U;
    }
    for (uint32_t c = 0U; c < num_chunks; c++) {
        if (ft_mem_is_nonzero_u32(buf + (size_t)c * FT_SNAP_CHUNK_WORDS, FT_SNAP_CHUNK_WORDS)) {
            n++;
        }
    }
    return n;
}

static uint32_t ft_count_nonzero_byte_chunks(const uint8_t *buf, uint32_t num_chunks) {
    uint32_t n = 0U;
    if (buf == NULL) {
        return 0U;
    }
    for (uint32_t c = 0U; c < num_chunks; c++) {
        if (ft_mem_is_nonzero_u8(buf + (size_t)c * FT_SNAP_CHUNK_BYTES, FT_SNAP_CHUNK_BYTES)) {
            n++;
        }
    }
    return n;
}

static void ft_emit_word_chunks(uint8_t **p, const uint32_t *buf, uint32_t num_chunks,
                                uint32_t expected_nonzero) {
    ft_emit_u32(p, expected_nonzero);
    if (buf == NULL || expected_nonzero == 0U) {
        return;
    }
    for (uint32_t c = 0U; c < num_chunks; c++) {
        const uint32_t *chunk = buf + (size_t)c * FT_SNAP_CHUNK_WORDS;
        if (ft_mem_is_nonzero_u32(chunk, FT_SNAP_CHUNK_WORDS)) {
            ft_emit_u32(p, c);
            for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
                ft_emit_u32(p, chunk[k]);
            }
        }
    }
}

static void ft_emit_vram_chunks(uint8_t **p, const PhotonBoard *pb,
                                uint32_t expected_nonzero) {
    ft_emit_u32(p, expected_nonzero);
    if (pb == NULL || pb->vram == NULL || expected_nonzero == 0U) {
        return;
    }
    for (uint32_t c = 0U; c < FT_SNAP_VRAM_CHUNKS_PER_BD; c++) {
        const uint8_t *chunk = pb->vram + (size_t)c * FT_SNAP_CHUNK_BYTES;
        if (ft_mem_is_nonzero_u8(chunk, FT_SNAP_CHUNK_BYTES)) {
            ft_emit_u32(p, c);
            if (!pb->vram_is_planar) {
                ft_emit_bytes(p, chunk, FT_SNAP_CHUNK_BYTES);
            } else {
                /* Convert planar 32B display words -> VFT0 v3 chunky wire format without mutating VRAM */
                for (uint32_t off = 0U; off < FT_SNAP_CHUNK_BYTES; off += 32U) {
                    ft_dp_planar_to_chunky_word(
                        (const uint32_t *)(const void *)(chunk + off),
                        *p + off, pb->has_avx2);
                }
                *p += FT_SNAP_CHUNK_BYTES;
            }
        }
    }
}

static void ft_take_word_chunks(const uint8_t **p, uint32_t *buf, uint32_t total_words,
                                uint32_t mask) {
    memset(buf, 0, (size_t)total_words * sizeof(uint32_t));
    uint32_t n = ft_take_u32(p);
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t c = ft_take_u32(p);
        uint32_t *chunk = buf + (size_t)c * FT_SNAP_CHUNK_WORDS;
        for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
            chunk[k] = ft_take_u32(p) & mask;
        }
    }
}

static void ft_take_byte_chunks(const uint8_t **p, uint8_t *buf, size_t total_bytes) {
    memset(buf, 0, total_bytes);
    uint32_t n = ft_take_u32(p);
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t c = ft_take_u32(p);
        ft_take_bytes(p, buf + (size_t)c * FT_SNAP_CHUNK_BYTES, FT_SNAP_CHUNK_BYTES);
    }
}

static bool ft_validate_sparse_section(const uint8_t **cursor, const uint8_t *end,
                                       uint32_t max_chunks) {
    if ((size_t)(end - *cursor) < 4U) {
        return false;
    }
    uint32_t count = ft_take_u32(cursor);
    if (count > max_chunks) {
        return false;
    }
    size_t chunk_stride = 4U + (size_t)FT_SNAP_CHUNK_BYTES;
    if ((size_t)(end - *cursor) < (size_t)count * chunk_stride) {
        return false;
    }
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t idx = ft_take_u32(cursor);
        if (idx >= max_chunks) {
            return false;
        }
        *cursor += FT_SNAP_CHUNK_BYTES;
    }
    return true;
}

static inline size_t ft_v2_pre_sections_bytes(uint32_t num_photons) {
    return ((size_t)FT_V2_HEADER_U32_COUNT + (size_t)FT_V2_SHARED_DP_U32_COUNT) * 4U +
           (size_t)FT_V2_SHARED_U64_COUNT * 8U +
           (size_t)num_photons * FT_V2_BOARD_FIXED_BYTES;
}

static inline size_t ft_v2_min_bytes(uint32_t num_photons) {
    return ft_v2_pre_sections_bytes(num_photons) +
           ((size_t)(num_photons * 3U + 1U) * 4U);
}

static inline size_t ft_v3_card_counters_bytes(void) {
    return (size_t)FT_V3_CARD_U32_COUNT * 4U + (size_t)FT_V3_CARD_U64_COUNT * 8U;
}

static inline uint32_t ft_ctz64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_ctzll(v);
#else
    uint32_t n = 0U;
    while ((v & UINT64_C(1)) == 0U) {
        v >>= 1;
        n++;
    }
    return n;
#endif
}

/* ========================================================================== *
 * 2. TLV Sub-Chunk Codecs (MOD0, DPB0, ASQ0, P3F0, FPU0)                     *
 * ========================================================================== */

/* --- MOD0: Mode policy, latched mode, timing & microcode hashes --- */
static size_t ft_tlv_mod0_size(uint32_t n_b) {
    /* 6 u32 + 3 u64 + 32-byte profile + n_b * 2 u64 hashes */
    return 6U * 4U + 3U * 8U + 32U + (size_t)n_b * 16U;
}

static void ft_tlv_mod0_write(const FrameThrowerCard *card, uint8_t **p) {
    ft_emit_u32(p, (uint32_t)card->cfg.mode);
    ft_emit_u32(p, card->cfg.strict_hazards ? 1U : 0U);
    ft_emit_u32(p, card->cfg.fpu_enabled ? 1U : 0U);
    ft_emit_u32(p, (uint32_t)card->latched_mode);
    ft_emit_u32(p, card->lle_active ? 1U : 0U);
    ft_emit_u32(p, card->ucode_dirty_since_latch ? 1U : 0U);
    ft_emit_u64(p, card->virtual_cycle_credit);
    ft_emit_u64(p, card->scanline_accum);
    ft_emit_u64(p, card->frame_counter);
    ft_emit_bytes(p, card->matched_profile, sizeof(card->matched_profile));
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        ft_board_ensure_ucode_hashes(pb);
        ft_emit_u64(p, pb->main_hash);
        ft_emit_u64(p, pb->sync_hash);
    }
}

static void ft_tlv_mod0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    uint32_t mode_raw    = ft_take_u32(&p);
    uint32_t strict_raw  = ft_take_u32(&p);
    uint32_t fpu_raw     = ft_take_u32(&p);
    uint32_t latched_raw = ft_take_u32(&p);
    uint32_t lle_raw     = ft_take_u32(&p);
    uint32_t dirty_raw   = ft_take_u32(&p);
    if (mode_raw <= (uint32_t)FT_MODE_LLE) {
        card->cfg.mode = (FrameThrowerMode)mode_raw;
    }
    card->cfg.strict_hazards      = (strict_raw != 0U);
    card->cfg.fpu_enabled         = (fpu_raw != 0U);
    card->latched_mode            = (latched_raw == (uint32_t)FT_EXEC_LLE) ? FT_EXEC_LLE : FT_EXEC_HLE;
    card->lle_active              = (lle_raw != 0U);
    card->ucode_dirty_since_latch = (dirty_raw != 0U);
    card->virtual_cycle_credit    = ft_take_u64(&p);
    card->scanline_accum          = ft_take_u64(&p);
    card->frame_counter           = ft_take_u64(&p);
    ft_take_bytes(&p, card->matched_profile, sizeof(card->matched_profile));
    card->matched_profile[sizeof(card->matched_profile) - 1U] = '\0';
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        card->boards[b].main_hash = ft_take_u64(&p);
        card->boards[b].sync_hash = ft_take_u64(&p);
    }
}

/* --- DPB0: Per-board 8x L1A3686 Drawing Processor state --- */
static size_t ft_tlv_dpb0_board_size(void) {
    /* 16 proc u32 + 8 dp_config u32 + 16 draw_data/inc u16 (8 u32) + 3 ctrl u32
     * + 3*64 FIFO u32 + 3*8 saved/prev u32 + 36 single-byte fields
     * + 3 u64 push timestamps + 1 u32 open_row_addr + 3 byte open_row fields + 1 pad = exact */
    return (16U + 8U + 3U + 3U * FT_DP_PER_BOARD * FT_DP_FIFO_DEPTH + 3U * FT_DP_PER_BOARD + 1U) * 4U +
           (2U * FT_DP_PER_BOARD) * 2U +
           (11U + 12U + 13U + 3U) +
           3U * 8U;
}

static size_t ft_tlv_dpb0_size(uint32_t n_b) {
    return (size_t)n_b * ft_tlv_dpb0_board_size();
}

static void ft_tlv_dpb0_write(const FrameThrowerCard *card, uint8_t **p) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonDpState *dp = &card->boards[b].dp;
        for (uint32_t i = 0U; i < 4U; i++) {
            ft_emit_u32(p, dp->plane_mask[i]);
            ft_emit_u32(p, dp->dp_alu[i]);
            ft_emit_u32(p, dp->fill_data_a[i]);
            ft_emit_u32(p, dp->fill_data_b[i]);
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            ft_emit_u32(p, dp->dp_config[i]);
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            uint8_t b2[2] = { (uint8_t)(dp->draw_data[i] & 0xFFU), (uint8_t)(dp->draw_data[i] >> 8) };
            ft_emit_bytes(p, b2, 2U);
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            uint8_t b2[2] = { (uint8_t)(dp->draw_data_inc[i] & 0xFFU), (uint8_t)(dp->draw_data_inc[i] >> 8) };
            ft_emit_bytes(p, b2, 2U);
        }
        ft_emit_u32(p, dp->draw_ctrl);
        ft_emit_u32(p, dp->src_shift);
        ft_emit_u32(p, dp->mask_shift);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            for (uint32_t k = 0U; k < FT_DP_FIFO_DEPTH; k++) {
                ft_emit_u32(p, dp->src_fifo[k][d]);
                ft_emit_u32(p, dp->mask_fifo[k][d]);
                ft_emit_u32(p, dp->dst_fifo[k][d]);
            }
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            ft_emit_u32(p, dp->src_saved[d]);
            ft_emit_u32(p, dp->mask_saved[d]);
            ft_emit_u32(p, dp->prev_read[d]);
        }
        uint8_t ptrs[11] = {
            dp->src_wr_ptr, dp->src_rd_ptr, dp->src_count,
            dp->mask_wr_ptr, dp->mask_rd_ptr, dp->mask_count,
            dp->dst_wr_ptr, dp->dst_rd_ptr, dp->dst_count,
            dp->src_ignore_first ? 1U : 0U,
            dp->mask_ignore_first ? 1U : 0U
        };
        ft_emit_bytes(p, ptrs, sizeof(ptrs));
        ft_emit_bytes(p, dp->pix_buf_src, 4U);
        ft_emit_bytes(p, dp->pix_buf_mask, 4U);
        ft_emit_bytes(p, dp->pix_buf_dst, 4U);
        uint8_t pix_meta[13] = {
            dp->pix_buf_src_rd, dp->pix_buf_src_wr, dp->pix_buf_src_cnt,
            dp->pix_buf_mask_rd, dp->pix_buf_mask_wr, dp->pix_buf_mask_cnt,
            dp->pix_buf_dst_rd, dp->pix_buf_dst_wr, dp->pix_buf_dst_cnt,
            dp->pix_out_src, dp->pix_out_mask, dp->pix_out_dst, dp->ext_mask_reg
        };
        ft_emit_bytes(p, pix_meta, sizeof(pix_meta));
        ft_emit_u64(p, dp->last_src_push_cycle);
        ft_emit_u64(p, dp->last_mask_push_cycle);
        ft_emit_u64(p, dp->last_dst_push_cycle);
        ft_emit_u32(p, dp->open_row_addr);
        uint8_t row_meta[3] = {
            dp->open_row_mode, dp->open_row_proc, dp->row_open ? 1U : 0U
        };
        ft_emit_bytes(p, row_meta, sizeof(row_meta));
    }
}

static void ft_tlv_dpb0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonDpState *dp = &card->boards[b].dp;
        for (uint32_t i = 0U; i < 4U; i++) {
            dp->plane_mask[i]  = ft_take_u32(&p);
            dp->dp_alu[i]      = ft_take_u32(&p);
            dp->fill_data_a[i] = ft_take_u32(&p);
            dp->fill_data_b[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            dp->dp_config[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            uint8_t b2[2];
            ft_take_bytes(&p, b2, 2U);
            dp->draw_data[i] = (uint16_t)((uint16_t)b2[0] | ((uint16_t)b2[1] << 8));
        }
        for (uint32_t i = 0U; i < FT_DP_PER_BOARD; i++) {
            uint8_t b2[2];
            ft_take_bytes(&p, b2, 2U);
            dp->draw_data_inc[i] = (uint16_t)((uint16_t)b2[0] | ((uint16_t)b2[1] << 8));
        }
        dp->draw_ctrl  = ft_take_u32(&p);
        dp->src_shift  = ft_take_u32(&p);
        dp->mask_shift = ft_take_u32(&p);
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            for (uint32_t k = 0U; k < FT_DP_FIFO_DEPTH; k++) {
                dp->src_fifo[k][d]  = ft_take_u32(&p);
                dp->mask_fifo[k][d] = ft_take_u32(&p);
                dp->dst_fifo[k][d]  = ft_take_u32(&p);
            }
        }
        for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
            dp->src_saved[d]  = ft_take_u32(&p);
            dp->mask_saved[d] = ft_take_u32(&p);
            dp->prev_read[d]  = ft_take_u32(&p);
        }
        uint8_t ptrs[11];
        ft_take_bytes(&p, ptrs, sizeof(ptrs));
        dp->src_wr_ptr        = ptrs[0] & 7U;
        dp->src_rd_ptr        = ptrs[1] & 7U;
        dp->src_count         = (ptrs[2] <= FT_DP_FIFO_DEPTH) ? ptrs[2] : FT_DP_FIFO_DEPTH;
        dp->mask_wr_ptr       = ptrs[3] & 7U;
        dp->mask_rd_ptr       = ptrs[4] & 7U;
        dp->mask_count        = (ptrs[5] <= FT_DP_FIFO_DEPTH) ? ptrs[5] : FT_DP_FIFO_DEPTH;
        dp->dst_wr_ptr        = ptrs[6] & 7U;
        dp->dst_rd_ptr        = ptrs[7] & 7U;
        dp->dst_count         = (ptrs[8] <= FT_DP_FIFO_DEPTH) ? ptrs[8] : FT_DP_FIFO_DEPTH;
        dp->src_ignore_first  = (ptrs[9] != 0U);
        dp->mask_ignore_first = (ptrs[10] != 0U);
        ft_take_bytes(&p, dp->pix_buf_src, 4U);
        ft_take_bytes(&p, dp->pix_buf_mask, 4U);
        ft_take_bytes(&p, dp->pix_buf_dst, 4U);
        uint8_t pix_meta[13];
        ft_take_bytes(&p, pix_meta, sizeof(pix_meta));
        dp->pix_buf_src_rd   = pix_meta[0] & 3U;
        dp->pix_buf_src_wr   = pix_meta[1] & 3U;
        dp->pix_buf_src_cnt  = (pix_meta[2] <= 4U) ? pix_meta[2] : 4U;
        dp->pix_buf_mask_rd  = pix_meta[3] & 3U;
        dp->pix_buf_mask_wr  = pix_meta[4] & 3U;
        dp->pix_buf_mask_cnt = (pix_meta[5] <= 4U) ? pix_meta[5] : 4U;
        dp->pix_buf_dst_rd   = pix_meta[6] & 3U;
        dp->pix_buf_dst_wr   = pix_meta[7] & 3U;
        dp->pix_buf_dst_cnt  = (pix_meta[8] <= 4U) ? pix_meta[8] : 4U;
        dp->pix_out_src      = pix_meta[9];
        dp->pix_out_mask     = pix_meta[10];
        dp->pix_out_dst      = pix_meta[11];
        dp->ext_mask_reg     = pix_meta[12];
        dp->last_src_push_cycle  = ft_take_u64(&p);
        dp->last_mask_push_cycle = ft_take_u64(&p);
        dp->last_dst_push_cycle  = ft_take_u64(&p);
        dp->open_row_addr        = ft_take_u32(&p);
        uint8_t row_meta[3];
        ft_take_bytes(&p, row_meta, sizeof(row_meta));
        dp->open_row_mode = row_meta[0];
        dp->open_row_proc = row_meta[1];
        dp->row_open      = (row_meta[2] != 0U);
        ft_dp_invalidate_all_ctx(&card->boards[b]);
    }
}

/* --- ASQ0: Per-board XL-8136 + XL-8137 + Dual Read FIFOs + PHOTON ASQ ASIC --- */
static size_t ft_tlv_asq0_board_size(void) {
    /* PSU: 11 u32 + 32 stack u32 + 4 u32 (delay_target, abort_wait, no_preempt_run, run_state) + 8 bytes flags
     * IPU: 32 r + 4 rp + 8 u32 (psr,adr,am,al,flr,sar,mul_state,div_state) + 2 bytes (bank_sel, div_active)
     * Read FIFOs: 2 * (4 u32 + 3 bytes)
     * Read pipe: 8 * (1 u64 + 1 u32 + 3 bytes) + 2 u64 timestamps
     * AD pipe: 2 * (1 u32 + 2 bytes)
     * ASIC: Sync(9 u32 + 3 bytes) + Diff(3 u32) + AddrGen(6 u32) + DPAddr(2 bytes)
     *       + FG(5 u32) + PixMult(6 u32 + 7 bytes) + Counters(1 u32 + 5 u64) */
    size_t psu    = (11U + FT_ASQ_STACK_SIZE + 4U) * 4U + 8U;
    size_t ipu    = (32U + 4U + 8U) * 4U + 2U;
    size_t rfifo  = 2U * ((FT_ASQ_READ_FIFO_CAP + 1U) * 4U + 3U);
    size_t rpipe  = (size_t)FT_ASQ_READ_PIPE_SLOTS * (8U + 4U + 3U) + 2U * 8U;
    size_t adpipe = 2U * (4U + 2U);
    size_t asic   = (9U + 3U + 6U + 5U + 6U + 1U) * 4U + (3U + 2U + 7U) + 5U * 8U;
    return psu + ipu + rfifo + rpipe + adpipe + asic;
}

static size_t ft_tlv_asq0_size(uint32_t n_b) {
    return (size_t)n_b * ft_tlv_asq0_board_size();
}

static void ft_tlv_asq0_write(const FrameThrowerCard *card, uint8_t **p) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonAsq *a = &card->boards[b].asq;
        /* XL-8136 PSU */
        ft_emit_u32(p, a->ca);
        ft_emit_u32(p, a->next_ca);
        ft_emit_u32(p, a->intr_level);
        ft_emit_u32(p, a->sp);
        ft_emit_u32(p, a->ssr);
        ft_emit_u32(p, a->tim);
        ft_emit_u32(p, a->iea);
        ft_emit_u32(p, a->ifa);
        ft_emit_u32(p, a->brk);
        ft_emit_u32(p, a->ibr);
        ft_emit_u32(p, a->ila);
        for (uint32_t i = 0U; i < FT_ASQ_STACK_SIZE; i++) {
            ft_emit_u32(p, a->stack[i]);
        }
        ft_emit_u32(p, a->delay_target);
        ft_emit_u32(p, a->abort_wait_cycles);
        ft_emit_u32(p, a->no_preempt_run);
        ft_emit_u32(p, (uint32_t)a->run_state);
        uint8_t psu_flags[8] = {
            a->neut_next ? 1U : 0U,
            a->delay_slot ? 1U : 0U,
            a->delay_target_valid ? 1U : 0U,
            a->ext_pending,
            a->in_abort ? 1U : 0U,
            a->single_step_armed ? 1U : 0U,
            a->idle_parked ? 1U : 0U,
            a->p3_stalled ? 1U : 0U
        };
        ft_emit_bytes(p, psu_flags, sizeof(psu_flags));

        /* XL-8137 IPU */
        for (uint32_t i = 0U; i < 32U; i++) {
            ft_emit_u32(p, a->r[i]);
        }
        for (uint32_t i = 0U; i < 4U; i++) {
            ft_emit_u32(p, a->rp[i]);
        }
        ft_emit_u32(p, a->psr);
        ft_emit_u32(p, a->adr);
        ft_emit_u32(p, a->am);
        ft_emit_u32(p, a->al);
        ft_emit_u32(p, a->flr);
        ft_emit_u32(p, a->sar);
        ft_emit_u32(p, a->mul_state);
        ft_emit_u32(p, a->div_state);
        uint8_t ipu_flags[2] = { a->bank_sel ? 1U : 0U, a->div_active ? 1U : 0U };
        ft_emit_bytes(p, ipu_flags, sizeof(ipu_flags));

        /* Dual read FIFOs */
        for (uint32_t f = 0U; f < 2U; f++) {
            for (uint32_t k = 0U; k < FT_ASQ_READ_FIFO_CAP; k++) {
                ft_emit_u32(p, a->read_fifo[f].data[k]);
            }
            ft_emit_u32(p, a->read_fifo[f].last_popped);
            uint8_t fmeta[3] = { a->read_fifo[f].head, a->read_fifo[f].tail, a->read_fifo[f].count };
            ft_emit_bytes(p, fmeta, 3U);
        }

        /* Read latency pipe */
        for (uint32_t s = 0U; s < FT_ASQ_READ_PIPE_SLOTS; s++) {
            ft_emit_u64(p, a->read_pipe[s].ready_cycle);
            ft_emit_u32(p, a->read_pipe[s].value);
            uint8_t pmeta[3] = {
                a->read_pipe[s].intr_lvl,
                a->read_pipe[s].valid ? 1U : 0U,
                a->read_pipe[s].is_slow ? 1U : 0U
            };
            ft_emit_bytes(p, pmeta, 3U);
        }
        ft_emit_u64(p, a->last_slow_local_cycle);
        ft_emit_u64(p, a->last_mem_dp_read_cycle);

        /* AD-bus write pipeline */
        for (uint32_t s = 0U; s < 2U; s++) {
            ft_emit_u32(p, a->ad_pipe[s].value);
            uint8_t ameta[2] = { a->ad_pipe[s].valid ? 1U : 0U, a->ad_pipe[s].reg_idx };
            ft_emit_bytes(p, ameta, 2U);
        }

        /* Sync / Blank */
        ft_emit_u32(p, a->sync_control);
        ft_emit_u32(p, a->sync_control_next);
        ft_emit_u32(p, a->sync_test);
        ft_emit_u32(p, a->sync_timing);
        ft_emit_u32(p, a->sync_timing_next);
        ft_emit_u32(p, a->blank_timing);
        ft_emit_u32(p, a->blank_timing_next);
        ft_emit_u32(p, a->sync_counter);
        ft_emit_u32(p, a->sync_clk_frac);
        uint8_t sflags[3] = { a->sync_out ? 1U : 0U, a->blank_out ? 1U : 0U, a->intr_out ? 1U : 0U };
        ft_emit_bytes(p, sflags, 3U);

        /* Diff Engine */
        ft_emit_u32(p, (uint32_t)a->diff_op0);
        ft_emit_u32(p, (uint32_t)a->diff_acc);
        ft_emit_u32(p, (uint32_t)a->diff_op1);

        /* Addr Gen */
        ft_emit_u32(p, a->ad_reg);
        ft_emit_u32(p, a->addr_gen_op0);
        ft_emit_u32(p, a->addr_gen_ctrl);
        ft_emit_u32(p, a->addr_gen_op1);
        ft_emit_u32(p, a->addr_gen_acc);
        ft_emit_u32(p, a->addr_gen_last_edge);

        /* DP Addr Gen */
        uint8_t dp_ag[2] = { a->dp_addr_acc, a->dp_addr_inc };
        ft_emit_bytes(p, dp_ag, 2U);

        /* Framegrabber Counters */
        ft_emit_u32(p, a->fg_inc);
        ft_emit_u32(p, a->fg_curr_addr);
        ft_emit_u32(p, a->fg_next_addr);
        ft_emit_u32(p, a->fg_curr_count);
        ft_emit_u32(p, a->fg_next_count);

        /* Pixel Multiplier & Soft-Matte */
        ft_emit_u32(p, (uint32_t)a->pix_prod_s1);
        ft_emit_u32(p, (uint32_t)a->pix_prod_s2);
        ft_emit_u32(p, a->pix_mult_in);
        ft_emit_u32(p, a->pix_mult_prod);
        ft_emit_u32(p, a->pix_mult_prod_fudged);
        ft_emit_u32(p, a->soft_matte_sum);
        uint8_t pmb[7] = {
            a->pix_fg, a->pix_bg, a->pix_bg_d1, a->pix_bg_d2, a->pix_matte,
            a->pix_mult_prod_to_in_active ? 1U : 0U, a->pix_mult_prod_to_in_val
        };
        ft_emit_bytes(p, pmb, sizeof(pmb));

        /* Counters */
        ft_emit_u32(p, a->last_ad_bus_val);
        ft_emit_u64(p, a->cycle_count);
        ft_emit_u64(p, a->sync_irq_count);
        ft_emit_u64(p, a->ext2_irq_count);
        ft_emit_u64(p, a->ext4_irq_count);
        ft_emit_u64(p, a->hazard_count);
    }
}

static void ft_tlv_asq0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonAsq *a = &card->boards[b].asq;
        uint32_t raw_next = 0U;
        uint32_t raw_dt   = 0U;
        a->ca         = ft_take_u32(&p) & (FT_UCODE_WORDS - 1U);
        raw_next      = ft_take_u32(&p);
        a->next_ca    = (raw_next & UINT32_C(0x80000000)) | (raw_next & (FT_UCODE_WORDS - 1U));
        a->intr_level = ft_take_u32(&p) & 1U;
        uint32_t sp   = ft_take_u32(&p);
        a->sp         = (sp <= FT_ASQ_STACK_SIZE) ? sp : FT_ASQ_STACK_SIZE;
        a->ssr        = ft_take_u32(&p);
        a->tim        = ft_take_u32(&p);
        a->iea        = ft_take_u32(&p);
        a->ifa        = ft_take_u32(&p);
        a->brk        = ft_take_u32(&p);
        a->ibr        = ft_take_u32(&p);
        a->ila        = ft_take_u32(&p);
        for (uint32_t i = 0U; i < FT_ASQ_STACK_SIZE; i++) {
            a->stack[i] = ft_take_u32(&p);
        }
        raw_dt               = ft_take_u32(&p);
        a->delay_target      = (raw_dt & UINT32_C(0x80000000)) | (raw_dt & (FT_UCODE_WORDS - 1U));
        a->abort_wait_cycles = ft_take_u32(&p);
        a->no_preempt_run    = ft_take_u32(&p);
        uint32_t rs          = ft_take_u32(&p);
        a->run_state         = (rs <= (uint32_t)FT_RUN_STALLED) ? (FrameThrowerRunState)rs : FT_RUN_HALTED;
        uint8_t psu_flags[8];
        ft_take_bytes(&p, psu_flags, sizeof(psu_flags));
        a->neut_next          = (psu_flags[0] != 0U);
        a->delay_slot         = (psu_flags[1] != 0U);
        a->delay_target_valid = (psu_flags[2] != 0U);
        a->ext_pending        = psu_flags[3] & 0x07U;
        a->in_abort           = (psu_flags[4] != 0U);
        a->single_step_armed  = (psu_flags[5] != 0U);
        a->idle_parked        = (psu_flags[6] != 0U);
        a->p3_stalled         = (psu_flags[7] != 0U);

        for (uint32_t i = 0U; i < 32U; i++) {
            a->r[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < 4U; i++) {
            a->rp[i] = ft_take_u32(&p);
        }
        a->psr       = ft_take_u32(&p);
        a->adr       = ft_take_u32(&p);
        a->am        = ft_take_u32(&p);
        a->al        = ft_take_u32(&p);
        a->flr       = ft_take_u32(&p);
        a->sar       = ft_take_u32(&p);
        a->mul_state = ft_take_u32(&p);
        a->div_state = ft_take_u32(&p);
        uint8_t ipu_flags[2];
        ft_take_bytes(&p, ipu_flags, sizeof(ipu_flags));
        a->bank_sel   = (ipu_flags[0] != 0U);
        a->div_active = (ipu_flags[1] != 0U);

        for (uint32_t f = 0U; f < 2U; f++) {
            for (uint32_t k = 0U; k < FT_ASQ_READ_FIFO_CAP; k++) {
                a->read_fifo[f].data[k] = ft_take_u32(&p);
            }
            a->read_fifo[f].last_popped = ft_take_u32(&p);
            uint8_t fmeta[3];
            ft_take_bytes(&p, fmeta, 3U);
            a->read_fifo[f].head  = (fmeta[0] < FT_ASQ_READ_FIFO_CAP) ? fmeta[0] : 0U;
            a->read_fifo[f].tail  = (fmeta[1] < FT_ASQ_READ_FIFO_CAP) ? fmeta[1] : 0U;
            a->read_fifo[f].count = (fmeta[2] <= FT_ASQ_READ_FIFO_CAP) ? fmeta[2] : FT_ASQ_READ_FIFO_CAP;
        }

        uint32_t rp_cnt = 0U;
        for (uint32_t s = 0U; s < FT_ASQ_READ_PIPE_SLOTS; s++) {
            a->read_pipe[s].ready_cycle = ft_take_u64(&p);
            a->read_pipe[s].value       = ft_take_u32(&p);
            uint8_t pmeta[3];
            ft_take_bytes(&p, pmeta, 3U);
            a->read_pipe[s].intr_lvl = pmeta[0] & 1U;
            a->read_pipe[s].valid    = (pmeta[1] != 0U);
            a->read_pipe[s].is_slow  = (pmeta[2] != 0U);
            if (a->read_pipe[s].valid) {
                rp_cnt++;
            }
        }
        a->read_pipe_count        = rp_cnt;
        a->sync_countdown         = 0U;
        a->rfi0_guard             = 0U;
        a->idle_poll_hits         = 0U;
        a->idle_poll_pc           = 0U;
        a->idle_poll_fp           = 0U;
        a->idle_poll_had_write    = false;
        a->last_slow_local_cycle  = ft_take_u64(&p);
        a->last_mem_dp_read_cycle = ft_take_u64(&p);

        for (uint32_t s = 0U; s < 2U; s++) {
            a->ad_pipe[s].value = ft_take_u32(&p);
            uint8_t ameta[2];
            ft_take_bytes(&p, ameta, 2U);
            a->ad_pipe[s].valid   = (ameta[0] != 0U);
            a->ad_pipe[s].reg_idx = ameta[1] & 0x1FU;
        }

        a->sync_control      = ft_take_u32(&p);
        a->sync_control_next = ft_take_u32(&p);
        a->sync_test         = ft_take_u32(&p);
        a->sync_timing       = ft_take_u32(&p);
        a->sync_timing_next  = ft_take_u32(&p);
        a->blank_timing      = ft_take_u32(&p);
        a->blank_timing_next = ft_take_u32(&p);
        a->sync_counter      = ft_take_u32(&p) & 0x3FFU;
        a->sync_clk_frac     = ft_take_u32(&p);
        uint8_t sflags[3];
        ft_take_bytes(&p, sflags, 3U);
        a->sync_out  = (sflags[0] != 0U);
        a->blank_out = (sflags[1] != 0U);
        a->intr_out  = (sflags[2] != 0U);

        a->diff_op0 = (uint16_t)(ft_take_u32(&p) & 0xFFFFU);
        a->diff_acc = (uint16_t)(ft_take_u32(&p) & 0xFFFFU);
        a->diff_op1 = (uint16_t)(ft_take_u32(&p) & 0xFFFFU);

        a->ad_reg             = ft_take_u32(&p);
        a->addr_gen_op0       = ft_take_u32(&p);
        a->addr_gen_ctrl      = ft_take_u32(&p);
        a->addr_gen_op1       = ft_take_u32(&p);
        a->addr_gen_acc       = ft_take_u32(&p);
        a->addr_gen_last_edge = ft_take_u32(&p) & 0x1FU;

        uint8_t dp_ag[2];
        ft_take_bytes(&p, dp_ag, 2U);
        a->dp_addr_acc = dp_ag[0];
        a->dp_addr_inc = dp_ag[1];

        a->fg_inc        = ft_take_u32(&p) & 0x1FU;
        a->fg_curr_addr  = ft_take_u32(&p) & UINT32_C(0x07FFFFFF);
        a->fg_next_addr  = ft_take_u32(&p);
        a->fg_curr_count = ft_take_u32(&p) & 0x3FU;
        a->fg_next_count = ft_take_u32(&p) & 0x3FU;

        a->pix_prod_s1          = (int32_t)ft_take_u32(&p);
        a->pix_prod_s2          = (int32_t)ft_take_u32(&p);
        a->pix_mult_in          = ft_take_u32(&p);
        a->pix_mult_prod        = ft_take_u32(&p);
        a->pix_mult_prod_fudged = ft_take_u32(&p);
        a->soft_matte_sum       = ft_take_u32(&p);
        uint8_t pmb[7];
        ft_take_bytes(&p, pmb, sizeof(pmb));
        a->pix_fg                      = pmb[0];
        a->pix_bg                      = pmb[1];
        a->pix_bg_d1                   = pmb[2];
        a->pix_bg_d2                   = pmb[3];
        a->pix_matte                   = pmb[4];
        a->pix_mult_prod_to_in_active  = (pmb[5] != 0U);
        a->pix_mult_prod_to_in_val     = pmb[6];

        a->last_ad_bus_val = ft_take_u32(&p);
        a->cycle_count     = ft_take_u64(&p);
        a->sync_irq_count  = ft_take_u64(&p);
        a->ext2_irq_count  = ft_take_u64(&p);
        a->ext4_irq_count  = ft_take_u64(&p);
        a->hazard_count    = ft_take_u64(&p);
    }
}

/* --- P3F0: P3 Interboard Fabric --- */
static size_t ft_tlv_p3f0_size(void) {
    /* 4 slots * (64 bytes data + 5 u32) + 2 bytes + 2 u32 */
    return (size_t)FT_NUM_PHOTONS * ((size_t)FT_P3_RX_FIFO_CAP + 5U * 4U) + 2U + 2U * 4U;
}

static void ft_tlv_p3f0_write(const FrameThrowerCard *card, uint8_t **p) {
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        const FtP3SlotFifo *rx = &card->p3.rx[b];
        ft_emit_bytes(p, rx->data, FT_P3_RX_FIFO_CAP);
        ft_emit_u32(p, (uint32_t)rx->head);
        ft_emit_u32(p, (uint32_t)rx->tail);
        ft_emit_u32(p, (uint32_t)rx->count);
        ft_emit_u32(p, rx->tx_stalls);
        ft_emit_u32(p, rx->rx_stalls);
    }
    uint8_t b2[2] = { card->p3.bus_data, card->p3.handshake_wired };
    ft_emit_bytes(p, b2, 2U);
    ft_emit_u32(p, card->p3.active_traffic);
    ft_emit_u32(p, card->p3.deadlock_cycles);
}

static void ft_tlv_p3f0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        FtP3SlotFifo *rx = &card->p3.rx[b];
        ft_take_bytes(&p, rx->data, FT_P3_RX_FIFO_CAP);
        uint32_t head  = ft_take_u32(&p);
        uint32_t tail  = ft_take_u32(&p);
        uint32_t count = ft_take_u32(&p);
        rx->head       = (uint16_t)(head % FT_P3_RX_FIFO_CAP);
        rx->tail       = (uint16_t)(tail % FT_P3_RX_FIFO_CAP);
        rx->count      = (count <= FT_P3_RX_FIFO_CAP) ? (uint16_t)count : (uint16_t)FT_P3_RX_FIFO_CAP;
        rx->tx_stalls  = ft_take_u32(&p);
        rx->rx_stalls  = ft_take_u32(&p);
    }
    uint8_t b2[2];
    ft_take_bytes(&p, b2, 2U);
    card->p3.bus_data        = b2[0];
    card->p3.handshake_wired = b2[1] & 0x0FU;
    card->p3.active_traffic  = ft_take_u32(&p);
    card->p3.deadlock_cycles = ft_take_u32(&p);
}

/* --- FPU0: Critical Phase 2 TI TMS34082 FPU TLV --- */
static size_t ft_tlv_fpu0_size(const FrameThrowerCard *card, uint32_t *out_mask) {
    uint32_t mask = 0U;
    size_t total = 0U;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (card->boards[b].fpu != NULL) {
            size_t sub = ft_fpu_save_tlv(card->boards[b].fpu, NULL, 0U);
            if (sub > 0U) {
                mask |= (UINT32_C(1) << b);
                total += 4U + sub;
            }
        }
    }
    if (out_mask != NULL) {
        *out_mask = mask;
    }
    return (mask != 0U) ? (4U + total) : 0U;
}

static bool ft_tlv_fpu0_write(const FrameThrowerCard *card, uint32_t mask, uint8_t **p) {
    ft_emit_u32(p, mask);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if ((mask & (UINT32_C(1) << b)) == 0U) {
            continue;
        }
        size_t sub = ft_fpu_save_tlv(card->boards[b].fpu, NULL, 0U);
        ft_emit_u32(p, (uint32_t)sub);
        size_t wrote = ft_fpu_save_tlv(card->boards[b].fpu, *p, sub);
        if (wrote != sub) {
            return false;
        }
        *p += wrote;
    }
    return true;
}

static bool ft_tlv_fpu0_validate(const uint8_t *src, size_t len, uint32_t n_b,
                                 char *err_buf, size_t err_cap, size_t tlv_off) {
    if (len < 4U) {
        ft_set_err(err_buf, err_cap, "FPU0 TLV truncated at offset %zu", tlv_off);
        return false;
    }
    const uint8_t *p = src;
    const uint8_t *end = src + len;
    uint32_t mask = ft_take_u32(&p);
    uint32_t valid_mask = (n_b >= 4U) ? 0x0FU : ((UINT32_C(1) << n_b) - 1U);
    if ((mask & ~valid_mask) != 0U) {
        ft_set_err(err_buf, err_cap, "FPU0 board mask 0x%X exceeds %u boards at offset %zu",
                   mask, n_b, tlv_off);
        return false;
    }
    for (uint32_t b = 0U; b < n_b; b++) {
        if ((mask & (UINT32_C(1) << b)) == 0U) {
            continue;
        }
        if ((size_t)(end - p) < 4U) {
            ft_set_err(err_buf, err_cap, "FPU0 board %u header truncated at offset %zu", b, tlv_off);
            return false;
        }
        uint32_t sub_len = ft_take_u32(&p);
        if ((size_t)sub_len > (size_t)(end - p)) {
            ft_set_err(err_buf, err_cap, "FPU0 board %u payload overflow (%uB) at offset %zu",
                       b, sub_len, tlv_off);
            return false;
        }
        p += sub_len;
    }
    if (p != end) {
        ft_set_err(err_buf, err_cap, "FPU0 trailing bytes at offset %zu", tlv_off);
        return false;
    }
    return true;
}

static IvoryStatus ft_tlv_fpu0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    uint32_t mask = ft_take_u32(&p);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if ((mask & (UINT32_C(1) << b)) == 0U) {
            if (pb->fpu != NULL) {
                ft_fpu_destroy(pb->fpu);
                pb->fpu = NULL;
            }
            continue;
        }
        uint32_t sub_len = ft_take_u32(&p);
        if (pb->fpu == NULL) {
            pb->fpu = ft_fpu_create();
            if (pb->fpu == NULL) {
                return IVORY_ERR_OOM;
            }
        }
        IvoryStatus st = ft_fpu_load_tlv(pb->fpu, p, sub_len);
        if (st != IVORY_OK) {
            return st;
        }
        p += sub_len;
    }
    if (mask != 0U) {
        card->cfg.fpu_enabled = true;
    }
    return IVORY_OK;
}

/* --- RAM0: Non-critical per-lane Bt461 RAMDAC indirect address registers --- */
static size_t ft_tlv_ram0_size(uint32_t n_b) {
    return (size_t)n_b * 8U;
}

static void ft_tlv_ram0_write(const FrameThrowerCard *card, uint8_t **p) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        ft_emit_u32(p, pb->ramdac_addr_lo);
        ft_emit_u32(p, pb->ramdac_addr_hi & UINT32_C(0x03030303));
    }
}

static void ft_tlv_ram0_read(FrameThrowerCard *card, const uint8_t *src) {
    const uint8_t *p = src;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        pb->ramdac_addr_lo = ft_take_u32(&p);
        pb->ramdac_addr_hi = ft_take_u32(&p) & UINT32_C(0x03030303);
        pb->ramdac_addr    = (pb->ramdac_addr_lo & 0xFFU) |
                             ((pb->ramdac_addr_hi & 0x03U) << 8);
    }
}

/* --- Common TLV Block (count + MOD0 + DPB0 + ASQ0 + P3F0 + RAM0 + optional FPU0) --- */
static size_t ft_tlv_section_size(const FrameThrowerCard *card,
                                  uint32_t *out_count, uint32_t *out_fpu_mask) {
    uint32_t n_b = card->num_photons;
    uint32_t count = 5U;
    size_t total = 4U; /* tlv_count */
    total += FT_TLV_HDR_BYTES + ft_tlv_mod0_size(n_b);
    total += FT_TLV_HDR_BYTES + ft_tlv_dpb0_size(n_b);
    total += FT_TLV_HDR_BYTES + ft_tlv_asq0_size(n_b);
    total += FT_TLV_HDR_BYTES + ft_tlv_p3f0_size();
    total += FT_TLV_HDR_BYTES + ft_tlv_ram0_size(n_b);

    uint32_t fpu_mask = 0U;
    size_t fpu_sz = ft_tlv_fpu0_size(card, &fpu_mask);
    if (fpu_sz > 0U) {
        count++;
        total += FT_TLV_HDR_BYTES + fpu_sz;
    }
    size_t avp_sz = ft_avp_save_tlv(card->avp, NULL, 0U);
    if (avp_sz > 0U) {
        count++;
        total += FT_TLV_HDR_BYTES + avp_sz;
    }
    if (out_count != NULL) {
        *out_count = count;
    }
    if (out_fpu_mask != NULL) {
        *out_fpu_mask = fpu_mask;
    }
    return total;
}

static bool ft_tlv_section_write(const FrameThrowerCard *card, uint8_t **p) {
    uint32_t n_b = card->num_photons;
    uint32_t tlv_count = 0U;
    uint32_t fpu_mask = 0U;
    (void)ft_tlv_section_size(card, &tlv_count, &fpu_mask);

    ft_emit_u32(p, tlv_count);

    /* MOD0 */
    ft_emit_u32(p, FT_TLV_TAG_MOD0);
    ft_emit_u32(p, 0U);
    ft_emit_u32(p, (uint32_t)ft_tlv_mod0_size(n_b));
    ft_tlv_mod0_write(card, p);

    /* DPB0 (critical) */
    ft_emit_u32(p, FT_TLV_TAG_DPB0);
    ft_emit_u32(p, FT_SNAP_TLV_CRITICAL_BIT);
    ft_emit_u32(p, (uint32_t)ft_tlv_dpb0_size(n_b));
    ft_tlv_dpb0_write(card, p);

    /* ASQ0 (critical) */
    ft_emit_u32(p, FT_TLV_TAG_ASQ0);
    ft_emit_u32(p, FT_SNAP_TLV_CRITICAL_BIT);
    ft_emit_u32(p, (uint32_t)ft_tlv_asq0_size(n_b));
    ft_tlv_asq0_write(card, p);

    /* P3F0 */
    ft_emit_u32(p, FT_TLV_TAG_P3F0);
    ft_emit_u32(p, 0U);
    ft_emit_u32(p, (uint32_t)ft_tlv_p3f0_size());
    ft_tlv_p3f0_write(card, p);

    /* RAM0 (non-critical: per-lane Bt461 RAMDAC indirect addresses) */
    ft_emit_u32(p, FT_TLV_TAG_RAM0);
    ft_emit_u32(p, 0U);
    ft_emit_u32(p, (uint32_t)ft_tlv_ram0_size(n_b));
    ft_tlv_ram0_write(card, p);

    /* FPU0 (critical, emitted only when FPU is present) */
    if (fpu_mask != 0U) {
        size_t fpu_sz = ft_tlv_fpu0_size(card, NULL);
        ft_emit_u32(p, FT_TLV_TAG_FPU0);
        ft_emit_u32(p, FT_SNAP_TLV_CRITICAL_BIT);
        ft_emit_u32(p, (uint32_t)fpu_sz);
        if (!ft_tlv_fpu0_write(card, fpu_mask, p)) {
            return false;
        }
    }

    /* AVP0 (non-critical, emitted only when AVP board(s) are attached) */
    size_t avp_sz = ft_avp_save_tlv(card->avp, NULL, 0U);
    if (avp_sz > 0U) {
        ft_emit_u32(p, FT_TLV_TAG_AVP0);
        ft_emit_u32(p, 0U);
        ft_emit_u32(p, (uint32_t)avp_sz);
        size_t wrote = ft_avp_save_tlv(card->avp, *p, avp_sz);
        if (wrote != avp_sz) {
            return false;
        }
        *p += wrote;
    }
    return true;
}

static IvoryStatus ft_tlv_section_validate(const uint8_t *base,
                                           const uint8_t **cursor,
                                           const uint8_t *end,
                                           uint32_t n_b,
                                           uint32_t snap_version,
                                           char *err_buf, size_t err_cap) {
    if ((size_t)(end - *cursor) < 4U) {
        ft_set_err(err_buf, err_cap, "VFT0 v%u truncated TLV count at offset %zu",
                   snap_version, (size_t)(*cursor - base));
        return IVORY_ERR_BAD_FORMAT;
    }
    uint32_t tlv_count = ft_take_u32(cursor);
    if (tlv_count > 64U) {
        ft_set_err(err_buf, err_cap, "VFT0 v%u excessive TLV count %u at offset %zu",
                   snap_version, tlv_count, (size_t)(*cursor - base));
        return IVORY_ERR_BAD_FORMAT;
    }

    for (uint32_t i = 0U; i < tlv_count; i++) {
        size_t tlv_off = (size_t)(*cursor - base);
        if ((size_t)(end - *cursor) < FT_TLV_HDR_BYTES) {
            ft_set_err(err_buf, err_cap, "VFT0 v%u truncated TLV header at offset %zu",
                       snap_version, tlv_off);
            return IVORY_ERR_BAD_FORMAT;
        }
        uint32_t tag   = ft_take_u32(cursor);
        uint32_t flags = ft_take_u32(cursor);
        uint32_t len   = ft_take_u32(cursor);
        if ((size_t)len > (size_t)(end - *cursor)) {
            ft_set_err(err_buf, err_cap, "VFT0 v%u TLV 0x%08X length %u overflows payload at offset %zu",
                       snap_version, tag, len, tlv_off);
            return IVORY_ERR_BAD_FORMAT;
        }
        const uint8_t *body = *cursor;
        *cursor += len;

        switch (tag) {
        case FT_TLV_TAG_MOD0:
            if (len != ft_tlv_mod0_size(n_b)) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u MOD0 size mismatch (%u != %zu) at offset %zu",
                           snap_version, len, ft_tlv_mod0_size(n_b), tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_DPB0:
            if (len != ft_tlv_dpb0_size(n_b)) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u DPB0 size mismatch (%u != %zu) at offset %zu",
                           snap_version, len, ft_tlv_dpb0_size(n_b), tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_ASQ0:
            if (len != ft_tlv_asq0_size(n_b)) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u ASQ0 size mismatch (%u != %zu) at offset %zu",
                           snap_version, len, ft_tlv_asq0_size(n_b), tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_P3F0:
            if (len != ft_tlv_p3f0_size()) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u P3F0 size mismatch (%u != %zu) at offset %zu",
                           snap_version, len, ft_tlv_p3f0_size(), tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_RAM0:
            if (len != ft_tlv_ram0_size(n_b)) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u RAM0 size mismatch (%u != %zu) at offset %zu",
                           snap_version, len, ft_tlv_ram0_size(n_b), tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_FPU0:
            if (!ft_tlv_fpu0_validate(body, len, n_b, err_buf, err_cap, tlv_off)) {
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        case FT_TLV_TAG_AVP0:
            if (!ft_avp_validate_tlv(body, len)) {
                ft_set_err(err_buf, err_cap, "VFT0 v%u AVP0 payload invalid (len=%u) at offset %zu",
                           snap_version, len, tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            break;
        default:
            if ((flags & FT_SNAP_TLV_CRITICAL_BIT) != 0U) {
                char tag_str[5];
                tag_str[0] = (char)(tag & 0xFFU);
                tag_str[1] = (char)((tag >> 8) & 0xFFU);
                tag_str[2] = (char)((tag >> 16) & 0xFFU);
                tag_str[3] = (char)((tag >> 24) & 0xFFU);
                tag_str[4] = '\0';
                for (uint32_t c = 0U; c < 4U; c++) {
                    if (tag_str[c] < 0x20 || tag_str[c] > 0x7E) {
                        tag_str[c] = '?';
                    }
                }
                ft_set_err(err_buf, err_cap,
                           "VFT0 v%u unknown critical TLV '%s' (0x%08X) at offset %zu",
                           snap_version, tag_str, tag, tlv_off);
                return IVORY_ERR_BAD_FORMAT;
            }
            /* Non-critical unknown TLV: skip forward-compatibly */
            break;
        }
    }
    return IVORY_OK;
}

static IvoryStatus ft_tlv_section_read(FrameThrowerCard *card, const uint8_t **cursor) {
    uint32_t tlv_count = ft_take_u32(cursor);
    bool seen_fpu0 = false;
    for (uint32_t i = 0U; i < tlv_count; i++) {
        uint32_t tag   = ft_take_u32(cursor);
        uint32_t flags = ft_take_u32(cursor);
        uint32_t len   = ft_take_u32(cursor);
        const uint8_t *body = *cursor;
        *cursor += len;
        (void)flags;

        switch (tag) {
        case FT_TLV_TAG_MOD0:
            ft_tlv_mod0_read(card, body);
            break;
        case FT_TLV_TAG_DPB0:
            ft_tlv_dpb0_read(card, body);
            break;
        case FT_TLV_TAG_ASQ0:
            ft_tlv_asq0_read(card, body);
            break;
        case FT_TLV_TAG_P3F0:
            ft_tlv_p3f0_read(card, body);
            break;
        case FT_TLV_TAG_RAM0:
            ft_tlv_ram0_read(card, body);
            break;
        case FT_TLV_TAG_FPU0: {
            seen_fpu0 = true;
            IvoryStatus st = ft_tlv_fpu0_read(card, body);
            if (st != IVORY_OK) {
                return st;
            }
            break;
        }
        case FT_TLV_TAG_AVP0: {
            IvoryStatus st = ft_avp_load_tlv(card, body, len);
            if (st != IVORY_OK) {
                return st;
            }
            break;
        }
        default:
            break;
        }
    }
    if (!seen_fpu0) {
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            if (card->boards[b].fpu != NULL) {
                ft_fpu_destroy(card->boards[b].fpu);
                card->boards[b].fpu = NULL;
            }
        }
    }
    return IVORY_OK;
}

/* ========================================================================== *
 * 3. Shared Card Counters & Per-Board Fixed Register Serialization           *
 * ========================================================================== */

static void ft_emit_v3_card_and_boards(const FrameThrowerCard *card, uint8_t **p) {
    ft_emit_u32(p, card->dirty_seq);
    ft_emit_u32(p, card->hle_last_unimpl_op);
    ft_emit_u32(p, card->hle_last_unimpl_fp);
    ft_emit_u32(p, 0U);
    ft_emit_u64(p, card->vblank_accum_us);
    ft_emit_u64(p, card->vblank_count);
    ft_emit_u64(p, card->vram_writes);
    ft_emit_u64(p, card->hle_cmds_executed);
    ft_emit_u64(p, card->total_asq_cycles);
    ft_emit_u64(p, card->hle_unimpl_count);

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        ft_emit_u32(p, pb->vme_interrupt);
        for (uint32_t i = 0U; i < 8U; i++) {
            ft_emit_u32(p, pb->display_mem_mode[i]);
        }
        ft_emit_u32(p, pb->display_mem_config);
        ft_emit_u32(p, pb->refresh_period);
        ft_emit_u32(p, pb->refresh_count);
        ft_emit_u32(p, pb->asq_comm);
        ft_emit_u32(p, pb->main_control);
        ft_emit_u32(p, pb->framegrabber_ctrl);
        ft_emit_u32(p, pb->interboard_ctrl);
        ft_emit_u32(p, pb->ramdac_addr);
        ft_emit_u32(p, pb->pan);
        ft_emit_u32(p, pb->zoom);
        ft_emit_u32(p, pb->vdp_ctrl2);
        ft_emit_u32(p, pb->vdp_ctrl3);
        ft_emit_u32(p, pb->line_start_0);
        ft_emit_u32(p, pb->line_start_1);
        ft_emit_u32(p, pb->line_length_0);
        ft_emit_u32(p, pb->line_length_1);
        ft_emit_u32(p, pb->video_backtiming);
        ft_emit_u32(p, pb->video_config);
        ft_emit_u32(p, pb->debug_memory);
        ft_emit_u32(p, pb->fpu_control);
        ft_emit_u32(p, (uint32_t)pb->irq_level);
        ft_emit_u32(p, (uint32_t)pb->irq_vector);
        ft_emit_u32(p, pb->irq_pending ? 1U : 0U);
        ft_emit_u32(p, pb->vdp_line_count);

        for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
            ft_emit_u32(p, pb->ramdac_primary[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
            ft_emit_u32(p, pb->ramdac_alt[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
            ft_emit_u32(p, pb->ramdac_ovl[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
            ft_emit_u32(p, pb->ramdac_ctrl[i]);
        }
    }
}

static void ft_take_board_base_regs(PhotonBoard *pb, uint32_t n_b,
                                    const uint8_t **p, bool has_vdp_line_count) {
    pb->vme_interrupt = ft_take_u32(p);
    for (uint32_t i = 0U; i < 8U; i++) {
        pb->display_mem_mode[i] = ft_take_u32(p);
    }
    pb->display_mem_config = ft_take_u32(p);
    pb->refresh_period     = ft_take_u32(p);
    pb->refresh_count      = ft_take_u32(p);
    pb->asq_comm           = ft_take_u32(p);
    uint32_t mc_raw        = ft_take_u32(p);
    uint32_t ro_bits       = FT_MC_INTERBOARD_FIFO_FULL_N |
                             ((n_b > 1U) ? FT_MC_BABY_BACKPLANE : 0U);
    pb->main_control       = (mc_raw & ~FT_MC_BABY_BACKPLANE) | ro_bits;
    pb->framegrabber_ctrl  = ft_take_u32(p);
    pb->interboard_ctrl    = ft_take_u32(p);
    pb->ramdac_addr        = ft_take_u32(p) & 0x3FFU;
    {
        uint32_t rlo = pb->ramdac_addr & 0xFFU;
        uint32_t rhi = (pb->ramdac_addr >> 8) & 0x03U;
        pb->ramdac_addr_lo = rlo | (rlo << 8) | (rlo << 16) | (rlo << 24);
        pb->ramdac_addr_hi = rhi | (rhi << 8) | (rhi << 16) | (rhi << 24);
    }
    pb->pan                = ft_take_u32(p) & 0x1FU;
    pb->zoom               = ft_take_u32(p) & 0xFFU;
    pb->vdp_ctrl2          = ft_take_u32(p) & 0xFFU;
    pb->vdp_ctrl3          = ft_take_u32(p) & 0xFFU;
    pb->line_start_0       = ft_take_u32(p) & 0xFFU;
    pb->line_start_1       = ft_take_u32(p) & 0xFFU;
    pb->line_length_0      = ft_take_u32(p) & 0xFFU;
    pb->line_length_1      = ft_take_u32(p) & 0xFFU;
    pb->video_backtiming   = ft_take_u32(p);
    pb->video_config       = ft_take_u32(p);
    pb->debug_memory       = ft_take_u32(p);
    pb->fpu_control        = ft_take_u32(p);
    uint32_t lvl           = ft_take_u32(p);
    uint32_t vec           = ft_take_u32(p);
    pb->irq_level          = (lvl <= 7U) ? (uint8_t)lvl : 0U;
    pb->irq_vector         = (vec != (uint32_t)VME_RESERVED_SLAVE_VECTOR)
                                 ? (uint8_t)(vec & 0xFFU)
                                 : VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
    pb->irq_pending        = (ft_take_u32(p) != 0U);
    pb->vdp_line_count     = has_vdp_line_count ? ft_take_u32(p) : 0U;

    for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
        pb->ramdac_primary[i] = ft_take_u32(p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        pb->ramdac_alt[i] = ft_take_u32(p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        pb->ramdac_ovl[i] = ft_take_u32(p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
        pb->ramdac_ctrl[i] = ft_take_u32(p);
    }
}

static void ft_take_v3_card_and_boards(FrameThrowerCard *card, const uint8_t **p) {
    card->dirty_seq          = ft_take_u32(p) + 1U;
    card->hle_last_unimpl_op = ft_take_u32(p);
    card->hle_last_unimpl_fp = ft_take_u32(p);
    (void)ft_take_u32(p);
    card->vblank_accum_us    = ft_take_u64(p);
    card->vblank_count       = ft_take_u64(p);
    card->vram_writes        = ft_take_u64(p);
    card->hle_cmds_executed  = ft_take_u64(p);
    card->total_asq_cycles   = ft_take_u64(p);
    card->hle_unimpl_count   = ft_take_u64(p);

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        ft_take_board_base_regs(&card->boards[b], card->num_photons, p, true);
    }
}

/* ========================================================================== *
 * 4. VFT0 v3 Serialization, Pass-1 Validation & v2/v3 Deserialization        *
 * ========================================================================== */

size_t vme_framethrower_serialize(const MerlinBoard *board, uint8_t *dst, size_t dst_cap) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return 0U;
    }

    uint32_t n_b = card->num_photons;
    uint32_t vram_n[FT_NUM_PHOTONS];
    uint32_t spad_n[FT_NUM_PHOTONS];
    uint32_t u0_n[FT_NUM_PHOTONS];
    uint32_t u1_n[FT_NUM_PHOTONS];
    uint32_t total_chunks = 0U;

    for (uint32_t b = 0U; b < n_b; b++) {
        vram_n[b] = ft_count_nonzero_byte_chunks(card->boards[b].vram,        FT_SNAP_VRAM_CHUNKS_PER_BD);
        spad_n[b] = ft_count_nonzero_word_chunks(card->boards[b].scratchpad,  FT_SNAP_SPAD_CHUNKS);
        u0_n[b]   = ft_count_nonzero_word_chunks(card->boards[b].ucode_bank0, FT_SNAP_UCODE_CHUNKS);
        u1_n[b]   = ft_count_nonzero_word_chunks(card->boards[b].ucode_bank1, FT_SNAP_UCODE_CHUNKS);
        total_chunks += vram_n[b] + spad_n[b] + u0_n[b] + u1_n[b];
    }

    size_t chunk_stride = 4U + (size_t)FT_SNAP_CHUNK_BYTES;
    size_t tlv_bytes    = ft_tlv_section_size(card, NULL, NULL);
    size_t total = 24U +
                   ft_v3_card_counters_bytes() +
                   (size_t)n_b * FT_V3_BOARD_FIXED_BYTES +
                   (size_t)n_b * 4U * 4U + /* 4 sparse section counts per board */
                   (size_t)total_chunks * chunk_stride +
                   tlv_bytes;

    if (dst == NULL) {
        return total;
    }
    if (dst_cap < total) {
        return 0U;
    }

    uint8_t *p = dst;
    uint32_t flags = (card->ccu_primary ? 1U : 0U) |
                     (card->vsync_wait_pending ? 2U : 0U) |
                     (card->prev_vertical ? 8U : 0U) |
                     ((n_b == 1U) ? FT_SNAP_FLAG_SINGLE_BOARD : 0U);

    /* 6 header u32s */
    ft_emit_u32(&p, VME_FRAMETHROWER_SNAP_MAGIC);
    ft_emit_u32(&p, FT_SNAP_VERSION_V3);
    ft_emit_u32(&p, flags);
    ft_emit_u32(&p, card->base_addr);
    ft_emit_u32(&p, card->width);
    ft_emit_u32(&p, card->height);

    /* Card counters + per-board registers & RAMDACs */
    ft_emit_v3_card_and_boards(card, &p);

    /* Per-board sparse bulk sections (VRAM in chunky VFT0 v3 wire format, SPAD, Bank 0, Bank 1) */
    for (uint32_t b = 0U; b < n_b; b++) {
        ft_emit_vram_chunks(&p, &card->boards[b], vram_n[b]);
        ft_emit_word_chunks(&p, card->boards[b].scratchpad,  FT_SNAP_SPAD_CHUNKS,        spad_n[b]);
        ft_emit_word_chunks(&p, card->boards[b].ucode_bank0, FT_SNAP_UCODE_CHUNKS,       u0_n[b]);
        ft_emit_word_chunks(&p, card->boards[b].ucode_bank1, FT_SNAP_UCODE_CHUNKS,       u1_n[b]);
    }

    /* Trailing TLV sub-chunks (MOD0, DPB0, ASQ0, P3F0, optional critical FPU0) */
    if (!ft_tlv_section_write(card, &p)) {
        return 0U;
    }

    if ((size_t)(p - dst) != total) {
        return 0U;
    }
    return total;
}

IvoryStatus vme_framethrower_validate(const MerlinBoard *board,
                                      const uint8_t *src, size_t src_len,
                                      char *err_buf, size_t err_cap) {
    if (err_buf != NULL && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (src == NULL || src_len < 24U) {
        ft_set_err(err_buf, err_cap, "VFT0 payload too short (%zuB)", src_len);
        return IVORY_ERR_INVALID_ARG;
    }

    const uint8_t *end = src + src_len;
    const uint8_t *v   = src;
    uint32_t magic     = ft_take_u32(&v);
    uint32_t version   = ft_take_u32(&v);
    uint32_t flags     = ft_take_u32(&v);
    uint32_t base_addr = ft_take_u32(&v);
    uint32_t width     = ft_take_u32(&v);
    uint32_t height    = ft_take_u32(&v);

    if (magic != VME_FRAMETHROWER_SNAP_MAGIC) {
        ft_set_err(err_buf, err_cap, "VFT0 bad magic 0x%08X", magic);
        return IVORY_ERR_INVALID_ARG;
    }
    if (version != FT_SNAP_VERSION_V2 && version != FT_SNAP_VERSION_V3) {
        ft_set_err(err_buf, err_cap, "VFT0 unsupported version %u (expected 2 or 3)", version);
        return IVORY_ERR_INVALID_ARG;
    }
    if ((base_addr & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
        ft_set_err(err_buf, err_cap, "VFT0 unaligned base_addr 0x%08X", base_addr);
        return IVORY_ERR_INVALID_ARG;
    }
    if (width == 0U || width > FT_MAX_WIDTH || height == 0U || height > FT_MAX_HEIGHT) {
        ft_set_err(err_buf, err_cap, "VFT0 invalid dimensions %ux%u", width, height);
        return IVORY_ERR_INVALID_ARG;
    }

    const FrameThrowerCard *live = ft_find_card_const(board);
    if (live != NULL && live->base_addr != base_addr) {
        ft_set_err(err_buf, err_cap, "VFT0 base_addr mismatch (snap 0x%08X vs live 0x%08X)",
                   base_addr, live->base_addr);
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t n_b = ((flags & FT_SNAP_FLAG_SINGLE_BOARD) != 0U) ? 1U : FT_NUM_PHOTONS;

    if (version == FT_SNAP_VERSION_V2) {
        uint32_t vram_chunks = n_b * FT_SNAP_VRAM_CHUNKS_PER_BD;
        if (src_len < ft_v2_min_bytes(n_b)) {
            ft_set_err(err_buf, err_cap, "VFT0 v2 truncated (%zuB < %zuB)",
                       src_len, ft_v2_min_bytes(n_b));
            return IVORY_ERR_INVALID_ARG;
        }
        /* Check whether any board has live ASQ running without ASQ0 state */
        bool any_asq_running = false;
        const uint8_t *bd_base = src + ((size_t)FT_V2_HEADER_U32_COUNT +
                                        (size_t)FT_V2_SHARED_DP_U32_COUNT) * 4U +
                                       (size_t)FT_V2_SHARED_U64_COUNT * 8U;
        for (uint32_t b = 0U; b < n_b; b++) {
            /* main_control is u32 index 13 within each v2 board block */
            uint32_t mc = ft_le32_read(bd_base + (size_t)b * FT_V2_BOARD_FIXED_BYTES + 13U * 4U);
            if (((mc & FT_MC_RUN) != 0U) && ((mc & FT_MC_ASQ_RESET_N) != 0U)) {
                any_asq_running = true;
            }
        }
        if (any_asq_running && live != NULL && live->cfg.mode == FT_MODE_LLE) {
            ft_set_err(err_buf, err_cap,
                       "VFT0 v2 snapshot has running ASQ without ASQ0 state; "
                       "cannot load under forced --framethrower-mode lle (use auto or hle)");
            return IVORY_ERR_BAD_FORMAT;
        }

        const uint8_t *sec_v = src + ft_v2_pre_sections_bytes(n_b);
        for (uint32_t b = 0U; b < n_b; b++) {
            if (!ft_validate_sparse_section(&sec_v, end, FT_SNAP_SPAD_CHUNKS) ||
                !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS) ||
                !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS)) {
                ft_set_err(err_buf, err_cap, "VFT0 v2 corrupt bulk section on board %u", b);
                return IVORY_ERR_INVALID_ARG;
            }
        }
        if (!ft_validate_sparse_section(&sec_v, end, vram_chunks)) {
            ft_set_err(err_buf, err_cap, "VFT0 v2 corrupt VRAM section");
            return IVORY_ERR_INVALID_ARG;
        }
        if (sec_v != end) {
            ft_set_err(err_buf, err_cap, "VFT0 v2 trailing bytes (%zu)", (size_t)(end - sec_v));
            return IVORY_ERR_INVALID_ARG;
        }
        return IVORY_OK;
    }

    /* VFT0 v3 validation */
    size_t fixed_v3 = 24U + ft_v3_card_counters_bytes() + (size_t)n_b * FT_V3_BOARD_FIXED_BYTES;
    if (src_len < fixed_v3) {
        ft_set_err(err_buf, err_cap, "VFT0 v3 truncated header/regs (%zuB < %zuB)",
                   src_len, fixed_v3);
        return IVORY_ERR_INVALID_ARG;
    }

    const uint8_t *sec_v = src + fixed_v3;
    for (uint32_t b = 0U; b < n_b; b++) {
        if (!ft_validate_sparse_section(&sec_v, end, FT_SNAP_VRAM_CHUNKS_PER_BD) ||
            !ft_validate_sparse_section(&sec_v, end, FT_SNAP_SPAD_CHUNKS) ||
            !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS) ||
            !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS)) {
            ft_set_err(err_buf, err_cap, "VFT0 v3 corrupt sparse bulk section on board %u", b);
            return IVORY_ERR_INVALID_ARG;
        }
    }

    IvoryStatus tlv_st = ft_tlv_section_validate(src, &sec_v, end, n_b, version, err_buf, err_cap);
    if (tlv_st != IVORY_OK) {
        return tlv_st;
    }
    if (sec_v != end) {
        ft_set_err(err_buf, err_cap, "VFT0 v3 trailing bytes (%zu)", (size_t)(end - sec_v));
        return IVORY_ERR_BAD_FORMAT;
    }
    return IVORY_OK;
}

IvoryStatus vme_framethrower_deserialize(MerlinBoard *board,
                                         const uint8_t *src, size_t src_len) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    char err_buf[256];
    IvoryStatus vst = vme_framethrower_validate(board, src, src_len, err_buf, sizeof(err_buf));
    if (vst != IVORY_OK) {
        return vst;
    }

    const uint8_t *hdr = src;
    (void)ft_take_u32(&hdr); /* magic */
    uint32_t version   = ft_take_u32(&hdr);
    uint32_t flags     = ft_take_u32(&hdr);
    uint32_t base_addr = ft_take_u32(&hdr);
    uint32_t width     = ft_take_u32(&hdr);
    uint32_t height    = ft_take_u32(&hdr);
    uint32_t n_b       = ((flags & FT_SNAP_FLAG_SINGLE_BOARD) != 0U) ? 1U : FT_NUM_PHOTONS;

    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL) {
        FrameThrowerConfig cfg;
        vme_framethrower_config_init(&cfg);
        cfg.boards      = n_b;
        cfg.width       = width;
        cfg.height      = height;
        cfg.ccu_primary = ((flags & 1U) != 0U);
        IvoryStatus st = vme_framethrower_attach_config(board, base_addr, &cfg, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        card = ft_find_card(board);
        if (card == NULL) {
            return IVORY_ERR_IO;
        }
    } else {
        if (card->base_addr != base_addr) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (card->num_photons != n_b) {
            if (!ft_alloc_card_storage(card, n_b)) {
                return IVORY_ERR_OOM;
            }
        }
    }

    card->ccu_primary        = ((flags & 1U) != 0U);
    card->vsync_wait_pending = ((flags & 2U) != 0U);
    card->prev_vertical      = ((flags & 8U) != 0U);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        card->boards[b].vram_is_planar =
            ((flags & (UINT32_C(1) << (FT_CKPT_FLAG_PLANAR_SHIFT + b))) != 0U);
    }
    card->width              = width;
    card->height             = height;
    card->cfg.width          = width;
    card->cfg.height         = height;
    card->cfg.boards         = n_b;
    card->cfg.ccu_primary    = card->ccu_primary;

    const uint8_t *p = src + 24U;

    if (version == FT_SNAP_VERSION_V2) {
        /* Read-only VFT0 v2 -> v3 upgrade path */
        uint32_t v2_plane_mask[4], v2_alu[4], v2_fill_a[4], v2_fill_b[4];
        for (uint32_t i = 0U; i < 4U; i++) {
            v2_plane_mask[i] = ft_take_u32(&p);
            v2_alu[i]        = ft_take_u32(&p);
            v2_fill_a[i]     = ft_take_u32(&p);
            v2_fill_b[i]     = ft_take_u32(&p);
        }
        uint32_t v2_draw_inc8   = ft_take_u32(&p);
        uint32_t v2_draw_inc16  = ft_take_u32(&p);
        uint32_t v2_dp_config   = ft_take_u32(&p);
        uint32_t v2_draw_ctrl   = ft_take_u32(&p);
        uint32_t v2_draw_data8  = ft_take_u32(&p);
        uint32_t v2_draw_data16 = ft_take_u32(&p);
        uint32_t v2_src_shift   = ft_take_u32(&p);
        uint32_t v2_mask_shift  = ft_take_u32(&p);
        card->dirty_seq         = ft_take_u32(&p) + 1U;
        card->vblank_accum_us   = ft_take_u64(&p);
        card->vblank_count      = ft_take_u64(&p);
        card->vram_writes       = ft_take_u64(&p);
        card->hle_cmds_executed = ft_take_u64(&p);
        card->total_asq_cycles  = 0U;
        card->hle_unimpl_count  = 0U;
        (void)v2_dp_config;

        for (uint32_t b = 0U; b < n_b; b++) {
            PhotonBoard *pb = &card->boards[b];
            ft_take_board_base_regs(pb, n_b, &p, false);
            memset(&pb->dp, 0, sizeof(pb->dp));
            for (uint32_t i = 0U; i < 4U; i++) {
                pb->dp.plane_mask[i]  = v2_plane_mask[i];
                pb->dp.dp_alu[i]      = v2_alu[i];
                pb->dp.fill_data_a[i] = v2_fill_a[i];
                pb->dp.fill_data_b[i] = v2_fill_b[i];
            }
            for (uint32_t d = 0U; d < FT_DP_PER_BOARD; d++) {
                pb->dp.dp_config[d] = FT_DP_CFG_DPS_8 |
                                      ((b * 8U + d) & FT_DP_CFG_BITPLANE_MASK) |
                                      ((d == 0U) ? FT_DP_CFG_REG_READ_ENA : 0U);
                pb->dp.draw_data_inc[d] = (uint16_t)(v2_draw_inc16 ? (v2_draw_inc16 & 0xFFFFU)
                                                                   : (v2_draw_inc8 & 0xFFU));
                pb->dp.draw_data[d]     = (uint16_t)(v2_draw_data16 ? (v2_draw_data16 & 0xFFFFU)
                                                                     : (v2_draw_data8 & 0xFFU));
            }
            pb->dp.draw_ctrl  = v2_draw_ctrl;
            pb->dp.src_shift  = v2_src_shift;
            pb->dp.mask_shift = v2_mask_shift;

            /* Clear ASQ/FPU state cleanly on v2 upgrade */
            ft_asq_reset_board(card, b, true);
            if (pb->fpu != NULL) {
                ft_fpu_destroy(pb->fpu);
                pb->fpu = NULL;
            }
        }
        memset(&card->p3, 0, sizeof(card->p3));

        for (uint32_t b = 0U; b < n_b; b++) {
            ft_take_word_chunks(&p, card->boards[b].scratchpad,  FT_SPAD_WORDS,  UINT32_C(0xFFFFFFFF));
            ft_take_word_chunks(&p, card->boards[b].ucode_bank0, FT_UCODE_WORDS, UINT32_C(0xFFFFFFFF));
            ft_take_word_chunks(&p, card->boards[b].ucode_bank1, FT_UCODE_WORDS, UINT32_C(0x00FFFFFF));
        }

        /* De-interleave v2 VRAM into per-board contiguous 8 MiB chunky VRAM */
        for (uint32_t b = 0U; b < n_b; b++) {
            memset(card->boards[b].vram, 0, FT_BOARD_VRAM_BYTES);
            card->boards[b].vram_is_planar = false;
        }
        uint32_t vram_n = ft_take_u32(&p);
        for (uint32_t i = 0U; i < vram_n; i++) {
            uint32_t c = ft_take_u32(&p);
            if (n_b == 1U) {
                memcpy(card->boards[0].vram + (size_t)c * FT_SNAP_CHUNK_BYTES,
                       p, FT_SNAP_CHUNK_BYTES);
            } else {
                uint32_t base_pix = c * 1024U;
                for (uint32_t k = 0U; k < 1024U; k++) {
                    card->boards[0].vram[base_pix + k] = p[k * 4U + 0U];
                    card->boards[1].vram[base_pix + k] = p[k * 4U + 1U];
                    card->boards[2].vram[base_pix + k] = p[k * 4U + 2U];
                    card->boards[3].vram[base_pix + k] = p[k * 4U + 3U];
                }
            }
            p += FT_SNAP_CHUNK_BYTES;
        }

        /* Safe v2 live-ASQ handling: stay in HLE if ASQ was running without ASQ0 */
        bool any_running = ft_asq_is_running(card);
        if (any_running) {
            card->latched_mode = FT_EXEC_HLE;
            card->lle_active   = false;
            ft_rebuild_derived_state(card, false);
        } else {
            ft_rebuild_derived_state(card, true);
        }
        vme_framethrower_ckpt_mark_all_dirty(board);
        fprintf(stderr,
                "[framethrower] upgraded legacy VFT0 v2 snapshot (%u-board%s) to planar v3 state\n",
                n_b, any_running ? ", live ASQ latched HLE until next reset" : "");
        return IVORY_OK;
    }

    /* VFT0 v3 commit */
    ft_take_v3_card_and_boards(card, &p);

    for (uint32_t b = 0U; b < n_b; b++) {
        ft_take_byte_chunks(&p, card->boards[b].vram,        FT_BOARD_VRAM_BYTES);
        card->boards[b].vram_is_planar = false;
        ft_take_word_chunks(&p, card->boards[b].scratchpad,  FT_SPAD_WORDS,  UINT32_C(0xFFFFFFFF));
        ft_take_word_chunks(&p, card->boards[b].ucode_bank0, FT_UCODE_WORDS, UINT32_C(0xFFFFFFFF));
        ft_take_word_chunks(&p, card->boards[b].ucode_bank1, FT_UCODE_WORDS, UINT32_C(0x00FFFFFF));
    }

    IvoryStatus tlv_st = ft_tlv_section_read(card, &p);
    if (tlv_st != IVORY_OK) {
        return tlv_st;
    }

    ft_rebuild_derived_state(card, false);
    vme_framethrower_ckpt_mark_all_dirty(board);
    return IVORY_OK;
}

/* ========================================================================== *
 * 5. Cross-DLL Caller-Buffer COW Checkpoint Bridge                           *
 * ========================================================================== */

size_t vme_framethrower_ckpt_ctrl_size(const MerlinBoard *board) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return 0U;
    }
    return 28U + /* magic, ver, num_photons, flags, base_addr, width, height */
           ft_v3_card_counters_bytes() +
           (size_t)card->num_photons * FT_V3_BOARD_FIXED_BYTES +
           ft_tlv_section_size(card, NULL, NULL);
}

size_t vme_framethrower_ckpt_save_ctrl(const MerlinBoard *board,
                                       uint8_t *dst, size_t dst_cap) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return 0U;
    }
    size_t need = vme_framethrower_ckpt_ctrl_size(board);
    if (dst == NULL) {
        return need;
    }
    if (dst_cap < need) {
        return 0U;
    }

    uint8_t *p = dst;
    uint32_t flags = (card->ccu_primary ? 1U : 0U) |
                     (card->vsync_wait_pending ? 2U : 0U) |
                     (card->prev_vertical ? 8U : 0U) |
                     ((card->num_photons == 1U) ? FT_SNAP_FLAG_SINGLE_BOARD : 0U);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (card->boards[b].vram_is_planar) {
            flags |= (UINT32_C(1) << (FT_CKPT_FLAG_PLANAR_SHIFT + b));
        }
    }

    ft_emit_u32(&p, FT_CKPT_CTRL_MAGIC);
    ft_emit_u32(&p, FT_CKPT_CTRL_VERSION);
    ft_emit_u32(&p, card->num_photons);
    ft_emit_u32(&p, flags);
    ft_emit_u32(&p, card->base_addr);
    ft_emit_u32(&p, card->width);
    ft_emit_u32(&p, card->height);

    ft_emit_v3_card_and_boards(card, &p);
    if (!ft_tlv_section_write(card, &p)) {
        return 0U;
    }
    if ((size_t)(p - dst) != need) {
        return 0U;
    }
    return need;
}

IvoryStatus vme_framethrower_ckpt_validate_ctrl(const MerlinBoard *board,
                                                const uint8_t *src, size_t src_len,
                                                char *err_buf, size_t err_cap) {
    if (err_buf != NULL && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        ft_set_err(err_buf, err_cap, "no FrameThrower attached for checkpoint restore");
        return IVORY_ERR_INVALID_ARG;
    }
    if (src == NULL || src_len < 28U) {
        ft_set_err(err_buf, err_cap, "FrameThrower checkpoint ctrl blob truncated (%zuB)", src_len);
        return IVORY_ERR_BAD_FORMAT;
    }

    const uint8_t *end = src + src_len;
    const uint8_t *p   = src;
    uint32_t magic     = ft_take_u32(&p);
    uint32_t ver       = ft_take_u32(&p);
    uint32_t n_b       = ft_take_u32(&p);
    uint32_t flags     = ft_take_u32(&p);
    uint32_t base_addr = ft_take_u32(&p);
    uint32_t width     = ft_take_u32(&p);
    uint32_t height    = ft_take_u32(&p);
    (void)flags;

    if (magic != FT_CKPT_CTRL_MAGIC || ver != FT_CKPT_CTRL_VERSION) {
        ft_set_err(err_buf, err_cap, "FTCK bad magic/version (0x%08X v%u)", magic, ver);
        return IVORY_ERR_BAD_FORMAT;
    }
    if (n_b != card->num_photons || base_addr != card->base_addr) {
        ft_set_err(err_buf, err_cap,
                   "FrameThrower topology mismatch (ckpt %uB@0x%08X vs live %uB@0x%08X)",
                   n_b, base_addr, card->num_photons, card->base_addr);
        return IVORY_ERR_INVALID_ARG;
    }
    if (width == 0U || width > FT_MAX_WIDTH || height == 0U || height > FT_MAX_HEIGHT) {
        ft_set_err(err_buf, err_cap, "FTCK invalid dimensions %ux%u", width, height);
        return IVORY_ERR_BAD_FORMAT;
    }

    size_t fixed_sz = 28U + ft_v3_card_counters_bytes() + (size_t)n_b * FT_V3_BOARD_FIXED_BYTES;
    if (src_len < fixed_sz) {
        ft_set_err(err_buf, err_cap, "FTCK truncated registers (%zuB < %zuB)", src_len, fixed_sz);
        return IVORY_ERR_BAD_FORMAT;
    }

    const uint8_t *tlv_p = src + fixed_sz;
    IvoryStatus tst = ft_tlv_section_validate(src, &tlv_p, end, n_b, ver, err_buf, err_cap);
    if (tst != IVORY_OK) {
        return tst;
    }
    if (tlv_p != end) {
        ft_set_err(err_buf, err_cap, "FTCK trailing bytes (%zu)", (size_t)(end - tlv_p));
        return IVORY_ERR_BAD_FORMAT;
    }
    return IVORY_OK;
}

IvoryStatus vme_framethrower_ckpt_restore_ctrl(MerlinBoard *board,
                                               const uint8_t *src, size_t src_len) {
    char err_buf[128];
    IvoryStatus vst = vme_framethrower_ckpt_validate_ctrl(board, src, src_len,
                                                          err_buf, sizeof(err_buf));
    if (vst != IVORY_OK) {
        return vst;
    }

    FrameThrowerCard *card = ft_find_card(board);
    const uint8_t *p = src + 12U; /* skip magic, ver, num_photons */
    uint32_t flags = ft_take_u32(&p);
    (void)ft_take_u32(&p); /* base_addr */
    card->width              = ft_take_u32(&p);
    card->height             = ft_take_u32(&p);
    card->ccu_primary        = ((flags & 1U) != 0U);
    card->cfg.width          = card->width;
    card->cfg.height         = card->height;
    card->cfg.ccu_primary    = card->ccu_primary;
    card->vsync_wait_pending = ((flags & 2U) != 0U);
    card->prev_vertical      = ((flags & 8U) != 0U);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        card->boards[b].vram_is_planar =
            ((flags & (UINT32_C(1) << (FT_CKPT_FLAG_PLANAR_SHIFT + b))) != 0U);
    }

    ft_take_v3_card_and_boards(card, &p);
    return ft_tlv_section_read(card, &p);
}

uint32_t vme_framethrower_ckpt_page_count(const MerlinBoard *board) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL) {
        return 0U;
    }
    return card->num_photons * FT_LOGICAL_PAGES_PER_BOARD;
}

bool vme_framethrower_ckpt_take_dirty_mask(MerlinBoard *board,
                                           uint64_t *bitmap_out,
                                           size_t bitmap_words) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL || bitmap_out == NULL) {
        return false;
    }
    uint32_t total_pages = card->num_photons * FT_LOGICAL_PAGES_PER_BOARD;
    size_t needed_words = ((size_t)total_pages + 63U) >> 6;
    if (bitmap_words < needed_words) {
        return false;
    }

    memset(bitmap_out, 0, needed_words * sizeof(uint64_t));
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        uint32_t base_page = b * FT_LOGICAL_PAGES_PER_BOARD;
        for (uint32_t w = 0U; w < FT_BULK_DIRTY_WORDS; w++) {
            uint64_t word = pb->bulk_dirty[w];
            if (word == 0U) {
                continue;
            }
            pb->bulk_dirty[w] = 0U;
            while (word != 0U) {
                uint32_t bit = ft_ctz64(word);
                word &= (word - UINT64_C(1));
                uint32_t lp = (w << 6) + bit;
                if (lp >= FT_LOGICAL_PAGES_PER_BOARD) {
                    break;
                }
                uint32_t flat = base_page + lp;
                bitmap_out[flat >> 6] |= (UINT64_C(1) << (flat & 63U));
            }
        }
    }
    return true;
}

bool vme_framethrower_ckpt_read_page(const MerlinBoard *board,
                                     uint32_t page_idx,
                                     uint8_t out_4k[4096]) {
    const FrameThrowerCard *card = ft_find_card_const(board);
    if (card == NULL || out_4k == NULL) {
        return false;
    }
    uint32_t total_pages = card->num_photons * FT_LOGICAL_PAGES_PER_BOARD;
    if (page_idx >= total_pages) {
        return false;
    }

    uint32_t b  = page_idx / FT_LOGICAL_PAGES_PER_BOARD;
    uint32_t lp = page_idx % FT_LOGICAL_PAGES_PER_BOARD;
    const PhotonBoard *pb = &card->boards[b];

    if (lp < FT_PAGE_OFF_SPAD) {
        memcpy(out_4k, pb->vram + (size_t)(lp - FT_PAGE_OFF_VRAM) * FT_PAGE_BYTES, FT_PAGE_BYTES);
        return true;
    }
    if (lp < FT_PAGE_OFF_UCODE0) {
        const uint32_t *src = pb->scratchpad + (size_t)(lp - FT_PAGE_OFF_SPAD) * FT_PAGE_WORDS;
        for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
            ft_le32_write(out_4k + (size_t)k * 4U, src[k]);
        }
        return true;
    }
    if (lp < FT_PAGE_OFF_UCODE1) {
        const uint32_t *src = pb->ucode_bank0 + (size_t)(lp - FT_PAGE_OFF_UCODE0) * FT_PAGE_WORDS;
        for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
            ft_le32_write(out_4k + (size_t)k * 4U, src[k]);
        }
        return true;
    }
    const uint32_t *src = pb->ucode_bank1 + (size_t)(lp - FT_PAGE_OFF_UCODE1) * FT_PAGE_WORDS;
    for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
        ft_le32_write(out_4k + (size_t)k * 4U, src[k] & UINT32_C(0x00FFFFFF));
    }
    return true;
}

bool vme_framethrower_ckpt_write_page(MerlinBoard *board,
                                      uint32_t page_idx,
                                      const uint8_t in_4k[4096]) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL || in_4k == NULL) {
        return false;
    }
    uint32_t total_pages = card->num_photons * FT_LOGICAL_PAGES_PER_BOARD;
    if (page_idx >= total_pages) {
        return false;
    }

    uint32_t b  = page_idx / FT_LOGICAL_PAGES_PER_BOARD;
    uint32_t lp = page_idx % FT_LOGICAL_PAGES_PER_BOARD;
    PhotonBoard *pb = &card->boards[b];

    if (lp < FT_PAGE_OFF_SPAD) {
        memcpy(pb->vram + (size_t)(lp - FT_PAGE_OFF_VRAM) * FT_PAGE_BYTES, in_4k, FT_PAGE_BYTES);
        return true;
    }
    if (lp < FT_PAGE_OFF_UCODE0) {
        uint32_t *dst = pb->scratchpad + (size_t)(lp - FT_PAGE_OFF_SPAD) * FT_PAGE_WORDS;
        for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
            dst[k] = ft_le32_read(in_4k + (size_t)k * 4U);
        }
        return true;
    }
    if (lp < FT_PAGE_OFF_UCODE1) {
        uint32_t base_w = (lp - FT_PAGE_OFF_UCODE0) * FT_PAGE_WORDS;
        uint32_t *dst = pb->ucode_bank0 + base_w;
        for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
            dst[k] = ft_le32_read(in_4k + (size_t)k * 4U);
        }
        for (uint32_t dw = 0U; dw < (FT_PAGE_WORDS / 64U); dw++) {
            pb->uop_dirty[(base_w >> 6) + dw] = UINT64_C(0xFFFFFFFFFFFFFFFF);
        }
        pb->uop_any_dirty    = true;
        pb->ucode_hash_dirty = true;
        return true;
    }
    uint32_t base_w = (lp - FT_PAGE_OFF_UCODE1) * FT_PAGE_WORDS;
    uint32_t *dst = pb->ucode_bank1 + base_w;
    for (uint32_t k = 0U; k < FT_PAGE_WORDS; k++) {
        dst[k] = ft_le32_read(in_4k + (size_t)k * 4U) & UINT32_C(0x00FFFFFF);
    }
    for (uint32_t dw = 0U; dw < (FT_PAGE_WORDS / 64U); dw++) {
        pb->uop_dirty[(base_w >> 6) + dw] = UINT64_C(0xFFFFFFFFFFFFFFFF);
    }
    pb->uop_any_dirty    = true;
    pb->ucode_hash_dirty = true;
    return true;
}

void vme_framethrower_ckpt_mark_all_dirty(MerlinBoard *board) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL) {
        return;
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        ft_board_mark_all_bulk_dirty(&card->boards[b]);
    }
}

void vme_framethrower_ckpt_post_restore(MerlinBoard *board) {
    FrameThrowerCard *card = ft_find_card(board);
    if (card == NULL) {
        return;
    }
    card->has_avx2   = ft_dp_detect_avx2();
    card->lle_active = (card->latched_mode == FT_EXEC_LLE);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        pb->has_avx2 = card->has_avx2;
        ft_dp_invalidate_all_ctx(pb);
        if (pb->ucode_hash_dirty && card->cfg.mode == FT_MODE_AUTO) {
            pb->main_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_MAIN_START, FT_UCODE_MAIN_END);
            pb->sync_hash = ft_fnv1a_ucode_region(pb, FT_UCODE_SYNC_START, FT_UCODE_SYNC_END);
            pb->ucode_hash_dirty = false;
        }
        if (card->lle_active) {
            if (ft_asq_ensure_uop_cache(pb)) {
                ft_asq_decode_dirty_uops(pb);
            }
        }
    }
    (void)ft_p3_update_handshakes(card);
    ft_p3_recompute_masks(card);
    card->dirty_seq++;
    ft_notify_irq_change(card);
}
