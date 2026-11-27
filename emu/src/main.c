/*
 * main.c — Symbolics XL1200 Hardware Emulator CLI, Strict 2-Thread Runtime & Puppet
 */

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_core_api.h"
#include "ivory_emu.h"
#include "ivory_keymap.h"
#include "ivory_snapshot.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAIN_CONTINUOUS_SLICE     UINT64_C(50000)
#define MAIN_IDLE_PROBE_SLICE     UINT64_C(2000)
#define MAIN_IDLE_YIELD_MIN_US    UINT64_C(50)
#define MAIN_IDLE_YIELD_MAX_US    UINT64_C(1500)
#define HOST_INPUT_Q_CAP          256U

#define DEFAULT_CDROM_SCSI_ID     UINT8_C(4)
#define MAX_CLI_SCSI_DEVS         16U

static volatile sig_atomic_t g_stop_requested = 0;

static void handle_stop_signal(int signo) {
    (void)signo;
    g_stop_requested = 1;
}

#if defined(_WIN32)
static EmuCond *g_win_ctrl_wake_cv = NULL;

static BOOL WINAPI handle_win_ctrl(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT ||
        ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_SHUTDOWN_EVENT) {
        g_stop_requested = 1;
        if (g_win_ctrl_wake_cv) {
            emu_cond_broadcast(g_win_ctrl_wake_cv);
        }
        return TRUE;
    }
    return FALSE;
}
#endif

static void main_apply_overscan_config(Xl1200Console *con, bool trim) {
    if (!con) {
        return;
    }
    con->overscan_trim = trim;
    if (trim) {
        con->view_x = XL1200_OVERSCAN_TRIM_X;
        con->view_y = XL1200_OVERSCAN_TRIM_Y;
        con->view_w = XL1200_OVERSCAN_TRIM_W;
        con->view_h = XL1200_OVERSCAN_TRIM_H;
    } else {
        con->view_x = 0U;
        con->view_y = 0U;
        con->view_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
        con->view_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    }
}

typedef enum ClockMode {
    CLOCK_MODE_AUTO          = 0,
    CLOCK_MODE_REALTIME      = 1,
    CLOCK_MODE_DETERMINISTIC = 2
} ClockMode;

typedef enum CliScsiMode {
    CLI_SCSI_RO      = 0,
    CLI_SCSI_RW      = 1,
    CLI_SCSI_OVERLAY = 2
} CliScsiMode;

typedef struct CliScsiSpec {
    uint8_t        target_id;
    ScsiDeviceKind kind;
    CliScsiMode    mode;
    char           path[512];
    char           overlay_path[512];
} CliScsiSpec;

#define MAX_CLI_ETH_HOSTFWDS 16U

typedef struct EmuCliConfig {
    const char      *rom_path;
    const char      *kernel_path;
    const char      *disk_path;
    const char      *disk_rw_path;
    const char      *disk_overlay_path;
    const char      *overlay_file_path;
    const char      *cdrom_path;
    const char      *eth_tap_ifname;
    const char      *eth_veth_ifname;
    bool             eth_user;
    const char      *eth_net_cidr;
    EthSlirpHostFwd  eth_hostfwds[MAX_CLI_ETH_HOSTFWDS];
    size_t           num_eth_hostfwds;
    bool             has_eth_mac;
    uint8_t          eth_mac[6];
    CliScsiSpec scsi_devs[MAX_CLI_SCSI_DEVS];
    size_t      num_scsi_devs;
    const char *dump_pbm_path;
    const char *dump_panel_ppm_path;
    const char *debug_sock_path;
    const char *debug_tcp_spec;
    const char *core_so_path;
    const char *load_snap_path;
    uint64_t    ckpt_interval;
    uint32_t    ckpt_max;
    uint64_t    ckpt_ttl;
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
    ClockMode   clock_mode;
    bool          mouse_capture_mode;
    bool          overscan_trim;
    bool          idle_yield;
    bool          mlock_state;
    IvoryKeymapId keymap_id;
    bool          list_keymaps;
    const char   *record_y4m_path;
    uint32_t      record_fps;
} EmuCliConfig;

