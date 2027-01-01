/*
 * SPDX-License-Identifier: MIT
 *
 * sdl_console.c — SDL3 Resizable Letterbox Display (Overscan Trim / Full),
 *                 Authentic XL1200 Status LED Strip (NMI/RST/PAUSE/OFF + Live
 *                 Ethernet & SCSI LEDs + Clickable KM/CD/TAPE Popovers +
 *                 Native SDL3 File Dialogs), Multi-Profile Keymap Engine,
 *                 Hardware Mouse Capture, and Async YUV4MPEG2 (.y4m) Recorder
 *
 * From-scratch implementation documented from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h, ivory_keymap.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - bitsavers/software/genera_8/XL_User_s_Guide.pdf (Figs. 98-100 LEDs)
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 */

#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_shell.h"
#include "ivory_keymap.h"
#include "ivory_ui.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIDEO_CTRL_BOW_MODE   UINT32_C(0x01)
#define VIDEO_CTRL_ENABLE     UINT32_C(0x02)
#define VIDEO_CTRL_BLACK_MODE UINT32_C(0x04)

#define XL1200_VRAM_STRIDE_WORDS UINT32_C(64)

#define ARGB_WHITE UINT32_C(0xFFFFFFFF)
#define ARGB_BLACK UINT32_C(0xFF000000)

/* Authentic Symbolics XL1200 19" P4/P104 Paper-White B&W CRT Palette */
#define CRT_WHITE_R             243U /* #F3F2EC paper-white phosphor */
#define CRT_WHITE_G             242U
#define CRT_WHITE_B             236U
#define CRT_DARK_R              20U  /* #141518 dark phosphor glass */
#define CRT_DARK_G              21U
#define CRT_DARK_B              24U
#define CRT_DECAY_SUBTLE        140U /* ~140/256 phosphor persistence */
#define CRT_DECAY_AUTHENTIC     185U /* ~185/256 phosphor persistence */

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
#define BADGE_KM_INDIGO         UINT32_C(0xFF818CF8)

#define PANEL_BTN_Y_OFF         6
#define PANEL_BTN_H             17

#define COLOR_STANDBY_BG        UINT32_C(0xFF181B20)
#define COLOR_DEFAULT_WIDTH     1280U
#define COLOR_DEFAULT_HEIGHT    1024U
#define COLOR_MAX_DIM           4096U

typedef struct SdlColorHead {
    SDL_WindowID  win_id;
    SDL_Window   *win;
    SDL_Renderer *ren;
    SDL_Texture  *tex;
    SDL_Texture  *tab_tex;       /* Owned by primary window's renderer when tabbed == true */
    uint32_t     *argb;
    uint32_t      fb_w;
    uint32_t      fb_h;
    uint32_t      total_h;
    bool          enabled;
    bool          visible;
    bool          tabbed;        /* Docked into primary window as a tab */
    bool          tab_tex_dirty;
    bool          video_on;
    bool          has_frame;
    SDL_FRect     last_dst_rect;
    SDL_FRect     last_fb_rect;
    uint16_t      last_abs_x;
    uint16_t      last_abs_y;
    char          label[64];
    char          last_title[256];
} SdlColorHead;

typedef struct VideoStatusSnap {
    bool           has_board;
    uint32_t       leds;
    bool           scsi_targets_attached[8];
    uint8_t        scsi_disk_count;
    bool           disk_any_ovl;
    bool           disk_any_rw;
    bool           has_cdrom;
    bool           has_tape;
    uint8_t        tape_target_id;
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

typedef struct SdlReleaseHotkeyState {
    bool    solo_down;
    bool    solo_chorded;
    uint8_t ctrl_held_mask; /* bit 0 = LCTRL, bit 1 = RCTRL */
    uint8_t alt_held_mask;  /* bit 0 = LALT,  bit 1 = RALT  */
} SdlReleaseHotkeyState;

typedef struct SdlConsoleState {
    Xl1200Console     *owner;
    SDL_Window        *window;
    SDL_Renderer      *renderer;
    SDL_Texture       *texture;
    uint32_t          *pixels;
    uint8_t           *crt_phosphor;
    size_t             crt_phosphor_cap;
    bool               crt_decay_active;
    uint32_t           width;
    uint32_t           height;
    uint32_t           vram_h;
    bool               has_presented;
    uint8_t            prev_slb_brightness;
    uint64_t           prev_panel_sig;
    uint8_t            captured_buttons;
    uint8_t            swallow_buttons;
    SdlReleaseHotkeyState release_hk_state;
    Xl1200ScaleMode    scale_mode;
    Xl1200CrtMode      crt_mode;
    Xl1200ReleaseHotkey release_hotkey;
    bool               mouse_captured_local;
    bool               text_input_active;
    SDL_WindowID       text_input_win_id;
    SDL_FRect          last_dst_rect;
    SDL_FRect          last_vram_rect;
    uint16_t           last_bw_abs_x;
    uint16_t           last_bw_abs_y;
    IvoryKeymapState   keymap;
    Xl1200UiCallbacks  ui_cb;
    Xl1200UiOverlay    overlay;
    Xl1200PvMouseSink  pv_mouse;
    uint8_t            tape_target_id;
    char               cdrom_label[128];
    char               tape_label[128];
    /* Multi-head VME Color Display Windows + FrameThrower --color-primary */
    SDL_WindowID       main_win_id;
    SDL_WindowID       captured_win_id;
    bool               color_primary;
    bool               bw_visible;
    bool               bw_tabbed;    /* B&W console docked as tab when color_primary == true */
    SDL_Texture       *bw_tab_tex;   /* Owned by heads[0].ren when bw_tabbed == true */
    int                active_tab;   /* -1 = primary display, 0..7 = color head, -2 = B&W in CCU */
    bool               has_status_snap;
    VideoStatusSnap    last_status_snap;
    VideoLedHoldState  color_led_holds;
    SdlColorHead       heads[SDL_CONSOLE_MAX_COLOR_HEADS];
} SdlConsoleState;

/* Shell-only active state & headless-safe fallbacks */
static SdlConsoleState   *g_sdl_active_state = NULL;
static uint32_t           g_active_keymap_id = (uint32_t)IVORY_KEYMAP_XL1200;
static Xl1200ScaleMode    g_scale_mode = XL1200_SCALE_LINEAR;
static Xl1200CrtMode      g_crt_mode = XL1200_CRT_OFF;
static Xl1200ReleaseHotkey g_release_hotkey = XL1200_RELEASE_RCTRL;
static Xl1200UiCallbacks  g_ui_callbacks = { NULL, NULL, NULL, NULL };
static Xl1200UiOverlay    g_ui_overlay = { NULL, NULL, NULL, NULL };
static Xl1200PvMouseSink  g_pv_mouse_sink = { NULL, NULL, NULL, NULL };
static char               g_cdrom_label[128] = "";
static char               g_tape_label[128] = "";
static uint8_t            g_tape_target_id = 5U;
static int32_t            g_last_right_badge_left_x = 0;
static bool               g_color_enabled[SDL_CONSOLE_MAX_COLOR_HEADS] = {
    false, false, false, false, false, false, false, false
};
static bool               g_color_visible[SDL_CONSOLE_MAX_COLOR_HEADS] = {
    true, true, true, true, true, true, true, true
};
static bool               g_color_tabbed[SDL_CONSOLE_MAX_COLOR_HEADS] = {
    false, false, false, false, false, false, false, false
};
static bool               g_color_primary = false;
static bool               g_bw_visible = true;
static bool               g_bw_tabbed = false;
static int                g_active_tab = -1;

/* Forward declarations for internal helpers */
static void update_all_color_titles(SdlConsoleState *state, const Xl1200Console *con);

static bool state_has_tabbed_displays(const SdlConsoleState *state) {
    if (!state) {
        return false;
    }
    if (state->color_primary && state->bw_visible && state->bw_tabbed) {
        return true;
    }
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        if (h == 0U && state->color_primary) {
            continue;
        }
        if (state->heads[h].enabled && state->heads[h].visible && state->heads[h].tabbed) {
            return true;
        }
    }
    return false;
}

static void state_sanitize_active_tab(SdlConsoleState *state) {
    if (!state) {
        return;
    }
    if (state->active_tab == -1) {
        return;
    }
    if (state->active_tab == -2) {
        if (!state->color_primary || !state->bw_visible || !state->bw_tabbed) {
            state->active_tab = -1;
        }
        return;
    }
    if (state->active_tab >= 0 && state->active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
        uint32_t h = (uint32_t)state->active_tab;
        if ((h == 0U && state->color_primary) ||
            !state->heads[h].enabled || !state->heads[h].visible || !state->heads[h].tabbed) {
            state->active_tab = -1;
        }
        return;
    }
    state->active_tab = -1;
}

static SDL_ScaleMode scale_mode_to_sdl(Xl1200ScaleMode mode) {
    return (mode == XL1200_SCALE_LINEAR) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
}

static void release_hotkey_reset(SdlReleaseHotkeyState *st) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

static void release_hotkey_on_mouse_down(Xl1200ReleaseHotkey hk, SdlReleaseHotkeyState *st) {
    if (!st) {
        return;
    }
    if ((hk == XL1200_RELEASE_RCTRL || hk == XL1200_RELEASE_RALT) && st->solo_down) {
        st->solo_chorded = true;
    }
}

/*
 * Process a KEY_DOWN event against the configured release hotkey.
 * Returns true if capture should release immediately (Ctrl+Alt, F12, ScrollLock).
 * For RCTRL / RALT solo-tap hotkeys, updates solo_down/solo_chorded and returns false.
 */
static bool release_hotkey_check_key_down(Xl1200ReleaseHotkey hk, SdlReleaseHotkeyState *st,
                                          uint32_t scancode, bool is_repeat) {
    if (!st) {
        return false;
    }
    if (scancode == (uint32_t)SDL_SCANCODE_LCTRL) {
        st->ctrl_held_mask |= 0x01U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_RCTRL) {
        st->ctrl_held_mask |= 0x02U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_LALT) {
        st->alt_held_mask |= 0x01U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_RALT) {
        st->alt_held_mask |= 0x02U;
    }

    switch (hk) {
    case XL1200_RELEASE_RCTRL:
        if (scancode == (uint32_t)SDL_SCANCODE_RCTRL) {
            if (!is_repeat) {
                st->solo_down = true;
                st->solo_chorded = false;
            }
        } else if (st->solo_down) {
            st->solo_chorded = true;
        }
        return false;
    case XL1200_RELEASE_RALT:
        if (scancode == (uint32_t)SDL_SCANCODE_RALT) {
            if (!is_repeat) {
                st->solo_down = true;
                st->solo_chorded = false;
            }
        } else if (st->solo_down) {
            st->solo_chorded = true;
        }
        return false;
    case XL1200_RELEASE_CTRL_ALT:
        return (!is_repeat && st->ctrl_held_mask != 0U && st->alt_held_mask != 0U);
    case XL1200_RELEASE_F12:
        return (!is_repeat && scancode == (uint32_t)SDL_SCANCODE_F12);
    case XL1200_RELEASE_SCROLLLOCK:
        return (!is_repeat && scancode == (uint32_t)SDL_SCANCODE_SCROLLLOCK);
    default:
        return false;
    }
}

/*
 * Process a KEY_UP event against the configured release hotkey.
 * Returns true if a solo tap of RCTRL or RALT completed.
 */
static bool release_hotkey_check_key_up(Xl1200ReleaseHotkey hk, SdlReleaseHotkeyState *st,
                                        uint32_t scancode) {
    if (!st) {
        return false;
    }
    if (scancode == (uint32_t)SDL_SCANCODE_LCTRL) {
        st->ctrl_held_mask &= (uint8_t)~0x01U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_RCTRL) {
        st->ctrl_held_mask &= (uint8_t)~0x02U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_LALT) {
        st->alt_held_mask &= (uint8_t)~0x01U;
    } else if (scancode == (uint32_t)SDL_SCANCODE_RALT) {
        st->alt_held_mask &= (uint8_t)~0x02U;
    }

    if (hk == XL1200_RELEASE_RCTRL && scancode == (uint32_t)SDL_SCANCODE_RCTRL) {
        bool solo = st->solo_down && !st->solo_chorded;
        st->solo_down = false;
        st->solo_chorded = false;
        return solo;
    }
    if (hk == XL1200_RELEASE_RALT && scancode == (uint32_t)SDL_SCANCODE_RALT) {
        bool solo = st->solo_down && !st->solo_chorded;
        st->solo_down = false;
        st->solo_chorded = false;
        return solo;
    }
    return false;
}

/*
 * Authentic Symbolics XL1200 19" P4/P104 Paper-White B&W CRT presentation pass.
 * Operates strictly on the display presentation buffer (never on raw hardware
 * screenshots or Y4M recordings).
 * Returns true if any unlit phosphor pixels are still decaying (afterglow active).
 */
static bool crt_apply_pass(Xl1200CrtMode mode, uint32_t *argb, uint8_t *phosphor,
                           uint32_t width, uint32_t vram_h) {
    if (mode == XL1200_CRT_OFF || !argb || !phosphor || width == 0U || vram_h == 0U) {
        return false;
    }

    const uint32_t decay = (mode == XL1200_CRT_AUTHENTIC) ? CRT_DECAY_AUTHENTIC : CRT_DECAY_SUBTLE;
    const uint32_t side_w = (mode == XL1200_CRT_AUTHENTIC) ? 2U : 1U;
    const uint32_t center_w = 16U - (2U * side_w);
    const uint32_t scan_odd = (mode == XL1200_CRT_AUTHENTIC) ? 235U : 246U;
    const uint32_t vig_strength = (mode == XL1200_CRT_AUTHENTIC) ? 20U : 10U;

    const size_t total_px = (size_t)width * (size_t)vram_h;
    bool any_decaying = false;
    for (size_t i = 0U; i < total_px; i++) {
        bool lit = (argb[i] & 0xFFU) >= 0x80U;
        if (lit) {
            phosphor[i] = 255U;
        } else {
            uint8_t prev = phosphor[i];
            uint8_t cur = (uint8_t)(((uint32_t)prev * decay) >> 8);
            phosphor[i] = cur;
            if (cur > 0U) {
                any_decaying = true;
            }
        }
    }

    uint16_t x_sq_lut[2048];
    uint32_t lut_n = (width < 2048U) ? width : 2048U;
    for (uint32_t x = 0U; x < lut_n; x++) {
        int32_t dx = ((int32_t)(x * 2U) - (int32_t)width) * 128 / (int32_t)width;
        x_sq_lut[x] = (uint16_t)(dx * dx);
    }

    for (uint32_t y = 0U; y < vram_h; y++) {
        int32_t dy = ((int32_t)(y * 2U) - (int32_t)vram_h) * 128 / (int32_t)vram_h;
        uint32_t dy2 = (uint32_t)(dy * dy);
        uint32_t row_mod = ((y & 1U) != 0U) ? scan_odd : 256U;
        const uint8_t *prow = phosphor + (size_t)y * (size_t)width;
        uint32_t *drow = argb + (size_t)y * (size_t)width;

        for (uint32_t x = 0U; x < width; x++) {
            uint32_t p_l = (x > 0U) ? (uint32_t)prow[x - 1U] : (uint32_t)prow[x];
            uint32_t p_c = (uint32_t)prow[x];
            uint32_t p_r = (x + 1U < width) ? (uint32_t)prow[x + 1U] : (uint32_t)prow[x];
            uint32_t val = (p_l * side_w + p_c * center_w + p_r * side_w + 8U) >> 4;

            uint32_t dx2;
            if (x < 2048U) {
                dx2 = (uint32_t)x_sq_lut[x];
            } else {
                int32_t dx = ((int32_t)(x * 2U) - (int32_t)width) * 128 / (int32_t)width;
                dx2 = (uint32_t)(dx * dx);
            }
            uint32_t r2 = dx2 + dy2;
            uint32_t vig = 256U - ((r2 * vig_strength) >> 15);
            uint32_t mod = (row_mod * vig) >> 8;

            uint32_t r = ((CRT_DARK_R + (((CRT_WHITE_R - CRT_DARK_R) * val) >> 8)) * mod) >> 8;
            uint32_t g = ((CRT_DARK_G + (((CRT_WHITE_G - CRT_DARK_G) * val) >> 8)) * mod) >> 8;
            uint32_t b = ((CRT_DARK_B + (((CRT_WHITE_B - CRT_DARK_B) * val) >> 8)) * mod) >> 8;
            drow[x] = UINT32_C(0xFF000000) | (r << 16) | (g << 8) | b;
        }
    }

    return any_decaying;
}

