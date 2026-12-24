/*
 * SPDX-License-Identifier: MIT
 *
 * eth_chaos_udp.c — Shell Chaosnet-over-UDP (cbridge / CHUDP) Backend
 *
 * Implements the CHUDP encapsulation protocol ([version=1, function=1, 0, 0],
 * default UDP port 42042) over portable non-blocking POSIX / Winsock2 UDP
 * sockets, plus automatic Chaosnet ARP (EtherType 0x0806, ptype 0x0804) reply
 * synthesis so Genera's Ethernet Chaosnet driver operates zero-privilege out
 * of the box.
 */

#include "emu_os.h"

#ifdef _WIN32
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUDP_DEFAULT_PORT   42042U
#define CHUDP_HDR_LEN        4U
#define CHAOS_HDR_LEN        16U
#define CHAOS_MAX_DATA       488U
#define CHAOS_ETH_HDR_LEN    14U
#define CHAOS_ETH_MIN_FRAME  60U
#define CHAOS_ARP_RING_CAP   16U
#define CHAOS_ARP_FRAME_LEN  60U

static const uint8_t CHAOS_BRIDGE_MAC[6] = {
    0x08U, 0x00U, 0x05U, 0xCBU, 0x00U, 0x01U
};

static const uint8_t CHAOS_BCAST_MAC[6] = {
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
};

#ifdef _WIN32
typedef SOCKET ChaosSocket;
#  define CHAOS_INVALID_SOCK INVALID_SOCKET
#else
typedef int ChaosSocket;
#  define CHAOS_INVALID_SOCK (-1)
#endif

struct EthChaosUdp {
    ChaosSocket             sock;
    struct sockaddr_storage remote_addr;
    socklen_t               remote_len;
    uint16_t                local_port;
    uint8_t                 guest_mac[6];
    EmuMutex                arp_mu;
    uint8_t                 arp_ring[CHAOS_ARP_RING_CAP][CHAOS_ARP_FRAME_LEN];
    uint32_t                arp_head;
    uint32_t                arp_tail;
    uint32_t                arp_count;
    char                    summary[128];
};

static void chaos_close_socket(ChaosSocket s) {
    if (s == CHAOS_INVALID_SOCK) {
        return;
    }
#ifdef _WIN32
    (void)closesocket(s);
#else
    (void)close(s);
#endif
}

