#define _POSIX_C_SOURCE 200809L

/*
 * sdl_console.c — SDL3 Resizable Letterbox Display (Overscan Trim / Full),
 *                 Authentic XL1200 Status LED Strip (NMI/RST/PAUSE/OFF + Live
 *                 Ethernet & SCSI LEDs + Mouse Capture Badge), Hardware Mouse
 *                 Capture, and Async YUV4MPEG2 (.y4m) Video Recorder
 *
 * Clean-room implementation derived from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - bitsavers/software/genera_8/XL_User_s_Guide.pdf (Figs. 98-100 LEDs)
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 */

#include "ivory_emu.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLB_PKT_KEY_DOWN    0xC000U
#define SLB_PKT_KEY_UP      0xD000U

#define VIDEO_CTRL_BOW_MODE   UINT32_C(0x01)
#define VIDEO_CTRL_ENABLE     UINT32_C(0x02)
#define VIDEO_CTRL_BLACK_MODE UINT32_C(0x04)

#define XL1200_VRAM_STRIDE_WORDS UINT32_C(64)

#define ARGB_WHITE UINT32_C(0xFFFFFFFF)
#define ARGB_BLACK UINT32_C(0xFF000000)

/* XL1200 Status LED Strip Palette (ARGB8888) */
#define BAR_BG_COLOR            UINT32_C(0xFF1B1E22)
#define BAR_TOP_BORDER_COLOR    UINT32_C(0xFF3A3F47)
#define BAR_DIVIDER_COLOR       UINT32_C(0xFF2E343D)
#define BAR_HEADER_COLOR        UINT32_C(0xFF7D8694)
#define BAR_LABEL_COLOR         UINT32_C(0xFFC4CCD6)
#define BAR_LED_RIM_COLOR       UINT32_C(0xFF0D0F12)

#define LED_GREEN_ON            UINT32_C(0xFF2EE86C)
#define LED_GREEN_OFF           UINT32_C(0xFF163822)
#define LED_GREEN_SPECULAR      UINT32_C(0xFFC6FFD8)

#define LED_RED_ON              UINT32_C(0xFFFF3B30)
#define LED_RED_OFF             UINT32_C(0xFF3D1917)
#define LED_RED_SPECULAR        UINT32_C(0xFFFFC8C4)

#define LED_YELLOW_ON           UINT32_C(0xFFFFD426)
#define LED_YELLOW_OFF          UINT32_C(0xFF3D3314)
#define LED_YELLOW_SPECULAR     UINT32_C(0xFFFFF6B8)

#define LED_AMBER_ON            UINT32_C(0xFFFFB020)
#define LED_AMBER_WRITE         UINT32_C(0xFFFF8C1A)
#define LED_AMBER_OFF           UINT32_C(0xFF362A14)
#define LED_AMBER_SPECULAR      UINT32_C(0xFFFFE4B5)

#define LED_SCSI_TERM_GREEN     UINT32_C(0xFF26A65B)
#define LED_SCSI_TERM_SPECULAR  UINT32_C(0xFF9EE8BC)

#define BADGE_BG_DARK           UINT32_C(0xFF232830)
#define BADGE_TEXT_LIGHT        UINT32_C(0xFFD8DEE9)
#define BADGE_TEXT_DARK         UINT32_C(0xFF0D1117)
#define BADGE_CYAN              UINT32_C(0xFF38BDF8)
#define BADGE_AMBER             UINT32_C(0xFFF59E0B)
#define BADGE_MUTED             UINT32_C(0xFF94A3B8)
#define BADGE_CD_GREEN          UINT32_C(0xFF34D399)
#define BADGE_HALT_RED          UINT32_C(0xFFFF3B30)

#define PANEL_BTN_BG            UINT32_C(0xFF282E36)
#define PANEL_BTN_NMI_BORDER    UINT32_C(0xFFD97706)
#define PANEL_BTN_NMI_TEXT      UINT32_C(0xFFFBBF24)
#define PANEL_BTN_RST_BORDER    UINT32_C(0xFFDC2626)
#define PANEL_BTN_RST_TEXT      UINT32_C(0xFFF87171)

/* Status bar button hitboxes (relative to bar top bar_y) */
#define PANEL_BTN_NMI_X         94
#define PANEL_BTN_RST_X         128
#define PANEL_BTN_W             29
#define PANEL_BTN_PAUSE_X       674
#define PANEL_BTN_PAUSE_W       48
#define PANEL_BTN_OFF_X         728
#define PANEL_BTN_OFF_W         44
#define PANEL_BTN_Y_OFF         6
#define PANEL_BTN_H             17

#define SHUTDOWN_ARM_TIMEOUT_MS UINT64_C(3000)

typedef struct SdlConsoleState {
    Xl1200Console *owner;
    SDL_Window    *window;
    SDL_Renderer  *renderer;
    SDL_Texture   *texture;
    uint32_t      *pixels;
    uint32_t       width;
    uint32_t       height;
    uint32_t       vram_h;
    bool           has_presented;
    uint64_t       prev_panel_sig;
    uint8_t        captured_buttons;
    bool           rctrl_down;
    bool           rctrl_chorded;
} SdlConsoleState;

/* Main-thread-only active SDL handle so unlocked sdl_console_flush_present() never races with board snapshot copies */
static SdlConsoleState *g_sdl_active_state = NULL;

typedef struct VideoStatusSnap {
    bool           has_board;
    uint32_t       leds;
    bool           scsi_targets_attached[8];
    uint8_t        scsi_disk_count;
    bool           disk_any_ovl;
    bool           disk_any_rw;
    bool           has_cdrom;
    bool           has_tape;
    EthBackendKind eth_backend;
    bool           t0_overlay;
    bool           t0_ro;
    uint64_t       scsi_act;
    bool           scsi_wr;
    uint64_t       eth_rx;
    uint64_t       eth_tx;
    uint64_t       eth_cd;
} VideoStatusSnap;

typedef struct VideoLedHoldState {
    uint64_t last_scsi_activity;
    uint8_t  scsi_led_hold;
    uint64_t last_eth_tx;
    uint64_t last_eth_rx;
    uint64_t last_eth_cd;
    uint8_t  eth_tx_hold;
    uint8_t  eth_rx_hold;
    uint8_t  eth_cd_hold;
} VideoLedHoldState;

/* ========================================================================== *
 * Viewport Resolution (Overscan Trim vs Full 1152x896)                       *
 * ========================================================================== */

