/*
 * SPDX-License-Identifier: MIT
 *
 * pv_rpc_host.c — XL1200 IVPV Host RPC Engine, Sandboxed Zero-Copy HOST: DMA
 *                 Filesystem, Host Clipboard/Time Service, and External RPC
 *                 Sidecar Proxy (AF_UNIX / Win32 Named Pipe / Dual-Stack TCP)
 *
 * Host-shell module (SHELL_SRCS): strictly decoupled from libivory_core.so
 * (all core interactions go through PvRpcHostCallbacks / IvpvHostCallbacks)
 * and zero direct SDL3 dependency (clipboard hooks are supplied by shell).
 * Portable across Linux/POSIX and Windows MinGW-w64 via emu_os.h, emu_io.h,
 * and emu_ipc.h.
 *
 * Reference: docs/genera-pv.md (§3.4 & §3.4b)
 */

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_pv_host.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#  include <direct.h>
#else
#  include <dirent.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

#define PV_FS_MAX_OPEN_FILES     64U
#define PV_FS_DMA_CHUNK_BYTES    16384U
#define PV_SIDECAR_MAX_CLIENTS   8U
#define PV_SIDECAR_MAX_MODULES   32U
#define PV_RPC_MAX_INFLIGHT_G2S  64U /* Guest -> Sidecar in-flight calls */
#define PV_RPC_MAX_INFLIGHT_H2G  64U /* Host/Sidecar -> Guest in-flight calls */
#define PV_SIDECAR_RX_CAP        (PV_SIDECAR_HEADER_BYTES + PV_SIDECAR_MAX_PAYLOAD_BYTES)
#define PV_PATH_BUF_CAP          1024U

typedef struct PvOpenFile {
    bool     in_use;
    bool     can_read;
    bool     can_write;
    FILE    *fp;
    uint32_t handle_id;
} PvOpenFile;

typedef struct PvSidecarClient {
    bool        active;
    EmuEndpoint ep;
    uint8_t    *rx_buf;
    size_t      rx_len;
    size_t      rx_cap;
} PvSidecarClient;

typedef struct PvSidecarModule {
    bool     in_use;
    uint32_t module_id;
    int      client_idx;
    char     name[64];
} PvSidecarModule;

typedef struct PvInflightG2S {
    bool     in_use;
    uint32_t call_id;
    uint32_t module_id;
    uint32_t proc_id;
    uint32_t guest_buf_idx;
    int      client_idx;
} PvInflightG2S;

typedef struct PvInflightH2G {
    bool               in_use;
    uint32_t           host_call_id;
    uint32_t           client_call_id;
    uint32_t           module_id;
    uint32_t           proc_id;
    uint32_t           guest_buf_idx;
    int                client_idx; /* >=0 sidecar client; -1 direct C callback */
    PvRpcReplyCallback cb;
    void              *user_ctx;
} PvInflightH2G;

typedef struct PvPendingClipRpc {
    bool     pending;
    bool     is_set;
    uint32_t call_id;
    uint32_t module_id;
    uint32_t proc_id;
    uint32_t guest_buf_idx;
    char    *set_text;
    size_t   set_len;
} PvPendingClipRpc;

typedef struct PvPendingClipMmio {
    bool     pending;
    uint32_t op_word;
    uint32_t buf_addr;
    uint32_t len_or_cap;
} PvPendingClipMmio;

typedef struct PvChanInfo {
    bool     valid;
    bool     use_vma;
    uint32_t header_addr;
    uint32_t g2h_call_q;
    uint32_t h2g_reply_q;
    uint32_t h2g_call_q;
    uint32_t g2h_reply_q;
    uint32_t pool_base;
    uint32_t pool_buf_words;
    uint32_t pool_count;
    uint32_t h2g_pool_start;
    uint32_t max_payload_bytes;
} PvChanInfo;

struct PvRpcHost {
    IvoryMem           *mem;
    PvRpcHostCallbacks  cb;
    bool                clipboard_main_thread_only;
    uint32_t            ivpv_ctrl;
    uint32_t            chan_addr_reg;
    PvChanInfo          chan;

    /* Sandboxed HOST: filesystem root & open file table */
    bool                fs_root_enabled;
    char                fs_root_canon[PV_PATH_BUF_CAP];
    PvOpenFile          files[PV_FS_MAX_OPEN_FILES];
    uint32_t            next_handle_id;

    /* External RPC Sidecar listener & clients */
    bool                sidecar_is_tcp;
    bool                sidecar_active;
    EmuLocalServer      local_srv;
    EmuTcpListener      tcp_srv;
    char                sidecar_endpoint[EMU_IPC_PATH_CAP];
    PvSidecarClient     clients[PV_SIDECAR_MAX_CLIENTS];
    PvSidecarModule     modules[PV_SIDECAR_MAX_MODULES];

    /* In-flight tracking & host-side packet buffer allocation */
    PvInflightG2S       inflight_g2s[PV_RPC_MAX_INFLIGHT_G2S];
    PvInflightH2G       inflight_h2g[PV_RPC_MAX_INFLIGHT_H2G];
    bool                h2g_buf_busy[PV_RPC_POOL_MAX_COUNT];
    uint32_t            next_host_call_id;

    /* Deferred SDL3 Main-Thread clipboard operations */
    PvPendingClipRpc    pending_clip_rpc;
    PvPendingClipMmio   pending_clip_mmio;

    /* Diagnostic counters */
    uint64_t            g2h_calls_total;
    uint64_t            h2g_calls_total;
    uint64_t            dma_bytes_read;
    uint64_t            dma_bytes_written;
    uint64_t            sandbox_rejections;
};

/* ========================================================================== *
 * Little-Endian Byte Codec & Wire Buffer Helpers                             *
 * ========================================================================== */

static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t get_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

typedef struct WireReader {
    const uint8_t *data;
    uint32_t       len;
    uint32_t       pos;
} WireReader;

typedef struct WireWriter {
    uint8_t  *data;
    uint32_t  cap;
    uint32_t  len;
    bool      overflow;
} WireWriter;

static bool wr_read_u32(WireReader *r, uint32_t *out) {
    if (r->len - r->pos < 4U) {
        return false;
    }
    *out = get_le32(r->data + r->pos);
    r->pos += 4U;
    return true;
}

static bool wr_read_string(WireReader *r, char *dst, size_t dst_cap, uint32_t *out_len) {
    uint32_t slen = 0U;
    if (!wr_read_u32(r, &slen)) {
        return false;
    }
    uint32_t padded = (slen + 3U) & ~UINT32_C(3);
    if (padded < slen || padded > r->len - r->pos) {
        return false;
    }
    if (dst != NULL) {
        if (dst_cap == 0U || (size_t)slen >= dst_cap) {
            return false;
        }
        if (slen > 0U) {
            memcpy(dst, r->data + r->pos, (size_t)slen);
        }
        dst[slen] = '\0';
    }
    r->pos += padded;
    if (out_len != NULL) {
        *out_len = slen;
    }
    return true;
}

static void ww_write_u32(WireWriter *w, uint32_t v) {
    if (w->overflow || w->cap - w->len < 4U) {
        w->overflow = true;
        return;
    }
    put_le32(w->data + w->len, v);
    w->len += 4U;
}

static void ww_write_bytes(WireWriter *w, const void *src, uint32_t slen) {
    uint32_t padded = (slen + 3U) & ~UINT32_C(3);
    if (w->overflow || padded < slen || w->cap - w->len < 4U + padded) {
        w->overflow = true;
        return;
    }
    put_le32(w->data + w->len, slen);
    w->len += 4U;
    if (slen > 0U && src != NULL) {
        memcpy(w->data + w->len, src, (size_t)slen);
    }
    for (uint32_t i = slen; i < padded; i++) {
        w->data[w->len + i] = 0U;
    }
    w->len += padded;
}

static void ww_write_cstr(WireWriter *w, const char *s) {
    const char *str = (s != NULL) ? s : "";
    size_t len = strlen(str);
    if (len > UINT32_MAX - 4U) {
        w->overflow = true;
        return;
    }
    ww_write_bytes(w, str, (uint32_t)len);
}

/* ========================================================================== *
 * Genera si:*unix-translation-table* 6-Byte Mapping                          *
 * ========================================================================== */

static inline uint8_t xlate_unix_to_lispm(uint8_t b) {
    switch (b) {
    case 0x0AU: return 0x8DU; /* LF  -> #\Return    */
    case 0x09U: return 0x89U; /* TAB -> #\Tab       */
    case 0x08U: return 0x88U; /* BS  -> #\Backspace */
    case 0x0CU: return 0x8CU; /* FF  -> #\Page      */
    case 0x0DU: return 0x8AU; /* CR  -> #\Line      */
    case 0x7FU: return 0x87U; /* DEL -> #\Rubout    */
    default:    return b;
    }
}

static inline uint8_t xlate_lispm_to_unix(uint8_t b) {
    switch (b) {
    case 0x8DU: return 0x0AU; /* #\Return    -> LF  */
    case 0x89U: return 0x09U; /* #\Tab       -> TAB */
    case 0x88U: return 0x08U; /* #\Backspace -> BS  */
    case 0x8CU: return 0x0CU; /* #\Page      -> FF  */
    case 0x8AU: return 0x0DU; /* #\Line      -> CR  */
    case 0x87U: return 0x7FU; /* #\Rubout    -> DEL */
    default:    return b;
    }
}

/* ========================================================================== *
 * Guest Wired Memory Access (Raw PMA & Per-256-Word Page VMA Translation)    *
 * ========================================================================== */

