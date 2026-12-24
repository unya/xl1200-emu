/*
 * SPDX-License-Identifier: MIT
 *
 * loader.c — Authentic Symbolics `IFEP prom` Sectioned Binary Loader
 *
 * Format specification (verified against fep330/rom.dump, IFEP-Kernel, and
 * solstice-device.prom):
 *   - 30-byte header:
 *       bytes [0..9):   ASCII magic prefix "IFEP prom"
 *       bytes [9..13):  little-endian uint32_t version (e.g. 330 = 0x0000014A -> 'J')
 *       bytes [13..30): remaining 17 header metadata/pad bytes
 *   - Repeated sections until footer sentinel:
 *       uint32_t vma_base   (LE)
 *       uint32_t word_count (LE; 0xFFFFFFFF indicates footer: entry_vma = vma_base)
 *       word_count * 5 bytes:
 *         [data<7:0>, data<15:8>, data<23:16>, data<31:24>, tag_byte]
 *         where tag_byte = (cdr << 6) | dtp
 *       uint32_t checksum   (LE; 32-bit unsigned sum of the word_count * 5 bytes)
 *
 * Physical Boot PROM pair: the 128 KiB IFEP image is stored across two 64 KiB
 * EPROMs, part 115988 (low half, carries the header) followed by part 115989
 * (high half). ifep_load_rom_files() concatenates the two raw chip dumps.
 *
 *   - Footer:
 *       uint32_t entry_vma  (LE)
 *       uint32_t 0xFFFFFFFF (LE sentinel)
 */

#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static IvoryWord unpack_ifep_word(const uint8_t *p) {
    uint32_t ptr = read_le32(p);
    uint8_t tag = p[4];
    IvoryCdrCode cdr = (IvoryCdrCode)((tag >> 6) & 0x03U);
    IvoryDataType dtp = (IvoryDataType)(tag & 0x3FU);
    return ivory_make_word(cdr, dtp, ptr);
}

