/*
 * SPDX-License-Identifier: MIT
 *
 * emu_ipc.c — Portable Non-Blocking Local IPC & Dual-Stack TCP Byte Streams
 *
 * From-scratch C11 implementation shared by debug_ctl.c and serial_host.c:
 *   - POSIX  : AF_UNIX SOCK_STREAM (O_NONBLOCK | FD_CLOEXEC) + POSIX TCP
 *   - _WIN32 : Win32 PIPE_NOWAIT Named Pipes (\\.\pipe\...) + Winsock2 TCP
 */

#include "emu_os.h"
#include "emu_ipc.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <sys/un.h>
#  include <unistd.h>
#endif

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL 0
#endif

static void ipc_set_err(char *err_buf, size_t err_cap, const char *fmt, ...) {
    if (!err_buf || err_cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err_buf, err_cap, fmt, ap);
    va_end(ap);
}

#if defined(_WIN32)
static bool set_tcp_nonblock_nodelay(SOCKET s) {
    u_long nb = 1UL;
    if (ioctlsocket(s, (long)FIONBIO, &nb) != 0) {
        return false;
    }
    int one = 1;
    (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, (int)sizeof(one));
    return true;
}
#else
static bool set_fd_nonblock_cloexec(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        return false;
    }
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) {
        (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    }
#ifdef SO_NOSIGPIPE
    int nosig = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, (socklen_t)sizeof(nosig));
#endif
    return true;
}

static bool set_tcp_nonblock_nodelay(int fd) {
    if (!set_fd_nonblock_cloexec(fd)) {
        return false;
    }
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, (socklen_t)sizeof(one));
    return true;
}
#endif

/* ========================================================================== *
 * Endpoint Helpers                                                           *
 * ========================================================================== */

void emu_ipc_endpoint_init(EmuEndpoint *ep) {
    if (!ep) {
        return;
    }
    ep->kind = EMU_EP_NONE;
    ep->handle = EMU_IPC_HANDLE_INVALID;
}

bool emu_ipc_endpoint_is_open(const EmuEndpoint *ep) {
    return ep != NULL && ep->kind != EMU_EP_NONE && ep->handle != EMU_IPC_HANDLE_INVALID;
}

void emu_ipc_endpoint_close(EmuEndpoint *ep) {
    if (!ep) {
        return;
    }
    if (ep->handle != EMU_IPC_HANDLE_INVALID) {
#if defined(_WIN32)
        if (ep->kind == EMU_EP_WIN_PIPE) {
            (void)CloseHandle((HANDLE)ep->handle);
        } else if (ep->kind == EMU_EP_TCP_SOCK) {
            (void)closesocket((SOCKET)ep->handle);
        }
#else
        (void)close((int)ep->handle);
#endif
    }
    ep->kind = EMU_EP_NONE;
    ep->handle = EMU_IPC_HANDLE_INVALID;
}

int64_t emu_ipc_read_nonblock(EmuEndpoint *ep, void *dst, size_t cap) {
    if (!emu_ipc_endpoint_is_open(ep) || (!dst && cap > 0U)) {
        return -1;
    }
    if (cap == 0U) {
        return 0;
    }
#if defined(_WIN32)
    if (ep->kind == EMU_EP_WIN_PIPE) {
        DWORD to_read = (cap > (size_t)0x7FFFFFFFU) ? (DWORD)0x7FFFFFFFU : (DWORD)cap;
        DWORD got = 0U;
        if (!ReadFile((HANDLE)ep->handle, dst, to_read, &got, NULL)) {
            DWORD err = GetLastError();
            if (err == ERROR_NO_DATA || err == ERROR_PIPE_LISTENING) {
                return 0;
            }
            return -1;
        }
        return (int64_t)got;
    }
    if (ep->kind == EMU_EP_TCP_SOCK) {
        int to_read = (cap > (size_t)0x7FFFFFFFU) ? (int)0x7FFFFFFF : (int)cap;
        int n = recv((SOCKET)ep->handle, (char *)dst, to_read, 0);
        if (n > 0) {
            return (int64_t)n;
        }
        if (n == 0) {
            return -1;
        }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
            return 0;
        }
        return -1;
    }
    return -1;
#else
    for (;;) {
        ssize_t n = read((int)ep->handle, dst, cap);
        if (n > 0) {
            return (int64_t)n;
        }
        if (n == 0) {
            return -1;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -1;
    }
#endif
}

