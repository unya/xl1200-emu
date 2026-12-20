/*
 * SPDX-License-Identifier: MIT
 *
 * ft_vme_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_FT_VME_INTERNAL_H
#define IVORY_FT_VME_INTERNAL_H

#include "ft_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>



#define FT_UCODE_HASH_ZERO_MAIN UINT64_C(0xFD34D715663FA325)
#define FT_UCODE_HASH_ZERO_SYNC UINT64_C(0xB9D103FD6854A325)

/* Cross-TU internal helpers */
uint32_t ft_active_bpp(const FrameThrowerCard *card);
void ft_active_display_dims(const FrameThrowerCard *card, uint32_t *out_w, uint32_t *out_h);
bool ft_board_dev_read_word(FrameThrowerCard *card, uint32_t slot, uint32_t dev_w, uint32_t *out, bool from_asq, bool is_peek);
bool ft_board_dev_write_word(FrameThrowerCard *card, uint32_t slot, uint32_t dev_w, uint32_t val, bool from_asq, bool allow_doorbell);
bool ft_card_is_interlaced(const FrameThrowerCard *card);
bool ft_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out);
void ft_hle_drain_main_queue_chunky(FrameThrowerCard *card);
bool ft_is_stock_sync(uint64_t h);
const char *ft_lookup_stock_main(uint64_t h);
bool ft_mode0_dp_read(const FrameThrowerCard *card, uint32_t seg_w, uint32_t *out);
bool ft_mode0_dp_write(FrameThrowerCard *card, uint32_t seg_w, uint32_t val);
bool ft_render_rgba(const void *ctx, uint32_t head_idx, uint32_t *rgba_out, uint32_t max_pixels);
uint32_t ft_spad_get(const FrameThrowerCard *card, uint32_t idx);
uint32_t ft_step_lle_and_fpu(FrameThrowerCard *card, uint32_t budget);
uint32_t ft_vram_mode_read(const FrameThrowerCard *card, uint32_t mode_reg, uint32_t seg_w);
void ft_vram_mode_write(FrameThrowerCard *card, uint32_t mode_reg, uint32_t seg_w, uint32_t val);
uint32_t ft_vram_read_pix32(const FrameThrowerCard *card, uint32_t pix_idx);

#endif /* IVORY_FT_VME_INTERNAL_H */
