/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_repl.h — Pure-C11 s7 Listener (REPL) Floating Window State & API
 *
 * Features: caret editing, command history (Up/Down), Tab completion via
 * (emu/complete prefix), live paren-balance pill, auto-scrolling transcript,
 * Copy button, and clickable discoverability chips. Zero per-frame s7 calls.
 */

#ifndef IVORY_UI_REPL_H
#define IVORY_UI_REPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_REPL_WINDOW_TITLE "s7 Listener"
#define UI_REPL_INPUT_CAP    1024U
#define UI_REPL_TRANS_CAP    32768U
#define UI_REPL_HIST_CAP     16U

typedef struct mu_Context mu_Context;

typedef struct UiReplHost {
    void *ctx;
    bool  large_font;
    bool (*eval_expr)(void *ctx, const char *expr,
                      char *out_buf, size_t out_cap,
                      char *err_buf, size_t err_cap);
    bool (*complete_prefix)(void *ctx, const char *prefix,
                            char *out_list, size_t out_cap);
    void (*copy_clipboard)(void *ctx, const char *text);
} UiReplHost;

typedef struct UiReplState {
    bool   open;
    bool   reopen;
    bool   scroll_to_bottom;
    char   input[UI_REPL_INPUT_CAP];
    size_t caret;
    char   transcript[UI_REPL_TRANS_CAP];
    size_t trans_len;
    char   history[UI_REPL_HIST_CAP][UI_REPL_INPUT_CAP];
    size_t hist_count;
    int    hist_cursor; /* -1 = editing new line; 0..hist_count-1 = history index from newest */
    char   last_completions[512];
    uint32_t input_id;
} UiReplState;

void ui_repl_init(UiReplState *st);
void ui_repl_append(UiReplState *st, const char *text);
void ui_repl_clear(UiReplState *st);
void ui_repl_set_input(UiReplState *st, const char *expr);
int  ui_repl_paren_balance(const char *s);
bool ui_repl_submit(UiReplState *st, const UiReplHost *host);
bool ui_repl_tab_complete(UiReplState *st, const UiReplHost *host);
void ui_repl_history_step(UiReplState *st, int dir /* -1=older(Up), +1=newer(Down) */);
void ui_repl_caret_move(UiReplState *st, int delta);
void ui_repl_caret_home(UiReplState *st);
void ui_repl_caret_end(UiReplState *st);
void ui_repl_insert_text(UiReplState *st, const char *utf8);
void ui_repl_backspace(UiReplState *st);
void ui_repl_delete(UiReplState *st);
bool ui_repl_draw(UiReplState *st, mu_Context *ctx, const UiReplHost *host);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_REPL_H */
