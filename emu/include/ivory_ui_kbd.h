/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_kbd.h — Interactive Graphical Symbolics 88-Key Keyboard Cheat Sheet,
 *                  Soft-Key Pad (with s7 extensibility) & Paced Clipboard Typer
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
    bool                    clipboard_typing_active;
    size_t                  clipboard_typing_remaining;
    bool                   *out_request_type_clipboard; /* Optional: set true on "Type Clipboard" click */
    bool                   *out_request_stop_clipboard; /* Optional: set true on "Stop Typing" click */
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

/* ========================================================================== *
 * 3. Paced "Type Clipboard into Guest" SLB Injector                          *
 * ========================================================================== */

#define UI_CLIPBOARD_MAX_EVENTS       8192U
#define UI_CLIPBOARD_DEFAULT_DELAY_MS 20U
#define UI_CLIPBOARD_RETURN_EXTRA_MS  30U

typedef struct UiClipboardEvent {
    uint16_t slb_packet;
    uint16_t delay_after_ms;
} UiClipboardEvent;

typedef struct UiClipboardTyper {
    UiClipboardEvent events[UI_CLIPBOARD_MAX_EVENTS];
    size_t           head;
    size_t           count;
    uint64_t         next_emit_ns;
    bool             active;
    bool             live_shift_down;
} UiClipboardTyper;

void   ui_clipboard_typer_init(UiClipboardTyper *typer);
size_t ui_clipboard_typer_start(UiClipboardTyper *typer, const char *text,
                                size_t len, uint32_t delay_ms);
bool   ui_clipboard_typer_tick(UiClipboardTyper *typer, uint64_t now_ns,
                               IvoryKeymapEmitFn emit_fn, void *emit_ctx);
void   ui_clipboard_typer_stop(UiClipboardTyper *typer,
                               IvoryKeymapEmitFn emit_fn, void *emit_ctx);
bool   ui_clipboard_typer_active(const UiClipboardTyper *typer);
size_t ui_clipboard_typer_remaining(const UiClipboardTyper *typer);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_KBD_H */
