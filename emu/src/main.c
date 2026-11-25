/*
 * main.c — Symbolics XL1200 Hardware Emulator CLI, SDL3 Loop & Console Puppet
 */

#include "ivory_emu.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_FRAME_SLICE_STEPS     UINT64_C(5000)
#define PUPPET_DEFAULT_WAIT_CHUNK UINT64_C(50000)
#define PUPPET_KEY_EDGE_STEPS     UINT64_C(50000)
#define FNV1A_64_OFFSET           UINT64_C(0xCBF29CE484222325)
#define FNV1A_64_PRIME            UINT64_C(0x00000100000001B3)

#define DEFAULT_CDROM_SCSI_ID     UINT8_C(4)

typedef struct EmuCliConfig {
    const char *rom_path;
    const char *kernel_path;
    const char *disk_path;
    const char *disk_rw_path;
    const char *disk_overlay_path;
    const char *overlay_file_path;
    const char *cdrom_path;
    const char *dump_pbm_path;
    const char *dump_panel_ppm_path;
    const char *puppet_inline;
    const char *puppet_file;
    bool        puppet_stdio;
    bool        headless;
    bool        no_status_bar;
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
            "  --rom <path>            Load IFEP Boot PROM image\n"
            "  --kernel <path>         Load IFEP Kernel image\n"
            "  --disk <path>           Attach SCSI disk image read-only (target ID 0)\n"
            "  --disk-rw <path>        Attach SCSI disk image read-write (target ID 0)\n"
            "  --disk-overlay <path>   Attach SCSI disk image with non-destructive write overlay (target ID 0)\n"
            "  --overlay-file <path>   Optional persistent sparse delta file paired with --disk-overlay\n"
            "  --cdrom <path>          Attach SCSI CD-ROM ISO image (target ID %u)\n"
            "  --dump-pbm <path>       Dump 1152x896 monochrome VRAM to P4 PBM on exit\n"
            "  --dump-panel-ppm <path> Dump composite VRAM + LED status bar to P6 PPM on exit\n"
            "  --no-status-bar         Disable bottom 28px XL1200 hardware LED status strip\n"
            "  --puppet <commands>     Run semicolon/newline-separated puppet script\n"
            "  --puppet-file <path>    Run puppet command script from file\n"
            "  --puppet-stdio          Run interactive line-by-line puppet on stdin/stdout\n"
            "  --headless              Disable SDL3 console window\n"
            "  --trace                 Enable instruction execution trace\n"
            "  --steps <count>         Stop after <count> instructions\n"
            "  --break <hex_vma>       Break at VMA (hex, e.g. 0xF8007162)\n"
            "  -h, --help              Show this help message\n",
            prog, (unsigned)DEFAULT_CDROM_SCSI_ID);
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

