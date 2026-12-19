/*
 * SPDX-License-Identifier: MIT
 *
 * serial_host.c — Portable 2-Channel Serial Host Backend Adapter
 *                 (Console/Diagnostic Ch.A = 0, Bulkhead RS-232 Ch.B = 1)
 *
 * From-scratch C11 implementation bridging console_hw.c's Xl1200SerialCallbacks
 * to non-blocking host TCP, Named Pipe / AF_UNIX, and file capture transports
 * via lock-free 4096-byte SPSC rings.
 */

#include "emu_os.h"
#include "ivory_serial_host.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SERIAL_TCP_RECONNECT_NS UINT64_C(500000000) /* 500 ms */

static void set_err(char *buf, size_t cap, const char *fmt, ...) {
    if (!buf || cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
}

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

/* -------------------------------------------------------------------------- *
 * Lock-Free Single-Producer / Single-Consumer 4096-Byte Ring                 *
 * -------------------------------------------------------------------------- */

static void ring_reset(Xl1200SerialRing *r) {
    atomic_store_explicit(&r->head, 0U, memory_order_relaxed);
    atomic_store_explicit(&r->tail, 0U, memory_order_relaxed);
}

static bool ring_push(Xl1200SerialRing *r, uint8_t b) {
    uint32_t head = (uint32_t)atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t next = (head + 1U) & XL1200_SERIAL_RING_MASK;
    uint32_t tail = (uint32_t)atomic_load_explicit(&r->tail, memory_order_acquire);
    if (next == tail) {
        return false;
    }
    r->buf[head] = b;
    atomic_store_explicit(&r->head, next, memory_order_release);
    return true;
}

static bool ring_pop(Xl1200SerialRing *r, uint8_t *out) {
    uint32_t tail = (uint32_t)atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t head = (uint32_t)atomic_load_explicit(&r->head, memory_order_acquire);
    if (tail == head) {
        return false;
    }
    *out = r->buf[tail];
    atomic_store_explicit(&r->tail, (tail + 1U) & XL1200_SERIAL_RING_MASK, memory_order_release);
    return true;
}

static uint32_t ring_free_space(const Xl1200SerialRing *r) {
    uint32_t head = (uint32_t)atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t tail = (uint32_t)atomic_load_explicit(&r->tail, memory_order_acquire);
    return (tail - head - 1U) & XL1200_SERIAL_RING_MASK;
}

/* -------------------------------------------------------------------------- *
 * Channel Lifecycle & Transport Helpers (Main Thread Only)                   *
 * -------------------------------------------------------------------------- */

static void channel_init_defaults(Xl1200SerialChannel *c) {
    memset(c, 0, sizeof(*c));
    c->mode = SERIAL_MODE_NONE;
    copy_str(c->spec, sizeof(c->spec), "none");
    emu_ipc_tcp_listener_init(&c->tcp_listener);
    emu_ipc_local_server_init(&c->local_server);
    emu_ipc_endpoint_init(&c->peer);
    atomic_store_explicit(&c->modem_bits, 0U, memory_order_relaxed);
    atomic_store_explicit(&c->active, false, memory_order_relaxed);
    ring_reset(&c->tx_ring);
    ring_reset(&c->rx_ring);
}

static void channel_close_transports(Xl1200SerialChannel *c) {
    atomic_store_explicit(&c->active, false, memory_order_release);
    atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);

    if (emu_ipc_endpoint_is_open(&c->peer)) {
        emu_ipc_endpoint_close(&c->peer);
    }
    if (c->tcp_listener.active) {
        emu_ipc_tcp_listener_close(&c->tcp_listener);
    }
    if (c->local_server.active) {
        emu_ipc_local_server_close(&c->local_server);
    }
    if (c->capture_fp != NULL) {
        (void)fflush(c->capture_fp);
        (void)fclose(c->capture_fp);
        c->capture_fp = NULL;
    }

    c->mode = SERIAL_MODE_NONE;
    copy_str(c->spec, sizeof(c->spec), "none");
    c->target[0] = '\0';
    c->connected = false;
    c->bound_port = 0U;
    c->last_reconnect_ns = 0U;
    ring_reset(&c->tx_ring);
    ring_reset(&c->rx_ring);
}

static void serial_host_emit_tap(Xl1200SerialHost *sh, uint8_t ch, bool is_tx,
                                 const uint8_t *data, size_t len) {
    if (sh && sh->tap_fn != NULL && data != NULL && len > 0U) {
        sh->tap_fn(sh->tap_ctx, ch, is_tx, data, len);
    }
}