int64_t emu_ipc_write_nonblock(EmuEndpoint *ep, const void *src, size_t len) {
    if (!emu_ipc_endpoint_is_open(ep) || (!src && len > 0U)) {
        return -1;
    }
    if (len == 0U) {
        return 0;
    }
#if defined(_WIN32)
    if (ep->kind == EMU_EP_WIN_PIPE) {
        DWORD to_write = (len > (size_t)0x7FFFFFFFU) ? (DWORD)0x7FFFFFFFU : (DWORD)len;
        DWORD put = 0U;
        if (!WriteFile((HANDLE)ep->handle, src, to_write, &put, NULL)) {
            DWORD err = GetLastError();
            if (err == ERROR_NO_DATA || err == ERROR_PIPE_LISTENING) {
                return 0;
            }
            return -1;
        }
        return (int64_t)put;
    }
    if (ep->kind == EMU_EP_TCP_SOCK) {
        int to_write = (len > (size_t)0x7FFFFFFFU) ? (int)0x7FFFFFFF : (int)len;
        int n = send((SOCKET)ep->handle, (const char *)src, to_write, 0);
        if (n >= 0) {
            return (int64_t)n;
        }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
            return 0;
        }
        return -1;
    }
    return -1;
#else
    for (;;) {
        ssize_t n = send((int)ep->handle, src, len, MSG_NOSIGNAL);
        if (n >= 0) {
            return (int64_t)n;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -1;
    }
#endif
}

bool emu_ipc_write_all(EmuEndpoint *ep, const void *src, size_t len) {
    if (!emu_ipc_endpoint_is_open(ep) || (!src && len > 0U)) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)src;
    size_t sent = 0U;
    uint32_t stall_iters = 0U;
    while (sent < len) {
        int64_t n = emu_ipc_write_nonblock(ep, p + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            stall_iters = 0U;
            continue;
        }
        if (n < 0) {
            return false;
        }
        stall_iters++;
        if (stall_iters > 2500U) {
            return false;
        }
        emu_sleep_us(200U);
    }
    return true;
}

/* ========================================================================== *
 * Local Path / Pipe Normalization & Local Server                             *
 * ========================================================================== */

void emu_ipc_default_local_path(uint32_t pid, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
#if defined(_WIN32)
    (void)snprintf(out, cap, "\\\\.\\pipe\\ivory-xl1200-%u", (unsigned)pid);
#else
    (void)snprintf(out, cap, "/tmp/ivory-xl1200-%u.sock", (unsigned)pid);
#endif
}

bool emu_ipc_normalize_pipe_name(const char *name, char *out, size_t cap) {
    if (!name || name[0] == '\0' || !out || cap == 0U) {
        return false;
    }
    static const char k_prefix[] = "\\\\.\\pipe\\";
    size_t plen = sizeof(k_prefix) - 1U;
    int w = 0;
    if (strncmp(name, k_prefix, plen) == 0) {
        if (name[plen] == '\0') {
            return false;
        }
        w = snprintf(out, cap, "%s", name);
    } else {
        w = snprintf(out, cap, "%s%s", k_prefix, name);
    }
    return w > 0 && (size_t)w < cap;
}

void emu_ipc_local_server_init(EmuLocalServer *srv) {
    if (!srv) {
        return;
    }
    memset(srv, 0, sizeof(*srv));
    srv->handle = EMU_IPC_HANDLE_INVALID;
}

#if defined(_WIN32)
static HANDLE win_create_listen_pipe(const char *pipe_name) {
    return CreateNamedPipeA(
        pipe_name,
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT,
        PIPE_UNLIMITED_INSTANCES,
        65536U,
        65536U,
        0U,
        NULL);
}
#endif

