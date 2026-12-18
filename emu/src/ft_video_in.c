/*
 * SPDX-License-Identifier: MIT
 *
 * ft_video_in.c — Host Video Input Loader (PPM P6 & YUV4MPEG2 .y4m)
 *                 for Symbolics FrameThrower AVP DVC Framegrabbing
 */

#include "ivory_video_in.h"
#include "ivory_framethrower.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum FtVideoInKind {
    FT_VIN_PPM = 0,
    FT_VIN_Y4M = 1
} FtVideoInKind;

struct FtVideoInput {
    FtVideoInKind kind;
    FILE         *fp;
    long          first_frame_off;
    uint32_t      width;
    uint32_t      height;
    uint32_t      chroma_mode; /* 0 = 4:2:0, 1 = 4:2:2, 2 = 4:4:4 */
    uint64_t      frame_period_us;
    uint64_t      accum_us;
    uint32_t      frame_seq;
    bool          delivered_once;
    uint8_t      *raw_buf;
    size_t        raw_cap;
    uint32_t     *rgba;
};

static bool ft_str_ieq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

bool ft_parse_avp_mask(const char *spec, uint8_t *out_mask) {
    if (out_mask == NULL) {
        return false;
    }
    if (spec == NULL || spec[0] == '\0' || ft_str_ieq(spec, "none") || ft_str_ieq(spec, "off")) {
        *out_mask = FT_AVP_MASK_NONE;
        return true;
    }
    if (ft_str_ieq(spec, "all")) {
        *out_mask = FT_AVP_MASK_ALL;
        return true;
    }
    uint8_t mask = 0U;
    const char *p = spec;
    while (*p != '\0') {
        while (*p == ',' || *p == ' ' || *p == '+') p++;
        if (*p == '\0') break;
        const char *start = p;
        while (*p != '\0' && *p != ',' && *p != ' ' && *p != '+') p++;
        size_t len = (size_t)(p - start);
        char tok[32];
        if (len >= sizeof(tok)) {
            return false;
        }
        memcpy(tok, start, len);
        tok[len] = '\0';
        if (ft_str_ieq(tok, "ntsc") || ft_str_ieq(tok, "pal") || ft_str_ieq(tok, "ntsc/pal")) {
            mask |= FT_AVP_MASK_NTSC;
        } else if (ft_str_ieq(tok, "601") || ft_str_ieq(tok, "ccir601")) {
            mask |= FT_AVP_MASK_601;
        } else if (ft_str_ieq(tok, "universal") || ft_str_ieq(tok, "univ") || ft_str_ieq(tok, "hdtv")) {
            mask |= FT_AVP_MASK_UNIVERSAL;
        } else if (ft_str_ieq(tok, "none")) {
            mask = FT_AVP_MASK_NONE;
        } else if (ft_str_ieq(tok, "all")) {
            mask = FT_AVP_MASK_ALL;
        } else {
            return false;
        }
    }
    *out_mask = mask;
    return true;
}

const char *ft_avp_mask_name(uint8_t mask) {
    switch (mask & FT_AVP_MASK_ALL) {
    case FT_AVP_MASK_NONE:                              return "none";
    case FT_AVP_MASK_NTSC:                              return "ntsc";
    case FT_AVP_MASK_601:                               return "601";
    case FT_AVP_MASK_UNIVERSAL:                         return "universal";
    case (FT_AVP_MASK_NTSC | FT_AVP_MASK_601):          return "ntsc,601";
    case (FT_AVP_MASK_NTSC | FT_AVP_MASK_UNIVERSAL):    return "ntsc,universal";
    case (FT_AVP_MASK_601  | FT_AVP_MASK_UNIVERSAL):    return "601,universal";
    case FT_AVP_MASK_ALL:                               return "all";
    default:                                            return "none";
    }
}

static bool ppm_read_token(FILE *fp, char *buf, size_t cap) {
    int c;
    for (;;) {
        c = fgetc(fp);
        if (c == EOF) return false;
        if (c == '#') {
            while ((c = fgetc(fp)) != EOF && c != '\n') {}
            continue;
        }
        if (!isspace(c)) break;
    }
    size_t n = 0U;
    while (c != EOF && !isspace(c)) {
        if (n + 1U < cap) {
            buf[n++] = (char)c;
        }
        c = fgetc(fp);
    }
    buf[n] = '\0';
    return (n > 0U);
}

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint8_t)v;
}

