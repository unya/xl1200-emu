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

#include "ivory_core_api.h"
#include "ivory_emu.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
extern void ivory_ckpt_record_mouse(IvoryCheckpointStore *store, uint64_t instr_count,
                                    int32_t dx, int32_t dy, uint8_t buttons) __attribute__((weak));
#endif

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
    SDL_Window      *window;
    SDL_Renderer    *renderer;
    SDL_Texture     *texture;
    uint32_t        *pixels;
    uint32_t         width;
    uint32_t         height;
    Xl1200MouseSync *mouse_sync;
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

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    uint32_t vram_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t vram_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;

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
    float scale_x = (win_w > 0) ? ((float)state->width / (float)win_w) : 1.0f;
    float scale_y = (win_h > 0) ? ((float)state->height / (float)win_h) : 1.0f;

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
            Xl1200MouseSync *sync = state->mouse_sync;
            if (sync && !sync->relative_mode && sync->valid) {
                int32_t tx = (int32_t)(ev.motion.x * scale_x);
                int32_t ty = (int32_t)(ev.motion.y * scale_y);
                if (tx < 0) {
                    tx = 0;
                } else if ((uint32_t)tx >= vram_w) {
                    tx = (int32_t)(vram_w - 1U);
                }
                if (ty < 0) {
                    ty = 0;
                } else if ((uint32_t)ty >= vram_h) {
                    ty = (int32_t)(vram_h - 1U);
                }
                sync->target_x = tx;
                sync->target_y = ty;
                sync->pending = true;
                sync->stall_count = 0U;
                sync->servo_armed = false;
            } else {
                int32_t dx = (int32_t)ev.motion.xrel;
                int32_t dy = (int32_t)ev.motion.yrel;
                uint8_t buttons = sdl_mouse_mask_to_buttons(ev.motion.state);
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
            float mx = ev.button.x * scale_x;
            float my = ev.button.y * scale_y;
            if (con->status_bar_enabled && my >= (float)vram_h) {
                if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                    ev.button.button == SDL_BUTTON_LEFT) {
                    int32_t bx = (int32_t)mx;
                    int32_t by = (int32_t)my - (int32_t)vram_h;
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
                Xl1200MouseSync *sync = state->mouse_sync;
                if (sync && !sync->relative_mode && sync->valid) {
                    int32_t tx = (int32_t)mx;
                    int32_t ty = (int32_t)my;
                    if (tx < 0) {
                        tx = 0;
                    } else if ((uint32_t)tx >= vram_w) {
                        tx = (int32_t)(vram_w - 1U);
                    }
                    if (ty < 0) {
                        ty = 0;
                    } else if ((uint32_t)ty >= vram_h) {
                        ty = (int32_t)(vram_h - 1U);
                    }
                    sync->target_x = tx;
                    sync->target_y = ty;
                    if (!sync->pending && sync->last_guest_x == tx && sync->last_guest_y == ty) {
                        if (con->input_sink.on_mouse != NULL) {
                            con->input_sink.on_mouse(con->input_sink.ctx, con, 0, 0, next_buttons);
                        } else {
                            con->mouse_buttons = next_buttons;
                        }
                    } else {
                        sync->pending = true;
                        sync->pending_btn_valid = true;
                        sync->pending_buttons = next_buttons;
                        sync->stall_count = 0U;
                        sync->servo_armed = false;
                    }
                } else if (con->input_sink.on_mouse != NULL) {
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

/* ========================================================================== *
 * Non-Relative 1:1 Pointer-Matching Mouse (Xl1200MouseSync)                  *
 * Ground truth: genera-original/sys.sct/i-sys/wired-console.lisp:158-684     *
 * ========================================================================== */

#define WM_OFF_FEP_X         0U
#define WM_OFF_FEP_Y         1U
#define WM_OFF_X_POS         4U
#define WM_OFF_Y_POS         5U
#define WM_OFF_X_SPEED      12U
#define WM_OFF_Y_SPEED      13U
#define WM_OFF_X_SCALE      14U
#define WM_OFF_Y_SCALE      15U
#define WM_OFF_LAST_FEP_X   22U
#define WM_OFF_LAST_FEP_Y   23U
#define WM_OFF_X_FRAC       25U
#define WM_OFF_Y_FRAC       26U
#define WM_OFF_SCR_BUF_ADDR 28U
#define WM_OFF_SCR_LOC_LINE 29U
#define WM_OFF_SCR_BIT_OFF  30U
#define WM_OFF_SCR_WIDTH    31U
#define WM_OFF_SCR_HEIGHT   32U
#define WM_OFF_SCR_BPP      33U

#define MOUSE_SYNC_RESCAN_INSTR UINT64_C(5000000)
#define MOUSE_SYNC_SERVO_INSTR  UINT64_C(20000)
#define MOUSE_SYNC_STALL_LIMIT  3U

typedef void (*MouseSyncRecordFn)(IvoryCheckpointStore *, uint64_t, int32_t, int32_t, uint8_t);

static void mouse_sync_record_event(IvoryCheckpointStore *ckpts, uint64_t instr_count,
                                    int32_t dx, int32_t dy, uint8_t buttons) {
#if defined(__GNUC__) || defined(__clang__)
    MouseSyncRecordFn fn = ivory_ckpt_record_mouse;
    if (ckpts && fn) {
        fn(ckpts, instr_count, dx, dy, buttons);
    }
#else
    (void)ckpts;
    (void)instr_count;
    (void)dx;
    (void)dy;
    (void)buttons;
#endif
}

static bool mouse_peek_slot(const IvoryCpu *cpu, const IvoryMem *mem,
                            const IvoryCoreApi *api, uint32_t pma, IvoryWord *out) {
    if (!mem || !api || !api->ivory_mem_peek_pma || !out) {
        return false;
    }
    IvoryWord w;
    if (!api->ivory_mem_peek_pma(mem, pma, &w)) {
        return false;
    }
    for (int hop = 0; hop < 8; hop++) {
        uint8_t dtp = (uint8_t)w.q.data_type;
        if (dtp != DTP_ONE_Q_FORWARD && dtp != DTP_EXTERNAL_VALUE_CELL_POINTER) {
            *out = w;
            return true;
        }
        if (!cpu || !api->ivory_mem_peek_vma) {
            return false;
        }
        if (!api->ivory_mem_peek_vma(cpu, (uint32_t)w.q.pointer, &w, NULL)) {
            return false;
        }
    }
    return false;
}

static bool mouse_peek_fixnum(const IvoryCpu *cpu, const IvoryMem *mem,
                              const IvoryCoreApi *api, uint32_t pma, int32_t *out) {
    IvoryWord w;
    if (!mouse_peek_slot(cpu, mem, api, pma, &w)) {
        return false;
    }
    if (w.q.data_type != DTP_FIXNUM) {
        return false;
    }
    if (out) {
        *out = w.fixnum.value;
    }
    return true;
}

static bool mouse_check_screen_words(const MerlinBoard *board, const IvoryMem *mem,
                                     const IvoryCoreApi *api, uint32_t base_pma) {
    if (!mem || !api || !api->ivory_mem_peek_pma) {
        return false;
    }
    if (mem->ram_words <= (WM_OFF_SCR_BPP + 1U) ||
        base_pma > (mem->ram_words - (WM_OFF_SCR_BPP + 1U))) {
        return false;
    }

    uint32_t exp_stride = (board && board->console.words_per_line != 0U)
                              ? board->console.words_per_line
                              : XL1200_VRAM_STRIDE_WORDS;
    uint32_t vram_span = (mem->vram_words != 0U) ? mem->vram_words : IVORY_EMU_VRAM_WORDS;

    IvoryWord w;
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_BUF_ADDR, &w) ||
        w.q.data_type != DTP_PHYSICAL_ADDRESS ||
        (uint32_t)w.q.pointer < MERLIN_VRAM_BASE_PMA ||
        (uint32_t)w.q.pointer >= (MERLIN_VRAM_BASE_PMA + vram_span)) {
        return false;
    }
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_LOC_LINE, &w) ||
        w.q.data_type != DTP_FIXNUM || (uint32_t)w.q.pointer != exp_stride) {
        return false;
    }
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_BIT_OFF, &w) ||
        w.q.data_type != DTP_FIXNUM || (uint32_t)w.q.pointer > 31U) {
        return false;
    }
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_WIDTH, &w) ||
        w.q.data_type != DTP_FIXNUM ||
        (uint32_t)w.q.pointer < 256U || (uint32_t)w.q.pointer > 2048U) {
        return false;
    }
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_HEIGHT, &w) ||
        w.q.data_type != DTP_FIXNUM ||
        (uint32_t)w.q.pointer < 200U || (uint32_t)w.q.pointer > 2048U) {
        return false;
    }
    if (!api->ivory_mem_peek_pma(mem, base_pma + WM_OFF_SCR_BPP, &w) ||
        w.q.data_type != DTP_FIXNUM || (uint32_t)w.q.pointer != 1U) {
        return false;
    }
    return true;
}

