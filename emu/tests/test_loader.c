/*
 * SPDX-License-Identifier: MIT
 *
 * test_loader.c — Tests for authentic IFEP prom sectioned loader
 */

#include "emu_os.h"
#include "ivory_shell.h"
#include "test_rom_fixture.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static IvoryStatus load_repo_ifep(const char *rel_path, IfepImage *out) {
    char alt[512];
    IvoryStatus st = ifep_load_file(rel_path, out);
    if (st != IVORY_ERR_IO) {
        return st;
    }
    snprintf(alt, sizeof(alt), "../%s", rel_path);
    return ifep_load_file(alt, out);
}

static bool test_fep330_rom_dump(void) {
    char lo[512];
    char hi[512];
    if (!test_find_fep330_rom(lo, sizeof(lo), hi, sizeof(hi))) {
        TEST_SKIP_NO_ROM("test_fep330_rom_dump");
        return false;
    }
    IfepImage img;
    IvoryStatus st = ifep_load_rom_files(lo, hi[0] != '\0' ? hi : NULL, &img);
    assert(st == IVORY_OK);
    assert(strcmp(img.magic, "IFEP promJ") == 0);
    assert(img.prom_version == 330U);
    assert(img.checksums_verified);
    assert(img.num_sections == 2U);
    assert(img.total_words == 25068U);
    assert(img.entry_vma == UINT32_C(0xF8007162));

    /* Section 0: 0xF8001088..0xF80071F2 (24,938 words) */
    assert(img.sections[0].vma_base == UINT32_C(0xF8001088));
    assert(img.sections[0].word_count == 24938U);
    assert(img.sections[0].vma_base + img.sections[0].word_count == UINT32_C(0xF80071F2));

    /* Section 1: 0xF8001000..0xF8001082 (130 words) */
    assert(img.sections[1].vma_base == UINT32_C(0xF8001000));
    assert(img.sections[1].word_count == 130U);
    assert(img.sections[1].vma_base + img.sections[1].word_count == UINT32_C(0xF8001082));

    /* Word at 0xF8007164 is DTP_EXTERNAL_VALUE_CELL_POINTER 0xFFFE0001 */
    const IvoryWord *w = ifep_lookup_vma(&img, UINT32_C(0xF8007164));
    assert(w != NULL);
    assert(w->q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER);
    assert(w->q.pointer == UINT32_C(0xFFFE0001));
    assert(w->q.cdr_code == IVORY_CDR_JUMP);

    /* Verify ifep_install maps Zone 31 VMA=PMA addresses properly */
    IvoryMem mem;
    memset(&mem, 0, sizeof(mem));
    mem.ram_words = 0x20000U;
    mem.ram = (IvoryWord *)calloc(mem.ram_words, sizeof(IvoryWord));
    assert(mem.ram != NULL);

    st = ifep_install(&img, &mem);
    assert(st == IVORY_OK);
    assert(mem.ram[0x00007164U].q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER);
    assert(mem.ram[0x00007164U].q.pointer == UINT32_C(0xFFFE0001));
    /* BOOT-DEVICE-PROM-VERSION (+0x36 from *BOOT-SPY-BLOCK-ADDRESS* = 0xF8000F00) */
    mem.boot_comm[7] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000F00));
    st = ifep_install(&img, &mem);
    assert(st == IVORY_OK);
    assert(mem.ram[0x00000F36U].q.data_type == DTP_FIXNUM);
    assert(mem.ram[0x00000F36U].q.pointer == 330U);

    free(mem.ram);
    ifep_free(&img);
    printf("PASS: test_fep330_rom_dump (%s)\n", hi[0] != '\0' ? "split 115988+115989" : "combined");

    /* When both forms are available, the split pair must equal the combined dump. */
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", lo);
    char *slash = strrchr(dir, '/');
    if (hi[0] != '\0' && slash) {
        char combined[600];
        *slash = '\0';
        snprintf(combined, sizeof(combined), "%s/rom.dump", dir);
        if (test_fixture_file_exists(combined)) {
            IfepImage a;
            IfepImage b;
            assert(ifep_load_rom_files(lo, hi, &a) == IVORY_OK);
            assert(ifep_load_file(combined, &b) == IVORY_OK);
            assert(a.num_sections == b.num_sections && a.entry_vma == b.entry_vma &&
                   a.total_words == b.total_words);
            for (size_t i = 0; i < a.num_sections; i++) {
                assert(a.sections[i].vma_base == b.sections[i].vma_base);
                assert(a.sections[i].word_count == b.sections[i].word_count);
                assert(memcmp(a.sections[i].words, b.sections[i].words,
                              a.sections[i].word_count * sizeof(IvoryWord)) == 0);
            }
            ifep_free(&a);
            ifep_free(&b);
            printf("PASS: split 115988+115989 == combined rom.dump\n");
        }
    }
    return true;
}

