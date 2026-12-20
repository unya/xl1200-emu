/*
 * SPDX-License-Identifier: MIT
 *
 * bug_report.c — Single-Archive Beta-Tester Bug Report & Debug Dump (.zip)
 *
 * From-scratch C11 implementation:
 *   - Pure C11 PKZIP writer with IEEE 802.3 CRC-32 and RFC 1951 Fixed-Huffman
 *     LZ77 DEFLATE compression (method 8, automatic Store method 0 fallback),
 *     requiring zero external CLI tools or compression libraries on Linux & Windows.
 *   - Packages into <root>/ inside one .zip archive:
 *       README.txt   - tester/developer manifest & privacy notice
 *       report.txt   - full CPU/FPA/stack/PC-window/Merlin/SCSI/Eth/Serial/VRAM/Debug dump
 *       config.scm   - privacy-sanitized machine configuration (basenames only)
 *       screen.ppm   - XL1200 VRAM + front-panel LED strip screenshot
 *       nvram.bin    - raw 2 KiB Mostek MK48T02 NVRAM dump
 *       state.snap   - sparse binary snapshot (when powered on & core loaded)
 */

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_bug_report.h"
#include "ivory_disasm.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_pv_host.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ========================================================================== *
 * 1. Small Utility Helpers (String Builder, Path Basename, UTC Timestamp)    *
 * ========================================================================== */

typedef struct StrBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} StrBuf;

static void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0U;
    sb->cap = 0U;
    sb->oom = false;
}

static void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0U;
    sb->cap = 0U;
}

static bool sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->oom) {
        return false;
    }
    size_t need = sb->len + extra + 1U;
    if (need <= sb->cap) {
        return true;
    }
    size_t ncap = sb->cap ? sb->cap : 4096U;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2U)) {
            sb->oom = true;
            return false;
        }
        ncap *= 2U;
    }
    char *p = (char *)realloc(sb->data, ncap);
    if (!p) {
        sb->oom = true;
        return false;
    }
    sb->data = p;
    sb->cap = ncap;
    return true;
}

static void sb_append_mem(StrBuf *sb, const char *s, size_t n) {
    if (!s || n == 0U || !sb_reserve(sb, n)) {
        return;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append_str(StrBuf *sb, const char *s) {
    if (s) {
        sb_append_mem(sb, s, strlen(s));
    }
}

static void sb_printf(StrBuf *sb, const char *fmt, ...) {
    if (sb->oom) {
        return;
    }
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        sb_append_mem(sb, tmp, (size_t)n);
        return;
    }
    if (!sb_reserve(sb, (size_t)n)) {
        return;
    }
    va_start(ap, fmt);
    (void)vsnprintf(sb->data + sb->len, (size_t)n + 1U, fmt, ap);
    va_end(ap);
    sb->len += (size_t)n;
}

static const char *br_basename(const char *path) {
    if (!path || path[0] == '\0') {
        return "(none)";
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return (base[0] != '\0') ? base : path;
}

static void br_set_err(char *err_buf, size_t err_cap, const char *fmt, ...) {
    if (!err_buf || err_cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err_buf, err_cap, fmt, ap);
    va_end(ap);
}

static void br_utc_now(struct tm *out_tm) {
    time_t now = time(NULL);
#if defined(_WIN32)
    if (gmtime_s(out_tm, &now) != 0) {
        memset(out_tm, 0, sizeof(*out_tm));
        out_tm->tm_year = 126;
        out_tm->tm_mday = 1;
    }
#else
    if (!gmtime_r(&now, out_tm)) {
        memset(out_tm, 0, sizeof(*out_tm));
        out_tm->tm_year = 126;
        out_tm->tm_mday = 1;
    }
#endif
}

void ivory_bug_report_default_filename(char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    struct tm t;
    br_utc_now(&t);
    snprintf(out, cap, "ivory-bug-report-%04d%02d%02d-%02d%02d%02d.zip",
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
             t.tm_hour, t.tm_min, t.tm_sec);
}

/* ========================================================================== *
 * 2. IEEE 802.3 CRC-32 & RFC 1951 Fixed-Huffman DEFLATE           *
 * ========================================================================== */

static uint32_t br_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    for (size_t i = 0U; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (UINT32_C(0xEDB88320) & mask);
        }
    }
    return ~crc;
}

typedef struct DeflateWriter {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    uint32_t bitbuf;
    int      bitcnt;
    bool     oom;
} DeflateWriter;

static bool dw_grow(DeflateWriter *dw, size_t extra) {
    if (dw->oom) {
        return false;
    }
    size_t need = dw->len + extra;
    if (need <= dw->cap) {
        return true;
    }
    size_t ncap = dw->cap ? dw->cap : 4096U;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2U)) {
            dw->oom = true;
            return false;
        }
        ncap *= 2U;
    }
    uint8_t *p = (uint8_t *)realloc(dw->buf, ncap);
    if (!p) {
        dw->oom = true;
        return false;
    }
    dw->buf = p;
    dw->cap = ncap;
    return true;
}

static inline void dw_put_bits(DeflateWriter *dw, uint32_t val, int nbits) {
    dw->bitbuf |= (val << dw->bitcnt);
    dw->bitcnt += nbits;
    while (dw->bitcnt >= 8) {
        if (dw->len >= dw->cap && !dw_grow(dw, 64U)) {
            return;
        }
        dw->buf[dw->len++] = (uint8_t)(dw->bitbuf & 0xFFU);
        dw->bitbuf >>= 8;
        dw->bitcnt -= 8;
    }
}

static inline uint32_t rev_bits(uint32_t v, int nbits) {
    uint32_t r = 0U;
    for (int i = 0; i < nbits; i++) {
        r = (r << 1) | (v & 1U);
        v >>= 1;
    }
    return r;
}

static inline void dw_put_litlen(DeflateWriter *dw, uint32_t sym) {
    if (sym <= 143U) {
        dw_put_bits(dw, rev_bits(0x30U + sym, 8), 8);
    } else if (sym <= 255U) {
        dw_put_bits(dw, rev_bits(0x190U + (sym - 144U), 9), 9);
    } else if (sym <= 279U) {
        dw_put_bits(dw, rev_bits(sym - 256U, 7), 7);
    } else {
        dw_put_bits(dw, rev_bits(0xC0U + (sym - 280U), 8), 8);
    }
}

static void dw_put_match(DeflateWriter *dw, uint32_t match_len, uint32_t dist) {
    static const uint16_t k_lbase[29] = {
        3,4,5,6,7,8,9,10, 11,13,15,17, 19,23,27,31,
        35,43,51,59, 67,83,99,115, 131,163,195,227, 258
    };
    static const uint8_t k_lextra[29] = {
        0,0,0,0,0,0,0,0, 1,1,1,1, 2,2,2,2,
        3,3,3,3, 4,4,4,4, 5,5,5,5, 0
    };
    static const uint16_t k_dbase[30] = {
        1,2,3,4, 5,7, 9,13, 17,25, 33,49, 65,97, 129,193,
        257,385, 513,769, 1025,1537, 2049,3073, 4097,6145,
        8193,12289, 16385,24577
    };
    static const uint8_t k_dextra[30] = {
        0,0,0,0, 1,1, 2,2, 3,3, 4,4, 5,5, 6,6,
        7,7, 8,8, 9,9, 10,10, 11,11, 12,12, 13,13
    };

    uint32_t li = 28U;
    if (match_len < 258U) {
        for (uint32_t i = 0U; i < 28U; i++) {
            if (match_len < k_lbase[i + 1U]) {
                li = i;
                break;
            }
        }
    }
    dw_put_litlen(dw, 257U + li);
    if (k_lextra[li] > 0U) {
        dw_put_bits(dw, match_len - k_lbase[li], (int)k_lextra[li]);
    }

    uint32_t di = 29U;
    for (uint32_t i = 0U; i < 29U; i++) {
        if (dist < k_dbase[i + 1U]) {
            di = i;
            break;
        }
    }
    dw_put_bits(dw, rev_bits(di, 5), 5);
    if (k_dextra[di] > 0U) {
        dw_put_bits(dw, dist - k_dbase[di], (int)k_dextra[di]);
    }
}

#define BR_LZ_HASH_BITS 15U
#define BR_LZ_HASH_SIZE (1U << BR_LZ_HASH_BITS)
#define BR_LZ_WIN_SIZE  32768U
#define BR_LZ_WIN_MASK  (BR_LZ_WIN_SIZE - 1U)
#define BR_LZ_MAX_CHAIN 8

static inline uint32_t lz_hash3(const uint8_t *p) {
    uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
    return ((v * UINT32_C(0x1E35A7BD)) >> (32U - BR_LZ_HASH_BITS)) & (BR_LZ_HASH_SIZE - 1U);
}

/* Raw RFC 1951 DEFLATE compression (single fixed-Huffman block).
 * Returns heap buffer in *out_buf / *out_len on success. */
