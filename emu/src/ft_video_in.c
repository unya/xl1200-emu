/*
 * SPDX-License-Identifier: MIT
 *
 * ft_video_in.c — Host Video Input Loader & Live Capture
 *                 (PPM P6, YUV4MPEG2 .y4m, SDL3 Camera, TCP Streaming Y4M)
 *                 for Symbolics FrameThrower AVP DVC Framegrabbing
 */

#include "emu_os.h"
#include "emu_ipc.h"
#include "ivory_video_in.h"
#include "ivory_framethrower.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FT_VIN_MAX_DIM      4096U
#define FT_VIN_LINE_CAP     512U
#define FT_VIN_TCP_RX_CAP   16384U

typedef enum FtVideoInKind {
    FT_VIN_PPM     = 0,
    FT_VIN_Y4M     = 1,
    FT_VIN_CAMERA  = 2,
    FT_VIN_TCP_Y4M = 3
} FtVideoInKind;

struct FtVideoInput {
    FtVideoInKind  kind;
    /* File-backed (PPM / Y4M) state */
    FILE          *fp;
    long           first_frame_off;
    uint32_t       width;
    uint32_t       height;
    uint32_t       chroma_mode; /* 0 = 4:2:0, 1 = 4:2:2, 2 = 4:4:4 */
    uint64_t       frame_period_us;
    uint64_t       accum_us;
    uint32_t       frame_seq;
    bool           delivered_once;
    uint8_t       *raw_buf;
    size_t         raw_cap;
    uint32_t      *rgba;
    size_t         rgba_cap;    /* in uint32_t pixels */

    /* SDL3 live camera state */
    SDL_Camera    *cam;
    bool           cam_subsys_inited;
    int            cam_perm_logged; /* 0 = none, -1 = denied logged */

    /* TCP streaming Y4M state (triple-buffered: worker -> staging -> rgba) */
    EmuTcpListener tcp_listener;
    EmuMutex       tcp_mu;
    bool           tcp_mu_inited;
    EmuThread      tcp_thread;
    atomic_bool    tcp_stop;
    uint32_t      *staging_rgba;
    size_t         staging_cap; /* in uint32_t pixels */
    uint32_t       staging_w;
    uint32_t       staging_h;
    uint32_t       staging_seq;
    bool           staging_dirty;
};

static void vin_set_err(char *buf, size_t cap, const char *fmt, ...) {
    if (buf == NULL || cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
}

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

static bool ft_str_iprefix(const char *s, const char *prefix) {
    if (s == NULL || prefix == NULL) {
        return false;
    }
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) {
            return false;
        }
        s++;
        prefix++;
    }
    return true;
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

/* ========================================================================== *
 * Shared YUV4MPEG2 (Y4M) Header Parsing & BT.601 YUV -> RGBA Conversion      *
 * ========================================================================== */

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint8_t)v;
}

static bool y4m_parse_header_line(const char *hdr_in,
                                  uint32_t *out_w, uint32_t *out_h,
                                  uint32_t *out_fps_num, uint32_t *out_fps_den,
                                  uint32_t *out_chroma_mode) {
    if (hdr_in == NULL || strncmp(hdr_in, "YUV4MPEG2", 9U) != 0) {
        return false;
    }
    char hdr[FT_VIN_LINE_CAP];
    size_t len = strlen(hdr_in);
    if (len >= sizeof(hdr)) {
        len = sizeof(hdr) - 1U;
    }
    memcpy(hdr, hdr_in, len);
    hdr[len] = '\0';

    uint32_t w = 0U, h = 0U, fps_num = 30U, fps_den = 1U, cmode = 0U;
    const char *p = hdr;
    /* Skip "YUV4MPEG2" token */
    while (*p != '\0' && !isspace((unsigned char)*p)) p++;

    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) p++;
        if (*p == '\0') break;
        const char *tok = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) p++;
        size_t tlen = (size_t)(p - tok);
        if (tlen < 2U) continue;
        char tbuf[64];
        if (tlen >= sizeof(tbuf)) tlen = sizeof(tbuf) - 1U;
        memcpy(tbuf, tok, tlen);
        tbuf[tlen] = '\0';

        if (tbuf[0] == 'W') {
            w = (uint32_t)strtoul(tbuf + 1, NULL, 10);
        } else if (tbuf[0] == 'H') {
            h = (uint32_t)strtoul(tbuf + 1, NULL, 10);
        } else if (tbuf[0] == 'F') {
            unsigned long n = 0UL, d = 1UL;
            if (sscanf(tbuf + 1, "%lu:%lu", &n, &d) == 2 && n > 0UL && d > 0UL) {
                fps_num = (uint32_t)n;
                fps_den = (uint32_t)d;
            }
        } else if (tbuf[0] == 'C' && strncmp(tbuf + 1, "444", 3U) == 0) {
            cmode = 2U;
        } else if (tbuf[0] == 'C' && strncmp(tbuf + 1, "422", 3U) == 0) {
            cmode = 1U;
        } else if (tbuf[0] == 'C' && strncmp(tbuf + 1, "420", 3U) == 0) {
            cmode = 0U;
        }
    }

    if (w == 0U || h == 0U || w > FT_VIN_MAX_DIM || h > FT_VIN_MAX_DIM) {
        return false;
    }
    if (out_w)           *out_w           = w;
    if (out_h)           *out_h           = h;
    if (out_fps_num)     *out_fps_num     = fps_num;
    if (out_fps_den)     *out_fps_den     = fps_den;
    if (out_chroma_mode) *out_chroma_mode = cmode;
    return true;
}

