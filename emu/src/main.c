#define _POSIX_C_SOURCE 200809L

/*
 * main.c — Symbolics XL1200 Hardware Emulator CLI, SDL3 Loop & Console Puppet
 */

#include "ivory_emu.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAIN_CONTINUOUS_SLICE     UINT64_C(50000)
#define PUPPET_DEFAULT_WAIT_CHUNK UINT64_C(50000)
#define PUPPET_KEY_EDGE_STEPS     UINT64_C(50000)

#define DEFAULT_CDROM_SCSI_ID     UINT8_C(4)

static volatile sig_atomic_t g_stop_requested = 0;

static void handle_stop_signal(int signo) {
    (void)signo;
    g_stop_requested = 1;
}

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
    const char *debug_sock_path;
    const char *puppet_inline;
    const char *puppet_file;
    bool        puppet_stdio;
    bool        headless;
    bool        no_status_bar;
    bool        no_debug_sock;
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
            "  --debug-sock <path>     Listen for live AF_UNIX debug/puppet control on <path>\n"
            "  --no-debug-sock         Disable automatic /tmp/ivory-xl1200-<pid>.sock in GUI mode\n"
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
        } else if (strcmp(arg, "--debug-sock") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --debug-sock requires a path\n");
                return false;
            }
            cfg->debug_sock_path = argv[++i];
        } else if (strcmp(arg, "--no-debug-sock") == 0) {
            cfg->no_debug_sock = true;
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
    if (cfg->debug_sock_path && cfg->no_debug_sock) {
        fprintf(stderr, "error: --debug-sock and --no-debug-sock are mutually exclusive\n");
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

static void print_final_state(const IvoryCpu *cpu, const MerlinBoard *board,
                              const IvoryMem *mem, IvoryStatus status) {
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    debug_ctl_compute_vram_metrics(board, mem, &vram_nonzero, &vram_nonbg, &vram_hash);

    printf("\n=== XL1200 Final State ===\n");
    printf("  status       = %d (%s)\n", (int)status, debug_ctl_status_name(status));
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
           (int)cpu->last_status, debug_ctl_status_name(cpu->last_status),
           (unsigned)cpu->last_trap, cpu->last_fault_vma);
    if (cpu->error_msg[0] != '\0') {
        printf("  error_msg    = %s\n", cpu->error_msg);
    }
}

/* ========================================================================== *
 * Hardware-Level Console Puppet Driver                                       *
 * ========================================================================== */

typedef struct PuppetContext {
    IvoryCpu       *cpu;
    MerlinBoard    *board;
    const IvoryMem *mem;
    DebugCtlServer *dbg;
    uint32_t        break_vma;
    bool            has_break;
    bool            sdl_opened;
    bool            quit_requested;
    IvoryStatus     last_run_status;
    bool            had_error;
} PuppetContext;

static void puppet_print_state_line(const char *cmd, const PuppetContext *ctx) {
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, &vram_nonzero, &vram_nonbg, &vram_hash);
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
        IvoryStatus st = debug_ctl_run_budget(ctx->cpu, ctx->board, ctx->mem, ctx->dbg, n,
                                              ctx->break_vma, ctx->has_break, ctx->sdl_opened, &exec);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR step status=%d (%s) executed=%" PRIu64 " pc=%s:0x%08X\n",
                   (int)st, debug_ctl_status_name(st), exec, pc_phase_name(ctx->cpu),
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
        debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &initial_hash);

        uint64_t total = 0U;
        bool changed = false;
        uint64_t cur_hash = initial_hash;
        IvoryStatus st = IVORY_OK;

        while (total < max_steps && !ctx->cpu->halted && !ctx->board->console.quit_requested) {
            uint64_t slice = (max_steps - total < chunk) ? (max_steps - total) : chunk;
            uint64_t exec = 0U;
            st = debug_ctl_run_budget(ctx->cpu, ctx->board, ctx->mem, ctx->dbg, slice,
                                      ctx->break_vma, ctx->has_break, ctx->sdl_opened, &exec);
            ctx->last_run_status = st;
            total += exec;

            debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &cur_hash);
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
                   (int)st, debug_ctl_status_name(st), total, pc_phase_name(ctx->cpu),
                   (uint32_t)ctx->cpu->pc.q.pointer);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }

        size_t vram_nonzero = 0U;
        size_t vram_nonbg = 0U;
        debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, &vram_nonzero, &vram_nonbg, &cur_hash);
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
        IvoryStatus st = debug_ctl_run_budget(ctx->cpu, ctx->board, ctx->mem, ctx->dbg,
                                              PUPPET_KEY_EDGE_STEPS,
                                              ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR key status=%d (%s) name=%s\n", (int)st, debug_ctl_status_name(st), rest);
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        (void)console_hw_push_named_key(&ctx->board->console, rest, false, true);
        st = debug_ctl_run_budget(ctx->cpu, ctx->board, ctx->mem, ctx->dbg, PUPPET_KEY_EDGE_STEPS,
                                  ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
        ctx->last_run_status = st;
        if ((int)st < 0) {
            printf("ERR key status=%d (%s) name=%s\n", (int)st, debug_ctl_status_name(st), rest);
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
            IvoryStatus st = debug_ctl_run_budget(ctx->cpu, ctx->board, ctx->mem, ctx->dbg,
                                                  PUPPET_KEY_EDGE_STEPS,
                                                  ctx->break_vma, ctx->has_break, ctx->sdl_opened, NULL);
            ctx->last_run_status = st;
            if ((int)st < 0) {
                printf("ERR type status=%d (%s) sent=%zu\n", (int)st, debug_ctl_status_name(st), sent);
                fflush(stdout);
                ctx->had_error = true;
                return false;
            }
        }
        uint64_t vram_hash = 0U;
        debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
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
        IvoryStatus st = debug_ctl_dump_vram_pbm(rest, ctx->board, ctx->mem, false);
        if (st != IVORY_OK) {
            printf("ERR dump path=%s status=%d (%s)\n", rest, (int)st, debug_ctl_status_name(st));
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        uint64_t vram_hash = 0U;
        debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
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
        ctx->board->console.cpu_paused = (ctx->dbg && ctx->dbg->active) ? ctx->dbg->paused : false;
        IvoryStatus st = debug_ctl_dump_panel_ppm(rest, &ctx->board->console, ctx->mem, false);
        if (st != IVORY_OK) {
            printf("ERR dump-panel path=%s status=%d (%s)\n", rest, (int)st, debug_ctl_status_name(st));
            fflush(stdout);
            ctx->had_error = true;
            return false;
        }
        uint64_t vram_hash = 0U;
        debug_ctl_compute_vram_metrics(ctx->board, ctx->mem, NULL, NULL, &vram_hash);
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
    DebugCtlServer dbg;
    debug_ctl_init(&dbg);

    /* Ignore SIGPIPE for AF_UNIX clients; handle SIGINT/SIGTERM for clean socket unlink */
    (void)signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = handle_stop_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);
    }

    merlin_init(board, cfg.headless);
    if (cfg.no_status_bar) {
        board->console.status_bar_enabled = false;
    }

    if (cfg.disk_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_path, true);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_rw_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_rw_path, false);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach RW SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_rw_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_overlay_path) {
        IvoryStatus st = scsi_wd33c93_attach_disk_overlay(&board->scsi, 0U,
                                                          cfg.disk_overlay_path,
                                                          cfg.overlay_file_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach overlay SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_overlay_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (cfg.cdrom_path) {
        IvoryStatus st = scsi_wd33c93_attach_cdrom(&board->scsi, DEFAULT_CDROM_SCSI_ID, cfg.cdrom_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI CD-ROM '%s' (status %d: %s)\n",
                    cfg.cdrom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    {
        IvoryStatus st = ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_mem_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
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
                    cfg.rom_path, (int)st, debug_ctl_status_name(st));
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
                    cfg.rom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (cfg.kernel_path) {
        IfepImage kernel_img;
        IvoryStatus st = ifep_load_file(cfg.kernel_path, &kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load kernel '%s' (status %d: %s)\n",
                    cfg.kernel_path, (int)st, debug_ctl_status_name(st));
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
                    cfg.kernel_path, (int)st, debug_ctl_status_name(st));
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
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;
    }

    IvoryStatus run_status = IVORY_OK;
    bool puppet_active = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) || cfg.puppet_stdio;

    /* Open live AF_UNIX debug/puppet control socket */
    if (cfg.debug_sock_path) {
        IvoryStatus st = debug_ctl_open(&dbg, cfg.debug_sock_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open debug socket '%s' (status %d: %s)\n",
                    cfg.debug_sock_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  debug_sock   = %s\n", dbg.sock_path);
        fflush(stdout);
    } else if (!cfg.headless && !cfg.no_debug_sock && !puppet_active) {
        char auto_sock[DEBUG_CTL_PATH_CAP];
        snprintf(auto_sock, sizeof(auto_sock), "/tmp/ivory-xl1200-%ld.sock", (long)getpid());
        IvoryStatus st = debug_ctl_open(&dbg, auto_sock);
        if (st == IVORY_OK) {
            printf("  debug_sock   = %s\n", dbg.sock_path);
            fflush(stdout);
        } else {
            fprintf(stderr, "warning: failed to open auto debug socket '%s' (status %d: %s)\n",
                    auto_sock, (int)st, debug_ctl_status_name(st));
        }
    }

    if (puppet_active) {
        PuppetContext pctx;
        memset(&pctx, 0, sizeof(pctx));
        pctx.cpu = cpu;
        pctx.board = board;
        pctx.mem = mem;
        pctx.dbg = dbg.active ? &dbg : NULL;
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
        if (cfg.has_steps) {
            run_status = debug_ctl_run_budget(cpu, board, mem, dbg.active ? &dbg : NULL,
                                              cfg.max_steps, cfg.break_vma, cfg.has_break,
                                              sdl_opened, NULL);
        } else {
            bool halt_announced = false;
            IvoryStatus halt_status = IVORY_OK;

            while (!g_stop_requested && !board->console.quit_requested && !dbg.quit_requested) {
                if (dbg.active) {
                    (void)debug_ctl_poll(&dbg, cpu, board, mem, sdl_opened);
                    if (g_stop_requested || board->console.quit_requested || dbg.quit_requested) {
                        break;
                    }
                }
                if (cpu->halted || halt_announced || (int)run_status < 0) {
                    if (!dbg.active) {
                        break;
                    }
                    if (!halt_announced) {
                        halt_status = ((int)run_status < 0)
                                          ? run_status
                                          : (((int)cpu->last_status < 0)
                                                 ? cpu->last_status
                                                 : IVORY_HALTED);
                        cpu->halted = true;
                        dbg.paused = false;
                        board->console.cpu_halted = true;
                        board->console.cpu_paused = false;
                        printf("\n[HALTED] status=%d (%s) pc=%s:0x%08X leds=0x%08X — debug socket remains active at %s (close window, Ctrl-C, or 'xl1200-ctl.sh quit' to exit)\n",
                               (int)halt_status, debug_ctl_status_name(halt_status),
                               pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
                               board->leds, dbg.sock_path);
                        fflush(stdout);
                        halt_announced = true;
                    }
                    board->console.cpu_halted = cpu->halted;
                    board->console.cpu_paused = false;
                    if (sdl_opened) {
                        sdl_console_poll_events(&board->console);
                        sdl_console_present(&board->console, mem);
                    }
                    (void)debug_ctl_wait_fds(&dbg, 16);
                    continue;
                }
                if (dbg.active && dbg.paused) {
                    board->console.cpu_halted = cpu->halted;
                    board->console.cpu_paused = true;
                    if (sdl_opened) {
                        sdl_console_poll_events(&board->console);
                        sdl_console_present(&board->console, mem);
                    }
                    (void)debug_ctl_wait_fds(&dbg, 16);
                    continue;
                }
                run_status = debug_ctl_run_budget(cpu, board, mem, dbg.active ? &dbg : NULL,
                                                  MAIN_CONTINUOUS_SLICE, cfg.break_vma, cfg.has_break,
                                                  sdl_opened, NULL);
                if (g_stop_requested) {
                    break;
                }
                if ((int)run_status < 0 || run_status == IVORY_HALTED || cpu->halted) {
                    if (!dbg.active) {
                        break;
                    }
                    continue;
                }
                if (cfg.has_break && (uint32_t)cpu->pc.q.pointer == cfg.break_vma) {
                    break;
                }
            }
            if (halt_announced) {
                run_status = halt_status;
            }
        }
        print_final_state(cpu, board, mem, run_status);
        if ((int)run_status < 0) {
            exit_code = 1;
        }
    }

    if (cfg.dump_pbm_path) {
        IvoryStatus st = debug_ctl_dump_vram_pbm(cfg.dump_pbm_path, board, mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump PBM '%s' (status %d: %s)\n",
                    cfg.dump_pbm_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
        }
    }

    if (cfg.dump_panel_ppm_path) {
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = (dbg.active && !cpu->halted) ? dbg.paused : false;
        IvoryStatus st = debug_ctl_dump_panel_ppm(cfg.dump_panel_ppm_path, &board->console,
                                                  mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump panel PPM '%s' (status %d: %s)\n",
                    cfg.dump_panel_ppm_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
        }
    }

cleanup:
    debug_ctl_close(&dbg);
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