static bool br_deflate_raw(const uint8_t *src, size_t src_len,
                           uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0U;

    int32_t *head = (int32_t *)malloc(BR_LZ_HASH_SIZE * sizeof(int32_t));
    int32_t *prev = (int32_t *)malloc(BR_LZ_WIN_SIZE * sizeof(int32_t));
    if (!head || !prev) {
        free(head);
        free(prev);
        return false;
    }
    for (size_t i = 0U; i < BR_LZ_HASH_SIZE; i++) {
        head[i] = -1;
    }
    for (size_t i = 0U; i < BR_LZ_WIN_SIZE; i++) {
        prev[i] = -1;
    }

    DeflateWriter dw;
    memset(&dw, 0, sizeof(dw));
    if (!dw_grow(&dw, (src_len / 2U) + 64U)) {
        free(head);
        free(prev);
        return false;
    }

    /* BFINAL=1, BTYPE=01 (fixed Huffman) */
    dw_put_bits(&dw, 1U, 1);
    dw_put_bits(&dw, 1U, 2);

    size_t pos = 0U;
    while (pos < src_len && !dw.oom) {
        uint32_t best_len = 0U;
        uint32_t best_dist = 0U;

        if (pos + 3U <= src_len) {
            uint32_t h = lz_hash3(&src[pos]);
            int32_t cand = head[h];
            prev[pos & BR_LZ_WIN_MASK] = cand;
            head[h] = (int32_t)pos;

            int chain = 0;
            while (cand >= 0 && chain < BR_LZ_MAX_CHAIN) {
                size_t dist = pos - (size_t)cand;
                if (dist == 0U || dist > BR_LZ_WIN_SIZE) {
                    break;
                }
                size_t max_l = src_len - pos;
                if (max_l > 258U) {
                    max_l = 258U;
                }
                if (max_l >= 3U &&
                    src[(size_t)cand] == src[pos] &&
                    src[(size_t)cand + 1U] == src[pos + 1U] &&
                    src[(size_t)cand + 2U] == src[pos + 2U]) {
                    size_t mlen = 3U;
                    while (mlen < max_l && src[(size_t)cand + mlen] == src[pos + mlen]) {
                        mlen++;
                    }
                    if ((uint32_t)mlen > best_len) {
                        best_len = (uint32_t)mlen;
                        best_dist = (uint32_t)dist;
                        if (best_len == 258U) {
                            break;
                        }
                    }
                }
                int32_t next_cand = prev[(size_t)cand & BR_LZ_WIN_MASK];
                if (next_cand >= cand) {
                    break;
                }
                cand = next_cand;
                chain++;
            }
        }

        if (best_len >= 3U) {
            dw_put_match(&dw, best_len, best_dist);
            size_t end_pos = pos + best_len;
            pos++;
            /* Insert skipped interior positions into hash chain for better ratios */
            while (pos < end_pos) {
                if (pos + 3U <= src_len) {
                    uint32_t h = lz_hash3(&src[pos]);
                    prev[pos & BR_LZ_WIN_MASK] = head[h];
                    head[h] = (int32_t)pos;
                }
                pos++;
            }
        } else {
            dw_put_litlen(&dw, (uint32_t)src[pos]);
            pos++;
        }
    }

    /* End-of-block symbol (256) and flush remaining bits */
    dw_put_litlen(&dw, 256U);
    if (dw.bitcnt > 0) {
        dw_put_bits(&dw, 0U, 8 - dw.bitcnt);
    }

    free(head);
    free(prev);

    if (dw.oom) {
        free(dw.buf);
        return false;
    }
    *out_buf = dw.buf;
    *out_len = dw.len;
    return true;
}

/* ========================================================================== *
 * 3. Standard PKZIP Archive Writer                                *
 * ========================================================================== */

typedef struct ZipEntryMeta {
    char    *name;
    uint16_t name_len;
    uint16_t method;
    uint16_t dos_time;
    uint16_t dos_date;
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_offset;
} ZipEntryMeta;

typedef struct ZipWriter {
    FILE         *fp;
    uint32_t      offset;
    uint16_t      dos_time;
    uint16_t      dos_date;
    ZipEntryMeta *entries;
    size_t        count;
    size_t        cap;
    bool          failed;
} ZipWriter;

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static bool zw_init(ZipWriter *zw, const char *path, const struct tm *utc_tm) {
    memset(zw, 0, sizeof(*zw));
    zw->fp = fopen(path, "wb");
    if (!zw->fp) {
        return false;
    }
    int yr = utc_tm->tm_year + 1900;
    if (yr < 1980) {
        yr = 1980;
    }
    zw->dos_date = (uint16_t)(((yr - 1980) << 9) | ((utc_tm->tm_mon + 1) << 5) | utc_tm->tm_mday);
    zw->dos_time = (uint16_t)((utc_tm->tm_hour << 11) | (utc_tm->tm_min << 5) | (utc_tm->tm_sec / 2));
    return true;
}

static void zw_cleanup(ZipWriter *zw) {
    if (zw->fp) {
        fclose(zw->fp);
        zw->fp = NULL;
    }
    for (size_t i = 0U; i < zw->count; i++) {
        free(zw->entries[i].name);
    }
    free(zw->entries);
    zw->entries = NULL;
    zw->count = 0U;
    zw->cap = 0U;
}

static bool zw_write_bytes(ZipWriter *zw, const void *buf, size_t len) {
    if (len == 0U) {
        return true;
    }
    if (zw->failed || !zw->fp || fwrite(buf, 1U, len, zw->fp) != len) {
        zw->failed = true;
        return false;
    }
    if (len > (size_t)(UINT32_MAX - zw->offset)) {
        zw->failed = true;
        return false;
    }
    zw->offset += (uint32_t)len;
    return true;
}

static bool zw_add_buffer(ZipWriter *zw, const char *entry_name,
                          const uint8_t *data, size_t len) {
    if (zw->failed || !entry_name || len > UINT32_MAX) {
        zw->failed = true;
        return false;
    }
    size_t nlen = strlen(entry_name);
    if (nlen == 0U || nlen > 65535U) {
        zw->failed = true;
        return false;
    }

    if (zw->count >= zw->cap) {
        size_t ncap = zw->cap ? (zw->cap * 2U) : 16U;
        ZipEntryMeta *ne = (ZipEntryMeta *)realloc(zw->entries, ncap * sizeof(ZipEntryMeta));
        if (!ne) {
            zw->failed = true;
            return false;
        }
        zw->entries = ne;
        zw->cap = ncap;
    }

    uint32_t crc = br_crc32(data, len);
    uint16_t method = 0U; /* Store */
    const uint8_t *payload = data;
    size_t payload_len = len;
    uint8_t *deflated = NULL;
    size_t deflated_len = 0U;

    if (len >= 32U && br_deflate_raw(data, len, &deflated, &deflated_len)) {
        if (deflated_len < len) {
            method = 8U; /* DEFLATE */
            payload = deflated;
            payload_len = deflated_len;
        } else {
            free(deflated);
            deflated = NULL;
        }
    }

    uint32_t local_off = zw->offset;
    uint8_t lfh[30];
    put_le32(lfh + 0, UINT32_C(0x04034B50));
    put_le16(lfh + 4, 20U);
    put_le16(lfh + 6, 0U);
    put_le16(lfh + 8, method);
    put_le16(lfh + 10, zw->dos_time);
    put_le16(lfh + 12, zw->dos_date);
    put_le32(lfh + 14, crc);
    put_le32(lfh + 18, (uint32_t)payload_len);
    put_le32(lfh + 22, (uint32_t)len);
    put_le16(lfh + 26, (uint16_t)nlen);
    put_le16(lfh + 28, 0U);

    bool ok = zw_write_bytes(zw, lfh, sizeof(lfh)) &&
              zw_write_bytes(zw, entry_name, nlen) &&
              zw_write_bytes(zw, payload, payload_len);
    free(deflated);
    if (!ok) {
        return false;
    }

    char *name_copy = (char *)malloc(nlen + 1U);
    if (!name_copy) {
        zw->failed = true;
        return false;
    }
    memcpy(name_copy, entry_name, nlen + 1U);

    ZipEntryMeta *m = &zw->entries[zw->count++];
    m->name = name_copy;
    m->name_len = (uint16_t)nlen;
    m->method = method;
    m->dos_time = zw->dos_time;
    m->dos_date = zw->dos_date;
    m->crc32 = crc;
    m->comp_size = (uint32_t)payload_len;
    m->uncomp_size = (uint32_t)len;
    m->local_offset = local_off;
    return true;
}