static void resolve_viewport(const Xl1200Console *con,
                             uint32_t *out_vx, uint32_t *out_vy,
                             uint32_t *out_vw, uint32_t *out_vh) {
    uint32_t full_w = (con && con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t full_h = (con && con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t vx = 0U;
    uint32_t vy = 0U;
    uint32_t vw = full_w;
    uint32_t vh = full_h;

    if (con && con->overscan_trim) {
        if (con->view_w == 0U && con->view_h == 0U && con->view_x == 0U && con->view_y == 0U) {
            vx = XL1200_OVERSCAN_TRIM_X;
            vy = XL1200_OVERSCAN_TRIM_Y;
            vw = XL1200_OVERSCAN_TRIM_W;
            vh = XL1200_OVERSCAN_TRIM_H;
        } else {
            vx = con->view_x;
            vy = con->view_y;
            vw = (con->view_w != 0U) ? con->view_w : XL1200_OVERSCAN_TRIM_W;
            vh = (con->view_h != 0U) ? con->view_h : XL1200_OVERSCAN_TRIM_H;
        }
        if (vx >= full_w) {
            vx = 0U;
        }
        if (vy >= full_h) {
            vy = 0U;
        }
        if (vx + vw > full_w) {
            vw = full_w - vx;
        }
        if (vy + vh > full_h) {
            vh = full_h - vy;
        }
    }

    if (out_vx) {
        *out_vx = vx;
    }
    if (out_vy) {
        *out_vy = vy;
    }
    if (out_vw) {
        *out_vw = vw;
    }
    if (out_vh) {
        *out_vh = vh;
    }
}

/* ========================================================================== *
 * Built-In 5x7 Bitmap Font (zero external font dependencies)                 *
 * ========================================================================== */

static const uint8_t *font5x7_glyph(char c) {
    static const uint8_t g_space[7]    = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t g_plus[7]     = {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00};
    static const uint8_t g_minus[7]    = {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    static const uint8_t g_colon[7]    = {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00};
    static const uint8_t g_slash[7]    = {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10};
    static const uint8_t g_dot[7]      = {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06};
    static const uint8_t g_under[7]    = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
    static const uint8_t g_lx[7]       = {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11};
    static const uint8_t g_question[7] = {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04};

    static const uint8_t g_digits[10][7] = {
        {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 0 */
        {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 1 */
        {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, /* 2 */
        {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}, /* 3 */
        {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 4 */
        {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, /* 5 */
        {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 6 */
        {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 7 */
        {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 8 */
        {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}  /* 9 */
    };

    static const uint8_t g_upper[26][7] = {
        {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* A */
        {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */
        {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
        {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}, /* D */
        {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
        {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */
        {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, /* G */
        {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */
        {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* I */
        {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}, /* J */
        {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
        {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */
        {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
        {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, /* N */
        {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
        {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */
        {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
        {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */
        {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
        {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */
        {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
        {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */
        {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}, /* W */
        {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */
        {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, /* Y */
        {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}  /* Z */
    };

    if (c >= '0' && c <= '9') {
        return g_digits[c - '0'];
    }
    if (c >= 'A' && c <= 'Z') {
        return g_upper[c - 'A'];
    }
    if (c == 'x') {
        return g_lx;
    }
    if (c >= 'a' && c <= 'z') {
        return g_upper[c - 'a'];
    }
    switch (c) {
    case '+': return g_plus;
    case '-': return g_minus;
    case ':': return g_colon;
    case '/': return g_slash;
    case '.': return g_dot;
    case '_': return g_under;
    case '?': return g_question;
    default:  return g_space;
    }
}

static void put_px(uint32_t *dst, uint32_t w, uint32_t h, int32_t x, int32_t y, uint32_t color) {
    if (x >= 0 && y >= 0 && (uint32_t)x < w && (uint32_t)y < h) {
        dst[(size_t)y * (size_t)w + (size_t)x] = color;
    }
}

static void draw_rect(uint32_t *dst, uint32_t w, uint32_t h,
                      int32_t x, int32_t y, int32_t rw, int32_t rh, uint32_t color) {
    for (int32_t dy = 0; dy < rh; dy++) {
        for (int32_t dx = 0; dx < rw; dx++) {
            put_px(dst, w, h, x + dx, y + dy, color);
        }
    }
}

static void draw_rect_outline(uint32_t *dst, uint32_t w, uint32_t h,
                              int32_t x, int32_t y, int32_t rw, int32_t rh, uint32_t color) {
    if (rw <= 0 || rh <= 0) {
        return;
    }
    for (int32_t dx = 0; dx < rw; dx++) {
        put_px(dst, w, h, x + dx, y, color);
        put_px(dst, w, h, x + dx, y + rh - 1, color);
    }
    for (int32_t dy = 0; dy < rh; dy++) {
        put_px(dst, w, h, x, y + dy, color);
        put_px(dst, w, h, x + rw - 1, y + dy, color);
    }
}

static uint32_t text5x7_width(const char *text) {
    size_t len = text ? strlen(text) : 0U;
    if (len == 0U) {
        return 0U;
    }
    return (uint32_t)(len * 6U - 1U);
}

static void draw_text5x7(uint32_t *dst, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, const char *text, uint32_t color) {
    if (!text) {
        return;
    }
    int32_t cur_x = x;
    for (const char *p = text; *p != '\0'; p++) {
        const uint8_t *glyph = font5x7_glyph(*p);
        for (int32_t row = 0; row < 7; row++) {
            uint8_t bits = glyph[row];
            for (int32_t col = 0; col < 5; col++) {
                if ((bits & (1U << (4 - col))) != 0U) {
                    put_px(dst, w, h, cur_x + col, y + row, color);
                }
            }
        }
        cur_x += 6;
    }
}

/*
 * Draw a crisp circular hardware LED dot centered at (cx, cy):
 *   - r=5 subtle dark housing rim (dx^2 + dy^2 <= 25)
 *   - r=4 LED lens fill (dx^2 + dy^2 <= 16) in exact lit/off color
 *   - small specular highlight offset at (cx-2, cy-2) / (cx-1, cy-2) when lit
 *     so the exact center pixel (cx, cy) always preserves the pure LED color.
 */
static void draw_led_dot(uint32_t *dst, uint32_t w, uint32_t h,
                         int32_t cx, int32_t cy,
                         bool lit, uint32_t on_color, uint32_t off_color, uint32_t spec_color) {
    uint32_t body = lit ? on_color : off_color;
    for (int32_t dy = -5; dy <= 5; dy++) {
        for (int32_t dx = -5; dx <= 5; dx++) {
            int32_t d2 = dx * dx + dy * dy;
            if (d2 <= 16) {
                put_px(dst, w, h, cx + dx, cy + dy, body);
            } else if (d2 <= 25) {
                put_px(dst, w, h, cx + dx, cy + dy, BAR_LED_RIM_COLOR);
            }
        }
    }
    if (lit) {
        put_px(dst, w, h, cx - 2, cy - 2, spec_color);
        put_px(dst, w, h, cx - 1, cy - 2, spec_color);
        put_px(dst, w, h, cx - 2, cy - 1, spec_color);
    }
}

static void draw_pill(uint32_t *dst, uint32_t w, uint32_t h,
                      int32_t pill_x, int32_t bar_y, int32_t pill_w,
                      const char *label, uint32_t fill_color,
                      uint32_t border_color, uint32_t text_color) {
    int32_t pill_h = PANEL_BTN_H;
    int32_t pill_y = bar_y + PANEL_BTN_Y_OFF;
    int32_t tw = (int32_t)text5x7_width(label);
    int32_t tx = pill_x + (pill_w - tw) / 2;

    draw_rect(dst, w, h, pill_x + 1, pill_y + 1, pill_w - 2, pill_h - 2, fill_color);
    draw_rect_outline(dst, w, h, pill_x, pill_y, pill_w, pill_h, border_color);
    /* Soften the 4 outer corners to give a clean rounded-pill silhouette. */
    put_px(dst, w, h, pill_x, pill_y, BAR_BG_COLOR);
    put_px(dst, w, h, pill_x + pill_w - 1, pill_y, BAR_BG_COLOR);
    put_px(dst, w, h, pill_x, pill_y + pill_h - 1, BAR_BG_COLOR);
    put_px(dst, w, h, pill_x + pill_w - 1, pill_y + pill_h - 1, BAR_BG_COLOR);

    draw_text5x7(dst, w, h, tx, bar_y + 11, label, text_color);
}

static int32_t draw_badge_right(uint32_t *dst, uint32_t w, uint32_t h,
                                int32_t right_x, int32_t bar_y,
                                const char *label, uint32_t fill_color,
                                uint32_t border_color, uint32_t text_color) {
    int32_t tw = (int32_t)text5x7_width(label);
    int32_t pill_w = tw + 12;
    int32_t pill_x = right_x - pill_w;
    draw_pill(dst, w, h, pill_x, bar_y, pill_w, label, fill_color, border_color, text_color);
    return pill_x - 8;
}

static bool update_activity_hold(uint64_t current_count, uint64_t *last_count, uint8_t *hold) {
    if (current_count != *last_count) {
        *last_count = current_count;
        *hold = 6U;
    } else if (*hold > 0U) {
        (*hold)--;
    }
    return (*hold > 0U);
}

static void capture_status_snap(const IvoryMem *mem, VideoStatusSnap *out) {
    memset(out, 0, sizeof(*out));
    const MerlinBoard *board = mem ? mem->board : NULL;
    if (!board) {
        return;
    }
    out->has_board = true;
    out->leds = board->leds;
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS && i < 8U; i++) {
        const ScsiDiskTarget *t = &board->scsi.targets[i];
        out->scsi_targets_attached[i] = t->attached;
        if (!t->attached) {
            continue;
        }
        if (t->kind == SCSI_DEV_TAPE) {
            out->has_tape = true;
        } else if (t->kind == SCSI_DEV_CDROM || (i == 4U && t->kind == SCSI_DEV_NONE)) {
            out->has_cdrom = true;
        } else {
            out->scsi_disk_count++;
            if (t->overlay_enabled) {
                out->disk_any_ovl = true;
            } else if (!t->read_only) {
                out->disk_any_rw = true;
            }
        }
    }
    out->eth_backend = board->eth.backend;
    out->t0_overlay = board->scsi.targets[0].overlay_enabled;
    out->t0_ro = board->scsi.targets[0].read_only;
    out->scsi_act = board->scsi.activity_count;
    out->scsi_wr = board->scsi.last_was_write;
    out->eth_rx = board->eth.rx_packets;
    out->eth_tx = board->eth.tx_packets;
    out->eth_cd = board->eth.cd_events;
}

static void render_status_bar_snap(bool cpu_halted, bool cpu_paused,
                                   bool shutdown_armed, bool mouse_captured,
                                   const VideoStatusSnap *snap,
                                   VideoLedHoldState *holds,
                                   uint32_t *dst, uint32_t w, uint32_t total_h,
                                   uint32_t bar_y) {
    uint32_t leds = (snap && snap->has_board) ? snap->leds : 0U;

    /* Background and top bezel border */
    draw_rect(dst, w, total_h, 0, (int32_t)bar_y, (int32_t)w, 1, BAR_TOP_BORDER_COLOR);
    draw_rect(dst, w, total_h, 0, (int32_t)bar_y + 1, (int32_t)w,
              (int32_t)XL1200_STATUS_BAR_HEIGHT - 1, BAR_BG_COLOR);

    int32_t cy = (int32_t)bar_y + 14;
    int32_t ty = (int32_t)bar_y + 11;

    /* Section 1: PANEL (Fig. 98) — PWR LED + clickable NMI / RST buttons */
    draw_text5x7(dst, w, total_h, 14, ty, "PANEL", BAR_HEADER_COLOR);
    draw_led_dot(dst, w, total_h, 58, cy, true,
                 LED_GREEN_ON, LED_GREEN_OFF, LED_GREEN_SPECULAR);
    draw_text5x7(dst, w, total_h, 68, ty, "PWR", BAR_LABEL_COLOR);
    draw_pill(dst, w, total_h, PANEL_BTN_NMI_X, (int32_t)bar_y, PANEL_BTN_W,
              "NMI", PANEL_BTN_BG, PANEL_BTN_NMI_BORDER, PANEL_BTN_NMI_TEXT);
    draw_pill(dst, w, total_h, PANEL_BTN_RST_X, (int32_t)bar_y, PANEL_BTN_W,
              "RST", PANEL_BTN_BG, PANEL_BTN_RST_BORDER, PANEL_BTN_RST_TEXT);
    draw_rect(dst, w, total_h, 166, (int32_t)bar_y + 5, 1, 18, BAR_DIVIDER_COLOR);

    /* Section 2: MAIN BOARD (Fig. 99, board->leds <3:0> at 0x0A000000) */
    draw_text5x7(dst, w, total_h, 180, ty, "MAIN", BAR_HEADER_COLOR);

    bool led_fault = (leds & UINT32_C(0x08)) != 0U;
    bool led_run   = (leds & UINT32_C(0x04)) != 0U;
    bool led_u1    = (leds & UINT32_C(0x02)) != 0U;
    bool led_u0    = (leds & UINT32_C(0x01)) != 0U;

    draw_led_dot(dst, w, total_h, 218, cy, led_fault,
                 LED_RED_ON, LED_RED_OFF, LED_RED_SPECULAR);
    draw_text5x7(dst, w, total_h, 228, ty, "FAULT", BAR_LABEL_COLOR);

    draw_led_dot(dst, w, total_h, 274, cy, led_run,
                 LED_GREEN_ON, LED_GREEN_OFF, LED_GREEN_SPECULAR);
    draw_text5x7(dst, w, total_h, 284, ty, "RUN", BAR_LABEL_COLOR);

    draw_led_dot(dst, w, total_h, 318, cy, led_u1,
                 LED_YELLOW_ON, LED_YELLOW_OFF, LED_YELLOW_SPECULAR);
    draw_text5x7(dst, w, total_h, 328, ty, "U1", BAR_LABEL_COLOR);

    draw_led_dot(dst, w, total_h, 356, cy, led_u0,
                 LED_YELLOW_ON, LED_YELLOW_OFF, LED_YELLOW_SPECULAR);
    draw_text5x7(dst, w, total_h, 366, ty, "U0", BAR_LABEL_COLOR);

    draw_rect(dst, w, total_h, 392, (int32_t)bar_y + 5, 1, 18, BAR_DIVIDER_COLOR);

    /* Section 3: I/O BOARD (Fig. 100) — +12V, live Ethernet RCV/CD/XMT, SCSI */
    draw_text5x7(dst, w, total_h, 406, ty, "I/O", BAR_HEADER_COLOR);

    draw_led_dot(dst, w, total_h, 438, cy, true,
                 LED_GREEN_ON, LED_GREEN_OFF, LED_GREEN_SPECULAR);
    draw_text5x7(dst, w, total_h, 448, ty, "+12V", BAR_LABEL_COLOR);

    bool eth_rx_active = false;
    bool eth_cd_active = false;
    bool eth_tx_active = false;
    bool scsi_active = false;
    bool scsi_write = false;
    if (snap && snap->has_board && holds) {
        eth_rx_active = update_activity_hold(snap->eth_rx,
                                             &holds->last_eth_rx, &holds->eth_rx_hold);
        eth_cd_active = update_activity_hold(snap->eth_cd,
                                             &holds->last_eth_cd, &holds->eth_cd_hold);
        eth_tx_active = update_activity_hold(snap->eth_tx,
                                             &holds->last_eth_tx, &holds->eth_tx_hold);
        scsi_active = update_activity_hold(snap->scsi_act,
                                           &holds->last_scsi_activity, &holds->scsi_led_hold);
        scsi_write = snap->scsi_wr;
    }

    draw_led_dot(dst, w, total_h, 488, cy, eth_rx_active,
                 LED_AMBER_ON, LED_AMBER_OFF, LED_AMBER_SPECULAR);
    draw_text5x7(dst, w, total_h, 498, ty, "RCV", BAR_LABEL_COLOR);

    draw_led_dot(dst, w, total_h, 532, cy, eth_cd_active,
                 LED_RED_ON, LED_RED_OFF, LED_RED_SPECULAR);
    draw_text5x7(dst, w, total_h, 542, ty, "CD", BAR_LABEL_COLOR);

    draw_led_dot(dst, w, total_h, 570, cy, eth_tx_active,
                 LED_AMBER_ON, LED_AMBER_OFF, LED_AMBER_SPECULAR);
    draw_text5x7(dst, w, total_h, 580, ty, "XMT", BAR_LABEL_COLOR);

    uint32_t scsi_color = scsi_active
                              ? (scsi_write ? LED_AMBER_WRITE : LED_AMBER_ON)
                              : LED_SCSI_TERM_GREEN;
    uint32_t scsi_spec = scsi_active ? LED_AMBER_SPECULAR : LED_SCSI_TERM_SPECULAR;
    draw_led_dot(dst, w, total_h, 614, cy, true, scsi_color, LED_GREEN_OFF, scsi_spec);
    draw_text5x7(dst, w, total_h, 624, ty, "SCSI", BAR_LABEL_COLOR);

    draw_rect(dst, w, total_h, 662, (int32_t)bar_y + 5, 1, 18, BAR_DIVIDER_COLOR);

    /* Section 4: Interactive Host Controls — PAUSE/RESUME + Two-Click OFF/SURE? */
    if (cpu_paused) {
        draw_pill(dst, w, total_h, PANEL_BTN_PAUSE_X, (int32_t)bar_y, PANEL_BTN_PAUSE_W,
                  "RESUME", BADGE_AMBER, BADGE_AMBER, BADGE_TEXT_DARK);
    } else {
        draw_pill(dst, w, total_h, PANEL_BTN_PAUSE_X, (int32_t)bar_y, PANEL_BTN_PAUSE_W,
                  "PAUSE", PANEL_BTN_BG, BADGE_CYAN, BADGE_CYAN);
    }

    if (shutdown_armed) {
        draw_pill(dst, w, total_h, PANEL_BTN_OFF_X, (int32_t)bar_y, PANEL_BTN_OFF_W,
                  "SURE?", BADGE_HALT_RED, BADGE_HALT_RED, ARGB_WHITE);
    } else {
        draw_pill(dst, w, total_h, PANEL_BTN_OFF_X, (int32_t)bar_y, PANEL_BTN_OFF_W,
                  "OFF", PANEL_BTN_BG, PANEL_BTN_RST_BORDER, PANEL_BTN_RST_TEXT);
    }

    /* Right-aligned compact hardware badges (drawn right-to-left) */
    int32_t right_x = (int32_t)w - 14;

    if (cpu_halted) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "HALT", BADGE_HALT_RED, BADGE_HALT_RED, ARGB_WHITE);
    } else if (cpu_paused) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "PAUSED", BADGE_AMBER, BADGE_AMBER, BADGE_TEXT_DARK);
    }

    char led_buf[16];
    snprintf(led_buf, sizeof(led_buf), "LED:0x%X", (unsigned)(leds & 0x0FU));
    right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                               led_buf, BADGE_BG_DARK, BAR_TOP_BORDER_COLOR, BADGE_TEXT_LIGHT);

    if (snap && snap->has_board && snap->eth_backend != ETH_BACKEND_NONE) {
        const char *net_lbl = (snap->eth_backend == ETH_BACKEND_USER) ? "NET:USR"
                            : (snap->eth_backend == ETH_BACKEND_TAP)  ? "NET:TAP"
                                                                      : "NET:PKT";
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   net_lbl, BADGE_BG_DARK, BADGE_CYAN, BADGE_CYAN);
    }

    if (snap && snap->has_board && snap->has_tape) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "TAPE", BADGE_BG_DARK, BADGE_AMBER, BADGE_AMBER);
    }

    if (snap && snap->has_board && snap->has_cdrom) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "CD", BADGE_CD_GREEN, BADGE_CD_GREEN, BADGE_TEXT_DARK);
    }

    if (snap && snap->has_board && snap->scsi_disk_count > 0U) {
        char disk_lbl[16];
        uint32_t col = snap->disk_any_ovl ? BADGE_CYAN
                     : snap->disk_any_rw  ? BADGE_AMBER
                                          : BADGE_MUTED;
        if (snap->scsi_disk_count > 1U) {
            snprintf(disk_lbl, sizeof(disk_lbl), "%uxDISK", (unsigned)snap->scsi_disk_count);
        } else if (snap->disk_any_ovl) {
            snprintf(disk_lbl, sizeof(disk_lbl), "DISK:OVL");
        } else if (snap->disk_any_rw) {
            snprintf(disk_lbl, sizeof(disk_lbl), "DISK:RW");
        } else {
            snprintf(disk_lbl, sizeof(disk_lbl), "DISK:RO");
        }
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   disk_lbl, BADGE_BG_DARK, col, col);
    }

    if (mouse_captured) {
        (void)draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                               "CAP", BADGE_BG_DARK, BADGE_CYAN, BADGE_CYAN);
    }
}

static void render_status_bar(Xl1200Console *con, const IvoryMem *mem,
                              uint32_t *dst, uint32_t w, uint32_t total_h,
                              uint32_t bar_y) {
    VideoStatusSnap snap;
    capture_status_snap(mem, &snap);

    VideoLedHoldState holds;
    holds.last_scsi_activity = con->last_scsi_activity;
    holds.scsi_led_hold = con->scsi_led_hold;
    holds.last_eth_tx = con->last_eth_tx;
    holds.last_eth_rx = con->last_eth_rx;
    holds.last_eth_cd = con->last_eth_cd;
    holds.eth_tx_hold = con->eth_tx_hold;
    holds.eth_rx_hold = con->eth_rx_hold;
    holds.eth_cd_hold = con->eth_cd_hold;

    render_status_bar_snap(con->cpu_halted, con->cpu_paused,
                           con->shutdown_armed, con->mouse_captured,
                           &snap, &holds, dst, w, total_h, bar_y);

    con->last_scsi_activity = holds.last_scsi_activity;
    con->scsi_led_hold = holds.scsi_led_hold;
    con->last_eth_tx = holds.last_eth_tx;
    con->last_eth_rx = holds.last_eth_rx;
    con->last_eth_cd = holds.last_eth_cd;
    con->eth_tx_hold = holds.eth_tx_hold;
    con->eth_rx_hold = holds.eth_rx_hold;
    con->eth_cd_hold = holds.eth_cd_hold;
}

/* ========================================================================== *
 * SDL3 Scancode & Mouse Mapping                                              *
 * ========================================================================== */

/*
 * Map SDL3 physical scancodes onto authentic Symbolics SLB 7-bit key numbers
 * (sys/console.lisp:1137-1226, *symbolics-keyboard-mapping*, octal 000..0127).
 * Unified layout supports both ASUS ROG Zephyrus G14 and Topre Realforce 104UG-HiPro
 * without relying on WM-intercepted LGUI/RGUI (Win) or PRINTSCREEN keys.
 * Returns -1 if the scancode has no Symbolics mapping.
 */
int sdl_console_scancode_to_symbolics_key(uint32_t sdl_scancode) {
    switch ((SDL_Scancode)sdl_scancode) {
    case SDL_SCANCODE_A:              return 0051;
    case SDL_SCANCODE_B:              return 0022;
    case SDL_SCANCODE_C:              return 0021;
    case SDL_SCANCODE_D:              return 0052;
    case SDL_SCANCODE_E:              return 0072;
    case SDL_SCANCODE_F:              return 0042;
    case SDL_SCANCODE_G:              return 0053;
    case SDL_SCANCODE_H:              return 0043;
    case SDL_SCANCODE_I:              return 0064;
    case SDL_SCANCODE_J:              return 0054;
    case SDL_SCANCODE_K:              return 0044;
    case SDL_SCANCODE_L:              return 0055;
    case SDL_SCANCODE_M:              return 0023;
    case SDL_SCANCODE_N:              return 0033;
    case SDL_SCANCODE_O:              return 0075;
    case SDL_SCANCODE_P:              return 0065;
    case SDL_SCANCODE_Q:              return 0071;
    case SDL_SCANCODE_R:              return 0062;
    case SDL_SCANCODE_S:              return 0041;
    case SDL_SCANCODE_T:              return 0073;
    case SDL_SCANCODE_U:              return 0074;
    case SDL_SCANCODE_V:              return 0032;
    case SDL_SCANCODE_W:              return 0061;
    case SDL_SCANCODE_X:              return 0031;
    case SDL_SCANCODE_Y:              return 0063;
    case SDL_SCANCODE_Z:              return 0020;

    case SDL_SCANCODE_1:              return 0110;
    case SDL_SCANCODE_2:              return 0101;
    case SDL_SCANCODE_3:              return 0111;
    case SDL_SCANCODE_4:              return 0102;
    case SDL_SCANCODE_5:              return 0112;
    case SDL_SCANCODE_6:              return 0103;
    case SDL_SCANCODE_7:              return 0113;
    case SDL_SCANCODE_8:              return 0104;
    case SDL_SCANCODE_9:              return 0114;
    case SDL_SCANCODE_0:              return 0105;

    case SDL_SCANCODE_RETURN:         return 0046; /* Return */
    case SDL_SCANCODE_ESCAPE:         return 0120; /* Escape */
    case SDL_SCANCODE_BACKSPACE:      return 0040; /* Rubout */
    case SDL_SCANCODE_TAB:            return 0070; /* Tab */
    case SDL_SCANCODE_SPACE:          return 0014; /* Space */
    case SDL_SCANCODE_MINUS:          return 0115; /* - / _ */
    case SDL_SCANCODE_EQUALS:         return 0106; /* = / + */
    case SDL_SCANCODE_LEFTBRACKET:    return 0076; /* ( / [ */
    case SDL_SCANCODE_RIGHTBRACKET:   return 0066; /* ) / ] */
    case SDL_SCANCODE_BACKSLASH:      return 0107; /* \ / { */
    case SDL_SCANCODE_NONUSBACKSLASH: return 0117; /* | / } (ISO extra key) */
    case SDL_SCANCODE_SEMICOLON:      return 0045; /* ; / : */
    case SDL_SCANCODE_APOSTROPHE:     return 0056; /* ' / " */
    case SDL_SCANCODE_GRAVE:          return 0116; /* ` / ~ */
    case SDL_SCANCODE_COMMA:          return 0034; /* , / < */
    case SDL_SCANCODE_PERIOD:         return 0024; /* . / > */
    case SDL_SCANCODE_SLASH:          return 0035; /* / / ? */

    /* Modifiers & Locks (RAlt=Right-Super, RCtrl=Right-Hyper avoid WM Win/PrtSc) */
    case SDL_SCANCODE_CAPSLOCK:       return 0001; /* Caps-Lock */
    case SDL_SCANCODE_LSHIFT:         return 0030; /* Left-Shift */
    case SDL_SCANCODE_RSHIFT:         return 0025; /* Right-Shift */
    case SDL_SCANCODE_LCTRL:          return 0013; /* Left-Control */
    case SDL_SCANCODE_RCTRL:          return 0016; /* Right-Hyper (solo-tap ungrabs mouse) */
    case SDL_SCANCODE_LALT:           return 0003; /* Left-Meta */
    case SDL_SCANCODE_RALT:           return 0005; /* Right-Super */
    case SDL_SCANCODE_LGUI:           return 0012; /* Left-Super (fallback if WM lets through) */
    case SDL_SCANCODE_RGUI:           return 0005; /* Right-Super (fallback if WM lets through) */
    case SDL_SCANCODE_APPLICATION:    return 0036; /* Menu -> Right-Symbol */

    /* Nav cluster & Arrows (works on both Zephyrus G14 and Realforce 104UG-HiPro) */
    case SDL_SCANCODE_INSERT:         return 0117; /* | / } */
    case SDL_SCANCODE_DELETE:         return 0077; /* Backspace (overstrike) */
    case SDL_SCANCODE_HOME:           return 0057; /* Line (Fn+Left on G14) */
    case SDL_SCANCODE_END:            return 0017; /* End (Fn+Right on G14) */
    case SDL_SCANCODE_PAGEUP:         return 0067; /* Page (Fn+Up on G14) */
    case SDL_SCANCODE_PAGEDOWN:       return 0006; /* Scroll (Fn+Down on G14) */
    case SDL_SCANCODE_LEFT:           return 0011; /* Left-Symbol */
    case SDL_SCANCODE_RIGHT:          return 0117; /* | / } */
    case SDL_SCANCODE_UP:             return 0007; /* Mode-Lock */
    case SDL_SCANCODE_DOWN:           return 0026; /* Repeat */
    case SDL_SCANCODE_SCROLLLOCK:     return 0007; /* Mode-Lock */
    case SDL_SCANCODE_PAUSE:          return 0026; /* Repeat */

    /* Function row F1..F12 (+ F13..F15 optional aliases for Square/Circle/Triangle) */
    case SDL_SCANCODE_F1:             return 0010; /* Select */
    case SDL_SCANCODE_F2:             return 0060; /* Function */
    case SDL_SCANCODE_F3:             return 0050; /* Network */
    case SDL_SCANCODE_F4:             return 0000; /* Local */
    case SDL_SCANCODE_F5:             return 0127; /* Resume */
    case SDL_SCANCODE_F6:             return 0027; /* Abort */
    case SDL_SCANCODE_F7:             return 0126; /* Suspend */
    case SDL_SCANCODE_F8:             return 0037; /* Help */
    case SDL_SCANCODE_F9:             return 0047; /* Complete */
    case SDL_SCANCODE_F10:            return 0017; /* End */
    case SDL_SCANCODE_F11:            return 0125; /* Clear-Input */
    case SDL_SCANCODE_F12:            return 0121; /* Refresh */
    case SDL_SCANCODE_F13:            return 0122; /* Square */
    case SDL_SCANCODE_F14:            return 0123; /* Circle */
    case SDL_SCANCODE_F15:            return 0124; /* Triangle */

    /* Full-size Numpad (Realforce 104UG-HiPro): complete L/R modifiers, shapes & ':' */
    case SDL_SCANCODE_KP_DIVIDE:      return 0117; /* | / } */
    case SDL_SCANCODE_KP_MULTIPLY:    return 0100; /* Dedicated ':' key */
    case SDL_SCANCODE_KP_MINUS:       return 0125; /* Clear-Input */
    case SDL_SCANCODE_KP_PLUS:        return 0026; /* Repeat */
    case SDL_SCANCODE_KP_ENTER:       return 0057; /* Line */
    case SDL_SCANCODE_KP_0:           return 0014; /* Space */
    case SDL_SCANCODE_KP_PERIOD:      return 0077; /* Backspace */
    case SDL_SCANCODE_KP_1:           return 0122; /* Square */
    case SDL_SCANCODE_KP_2:           return 0123; /* Circle */
    case SDL_SCANCODE_KP_3:           return 0124; /* Triangle */
    case SDL_SCANCODE_KP_4:           return 0002; /* Left-Hyper */
    case SDL_SCANCODE_KP_5:           return 0012; /* Left-Super */
    case SDL_SCANCODE_KP_6:           return 0015; /* Right-Meta */
    case SDL_SCANCODE_KP_7:           return 0011; /* Left-Symbol */
    case SDL_SCANCODE_KP_8:           return 0036; /* Right-Symbol */
    case SDL_SCANCODE_KP_9:           return 0004; /* Right-Control */

    default:                          return -1;
    }
}

static uint8_t sdl_mouse_mask_to_buttons(SDL_MouseButtonFlags state) {
    uint8_t buttons = 0U;
    if ((state & SDL_BUTTON_LMASK) != 0U) {
        buttons |= 0x01U;
    }
    if ((state & SDL_BUTTON_MMASK) != 0U) {
        buttons |= 0x02U;
    }
    if ((state & SDL_BUTTON_RMASK) != 0U) {
        buttons |= 0x04U;
    }
    return buttons;
}

/* ========================================================================== *
 * Pure Framebuffer Composition (Zero SDL Calls)                              *
 * ========================================================================== */

static void blit_vram_region_u32(const uint32_t *vram_bits, uint32_t vram_words,
                                 uint32_t video_ctrl, uint32_t full_w, uint32_t full_h,
                                 uint32_t words_per_line, uint32_t src_x, uint32_t src_y,
                                 uint32_t *dst_argb, uint32_t width, uint32_t blit_h) {
    bool enabled = (video_ctrl & VIDEO_CTRL_ENABLE) != 0U;
    bool black_mode = (video_ctrl & VIDEO_CTRL_BLACK_MODE) != 0U;
    bool bow_mode = (video_ctrl & VIDEO_CTRL_BOW_MODE) == 0U; /* 0 = Black-on-White */

    if (!enabled || black_mode || !vram_bits) {
        size_t total_px = (size_t)width * (size_t)blit_h;
        for (size_t i = 0U; i < total_px; i++) {
            dst_argb[i] = ARGB_BLACK;
        }
        return;
    }

    uint32_t fg = bow_mode ? ARGB_BLACK : ARGB_WHITE;
    uint32_t bg = bow_mode ? ARGB_WHITE : ARGB_BLACK;

    for (uint32_t y = 0U; y < blit_h; y++) {
        uint32_t *dst_row = &dst_argb[(size_t)y * (size_t)width];
        uint32_t vram_y = src_y + y;
        if (vram_y >= full_h) {
            for (uint32_t x = 0U; x < width; x++) {
                dst_row[x] = bg;
            }
            continue;
        }

        size_t row_word_base = (size_t)vram_y * (size_t)words_per_line;
        uint32_t x = 0U;
        while (x < width) {
            uint32_t vram_x = src_x + x;
            if (vram_x >= full_w) {
                dst_row[x++] = bg;
                continue;
            }
            uint32_t wx = vram_x >> 5;
            uint32_t start_bit = vram_x & 31U;
            size_t word_idx = row_word_base + (size_t)wx;
            uint32_t bits = (word_idx < (size_t)vram_words) ? vram_bits[word_idx] : 0U;

            uint32_t rem_word = 32U - start_bit;
            uint32_t rem_dst = width - x;
            uint32_t rem_src = full_w - vram_x;
            uint32_t run = rem_word;
            if (rem_dst < run) {
                run = rem_dst;
            }
            if (rem_src < run) {
                run = rem_src;
            }

            uint32_t shifted = bits >> start_bit;
            for (uint32_t b = 0U; b < run; b++) {
                dst_row[x + b] = ((shifted & 1U) != 0U) ? fg : bg;
                shifted >>= 1;
            }
            x += run;
        }
    }
}

void sdl_console_compose_frame(Xl1200Console *con, const IvoryMem *mem,
                               uint32_t *dst_argb, uint32_t width,
                               uint32_t total_height) {
    if (!con || !dst_argb || width == 0U || total_height == 0U) {
        return;
    }

    uint32_t full_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t full_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t words_per_line = (con->words_per_line != 0U)
                                  ? con->words_per_line
                                  : XL1200_VRAM_STRIDE_WORDS;

    uint32_t vx = 0U;
    uint32_t vy = 0U;
    uint32_t vw = full_w;
    uint32_t vh = full_h;
    resolve_viewport(con, &vx, &vy, &vw, &vh);

    bool use_trim = (con->overscan_trim && width < full_w);
    uint32_t src_x = use_trim ? vx : 0U;
    uint32_t src_y = use_trim ? vy : 0U;
    uint32_t vram_h = use_trim ? vh : full_h;
    uint32_t blit_h = (total_height < vram_h) ? total_height : vram_h;

    bool enabled = (con->video_ctrl & VIDEO_CTRL_ENABLE) != 0U;
    bool black_mode = (con->video_ctrl & VIDEO_CTRL_BLACK_MODE) != 0U;
    bool bow_mode = (con->video_ctrl & VIDEO_CTRL_BOW_MODE) == 0U; /* 0 = Black-on-White */

    if (!enabled || black_mode || !mem || !mem->vram) {
        size_t total_px = (size_t)width * (size_t)blit_h;
        for (size_t i = 0U; i < total_px; i++) {
            dst_argb[i] = ARGB_BLACK;
        }
    } else {
        uint32_t fg = bow_mode ? ARGB_BLACK : ARGB_WHITE;
        uint32_t bg = bow_mode ? ARGB_WHITE : ARGB_BLACK;

        for (uint32_t y = 0U; y < blit_h; y++) {
            uint32_t *dst_row = &dst_argb[(size_t)y * (size_t)width];
            uint32_t vram_y = src_y + y;
            if (vram_y >= full_h) {
                for (uint32_t x = 0U; x < width; x++) {
                    dst_row[x] = bg;
                }
                continue;
            }

            size_t row_word_base = (size_t)vram_y * (size_t)words_per_line;
            uint32_t x = 0U;
            while (x < width) {
                uint32_t vram_x = src_x + x;
                if (vram_x >= full_w) {
                    dst_row[x++] = bg;
                    continue;
                }
                uint32_t wx = vram_x >> 5;
                uint32_t start_bit = vram_x & 31U;
                size_t word_idx = row_word_base + (size_t)wx;
                uint32_t bits = (word_idx < (size_t)mem->vram_words)
                                    ? (uint32_t)mem->vram[word_idx].q.pointer
                                    : 0U;

                uint32_t rem_word = 32U - start_bit;
                uint32_t rem_dst = width - x;
                uint32_t rem_src = full_w - vram_x;
                uint32_t run = rem_word;
                if (rem_dst < run) {
                    run = rem_dst;
                }
                if (rem_src < run) {
                    run = rem_src;
                }

                /* Bit 0 (LSB) is the leftmost pixel in each 32-bit VRAM word. */
                uint32_t shifted = bits >> start_bit;
                for (uint32_t b = 0U; b < run; b++) {
                    dst_row[x + b] = ((shifted & 1U) != 0U) ? fg : bg;
                    shifted >>= 1;
                }
                x += run;
            }
        }
    }

    if (total_height >= (blit_h + XL1200_STATUS_BAR_HEIGHT)) {
        render_status_bar(con, mem, dst_argb, width, total_height,
                          total_height - XL1200_STATUS_BAR_HEIGHT);
    }
}

/* ========================================================================== *
 * Aspect-Preserving Letterbox Math & Dirty Signature                         *
 * ========================================================================== */

static void compute_letterbox_rect(float area_w, float area_h,
                                   uint32_t fb_w, uint32_t fb_h,
                                   SDL_FRect *out_rect) {
    if (area_w <= 0.0f || area_h <= 0.0f || fb_w == 0U || fb_h == 0U) {
        out_rect->x = 0.0f;
        out_rect->y = 0.0f;
        out_rect->w = (float)fb_w;
        out_rect->h = (float)fb_h;
        return;
    }
    float sx = area_w / (float)fb_w;
    float sy = area_h / (float)fb_h;
    float scale = (sx < sy) ? sx : sy;
    float rw = (float)fb_w * scale;
    float rh = (float)fb_h * scale;
    out_rect->x = (area_w - rw) * 0.5f;
    out_rect->y = (area_h - rh) * 0.5f;
    out_rect->w = rw;
    out_rect->h = rh;
}

static uint64_t compute_panel_sig(const Xl1200Console *con, const IvoryMem *mem) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    const uint64_t prime = UINT64_C(0x00000100000001B3);
    const MerlinBoard *board = mem ? mem->board : NULL;

    uint64_t vals[9];
    vals[0] = (uint64_t)con->video_ctrl |
              ((uint64_t)(con->cpu_halted ? 1U : 0U) << 32) |
              ((uint64_t)(con->cpu_paused ? 1U : 0U) << 33) |
              ((uint64_t)(con->shutdown_armed ? 1U : 0U) << 34) |
              ((uint64_t)(con->mouse_captured ? 1U : 0U) << 35) |
              ((uint64_t)(con->status_bar_enabled ? 1U : 0U) << 36);
    vals[1] = board ? (uint64_t)board->leds : 0U;
    vals[2] = board ? board->scsi.activity_count : 0U;
    vals[3] = board ? (uint64_t)(board->scsi.last_was_write ? 1U : 0U) : 0U;
    vals[4] = board ? board->eth.rx_packets : 0U;
    vals[5] = board ? board->eth.tx_packets : 0U;
    vals[6] = board ? board->eth.cd_events : 0U;
    uint64_t scsi_mask = 0U;
    if (board) {
        for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS && i < 8U; i++) {
            const ScsiDiskTarget *t = &board->scsi.targets[i];
            if (t->attached) {
                uint64_t bits = 0x01U |
                                ((uint64_t)(t->kind & 0x03U) << 1) |
                                (t->overlay_enabled ? UINT64_C(0x08) : 0U) |
                                (t->read_only ? UINT64_C(0x10) : 0U);
                scsi_mask |= (bits << (i * 5U));
            }
        }
        scsi_mask |= ((uint64_t)board->eth.backend << 48);
    }
    vals[7] = scsi_mask;
    vals[8] = (uint64_t)con->scsi_led_hold |
              ((uint64_t)con->eth_rx_hold << 8) |
              ((uint64_t)con->eth_tx_hold << 16) |
              ((uint64_t)con->eth_cd_hold << 24);

    for (size_t i = 0U; i < 9U; i++) {
        h ^= vals[i];
        h *= prime;
    }
    return h;
}

static void release_mouse_capture(SdlConsoleState *state, Xl1200Console *con) {
    if (state) {
        state->captured_buttons = 0U;
    }
    if (!con || !con->mouse_captured) {
        return;
    }
    if (state && state->window) {
        (void)SDL_SetWindowRelativeMouseMode(state->window, false);
    }
    con->mouse_captured = false;
}

static void check_shutdown_arm_timeout(Xl1200Console *con) {
    if (!con || !con->shutdown_armed) {
        return;
    }
    uint64_t now_ms = SDL_GetTicks();
    if (now_ms >= con->shutdown_arm_ms &&
        (now_ms - con->shutdown_arm_ms) >= SHUTDOWN_ARM_TIMEOUT_MS) {
        con->shutdown_armed = false;
    }
}

/* ========================================================================== *
 * SDL3 Window Lifecycle & Event Loop                                         *
 * ========================================================================== */

IvoryStatus sdl_console_open(Xl1200Console *con, const char *title) {
    if (!con) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (con->headless) {
        con->sdl_handle = NULL;
        return IVORY_OK;
    }
    if (con->sdl_handle != NULL) {
        return IVORY_OK;
    }

    uint32_t vw = XL1200_CONSOLE_WIDTH;
    uint32_t vh = XL1200_CONSOLE_HEIGHT;
    resolve_viewport(con, NULL, NULL, &vw, &vh);
    uint32_t total_h = con->status_bar_enabled ? (vh + XL1200_STATUS_BAR_HEIGHT) : vh;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return IVORY_ERR_IO;
    }

    SdlConsoleState *state = (SdlConsoleState *)calloc(1U, sizeof(SdlConsoleState));
    if (!state) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }
    state->width = vw;
    state->height = total_h;
    state->vram_h = vh;
    state->pixels = (uint32_t *)calloc((size_t)vw * (size_t)total_h, sizeof(uint32_t));
    if (!state->pixels) {
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }

    state->window = SDL_CreateWindow(title ? title : "Symbolics XL1200 Console",
                                     (int)vw, (int)total_h, SDL_WINDOW_RESIZABLE);
    if (!state->window) {
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }

    state->renderer = SDL_CreateRenderer(state->window, NULL);
    if (!state->renderer) {
        SDL_DestroyWindow(state->window);
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }

    state->texture = SDL_CreateTexture(state->renderer,
                                       SDL_PIXELFORMAT_ARGB8888,
                                       SDL_TEXTUREACCESS_STREAMING,
                                       (int)vw, (int)total_h);
    if (!state->texture) {
        SDL_DestroyRenderer(state->renderer);
        SDL_DestroyWindow(state->window);
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }
    (void)SDL_SetTextureScaleMode(state->texture, SDL_SCALEMODE_LINEAR);

    state->owner = con;
    con->sdl_handle = state;
    g_sdl_active_state = state;
    con->mouse_captured = false;
    con->shutdown_armed = false;
    __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
    return IVORY_OK;
}

void sdl_console_close(Xl1200Console *con) {
    if (!con || !con->sdl_handle) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    release_mouse_capture(state, con);
    if (g_sdl_active_state == state) {
        g_sdl_active_state = NULL;
    }
    if (state->texture) {
        SDL_DestroyTexture(state->texture);
    }
    if (state->renderer) {
        SDL_DestroyRenderer(state->renderer);
    }
    if (state->window) {
        SDL_DestroyWindow(state->window);
    }
    free(state->pixels);
    free(state);
    con->sdl_handle = NULL;
    con->shutdown_armed = false;

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_Quit();
}

bool sdl_console_prepare_frame(Xl1200Console *con, const IvoryMem *mem) {
    if (!con || con->headless || !con->sdl_handle || !mem || !mem->vram) {
        return false;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    check_shutdown_arm_timeout(con);
    if (con->cpu_paused && con->mouse_captured) {
        release_mouse_capture(state, con);
    }

    bool vram_was_dirty = __atomic_exchange_n(&con->vram_dirty, false, __ATOMIC_ACQ_REL);
    uint64_t panel_sig = compute_panel_sig(con, mem);
    bool hold_active = (con->scsi_led_hold > 0U || con->eth_rx_hold > 0U ||
                        con->eth_tx_hold > 0U || con->eth_cd_hold > 0U);

    if (!state->has_presented || vram_was_dirty || hold_active ||
        panel_sig != state->prev_panel_sig) {
        sdl_console_compose_frame(con, mem, state->pixels, state->width, state->height);
        state->prev_panel_sig = compute_panel_sig(con, mem);
        state->has_presented = true;
        return true;
    }
    return false;
}

void sdl_console_flush_present(Xl1200Console *con, bool texture_dirty) {
    if (!con) {
        return;
    }
    SdlConsoleState *state = g_sdl_active_state;
    if (!state || state->owner != con || !state->renderer || !state->texture) {
        return;
    }

    if (texture_dirty) {
        SDL_UpdateTexture(state->texture, NULL, state->pixels,
                          (int)(state->width * sizeof(uint32_t)));
    }

    int out_w = (int)state->width;
    int out_h = (int)state->height;
    if (!SDL_GetCurrentRenderOutputSize(state->renderer, &out_w, &out_h) ||
        out_w <= 0 || out_h <= 0) {
        out_w = (int)state->width;
        out_h = (int)state->height;
    }

    SDL_FRect dst_rect;
    compute_letterbox_rect((float)out_w, (float)out_h, state->width, state->height, &dst_rect);

    SDL_SetRenderDrawColor(state->renderer, 0, 0, 0, 255);
    SDL_RenderClear(state->renderer);
    SDL_RenderTexture(state->renderer, state->texture, NULL, &dst_rect);
    SDL_RenderPresent(state->renderer);
}

void sdl_console_present(Xl1200Console *con, const IvoryMem *mem) {
    if (!con || con->headless || !con->sdl_handle || !mem || !mem->vram) {
        return;
    }
    bool dirty = sdl_console_prepare_frame(con, mem);
    sdl_console_flush_present(con, dirty);
}

void sdl_console_poll_events(Xl1200Console *con) {
    if (!con || con->headless || !con->sdl_handle) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    check_shutdown_arm_timeout(con);
    if (con->cpu_paused && con->mouse_captured) {
        release_mouse_capture(state, con);
    }

    int win_w = (int)state->width;
    int win_h = (int)state->height;
    if (state->window) {
        int gw = 0;
        int gh = 0;
        if (SDL_GetWindowSize(state->window, &gw, &gh) && gw > 0 && gh > 0) {
            win_w = gw;
            win_h = gh;
        }
    }
    SDL_FRect win_rect;
    compute_letterbox_rect((float)win_w, (float)win_h, state->width, state->height, &win_rect);

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_EVENT_QUIT:
            con->quit_requested = true;
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            state->rctrl_down = false;
            state->rctrl_chorded = false;
            release_mouse_capture(state, con);
            con->shutdown_armed = false;
            break;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            bool is_down = (ev.type == SDL_EVENT_KEY_DOWN);
            if (is_down) {
                if (ev.key.scancode == SDL_SCANCODE_RCTRL) {
                    if (!ev.key.repeat) {
                        state->rctrl_down = true;
                        state->rctrl_chorded = false;
                    }
                } else if (state->rctrl_down) {
                    state->rctrl_chorded = true;
                }
            }

            int keynum = sdl_console_scancode_to_symbolics_key((uint32_t)ev.key.scancode);
            if (keynum >= 0 && con->input_sink.on_key != NULL) {
                uint16_t prefix = is_down ? SLB_PKT_KEY_DOWN : SLB_PKT_KEY_UP;
                con->input_sink.on_key(con->input_sink.ctx, con,
                                       (uint16_t)(prefix | ((uint16_t)keynum & 0x7FU)));
            }

            if (!is_down && ev.key.scancode == SDL_SCANCODE_RCTRL) {
                bool solo = state->rctrl_down && !state->rctrl_chorded;
                state->rctrl_down = false;
                state->rctrl_chorded = false;
                if (solo && con->mouse_captured) {
                    release_mouse_capture(state, con);
                }
            }
            break;
        }

        case SDL_EVENT_MOUSE_MOTION: {
            if (con->mouse_captured) {
                int32_t dx = (int32_t)ev.motion.xrel;
                int32_t dy = (int32_t)ev.motion.yrel;
                uint8_t buttons = sdl_mouse_mask_to_buttons(ev.motion.state);
                state->captured_buttons = buttons;
                if (con->input_sink.on_mouse != NULL) {
                    con->input_sink.on_mouse(con->input_sink.ctx, con, dx, dy, buttons);
                } else {
                    con->mouse_buttons = buttons;
                }
            }
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (con->mouse_captured) {
                if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && state->rctrl_down) {
                    state->rctrl_chorded = true;
                }
                uint8_t bit = 0U;
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    bit = 0x01U;
                } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    bit = 0x02U;
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    bit = 0x04U;
                }
                if (bit != 0U) {
                    uint8_t next_buttons = ev.button.down
                                               ? (uint8_t)(state->captured_buttons | bit)
                                               : (uint8_t)(state->captured_buttons & (uint8_t)~bit);
                    state->captured_buttons = next_buttons;
                    if (con->input_sink.on_mouse != NULL) {
                        con->input_sink.on_mouse(con->input_sink.ctx, con, 0, 0, next_buttons);
                    } else {
                        con->mouse_buttons = next_buttons;
                    }
                }
                break;
            }

            if (ev.type != SDL_EVENT_MOUSE_BUTTON_DOWN ||
                ev.button.button != SDL_BUTTON_LEFT) {
                break;
            }

            if (win_rect.w <= 0.0f || win_rect.h <= 0.0f) {
                break;
            }
            float fx = (ev.button.x - win_rect.x) * ((float)state->width / win_rect.w);
            float fy = (ev.button.y - win_rect.y) * ((float)state->height / win_rect.h);
            if (fx < 0.0f || fy < 0.0f ||
                fx >= (float)state->width || fy >= (float)state->height) {
                con->shutdown_armed = false;
                break;
            }

            if (con->status_bar_enabled && fy >= (float)state->vram_h) {
                int32_t bx = (int32_t)fx;
                int32_t by = (int32_t)fy - (int32_t)state->vram_h;
                if (by >= (PANEL_BTN_Y_OFF - 2) &&
                    by < (PANEL_BTN_Y_OFF + PANEL_BTN_H + 2)) {
                    if (bx >= PANEL_BTN_NMI_X && bx < (PANEL_BTN_NMI_X + PANEL_BTN_W)) {
                        con->nmi_requested = true;
                        con->shutdown_armed = false;
                    } else if (bx >= PANEL_BTN_RST_X && bx < (PANEL_BTN_RST_X + PANEL_BTN_W)) {
                        con->reset_requested = true;
                        con->shutdown_armed = false;
                    } else if (bx >= PANEL_BTN_PAUSE_X &&
                               bx < (PANEL_BTN_PAUSE_X + PANEL_BTN_PAUSE_W)) {
                        con->pause_toggle_requested = true;
                        con->shutdown_armed = false;
                    } else if (bx >= PANEL_BTN_OFF_X &&
                               bx < (PANEL_BTN_OFF_X + PANEL_BTN_OFF_W)) {
                        if (!con->shutdown_armed) {
                            con->shutdown_armed = true;
                            con->shutdown_arm_ms = SDL_GetTicks();
                        } else {
                            con->shutdown_armed = false;
                            con->quit_requested = true;
                        }
                    } else {
                        con->shutdown_armed = false;
                    }
                } else {
                    con->shutdown_armed = false;
                }
                break;
            }

            /* Left-click inside VRAM canvas enters hardware relative mouse capture */
            con->shutdown_armed = false;
            if (!con->cpu_paused && state->window &&
                SDL_SetWindowRelativeMouseMode(state->window, true)) {
                state->captured_buttons = (uint8_t)(con->mouse_buttons & 0x07U);
                con->mouse_captured = true;
            }
            break;
        }

        default:
            break;
        }
    }
}

/* ========================================================================== *
 * Async YUV4MPEG2 (.y4m) Video Recorder (Xl1200VideoRec + SdlVideoRecWorker) *
 * ========================================================================== */

#define VIDEO_REC_RING_SLOTS 2U

typedef struct VideoRecSlot {
    uint32_t       *vram_bits;
    uint32_t        vram_cap;
    uint32_t        vram_words;
    uint32_t        video_ctrl;
    uint32_t        full_w;
    uint32_t        full_h;
    uint32_t        words_per_line;
    uint32_t        src_x;
    uint32_t        src_y;
    uint32_t        blit_h;
    bool            draw_bar;
    bool            cpu_halted;
    bool            cpu_paused;
    bool            shutdown_armed;
    bool            mouse_captured;
    VideoStatusSnap status;
    uint32_t        repeat_count;
} VideoRecSlot;

typedef struct SdlVideoRecWorker {
    pthread_t         thread;
    bool              thread_started;
    pthread_mutex_t   mu;
    pthread_cond_t    cv_ready;
    pthread_cond_t    cv_space;
    bool              stop;
    bool              io_error;
    VideoRecSlot      slots[VIDEO_REC_RING_SLOTS];
    uint32_t          head;
    uint32_t          tail;
    uint32_t          count;
    Xl1200VideoRec   *rec;
    VideoLedHoldState holds;
} SdlVideoRecWorker;

static uint8_t clamp_u8(int32_t v) {
    if (v < 0) {
        return 0U;
    }
    if (v > 255) {
        return 255U;
    }
    return (uint8_t)v;
}

static void video_rec_encode_argb_to_bt601(Xl1200VideoRec *rec) {
    uint32_t w = rec->width;
    uint32_t h = rec->height;
    uint32_t cw = w >> 1;
    uint32_t ch = h >> 1;

    for (uint32_t y = 0U; y < h; y++) {
        const uint32_t *src = rec->argb_buf + (size_t)y * (size_t)w;
        uint8_t *dst_y = rec->y_buf + (size_t)y * (size_t)w;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t px = src[x];
            int32_t r = (int32_t)((px >> 16) & 0xFFU);
            int32_t g = (int32_t)((px >> 8) & 0xFFU);
            int32_t b = (int32_t)(px & 0xFFU);
            dst_y[x] = clamp_u8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
    }

    for (uint32_t by = 0U; by < ch; by++) {
        const uint32_t *row0 = rec->argb_buf + (size_t)(by * 2U) * (size_t)w;
        const uint32_t *row1 = row0 + (size_t)w;
        uint8_t *dst_u = rec->u_buf + (size_t)by * (size_t)cw;
        uint8_t *dst_v = rec->v_buf + (size_t)by * (size_t)cw;
        for (uint32_t bx = 0U; bx < cw; bx++) {
            uint32_t x0 = bx * 2U;
            uint32_t p00 = row0[x0];
            uint32_t p01 = row0[x0 + 1U];
            uint32_t p10 = row1[x0];
            uint32_t p11 = row1[x0 + 1U];

            int32_t r = (int32_t)(((p00 >> 16) & 0xFFU) + ((p01 >> 16) & 0xFFU) +
                                  ((p10 >> 16) & 0xFFU) + ((p11 >> 16) & 0xFFU) + 2U) >> 2;
            int32_t g = (int32_t)(((p00 >> 8) & 0xFFU) + ((p01 >> 8) & 0xFFU) +
                                  ((p10 >> 8) & 0xFFU) + ((p11 >> 8) & 0xFFU) + 2U) >> 2;
            int32_t b = (int32_t)((p00 & 0xFFU) + (p01 & 0xFFU) +
                                  (p10 & 0xFFU) + (p11 & 0xFFU) + 2U) >> 2;

            dst_u[bx] = clamp_u8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            dst_v[bx] = clamp_u8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

static bool video_rec_write_encoded_frame(Xl1200VideoRec *rec) {
    size_t y_bytes = (size_t)rec->width * (size_t)rec->height;
    size_t uv_bytes = (size_t)(rec->width >> 1) * (size_t)(rec->height >> 1);
    if (fwrite("FRAME\n", 1U, 6U, rec->fp) != 6U ||
        fwrite(rec->y_buf, 1U, y_bytes, rec->fp) != y_bytes ||
        fwrite(rec->u_buf, 1U, uv_bytes, rec->fp) != uv_bytes ||
        fwrite(rec->v_buf, 1U, uv_bytes, rec->fp) != uv_bytes) {
        return false;
    }
    return true;
}

static void *video_rec_worker_main(void *arg) {
    SdlVideoRecWorker *w = (SdlVideoRecWorker *)arg;
    Xl1200VideoRec *rec = w->rec;

    for (;;) {
        pthread_mutex_lock(&w->mu);
        while (w->count == 0U && !w->stop) {
            pthread_cond_wait(&w->cv_ready, &w->mu);
        }
        if (w->count == 0U && w->stop) {
            pthread_mutex_unlock(&w->mu);
            break;
        }
        uint32_t slot_idx = w->head;
        bool had_err = w->io_error;
        pthread_mutex_unlock(&w->mu);

        bool write_ok = !had_err;
        if (write_ok) {
            const VideoRecSlot *s = &w->slots[slot_idx];
            blit_vram_region_u32(s->vram_bits, s->vram_words, s->video_ctrl,
                                 s->full_w, s->full_h, s->words_per_line,
                                 s->src_x, s->src_y,
                                 rec->argb_buf, rec->width, s->blit_h);
            if (s->draw_bar && rec->height >= (s->blit_h + XL1200_STATUS_BAR_HEIGHT)) {
                render_status_bar_snap(s->cpu_halted, s->cpu_paused,
                                       s->shutdown_armed, s->mouse_captured,
                                       &s->status, &w->holds,
                                       rec->argb_buf, rec->width, rec->height,
                                       rec->height - XL1200_STATUS_BAR_HEIGHT);
            }
            video_rec_encode_argb_to_bt601(rec);
            for (uint32_t r = 0U; r < s->repeat_count; r++) {
                if (!video_rec_write_encoded_frame(rec)) {
                    write_ok = false;
                    break;
                }
            }
        }

        pthread_mutex_lock(&w->mu);
        if (!write_ok) {
            w->io_error = true;
        }
        w->head = (w->head + 1U) % VIDEO_REC_RING_SLOTS;
        w->count--;
        pthread_cond_signal(&w->cv_space);
        pthread_mutex_unlock(&w->mu);
    }

    return NULL;
}

static bool video_rec_enqueue_snapshot(Xl1200VideoRec *rec, const Xl1200Console *con,
                                       const IvoryMem *mem, uint32_t repeat_count) {
    if (!rec || !rec->active || !rec->worker || !con || !mem || repeat_count == 0U) {
        return false;
    }

    SdlVideoRecWorker *w = (SdlVideoRecWorker *)rec->worker;

    pthread_mutex_lock(&w->mu);
    while (w->count >= VIDEO_REC_RING_SLOTS && !w->stop && !w->io_error) {
        pthread_cond_wait(&w->cv_space, &w->mu);
    }
    if (w->stop || w->io_error) {
        pthread_mutex_unlock(&w->mu);
        return false;
    }
    uint32_t slot_idx = w->tail;
    pthread_mutex_unlock(&w->mu);

    VideoRecSlot *s = &w->slots[slot_idx];
    uint32_t full_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t full_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t words_per_line = (con->words_per_line != 0U)
                                  ? con->words_per_line
                                  : XL1200_VRAM_STRIDE_WORDS;
    uint32_t vx = 0U;
    uint32_t vy = 0U;
    uint32_t vw = full_w;
    uint32_t vh = full_h;
    resolve_viewport(con, &vx, &vy, &vw, &vh);

    bool use_trim = (con->overscan_trim && rec->width < full_w);
    uint32_t src_x = use_trim ? vx : 0U;
    uint32_t src_y = use_trim ? vy : 0U;
    uint32_t vram_h = use_trim ? vh : full_h;
    uint32_t blit_h = (rec->height < vram_h) ? rec->height : vram_h;

    uint32_t max_row = src_y + blit_h;
    if (max_row > full_h) {
        max_row = full_h;
    }
    uint32_t copy_words = max_row * words_per_line;
    if (copy_words > s->vram_cap) {
        copy_words = s->vram_cap;
    }
    if (mem->vram && copy_words > 0U) {
        uint32_t avail = (mem->vram_words < copy_words) ? mem->vram_words : copy_words;
        for (uint32_t i = 0U; i < avail; i++) {
            s->vram_bits[i] = (uint32_t)mem->vram[i].q.pointer;
        }
        if (avail < copy_words) {
            memset(s->vram_bits + avail, 0, (size_t)(copy_words - avail) * sizeof(uint32_t));
        }
        s->vram_words = copy_words;
    } else {
        s->vram_words = 0U;
    }

    s->video_ctrl = con->video_ctrl;
    s->full_w = full_w;
    s->full_h = full_h;
    s->words_per_line = words_per_line;
    s->src_x = src_x;
    s->src_y = src_y;
    s->blit_h = blit_h;
    s->draw_bar = (rec->height >= (blit_h + XL1200_STATUS_BAR_HEIGHT));
    s->cpu_halted = con->cpu_halted;
    s->cpu_paused = con->cpu_paused;
    s->shutdown_armed = con->shutdown_armed;
    s->mouse_captured = con->mouse_captured;
    capture_status_snap(mem, &s->status);
    s->repeat_count = repeat_count;

    pthread_mutex_lock(&w->mu);
    w->tail = (w->tail + 1U) % VIDEO_REC_RING_SLOTS;
    w->count++;
    rec->frames_written += (uint64_t)repeat_count;
    pthread_cond_signal(&w->cv_ready);
    pthread_mutex_unlock(&w->mu);
    return true;
}

IvoryStatus video_rec_start(Xl1200VideoRec *rec, const char *path, uint32_t fps,
                            Xl1200Console *con, const IvoryMem *mem, uint32_t cur_clock_us) {
    if (!rec || !path || path[0] == '\0' || !con || !mem) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (rec->active) {
        video_rec_stop(rec, NULL, NULL);
    }

    uint32_t clamped_fps = (fps == 0U) ? 15U : fps;
    if (clamped_fps > 60U) {
        clamped_fps = 60U;
    }

    uint32_t vw = XL1200_CONSOLE_WIDTH;
    uint32_t vh = XL1200_CONSOLE_HEIGHT;
    resolve_viewport(con, NULL, NULL, &vw, &vh);
    uint32_t total_h = con->status_bar_enabled ? (vh + XL1200_STATUS_BAR_HEIGHT) : vh;
    vw &= ~UINT32_C(1);
    total_h &= ~UINT32_C(1);
    if (vw == 0U || total_h == 0U) {
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return IVORY_ERR_IO;
    }

    size_t y_bytes = (size_t)vw * (size_t)total_h;
    size_t uv_bytes = (size_t)(vw >> 1) * (size_t)(total_h >> 1);
    uint32_t *argb_buf = (uint32_t *)malloc(y_bytes * sizeof(uint32_t));
    uint8_t *y_buf = (uint8_t *)malloc(y_bytes);
    uint8_t *u_buf = (uint8_t *)malloc(uv_bytes);
    uint8_t *v_buf = (uint8_t *)malloc(uv_bytes);
    SdlVideoRecWorker *worker = (SdlVideoRecWorker *)calloc(1U, sizeof(SdlVideoRecWorker));

    uint32_t full_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t stride = (con->words_per_line != 0U) ? con->words_per_line : XL1200_VRAM_STRIDE_WORDS;
    uint32_t slot_cap = full_h * stride;

    bool alloc_ok = (argb_buf && y_buf && u_buf && v_buf && worker);
    if (alloc_ok) {
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            worker->slots[i].vram_bits = (uint32_t *)malloc((size_t)slot_cap * sizeof(uint32_t));
            worker->slots[i].vram_cap = slot_cap;
            if (!worker->slots[i].vram_bits) {
                alloc_ok = false;
            }
        }
    }
    if (!alloc_ok) {
        if (worker) {
            for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
                free(worker->slots[i].vram_bits);
            }
            free(worker);
        }
        free(argb_buf);
        free(y_buf);
        free(u_buf);
        free(v_buf);
        fclose(fp);
        return IVORY_ERR_OOM;
    }

    if (fprintf(fp, "YUV4MPEG2 W%u H%u F%u:1 Ip A1:1 C420mpeg2\n", vw, total_h, clamped_fps) < 0) {
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            free(worker->slots[i].vram_bits);
        }
        free(worker);
        free(argb_buf);
        free(y_buf);
        free(u_buf);
        free(v_buf);
        fclose(fp);
        return IVORY_ERR_IO;
    }

    memset(rec, 0, sizeof(*rec));
    rec->fp = fp;
    rec->active = true;
    rec->fps = clamped_fps;
    rec->frame_interval_us = UINT32_C(1000000) / clamped_fps;
    rec->width = vw;
    rec->height = total_h;
    rec->has_last_us = true;
    rec->last_clock_us = cur_clock_us;
    rec->virtual_us = 0U;
    rec->next_capture_us = (uint64_t)rec->frame_interval_us;
    rec->frames_written = 0U;
    rec->argb_buf = argb_buf;
    rec->y_buf = y_buf;
    rec->u_buf = u_buf;
    rec->v_buf = v_buf;
    rec->worker = worker;
    snprintf(rec->path, sizeof(rec->path), "%s", path);

    worker->rec = rec;
    pthread_mutex_init(&worker->mu, NULL);
    pthread_cond_init(&worker->cv_ready, NULL);
    pthread_cond_init(&worker->cv_space, NULL);

    if (pthread_create(&worker->thread, NULL, video_rec_worker_main, worker) != 0) {
        pthread_cond_destroy(&worker->cv_space);
        pthread_cond_destroy(&worker->cv_ready);
        pthread_mutex_destroy(&worker->mu);
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            free(worker->slots[i].vram_bits);
        }
        free(worker);
        rec->worker = NULL;
        free(argb_buf);
        free(y_buf);
        free(u_buf);
        free(v_buf);
        rec->argb_buf = NULL;
        rec->y_buf = NULL;
        rec->u_buf = NULL;
        rec->v_buf = NULL;
        fclose(fp);
        rec->fp = NULL;
        rec->active = false;
        return IVORY_ERR_IO;
    }
    worker->thread_started = true;

    if (!video_rec_enqueue_snapshot(rec, con, mem, 1U)) {
        video_rec_stop(rec, NULL, NULL);
        return IVORY_ERR_IO;
    }
    return IVORY_OK;
}

void video_rec_maybe_capture(Xl1200VideoRec *rec, Xl1200Console *con,
                             const IvoryMem *mem, uint32_t cur_clock_us) {
    if (!rec || !rec->active || !rec->fp || !rec->worker || !con || !mem) {
        return;
    }

    if (!rec->has_last_us) {
        rec->has_last_us = true;
        rec->last_clock_us = cur_clock_us;
        return;
    }

    uint32_t delta_us = (uint32_t)(cur_clock_us - rec->last_clock_us);
    rec->last_clock_us = cur_clock_us;
    if (delta_us == 0U) {
        return;
    }

    if (delta_us > UINT32_C(1000000)) {
        /* Large forward jump or clock rewind/load: emit 1 resync frame cleanly */
        if (!video_rec_enqueue_snapshot(rec, con, mem, 1U)) {
            video_rec_stop(rec, NULL, NULL);
            return;
        }
        rec->next_capture_us = rec->virtual_us + (uint64_t)rec->frame_interval_us;
        return;
    }

    rec->virtual_us += (uint64_t)delta_us;
    if (rec->virtual_us < rec->next_capture_us) {
        return;
    }

    uint32_t repeat = 0U;
    while (rec->virtual_us >= rec->next_capture_us && repeat < 4U) {
        rec->next_capture_us += (uint64_t)rec->frame_interval_us;
        repeat++;
    }
    if (rec->virtual_us >= rec->next_capture_us) {
        rec->next_capture_us = rec->virtual_us + (uint64_t)rec->frame_interval_us;
    }

    if (repeat > 0U && !video_rec_enqueue_snapshot(rec, con, mem, repeat)) {
        video_rec_stop(rec, NULL, NULL);
    }
}

void video_rec_stop(Xl1200VideoRec *rec, Xl1200Console *con, const IvoryMem *mem) {
    if (!rec) {
        return;
    }

    if (rec->active && rec->fp && rec->worker && con && mem) {
        (void)video_rec_enqueue_snapshot(rec, con, mem, 1U);
    }

    SdlVideoRecWorker *w = (SdlVideoRecWorker *)rec->worker;
    if (w) {
        if (w->thread_started) {
            pthread_mutex_lock(&w->mu);
            w->stop = true;
            pthread_cond_broadcast(&w->cv_ready);
            pthread_cond_broadcast(&w->cv_space);
            pthread_mutex_unlock(&w->mu);
            (void)pthread_join(w->thread, NULL);
            w->thread_started = false;
        }
        pthread_cond_destroy(&w->cv_space);
        pthread_cond_destroy(&w->cv_ready);
        pthread_mutex_destroy(&w->mu);
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            free(w->slots[i].vram_bits);
        }
        free(w);
        rec->worker = NULL;
    }

    if (rec->fp) {
        fflush(rec->fp);
        fclose(rec->fp);
        rec->fp = NULL;
    }
    free(rec->argb_buf);
    free(rec->y_buf);
    free(rec->u_buf);
    free(rec->v_buf);
    rec->argb_buf = NULL;
    rec->y_buf = NULL;
    rec->u_buf = NULL;
    rec->v_buf = NULL;
    rec->active = false;
}
