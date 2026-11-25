/*
 * main.c — Symbolics XL1200 Hardware Emulator CLI & SDL3 Execution Loop
 */

#include "ivory_emu.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_FRAME_SLICE_STEPS UINT64_C(5000)

typedef struct EmuCliConfig {
    const char *rom_path;
    const char *kernel_path;
    const char *disk_path;
    const char *dump_pbm_path;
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
            "  --dump-pbm <path> Dump 1152x896 monochrome VRAM to P4 PBM on exit\n"
            "  --headless        Disable SDL3 console window\n"
            "  --trace           Enable instruction execution trace\n"
            "  --steps <count>   Stop after <count> instructions\n"
            "  --break <hex_vma> Break at VMA (hex, e.g. 0xF8007162)\n"
            "  -h, --help        Show this help message\n",
            prog);
}

static const char *status_name(IvoryStatus st) {
    switch (st) {
    case IVORY_OK:                       return "OK";
    case IVORY_HALTED:                   return "HALTED";
    case IVORY_TRAP_TAKEN:               return "TRAP_TAKEN";
    case IVORY_ERR_UNIMPLEMENTED_OPCODE: return "ERR_UNIMPLEMENTED_OPCODE";
    case IVORY_ERR_ILLEGAL_INSTRUCTION:  return "ERR_ILLEGAL_INSTRUCTION";
    case IVORY_ERR_BUS_FAULT:            return "ERR_BUS_FAULT";
    case IVORY_ERR_STACK_OVERFLOW:       return "ERR_STACK_OVERFLOW";
    case IVORY_ERR_STACK_UNDERFLOW:      return "ERR_STACK_UNDERFLOW";
    case IVORY_ERR_INVALID_ARG:          return "ERR_INVALID_ARG";
    case IVORY_ERR_IO:                   return "ERR_IO";
    case IVORY_ERR_BAD_FORMAT:           return "ERR_BAD_FORMAT";
    case IVORY_ERR_BAD_CHECKSUM:         return "ERR_BAD_CHECKSUM";
    case IVORY_ERR_OOM:                  return "ERR_OOM";
    case IVORY_ERR_DOUBLE_FAULT:         return "ERR_DOUBLE_FAULT";
    default:                             return "UNKNOWN";
    }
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
        } else if (strcmp(arg, "--dump-pbm") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --dump-pbm requires a path\n");
                return false;
            }
            cfg->dump_pbm_path = argv[++i];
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

static IvoryStatus dump_vram_pbm(const char *path, const MerlinBoard *board, const IvoryMem *mem) {
    if (!path || !board || !mem || !mem->vram) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t w = (board->console.width != 0U) ? board->console.width : XL1200_CONSOLE_WIDTH;
    uint32_t h = (board->console.height != 0U) ? board->console.height : XL1200_CONSOLE_HEIGHT;
    uint32_t stride = (board->console.words_per_line != 0U)
                          ? board->console.words_per_line
                          : XL1200_CONSOLE_WORDS_PER_LINE;
    bool bow_mode = (board->console.video_ctrl & UINT32_C(1)) == 0U; /* 0 = black-on-white */

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return IVORY_ERR_IO;
    }
    if (fprintf(fp, "P4\n%u %u\n", w, h) < 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    size_t row_bytes_len = (size_t)((w + 7U) / 8U);
    uint8_t *row_bytes = (uint8_t *)malloc(row_bytes_len);
    if (!row_bytes) {
        fclose(fp);
        return IVORY_ERR_OOM;
    }

    for (uint32_t y = 0U; y < h; y++) {
        memset(row_bytes, 0, row_bytes_len);
        size_t row_base = (size_t)y * (size_t)stride;
        for (uint32_t x = 0U; x < w; x++) {
            size_t word_idx = row_base + (size_t)(x >> 5);
            uint32_t bits = (word_idx < (size_t)mem->vram_words)
                                ? (uint32_t)mem->vram[word_idx].q.pointer
                                : 0U;
            bool px_on = ((bits >> (x & 31U)) & 1U) != 0U;
            bool is_black = bow_mode ? px_on : !px_on;
            if (is_black) {
                row_bytes[x >> 3] |= (uint8_t)(0x80U >> (x & 7U));
            }
        }
        if (fwrite(row_bytes, 1U, row_bytes_len, fp) != row_bytes_len) {
            free(row_bytes);
            fclose(fp);
            return IVORY_ERR_IO;
        }
    }

    free(row_bytes);
    if (fclose(fp) != 0) {
        return IVORY_ERR_IO;
    }
    printf("  dumped PBM   = %s (%ux%u, stride=%u words/line, bow=%u)\n",
           path, w, h, stride, bow_mode ? 1U : 0U);
    return IVORY_OK;
}