static bool mouse_validate_candidate(const IvoryCpu *cpu, const MerlinBoard *board,
                                     const IvoryMem *mem, const IvoryCoreApi *api,
                                     uint32_t base_pma) {
    if (!mouse_check_screen_words(board, mem, api, base_pma)) {
        return false;
    }

    int32_t gx = 0;
    int32_t gy = 0;
    int32_t xfrac = 0;
    int32_t yfrac = 0;
    int32_t fx = 0;
    int32_t fy = 0;
    int32_t lfx = 0;
    int32_t lfy = 0;

    if (!mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_X_POS, &gx) ||
        gx < 0 || gx > 2048) {
        return false;
    }
    if (!mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_Y_POS, &gy) ||
        gy < 0 || gy > 2048) {
        return false;
    }
    if (!mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_X_FRAC, &xfrac) ||
        xfrac < 0 || xfrac > 1023) {
        return false;
    }
    if (!mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_Y_FRAC, &yfrac) ||
        yfrac < 0 || yfrac > 1023) {
        return false;
    }
    if (!mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_FEP_X, &fx) ||
        !mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_FEP_Y, &fy) ||
        !mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_LAST_FEP_X, &lfx) ||
        !mouse_peek_fixnum(cpu, mem, api, base_pma + WM_OFF_LAST_FEP_Y, &lfy)) {
        return false;
    }
    return true;
}

