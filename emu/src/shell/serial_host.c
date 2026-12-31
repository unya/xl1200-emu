/*
 * SPDX-License-Identifier: MIT
 *
 * serial_host.c — Portable 3-Channel Serial Host Backend Adapter
 *                 (Console/Diagnostic Ch.A = 0, Bulkhead RS-232 Ch.B = 1,
 *                  Console SLB Multiplexed Serial = 2)
 *
 * From-scratch C11 implementation bridging console_hw.c's Xl1200SerialCallbacks
 * and Xl1200SerialExtCallbacks to non-blocking host TCP, Named Pipe / AF_UNIX,
 * file capture, and 2-byte BE length-prefixed HDLC (TCP/UDP) transports via
 * lock-free SPSC rings.
 */

#if !defined(_WIN32) && !defined(__APPLE__)
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif

#include "emu_os.h"
#include "ivory_serial_host.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET SerialUdpSock;
#define SERIAL_UDP_INVALID INVALID_SOCKET
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
typedef int SerialUdpSock;
#define SERIAL_UDP_INVALID (-1)
#endif

#define SERIAL_TCP_RECONNECT_NS      UINT64_C(500000000) /* 500 ms */
#define XL1200_SERIAL_FRAME_SLOTS    8U
#define XL1200_SERIAL_FRAME_MASK     (XL1200_SERIAL_FRAME_SLOTS - 1U)

typedef struct Xl1200SerialFrameSlot {
    uint16_t len;
    uint8_t  data[XL1200_SERIAL_HDLC_MAX_FRAME];
} Xl1200SerialFrameSlot;

typedef struct Xl1200SerialFrameRing {
    Xl1200SerialFrameSlot slots[XL1200_SERIAL_FRAME_SLOTS];
    atomic_uint_fast32_t  head;
    atomic_uint_fast32_t  tail;
} Xl1200SerialFrameRing;

struct Xl1200SerialHdlcState {
    Xl1200SerialFrameRing   tx_frames; /* producer: emu_thread; consumer: Main Thread */
    Xl1200SerialFrameRing   rx_frames; /* producer: Main Thread; consumer: emu_thread */
    uint8_t                 wire_tx[2U + XL1200_SERIAL_HDLC_MAX_FRAME];
    size_t                  wire_tx_len;
    size_t                  wire_tx_pos;
    uint8_t                 wire_rx[2U + XL1200_SERIAL_HDLC_MAX_FRAME];
    size_t                  wire_rx_pos;
    size_t                  wire_rx_expected;
    intptr_t                udp_sock;
    struct sockaddr_storage udp_remote;
    int                     udp_remote_len;
    bool                    udp_has_remote;
};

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
 * Lock-Free Single-Producer / Single-Consumer Byte & Frame Rings             *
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

static void frame_ring_reset(Xl1200SerialFrameRing *r) {
    atomic_store_explicit(&r->head, 0U, memory_order_relaxed);
    atomic_store_explicit(&r->tail, 0U, memory_order_relaxed);
}

static bool frame_ring_push(Xl1200SerialFrameRing *r, const uint8_t *data, size_t len) {
    if (!r || !data || len == 0U || len > XL1200_SERIAL_HDLC_MAX_FRAME) {
        return false;
    }
    uint32_t head = (uint32_t)atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t next = (head + 1U) & XL1200_SERIAL_FRAME_MASK;
    uint32_t tail = (uint32_t)atomic_load_explicit(&r->tail, memory_order_acquire);
    if (next == tail) {
        return false;
    }
    r->slots[head].len = (uint16_t)len;
    memcpy(r->slots[head].data, data, len);
    atomic_store_explicit(&r->head, next, memory_order_release);
    return true;
}

static bool frame_ring_pop(Xl1200SerialFrameRing *r, uint8_t *dst, size_t cap, size_t *out_len) {
    if (!r || !dst || !out_len) {
        return false;
    }
    uint32_t tail = (uint32_t)atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t head = (uint32_t)atomic_load_explicit(&r->head, memory_order_acquire);
    if (tail == head) {
        return false;
    }
    size_t len = (size_t)r->slots[tail].len;
    size_t take = (len <= cap) ? len : cap;
    if (take > 0U) {
        memcpy(dst, r->slots[tail].data, take);
    }
    *out_len = take;
    atomic_store_explicit(&r->tail, (tail + 1U) & XL1200_SERIAL_FRAME_MASK, memory_order_release);
    return true;
}

/* -------------------------------------------------------------------------- *
 * Portable Non-Blocking UDP Helpers (HDLC-UDP Backend)                       *
 * -------------------------------------------------------------------------- */

static void serial_udp_ensure_init(void) {
#ifdef _WIN32
    static bool wsa_done = false;
    if (!wsa_done) {
        WSADATA wsa;
        (void)WSAStartup(MAKEWORD(2, 2), &wsa);
        wsa_done = true;
    }
#endif
}

static void serial_udp_close(intptr_t *sock_slot) {
    if (!sock_slot || *sock_slot == EMU_IPC_HANDLE_INVALID) {
        return;
    }
#ifdef _WIN32
    (void)closesocket((SOCKET)(*sock_slot));
#else
    (void)close((int)(*sock_slot));
#endif
    *sock_slot = EMU_IPC_HANDLE_INVALID;
}

static bool serial_udp_set_nonblock(SerialUdpSock s) {
#ifdef _WIN32
    u_long nb = 1UL;
    return ioctlsocket(s, FIONBIO, &nb) == 0;
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl < 0) {
        return false;
    }
    return fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0;
#endif
}

static bool parse_host_port_str(const char *spec, char *host_out, size_t host_cap,
                                char *port_out, size_t port_cap) {
    if (!spec || spec[0] == '\0') {
        return false;
    }
    if (spec[0] == '[') {
        const char *rb = strchr(spec + 1, ']');
        if (!rb || rb[1] != ':' || rb[2] == '\0') {
            return false;
        }
        size_t hlen = (size_t)(rb - (spec + 1));
        if (hlen >= host_cap) {
            return false;
        }
        memcpy(host_out, spec + 1, hlen);
        host_out[hlen] = '\0';
        copy_str(port_out, port_cap, rb + 2);
        return true;
    }
    const char *colon = strrchr(spec, ':');
    if (!colon) {
        /* Bare port number -> wildcard bind */
        copy_str(host_out, host_cap, "0.0.0.0");
        copy_str(port_out, port_cap, spec);
        return true;
    }
    if (colon[1] == '\0') {
        return false;
    }
    size_t hlen = (size_t)(colon - spec);
    if (hlen == 0U) {
        copy_str(host_out, host_cap, "0.0.0.0");
    } else {
        if (hlen >= host_cap) {
            return false;
        }
        memcpy(host_out, spec, hlen);
        host_out[hlen] = '\0';
    }
    copy_str(port_out, port_cap, colon + 1);
    return true;
}

