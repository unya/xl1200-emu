/*
 * SPDX-License-Identifier: MIT
 *
 * ui_kbd_sheet.c — Interactive Graphical Symbolics 88-Key Keyboard Cheat Sheet,
 *                  Soft-Key Pad (with s7 extensibility) & Paced Clipboard Typer
 *
 * From-scratch C11 host-shell implementation rendered inside microui.
 */

#include "ivory_ui_kbd.h"

#include "microui.h"

#include <stdio.h>
#include <string.h>

/* ========================================================================== *
 * 1. Authentic 6-Row Symbolics XL1200 88-Key Layout Geometry                 *
 * ========================================================================== */

#define KBD_ROW_COUNT      6U
#define KBD_ROW_MAX_CELLS  18U
#define KBD_ROW_TOTAL_UNIT 72 /* 18.0u in quarter-units */

typedef enum KeyVisualKind {
    KEY_VIS_TYPING = 0,
    KEY_VIS_FUNC   = 1,
    KEY_VIS_MOD    = 2
} KeyVisualKind;

typedef struct KbdCell {
    int8_t      slb;        /* SLB code 000..0127, or -1 for horizontal spacer */
    uint8_t     width_q;    /* Width in quarter-units (row sums to 72) */
    uint8_t     vis_kind;   /* KeyVisualKind */
    const char *legend;     /* Concise top legend on keycap */
} KbdCell;

typedef struct KbdRow {
    uint8_t count;
    KbdCell cells[KBD_ROW_MAX_CELLS];
} KbdRow;

/*
 * Every Symbolics SLB keycode 000..0127 (all 88 keys) appears exactly once
 * across the 6 authentic rows.
 */