static bool mouse_locate_struct(Xl1200MouseSync *ms, const IvoryCpu *cpu,
                                const MerlinBoard *board, const IvoryMem *mem,
                                const IvoryCoreApi *api) {
    if (!ms || !cpu || !board || !mem || !api || !api->ivory_mem_peek_pma) {
        return false;
    }

    if (ms->valid) {
        if (mouse_check_screen_words(board, mem, api, ms->struct_pma)) {
            return true;
        }
        ms->valid = false;
    }

    if (mem->ram_words <= (WM_OFF_SCR_BPP + 1U)) {
        ms->locator_checked = true;
        ms->valid = false;
        return false;
    }

    uint32_t vram_span = (mem->vram_words != 0U) ? mem->vram_words : IVORY_EMU_VRAM_WORDS;
    uint32_t limit = mem->ram_words - (WM_OFF_SCR_BPP - WM_OFF_SCR_BUF_ADDR);

    for (uint32_t p = WM_OFF_SCR_BUF_ADDR; p < limit; p++) {
        IvoryWord w0;
        if (!api->ivory_mem_peek_pma(mem, p, &w0)) {
            continue;
        }
        if (w0.q.data_type != DTP_PHYSICAL_ADDRESS ||
            (uint32_t)w0.q.pointer < MERLIN_VRAM_BASE_PMA ||
            (uint32_t)w0.q.pointer >= (MERLIN_VRAM_BASE_PMA + vram_span)) {
            continue;
        }
        uint32_t base_pma = p - WM_OFF_SCR_BUF_ADDR;
        if (mouse_validate_candidate(cpu, board, mem, api, base_pma)) {
            ms->struct_pma = base_pma;
            ms->off_fep_x = WM_OFF_FEP_X;
            ms->off_fep_y = WM_OFF_FEP_Y;
            ms->off_x_pos = WM_OFF_X_POS;
            ms->off_y_pos = WM_OFF_Y_POS;
            ms->off_x_speed = WM_OFF_X_SPEED;
            ms->off_y_speed = WM_OFF_Y_SPEED;
            ms->off_x_scale = WM_OFF_X_SCALE;
            ms->off_y_scale = WM_OFF_Y_SCALE;
            ms->off_last_fep_x = WM_OFF_LAST_FEP_X;
            ms->off_last_fep_y = WM_OFF_LAST_FEP_Y;
            ms->off_x_frac = WM_OFF_X_FRAC;
            ms->off_y_frac = WM_OFF_Y_FRAC;
            ms->off_screen_w = WM_OFF_SCR_WIDTH;
            ms->valid = true;
            ms->locator_checked = true;
            return true;
        }
    }

    ms->valid = false;
    ms->locator_checked = true;
    return false;
}