/* ========================================================================== *
 * Test-Only Introspection Hooks (shell-only, zero ABI impact)                *
 * ========================================================================== */

int32_t sdl_console_last_right_badge_left_x(void) {
    return g_last_right_badge_left_x;
}

/*
 * Map authentic Symbolics SLB 8-bit inverted CRT brightness (1=brightest,
 * 255=darkest/off, default 70) to SDL_SetTextureColorMod luminance (0..255).
 * Values 1..254 map linearly across 255..38 (~15% floor); 255 blanks to 0.
 */
static uint8_t slb_brightness_to_color_mod(uint8_t slb_brightness) {
    if (slb_brightness <= 1U) {
        return 255U;
    }
    if (slb_brightness >= 255U) {
        return 0U;
    }
    uint32_t delta = (uint32_t)(slb_brightness - 1U);
    uint32_t mod = 255U - ((delta * (255U - 38U) + 126U) / 253U);
    return (uint8_t)mod;
}

uint8_t sdl_console_test_brightness_mod(uint8_t slb_brightness) {
    return slb_brightness_to_color_mod(slb_brightness);
}

bool sdl_console_test_apply_crt(Xl1200CrtMode mode, uint32_t *argb, uint8_t *phosphor,
                                uint32_t width, uint32_t vram_h) {
    return crt_apply_pass(mode, argb, phosphor, width, vram_h);
}

static SdlReleaseHotkeyState g_test_release_hk_state;

bool sdl_console_test_release_hotkey_step(Xl1200ReleaseHotkey hk, bool reset,
                                          uint32_t scancode, bool is_down,
                                          bool is_repeat, bool mouse_down) {
    if (reset) {
        release_hotkey_reset(&g_test_release_hk_state);
    }
    if (mouse_down) {
        release_hotkey_on_mouse_down(hk, &g_test_release_hk_state);
        return false;
    }
    if (is_down) {
        return release_hotkey_check_key_down(hk, &g_test_release_hk_state, scancode, is_repeat);
    }
    return release_hotkey_check_key_up(hk, &g_test_release_hk_state, scancode);
}

/* ========================================================================== *
 * Keymap & UI Callback Management                                            *
 * ========================================================================== */

static void keymap_emit_to_console(void *ctx, uint16_t slb_packet) {
    Xl1200Console *con = (Xl1200Console *)ctx;
    if (con && con->input_sink.on_key != NULL) {
        con->input_sink.on_key(con->input_sink.ctx, con, slb_packet);
    }
}

static void extract_basename(const char *path, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if (!path || path[0] == '\0') {
        out[0] = '\0';
        return;
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    snprintf(out, cap, "%s", base);
}

void sdl_console_set_overlay(Xl1200Console *con, const Xl1200UiOverlay *ov) {
    if (ov) {
        g_ui_overlay = *ov;
    } else {
        memset(&g_ui_overlay, 0, sizeof(g_ui_overlay));
    }
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state->overlay = g_ui_overlay;
    }
}

void sdl_console_set_pv_mouse_sink(Xl1200Console *con, const Xl1200PvMouseSink *sink) {
    if (sink) {
        g_pv_mouse_sink = *sink;
    } else {
        memset(&g_pv_mouse_sink, 0, sizeof(g_pv_mouse_sink));
    }
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state->pv_mouse = g_pv_mouse_sink;
    }
}

bool sdl_console_clipboard_get(char *dst, size_t cap, size_t *out_len) {
    if (out_len) {
        *out_len = 0U;
    }
    if (!dst || cap == 0U) {
        return false;
    }
    dst[0] = '\0';
    if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0U) {
        return false;
    }
    char *text = SDL_GetClipboardText();
    if (!text) {
        return false;
    }
    size_t len = strlen(text);
    if (len >= cap) {
        len = cap - 1U;
    }
    if (len > 0U) {
        memcpy(dst, text, len);
    }
    dst[len] = '\0';
    SDL_free(text);
    if (out_len) {
        *out_len = len;
    }
    return true;
}

bool sdl_console_clipboard_set(const char *text, size_t len) {
    if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0U) {
        return false;
    }
    if (!text || len == 0U) {
        return SDL_SetClipboardText("");
    }
    char *tmp = (char *)malloc(len + 1U);
    if (!tmp) {
        return false;
    }
    memcpy(tmp, text, len);
    tmp[len] = '\0';
    bool ok = SDL_SetClipboardText(tmp);
    free(tmp);
    return ok;
}

void sdl_console_set_ui_callbacks(Xl1200Console *con, const Xl1200UiCallbacks *cb) {
    if (cb) {
        g_ui_callbacks = *cb;
    } else {
        memset(&g_ui_callbacks, 0, sizeof(g_ui_callbacks));
    }
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state->ui_cb = g_ui_callbacks;
    }
}

void sdl_console_set_keymap(Xl1200Console *con, uint32_t keymap_id) {
    if (keymap_id >= (uint32_t)IVORY_KEYMAP_COUNT) {
        return;
    }
    g_active_keymap_id = keymap_id;
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        ivory_keymap_set_profile(&state->keymap, (IvoryKeymapId)keymap_id,
                                 keymap_emit_to_console, con);
    }
}

uint32_t sdl_console_get_keymap(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return (uint32_t)state->keymap.profile;
    }
    return g_active_keymap_id;
}

static bool g_powered_off = false;

void sdl_console_set_powered_off(Xl1200Console *con, bool powered_off) {
    (void)con;
    g_powered_off = powered_off;
    if (con) {
        __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
    }
}

void sdl_console_set_scale_mode(Xl1200Console *con, Xl1200ScaleMode mode) {
    if ((unsigned)mode > (unsigned)XL1200_SCALE_INTEGER) {
        return;
    }
    g_scale_mode = mode;
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state->scale_mode = mode;
        SDL_ScaleMode sdl_sm = scale_mode_to_sdl(mode);
        if (state->texture) {
            (void)SDL_SetTextureScaleMode(state->texture, sdl_sm);
        }
        for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
            if (state->heads[h].tex) {
                (void)SDL_SetTextureScaleMode(state->heads[h].tex, sdl_sm);
            }
            if (state->heads[h].tab_tex) {
                (void)SDL_SetTextureScaleMode(state->heads[h].tab_tex, sdl_sm);
            }
        }
        if (state->bw_tab_tex) {
            (void)SDL_SetTextureScaleMode(state->bw_tab_tex, sdl_sm);
        }
        __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
    }
}

Xl1200ScaleMode sdl_console_get_scale_mode(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->scale_mode;
    }
    return g_scale_mode;
}

void sdl_console_resize_native_1x(Xl1200Console *con) {
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    if (state->color_primary && state->heads[0].win) {
        SdlColorHead *hd = &state->heads[0];
        if ((SDL_GetWindowFlags(hd->win) & SDL_WINDOW_FULLSCREEN) != 0U) {
            (void)SDL_SetWindowFullscreen(hd->win, false);
        }
        uint32_t w = (hd->fb_w > 0U) ? hd->fb_w : COLOR_DEFAULT_WIDTH;
        uint32_t th = (hd->total_h > 0U) ? hd->total_h
                                         : ((hd->fb_h > 0U) ? hd->fb_h : COLOR_DEFAULT_HEIGHT);
        int top_h = (state->overlay.render != NULL)
                        ? (XL1200_TOP_MENUBAR_HEIGHT +
                           (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0))
                        : 0;
        (void)SDL_SetWindowSize(hd->win, (int)w, (int)th + top_h);
    } else if (state->window) {
        if ((SDL_GetWindowFlags(state->window) & SDL_WINDOW_FULLSCREEN) != 0U) {
            (void)SDL_SetWindowFullscreen(state->window, false);
        }
        int top_h = (!state->color_primary && state->overlay.render != NULL)
                        ? (XL1200_TOP_MENUBAR_HEIGHT +
                           (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0))
                        : 0;
        (void)SDL_SetWindowSize(state->window, (int)state->width, (int)state->height + top_h);
    }
}

void sdl_console_set_crt_mode(Xl1200Console *con, Xl1200CrtMode mode) {
    if ((unsigned)mode > (unsigned)XL1200_CRT_AUTHENTIC) {
        return;
    }
    g_crt_mode = mode;
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        if (state->crt_mode != mode) {
            if (state->crt_mode == XL1200_CRT_OFF && state->crt_phosphor &&
                state->crt_phosphor_cap > 0U) {
                memset(state->crt_phosphor, 0, state->crt_phosphor_cap);
            }
            state->crt_mode = mode;
            state->crt_decay_active = false;
            state->has_presented = false;
            __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
        }
    }
}

Xl1200CrtMode sdl_console_get_crt_mode(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->crt_mode;
    }
    return g_crt_mode;
}

void sdl_console_set_release_hotkey(Xl1200Console *con, Xl1200ReleaseHotkey hk) {
    if ((unsigned)hk > (unsigned)XL1200_RELEASE_SCROLLLOCK) {
        return;
    }
    g_release_hotkey = hk;
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state->release_hotkey = hk;
        release_hotkey_reset(&state->release_hk_state);
        update_all_color_titles(state, con);
    }
}

Xl1200ReleaseHotkey sdl_console_get_release_hotkey(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->release_hotkey;
    }
    return g_release_hotkey;
}

const char *sdl_console_release_hotkey_label(Xl1200ReleaseHotkey hk) {
    switch (hk) {
    case XL1200_RELEASE_RCTRL:      return "Right-Ctrl";
    case XL1200_RELEASE_RALT:       return "Right-Alt";
    case XL1200_RELEASE_CTRL_ALT:   return "Ctrl+Alt";
    case XL1200_RELEASE_F12:        return "F12";
    case XL1200_RELEASE_SCROLLLOCK: return "Scroll Lock";
    default:                        return "Right-Ctrl";
    }
}

void sdl_console_set_media_label(Xl1200Console *con, uint8_t target_id, const char *path_or_null) {
    char base[128];
    extract_basename(path_or_null, base, sizeof(base));
    if (target_id == 4U) {
        snprintf(g_cdrom_label, sizeof(g_cdrom_label), "%s", base);
        if (con && con->sdl_handle) {
            SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
            snprintf(state->cdrom_label, sizeof(state->cdrom_label), "%s", base);
        }
    } else {
        snprintf(g_tape_label, sizeof(g_tape_label), "%s", base);
        if (base[0] != '\0' && target_id <= 6U) {
            g_tape_target_id = target_id;
        }
        if (con && con->sdl_handle) {
            SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
            snprintf(state->tape_label, sizeof(state->tape_label), "%s", base);
            if (base[0] != '\0' && target_id <= 6U) {
                state->tape_target_id = target_id;
            }
        }
    }
}

/* ========================================================================== *
 * Viewport Resolution (Overscan Trim vs Full 1152x880)                       *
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
    static const uint8_t g_comma[7]    = {0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x08};
    static const uint8_t g_under[7]    = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F};
    static const uint8_t g_lx[7]       = {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11};
    static const uint8_t g_question[7] = {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04};
    static const uint8_t g_lparen[7]   = {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02};
    static const uint8_t g_rparen[7]   = {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08};
    static const uint8_t g_lbrack[7]   = {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E};
    static const uint8_t g_rbrack[7]   = {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E};
    static const uint8_t g_star[7]     = {0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00};
    static const uint8_t g_lt[7]       = {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t g_gt[7]       = {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08};
    static const uint8_t g_apos[7]     = {0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00};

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
    case '+':  return g_plus;
    case '-':  return g_minus;
    case ':':  return g_colon;
    case '/':  return g_slash;
    case '.':  return g_dot;
    case ',':  return g_comma;
    case '_':  return g_under;
    case '?':  return g_question;
    case '(':  return g_lparen;
    case ')':  return g_rparen;
    case '[':  return g_lbrack;
    case ']':  return g_rbrack;
    case '*':  return g_star;
    case '<':  return g_lt;
    case '>':  return g_gt;
    case '\'': return g_apos;
    default:   return g_space;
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

static void draw_text5x7_clipped(uint32_t *dst, uint32_t w, uint32_t h,
                                 int32_t x, int32_t y, int32_t max_x,
                                 const char *text, uint32_t color) {
    if (!text) {
        return;
    }
    int32_t cur_x = x;
    for (const char *p = text; *p != '\0'; p++) {
        if (cur_x + 5 > max_x) {
            break;
        }
        char ch = *p;
        if (ch == 'x' && !(p > text && p[-1] >= '0' && p[-1] <= '9')) {
            ch = 'X';
        }
        const uint8_t *glyph = font5x7_glyph(ch);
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

static void draw_text5x7(uint32_t *dst, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, const char *text, uint32_t color) {
    draw_text5x7_clipped(dst, w, h, x, y, (int32_t)w, text, color);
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

/*
 * Compact right-aligned status bar badge (2px border+pad on each side, 3px gap).
 * Fits worst-case combination (PAUSED + LED:0xF + NET:USR + TAPE + CD:- +
 * DISK:OVL + KM:SUN4) clear of the left-side LEDs at 1024px trimmed width.
 */
static int32_t draw_badge_right(uint32_t *dst, uint32_t w, uint32_t h,
                                int32_t right_x, int32_t bar_y,
                                const char *label, uint32_t fill_color,
                                uint32_t border_color, uint32_t text_color) {
    int32_t tw = (int32_t)text5x7_width(label);
    int32_t pill_w = tw + 4;
    int32_t pill_x = right_x - pill_w;
    draw_pill(dst, w, h, pill_x, bar_y, pill_w, label, fill_color, border_color, text_color);
    return pill_x - 3;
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
    out->tape_target_id = g_tape_target_id;
    const MerlinBoard *board = mem ? mem->board : NULL;
    if (!board) {
        return;
    }
    out->has_board = true;
    out->leds = board->leds;
    bool found_tape = false;
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS && i < 8U; i++) {
        const ScsiDiskTarget *t = &board->scsi.targets[i];
        out->scsi_targets_attached[i] = t->attached;
        if (!t->attached) {
            continue;
        }
        if (t->kind == SCSI_DEV_TAPE) {
            out->has_tape = true;
            if (!found_tape && i <= 6U) {
                out->tape_target_id = (uint8_t)i;
                found_tape = true;
            }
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

static int32_t render_status_bar_snap(bool powered_off, bool cpu_halted, bool cpu_paused,
                                      bool mouse_captured, uint32_t keymap_id,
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

    /* Section 1: PANEL (Fig. 98) — passive PWR LED */
    draw_text5x7(dst, w, total_h, 14, ty, "PANEL", BAR_HEADER_COLOR);
    draw_led_dot(dst, w, total_h, 58, cy, true,
                 LED_GREEN_ON, LED_GREEN_OFF, LED_GREEN_SPECULAR);
    draw_text5x7(dst, w, total_h, 68, ty, "PWR", BAR_LABEL_COLOR);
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

    /*
     * Section 4: Right-aligned passive hardware & media status pills (right-to-left):
     *   [CAP] [HALT|PAUSED] [LED:0xX] [NET:*] [TAPE|TP:-] [CD|CD:-] [DISK|NxDISK] [KM:<TAG>]
     */
    int32_t right_x = (int32_t)w - 8;

    if (mouse_captured) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "CAP", BADGE_BG_DARK, BADGE_CYAN, BADGE_CYAN);
    }

    if (powered_off) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "POWER OFF", BADGE_AMBER, BADGE_AMBER, BADGE_TEXT_DARK);
    } else if (cpu_halted) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "HALT", BADGE_HALT_RED, BADGE_HALT_RED, ARGB_WHITE);
    } else if (cpu_paused) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "PAUSED", BADGE_AMBER, BADGE_AMBER, BADGE_TEXT_DARK);
    }

    char led_buf[16];
    snprintf(led_buf, sizeof(led_buf), "LED:0x%X", (unsigned)(leds & 0x0FU));
    right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                               led_buf, BADGE_BG_DARK, BAR_TOP_BORDER_COLOR,
                               BADGE_TEXT_LIGHT);

    if (snap && snap->has_board && snap->eth_backend != ETH_BACKEND_NONE) {
        const char *net_lbl = (snap->eth_backend == ETH_BACKEND_USER) ? "NET:USR"
                            : (snap->eth_backend == ETH_BACKEND_TAP)  ? "NET:TAP"
                                                                      : "NET:PKT";
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   net_lbl, BADGE_BG_DARK, BADGE_CYAN, BADGE_CYAN);
    }

    bool has_tape = (snap && snap->has_board && snap->has_tape);
    if (has_tape) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "TAPE", BADGE_BG_DARK, BADGE_AMBER, BADGE_AMBER);
    } else {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "TP:-", BADGE_BG_DARK, BAR_TOP_BORDER_COLOR, BADGE_MUTED);
    }

    bool has_cdrom = (snap && snap->has_board && snap->has_cdrom);
    if (has_cdrom) {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "CD", BADGE_CD_GREEN, BADGE_CD_GREEN, BADGE_TEXT_DARK);
    } else {
        right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                                   "CD:-", BADGE_BG_DARK, BAR_TOP_BORDER_COLOR, BADGE_MUTED);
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

    const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)keymap_id);
    char km_buf[16];
    snprintf(km_buf, sizeof(km_buf), "KM:%s", (kinfo && kinfo->badge_tag) ? kinfo->badge_tag : "XL");
    right_x = draw_badge_right(dst, w, total_h, right_x, (int32_t)bar_y,
                               km_buf, BADGE_BG_DARK, BADGE_KM_INDIGO, BADGE_TEXT_LIGHT);

    return right_x + 3;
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

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    uint32_t km_id = state ? (uint32_t)state->keymap.profile : g_active_keymap_id;

    int32_t leftmost_x = render_status_bar_snap(g_powered_off, con->cpu_halted, con->cpu_paused,
                                                con->mouse_captured, km_id,
                                                &snap, &holds,
                                                dst, w, total_h, bar_y);

    g_last_right_badge_left_x = leftmost_x;

    con->last_scsi_activity = holds.last_scsi_activity;
    con->scsi_led_hold = holds.scsi_led_hold;
    con->last_eth_tx = holds.last_eth_tx;
    con->last_eth_rx = holds.last_eth_rx;
    con->last_eth_cd = holds.last_eth_cd;
    con->eth_tx_hold = holds.eth_tx_hold;
    con->eth_rx_hold = holds.eth_rx_hold;
    con->eth_cd_hold = holds.eth_cd_hold;

    if (state) {
        state->tape_target_id = snap.tape_target_id;
    }
}