static bool chaos_set_nonblocking(ChaosSocket s) {
#ifdef _WIN32
    u_long mode = 1UL;
    return ioctlsocket(s, (long)FIONBIO, &mode) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

static bool chaos_parse_host_port(const char *spec,
                                  char *host_out, size_t host_cap,
                                  char *port_out, size_t port_cap) {
    if (!spec || spec[0] == '\0' || !host_out || host_cap < 2U || !port_out || port_cap < 2U) {
        return false;
    }

    const char *host_start = spec;
    const char *host_end = NULL;
    const char *port_start = NULL;

    if (spec[0] == '[') {
        /* Bracketed IPv6 literal: [::1]:42042 or [::1] */
        const char *rb = strchr(spec + 1, ']');
        if (!rb || rb == spec + 1) {
            return false;
        }
        host_start = spec + 1;
        host_end = rb;
        if (rb[1] == ':') {
            port_start = rb + 2;
        } else if (rb[1] != '\0') {
            return false;
        }
    } else {
        const char *colon = strrchr(spec, ':');
        if (colon != NULL && strchr(spec, ':') == colon) {
            /* Single colon -> host:port */
            host_end = colon;
            port_start = colon + 1;
        } else {
            /* No colon (hostname or IPv4) or unbracketed IPv6 -> default port */
            host_end = spec + strlen(spec);
        }
    }

    size_t hlen = (size_t)(host_end - host_start);
    if (hlen == 0U || hlen >= host_cap) {
        return false;
    }
    memcpy(host_out, host_start, hlen);
    host_out[hlen] = '\0';

    if (port_start != NULL) {
        if (port_start[0] == '\0') {
            return false;
        }
        char *end = NULL;
        long pval = strtol(port_start, &end, 10);
        if (!end || *end != '\0' || pval < 1L || pval > 65535L) {
            return false;
        }
        snprintf(port_out, port_cap, "%ld", pval);
    } else {
        snprintf(port_out, port_cap, "%u", CHUDP_DEFAULT_PORT);
    }

    return true;
}

static void chaos_enqueue_arp_reply(EthChaosUdp *c, const uint8_t *req_frame) {
    uint8_t rep[CHAOS_ARP_FRAME_LEN];
    memset(rep, 0, sizeof(rep));

    /* Ethernet header: dst = req.sha, src = bridge MAC, ethertype = 0x0806 */
    memcpy(rep + 0, req_frame + 22, 6U);
    memcpy(rep + 6, CHAOS_BRIDGE_MAC, 6U);
    rep[12] = 0x08U;
    rep[13] = 0x06U;

    /* ARP payload: htype=1, ptype=0x0804, hlen=6, plen=2, oper=2 (Reply) */
    rep[14] = 0x00U;
    rep[15] = 0x01U;
    rep[16] = 0x08U;
    rep[17] = 0x04U;
    rep[18] = 6U;
    rep[19] = 2U;
    rep[20] = 0x00U;
    rep[21] = 0x02U;

    /* sha = bridge MAC, spa = req.tpa, tha = req.sha, tpa = req.spa */
    memcpy(rep + 22, CHAOS_BRIDGE_MAC, 6U);
    memcpy(rep + 28, req_frame + 36, 2U);
    memcpy(rep + 30, req_frame + 22, 6U);
    memcpy(rep + 36, req_frame + 28, 2U);

    emu_mutex_lock(&c->arp_mu);
    if (c->arp_count >= CHAOS_ARP_RING_CAP) {
        c->arp_head = (c->arp_head + 1U) % CHAOS_ARP_RING_CAP;
        c->arp_count--;
    }
    memcpy(c->arp_ring[c->arp_tail], rep, sizeof(rep));
    c->arp_tail = (c->arp_tail + 1U) % CHAOS_ARP_RING_CAP;
    c->arp_count++;
    emu_mutex_unlock(&c->arp_mu);
}

static bool chaos_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthChaosUdp *c = (EthChaosUdp *)ctx;
    if (!c || c->sock == CHAOS_INVALID_SOCK || !frame || len < CHAOS_ETH_HDR_LEN) {
        return false;
    }

    uint16_t ethertype = (uint16_t)(((uint16_t)frame[12] << 8) | (uint16_t)frame[13]);

    if (ethertype == 0x0806U) {
        /* Synthesize Chaosnet ARP Reply for ARP requests with ptype == 0x0804 & oper == 1 */
        if (len >= 38U &&
            frame[16] == 0x08U && frame[17] == 0x04U &&
            frame[20] == 0x00U && frame[21] == 0x01U) {
            chaos_enqueue_arp_reply(c, frame);
        }
        return true;
    }

    if (ethertype != 0x0804U || len < CHAOS_ETH_HDR_LEN + CHAOS_HDR_LEN) {
        return true;
    }

    /* Strip 82586 60-byte residual padding using Chaos header nbytes (LE low 12 bits) */
    uint16_t nbytes = (uint16_t)(((uint16_t)frame[16] | ((uint16_t)frame[17] << 8)) & 0x0FFFU);
    if (nbytes > CHAOS_MAX_DATA) {
        nbytes = CHAOS_MAX_DATA;
    }
    size_t chaos_len = CHAOS_HDR_LEN + (size_t)nbytes;
    if (CHAOS_ETH_HDR_LEN + chaos_len > len) {
        chaos_len = len - CHAOS_ETH_HDR_LEN;
    }

    uint8_t udp_buf[CHUDP_HDR_LEN + CHAOS_HDR_LEN + CHAOS_MAX_DATA];
    udp_buf[0] = 1U; /* CHUDP version = 1 */
    udp_buf[1] = 1U; /* CHUDP function = 1 (Chaos packet) */
    udp_buf[2] = 0U;
    udp_buf[3] = 0U;
    memcpy(udp_buf + CHUDP_HDR_LEN, frame + CHAOS_ETH_HDR_LEN, chaos_len);

    size_t send_len = CHUDP_HDR_LEN + chaos_len;
#ifdef _WIN32
    int sent = sendto(c->sock, (const char *)udp_buf, (int)send_len, 0,
                      (const struct sockaddr *)&c->remote_addr, (int)c->remote_len);
    if (sent == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            return false;
        }
    }
#else
    ssize_t sent = sendto(c->sock, udp_buf, send_len, 0,
                          (const struct sockaddr *)&c->remote_addr, c->remote_len);
    if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        return false;
    }
#endif
    return true;
}

