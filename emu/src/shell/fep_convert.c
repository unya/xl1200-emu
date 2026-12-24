/*
 * SPDX-License-Identifier: MIT
 *
 * fep_convert.c — Standalone MacIvory FEPFS -> XL1200 Little-Endian SCSI Disk Converter,
 *                 Blank/FEPFS/SIMH-Tape Image Creator, and Image Inspector
 *
 * From-scratch C11 tool documented from:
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
#include "ivory_drive_presets.h"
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
#include <sys/stat.h>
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
#define MISTER_VHD_STRIDE       1536U /* MiSTer FPGA .vhd: 1280B FEP page + 256B trailing pad (3x512B) */
#define MISTER_VHD_PAD_BYTE     0x44U /* 'D' filler byte observed in MiSTer XL1200 .vhd images */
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

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static int ascii_strcasecmp_local(const char *a, const char *b) {
    while (*a && *b) {
        int ca = toupper((unsigned char)*a);
        int cb = toupper((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return toupper((unsigned char)*a) - toupper((unsigned char)*b);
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

static uint64_t fep_universal_time64(void) {
    time_t now = time(NULL);
    return (now > 0) ? ((uint64_t)now + FEP_UNIVERSAL_EPOCH) : FEP_UNIVERSAL_EPOCH;
}

static uint32_t fep_universal_time(void) {
    return (uint32_t)(fep_universal_time64() & UINT64_C(0xFFFFFFFF));
}

static uint64_t fep_file_universal_mtime(const char *path, uint64_t fallback_ut) {
#if defined(_WIN32)
    struct _stat64 st;
    if (path && _stat64(path, &st) == 0 && st.st_mtime > 0) {
        return (uint64_t)st.st_mtime + FEP_UNIVERSAL_EPOCH;
    }
#else
    struct stat st;
    if (path && stat(path, &st) == 0 && st.st_mtime > 0) {
        return (uint64_t)st.st_mtime + FEP_UNIVERSAL_EPOCH;
    }
#endif
    return fallback_ut;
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

static IvoryStatus create_blank_pages_impl(const char *out_path, uint64_t total_pages,
                                           uint64_t *out_pages, uint64_t *out_bytes,
                                           char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!out_path || out_path[0] == '\0' || total_pages < FEP_LABEL_COPIES) {
        set_err(err, err_cap,
                "invalid blank disk args (total_pages=%" PRIu64 ", expected >= %u)",
                total_pages, (unsigned)FEP_LABEL_COPIES);
        return IVORY_ERR_INVALID_ARG;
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
    return create_blank_pages_impl(out_path, total_pages, out_pages, out_bytes, err, err_cap);
}

IvoryStatus fep_tools_create_blank_pages(const char *path, uint64_t total_pages,
                                         char *err, size_t err_cap) {
    return create_blank_pages_impl(path, total_pages, NULL, NULL, err, err_cap);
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

static IvoryStatus create_initial_fepfs_geom_impl(const char *out_path,
                                                  uint32_t ncylinders, uint32_t nheads, uint32_t nppt,
                                                  const char *drive_type_or_null,
                                                  FepfsCreateSummary *sum,
                                                  char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!out_path || out_path[0] == '\0' ||
        ncylinders == 0U || nheads == 0U || nppt == 0U) {
        set_err(err, err_cap, "invalid FEPFS geometry (%ux%ux%u)", ncylinders, nheads, nppt);
        return IVORY_ERR_INVALID_ARG;
    }
    uint64_t total_pages = (uint64_t)ncylinders * (uint64_t)nheads * (uint64_t)nppt;
    if (total_pages < 256U || total_pages > UINT32_MAX) {
        set_err(err, err_cap, "disk page count %" PRIu64 " out of FEPFS range", total_pages);
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t disk_pages = (uint32_t)total_pages;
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
    write_fep_str(block + 16U * 4U, 32U,
                  (drive_type_or_null && drive_type_or_null[0] != '\0') ? drive_type_or_null : "XL1200");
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
    return create_initial_fepfs_geom_impl(out_path,
                                          (uint32_t)(total_pages / FEP_SECTORS_PER_TRK),
                                          1U, FEP_SECTORS_PER_TRK, NULL, sum, err, err_cap);
}

IvoryStatus fep_tools_create_fepfs(const char *path, uint64_t size_mb, char *err, size_t err_cap) {
    return create_initial_fepfs_impl(path, size_mb, NULL, err, err_cap);
}

IvoryStatus fep_tools_create_fepfs_geom(const char *path,
                                        uint32_t ncylinders, uint32_t nheads, uint32_t nppt,
                                        const char *drive_type_or_null,
                                        char *err, size_t err_cap) {
    return create_initial_fepfs_geom_impl(path, ncylinders, nheads, nppt,
                                          drive_type_or_null, NULL, err, err_cap);
}

IvoryStatus fep_tools_create_preset(const char *path, const char *preset_id,
                                    bool format_fepfs, char *err, size_t err_cap) {
    clear_err(err, err_cap);
    const IvoryDrivePreset *p = ivory_drive_preset_by_id(preset_id);
    if (!p) {
        set_err(err, err_cap, "unknown drive preset '%s'", preset_id ? preset_id : "");
        return IVORY_ERR_INVALID_ARG;
    }
    if (!format_fepfs) {
        return create_blank_pages_impl(path, p->total_pages, NULL, NULL, err, err_cap);
    }
    uint32_t cyl = p->cylinders;
    uint32_t heads = p->heads;
    uint32_t spt = p->sectors_per_track;
    if (cyl == 0U || heads == 0U || spt == 0U) {
        cyl = (uint32_t)(p->total_pages / FEP_SECTORS_PER_TRK);
        heads = 1U;
        spt = FEP_SECTORS_PER_TRK;
    }
    return create_initial_fepfs_geom_impl(path, cyl, heads, spt, p->labl_drive_type, NULL, err, err_cap);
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

/* =========================================================================
 * Apple Partition Map (APM) & Classic HFS Hidden-Volume/File Scanner
 *
 * Pure C11, zero external dependencies:
 *   - Parses Apple Partition Map (DDM "ER" at block 0 + "PM" entries at block 1..N)
 *   - Parses Classic HFS Master Directory Block ("BD" at +1024), Catalog B-tree
 *     (including invisible fInvisible=0x4000 MacIvory 'IVRY' files), and Extents
 *     Overflow B-tree (for fragmented multi-extent MacIvory disk files)
 *   - Also supports standalone Classic HFS volume images and raw APM partitions
 *     directly holding MacIvory 'LBAL' / XL1200 'LABL' FEPFS disk labels
 * ========================================================================= */

#define MACIVORY_MAX_APM_PARTS 256U
#define MACIVORY_MAX_VOLUMES   32U

typedef struct MacIvoryExtent {
    uint64_t byte_off;
    uint64_t byte_len;
} MacIvoryExtent;

typedef struct MacIvoryDiscoveredVol {
    MacIvoryVolumeInfo info;
    uint64_t           prefix_bytes;
    uint32_t           first_valid_page;
    uint32_t           diag_dpn;
    MacIvoryExtent    *extents;
    size_t             num_extents;
    size_t             cap_extents;
} MacIvoryDiscoveredVol;

typedef struct MacIvoryVolList {
    FepImageFormat        container_format; /* FEP_IMG_MACIVORY_APM / FEP_IMG_MACIVORY_HFS / UNKNOWN */
    uint32_t              apm_block_size;
    uint32_t              apm_part_count;
    MacIvoryDiscoveredVol vols[MACIVORY_MAX_VOLUMES];
    size_t                num_vols;
} MacIvoryVolList;

static void macivory_vol_free(MacIvoryDiscoveredVol *v) {
    if (v && v->extents) {
        free(v->extents);
        v->extents = NULL;
        v->num_extents = 0U;
        v->cap_extents = 0U;
    }
}

static void macivory_vol_list_free(MacIvoryVolList *list) {
    if (!list) {
        return;
    }
    for (size_t i = 0U; i < list->num_vols; i++) {
        macivory_vol_free(&list->vols[i]);
    }
    list->num_vols = 0U;
}

static bool macivory_extent_push(MacIvoryExtent **exts, size_t *num, size_t *cap,
                                 uint64_t byte_off, uint64_t byte_len) {
    if (byte_len == 0U) {
        return true;
    }
    /* Coalesce adjacent physical extents to minimize seeks */
    if (*num > 0U) {
        MacIvoryExtent *prev = &(*exts)[*num - 1U];
        if (prev->byte_off + prev->byte_len == byte_off) {
            prev->byte_len += byte_len;
            return true;
        }
    }
    if (*num >= *cap) {
        size_t new_cap = (*cap == 0U) ? 8U : (*cap * 2U);
        MacIvoryExtent *next = (MacIvoryExtent *)realloc(*exts, new_cap * sizeof(MacIvoryExtent));
        if (!next) {
            return false;
        }
        *exts = next;
        *cap = new_cap;
    }
    (*exts)[*num].byte_off = byte_off;
    (*exts)[*num].byte_len = byte_len;
    (*num)++;
    return true;
}

static bool extent_stream_read(FILE *fp, uint64_t file_size,
                               const MacIvoryExtent *exts, size_t num_exts,
                               uint64_t logical_off, uint8_t *dst, size_t len) {
    if (len == 0U) {
        return true;
    }
    uint64_t cur_logical = 0U;
    size_t dst_pos = 0U;
    uint64_t want_off = logical_off;
    size_t rem = len;

    for (size_t i = 0U; i < num_exts && rem > 0U; i++) {
        uint64_t ext_len = exts[i].byte_len;
        if (want_off >= cur_logical + ext_len) {
            cur_logical += ext_len;
            continue;
        }
        uint64_t in_ext = want_off - cur_logical;
        uint64_t avail = ext_len - in_ext;
        size_t take = ((uint64_t)rem < avail) ? rem : (size_t)avail;
        uint64_t phys_off = exts[i].byte_off + in_ext;
        if (phys_off + (uint64_t)take > file_size) {
            return false;
        }
        if (emu_fseek64(fp, phys_off, SEEK_SET) != 0) {
            return false;
        }
        if (fread(dst + dst_pos, 1U, take, fp) != take) {
            return false;
        }
        dst_pos += take;
        want_off += (uint64_t)take;
        rem -= take;
        cur_logical += ext_len;
    }
    return rem == 0U;
}

typedef struct HfsOverflowRec {
    uint16_t fabn;
    uint16_t start_ab[3];
    uint16_t count_ab[3];
} HfsOverflowRec;

static bool hfs_append_overflow_extents(FILE *fp, uint64_t file_size,
                                        uint64_t alblk_base, uint32_t alblk_size,
                                        const MacIvoryExtent *xt_exts, size_t xt_num,
                                        uint32_t xt_file_size,
                                        uint32_t target_file_id,
                                        MacIvoryExtent **out_exts, size_t *out_num,
                                        size_t *out_cap, uint64_t *io_covered_bytes) {
    if (xt_num == 0U || xt_file_size < 512U) {
        return true;
    }
    uint8_t hdr[512];
    if (!extent_stream_read(fp, file_size, xt_exts, xt_num, 0U, hdr, sizeof(hdr))) {
        return true;
    }
    uint16_t node_size = read_be16(hdr + 32U);
    if (node_size < 512U || node_size > 8192U || (node_size & (node_size - 1U)) != 0U) {
        return true;
    }
    uint32_t first_leaf = read_be32(hdr + 24U);
    uint32_t total_nodes = read_be32(hdr + 36U);
    if (first_leaf == 0U || total_nodes == 0U) {
        return true;
    }
    uint8_t *nd = (uint8_t *)malloc(node_size);
    if (!nd) {
        return false;
    }

    HfsOverflowRec *recs = NULL;
    size_t n_recs = 0U;
    size_t cap_recs = 0U;

    uint32_t cur = first_leaf;
    uint32_t visited = 0U;
    uint32_t max_visit = (total_nodes < 65536U) ? (total_nodes + 1U) : 65536U;
    while (cur != 0U && visited < max_visit) {
        visited++;
        uint64_t node_off = (uint64_t)cur * (uint64_t)node_size;
        if (!extent_stream_read(fp, file_size, xt_exts, xt_num, node_off, nd, node_size)) {
            break;
        }
        uint32_t flink = read_be32(nd + 0U);
        uint8_t kind = nd[8U];
        uint16_t nrecs = read_be16(nd + 10U);
        if (kind != 0xFFU) {
            break;
        }
        for (uint16_t r = 0U; r < nrecs; r++) {
            size_t tab_pos = (size_t)node_size - 2U * ((size_t)r + 1U);
            if (tab_pos < 14U) {
                break;
            }
            uint16_t off = read_be16(nd + tab_pos);
            if ((size_t)off + 8U > (size_t)node_size) {
                continue;
            }
            uint8_t klen = nd[off];
            if (klen < 7U) {
                continue;
            }
            uint8_t fork_type = nd[off + 1U];
            uint32_t fid = read_be32(nd + off + 2U);
            uint16_t fabn = read_be16(nd + off + 6U);
            if (fork_type != 0x00U || fid != target_file_id) {
                continue;
            }
            size_t data_off = (size_t)off + 1U + (size_t)klen;
            if (data_off & 1U) {
                data_off++;
            }
            if (data_off + 12U > (size_t)node_size) {
                continue;
            }
            if (n_recs >= cap_recs) {
                size_t nc = (cap_recs == 0U) ? 8U : (cap_recs * 2U);
                HfsOverflowRec *nr = (HfsOverflowRec *)realloc(recs, nc * sizeof(HfsOverflowRec));
                if (!nr) {
                    free(recs);
                    free(nd);
                    return false;
                }
                recs = nr;
                cap_recs = nc;
            }
            recs[n_recs].fabn = fabn;
            for (int e = 0; e < 3; e++) {
                recs[n_recs].start_ab[e] = read_be16(nd + data_off + (size_t)e * 4U);
                recs[n_recs].count_ab[e] = read_be16(nd + data_off + (size_t)e * 4U + 2U);
            }
            n_recs++;
        }
        cur = flink;
    }

    /* Insertion-sort overflow records by starting file allocation block number */
    for (size_t i = 1U; i < n_recs; i++) {
        HfsOverflowRec tmp = recs[i];
        size_t j = i;
        while (j > 0U && recs[j - 1U].fabn > tmp.fabn) {
            recs[j] = recs[j - 1U];
            j--;
        }
        recs[j] = tmp;
    }

    bool ok = true;
    for (size_t i = 0U; i < n_recs && ok; i++) {
        for (int e = 0; e < 3; e++) {
            uint16_t cnt = recs[i].count_ab[e];
            if (cnt == 0U) {
                continue;
            }
            uint64_t boff = alblk_base + (uint64_t)recs[i].start_ab[e] * (uint64_t)alblk_size;
            uint64_t blen = (uint64_t)cnt * (uint64_t)alblk_size;
            if (!macivory_extent_push(out_exts, out_num, out_cap, boff, blen)) {
                ok = false;
                break;
            }
            if (io_covered_bytes) {
                *io_covered_bytes += blen;
            }
        }
    }

    free(recs);
    free(nd);
    return ok;
}

static bool probe_extent_stream_for_fepfs(FILE *fp, uint64_t file_size,
                                          const MacIvoryExtent *exts, size_t num_exts,
                                          uint64_t logical_bytes,
                                          uint64_t *out_prefix, uint32_t *out_first_page,
                                          bool *out_is_be,
                                          uint32_t *out_cyl, uint32_t *out_heads,
                                          uint32_t *out_ppt, uint64_t *out_total_pages,
                                          uint32_t *out_root_dir, uint32_t *out_diag_dpn,
                                          uint32_t *out_fep_dpn) {
    if (logical_bytes < (uint64_t)FEP_LABEL_COPIES * (uint64_t)FEP_PAGE_BYTES) {
        return false;
    }

    const uint64_t prefixes[2] = { 0U, MACIVORY_PREFIX };
    uint8_t page[FEP_PAGE_BYTES];

    for (size_t pi = 0U; pi < 2U; pi++) {
        uint64_t pfx = prefixes[pi];
        /* Fast probe: page 0 and page 13 first, then 1..63 */
        for (uint32_t step = 0U; step < FEP_LABEL_COPIES; step++) {
            uint32_t pg;
            if (step == 0U) {
                pg = 0U;
            } else if (step == 1U) {
                pg = MACIVORY_FIRST_LABL;
            } else {
                pg = step - 1U;
                if (pg == MACIVORY_FIRST_LABL) {
                    continue;
                }
            }

            uint64_t off = pfx + (uint64_t)pg * (uint64_t)FEP_PAGE_BYTES;
            if (off + FEP_PAGE_BYTES > logical_bytes) {
                break;
            }
            if (!extent_stream_read(fp, file_size, exts, num_exts, off, page, FEP_PAGE_BYTES)) {
                break;
            }
            bool is_be = (page[0] == 'L' && page[1] == 'B' && page[2] == 'A' && page[3] == 'L');
            bool is_le = (page[0] == 'L' && page[1] == 'A' && page[2] == 'B' && page[3] == 'L');
            if (!is_be && !is_le) {
                continue;
            }
            uint32_t (*r32)(const uint8_t *) = is_be ? read_be32 : read_le32;
            uint32_t cyl = r32(page + 5U * 4U);
            uint32_t heads = r32(page + 6U * 4U);
            uint32_t ppt = r32(page + 7U * 4U);
            uint64_t total_pages = (uint64_t)cyl * (uint64_t)heads * (uint64_t)ppt;
            if (cyl == 0U || heads == 0U || ppt == 0U || total_pages < FEP_LABEL_COPIES) {
                continue;
            }
            if (pfx + total_pages * (uint64_t)FEP_PAGE_BYTES > logical_bytes) {
                continue;
            }
            *out_prefix = pfx;
            *out_first_page = pg;
            *out_is_be = is_be;
            *out_cyl = cyl;
            *out_heads = heads;
            *out_ppt = ppt;
            *out_total_pages = total_pages;
            *out_root_dir = r32(page + 48U * 4U);
            *out_diag_dpn = r32(page + 52U * 4U);
            *out_fep_dpn = r32(page + 53U * 4U);
            return true;
        }
    }
    return false;
}

static void copy_mac_ascii(char *dst, size_t dst_cap, const uint8_t *src, size_t len) {
    if (!dst || dst_cap == 0U) {
        return;
    }
    size_t n = (len < dst_cap - 1U) ? len : (dst_cap - 1U);
    for (size_t i = 0U; i < n; i++) {
        uint8_t c = src[i];
        dst[i] = (c >= 0x20U && c < 0x7FU) ? (char)c : '_';
    }
    dst[n] = '\0';
}

static bool scan_hfs_partition(FILE *fp, uint64_t file_size,
                               uint32_t part_index, const char *part_name,
                               const char *part_type, uint64_t part_off,
                               uint64_t part_bytes, MacIvoryVolList *list) {
    if (part_bytes < 1536U || part_off + 1536U > file_size) {
        return false;
    }
    uint8_t mdb[512];
    if (emu_fseek64(fp, part_off + 1024U, SEEK_SET) != 0 ||
        fread(mdb, 1U, sizeof(mdb), fp) != sizeof(mdb)) {
        return false;
    }
    if (mdb[0] != 'B' || mdb[1] != 'D') {
        return false;
    }

    uint16_t alblks = read_be16(mdb + 18U);
    uint32_t alblk_size = read_be32(mdb + 20U);
    uint16_t first_alblk = read_be16(mdb + 28U);
    if (alblks == 0U || alblk_size < 512U || (alblk_size % 512U) != 0U) {
        return false;
    }

    uint8_t vlen = mdb[36U];
    if (vlen > 27U) {
        vlen = 27U;
    }
    char vol_name[32];
    copy_mac_ascii(vol_name, sizeof(vol_name), mdb + 37U, vlen);

    uint64_t alblk_base = part_off + (uint64_t)first_alblk * 512U;
    uint32_t xt_size = read_be32(mdb + 130U);
    uint32_t ct_size = read_be32(mdb + 146U);

    MacIvoryExtent *xt_exts = NULL;
    size_t xt_num = 0U, xt_cap = 0U;
    for (int e = 0; e < 3; e++) {
        uint16_t st = read_be16(mdb + 134U + (size_t)e * 4U);
        uint16_t cnt = read_be16(mdb + 134U + (size_t)e * 4U + 2U);
        if (cnt == 0U) {
            continue;
        }
        (void)macivory_extent_push(&xt_exts, &xt_num, &xt_cap,
                                   alblk_base + (uint64_t)st * (uint64_t)alblk_size,
                                   (uint64_t)cnt * (uint64_t)alblk_size);
    }

    MacIvoryExtent *ct_exts = NULL;
    size_t ct_num = 0U, ct_cap = 0U;
    uint64_t ct_covered = 0U;
    for (int e = 0; e < 3; e++) {
        uint16_t st = read_be16(mdb + 150U + (size_t)e * 4U);
        uint16_t cnt = read_be16(mdb + 150U + (size_t)e * 4U + 2U);
        if (cnt == 0U) {
            continue;
        }
        uint64_t blen = (uint64_t)cnt * (uint64_t)alblk_size;
        (void)macivory_extent_push(&ct_exts, &ct_num, &ct_cap,
                                   alblk_base + (uint64_t)st * (uint64_t)alblk_size, blen);
        ct_covered += blen;
    }
    if (ct_covered < (uint64_t)ct_size) {
        /* Catalog file CNID is always 4 in Classic HFS */
        (void)hfs_append_overflow_extents(fp, file_size, alblk_base, alblk_size,
                                          xt_exts, xt_num, xt_size, 4U,
                                          &ct_exts, &ct_num, &ct_cap, &ct_covered);
    }

    uint8_t hdr[512];
    if (ct_num == 0U || !extent_stream_read(fp, file_size, ct_exts, ct_num, 0U, hdr, sizeof(hdr))) {
        free(xt_exts);
        free(ct_exts);
        return true; /* Valid HFS volume, just empty/unreadable catalog */
    }

    uint16_t node_size = read_be16(hdr + 32U);
    uint32_t first_leaf = read_be32(hdr + 24U);
    uint32_t total_nodes = read_be32(hdr + 36U);
    if (node_size < 512U || node_size > 8192U || (node_size & (node_size - 1U)) != 0U ||
        first_leaf == 0U) {
        free(xt_exts);
        free(ct_exts);
        return true;
    }

    uint8_t *nd = (uint8_t *)malloc(node_size);
    if (!nd) {
        free(xt_exts);
        free(ct_exts);
        return true;
    }

    uint32_t cur = first_leaf;
    uint32_t visited = 0U;
    uint32_t max_visit = (total_nodes > 0U && total_nodes < 131072U) ? (total_nodes + 1U) : 131072U;
    while (cur != 0U && visited < max_visit && list->num_vols < MACIVORY_MAX_VOLUMES) {
        visited++;
        uint64_t node_off = (uint64_t)cur * (uint64_t)node_size;
        if (!extent_stream_read(fp, file_size, ct_exts, ct_num, node_off, nd, node_size)) {
            break;
        }
        uint32_t flink = read_be32(nd + 0U);
        uint8_t kind = nd[8U];
        uint16_t nrecs = read_be16(nd + 10U);
        if (kind != 0xFFU) {
            break;
        }

        for (uint16_t r = 0U; r < nrecs && list->num_vols < MACIVORY_MAX_VOLUMES; r++) {
            size_t tab_pos = (size_t)node_size - 2U * ((size_t)r + 1U);
            if (tab_pos < 14U) {
                break;
            }
            uint16_t off = read_be16(nd + tab_pos);
            if ((size_t)off + 8U > (size_t)node_size) {
                continue;
            }
            uint8_t klen = nd[off];
            if (klen < 6U || (size_t)off + 1U + (size_t)klen > (size_t)node_size) {
                continue;
            }
            uint8_t nlen = nd[off + 6U];
            if ((size_t)off + 7U + (size_t)nlen > (size_t)node_size) {
                continue;
            }
            size_t rec_off = (size_t)off + 1U + (size_t)klen;
            if (rec_off & 1U) {
                rec_off++;
            }
            if (rec_off + 86U > (size_t)node_size) {
                continue;
            }
            /* cdrFilRec (Catalog File Record) has cdrType == 2 */
            if (nd[rec_off] != 2U) {
                continue;
            }

            const uint8_t *ftype = nd + rec_off + 4U;
            const uint8_t *fcrea = nd + rec_off + 8U;
            uint16_t fflags = read_be16(nd + rec_off + 12U);
            uint32_t file_id = read_be32(nd + rec_off + 20U);
            uint32_t dlog = read_be32(nd + rec_off + 26U);
            if ((uint64_t)dlog < (uint64_t)FEP_LABEL_COPIES * (uint64_t)FEP_PAGE_BYTES) {
                continue;
            }

            bool is_ivry_tag = (memcmp(ftype, "IVRY", 4U) == 0) ||
                               (memcmp(fcrea, "IVRY", 4U) == 0) ||
                               (memcmp(fcrea, "IFEP", 4U) == 0) ||
                               (memcmp(fcrea, "SYMB", 4U) == 0);
            if (!is_ivry_tag && dlog < (1024U * 1024U)) {
                continue;
            }

            MacIvoryExtent *fexts = NULL;
            size_t fnum = 0U, fcap = 0U;
            uint64_t fcovered = 0U;
            for (int e = 0; e < 3; e++) {
                uint16_t st = read_be16(nd + rec_off + 74U + (size_t)e * 4U);
                uint16_t cnt = read_be16(nd + rec_off + 74U + (size_t)e * 4U + 2U);
                if (cnt == 0U) {
                    continue;
                }
                uint64_t blen = (uint64_t)cnt * (uint64_t)alblk_size;
                if (!macivory_extent_push(&fexts, &fnum, &fcap,
                                          alblk_base + (uint64_t)st * (uint64_t)alblk_size, blen)) {
                    free(fexts);
                    fexts = NULL;
                    fnum = 0U;
                    break;
                }
                fcovered += blen;
            }
            if (fexts && fcovered < (uint64_t)dlog) {
                (void)hfs_append_overflow_extents(fp, file_size, alblk_base, alblk_size,
                                                  xt_exts, xt_num, xt_size, file_id,
                                                  &fexts, &fnum, &fcap, &fcovered);
            }
            if (!fexts || fnum == 0U || fcovered < (uint64_t)dlog) {
                free(fexts);
                continue;
            }

            uint64_t pfx = 0U, total_pages = 0U;
            uint32_t first_pg = 0U, cyl = 0U, heads = 0U, ppt = 0U;
            uint32_t root_dir = 0U, diag_dpn = 0U, fep_dpn = 0U;
            bool is_be = true;
            if (!probe_extent_stream_for_fepfs(fp, file_size, fexts, fnum, (uint64_t)dlog,
                                               &pfx, &first_pg, &is_be,
                                               &cyl, &heads, &ppt, &total_pages,
                                               &root_dir, &diag_dpn, &fep_dpn)) {
                free(fexts);
                continue;
            }

            MacIvoryDiscoveredVol *v = &list->vols[list->num_vols++];
            memset(v, 0, sizeof(*v));
            v->info.part_index = part_index;
            copy_fep_str(v->info.part_name, sizeof(v->info.part_name),
                         (const uint8_t *)(part_name ? part_name : ""),
                         part_name ? strlen(part_name) : 0U);
            copy_fep_str(v->info.part_type, sizeof(v->info.part_type),
                         (const uint8_t *)(part_type ? part_type : "Apple_HFS"),
                         part_type ? strlen(part_type) : 9U);
            copy_fep_str(v->info.hfs_vol_name, sizeof(v->info.hfs_vol_name),
                         (const uint8_t *)vol_name, strlen(vol_name));
            copy_mac_ascii(v->info.file_name, sizeof(v->info.file_name), nd + off + 7U, nlen);
            copy_mac_ascii(v->info.finder_type, sizeof(v->info.finder_type), ftype, 4U);
            copy_mac_ascii(v->info.finder_creator, sizeof(v->info.finder_creator), fcrea, 4U);
            v->info.is_hidden = ((fflags & 0x4000U) != 0U);
            v->info.is_big_endian = is_be;
            v->info.extent_count = (uint32_t)fnum;
            v->info.logical_bytes = (uint64_t)dlog;
            v->info.total_pages = total_pages;
            v->info.cylinders = cyl;
            v->info.heads = heads;
            v->info.pages_per_track = ppt;
            v->info.root_dir_dpn = root_dir;
            v->info.fep_dpn = fep_dpn;
            v->prefix_bytes = pfx;
            v->first_valid_page = first_pg;
            v->diag_dpn = diag_dpn;
            v->extents = fexts;
            v->num_extents = fnum;
            v->cap_extents = fcap;
        }
        cur = flink;
    }

    free(nd);
    free(xt_exts);
    free(ct_exts);
    return true;
}

static bool scan_macivory_container(FILE *fp, uint64_t file_size, MacIvoryVolList *list) {
    memset(list, 0, sizeof(*list));
    if (file_size < 1536U) {
        return false;
    }

    /* 1. Check Apple Partition Map (DDM "ER" at block 0, "PM" at block 1) */
    uint8_t blk0[512];
    if (emu_fseek64(fp, 0U, SEEK_SET) == 0 && fread(blk0, 1U, sizeof(blk0), fp) == sizeof(blk0)) {
        uint32_t blk_size = 512U;
        if (blk0[0] == 'E' && blk0[1] == 'R') {
            uint16_t ddm_bs = read_be16(blk0 + 2U);
            if (ddm_bs == 512U || ddm_bs == 2048U) {
                blk_size = ddm_bs;
            }
        }
        uint8_t pm1[512];
        if ((uint64_t)blk_size + 512U <= file_size &&
            emu_fseek64(fp, (uint64_t)blk_size, SEEK_SET) == 0 &&
            fread(pm1, 1U, sizeof(pm1), fp) == sizeof(pm1) &&
            pm1[0] == 'P' && pm1[1] == 'M') {
            uint32_t nparts = read_be32(pm1 + 4U);
            if (nparts == 0U) {
                nparts = 1U;
            }
            if (nparts > MACIVORY_MAX_APM_PARTS) {
                nparts = MACIVORY_MAX_APM_PARTS;
            }
            list->container_format = FEP_IMG_MACIVORY_APM;
            list->apm_block_size = blk_size;
            list->apm_part_count = nparts;

            for (uint32_t i = 0U; i < nparts && list->num_vols < MACIVORY_MAX_VOLUMES; i++) {
                uint8_t p[512];
                uint64_t pe_off = (uint64_t)(1U + i) * (uint64_t)blk_size;
                if (pe_off + 512U > file_size ||
                    emu_fseek64(fp, pe_off, SEEK_SET) != 0 ||
                    fread(p, 1U, sizeof(p), fp) != sizeof(p) ||
                    p[0] != 'P' || p[1] != 'M') {
                    break;
                }
                uint32_t pstart = read_be32(p + 8U);
                uint32_t pcnt = read_be32(p + 12U);
                uint32_t pflags = read_be32(p + 88U);
                char pname[36], ptype[36];
                copy_fep_str(pname, sizeof(pname), p + 16U, 32U);
                copy_fep_str(ptype, sizeof(ptype), p + 48U, 32U);
                uint64_t part_off = (uint64_t)pstart * (uint64_t)blk_size;
                uint64_t part_bytes = (uint64_t)pcnt * (uint64_t)blk_size;
                if (part_bytes < 1536U || part_off + part_bytes > file_size) {
                    continue;
                }
                if (strcmp(ptype, "Apple_partition_map") == 0 ||
                    strcmp(ptype, "Apple_Patches") == 0 ||
                    strcmp(ptype, "Apple_Void") == 0 ||
                    strncmp(ptype, "Apple_Driver", 12U) == 0) {
                    continue;
                }
                /* Try Classic HFS first */
                if (scan_hfs_partition(fp, file_size, i + 1U, pname, ptype,
                                       part_off, part_bytes, list)) {
                    continue;
                }
                /* Otherwise check if raw APM partition directly holds FEPFS LABL/LBAL */
                if (part_bytes >= (uint64_t)FEP_LABEL_COPIES * (uint64_t)FEP_PAGE_BYTES) {
                    MacIvoryExtent raw_ext = { part_off, part_bytes };
                    uint64_t pfx = 0U, total_pages = 0U;
                    uint32_t first_pg = 0U, cyl = 0U, heads = 0U, ppt = 0U;
                    uint32_t root_dir = 0U, diag_dpn = 0U, fep_dpn = 0U;
                    bool is_be = true;
                    if (probe_extent_stream_for_fepfs(fp, file_size, &raw_ext, 1U, part_bytes,
                                                      &pfx, &first_pg, &is_be,
                                                      &cyl, &heads, &ppt, &total_pages,
                                                      &root_dir, &diag_dpn, &fep_dpn)) {
                        MacIvoryExtent *fexts = NULL;
                        size_t fnum = 0U, fcap = 0U;
                        if (macivory_extent_push(&fexts, &fnum, &fcap, part_off, part_bytes)) {
                            MacIvoryDiscoveredVol *v = &list->vols[list->num_vols++];
                            memset(v, 0, sizeof(*v));
                            v->info.part_index = i + 1U;
                            copy_fep_str(v->info.part_name, sizeof(v->info.part_name),
                                         (const uint8_t *)pname, strlen(pname));
                            copy_fep_str(v->info.part_type, sizeof(v->info.part_type),
                                         (const uint8_t *)ptype, strlen(ptype));
                            v->info.is_hidden = ((pflags & UINT32_C(0x40000000)) == 0U);
                            v->info.is_big_endian = is_be;
                            v->info.extent_count = 1U;
                            v->info.logical_bytes = part_bytes;
                            v->info.total_pages = total_pages;
                            v->info.cylinders = cyl;
                            v->info.heads = heads;
                            v->info.pages_per_track = ppt;
                            v->info.root_dir_dpn = root_dir;
                            v->info.fep_dpn = fep_dpn;
                            v->prefix_bytes = pfx;
                            v->first_valid_page = first_pg;
                            v->diag_dpn = diag_dpn;
                            v->extents = fexts;
                            v->num_extents = fnum;
                            v->cap_extents = fcap;
                        }
                    }
                }
            }
            return true;
        }
    }

    /* 2. Check standalone Classic HFS volume image ("BD" at byte offset 1024) */
    if (scan_hfs_partition(fp, file_size, 0U, "", "Apple_HFS", 0U, file_size, list)) {
        list->container_format = FEP_IMG_MACIVORY_HFS;
        return true;
    }

    return false;
}

typedef struct MacIvoryConvertSummary {
    uint64_t           prefix_bytes;
    uint32_t           first_valid_page;
    uint32_t           ncylinders;
    uint32_t           nheads;
    uint32_t           nppt;
    uint64_t           total_pages;
    uint64_t           expected_out;
    bool               from_container;
    FepImageFormat     container_format;
    size_t             selected_vol_index;
    size_t             total_vols_found;
    MacIvoryVolumeInfo selected_vol;
} MacIvoryConvertSummary;

static IvoryStatus convert_extent_stream_to_xl1200(FILE *in, uint64_t in_size,
                                                   const MacIvoryExtent *exts, size_t num_exts,
                                                   uint64_t prefix_bytes,
                                                   uint32_t first_valid_page,
                                                   bool is_big_endian,
                                                   uint64_t total_pages,
                                                   const char *out_path,
                                                   char *err, size_t err_cap) {
    uint8_t labl_page[FEP_PAGE_BYTES];
    uint64_t labl_off = prefix_bytes + (uint64_t)first_valid_page * (uint64_t)FEP_PAGE_BYTES;
    if (!extent_stream_read(in, in_size, exts, num_exts, labl_off, labl_page, FEP_PAGE_BYTES)) {
        set_err(err, err_cap, "failed reading LABL template at offset 0x%" PRIX64, labl_off);
        return IVORY_ERR_IO;
    }
    if (is_big_endian) {
        bswap32_buffer(labl_page, FEP_PAGE_BYTES);
    }
    if (memcmp(labl_page, "LABL", 4U) != 0) {
        set_err(err, err_cap, "internal LABL magic verification failed");
        return IVORY_ERR_BAD_FORMAT;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create output '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    /* Step 1: Write XL1200 LABL template to output pages 0 .. first_valid_page - 1 */
    for (uint32_t pg = 0U; pg < first_valid_page; pg++) {
        if (fwrite(labl_page, 1U, FEP_PAGE_BYTES, out) != FEP_PAGE_BYTES) {
            set_err(err, err_cap, "write failed at LABL page %u: %s", pg, strerror(errno));
            fclose(out);
            return IVORY_ERR_IO;
        }
    }

    /* Step 2: Stream-convert pages first_valid_page .. total_pages - 1 */
    size_t chunk_bytes = (size_t)CHUNK_PAGES * (size_t)FEP_PAGE_BYTES;
    uint8_t *buf = (uint8_t *)malloc(chunk_bytes);
    if (!buf) {
        set_err(err, err_cap, "out of memory allocating %zu-byte stream buffer", chunk_bytes);
        fclose(out);
        return IVORY_ERR_OOM;
    }

    uint64_t src_off = prefix_bytes + (uint64_t)first_valid_page * (uint64_t)FEP_PAGE_BYTES;
    uint64_t remaining_pages = total_pages - (uint64_t)first_valid_page;
    while (remaining_pages > 0U) {
        uint64_t batch_pages = (remaining_pages > (uint64_t)CHUNK_PAGES)
                                   ? (uint64_t)CHUNK_PAGES
                                   : remaining_pages;
        size_t batch_bytes = (size_t)(batch_pages * (uint64_t)FEP_PAGE_BYTES);
        if (!extent_stream_read(in, in_size, exts, num_exts, src_off, buf, batch_bytes)) {
            set_err(err, err_cap, "read failed with %" PRIu64 " pages remaining", remaining_pages);
            free(buf);
            fclose(out);
            return IVORY_ERR_IO;
        }
        if (is_big_endian) {
            bswap32_buffer(buf, batch_bytes);
        }
        if (fwrite(buf, 1U, batch_bytes, out) != batch_bytes) {
            set_err(err, err_cap, "write failed with %" PRIu64 " pages remaining: %s",
                    remaining_pages, strerror(errno));
            free(buf);
            fclose(out);
            return IVORY_ERR_IO;
        }
        src_off += (uint64_t)batch_bytes;
        remaining_pages -= batch_pages;
    }

    free(buf);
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
    return IVORY_OK;
}

static bool select_macivory_volume(const MacIvoryVolList *list, const char *selector,
                                   size_t *out_idx) {
    if (!list || list->num_vols == 0U || !out_idx) {
        return false;
    }
    if (!selector || selector[0] == '\0') {
        /* Auto-select: prefer the first bootable volume (fep_dpn != 0), else index 0 */
        for (size_t i = 0U; i < list->num_vols; i++) {
            if (list->vols[i].info.fep_dpn != 0U) {
                *out_idx = i;
                return true;
            }
        }
        *out_idx = 0U;
        return true;
    }

    /* Match by 0-based numeric index */
    char *end = NULL;
    errno = 0;
    unsigned long idx = strtoul(selector, &end, 10);
    if (errno == 0 && end && *end == '\0' && end != selector && idx < list->num_vols) {
        *out_idx = (size_t)idx;
        return true;
    }

    /* Match by HFS volume name, HFS filename, or APM partition name (case-insensitive) */
    for (size_t i = 0U; i < list->num_vols; i++) {
        const MacIvoryVolumeInfo *vi = &list->vols[i].info;
        if ((vi->hfs_vol_name[0] != '\0' && ascii_strcasecmp_local(vi->hfs_vol_name, selector) == 0) ||
            (vi->file_name[0] != '\0' && ascii_strcasecmp_local(vi->file_name, selector) == 0) ||
            (vi->part_name[0] != '\0' && ascii_strcasecmp_local(vi->part_name, selector) == 0)) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

static void sanitize_vol_slug(const MacIvoryVolumeInfo *vi, size_t idx,
                              char *dst, size_t dst_cap) {
    const char *src = (vi->hfs_vol_name[0] != '\0') ? vi->hfs_vol_name
                    : (vi->file_name[0] != '\0')    ? vi->file_name
                    : (vi->part_name[0] != '\0')    ? vi->part_name
                                                    : NULL;
    if (!src || src[0] == '\0') {
        (void)snprintf(dst, dst_cap, "vol%zu", idx);
        return;
    }
    size_t pos = 0U;
    for (size_t i = 0U; src[i] != '\0' && pos + 1U < dst_cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c)) {
            dst[pos++] = (char)tolower(c);
        } else if (pos > 0U && dst[pos - 1U] != '_') {
            dst[pos++] = '_';
        }
    }
    while (pos > 0U && dst[pos - 1U] == '_') {
        pos--;
    }
    dst[pos] = '\0';
    if (pos == 0U) {
        (void)snprintf(dst, dst_cap, "vol%zu", idx);
    }
}

/* Split an output path into base (without extension) and extension (default ".raw").
 * If base already ends with "_<first_slug>" (e.g. user picked "xl1200_fep0.raw"),
 * strip that trailing suffix so sibling files become xl1200_fep0.raw, xl1200_fep1.raw, ... */
static void split_output_base_ext(const char *out_path, const char *first_slug,
                                  char *base_out, size_t base_cap,
                                  char *ext_out, size_t ext_cap) {
    const char *slash1 = strrchr(out_path, '/');
    const char *slash2 = strrchr(out_path, '\\');
    const char *last_sep = (slash1 && slash2) ? ((slash1 > slash2) ? slash1 : slash2)
                         : (slash1 ? slash1 : slash2);
    const char *fname = last_sep ? (last_sep + 1) : out_path;
    const char *dot = strrchr(fname, '.');

    size_t base_len;
    if (dot && dot != fname) {
        base_len = (size_t)(dot - out_path);
        (void)snprintf(ext_out, ext_cap, "%s", dot);
    } else {
        base_len = strlen(out_path);
        (void)snprintf(ext_out, ext_cap, ".raw");
    }
    if (base_len >= base_cap) {
        base_len = base_cap - 1U;
    }
    memcpy(base_out, out_path, base_len);
    base_out[base_len] = '\0';

    if (first_slug && first_slug[0] != '\0') {
        size_t slen = strlen(first_slug);
        if (base_len > slen + 1U &&
            (base_out[base_len - slen - 1U] == '_' || base_out[base_len - slen - 1U] == '-') &&
            ascii_strcasecmp_local(base_out + base_len - slen, first_slug) == 0) {
            base_out[base_len - slen - 1U] = '\0';
        }
    }
}

static bool is_mister_vhd_fp(FILE *fp, uint64_t file_size) {
    if (!fp || file_size < (uint64_t)MISTER_VHD_STRIDE * 2U ||
        (file_size % (uint64_t)MISTER_VHD_STRIDE) != 0U) {
        return false;
    }
    uint8_t m0[4], m_raw[4], m_vhd[4];
    if (emu_pread(fp, m0, 4U, 0U) == 4 &&
        emu_pread(fp, m_raw, 4U, FEP_PAGE_BYTES) == 4 &&
        emu_pread(fp, m_vhd, 4U, MISTER_VHD_STRIDE) == 4 &&
        memcmp(m0, "LABL", 4U) == 0 &&
        memcmp(m_vhd, "LABL", 4U) == 0 &&
        memcmp(m_raw, "LABL", 4U) != 0) {
        return true;
    }
    return false;
}

static IvoryStatus convert_mister_vhd_to_raw_fp(FILE *in, uint64_t in_size,
                                                const char *out_path,
                                                uint64_t *out_pages,
                                                uint32_t *out_cyl, uint32_t *out_heads,
                                                uint32_t *out_ppt, uint32_t *out_root_dir,
                                                uint32_t *out_fep_dpn,
                                                char *err, size_t err_cap) {
    uint8_t labl[FEP_PAGE_BYTES];
    if (emu_pread(in, labl, FEP_PAGE_BYTES, 0U) != (int64_t)FEP_PAGE_BYTES ||
        memcmp(labl, "LABL", 4U) != 0) {
        set_err(err, err_cap, "failed reading LABL header from MiSTer .vhd");
        return IVORY_ERR_BAD_FORMAT;
    }
    uint32_t ncyl = read_le32(&labl[5U * 4U]);
    uint32_t nheads = read_le32(&labl[6U * 4U]);
    uint32_t nppt = read_le32(&labl[7U * 4U]);
    uint64_t file_pages = in_size / (uint64_t)MISTER_VHD_STRIDE;
    uint64_t geom_pages = (uint64_t)ncyl * (uint64_t)nheads * (uint64_t)nppt;
    uint64_t pages = (geom_pages > 0U && geom_pages <= file_pages) ? geom_pages : file_pages;

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create output '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    enum { BATCH = 64 };
    uint8_t *in_buf = (uint8_t *)malloc((size_t)BATCH * MISTER_VHD_STRIDE);
    uint8_t *out_buf = (uint8_t *)malloc((size_t)BATCH * FEP_PAGE_BYTES);
    if (!in_buf || !out_buf) {
        free(in_buf);
        free(out_buf);
        fclose(out);
        set_err(err, err_cap, "out of memory allocating MiSTer .vhd conversion buffers");
        return IVORY_ERR_OOM;
    }

    if (emu_fseek64(in, 0U, SEEK_SET) != 0) {
        free(in_buf);
        free(out_buf);
        fclose(out);
        set_err(err, err_cap, "cannot rewind MiSTer .vhd input");
        return IVORY_ERR_IO;
    }

    uint64_t rem = pages;
    IvoryStatus st = IVORY_OK;
    while (rem > 0U) {
        size_t chunk = (rem > (uint64_t)BATCH) ? (size_t)BATCH : (size_t)rem;
        size_t want_in = chunk * (size_t)MISTER_VHD_STRIDE;
        if (fread(in_buf, 1U, want_in, in) != want_in) {
            set_err(err, err_cap, "read error converting MiSTer .vhd");
            st = IVORY_ERR_IO;
            break;
        }
        for (size_t i = 0U; i < chunk; i++) {
            memcpy(out_buf + i * FEP_PAGE_BYTES,
                   in_buf + i * MISTER_VHD_STRIDE,
                   FEP_PAGE_BYTES);
        }
        size_t want_out = chunk * (size_t)FEP_PAGE_BYTES;
        if (fwrite(out_buf, 1U, want_out, out) != want_out) {
            set_err(err, err_cap, "write error writing '%s': %s", out_path, strerror(errno));
            st = IVORY_ERR_IO;
            break;
        }
        rem -= (uint64_t)chunk;
    }

    free(in_buf);
    free(out_buf);
    if (fclose(out) != 0 && st == IVORY_OK) {
        set_err(err, err_cap, "close error writing '%s': %s", out_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    if (st == IVORY_OK) {
        if (out_pages)    *out_pages = pages;
        if (out_cyl)      *out_cyl = ncyl;
        if (out_heads)    *out_heads = nheads;
        if (out_ppt)      *out_ppt = nppt;
        if (out_root_dir) *out_root_dir = read_le32(&labl[48U * 4U]);
        if (out_fep_dpn)  *out_fep_dpn = read_le32(&labl[53U * 4U]);
    }
    return st;
}

IvoryStatus fep_tools_to_mister_vhd(const char *src_raw_path, const char *dst_vhd_path,
                                    char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!src_raw_path || !dst_vhd_path || src_raw_path[0] == '\0' || dst_vhd_path[0] == '\0') {
        set_err(err, err_cap, "source and destination paths are required");
        return IVORY_ERR_INVALID_ARG;
    }
    if (strcmp(src_raw_path, dst_vhd_path) == 0) {
        set_err(err, err_cap, "input and output paths must differ");
        return IVORY_ERR_INVALID_ARG;
    }
    FILE *in = fopen(src_raw_path, "rb");
    if (!in) {
        set_err(err, err_cap, "cannot open input '%s': %s", src_raw_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    if (emu_fseek64(in, 0U, SEEK_END) != 0) {
        fclose(in);
        set_err(err, err_cap, "cannot seek '%s'", src_raw_path);
        return IVORY_ERR_IO;
    }
    int64_t sz = emu_ftell64(in);
    if (sz <= 0 || ((uint64_t)sz % (uint64_t)FEP_PAGE_BYTES) != 0U) {
        fclose(in);
        set_err(err, err_cap, "'%s' is not a 1280-byte-aligned XL1200 .raw disk image", src_raw_path);
        return IVORY_ERR_BAD_FORMAT;
    }
    if (is_mister_vhd_fp(in, (uint64_t)sz)) {
        fclose(in);
        set_err(err, err_cap, "'%s' is already a MiSTer 1536B padded .vhd image", src_raw_path);
        return IVORY_ERR_BAD_FORMAT;
    }
    if (emu_fseek64(in, 0U, SEEK_SET) != 0) {
        fclose(in);
        set_err(err, err_cap, "cannot rewind '%s'", src_raw_path);
        return IVORY_ERR_IO;
    }

    FILE *out = fopen(dst_vhd_path, "wb");
    if (!out) {
        fclose(in);
        set_err(err, err_cap, "cannot create '%s': %s", dst_vhd_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    enum { BATCH = 64 };
    uint8_t *in_buf = (uint8_t *)malloc((size_t)BATCH * FEP_PAGE_BYTES);
    uint8_t *out_buf = (uint8_t *)malloc((size_t)BATCH * MISTER_VHD_STRIDE);
    if (!in_buf || !out_buf) {
        free(in_buf);
        free(out_buf);
        fclose(in);
        fclose(out);
        set_err(err, err_cap, "out of memory allocating MiSTer .vhd export buffers");
        return IVORY_ERR_OOM;
    }

    uint64_t rem = (uint64_t)sz / (uint64_t)FEP_PAGE_BYTES;
    IvoryStatus st = IVORY_OK;
    while (rem > 0U) {
        size_t chunk = (rem > (uint64_t)BATCH) ? (size_t)BATCH : (size_t)rem;
        size_t want_in = chunk * (size_t)FEP_PAGE_BYTES;
        if (fread(in_buf, 1U, want_in, in) != want_in) {
            set_err(err, err_cap, "read error reading '%s'", src_raw_path);
            st = IVORY_ERR_IO;
            break;
        }
        for (size_t i = 0U; i < chunk; i++) {
            uint8_t *slot = out_buf + i * MISTER_VHD_STRIDE;
            memcpy(slot, in_buf + i * FEP_PAGE_BYTES, FEP_PAGE_BYTES);
            memset(slot + FEP_PAGE_BYTES, (int)MISTER_VHD_PAD_BYTE,
                   MISTER_VHD_STRIDE - FEP_PAGE_BYTES);
        }
        size_t want_out = chunk * (size_t)MISTER_VHD_STRIDE;
        if (fwrite(out_buf, 1U, want_out, out) != want_out) {
            set_err(err, err_cap, "write error writing '%s': %s", dst_vhd_path, strerror(errno));
            st = IVORY_ERR_IO;
            break;
        }
        rem -= (uint64_t)chunk;
    }

    free(in_buf);
    free(out_buf);
    fclose(in);
    if (fclose(out) != 0 && st == IVORY_OK) {
        set_err(err, err_cap, "close error writing '%s': %s", dst_vhd_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    return st;
}

static IvoryStatus convert_macivory_impl(const char *in_path, const char *volume_selector,
                                         const char *out_path,
                                         MacIvoryConvertSummary *sum,
                                         FepConvertResult *out_res,
                                         char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (sum) {
        memset(sum, 0, sizeof(*sum));
    }
    if (out_res) {
        memset(out_res, 0, sizeof(*out_res));
    }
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

    /* 0. Try MiSTer FPGA 1536B-padded XL1200 .vhd (strips 256B tail per page -> 1280B .raw) */
    if ((!volume_selector || volume_selector[0] == '\0') && is_mister_vhd_fp(in, in_size)) {
        uint64_t total_pages = 0U;
        uint32_t cyl = 0U, heads = 0U, ppt = 0U, root_dir = 0U, fep_dpn = 0U;
        IvoryStatus st = convert_mister_vhd_to_raw_fp(
            in, in_size, out_path, &total_pages, &cyl, &heads, &ppt, &root_dir, &fep_dpn,
            err, err_cap);
        fclose(in);
        if (st == IVORY_OK) {
            if (sum) {
                sum->ncylinders = cyl;
                sum->nheads = heads;
                sum->nppt = ppt;
                sum->total_pages = total_pages;
                sum->expected_out = total_pages * (uint64_t)FEP_PAGE_BYTES;
                sum->total_vols_found = 1U;
            }
            if (out_res) {
                out_res->count = 1U;
                (void)snprintf(out_res->paths[0], sizeof(out_res->paths[0]), "%.511s", out_path);
                (void)snprintf(out_res->vols[0].file_name, sizeof(out_res->vols[0].file_name),
                               "MiSTer VHD (1536B->1280B)");
                out_res->vols[0].is_big_endian = false;
                out_res->vols[0].extent_count = 1U;
                out_res->vols[0].logical_bytes = total_pages * (uint64_t)FEP_PAGE_BYTES;
                out_res->vols[0].total_pages = total_pages;
                out_res->vols[0].cylinders = cyl;
                out_res->vols[0].heads = heads;
                out_res->vols[0].pages_per_track = ppt;
                out_res->vols[0].root_dir_dpn = root_dir;
                out_res->vols[0].fep_dpn = fep_dpn;
            }
        }
        return st;
    }

    /* 1. Try direct raw MacIvory 'LBAL' file (when no --volume selector is requested) */
    if (!volume_selector || volume_selector[0] == '\0') {
        MacIvoryExtent whole = { 0U, in_size };
        uint64_t pfx = 0U, total_pages = 0U;
        uint32_t first_pg = 0U, cyl = 0U, heads = 0U, ppt = 0U;
        uint32_t root_dir = 0U, diag_dpn = 0U, fep_dpn = 0U;
        bool is_be = false;
        if (probe_extent_stream_for_fepfs(in, in_size, &whole, 1U, in_size,
                                          &pfx, &first_pg, &is_be,
                                          &cyl, &heads, &ppt, &total_pages,
                                          &root_dir, &diag_dpn, &fep_dpn) &&
            is_be) {
            IvoryStatus st = convert_extent_stream_to_xl1200(
                in, in_size, &whole, 1U, pfx, first_pg, true, total_pages, out_path, err, err_cap);
            fclose(in);
            if (st == IVORY_OK) {
                if (sum) {
                    sum->prefix_bytes = pfx;
                    sum->first_valid_page = first_pg;
                    sum->ncylinders = cyl;
                    sum->nheads = heads;
                    sum->nppt = ppt;
                    sum->total_pages = total_pages;
                    sum->expected_out = total_pages * (uint64_t)FEP_PAGE_BYTES;
                    sum->total_vols_found = 1U;
                }
                if (out_res) {
                    out_res->count = 1U;
                    (void)snprintf(out_res->paths[0], sizeof(out_res->paths[0]), "%.511s", out_path);
                    out_res->vols[0].is_big_endian = true;
                    out_res->vols[0].extent_count = 1U;
                    out_res->vols[0].logical_bytes = in_size;
                    out_res->vols[0].total_pages = total_pages;
                    out_res->vols[0].cylinders = cyl;
                    out_res->vols[0].heads = heads;
                    out_res->vols[0].pages_per_track = ppt;
                    out_res->vols[0].root_dir_dpn = root_dir;
                    out_res->vols[0].fep_dpn = fep_dpn;
                }
            }
            return st;
        }
    }

    /* 2. Scan Apple Partition Map (APM) or Classic HFS volume for hidden/visible MacIvory disks */
    MacIvoryVolList vols;
    if (scan_macivory_container(in, in_size, &vols)) {
        if (vols.num_vols == 0U) {
            set_err(err, err_cap,
                    "no MacIvory FEPFS volumes/files found inside %s image '%s'",
                    (vols.container_format == FEP_IMG_MACIVORY_APM) ? "APM" : "HFS", in_path);
            macivory_vol_list_free(&vols);
            fclose(in);
            return IVORY_ERR_BAD_FORMAT;
        }

        /* Explicit single-volume selection OR single-volume container: write directly to out_path */
        if ((volume_selector && volume_selector[0] != '\0') || vols.num_vols == 1U) {
            size_t sel = 0U;
            if (!select_macivory_volume(&vols, volume_selector, &sel)) {
                set_err(err, err_cap,
                        "MacIvory volume '%s' not found in '%s' (%zu volume(s) available; run --info)",
                        volume_selector, in_path, vols.num_vols);
                macivory_vol_list_free(&vols);
                fclose(in);
                return IVORY_ERR_INVALID_ARG;
            }
            const MacIvoryDiscoveredVol *v = &vols.vols[sel];
            IvoryStatus st = convert_extent_stream_to_xl1200(
                in, in_size, v->extents, v->num_extents,
                v->prefix_bytes, v->first_valid_page, v->info.is_big_endian,
                v->info.total_pages, out_path, err, err_cap);
            if (st == IVORY_OK) {
                if (sum) {
                    sum->prefix_bytes = v->prefix_bytes;
                    sum->first_valid_page = v->first_valid_page;
                    sum->ncylinders = v->info.cylinders;
                    sum->nheads = v->info.heads;
                    sum->nppt = v->info.pages_per_track;
                    sum->total_pages = v->info.total_pages;
                    sum->expected_out = v->info.total_pages * (uint64_t)FEP_PAGE_BYTES;
                    sum->from_container = true;
                    sum->container_format = vols.container_format;
                    sum->selected_vol_index = sel;
                    sum->total_vols_found = vols.num_vols;
                    sum->selected_vol = v->info;
                }
                if (out_res) {
                    out_res->count = 1U;
                    (void)snprintf(out_res->paths[0], sizeof(out_res->paths[0]), "%.511s", out_path);
                    out_res->vols[0] = v->info;
                }
            }
            macivory_vol_list_free(&vols);
            fclose(in);
            return st;
        }

        /* Multi-volume container with no --volume filter: convert & save ALL discovered FEP volumes! */
        char slugs[MACIVORY_MAX_VOLUMES][48];
        for (size_t i = 0U; i < vols.num_vols; i++) {
            sanitize_vol_slug(&vols.vols[i].info, i, slugs[i], sizeof(slugs[i]));
        }
        char base[512];
        char ext[32];
        split_output_base_ext(out_path, slugs[0], base, sizeof(base), ext, sizeof(ext));

        for (size_t i = 0U; i < vols.num_vols; i++) {
            const MacIvoryDiscoveredVol *v = &vols.vols[i];
            bool dup = false;
            for (size_t j = 0U; j < i; j++) {
                if (strcmp(slugs[j], slugs[i]) == 0) {
                    dup = true;
                    break;
                }
            }
            char vol_out[512];
            if (dup) {
                (void)snprintf(vol_out, sizeof(vol_out), "%.420s_%.40s_%zu%.24s",
                               base, slugs[i], i + 1U, ext);
            } else {
                (void)snprintf(vol_out, sizeof(vol_out), "%.430s_%.40s%.24s",
                               base, slugs[i], ext);
            }
            if (strcmp(vol_out, in_path) == 0) {
                set_err(err, err_cap, "output path '%s' collides with input", vol_out);
                macivory_vol_list_free(&vols);
                fclose(in);
                return IVORY_ERR_INVALID_ARG;
            }
            IvoryStatus st = convert_extent_stream_to_xl1200(
                in, in_size, v->extents, v->num_extents,
                v->prefix_bytes, v->first_valid_page, v->info.is_big_endian,
                v->info.total_pages, vol_out, err, err_cap);
            if (st != IVORY_OK) {
                macivory_vol_list_free(&vols);
                fclose(in);
                return st;
            }
            if (out_res && i < 32U) {
                (void)snprintf(out_res->paths[i], sizeof(out_res->paths[i]), "%.511s", vol_out);
                out_res->vols[i] = v->info;
                out_res->count = i + 1U;
            }
        }

        if (sum) {
            size_t primary = 0U;
            (void)select_macivory_volume(&vols, NULL, &primary);
            const MacIvoryDiscoveredVol *pv = &vols.vols[primary];
            sum->prefix_bytes = pv->prefix_bytes;
            sum->first_valid_page = pv->first_valid_page;
            sum->ncylinders = pv->info.cylinders;
            sum->nheads = pv->info.heads;
            sum->nppt = pv->info.pages_per_track;
            sum->total_pages = pv->info.total_pages;
            sum->expected_out = pv->info.total_pages * (uint64_t)FEP_PAGE_BYTES;
            sum->from_container = true;
            sum->container_format = vols.container_format;
            sum->selected_vol_index = primary;
            sum->total_vols_found = vols.num_vols;
            sum->selected_vol = pv->info;
        }
        macivory_vol_list_free(&vols);
        fclose(in);
        return IVORY_OK;
    }

    set_err(err, err_cap,
            "no MacIvory 'LBAL' disk label, Apple Partition Map, or Classic HFS volume found in '%s'",
            in_path);
    fclose(in);
    return IVORY_ERR_BAD_FORMAT;
}

IvoryStatus fep_tools_list_macivory_volumes(const char *src_path,
                                            MacIvoryVolumeInfo *out_vols, size_t max_vols,
                                            size_t *out_count,
                                            char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (out_count) {
        *out_count = 0U;
    }
    if (!src_path || src_path[0] == '\0') {
        set_err(err, err_cap, "empty source path");
        return IVORY_ERR_INVALID_ARG;
    }
    FILE *in = fopen(src_path, "rb");
    if (!in) {
        set_err(err, err_cap, "cannot open '%s': %s", src_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    if (emu_fseek64(in, 0U, SEEK_END) != 0) {
        set_err(err, err_cap, "cannot seek '%s': %s", src_path, strerror(errno));
        fclose(in);
        return IVORY_ERR_IO;
    }
    int64_t sz = emu_ftell64(in);
    if (sz < 0) {
        set_err(err, err_cap, "cannot determine size of '%s'", src_path);
        fclose(in);
        return IVORY_ERR_IO;
    }
    MacIvoryVolList list;
    bool ok = scan_macivory_container(in, (uint64_t)sz, &list);
    fclose(in);
    if (!ok) {
        set_err(err, err_cap, "'%s' is not an Apple Partition Map or Classic HFS disk image", src_path);
        return IVORY_ERR_BAD_FORMAT;
    }
    if (out_count) {
        *out_count = list.num_vols;
    }
    if (out_vols && max_vols > 0U) {
        size_t n = (list.num_vols < max_vols) ? list.num_vols : max_vols;
        for (size_t i = 0U; i < n; i++) {
            out_vols[i] = list.vols[i].info;
        }
    }
    macivory_vol_list_free(&list);
    return IVORY_OK;
}

IvoryStatus fep_tools_convert_macivory_ex(const char *src_path, const char *dst_path,
                                          const char *volume_selector_or_null,
                                          FepConvertResult *out_res,
                                          char *err, size_t err_cap) {
    return convert_macivory_impl(src_path, volume_selector_or_null, dst_path,
                                 NULL, out_res, err, err_cap);
}

IvoryStatus fep_tools_convert_macivory_volume(const char *src_path, const char *volume_selector,
                                              const char *dst_path,
                                              char *err, size_t err_cap) {
    return convert_macivory_impl(src_path, volume_selector, dst_path, NULL, NULL, err, err_cap);
}

IvoryStatus fep_tools_convert_macivory(const char *src_path, const char *dst_path,
                                       char *err, size_t err_cap) {
    return convert_macivory_impl(src_path, NULL, dst_path, NULL, NULL, err, err_cap);
}

IvoryStatus fep_tools_convert_macivory_all(const char *src_path, const char *out_prefix,
                                           size_t *out_converted,
                                           char *err, size_t err_cap) {
    FepConvertResult res;
    if (out_converted) {
        *out_converted = 0U;
    }
    IvoryStatus st = convert_macivory_impl(src_path, NULL, out_prefix, NULL, &res, err, err_cap);
    if (st != IVORY_OK) {
        return st;
    }
    for (size_t i = 0U; i < res.count; i++) {
        const MacIvoryVolumeInfo *vi = &res.vols[i];
        printf("  [%zu] part=%u hfs='%s' file='%s'%s -> %s (%" PRIu64 " pages, %.2f MiB%s)\n",
               i, vi->part_index, vi->hfs_vol_name, vi->file_name,
               vi->is_hidden ? " hidden" : "",
               res.paths[i], vi->total_pages,
               (double)(vi->total_pages * (uint64_t)FEP_PAGE_BYTES) / (1024.0 * 1024.0),
               (vi->fep_dpn != 0U) ? ", bootable" : "");
    }
    if (out_converted) {
        *out_converted = res.count;
    }
    return IVORY_OK;
}

static int fep_convert_macivory_volume_cli(const char *in_path, const char *volume_selector,
                                           const char *out_path) {
    char err[512];
    MacIvoryConvertSummary sum;
    FepConvertResult res;
    if (convert_macivory_impl(in_path, volume_selector, out_path, &sum, &res, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    if (res.count > 1U) {
        printf("Converted all %zu MacIvory FEPFS volumes from '%s' [%s]:\n",
               res.count, in_path,
               (sum.container_format == FEP_IMG_MACIVORY_APM) ? "APM" : "HFS");
        for (size_t i = 0U; i < res.count; i++) {
            const MacIvoryVolumeInfo *vi = &res.vols[i];
            printf("  [%zu] part=%u hfs='%s' file='%s'%s (extents=%u) -> %s (%" PRIu64 " pages, %.2f MiB%s)\n",
                   i, vi->part_index, vi->hfs_vol_name, vi->file_name,
                   vi->is_hidden ? " hidden" : "",
                   vi->extent_count, res.paths[i], vi->total_pages,
                   (double)(vi->total_pages * (uint64_t)FEP_PAGE_BYTES) / (1024.0 * 1024.0),
                   (vi->fep_dpn != 0U) ? ", bootable" : "");
        }
        return 0;
    }

    printf("Converted MacIvory FEPFS -> XL1200 native SCSI image:\n");
    if (sum.from_container) {
        const MacIvoryVolumeInfo *vi = &sum.selected_vol;
        printf("  source       = %s [%s, vol %zu/%zu: part=%u hfs='%s' file='%s'%s, extents=%u]\n",
               in_path,
               (sum.container_format == FEP_IMG_MACIVORY_APM) ? "APM" : "HFS",
               sum.selected_vol_index, sum.total_vols_found,
               vi->part_index, vi->hfs_vol_name, vi->file_name,
               vi->is_hidden ? " hidden" : "",
               vi->extent_count);
    }
    printf("  input        = %s (prefix=0x%" PRIX64 ", restored_labl_pages=0..%u)\n",
           in_path, sum.prefix_bytes,
           (sum.first_valid_page > 0U) ? (sum.first_valid_page - 1U) : 0U);
    printf("  output       = %s\n", res.count ? res.paths[0] : out_path);
    printf("  geometry     = %u cyl x %u heads x %u ppt = %" PRIu64 " pages (%" PRIu64 " bytes)\n",
           sum.ncylinders, sum.nheads, sum.nppt, sum.total_pages, sum.expected_out);
    return 0;
}

int fep_convert_macivory_to_xl1200(const char *in_path, const char *out_path) {
    return fep_convert_macivory_volume_cli(in_path, NULL, out_path);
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
                           uint32_t dpn, uint32_t page_stride, bool is_be,
                           uint8_t out[FEP_PAGE_BYTES]) {
    uint64_t off = prefix_bytes + (uint64_t)dpn * (uint64_t)page_stride;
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
                             uint64_t total_pages, uint32_t page_stride, bool is_be,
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
            read_fep_block(fp, prefix_bytes, file_size, hdr_dpn, page_stride, is_be, fhdr_blk) &&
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
                                   uint32_t page_stride, bool is_be, FepImageInfo *out) {
    if (out->root_dir_dpn == 0U || (uint64_t)out->root_dir_dpn >= out->total_pages) {
        return;
    }
    uint8_t dir_blk[FEP_PAGE_BYTES];
    if (!read_fep_block(fp, prefix_bytes, file_size, out->root_dir_dpn, page_stride, is_be, dir_blk)) {
        return;
    }
    if (memcmp(dir_blk, "FEPD", 4U) == 0) {
        parse_fepd_block(fp, prefix_bytes, file_size, out->total_pages, page_stride, is_be, dir_blk, out);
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
            if (read_fep_block(fp, prefix_bytes, file_size, (uint32_t)pg_dpn, page_stride, is_be, fepd_blk) &&
                memcmp(fepd_blk, "FEPD", 4U) == 0) {
                parse_fepd_block(fp, prefix_bytes, file_size, out->total_pages, page_stride, is_be, fepd_blk, out);
            }
        }
    }
}

typedef struct ProbeExtra {
    uint64_t           labl_off;
    uint32_t           first_label_page;
    uint32_t           diag_dpn;
    TapStats           tap;
    uint32_t           apm_block_size;
    uint32_t           apm_part_count;
    size_t             num_mac_vols;
    MacIvoryVolumeInfo mac_vols[MACIVORY_MAX_VOLUMES];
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

        bool is_mister = (p == 0U && is_le && is_mister_vhd_fp(fp, file_size));
        uint32_t page_stride = is_mister ? MISTER_VHD_STRIDE : FEP_PAGE_BYTES;

        out->format = is_be ? FEP_IMG_MACIVORY_FEPFS
                            : (is_mister ? FEP_IMG_MISTER_VHD : FEP_IMG_XL1200_FEPFS);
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

        populate_fepfs_entries(fp, probes[p].prefix, file_size, page_stride, is_be, out);
        fclose(fp);
        return IVORY_OK;
    }

    /* 1b. Probe Apple Partition Map (APM) or Classic HFS volume for hidden/visible MacIvory disks */
    {
        MacIvoryVolList vols;
        if (scan_macivory_container(fp, file_size, &vols)) {
            out->format = vols.container_format;
            if (vols.num_vols > 0U) {
                size_t primary = 0U;
                (void)select_macivory_volume(&vols, NULL, &primary);
                const MacIvoryVolumeInfo *vi = &vols.vols[primary].info;
                out->total_pages = vi->total_pages;
                out->cylinders = vi->cylinders;
                out->heads = vi->heads;
                out->pages_per_track = vi->pages_per_track;
                out->root_dir_dpn = vi->root_dir_dpn;
                out->fep_dpn = vi->fep_dpn;
            }
            if (extra) {
                extra->apm_block_size = vols.apm_block_size;
                extra->apm_part_count = vols.apm_part_count;
                extra->num_mac_vols = vols.num_vols;
                for (size_t i = 0U; i < vols.num_vols; i++) {
                    extra->mac_vols[i] = vols.vols[i].info;
                }
            }
            macivory_vol_list_free(&vols);
            fclose(fp);
            return IVORY_OK;
        }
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

    if (info.format == FEP_IMG_XL1200_FEPFS || info.format == FEP_IMG_MACIVORY_FEPFS ||
        info.format == FEP_IMG_MISTER_VHD) {
        bool is_be = (info.format == FEP_IMG_MACIVORY_FEPFS);
        bool is_mister = (info.format == FEP_IMG_MISTER_VHD);
        uint64_t disk_bytes = info.total_pages * (uint64_t)FEP_PAGE_BYTES;
        double mib = (double)disk_bytes / (1024.0 * 1024.0);
        printf("Image: %s\n", path);
        printf("  format     : %s (%s)\n",
               is_be ? "MacIvory FEPFS"
                     : (is_mister ? "MiSTer FPGA XL1200 VHD" : "XL1200 FEPFS"),
               is_be ? "LBAL big-endian"
                     : (is_mister ? "LABL little-endian, 1536B padded stride" : "LABL little-endian"));
        printf("  magic      : %s (offset=0x%" PRIX64 ", first_label_page=%u)\n",
               is_be ? "LBAL" : "LABL", extra.labl_off, extra.first_label_page);
        printf("  geometry   : %u cyl x %u heads x %u ppt\n",
               info.cylinders, info.heads, info.pages_per_track);
        printf("  total_pages: %" PRIu64 " (%" PRIu64 " bytes, %.2f MiB; file %" PRIu64 " bytes)\n",
               info.total_pages, disk_bytes, mib, info.file_bytes);
        printf("  root_dir   : dpn %u (%zu directory entr%s)\n",
               info.root_dir_dpn, info.num_entries, (info.num_entries == 1U) ? "y" : "ies");
        printf("  diagnostic : dpn %u\n", extra.diag_dpn);
        printf("  fep_dpn    : %u (0x%08X) [%s]\n",
               info.fep_dpn, info.fep_dpn,
               (info.fep_dpn != 0U) ? "kernel installed" : "no kernel");
        for (size_t i = 0U; i < info.num_entries; i++) {
            const FepDirEntryInfo *de = &info.entries[i];
            printf("    - %s.%s.%u  (dpn=%u, %u pages, %u B)\n",
                   de->name, de->type, de->version, de->first_dpn, de->page_count, de->byte_length);
        }
        return 0;
    }

    if (info.format == FEP_IMG_MACIVORY_APM || info.format == FEP_IMG_MACIVORY_HFS) {
        double file_mib = (double)info.file_bytes / (1024.0 * 1024.0);
        printf("Image: %s\n", path);
        if (info.format == FEP_IMG_MACIVORY_APM) {
            printf("  format     : Apple Partition Map (APM) disk (%u partitions, %uB blocks)\n",
                   extra.apm_part_count, extra.apm_block_size);
        } else {
            printf("  format     : Classic Macintosh HFS volume\n");
        }
        printf("  file_size  : %" PRIu64 " bytes (%.2f MiB)\n", info.file_bytes, file_mib);
        printf("  macivory   : %zu FEPFS volume(s) discovered\n", extra.num_mac_vols);
        for (size_t i = 0U; i < extra.num_mac_vols; i++) {
            const MacIvoryVolumeInfo *vi = &extra.mac_vols[i];
            double vmib = (double)(vi->total_pages * (uint64_t)FEP_PAGE_BYTES) / (1024.0 * 1024.0);
            printf("    [%zu] part=%u (%s) hfs='%s' file='%s' [%s/%s%s] "
                   "%s %" PRIu64 " pages (%.2f MiB, %u ext%s, fep_dpn=0x%08X%s)\n",
                   i, vi->part_index, vi->part_type,
                   vi->hfs_vol_name, vi->file_name,
                   vi->finder_type[0] ? vi->finder_type : "raw",
                   vi->finder_creator[0] ? vi->finder_creator : "raw",
                   vi->is_hidden ? ", hidden" : "",
                   vi->is_big_endian ? "BE-LBAL" : "LE-LABL",
                   vi->total_pages, vmib,
                   vi->extent_count, (vi->extent_count == 1U) ? "" : "s",
                   vi->fep_dpn,
                   (vi->fep_dpn != 0U) ? " bootable" : "");
        }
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

static int ascii_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = toupper((unsigned char)*a);
        int cb = toupper((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return toupper((unsigned char)*a) - toupper((unsigned char)*b);
}

static void uppercase_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    size_t i = 0U;
    if (src) {
        for (; src[i] != '\0' && i + 1U < cap; i++) {
            dst[i] = (char)toupper((unsigned char)src[i]);
        }
    }
    dst[i] = '\0';
}

static bool fep_read_block_le(FILE *fp, uint32_t dpn, uint8_t blk[FEP_PAGE_BYTES]) {
    uint64_t off = (uint64_t)dpn * (uint64_t)FEP_PAGE_BYTES;
    if (emu_fseek64(fp, off, SEEK_SET) != 0) {
        return false;
    }
    return fread(blk, 1U, FEP_PAGE_BYTES, fp) == FEP_PAGE_BYTES;
}

/* Locate a named file's FEPF header DPN inside XL1200 FEPFS ROOT-DIRECTORY. */
static bool fep_find_file_hdr_dpn(FILE *fp, uint32_t total_pages, uint32_t root_hdr_dpn,
                                  const char *want_name, const char *want_type,
                                  uint32_t want_ver, uint32_t *out_hdr_dpn) {
    uint8_t root_blk[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, root_hdr_dpn, root_blk) || memcmp(root_blk, "FEPF", 4U) != 0) {
        return false;
    }

    uint32_t dir_exts = read_le32(root_blk + 50U * 4U);
    uint32_t max_fepp = (FEP_PAGE_WORDS - 51U) / 2U;
    if (dir_exts > max_fepp) {
        dir_exts = max_fepp;
    }

    bool found = false;
    uint32_t best_ver = 0U;
    uint32_t best_dpn = 0U;
    uint8_t fepd_blk[FEP_PAGE_BYTES];

    for (uint32_t k = 0U; k < dir_exts; k++) {
        uint32_t w0 = read_le32(root_blk + (51U + k * 2U) * 4U);
        bool indirect = ((w0 >> 24) & 1U) != 0U;
        uint32_t np = w0 & UINT32_C(0x00FFFFFF);
        uint32_t dpn0 = read_le32(root_blk + (52U + k * 2U) * 4U) & UINT32_C(0x0FFFFFFF);
        if (indirect || np == 0U) {
            continue;
        }
        for (uint32_t p = 0U; p < np; p++) {
            uint32_t pg = dpn0 + p;
            if (pg >= total_pages || !fep_read_block_le(fp, pg, fepd_blk) ||
                memcmp(fepd_blk, "FEPD", 4U) != 0) {
                continue;
            }
            uint32_t nent = read_le32(fepd_blk + 13U * 4U);
            uint32_t max_e = (FEP_PAGE_BYTES - 56U) / 44U;
            if (nent > max_e) {
                nent = max_e;
            }
            for (uint32_t e = 0U; e < nent; e++) {
                const uint8_t *raw = fepd_blk + 56U + (size_t)e * 44U;
                char ename[36], etype[8];
                copy_fep_str(ename, sizeof(ename), raw, 32U);
                copy_fep_str(etype, sizeof(etype), raw + 32U, 4U);
                uint32_t ever = read_le32(raw + 36U);
                uint32_t edpn = read_le32(raw + 40U);
                if (ascii_strcasecmp(ename, want_name) != 0) {
                    continue;
                }
                if (want_type && want_type[0] != '\0' && ascii_strcasecmp(etype, want_type) != 0) {
                    continue;
                }
                if (want_ver != 0U && ever != want_ver) {
                    continue;
                }
                if (!found || ever >= best_ver) {
                    found = true;
                    best_ver = ever;
                    best_dpn = edpn;
                }
            }
        }
    }

    if (found && out_hdr_dpn) {
        *out_hdr_dpn = best_dpn;
    }
    return found;
}

/*
 * Exact 6-byte Symbolics LispM <-> Unix text translation (si:*unix-translation-table*,
 * cross-checked against genera-original/sys.sct/nfs/nfs-common.lisp).
 * Symmetric involution; every other byte (including 0x1C/0x1D/0x18/0x19/0x06) passes verbatim.
 */
void fep_tools_translate_lispm_text(uint8_t *buf, size_t len) {
    if (!buf || len == 0U) {
        return;
    }
    for (size_t i = 0U; i < len; i++) {
        switch (buf[i]) {
            case 0x0AU: buf[i] = 0x8DU; break; /* LF  <-> Return (#\Return) */
            case 0x8DU: buf[i] = 0x0AU; break;
            case 0x09U: buf[i] = 0x89U; break; /* TAB <-> Tab    (#\Tab) */
            case 0x89U: buf[i] = 0x09U; break;
            case 0x08U: buf[i] = 0x88U; break; /* BS  <-> Backspace (#\Backspace) */
            case 0x88U: buf[i] = 0x08U; break;
            case 0x0CU: buf[i] = 0x8CU; break; /* FF  <-> Page   (#\Page) */
            case 0x8CU: buf[i] = 0x0CU; break;
            case 0x0DU: buf[i] = 0x8AU; break; /* CR  <-> Line   (#\Line) */
            case 0x8AU: buf[i] = 0x0DU; break;
            case 0x7FU: buf[i] = 0x87U; break; /* DEL <-> Rubout (#\Rubout) */
            case 0x87U: buf[i] = 0x7FU; break;
            default: break;
        }
    }
}

static bool fep_copy_extent_bytes(FILE *disk_fp, uint32_t total_pages,
                                  uint32_t ext_w0, uint32_t ext_dpn,
                                  FILE *out_fp, uint32_t *rem_bytes,
                                  bool translate_lispm_text) {
    bool indirect = ((ext_w0 >> 24) & 1U) != 0U;
    uint32_t np = ext_w0 & UINT32_C(0x00FFFFFF);
    uint8_t blk[FEP_PAGE_BYTES];

    if (indirect) {
        if (ext_dpn >= total_pages || !fep_read_block_le(disk_fp, ext_dpn, blk)) {
            return false;
        }
        uint32_t sub_entries = read_le32(blk + 5U * 4U);
        uint32_t max_sub = (FEP_PAGE_WORDS - 6U) / 2U;
        if (sub_entries > max_sub) {
            sub_entries = max_sub;
        }
        for (uint32_t i = 0U; i < sub_entries && *rem_bytes > 0U; i++) {
            uint32_t sw0 = read_le32(blk + (6U + i * 2U) * 4U);
            uint32_t sdpn = read_le32(blk + (7U + i * 2U) * 4U) & UINT32_C(0x0FFFFFFF);
            if (!fep_copy_extent_bytes(disk_fp, total_pages, sw0, sdpn, out_fp, rem_bytes,
                                       translate_lispm_text)) {
                return false;
            }
        }
        return true;
    }

    for (uint32_t p = 0U; p < np && *rem_bytes > 0U; p++) {
        uint32_t pg = ext_dpn + p;
        if (pg >= total_pages || !fep_read_block_le(disk_fp, pg, blk)) {
            return false;
        }
        uint32_t chunk = (*rem_bytes < FEP_PAGE_BYTES) ? *rem_bytes : FEP_PAGE_BYTES;
        if (translate_lispm_text) {
            fep_tools_translate_lispm_text(blk, chunk);
        }
        if (fwrite(blk, 1U, chunk, out_fp) != chunk) {
            return false;
        }
        *rem_bytes -= chunk;
    }
    return true;
}

IvoryStatus fep_tools_extract_file_ex(const char *disk_path, const char *fep_name,
                                      const char *fep_type_or_null, uint32_t version_or_zero,
                                      const char *out_host_path, bool translate_lispm_text,
                                      char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!disk_path || !fep_name || !out_host_path ||
        disk_path[0] == '\0' || fep_name[0] == '\0' || out_host_path[0] == '\0') {
        set_err(err, err_cap, "invalid --extract arguments");
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(disk_path, "rb");
    if (!fp) {
        set_err(err, err_cap, "cannot open disk '%s': %s", disk_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    uint8_t labl[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, 0U, labl) || memcmp(labl, "LABL", 4U) != 0) {
        set_err(err, err_cap, "'%s' is not an XL1200 little-endian FEPFS image", disk_path);
        fclose(fp);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t ncyl = read_le32(labl + 5U * 4U);
    uint32_t nhd = read_le32(labl + 6U * 4U);
    uint32_t nppt = read_le32(labl + 7U * 4U);
    uint64_t total_pages64 = (uint64_t)ncyl * (uint64_t)nhd * (uint64_t)nppt;
    uint32_t total_pages = (total_pages64 > UINT32_MAX) ? UINT32_MAX : (uint32_t)total_pages64;
    uint32_t root_hdr_dpn = read_le32(labl + 48U * 4U);

    uint32_t hdr_dpn = 0U;
    if (!fep_find_file_hdr_dpn(fp, total_pages, root_hdr_dpn, fep_name,
                               fep_type_or_null, version_or_zero, &hdr_dpn)) {
        set_err(err, err_cap, "file '%s' not found in FEPFS root directory of '%s'", fep_name, disk_path);
        fclose(fp);
        return IVORY_ERR_IO;
    }

    uint8_t fhdr[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, hdr_dpn, fhdr) || memcmp(fhdr, "FEPF", 4U) != 0) {
        set_err(err, err_cap, "invalid FEPF header at dpn %u", hdr_dpn);
        fclose(fp);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t byte_len = read_le32(fhdr + 48U * 4U);
    uint32_t nent = read_le32(fhdr + 50U * 4U);
    uint32_t max_fepp = (FEP_PAGE_WORDS - 51U) / 2U;
    if (nent > max_fepp) {
        nent = max_fepp;
    }

    FILE *out = fopen(out_host_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create output '%s': %s", out_host_path, strerror(errno));
        fclose(fp);
        return IVORY_ERR_IO;
    }

    uint32_t rem = byte_len;
    for (uint32_t i = 0U; i < nent && rem > 0U; i++) {
        uint32_t w0 = read_le32(fhdr + (51U + i * 2U) * 4U);
        uint32_t dpn = read_le32(fhdr + (52U + i * 2U) * 4U) & UINT32_C(0x0FFFFFFF);
        if (!fep_copy_extent_bytes(fp, total_pages, w0, dpn, out, &rem, translate_lispm_text)) {
            set_err(err, err_cap, "failed extracting extent %u of '%s'", i, fep_name);
            fclose(out);
            fclose(fp);
            return IVORY_ERR_IO;
        }
    }

    fclose(out);
    fclose(fp);
    return IVORY_OK;
}

IvoryStatus fep_tools_extract_file(const char *disk_path, const char *fep_name,
                                   const char *fep_type_or_null, uint32_t version_or_zero,
                                   const char *out_host_path, char *err, size_t err_cap) {
    return fep_tools_extract_file_ex(disk_path, fep_name, fep_type_or_null, version_or_zero,
                                     out_host_path, false, err, err_cap);
}

static bool fep_alloc_contiguous_pages(FILE *fp, uint32_t total_pages,
                                       const uint8_t free_hdr[FEP_PAGE_BYTES],
                                       uint32_t need_pages, uint32_t *out_start_dpn) {
    uint32_t nent = read_le32(free_hdr + 50U * 4U);
    if (nent == 0U || need_pages == 0U) {
        return false;
    }
    uint32_t fp_npages = read_le32(free_hdr + 51U * 4U) & UINT32_C(0x00FFFFFF);
    uint32_t fp_dpn = read_le32(free_hdr + 52U * 4U) & UINT32_C(0x0FFFFFFF);

    /* Scan FREE-PAGES bitmap for a contiguous run of `need_pages` zero bits */
    uint32_t run_start = 0U;
    uint32_t run_len = 0U;
    uint8_t blk[FEP_PAGE_BYTES];

    for (uint32_t b = 0U; b < fp_npages; b++) {
        if (!fep_read_block_le(fp, fp_dpn + b, blk)) {
            return false;
        }
        uint32_t blk_base = b * FEP_BITS_PER_BLOCK;
        for (uint32_t w = 0U; w < FEP_PAGE_WORDS; w++) {
            uint32_t mask = read_le32(blk + (size_t)w * 4U);
            if (mask == UINT32_MAX) {
                run_len = 0U;
                continue;
            }
            for (uint32_t bit = 0U; bit < 32U; bit++) {
                uint32_t dpn = blk_base + w * 32U + bit;
                if (dpn >= total_pages) {
                    return false;
                }
                if ((mask & (UINT32_C(1) << bit)) == 0U) {
                    if (run_len == 0U) {
                        run_start = dpn;
                    }
                    run_len++;
                    if (run_len == need_pages) {
                        /* Mark [run_start, run_start + need_pages) allocated (=1) */
                        uint32_t cur = run_start;
                        uint32_t left = need_pages;
                        while (left > 0U) {
                            uint32_t tb = cur / FEP_BITS_PER_BLOCK;
                            uint32_t boff = cur % FEP_BITS_PER_BLOCK;
                            uint8_t wblk[FEP_PAGE_BYTES];
                            if (!fep_read_block_le(fp, fp_dpn + tb, wblk)) {
                                return false;
                            }
                            while (left > 0U && boff < FEP_BITS_PER_BLOCK) {
                                uint32_t wi = boff / 32U;
                                uint32_t bi = boff % 32U;
                                uint32_t val = read_le32(wblk + (size_t)wi * 4U);
                                val |= (UINT32_C(1) << bi);
                                write_le32(wblk + (size_t)wi * 4U, val);
                                boff++;
                                cur++;
                                left--;
                            }
                            if (!write_block_at(fp, fp_dpn + tb, wblk)) {
                                return false;
                            }
                        }
                        *out_start_dpn = run_start;
                        return true;
                    }
                } else {
                    run_len = 0U;
                }
            }
        }
    }
    return false;
}

IvoryStatus fep_tools_inject_file_ex(const char *disk_path, const char *host_file_path,
                                     const char *fep_name, const char *fep_type, uint32_t version,
                                     bool translate_lispm_text,
                                     char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!disk_path || !host_file_path || !fep_name || !fep_type ||
        disk_path[0] == '\0' || host_file_path[0] == '\0' ||
        fep_name[0] == '\0' || fep_type[0] == '\0') {
        set_err(err, err_cap, "invalid --inject arguments");
        return IVORY_ERR_INVALID_ARG;
    }

    char up_name[36], up_type[8];
    uppercase_copy(up_name, sizeof(up_name), fep_name);
    uppercase_copy(up_type, sizeof(up_type), fep_type);
    if (version == 0U) {
        version = 1U;
    }

    /* Read host payload */
    FILE *in = fopen(host_file_path, "rb");
    if (!in) {
        set_err(err, err_cap, "cannot open host file '%s': %s", host_file_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    if (emu_fseek64(in, 0U, SEEK_END) != 0) {
        set_err(err, err_cap, "cannot seek '%s'", host_file_path);
        fclose(in);
        return IVORY_ERR_IO;
    }
    int64_t hsz = emu_ftell64(in);
    if (hsz < 0 || (uint64_t)hsz > UINT32_C(0x10000000)) {
        set_err(err, err_cap, "host file '%s' has unsupported size", host_file_path);
        fclose(in);
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t byte_len = (uint32_t)hsz;
    uint32_t data_pages = (byte_len == 0U) ? 1U : ((byte_len + FEP_PAGE_BYTES - 1U) / FEP_PAGE_BYTES);
    uint8_t *payload = (uint8_t *)calloc((size_t)data_pages, FEP_PAGE_BYTES);
    if (!payload) {
        set_err(err, err_cap, "out of memory allocating %u bytes", data_pages * FEP_PAGE_BYTES);
        fclose(in);
        return IVORY_ERR_OOM;
    }
    if (byte_len > 0U) {
        if (emu_fseek64(in, 0U, SEEK_SET) != 0 || fread(payload, 1U, byte_len, in) != byte_len) {
            set_err(err, err_cap, "failed reading host file '%s'", host_file_path);
            free(payload);
            fclose(in);
            return IVORY_ERR_IO;
        }
        if (translate_lispm_text) {
            fep_tools_translate_lispm_text(payload, byte_len);
        }
    }
    fclose(in);

    FILE *fp = fopen(disk_path, "r+b");
    if (!fp) {
        set_err(err, err_cap, "cannot open disk '%s' read/write: %s", disk_path, strerror(errno));
        free(payload);
        return IVORY_ERR_IO;
    }

    uint8_t labl[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, 0U, labl) || memcmp(labl, "LABL", 4U) != 0) {
        set_err(err, err_cap, "'%s' is not an XL1200 little-endian FEPFS image", disk_path);
        fclose(fp);
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t ncyl = read_le32(labl + 5U * 4U);
    uint32_t nhd = read_le32(labl + 6U * 4U);
    uint32_t nppt = read_le32(labl + 7U * 4U);
    uint64_t total_pages64 = (uint64_t)ncyl * (uint64_t)nhd * (uint64_t)nppt;
    uint32_t total_pages = (total_pages64 > UINT32_MAX) ? UINT32_MAX : (uint32_t)total_pages64;
    uint32_t root_hdr_dpn = read_le32(labl + 48U * 4U);

    uint32_t free_hdr_dpn = 0U;
    if (!fep_find_file_hdr_dpn(fp, total_pages, root_hdr_dpn, "FREE-PAGES", "FEP", 0U, &free_hdr_dpn)) {
        set_err(err, err_cap, "FREE-PAGES.FEP not found in '%s'", disk_path);
        fclose(fp);
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint8_t free_hdr[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, free_hdr_dpn, free_hdr) || memcmp(free_hdr, "FEPF", 4U) != 0) {
        set_err(err, err_cap, "invalid FREE-PAGES header in '%s'", disk_path);
        fclose(fp);
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Allocate 1 FEPF header page + data_pages contiguous payload pages */
    uint32_t alloc_dpn = 0U;
    if (!fep_alloc_contiguous_pages(fp, total_pages, free_hdr, 1U + data_pages, &alloc_dpn)) {
        set_err(err, err_cap, "not enough contiguous free space (%u pages) in '%s'",
                1U + data_pages, disk_path);
        fclose(fp);
        free(payload);
        return IVORY_ERR_IO;
    }
    uint32_t file_hdr_dpn = alloc_dpn;
    uint32_t file_data_dpn = alloc_dpn + 1U;

    /* Write payload data pages */
    for (uint32_t p = 0U; p < data_pages; p++) {
        if (!write_block_at(fp, file_data_dpn + p, payload + (size_t)p * FEP_PAGE_BYTES)) {
            set_err(err, err_cap, "failed writing data page %u to '%s'", file_data_dpn + p, disk_path);
            fclose(fp);
            free(payload);
            return IVORY_ERR_IO;
        }
    }
    free(payload);

    /* Write FEPF file header */
    uint32_t now_ut = fep_universal_time();
    uint8_t fhdr[FEP_PAGE_BYTES];
    build_fepf_header(fhdr, up_name, up_type, "Injected by ivory-fep-convert",
                      100U, now_ut, true, file_data_dpn, data_pages, false);
    write_le32(fhdr + 5U * 4U, root_hdr_dpn); /* owning_directory */
    write_le32(fhdr + 6U * 4U, version);      /* version */
    write_le32(fhdr + 48U * 4U, byte_len);    /* exact byte_length */
    write_le32(fhdr + 49U * 4U, 0U);          /* normal writable file */
    if (!write_block_at(fp, file_hdr_dpn, fhdr)) {
        set_err(err, err_cap, "failed writing FEPF header at dpn %u", file_hdr_dpn);
        fclose(fp);
        return IVORY_ERR_IO;
    }

    /* Insert entry into ROOT-DIRECTORY (update existing matching entry or append to free FEPD slot) */
    uint8_t root_blk[FEP_PAGE_BYTES];
    if (!fep_read_block_le(fp, root_hdr_dpn, root_blk) || memcmp(root_blk, "FEPF", 4U) != 0) {
        set_err(err, err_cap, "invalid ROOT-DIRECTORY header in '%s'", disk_path);
        fclose(fp);
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t dir_exts = read_le32(root_blk + 50U * 4U);
    uint32_t max_fepp = (FEP_PAGE_WORDS - 51U) / 2U;
    if (dir_exts > max_fepp) {
        dir_exts = max_fepp;
    }
    uint32_t max_e = (FEP_PAGE_BYTES - 56U) / 44U;
    bool inserted = false;
    uint32_t fepd_page_count = 0U;

    for (uint32_t k = 0U; k < dir_exts && !inserted; k++) {
        uint32_t w0 = read_le32(root_blk + (51U + k * 2U) * 4U);
        bool indirect = ((w0 >> 24) & 1U) != 0U;
        uint32_t np = w0 & UINT32_C(0x00FFFFFF);
        uint32_t dpn0 = read_le32(root_blk + (52U + k * 2U) * 4U) & UINT32_C(0x0FFFFFFF);
        if (indirect || np == 0U) {
            continue;
        }
        for (uint32_t p = 0U; p < np && !inserted; p++) {
            uint32_t pg = dpn0 + p;
            uint8_t fepd[FEP_PAGE_BYTES];
            if (pg >= total_pages || !fep_read_block_le(fp, pg, fepd) ||
                memcmp(fepd, "FEPD", 4U) != 0) {
                continue;
            }
            fepd_page_count++;
            uint32_t nent = read_le32(fepd + 13U * 4U);
            /* Replace if exact (name, type, version) already exists */
            for (uint32_t e = 0U; e < nent && e < max_e; e++) {
                uint8_t *raw = fepd + 56U + (size_t)e * 44U;
                char ename[36], etype[8];
                copy_fep_str(ename, sizeof(ename), raw, 32U);
                copy_fep_str(etype, sizeof(etype), raw + 32U, 4U);
                uint32_t ever = read_le32(raw + 36U);
                if (ascii_strcasecmp(ename, up_name) == 0 &&
                    ascii_strcasecmp(etype, up_type) == 0 &&
                    ever == version) {
                    write_fepd_entry(fepd, e, up_name, up_type, version, file_hdr_dpn);
                    write_le32(fepd + 3U * 4U, now_ut);
                    if (!write_block_at(fp, pg, fepd)) {
                        set_err(err, err_cap, "failed updating FEPD block %u", pg);
                        fclose(fp);
                        return IVORY_ERR_IO;
                    }
                    inserted = true;
                    break;
                }
            }
            if (!inserted && nent < max_e) {
                write_fepd_entry(fepd, nent, up_name, up_type, version, file_hdr_dpn);
                write_le32(fepd + 13U * 4U, nent + 1U);
                write_le32(fepd + 3U * 4U, now_ut);
                if (!write_block_at(fp, pg, fepd)) {
                    set_err(err, err_cap, "failed writing FEPD block %u", pg);
                    fclose(fp);
                    return IVORY_ERR_IO;
                }
                inserted = true;
            }
        }
    }

    if (!inserted) {
        /* Allocate a new FEPD block and append an extent to ROOT-DIRECTORY */
        uint32_t new_fepd_dpn = 0U;
        if (dir_exts >= max_fepp ||
            !fep_alloc_contiguous_pages(fp, total_pages, free_hdr, 1U, &new_fepd_dpn)) {
            set_err(err, err_cap, "ROOT-DIRECTORY full and cannot allocate new FEPD page");
            fclose(fp);
            return IVORY_ERR_IO;
        }
        uint8_t fepd[FEP_PAGE_BYTES];
        memset(fepd, 0, sizeof(fepd));
        memcpy(fepd + 0U * 4U, "FEPD", 4U);
        write_le32(fepd + 1U * 4U, 1U);
        write_le32(fepd + 2U * 4U, 1U);
        write_le32(fepd + 3U * 4U, now_ut);
        write_le32(fepd + 5U * 4U, fepd_page_count);
        write_le32(fepd + 13U * 4U, 1U);
        write_fepd_entry(fepd, 0U, up_name, up_type, version, file_hdr_dpn);
        if (!write_block_at(fp, new_fepd_dpn, fepd)) {
            set_err(err, err_cap, "failed writing new FEPD block %u", new_fepd_dpn);
            fclose(fp);
            return IVORY_ERR_IO;
        }
        write_le32(root_blk + (51U + dir_exts * 2U) * 4U, 1U);
        write_le32(root_blk + (52U + dir_exts * 2U) * 4U, new_fepd_dpn);
        write_le32(root_blk + 50U * 4U, dir_exts + 1U);
        write_le32(root_blk + 48U * 4U, read_le32(root_blk + 48U * 4U) + FEP_PAGE_BYTES);
        if (!write_block_at(fp, root_hdr_dpn, root_blk)) {
            set_err(err, err_cap, "failed updating ROOT-DIRECTORY header %u", root_hdr_dpn);
            fclose(fp);
            return IVORY_ERR_IO;
        }
    }

    fclose(fp);
    return IVORY_OK;
}

IvoryStatus fep_tools_inject_file(const char *disk_path, const char *host_file_path,
                                  const char *fep_name, const char *fep_type, uint32_t version,
                                  char *err, size_t err_cap) {
    return fep_tools_inject_file_ex(disk_path, host_file_path, fep_name, fep_type, version,
                                    false, err, err_cap);
}

/* =========================================================================
 * Genera Release 7/8 Distribution .TAPE Builder & SIMH .tap Wrapper
 *
 * Format cross-checked against:
 *   - genera-original/sys.sct/distribution/embedded-length-stream.lisp
 *   - genera-original/sys.sct/distribution/tape-interface.lisp
 *   - genera-original/sys.sct/distribution/distribution.lisp
 *   - genera-original/sys.sct/distribution/restore-specifiers.lisp
 *   - genera-original/sys.sct/io/file-user-util.lisp (stream-copy-8-to-16/16-to-8)
 * ========================================================================= */

#define EL_MAX_BLOK_BYTES      4096U
#define SIMH_WRAP_DEFAULT_REC  8192U
#define SIMH_WRAP_MIN_REC      512U
#define SIMH_WRAP_MAX_REC      65536U

typedef enum DistFileMode {
    DIST_MODE_TEXT  = 0,
    DIST_MODE_BIN8  = 1,
    DIST_MODE_BIN16 = 2
} DistFileMode;

typedef struct DistManifestEntry {
    char        *logical_path;
    char        *host_path;
    char        *system_name; /* Normalized uppercase SCT system symbol name (no leading ':') */
    DistFileMode mode;
    uint64_t     file_bytes;
    uint64_t     mtime_ut;
} DistManifestEntry;

typedef struct DistByteBuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} DistByteBuf;

static void dist_buf_free(DistByteBuf *b) {
    if (b) {
        free(b->data);
        b->data = NULL;
        b->len = 0U;
        b->cap = 0U;
    }
}

static bool dist_buf_reserve(DistByteBuf *b, size_t extra) {
    if (extra > SIZE_MAX - b->len) {
        return false;
    }
    size_t need = b->len + extra;
    if (need <= b->cap) {
        return true;
    }
    size_t ncap = (b->cap == 0U) ? 256U : b->cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    uint8_t *nd = (uint8_t *)realloc(b->data, ncap);
    if (!nd) {
        return false;
    }
    b->data = nd;
    b->cap = ncap;
    return true;
}

static bool dist_buf_append(DistByteBuf *b, const void *src, size_t n) {
    if (n == 0U) {
        return true;
    }
    if (!dist_buf_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return true;
}

static bool dist_buf_append_cstr(DistByteBuf *b, const char *s) {
    return s ? dist_buf_append(b, s, strlen(s)) : true;
}

static bool dist_buf_append_char(DistByteBuf *b, char c) {
    return dist_buf_append(b, &c, 1U);
}

static bool dist_buf_append_fmt(DistByteBuf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0U, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return false;
    }
    size_t ulen = (size_t)need;
    if (!dist_buf_reserve(b, ulen + 1U)) {
        va_end(ap2);
        return false;
    }
    (void)vsnprintf((char *)(b->data + b->len), ulen + 1U, fmt, ap2);
    va_end(ap2);
    b->len += ulen;
    return true;
}

static bool dist_buf_append_lisp_string(DistByteBuf *b, const char *s) {
    if (!dist_buf_append_char(b, '"')) {
        return false;
    }
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            if (*p == '"' || *p == '\\') {
                if (!dist_buf_append_char(b, '\\')) {
                    return false;
                }
            }
            if (!dist_buf_append_char(b, *p)) {
                return false;
            }
        }
    }
    return dist_buf_append_char(b, '"');
}

static bool dist_symbol_needs_bars(const char *sym) {
    if (!sym || sym[0] == '\0') {
        return true;
    }
    bool has_non_num = false;
    for (const char *p = sym; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        bool is_upper = (c >= 'A' && c <= 'Z');
        bool is_digit = (c >= '0' && c <= '9');
        bool is_punct = (c == '-' || c == '_' || c == '+' || c == '*' || c == '/' ||
                         c == '$' || c == '%' || c == '&' || c == '<' || c == '=' ||
                         c == '>' || c == '?' || c == '!' || c == '~');
        if (!is_upper && !is_digit && !is_punct) {
            return true;
        }
        if (!is_digit && c != '+' && c != '-') {
            has_non_num = true;
        }
    }
    return !has_non_num;
}

static bool dist_buf_append_lisp_symbol(DistByteBuf *b, const char *sym) {
    if (!dist_symbol_needs_bars(sym)) {
        return dist_buf_append_cstr(b, sym);
    }
    if (!dist_buf_append_char(b, '|')) {
        return false;
    }
    if (sym) {
        for (const char *p = sym; *p != '\0'; p++) {
            if (*p == '|' || *p == '\\') {
                if (!dist_buf_append_char(b, '\\')) {
                    return false;
                }
            }
            if (!dist_buf_append_char(b, *p)) {
                return false;
            }
        }
    }
    return dist_buf_append_char(b, '|');
}

static char *dist_strdup_trim(const char *s, size_t len, bool trim_spaces) {
    size_t start = 0U;
    size_t end = len;
    if (trim_spaces) {
        while (start < end && (s[start] == ' ' || s[start] == '\t')) {
            start++;
        }
        while (end > start && (s[end - 1U] == ' ' || s[end - 1U] == '\t')) {
            end--;
        }
    }
    size_t out_len = end - start;
    char *copy = (char *)malloc(out_len + 1U);
    if (!copy) {
        return NULL;
    }
    if (out_len > 0U) {
        memcpy(copy, s + start, out_len);
    }
    copy[out_len] = '\0';
    return copy;
}

static char *dist_normalize_system_name(const char *s, size_t len) {
    char *raw = dist_strdup_trim(s, len, true);
    if (!raw) {
        return NULL;
    }
    const char *src = raw;
    if (*src == ':') {
        src++;
    }
    size_t n = strlen(src);
    char *norm = (char *)malloc(n + 1U);
    if (!norm) {
        free(raw);
        return NULL;
    }
    for (size_t i = 0U; i < n; i++) {
        unsigned char c = (unsigned char)src[i];
        norm[i] = (c == ' ') ? '-' : (char)toupper(c);
    }
    norm[n] = '\0';
    free(raw);
    return norm;
}

static void dist_manifest_free(DistManifestEntry *entries, size_t count) {
    if (!entries) {
        return;
    }
    for (size_t i = 0U; i < count; i++) {
        free(entries[i].logical_path);
        free(entries[i].host_path);
        free(entries[i].system_name);
    }
    free(entries);
}

static bool dist_read_line(FILE *fp, DistByteBuf *line, bool *out_eof) {
    line->len = 0U;
    *out_eof = false;
    int ch = 0;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\n') {
            break;
        }
        if (!dist_buf_append_char(line, (char)ch)) {
            return false;
        }
    }
    if (ch == EOF && line->len == 0U) {
        *out_eof = true;
        return !ferror(fp);
    }
    if (line->len > 0U && line->data[line->len - 1U] == '\r') {
        line->len--;
    }
    return dist_buf_append_char(line, '\0');
}

static IvoryStatus parse_dist_manifest(const char *manifest_path, uint64_t fallback_ut,
                                       DistManifestEntry **out_entries, size_t *out_count,
                                       char *err, size_t err_cap) {
    *out_entries = NULL;
    *out_count = 0U;

    FILE *fp = fopen(manifest_path, "rb");
    if (!fp) {
        set_err(err, err_cap, "cannot open manifest '%s': %s", manifest_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    DistManifestEntry *entries = NULL;
    size_t count = 0U;
    size_t cap = 0U;
    DistByteBuf line;
    memset(&line, 0, sizeof(line));
    uint64_t line_no = 0U;
    IvoryStatus st = IVORY_OK;

    for (;;) {
        bool at_eof = false;
        if (!dist_read_line(fp, &line, &at_eof)) {
            set_err(err, err_cap, "failed reading manifest '%s'", manifest_path);
            st = IVORY_ERR_IO;
            break;
        }
        if (at_eof) {
            break;
        }
        line_no++;
        const char *s = (const char *)line.data;
        const char *p = s;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '#') {
            continue;
        }

        const char *t1 = strchr(s, '\t');
        const char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        const char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
        if (!t1 || !t2 || !t3 || strchr(t3 + 1, '\t') != NULL) {
            set_err(err, err_cap,
                    "manifest '%s':%" PRIu64 ": expected 4 tab-separated columns "
                    "(<logical_path>\\t<host_path>\\t<mode>\\t<system_name>)",
                    manifest_path, line_no);
            st = IVORY_ERR_INVALID_ARG;
            break;
        }

        char *logical_path = dist_strdup_trim(s, (size_t)(t1 - s), true);
        char *host_path = dist_strdup_trim(t1 + 1, (size_t)(t2 - (t1 + 1)), false);
        char *mode_str = dist_strdup_trim(t2 + 1, (size_t)(t3 - (t2 + 1)), true);
        char *system_name = dist_normalize_system_name(t3 + 1, strlen(t3 + 1));

        if (!logical_path || !host_path || !mode_str || !system_name) {
            free(logical_path);
            free(host_path);
            free(mode_str);
            free(system_name);
            set_err(err, err_cap, "out of memory parsing manifest '%s'", manifest_path);
            st = IVORY_ERR_OOM;
            break;
        }

        DistFileMode mode = DIST_MODE_TEXT;
        bool mode_ok = true;
        if (ascii_strcasecmp(mode_str, "text") == 0) {
            mode = DIST_MODE_TEXT;
        } else if (ascii_strcasecmp(mode_str, "bin") == 0 ||
                   ascii_strcasecmp(mode_str, "bin8") == 0) {
            mode = DIST_MODE_BIN8;
        } else if (ascii_strcasecmp(mode_str, "bin16") == 0) {
            mode = DIST_MODE_BIN16;
        } else {
            mode_ok = false;
        }
        free(mode_str);

        if (logical_path[0] == '\0' || host_path[0] == '\0' || system_name[0] == '\0' || !mode_ok) {
            set_err(err, err_cap,
                    "manifest '%s':%" PRIu64 ": invalid column value (mode must be text|bin|bin8|bin16)",
                    manifest_path, line_no);
            free(logical_path);
            free(host_path);
            free(system_name);
            st = IVORY_ERR_INVALID_ARG;
            break;
        }

        /* Probe host file upfront for exact size & mtime */
        FILE *hfp = fopen(host_path, "rb");
        if (!hfp) {
            set_err(err, err_cap, "manifest '%s':%" PRIu64 ": cannot open host file '%s': %s",
                    manifest_path, line_no, host_path, strerror(errno));
            free(logical_path);
            free(host_path);
            free(system_name);
            st = IVORY_ERR_IO;
            break;
        }
        if (emu_fseek64(hfp, 0U, SEEK_END) != 0) {
            set_err(err, err_cap, "manifest '%s':%" PRIu64 ": cannot seek host file '%s'",
                    manifest_path, line_no, host_path);
            fclose(hfp);
            free(logical_path);
            free(host_path);
            free(system_name);
            st = IVORY_ERR_IO;
            break;
        }
        int64_t hsz = emu_ftell64(hfp);
        fclose(hfp);
        if (hsz < 0) {
            set_err(err, err_cap, "manifest '%s':%" PRIu64 ": cannot determine size of '%s'",
                    manifest_path, line_no, host_path);
            free(logical_path);
            free(host_path);
            free(system_name);
            st = IVORY_ERR_IO;
            break;
        }
        uint64_t file_bytes = (uint64_t)hsz;
        if (mode == DIST_MODE_BIN16 && (file_bytes % 2U) != 0U) {
            set_err(err, err_cap,
                    "manifest '%s':%" PRIu64 ": bin16 file '%s' has odd byte size (%" PRIu64 ")",
                    manifest_path, line_no, host_path, file_bytes);
            free(logical_path);
            free(host_path);
            free(system_name);
            st = IVORY_ERR_BAD_FORMAT;
            break;
        }

        if (count >= cap) {
            size_t ncap = (cap == 0U) ? 32U : (cap * 2U);
            DistManifestEntry *ne =
                (DistManifestEntry *)realloc(entries, ncap * sizeof(DistManifestEntry));
            if (!ne) {
                free(logical_path);
                free(host_path);
                free(system_name);
                set_err(err, err_cap, "out of memory growing manifest table");
                st = IVORY_ERR_OOM;
                break;
            }
            entries = ne;
            cap = ncap;
        }
        entries[count].logical_path = logical_path;
        entries[count].host_path = host_path;
        entries[count].system_name = system_name;
        entries[count].mode = mode;
        entries[count].file_bytes = file_bytes;
        entries[count].mtime_ut = fep_file_universal_mtime(host_path, fallback_ut);
        count++;
    }

    dist_buf_free(&line);
    fclose(fp);

    if (st != IVORY_OK) {
        dist_manifest_free(entries, count);
        return st;
    }
    if (count == 0U) {
        dist_manifest_free(entries, count);
        set_err(err, err_cap, "manifest '%s' contains no file entries", manifest_path);
        return IVORY_ERR_INVALID_ARG;
    }

    *out_entries = entries;
    *out_count = count;
    return IVORY_OK;
}

static bool el_write_file_header(FILE *out, const char *prefix, const char *name) {
    const uint8_t cr = 0x8DU;
    if (fwrite("FILE ", 1U, 5U, out) != 5U) {
        return false;
    }
    if (prefix && prefix[0] != '\0') {
        size_t plen = strlen(prefix);
        if (fwrite(prefix, 1U, plen, out) != plen) {
            return false;
        }
    }
    if (name && name[0] != '\0') {
        size_t nlen = strlen(name);
        if (fwrite(name, 1U, nlen, out) != nlen) {
            return false;
        }
    }
    return fwrite(&cr, 1U, 1U, out) == 1U;
}

static bool el_write_blok(FILE *out, const uint8_t *data, size_t len) {
    size_t off = 0U;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > EL_MAX_BLOK_BYTES) {
            chunk = EL_MAX_BLOK_BYTES;
        }
        char hdr[17];
        int n = snprintf(hdr, sizeof(hdr), "BLOK%012" PRIu32, (uint32_t)chunk);
        if (n != 16) {
            return false;
        }
        if (fwrite(hdr, 1U, 16U, out) != 16U ||
            fwrite(data + off, 1U, chunk, out) != chunk) {
            return false;
        }
        off += chunk;
    }
    return true;
}

static bool el_write_eof(FILE *out) {
    return fwrite("EOF ", 1U, 4U, out) == 4U;
}

static bool el_write_eov(FILE *out) {
    return fwrite("EOV ", 1U, 4U, out) == 4U;
}

IvoryStatus fep_tools_create_dist_tape(const char *manifest_path, const char *out_tape_path,
                                       const char *title_or_null,
                                       char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!manifest_path || manifest_path[0] == '\0' ||
        !out_tape_path || out_tape_path[0] == '\0') {
        set_err(err, err_cap, "invalid --create-dist-tape arguments");
        return IVORY_ERR_INVALID_ARG;
    }

    uint64_t dump_ut = fep_universal_time64();
    DistManifestEntry *entries = NULL;
    size_t count = 0U;
    IvoryStatus st = parse_dist_manifest(manifest_path, dump_ut, &entries, &count, err, err_cap);
    if (st != IVORY_OK) {
        return st;
    }

    const char *title = (title_or_null && title_or_null[0] != '\0')
                            ? title_or_null
                            : "Distribution tape";

    /* Collect unique systems in manifest appearance order */
    const char **unique_sys = (const char **)malloc(count * sizeof(const char *));
    if (!unique_sys) {
        dist_manifest_free(entries, count);
        set_err(err, err_cap, "out of memory allocating system list");
        return IVORY_ERR_OOM;
    }
    size_t num_sys = 0U;
    for (size_t i = 0U; i < count; i++) {
        bool seen = false;
        for (size_t j = 0U; j < num_sys; j++) {
            if (strcmp(unique_sys[j], entries[i].system_name) == 0) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            unique_sys[num_sys++] = entries[i].system_name;
        }
    }

    /* Build 3-element directory s-expression matching make-directory-string-for-tape
     * (distribution.lisp:573-610) and restore-specifiers.lisp:51-76,130-199. */
    DistByteBuf dir_buf;
    memset(&dir_buf, 0, sizeof(dir_buf));
    bool dir_ok =
        dist_buf_append_cstr(&dir_buf,
            ";;; -*- Mode: LISP; Base: 10; Syntax: Zetalisp -*-\n\n"
            ";;; Distribution tape generated by ivory-fep-convert\n"
            "(\n"
            " ;;; Files on this tape:\n\n"
            " (");
    for (size_t i = 0U; dir_ok && i < count; i++) {
        if (i > 0U) {
            dir_ok = dist_buf_append_cstr(&dir_buf, "\n  ");
        }
        if (dir_ok) {
            dir_ok = dist_buf_append_lisp_string(&dir_buf, entries[i].logical_path);
        }
    }
    if (dir_ok) {
        dir_ok = dist_buf_append_cstr(&dir_buf,
            ")\n\n"
            " ;;; Systems and their journal-directories on this tape:\n\n"
            " (");
    }
    for (size_t i = 0U; dir_ok && i < num_sys; i++) {
        if (i > 0U) {
            dir_ok = dist_buf_append_cstr(&dir_buf, "\n  ");
        }
        if (dir_ok) {
            dir_ok = dist_buf_append_char(&dir_buf, '(') &&
                     dist_buf_append_lisp_symbol(&dir_buf, unique_sys[i]) &&
                     dist_buf_append_cstr(&dir_buf, " NIL NIL)");
        }
    }
    if (dir_ok) {
        dir_ok = dist_buf_append_cstr(&dir_buf,
            ")\n\n"
            " ;;; Files on this tape, with parent system for each:\n\n"
            " (");
    }
    for (size_t i = 0U; dir_ok && i < count; i++) {
        if (i > 0U) {
            dir_ok = dist_buf_append_cstr(&dir_buf, "\n  ");
        }
        if (dir_ok) {
            dir_ok = dist_buf_append_char(&dir_buf, '(') &&
                     dist_buf_append_lisp_string(&dir_buf, entries[i].logical_path) &&
                     dist_buf_append_cstr(&dir_buf, " :") &&
                     dist_buf_append_lisp_symbol(&dir_buf, entries[i].system_name) &&
                     dist_buf_append_char(&dir_buf, ')');
        }
    }
    if (dir_ok) {
        dir_ok = dist_buf_append_cstr(&dir_buf, "))");
    }
    free(unique_sys);
    if (!dir_ok) {
        dist_buf_free(&dir_buf);
        dist_manifest_free(entries, count);
        set_err(err, err_cap, "out of memory building tape directory");
        return IVORY_ERR_OOM;
    }

    FILE *out = fopen(out_tape_path, "wb");
    if (!out) {
        set_err(err, err_cap, "cannot create tape '%s': %s", out_tape_path, strerror(errno));
        dist_buf_free(&dir_buf);
        dist_manifest_free(entries, count);
        return IVORY_ERR_IO;
    }

    /* 1. Embedded-length stream v1 sentinel */
    static const uint8_t sentinel[] =
        "EMBEDDED-LENGTH-STREAM VERSION 1\x8d" "END\x8d";
    if (fwrite(sentinel, 1U, sizeof(sentinel) - 1U, out) != sizeof(sentinel) - 1U) {
        set_err(err, err_cap, "failed writing sentinel to '%s': %s", out_tape_path, strerror(errno));
        goto fail_io;
    }

    /* 2. Directory file: FILE Files on this tape\x8d */
    fep_tools_translate_lispm_text(dir_buf.data, dir_buf.len);
    if (!el_write_file_header(out, NULL, "Files on this tape") ||
        !el_write_blok(out, dir_buf.data, dir_buf.len) ||
        !el_write_eof(out)) {
        set_err(err, err_cap, "failed writing directory to '%s': %s", out_tape_path, strerror(errno));
        goto fail_io;
    }
    dist_buf_free(&dir_buf);

    /* 3. Per-file ATTRIBUTES-File + File pairs */
    DistByteBuf attr_buf;
    memset(&attr_buf, 0, sizeof(attr_buf));
    uint8_t chunk_buf[EL_MAX_BLOK_BYTES];

    for (size_t i = 0U; i < count; i++) {
        const DistManifestEntry *e = &entries[i];
        const char *elem_type = "CHARACTER";
        uint64_t len_in_bytes = e->file_bytes;
        if (e->mode == DIST_MODE_BIN8) {
            elem_type = "(LISP:UNSIGNED-BYTE 8)";
            len_in_bytes = e->file_bytes;
        } else if (e->mode == DIST_MODE_BIN16) {
            elem_type = "(LISP:UNSIGNED-BYTE 16)";
            len_in_bytes = e->file_bytes / 2U;
        }

        attr_buf.len = 0U;
        bool aok =
            dist_buf_append_fmt(&attr_buf,
                "\n#S(DIS:FILE-ATTRIBUTE-INFO-V-1 "
                ":OVERHEAD-ATTRIBUTES (:USER-ID \"ivory-fep-convert\" :DUMP-TIME %" PRIu64 ") "
                ":FILE-WRITER-ATTRIBUTES (:REEL-TITLE ",
                dump_ut) &&
            dist_buf_append_lisp_string(&attr_buf, title) &&
            dist_buf_append_cstr(&attr_buf, " :ORIGINAL-PATHNAME #P") &&
            dist_buf_append_lisp_string(&attr_buf, e->logical_path) &&
            dist_buf_append_fmt(&attr_buf,
                ") :FILE-SYSTEM-ATTRIBUTES (:ELEMENT-TYPE %s "
                ":CREATION-DATE %" PRIu64 " :AUTHOR \"ivory-fep-convert\" "
                ":LENGTH-IN-BYTES %" PRIu64 ")) ",
                elem_type, e->mtime_ut, len_in_bytes);
        if (!aok) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap, "out of memory building attributes for '%s'", e->logical_path);
            fclose(out);
            dist_manifest_free(entries, count);
            return IVORY_ERR_OOM;
        }

        fep_tools_translate_lispm_text(attr_buf.data, attr_buf.len);
        if (!el_write_file_header(out, "ATTRIBUTES-File ", e->logical_path) ||
            !el_write_blok(out, attr_buf.data, attr_buf.len) ||
            !el_write_eof(out)) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap, "failed writing attributes for '%s': %s",
                    e->logical_path, strerror(errno));
            goto fail_io;
        }

        if (!el_write_file_header(out, "File ", e->logical_path)) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap, "failed writing file header for '%s': %s",
                    e->logical_path, strerror(errno));
            goto fail_io;
        }

        FILE *in = fopen(e->host_path, "rb");
        if (!in) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap, "cannot open host file '%s': %s", e->host_path, strerror(errno));
            goto fail_io;
        }
        uint64_t copied = 0U;
        for (;;) {
            size_t got = fread(chunk_buf, 1U, sizeof(chunk_buf), in);
            if (got == 0U) {
                if (ferror(in)) {
                    fclose(in);
                    dist_buf_free(&attr_buf);
                    set_err(err, err_cap, "failed reading host file '%s'", e->host_path);
                    goto fail_io;
                }
                break;
            }
            if (e->mode == DIST_MODE_TEXT) {
                fep_tools_translate_lispm_text(chunk_buf, got);
            }
            if (!el_write_blok(out, chunk_buf, got)) {
                fclose(in);
                dist_buf_free(&attr_buf);
                set_err(err, err_cap, "failed writing payload for '%s': %s",
                        e->logical_path, strerror(errno));
                goto fail_io;
            }
            copied += (uint64_t)got;
        }
        fclose(in);
        if (copied != e->file_bytes) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap,
                    "host file '%s' changed size during tape creation (expected %" PRIu64 ", read %" PRIu64 ")",
                    e->host_path, e->file_bytes, copied);
            goto fail_io;
        }
        if (!el_write_eof(out)) {
            dist_buf_free(&attr_buf);
            set_err(err, err_cap, "failed writing EOF for '%s': %s",
                    e->logical_path, strerror(errno));
            goto fail_io;
        }
    }
    dist_buf_free(&attr_buf);

    /* 4. End of volume (directly after final EOF -> "EOF EOV ") */
    if (!el_write_eov(out)) {
        set_err(err, err_cap, "failed writing EOV to '%s': %s", out_tape_path, strerror(errno));
        goto fail_io;
    }

    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", out_tape_path, strerror(errno));
        dist_manifest_free(entries, count);
        return IVORY_ERR_IO;
    }

    dist_manifest_free(entries, count);
    return IVORY_OK;

fail_io:
    dist_buf_free(&dir_buf);
    fclose(out);
    dist_manifest_free(entries, count);
    return IVORY_ERR_IO;
}

IvoryStatus fep_tools_wrap_simh_tap(const char *in_tape_path, const char *out_tap_path,
                                    uint32_t record_bytes,
                                    char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!in_tape_path || in_tape_path[0] == '\0' ||
        !out_tap_path || out_tap_path[0] == '\0') {
        set_err(err, err_cap, "invalid --wrap-simh-tap arguments");
        return IVORY_ERR_INVALID_ARG;
    }
    if (record_bytes == 0U) {
        record_bytes = SIMH_WRAP_DEFAULT_REC;
    }
    if (record_bytes < SIMH_WRAP_MIN_REC || record_bytes > SIMH_WRAP_MAX_REC) {
        set_err(err, err_cap,
                "invalid SIMH record size %" PRIu32 " (expected %u..%u)",
                record_bytes, SIMH_WRAP_MIN_REC, SIMH_WRAP_MAX_REC);
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *in = fopen(in_tape_path, "rb");
    if (!in) {
        set_err(err, err_cap, "cannot open input tape '%s': %s", in_tape_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    uint8_t *buf = (uint8_t *)malloc(record_bytes);
    if (!buf) {
        fclose(in);
        set_err(err, err_cap, "out of memory allocating %" PRIu32 " byte SIMH record buffer",
                record_bytes);
        return IVORY_ERR_OOM;
    }

    FILE *out = fopen(out_tap_path, "wb");
    if (!out) {
        free(buf);
        fclose(in);
        set_err(err, err_cap, "cannot create SIMH .tap '%s': %s", out_tap_path, strerror(errno));
        return IVORY_ERR_IO;
    }

    uint8_t len4[4];
    const uint8_t zero_pad = 0U;
    for (;;) {
        size_t got = fread(buf, 1U, record_bytes, in);
        if (got == 0U) {
            if (ferror(in)) {
                set_err(err, err_cap, "failed reading input tape '%s'", in_tape_path);
                goto fail_wrap;
            }
            break;
        }
        write_le32(len4, (uint32_t)got);
        if (fwrite(len4, 1U, 4U, out) != 4U ||
            fwrite(buf, 1U, got, out) != got) {
            set_err(err, err_cap, "failed writing SIMH record to '%s': %s",
                    out_tap_path, strerror(errno));
            goto fail_wrap;
        }
        if ((got & 1U) != 0U) {
            if (fwrite(&zero_pad, 1U, 1U, out) != 1U) {
                set_err(err, err_cap, "failed writing SIMH odd-record pad to '%s': %s",
                        out_tap_path, strerror(errno));
                goto fail_wrap;
            }
        }
        if (fwrite(len4, 1U, 4U, out) != 4U) {
            set_err(err, err_cap, "failed writing SIMH record trailer to '%s': %s",
                    out_tap_path, strerror(errno));
            goto fail_wrap;
        }
    }

    write_le32(len4, SIMH_TAP_MARK_EOF);
    if (fwrite(len4, 1U, 4U, out) != 4U) {
        set_err(err, err_cap, "failed writing SIMH EOF mark to '%s': %s",
                out_tap_path, strerror(errno));
        goto fail_wrap;
    }
    write_le32(len4, SIMH_TAP_MARK_EOM);
    if (fwrite(len4, 1U, 4U, out) != 4U) {
        set_err(err, err_cap, "failed writing SIMH EOM mark to '%s': %s",
                out_tap_path, strerror(errno));
        goto fail_wrap;
    }

    free(buf);
    fclose(in);
    if (fclose(out) != 0) {
        set_err(err, err_cap, "fclose failed for '%s': %s", out_tap_path, strerror(errno));
        return IVORY_ERR_IO;
    }
    return IVORY_OK;

fail_wrap:
    free(buf);
    fclose(in);
    fclose(out);
    return IVORY_ERR_IO;
}

#ifndef FEP_CONVERT_NO_MAIN
static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s <input_macivory_or_mister_vhd> <output_xl1200.raw> [--volume <idx|name>]\n"
            "  %s --convert-all <input_macivory_apm_or_hfs.img> <output_prefix>\n"
            "  %s --to-mister-vhd <input_xl1200.raw> <output_mister.vhd>\n"
            "  %s --create-blank <output_blank.raw> --size-mb <N> | --preset <id>\n"
            "  %s --create-fepfs <output_fepfs.raw> --size-mb <N> | --preset <id>\n"
            "  %s --create-tape <output.tap>\n"
            "  %s --create-dist-tape <manifest.tsv> <output.tape> [--title <title>]\n"
            "  %s --wrap-simh-tap <input.tape> <output.tap> [--record-bytes <N>]\n"
            "  %s --info <image_path>\n"
            "  %s --inject [--text] <disk.raw> <host_file> <fep_name> <fep_type> [version]\n"
            "  %s --extract [--text] <disk.raw> <fep_name> <out_host_file> [fep_type] [version]\n",
            prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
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
    if (argc >= 4 && strcmp(argv[1], "--create-dist-tape") == 0) {
        const char *pos[2] = { NULL, NULL };
        int npos = 0;
        const char *title = NULL;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--title") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "error: --title requires an argument\n");
                    return 1;
                }
                title = argv[++i];
            } else if (npos < 2) {
                pos[npos++] = argv[i];
            } else {
                print_usage(argv[0]);
                return 1;
            }
        }
        if (npos != 2) {
            print_usage(argv[0]);
            return 1;
        }
        char err[512];
        if (fep_tools_create_dist_tape(pos[0], pos[1], title, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Created Genera Distribution .TAPE: %s (manifest='%s')\n", pos[1], pos[0]);
        return 0;
    }
    if (argc >= 4 && strcmp(argv[1], "--wrap-simh-tap") == 0) {
        const char *pos[2] = { NULL, NULL };
        int npos = 0;
        uint32_t rec_bytes = SIMH_WRAP_DEFAULT_REC;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--record-bytes") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "error: --record-bytes requires an argument\n");
                    return 1;
                }
                uint64_t v = 0U;
                if (!parse_u64_strict(argv[++i], &v) || v > UINT32_MAX) {
                    fprintf(stderr, "error: invalid --record-bytes value '%s'\n", argv[i]);
                    return 1;
                }
                rec_bytes = (uint32_t)v;
            } else if (npos < 2) {
                pos[npos++] = argv[i];
            } else {
                print_usage(argv[0]);
                return 1;
            }
        }
        if (npos != 2) {
            print_usage(argv[0]);
            return 1;
        }
        char err[512];
        if (fep_tools_wrap_simh_tap(pos[0], pos[1], rec_bytes, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Wrapped '%s' -> SIMH .tap '%s' (record_bytes=%" PRIu32 ")\n",
               pos[0], pos[1], rec_bytes);
        return 0;
    }
    if (argc >= 6 && strcmp(argv[1], "--inject") == 0) {
        bool translate_text = false;
        const char *pos[5] = { NULL, NULL, NULL, NULL, NULL };
        int npos = 0;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--text") == 0) {
                translate_text = true;
            } else if (npos < 5) {
                pos[npos++] = argv[i];
            } else {
                print_usage(argv[0]);
                return 1;
            }
        }
        if (npos < 4 || npos > 5) {
            print_usage(argv[0]);
            return 1;
        }
        uint64_t ver = 1U;
        if (npos == 5 && !parse_u64_strict(pos[4], &ver)) {
            fprintf(stderr, "error: invalid version '%s'\n", pos[4]);
            return 1;
        }
        char err[512];
        if (fep_tools_inject_file_ex(pos[0], pos[1], pos[2], pos[3], (uint32_t)ver,
                                     translate_text, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Injected '%s' -> %s:%s.%s.%u%s\n",
               pos[1], pos[0], pos[2], pos[3], (unsigned)ver,
               translate_text ? " [LispM text]" : "");
        return 0;
    }
    if (argc >= 5 && strcmp(argv[1], "--extract") == 0) {
        bool translate_text = false;
        const char *pos[5] = { NULL, NULL, NULL, NULL, NULL };
        int npos = 0;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--text") == 0) {
                translate_text = true;
            } else if (npos < 5) {
                pos[npos++] = argv[i];
            } else {
                print_usage(argv[0]);
                return 1;
            }
        }
        if (npos < 3 || npos > 5) {
            print_usage(argv[0]);
            return 1;
        }
        const char *ftype = (npos >= 4) ? pos[3] : NULL;
        uint64_t ver = 0U;
        if (npos == 5 && !parse_u64_strict(pos[4], &ver)) {
            fprintf(stderr, "error: invalid version '%s'\n", pos[4]);
            return 1;
        }
        char err[512];
        if (fep_tools_extract_file_ex(pos[0], pos[1], ftype, (uint32_t)ver, pos[2],
                                      translate_text, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Extracted %s:%s -> '%s'%s\n",
               pos[0], pos[1], pos[2], translate_text ? " [Unix text]" : "");
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "--create-blank") == 0 && strcmp(argv[3], "--size-mb") == 0) {
        uint64_t size_mb = 0U;
        if (!parse_u64_strict(argv[4], &size_mb)) {
            fprintf(stderr, "error: invalid --size-mb value '%s'\n", argv[4]);
            return 1;
        }
        return fep_create_blank_disk(argv[2], size_mb);
    }
    if (argc == 5 && strcmp(argv[1], "--create-blank") == 0 && strcmp(argv[3], "--preset") == 0) {
        char err[512];
        if (fep_tools_create_preset(argv[2], argv[4], false, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Created blank XL1200 preset disk '%s' (%s)\n", argv[2], argv[4]);
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "--create-fepfs") == 0 && strcmp(argv[3], "--size-mb") == 0) {
        uint64_t size_mb = 0U;
        if (!parse_u64_strict(argv[4], &size_mb)) {
            fprintf(stderr, "error: invalid --size-mb value '%s'\n", argv[4]);
            return 1;
        }
        return fep_create_initial_fepfs(argv[2], size_mb);
    }
    if (argc == 5 && strcmp(argv[1], "--create-fepfs") == 0 && strcmp(argv[3], "--preset") == 0) {
        char err[512];
        if (fep_tools_create_preset(argv[2], argv[4], true, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Created Initial XL1200 FEPFS preset disk '%s' (%s)\n", argv[2], argv[4]);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--to-mister-vhd") == 0) {
        char err[512];
        if (fep_tools_to_mister_vhd(argv[2], argv[3], err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Exported XL1200 .raw '%s' -> MiSTer 1536B .vhd '%s'\n", argv[2], argv[3]);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--convert-all") == 0) {
        char err[512];
        size_t n = 0U;
        printf("Converting all MacIvory FEPFS volumes from '%s' -> '%s_<vol>.raw':\n",
               argv[2], argv[3]);
        if (fep_tools_convert_macivory_all(argv[2], argv[3], &n, err, sizeof(err)) != IVORY_OK) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Converted %zu MacIvory volume(s).\n", n);
        return 0;
    }
    if (argc == 5 && argv[1][0] != '-' && strcmp(argv[3], "--volume") == 0) {
        return fep_convert_macivory_volume_cli(argv[1], argv[4], argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "--volume") == 0 && argv[3][0] != '-') {
        return fep_convert_macivory_volume_cli(argv[3], argv[2], argv[4]);
    }
    if (argc == 3 && argv[1][0] != '-') {
        return fep_convert_macivory_to_xl1200(argv[1], argv[2]);
    }
    print_usage(argv[0]);
    return 1;
}
#endif
