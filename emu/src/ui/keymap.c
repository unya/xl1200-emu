/*
 * SPDX-License-Identifier: MIT
 *
 * keymap.c — From-Scratch Multi-Profile SDL3 -> Symbolics SLB Keymap Engine
 *
 * Reference sources:
 *   - genera-original/sys.sct/sys/console.lisp (*symbolics-keyboard-mapping*)
 *   - genera-original/sys.sct/x11/screen/keyboards.lisp
 *   - genera-original/sys.sct/embedding/keyboards/pc-keyboards.lisp
 *   - genera-original/sys.sct/embedding/keyboards/mac-kcap.lisp
 *   - bitsavers/software/genera_8/NXP1000_User_s_Guide.pdf (pp. 5-12)
 *   - emu/src/sdl_console.c (lines 645-777, xl1200 1:1 compatibility)
 */

#include "ivory_keymap.h"

#include <SDL3/SDL_scancode.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum {
    MOD_SHIFT  = 0x01U,
    MOD_CTRL   = 0x02U,
    MOD_META   = 0x04U,
    MOD_SUPER  = 0x08U,
    MOD_HYPER  = 0x10U,
    MOD_SYMBOL = 0x20U
};

static const IvoryKeymapInfo k_keymap_info[IVORY_KEYMAP_COUNT] = {
    {
        IVORY_KEYMAP_XL1200,
        "xl1200",
        "XL",
        "XL1200 Unified (Realforce + G14)",
        "emu/src/sdl_console.c"
    },
    {
        IVORY_KEYMAP_NXP_DEFAULT,
        "nxp-default",
        "NXP",
        "NXP1000 / Genera X11 Default",
        "x11/screen/keyboards.lisp (:default)"
    },
    {
        IVORY_KEYMAP_NCD_N101,
        "ncd-n101",
        "NCD",
        "NCD N-101 X Terminal",
        "x11/screen/keyboards.lisp (:ncd-n-101)"
    },
    {
        IVORY_KEYMAP_NDS,
        "nds",
        "NDS",
        "Northwest Digital Systems (NDS)",
        "x11/screen/keyboards.lisp (:nds)"
    },
    {
        IVORY_KEYMAP_SUN_TYPE4,
        "sun-type-4",
        "SUN4",
        "Sun Type 4",
        "x11/screen/keyboards.lisp (:sun-type-4)"
    },
    {
        IVORY_KEYMAP_SGI_IRIS,
        "sgi-iris",
        "SGI",
        "SGI Iris",
        "x11/screen/keyboards.lisp (:sgi-iris)"
    },
    {
        IVORY_KEYMAP_PC_101,
        "pc-101",
        "PC",
        "IBM PC 101 / MS-Windows",
        "embedding/keyboards/pc-keyboards.lisp"
    },
    {
        IVORY_KEYMAP_MAC_EXT,
        "mac-ext",
        "MAC",
        "Apple Extended Keyboard II",
        "embedding/keyboards/mac-kcap.lisp"
    },
    {
        IVORY_KEYMAP_NXP_ASCII,
        "nxp-ascii",
        "ASC",
        "NXP1000 Serial ASCII (Ctrl-_)",
        "NXP1000_User_s_Guide.pdf (pp. 11-12)"
    }
};

typedef struct SlbPair {
    int8_t normal;
    int8_t shifted;
} SlbPair;

static inline uint16_t slb_down_pkt(int slb) {
    return (uint16_t)(0xC000U | ((uint16_t)slb & 0x7FU));
}

static inline uint16_t slb_up_pkt(int slb) {
    return (uint16_t)(0xD000U | ((uint16_t)slb & 0x7FU));
}

static inline void emit_down(IvoryKeymapEmitFn emit, void *ctx, int slb) {
    if (emit != NULL && slb >= 0) {
        emit(ctx, slb_down_pkt(slb));
    }
}

static inline void emit_up(IvoryKeymapEmitFn emit, void *ctx, int slb) {
    if (emit != NULL && slb >= 0) {
        emit(ctx, slb_up_pkt(slb));
    }
}

static int ascii_tolower(int c) {
    if (c >= 'A' && c <= 'Z') {
        return c + ('a' - 'A');
    }
    return c;
}