static size_t y4m_frame_byte_size(uint32_t w, uint32_t h, uint32_t chroma_mode) {
    size_t y_bytes  = (size_t)w * (size_t)h;
    size_t uv_w     = (chroma_mode == 2U) ? (size_t)w : (((size_t)w + 1U) / 2U);
    size_t uv_h     = (chroma_mode >= 1U) ? (size_t)h : (((size_t)h + 1U) / 2U);
    size_t uv_bytes = uv_w * uv_h;
    return y_bytes + 2U * uv_bytes;
}

static void y4m_convert_to_rgba(const uint8_t *raw,
                                uint32_t w, uint32_t h, uint32_t chroma_mode,
                                uint32_t *dst_rgba) {
    size_t y_bytes  = (size_t)w * (size_t)h;
    size_t uv_w     = (chroma_mode == 2U) ? (size_t)w : (((size_t)w + 1U) / 2U);
    size_t uv_h     = (chroma_mode >= 1U) ? (size_t)h : (((size_t)h + 1U) / 2U);
    size_t uv_bytes = uv_w * uv_h;
    const uint8_t *yp = raw;
    const uint8_t *up = yp + y_bytes;
    const uint8_t *vp = up + uv_bytes;
    for (uint32_t y = 0U; y < h; y++) {
        uint32_t cy = (chroma_mode >= 1U) ? y : (y >> 1);
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t cx = (chroma_mode == 2U) ? x : (x >> 1);
            int Y = (int)yp[(size_t)y * (size_t)w + x] - 16;
            int U = (int)up[(size_t)cy * uv_w + cx] - 128;
            int V = (int)vp[(size_t)cy * uv_w + cx] - 128;
            int C = (Y < 0) ? 0 : (298 * Y);
            uint8_t r = clamp_u8((C + 409 * V + 128) >> 8);
            uint8_t g = clamp_u8((C - 100 * U - 208 * V + 128) >> 8);
            uint8_t b = clamp_u8((C + 516 * U + 128) >> 8);
            dst_rgba[(size_t)y * (size_t)w + x] =
                (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | UINT32_C(0xFF000000);
        }
    }
}

/* ========================================================================== *
 * File-Backed PPM P6 & Y4M Helpers                                           *
 * ========================================================================== */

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

static bool y4m_read_next_frame(FtVideoInput *vin) {
    char line[256];
    for (int attempt = 0; attempt < 2; attempt++) {
        if (fgets(line, (int)sizeof(line), vin->fp) == NULL) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        if (strncmp(line, "FRAME", 5U) != 0) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        size_t need = y4m_frame_byte_size(vin->width, vin->height, vin->chroma_mode);
        if (fread(vin->raw_buf, 1U, need, vin->fp) != need) {
            if (fseek(vin->fp, vin->first_frame_off, SEEK_SET) != 0) {
                return false;
            }
            continue;
        }
        y4m_convert_to_rgba(vin->raw_buf, vin->width, vin->height, vin->chroma_mode, vin->rgba);
        vin->frame_seq++;
        return true;
    }
    return false;
}

/* ========================================================================== *
 * Live Capture Backend 1: SDL3 Camera (camera[:<index>])                     *
 * ========================================================================== */

static bool vin_init_camera_subsys(void) {
#ifdef __linux__
    /* SDL3 tries v4l2 before pipewire on Linux, which can stall 30-45 s probing
     * suspended USB webcams / metadata nodes on the UI thread. Prefer PipeWire
     * (~3 ms) with automatic v4l2 fallback unless overridden via SDL_CAMERA_DRIVER. */
    if (getenv("SDL_CAMERA_DRIVER") == NULL &&
        SDL_GetHint(SDL_HINT_CAMERA_DRIVER) == NULL) {
        SDL_SetHintWithPriority(SDL_HINT_CAMERA_DRIVER, "pipewire,v4l2", SDL_HINT_DEFAULT);
    }
#endif
    return SDL_InitSubSystem(SDL_INIT_CAMERA);
}