static const KbdRow k_symbolics_rows[KBD_ROW_COUNT] = {
    /* Row 0: Top Function Row (8 keys + 2 spacers = 72q) */
    {
        10U,
        {
            { SLB_ESCAPE,      6U, KEY_VIS_FUNC, "ESC"      },
            { SLB_REFRESH,     8U, KEY_VIS_FUNC, "REFRESH"  },
            { -1,              5U, KEY_VIS_FUNC, NULL       },
            { SLB_SQUARE,      7U, KEY_VIS_FUNC, "SQUARE"   },
            { SLB_CIRCLE,      7U, KEY_VIS_FUNC, "CIRCLE"   },
            { SLB_TRIANGLE,    8U, KEY_VIS_FUNC, "TRIANGLE" },
            { -1,              5U, KEY_VIS_FUNC, NULL       },
            { SLB_CLEAR_INPUT, 9U, KEY_VIS_FUNC, "CLEAR"    },
            { SLB_SUSPEND,     9U, KEY_VIS_FUNC, "SUSPEND"  },
            { SLB_RESUME,      8U, KEY_VIS_FUNC, "RESUME"   }
        }
    },
    /* Row 1: Number Row (16 keys = 72q) */
    {
        16U,
        {
            { SLB_COLON,     5U, KEY_VIS_TYPING, ":"    },
            { SLB_1,         4U, KEY_VIS_TYPING, "1 !"  },
            { SLB_2,         4U, KEY_VIS_TYPING, "2 @"  },
            { SLB_3,         4U, KEY_VIS_TYPING, "3 #"  },
            { SLB_4,         4U, KEY_VIS_TYPING, "4 $"  },
            { SLB_5,         4U, KEY_VIS_TYPING, "5 %"  },
            { SLB_6,         4U, KEY_VIS_TYPING, "6 ^"  },
            { SLB_7,         4U, KEY_VIS_TYPING, "7 &"  },
            { SLB_8,         4U, KEY_VIS_TYPING, "8 *"  },
            { SLB_9,         4U, KEY_VIS_TYPING, "9 ("  },
            { SLB_0,         4U, KEY_VIS_TYPING, "0 )"  },
            { SLB_MINUS,     5U, KEY_VIS_TYPING, "- _"  },
            { SLB_EQUALS,    5U, KEY_VIS_TYPING, "= +"  },
            { SLB_GRAVE,     5U, KEY_VIS_TYPING, "` ~"  },
            { SLB_BACKSLASH, 6U, KEY_VIS_TYPING, "\\ {" },
            { SLB_BAR,       6U, KEY_VIS_TYPING, "| }"  }
        }
    },
    /* Row 2: QWERTY Row (16 keys = 72q) */
    {
        16U,
        {
            { SLB_FUNCTION,  5U, KEY_VIS_FUNC,   "FUNC" },
            { SLB_TAB,       6U, KEY_VIS_FUNC,   "TAB"  },
            { SLB_Q,         4U, KEY_VIS_TYPING, "Q"    },
            { SLB_W,         4U, KEY_VIS_TYPING, "W"    },
            { SLB_E,         4U, KEY_VIS_TYPING, "E"    },
            { SLB_R,         4U, KEY_VIS_TYPING, "R"    },
            { SLB_T,         4U, KEY_VIS_TYPING, "T"    },
            { SLB_Y,         4U, KEY_VIS_TYPING, "Y"    },
            { SLB_U,         4U, KEY_VIS_TYPING, "U"    },
            { SLB_I,         4U, KEY_VIS_TYPING, "I"    },
            { SLB_O,         4U, KEY_VIS_TYPING, "O"    },
            { SLB_P,         4U, KEY_VIS_TYPING, "P"    },
            { SLB_LPAREN,    5U, KEY_VIS_TYPING, "( ["  },
            { SLB_RPAREN,    5U, KEY_VIS_TYPING, ") ]"  },
            { SLB_BACKSPACE, 5U, KEY_VIS_FUNC,   "BS"   },
            { SLB_PAGE,      6U, KEY_VIS_FUNC,   "PAGE" }
        }
    },
    /* Row 3: ASDF Home Row (16 keys = 72q) */
    {
        16U,
        {
            { SLB_NETWORK,    5U, KEY_VIS_FUNC,   "NET"    },
            { SLB_RUBOUT,     6U, KEY_VIS_FUNC,   "RUBOUT" },
            { SLB_A,          4U, KEY_VIS_TYPING, "A"      },
            { SLB_S,          4U, KEY_VIS_TYPING, "S"      },
            { SLB_D,          4U, KEY_VIS_TYPING, "D"      },
            { SLB_F,          4U, KEY_VIS_TYPING, "F"      },
            { SLB_G,          4U, KEY_VIS_TYPING, "G"      },
            { SLB_H,          4U, KEY_VIS_TYPING, "H"      },
            { SLB_J,          4U, KEY_VIS_TYPING, "J"      },
            { SLB_K,          4U, KEY_VIS_TYPING, "K"      },
            { SLB_L,          4U, KEY_VIS_TYPING, "L"      },
            { SLB_SEMICOLON,  4U, KEY_VIS_TYPING, "; :"    },
            { SLB_APOSTROPHE, 4U, KEY_VIS_TYPING, "' \""   },
            { SLB_RETURN,     7U, KEY_VIS_FUNC,   "RETURN" },
            { SLB_LINE,       5U, KEY_VIS_FUNC,   "LINE"   },
            { SLB_COMPLETE,   5U, KEY_VIS_FUNC,   "COMPL"  }
        }
    },
    /* Row 4: ZXCV Row (16 keys = 72q) */
    {
        16U,
        {
            { SLB_SELECT,      5U, KEY_VIS_FUNC,   "SEL"   },
            { SLB_LEFT_SHIFT,  7U, KEY_VIS_MOD,    "SHIFT" },
            { SLB_Z,           4U, KEY_VIS_TYPING, "Z"     },
            { SLB_X,           4U, KEY_VIS_TYPING, "X"     },
            { SLB_C,           4U, KEY_VIS_TYPING, "C"     },
            { SLB_V,           4U, KEY_VIS_TYPING, "V"     },
            { SLB_B,           4U, KEY_VIS_TYPING, "B"     },
            { SLB_N,           4U, KEY_VIS_TYPING, "N"     },
            { SLB_M,           4U, KEY_VIS_TYPING, "M"     },
            { SLB_COMMA,       4U, KEY_VIS_TYPING, ", <"   },
            { SLB_PERIOD,      4U, KEY_VIS_TYPING, ". >"   },
            { SLB_SLASH,       4U, KEY_VIS_TYPING, "/ ?"   },
            { SLB_RIGHT_SHIFT, 6U, KEY_VIS_MOD,    "SHIFT" },
            { SLB_REPEAT,      4U, KEY_VIS_FUNC,   "RPT"   },
            { SLB_ABORT,       5U, KEY_VIS_FUNC,   "ABORT" },
            { SLB_HELP,        5U, KEY_VIS_FUNC,   "HELP"  }
        }
    },
    /* Row 5: Bottom Bucky / Modifier Row (16 keys = 72q) */
    {
        16U,
        {
            { SLB_LOCAL,         4U, KEY_VIS_FUNC,   "LOC"   },
            { SLB_CAPS_LOCK,     4U, KEY_VIS_FUNC,   "CAPS"  },
            { SLB_LEFT_HYPER,    4U, KEY_VIS_MOD,    "HYP"   },
            { SLB_LEFT_SUPER,    4U, KEY_VIS_MOD,    "SUP"   },
            { SLB_LEFT_META,     4U, KEY_VIS_MOD,    "META"  },
            { SLB_LEFT_CONTROL,  4U, KEY_VIS_MOD,    "CTRL"  },
            { SLB_LEFT_SYMBOL,   4U, KEY_VIS_MOD,    "SYM"   },
            { SLB_SPACE,        12U, KEY_VIS_TYPING, "SPACE" },
            { SLB_RIGHT_SYMBOL,  4U, KEY_VIS_MOD,    "SYM"   },
            { SLB_RIGHT_CONTROL, 4U, KEY_VIS_MOD,    "CTRL"  },
            { SLB_RIGHT_META,    4U, KEY_VIS_MOD,    "META"  },
            { SLB_RIGHT_SUPER,   4U, KEY_VIS_MOD,    "SUP"   },
            { SLB_RIGHT_HYPER,   4U, KEY_VIS_MOD,    "HYP"   },
            { SLB_END,           4U, KEY_VIS_FUNC,   "END"   },
            { SLB_SCROLL,        4U, KEY_VIS_FUNC,   "SCRL"  },
            { SLB_MODE_LOCK,     4U, KEY_VIS_FUNC,   "MODE"  }
        }
    }
};

