/*
 * SPDX-License-Identifier: MIT AND OFL-1.1
 *
 * ui_font_atlas.h — Pre-Rasterized Antialiased UI Font Atlases (Normal 15px & Large 18px)
 *
 * Embedded 8-bit alpha glyph atlases + supersampled UI icons for ui_workbench.c,
 * providing crisp proportional typography on Linux and Windows with zero runtime
 * font file or FreeType/SDL_ttf dependencies.
 *
 * Glyph bitmaps pre-rasterized from Inter (https://rsms.me/inter/),
 * Copyright 2020 The Inter Project Authors, licensed under SIL Open Font License 1.1.
 */

#ifndef IVORY_UI_FONT_ATLAS_H
#define IVORY_UI_FONT_ATLAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct UiFontGlyph {
    uint16_t x;
    uint16_t y;
    uint8_t  w;
    uint8_t  h;
    int8_t   xoff;
    int8_t   yoff;
    uint8_t  advance;
} UiFontGlyph;

typedef struct UiFontIcon {
    uint16_t x;
    uint16_t y;
    uint8_t  w;
    uint8_t  h;
} UiFontIcon;

typedef struct UiFontAtlas {
    int                atlas_w;
    int                atlas_h;
    int                line_height;
    int                ascent;
    int                pixel_scale; /* 1 for 1x, 2 for 2x HiDPI */
    const UiFontGlyph *glyphs; /* 95 entries: ASCII 0x20..0x7E */
    UiFontIcon         icons[4]; /* MU_ICON_CLOSE..MU_ICON_EXPANDED */
    const uint8_t     *rle;    /* PackBits RLE-encoded 8-bit coverage */
    size_t             rle_len;
} UiFontAtlas;

bool ui_font_atlas_decode_alpha(const UiFontAtlas *at, uint8_t *out, size_t out_len);


extern const UiFontAtlas k_ui_font_normal_atlas;
extern const UiFontAtlas k_ui_font_large_atlas;
extern const UiFontAtlas k_ui_font_normal_2x_atlas;
extern const UiFontAtlas k_ui_font_large_2x_atlas;

#endif /* IVORY_UI_FONT_ATLAS_H */
