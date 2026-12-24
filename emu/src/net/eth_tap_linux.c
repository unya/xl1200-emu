/* SPDX-License-Identifier: MIT */

#ifdef __linux__
#define _GNU_SOURCE
#endif

/*
 * eth_tap_linux.c — Shell Linux TAP (/dev/net/tun) & AF_PACKET Host Networking
 *
 * Isolates Linux-specific raw Ethernet backends in the host shell so
 * libivory_core (eth_82586.c) stays 100% portable ISO C11 across Linux & Win32.
 */

#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

struct EthTapBackend {
    int  fd;
    int  if_index;
    bool is_packet;
    char ifname[64];
    char summary[128];
};

static bool tap_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthTapBackend *t = (EthTapBackend *)ctx;
    if (!t || t->fd < 0 || !frame || len < 14U) {
        return false;
    }

    ssize_t n;
    if (!t->is_packet) {
        n = write(t->fd, frame, len);
    } else {
        struct sockaddr_ll sll;
        memset(&sll, 0, sizeof(sll));
        sll.sll_family  = AF_PACKET;
        sll.sll_ifindex = t->if_index;
        sll.sll_halen   = 6U;
        memcpy(sll.sll_addr, frame, 6U);
        n = sendto(t->fd, frame, len, 0, (const struct sockaddr *)&sll, sizeof(sll));
    }

    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        return false;
    }
    return true;
}

static int tap_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthTapBackend *t = (EthTapBackend *)ctx;
    if (!t || t->fd < 0 || !dst || cap == 0U) {
        return -1;
    }

    for (unsigned int attempt = 0U; attempt < 16U; attempt++) {
        ssize_t n;
        if (!t->is_packet) {
            n = read(t->fd, dst, cap);
        } else {
            struct sockaddr_ll sll;
            socklen_t slen = sizeof(sll);
            memset(&sll, 0, sizeof(sll));
            n = recvfrom(t->fd, dst, cap, 0, (struct sockaddr *)&sll, &slen);
            if (n > 0 && sll.sll_pkttype == PACKET_OUTGOING) {
                continue;
            }
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        /* Pad short host-originated TAP frames (e.g. 42B ARP) to 60B Ethernet wire minimum */
        if (!t->is_packet && n >= 14 && n < 60 && cap >= 60U) {
            memset(dst + n, 0, (size_t)(60 - n));
            n = 60;
        }
        return (int)n;
    }
    return 0;
}

EthTapBackend *eth_tap_linux_open_tap(const char *ifname, char *err_buf, size_t err_cap) {
    if (ifname == NULL || ifname[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "empty TAP interface name");
        }
        return NULL;
    }
    size_t name_len = strlen(ifname);
    if (name_len >= IFNAMSIZ) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "TAP interface name '%s' exceeds IFNAMSIZ", ifname);
        }
        return NULL;
    }

    int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        if (err_buf && err_cap > 0U) {
            if (errno == ENOENT) {
                snprintf(err_buf, err_cap,
                         "open(/dev/net/tun) failed: %s (ensure the 'tun' kernel module is loaded)",
                         strerror(errno));
            } else if (errno == EPERM || errno == EACCES) {
                snprintf(err_buf, err_cap,
                         "open(/dev/net/tun) failed: %s (check /dev/net/tun permissions or pre-create a persistent TAP: "
                         "ip tuntap add dev %s mode tap user $USER && ip link set %s up)",
                         strerror(errno), ifname, ifname);
            } else {
                snprintf(err_buf, err_cap, "open(/dev/net/tun) failed: %s", strerror(errno));
            }
        }
        return NULL;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    ifr.ifr_flags = (short)(IFF_TAP | IFF_NO_PI);
    memcpy(ifr.ifr_name, ifname, name_len + 1U);

    if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
        if (err_buf && err_cap > 0U) {
            if (errno == EPERM || errno == EACCES) {
                snprintf(err_buf, err_cap,
                         "TAP interface '%s' permission denied (%s); pre-create a user-owned persistent TAP with: "
                         "ip tuntap add dev %s mode tap user $USER && ip link set %s up",
                         ifname, strerror(errno), ifname, ifname);
            } else if (errno == EBUSY) {
                snprintf(err_buf, err_cap,
                         "TAP interface '%s' is already in use (%s); close the other owner or create a separate TAP with: "
                         "ip tuntap add dev %s mode tap user $USER && ip link set %s up",
                         ifname, strerror(errno), ifname, ifname);
            } else if (errno == ENOENT || errno == ENODEV) {
                snprintf(err_buf, err_cap,
                         "TAP interface '%s' not found (%s); create it with: "
                         "ip tuntap add dev %s mode tap user $USER && ip link set %s up",
                         ifname, strerror(errno), ifname, ifname);
            } else {
                snprintf(err_buf, err_cap, "ioctl(TUNSETIFF, %s) failed: %s", ifname, strerror(errno));
            }
        }
        close(fd);
        return NULL;
    }

    EthTapBackend *t = (EthTapBackend *)calloc(1U, sizeof(*t));
    if (!t) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating TAP backend");
        }
        close(fd);
        return NULL;
    }

    t->fd        = fd;
    t->if_index  = -1;
    t->is_packet = false;
    snprintf(t->ifname, sizeof(t->ifname), "%s", ifr.ifr_name);
    snprintf(t->summary, sizeof(t->summary), "tap:%s", t->ifname);
    return t;
}