static void mouse_read_scale_array(const IvoryCpu *cpu, const IvoryMem *mem,
                                   const IvoryCoreApi *api, uint32_t slot_pma,
                                   bool is_y, int32_t out_scale[16]) {
    /* Authentic Genera defaults (wired-console.lisp:677-684) */
    out_scale[0] = 80;
    out_scale[1] = is_y ? 614 : 682;
    out_scale[2] = INT32_MAX;
    out_scale[3] = is_y ? 1228 : 1365;
    for (int i = 4; i < 16; i++) {
        out_scale[i] = 2000;
    }

    if (!cpu || !mem || !api || !api->ivory_mem_peek_vma) {
        return;
    }

    IvoryWord slot_word;
    if (!mouse_peek_slot(cpu, mem, api, slot_pma, &slot_word) ||
        slot_word.q.data_type != DTP_ARRAY) {
        return;
    }

    uint32_t arr_vma = (uint32_t)slot_word.q.pointer;
    IvoryWord hdr;
    for (int hop = 0; hop < 4; hop++) {
        if (!api->ivory_mem_peek_vma(cpu, arr_vma, &hdr, NULL)) {
            return;
        }
        uint8_t dtp = (uint8_t)hdr.q.data_type;
        if (dtp == DTP_HEADER_FORWARD || dtp == DTP_ONE_Q_FORWARD || dtp == DTP_GC_FORWARD) {
            arr_vma = (uint32_t)hdr.q.pointer;
            continue;
        }
        break;
    }

    if (hdr.q.data_type != DTP_HEADER_I ||
        hdr.array_header.header_type != IVORY_HEADER_I_ARRAY ||
        hdr.array_header.byte_packing != 0U) {
        return;
    }

    uint8_t elt_type = (uint8_t)hdr.array_header.element_type;
    if (elt_type != IVORY_ARRAY_ELT_FIXNUM && elt_type != IVORY_ARRAY_ELT_OBJECT) {
        return;
    }

    uint32_t len = 0U;
    uint32_t data_vma = 0U;
    if (hdr.array_header.long_prefix_bit == 0U) {
        len = (uint32_t)hdr.array_header.short_length;
        data_vma = arr_vma + 1U;
    } else if (hdr.long_array_header.displaced == 0U &&
               hdr.long_array_header.dimensions == 1U) {
        IvoryWord len_w;
        if (!api->ivory_mem_peek_vma(cpu, arr_vma + 1U, &len_w, NULL) ||
            len_w.q.data_type != DTP_FIXNUM) {
            return;
        }
        len = (uint32_t)len_w.q.pointer;
        data_vma = arr_vma + 2U;
    } else {
        return;
    }

    if (len < 4U) {
        return;
    }
    uint32_t count = (len < 16U) ? len : 16U;
    int32_t tmp[16];
    for (int i = 0; i < 16; i++) {
        tmp[i] = out_scale[i];
    }

    for (uint32_t i = 0U; i < count; i++) {
        IvoryWord ew;
        if (!api->ivory_mem_peek_vma(cpu, data_vma + i, &ew, NULL)) {
            return;
        }
        if (elt_type == IVORY_ARRAY_ELT_OBJECT && ew.q.data_type != DTP_FIXNUM) {
            return;
        }
        tmp[i] = ew.fixnum.value;
    }

    if (tmp[1] <= 0 || tmp[3] <= 0) {
        return;
    }
    for (int i = 0; i < 16; i++) {
        out_scale[i] = tmp[i];
    }
}

