/*
 * SPDX-License-Identifier: MIT
 *
 * eth_pcap.c — Dynamically-Loaded libpcap / Windows Npcap (wpcap.dll) Backend
 *
 * Zero build-time <pcap.h> dependency and zero static link/import of wpcap.dll
 * or libpcap.so: loads the platform library at runtime via emu_dlopen/emu_dlsym
 * and defines the ABI-stable pcap_pkthdr / pcap_if_t structures directly.
 */

#include "emu_os.h"

#ifndef _WIN32
#  include <poll.h>
#  include <sys/time.h>
#endif

#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EMU_PCAP_ERRBUF_SIZE 256U
#define EMU_PCAP_D_IN        1
#define EMU_PCAP_IF_LOOPBACK 0x00000001U
#define EMU_PCAP_MIN_FRAME   60U

typedef struct EmuPcapOpaque EmuPcapOpaque;

typedef struct EmuPcapPkthdr {
    struct timeval ts;
    uint32_t       caplen;
    uint32_t       len;
} EmuPcapPkthdr;

typedef struct EmuPcapIf {
    struct EmuPcapIf *next;
    char             *name;
    char             *description;
    void             *addresses;
    uint32_t          flags;
} EmuPcapIf;

typedef EmuPcapOpaque *(*PcapCreateFn)(const char *source, char *errbuf);
typedef int            (*PcapSetIntFn)(EmuPcapOpaque *p, int val);
typedef int            (*PcapActivateFn)(EmuPcapOpaque *p);
typedef EmuPcapOpaque *(*PcapOpenLiveFn)(const char *device, int snaplen, int promisc,
                                         int to_ms, char *errbuf);
typedef int            (*PcapSetNonblockFn)(EmuPcapOpaque *p, int nonblock, char *errbuf);
typedef int            (*PcapSetDirectionFn)(EmuPcapOpaque *p, int d);
typedef int            (*PcapNextExFn)(EmuPcapOpaque *p, EmuPcapPkthdr **hdr, const uint8_t **data);
typedef int            (*PcapSendPacketFn)(EmuPcapOpaque *p, const uint8_t *buf, int size);
typedef void           (*PcapCloseFn)(EmuPcapOpaque *p);
typedef char          *(*PcapGetErrFn)(EmuPcapOpaque *p);
typedef int            (*PcapGetSelectableFdFn)(EmuPcapOpaque *p);
typedef int            (*PcapFindAllDevsFn)(EmuPcapIf **alldevsp, char *errbuf);
typedef void           (*PcapFreeAllDevsFn)(EmuPcapIf *alldevs);

typedef struct PcapApi {
    void                 *dl;
    PcapCreateFn          create;
    PcapSetIntFn          set_snaplen;
    PcapSetIntFn          set_promisc;
    PcapSetIntFn          set_immediate_mode;
    PcapActivateFn        activate;
    PcapOpenLiveFn        open_live;
    PcapSetNonblockFn     setnonblock;
    PcapSetDirectionFn    setdirection;
    PcapNextExFn          next_ex;
    PcapSendPacketFn      sendpacket;
    PcapCloseFn           close_fn;
    PcapGetErrFn          geterr;
    PcapGetSelectableFdFn get_selectable_fd;
    PcapFindAllDevsFn     findalldevs;
    PcapFreeAllDevsFn     freealldevs;
} PcapApi;

struct EthPcap {
    PcapApi        api;
    EmuPcapOpaque *handle;
    int            selectable_fd;
    uint8_t        guest_mac[6];
    bool           has_guest_mac;
    char           summary[128];
};

static void pcap_load_sym(void *dl, const char *name, void *dst_fn_ptr) {
    void *sym = emu_dlsym(dl, name);
    memcpy(dst_fn_ptr, &sym, sizeof(sym));
}

static void *pcap_dlopen_platform(char *err_buf, size_t err_cap) {
#if defined(_WIN32)
    char npcap_path[512];
    DWORD sys_len = GetSystemDirectoryA(npcap_path, (UINT)(sizeof(npcap_path) - 32U));
    if (sys_len > 0U && sys_len < sizeof(npcap_path) - 32U) {
        snprintf(npcap_path + sys_len, sizeof(npcap_path) - (size_t)sys_len, "\\Npcap\\wpcap.dll");
        void *h = emu_dlopen(npcap_path);
        if (h) {
            return h;
        }
    }
    void *h = emu_dlopen("wpcap.dll");
    if (h) {
        return h;
    }
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap,
                 "Npcap/WinPcap (wpcap.dll) not found; install Npcap (https://npcap.com) or use --eth-user");
    }
    return NULL;
#elif defined(__APPLE__)
    const char *candidates[] = {
        "/usr/lib/libpcap.A.dylib",
        "libpcap.dylib"
    };
    for (size_t i = 0U; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        void *h = emu_dlopen(candidates[i]);
        if (h) {
            return h;
        }
    }
    if (err_buf && err_cap > 0U) {
        char dlerr[160];
        emu_dlerror_str(dlerr, sizeof(dlerr));
        snprintf(err_buf, err_cap, "failed to load libpcap.dylib: %.160s", dlerr);
    }
    return NULL;