/* ========================================================================== *
 * SDL3 Scancode & Mouse Mapping                                              *
 * ========================================================================== */

int sdl_console_scancode_to_symbolics_key(uint32_t sdl_scancode) {
    return ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, sdl_scancode, false);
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

static void compute_scaled_rect_offset(float ox, float oy,
                                       float area_w, float area_h,
                                       uint32_t fb_w, uint32_t fb_h,
                                       Xl1200ScaleMode mode,
                                       SDL_FRect *out_rect) {
    if (area_w <= 0.0f || area_h <= 0.0f || fb_w == 0U || fb_h == 0U) {
        out_rect->x = ox;
        out_rect->y = oy;
        out_rect->w = (float)fb_w;
        out_rect->h = (float)fb_h;
        return;
    }
    float sx = area_w / (float)fb_w;
    float sy = area_h / (float)fb_h;
    float scale = (sx < sy) ? sx : sy;
    bool snap_int = false;
    if (mode == XL1200_SCALE_INTEGER && scale >= 1.0f) {
        int iscale = (int)scale;
        if (iscale < 1) {
            iscale = 1;
        }
        scale = (float)iscale;
        snap_int = true;
    }
    float rw = (float)fb_w * scale;
    float rh = (float)fb_h * scale;
    float rx = ox + (area_w - rw) * 0.5f;
    float ry = oy + (area_h - rh) * 0.5f;
    if (snap_int) {
        rx = (float)(int)rx;
        ry = (float)(int)ry;
    }
    out_rect->x = rx;
    out_rect->y = ry;
    out_rect->w = rw;
    out_rect->h = rh;
}

void sdl_console_test_compute_rect(float area_w, float area_h,
                                   uint32_t fb_w, uint32_t fb_h,
                                   Xl1200ScaleMode mode,
                                   float *out_x, float *out_y,
                                   float *out_w, float *out_h) {
    SDL_FRect r;
    compute_scaled_rect_offset(0.0f, 0.0f, area_w, area_h, fb_w, fb_h, mode, &r);
    if (out_x) *out_x = r.x;
    if (out_y) *out_y = r.y;
    if (out_w) *out_w = r.w;
    if (out_h) *out_h = r.h;
}

static void query_window_hidpi_metrics(SDL_Window *win, SDL_Renderer *ren,
                                       int fallback_w, int fallback_h,
                                       int *out_win_w, int *out_win_h,
                                       int *out_phys_w, int *out_phys_h,
                                       float *out_sx, float *out_sy) {
    int lw = fallback_w;
    int lh = fallback_h;
    if (win) {
        int gw = 0;
        int gh = 0;
        if (SDL_GetWindowSize(win, &gw, &gh) && gw > 0 && gh > 0) {
            lw = gw;
            lh = gh;
        }
    }
    int pw = lw;
    int ph = lh;
    if (ren) {
        int rw = 0;
        int rh = 0;
        if (SDL_GetCurrentRenderOutputSize(ren, &rw, &rh) && rw > 0 && rh > 0) {
            pw = rw;
            ph = rh;
        }
    }
    float sx = (lw > 0) ? ((float)pw / (float)lw) : 1.0f;
    float sy = (lh > 0) ? ((float)ph / (float)lh) : 1.0f;
    if (sx <= 0.0f) {
        sx = 1.0f;
    }
    if (sy <= 0.0f) {
        sy = 1.0f;
    }
    if (out_win_w) *out_win_w = lw;
    if (out_win_h) *out_win_h = lh;
    if (out_phys_w) *out_phys_w = pw;
    if (out_phys_h) *out_phys_h = ph;
    if (out_sx) *out_sx = sx;
    if (out_sy) *out_sy = sy;
}

static void compute_console_rects_hidpi(const SdlConsoleState *state,
                                        int phys_w, int phys_h,
                                        float sx, float sy,
                                        bool is_fullscreen,
                                        bool include_menubar,
                                        SDL_FRect *out_phys_dst,
                                        SDL_FRect *out_log_dst,
                                        SDL_FRect *out_log_vram) {
    bool has_overlay = include_menubar && (state->overlay.render != NULL);
    int top_log = (is_fullscreen || !has_overlay)
                      ? 0
                      : (XL1200_TOP_MENUBAR_HEIGHT +
                         (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0));
    float top_phys = (float)top_log * sy;
    float avail_phys_h = ((float)phys_h > top_phys) ? ((float)phys_h - top_phys) : 1.0f;
    SDL_FRect phys_dst;
    compute_scaled_rect_offset(0.0f, top_phys, (float)phys_w, avail_phys_h,
                               state->width, state->height, state->scale_mode, &phys_dst);
    if (out_phys_dst) {
        *out_phys_dst = phys_dst;
    }
    SDL_FRect log_dst;
    log_dst.x = phys_dst.x / sx;
    log_dst.y = phys_dst.y / sy;
    log_dst.w = phys_dst.w / sx;
    log_dst.h = phys_dst.h / sy;
    if (out_log_dst) {
        *out_log_dst = log_dst;
    }
    if (out_log_vram) {
        out_log_vram->x = log_dst.x;
        out_log_vram->y = log_dst.y;
        out_log_vram->w = log_dst.w;
        out_log_vram->h = (state->height > 0U)
                              ? (log_dst.h * ((float)state->vram_h / (float)state->height))
                              : log_dst.h;
    }
}

bool sdl_console_get_vram_rect(const Xl1200Console *con,
                               float *x, float *y, float *w, float *h) {
    if (!con || !con->sdl_handle) {
        return false;
    }
    const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
    SDL_FRect vr = state->color_primary ? state->heads[0].last_fb_rect : state->last_vram_rect;
    if (vr.w <= 0.0f || vr.h <= 0.0f) {
        int win_w = (int)state->width;
        int win_h = (int)state->height + XL1200_TOP_MENUBAR_HEIGHT;
        int phys_w = win_w;
        int phys_h = win_h;
        float sx = 1.0f;
        float sy = 1.0f;
        bool is_fs = false;
        if (state->window) {
            query_window_hidpi_metrics(state->window, state->renderer,
                                       win_w, win_h,
                                       &win_w, &win_h, &phys_w, &phys_h, &sx, &sy);
            is_fs = (SDL_GetWindowFlags(state->window) & SDL_WINDOW_FULLSCREEN) != 0U;
        }
        compute_console_rects_hidpi(state, phys_w, phys_h, sx, sy, is_fs,
                                    !state->color_primary, NULL, NULL, &vr);
    }
    if (x) {
        *x = vr.x;
    }
    if (y) {
        *y = vr.y;
    }
    if (w) {
        *w = vr.w;
    }
    if (h) {
        *h = vr.h;
    }
    return true;
}

static uint64_t compute_panel_sig(const Xl1200Console *con, const IvoryMem *mem) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    const uint64_t prime = UINT64_C(0x00000100000001B3);
    const MerlinBoard *board = mem ? mem->board : NULL;
    const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;

    uint64_t vals[10];
    vals[0] = (uint64_t)con->video_ctrl |
              ((uint64_t)(con->cpu_halted ? 1U : 0U) << 32) |
              ((uint64_t)(con->cpu_paused ? 1U : 0U) << 33) |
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
    uint32_t km_id = state ? (uint32_t)state->keymap.profile : g_active_keymap_id;
    vals[9] = (uint64_t)km_id;

    for (size_t i = 0U; i < 10U; i++) {
        h ^= vals[i];
        h *= prime;
    }
    return h;
}

static SDL_Window *find_window_by_id(const SdlConsoleState *state, SDL_WindowID wid) {
    if (!state || wid == 0U) {
        return NULL;
    }
    if (state->main_win_id != 0U && wid == state->main_win_id) {
        return state->window;
    }
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        if (state->heads[h].win_id != 0U && wid == state->heads[h].win_id) {
            return state->heads[h].win;
        }
    }
    return NULL;
}

static void stop_active_text_input(SdlConsoleState *state) {
    if (!state || !state->text_input_active) {
        return;
    }
    SDL_Window *tw = find_window_by_id(state, state->text_input_win_id);
    if (!tw) {
        tw = state->window;
    }
    if (tw) {
        (void)SDL_StopTextInput(tw);
    }
    state->text_input_active = false;
    state->text_input_win_id = 0U;
}

static void sync_text_input_for_window(SdlConsoleState *state, SDL_Window *win,
                                       SDL_WindowID wid, bool want_text) {
    if (!state) {
        return;
    }
    bool should_text = want_text && !state->mouse_captured_local && win != NULL;
    if (should_text) {
        if (state->text_input_active && state->text_input_win_id != wid) {
            stop_active_text_input(state);
        }
        if (!state->text_input_active) {
            (void)SDL_StartTextInput(win);
            state->text_input_active = true;
            state->text_input_win_id = wid;
        }
    } else if (state->text_input_active &&
               (state->text_input_win_id == wid || state->text_input_win_id == 0U)) {
        stop_active_text_input(state);
    }
}

static void update_color_head_title(SdlConsoleState *state, uint32_t h,
                                    const Xl1200Console *con) {
    if (!state || h >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    SdlColorHead *hd = &state->heads[h];
    if (!hd->win) {
        return;
    }
    const char *board_lbl = (hd->label[0] != '\0')
                                ? hd->label
                                : ((h == 0U && state->color_primary) ? "FrameThrower CCU"
                                                                     : "Color Monitor");
    bool is_primary = (h == 0U && state->color_primary);
    bool pv_abs = (state->pv_mouse.is_abs_active != NULL &&
                   state->pv_mouse.is_abs_active(state->pv_mouse.ctx));
    bool captured_here = (con && con->mouse_captured &&
                          state->captured_win_id != 0U &&
                          state->captured_win_id == hd->win_id);
    const char *hk_lbl = sdl_console_release_hotkey_label(state->release_hotkey);
    char title[256];
    if (is_primary) {
        if (pv_abs) {
            snprintf(title, sizeof(title),
                     "Symbolics XL1200 — %.48s [Primary Console%s | IVPV Seamless Mouse]",
                     board_lbl, hd->video_on ? "" : " — Standby");
        } else if (captured_here) {
            snprintf(title, sizeof(title),
                     "Symbolics XL1200 — %.48s [Primary Console%s | MOUSE CAPTURED — %.24s release]",
                     board_lbl, hd->video_on ? "" : " — Standby", hk_lbl);
        } else {
            snprintf(title, sizeof(title),
                     "Symbolics XL1200 — %.48s [Primary Console%s | Click to capture mouse]",
                     board_lbl, hd->video_on ? "" : " — Standby");
        }
    } else if (pv_abs) {
        snprintf(title, sizeof(title),
                 "Symbolics XL1200 — %.48s (Head %u)%s [IVPV Seamless Mouse]",
                 board_lbl, (unsigned)(h + 1U),
                 hd->video_on ? "" : " [Standby — Video Off]");
    } else if (!hd->video_on) {
        if (captured_here) {
            snprintf(title, sizeof(title),
                     "Symbolics XL1200 — %.48s [Standby — Video Off] "
                     "[MOUSE CAPTURED — %.24s release | Function-X switch screen]",
                     board_lbl, hk_lbl);
        } else {
            snprintf(title, sizeof(title),
                     "Symbolics XL1200 — %.48s [Standby — Video Off] "
                     "[Click to capture mouse | %.24s release | Function-X switch screen]",
                     board_lbl, hk_lbl);
        }
    } else if (captured_here) {
        snprintf(title, sizeof(title),
                 "Symbolics XL1200 — %.48s "
                 "[MOUSE CAPTURED — %.24s release | Function-X switch screen]",
                 board_lbl, hk_lbl);
    } else {
        snprintf(title, sizeof(title),
                 "Symbolics XL1200 — %.48s "
                 "[Click to capture mouse | %.24s release | Function-X switch screen]",
                 board_lbl, hk_lbl);
    }
    if (strcmp(hd->last_title, title) != 0) {
        memcpy(hd->last_title, title, sizeof(hd->last_title));
        (void)SDL_SetWindowTitle(hd->win, title);
    }
}

static void update_all_color_titles(SdlConsoleState *state, const Xl1200Console *con) {
    if (!state) {
        return;
    }
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        if (state->heads[h].win) {
            update_color_head_title(state, h, con);
        }
    }
}

static void release_mouse_capture(SdlConsoleState *state, Xl1200Console *con) {
    if (state) {
        state->captured_buttons = 0U;
        state->swallow_buttons = 0U;
        state->mouse_captured_local = false;
        if (con) {
            ivory_keymap_release_all(&state->keymap, keymap_emit_to_console, con);
        }
    }
    if (!con || !con->mouse_captured) {
        if (state) {
            state->captured_win_id = 0U;
            update_all_color_titles(state, con);
        }
        return;
    }
    if (state) {
        SDL_Window *cap_win = find_window_by_id(state, state->captured_win_id);
        if (cap_win) {
            (void)SDL_SetWindowRelativeMouseMode(cap_win, false);
        } else {
            if (state->window) {
                (void)SDL_SetWindowRelativeMouseMode(state->window, false);
            }
            for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                if (state->heads[h].win) {
                    (void)SDL_SetWindowRelativeMouseMode(state->heads[h].win, false);
                }
            }
        }
        state->captured_win_id = 0U;
    }
    con->mouse_captured = false;
    if (state) {
        update_all_color_titles(state, con);
    }
}