static bool zw_add_file(ZipWriter *zw, const char *entry_name, const char *disk_path) {
    FILE *fp = fopen(disk_path, "rb");
    if (!fp) {
        return false;
    }
    if (emu_fseek64(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    int64_t fsz = emu_ftell64(fp);
    if (fsz < 0 || (uint64_t)fsz > (uint64_t)UINT32_MAX) {
        fclose(fp);
        return false;
    }
    if (emu_fseek64(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    size_t sz = (size_t)fsz;
    uint8_t *buf = (sz > 0U) ? (uint8_t *)malloc(sz) : NULL;
    if (sz > 0U && !buf) {
        fclose(fp);
        return false;
    }
    if (sz > 0U && fread(buf, 1U, sz, fp) != sz) {
        free(buf);
        fclose(fp);
        return false;
    }
    fclose(fp);

    bool ok = zw_add_buffer(zw, entry_name, buf ? buf : (const uint8_t *)"", sz);
    free(buf);
    return ok;
}

static bool zw_finish(ZipWriter *zw) {
    if (zw->failed || !zw->fp) {
        zw_cleanup(zw);
        return false;
    }
    uint32_t cd_offset = zw->offset;
    for (size_t i = 0U; i < zw->count; i++) {
        const ZipEntryMeta *m = &zw->entries[i];
        uint8_t cdfh[46];
        put_le32(cdfh + 0, UINT32_C(0x02014B50));
        put_le16(cdfh + 4, 20U);
        put_le16(cdfh + 6, 20U);
        put_le16(cdfh + 8, 0U);
        put_le16(cdfh + 10, m->method);
        put_le16(cdfh + 12, m->dos_time);
        put_le16(cdfh + 14, m->dos_date);
        put_le32(cdfh + 16, m->crc32);
        put_le32(cdfh + 20, m->comp_size);
        put_le32(cdfh + 24, m->uncomp_size);
        put_le16(cdfh + 28, m->name_len);
        put_le16(cdfh + 30, 0U);
        put_le16(cdfh + 32, 0U);
        put_le16(cdfh + 34, 0U);
        put_le16(cdfh + 36, 0U);
        put_le32(cdfh + 38, 0U);
        put_le32(cdfh + 42, m->local_offset);
        if (!zw_write_bytes(zw, cdfh, sizeof(cdfh)) ||
            !zw_write_bytes(zw, m->name, m->name_len)) {
            zw_cleanup(zw);
            return false;
        }
    }
    uint32_t cd_size = zw->offset - cd_offset;

    uint8_t eocd[22];
    put_le32(eocd + 0, UINT32_C(0x06054B50));
    put_le16(eocd + 4, 0U);
    put_le16(eocd + 6, 0U);
    put_le16(eocd + 8, (uint16_t)zw->count);
    put_le16(eocd + 10, (uint16_t)zw->count);
    put_le32(eocd + 12, cd_size);
    put_le32(eocd + 16, cd_offset);
    put_le16(eocd + 20, 0U);
    if (!zw_write_bytes(zw, eocd, sizeof(eocd))) {
        zw_cleanup(zw);
        return false;
    }

    bool close_ok = (fclose(zw->fp) == 0);
    zw->fp = NULL;
    zw_cleanup(zw);
    return close_ok;
}

/* ========================================================================== *
 * 4. Diagnostic Report & Sanitized Config Generators                         *
 * ========================================================================== */

static const char *pc_phase_label(IvoryWord pc) {
    if (pc.q.data_type == DTP_EVEN_PC) {
        return "EVEN";
    }
    if (pc.q.data_type == DTP_ODD_PC) {
        return "ODD";
    }
    return "OTHER";
}

static const char *accel_tier_label(uint8_t tier) {
    switch (tier) {
    case IVORY_ACCEL_JIT_X64:      return "JIT-X64 (Basic-Block)";
    case IVORY_ACCEL_AVX2_ASM:     return "AVX2-ASM (x86-64-v3)";
    case IVORY_ACCEL_AVX2_C:       return "AVX2-C (x86-64-v3)";
    case IVORY_ACCEL_ARM64_ASM:    return "ARM64-ASM (ARMv8.0-A NEON)";
    case IVORY_ACCEL_ARM64_NEON_C: return "NEON-C (ARMv8.0-A)";
    default:                       return "Portable64";
    }
}

static void sb_append_escaped_scm_str(StrBuf *sb, const char *s) {
    sb_append_mem(sb, "\"", 1U);
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch == '\\' || ch == '"') {
                char esc[2] = { '\\', (char)ch };
                sb_append_mem(sb, esc, 2U);
            } else if (ch == '\n') {
                sb_append_str(sb, "\\n");
            } else if (ch == '\r') {
                sb_append_str(sb, "\\r");
            } else if (ch == '\t') {
                sb_append_str(sb, "\\t");
            } else {
                char c = (char)ch;
                sb_append_mem(sb, &c, 1U);
            }
        }
    }
    sb_append_mem(sb, "\"", 1U);
}

static void sb_append_opt_base_str(StrBuf *sb, const char *path) {
    if (!path || path[0] == '\0') {
        sb_append_str(sb, "#f");
    } else {
        sb_append_escaped_scm_str(sb, br_basename(path));
    }
}

/* Privacy-sanitized config.scm (basenames only for local paths; full hardware/runtime params). */
static void build_sanitized_config_scm(StrBuf *sb, const EmuMachineConfig *cfg) {
    const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)cfg->keymap_id);
    const char *km_name = kinfo ? kinfo->cli_name : "xl1200";
    bool clock_rt = (cfg->clock_pref == EMU_CLOCK_DETERMINISTIC) ? false : cfg->realtime_clock;

    sb_append_str(sb, "; Privacy-sanitized XL1200 machine configuration (local directory prefixes stripped)\n");
    sb_append_str(sb, "(define-machine\n");
    sb_append_str(sb, "  :name         ");
    sb_append_escaped_scm_str(sb, cfg->name);
    sb_append_str(sb, "\n");
    sb_printf(sb, "  :serial       %u\n", cfg->identity.main_serial);
    sb_printf(sb, "  :mfg-days     %u\n", (unsigned)cfg->identity.main_mfg_days);
    sb_printf(sb, "  :io-serial    %u\n", cfg->identity.io0_serial);
    sb_printf(sb, "  :io-part      %u\n", cfg->identity.io0_part_number);
    sb_printf(sb, "  :io-rev       '(%u %u %u)\n",
              (unsigned)cfg->identity.io0_mfg_rev,
              (unsigned)cfg->identity.io0_func_rev,
              (unsigned)cfg->identity.io0_minor_rev);
    if (cfg->identity.eco_reg != 0U) {
        sb_printf(sb, "  :eco          #x%08X\n", cfg->identity.eco_reg);
    }
    sb_printf(sb, "  :monitor      %s\n", (cfg->identity.monitor_type == 1U) ? ":sony" : ":philips");
    sb_printf(sb, "  :mac          \"%02x:%02x:%02x:%02x:%02x:%02x\"\n",
              (unsigned)cfg->identity.mac_addr[0], (unsigned)cfg->identity.mac_addr[1],
              (unsigned)cfg->identity.mac_addr[2], (unsigned)cfg->identity.mac_addr[3],
              (unsigned)cfg->identity.mac_addr[4], (unsigned)cfg->identity.mac_addr[5]);
    sb_append_str(sb, "  :nvram        ");
    sb_append_opt_base_str(sb, cfg->nvram_path);
    sb_append_str(sb, "\n");
    sb_printf(sb, "  :rtc-offset   %" PRId64 "\n", cfg->identity.rtc_offset_sec);
    sb_printf(sb, "  :ram-mw       %u\n", cfg->ram_mw ? cfg->ram_mw : 8U);
    sb_append_str(sb, "  :rom          ");
    if (cfg->rom_path[0] != '\0' && cfg->rom_hi_path[0] != '\0') {
        sb_append_str(sb, "'(");
        sb_append_escaped_scm_str(sb, br_basename(cfg->rom_path));
        sb_append_str(sb, " ");
        sb_append_escaped_scm_str(sb, br_basename(cfg->rom_hi_path));
        sb_append_str(sb, ")");
    } else {
        sb_append_opt_base_str(sb, cfg->rom_path);
    }
    sb_append_str(sb, "\n  :kernel       ");
    sb_append_opt_base_str(sb, cfg->kernel_path);
    sb_append_str(sb, "\n  :snapshot     ");
    sb_append_opt_base_str(sb, cfg->snapshot_path);
    sb_printf(sb, "\n  :clock        %s\n", clock_rt ? ":realtime" : ":deterministic");
    sb_printf(sb, "  :idle-yield   %s\n", cfg->idle_yield ? "#t" : "#f");
    if (cfg->autostart) {
        sb_append_str(sb, "  :autostart    #t\n");
    }
    if (cfg->vme_framethrower) {
        sb_append_str(sb, "  :color        :framethrower\n");
    } else if (cfg->vme_univision) {
        sb_append_str(sb, "  :color        :univision\n");
    }
    if (cfg->framethrower_boards != 0U) {
        sb_printf(sb, "  :framethrower-boards %u\n", (unsigned)cfg->framethrower_boards);
    }
    if (cfg->framethrower_mode == (int)FT_MODE_HLE) {
        sb_append_str(sb, "  :framethrower-mode :hle\n");
    } else if (cfg->framethrower_mode == (int)FT_MODE_LLE) {
        sb_append_str(sb, "  :framethrower-mode :lle\n");
    }
    if (cfg->framethrower_strict) {
        sb_append_str(sb, "  :framethrower-strict #t\n");
    }
    if (cfg->framethrower_fpu) {
        sb_append_str(sb, "  :framethrower-fpu #t\n");
    }
    if (cfg->framethrower_avp_mask != 0U) {
        char avp_line[64];
        snprintf(avp_line, sizeof(avp_line), "  :framethrower-avp 0x%02X\n",
                 (unsigned)cfg->framethrower_avp_mask);
        sb_append_str(sb, avp_line);
    }
    if (cfg->color_primary) {
        sb_append_str(sb, "  :color-primary #t\n");
    }
    if (cfg->vme_ivpv) {
        sb_append_str(sb, "  :vme-ivpv     #t\n");
    }
    if (cfg->vme_ivfb) {
        sb_printf(sb, "  :vme-ivfb     %u\n",
                  (unsigned)(cfg->ivfb_heads >= 1U && cfg->ivfb_heads <= 4U ? cfg->ivfb_heads : 1U));
    }
    if (cfg->pv_host_dir[0] != '\0') {
        sb_append_str(sb, "  :pv-host-dir  ");
        sb_append_opt_base_str(sb, cfg->pv_host_dir);
        sb_append_str(sb, "\n");
    }
    if (cfg->pv_rpc_socket[0] != '\0') {
        sb_append_str(sb, "  :pv-rpc-socket ");
        sb_append_opt_base_str(sb, cfg->pv_rpc_socket);
        sb_append_str(sb, "\n");
    }
    sb_printf(sb, "  :overscan     %s\n", cfg->overscan_trim ? ":trim" : ":full");
    sb_printf(sb, "  :keymap       :%s\n", km_name);
    sb_printf(sb, "  :mouse-mode   %s\n", cfg->mouse_capture ? ":capture" : ":relative");

    sb_append_str(sb, "  :scsi         '(");
    bool first = true;
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        const EmuMachineScsiCfg *sc = &cfg->scsi[i];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        if (!first) {
            sb_append_str(sb, "\n                  ");
        }
        first = false;
        const char *kstr = (sc->kind == SCSI_DEV_CDROM) ? ":cdrom"
                         : (sc->kind == SCSI_DEV_TAPE)  ? ":tape"
                                                        : ":disk";
        sb_printf(sb, "(%u %s ", i, kstr);
        sb_append_escaped_scm_str(sb, br_basename(sc->path));
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                sb_append_str(sb, " :mode :overlay");
                if (sc->overlay_path[0] != '\0') {
                    sb_append_str(sb, " :overlay ");
                    sb_append_escaped_scm_str(sb, br_basename(sc->overlay_path));
                }
            } else {
                sb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
            }
        } else if (sc->kind == SCSI_DEV_TAPE) {
            sb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
        }
        sb_append_str(sb, ")");
    }
    sb_append_str(sb, ")\n");

    sb_append_str(sb, "  :net          '(:mode ");
    if (cfg->net_mode == ETH_BACKEND_USER) {
        sb_append_str(sb, ":user :cidr ");
        sb_append_escaped_scm_str(sb, cfg->net_cidr[0] ? cfg->net_cidr : "10.0.2.0/24");
    } else if (cfg->net_mode == ETH_BACKEND_TAP) {
        sb_append_str(sb, ":tap :ifname ");
        sb_append_escaped_scm_str(sb, cfg->net_ifname);
    } else if (cfg->net_mode == ETH_BACKEND_PACKET) {
        sb_append_str(sb, ":veth :ifname ");
        sb_append_escaped_scm_str(sb, cfg->net_ifname);
    } else {
        sb_append_str(sb, ":none");
    }
    sb_append_str(sb, ")\n");
    sb_append_str(sb, "  :serial-a     ");
    sb_append_escaped_scm_str(sb, cfg->serial_a[0] ? cfg->serial_a : "none");
    sb_append_str(sb, "\n  :serial-b     ");
    sb_append_escaped_scm_str(sb, cfg->serial_b[0] ? cfg->serial_b : "none");
    sb_printf(sb, "\n  :debug-local  %s\n", cfg->debug_local ? "#t" : "#f");
    sb_printf(sb, "  :ckpt         '(:interval %" PRIu64 " :max %u :ttl %" PRIu64 "))\n",
              cfg->ckpt_interval, cfg->ckpt_max, cfg->ckpt_ttl);
}