bool emu_ipc_local_server_open(EmuLocalServer *srv, const char *path_or_pipe,
                               char *err_buf, size_t err_cap) {
    if (!srv || !path_or_pipe || path_or_pipe[0] == '\0') {
        ipc_set_err(err_buf, err_cap, "invalid local IPC path");
        return false;
    }
    emu_ipc_local_server_close(srv);

#if defined(_WIN32)
    char norm[EMU_IPC_PATH_CAP];
    if (!emu_ipc_normalize_pipe_name(path_or_pipe, norm, sizeof(norm))) {
        ipc_set_err(err_buf, err_cap, "invalid Win32 pipe name '%s'", path_or_pipe);
        return false;
    }
    HANDLE h = win_create_listen_pipe(norm);
    if (h == INVALID_HANDLE_VALUE) {
        ipc_set_err(err_buf, err_cap, "CreateNamedPipeA('%s') failed (err=%lu)",
                    norm, (unsigned long)GetLastError());
        return false;
    }
    srv->handle = (intptr_t)h;
    snprintf(srv->path, sizeof(srv->path), "%s", norm);
    srv->active = true;
    return true;
#else
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(path_or_pipe) >= sizeof(addr.sun_path) ||
        strlen(path_or_pipe) >= sizeof(srv->path)) {
        ipc_set_err(err_buf, err_cap, "AF_UNIX socket path too long: '%s'", path_or_pipe);
        return false;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        ipc_set_err(err_buf, err_cap, "socket(AF_UNIX) failed: %s", strerror(errno));
        return false;
    }
    if (!set_fd_nonblock_cloexec(fd)) {
        ipc_set_err(err_buf, err_cap, "fcntl(O_NONBLOCK) failed: %s", strerror(errno));
        close(fd);
        return false;
    }

    (void)unlink(path_or_pipe);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path_or_pipe);

    if (bind(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        ipc_set_err(err_buf, err_cap, "bind('%s') failed: %s", path_or_pipe, strerror(errno));
        close(fd);
        return false;
    }
    (void)chmod(path_or_pipe, 0600);
    if (listen(fd, 8) < 0) {
        ipc_set_err(err_buf, err_cap, "listen('%s') failed: %s", path_or_pipe, strerror(errno));
        close(fd);
        (void)unlink(path_or_pipe);
        return false;
    }

    srv->handle = (intptr_t)fd;
    snprintf(srv->path, sizeof(srv->path), "%s", path_or_pipe);
    srv->active = true;
    return true;
#endif
}

void emu_ipc_local_server_close(EmuLocalServer *srv) {
    if (!srv) {
        return;
    }
    if (srv->handle != EMU_IPC_HANDLE_INVALID) {
#if defined(_WIN32)
        (void)CloseHandle((HANDLE)srv->handle);
#else
        (void)close((int)srv->handle);
#endif
        srv->handle = EMU_IPC_HANDLE_INVALID;
    }
#if !defined(_WIN32)
    if (srv->path[0] != '\0') {
        (void)unlink(srv->path);
    }
#endif
    srv->path[0] = '\0';
    srv->active = false;
}

int emu_ipc_local_server_accept(EmuLocalServer *srv, EmuEndpoint *out_ep) {
    if (!srv || !srv->active || srv->handle == EMU_IPC_HANDLE_INVALID || !out_ep) {
        return -1;
    }
    emu_ipc_endpoint_init(out_ep);

#if defined(_WIN32)
    HANDLE cur = (HANDLE)srv->handle;
    BOOL ok = ConnectNamedPipe(cur, NULL);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && err != ERROR_PIPE_CONNECTED) {
        if (err == ERROR_PIPE_LISTENING || err == ERROR_NO_DATA) {
            return 0;
        }
        /* Broken pre-connect instance — replace listener pipe */
        (void)CloseHandle(cur);
        HANDLE fresh = win_create_listen_pipe(srv->path);
        srv->handle = (fresh == INVALID_HANDLE_VALUE) ? EMU_IPC_HANDLE_INVALID : (intptr_t)fresh;
        return 0;
    }

    out_ep->kind = EMU_EP_WIN_PIPE;
    out_ep->handle = (intptr_t)cur;

    HANDLE next = win_create_listen_pipe(srv->path);
    srv->handle = (next == INVALID_HANDLE_VALUE) ? EMU_IPC_HANDLE_INVALID : (intptr_t)next;
    return 1;
#else
    for (;;) {
        int cfd = accept((int)srv->handle, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return -1;
        }
        if (!set_fd_nonblock_cloexec(cfd)) {
            close(cfd);
            return -1;
        }
        out_ep->kind = EMU_EP_LOCAL_SOCK;
        out_ep->handle = (intptr_t)cfd;
        return 1;
    }
#endif
}