EthTapBackend *eth_tap_linux_open_packet(const char *ifname, char *err_buf, size_t err_cap) {
    if (ifname == NULL || ifname[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "empty AF_PACKET interface name");
        }
        return NULL;
    }
    size_t name_len = strlen(ifname);
    if (name_len >= IFNAMSIZ) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "AF_PACKET interface name '%s' exceeds IFNAMSIZ", ifname);
        }
        return NULL;
    }

    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (fd < 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "socket(AF_PACKET) failed: %s", strerror(errno));
        }
        return NULL;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "fcntl(O_NONBLOCK) failed: %s", strerror(errno));
        }
        close(fd);
        return NULL;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    memcpy(ifr.ifr_name, ifname, name_len + 1U);
    if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "ioctl(SIOCGIFINDEX, %s) failed: %s",
                     ifname, strerror(errno));
        }
        close(fd);
        return NULL;
    }

    struct sockaddr_ll sll;
    memset(&sll, 0, sizeof(sll));
    sll.sll_family   = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    sll.sll_ifindex  = ifr.ifr_ifindex;
    if (bind(fd, (const struct sockaddr *)&sll, sizeof(sll)) < 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "bind(AF_PACKET, %s) failed: %s", ifname, strerror(errno));
        }
        close(fd);
        return NULL;
    }

    /* Best-effort promiscuous membership + ignore outgoing echoes */
    struct packet_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = ifr.ifr_ifindex;
    mreq.mr_type    = PACKET_MR_PROMISC;
    (void)setsockopt(fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

#ifdef PACKET_IGNORE_OUTGOING
    int ignore_out = 1;
    (void)setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &ignore_out, sizeof(ignore_out));
#endif

    EthTapBackend *t = (EthTapBackend *)calloc(1U, sizeof(*t));
    if (!t) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating AF_PACKET backend");
        }
        close(fd);
        return NULL;
    }

    t->fd        = fd;
    t->if_index  = ifr.ifr_ifindex;
    t->is_packet = true;
    snprintf(t->ifname, sizeof(t->ifname), "%s", ifname);
    snprintf(t->summary, sizeof(t->summary), "veth:%s", t->ifname);
    return t;
}

void eth_tap_linux_fill_callbacks(EthTapBackend *tap, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (tap) {
        out_cb->ctx           = tap;
        out_cb->on_tx_frame   = tap_on_tx_frame;
        out_cb->poll_rx_frame = tap_poll_rx_frame;
    }
}

const char *eth_tap_linux_summary(const EthTapBackend *tap) {
    return (tap && tap->summary[0] != '\0') ? tap->summary : "tap";
}

bool eth_tap_linux_has_rx(const EthTapBackend *tap) {
    if (!tap || tap->fd < 0) {
        return false;
    }
    struct pollfd pfd;
    pfd.fd = tap->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, 0) > 0 && ((pfd.revents & POLLIN) != 0);
}

void eth_tap_linux_close(EthTapBackend *tap) {
    if (!tap) {
        return;
    }
    if (tap->fd >= 0) {
        close(tap->fd);
        tap->fd = -1;
    }
    free(tap);
}

#else /* !__linux__ */

struct EthTapBackend {
    int unused;
};

EthTapBackend *eth_tap_linux_open_tap(const char *ifname, char *err_buf, size_t err_cap) {
    (void)ifname;
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "TAP/AF_PACKET requires Linux; use --eth-user");
    }
    return NULL;
}

EthTapBackend *eth_tap_linux_open_packet(const char *ifname, char *err_buf, size_t err_cap) {
    (void)ifname;
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "TAP/AF_PACKET requires Linux; use --eth-user");
    }
    return NULL;
}

void eth_tap_linux_fill_callbacks(EthTapBackend *tap, EthHostCallbacks *out_cb) {
    (void)tap;
    if (out_cb) {
        memset(out_cb, 0, sizeof(*out_cb));
    }
}

const char *eth_tap_linux_summary(const EthTapBackend *tap) {
    (void)tap;
    return "tap-unsupported";
}

bool eth_tap_linux_has_rx(const EthTapBackend *tap) {
    (void)tap;
    return false;
}

void eth_tap_linux_close(EthTapBackend *tap) {
    (void)tap;
}

#endif /* __linux__ */