#else
    const char *candidates[] = {
        "libpcap.so.1",
        "libpcap.so"
    };
    for (size_t i = 0U; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        void *h = emu_dlopen(candidates[i]);
        if (h) {
            return h;
        }
    }
    if (err_buf && err_cap > 0U) {
        char dlerr[160];
        emu_dlerror_str(dlerr, sizeof(dlerr));
        snprintf(err_buf, err_cap,
                 "libpcap not found (tried libpcap.so.1, libpcap.so): %.160s", dlerr);
    }
    return NULL;
#endif
}

static bool pcap_load_api(PcapApi *api, char *err_buf, size_t err_cap) {
    memset(api, 0, sizeof(*api));
    api->dl = pcap_dlopen_platform(err_buf, err_cap);
    if (!api->dl) {
        return false;
    }

    pcap_load_sym(api->dl, "pcap_create",             &api->create);
    pcap_load_sym(api->dl, "pcap_set_snaplen",        &api->set_snaplen);
    pcap_load_sym(api->dl, "pcap_set_promisc",        &api->set_promisc);
    pcap_load_sym(api->dl, "pcap_set_immediate_mode", &api->set_immediate_mode);
    pcap_load_sym(api->dl, "pcap_activate",           &api->activate);
    pcap_load_sym(api->dl, "pcap_open_live",          &api->open_live);
    pcap_load_sym(api->dl, "pcap_setnonblock",        &api->setnonblock);
    pcap_load_sym(api->dl, "pcap_setdirection",       &api->setdirection);
    pcap_load_sym(api->dl, "pcap_next_ex",            &api->next_ex);
    pcap_load_sym(api->dl, "pcap_sendpacket",         &api->sendpacket);
    pcap_load_sym(api->dl, "pcap_close",              &api->close_fn);
    pcap_load_sym(api->dl, "pcap_geterr",             &api->geterr);
    pcap_load_sym(api->dl, "pcap_get_selectable_fd",  &api->get_selectable_fd);
    pcap_load_sym(api->dl, "pcap_findalldevs",        &api->findalldevs);
    pcap_load_sym(api->dl, "pcap_freealldevs",        &api->freealldevs);
    return true;
}

static bool pcap_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthPcap *p = (EthPcap *)ctx;
    if (!p || !p->handle || !p->api.sendpacket || !frame || len < 14U) {
        return false;
    }
    return p->api.sendpacket(p->handle, frame, (int)len) == 0;
}

static int pcap_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthPcap *p = (EthPcap *)ctx;
    if (!p || !p->handle || !p->api.next_ex || !dst || cap == 0U) {
        return -1;
    }

    for (unsigned int attempt = 0U; attempt < 16U; attempt++) {
        EmuPcapPkthdr *hdr = NULL;
        const uint8_t *data = NULL;
        int rc = p->api.next_ex(p->handle, &hdr, &data);
        if (rc == 0) {
            return 0;
        }
        if (rc < 0) {
            return -1;
        }
        if (rc != 1 || !hdr || !data || hdr->caplen < 14U) {
            continue;
        }

        /* Drop source-MAC echo frames (essential on Windows Npcap and helpful everywhere) */
        if (p->has_guest_mac && memcmp(data + 6, p->guest_mac, 6U) == 0) {
            continue;
        }

        size_t copy_len = ((size_t)hdr->caplen <= cap) ? (size_t)hdr->caplen : cap;
        memcpy(dst, data, copy_len);
        if (copy_len < EMU_PCAP_MIN_FRAME && cap >= EMU_PCAP_MIN_FRAME) {
            memset(dst + copy_len, 0, EMU_PCAP_MIN_FRAME - copy_len);
            copy_len = EMU_PCAP_MIN_FRAME;
        }
        return (int)copy_len;
    }

    return 0;
}