static bool br_peek_vma(const IvoryBugReportParams *p, uint32_t vma,
                        IvoryWord *out, uint32_t *out_pma) {
    if (!p || !p->cpu || !p->mem || !out) {
        return false;
    }
    /* Check on-chip stack cache first (mirrors cpu.c / debug_ctl.c peek) */
    uint32_t low = p->cpu->stack_cache_lower_bound;
    uint32_t sp = (uint32_t)p->cpu->sp.q.pointer;
    if (vma >= low && vma <= sp && (vma - low) < IVORY_EMU_STACK_CACHE_SIZE) {
        *out = p->cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
        if (out_pma) {
            *out_pma = UINT32_C(0xFFFFFFFF);
        }
        return true;
    }
    if (p->api && p->api->ivory_mem_peek_vma) {
        return p->api->ivory_mem_peek_vma(p->cpu, vma, out, out_pma);
    }
    return false;
}

static const char *br_ft_policy_name(FrameThrowerMode m) {
    switch (m) {
    case FT_MODE_HLE: return "hle";
    case FT_MODE_LLE: return "lle";
    default:          return "auto";
    }
}

static const char *br_ft_exec_name(FrameThrowerExecMode m) {
    return (m == FT_EXEC_LLE) ? "LLE" : "HLE";
}

static const char *br_ft_run_state_name(FrameThrowerRunState s) {
    switch (s) {
    case FT_RUN_HALTED:      return "HALTED";
    case FT_RUN_RUNNING:     return "RUNNING";
    case FT_RUN_IDLE_PARK:   return "IDLE_PARK";
    case FT_RUN_P3_WAIT_RX:  return "P3_WAIT_RX";
    case FT_RUN_P3_WAIT_TX:  return "P3_WAIT_TX";
    case FT_RUN_VSYNC_WAIT:  return "VSYNC_WAIT";
    case FT_RUN_SINGLE_STEP: return "SINGLE_STEP";
    case FT_RUN_STALLED:     return "STALLED";
    default:                 return "UNKNOWN";
    }
}

static const char *br_ft_switch_reason_name(uint32_t reason) {
    switch (reason) {
    case 0U: return "init";
    case 1U: return "reset_latch";
    case 2U: return "custom_ucode";
    case 3U: return "snap";
    case 4U: return "forced";
    default: return "other";
    }
}

static const char *br_ft_hazard_name(FrameThrowerHazardKind k) {
    switch (k) {
    case FT_HAZARD_NONE:                       return "NONE";
    case FT_HAZARD_READ_FIFO_UNDERFLOW:        return "READ_FIFO_UNDERFLOW";
    case FT_HAZARD_READ_FIFO_OVERFLOW:         return "READ_FIFO_OVERFLOW";
    case FT_HAZARD_SLOW_LOCAL_BACK_TO_BACK:    return "SLOW_LOCAL_BACK_TO_BACK";
    case FT_HAZARD_LOCAL_READ_AFTER_MEM_READ:  return "LOCAL_READ_AFTER_MEM_READ";
    case FT_HAZARD_DIV_DURING_ABORT:           return "DIV_DURING_ABORT";
    case FT_HAZARD_NO_PREEMPT_TOO_LONG:        return "NO_PREEMPT_TOO_LONG";
    case FT_HAZARD_FIFO_PUSH_POP_TIMING:       return "FIFO_PUSH_POP_TIMING";
    case FT_HAZARD_DP_ADDR_GEN_DURING_RAS:     return "DP_ADDR_GEN_DURING_RAS";
    case FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT: return "INTERBOARD_WITH_NO_PREEMPT";
    case FT_HAZARD_CALL_STACK_OVERFLOW:        return "CALL_STACK_OVERFLOW";
    case FT_HAZARD_CALL_STACK_UNDERFLOW:       return "CALL_STACK_UNDERFLOW";
    case FT_HAZARD_ILLEGAL_DELAY_SLOT:         return "ILLEGAL_DELAY_SLOT";
    case FT_HAZARD_P3_FIFO_OVERFLOW:           return "P3_FIFO_OVERFLOW";
    case FT_HAZARD_P3_FIFO_UNDERFLOW:          return "P3_FIFO_UNDERFLOW";
    case FT_HAZARD_P3_DEADLOCK:                return "P3_DEADLOCK";
    case FT_HAZARD_DP_CONFIG_WHILE_ENABLED:    return "DP_CONFIG_WHILE_ENABLED";
    case FT_HAZARD_UNDECODED_BANK1_OP:         return "UNDECODED_BANK1_OP";
    case FT_HAZARD_POP_DURING_RAS:             return "POP_DURING_RAS";
    default:                                   return "UNKNOWN";
    }
}