/* Built-in Quick Chord Bar entries */
static const UiSoftKeyDef k_quick_chords[] = {
    {
        "c-m-sh-CLEAR",
        { SLB_LEFT_CONTROL, SLB_LEFT_META, SLB_LEFT_SHIFT, SLB_CLEAR_INPUT },
        4U,
        false
    },
    {
        "c-Abort",
        { SLB_LEFT_CONTROL, SLB_ABORT },
        2U,
        false
    },
    {
        "m-Suspend",
        { SLB_LEFT_META, SLB_SUSPEND },
        2U,
        false
    },
    {
        "Select L",
        { SLB_SELECT, SLB_L },
        2U,
        true
    },
    {
        "Select E",
        { SLB_SELECT, SLB_E },
        2U,
        true
    },
    {
        "Select D",
        { SLB_SELECT, SLB_D },
        2U,
        true
    },
    {
        "Refresh",
        { SLB_REFRESH },
        1U,
        false
    },
    {
        "Help",
        { SLB_HELP },
        1U,
        false
    }
};

static inline void kbd_emit_down(IvoryKeymapEmitFn emit, void *ctx, uint8_t slb) {
    if (emit != NULL && slb < (uint8_t)SLB_KEY_COUNT) {
        emit(ctx, ivory_keymap_slb_down_packet(slb));
    }
}