static bool ascii_streq_nocase(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (ascii_tolower((unsigned char)*a) != ascii_tolower((unsigned char)*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Common alphanumeric, punctuation, and basic lock/shift/ctrl mapping. */
static SlbPair base_typing_pair(SDL_Scancode sc) {
    int8_t k = -1;
    switch (sc) {
    case SDL_SCANCODE_A:              k = SLB_A; break;
    case SDL_SCANCODE_B:              k = SLB_B; break;
    case SDL_SCANCODE_C:              k = SLB_C; break;
    case SDL_SCANCODE_D:              k = SLB_D; break;
    case SDL_SCANCODE_E:              k = SLB_E; break;
    case SDL_SCANCODE_F:              k = SLB_F; break;
    case SDL_SCANCODE_G:              k = SLB_G; break;
    case SDL_SCANCODE_H:              k = SLB_H; break;
    case SDL_SCANCODE_I:              k = SLB_I; break;
    case SDL_SCANCODE_J:              k = SLB_J; break;
    case SDL_SCANCODE_K:              k = SLB_K; break;
    case SDL_SCANCODE_L:              k = SLB_L; break;
    case SDL_SCANCODE_M:              k = SLB_M; break;
    case SDL_SCANCODE_N:              k = SLB_N; break;
    case SDL_SCANCODE_O:              k = SLB_O; break;
    case SDL_SCANCODE_P:              k = SLB_P; break;
    case SDL_SCANCODE_Q:              k = SLB_Q; break;
    case SDL_SCANCODE_R:              k = SLB_R; break;
    case SDL_SCANCODE_S:              k = SLB_S; break;
    case SDL_SCANCODE_T:              k = SLB_T; break;
    case SDL_SCANCODE_U:              k = SLB_U; break;
    case SDL_SCANCODE_V:              k = SLB_V; break;
    case SDL_SCANCODE_W:              k = SLB_W; break;
    case SDL_SCANCODE_X:              k = SLB_X; break;
    case SDL_SCANCODE_Y:              k = SLB_Y; break;
    case SDL_SCANCODE_Z:              k = SLB_Z; break;

    case SDL_SCANCODE_1:              k = SLB_1; break;
    case SDL_SCANCODE_2:              k = SLB_2; break;
    case SDL_SCANCODE_3:              k = SLB_3; break;
    case SDL_SCANCODE_4:              k = SLB_4; break;
    case SDL_SCANCODE_5:              k = SLB_5; break;
    case SDL_SCANCODE_6:              k = SLB_6; break;
    case SDL_SCANCODE_7:              k = SLB_7; break;
    case SDL_SCANCODE_8:              k = SLB_8; break;
    case SDL_SCANCODE_9:              k = SLB_9; break;
    case SDL_SCANCODE_0:              k = SLB_0; break;

    case SDL_SCANCODE_RETURN:         k = SLB_RETURN; break;
    case SDL_SCANCODE_ESCAPE:         k = SLB_ESCAPE; break;
    case SDL_SCANCODE_BACKSPACE:      k = SLB_RUBOUT; break;
    case SDL_SCANCODE_TAB:            k = SLB_TAB; break;
    case SDL_SCANCODE_SPACE:          k = SLB_SPACE; break;
    case SDL_SCANCODE_MINUS:          k = SLB_MINUS; break;
    case SDL_SCANCODE_EQUALS:         k = SLB_EQUALS; break;
    case SDL_SCANCODE_LEFTBRACKET:    k = SLB_LPAREN; break;
    case SDL_SCANCODE_RIGHTBRACKET:   k = SLB_RPAREN; break;
    case SDL_SCANCODE_BACKSLASH:      k = SLB_BACKSLASH; break;
    case SDL_SCANCODE_NONUSBACKSLASH: k = SLB_BAR; break;
    case SDL_SCANCODE_SEMICOLON:      k = SLB_SEMICOLON; break;
    case SDL_SCANCODE_APOSTROPHE:     k = SLB_APOSTROPHE; break;
    case SDL_SCANCODE_GRAVE:          k = SLB_GRAVE; break;
    case SDL_SCANCODE_COMMA:          k = SLB_COMMA; break;
    case SDL_SCANCODE_PERIOD:         k = SLB_PERIOD; break;
    case SDL_SCANCODE_SLASH:          k = SLB_SLASH; break;

    case SDL_SCANCODE_CAPSLOCK:       k = SLB_CAPS_LOCK; break;
    case SDL_SCANCODE_LSHIFT:         k = SLB_LEFT_SHIFT; break;
    case SDL_SCANCODE_RSHIFT:         k = SLB_RIGHT_SHIFT; break;
    case SDL_SCANCODE_LCTRL:          k = SLB_LEFT_CONTROL; break;
    case SDL_SCANCODE_RCTRL:          k = SLB_RIGHT_CONTROL; break;

    default: break;
    }
    return (SlbPair){ k, k };
}

static SlbPair lookup_xl1200(SDL_Scancode sc) {
    int8_t k = -1;
    switch (sc) {
    case SDL_SCANCODE_RCTRL:          k = SLB_RIGHT_HYPER; break;
    case SDL_SCANCODE_LALT:           k = SLB_LEFT_META; break;
    case SDL_SCANCODE_RALT:           k = SLB_RIGHT_SUPER; break;
    case SDL_SCANCODE_LGUI:           k = SLB_LEFT_SUPER; break;
    case SDL_SCANCODE_RGUI:           k = SLB_RIGHT_SUPER; break;
    case SDL_SCANCODE_APPLICATION:    k = SLB_RIGHT_SYMBOL; break;

    case SDL_SCANCODE_INSERT:         k = SLB_BAR; break;
    case SDL_SCANCODE_DELETE:         k = SLB_BACKSPACE; break;
    case SDL_SCANCODE_HOME:           k = SLB_LINE; break;
    case SDL_SCANCODE_END:            k = SLB_END; break;
    case SDL_SCANCODE_PAGEUP:         k = SLB_PAGE; break;
    case SDL_SCANCODE_PAGEDOWN:       k = SLB_SCROLL; break;
    case SDL_SCANCODE_LEFT:           k = SLB_LEFT_SYMBOL; break;
    case SDL_SCANCODE_RIGHT:          k = SLB_BAR; break;
    case SDL_SCANCODE_UP:             k = SLB_MODE_LOCK; break;
    case SDL_SCANCODE_DOWN:           k = SLB_REPEAT; break;
    case SDL_SCANCODE_SCROLLLOCK:     k = SLB_MODE_LOCK; break;
    case SDL_SCANCODE_PAUSE:          k = SLB_REPEAT; break;

    case SDL_SCANCODE_F1:             k = SLB_SELECT; break;
    case SDL_SCANCODE_F2:             k = SLB_FUNCTION; break;
    case SDL_SCANCODE_F3:             k = SLB_NETWORK; break;
    case SDL_SCANCODE_F4:             k = SLB_LOCAL; break;
    case SDL_SCANCODE_F5:             k = SLB_RESUME; break;
    case SDL_SCANCODE_F6:             k = SLB_ABORT; break;
    case SDL_SCANCODE_F7:             k = SLB_SUSPEND; break;
    case SDL_SCANCODE_F8:             k = SLB_HELP; break;
    case SDL_SCANCODE_F9:             k = SLB_COMPLETE; break;
    case SDL_SCANCODE_F10:            k = SLB_END; break;
    case SDL_SCANCODE_F11:            k = SLB_CLEAR_INPUT; break;
    case SDL_SCANCODE_F12:            k = SLB_REFRESH; break;
    case SDL_SCANCODE_F13:            k = SLB_SQUARE; break;
    case SDL_SCANCODE_F14:            k = SLB_CIRCLE; break;
    case SDL_SCANCODE_F15:            k = SLB_TRIANGLE; break;

    case SDL_SCANCODE_KP_DIVIDE:      k = SLB_BAR; break;
    case SDL_SCANCODE_KP_MULTIPLY:    k = SLB_COLON; break;
    case SDL_SCANCODE_KP_MINUS:       k = SLB_CLEAR_INPUT; break;
    case SDL_SCANCODE_KP_PLUS:        k = SLB_REPEAT; break;
    case SDL_SCANCODE_KP_ENTER:       k = SLB_LINE; break;
    case SDL_SCANCODE_KP_0:           k = SLB_SPACE; break;
    case SDL_SCANCODE_KP_PERIOD:      k = SLB_BACKSPACE; break;
    case SDL_SCANCODE_KP_1:           k = SLB_SQUARE; break;
    case SDL_SCANCODE_KP_2:           k = SLB_CIRCLE; break;
    case SDL_SCANCODE_KP_3:           k = SLB_TRIANGLE; break;
    case SDL_SCANCODE_KP_4:           k = SLB_LEFT_HYPER; break;
    case SDL_SCANCODE_KP_5:           k = SLB_LEFT_SUPER; break;
    case SDL_SCANCODE_KP_6:           k = SLB_RIGHT_META; break;
    case SDL_SCANCODE_KP_7:           k = SLB_LEFT_SYMBOL; break;
    case SDL_SCANCODE_KP_8:           k = SLB_RIGHT_SYMBOL; break;
    case SDL_SCANCODE_KP_9:           k = SLB_RIGHT_CONTROL; break;

    default:                          return base_typing_pair(sc);
    }
    return (SlbPair){ k, k };
}

/* Shared Genera X11 / NXP1000 :default base (F1..F12 w/ Shift dual-legends, keypad, nav). */
static SlbPair lookup_x11_common(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_F1:           return (SlbPair){ SLB_SELECT,      SLB_SQUARE };
    case SDL_SCANCODE_F2:           return (SlbPair){ SLB_NETWORK,     SLB_CIRCLE };
    case SDL_SCANCODE_F3:           return (SlbPair){ SLB_FUNCTION,    SLB_TRIANGLE };
    case SDL_SCANCODE_F4:           return (SlbPair){ SLB_SUSPEND,     SLB_MODE_LOCK };
    case SDL_SCANCODE_F5:           return (SlbPair){ SLB_RESUME,      SLB_RESUME };
    case SDL_SCANCODE_F6:           return (SlbPair){ SLB_ABORT,       SLB_ABORT };
    case SDL_SCANCODE_F7:           return (SlbPair){ SLB_LEFT_SUPER,  SLB_LEFT_SUPER };
    case SDL_SCANCODE_F8:           return (SlbPair){ SLB_LEFT_HYPER,  SLB_LEFT_HYPER };
    case SDL_SCANCODE_F9:           return (SlbPair){ SLB_SCROLL,      SLB_PAGE };
    case SDL_SCANCODE_F10:          return (SlbPair){ SLB_CLEAR_INPUT, SLB_REFRESH };
    case SDL_SCANCODE_F11:          return (SlbPair){ SLB_COMPLETE,    SLB_END };
    case SDL_SCANCODE_F12:          return (SlbPair){ SLB_HELP,        SLB_HELP };

    case SDL_SCANCODE_KP_PERIOD:    return (SlbPair){ SLB_RUBOUT,       SLB_RUBOUT };
    case SDL_SCANCODE_KP_1:         return (SlbPair){ SLB_END,          SLB_END };
    case SDL_SCANCODE_KP_3:         return (SlbPair){ SLB_SCROLL,       SLB_SCROLL };
    case SDL_SCANCODE_KP_5:         return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    case SDL_SCANCODE_KP_9:         return (SlbPair){ SLB_PAGE,         SLB_PAGE };
    case SDL_SCANCODE_KP_0:         return (SlbPair){ SLB_SPACE,        SLB_SPACE };
    case SDL_SCANCODE_KP_ENTER:     return (SlbPair){ SLB_LINE,         SLB_LINE };
    case SDL_SCANCODE_KP_MULTIPLY:  return (SlbPair){ SLB_COLON,        SLB_COLON };
    case SDL_SCANCODE_KP_DIVIDE:    return (SlbPair){ SLB_BAR,          SLB_BAR };
    case SDL_SCANCODE_KP_MINUS:     return (SlbPair){ SLB_CLEAR_INPUT,  SLB_CLEAR_INPUT };
    case SDL_SCANCODE_KP_PLUS:      return (SlbPair){ SLB_REPEAT,       SLB_REPEAT };

    case SDL_SCANCODE_INSERT:       return (SlbPair){ SLB_BAR,          SLB_BAR };
    case SDL_SCANCODE_DELETE:       return (SlbPair){ SLB_BACKSPACE,    SLB_BACKSPACE };
    case SDL_SCANCODE_HOME:         return (SlbPair){ SLB_LINE,         SLB_LINE };
    case SDL_SCANCODE_END:          return (SlbPair){ SLB_END,          SLB_END };
    case SDL_SCANCODE_PAGEUP:       return (SlbPair){ SLB_PAGE,         SLB_PAGE };
    case SDL_SCANCODE_PAGEDOWN:     return (SlbPair){ SLB_SCROLL,       SLB_SCROLL };
    case SDL_SCANCODE_PAUSE:        return (SlbPair){ SLB_SUSPEND,      SLB_SUSPEND };
    case SDL_SCANCODE_SCROLLLOCK:   return (SlbPair){ SLB_MODE_LOCK,    SLB_MODE_LOCK };
    case SDL_SCANCODE_HELP:         return (SlbPair){ SLB_HELP,         SLB_HELP };
    case SDL_SCANCODE_SELECT:       return (SlbPair){ SLB_SELECT,       SLB_SELECT };
    case SDL_SCANCODE_STOP:
    case SDL_SCANCODE_CANCEL:       return (SlbPair){ SLB_ABORT,        SLB_ABORT };

    default:                        return base_typing_pair(sc);
    }
}

static SlbPair lookup_nxp_default(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_SYMBOL,  SLB_LEFT_SYMBOL };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    default:                        return lookup_x11_common(sc);
    }
}