static void build_diagnostic_report(StrBuf *sb, const IvoryBugReportParams *p,
                                    const struct tm *utc_tm, bool wrote_snap,
                                    bool wrote_ppm, bool wrote_nvram, bool wrote_cfg) {
    sb_append_str(sb, "========================================================================\n");
    sb_append_str(sb, "  Symbolics XL1200 / Ivory Rev 4 Emulator — Beta Bug Report Dump\n");
    sb_append_str(sb, "========================================================================\n");
    sb_printf(sb, "Captured (UTC)   : %04d-%02d-%02dT%02d:%02d:%02dZ\n",
              utc_tm->tm_year + 1900, utc_tm->tm_mon + 1, utc_tm->tm_mday,
              utc_tm->tm_hour, utc_tm->tm_min, utc_tm->tm_sec);
#if defined(_WIN32)
    sb_append_str(sb, "Host Platform    : Windows (MinGW-w64)\n");
#elif defined(__APPLE__)
    sb_append_str(sb, "Host Platform    : macOS\n");
#else
    sb_append_str(sb, "Host Platform    : Linux / POSIX\n");
#endif
#if defined(__x86_64__) || defined(_M_X64)
    sb_append_str(sb, "Host Arch        : x86_64\n");
#elif defined(__aarch64__) || defined(_M_ARM64)
    sb_append_str(sb, "Host Arch        : aarch64\n");
#else
    sb_append_str(sb, "Host Arch        : other\n");
#endif
    sb_printf(sb, "Build Timestamp  : %s %s\n", __DATE__, __TIME__);
    if (p->mem && p->mem->dcache) {
        sb_printf(sb, "CPU Accel Tier   : %s (tier=%u)\n",
                  accel_tier_label(p->mem->dcache->accel_tier),
                  (unsigned)p->mem->dcache->accel_tier);
    }
    sb_printf(sb, "Active Config    : %s\n", br_basename(p->active_cfg_path));
    sb_printf(sb, "Bundle Contents  : report.txt%s%s%s%s\n\n",
              wrote_cfg   ? ", config.scm" : "",
              wrote_ppm   ? ", screen.ppm" : "",
              wrote_nvram ? ", nvram.bin"  : "",
              wrote_snap  ? ", state.snap" : " (state.snap omitted: powered off or core unavailable)");

    /* 1. Runtime & Debug Control State */
    sb_append_str(sb, "[Runtime Control]\n");
    if (p->dbg) {
        sb_printf(sb, "  powered_off=%s paused=%s realtime_clock=%s idle_yield=%s\n",
                  p->dbg->powered_off ? "true" : "false",
                  p->dbg->paused ? "true" : "false",
                  p->dbg->realtime_clock ? "true" : "false",
                  p->dbg->idle_yield_enabled ? "true" : "false");
        sb_printf(sb, "  overscan_trim=%s mouse_capture_mode=%s state_mlocked=%s\n",
                  p->dbg->overscan_trim ? "true" : "false",
                  p->dbg->mouse_capture_mode ? "capture" : "relative",
                  p->dbg->state_mlocked ? "true" : "false");
        sb_printf(sb, "  boot_rom=%s boot_rom_hi=%s boot_kernel=%s boot_entry=0x%08X\n",
                  br_basename(p->dbg->boot_rom_path),
                  br_basename(p->dbg->boot_rom_hi_path),
                  br_basename(p->dbg->boot_kernel_path),
                  p->dbg->boot_entry_vma);
        sb_printf(sb, "  idle_yield_count=%" PRIu64 " idle_yield_us=%" PRIu64
                      " breakpoints=%zu break_hit=%s (0x%08X)\n",
                  p->dbg->idle_yield_count, p->dbg->idle_yield_us,
                  p->dbg->num_breakpoints,
                  p->dbg->break_hit ? "true" : "false", p->dbg->break_hit_vma);
        for (size_t i = 0U; i < p->dbg->num_breakpoints && i < DEBUG_CTL_MAX_BREAKPOINTS; i++) {
            sb_printf(sb, "    bp[%zu] = 0x%08X\n", i, p->dbg->breakpoints[i]);
        }
    } else {
        sb_append_str(sb, "  (DebugCtlServer unavailable)\n");
    }

    /* 2. Ivory CPU State */
    sb_append_str(sb, "\n[Ivory Rev 4 CPU State]\n");
    if (p->cpu) {
        const IvoryCpu *c = p->cpu;
        sb_printf(sb, "  status        : %s (%d) halted=%s trap_depth=%d\n",
                  debug_ctl_status_name(c->last_status), (int)c->last_status,
                  c->halted ? "true" : "false", c->trap_depth);
        if (c->error_msg[0] != '\0') {
            sb_printf(sb, "  error_msg     : %s\n", c->error_msg);
        }
        sb_printf(sb, "  instr_count   : %" PRIu64 "  cycle_count=%" PRIu64 "  us_clock=%u\n",
                  c->instr_count, c->cycle_count, c->microsecond_clock);
        sb_printf(sb, "  last_trap     : 0o%04o (0x%04X)  last_fault_vma=0x%08X\n",
                  (unsigned)c->last_trap, (unsigned)c->last_trap, c->last_fault_vma);
        sb_printf(sb, "  PC            : %s:0x%08X (dtp=0%02o cdr=%u raw=0x%010" PRIX64 ")\n",
                  pc_phase_label(c->pc), (uint32_t)c->pc.q.pointer,
                  (unsigned)c->pc.q.data_type, (unsigned)c->pc.q.cdr_code, c->pc.raw);
        sb_printf(sb, "  D-PC          : %s:0x%08X (raw=0x%010" PRIX64 ")\n",
                  pc_phase_label(c->d_pc), (uint32_t)c->d_pc.q.pointer, c->d_pc.raw);
        sb_printf(sb, "  CONTINUATION  : %s:0x%08X (raw=0x%010" PRIX64 ")\n",
                  pc_phase_label(c->continuation), (uint32_t)c->continuation.q.pointer,
                  c->continuation.raw);
        sb_printf(sb, "  FP=0x%08X  LP=0x%08X  SP=0x%08X  MACRO-SP=0x%08X  EA=0x%08X\n",
                  (uint32_t)c->fp.q.pointer, (uint32_t)c->lp.q.pointer,
                  (uint32_t)c->sp.q.pointer, (uint32_t)c->macro_sp.q.pointer,
                  (uint32_t)c->ea.q.pointer);
        sb_printf(sb, "  SC_LOWER=0x%08X  SC_OVERFLOW=0x%08X  CHIP_REV=%u  ADDR_MASK=0x%08X\n",
                  c->stack_cache_lower_bound, c->stack_cache_overflow_limit,
                  c->chip_revision, c->address_mask);
        sb_printf(sb, "  CR=0x%08X (arg_sz=%u extra=%u caller_sz=%u call_started=%u "
                      "cleanup=%u/%u/%u trap_mode=%u trap_on_exit=%u)\n",
                  c->cr.raw,
                  (unsigned)c->cr.bits.argument_size,
                  (unsigned)c->cr.bits.extra_argument,
                  (unsigned)c->cr.bits.caller_frame_size,
                  (unsigned)c->cr.bits.call_started,
                  (unsigned)c->cr.bits.cleanup_in_progress,
                  (unsigned)c->cr.bits.cleanup_bindings,
                  (unsigned)c->cr.bits.cleanup_catch,
                  (unsigned)c->cr.bits.trap_mode,
                  (unsigned)c->cr.bits.trap_on_exit);
        sb_printf(sb, "  ALU_CTRL=0x%08X  CUR_INSTR=0x%010" PRIX64 "  MEM_DATA=0x%010" PRIX64
                      "  IMM=0x%010" PRIX64 "\n",
                  c->alu_ctrl.raw, c->current_instruction.raw,
                  c->memory_data.raw, c->immediate_reg.raw);
        sb_printf(sb, "  BAR0=0x%010" PRIX64 "  BAR1=0x%010" PRIX64
                      "  BAR2=0x%010" PRIX64 "  BAR3=0x%010" PRIX64 "\n",
                  c->bar[0].raw, c->bar[1].raw, c->bar[2].raw, c->bar[3].raw);
        sb_printf(sb, "  PREEMPT=0x%08X  EPHEM_OLD=0x%08X  ZONE_OLD=0x%08X  MEM_CTRL=0x%08X\n",
                  c->preempt_reg, c->ephemeral_oldspace, c->zone_oldspace, c->memory_ctrl);
        sb_printf(sb, "  ICACHE=0x%08X  PREFETCH=0x%08X  MAP_CTRL=0x%08X  ECC=0x%08X@0x%08X\n",
                  c->icache_ctrl, c->prefetcher_ctrl, c->map_cache_ctrl,
                  c->ecc_log, c->ecc_log_addr);
        sb_printf(sb, "  FPA (W3x64)   : r0=%08X_%08X r1=%08X_%08X r2=%08X_%08X res=%08X_%08X "
                      "last_op=0x%04X cond=0x%02X fpex=0x%02X\n",
                  c->fpa.r0_hi, c->fpa.r0_lo, c->fpa.r1_hi, c->fpa.r1_lo,
                  c->fpa.r2_hi, c->fpa.r2_lo, c->fpa.res_hi, c->fpa.res_lo,
                  (unsigned)c->fpa.last_op, (unsigned)c->fpa.last_cond,
                  (unsigned)c->fpa.last_fpex);

        /* Non-zero scratchpad registers */
        int sp_nz = 0;
        for (int i = 0; i < 64; i++) {
            if (c->scratchpad[i].raw != 0U) {
                sp_nz++;
            }
        }
        if (sp_nz > 0) {
            sb_printf(sb, "  Scratchpad (%d non-zero):\n", sp_nz);
            for (int i = 0; i < 64; i++) {
                if (c->scratchpad[i].raw != 0U) {
                    sb_printf(sb, "    #o10%02o: dtp=0%02o cdr=%u ptr=0x%08X (0x%010" PRIX64 ")\n",
                              i, (unsigned)c->scratchpad[i].q.data_type,
                              (unsigned)c->scratchpad[i].q.cdr_code,
                              (uint32_t)c->scratchpad[i].q.pointer, c->scratchpad[i].raw);
                }
            }
        }

        /* Trap Context Summary */
        {
            IvorySymTrapInfo ti;
            ivory_sym_resolve_trap(p->api, c, &ti);
            sb_printf(sb, "  trap_context  : mode=%s(%u) vec=%s(0o%04o) fault=0x%08X handler=0x%08X",
                      ti.trap_mode_name, (unsigned)ti.trap_mode,
                      ti.trap_name, (unsigned)ti.last_trap,
                      ti.fault_vma, ti.handler_vma);
            if (ti.handler_sym[0] != '\0') {
                sb_printf(sb, " (%.80s)", ti.handler_sym);
            }
            if (ti.has_microstate) {
                sb_printf(sb, " ustate=0x%04X(%s)", (unsigned)ti.microstate, ti.microstate_name);
            }
            sb_append_str(sb, "\n");
        }

        /* Instruction window around PC (side-effect-free symbolic disassembly) */
        uint32_t pc_vma = (uint32_t)c->pc.q.pointer;
        bool pc_is_odd = ((IvoryDataType)c->pc.q.data_type == DTP_ODD_PC);
        if (p->mem && p->api && p->api->ivory_mem_peek_vma && pc_vma != 0U) {
            IvorySymFuncInfo pc_fn;
            if (ivory_sym_resolve_pc(p->api, c, pc_vma, &pc_fn) && pc_fn.found) {
                sb_printf(sb, "\n[Instruction Window Around PC — %.96s+0x%X]\n",
                          pc_fn.name, pc_fn.word_offset);
            } else {
                sb_append_str(sb, "\n[Instruction Window Around PC]\n");
            }
            uint32_t start = (pc_vma >= 8U) ? (pc_vma - 8U) : 0U;
            for (uint32_t a = start; a <= pc_vma + 8U; a++) {
                IvoryWord w;
                uint32_t pma = 0U;
                if (br_peek_vma(p, a, &w, &pma)) {
                    IvoryDisasmLine lines[2];
                    size_t nlines = ivory_disasm_word(a, w, lines);
                    for (size_t li = 0U; li < nlines; li++) {
                        bool at_pc = (a == pc_vma) &&
                                     (lines[li].is_fullword ? !pc_is_odd : (lines[li].is_odd == pc_is_odd));
                        char compact[256];
                        (void)ivory_disasm_format_compact(&lines[li], compact, sizeof(compact));
                        char sym_note[128];
                        sym_note[0] = '\0';
                        if (lines[li].is_fullword && ivory_is_call_starter(w)) {
                            IvorySymFuncInfo callee;
                            if (ivory_sym_resolve_pc(p->api, c, (uint32_t)w.q.pointer, &callee) &&
                                callee.found) {
                                (void)snprintf(sym_note, sizeof(sym_note), " -> %.96s", callee.name);
                            }
                        }
                        if (li == 0U) {
                            sb_printf(sb, "  %s 0x%08X:%c [%u:%02o:%08X] %s%s\n",
                                      at_pc ? "=>" : "  ", a,
                                      lines[li].is_fullword ? 'W' : 'E',
                                      (unsigned)w.q.cdr_code, (unsigned)w.q.data_type,
                                      (uint32_t)w.q.pointer, compact, sym_note);
                        } else {
                            sb_printf(sb, "  %s 0x%08X:O [%u:%02o:%08X] %s\n",
                                      at_pc ? "=>" : "  ", a,
                                      (unsigned)w.q.cdr_code, (unsigned)w.q.data_type,
                                      (uint32_t)w.q.pointer, compact);
                        }
                    }
                } else {
                    sb_printf(sb, "  %s 0x%08X: <unmapped>\n", (a == pc_vma) ? "=>" : "  ", a);
                }
                if (a == UINT32_MAX) {
                    break;
                }
            }
        }

        /* Control stack top & symbolic frame backtrace */
        if (p->mem) {
            sb_append_str(sb, "\n[Control Stack Top (up to 32 words from SP)]\n");
            uint32_t sp = (uint32_t)c->sp.q.pointer;
            uint32_t fp = (uint32_t)c->fp.q.pointer;
            uint32_t lo = (sp >= 31U) ? (sp - 31U) : 0U;
            for (uint32_t a = sp; a >= lo; a--) {
                IvoryWord w;
                if (br_peek_vma(p, a, &w, NULL)) {
                    char desc[128];
                    ivory_sym_describe_word(p->api, c, w, desc, sizeof(desc));
                    sb_printf(sb, "  %s%s 0x%08X: cdr=%u dtp=0%02o ptr=0x%08X  ; %.96s\n",
                              (a == sp) ? "SP" : "  ",
                              (a == fp) ? "FP" : "  ",
                              a, (unsigned)w.q.cdr_code, (unsigned)w.q.data_type,
                              (uint32_t)w.q.pointer, desc);
                }
                if (a == 0U) {
                    break;
                }
            }

            sb_append_str(sb, "\n[Symbolic Control Stack Backtrace (up to 16 frames)]\n");
            IvorySymFrame frames[16];
            size_t nframes = ivory_sym_backtrace(p->api, c, frames, 16U);
            for (size_t i = 0U; i < nframes; i++) {
                const IvorySymFrame *fr = &frames[i];
                if (fr->fn.found) {
                    sb_printf(sb, "  #%02u 0x%08X:%c  %.80s+0x%X  fp=0x%08X args=%u%s cr=0x%08X\n",
                              fr->index, fr->pc_vma, fr->pc_odd ? 'O' : 'E',
                              fr->fn.name, fr->fn.word_offset,
                              fr->fp, (unsigned)fr->arg_size,
                              fr->extra_arg ? "+ext" : "", fr->cr_raw);
                } else {
                    sb_printf(sb, "  #%02u 0x%08X:%c  <unknown>  fp=0x%08X args=%u%s cr=0x%08X\n",
                              fr->index, fr->pc_vma, fr->pc_odd ? 'O' : 'E',
                              fr->fp, (unsigned)fr->arg_size,
                              fr->extra_arg ? "+ext" : "", fr->cr_raw);
                }
            }
        }
    } else {
        sb_append_str(sb, "  (CPU state unavailable)\n");
    }

    /* 3. Memory & Watchpoints */
    sb_append_str(sb, "\n[Memory & Watchpoints]\n");
    if (p->mem) {
        uint64_t total_words = ivory_mem_total_words(p->mem);
        sb_printf(sb, "  total_ram_words=%" PRIu64 " (%.1f MW)  ram_words=%u (%.1f MW)"
                      "  vram_words=%u  map_epoch=%u  watchpoints=%u\n",
                  total_words, (double)total_words / 1048576.0,
                  p->mem->ram_words, (double)p->mem->ram_words / 1048576.0,
                  p->mem->vram_words, p->mem->map_epoch, p->mem->num_watchpoints);
        static const char *const k_bank_names[IVORY_MERLIN_NUM_MEM_BANKS] = {
            "Main", "Mem0", "Mem1", "Mem2"
        };
        for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
            uint32_t base_pma = 0U;
            uint32_t words = 0U;
            if (ivory_mem_bank_info(p->mem, bi, &base_pma, &words)) {
                sb_printf(sb, "  bank[%u] %-4s : base_pma=0x%08X  words=%u (%.1f MW)\n",
                          bi, k_bank_names[bi], base_pma, words,
                          (double)words / 1048576.0);
            }
        }
        if (p->mem->watch_hit) {
            sb_printf(sb, "  watch_hit=true idx=%u vma=0x%08X pma=0x%08X old=0x%010" PRIX64
                          " new=0x%010" PRIX64 "\n",
                      p->mem->watch_hit_idx, p->mem->watch_hit_vma, p->mem->watch_hit_pma,
                      p->mem->watch_hit_old.raw, p->mem->watch_hit_new.raw);
        }
    }

    /* 4. Merlin-II Board, SCSI, Ethernet, Console, Serial */
    sb_append_str(sb, "\n[Merlin-II Motherboard & Peripherals]\n");
    if (p->board) {
        const MerlinBoard *b = p->board;
        sb_printf(sb, "  leds=0x%08X  proc_cfg=0x%08X  proc_ctrl=0x%08X  mem_ctrl=0x%08X\n",
                  b->leds, b->proc_config.raw, b->proc_control.raw, b->mem_control);
        sb_printf(sb, "  cache_ctrl=0x%08X  vme_timeout/eco=0x%08X  irq_ctrl=0x%08X  irq_active=0x%08X\n",
                  b->cache_control, b->vme_timeout, b->irq_ctrl.raw, b->irq_active_cached);
        sb_printf(sb, "  vram_writes=%" PRIu64 "  mmio_act=%" PRIu64 "  main_serial=%u  mfg_days=%u\n",
                  b->vram_write_count, b->mmio_activity_count,
                  b->main_serial, (unsigned)b->main_mfg_days);
        sb_printf(sb, "  PIT irq_pending=%s ch0=(cnt=%u rel=%u mode=%u armed=%u) "
                      "ch1=(cnt=%u rel=%u) ch2=(cnt=%u rel=%u)\n",
                  b->pit.irq_pending ? "true" : "false",
                  (unsigned)b->pit.ch[0].count, (unsigned)b->pit.ch[0].reload,
                  (unsigned)b->pit.ch[0].mode, b->pit.ch[0].armed ? 1U : 0U,
                  (unsigned)b->pit.ch[1].count, (unsigned)b->pit.ch[1].reload,
                  (unsigned)b->pit.ch[2].count, (unsigned)b->pit.ch[2].reload);

        /* SCSI */
        sb_printf(sb, "\n[WD33C93A SCSI Bus]\n");
        sb_printf(sb, "  addr_reg=0x%02X aux=0x%02X merlin_ctrl=0x%08X dma_cnt=%u "
                      "irq=%s dma=%s activity=%" PRIu64 " last_wr=%s\n",
                  (unsigned)b->scsi.addr_reg, (unsigned)b->scsi.aux_status,
                  b->scsi.merlin_ctrl, b->scsi.dma_counter,
                  b->scsi.irq_pending ? "true" : "false",
                  b->scsi.dma_pending ? "true" : "false",
                  b->scsi.activity_count, b->scsi.last_was_write ? "true" : "false");
        for (uint8_t tid = 0U; tid < WD33C93_MAX_TARGETS; tid++) {
            const ScsiDiskTarget *t = &b->scsi.targets[tid];
            if (!t->attached) {
                continue;
            }
            const char *kstr = (t->kind == SCSI_DEV_CDROM) ? "CD-ROM"
                             : (t->kind == SCSI_DEV_TAPE)  ? "Tape"
                                                           : "Disk";
            const char *bname = (p->dbg && p->dbg->scsi_base_paths[tid][0])
                                    ? br_basename(p->dbg->scsi_base_paths[tid])
                                    : "(unnamed)";
            sb_printf(sb, "  ID %u (FEP %u): %-6s %s  size=%" PRIu64 "B blk=%u mode=%s "
                          "ovl_blks=%u sense=(%02X/%02X/%02X)\n",
                      (unsigned)tid, (unsigned)(7U + tid), kstr, bname,
                      t->size_bytes, t->block_size,
                      t->overlay_enabled ? "OVL" : (t->read_only ? "RO" : "RW"),
                      t->overlay_count,
                      (unsigned)t->sense_key, (unsigned)t->sense_asc, (unsigned)t->sense_ascq);
        }

        /* Ethernet */
        sb_printf(sb, "\n[Intel 82586 Ethernet]\n");
        sb_printf(sb, "  backend=%d mac=%02x:%02x:%02x:%02x:%02x:%02x init=%s irq=%s\n",
                  (int)b->eth.backend,
                  b->eth.mac_addr[0], b->eth.mac_addr[1], b->eth.mac_addr[2],
                  b->eth.mac_addr[3], b->eth.mac_addr[4], b->eth.mac_addr[5],
                  b->eth.initialized ? "true" : "false",
                  b->eth.irq_pending ? "true" : "false");
        sb_printf(sb, "  cu=%u ru=%u scb_status=0x%04X tx=%" PRIu64 " rx=%" PRIu64
                      " tx_err=%" PRIu64 " rx_err=%" PRIu64 " cd=%" PRIu64 "\n",
                  (unsigned)b->eth.cu_state, (unsigned)b->eth.ru_state,
                  (unsigned)b->eth.scb_status,
                  b->eth.tx_packets, b->eth.rx_packets,
                  b->eth.tx_errors, b->eth.rx_errors, b->eth.cd_events);

        /* Console & VRAM */
        size_t vram_nz = 0U, vram_nbg = 0U;
        uint64_t vram_hash = 0U;
        if (p->mem) {
            debug_ctl_compute_vram_metrics(b, p->mem, &vram_nz, &vram_nbg, &vram_hash);
        }
        sb_printf(sb, "\n[Console & VRAM]\n");
        sb_printf(sb, "  size=%ux%u stride=%u video_ctrl=0x%08X overscan_trim=%s status_bar=%s\n",
                  b->console.width, b->console.height, b->console.words_per_line,
                  b->console.video_ctrl,
                  b->console.overscan_trim ? "true" : "false",
                  b->console.status_bar_enabled ? "true" : "false");
        sb_printf(sb, "  vram_nonzero=%zu vram_nonbg=%zu vram_hash=0x%016" PRIX64 "\n",
                  vram_nz, vram_nbg, vram_hash);

        /* VMEbus, Color Graphics (Univision / FrameThrower / IVFB) & IVPV */
        if (b->vme && p->api && p->api->vme_bus_get_slot_info) {
            sb_append_str(sb, "\n[VMEbus Expansion & Color Graphics]\n");
            for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
                VmeSlotInfo si;
                memset(&si, 0, sizeof(si));
                if (!p->api->vme_bus_get_slot_info(b->vme, s, &si) || !si.occupied) {
                    continue;
                }
                sb_printf(sb, "  slot[%u]: %-20s kind=%u base=0x%08X size=0x%08X irq_vec=0x%02X irq_mask=0x%02X\n",
                          s, si.name[0] ? si.name : "-", (unsigned)si.kind,
                          si.base_addr, si.size_bytes,
                          (unsigned)si.irq_vector, (unsigned)si.pending_irq_mask);
            }
            if (p->api->vme_framethrower_get_status) {
                FrameThrowerStatus ft;
                memset(&ft, 0, sizeof(ft));
                if (p->api->vme_framethrower_get_status(b, &ft) && ft.attached) {
                    uint32_t nboards = (ft.num_photons >= 1U && ft.num_photons <= FT_NUM_PHOTONS)
                                           ? ft.num_photons
                                           : (((ft.main_control & FT_MC_BABY_BACKPLANE) != 0U)
                                                  ? 4U : 1U);
                    const char *ft_boards_tag = (nboards == 4U) ? "4B" : "1B";
                    sb_printf(sb, "  FrameThrower: %s ccu_primary=%s base=0x%08X %ux%u@%ubpp asq_run=%s folded=%s\n",
                              ft_boards_tag,
                              ft.ccu_primary ? "true" : "false", ft.base_addr,
                              ft.width, ft.height, ft.bpp,
                              ft.asq_running ? "true" : "false",
                              ft.folded_mode ? "true" : "false");
                    sb_printf(sb, "    mode: policy=%s latched=%s lle_active=%s strict=%s fpu=%s ucode_dirty=%s\n",
                              br_ft_policy_name(ft.mode_policy),
                              br_ft_exec_name(ft.latched_mode),
                              ft.lle_active ? "true" : "false",
                              ft.strict_hazards ? "true" : "false",
                              ft.fpu_enabled ? "true" : "false",
                              ft.ucode_dirty_since_latch ? "true" : "false");
                    if (ft.avp_mask != 0U) {
                        sb_printf(sb, "    avp: mask=0x%02X(ntsc=%u,601=%u,univ=%u) pattern=%u field=%u line=%u frame=%u host=%ux%u\n",
                                  (unsigned)ft.avp_mask,
                                  (ft.avp_mask & FT_AVP_MASK_NTSC) ? 1U : 0U,
                                  (ft.avp_mask & FT_AVP_MASK_601) ? 1U : 0U,
                                  (ft.avp_mask & FT_AVP_MASK_UNIVERSAL) ? 1U : 0U,
                                  (unsigned)ft.video_pattern,
                                  ft.avp_field_id, ft.avp_scanline_y, ft.avp_frame_seq,
                                  ft.avp_host_w, ft.avp_host_h);
                    }
                    sb_printf(sb, "    fp=0x%08X bit_fp=0x%08X mc=0x%08X vc=0x%08X mode0=0x%08X\n",
                              ft.frame_pointer, ft.bit_frame_pointer,
                              ft.main_control, ft.video_config, ft.mode0);
                    sb_printf(sb, "    vram_writes=%" PRIu64 " hle_cmds=%" PRIu64
                                  " hle_unimpl=%" PRIu64 "(last_op=%u,fp=0x%08X)"
                                  " asq_cycles=%" PRIu64 " hazards=%" PRIu64
                                  " vblanks=%" PRIu64 " dirty_seq=%u\n",
                              ft.vram_writes, ft.hle_cmds_executed,
                              ft.hle_unimpl_count, ft.hle_last_unimpl_op, ft.hle_last_unimpl_fp,
                              ft.total_asq_cycles, ft.total_hazards,
                              ft.vblank_count, ft.dirty_seq);
                    sb_printf(sb, "    hashes: main=0x%016" PRIX64 " sync=0x%016" PRIX64
                                  " profile=%.31s switches=%u\n",
                              ft.main_hash, ft.sync_hash,
                              ft.matched_profile[0] ? ft.matched_profile : "-",
                              ft.switch_count);
                    if (p->api->vme_framethrower_get_board_status) {
                        for (uint32_t bi = 0U; bi < nboards; bi++) {
                            FrameThrowerBoardStatus bs;
                            memset(&bs, 0, sizeof(bs));
                            if (!p->api->vme_framethrower_get_board_status(b, bi, &bs) ||
                                !bs.present) {
                                continue;
                            }
                            sb_printf(sb,
                                      "    board[%u]: comp=%u state=%s latched=%s pc=0x%04X(lvl=%u) sp=%u"
                                      " run=%u stall=%u idle=%u p3_stall=%u\n",
                                      bs.slot, bs.component,
                                      br_ft_run_state_name(bs.run_state),
                                      br_ft_exec_name(bs.latched_mode),
                                      bs.pc, bs.intr_level, bs.stack_depth,
                                      bs.asq_running ? 1U : 0U,
                                      bs.asq_stalled ? 1U : 0U,
                                      bs.idle_parked ? 1U : 0U,
                                      bs.p3_stalled ? 1U : 0U);
                            sb_printf(sb,
                                      "      mc=0x%08X vc=0x%08X ib=0x%08X comm=0x%08X fpu_ctrl=0x%08X"
                                      " fp=0x%08X bit_fp=0x%08X\n",
                                      bs.main_control, bs.video_config, bs.interboard_ctrl,
                                      bs.asq_comm, bs.fpu_control,
                                      bs.frame_pointer, bs.bit_frame_pointer);
                            sb_printf(sb,
                                      "      cycles=%" PRIu64 " irq=(sync:%" PRIu64 ",ext2:%" PRIu64
                                      ",ext4:%" PRIu64 ") p3=(rx:%u,tx_stalls:%u) hazards=%" PRIu64 "\n",
                                      bs.cycle_count, bs.sync_irq_count, bs.ext2_irq_count,
                                      bs.ext4_irq_count, bs.p3_rx_depth, bs.p3_tx_stalls,
                                      bs.hazard_count);
                            sb_printf(sb,
                                      "      fpu=(present=%u,run=%u,coint=%u,pc=0x%04X)"
                                      " hashes=(main=0x%016" PRIX64 ",sync=0x%016" PRIX64 ")\n",
                                      bs.fpu_present ? 1U : 0U,
                                      bs.fpu_running ? 1U : 0U,
                                      bs.fpu_coint ? 1U : 0U,
                                      bs.fpu_pc, bs.main_hash, bs.sync_hash);
                        }
                    }
                    if (p->api->vme_framethrower_get_switch_log) {
                        FrameThrowerSwitchEvent sw[FT_SWITCH_LOG_CAP];
                        memset(sw, 0, sizeof(sw));
                        uint32_t nsw = p->api->vme_framethrower_get_switch_log(
                            b, sw, FT_SWITCH_LOG_CAP);
                        if (nsw > 0U) {
                            sb_printf(sb, "    switchover_log (%u entries):\n", nsw);
                            for (uint32_t si = 0U; si < nsw; si++) {
                                sb_printf(sb,
                                          "      #%" PRIu64 " %s->%s board=%u reason=%u(%s)"
                                          " main=0x%016" PRIX64 " sync=0x%016" PRIX64 " profile=%.31s\n",
                                          sw[si].seq,
                                          br_ft_exec_name(sw[si].prev_mode),
                                          br_ft_exec_name(sw[si].new_mode),
                                          sw[si].trigger_board, sw[si].reason,
                                          br_ft_switch_reason_name(sw[si].reason),
                                          sw[si].main_hash, sw[si].sync_hash,
                                          sw[si].profile[0] ? sw[si].profile : "-");
                            }
                        }
                    }
                    if (p->api->vme_framethrower_get_hazards) {
                        FrameThrowerHazardEntry hz[FT_HAZARD_RING_CAP];
                        memset(hz, 0, sizeof(hz));
                        uint64_t hz_total = 0U;
                        uint32_t nhz = p->api->vme_framethrower_get_hazards(
                            b, hz, FT_HAZARD_RING_CAP, &hz_total);
                        sb_printf(sb, "    hazards: total=%" PRIu64 " recent=%u\n", hz_total, nhz);
                        for (uint32_t hi = 0U; hi < nhz; hi++) {
                            uint32_t hpc = hz[hi].pc & UINT32_C(0x7FFF);
                            uint32_t hlvl = (hz[hi].pc >> 31) & 1U;
                            sb_printf(sb,
                                      "      [%02u] cyc=%" PRIu64 " board=%u pc=0x%04X(lvl=%u)"
                                      " kind=%u(%s) detail=0x%08X\n",
                                      hi, hz[hi].cycle, hz[hi].board_slot, hpc, hlvl,
                                      (unsigned)hz[hi].kind, br_ft_hazard_name(hz[hi].kind),
                                      hz[hi].detail);
                        }
                    }
                }
            }
            if (p->api->vme_ivpv_get_status) {
                IvpvStatusSnapshot pv;
                memset(&pv, 0, sizeof(pv));
                if (p->api->vme_ivpv_get_status(b, &pv) && pv.present) {
                    sb_printf(sb, "  IVPV: base=0x%08X feat=0x%X ctrl=0x%X irq_st=0x%X irq_mask=0x%X vec=0x%02X idle=%u\n",
                              pv.base_addr, pv.features, pv.ctrl,
                              pv.irq_status, pv.irq_mask, (unsigned)pv.irq_vector, pv.idle_count);
                    sb_printf(sb, "    rpc_chan=0x%08X rpc_st=0x%08X clip_st=0x%08X mouse_xy=0x%08X\n",
                              pv.rpc_chan_pma, pv.rpc_status, pv.clip_status, pv.mouse_xy);
                }
            }
            if (p->dbg && p->dbg->pv_rpc_host) {
                PvRpcHostStats ps;
                memset(&ps, 0, sizeof(ps));
                pv_rpc_host_get_stats((const PvRpcHost *)p->dbg->pv_rpc_host, &ps);
                sb_printf(sb, "  IVPV Host RPC: chan_valid=%s vma_mode=%s fs=%s sidecar=%s(clients=%u mods=%u)\n",
                          ps.chan_valid ? "true" : "false",
                          ps.vma_mode ? "true" : "false",
                          ps.host_fs_enabled ? "true" : "false",
                          ps.sidecar_listening ? "true" : "false",
                          ps.sidecar_clients, ps.sidecar_modules);
                sb_printf(sb, "    g2h=%" PRIu64 " h2g=%" PRIu64 " dma_r=%" PRIu64 " dma_w=%" PRIu64 " sandbox_rej=%" PRIu64 " root=%s\n",
                          ps.g2h_calls_total, ps.h2g_calls_total,
                          ps.dma_bytes_read, ps.dma_bytes_written,
                          ps.sandbox_rejections,
                          ps.host_fs_root[0] ? br_basename(ps.host_fs_root) : "(none)");
            }
        }
    }

    /* 5. Serial Host */
    if (p->serial_host) {
        sb_append_str(sb, "\n[DUSCC Serial Host]\n");
        for (uint8_t ch = 0U; ch < 2U; ch++) {
            Xl1200SerialChannelStatus st;
            serial_host_get_status(p->serial_host, ch, &st);
            sb_printf(sb, "  Ch.%c: %s port=%u tx=%" PRIu64 " rx=%" PRIu64 " err=%s\n",
                      (ch == 0U) ? 'A' : 'B',
                      st.connected ? "ONLINE" : "IDLE",
                      (unsigned)st.bound_port, st.tx_bytes, st.rx_bytes,
                      st.last_error[0] ? st.last_error : "(none)");
        }
    }

    /* 6. Checkpoints */
    if (p->ckpts) {
        sb_append_str(sb, "\n[Checkpoints & Input Log]\n");
        sb_printf(sb, "  checkpoints=%u unique_pages=%" PRIu64 " cow_bytes=%" PRIu64
                      " input_log_events=%zu\n",
                  p->ckpts->count,
                  ivory_ckpt_unique_pages(p->ckpts),
                  ivory_ckpt_memory_bytes(p->ckpts),
                  p->ckpts->input_count);
    }
}