static int chaos_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthChaosUdp *c = (EthChaosUdp *)ctx;
    if (!c || c->sock == CHAOS_INVALID_SOCK || !dst || cap < CHAOS_ETH_HDR_LEN) {
        return -1;
    }

    /* 1. Drain synthesized Chaosnet ARP replies first */
    emu_mutex_lock(&c->arp_mu);
    if (c->arp_count > 0U) {
        size_t copy_len = (CHAOS_ARP_FRAME_LEN <= cap) ? CHAOS_ARP_FRAME_LEN : cap;
        memcpy(dst, c->arp_ring[c->arp_head], copy_len);
        c->arp_head = (c->arp_head + 1U) % CHAOS_ARP_RING_CAP;
        c->arp_count--;
        emu_mutex_unlock(&c->arp_mu);
        return (int)copy_len;
    }
    emu_mutex_unlock(&c->arp_mu);

    /* 2. Non-blocking UDP receive from CHUDP peer */
    uint8_t udp_buf[CHUDP_HDR_LEN + CHAOS_HDR_LEN + CHAOS_MAX_DATA + 64U];
    for (unsigned int attempt = 0U; attempt < 16U; attempt++) {
        struct sockaddr_storage from;
        socklen_t from_len = (socklen_t)sizeof(from);
#ifdef _WIN32
        int n = recvfrom(c->sock, (char *)udp_buf, (int)sizeof(udp_buf), 0,
                         (struct sockaddr *)&from, &from_len);
        if (n == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                return 0;
            }
            if (err == WSAECONNRESET) {
                continue;
            }
            return -1;
        }
#else
        ssize_t n = recvfrom(c->sock, udp_buf, sizeof(udp_buf), 0,
                             (struct sockaddr *)&from, &from_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
#endif
        if ((size_t)n < CHUDP_HDR_LEN + CHAOS_HDR_LEN) {
            continue;
        }
        if (udp_buf[0] != 1U || udp_buf[1] != 1U) {
            continue;
        }

        const uint8_t *chaos = udp_buf + CHUDP_HDR_LEN;
        size_t chaos_len = (size_t)n - CHUDP_HDR_LEN;
        uint16_t dest_addr = (uint16_t)((uint16_t)chaos[4] | ((uint16_t)chaos[5] << 8));

        /* Wrap Chaos packet in 14-byte Ethernet header */
        memcpy(dst + 0, (dest_addr == 0U) ? CHAOS_BCAST_MAC : c->guest_mac, 6U);
        memcpy(dst + 6, CHAOS_BRIDGE_MAC, 6U);
        dst[12] = 0x08U;
        dst[13] = 0x04U;

        size_t max_payload = cap - CHAOS_ETH_HDR_LEN;
        size_t copy_len = (chaos_len <= max_payload) ? chaos_len : max_payload;
        memcpy(dst + CHAOS_ETH_HDR_LEN, chaos, copy_len);

        size_t frame_len = CHAOS_ETH_HDR_LEN + copy_len;
        if (frame_len < CHAOS_ETH_MIN_FRAME && cap >= CHAOS_ETH_MIN_FRAME) {
            memset(dst + frame_len, 0, CHAOS_ETH_MIN_FRAME - frame_len);
            frame_len = CHAOS_ETH_MIN_FRAME;
        }
        return (int)frame_len;
    }

    return 0;
}