static SlbPair lookup_ncd_n101(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_APPLICATION:
    case SDL_SCANCODE_MENU:         return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    default:                        return lookup_x11_common(sc);
    }
}

static SlbPair lookup_nds(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_INSERT:       return (SlbPair){ SLB_LINE,         SLB_LINE };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    default:                        return lookup_x11_common(sc);
    }
}

static SlbPair lookup_sun_type4(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_SYMBOL,  SLB_LEFT_SYMBOL };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_HYPER,  SLB_RIGHT_HYPER };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_APPLICATION:
    case SDL_SCANCODE_MENU:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_F21:          return (SlbPair){ SLB_SUSPEND,      SLB_SUSPEND };
    default:                        return lookup_x11_common(sc);
    }
}

static SlbPair lookup_sgi_iris(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    default:                        return lookup_x11_common(sc);
    }
}

static SlbPair lookup_pc_101(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_F1:           return (SlbPair){ SLB_ABORT,        SLB_ABORT };
    case SDL_SCANCODE_F2:           return (SlbPair){ SLB_RESUME,       SLB_RESUME };
    case SDL_SCANCODE_F3:           return (SlbPair){ SLB_FUNCTION,     SLB_FUNCTION };
    case SDL_SCANCODE_F4:           return (SlbPair){ SLB_NETWORK,      SLB_NETWORK };
    case SDL_SCANCODE_F5:           return (SlbPair){ SLB_SELECT,       SLB_SELECT };
    case SDL_SCANCODE_F6:           return (SlbPair){ SLB_BACKSPACE,    SLB_BACKSPACE };
    case SDL_SCANCODE_F7:           return (SlbPair){ SLB_HELP,         SLB_HELP };
    case SDL_SCANCODE_F8:           return (SlbPair){ SLB_LEFT_SYMBOL,  SLB_LEFT_SYMBOL };
    case SDL_SCANCODE_F9:           return (SlbPair){ SLB_LEFT_HYPER,   SLB_LEFT_HYPER };
    case SDL_SCANCODE_F10:          return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_F11:          return (SlbPair){ SLB_CLEAR_INPUT,  SLB_CLEAR_INPUT };
    case SDL_SCANCODE_F12:          return (SlbPair){ SLB_REFRESH,      SLB_REFRESH };

    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };

    case SDL_SCANCODE_HOME:         return (SlbPair){ SLB_COMPLETE,     SLB_COMPLETE };
    case SDL_SCANCODE_END:          return (SlbPair){ SLB_END,          SLB_END };
    case SDL_SCANCODE_PAGEUP:       return (SlbPair){ SLB_PAGE,         SLB_PAGE };
    case SDL_SCANCODE_PAGEDOWN:     return (SlbPair){ SLB_LINE,         SLB_LINE };
    case SDL_SCANCODE_PAUSE:        return (SlbPair){ SLB_SUSPEND,      SLB_SUSPEND };
    case SDL_SCANCODE_SCROLLLOCK:   return (SlbPair){ SLB_MODE_LOCK,    SLB_MODE_LOCK };
    case SDL_SCANCODE_CLEAR:        return (SlbPair){ SLB_CLEAR_INPUT,  SLB_CLEAR_INPUT };
    case SDL_SCANCODE_DELETE:       return (SlbPair){ SLB_BACKSPACE,    SLB_BACKSPACE };
    case SDL_SCANCODE_INSERT:       return (SlbPair){ SLB_BAR,          SLB_BAR };

    case SDL_SCANCODE_KP_0:         return (SlbPair){ SLB_0,            SLB_0 };
    case SDL_SCANCODE_KP_1:         return (SlbPair){ SLB_1,            SLB_END };
    case SDL_SCANCODE_KP_2:         return (SlbPair){ SLB_2,            SLB_2 };
    case SDL_SCANCODE_KP_3:         return (SlbPair){ SLB_3,            SLB_LINE };
    case SDL_SCANCODE_KP_4:         return (SlbPair){ SLB_4,            SLB_4 };
    case SDL_SCANCODE_KP_5:         return (SlbPair){ SLB_5,            SLB_CLEAR_INPUT };
    case SDL_SCANCODE_KP_6:         return (SlbPair){ SLB_6,            SLB_6 };
    case SDL_SCANCODE_KP_7:         return (SlbPair){ SLB_7,            SLB_COMPLETE };
    case SDL_SCANCODE_KP_8:         return (SlbPair){ SLB_8,            SLB_8 };
    case SDL_SCANCODE_KP_9:         return (SlbPair){ SLB_9,            SLB_PAGE };
    case SDL_SCANCODE_KP_PERIOD:    return (SlbPair){ SLB_PERIOD,       SLB_PERIOD };
    case SDL_SCANCODE_KP_PLUS:      return (SlbPair){ SLB_SCROLL,       SLB_SCROLL };
    case SDL_SCANCODE_KP_MINUS:     return (SlbPair){ SLB_REFRESH,      SLB_REFRESH };
    case SDL_SCANCODE_KP_ENTER:     return (SlbPair){ SLB_RETURN,       SLB_RETURN };
    case SDL_SCANCODE_KP_DIVIDE:    return (SlbPair){ SLB_SLASH,        SLB_SLASH };
    case SDL_SCANCODE_KP_MULTIPLY:  return (SlbPair){ SLB_COLON,        SLB_COLON };

    default:                        return base_typing_pair(sc);
    }
}

static SlbPair lookup_mac_ext(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_ESCAPE:       return (SlbPair){ SLB_SELECT,       SLB_SELECT };
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };

    case SDL_SCANCODE_F1:
    case SDL_SCANCODE_F2:
    case SDL_SCANCODE_F3:
    case SDL_SCANCODE_F4:
    case SDL_SCANCODE_F5:           return (SlbPair){ -1, -1 };
    case SDL_SCANCODE_F6:           return (SlbPair){ SLB_SQUARE,       SLB_SQUARE };
    case SDL_SCANCODE_F7:           return (SlbPair){ SLB_CIRCLE,       SLB_CIRCLE };
    case SDL_SCANCODE_F8:           return (SlbPair){ SLB_TRIANGLE,     SLB_TRIANGLE };
    case SDL_SCANCODE_F9:           return (SlbPair){ SLB_FUNCTION,     SLB_FUNCTION };
    case SDL_SCANCODE_F10:          return (SlbPair){ SLB_ESCAPE,       SLB_ESCAPE };
    case SDL_SCANCODE_F11:          return (SlbPair){ SLB_NETWORK,      SLB_NETWORK };
    case SDL_SCANCODE_F12:          return (SlbPair){ SLB_REFRESH,      SLB_REFRESH };
    case SDL_SCANCODE_F13:
    case SDL_SCANCODE_PRINTSCREEN:  return (SlbPair){ SLB_LOCAL,        SLB_LOCAL };
    case SDL_SCANCODE_F14:          return (SlbPair){ SLB_ESCAPE,       SLB_ESCAPE };
    case SDL_SCANCODE_F15:
    case SDL_SCANCODE_SCROLLLOCK:   return (SlbPair){ SLB_MODE_LOCK,    SLB_MODE_LOCK };

    case SDL_SCANCODE_INSERT:
    case SDL_SCANCODE_HELP:         return (SlbPair){ SLB_HELP,         SLB_HELP };
    case SDL_SCANCODE_HOME:         return (SlbPair){ SLB_COMPLETE,     SLB_COMPLETE };
    case SDL_SCANCODE_END:          return (SlbPair){ SLB_END,          SLB_END };
    case SDL_SCANCODE_PAGEUP:       return (SlbPair){ SLB_PAGE,         SLB_PAGE };
    case SDL_SCANCODE_PAGEDOWN:     return (SlbPair){ SLB_LINE,         SLB_LINE };
    case SDL_SCANCODE_DELETE:       return (SlbPair){ SLB_BACKSPACE,    SLB_BACKSPACE };

    case SDL_SCANCODE_LEFT:         return (SlbPair){ SLB_LEFT_HYPER,   SLB_LEFT_HYPER };
    case SDL_SCANCODE_UP:           return (SlbPair){ SLB_LEFT_SYMBOL,  SLB_LEFT_SYMBOL };

    case SDL_SCANCODE_KP_MULTIPLY:  return (SlbPair){ SLB_ABORT,        SLB_ABORT };
    case SDL_SCANCODE_KP_DIVIDE:    return (SlbPair){ SLB_RESUME,       SLB_RESUME };
    case SDL_SCANCODE_KP_ENTER:     return (SlbPair){ SLB_SCROLL,       SLB_SCROLL };
    case SDL_SCANCODE_KP_MINUS:
    case SDL_SCANCODE_KP_EQUALS:    return (SlbPair){ SLB_SUSPEND,      SLB_SUSPEND };
    case SDL_SCANCODE_NUMLOCKCLEAR:
    case SDL_SCANCODE_CLEAR:        return (SlbPair){ SLB_CLEAR_INPUT,  SLB_CLEAR_INPUT };

    default:                        return base_typing_pair(sc);
    }
}