static FtVideoInput *ft_video_in_open_camera(const char *spec, char *err_buf, size_t err_cap) {
    uint32_t cam_idx = 0U;
    if (ft_str_iprefix(spec, "camera:")) {
        const char *idx_s = spec + 7;
        if (idx_s[0] == '\0') {
            vin_set_err(err_buf, err_cap, "invalid camera spec '%s' (expected camera or camera:<index>)", spec);
            return NULL;
        }
        uint32_t v = 0U;
        for (const char *p = idx_s; *p != '\0'; p++) {
            if (!isdigit((unsigned char)*p) || v > 10000U) {
                vin_set_err(err_buf, err_cap, "invalid camera index in '%s'", spec);
                return NULL;
            }
            v = v * 10U + (uint32_t)(*p - '0');
        }
        cam_idx = v;
    }

    if (!vin_init_camera_subsys()) {
        vin_set_err(err_buf, err_cap, "SDL_InitSubSystem(SDL_INIT_CAMERA) failed: %s", SDL_GetError());
        return NULL;
    }

    int count = 0;
    SDL_CameraID *cams = SDL_GetCameras(&count);
    if (cams == NULL || count <= 0) {
        if (cams != NULL) {
            SDL_free(cams);
        }
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        vin_set_err(err_buf, err_cap, "no camera devices found");
        return NULL;
    }
    if (cam_idx >= (uint32_t)count) {
        SDL_free(cams);
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        vin_set_err(err_buf, err_cap, "camera index %u out of range (%d device(s) available)",
                    cam_idx, count);
        return NULL;
    }

    SDL_CameraID id = cams[cam_idx];
    SDL_free(cams);

    /* Pass NULL spec so SDL selects the hardware's native format; we convert
     * to SDL_PIXELFORMAT_RGBA32 on frame acquisition when needed. */
    SDL_Camera *cam = SDL_OpenCamera(id, NULL);
    if (cam == NULL) {
        vin_set_err(err_buf, err_cap, "SDL_OpenCamera(%u) failed: %s", cam_idx, SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        return NULL;
    }

    FtVideoInput *vin = (FtVideoInput *)calloc(1U, sizeof(FtVideoInput));
    if (vin == NULL) {
        SDL_CloseCamera(cam);
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        vin_set_err(err_buf, err_cap, "out of memory allocating camera input");
        return NULL;
    }
    vin->kind              = FT_VIN_CAMERA;
    vin->cam               = cam;
    vin->cam_subsys_inited = true;
    vin->delivered_once    = true; /* live source: only emit when a real frame arrives */
    return vin;
}

static bool ft_video_in_poll_camera(FtVideoInput *vin,
                                    const uint32_t **out_rgba,
                                    uint32_t *out_w, uint32_t *out_h,
                                    uint32_t *out_seq) {
    if (vin->cam == NULL) {
        return false;
    }
    SDL_CameraPermissionState perm = SDL_GetCameraPermissionState(vin->cam);
    if (perm == SDL_CAMERA_PERMISSION_STATE_DENIED) {
        if (vin->cam_perm_logged != -1) {
            fprintf(stderr, "warning: FrameThrower camera access denied by OS/user\n");
            vin->cam_perm_logged = -1;
        }
        return false;
    }
    if (perm == SDL_CAMERA_PERMISSION_STATE_PENDING) {
        return false;
    }

    Uint64 ts_ns = 0U;
    SDL_Surface *surf = SDL_AcquireCameraFrame(vin->cam, &ts_ns);
    if (surf == NULL) {
        return false;
    }

    bool ok = false;
    if (surf->w > 0 && surf->h > 0 &&
        (uint32_t)surf->w <= FT_VIN_MAX_DIM && (uint32_t)surf->h <= FT_VIN_MAX_DIM) {
        SDL_Surface *conv = NULL;
        const SDL_Surface *src = surf;
        if (surf->format != SDL_PIXELFORMAT_RGBA32) {
            conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
            src = conv;
        }
        if (src != NULL && src->pixels != NULL) {
            uint32_t w = (uint32_t)src->w;
            uint32_t h = (uint32_t)src->h;
            size_t pixels = (size_t)w * (size_t)h;
            if (pixels > vin->rgba_cap) {
                uint32_t *grown = (uint32_t *)realloc(vin->rgba, pixels * sizeof(uint32_t));
                if (grown != NULL) {
                    vin->rgba     = grown;
                    vin->rgba_cap = pixels;
                }
            }
            if (vin->rgba != NULL && pixels <= vin->rgba_cap) {
                for (uint32_t y = 0U; y < h; y++) {
                    const uint8_t *row = (const uint8_t *)src->pixels + (size_t)y * (size_t)src->pitch;
                    uint32_t *dst = vin->rgba + (size_t)y * (size_t)w;
                    for (uint32_t x = 0U; x < w; x++) {
                        uint32_t r = row[x * 4U + 0U];
                        uint32_t g = row[x * 4U + 1U];
                        uint32_t b = row[x * 4U + 2U];
                        dst[x] = r | (g << 8) | (b << 16) | UINT32_C(0xFF000000);
                    }
                }
                vin->width  = w;
                vin->height = h;
                vin->frame_seq++;
                if (out_rgba) *out_rgba = vin->rgba;
                if (out_w)    *out_w    = w;
                if (out_h)    *out_h    = h;
                if (out_seq)  *out_seq  = vin->frame_seq;
                ok = true;
            }
        }
        if (conv != NULL) {
            SDL_DestroySurface(conv);
        }
    }

    SDL_ReleaseCameraFrame(vin->cam, surf);
    return ok;
}

/* ========================================================================== *
 * Live Capture Backend 2: TCP Streaming Y4M (tcp-listen:<[addr:]port>)       *
 * ========================================================================== */

typedef struct TcpRxStream {
    EmuEndpoint *peer;
    atomic_bool *stop;
    uint8_t      buf[FT_VIN_TCP_RX_CAP];
    size_t       pos;
    size_t       len;
} TcpRxStream;

static bool tcp_rx_fill(TcpRxStream *st) {
    while (!atomic_load_explicit(st->stop, memory_order_acquire)) {
        int64_t n = emu_ipc_read_nonblock(st->peer, st->buf, sizeof(st->buf));
        if (n > 0) {
            st->pos = 0U;
            st->len = (size_t)n;
            return true;
        }
        if (n < 0) {
            return false; /* EOF or fatal socket error */
        }
        emu_sleep_us(2000U); /* 2 ms backoff when no data yet */
    }
    return false;
}

static bool tcp_rx_read_line(TcpRxStream *st, char *out, size_t cap) {
    if (cap < 2U) {
        return false;
    }
    size_t n = 0U;
    for (;;) {
        if (st->pos >= st->len) {
            if (!tcp_rx_fill(st)) {
                return false;
            }
        }
        uint8_t c = st->buf[st->pos++];
        if (c == '\n') {
            out[n] = '\0';
            return true;
        }
        if (c != '\r' && n + 1U < cap) {
            out[n++] = (char)c;
        } else if (n + 1U >= cap) {
            /* Line exceeds safety bound — reject malformed stream */
            return false;
        }
    }
}

static bool tcp_rx_read_exact(TcpRxStream *st, uint8_t *dst, size_t need) {
    size_t got = 0U;
    while (got < need) {
        if (st->pos >= st->len) {
            if (!tcp_rx_fill(st)) {
                return false;
            }
        }
        size_t avail = st->len - st->pos;
        size_t take  = (need - got < avail) ? (need - got) : avail;
        memcpy(dst + got, st->buf + st->pos, take);
        st->pos += take;
        got     += take;
    }
    return true;
}

static void *ft_tcp_y4m_thread(void *arg) {
    FtVideoInput *vin = (FtVideoInput *)arg;
    uint8_t  *work_raw     = NULL;
    size_t    work_raw_cap = 0U;
    uint32_t *work_rgba    = NULL;
    size_t    work_rgba_cap = 0U; /* in uint32_t pixels */

    while (!atomic_load_explicit(&vin->tcp_stop, memory_order_acquire)) {
        EmuEndpoint peer;
        emu_ipc_endpoint_init(&peer);
        int rc = emu_ipc_tcp_listener_accept(&vin->tcp_listener, &peer);
        if (rc == 0) {
            emu_sleep_us(10000U); /* 10 ms poll while idle */
            continue;
        }
        if (rc < 0) {
            break;
        }

        TcpRxStream st;
        st.peer = &peer;
        st.stop = &vin->tcp_stop;
        st.pos  = 0U;
        st.len  = 0U;

        char line[FT_VIN_LINE_CAP];
        uint32_t w = 0U, h = 0U, fps_num = 30U, fps_den = 1U, cmode = 0U;
        if (tcp_rx_read_line(&st, line, sizeof(line)) &&
            y4m_parse_header_line(line, &w, &h, &fps_num, &fps_den, &cmode)) {
            size_t need   = y4m_frame_byte_size(w, h, cmode);
            size_t pixels = (size_t)w * (size_t)h;

            if (need > work_raw_cap) {
                uint8_t *nr = (uint8_t *)realloc(work_raw, need);
                if (nr != NULL) {
                    work_raw     = nr;
                    work_raw_cap = need;
                }
            }
            if (work_raw != NULL && need <= work_raw_cap) {
                while (!atomic_load_explicit(&vin->tcp_stop, memory_order_acquire)) {
                    if (!tcp_rx_read_line(&st, line, sizeof(line))) {
                        break;
                    }
                    if (strncmp(line, "FRAME", 5U) != 0) {
                        break;
                    }
                    if (!tcp_rx_read_exact(&st, work_raw, need)) {
                        break;
                    }
                    if (pixels > work_rgba_cap) {
                        uint32_t *ng = (uint32_t *)realloc(work_rgba, pixels * sizeof(uint32_t));
                        if (ng == NULL) {
                            break;
                        }
                        work_rgba     = ng;
                        work_rgba_cap = pixels;
                    }
                    y4m_convert_to_rgba(work_raw, w, h, cmode, work_rgba);

                    /* Triple-buffer pointer swap into staging under mutex */
                    emu_mutex_lock(&vin->tcp_mu);
                    uint32_t *old_staging = vin->staging_rgba;
                    size_t    old_cap     = vin->staging_cap;
                    vin->staging_rgba     = work_rgba;
                    vin->staging_cap      = work_rgba_cap;
                    vin->staging_w        = w;
                    vin->staging_h        = h;
                    vin->staging_seq++;
                    vin->staging_dirty    = true;
                    emu_mutex_unlock(&vin->tcp_mu);

                    work_rgba     = old_staging;
                    work_rgba_cap = old_cap;
                }
            }
        }

        emu_ipc_endpoint_close(&peer);
    }

    free(work_raw);
    free(work_rgba);
    return NULL;
}

static FtVideoInput *ft_video_in_open_tcp(const char *spec, char *err_buf, size_t err_cap) {
    const char *raw_addr = spec + 11; /* after "tcp-listen:" */
    if (raw_addr[0] == '\0') {
        vin_set_err(err_buf, err_cap,
                    "invalid TCP video-in spec '%s' (expected tcp-listen:<[addr:]port>)", spec);
        return NULL;
    }

    /* Normalize bare port (e.g. "tcp-listen:9000") to safe localhost "127.0.0.1:9000" */
    char norm_addr[EMU_IPC_PATH_CAP];
    if (strchr(raw_addr, ':') == NULL) {
        snprintf(norm_addr, sizeof(norm_addr), "127.0.0.1:%s", raw_addr);
    } else {
        snprintf(norm_addr, sizeof(norm_addr), "%s", raw_addr);
    }

    FtVideoInput *vin = (FtVideoInput *)calloc(1U, sizeof(FtVideoInput));
    if (vin == NULL) {
        vin_set_err(err_buf, err_cap, "out of memory allocating TCP video input");
        return NULL;
    }
    vin->kind           = FT_VIN_TCP_Y4M;
    vin->delivered_once = true; /* live source: only emit when a frame arrives */
    emu_ipc_tcp_listener_init(&vin->tcp_listener);
    emu_mutex_init(&vin->tcp_mu);
    vin->tcp_mu_inited = true;
    atomic_store_explicit(&vin->tcp_stop, false, memory_order_relaxed);

    if (!emu_ipc_tcp_listener_open(&vin->tcp_listener, norm_addr, err_buf, err_cap)) {
        ft_video_in_close(vin);
        return NULL;
    }
    if (!emu_thread_create(&vin->tcp_thread, ft_tcp_y4m_thread, vin)) {
        vin_set_err(err_buf, err_cap, "failed to start TCP Y4M receiver thread");
        ft_video_in_close(vin);
        return NULL;
    }
    return vin;
}

static bool ft_video_in_poll_tcp(FtVideoInput *vin,
                                 const uint32_t **out_rgba,
                                 uint32_t *out_w, uint32_t *out_h,
                                 uint32_t *out_seq) {
    emu_mutex_lock(&vin->tcp_mu);
    if (!vin->staging_dirty || vin->staging_rgba == NULL) {
        emu_mutex_unlock(&vin->tcp_mu);
        return false;
    }
    /* Swap consumer buffer <-> staging buffer (zero-copy) */
    uint32_t *old_front = vin->rgba;
    size_t    old_cap   = vin->rgba_cap;
    vin->rgba           = vin->staging_rgba;
    vin->rgba_cap       = vin->staging_cap;
    vin->width          = vin->staging_w;
    vin->height         = vin->staging_h;
    vin->frame_seq      = vin->staging_seq;
    vin->staging_rgba   = old_front;
    vin->staging_cap    = old_cap;
    vin->staging_dirty  = false;
    emu_mutex_unlock(&vin->tcp_mu);

    if (out_rgba) *out_rgba = vin->rgba;
    if (out_w)    *out_w    = vin->width;
    if (out_h)    *out_h    = vin->height;
    if (out_seq)  *out_seq  = vin->frame_seq;
    return true;
}

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

FtVideoInput *ft_video_in_open(const char *path, char *err_buf, size_t err_cap) {
    if (err_buf != NULL && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (path == NULL || path[0] == '\0' ||
        ft_str_ieq(path, "bars") || ft_str_ieq(path, "gradient")) {
        return NULL;
    }

    /* Live SDL3 camera capture */
    if (ft_str_ieq(path, "camera") || ft_str_iprefix(path, "camera:")) {
        return ft_video_in_open_camera(path, err_buf, err_cap);
    }

    /* Live TCP YUV4MPEG2 stream listener */
    if (ft_str_iprefix(path, "tcp-listen:")) {
        return ft_video_in_open_tcp(path, err_buf, err_cap);
    }

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        vin_set_err(err_buf, err_cap, "cannot open video input '%s'", path);
        return NULL;
    }

    char magic[16];
    memset(magic, 0, sizeof(magic));
    size_t nr = fread(magic, 1U, 10U, fp);
    rewind(fp);

    if (nr >= 9U && memcmp(magic, "YUV4MPEG2", 9U) == 0) {
        char hdr[FT_VIN_LINE_CAP];
        if (fgets(hdr, (int)sizeof(hdr), fp) == NULL) {
            fclose(fp);
            vin_set_err(err_buf, err_cap, "truncated Y4M header");
            return NULL;
        }
        uint32_t w = 0U, h = 0U, fps_num = 30U, fps_den = 1U, cmode = 0U;
        if (!y4m_parse_header_line(hdr, &w, &h, &fps_num, &fps_den, &cmode)) {
            fclose(fp);
            vin_set_err(err_buf, err_cap, "invalid Y4M header or dimensions in '%s'", path);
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
        vin->raw_cap  = (size_t)w * (size_t)h * 3U;
        vin->raw_buf  = (uint8_t *)malloc(vin->raw_cap);
        vin->rgba_cap = (size_t)w * (size_t)h;
        vin->rgba     = (uint32_t *)malloc(vin->rgba_cap * sizeof(uint32_t));
        if (vin->raw_buf == NULL || vin->rgba == NULL || !y4m_read_next_frame(vin)) {
            ft_video_in_close(vin);
            vin_set_err(err_buf, err_cap, "failed to read first Y4M frame");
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
        vin_set_err(err_buf, err_cap,
                    "unsupported video input '%s' (expected camera, tcp-listen, PPM P6, or Y4M)", path);
        return NULL;
    }
    uint32_t w = (uint32_t)strtoul(t_w, NULL, 10);
    uint32_t h = (uint32_t)strtoul(t_h, NULL, 10);
    if (w == 0U || h == 0U || w > FT_VIN_MAX_DIM || h > FT_VIN_MAX_DIM) {
        fclose(fp);
        vin_set_err(err_buf, err_cap, "invalid PPM dimensions %ux%u", w, h);
        return NULL;
    }
    size_t rgb_bytes = (size_t)w * (size_t)h * 3U;
    uint8_t *rgb = (uint8_t *)malloc(rgb_bytes);
    uint32_t *rgba = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (rgb == NULL || rgba == NULL || fread(rgb, 1U, rgb_bytes, fp) != rgb_bytes) {
        free(rgb);
        free(rgba);
        fclose(fp);
        vin_set_err(err_buf, err_cap, "truncated PPM pixel data");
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
    vin->rgba_cap  = (size_t)w * (size_t)h;
    vin->frame_seq = 1U;
    return vin;
}

uint16_t ft_video_in_bound_port(const FtVideoInput *vin) {
    if (vin == NULL || vin->kind != FT_VIN_TCP_Y4M) {
        return 0U;
    }
    return emu_ipc_bound_port(&vin->tcp_listener);
}

void ft_video_in_close(FtVideoInput *vin) {
    if (vin == NULL) {
        return;
    }
    if (vin->kind == FT_VIN_TCP_Y4M) {
        atomic_store_explicit(&vin->tcp_stop, true, memory_order_release);
        emu_thread_join(&vin->tcp_thread);
        emu_ipc_tcp_listener_close(&vin->tcp_listener);
        if (vin->tcp_mu_inited) {
            emu_mutex_destroy(&vin->tcp_mu);
            vin->tcp_mu_inited = false;
        }
        free(vin->staging_rgba);
        vin->staging_rgba = NULL;
    }
    if (vin->cam != NULL) {
        SDL_CloseCamera(vin->cam);
        vin->cam = NULL;
    }
    if (vin->cam_subsys_inited) {
        SDL_QuitSubSystem(SDL_INIT_CAMERA);
        vin->cam_subsys_inited = false;
    }
    if (vin->fp != NULL) {
        fclose(vin->fp);
        vin->fp = NULL;
    }
    free(vin->raw_buf);
    free(vin->rgba);
    free(vin);
}

bool ft_video_in_poll(FtVideoInput *vin, uint64_t elapsed_us,
                      const uint32_t **out_rgba,
                      uint32_t *out_w, uint32_t *out_h,
                      uint32_t *out_seq) {
    if (vin == NULL) {
        return false;
    }
    if (vin->kind == FT_VIN_CAMERA) {
        return ft_video_in_poll_camera(vin, out_rgba, out_w, out_h, out_seq);
    }
    if (vin->kind == FT_VIN_TCP_Y4M) {
        return ft_video_in_poll_tcp(vin, out_rgba, out_w, out_h, out_seq);
    }
    if (vin->rgba == NULL) {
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

/* ========================================================================== *
 * Camera Enumeration (Safe, Non-Opening Query for UI Picker)                 *
 * ========================================================================== */

size_t ft_video_in_list_cameras(FtCameraInfo *out, size_t max_out) {
    bool already_init = (SDL_WasInit(SDL_INIT_CAMERA) & SDL_INIT_CAMERA) != 0U;
    if (!already_init && !vin_init_camera_subsys()) {
        return 0U;
    }

    int count = 0;
    SDL_CameraID *cams = SDL_GetCameras(&count);
    size_t n = 0U;
    if (cams != NULL && count > 0) {
        for (int i = 0; i < count; i++) {
            if (out != NULL && n < max_out) {
                const char *cname = SDL_GetCameraName(cams[i]);
                out[n].index = (uint32_t)i;
                snprintf(out[n].name, sizeof(out[n].name), "%s",
                         (cname != NULL && cname[0] != '\0') ? cname : "Camera");
            }
            n++;
        }
    }
    if (cams != NULL) {
        SDL_free(cams);
    }
    /* Keep SDL_INIT_CAMERA initialized so repeated UI picker clicks stay
     * instantaneous without re-probing OS camera backends. */
    return n;
}

/* ========================================================================== *
 * Live DVC Video-Out Sink (YUV4MPEG2 4:2:2 C422 File or TCP Client Stream)   *
 * ========================================================================== */

struct FtVideoOut {
    bool        is_tcp;
    FILE       *fp;
    EmuEndpoint tcp_ep;
    uint32_t    fps;
    uint32_t    width;
    uint32_t    height;
    bool        header_sent;
    uint8_t    *y4m_buf;
    size_t      y4m_cap;
};

static bool vout_write_all(FtVideoOut *vout, const void *data, size_t len) {
    if (vout->is_tcp) {
        return emu_ipc_write_all(&vout->tcp_ep, data, len);
    }
    return (vout->fp != NULL && fwrite(data, 1U, len, vout->fp) == len);
}

FtVideoOut *ft_video_out_open(const char *spec, uint32_t fps,
                              char *err_buf, size_t err_cap) {
    if (err_buf != NULL && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (spec == NULL || spec[0] == '\0') {
        return NULL;
    }
    FtVideoOut *vout = (FtVideoOut *)calloc(1U, sizeof(FtVideoOut));
    if (vout == NULL) {
        vin_set_err(err_buf, err_cap, "out of memory allocating video-out sink");
        return NULL;
    }
    vout->fps = (fps > 0U && fps <= 240U) ? fps : 30U;
    emu_ipc_endpoint_init(&vout->tcp_ep);

    if (ft_str_iprefix(spec, "tcp-connect:")) {
        const char *addr = spec + 12;
        if (addr[0] == '\0') {
            vin_set_err(err_buf, err_cap, "invalid tcp-connect spec '%s'", spec);
            free(vout);
            return NULL;
        }
        char norm[EMU_IPC_PATH_CAP];
        if (strchr(addr, ':') == NULL) {
            snprintf(norm, sizeof(norm), "127.0.0.1:%s", addr);
        } else {
            snprintf(norm, sizeof(norm), "%s", addr);
        }
        if (!emu_ipc_tcp_connect(norm, &vout->tcp_ep, err_buf, err_cap)) {
            free(vout);
            return NULL;
        }
        vout->is_tcp = true;
        return vout;
    }

    vout->fp = fopen(spec, "wb");
    if (vout->fp == NULL) {
        vin_set_err(err_buf, err_cap, "cannot open video-out file '%s'", spec);
        free(vout);
        return NULL;
    }
    return vout;
}

bool ft_video_out_write_frame(FtVideoOut *vout, const uint32_t *rgba,
                              uint32_t width, uint32_t height) {
    if (vout == NULL || rgba == NULL ||
        width == 0U || height == 0U || width > FT_VIN_MAX_DIM || height > FT_VIN_MAX_DIM) {
        return false;
    }
    /* Ensure even width for 4:2:2 C422 subsampling */
    uint32_t ew = width & ~UINT32_C(1);
    if (ew == 0U) {
        return false;
    }

    if (!vout->header_sent) {
        char hdr[128];
        int n = snprintf(hdr, sizeof(hdr), "YUV4MPEG2 W%u H%u F%u:1 Ip C422\n",
                         ew, height, vout->fps);
        if (n <= 0 || !vout_write_all(vout, hdr, (size_t)n)) {
            return false;
        }
        vout->width       = ew;
        vout->height      = height;
        vout->header_sent = true;
    } else if (ew != vout->width || height != vout->height) {
        /* Y4M stream dimensions are fixed by header; skip mismatched transient frames */
        return false;
    }

    size_t y_bytes  = (size_t)ew * (size_t)height;
    size_t uv_w     = (size_t)(ew >> 1);
    size_t uv_bytes = uv_w * (size_t)height;
    size_t total    = y_bytes + 2U * uv_bytes;
    if (total > vout->y4m_cap) {
        uint8_t *nb = (uint8_t *)realloc(vout->y4m_buf, total);
        if (nb == NULL) {
            return false;
        }
        vout->y4m_buf = nb;
        vout->y4m_cap = total;
    }

    uint8_t *yp = vout->y4m_buf;
    uint8_t *up = yp + y_bytes;
    uint8_t *vp = up + uv_bytes;

    for (uint32_t y = 0U; y < height; y++) {
        const uint32_t *row = rgba + (size_t)y * (size_t)width;
        uint8_t *yr = yp + (size_t)y * (size_t)ew;
        uint8_t *ur = up + (size_t)y * uv_w;
        uint8_t *vr = vp + (size_t)y * uv_w;
        for (uint32_t x = 0U; x < ew; x += 2U) {
            uint32_t p0 = row[x];
            uint32_t p1 = row[x + 1U];
            int r0 = (int)((p0 >> 0) & 0xFFU);
            int g0 = (int)((p0 >> 8) & 0xFFU);
            int b0 = (int)((p0 >> 16) & 0xFFU);
            int r1 = (int)((p1 >> 0) & 0xFFU);
            int g1 = (int)((p1 >> 8) & 0xFFU);
            int b1 = (int)((p1 >> 16) & 0xFFU);

            yr[x + 0U] = clamp_u8(((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16);
            yr[x + 1U] = clamp_u8(((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16);

            int rm = (r0 + r1) >> 1;
            int gm = (g0 + g1) >> 1;
            int bm = (b0 + b1) >> 1;
            ur[x >> 1] = clamp_u8(((-38 * rm - 74 * gm + 112 * bm + 128) >> 8) + 128);
            vr[x >> 1] = clamp_u8(((112 * rm - 94 * gm - 18 * bm + 128) >> 8) + 128);
        }
    }

    if (!vout_write_all(vout, "FRAME\n", 6U) || !vout_write_all(vout, vout->y4m_buf, total)) {
        return false;
    }
    if (!vout->is_tcp && vout->fp != NULL) {
        (void)fflush(vout->fp);
    }
    return true;
}

void ft_video_out_close(FtVideoOut *vout) {
    if (vout == NULL) {
        return;
    }
    if (vout->is_tcp) {
        emu_ipc_endpoint_close(&vout->tcp_ep);
    }
    if (vout->fp != NULL) {
        (void)fflush(vout->fp);
        fclose(vout->fp);
        vout->fp = NULL;
    }
    free(vout->y4m_buf);
    free(vout);
}