bool emu_ipc_local_connect(const char *path_or_pipe, EmuEndpoint *out_ep,
                           char *err_buf, size_t err_cap) {
    if (!path_or_pipe || path_or_pipe[0] == '\0' || !out_ep) {
        ipc_set_err(err_buf, err_cap, "invalid local connect args");
        return false;
    }
    emu_ipc_endpoint_init(out_ep);

#if defined(_WIN32)
    char norm[EMU_IPC_PATH_CAP];
    if (!emu_ipc_normalize_pipe_name(path_or_pipe, norm, sizeof(norm))) {
        ipc_set_err(err_buf, err_cap, "invalid Win32 pipe name '%s'", path_or_pipe);
        return false;
    }
    HANDLE h = CreateFileA(norm, GENERIC_READ | GENERIC_WRITE, 0U, NULL, OPEN_EXISTING, 0U, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        ipc_set_err(err_buf, err_cap, "CreateFileA('%s') failed (err=%lu)",
                    norm, (unsigned long)GetLastError());
        return false;
    }
    DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    (void)SetNamedPipeHandleState(h, &mode, NULL, NULL);
    out_ep->kind = EMU_EP_WIN_PIPE;
    out_ep->handle = (intptr_t)h;
    return true;
#else
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(path_or_pipe) >= sizeof(addr.sun_path)) {
        ipc_set_err(err_buf, err_cap, "AF_UNIX path too long: '%s'", path_or_pipe);
        return false;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        ipc_set_err(err_buf, err_cap, "socket(AF_UNIX) failed: %s", strerror(errno));
        return false;
    }
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path_or_pipe);
    if (connect(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        ipc_set_err(err_buf, err_cap, "connect('%s') failed: %s", path_or_pipe, strerror(errno));
        close(fd);
        return false;
    }
    if (!set_fd_nonblock_cloexec(fd)) {
        ipc_set_err(err_buf, err_cap, "fcntl(O_NONBLOCK) failed: %s", strerror(errno));
        close(fd);
        return false;
    }
    out_ep->kind = EMU_EP_LOCAL_SOCK;
    out_ep->handle = (intptr_t)fd;
    return true;
#endif
}

/* ========================================================================== *
 * Dual-Stack IPv4/IPv6 TCP Listener & Client                                 *
 * ========================================================================== */

static bool parse_tcp_addr_port(const char *spec, char *host_out, size_t host_cap,
                                char *port_out, size_t port_cap, bool *out_wildcard_v6) {
    if (!spec || spec[0] == '\0' || !host_out || !port_out || host_cap == 0U || port_cap == 0U) {
        return false;
    }
    host_out[0] = '\0';
    port_out[0] = '\0';
    if (out_wildcard_v6) {
        *out_wildcard_v6 = false;
    }

    const char *port_start = NULL;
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
        port_start = rb + 2;
        if (out_wildcard_v6 && (host_out[0] == '\0' || strcmp(host_out, "::") == 0)) {
            *out_wildcard_v6 = true;
        }
    } else {
        const char *colon = strrchr(spec, ':');
        if (!colon || colon[1] == '\0') {
            return false;
        }
        /* Reject unbracketed IPv6 literals containing multiple colons */
        if (strchr(spec, ':') != colon) {
            return false;
        }
        size_t hlen = (size_t)(colon - spec);
        if (hlen >= host_cap) {
            return false;
        }
        memcpy(host_out, spec, hlen);
        host_out[hlen] = '\0';
        port_start = colon + 1;
        if (out_wildcard_v6 && host_out[0] == '\0') {
            *out_wildcard_v6 = true;
        }
    }

    size_t plen = strlen(port_start);
    if (plen == 0U || plen >= port_cap) {
        return false;
    }
    uint32_t pval = 0U;
    for (size_t i = 0U; i < plen; i++) {
        if (!isdigit((unsigned char)port_start[i])) {
            return false;
        }
        pval = pval * 10U + (uint32_t)(port_start[i] - '0');
        if (pval > 65535U) {
            return false;
        }
    }
    memcpy(port_out, port_start, plen + 1U);
    return true;
}

static uint16_t sockaddr_extract_port(const struct sockaddr_storage *ss) {
    if (!ss) {
        return 0U;
    }
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ss;
        return ntohs(sin->sin_port);
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)ss;
        return ntohs(sin6->sin6_port);
    }
    return 0U;
}