static void channel_drain_tx_to_tap(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    for (uint32_t pass = 0U; pass < 2U; pass++) {
        uint32_t tail = (uint32_t)atomic_load_explicit(&c->tx_ring.tail, memory_order_relaxed);
        uint32_t head = (uint32_t)atomic_load_explicit(&c->tx_ring.head, memory_order_acquire);
        if (tail == head) {
            break;
        }
        uint32_t chunk = (head > tail) ? (head - tail) : (XL1200_SERIAL_RING_SIZE - tail);
        serial_host_emit_tap(sh, ch, true, &c->tx_ring.buf[tail], (size_t)chunk);
        uint32_t next_tail = (tail + chunk) & XL1200_SERIAL_RING_MASK;
        atomic_store_explicit(&c->tx_ring.tail, next_tail, memory_order_release);
        c->tx_bytes += (uint64_t)chunk;
    }
}

static void channel_drain_tx_to_peer(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    for (uint32_t pass = 0U; pass < 2U; pass++) {
        uint32_t tail = (uint32_t)atomic_load_explicit(&c->tx_ring.tail, memory_order_relaxed);
        uint32_t head = (uint32_t)atomic_load_explicit(&c->tx_ring.head, memory_order_acquire);
        if (tail == head) {
            break;
        }
        uint32_t chunk = (head > tail) ? (head - tail) : (XL1200_SERIAL_RING_SIZE - tail);
        int64_t nw = emu_ipc_write_nonblock(&c->peer, &c->tx_ring.buf[tail], (size_t)chunk);
        if (nw > 0) {
            serial_host_emit_tap(sh, ch, true, &c->tx_ring.buf[tail], (size_t)nw);
            uint32_t next_tail = (tail + (uint32_t)nw) & XL1200_SERIAL_RING_MASK;
            atomic_store_explicit(&c->tx_ring.tail, next_tail, memory_order_release);
            c->tx_bytes += (uint64_t)nw;
            if ((uint32_t)nw < chunk) {
                break;
            }
        } else if (nw == 0) {
            break;
        } else {
            emu_ipc_endpoint_close(&c->peer);
            c->connected = false;
            atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
            break;
        }
    }
}

static void channel_drain_tx_to_file(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    if (c->capture_fp == NULL) {
        return;
    }
    bool wrote_any = false;
    for (uint32_t pass = 0U; pass < 2U; pass++) {
        uint32_t tail = (uint32_t)atomic_load_explicit(&c->tx_ring.tail, memory_order_relaxed);
        uint32_t head = (uint32_t)atomic_load_explicit(&c->tx_ring.head, memory_order_acquire);
        if (tail == head) {
            break;
        }
        uint32_t chunk = (head > tail) ? (head - tail) : (XL1200_SERIAL_RING_SIZE - tail);
        size_t nw = fwrite(&c->tx_ring.buf[tail], 1U, (size_t)chunk, c->capture_fp);
        if (nw > 0U) {
            serial_host_emit_tap(sh, ch, true, &c->tx_ring.buf[tail], nw);
            uint32_t next_tail = (tail + (uint32_t)nw) & XL1200_SERIAL_RING_MASK;
            atomic_store_explicit(&c->tx_ring.tail, next_tail, memory_order_release);
            c->tx_bytes += (uint64_t)nw;
            wrote_any = true;
        }
        if (nw < (size_t)chunk) {
            set_err(c->last_error, sizeof(c->last_error), "file write failed");
            break;
        }
    }
    if (wrote_any) {
        (void)fflush(c->capture_fp);
    }
}

static void channel_fill_rx_from_peer(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    uint32_t space = ring_free_space(&c->rx_ring);
    while (space > 0U && c->connected && emu_ipc_endpoint_is_open(&c->peer)) {
        uint8_t tmp[512];
        uint32_t want = (space < (uint32_t)sizeof(tmp)) ? space : (uint32_t)sizeof(tmp);
        int64_t nr = emu_ipc_read_nonblock(&c->peer, tmp, (size_t)want);
        if (nr > 0) {
            for (int64_t i = 0; i < nr; i++) {
                (void)ring_push(&c->rx_ring, tmp[i]);
            }
            c->rx_bytes += (uint64_t)nr;
            serial_host_emit_tap(sh, ch, false, tmp, (size_t)nr);
            space -= (uint32_t)nr;
            if ((uint32_t)nr < want) {
                break;
            }
        } else if (nr == 0) {
            break;
        } else {
            emu_ipc_endpoint_close(&c->peer);
            c->connected = false;
            atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
            break;
        }
    }
}

