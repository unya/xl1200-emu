/*
 * SPDX-License-Identifier: MIT
 *
 * ui_repl.c — Upgraded Pure-C11 s7 Listener (REPL) Floating Window
 */

#include "ivory_ui_repl.h"
#include "microui.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

void ui_repl_init(UiReplState *st) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->hist_cursor = -1;
    st->scroll_to_bottom = true;
    ui_repl_append(st,
                   ";;; Ivory XL1200 s7 Listener — try (emu/help) or Tab completion.\n");
}

void ui_repl_append(UiReplState *st, const char *text) {
    if (!st || !text || text[0] == '\0') {
        return;
    }
    size_t n = strlen(text);
    if (n >= UI_REPL_TRANS_CAP - 1U) {
        const char *tail = text + (n - (UI_REPL_TRANS_CAP - 1U));
        memcpy(st->transcript, tail, UI_REPL_TRANS_CAP - 1U);
        st->trans_len = UI_REPL_TRANS_CAP - 1U;
        st->transcript[st->trans_len] = '\0';
        st->scroll_to_bottom = true;
        return;
    }
    if (st->trans_len + n >= UI_REPL_TRANS_CAP) {
        size_t drop = (st->trans_len + n) - (UI_REPL_TRANS_CAP - 1U);
        if (drop > st->trans_len) {
            drop = st->trans_len;
        }
        /* Advance drop to a newline boundary when feasible */
        size_t nl = drop;
        while (nl < st->trans_len && st->transcript[nl] != '\n') {
            nl++;
        }
        if (nl < st->trans_len) {
            drop = nl + 1U;
        }
        memmove(st->transcript, st->transcript + drop, st->trans_len - drop);
        st->trans_len -= drop;
    }
    memcpy(st->transcript + st->trans_len, text, n);
    st->trans_len += n;
    st->transcript[st->trans_len] = '\0';
    st->scroll_to_bottom = true;
}

void ui_repl_clear(UiReplState *st) {
    if (!st) {
        return;
    }
    st->transcript[0] = '\0';
    st->trans_len = 0U;
    st->last_completions[0] = '\0';
    st->scroll_to_bottom = true;
}

void ui_repl_set_input(UiReplState *st, const char *expr) {
    if (!st) {
        return;
    }
    if (!expr) {
        st->input[0] = '\0';
        st->caret = 0U;
        return;
    }
    snprintf(st->input, sizeof(st->input), "%s", expr);
    st->caret = strlen(st->input);
    st->hist_cursor = -1;
}

