/*
 * SPDX-License-Identifier: MIT
 *
 * fep_convert.c — Standalone MacIvory FEPFS -> XL1200 Little-Endian SCSI Disk Converter,
 *                 Blank/FEPFS/SIMH-Tape Image Creator, and Image Inspector
 *
 * Clean-room C11 tool derived from:
 *   - genera-original/sun/sun-ux-support/src/fepfs.c (1280B page = 320 x 32-bit words,
 *     64 redundant LABL pages at blocks 0..63, big-endian host byte order on MacIvory/UX)
 *
 * Usage:
 *   ivory-fep-convert <input_macivory_fep0.raw> <output_xl1200_fep0.raw>
 *   ivory-fep-convert --create-blank <output_blank.raw> --size-mb <N>
 *   ivory-fep-convert --create-fepfs <output_fepfs.raw> --size-mb <N>
 *   ivory-fep-convert --create-tape <output.tap>
 *   ivory-fep-convert --info <image_path>
 */

#include "emu_io.h"
#include "ivory_fep_tools.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void set_err(char *err, size_t err_cap, const char *fmt, ...) {
    if (!err || err_cap == 0U || !fmt) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err, err_cap, fmt, ap);
    va_end(ap);
}

static void clear_err(char *err, size_t err_cap) {
    if (err && err_cap > 0U) {
        err[0] = '\0';
    }
}

static void copy_fep_str(char *dst, size_t dst_cap, const uint8_t *src, size_t src_len) {
    if (!dst || dst_cap == 0U) {
        return;
    }
    size_t n = (src_len < dst_cap - 1U) ? src_len : (dst_cap - 1U);
    size_t i = 0U;
    while (i < n && src[i] != '\0') {
        dst[i] = (char)src[i];
        i++;
    }
    dst[i] = '\0';
}

#define FEP_PAGE_BYTES          1280U
#define FEP_PAGE_WORDS          320U
#define FEP_LABEL_COPIES        64U
#define FEP_DIAG_PAGES          64U
#define FEP_BITS_PER_BLOCK      (FEP_PAGE_WORDS * 32U) /* 10240 bits per 1280B block */
#define FEP_SECTORS_PER_TRK     16U
#define FEP_UNIVERSAL_EPOCH     UINT64_C(2208988800) /* 1900-01-01 to 1970-01-01 */
#define MACIVORY_PREFIX         UINT64_C(0x400)
#define MACIVORY_FIRST_LABL     13U  /* Pages 0..12 zeroed in macivory_fep0.raw; 13..63 hold LABL */
#define CHUNK_PAGES             819U /* 819 * 1280 = 1,048,320 bytes (~1 MiB streaming buffer) */

#define SIMH_TAP_MARK_EOF       UINT32_C(0x00000000)
#define SIMH_TAP_MARK_EOM       UINT32_C(0xFFFFFFFF)
#define SIMH_TAP_MARK_ERASE_GAP UINT32_C(0xFFFFFFFE)
#define SIMH_TAP_LEN_MASK       UINT32_C(0x00FFFFFF)

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static uint32_t read_le32(const uint8_t *p) {
    return ((uint32_t)p[0])       |
           ((uint32_t)p[1] << 8)  |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void write_fep_str(uint8_t *dst, size_t max_bytes, const char *src) {
    memset(dst, 0, max_bytes);
    if (!src) {
        return;
    }
    size_t len = strlen(src);
    if (len > max_bytes) {
        len = max_bytes;
    }
    memcpy(dst, src, len);
}

static uint32_t fep_universal_time(void) {
    time_t now = time(NULL);
    uint64_t u = (now > 0) ? ((uint64_t)now + FEP_UNIVERSAL_EPOCH) : FEP_UNIVERSAL_EPOCH;
    return (uint32_t)(u & UINT64_C(0xFFFFFFFF));
}

static bool write_block_at(FILE *fp, uint64_t dpn, const uint8_t block[FEP_PAGE_BYTES]) {
    uint64_t off = dpn * (uint64_t)FEP_PAGE_BYTES;
    if (emu_fseek64(fp, off, SEEK_SET) != 0) {
        return false;
    }
    return fwrite(block, 1U, FEP_PAGE_BYTES, fp) == FEP_PAGE_BYTES;
}

static void build_fepf_header(uint8_t block[FEP_PAGE_BYTES],
                              const char *name, const char *type, const char *comment,
                              uint32_t seq, uint32_t timestamp,
                              bool has_extent, uint32_t ext_dpn, uint32_t ext_pages,
                              bool is_dir) {
    memset(block, 0, FEP_PAGE_BYTES);
    /* Common FEPH prefix (words 0..4) */
    memcpy(block + 0U * 4U, "FEPF", 4U);
    write_le32(block + 1U * 4U, 1U);         /* header_version = 1 */
    write_le32(block + 2U * 4U, 1U);         /* npages = 1 */
    write_le32(block + 3U * 4U, timestamp);  /* timestamp */
    write_le32(block + 4U * 4U, seq);        /* sequence_number */
    /* FEPF file properties (words 5..50) */
    write_le32(block + 5U * 4U, 0U);         /* owning_directory */
    write_le32(block + 6U * 4U, 1U);         /* version = 1 */
    write_fep_str(block + 7U * 4U, 4U, type);
    write_le32(block + 8U * 4U, timestamp);  /* creation_date */
    write_fep_str(block + 9U * 4U, 28U, "Benson");
    write_fep_str(block + 16U * 4U, 32U, name);
    write_fep_str(block + 24U * 4U, 96U, comment);
    write_le32(block + 48U * 4U, has_extent ? (ext_pages * FEP_PAGE_BYTES) : 0U); /* byte_length */
    uint32_t flags = UINT32_C(0x02) | (is_dir ? UINT32_C(0x01) : 0U); /* bit0=dir, bit1=ro */
    write_le32(block + 49U * 4U, flags);
    if (has_extent) {
        write_le32(block + 50U * 4U, 1U);        /* nentries = 1 */
        write_le32(block + 51U * 4U, ext_pages); /* fepp[0].npages (indirect=0) */
        write_le32(block + 52U * 4U, ext_dpn);   /* fepp[0].dpn */
    }
}

static void write_fepd_entry(uint8_t block[FEP_PAGE_BYTES], uint32_t idx,
                             const char *name, const char *type,
                             uint32_t version, uint32_t hdr_dpn) {
    /* fepd_entry_offset = 14 words (56 bytes), fepd_entry_size = 11 words (44 bytes) */
    uint8_t *e = block + 56U + (size_t)idx * 44U;
    write_fep_str(e + 0U, 32U, name);
    write_fep_str(e + 32U, 4U, type);
    write_le32(e + 36U, version);
    write_le32(e + 40U, hdr_dpn);
}

static void bswap32_buffer(uint8_t *buf, size_t nbytes) {
    for (size_t i = 0U; i + 3U < nbytes; i += 4U) {
        uint8_t b0 = buf[i + 0U];
        uint8_t b1 = buf[i + 1U];
        uint8_t b2 = buf[i + 2U];
        uint8_t b3 = buf[i + 3U];
        buf[i + 0U] = b3;
        buf[i + 1U] = b2;
        buf[i + 2U] = b1;
        buf[i + 3U] = b0;
    }
}

typedef struct TapStats {
    uint64_t records;
    uint64_t filemarks;
    uint64_t erase_gaps;
    uint64_t data_bytes;
    bool     has_eom;
} TapStats;

static IvoryStatus create_blank_disk_impl(const char *out_path, uint64_t size_mb,
                                          uint64_t *out_pages, uint64_t *out_bytes,
                                          char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!out_path || out_path[0] == '\0' || size_mb == 0U || size_mb > 16384U) {
        set_err(err, err_cap,
                "invalid blank disk args (size_mb=%" PRIu64 ", expected 1..16384)", size_mb);
        return IVORY_ERR_INVALID_ARG;
    }

    uint64_t raw_bytes = size_mb * UINT64_C(1024) * UINT64_C(1024);
    uint64_t total_pages = raw_bytes / (uint64_t)FEP_PAGE_BYTES;
    if (total_pages < FEP_LABEL_COPIES) {
        total_pages = FEP_LABEL_COPIES;
    }
    uint64_t aligned_bytes = total_pages * (uint64_t)FEP_PAGE_BYTES;

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    if (emu_fseek64(out, aligned_bytes - 1U, SEEK_SET) != 0 || fputc(0, out) == EOF) {
        set_err(err, err_cap, "failed to size '%s' to %" PRIu64 " bytes: %s",
                out_path, aligned_bytes, strerror(errno));
        fclose(out);
        return IVORY_ERR_IO;
    }

    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    if (out_pages) { *out_pages = total_pages; }
    if (out_bytes) { *out_bytes = aligned_bytes; }
    return IVORY_OK;
}