static bool pv_resolve_guest_addr(const PvRpcHost *host, uint32_t addr,
                                  bool is_vma, uint32_t *out_pma) {
    if (is_vma) {
        if (host->cb.resolve_vma != NULL) {
            return host->cb.resolve_vma(host->cb.ctx, addr, out_pma);
        }
        /* Zone 31 direct VMA=PMA fallback when no PHT callback is bound */
        if (((addr >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            *out_pma = addr & IVORY_VMA_EQUALS_PMA_MASK;
            return true;
        }
        return false;
    }
    *out_pma = addr;
    return true;
}

static bool pv_read_pma_word(const PvRpcHost *host, uint32_t pma, IvoryWord *out) {
    if (host->mem != NULL && host->mem->ram != NULL && pma < host->mem->ram_words) {
        *out = host->mem->ram[(size_t)pma];
        return true;
    }
    if (host->cb.raw_read_pma != NULL) {
        return host->cb.raw_read_pma(host->cb.ctx, pma, out);
    }
    return false;
}

static bool pv_write_pma_word(const PvRpcHost *host, uint32_t pma, IvoryWord val) {
    if (host->mem != NULL && host->mem->ram != NULL && pma < host->mem->ram_words) {
        host->mem->ram[(size_t)pma] = val;
        if (host->cb.mark_ram_dirty != NULL) {
            host->cb.mark_ram_dirty(host->cb.ctx, pma, 1U);
        }
        return true;
    }
    if (host->cb.raw_write_pma != NULL) {
        return host->cb.raw_write_pma(host->cb.ctx, pma, val);
    }
    return false;
}

static bool pv_guest_read_u32(const PvRpcHost *host, uint32_t addr, bool is_vma, uint32_t *out) {
    uint32_t pma = 0U;
    if (!pv_resolve_guest_addr(host, addr, is_vma, &pma)) {
        return false;
    }
    IvoryWord w;
    if (!pv_read_pma_word(host, pma, &w)) {
        return false;
    }
    *out = w.q.pointer;
    return true;
}

static bool pv_guest_write_u32(const PvRpcHost *host, uint32_t addr, bool is_vma, uint32_t val) {
    uint32_t pma = 0U;
    if (!pv_resolve_guest_addr(host, addr, is_vma, &pma)) {
        return false;
    }
    return pv_write_pma_word(host, pma, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val));
}

static bool pv_guest_read_words(const PvRpcHost *host, uint32_t base_addr,
                                bool is_vma, uint32_t *dst, uint32_t word_count) {
    uint32_t done = 0U;
    while (done < word_count) {
        uint32_t cur_addr = base_addr + done;
        uint32_t rem = word_count - done;
        uint32_t in_page = cur_addr & (IVORY_PAGE_SIZE_WORDS - 1U);
        uint32_t chunk = IVORY_PAGE_SIZE_WORDS - in_page;
        if (chunk > rem) {
            chunk = rem;
        }
        uint32_t pma = 0U;
        if (!pv_resolve_guest_addr(host, cur_addr, is_vma, &pma)) {
            return false;
        }
        if (host->mem != NULL && host->mem->ram != NULL &&
            (uint64_t)pma + (uint64_t)chunk <= (uint64_t)host->mem->ram_words) {
            const IvoryWord *src = &host->mem->ram[(size_t)pma];
            for (uint32_t i = 0U; i < chunk; i++) {
                dst[done + i] = src[i].q.pointer;
            }
        } else {
            for (uint32_t i = 0U; i < chunk; i++) {
                IvoryWord w;
                if (!pv_read_pma_word(host, pma + i, &w)) {
                    return false;
                }
                dst[done + i] = w.q.pointer;
            }
        }
        done += chunk;
    }
    return true;
}

static bool pv_guest_write_words_dtp(const PvRpcHost *host, uint32_t base_addr,
                                     bool is_vma, IvoryDataType dtp,
                                     const uint32_t *src, uint32_t word_count) {
    uint32_t done = 0U;
    while (done < word_count) {
        uint32_t cur_addr = base_addr + done;
        uint32_t rem = word_count - done;
        uint32_t in_page = cur_addr & (IVORY_PAGE_SIZE_WORDS - 1U);
        uint32_t chunk = IVORY_PAGE_SIZE_WORDS - in_page;
        if (chunk > rem) {
            chunk = rem;
        }
        uint32_t pma = 0U;
        if (!pv_resolve_guest_addr(host, cur_addr, is_vma, &pma)) {
            return false;
        }
        if (host->mem != NULL && host->mem->ram != NULL &&
            (uint64_t)pma + (uint64_t)chunk <= (uint64_t)host->mem->ram_words) {
            IvoryWord *dst = &host->mem->ram[(size_t)pma];
            for (uint32_t i = 0U; i < chunk; i++) {
                dst[i] = ivory_make_word(IVORY_CDR_NEXT, dtp, src[done + i]);
            }
            if (host->cb.mark_ram_dirty != NULL) {
                host->cb.mark_ram_dirty(host->cb.ctx, pma, chunk);
            }
        } else {
            for (uint32_t i = 0U; i < chunk; i++) {
                if (!pv_write_pma_word(host, pma + i,
                                       ivory_make_word(IVORY_CDR_NEXT, dtp, src[done + i]))) {
                    return false;
                }
            }
        }
        done += chunk;
    }
    return true;
}

static bool pv_guest_read_packed_bytes(const PvRpcHost *host, uint32_t base_addr,
                                       bool is_vma, uint8_t *dst, uint32_t byte_len) {
    uint32_t nwords = (byte_len + 3U) >> 2;
    uint32_t word_buf[256];
    uint32_t wdone = 0U;
    while (wdone < nwords) {
        uint32_t chunk = nwords - wdone;
        if (chunk > 256U) {
            chunk = 256U;
        }
        if (!pv_guest_read_words(host, base_addr + wdone, is_vma, word_buf, chunk)) {
            return false;
        }
        for (uint32_t i = 0U; i < chunk; i++) {
            uint32_t b_off = (wdone + i) * 4U;
            uint32_t w = word_buf[i];
            for (uint32_t b = 0U; b < 4U && b_off + b < byte_len; b++) {
                dst[b_off + b] = (uint8_t)((w >> (b * 8U)) & 0xFFU);
            }
        }
        wdone += chunk;
    }
    return true;
}

static bool pv_guest_write_packed_bytes(const PvRpcHost *host, uint32_t base_addr,
                                        bool is_vma, const uint8_t *src, uint32_t byte_len) {
    uint32_t nwords = (byte_len + 3U) >> 2;
    uint32_t word_buf[256];
    uint32_t wdone = 0U;
    while (wdone < nwords) {
        uint32_t chunk = nwords - wdone;
        if (chunk > 256U) {
            chunk = 256U;
        }
        for (uint32_t i = 0U; i < chunk; i++) {
            uint32_t b_off = (wdone + i) * 4U;
            uint32_t w = 0U;
            for (uint32_t b = 0U; b < 4U && b_off + b < byte_len; b++) {
                w |= ((uint32_t)src[b_off + b]) << (b * 8U);
            }
            word_buf[i] = w;
        }
        if (!pv_guest_write_words_dtp(host, base_addr + wdone, is_vma, DTP_FIXNUM, word_buf, chunk)) {
            return false;
        }
        wdone += chunk;
    }
    return true;
}

/* ========================================================================== *
 * Host Time & Status Synchronization                                         *
 * ========================================================================== */

static uint64_t pv_host_mono_us(void *ctx) {
    (void)ctx;
    return emu_mono_ns() / UINT64_C(1000);
}

static bool pv_host_wall_time(void *ctx, uint64_t *out_sec,
                              uint32_t *out_nsec, int32_t *out_tz_min) {
    (void)ctx;
    uint64_t sec = 0U;
    uint32_t nsec = 0U;
    int32_t tz_min = 0;

#if defined(_WIN32)
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart  = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    /* Windows FILETIME epoch 1601-01-01 -> Unix epoch 1970-01-01 (11644473600 s) */
    const uint64_t epoch_diff_100ns = UINT64_C(116444736000000000);
    if (uli.QuadPart >= epoch_diff_100ns) {
        uint64_t unix_100ns = uli.QuadPart - epoch_diff_100ns;
        sec  = unix_100ns / UINT64_C(10000000);
        nsec = (uint32_t)((unix_100ns % UINT64_C(10000000)) * UINT64_C(100));
    }
    TIME_ZONE_INFORMATION tzi;
    DWORD tz_rc = GetTimeZoneInformation(&tzi);
    LONG bias = tzi.Bias;
    if (tz_rc == TIME_ZONE_ID_DAYLIGHT) {
        bias += tzi.DaylightBias;
    } else if (tz_rc == TIME_ZONE_ID_STANDARD) {
        bias += tzi.StandardBias;
    }
    /* Win32 Bias is UTC = local + Bias => local - UTC = -Bias */
    tz_min = -(int32_t)bias;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        sec  = (ts.tv_sec > 0) ? (uint64_t)ts.tv_sec : 0U;
        nsec = (ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000L) ? (uint32_t)ts.tv_nsec : 0U;
    } else {
        time_t now = time(NULL);
        sec = (now > 0) ? (uint64_t)now : 0U;
    }
    time_t tnow = (time_t)sec;
    struct tm loc_tm;
    struct tm utc_tm;
    if (localtime_r(&tnow, &loc_tm) != NULL && gmtime_r(&tnow, &utc_tm) != NULL) {
        int32_t day_diff = loc_tm.tm_yday - utc_tm.tm_yday;
        if (day_diff > 1) {
            day_diff = -1;
        } else if (day_diff < -1) {
            day_diff = 1;
        }
        int32_t loc_min = loc_tm.tm_hour * 60 + loc_tm.tm_min;
        int32_t utc_min = utc_tm.tm_hour * 60 + utc_tm.tm_min;
        tz_min = day_diff * 1440 + (loc_min - utc_min);
    }
#endif

    if (out_sec != NULL) {
        *out_sec = sec;
    }
    if (out_nsec != NULL) {
        *out_nsec = nsec;
    }
    if (out_tz_min != NULL) {
        *out_tz_min = tz_min;
    }
    return true;
}

static void pv_update_rpc_status(PvRpcHost *host) {
    if (host == NULL || host->cb.set_rpc_status == NULL) {
        return;
    }
    uint32_t bits = PV_RPC_STATUS_HOST_READY;
    if (host->chan.valid) {
        bits |= PV_RPC_STATUS_CHAN_VALID;
    }
    if (host->fs_root_enabled) {
        bits |= PV_RPC_STATUS_FS_READY;
    }
    if (host->sidecar_active) {
        bits |= PV_RPC_STATUS_SIDECAR_READY;
    }
    host->cb.set_rpc_status(host->cb.ctx, bits);
}

/* ========================================================================== *
 * Strict Root-Directory Path Sandboxing (HOST:)                              *
 * ========================================================================== */

static void pv_strip_trailing_seps(char *p) {
    size_t len = strlen(p);
    while (len > 1U && (p[len - 1U] == '/' || p[len - 1U] == '\\')) {
#if defined(_WIN32)
        if (len == 3U && p[1] == ':') {
            break;
        }
#endif
        p[--len] = '\0';
    }
}

static bool pv_path_is_within_root(const char *root, const char *candidate) {
    if (root == NULL || candidate == NULL || root[0] == '\0') {
        return false;
    }
    size_t rlen = strlen(root);
#if defined(_WIN32)
    for (size_t i = 0U; i < rlen; i++) {
        char a = (root[i] == '\\') ? '/' : (char)tolower((unsigned char)root[i]);
        char b = (candidate[i] == '\\') ? '/' : (char)tolower((unsigned char)candidate[i]);
        if (a != b) {
            return false;
        }
    }
    if (candidate[rlen] == '\0') {
        return true;
    }
    if (rlen == 3U && root[1] == ':' && (root[2] == '\\' || root[2] == '/')) {
        return true;
    }
    return (candidate[rlen] == '/' || candidate[rlen] == '\\');
#else
    if (strncmp(candidate, root, rlen) != 0) {
        return false;
    }
    if (candidate[rlen] == '\0') {
        return true;
    }
    if (rlen == 1U && root[0] == '/') {
        return true;
    }
    return candidate[rlen] == '/';
#endif
}

/*
 * Sanitize a guest-supplied relative path under host->fs_root_canon.
 * Rejects any ".." segment, backslashes, drive prefixes (':'), control chars,
 * and symlinks resolving outside fs_root_canon.
 */
static PvRpcErrorCode pv_sandbox_resolve(PvRpcHost *host, const char *rel_path,
                                         bool must_exist, char *out_path, size_t out_cap) {
    if (!host->fs_root_enabled || host->fs_root_canon[0] == '\0') {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }
    if (rel_path == NULL || out_path == NULL || out_cap < 2U) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

    /* Reject forbidden characters and Windows drive / UNC syntax */
    for (const char *p = rel_path; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c == '\\' || c == ':') {
            host->sandbox_rejections++;
            return PV_RPC_ERR_ACCESS_DENIED;
        }
    }

    /* Normalize segments into clean relative path; reject any ".." segment */
    char clean[PV_PATH_BUF_CAP];
    size_t clen = 0U;
    const char *p = rel_path;
    while (*p == '/') {
        p++;
    }
    while (*p != '\0') {
        const char *seg_start = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        size_t seg_len = (size_t)(p - seg_start);
        while (*p == '/') {
            p++;
        }
        if (seg_len == 0U || (seg_len == 1U && seg_start[0] == '.')) {
            continue;
        }
        if (seg_len == 2U && seg_start[0] == '.' && seg_start[1] == '.') {
            host->sandbox_rejections++;
            return PV_RPC_ERR_ACCESS_DENIED;
        }
        if (clen + (clen > 0U ? 1U : 0U) + seg_len + 1U >= sizeof(clean)) {
            return PV_RPC_ERR_INVALID_ARGS;
        }
        if (clen > 0U) {
            clean[clen++] = '/';
        }
        memcpy(clean + clen, seg_start, seg_len);
        clen += seg_len;
    }
    clean[clen] = '\0';

    char joined[PV_PATH_BUF_CAP];
    int n = (clen == 0U)
                ? snprintf(joined, sizeof(joined), "%s", host->fs_root_canon)
                : snprintf(joined, sizeof(joined), "%s/%s", host->fs_root_canon, clean);
    if (n < 0 || (size_t)n >= sizeof(joined)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

#if defined(_WIN32)
    char resolved[PV_PATH_BUF_CAP];
    if (_fullpath(resolved, joined, sizeof(resolved)) == NULL) {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }
    pv_strip_trailing_seps(resolved);
    if (!pv_path_is_within_root(host->fs_root_canon, resolved)) {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }
    if (must_exist) {
        struct _stat64 st;
        if (_stat64(resolved, &st) != 0) {
            return PV_RPC_ERR_NOT_FOUND;
        }
    }
    if (strlen(resolved) + 1U > out_cap) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    strcpy(out_path, resolved);
    return PV_RPC_OK;
#else
    char resolved[PATH_MAX];
    if (must_exist) {
        struct stat lst;
        if (lstat(joined, &lst) != 0) {
            return (errno == ENOENT || errno == ENOTDIR) ? PV_RPC_ERR_NOT_FOUND : PV_RPC_ERR_IO;
        }
        if (realpath(joined, resolved) == NULL) {
            /* Dangling symlink or unreadable target: treat symlink escape safely */
            if (S_ISLNK(lst.st_mode)) {
                host->sandbox_rejections++;
                return PV_RPC_ERR_ACCESS_DENIED;
            }
            return PV_RPC_ERR_NOT_FOUND;
        }
        if (!pv_path_is_within_root(host->fs_root_canon, resolved)) {
            host->sandbox_rejections++;
            return PV_RPC_ERR_ACCESS_DENIED;
        }
        if (strlen(resolved) + 1U > out_cap) {
            return PV_RPC_ERR_INVALID_ARGS;
        }
        strcpy(out_path, resolved);
        return PV_RPC_OK;
    }

    /* Creation / destination target: check existing target or parent directory */
    struct stat lst;
    if (lstat(joined, &lst) == 0) {
        if (S_ISLNK(lst.st_mode)) {
            if (realpath(joined, resolved) == NULL ||
                !pv_path_is_within_root(host->fs_root_canon, resolved)) {
                host->sandbox_rejections++;
                return PV_RPC_ERR_ACCESS_DENIED;
            }
            if (strlen(resolved) + 1U > out_cap) {
                return PV_RPC_ERR_INVALID_ARGS;
            }
            strcpy(out_path, resolved);
            return PV_RPC_OK;
        }
    }

    char parent[PV_PATH_BUF_CAP];
    const char *base_name = NULL;
    char *slash = strrchr(joined, '/');
    if (slash == NULL) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    size_t plen = (size_t)(slash - joined);
    if (plen == 0U) {
        parent[0] = '/';
        parent[1] = '\0';
    } else if (plen >= sizeof(parent)) {
        return PV_RPC_ERR_INVALID_ARGS;
    } else {
        memcpy(parent, joined, plen);
        parent[plen] = '\0';
    }
    base_name = slash + 1;

    char parent_resolved[PATH_MAX];
    if (realpath(parent, parent_resolved) == NULL) {
        return PV_RPC_ERR_NOT_FOUND;
    }
    if (!pv_path_is_within_root(host->fs_root_canon, parent_resolved)) {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }

    int out_n = (base_name[0] == '\0')
                    ? snprintf(out_path, out_cap, "%s", parent_resolved)
                    : snprintf(out_path, out_cap, "%s/%s", parent_resolved, base_name);
    if (out_n < 0 || (size_t)out_n >= out_cap) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    return PV_RPC_OK;
#endif
}

