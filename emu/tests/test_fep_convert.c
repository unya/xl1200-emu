/*
 * SPDX-License-Identifier: MIT
 *
 * test_fep_convert.c — Unit tests for ivory-fep-convert (MacIvory -> XL1200 FEPFS & blank disk)
 */

#include "emu_io.h"
#include "emu_os.h"

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_drive_presets.h"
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

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void put_be32_local(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

/* Build a minimal 80-page (102,400B) big-endian MacIvory FEPFS disk image in memory */
static void build_synthetic_macivory_fepfs(uint8_t *buf, uint32_t total_pages,
                                           uint32_t fep_dpn, uint32_t seed) {
    memset(buf, 0, (size_t)total_pages * 1280U);
    /* Pages 13..63 hold big-endian 'LBAL'; pages 0..12 stay zeroed (like real MacIvory FEP0) */
    uint8_t labl[1280];
    memset(labl, 0, sizeof(labl));
    labl[0] = 'L'; labl[1] = 'B'; labl[2] = 'A'; labl[3] = 'L';
    put_be32_local(labl + 5U * 4U, total_pages / 8U); /* cyl */
    put_be32_local(labl + 6U * 4U, 1U);               /* heads */
    put_be32_local(labl + 7U * 4U, 8U);               /* ppt */
    put_be32_local(labl + 48U * 4U, 65U);             /* root_dir */
    put_be32_local(labl + 53U * 4U, fep_dpn);         /* fep_dpn */
    for (uint32_t pg = 13U; pg < 64U; pg++) {
        memcpy(buf + (size_t)pg * 1280U, labl, 1280U);
    }
    /* Deterministic payload on pages 64..total_pages-1 */
    for (uint32_t pg = 64U; pg < total_pages; pg++) {
        uint8_t *p = buf + (size_t)pg * 1280U;
        for (uint32_t w = 0U; w < 320U; w++) {
            uint32_t val = (seed << 24) | (pg << 12) | w;
            put_be32_local(p + (size_t)w * 4U, val);
        }
    }
}

/* Write a Classic HFS partition holding one hidden 'IVRY'/'IVRY' MacIvory file.
 * When split_4_extents is true, splits the file across 4 non-contiguous extents
 * (3 inline in Catalog + 1 in the Extents Overflow B-tree) to test overflow parsing. */
static void build_synthetic_hfs_partition(uint8_t *part, size_t part_bytes,
                                          const char *vol_name, const char *file_name,
                                          const uint8_t *file_data, size_t file_len,
                                          bool split_4_extents) {
    memset(part, 0, part_bytes);
    const uint32_t alblk_size = 4096U; /* 8 x 512B sectors per allocation block */
    const uint16_t first_alblk = 8U;   /* Byte offset 4096 inside partition */
    uint8_t *albase = part + (size_t)first_alblk * 512U;
    uint16_t total_alblks = (uint16_t)((part_bytes - (size_t)first_alblk * 512U) / alblk_size);

    /* MDB at partition offset 1024 */
    uint8_t *mdb = part + 1024U;
    mdb[0] = 'B'; mdb[1] = 'D';
    put_be16(mdb + 18U, total_alblks);
    put_be32_local(mdb + 20U, alblk_size);
    put_be16(mdb + 28U, first_alblk);
    size_t vlen = strlen(vol_name);
    mdb[36U] = (uint8_t)vlen;
    memcpy(mdb + 37U, vol_name, vlen);

    /* Extents Overflow B-tree in allocation block 0 (4096B = 8 x 512B nodes) */
    put_be32_local(mdb + 130U, alblk_size);
    put_be16(mdb + 134U, 0U); /* start_ab = 0 */
    put_be16(mdb + 136U, 1U); /* count_ab = 1 */

    /* Catalog B-tree in allocation block 1 (4096B = 8 x 512B nodes) */
    put_be32_local(mdb + 146U, alblk_size);
    put_be16(mdb + 150U, 1U); /* start_ab = 1 */
    put_be16(mdb + 152U, 1U); /* count_ab = 1 */

    uint32_t need_ab = (uint32_t)((file_len + alblk_size - 1U) / alblk_size);
    const uint32_t file_id = 21U;

    /* Catalog B-tree header node (node 0) & leaf node (node 1) */
    uint8_t *ct = albase + 1U * alblk_size;
    ct[8U] = 0x01U; /* header node */
    put_be16(ct + 10U, 1U);
    put_be16(ct + 14U, 1U);     /* depth */
    put_be32_local(ct + 16U, 1U); /* root */
    put_be32_local(ct + 20U, 1U); /* leaf recs */
    put_be32_local(ct + 24U, 1U); /* first_leaf */
    put_be32_local(ct + 28U, 1U); /* last_leaf */
    put_be16(ct + 32U, 512U);   /* node_size */
    put_be32_local(ct + 36U, 8U); /* total_nodes */

    uint8_t *ct_leaf = ct + 512U;
    put_be32_local(ct_leaf + 0U, 0U);  /* flink */
    put_be32_local(ct_leaf + 4U, 0U);  /* blink */
    ct_leaf[8U] = 0xFFU;               /* leaf */
    ct_leaf[9U] = 1U;
    put_be16(ct_leaf + 10U, 1U);       /* nrecs = 1 */

    uint16_t rec0 = 14U;
    put_be16(ct_leaf + 512U - 2U, rec0);
    size_t flen = strlen(file_name);
    uint8_t klen = (uint8_t)(6U + flen);
    ct_leaf[rec0 + 0U] = klen;
    ct_leaf[rec0 + 1U] = 0U;
    put_be32_local(ct_leaf + rec0 + 2U, 2U); /* par_id = root (2) */
    ct_leaf[rec0 + 6U] = (uint8_t)flen;
    memcpy(ct_leaf + rec0 + 7U, file_name, flen);

    size_t data_off = (size_t)rec0 + 1U + (size_t)klen;
    if (data_off & 1U) {
        data_off++;
    }
    ct_leaf[data_off + 0U] = 2U; /* cdrFilRec */
    memcpy(ct_leaf + data_off + 4U, "IVRY", 4U);
    memcpy(ct_leaf + data_off + 8U, "IVRY", 4U);
    put_be16(ct_leaf + data_off + 12U, 0x4000U); /* fInvisible (hidden) */
    put_be32_local(ct_leaf + data_off + 20U, file_id);
    put_be32_local(ct_leaf + data_off + 26U, (uint32_t)file_len);
    put_be32_local(ct_leaf + data_off + 30U, need_ab * alblk_size);

    if (!split_4_extents) {
        /* Single contiguous extent starting at allocation block 4 */
        put_be16(ct_leaf + data_off + 74U, 4U);
        put_be16(ct_leaf + data_off + 76U, (uint16_t)need_ab);
        memcpy(albase + 4U * alblk_size, file_data, file_len);
    } else {
        /* 4 non-contiguous extents:
         *   ext0: ab 4  (6 blks = 24 KiB)
         *   ext1: ab 12 (6 blks = 24 KiB)
         *   ext2: ab 20 (6 blks = 24 KiB)
         *   ext3 (overflow B-tree, fabn=18): ab 28 (need_ab - 18 blks) */
        const uint16_t s[4] = { 4U, 12U, 20U, 28U };
        const uint16_t c[4] = { 6U, 6U, 6U, (uint16_t)(need_ab - 18U) };
        for (int e = 0; e < 3; e++) {
            put_be16(ct_leaf + data_off + 74U + (size_t)e * 4U, s[e]);
            put_be16(ct_leaf + data_off + 74U + (size_t)e * 4U + 2U, c[e]);
        }
        size_t pos = 0U;
        for (int e = 0; e < 4; e++) {
            size_t take = (size_t)c[e] * alblk_size;
            if (pos + take > file_len) {
                take = file_len - pos;
            }
            memcpy(albase + (size_t)s[e] * alblk_size, file_data + pos, take);
            pos += take;
        }

        /* Populate Extents Overflow B-tree at allocation block 0 */
        uint8_t *xt = albase + 0U * alblk_size;
        xt[8U] = 0x01U;
        put_be16(xt + 10U, 1U);
        put_be16(xt + 14U, 1U);
        put_be32_local(xt + 16U, 1U);
        put_be32_local(xt + 20U, 1U);
        put_be32_local(xt + 24U, 1U); /* first_leaf = node 1 */
        put_be32_local(xt + 28U, 1U);
        put_be16(xt + 32U, 512U);
        put_be32_local(xt + 36U, 8U);

        uint8_t *xt_leaf = xt + 512U;
        xt_leaf[8U] = 0xFFU;
        xt_leaf[9U] = 1U;
        put_be16(xt_leaf + 10U, 1U);
        uint16_t xr = 14U;
        put_be16(xt_leaf + 512U - 2U, xr);
        xt_leaf[xr + 0U] = 7U;    /* klen */
        xt_leaf[xr + 1U] = 0x00U; /* data fork */
        put_be32_local(xt_leaf + xr + 2U, file_id);
        put_be16(xt_leaf + xr + 6U, 18U); /* start FABN */
        put_be16(xt_leaf + xr + 8U, s[3]);
        put_be16(xt_leaf + xr + 10U, c[3]);
    }
}

static void test_apm_and_hfs_hidden_volumes(void) {
    char apm_path[640], out_auto[640], out_fep0[640], all_prefix[640];
    char all_fep0[700], all_fep1[700];
    make_temp_path(apm_path, sizeof(apm_path), "macivory_apm.img");
    make_temp_path(out_auto, sizeof(out_auto), "macivory_apm_auto.raw");
    make_temp_path(out_fep0, sizeof(out_fep0), "macivory_apm_fep0.raw");
    make_temp_path(all_prefix, sizeof(all_prefix), "macivory_apm_all");
    (void)snprintf(all_fep0, sizeof(all_fep0), "%s_fep0.raw", all_prefix);
    (void)snprintf(all_fep1, sizeof(all_fep1), "%s_fep1.raw", all_prefix);

    const uint32_t pages = 80U;
    const size_t fep_bytes = (size_t)pages * 1280U; /* 102,400 bytes */
    uint8_t *fep0_src = (uint8_t *)malloc(fep_bytes);
    uint8_t *fep1_src = (uint8_t *)malloc(fep_bytes);
    assert(fep0_src != NULL && fep1_src != NULL);
    build_synthetic_macivory_fepfs(fep0_src, pages, 0U, 0xA1U);
    build_synthetic_macivory_fepfs(fep1_src, pages, UINT32_C(0x180001C5), 0xB2U);

    /* Total APM image: 64 sectors header + 512 sectors part2 (256 KiB) + 512 sectors part3 (256 KiB) */
    const uint32_t p2_start = 64U, p2_cnt = 512U;
    const uint32_t p3_start = 576U, p3_cnt = 512U;
    const size_t img_bytes = (size_t)(p3_start + p3_cnt) * 512U;
    uint8_t *img = (uint8_t *)calloc(1U, img_bytes);
    assert(img != NULL);

    /* Block 0: DDM "ER" */
    img[0] = 'E'; img[1] = 'R';
    put_be16(img + 2U, 512U);
    put_be32_local(img + 4U, p3_start + p3_cnt);

    /* Block 1..3: APM partition entries */
    uint8_t *pe1 = img + 512U * 1U;
    pe1[0] = 'P'; pe1[1] = 'M';
    put_be32_local(pe1 + 4U, 3U);
    put_be32_local(pe1 + 8U, 1U);
    put_be32_local(pe1 + 12U, 63U);
    memcpy(pe1 + 16U, "Apple", 5U);
    memcpy(pe1 + 48U, "Apple_partition_map", 19U);

    uint8_t *pe2 = img + 512U * 2U;
    pe2[0] = 'P'; pe2[1] = 'M';
    put_be32_local(pe2 + 4U, 3U);
    put_be32_local(pe2 + 8U, p2_start);
    put_be32_local(pe2 + 12U, p2_cnt);
    memcpy(pe2 + 16U, "MacFEP0", 7U);
    memcpy(pe2 + 48U, "Apple_HFS", 9U);

    uint8_t *pe3 = img + 512U * 3U;
    pe3[0] = 'P'; pe3[1] = 'M';
    put_be32_local(pe3 + 4U, 3U);
    put_be32_local(pe3 + 8U, p3_start);
    put_be32_local(pe3 + 12U, p3_cnt);
    memcpy(pe3 + 16U, "MacFEP1", 7U);
    memcpy(pe3 + 48U, "Apple_HFS", 9U);

    build_synthetic_hfs_partition(img + (size_t)p2_start * 512U, (size_t)p2_cnt * 512U,
                                  "FEP0", "MacIvory FEP0", fep0_src, fep_bytes, true);
    build_synthetic_hfs_partition(img + (size_t)p3_start * 512U, (size_t)p3_cnt * 512U,
                                  "FEP1", "MacIvory FEP1", fep1_src, fep_bytes, false);

    FILE *fp = fopen(apm_path, "wb");
    assert(fp != NULL);
    assert(fwrite(img, 1U, img_bytes, fp) == img_bytes);
    assert(fclose(fp) == 0);
    free(img);

    char err[256] = "";
    FepImageInfo info;
    assert(fep_tools_probe(apm_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_MACIVORY_APM);
    assert(info.fep_dpn == UINT32_C(0x180001C5)); /* Auto-selected bootable FEP1 */

    MacIvoryVolumeInfo vols[8];
    size_t nvols = 0U;
    assert(fep_tools_list_macivory_volumes(apm_path, vols, 8U, &nvols, err, sizeof(err)) == IVORY_OK);
    assert(nvols == 2U);
    assert(strcmp(vols[0].hfs_vol_name, "FEP0") == 0);
    assert(strcmp(vols[0].file_name, "MacIvory FEP0") == 0);
    assert(vols[0].is_hidden == true);
    assert(vols[0].extent_count == 4U); /* 3 inline + 1 Extents Overflow B-tree */
    assert(strcmp(vols[1].hfs_vol_name, "FEP1") == 0);
    assert(vols[1].fep_dpn == UINT32_C(0x180001C5));

    /* Default convert (GUI & 2-arg CLI) automatically converts & saves ALL discovered FEP volumes! */
    FepConvertResult cres;
    assert(fep_tools_convert_macivory_ex(apm_path, out_auto, NULL, &cres, err, sizeof(err)) == IVORY_OK);
    assert(cres.count == 2U);
    assert(fep_tools_probe(cres.paths[0], &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.fep_dpn == 0U);
    assert(fep_tools_probe(cres.paths[1], &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.fep_dpn == UINT32_C(0x180001C5));

    /* Explicit --volume FEP0 converts only the 4-extent fragmented hidden file to exact out_fep0 */
    assert(fep_tools_convert_macivory_volume(apm_path, "FEP0", out_fep0, err, sizeof(err)) == IVORY_OK);
    uint8_t *got = (uint8_t *)malloc(fep_bytes);
    assert(got != NULL);
    fp = fopen(out_fep0, "rb");
    assert(fp != NULL);
    assert(fread(got, 1U, fep_bytes, fp) == fep_bytes);
    assert(fclose(fp) == 0);
    assert(memcmp(got, "LABL", 4U) == 0); /* Page 0 restored */
    /* Verify last page (page 79, inside overflow extent 3!) was byte-swapped intact */
    for (uint32_t w = 0U; w < 320U; w++) {
        uint8_t *wp = got + 79U * 1280U + (size_t)w * 4U;
        uint32_t le = (uint32_t)wp[0] | ((uint32_t)wp[1] << 8) |
                      ((uint32_t)wp[2] << 16) | ((uint32_t)wp[3] << 24);
        assert(le == ((0xA1U << 24) | (79U << 12) | w));
    }
    free(got);

    /* Convert all volumes via prefix */
    size_t conv_n = 0U;
    assert(fep_tools_convert_macivory_all(apm_path, all_prefix, &conv_n, err, sizeof(err)) == IVORY_OK);
    assert(conv_n == 2U);
    assert(fep_tools_probe(all_fep0, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(fep_tools_probe(all_fep1, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.fep_dpn == UINT32_C(0x180001C5));

    /* Deduplicating suffix: saving to "<base>_fep0.raw" produces *_fep0.raw and *_fep1.raw (not *_fep0_fep0.raw) */
    FepConvertResult cres2;
    assert(fep_tools_convert_macivory_ex(apm_path, all_fep0, NULL, &cres2, err, sizeof(err)) == IVORY_OK);
    assert(cres2.count == 2U);
    assert(strcmp(cres2.paths[0], all_fep0) == 0);
    assert(strcmp(cres2.paths[1], all_fep1) == 0);

    free(fep0_src);
    free(fep1_src);
    (void)remove(apm_path);
    (void)remove(cres.paths[0]);
    (void)remove(cres.paths[1]);
    (void)remove(out_fep0);
    (void)remove(all_fep0);
    (void)remove(all_fep1);
    printf("PASS: test_apm_and_hfs_hidden_volumes\n");
}

static void test_mister_vhd_roundtrip(void) {
    char raw_src[640], vhd_path[640], raw_dst[640];
    make_temp_path(raw_src, sizeof(raw_src), "mister_src.raw");
    make_temp_path(vhd_path, sizeof(vhd_path), "mister_out.vhd");
    make_temp_path(raw_dst, sizeof(raw_dst), "mister_roundtrip.raw");

    char err[256] = "";
    assert(fep_tools_create_fepfs(raw_src, 2U, err, sizeof(err)) == IVORY_OK);

    FepImageInfo raw_info;
    assert(fep_tools_probe(raw_src, &raw_info, err, sizeof(err)) == IVORY_OK);
    assert(raw_info.format == FEP_IMG_XL1200_FEPFS);
    assert(raw_info.num_entries > 0U);

    /* Export XL1200 .raw -> MiSTer 1536B padded .vhd */
    assert(fep_tools_to_mister_vhd(raw_src, vhd_path, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_to_mister_vhd(vhd_path, raw_dst, err, sizeof(err)) == IVORY_ERR_BAD_FORMAT);

    /* Probe MiSTer .vhd: must detect FEP_IMG_MISTER_VHD and parse directory at 1536B stride */
    FepImageInfo vhd_info;
    assert(fep_tools_probe(vhd_path, &vhd_info, err, sizeof(err)) == IVORY_OK);
    assert(vhd_info.format == FEP_IMG_MISTER_VHD);
    assert(vhd_info.total_pages == raw_info.total_pages);
    assert(vhd_info.file_bytes == raw_info.total_pages * UINT64_C(1536));
    assert(vhd_info.root_dir_dpn == raw_info.root_dir_dpn);
    assert(vhd_info.num_entries == raw_info.num_entries);
    assert(strcmp(vhd_info.entries[0].name, raw_info.entries[0].name) == 0);

    /* Convert MiSTer .vhd -> XL1200 .raw and assert byte-for-byte identity with raw_src */
    FepConvertResult cres;
    assert(fep_tools_convert_macivory_ex(vhd_path, raw_dst, NULL, &cres, err, sizeof(err)) == IVORY_OK);
    assert(cres.count == 1U);
    assert(cres.vols[0].total_pages == raw_info.total_pages);

    FILE *f1 = fopen(raw_src, "rb");
    FILE *f2 = fopen(raw_dst, "rb");
    assert(f1 != NULL && f2 != NULL);
    uint8_t b1[1280], b2[1280];
    for (uint64_t pg = 0U; pg < raw_info.total_pages; pg++) {
        assert(fread(b1, 1U, sizeof(b1), f1) == sizeof(b1));
        assert(fread(b2, 1U, sizeof(b2), f2) == sizeof(b2));
        assert(memcmp(b1, b2, sizeof(b1)) == 0);
    }
    assert(fgetc(f1) == EOF);
    assert(fgetc(f2) == EOF);
    assert(fclose(f1) == 0);
    assert(fclose(f2) == 0);

    (void)remove(raw_src);
    (void)remove(vhd_path);
    (void)remove(raw_dst);
    printf("PASS: test_mister_vhd_roundtrip\n");
}

static uint8_t *read_entire_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    assert(emu_fseek64(fp, 0U, SEEK_END) == 0);
    int64_t sz = emu_ftell64(fp);
    if (sz < 0 || (uint64_t)sz > (uint64_t)SIZE_MAX / 2U) {
        abort();
    }
    rewind(fp);
    size_t len = (size_t)sz;
    uint8_t *buf = (uint8_t *)malloc(len > 0U ? len : 1U);
    assert(buf != NULL);
    if (len > 0U) {
        assert(fread(buf, 1U, len, fp) == len);
    }
    assert(fclose(fp) == 0);
    *out_len = len;
    return buf;
}

static void test_inject_extract_lispm_text(void) {
    /* 1. Exhaustive 256-byte check of si:*unix-translation-table* involution */
    uint8_t all_bytes[256];
    uint8_t expected[256];
    for (uint32_t i = 0U; i < 256U; i++) {
        all_bytes[i] = (uint8_t)i;
        expected[i] = (uint8_t)i;
    }
    expected[0x0AU] = 0x8DU; expected[0x8DU] = 0x0AU; /* LF  <-> Return */
    expected[0x09U] = 0x89U; expected[0x89U] = 0x09U; /* TAB <-> Tab */
    expected[0x08U] = 0x88U; expected[0x88U] = 0x08U; /* BS  <-> Backspace */
    expected[0x0CU] = 0x8CU; expected[0x8CU] = 0x0CU; /* FF  <-> Page */
    expected[0x0DU] = 0x8AU; expected[0x8AU] = 0x0DU; /* CR  <-> Line */
    expected[0x7FU] = 0x87U; expected[0x87U] = 0x7FU; /* DEL <-> Rubout */

    fep_tools_translate_lispm_text(all_bytes, sizeof(all_bytes));
    assert(memcmp(all_bytes, expected, sizeof(all_bytes)) == 0);
    /* Explicitly assert Symbolics LispM math/special bytes pass through untouched */
    assert(all_bytes[0x1CU] == 0x1CU);
    assert(all_bytes[0x1DU] == 0x1DU);
    assert(all_bytes[0x18U] == 0x18U);
    assert(all_bytes[0x19U] == 0x19U);
    /* Applying a second time restores original 0..255 identically */
    fep_tools_translate_lispm_text(all_bytes, sizeof(all_bytes));
    for (uint32_t i = 0U; i < 256U; i++) {
        assert(all_bytes[i] == (uint8_t)i);
    }

    /* 2. Multi-page FEPFS --inject --text -> raw verify -> --extract --text roundtrip */
    char disk_path[640], host_in[640], raw_out[640], text_out[640];
    make_temp_path(disk_path, sizeof(disk_path), "test_lispm_text_disk.raw");
    make_temp_path(host_in, sizeof(host_in), "test_lispm_text_in.lisp");
    make_temp_path(raw_out, sizeof(raw_out), "test_lispm_text_raw.bin");
    make_temp_path(text_out, sizeof(text_out), "test_lispm_text_out.lisp");

    char err[256] = "";
    assert(fep_tools_create_fepfs(disk_path, 4U, err, sizeof(err)) == IVORY_OK);

    const char *snippet =
        ";;; -*- Mode: LISP; Package: USER; Base: 10 -*-\n"
        "(defun check-sym (a b)\n"
        "\t;; Embedded LispM bytes: \x1c \x1d \x18 \x19 and controls:\x08\x0c\x0d\x7f\n"
        "  (and (\x1c a b) (\x1d b a)))\n";
    size_t snip_len = strlen(snippet);
    size_t total_len = snip_len * 20U; /* > 2560 bytes -> spans 3 FEPFS 1280B pages */
    uint8_t *orig = (uint8_t *)malloc(total_len);
    assert(orig != NULL);
    for (size_t i = 0U; i < 20U; i++) {
        memcpy(orig + i * snip_len, snippet, snip_len);
    }

    FILE *fp = fopen(host_in, "wb");
    assert(fp != NULL);
    assert(fwrite(orig, 1U, total_len, fp) == total_len);
    assert(fclose(fp) == 0);

    assert(fep_tools_inject_file_ex(disk_path, host_in, "LISPM-TEXT", "LISP", 1U,
                                    true, err, sizeof(err)) == IVORY_OK);

    /* Extract raw (untranslated): must contain LispM control bytes & intact 0x1C/0x1D/0x18/0x19 */
    assert(fep_tools_extract_file_ex(disk_path, "LISPM-TEXT", "LISP", 1U, raw_out,
                                     false, err, sizeof(err)) == IVORY_OK);
    size_t raw_len = 0U;
    uint8_t *raw_got = read_entire_file(raw_out, &raw_len);
    assert(raw_len == total_len);

    uint8_t *expected_raw = (uint8_t *)malloc(total_len);
    assert(expected_raw != NULL);
    memcpy(expected_raw, orig, total_len);
    fep_tools_translate_lispm_text(expected_raw, total_len);
    assert(memcmp(raw_got, expected_raw, total_len) == 0);
    /* Verify LF became 0x8D, TAB became 0x89, and raw 0x1C/0x1D/0x18/0x19 survived */
    assert(memchr(raw_got, 0x0A, raw_len) == NULL);
    assert(memchr(raw_got, 0x8D, raw_len) != NULL);
    assert(memchr(raw_got, 0x89, raw_len) != NULL);
    assert(memchr(raw_got, 0x88, raw_len) != NULL);
    assert(memchr(raw_got, 0x8C, raw_len) != NULL);
    assert(memchr(raw_got, 0x8A, raw_len) != NULL);
    assert(memchr(raw_got, 0x87, raw_len) != NULL);
    assert(memchr(raw_got, 0x1C, raw_len) != NULL);
    assert(memchr(raw_got, 0x1D, raw_len) != NULL);
    assert(memchr(raw_got, 0x18, raw_len) != NULL);
    assert(memchr(raw_got, 0x19, raw_len) != NULL);

    /* Extract with translate_lispm_text = true: must match original Unix bytes identically */
    assert(fep_tools_extract_file_ex(disk_path, "LISPM-TEXT", "LISP", 1U, text_out,
                                     true, err, sizeof(err)) == IVORY_OK);
    size_t text_len = 0U;
    uint8_t *text_got = read_entire_file(text_out, &text_len);
    assert(text_len == total_len);
    assert(memcmp(text_got, orig, total_len) == 0);

    free(orig);
    free(expected_raw);
    free(raw_got);
    free(text_got);
    (void)remove(disk_path);
    (void)remove(host_in);
    (void)remove(raw_out);
    (void)remove(text_out);
    printf("PASS: test_inject_extract_lispm_text\n");
}

typedef struct ParsedElFile {
    char     header[256];
    uint8_t *data;
    size_t   len;
    size_t   blok_count;
    size_t   first_blok_len;
} ParsedElFile;

static void parse_el_file(const uint8_t *tape, size_t tape_len, size_t *pos,
                          ParsedElFile *out) {
    memset(out, 0, sizeof(*out));
    assert(*pos + 5U <= tape_len);
    assert(memcmp(tape + *pos, "FILE ", 5U) == 0);
    *pos += 5U;

    size_t hstart = *pos;
    while (*pos < tape_len && tape[*pos] != 0x8DU) {
        (*pos)++;
    }
    assert(*pos < tape_len && tape[*pos] == 0x8DU);
    size_t hlen = *pos - hstart;
    assert(hlen < sizeof(out->header));
    memcpy(out->header, tape + hstart, hlen);
    out->header[hlen] = '\0';
    (*pos)++; /* consume 0x8D */

    size_t cap = 0U;
    for (;;) {
        assert(*pos + 4U <= tape_len);
        if (memcmp(tape + *pos, "EOF ", 4U) == 0) {
            *pos += 4U;
            break;
        }
        assert(*pos + 16U <= tape_len);
        assert(memcmp(tape + *pos, "BLOK", 4U) == 0);
        size_t chunk_len = 0U;
        for (size_t d = 0U; d < 12U; d++) {
            uint8_t c = tape[*pos + 4U + d];
            assert(c >= '0' && c <= '9');
            chunk_len = chunk_len * 10U + (size_t)(c - '0');
        }
        assert(chunk_len > 0U && chunk_len <= 4096U);
        *pos += 16U;
        assert(*pos + chunk_len <= tape_len);

        if (out->blok_count == 0U) {
            out->first_blok_len = chunk_len;
        }
        out->blok_count++;

        if (out->len + chunk_len > cap) {
            size_t ncap = (cap == 0U) ? 4096U : cap;
            while (ncap < out->len + chunk_len) {
                ncap *= 2U;
            }
            uint8_t *nd = (uint8_t *)realloc(out->data, ncap);
            assert(nd != NULL);
            out->data = nd;
            cap = ncap;
        }
        memcpy(out->data + out->len, tape + *pos, chunk_len);
        out->len += chunk_len;
        *pos += chunk_len;
    }
}

static void test_create_dist_tape(void) {
    char manifest_path[640], bad_manifest_path[640], empty_manifest_path[640];
    char text_path[640], bin8_path[640], bin16_path[640], odd_bin16_path[640];
    char tape_path[640];

    make_temp_path(manifest_path, sizeof(manifest_path), "test_dist_manifest.tsv");
    make_temp_path(bad_manifest_path, sizeof(bad_manifest_path), "test_dist_bad.tsv");
    make_temp_path(empty_manifest_path, sizeof(empty_manifest_path), "test_dist_empty.tsv");
    make_temp_path(text_path, sizeof(text_path), "test_dist_text.lisp");
    make_temp_path(bin8_path, sizeof(bin8_path), "test_dist_bin8.dat");
    make_temp_path(bin16_path, sizeof(bin16_path), "test_dist_bin16.ibin");
    make_temp_path(odd_bin16_path, sizeof(odd_bin16_path), "test_dist_odd.ibin");
    make_temp_path(tape_path, sizeof(tape_path), "test_dist_out.tape");

    /* 1. Create >4096B text payload with Unix controls + raw 0x1C/0x1D/0x18/0x19 */
    const char *line_pat =
        ";;; Test LispM line\twith tab\x08\x0c\x0d\x7f and raw \x1c \x1d \x18 \x19 bytes\n";
    size_t pat_len = strlen(line_pat);
    size_t text_reps = (5000U / pat_len) + 1U;
    size_t text_bytes = pat_len * text_reps;
    assert(text_bytes > 4096U);
    uint8_t *text_src = (uint8_t *)malloc(text_bytes);
    assert(text_src != NULL);
    for (size_t i = 0U; i < text_reps; i++) {
        memcpy(text_src + i * pat_len, line_pat, pat_len);
    }
    FILE *fp = fopen(text_path, "wb");
    assert(fp != NULL);
    assert(fwrite(text_src, 1U, text_bytes, fp) == text_bytes);
    assert(fclose(fp) == 0);

    /* 2. Create 513B bin8 payload containing all 256 byte values (no translation allowed) */
    uint8_t bin8_src[513];
    for (size_t i = 0U; i < sizeof(bin8_src); i++) {
        bin8_src[i] = (uint8_t)(i & 0xFFU);
    }
    fp = fopen(bin8_path, "wb");
    assert(fp != NULL);
    assert(fwrite(bin8_src, 1U, sizeof(bin8_src), fp) == sizeof(bin8_src));
    assert(fclose(fp) == 0);

    /* 3. Create 4200B (>4096B, even) bin16 payload with authentic LE Ivory IBIN header bytes */
    uint8_t bin16_src[4200];
    bin16_src[0] = 0x13U; bin16_src[1] = 0xF0U;
    bin16_src[2] = 0x05U; bin16_src[3] = 0x00U;
    bin16_src[4] = 0x12U; bin16_src[5] = 0xF0U;
    for (size_t i = 6U; i < sizeof(bin16_src); i++) {
        bin16_src[i] = (uint8_t)((i * 73U + 19U) & 0xFFU);
    }
    fp = fopen(bin16_path, "wb");
    assert(fp != NULL);
    assert(fwrite(bin16_src, 1U, sizeof(bin16_src), fp) == sizeof(bin16_src));
    assert(fclose(fp) == 0);

    /* 4. Write manifest with comments, blank lines, CRLF, and 2 distinct systems */
    fp = fopen(manifest_path, "wb");
    assert(fp != NULL);
    fprintf(fp, "# Comment line should be skipped\r\n");
    fprintf(fp, "   \r\n");
    fprintf(fp, "SYS:XL1200-EMU;IVPV.LISP\t%s\ttext\txl1200-emu\r\n", text_path);
    fprintf(fp, "SYS:XL1200-PATCHES;RAW.BIN\t%s\tbin8\tXL1200-PATCHES\n", bin8_path);
    fprintf(fp, "SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN\t%s\tbin16\t:XL1200-PATCHES\n", bin16_path);
    assert(fclose(fp) == 0);

    char err[256] = "";
    assert(fep_tools_create_dist_tape(manifest_path, tape_path, "XL1200 Unit Test Tape",
                                      err, sizeof(err)) == IVORY_OK);

    size_t tape_len = 0U;
    uint8_t *tape = read_entire_file(tape_path, &tape_len);

    /* Verify exact EMBEDDED-LENGTH-STREAM VERSION 1 sentinel */
    static const uint8_t sentinel[] =
        "EMBEDDED-LENGTH-STREAM VERSION 1\x8d" "END\x8d";
    const size_t sent_len = sizeof(sentinel) - 1U;
    assert(tape_len > sent_len);
    assert(memcmp(tape, sentinel, sent_len) == 0);
    size_t pos = sent_len;

    /* Verify FILE Files on this tape 3-element s-expression */
    ParsedElFile dir_file;
    parse_el_file(tape, tape_len, &pos, &dir_file);
    assert(strcmp(dir_file.header, "Files on this tape") == 0);
    assert(memchr(dir_file.data, 0x8D, dir_file.len) != NULL);
    assert(memchr(dir_file.data, 0x0A, dir_file.len) == NULL);
    fep_tools_translate_lispm_text(dir_file.data, dir_file.len);
    char *dir_str = (char *)malloc(dir_file.len + 1U);
    assert(dir_str != NULL);
    memcpy(dir_str, dir_file.data, dir_file.len);
    dir_str[dir_file.len] = '\0';
    assert(strstr(dir_str, "\"SYS:XL1200-EMU;IVPV.LISP\"") != NULL);
    assert(strstr(dir_str, "\"SYS:XL1200-PATCHES;RAW.BIN\"") != NULL);
    assert(strstr(dir_str, "\"SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN\"") != NULL);
    assert(strstr(dir_str, "(XL1200-EMU NIL NIL)") != NULL);
    assert(strstr(dir_str, "(XL1200-PATCHES NIL NIL)") != NULL);
    assert(strstr(dir_str, "(\"SYS:XL1200-EMU;IVPV.LISP\" :XL1200-EMU)") != NULL);
    assert(strstr(dir_str, "(\"SYS:XL1200-PATCHES;RAW.BIN\" :XL1200-PATCHES)") != NULL);
    assert(strstr(dir_str, "(\"SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN\" :XL1200-PATCHES)") != NULL);
    free(dir_str);
    free(dir_file.data);

    /* File 1: text (>4096 B) */
    ParsedElFile attr1, data1;
    parse_el_file(tape, tape_len, &pos, &attr1);
    assert(strcmp(attr1.header, "ATTRIBUTES-File SYS:XL1200-EMU;IVPV.LISP") == 0);
    fep_tools_translate_lispm_text(attr1.data, attr1.len);
    char *a1 = (char *)malloc(attr1.len + 1U);
    assert(a1 != NULL);
    memcpy(a1, attr1.data, attr1.len);
    a1[attr1.len] = '\0';
    assert(strstr(a1, "#S(DIS:FILE-ATTRIBUTE-INFO-V-1") != NULL);
    assert(strstr(a1, ":REEL-TITLE \"XL1200 Unit Test Tape\"") != NULL);
    assert(strstr(a1, ":ORIGINAL-PATHNAME #P\"SYS:XL1200-EMU;IVPV.LISP\"") != NULL);
    assert(strstr(a1, ":ELEMENT-TYPE CHARACTER") != NULL);
    assert(strstr(a1, ":COMPRESSION") == NULL);
    char expect_len1[64];
    snprintf(expect_len1, sizeof(expect_len1), ":LENGTH-IN-BYTES %zu)", text_bytes);
    assert(strstr(a1, expect_len1) != NULL);
    free(a1);
    free(attr1.data);

    parse_el_file(tape, tape_len, &pos, &data1);
    assert(strcmp(data1.header, "File SYS:XL1200-EMU;IVPV.LISP") == 0);
    assert(data1.len == text_bytes);
    assert(data1.blok_count >= 2U);
    assert(data1.first_blok_len == 4096U);
    assert(memchr(data1.data, 0x0A, data1.len) == NULL);
    assert(memchr(data1.data, 0x8D, data1.len) != NULL);
    assert(memchr(data1.data, 0x1C, data1.len) != NULL);
    assert(memchr(data1.data, 0x1D, data1.len) != NULL);
    assert(memchr(data1.data, 0x18, data1.len) != NULL);
    assert(memchr(data1.data, 0x19, data1.len) != NULL);
    fep_tools_translate_lispm_text(data1.data, data1.len);
    assert(memcmp(data1.data, text_src, text_bytes) == 0);
    free(data1.data);

    /* File 2: bin8 (513 B) */
    ParsedElFile attr2, data2;
    parse_el_file(tape, tape_len, &pos, &attr2);
    assert(strcmp(attr2.header, "ATTRIBUTES-File SYS:XL1200-PATCHES;RAW.BIN") == 0);
    fep_tools_translate_lispm_text(attr2.data, attr2.len);
    char *a2 = (char *)malloc(attr2.len + 1U);
    assert(a2 != NULL);
    memcpy(a2, attr2.data, attr2.len);
    a2[attr2.len] = '\0';
    assert(strstr(a2, "#S(DIS:FILE-ATTRIBUTE-INFO-V-1") != NULL);
    assert(strstr(a2, ":ELEMENT-TYPE (LISP:UNSIGNED-BYTE 8)") != NULL);
    assert(strstr(a2, ":LENGTH-IN-BYTES 513)") != NULL);
    assert(strstr(a2, ":COMPRESSION") == NULL);
    free(a2);
    free(attr2.data);

    parse_el_file(tape, tape_len, &pos, &data2);
    assert(strcmp(data2.header, "File SYS:XL1200-PATCHES;RAW.BIN") == 0);
    assert(data2.len == sizeof(bin8_src));
    assert(data2.blok_count == 1U);
    assert(memcmp(data2.data, bin8_src, sizeof(bin8_src)) == 0);
    free(data2.data);

    /* File 3: bin16 (4200 B -> :LENGTH-IN-BYTES 2100 halfwords, >4096B -> 2 BLOKs, verbatim LE) */
    ParsedElFile attr3, data3;
    parse_el_file(tape, tape_len, &pos, &attr3);
    assert(strcmp(attr3.header, "ATTRIBUTES-File SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN") == 0);
    fep_tools_translate_lispm_text(attr3.data, attr3.len);
    char *a3 = (char *)malloc(attr3.len + 1U);
    assert(a3 != NULL);
    memcpy(a3, attr3.data, attr3.len);
    a3[attr3.len] = '\0';
    assert(strstr(a3, "#S(DIS:FILE-ATTRIBUTE-INFO-V-1") != NULL);
    assert(strstr(a3, ":ELEMENT-TYPE (LISP:UNSIGNED-BYTE 16)") != NULL);
    assert(strstr(a3, ":LENGTH-IN-BYTES 2100)") != NULL);
    assert(strstr(a3, ":COMPRESSION") == NULL);
    free(a3);
    free(attr3.data);

    parse_el_file(tape, tape_len, &pos, &data3);
    assert(strcmp(data3.header, "File SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN") == 0);
    assert(data3.len == sizeof(bin16_src));
    assert(data3.blok_count == 2U);
    assert(data3.first_blok_len == 4096U);
    assert(memcmp(data3.data, bin16_src, sizeof(bin16_src)) == 0);
    free(data3.data);

    /* Exact EOV trailer immediately following final EOF */
    assert(pos + 4U == tape_len);
    assert(memcmp(tape + pos, "EOV ", 4U) == 0);
    free(tape);

    /* Error cases: odd-length bin16 rejected; empty manifest rejected */
    fp = fopen(odd_bin16_path, "wb");
    assert(fp != NULL);
    assert(fwrite("12345", 1U, 5U, fp) == 5U);
    assert(fclose(fp) == 0);
    fp = fopen(bad_manifest_path, "wb");
    assert(fp != NULL);
    fprintf(fp, "SYS:TEST;ODD.IBIN\t%s\tbin16\tTEST\n", odd_bin16_path);
    assert(fclose(fp) == 0);
    assert(fep_tools_create_dist_tape(bad_manifest_path, tape_path, NULL, err, sizeof(err))
           == IVORY_ERR_BAD_FORMAT);
    assert(err[0] != '\0');

    fp = fopen(empty_manifest_path, "wb");
    assert(fp != NULL);
    fprintf(fp, "# only comments\n\n");
    assert(fclose(fp) == 0);
    assert(fep_tools_create_dist_tape(empty_manifest_path, tape_path, NULL, err, sizeof(err))
           == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');

    free(text_src);
    (void)remove(manifest_path);
    (void)remove(bad_manifest_path);
    (void)remove(empty_manifest_path);
    (void)remove(text_path);
    (void)remove(bin8_path);
    (void)remove(bin16_path);
    (void)remove(odd_bin16_path);
    (void)remove(tape_path);
    printf("PASS: test_create_dist_tape\n");
}

static void test_wrap_simh_tap(void) {
    char raw_path[640], tap_path[640], tap512_path[640];
    make_temp_path(raw_path, sizeof(raw_path), "test_wrap_in.tape");
    make_temp_path(tap_path, sizeof(tap_path), "test_wrap_8192.tap");
    make_temp_path(tap512_path, sizeof(tap512_path), "test_wrap_512.tap");

    /* 2 full 8192-byte records + 1 odd 5-byte record = 16389 bytes */
    const size_t raw_len = 8192U * 2U + 5U;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    assert(raw != NULL);
    for (size_t i = 0U; i < raw_len; i++) {
        raw[i] = (uint8_t)((i * 29U + 7U) & 0xFFU);
    }
    FILE *fp = fopen(raw_path, "wb");
    assert(fp != NULL);
    assert(fwrite(raw, 1U, raw_len, fp) == raw_len);
    assert(fclose(fp) == 0);

    char err[256] = "";
    /* Default record_bytes == 0 -> 8192 */
    assert(fep_tools_wrap_simh_tap(raw_path, tap_path, 0U, err, sizeof(err)) == IVORY_OK);

    FepImageInfo info;
    assert(fep_tools_probe(tap_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_SIMH_TAP);
    assert(fep_inspect_image(tap_path) == 0);

    size_t tap_len = 0U;
    uint8_t *tap = read_entire_file(tap_path, &tap_len);
    /* Expected size: 2*(4+8192+4) + (4+5+1+4) + 4(EOF) + 4(EOM) = 16422 */
    assert(tap_len == 2U * (8U + 8192U) + (8U + 6U) + 8U);

    size_t off = 0U;
    uint8_t *unwrapped = (uint8_t *)malloc(raw_len);
    assert(unwrapped != NULL);
    size_t out_pos = 0U;

    const uint32_t expect_lens[3] = { 8192U, 8192U, 5U };
    for (int r = 0; r < 3; r++) {
        uint32_t hdr = read_le32(tap + off);
        assert(hdr == expect_lens[r]);
        off += 4U;
        memcpy(unwrapped + out_pos, tap + off, hdr);
        out_pos += hdr;
        off += hdr;
        if ((hdr & 1U) != 0U) {
            /* Odd-length record must have 1 zero padding byte */
            assert(tap[off] == 0x00U);
            off += 1U;
        }
        uint32_t trl = read_le32(tap + off);
        assert(trl == hdr);
        off += 4U;
    }
    assert(out_pos == raw_len);
    assert(memcmp(unwrapped, raw, raw_len) == 0);

    /* EOF filemark (0x00000000) followed by EOM (0xFFFFFFFF) */
    assert(read_le32(tap + off) == 0x00000000U);
    off += 4U;
    assert(read_le32(tap + off) == 0xFFFFFFFFU);
    off += 4U;
    assert(off == tap_len);

    /* Custom 512-byte record size + invalid bounds checks */
    assert(fep_tools_wrap_simh_tap(raw_path, tap512_path, 512U, err, sizeof(err)) == IVORY_OK);
    assert(fep_inspect_image(tap512_path) == 0);
    assert(fep_tools_wrap_simh_tap(raw_path, tap512_path, 256U, err, sizeof(err))
           == IVORY_ERR_INVALID_ARG);
    assert(fep_tools_wrap_simh_tap(raw_path, tap512_path, 65537U, err, sizeof(err))
           == IVORY_ERR_INVALID_ARG);

    free(raw);
    free(tap);
    free(unwrapped);
    (void)remove(raw_path);
    (void)remove(tap_path);
    (void)remove(tap512_path);
    printf("PASS: test_wrap_simh_tap\n");
}

static void test_create_drive_presets(void) {
    char xt_path[640], mx_fep_path[640], mx_blk_path[640];
    make_temp_path(xt_path, sizeof(xt_path), "test_preset_xt8760e.raw");
    make_temp_path(mx_fep_path, sizeof(mx_fep_path), "test_preset_maxtor_fep.raw");
    make_temp_path(mx_blk_path, sizeof(mx_blk_path), "test_preset_maxtor_blk.raw");

    char err[256] = "";
    /* Unknown preset id must fail cleanly */
    assert(fep_tools_create_preset(xt_path, "no-such-drive", true, err, sizeof(err))
           == IVORY_ERR_INVALID_ARG);
    assert(err[0] != '\0');

    /* ESDI preset: xt8760e (1632 x 15 x 23 = 563,040 pages) */
    assert(fep_tools_create_preset(xt_path, "xt8760e", true, err, sizeof(err)) == IVORY_OK);
    FepImageInfo info;
    assert(fep_tools_probe(xt_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.cylinders == 1632U && info.heads == 15U && info.pages_per_track == 23U);
    assert(info.total_pages == UINT64_C(563040));
    assert(info.file_bytes == UINT64_C(563040) * (uint64_t)PAGE_BYTES);

    FILE *fp = fopen(xt_path, "rb");
    assert(fp != NULL);
    uint8_t labl[PAGE_BYTES];
    assert(fread(labl, 1U, sizeof(labl), fp) == sizeof(labl));
    assert(fclose(fp) == 0);
    assert(strcmp((const char *)(labl + 16U * 4U), "MAXTOR XT-8760E") == 0);

    /* SCSI preset: maxtor4000s (984,672 pages) — FEPFS & blank */
    assert(fep_tools_create_preset(mx_fep_path, "maxtor4000s", true, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_probe(mx_fep_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_XL1200_FEPFS);
    assert(info.total_pages == UINT64_C(984672));
    assert(info.file_bytes == UINT64_C(984672) * (uint64_t)PAGE_BYTES);

    assert(fep_tools_create_preset(mx_blk_path, "maxtor4000s", false, err, sizeof(err)) == IVORY_OK);
    assert(fep_tools_probe(mx_blk_path, &info, err, sizeof(err)) == IVORY_OK);
    assert(info.format == FEP_IMG_BLANK_1280B);
    assert(info.total_pages == UINT64_C(984672));
    assert(info.file_bytes == UINT64_C(984672) * (uint64_t)PAGE_BYTES);

    (void)remove(xt_path);
    (void)remove(mx_fep_path);
    (void)remove(mx_blk_path);
    printf("PASS: test_create_drive_presets\n");
}

int main(void) {
    test_macivory_conversion();
    test_create_blank_disk();
    test_create_initial_fepfs();
    test_create_blank_tape_and_info();
    test_8gb_sparse_fepfs_and_info();
    test_fep_tools_api();
    test_create_drive_presets();
    test_inject_and_extract_roundtrip();
    test_inject_extract_lispm_text();
    test_create_dist_tape();
    test_wrap_simh_tap();
    test_apm_and_hfs_hidden_volumes();
    test_mister_vhd_roundtrip();
    test_error_cases();
    printf("ALL FEP CONVERT TESTS PASSED\n");
    return 0;
}