static void test_ifep_kernel(void) {
    char path[512];
    if (!test_find_asset("docs/reference/macivory/fep/IFEP-Kernel", path, sizeof(path))) {
        printf("SKIP: test_ifep_kernel (IFEP-Kernel not present; see scripts/fetch-assets.sh)\n");
        return;
    }
    IfepImage img;
    IvoryStatus st = load_repo_ifep(path, &img);
    assert(st == IVORY_OK);
    assert(strcmp(img.magic, "IFEP promH") == 0);
    assert(img.checksums_verified);
    assert(img.num_sections == 3U);
    assert(img.total_words == 49005U);
    assert(img.entry_vma == UINT32_C(0xF8017F9F));

    ifep_free(&img);
    printf("PASS: test_ifep_kernel\n");
}

static void test_solstice_device_prom(void) {
    char path[512];
    if (!test_find_asset("genera-original/sun/sun-ux-support/ifep/solstice-device.prom", path,
                         sizeof(path))) {
        printf("SKIP: test_solstice_device_prom (solstice-device.prom not present)\n");
        return;
    }
    IfepImage img;
    IvoryStatus st = load_repo_ifep(path, &img);
    assert(st == IVORY_OK);
    assert(strcmp(img.magic, "IFEP promE") == 0);
    assert(img.checksums_verified);
    assert(img.num_sections == 2U);
    assert(img.total_words == 18452U);
    assert(img.entry_vma == UINT32_C(0xF8005816));

    ifep_free(&img);
    printf("PASS: test_solstice_device_prom\n");
}

static void test_error_handling(void) {
    IfepImage img;
    uint8_t bad_magic[64] = {0};
    memcpy(bad_magic, "NOT_IFEP_0", 10U);
    assert(ifep_load_buffer(bad_magic, sizeof(bad_magic), &img) == IVORY_ERR_BAD_FORMAT);

    /* Minimal valid 1-word IFEP image with 9-byte "IFEP prom" + LE u32@9 = 330 (0x014A) */
    uint8_t buf[30U + 8U + 5U + 4U + 8U];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "IFEP prom", 9U);
    buf[9] = 0x4AU; buf[10] = 0x01U; buf[11] = 0x00U; buf[12] = 0x00U;
    /* Section: vma=0xF8001000, count=1 */
    buf[30] = 0x00; buf[31] = 0x10; buf[32] = 0x00; buf[33] = 0xF8;
    buf[34] = 0x01; buf[35] = 0x00; buf[36] = 0x00; buf[37] = 0x00;
    /* Word: pointer=0x01020304, tag=0x08 */
    buf[38] = 0x04; buf[39] = 0x03; buf[40] = 0x02; buf[41] = 0x01; buf[42] = 0x08;
    /* Checksum: 4+3+2+1+8 = 18 = 0x12 */
    buf[43] = 0x12;
    /* Footer: entry=0xF8001000, sentinel=0xFFFFFFFF */
    buf[47] = 0x00; buf[48] = 0x10; buf[49] = 0x00; buf[50] = 0xF8;
    buf[51] = 0xFF; buf[52] = 0xFF; buf[53] = 0xFF; buf[54] = 0xFF;

    assert(ifep_load_buffer(buf, sizeof(buf), &img) == IVORY_OK);
    assert(img.prom_version == 330U);
    assert(img.entry_vma == UINT32_C(0xF8001000));
    assert(img.sections[0].words[0].q.pointer == UINT32_C(0x01020304));
    assert(img.sections[0].words[0].q.data_type == DTP_FIXNUM);
    ifep_free(&img);

    /* Alternate numeric u32@9 version (331 = 0x014B) parses cleanly */
    buf[9] = 0x4BU; buf[10] = 0x01U;
    assert(ifep_load_buffer(buf, sizeof(buf), &img) == IVORY_OK);
    assert(img.prom_version == 331U);
    ifep_free(&img);
    buf[9] = 0x4AU;

    /* Corrupt checksum */
    buf[43] = 0x13;
    assert(ifep_load_buffer(buf, sizeof(buf), &img) == IVORY_ERR_BAD_CHECKSUM);

    /* Truncated buffer */
    assert(ifep_load_buffer(buf, 20U, &img) == IVORY_ERR_BAD_FORMAT);

    printf("PASS: test_error_handling\n");
}

/* Build a valid single-section IFEP image larger than one 64 KiB EPROM so it
 * spans the 115988/115989 chip boundary (file-format test data, not guest code). */