static const char *pc_phase_name(const IvoryCpu *cpu) {
    if (cpu->pc.q.data_type == DTP_EVEN_PC) {
        return "EVEN";
    }
    if (cpu->pc.q.data_type == DTP_ODD_PC) {
        return "ODD";
    }
    return "OTHER";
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

static bool parse_i64(const char *s, int base, int64_t *out) {
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long long val = strtoll(s, &end, base);
    if (errno != 0 || !end || *end != '\0') {
        return false;
    }
    *out = (int64_t)val;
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
        } else if (strcmp(arg, "--disk-rw") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --disk-rw requires a path\n");
                return false;
            }
            cfg->disk_rw_path = argv[++i];
        } else if (strcmp(arg, "--disk-overlay") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --disk-overlay requires a path\n");
                return false;
            }
            cfg->disk_overlay_path = argv[++i];
        } else if (strcmp(arg, "--overlay-file") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --overlay-file requires a path\n");
                return false;
            }
            cfg->overlay_file_path = argv[++i];
        } else if (strcmp(arg, "--cdrom") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --cdrom requires a path\n");
                return false;
            }
            cfg->cdrom_path = argv[++i];
        } else if (strcmp(arg, "--dump-pbm") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --dump-pbm requires a path\n");
                return false;
            }
            cfg->dump_pbm_path = argv[++i];
        } else if (strcmp(arg, "--dump-panel-ppm") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --dump-panel-ppm requires a path\n");
                return false;
            }
            cfg->dump_panel_ppm_path = argv[++i];
        } else if (strcmp(arg, "--no-status-bar") == 0) {
            cfg->no_status_bar = true;
        } else if (strcmp(arg, "--puppet") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --puppet requires a command string\n");
                return false;
            }
            cfg->puppet_inline = argv[++i];
        } else if (strcmp(arg, "--puppet-file") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --puppet-file requires a path\n");
                return false;
            }
            cfg->puppet_file = argv[++i];
        } else if (strcmp(arg, "--puppet-stdio") == 0) {
            cfg->puppet_stdio = true;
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

    int puppet_modes = (cfg->puppet_inline != NULL ? 1 : 0) +
                       (cfg->puppet_file != NULL ? 1 : 0) +
                       (cfg->puppet_stdio ? 1 : 0);
    if (puppet_modes > 1) {
        fprintf(stderr, "error: specify at most one of --puppet, --puppet-file, --puppet-stdio\n");
        return false;
    }

    int disk_modes = (cfg->disk_path != NULL ? 1 : 0) +
                     (cfg->disk_rw_path != NULL ? 1 : 0) +
                     (cfg->disk_overlay_path != NULL ? 1 : 0);
    if (disk_modes > 1) {
        fprintf(stderr, "error: specify at most one of --disk, --disk-rw, --disk-overlay\n");
        return false;
    }
    if (cfg->overlay_file_path && !cfg->disk_overlay_path) {
        fprintf(stderr, "error: --overlay-file requires --disk-overlay\n");
        return false;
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

static void compute_vram_metrics(const MerlinBoard *board, const IvoryMem *mem,
                                 size_t *out_nonzero, size_t *out_nonbg, uint64_t *out_hash) {
    size_t nonzero = 0U;
    size_t nonbg = 0U;
    uint64_t hash = FNV1A_64_OFFSET;

    if (mem && mem->vram) {
        for (uint32_t i = 0U; i < mem->vram_words; i++) {
            uint32_t w = (uint32_t)mem->vram[i].q.pointer;
            if (w != 0U) {
                nonzero++;
                if (w != UINT32_C(0xFFFFFFFF)) {
                    nonbg++;
                }
            }
        }

        uint32_t width = (board && board->console.width != 0U)
                             ? board->console.width
                             : XL1200_CONSOLE_WIDTH;
        uint32_t height = (board && board->console.height != 0U)
                              ? board->console.height
                              : XL1200_CONSOLE_HEIGHT;
        uint32_t stride = (board && board->console.words_per_line != 0U)
                              ? board->console.words_per_line
                              : XL1200_CONSOLE_WORDS_PER_LINE;
        uint32_t visible_words = (width + 31U) / 32U;

        for (uint32_t y = 0U; y < height; y++) {
            size_t row_base = (size_t)y * (size_t)stride;
            for (uint32_t wx = 0U; wx < visible_words; wx++) {
                size_t idx = row_base + (size_t)wx;
                uint32_t bits = (idx < (size_t)mem->vram_words)
                                    ? (uint32_t)mem->vram[idx].q.pointer
                                    : 0U;
                hash ^= (uint64_t)(bits & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 8) & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 16) & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 24) & 0xFFU);
                hash *= FNV1A_64_PRIME;
            }
        }
    }

    if (out_nonzero) {
        *out_nonzero = nonzero;
    }
    if (out_nonbg) {
        *out_nonbg = nonbg;
    }
    if (out_hash) {
        *out_hash = hash;
    }
}

static IvoryStatus dump_vram_pbm(const char *path, const MerlinBoard *board,
                                 const IvoryMem *mem, bool verbose) {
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
    if (verbose) {
        printf("  dumped PBM   = %s (%ux%u, stride=%u words/line, bow=%u)\n",
               path, w, h, stride, bow_mode ? 1U : 0U);
    }
    return IVORY_OK;
}