static PvOpenFile *pv_find_open_file(PvRpcHost *host, uint32_t handle_id) {
    if (handle_id == 0U) {
        return NULL;
    }
    for (uint32_t i = 0U; i < PV_FS_MAX_OPEN_FILES; i++) {
        if (host->files[i].in_use && host->files[i].handle_id == handle_id) {
            return &host->files[i];
        }
    }
    return NULL;
}

static void pv_close_all_files(PvRpcHost *host) {
    for (uint32_t i = 0U; i < PV_FS_MAX_OPEN_FILES; i++) {
        if (host->files[i].in_use) {
            if (host->files[i].fp != NULL) {
                (void)fclose(host->files[i].fp);
            }
            memset(&host->files[i], 0, sizeof(host->files[i]));
        }
    }
}

/* ========================================================================== *
 * Shared-Memory Ring Buffer & Channel Validation                             *
 * ========================================================================== */

static bool pv_ring_validate(const PvRpcHost *host, uint32_t q_addr, bool is_vma) {
    if (q_addr == 0U) {
        return false;
    }
    uint32_t cap = 0U, put = 0U, take = 0U;
    if (!pv_guest_read_u32(host, q_addr + PV_RPC_RING_CAPACITY, is_vma, &cap) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_PUT_INDEX, is_vma, &put) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_TAKE_INDEX, is_vma, &take)) {
        return false;
    }
    return (cap >= PV_RPC_RING_MIN_CAP && cap <= PV_RPC_RING_MAX_CAP &&
            put < cap && take < cap);
}

static bool pv_ring_pop(const PvRpcHost *host, uint32_t q_addr, bool is_vma, uint32_t *out_idx) {
    uint32_t cap = 0U, put = 0U, take = 0U;
    if (!pv_guest_read_u32(host, q_addr + PV_RPC_RING_CAPACITY, is_vma, &cap) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_PUT_INDEX, is_vma, &put) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_TAKE_INDEX, is_vma, &take)) {
        return false;
    }
    if (cap < PV_RPC_RING_MIN_CAP || cap > PV_RPC_RING_MAX_CAP ||
        put >= cap || take >= cap || put == take) {
        return false;
    }
    uint32_t idx = 0U;
    if (!pv_guest_read_u32(host, q_addr + PV_RPC_RING_SLOTS + take, is_vma, &idx)) {
        return false;
    }
    uint32_t next_take = (take + 1U) % cap;
    if (!pv_guest_write_u32(host, q_addr + PV_RPC_RING_TAKE_INDEX, is_vma, next_take)) {
        return false;
    }
    *out_idx = idx;
    return true;
}

static bool pv_ring_push(const PvRpcHost *host, uint32_t q_addr, bool is_vma, uint32_t idx) {
    uint32_t cap = 0U, put = 0U, take = 0U;
    if (!pv_guest_read_u32(host, q_addr + PV_RPC_RING_CAPACITY, is_vma, &cap) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_PUT_INDEX, is_vma, &put) ||
        !pv_guest_read_u32(host, q_addr + PV_RPC_RING_TAKE_INDEX, is_vma, &take)) {
        return false;
    }
    if (cap < PV_RPC_RING_MIN_CAP || cap > PV_RPC_RING_MAX_CAP ||
        put >= cap || take >= cap) {
        return false;
    }
    uint32_t next_put = (put + 1U) % cap;
    if (next_put == take) {
        return false; /* Full */
    }
    if (!pv_guest_write_u32(host, q_addr + PV_RPC_RING_SLOTS + put, is_vma, idx)) {
        return false;
    }
    return pv_guest_write_u32(host, q_addr + PV_RPC_RING_PUT_INDEX, is_vma, next_put);
}

static bool pv_validate_channel(PvRpcHost *host, uint32_t chan_addr) {
    memset(&host->chan, 0, sizeof(host->chan));
    if (chan_addr == 0U) {
        pv_update_rpc_status(host);
        return false;
    }

    bool use_vma = ((host->ivpv_ctrl & PV_CTRL_RPC_VMA_MODE) != 0U);
    uint32_t hdr[PV_RPC_CHAN_HDR_WORDS];
    if (!pv_guest_read_words(host, chan_addr, use_vma, hdr, PV_RPC_CHAN_HDR_WORDS)) {
        /* Fallback: if raw PMA failed and resolve_vma is available, try VMA */
        if (!use_vma && host->cb.resolve_vma != NULL &&
            pv_guest_read_words(host, chan_addr, true, hdr, PV_RPC_CHAN_HDR_WORDS)) {
            use_vma = true;
        } else {
            pv_update_rpc_status(host);
            return false;
        }
    }

    if (hdr[PV_RPC_HDR_MAGIC] != PV_RPC_CHAN_MAGIC ||
        hdr[PV_RPC_HDR_VERSION] != PV_RPC_CHAN_VERSION) {
        pv_update_rpc_status(host);
        return false;
    }
    if (hdr[PV_RPC_HDR_ADDR_MODE] == 1U) {
        use_vma = true;
    }

    uint32_t buf_words  = hdr[PV_RPC_HDR_POOL_BUF_WORDS];
    uint32_t pool_count = hdr[PV_RPC_HDR_POOL_COUNT];
    uint32_t h2g_start  = hdr[PV_RPC_HDR_H2G_POOL_START];
    if (buf_words < PV_RPC_POOL_MIN_BUF_WORDS || buf_words > PV_RPC_POOL_MAX_BUF_WORDS ||
        pool_count < 2U || pool_count > PV_RPC_POOL_MAX_COUNT ||
        h2g_start > pool_count || hdr[PV_RPC_HDR_POOL_BASE] == 0U) {
        pv_update_rpc_status(host);
        return false;
    }

    if (!pv_ring_validate(host, hdr[PV_RPC_HDR_G2H_CALL_Q], use_vma) ||
        !pv_ring_validate(host, hdr[PV_RPC_HDR_H2G_REPLY_Q], use_vma) ||
        !pv_ring_validate(host, hdr[PV_RPC_HDR_H2G_CALL_Q], use_vma) ||
        !pv_ring_validate(host, hdr[PV_RPC_HDR_G2H_REPLY_Q], use_vma)) {
        pv_update_rpc_status(host);
        return false;
    }

    host->chan.valid             = true;
    host->chan.use_vma           = use_vma;
    host->chan.header_addr       = chan_addr;
    host->chan.g2h_call_q        = hdr[PV_RPC_HDR_G2H_CALL_Q];
    host->chan.h2g_reply_q       = hdr[PV_RPC_HDR_H2G_REPLY_Q];
    host->chan.h2g_call_q        = hdr[PV_RPC_HDR_H2G_CALL_Q];
    host->chan.g2h_reply_q       = hdr[PV_RPC_HDR_G2H_REPLY_Q];
    host->chan.pool_base         = hdr[PV_RPC_HDR_POOL_BASE];
    host->chan.pool_buf_words    = buf_words;
    host->chan.pool_count        = pool_count;
    host->chan.h2g_pool_start    = h2g_start;
    host->chan.max_payload_bytes = (buf_words - PV_RPC_PKT_HDR_WORDS) * 4U;

    memset(host->h2g_buf_busy, 0, sizeof(host->h2g_buf_busy));
    pv_update_rpc_status(host);
    return true;
}

static uint32_t pv_pkt_addr(const PvChanInfo *ch, uint32_t buf_idx) {
    return ch->pool_base + buf_idx * ch->pool_buf_words;
}

static bool pv_send_guest_reply(PvRpcHost *host, uint32_t buf_idx,
                                uint32_t call_id, uint32_t module_id, uint32_t proc_id,
                                uint32_t status, const uint8_t *payload, uint32_t payload_len) {
    if (!host->chan.valid || buf_idx >= host->chan.pool_count) {
        return false;
    }
    if (payload_len > host->chan.max_payload_bytes) {
        status      = (uint32_t)PV_RPC_ERR_IO;
        payload_len = 0U;
    }

    uint32_t paddr = pv_pkt_addr(&host->chan, buf_idx);
    uint32_t hdr[PV_RPC_PKT_HDR_WORDS] = {
        PV_RPC_MSG_REPLY,
        call_id,
        module_id,
        proc_id,
        status,
        payload_len,
        0U,
        0U
    };
    if (!pv_guest_write_words_dtp(host, paddr, host->chan.use_vma, DTP_FIXNUM,
                                  hdr, PV_RPC_PKT_HDR_WORDS)) {
        return false;
    }
    if (payload_len > 0U && payload != NULL) {
        if (!pv_guest_write_packed_bytes(host, paddr + PV_RPC_PKT_PAYLOAD_WORDS,
                                         host->chan.use_vma, payload, payload_len)) {
            return false;
        }
    }
    if (!pv_ring_push(host, host->chan.h2g_reply_q, host->chan.use_vma, buf_idx)) {
        return false;
    }
    if (host->cb.raise_pv_irq != NULL) {
        host->cb.raise_pv_irq(host->cb.ctx, PV_IRQ_RPC_RX);
    }
    if (host->cb.wake_emu != NULL) {
        host->cb.wake_emu(host->cb.ctx);
    }
    return true;
}

/* ========================================================================== *
 * External Sidecar Framing Helpers                                           *
 * ========================================================================== */

static bool pv_sidecar_send_frame(PvSidecarClient *cl, uint32_t frame_type,
                                  uint32_t call_id, const uint8_t *payload,
                                  uint32_t payload_len) {
    if (cl == NULL || !cl->active || !emu_ipc_endpoint_is_open(&cl->ep)) {
        return false;
    }
    uint8_t hdr[PV_SIDECAR_HEADER_BYTES];
    put_le32(hdr + 0U, PV_SIDECAR_FRAME_MAGIC);
    put_le32(hdr + 4U, frame_type);
    put_le32(hdr + 8U, call_id);
    put_le32(hdr + 12U, payload_len);
    if (!emu_ipc_write_all(&cl->ep, hdr, sizeof(hdr))) {
        return false;
    }
    if (payload_len > 0U && payload != NULL) {
        if (!emu_ipc_write_all(&cl->ep, payload, (size_t)payload_len)) {
            return false;
        }
    }
    return true;
}

static bool pv_sidecar_send_rpc_frame(PvSidecarClient *cl, uint32_t frame_type,
                                      uint32_t call_id, uint32_t module_id,
                                      uint32_t proc_id, uint32_t status,
                                      const uint8_t *rpc_payload, uint32_t rpc_len) {
    if (rpc_len > PV_SIDECAR_MAX_PAYLOAD_BYTES - 12U) {
        return false;
    }
    uint32_t total = 12U + rpc_len;
    uint8_t hdr[PV_SIDECAR_HEADER_BYTES + 12U];
    put_le32(hdr + 0U, PV_SIDECAR_FRAME_MAGIC);
    put_le32(hdr + 4U, frame_type);
    put_le32(hdr + 8U, call_id);
    put_le32(hdr + 12U, total);
    put_le32(hdr + 16U, module_id);
    put_le32(hdr + 20U, proc_id);
    put_le32(hdr + 24U, status);
    if (!emu_ipc_write_all(&cl->ep, hdr, sizeof(hdr))) {
        return false;
    }
    if (rpc_len > 0U && rpc_payload != NULL) {
        if (!emu_ipc_write_all(&cl->ep, rpc_payload, (size_t)rpc_len)) {
            return false;
        }
    }
    return true;
}

static void pv_sidecar_disconnect_client(PvRpcHost *host, int cidx) {
    if (cidx < 0 || cidx >= (int)PV_SIDECAR_MAX_CLIENTS) {
        return;
    }
    PvSidecarClient *cl = &host->clients[cidx];
    if (!cl->active) {
        return;
    }
    emu_ipc_endpoint_close(&cl->ep);
    free(cl->rx_buf);
    memset(cl, 0, sizeof(*cl));

    /* Unregister all external modules owned by this client */
    for (uint32_t i = 0U; i < PV_SIDECAR_MAX_MODULES; i++) {
        if (host->modules[i].in_use && host->modules[i].client_idx == cidx) {
            memset(&host->modules[i], 0, sizeof(host->modules[i]));
        }
    }

    /* Fail all in-flight Guest -> Sidecar calls cleanly with MODULE_UNAVAILABLE */
    for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_G2S; i++) {
        PvInflightG2S *inf = &host->inflight_g2s[i];
        if (inf->in_use && inf->client_idx == cidx) {
            (void)pv_send_guest_reply(host, inf->guest_buf_idx, inf->call_id,
                                      inf->module_id, inf->proc_id,
                                      (uint32_t)PV_RPC_ERR_MODULE_UNAVAILABLE, NULL, 0U);
            memset(inf, 0, sizeof(*inf));
        }
    }

    /* Detach any in-flight Sidecar -> Guest calls owned by this client */
    for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_H2G; i++) {
        if (host->inflight_h2g[i].in_use && host->inflight_h2g[i].client_idx == cidx) {
            host->inflight_h2g[i].client_idx = -2; /* discard reply when guest finishes */
        }
    }
}

/* ========================================================================== *
 * Built-In PV-HOST-SERVICES Procedure Implementations (0x50560001)           *
 * ========================================================================== */

typedef struct PvDirEntryItem {
    char     name[264];
    uint32_t kind;
    uint64_t size;
    uint64_t mtime;
} PvDirEntryItem;