/*
 * Parse hdlc-udp spec "<local>:<remote>" or "<local>,<remote>":
 *   - "5501:127.0.0.1:5502"
 *   - "0:127.0.0.1:5502"
 *   - "127.0.0.1:5501:127.0.0.1:5502"
 *   - "127.0.0.1:5501,127.0.0.1:5502"
 */
static bool split_udp_local_remote(const char *arg,
                                   char *local_out, size_t local_cap,
                                   char *remote_out, size_t remote_cap) {
    if (!arg || arg[0] == '\0') {
        return false;
    }
    const char *comma = strchr(arg, ',');
    if (comma) {
        size_t llen = (size_t)(comma - arg);
        if (llen == 0U || llen >= local_cap || comma[1] == '\0') {
            return false;
        }
        memcpy(local_out, arg, llen);
        local_out[llen] = '\0';
        copy_str(remote_out, remote_cap, comma + 1);
        return true;
    }

    /* Count colons outside brackets */
    int bracket = 0;
    const char *colons[4] = { NULL, NULL, NULL, NULL };
    int n_colons = 0;
    for (const char *p = arg; *p != '\0'; p++) {
        if (*p == '[') {
            bracket++;
        } else if (*p == ']' && bracket > 0) {
            bracket--;
        } else if (*p == ':' && bracket == 0 && n_colons < 4) {
            colons[n_colons++] = p;
        }
    }

    const char *split = NULL;
    if (n_colons == 2) {
        /* <local_port>:<remote_host>:<remote_port> */
        split = colons[0];
    } else if (n_colons == 3) {
        /* <local_host>:<local_port>:<remote_host>:<remote_port> */
        split = colons[1];
    } else {
        return false;
    }

    size_t llen = (size_t)(split - arg);
    if (llen == 0U || llen >= local_cap || split[1] == '\0') {
        return false;
    }
    memcpy(local_out, arg, llen);
    local_out[llen] = '\0';
    copy_str(remote_out, remote_cap, split + 1);
    return true;
}

static bool serial_udp_open(Xl1200SerialHdlcState *h, const char *spec_arg,
                            uint16_t *out_bound_port, char *err_buf, size_t err_cap) {
    char local_str[128], remote_str[128];
    if (!split_udp_local_remote(spec_arg, local_str, sizeof(local_str),
                                remote_str, sizeof(remote_str))) {
        set_err(err_buf, err_cap, "hdlc-udp requires <local_port:remote_host:remote_port>");
        return false;
    }

    char lhost[96], lport[32], rhost[96], rport[32];
    if (!parse_host_port_str(local_str, lhost, sizeof(lhost), lport, sizeof(lport)) ||
        !parse_host_port_str(remote_str, rhost, sizeof(rhost), rport, sizeof(rport))) {
        set_err(err_buf, err_cap, "invalid hdlc-udp address syntax");
        return false;
    }

    serial_udp_ensure_init();

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    struct addrinfo *rai = NULL;
    if (getaddrinfo(rhost, rport, &hints, &rai) != 0 || !rai) {
        set_err(err_buf, err_cap, "cannot resolve hdlc-udp remote '%s'", remote_str);
        return false;
    }

    hints.ai_family = rai->ai_family;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo *lai = NULL;
    if (getaddrinfo(lhost, lport, &hints, &lai) != 0 || !lai) {
        freeaddrinfo(rai);
        set_err(err_buf, err_cap, "cannot resolve hdlc-udp local '%s'", local_str);
        return false;
    }

    SerialUdpSock s = socket(lai->ai_family, lai->ai_socktype, lai->ai_protocol);
    if (s == SERIAL_UDP_INVALID) {
        freeaddrinfo(lai);
        freeaddrinfo(rai);
        set_err(err_buf, err_cap, "cannot create hdlc-udp socket");
        return false;
    }

    int reuse = 1;
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, (socklen_t)sizeof(reuse));
    if (bind(s, lai->ai_addr, (socklen_t)lai->ai_addrlen) != 0) {
        freeaddrinfo(lai);
        freeaddrinfo(rai);
#ifdef _WIN32
        (void)closesocket(s);
#else
        (void)close(s);
#endif
        set_err(err_buf, err_cap, "cannot bind hdlc-udp local '%s'", local_str);
        return false;
    }

    (void)serial_udp_set_nonblock(s);

    uint16_t bound_port = 0U;
    struct sockaddr_storage bound_sa;
    socklen_t bound_len = (socklen_t)sizeof(bound_sa);
    if (getsockname(s, (struct sockaddr *)&bound_sa, &bound_len) == 0) {
        if (bound_sa.ss_family == AF_INET) {
            bound_port = ntohs(((const struct sockaddr_in *)&bound_sa)->sin_port);
        } else if (bound_sa.ss_family == AF_INET6) {
            bound_port = ntohs(((const struct sockaddr_in6 *)&bound_sa)->sin6_port);
        }
    }

    h->udp_sock = (intptr_t)s;
    memset(&h->udp_remote, 0, sizeof(h->udp_remote));
    if (rai->ai_addrlen <= sizeof(h->udp_remote)) {
        memcpy(&h->udp_remote, rai->ai_addr, rai->ai_addrlen);
        h->udp_remote_len = (int)rai->ai_addrlen;
        h->udp_has_remote = true;
    } else {
        h->udp_has_remote = false;
    }
    if (out_bound_port) {
        *out_bound_port = bound_port;
    }

    freeaddrinfo(lai);
    freeaddrinfo(rai);
    return true;
}

/* -------------------------------------------------------------------------- *
 * Channel Lifecycle & Transport Helpers (Main Thread Only)                   *
 * -------------------------------------------------------------------------- */