static void compute_color_head_rects_hidpi(const SdlConsoleState *state, uint32_t h,
                                           int phys_w, int phys_h,
                                           float sx, float sy,
                                           bool is_fullscreen,
                                           SDL_FRect *out_phys_dst,
                                           SDL_FRect *out_log_dst,
                                           SDL_FRect *out_log_fb) {
    const SdlColorHead *hd = &state->heads[h];
    bool is_primary = (h == 0U && state->color_primary);
    bool has_overlay = is_primary && (state->overlay.render != NULL);
    int top_log = (is_fullscreen || !has_overlay)
                      ? 0
                      : (XL1200_TOP_MENUBAR_HEIGHT +
                         (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0));
    float top_phys = (float)top_log * sy;
    float avail_phys_h = ((float)phys_h > top_phys) ? ((float)phys_h - top_phys) : 1.0f;
    uint32_t th = (hd->total_h > 0U) ? hd->total_h : hd->fb_h;
    SDL_FRect phys_dst;
    compute_scaled_rect_offset(0.0f, top_phys, (float)phys_w, avail_phys_h,
                               hd->fb_w, th, state->scale_mode, &phys_dst);
    if (out_phys_dst) {
        *out_phys_dst = phys_dst;
    }
    SDL_FRect log_dst;
    log_dst.x = phys_dst.x / sx;
    log_dst.y = phys_dst.y / sy;
    log_dst.w = phys_dst.w / sx;
    log_dst.h = phys_dst.h / sy;
    if (out_log_dst) {
        *out_log_dst = log_dst;
    }
    if (out_log_fb) {
        out_log_fb->x = log_dst.x;
        out_log_fb->y = log_dst.y;
        out_log_fb->w = log_dst.w;
        out_log_fb->h = (th > 0U && hd->fb_h > 0U)
                            ? (log_dst.h * ((float)hd->fb_h / (float)th))
                            : log_dst.h;
    }
}

static void color_head_destroy(SdlConsoleState *state, uint32_t h, Xl1200Console *con) {
    if (!state || h >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    SdlColorHead *hd = &state->heads[h];
    if (state->captured_win_id != 0U && state->captured_win_id == hd->win_id) {
        release_mouse_capture(state, con);
    }
    if (state->text_input_active && state->text_input_win_id == hd->win_id && hd->win_id != 0U) {
        stop_active_text_input(state);
    }
    if (hd->tex) {
        SDL_DestroyTexture(hd->tex);
        hd->tex = NULL;
    }
    if (hd->tab_tex) {
        SDL_DestroyTexture(hd->tab_tex);
        hd->tab_tex = NULL;
    }
    hd->tab_tex_dirty = false;
    if (hd->ren) {
        SDL_DestroyRenderer(hd->ren);
        hd->ren = NULL;
    }
    if (hd->win) {
        SDL_DestroyWindow(hd->win);
        hd->win = NULL;
    }
    free(hd->argb);
    hd->argb = NULL;
    hd->win_id = 0U;
    hd->fb_w = 0U;
    hd->fb_h = 0U;
    hd->total_h = 0U;
    hd->has_frame = false;
    hd->last_title[0] = '\0';
}

static SDL_Renderer *sdl_create_renderer_with_fallback(SDL_Window *win) {
    if (!win) {
        return NULL;
    }
    SDL_Renderer *ren = SDL_CreateRenderer(win, NULL);
    if (!ren) {
        ren = SDL_CreateRenderer(win, "software");
    }
    return ren;
}

static bool color_head_ensure(SdlConsoleState *state, uint32_t h, const Xl1200Console *con,
                              uint32_t w, uint32_t total_h) {
    if (!state || h >= SDL_CONSOLE_MAX_COLOR_HEADS ||
        w == 0U || total_h == 0U || w > COLOR_MAX_DIM || total_h > (COLOR_MAX_DIM + XL1200_STATUS_BAR_HEIGHT)) {
        return false;
    }
    SdlColorHead *hd = &state->heads[h];
    bool is_primary = (h == 0U && state->color_primary);
    if (!hd->win) {
        const char *board_lbl = (hd->label[0] != '\0')
                                    ? hd->label
                                    : (is_primary ? "FrameThrower CCU" : "Color Monitor");
        char init_title[160];
        int init_h = (int)total_h + (is_primary ? XL1200_TOP_MENUBAR_HEIGHT : 0);
        snprintf(init_title, sizeof(init_title),
                 "Symbolics XL1200 — %.48s", board_lbl);
        hd->win = SDL_CreateWindow(init_title, (int)w, init_h,
                                   SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!hd->win) {
            fprintf(stderr, "error: SDL_CreateWindow(color head %u) failed: %s\n",
                    h, SDL_GetError());
            return false;
        }
        hd->win_id = SDL_GetWindowID(hd->win);
        hd->ren = sdl_create_renderer_with_fallback(hd->win);
        if (!hd->ren) {
            fprintf(stderr, "error: SDL_CreateRenderer(color head %u) failed: %s\n",
                    h, SDL_GetError());
            SDL_DestroyWindow(hd->win);
            hd->win = NULL;
            hd->win_id = 0U;
            return false;
        }
        hd->last_title[0] = '\0';
        update_color_head_title(state, h, con);
    }

    bool need_tex = (hd->tex == NULL);
    if (!need_tex) {
        float tex_w = 0.0f;
        float tex_h = 0.0f;
        if (!SDL_GetTextureSize(hd->tex, &tex_w, &tex_h) ||
            (uint32_t)tex_w != w || (uint32_t)tex_h != total_h) {
            need_tex = true;
        }
    }
    if (need_tex) {
        SDL_Texture *new_tex = SDL_CreateTexture(hd->ren,
                                                 SDL_PIXELFORMAT_ARGB8888,
                                                 SDL_TEXTUREACCESS_STREAMING,
                                                 (int)w, (int)total_h);
        if (!new_tex) {
            return false;
        }
        (void)SDL_SetTextureScaleMode(new_tex, scale_mode_to_sdl(state->scale_mode));
        if (hd->tex) {
            SDL_DestroyTexture(hd->tex);
        }
        hd->tex = new_tex;
    }
    return true;
}

static void color_head_draw_primary_bezel(SdlConsoleState *state, const Xl1200Console *con) {
    SdlColorHead *hd = &state->heads[0];
    if (!state || !con || !state->color_primary || !hd->argb ||
        hd->fb_w == 0U || hd->total_h < (hd->fb_h + XL1200_STATUS_BAR_HEIGHT)) {
        return;
    }
    uint32_t km_id = (uint32_t)state->keymap.profile;
    (void)render_status_bar_snap(g_powered_off, con->cpu_halted, con->cpu_paused,
                                 con->mouse_captured, km_id,
                                 state->has_status_snap ? &state->last_status_snap : NULL,
                                 &state->color_led_holds,
                                 hd->argb, hd->fb_w, hd->total_h, hd->fb_h);
}

static bool tab_ensure_texture(SDL_Renderer *ren, SDL_Texture **ptex,
                               uint32_t w, uint32_t h, Xl1200ScaleMode sm,
                               bool *out_created) {
    if (out_created) {
        *out_created = false;
    }
    if (!ren || !ptex || w == 0U || h == 0U) {
        return false;
    }
    bool need_tex = (*ptex == NULL);
    if (!need_tex) {
        float tw = 0.0f;
        float th = 0.0f;
        if (!SDL_GetTextureSize(*ptex, &tw, &th) ||
            (uint32_t)tw != w || (uint32_t)th != h) {
            need_tex = true;
        }
    }
    if (need_tex) {
        SDL_Texture *nt = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                            SDL_TEXTUREACCESS_STREAMING,
                                            (int)w, (int)h);
        if (!nt) {
            return false;
        }
        (void)SDL_SetTextureScaleMode(nt, scale_mode_to_sdl(sm));
        if (*ptex) {
            SDL_DestroyTexture(*ptex);
        }
        *ptex = nt;
        if (out_created) {
            *out_created = true;
        }
    }
    return true;
}

static void color_head_render_present(SdlConsoleState *state, uint32_t h) {
    if (!state || h >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    SdlColorHead *hd = &state->heads[h];
    bool is_primary = (h == 0U && state->color_primary);
    if (!is_primary && hd->tabbed) {
        return;
    }
    if (!hd->ren || hd->fb_w == 0U || hd->fb_h == 0U) {
        return;
    }
    uint32_t th = (hd->total_h > 0U) ? hd->total_h : hd->fb_h;
    int top_extra = is_primary
                        ? (XL1200_TOP_MENUBAR_HEIGHT +
                           (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0))
                        : 0;
    int fb_w = (int)hd->fb_w;
    int fb_h = (int)th + top_extra;
    int win_w = fb_w;
    int win_h = fb_h;
    int phys_w = fb_w;
    int phys_h = fb_h;
    float sx = 1.0f;
    float sy = 1.0f;
    query_window_hidpi_metrics(hd->win, hd->ren, fb_w, fb_h,
                               &win_w, &win_h, &phys_w, &phys_h, &sx, &sy);
    bool is_fs = hd->win && ((SDL_GetWindowFlags(hd->win) & SDL_WINDOW_FULLSCREEN) != 0U);
    SDL_FRect phys_dst;
    SDL_FRect log_dst;
    SDL_FRect log_fb;
    compute_color_head_rects_hidpi(state, h, phys_w, phys_h, sx, sy, is_fs,
                                   &phys_dst, &log_dst, &log_fb);
    hd->last_dst_rect = log_dst;
    hd->last_fb_rect = log_fb;

    (void)SDL_SetRenderScale(hd->ren, 1.0f, 1.0f);
    if (is_primary) {
        SDL_SetRenderDrawColor(hd->ren, 0, 0, 0, 255);
    } else {
        SDL_SetRenderDrawColor(hd->ren, 0x18, 0x1B, 0x20, 255);
    }
    SDL_RenderClear(hd->ren);

    bool drew_tab = false;
    if (is_primary) {
        state_sanitize_active_tab(state);
        int top_log = (is_fs || state->overlay.render == NULL)
                          ? 0
                          : (XL1200_TOP_MENUBAR_HEIGHT +
                             (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0));
        float top_phys = (float)top_log * sy;
        float avail_phys_h = ((float)phys_h > top_phys) ? ((float)phys_h - top_phys) : 1.0f;

        if (state->active_tab == -2 && state->bw_visible && state->bw_tabbed &&
            state->pixels && state->width > 0U && state->height > 0U) {
            bool created = false;
            if (tab_ensure_texture(hd->ren, &state->bw_tab_tex,
                                   state->width, state->height, state->scale_mode, &created)) {
                (void)created;
                SDL_UpdateTexture(state->bw_tab_tex, NULL, state->pixels,
                                  (int)(state->width * sizeof(uint32_t)));
                SDL_FRect bw_phys_dst;
                compute_scaled_rect_offset(0.0f, top_phys, (float)phys_w, avail_phys_h,
                                           state->width, state->height, state->scale_mode,
                                           &bw_phys_dst);
                state->last_dst_rect.x = bw_phys_dst.x / sx;
                state->last_dst_rect.y = bw_phys_dst.y / sy;
                state->last_dst_rect.w = bw_phys_dst.w / sx;
                state->last_dst_rect.h = bw_phys_dst.h / sy;
                state->last_vram_rect = state->last_dst_rect;
                if (state->height > state->vram_h && state->vram_h > 0U) {
                    state->last_vram_rect.h = state->last_dst_rect.h *
                                              ((float)state->vram_h / (float)state->height);
                }
                uint8_t cur_brightness = state->owner
                                             ? __atomic_load_n(&state->owner->slb_brightness, __ATOMIC_ACQUIRE)
                                             : 70U;
                uint8_t mod = slb_brightness_to_color_mod(cur_brightness);
                if (state->height > state->vram_h && state->vram_h > 0U) {
                    float vram_frac = (float)state->vram_h / (float)state->height;
                    float phys_vram_h = bw_phys_dst.h * vram_frac;
                    SDL_FRect src_vram = { 0.0f, 0.0f, (float)state->width, (float)state->vram_h };
                    SDL_FRect dst_vram = { bw_phys_dst.x, bw_phys_dst.y, bw_phys_dst.w, phys_vram_h };
                    SDL_FRect src_bar = { 0.0f, (float)state->vram_h, (float)state->width,
                                          (float)(state->height - state->vram_h) };
                    SDL_FRect dst_bar = { bw_phys_dst.x, bw_phys_dst.y + phys_vram_h,
                                          bw_phys_dst.w, bw_phys_dst.h - phys_vram_h };
                    (void)SDL_SetTextureColorMod(state->bw_tab_tex, mod, mod, mod);
                    SDL_RenderTexture(hd->ren, state->bw_tab_tex, &src_vram, &dst_vram);
                    (void)SDL_SetTextureColorMod(state->bw_tab_tex, 255U, 255U, 255U);
                    SDL_RenderTexture(hd->ren, state->bw_tab_tex, &src_bar, &dst_bar);
                } else {
                    (void)SDL_SetTextureColorMod(state->bw_tab_tex, mod, mod, mod);
                    SDL_RenderTexture(hd->ren, state->bw_tab_tex, NULL, &bw_phys_dst);
                    (void)SDL_SetTextureColorMod(state->bw_tab_tex, 255U, 255U, 255U);
                }
                drew_tab = true;
            }
        } else if (state->active_tab > 0 && state->active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
            SdlColorHead *sub = &state->heads[(uint32_t)state->active_tab];
            uint32_t sub_th = (sub->total_h > 0U) ? sub->total_h : sub->fb_h;
            if (sub->enabled && sub->visible && sub->tabbed && sub->argb &&
                sub->fb_w > 0U && sub_th > 0U) {
                bool created = false;
                if (tab_ensure_texture(hd->ren, &sub->tab_tex,
                                       sub->fb_w, sub_th, state->scale_mode, &created)) {
                    if (created || sub->tab_tex_dirty) {
                        SDL_UpdateTexture(sub->tab_tex, NULL, sub->argb,
                                          (int)(sub->fb_w * sizeof(uint32_t)));
                        sub->tab_tex_dirty = false;
                    }
                    SDL_FRect sub_phys_dst;
                    compute_scaled_rect_offset(0.0f, top_phys, (float)phys_w, avail_phys_h,
                                               sub->fb_w, sub_th, state->scale_mode,
                                               &sub_phys_dst);
                    sub->last_dst_rect.x = sub_phys_dst.x / sx;
                    sub->last_dst_rect.y = sub_phys_dst.y / sy;
                    sub->last_dst_rect.w = sub_phys_dst.w / sx;
                    sub->last_dst_rect.h = sub_phys_dst.h / sy;
                    sub->last_fb_rect = sub->last_dst_rect;
                    if (sub_th > 0U && sub->fb_h > 0U) {
                        sub->last_fb_rect.h = sub->last_dst_rect.h *
                                              ((float)sub->fb_h / (float)sub_th);
                    }
                    SDL_RenderTexture(hd->ren, sub->tab_tex, NULL, &sub_phys_dst);
                    drew_tab = true;
                }
            }
        }
    }

    if (!drew_tab && hd->tex) {
        SDL_RenderTexture(hd->ren, hd->tex, NULL, &phys_dst);
    }
    bool want_text_input = false;
    if (is_primary && state->overlay.render != NULL) {
        (void)SDL_SetRenderScale(hd->ren, sx, sy);
        state->overlay.render(state->overlay.ctx, hd->ren,
                              win_w, win_h, is_fs, &want_text_input);
        (void)SDL_SetRenderScale(hd->ren, 1.0f, 1.0f);
    }
    SDL_RenderPresent(hd->ren);
    if (is_primary) {
        sync_text_input_for_window(state, hd->win, hd->win_id, want_text_input);
    }
}

void sdl_console_set_color_head_enabled(Xl1200Console *con, uint32_t head_idx, bool enabled) {
    if (head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    bool prev_g = g_color_enabled[head_idx];
    g_color_enabled[head_idx] = enabled;
    if (!prev_g && enabled) {
        g_color_visible[head_idx] = true;
    }
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        SdlColorHead *hd = &state->heads[head_idx];
        bool was_enabled = hd->enabled;
        hd->enabled = enabled;
        if (!enabled) {
            color_head_destroy(state, head_idx, con);
        } else if (!was_enabled) {
            hd->visible = g_color_visible[head_idx];
        }
    }
}

bool sdl_console_is_color_head_visible(const Xl1200Console *con, uint32_t head_idx) {
    if (head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return false;
    }
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->heads[head_idx].enabled && state->heads[head_idx].visible;
    }
    return g_color_enabled[head_idx] && g_color_visible[head_idx];
}