static int pv_dir_entry_cmp(const void *a, const void *b) {
    const PvDirEntryItem *ea = (const PvDirEntryItem *)a;
    const PvDirEntryItem *eb = (const PvDirEntryItem *)b;
    return strcmp(ea->name, eb->name);
}

static PvRpcErrorCode pv_stat_path_info(const char *host_path, bool *out_exists,
                                        uint32_t *out_kind, uint64_t *out_size,
                                        uint64_t *out_mtime, uint32_t *out_mode) {
    *out_exists = false;
    *out_kind   = PV_FS_KIND_NONE;
    *out_size   = 0U;
    *out_mtime  = 0U;
    *out_mode   = 0U;

#if defined(_WIN32)
    struct _stat64 st;
    if (_stat64(host_path, &st) != 0) {
        return (errno == ENOENT || errno == ENOTDIR) ? PV_RPC_OK : PV_RPC_ERR_IO;
    }
    *out_exists = true;
    if ((st.st_mode & _S_IFDIR) != 0) {
        *out_kind = PV_FS_KIND_DIR;
    } else if ((st.st_mode & _S_IFREG) != 0) {
        *out_kind = PV_FS_KIND_FILE;
    } else {
        *out_kind = PV_FS_KIND_OTHER;
    }
    *out_size  = (st.st_size > 0) ? (uint64_t)st.st_size : 0U;
    *out_mtime = (st.st_mtime > 0) ? (uint64_t)st.st_mtime : 0U;
    *out_mode  = (uint32_t)(st.st_mode & 07777);
    return PV_RPC_OK;
#else
    struct stat st;
    if (stat(host_path, &st) != 0) {
        return (errno == ENOENT || errno == ENOTDIR) ? PV_RPC_OK : PV_RPC_ERR_IO;
    }
    *out_exists = true;
    if (S_ISDIR(st.st_mode)) {
        *out_kind = PV_FS_KIND_DIR;
    } else if (S_ISREG(st.st_mode)) {
        *out_kind = PV_FS_KIND_FILE;
    } else {
        *out_kind = PV_FS_KIND_OTHER;
    }
    *out_size  = (st.st_size > 0) ? (uint64_t)st.st_size : 0U;
    *out_mtime = (st.st_mtime > 0) ? (uint64_t)st.st_mtime : 0U;
    *out_mode  = (uint32_t)(st.st_mode & 07777);
    return PV_RPC_OK;
#endif
}

