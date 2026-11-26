/*
 * sdl_console.c — SDL3 1152x896 Monochrome Display, Authentic XL1200 Status
 *                 LED Strip (Panel NMI/RST Buttons + Live Ethernet & SCSI LEDs),
 *                 and Input Frontend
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
#define PANEL_BTN_Y_OFF         6
#define PANEL_BTN_H             17

typedef struct SdlConsoleState {
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;
    uint32_t     *pixels;
    uint32_t      width;
    uint32_t      height;
} SdlConsoleState;

/* ========================================================================== *
 * Built-In 5x7 Bitmap Font (zero external font dependencies)                 *
 * ========================================================================== */

static const uint8_t *font5x7_glyph(char c) {
    static const uint8_t g_space[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t g_plus[7]  = {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00};
    static const uint8_t g_minus[7] = {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    static const uint8_t g_colon[7] = {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00};
    static const uint8_t g_slash[7] = {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10};
    static const uint8_t g_dot[7]   = {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06};
    static const uint8_t g_under[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
    static const uint8_t g_lx[7]    = {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11};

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

static void render_status_bar(Xl1200Console *con, const IvoryMem *mem,
                              uint32_t *dst, uint32_t w, uint32_t total_h,
                              uint32_t bar_y) {
    const MerlinBoard *board = mem ? mem->board : NULL;
    uint32_t leds = board ? board->leds : 0U;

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
    if (board) {
        eth_rx_active = update_activity_hold(board->eth.rx_packets,
                                             &con->last_eth_rx, &con->eth_rx_hold);
        eth_cd_active = update_activity_hold(board->eth.cd_events,
                                             &con->last_eth_cd, &con->eth_cd_hold);
        eth_tx_active = update_activity_hold(board->eth.tx_packets,
                                             &con->last_eth_tx, &con->eth_tx_hold);
        scsi_active = update_activity_hold(board->scsi.activity_count,
                                           &con->last_scsi_activity, &con->scsi_led_hold);
        scsi_write = board->scsi.last_was_write;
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

    /* Right-aligned compact hardware badges (drawn right-to-left) */
    int32_t right_x = (int32_t)w - 14;

    if (con->cpu_halted) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "HALT", BADGE_HALT_RED, BADGE_HALT_RED, ARGB_WHITE);
    } else if (con->cpu_paused) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "PAUSED", BADGE_AMBER, BADGE_AMBER, BADGE_TEXT_DARK);
    }

    char led_buf[16];
    snprintf(led_buf, sizeof(led_buf), "LED:0x%X", (unsigned)(leds & 0x0FU));
    right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                               led_buf, BADGE_BG_DARK, BAR_TOP_BORDER_COLOR, BADGE_TEXT_LIGHT);

    if (board && board->scsi.targets[4].attached) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "CD", BADGE_CD_GREEN, BADGE_CD_GREEN, BADGE_TEXT_DARK);
    }

    if (board && board->scsi.targets[0].attached) {
        const ScsiDiskTarget *t0 = &board->scsi.targets[0];
        if (t0->overlay_enabled) {
            (void)draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "DISK:OVL", BADGE_BG_DARK, BADGE_CYAN, BADGE_CYAN);
        } else if (!t0->read_only) {
            (void)draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "DISK:RW", BADGE_BG_DARK, BADGE_AMBER, BADGE_AMBER);
        } else {
            (void)draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "DISK:RO", BADGE_BG_DARK, BADGE_MUTED, BADGE_MUTED);
        }
    }
}

/* ========================================================================== *
 * SDL3 Scancode & Mouse Mapping                                              *
 * ========================================================================== */

/*
 * Map SDL3 physical scancodes onto authentic Symbolics SLB 7-bit key numbers
 * (sys/console.lisp:1137-1226, *symbolics-keyboard-mapping*, octal 000..0127).
 * Returns -1 if the scancode has no Symbolics mapping.
 */