void sdl_console_set_color_head_visible(Xl1200Console *con, uint32_t head_idx, bool visible) {
    if (head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    g_color_visible[head_idx] = visible;
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    SdlColorHead *hd = &state->heads[head_idx];
    bool is_primary = (head_idx == 0U && state->color_primary);
    hd->visible = visible;
    if (!visible) {
        if (hd->win) {
            if (state->captured_win_id != 0U && state->captured_win_id == hd->win_id) {
                release_mouse_capture(state, con);
            }
            (void)SDL_HideWindow(hd->win);
        }
        state_sanitize_active_tab(state);
        __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
        return;
    }
    if (!hd->enabled) {
        return;
    }
    if (!is_primary && hd->tabbed) {
        if (hd->win) {
            (void)SDL_HideWindow(hd->win);
        }
        hd->tab_tex_dirty = true;
        __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
        return;
    }
    if (hd->win) {
        (void)SDL_ShowWindow(hd->win);
        (void)SDL_RaiseWindow(hd->win);
        if (hd->has_frame && hd->argb && hd->fb_w > 0U && hd->total_h > 0U &&
            color_head_ensure(state, head_idx, con, hd->fb_w, hd->total_h)) {
            if (head_idx == 0U && state->color_primary) {
                color_head_draw_primary_bezel(state, con);
            }
            SDL_UpdateTexture(hd->tex, NULL, hd->argb, (int)(hd->fb_w * sizeof(uint32_t)));
        }
        update_color_head_title(state, head_idx, con);
        color_head_render_present(state, head_idx);
    } else if (hd->has_frame && hd->argb && hd->fb_w > 0U && hd->total_h > 0U) {
        if (color_head_ensure(state, head_idx, con, hd->fb_w, hd->total_h)) {
            if (head_idx == 0U && state->color_primary) {
                color_head_draw_primary_bezel(state, con);
            }
            SDL_UpdateTexture(hd->tex, NULL, hd->argb, (int)(hd->fb_w * sizeof(uint32_t)));
            update_color_head_title(state, head_idx, con);
            color_head_render_present(state, head_idx);
        }
    } else {
        sdl_console_present_color_head(con, head_idx, NULL,
                                       COLOR_DEFAULT_WIDTH, COLOR_DEFAULT_HEIGHT,
                                       false, hd->label);
    }
}

uint32_t *sdl_console_acquire_color_head_buf(Xl1200Console *con, uint32_t head_idx,
                                             uint32_t width, uint32_t height) {
    if (!con || con->headless || !con->sdl_handle || head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return NULL;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    SdlColorHead *hd = &state->heads[head_idx];
    if (!hd->enabled) {
        return NULL;
    }
    uint32_t w = (width > 0U) ? width : COLOR_DEFAULT_WIDTH;
    uint32_t h = (height > 0U) ? height : COLOR_DEFAULT_HEIGHT;
    if (w > COLOR_MAX_DIM || h > COLOR_MAX_DIM) {
        return NULL;
    }
    bool is_primary = (head_idx == 0U && state->color_primary);
    uint32_t want_total_h = (is_primary && con->status_bar_enabled)
                                ? (h + XL1200_STATUS_BAR_HEIGHT)
                                : h;
    size_t total_count = (size_t)w * (size_t)want_total_h;
    if (!hd->argb || hd->fb_w != w || hd->fb_h != h || hd->total_h != want_total_h) {
        uint32_t *new_buf = (uint32_t *)calloc(total_count, sizeof(uint32_t));
        if (!new_buf) {
            return NULL;
        }
        free(hd->argb);
        hd->argb = new_buf;
        hd->fb_w = w;
        hd->fb_h = h;
        hd->total_h = want_total_h;
    }
    return hd->argb;
}

void sdl_console_present_color_head(Xl1200Console *con, uint32_t head_idx,
                                    const uint32_t *rgba,
                                    uint32_t width, uint32_t height,
                                    bool video_on, const char *label) {
    if (!con || con->headless || !con->sdl_handle || head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    SdlColorHead *hd = &state->heads[head_idx];
    if (!hd->enabled) {
        return;
    }

    hd->video_on = video_on;
    if (label && label[0] != '\0') {
        snprintf(hd->label, sizeof(hd->label), "%.63s", label);
    }

    uint32_t w = (width > 0U) ? width : COLOR_DEFAULT_WIDTH;
    uint32_t h = (height > 0U) ? height : COLOR_DEFAULT_HEIGHT;
    if (w > COLOR_MAX_DIM || h > COLOR_MAX_DIM) {
        return;
    }

    bool is_primary = (head_idx == 0U && state->color_primary);
    uint32_t want_total_h = (is_primary && con->status_bar_enabled)
                                ? (h + XL1200_STATUS_BAR_HEIGHT)
                                : h;
    size_t fb_count = (size_t)w * (size_t)h;
    size_t total_count = (size_t)w * (size_t)want_total_h;
    if (!hd->argb || hd->fb_w != w || hd->fb_h != h || hd->total_h != want_total_h) {
        uint32_t *new_buf = (uint32_t *)calloc(total_count, sizeof(uint32_t));
        if (!new_buf) {
            return;
        }
        free(hd->argb);
        hd->argb = new_buf;
        hd->fb_w = w;
        hd->fb_h = h;
        hd->total_h = want_total_h;
    }

    if (video_on && rgba != NULL) {
        if (rgba != hd->argb) {
            memcpy(hd->argb, rgba, fb_count * sizeof(uint32_t));
        }
    } else {
        for (size_t i = 0U; i < fb_count; i++) {
            hd->argb[i] = COLOR_STANDBY_BG;
        }
    }
    if (is_primary) {
        color_head_draw_primary_bezel(state, con);
    }
    hd->has_frame = true;

    if (!hd->visible && !is_primary) {
        if (hd->win) {
            update_color_head_title(state, head_idx, con);
        }
        return;
    }
    if (is_primary && !hd->visible) {
        hd->visible = true;
    }

    if (!is_primary && hd->tabbed) {
        hd->tab_tex_dirty = true;
        if (hd->win) {
            (void)SDL_HideWindow(hd->win);
        }
        return;
    }

    if (!color_head_ensure(state, head_idx, con, w, want_total_h)) {
        return;
    }

    SDL_UpdateTexture(hd->tex, NULL, hd->argb, (int)(w * sizeof(uint32_t)));
    update_color_head_title(state, head_idx, con);
    color_head_render_present(state, head_idx);
}

void sdl_console_set_color_enabled(Xl1200Console *con, bool enabled) {
    sdl_console_set_color_head_enabled(con, 0U, enabled);
}

bool sdl_console_is_color_visible(const Xl1200Console *con) {
    return sdl_console_is_color_head_visible(con, 0U);
}

void sdl_console_set_color_visible(Xl1200Console *con, bool visible) {
    sdl_console_set_color_head_visible(con, 0U, visible);
}

void sdl_console_present_color(Xl1200Console *con, const uint32_t *rgba,
                               uint32_t width, uint32_t height,
                               bool video_on, const char *label) {
    sdl_console_present_color_head(con, 0U, rgba, width, height, video_on, label);
}

void sdl_console_set_color_primary(Xl1200Console *con, bool color_primary) {
    g_color_primary = color_primary;
    g_bw_visible = !color_primary;
    if (color_primary) {
        g_color_enabled[0] = true;
        g_color_visible[0] = true;
    }
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    if (state->color_primary == color_primary) {
        return;
    }
    stop_active_text_input(state);
    state->color_primary = color_primary;
    state->bw_visible = !color_primary;
    if (state->window) {
        if (state->bw_visible) {
            (void)SDL_ShowWindow(state->window);
        } else {
            if (state->captured_win_id == state->main_win_id) {
                release_mouse_capture(state, con);
            }
            (void)SDL_HideWindow(state->window);
        }
    }
    if (color_primary) {
        state->heads[0].enabled = true;
        state->heads[0].visible = true;
    }
    update_all_color_titles(state, con);
}

bool sdl_console_is_color_primary(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->color_primary;
    }
    return g_color_primary;
}

void sdl_console_set_bw_visible(Xl1200Console *con, bool visible) {
    g_bw_visible = visible;
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    state->bw_visible = visible;
    if (state->color_primary && state->bw_tabbed) {
        if (state->window) {
            if (state->captured_win_id == state->main_win_id) {
                release_mouse_capture(state, con);
            }
            (void)SDL_HideWindow(state->window);
        }
        if (!visible) {
            state_sanitize_active_tab(state);
        }
        __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
        return;
    }
    if (state->window) {
        if (visible) {
            (void)SDL_ShowWindow(state->window);
            (void)SDL_RaiseWindow(state->window);
            __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
        } else {
            if (state->captured_win_id == state->main_win_id) {
                release_mouse_capture(state, con);
            }
            (void)SDL_HideWindow(state->window);
        }
    }
}

bool sdl_console_is_bw_visible(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->bw_visible;
    }
    return g_bw_visible;
}

bool sdl_console_is_color_head_tabbed(const Xl1200Console *con, uint32_t head_idx) {
    if (head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return false;
    }
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        if (head_idx == 0U && state->color_primary) {
            return false;
        }
        return state->heads[head_idx].tabbed;
    }
    if (head_idx == 0U && g_color_primary) {
        return false;
    }
    return g_color_tabbed[head_idx];
}

void sdl_console_set_color_head_tabbed(Xl1200Console *con, uint32_t head_idx, bool tabbed) {
    if (head_idx >= SDL_CONSOLE_MAX_COLOR_HEADS) {
        return;
    }
    bool color_prim = (con && con->sdl_handle)
                          ? ((const SdlConsoleState *)con->sdl_handle)->color_primary
                          : g_color_primary;
    if (head_idx == 0U && color_prim) {
        return;
    }
    g_color_tabbed[head_idx] = tabbed;
    if (tabbed && g_color_enabled[head_idx]) {
        g_color_visible[head_idx] = true;
        g_active_tab = (int)head_idx;
    } else if (!tabbed && g_active_tab == (int)head_idx) {
        g_active_tab = -1;
    }
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    SdlColorHead *hd = &state->heads[head_idx];
    hd->tabbed = tabbed;
    if (tabbed) {
        if (hd->win) {
            if (state->captured_win_id != 0U && state->captured_win_id == hd->win_id) {
                release_mouse_capture(state, con);
            }
            if (state->text_input_active && state->text_input_win_id == hd->win_id && hd->win_id != 0U) {
                stop_active_text_input(state);
            }
            (void)SDL_HideWindow(hd->win);
        }
        hd->tab_tex_dirty = true;
        if (hd->enabled) {
            hd->visible = true;
            g_color_visible[head_idx] = true;
            state->active_tab = (int)head_idx;
            g_active_tab = (int)head_idx;
        }
    } else {
        if (hd->tab_tex) {
            SDL_DestroyTexture(hd->tab_tex);
            hd->tab_tex = NULL;
        }
        hd->tab_tex_dirty = false;
        state_sanitize_active_tab(state);
        if (hd->enabled && hd->visible) {
            sdl_console_set_color_head_visible(con, head_idx, true);
        }
    }
    __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
}

bool sdl_console_is_bw_tabbed(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        const SdlConsoleState *state = (const SdlConsoleState *)con->sdl_handle;
        return state->color_primary && state->bw_tabbed;
    }
    return g_color_primary && g_bw_tabbed;
}

void sdl_console_set_bw_tabbed(Xl1200Console *con, bool tabbed) {
    g_bw_tabbed = tabbed;
    if (g_color_primary) {
        if (tabbed) {
            g_bw_visible = true;
            g_active_tab = -2;
        } else if (g_active_tab == -2) {
            g_active_tab = -1;
        }
    }
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    state->bw_tabbed = tabbed;
    if (!state->color_primary) {
        return;
    }
    if (tabbed) {
        if (state->window) {
            if (state->captured_win_id == state->main_win_id) {
                release_mouse_capture(state, con);
            }
            (void)SDL_HideWindow(state->window);
        }
        state->bw_visible = true;
        g_bw_visible = true;
        state->active_tab = -2;
        g_active_tab = -2;
    } else {
        if (state->bw_tab_tex) {
            SDL_DestroyTexture(state->bw_tab_tex);
            state->bw_tab_tex = NULL;
        }
        state_sanitize_active_tab(state);
        if (state->bw_visible && state->window) {
            (void)SDL_ShowWindow(state->window);
            (void)SDL_RaiseWindow(state->window);
        }
    }
    __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
}

int sdl_console_get_active_tab(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
        state_sanitize_active_tab(state);
        return state->active_tab;
    }
    return g_active_tab;
}

void sdl_console_set_active_tab(Xl1200Console *con, int tab_id) {
    g_active_tab = tab_id;
    if (!con || !con->sdl_handle) {
        return;
    }
    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    state->active_tab = tab_id;
    state_sanitize_active_tab(state);
    g_active_tab = state->active_tab;
    __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
}

bool sdl_console_has_tabbed_displays(const Xl1200Console *con) {
    if (con && con->sdl_handle) {
        return state_has_tabbed_displays((const SdlConsoleState *)con->sdl_handle);
    }
    if (g_color_primary && g_bw_visible && g_bw_tabbed) {
        return true;
    }
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        if (h == 0U && g_color_primary) {
            continue;
        }
        if (g_color_enabled[h] && g_color_visible[h] && g_color_tabbed[h]) {
            return true;
        }
    }
    return false;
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
        fprintf(stderr, "error: SDL_Init(VIDEO) failed: %s\n", SDL_GetError());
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
    state->prev_slb_brightness = con->slb_brightness;
    state->scale_mode = g_scale_mode;
    state->crt_mode = g_crt_mode;
    state->release_hotkey = g_release_hotkey;
    state->tape_target_id = g_tape_target_id;
    state->ui_cb = g_ui_callbacks;
    state->overlay = g_ui_overlay;
    state->pv_mouse = g_pv_mouse_sink;
    state->color_primary = g_color_primary;
    state->bw_visible = g_color_primary ? g_bw_visible : true;
    state->bw_tabbed = g_bw_tabbed;
    state->active_tab = g_active_tab;
    snprintf(state->cdrom_label, sizeof(state->cdrom_label), "%s", g_cdrom_label);
    snprintf(state->tape_label, sizeof(state->tape_label), "%s", g_tape_label);
    ivory_keymap_init(&state->keymap, (IvoryKeymapId)g_active_keymap_id);

    state->pixels = (uint32_t *)calloc((size_t)vw * (size_t)total_h, sizeof(uint32_t));
    state->crt_phosphor_cap = (size_t)vw * (size_t)vh;
    state->crt_phosphor = (uint8_t *)calloc(state->crt_phosphor_cap, sizeof(uint8_t));
    if (!state->pixels || !state->crt_phosphor) {
        free(state->pixels);
        free(state->crt_phosphor);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }

    int init_win_h = (int)total_h + XL1200_TOP_MENUBAR_HEIGHT;
    SDL_WindowFlags bw_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (!state->bw_visible || (state->color_primary && state->bw_tabbed)) {
        bw_flags |= SDL_WINDOW_HIDDEN;
    }
    const char *win_title_str = title ? title : "Symbolics XL1200 Console";
    state->window = SDL_CreateWindow(win_title_str, (int)vw, init_win_h, bw_flags);
    if (!state->window) {
        fprintf(stderr, "error: SDL_CreateWindow failed (driver=%s): %s\n",
                SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "none",
                SDL_GetError());
        free(state->crt_phosphor);
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }

    state->renderer = sdl_create_renderer_with_fallback(state->window);
#if !defined(_WIN32) && !defined(__APPLE__)
    if (!state->renderer) {
        /*
         * On Linux Wayland, if host EGL/Mesa drivers cannot be loaded (e.g.
         * glibc version skew between a Nix/bundled binary and /run/opengl-driver),
         * SDL3's Wayland software fallback also fails ("Window framebuffer support
         * not available"). Retry automatically on X11/XWayland unless the user
         * explicitly pinned SDL_VIDEODRIVER / SDL_VIDEO_DRIVER.
         */
        const char *cur_drv = SDL_GetCurrentVideoDriver();
        if (cur_drv && strcmp(cur_drv, "wayland") == 0 &&
            !getenv("SDL_VIDEODRIVER") && !getenv("SDL_VIDEO_DRIVER")) {
            char wl_err[256];
            snprintf(wl_err, sizeof(wl_err), "%s", SDL_GetError());
            SDL_DestroyWindow(state->window);
            state->window = NULL;
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            (void)SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
            if (SDL_Init(SDL_INIT_VIDEO)) {
                state->window = SDL_CreateWindow(win_title_str, (int)vw, init_win_h, bw_flags);
                if (state->window) {
                    state->renderer = sdl_create_renderer_with_fallback(state->window);
                    if (state->renderer) {
                        const char *fb_drv = SDL_GetCurrentVideoDriver();
                        const char *fb_ren = SDL_GetRendererName(state->renderer);
                        fprintf(stderr,
                                "note: SDL3 Wayland renderer unavailable (%s); fell back to %s/%s\n",
                                wl_err[0] ? wl_err : "EGL/Vulkan init failed",
                                fb_drv ? fb_drv : "x11",
                                fb_ren ? fb_ren : "unknown");
                    }
                }
            }
        }
    }
