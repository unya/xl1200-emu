/*
 * loader.c — Authentic Symbolics `IFEP prom` Sectioned Binary Loader
 *
 * Format specification (verified against fep330/rom.dump, IFEP-Kernel, and
 * solstice-device.prom):
 *   - 30-byte header:
 *       bytes [0..10):  ASCII magic prefix "IFEP prom" + 1-byte version char
 *       bytes [10..30): 5 little-endian uint32_t header words
 *   - Repeated sections until footer sentinel:
 *       uint32_t vma_base   (LE)
 *       uint32_t word_count (LE; 0xFFFFFFFF indicates footer: entry_vma = vma_base)
 *       word_count * 5 bytes:
 *         [data<7:0>, data<15:8>, data<23:16>, data<31:24>, tag_byte]
 *         where tag_byte = (cdr << 6) | dtp
 *       uint32_t checksum   (LE; 32-bit unsigned sum of the word_count * 5 bytes)
 *   - Footer:
 *       uint32_t entry_vma  (LE)
 *       uint32_t 0xFFFFFFFF (LE sentinel)
 */

#include "ivory_emu.h"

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
    if (memcmp(buf, "IFEP prom", 9U) != 0) {
        return IVORY_ERR_BAD_FORMAT;
    }

    memcpy(out->magic, buf, IFEP_MAGIC_LEN);
    out->magic[IFEP_MAGIC_LEN] = '\0';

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

IvoryStatus ifep_load_file(const char *path, IfepImage *out) {
    if (!path || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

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

    IvoryStatus st = ifep_load_buffer(buf, len, out);
    free(buf);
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
                mem->boot_prom[prom_off] = sec->words[i];
            } else if (mem->ram && pma < mem->ram_words) {
                mem->ram[pma] = sec->words[i];
                if (mem->ram_dirty_bitmap) {
                    uint32_t pg = pma / IVORY_SNAP_PAGE_WORDS;
                    uint32_t widx = pg >> 6;
                    if (widx < mem->ram_dirty_words) {
                        mem->ram_dirty_bitmap[widx] |= (UINT64_C(1) << (pg & 63U));
                    }
                }
            } else {
                return IVORY_ERR_BUS_FAULT;
            }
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