/* ========================================================================== *
 * 5. Public Entry Point: ivory_bug_report_save_zip                           *
 * ========================================================================== */

IvoryStatus ivory_bug_report_save_zip(const char *zip_path,
                                      const IvoryBugReportParams *params,
                                      char *err_buf, size_t err_cap) {
    if (!zip_path || zip_path[0] == '\0' || !params) {
        br_set_err(err_buf, err_cap, "invalid arguments");
        return IVORY_ERR_INVALID_ARG;
    }

    struct tm utc_tm;
    br_utc_now(&utc_tm);
    char root_dir[64];
    snprintf(root_dir, sizeof(root_dir), "ivory-bug-report-%04d%02d%02d-%02d%02d%02d",
             utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
             utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec);

    char tmp_dir[256];
    if (!emu_temp_dir(tmp_dir, sizeof(tmp_dir))) {
        br_set_err(err_buf, err_cap, "failed to resolve temp directory");
        return IVORY_ERR_IO;
    }

    uint32_t pid = (uint32_t)emu_pid();
    char tmp_zip[1088];
    snprintf(tmp_zip, sizeof(tmp_zip), "%s.tmp.%u", zip_path, (unsigned)pid);

    ZipWriter zw;
    if (!zw_init(&zw, tmp_zip, &utc_tm)) {
        br_set_err(err_buf, err_cap, "cannot create archive '%s'", zip_path);
        return IVORY_ERR_IO;
    }

    bool wrote_ppm = false;
    bool wrote_color_ppm = false;
    bool wrote_nvram = false;
    bool wrote_snap = false;
    bool wrote_cfg = false;

    char entry_path[160];

    /* 1. Screenshot (screen.ppm) */
    if (params->board && params->mem && params->mem->vram) {
        char tmp_ppm[512];
        snprintf(tmp_ppm, sizeof(tmp_ppm), "%s/ivory_br_screen_%u.ppm", tmp_dir, (unsigned)pid);
        if (debug_ctl_dump_panel_ppm(tmp_ppm, &params->board->console, params->mem, false) == IVORY_OK) {
            snprintf(entry_path, sizeof(entry_path), "%s/screen.ppm", root_dir);
            if (zw_add_file(&zw, entry_path, tmp_ppm)) {
                wrote_ppm = true;
            }
        }
        (void)emu_unlink_file(tmp_ppm);
    }

    /* 1b. Optional VME Color Display Screenshot(s) (only when a color display card is attached) */
    if (params->board && params->board->vme && params->api &&
        params->api->vme_bus_get_display_info && params->api->vme_bus_render_rgba) {
        uint32_t head_written = 0U;
        for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
            for (uint32_t h = 0U; h < 4U; h++) {
                VmeDisplayInfo di;
                memset(&di, 0, sizeof(di));
                if (!params->api->vme_bus_get_display_info(params->board->vme, s, h, &di)) {
                    break;
                }
                if (di.width == 0U || di.height == 0U || di.width > 4096U || di.height > 4096U) {
                    continue;
                }
                if (head_written > 0U && !di.active) {
                    continue;
                }
                uint32_t npx = di.width * di.height;
                uint32_t *argb = (uint32_t *)malloc((size_t)npx * sizeof(uint32_t));
                if (!argb) {
                    continue;
                }
                if (params->api->vme_bus_render_rgba(params->board->vme, s, h, argb, npx)) {
                    char hdr_line[64];
                    int hlen = snprintf(hdr_line, sizeof(hdr_line), "P6\n%u %u\n255\n",
                                        di.width, di.height);
                    if (hlen > 0) {
                        size_t ppm_len = (size_t)hlen + (size_t)npx * 3U;
                        uint8_t *ppm_buf = (uint8_t *)malloc(ppm_len);
                        if (ppm_buf) {
                            memcpy(ppm_buf, hdr_line, (size_t)hlen);
                            uint8_t *dst = ppm_buf + (size_t)hlen;
                            for (uint32_t px_i = 0U; px_i < npx; px_i++) {
                                uint32_t px = argb[px_i];
                                dst[(size_t)px_i * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
                                dst[(size_t)px_i * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
                                dst[(size_t)px_i * 3U + 2U] = (uint8_t)(px & 0xFFU);
                            }
                            if (head_written == 0U) {
                                snprintf(entry_path, sizeof(entry_path), "%s/color-screen.ppm", root_dir);
                            } else {
                                snprintf(entry_path, sizeof(entry_path), "%s/color-screen-head%u.ppm",
                                         root_dir, (unsigned)(head_written + 1U));
                            }
                            if (zw_add_buffer(&zw, entry_path, ppm_buf, ppm_len)) {
                                wrote_color_ppm = true;
                                head_written++;
                            }
                            free(ppm_buf);
                        }
                    }
                }
                free(argb);
            }
        }
    }

    /* 2. Raw 2 KiB MK48T02 NVRAM dump (nvram.bin) */
    if (params->board) {
        snprintf(entry_path, sizeof(entry_path), "%s/nvram.bin", root_dir);
        if (zw_add_buffer(&zw, entry_path, params->board->nvram.ram, MK48T02_SIZE_BYTES)) {
            wrote_nvram = true;
        }
    }

    /* 3. Privacy-sanitized machine configuration (config.scm) */
    if (params->cfg) {
        StrBuf cfg_sb;
        sb_init(&cfg_sb);
        build_sanitized_config_scm(&cfg_sb, params->cfg);
        if (!cfg_sb.oom && cfg_sb.data && cfg_sb.len > 0U) {
            snprintf(entry_path, sizeof(entry_path), "%s/config.scm", root_dir);
            if (zw_add_buffer(&zw, entry_path, (const uint8_t *)cfg_sb.data, cfg_sb.len)) {
                wrote_cfg = true;
            }
        }
        sb_free(&cfg_sb);
    }

    /* 4. Sparse machine snapshot (state.snap) when powered on and core API available */
    bool is_powered_off = params->dbg && params->dbg->powered_off;
    if (params->include_snapshot && !is_powered_off &&
        params->cpu && params->mem && params->mem->ram && params->board && params->api) {
        char tmp_snap[512];
        snprintf(tmp_snap, sizeof(tmp_snap), "%s/ivory_br_state_%u.snap", tmp_dir, (unsigned)pid);
        if (ivory_snap_save_file(tmp_snap, params->cpu, params->mem, params->board,
                                 params->ckpts, params->api) == IVORY_OK) {
            snprintf(entry_path, sizeof(entry_path), "%s/state.snap", root_dir);
            if (zw_add_file(&zw, entry_path, tmp_snap)) {
                wrote_snap = true;
            }
        }
        (void)emu_unlink_file(tmp_snap);
    }

    /* 5. Full diagnostic report (report.txt) */
    StrBuf rep_sb;
    sb_init(&rep_sb);
    build_diagnostic_report(&rep_sb, params, &utc_tm,
                            wrote_snap, wrote_ppm, wrote_nvram, wrote_cfg);
    if (rep_sb.oom || !rep_sb.data) {
        sb_free(&rep_sb);
        zw_cleanup(&zw);
        (void)emu_unlink_file(tmp_zip);
        br_set_err(err_buf, err_cap, "out of memory building report.txt");
        return IVORY_ERR_OOM;
    }
    snprintf(entry_path, sizeof(entry_path), "%s/report.txt", root_dir);
    (void)zw_add_buffer(&zw, entry_path, (const uint8_t *)rep_sb.data, rep_sb.len);
    sb_free(&rep_sb);

    /* 6. Tester & developer README.txt */
    StrBuf rd_sb;
    sb_init(&rd_sb);
    sb_append_str(&rd_sb,
        "Symbolics XL1200 Emulator — Beta Bug Report Archive\n"
        "===================================================\n\n"
        "Please send this single .zip archive along with a brief description of\n"
        "what you were doing right before the error occurred.\n\n"
        "Files included:\n"
        "  - report.txt : CPU/FPA registers, stack backtrace, PC window, Merlin-II,\n"
        "                 SCSI/Ethernet/Serial/VRAM diagnostics, and runtime settings.\n");
    if (wrote_cfg) {
        sb_append_str(&rd_sb,
            "  - config.scm : Machine configuration (local directory paths stripped).\n");
    }
    if (wrote_ppm) {
        sb_append_str(&rd_sb,
            "  - screen.ppm : XL1200 console screen + front-panel LED strip capture.\n");
    }
    if (wrote_color_ppm) {
        sb_append_str(&rd_sb,
            "  - color-screen.ppm : VMEbus color monitor framebuffer capture.\n");
    }
    if (wrote_nvram) {
        sb_append_str(&rd_sb,
            "  - nvram.bin  : Raw 2 KiB Mostek MK48T02 NVRAM contents.\n");
    }
    if (wrote_snap) {
        sb_append_str(&rd_sb,
            "  - state.snap : Full sparse emulator snapshot (load with: ivory-xl1200 --load state.snap).\n");
    }
    sb_append_str(&rd_sb,
        "\nPrivacy note: Boot PROMs and SCSI disk/CD/tape images are NOT included.\n");
    if (!rd_sb.oom && rd_sb.data) {
        snprintf(entry_path, sizeof(entry_path), "%s/README.txt", root_dir);
        (void)zw_add_buffer(&zw, entry_path, (const uint8_t *)rd_sb.data, rd_sb.len);
    }
    sb_free(&rd_sb);

    if (!zw_finish(&zw)) {
        (void)emu_unlink_file(tmp_zip);
        br_set_err(err_buf, err_cap, "failed to finalize zip archive '%s'", zip_path);
        return IVORY_ERR_IO;
    }

    if (emu_atomic_replace(tmp_zip, zip_path) != 0) {
        (void)emu_unlink_file(tmp_zip);
        br_set_err(err_buf, err_cap, "failed to save archive '%s'", zip_path);
        return IVORY_ERR_IO;
    }
    return IVORY_OK;
}