static bool y4m_read_next_frame(FtVideoInput *vin) {
    char line[256];
    for (int attempt = 0; attempt < 2; attempt++) {
        if (fgets(line, (int)sizeof(line), vin->fp) == NULL) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        if (strncmp(line, "FRAME", 5) != 0) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        size_t y_bytes  = (size_t)vin->width * (size_t)vin->height;
        size_t uv_w     = (vin->chroma_mode == 2U) ? vin->width : ((vin->width + 1U) / 2U);
        size_t uv_h     = (vin->chroma_mode >= 1U) ? vin->height : ((vin->height + 1U) / 2U);
        size_t uv_bytes = uv_w * uv_h;
        size_t need     = y_bytes + 2U * uv_bytes;
        if (fread(vin->raw_buf, 1U, need, vin->fp) != need) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        const uint8_t *yp = vin->raw_buf;
        const uint8_t *up = yp + y_bytes;
        const uint8_t *vp = up + uv_bytes;
        for (uint32_t y = 0U; y < vin->height; y++) {
            uint32_t cy = (vin->chroma_mode >= 1U) ? y : (y >> 1);
            for (uint32_t x = 0U; x < vin->width; x++) {
                uint32_t cx = (vin->chroma_mode == 2U) ? x : (x >> 1);
                int Y = (int)yp[(size_t)y * vin->width + x] - 16;
                int U = (int)up[(size_t)cy * uv_w + cx] - 128;
                int V = (int)vp[(size_t)cy * uv_w + cx] - 128;
                int C = (Y < 0) ? 0 : (298 * Y);
                uint8_t r = clamp_u8((C + 409 * V + 128) >> 8);
                uint8_t g = clamp_u8((C - 100 * U - 208 * V + 128) >> 8);
                uint8_t b = clamp_u8((C + 516 * U + 128) >> 8);
                vin->rgba[(size_t)y * vin->width + x] =
                    (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | UINT32_C(0xFF000000);
            }
        }
        vin->frame_seq++;
        return true;
    }
    return false;
}

FtVideoInput *ft_video_in_open(const char *path, char *err_buf, size_t err_cap) {
    if (path == NULL || path[0] == '\0' ||
        ft_str_ieq(path, "bars") || ft_str_ieq(path, "gradient")) {
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "cannot open video input '%s'", path);
        }
        return NULL;
    }

    char magic[16];
    memset(magic, 0, sizeof(magic));
    size_t nr = fread(magic, 1U, 10U, fp);
    rewind(fp);

    if (nr >= 9U && memcmp(magic, "YUV4MPEG2", 9U) == 0) {
        char hdr[512];
        if (fgets(hdr, (int)sizeof(hdr), fp) == NULL) {
            fclose(fp);
            if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "truncated Y4M header");
            return NULL;
        }
        uint32_t w = 0U, h = 0U, fps_num = 30U, fps_den = 1U, cmode = 0U;
        char *tok = strtok(hdr, " \t\r\n");
        while ((tok = strtok(NULL, " \t\r\n")) != NULL) {
            if (tok[0] == 'W') {
                w = (uint32_t)strtoul(tok + 1, NULL, 10);
            } else if (tok[0] == 'H') {
                h = (uint32_t)strtoul(tok + 1, NULL, 10);
            } else if (tok[0] == 'F') {
                unsigned long n = 0UL, d = 1UL;
                if (sscanf(tok + 1, "%lu:%lu", &n, &d) == 2 && n > 0UL && d > 0UL) {
                    fps_num = (uint32_t)n;
                    fps_den = (uint32_t)d;
                }
            } else if (tok[0] == 'C' && strncmp(tok + 1, "444", 3) == 0) {
                cmode = 2U;
            } else if (tok[0] == 'C' && strncmp(tok + 1, "422", 3) == 0) {
                cmode = 1U;
            }
        }
        if (w == 0U || h == 0U || w > 4096U || h > 4096U) {
            fclose(fp);
            if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "invalid Y4M dimensions %ux%u", w, h);
            return NULL;
        }
        FtVideoInput *vin = (FtVideoInput *)calloc(1U, sizeof(FtVideoInput));
        if (vin == NULL) {
            fclose(fp);
            return NULL;
        }
        vin->kind            = FT_VIN_Y4M;
        vin->fp              = fp;
        vin->first_frame_off = ftell(fp);
        vin->width           = w;
        vin->height          = h;
        vin->chroma_mode     = cmode;
        vin->frame_period_us = ((uint64_t)fps_den * UINT64_C(1000000)) / (uint64_t)fps_num;
        if (vin->frame_period_us < 1000U) vin->frame_period_us = 33333U;
        vin->raw_cap = (size_t)w * (size_t)h * 3U;
        vin->raw_buf = (uint8_t *)malloc(vin->raw_cap);
        vin->rgba    = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
        if (vin->raw_buf == NULL || vin->rgba == NULL || !y4m_read_next_frame(vin)) {
            ft_video_in_close(vin);
            if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "failed to read first Y4M frame");
            return NULL;
        }
        return vin;
    }

    /* Binary PPM P6 */
    char t_magic[16], t_w[32], t_h[32], t_max[32];
    if (!ppm_read_token(fp, t_magic, sizeof(t_magic)) || strcmp(t_magic, "P6") != 0 ||
        !ppm_read_token(fp, t_w, sizeof(t_w)) ||
        !ppm_read_token(fp, t_h, sizeof(t_h)) ||
        !ppm_read_token(fp, t_max, sizeof(t_max))) {
        fclose(fp);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "unsupported video input '%s' (expected PPM P6 or Y4M)", path);
        }
        return NULL;
    }
    uint32_t w = (uint32_t)strtoul(t_w, NULL, 10);
    uint32_t h = (uint32_t)strtoul(t_h, NULL, 10);
    if (w == 0U || h == 0U || w > 4096U || h > 4096U) {
        fclose(fp);
        if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "invalid PPM dimensions %ux%u", w, h);
        return NULL;
    }
    size_t rgb_bytes = (size_t)w * (size_t)h * 3U;
    uint8_t *rgb = (uint8_t *)malloc(rgb_bytes);
    uint32_t *rgba = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (rgb == NULL || rgba == NULL || fread(rgb, 1U, rgb_bytes, fp) != rgb_bytes) {
        free(rgb);
        free(rgba);
        fclose(fp);
        if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "truncated PPM pixel data");
        return NULL;
    }
    fclose(fp);

    for (size_t i = 0U; i < (size_t)w * (size_t)h; i++) {
        rgba[i] = (uint32_t)rgb[i * 3U + 0U] |
                  ((uint32_t)rgb[i * 3U + 1U] << 8) |
                  ((uint32_t)rgb[i * 3U + 2U] << 16) |
                  UINT32_C(0xFF000000);
    }
    free(rgb);

    FtVideoInput *vin = (FtVideoInput *)calloc(1U, sizeof(FtVideoInput));
    if (vin == NULL) {
        free(rgba);
        return NULL;
    }
    vin->kind      = FT_VIN_PPM;
    vin->width     = w;
    vin->height    = h;
    vin->rgba      = rgba;
    vin->frame_seq = 1U;
    return vin;
}