static inline void kbd_emit_up(IvoryKeymapEmitFn emit, void *ctx, uint8_t slb) {
    if (emit != NULL && slb < (uint8_t)SLB_KEY_COUNT) {
        emit(ctx, ivory_keymap_slb_up_packet(slb));
    }
}

/* ========================================================================== *
 * 2. Soft-Key Pad State & Sticky Modifiers                                   *
 * ========================================================================== */

void ui_kbd_sheet_init(UiKbdSheetState *state) {
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
}

bool ui_kbd_sheet_is_modifier(uint8_t slb_code) {
    switch (slb_code) {
    case SLB_LEFT_HYPER:
    case SLB_RIGHT_HYPER:
    case SLB_LEFT_SUPER:
    case SLB_RIGHT_SUPER:
    case SLB_LEFT_META:
    case SLB_RIGHT_META:
    case SLB_LEFT_CONTROL:
    case SLB_RIGHT_CONTROL:
    case SLB_LEFT_SHIFT:
    case SLB_RIGHT_SHIFT:
    case SLB_LEFT_SYMBOL:
    case SLB_RIGHT_SYMBOL:
        return true;
    default:
        return false;
    }
}

void ui_kbd_sheet_release_all(UiKbdSheetState *state,
                              IvoryKeymapEmitFn emit, void *emit_ctx) {
    if (state == NULL) {
        return;
    }
    for (uint8_t i = 0U; i < (uint8_t)SLB_KEY_COUNT; ++i) {
        if (state->sticky_down[i]) {
            kbd_emit_up(emit, emit_ctx, i);
            state->sticky_down[i] = false;
        }
    }
    state->sticky_count = 0U;
}

void ui_kbd_sheet_press_key(UiKbdSheetState *state, uint8_t slb_code,
                            IvoryKeymapEmitFn emit, void *emit_ctx) {
    if (state == NULL || slb_code >= (uint8_t)SLB_KEY_COUNT) {
        return;
    }

    if (ui_kbd_sheet_is_modifier(slb_code)) {
        if (state->sticky_down[slb_code]) {
            state->sticky_down[slb_code] = false;
            if (state->sticky_count > 0U) {
                state->sticky_count--;
            }
            kbd_emit_up(emit, emit_ctx, slb_code);
        } else {
            state->sticky_down[slb_code] = true;
            state->sticky_count++;
            kbd_emit_down(emit, emit_ctx, slb_code);
        }
        return;
    }

    /* Non-modifier key: emit down + up, then auto-release any sticky modifiers. */
    kbd_emit_down(emit, emit_ctx, slb_code);
    kbd_emit_up(emit, emit_ctx, slb_code);
    if (state->sticky_count > 0U) {
        ui_kbd_sheet_release_all(state, emit, emit_ctx);
    }
}

void ui_kbd_sheet_emit_soft_key(UiKbdSheetState *state, const UiSoftKeyDef *key,
                                IvoryKeymapEmitFn emit, void *emit_ctx) {
    if (key == NULL || key->count == 0U) {
        return;
    }
    uint8_t n = key->count;
    if (n > (uint8_t)UI_SOFT_KEY_MAX_SLB) {
        n = (uint8_t)UI_SOFT_KEY_MAX_SLB;
    }

    if (key->is_sequence) {
        for (uint8_t i = 0U; i < n; ++i) {
            kbd_emit_down(emit, emit_ctx, key->slb_codes[i]);
            kbd_emit_up(emit, emit_ctx, key->slb_codes[i]);
        }
    } else {
        for (uint8_t i = 0U; i < n; ++i) {
            kbd_emit_down(emit, emit_ctx, key->slb_codes[i]);
        }
        for (int i = (int)n - 1; i >= 0; --i) {
            kbd_emit_up(emit, emit_ctx, key->slb_codes[i]);
        }
    }

    if (state != NULL && state->sticky_count > 0U) {
        ui_kbd_sheet_release_all(state, emit, emit_ctx);
    }
}

/* ========================================================================== *
 * 3. microui Rendering                                                       *
 * ========================================================================== */

