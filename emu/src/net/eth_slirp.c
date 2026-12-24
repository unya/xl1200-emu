/*
 * SPDX-License-Identifier: MIT
 *
 * eth_slirp.c — Shell User-Mode TCP/IP NAT Networking via libslirp
 *
 * Keeps external libslirp/glib dependencies strictly in the emulator shell,
 * wiring frames to core Eth82586 solely through EthHostCallbacks.
 * Portable across POSIX (poll) and Windows/MinGW-w64 (Winsock2 + WSAPoll).
 */

#include "emu_os.h"

#ifdef _WIN32
#  include <ws2tcpip.h>
#endif

#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_LIBSLIRP

#ifndef _WIN32
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <poll.h>
#endif
#include <slirp/libslirp.h>

/* Strict -std=c11 + _POSIX_C_SOURCE can hide BSD INADDR_LOOPBACK (e.g. macOS) */
#ifndef INADDR_LOOPBACK
#  define INADDR_LOOPBACK UINT32_C(0x7F000001)
#endif

#ifdef _WIN32
typedef WSAPOLLFD SlirpPollFd;
#else
typedef struct pollfd SlirpPollFd;
#endif

#define SLIRP_RX_RING_CAP   64U
#define SLIRP_RX_FRAME_MAX  2048U
#define SLIRP_MAX_TIMERS    16U

typedef struct SlirpTimerSlot {
    bool         in_use;
    bool         active;
    int64_t      expire_ms;
    SlirpTimerCb cb;
    void        *cb_opaque;
} SlirpTimerSlot;

struct EthSlirpBackend {
    Slirp          *slirp;
    SlirpCb         scb;
    EmuMutex        mu;
    uint8_t         rx_frames[SLIRP_RX_RING_CAP][SLIRP_RX_FRAME_MAX];
    uint16_t        rx_lens[SLIRP_RX_RING_CAP];
    uint32_t        rx_head;
    uint32_t        rx_tail;
    uint32_t        rx_count;
    SlirpPollFd    *pfds;
    size_t          pfds_cap;
    size_t          pfds_len;
    SlirpTimerSlot  timers[SLIRP_MAX_TIMERS];
    char            summary[128];
};

static int64_t slirp_now_ns(void) {
    return (int64_t)emu_mono_ns();
}

static slirp_ssize_t slirp_cb_send_packet(const void *buf, size_t len, void *opaque) {
    EthSlirpBackend *b = (EthSlirpBackend *)opaque;
    if (!b || !buf || len == 0U || len > SLIRP_RX_FRAME_MAX) {
        return -1;
    }
    if (b->rx_count >= SLIRP_RX_RING_CAP) {
        /* Drop oldest queued RX frame when ring is full so TCP retransmits recover cleanly */
        b->rx_head = (b->rx_head + 1U) % SLIRP_RX_RING_CAP;
        b->rx_count--;
    }
    memcpy(b->rx_frames[b->rx_tail], buf, len);
    b->rx_lens[b->rx_tail] = (uint16_t)len;
    b->rx_tail = (b->rx_tail + 1U) % SLIRP_RX_RING_CAP;
    b->rx_count++;
    return (slirp_ssize_t)len;
}

static void slirp_cb_guest_error(const char *msg, void *opaque) {
    (void)opaque;
    if (msg != NULL) {
        fprintf(stderr, "eth-user notice: %s\n", msg);
    }
}

static int64_t slirp_cb_clock_get_ns(void *opaque) {
    (void)opaque;
    return slirp_now_ns();
}

static void *slirp_cb_timer_new(SlirpTimerCb cb, void *cb_opaque, void *opaque) {
    EthSlirpBackend *b = (EthSlirpBackend *)opaque;
    if (!b) {
        return NULL;
    }
    for (size_t i = 0U; i < SLIRP_MAX_TIMERS; i++) {
        if (!b->timers[i].in_use) {
            memset(&b->timers[i], 0, sizeof(b->timers[i]));
            b->timers[i].in_use = true;
            b->timers[i].cb = cb;
            b->timers[i].cb_opaque = cb_opaque;
            return &b->timers[i];
        }
    }
    return NULL;
}