static IvoryStatus dump_panel_ppm(const char *path, Xl1200Console *con,
                                  const IvoryMem *mem, bool verbose) {
    if (!path || !con || !mem) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    uint32_t total_h = con->status_bar_enabled ? (h + XL1200_STATUS_BAR_HEIGHT) : h;

    size_t pixel_count = (size_t)w * (size_t)total_h;
    uint32_t *argb = (uint32_t *)malloc(pixel_count * sizeof(uint32_t));
    if (!argb) {
        return IVORY_ERR_OOM;
    }

    sdl_console_compose_frame(con, mem, argb, w, total_h);

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(argb);
        return IVORY_ERR_IO;
    }
    if (fprintf(fp, "P6\n%u %u\n255\n", w, total_h) < 0) {
        fclose(fp);
        free(argb);
        return IVORY_ERR_IO;
    }

    size_t row_rgb_len = (size_t)w * 3U;
    uint8_t *row_rgb = (uint8_t *)malloc(row_rgb_len);
    if (!row_rgb) {
        fclose(fp);
        free(argb);
        return IVORY_ERR_OOM;
    }

    for (uint32_t y = 0U; y < total_h; y++) {
        const uint32_t *src = argb + (size_t)y * (size_t)w;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t px = src[x];
            row_rgb[(size_t)x * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
            row_rgb[(size_t)x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
            row_rgb[(size_t)x * 3U + 2U] = (uint8_t)(px & 0xFFU);
        }
        if (fwrite(row_rgb, 1U, row_rgb_len, fp) != row_rgb_len) {
            free(row_rgb);
            fclose(fp);
            free(argb);
            return IVORY_ERR_IO;
        }
    }

    free(row_rgb);
    free(argb);
    if (fclose(fp) != 0) {
        return IVORY_ERR_IO;
    }
    if (verbose) {
        printf("  dumped panel = %s (%ux%u, status_bar=%u)\n",
               path, w, total_h, con->status_bar_enabled ? 1U : 0U);
    }
    return IVORY_OK;
}

static void print_final_state(const IvoryCpu *cpu, const MerlinBoard *board,
                              const IvoryMem *mem, IvoryStatus status) {
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    compute_vram_metrics(board, mem, &vram_nonzero, &vram_nonbg, &vram_hash);

    printf("\n=== XL1200 Final State ===\n");
    printf("  status       = %d (%s)\n", (int)status, status_name(status));
    printf("  instr_count  = %" PRIu64 " (cycles=%" PRIu64 ")\n",
           cpu->instr_count, cpu->cycle_count);
    printf("  PC           = %s:0x%08X  CONT = 0x%08X\n",
           pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
           (uint32_t)cpu->continuation.q.pointer);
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
    printf("  vram_hash    = 0x%016" PRIX64 "\n", vram_hash);
    printf("  last_status  = %d (%s)  last_trap = 0o%04o  last_fault_vma = 0x%08X\n",
           (int)cpu->last_status, status_name(cpu->last_status),
           (unsigned)cpu->last_trap, cpu->last_fault_vma);
    if (cpu->error_msg[0] != '\0') {
        printf("  error_msg    = %s\n", cpu->error_msg);
    }
}

static IvoryStatus run_cpu_budget(IvoryCpu *cpu, MerlinBoard *board, const IvoryMem *mem,
                                  uint64_t steps, uint32_t break_vma, bool has_break,
                                  bool sdl_opened, uint64_t *out_executed) {
    uint64_t start_instr = cpu->instr_count;
    IvoryStatus st = IVORY_OK;

    if (!sdl_opened) {
        st = ivory_cpu_run(cpu, steps, break_vma, has_break);
    } else {
        uint64_t remaining = steps;
        bool bounded = (steps > 0U);
        while (!board->console.quit_requested && !cpu->halted) {
            if (bounded && remaining == 0U) {
                break;
            }
            uint64_t slice = SDL_FRAME_SLICE_STEPS;
            if (bounded && remaining < slice) {
                slice = remaining;
            }
            uint64_t before = cpu->instr_count;
            st = ivory_cpu_run(cpu, slice, break_vma, has_break);
            uint64_t delta = cpu->instr_count - before;
            if (bounded) {
                remaining = (delta >= remaining) ? 0U : (remaining - delta);
            }
            sdl_console_poll_events(&board->console);
            board->console.cpu_halted = cpu->halted;
            sdl_console_present(&board->console, mem);
            if (st != IVORY_OK) {
                break;
            }
            if (has_break && (uint32_t)cpu->pc.q.pointer == break_vma) {
                break;
            }
        }
    }

    if (out_executed) {
        *out_executed = cpu->instr_count - start_instr;
    }
    return st;
}