static PvRpcErrorCode pv_handle_host_get_info(const PvRpcHost *host, WireWriter *ww) {
    char hostname[128];
    memset(hostname, 0, sizeof(hostname));
#if defined(_WIN32)
    DWORD hlen = (DWORD)(sizeof(hostname) - 1U);
    if (!GetComputerNameA(hostname, &hlen)) {
        snprintf(hostname, sizeof(hostname), "windows-host");
    }
    const char *os_name = "Windows";
#elif defined(__APPLE__)
    if (gethostname(hostname, sizeof(hostname) - 1U) != 0) {
        snprintf(hostname, sizeof(hostname), "darwin-host");
    }
    const char *os_name = "Darwin";
#else
    if (gethostname(hostname, sizeof(hostname) - 1U) != 0) {
        snprintf(hostname, sizeof(hostname), "linux-host");
    }
    const char *os_name = "Linux";
#endif
    hostname[sizeof(hostname) - 1U] = '\0';

#if defined(__x86_64__) || defined(_M_X64)
    const char *arch = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    const char *arch = "arm64";
#else
    const char *arch = "unknown";
#endif

    uint32_t flags = 0U;
    if (host->fs_root_enabled) {
        flags |= UINT32_C(0x01);
    }
    if (host->cb.get_clipboard != NULL || host->cb.set_clipboard != NULL) {
        flags |= UINT32_C(0x02);
    }
    if (host->sidecar_active) {
        flags |= UINT32_C(0x04);
    }

    ww_write_cstr(ww, hostname);
    ww_write_cstr(ww, os_name);
    ww_write_cstr(ww, arch);
    ww_write_u32(ww, emu_pid());
    ww_write_u32(ww, flags);
    return ww->overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_host_get_time(WireWriter *ww) {
    uint64_t sec = 0U;
    uint32_t nsec = 0U;
    int32_t tz_min = 0;
    (void)pv_host_wall_time(NULL, &sec, &nsec, &tz_min);
    ww_write_u32(ww, (uint32_t)(sec & UINT64_C(0xFFFFFFFF)));
    ww_write_u32(ww, (uint32_t)(sec >> 32));
    ww_write_u32(ww, nsec);
    ww_write_u32(ww, (uint32_t)tz_min);
    return ww->overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_stat(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char rel[PV_PATH_BUF_CAP];
    if (!wr_read_string(wr, rel, sizeof(rel), NULL)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    char resolved[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, rel, true, resolved, sizeof(resolved));
    if (st == PV_RPC_ERR_NOT_FOUND) {
        ww_write_u32(ww, 0U);
        ww_write_u32(ww, PV_FS_KIND_NONE);
        ww_write_u32(ww, 0U);
        ww_write_u32(ww, 0U);
        ww_write_u32(ww, 0U);
        ww_write_u32(ww, 0U);
        ww_write_u32(ww, 0U);
        return PV_RPC_OK;
    }
    if (st != PV_RPC_OK) {
        return st;
    }

    bool exists = false;
    uint32_t kind = 0U, mode = 0U;
    uint64_t fsize = 0U, mtime = 0U;
    st = pv_stat_path_info(resolved, &exists, &kind, &fsize, &mtime, &mode);
    if (st != PV_RPC_OK) {
        return st;
    }
    ww_write_u32(ww, exists ? 1U : 0U);
    ww_write_u32(ww, kind);
    ww_write_u32(ww, (uint32_t)(fsize & UINT64_C(0xFFFFFFFF)));
    ww_write_u32(ww, (uint32_t)(fsize >> 32));
    ww_write_u32(ww, (uint32_t)(mtime & UINT64_C(0xFFFFFFFF)));
    ww_write_u32(ww, (uint32_t)(mtime >> 32));
    ww_write_u32(ww, mode);
    return ww->overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_list_dir(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char rel[PV_PATH_BUF_CAP];
    uint32_t start_idx = 0U;
    uint32_t max_entries = 64U;
    if (!wr_read_string(wr, rel, sizeof(rel), NULL)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    (void)wr_read_u32(wr, &start_idx);
    (void)wr_read_u32(wr, &max_entries);
    if (max_entries == 0U || max_entries > 256U) {
        max_entries = 64U;
    }

    char resolved[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, rel, true, resolved, sizeof(resolved));
    if (st != PV_RPC_OK) {
        return st;
    }

    bool exists = false;
    uint32_t kind = 0U, mode = 0U;
    uint64_t fsize = 0U, mtime = 0U;
    st = pv_stat_path_info(resolved, &exists, &kind, &fsize, &mtime, &mode);
    if (st != PV_RPC_OK || !exists) {
        return PV_RPC_ERR_NOT_FOUND;
    }
    if (kind != PV_FS_KIND_DIR) {
        return PV_RPC_ERR_NOT_DIR;
    }

    PvDirEntryItem *items = NULL;
    size_t count = 0U;
    size_t cap = 0U;

#if defined(_WIN32)
    char pattern[PV_PATH_BUF_CAP];
    int pn = snprintf(pattern, sizeof(pattern), "%s\\*", resolved);
    if (pn < 0 || (size_t)pn >= sizeof(pattern)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
                continue;
            }
            if (count == cap) {
                size_t ncap = (cap == 0U) ? 32U : cap * 2U;
                PvDirEntryItem *ni = (PvDirEntryItem *)realloc(items, ncap * sizeof(*ni));
                if (ni == NULL) {
                    FindClose(hf);
                    free(items);
                    return PV_RPC_ERR_IO;
                }
                items = ni;
                cap = ncap;
            }
            PvDirEntryItem *it = &items[count++];
            memset(it, 0, sizeof(*it));
            snprintf(it->name, sizeof(it->name), "%s", fd.cFileName);
            char child[PV_PATH_BUF_CAP];
            if (snprintf(child, sizeof(child), "%s/%s", resolved, fd.cFileName) < (int)sizeof(child)) {
                bool ce = false;
                uint32_t ck = 0U, cm = 0U;
                uint64_t cs = 0U, ct = 0U;
                if (pv_stat_path_info(child, &ce, &ck, &cs, &ct, &cm) == PV_RPC_OK && ce) {
                    it->kind  = ck;
                    it->size  = cs;
                    it->mtime = ct;
                }
            }
        } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }
#else
    DIR *dir = opendir(resolved);
    if (dir == NULL) {
        return PV_RPC_ERR_IO;
    }
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        if (count == cap) {
            size_t ncap = (cap == 0U) ? 32U : cap * 2U;
            PvDirEntryItem *ni = (PvDirEntryItem *)realloc(items, ncap * sizeof(*ni));
            if (ni == NULL) {
                closedir(dir);
                free(items);
                return PV_RPC_ERR_IO;
            }
            items = ni;
            cap = ncap;
        }
        PvDirEntryItem *it = &items[count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->name, sizeof(it->name), "%s", de->d_name);
        char child[PV_PATH_BUF_CAP];
        if (snprintf(child, sizeof(child), "%s/%s", resolved, de->d_name) < (int)sizeof(child)) {
            bool ce = false;
            uint32_t ck = 0U, cm = 0U;
            uint64_t cs = 0U, ct = 0U;
            if (pv_stat_path_info(child, &ce, &ck, &cs, &ct, &cm) == PV_RPC_OK && ce) {
                it->kind  = ck;
                it->size  = cs;
                it->mtime = ct;
            }
        }
    }
    closedir(dir);
#endif

    if (count > 1U) {
        qsort(items, count, sizeof(*items), pv_dir_entry_cmp);
    }

    uint32_t hdr_pos = ww->len;
    ww_write_u32(ww, (uint32_t)count);
    ww_write_u32(ww, 0U); /* placeholder returned_count */
    ww_write_u32(ww, 0U); /* placeholder has_more */

    uint32_t returned = 0U;
    for (size_t i = (size_t)start_idx; i < count && returned < max_entries; i++) {
        uint32_t name_len = (uint32_t)strlen(items[i].name);
        uint32_t name_pad = (name_len + 3U) & ~UINT32_C(3);
        uint32_t entry_bytes = 4U + name_pad + 20U;
        if (ww->cap - ww->len < entry_bytes) {
            break;
        }
        ww_write_bytes(ww, items[i].name, name_len);
        ww_write_u32(ww, items[i].kind);
        ww_write_u32(ww, (uint32_t)(items[i].size & UINT64_C(0xFFFFFFFF)));
        ww_write_u32(ww, (uint32_t)(items[i].size >> 32));
        ww_write_u32(ww, (uint32_t)(items[i].mtime & UINT64_C(0xFFFFFFFF)));
        ww_write_u32(ww, (uint32_t)(items[i].mtime >> 32));
        returned++;
    }

    uint32_t has_more = ((size_t)start_idx + (size_t)returned < count) ? 1U : 0U;
    if (!ww->overflow && ww->len >= hdr_pos + 12U) {
        put_le32(ww->data + hdr_pos + 4U, returned);
        put_le32(ww->data + hdr_pos + 8U, has_more);
    }

    free(items);
    return ww->overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_open(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char rel[PV_PATH_BUF_CAP];
    uint32_t flags = 0U;
    uint32_t create_mode = 0644U;
    if (!wr_read_string(wr, rel, sizeof(rel), NULL) ||
        !wr_read_u32(wr, &flags)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    (void)wr_read_u32(wr, &create_mode);
    (void)create_mode;

    bool want_read   = (flags & PV_FS_O_READ) != 0U;
    bool want_write  = (flags & PV_FS_O_WRITE) != 0U;
    bool want_create = (flags & PV_FS_O_CREATE) != 0U;
    bool want_trunc  = (flags & PV_FS_O_TRUNC) != 0U;
    if (!want_read && !want_write) {
        want_read = true;
    }

    /* Find free handle slot */
    PvOpenFile *slot = NULL;
    for (uint32_t i = 0U; i < PV_FS_MAX_OPEN_FILES; i++) {
        if (!host->files[i].in_use) {
            slot = &host->files[i];
            break;
        }
    }
    if (slot == NULL) {
        return PV_RPC_ERR_TOO_MANY_FILES;
    }

    char resolved[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, rel, !want_create, resolved, sizeof(resolved));
    if (st != PV_RPC_OK) {
        return st;
    }

    bool exists = false;
    uint32_t kind = 0U, mode = 0U;
    uint64_t fsize = 0U, mtime = 0U;
    (void)pv_stat_path_info(resolved, &exists, &kind, &fsize, &mtime, &mode);
    if (exists && kind == PV_FS_KIND_DIR) {
        return PV_RPC_ERR_IS_DIR;
    }

    FILE *fp = NULL;
    if (!want_write) {
        fp = fopen(resolved, "rb");
    } else if (want_trunc) {
        fp = fopen(resolved, "w+b");
    } else {
        fp = fopen(resolved, "r+b");
        if (fp == NULL && want_create) {
            fp = fopen(resolved, "w+b");
        }
    }
    if (fp == NULL) {
        return (errno == ENOENT) ? PV_RPC_ERR_NOT_FOUND : PV_RPC_ERR_IO;
    }

    (void)pv_stat_path_info(resolved, &exists, &kind, &fsize, &mtime, &mode);
    host->next_handle_id++;
    if (host->next_handle_id == 0U) {
        host->next_handle_id = 1U;
    }
    slot->in_use    = true;
    slot->can_read  = want_read;
    slot->can_write = want_write;
    slot->fp        = fp;
    slot->handle_id = host->next_handle_id;

    ww_write_u32(ww, slot->handle_id);
    ww_write_u32(ww, (uint32_t)(fsize & UINT64_C(0xFFFFFFFF)));
    ww_write_u32(ww, (uint32_t)(fsize >> 32));
    ww_write_u32(ww, (uint32_t)(mtime & UINT64_C(0xFFFFFFFF)));
    ww_write_u32(ww, (uint32_t)(mtime >> 32));
    return ww->overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_close(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    uint32_t handle = 0U;
    if (!wr_read_u32(wr, &handle)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    PvOpenFile *of = pv_find_open_file(host, handle);
    if (of == NULL) {
        return PV_RPC_ERR_BAD_HANDLE;
    }
    if (of->fp != NULL) {
        (void)fclose(of->fp);
    }
    memset(of, 0, sizeof(*of));
    ww_write_u32(ww, 1U);
    return PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_read_dma(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    uint32_t handle = 0U, off_lo = 0U, off_hi = 0U, buf_addr = 0U, byte_len = 0U, xlate = 0U;
    if (!wr_read_u32(wr, &handle) ||
        !wr_read_u32(wr, &off_lo) ||
        !wr_read_u32(wr, &off_hi) ||
        !wr_read_u32(wr, &buf_addr) ||
        !wr_read_u32(wr, &byte_len) ||
        !wr_read_u32(wr, &xlate)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

    PvOpenFile *of = pv_find_open_file(host, handle);
    if (of == NULL || of->fp == NULL || !of->can_read) {
        return PV_RPC_ERR_BAD_HANDLE;
    }
    if (byte_len > UINT32_C(1048576)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

    bool is_vma = host->chan.use_vma || ((xlate & PV_FS_XLATE_FLAG_VMA) != 0U);
    uint32_t xmode = xlate & PV_FS_XLATE_MASK;
    uint64_t offset = (uint64_t)off_lo | ((uint64_t)off_hi << 32);

    uint8_t *tmp = (byte_len > 0U) ? (uint8_t *)malloc((size_t)byte_len) : NULL;
    if (byte_len > 0U && tmp == NULL) {
        return PV_RPC_ERR_IO;
    }

    int64_t got = (byte_len > 0U) ? emu_pread(of->fp, tmp, (size_t)byte_len, offset) : 0;
    if (got < 0) {
        free(tmp);
        return PV_RPC_ERR_IO;
    }
    uint32_t nread = (uint32_t)got;
    uint32_t eof_p = (nread < byte_len) ? 1U : 0U;

    if (nread > 0U) {
        if (xmode == PV_FS_XLATE_LISP_TEXT) {
            for (uint32_t i = 0U; i < nread; i++) {
                tmp[i] = xlate_unix_to_lispm(tmp[i]);
            }
        }

        if (xmode == PV_FS_XLATE_LISP_CHARS) {
            uint32_t wbuf[256];
            uint32_t done = 0U;
            while (done < nread) {
                uint32_t chunk = nread - done;
                if (chunk > 256U) {
                    chunk = 256U;
                }
                for (uint32_t i = 0U; i < chunk; i++) {
                    wbuf[i] = (uint32_t)xlate_unix_to_lispm(tmp[done + i]);
                }
                if (!pv_guest_write_words_dtp(host, buf_addr + done, is_vma,
                                              DTP_CHARACTER, wbuf, chunk)) {
                    free(tmp);
                    return PV_RPC_ERR_DMA_BOUNDS;
                }
                done += chunk;
            }
        } else {
            if (!pv_guest_write_packed_bytes(host, buf_addr, is_vma, tmp, nread)) {
                free(tmp);
                return PV_RPC_ERR_DMA_BOUNDS;
            }
        }
        host->dma_bytes_read += (uint64_t)nread;
    }

    free(tmp);
    ww_write_u32(ww, nread);
    ww_write_u32(ww, eof_p);
    return PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_write_dma(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    uint32_t handle = 0U, off_lo = 0U, off_hi = 0U, buf_addr = 0U, byte_len = 0U, xlate = 0U;
    if (!wr_read_u32(wr, &handle) ||
        !wr_read_u32(wr, &off_lo) ||
        !wr_read_u32(wr, &off_hi) ||
        !wr_read_u32(wr, &buf_addr) ||
        !wr_read_u32(wr, &byte_len) ||
        !wr_read_u32(wr, &xlate)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

    PvOpenFile *of = pv_find_open_file(host, handle);
    if (of == NULL || of->fp == NULL || !of->can_write) {
        return PV_RPC_ERR_BAD_HANDLE;
    }
    if (byte_len > UINT32_C(1048576)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }

    bool is_vma = host->chan.use_vma || ((xlate & PV_FS_XLATE_FLAG_VMA) != 0U);
    uint32_t xmode = xlate & PV_FS_XLATE_MASK;
    uint64_t offset = (uint64_t)off_lo | ((uint64_t)off_hi << 32);

    uint8_t *tmp = (byte_len > 0U) ? (uint8_t *)malloc((size_t)byte_len) : NULL;
    if (byte_len > 0U && tmp == NULL) {
        return PV_RPC_ERR_IO;
    }

    if (byte_len > 0U) {
        if (xmode == PV_FS_XLATE_LISP_CHARS) {
            uint32_t wbuf[256];
            uint32_t done = 0U;
            while (done < byte_len) {
                uint32_t chunk = byte_len - done;
                if (chunk > 256U) {
                    chunk = 256U;
                }
                if (!pv_guest_read_words(host, buf_addr + done, is_vma, wbuf, chunk)) {
                    free(tmp);
                    return PV_RPC_ERR_DMA_BOUNDS;
                }
                for (uint32_t i = 0U; i < chunk; i++) {
                    tmp[done + i] = xlate_lispm_to_unix((uint8_t)(wbuf[i] & 0xFFU));
                }
                done += chunk;
            }
        } else {
            if (!pv_guest_read_packed_bytes(host, buf_addr, is_vma, tmp, byte_len)) {
                free(tmp);
                return PV_RPC_ERR_DMA_BOUNDS;
            }
            if (xmode == PV_FS_XLATE_LISP_TEXT) {
                for (uint32_t i = 0U; i < byte_len; i++) {
                    tmp[i] = xlate_lispm_to_unix(tmp[i]);
                }
            }
        }

        int64_t put = emu_pwrite(of->fp, tmp, (size_t)byte_len, offset);
        if (put < 0) {
            free(tmp);
            return PV_RPC_ERR_IO;
        }
        (void)fflush(of->fp);
        host->dma_bytes_written += (uint64_t)put;
        ww_write_u32(ww, (uint32_t)put);
    } else {
        ww_write_u32(ww, 0U);
    }

    free(tmp);
    return PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_rename(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char old_rel[PV_PATH_BUF_CAP];
    char new_rel[PV_PATH_BUF_CAP];
    if (!wr_read_string(wr, old_rel, sizeof(old_rel), NULL) ||
        !wr_read_string(wr, new_rel, sizeof(new_rel), NULL)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    char old_res[PV_PATH_BUF_CAP];
    char new_res[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, old_rel, true, old_res, sizeof(old_res));
    if (st != PV_RPC_OK) {
        return st;
    }
    st = pv_sandbox_resolve(host, new_rel, false, new_res, sizeof(new_res));
    if (st != PV_RPC_OK) {
        return st;
    }
    if (strcmp(old_res, host->fs_root_canon) == 0 ||
        strcmp(new_res, host->fs_root_canon) == 0) {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }
    if (emu_atomic_replace(old_res, new_res) != 0) {
        return PV_RPC_ERR_IO;
    }
    ww_write_u32(ww, 1U);
    return PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_delete(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char rel[PV_PATH_BUF_CAP];
    if (!wr_read_string(wr, rel, sizeof(rel), NULL)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    char resolved[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, rel, true, resolved, sizeof(resolved));
    if (st != PV_RPC_OK) {
        return st;
    }
    if (strcmp(resolved, host->fs_root_canon) == 0) {
        host->sandbox_rejections++;
        return PV_RPC_ERR_ACCESS_DENIED;
    }
    bool exists = false;
    uint32_t kind = 0U, mode = 0U;
    uint64_t fsize = 0U, mtime = 0U;
    (void)pv_stat_path_info(resolved, &exists, &kind, &fsize, &mtime, &mode);
    int rc = 0;
    if (kind == PV_FS_KIND_DIR) {
#if defined(_WIN32)
        rc = _rmdir(resolved);
#else
        rc = rmdir(resolved);
#endif
    } else {
        rc = emu_unlink_file(resolved) ? 0 : -1;
    }
    if (rc != 0) {
        return PV_RPC_ERR_IO;
    }
    ww_write_u32(ww, 1U);
    return PV_RPC_OK;
}

static PvRpcErrorCode pv_handle_fs_mkdir(PvRpcHost *host, WireReader *wr, WireWriter *ww) {
    char rel[PV_PATH_BUF_CAP];
    if (!wr_read_string(wr, rel, sizeof(rel), NULL)) {
        return PV_RPC_ERR_INVALID_ARGS;
    }
    char resolved[PV_PATH_BUF_CAP];
    PvRpcErrorCode st = pv_sandbox_resolve(host, rel, false, resolved, sizeof(resolved));
    if (st != PV_RPC_OK) {
        return st;
    }
#if defined(_WIN32)
    int rc = _mkdir(resolved);
#else
    int rc = mkdir(resolved, 0755);
#endif
    if (rc != 0) {
        return (errno == EEXIST) ? PV_RPC_ERR_EXISTS : PV_RPC_ERR_IO;
    }
    ww_write_u32(ww, 1U);
    return PV_RPC_OK;
}

/* ========================================================================== *
 * Clipboard Execution (Inline or Deferred Main Thread)                       *
 * ========================================================================== */

static void pv_exec_clip_mmio(PvRpcHost *host, uint32_t op_word,
                              uint32_t buf_addr, uint32_t len_or_cap) {
    uint32_t op = op_word & PV_CLIP_OP_MASK;
    bool char_per_word = (op_word & PV_CLIP_FLAG_CHAR_PER_WORD) != 0U;
    bool is_vma = ((host->ivpv_ctrl & PV_CTRL_RPC_VMA_MODE) != 0U) || host->chan.use_vma;

    if (op == PV_CLIP_OP_GET) {
        if (host->cb.get_clipboard == NULL || buf_addr == 0U || len_or_cap == 0U) {
            if (host->cb.complete_clip_op != NULL) {
                host->cb.complete_clip_op(host->cb.ctx, 0U, false, false);
            }
            return;
        }
        uint32_t cap = (len_or_cap > PV_CLIP_MAX_BYTES) ? PV_CLIP_MAX_BYTES : len_or_cap;
        char *tmp = (char *)malloc((size_t)cap + 1U);
        if (tmp == NULL) {
            if (host->cb.complete_clip_op != NULL) {
                host->cb.complete_clip_op(host->cb.ctx, 0U, false, false);
            }
            return;
        }
        size_t got_len = 0U;
        bool ok = host->cb.get_clipboard(host->cb.ctx, tmp, (size_t)cap, &got_len);
        if (ok && got_len > (size_t)cap) {
            got_len = (size_t)cap;
        }
        if (ok && got_len > 0U) {
            if (char_per_word) {
                uint32_t wbuf[256];
                uint32_t done = 0U;
                while (done < (uint32_t)got_len) {
                    uint32_t chunk = (uint32_t)got_len - done;
                    if (chunk > 256U) {
                        chunk = 256U;
                    }
                    for (uint32_t i = 0U; i < chunk; i++) {
                        wbuf[i] = (uint32_t)(uint8_t)tmp[done + i];
                    }
                    if (!pv_guest_write_words_dtp(host, buf_addr + done, is_vma,
                                                  DTP_CHARACTER, wbuf, chunk)) {
                        ok = false;
                        break;
                    }
                    done += chunk;
                }
            } else {
                ok = pv_guest_write_packed_bytes(host, buf_addr, is_vma,
                                                 (const uint8_t *)tmp, (uint32_t)got_len);
            }
        }
        free(tmp);
        if (host->cb.complete_clip_op != NULL) {
            host->cb.complete_clip_op(host->cb.ctx, ok ? (uint32_t)got_len : 0U, ok, false);
        }
        if (host->cb.wake_emu != NULL) {
            host->cb.wake_emu(host->cb.ctx);
        }
        return;
    }

    if (op == PV_CLIP_OP_SET) {
        if (host->cb.set_clipboard == NULL || (len_or_cap > 0U && buf_addr == 0U)) {
            if (host->cb.complete_clip_op != NULL) {
                host->cb.complete_clip_op(host->cb.ctx, 0U, false, false);
            }
            return;
        }
        uint32_t slen = (len_or_cap > PV_CLIP_MAX_BYTES) ? PV_CLIP_MAX_BYTES : len_or_cap;
        char *tmp = (char *)malloc((size_t)slen + 1U);
        if (tmp == NULL) {
            if (host->cb.complete_clip_op != NULL) {
                host->cb.complete_clip_op(host->cb.ctx, 0U, false, false);
            }
            return;
        }
        bool ok = true;
        if (slen > 0U) {
            if (char_per_word) {
                uint32_t wbuf[256];
                uint32_t done = 0U;
                while (done < slen) {
                    uint32_t chunk = slen - done;
                    if (chunk > 256U) {
                        chunk = 256U;
                    }
                    if (!pv_guest_read_words(host, buf_addr + done, is_vma, wbuf, chunk)) {
                        ok = false;
                        break;
                    }
                    for (uint32_t i = 0U; i < chunk; i++) {
                        tmp[done + i] = (char)(wbuf[i] & 0xFFU);
                    }
                    done += chunk;
                }
            } else {
                ok = pv_guest_read_packed_bytes(host, buf_addr, is_vma, (uint8_t *)tmp, slen);
            }
        }
        tmp[slen] = '\0';
        if (ok) {
            ok = host->cb.set_clipboard(host->cb.ctx, tmp, (size_t)slen);
        }
        free(tmp);
        if (host->cb.complete_clip_op != NULL) {
            host->cb.complete_clip_op(host->cb.ctx, ok ? slen : 0U, ok, ok);
        }
        if (host->cb.wake_emu != NULL) {
            host->cb.wake_emu(host->cb.ctx);
        }
        return;
    }

    if (host->cb.complete_clip_op != NULL) {
        host->cb.complete_clip_op(host->cb.ctx, 0U, false, false);
    }
}

/* ========================================================================== *
 * Guest -> Host Call & Reply Ring Servicing                                  *
 * ========================================================================== */

static int pv_find_sidecar_module_client(const PvRpcHost *host, uint32_t module_id) {
    for (uint32_t i = 0U; i < PV_SIDECAR_MAX_MODULES; i++) {
        if (host->modules[i].in_use && host->modules[i].module_id == module_id) {
            return host->modules[i].client_idx;
        }
    }
    return -1;
}

static void pv_dispatch_g2h_call(PvRpcHost *host, uint32_t buf_idx) {
    if (!host->chan.valid || buf_idx >= host->chan.pool_count) {
        return;
    }
    uint32_t paddr = pv_pkt_addr(&host->chan, buf_idx);
    uint32_t hdr[PV_RPC_PKT_HDR_WORDS];
    if (!pv_guest_read_words(host, paddr, host->chan.use_vma, hdr, PV_RPC_PKT_HDR_WORDS)) {
        return;
    }

    uint32_t call_id   = hdr[PV_RPC_PKT_CALL_ID];
    uint32_t module_id = hdr[PV_RPC_PKT_MODULE_ID];
    uint32_t proc_id   = hdr[PV_RPC_PKT_PROC_ID];
    uint32_t req_len   = hdr[PV_RPC_PKT_PAYLOAD_BYTES];
    if (req_len > host->chan.max_payload_bytes) {
        (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                  (uint32_t)PV_RPC_ERR_INVALID_ARGS, NULL, 0U);
        return;
    }

    uint8_t *req_buf = (req_len > 0U) ? (uint8_t *)malloc((size_t)req_len) : NULL;
    if (req_len > 0U && req_buf == NULL) {
        (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                  (uint32_t)PV_RPC_ERR_IO, NULL, 0U);
        return;
    }
    if (req_len > 0U &&
        !pv_guest_read_packed_bytes(host, paddr + PV_RPC_PKT_PAYLOAD_WORDS,
                                    host->chan.use_vma, req_buf, req_len)) {
        free(req_buf);
        (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                  (uint32_t)PV_RPC_ERR_DMA_BOUNDS, NULL, 0U);
        return;
    }

    host->g2h_calls_total++;

    /* Built-in PV-HOST-SERVICES (0x50560001) */
    if (module_id == PV_RPC_MOD_HOST_SERVICES) {
        WireReader wr = { req_buf, req_len, 0U };

        /* Deferred SDL3 Main-Thread clipboard handling */
        if (host->clipboard_main_thread_only &&
            (proc_id == PV_PROC_HOST_GET_CLIPBOARD || proc_id == PV_PROC_HOST_SET_CLIPBOARD)) {
            if (host->pending_clip_rpc.pending) {
                free(req_buf);
                (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                          (uint32_t)PV_RPC_ERR_IO, NULL, 0U);
                return;
            }
            host->pending_clip_rpc.pending       = true;
            host->pending_clip_rpc.is_set        = (proc_id == PV_PROC_HOST_SET_CLIPBOARD);
            host->pending_clip_rpc.call_id       = call_id;
            host->pending_clip_rpc.module_id     = module_id;
            host->pending_clip_rpc.proc_id       = proc_id;
            host->pending_clip_rpc.guest_buf_idx = buf_idx;
            host->pending_clip_rpc.set_text      = NULL;
            host->pending_clip_rpc.set_len       = 0U;
            if (host->pending_clip_rpc.is_set) {
                uint32_t slen = 0U;
                char *sbuf = (char *)malloc((size_t)req_len + 1U);
                if (sbuf == NULL || !wr_read_string(&wr, sbuf, (size_t)req_len + 1U, &slen)) {
                    free(sbuf);
                    host->pending_clip_rpc.pending = false;
                    free(req_buf);
                    (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                              (uint32_t)PV_RPC_ERR_INVALID_ARGS, NULL, 0U);
                    return;
                }
                host->pending_clip_rpc.set_text = sbuf;
                host->pending_clip_rpc.set_len  = (size_t)slen;
            }
            free(req_buf);
            return;
        }

        uint8_t *rep_buf = (uint8_t *)malloc((size_t)host->chan.max_payload_bytes);
        if (rep_buf == NULL) {
            free(req_buf);
            (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                      (uint32_t)PV_RPC_ERR_IO, NULL, 0U);
            return;
        }
        WireWriter ww = { rep_buf, host->chan.max_payload_bytes, 0U, false };
        PvRpcErrorCode st = PV_RPC_ERR_UNKNOWN_PROC;

        switch (proc_id) {
        case PV_PROC_HOST_GET_INFO:
            st = pv_handle_host_get_info(host, &ww);
            break;
        case PV_PROC_HOST_GET_TIME:
            st = pv_handle_host_get_time(&ww);
            break;
        case PV_PROC_HOST_GET_CLIPBOARD: {
            if (host->cb.get_clipboard == NULL) {
                ww_write_cstr(&ww, "");
                st = PV_RPC_OK;
            } else {
                uint32_t ccap = (host->chan.max_payload_bytes > 8U)
                                    ? (host->chan.max_payload_bytes - 8U)
                                    : 0U;
                char *cbuf = (ccap > 0U) ? (char *)malloc((size_t)ccap + 1U) : NULL;
                size_t got = 0U;
                if (cbuf != NULL && host->cb.get_clipboard(host->cb.ctx, cbuf, (size_t)ccap, &got)) {
                    if (got > (size_t)ccap) {
                        got = (size_t)ccap;
                    }
                    ww_write_bytes(&ww, cbuf, (uint32_t)got);
                    st = ww.overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
                } else {
                    st = PV_RPC_ERR_IO;
                }
                free(cbuf);
            }
            break;
        }
        case PV_PROC_HOST_SET_CLIPBOARD: {
            uint32_t slen = 0U;
            char *sbuf = (char *)malloc((size_t)req_len + 1U);
            if (sbuf == NULL || !wr_read_string(&wr, sbuf, (size_t)req_len + 1U, &slen)) {
                st = PV_RPC_ERR_INVALID_ARGS;
            } else if (host->cb.set_clipboard == NULL) {
                st = PV_RPC_ERR_MODULE_UNAVAILABLE;
            } else if (host->cb.set_clipboard(host->cb.ctx, sbuf, (size_t)slen)) {
                ww_write_u32(&ww, 1U);
                st = PV_RPC_OK;
            } else {
                st = PV_RPC_ERR_IO;
            }
            free(sbuf);
            break;
        }
        case PV_PROC_FS_STAT:
            st = pv_handle_fs_stat(host, &wr, &ww);
            break;
        case PV_PROC_FS_LIST_DIR:
            st = pv_handle_fs_list_dir(host, &wr, &ww);
            break;
        case PV_PROC_FS_OPEN:
            st = pv_handle_fs_open(host, &wr, &ww);
            break;
        case PV_PROC_FS_CLOSE:
            st = pv_handle_fs_close(host, &wr, &ww);
            break;
        case PV_PROC_FS_READ_DMA:
            st = pv_handle_fs_read_dma(host, &wr, &ww);
            break;
        case PV_PROC_FS_WRITE_DMA:
            st = pv_handle_fs_write_dma(host, &wr, &ww);
            break;
        case PV_PROC_FS_RENAME:
            st = pv_handle_fs_rename(host, &wr, &ww);
            break;
        case PV_PROC_FS_DELETE:
            st = pv_handle_fs_delete(host, &wr, &ww);
            break;
        case PV_PROC_FS_MKDIR:
            st = pv_handle_fs_mkdir(host, &wr, &ww);
            break;
        default:
            st = PV_RPC_ERR_UNKNOWN_PROC;
            break;
        }

        (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                  (uint32_t)st, (st == PV_RPC_OK) ? rep_buf : NULL,
                                  (st == PV_RPC_OK) ? ww.len : 0U);
        free(rep_buf);
        free(req_buf);
        return;
    }

    /* External RPC Sidecar module routing */
    int cidx = pv_find_sidecar_module_client(host, module_id);
    if (cidx >= 0 && host->clients[cidx].active) {
        PvInflightG2S *slot = NULL;
        for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_G2S; i++) {
            if (!host->inflight_g2s[i].in_use) {
                slot = &host->inflight_g2s[i];
                break;
            }
        }
        if (slot != NULL &&
            pv_sidecar_send_rpc_frame(&host->clients[cidx], PV_SIDECAR_FRAME_RPC_CALL,
                                      call_id, module_id, proc_id, 0U, req_buf, req_len)) {
            slot->in_use        = true;
            slot->call_id       = call_id;
            slot->module_id     = module_id;
            slot->proc_id       = proc_id;
            slot->guest_buf_idx = buf_idx;
            slot->client_idx    = cidx;
            free(req_buf);
            return;
        }
        pv_sidecar_disconnect_client(host, cidx);
        (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id,
                                  (uint32_t)PV_RPC_ERR_MODULE_UNAVAILABLE, NULL, 0U);
        free(req_buf);
        return;
    }

    free(req_buf);
    uint32_t err = (module_id >= PV_RPC_MOD_SIDECAR_MIN && module_id <= PV_RPC_MOD_SIDECAR_MAX)
                       ? (uint32_t)PV_RPC_ERR_MODULE_UNAVAILABLE
                       : (uint32_t)PV_RPC_ERR_UNKNOWN_MODULE;
    (void)pv_send_guest_reply(host, buf_idx, call_id, module_id, proc_id, err, NULL, 0U);
}

static void pv_dispatch_g2h_reply(PvRpcHost *host, uint32_t buf_idx) {
    if (!host->chan.valid || buf_idx >= host->chan.pool_count) {
        return;
    }
    uint32_t paddr = pv_pkt_addr(&host->chan, buf_idx);
    uint32_t hdr[PV_RPC_PKT_HDR_WORDS];
    if (!pv_guest_read_words(host, paddr, host->chan.use_vma, hdr, PV_RPC_PKT_HDR_WORDS)) {
        host->h2g_buf_busy[buf_idx] = false;
        return;
    }

    uint32_t call_id   = hdr[PV_RPC_PKT_CALL_ID];
    uint32_t module_id = hdr[PV_RPC_PKT_MODULE_ID];
    uint32_t proc_id   = hdr[PV_RPC_PKT_PROC_ID];
    uint32_t status    = hdr[PV_RPC_PKT_STATUS];
    uint32_t rep_len   = hdr[PV_RPC_PKT_PAYLOAD_BYTES];
    if (rep_len > host->chan.max_payload_bytes) {
        rep_len = host->chan.max_payload_bytes;
    }

    uint8_t *rep_buf = (rep_len > 0U) ? (uint8_t *)malloc((size_t)rep_len) : NULL;
    if (rep_len > 0U && rep_buf != NULL) {
        if (!pv_guest_read_packed_bytes(host, paddr + PV_RPC_PKT_PAYLOAD_WORDS,
                                        host->chan.use_vma, rep_buf, rep_len)) {
            rep_len = 0U;
            status  = (uint32_t)PV_RPC_ERR_DMA_BOUNDS;
        }
    }

    for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_H2G; i++) {
        PvInflightH2G *inf = &host->inflight_h2g[i];
        if (!inf->in_use || inf->host_call_id != call_id) {
            continue;
        }
        int cidx = inf->client_idx;
        uint32_t client_call_id = inf->client_call_id;
        PvRpcReplyCallback cb = inf->cb;
        void *uctx = inf->user_ctx;
        uint32_t orig_buf = inf->guest_buf_idx;
        memset(inf, 0, sizeof(*inf));
        if (orig_buf < PV_RPC_POOL_MAX_COUNT) {
            host->h2g_buf_busy[orig_buf] = false;
        }

        if (cidx >= 0 && cidx < (int)PV_SIDECAR_MAX_CLIENTS && host->clients[cidx].active) {
            if (!pv_sidecar_send_rpc_frame(&host->clients[cidx], PV_SIDECAR_FRAME_RPC_REPLY,
                                           client_call_id, module_id, proc_id,
                                           status, rep_buf, rep_len)) {
                pv_sidecar_disconnect_client(host, cidx);
            }
        } else if (cidx == -1 && cb != NULL) {
            cb(uctx, call_id, status, rep_buf, rep_len);
        }
        break;
    }

    if (buf_idx < PV_RPC_POOL_MAX_COUNT) {
        host->h2g_buf_busy[buf_idx] = false;
    }
    free(rep_buf);
}

static uint32_t pv_drain_guest_queues(PvRpcHost *host) {
    if (host == NULL || !host->chan.valid) {
        return 0U;
    }
    uint32_t handled = 0U;
    uint32_t buf_idx = 0U;
    while (handled < 64U && pv_ring_pop(host, host->chan.g2h_call_q, host->chan.use_vma, &buf_idx)) {
        pv_dispatch_g2h_call(host, buf_idx);
        handled++;
    }
    while (handled < 128U && pv_ring_pop(host, host->chan.g2h_reply_q, host->chan.use_vma, &buf_idx)) {
        pv_dispatch_g2h_reply(host, buf_idx);
        handled++;
    }
    return handled;
}

/* ========================================================================== *
 * Host / Sidecar -> Guest Call Submission                                    *
 * ========================================================================== */

static uint32_t pv_submit_h2g_call(PvRpcHost *host, uint32_t module_id, uint32_t proc_id,
                                   const uint8_t *payload, uint32_t payload_len,
                                   int client_idx, uint32_t client_call_id,
                                   PvRpcReplyCallback on_reply, void *user_ctx) {
    if (host == NULL || !host->chan.valid) {
        return 0U;
    }
    if (payload_len > host->chan.max_payload_bytes) {
        return 0U;
    }

    /* Allocate a host-side packet buffer from [h2g_pool_start .. pool_count-1] */
    uint32_t buf_idx = PV_RPC_POOL_MAX_COUNT;
    for (uint32_t i = host->chan.h2g_pool_start; i < host->chan.pool_count; i++) {
        if (!host->h2g_buf_busy[i]) {
            buf_idx = i;
            break;
        }
    }
    if (buf_idx >= host->chan.pool_count) {
        return 0U;
    }

    PvInflightH2G *slot = NULL;
    for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_H2G; i++) {
        if (!host->inflight_h2g[i].in_use) {
            slot = &host->inflight_h2g[i];
            break;
        }
    }
    if (slot == NULL) {
        return 0U;
    }

    host->next_host_call_id = (host->next_host_call_id + 1U) & UINT32_C(0x0FFFFFFF);
    if (host->next_host_call_id == 0U) {
        host->next_host_call_id = 1U;
    }
    uint32_t call_id = host->next_host_call_id;

    uint32_t paddr = pv_pkt_addr(&host->chan, buf_idx);
    uint32_t hdr[PV_RPC_PKT_HDR_WORDS] = {
        PV_RPC_MSG_CALL,
        call_id,
        module_id,
        proc_id,
        0U,
        payload_len,
        0U,
        0U
    };
    if (!pv_guest_write_words_dtp(host, paddr, host->chan.use_vma, DTP_FIXNUM,
                                  hdr, PV_RPC_PKT_HDR_WORDS)) {
        return 0U;
    }
    if (payload_len > 0U && payload != NULL) {
        if (!pv_guest_write_packed_bytes(host, paddr + PV_RPC_PKT_PAYLOAD_WORDS,
                                         host->chan.use_vma, payload, payload_len)) {
            return 0U;
        }
    }
    if (!pv_ring_push(host, host->chan.h2g_call_q, host->chan.use_vma, buf_idx)) {
        return 0U;
    }

    host->h2g_buf_busy[buf_idx] = true;
    slot->in_use         = true;
    slot->host_call_id   = call_id;
    slot->client_call_id = client_call_id;
    slot->module_id      = module_id;
    slot->proc_id        = proc_id;
    slot->guest_buf_idx  = buf_idx;
    slot->client_idx     = client_idx;
    slot->cb             = on_reply;
    slot->user_ctx       = user_ctx;
    host->h2g_calls_total++;

    if (host->cb.raise_pv_irq != NULL) {
        host->cb.raise_pv_irq(host->cb.ctx, PV_IRQ_RPC_RX);
    }
    if (host->cb.wake_emu != NULL) {
        host->cb.wake_emu(host->cb.ctx);
    }
    return call_id;
}

/* ========================================================================== *
 * External Sidecar Protocol Handling                                         *
 * ========================================================================== */

static void pv_sidecar_send_ctrl_ack(PvSidecarClient *cl, uint32_t call_id,
                                     uint32_t status, uint32_t detail) {
    uint8_t buf[8];
    put_le32(buf + 0U, status);
    put_le32(buf + 4U, detail);
    (void)pv_sidecar_send_frame(cl, PV_SIDECAR_FRAME_CTRL_ACK, call_id, buf, sizeof(buf));
}

static void pv_sidecar_handle_frame(PvRpcHost *host, int cidx,
                                    uint32_t frame_type, uint32_t call_id,
                                    const uint8_t *payload, uint32_t payload_len) {
    PvSidecarClient *cl = &host->clients[cidx];

    switch (frame_type) {
    case PV_SIDECAR_FRAME_REGISTER_MOD: {
        WireReader wr = { payload, payload_len, 0U };
        uint32_t mod_id = 0U;
        char name[64];
        memset(name, 0, sizeof(name));
        if (!wr_read_u32(&wr, &mod_id)) {
            pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_INVALID_ARGS, 0U);
            return;
        }
        (void)wr_read_string(&wr, name, sizeof(name), NULL);
        if (mod_id == PV_RPC_MOD_HOST_SERVICES || mod_id == PV_RPC_MOD_GUEST_CONTROL ||
            mod_id == 0U || pv_find_sidecar_module_client(host, mod_id) >= 0) {
            pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_EXISTS, mod_id);
            return;
        }
        PvSidecarModule *mslot = NULL;
        for (uint32_t i = 0U; i < PV_SIDECAR_MAX_MODULES; i++) {
            if (!host->modules[i].in_use) {
                mslot = &host->modules[i];
                break;
            }
        }
        if (mslot == NULL) {
            pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_IO, mod_id);
            return;
        }
        mslot->in_use     = true;
        mslot->module_id  = mod_id;
        mslot->client_idx = cidx;
        snprintf(mslot->name, sizeof(mslot->name), "%s", name);
        pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_OK, mod_id);
        return;
    }

    case PV_SIDECAR_FRAME_UNREGISTER_MOD: {
        WireReader wr = { payload, payload_len, 0U };
        uint32_t mod_id = 0U;
        if (!wr_read_u32(&wr, &mod_id)) {
            pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_INVALID_ARGS, 0U);
            return;
        }
        for (uint32_t i = 0U; i < PV_SIDECAR_MAX_MODULES; i++) {
            if (host->modules[i].in_use &&
                host->modules[i].module_id == mod_id &&
                host->modules[i].client_idx == cidx) {
                memset(&host->modules[i], 0, sizeof(host->modules[i]));
                pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_OK, mod_id);
                return;
            }
        }
        pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_NOT_FOUND, mod_id);
        return;
    }

    case PV_SIDECAR_FRAME_RPC_REPLY: {
        if (payload_len < 12U) {
            return;
        }
        uint32_t mod_id  = get_le32(payload + 0U);
        uint32_t proc_id = get_le32(payload + 4U);
        uint32_t status  = get_le32(payload + 8U);
        const uint8_t *body = payload + 12U;
        uint32_t body_len   = payload_len - 12U;

        for (uint32_t i = 0U; i < PV_RPC_MAX_INFLIGHT_G2S; i++) {
            PvInflightG2S *inf = &host->inflight_g2s[i];
            if (inf->in_use && inf->client_idx == cidx && inf->call_id == call_id) {
                uint32_t gbuf = inf->guest_buf_idx;
                uint32_t omod = (mod_id != 0U) ? mod_id : inf->module_id;
                uint32_t oprc = (proc_id != 0U) ? proc_id : inf->proc_id;
                memset(inf, 0, sizeof(*inf));
                (void)pv_send_guest_reply(host, gbuf, call_id, omod, oprc, status, body, body_len);
                return;
            }
        }
        return;
    }

    case PV_SIDECAR_FRAME_RPC_CALL: {
        if (payload_len < 12U) {
            (void)pv_sidecar_send_rpc_frame(cl, PV_SIDECAR_FRAME_RPC_REPLY, call_id,
                                            0U, 0U, (uint32_t)PV_RPC_ERR_INVALID_ARGS, NULL, 0U);
            return;
        }
        uint32_t mod_id  = get_le32(payload + 0U);
        uint32_t proc_id = get_le32(payload + 4U);
        const uint8_t *body = payload + 12U;
        uint32_t body_len   = payload_len - 12U;

        uint32_t hcid = pv_submit_h2g_call(host, mod_id, proc_id, body, body_len,
                                           cidx, call_id, NULL, NULL);
        if (hcid == 0U) {
            (void)pv_sidecar_send_rpc_frame(cl, PV_SIDECAR_FRAME_RPC_REPLY, call_id,
                                            mod_id, proc_id,
                                            (uint32_t)PV_RPC_ERR_MODULE_UNAVAILABLE, NULL, 0U);
        }
        return;
    }

    default:
        pv_sidecar_send_ctrl_ack(cl, call_id, (uint32_t)PV_RPC_ERR_INVALID_ARGS, frame_type);
        return;
    }
}

static uint32_t pv_poll_sidecar(PvRpcHost *host) {
    if (host == NULL || !host->sidecar_active) {
        return 0U;
    }
    uint32_t events = 0U;

    /* Accept pending incoming connections */
    for (uint32_t attempt = 0U; attempt < PV_SIDECAR_MAX_CLIENTS; attempt++) {
        EmuEndpoint new_ep;
        emu_ipc_endpoint_init(&new_ep);
        int rc = host->sidecar_is_tcp
                     ? emu_ipc_tcp_listener_accept(&host->tcp_srv, &new_ep)
                     : emu_ipc_local_server_accept(&host->local_srv, &new_ep);
        if (rc <= 0) {
            break;
        }
        int free_idx = -1;
        for (int i = 0; i < (int)PV_SIDECAR_MAX_CLIENTS; i++) {
            if (!host->clients[i].active) {
                free_idx = i;
                break;
            }
        }
        if (free_idx < 0) {
            emu_ipc_endpoint_close(&new_ep);
            break;
        }
        uint8_t *rbuf = (uint8_t *)malloc(PV_SIDECAR_RX_CAP);
        if (rbuf == NULL) {
            emu_ipc_endpoint_close(&new_ep);
            break;
        }
        host->clients[free_idx].active = true;
        host->clients[free_idx].ep     = new_ep;
        host->clients[free_idx].rx_buf = rbuf;
        host->clients[free_idx].rx_len = 0U;
        host->clients[free_idx].rx_cap = PV_SIDECAR_RX_CAP;
        events++;
    }

    /* Non-blocking read & frame dispatch on connected clients */
    for (int i = 0; i < (int)PV_SIDECAR_MAX_CLIENTS; i++) {
        PvSidecarClient *cl = &host->clients[i];
        if (!cl->active) {
            continue;
        }
        for (uint32_t iter = 0U; iter < 8U && cl->active; iter++) {
            if (cl->rx_len < cl->rx_cap) {
                int64_t n = emu_ipc_read_nonblock(&cl->ep,
                                                  cl->rx_buf + cl->rx_len,
                                                  cl->rx_cap - cl->rx_len);
                if (n < 0) {
                    pv_sidecar_disconnect_client(host, i);
                    events++;
                    break;
                }
                if (n == 0) {
                    break;
                }
                cl->rx_len += (size_t)n;
            }

            bool processed = false;
            while (cl->active && cl->rx_len >= PV_SIDECAR_HEADER_BYTES) {
                uint32_t magic = get_le32(cl->rx_buf + 0U);
                uint32_t ftype = get_le32(cl->rx_buf + 4U);
                uint32_t cid   = get_le32(cl->rx_buf + 8U);
                uint32_t plen  = get_le32(cl->rx_buf + 12U);
                if (magic != PV_SIDECAR_FRAME_MAGIC || plen > PV_SIDECAR_MAX_PAYLOAD_BYTES) {
                    pv_sidecar_disconnect_client(host, i);
                    events++;
                    break;
                }
                size_t total = PV_SIDECAR_HEADER_BYTES + (size_t)plen;
                if (cl->rx_len < total) {
                    break;
                }
                uint8_t *copy = (plen > 0U) ? (uint8_t *)malloc((size_t)plen) : NULL;
                if (plen > 0U && copy != NULL) {
                    memcpy(copy, cl->rx_buf + PV_SIDECAR_HEADER_BYTES, (size_t)plen);
                }
                size_t rem = cl->rx_len - total;
                if (rem > 0U) {
                    memmove(cl->rx_buf, cl->rx_buf + total, rem);
                }
                cl->rx_len = rem;

                if (plen == 0U || copy != NULL) {
                    pv_sidecar_handle_frame(host, i, ftype, cid, copy, plen);
                }
                free(copy);
                events++;
                processed = true;
            }
            if (!processed) {
                break;
            }
        }
    }

    return events;
}

/* ========================================================================== *
 * IVPV Callback Hooks (Wired via pv_rpc_host_fill_ivpv_callbacks)            *
 * ========================================================================== */

static void pv_on_ctrl_change(void *ctx, uint32_t new_ctrl) {
    PvRpcHost *host = (PvRpcHost *)ctx;
    if (host == NULL) {
        return;
    }
    host->ivpv_ctrl = new_ctrl;
    if (new_ctrl == 0U) {
        memset(&host->chan, 0, sizeof(host->chan));
        pv_update_rpc_status(host);
    } else if (host->chan_addr_reg != 0U) {
        (void)pv_validate_channel(host, host->chan_addr_reg);
    }
}

static void pv_on_rpc_chan_pma(void *ctx, uint32_t chan_addr) {
    PvRpcHost *host = (PvRpcHost *)ctx;
    if (host == NULL) {
        return;
    }
    host->chan_addr_reg = chan_addr;
    (void)pv_validate_channel(host, chan_addr);
}

static void pv_on_rpc_doorbell(void *ctx, uint32_t doorbell_bits) {
    PvRpcHost *host = (PvRpcHost *)ctx;
    if (host == NULL) {
        return;
    }
    if (!host->chan.valid && host->chan_addr_reg != 0U) {
        (void)pv_validate_channel(host, host->chan_addr_reg);
    }
    if ((doorbell_bits & PV_RPC_DB_G2H_TX) != 0U) {
        (void)pv_drain_guest_queues(host);
    }
    if (host->cb.wake_emu != NULL) {
        host->cb.wake_emu(host->cb.ctx);
    }
}

static void pv_on_clip_op(void *ctx, uint32_t op_word, uint32_t buf_addr, uint32_t len_or_cap) {
    PvRpcHost *host = (PvRpcHost *)ctx;
    if (host == NULL) {
        return;
    }
    if (host->clipboard_main_thread_only) {
        host->pending_clip_mmio.pending    = true;
        host->pending_clip_mmio.op_word    = op_word;
        host->pending_clip_mmio.buf_addr   = buf_addr;
        host->pending_clip_mmio.len_or_cap = len_or_cap;
        return;
    }
    pv_exec_clip_mmio(host, op_word, buf_addr, len_or_cap);
}

/* ========================================================================== *
 * Public Host Shell API (pv_rpc_host_*)                                      *
 * ========================================================================== */

static bool pv_spec_is_tcp(const char *spec) {
    if (spec == NULL || spec[0] == '\0') {
        return false;
    }
    if (strncmp(spec, "tcp:", 4U) == 0) {
        return true;
    }
    if (spec[0] == '/' || spec[0] == '.' || spec[0] == '\\') {
        return false;
    }
    return strchr(spec, ':') != NULL;
}

bool pv_rpc_host_set_fs_root(PvRpcHost *host, const char *root_dir,
                             char *err_buf, size_t err_cap) {
    if (host == NULL) {
        return false;
    }
    pv_close_all_files(host);
    host->fs_root_enabled = false;
    host->fs_root_canon[0] = '\0';

    if (root_dir == NULL || root_dir[0] == '\0') {
        pv_update_rpc_status(host);
        return true;
    }

#if defined(_WIN32)
    char canon[PV_PATH_BUF_CAP];
    if (_fullpath(canon, root_dir, sizeof(canon)) == NULL) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "cannot resolve HOST: root '%s'", root_dir);
        }
        pv_update_rpc_status(host);
        return false;
    }
    pv_strip_trailing_seps(canon);
    struct _stat64 st;
    if (_stat64(canon, &st) != 0 || (st.st_mode & _S_IFDIR) == 0) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "HOST: root '%s' is not an accessible directory", root_dir);
        }
        pv_update_rpc_status(host);
        return false;
    }
    snprintf(host->fs_root_canon, sizeof(host->fs_root_canon), "%s", canon);