void ft_video_in_close(FtVideoInput *vin) {
    if (vin == NULL) {
        return;
    }
    if (vin->fp != NULL) {
        fclose(vin->fp);
    }
    free(vin->raw_buf);
    free(vin->rgba);
    free(vin);
}

bool ft_video_in_poll(FtVideoInput *vin, uint64_t elapsed_us,
                      const uint32_t **out_rgba,
                      uint32_t *out_w, uint32_t *out_h,
                      uint32_t *out_seq) {
    if (vin == NULL || vin->rgba == NULL) {
        return false;
    }
    if (!vin->delivered_once) {
        vin->delivered_once = true;
        if (out_rgba) *out_rgba = vin->rgba;
        if (out_w)    *out_w    = vin->width;
        if (out_h)    *out_h    = vin->height;
        if (out_seq)  *out_seq  = vin->frame_seq;
        return true;
    }
    if (vin->kind != FT_VIN_Y4M || vin->fp == NULL) {
        return false;
    }
    vin->accum_us += elapsed_us;
    if (vin->accum_us < vin->frame_period_us) {
        return false;
    }
    vin->accum_us %= vin->frame_period_us;
    if (!y4m_read_next_frame(vin)) {
        return false;
    }
    if (out_rgba) *out_rgba = vin->rgba;
    if (out_w)    *out_w    = vin->width;
    if (out_h)    *out_h    = vin->height;
    if (out_seq)  *out_seq  = vin->frame_seq;
    return true;
}
