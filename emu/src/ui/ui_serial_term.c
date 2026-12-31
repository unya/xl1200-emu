/*
 * SPDX-License-Identifier: MIT
 *
 * ui_serial_term.c — Built-in Serial Port Terminal (Interactive + Passive Monitor)
 *
 * From-scratch C11 microui window for XL1200 DUSCC Ch.A / Ch.B:
 *   - 64 KiB raw ring buffer per channel (for Hex view)
 *   - 512-line x 96-column ring-buffered text scrollback with \r/\n/\b/\t and
 *     ANSI CSI/OSC escape sequence stripping
 *   - Works passively with ALL serial_host modes (including SERIAL_MODE_NONE)
 *     via Xl1200SerialTapFn, and interactively via serial_host_terminal_write()
 */

#include "ivory_ui_serial_term.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum TermEscState {
    TERM_ESC_NONE    = 0,
    TERM_ESC_SEEN    = 1,
    TERM_ESC_CSI     = 2,
    TERM_ESC_OSC     = 3,
    TERM_ESC_OSC_ESC = 4
} TermEscState;

struct UiSerialTermBuf {
    /* 64 KiB raw byte ring for Hex view */
    uint8_t      raw_buf[UI_SERIAL_TERM_RAW_CAP];
    uint32_t     raw_head;
    uint32_t     raw_len;
    uint64_t     raw_total;

    /* Line-oriented text scrollback ring */
    char         lines[UI_SERIAL_TERM_MAX_LINES][UI_SERIAL_TERM_COLS + 1U];
    uint16_t     line_lens[UI_SERIAL_TERM_MAX_LINES];
    uint32_t     line_head;  /* oldest line index */
    uint32_t     line_count; /* active lines in ring (1..UI_SERIAL_TERM_MAX_LINES) */
    uint32_t     cur_col;    /* cursor column in newest line (0..UI_SERIAL_TERM_COLS) */
    TermEscState esc_state;

    /* Fallback byte counters & auto-scroll flag */
    uint64_t     tap_tx_bytes;
    uint64_t     tap_rx_bytes;
    bool         scroll_dirty;
};

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void term_buf_reset(UiSerialTermBuf *b) {
    if (!b) {
        return;
    }
    memset(b, 0, sizeof(*b));
    b->line_count = 1U;
}

static UiSerialTermBuf *term_ensure_buf(UiSerialTermState *st, uint8_t ch) {
    if (!st || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return NULL;
    }
    if (st->ch_buf[ch] == NULL) {
        UiSerialTermBuf *b = (UiSerialTermBuf *)calloc(1U, sizeof(*b));
        if (!b) {
            return NULL;
        }
        b->line_count = 1U;
        st->ch_buf[ch] = b;
    }
    return st->ch_buf[ch];
}

static uint32_t term_newest_line_idx(const UiSerialTermBuf *b) {
    if (b->line_count == 0U) {
        return 0U;
    }
    return (b->line_head + b->line_count - 1U) % UI_SERIAL_TERM_MAX_LINES;
}

static void term_newline(UiSerialTermBuf *b) {
    if (b->line_count < UI_SERIAL_TERM_MAX_LINES) {
        b->line_count++;
    } else {
        b->line_head = (b->line_head + 1U) % UI_SERIAL_TERM_MAX_LINES;
    }
    uint32_t idx = term_newest_line_idx(b);
    b->lines[idx][0] = '\0';
    b->line_lens[idx] = 0U;
    b->cur_col = 0U;
}

static void term_put_printable(UiSerialTermBuf *b, char ch) {
    if (b->cur_col >= UI_SERIAL_TERM_COLS) {
        term_newline(b);
    }
    uint32_t idx = term_newest_line_idx(b);
    uint16_t cur_len = b->line_lens[idx];
    while (cur_len < b->cur_col && cur_len < UI_SERIAL_TERM_COLS) {
        b->lines[idx][cur_len++] = ' ';
    }
    b->lines[idx][b->cur_col] = ch;
    b->cur_col++;
    if (b->cur_col > cur_len) {
        cur_len = (uint16_t)b->cur_col;
    }
    b->lines[idx][cur_len] = '\0';
    b->line_lens[idx] = cur_len;
}

