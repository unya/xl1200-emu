/*
 * main.c — Symbolics XL1200 Hardware Emulator CLI Entry Point
 */

#include "ivory_emu.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct EmuCliConfig {
    const char *rom_path;
    const char *kernel_path;
    const char *disk_path;
    bool        headless;
    bool        trace;
    bool        has_steps;
    uint64_t    max_steps;
    bool        has_break;
    uint32_t    break_vma;
} EmuCliConfig;

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [OPTIONS]\n"
            "Options:\n"
            "  --rom <path>      Load IFEP Boot PROM image\n"
            "  --kernel <path>   Load IFEP Kernel image\n"
            "  --disk <path>     Attach SCSI disk image (target ID 0)\n"
            "  --headless        Disable SDL3 console window\n"
            "  --trace           Enable instruction execution trace\n"
            "  --steps <count>   Stop after <count> instructions\n"
            "  --break <hex_vma> Break at VMA (hex, e.g. 0xF8007162)\n"
            "  -h, --help        Show this help message\n",
            prog);
}

static bool parse_u64(const char *s, int base, uint64_t *out) {
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, base);
    if (errno != 0 || !end || *end != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_args(int argc, char **argv, EmuCliConfig *cfg, bool *show_help) {
    memset(cfg, 0, sizeof(*cfg));
    *show_help = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            *show_help = true;
            return true;
        } else if (strcmp(arg, "--rom") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --rom requires a path\n");
                return false;
            }
            cfg->rom_path = argv[++i];
        } else if (strcmp(arg, "--kernel") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --kernel requires a path\n");
                return false;
            }
            cfg->kernel_path = argv[++i];
        } else if (strcmp(arg, "--disk") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --disk requires a path\n");
                return false;
            }
            cfg->disk_path = argv[++i];
        } else if (strcmp(arg, "--headless") == 0) {
            cfg->headless = true;
        } else if (strcmp(arg, "--trace") == 0) {
            cfg->trace = true;
        } else if (strcmp(arg, "--steps") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --steps requires an integer\n");
                return false;
            }
            uint64_t val = 0;
            if (!parse_u64(argv[++i], 0, &val)) {
                fprintf(stderr, "error: invalid --steps value '%s'\n", argv[i]);
                return false;
            }
            cfg->has_steps = true;
            cfg->max_steps = val;
        } else if (strcmp(arg, "--break") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --break requires a VMA\n");
                return false;
            }
            uint64_t val = 0;
            if (!parse_u64(argv[++i], 16, &val) || val > UINT32_MAX) {
                fprintf(stderr, "error: invalid --break VMA '%s'\n", argv[i]);
                return false;
            }
            cfg->has_break = true;
            cfg->break_vma = (uint32_t)val;
        } else {
            fprintf(stderr, "error: unknown option '%s'\n", arg);
            return false;
        }
    }

    return true;
}

static void print_ifep_summary(const char *label, const char *path, const IfepImage *img) {
    printf("%s: %s\n", label, path);
    printf("  magic=%s sections=%zu total_words=%zu entry=0x%08X checksum=%s\n",
           img->magic, img->num_sections, img->total_words, img->entry_vma,
           img->checksums_verified ? "OK" : "UNVERIFIED");
    for (size_t i = 0; i < img->num_sections; i++) {
        const IfepSection *sec = &img->sections[i];
        printf("  section[%zu]: 0x%08X..0x%08X (%u words)\n",
               i, sec->vma_base, sec->vma_base + sec->word_count, sec->word_count);
    }
}

int main(int argc, char **argv) {
    EmuCliConfig cfg;
    bool show_help = false;

    if (!parse_args(argc, argv, &cfg, &show_help)) {
        print_usage(argv[0]);
        return 1;
    }
    if (show_help) {
        print_usage(argv[0]);
        return 0;
    }

    if (!cfg.rom_path && !cfg.kernel_path) {
        fprintf(stderr, "error: specify at least --rom or --kernel\n");
        print_usage(argv[0]);
        return 1;
    }

    IfepImage rom_img;
    bool has_rom = false;
    if (cfg.rom_path) {
        IvoryStatus st = ifep_load_file(cfg.rom_path, &rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load ROM '%s' (status %d)\n", cfg.rom_path, (int)st);
            return 1;
        }
        has_rom = true;
        print_ifep_summary("ROM", cfg.rom_path, &rom_img);
    }

    IfepImage kernel_img;
    bool has_kernel = false;
    if (cfg.kernel_path) {
        IvoryStatus st = ifep_load_file(cfg.kernel_path, &kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load kernel '%s' (status %d)\n",
                    cfg.kernel_path, (int)st);
            if (has_rom) {
                ifep_free(&rom_img);
            }
            return 1;
        }
        has_kernel = true;
        print_ifep_summary("Kernel", cfg.kernel_path, &kernel_img);
    }

    if (has_rom) {
        ifep_free(&rom_img);
    }
    if (has_kernel) {
        ifep_free(&kernel_img);
    }

    if (cfg.has_steps || cfg.has_break || cfg.disk_path || cfg.trace) {
        fprintf(stderr, "error: CPU/board execution not yet linked (Wave 1 scaffold)\n");
        return 1;
    }

    return 0;
}
