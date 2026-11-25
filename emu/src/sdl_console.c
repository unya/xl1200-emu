/*
 * sdl_console.c — SDL3 1152x896 Monochrome Display & Input Frontend for XL1200
 *
 * Clean-room implementation derived from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 */

#include "ivory_emu.h"

#include <SDL3/SDL.h>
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

typedef struct SdlConsoleState {
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;
    uint32_t     *pixels;
    uint32_t      width;
    uint32_t      height;
} SdlConsoleState;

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
    state->height = h;
    state->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!state->pixels) {
        free(state);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        SDL_Quit();
        return IVORY_ERR_OOM;
    }

    state->window = SDL_CreateWindow(title ? title : "Symbolics XL1200 Console",
                                     (int)w, (int)h, 0);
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
                                       (int)w, (int)h);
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
    uint32_t w = state->width;
    uint32_t h = state->height;
    uint32_t words_per_line = (con->words_per_line != 0U)
                                  ? con->words_per_line
                                  : XL1200_VRAM_STRIDE_WORDS;
    uint32_t visible_words = (w + 31U) / 32U;
    if (visible_words > words_per_line) {
        visible_words = words_per_line;
    }

    bool enabled = (con->video_ctrl & VIDEO_CTRL_ENABLE) != 0U;
    bool black_mode = (con->video_ctrl & VIDEO_CTRL_BLACK_MODE) != 0U;
    bool bow_mode = (con->video_ctrl & VIDEO_CTRL_BOW_MODE) == 0U; /* 0 = Black-on-White */

    if (!enabled || black_mode) {
        size_t total_px = (size_t)w * (size_t)h;
        for (size_t i = 0U; i < total_px; i++) {
            state->pixels[i] = ARGB_BLACK;
        }
    } else {
        uint32_t fg = bow_mode ? ARGB_BLACK : ARGB_WHITE;
        uint32_t bg = bow_mode ? ARGB_WHITE : ARGB_BLACK;

        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = &state->pixels[(size_t)y * (size_t)w];
            size_t row_word_base = (size_t)y * (size_t)words_per_line;

            for (uint32_t wx = 0U; wx < visible_words; wx++) {
                size_t word_idx = row_word_base + (size_t)wx;
                uint32_t bits = (word_idx < (size_t)mem->vram_words)
                                    ? mem->vram[word_idx].q.pointer
                                    : 0U;
                uint32_t x_base = wx * 32U;
                uint32_t px_count = (x_base + 32U <= w) ? 32U : (w - x_base);

                /* Bit 0 (LSB) is the leftmost pixel in each 32-bit VRAM word. */
                for (uint32_t b = 0U; b < px_count; b++) {
                    dst_row[x_base + b] = ((bits & (UINT32_C(1) << b)) != 0U) ? fg : bg;
                }
            }
        }
    }

    SDL_UpdateTexture(state->texture, NULL, state->pixels, (int)(w * sizeof(uint32_t)));
    SDL_RenderClear(state->renderer);
    SDL_RenderTexture(state->renderer, state->texture, NULL, NULL);
    SDL_RenderPresent(state->renderer);
    con->vram_dirty = false;
}

void sdl_console_poll_events(Xl1200Console *con) {
    if (!con || con->headless || !con->sdl_handle) {
        return;
    }

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
        case SDL_EVENT_QUIT:
            con->quit_requested = true;
            break;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            int keynum = sdl_scancode_to_symbolics_key(ev.key.scancode);
            if (keynum >= 0) {
                uint16_t prefix = (ev.type == SDL_EVENT_KEY_DOWN)
                                      ? SLB_PKT_KEY_DOWN
                                      : SLB_PKT_KEY_UP;
                console_hw_push_key(con, (uint16_t)(prefix | ((uint16_t)keynum & 0x7FU)));
            }
            break;
        }

        case SDL_EVENT_MOUSE_MOTION: {
            int32_t dx = (int32_t)ev.motion.xrel;
            int32_t dy = (int32_t)ev.motion.yrel;
            uint8_t buttons = sdl_mouse_mask_to_buttons(ev.motion.state);
            console_hw_push_mouse(con, dx, dy, buttons);
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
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
                console_hw_push_mouse(con, 0, 0, next_buttons);
            }
            break;
        }

        default:
            break;
        }
    }
}
