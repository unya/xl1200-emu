/*
 * test_loader.c — Tests for authentic IFEP prom sectioned loader
 */

#include "ivory_emu.h"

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

static void test_fep330_rom_dump(void) {
    IfepImage img;
    IvoryStatus st = load_repo_ifep("ivory-fep-roms/fep330/rom.dump", &img);
    assert(st == IVORY_OK);
    assert(strcmp(img.magic, "IFEP promJ") == 0);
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

    free(mem.ram);
    ifep_free(&img);
    printf("PASS: test_fep330_rom_dump\n");
}

static void test_ifep_kernel(void) {
    IfepImage img;
    IvoryStatus st = load_repo_ifep("docs/reference/macivory/fep/IFEP-Kernel", &img);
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
    IfepImage img;
    IvoryStatus st = load_repo_ifep("genera-original/sun/sun-ux-support/ifep/solstice-device.prom", &img);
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

    /* Minimal valid 1-word IFEP image, then corrupt checksum */
    uint8_t buf[30U + 8U + 5U + 4U + 8U];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "IFEP promJ", 10U);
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
    assert(img.entry_vma == UINT32_C(0xF8001000));
    assert(img.sections[0].words[0].q.pointer == UINT32_C(0x01020304));
    assert(img.sections[0].words[0].q.data_type == DTP_FIXNUM);
    ifep_free(&img);

    /* Corrupt checksum */
    buf[43] = 0x13;
    assert(ifep_load_buffer(buf, sizeof(buf), &img) == IVORY_ERR_BAD_CHECKSUM);

    /* Truncated buffer */
    assert(ifep_load_buffer(buf, 20U, &img) == IVORY_ERR_BAD_FORMAT);

    printf("PASS: test_error_handling\n");
}

int main(void) {
    test_fep330_rom_dump();
    test_ifep_kernel();
    test_solstice_device_prom();
    test_error_handling();
    printf("ALL LOADER TESTS PASSED\n");
    return 0;
}