static void slirp_cb_timer_free(void *timer, void *opaque) {
    (void)opaque;
    if (!timer) {
        return;
    }
    SlirpTimerSlot *slot = (SlirpTimerSlot *)timer;
    memset(slot, 0, sizeof(*slot));
}

static void slirp_cb_timer_mod(void *timer, int64_t expire_time, void *opaque) {
    (void)opaque;
    if (!timer) {
        return;
    }
    SlirpTimerSlot *slot = (SlirpTimerSlot *)timer;
    slot->expire_ms = expire_time;
    slot->active = true;
}

static void slirp_cb_register_poll_socket(slirp_os_socket fd, void *opaque) {
    (void)fd;
    (void)opaque;
}

static void slirp_cb_unregister_poll_socket(slirp_os_socket fd, void *opaque) {
    (void)fd;
    (void)opaque;
}

static void slirp_cb_notify(void *opaque) {
    (void)opaque;
}

static int slirp_add_poll_cb(slirp_os_socket fd, int events, void *opaque) {
    EthSlirpBackend *b = (EthSlirpBackend *)opaque;
    if (!b || fd == (slirp_os_socket)-1) {
        return -1;
    }
    if (b->pfds_len >= b->pfds_cap) {
        size_t new_cap = (b->pfds_cap == 0U) ? 32U : (b->pfds_cap * 2U);
        SlirpPollFd *np = (SlirpPollFd *)realloc(b->pfds, new_cap * sizeof(*np));
        if (!np) {
            return -1;
        }
        b->pfds = np;
        b->pfds_cap = new_cap;
    }

    short ev = 0;
    if ((events & SLIRP_POLL_IN) != 0) {
        ev |= POLLIN;
    }
    if ((events & SLIRP_POLL_OUT) != 0) {
        ev |= POLLOUT;
    }
#ifndef _WIN32
    /* On Windows, WSAPoll rejects POLLPRI in events with WSAEINVAL (10022). */
    if ((events & SLIRP_POLL_PRI) != 0) {
        ev |= POLLPRI;
    }
#endif

    size_t idx = b->pfds_len++;
    b->pfds[idx].fd = fd;
    b->pfds[idx].events = ev;
    b->pfds[idx].revents = 0;
    return (int)idx;
}

static int slirp_get_revents_cb(int idx, void *opaque) {
    const EthSlirpBackend *b = (const EthSlirpBackend *)opaque;
    if (!b || idx < 0 || (size_t)idx >= b->pfds_len) {
        return 0;
    }
    short re = b->pfds[idx].revents;
    int out = 0;
    if ((re & POLLIN) != 0) {
        out |= SLIRP_POLL_IN;
    }
    if ((re & POLLOUT) != 0) {
        out |= SLIRP_POLL_OUT;
    }
#ifndef _WIN32
    if ((re & POLLPRI) != 0) {
        out |= SLIRP_POLL_PRI;
    }
#endif
    if ((re & POLLERR) != 0) {
        out |= SLIRP_POLL_ERR;
    }
    if ((re & POLLHUP) != 0) {
        out |= SLIRP_POLL_HUP;
    }
    return out;
}

static void slirp_fire_expired_timers_locked(EthSlirpBackend *b) {
    int64_t now_ms = slirp_now_ns() / INT64_C(1000000);
    for (size_t i = 0U; i < SLIRP_MAX_TIMERS; i++) {
        SlirpTimerSlot *slot = &b->timers[i];
        if (slot->in_use && slot->active && slot->cb != NULL && slot->expire_ms <= now_ms) {
            slot->active = false;
            slot->cb(slot->cb_opaque);
        }
    }
}

