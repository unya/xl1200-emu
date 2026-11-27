/*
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

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

int fep_create_blank_disk(const char *out_path, uint64_t size_mb) {
    if (!out_path || out_path[0] == '\0' || size_mb == 0U || size_mb > 16384U) {
        fprintf(stderr, "error: invalid blank disk args (size_mb=%" PRIu64 ", expected 1..16384)\n",
                size_mb);
        return 1;
    }

    uint64_t raw_bytes = size_mb * UINT64_C(1024) * UINT64_C(1024);
    uint64_t total_pages = raw_bytes / (uint64_t)FEP_PAGE_BYTES;
    if (total_pages < FEP_LABEL_COPIES) {
        total_pages = FEP_LABEL_COPIES;
    }
    uint64_t aligned_bytes = total_pages * (uint64_t)FEP_PAGE_BYTES;

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "error: cannot create '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    if (emu_fseek64(out, aligned_bytes - 1U, SEEK_SET) != 0 || fputc(0, out) == EOF) {
        fprintf(stderr, "error: failed to size '%s' to %" PRIu64 " bytes: %s\n",
                out_path, aligned_bytes, strerror(errno));
        fclose(out);
        return 1;
    }

    if (fclose(out) != 0) {
        fprintf(stderr, "error: fclose failed for '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    printf("Created blank XL1200 SCSI disk: %s (%" PRIu64 " pages x %u B = %" PRIu64 " bytes)\n",
           out_path, total_pages, FEP_PAGE_BYTES, aligned_bytes);
    return 0;
}

int fep_create_initial_fepfs(const char *out_path, uint64_t size_mb) {
    if (!out_path || out_path[0] == '\0' || size_mb == 0U || size_mb > 16384U) {
        fprintf(stderr, "error: invalid --create-fepfs args (size_mb=%" PRIu64 ", expected 1..16384)\n",
                size_mb);
        return 1;
    }

    uint64_t raw_bytes = size_mb * UINT64_C(1024) * UINT64_C(1024);
    uint64_t total_pages = raw_bytes / (uint64_t)FEP_PAGE_BYTES;
    /* Align to FEP_SECTORS_PER_TRK (16) for clean cyl * heads * ppt geometry */
    total_pages = (total_pages / (uint64_t)FEP_SECTORS_PER_TRK) * (uint64_t)FEP_SECTORS_PER_TRK;
    if (total_pages < 256U) {
        total_pages = 256U;
    }
    if (total_pages > UINT32_MAX) {
        fprintf(stderr, "error: disk page count %" PRIu64 " exceeds 32-bit FEPFS limit\n", total_pages);
        return 1;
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
        fprintf(stderr, "error: disk too small (%" PRIu32 " pages, need > %" PRIu32 ")\n",
                disk_pages, alloc_end);
        return 1;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "error: cannot create '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    /* Size sparse image first */
    if (emu_fseek64(out, aligned_bytes - 1U, SEEK_SET) != 0 || fputc(0, out) == EOF) {
        fprintf(stderr, "error: failed to size '%s' to %" PRIu64 " bytes: %s\n",
                out_path, aligned_bytes, strerror(errno));
        fclose(out);
        return 1;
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
        fprintf(stderr, "error: fclose failed for '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    printf("Created empty XL1200 Initial FEPFS disk: %s\n", out_path);
    printf("  geometry = %u cyl x %u heads x %u ppt = %u pages (%" PRIu64 " bytes)\n",
           ncylinders, nheads, nppt, disk_pages, aligned_bytes);
    printf("  root_dir_hdr=%u diag_hdr=%u free_pages=%u alloc_end=%u\n",
           root_hdr, diag_hdr, free_pages, alloc_end);
    return 0;

write_err:
    fprintf(stderr, "error: failed writing FEPFS metadata to '%s': %s\n", out_path, strerror(errno));
    fclose(out);
    return 1;
}

int fep_convert_macivory_to_xl1200(const char *in_path, const char *out_path) {
    if (!in_path || !out_path || in_path[0] == '\0' || out_path[0] == '\0') {
        fprintf(stderr, "error: empty input or output path\n");
        return 1;
    }
    if (strcmp(in_path, out_path) == 0) {
        fprintf(stderr, "error: input and output paths must differ (non-destructive conversion)\n");
        return 1;
    }

    FILE *in = fopen(in_path, "rb");
    if (!in) {
        fprintf(stderr, "error: cannot open input '%s': %s\n", in_path, strerror(errno));
        return 1;
    }

    if (emu_fseek64(in, 0U, SEEK_END) != 0) {
        fprintf(stderr, "error: cannot seek input '%s': %s\n", in_path, strerror(errno));
        fclose(in);
        return 1;
    }
    int64_t in_off = emu_ftell64(in);
    if (in_off < 0) {
        fprintf(stderr, "error: cannot determine size of '%s'\n", in_path);
        fclose(in);
        return 1;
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
        fprintf(stderr, "error: no big-endian MacIvory 'LBAL' disk label found in '%s'\n", in_path);
        fclose(in);
        return 1;
    }

    uint32_t ncylinders = read_be32(&labl_page[5U * 4U]);
    uint32_t nheads = read_be32(&labl_page[6U * 4U]);
    uint32_t npages_per_track = read_be32(&labl_page[7U * 4U]);
    uint64_t total_pages = (uint64_t)ncylinders * (uint64_t)nheads * (uint64_t)npages_per_track;

    if (total_pages < FEP_LABEL_COPIES) {
        fprintf(stderr,
                "error: invalid LABL geometry cyl=%u heads=%u ppt=%u (total_pages=%" PRIu64 ")\n",
                ncylinders, nheads, npages_per_track, total_pages);
        fclose(in);
        return 1;
    }

    uint64_t required_in = prefix_bytes + total_pages * (uint64_t)FEP_PAGE_BYTES;
    if (required_in > in_size) {
        fprintf(stderr,
                "error: input '%s' truncated (size=%" PRIu64 ", need %" PRIu64 " for %" PRIu64 " pages)\n",
                in_path, in_size, required_in, total_pages);
        fclose(in);
        return 1;
    }

    /* Convert LABL template to XL1200 native Ivory little-endian 32-bit word order */
    bswap32_buffer(labl_page, FEP_PAGE_BYTES);
    if (memcmp(labl_page, "LABL", 4U) != 0) {
        fprintf(stderr, "error: internal bswap32 verification failed on LABL magic\n");
        fclose(in);
        return 1;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "error: cannot create output '%s': %s\n", out_path, strerror(errno));
        fclose(in);
        return 1;
    }

    /* Step 1: Write swapped LABL template to output pages 0 .. first_valid_page - 1 */
    for (uint32_t pg = 0U; pg < first_valid_page; pg++) {
        if (fwrite(labl_page, 1U, FEP_PAGE_BYTES, out) != FEP_PAGE_BYTES) {
            fprintf(stderr, "error: write failed at LABL page %u: %s\n", pg, strerror(errno));
            fclose(out);
            fclose(in);
            return 1;
        }
    }

    /* Step 2: Stream-convert input pages first_valid_page .. total_pages - 1 with bswap32 */
    size_t chunk_bytes = (size_t)CHUNK_PAGES * (size_t)FEP_PAGE_BYTES;
    uint8_t *buf = (uint8_t *)malloc(chunk_bytes);
    if (!buf) {
        fprintf(stderr, "error: out of memory allocating %zu-byte stream buffer\n", chunk_bytes);
        fclose(out);
        fclose(in);
        return 1;
    }

    uint64_t src_off = prefix_bytes + (uint64_t)first_valid_page * (uint64_t)FEP_PAGE_BYTES;
    if (emu_fseek64(in, src_off, SEEK_SET) != 0) {
        fprintf(stderr, "error: emu_fseek64 to %" PRIu64 " failed: %s\n", src_off, strerror(errno));
        free(buf);
        fclose(out);
        fclose(in);
        return 1;
    }

    uint64_t remaining_pages = total_pages - (uint64_t)first_valid_page;
    while (remaining_pages > 0U) {
        uint64_t batch_pages = (remaining_pages > (uint64_t)CHUNK_PAGES)
                                   ? (uint64_t)CHUNK_PAGES
                                   : remaining_pages;
        size_t batch_bytes = (size_t)(batch_pages * (uint64_t)FEP_PAGE_BYTES);
        if (fread(buf, 1U, batch_bytes, in) != batch_bytes) {
            fprintf(stderr, "error: read failed with %" PRIu64 " pages remaining\n", remaining_pages);
            free(buf);
            fclose(out);
            fclose(in);
            return 1;
        }
        bswap32_buffer(buf, batch_bytes);
        if (fwrite(buf, 1U, batch_bytes, out) != batch_bytes) {
            fprintf(stderr, "error: write failed with %" PRIu64 " pages remaining: %s\n",
                    remaining_pages, strerror(errno));
            free(buf);
            fclose(out);
            fclose(in);
            return 1;
        }
        remaining_pages -= batch_pages;
    }

    free(buf);
    fclose(in);

    if (fflush(out) != 0) {
        fprintf(stderr, "error: fflush failed for '%s': %s\n", out_path, strerror(errno));
        fclose(out);
        return 1;
    }
    int64_t out_off = emu_ftell64(out);
    if (fclose(out) != 0) {
        fprintf(stderr, "error: fclose failed for '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    uint64_t expected_out = total_pages * (uint64_t)FEP_PAGE_BYTES;
    if (out_off < 0 || (uint64_t)out_off != expected_out) {
        fprintf(stderr, "error: output size mismatch (got %" PRId64 ", expected %" PRIu64 ")\n",
                (int64_t)out_off, expected_out);
        return 1;
    }

    printf("Converted MacIvory FEPFS -> XL1200 native SCSI image:\n");
    printf("  input        = %s (prefix=0x%" PRIX64 ", restored_labl_pages=0..%u)\n",
           in_path, prefix_bytes, (first_valid_page > 0U) ? (first_valid_page - 1U) : 0U);
    printf("  output       = %s\n", out_path);
    printf("  geometry     = %u cyl x %u heads x %u ppt = %" PRIu64 " pages (%" PRIu64 " bytes)\n",
           ncylinders, nheads, npages_per_track, total_pages, expected_out);
    return 0;
}

int fep_create_blank_tape(const char *out_path) {
    if (!out_path || out_path[0] == '\0') {
        fprintf(stderr, "error: empty tape output path\n");
        return 1;
    }

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "error: cannot create tape '%s': %s\n", out_path, strerror(errno));
        return 1;
    }

    uint8_t eom[4];
    write_le32(eom, SIMH_TAP_MARK_EOM);
    if (fwrite(eom, 1U, sizeof(eom), out) != sizeof(eom)) {
        fprintf(stderr, "error: failed writing EOM marker to '%s': %s\n",
                out_path, strerror(errno));
        fclose(out);
        return 1;
    }

    if (fclose(out) != 0) {
        fprintf(stderr, "error: fclose failed for '%s': %s\n", out_path, strerror(errno));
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

static int inspect_simh_tap(FILE *fp, const char *path, uint64_t file_size) {
    if (emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fprintf(stderr, "error: cannot rewind '%s': %s\n", path, strerror(errno));
        return 1;
    }

    uint64_t pos = 0U;
    uint64_t records = 0U;
    uint64_t filemarks = 0U;
    uint64_t erase_gaps = 0U;
    uint64_t data_bytes = 0U;
    bool has_eom = false;

    while (pos < file_size) {
        uint8_t hdr4[4];
        if (pos + 4U > file_size || fread(hdr4, 1U, 4U, fp) != 4U) {
            fprintf(stderr, "error: truncated SIMH .tap header at offset %" PRIu64 " in '%s'\n",
                    pos, path);
            return 1;
        }
        uint32_t hdr = read_le32(hdr4);

        if (hdr == SIMH_TAP_MARK_EOM) {
            has_eom = true;
            pos += 4U;
            break;
        }
        if (hdr == SIMH_TAP_MARK_ERASE_GAP) {
            erase_gaps++;
            pos += 4U;
            continue;
        }
        if (hdr == SIMH_TAP_MARK_EOF) {
            filemarks++;
            pos += 4U;
            continue;
        }

        uint32_t rec_len = hdr & SIMH_TAP_LEN_MASK;
        if (rec_len == 0U) {
            fprintf(stderr, "error: invalid SIMH .tap record header 0x%08X at offset %" PRIu64 " in '%s'\n",
                    hdr, pos, path);
            return 1;
        }

        uint64_t padded = (uint64_t)((rec_len + 1U) & ~1U);
        if (pos + 8U + padded > file_size) {
            fprintf(stderr,
                    "error: truncated SIMH .tap record (len=%u) at offset %" PRIu64 " in '%s'\n",
                    rec_len, pos, path);
            return 1;
        }

        if (emu_fseek64(fp, padded, SEEK_CUR) != 0) {
            fprintf(stderr, "error: emu_fseek64 failed inside SIMH .tap '%s': %s\n",
                    path, strerror(errno));
            return 1;
        }

        uint8_t trl4[4];
        if (fread(trl4, 1U, 4U, fp) != 4U) {
            fprintf(stderr, "error: failed reading SIMH .tap trailer at offset %" PRIu64 " in '%s'\n",
                    pos + 4U + padded, path);
            return 1;
        }
        uint32_t trl = read_le32(trl4);
        if (trl != hdr) {
            fprintf(stderr,
                    "error: SIMH .tap header/trailer mismatch (0x%08X != 0x%08X) at offset %" PRIu64 " in '%s'\n",
                    hdr, trl, pos, path);
            return 1;
        }

        records++;
        data_bytes += (uint64_t)rec_len;
        pos += 8U + padded;
    }

    printf("Image: %s\n", path);
    printf("  format     : SIMH .tap sequential tape\n");
    printf("  file_size  : %" PRIu64 " bytes\n", file_size);
    printf("  records    : %" PRIu64 "\n", records);
    printf("  filemarks  : %" PRIu64 "\n", filemarks);
    if (erase_gaps > 0U) {
        printf("  erase_gaps : %" PRIu64 "\n", erase_gaps);
    }
    printf("  data_bytes : %" PRIu64 "\n", data_bytes);
    printf("  eom        : %s\n", has_eom ? "present (0xFFFFFFFF)" : "missing (EOF reached)");
    return 0;
}

int fep_inspect_image(const char *path) {
    if (!path || path[0] == '\0') {
        fprintf(stderr, "error: empty image path\n");
        return 1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: cannot open '%s': %s\n", path, strerror(errno));
        return 1;
    }

    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fprintf(stderr, "error: cannot seek '%s': %s\n", path, strerror(errno));
        fclose(fp);
        return 1;
    }
    int64_t sz_off = emu_ftell64(fp);
    if (sz_off < 0) {
        fprintf(stderr, "error: cannot determine size of '%s'\n", path);
        fclose(fp);
        return 1;
    }
    uint64_t file_size = (uint64_t)sz_off;
    if (file_size == 0U) {
        fprintf(stderr, "error: '%s' is empty (0 bytes)\n", path);
        fclose(fp);
        return 1;
    }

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

        uint32_t root_dir_dpn = r32(&labl_page[48U * 4U]);
        uint32_t diag_dpn = r32(&labl_page[52U * 4U]);
        uint32_t fep_dpn = r32(&labl_page[53U * 4U]);
        uint64_t disk_bytes = total_pages * (uint64_t)FEP_PAGE_BYTES;
        double mib = (double)disk_bytes / (1024.0 * 1024.0);

        printf("Image: %s\n", path);
        printf("  format     : %s (%s)\n",
               is_be ? "MacIvory FEPFS" : "XL1200 FEPFS",
               is_be ? "LBAL big-endian" : "LABL little-endian");
        printf("  magic      : %s (offset=0x%" PRIX64 ", first_label_page=%u)\n",
               is_be ? "LBAL" : "LABL", off, probes[p].page);
        printf("  geometry   : %u cyl x %u heads x %u ppt\n", ncylinders, nheads, nppt);
        printf("  total_pages: %" PRIu64 " (%" PRIu64 " bytes, %.2f MiB; file %" PRIu64 " bytes)\n",
               total_pages, disk_bytes, mib, file_size);
        printf("  root_dir   : dpn %u\n", root_dir_dpn);
        printf("  diagnostic : dpn %u\n", diag_dpn);
        printf("  fep_dpn    : %u (0x%08X) [%s]\n",
               fep_dpn, fep_dpn, (fep_dpn != 0U) ? "kernel installed" : "no kernel");
        fclose(fp);
        return 0;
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
        int rc = inspect_simh_tap(fp, path, file_size);
        fclose(fp);
        return rc;
    }

    /* 3. Unformatted / blank 1280B-sector disk image */
    if (file_size >= FEP_PAGE_BYTES && (file_size % FEP_PAGE_BYTES) == 0U) {
        uint64_t pages = file_size / (uint64_t)FEP_PAGE_BYTES;
        double mib = (double)file_size / (1024.0 * 1024.0);
        printf("Image: %s\n", path);
        printf("  format     : Blank / unformatted 1280B-sector disk\n");
        printf("  total_pages: %" PRIu64 " (%" PRIu64 " bytes, %.2f MiB)\n",
               pages, file_size, mib);
        fclose(fp);
        return 0;
    }

    fprintf(stderr, "error: unrecognized image format (not FEPFS LABL/LBAL, SIMH .tap, or 1280B disk): %s\n",
            path);
    fclose(fp);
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