static SlbPair lookup_nxp_ascii(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LALT:         return (SlbPair){ SLB_LEFT_META,    SLB_LEFT_META };
    case SDL_SCANCODE_RALT:         return (SlbPair){ SLB_RIGHT_META,   SLB_RIGHT_META };
    case SDL_SCANCODE_LGUI:         return (SlbPair){ SLB_LEFT_SUPER,   SLB_LEFT_SUPER };
    case SDL_SCANCODE_RGUI:         return (SlbPair){ SLB_RIGHT_SUPER,  SLB_RIGHT_SUPER };
    case SDL_SCANCODE_APPLICATION:  return (SlbPair){ SLB_RIGHT_SYMBOL, SLB_RIGHT_SYMBOL };
    default:                        return base_typing_pair(sc);
    }
}

static SlbPair lookup_profile_pair(IvoryKeymapId profile, SDL_Scancode sc) {
    switch (profile) {
    case IVORY_KEYMAP_XL1200:      return lookup_xl1200(sc);
    case IVORY_KEYMAP_NXP_DEFAULT: return lookup_nxp_default(sc);
    case IVORY_KEYMAP_NCD_N101:    return lookup_ncd_n101(sc);
    case IVORY_KEYMAP_NDS:         return lookup_nds(sc);
    case IVORY_KEYMAP_SUN_TYPE4:   return lookup_sun_type4(sc);
    case IVORY_KEYMAP_SGI_IRIS:    return lookup_sgi_iris(sc);
    case IVORY_KEYMAP_PC_101:      return lookup_pc_101(sc);
    case IVORY_KEYMAP_MAC_EXT:     return lookup_mac_ext(sc);
    case IVORY_KEYMAP_NXP_ASCII:   return lookup_nxp_ascii(sc);
    default:                       return (SlbPair){ -1, -1 };
    }
}

/* NXP1000 User's Guide pp. 11-12: translation after Ctrl-_ prefix. */
static int nxp_ascii_prefix_translate(SDL_Scancode sc, bool shift_down, bool *out_toggle_symbol) {
    *out_toggle_symbol = false;
    switch (sc) {
    case SDL_SCANCODE_A:      return SLB_ABORT;
    case SDL_SCANCODE_B:      return SLB_BACKSPACE;
    case SDL_SCANCODE_C:      return SLB_COMPLETE;
    case SDL_SCANCODE_E:      return SLB_END;
    case SDL_SCANCODE_F:      return SLB_REFRESH;
    case SDL_SCANCODE_H:      return SLB_HELP;
    case SDL_SCANCODE_I:      return SLB_CLEAR_INPUT;
    case SDL_SCANCODE_L:      return SLB_LINE;
    case SDL_SCANCODE_N:      return SLB_NETWORK;
    case SDL_SCANCODE_P:      return SLB_PAGE;
    case SDL_SCANCODE_R:      return SLB_RESUME;
    case SDL_SCANCODE_S:      return SLB_SUSPEND;
    case SDL_SCANCODE_X:      return SLB_ESCAPE;
    case SDL_SCANCODE_SPACE:  return SLB_SCROLL;
    case SDL_SCANCODE_1:      return shift_down ? -1 : SLB_SQUARE;
    case SDL_SCANCODE_2:      return shift_down ? SLB_SELECT : SLB_CIRCLE;
    case SDL_SCANCODE_3:      return shift_down ? SLB_FUNCTION : SLB_TRIANGLE;
    case SDL_SCANCODE_0:      return -1; /* NULL */
    case SDL_SCANCODE_MINUS:
        if (shift_down) {
            *out_toggle_symbol = true;
        }
        return -1;
    default:
        return -1;
    }
}

static void suppress_held_shifts(IvoryKeymapState *km, IvoryKeymapEmitFn emit, void *ctx) {
    if (!km->shift_suppressed && (km->shift_l_down || km->shift_r_down)) {
        if (km->shift_l_down) {
            emit_up(emit, ctx, km->pressed_slb[SDL_SCANCODE_LSHIFT]);
        }
        if (km->shift_r_down) {
            emit_up(emit, ctx, km->pressed_slb[SDL_SCANCODE_RSHIFT]);
        }
        km->shift_suppressed = true;
    }
}

static bool any_dual_legend_shifted_held(const IvoryKeymapState *km) {
    for (uint32_t i = 0; i < 512U; ++i) {
        if (km->pressed_slb[i] >= 0) {
            SlbPair p = lookup_profile_pair(km->profile, (SDL_Scancode)i);
            if (p.shifted != p.normal && km->pressed_slb[i] == p.shifted) {
                return true;
            }
        }
    }
    return false;
}

static void restore_held_shifts(IvoryKeymapState *km, IvoryKeymapEmitFn emit, void *ctx) {
    if (km->shift_suppressed && !any_dual_legend_shifted_held(km)) {
        km->shift_suppressed = false;
        if (km->shift_l_down && km->pressed_slb[SDL_SCANCODE_LSHIFT] >= 0) {
            emit_down(emit, ctx, km->pressed_slb[SDL_SCANCODE_LSHIFT]);
        }
        if (km->shift_r_down && km->pressed_slb[SDL_SCANCODE_RSHIFT] >= 0) {
            emit_down(emit, ctx, km->pressed_slb[SDL_SCANCODE_RSHIFT]);
        }
    }
}

static void emit_key_with_oneshot_mods(IvoryKeymapState *km, int slb,
                                       IvoryKeymapEmitFn emit, void *ctx) {
    uint8_t mods = km->ascii_oneshot_mods;
    km->ascii_oneshot_mods = 0U;

    bool send_shift  = ((mods & MOD_SHIFT)  != 0U) && !km->shift_l_down && !km->shift_r_down;
    bool send_ctrl   = ((mods & MOD_CTRL)   != 0U) && !km->ctrl_l_down  && !km->ctrl_r_down;
    bool send_meta   = ((mods & MOD_META)   != 0U);
    bool send_super  = ((mods & MOD_SUPER)  != 0U);
    bool send_hyper  = ((mods & MOD_HYPER)  != 0U);
    bool send_symbol = ((mods & MOD_SYMBOL) != 0U);

    if (send_shift)  { emit_down(emit, ctx, SLB_LEFT_SHIFT); }
    if (send_ctrl)   { emit_down(emit, ctx, SLB_LEFT_CONTROL); }
    if (send_meta)   { emit_down(emit, ctx, SLB_LEFT_META); }
    if (send_super)  { emit_down(emit, ctx, SLB_LEFT_SUPER); }
    if (send_hyper)  { emit_down(emit, ctx, SLB_LEFT_HYPER); }
    if (send_symbol) { emit_down(emit, ctx, SLB_LEFT_SYMBOL); }

    emit_down(emit, ctx, slb);

    if (send_symbol) { emit_up(emit, ctx, SLB_LEFT_SYMBOL); }
    if (send_hyper)  { emit_up(emit, ctx, SLB_LEFT_HYPER); }
    if (send_super)  { emit_up(emit, ctx, SLB_LEFT_SUPER); }
    if (send_meta)   { emit_up(emit, ctx, SLB_LEFT_META); }
    if (send_ctrl)   { emit_up(emit, ctx, SLB_LEFT_CONTROL); }
    if (send_shift)  { emit_up(emit, ctx, SLB_LEFT_SHIFT); }
}

const IvoryKeymapInfo *ivory_keymap_info(IvoryKeymapId id) {
    if ((int)id < 0 || (int)id >= IVORY_KEYMAP_COUNT) {
        return NULL;
    }
    return &k_keymap_info[id];
}

bool ivory_keymap_parse_name(const char *name, IvoryKeymapId *out_id) {
    if (name == NULL || *name == '\0') {
        return false;
    }

    IvoryKeymapId matched = IVORY_KEYMAP_XL1200;
    bool found = false;

    for (int i = 0; i < IVORY_KEYMAP_COUNT; ++i) {
        if (ascii_streq_nocase(name, k_keymap_info[i].cli_name) ||
            ascii_streq_nocase(name, k_keymap_info[i].badge_tag)) {
            matched = k_keymap_info[i].id;
            found = true;
            break;
        }
    }

    if (!found) {
        if (ascii_streq_nocase(name, "default")) {
            matched = IVORY_KEYMAP_XL1200;
            found = true;
        } else if (ascii_streq_nocase(name, "nxp")) {
            matched = IVORY_KEYMAP_NXP_DEFAULT;
            found = true;
        } else if (ascii_streq_nocase(name, "sun4") || ascii_streq_nocase(name, "sun-type4")) {
            matched = IVORY_KEYMAP_SUN_TYPE4;
            found = true;
        } else if (ascii_streq_nocase(name, "mac")) {
            matched = IVORY_KEYMAP_MAC_EXT;
            found = true;
        } else if (ascii_streq_nocase(name, "ascii")) {
            matched = IVORY_KEYMAP_NXP_ASCII;
            found = true;
        } else if (ascii_streq_nocase(name, "ncd-n-101")) {
            matched = IVORY_KEYMAP_NCD_N101;
            found = true;
        }
    }

    if (found && out_id != NULL) {
        *out_id = matched;
    }
    return found;
}