static void term_feed_text_byte(UiSerialTermBuf *b, uint8_t byte) {
    switch (b->esc_state) {
    case TERM_ESC_NONE:
        break;
    case TERM_ESC_SEEN:
        if (byte == (uint8_t)'[') {
            b->esc_state = TERM_ESC_CSI;
        } else if (byte == (uint8_t)']') {
            b->esc_state = TERM_ESC_OSC;
        } else {
            b->esc_state = TERM_ESC_NONE;
        }
        return;
    case TERM_ESC_CSI:
        if (byte >= 0x20U && byte <= 0x3FU) {
            return; /* CSI parameter / intermediate byte */
        }
        b->esc_state = TERM_ESC_NONE;
        return;
    case TERM_ESC_OSC:
        if (byte == 0x07U) {
            b->esc_state = TERM_ESC_NONE;
        } else if (byte == 0x1BU) {
            b->esc_state = TERM_ESC_OSC_ESC;
        }
        return;
    case TERM_ESC_OSC_ESC:
        b->esc_state = TERM_ESC_NONE;
        return;
    }

    if (byte == 0x1BU) {
        b->esc_state = TERM_ESC_SEEN;
        return;
    }
    if (byte == (uint8_t)'\r') {
        b->cur_col = 0U;
        return;
    }
    if (byte == (uint8_t)'\n') {
        term_newline(b);
        return;
    }
    if (byte == 0x08U || byte == 0x7FU) {
        if (b->cur_col > 0U) {
            b->cur_col--;
            uint32_t idx = term_newest_line_idx(b);
            if (b->cur_col + 1U == b->line_lens[idx]) {
                b->line_lens[idx] = (uint16_t)b->cur_col;
                b->lines[idx][b->cur_col] = '\0';
            }
        }
        return;
    }
    if (byte == (uint8_t)'\t') {
        uint32_t next_tab = (b->cur_col + 8U) & ~7U;
        if (next_tab > UI_SERIAL_TERM_COLS) {
            next_tab = UI_SERIAL_TERM_COLS;
        }
        while (b->cur_col < next_tab) {
            term_put_printable(b, ' ');
        }
        return;
    }
    if (byte >= 0x20U && byte <= 0x7EU) {
        term_put_printable(b, (char)byte);
    }
}

static void term_push_raw_byte(UiSerialTermBuf *b, uint8_t byte) {
    b->raw_buf[b->raw_head] = byte;
    b->raw_head = (b->raw_head + 1U) % UI_SERIAL_TERM_RAW_CAP;
    if (b->raw_len < UI_SERIAL_TERM_RAW_CAP) {
        b->raw_len++;
    }
    b->raw_total++;
}

static const char *serial_ch_short_name(uint8_t ch) {
    switch (ch) {
    case 0U: return "Ch.A";
    case 1U: return "Ch.B";
    case 2U: return "Console";
    case 3U: return "IO1-A";
    case 4U: return "IO1-B";
    case 5U: return "IO2-A";
    case 6U: return "IO2-B";
    default: return "Ch.?";
    }
}

static const char *serial_mode_badge(const Xl1200SerialChannelStatus *cs,
                                     char *buf, size_t cap) {
    switch (cs->mode) {
    case SERIAL_MODE_NONE:
        return "NONE";
    case SERIAL_MODE_TERMINAL:
        return "TERMINAL";
    case SERIAL_MODE_SCRIPT:
        return "SCRIPT";
    case SERIAL_MODE_FILE:
        return "FILE";
    case SERIAL_MODE_PIPE:
        return "PIPE";
    case SERIAL_MODE_TCP_CONNECT:
        return "TCP";
    case SERIAL_MODE_TCP_LISTEN:
        if (cs->bound_port != 0U) {
            snprintf(buf, cap, "TCP-LISTEN :%u", (unsigned)cs->bound_port);
            return buf;
        }
        return "TCP-LISTEN";
    case SERIAL_MODE_HDLC_TCP_LISTEN:
        if (cs->bound_port != 0U) {
            snprintf(buf, cap, "HDLC-LISTEN :%u", (unsigned)cs->bound_port);
            return buf;
        }
        return "HDLC-LISTEN";
    case SERIAL_MODE_HDLC_TCP_CONNECT:
        return "HDLC-TCP";
    case SERIAL_MODE_HDLC_UDP:
        if (cs->bound_port != 0U) {
            snprintf(buf, cap, "HDLC-UDP :%u", (unsigned)cs->bound_port);
            return buf;
        }
        return "HDLC-UDP";
    case SERIAL_MODE_DEVICE:
        return "DEV";
    case SERIAL_MODE_PTY:
        if (cs->pty_path[0] != '\0') {
            snprintf(buf, cap, "PTY %.36s", cs->pty_path);
            return buf;
        }
        return "PTY";
    }
    return "NONE";
}