static void print_keymaps_list(void) {
    printf("Available keyboard mappings (%u profiles):\n", (unsigned)IVORY_KEYMAP_COUNT);
    for (uint32_t i = 0U; i < (uint32_t)IVORY_KEYMAP_COUNT; i++) {
        const IvoryKeymapInfo *info = ivory_keymap_info((IvoryKeymapId)i);
        if (info) {
            printf("  %-12s [%-4s] %-34s (%s)\n",
                   info->cli_name, info->badge_tag, info->display_name, info->source_ref);
        }
    }
}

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
            "  --scsi-disk <id>:<path>[:ro|:rw|:overlay[=<ovl>]]\n"
            "                          Attach SCSI disk on target ID 0..6 (repeatable; default :ro)\n"
            "  --scsi-cdrom <id>:<path> Attach SCSI CD-ROM on target ID 0..6 (repeatable)\n"
            "  --scsi-tape <id>:<path>[:ro|:rw]\n"
            "                          Attach SIMH .tap SCSI tape on target ID 0..6 (repeatable; default :rw)\n"
            "  --eth-tap <ifname>      Attach Intel 82586 Ethernet to Linux TAP interface\n"
            "  --eth-veth <ifname>     Attach Intel 82586 Ethernet via AF_PACKET raw socket\n"
            "  --eth-user              Attach unprivileged user-mode TCP/IP NAT via libslirp\n"
            "  --eth-net <cidr>        Virtual subnet for --eth-user (default: 10.0.2.0/24)\n"
            "  --eth-hostfwd <spec>    Forward host port for --eth-user (repeatable;\n"
            "                          tcp|udp:[hostaddr]:<hport>-[guestaddr]:<gport>)\n"
            "  --eth-mac <xx:xx:xx:xx:xx:xx>\n"
            "                          Set 48-bit MAC in NVRAM, I/O ID ROM, and Intel 82586\n"
            "                          (FEP expects Symbolics OUI 08:00:05:xx:xx:xx; default 08:00:05:00:00:01)\n"
            "  --dump-pbm <path>       Dump 1152x896 monochrome VRAM to P4 PBM on exit\n"
            "  --dump-panel-ppm <path> Dump composite VRAM + LED status bar to P6 PPM on exit\n"
            "  --no-status-bar         Disable bottom 28px XL1200 hardware LED status strip\n"
            "  --debug-sock <path>     Listen for live AF_UNIX / Win32 Named Pipe debug control\n"
            "  --debug-pipe <name>     Alias for --debug-sock (Win32 Named Pipe \\\\.\\pipe\\<name>)\n"
            "  --debug-tcp <[addr]:p>  Also listen for live debug control on dual-stack TCP\n"
            "  --no-debug-sock         Disable automatic local debug IPC in GUI mode\n"
            "  --no-debug-pipe         Alias for --no-debug-sock\n"
            "  --core-so <path>        Override path to hot-reloadable libivory_core.so\n"
            "  --load <path>           Load saved sparse .snap file after device setup\n"
            "  --ckpt-interval <N>     Auto-checkpoint every N instructions (0 = disabled)\n"
            "  --ckpt-max <M>          Max retained checkpoints before evicting oldest unpinned (0 = unlimited)\n"
            "  --ckpt-ttl <sec>        Expire unpinned checkpoints older than <sec> seconds (0 = disabled)\n"
            "  --puppet <commands>     Run semicolon/newline-separated puppet script\n"
            "  --puppet-file <path>    Run puppet command script from file\n"
            "  --puppet-stdio          Run interactive line-by-line puppet on stdin/stdout\n"
            "  --headless              Disable SDL3 console window\n"
            "  --trace                 Enable instruction execution trace\n"
            "  --steps <count>         Stop after <count> instructions\n"
            "  --break <hex_vma>       Break at VMA (hex, e.g. 0xF8007162)\n"
            "  --clock <realtime|deterministic>\n"
            "                          Timer pacing mode (default: realtime for continuous runs,\n"
            "                          deterministic for --steps / --puppet)\n"
            "  --overscan <trim|full>  Display/capture viewport (default: trim 1084x812; full 1152x896)\n"
            "  --mouse-mode <capture|relative>\n"
            "                          Host pointer mode (default: capture on click; relative uncaptured)\n"
            "  --keymap <name>         Select host keyboard mapping profile (default: xl1200)\n"
            "  --list-keymaps          List all supported keyboard mapping profiles and exit\n"
            "  --idle-yield            Enable hardware-only idle yield in realtime mode (default)\n"
            "  --no-idle-yield         Disable idle yield (full-speed spin for throughput benchmarks)\n"
            "  --mlock-state           Lock page-aligned CPU/Mem/Board state structs in RAM via mlock()\n"
            "  --record-y4m <path>     Record YUV4MPEG2 (.y4m) video to <path>\n"
            "  --record-fps <N>        Video recording frame rate 1..60 (default: 15)\n"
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

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static bool parse_eth_mac(const char *s, uint8_t out_mac[6]) {
    if (!s || strlen(s) != 17U) {
        return false;
    }
    char sep = s[2];
    if (sep != ':' && sep != '-') {
        return false;
    }
    for (size_t i = 0U; i < 6U; i++) {
        size_t off = i * 3U;
        int hi = hex_nibble(s[off]);
        int lo = hex_nibble(s[off + 1U]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        if (i < 5U && s[off + 2U] != sep) {
            return false;
        }
        out_mac[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static bool parse_scsi_spec(const char *arg, ScsiDeviceKind kind, CliScsiSpec *out) {
    if (!arg || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->kind = kind;

    const char *first_colon = strchr(arg, ':');
    if (!first_colon || first_colon == arg || first_colon[1] == '\0') {
        return false;
    }

    char id_buf[16];
    size_t id_len = (size_t)(first_colon - arg);
    if (id_len >= sizeof(id_buf)) {
        return false;
    }
    memcpy(id_buf, arg, id_len);
    id_buf[id_len] = '\0';

    uint64_t tid = 0U;
    if (!parse_u64(id_buf, 10, &tid) || tid > 6U) {
        return false;
    }
    out->target_id = (uint8_t)tid;

    const char *rest = first_colon + 1;
    const char *path_end = rest + strlen(rest);

    if (kind == SCSI_DEV_DISK) {
        out->mode = CLI_SCSI_RO;
        const char *last_colon = strrchr(rest, ':');
        if (last_colon && last_colon > rest) {
            const char *suf = last_colon + 1;
            if (strcmp(suf, "ro") == 0) {
                out->mode = CLI_SCSI_RO;
                path_end = last_colon;
            } else if (strcmp(suf, "rw") == 0) {
                out->mode = CLI_SCSI_RW;
                path_end = last_colon;
            } else if (strcmp(suf, "overlay") == 0) {
                out->mode = CLI_SCSI_OVERLAY;
                path_end = last_colon;
            } else if (strncmp(suf, "overlay=", 8U) == 0 && suf[8] != '\0') {
                size_t ovl_len = strlen(suf + 8);
                if (ovl_len >= sizeof(out->overlay_path)) {
                    return false;
                }
                out->mode = CLI_SCSI_OVERLAY;
                memcpy(out->overlay_path, suf + 8, ovl_len + 1U);
                path_end = last_colon;
            }
        }
    } else if (kind == SCSI_DEV_TAPE) {
        out->mode = CLI_SCSI_RW;
        const char *last_colon = strrchr(rest, ':');
        if (last_colon && last_colon > rest) {
            const char *suf = last_colon + 1;
            if (strcmp(suf, "ro") == 0) {
                out->mode = CLI_SCSI_RO;
                path_end = last_colon;
            } else if (strcmp(suf, "rw") == 0) {
                out->mode = CLI_SCSI_RW;
                path_end = last_colon;
            }
        }
    } else {
        out->mode = CLI_SCSI_RO;
    }

    size_t path_len = (size_t)(path_end - rest);
    if (path_len == 0U || path_len >= sizeof(out->path)) {
        return false;
    }
    memcpy(out->path, rest, path_len);
    out->path[path_len] = '\0';
    return true;
}

static bool parse_args(int argc, char **argv, EmuCliConfig *cfg, bool *show_help) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->record_fps = 15U;
    cfg->mouse_capture_mode = true;
    cfg->overscan_trim = true;
    cfg->idle_yield = true;
    cfg->keymap_id = IVORY_KEYMAP_XL1200;
    *show_help = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            *show_help = true;
            return true;
        } else if (strcmp(arg, "--list-keymaps") == 0) {
            cfg->list_keymaps = true;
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
        } else if (strcmp(arg, "--scsi-disk") == 0 ||
                   strcmp(arg, "--scsi-cdrom") == 0 ||
                   strcmp(arg, "--scsi-tape") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires <id>:<path>\n", arg);
                return false;
            }
            if (cfg->num_scsi_devs >= MAX_CLI_SCSI_DEVS) {
                fprintf(stderr, "error: too many --scsi-* options (max %u)\n", MAX_CLI_SCSI_DEVS);
                return false;
            }
            ScsiDeviceKind sk = (strcmp(arg, "--scsi-disk") == 0) ? SCSI_DEV_DISK
                                : (strcmp(arg, "--scsi-cdrom") == 0) ? SCSI_DEV_CDROM
                                                                      : SCSI_DEV_TAPE;
            const char *spec = argv[++i];
            if (!parse_scsi_spec(spec, sk, &cfg->scsi_devs[cfg->num_scsi_devs])) {
                fprintf(stderr, "error: invalid %s spec '%s' (expected <0..6>:<path>)\n", arg, spec);
                return false;
            }
            cfg->num_scsi_devs++;
        } else if (strcmp(arg, "--eth-tap") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-tap requires an interface name\n");
                return false;
            }
            cfg->eth_tap_ifname = argv[++i];
        } else if (strcmp(arg, "--eth-veth") == 0 || strcmp(arg, "--eth-packet") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires an interface name\n", arg);
                return false;
            }
            cfg->eth_veth_ifname = argv[++i];
        } else if (strcmp(arg, "--eth-user") == 0) {
            cfg->eth_user = true;
        } else if (strcmp(arg, "--eth-net") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-net requires an IPv4 CIDR (e.g. 10.0.2.0/24)\n");
                return false;
            }
            cfg->eth_net_cidr = argv[++i];
        } else if (strcmp(arg, "--eth-hostfwd") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-hostfwd requires <tcp|udp>:[haddr]:<hport>-[gaddr]:<gport>\n");
                return false;
            }
            if (cfg->num_eth_hostfwds >= MAX_CLI_ETH_HOSTFWDS) {
                fprintf(stderr, "error: too many --eth-hostfwd options (max %u)\n",
                        MAX_CLI_ETH_HOSTFWDS);
                return false;
            }
            const char *fw_spec = argv[++i];
            if (!eth_slirp_parse_hostfwd(fw_spec, &cfg->eth_hostfwds[cfg->num_eth_hostfwds])) {
                fprintf(stderr,
                        "error: invalid --eth-hostfwd '%s' (expected tcp|udp:[haddr]:<hport>-[gaddr]:<gport>)\n",
                        fw_spec);
                return false;
            }
            cfg->num_eth_hostfwds++;
        } else if (strcmp(arg, "--eth-mac") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-mac requires xx:xx:xx:xx:xx:xx\n");
                return false;
            }
            const char *ms = argv[++i];
            if (!parse_eth_mac(ms, cfg->eth_mac)) {
                fprintf(stderr, "error: invalid --eth-mac '%s' (expected xx:xx:xx:xx:xx:xx)\n", ms);
                return false;
            }
            cfg->has_eth_mac = true;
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
        } else if (strcmp(arg, "--debug-sock") == 0 || strcmp(arg, "--debug-pipe") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires a path or pipe name\n", arg);
                return false;
            }
            cfg->debug_sock_path = argv[++i];
        } else if (strcmp(arg, "--debug-tcp") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --debug-tcp requires <[addr]:port>\n");
                return false;
            }
            cfg->debug_tcp_spec = argv[++i];
        } else if (strcmp(arg, "--no-debug-sock") == 0 || strcmp(arg, "--no-debug-pipe") == 0) {
            cfg->no_debug_sock = true;
        } else if (strcmp(arg, "--core-so") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --core-so requires a path\n");
                return false;
            }
            cfg->core_so_path = argv[++i];
        } else if (strcmp(arg, "--load") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --load requires a path\n");
                return false;
            }
            cfg->load_snap_path = argv[++i];
        } else if (strcmp(arg, "--ckpt-interval") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --ckpt-interval requires an integer\n");
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 0, &val)) {
                fprintf(stderr, "error: invalid --ckpt-interval value '%s'\n", argv[i]);
                return false;
            }
            cfg->ckpt_interval = val;
        } else if (strcmp(arg, "--ckpt-max") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --ckpt-max requires an integer\n");
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 0, &val) || val > UINT32_MAX) {
                fprintf(stderr, "error: invalid --ckpt-max value '%s'\n", argv[i]);
                return false;
            }
            cfg->ckpt_max = (uint32_t)val;
        } else if (strcmp(arg, "--ckpt-ttl") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --ckpt-ttl requires an integer\n");
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 0, &val)) {
                fprintf(stderr, "error: invalid --ckpt-ttl value '%s'\n", argv[i]);
                return false;
            }
            cfg->ckpt_ttl = val;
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
        } else if (strcmp(arg, "--clock") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --clock requires 'realtime' or 'deterministic'\n");
                return false;
            }
            const char *mode = argv[++i];
            if (strcmp(mode, "realtime") == 0) {
                cfg->clock_mode = CLOCK_MODE_REALTIME;
            } else if (strcmp(mode, "deterministic") == 0) {
                cfg->clock_mode = CLOCK_MODE_DETERMINISTIC;
            } else {
                fprintf(stderr, "error: invalid --clock mode '%s' (expected 'realtime' or 'deterministic')\n",
                        mode);
                return false;
            }
        } else if (strcmp(arg, "--overscan") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --overscan requires 'trim' or 'full'\n");
                return false;
            }
            const char *mode = argv[++i];
            if (strcmp(mode, "trim") == 0) {
                cfg->overscan_trim = true;
            } else if (strcmp(mode, "full") == 0) {
                cfg->overscan_trim = false;
            } else {
                fprintf(stderr, "error: invalid --overscan mode '%s' (expected 'trim' or 'full')\n",
                        mode);
                return false;
            }
        } else if (strcmp(arg, "--mouse-mode") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --mouse-mode requires 'capture' or 'relative'\n");
                return false;
            }
            const char *mode = argv[++i];
            if (strcmp(mode, "capture") == 0) {
                cfg->mouse_capture_mode = true;
            } else if (strcmp(mode, "relative") == 0) {
                cfg->mouse_capture_mode = false;
            } else {
                fprintf(stderr, "error: invalid --mouse-mode '%s' (expected 'capture' or 'relative')\n",
                        mode);
                return false;
            }
        } else if (strcmp(arg, "--keymap") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --keymap requires a profile name (use --list-keymaps)\n");
                return false;
            }
            const char *kname = argv[++i];
            if (!ivory_keymap_parse_name(kname, &cfg->keymap_id)) {
                fprintf(stderr, "error: unknown --keymap '%s' (use --list-keymaps to list profiles)\n",
                        kname);
                return false;
            }
        } else if (strcmp(arg, "--idle-yield") == 0) {
            cfg->idle_yield = true;
        } else if (strcmp(arg, "--no-idle-yield") == 0) {
            cfg->idle_yield = false;
        } else if (strcmp(arg, "--mlock-state") == 0) {
            cfg->mlock_state = true;
        } else if (strcmp(arg, "--record-y4m") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --record-y4m requires a path\n");
                return false;
            }
            cfg->record_y4m_path = argv[++i];
        } else if (strcmp(arg, "--record-fps") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --record-fps requires an integer 1..60\n");
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 0, &val) || val == 0U || val > 60U) {
                fprintf(stderr, "error: invalid --record-fps value '%s' (expected 1..60)\n", argv[i]);
                return false;
            }
            cfg->record_fps = (uint32_t)val;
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
    int eth_modes = (cfg->eth_tap_ifname ? 1 : 0) +
                    (cfg->eth_veth_ifname ? 1 : 0) +
                    (cfg->eth_user ? 1 : 0);
    if (eth_modes > 1) {
        fprintf(stderr, "error: --eth-tap, --eth-veth, and --eth-user are mutually exclusive\n");
        return false;
    }
    if ((cfg->eth_net_cidr != NULL || cfg->num_eth_hostfwds > 0U) && !cfg->eth_user) {
        fprintf(stderr, "error: --eth-net and --eth-hostfwd require --eth-user\n");
        return false;
    }

    bool used_scsi_id[WD33C93_MAX_TARGETS];
    memset(used_scsi_id, 0, sizeof(used_scsi_id));
    if (disk_modes > 0) {
        used_scsi_id[0] = true;
    }
    if (cfg->cdrom_path) {
        used_scsi_id[DEFAULT_CDROM_SCSI_ID] = true;
    }
    for (size_t i = 0U; i < cfg->num_scsi_devs; i++) {
        uint8_t tid = cfg->scsi_devs[i].target_id;
        if (tid >= 7U) {
            fprintf(stderr, "error: SCSI target ID %u out of range (must be 0..6)\n", (unsigned)tid);
            return false;
        }
        if (used_scsi_id[tid]) {
            fprintf(stderr, "error: duplicate SCSI target ID %u\n", (unsigned)tid);
            return false;
        }
        used_scsi_id[tid] = true;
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

typedef enum HostInputKind {
    HOST_IN_KEY_PKT      = 1,
    HOST_IN_MOUSE        = 2,
    HOST_IN_NMI          = 3,
    HOST_IN_RESET        = 4,
    HOST_IN_PAUSE_TOGGLE = 5,
    HOST_IN_QUIT         = 6,
    HOST_IN_MEDIA_ATTACH = 7,
    HOST_IN_MEDIA_DETACH = 8,
    HOST_IN_KEYMAP_SET   = 9,
    HOST_IN_POWER_RESET  = 10
} HostInputKind;

typedef struct HostInputEvent {
    HostInputKind kind;
    uint16_t      key_packet;
    int32_t       dx;
    int32_t       dy;
    uint8_t       buttons;
    uint8_t       target_id;
    Xl1200MediaOp media_op;
    uint32_t      keymap_id;
    char          media_path[512];
} HostInputEvent;

typedef struct EmuRuntime {
    EmuCliConfig         *cfg;
    IvoryCpu             *cpu;
    IvoryMem             *mem;
    MerlinBoard          *board;
    DebugCtlServer       *dbg;
    IvoryCoreLoader      *core_loader;
    IvoryCheckpointStore *ckpts;
    uint32_t              break_vma;
    bool                  has_break;
    bool                  sdl_opened;
    IvoryStatus           run_status;

    EmuMutex              state_mu;
    EmuCond               wake_cv;
    EmuMutex              input_mu;
    HostInputEvent        input_q[HOST_INPUT_Q_CAP];
    uint32_t              input_head;
    uint32_t              input_tail;

    atomic_int            ctl_waiters;
    atomic_bool           stop_requested;
    atomic_bool           emu_done;
} EmuRuntime;

static void rt_signal_stop(EmuRuntime *rt) {
    if (!rt) {
        return;
    }
    atomic_store(&rt->stop_requested, true);
}

/* Lock hierarchy: state_mu -> input_mu (input_mu is always a leaf mutex). */
static void rt_lock_state(EmuRuntime *rt) {
    atomic_fetch_add(&rt->ctl_waiters, 1);
    emu_mutex_lock(&rt->state_mu);
}

static void rt_unlock_state(EmuRuntime *rt, bool wake_emu) {
    int prev = atomic_fetch_sub(&rt->ctl_waiters, 1);
    if (prev == 1 || wake_emu) {
        emu_cond_broadcast(&rt->wake_cv);
    }
    emu_mutex_unlock(&rt->state_mu);
}

static void host_input_push(EmuRuntime *rt, const HostInputEvent *ev) {
    if (!rt || !ev) {
        return;
    }
    emu_mutex_lock(&rt->input_mu);
    uint32_t next_tail = (rt->input_tail + 1U) % HOST_INPUT_Q_CAP;
    if (next_tail != rt->input_head) {
        rt->input_q[rt->input_tail] = *ev;
        rt->input_tail = next_tail;
    }
    emu_mutex_unlock(&rt->input_mu);
}

static bool host_input_pop(EmuRuntime *rt, HostInputEvent *out) {
    if (!rt || !out) {
        return false;
    }
    bool got = false;
    emu_mutex_lock(&rt->input_mu);
    if (rt->input_head != rt->input_tail) {
        *out = rt->input_q[rt->input_head];
        rt->input_head = (rt->input_head + 1U) % HOST_INPUT_Q_CAP;
        got = true;
    }
    emu_mutex_unlock(&rt->input_mu);
    return got;
}

static bool host_input_has_pending(EmuRuntime *rt) {
    if (!rt) {
        return false;
    }
    emu_mutex_lock(&rt->input_mu);
    bool pending = (rt->input_head != rt->input_tail);
    emu_mutex_unlock(&rt->input_mu);
    return pending;
}

typedef struct MainInputCtx {
    IvoryCoreLoader      *core;
    IvoryCheckpointStore *ckpts;
    const IvoryCpu       *cpu;
    MerlinBoard          *board;
    EmuRuntime           *rt;
} MainInputCtx;

static void main_input_on_key(void *ctx, Xl1200Console *con, uint16_t key_packet) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx) {
        return;
    }
    if (mctx->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_KEY_PKT;
        ev.key_packet = key_packet;
        host_input_push(mctx->rt, &ev);
        return;
    }
    if (!mctx->core || !mctx->core->api) {
        return;
    }
    if (mctx->ckpts && mctx->cpu) {
        ivory_ckpt_record_key(mctx->ckpts, mctx->cpu->instr_count, key_packet);
    }
    mctx->core->api->console_hw_push_key(con, key_packet);
    if (mctx->board) {
        mctx->board->dma_service_pending |= 0x01U;
    }
}

