/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_serial_host.h — Portable 3-Channel Serial Host Backend Adapter
 *                       (Console/Diagnostic Ch.A = 0, Bulkhead RS-232 Ch.B = 1,
 *                        Console SLB Multiplexed Serial = 2)
 *
 * From-scratch C11 shell adapter bridging console_hw.c's Xl1200SerialCallbacks
 * and Xl1200SerialExtCallbacks (invoked from emu_thread) to Main-Thread
 * non-blocking host I/O transports via lock-free SPSC rings and emu_ipc.h:
 *   - "none"                      : disconnected (default)
 *   - "tcp-listen:<[a]:port>"     : dual-stack IPv4/IPv6 single-client listener
 *   - "tcp:<[a]:port>"            : outbound TCP client (with reconnect in poll)
 *   - "pipe:<name_or_path>"       : Win32 Named Pipe (\\.\pipe\...) / POSIX AF_UNIX
 *   - "file:<path>"               : append-only TX capture file
 *   - "script"                    : in-process s7/test ring buffer (byte + HDLC frame)
 *   - "terminal"                  : built-in interactive serial terminal
 *   - "hdlc-tcp-listen:<[a]:port>": 2-byte BE length-prefixed HDLC over TCP listen
 *   - "hdlc-tcp:<[a]:port>"       : 2-byte BE length-prefixed HDLC over TCP connect
 *   - "hdlc-udp:<local:remote>"   : 2-byte BE length-prefixed HDLC over UDP
 */

#ifndef IVORY_SERIAL_HOST_H
#define IVORY_SERIAL_HOST_H

#include "emu_ipc.h"
#include "ivory_shell.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XL1200_SERIAL_NUM_CHANNELS   7U
#define XL1200_SERIAL_CH_CONSOLE     2U
#define XL1200_SERIAL_CH_IO1_A       3U
#define XL1200_SERIAL_CH_IO1_B       4U
#define XL1200_SERIAL_CH_IO2_A       5U
#define XL1200_SERIAL_CH_IO2_B       6U
#define XL1200_SERIAL_RING_SIZE      16384U
#define XL1200_SERIAL_RING_MASK      (XL1200_SERIAL_RING_SIZE - 1U)
#define XL1200_SERIAL_HDLC_MAX_FRAME 4096U

/* DUSCC ICTSR<3:0> live modem status bits (channel-defs.lisp:422-430) */
#define XL1200_SERIAL_MODEM_DCD    UINT8_C(0x08) /* ICTSR<3> :dcd */
#define XL1200_SERIAL_MODEM_CTS    UINT8_C(0x04) /* ICTSR<2> :cts */
#define XL1200_SERIAL_MODEM_DSR    UINT8_C(0x02) /* ICTSR<1> :gpi2 (DSR) */
#define XL1200_SERIAL_MODEM_RI     UINT8_C(0x01) /* ICTSR<0> :gpi1 (RI) */
#define XL1200_SERIAL_MODEM_ONLINE \
    (uint8_t)(XL1200_SERIAL_MODEM_DCD | XL1200_SERIAL_MODEM_CTS | XL1200_SERIAL_MODEM_DSR)

typedef enum Xl1200SerialMode {
    SERIAL_MODE_NONE             = 0,
    SERIAL_MODE_TCP_LISTEN       = 1,
    SERIAL_MODE_TCP_CONNECT      = 2,
    SERIAL_MODE_PIPE             = 3,
    SERIAL_MODE_FILE             = 4,
    SERIAL_MODE_SCRIPT           = 5,
    SERIAL_MODE_TERMINAL         = 6,
    SERIAL_MODE_HDLC_TCP_LISTEN  = 7,
    SERIAL_MODE_HDLC_TCP_CONNECT = 8,
    SERIAL_MODE_HDLC_UDP         = 9,
    SERIAL_MODE_DEVICE           = 10, /* Physical host serial port (termios / Win32 COM) */
    SERIAL_MODE_PTY              = 11  /* POSIX pseudo-terminal (/dev/pts/N) */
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
    bool             dtr;
    bool             rts;
    uint64_t         tx_bytes;
    uint64_t         rx_bytes;
    uint64_t         tx_frames;
    uint64_t         rx_frames;
    Xl1200SerialLineParams line_params;
    bool             has_line_params;
    char             pty_path[128];
    char             last_error[128];
} Xl1200SerialChannelStatus;

typedef struct Xl1200SerialHdlcState Xl1200SerialHdlcState;

typedef struct Xl1200SerialRing {
    uint8_t              buf[XL1200_SERIAL_RING_SIZE];
    atomic_uint_fast32_t head;
    atomic_uint_fast32_t tail;
} Xl1200SerialRing;

typedef struct Xl1200SerialChannel {
    Xl1200SerialMode        mode;
    char                    spec[256];
    char                    target[256];
    char                    last_error[128];
    EmuTcpListener          tcp_listener;
    EmuLocalServer          local_server;
    EmuEndpoint             peer;
    FILE                   *capture_fp;
    bool                    connected;
    uint16_t                bound_port;
    uint64_t                tx_bytes;
    uint64_t                rx_bytes;
    uint64_t                tx_frames;
    uint64_t                rx_frames;
    uint64_t                last_reconnect_ns;
    atomic_uint_fast8_t     modem_bits;
    atomic_uint_fast8_t     dtr_rts; /* bit 0 = DTR, bit 1 = RTS */
    atomic_uint_fast32_t    pending_baud;
    atomic_uint_fast32_t    pending_line_cfg;
    atomic_bool             line_params_dirty;
    atomic_bool             break_pending;
    atomic_bool             active;
    Xl1200SerialLineParams  line_params;
    bool                    has_line_params;
    uint8_t                 applied_dtr_rts;
    intptr_t                dev_handle;       /* POSIX fd or Win32 HANDLE for dev:/pty: */
    char                    pty_slave_path[128];
    char                    pty_link_path[256];
    Xl1200SerialRing        tx_ring; /* producer: emu_thread; consumer: Main Thread */
    Xl1200SerialRing        rx_ring; /* producer: Main Thread; consumer: emu_thread */
    Xl1200SerialHdlcState  *hdlc;    /* Heap-allocated HDLC frame rings & UDP/reassembly state */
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
void serial_host_fill_ext_callbacks(Xl1200SerialHost *sh, Xl1200SerialExtCallbacks *out_cb);

/* Override virtual modem status bits (Main Thread; useful for tests / script mode) */
void serial_host_set_modem_bits(Xl1200SerialHost *sh, uint8_t ch, uint8_t bits);

/* Built-in terminal / monitor-mode RX injection (Main Thread; notifies tap with is_tx=false) */
size_t serial_host_terminal_write(Xl1200SerialHost *sh, uint8_t ch,
                                  const uint8_t *data, size_t len);

/* In-process script/buffer ring access (Main Thread, SERIAL_MODE_SCRIPT) */
size_t serial_host_script_read(Xl1200SerialHost *sh, uint8_t ch, uint8_t *dst, size_t cap);
size_t serial_host_script_write(Xl1200SerialHost *sh, uint8_t ch, const uint8_t *src, size_t len);
size_t serial_host_script_read_frame(Xl1200SerialHost *sh, uint8_t ch, uint8_t *dst, size_t cap);
bool   serial_host_script_write_frame(Xl1200SerialHost *sh, uint8_t ch,
                                      const uint8_t *src, size_t len);

/* Live telemetry snapshot (Main Thread) */
void serial_host_get_status(const Xl1200SerialHost *sh, uint8_t ch,
                            Xl1200SerialChannelStatus *out);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SERIAL_HOST_H */