static void draw_centered_text(mu_Context *ctx, const char *str,
                               mu_Rect r, int y, mu_Color color) {
    if (str == NULL || str[0] == '\0') {
        return;
    }
    int len = (int)strlen(str);
    int tw = ctx->text_width(ctx->style->font, str, len);
    int tx = r.x + (r.w - tw) / 2;
    if (tx < r.x + 2) {
        tx = r.x + 2;
    }
    mu_draw_text(ctx, ctx->style->font, str, len, mu_vec2(tx, y), color);
}

void ui_kbd_sheet_draw_contents(struct mu_Context *ctx, UiKbdSheetState *state,
                                const UiKbdSheetDrawParams *params) {
    if (ctx == NULL || state == NULL || params == NULL) {
        return;
    }

    /* Gather physically held SLB keys from host_keymap (if supplied) */
    bool phys_down[SLB_KEY_COUNT];
    memset(phys_down, 0, sizeof(phys_down));
    if (params->host_keymap != NULL) {
        for (uint32_t i = 0U; i < 512U; ++i) {
            int8_t slb = params->host_keymap->pressed_slb[i];
            if (slb >= 0 && slb < (int8_t)SLB_KEY_COUNT) {
                phys_down[(uint8_t)slb] = true;
            }
        }
    }

    /* Header status strip */
    const IvoryKeymapInfo *kinfo = ivory_keymap_info(params->profile);
    char hdr[160];
    if (kinfo != NULL) {
        (void)snprintf(hdr, sizeof(hdr), "Profile: [%s] %s",
                       kinfo->badge_tag, kinfo->display_name);
    } else {
        (void)snprintf(hdr, sizeof(hdr), "Profile: Unknown");
    }

    int hdr_widths[3] = { -280, 120, -1 };
    mu_layout_row(ctx, 3, hdr_widths, 24);
    mu_label(ctx, hdr);

    if (state->sticky_count > 0U) {
        char rel_lbl[32];
        (void)snprintf(rel_lbl, sizeof(rel_lbl), "Release Mods (%u)",
                       (unsigned)state->sticky_count);
        if (mu_button(ctx, rel_lbl)) {
            ui_kbd_sheet_release_all(state, params->emit, params->emit_ctx);
        }
    } else {
        mu_label(ctx, "Click mod to latch");
    }

    if (params->clipboard_typing_active) {
        char stop_lbl[48];
        (void)snprintf(stop_lbl, sizeof(stop_lbl), "Stop Typing (%zu)",
                       params->clipboard_typing_remaining);
        if (mu_button(ctx, stop_lbl)) {
            if (params->out_request_stop_clipboard != NULL) {
                *params->out_request_stop_clipboard = true;
            }
        }
    } else {
        if (mu_button(ctx, "Type Clipboard")) {
            if (params->out_request_type_clipboard != NULL) {
                *params->out_request_type_clipboard = true;
            }
        }
    }

    /* Graphical 88-key Symbolics keyboard area */
    mu_Container *cnt = mu_get_current_container(ctx);
    int avail_w = (cnt != NULL && cnt->body.w > 24) ? (cnt->body.w - 12) : 820;
    if (avail_w < 720) {
        avail_w = 720;
    }

    int line_h = ctx->text_height(ctx->style->font);
    int key_h = line_h * 2 + 10;
    if (key_h < 36) {
        key_h = 36;
    }
    const int pad_x = 6;
    const int pad_y = 6;
    const int row_gap = 4;
    const int key_gap = 3;
    int kbd_h = pad_y * 2 + (int)KBD_ROW_COUNT * key_h + ((int)KBD_ROW_COUNT - 1) * row_gap;

    int kbd_widths[1] = { avail_w };
    mu_layout_row(ctx, 1, kbd_widths, kbd_h);
    mu_Rect area = mu_layout_next(ctx);

    /* Keyboard bezel */
    mu_draw_rect(ctx, area, mu_color(24, 26, 31, 255));
    mu_draw_box(ctx, area, mu_color(68, 74, 86, 255));

    int inner_w = area.w - pad_x * 2;
    for (uint32_t r = 0U; r < KBD_ROW_COUNT; ++r) {
        const KbdRow *row = &k_symbolics_rows[r];
        int ry = area.y + pad_y + (int)r * (key_h + row_gap);
        int acc_q = 0;

        for (uint8_t c = 0U; c < row->count; ++c) {
            const KbdCell *cell = &row->cells[c];
            int x0 = area.x + pad_x + (acc_q * inner_w) / KBD_ROW_TOTAL_UNIT;
            acc_q += (int)cell->width_q;
            int x1 = area.x + pad_x + (acc_q * inner_w) / KBD_ROW_TOTAL_UNIT;

            if (cell->slb < 0) {
                continue;
            }

            uint8_t slb = (uint8_t)cell->slb;
            int kw = (x1 - x0) - key_gap;
            if (kw < 8) {
                kw = 8;
            }
            mu_Rect kr = mu_rect(x0, ry, kw, key_h);

            uint32_t cell_id = 0x534C4200U | (uint32_t)slb;
            mu_Id id = mu_get_id(ctx, &cell_id, (int)sizeof(cell_id));
            mu_update_control(ctx, id, kr, 0);

            bool clicked = (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id);
            bool hovered = (ctx->hover == id);
            bool latched = state->sticky_down[slb];
            bool held    = phys_down[slb];

            mu_Color bg;
            mu_Color border;
            mu_Color top_col;
            mu_Color sub_col;

            if (latched) {
                bg      = mu_color(170, 118, 32, 255);
                border  = mu_color(245, 200, 90, 255);
                top_col = mu_color(255, 255, 255, 255);
                sub_col = mu_color(255, 236, 180, 255);
            } else if (held) {
                bg      = mu_color(52, 116, 178, 255);
                border  = mu_color(130, 195, 255, 255);
                top_col = mu_color(255, 255, 255, 255);
                sub_col = mu_color(210, 232, 255, 255);
            } else if (hovered) {
                bg      = mu_color(74, 82, 96, 255);
                border  = mu_color(132, 144, 166, 255);
                top_col = mu_color(246, 248, 252, 255);
                sub_col = mu_color(178, 198, 220, 255);
            } else if (cell->vis_kind == KEY_VIS_MOD) {
                bg      = mu_color(44, 50, 62, 255);
                border  = mu_color(78, 86, 102, 255);
                top_col = mu_color(230, 234, 242, 255);
                sub_col = mu_color(142, 166, 192, 255);
            } else if (cell->vis_kind == KEY_VIS_FUNC) {
                bg      = mu_color(42, 46, 54, 255);
                border  = mu_color(74, 80, 92, 255);
                top_col = mu_color(224, 228, 236, 255);
                sub_col = mu_color(138, 158, 180, 255);
            } else {
                bg      = mu_color(54, 57, 64, 255);
                border  = mu_color(84, 88, 98, 255);
                top_col = mu_color(238, 240, 244, 255);
                sub_col = mu_color(148, 164, 182, 255);
            }

            mu_draw_rect(ctx, kr, bg);
            mu_draw_box(ctx, kr, border);

            mu_push_clip_rect(ctx, kr);
            const char *top_lbl = cell->legend ? cell->legend : ivory_keymap_slb_name(slb);
            int top_y = kr.y + 3;
            int sub_y = kr.y + line_h + 4;
            draw_centered_text(ctx, top_lbl, kr, top_y, top_col);

            char host_lbl[24];
            if (ivory_keymap_find_host_key(params->profile, slb,
                                           host_lbl, sizeof(host_lbl))) {
                draw_centered_text(ctx, host_lbl, kr, sub_y, sub_col);
            } else {
                draw_centered_text(ctx, "-", kr, sub_y, mu_color(96, 100, 110, 255));
            }
            mu_pop_clip_rect(ctx);

            if (clicked) {
                ui_kbd_sheet_press_key(state, slb, params->emit, params->emit_ctx);
            }
        }
    }

    /* Quick Chord Bar */
    mu_layout_row(ctx, 1, (int[]){ -1 }, 18);
    mu_label(ctx, "Quick Chords:");

    const int chord_widths[8] = { 126, 84, 96, 86, 86, 86, 80, -1 };
    mu_layout_row(ctx, 8, chord_widths, 24);
    for (size_t i = 0U; i < sizeof(k_quick_chords) / sizeof(k_quick_chords[0]); ++i) {
        mu_push_id(ctx, &i, (int)sizeof(i));
        if (mu_button(ctx, k_quick_chords[i].label)) {
            ui_kbd_sheet_emit_soft_key(state, &k_quick_chords[i],
                                       params->emit, params->emit_ctx);
        }
        mu_pop_id(ctx);
    }

    /* Custom s7 Soft-Keys row (if any registered via (define-soft-key ...)) */
    if (params->custom_keys != NULL && params->custom_key_count > 0U) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, 18);
        mu_label(ctx, "Custom Soft-Keys (s7):");

        size_t idx = 0U;
        while (idx < params->custom_key_count) {
            size_t chunk = params->custom_key_count - idx;
            if (chunk > 6U) {
                chunk = 6U;
            }
            int widths[6];
            int btn_w = (avail_w - (int)(chunk - 1U) * 4) / (int)chunk;
            if (btn_w < 80) {
                btn_w = 80;
            }
            for (size_t j = 0U; j < chunk; ++j) {
                widths[j] = (j + 1U == chunk) ? -1 : btn_w;
            }
            mu_layout_row(ctx, (int)chunk, widths, 24);
            for (size_t j = 0U; j < chunk; ++j) {
                const UiSoftKeyDef *sk = &params->custom_keys[idx + j];
                uint32_t sk_id = 0x534B0000U | (uint32_t)(idx + j);
                mu_push_id(ctx, &sk_id, (int)sizeof(sk_id));
                const char *lbl = (sk->label[0] != '\0') ? sk->label : "(soft-key)";
                if (mu_button(ctx, lbl)) {
                    ui_kbd_sheet_emit_soft_key(state, sk,
                                               params->emit, params->emit_ctx);
                }
                mu_pop_id(ctx);
            }
            idx += chunk;
        }
    }
}

