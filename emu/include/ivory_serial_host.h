/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_serial_host.h — Portable 2-Channel Serial Host Backend Adapter
 *                       (Console/Diagnostic Ch.A = 0, Bulkhead RS-232 Ch.B = 1)
 *
 * From-scratch C11 shell adapter bridging console_hw.c's Xl1200SerialCallbacks
 * (invoked from emu_thread) to Main-Thread non-blocking host I/O transports
 * via lock-free 4096-byte SPSC rings and emu_ipc.h:
 *   - "none"                  : disconnected (default)
 *   - "tcp-listen:<[a]:port>" : dual-stack IPv4/IPv6 single-client listener
 *   - "tcp:<[a]:port>"        : outbound TCP client (with reconnect in poll)
 *   - "pipe:<name_or_path>"   : Win32 Named Pipe (\\.\pipe\...) / POSIX AF_UNIX
 *   - "file:<path>"           : append-only TX capture file
 *   - "script"                : in-process s7/test ring buffer
 *   - "terminal"              : built-in interactive serial terminal
 */

#ifndef IVORY_SERIAL_HOST_H
#define IVORY_SERIAL_HOST_H

#include "emu_ipc.h"
#include "ivory_emu.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XL1200_SERIAL_NUM_CHANNELS 2U
#define XL1200_SERIAL_RING_SIZE    16384U
#define XL1200_SERIAL_RING_MASK    (XL1200_SERIAL_RING_SIZE - 1U)

/* DUSCC ICTSR<3:0> live modem status bits (channel-defs.lisp:422-430) */
#define XL1200_SERIAL_MODEM_DCD    UINT8_C(0x08) /* ICTSR<3> :dcd */
#define XL1200_SERIAL_MODEM_CTS    UINT8_C(0x04) /* ICTSR<2> :cts */
#define XL1200_SERIAL_MODEM_DSR    UINT8_C(0x02) /* ICTSR<1> :gpi2 (DSR) */
#define XL1200_SERIAL_MODEM_ONLINE \
    (uint8_t)(XL1200_SERIAL_MODEM_DCD | XL1200_SERIAL_MODEM_CTS | XL1200_SERIAL_MODEM_DSR)

typedef enum Xl1200SerialMode {
    SERIAL_MODE_NONE        = 0,
    SERIAL_MODE_TCP_LISTEN  = 1,
    SERIAL_MODE_TCP_CONNECT = 2,
    SERIAL_MODE_PIPE        = 3,
    SERIAL_MODE_FILE        = 4,
    SERIAL_MODE_SCRIPT      = 5,
    SERIAL_MODE_TERMINAL    = 6
} Xl1200SerialMode;

/* Passive Main-Thread TX/RX monitor tap callback (invoked for ALL modes,
 * including SERIAL_MODE_NONE when a tap is registered). */
typedef void (*Xl1200SerialTapFn)(void *ctx, uint8_t ch, bool is_tx,
                                  const uint8_t *data, size_t len);

typedef struct Xl1200SerialChannelStatus {
    Xl1200SerialMode mode;
    char             spec[256];
    bool             connected;
    uint16_t         bound_port;
    uint8_t          dcd_cts_dsr;
    uint64_t         tx_bytes;
    uint64_t         rx_bytes;
    char             last_error[128];
} Xl1200SerialChannelStatus;

typedef struct Xl1200SerialRing {
    uint8_t              buf[XL1200_SERIAL_RING_SIZE];
    atomic_uint_fast32_t head;
    atomic_uint_fast32_t tail;
} Xl1200SerialRing;

typedef struct Xl1200SerialChannel {
    Xl1200SerialMode    mode;
    char                spec[256];
    char                target[256];
    char                last_error[128];
    EmuTcpListener      tcp_listener;
    EmuLocalServer      local_server;
    EmuEndpoint         peer;
    FILE               *capture_fp;
    bool                connected;
    uint16_t            bound_port;
    uint64_t            tx_bytes;
    uint64_t            rx_bytes;
    uint64_t            last_reconnect_ns;
    atomic_uint_fast8_t modem_bits;
    atomic_bool         active;
    Xl1200SerialRing    tx_ring; /* producer: emu_thread; consumer: Main Thread */
    Xl1200SerialRing    rx_ring; /* producer: Main Thread; consumer: emu_thread */
} Xl1200SerialChannel;

typedef struct Xl1200SerialHost {
    Xl1200SerialChannel ch[XL1200_SERIAL_NUM_CHANNELS];
    Xl1200SerialTapFn   tap_fn;
    void               *tap_ctx;
    atomic_bool         tap_active;
    bool                initialized;
} Xl1200SerialHost;

/* Lifecycle & configuration (Main Thread) */
void serial_host_init(Xl1200SerialHost *sh);
void serial_host_destroy(Xl1200SerialHost *sh);
bool serial_host_configure(Xl1200SerialHost *sh, uint8_t ch, const char *spec,
                           char *err_buf, size_t err_cap);
void serial_host_poll(Xl1200SerialHost *sh);

/* Passive TX/RX monitor tap (Main Thread; pass fn=NULL to detach) */
void serial_host_set_tap(Xl1200SerialHost *sh, Xl1200SerialTapFn fn, void *ctx);

/* Lock-free callback binding (safe to invoke from emu_thread inside console_hw.c) */
void serial_host_fill_callbacks(Xl1200SerialHost *sh, Xl1200SerialCallbacks *out_cb);

/* Built-in terminal / monitor-mode RX injection (Main Thread; notifies tap with is_tx=false) */
size_t serial_host_terminal_write(Xl1200SerialHost *sh, uint8_t ch,
                                  const uint8_t *data, size_t len);

/* In-process script/buffer ring access (Main Thread, SERIAL_MODE_SCRIPT) */
size_t serial_host_script_read(Xl1200SerialHost *sh, uint8_t ch, uint8_t *dst, size_t cap);
size_t serial_host_script_write(Xl1200SerialHost *sh, uint8_t ch, const uint8_t *src, size_t len);

/* Live telemetry snapshot (Main Thread) */
void serial_host_get_status(const Xl1200SerialHost *sh, uint8_t ch,
                            Xl1200SerialChannelStatus *out);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SERIAL_HOST_H */