static int32_t ash_right_10(int64_t val) {
    if (val >= 0) {
        return (int32_t)(val >> 10);
    }
    return (int32_t)(-(((-val) + 1023) >> 10));
}

/*
 * Exact inverse of Genera `scale-one` (wired-console.lisp:449-466) for one axis.
 */
static int32_t mouse_solve_axis_delta(int32_t err, int32_t frac, int32_t speed,
                                      const int32_t scale[16]) {
    if (err == 0) {
        return 0;
    }
    int32_t dir = (err > 0) ? 1 : -1;
    int32_t decayed = 0;
    if (speed > 0) {
        decayed = speed - (int32_t)(((uint32_t)speed >> 4) & UINT32_C(0x07FFFFFF)) - 1;
        if (decayed < 0) {
            decayed = 0;
        }
    }

    int32_t best_d = dir;
    int64_t best_rem = INT64_MAX;
    bool best_moves = false;

    for (int32_t mag = 1; mag <= 64; mag++) {
        int32_t d = dir * mag;
        int32_t sp1 = decayed + 4 * mag;
        int32_t mult = scale[15];
        for (int i = 0; i < 14; i += 2) {
            if (scale[i] > sp1) {
                mult = scale[i + 1];
                break;
            }
        }
        int64_t scaled = (int64_t)frac + (int64_t)mult * (int64_t)d;
        int32_t delta_px = ash_right_10(scaled);
        int64_t diff = (int64_t)delta_px - (int64_t)err;
        int64_t rem = (diff < 0) ? -diff : diff;
        bool moves = (delta_px != 0);

        bool better = false;
        if (rem < best_rem) {
            better = true;
        } else if (rem == best_rem && moves && !best_moves) {
            better = true;
        }
        if (better) {
            best_rem = rem;
            best_d = d;
            best_moves = moves;
            if (rem == 0) {
                break;
            }
        }
    }

    /*
     * If high-speed scaling (decayed >= scale[0]) would overshoot so far that
     * even |d| == 1 fails to reduce |err| (e.g. err=+1, mult=1365 -> delta=+2),
     * return 0 so speed decays cleanly below scale[0] without oscillating.
     */
    int64_t abs_err = (err < 0) ? -(int64_t)err : (int64_t)err;
    if (best_rem >= abs_err && decayed >= scale[0]) {
        return 0;
    }

    return best_d;
}

void sdl_console_set_mouse_sync(Xl1200Console *con, Xl1200MouseSync *sync) {
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    state->mouse_sync = sync;
}

void mouse_sync_init(Xl1200MouseSync *ms, bool relative_mode) {
    if (!ms) {
        return;
    }
    memset(ms, 0, sizeof(*ms));
    ms->relative_mode = relative_mode;
}