bool ui_kbd_sheet_draw_window(struct mu_Context *ctx, UiKbdSheetState *state,
                              const char *title, int x, int y, int w, int h,
                              const UiKbdSheetDrawParams *params) {
    if (ctx == NULL || state == NULL || params == NULL || title == NULL) {
        return false;
    }
    if (mu_begin_window_ex(ctx, title, mu_rect(x, y, w, h), 0)) {
        ui_kbd_sheet_draw_contents(ctx, state, params);
        mu_end_window(ctx);
        return true;
    }
    return false;
}

/* ========================================================================== *
 * 4. Paced "Type Clipboard into Guest" SLB Injector                          *
 * ========================================================================== */

void ui_clipboard_typer_init(UiClipboardTyper *typer) {
    if (typer == NULL) {
        return;
    }
    memset(typer, 0, sizeof(*typer));
}

size_t ui_clipboard_typer_start(UiClipboardTyper *typer, const char *text,
                                size_t len, uint32_t delay_ms) {
    if (typer == NULL) {
        return 0U;
    }

    bool shift_held = typer->live_shift_down;
    typer->head = 0U;
    typer->count = 0U;
    typer->next_emit_ns = 0U;
    typer->active = false;

    if (text == NULL || len == 0U) {
        return 0U;
    }

    if (delay_ms == 0U) {
        delay_ms = UI_CLIPBOARD_DEFAULT_DELAY_MS;
    }
    if (delay_ms > 5000U) {
        delay_ms = 5000U;
    }

    for (size_t i = 0U; i < len; ++i) {
        char ch = text[i];

        /* Normalize CRLF -> LF so we only emit one SLB_RETURN per line */
        if (ch == '\r' && (i + 1U) < len && text[i + 1U] == '\n') {
            continue;
        }

        uint8_t slb = 0U;
        bool need_shift = false;
        if (!ivory_keymap_ascii_to_slb(ch, &slb, &need_shift)) {
            continue;
        }

        /* Need up to 3 slots now (optional shift + key down + key up) + 1 final shift-up reserve */
        if (typer->count + 4U > UI_CLIPBOARD_MAX_EVENTS) {
            break;
        }

        if (need_shift && !shift_held) {
            typer->events[typer->count].slb_packet = ivory_keymap_slb_down_packet(SLB_LEFT_SHIFT);
            typer->events[typer->count].delay_after_ms = (uint16_t)delay_ms;
            typer->count++;
            shift_held = true;
        } else if (!need_shift && shift_held) {
            typer->events[typer->count].slb_packet = ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT);
            typer->events[typer->count].delay_after_ms = (uint16_t)delay_ms;
            typer->count++;
            shift_held = false;
        }

        typer->events[typer->count].slb_packet = ivory_keymap_slb_down_packet(slb);
        typer->events[typer->count].delay_after_ms = (uint16_t)delay_ms;
        typer->count++;

        uint32_t up_delay = delay_ms + (slb == (uint8_t)SLB_RETURN
                                            ? UI_CLIPBOARD_RETURN_EXTRA_MS
                                            : 0U);
        typer->events[typer->count].slb_packet = ivory_keymap_slb_up_packet(slb);
        typer->events[typer->count].delay_after_ms = (uint16_t)up_delay;
        typer->count++;
    }

    if (shift_held && typer->count < UI_CLIPBOARD_MAX_EVENTS) {
        typer->events[typer->count].slb_packet = ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT);
        typer->events[typer->count].delay_after_ms = (uint16_t)delay_ms;
        typer->count++;
    }

    typer->active = (typer->count > 0U);
    return typer->count;
}