void ivory_keymap_init(IvoryKeymapState *km, IvoryKeymapId profile) {
    if (km == NULL) {
        return;
    }
    if ((int)profile < 0 || (int)profile >= IVORY_KEYMAP_COUNT) {
        profile = IVORY_KEYMAP_XL1200;
    }
    km->profile = profile;
    for (uint32_t i = 0; i < 512U; ++i) {
        km->pressed_slb[i] = -1;
    }
    km->shift_l_down = false;
    km->shift_r_down = false;
    km->ctrl_l_down = false;
    km->ctrl_r_down = false;
    km->shift_suppressed = false;
    km->ascii_prefix_armed = false;
    km->ascii_oneshot_mods = 0U;
}

void ivory_keymap_release_all(IvoryKeymapState *km, IvoryKeymapEmitFn emit, void *ctx) {
    if (km == NULL) {
        return;
    }
    for (uint32_t i = 0; i < 512U; ++i) {
        if (km->pressed_slb[i] >= 0) {
            bool skip_suppressed_shift = km->shift_suppressed &&
                (i == SDL_SCANCODE_LSHIFT || i == SDL_SCANCODE_RSHIFT);
            if (!skip_suppressed_shift) {
                emit_up(emit, ctx, km->pressed_slb[i]);
            }
            km->pressed_slb[i] = -1;
        }
    }
    km->shift_l_down = false;
    km->shift_r_down = false;
    km->ctrl_l_down = false;
    km->ctrl_r_down = false;
    km->shift_suppressed = false;
    km->ascii_prefix_armed = false;
    km->ascii_oneshot_mods = 0U;
}

void ivory_keymap_set_profile(IvoryKeymapState *km, IvoryKeymapId profile,
                              IvoryKeymapEmitFn emit, void *ctx) {
    if (km == NULL || (int)profile < 0 || (int)profile >= IVORY_KEYMAP_COUNT) {
        return;
    }
    if (km->profile != profile) {
        ivory_keymap_release_all(km, emit, ctx);
        km->profile = profile;
    }
}

int ivory_keymap_scancode_to_slb(IvoryKeymapId profile, uint32_t sdl_scancode, bool shifted) {
    if ((int)profile < 0 || (int)profile >= IVORY_KEYMAP_COUNT || sdl_scancode >= 512U) {
        return -1;
    }
    SlbPair pair = lookup_profile_pair(profile, (SDL_Scancode)sdl_scancode);
    if (pair.normal < 0) {
        return -1;
    }
    return shifted ? pair.shifted : pair.normal;
}

void ivory_keymap_handle_key(IvoryKeymapState *km, uint32_t sdl_scancode,
                             bool is_down, bool is_repeat,
                             IvoryKeymapEmitFn emit, void *ctx) {
    if (km == NULL || sdl_scancode >= 512U) {
        return;
    }

    SDL_Scancode sc = (SDL_Scancode)sdl_scancode;

    if (!is_down) {
        if (sc == SDL_SCANCODE_LSHIFT) {
            km->shift_l_down = false;
            if (km->pressed_slb[sc] >= 0) {
                if (!km->shift_suppressed) {
                    emit_up(emit, ctx, km->pressed_slb[sc]);
                }
                km->pressed_slb[sc] = -1;
            }
            return;
        }
        if (sc == SDL_SCANCODE_RSHIFT) {
            km->shift_r_down = false;
            if (km->pressed_slb[sc] >= 0) {
                if (!km->shift_suppressed) {
                    emit_up(emit, ctx, km->pressed_slb[sc]);
                }
                km->pressed_slb[sc] = -1;
            }
            return;
        }
        if (sc == SDL_SCANCODE_LCTRL) {
            km->ctrl_l_down = false;
        } else if (sc == SDL_SCANCODE_RCTRL) {
            km->ctrl_r_down = false;
        }

        if (km->pressed_slb[sc] >= 0) {
            emit_up(emit, ctx, km->pressed_slb[sc]);
            km->pressed_slb[sc] = -1;
        }
        restore_held_shifts(km, emit, ctx);
        return;
    }

    /* Key down */
    if (is_repeat) {
        /*
         * Authentic Symbolics SLB keyboards emit KEY-DOWN once per key press;
         * key repeating uses the dedicated REPEAT key or Genera's kbd-repeat patch.
         * Suppress host OS typematic repeats by default.
         */
        return;
    }

    /* Release any stale latched SLB for this scancode before re-latching. */
    if (km->pressed_slb[sc] >= 0) {
        if (!(km->shift_suppressed && (sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT))) {
            emit_up(emit, ctx, km->pressed_slb[sc]);
        }
        km->pressed_slb[sc] = -1;
    }

    if (sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT) {
        SlbPair pair = lookup_profile_pair(km->profile, sc);
        if (pair.normal < 0) {
            return;
        }
        if (sc == SDL_SCANCODE_LSHIFT) {
            km->shift_l_down = true;
        } else {
            km->shift_r_down = true;
        }
        km->pressed_slb[sc] = pair.normal;
        if (km->shift_suppressed) {
            /* User re-pressed a Shift key explicitly; cancel prior suppression. */
            km->shift_suppressed = false;
            if (sc == SDL_SCANCODE_LSHIFT && km->shift_r_down &&
                km->pressed_slb[SDL_SCANCODE_RSHIFT] >= 0) {
                emit_down(emit, ctx, km->pressed_slb[SDL_SCANCODE_RSHIFT]);
            } else if (sc == SDL_SCANCODE_RSHIFT && km->shift_l_down &&
                       km->pressed_slb[SDL_SCANCODE_LSHIFT] >= 0) {
                emit_down(emit, ctx, km->pressed_slb[SDL_SCANCODE_LSHIFT]);
            }
        }
        emit_down(emit, ctx, pair.normal);
        return;
    }

    if (sc == SDL_SCANCODE_LCTRL || sc == SDL_SCANCODE_RCTRL) {
        SlbPair pair = lookup_profile_pair(km->profile, sc);
        if (sc == SDL_SCANCODE_LCTRL) {
            km->ctrl_l_down = true;
        } else {
            km->ctrl_r_down = true;
        }
        if (pair.normal >= 0) {
            km->pressed_slb[sc] = pair.normal;
            emit_down(emit, ctx, pair.normal);
        }
        return;
    }

    bool shift_down = km->shift_l_down || km->shift_r_down;
    bool ctrl_down  = km->ctrl_l_down  || km->ctrl_r_down;

    if (km->profile == IVORY_KEYMAP_NXP_ASCII) {
        if (km->ascii_prefix_armed) {
            /* Ignore pure modifier presses (Alt/Meta/Super) so chords stay intact. */
            SlbPair raw = lookup_profile_pair(km->profile, sc);
            if (raw.normal == SLB_LEFT_META || raw.normal == SLB_RIGHT_META ||
                raw.normal == SLB_LEFT_SUPER || raw.normal == SLB_RIGHT_SUPER ||
                raw.normal == SLB_RIGHT_SYMBOL || raw.normal == SLB_CAPS_LOCK) {
                km->pressed_slb[sc] = raw.normal;
                emit_down(emit, ctx, raw.normal);
                return;
            }

            km->ascii_prefix_armed = false;
            bool toggle_symbol = false;
            int translated = nxp_ascii_prefix_translate(sc, shift_down, &toggle_symbol);
            if (toggle_symbol) {
                km->ascii_oneshot_mods ^= MOD_SYMBOL;
                return;
            }
            if (translated < 0) {
                return;
            }
            if (shift_down && (km->ascii_oneshot_mods & MOD_SHIFT) == 0U) {
                suppress_held_shifts(km, emit, ctx);
            }
            km->pressed_slb[sc] = (int8_t)translated;
            emit_key_with_oneshot_mods(km, translated, emit, ctx);
            return;
        }

        if (ctrl_down) {
            if (sc == SDL_SCANCODE_MINUS) {
                km->ascii_prefix_armed = true;
                return;
            }
            if (sc == SDL_SCANCODE_6) {
                km->ascii_oneshot_mods ^= MOD_CTRL;
                return;
            }
            if (sc == SDL_SCANCODE_LEFTBRACKET) {
                km->ascii_oneshot_mods ^= MOD_META;
                return;
            }
            if (sc == SDL_SCANCODE_RIGHTBRACKET) {
                km->ascii_oneshot_mods ^= MOD_SUPER;
                return;
            }
            if (sc == SDL_SCANCODE_BACKSLASH) {
                km->ascii_oneshot_mods ^= MOD_HYPER;
                return;
            }
            if (sc == SDL_SCANCODE_2 && shift_down) {
                km->ascii_oneshot_mods ^= MOD_SHIFT;
                return;
            }
        }

        SlbPair pair = lookup_profile_pair(km->profile, sc);
        if (pair.normal < 0) {
            return;
        }
        /* Standalone modifier keys do not consume one-shot mods. */
        if (pair.normal == SLB_LEFT_META || pair.normal == SLB_RIGHT_META ||
            pair.normal == SLB_LEFT_SUPER || pair.normal == SLB_RIGHT_SUPER ||
            pair.normal == SLB_RIGHT_SYMBOL || pair.normal == SLB_CAPS_LOCK) {
            km->pressed_slb[sc] = pair.normal;
            emit_down(emit, ctx, pair.normal);
            return;
        }
        km->pressed_slb[sc] = pair.normal;
        if (km->ascii_oneshot_mods != 0U) {
            emit_key_with_oneshot_mods(km, pair.normal, emit, ctx);
        } else {
            emit_down(emit, ctx, pair.normal);
        }
        return;
    }

    SlbPair pair = lookup_profile_pair(km->profile, sc);
    if (pair.normal < 0) {
        return;
    }

    if (shift_down && pair.shifted != pair.normal) {
        suppress_held_shifts(km, emit, ctx);
        km->pressed_slb[sc] = pair.shifted;
        emit_down(emit, ctx, pair.shifted);
    } else {
        km->pressed_slb[sc] = pair.normal;
        emit_down(emit, ctx, pair.normal);
    }
}