static bool channel_ensure_hdlc(Xl1200SerialChannel *c) {
    if (c->hdlc == NULL) {
        c->hdlc = (Xl1200SerialHdlcState *)calloc(1U, sizeof(Xl1200SerialHdlcState));
        if (c->hdlc == NULL) {
            return false;
        }
        c->hdlc->udp_sock = EMU_IPC_HANDLE_INVALID;
    }
    frame_ring_reset(&c->hdlc->tx_frames);
    frame_ring_reset(&c->hdlc->rx_frames);
    c->hdlc->wire_tx_len = 0U;
    c->hdlc->wire_tx_pos = 0U;
    c->hdlc->wire_rx_pos = 0U;
    c->hdlc->wire_rx_expected = 0U;
    return true;
}

static void channel_init_defaults(Xl1200SerialChannel *c) {
    memset(c, 0, sizeof(*c));
    c->mode = SERIAL_MODE_NONE;
    copy_str(c->spec, sizeof(c->spec), "none");
    emu_ipc_tcp_listener_init(&c->tcp_listener);
    emu_ipc_local_server_init(&c->local_server);
    emu_ipc_endpoint_init(&c->peer);
    atomic_store_explicit(&c->modem_bits, 0U, memory_order_relaxed);
    atomic_store_explicit(&c->dtr_rts, 0U, memory_order_relaxed);
    atomic_store_explicit(&c->pending_baud, 0U, memory_order_relaxed);
    atomic_store_explicit(&c->pending_line_cfg, 0U, memory_order_relaxed);
    atomic_store_explicit(&c->line_params_dirty, false, memory_order_relaxed);
    atomic_store_explicit(&c->break_pending, false, memory_order_relaxed);
    atomic_store_explicit(&c->active, false, memory_order_relaxed);
    c->dev_handle = EMU_IPC_HANDLE_INVALID;
    c->applied_dtr_rts = 0xFFU;
    ring_reset(&c->tx_ring);
    ring_reset(&c->rx_ring);
    c->hdlc = NULL;
}

static void serial_dev_close(Xl1200SerialChannel *c) {
    if (!c) {
        return;
    }
    if (c->dev_handle != EMU_IPC_HANDLE_INVALID) {
#ifdef _WIN32
        CloseHandle((HANDLE)c->dev_handle);
#else
        (void)close((int)c->dev_handle);
#endif
        c->dev_handle = EMU_IPC_HANDLE_INVALID;
    }
#ifndef _WIN32
    if (c->pty_link_path[0] != '\0') {
        (void)unlink(c->pty_link_path);
        c->pty_link_path[0] = '\0';
    }
#endif
    c->pty_slave_path[0] = '\0';
    c->applied_dtr_rts = 0xFFU;
}

static bool serial_dev_apply_params(Xl1200SerialChannel *c,
                                    const Xl1200SerialLineParams *lp) {
    if (!c || !lp || c->dev_handle == EMU_IPC_HANDLE_INVALID || c->mode != SERIAL_MODE_DEVICE) {
        return false;
    }
#ifdef _WIN32
    HANDLE h = (HANDLE)c->dev_handle;
    DCB dcb;
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = (DWORD)sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        return false;
    }
    dcb.fBinary = TRUE;
    if (lp->baud > 0U) {
        dcb.BaudRate = (DWORD)lp->baud;
    }
    dcb.ByteSize = (lp->data_bits >= 5U && lp->data_bits <= 8U) ? lp->data_bits : 8U;
    switch (lp->parity) {
    case XL1200_SERIAL_PARITY_EVEN:  dcb.fParity = TRUE;  dcb.Parity = EVENPARITY;  break;
    case XL1200_SERIAL_PARITY_ODD:   dcb.fParity = TRUE;  dcb.Parity = ODDPARITY;   break;
    case XL1200_SERIAL_PARITY_MARK:  dcb.fParity = TRUE;  dcb.Parity = MARKPARITY;  break;
    case XL1200_SERIAL_PARITY_SPACE: dcb.fParity = TRUE;  dcb.Parity = SPACEPARITY; break;
    default:                         dcb.fParity = FALSE; dcb.Parity = NOPARITY;    break;
    }
    if (lp->stop_bits_x2 >= 4U) {
        dcb.StopBits = TWOSTOPBITS;
    } else if (lp->stop_bits_x2 == 3U) {
        dcb.StopBits = ONE5STOPBITS;
    } else {
        dcb.StopBits = ONESTOPBIT;
    }
    dcb.fOutxCtsFlow = lp->rts_cts ? TRUE : FALSE;
    dcb.fRtsControl  = lp->rts_cts ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    dcb.fOutX = FALSE;
    dcb.fInX  = FALSE;
    return SetCommState(h, &dcb) != FALSE;
#else
    int fd = (int)c->dev_handle;
    struct termios tio;
    if (tcgetattr(fd, &tio) != 0) {
        return false;
    }
    tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    tio.c_oflag &= (tcflag_t)~OPOST;
    tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB | PARODD | CSTOPB);
    tio.c_cflag |= (CREAD | CLOCAL);
    switch (lp->data_bits) {
    case 5U: tio.c_cflag |= CS5; break;
    case 6U: tio.c_cflag |= CS6; break;
    case 7U: tio.c_cflag |= CS7; break;
    default: tio.c_cflag |= CS8; break;
    }
    if (lp->parity == XL1200_SERIAL_PARITY_EVEN) {
        tio.c_cflag |= PARENB;
    } else if (lp->parity == XL1200_SERIAL_PARITY_ODD) {
        tio.c_cflag |= (PARENB | PARODD);
    }
    if (lp->stop_bits_x2 >= 4U) {
        tio.c_cflag |= CSTOPB;
    }
#ifdef CRTSCTS
    if (lp->rts_cts) {
        tio.c_cflag |= CRTSCTS;
    } else {
        tio.c_cflag &= (tcflag_t)~CRTSCTS;
    }
#endif
    speed_t spd = B9600;
    bool have_spd = true;
    switch (lp->baud) {
    case 50U:    spd = B50;    break;
    case 75U:    spd = B75;    break;
    case 110U:   spd = B110;   break;
    case 134U:   spd = B134;   break;
    case 150U:   spd = B150;   break;
    case 200U:   spd = B200;   break;
    case 300U:   spd = B300;   break;
    case 600U:   spd = B600;   break;
    case 1200U:  spd = B1200;  break;
    case 1800U:  spd = B1800;  break;
    case 2400U:  spd = B2400;  break;
    case 4800U:  spd = B4800;  break;
    case 9600U:  spd = B9600;  break;
    case 19200U: spd = B19200; break;
    case 38400U: spd = B38400; break;
#ifdef B57600
    case 57600U: spd = B57600; break;
#endif
#ifdef B115200
    case 115200U: spd = B115200; break;
#endif
    default:     have_spd = false; break;
    }
    if (have_spd) {
        (void)cfsetispeed(&tio, spd);
        (void)cfsetospeed(&tio, spd);
    }
    tio.c_cc[VMIN]  = 0;
    tio.c_cc[VTIME] = 0;
    return tcsetattr(fd, TCSANOW, &tio) == 0;