#endif
    if (!state->renderer) {
        fprintf(stderr, "error: SDL_CreateRenderer failed (driver=%s): %s\n",
                SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "none",
                SDL_GetError());
        if (state->window) {
            SDL_DestroyWindow(state->window);
        }
        free(state->crt_phosphor);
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
        fprintf(stderr, "error: SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(state->renderer);
        SDL_DestroyWindow(state->window);
        free(state->crt_phosphor);
        free(state->pixels);
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_IO;
    }
    (void)SDL_SetTextureScaleMode(state->texture, scale_mode_to_sdl(state->scale_mode));

    state->owner = con;
    state->main_win_id = SDL_GetWindowID(state->window);
    state->captured_win_id = 0U;
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        state->heads[h].enabled = g_color_enabled[h];
        state->heads[h].visible = g_color_visible[h];
        state->heads[h].tabbed = g_color_tabbed[h];
    }
    if (state->color_primary) {
        state->heads[0].enabled = true;
        state->heads[0].visible = true;
        state->heads[0].tabbed = false;
    }
    state_sanitize_active_tab(state);
    con->sdl_handle = state;
    g_sdl_active_state = state;
    con->mouse_captured = false;
    con->shutdown_armed = false;
    state->mouse_captured_local = false;
    state->text_input_active = false;
    state->text_input_win_id = 0U;
    compute_console_rects_hidpi(state, (int)vw, init_win_h, 1.0f, 1.0f, false,
                                !state->color_primary, NULL,
                                &state->last_dst_rect, &state->last_vram_rect);
    __atomic_store_n(&con->vram_dirty, true, __ATOMIC_RELEASE);
    return IVORY_OK;
}

void sdl_console_close(Xl1200Console *con) {
    if (!con || !con->sdl_handle) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    stop_active_text_input(state);
    release_mouse_capture(state, con);
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        color_head_destroy(state, h, con);
    }
    if (g_sdl_active_state == state) {
        g_sdl_active_state = NULL;
    }
    if (state->bw_tab_tex) {
        SDL_DestroyTexture(state->bw_tab_tex);
        state->bw_tab_tex = NULL;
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
    free(state->crt_phosphor);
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
    if (con->cpu_paused && con->mouse_captured) {
        release_mouse_capture(state, con);
    }
    state->mouse_captured_local = con->mouse_captured;
    capture_status_snap(mem, &state->last_status_snap);
    state->has_status_snap = true;

    /* Adapt backing pixel buffer if SCN2674 raster, overscan trim, or status bar changed. */
    uint32_t want_vw = XL1200_CONSOLE_WIDTH;
    uint32_t want_vh = XL1200_CONSOLE_HEIGHT;
    resolve_viewport(con, NULL, NULL, &want_vw, &want_vh);
    uint32_t want_total_h = con->status_bar_enabled ? (want_vh + XL1200_STATUS_BAR_HEIGHT) : want_vh;
    if (want_vw > 0U && want_total_h > 0U &&
        (want_vw != state->width || want_total_h != state->height || want_vh != state->vram_h)) {
        uint32_t *new_px = (uint32_t *)calloc((size_t)want_vw * (size_t)want_total_h, sizeof(uint32_t));
        size_t new_phos_cap = (size_t)want_vw * (size_t)want_vh;
        uint8_t *new_phos = (uint8_t *)calloc(new_phos_cap, sizeof(uint8_t));
        if (new_px && new_phos) {
            free(state->pixels);
            free(state->crt_phosphor);
            state->pixels = new_px;
            state->crt_phosphor = new_phos;
            state->crt_phosphor_cap = new_phos_cap;
            state->crt_decay_active = false;
            state->width = want_vw;
            state->height = want_total_h;
            state->vram_h = want_vh;
            state->has_presented = false;
        } else {
            free(new_px);
            free(new_phos);
        }
    }

    bool vram_was_dirty = __atomic_exchange_n(&con->vram_dirty, false, __ATOMIC_ACQ_REL);
    uint64_t panel_sig = compute_panel_sig(con, mem);
    bool hold_active = (con->scsi_led_hold > 0U || con->eth_rx_hold > 0U ||
                        con->eth_tx_hold > 0U || con->eth_cd_hold > 0U);
    bool crt_active = (state->crt_mode != XL1200_CRT_OFF && state->crt_decay_active);
    uint8_t cur_brightness = __atomic_load_n(&con->slb_brightness, __ATOMIC_ACQUIRE);
    bool brightness_changed = (cur_brightness != state->prev_slb_brightness);

    if (!state->has_presented || vram_was_dirty || hold_active || crt_active ||
        panel_sig != state->prev_panel_sig) {
        sdl_console_compose_frame(con, mem, state->pixels, state->width, state->height);
        if (state->crt_mode != XL1200_CRT_OFF && state->crt_phosphor != NULL) {
            state->crt_decay_active = crt_apply_pass(state->crt_mode, state->pixels,
                                                     state->crt_phosphor,
                                                     state->width, state->vram_h);
        } else {
            state->crt_decay_active = false;
        }
        state->prev_panel_sig = compute_panel_sig(con, mem);
        state->prev_slb_brightness = cur_brightness;
        state->has_presented = true;
        return true;
    }
    if (brightness_changed) {
        state->prev_slb_brightness = cur_brightness;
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

    if (state->bw_visible && !(state->color_primary && state->bw_tabbed)) {
        float tex_w = 0.0f;
        float tex_h = 0.0f;
        if (SDL_GetTextureSize(state->texture, &tex_w, &tex_h) &&
            ((uint32_t)tex_w != state->width || (uint32_t)tex_h != state->height)) {
            SDL_Texture *new_tex = SDL_CreateTexture(state->renderer,
                                                     SDL_PIXELFORMAT_ARGB8888,
                                                     SDL_TEXTUREACCESS_STREAMING,
                                                     (int)state->width, (int)state->height);
            if (new_tex) {
                (void)SDL_SetTextureScaleMode(new_tex, scale_mode_to_sdl(state->scale_mode));
                SDL_DestroyTexture(state->texture);
                state->texture = new_tex;
                texture_dirty = true;
            }
        }

        if (texture_dirty) {
            SDL_UpdateTexture(state->texture, NULL, state->pixels,
                              (int)(state->width * sizeof(uint32_t)));
        }

        int top_extra = state->color_primary
                            ? 0
                            : (XL1200_TOP_MENUBAR_HEIGHT +
                               (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0));
        int fb_w = (int)state->width;
        int fb_h = (int)state->height + top_extra;
        int win_w = fb_w;
        int win_h = fb_h;
        int phys_w = fb_w;
        int phys_h = fb_h;
        float sx = 1.0f;
        float sy = 1.0f;
        query_window_hidpi_metrics(state->window, state->renderer, fb_w, fb_h,
                                   &win_w, &win_h, &phys_w, &phys_h, &sx, &sy);

        bool is_fullscreen = state->window &&
                             ((SDL_GetWindowFlags(state->window) & SDL_WINDOW_FULLSCREEN) != 0U);
        SDL_FRect phys_dst;
        SDL_FRect log_dst;
        SDL_FRect log_vram;
        compute_console_rects_hidpi(state, phys_w, phys_h, sx, sy, is_fullscreen,
                                    !state->color_primary, &phys_dst, &log_dst, &log_vram);
        state->last_dst_rect = log_dst;
        state->last_vram_rect = log_vram;

        (void)SDL_SetRenderScale(state->renderer, 1.0f, 1.0f);
        SDL_SetRenderDrawColor(state->renderer, 0, 0, 0, 255);
        SDL_RenderClear(state->renderer);

        bool drew_tab = false;
        if (!state->color_primary) {
            state_sanitize_active_tab(state);
            if (state->active_tab >= 0 && state->active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
                SdlColorHead *sub = &state->heads[(uint32_t)state->active_tab];
                uint32_t sub_th = (sub->total_h > 0U) ? sub->total_h : sub->fb_h;
                if (sub->enabled && sub->visible && sub->tabbed && sub->argb &&
                    sub->fb_w > 0U && sub_th > 0U) {
                    bool created = false;
                    if (tab_ensure_texture(state->renderer, &sub->tab_tex,
                                           sub->fb_w, sub_th, state->scale_mode, &created)) {
                        if (created || sub->tab_tex_dirty) {
                            SDL_UpdateTexture(sub->tab_tex, NULL, sub->argb,
                                              (int)(sub->fb_w * sizeof(uint32_t)));
                            sub->tab_tex_dirty = false;
                        }
                        int top_log = (is_fullscreen || state->overlay.render == NULL)
                                          ? 0
                                          : (XL1200_TOP_MENUBAR_HEIGHT +
                                             (state_has_tabbed_displays(state) ? XL1200_TABBAR_HEIGHT : 0));
                        float top_phys = (float)top_log * sy;
                        float avail_phys_h = ((float)phys_h > top_phys) ? ((float)phys_h - top_phys) : 1.0f;
                        SDL_FRect sub_phys_dst;
                        compute_scaled_rect_offset(0.0f, top_phys, (float)phys_w, avail_phys_h,
                                                   sub->fb_w, sub_th, state->scale_mode,
                                                   &sub_phys_dst);
                        sub->last_dst_rect.x = sub_phys_dst.x / sx;
                        sub->last_dst_rect.y = sub_phys_dst.y / sy;
                        sub->last_dst_rect.w = sub_phys_dst.w / sx;
                        sub->last_dst_rect.h = sub_phys_dst.h / sy;
                        sub->last_fb_rect = sub->last_dst_rect;
                        if (sub_th > 0U && sub->fb_h > 0U) {
                            sub->last_fb_rect.h = sub->last_dst_rect.h *
                                                  ((float)sub->fb_h / (float)sub_th);
                        }
                        SDL_RenderTexture(state->renderer, sub->tab_tex, NULL, &sub_phys_dst);
                        drew_tab = true;
                    }
                }
            }
        }

        if (!drew_tab) {
            uint8_t cur_brightness = __atomic_load_n(&con->slb_brightness, __ATOMIC_ACQUIRE);
            state->prev_slb_brightness = cur_brightness;
            uint8_t mod = slb_brightness_to_color_mod(cur_brightness);

            if (state->height > state->vram_h && state->vram_h > 0U) {
                float vram_frac = (float)state->vram_h / (float)state->height;
                float phys_vram_h = phys_dst.h * vram_frac;
                SDL_FRect src_vram = { 0.0f, 0.0f, (float)state->width, (float)state->vram_h };
                SDL_FRect dst_vram = { phys_dst.x, phys_dst.y, phys_dst.w, phys_vram_h };
                SDL_FRect src_bar = {
                    0.0f, (float)state->vram_h,
                    (float)state->width, (float)(state->height - state->vram_h)
                };
                SDL_FRect dst_bar = {
                    phys_dst.x, phys_dst.y + phys_vram_h,
                    phys_dst.w, phys_dst.h - phys_vram_h
                };
                (void)SDL_SetTextureColorMod(state->texture, mod, mod, mod);
                SDL_RenderTexture(state->renderer, state->texture, &src_vram, &dst_vram);
                (void)SDL_SetTextureColorMod(state->texture, 255U, 255U, 255U);
                SDL_RenderTexture(state->renderer, state->texture, &src_bar, &dst_bar);
            } else {
                (void)SDL_SetTextureColorMod(state->texture, mod, mod, mod);
                SDL_RenderTexture(state->renderer, state->texture, NULL, &phys_dst);
                (void)SDL_SetTextureColorMod(state->texture, 255U, 255U, 255U);
            }
        }

        if (!state->color_primary) {
            bool want_text_input = false;
            if (state->overlay.render != NULL) {
                (void)SDL_SetRenderScale(state->renderer, sx, sy);
                state->overlay.render(state->overlay.ctx, state->renderer,
                                      win_w, win_h, is_fullscreen, &want_text_input);
                (void)SDL_SetRenderScale(state->renderer, 1.0f, 1.0f);
            }
            SDL_RenderPresent(state->renderer);
            sync_text_input_for_window(state, state->window, state->main_win_id, want_text_input);
        } else {
            SDL_RenderPresent(state->renderer);
        }
    }

    /* When FrameThrower --color-primary is active, refresh primary Color window overlay + bezel every frame */
    if (state->color_primary) {
        SdlColorHead *hd0 = &state->heads[0];
        if (!hd0->has_frame || !hd0->win) {
            sdl_console_present_color_head(con, 0U, NULL,
                                           COLOR_DEFAULT_WIDTH, COLOR_DEFAULT_HEIGHT,
                                           false,
                                           hd0->label[0] ? hd0->label : "FrameThrower CCU");
        } else {
            if (con->status_bar_enabled && hd0->argb &&
                hd0->total_h >= (hd0->fb_h + XL1200_STATUS_BAR_HEIGHT)) {
                color_head_draw_primary_bezel(state, con);
                if (hd0->tex) {
                    SDL_UpdateTexture(hd0->tex, NULL, hd0->argb, (int)(hd0->fb_w * sizeof(uint32_t)));
                }
            }
            update_color_head_title(state, 0U, con);
            color_head_render_present(state, 0U);
        }
    }
}

void sdl_console_present(Xl1200Console *con, const IvoryMem *mem) {
    if (!con || con->headless || !con->sdl_handle || !mem || !mem->vram) {
        return;
    }
    bool dirty = sdl_console_prepare_frame(con, mem);
    sdl_console_flush_present(con, dirty);
}

static void sdl_dispatch_key_event(SdlConsoleState *state, Xl1200Console *con,
                                   uint32_t scancode, bool is_down, bool is_repeat) {
    if (is_down && is_repeat && con->console_typematic) {
        if (scancode < 512U &&
            scancode != (uint32_t)SDL_SCANCODE_LSHIFT &&
            scancode != (uint32_t)SDL_SCANCODE_RSHIFT &&
            scancode != (uint32_t)SDL_SCANCODE_LCTRL &&
            scancode != (uint32_t)SDL_SCANCODE_RCTRL &&
            state->keymap.pressed_slb[scancode] >= 0) {
            uint16_t pkt = (uint16_t)(0xC000U |
                                      ((uint16_t)state->keymap.pressed_slb[scancode] & 0x7FU));
            keymap_emit_to_console(con, pkt);
        }
        return;
    }
    ivory_keymap_handle_key(&state->keymap, scancode, is_down, is_repeat,
                            keymap_emit_to_console, con);
}

static SDL_WindowID sdl_event_window_id(const SDL_Event *ev) {
    switch (ev->type) {
    case SDL_EVENT_WINDOW_SHOWN:
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        return ev->window.windowID;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        return ev->key.windowID;
    case SDL_EVENT_TEXT_EDITING:
        return ev->edit.windowID;
    case SDL_EVENT_TEXT_INPUT:
        return ev->text.windowID;
    case SDL_EVENT_MOUSE_MOTION:
        return ev->motion.windowID;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return ev->button.windowID;
    case SDL_EVENT_MOUSE_WHEEL:
        return ev->wheel.windowID;
    default:
        return 0U;
    }
}

static uint8_t sdl_button_to_bit(uint8_t sdl_button) {
    if (sdl_button == SDL_BUTTON_LEFT) {
        return 0x01U;
    }
    if (sdl_button == SDL_BUTTON_MIDDLE) {
        return 0x02U;
    }
    if (sdl_button == SDL_BUTTON_RIGHT) {
        return 0x04U;
    }
    return 0U;
}

static int find_color_head_by_win_id(const SdlConsoleState *state, SDL_WindowID wid) {
    if (!state || wid == 0U) {
        return -1;
    }
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        if (state->heads[h].win_id != 0U && state->heads[h].win_id == wid) {
            return (int)h;
        }
    }
    return -1;
}