/* ========================================================================== *
 * Keymap Introspection & Authentic Symbolics ASCII-to-SLB Synthesis          *
 * ========================================================================== */

static const char *const k_slb_names[SLB_KEY_COUNT] = {
    [SLB_LOCAL]         = "LOCAL",
    [SLB_CAPS_LOCK]     = "CAPS",
    [SLB_LEFT_HYPER]    = "L-HYPER",
    [SLB_LEFT_META]     = "L-META",
    [SLB_RIGHT_CONTROL] = "R-CTRL",
    [SLB_RIGHT_SUPER]   = "R-SUPER",
    [SLB_SCROLL]        = "SCROLL",
    [SLB_MODE_LOCK]     = "MODE",
    [SLB_SELECT]        = "SELECT",
    [SLB_LEFT_SYMBOL]   = "L-SYM",
    [SLB_LEFT_SUPER]    = "L-SUPER",
    [SLB_LEFT_CONTROL]  = "L-CTRL",
    [SLB_SPACE]         = "SPACE",
    [SLB_RIGHT_META]    = "R-META",
    [SLB_RIGHT_HYPER]   = "R-HYPER",
    [SLB_END]           = "END",
    [SLB_Z]             = "Z",
    [SLB_C]             = "C",
    [SLB_B]             = "B",
    [SLB_M]             = "M",
    [SLB_PERIOD]        = ".",
    [SLB_RIGHT_SHIFT]   = "R-SHIFT",
    [SLB_REPEAT]        = "REPEAT",
    [SLB_ABORT]         = "ABORT",
    [SLB_LEFT_SHIFT]    = "L-SHIFT",
    [SLB_X]             = "X",
    [SLB_V]             = "V",
    [SLB_N]             = "N",
    [SLB_COMMA]         = ",",
    [SLB_SLASH]         = "/",
    [SLB_RIGHT_SYMBOL]  = "R-SYM",
    [SLB_HELP]          = "HELP",
    [SLB_RUBOUT]        = "RUBOUT",
    [SLB_S]             = "S",
    [SLB_F]             = "F",
    [SLB_H]             = "H",
    [SLB_K]             = "K",
    [SLB_SEMICOLON]     = ";",
    [SLB_RETURN]        = "RETURN",
    [SLB_COMPLETE]      = "COMPLETE",
    [SLB_NETWORK]       = "NETWORK",
    [SLB_A]             = "A",
    [SLB_D]             = "D",
    [SLB_G]             = "G",
    [SLB_J]             = "J",
    [SLB_L]             = "L",
    [SLB_APOSTROPHE]    = "'",
    [SLB_LINE]          = "LINE",
    [SLB_FUNCTION]      = "FUNCTION",
    [SLB_W]             = "W",
    [SLB_R]             = "R",
    [SLB_Y]             = "Y",
    [SLB_I]             = "I",
    [SLB_P]             = "P",
    [SLB_RPAREN]        = ")",
    [SLB_PAGE]          = "PAGE",
    [SLB_TAB]           = "TAB",
    [SLB_Q]             = "Q",
    [SLB_E]             = "E",
    [SLB_T]             = "T",
    [SLB_U]             = "U",
    [SLB_O]             = "O",
    [SLB_LPAREN]        = "(",
    [SLB_BACKSPACE]     = "BS",
    [SLB_COLON]         = ":",
    [SLB_2]             = "2",
    [SLB_4]             = "4",
    [SLB_6]             = "6",
    [SLB_8]             = "8",
    [SLB_0]             = "0",
    [SLB_EQUALS]        = "=",
    [SLB_BACKSLASH]     = "\\",
    [SLB_1]             = "1",
    [SLB_3]             = "3",
    [SLB_5]             = "5",
    [SLB_7]             = "7",
    [SLB_9]             = "9",
    [SLB_MINUS]         = "-",
    [SLB_GRAVE]         = "`",
    [SLB_BAR]           = "|",
    [SLB_ESCAPE]        = "ESC",
    [SLB_REFRESH]       = "REFRESH",
    [SLB_SQUARE]        = "SQUARE",
    [SLB_CIRCLE]        = "CIRCLE",
    [SLB_TRIANGLE]      = "TRIANGLE",
    [SLB_CLEAR_INPUT]   = "CLEAR",
    [SLB_SUSPEND]       = "SUSPEND",
    [SLB_RESUME]        = "RESUME"
};

const char *ivory_keymap_slb_name(uint8_t slb_code) {
    if (slb_code >= (uint8_t)SLB_KEY_COUNT) {
        return NULL;
    }
    return k_slb_names[slb_code];
}