#define SPLIT_TEST_WORDS 13200U
static uint8_t *make_spanning_ifep(size_t *out_len) {
    size_t len = IFEP_HEADER_BYTES + 8U + (size_t)SPLIT_TEST_WORDS * 5U + 4U + 8U;
    uint8_t *b = (uint8_t *)calloc(1U, len);
    assert(b != NULL);
    memcpy(b, "IFEP promJ", 10U);
    size_t o = IFEP_HEADER_BYTES;
    uint32_t vals[2] = { UINT32_C(0xF8001000), SPLIT_TEST_WORDS };
    for (int k = 0; k < 2; k++) {
        for (int j = 0; j < 4; j++) {
            b[o++] = (uint8_t)(vals[k] >> (8 * j));
        }
    }
    uint32_t sum = 0U;
    for (uint32_t i = 0; i < SPLIT_TEST_WORDS; i++) {
        uint8_t w[5] = { (uint8_t)i, (uint8_t)(i >> 8), (uint8_t)(i >> 16), 0x00U, 0x08U };
        for (int j = 0; j < 5; j++) {
            b[o++] = w[j];
            sum += w[j];
        }
    }
    for (int j = 0; j < 4; j++) {
        b[o++] = (uint8_t)(sum >> (8 * j));
    }
    uint32_t foot[2] = { UINT32_C(0xF8001000), UINT32_C(0xFFFFFFFF) };
    for (int k = 0; k < 2; k++) {
        for (int j = 0; j < 4; j++) {
            b[o++] = (uint8_t)(foot[k] >> (8 * j));
        }
    }
    assert(o == len && len > IFEP_ROM_CHIP_BYTES);
    *out_len = len;
    return b;
}

static void write_file_bytes(const char *path, const uint8_t *buf, size_t len) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(buf, 1U, len, fp) == len);
    fclose(fp);
}

static void test_split_rom_loading(void) {
    size_t len = 0U;
    uint8_t *img_bytes = make_spanning_ifep(&len);
    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    char lo[512];
    char hi[512];
    snprintf(lo, sizeof(lo), "%s/ivory_tmp_115988-t.bin", tmp_dir);
    snprintf(hi, sizeof(hi), "%s/ivory_tmp_115989-t.bin", tmp_dir);
    write_file_bytes(lo, img_bytes, IFEP_ROM_CHIP_BYTES);
    write_file_bytes(hi, img_bytes + IFEP_ROM_CHIP_BYTES, len - IFEP_ROM_CHIP_BYTES);

    IfepImage ref;
    assert(ifep_load_buffer(img_bytes, len, &ref) == IVORY_OK && ref.checksums_verified);

    /* 1. Explicit low + high pair == contiguous image */
    IfepImage a;
    assert(ifep_load_rom_files(lo, hi, &a) == IVORY_OK);
    assert(a.num_sections == 1U && a.total_words == SPLIT_TEST_WORDS && a.entry_vma == ref.entry_vma);
    assert(memcmp(a.sections[0].words, ref.sections[0].words, SPLIT_TEST_WORDS * sizeof(IvoryWord)) == 0);
    ifep_free(&a);

    /* 2. Swapped order is detected (the low chip carries the IFEP header) */
    assert(ifep_load_rom_files(hi, lo, &a) == IVORY_OK && a.total_words == SPLIT_TEST_WORDS);
    ifep_free(&a);

    /* 3. Lone low chip auto-pairs with its 115989 sibling */
    char guess[512];
    assert(ifep_guess_rom_hi_path(lo, guess, sizeof(guess)) && strcmp(guess, hi) == 0);
    assert(ifep_load_rom_files(lo, NULL, &a) == IVORY_OK && a.total_words == SPLIT_TEST_WORDS);
    ifep_free(&a);
    assert(ifep_load_rom_files(lo, "", &a) == IVORY_OK && a.total_words == SPLIT_TEST_WORDS);
    ifep_free(&a);

    /* 4. A short low chip cannot place the high chip at its physical offset */
    write_file_bytes(lo, img_bytes, IFEP_ROM_CHIP_BYTES - 1U);
    assert(ifep_load_rom_files(lo, hi, &a) == IVORY_ERR_BAD_FORMAT);
    write_file_bytes(lo, img_bytes, IFEP_ROM_CHIP_BYTES);

    /* 5. Mismatched pair (corrupt high chip) is rejected by the section checksum */
    uint8_t *bad = (uint8_t *)malloc(len - IFEP_ROM_CHIP_BYTES);
    assert(bad != NULL);
    memcpy(bad, img_bytes + IFEP_ROM_CHIP_BYTES, len - IFEP_ROM_CHIP_BYTES);
    bad[10] ^= 0x5AU;
    write_file_bytes(hi, bad, len - IFEP_ROM_CHIP_BYTES);
    IvoryStatus st = ifep_load_rom_files(lo, hi, &a);
    assert(st == IVORY_ERR_BAD_CHECKSUM || st == IVORY_ERR_BAD_FORMAT);
    free(bad);

    /* 6. Missing high chip file */
    remove(hi);
    assert(ifep_load_rom_files(lo, hi, &a) == IVORY_ERR_IO);
    assert(!ifep_guess_rom_hi_path(lo, guess, sizeof(guess)));

    remove(lo);
    ifep_free(&ref);
    free(img_bytes);
    printf("PASS: test_split_rom_loading\n");
}

int main(void) {
    test_split_rom_loading();
    test_fep330_rom_dump();
    test_ifep_kernel();
    test_solstice_device_prom();
    test_error_handling();
    printf("ALL LOADER TESTS PASSED\n");
    return 0;
}