static void main_input_on_mouse(void *ctx, Xl1200Console *con, int32_t dx, int32_t dy,
                                uint8_t buttons) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx) {
        return;
    }
    if (mctx->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_MOUSE;
        ev.dx = dx;
        ev.dy = dy;
        ev.buttons = buttons;
        host_input_push(mctx->rt, &ev);
        return;
    }
    if (!mctx->core || !mctx->core->api) {
        return;
    }
    if (mctx->ckpts && mctx->cpu) {
        ivory_ckpt_record_mouse(mctx->ckpts, mctx->cpu->instr_count, dx, dy, buttons);
    }
    mctx->core->api->console_hw_push_mouse(con, dx, dy, buttons);
    if (mctx->board) {
        mctx->board->dma_service_pending |= 0x01U;
    }
}

static void main_ui_on_media_request(void *ctx, Xl1200MediaOp op, uint8_t target_id,
                                     const char *path) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.target_id = target_id;
    ev.media_op = op;
    if (op == XL1200_MEDIA_DETACH) {
        ev.kind = HOST_IN_MEDIA_DETACH;
    } else {
        if (!path || path[0] == '\0') {
            return;
        }
        ev.kind = HOST_IN_MEDIA_ATTACH;
        snprintf(ev.media_path, sizeof(ev.media_path), "%s", path);
    }
    host_input_push(mctx->rt, &ev);
}