EthPcap *eth_pcap_open(const char *ifname, const uint8_t guest_mac[6],
                       char *err_buf, size_t err_cap) {
    if (!ifname || ifname[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "empty PCAP interface name");
        }
        return NULL;
    }

    PcapApi api;
    if (!pcap_load_api(&api, err_buf, err_cap)) {
        return NULL;
    }

    bool has_create_path = (api.create && api.set_snaplen && api.set_promisc && api.activate);
    if ((!has_create_path && !api.open_live) ||
        !api.setnonblock || !api.next_ex || !api.sendpacket || !api.close_fn) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "loaded libpcap is missing required symbols");
        }
        emu_dlclose(api.dl);
        return NULL;
    }

    char pcap_err[EMU_PCAP_ERRBUF_SIZE];
    memset(pcap_err, 0, sizeof(pcap_err));
    EmuPcapOpaque *handle = NULL;

    if (has_create_path) {
        handle = api.create(ifname, pcap_err);
        if (!handle) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "pcap_create(%s) failed: %.192s", ifname, pcap_err);
            }
            emu_dlclose(api.dl);
            return NULL;
        }
        (void)api.set_snaplen(handle, 2048);
        (void)api.set_promisc(handle, 1);
        if (api.set_immediate_mode) {
            (void)api.set_immediate_mode(handle, 1);
        }
        int act = api.activate(handle);
        if (act < 0) {
            const char *detail = api.geterr ? api.geterr(handle) : "pcap_activate failed";
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "pcap_activate(%s) failed (%d): %.192s",
                         ifname, act, detail ? detail : "");
            }
            api.close_fn(handle);
            emu_dlclose(api.dl);
            return NULL;
        }
    } else {
        handle = api.open_live(ifname, 2048, 1, 1, pcap_err);
        if (!handle) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "pcap_open_live(%s) failed: %.192s", ifname, pcap_err);
            }
            emu_dlclose(api.dl);
            return NULL;
        }
    }

    if (api.setnonblock(handle, 1, pcap_err) != 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "pcap_setnonblock(%s) failed: %.192s", ifname, pcap_err);
        }
        api.close_fn(handle);
        emu_dlclose(api.dl);
        return NULL;
    }

#ifdef __linux__
    if (api.setdirection) {
        (void)api.setdirection(handle, EMU_PCAP_D_IN);
    }
#endif

    EthPcap *p = (EthPcap *)calloc(1U, sizeof(*p));
    if (!p) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating EthPcap");
        }
        api.close_fn(handle);
        emu_dlclose(api.dl);
        return NULL;
    }

    p->api           = api;
    p->handle        = handle;
    p->selectable_fd = -1;
#ifndef _WIN32
    if (api.get_selectable_fd) {
        p->selectable_fd = api.get_selectable_fd(handle);
    }
#endif
    if (guest_mac != NULL) {
        uint8_t or_bits = 0U;
        for (size_t i = 0U; i < 6U; i++) {
            p->guest_mac[i] = guest_mac[i];
            or_bits |= guest_mac[i];
        }
        p->has_guest_mac = (or_bits != 0U);
    }

    snprintf(p->summary, sizeof(p->summary), "pcap:%.112s", ifname);
    return p;
}

void eth_pcap_close(EthPcap *p) {
    if (!p) {
        return;
    }
    if (p->handle && p->api.close_fn) {
        p->api.close_fn(p->handle);
        p->handle = NULL;
    }
    if (p->api.dl) {
        emu_dlclose(p->api.dl);
        p->api.dl = NULL;
    }
    free(p);
}

void eth_pcap_callbacks(EthPcap *p, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (p) {
        out_cb->ctx           = p;
        out_cb->on_tx_frame   = pcap_on_tx_frame;
        out_cb->poll_rx_frame = pcap_poll_rx_frame;
    }
}

bool eth_pcap_has_rx(EthPcap *p) {
    if (!p || !p->handle) {
        return false;
    }
#ifndef _WIN32
    if (p->selectable_fd >= 0) {
        struct pollfd pfd;
        pfd.fd      = p->selectable_fd;
        pfd.events  = POLLIN;
        pfd.revents = 0;
        return poll(&pfd, 1, 0) > 0 && ((pfd.revents & POLLIN) != 0);
    }
#endif
    return false;
}

const char *eth_pcap_summary(const EthPcap *p) {
    return (p && p->summary[0] != '\0') ? p->summary : "pcap";
}

size_t eth_pcap_list_interfaces(EthIfInfo *out, size_t cap, char *err_buf, size_t err_cap) {
    PcapApi api;
    if (!pcap_load_api(&api, err_buf, err_cap)) {
        return 0U;
    }
    if (!api.findalldevs || !api.freealldevs) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "loaded libpcap does not export pcap_findalldevs");
        }
        emu_dlclose(api.dl);
        return 0U;
    }

    char pcap_err[EMU_PCAP_ERRBUF_SIZE];
    memset(pcap_err, 0, sizeof(pcap_err));
    EmuPcapIf *devs = NULL;
    if (api.findalldevs(&devs, pcap_err) != 0) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "pcap_findalldevs failed: %.192s", pcap_err);
        }
        emu_dlclose(api.dl);
        return 0U;
    }

    size_t count = 0U;
    for (const EmuPcapIf *d = devs; d != NULL && count < cap; d = d->next) {
        if (!d->name || d->name[0] == '\0') {
            continue;
        }
        if (out) {
            memset(&out[count], 0, sizeof(out[count]));
            snprintf(out[count].name, sizeof(out[count].name), "%s", d->name);
            if (d->description && d->description[0] != '\0') {
                snprintf(out[count].description, sizeof(out[count].description), "%s", d->description);
            }
            out[count].is_loopback = ((d->flags & EMU_PCAP_IF_LOOPBACK) != 0U);
        }
        count++;
    }

    if (devs) {
        api.freealldevs(devs);
    }
    emu_dlclose(api.dl);
    return count;
}