#endif
}

static bool serial_parse_dev_spec(const char *arg,
                                  char *path_out, size_t path_cap,
                                  Xl1200SerialLineParams *lp_out) {
    memset(lp_out, 0, sizeof(*lp_out));
    lp_out->baud = 9600U;
    lp_out->data_bits = 8U;
    lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_NONE;
    lp_out->stop_bits_x2 = 2U;
    lp_out->proto = (uint8_t)XL1200_SERIAL_PROTO_ASYNC;

    if (!arg || arg[0] == '\0') {
        return false;
    }
    const char *c1 = strchr(arg, ',');
    if (!c1) {
        copy_str(path_out, path_cap, arg);
        return path_out[0] != '\0';
    }
    size_t plen = (size_t)(c1 - arg);
    if (plen == 0U || plen >= path_cap) {
        return false;
    }
    memcpy(path_out, arg, plen);
    path_out[plen] = '\0';

    const char *p = c1 + 1;
    if (*p != '\0') {
        char *endp = NULL;
        unsigned long b = strtoul(p, &endp, 10);
        if (endp != p && b >= 50UL && b <= 115200UL) {
            lp_out->baud = (uint32_t)b;
            p = endp;
            if (*p == ',') {
                p++;
            }
        }
    }
    if (p[0] >= '5' && p[0] <= '8') {
        lp_out->data_bits = (uint8_t)(p[0] - '0');
        char par = (char)toupper((unsigned char)p[1]);
        if (par == 'E') lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_EVEN;
        else if (par == 'O') lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_ODD;
        else if (par == 'M') lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_MARK;
        else if (par == 'S') lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_SPACE;
        else lp_out->parity = (uint8_t)XL1200_SERIAL_PARITY_NONE;
        if (p[1] != '\0' && p[2] == '2') {
            lp_out->stop_bits_x2 = 4U;
        }
    }
    return true;
}

static bool serial_dev_open(Xl1200SerialChannel *c, const char *arg,
                            char *err_buf, size_t err_cap) {
    char dev_path[256];
    Xl1200SerialLineParams lp;
    if (!serial_parse_dev_spec(arg, dev_path, sizeof(dev_path), &lp)) {
        set_err(err_buf, err_cap, "dev requires <path>[,<baud>[,<8N1>]]");
        return false;
    }
#ifdef _WIN32
    char win_path[280];
    if (strncmp(dev_path, "\\\\.\\", 4U) == 0) {
        copy_str(win_path, sizeof(win_path), dev_path);
    } else {
        snprintf(win_path, sizeof(win_path), "\\\\.\\%s", dev_path);
    }
    HANDLE h = CreateFileA(win_path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        set_err(err_buf, err_cap, "cannot open COM port '%s' (err %lu)",
                dev_path, (unsigned long)GetLastError());
        return false;
    }
    COMMTIMEOUTS to;
    memset(&to, 0, sizeof(to));
    to.ReadIntervalTimeout = MAXDWORD;
    (void)SetCommTimeouts(h, &to);
    c->dev_handle = (intptr_t)h;
#else
    int fd = open(dev_path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        set_err(err_buf, err_cap, "cannot open serial device '%s': %s",
                dev_path, strerror(errno));
        return false;
    }
    c->dev_handle = (intptr_t)fd;
#endif
    c->mode = SERIAL_MODE_DEVICE;
    c->line_params = lp;
    c->has_line_params = true;
    (void)serial_dev_apply_params(c, &lp);
    copy_str(c->target, sizeof(c->target), dev_path);
    return true;
}