static int sdl_scancode_to_symbolics_key(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_A:            return 0051;
    case SDL_SCANCODE_B:            return 0022;
    case SDL_SCANCODE_C:            return 0021;
    case SDL_SCANCODE_D:            return 0052;
    case SDL_SCANCODE_E:            return 0072;
    case SDL_SCANCODE_F:            return 0042;
    case SDL_SCANCODE_G:            return 0053;
    case SDL_SCANCODE_H:            return 0043;
    case SDL_SCANCODE_I:            return 0064;
    case SDL_SCANCODE_J:            return 0054;
    case SDL_SCANCODE_K:            return 0044;
    case SDL_SCANCODE_L:            return 0055;
    case SDL_SCANCODE_M:            return 0023;
    case SDL_SCANCODE_N:            return 0033;
    case SDL_SCANCODE_O:            return 0075;
    case SDL_SCANCODE_P:            return 0065;
    case SDL_SCANCODE_Q:            return 0071;
    case SDL_SCANCODE_R:            return 0062;
    case SDL_SCANCODE_S:            return 0041;
    case SDL_SCANCODE_T:            return 0073;
    case SDL_SCANCODE_U:            return 0074;
    case SDL_SCANCODE_V:            return 0032;
    case SDL_SCANCODE_W:            return 0061;
    case SDL_SCANCODE_X:            return 0031;
    case SDL_SCANCODE_Y:            return 0063;
    case SDL_SCANCODE_Z:            return 0020;

    case SDL_SCANCODE_1:            return 0110;
    case SDL_SCANCODE_2:            return 0101;
    case SDL_SCANCODE_3:            return 0111;
    case SDL_SCANCODE_4:            return 0102;
    case SDL_SCANCODE_5:            return 0112;
    case SDL_SCANCODE_6:            return 0103;
    case SDL_SCANCODE_7:            return 0113;
    case SDL_SCANCODE_8:            return 0104;
    case SDL_SCANCODE_9:            return 0114;
    case SDL_SCANCODE_0:            return 0105;

    case SDL_SCANCODE_RETURN:       return 0046; /* Return */
    case SDL_SCANCODE_ESCAPE:       return 0120; /* Escape */
    case SDL_SCANCODE_BACKSPACE:    return 0040; /* Rubout */
    case SDL_SCANCODE_TAB:          return 0070; /* Tab */
    case SDL_SCANCODE_SPACE:        return 0014; /* Space */
    case SDL_SCANCODE_MINUS:        return 0115; /* - / _ */
    case SDL_SCANCODE_EQUALS:       return 0106; /* = / + */
    case SDL_SCANCODE_LEFTBRACKET:  return 0076; /* ( / [ */
    case SDL_SCANCODE_RIGHTBRACKET: return 0066; /* ) / ] */
    case SDL_SCANCODE_BACKSLASH:    return 0107; /* \ / { */
    case SDL_SCANCODE_SEMICOLON:    return 0045; /* ; / : */
    case SDL_SCANCODE_APOSTROPHE:   return 0056; /* ' / " */
    case SDL_SCANCODE_GRAVE:        return 0116; /* ` / ~ */
    case SDL_SCANCODE_COMMA:        return 0034; /* , / < */
    case SDL_SCANCODE_PERIOD:       return 0024; /* . / > */
    case SDL_SCANCODE_SLASH:        return 0035; /* / / ? */

    case SDL_SCANCODE_CAPSLOCK:     return 0001; /* Caps-Lock */
    case SDL_SCANCODE_LSHIFT:       return 0030; /* Left-Shift */
    case SDL_SCANCODE_RSHIFT:       return 0025; /* Right-Shift */
    case SDL_SCANCODE_LCTRL:        return 0013; /* Left-Control */
    case SDL_SCANCODE_RCTRL:        return 0004; /* Right-Control */
    case SDL_SCANCODE_LALT:         return 0003; /* Left-Meta */
    case SDL_SCANCODE_RALT:         return 0015; /* Right-Meta */
    case SDL_SCANCODE_LGUI:         return 0012; /* Left-Super */
    case SDL_SCANCODE_RGUI:         return 0005; /* Right-Super */

    case SDL_SCANCODE_DELETE:       return 0077; /* Backspace */
    case SDL_SCANCODE_END:          return 0017; /* End */
    case SDL_SCANCODE_PAGEUP:       return 0067; /* Page */
    case SDL_SCANCODE_PAGEDOWN:     return 0006; /* Scroll */
    case SDL_SCANCODE_F1:           return 0010; /* Select */
    case SDL_SCANCODE_F2:           return 0060; /* Function */
    case SDL_SCANCODE_F3:           return 0050; /* Network */
    case SDL_SCANCODE_F4:           return 0000; /* Local */
    case SDL_SCANCODE_F5:           return 0127; /* Resume */
    case SDL_SCANCODE_F6:           return 0027; /* Abort */
    case SDL_SCANCODE_F7:           return 0126; /* Suspend */
    case SDL_SCANCODE_F8:           return 0037; /* Help */
    case SDL_SCANCODE_F9:           return 0047; /* Complete */
    case SDL_SCANCODE_F10:          return 0017; /* End */
    case SDL_SCANCODE_F11:          return 0125; /* Clear-Input */
    case SDL_SCANCODE_F12:          return 0121; /* Refresh */
    default:                        return -1;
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

void sdl_console_compose_frame(Xl1200Console *con, const IvoryMem *mem,
                               uint32_t *dst_argb, uint32_t width,
                               uint32_t total_height) {
    if (!con || !dst_argb || width == 0U || total_height == 0U) {
        return;
    }

    uint32_t vram_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t blit_h = (total_height < vram_h) ? total_height : vram_h;
    uint32_t words_per_line = (con->words_per_line != 0U)
                                  ? con->words_per_line
                                  : XL1200_VRAM_STRIDE_WORDS;
    uint32_t visible_words = (width + 31U) / 32U;
    if (visible_words > words_per_line) {
        visible_words = words_per_line;
    }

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
            size_t row_word_base = (size_t)y * (size_t)words_per_line;

            for (uint32_t wx = 0U; wx < visible_words; wx++) {
                size_t word_idx = row_word_base + (size_t)wx;
                uint32_t bits = (word_idx < (size_t)mem->vram_words)
                                    ? mem->vram[word_idx].q.pointer
                                    : 0U;
                uint32_t x_base = wx * 32U;
                uint32_t px_count = (x_base + 32U <= width) ? 32U : (width - x_base);

                /* Bit 0 (LSB) is the leftmost pixel in each 32-bit VRAM word. */
                for (uint32_t b = 0U; b < px_count; b++) {
                    dst_row[x_base + b] = ((bits & (UINT32_C(1) << b)) != 0U) ? fg : bg;
                }
            }
            for (uint32_t x = visible_words * 32U; x < width; x++) {
                dst_row[x] = bg;
            }
        }
    }

    if (total_height >= (vram_h + XL1200_STATUS_BAR_HEIGHT)) {
        render_status_bar(con, mem, dst_argb, width, total_height, vram_h);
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

    uint32_t w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t total_h = con->status_bar_enabled ? (h + XL1200_STATUS_BAR_HEIGHT) : h;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return IVORY_ERR_IO;
    }

    SdlConsoleState *state = (SdlConsoleState *)calloc(1U, sizeof(SdlConsoleState));
    if (!state) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }
    state->width = w;
    state->height = total_h;
    state->pixels = (uint32_t *)calloc((size_t)w * (size_t)total_h, sizeof(uint32_t));
    if (!state->pixels) {
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }

    state->window = SDL_CreateWindow(title ? title : "Symbolics XL1200 Console",
                                     (int)w, (int)total_h, 0);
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
                                       (int)w, (int)total_h);
    if (!state->texture) {
        SDL_DestroyRenderer(state->renderer);
        SDL_DestroyWindow(state->window);
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }

    con->sdl_handle = state;
    con->vram_dirty = true;
    return IVORY_OK;
}