static inline uint8_t color_head_to_guest_screen_id(const SdlConsoleState *state, int hi) {
    /* In Color Primary (CCU) mode, color head 0 IS Genera's TV:MAIN-SCREEN (screen_id 0),
     * and coexisting IVFB heads at indices 1..3 map directly to screen_id 1..3. */
    if (state->color_primary) {
        return (hi <= 0) ? 0U : (uint8_t)hi;
    }
    return (uint8_t)(hi + 1);
}

static void record_window_last_abs(SdlConsoleState *state, SDL_WindowID wid,
                                   uint16_t gx, uint16_t gy) {
    if (!state) {
        return;
    }
    if (wid == 0U) {
        wid = state->color_primary ? state->heads[0].win_id : state->main_win_id;
    }
    if (wid == 0U) {
        return;
    }
    if (wid == state->main_win_id) {
        state->last_bw_abs_x = gx;
        state->last_bw_abs_y = gy;
        return;
    }
    int hi = find_color_head_by_win_id(state, wid);
    if (hi >= 0) {
        state->heads[(uint32_t)hi].last_abs_x = gx;
        state->heads[(uint32_t)hi].last_abs_y = gy;
    }
}

static bool map_window_point_to_guest(const SdlConsoleState *state, const Xl1200Console *con,
                                      SDL_WindowID wid, float mx, float my,
                                      uint8_t *out_screen_id, uint16_t *out_x, uint16_t *out_y) {
    if (!state || !con) {
        return false;
    }
    if (wid == 0U) {
        wid = state->color_primary ? state->heads[0].win_id : state->main_win_id;
    }
    if (wid == 0U) {
        return false;
    }
    if (wid == state->main_win_id && !state->color_primary &&
        state->active_tab >= 0 && state->active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
        const SdlColorHead *sub = &state->heads[(uint32_t)state->active_tab];
        if (sub->enabled && sub->visible && sub->tabbed && sub->fb_w > 0U && sub->fb_h > 0U) {
            SDL_FRect fr = sub->last_fb_rect;
            if (fr.w <= 0.0f || fr.h <= 0.0f ||
                mx < fr.x || mx >= (fr.x + fr.w) || my < fr.y || my >= (fr.y + fr.h)) {
                return false;
            }
            float nx = (mx - fr.x) / fr.w;
            float ny = (my - fr.y) / fr.h;
            if (nx < 0.0f) nx = 0.0f;
            if (nx > 1.0f) nx = 1.0f;
            if (ny < 0.0f) ny = 0.0f;
            if (ny > 1.0f) ny = 1.0f;
            uint32_t gx = (uint32_t)(nx * (float)(sub->fb_w - 1U));
            uint32_t gy = (uint32_t)(ny * (float)(sub->fb_h - 1U));
            if (gx > 4095U) gx = 4095U;
            if (gy > 4095U) gy = 4095U;
            *out_screen_id = color_head_to_guest_screen_id(state, state->active_tab);
            *out_x = (uint16_t)gx;
            *out_y = (uint16_t)gy;
            return true;
        }
    }
    if (wid == state->main_win_id ||
        (state->color_primary && wid == state->heads[0].win_id && state->active_tab == -2)) {
        SDL_FRect vr = state->last_vram_rect;
        if (vr.w <= 0.0f || vr.h <= 0.0f ||
            mx < vr.x || mx >= (vr.x + vr.w) || my < vr.y || my >= (vr.y + vr.h)) {
            return false;
        }
        uint32_t vx = 0U, vy = 0U, vw = XL1200_CONSOLE_WIDTH, vh = XL1200_CONSOLE_HEIGHT;
        resolve_viewport(con, &vx, &vy, &vw, &vh);
        bool use_trim = (con->overscan_trim && state->width < ((con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH));
        uint32_t base_x = use_trim ? vx : 0U;
        uint32_t base_y = use_trim ? vy : 0U;
        uint32_t span_w = use_trim ? vw : ((con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH);
        uint32_t span_h = use_trim ? vh : ((con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT);
        float nx = (mx - vr.x) / vr.w;
        float ny = (my - vr.y) / vr.h;
        if (nx < 0.0f) nx = 0.0f;
        if (nx > 1.0f) nx = 1.0f;
        if (ny < 0.0f) ny = 0.0f;
        if (ny > 1.0f) ny = 1.0f;
        uint32_t gx = base_x + (uint32_t)(nx * (float)(span_w > 0U ? span_w - 1U : 0U));
        uint32_t gy = base_y + (uint32_t)(ny * (float)(span_h > 0U ? span_h - 1U : 0U));
        if (gx > 4095U) gx = 4095U;
        if (gy > 4095U) gy = 4095U;
        *out_screen_id = 0U;
        *out_x = (uint16_t)gx;
        *out_y = (uint16_t)gy;
        return true;
    }
    int hi = find_color_head_by_win_id(state, wid);
    if (hi == 0 && state->color_primary &&
        state->active_tab > 0 && state->active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
        hi = state->active_tab;
    }
    if (hi < 0) {
        return false;
    }
    const SdlColorHead *hd = &state->heads[(uint32_t)hi];
    SDL_FRect fr = hd->last_fb_rect;
    if (fr.w <= 0.0f || fr.h <= 0.0f || hd->fb_w == 0U || hd->fb_h == 0U ||
        mx < fr.x || mx >= (fr.x + fr.w) || my < fr.y || my >= (fr.y + fr.h)) {
        return false;
    }
    float nx = (mx - fr.x) / fr.w;
    float ny = (my - fr.y) / fr.h;
    if (nx < 0.0f) nx = 0.0f;
    if (nx > 1.0f) nx = 1.0f;
    if (ny < 0.0f) ny = 0.0f;
    if (ny > 1.0f) ny = 1.0f;
    uint32_t gx = (uint32_t)(nx * (float)(hd->fb_w - 1U));
    uint32_t gy = (uint32_t)(ny * (float)(hd->fb_h - 1U));
    if (gx > 4095U) gx = 4095U;
    if (gy > 4095U) gy = 4095U;
    *out_screen_id = color_head_to_guest_screen_id(state, hi);
    *out_x = (uint16_t)gx;
    *out_y = (uint16_t)gy;
    return true;
}

void sdl_console_poll_events(Xl1200Console *con) {
    if (!con || con->headless || !con->sdl_handle) {
        return;
    }

    SdlConsoleState *state = (SdlConsoleState *)con->sdl_handle;
    bool pv_abs = (state->pv_mouse.is_abs_active != NULL &&
                   state->pv_mouse.is_abs_active(state->pv_mouse.ctx));
    if ((con->cpu_paused || pv_abs) && con->mouse_captured) {
        release_mouse_capture(state, con);
    }
    state->mouse_captured_local = con->mouse_captured;

    /* Update B&W rects (logical window coordinates matching SDL3 mouse events) */
    int bw_fb_w = (int)state->width;
    int bw_fb_h = (int)state->height + (state->color_primary ? 0 : XL1200_TOP_MENUBAR_HEIGHT);
    int bw_w = bw_fb_w;
    int bw_h = bw_fb_h;
    int bw_phys_w = bw_fb_w;
    int bw_phys_h = bw_fb_h;
    float bw_sx = 1.0f;
    float bw_sy = 1.0f;
    bool bw_fs = false;
    if (state->window) {
        query_window_hidpi_metrics(state->window, state->renderer, bw_fb_w, bw_fb_h,
                                   &bw_w, &bw_h, &bw_phys_w, &bw_phys_h, &bw_sx, &bw_sy);
        bw_fs = (SDL_GetWindowFlags(state->window) & SDL_WINDOW_FULLSCREEN) != 0U;
    }
    SDL_FRect dst_rect;
    SDL_FRect vram_rect;
    compute_console_rects_hidpi(state, bw_phys_w, bw_phys_h, bw_sx, bw_sy, bw_fs,
                                !state->color_primary, NULL, &dst_rect, &vram_rect);
    state->last_dst_rect = dst_rect;
    state->last_vram_rect = vram_rect;

    /* Update primary window dims for microui overlay (logical coordinates) */
    SDL_WindowID primary_win_id = state->main_win_id;
    int prim_w = bw_w;
    int prim_h = bw_h;
    bool prim_fs = bw_fs;
    if (state->color_primary && state->heads[0].win) {
        primary_win_id = state->heads[0].win_id;
        int fb_w = (int)(state->heads[0].fb_w ? state->heads[0].fb_w : COLOR_DEFAULT_WIDTH);
        int fb_h = (int)(state->heads[0].total_h ? state->heads[0].total_h : COLOR_DEFAULT_HEIGHT) +
                   XL1200_TOP_MENUBAR_HEIGHT;
        int c_phys_w = fb_w;
        int c_phys_h = fb_h;
        float c_sx = 1.0f;
        float c_sy = 1.0f;
        query_window_hidpi_metrics(state->heads[0].win, state->heads[0].ren, fb_w, fb_h,
                                   &prim_w, &prim_h, &c_phys_w, &c_phys_h, &c_sx, &c_sy);
        prim_fs = (SDL_GetWindowFlags(state->heads[0].win) & SDL_WINDOW_FULLSCREEN) != 0U;
        compute_color_head_rects_hidpi(state, 0U, c_phys_w, c_phys_h, c_sx, c_sy, prim_fs,
                                       NULL,
                                       &state->heads[0].last_dst_rect,
                                       &state->heads[0].last_fb_rect);
    }

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            con->quit_requested = true;
            continue;
        }
        if (ev.type == SDL_EVENT_CLIPBOARD_UPDATE) {
            if (state->pv_mouse.on_clipboard_update != NULL) {
                state->pv_mouse.on_clipboard_update(state->pv_mouse.ctx);
            }
            continue;
        }
        if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            int hi = find_color_head_by_win_id(state, ev.window.windowID);
            if (hi >= 0) {
                if (hi == 0 && state->color_primary) {
                    con->quit_requested = true;
                } else {
                    SdlColorHead *hd = &state->heads[(uint32_t)hi];
                    if (state->captured_win_id == hd->win_id) {
                        release_mouse_capture(state, con);
                    }
                    hd->visible = false;
                    g_color_visible[(uint32_t)hi] = false;
                    if (hd->win) {
                        (void)SDL_HideWindow(hd->win);
                    }
                }
            } else if (state->main_win_id == 0U || ev.window.windowID == state->main_win_id) {
                if (state->color_primary) {
                    if (state->captured_win_id == state->main_win_id) {
                        release_mouse_capture(state, con);
                    }
                    state->bw_visible = false;
                    g_bw_visible = false;
                    if (state->window) {
                        (void)SDL_HideWindow(state->window);
                    }
                } else {
                    con->quit_requested = true;
                }
            }
            continue;
        }
        if (ev.type == SDL_EVENT_WINDOW_EXPOSED ||
            ev.type == SDL_EVENT_WINDOW_RESIZED ||
            ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            int hi = find_color_head_by_win_id(state, ev.window.windowID);
            if (hi >= 0) {
                SdlColorHead *hd = &state->heads[(uint32_t)hi];
                if ((hd->visible || (hi == 0 && state->color_primary)) && hd->ren) {
                    color_head_render_present(state, (uint32_t)hi);
                }
                continue;
            }
        }
        if (ev.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            if (pv_abs && state->pv_mouse.on_abs_mouse != NULL) {
                uint8_t cur_btns = sdl_mouse_mask_to_buttons(SDL_GetMouseState(NULL, NULL));
                if (ev.window.windowID == state->main_win_id) {
                    state->pv_mouse.on_abs_mouse(state->pv_mouse.ctx, 0U,
                                                 state->last_bw_abs_x, state->last_bw_abs_y,
                                                 false, cur_btns, 0);
                } else {
                    int hi = find_color_head_by_win_id(state, ev.window.windowID);
                    if (hi >= 0) {
                        SdlColorHead *hd = &state->heads[(uint32_t)hi];
                        uint8_t sid = color_head_to_guest_screen_id(state, hi);
                        state->pv_mouse.on_abs_mouse(state->pv_mouse.ctx, sid,
                                                     hd->last_abs_x, hd->last_abs_y,
                                                     false, cur_btns, 0);
                    }
                }
            }
            continue;
        }
        if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            if (con->mouse_captured &&
                (state->captured_win_id == 0U || ev.window.windowID == state->captured_win_id)) {
                release_hotkey_reset(&state->release_hk_state);
                release_mouse_capture(state, con);
            }
            release_hotkey_reset(&state->release_hk_state);
            if (state->text_input_active &&
                (state->text_input_win_id == 0U || ev.window.windowID == state->text_input_win_id)) {
                stop_active_text_input(state);
            }
            continue;
        }

        /* 1. Captured mode (any window): exclusive SLB keyboard + relative mouse */
        if (con->mouse_captured) {
            if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) {
                bool is_down = (ev.type == SDL_EVENT_KEY_DOWN);
                if (is_down) {
                    if (release_hotkey_check_key_down(state->release_hotkey,
                                                      &state->release_hk_state,
                                                      (uint32_t)ev.key.scancode,
                                                      ev.key.repeat)) {
                        release_hotkey_reset(&state->release_hk_state);
                        release_mouse_capture(state, con);
                        continue;
                    }
                }

                sdl_dispatch_key_event(state, con, (uint32_t)ev.key.scancode,
                                       is_down, ev.key.repeat);

                if (!is_down &&
                    release_hotkey_check_key_up(state->release_hotkey,
                                                &state->release_hk_state,
                                                (uint32_t)ev.key.scancode)) {
                    release_hotkey_reset(&state->release_hk_state);
                    release_mouse_capture(state, con);
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                int32_t dx = (int32_t)ev.motion.xrel;
                int32_t dy = (int32_t)ev.motion.yrel;
                uint8_t buttons = (uint8_t)(sdl_mouse_mask_to_buttons(ev.motion.state) &
                                            (uint8_t)~state->swallow_buttons);
                state->captured_buttons = buttons;
                if (con->input_sink.on_mouse != NULL) {
                    con->input_sink.on_mouse(con->input_sink.ctx, con, dx, dy, buttons);
                } else {
                    con->mouse_buttons = buttons;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                       ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                uint8_t bit = sdl_button_to_bit(ev.button.button);
                if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && (state->swallow_buttons & bit) != 0U) {
                    state->swallow_buttons &= (uint8_t)~bit;
                    continue;
                }
                if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    release_hotkey_on_mouse_down(state->release_hotkey, &state->release_hk_state);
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
            }
            continue;
        }

        SDL_WindowID ev_win = sdl_event_window_id(&ev);
        bool is_primary_win = (ev_win == 0U) ||
                              (primary_win_id != 0U && ev_win == primary_win_id);

        /* 2. Uncaptured mode: offer primary-window events first to microui overlay */
        if (is_primary_win && state->overlay.handle_event != NULL) {
            if (state->overlay.handle_event(state->overlay.ctx, &ev,
                                            prim_w, prim_h, prim_fs)) {
                continue;
            }
        }

        /* 3. Uncaptured keyboard input (ALL windows) -> Symbolics SLB */
        if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) {
            bool is_down = (ev.type == SDL_EVENT_KEY_DOWN);
            sdl_dispatch_key_event(state, con, (uint32_t)ev.key.scancode,
                                   is_down, ev.key.repeat);
            continue;
        }

        /* 4. IVPV Uncaptured Multi-Head Absolute Host Pointer Routing (screens 0..4) */
        if (pv_abs && state->pv_mouse.on_abs_mouse != NULL) {
            if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                uint8_t sid = 0U;
                uint16_t gx = 0U, gy = 0U;
                if (map_window_point_to_guest(state, con, ev_win, ev.motion.x, ev.motion.y,
                                              &sid, &gx, &gy)) {
                    record_window_last_abs(state, ev_win, gx, gy);
                    uint8_t btns = sdl_mouse_mask_to_buttons(ev.motion.state);
                    state->pv_mouse.on_abs_mouse(state->pv_mouse.ctx, sid, gx, gy, true, btns, 0);
                }
                continue;
            }
            if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                uint8_t sid = 0U;
                uint16_t gx = 0U, gy = 0U;
                if (map_window_point_to_guest(state, con, ev_win, ev.button.x, ev.button.y,
                                              &sid, &gx, &gy)) {
                    record_window_last_abs(state, ev_win, gx, gy);
                    uint8_t btns = sdl_mouse_mask_to_buttons(SDL_GetMouseState(NULL, NULL));
                    uint8_t bit = sdl_button_to_bit(ev.button.button);
                    if (bit != 0U) {
                        btns = ev.button.down ? (uint8_t)(btns | bit) : (uint8_t)(btns & (uint8_t)~bit);
                    }
                    state->pv_mouse.on_abs_mouse(state->pv_mouse.ctx, sid, gx, gy, true, btns, 0);
                }
                continue;
            }
            if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                uint8_t sid = 0U;
                uint16_t gx = 0U, gy = 0U;
                bool ok = false;
                if (ev_win == state->main_win_id) {
                    sid = 0U;
                    gx = state->last_bw_abs_x;
                    gy = state->last_bw_abs_y;
                    ok = true;
                } else {
                    int hi = find_color_head_by_win_id(state, ev_win);
                    if (hi >= 0) {
                        sid = color_head_to_guest_screen_id(state, hi);
                        gx = state->heads[(uint32_t)hi].last_abs_x;
                        gy = state->heads[(uint32_t)hi].last_abs_y;
                        ok = true;
                    }
                }
                if (ok) {
                    int32_t wy = (int32_t)ev.wheel.y;
                    if (wy == 0 && ev.wheel.y > 0.0f) wy = 1;
                    if (wy == 0 && ev.wheel.y < 0.0f) wy = -1;
                    if (wy > 127) wy = 127;
                    if (wy < -127) wy = -127;
                    uint8_t btns = sdl_mouse_mask_to_buttons(SDL_GetMouseState(NULL, NULL));
                    state->pv_mouse.on_abs_mouse(state->pv_mouse.ctx, sid, gx, gy, true, btns, (int8_t)wy);
                }
                continue;
            }
        }

        /* 5. Relative Click-to-capture on ANY window (when IVPV abs mouse is inactive) */
        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            int hi = find_color_head_by_win_id(state, ev_win);
            if (hi >= 0) {
                SdlColorHead *hd = &state->heads[(uint32_t)hi];
                bool ok_cap = !con->cpu_paused && hd->win != NULL;
                if (ok_cap && hi == 0 && state->color_primary) {
                    float mx = ev.button.x;
                    float my = ev.button.y;
                    SDL_FRect fr = hd->last_fb_rect;
                    bool inside_fb = (ev.button.button == SDL_BUTTON_LEFT &&
                                      mx >= fr.x && mx < (fr.x + fr.w) &&
                                      my >= fr.y && my < (fr.y + fr.h));
                    bool ov_allows = (state->overlay.allow_mouse_capture == NULL) ||
                                     state->overlay.allow_mouse_capture(state->overlay.ctx);
                    ok_cap = inside_fb && ov_allows;
                }
                if (ok_cap && SDL_SetWindowRelativeMouseMode(hd->win, true)) {
                    uint8_t bit = sdl_button_to_bit(ev.button.button);
                    state->captured_buttons = (uint8_t)(con->mouse_buttons & 0x07U);
                    state->swallow_buttons = bit;
                    con->mouse_captured = true;
                    state->mouse_captured_local = true;
                    state->captured_win_id = hd->win_id;
                    release_hotkey_reset(&state->release_hk_state);
                    if (hi == 0 && state->color_primary && state->overlay.handle_event != NULL) {
                        SDL_Event up_ev = ev;
                        up_ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
                        up_ev.button.down = false;
                        (void)state->overlay.handle_event(state->overlay.ctx, &up_ev,
                                                          prim_w, prim_h, prim_fs);
                    }
                    stop_active_text_input(state);
                    update_all_color_titles(state, con);
                }
            } else if (ev.button.button == SDL_BUTTON_LEFT) {
                float mx = ev.button.x;
                float my = ev.button.y;
                bool inside_vram = (mx >= vram_rect.x && mx < (vram_rect.x + vram_rect.w) &&
                                    my >= vram_rect.y && my < (vram_rect.y + vram_rect.h));
                if (inside_vram && !con->cpu_paused) {
                    bool ov_allows = state->color_primary ||
                                     (state->overlay.allow_mouse_capture == NULL) ||
                                     state->overlay.allow_mouse_capture(state->overlay.ctx);
                    if (ov_allows && state->window &&
                        SDL_SetWindowRelativeMouseMode(state->window, true)) {
                        state->captured_buttons = (uint8_t)(con->mouse_buttons & 0x07U);
                        state->swallow_buttons = 0x01U;
                        con->mouse_captured = true;
                        state->mouse_captured_local = true;
                        state->captured_win_id = state->main_win_id;
                        release_hotkey_reset(&state->release_hk_state);
                        if (!state->color_primary && state->overlay.handle_event != NULL) {
                            SDL_Event up_ev = ev;
                            up_ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
                            up_ev.button.down = false;
                            (void)state->overlay.handle_event(state->overlay.ctx, &up_ev,
                                                              prim_w, prim_h, prim_fs);
                        }
                        stop_active_text_input(state);
                        update_all_color_titles(state, con);
                    }
                }
            }
        }
    }
}