static bool serial_pty_open(Xl1200SerialChannel *c, const char *link_arg,
                            char *err_buf, size_t err_cap) {
#ifdef _WIN32
    (void)c;
    (void)link_arg;
    set_err(err_buf, err_cap, "pty: backend is only supported on POSIX (Linux/macOS)");
    return false;
#else
    int mfd = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (mfd < 0) {
        set_err(err_buf, err_cap, "posix_openpt failed: %s", strerror(errno));
        return false;
    }
    if (grantpt(mfd) != 0 || unlockpt(mfd) != 0) {
        int e = errno;
        (void)close(mfd);
        set_err(err_buf, err_cap, "grantpt/unlockpt failed: %s", strerror(e));
        return false;
    }
    const char *sname = ptsname(mfd);
    if (!sname || sname[0] == '\0') {
        (void)close(mfd);
        set_err(err_buf, err_cap, "ptsname failed");
        return false;
    }
    /* Configure slave side raw so host echo/CR-LF translation never corrupts data */
    int sfd = open(sname, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (sfd >= 0) {
        struct termios tio;
        if (tcgetattr(sfd, &tio) == 0) {
            tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
            tio.c_oflag &= (tcflag_t)~OPOST;
            tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
            tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB);
            tio.c_cflag |= (CS8 | CREAD | CLOCAL);
            (void)tcsetattr(sfd, TCSANOW, &tio);
        }
        (void)close(sfd);
    }
    c->dev_handle = (intptr_t)mfd;
    copy_str(c->pty_slave_path, sizeof(c->pty_slave_path), sname);
    c->pty_link_path[0] = '\0';
    if (link_arg && link_arg[0] != '\0') {
        (void)unlink(link_arg);
        if (symlink(sname, link_arg) == 0) {
            copy_str(c->pty_link_path, sizeof(c->pty_link_path), link_arg);
        }
    }
    copy_str(c->target, sizeof(c->target), sname);
    return true;
#endif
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
    serial_dev_close(c);
    if (c->hdlc != NULL) {
        serial_udp_close(&c->hdlc->udp_sock);
        c->hdlc->udp_has_remote = false;
        c->hdlc->wire_tx_len = 0U;
        c->hdlc->wire_tx_pos = 0U;
        c->hdlc->wire_rx_pos = 0U;
        c->hdlc->wire_rx_expected = 0U;
        frame_ring_reset(&c->hdlc->tx_frames);
        frame_ring_reset(&c->hdlc->rx_frames);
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

/* -------------------------------------------------------------------------- *
 * HDLC 2-Byte BE Length-Prefixed Framing Over TCP / UDP                      *
 * -------------------------------------------------------------------------- */

static void channel_hdlc_tcp_disconnect(Xl1200SerialChannel *c) {
    emu_ipc_endpoint_close(&c->peer);
    c->connected = false;
    atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
    if (c->hdlc != NULL) {
        c->hdlc->wire_tx_len = 0U;
        c->hdlc->wire_tx_pos = 0U;
        c->hdlc->wire_rx_pos = 0U;
        c->hdlc->wire_rx_expected = 0U;
    }
}

static void channel_hdlc_drain_tx_tcp(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    Xl1200SerialHdlcState *h = c->hdlc;
    if (!h) {
        return;
    }
    for (uint32_t iter = 0U; iter < XL1200_SERIAL_FRAME_SLOTS && c->connected; iter++) {
        if (h->wire_tx_pos >= h->wire_tx_len) {
            size_t flen = 0U;
            if (!frame_ring_pop(&h->tx_frames, h->wire_tx + 2U, XL1200_SERIAL_HDLC_MAX_FRAME, &flen)) {
                break;
            }
            if (flen == 0U || flen > XL1200_SERIAL_HDLC_MAX_FRAME) {
                continue;
            }
            h->wire_tx[0] = (uint8_t)((flen >> 8) & 0xFFU);
            h->wire_tx[1] = (uint8_t)(flen & 0xFFU);
            h->wire_tx_len = 2U + flen;
            h->wire_tx_pos = 0U;
            serial_host_emit_tap(sh, ch, true, h->wire_tx + 2U, flen);
            c->tx_frames++;
            c->tx_bytes += (uint64_t)flen;
        }

        size_t rem = h->wire_tx_len - h->wire_tx_pos;
        int64_t nw = emu_ipc_write_nonblock(&c->peer, h->wire_tx + h->wire_tx_pos, rem);
        if (nw > 0) {
            h->wire_tx_pos += (size_t)nw;
            if (h->wire_tx_pos < h->wire_tx_len) {
                break;
            }
        } else if (nw == 0) {
            break;
        } else {
            channel_hdlc_tcp_disconnect(c);
            break;
        }
    }
}

static void channel_hdlc_fill_rx_tcp(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    Xl1200SerialHdlcState *h = c->hdlc;
    if (!h) {
        return;
    }
    for (uint32_t iter = 0U; iter < 16U && c->connected; iter++) {
        size_t need = (h->wire_rx_expected == 0U)
                          ? (2U - h->wire_rx_pos)
                          : ((2U + h->wire_rx_expected) - h->wire_rx_pos);
        if (need == 0U) {
            break;
        }
        int64_t nr = emu_ipc_read_nonblock(&c->peer, h->wire_rx + h->wire_rx_pos, need);
        if (nr > 0) {
            h->wire_rx_pos += (size_t)nr;
            if (h->wire_rx_expected == 0U && h->wire_rx_pos >= 2U) {
                size_t flen = ((size_t)h->wire_rx[0] << 8) | (size_t)h->wire_rx[1];
                if (flen == 0U || flen > XL1200_SERIAL_HDLC_MAX_FRAME) {
                    set_err(c->last_error, sizeof(c->last_error), "invalid HDLC frame length");
                    channel_hdlc_tcp_disconnect(c);
                    break;
                }
                h->wire_rx_expected = flen;
            }
            if (h->wire_rx_expected > 0U && h->wire_rx_pos >= (2U + h->wire_rx_expected)) {
                size_t flen = h->wire_rx_expected;
                (void)frame_ring_push(&h->rx_frames, h->wire_rx + 2U, flen);
                serial_host_emit_tap(sh, ch, false, h->wire_rx + 2U, flen);
                c->rx_frames++;
                c->rx_bytes += (uint64_t)flen;
                h->wire_rx_pos = 0U;
                h->wire_rx_expected = 0U;
            }
        } else if (nr == 0) {
            break;
        } else {
            channel_hdlc_tcp_disconnect(c);
            break;
        }
    }
}

static void channel_hdlc_poll_udp(Xl1200SerialHost *sh, uint8_t ch, Xl1200SerialChannel *c) {
    Xl1200SerialHdlcState *h = c->hdlc;
    if (!h || h->udp_sock == EMU_IPC_HANDLE_INVALID) {
        return;
    }
    SerialUdpSock s = (SerialUdpSock)h->udp_sock;

    /* Drain TX frames as 2-byte BE length-prefixed datagrams */
    if (h->udp_has_remote) {
        for (uint32_t iter = 0U; iter < XL1200_SERIAL_FRAME_SLOTS; iter++) {
            size_t flen = 0U;
            if (!frame_ring_pop(&h->tx_frames, h->wire_tx + 2U, XL1200_SERIAL_HDLC_MAX_FRAME, &flen)) {
                break;
            }
            if (flen == 0U || flen > XL1200_SERIAL_HDLC_MAX_FRAME) {
                continue;
            }
            h->wire_tx[0] = (uint8_t)((flen >> 8) & 0xFFU);
            h->wire_tx[1] = (uint8_t)(flen & 0xFFU);
            (void)sendto(s, (const char *)h->wire_tx, (int)(2U + flen), 0,
                         (const struct sockaddr *)&h->udp_remote, (socklen_t)h->udp_remote_len);
            serial_host_emit_tap(sh, ch, true, h->wire_tx + 2U, flen);
            c->tx_frames++;
            c->tx_bytes += (uint64_t)flen;
        }
    }

    /* Drain incoming UDP datagrams into RX frame ring */
    for (uint32_t iter = 0U; iter < XL1200_SERIAL_FRAME_SLOTS; iter++) {
        struct sockaddr_storage from;
        socklen_t from_len = (socklen_t)sizeof(from);
        int nr = (int)recvfrom(s, (char *)h->wire_rx, (int)sizeof(h->wire_rx), 0,
                               (struct sockaddr *)&from, &from_len);
        if (nr <= 0) {
            break;
        }
        if (nr >= 3) {
            size_t flen = ((size_t)h->wire_rx[0] << 8) | (size_t)h->wire_rx[1];
            if (flen >= 1U && flen <= XL1200_SERIAL_HDLC_MAX_FRAME &&
                (size_t)nr >= (2U + flen)) {
                (void)frame_ring_push(&h->rx_frames, h->wire_rx + 2U, flen);
                serial_host_emit_tap(sh, ch, false, h->wire_rx + 2U, flen);
                c->rx_frames++;
                c->rx_bytes += (uint64_t)flen;
            }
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

    case SERIAL_MODE_HDLC_TCP_LISTEN:
        if (!c->connected && c->tcp_listener.active) {
            EmuEndpoint accepted;
            emu_ipc_endpoint_init(&accepted);
            int rc = emu_ipc_tcp_listener_accept(&c->tcp_listener, &accepted);
            if (rc == 1) {
                c->peer = accepted;
                c->connected = true;
                c->last_error[0] = '\0';
                if (c->hdlc != NULL) {
                    c->hdlc->wire_tx_len = 0U;
                    c->hdlc->wire_tx_pos = 0U;
                    c->hdlc->wire_rx_pos = 0U;
                    c->hdlc->wire_rx_expected = 0U;
                }
                atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                      memory_order_release);
            }
        }
        if (c->connected) {
            channel_hdlc_drain_tx_tcp(sh, ch, c);
            if (c->connected) {
                channel_hdlc_fill_rx_tcp(sh, ch, c);
            }
        }
        return;

    case SERIAL_MODE_HDLC_TCP_CONNECT:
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
                    if (c->hdlc != NULL) {
                        c->hdlc->wire_tx_len = 0U;
                        c->hdlc->wire_tx_pos = 0U;
                        c->hdlc->wire_rx_pos = 0U;
                        c->hdlc->wire_rx_expected = 0U;
                    }
                    atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE,
                                          memory_order_release);
                } else {
                    copy_str(c->last_error, sizeof(c->last_error), err);
                }
            }
        }
        if (c->connected) {
            channel_hdlc_drain_tx_tcp(sh, ch, c);
            if (c->connected) {
                channel_hdlc_fill_rx_tcp(sh, ch, c);
            }
        }
        return;

    case SERIAL_MODE_HDLC_UDP:
        channel_hdlc_poll_udp(sh, ch, c);
        return;

    case SERIAL_MODE_DEVICE:
    case SERIAL_MODE_PTY: {
        if (c->dev_handle == EMU_IPC_HANDLE_INVALID) {
            return;
        }
        if (c->mode == SERIAL_MODE_DEVICE) {
            if (atomic_exchange_explicit(&c->line_params_dirty, false, memory_order_acq_rel)) {
                uint32_t baud = (uint32_t)atomic_load_explicit(&c->pending_baud, memory_order_acquire);
                uint32_t cfg  = (uint32_t)atomic_load_explicit(&c->pending_line_cfg, memory_order_acquire);
                if ((cfg & UINT32_C(0x80000000)) != 0U) {
                    Xl1200SerialLineParams lp;
                    memset(&lp, 0, sizeof(lp));
                    lp.baud         = baud;
                    lp.data_bits    = (uint8_t)(cfg & 0x0FU);
                    lp.parity       = (uint8_t)((cfg >> 4) & 0x0FU);
                    lp.stop_bits_x2 = (uint8_t)((cfg >> 8) & 0x0FU);
                    lp.proto        = (uint8_t)((cfg >> 12) & 0x0FU);
                    lp.rts_cts      = ((cfg >> 16) & 1U) != 0U;
                    c->line_params = lp;
                    c->has_line_params = true;
                    (void)serial_dev_apply_params(c, &lp);
                }
            }
            uint8_t dr = (uint8_t)atomic_load_explicit(&c->dtr_rts, memory_order_acquire);
            if (dr != c->applied_dtr_rts) {
                c->applied_dtr_rts = dr;
#ifdef _WIN32
                HANDLE h = (HANDLE)c->dev_handle;
                (void)EscapeCommFunction(h, (dr & 0x01U) ? SETDTR : CLRDTR);
                (void)EscapeCommFunction(h, (dr & 0x02U) ? SETRTS : CLRRTS);
#elif defined(TIOCMGET) && defined(TIOCMSET)
                int m = 0;
                if (ioctl((int)c->dev_handle, TIOCMGET, &m) == 0) {
                    if (dr & 0x01U) m |= TIOCM_DTR; else m &= ~TIOCM_DTR;
                    if (dr & 0x02U) m |= TIOCM_RTS; else m &= ~TIOCM_RTS;
                    (void)ioctl((int)c->dev_handle, TIOCMSET, &m);
                }
#endif
            }
            if (atomic_exchange_explicit(&c->break_pending, false, memory_order_acq_rel)) {
#ifdef _WIN32
                HANDLE h = (HANDLE)c->dev_handle;
                (void)SetCommBreak(h);
                Sleep(50);
                (void)ClearCommBreak(h);
#else
                (void)tcsendbreak((int)c->dev_handle, 0);
#endif
            }
            uint8_t mb = 0U;
#ifdef _WIN32
            DWORD mst = 0;
            if (GetCommModemStatus((HANDLE)c->dev_handle, &mst)) {
                if (mst & MS_RLSD_ON) mb |= XL1200_SERIAL_MODEM_DCD;
                if (mst & MS_CTS_ON)  mb |= XL1200_SERIAL_MODEM_CTS;
                if (mst & MS_DSR_ON)  mb |= XL1200_SERIAL_MODEM_DSR;
                if (mst & MS_RING_ON) mb |= XL1200_SERIAL_MODEM_RI;
            }
#elif defined(TIOCMGET)
            int m = 0;
            if (ioctl((int)c->dev_handle, TIOCMGET, &m) == 0) {
                if (m & TIOCM_CD)  mb |= XL1200_SERIAL_MODEM_DCD;
                if (m & TIOCM_CTS) mb |= XL1200_SERIAL_MODEM_CTS;
                if (m & TIOCM_DSR) mb |= XL1200_SERIAL_MODEM_DSR;
                if (m & TIOCM_RNG) mb |= XL1200_SERIAL_MODEM_RI;
            } else {
                mb = XL1200_SERIAL_MODEM_ONLINE;
            }
#else
            mb = XL1200_SERIAL_MODEM_ONLINE;
#endif
            atomic_store_explicit(&c->modem_bits, mb, memory_order_release);
        }
        uint8_t tx_buf[512];
        size_t n_tx = 0U;
        while (n_tx < sizeof(tx_buf)) {
            uint8_t b = 0U;
            if (!ring_pop(&c->tx_ring, &b)) {
                break;
            }
            tx_buf[n_tx++] = b;
        }
        if (n_tx > 0U) {
            c->tx_bytes += (uint64_t)n_tx;
            serial_host_emit_tap(sh, ch, true, tx_buf, n_tx);
#ifdef _WIN32
            DWORD written = 0;
            (void)WriteFile((HANDLE)c->dev_handle, tx_buf, (DWORD)n_tx, &written, NULL);
#else
            ssize_t wr = write((int)c->dev_handle, tx_buf, n_tx);
            (void)wr;
#endif
        }
        uint32_t free_sp = ring_free_space(&c->rx_ring);
        if (free_sp > 0U) {
            uint8_t rx_buf[512];
            size_t want = (free_sp < sizeof(rx_buf)) ? (size_t)free_sp : sizeof(rx_buf);
            size_t got = 0U;
#ifdef _WIN32
            DWORD nread = 0;
            if (ReadFile((HANDLE)c->dev_handle, rx_buf, (DWORD)want, &nread, NULL) && nread > 0U) {
                got = (size_t)nread;
            }
#else
            ssize_t rd = read((int)c->dev_handle, rx_buf, want);
            if (rd > 0) {
                got = (size_t)rd;
            }
#endif
            if (got > 0U) {
                for (size_t i = 0U; i < got; i++) {
                    (void)ring_push(&c->rx_ring, rx_buf[i]);
                }
                c->rx_bytes += (uint64_t)got;
                serial_host_emit_tap(sh, ch, false, rx_buf, got);
            }
        }
        return;
    }
    }
}