void sdl_console_close(Xl1200Console *con) {
    if (!con || !con->sdl_handle) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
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

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    SDL_Quit();
}

void sdl_console_present(Xl1200Console *con, const IvoryMem *mem) {
    if (!con || con->headless || !con->sdl_handle || !mem || !mem->vram) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    sdl_console_compose_frame(con, mem, state->pixels, state->width, state->height);

    SDL_UpdateTexture(state->texture, NULL, state->pixels,
                      (int)(state->width * sizeof(uint32_t)));
    SDL_RenderClear(state->renderer);
    SDL_RenderTexture(state->renderer, state->texture, NULL, NULL);
    SDL_RenderPresent(state->renderer);
    con->vram_dirty = false;
}

void sdl_console_poll_events(Xl1200Console *con) {
    if (!con || con->headless || !con->sdl_handle) {
        return;
    }

    uint32_t vram_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_EVENT_QUIT:
            con->quit_requested = true;
            break;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            int keynum = sdl_scancode_to_symbolics_key(ev.key.scancode);
            if (keynum >= 0 && con->input_sink.on_key != NULL) {
                uint16_t prefix = (ev.type == SDL_EVENT_KEY_DOWN)
                                      ? SLB_PKT_KEY_DOWN
                                      : SLB_PKT_KEY_UP;
                con->input_sink.on_key(con->input_sink.ctx, con,
                                       (uint16_t)(prefix | ((uint16_t)keynum & 0x7FU)));
            }
            break;
        }

        case SDL_EVENT_MOUSE_MOTION: {
            int32_t dx = (int32_t)ev.motion.xrel;
            int32_t dy = (int32_t)ev.motion.yrel;
            uint8_t buttons = sdl_mouse_mask_to_buttons(ev.motion.state);
            if (con->input_sink.on_mouse != NULL) {
                con->input_sink.on_mouse(con->input_sink.ctx, con, dx, dy, buttons);
            } else {
                con->mouse_buttons = buttons;
            }
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (con->status_bar_enabled && ev.button.y >= (float)vram_h) {
                if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                    ev.button.button == SDL_BUTTON_LEFT) {
                    int32_t bx = (int32_t)ev.button.x;
                    int32_t by = (int32_t)ev.button.y - (int32_t)vram_h;
                    if (by >= (PANEL_BTN_Y_OFF - 2) &&
                        by < (PANEL_BTN_Y_OFF + PANEL_BTN_H + 2)) {
                        if (bx >= PANEL_BTN_NMI_X && bx < (PANEL_BTN_NMI_X + PANEL_BTN_W)) {
                            con->nmi_requested = true;
                        } else if (bx >= PANEL_BTN_RST_X && bx < (PANEL_BTN_RST_X + PANEL_BTN_W)) {
                            con->reset_requested = true;
                        }
                    }
                }
                break;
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
                                           ? (uint8_t)(con->mouse_buttons | bit)
                                           : (uint8_t)(con->mouse_buttons & (uint8_t)~bit);
                if (con->input_sink.on_mouse != NULL) {
                    con->input_sink.on_mouse(con->input_sink.ctx, con, 0, 0, next_buttons);
                } else {
                    con->mouse_buttons = next_buttons;
                }
            }
            break;
        }

        default:
            break;
        }
    }
}
