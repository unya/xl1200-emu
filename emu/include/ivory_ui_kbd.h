/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_kbd.h — Interactive Graphical Symbolics 88-Key Keyboard Cheat Sheet
 *                  and Soft-Key Pad (with s7 extensibility)
 *
 * Host-shell module linked into ivory-xl1200 and test_ui_workbench only.
 * Zero libivory_core ABI impact and zero sdl_console.o dependency.
 */

#ifndef IVORY_UI_KBD_H
#define IVORY_UI_KBD_H

#include "ivory_keymap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct mu_Context;

/* ========================================================================== *
 * 1. Custom s7 / Quick-Chord Soft-Key Descriptor                             *
 * ========================================================================== */

#define UI_SOFT_KEY_MAX_SLB   8U
#define UI_SOFT_KEY_LABEL_CAP 48U

typedef struct UiSoftKeyDef {
    char    label[UI_SOFT_KEY_LABEL_CAP];
    uint8_t slb_codes[UI_SOFT_KEY_MAX_SLB]; /* Modifiers first, then key(s) */
    uint8_t count;                          /* 1..UI_SOFT_KEY_MAX_SLB */
    bool    is_sequence;                    /* false = simultaneous chord; true = sequential taps */
} UiSoftKeyDef;

/* ========================================================================== *
 * 2. Graphical 88-Key Symbolics Keyboard & Soft-Key Pad                      *
 * ========================================================================== */

typedef struct UiKbdSheetState {
    bool    sticky_down[SLB_KEY_COUNT];
    uint8_t sticky_count;
} UiKbdSheetState;

typedef struct UiKbdSheetDrawParams {
    IvoryKeymapId           profile;
    const IvoryKeymapState *host_keymap;               /* Optional: highlights physically held keys */
    IvoryKeymapEmitFn       emit;
    void                   *emit_ctx;
    const UiSoftKeyDef     *custom_keys;               /* Optional: s7 (define-soft-key ...) entries */
    size_t                  custom_key_count;
} UiKbdSheetDrawParams;

void ui_kbd_sheet_init(UiKbdSheetState *state);
bool ui_kbd_sheet_is_modifier(uint8_t slb_code);
void ui_kbd_sheet_press_key(UiKbdSheetState *state, uint8_t slb_code,
                            IvoryKeymapEmitFn emit, void *emit_ctx);
void ui_kbd_sheet_emit_soft_key(UiKbdSheetState *state, const UiSoftKeyDef *key,
                                IvoryKeymapEmitFn emit, void *emit_ctx);
void ui_kbd_sheet_release_all(UiKbdSheetState *state,
                              IvoryKeymapEmitFn emit, void *emit_ctx);

/* Render keyboard sheet inside an already-begun microui window. */
void ui_kbd_sheet_draw_contents(struct mu_Context *ctx, UiKbdSheetState *state,
                                const UiKbdSheetDrawParams *params);

/* Convenience wrapper: begins/ends a microui window and returns true if open. */
bool ui_kbd_sheet_draw_window(struct mu_Context *ctx, UiKbdSheetState *state,
                              const char *title, int x, int y, int w, int h,
                              const UiKbdSheetDrawParams *params);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_KBD_H */
