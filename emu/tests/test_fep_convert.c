/*
 * SPDX-License-Identifier: MIT
 *
 * test_fep_convert.c — Unit tests for ivory-fep-convert (MacIvory -> XL1200 FEPFS & blank disk)
 */

#include "emu_io.h"
#include "emu_os.h"

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_fep_tools.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int fep_create_blank_disk(const char *out_path, uint64_t size_mb);
extern int fep_create_initial_fepfs(const char *out_path, uint64_t size_mb);
extern int fep_convert_macivory_to_xl1200(const char *in_path, const char *out_path);
extern int fep_create_blank_tape(const char *out_path);
extern int fep_inspect_image(const char *path);

#define PAGE_BYTES 1280U

static void make_temp_path(char *buf, size_t cap, const char *filename) {
    char tmp_dir[512];
    if (!emu_temp_dir(tmp_dir, sizeof(tmp_dir))) {
        snprintf(tmp_dir, sizeof(tmp_dir), ".");
    }
#if defined(_WIN32)
    snprintf(buf, cap, "%s\\%s", tmp_dir, filename);
#else
    snprintf(buf, cap, "%s/%s", tmp_dir, filename);
#endif
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static uint32_t read_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void test_macivory_conversion(void) {
    char in_path[640];
    char out_path[640];
    make_temp_path(in_path, sizeof(in_path), "test_fep_convert_in.raw");
    make_temp_path(out_path, sizeof(out_path), "test_fep_convert_out.raw");
    const uint32_t cyl = 10U;
    const uint32_t heads = 1U;
    const uint32_t ppt = 8U;
    const uint32_t total_pages = cyl * heads * ppt; /* 80 pages */
    const uint32_t prefix = 0x400U;
    const uint32_t trailer = 0x200U;

    size_t in_size = (size_t)prefix + (size_t)total_pages * PAGE_BYTES + (size_t)trailer;
    uint8_t *in_buf = (uint8_t *)calloc(1U, in_size);
    assert(in_buf != NULL);

    /* Pages 0..12 remain zeroed, pages 13..63 contain big-endian "LBAL" label */
    uint8_t labl_be[PAGE_BYTES];
    memset(labl_be, 0, sizeof(labl_be));
    labl_be[0] = 'L';
    labl_be[1] = 'B';
    labl_be[2] = 'A';
    labl_be[3] = 'L';
    write_be32(&labl_be[5U * 4U], cyl);
    write_be32(&labl_be[6U * 4U], heads);
    write_be32(&labl_be[7U * 4U], ppt);
    write_be32(&labl_be[53U * 4U], 0x180001C5U); /* fep_dpn marker */

    for (uint32_t pg = 13U; pg < 64U; pg++) {
        memcpy(in_buf + prefix + (size_t)pg * PAGE_BYTES, labl_be, PAGE_BYTES);
    }

    /* Page 64 ("FEPD" stored big-endian as "DPEF") + known word pattern */
    uint8_t *pg64 = in_buf + prefix + (size_t)64U * PAGE_BYTES;
    pg64[0] = 'D';
    pg64[1] = 'P';
    pg64[2] = 'E';
    pg64[3] = 'F';
    write_be32(pg64 + 4U, 0x12345678U);

    /* Last page (79) sentinel "cJIH" -> "HIJc" */
    uint8_t *pg79 = in_buf + prefix + (size_t)(total_pages - 1U) * PAGE_BYTES;
    pg79[0] = 'c';
    pg79[1] = 'J';
    pg79[2] = 'I';
    pg79[3] = 'H';

    FILE *fp = fopen(in_path, "wb");
    assert(fp != NULL);
    assert(fwrite(in_buf, 1U, in_size, fp) == in_size);
    assert(fclose(fp) == 0);
    free(in_buf);

    assert(fep_convert_macivory_to_xl1200(in_path, out_path) == 0);
    assert(fep_inspect_image(in_path) == 0);
    assert(fep_inspect_image(out_path) == 0);

    FILE *out = fopen(out_path, "rb");
    assert(out != NULL);
    assert(emu_fseek64(out, 0U, SEEK_END) == 0);
    int64_t out_sz = emu_ftell64(out);
    assert(out_sz == (int64_t)((uint64_t)total_pages * (uint64_t)PAGE_BYTES));
    rewind(out);

    uint8_t page[PAGE_BYTES];
    /* Verify pages 0..63 all contain native LE "LABL" and LE geometry */
    for (uint32_t pg = 0U; pg < 64U; pg++) {
        assert(fread(page, 1U, PAGE_BYTES, out) == PAGE_BYTES);
        assert(memcmp(page, "LABL", 4U) == 0);
        assert(read_le32(&page[5U * 4U]) == cyl);
        assert(read_le32(&page[6U * 4U]) == heads);
        assert(read_le32(&page[7U * 4U]) == ppt);
        assert(read_le32(&page[53U * 4U]) == 0x180001C5U);
    }

    /* Verify page 64 converted "DPEF" -> "FEPD" and 0x12345678 BE -> LE */
    assert(fread(page, 1U, PAGE_BYTES, out) == PAGE_BYTES);
    assert(memcmp(page, "FEPD", 4U) == 0);
    assert(read_le32(&page[4U]) == 0x12345678U);

    /* Verify last page 79 converted "cJIH" -> "HIJc" */
    assert(emu_fseek64(out, (uint64_t)(total_pages - 1U) * (uint64_t)PAGE_BYTES, SEEK_SET) == 0);
    assert(fread(page, 1U, PAGE_BYTES, out) == PAGE_BYTES);
    assert(memcmp(page, "HIJc", 4U) == 0);

    assert(fclose(out) == 0);
    (void)remove(in_path);
    (void)remove(out_path);
    printf("PASS: test_macivory_conversion\n");
}

static void test_create_blank_disk(void) {
    char blank_path[640];
    make_temp_path(blank_path, sizeof(blank_path), "test_fep_blank_1mb.raw");
    assert(fep_create_blank_disk(blank_path, 1U) == 0);

    FILE *fp = fopen(blank_path, "rb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, 0U, SEEK_END) == 0);
    int64_t sz = emu_ftell64(fp);
    /* floor(1048576 / 1280) = 819 pages = 1,048,320 bytes */
    assert(sz == (int64_t)(UINT64_C(819) * (uint64_t)PAGE_BYTES));
    assert((sz % (int64_t)PAGE_BYTES) == 0);

    rewind(fp);
    uint8_t first[PAGE_BYTES];
    assert(fread(first, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
    for (size_t i = 0U; i < PAGE_BYTES; i++) {
        assert(first[i] == 0U);
    }
    assert(fclose(fp) == 0);
    (void)remove(blank_path);
    printf("PASS: test_create_blank_disk\n");
}

static void test_create_initial_fepfs(void) {
    char fepfs_path[640];
    make_temp_path(fepfs_path, sizeof(fepfs_path), "test_fep_init_4mb.raw");
    assert(fep_create_initial_fepfs(fepfs_path, 4U) == 0);

    FILE *fp = fopen(fepfs_path, "rb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, 0U, SEEK_END) == 0);
    int64_t sz = emu_ftell64(fp);
    /* floor(4 MiB / 1280) = 3276, aligned down to multiple of 16 = 3264 pages */
    const uint32_t expected_pages = 3264U;
    assert(sz == (int64_t)((uint64_t)expected_pages * (uint64_t)PAGE_BYTES));
    rewind(fp);

    uint8_t blk[PAGE_BYTES];
    uint32_t root_hdr = 0U;
    uint32_t diag_hdr = 0U;

    /* Verify all 64 redundant LABL blocks in native XL1200 LE order */
    for (uint32_t i = 0U; i < 64U; i++) {
        assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
        assert(memcmp(blk, "LABL", 4U) == 0);
        assert(read_le32(blk + 1U * 4U) == 2U); /* header_version = 2 */
        assert(read_le32(blk + 2U * 4U) == 1U); /* npages = 1 */
        assert(read_le32(blk + 5U * 4U) * read_le32(blk + 6U * 4U) * read_le32(blk + 7U * 4U)
               == expected_pages);
        if (i == 0U) {
            root_hdr = read_le32(blk + 48U * 4U);
            diag_hdr = read_le32(blk + 52U * 4U);
        } else {
            assert(read_le32(blk + 48U * 4U) == root_hdr);
            assert(read_le32(blk + 52U * 4U) == diag_hdr);
        }
        assert(read_le32(blk + 53U * 4U) == 0U); /* fep_dpn = 0 */
    }

    /* Block 64: FEPD root directory with 6 bootstrap entries */
    assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
    assert(memcmp(blk, "FEPD", 4U) == 0);
    assert(read_le32(blk + 1U * 4U) == 1U);  /* header_version = 1 */
    assert(read_le32(blk + 13U * 4U) == 6U); /* 6 bootstrap entries */

    static const char *const names[6] = {
        "ROOT-DIRECTORY", "DISK-LABEL", "BAD-BLOCKS",
        "FREE-PAGES", "SEQUENCE-NUMBER", "DIAGNOSTIC"
    };
    static const char *const types[6] = {
        "DIR", "FEP", "FEP", "FEP", "FEP", "FEP"
    };
    uint32_t hdr_dpns[6];
    for (uint32_t e = 0U; e < 6U; e++) {
        const uint8_t *ent = blk + 56U + (size_t)e * 44U;
        assert(strcmp((const char *)ent, names[e]) == 0);
        assert(strcmp((const char *)(ent + 32U), types[e]) == 0);
        assert(read_le32(ent + 36U) == 1U); /* version = 1 */
        hdr_dpns[e] = read_le32(ent + 40U);
    }
    assert(hdr_dpns[0] == root_hdr);
    assert(hdr_dpns[5] == diag_hdr);

    /* Verify all 6 FEPF headers */
    for (uint32_t e = 0U; e < 6U; e++) {
        assert(emu_fseek64(fp, (uint64_t)hdr_dpns[e] * (uint64_t)PAGE_BYTES, SEEK_SET) == 0);
        assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
        assert(memcmp(blk, "FEPF", 4U) == 0);
        assert(read_le32(blk + 1U * 4U) == 1U); /* header_version = 1 */
        assert(strcmp((const char *)(blk + 16U * 4U), names[e]) == 0);
        assert(strcmp((const char *)(blk + 7U * 4U), types[e]) == 0);
    }

    /* Verify FREE-PAGES bitmap has bit 0 allocated and bit 200 free, bit >= expected_pages set */
    assert(emu_fseek64(fp, UINT64_C(129) * (uint64_t)PAGE_BYTES, SEEK_SET) == 0);
    assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
    assert((read_le32(blk + 0U) & 1U) == 1U);             /* block 0 allocated */
    assert(((read_le32(blk + (200U / 32U) * 4U) >> (200U % 32U)) & 1U) == 0U); /* block 200 free */
    assert(((read_le32(blk + (expected_pages / 32U) * 4U) >> (expected_pages % 32U)) & 1U) == 1U);

    /* Verify SEQUENCE-NUMBER block (block 130) has all 320 words == 8 */
    assert(emu_fseek64(fp, UINT64_C(130) * (uint64_t)PAGE_BYTES, SEEK_SET) == 0);
    assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
    for (uint32_t w = 0U; w < 320U; w++) {
        assert(read_le32(blk + (size_t)w * 4U) == 8U);
    }

    assert(fclose(fp) == 0);
    (void)remove(fepfs_path);
    printf("PASS: test_create_initial_fepfs\n");
}

static void test_create_blank_tape_and_info(void) {
    char tap_path[640];
    char rec_tap_path[640];
    char bad_tap_path[640];
    make_temp_path(tap_path, sizeof(tap_path), "test_fep_blank.tap");
    make_temp_path(rec_tap_path, sizeof(rec_tap_path), "test_fep_records.tap");
    make_temp_path(bad_tap_path, sizeof(bad_tap_path), "test_fep_bad.tap");

    assert(fep_create_blank_tape(tap_path) == 0);
    FILE *fp = fopen(tap_path, "rb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, 0U, SEEK_END) == 0);
    assert(emu_ftell64(fp) == 4);
    rewind(fp);
    uint8_t eom[4] = {0};
    assert(fread(eom, 1U, 4U, fp) == 4U);
    assert(read_le32(eom) == 0xFFFFFFFFU);
    assert(fclose(fp) == 0);

    assert(fep_inspect_image(tap_path) == 0);

    /* Multi-record SIMH .tap: odd-length record (5 -> padded 6), filemark, even record (4), EOM */
    fp = fopen(rec_tap_path, "wb");
    assert(fp != NULL);
    uint8_t rec1[4U + 6U + 4U] = {
        5U, 0U, 0U, 0U,
        'H', 'E', 'L', 'L', 'O', 0U,
        5U, 0U, 0U, 0U
    };
    uint8_t eof_mark[4] = {0U, 0U, 0U, 0U};
    uint8_t rec2[4U + 4U + 4U] = {
        4U, 0U, 0U, 0U,
        'T', 'E', 'S', 'T',
        4U, 0U, 0U, 0U
    };
    uint8_t eom_mark[4] = {0xFFU, 0xFFU, 0xFFU, 0xFFU};
    assert(fwrite(rec1, 1U, sizeof(rec1), fp) == sizeof(rec1));
    assert(fwrite(eof_mark, 1U, sizeof(eof_mark), fp) == sizeof(eof_mark));
    assert(fwrite(rec2, 1U, sizeof(rec2), fp) == sizeof(rec2));
    assert(fwrite(eom_mark, 1U, sizeof(eom_mark), fp) == sizeof(eom_mark));
    assert(fclose(fp) == 0);
    assert(fep_inspect_image(rec_tap_path) == 0);

    /* Truncated .tap must fail inspection */
    fp = fopen(bad_tap_path, "wb");
    assert(fp != NULL);
    uint8_t bad_hdr[4] = {16U, 0U, 0U, 0U};
    assert(fwrite(bad_hdr, 1U, sizeof(bad_hdr), fp) == sizeof(bad_hdr));
    assert(fclose(fp) == 0);
    assert(fep_inspect_image(bad_tap_path) != 0);

    (void)remove(tap_path);
    (void)remove(rec_tap_path);
    (void)remove(bad_tap_path);
    printf("PASS: test_create_blank_tape_and_info\n");
}

static void test_8gb_sparse_fepfs_and_info(void) {
    char path[640];
    make_temp_path(path, sizeof(path), "test_fep_8192mb.raw");
    assert(fep_create_initial_fepfs(path, 8192U) == 0);

    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, 0U, SEEK_END) == 0);
    int64_t sz = emu_ftell64(fp);
    const uint64_t expected_pages = UINT64_C(6710880);
    assert(sz == (int64_t)(expected_pages * UINT64_C(1280)));

    rewind(fp);
    uint8_t blk[PAGE_BYTES];
    assert(fread(blk, 1U, PAGE_BYTES, fp) == PAGE_BYTES);
    assert(memcmp(blk, "LABL", 4U) == 0);
    uint64_t geom_pages = (uint64_t)read_le32(blk + 5U * 4U) *
                          (uint64_t)read_le32(blk + 6U * 4U) *
                          (uint64_t)read_le32(blk + 7U * 4U);
    assert(geom_pages == expected_pages);
    assert(read_le32(blk + 53U * 4U) == 0U);
    assert(fclose(fp) == 0);

    assert(fep_inspect_image(path) == 0);
    (void)remove(path);
    printf("PASS: test_8gb_sparse_fepfs_and_info\n");
}

static void test_fep_tools_api(void) {
    char fepfs_path[640];
    char blank_path[640];
    char tap_path[640];
    char mac_in_path[640];
    char xl_out_path[640];
    char bad_path[640];
    char missing_path[640];
    char err[256];

    make_temp_path(fepfs_path, sizeof(fepfs_path), "test_tools_fepfs.raw");
    make_temp_path(blank_path, sizeof(blank_path), "test_tools_blank.raw");
    make_temp_path(tap_path, sizeof(tap_path), "test_tools_tape.tap");
    make_temp_path(mac_in_path, sizeof(mac_in_path), "test_tools_mac.raw");
    make_temp_path(xl_out_path, sizeof(xl_out_path), "test_tools_xl.raw");
    make_temp_path(bad_path, sizeof(bad_path), "test_tools_bad.bin");
    make_temp_path(missing_path, sizeof(missing_path), "test_tools_missing.raw");

    /* 1. Create & probe XL1200 Initial FEPFS disk (including 6 bootstrap FEPD entries) */
    assert(fep_tools_create_fepfs(fepfs_path, 4U, err, sizeof(err)) == IVORY_OK);
    assert(err[0] == '\0');

    FepImageInfo info;
    assert(fep_tools_probe(fepfs_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.total_pages == 3264U);
    assert(info.cylinders == 204U && info.heads == 1U && info.pages_per_track == 16U);
    assert(info.file_bytes == UINT64_C(3264) * UINT64_C(1280));
    assert(info.root_dir_dpn != 0U);
    assert(info.fep_dpn == 0U);
    assert(info.num_entries == 6U);
    assert(strcmp(info.entries[0].name, "ROOT-DIRECTORY") == 0);
    assert(strcmp(info.entries[0].type, "DIR") == 0);
    assert(info.entries[0].version == 1U);
    assert(info.entries[0].page_count == 1U);
    assert(strcmp(info.entries[1].name, "DISK-LABEL") == 0);
    assert(info.entries[1].page_count == 64U);
    assert(strcmp(info.entries[2].name, "BAD-BLOCKS") == 0);
    assert(info.entries[2].page_count == 0U);

    /* 2. Create & probe Blank 1280B disk */
    assert(fep_tools_create_blank(blank_path, 2U, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_probe(blank_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_BLANK_1280B);
    assert(info.total_pages == (2U * 1024U * 1024U) / PAGE_BYTES);
    assert(info.num_entries == 0U);

    /* 3. Create & probe SIMH .tap tape */
    assert(fep_tools_create_tape(tap_path, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_probe(tap_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_SIMH_TAP);
    assert(info.file_bytes == 4U);

    /* 4. Synthesize minimal MacIvory LBAL image -> probe LBAL -> convert -> probe LABL */
    const uint32_t cyl = 8U, heads = 1U, ppt = 8U;
    const uint32_t total_pg = cyl * heads * ppt; /* 64 pages */
    const uint32_t prefix = 0x400U;
    size_t mac_sz = (size_t)prefix + (size_t)total_pg * PAGE_BYTES;
    uint8_t *mac_buf = (uint8_t *)calloc(1U, mac_sz);
    assert(mac_buf != NULL);
    uint8_t lbal[PAGE_BYTES];
    memset(lbal, 0, sizeof(lbal));
    lbal[0] = 'L'; lbal[1] = 'B'; lbal[2] = 'A'; lbal[3] = 'L';
    write_be32(&lbal[5U * 4U], cyl);
    write_be32(&lbal[6U * 4U], heads);
    write_be32(&lbal[7U * 4U], ppt);
    write_be32(&lbal[53U * 4U], 0x1234U);
    for (uint32_t pg = 13U; pg < 64U; pg++) {
        memcpy(mac_buf + prefix + (size_t)pg * PAGE_BYTES, lbal, PAGE_BYTES);
    }
    FILE *mfp = fopen(mac_in_path, "wb");
    assert(mfp != NULL);
    assert(fwrite(mac_buf, 1U, mac_sz, mfp) == mac_sz);
    assert(fclose(mfp) == 0);
    free(mac_buf);

    assert(fep_tools_probe(mac_in_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_MACIVORY_FEPFS);
    assert(info.total_pages == total_pg);
    assert(info.fep_dpn == 0x1234U);

    assert(fep_tools_convert_macivory(mac_in_path, xl_out_path, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_probe(xl_out_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.total_pages == total_pg);
    assert(info.fep_dpn == 0x1234U);

    /* 5. Error buffer validation (missing, unrecognized format, invalid size, same src/dst) */
    assert(fep_tools_probe(missing_path, &info, err, sizeof(err)) == IVORY_ERR_IO);
    assert(err[0] != '\0');

    FILE *bfp = fopen(bad_path, "wb");
    assert(bfp != NULL);
    assert(fwrite("BAD!", 1U, 4U, bfp) == 4U);
    assert(fclose(bfp) == 0);
    assert(fep_tools_probe(bad_path, &info, err, sizeof(err)) == IVORY_ERR_BAD_FORMAT);
    assert(info.format == FEP_IMG_UNKNOWN);
    assert(err[0] != '\0');

    assert(fep_tools_create_fepfs(fepfs_path, 0U, err, sizeof(err)) == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');
    assert(fep_tools_create_blank(blank_path, 99999U, err, sizeof(err)) == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');
    assert(fep_tools_create_tape("", err, sizeof(err)) == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');
    assert(fep_tools_convert_macivory(mac_in_path, mac_in_path, err, sizeof(err)) == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');

    (void)remove(fepfs_path);
    (void)remove(blank_path);
    (void)remove(tap_path);
    (void)remove(mac_in_path);
    (void)remove(xl_out_path);
    (void)remove(bad_path);
    printf("PASS: test_fep_tools_api\n");
}

static void test_error_cases(void) {
    char same_path[640];
    char bad_path[640];
    char no_in_path[640];
    char bad_out_path[640];
    char no_inspect_path[640];
    make_temp_path(same_path, sizeof(same_path), "same.raw");
    make_temp_path(bad_path, sizeof(bad_path), "bad.raw");
    make_temp_path(no_in_path, sizeof(no_in_path), "nonexistent_fep_in.raw");
    make_temp_path(bad_out_path, sizeof(bad_out_path), "bad_out.raw");
    make_temp_path(no_inspect_path, sizeof(no_inspect_path), "nonexistent_fep_inspect.raw");

    assert(fep_convert_macivory_to_xl1200(same_path, same_path) != 0);
    assert(fep_create_blank_disk(bad_path, 0U) != 0);
    assert(fep_create_initial_fepfs(bad_path, 0U) != 0);
    assert(fep_convert_macivory_to_xl1200(no_in_path, bad_out_path) != 0);
    assert(fep_create_blank_tape("") != 0);
    assert(fep_inspect_image(no_inspect_path) != 0);
    printf("PASS: test_error_cases\n");
}

static void test_inject_and_extract_roundtrip(void) {
    char disk_path[640];
    char in_file[640];
    char out_file[640];
    make_temp_path(disk_path, sizeof(disk_path), "inject_disk.raw");
    make_temp_path(in_file, sizeof(in_file), "inject_in.flod");
    make_temp_path(out_file, sizeof(out_file), "inject_out.flod");

    char err[256] = "";
    assert(fep_tools_create_fepfs(disk_path, 4U, err, sizeof(err)) == IVORY_OK);

    /* Multi-page payload (3000 bytes -> spans 3 x 1280B pages) */
    uint8_t payload[3000];
    for (size_t i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    }
    FILE *fp = fopen(in_file, "wb");
    assert(fp != NULL);
    assert(fwrite(payload, 1U, sizeof(payload), fp) == sizeof(payload));
    assert(fclose(fp) == 0);

    assert(fep_tools_inject_file(disk_path, in_file, "CUSTOM-DIAG", "FLOD", 1U,
                                 err, sizeof(err)) == IVORY_OK);

    FepImageInfo info;
    assert(fep_tools_probe(disk_path, &info, err, sizeof(err)) == IVORY_OK);
    bool found = false;
    for (size_t i = 0U; i < info.num_entries; i++) {
        if (strcmp(info.entries[i].name, "CUSTOM-DIAG") == 0 &&
            strcmp(info.entries[i].type, "FLOD") == 0) {
            assert(info.entries[i].version == 1U);
            assert(info.entries[i].byte_length == sizeof(payload));
            assert(info.entries[i].page_count == 3U);
            found = true;
        }
    }
    assert(found);

    assert(fep_tools_extract_file(disk_path, "custom-diag", "flod", 1U, out_file,
                                  err, sizeof(err)) == IVORY_OK);

    uint8_t got[3000];
    fp = fopen(out_file, "rb");
    assert(fp != NULL);
    assert(fread(got, 1U, sizeof(got), fp) == sizeof(got));
    assert(fgetc(fp) == EOF);
    assert(fclose(fp) == 0);
    assert(memcmp(payload, got, sizeof(payload)) == 0);

    (void)remove(disk_path);
    (void)remove(in_file);
    (void)remove(out_file);
    printf("PASS: test_inject_and_extract_roundtrip\n");
}

int main(void) {
    test_macivory_conversion();
    test_create_blank_disk();
    test_create_initial_fepfs();
    test_create_blank_tape_and_info();
    test_8gb_sparse_fepfs_and_info();
    test_fep_tools_api();
    test_inject_and_extract_roundtrip();
    test_error_cases();
    printf("ALL FEP CONVERT TESTS PASSED\n");
    return 0;
}