IvoryStatus fep_tools_create_blank(const char *path, uint64_t size_mb, char *err, size_t err_cap) {
    return create_blank_disk_impl(path, size_mb, NULL, NULL, err, err_cap);
}

int fep_create_blank_disk(const char *out_path, uint64_t size_mb) {
    char err[512];
    uint64_t total_pages = 0U;
    uint64_t aligned_bytes = 0U;
    if (create_blank_disk_impl(out_path, size_mb, &total_pages, &aligned_bytes,
                               err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    printf("Created blank XL1200 SCSI disk: %s (%" PRIu64 " pages x %u B = %" PRIu64 " bytes)\n",
           out_path, total_pages, FEP_PAGE_BYTES, aligned_bytes);
    return 0;
}

typedef struct FepfsCreateSummary {
    uint32_t ncylinders;
    uint32_t nheads;
    uint32_t nppt;
    uint32_t disk_pages;
    uint64_t aligned_bytes;
    uint32_t root_hdr;
    uint32_t diag_hdr;
    uint32_t free_pages;
    uint32_t alloc_end;
} FepfsCreateSummary;

static IvoryStatus create_initial_fepfs_impl(const char *out_path, uint64_t size_mb,
                                             FepfsCreateSummary *sum,
                                             char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!out_path || out_path[0] == '\0' || size_mb == 0U || size_mb > 16384U) {
        set_err(err, err_cap,
                "invalid --create-fepfs args (size_mb=%" PRIu64 ", expected 1..16384)", size_mb);
        return IVORY_ERR_INVALID_ARG;
    }

    uint64_t raw_bytes = size_mb * UINT64_C(1024) * UINT64_C(1024);
    uint64_t total_pages = raw_bytes / (uint64_t)FEP_PAGE_BYTES;
    /* Align to FEP_SECTORS_PER_TRK (16) for clean cyl * heads * ppt geometry */
    total_pages = (total_pages / (uint64_t)FEP_SECTORS_PER_TRK) * (uint64_t)FEP_SECTORS_PER_TRK;
    if (total_pages < 256U) {
        total_pages = 256U;
    }
    if (total_pages > UINT32_MAX) {
        set_err(err, err_cap, "disk page count %" PRIu64 " exceeds 32-bit FEPFS limit", total_pages);
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t disk_pages = (uint32_t)total_pages;
    uint32_t ncylinders = disk_pages / FEP_SECTORS_PER_TRK;
    uint32_t nheads = 1U;
    uint32_t nppt = FEP_SECTORS_PER_TRK;
    uint64_t aligned_bytes = (uint64_t)disk_pages * (uint64_t)FEP_PAGE_BYTES;

    /* Canonical allocation order from genera-original/sun/sun-ux-support/src/fepfs.c:1757-1768 */
    uint32_t labl_dpn  = 0U;                              /* 64 pages: 0..63 */
    uint32_t root_dpn  = FEP_LABEL_COPIES;                /* 1 page:   64 */
    uint32_t diag_dpn  = root_dpn + 1U;                   /* 64 pages: 65..128 */
    uint32_t free_pages = (disk_pages + FEP_BITS_PER_BLOCK - 1U) / FEP_BITS_PER_BLOCK;
    uint32_t free_dpn  = diag_dpn + FEP_DIAG_PAGES;       /* free_pages blocks */
    uint32_t seqn_dpn  = free_dpn + free_pages;           /* 1 page */
    uint32_t lbel_hdr  = seqn_dpn + 1U;
    uint32_t root_hdr  = seqn_dpn + 2U;
    uint32_t badb_hdr  = seqn_dpn + 3U;
    uint32_t diag_hdr  = seqn_dpn + 4U;
    uint32_t free_hdr  = seqn_dpn + 5U;
    uint32_t seqn_hdr  = seqn_dpn + 6U;
    uint32_t alloc_end = seqn_dpn + 7U;

    if (alloc_end >= disk_pages) {
        set_err(err, err_cap, "disk too small (%" PRIu32 " pages, need > %" PRIu32 ")",
                disk_pages, alloc_end);
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    /* Size sparse image first */
    if (emu_fseek64(out, aligned_bytes - 1U, SEEK_SET) != 0 || fputc(0, out) == EOF) {
        set_err(err, err_cap, "failed to size '%s' to %" PRIu64 " bytes: %s",
                out_path, aligned_bytes, strerror(errno));
        fclose(out);
        return IVORY_ERR_IO;
    }

    uint32_t now_ut = fep_universal_time();
    uint8_t block[FEP_PAGE_BYTES];

    /* 1. Write 6 bootstrap FEPF file headers */
    build_fepf_header(block, "DISK-LABEL", "FEP", "Disk Label",
                      1U, now_ut, true, labl_dpn, FEP_LABEL_COPIES, false);
    if (!write_block_at(out, lbel_hdr, block)) { goto write_err; }

    build_fepf_header(block, "ROOT-DIRECTORY", "DIR", "His highness",
                      0U, now_ut, true, root_dpn, 1U, true);
    if (!write_block_at(out, root_hdr, block)) { goto write_err; }

    build_fepf_header(block, "BAD-BLOCKS", "FEP", "Disk defects",
                      2U, now_ut, false, 0U, 0U, false);
    if (!write_block_at(out, badb_hdr, block)) { goto write_err; }

    build_fepf_header(block, "DIAGNOSTIC", "FEP", "Diagnostic area",
                      3U, now_ut, true, diag_dpn, FEP_DIAG_PAGES, false);
    if (!write_block_at(out, diag_hdr, block)) { goto write_err; }

    build_fepf_header(block, "FREE-PAGES", "FEP", "FEPFS free map",
                      4U, now_ut, true, free_dpn, free_pages, false);
    if (!write_block_at(out, free_hdr, block)) { goto write_err; }

    build_fepf_header(block, "SEQUENCE-NUMBER", "FEP", "FEPFS sequence number",
                      5U, now_ut, true, seqn_dpn, 1U, false);
    if (!write_block_at(out, seqn_hdr, block)) { goto write_err; }

    /* 2. Write FEPD root directory block (page 64) */
    memset(block, 0, sizeof(block));
    memcpy(block + 0U * 4U, "FEPD", 4U);
    write_le32(block + 1U * 4U, 1U);      /* header_version = 1 */
    write_le32(block + 2U * 4U, 1U);      /* npages = 1 */
    write_le32(block + 3U * 4U, now_ut);  /* timestamp */
    write_le32(block + 4U * 4U, 0U);      /* sequence_number */
    write_le32(block + 5U * 4U, 0U);      /* page_number */
    write_le32(block + 13U * 4U, 6U);     /* nentries = 6 */
    write_fepd_entry(block, 0U, "ROOT-DIRECTORY",  "DIR", 1U, root_hdr);
    write_fepd_entry(block, 1U, "DISK-LABEL",      "FEP", 1U, lbel_hdr);
    write_fepd_entry(block, 2U, "BAD-BLOCKS",      "FEP", 1U, badb_hdr);
    write_fepd_entry(block, 3U, "FREE-PAGES",      "FEP", 1U, free_hdr);
    write_fepd_entry(block, 4U, "SEQUENCE-NUMBER", "FEP", 1U, seqn_hdr);
    write_fepd_entry(block, 5U, "DIAGNOSTIC",      "FEP", 1U, diag_hdr);
    if (!write_block_at(out, root_dpn, block)) { goto write_err; }

    /* 3. Write FREE-PAGES bitmap blocks (bits 0..alloc_end-1 and bits >= disk_pages set to 1) */
    for (uint32_t b = 0U; b < free_pages; b++) {
        memset(block, 0, sizeof(block));
        uint32_t blk_bit_base = b * FEP_BITS_PER_BLOCK;
        for (uint32_t w = 0U; w < FEP_PAGE_WORDS; w++) {
            uint32_t word_bit_base = blk_bit_base + w * 32U;
            uint32_t mask = 0U;
            for (uint32_t bit = 0U; bit < 32U; bit++) {
                uint32_t dpn = word_bit_base + bit;
                if (dpn < alloc_end || dpn >= disk_pages) {
                    mask |= (UINT32_C(1) << bit);
                }
            }
            write_le32(block + (size_t)w * 4U, mask);
        }
        if (!write_block_at(out, free_dpn + b, block)) { goto write_err; }
    }

    /* 4. Write SEQUENCE-NUMBER block (all 320 LE uint32 words = 8) */
    for (uint32_t w = 0U; w < FEP_PAGE_WORDS; w++) {
        write_le32(block + (size_t)w * 4U, 8U);
    }
    if (!write_block_at(out, seqn_dpn, block)) { goto write_err; }

    /* 5. Write 64 redundant copies of LABL at blocks 0..63 (header_version = 2) */
    memset(block, 0, sizeof(block));
    memcpy(block + 0U * 4U, "LABL", 4U);
    write_le32(block + 1U * 4U, 2U);           /* header_version = 2 */
    write_le32(block + 2U * 4U, 1U);           /* npages = 1 */
    write_le32(block + 3U * 4U, now_ut);       /* timestamp */
    write_le32(block + 4U * 4U, 0U);           /* sequence_number */
    write_le32(block + 5U * 4U, ncylinders);   /* ncylinders */
    write_le32(block + 6U * 4U, nheads);       /* nheads */
    write_le32(block + 7U * 4U, nppt);         /* npages_per_track */
    write_le32(block + 8U * 4U, now_ut);       /* creation_date */
    write_fep_str(block + 9U * 4U, 28U, "Benson");
    write_fep_str(block + 16U * 4U, 32U, "XL1200");
    write_fep_str(block + 24U * 4U, 96U, "Don't tread on me");
    write_le32(block + 48U * 4U, root_hdr);    /* root_directory_dpn */
    write_le32(block + 52U * 4U, diag_hdr);    /* diagnostic_dpn */
    write_le32(block + 53U * 4U, 0U);          /* fep_dpn = 0 (no kernel installed yet) */
    for (uint32_t i = 0U; i < FEP_LABEL_COPIES; i++) {
        if (!write_block_at(out, i, block)) { goto write_err; }
    }

    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    if (sum) {
        sum->ncylinders = ncylinders;
        sum->nheads = nheads;
        sum->nppt = nppt;
        sum->disk_pages = disk_pages;
        sum->aligned_bytes = aligned_bytes;
        sum->root_hdr = root_hdr;
        sum->diag_hdr = diag_hdr;
        sum->free_pages = free_pages;
        sum->alloc_end = alloc_end;
    }
    return IVORY_OK;

write_err:
    set_err(err, err_cap, "failed writing FEPFS metadata to '%s': %s", out_path, strerror(errno));
    fclose(out);
    return IVORY_ERR_IO;
}

IvoryStatus fep_tools_create_fepfs(const char *path, uint64_t size_mb, char *err, size_t err_cap) {
    return create_initial_fepfs_impl(path, size_mb, NULL, err, err_cap);
}

int fep_create_initial_fepfs(const char *out_path, uint64_t size_mb) {
    char err[512];
    FepfsCreateSummary sum;
    if (create_initial_fepfs_impl(out_path, size_mb, &sum, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    printf("Created empty XL1200 Initial FEPFS disk: %s\n", out_path);
    printf("  geometry = %u cyl x %u heads x %u ppt = %u pages (%" PRIu64 " bytes)\n",
           sum.ncylinders, sum.nheads, sum.nppt, sum.disk_pages, sum.aligned_bytes);
    printf("  root_dir_hdr=%u diag_hdr=%u free_pages=%u alloc_end=%u\n",
           sum.root_hdr, sum.diag_hdr, sum.free_pages, sum.alloc_end);
    return 0;
}

typedef struct MacIvoryConvertSummary {
    uint64_t prefix_bytes;
    uint32_t first_valid_page;
    uint32_t ncylinders;
    uint32_t nheads;
    uint32_t nppt;
    uint64_t total_pages;
    uint64_t expected_out;
} MacIvoryConvertSummary;

static IvoryStatus convert_macivory_impl(const char *in_path, const char *out_path,
                                         MacIvoryConvertSummary *sum,
                                         char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!in_path || !out_path || in_path[0] == '\0' || out_path[0] == '\0') {
        set_err(err, err_cap, "empty input or output path");
        return IVORY_ERR_INVALID_ARG;
    }
    if (strcmp(in_path, out_path) == 0) {
        set_err(err, err_cap, "input and output paths must differ (non-destructive conversion)");
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *in = fopen(in_path, "rb");
    if (!in) {
        set_err(err, err_cap, "cannot open input '%s': %s", in_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    if (emu_fseek64(in, 0U, SEEK_END) != 0) {
        set_err(err, err_cap, "cannot seek input '%s': %s", in_path, strerror(errno));
        fclose(in);
        return IVORY_ERR_IO;
    }
    int64_t in_off = emu_ftell64(in);
    if (in_off < 0) {
        set_err(err, err_cap, "cannot determine size of '%s'", in_path);
        fclose(in);
        return IVORY_ERR_IO;
    }
    uint64_t in_size = (uint64_t)in_off;

    /* Locate first valid big-endian LABL page: prefer 0x4500 (0x400 + 13*1280) */
    uint64_t prefix_bytes = 0U;
    uint32_t first_valid_page = 0U;
    uint8_t labl_page[FEP_PAGE_BYTES];
    bool found_labl = false;

    const struct {
        uint64_t prefix;
        uint32_t page;
    } probes[] = {
        { MACIVORY_PREFIX, MACIVORY_FIRST_LABL },
        { MACIVORY_PREFIX, 0U },
        { 0U,              0U },
        { 0U,              MACIVORY_FIRST_LABL }
    };

    for (size_t p = 0U; p < sizeof(probes) / sizeof(probes[0]); p++) {
        uint64_t off = probes[p].prefix + (uint64_t)probes[p].page * (uint64_t)FEP_PAGE_BYTES;
        if (off + FEP_PAGE_BYTES > in_size) {
            continue;
        }
        if (emu_fseek64(in, off, SEEK_SET) != 0) {
            continue;
        }
        if (fread(labl_page, 1U, FEP_PAGE_BYTES, in) != FEP_PAGE_BYTES) {
            continue;
        }
        /* Big-endian host FEPFS stores "LABL" as bytes 'L','B','A','L' */
        if (labl_page[0] == 'L' && labl_page[1] == 'B' &&
            labl_page[2] == 'A' && labl_page[3] == 'L') {
            prefix_bytes = probes[p].prefix;
            first_valid_page = probes[p].page;
            found_labl = true;
            break;
        }
    }

    if (!found_labl) {
        set_err(err, err_cap, "no big-endian MacIvory 'LBAL' disk label found in '%s'", in_path);
        fclose(in);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t ncylinders = read_be32(&labl_page[5U * 4U]);
    uint32_t nheads = read_be32(&labl_page[6U * 4U]);
    uint32_t npages_per_track = read_be32(&labl_page[7U * 4U]);
    uint64_t total_pages = (uint64_t)ncylinders * (uint64_t)nheads * (uint64_t)npages_per_track;

    if (total_pages < FEP_LABEL_COPIES) {
        set_err(err, err_cap,
                "invalid LABL geometry cyl=%u heads=%u ppt=%u (total_pages=%" PRIu64 ")",
                ncylinders, nheads, npages_per_track, total_pages);
        fclose(in);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint64_t required_in = prefix_bytes + total_pages * (uint64_t)FEP_PAGE_BYTES;
    if (required_in > in_size) {
        set_err(err, err_cap,
                "input '%s' truncated (size=%" PRIu64 ", need %" PRIu64 " for %" PRIu64 " pages)",
                in_path, in_size, required_in, total_pages);
        fclose(in);
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Convert LABL template to XL1200 native Ivory little-endian 32-bit word order */
    bswap32_buffer(labl_page, FEP_PAGE_BYTES);
    if (memcmp(labl_page, "LABL", 4U) != 0) {
        set_err(err, err_cap, "internal bswap32 verification failed on LABL magic");
        fclose(in);
        return IVORY_ERR_BAD_FORMAT;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create output '%s': %s", out_path, strerror(errno));
        fclose(in);
        return IVORY_ERR_IO;
    }

    /* Step 1: Write swapped LABL template to output pages 0 .. first_valid_page - 1 */
    for (uint32_t pg = 0U; pg < first_valid_page; pg++) {
        if (fwrite(labl_page, 1U, FEP_PAGE_BYTES, out) != FEP_PAGE_BYTES) {
            set_err(err, err_cap, "write failed at LABL page %u: %s", pg, strerror(errno));
            fclose(out);
            fclose(in);
            return IVORY_ERR_IO;
        }
    }

    /* Step 2: Stream-convert input pages first_valid_page .. total_pages - 1 with bswap32 */
    size_t chunk_bytes = (size_t)CHUNK_PAGES * (size_t)FEP_PAGE_BYTES;
    uint8_t *buf = (uint8_t *)malloc(chunk_bytes);
    if (!buf) {
        set_err(err, err_cap, "out of memory allocating %zu-byte stream buffer", chunk_bytes);
        fclose(out);
        fclose(in);
        return IVORY_ERR_OOM;
    }

    uint64_t src_off = prefix_bytes + (uint64_t)first_valid_page * (uint64_t)FEP_PAGE_BYTES;
    if (emu_fseek64(in, src_off, SEEK_SET) != 0) {
        set_err(err, err_cap, "emu_fseek64 to %" PRIu64 " failed: %s", src_off, strerror(errno));
        free(buf);
        fclose(out);
        fclose(in);
        return IVORY_ERR_IO;
    }

    uint64_t remaining_pages = total_pages - (uint64_t)first_valid_page;
    while (remaining_pages > 0U) {
        uint64_t batch_pages = (remaining_pages > (uint64_t)CHUNK_PAGES)
                                   ? (uint64_t)CHUNK_PAGES
                                   : remaining_pages;
        size_t batch_bytes = (size_t)(batch_pages * (uint64_t)FEP_PAGE_BYTES);
        if (fread(buf, 1U, batch_bytes, in) != batch_bytes) {
            set_err(err, err_cap, "read failed with %" PRIu64 " pages remaining", remaining_pages);
            free(buf);
            fclose(out);
            fclose(in);
            return IVORY_ERR_IO;
        }
        bswap32_buffer(buf, batch_bytes);
        if (fwrite(buf, 1U, batch_bytes, out) != batch_bytes) {
            set_err(err, err_cap, "write failed with %" PRIu64 " pages remaining: %s",
                    remaining_pages, strerror(errno));
            free(buf);
            fclose(out);
            fclose(in);
            return IVORY_ERR_IO;
        }
        remaining_pages -= batch_pages;
    }

    free(buf);
    fclose(in);

    if (fflush(out) != 0) {
        set_err(err, err_cap, "fflush failed for '%s': %s", out_path, strerror(errno));
        fclose(out);
        return IVORY_ERR_IO;
    }
    int64_t out_off = emu_ftell64(out);
    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    uint64_t expected_out = total_pages * (uint64_t)FEP_PAGE_BYTES;
    if (out_off < 0 || (uint64_t)out_off != expected_out) {
        set_err(err, err_cap, "output size mismatch (got %" PRId64 ", expected %" PRIu64 ")",
                out_off, expected_out);
        return IVORY_ERR_IO;
    }

    if (sum) {
        sum->prefix_bytes = prefix_bytes;
        sum->first_valid_page = first_valid_page;
        sum->ncylinders = ncylinders;
        sum->nheads = nheads;
        sum->nppt = npages_per_track;
        sum->total_pages = total_pages;
        sum->expected_out = expected_out;
    }
    return IVORY_OK;
}

IvoryStatus fep_tools_convert_macivory(const char *src_path, const char *dst_path,
                                       char *err, size_t err_cap) {
    return convert_macivory_impl(src_path, dst_path, NULL, err, err_cap);
}

int fep_convert_macivory_to_xl1200(const char *in_path, const char *out_path) {
    char err[512];
    MacIvoryConvertSummary sum;
    if (convert_macivory_impl(in_path, out_path, &sum, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    printf("Converted MacIvory FEPFS -> XL1200 native SCSI image:\n");
    printf("  input        = %s (prefix=0x%" PRIX64 ", restored_labl_pages=0..%u)\n",
           in_path, sum.prefix_bytes,
           (sum.first_valid_page > 0U) ? (sum.first_valid_page - 1U) : 0U);
    printf("  output       = %s\n", out_path);
    printf("  geometry     = %u cyl x %u heads x %u ppt = %" PRIu64 " pages (%" PRIu64 " bytes)\n",
           sum.ncylinders, sum.nheads, sum.nppt, sum.total_pages, sum.expected_out);
    return 0;
}

IvoryStatus fep_tools_create_tape(const char *path, char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!path || path[0] == '\0') {
        set_err(err, err_cap, "empty tape output path");
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *out = fopen(path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create tape '%s': %s", path, strerror(errno));
        return IVORY_ERR_IO;
    }

    uint8_t eom[4];
    write_le32(eom, SIMH_TAP_MARK_EOM);
    if (fwrite(eom, 1U, sizeof(eom), out) != sizeof(eom)) {
        set_err(err, err_cap, "failed writing EOM marker to '%s': %s", path, strerror(errno));
        fclose(out);
        return IVORY_ERR_IO;
    }

    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", path, strerror(errno));
        return IVORY_ERR_IO;
    }
    return IVORY_OK;
}

int fep_create_blank_tape(const char *out_path) {
    char err[512];
    if (fep_tools_create_tape(out_path, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    printf("Created blank SIMH .tap tape: %s (4 bytes, EOM=0xFFFFFFFF)\n", out_path);
    return 0;
}

static bool has_tap_extension(const char *path) {
    if (!path) {
        return false;
    }
    size_t len = strlen(path);
    if (len < 4U) {
        return false;
    }
    const char *ext = path + (len - 4U);
    return ext[0] == '.' &&
           tolower((unsigned char)ext[1]) == 't' &&
           tolower((unsigned char)ext[2]) == 'a' &&
           tolower((unsigned char)ext[3]) == 'p';
}

static IvoryStatus inspect_simh_tap_impl(FILE *fp, const char *path, uint64_t file_size,
                                         TapStats *stats, char *err, size_t err_cap) {
    if (emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        set_err(err, err_cap, "cannot rewind '%s': %s", path, strerror(errno));
        return IVORY_ERR_IO;
    }

    TapStats s;
    memset(&s, 0, sizeof(s));
    uint64_t pos = 0U;

    while (pos < file_size) {
        uint8_t hdr4[4];
        if (pos + 4U > file_size || fread(hdr4, 1U, 4U, fp) != 4U) {
            set_err(err, err_cap, "truncated SIMH .tap header at offset %" PRIu64 " in '%s'",
                    pos, path);
            return IVORY_ERR_BAD_FORMAT;
        }
        uint32_t hdr = read_le32(hdr4);

        if (hdr == SIMH_TAP_MARK_EOM) {
            s.has_eom = true;
            pos += 4U;
            break;
        }
        if (hdr == SIMH_TAP_MARK_ERASE_GAP) {
            s.erase_gaps++;
            pos += 4U;
            continue;
        }
        if (hdr == SIMH_TAP_MARK_EOF) {
            s.filemarks++;
            pos += 4U;
            continue;
        }

        uint32_t rec_len = hdr & SIMH_TAP_LEN_MASK;
        if (rec_len == 0U) {
            set_err(err, err_cap,
                    "invalid SIMH .tap record header 0x%08X at offset %" PRIu64 " in '%s'",
                    hdr, pos, path);
            return IVORY_ERR_BAD_FORMAT;
        }

        uint64_t padded = (uint64_t)((rec_len + 1U) & ~1U);
        if (pos + 8U + padded > file_size) {
            set_err(err, err_cap,
                    "truncated SIMH .tap record (len=%u) at offset %" PRIu64 " in '%s'",
                    rec_len, pos, path);
            return IVORY_ERR_BAD_FORMAT;
        }

        if (emu_fseek64(fp, padded, SEEK_CUR) != 0) {
            set_err(err, err_cap, "emu_fseek64 failed inside SIMH .tap '%s': %s",
                    path, strerror(errno));
            return IVORY_ERR_IO;
        }

        uint8_t trl4[4];
        if (fread(trl4, 1U, 4U, fp) != 4U) {
            set_err(err, err_cap, "failed reading SIMH .tap trailer at offset %" PRIu64 " in '%s'",
                    pos + 4U + padded, path);
            return IVORY_ERR_BAD_FORMAT;
        }
        uint32_t trl = read_le32(trl4);
        if (trl != hdr) {
            set_err(err, err_cap,
                    "SIMH .tap header/trailer mismatch (0x%08X != 0x%08X) at offset %" PRIu64 " in '%s'",
                    hdr, trl, pos, path);
            return IVORY_ERR_BAD_FORMAT;
        }

        s.records++;
        s.data_bytes += (uint64_t)rec_len;
        pos += 8U + padded;
    }

    if (stats) {
        *stats = s;
    }
    return IVORY_OK;
}

static bool read_fep_block(FILE *fp, uint64_t prefix_bytes, uint64_t file_size,
                           uint32_t dpn, bool is_be, uint8_t out[FEP_PAGE_BYTES]) {
    uint64_t off = prefix_bytes + (uint64_t)dpn * (uint64_t)FEP_PAGE_BYTES;
    if (off + FEP_PAGE_BYTES > file_size) {
        return false;
    }
    if (emu_fseek64(fp, off, SEEK_SET) != 0 ||
        fread(out, 1U, FEP_PAGE_BYTES, fp) != FEP_PAGE_BYTES) {
        return false;
    }
    if (is_be) {
        bswap32_buffer(out, FEP_PAGE_BYTES);
    }
    return true;
}

static void parse_fepd_block(FILE *fp, uint64_t prefix_bytes, uint64_t file_size,
                             uint64_t total_pages, bool is_be,
                             const uint8_t fepd_blk[FEP_PAGE_BYTES], FepImageInfo *out) {
    uint32_t nent = read_le32(fepd_blk + 13U * 4U);
    uint32_t max_in_page = (FEP_PAGE_BYTES - 56U) / 44U;
    if (nent > max_in_page) {
        nent = max_in_page;
    }
    uint8_t fhdr_blk[FEP_PAGE_BYTES];
    for (uint32_t e = 0U; e < nent && out->num_entries < 64U; e++) {
        const uint8_t *raw = fepd_blk + 56U + (size_t)e * 44U;
        FepDirEntryInfo *dst = &out->entries[out->num_entries];
        memset(dst, 0, sizeof(*dst));
        copy_fep_str(dst->name, sizeof(dst->name), raw + 0U, 32U);
        copy_fep_str(dst->type, sizeof(dst->type), raw + 32U, 4U);
        dst->version = read_le32(raw + 36U);
        uint32_t hdr_dpn = read_le32(raw + 40U);

        if (hdr_dpn > 0U && (uint64_t)hdr_dpn < total_pages &&
            read_fep_block(fp, prefix_bytes, file_size, hdr_dpn, is_be, fhdr_blk) &&
            memcmp(fhdr_blk, "FEPF", 4U) == 0) {
            dst->byte_length = read_le32(fhdr_blk + 48U * 4U);
            uint32_t fnent = read_le32(fhdr_blk + 50U * 4U);
            uint32_t max_fepp = (FEP_PAGE_WORDS - 51U) / 2U;
            if (fnent > max_fepp) {
                fnent = max_fepp;
            }
            if (fnent > 0U) {
                dst->first_dpn = read_le32(fhdr_blk + 52U * 4U) & UINT32_C(0x0FFFFFFF);
                for (uint32_t j = 0U; j < fnent; j++) {
                    uint32_t ext_npages = read_le32(fhdr_blk + (51U + j * 2U) * 4U) &
                                          UINT32_C(0x00FFFFFF);
                    dst->page_count += ext_npages;
                }
            }
        }
        out->num_entries++;
    }
}

static void populate_fepfs_entries(FILE *fp, uint64_t prefix_bytes, uint64_t file_size,
                                   bool is_be, FepImageInfo *out) {
    if (out->root_dir_dpn == 0U || (uint64_t)out->root_dir_dpn >= out->total_pages) {
        return;
    }
    uint8_t dir_blk[FEP_PAGE_BYTES];
    if (!read_fep_block(fp, prefix_bytes, file_size, out->root_dir_dpn, is_be, dir_blk)) {
        return;
    }
    if (memcmp(dir_blk, "FEPD", 4U) == 0) {
        parse_fepd_block(fp, prefix_bytes, file_size, out->total_pages, is_be, dir_blk, out);
        return;
    }
    if (memcmp(dir_blk, "FEPF", 4U) != 0) {
        return;
    }

    uint32_t dir_exts = read_le32(dir_blk + 50U * 4U);
    uint32_t max_fepp = (FEP_PAGE_WORDS - 51U) / 2U;
    if (dir_exts > max_fepp) {
        dir_exts = max_fepp;
    }
    uint8_t fepd_blk[FEP_PAGE_BYTES];
    for (uint32_t k = 0U; k < dir_exts && out->num_entries < 64U; k++) {
        uint32_t word0 = read_le32(dir_blk + (51U + k * 2U) * 4U);
        bool indirect = ((word0 >> 24) & 1U) != 0U;
        uint32_t ext_npages = word0 & UINT32_C(0x00FFFFFF);
        uint32_t ext_dpn = read_le32(dir_blk + (52U + k * 2U) * 4U) & UINT32_C(0x0FFFFFFF);
        if (indirect || ext_npages == 0U) {
            continue;
        }
        for (uint32_t p = 0U; p < ext_npages && out->num_entries < 64U; p++) {
            uint64_t pg_dpn = (uint64_t)ext_dpn + (uint64_t)p;
            if (pg_dpn >= out->total_pages) {
                break;
            }
            if (read_fep_block(fp, prefix_bytes, file_size, (uint32_t)pg_dpn, is_be, fepd_blk) &&
                memcmp(fepd_blk, "FEPD", 4U) == 0) {
                parse_fepd_block(fp, prefix_bytes, file_size, out->total_pages, is_be, fepd_blk, out);
            }
        }
    }
}

typedef struct ProbeExtra {
    uint64_t labl_off;
    uint32_t first_label_page;
    uint32_t diag_dpn;
    TapStats tap;
} ProbeExtra;

static IvoryStatus probe_image_impl(const char *path, FepImageInfo *out, ProbeExtra *extra,
                                    char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!path || path[0] == '\0' || !out) {
        set_err(err, err_cap, "invalid probe arguments");
        return IVORY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (extra) {
        memset(extra, 0, sizeof(*extra));
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        set_err(err, err_cap, "cannot open '%s': %s", path, strerror(errno));
        return IVORY_ERR_IO;
    }

    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        set_err(err, err_cap, "cannot seek '%s': %s", path, strerror(errno));
        fclose(fp);
        return IVORY_ERR_IO;
    }
    int64_t sz_off = emu_ftell64(fp);
    if (sz_off < 0) {
        set_err(err, err_cap, "cannot determine size of '%s'", path);
        fclose(fp);
        return IVORY_ERR_IO;
    }
    uint64_t file_size = (uint64_t)sz_off;
    if (file_size == 0U) {
        set_err(err, err_cap, "'%s' is empty (0 bytes)", path);
        fclose(fp);
        return IVORY_ERR_BAD_FORMAT;
    }
    out->file_bytes = file_size;

    /* 1. Probe for XL1200 FEPFS ('LABL' LE) or MacIvory FEPFS ('LBAL' BE) */
    const struct {
        uint64_t prefix;
        uint32_t page;
    } probes[] = {
        { 0U,              0U },
        { MACIVORY_PREFIX, MACIVORY_FIRST_LABL },
        { MACIVORY_PREFIX, 0U },
        { 0U,              MACIVORY_FIRST_LABL }
    };

    uint8_t labl_page[FEP_PAGE_BYTES];
    for (size_t p = 0U; p < sizeof(probes) / sizeof(probes[0]); p++) {
        uint64_t off = probes[p].prefix + (uint64_t)probes[p].page * (uint64_t)FEP_PAGE_BYTES;
        if (off + FEP_PAGE_BYTES > file_size) {
            continue;
        }
        if (emu_fseek64(fp, off, SEEK_SET) != 0) {
            continue;
        }
        if (fread(labl_page, 1U, FEP_PAGE_BYTES, fp) != FEP_PAGE_BYTES) {
            continue;
        }

        bool is_le = (memcmp(labl_page, "LABL", 4U) == 0);
        bool is_be = (memcmp(labl_page, "LBAL", 4U) == 0);
        if (!is_le && !is_be) {
            continue;
        }

        uint32_t (*r32)(const uint8_t *) = is_be ? read_be32 : read_le32;
        uint32_t ncylinders = r32(&labl_page[5U * 4U]);
        uint32_t nheads = r32(&labl_page[6U * 4U]);
        uint32_t nppt = r32(&labl_page[7U * 4U]);
        uint64_t total_pages = (uint64_t)ncylinders * (uint64_t)nheads * (uint64_t)nppt;
        if (ncylinders == 0U || nheads == 0U || nppt == 0U || total_pages < FEP_LABEL_COPIES) {
            continue;
        }

        out->format = is_be ? FEP_IMG_MACIVORY_FEPFS : FEP_IMG_XL1200_FEPFS;
        out->total_pages = total_pages;
        out->cylinders = ncylinders;
        out->heads = nheads;
        out->pages_per_track = nppt;
        out->root_dir_dpn = r32(&labl_page[48U * 4U]);
        out->fep_dpn = r32(&labl_page[53U * 4U]);
        if (extra) {
            extra->labl_off = off;
            extra->first_label_page = probes[p].page;
            extra->diag_dpn = r32(&labl_page[52U * 4U]);
        }

        populate_fepfs_entries(fp, probes[p].prefix, file_size, is_be, out);
        fclose(fp);
        return IVORY_OK;
    }

    /* 2. Check SIMH .tap by extension or EOM / valid record structure */
    bool looks_like_tap = has_tap_extension(path);
    if (!looks_like_tap && file_size >= 4U) {
        uint8_t hdr4[4];
        if (emu_fseek64(fp, 0U, SEEK_SET) == 0 && fread(hdr4, 1U, 4U, fp) == 4U) {
            uint32_t first = read_le32(hdr4);
            if (first == SIMH_TAP_MARK_EOM || first == SIMH_TAP_MARK_ERASE_GAP) {
                looks_like_tap = true;
            } else if (first != 0U && (first & ~SIMH_TAP_LEN_MASK) == 0U) {
                uint64_t padded = (uint64_t)((first + 1U) & ~1U);
                if (8U + padded <= file_size) {
                    uint8_t trl4[4];
                    if (emu_fseek64(fp, 4U + padded, SEEK_SET) == 0 &&
                        fread(trl4, 1U, 4U, fp) == 4U &&
                        read_le32(trl4) == first) {
                        looks_like_tap = true;
                    }
                }
            }
        }
    }

    if (looks_like_tap) {
        TapStats ts;
        IvoryStatus st = inspect_simh_tap_impl(fp, path, file_size, &ts, err, err_cap);
        fclose(fp);
        if (st == IVORY_OK) {
            out->format = FEP_IMG_SIMH_TAP;
            if (extra) {
                extra->tap = ts;
            }
        }
        return st;
    }

    /* 3. Unformatted / blank 1280B-sector disk image */
    if (file_size >= FEP_PAGE_BYTES && (file_size % FEP_PAGE_BYTES) == 0U) {
        out->format = FEP_IMG_BLANK_1280B;
        out->total_pages = file_size / (uint64_t)FEP_PAGE_BYTES;
        fclose(fp);
        return IVORY_OK;
    }

    set_err(err, err_cap,
            "unrecognized image format (not FEPFS LABL/LBAL, SIMH .tap, or 1280B disk): %s", path);
    fclose(fp);
    return IVORY_ERR_BAD_FORMAT;
}

IvoryStatus fep_tools_probe(const char *path, FepImageInfo *out, char *err, size_t err_cap) {
    return probe_image_impl(path, out, NULL, err, err_cap);
}

int fep_inspect_image(const char *path) {
    char err[512];
    FepImageInfo info;
    ProbeExtra extra;
    if (probe_image_impl(path, &info, &extra, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }

    if (info.format == FEP_IMG_XL1200_FEPFS || info.format == FEP_IMG_MACIVORY_FEPFS) {
        bool is_be = (info.format == FEP_IMG_MACIVORY_FEPFS);
        uint64_t disk_bytes = info.total_pages * (uint64_t)FEP_PAGE_BYTES;
        double mib = (double)disk_bytes / (1024.0 * 1024.0);
        printf("Image: %s\n", path);
        printf("  format     : %s (%s)\n",
               is_be ? "MacIvory FEPFS" : "XL1200 FEPFS",
               is_be ? "LBAL big-endian" : "LABL little-endian");
        printf("  magic      : %s (offset=0x%" PRIX64 ", first_label_page=%u)\n",
               is_be ? "LBAL" : "LABL", extra.labl_off, extra.first_label_page);
        printf("  geometry   : %u cyl x %u heads x %u ppt\n",
               info.cylinders, info.heads, info.pages_per_track);
        printf("  total_pages: %" PRIu64 " (%" PRIu64 " bytes, %.2f MiB; file %" PRIu64 " bytes)\n",
               info.total_pages, disk_bytes, mib, info.file_bytes);
        printf("  root_dir   : dpn %u\n", info.root_dir_dpn);
        printf("  diagnostic : dpn %u\n", extra.diag_dpn);
        printf("  fep_dpn    : %u (0x%08X) [%s]\n",
               info.fep_dpn, info.fep_dpn,
               (info.fep_dpn != 0U) ? "kernel installed" : "no kernel");
        return 0;
    }

    if (info.format == FEP_IMG_SIMH_TAP) {
        printf("Image: %s\n", path);
        printf("  format     : SIMH .tap sequential tape\n");
        printf("  file_size  : %" PRIu64 " bytes\n", info.file_bytes);
        printf("  records    : %" PRIu64 "\n", extra.tap.records);
        printf("  filemarks  : %" PRIu64 "\n", extra.tap.filemarks);
        if (extra.tap.erase_gaps > 0U) {
            printf("  erase_gaps : %" PRIu64 "\n", extra.tap.erase_gaps);
        }
        printf("  data_bytes : %" PRIu64 "\n", extra.tap.data_bytes);
        printf("  eom        : %s\n",
               extra.tap.has_eom ? "present (0xFFFFFFFF)" : "missing (EOF reached)");
        return 0;
    }

    if (info.format == FEP_IMG_BLANK_1280B) {
        double mib = (double)info.file_bytes / (1024.0 * 1024.0);
        printf("Image: %s\n", path);
        printf("  format     : Blank / unformatted 1280B-sector disk\n");
        printf("  total_pages: %" PRIu64 " (%" PRIu64 " bytes, %.2f MiB)\n",
               info.total_pages, info.file_bytes, mib);
        return 0;
    }

    fprintf(stderr, "error: unknown image format: %s\n", path);
    return 1;
}

#ifndef FEP_CONVERT_NO_MAIN
static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s <input_macivory_fep0.raw> <output_xl1200_fep0.raw>\n"
            "  %s --create-blank <output_blank.raw> --size-mb <N>\n"
            "  %s --create-fepfs <output_fepfs.raw> --size-mb <N>\n"
            "  %s --create-tape <output.tap>\n"
            "  %s --info <image_path>\n",
            prog, prog, prog, prog, prog);
}

static bool parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 0);
    if (errno != 0 || !end || *end != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

int main(int argc, char **argv) {
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        print_usage(argv[0]);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "--create-tape") == 0) {
        return fep_create_blank_tape(argv[2]);
    }
    if (argc == 3 && strcmp(argv[1], "--info") == 0) {
        return fep_inspect_image(argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "--create-blank") == 0 && strcmp(argv[3], "--size-mb") == 0) {
        uint64_t size_mb = 0U;
        if (!parse_u64_strict(argv[4], &size_mb)) {
            fprintf(stderr, "error: invalid --size-mb value '%s'\n", argv[4]);
            return 1;
        }
        return fep_create_blank_disk(argv[2], size_mb);
    }
    if (argc == 5 && strcmp(argv[1], "--create-fepfs") == 0 && strcmp(argv[3], "--size-mb") == 0) {
        uint64_t size_mb = 0U;
        if (!parse_u64_strict(argv[4], &size_mb)) {
            fprintf(stderr, "error: invalid --size-mb value '%s'\n", argv[4]);
            return 1;
        }
        return fep_create_initial_fepfs(argv[2], size_mb);
    }
    if (argc == 3 && argv[1][0] != '-') {
        return fep_convert_macivory_to_xl1200(argv[1], argv[2]);
    }
    print_usage(argv[0]);
    return 1;
}
#endif
