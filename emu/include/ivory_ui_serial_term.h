/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_serial_term.h — Built-in Serial Port Terminal (Interactive + Passive Monitor)
 *
 * Floating microui window providing Ch.A / Ch.B ring-buffered text & hex
 * monitoring for ALL serial_host.c modes (including passive monitoring when
 * mode == SERIAL_MODE_NONE), plus interactive terminal input and quick
 * control keys (Ctrl-C, Ctrl-D, CR, ESC).
 */

#ifndef IVORY_UI_SERIAL_TERM_H
#define IVORY_UI_SERIAL_TERM_H

#include "ivory_serial_host.h"
#include "microui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_SERIAL_TERM_WINDOW_TITLE "Serial Console"
#define UI_SERIAL_TERM_RAW_CAP      65536U
#define UI_SERIAL_TERM_MAX_LINES    512U
#define UI_SERIAL_TERM_COLS         96U

typedef struct UiSerialTermBuf UiSerialTermBuf;

typedef struct UiSerialTermHost {
    void             *ctx;
    Xl1200SerialHost *serial_host;
    bool              large_font;

    /* Optional: attach built-in "terminal" mode on channel `ch` (e.g. also syncing machine cfg).
     * When NULL, falls back to serial_host_configure(serial_host, ch, "terminal", ...). */
    bool (*attach_terminal)(void *ctx, uint8_t ch, char *err_buf, size_t err_cap);

    /* Optional: copy text buffer to host clipboard. */
    bool (*copy_clipboard)(void *ctx, const char *text, size_t len);

    /* Optional: host workbench status bar toast. */
    void (*set_status)(void *ctx, const char *msg);
} UiSerialTermHost;

typedef struct UiSerialTermState {
    bool             open;
    bool             reopen;
    uint8_t          active_ch;    /* 0 = Ch.A (Diag/Aux), 1 = Ch.B (Bulkhead RS-232) */
    int              hex_view;     /* 0 = Text view, 1 = Hex view */
    int              auto_scroll;  /* 1 = Auto-scroll to bottom on new bytes */
    bool             send_crlf;    /* false = CR (\r), true = CRLF (\r\n) */
    char             input_buf[512];
    mu_Id            input_id;
    char             status_msg[160];
    UiSerialTermBuf *ch_buf[XL1200_SERIAL_NUM_CHANNELS];
} UiSerialTermState;

void   ui_serial_term_init(UiSerialTermState *st);
void   ui_serial_term_destroy(UiSerialTermState *st);
void   ui_serial_term_clear(UiSerialTermState *st, uint8_t ch);

/* Xl1200SerialTapFn-compatible callback (pass UiSerialTermState* as ctx). */
void   ui_serial_term_on_bytes(void *ctx, uint8_t ch, bool is_tx,
                               const uint8_t *data, size_t len);

/* Extract current text scrollback for channel `ch` into `dst` (NUL-terminated).
 * Returns number of bytes written (excluding NUL). */
size_t ui_serial_term_copy_text(const UiSerialTermState *st, uint8_t ch,
                                char *dst, size_t cap);

/* Return number of raw bytes currently buffered in channel `ch`'s ring. */
size_t ui_serial_term_raw_len(const UiSerialTermState *st, uint8_t ch);

/* Draw the floating Serial Console microui window (Main Thread).
 * Returns true while the window remains open. */
bool   ui_serial_term_draw(UiSerialTermState *st, mu_Context *ctx,
                           const UiSerialTermHost *host);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_SERIAL_TERM_H */