static void term_set_status(UiSerialTermState *st, const UiSerialTermHost *host, const char *msg) {
    copy_str(st->status_msg, sizeof(st->status_msg), msg);
    if (host && host->set_status) {
        host->set_status(host->ctx, msg);
    }
}

static void term_send_bytes(UiSerialTermState *st, const UiSerialTermHost *host,
                            const uint8_t *data, size_t len) {
    if (!st || !host || !host->serial_host || !data || len == 0U) {
        return;
    }
    size_t wrote = serial_host_terminal_write(host->serial_host, st->active_ch, data, len);
    if (wrote < len) {
        term_set_status(st, host, "Serial RX ring full (partial write)");
    }
}

static void term_send_input_line(UiSerialTermState *st, const UiSerialTermHost *host) {
    size_t len = strlen(st->input_buf);
    if (len > 0U) {
        term_send_bytes(st, host, (const uint8_t *)st->input_buf, len);
    }
    if (st->send_crlf) {
        static const uint8_t k_crlf[2] = { 0x0DU, 0x0AU };
        term_send_bytes(st, host, k_crlf, 2U);
    } else {
        static const uint8_t k_cr[1] = { 0x0DU };
        term_send_bytes(st, host, k_cr, 1U);
    }
    st->input_buf[0] = '\0';
}

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

void ui_serial_term_init(UiSerialTermState *st) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->active_ch = 0U;
    st->hex_view = 0;
    st->auto_scroll = 1;
    st->send_crlf = false;
    for (uint8_t i = 0U; i < XL1200_SERIAL_NUM_CHANNELS; i++) {
        (void)term_ensure_buf(st, i);
    }
}

void ui_serial_term_destroy(UiSerialTermState *st) {
    if (!st) {
        return;
    }
    for (uint8_t i = 0U; i < XL1200_SERIAL_NUM_CHANNELS; i++) {
        free(st->ch_buf[i]);
        st->ch_buf[i] = NULL;
    }
    st->open = false;
}

