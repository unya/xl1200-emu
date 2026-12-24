/*
 * SPDX-License-Identifier: MIT
 *
 * eth_mux.c — Shell EtherType Multiplexer (IP/libslirp + Chaosnet/CHUDP)
 *
 * Splits guest TX frames by EtherType (and ARP protocol type) between an
 * optional IP backend (e.g. libslirp) and an optional Chaosnet backend
 * (e.g. eth_chaos_udp), and polls RX frames in alternating round-robin order
 * so neither protocol starves.
 */

#include "ivory_shell.h"

#include <stdlib.h>
#include <string.h>

struct EthMux {
    EthHostCallbacks ip_cb;
    bool           (*ip_has_rx)(void *ctx);
    bool             has_ip;

    EthHostCallbacks chaos_cb;
    bool           (*chaos_has_rx)(void *ctx);
    bool             has_chaos;

    bool             prefer_chaos;
};

static bool mux_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthMux *m = (EthMux *)ctx;
    if (!m || !frame || len < 14U) {
        return false;
    }

    uint16_t ethertype = (uint16_t)(((uint16_t)frame[12] << 8) | (uint16_t)frame[13]);

    if (ethertype == 0x0804U) {
        if (m->has_chaos && m->chaos_cb.on_tx_frame) {
            return m->chaos_cb.on_tx_frame(m->chaos_cb.ctx, frame, len);
        }
        return true;
    }

    if (ethertype == 0x0806U) {
        /* Route Chaosnet ARP (ptype == 0x0804) to Chaos backend; IPv4 ARP to IP backend */
        if (len >= 18U && frame[16] == 0x08U && frame[17] == 0x04U) {
            if (m->has_chaos && m->chaos_cb.on_tx_frame) {
                return m->chaos_cb.on_tx_frame(m->chaos_cb.ctx, frame, len);
            }
            return true;
        }
        if (m->has_ip && m->ip_cb.on_tx_frame) {
            return m->ip_cb.on_tx_frame(m->ip_cb.ctx, frame, len);
        }
        return true;
    }

    if (ethertype == 0x0800U || ethertype == 0x86DDU) {
        if (m->has_ip && m->ip_cb.on_tx_frame) {
            return m->ip_cb.on_tx_frame(m->ip_cb.ctx, frame, len);
        }
        return true;
    }

    return true;
}

static int mux_poll_one(const EthHostCallbacks *cb, bool enabled, uint8_t *dst, size_t cap) {
    if (!enabled || !cb || !cb->poll_rx_frame) {
        return 0;
    }
    return cb->poll_rx_frame(cb->ctx, dst, cap);
}

static int mux_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthMux *m = (EthMux *)ctx;
    if (!m || !dst || cap == 0U) {
        return -1;
    }

    bool first_chaos = m->prefer_chaos;
    m->prefer_chaos = !m->prefer_chaos;

    if (first_chaos) {
        int n = mux_poll_one(&m->chaos_cb, m->has_chaos, dst, cap);
        if (n > 0) {
            return n;
        }
        int n2 = mux_poll_one(&m->ip_cb, m->has_ip, dst, cap);
        if (n2 > 0) {
            return n2;
        }
        return (n < 0 && n2 < 0) ? -1 : 0;
    } else {
        int n = mux_poll_one(&m->ip_cb, m->has_ip, dst, cap);
        if (n > 0) {
            return n;
        }
        int n2 = mux_poll_one(&m->chaos_cb, m->has_chaos, dst, cap);
        if (n2 > 0) {
            return n2;
        }
        return (n < 0 && n2 < 0) ? -1 : 0;
    }
}

EthMux *eth_mux_create(const EthHostCallbacks *ip_cb,
                       bool (*ip_has_rx)(void *ctx),
                       const EthHostCallbacks *chaos_cb,
                       bool (*chaos_has_rx)(void *ctx)) {
    EthMux *m = (EthMux *)calloc(1U, sizeof(*m));
    if (!m) {
        return NULL;
    }

    if (ip_cb && (ip_cb->on_tx_frame || ip_cb->poll_rx_frame)) {
        m->ip_cb     = *ip_cb;
        m->ip_has_rx = ip_has_rx;
        m->has_ip    = true;
    }

    if (chaos_cb && (chaos_cb->on_tx_frame || chaos_cb->poll_rx_frame)) {
        m->chaos_cb     = *chaos_cb;
        m->chaos_has_rx = chaos_has_rx;
        m->has_chaos    = true;
    }

    m->prefer_chaos = true;
    return m;
}

void eth_mux_destroy(EthMux *m) {
    free(m);
}

void eth_mux_callbacks(EthMux *m, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (m) {
        out_cb->ctx           = m;
        out_cb->on_tx_frame   = mux_on_tx_frame;
        out_cb->poll_rx_frame = mux_poll_rx_frame;
    }
}

bool eth_mux_has_rx(EthMux *m) {
    if (!m) {
        return false;
    }
    if (m->has_chaos && m->chaos_has_rx && m->chaos_has_rx(m->chaos_cb.ctx)) {
        return true;
    }
    if (m->has_ip && m->ip_has_rx && m->ip_has_rx(m->ip_cb.ctx)) {
        return true;
    }
    return false;
}