bool ui_clipboard_typer_tick(UiClipboardTyper *typer, uint64_t now_ns,
                             IvoryKeymapEmitFn emit_fn, void *emit_ctx) {
    if (typer == NULL || !typer->active || typer->head >= typer->count) {
        if (typer != NULL) {
            typer->active = false;
        }
        return false;
    }

    if (typer->next_emit_ns != 0U && now_ns < typer->next_emit_ns) {
        return false;
    }

    UiClipboardEvent ev = typer->events[typer->head++];
    if (ev.slb_packet == ivory_keymap_slb_down_packet(SLB_LEFT_SHIFT)) {
        typer->live_shift_down = true;
    } else if (ev.slb_packet == ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT)) {
        typer->live_shift_down = false;
    }

    if (emit_fn != NULL) {
        emit_fn(emit_ctx, ev.slb_packet);
    }

    if (typer->head >= typer->count) {
        typer->active = false;
        typer->next_emit_ns = 0U;
    } else {
        typer->next_emit_ns = now_ns + (uint64_t)ev.delay_after_ms * UINT64_C(1000000);
    }
    return true;
}

void ui_clipboard_typer_stop(UiClipboardTyper *typer,
                             IvoryKeymapEmitFn emit_fn, void *emit_ctx) {
    if (typer == NULL) {
        return;
    }
    if (typer->live_shift_down) {
        if (emit_fn != NULL) {
            emit_fn(emit_ctx, ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT));
        }
        typer->live_shift_down = false;
    }
    typer->head = 0U;
    typer->count = 0U;
    typer->next_emit_ns = 0U;
    typer->active = false;
}

bool ui_clipboard_typer_active(const UiClipboardTyper *typer) {
    return (typer != NULL) && typer->active && (typer->head < typer->count);
}

size_t ui_clipboard_typer_remaining(const UiClipboardTyper *typer) {
    if (typer == NULL || !typer->active || typer->head >= typer->count) {
        return 0U;
    }
    return typer->count - typer->head;
}