static void serial_cb_on_line_params(void *ctx, uint8_t ch, const Xl1200SerialLineParams *params) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || !params || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    uint32_t packed = ((uint32_t)(params->data_bits & 0x0FU)) |
                      (((uint32_t)(params->parity & 0x0FU)) << 4) |
                      (((uint32_t)(params->stop_bits_x2 & 0x0FU)) << 8) |
                      (((uint32_t)(params->proto & 0x0FU)) << 12) |
                      ((params->rts_cts ? 1U : 0U) << 16) |
                      UINT32_C(0x80000000);
    atomic_store_explicit(&c->pending_baud, params->baud, memory_order_relaxed);
    atomic_store_explicit(&c->pending_line_cfg, packed, memory_order_release);
    atomic_store_explicit(&c->line_params_dirty, true, memory_order_release);
}

static void serial_cb_send_break(void *ctx, uint8_t ch) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    atomic_store_explicit(&sh->ch[ch].break_pending, true, memory_order_release);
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

static void serial_cb_set_modem_ctrl(void *ctx, uint8_t ch, bool dtr, bool rts) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    uint8_t bits = (uint8_t)((dtr ? 0x01U : 0x00U) | (rts ? 0x02U : 0x00U));
    atomic_store_explicit(&sh->ch[ch].dtr_rts, bits, memory_order_release);
}