static void slirp_pump_once_locked(EthSlirpBackend *b) {
    slirp_fire_expired_timers_locked(b);

    uint32_t timeout_ms = 0U;
    b->pfds_len = 0U;
    slirp_pollfds_fill_socket(b->slirp, &timeout_ms, slirp_add_poll_cb, b);

    int select_err = 0;
    if (b->pfds_len > 0U) {
#ifdef _WIN32
        int rc = WSAPoll(b->pfds, (ULONG)b->pfds_len, 0);
#else
        int rc = poll(b->pfds, (nfds_t)b->pfds_len, 0);
#endif
        if (rc < 0) {
            select_err = 1;
        }
    }
    slirp_pollfds_poll(b->slirp, select_err, slirp_get_revents_cb, b);
}

static bool slirp_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthSlirpBackend *b = (EthSlirpBackend *)ctx;
    if (!b || !b->slirp || !frame || len == 0U || len > SLIRP_RX_FRAME_MAX) {
        return false;
    }
    emu_mutex_lock(&b->mu);
    slirp_input(b->slirp, frame, (int)len);
    slirp_pump_once_locked(b);
    emu_mutex_unlock(&b->mu);
    return true;
}

static int slirp_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthSlirpBackend *b = (EthSlirpBackend *)ctx;
    if (!b || !b->slirp || !dst || cap == 0U) {
        return -1;
    }

    int ret = 0;
    emu_mutex_lock(&b->mu);
    if (b->rx_count == 0U) {
        slirp_pump_once_locked(b);
    }
    if (b->rx_count > 0U) {
        uint16_t len = b->rx_lens[b->rx_head];
        size_t copy_len = ((size_t)len <= cap) ? (size_t)len : cap;
        memcpy(dst, b->rx_frames[b->rx_head], copy_len);
        b->rx_head = (b->rx_head + 1U) % SLIRP_RX_RING_CAP;
        b->rx_count--;
        ret = (int)copy_len;
    }
    emu_mutex_unlock(&b->mu);
    return ret;
}

static bool parse_ipv4_cidr(const char *cidr, uint32_t *out_net_host_order, uint32_t *out_mask_host_order) {
    const char *slash = strchr(cidr, '/');
    if (!slash || slash == cidr || slash[1] == '\0') {
        return false;
    }
    size_t ip_len = (size_t)(slash - cidr);
    if (ip_len >= 64U) {
        return false;
    }
    char ip_buf[64];
    memcpy(ip_buf, cidr, ip_len);
    ip_buf[ip_len] = '\0';

    struct in_addr ina;
    if (inet_pton(AF_INET, ip_buf, &ina) != 1) {
        return false;
    }

    char *end = NULL;
    long prefix = strtol(slash + 1, &end, 10);
    if (!end || *end != '\0' || prefix < 8L || prefix > 28L) {
        return false;
    }

    uint32_t mask = (prefix == 0L) ? 0U : (UINT32_C(0xFFFFFFFF) << (32L - prefix));
    uint32_t net = ntohl(ina.s_addr) & mask;
    *out_net_host_order = net;
    *out_mask_host_order = mask;
    return true;
}