static void print_final_state(const IvoryCpu *cpu, const MerlinBoard *board,
                              const IvoryMem *mem, IvoryStatus status) {
    const char *phase = (cpu->pc.q.data_type == DTP_EVEN_PC) ? "EVEN" :
                        (cpu->pc.q.data_type == DTP_ODD_PC)  ? "ODD"  : "OTHER";
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    if (mem && mem->vram) {
        for (uint32_t i = 0; i < mem->vram_words; i++) {
            uint32_t w = (uint32_t)mem->vram[i].q.pointer;
            if (w != 0U) {
                vram_nonzero++;
                if (w != UINT32_C(0xFFFFFFFF)) {
                    vram_nonbg++;
                }
            }
        }
    }
    printf("\n=== XL1200 Final State ===\n");
    printf("  status       = %d (%s)\n", (int)status, status_name(status));
    printf("  instr_count  = %" PRIu64 " (cycles=%" PRIu64 ")\n",
           cpu->instr_count, cpu->cycle_count);
    printf("  PC           = %s:0x%08X  CONT = 0x%08X\n",
           phase, (uint32_t)cpu->pc.q.pointer, (uint32_t)cpu->continuation.q.pointer);
    printf("  FP           = 0x%08X  LP = 0x%08X  SP = 0x%08X\n",
           (uint32_t)cpu->fp.q.pointer,
           (uint32_t)cpu->lp.q.pointer,
           (uint32_t)cpu->sp.q.pointer);
    printf("  CR           = 0x%08X (trap_mode=%u arg_size=%u caller_sz=%u disp=%u cs=%u)\n",
           cpu->cr.raw,
           (unsigned)cpu->cr.bits.trap_mode,
           (unsigned)cpu->cr.bits.argument_size,
           (unsigned)cpu->cr.bits.caller_frame_size,
           (unsigned)cpu->cr.bits.value_disposition,
           (unsigned)cpu->cr.bits.call_started);
    printf("  leds         = 0x%08X  vram_dirty = %s  vram_nonzero = %zu  vram_nonbg = %zu  video_ctrl = 0x%08X\n",
           board->leds, board->console.vram_dirty ? "true" : "false",
           vram_nonzero, vram_nonbg, board->console.video_ctrl);
    printf("  last_status  = %d (%s)  last_trap = 0o%04o  last_fault_vma = 0x%08X\n",
           (int)cpu->last_status, status_name(cpu->last_status),
           (unsigned)cpu->last_trap, cpu->last_fault_vma);
    if (cpu->error_msg[0] != '\0') {
        printf("  error_msg    = %s\n", cpu->error_msg);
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

    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)calloc(1U, sizeof(*cpu));
    if (!board || !mem || !cpu) {
        fprintf(stderr, "error: out of memory allocating emulator state\n");
        free(cpu);
        free(mem);
        free(board);
        return 1;
    }

    int exit_code = 0;
    bool mem_ready = false;
    bool sdl_opened = false;

    merlin_init(board, cfg.headless);

    if (cfg.disk_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_path, false);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    {
        IvoryStatus st = ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_mem_init failed (status %d: %s)\n",
                    (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        mem_ready = true;
    }

    ivory_boot_comm_init_xl1200(mem);

    uint32_t entry_vma = 0U;
    bool have_entry = false;

    if (cfg.rom_path) {
        IfepImage rom_img;
        IvoryStatus st = ifep_load_file(cfg.rom_path, &rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load ROM '%s' (status %d: %s)\n",
                    cfg.rom_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("ROM", cfg.rom_path, &rom_img);
        st = ifep_install(&rom_img, mem);
        entry_vma = rom_img.entry_vma;
        have_entry = true;
        ifep_free(&rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install ROM '%s' (status %d: %s)\n",
                    cfg.rom_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (cfg.kernel_path) {
        IfepImage kernel_img;
        IvoryStatus st = ifep_load_file(cfg.kernel_path, &kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load kernel '%s' (status %d: %s)\n",
                    cfg.kernel_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("Kernel", cfg.kernel_path, &kernel_img);
        st = ifep_install(&kernel_img, mem);
        if (!have_entry) {
            entry_vma = kernel_img.entry_vma;
            have_entry = true;
        }
        ifep_free(&kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install kernel '%s' (status %d: %s)\n",
                    cfg.kernel_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    ivory_cpu_init(cpu, mem);
    ivory_cpu_reset(cpu, entry_vma);
    cpu->trace_enabled = cfg.trace;

    IvoryStatus run_status = IVORY_OK;

    if (!cfg.headless) {
        IvoryStatus st = sdl_console_open(&board->console, "Symbolics XL1200 — Ivory Rev 4");
        if (st != IVORY_OK) {
            fprintf(stderr, "error: sdl_console_open failed (status %d: %s)\n",
                    (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;

        uint64_t remaining = cfg.has_steps ? cfg.max_steps : 0U;
        while (!board->console.quit_requested && !cpu->halted) {
            if (cfg.has_steps && remaining == 0U) {
                break;
            }
            uint64_t slice = SDL_FRAME_SLICE_STEPS;
            if (cfg.has_steps && remaining < slice) {
                slice = remaining;
            }

            uint64_t before = cpu->instr_count;
            run_status = ivory_cpu_run(cpu, slice, cfg.break_vma, cfg.has_break);
            uint64_t executed = cpu->instr_count - before;
            if (cfg.has_steps) {
                remaining = (executed >= remaining) ? 0U : (remaining - executed);
            }

            sdl_console_poll_events(&board->console);
            sdl_console_present(&board->console, mem);

            if (run_status != IVORY_OK) {
                break;
            }
            if (cfg.has_break && (uint32_t)cpu->pc.q.pointer == cfg.break_vma) {
                break;
            }
        }
    } else {
        run_status = ivory_cpu_run(cpu, cfg.has_steps ? cfg.max_steps : 0U,
                                   cfg.break_vma, cfg.has_break);
    }

    print_final_state(cpu, board, mem, run_status);

    if (cfg.dump_pbm_path) {
        IvoryStatus st = dump_vram_pbm(cfg.dump_pbm_path, board, mem);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump PBM '%s' (status %d: %s)\n",
                    cfg.dump_pbm_path, (int)st, status_name(st));
            exit_code = 1;
        }
    }

    if ((int)run_status < 0) {
        exit_code = 1;
    }

cleanup:
    if (sdl_opened) {
        sdl_console_close(&board->console);
    }
    scsi_wd33c93_detach_all(&board->scsi);
    if (mem_ready) {
        ivory_mem_destroy(mem);
    }
    free(cpu);
    free(mem);
    free(board);
    return exit_code;
}