void emu_ipc_tcp_listener_init(EmuTcpListener *lst) {
    if (!lst) {
        return;
    }
    memset(lst, 0, sizeof(*lst));
    lst->handle = EMU_IPC_HANDLE_INVALID;
}

bool emu_ipc_tcp_listener_open(EmuTcpListener *lst, const char *addr_port,
                               char *err_buf, size_t err_cap) {
    if (!lst || !addr_port || addr_port[0] == '\0') {
        ipc_set_err(err_buf, err_cap, "invalid TCP listen spec");
        return false;
    }
    emu_ipc_tcp_listener_close(lst);

    if (!emu_winsock_init()) {
        ipc_set_err(err_buf, err_cap, "WSAStartup failed");
        return false;
    }

    char host[192];
    char port_str[16];
    bool wildcard_v6 = false;
    if (!parse_tcp_addr_port(addr_port, host, sizeof(host), port_str, sizeof(port_str),
                             &wildcard_v6)) {
        ipc_set_err(err_buf, err_cap,
                    "invalid TCP listen spec '%s' (expected [addr]:port, e.g. 127.0.0.1:4200 or [::1]:4200)",
                    addr_port);
        return false;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    struct addrinfo *res = NULL;
    const char *node = (host[0] != '\0') ? host : NULL;
    int gai = getaddrinfo(node, port_str, &hints, &res);
    if (gai != 0 || !res) {
        ipc_set_err(err_buf, err_cap, "getaddrinfo('%s') failed: %s",
                    addr_port, gai_strerror(gai));
        return false;
    }

    /*
     * Two-pass selection: for wildcard binds (":port" / "[::]:port"), prefer
     * AF_INET6 with IPV6_V6ONLY = 0 so both IPv4 and IPv6 clients connect on
     * one socket; fall back to any other resolved family if IPv6 is absent.
     */
    intptr_t bound_handle = EMU_IPC_HANDLE_INVALID;
    uint16_t bound_port = 0U;

    for (int pass = 0; pass < 2 && bound_handle == EMU_IPC_HANDLE_INVALID; pass++) {
        for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
            if (wildcard_v6) {
                if (pass == 0 && rp->ai_family != AF_INET6) {
                    continue;
                }
                if (pass == 1 && rp->ai_family == AF_INET6) {
                    continue;
                }
            } else if (pass > 0) {
                break;
            }

#if defined(_WIN32)
            SOCKET s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (s == INVALID_SOCKET) {
                continue;
            }
            if (rp->ai_family == AF_INET6 && wildcard_v6) {
                int v6only = 0;
                (void)setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY,
                                 (const char *)&v6only, (int)sizeof(v6only));
            }
            /* Never set SO_REUSEADDR on Windows TCP listeners (allows port hijacking). */
            if (bind(s, rp->ai_addr, (int)rp->ai_addrlen) != 0 || listen(s, 8) != 0 ||
                !set_tcp_nonblock_nodelay(s)) {
                (void)closesocket(s);
                continue;
            }
            struct sockaddr_storage ss;
            int sslen = (int)sizeof(ss);
            memset(&ss, 0, sizeof(ss));
            if (getsockname(s, (struct sockaddr *)&ss, &sslen) == 0) {
                bound_port = sockaddr_extract_port(&ss);
            }
            bound_handle = (intptr_t)s;
            break;
#else
            int s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (s < 0) {
                continue;
            }
            int reuse = 1;
            (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, (socklen_t)sizeof(reuse));
            if (rp->ai_family == AF_INET6 && wildcard_v6) {
                int v6only = 0;
                (void)setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, (socklen_t)sizeof(v6only));
            }
            if (bind(s, rp->ai_addr, rp->ai_addrlen) != 0 || listen(s, 8) != 0 ||
                !set_tcp_nonblock_nodelay(s)) {
                close(s);
                continue;
            }
            struct sockaddr_storage ss;
            socklen_t sslen = (socklen_t)sizeof(ss);
            memset(&ss, 0, sizeof(ss));
            if (getsockname(s, (struct sockaddr *)&ss, &sslen) == 0) {
                bound_port = sockaddr_extract_port(&ss);
            }
            bound_handle = (intptr_t)s;
            break;
#endif
        }
    }

    freeaddrinfo(res);

    if (bound_handle == EMU_IPC_HANDLE_INVALID) {
        ipc_set_err(err_buf, err_cap, "failed to bind/listen on TCP '%s'", addr_port);
        return false;
    }

    lst->handle = bound_handle;
    lst->bound_port = bound_port;
    snprintf(lst->addr_spec, sizeof(lst->addr_spec), "%s", addr_port);
    lst->active = true;
    return true;
}

