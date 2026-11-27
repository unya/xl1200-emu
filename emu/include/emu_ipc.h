/*
 * SPDX-License-Identifier: MIT
 *
 * emu_ipc.h — Portable Non-Blocking Local IPC & Dual-Stack TCP Byte Streams
 *
 * Shared by debug_ctl.c and serial_host.c. Uses fixed-width opaque intptr_t
 * handle slots so OS headers (<windows.h>, <winsock2.h>, <sys/socket.h>) are
 * never leaked into ivory_emu.h or core translation units.
 *
 * Local IPC transport:
 *   - POSIX  : AF_UNIX SOCK_STREAM (O_NONBLOCK | FD_CLOEXEC)
 *   - _WIN32 : Win32 Named Pipe (PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT)
 * TCP transport:
 *   - Dual-stack IPv4/IPv6 via getaddrinfo (IPV6_V6ONLY = 0 on wildcard binds)
 */

#ifndef EMU_IPC_H
#define EMU_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EMU_IPC_HANDLE_INVALID ((intptr_t)-1)
#define EMU_IPC_PATH_CAP       256U

typedef enum EmuEndpointKind {
    EMU_EP_NONE       = 0,
    EMU_EP_LOCAL_SOCK = 1, /* POSIX AF_UNIX stream socket */
    EMU_EP_WIN_PIPE   = 2, /* Win32 PIPE_NOWAIT Named Pipe */
    EMU_EP_TCP_SOCK   = 3  /* Dual-stack IPv4/IPv6 TCP socket */
} EmuEndpointKind;

typedef struct EmuEndpoint {
    EmuEndpointKind kind;
    intptr_t        handle; /* fd on POSIX; HANDLE or SOCKET on _WIN32 */
} EmuEndpoint;

typedef struct EmuLocalServer {
    intptr_t handle;                 /* listen fd (POSIX) or pre-allocated listen HANDLE (_WIN32) */
    char     path[EMU_IPC_PATH_CAP]; /* AF_UNIX path or \\.\pipe\... name */
    bool     active;
} EmuLocalServer;

typedef struct EmuTcpListener {
    intptr_t handle;                      /* listen socket fd / SOCKET */
    char     addr_spec[EMU_IPC_PATH_CAP]; /* normalized listen spec */
    uint16_t bound_port;                  /* actual bound port (supports ephemeral port 0) */
    bool     active;
} EmuTcpListener;

/*
 * Non-blocking byte-stream I/O return convention:
 *   > 0 : exact number of bytes read or written
 *     0 : would block (EAGAIN / EWOULDBLOCK / ERROR_NO_DATA); keep endpoint open
 *    -1 : peer disconnected / EOF / ERROR_BROKEN_PIPE / fatal error; close endpoint
 */

/* Endpoint operations */
void    emu_ipc_endpoint_init(EmuEndpoint *ep);
bool    emu_ipc_endpoint_is_open(const EmuEndpoint *ep);
void    emu_ipc_endpoint_close(EmuEndpoint *ep);
int64_t emu_ipc_read_nonblock(EmuEndpoint *ep, void *dst, size_t cap);
int64_t emu_ipc_write_nonblock(EmuEndpoint *ep, const void *src, size_t len);
bool    emu_ipc_write_all(EmuEndpoint *ep, const void *src, size_t len);

/* Local path / Win32 pipe name helpers */
void    emu_ipc_default_local_path(uint32_t pid, char *out, size_t cap);
bool    emu_ipc_normalize_pipe_name(const char *name, char *out, size_t cap);

/* Local stream server & client (AF_UNIX on POSIX, PIPE_NOWAIT Named Pipe on _WIN32) */
void    emu_ipc_local_server_init(EmuLocalServer *srv);
bool    emu_ipc_local_server_open(EmuLocalServer *srv, const char *path_or_pipe,
                                  char *err_buf, size_t err_cap);
void    emu_ipc_local_server_close(EmuLocalServer *srv);
/* Returns 1 if a client was accepted into *out_ep, 0 if none pending, -1 on error */
int     emu_ipc_local_server_accept(EmuLocalServer *srv, EmuEndpoint *out_ep);
bool    emu_ipc_local_connect(const char *path_or_pipe, EmuEndpoint *out_ep,
                              char *err_buf, size_t err_cap);

/* Dual-stack IPv4/IPv6 TCP listener & client */
void     emu_ipc_tcp_listener_init(EmuTcpListener *lst);
bool     emu_ipc_tcp_listener_open(EmuTcpListener *lst, const char *addr_port,
                                   char *err_buf, size_t err_cap);
void     emu_ipc_tcp_listener_close(EmuTcpListener *lst);
/* Returns 1 if a client was accepted into *out_ep, 0 if none pending, -1 on error */
int      emu_ipc_tcp_listener_accept(EmuTcpListener *lst, EmuEndpoint *out_ep);
uint16_t emu_ipc_bound_port(const EmuTcpListener *lst);
bool     emu_ipc_tcp_connect(const char *addr_port, EmuEndpoint *out_ep,
                             char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* EMU_IPC_H */