/* ========================================================================== *
 * Hardware-Level Console Puppet Driver                                       *
 * ========================================================================== */

typedef struct PuppetContext {
    IvoryCpu    *cpu;
    MerlinBoard *board;
    const IvoryMem *mem;
    uint32_t     break_vma;
    bool         has_break;
    bool         sdl_opened;
    bool         quit_requested;
    IvoryStatus  last_run_status;
    bool         had_error;
} PuppetContext;

static void puppet_print_state_line(const char *cmd, const PuppetContext *ctx) {
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    compute_vram_metrics(ctx->board, ctx->mem, &vram_nonzero, &vram_nonbg, &vram_hash);
    printf("OK %s instr=%" PRIu64 " pc=%s:0x%08X leds=0x%08X vram_nonzero=%zu "
           "vram_nonbg=%zu vram_hash=0x%016" PRIX64 " video_ctrl=0x%08X halted=%s\n",
           cmd,
           ctx->cpu->instr_count,
           pc_phase_name(ctx->cpu),
           (uint32_t)ctx->cpu->pc.q.pointer,
           ctx->board->leds,
           vram_nonzero,
           vram_nonbg,
           vram_hash,
           ctx->board->console.video_ctrl,
           ctx->cpu->halted ? "true" : "false");
    fflush(stdout);
}

static char *trim_whitespace(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[--len] = '\0';
    }
    return s;
}