bool mouse_sync_get_guest_pos(Xl1200MouseSync *ms, const IvoryCpu *cpu,
                              const MerlinBoard *board, const IvoryMem *mem,
                              const IvoryCoreApi *api,
                              int32_t *out_x, int32_t *out_y) {
    if (!ms || !cpu || !board || !mem || !api || !api->ivory_mem_peek_pma) {
        if (out_x) {
            *out_x = 0;
        }
        if (out_y) {
            *out_y = 0;
        }
        return false;
    }

    if (!mouse_locate_struct(ms, cpu, board, mem, api)) {
        if (out_x) {
            *out_x = 0;
        }
        if (out_y) {
            *out_y = 0;
        }
        return false;
    }

    int32_t gx = 0;
    int32_t gy = 0;
    if (!mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_x_pos, &gx) ||
        !mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_y_pos, &gy)) {
        ms->valid = false;
        if (out_x) {
            *out_x = 0;
        }
        if (out_y) {
            *out_y = 0;
        }
        return false;
    }

    ms->last_guest_x = gx;
    ms->last_guest_y = gy;
    if (out_x) {
        *out_x = gx;
    }
    if (out_y) {
        *out_y = gy;
    }
    return true;
}

void mouse_sync_step(Xl1200MouseSync *ms, const IvoryCpu *cpu,
                     MerlinBoard *board, const IvoryMem *mem,
                     const IvoryCoreApi *api, IvoryCheckpointStore *ckpts) {
    if (!ms || !cpu || !board || !mem || !api || !api->console_hw_push_mouse || cpu->halted) {
        return;
    }
    if (ms->relative_mode) {
        return;
    }

    if (!ms->valid) {
        bool due = !ms->locator_checked ||
                   (cpu->instr_count < ms->last_servo_instr) ||
                   ((cpu->instr_count - ms->last_servo_instr) >= MOUSE_SYNC_RESCAN_INSTR);
        if (due) {
            (void)mouse_locate_struct(ms, cpu, board, mem, api);
            ms->last_servo_instr = cpu->instr_count;
        }
        if (!ms->valid) {
            return;
        }
    }

    if (!ms->pending && !ms->pending_btn_valid) {
        return;
    }

    /* Wait until SLB Ch.A RX FIFO is drained by guest DMA/ISR */
    if (board->console.rx_head != board->console.rx_tail) {
        return;
    }

    /* Rate-limit bursts to give Genera's 15ms motion handler time to process */
    if (ms->last_servo_instr != 0U &&
        cpu->instr_count >= ms->last_servo_instr &&
        (cpu->instr_count - ms->last_servo_instr) < MOUSE_SYNC_SERVO_INSTR) {
        return;
    }

    int32_t prev_gx = ms->last_guest_x;
    int32_t prev_gy = ms->last_guest_y;
    int32_t gx = 0;
    int32_t gy = 0;
    if (!mouse_sync_get_guest_pos(ms, cpu, board, mem, api, &gx, &gy)) {
        return;
    }

    /* Wait for Genera's 15ms wired-mouse-handle-motion to consume prior FEP delta */
    int32_t fep_x = 0;
    int32_t fep_y = 0;
    int32_t last_fep_x = 0;
    int32_t last_fep_y = 0;
    if (!mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_fep_x, &fep_x) ||
        !mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_fep_y, &fep_y) ||
        !mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_last_fep_x, &last_fep_x) ||
        !mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_last_fep_y, &last_fep_y)) {
        return;
    }
    if (fep_x != last_fep_x || fep_y != last_fep_y) {
        return;
    }

    int32_t err_x = ms->target_x - gx;
    int32_t err_y = ms->target_y - gy;

    if (err_x == 0 && err_y == 0) {
        ms->pending = false;
        ms->stall_count = 0U;
        ms->servo_armed = false;
        if (ms->pending_btn_valid) {
            uint8_t btns = ms->pending_buttons;
            ms->pending_btn_valid = false;
            mouse_sync_record_event(ckpts, cpu->instr_count, 0, 0, btns);
            api->console_hw_push_mouse(&board->console, 0, 0, btns);
            ms->packets_sent++;
            ms->last_servo_instr = cpu->instr_count;
        }
        return;
    }

    int32_t x_spd = 0;
    int32_t y_spd = 0;
    int32_t x_frac = 0;
    int32_t y_frac = 0;
    (void)mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_x_speed, &x_spd);
    (void)mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_y_speed, &y_spd);
    (void)mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_x_frac, &x_frac);
    (void)mouse_peek_fixnum(cpu, mem, api, ms->struct_pma + ms->off_y_frac, &y_frac);
    if (x_frac < 0 || x_frac > 1023) {
        x_frac &= 1023;
    }
    if (y_frac < 0 || y_frac > 1023) {
        y_frac &= 1023;
    }

    int32_t x_scale[16];
    int32_t y_scale[16];
    mouse_read_scale_array(cpu, mem, api, ms->struct_pma + ms->off_x_scale, false, x_scale);
    mouse_read_scale_array(cpu, mem, api, ms->struct_pma + ms->off_y_scale, true, y_scale);

    int32_t dx = mouse_solve_axis_delta(err_x, x_frac, x_spd, x_scale);
    int32_t dy = mouse_solve_axis_delta(err_y, y_frac, y_spd, y_scale);
    bool cooling = (err_x != 0 && dx == 0) || (err_y != 0 && dy == 0);

    /*
     * Edge-clamp / stall guard: if Genera clamps tv:mouse-x / tv:mouse-y at a
     * sheet or screen boundary and 3 consecutive settled ticks produce zero
     * cursor movement (gx == prev_gx && gy == prev_gy) while no axis is waiting
     * for high-speed decay, stop retrying and deliver any deferred button edge.
     */
    if (ms->servo_armed && !cooling) {
        if (gx != prev_gx || gy != prev_gy) {
            ms->stall_count = 0U;
        } else {
            ms->stall_count++;
            if (ms->stall_count >= MOUSE_SYNC_STALL_LIMIT) {
                ms->pending = false;
                ms->stall_count = 0U;
                ms->servo_armed = false;
                if (ms->pending_btn_valid) {
                    uint8_t btns = ms->pending_buttons;
                    ms->pending_btn_valid = false;
                    mouse_sync_record_event(ckpts, cpu->instr_count, 0, 0, btns);
                    api->console_hw_push_mouse(&board->console, 0, 0, btns);
                    ms->packets_sent++;
                    ms->last_servo_instr = cpu->instr_count;
                }
                return;
            }
        }
    }

    if (dx == 0 && dy == 0) {
        ms->last_servo_instr = cpu->instr_count;
        return;
    }

    uint8_t cur_buttons = board->console.mouse_buttons;
    mouse_sync_record_event(ckpts, cpu->instr_count, dx, dy, cur_buttons);
    api->console_hw_push_mouse(&board->console, dx, dy, cur_buttons);

    uint32_t ax = (uint32_t)(dx < 0 ? -dx : dx);
    uint32_t ay = (uint32_t)(dy < 0 ? -dy : dy);
    ms->packets_sent += (uint64_t)((ax > ay) ? ax : ay);
    ms->last_servo_instr = cpu->instr_count;
    ms->servo_armed = true;
}