IvoryStatus ifep_load_buffer(const uint8_t *buf, size_t len, IfepImage *out) {
    if (!buf || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    if (len < IFEP_HEADER_BYTES + 8U) {
        return IVORY_ERR_BAD_FORMAT;
    }
    if (memcmp(buf, "IFEP prom", IFEP_MAGIC_PREFIX_LEN) != 0) {
        return IVORY_ERR_BAD_FORMAT;
    }

    memcpy(out->magic, buf, IFEP_MAGIC_LEN);
    out->magic[IFEP_MAGIC_LEN] = '\0';
    out->prom_version = read_le32(buf + IFEP_MAGIC_PREFIX_LEN);

    for (size_t i = 0; i < IFEP_HEADER_WORDS; i++) {
        out->header_words[i] = read_le32(buf + IFEP_MAGIC_LEN + i * 4U);
    }

    size_t off = IFEP_HEADER_BYTES;
    bool found_footer = false;
    bool all_checksums_ok = true;

    while (off + 8U <= len) {
        uint32_t first = read_le32(buf + off);
        uint32_t second = read_le32(buf + off + 4U);
        off += 8U;

        if (second == IFEP_SENTINEL) {
            out->entry_vma = first;
            found_footer = true;
            break;
        }

        if (out->num_sections >= IFEP_MAX_SECTIONS) {
            ifep_free(out);
            return IVORY_ERR_BAD_FORMAT;
        }

        uint32_t word_count = second;
        if ((size_t)word_count > (len - off - 4U) / 5U) {
            ifep_free(out);
            return IVORY_ERR_BAD_FORMAT;
        }

        size_t payload_bytes = (size_t)word_count * 5U;
        uint32_t sum = 0U;
        for (size_t b = 0; b < payload_bytes; b++) {
            sum += (uint32_t)buf[off + b];
        }

        uint32_t checksum = read_le32(buf + off + payload_bytes);
        if (sum != checksum) {
            ifep_free(out);
            return IVORY_ERR_BAD_CHECKSUM;
        }

        IvoryWord *words = NULL;
        if (word_count > 0U) {
            words = (IvoryWord *)calloc((size_t)word_count, sizeof(IvoryWord));
            if (!words) {
                ifep_free(out);
                return IVORY_ERR_OOM;
            }
            for (uint32_t w = 0; w < word_count; w++) {
                words[w] = unpack_ifep_word(buf + off + (size_t)w * 5U);
            }
        }

        IfepSection *sec = &out->sections[out->num_sections++];
        sec->vma_base = first;
        sec->word_count = word_count;
        sec->checksum = checksum;
        sec->words = words;

        out->total_words += (size_t)word_count;
        off += payload_bytes + 4U;
    }

    if (!found_footer) {
        ifep_free(out);
        return IVORY_ERR_BAD_FORMAT;
    }

    out->checksums_verified = all_checksums_ok;
    return IVORY_OK;
}

static IvoryStatus read_whole_file(const char *path, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0U;

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return IVORY_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    long file_len = ftell(fp);
    if (file_len < 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    size_t len = (size_t)file_len;
    uint8_t *buf = (uint8_t *)malloc(len > 0U ? len : 1U);
    if (!buf) {
        fclose(fp);
        return IVORY_ERR_OOM;
    }

    size_t nread = fread(buf, 1U, len, fp);
    fclose(fp);
    if (nread != len) {
        free(buf);
        return IVORY_ERR_IO;
    }
    *out_buf = buf;
    *out_len = len;
    return IVORY_OK;
}

IvoryStatus ifep_load_file(const char *path, IfepImage *out) {
    if (!path || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    uint8_t *buf = NULL;
    size_t len = 0U;
    IvoryStatus st = read_whole_file(path, &buf, &len);
    if (st != IVORY_OK) {
        return st;
    }
    st = ifep_load_buffer(buf, len, out);
    free(buf);
    return st;
}

static bool file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

bool ifep_guess_rom_hi_path(const char *lo_path, char *out, size_t cap) {
    if (!lo_path || !out || cap == 0U) {
        return false;
    }
    size_t len = strlen(lo_path);
    if (len + 1U > cap) {
        return false;
    }
    /* Locate the last "115988" in the basename (low EPROM part number). */
    const char *base = lo_path;
    for (const char *p = lo_path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    const char *hit = NULL;
    for (const char *p = base; (p = strstr(p, IFEP_ROM_LO_PART)) != NULL; p++) {
        hit = p;
    }
    if (!hit) {
        return false;
    }
    size_t digit_off = (size_t)(hit - lo_path) + 5U; /* "11598[8]" -> '9' */
    size_t suffix_off = digit_off + 1U;

    /* Try: exact suffix, lower-cased suffix, upper-cased suffix. */
    for (int variant = 0; variant < 3; variant++) {
        memcpy(out, lo_path, len + 1U);
        out[digit_off] = '9';
        for (size_t i = suffix_off; i < len; i++) {
            if (variant == 1 && out[i] >= 'A' && out[i] <= 'Z') {
                out[i] = (char)(out[i] - 'A' + 'a');
            } else if (variant == 2 && out[i] >= 'a' && out[i] <= 'z') {
                out[i] = (char)(out[i] - 'a' + 'A');
            }
        }
        if (file_exists(out)) {
            return true;
        }
    }
    out[0] = '\0';
    return false;
}

static bool has_ifep_magic(const uint8_t *buf, size_t len) {
    return len >= 9U && memcmp(buf, "IFEP prom", 9U) == 0;
}

IvoryStatus ifep_load_rom_files(const char *lo_path, const char *hi_path, IfepImage *out) {
    if (!lo_path || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (hi_path && hi_path[0] == '\0') {
        hi_path = NULL;
    }

    uint8_t *lo = NULL;
    size_t lo_len = 0U;
    IvoryStatus st = read_whole_file(lo_path, &lo, &lo_len);
    if (st != IVORY_OK) {
        return st;
    }

    /* A lone low-chip dump: pair it with its 115989 sibling automatically. */
    char guessed[1024];
    if (!hi_path && lo_len == IFEP_ROM_CHIP_BYTES &&
        ifep_guess_rom_hi_path(lo_path, guessed, sizeof(guessed))) {
        hi_path = guessed;
    }
    if (!hi_path) {
        st = ifep_load_buffer(lo, lo_len, out);
        free(lo);
        return st;
    }

    uint8_t *hi = NULL;
    size_t hi_len = 0U;
    st = read_whole_file(hi_path, &hi, &hi_len);
    if (st != IVORY_OK) {
        free(lo);
        return st;
    }

    /* Low chip given as high (and vice versa): the low chip carries the header. */
    if (!has_ifep_magic(lo, lo_len) && has_ifep_magic(hi, hi_len)) {
        fprintf(stderr, "warning: Boot PROM chips swapped ('%s' holds the IFEP header); "
                        "using it as the low chip\n", hi_path);
        uint8_t *tb = lo;
        lo = hi;
        hi = tb;
        size_t tl = lo_len;
        lo_len = hi_len;
        hi_len = tl;
    }

    /* The low chip must be a full 64 KiB EPROM so the high chip lands at its
     * physical offset; the high chip may be shorter than its EPROM. */
    if (lo_len != IFEP_ROM_CHIP_BYTES || hi_len == 0U || hi_len > IFEP_ROM_CHIP_BYTES) {
        free(lo);
        free(hi);
        return IVORY_ERR_BAD_FORMAT;
    }

    size_t total = lo_len + hi_len;
    uint8_t *joined = (uint8_t *)malloc(total);
    if (!joined) {
        free(lo);
        free(hi);
        return IVORY_ERR_OOM;
    }
    memcpy(joined, lo, lo_len);
    memcpy(joined + lo_len, hi, hi_len);
    free(lo);
    free(hi);

    st = ifep_load_buffer(joined, total, out);
    free(joined);
    if (st == IVORY_OK && !out->checksums_verified) {
        /* Section checksums span the chip boundary: a mismatch means the two
         * dumps are not a matching pair (e.g. mixed PROM revisions). */
        ifep_free(out);
        return IVORY_ERR_BAD_FORMAT;
    }
    return st;
}

void ifep_free(IfepImage *img) {
    if (!img) {
        return;
    }
    for (size_t i = 0; i < img->num_sections; i++) {
        free(img->sections[i].words);
        img->sections[i].words = NULL;
    }
    memset(img, 0, sizeof(*img));
}

IvoryStatus ifep_install(const IfepImage *img, IvoryMem *mem) {
    if (!img || !mem) {
        return IVORY_ERR_INVALID_ARG;
    }

    for (size_t s = 0; s < img->num_sections; s++) {
        const IfepSection *sec = &img->sections[s];
        for (uint32_t i = 0; i < sec->word_count; i++) {
            uint32_t vma = sec->vma_base + i;
            /* Zone 31 VMA=PMA mapping strips bits <31:27> */
            uint32_t pma = ((vma >> 27) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE)
                               ? (vma & IVORY_VMA_EQUALS_PMA_MASK)
                               : vma;

            if (pma >= IVORY_BOOT_PROM_BASE_PMA && pma <= IVORY_BOOT_PROM_END_PMA) {
                uint32_t prom_off = pma - IVORY_BOOT_PROM_BASE_PMA;
                if (!mem->boot_prom || prom_off >= mem->boot_prom_words) {
                    return IVORY_ERR_BUS_FAULT;
                }
                mem->boot_prom[(size_t)prom_off] = sec->words[i];
                if (mem->dcache != NULL) {
                    ivory_dcache_invalidate_ppn(
                        mem->dcache,
                        IVORY_DCACHE_PROM_SENTINEL | (prom_off >> IVORY_PAGE_OFFSET_BITS));
                }
            } else if (mem->ram && pma < mem->ram_words) {
                mem->ram[(size_t)pma] = sec->words[i];
                ivory_mem_note_ram_write_pma(mem, pma);
            } else {
                return IVORY_ERR_BUS_FAULT;
            }
        }
    }

    /*
     * Populate BOOT-DEVICE-PROM-VERSION (*BOOT-SPY-BLOCK-ADDRESS* + 0x36,
     * sysdf1.lisp:187) with the parsed LE u32@9 Device PROM version so Genera's
     * (sct:system-version-info) reports the authentic version (e.g. 330).
     */
    if (img->prom_version != 0U && mem->ram != NULL) {
        uint32_t spy_vma = UINT32_C(0xF8000F00);
        if (mem->boot_comm[0x07].q.data_type == DTP_LOCATIVE &&
            ((mem->boot_comm[0x07].q.pointer >> 27) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE)) {
            spy_vma = (uint32_t)mem->boot_comm[0x07].q.pointer;
        }
        uint32_t ver_pma = (spy_vma & IVORY_VMA_EQUALS_PMA_MASK) + UINT32_C(0x36);
        if (ver_pma < mem->ram_words) {
            mem->ram[(size_t)ver_pma] =
                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, img->prom_version);
            ivory_mem_note_ram_write_pma(mem, ver_pma);
        }
    }

    return IVORY_OK;
}

const IvoryWord *ifep_lookup_vma(const IfepImage *img, uint32_t vma) {
    if (!img) {
        return NULL;
    }
    for (size_t s = 0; s < img->num_sections; s++) {
        const IfepSection *sec = &img->sections[s];
        if (vma >= sec->vma_base && (vma - sec->vma_base) < sec->word_count) {
            return &sec->words[vma - sec->vma_base];
        }
    }
    return NULL;
}