static void serial_cb_tx_frame(void *ctx, uint8_t ch, const uint8_t *frame, size_t len) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS || !frame || len == 0U) {
        return;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (!atomic_load_explicit(&c->active, memory_order_acquire) || c->hdlc == NULL) {
        return;
    }
    (void)frame_ring_push(&c->hdlc->tx_frames, frame, len);
}

static bool serial_cb_rx_frame(void *ctx, uint8_t ch, uint8_t *dst, size_t cap, size_t *out_len) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)ctx;
    if (!sh || ch >= XL1200_SERIAL_NUM_CHANNELS || !dst || !out_len) {
        return false;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (!atomic_load_explicit(&c->active, memory_order_acquire) || c->hdlc == NULL) {
        return false;
    }
    return frame_ring_pop(&c->hdlc->rx_frames, dst, cap, out_len);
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
        free(sh->ch[i].hdlc);
        sh->ch[i].hdlc = NULL;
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
    c->tx_frames = 0U;
    c->rx_frames = 0U;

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

    if (strncmp(spec, "hdlc-tcp-listen:", 16U) == 0) {
        const char *addr = spec + 16U;
        if (addr[0] == '\0') {
            set_err(err_buf, err_cap, "hdlc-tcp-listen requires <[addr]:port>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        if (!channel_ensure_hdlc(c)) {
            set_err(err_buf, err_cap, "out of memory for HDLC channel");
            copy_str(c->last_error, sizeof(c->last_error), "out of memory");
            return false;
        }
        char ipc_err[128] = {0};
        if (!emu_ipc_tcp_listener_open(&c->tcp_listener, addr, ipc_err, sizeof(ipc_err))) {
            set_err(err_buf, err_cap, "serial hdlc-tcp-listen '%s': %s", addr,
                    ipc_err[0] ? ipc_err : "open failed");
            copy_str(c->last_error, sizeof(c->last_error),
                     ipc_err[0] ? ipc_err : "open failed");
            return false;
        }
        c->mode = SERIAL_MODE_HDLC_TCP_LISTEN;
        c->bound_port = emu_ipc_bound_port(&c->tcp_listener);
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), addr);
        atomic_store_explicit(&c->modem_bits, 0U, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "hdlc-tcp:", 9U) == 0) {
        const char *addr = spec + 9U;
        if (!validate_tcp_connect_spec(addr)) {
            set_err(err_buf, err_cap, "hdlc-tcp requires <host:port> or <[ipv6]:port>");
            copy_str(c->last_error, sizeof(c->last_error), err_buf);
            return false;
        }
        if (!channel_ensure_hdlc(c)) {
            set_err(err_buf, err_cap, "out of memory for HDLC channel");
            copy_str(c->last_error, sizeof(c->last_error), "out of memory");
            return false;
        }
        c->mode = SERIAL_MODE_HDLC_TCP_CONNECT;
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

    if (strncmp(spec, "hdlc-udp:", 9U) == 0) {
        const char *arg = spec + 9U;
        if (!channel_ensure_hdlc(c)) {
            set_err(err_buf, err_cap, "out of memory for HDLC channel");
            copy_str(c->last_error, sizeof(c->last_error), "out of memory");
            return false;
        }
        uint16_t bound_port = 0U;
        char udp_err[128] = {0};
        if (!serial_udp_open(c->hdlc, arg, &bound_port, udp_err, sizeof(udp_err))) {
            set_err(err_buf, err_cap, "serial hdlc-udp '%s': %s", arg,
                    udp_err[0] ? udp_err : "open failed");
            copy_str(c->last_error, sizeof(c->last_error),
                     udp_err[0] ? udp_err : "open failed");
            return false;
        }
        c->mode = SERIAL_MODE_HDLC_UDP;
        c->bound_port = bound_port;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), spec);
        copy_str(c->target, sizeof(c->target), arg);
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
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
        (void)channel_ensure_hdlc(c);
        c->mode = SERIAL_MODE_SCRIPT;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), "script");
        copy_str(c->target, sizeof(c->target), "script");
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "dev:", 4U) == 0) {
        const char *arg = spec + 4U;
        char derr[128] = {0};
        if (!serial_dev_open(c, arg, derr, sizeof(derr))) {
            set_err(err_buf, err_cap, "serial dev '%s': %s", arg,
                    derr[0] ? derr : "open failed");
            copy_str(c->last_error, sizeof(c->last_error),
                     derr[0] ? derr : "open failed");
            return false;
        }
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), spec);
        atomic_store_explicit(&c->modem_bits, XL1200_SERIAL_MODEM_ONLINE, memory_order_release);
        atomic_store_explicit(&c->active, true, memory_order_release);
        return true;
    }

    if (strncmp(spec, "pty:", 4U) == 0 || strcmp(spec, "pty") == 0) {
        const char *link_arg = (spec[3] == ':') ? (spec + 4U) : "";
        char perr[128] = {0};
        if (!serial_pty_open(c, link_arg, perr, sizeof(perr))) {
            set_err(err_buf, err_cap, "serial pty: %s", perr[0] ? perr : "open failed");
            copy_str(c->last_error, sizeof(c->last_error), perr[0] ? perr : "open failed");
            return false;
        }
        c->mode = SERIAL_MODE_PTY;
        c->connected = true;
        copy_str(c->spec, sizeof(c->spec), spec);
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
            "unknown serial backend '%s' (expected none, terminal, script, dev:<path>[,baud[,8N1]], "
            "pty:[link], tcp-listen:, tcp:, hdlc-tcp-listen:, hdlc-tcp:, hdlc-udp:, pipe:, or file:)",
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

void serial_host_fill_ext_callbacks(Xl1200SerialHost *sh, Xl1200SerialExtCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (!sh) {
        return;
    }
    out_cb->ctx            = sh;
    out_cb->set_modem_ctrl = serial_cb_set_modem_ctrl;
    out_cb->tx_frame       = serial_cb_tx_frame;
    out_cb->rx_frame       = serial_cb_rx_frame;
    out_cb->on_line_params = serial_cb_on_line_params;
    out_cb->send_break     = serial_cb_send_break;
}

void serial_host_set_modem_bits(Xl1200SerialHost *sh, uint8_t ch, uint8_t bits) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS) {
        return;
    }
    atomic_store_explicit(&sh->ch[ch].modem_bits, (uint8_t)(bits & 0x0FU), memory_order_release);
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