/* ========================================================================== *
 * Built-In YUV4MPEG2 (.y4m) Video Recorder (Xl1200VideoRec)                  *
 * ========================================================================== */

static uint8_t clamp_u8(int32_t v) {
    if (v < 0) {
        return 0U;
    }
    if (v > 255) {
        return 255U;
    }
    return (uint8_t)v;
}

static void video_rec_encode_bt601(Xl1200VideoRec *rec, Xl1200Console *con,
                                   const IvoryMem *mem) {
    uint32_t w = rec->width;
    uint32_t h = rec->height;
    uint32_t cw = w >> 1;
    uint32_t ch = h >> 1;

    sdl_console_compose_frame(con, mem, rec->argb_buf, w, h);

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

static bool video_rec_flush_encoded_frame(Xl1200VideoRec *rec) {
    size_t y_bytes = (size_t)rec->width * (size_t)rec->height;
    size_t uv_bytes = (size_t)(rec->width >> 1) * (size_t)(rec->height >> 1);
    if (fwrite("FRAME\n", 1U, 6U, rec->fp) != 6U ||
        fwrite(rec->y_buf, 1U, y_bytes, rec->fp) != y_bytes ||
        fwrite(rec->u_buf, 1U, uv_bytes, rec->fp) != uv_bytes ||
        fwrite(rec->v_buf, 1U, uv_bytes, rec->fp) != uv_bytes) {
        return false;
    }
    rec->frames_written++;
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

    uint32_t w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t total_h = con->status_bar_enabled ? (h + XL1200_STATUS_BAR_HEIGHT) : h;
    w &= ~UINT32_C(1);
    total_h &= ~UINT32_C(1);
    if (w == 0U || total_h == 0U) {
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return IVORY_ERR_IO;
    }

    size_t y_bytes = (size_t)w * (size_t)total_h;
    size_t uv_bytes = (size_t)(w >> 1) * (size_t)(total_h >> 1);
    uint32_t *argb_buf = (uint32_t *)malloc(y_bytes * sizeof(uint32_t));
    uint8_t *y_buf = (uint8_t *)malloc(y_bytes);
    uint8_t *u_buf = (uint8_t *)malloc(uv_bytes);
    uint8_t *v_buf = (uint8_t *)malloc(uv_bytes);
    if (!argb_buf || !y_buf || !u_buf || !v_buf) {
        free(argb_buf);
        free(y_buf);
        free(u_buf);
        free(v_buf);
        fclose(fp);
        return IVORY_ERR_OOM;
    }

    if (fprintf(fp, "YUV4MPEG2 W%u H%u F%u:1 Ip A1:1 C420mpeg2\n", w, total_h, clamped_fps) < 0) {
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
    rec->width = w;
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
    snprintf(rec->path, sizeof(rec->path), "%s", path);

    video_rec_encode_bt601(rec, con, mem);
    if (!video_rec_flush_encoded_frame(rec)) {
        video_rec_stop(rec, NULL, NULL);
        return IVORY_ERR_IO;
    }
    return IVORY_OK;
}

void video_rec_maybe_capture(Xl1200VideoRec *rec, Xl1200Console *con,
                             const IvoryMem *mem, uint32_t cur_clock_us) {
    if (!rec || !rec->active || !rec->fp || !con || !mem) {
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
        video_rec_encode_bt601(rec, con, mem);
        if (!video_rec_flush_encoded_frame(rec)) {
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

    video_rec_encode_bt601(rec, con, mem);
    uint32_t written = 0U;
    while (rec->virtual_us >= rec->next_capture_us && written < 4U) {
        if (!video_rec_flush_encoded_frame(rec)) {
            video_rec_stop(rec, NULL, NULL);
            return;
        }
        rec->next_capture_us += (uint64_t)rec->frame_interval_us;
        written++;
    }
    if (rec->virtual_us >= rec->next_capture_us) {
        rec->next_capture_us = rec->virtual_us + (uint64_t)rec->frame_interval_us;
    }
}

void video_rec_stop(Xl1200VideoRec *rec, Xl1200Console *con, const IvoryMem *mem) {
    if (!rec) {
        return;
    }
    if (rec->active && rec->fp && con && mem) {
        video_rec_encode_bt601(rec, con, mem);
        (void)video_rec_flush_encoded_frame(rec);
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