static void channel_poll(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    switch (c->mode) {
    case SERIAL_MODE_NONE:
        if (sh->tap_fn != NULL) {
            channel_drain_tx_to_tap(sh, ch, c);
        }
        return;

    case SERIAL_MODE_TERMINAL:
        channel_drain_tx_to_tap(sh, ch, c);
        return;

    case SERIAL_MODE_SCRIPT:
        return;

    case SERIAL_MODE_FILE:
        channel_drain_tx_to_file(sh, ch, c);
        return;

    case SERIAL_MODE_TCP_LISTEN:
        if (!c->connected && c->tcp_listener.active) {
            EmuEndpoint accepted;
            emu_ipc_endpoint_init(&accepted);
            int rc = emu_ipc_tcp_listener_accept(&c->tcp_listener, &accepted);
            if (rc == 1) {
                c->peer = accepted;
                c->connected = true;
                c->last_error[0] = '\0';
                atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                      memory_order_release);
            }
        }
        if (c->connected) {
            channel_drain_tx_to_peer(sh, ch, c);
            if (c->connected) {
                channel_fill_rx_from_peer(sh, ch, c);
            }
        }
        return;

    case SERIAL_MODE_PIPE:
        if (!c->connected && c->local_server.active) {
            EmuEndpoint accepted;
            emu_ipc_endpoint_init(&accepted);
            int rc = emu_ipc_local_server_accept(&c->local_server, &accepted);
            if (rc == 1) {
                c->peer = accepted;
                c->connected = true;
                c->last_error[0] = '\0';
                atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                      memory_order_release);
            }
        }
        if (c->connected) {
            channel_drain_tx_to_peer(sh, ch, c);
            if (c->connected) {
                channel_fill_rx_from_peer(sh, ch, c);
            }
        }
        return;

    case SERIAL_MODE_TCP_CONNECT:
        if (!c->connected && c->target[0] != '\0') {
            uint64_t now = emu_mono_ns();
            if (c->last_reconnect_ns == 0U ||
                (now >= c->last_reconnect_ns &&
                 (now - c->last_reconnect_ns) >= SERIAL_TCP_RECONNECT_NS)) {
                c->last_reconnect_ns = now;
                char err[128] = {0};
                EmuEndpoint ep;
                emu_ipc_endpoint_init(&ep);
                if (emu_ipc_tcp_connect(c->target, &ep, err, sizeof(err))) {
                    c->peer = ep;
                    c->connected = true;
                    c->last_error[0] = '\0';
                    atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                          memory_order_release);
                } else {
                    copy_str(c->last_error, sizeof(c->last_error), err);
                }
            }
        }
        if (c->connected) {
            channel_drain_tx_to_peer(sh, ch, c);
            if (c->connected) {
                channel_fill_rx_from_peer(sh, ch, c);
            }
        }
        return;
    }
}

/* -------------------------------------------------------------------------- *
 * Lock-Free console_hw.c Callbacks (Invoked from emu_thread)                 *
 * -------------------------------------------------------------------------- */

static void serial_cb_on_tx_byte(void *ctx, uint8_t ch, uint8_t byte_val) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (!atomic_load_explicit(&c->active, memory_order_acquire) &&
        !atomic_load_explicit(&sh->tap_active, memory_order_acquire)) {
        return;
    }
    (void)ring_push(&c->tx_ring, byte_val);
}

static bool serial_cb_poll_rx_byte(void *ctx, uint8_t ch, uint8_t *out_byte) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || !out_byte || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return false;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (!atomic_load_explicit(&c->active, memory_order_acquire) &&
        !atomic_load_explicit(&sh->tap_active, memory_order_acquire)) {
        return false;
    }
    return ring_pop(&c->rx_ring, out_byte);
}

static uint8_t serial_cb_modem_status(void *ctx, uint8_t ch) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return 0U;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (!atomic_load_explicit(&c->active, memory_order_acquire)) {
        return 0U;
    }
    return (uint8_t)atomic_load_explicit(&c->modem_bits, memory_order_acquire);
}

/* -------------------------------------------------------------------------- *
 * Public API                                                                 *
 * -------------------------------------------------------------------------- */

void serial_host_init(Xl1200SerialHost *sh) {
    if (!sh) {
        return;
    }
    for (uint8_t i = 0U; i < XL1200_SERIAL_NUM_CHANNELS; i++) {
        channel_init_defaults(&sh->ch[i]);
    }
    sh->tap_fn = NULL;
    sh->tap_ctx = NULL;
    atomic_store_explicit(&sh->tap_active, false, memory_order_relaxed);
    sh->initialized = true;
}