static const char *compact_scancode_name(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_A:              return "A";
    case SDL_SCANCODE_B:              return "B";
    case SDL_SCANCODE_C:              return "C";
    case SDL_SCANCODE_D:              return "D";
    case SDL_SCANCODE_E:              return "E";
    case SDL_SCANCODE_F:              return "F";
    case SDL_SCANCODE_G:              return "G";
    case SDL_SCANCODE_H:              return "H";
    case SDL_SCANCODE_I:              return "I";
    case SDL_SCANCODE_J:              return "J";
    case SDL_SCANCODE_K:              return "K";
    case SDL_SCANCODE_L:              return "L";
    case SDL_SCANCODE_M:              return "M";
    case SDL_SCANCODE_N:              return "N";
    case SDL_SCANCODE_O:              return "O";
    case SDL_SCANCODE_P:              return "P";
    case SDL_SCANCODE_Q:              return "Q";
    case SDL_SCANCODE_R:              return "R";
    case SDL_SCANCODE_S:              return "S";
    case SDL_SCANCODE_T:              return "T";
    case SDL_SCANCODE_U:              return "U";
    case SDL_SCANCODE_V:              return "V";
    case SDL_SCANCODE_W:              return "W";
    case SDL_SCANCODE_X:              return "X";
    case SDL_SCANCODE_Y:              return "Y";
    case SDL_SCANCODE_Z:              return "Z";

    case SDL_SCANCODE_1:              return "1";
    case SDL_SCANCODE_2:              return "2";
    case SDL_SCANCODE_3:              return "3";
    case SDL_SCANCODE_4:              return "4";
    case SDL_SCANCODE_5:              return "5";
    case SDL_SCANCODE_6:              return "6";
    case SDL_SCANCODE_7:              return "7";
    case SDL_SCANCODE_8:              return "8";
    case SDL_SCANCODE_9:              return "9";
    case SDL_SCANCODE_0:              return "0";

    case SDL_SCANCODE_RETURN:         return "Ret";
    case SDL_SCANCODE_ESCAPE:         return "Esc";
    case SDL_SCANCODE_BACKSPACE:      return "Bksp";
    case SDL_SCANCODE_TAB:            return "Tab";
    case SDL_SCANCODE_SPACE:          return "Spc";
    case SDL_SCANCODE_MINUS:          return "-";
    case SDL_SCANCODE_EQUALS:         return "=";
    case SDL_SCANCODE_LEFTBRACKET:    return "[";
    case SDL_SCANCODE_RIGHTBRACKET:   return "]";
    case SDL_SCANCODE_BACKSLASH:      return "\\";
    case SDL_SCANCODE_NONUSBACKSLASH: return "Iso\\";
    case SDL_SCANCODE_SEMICOLON:      return ";";
    case SDL_SCANCODE_APOSTROPHE:     return "'";
    case SDL_SCANCODE_GRAVE:          return "`";
    case SDL_SCANCODE_COMMA:          return ",";
    case SDL_SCANCODE_PERIOD:         return ".";
    case SDL_SCANCODE_SLASH:          return "/";

    case SDL_SCANCODE_CAPSLOCK:       return "Caps";
    case SDL_SCANCODE_LSHIFT:         return "LShift";
    case SDL_SCANCODE_RSHIFT:         return "RShift";
    case SDL_SCANCODE_LCTRL:          return "LCtrl";
    case SDL_SCANCODE_RCTRL:          return "RCtrl";
    case SDL_SCANCODE_LALT:           return "LAlt";
    case SDL_SCANCODE_RALT:           return "RAlt";
    case SDL_SCANCODE_LGUI:           return "LGui";
    case SDL_SCANCODE_RGUI:           return "RGui";
    case SDL_SCANCODE_APPLICATION:    return "Menu";
    case SDL_SCANCODE_MENU:           return "Menu";

    case SDL_SCANCODE_F1:             return "F1";
    case SDL_SCANCODE_F2:             return "F2";
    case SDL_SCANCODE_F3:             return "F3";
    case SDL_SCANCODE_F4:             return "F4";
    case SDL_SCANCODE_F5:             return "F5";
    case SDL_SCANCODE_F6:             return "F6";
    case SDL_SCANCODE_F7:             return "F7";
    case SDL_SCANCODE_F8:             return "F8";
    case SDL_SCANCODE_F9:             return "F9";
    case SDL_SCANCODE_F10:            return "F10";
    case SDL_SCANCODE_F11:            return "F11";
    case SDL_SCANCODE_F12:            return "F12";
    case SDL_SCANCODE_F13:            return "F13";
    case SDL_SCANCODE_F14:            return "F14";
    case SDL_SCANCODE_F15:            return "F15";
    case SDL_SCANCODE_F21:            return "F21";

    case SDL_SCANCODE_PRINTSCREEN:    return "PrtSc";
    case SDL_SCANCODE_SCROLLLOCK:     return "ScrLk";
    case SDL_SCANCODE_PAUSE:          return "Pause";
    case SDL_SCANCODE_INSERT:         return "Ins";
    case SDL_SCANCODE_HOME:           return "Home";
    case SDL_SCANCODE_PAGEUP:         return "PgUp";
    case SDL_SCANCODE_DELETE:         return "Del";
    case SDL_SCANCODE_END:            return "End";
    case SDL_SCANCODE_PAGEDOWN:       return "PgDn";
    case SDL_SCANCODE_RIGHT:          return "Right";
    case SDL_SCANCODE_LEFT:           return "Left";
    case SDL_SCANCODE_DOWN:           return "Down";
    case SDL_SCANCODE_UP:             return "Up";
    case SDL_SCANCODE_NUMLOCKCLEAR:   return "NumLk";
    case SDL_SCANCODE_CLEAR:          return "Clr";

    case SDL_SCANCODE_KP_DIVIDE:      return "KP/";
    case SDL_SCANCODE_KP_MULTIPLY:    return "KP*";
    case SDL_SCANCODE_KP_MINUS:       return "KP-";
    case SDL_SCANCODE_KP_PLUS:        return "KP+";
    case SDL_SCANCODE_KP_ENTER:       return "KPEnt";
    case SDL_SCANCODE_KP_1:           return "KP1";
    case SDL_SCANCODE_KP_2:           return "KP2";
    case SDL_SCANCODE_KP_3:           return "KP3";
    case SDL_SCANCODE_KP_4:           return "KP4";
    case SDL_SCANCODE_KP_5:           return "KP5";
    case SDL_SCANCODE_KP_6:           return "KP6";
    case SDL_SCANCODE_KP_7:           return "KP7";
    case SDL_SCANCODE_KP_8:           return "KP8";
    case SDL_SCANCODE_KP_9:           return "KP9";
    case SDL_SCANCODE_KP_0:           return "KP0";
    case SDL_SCANCODE_KP_PERIOD:      return "KP.";
    case SDL_SCANCODE_KP_EQUALS:      return "KP=";

    case SDL_SCANCODE_HELP:           return "Help";
    case SDL_SCANCODE_SELECT:         return "Sel";
    case SDL_SCANCODE_STOP:           return "Stop";
    case SDL_SCANCODE_CANCEL:         return "Cncl";
    default:                          return NULL;
    }
}

static bool write_host_label(char *out_label, size_t cap, const char *prefix, const char *name) {
    if (out_label == NULL || cap == 0U) {
        return true;
    }
    if (prefix != NULL && prefix[0] != '\0') {
        (void)snprintf(out_label, cap, "%s%s", prefix, name);
    } else {
        (void)snprintf(out_label, cap, "%s", name);
    }
    return true;
}

static const char *nxp_ascii_hint_for_slb(uint8_t slb_code) {
    switch (slb_code) {
    case SLB_ABORT:       return "C-_ A";
    case SLB_BACKSPACE:   return "C-_ B";
    case SLB_COMPLETE:    return "C-_ C";
    case SLB_END:         return "C-_ E";
    case SLB_REFRESH:     return "C-_ F";
    case SLB_HELP:        return "C-_ H";
    case SLB_CLEAR_INPUT: return "C-_ I";
    case SLB_LINE:        return "C-_ L";
    case SLB_NETWORK:     return "C-_ N";
    case SLB_PAGE:        return "C-_ P";
    case SLB_RESUME:      return "C-_ R";
    case SLB_SUSPEND:     return "C-_ S";
    case SLB_ESCAPE:      return "C-_ X";
    case SLB_SCROLL:      return "C-_ Spc";
    case SLB_SQUARE:      return "C-_ 1";
    case SLB_CIRCLE:      return "C-_ 2";
    case SLB_SELECT:      return "C-_ @";
    case SLB_TRIANGLE:    return "C-_ 3";
    case SLB_FUNCTION:    return "C-_ #";
    case SLB_LEFT_SYMBOL: return "C-_ _";
    case SLB_LEFT_HYPER:  return "C-\\";
    default:              return NULL;
    }
}