EthChaosUdp *eth_chaos_udp_open(const char *host_port, const uint8_t guest_mac[6],
                                char *err_buf, size_t err_cap) {
    if (!emu_winsock_init()) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "Winsock2 initialization failed");
        }
        return NULL;
    }

    char host[96];
    char port[16];
    if (!chaos_parse_host_port(host_port, host, sizeof(host), port, sizeof(port))) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "invalid Chaosnet CHUDP address '%s' (expected host or host:port)",
                     host_port ? host_port : "");
        }
        return NULL;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    struct addrinfo *res = NULL;
    int gai_rc = getaddrinfo(host, port, &hints, &res);
    if (gai_rc != 0 || !res) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to resolve Chaosnet CHUDP peer '%s:%s': %s",
                     host, port, gai_strerror(gai_rc));
        }
        return NULL;
    }

    /* Prefer IPv4 if multiple records are returned */
    const struct addrinfo *chosen = res;
    for (const struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET) {
            chosen = ai;
            break;
        }
    }

    ChaosSocket sock = socket(chosen->ai_family, chosen->ai_socktype, chosen->ai_protocol);
    if (sock == CHAOS_INVALID_SOCK) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to create UDP socket for Chaosnet CHUDP");
        }
        freeaddrinfo(res);
        return NULL;
    }

    /* Bind to an ephemeral local port so local_port is known immediately */
    struct sockaddr_storage bind_addr;
    socklen_t bind_len = 0;
    memset(&bind_addr, 0, sizeof(bind_addr));
    if (chosen->ai_family == AF_INET6) {
        struct sockaddr_in6 *b6 = (struct sockaddr_in6 *)&bind_addr;
        b6->sin6_family = AF_INET6;
        b6->sin6_addr   = in6addr_any;
        b6->sin6_port   = 0;
        bind_len = (socklen_t)sizeof(*b6);
    } else {
        struct sockaddr_in *b4 = (struct sockaddr_in *)&bind_addr;
        b4->sin_family      = AF_INET;
        b4->sin_addr.s_addr = htonl(INADDR_ANY);
        b4->sin_port        = 0;
        bind_len = (socklen_t)sizeof(*b4);
    }

    if (bind(sock, (const struct sockaddr *)&bind_addr, bind_len) != 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to bind ephemeral UDP port for Chaosnet CHUDP");
        }
        chaos_close_socket(sock);
        freeaddrinfo(res);
        return NULL;
    }

    if (!chaos_set_nonblocking(sock)) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to set Chaosnet CHUDP socket non-blocking");
        }
        chaos_close_socket(sock);
        freeaddrinfo(res);
        return NULL;
    }

    uint16_t local_port = 0U;
    struct sockaddr_storage bound;
    socklen_t bound_len = (socklen_t)sizeof(bound);
    memset(&bound, 0, sizeof(bound));
    if (getsockname(sock, (struct sockaddr *)&bound, &bound_len) == 0) {
        if (bound.ss_family == AF_INET) {
            local_port = ntohs(((const struct sockaddr_in *)&bound)->sin_port);
        } else if (bound.ss_family == AF_INET6) {
            local_port = ntohs(((const struct sockaddr_in6 *)&bound)->sin6_port);
        }
    }

    EthChaosUdp *c = (EthChaosUdp *)calloc(1U, sizeof(*c));
    if (!c) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating EthChaosUdp");
        }
        chaos_close_socket(sock);
        freeaddrinfo(res);
        return NULL;
    }

    c->sock = sock;
    memcpy(&c->remote_addr, chosen->ai_addr, (size_t)chosen->ai_addrlen);
    c->remote_len = (socklen_t)chosen->ai_addrlen;
    c->local_port = local_port;
    if (guest_mac != NULL) {
        memcpy(c->guest_mac, guest_mac, 6U);
    }
    emu_mutex_init(&c->arp_mu);
    snprintf(c->summary, sizeof(c->summary), "chudp:%.80s:%.12s", host, port);

    freeaddrinfo(res);
    return c;
}

void eth_chaos_udp_close(EthChaosUdp *c) {
    if (!c) {
        return;
    }
    chaos_close_socket(c->sock);
    c->sock = CHAOS_INVALID_SOCK;
    emu_mutex_destroy(&c->arp_mu);
    free(c);
}

void eth_chaos_udp_callbacks(EthChaosUdp *c, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (c) {
        out_cb->ctx           = c;
        out_cb->on_tx_frame   = chaos_on_tx_frame;
        out_cb->poll_rx_frame = chaos_poll_rx_frame;
    }
}

bool eth_chaos_udp_has_rx(EthChaosUdp *c) {
    if (!c || c->sock == CHAOS_INVALID_SOCK) {
        return false;
    }

    emu_mutex_lock(&c->arp_mu);
    bool has_arp = (c->arp_count > 0U);
    emu_mutex_unlock(&c->arp_mu);
    if (has_arp) {
        return true;
    }

#ifdef _WIN32
    WSAPOLLFD pfd;
    pfd.fd      = c->sock;
    pfd.events  = POLLIN;
    pfd.revents = 0;
    return WSAPoll(&pfd, 1UL, 0) > 0 && ((pfd.revents & POLLIN) != 0);
#else
    struct pollfd pfd;
    pfd.fd      = c->sock;
    pfd.events  = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, 0) > 0 && ((pfd.revents & POLLIN) != 0);
#endif
}

uint16_t eth_chaos_udp_local_port(const EthChaosUdp *c) {
    return c ? c->local_port : 0U;
}

const char *eth_chaos_udp_summary(const EthChaosUdp *c) {
    return (c && c->summary[0] != '\0') ? c->summary : "chudp";
}