void serial_host_destroy(Xl1200SerialHost *sh) {
    if (!sh || !sh->initialized) {
        return;
    }
    for (uint8_t i = 0U; i < XL1200_SERIAL_NUM_CHANNELS; i++) {
        if (sh->ch[i].mode == SERIAL_MODE_FILE) {
            channel_drain_tx_to_file(sh, i, &sh->ch[i]);
        }
        channel_close_transports(&sh->ch[i]);
    }
    sh->tap_fn = NULL;
    sh->tap_ctx = NULL;
    atomic_store_explicit(&sh->tap_active, false, memory_order_release);
    sh->initialized = false;
}

static bool validate_tcp_connect_spec(const char *arg) {
    if (!arg || arg[0] == '\0') {
        return false;
    }
    const char *colon = strrchr(arg, ':');
    if (!colon || colon[1] == '\0') {
        return false;
    }
    return true;
}

bool serial_host_configure(Xl1200SerialHost *sh, uint8_t ch, const char *spec,
                           char *err_buf, size_t err_cap) {
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        set_err(err_buf, err_cap, "invalid serial channel index");
        return false;
    }
    if (!sh->initialized) {
        serial_host_init(sh);
    }

    Xl1200SerialChannel *c = &sh->ch[ch];
    if (c->mode == SERIAL_MODE_FILE) {
        channel_drain_tx_to_file(sh, ch, c);
    }
    channel_close_transports(c);
    c->last_error[0] = '\0';
    c->tx_bytes = 0U;
    c->rx_bytes = 0U;

    if (!spec || spec[0] == '\0' || strcmp(spec, "none") == 0 || strcmp(spec, "off") == 0) {
        copy_str(c->spec, sizeof(c->spec), "none");
        return true;
    }

    if (strncmp(spec, "tcp-listen:", 11U) == 0) {
        const char *addr = spec + 11U;
        if (addr[0] == '\0') {
            set_err(err_buf, err_cap, "tcp-listen requires <[addr]:port>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        char ipc_err[128] = {0};
        if (!emu_ipc_tcp_listener_open(&c->tcp_listener, addr, ipc_err, sizeof(ipc_err))) {
            set_err(err_buf, err_cap, "serial tcp-listen '%s': %s", addr,
                    ipc_err[0] ? ipc_err : "open failed");
            copy_str(c->last_error, sizeof(c->last_error),
                     ipc_err[0] ? ipc_err : "open failed");
            return false;
        }
        c->mode = SERIAL_MODE_TCP_LISTEN;
        c->bound_port = emu_ipc_bound_port(&c->tcp_listener);
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), addr);
        atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "tcp:", 4U) == 0) {
        const char *addr = spec + 4U;
        if (!validate_tcp_connect_spec(addr)) {
            set_err(err_buf, err_cap, "tcp requires <host:port> or <[ipv6]:port>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        c->mode = SERIAL_MODE_TCP_CONNECT;
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), addr);
        c->last_reconnect_ns = emu_mono_ns();

        char ipc_err[128] = {0};
        EmuEndpoint ep;
        emu_ipc_endpoint_init(&ep);
        if (emu_ipc_tcp_connect(addr, &ep, ipc_err, sizeof(ipc_err))) {
            c->peer = ep;
            c->connected = true;
            atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                  memory_order_release);
        } else {
            copy_str(c->last_error, sizeof(c->last_error), ipc_err);
            atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
        }
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "pipe:", 5U) == 0) {
        const char *pipe_path = spec + 5U;
        if (pipe_path[0] == '\0') {
            set_err(err_buf, err_cap, "pipe requires <name_or_path>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        char ipc_err[128] = {0};
        if (!emu_ipc_local_server_open(&c->local_server, pipe_path, ipc_err, sizeof(ipc_err))) {
            set_err(err_buf, err_cap, "serial pipe '%s': %s", pipe_path,
                    ipc_err[0] ? ipc_err : "open failed");
            copy_str(c->last_error, sizeof(c->last_error),
                     ipc_err[0] ? ipc_err : "open failed");
            return false;
        }
        c->mode = SERIAL_MODE_PIPE;
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), c->local_server.path);
        atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "file:", 5U) == 0) {
        const char *path = spec + 5U;
        if (path[0] == '\0') {
            set_err(err_buf, err_cap, "file requires <path>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        FILE *fp = fopen(path, "ab");
        if (fp == NULL) {
            set_err(err_buf, err_cap, "cannot open serial capture file '%s'", path);
            copy_str(c->last_error, sizeof(c->last_error), "cannot open capture file");
            return false;
        }
        c->capture_fp = fp;
        c->mode = SERIAL_MODE_FILE;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), path);
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strcmp(spec, "script") == 0 || strcmp(spec, "buffer") == 0) {
        c->mode = SERIAL_MODE_SCRIPT;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), "script");
        copy_str(c->target, sizeof(c->target), "script");
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strcmp(spec, "terminal") == 0) {
        c->mode = SERIAL_MODE_TERMINAL;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), "terminal");
        copy_str(c->target, sizeof(c->target), "terminal");
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    set_err(err_buf, err_cap,
            "unknown serial backend '%s' (expected none, terminal, script, tcp-listen:, tcp:, pipe:, or file:)",
            spec);
    copy_str(c->last_error, sizeof(c->last_error), "unknown serial backend");
    return false;
}