int ui_repl_paren_balance(const char *s) {
    if (!s) {
        return 0;
    }
    int depth = 0;
    bool in_str = false;
    bool in_comment = false;
    for (const char *p = s; *p != '\0'; p++) {
        char c = *p;
        if (in_comment) {
            if (c == '\n') {
                in_comment = false;
            }
            continue;
        }
        if (in_str) {
            if (c == '\\' && p[1] != '\0') {
                p++;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == ';') {
            in_comment = true;
        } else if (c == '"') {
            in_str = true;
        } else if (c == '(') {
            depth++;
        } else if (c == ')') {
            depth--;
        }
    }
    return depth;
}

static void repl_push_history(UiReplState *st, const char *line) {
    if (!line || line[0] == '\0') {
        return;
    }
    if (st->hist_count > 0U && strcmp(st->history[0], line) == 0) {
        st->hist_cursor = -1;
        return;
    }
    size_t nmove = (st->hist_count < UI_REPL_HIST_CAP)
                       ? st->hist_count
                       : (UI_REPL_HIST_CAP - 1U);
    for (size_t i = nmove; i > 0U; i--) {
        memcpy(st->history[i], st->history[i - 1U], UI_REPL_INPUT_CAP);
    }
    snprintf(st->history[0], UI_REPL_INPUT_CAP, "%s", line);
    if (st->hist_count < UI_REPL_HIST_CAP) {
        st->hist_count++;
    }
    st->hist_cursor = -1;
}

bool ui_repl_submit(UiReplState *st, const UiReplHost *host) {
    if (!st || st->input[0] == '\0') {
        return false;
    }
    char expr[UI_REPL_INPUT_CAP];
    snprintf(expr, sizeof(expr), "%s", st->input);
    repl_push_history(st, expr);

    ui_repl_append(st, "> ");
    ui_repl_append(st, expr);
    ui_repl_append(st, "\n");

    st->input[0] = '\0';
    st->caret = 0U;
    st->last_completions[0] = '\0';

    if (!host || !host->eval_expr) {
        ui_repl_append(st, "ERR s7 runtime unavailable\n");
        return false;
    }

    char out[4096] = "";
    char err[1024] = "";
    bool ok = host->eval_expr(host->ctx, expr, out, sizeof(out), err, sizeof(err));
    if (ok) {
        if (out[0] != '\0') {
            ui_repl_append(st, out);
            if (out[strlen(out) - 1U] != '\n') {
                ui_repl_append(st, "\n");
            }
        } else {
            ui_repl_append(st, "#<unspecified>\n");
        }
    } else {
        ui_repl_append(st, "ERR ");
        ui_repl_append(st, err[0] ? err : "evaluation error");
        ui_repl_append(st, "\n");
    }
    return ok;
}

static bool is_sym_char(unsigned char c) {
    return isalnum(c) || c == '-' || c == '_' || c == '/' || c == '?' ||
           c == '!' || c == '*' || c == '+' || c == '<' || c == '>' ||
           c == '=' || c == ':';
}

bool ui_repl_tab_complete(UiReplState *st, const UiReplHost *host) {
    if (!st || !host || !host->complete_prefix) {
        return false;
    }
    size_t len = strlen(st->input);
    if (st->caret > len) {
        st->caret = len;
    }
    size_t start = st->caret;
    while (start > 0U && is_sym_char((unsigned char)st->input[start - 1U])) {
        start--;
    }
    size_t plen = st->caret - start;
    char prefix[128];
    if (plen >= sizeof(prefix)) {
        plen = sizeof(prefix) - 1U;
    }
    memcpy(prefix, st->input + start, plen);
    prefix[plen] = '\0';

    char raw_list[4096] = "";
    if (!host->complete_prefix(host->ctx, prefix, raw_list, sizeof(raw_list))) {
        return false;
    }

    /* Parse space-separated symbol list returned by (emu/complete prefix) */
    const char *tokens[32];
    size_t tok_lens[32];
    size_t ntok = 0U;
    const char *p = raw_list;
    while (*p != '\0' && ntok < 32U) {
        while (*p != '\0' && (isspace((unsigned char)*p) || *p == '(' || *p == ')' || *p == '"')) {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *ts = p;
        while (*p != '\0' && !isspace((unsigned char)*p) && *p != '(' && *p != ')' && *p != '"') {
            p++;
        }
        if (p > ts) {
            tokens[ntok] = ts;
            tok_lens[ntok] = (size_t)(p - ts);
            ntok++;
        }
    }
    if (ntok == 0U) {
        st->last_completions[0] = '\0';
        return false;
    }

    /* Longest common prefix across all hits */
    size_t lcp = tok_lens[0];
    for (size_t i = 1U; i < ntok; i++) {
        size_t j = 0U;
        while (j < lcp && j < tok_lens[i] && tokens[0][j] == tokens[i][j]) {
            j++;
        }
        lcp = j;
    }

    if (lcp > plen && start + lcp + (len - st->caret) + 1U < UI_REPL_INPUT_CAP) {
        size_t extra = lcp - plen;
        memmove(st->input + st->caret + extra, st->input + st->caret, len - st->caret + 1U);
        memcpy(st->input + start, tokens[0], lcp);
        st->caret += extra;
    }

    if (ntok > 1U) {
        size_t out = 0U;
        st->last_completions[0] = '\0';
        for (size_t i = 0U; i < ntok && out + 4U < sizeof(st->last_completions); i++) {
            int w = snprintf(st->last_completions + out, sizeof(st->last_completions) - out,
                             "%s%.*s", (i > 0U) ? "  " : "", (int)tok_lens[i], tokens[i]);
            if (w <= 0) {
                break;
            }
            out += (size_t)w;
        }
    } else {
        st->last_completions[0] = '\0';
    }
    return true;
}

void ui_repl_history_step(UiReplState *st, int dir) {
    if (!st || st->hist_count == 0U) {
        return;
    }
    if (dir < 0) {
        int next = st->hist_cursor + 1;
        if (next >= (int)st->hist_count) {
            next = (int)st->hist_count - 1;
        }
        st->hist_cursor = next;
        snprintf(st->input, sizeof(st->input), "%s", st->history[next]);
        st->caret = strlen(st->input);
    } else if (dir > 0) {
        int next = st->hist_cursor - 1;
        if (next < 0) {
            st->hist_cursor = -1;
            st->input[0] = '\0';
            st->caret = 0U;
        } else {
            st->hist_cursor = next;
            snprintf(st->input, sizeof(st->input), "%s", st->history[next]);
            st->caret = strlen(st->input);
        }
    }
}

void ui_repl_caret_move(UiReplState *st, int delta) {
    if (!st) {
        return;
    }
    size_t len = strlen(st->input);
    if (st->caret > len) {
        st->caret = len;
    }
    if (delta < 0) {
        size_t d = (size_t)(-delta);
        st->caret = (d > st->caret) ? 0U : (st->caret - d);
    } else if (delta > 0) {
        size_t d = (size_t)delta;
        st->caret = (st->caret + d > len) ? len : (st->caret + d);
    }
}

void ui_repl_caret_home(UiReplState *st) {
    if (st) {
        st->caret = 0U;
    }
}

void ui_repl_caret_end(UiReplState *st) {
    if (st) {
        st->caret = strlen(st->input);
    }
}

void ui_repl_insert_text(UiReplState *st, const char *utf8) {
    if (!st || !utf8 || utf8[0] == '\0') {
        return;
    }
    size_t len = strlen(st->input);
    if (st->caret > len) {
        st->caret = len;
    }
    size_t ins = strlen(utf8);
    if (len + ins >= UI_REPL_INPUT_CAP) {
        return;
    }
    memmove(st->input + st->caret + ins, st->input + st->caret, len - st->caret + 1U);
    memcpy(st->input + st->caret, utf8, ins);
    st->caret += ins;
}

void ui_repl_backspace(UiReplState *st) {
    if (!st || st->caret == 0U) {
        return;
    }
    size_t len = strlen(st->input);
    if (st->caret > len) {
        st->caret = len;
    }
    memmove(st->input + st->caret - 1U, st->input + st->caret, len - st->caret + 1U);
    st->caret--;
}

void ui_repl_delete(UiReplState *st) {
    if (!st) {
        return;
    }
    size_t len = strlen(st->input);
    if (st->caret >= len) {
        return;
    }
    memmove(st->input + st->caret, st->input + st->caret + 1U, len - st->caret);
}

bool ui_repl_draw(UiReplState *st, mu_Context *ctx, const UiReplHost *host) {
    if (!st || !ctx || !host || !st->open) {
        return false;
    }
    int rh_btn = host->large_font ? 28 : 24;
    int rh_inp = host->large_font ? 28 : 24;
    mu_Rect def_rect = mu_rect(180, 72, host->large_font ? 720 : 640, host->large_font ? 440 : 380);

    if (mu_begin_window(ctx, UI_REPL_WINDOW_TITLE, def_rect)) {
        mu_Container *win = mu_get_current_container(ctx);
        if (win) {
            st->open = win->open != 0;
        }

        /* Discoverability chips row */
        mu_layout_row(ctx, 4, (int[]){ 118, 108, 118, -1 }, rh_btn);
        if (mu_button(ctx, "(emu/state)")) {
            ui_repl_set_input(st, "(emu/state)");
            (void)ui_repl_submit(st, host);
        }
        if (mu_button(ctx, "(emu/help)")) {
            ui_repl_set_input(st, "(emu/help)");
            (void)ui_repl_submit(st, host);
        }
        if (mu_button(ctx, "(emu/actions)")) {
            ui_repl_set_input(st, "(emu/actions)");
            (void)ui_repl_submit(st, host);
        }
        if (mu_button(ctx, "Reload Actions")) {
            ui_repl_set_input(st, "(emu/reload-action-scripts!)");
            (void)ui_repl_submit(st, host);
        }

        /* Auto-scrolling transcript panel */
        bool has_comp = (st->last_completions[0] != '\0');
        int trans_h = host->large_font ? (has_comp ? -116 : -96) : (has_comp ? -106 : -88);
        mu_layout_row(ctx, 1, (int[]){ -1 }, trans_h);
        mu_begin_panel(ctx, "repl_transcript");
        mu_Container *tp = mu_get_current_container(ctx);
        mu_layout_row(ctx, 1, (int[]){ -1 }, -1);
        mu_text(ctx, st->transcript[0] ? st->transcript : "(empty)");
        if (tp && st->scroll_to_bottom) {
            tp->scroll.y = tp->content_size.y;
            st->scroll_to_bottom = false;
        }
        mu_end_panel(ctx);

        /* Optional completion hints row */
        if (st->last_completions[0] != '\0') {
            mu_layout_row(ctx, 1, (int[]){ -1 }, host->large_font ? 20 : 18);
            mu_text(ctx, st->last_completions);
        }

        /* Input textbox synced with caret length */
        mu_layout_row(ctx, 2, (int[]){ -118, -1 }, rh_inp);
        int tb_res = mu_textbox(ctx, st->input, (int)sizeof(st->input));
        st->input_id = (uint32_t)ctx->last_id;
        size_t cur_len = strlen(st->input);
        if ((tb_res & MU_RES_CHANGE) != 0 || st->caret > cur_len) {
            st->caret = cur_len;
        }
        if ((tb_res & MU_RES_SUBMIT) != 0) {
            mu_set_focus(ctx, ctx->last_id);
            (void)ui_repl_submit(st, host);
        }
        if (mu_button(ctx, "Eval")) {
            (void)ui_repl_submit(st, host);
        }

        /* Footer: paren-balance pill, Tab hint, Copy, Clear */
        int bal = ui_repl_paren_balance(st->input);
        char pill[40];
        if (bal == 0) {
            snprintf(pill, sizeof(pill), "Parens: OK");
        } else if (bal > 0) {
            snprintf(pill, sizeof(pill), "Parens: +%d open", bal);
        } else {
            snprintf(pill, sizeof(pill), "Parens: %d extra", -bal);
        }
        mu_layout_row(ctx, 4, (int[]){ 140, 110, 72, -1 }, rh_btn);
        mu_label(ctx, pill);
        if (mu_button(ctx, "Complete")) {
            (void)ui_repl_tab_complete(st, host);
        }
        if (mu_button(ctx, "Copy")) {
            if (host->copy_clipboard) {
                host->copy_clipboard(host->ctx, st->transcript);
            }
        }
        if (mu_button(ctx, "Clear")) {
            ui_repl_clear(st);
        }

        mu_end_window(ctx);
    } else {
        st->open = false;
    }
    return st->open;
}