static bool puppet_exec_command(PuppetContext *ctx, char *raw_line) {
    char *line = trim_whitespace(raw_line);
    if (line[0] == '\0' || line[0] == '#') {
        return true;
    }

    /* Extract command token without destroying spaces in trailing `type <text>` */
    char *sp = line;
    while (*sp != '\0' && !isspace((unsigned char)*sp)) {
        sp++;
    }
    char *rest = sp;
    if (*sp != '\0') {
        *sp = '\0';
        rest = sp + 1;
        while (*rest != '\0' && (*rest == ' ' || *rest == '\t')) {
            rest++;
        }
    }

    if (strcmp(line, "state") == 0) {
        puppet_print_state_line("state", ctx);
        return true;
    }

    if (strcmp(line, "quit") == 0) {
        ctx->quit_requested = true;
        printf("OK quit\n");
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "step") == 0) {
        uint64_t n = 0U;
        if (!parse_u64(rest, 0, &n) || n == 0U) {
            printf("ERR step invalid count '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        uint64_t exec = 0U;
        IvoryStatus st = run_cpu_budget(ctx->cpu, ctx->board, ctx->mem, n,
                                        ctx->break_vma, ctx->has_break, ctx->sdl_opened, &exec);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR step status=%d (%s) executed=%" PRIu64 " pc=%s:0x%08X\n",
                   (int)st, status_name(st), exec, pc_phase_name(ctx->cpu),
                   (uint32_t)ctx->cpu->pc.q.pointer);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        puppet_print_state_line("step", ctx);
        return true;
    }

    if (strcmp(line, "wait-vram") == 0) {
        char arg1[64] = {0};
        char arg2[64] = {0};
        int ntok = sscanf(rest, "%63s %63s", arg1, arg2);
        uint64_t max_steps = 0U;
        uint64_t chunk = PUPPET_DEFAULT_WAIT_CHUNK;
        if (ntok < 1 || !parse_u64(arg1, 0, &max_steps) || max_steps == 0U) {
            printf("ERR wait-vram invalid max_steps '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        if (ntok >= 2 && (!parse_u64(arg2, 0, &chunk) || chunk == 0U)) {
            printf("ERR wait-vram invalid chunk '%s'\n", arg2);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }

        uint64_t initial_hash = 0U;
        compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &initial_hash);

        uint64_t total = 0U;
        bool changed = false;
        uint64_t cur_hash = initial_hash;
        IvoryStatus st = IVORY_OK;

        while (total < max_steps && !ctx->cpu->halted && !ctx->board->console.quit_requested) {
            uint64_t slice = (max_steps - total < chunk) ? (max_steps - total) : chunk;
            uint64_t exec = 0U;
            st = run_cpu_budget(ctx->cpu, ctx->board, ctx->mem, slice,
                                ctx->break_vma, ctx->has_break, ctx->sdl_opened, &exec);
            ctx->last_run_status = st;
            total += exec;

            compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &cur_hash);
            if (cur_hash != initial_hash) {
                changed = true;
                break;
            }
            if (st != IVORY_OK || exec == 0U) {
                break;
            }
            if (ctx->has_break && (uint32_t)ctx->cpu->pc.q.pointer == ctx->break_vma) {
                break;
            }
        }

        if ((int)st < 0) {
            printf("ERR wait-vram status=%d (%s) steps=%" PRIu64 " pc=%s:0x%08X\n",
                   (int)st, status_name(st), total, pc_phase_name(ctx->cpu),
                   (uint32_t)ctx->cpu->pc.q.pointer);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }

        size_t vram_nonzero = 0U;
        size_t vram_nonbg = 0U;
        compute_vram_metrics(ctx->board, ctx->mem, &vram_nonzero, &vram_nonbg, &cur_hash);
        printf("OK wait-vram changed=%s steps=%" PRIu64 " instr=%" PRIu64
               " pc=%s:0x%08X leds=0x%08X vram_nonzero=%zu vram_nonbg=%zu "
               "vram_hash=0x%016" PRIX64 " video_ctrl=0x%08X halted=%s\n",
               changed ? "true" : "false",
               total,
               ctx->cpu->instr_count,
               pc_phase_name(ctx->cpu),
               (uint32_t)ctx->cpu->pc.q.pointer,
               ctx->board->leds,
               vram_nonzero,
               vram_nonbg,
               cur_hash,
               ctx->board->console.video_ctrl,
               ctx->cpu->halted ? "true" : "false");
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "key") == 0) {
        if (*rest == '\0') {
            printf("ERR key requires a key name\n");
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        if (!console_hw_push_named_key(&ctx->board->console, rest, true, false)) {
            printf("ERR key unknown '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        IvoryStatus st = run_cpu_budget(ctx->cpu, ctx->board, ctx->mem, PUPPET_KEY_EDGE_STEPS,
                                        ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR key status=%d (%s) name=%s\n", (int)st, status_name(st), rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        (void)console_hw_push_named_key(&ctx->board->console, rest, false, true);
        st = run_cpu_budget(ctx->cpu, ctx->board, ctx->mem, PUPPET_KEY_EDGE_STEPS,
                            ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR key status=%d (%s) name=%s\n", (int)st, status_name(st), rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        puppet_print_state_line("key", ctx);
        return true;
    }

    if (strcmp(line, "keydown") == 0) {
        if (*rest == '\0' || !console_hw_push_named_key(&ctx->board->console, rest, true, false)) {
            printf("ERR keydown unknown '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        printf("OK keydown name=%s\n", rest);
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "keyup") == 0) {
        if (*rest == '\0' || !console_hw_push_named_key(&ctx->board->console, rest, false, true)) {
            printf("ERR keyup unknown '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        printf("OK keyup name=%s\n", rest);
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "type") == 0) {
        size_t sent = 0U;
        for (const char *p = rest; *p != '\0'; p++) {
            int ch = (unsigned char)*p;
            if (*p == '\\' && p[1] != '\0') {
                p++;
                switch (*p) {
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'b':  ch = '\b'; break;
                case 'e':  ch = 0x1B; break;
                case '\\': ch = '\\'; break;
                default:   ch = (unsigned char)*p; break;
                }
            }
            if (!console_hw_push_ascii(&ctx->board->console, ch)) {
                printf("ERR type unsupported char 0x%02X\n", (unsigned)ch);
                fflush(stdout);
                ctx->had_error = true;
                return false;
            }
            sent++;
            IvoryStatus st = run_cpu_budget(ctx->cpu, ctx->board, ctx->mem, PUPPET_KEY_EDGE_STEPS,
                                            ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
            ctx->last_run_status = st;
            if ((int)st < 0) {
                printf("ERR type status=%d (%s) sent=%zu\n", (int)st, status_name(st), sent);
                fflush(stdout);
                ctx->had_error = true;
                return false;
            }
        }
        uint64_t vram_hash = 0U;
        compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
        printf("OK type chars=%zu instr=%" PRIu64 " pc=%s:0x%08X leds=0x%08X vram_hash=0x%016" PRIX64 "\n",
               sent, ctx->cpu->instr_count, pc_phase_name(ctx->cpu),
               (uint32_t)ctx->cpu->pc.q.pointer, ctx->board->leds, vram_hash);
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "mouse") == 0) {
        char sdx[32] = {0};
        char sdy[32] = {0};
        char sbtn[32] = {0};
        int64_t dx = 0;
        int64_t dy = 0;
        uint64_t btn = 0U;
        if (sscanf(rest, "%31s %31s %31s", sdx, sdy, sbtn) != 3 ||
            !parse_i64(sdx, 0, &dx) || !parse_i64(sdy, 0, &dy) ||
            !parse_u64(sbtn, 0, &btn) || btn > 0xFFU) {
            printf("ERR mouse invalid args '%s'\n", rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        console_hw_push_mouse(&ctx->board->console, (int32_t)dx, (int32_t)dy, (uint8_t)btn);
        printf("OK mouse dx=%" PRId64 " dy=%" PRId64 " buttons=0x%02X\n",
               dx, dy, (unsigned)btn);
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "dump") == 0) {
        if (*rest == '\0') {
            printf("ERR dump requires a path\n");
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        IvoryStatus st = dump_vram_pbm(rest, ctx->board, ctx->mem, false);
        if (st != IVORY_OK) {
            printf("ERR dump path=%s status=%d (%s)\n", rest, (int)st, status_name(st));
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        uint64_t vram_hash = 0U;
        compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
        printf("OK dump path=%s vram_hash=0x%016" PRIX64 "\n", rest, vram_hash);
        fflush(stdout);
        return true;
    }

    if (strcmp(line, "dump-panel") == 0) {
        if (*rest == '\0') {
            printf("ERR dump-panel requires a path\n");
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        ctx->board->console.cpu_halted = ctx->cpu->halted;
        IvoryStatus st = dump_panel_ppm(rest, &ctx->board->console, ctx->mem, false);
        if (st != IVORY_OK) {
            printf("ERR dump-panel path=%s status=%d (%s)\n", rest, (int)st, status_name(st));
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        uint64_t vram_hash = 0U;
        compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
        printf("OK dump-panel path=%s vram_hash=0x%016" PRIX64 "\n", rest, vram_hash);
        fflush(stdout);
        return true;
    }

    printf("ERR unknown command '%s'\n", line);
    fflush(stdout);
    ctx->had_error = true;
    return false;
}

static bool puppet_run_buffer(PuppetContext *ctx, const char *script) {
    size_t len = strlen(script);
    char *copy = (char *)malloc(len + 1U);
    if (!copy) {
        fprintf(stderr, "error: out of memory copying puppet script\n");
        ctx->had_error = true;
        return false;
    }
    memcpy(copy, script, len + 1U);

    char *p = copy;
    while (*p != '\0' && !ctx->quit_requested && !ctx->board->console.quit_requested) {
        char *sep = p;
        while (*sep != '\0' && *sep != ';' && *sep != '\n' && *sep != '\r') {
            sep++;
        }
        char saved = *sep;
        *sep = '\0';
        bool ok = puppet_exec_command(ctx, p);
        if (!ok) {
            free(copy);
            return false;
        }
        if (saved == '\0') {
            break;
        }
        p = sep + 1;
    }

    free(copy);
    return true;
}

static bool puppet_run_file(PuppetContext *ctx, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: failed to open puppet file '%s'\n", path);
        ctx->had_error = true;
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        ctx->had_error = true;
        return false;
    }
    long flen = ftell(fp);
    if (flen < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        ctx->had_error = true;
        return false;
    }
    size_t len = (size_t)flen;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        ctx->had_error = true;
        return false;
    }
    if (len > 0U && fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        ctx->had_error = true;
        return false;
    }
    buf[len] = '\0';
    fclose(fp);

    bool ok = puppet_run_buffer(ctx, buf);
    free(buf);
    return ok;
}

static bool puppet_run_stdio(PuppetContext *ctx) {
    char line[4096];
    while (!ctx->quit_requested && !ctx->board->console.quit_requested &&
           fgets(line, sizeof(line), stdin) != NULL) {
        (void)puppet_exec_command(ctx, line);
        if ((int)ctx->last_run_status < 0) {
            return false;
        }
    }
    return !ctx->had_error && ((int)ctx->last_run_status >= 0);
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
    if (cfg.no_status_bar) {
        board->console.status_bar_enabled = false;
    }

    if (cfg.disk_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_path, true);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_rw_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_rw_path, false);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach RW SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_rw_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_overlay_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk_overlay(&board->scsi, 0U,
                                                          cfg.disk_overlay_path,
                                                          cfg.overlay_file_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach overlay SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_overlay_path, (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (cfg.cdrom_path) {
        IvoryStatus st = scsi_wd33c93_attach_cdrom(&board->scsi, DEFAULT_CDROM_SCSI_ID, cfg.cdrom_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI CD-ROM '%s' (status %d: %s)\n",
                    cfg.cdrom_path, (int)st, status_name(st));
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

    if (!cfg.headless) {
        IvoryStatus st = sdl_console_open(&board->console, "Symbolics XL1200 — Ivory Rev 4");
        if (st != IVORY_OK) {
            fprintf(stderr, "error: sdl_console_open failed (status %d: %s)\n",
                    (int)st, status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;
    }

    IvoryStatus run_status = IVORY_OK;
    bool puppet_active = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) || cfg.puppet_stdio;

    if (puppet_active) {
        PuppetContext pctx;
        memset(&pctx, 0, sizeof(pctx));
        pctx.cpu = cpu;
        pctx.board = board;
        pctx.mem = mem;
        pctx.break_vma = cfg.break_vma;
        pctx.has_break = cfg.has_break;
        pctx.sdl_opened = sdl_opened;
        pctx.last_run_status = IVORY_OK;

        bool ok = true;
        if (cfg.puppet_inline) {
            ok = puppet_run_buffer(&pctx, cfg.puppet_inline);
        } else if (cfg.puppet_file) {
            ok = puppet_run_file(&pctx, cfg.puppet_file);
        } else {
            ok = puppet_run_stdio(&pctx);
        }
        run_status = pctx.last_run_status;
        if (!ok || pctx.had_error || (int)run_status < 0) {
            exit_code = 1;
        }
    } else {
        run_status = run_cpu_budget(cpu, board, mem, cfg.has_steps ? cfg.max_steps : 0U,
                                    cfg.break_vma, cfg.has_break, sdl_opened, NULL);
        print_final_state(cpu, board, mem, run_status);
        if ((int)run_status < 0) {
            exit_code = 1;
        }
    }

    if (cfg.dump_pbm_path) {
        IvoryStatus st = dump_vram_pbm(cfg.dump_pbm_path, board, mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump PBM '%s' (status %d: %s)\n",
                    cfg.dump_pbm_path, (int)st, status_name(st));
            exit_code = 1;
        }
    }

    if (cfg.dump_panel_ppm_path) {
        board->console.cpu_halted = cpu->halted;
        IvoryStatus st = dump_panel_ppm(cfg.dump_panel_ppm_path, &board->console,
                                        mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump panel PPM '%s' (status %d: %s)\n",
                    cfg.dump_panel_ppm_path, (int)st, status_name(st));
            exit_code = 1;
        }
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