void emu_ipc_tcp_listener_close(EmuTcpListener *lst) {
    if (!lst) {
        return;
    }
    if (lst->handle != EMU_IPC_HANDLE_INVALID) {
#if defined(_WIN32)
        (void)closesocket((SOCKET)lst->handle);
#else
        (void)close((int)lst->handle);
#endif
        lst->handle = EMU_IPC_HANDLE_INVALID;
    }
    lst->addr_spec[0] = '\0';
    lst->bound_port = 0U;
    lst->active = false;
}

int emu_ipc_tcp_listener_accept(EmuTcpListener *lst, EmuEndpoint *out_ep) {
    if (!lst || !lst->active || lst->handle == EMU_IPC_HANDLE_INVALID || !out_ep) {
        return -1;
    }
    emu_ipc_endpoint_init(out_ep);

#if defined(_WIN32)
    SOCKET c = accept((SOCKET)lst->handle, NULL, NULL);
    if (c == INVALID_SOCKET) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
            return 0;
        }
        return -1;
    }
    if (!set_tcp_nonblock_nodelay(c)) {
        (void)closesocket(c);
        return -1;
    }
    out_ep->kind = EMU_EP_TCP_SOCK;
    out_ep->handle = (intptr_t)c;
    return 1;
#else
    for (;;) {
        int c = accept((int)lst->handle, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return -1;
        }
        if (!set_tcp_nonblock_nodelay(c)) {
            close(c);
            return -1;
        }
        out_ep->kind = EMU_EP_TCP_SOCK;
        out_ep->handle = (intptr_t)c;
        return 1;
    }
#endif
}

uint16_t emu_ipc_bound_port(const EmuTcpListener *lst) {
    if (!lst || !lst->active) {
        return 0U;
    }
    return lst->bound_port;
}

bool emu_ipc_tcp_connect(const char *addr_port, EmuEndpoint *out_ep,
                         char *err_buf, size_t err_cap) {
    if (!addr_port || addr_port[0] == '\0' || !out_ep) {
        ipc_set_err(err_buf, err_cap, "invalid TCP connect args");
        return false;
    }
    emu_ipc_endpoint_init(out_ep);

    if (!emu_winsock_init()) {
        ipc_set_err(err_buf, err_cap, "WSAStartup failed");
        return false;
    }

    char host[192];
    char port_str[16];
    if (!parse_tcp_addr_port(addr_port, host, sizeof(host), port_str, sizeof(port_str), NULL)) {
        ipc_set_err(err_buf, err_cap, "invalid TCP target '%s'", addr_port);
        return false;
    }
    const char *node = (host[0] != '\0') ? host : "127.0.0.1";

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int gai = getaddrinfo(node, port_str, &hints, &res);
    if (gai != 0 || !res) {
        ipc_set_err(err_buf, err_cap, "getaddrinfo('%s') failed: %s",
                    addr_port, gai_strerror(gai));
        return false;
    }

    intptr_t conn_handle = EMU_IPC_HANDLE_INVALID;
    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
#if defined(_WIN32)
        SOCKET s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) {
            continue;
        }
        if (connect(s, rp->ai_addr, (int)rp->ai_addrlen) == 0 && set_tcp_nonblock_nodelay(s)) {
            conn_handle = (intptr_t)s;
            break;
        }
        (void)closesocket(s);
#else
        int s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) {
            continue;
        }
        if (connect(s, rp->ai_addr, rp->ai_addrlen) == 0 && set_tcp_nonblock_nodelay(s)) {
            conn_handle = (intptr_t)s;
            break;
        }
        close(s);
#endif
    }

    freeaddrinfo(res);

    if (conn_handle == EMU_IPC_HANDLE_INVALID) {
        ipc_set_err(err_buf, err_cap, "TCP connect('%s') failed", addr_port);
        return false;
    }

    out_ep->kind = EMU_EP_TCP_SOCK;
    out_ep->handle = conn_handle;
    return true;
}