bool eth_slirp_parse_hostfwd(const char *spec, EthSlirpHostFwd *out) {
    if (!spec || !out || spec[0] == '\0') {
        return false;
    }
    memset(out, 0, sizeof(*out));

    /* Format: <tcp|udp>:[hostaddr]:<hostport>-[guestaddr]:<guestport> */
    const char *c1 = strchr(spec, ':');
    if (!c1) {
        return false;
    }
    size_t proto_len = (size_t)(c1 - spec);
    if (proto_len == 3U && strncmp(spec, "tcp", 3U) == 0) {
        out->is_udp = false;
    } else if (proto_len == 3U && strncmp(spec, "udp", 3U) == 0) {
        out->is_udp = true;
    } else {
        return false;
    }

    const char *dash = strchr(c1 + 1, '-');
    if (!dash || dash == c1 + 1) {
        return false;
    }

    /* Left side: [hostaddr]:<hostport> */
    const char *host_part = c1 + 1;
    const char *c2 = NULL;
    for (const char *p = host_part; p < dash; p++) {
        if (*p == ':') {
            c2 = p;
        }
    }
    if (!c2) {
        return false;
    }
    size_t haddr_len = (size_t)(c2 - host_part);
    if (haddr_len >= sizeof(out->host_addr)) {
        return false;
    }
    memcpy(out->host_addr, host_part, haddr_len);
    out->host_addr[haddr_len] = '\0';

    char port_buf[16];
    size_t hport_len = (size_t)(dash - (c2 + 1));
    if (hport_len == 0U || hport_len >= sizeof(port_buf)) {
        return false;
    }
    memcpy(port_buf, c2 + 1, hport_len);
    port_buf[hport_len] = '\0';
    char *end = NULL;
    long hp = strtol(port_buf, &end, 10);
    if (!end || *end != '\0' || hp < 1L || hp > 65535L) {
        return false;
    }
    out->host_port = (uint16_t)hp;

    /* Right side: [guestaddr]:<guestport> */
    const char *guest_part = dash + 1;
    const char *c3 = strrchr(guest_part, ':');
    if (!c3 || c3[1] == '\0') {
        return false;
    }
    size_t gaddr_len = (size_t)(c3 - guest_part);
    if (gaddr_len >= sizeof(out->guest_addr)) {
        return false;
    }
    memcpy(out->guest_addr, guest_part, gaddr_len);
    out->guest_addr[gaddr_len] = '\0';

    long gp = strtol(c3 + 1, &end, 10);
    if (!end || *end != '\0' || gp < 1L || gp > 65535L) {
        return false;
    }
    out->guest_port = (uint16_t)gp;
    return true;
}

EthSlirpBackend *eth_slirp_create(const EthSlirpConfig *cfg, char *err_buf, size_t err_cap) {
    if (!emu_winsock_init()) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "Winsock2 initialization failed");
        }
        return NULL;
    }

    uint32_t net_h = UINT32_C(0x0A000200); /* 10.0.2.0 */
    uint32_t mask_h = UINT32_C(0xFFFFFF00); /* /24 */

    if (cfg && cfg->net_cidr && cfg->net_cidr[0] != '\0') {
        if (!parse_ipv4_cidr(cfg->net_cidr, &net_h, &mask_h)) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "invalid IPv4 CIDR '%s' (expected e.g. 10.0.2.0/24)",
                         cfg->net_cidr);
            }
            return NULL;
        }
    }

    EthSlirpBackend *b = (EthSlirpBackend *)calloc(1U, sizeof(*b));
    if (!b) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating libslirp backend");
        }
        return NULL;
    }
    emu_mutex_init(&b->mu);

    struct in_addr vnet  = { .s_addr = htonl(net_h) };
    struct in_addr vmask = { .s_addr = htonl(mask_h) };
    struct in_addr vhost = { .s_addr = htonl(net_h + 2U) };
    struct in_addr vdns  = { .s_addr = htonl(net_h + 3U) };
    struct in_addr vdhcp = { .s_addr = htonl(net_h + 15U) };

    SlirpConfig scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.version = (SLIRP_CONFIG_VERSION_MAX >= 6) ? 6U : 4U;
    scfg.restricted = 0;
    scfg.in_enabled = true;
    scfg.vnetwork = vnet;
    scfg.vnetmask = vmask;
    scfg.vhost = vhost;
    scfg.in6_enabled = false;
    scfg.vhostname = "xl1200";
    scfg.vdhcp_start = vdhcp;
    scfg.vnameserver = vdns;
    scfg.disable_host_loopback = false;

    memset(&b->scb, 0, sizeof(b->scb));
    b->scb.send_packet = slirp_cb_send_packet;
    b->scb.guest_error = slirp_cb_guest_error;
    b->scb.clock_get_ns = slirp_cb_clock_get_ns;
    b->scb.timer_new = slirp_cb_timer_new;
    b->scb.timer_free = slirp_cb_timer_free;
    b->scb.timer_mod = slirp_cb_timer_mod;
    b->scb.register_poll_socket = slirp_cb_register_poll_socket;
    b->scb.unregister_poll_socket = slirp_cb_unregister_poll_socket;
    b->scb.notify = slirp_cb_notify;

    b->slirp = slirp_new(&scfg, &b->scb, b);
    if (!b->slirp) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "slirp_new() initialization failed");
        }
        emu_mutex_destroy(&b->mu);
        free(b);
        return NULL;
    }

    if (cfg && cfg->hostfwds) {
        for (size_t i = 0U; i < cfg->num_hostfwds; i++) {
            const EthSlirpHostFwd *fw = &cfg->hostfwds[i];
            struct in_addr haddr = { .s_addr = htonl(INADDR_LOOPBACK) };
            struct in_addr gaddr = vdhcp;
            if (fw->host_addr[0] != '\0' && inet_pton(AF_INET, fw->host_addr, &haddr) != 1) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "invalid hostfwd host address '%s'", fw->host_addr);
                }
                eth_slirp_destroy(b);
                return NULL;
            }
            if (fw->guest_addr[0] != '\0' && inet_pton(AF_INET, fw->guest_addr, &gaddr) != 1) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "invalid hostfwd guest address '%s'", fw->guest_addr);
                }
                eth_slirp_destroy(b);
                return NULL;
            }
            if (slirp_add_hostfwd(b->slirp, fw->is_udp ? 1 : 0, haddr,
                                  (int)fw->host_port, gaddr, (int)fw->guest_port) < 0) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "slirp_add_hostfwd failed for port %u->%u",
                             (unsigned)fw->host_port, (unsigned)fw->guest_port);
                }
                eth_slirp_destroy(b);
                return NULL;
            }
        }
    }

    char net_s[32];
    char gw_s[32];
    char guest_s[32];
    inet_ntop(AF_INET, &vnet, net_s, sizeof(net_s));
    inet_ntop(AF_INET, &vhost, gw_s, sizeof(gw_s));
    inet_ntop(AF_INET, &vdhcp, guest_s, sizeof(guest_s));
    int prefix_bits = 0;
    for (uint32_t m = mask_h; m != 0U; m <<= 1) {
        prefix_bits++;
    }
    snprintf(b->summary, sizeof(b->summary), "slirp(%s/%d,gw=%s,guest=%s)",
             net_s, prefix_bits, gw_s, guest_s);
    return b;
}