#else
    char canon[PATH_MAX];
    if (realpath(root_dir, canon) == NULL) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "cannot resolve HOST: root '%s': %s",
                     root_dir, strerror(errno));
        }
        pv_update_rpc_status(host);
        return false;
    }
    struct stat st;
    if (stat(canon, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "HOST: root '%s' is not a directory", root_dir);
        }
        pv_update_rpc_status(host);
        return false;
    }
    pv_strip_trailing_seps(canon);
    if (strlen(canon) + 1U > sizeof(host->fs_root_canon)) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "HOST: root path too long");
        }
        pv_update_rpc_status(host);
        return false;
    }
    strcpy(host->fs_root_canon, canon);
#endif

    host->fs_root_enabled = true;
    pv_update_rpc_status(host);
    return true;
}

PvRpcHost *pv_rpc_host_create(const PvRpcHostConfig *cfg, char *err_buf, size_t err_cap) {
    if (err_buf != NULL && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    PvRpcHost *host = (PvRpcHost *)calloc(1U, sizeof(PvRpcHost));
    if (host == NULL) {
        if (err_buf != NULL && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating PvRpcHost");
        }
        return NULL;
    }

    emu_ipc_local_server_init(&host->local_srv);
    emu_ipc_tcp_listener_init(&host->tcp_srv);

    if (cfg != NULL) {
        host->mem = cfg->mem;
        host->cb  = cfg->cb;
        host->clipboard_main_thread_only = cfg->clipboard_main_thread_only;

        if (cfg->host_fs_root != NULL && cfg->host_fs_root[0] != '\0') {
            if (!pv_rpc_host_set_fs_root(host, cfg->host_fs_root, err_buf, err_cap)) {
                pv_rpc_host_destroy(host);
                return NULL;
            }
        }

        if (cfg->sidecar_listen != NULL && cfg->sidecar_listen[0] != '\0') {
            bool is_tcp = pv_spec_is_tcp(cfg->sidecar_listen);
            const char *addr = (strncmp(cfg->sidecar_listen, "tcp:", 4U) == 0)
                                   ? (cfg->sidecar_listen + 4U)
                                   : cfg->sidecar_listen;
            host->sidecar_is_tcp = is_tcp;
            bool ok = is_tcp
                          ? emu_ipc_tcp_listener_open(&host->tcp_srv, addr, err_buf, err_cap)
                          : emu_ipc_local_server_open(&host->local_srv, addr, err_buf, err_cap);
            if (!ok) {
                pv_rpc_host_destroy(host);
                return NULL;
            }
            host->sidecar_active = true;
            if (is_tcp) {
                snprintf(host->sidecar_endpoint, sizeof(host->sidecar_endpoint),
                         "%s", host->tcp_srv.addr_spec);
            } else {
                snprintf(host->sidecar_endpoint, sizeof(host->sidecar_endpoint),
                         "%s", host->local_srv.path);
            }
        }
    }

    pv_update_rpc_status(host);
    return host;
}

void pv_rpc_host_reset(PvRpcHost *host) {
    if (host == NULL) {
        return;
    }
    pv_close_all_files(host);
    memset(&host->chan, 0, sizeof(host->chan));
    host->chan_addr_reg = 0U;
    host->ivpv_ctrl     = 0U;
    memset(host->inflight_g2s, 0, sizeof(host->inflight_g2s));
    memset(host->inflight_h2g, 0, sizeof(host->inflight_h2g));
    memset(host->h2g_buf_busy, 0, sizeof(host->h2g_buf_busy));

    free(host->pending_clip_rpc.set_text);
    memset(&host->pending_clip_rpc, 0, sizeof(host->pending_clip_rpc));
    memset(&host->pending_clip_mmio, 0, sizeof(host->pending_clip_mmio));

    pv_update_rpc_status(host);
}

void pv_rpc_host_destroy(PvRpcHost *host) {
    if (host == NULL) {
        return;
    }
    pv_close_all_files(host);
    for (int i = 0; i < (int)PV_SIDECAR_MAX_CLIENTS; i++) {
        if (host->clients[i].active) {
            emu_ipc_endpoint_close(&host->clients[i].ep);
            free(host->clients[i].rx_buf);
        }
    }
    if (host->sidecar_active) {
        if (host->sidecar_is_tcp) {
            emu_ipc_tcp_listener_close(&host->tcp_srv);
        } else {
            emu_ipc_local_server_close(&host->local_srv);
        }
    }
    free(host->pending_clip_rpc.set_text);
    free(host);
}

void pv_rpc_host_fill_ivpv_callbacks(PvRpcHost *host, IvpvHostCallbacks *out_cb) {
    if (out_cb == NULL) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (host == NULL) {
        return;
    }
    out_cb->ctx                 = host;
    out_cb->read_host_mono_us   = pv_host_mono_us;
    out_cb->read_host_wall_time = pv_host_wall_time;
    out_cb->on_ctrl_change      = pv_on_ctrl_change;
    out_cb->on_rpc_chan_pma     = pv_on_rpc_chan_pma;
    out_cb->on_rpc_doorbell     = pv_on_rpc_doorbell;
    out_cb->on_clip_op          = pv_on_clip_op;
}

uint32_t pv_rpc_host_poll(PvRpcHost *host) {
    if (host == NULL) {
        return 0U;
    }
    uint32_t n = 0U;
    n += pv_drain_guest_queues(host);
    n += pv_poll_sidecar(host);
    return n;
}

uint32_t pv_rpc_host_poll_main_thread(PvRpcHost *host) {
    if (host == NULL) {
        return 0U;
    }
    uint32_t handled = 0U;

    if (host->pending_clip_mmio.pending) {
        PvPendingClipMmio m = host->pending_clip_mmio;
        host->pending_clip_mmio.pending = false;
        pv_exec_clip_mmio(host, m.op_word, m.buf_addr, m.len_or_cap);
        handled++;
    }

    if (host->pending_clip_rpc.pending) {
        PvPendingClipRpc r = host->pending_clip_rpc;
        memset(&host->pending_clip_rpc, 0, sizeof(host->pending_clip_rpc));
        uint8_t *rep_buf = (host->chan.valid && host->chan.max_payload_bytes > 0U)
                               ? (uint8_t *)malloc((size_t)host->chan.max_payload_bytes)
                               : NULL;
        WireWriter ww = { rep_buf, (rep_buf != NULL) ? host->chan.max_payload_bytes : 0U, 0U, false };
        PvRpcErrorCode st = PV_RPC_ERR_IO;

        if (r.is_set) {
            if (host->cb.set_clipboard == NULL) {
                st = PV_RPC_ERR_MODULE_UNAVAILABLE;
            } else if (host->cb.set_clipboard(host->cb.ctx,
                                              r.set_text != NULL ? r.set_text : "",
                                              r.set_len)) {
                ww_write_u32(&ww, 1U);
                st = PV_RPC_OK;
            }
        } else {
            if (host->cb.get_clipboard == NULL) {
                ww_write_cstr(&ww, "");
                st = PV_RPC_OK;
            } else if (rep_buf != NULL && host->chan.max_payload_bytes > 8U) {
                uint32_t ccap = host->chan.max_payload_bytes - 8U;
                char *cbuf = (char *)malloc((size_t)ccap + 1U);
                size_t got = 0U;
                if (cbuf != NULL && host->cb.get_clipboard(host->cb.ctx, cbuf, (size_t)ccap, &got)) {
                    if (got > (size_t)ccap) {
                        got = (size_t)ccap;
                    }
                    ww_write_bytes(&ww, cbuf, (uint32_t)got);
                    st = ww.overflow ? PV_RPC_ERR_IO : PV_RPC_OK;
                }
                free(cbuf);
            }
        }
        (void)pv_send_guest_reply(host, r.guest_buf_idx, r.call_id, r.module_id, r.proc_id,
                                  (uint32_t)st, (st == PV_RPC_OK) ? rep_buf : NULL,
                                  (st == PV_RPC_OK) ? ww.len : 0U);
        free(rep_buf);
        free(r.set_text);
        handled++;
    }

    return handled;
}

uint32_t pv_rpc_host_call_guest(PvRpcHost *host, uint32_t module_id, uint32_t proc_id,
                                const uint8_t *payload, uint32_t payload_len,
                                PvRpcReplyCallback on_reply, void *user_ctx) {
    return pv_submit_h2g_call(host, module_id, proc_id, payload, payload_len,
                              -1, 0U, on_reply, user_ctx);
}

void pv_rpc_host_get_stats(const PvRpcHost *host, PvRpcHostStats *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (host == NULL || out == NULL) {
        return;
    }
    out->chan_valid         = host->chan.valid;
    out->vma_mode           = host->chan.use_vma;
    out->host_fs_enabled    = host->fs_root_enabled;
    out->sidecar_listening  = host->sidecar_active;
    out->sidecar_tcp_port   = (host->sidecar_active && host->sidecar_is_tcp)
                                  ? emu_ipc_bound_port(&host->tcp_srv)
                                  : 0U;
    out->g2h_calls_total    = host->g2h_calls_total;
    out->h2g_calls_total    = host->h2g_calls_total;
    out->dma_bytes_read     = host->dma_bytes_read;
    out->dma_bytes_written  = host->dma_bytes_written;
    out->sandbox_rejections = host->sandbox_rejections;

    for (uint32_t i = 0U; i < PV_SIDECAR_MAX_CLIENTS; i++) {
        if (host->clients[i].active) {
            out->sidecar_clients++;
        }
    }
    for (uint32_t i = 0U; i < PV_SIDECAR_MAX_MODULES; i++) {
        if (host->modules[i].in_use) {
            out->sidecar_modules++;
        }
    }
    for (uint32_t i = 0U; i < PV_FS_MAX_OPEN_FILES; i++) {
        if (host->files[i].in_use) {
            out->open_files++;
        }
    }
    size_t rlen = strlen(host->fs_root_canon);
    if (rlen >= sizeof(out->host_fs_root)) {
        rlen = sizeof(out->host_fs_root) - 1U;
    }
    memcpy(out->host_fs_root, host->fs_root_canon, rlen);
    out->host_fs_root[rlen] = '\0';
    snprintf(out->sidecar_endpoint, sizeof(out->sidecar_endpoint), "%s", host->sidecar_endpoint);
}