static void main_ui_on_keymap_changed(void *ctx, uint32_t keymap_id) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = HOST_IN_KEYMAP_SET;
    ev.keymap_id = keymap_id;
    host_input_push(mctx->rt, &ev);
}

static void main_ui_on_power_reset(void *ctx) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = HOST_IN_POWER_RESET;
    host_input_push(mctx->rt, &ev);
}

typedef struct PuppetStdoutState {
    bool saw_err;
} PuppetStdoutState;

static bool puppet_stdout_write(void *ctx, const char *buf, size_t len) {
    PuppetStdoutState *st = (PuppetStdoutState *)ctx;
    if (st && len >= 4U && strncmp(buf, "ERR ", 4U) == 0) {
        st->saw_err = true;
    }
    if (len > 0U) {
        (void)fwrite(buf, 1U, len, stdout);
        fflush(stdout);
    }
    return true;
}

static bool puppet_run_buffer(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                              IvoryMem *mem, bool sdl_opened, const char *script,
                              bool *out_had_error) {
    size_t len = strlen(script);
    char *copy = (char *)malloc(len + 1U);
    if (!copy) {
        fprintf(stderr, "error: out of memory copying puppet script\n");
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    memcpy(copy, script, len + 1U);

    PuppetStdoutState st = { .saw_err = false };
    DebugCtlSink sink = { .write = puppet_stdout_write, .ctx = &st };

    char *p = copy;
    while (*p != '\0' && !dbg->quit_requested && !board->console.quit_requested) {
        char *sep = p;
        while (*sep != '\0' && *sep != ';' && *sep != '\n' && *sep != '\r') {
            sep++;
        }
        char saved = *sep;
        *sep = '\0';
        (void)debug_ctl_exec(dbg, &sink, p, cpu, board, mem, sdl_opened, true);
        if (st.saw_err || (int)cpu->last_status < 0) {
            if (out_had_error) {
                *out_had_error = true;
            }
            free(copy);
            return false;
        }
        if (saved == '\0') {
            break;
        }
        p = sep + 1;
    }

    free(copy);
    if (st.saw_err && out_had_error) {
        *out_had_error = true;
    }
    return !st.saw_err;
}

static bool puppet_run_file(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                            IvoryMem *mem, bool sdl_opened, const char *path,
                            bool *out_had_error) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: failed to open puppet file '%s'\n", path);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    int64_t flen = emu_ftell64(fp);
    if (flen < 0 || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    size_t len = (size_t)flen;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    if (len > 0U && fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    buf[len] = '\0';
    fclose(fp);

    bool ok = puppet_run_buffer(dbg, cpu, board, mem, sdl_opened, buf, out_had_error);
    free(buf);
    return ok;
}

static bool puppet_run_stdio(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                             IvoryMem *mem, bool sdl_opened, bool *out_had_error) {
    PuppetStdoutState st = { .saw_err = false };
    DebugCtlSink sink = { .write = puppet_stdout_write, .ctx = &st };
    char line[4096];
    while (!dbg->quit_requested && !board->console.quit_requested &&
           fgets(line, sizeof(line), stdin) != NULL) {
        (void)debug_ctl_exec(dbg, &sink, line, cpu, board, mem, sdl_opened, true);
        if ((int)cpu->last_status < 0) {
            if (out_had_error) {
                *out_had_error = true;
            }
            return false;
        }
    }
    if (st.saw_err && out_had_error) {
        *out_had_error = true;
    }
    return !st.saw_err && ((int)cpu->last_status >= 0);
}

static void service_panel_reset_requests(IvoryCpu *cpu, MerlinBoard *board,
                                         DebugCtlServer *dbg,
                                         bool *halt_announced,
                                         IvoryStatus *run_status,
                                         bool do_nmi,
                                         bool do_reset) {
    const IvoryCoreApi *api = (dbg && dbg->core) ? dbg->core->api : NULL;
    if (!api) {
        return;
    }

    if (do_nmi) {
        if (dbg && dbg->ckpts) {
            ivory_ckpt_record_nmi(dbg->ckpts, cpu->instr_count);
        }
        IvoryStatus nst = api->ivory_cpu_assert_reset_pin(cpu);
        board->console.cpu_halted = cpu->halted;
        if (!cpu->halted) {
            if (halt_announced) {
                *halt_announced = false;
            }
            if (run_status) {
                *run_status = IVORY_OK;
            }
            if (dbg) {
                if (dbg->active) {
                    dbg->break_hit = false;
                    board->console.cpu_paused = dbg->paused;
                }
                debug_ctl_clock_reset_anchor(dbg);
            }
        }
        printf("\n[PANEL] NMI asserted (RESET trap 0o5101) -> status=%d (%s) pc=%s:0x%08X halted=%s\n",
               (int)nst, debug_ctl_status_name(nst),
               pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
               cpu->halted ? "true" : "false");
        fflush(stdout);
    }

    if (do_reset) {
        if (dbg && dbg->ckpts) {
            ivory_ckpt_record_reset(dbg->ckpts, cpu->instr_count);
        }
        api->merlin_warm_reset(board);
        IvoryMem *m = cpu->mem;
        if (m && m->boot_prom && m->boot_prom_words > 0x40U && m->boot_prom[0x40].raw != 0U) {
            (void)api->ivory_cpu_assert_init(cpu);
        } else if (dbg && dbg->boot_entry_vma != 0U) {
            if (m) {
                api->ivory_mem_invalidate_map_cache(m);
            }
            api->ivory_cpu_reset(cpu, dbg->boot_entry_vma);
        } else {
            (void)api->ivory_cpu_assert_init(cpu);
        }
        if (halt_announced) {
            *halt_announced = false;
        }
        if (run_status) {
            *run_status = IVORY_OK;
        }
        if (dbg) {
            dbg->paused = false;
            dbg->break_hit = false;
            cpu->external_clock = dbg->realtime_clock;
            debug_ctl_clock_reset_anchor(dbg);
            if (dbg->video_rec.active) {
                dbg->video_rec.has_last_us = false;
            }
        }
        board->console.cpu_halted = false;
        board->console.cpu_paused = false;
        printf("\n[PANEL] VMEbus RESET asserted (SYSRESET* / INIT -> 0x%08X)\n",
               (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }
}

static void perform_cold_power_reset(IvoryCpu *cpu, MerlinBoard *board,
                                     DebugCtlServer *dbg, bool *halt_announced,
                                     IvoryStatus *run_status) {
    char err_buf[256];
    memset(err_buf, 0, sizeof(err_buf));
    IvoryStatus st = debug_ctl_power_reset(dbg, cpu, board, true, err_buf, sizeof(err_buf));
    if (st != IVORY_OK) {
        fprintf(stderr, "\n[PANEL] Cold Power Reset failed: %s\n",
                err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        fflush(stderr);
        return;
    }
    if (halt_announced) {
        *halt_announced = false;
    }
    if (run_status) {
        *run_status = IVORY_OK;
    }
    printf("\n[PANEL] Cold Power Reset (RAM/VRAM/IO-SRAM wiped -> 0x%08X)\n",
           (uint32_t)cpu->pc.q.pointer);
    fflush(stdout);
}

/* ========================================================================== *
 * Strict 2-Thread Continuous Runtime (Main Thread = SDL/UI/IPC, emu_thread)  *
 * ========================================================================== */

static void *emu_thread_main(void *arg) {
    EmuRuntime *rt = (EmuRuntime *)arg;
    IvoryCpu *cpu = rt->cpu;
    IvoryMem *mem = rt->mem;
    MerlinBoard *board = rt->board;
    DebugCtlServer *dbg = rt->dbg;

    bool halt_announced = false;
    IvoryStatus halt_status = IVORY_OK;
    IvoryStatus run_status = IVORY_OK;
    uint32_t idle_streak = 0U;
    uint32_t idle_cooldown = 0U;

    emu_mutex_lock(&rt->state_mu);

    while (!atomic_load(&rt->stop_requested) && !g_stop_requested &&
           !dbg->quit_requested && !board->console.quit_requested) {
        if (atomic_load(&rt->ctl_waiters) > 0) {
            while (atomic_load(&rt->ctl_waiters) > 0 &&
                   !atomic_load(&rt->stop_requested) && !g_stop_requested) {
                emu_cond_wait(&rt->wake_cv, &rt->state_mu);
            }
            continue;
        }

        const IvoryCoreApi *api = rt->core_loader->api;
        if (!api) {
            run_status = IVORY_ERR_INVALID_ARG;
            break;
        }

        /* Drain host input queue (keys, relative mouse, panel NMI/RST/PAUSE/QUIT) */
        HostInputEvent ev;
        while (host_input_pop(rt, &ev)) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            switch (ev.kind) {
            case HOST_IN_KEY_PKT:
                if (rt->ckpts) {
                    ivory_ckpt_record_key(rt->ckpts, cpu->instr_count, ev.key_packet);
                }
                api->console_hw_push_key(&board->console, ev.key_packet);
                board->dma_service_pending |= 0x01U;
                break;
            case HOST_IN_MOUSE:
                if (rt->ckpts) {
                    ivory_ckpt_record_mouse(rt->ckpts, cpu->instr_count,
                                            ev.dx, ev.dy, ev.buttons);
                }
                api->console_hw_push_mouse(&board->console, ev.dx, ev.dy, ev.buttons);
                board->dma_service_pending |= 0x01U;
                break;
            case HOST_IN_NMI:
                service_panel_reset_requests(cpu, board, dbg, &halt_announced, &run_status,
                                             true, false);
                break;
            case HOST_IN_RESET:
                service_panel_reset_requests(cpu, board, dbg, &halt_announced, &run_status,
                                             false, true);
                break;
            case HOST_IN_POWER_RESET:
                perform_cold_power_reset(cpu, board, dbg, &halt_announced, &run_status);
                break;
            case HOST_IN_PAUSE_TOGGLE:
                if (!cpu->halted) {
                    dbg->paused = !dbg->paused;
                    board->console.cpu_paused = dbg->paused;
                    if (!dbg->paused) {
                        debug_ctl_clock_reset_anchor(dbg);
                    }
                }
                break;
            case HOST_IN_QUIT:
                atomic_store(&rt->stop_requested, true);
                board->console.quit_requested = true;
                break;
            case HOST_IN_MEDIA_ATTACH: {
                IvoryStatus mst = IVORY_ERR_INVALID_ARG;
                const char *op_name = "media";
                if (ev.media_op == XL1200_MEDIA_ATTACH_CDROM) {
                    op_name = "CD-ROM";
                    mst = api->scsi_wd33c93_attach_cdrom(&board->scsi, ev.target_id, ev.media_path);
                } else if (ev.media_op == XL1200_MEDIA_ATTACH_TAPE_RW) {
                    op_name = "Tape (RW)";
                    mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                        ev.media_path, false);
                } else if (ev.media_op == XL1200_MEDIA_ATTACH_TAPE_RO) {
                    op_name = "Tape (RO)";
                    mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                        ev.media_path, true);
                } else if (ev.media_op == XL1200_MEDIA_CREATE_TAPE_RW) {
                    op_name = "New Blank Tape (RW)";
                    FILE *tfp = fopen(ev.media_path, "wb");
                    if (!tfp) {
                        fprintf(stderr, "[UI] Failed to create blank tape '%s': %s\n",
                                ev.media_path, strerror(errno));
                        mst = IVORY_ERR_IO;
                    } else {
                        static const uint8_t eom[4] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
                        bool wrote_ok = (fwrite(eom, 1U, sizeof(eom), tfp) == sizeof(eom));
                        if (fclose(tfp) != 0) {
                            wrote_ok = false;
                        }
                        if (!wrote_ok) {
                            fprintf(stderr, "[UI] Failed to write SIMH EOM marker to '%s'\n",
                                    ev.media_path);
                            mst = IVORY_ERR_IO;
                        } else {
                            mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                                ev.media_path, false);
                        }
                    }
                }
                if (mst == IVORY_OK) {
                    sdl_console_set_media_label(&board->console, ev.target_id, ev.media_path);
                    fprintf(stderr, "[UI] Attached %s on SCSI target %u: %s\n",
                            op_name, (unsigned)ev.target_id, ev.media_path);
                } else {
                    fprintf(stderr, "[UI] Failed to attach %s on SCSI target %u '%s' (status %d: %s)\n",
                            op_name, (unsigned)ev.target_id, ev.media_path,
                            (int)mst, debug_ctl_status_name(mst));
                }
                break;
            }
            case HOST_IN_MEDIA_DETACH:
                if (api->scsi_wd33c93_detach_target) {
                    api->scsi_wd33c93_detach_target(&board->scsi, ev.target_id);
                }
                sdl_console_set_media_label(&board->console, ev.target_id, NULL);
                fprintf(stderr, "[UI] Ejected SCSI target %u\n", (unsigned)ev.target_id);
                break;
            case HOST_IN_KEYMAP_SET: {
                if (rt->cfg && ev.keymap_id < (uint32_t)IVORY_KEYMAP_COUNT) {
                    rt->cfg->keymap_id = (IvoryKeymapId)ev.keymap_id;
                }
                const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)ev.keymap_id);
                fprintf(stderr, "[UI] Keyboard mapping -> %s [%s] (%s)\n",
                        kinfo ? kinfo->cli_name : "unknown",
                        kinfo ? kinfo->badge_tag : "?",
                        kinfo ? kinfo->display_name : "unknown");
                break;
            }
            }
        }

        if (atomic_load(&rt->stop_requested) || g_stop_requested ||
            dbg->quit_requested || board->console.quit_requested) {
            break;
        }

        /* If live debug command (nmi/reset/power-reset/rewind/load) un-halted CPU, exit halted wait */
        if (halt_announced && !cpu->halted) {
            halt_announced = false;
            run_status = IVORY_OK;
            debug_ctl_clock_reset_anchor(dbg);
        }

        if (cpu->halted || halt_announced || (int)run_status < 0) {
            if (!dbg->active && !rt->sdl_opened) {
                break;
            }
            if (!halt_announced) {
                halt_status = ((int)run_status < 0)
                                  ? run_status
                                  : (((int)cpu->last_status < 0)
                                         ? cpu->last_status
                                         : IVORY_HALTED);
                cpu->halted = true;
                dbg->paused = false;
                board->console.cpu_halted = true;
                board->console.cpu_paused = false;
                printf("\n[HALTED] status=%d (%s) pc=%s:0x%08X leds=0x%08X — %s%s\n",
                       (int)halt_status, debug_ctl_status_name(halt_status),
                       pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
                       board->leds,
                       dbg->active ? "debug socket remains active at " : "close window or Ctrl-C to exit",
                       dbg->active ? dbg->sock_path : "");
                fflush(stdout);
                halt_announced = true;
            }
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = false;
            debug_ctl_clock_reset_anchor(dbg);
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        if (dbg->paused) {
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = true;
            debug_ctl_clock_reset_anchor(dbg);
            idle_streak = 0U;
            idle_cooldown = 0U;
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        /* Snapshot hardware activity counters and CPU locality registers prior to slice */
        uint64_t prev_scsi = board->scsi.activity_count;
        uint64_t prev_tx = board->eth.tx_packets;
        uint64_t prev_rx = board->eth.rx_packets;
        uint64_t prev_ser = board->console.serial_rx_count[0] + board->console.serial_tx_count[0];
        uint64_t prev_vram_wr = board->vram_write_count;
        uint64_t prev_mmio = board->mmio_activity_count;
        uint32_t prev_fp = (uint32_t)cpu->fp.q.pointer;
        uint32_t prev_lp = (uint32_t)cpu->lp.q.pointer;
        uint32_t prev_pc = (uint32_t)cpu->pc.q.pointer;

        bool idle_probe = (idle_streak >= 3U || idle_cooldown > 0U);
        uint64_t slice = idle_probe ? MAIN_IDLE_PROBE_SLICE : MAIN_CONTINUOUS_SLICE;
        if (rt->ckpts && rt->ckpts->auto_interval > 0U &&
            rt->ckpts->next_auto_instr > cpu->instr_count) {
            uint64_t until_ckpt = rt->ckpts->next_auto_instr - cpu->instr_count;
            if (until_ckpt < slice) {
                slice = until_ckpt;
            }
        }

        bool need_step = (dbg->active && dbg->num_breakpoints > 0U) ||
                         (mem->num_watchpoints > 0U);
        if (need_step) {
            uint64_t done = 0U;
            IvoryStatus st = IVORY_OK;
            while (done < slice && !cpu->halted) {
                uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
                if (rt->has_break && cur_pc == rt->break_vma) {
                    break;
                }
                if (dbg->active && dbg->num_breakpoints > 0U &&
                    debug_ctl_has_breakpoint(dbg, cur_pc)) {
                    if (!dbg->break_hit || dbg->break_hit_vma != cur_pc) {
                        dbg->paused = true;
                        dbg->break_hit = true;
                        dbg->break_hit_vma = cur_pc;
                        break;
                    }
                } else if (dbg->active) {
                    dbg->break_hit = false;
                }
                st = api->ivory_cpu_step(cpu);
                done++;
                if (mem->watch_hit) {
                    if (dbg->active) {
                        dbg->paused = true;
                        board->console.cpu_paused = true;
                    }
                    break;
                }
                if (st != IVORY_OK && st != IVORY_TRAP_TAKEN) {
                    break;
                }
            }
            if (st == IVORY_TRAP_TAKEN) {
                st = IVORY_OK;
            }
            run_status = st;
        } else {
            run_status = api->ivory_cpu_run(cpu, slice, rt->break_vma, rt->has_break);
        }

        if (rt->ckpts && !cpu->halted) {
            (void)ivory_ckpt_maybe_auto(rt->ckpts, cpu, mem, board, api);
        }

        if (dbg->realtime_clock && !cpu->halted && !dbg->paused) {
            debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
        }
        if (!cpu->halted && !dbg->paused && mem->io_sram) {
            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
            api->merlin_refresh_irq_cache(board);
        }
        if (dbg->video_rec.active) {
            video_rec_maybe_capture(&dbg->video_rec, &board->console, mem, cpu->microsecond_clock);
        }

        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = dbg->paused;

        if ((int)run_status < 0 || run_status == IVORY_HALTED || cpu->halted) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            if (!dbg->active && !rt->sdl_opened) {
                break;
            }
            continue;
        }
        if (rt->has_break && (uint32_t)cpu->pc.q.pointer == rt->break_vma) {
            break;
        }

        uint32_t cur_fp = (uint32_t)cpu->fp.q.pointer;
        uint32_t cur_lp = (uint32_t)cpu->lp.q.pointer;
        uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
        uint32_t pc_delta = (cur_pc >= prev_pc) ? (cur_pc - prev_pc) : (prev_pc - cur_pc);
        bool cpu_in_tight_loop = (cur_fp == prev_fp) && (cur_lp == prev_lp) && (pc_delta <= 64U);

        /* Hardware-only idle yield check (strictly CPU locality + IRQs/I/O counters, zero RAM peeking) */
        bool slice_idle =
            dbg->realtime_clock &&
            dbg->idle_yield_enabled &&
            !need_step &&
            !cpu->halted &&
            !dbg->paused &&
            (cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) &&
            board->run_light_seen_active &&
            cpu_in_tight_loop &&
            (board->irq_active_cached == 0U) &&
            (board->mmio_activity_count == prev_mmio) &&
            (board->scsi.activity_count == prev_scsi) &&
            (board->eth.tx_packets == prev_tx) &&
            (board->eth.rx_packets == prev_rx) &&
            ((board->console.serial_rx_count[0] + board->console.serial_tx_count[0]) == prev_ser) &&
            (board->vram_write_count == prev_vram_wr) &&
            !host_input_has_pending(rt) &&
            (atomic_load(&rt->ctl_waiters) == 0);

        if (slice_idle) {
            idle_streak++;
            if (idle_streak >= 3U || (idle_cooldown > 0U && idle_streak >= 2U)) {
                uint64_t wait_us = api->merlin_us_until_next_timer_irq(board);
                if (wait_us > MAIN_IDLE_YIELD_MAX_US) {
                    wait_us = MAIN_IDLE_YIELD_MAX_US;
                }
                if (wait_us >= MAIN_IDLE_YIELD_MIN_US) {
                    uint64_t t0_ns = emu_mono_ns();
                    (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, wait_us);
                    uint64_t t1_ns = emu_mono_ns();
                    uint64_t slept_us = (t1_ns > t0_ns) ? ((t1_ns - t0_ns) / UINT64_C(1000)) : 0U;
                    dbg->idle_yield_count++;
                    dbg->idle_yield_us += slept_us;
                    api = rt->core_loader->api;
                    if (api && dbg->realtime_clock && !cpu->halted && !dbg->paused) {
                        debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
                    }
                }
                idle_cooldown = 6U;
            }
        } else {
            idle_streak = 0U;
            if (!cpu_in_tight_loop ||
                (board->mmio_activity_count != prev_mmio) ||
                (board->scsi.activity_count != prev_scsi) ||
                (board->eth.tx_packets != prev_tx) ||
                (board->eth.rx_packets != prev_rx) ||
                ((board->console.serial_rx_count[0] + board->console.serial_tx_count[0]) != prev_ser) ||
                (board->vram_write_count != prev_vram_wr) ||
                host_input_has_pending(rt) ||
                !dbg->idle_yield_enabled ||
                !board->run_light_seen_active) {
                idle_cooldown = 0U;
            } else if (idle_cooldown > 0U) {
                idle_cooldown--;
            }
        }
    }

    if (halt_announced) {
        run_status = halt_status;
    }
    rt->run_status = run_status;
    emu_mutex_unlock(&rt->state_mu);

    atomic_store(&rt->emu_done, true);
    return NULL;
}

