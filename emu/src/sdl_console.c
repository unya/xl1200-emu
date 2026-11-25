/*
 * sdl_console.c — SDL3 1152x896 Monochrome Display & Input Frontend for XL1200
 *
 * Clean-room implementation derived from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - docs/hardware-reference/05-xl1200-workstation-peripherals.md
 *   - genera-original/sys.sct/i-sys/{console.lisp, wired-console.lisp}
 */

#include "ivory_emu.h"

#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#define SLB_PKT_ALL_KEYS_UP 0x2000U
#define SLB_PKT_KEY_DOWN    0x4000U
#define SLB_PKT_KEY_UP      0x5000U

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
 * Map SDL3 physical scancodes onto Symbolics SLB 8-bit key numbers (1..127).
 * Returns 0 if the scancode has no mapping.
 */
static uint8_t sdl_scancode_to_symbolics_key(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return (uint8_t)(0x10U + (uint32_t)(sc - SDL_SCANCODE_A));
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
        return (uint8_t)(0x30U + (uint32_t)(sc - SDL_SCANCODE_1));
    }
    switch (sc) {
    case SDL_SCANCODE_RETURN:       return 0x40U;
    case SDL_SCANCODE_ESCAPE:       return 0x41U;
    case SDL_SCANCODE_BACKSPACE:    return 0x42U; /* Rubout */
    case SDL_SCANCODE_TAB:          return 0x43U;
    case SDL_SCANCODE_SPACE:        return 0x44U;
    case SDL_SCANCODE_MINUS:        return 0x45U;
    case SDL_SCANCODE_EQUALS:       return 0x46U;
    case SDL_SCANCODE_LEFTBRACKET:  return 0x47U;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x48U;
    case SDL_SCANCODE_BACKSLASH:    return 0x49U;
    case SDL_SCANCODE_SEMICOLON:    return 0x4AU;
    case SDL_SCANCODE_APOSTROPHE:   return 0x4BU;
    case SDL_SCANCODE_GRAVE:        return 0x4CU;
    case SDL_SCANCODE_COMMA:        return 0x4DU;
    case SDL_SCANCODE_PERIOD:       return 0x4EU;
    case SDL_SCANCODE_SLASH:        return 0x4FU;
    case SDL_SCANCODE_CAPSLOCK:     return 0x50U;
    case SDL_SCANCODE_LSHIFT:       return 0x51U;
    case SDL_SCANCODE_RSHIFT:       return 0x52U;
    case SDL_SCANCODE_LCTRL:        return 0x53U;
    case SDL_SCANCODE_RCTRL:        return 0x54U;
    case SDL_SCANCODE_LALT:         return 0x55U; /* Meta Left */
    case SDL_SCANCODE_RALT:         return 0x56U; /* Meta Right */
    case SDL_SCANCODE_LGUI:         return 0x57U; /* Super Left */
    case SDL_SCANCODE_RGUI:         return 0x58U; /* Super Right */
    case SDL_SCANCODE_DELETE:       return 0x59U;
    case SDL_SCANCODE_INSERT:       return 0x5AU;
    case SDL_SCANCODE_HOME:         return 0x5BU;
    case SDL_SCANCODE_END:          return 0x5CU;
    case SDL_SCANCODE_PAGEUP:       return 0x5DU;
    case SDL_SCANCODE_PAGEDOWN:     return 0x5EU;
    case SDL_SCANCODE_RIGHT:        return 0x5FU;
    case SDL_SCANCODE_LEFT:         return 0x60U;
    case SDL_SCANCODE_DOWN:         return 0x61U;
    case SDL_SCANCODE_UP:           return 0x62U;
    case SDL_SCANCODE_F1:           return 0x63U; /* Select */
    case SDL_SCANCODE_F2:           return 0x64U; /* Function */
    case SDL_SCANCODE_F3:           return 0x65U; /* Network */
    case SDL_SCANCODE_F4:           return 0x66U; /* Status */
    case SDL_SCANCODE_F5:           return 0x67U; /* Resume */
    case SDL_SCANCODE_F6:           return 0x68U; /* Abort */
    case SDL_SCANCODE_F7:           return 0x69U; /* Suspend */
    case SDL_SCANCODE_F8:           return 0x6AU; /* Help */
    case SDL_SCANCODE_F9:           return 0x6BU; /* Complete */
    case SDL_SCANCODE_F10:          return 0x6CU; /* End */
    case SDL_SCANCODE_F11:          return 0x6DU; /* Clear-Input */
    case SDL_SCANCODE_F12:          return 0x6EU; /* Refresh */
    default:                        return 0x00U;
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
            uint8_t keynum = sdl_scancode_to_symbolics_key(ev.key.scancode);
            if (keynum != 0U) {
                uint16_t prefix = (ev.type == SDL_EVENT_KEY_DOWN)
                                      ? SLB_PKT_KEY_DOWN
                                      : SLB_PKT_KEY_UP;
                console_hw_push_key(con, (uint16_t)(prefix | keynum));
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