bool ivory_keymap_find_host_key(IvoryKeymapId profile, uint8_t slb_code,
                                char *out_label, size_t cap) {
    if (out_label != NULL && cap > 0U) {
        out_label[0] = '\0';
    }
    if ((int)profile < 0 || (int)profile >= IVORY_KEYMAP_COUNT ||
        slb_code >= (uint8_t)SLB_KEY_COUNT) {
        return false;
    }

    /*
     * Priority-tiered reverse lookup so standard host keys (main typing,
     * modifiers, F1..F15, standard nav) win over keypad/ISO/exotic aliases,
     * and X11 Shift+F1..F12 dual-legends are surfaced cleanly.
     */
    static const SDL_Scancode k_tier1_primary[] = {
        SDL_SCANCODE_A, SDL_SCANCODE_B, SDL_SCANCODE_C, SDL_SCANCODE_D,
        SDL_SCANCODE_E, SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H,
        SDL_SCANCODE_I, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L,
        SDL_SCANCODE_M, SDL_SCANCODE_N, SDL_SCANCODE_O, SDL_SCANCODE_P,
        SDL_SCANCODE_Q, SDL_SCANCODE_R, SDL_SCANCODE_S, SDL_SCANCODE_T,
        SDL_SCANCODE_U, SDL_SCANCODE_V, SDL_SCANCODE_W, SDL_SCANCODE_X,
        SDL_SCANCODE_Y, SDL_SCANCODE_Z,
        SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
        SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8,
        SDL_SCANCODE_9, SDL_SCANCODE_0,
        SDL_SCANCODE_RETURN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_BACKSPACE,
        SDL_SCANCODE_TAB, SDL_SCANCODE_SPACE, SDL_SCANCODE_MINUS,
        SDL_SCANCODE_EQUALS, SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET,
        SDL_SCANCODE_BACKSLASH, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE,
        SDL_SCANCODE_GRAVE, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
        SDL_SCANCODE_SLASH,
        SDL_SCANCODE_CAPSLOCK,
        SDL_SCANCODE_LSHIFT, SDL_SCANCODE_RSHIFT,
        SDL_SCANCODE_LCTRL, SDL_SCANCODE_RCTRL,
        SDL_SCANCODE_LALT, SDL_SCANCODE_RALT,
        SDL_SCANCODE_LGUI, SDL_SCANCODE_RGUI,
        SDL_SCANCODE_APPLICATION,
        SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4,
        SDL_SCANCODE_F5, SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8,
        SDL_SCANCODE_F9, SDL_SCANCODE_F10, SDL_SCANCODE_F11, SDL_SCANCODE_F12,
        SDL_SCANCODE_F13, SDL_SCANCODE_F14, SDL_SCANCODE_F15,
        SDL_SCANCODE_INSERT, SDL_SCANCODE_DELETE,
        SDL_SCANCODE_HOME, SDL_SCANCODE_END,
        SDL_SCANCODE_PAGEUP, SDL_SCANCODE_PAGEDOWN,
        SDL_SCANCODE_PRINTSCREEN, SDL_SCANCODE_SCROLLLOCK, SDL_SCANCODE_PAUSE,
        SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN
    };

    /* Tier 1: unshifted primary keys */
    for (size_t i = 0U; i < sizeof(k_tier1_primary) / sizeof(k_tier1_primary[0]); ++i) {
        SDL_Scancode sc = k_tier1_primary[i];
        SlbPair pair = lookup_profile_pair(profile, sc);
        if (pair.normal == (int8_t)slb_code) {
            const char *nm = compact_scancode_name(sc);
            if (nm != NULL) {
                return write_host_label(out_label, cap, NULL, nm);
            }
        }
    }

    /* Tier 2: shifted dual-legend on F1..F12 */
    for (int sc_i = (int)SDL_SCANCODE_F1; sc_i <= (int)SDL_SCANCODE_F12; ++sc_i) {
        SDL_Scancode sc = (SDL_Scancode)sc_i;
        SlbPair pair = lookup_profile_pair(profile, sc);
        if (pair.shifted != pair.normal && pair.shifted == (int8_t)slb_code) {
            const char *nm = compact_scancode_name(sc);
            if (nm != NULL) {
                return write_host_label(out_label, cap, "S+", nm);
            }
        }
    }

    /* Tier 3: keypad keys (unshifted first, then shifted) */
    static const SDL_Scancode k_tier3_keypad[] = {
        SDL_SCANCODE_KP_DIVIDE, SDL_SCANCODE_KP_MULTIPLY,
        SDL_SCANCODE_KP_MINUS, SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_KP_ENTER,
        SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_2,
        SDL_SCANCODE_KP_3, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_5,
        SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_7, SDL_SCANCODE_KP_8,
        SDL_SCANCODE_KP_9, SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_KP_EQUALS,
        SDL_SCANCODE_NUMLOCKCLEAR
    };
    for (size_t i = 0U; i < sizeof(k_tier3_keypad) / sizeof(k_tier3_keypad[0]); ++i) {
        SDL_Scancode sc = k_tier3_keypad[i];
        SlbPair pair = lookup_profile_pair(profile, sc);
        if (pair.normal == (int8_t)slb_code) {
            const char *nm = compact_scancode_name(sc);
            if (nm != NULL) {
                return write_host_label(out_label, cap, NULL, nm);
            }
        }
    }
    for (size_t i = 0U; i < sizeof(k_tier3_keypad) / sizeof(k_tier3_keypad[0]); ++i) {
        SDL_Scancode sc = k_tier3_keypad[i];
        SlbPair pair = lookup_profile_pair(profile, sc);
        if (pair.shifted != pair.normal && pair.shifted == (int8_t)slb_code) {
            const char *nm = compact_scancode_name(sc);
            if (nm != NULL) {
                return write_host_label(out_label, cap, "S+", nm);
            }
        }
    }

    /* Tier 4: remaining scancodes (ISO \, F21, Help, Select, Clear, Menu, etc.) */
    for (uint32_t sc_u = 0U; sc_u < 512U; ++sc_u) {
        SDL_Scancode sc = (SDL_Scancode)sc_u;
        SlbPair pair = lookup_profile_pair(profile, sc);
        if (pair.normal == (int8_t)slb_code) {
            const char *nm = compact_scancode_name(sc);
            if (nm != NULL) {
                return write_host_label(out_label, cap, NULL, nm);
            }
        }
    }

    /* Tier 5: NXP ASCII Ctrl-_ prefix hints */
    if (profile == IVORY_KEYMAP_NXP_ASCII) {
        const char *hint = nxp_ascii_hint_for_slb(slb_code);
        if (hint != NULL) {
            return write_host_label(out_label, cap, NULL, hint);
        }
    }

    return false;
}

bool ivory_keymap_ascii_to_slb(char ch, uint8_t *out_slb, bool *out_need_shift) {
    uint8_t slb = 0U;
    bool shift = false;

    if (ch >= 'a' && ch <= 'z') {
        static const uint8_t k_alpha[26] = {
            SLB_A, SLB_B, SLB_C, SLB_D, SLB_E, SLB_F, SLB_G, SLB_H, SLB_I,
            SLB_J, SLB_K, SLB_L, SLB_M, SLB_N, SLB_O, SLB_P, SLB_Q, SLB_R,
            SLB_S, SLB_T, SLB_U, SLB_V, SLB_W, SLB_X, SLB_Y, SLB_Z
        };
        slb = k_alpha[(unsigned char)(ch - 'a')];
    } else if (ch >= 'A' && ch <= 'Z') {
        static const uint8_t k_alpha[26] = {
            SLB_A, SLB_B, SLB_C, SLB_D, SLB_E, SLB_F, SLB_G, SLB_H, SLB_I,
            SLB_J, SLB_K, SLB_L, SLB_M, SLB_N, SLB_O, SLB_P, SLB_Q, SLB_R,
            SLB_S, SLB_T, SLB_U, SLB_V, SLB_W, SLB_X, SLB_Y, SLB_Z
        };
        slb = k_alpha[(unsigned char)(ch - 'A')];
        shift = true;
    } else if (ch >= '0' && ch <= '9') {
        static const uint8_t k_digits[10] = {
            SLB_0, SLB_1, SLB_2, SLB_3, SLB_4, SLB_5, SLB_6, SLB_7, SLB_8, SLB_9
        };
        slb = k_digits[(unsigned char)(ch - '0')];
    } else {
        switch ((unsigned char)ch) {
        case ' ':  slb = SLB_SPACE;      shift = false; break;
        case '\n':
        case '\r': slb = SLB_RETURN;     shift = false; break;
        case '\t': slb = SLB_TAB;        shift = false; break;
        case '\b': slb = SLB_RUBOUT;     shift = false; break;
        case 0x1B: slb = SLB_ESCAPE;     shift = false; break;

        /* Authentic Symbolics *symbolics-keyboard-mapping* punctuation */
        case '!':  slb = SLB_1;          shift = true;  break;
        case '@':  slb = SLB_2;          shift = true;  break;
        case '#':  slb = SLB_3;          shift = true;  break;
        case '$':  slb = SLB_4;          shift = true;  break;
        case '%':  slb = SLB_5;          shift = true;  break;
        case '^':  slb = SLB_6;          shift = true;  break;
        case '&':  slb = SLB_7;          shift = true;  break;
        case '*':  slb = SLB_8;          shift = true;  break;
        case '(':  slb = SLB_LPAREN;     shift = false; break; /* Unshifted on Symbolics */
        case ')':  slb = SLB_RPAREN;     shift = false; break; /* Unshifted on Symbolics */
        case '[':  slb = SLB_LPAREN;     shift = true;  break;
        case ']':  slb = SLB_RPAREN;     shift = true;  break;
        case ':':  slb = SLB_COLON;      shift = false; break; /* Unshifted on Symbolics */
        case ';':  slb = SLB_SEMICOLON;  shift = false; break;
        case '\'': slb = SLB_APOSTROPHE; shift = false; break;
        case '"':  slb = SLB_APOSTROPHE; shift = true;  break;
        case ',':  slb = SLB_COMMA;      shift = false; break;
        case '<':  slb = SLB_COMMA;      shift = true;  break;
        case '.':  slb = SLB_PERIOD;     shift = false; break;
        case '>':  slb = SLB_PERIOD;     shift = true;  break;
        case '/':  slb = SLB_SLASH;      shift = false; break;
        case '?':  slb = SLB_SLASH;      shift = true;  break;
        case '-':  slb = SLB_MINUS;      shift = false; break;
        case '_':  slb = SLB_MINUS;      shift = true;  break;
        case '=':  slb = SLB_EQUALS;     shift = false; break;
        case '+':  slb = SLB_EQUALS;     shift = true;  break;
        case '`':  slb = SLB_GRAVE;      shift = false; break;
        case '~':  slb = SLB_GRAVE;      shift = true;  break;
        case '\\': slb = SLB_BACKSLASH;  shift = false; break;
        case '{':  slb = SLB_BACKSLASH;  shift = true;  break;
        case '|':  slb = SLB_BAR;        shift = false; break;
        case '}':  slb = SLB_BAR;        shift = true;  break;
        default:
            return false;
        }
    }

    if (out_slb != NULL) {
        *out_slb = slb;
    }
    if (out_need_shift != NULL) {
        *out_need_shift = shift;
    }
    return true;
}