/* ========================================================================== *
 * Async YUV4MPEG2 (.y4m) Video Recorder (Xl1200VideoRec + SdlVideoRecWorker) *
 * ========================================================================== */

#define VIDEO_REC_RING_SLOTS 2U

typedef struct VideoRecSlot {
    bool            is_color;
    uint32_t       *color_argb;
    uint32_t        color_cap;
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
    uint32_t        keymap_id;
    VideoStatusSnap status;
    uint32_t        repeat_count;
} VideoRecSlot;

typedef struct SdlVideoRecWorker {
    EmuThread         thread;
    bool              thread_started;
    EmuMutex          mu;
    EmuCond           cv_ready;
    EmuCond           cv_space;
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
        emu_mutex_lock(&w->mu);
        while (w->count == 0U && !w->stop) {
            emu_cond_wait(&w->cv_ready, &w->mu);
        }
        if (w->count == 0U && w->stop) {
            emu_mutex_unlock(&w->mu);
            break;
        }
        uint32_t slot_idx = w->head;
        bool had_err = w->io_error;
        emu_mutex_unlock(&w->mu);

        bool write_ok = !had_err;
        if (write_ok) {
            const VideoRecSlot *s = &w->slots[slot_idx];
            if (s->is_color && s->color_argb) {
                size_t npx = (size_t)rec->width * (size_t)rec->height;
                if (npx <= (size_t)s->color_cap) {
                    memcpy(rec->argb_buf, s->color_argb, npx * sizeof(uint32_t));
                }
            } else {
                blit_vram_region_u32(s->vram_bits, s->vram_words, s->video_ctrl,
                                     s->full_w, s->full_h, s->words_per_line,
                                     s->src_x, s->src_y,
                                     rec->argb_buf, rec->width, s->blit_h);
                if (s->draw_bar && rec->height >= (s->blit_h + XL1200_STATUS_BAR_HEIGHT)) {
                    (void)render_status_bar_snap(false, s->cpu_halted, s->cpu_paused,
                                                 s->mouse_captured, s->keymap_id,
                                                 &s->status, &w->holds,
                                                 rec->argb_buf, rec->width, rec->height,
                                                 rec->height - XL1200_STATUS_BAR_HEIGHT);
                }
            }
            video_rec_encode_argb_to_bt601(rec);
            for (uint32_t r = 0U; r < s->repeat_count; r++) {
                if (!video_rec_write_encoded_frame(rec)) {
                    write_ok = false;
                    break;
                }
            }
        }

        emu_mutex_lock(&w->mu);
        if (!write_ok) {
            w->io_error = true;
        }
        w->head = (w->head + 1U) % VIDEO_REC_RING_SLOTS;
        w->count--;
        emu_cond_signal(&w->cv_space);
        emu_mutex_unlock(&w->mu);
    }

    return NULL;
}

static bool video_rec_enqueue_snapshot(Xl1200VideoRec *rec, const Xl1200Console *con,
                                       const IvoryMem *mem, uint32_t repeat_count) {
    if (!rec || !rec->active || !rec->worker || !con || !mem || repeat_count == 0U) {
        return false;
    }

    SdlVideoRecWorker *w = (SdlVideoRecWorker *)rec->worker;

    emu_mutex_lock(&w->mu);
    while (w->count >= VIDEO_REC_RING_SLOTS && !w->stop && !w->io_error) {
        emu_cond_wait(&w->cv_space, &w->mu);
    }
    if (w->stop || w->io_error) {
        emu_mutex_unlock(&w->mu);
        return false;
    }
    uint32_t slot_idx = w->tail;
    emu_mutex_unlock(&w->mu);

    VideoRecSlot *s = &w->slots[slot_idx];
    if (rec->target_head > 0U && rec->color_render_cb != NULL && s->color_argb != NULL) {
        uint32_t cw = 0U, ch = 0U;
        size_t need_px = (size_t)rec->width * (size_t)rec->height;
        bool ok = rec->color_render_cb(rec->color_render_ctx, rec->target_head - 1U,
                                       s->color_argb, &cw, &ch, s->color_cap);
        if (!ok) {
            for (size_t i = 0U; i < need_px; i++) {
                s->color_argb[i] = COLOR_STANDBY_BG;
            }
        } else if (cw != rec->width || ch != rec->height) {
            /* Repack if source color dims differ slightly from even Y4M dimensions */
            if (cw > 0U && ch > 0U && cw != rec->width) {
                uint32_t copy_w = (cw < rec->width) ? cw : rec->width;
                uint32_t copy_h = (ch < rec->height) ? ch : rec->height;
                uint32_t *tmp = (uint32_t *)malloc(need_px * sizeof(uint32_t));
                if (tmp) {
                    for (size_t i = 0U; i < need_px; i++) {
                        tmp[i] = COLOR_STANDBY_BG;
                    }
                    for (uint32_t y = 0U; y < copy_h; y++) {
                        memcpy(tmp + (size_t)y * (size_t)rec->width,
                               s->color_argb + (size_t)y * (size_t)cw,
                               (size_t)copy_w * sizeof(uint32_t));
                    }
                    memcpy(s->color_argb, tmp, need_px * sizeof(uint32_t));
                    free(tmp);
                }
            }
        }
        s->is_color = true;
        s->repeat_count = repeat_count;

        emu_mutex_lock(&w->mu);
        w->tail = (w->tail + 1U) % VIDEO_REC_RING_SLOTS;
        w->count++;
        rec->frames_written += (uint64_t)repeat_count;
        emu_cond_signal(&w->cv_ready);
        emu_mutex_unlock(&w->mu);
        return true;
    }

    s->is_color = false;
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
    s->keymap_id = sdl_console_get_keymap(con);
    capture_status_snap(mem, &s->status);
    s->repeat_count = repeat_count;

    emu_mutex_lock(&w->mu);
    w->tail = (w->tail + 1U) % VIDEO_REC_RING_SLOTS;
    w->count++;
    rec->frames_written += (uint64_t)repeat_count;
    emu_cond_signal(&w->cv_ready);
    emu_mutex_unlock(&w->mu);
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
    uint32_t total_h = 0U;
    bool color_mode = (rec->target_head > 0U && rec->color_render_cb != NULL);
    if (color_mode) {
        uint32_t cw = 0U, ch = 0U;
        if (!rec->color_render_cb(rec->color_render_ctx, rec->target_head - 1U,
                                  NULL, &cw, &ch, 0U) ||
            cw < 2U || ch < 2U || cw > COLOR_MAX_DIM || ch > COLOR_MAX_DIM) {
            return IVORY_ERR_INVALID_ARG;
        }
        vw = cw & ~UINT32_C(1);
        total_h = ch & ~UINT32_C(1);
    } else {
        resolve_viewport(con, NULL, NULL, &vw, &vh);
        total_h = con->status_bar_enabled ? (vh + XL1200_STATUS_BAR_HEIGHT) : vh;
        vw &= ~UINT32_C(1);
        total_h &= ~UINT32_C(1);
    }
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
    uint32_t color_slot_cap = (uint32_t)y_bytes;

    bool alloc_ok = (argb_buf && y_buf && u_buf && v_buf && worker);
    if (alloc_ok) {
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            if (color_mode) {
                worker->slots[i].color_argb = (uint32_t *)malloc((size_t)color_slot_cap * sizeof(uint32_t));
                worker->slots[i].color_cap = color_slot_cap;
                if (!worker->slots[i].color_argb) {
                    alloc_ok = false;
                }
            } else {
                worker->slots[i].vram_bits = (uint32_t *)malloc((size_t)slot_cap * sizeof(uint32_t));
                worker->slots[i].vram_cap = slot_cap;
                if (!worker->slots[i].vram_bits) {
                    alloc_ok = false;
                }
            }
        }
    }
    if (!alloc_ok) {
        if (worker) {
            for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
                free(worker->slots[i].color_argb);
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
            free(worker->slots[i].color_argb);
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

    void *saved_audio_host = rec->audio_host;
    bool saved_record_audio = rec->record_audio;
    uint32_t saved_target_head = rec->target_head;
    bool (*saved_color_cb)(void *, uint32_t, uint32_t *, uint32_t *, uint32_t *, uint32_t) =
        rec->color_render_cb;
    void *saved_color_ctx = rec->color_render_ctx;
    memset(rec, 0, sizeof(*rec));
    rec->audio_host = saved_audio_host;
    rec->record_audio = saved_record_audio;
    rec->target_head = saved_target_head;
    rec->color_render_cb = saved_color_cb;
    rec->color_render_ctx = saved_color_ctx;
    rec->wav_path[0] = '\0';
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
    emu_mutex_init(&worker->mu);
    emu_cond_init(&worker->cv_ready);
    emu_cond_init(&worker->cv_space);

    if (!emu_thread_create(&worker->thread, video_rec_worker_main, worker)) {
        emu_cond_destroy(&worker->cv_space);
        emu_cond_destroy(&worker->cv_ready);
        emu_mutex_destroy(&worker->mu);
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

    if (rec->record_audio && rec->audio_host != NULL) {
        Xl1200Audio *audio = (Xl1200Audio *)rec->audio_host;
        char wav_path[512];
        if (sdl_audio_derive_wav_path(path, wav_path, sizeof(wav_path))) {
            uint64_t start_us = sdl_audio_get_guest_us(audio);
            if (start_us == 0U && cur_clock_us != 0U) {
                start_us = (uint64_t)cur_clock_us;
            }
            if (sdl_audio_wav_start(audio, wav_path, start_us) == IVORY_OK) {
                snprintf(rec->wav_path, sizeof(rec->wav_path), "%s", wav_path);
            } else {
                rec->wav_path[0] = '\0';
            }
        }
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
    if (rec->audio_host != NULL) {
        Xl1200Audio *audio = (Xl1200Audio *)rec->audio_host;
        if (sdl_audio_wav_is_active(audio)) {
            uint64_t now_us = sdl_audio_get_guest_us(audio);
            if (now_us == 0U && cur_clock_us != 0U) {
                now_us = (uint64_t)cur_clock_us;
            }
            sdl_audio_wav_advance(audio, now_us);
        }
    }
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
            emu_mutex_lock(&w->mu);
            w->stop = true;
            emu_cond_broadcast(&w->cv_ready);
            emu_cond_broadcast(&w->cv_space);
            emu_mutex_unlock(&w->mu);
            emu_thread_join(&w->thread);
            w->thread_started = false;
        }
        emu_cond_destroy(&w->cv_space);
        emu_cond_destroy(&w->cv_ready);
        emu_mutex_destroy(&w->mu);
        for (uint32_t i = 0U; i < VIDEO_REC_RING_SLOTS; i++) {
            free(w->slots[i].color_argb);
            free(w->slots[i].vram_bits);
        }
        free(w);
        rec->worker = NULL;
    }

    if (rec->audio_host != NULL) {
        Xl1200Audio *audio = (Xl1200Audio *)rec->audio_host;
        if (sdl_audio_wav_is_active(audio)) {
            uint64_t now_us = sdl_audio_get_guest_us(audio);
            if (now_us > 0U) {
                sdl_audio_wav_advance(audio, now_us);
            }
            sdl_audio_wav_stop(audio);
        }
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