void serial_host_set_tap(Xl1200SerialHost *sh, Xl1200SerialTapFn fn, void *ctx) {
    if (!sh) {
        return;
    }
    sh->tap_fn = fn;
    sh->tap_ctx = ctx;
    atomic_store_explicit(&sh->tap_active, fn != NULL, memory_order_release);
}

void serial_host_poll(Xl1200SerialHost *sh) {
    if (!sh || !sh->initialized) {
        return;
    }
    for (uint8_t i = 0U; i < XL1200_SERIAL_NUM_CHANNELS; i++) {
        channel_poll(sh, i, &sh->ch[i]);
    }
}

void serial_host_fill_callbacks(Xl1200SerialHost *sh, Xl1200SerialCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (!sh) {
        return;
    }
    out_cb->ctx          = sh;
    out_cb->on_tx_byte   = serial_cb_on_tx_byte;
    out_cb->poll_rx_byte = serial_cb_poll_rx_byte;
    out_cb->modem_status = serial_cb_modem_status;
}

size_t serial_host_script_read(Xl1200SerialHost *sh, uint8_t ch, uint8_t *dst, size_t cap) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS || !dst || cap == 0U) {
        return 0U;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (c->mode != SERIAL_MODE_SCRIPT) {
        return 0U;
    }
    size_t got = 0U;
    while (got < cap) {
        uint8_t b = 0U;
        if (!ring_pop(&c->tx_ring, &b)) {
            break;
        }
        dst[got++] = b;
    }
    c->tx_bytes += (uint64_t)got;
    if (got > 0U) {
        serial_host_emit_tap(sh, ch, true, dst, got);
    }
    return got;
}

size_t serial_host_script_write(Xl1200SerialHost *sh, uint8_t ch, const uint8_t *src, size_t len) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS || !src || len == 0U) {
        return 0U;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (c->mode != SERIAL_MODE_SCRIPT) {
        return 0U;
    }
    size_t wrote = 0U;
    while (wrote < len) {
        if (!ring_push(&c->rx_ring, src[wrote])) {
            break;
        }
        wrote++;
    }
    c->rx_bytes += (uint64_t)wrote;
    if (wrote > 0U) {
        serial_host_emit_tap(sh, ch, false, src, wrote);
    }
    return wrote;
}

size_t serial_host_terminal_write(Xl1200SerialHost *sh, uint8_t ch,
                                  const uint8_t *data, size_t len) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS || !data || len == 0U) {
        return 0U;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    size_t wrote = 0U;
    while (wrote < len) {
        if (!ring_push(&c->rx_ring, data[wrote])) {
            break;
        }
        wrote++;
    }
    c->rx_bytes += (uint64_t)wrote;
    if (wrote > 0U) {
        serial_host_emit_tap(sh, ch, false, data, wrote);
    }
    return wrote;
}

void serial_host_get_status(const Xl1200SerialHost *sh, uint8_t ch,
                            Xl1200SerialChannelStatus *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    copy_str(out->spec, sizeof(out->spec), "none");
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    const Xl1200SerialChannel *c = &sh->ch[ch];
    out->mode        = c->mode;
    copy_str(out->spec, sizeof(out->spec), c->spec);
    out->connected   = c->connected;
    out->bound_port  = c->bound_port;
    out->dcd_cts_dsr = (uint8_t)atomic_load_explicit(&c->modem_bits, memory_order_acquire);
    out->tx_bytes    = c->tx_bytes;
    out->rx_bytes    = c->rx_bytes;
    copy_str(out->last_error, sizeof(out->last_error), c->last_error);
}