void eth_slirp_destroy(EthSlirpBackend *slirp) {
    if (!slirp) {
        return;
    }
    emu_mutex_lock(&slirp->mu);
    Slirp *inner = slirp->slirp;
    slirp->slirp = NULL;
    free(slirp->pfds);
    slirp->pfds = NULL;
    slirp->pfds_cap = 0U;
    slirp->pfds_len = 0U;
    emu_mutex_unlock(&slirp->mu);

    if (inner) {
        slirp_cleanup(inner);
    }
    emu_mutex_destroy(&slirp->mu);
    free(slirp);
}

void eth_slirp_fill_callbacks(EthSlirpBackend *slirp, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (slirp) {
        out_cb->ctx = slirp;
        out_cb->on_tx_frame = slirp_on_tx_frame;
        out_cb->poll_rx_frame = slirp_poll_rx_frame;
    }
}

const char *eth_slirp_summary(const EthSlirpBackend *slirp) {
    return (slirp && slirp->summary[0] != '\0') ? slirp->summary : "slirp";
}

#else /* !HAVE_LIBSLIRP */

bool eth_slirp_parse_hostfwd(const char *spec, EthSlirpHostFwd *out) {
    (void)spec;
    (void)out;
    return false;
}

EthSlirpBackend *eth_slirp_create(const EthSlirpConfig *cfg, char *err_buf, size_t err_cap) {
    (void)cfg;
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap,
                 "built without libslirp support (install libslirp for pkg-config or enter nix develop)");
    }
    return NULL;
}

void eth_slirp_destroy(EthSlirpBackend *slirp) {
    (void)slirp;
}

void eth_slirp_fill_callbacks(EthSlirpBackend *slirp, EthHostCallbacks *out_cb) {
    (void)slirp;
    if (out_cb) {
        memset(out_cb, 0, sizeof(*out_cb));
    }
}

const char *eth_slirp_summary(const EthSlirpBackend *slirp) {
    (void)slirp;
    return "slirp-disabled";
}

#endif /* HAVE_LIBSLIRP */