size_t serial_host_script_read_frame(Xl1200SerialHost *sh, uint8_t ch, uint8_t *dst, size_t cap) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS || !dst || cap == 0U) {
        return 0U;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (c->mode != SERIAL_MODE_SCRIPT || c->hdlc == NULL) {
        return 0U;
    }
    size_t flen = 0U;
    if (!frame_ring_pop(&c->hdlc->tx_frames, dst, cap, &flen)) {
        return 0U;
    }
    c->tx_frames++;
    c->tx_bytes += (uint64_t)flen;
    serial_host_emit_tap(sh, ch, true, dst, flen);
    return flen;
}

bool serial_host_script_write_frame(Xl1200SerialHost *sh, uint8_t ch,
                                    const uint8_t *src, size_t len) {
    if (!sh || !sh->initialized || ch >= XL1200_SERIAL_NUM_CHANNELS || !src || len == 0U) {
        return false;
    }
    Xl1200SerialChannel *c = &sh->ch[ch];
    if (c->mode != SERIAL_MODE_SCRIPT || c->hdlc == NULL) {
        return false;
    }
    if (!frame_ring_push(&c->hdlc->rx_frames, src, len)) {
        return false;
    }
    c->rx_frames++;
    c->rx_bytes += (uint64_t)len;
    serial_host_emit_tap(sh, ch, false, src, len);
    return true;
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
    uint8_t dtr_rts = (uint8_t)atomic_load_explicit(&c->dtr_rts, memory_order_acquire);
    out->mode        = c->mode;
    copy_str(out->spec, sizeof(out->spec), c->spec);
    out->connected   = c->connected;
    out->bound_port  = c->bound_port;
    out->dcd_cts_dsr = (uint8_t)atomic_load_explicit(&c->modem_bits, memory_order_acquire);
    out->dtr         = (dtr_rts & 0x01U) != 0U;
    out->rts         = (dtr_rts & 0x02U) != 0U;
    out->tx_bytes    = c->tx_bytes;
    out->rx_bytes    = c->rx_bytes;
    out->tx_frames   = c->tx_frames;
    out->rx_frames   = c->rx_frames;
    {
        uint32_t cfg = (uint32_t)atomic_load_explicit(&c->pending_line_cfg, memory_order_acquire);
        if ((cfg & UINT32_C(0x80000000)) != 0U) {
            out->line_params.baud         = (uint32_t)atomic_load_explicit(&c->pending_baud, memory_order_acquire);
            out->line_params.data_bits    = (uint8_t)(cfg & 0x0FU);
            out->line_params.parity       = (uint8_t)((cfg >> 4) & 0x0FU);
            out->line_params.stop_bits_x2 = (uint8_t)((cfg >> 8) & 0x0FU);
            out->line_params.proto        = (uint8_t)((cfg >> 12) & 0x0FU);
            out->line_params.rts_cts      = ((cfg >> 16) & 1U) != 0U;
            out->has_line_params          = true;
        } else if (c->has_line_params) {
            out->line_params     = c->line_params;
            out->has_line_params = true;
        }
    }
    copy_str(out->pty_path, sizeof(out->pty_path), c->pty_slave_path);
    copy_str(out->last_error, sizeof(out->last_error), c->last_error);
}