void ui_serial_term_clear(UiSerialTermState *st, uint8_t ch) {
    if (!st || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    UiSerialTermBuf *b = st->ch_buf[ch];
    if (b) {
        term_buf_reset(b);
    }
}

void ui_serial_term_on_bytes(void *ctx, uint8_t ch, bool is_tx,
                             const uint8_t *data, size_t len) {
    UiSerialTermState *st = (UiSerialTermState *)ctx;
    if (!st || ch >= XL1200_SERIAL_NUM_CHANNELS || !data || len == 0U) {
        return;
    }
    UiSerialTermBuf *b = term_ensure_buf(st, ch);
    if (!b) {
        return;
    }
    if (is_tx) {
        b->tap_tx_bytes += (uint64_t)len;
    } else {
        b->tap_rx_bytes += (uint64_t)len;
    }
    for (size_t i = 0U; i < len; i++) {
        term_push_raw_byte(b, data[i]);
        if (is_tx) {
            term_feed_text_byte(b, data[i]);
        }
    }
    b->scroll_dirty = true;
}

size_t ui_serial_term_copy_text(const UiSerialTermState *st, uint8_t ch,
                                char *dst, size_t cap) {
    if (!dst || cap == 0U) {
        return 0U;
    }
    dst[0] = '\0';
    if (!st || ch >= XL1200_SERIAL_NUM_CHANNELS || !st->ch_buf[ch]) {
        return 0U;
    }
    const UiSerialTermBuf *b = st->ch_buf[ch];
    size_t pos = 0U;
    for (uint32_t i = 0U; i < b->line_count; i++) {
        uint32_t idx = (b->line_head + i) % UI_SERIAL_TERM_MAX_LINES;
        size_t llen = (size_t)b->line_lens[idx];
        if (i > 0U) {
            if (pos + 1U >= cap) {
                break;
            }
            dst[pos++] = '\n';
        }
        if (llen > 0U) {
            size_t avail = (cap - 1U > pos) ? (cap - 1U - pos) : 0U;
            size_t take = (llen < avail) ? llen : avail;
            if (take > 0U) {
                memcpy(dst + pos, b->lines[idx], take);
                pos += take;
            }
            if (take < llen) {
                break;
            }
        }
    }
    dst[pos] = '\0';
    return pos;
}

size_t ui_serial_term_raw_len(const UiSerialTermState *st, uint8_t ch) {
    if (!st || ch >= XL1200_SERIAL_NUM_CHANNELS || !st->ch_buf[ch]) {
        return 0U;
    }
    return (size_t)st->ch_buf[ch]->raw_len;
}

bool ui_serial_term_draw(UiSerialTermState *st, mu_Context *ctx,
                         const UiSerialTermHost *host) {
    if (!st || !ctx || !st->open) {
        return false;
    }

    const int large = (host && host->large_font) ? 1 : 0;
    const int rh_lbl = large ? 22 : 18;
    const int rh_btn = large ? 30 : 26;
    const mu_Rect def_rect = mu_rect(96, 68, 760, 480);

    if (st->reopen && ctx->id_stack.idx == 0) {
        mu_Container *cnt = mu_get_container(ctx, UI_SERIAL_TERM_WINDOW_TITLE);
        if (cnt) {
            cnt->open = 1;
            if (cnt->rect.w <= 0 || cnt->rect.h <= 0) {
                cnt->rect = def_rect;
            }
            mu_bring_to_front(ctx, cnt);
        }
        st->reopen = false;
    }

    if (!mu_begin_window(ctx, UI_SERIAL_TERM_WINDOW_TITLE, def_rect)) {
        st->open = false;
        return false;
    }

    if (st->active_ch >= XL1200_SERIAL_NUM_CHANNELS) {
        st->active_ch = 0U;
    }
    UiSerialTermBuf *b = term_ensure_buf(st, st->active_ch);

    Xl1200SerialChannelStatus cs;
    memset(&cs, 0, sizeof(cs));
    if (host && host->serial_host) {
        serial_host_get_status(host->serial_host, st->active_ch, &cs);
    } else {
        cs.mode = SERIAL_MODE_NONE;
        copy_str(cs.spec, sizeof(cs.spec), "none");
        if (b) {
            cs.tx_bytes = b->tap_tx_bytes;
            cs.rx_bytes = b->tap_rx_bytes;
        }
    }

    /* Row 1: Channel tabs & view controls */
    mu_layout_row(ctx, 8, (int[]){ 98, 108, 96, 86, 86, 104, 62, -1 }, rh_btn);
    if (mu_button(ctx, (st->active_ch == 0U) ? "[Ch.A]" : "Ch.A")) {
        st->active_ch = 0U;
        b = term_ensure_buf(st, st->active_ch);
    }
    if (mu_button(ctx, (st->active_ch == 1U) ? "[Ch.B]" : "Ch.B")) {
        st->active_ch = 1U;
        b = term_ensure_buf(st, st->active_ch);
    }
    if (mu_button(ctx, (st->active_ch == XL1200_SERIAL_CH_CONSOLE) ? "[Console]" : "Console")) {
        st->active_ch = XL1200_SERIAL_CH_CONSOLE;
        b = term_ensure_buf(st, st->active_ch);
    }
    {
        char ext_lbl[24];
        snprintf(ext_lbl, sizeof(ext_lbl),
                 (st->active_ch >= 3U) ? "[%s]" : "IO1/2..",
                 serial_ch_short_name(st->active_ch));
        if (mu_button(ctx, ext_lbl)) {
            st->active_ch = (st->active_ch < 3U || st->active_ch >= 6U)
                                ? 3U
                                : (uint8_t)(st->active_ch + 1U);
            b = term_ensure_buf(st, st->active_ch);
        }
    }
    if (mu_button(ctx, st->hex_view ? "View: Hex" : "View: Text")) {
        st->hex_view = !st->hex_view;
    }
    mu_checkbox(ctx, "Auto-Scroll", &st->auto_scroll);
    if (mu_button(ctx, "Clear")) {
        ui_serial_term_clear(st, st->active_ch);
        term_set_status(st, host, "Serial buffer cleared");
    }
    if (host && host->copy_clipboard && mu_button(ctx, "Copy")) {
        char *tmp = (char *)malloc(UI_SERIAL_TERM_RAW_CAP);
        if (tmp) {
            size_t n = ui_serial_term_copy_text(st, st->active_ch, tmp, UI_SERIAL_TERM_RAW_CAP);
            if (host->copy_clipboard(host->ctx, tmp, n)) {
                term_set_status(st, host, "Copied serial text to clipboard");
            }
            free(tmp);
        }
    }

    /* Row 2: Live mode badge, line params, connection state, TX/RX counters & quick attach */
    char badge_buf[48];
    const char *badge = serial_mode_badge(&cs, badge_buf, sizeof(badge_buf));
    const char *conn_str = cs.connected
                               ? "Online"
                               : ((cs.mode == SERIAL_MODE_TCP_LISTEN ||
                                   cs.mode == SERIAL_MODE_HDLC_TCP_LISTEN ||
                                   cs.mode == SERIAL_MODE_PIPE)
                                      ? "Listening"
                                      : "Offline");
    char lp_buf[48] = "";
    if (cs.has_line_params) {
        static const char k_par_ch[5] = { 'N', 'E', 'O', 'S', 'M' };
        static const char *const k_proto_nm[4] = { "ASYNC", "BOP", "LOOP", "COP" };
        char pc = (cs.line_params.parity < 5U) ? k_par_ch[cs.line_params.parity] : 'N';
        const char *pn = (cs.line_params.proto < 4U) ? k_proto_nm[cs.line_params.proto] : "ASYNC";
        const char *sb = (cs.line_params.stop_bits_x2 >= 4U) ? "2"
                         : (cs.line_params.stop_bits_x2 == 3U) ? "1.5" : "1";
        snprintf(lp_buf, sizeof(lp_buf), " [%u %u%c%s %s]",
                 (unsigned)cs.line_params.baud, (unsigned)cs.line_params.data_bits,
                 pc, sb, pn);
    }
    char info_buf[256];
    if (cs.mode == SERIAL_MODE_HDLC_TCP_LISTEN ||
        cs.mode == SERIAL_MODE_HDLC_TCP_CONNECT ||
        cs.mode == SERIAL_MODE_HDLC_UDP) {
        snprintf(info_buf, sizeof(info_buf),
                 "Mode: %.42s (%s)%s  TX: %" PRIu64 " F (%" PRIu64 " B)  RX: %" PRIu64 " F (%" PRIu64 " B)",
                 badge, conn_str, lp_buf, cs.tx_frames, cs.tx_bytes, cs.rx_frames, cs.rx_bytes);
    } else {
        snprintf(info_buf, sizeof(info_buf), "Mode: %.42s (%s)%s  TX: %" PRIu64 " B  RX: %" PRIu64 " B",
                 badge, conn_str, lp_buf, cs.tx_bytes, cs.rx_bytes);
    }

    if (cs.mode == SERIAL_MODE_NONE && host && host->serial_host) {
        mu_layout_row(ctx, 2, (int[]){ -204, -1 }, rh_btn);
        mu_label(ctx, info_buf);
        if (mu_button(ctx, "Attach Built-in Terminal")) {
            char err[128] = {0};
            bool ok = false;
            if (host->attach_terminal) {
                ok = host->attach_terminal(host->ctx, st->active_ch, err, sizeof(err));
            } else {
                ok = serial_host_configure(host->serial_host, st->active_ch, "terminal",
                                           err, sizeof(err));
            }
            if (ok) {
                char msg[96];
                snprintf(msg, sizeof(msg), "Serial %s attached to built-in terminal",
                         serial_ch_short_name(st->active_ch));
                term_set_status(st, host, msg);
            } else {
                term_set_status(st, host, err[0] ? err : "Failed to attach built-in terminal");
            }
        }
    } else {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, info_buf);
    }

    /* Main scrollable output panel */
    int footer_h = (rh_btn * 2) + (st->status_msg[0] ? rh_lbl + 6 : 0) + 18;
    mu_layout_row(ctx, 1, (int[]){ -1 }, -footer_h);
    const char *panel_id = (st->active_ch == 0U)
                               ? "ser_term_panel_a"
                               : ((st->active_ch == 1U) ? "ser_term_panel_b" : "ser_term_panel_c");
    mu_begin_panel(ctx, panel_id);

    if (!b || (b->raw_len == 0U && b->line_count <= 1U && b->line_lens[0] == 0U)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        char empty_msg[96];
        snprintf(empty_msg, sizeof(empty_msg),
                 "(No serial traffic on %s yet)", serial_ch_short_name(st->active_ch));
        mu_label(ctx, empty_msg);
    } else if (st->hex_view) {
        /* Render up to the most recent 256 hex rows (4096 bytes) to stay well within MU_COMMANDLIST_SIZE */
        uint32_t total_raw = b->raw_len;
        uint32_t show_bytes = (total_raw > 4096U) ? 4096U : total_raw;
        uint32_t start_off = total_raw - show_bytes;
        uint32_t oldest_idx = (b->raw_head + UI_SERIAL_TERM_RAW_CAP - b->raw_len) % UI_SERIAL_TERM_RAW_CAP;
        uint64_t base_addr = (b->raw_total >= (uint64_t)show_bytes)
                                 ? (b->raw_total - (uint64_t)show_bytes)
                                 : 0U;

        for (uint32_t off = 0U; off < show_bytes; off += 16U) {
            char line[96];
            int p = snprintf(line, sizeof(line), "%08" PRIX64 ": ", base_addr + (uint64_t)off);
            char ascii[17];
            uint32_t row_n = (show_bytes - off < 16U) ? (show_bytes - off) : 16U;
            for (uint32_t j = 0U; j < 16U; j++) {
                if (j < row_n) {
                    uint32_t ridx = (oldest_idx + start_off + off + j) % UI_SERIAL_TERM_RAW_CAP;
                    uint8_t bv = b->raw_buf[ridx];
                    p += snprintf(line + p, (size_t)((int)sizeof(line) - p), "%02X ", (unsigned)bv);
                    ascii[j] = (bv >= 0x20U && bv <= 0x7EU) ? (char)bv : '.';
                } else {
                    p += snprintf(line + p, (size_t)((int)sizeof(line) - p), "   ");
                    ascii[j] = ' ';
                }
            }
            ascii[16] = '\0';
            (void)snprintf(line + p, (size_t)((int)sizeof(line) - p), "|%s|", ascii);
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, line);
        }
    } else {
        for (uint32_t i = 0U; i < b->line_count; i++) {
            uint32_t idx = (b->line_head + i) % UI_SERIAL_TERM_MAX_LINES;
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, b->lines[idx][0] ? b->lines[idx] : " ");
        }
    }

    if (b && st->auto_scroll && b->scroll_dirty) {
        mu_Container *panel = mu_get_current_container(ctx);
        if (panel) {
            panel->scroll.y = 0x3FFFFFFF;
        }
        b->scroll_dirty = false;
    }
    mu_end_panel(ctx);

    /* Bottom Row 1: Interactive input textbox + Send + CR/CRLF toggle */
    mu_layout_row(ctx, 3, (int[]){ -156, 76, -1 }, rh_btn);
    int res = mu_textbox(ctx, st->input_buf, (int)sizeof(st->input_buf));
    st->input_id = ctx->last_id;
    if ((res & MU_RES_SUBMIT) != 0) {
        mu_set_focus(ctx, st->input_id);
        term_send_input_line(st, host);
    }
    if (mu_button(ctx, "Send")) {
        term_send_input_line(st, host);
    }
    if (mu_button(ctx, st->send_crlf ? "EOL: CRLF" : "EOL: CR")) {
        st->send_crlf = !st->send_crlf;
    }

    /* Bottom Row 2: Quick control keys + mode hint */
    mu_layout_row(ctx, 5, (int[]){ 72, 72, 56, 62, -1 }, rh_btn);
    if (mu_button(ctx, "Ctrl-C")) {
        static const uint8_t b_etx = 0x03U;
        term_send_bytes(st, host, &b_etx, 1U);
    }
    if (mu_button(ctx, "Ctrl-D")) {
        static const uint8_t b_eot = 0x04U;
        term_send_bytes(st, host, &b_eot, 1U);
    }
    if (mu_button(ctx, "CR")) {
        static const uint8_t b_cr = 0x0DU;
        term_send_bytes(st, host, &b_cr, 1U);
    }
    if (mu_button(ctx, "ESC")) {
        static const uint8_t b_esc = 0x1BU;
        term_send_bytes(st, host, &b_esc, 1U);
    }
    mu_label(ctx, (cs.mode == SERIAL_MODE_TERMINAL)
                      ? "Interactive Terminal (DCD/CTS/DSR online)"
                      : "Passive Monitor (input injects into RX)");

    if (st->status_msg[0] != '\0') {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, st->status_msg);
    }

    mu_end_window(ctx);
    return true;
}