static bool main_drain_panel_flags(EmuRuntime *rt, Xl1200Console *con) {
    bool drained = false;
    if (con->nmi_requested) {
        con->nmi_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_NMI };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->reset_requested) {
        con->reset_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_RESET };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->pause_toggle_requested) {
        con->pause_toggle_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_PAUSE_TOGGLE };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->quit_requested) {
        HostInputEvent ev = { .kind = HOST_IN_QUIT };
        host_input_push(rt, &ev);
        rt_signal_stop(rt);
        drained = true;
    }
    return drained;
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
    if (cfg.list_keymaps) {
        print_keymaps_list();
        return 0;
    }

    if (!cfg.rom_path && !cfg.kernel_path && !cfg.load_snap_path) {
        fprintf(stderr, "error: specify at least --rom, --kernel, or --load\n");
        print_usage(argv[0]);
        return 1;
    }

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)emu_aligned_alloc(4096U, sizeof(*cpu));
    if (!board || !mem || !cpu) {
        fprintf(stderr, "error: out of memory allocating page-aligned emulator state\n");
        emu_aligned_free(cpu);
        emu_aligned_free(mem);
        emu_aligned_free(board);
        return 1;
    }

    int exit_code = 0;
    bool core_ready = false;
    bool mem_ready = false;
    bool ckpts_ready = false;
    bool sdl_opened = false;
    bool cpu_mlocked = false;
    bool mem_mlocked = false;
    bool board_mlocked = false;
    EthSlirpBackend *eth_slirp = NULL;
    EthTapBackend *eth_tap = NULL;

    IvoryCoreLoader core_loader;
    memset(&core_loader, 0, sizeof(core_loader));
    IvoryCheckpointStore ckpts;
    memset(&ckpts, 0, sizeof(ckpts));
    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.core = &core_loader;
    dbg.ckpts = &ckpts;
    dbg.mouse_capture_mode = cfg.mouse_capture_mode;
    dbg.overscan_trim = cfg.overscan_trim;
    dbg.idle_yield_enabled = cfg.idle_yield;

    if (cfg.mlock_state) {
        bool ok_cpu = emu_mlock(cpu, sizeof(*cpu));
        if (ok_cpu) {
            cpu_mlocked = true;
        }
        bool ok_mem = emu_mlock(mem, sizeof(*mem));
        if (ok_mem) {
            mem_mlocked = true;
        }
        bool ok_board = emu_mlock(board, sizeof(*board));
        if (ok_board) {
            board_mlocked = true;
        }
        if (ok_cpu && ok_mem && ok_board) {
            dbg.state_mlocked = true;
        } else {
            fprintf(stderr, "warning: --mlock-state failed; continuing unlocked\n");
            if (board_mlocked) { (void)emu_munlock(board, sizeof(*board)); board_mlocked = false; }
            if (mem_mlocked) { (void)emu_munlock(mem, sizeof(*mem)); mem_mlocked = false; }
            if (cpu_mlocked) { (void)emu_munlock(cpu, sizeof(*cpu)); cpu_mlocked = false; }
            dbg.state_mlocked = false;
        }
    }

    char core_err[256];
    memset(core_err, 0, sizeof(core_err));
    {
        IvoryStatus st = ivory_core_loader_open(&core_loader, cfg.core_so_path,
                                                core_err, sizeof(core_err));
        if (st != IVORY_OK || !core_loader.api) {
            fprintf(stderr, "error: failed to load %s: %s\n",
                    IVORY_CORE_FILENAME,
                    core_err[0] != '\0' ? core_err : debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        core_ready = true;
    }
    const IvoryCoreApi *api = core_loader.api;

    MainInputCtx input_ctx;
    input_ctx.core = &core_loader;
    input_ctx.ckpts = &ckpts;
    input_ctx.cpu = cpu;
    input_ctx.board = board;
    input_ctx.rt = NULL;

    /* Ignore SIGPIPE on POSIX; install clean stop handlers for IPC teardown */
#if defined(_WIN32)
    (void)SetConsoleCtrlHandler(handle_win_ctrl, TRUE);
    (void)signal(SIGINT, handle_stop_signal);
    (void)signal(SIGTERM, handle_stop_signal);
#else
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
#endif

    api->merlin_init(board, cfg.headless);
    main_apply_overscan_config(&board->console, cfg.overscan_trim);
    sdl_console_set_keymap(&board->console, (uint32_t)cfg.keymap_id);
    board->console.input_sink.ctx = &input_ctx;
    board->console.input_sink.on_key = main_input_on_key;
    board->console.input_sink.on_mouse = main_input_on_mouse;
    if (cfg.no_status_bar) {
        board->console.status_bar_enabled = false;
    }

    if (cfg.has_eth_mac) {
        api->merlin_set_mac(board, cfg.eth_mac);
    }
    if (cfg.eth_tap_ifname) {
        char tap_err[256];
        memset(tap_err, 0, sizeof(tap_err));
        eth_tap = eth_tap_linux_open_tap(cfg.eth_tap_ifname, tap_err, sizeof(tap_err));
        if (!eth_tap) {
            fprintf(stderr, "error: failed to open Ethernet TAP '%s' (%s)\n",
                    cfg.eth_tap_ifname, tap_err[0] != '\0' ? tap_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(eth_tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(eth_tap));
    } else if (cfg.eth_veth_ifname) {
        char tap_err[256];
        memset(tap_err, 0, sizeof(tap_err));
        eth_tap = eth_tap_linux_open_packet(cfg.eth_veth_ifname, tap_err, sizeof(tap_err));
        if (!eth_tap) {
            fprintf(stderr, "error: failed to open Ethernet AF_PACKET '%s' (%s)\n",
                    cfg.eth_veth_ifname, tap_err[0] != '\0' ? tap_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(eth_tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(eth_tap));
    } else if (cfg.eth_user) {
        EthSlirpConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.net_cidr = cfg.eth_net_cidr;
        scfg.hostfwds = cfg.eth_hostfwds;
        scfg.num_hostfwds = cfg.num_eth_hostfwds;

        char slirp_err[256];
        memset(slirp_err, 0, sizeof(slirp_err));
        eth_slirp = eth_slirp_create(&scfg, slirp_err, sizeof(slirp_err));
        if (!eth_slirp) {
            fprintf(stderr, "error: failed to initialize --eth-user (%s)\n",
                    slirp_err[0] != '\0' ? slirp_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
        EthHostCallbacks cb;
        eth_slirp_fill_callbacks(eth_slirp, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_slirp_summary(eth_slirp));
    }

    if (cfg.disk_path) {
        IvoryStatus st = api->scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_path, true);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_rw_path) {
        IvoryStatus st = api->scsi_wd33c93_attach_disk(&board->scsi, 0U, cfg.disk_rw_path, false);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach RW SCSI disk '%s' (status %d: %s)\n",
                    cfg.disk_rw_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    } else if (cfg.disk_overlay_path) {
        IvoryStatus st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, 0U,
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
        IvoryStatus st = api->scsi_wd33c93_attach_cdrom(&board->scsi, DEFAULT_CDROM_SCSI_ID,
                                                        cfg.cdrom_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI CD-ROM '%s' (status %d: %s)\n",
                    cfg.cdrom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_console_set_media_label(&board->console, DEFAULT_CDROM_SCSI_ID, cfg.cdrom_path);
    }

    for (size_t i = 0U; i < cfg.num_scsi_devs; i++) {
        const CliScsiSpec *sp = &cfg.scsi_devs[i];
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (sp->kind == SCSI_DEV_DISK) {
            if (sp->mode == CLI_SCSI_OVERLAY) {
                const char *ovl = (sp->overlay_path[0] != '\0') ? sp->overlay_path : NULL;
                st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, sp->target_id, sp->path, ovl);
            } else {
                st = api->scsi_wd33c93_attach_disk(&board->scsi, sp->target_id, sp->path,
                                                   sp->mode == CLI_SCSI_RO);
            }
        } else if (sp->kind == SCSI_DEV_CDROM) {
            st = api->scsi_wd33c93_attach_cdrom(&board->scsi, sp->target_id, sp->path);
        } else if (sp->kind == SCSI_DEV_TAPE) {
            st = api->scsi_wd33c93_attach_tape(&board->scsi, sp->target_id, sp->path,
                                               sp->mode == CLI_SCSI_RO);
        }
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI target %u '%s' (status %d: %s)\n",
                    (unsigned)sp->target_id, sp->path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        if (sp->kind == SCSI_DEV_CDROM || sp->kind == SCSI_DEV_TAPE) {
            sdl_console_set_media_label(&board->console, sp->target_id, sp->path);
        }
    }

    {
        IvoryStatus st = api->ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_mem_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        mem_ready = true;
    }

    {
        IvoryStatus st = ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_ckpt_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        ivory_ckpt_configure(&ckpts, cfg.ckpt_max, cfg.ckpt_ttl, cfg.ckpt_interval);
        ckpts_ready = true;
    }

    api->ivory_boot_comm_init_xl1200(mem);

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

    dbg.boot_rom_path = cfg.rom_path;
    dbg.boot_kernel_path = cfg.kernel_path;
    dbg.boot_entry_vma = have_entry ? entry_vma : 0U;

    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, entry_vma);
    cpu->trace_enabled = cfg.trace;

    if (cfg.load_snap_path) {
        IvoryStatus st = ivory_snap_load_file(cfg.load_snap_path, cpu, mem, board, &ckpts, api);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load snapshot '%s' (status %d: %s)\n",
                    cfg.load_snap_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        board->console.input_sink.ctx = &input_ctx;
        board->console.input_sink.on_key = main_input_on_key;
        board->console.input_sink.on_mouse = main_input_on_mouse;
        main_apply_overscan_config(&board->console, cfg.overscan_trim);
        if (cfg.trace) {
            cpu->trace_enabled = true;
        }
        printf("Snapshot: %s (instr=%" PRIu64 " pc=%s:0x%08X)\n",
               cfg.load_snap_path, cpu->instr_count,
               pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }

    if (!cfg.headless) {
        IvoryStatus st = sdl_console_open(&board->console, "Symbolics XL1200 — Ivory Rev 4");
        if (st != IVORY_OK) {
            fprintf(stderr, "error: sdl_console_open failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;
        sdl_console_set_keymap(&board->console, (uint32_t)cfg.keymap_id);
    }

    IvoryStatus run_status = IVORY_OK;
    bool puppet_active = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) || cfg.puppet_stdio;
    bool use_realtime = (cfg.clock_mode == CLOCK_MODE_REALTIME) ||
                        (cfg.clock_mode == CLOCK_MODE_AUTO && !puppet_active && !cfg.has_steps);

    /* Open live local IPC (AF_UNIX / Win32 Named Pipe) and optional dual-stack TCP */
    if (cfg.debug_sock_path) {
        IvoryStatus st = debug_ctl_open(&dbg, cfg.debug_sock_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open debug IPC '%s' (status %d: %s)\n",
                    cfg.debug_sock_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  debug_sock   = %s\n", dbg.sock_path);
        fflush(stdout);
    } else if (!cfg.headless && !cfg.no_debug_sock && !puppet_active) {
        char auto_sock[DEBUG_CTL_PATH_CAP];
        emu_ipc_default_local_path(emu_pid(), auto_sock, sizeof(auto_sock));
        IvoryStatus st = debug_ctl_open(&dbg, auto_sock);
        if (st == IVORY_OK) {
            printf("  debug_sock   = %s\n", dbg.sock_path);
            fflush(stdout);
        } else {
            fprintf(stderr, "warning: failed to open auto debug IPC '%s' (status %d: %s)\n",
                    auto_sock, (int)st, debug_ctl_status_name(st));
        }
    }

    if (cfg.debug_tcp_spec) {
        char tcp_err[256];
        memset(tcp_err, 0, sizeof(tcp_err));
        IvoryStatus st = debug_ctl_open_tcp(&dbg, cfg.debug_tcp_spec, tcp_err, sizeof(tcp_err));
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open --debug-tcp '%s' (%s)\n",
                    cfg.debug_tcp_spec, tcp_err[0] != '\0' ? tcp_err : debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  debug_tcp    = %s (port=%u)\n",
               dbg.tcp_listen_spec, (unsigned)debug_ctl_tcp_port(&dbg));
        fflush(stdout);
    }

    /* Configure timer pacing mode (also overrides loaded legacy .snap external_clock) */
    debug_ctl_set_realtime_clock(&dbg, cpu, use_realtime);

    if (cfg.record_y4m_path) {
        IvoryStatus st = video_rec_start(&dbg.video_rec, cfg.record_y4m_path, cfg.record_fps,
                                         &board->console, mem, cpu->microsecond_clock);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to start Y4M recording '%s' (status %d: %s)\n",
                    cfg.record_y4m_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  record_y4m   = %s (%u fps, %ux%u)\n",
               dbg.video_rec.path, dbg.video_rec.fps,
               dbg.video_rec.width, dbg.video_rec.height);
        fflush(stdout);
    }

    if (puppet_active) {
        bool had_error = false;
        bool ok = true;
        if (cfg.puppet_inline) {
            ok = puppet_run_buffer(&dbg, cpu, board, mem, sdl_opened, cfg.puppet_inline, &had_error);
        } else if (cfg.puppet_file) {
            ok = puppet_run_file(&dbg, cpu, board, mem, sdl_opened, cfg.puppet_file, &had_error);
        } else {
            ok = puppet_run_stdio(&dbg, cpu, board, mem, sdl_opened, &had_error);
        }
        run_status = ((int)cpu->last_status < 0) ? cpu->last_status : IVORY_OK;
        if (!ok || had_error || (int)run_status < 0) {
            exit_code = 1;
        }
    } else {
        if (cfg.has_steps) {
            run_status = debug_ctl_run_budget(cpu, board, mem, &dbg,
                                              cfg.max_steps, cfg.break_vma, cfg.has_break,
                                              sdl_opened, NULL);
        } else {
            /* Strict 2-thread continuous execution: Main Thread = SDL/UI/IPC, emu_thread = CPU */
            EmuRuntime rt;
            memset(&rt, 0, sizeof(rt));
            rt.cfg = &cfg;
            rt.cpu = cpu;
            rt.mem = mem;
            rt.board = board;
            rt.dbg = &dbg;
            rt.core_loader = &core_loader;
            rt.ckpts = &ckpts;
            rt.break_vma = cfg.break_vma;
            rt.has_break = cfg.has_break;
            rt.sdl_opened = sdl_opened;
            rt.run_status = IVORY_OK;
            atomic_init(&rt.ctl_waiters, 0);
            atomic_init(&rt.stop_requested, false);
            atomic_init(&rt.emu_done, false);

            emu_mutex_init(&rt.state_mu);
            emu_mutex_init(&rt.input_mu);
            emu_cond_init(&rt.wake_cv);

#if defined(_WIN32)
            g_win_ctrl_wake_cv = &rt.wake_cv;
#endif
            input_ctx.rt = &rt;
            if (sdl_opened) {
                Xl1200UiCallbacks ui_cb;
                memset(&ui_cb, 0, sizeof(ui_cb));
                ui_cb.ctx = &input_ctx;
                ui_cb.on_media_request = main_ui_on_media_request;
                ui_cb.on_keymap_changed = main_ui_on_keymap_changed;
                ui_cb.on_power_reset = main_ui_on_power_reset;
                sdl_console_set_ui_callbacks(&board->console, &ui_cb);
            }

            EmuThread emu_tid;
            memset(&emu_tid, 0, sizeof(emu_tid));
            bool emu_started = emu_thread_create(&emu_tid, emu_thread_main, &rt);
            if (!emu_started) {
                fprintf(stderr, "error: failed to spawn emu_thread\n");
                exit_code = 1;
            }

            if (emu_started && exit_code == 0) {
                while (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                       !atomic_load(&rt.emu_done)) {
                    if (sdl_opened || dbg.active) {
                        rt_lock_state(&rt);
                        if (sdl_opened) {
                            sdl_console_poll_events(&board->console);
                        }
                        bool dbg_handled = false;
                        if (dbg.active) {
                            dbg_handled = debug_ctl_poll(&dbg, cpu, board, mem, sdl_opened);
                            if (dbg.quit_requested || board->console.quit_requested) {
                                rt_signal_stop(&rt);
                            }
                        }
                        bool had_input = main_drain_panel_flags(&rt, &board->console) ||
                                         host_input_has_pending(&rt);
                        bool tex_dirty = sdl_opened ? sdl_console_prepare_frame(&board->console, mem)
                                                    : false;
                        rt_unlock_state(&rt, had_input || dbg_handled);

                        if (sdl_opened) {
                            sdl_console_flush_present(&board->console, tex_dirty);
                        }
                    }

                    if (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                        !atomic_load(&rt.emu_done)) {
                        emu_sleep_us(sdl_opened ? 8000U : 5000U);
                    }
                }
            }

            rt_signal_stop(&rt);
            rt_lock_state(&rt);
            rt_unlock_state(&rt, true);

            if (emu_started) {
                emu_thread_join(&emu_tid);
            }

#if defined(_WIN32)
            g_win_ctrl_wake_cv = NULL;
#endif
            if (sdl_opened) {
                sdl_console_set_ui_callbacks(&board->console, NULL);
            }
            input_ctx.rt = NULL;
            emu_cond_destroy(&rt.wake_cv);
            emu_mutex_destroy(&rt.input_mu);
            emu_mutex_destroy(&rt.state_mu);

            run_status = rt.run_status;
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
        board->console.cpu_paused = !cpu->halted ? dbg.paused : false;
        IvoryStatus st = debug_ctl_dump_panel_ppm(cfg.dump_panel_ppm_path, &board->console,
                                                  mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump panel PPM '%s' (status %d: %s)\n",
                    cfg.dump_panel_ppm_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
        }
    }

cleanup:
    if (dbg.video_rec.active) {
        video_rec_stop(&dbg.video_rec, &board->console, mem);
    }
    debug_ctl_close(&dbg);
    if (sdl_opened) {
        sdl_console_close(&board->console);
    }
    if (ckpts_ready) {
        ivory_ckpt_destroy(&ckpts);
    }
    if (core_ready && core_loader.api) {
        core_loader.api->eth_82586_close(&board->eth);
        core_loader.api->scsi_wd33c93_detach_all(&board->scsi);
        if (mem_ready) {
            core_loader.api->ivory_mem_destroy(mem);
        }
    }
    if (eth_slirp) {
        eth_slirp_destroy(eth_slirp);
        eth_slirp = NULL;
    }
    if (eth_tap) {
        eth_tap_linux_close(eth_tap);
        eth_tap = NULL;
    }
    if (core_ready) {
        ivory_core_loader_close(&core_loader);
    }
    if (board_mlocked) {
        (void)emu_munlock(board, sizeof(*board));
    }
    if (mem_mlocked) {
        (void)emu_munlock(mem, sizeof(*mem));
    }
    if (cpu_mlocked) {
        (void)emu_munlock(cpu, sizeof(*cpu));
    }
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    return exit_code;
}
