/*
 * SPDX-License-Identifier: MIT
 *
 * main.c — Symbolics XL1200 Hardware Emulator CLI, Strict 2-Thread Runtime & Puppet
 */

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_audio.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_emu.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_pv_host.h"
#include "ivory_script.h"
#include "ivory_video_in.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_ui.h"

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
#define MAX_CLI_SCRIPTS      16U
#define MAX_CLI_EVALS        16U

typedef struct EmuCliConfig {
    const char      *config_path;
    const char      *script_paths[MAX_CLI_SCRIPTS];
    size_t           num_scripts;
    const char      *eval_exprs[MAX_CLI_EVALS];
    size_t           num_evals;
    const char      *nvram_path;
    bool             has_ram_mw;
    uint32_t         ram_mw;
    const char      *rom_path;
    const char      *rom_hi_path;
    const char      *kernel_path;
    const char      *disk_path;
    const char      *disk_rw_path;
    const char      *disk_overlay_path;
    const char      *overlay_file_path;
    const char      *cdrom_path;
    const char      *eth_tap_ifname;
    const char      *eth_veth_ifname;
    const char      *eth_pcap_ifname;
    const char      *eth_chaos_addr;
    bool             eth_list_ifs;
    const char      *serial_a;
    const char      *serial_b;
    const char      *serial_console;
    bool             has_io_boards;
    uint32_t         io_boards;
    bool             eth_user;
    const char      *eth_net_cidr;
    EthSlirpHostFwd  eth_hostfwds[MAX_CLI_ETH_HOSTFWDS];
    size_t           num_eth_hostfwds;
    bool             has_eth_mac;
    uint8_t          eth_mac[6];
    CliScsiSpec scsi_devs[MAX_CLI_SCSI_DEVS];
    size_t      num_scsi_devs;
    CliScsiSpec esdi_devs[MAX_CLI_SCSI_DEVS];
    size_t      num_esdi_devs;
    CliScsiSpec io1_scsi_devs[MAX_CLI_SCSI_DEVS];
    size_t      num_io1_scsi_devs;
    CliScsiSpec io1_esdi_devs[MAX_CLI_SCSI_DEVS];
    size_t      num_io1_esdi_devs;
    const char *dump_pbm_path;
    const char *dump_panel_ppm_path;
    const char *debug_sock_path;
    const char *debug_tcp_spec;
    const char *core_so_path;
    const char *load_snap_path;
    bool        has_ckpt_interval;
    uint64_t    ckpt_interval;
    bool        has_ckpt_max;
    uint32_t    ckpt_max;
    bool        has_ckpt_ttl;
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
    bool          has_mouse_capture;
    bool          mouse_capture_mode;
    bool          has_overscan_trim;
    bool          overscan_trim;
    bool          has_idle_yield;
    bool          idle_yield;
    bool          mlock_state;
    bool          has_keymap;
    IvoryKeymapId keymap_id;
    bool          list_keymaps;
    const char   *record_y4m_path;
    uint32_t      record_fps;
    bool          autostart;
    bool          rtc_y2k_shift;
    bool          vme_univision;
    bool          has_color;
    bool          has_color_none;
    bool          vme_framethrower;
    bool          has_framethrower_boards;
    uint8_t       framethrower_boards;
    bool          has_framethrower_mode;
    int           framethrower_mode;
    bool          has_framethrower_strict;
    bool          framethrower_strict;
    bool          has_framethrower_fpu;
    bool          framethrower_fpu;
    bool          has_framethrower_avp;
    uint8_t       framethrower_avp_mask;
    bool          has_framethrower_video_in;
    char          framethrower_video_in[512];
    bool          has_framethrower_video_out;
    char          framethrower_video_out[512];
    uint32_t      color_base_addr;
    uint32_t      univision_base_addr;
    uint32_t      framethrower_base_addr;
    bool          has_color_primary;
    bool          color_primary;
    bool          has_color_headless;
    bool          color_headless;
    bool          has_univision_size;
    uint32_t      univision_width;
    uint32_t      univision_height;
    bool          vme_ivpv;
    bool          vme_ivfb;
    bool          has_ivfb_heads;
    uint32_t      ivfb_heads;
    const char   *pv_host_dir;
    const char   *pv_rpc_socket;
    bool          has_audio;
    bool          audio_enabled;
    bool          has_audio_volume;
    uint32_t      audio_volume;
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
            "  --config <path.scm>     Load s7 Scheme machine configuration (.scm)\n"
            "  --script <path.scm>     Evaluate s7 Scheme automation script after init (repeatable)\n"
            "  --eval <expr>           Evaluate s7 Scheme expression after init (repeatable)\n"
            "  --nvram <path>          Persistent MK48T02 NVRAM file (loaded at boot, saved on exit)\n"
            "  --rtc-y2k-shift         Shift MK48T02 RTC by -28 years (-883612800 s) for unpatched Genera 8.3\n"
            "  --ram-mw <N>            Total RAM size in MegaWords, 1..%u (default: 8; >8 MW uses Mem0..2)\n"
            "  --rom <path>            Boot PROM: combined IFEP image, or the 115988 low-chip dump\n"
            "                          (its 115989 sibling is paired automatically)\n"
            "  --rom-hi <path>         Boot PROM high-chip dump (115989), used with --rom <115988>\n"
            "  --autostart             GUI: power on immediately (default: start powered off)\n"
            "  --kernel <path>         Load IFEP Kernel image\n"
            "  --disk <path>           Attach SCSI disk image read-only (target ID 0)\n"
            "  --disk-rw <path>        Attach SCSI disk image read-write (target ID 0)\n"
            "  --disk-overlay <path>   Attach SCSI disk image with non-destructive write overlay (target ID 0)\n"
            "  --overlay-file <path>   Optional persistent sparse delta file paired with --disk-overlay\n"
            "  --cdrom <path>          Attach SCSI CD-ROM ISO/CUE/BIN image (target ID %u)\n"
            "  --scsi-disk <id>:<path>[:ro|:rw|:overlay[=<ovl>]]\n"
            "                          Attach SCSI disk on target ID 0..6 (repeatable; default :ro)\n"
            "  --scsi-cdrom <id>:<path> Attach SCSI CD-ROM on target ID 0..6 (repeatable)\n"
            "  --scsi-tape <id>:<path>[:ro|:rw]\n"
            "                          Attach SIMH .tap SCSI tape on target ID 0..6 (repeatable; default :rw)\n"
            "  --esdi-disk <id>:<path>[:ro|:rw|:overlay[=<ovl>]]\n"
            "                          Attach DP8466 ESDI disk on IO0 drive ID 1..7 (repeatable; default :ro)\n"
            "  --io-boards <1|2|3>     Number of Merlin I/O boards (1=IO0, 2=IO0+IO1, 3=IO0+IO1+IO2; default 1)\n"
            "  --io1-scsi-disk <id>:<path>[:ro|:rw|:overlay[=<ovl>]]\n"
            "                          Attach SCSI disk on IO1 target ID 0..6 (auto-enables IO1)\n"
            "  --io1-esdi-disk <id>:<path>[:ro|:rw|:overlay[=<ovl>]]\n"
            "                          Attach ESDI disk on IO1 drive ID 1..7 (auto-enables IO1)\n"
            "  --eth-tap <ifname>      Attach Intel 82586 Ethernet to Linux TAP or Windows TAP-Windows6\n"
            "  --eth-veth <ifname>     Attach Intel 82586 Ethernet via AF_PACKET raw socket\n"
            "  --eth-pcap <ifname>     Attach Intel 82586 Ethernet via dynamically-loaded libpcap/Npcap\n"
            "  --eth-user              Attach unprivileged user-mode TCP/IP NAT via libslirp\n"
            "  --eth-chaos <host:port> Attach Chaosnet-over-UDP (CHUDP, default port 42042);\n"
            "                          combine with --eth-user to run IPv4 NAT + Chaosnet together\n"
            "  --eth-list-ifs          List available PCAP and Windows TAP interfaces and exit\n"
            "  --eth-net <cidr>        Virtual subnet for --eth-user (default: 10.0.2.0/24)\n"
            "  --eth-hostfwd <spec>    Forward host port for --eth-user (repeatable;\n"
            "                          tcp|udp:[hostaddr]:<hport>-[guestaddr]:<gport>)\n"
            "  --eth-mac <xx:xx:xx:xx:xx:xx> (alias: --mac)\n"
            "                          Set 48-bit MAC in NVRAM, I/O ID ROM, and Intel 82586\n"
            "                          (FEP expects Symbolics OUI 08:00:05:xx:xx:xx; default 08:00:05:00:00:01)\n"
            "  --serial-a <spec>       Attach Serial Ch.A (none|script|tcp-listen:<a:p>|tcp:<a:p>|pipe:<n>|file:<p>)\n"
            "  --serial-b <spec>       Attach Serial Ch.B (none|script|tcp-listen:<a:p>|tcp:<a:p>|pipe:<n>|file:<p>)\n"
            "  --serial-console <spec> Attach Console SLB Serial Ch.2 (same specs as --serial-b)\n"
            "  --color <none|univision[:<hex>]|framethrower[:<hex>][:1b|:4b]>\n"
            "                          Attach VMEbus color board (optional hex A32 base / FT board count)\n"
            "  --framethrower-boards <auto|1|4>\n"
            "                          FrameThrower Photon board count (auto: 4B secondary, 1B CCU primary)\n"
            "  --framethrower-mode <auto|lle|hle>\n"
            "                          FrameThrower ASQ execution mode (default: auto -> LLE; hle = legacy)\n"
            "  --framethrower-strict   Enable FrameThrower hardware-transferability hazard auditing\n"
            "  --framethrower-fpu      Enable optional Phase 2 TI TMS34082 FPU on FrameThrower (default: off)\n"
            "  --framethrower-avp <m>  Attach FrameThrower AVP board(s): none|ntsc|601|universal|all (or comma list)\n"
            "  --framethrower-video-in <src>  AVP video input: bars|gradient|camera[:<idx>]|tcp-listen:<[addr:]port>|<file.ppm>|<file.y4m>\n"
            "  --framethrower-video-out <dst> DVC video output sink: tcp-connect:<[addr:]port>|<file.y4m>\n"
            "  --color-primary         FrameThrower CCU primary console (base 0, B&W hidden by default)\n"
            "  --color-headless        Attach color board without opening SDL3 color window automatically\n"
            "  --vme-univision         Attach Univision UDC-3400 VME color board at 0x90000000\n"
            "  --univision-size <WxH>  Univision raster size (e.g. 1280x1024 or 1152x880; default 1280x1024)\n"
            "  --vme-ivpv              Attach IVPV paravirtual VME card at 0xFE000000 (idle/mouse/RPC/clip/time)\n"
            "  --vme-ivfb[:1..4]       Attach optional decoupled IVFB multi-head linear color card (0xF8000000)\n"
            "  --ivfb-heads <1..4>     Number of IVFB heads (default: 1)\n"
            "  --pv-host-dir <dir>     Sandboxed host root directory for IVPV HOST: filesystem (enables IVPV)\n"
            "  --pv-rpc-socket <spec>  External IVPV RPC sidecar proxy socket (unix/pipe/tcp:host:port)\n"
            "  --dump-pbm <path>       Dump 1152x880 monochrome VRAM to P4 PBM on exit\n"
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
            "  --no-audio              Disable SDL3 console beeper audio playback\n"
            "  --audio-volume <0..100> Initial console beeper volume (default: 60)\n"
            "  --trace                 Enable instruction execution trace\n"
            "  --steps <count>         Stop after <count> instructions\n"
            "  --break <hex_vma>       Break at VMA (hex, e.g. 0xF8007162)\n"
            "  --clock <realtime|deterministic>\n"
            "                          Timer pacing mode (default: realtime for continuous runs,\n"
            "                          deterministic for --steps / --puppet)\n"
            "  --overscan <trim|full>  Display/capture viewport (default: trim 1024x846; full 1152x880)\n"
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
            prog, (unsigned)IVORY_MERLIN_MAX_TOTAL_RAM_MW, (unsigned)DEFAULT_CDROM_SCSI_ID);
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

static bool parse_size_wxh(const char *s, uint32_t *out_w, uint32_t *out_h) {
    if (!s || !out_w || !out_h) {
        return false;
    }
    const char *sep = strchr(s, 'x');
    if (!sep) {
        sep = strchr(s, 'X');
    }
    if (!sep || sep == s || sep[1] == '\0') {
        return false;
    }
    char wbuf[16];
    size_t wlen = (size_t)(sep - s);
    if (wlen >= sizeof(wbuf)) {
        return false;
    }
    memcpy(wbuf, s, wlen);
    wbuf[wlen] = '\0';
    uint64_t w = 0U;
    uint64_t h = 0U;
    if (!parse_u64(wbuf, 10, &w) || !parse_u64(sep + 1, 10, &h)) {
        return false;
    }
    if (w < 64U || w > (uint64_t)UNIVISION_FB_STRIDE_PIXELS ||
        h < 64U || h > (uint64_t)UNIVISION_FB_MAX_HEIGHT) {
        return false;
    }
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    return true;
}

static bool ascii_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool parse_ft_boards_arg(const char *s, uint8_t *out_boards) {
    if (!s || !out_boards) {
        return false;
    }
    if (ascii_ieq(s, "auto") || strcmp(s, "0") == 0) {
        *out_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
        return true;
    }
    if (strcmp(s, "1") == 0 || ascii_ieq(s, "1b")) {
        *out_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_1;
        return true;
    }
    if (strcmp(s, "4") == 0 || ascii_ieq(s, "4b")) {
        *out_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_4;
        return true;
    }
    return false;
}

static bool parse_ft_mode_arg(const char *s, int *out_mode) {
    if (!s || !out_mode) {
        return false;
    }
    if (ascii_ieq(s, "auto")) {
        *out_mode = (int)FT_MODE_AUTO;
        return true;
    }
    if (ascii_ieq(s, "hle")) {
        *out_mode = (int)FT_MODE_HLE;
        return true;
    }
    if (ascii_ieq(s, "lle")) {
        *out_mode = (int)FT_MODE_LLE;
        return true;
    }
    return false;
}

static bool parse_color_cli_spec(const char *s, bool *out_uni, bool *out_ft,
                                 uint32_t *out_base,
                                 bool *out_has_ft_boards, uint8_t *out_ft_boards) {
    if (!s || s[0] == '\0') {
        return false;
    }
    const char *colon = strchr(s, ':');
    size_t klen = colon ? (size_t)(colon - s) : strlen(s);
    if (klen == 0U || klen >= 32U) {
        return false;
    }
    char kind[32];
    for (size_t i = 0U; i < klen; i++) {
        kind[i] = (char)tolower((unsigned char)s[i]);
    }
    kind[klen] = '\0';
    if (strcmp(kind, "none") == 0 || strcmp(kind, "off") == 0) {
        if (colon) {
            return false;
        }
        *out_uni = false;
        *out_ft = false;
        *out_base = UINT32_C(0xFFFFFFFF);
        if (out_has_ft_boards) {
            *out_has_ft_boards = false;
        }
        if (out_ft_boards) {
            *out_ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
        }
        return true;
    }
    bool uni = false, ft = false;
    if (strcmp(kind, "univision") == 0 || strcmp(kind, "udc3400") == 0 || strcmp(kind, "udc-3400") == 0) {
        uni = true;
    } else if (strcmp(kind, "framethrower") == 0 || strcmp(kind, "ft") == 0 || strcmp(kind, "photon") == 0) {
        ft = true;
    } else {
        return false;
    }
    uint32_t base = UINT32_C(0xFFFFFFFF);
    bool has_ft_boards = false;
    uint8_t ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
    if (colon) {
        if (uni) {
            uint64_t val = 0U;
            if (!parse_u64(colon + 1, 16, &val) || val > UINT32_MAX) {
                return false;
            }
            base = (uint32_t)val;
        } else {
            bool seen_base = false;
            const char *p = colon + 1;
            int ntok = 0;
            while (true) {
                if (*p == '\0' || ntok >= 2) {
                    return false;
                }
                const char *next = strchr(p, ':');
                size_t tlen = next ? (size_t)(next - p) : strlen(p);
                if (tlen == 0U || tlen >= 32U) {
                    return false;
                }
                char tok[32];
                memcpy(tok, p, tlen);
                tok[tlen] = '\0';
                if (ascii_ieq(tok, "1b")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_1;
                } else if (ascii_ieq(tok, "4b")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_4;
                } else if (ascii_ieq(tok, "auto")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
                } else {
                    uint64_t val = 0U;
                    if (seen_base || !parse_u64(tok, 16, &val) || val > UINT32_MAX) {
                        return false;
                    }
                    seen_base = true;
                    base = (uint32_t)val;
                }
                ntok++;
                if (!next) {
                    break;
                }
                p = next + 1;
            }
        }
    }
    *out_uni = uni;
    *out_ft = ft;
    *out_base = base;
    if (out_has_ft_boards) {
        *out_has_ft_boards = has_ft_boards;
    }
    if (out_ft_boards) {
        *out_ft_boards = ft_boards;
    }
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

static bool parse_esdi_spec(const char *arg, CliScsiSpec *out) {
    if (!arg || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->kind = SCSI_DEV_DISK;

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

    uint64_t did = 0U;
    if (!parse_u64(id_buf, 10, &did) || did < 1U || did > EMU_MACHINE_MAX_ESDI) {
        return false;
    }
    out->target_id = (uint8_t)did;

    const char *rest = first_colon + 1;
    const char *path_end = rest + strlen(rest);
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
    cfg->audio_enabled = true;
    cfg->audio_volume = XL1200_AUDIO_DEFAULT_VOLUME;
    cfg->color_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->univision_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->framethrower_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->ivfb_heads = 1U;
    *show_help = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            *show_help = true;
            return true;
        } else if (strcmp(arg, "--list-keymaps") == 0) {
            cfg->list_keymaps = true;
            return true;
        } else if (strcmp(arg, "--config") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --config requires a .scm file path\n");
                return false;
            }
            cfg->config_path = argv[++i];
        } else if (strcmp(arg, "--script") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --script requires a .scm file path\n");
                return false;
            }
            if (cfg->num_scripts >= MAX_CLI_SCRIPTS) {
                fprintf(stderr, "error: too many --script options (max %u)\n", MAX_CLI_SCRIPTS);
                return false;
            }
            cfg->script_paths[cfg->num_scripts++] = argv[++i];
        } else if (strcmp(arg, "--eval") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eval requires a Scheme expression\n");
                return false;
            }
            if (cfg->num_evals >= MAX_CLI_EVALS) {
                fprintf(stderr, "error: too many --eval options (max %u)\n", MAX_CLI_EVALS);
                return false;
            }
            cfg->eval_exprs[cfg->num_evals++] = argv[++i];
        } else if (strcmp(arg, "--nvram") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --nvram requires a file path\n");
                return false;
            }
            cfg->nvram_path = argv[++i];
        } else if (strcmp(arg, "--rtc-y2k-shift") == 0) {
            cfg->rtc_y2k_shift = true;
        } else if (strcmp(arg, "--ram-mw") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --ram-mw requires an integer (1..%u)\n",
                        (unsigned)IVORY_MERLIN_MAX_TOTAL_RAM_MW);
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 0, &val) || val == 0U ||
                val > (uint64_t)IVORY_MERLIN_MAX_TOTAL_RAM_MW) {
                fprintf(stderr, "error: invalid --ram-mw value '%s' (expected 1..%u)\n",
                        argv[i], (unsigned)IVORY_MERLIN_MAX_TOTAL_RAM_MW);
                return false;
            }
            cfg->has_ram_mw = true;
            cfg->ram_mw = (uint32_t)val;
        } else if (strcmp(arg, "--rom") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --rom requires a path\n");
                return false;
            }
            cfg->rom_path = argv[++i];
        } else if (strcmp(arg, "--rom-hi") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --rom-hi requires a path\n");
                return false;
            }
            cfg->rom_hi_path = argv[++i];
        } else if (strcmp(arg, "--autostart") == 0) {
            cfg->autostart = true;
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
        } else if (strcmp(arg, "--esdi-disk") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --esdi-disk requires <1..7>:<path>[:ro|:rw|:overlay[=<ovl>]]\n");
                return false;
            }
            if (cfg->num_esdi_devs >= MAX_CLI_SCSI_DEVS) {
                fprintf(stderr, "error: too many --esdi-disk options (max %u)\n", MAX_CLI_SCSI_DEVS);
                return false;
            }
            const char *spec = argv[++i];
            if (!parse_esdi_spec(spec, &cfg->esdi_devs[cfg->num_esdi_devs])) {
                fprintf(stderr, "error: invalid --esdi-disk spec '%s' (expected <1..7>:<path>)\n", spec);
                return false;
            }
            cfg->num_esdi_devs++;
        } else if (strcmp(arg, "--io-boards") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --io-boards requires 1, 2, or 3\n");
                return false;
            }
            uint64_t nb = 0U;
            if (!parse_u64(argv[++i], 10, &nb) || nb < 1U || nb > EMU_MACHINE_MAX_IO_BOARDS) {
                fprintf(stderr, "error: invalid --io-boards '%s' (expected 1..3)\n", argv[i]);
                return false;
            }
            cfg->has_io_boards = true;
            cfg->io_boards = (uint32_t)nb;
        } else if (strcmp(arg, "--io1-scsi-disk") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --io1-scsi-disk requires <0..6>:<path>[:ro|:rw|:overlay[=<ovl>]]\n");
                return false;
            }
            if (cfg->num_io1_scsi_devs >= MAX_CLI_SCSI_DEVS) {
                fprintf(stderr, "error: too many --io1-scsi-disk options (max %u)\n", MAX_CLI_SCSI_DEVS);
                return false;
            }
            const char *spec = argv[++i];
            if (!parse_scsi_spec(spec, SCSI_DEV_DISK, &cfg->io1_scsi_devs[cfg->num_io1_scsi_devs])) {
                fprintf(stderr, "error: invalid --io1-scsi-disk spec '%s' (expected <0..6>:<path>)\n", spec);
                return false;
            }
            cfg->num_io1_scsi_devs++;
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
        } else if (strcmp(arg, "--io1-esdi-disk") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --io1-esdi-disk requires <1..7>:<path>[:ro|:rw|:overlay[=<ovl>]]\n");
                return false;
            }
            if (cfg->num_io1_esdi_devs >= MAX_CLI_SCSI_DEVS) {
                fprintf(stderr, "error: too many --io1-esdi-disk options (max %u)\n", MAX_CLI_SCSI_DEVS);
                return false;
            }
            const char *spec = argv[++i];
            if (!parse_esdi_spec(spec, &cfg->io1_esdi_devs[cfg->num_io1_esdi_devs])) {
                fprintf(stderr, "error: invalid --io1-esdi-disk spec '%s' (expected <1..7>:<path>)\n", spec);
                return false;
            }
            cfg->num_io1_esdi_devs++;
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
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
        } else if (strcmp(arg, "--eth-pcap") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-pcap requires an interface name\n");
                return false;
            }
            cfg->eth_pcap_ifname = argv[++i];
        } else if (strcmp(arg, "--eth-chaos") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth-chaos requires <host:port> (e.g. 127.0.0.1:42042)\n");
                return false;
            }
            cfg->eth_chaos_addr = argv[++i];
        } else if (strcmp(arg, "--eth-list-ifs") == 0) {
            cfg->eth_list_ifs = true;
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
        } else if (strcmp(arg, "--eth-mac") == 0 || strcmp(arg, "--mac") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires xx:xx:xx:xx:xx:xx\n", arg);
                return false;
            }
            const char *ms = argv[++i];
            if (!parse_eth_mac(ms, cfg->eth_mac)) {
                fprintf(stderr, "error: invalid %s '%s' (expected xx:xx:xx:xx:xx:xx)\n", arg, ms);
                return false;
            }
            cfg->has_eth_mac = true;
        } else if (strcmp(arg, "--serial-a") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-a requires a backend spec\n");
                return false;
            }
            cfg->serial_a = argv[++i];
        } else if (strcmp(arg, "--serial-b") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-b requires a backend spec\n");
                return false;
            }
            cfg->serial_b = argv[++i];
        } else if (strcmp(arg, "--serial-console") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-console requires a backend spec\n");
                return false;
            }
            cfg->serial_console = argv[++i];
        } else if (strcmp(arg, "--color") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --color requires none|univision[:<hex>]|framethrower[:<hex>][:1b|:4b]\n");
                return false;
            }
            const char *cs = argv[++i];
            bool parsed_uni = false;
            bool parsed_ft = false;
            uint32_t parsed_base = UINT32_C(0xFFFFFFFF);
            bool parsed_has_ft_boards = false;
            uint8_t parsed_ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
            if (!parse_color_cli_spec(cs, &parsed_uni, &parsed_ft,
                                      &parsed_base,
                                      &parsed_has_ft_boards, &parsed_ft_boards)) {
                fprintf(stderr, "error: invalid --color spec '%s' (expected none|univision[:hex]|framethrower[:hex][:1b|:4b])\n",
                        cs);
                return false;
            }
            cfg->has_color = true;
            if (!parsed_uni && !parsed_ft) {
                cfg->has_color_none = true;
                cfg->vme_univision = false;
                cfg->vme_framethrower = false;
                cfg->color_base_addr = UINT32_C(0xFFFFFFFF);
                cfg->univision_base_addr = UINT32_C(0xFFFFFFFF);
                cfg->framethrower_base_addr = UINT32_C(0xFFFFFFFF);
            } else {
                cfg->has_color_none = false;
                if (parsed_uni) {
                    cfg->vme_univision = true;
                    cfg->univision_base_addr = parsed_base;
                }
                if (parsed_ft) {
                    cfg->vme_framethrower = true;
                    cfg->framethrower_base_addr = parsed_base;
                }
                cfg->color_base_addr = parsed_base;
            }
            if (parsed_has_ft_boards) {
                cfg->has_framethrower_boards = true;
                cfg->framethrower_boards = parsed_ft_boards;
            }
        } else if (strcmp(arg, "--framethrower-boards") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --framethrower-boards requires auto|1|4\n");
                return false;
            }
            const char *bs = argv[++i];
            if (!parse_ft_boards_arg(bs, &cfg->framethrower_boards)) {
                fprintf(stderr, "error: invalid --framethrower-boards '%s' (expected auto|1|4)\n", bs);
                return false;
            }
            cfg->has_framethrower_boards = true;
        } else if (strcmp(arg, "--framethrower-mode") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --framethrower-mode requires auto|hle|lle\n");
                return false;
            }
            const char *ms = argv[++i];
            if (!parse_ft_mode_arg(ms, &cfg->framethrower_mode)) {
                fprintf(stderr, "error: invalid --framethrower-mode '%s' (expected auto|hle|lle)\n", ms);
                return false;
            }
            cfg->has_framethrower_mode = true;
        } else if (strcmp(arg, "--framethrower-strict") == 0) {
            cfg->has_framethrower_strict = true;
            cfg->framethrower_strict = true;
        } else if (strcmp(arg, "--no-framethrower-strict") == 0) {
            cfg->has_framethrower_strict = true;
            cfg->framethrower_strict = false;
        } else if (strcmp(arg, "--framethrower-fpu") == 0) {
            cfg->has_framethrower_fpu = true;
            cfg->framethrower_fpu = true;
        } else if (strcmp(arg, "--no-framethrower-fpu") == 0) {
            cfg->has_framethrower_fpu = true;
            cfg->framethrower_fpu = false;
        } else if (strcmp(arg, "--framethrower-avp") == 0 && i + 1 < argc) {
            uint8_t avp_m = 0U;
            if (!ft_parse_avp_mask(argv[++i], &avp_m)) {
                fprintf(stderr, "error: invalid --framethrower-avp '%s' (expected none|ntsc|601|universal|all)\n",
                        argv[i]);
                return false;
            }
            cfg->has_framethrower_avp = true;
            cfg->framethrower_avp_mask = avp_m;
        } else if (strcmp(arg, "--framethrower-video-in") == 0 && i + 1 < argc) {
            cfg->has_framethrower_video_in = true;
            snprintf(cfg->framethrower_video_in, sizeof(cfg->framethrower_video_in),
                     "%s", argv[++i]);
        } else if (strcmp(arg, "--framethrower-video-out") == 0 && i + 1 < argc) {
            cfg->has_framethrower_video_out = true;
            snprintf(cfg->framethrower_video_out, sizeof(cfg->framethrower_video_out),
                     "%s", argv[++i]);
        } else if (strcmp(arg, "--color-primary") == 0) {
            cfg->has_color_primary = true;
            cfg->color_primary = true;
        } else if (strcmp(arg, "--color-headless") == 0) {
            cfg->has_color_headless = true;
            cfg->color_headless = true;
        } else if (strcmp(arg, "--vme-univision") == 0) {
            cfg->has_color = true;
            cfg->has_color_none = false;
            cfg->vme_univision = true;
            cfg->univision_base_addr = UINT32_C(0xFFFFFFFF);
        } else if (strcmp(arg, "--univision-size") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --univision-size requires <WxH> (e.g. 1280x1024)\n");
                return false;
            }
            const char *sz = argv[++i];
            if (!parse_size_wxh(sz, &cfg->univision_width, &cfg->univision_height)) {
                fprintf(stderr,
                        "error: invalid --univision-size '%s' (expected WxH, W=64..%u H=64..%u)\n",
                        sz, (unsigned)UNIVISION_FB_STRIDE_PIXELS, (unsigned)UNIVISION_FB_MAX_HEIGHT);
                return false;
            }
            cfg->has_univision_size = true;
        } else if (strcmp(arg, "--vme-ivpv") == 0) {
            cfg->vme_ivpv = true;
        } else if (strcmp(arg, "--vme-ivfb") == 0) {
            cfg->vme_ivfb = true;
        } else if (strncmp(arg, "--vme-ivfb:", 11U) == 0) {
            uint64_t nh = 0U;
            if (!parse_u64(arg + 11, 10, &nh) || nh < 1U || nh > 4U) {
                fprintf(stderr, "error: invalid '%s' (expected --vme-ivfb:1..4)\n", arg);
                return false;
            }
            cfg->vme_ivfb = true;
            cfg->has_ivfb_heads = true;
            cfg->ivfb_heads = (uint32_t)nh;
        } else if (strcmp(arg, "--ivfb-heads") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --ivfb-heads requires an integer 1..4\n");
                return false;
            }
            uint64_t nh = 0U;
            if (!parse_u64(argv[++i], 10, &nh) || nh < 1U || nh > 4U) {
                fprintf(stderr, "error: invalid --ivfb-heads '%s' (expected 1..4)\n", argv[i]);
                return false;
            }
            cfg->vme_ivfb = true;
            cfg->has_ivfb_heads = true;
            cfg->ivfb_heads = (uint32_t)nh;
        } else if (strcmp(arg, "--pv-host-dir") == 0 || strcmp(arg, "--host-fs-root") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires a directory path\n", arg);
                return false;
            }
            cfg->pv_host_dir = argv[++i];
            cfg->vme_ivpv = true;
        } else if (strcmp(arg, "--pv-rpc-socket") == 0 || strcmp(arg, "--pv-rpc-listen") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: %s requires an IPC socket/pipe/tcp spec\n", arg);
                return false;
            }
            cfg->pv_rpc_socket = argv[++i];
            cfg->vme_ivpv = true;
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
            cfg->has_ckpt_interval = true;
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
            cfg->has_ckpt_max = true;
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
            cfg->has_ckpt_ttl = true;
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
        } else if (strcmp(arg, "--no-audio") == 0) {
            cfg->has_audio = true;
            cfg->audio_enabled = false;
        } else if (strcmp(arg, "--audio-volume") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --audio-volume requires an integer 0..100\n");
                return false;
            }
            uint64_t val = 0U;
            if (!parse_u64(argv[++i], 10, &val) || val > 100U) {
                fprintf(stderr, "error: invalid --audio-volume value '%s' (expected 0..100)\n",
                        argv[i]);
                return false;
            }
            cfg->has_audio_volume = true;
            cfg->audio_volume = (uint32_t)val;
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
                cfg->has_overscan_trim = true;
                cfg->overscan_trim = true;
            } else if (strcmp(mode, "full") == 0) {
                cfg->has_overscan_trim = true;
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
                cfg->has_mouse_capture = true;
                cfg->mouse_capture_mode = true;
            } else if (strcmp(mode, "relative") == 0) {
                cfg->has_mouse_capture = true;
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
            cfg->has_keymap = true;
        } else if (strcmp(arg, "--idle-yield") == 0) {
            cfg->has_idle_yield = true;
            cfg->idle_yield = true;
        } else if (strcmp(arg, "--no-idle-yield") == 0) {
            cfg->has_idle_yield = true;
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
    int eth_l2_modes = (cfg->eth_tap_ifname ? 1 : 0) +
                       (cfg->eth_veth_ifname ? 1 : 0) +
                       (cfg->eth_pcap_ifname ? 1 : 0);
    int eth_modes = eth_l2_modes + (cfg->eth_user ? 1 : 0);
    if (eth_modes > 1) {
        fprintf(stderr, "error: --eth-tap, --eth-veth, --eth-pcap, and --eth-user are mutually exclusive\n");
        return false;
    }
    if (cfg->eth_chaos_addr && eth_l2_modes > 0) {
        fprintf(stderr, "error: --eth-chaos cannot be combined with --eth-tap, --eth-veth, or --eth-pcap\n");
        return false;
    }
    if ((cfg->eth_net_cidr != NULL || cfg->num_eth_hostfwds > 0U) &&
        !cfg->eth_user && cfg->config_path == NULL) {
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
    if (img->prom_version != 0U) {
        printf("  magic=%s prom_version=%u sections=%zu total_words=%zu entry=0x%08X checksum=%s\n",
               img->magic, (unsigned)img->prom_version, img->num_sections, img->total_words,
               img->entry_vma, img->checksums_verified ? "OK" : "UNVERIFIED");
    } else {
        printf("  magic=%s sections=%zu total_words=%zu entry=0x%08X checksum=%s\n",
               img->magic, img->num_sections, img->total_words, img->entry_vma,
               img->checksums_verified ? "OK" : "UNVERIFIED");
    }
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
    HOST_IN_POWER_RESET  = 10,
    HOST_IN_PV_MOUSE_ABS = 11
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
    uint8_t       pv_screen_id;
    uint16_t      pv_x;
    uint16_t      pv_y;
    bool          pv_in_window;
    int8_t        pv_wheel;
    char          media_path[512];
} HostInputEvent;

typedef struct MainEthBackends {
    EthSlirpBackend *slirp;
    EthTapBackend   *tap;
    EthTapWin       *tap_win;
    EthChaosUdp     *chaos;
    EthMux          *mux;
    EthPcap         *pcap;
} MainEthBackends;

static void main_eth_close_all(MainEthBackends *eb) {
    if (!eb) {
        return;
    }
    if (eb->mux) {
        eth_mux_destroy(eb->mux);
        eb->mux = NULL;
    }
    if (eb->slirp) {
        eth_slirp_destroy(eb->slirp);
        eb->slirp = NULL;
    }
    if (eb->chaos) {
        eth_chaos_udp_close(eb->chaos);
        eb->chaos = NULL;
    }
    if (eb->tap) {
        eth_tap_linux_close(eb->tap);
        eb->tap = NULL;
    }
    if (eb->tap_win) {
        eth_tap_win_close(eb->tap_win);
        eb->tap_win = NULL;
    }
    if (eb->pcap) {
        eth_pcap_close(eb->pcap);
        eb->pcap = NULL;
    }
}

static bool main_eth_has_rx(const MainEthBackends *eb) {
    if (!eb) {
        return false;
    }
    if (eb->mux && eth_mux_has_rx(eb->mux)) {
        return true;
    }
    if (eb->chaos && eth_chaos_udp_has_rx(eb->chaos)) {
        return true;
    }
    if (eb->pcap && eth_pcap_has_rx(eb->pcap)) {
        return true;
    }
    if (eb->tap && eth_tap_linux_has_rx(eb->tap)) {
        return true;
    }
    if (eb->tap_win && eth_tap_win_has_rx(eb->tap_win)) {
        return true;
    }
    return false;
}

static bool main_eth_chaos_has_rx_cb(void *ctx) {
    return eth_chaos_udp_has_rx((EthChaosUdp *)ctx);
}

static const uint8_t *main_eth_guest_mac(const Eth82586 *eth) {
    if (!eth) {
        return NULL;
    }
    for (size_t i = 0U; i < 6U; i++) {
        if (eth->ia_addr[i] != 0U) {
            return eth->ia_addr;
        }
    }
    return eth->mac_addr;
}

static bool main_eth_open_from_cfg(const IvoryCoreApi *api,
                                   MerlinBoard *board,
                                   const EmuMachineConfig *mcfg,
                                   const EthSlirpHostFwd *cli_fwds,
                                   size_t num_cli_fwds,
                                   MainEthBackends *eb,
                                   char *err_buf,
                                   size_t err_cap) {
    if (!api || !board || !mcfg || !eb) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "network runtime unavailable");
        }
        return false;
    }

    api->eth_82586_close(&board->eth);
    main_eth_close_all(eb);

    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }

    const uint8_t *guest_mac = main_eth_guest_mac(&board->eth);

    if (mcfg->net_mode == ETH_BACKEND_TAP && mcfg->net_ifname[0] != '\0') {
#ifdef _WIN32
        EthTapWin *tw = eth_tap_win_open(mcfg->net_ifname, err_buf, err_cap);
        if (!tw) {
            return false;
        }
        eb->tap_win = tw;
        EthHostCallbacks cb;
        eth_tap_win_callbacks(tw, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_win_summary(tw));
#else
        EthTapBackend *tap = eth_tap_linux_open_tap(mcfg->net_ifname, err_buf, err_cap);
        if (!tap) {
            return false;
        }
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(tap));
#endif
    } else if (mcfg->net_mode == ETH_BACKEND_PACKET && mcfg->net_ifname[0] != '\0') {
        EthTapBackend *tap = eth_tap_linux_open_packet(mcfg->net_ifname, err_buf, err_cap);
        if (!tap) {
            return false;
        }
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(tap));
    } else if (mcfg->net_mode == ETH_BACKEND_PCAP && mcfg->net_ifname[0] != '\0') {
        EthPcap *pc = eth_pcap_open(mcfg->net_ifname, guest_mac, err_buf, err_cap);
        if (!pc) {
            return false;
        }
        eb->pcap = pc;
        EthHostCallbacks cb;
        eth_pcap_callbacks(pc, &cb);
        char label[64];
        snprintf(label, sizeof(label), "pcap:%.54s", mcfg->net_ifname);
        api->eth_82586_set_callbacks(&board->eth, &cb, label);
    } else if (mcfg->net_mode == ETH_BACKEND_CHAOS) {
        const char *addr = (mcfg->net_chaos_addr[0] != '\0') ? mcfg->net_chaos_addr : "127.0.0.1:42042";
        EthChaosUdp *ch = eth_chaos_udp_open(addr, guest_mac, err_buf, err_cap);
        if (!ch) {
            return false;
        }
        eb->chaos = ch;
        EthHostCallbacks cb;
        eth_chaos_udp_callbacks(ch, &cb);
        char label[64];
        snprintf(label, sizeof(label), "chaos:%.54s", addr);
        api->eth_82586_set_callbacks(&board->eth, &cb, label);
    } else if (mcfg->net_mode == ETH_BACKEND_USER) {
        EthSlirpHostFwd merged_fwds[EMU_MACHINE_MAX_HOSTFWDS + MAX_CLI_ETH_HOSTFWDS];
        size_t num_merged_fwds = 0U;
        for (size_t i = 0U; i < mcfg->num_hostfwds && i < EMU_MACHINE_MAX_HOSTFWDS; i++) {
            if (!eth_slirp_parse_hostfwd(mcfg->hostfwds[i], &merged_fwds[num_merged_fwds])) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "invalid hostfwd '%.96s'", mcfg->hostfwds[i]);
                }
                return false;
            }
            num_merged_fwds++;
        }
        for (size_t i = 0U; i < num_cli_fwds && i < MAX_CLI_ETH_HOSTFWDS; i++) {
            merged_fwds[num_merged_fwds++] = cli_fwds[i];
        }

        EthSlirpConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.net_cidr = (mcfg->net_cidr[0] != '\0') ? mcfg->net_cidr : NULL;
        scfg.hostfwds = (num_merged_fwds > 0U) ? merged_fwds : NULL;
        scfg.num_hostfwds = num_merged_fwds;

        EthSlirpBackend *sl = eth_slirp_create(&scfg, err_buf, err_cap);
        if (!sl) {
            return false;
        }
        eb->slirp = sl;

        if (mcfg->net_chaos_addr[0] != '\0') {
            EthChaosUdp *ch = eth_chaos_udp_open(mcfg->net_chaos_addr, guest_mac, err_buf, err_cap);
            if (!ch) {
                main_eth_close_all(eb);
                return false;
            }
            eb->chaos = ch;

            EthHostCallbacks slirp_cb;
            EthHostCallbacks chaos_cb;
            eth_slirp_fill_callbacks(sl, &slirp_cb);
            eth_chaos_udp_callbacks(ch, &chaos_cb);

            EthMux *mux = eth_mux_create(&slirp_cb, NULL, &chaos_cb, main_eth_chaos_has_rx_cb);
            if (!mux) {
                main_eth_close_all(eb);
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "failed to allocate Ethernet multiplexer");
                }
                return false;
            }
            eb->mux = mux;

            EthHostCallbacks mux_cb;
            eth_mux_callbacks(mux, &mux_cb);
            char label[64];
            snprintf(label, sizeof(label), "user+chaos:%.48s", mcfg->net_chaos_addr);
            api->eth_82586_set_callbacks(&board->eth, &mux_cb, label);
        } else {
            EthHostCallbacks cb;
            eth_slirp_fill_callbacks(sl, &cb);
            api->eth_82586_set_callbacks(&board->eth, &cb, eth_slirp_summary(sl));
        }
    }

    return true;
}

static void print_eth_ifs_list(void) {
    EthIfInfo ifs[64];
    char err[256];

    memset(err, 0, sizeof(err));
    size_t n_pcap = eth_pcap_list_interfaces(ifs, 64U, err, sizeof(err));
    printf("PCAP interfaces (%zu):\n", n_pcap);
    if (n_pcap == 0U && err[0] != '\0') {
        printf("  (unavailable: %s)\n", err);
    }
    for (size_t i = 0U; i < n_pcap; i++) {
        printf("  %-24s %s%s\n",
               ifs[i].name,
               ifs[i].description[0] ? ifs[i].description : "",
               ifs[i].is_loopback ? " [loopback]" : "");
    }

#ifdef _WIN32
    memset(err, 0, sizeof(err));
    size_t n_tap = eth_tap_win_list_adapters(ifs, 64U, err, sizeof(err));
    printf("Windows TAP-Windows6 adapters (%zu):\n", n_tap);
    if (n_tap == 0U && err[0] != '\0') {
        printf("  (unavailable: %s)\n", err);
    }
    for (size_t i = 0U; i < n_tap; i++) {
        printf("  %-24s %s\n",
               ifs[i].name,
               ifs[i].description[0] ? ifs[i].description : "");
    }
#endif
}

typedef struct EmuRuntime {
    EmuCliConfig         *cfg;
    EmuMachineConfig     *mcfg;
    EmuScriptCtx         *script_ctx;
    Xl1200SerialHost     *serial_host;
    MainEthBackends      *eth_backends;
    IvoryCpu             *cpu;
    IvoryMem             *mem;
    MerlinBoard          *board;
    DebugCtlServer       *dbg;
    IvoryCoreLoader      *core_loader;
    IvoryCheckpointStore *ckpts;
    uint32_t              break_vma;
    bool                  has_break;
    bool                  sdl_opened;
    bool                  unconfigured;
    IvoryStatus           run_status;

    uint64_t              script_step_ceiling;
    uint32_t              pending_hooks;

    EmuMutex              state_mu;
    EmuCond               wake_cv;
    EmuMutex              input_mu;
    HostInputEvent        input_q[HOST_INPUT_Q_CAP];
    uint32_t              input_head;
    uint32_t              input_tail;

    atomic_int            ctl_waiters;
    atomic_bool           stop_requested;
    atomic_bool           emu_done;

    /* Main-Thread owned FrameThrower AVP video-in/out streams */
    FtVideoInput         *ft_vin;
    FtVideoOut           *ft_vout;
    uint64_t              ft_vin_last_us;
    uint32_t              ft_grad_seq;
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
        if (ivory_host_cpu_in_fep_shell(api, cpu)) {
            printf("\n[PANEL] NMI ignored: CPU is already in FEP mode (pc=%s:0x%08X)\n",
                   pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer);
            fflush(stdout);
        } else {
            if (dbg && dbg->ckpts) {
                ivory_ckpt_record_nmi(dbg->ckpts, cpu->instr_count);
            }
            IvoryStatus nst = ivory_host_assert_nmi(api, cpu, board, false);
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
    }

    if (do_reset) {
        if (dbg && dbg->ckpts) {
            ivory_ckpt_record_reset(dbg->ckpts, cpu->instr_count);
        }
        api->merlin_warm_reset(board);
        if (dbg && dbg->pv_rpc_host != NULL) {
            pv_rpc_host_reset((PvRpcHost *)dbg->pv_rpc_host);
            if (api->vme_ivpv_set_callbacks != NULL) {
                IvpvHostCallbacks pvcb;
                pv_rpc_host_fill_ivpv_callbacks((PvRpcHost *)dbg->pv_rpc_host, &pvcb);
                api->vme_ivpv_set_callbacks(board, &pvcb);
            }
        }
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
        if (dbg && dbg->audio_host) {
            Xl1200Audio *audio = (Xl1200Audio *)dbg->audio_host;
            sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
            Xl1200AudioCallback acb;
            sdl_audio_fill_callback(audio, &acb);
            merlin_set_audio_callback(board, &acb);
            sdl_audio_set_silenced(audio, false);
        }
        printf("\n[PANEL] VMEbus RESET asserted (SYSRESET* / INIT -> 0x%08X)\n",
               (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }
}

static bool file_exists_readable(const char *path) {
    if (!path || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

static void print_ram_bank_split(const IvoryMem *mem, const MerlinBoard *board) {
    if (!mem) {
        return;
    }
    static const char *const k_names[IVORY_MERLIN_NUM_MEM_BANKS] = {
        "Main", "Mem0", "Mem1", "Mem2"
    };
    uint64_t total_words = ivory_mem_total_words(mem);
    if ((total_words % UINT64_C(1048576)) == 0U) {
        printf("RAM: %" PRIu64 " MW (", total_words / UINT64_C(1048576));
    } else {
        printf("RAM: %.2f MW (", (double)total_words / 1048576.0);
    }
    bool first = true;
    for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
        uint32_t base_pma = 0U;
        uint32_t words = 0U;
        if (!ivory_mem_bank_info(mem, bi, &base_pma, &words)) {
            continue;
        }
        if (!first) {
            printf(" + ");
        }
        first = false;
        if ((words % UINT32_C(1048576)) == 0U) {
            printf("%s %u MW", k_names[bi], (unsigned)(words / UINT32_C(1048576)));
        } else {
            printf("%s %.2f MW", k_names[bi], (double)words / 1048576.0);
        }
    }
    if (board) {
        printf(") [ECO 0x%08X]\n", board->vme_timeout);
    } else {
        printf(")\n");
    }
}

typedef struct MainVmeHeadDesc {
    uint32_t       slot;
    uint32_t       sub_head;
    VmeDisplayInfo info;
} MainVmeHeadDesc;

static uint32_t main_enum_vme_displays(const IvoryCoreApi *api, const VmeBus *vme,
                                       MainVmeHeadDesc out[SDL_CONSOLE_MAX_COLOR_HEADS]) {
    if (!api || !vme || !api->vme_bus_get_display_info) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t s = 0U; s < VME_MAX_DEVICES && count < SDL_CONSOLE_MAX_COLOR_HEADS; s++) {
        for (uint32_t h = 0U; h < 4U && count < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
            VmeDisplayInfo info;
            memset(&info, 0, sizeof(info));
            if (!api->vme_bus_get_display_info(vme, s, h, &info)) {
                break;
            }
            out[count].slot = s;
            out[count].sub_head = h;
            out[count].info = info;
            count++;
        }
    }
    return count;
}

static uint32_t main_find_vme_head_by_kind(const IvoryCoreApi *api, const VmeBus *vme,
                                           VmeCardKind kind) {
    if (!api || !vme || !api->vme_bus_get_slot_info) {
        return 0U;
    }
    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, vme, heads);
    for (uint32_t i = 0U; i < nheads; i++) {
        VmeSlotInfo sinfo;
        memset(&sinfo, 0, sizeof(sinfo));
        if (api->vme_bus_get_slot_info(vme, heads[i].slot, &sinfo) && sinfo.occupied &&
            sinfo.kind == kind) {
            return i;
        }
    }
    return 0U;
}

typedef struct MainPvHostCtx {
    IvoryCoreLoader *core;
    IvoryCpu        *cpu;
    IvoryMem        *mem;
    MerlinBoard     *board;
    EmuRuntime      *rt;
    bool             sdl_opened;
} MainPvHostCtx;

static bool main_pv_resolve_vma(void *ctx, uint32_t vma, uint32_t *out_pma) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_peek_vma || !p->cpu || !out_pma) {
        return false;
    }
    IvoryWord dummy;
    uint32_t pma = UINT32_C(0xFFFFFFFF);
    if (!p->core->api->ivory_mem_peek_vma(p->cpu, vma, &dummy, &pma)) {
        return false;
    }
    if (pma == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    *out_pma = pma;
    return true;
}

static bool main_pv_raw_read_pma(void *ctx, uint32_t pma, IvoryWord *out) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_raw_read_pma || !p->mem) {
        return false;
    }
    return p->core->api->ivory_mem_raw_read_pma(p->mem, pma, out) == IVORY_OK;
}

static bool main_pv_raw_write_pma(void *ctx, uint32_t pma, IvoryWord val) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_raw_write_pma || !p->mem) {
        return false;
    }
    return p->core->api->ivory_mem_raw_write_pma(p->mem, pma, val) == IVORY_OK;
}

static void main_pv_mark_ram_dirty(void *ctx, uint32_t pma_start, uint32_t word_count) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->ivory_mem_mark_ram_dirty && p->mem) {
        p->core->api->ivory_mem_mark_ram_dirty(p->mem, pma_start, word_count);
    }
}

static void main_pv_raise_irq(void *ctx, uint32_t irq_bits) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_raise_irq && p->board) {
        p->core->api->vme_ivpv_raise_irq(p->board, irq_bits);
    }
}

static void main_pv_set_rpc_status(void *ctx, uint32_t status_bits) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_set_rpc_status && p->board) {
        p->core->api->vme_ivpv_set_rpc_status(p->board, status_bits);
    }
}

static void main_pv_complete_clip_op(void *ctx, uint32_t actual_len, bool ok, bool bump_seq) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_complete_clip_op && p->board) {
        p->core->api->vme_ivpv_complete_clip_op(p->board, actual_len, ok, bump_seq);
    }
}

static void main_pv_wake_emu(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->rt) {
        emu_cond_broadcast(&p->rt->wake_cv);
    }
}

static bool main_pv_get_clipboard(void *ctx, char *buf, size_t cap, size_t *out_len) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->sdl_opened) {
        return false;
    }
    return sdl_console_clipboard_get(buf, cap, out_len);
}

static bool main_pv_set_clipboard(void *ctx, const char *utf8, size_t len) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->sdl_opened) {
        return false;
    }
    return sdl_console_clipboard_set(utf8, len);
}

static bool main_pv_is_abs_mouse_active(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->vme_ivpv_get_ctrl || !p->board) {
        return false;
    }
    uint32_t ctrl = p->core->api->vme_ivpv_get_ctrl(p->board);
    return (ctrl & (PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN)) ==
           (PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN);
}

static void main_pv_on_abs_mouse(void *ctx, uint8_t screen_id,
                                 uint16_t x, uint16_t y, bool in_window,
                                 uint8_t buttons, int8_t wheel_delta) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p) {
        return;
    }
    if (p->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_PV_MOUSE_ABS;
        ev.pv_screen_id = screen_id;
        ev.pv_x = x;
        ev.pv_y = y;
        ev.pv_in_window = in_window;
        ev.buttons = buttons;
        ev.pv_wheel = wheel_delta;
        host_input_push(p->rt, &ev);
        return;
    }
    if (p->core && p->core->api && p->core->api->vme_ivpv_push_mouse_abs && p->board) {
        p->core->api->vme_ivpv_push_mouse_abs(p->board, screen_id, x, y,
                                              in_window, buttons, wheel_delta);
    }
}

static void main_pv_on_clipboard_update(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_notify_clip_changed && p->board) {
        p->core->api->vme_ivpv_notify_clip_changed(p->board);
    }
}

static bool main_sync_pv_rpc_host(const IvoryCoreApi *api, MerlinBoard *board,
                                  IvoryMem *mem, DebugCtlServer *dbg,
                                  const EmuMachineConfig *mcfg,
                                  PvRpcHost **pv_host_ptr,
                                  MainPvHostCtx *pv_ctx,
                                  bool sdl_opened,
                                  char *err_buf, size_t err_cap) {
    if (!pv_host_ptr || !pv_ctx) {
        return true;
    }
    if (*pv_host_ptr != NULL) {
        if (api && api->vme_ivpv_set_callbacks && board) {
            api->vme_ivpv_set_callbacks(board, NULL);
        }
        pv_rpc_host_destroy(*pv_host_ptr);
        *pv_host_ptr = NULL;
        if (dbg) {
            dbg->pv_rpc_host = NULL;
        }
    }

    if (!api || !board || !mcfg || !mcfg->vme_ivpv) {
        return true;
    }
    /* Verify IVPV is actually attached on VMEbus (may be skipped on base-0 FrameThrower CCU overlap) */
    IvpvStatusSnapshot pv_st;
    memset(&pv_st, 0, sizeof(pv_st));
    if (!api->vme_ivpv_get_status || !api->vme_ivpv_get_status(board, &pv_st) || !pv_st.present) {
        return true;
    }

    pv_ctx->sdl_opened = sdl_opened;
    PvRpcHostConfig hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.mem = mem;
    hcfg.host_fs_root = (mcfg->pv_host_dir[0] != '\0') ? mcfg->pv_host_dir : NULL;
    hcfg.sidecar_listen = (mcfg->pv_rpc_socket[0] != '\0') ? mcfg->pv_rpc_socket : NULL;
    hcfg.clipboard_main_thread_only = sdl_opened;
    hcfg.cb.ctx = pv_ctx;
    hcfg.cb.resolve_vma = main_pv_resolve_vma;
    hcfg.cb.raw_read_pma = main_pv_raw_read_pma;
    hcfg.cb.raw_write_pma = main_pv_raw_write_pma;
    hcfg.cb.mark_ram_dirty = main_pv_mark_ram_dirty;
    hcfg.cb.raise_pv_irq = main_pv_raise_irq;
    hcfg.cb.set_rpc_status = main_pv_set_rpc_status;
    hcfg.cb.complete_clip_op = main_pv_complete_clip_op;
    hcfg.cb.wake_emu = main_pv_wake_emu;
    hcfg.cb.get_clipboard = sdl_opened ? main_pv_get_clipboard : NULL;
    hcfg.cb.set_clipboard = sdl_opened ? main_pv_set_clipboard : NULL;

    PvRpcHost *h = pv_rpc_host_create(&hcfg, err_buf, err_cap);
    if (!h) {
        return false;
    }
    *pv_host_ptr = h;
    if (dbg) {
        dbg->pv_rpc_host = h;
    }
    if (api->vme_ivpv_set_callbacks) {
        IvpvHostCallbacks ivpv_cb;
        pv_rpc_host_fill_ivpv_callbacks(h, &ivpv_cb);
        api->vme_ivpv_set_callbacks(board, &ivpv_cb);
    }
    return true;
}

static bool main_sync_vme_cards(const IvoryCoreApi *api, MerlinBoard *board,
                                const EmuMachineConfig *mcfg,
                                char *err_buf, size_t err_cap) {
    if (!api || !board || !mcfg) {
        return true;
    }
    if (board->vme && api->vme_bus_get_slot_info && api->vme_bus_unregister) {
        for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
            VmeSlotInfo info;
            if (api->vme_bus_get_slot_info(board->vme, s, &info) && info.occupied &&
                (info.kind == VME_CARD_UNIVISION || info.kind == VME_CARD_FRAMETHROWER ||
                 info.kind == VME_CARD_IVPV || info.kind == VME_CARD_IVFB)) {
                (void)api->vme_bus_unregister(board->vme, s);
            }
        }
    }
    board->pv_idle_yield_us = 0U;

    if (mcfg->vme_framethrower &&
        (api->vme_framethrower_attach_config || api->vme_framethrower_attach)) {
        uint32_t ft_base = (mcfg->framethrower_base_addr != VME_FRAMETHROWER_BASE_DEFAULT)
                               ? mcfg->framethrower_base_addr
                               : (mcfg->vme_univision ? VME_FRAMETHROWER_BASE_DEFAULT
                                                      : mcfg->color_base_addr);
        if (ft_base != VME_FRAMETHROWER_BASE_DEFAULT &&
            (ft_base & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap,
                         "FrameThrower base 0x%08X must be 512 MiB aligned", ft_base);
            }
            for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                sdl_console_set_color_head_enabled(&board->console, h, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
        FrameThrowerConfig ft_cfg;
        vme_framethrower_config_init(&ft_cfg);
        ft_cfg.boards = (mcfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_1)
                            ? VME_FRAMETHROWER_BOARDS_1
                        : (mcfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_4)
                            ? VME_FRAMETHROWER_BOARDS_4
                            : VME_FRAMETHROWER_BOARDS_AUTO;
        ft_cfg.ccu_primary = mcfg->color_primary;
        ft_cfg.mode = (mcfg->framethrower_mode == (int)FT_MODE_HLE) ? FT_MODE_HLE
                    : (mcfg->framethrower_mode == (int)FT_MODE_LLE) ? FT_MODE_LLE
                                                                    : FT_MODE_AUTO;
        ft_cfg.strict_hazards = mcfg->framethrower_strict;
        ft_cfg.fpu_enabled = mcfg->framethrower_fpu;
        ft_cfg.avp_mask = mcfg->framethrower_avp_mask;
        if (strcmp(mcfg->framethrower_video_in, "gradient") == 0) {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_GRADIENT;
        } else if (mcfg->framethrower_video_in[0] != '\0' &&
                   strcmp(mcfg->framethrower_video_in, "bars") != 0) {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_HOST;
        } else {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_BARS;
        }

        uint32_t slot = 0U;
        IvoryStatus st;
        if (api->vme_framethrower_attach_config) {
            st = api->vme_framethrower_attach_config(board, ft_base, &ft_cfg, &slot);
        } else {
            uint32_t attach_base = ft_base;
            if (ft_base == VME_FRAMETHROWER_BASE_DEFAULT) {
                if (ft_cfg.boards == VME_FRAMETHROWER_BOARDS_1) {
                    attach_base = VME_FRAMETHROWER_BASE_DEFAULT_1B;
                } else if (ft_cfg.boards == VME_FRAMETHROWER_BOARDS_4) {
                    attach_base = VME_FRAMETHROWER_BASE_DEFAULT_4B;
                }
            } else {
                if (ft_cfg.boards == VME_FRAMETHROWER_BOARDS_1) {
                    attach_base = ft_base | VME_FRAMETHROWER_BASE_BOARDS_1;
                } else if (ft_cfg.boards == VME_FRAMETHROWER_BOARDS_4) {
                    attach_base = ft_base | VME_FRAMETHROWER_BASE_BOARDS_4;
                }
            }
            st = api->vme_framethrower_attach(board, attach_base,
                                              0U, 0U,
                                              mcfg->color_primary, &slot);
        }
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "FrameThrower attach failed: %s",
                         debug_ctl_status_name(st));
            }
            for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                sdl_console_set_color_head_enabled(&board->console, h, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
    }
    if (mcfg->vme_univision && api->vme_univision_attach) {
        uint32_t w = (mcfg->univision_width >= 64U &&
                      mcfg->univision_width <= UNIVISION_FB_STRIDE_PIXELS)
                         ? mcfg->univision_width
                         : UNIVISION_DEFAULT_WIDTH;
        uint32_t h = (mcfg->univision_height >= 64U &&
                      mcfg->univision_height <= UNIVISION_FB_MAX_HEIGHT)
                         ? mcfg->univision_height
                         : UNIVISION_DEFAULT_HEIGHT;
        uint32_t uni_base = (mcfg->univision_base_addr != UINT32_C(0xFFFFFFFF))
                                ? mcfg->univision_base_addr
                                : ((!mcfg->vme_framethrower &&
                                    mcfg->color_base_addr != UINT32_C(0xFFFFFFFF))
                                       ? mcfg->color_base_addr
                                       : VME_UNIVISION_DEFAULT_BASE);
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_univision_attach(board, uni_base, w, h, 32U, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "Univision UDC-3400 attach failed: %s",
                         debug_ctl_status_name(st));
            }
            for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                sdl_console_set_color_head_enabled(&board->console, hi, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
    }

    if (mcfg->vme_ivpv && api->vme_ivpv_attach) {
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "IVPV attach failed: %s",
                         debug_ctl_status_name(st));
            }
            return false;
        }
    }

    if (mcfg->vme_ivfb && api->vme_ivfb_attach) {
        uint32_t nh = (mcfg->ivfb_heads >= 1U && mcfg->ivfb_heads <= VME_IVFB_MAX_HEADS)
                          ? mcfg->ivfb_heads
                          : 1U;
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_ivfb_attach(board, VME_IVFB_DEFAULT_BASE, nh, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "IVFB attach failed: %s",
                         debug_ctl_status_name(st));
            }
            return false;
        }
    }

    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, board->vme, heads);
    bool is_primary = mcfg->vme_framethrower && mcfg->color_primary;
    sdl_console_set_color_primary(&board->console, is_primary);
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        bool en = (h < nheads);
        sdl_console_set_color_head_enabled(&board->console, h, en);
        if (en && mcfg->color_headless && !(is_primary && h == 0U)) {
            sdl_console_set_color_head_visible(&board->console, h, false);
        }
    }
    board->console.slb_switchpack = is_primary ? XL1200_SLB_SWITCHPACK_CCU_SONY
                                               : XL1200_SLB_SWITCHPACK_BW;
    if (is_primary) {
        if (!nvram_mk48t02_fep_options_valid(&board->nvram) ||
            board->nvram.ram[5] != MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER ||
            board->nvram.ram[8] == 0U) {
            nvram_mk48t02_set_fep_color_options(&board->nvram,
                                                MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER,
                                                0U, 2U, 1U);
        }
    } else if (nvram_mk48t02_fep_options_valid(&board->nvram) &&
               board->nvram.ram[5] == MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER) {
        nvram_mk48t02_set_fep_color_options(&board->nvram,
                                            MERLIN_NVRAM_FEP_COLOR_NONE,
                                            0U, 0U, 0U);
    }
    return true;
}

static void main_apply_identity_and_nvram(const IvoryCoreApi *api, MerlinBoard *board,
                                          const EmuMachineConfig *mcfg) {
    if (!api || !board || !mcfg) {
        return;
    }
    if (api->merlin_set_identity) {
        api->merlin_set_identity(board, &mcfg->identity);
    } else if (mcfg->has_custom_mac && api->merlin_set_mac) {
        api->merlin_set_mac(board, mcfg->identity.mac_addr);
    }

    if (mcfg->nvram_path[0] != '\0' && file_exists_readable(mcfg->nvram_path) &&
        api->nvram_mk48t02_load_file) {
        IvoryStatus nst = api->nvram_mk48t02_load_file(&board->nvram, mcfg->nvram_path);
        if (nst != IVORY_OK) {
            fprintf(stderr, "warning: failed to load NVRAM '%s' (status %d: %s)\n",
                    mcfg->nvram_path, (int)nst, debug_ctl_status_name(nst));
        } else {
            if (mcfg->has_custom_mac && api->merlin_set_mac) {
                /* Keep NVRAM[0x20..0x25] synchronized with configured MAC */
                api->merlin_set_mac(board, mcfg->identity.mac_addr);
            }
            if (mcfg->identity.update_rtc_offset) {
                board->nvram.time_offset_sec = mcfg->identity.rtc_offset_sec;
            }
        }
    }

    /* Synchronize SLB switchpack & MERLIN-NVRAM-FEP-OPTIONS with FrameThrower CCU mode */
    bool is_primary = mcfg->vme_framethrower && mcfg->color_primary;
    board->console.slb_switchpack = is_primary ? XL1200_SLB_SWITCHPACK_CCU_SONY
                                               : XL1200_SLB_SWITCHPACK_BW;
    if (is_primary) {
        if (!nvram_mk48t02_fep_options_valid(&board->nvram) ||
            board->nvram.ram[5] != MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER ||
            board->nvram.ram[8] == 0U) {
            nvram_mk48t02_set_fep_color_options(&board->nvram,
                                                MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER,
                                                0U, 2U, 1U);
        }
    } else if (nvram_mk48t02_fep_options_valid(&board->nvram) &&
               board->nvram.ram[5] == MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER) {
        nvram_mk48t02_set_fep_color_options(&board->nvram,
                                            MERLIN_NVRAM_FEP_COLOR_NONE,
                                            0U, 0U, 0U);
    }
}

static void perform_cold_power_reset(IvoryCpu *cpu, MerlinBoard *board,
                                     DebugCtlServer *dbg,
                                     const EmuMachineConfig *mcfg,
                                     bool *halt_announced,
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
    if (dbg && dbg->core && dbg->core->api && mcfg) {
        main_apply_identity_and_nvram(dbg->core->api, board, mcfg);
        merlin_sync_eco_from_mem(board, cpu ? cpu->mem : NULL);
        if (cpu && cpu->mem && dbg->core->api->ivory_boot_comm_init_xl1200) {
            dbg->core->api->ivory_boot_comm_init_xl1200(cpu->mem);
        }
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
                rt->pending_hooks |= EMU_HOOK_BOOT;
                break;
            case HOST_IN_POWER_RESET:
                perform_cold_power_reset(cpu, board, dbg, rt->mcfg, &halt_announced, &run_status);
                rt->pending_hooks |= EMU_HOOK_BOOT;
                break;
            case HOST_IN_PAUSE_TOGGLE:
                if (dbg->powered_off) {
                    /* Resume while powered off == press Power On */
                    perform_cold_power_reset(cpu, board, dbg, rt->mcfg, &halt_announced, &run_status);
                    rt->pending_hooks |= EMU_HOOK_BOOT;
                } else if (!cpu->halted) {
                    dbg->paused = !dbg->paused;
                    board->console.cpu_paused = dbg->paused;
                    if (!dbg->paused) {
                        debug_ctl_clock_reset_anchor(dbg);
                    }
                    if (dbg->audio_host) {
                        sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host,
                                               dbg->paused || dbg->powered_off || cpu->halted);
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
            case HOST_IN_PV_MOUSE_ABS:
                if (api->vme_ivpv_push_mouse_abs) {
                    api->vme_ivpv_push_mouse_abs(board, ev.pv_screen_id,
                                                 ev.pv_x, ev.pv_y, ev.pv_in_window,
                                                 ev.buttons, ev.pv_wheel);
                }
                break;
            }
        }

        if (dbg->pv_rpc_host != NULL) {
            (void)pv_rpc_host_poll((PvRpcHost *)dbg->pv_rpc_host);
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
                rt->pending_hooks |= EMU_HOOK_HALT;
            }
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = false;
            if (dbg->audio_host) {
                sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host, true);
            }
            debug_ctl_clock_reset_anchor(dbg);
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        if (dbg->paused || dbg->powered_off) {
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = true;
            if (dbg->audio_host) {
                sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host, true);
            }
            debug_ctl_clock_reset_anchor(dbg);
            idle_streak = 0U;
            idle_cooldown = 0U;
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        /* Cycle-exact s7 cooperative step ceiling: pause execution until Main Thread ticks s7 */
        if (rt->script_step_ceiling != UINT64_MAX &&
            cpu->instr_count >= rt->script_step_ceiling) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 2000U);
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
        if (rt->script_step_ceiling != UINT64_MAX &&
            rt->script_step_ceiling > cpu->instr_count) {
            uint64_t until_ceil = rt->script_step_ceiling - cpu->instr_count;
            if (until_ceil < slice) {
                slice = until_ceil;
            }
        }

        bool need_step = (dbg->num_breakpoints > 0U) ||
                         (mem->num_watchpoints > 0U);
        if (need_step) {
            uint64_t done = 0U;
            IvoryStatus st = IVORY_OK;
            while (done < slice && !cpu->halted) {
                uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
                if (rt->has_break && cur_pc == rt->break_vma) {
                    break;
                }
                if (dbg->num_breakpoints > 0U &&
                    debug_ctl_has_breakpoint(dbg, cur_pc)) {
                    if (!dbg->break_hit || dbg->break_hit_vma != cur_pc) {
                        dbg->paused = true;
                        dbg->break_hit = true;
                        dbg->break_hit_vma = cur_pc;
                        rt->pending_hooks |= EMU_HOOK_BREAK;
                        break;
                    }
                } else {
                    dbg->break_hit = false;
                }
                st = api->ivory_cpu_step(cpu);
                done++;
                if (mem->watch_hit) {
                    dbg->paused = true;
                    board->console.cpu_paused = true;
                    rt->pending_hooks |= EMU_HOOK_WATCH;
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
        if (dbg->audio_host) {
            sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host,
                                   board->console.cpu_paused || dbg->powered_off || cpu->halted);
        }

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

        bool ft_lle_active = (api != NULL && api->vme_framethrower_has_active_lle != NULL) &&
                             api->vme_framethrower_has_active_lle(board);

        /* Explicit IVPV paravirtual idle yield (Wave 1B): sleep up to 10 ms (1 ms if Ethernet attached) */
        if (board->pv_idle_yield_us > 0U) {
            uint32_t req_us = board->pv_idle_yield_us;
            board->pv_idle_yield_us = 0U;
            bool tap_rx_ready = main_eth_has_rx(rt->eth_backends);
            if (dbg->realtime_clock && dbg->idle_yield_enabled &&
                !ft_lle_active &&
                !cpu->halted && !dbg->paused &&
                (board->irq_active_cached == 0U) &&
                !tap_rx_ready &&
                !host_input_has_pending(rt) &&
                (atomic_load(&rt->ctl_waiters) == 0)) {
                uint64_t wait_us = (uint64_t)req_us;
                if (api->merlin_us_until_next_timer_irq) {
                    uint64_t next_irq_us = api->merlin_us_until_next_timer_irq(board);
                    if (next_irq_us < wait_us) {
                        wait_us = next_irq_us;
                    }
                }
                uint64_t max_wait_us = (board->eth.backend != ETH_BACKEND_NONE)
                                           ? UINT64_C(1000)
                                           : UINT64_C(10000);
                if (wait_us > max_wait_us) {
                    wait_us = max_wait_us;
                }
                if (wait_us > 0U) {
                    uint64_t t0_ns = emu_mono_ns();
                    (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, wait_us);
                    uint64_t t1_ns = emu_mono_ns();
                    uint64_t slept_us = (t1_ns > t0_ns)
                                            ? ((t1_ns - t0_ns) / UINT64_C(1000))
                                            : 0U;
                    dbg->idle_yield_count++;
                    dbg->idle_yield_us += slept_us;
                    api = rt->core_loader->api;
                    if (api && dbg->realtime_clock && !cpu->halted && !dbg->paused) {
                        debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
                        if (mem->io_sram) {
                            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
                            api->merlin_refresh_irq_cache(board);
                        }
                    }
                } else {
                    dbg->idle_yield_count++;
                }
            } else {
                dbg->idle_yield_count++;
            }
            idle_streak = 0U;
            idle_cooldown = 0U;
            continue;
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
            !ft_lle_active &&
            !need_step &&
            !cpu->halted &&
            !dbg->paused &&
            (cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) &&
            board->run_light_seen_active &&
            cpu_in_tight_loop &&
            (board->irq_active_cached == 0U) &&
            !main_eth_has_rx(rt->eth_backends) &&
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
                uint64_t max_hw_wait_us = (board->eth.backend != ETH_BACKEND_NONE)
                                              ? UINT64_C(1000)
                                              : MAIN_IDLE_YIELD_MAX_US;
                if (wait_us > max_hw_wait_us) {
                    wait_us = max_hw_wait_us;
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
                        if (mem->io_sram) {
                            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
                            api->merlin_refresh_irq_cache(board);
                        }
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
                ft_lle_active ||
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

typedef struct MainScriptCtx {
    IvoryCoreLoader *core_loader;
    IvoryCpu        *cpu;
    IvoryMem        *mem;
    MerlinBoard     *board;
    DebugCtlServer  *dbg;
    EmuRuntime      *rt;
    uint32_t         break_vma;
    bool             has_break;
    bool             sdl_opened;
} MainScriptCtx;

static const IvoryCoreApi *script_cb_get_api(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    return (sctx && sctx->core_loader) ? sctx->core_loader->api : NULL;
}

static void script_cb_lock_state(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (sctx && sctx->rt) {
        rt_lock_state(sctx->rt);
    }
}

static void script_cb_unlock_state(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (sctx && sctx->rt) {
        rt_unlock_state(sctx->rt, true);
    }
}

static bool script_cb_is_running(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    return sctx && sctx->cpu && sctx->dbg && !sctx->cpu->halted && !sctx->dbg->paused;
}

static void script_cb_set_paused(void *ctx, bool paused) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->dbg || !sctx->board) {
        return;
    }
    if (sctx->dbg->powered_off) {
        paused = true; /* nothing to run until Power On loads the firmware */
    }
    sctx->dbg->paused = paused;
    sctx->board->console.cpu_paused = paused;
    if (sctx->dbg->audio_host) {
        sdl_audio_set_silenced((Xl1200Audio *)sctx->dbg->audio_host,
                               paused || sctx->dbg->powered_off ||
                               (sctx->cpu != NULL && sctx->cpu->halted));
    }
    if (!paused) {
        debug_ctl_clock_reset_anchor(sctx->dbg);
    }
    if (sctx->rt) {
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static void script_cb_request_wake(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (sctx && sctx->rt) {
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static void script_cb_request_quit(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx) {
        return;
    }
    if (sctx->dbg) {
        sctx->dbg->quit_requested = true;
    }
    if (sctx->board) {
        sctx->board->console.quit_requested = true;
    }
    if (sctx->rt) {
        rt_signal_stop(sctx->rt);
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static IvoryStatus script_cb_run_sync_steps(void *ctx, uint64_t max_steps) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->cpu || !sctx->board || !sctx->mem || !sctx->dbg) {
        return IVORY_ERR_INVALID_ARG;
    }
    return debug_ctl_run_budget(sctx->cpu, sctx->board, sctx->mem, sctx->dbg,
                                max_steps, sctx->break_vma, sctx->has_break,
                                sctx->sdl_opened, NULL);
}

/* ========================================================================== *
 * microui Workbench Host Callbacks (Main Thread, Re-Entrant State Lock)      *
 * ========================================================================== */

typedef struct MainUiCtx {
    EmuMachineConfig     *mcfg;
    EmuCliConfig         *cli;
    EmuScriptCtx        **script_ctx;
    Xl1200SerialHost     *serial_host;
    IvoryCoreLoader      *core_loader;
    IvoryCheckpointStore *ckpts;
    IvoryCpu             *cpu;
    IvoryMem             *mem;
    MerlinBoard          *board;
    DebugCtlServer       *dbg;
    MainInputCtx         *input_ctx;
    MainEthBackends      *eth_backends;
    PvRpcHost           **pv_rpc_host;
    MainPvHostCtx        *pv_host_ctx;
    bool                 *sdl_opened_ptr;
    bool                 *unconfigured;
    EmuRuntime           *rt;
    int                   lock_depth;
} MainUiCtx;

static bool main_video_rec_color_render(void *ctx, uint32_t head_idx,
                                        uint32_t *dst_argb, uint32_t *out_w, uint32_t *out_h,
                                        uint32_t max_pixels) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->board || !uctx->board->vme) {
        return false;
    }
    const IvoryCoreApi *api = uctx->core_loader->api;
    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, uctx->board->vme, heads);
    if (head_idx >= nheads) {
        return false;
    }
    const MainVmeHeadDesc *hd = &heads[head_idx];
    if (out_w) *out_w = hd->info.width;
    if (out_h) *out_h = hd->info.height;
    if (dst_argb == NULL) {
        return (hd->info.width > 0U && hd->info.height > 0U);
    }
    if (!api->vme_bus_render_rgba) {
        return false;
    }
    return api->vme_bus_render_rgba(uctx->board->vme, hd->slot, hd->sub_head,
                                    dst_argb, max_pixels);
}

static void ui_set_err(char *err_buf, size_t err_cap, const char *msg) {
    if (err_buf && err_cap > 0U && msg) {
        snprintf(err_buf, err_cap, "%s", msg);
    }
}

static void ui_cb_lock_state(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt) {
        return;
    }
    if (uctx->lock_depth == 0) {
        rt_lock_state(uctx->rt);
    }
    uctx->lock_depth++;
}

static void ui_cb_unlock_state(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || uctx->lock_depth <= 0) {
        return;
    }
    uctx->lock_depth--;
    if (uctx->lock_depth == 0) {
        rt_unlock_state(uctx->rt, true);
    }
}

static void ui_cb_request_wake(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (uctx && uctx->rt) {
        emu_cond_broadcast(&uctx->rt->wake_cv);
    }
}

static void ui_cb_request_quit(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx) {
        return;
    }
    if (uctx->dbg) {
        uctx->dbg->quit_requested = true;
    }
    if (uctx->board) {
        uctx->board->console.quit_requested = true;
    }
    if (uctx->rt) {
        rt_signal_stop(uctx->rt);
        emu_cond_broadcast(&uctx->rt->wake_cv);
    }
}

static bool ui_cb_cold_boot_from_cfg(void *ctx, bool unpause, char *err_buf, size_t err_cap);

static void ui_cb_set_paused(void *ctx, bool paused) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->dbg || !uctx->board) {
        return;
    }
    if (!paused && uctx->dbg->powered_off) {
        char err[256] = "";
        (void)ui_cb_cold_boot_from_cfg(ctx, true, err, sizeof(err));
        return;
    }
    ui_cb_lock_state(uctx);
    if (uctx->dbg->powered_off) {
        paused = true; /* nothing to run until Power On loads the firmware */
    }
    uctx->dbg->paused = paused;
    uctx->board->console.cpu_paused = paused;
    if (uctx->dbg->audio_host) {
        sdl_audio_set_silenced((Xl1200Audio *)uctx->dbg->audio_host,
                               paused || uctx->dbg->powered_off ||
                               (uctx->cpu != NULL && uctx->cpu->halted));
    }
    if (!paused) {
        debug_ctl_clock_reset_anchor(uctx->dbg);
    }
    ui_cb_unlock_state(uctx);
}

static bool ui_cb_apply_identity_and_nvram(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "core or machine config unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    main_apply_identity_and_nvram(api, uctx->board, uctx->mcfg);
    merlin_sync_eco_from_mem(uctx->board, uctx->mem);
    if (uctx->mem && api->ivory_boot_comm_init_xl1200) {
        api->ivory_boot_comm_init_xl1200(uctx->mem);
    }
    ui_cb_unlock_state(uctx);
    return true;
}

static bool ui_cb_reconfigure_net(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->board || !uctx->mcfg || !uctx->eth_backends) {
        ui_set_err(err_buf, err_cap, "core or machine config unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = main_eth_open_from_cfg(uctx->core_loader->api,
                                     uctx->board,
                                     uctx->mcfg,
                                     NULL, 0U,
                                     uctx->eth_backends,
                                     err_buf, err_cap);
    ui_cb_unlock_state(uctx);
    return ok;
}

static bool ui_cb_cold_boot_from_cfg(void *ctx, bool unpause, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->cpu || !uctx->mem || !uctx->board || !uctx->dbg || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    const EmuMachineConfig *mcfg = uctx->mcfg;
    DebugCtlServer *dbg = uctx->dbg;

    if (mcfg->rom_path[0] == '\0' && mcfg->kernel_path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "Boot PROM or IFEP Kernel path must be set");
        ui_cb_unlock_state(uctx);
        return false;
    }

    dbg->boot_rom_path = (mcfg->rom_path[0] != '\0') ? mcfg->rom_path : NULL;
    dbg->boot_rom_hi_path = (mcfg->rom_hi_path[0] != '\0') ? mcfg->rom_hi_path : NULL;
    dbg->boot_kernel_path = (mcfg->kernel_path[0] != '\0') ? mcfg->kernel_path : NULL;
    dbg->mouse_capture_mode = mcfg->mouse_capture;
    dbg->overscan_trim = mcfg->overscan_trim;
    dbg->idle_yield_enabled = mcfg->idle_yield;
    main_apply_overscan_config(&uctx->board->console, mcfg->overscan_trim);
    sdl_console_set_keymap(&uctx->board->console, mcfg->keymap_id);
    if (dbg->audio_host) {
        Xl1200Audio *audio = (Xl1200Audio *)dbg->audio_host;
        sdl_audio_set_enabled(audio, mcfg->audio_enabled);
        sdl_audio_set_volume(audio, (uint8_t)(mcfg->audio_volume <= 100U
                                                  ? mcfg->audio_volume
                                                  : XL1200_AUDIO_DEFAULT_VOLUME));
    }
    if (uctx->ckpts) {
        ivory_ckpt_configure(uctx->ckpts, mcfg->ckpt_max, mcfg->ckpt_ttl, mcfg->ckpt_interval);
    }

    /* Re-attach configured SCSI targets */
    if (api->scsi_wd33c93_detach_all) {
        api->scsi_wd33c93_detach_all(&uctx->board->scsi);
    }
    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        dbg->scsi_base_paths[tid][0] = '\0';
        dbg->scsi_overlay_paths[tid][0] = '\0';
        sdl_console_set_media_label(&uctx->board->console, tid, NULL);
        const EmuMachineScsiCfg *sc = &mcfg->scsi[tid];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        IvoryStatus sst = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                sst = api->scsi_wd33c93_attach_disk_overlay(&uctx->board->scsi, tid, sc->path, ovl);
            } else {
                sst = api->scsi_wd33c93_attach_disk(&uctx->board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            sst = api->scsi_wd33c93_attach_cdrom(&uctx->board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            sst = api->scsi_wd33c93_attach_tape(&uctx->board->scsi, tid, sc->path, sc->read_only);
        }
        if (sst == IVORY_OK) {
            snprintf(dbg->scsi_base_paths[tid], sizeof(dbg->scsi_base_paths[tid]), "%s", sc->path);
            if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
                snprintf(dbg->scsi_overlay_paths[tid], sizeof(dbg->scsi_overlay_paths[tid]),
                         "%s", sc->overlay_path);
            }
            if (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) {
                sdl_console_set_media_label(&uctx->board->console, tid, sc->path);
            }
        } else {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "SCSI ID %u '%s': %s",
                         (unsigned)tid, sc->path, debug_ctl_status_name(sst));
            }
            ui_cb_unlock_state(uctx);
            return false;
        }
    }

    (void)ui_cb_reconfigure_net(uctx, NULL, 0U);
    if (uctx->serial_host) {
        if (mcfg->serial_a[0] != '\0') {
            (void)serial_host_configure(uctx->serial_host, 0U, mcfg->serial_a, NULL, 0U);
        }
        if (mcfg->serial_b[0] != '\0') {
            (void)serial_host_configure(uctx->serial_host, 1U, mcfg->serial_b, NULL, 0U);
        }
        if (mcfg->serial_console[0] != '\0') {
            (void)serial_host_configure(uctx->serial_host, XL1200_SERIAL_CH_CONSOLE,
                                        mcfg->serial_console, NULL, 0U);
        }
    }

    /* Enable secondary I/O boards (IO1/IO2) and attach ESDI / IO1 disks */
    {
        uint32_t nb = (mcfg->io_boards >= 1U && mcfg->io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                          ? mcfg->io_boards
                          : 1U;
        if (api->merlin_io_enable_slot) {
            (void)api->merlin_io_enable_slot(uctx->board, 1U, nb >= 2U);
            (void)api->merlin_io_enable_slot(uctx->board, 2U, nb >= 3U);
        }
        if (api->merlin_esdi_detach_disk) {
            for (uint8_t did = 1U; did <= (uint8_t)EMU_MACHINE_MAX_ESDI; did++) {
                api->merlin_esdi_detach_disk(uctx->board, 0U, did);
                if (nb >= 2U) {
                    api->merlin_esdi_detach_disk(uctx->board, 1U, did);
                }
            }
        }
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &mcfg->esdi[i];
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                continue;
            }
            IvoryStatus est = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                est = api->merlin_esdi_attach_disk_overlay(uctx->board, 0U, 0U,
                                                           (uint8_t)(i + 1U), ec->path, ovl);
            } else if (api->merlin_esdi_attach_disk) {
                est = api->merlin_esdi_attach_disk(uctx->board, 0U, 0U,
                                                   (uint8_t)(i + 1U), ec->path, ec->read_only);
            }
            if (est != IVORY_OK) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "ESDI ID %u '%.160s': %s",
                             (unsigned)(i + 1U), ec->path, debug_ctl_status_name(est));
                }
                ui_cb_unlock_state(uctx);
                return false;
            }
        }
        if (nb >= 2U) {
            for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
                const EmuMachineScsiCfg *sc = &mcfg->io1_scsi[tid];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                IvoryStatus sst = IVORY_ERR_INVALID_ARG;
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                    sst = api->merlin_io_attach_scsi_disk_overlay(uctx->board, 1U, tid,
                                                                  sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    sst = api->merlin_io_attach_scsi_disk(uctx->board, 1U, tid,
                                                          sc->path, sc->read_only);
                }
                if (sst != IVORY_OK) {
                    if (err_buf && err_cap > 0U) {
                        snprintf(err_buf, err_cap, "IO1 SCSI ID %u '%.160s': %s",
                                 (unsigned)tid, sc->path, debug_ctl_status_name(sst));
                    }
                    ui_cb_unlock_state(uctx);
                    return false;
                }
            }
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &mcfg->io1_esdi[i];
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    continue;
                }
                IvoryStatus est = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                    est = api->merlin_esdi_attach_disk_overlay(uctx->board, 1U, 0U,
                                                               (uint8_t)(i + 1U), ec->path, ovl);
                } else if (api->merlin_esdi_attach_disk) {
                    est = api->merlin_esdi_attach_disk(uctx->board, 1U, 0U,
                                                       (uint8_t)(i + 1U), ec->path, ec->read_only);
                }
                if (est != IVORY_OK) {
                    if (err_buf && err_cap > 0U) {
                        snprintf(err_buf, err_cap, "IO1 ESDI ID %u '%.160s': %s",
                                 (unsigned)(i + 1U), ec->path, debug_ctl_status_name(est));
                    }
                    ui_cb_unlock_state(uctx);
                    return false;
                }
            }
        }
    }

    bool use_rt = (mcfg->clock_pref == EMU_CLOCK_REALTIME) ||
                  (mcfg->clock_pref == EMU_CLOCK_AUTO);
    debug_ctl_set_realtime_clock(dbg, uctx->cpu, use_rt);

    {
        uint32_t desired_ram_words =
            (mcfg->ram_mw > 0U && mcfg->ram_mw <= IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                ? (mcfg->ram_mw * UINT32_C(1048576))
                : IVORY_EMU_DEFAULT_RAM_WORDS;
        if (ivory_mem_total_words(uctx->mem) != (uint64_t)desired_ram_words) {
            api->ivory_mem_destroy(uctx->mem);
            IvoryStatus mst = api->ivory_mem_init(uctx->mem, desired_ram_words, uctx->board);
            if (mst != IVORY_OK) {
                ui_set_err(err_buf, err_cap, "memory re-init failed");
                ui_cb_unlock_state(uctx);
                return false;
            }
            if (uctx->ckpts) {
                ivory_ckpt_destroy(uctx->ckpts);
                IvoryStatus cst = ivory_ckpt_init(uctx->ckpts, uctx->mem->ram_words,
                                                  uctx->mem->vram_words);
                if (cst == IVORY_OK) {
                    ivory_ckpt_configure(uctx->ckpts, mcfg->ckpt_max, mcfg->ckpt_ttl,
                                         mcfg->ckpt_interval);
                }
            }
            print_ram_bank_split(uctx->mem, uctx->board);
        }
    }

    if (!main_sync_vme_cards(api, uctx->board, mcfg, err_buf, err_cap)) {
        ui_cb_unlock_state(uctx);
        return false;
    }
    if (uctx->pv_rpc_host && uctx->pv_host_ctx) {
        bool sdl_on = (uctx->sdl_opened_ptr != NULL && *uctx->sdl_opened_ptr);
        if (!main_sync_pv_rpc_host(api, uctx->board, uctx->mem, dbg, mcfg,
                                   uctx->pv_rpc_host, uctx->pv_host_ctx,
                                   sdl_on, err_buf, err_cap)) {
            ui_cb_unlock_state(uctx);
            return false;
        }
    }

    IvoryStatus pst = debug_ctl_power_reset(dbg, uctx->cpu, uctx->board, unpause, err_buf, err_cap);
    if (pst == IVORY_OK) {
        main_apply_identity_and_nvram(api, uctx->board, mcfg);
        merlin_sync_eco_from_mem(uctx->board, uctx->mem);
        if (api->ivory_boot_comm_init_xl1200) {
            api->ivory_boot_comm_init_xl1200(uctx->mem);
        }
        if (uctx->unconfigured) {
            *uctx->unconfigured = false;
        }
        if (uctx->rt) {
            uctx->rt->unconfigured = false;
            uctx->rt->pending_hooks |= EMU_HOOK_BOOT;
        }
    }
    ui_cb_unlock_state(uctx);
    return pst == IVORY_OK;
}

static bool ui_cb_reload_core(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->dbg || !uctx->cpu) {
        ui_set_err(err_buf, err_cap, "core loader unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = ivory_core_loader_reload_checked(uctx->core_loader, NULL,
                                                      uctx->board, err_buf, err_cap);
    if (st == IVORY_OK) {
        if (uctx->core_loader->api && uctx->core_loader->api->vme_bus_rebind_ops &&
            uctx->board && uctx->board->vme) {
            uctx->core_loader->api->vme_bus_rebind_ops(uctx->board->vme);
        }
        if (uctx->pv_rpc_host && *uctx->pv_rpc_host &&
            uctx->core_loader->api && uctx->core_loader->api->vme_ivpv_set_callbacks &&
            uctx->board) {
            IvpvHostCallbacks pvcb;
            pv_rpc_host_fill_ivpv_callbacks(*uctx->pv_rpc_host, &pvcb);
            uctx->core_loader->api->vme_ivpv_set_callbacks(uctx->board, &pvcb);
        }
        if (uctx->serial_host && uctx->board) {
            if (uctx->core_loader->api && uctx->core_loader->api->console_hw_set_serial_callbacks) {
                Xl1200SerialCallbacks scb;
                serial_host_fill_callbacks(uctx->serial_host, &scb);
                uctx->core_loader->api->console_hw_set_serial_callbacks(&uctx->board->console, &scb);
            }
            Xl1200SerialExtCallbacks ext_cb;
            serial_host_fill_ext_callbacks(uctx->serial_host, &ext_cb);
            merlin_set_serial_ext_callbacks(uctx->board, &ext_cb);
        }
        uctx->cpu->external_clock = uctx->dbg->realtime_clock;
        debug_ctl_clock_reset_anchor(uctx->dbg);
    }
    ui_cb_unlock_state(uctx);
    return st == IVORY_OK;
}

static bool ui_cb_save_nvram_now(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "core or config unavailable");
        return false;
    }
    if (uctx->mcfg->nvram_path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "no NVRAM file path configured");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = uctx->core_loader->api->nvram_mk48t02_save_file(
        &uctx->board->nvram, uctx->mcfg->nvram_path);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_save_snapshot(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->core_loader || !uctx->core_loader->api) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = ivory_snap_save_file(path, uctx->cpu, uctx->mem, uctx->board,
                                          uctx->ckpts, uctx->core_loader->api);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_load_snapshot(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->core_loader || !uctx->core_loader->api) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    IvoryStatus st = ivory_snap_load_file(path, uctx->cpu, uctx->mem, uctx->board,
                                          uctx->ckpts, api);
    if (st == IVORY_OK) {
        uctx->board->console.input_sink.ctx = uctx->input_ctx;
        uctx->board->console.input_sink.on_key = main_input_on_key;
        uctx->board->console.input_sink.on_mouse = main_input_on_mouse;
        main_apply_overscan_config(&uctx->board->console, uctx->mcfg->overscan_trim);
        if (uctx->dbg) {
            uctx->cpu->external_clock = uctx->dbg->realtime_clock;
            debug_ctl_clock_reset_anchor(uctx->dbg);
            if (uctx->dbg->audio_host) {
                Xl1200Audio *audio = (Xl1200Audio *)uctx->dbg->audio_host;
                sdl_audio_set_clock_source(audio, &uctx->cpu->microsecond_clock);
                Xl1200AudioCallback acb;
                sdl_audio_fill_callback(audio, &acb);
                merlin_set_audio_callback(uctx->board, &acb);
                sdl_audio_set_silenced(audio, uctx->dbg->paused || uctx->dbg->powered_off ||
                                              uctx->cpu->halted);
            }
        }
    }
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_take_screenshot(void *ctx, const char *path, bool include_panel,
                                  char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->board || !uctx->mem) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = include_panel
                         ? debug_ctl_dump_panel_ppm(path, &uctx->board->console, uctx->mem, false)
                         : debug_ctl_dump_vram_pbm(path, uctx->board, uctx->mem, false);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_toggle_video_rec(void *ctx, const char *path_or_null, uint32_t fps,
                                   char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->dbg || !uctx->board || !uctx->mem) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = true;
    if (uctx->dbg->video_rec.active) {
        char old_path[512];
        snprintf(old_path, sizeof(old_path), "%s", uctx->dbg->video_rec.path);
        video_rec_stop(&uctx->dbg->video_rec, &uctx->board->console, uctx->mem);
        fprintf(stderr, "Video recording stopped: %s (%" PRIu64 " frames)\n",
                old_path, uctx->dbg->video_rec.frames_written);
    } else {
        if (!path_or_null || path_or_null[0] == '\0') {
            ui_set_err(err_buf, err_cap, "recording output path required");
            ok = false;
        } else {
            uint32_t use_fps = (fps >= 1U && fps <= 60U) ? fps : 15U;
            uint32_t clk_us = uctx->cpu ? uctx->cpu->microsecond_clock : 0U;
            if (uctx->dbg->audio_host != NULL) {
                uctx->dbg->video_rec.audio_host = uctx->dbg->audio_host;
            }
            IvoryStatus st = video_rec_start(&uctx->dbg->video_rec, path_or_null, use_fps,
                                             &uctx->board->console, uctx->mem, clk_us);
            if (st != IVORY_OK) {
                ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
                ok = false;
            } else {
                if (uctx->dbg->video_rec.wav_path[0] != '\0') {
                    fprintf(stderr, "Video recording started: %s (%ux%u @ %u fps, audio=%s)\n",
                            path_or_null,
                            (unsigned)uctx->dbg->video_rec.width,
                            (unsigned)uctx->dbg->video_rec.height,
                            (unsigned)uctx->dbg->video_rec.fps,
                            uctx->dbg->video_rec.wav_path);
                } else {
                    fprintf(stderr, "Video recording started: %s (%ux%u @ %u fps)\n",
                            path_or_null,
                            (unsigned)uctx->dbg->video_rec.width,
                            (unsigned)uctx->dbg->video_rec.height,
                            (unsigned)uctx->dbg->video_rec.fps);
                }
            }
        }
    }
    ui_cb_unlock_state(uctx);
    return ok;
}

static bool ui_cb_save_bug_report(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    if (uctx->board && uctx->cpu && uctx->dbg) {
        uctx->board->console.cpu_halted = uctx->cpu->halted;
        uctx->board->console.cpu_paused = uctx->cpu->halted ? false : uctx->dbg->paused;
    }
    IvoryBugReportParams brp;
    memset(&brp, 0, sizeof(brp));
    brp.cfg = uctx->mcfg;
    brp.active_cfg_path = (uctx->cli && uctx->cli->config_path) ? uctx->cli->config_path : NULL;
    brp.dbg = uctx->dbg;
    brp.serial_host = uctx->serial_host;
    brp.ckpts = uctx->ckpts;
    brp.cpu = uctx->cpu;
    brp.mem = uctx->mem;
    brp.board = uctx->board;
    brp.api = uctx->core_loader ? uctx->core_loader->api : NULL;
    brp.include_snapshot = true;
    IvoryStatus st = ivory_bug_report_save_zip(path, &brp, err_buf, err_cap);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        if (err_buf && err_cap > 0U && err_buf[0] == '\0') {
            ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        }
        return false;
    }
    printf("Bug report archive saved: %s\n", path);
    fflush(stdout);
    return true;
}

static bool ui_str_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool ui_cb_reconfigure_ft_video_in(void *ctx, const char *spec,
                                          char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    const char *s = (spec != NULL) ? spec : "";
    const IvoryCoreApi *api = (uctx->core_loader != NULL) ? uctx->core_loader->api : NULL;

    if (s[0] == '\0' || ui_str_ieq(s, "bars")) {
        if (uctx->rt->ft_vin != NULL) {
            ft_video_in_close(uctx->rt->ft_vin);
            uctx->rt->ft_vin = NULL;
        }
        if (api && api->vme_framethrower_set_video_frame) {
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, NULL, 0U, 0U, 0U);
            ui_cb_unlock_state(uctx);
        }
        snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
                 "%s", "bars");
        return true;
    }

    if (ui_str_ieq(s, "gradient")) {
        if (uctx->rt->ft_vin != NULL) {
            ft_video_in_close(uctx->rt->ft_vin);
            uctx->rt->ft_vin = NULL;
        }
        if (api && api->vme_framethrower_set_video_frame) {
            const uint32_t gw = 640U, gh = 480U;
            uint32_t *grad = (uint32_t *)malloc((size_t)gw * (size_t)gh * sizeof(uint32_t));
            if (grad == NULL) {
                ui_set_err(err_buf, err_cap, "out of memory generating gradient frame");
                return false;
            }
            for (uint32_t y = 0U; y < gh; y++) {
                uint8_t g = (uint8_t)((y * 255U) / (gh - 1U));
                for (uint32_t x = 0U; x < gw; x++) {
                    uint8_t r = (uint8_t)((x * 255U) / (gw - 1U));
                    uint8_t b = (uint8_t)((((x >> 5) ^ (y >> 5)) & 1U) ? 200U : 48U);
                    grad[y * gw + x] = 0xFF000000U | ((uint32_t)r << 16) |
                                       ((uint32_t)g << 8) | (uint32_t)b;
                }
            }
            uctx->rt->ft_grad_seq++;
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, grad, gw, gh,
                                                        uctx->rt->ft_grad_seq);
            ui_cb_unlock_state(uctx);
            free(grad);
        }
        snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
                 "%s", "gradient");
        return true;
    }

    char open_err[256] = "";
    FtVideoInput *new_vin = ft_video_in_open(s, open_err, sizeof(open_err));
    if (new_vin == NULL) {
        ui_set_err(err_buf, err_cap, open_err[0] != '\0' ? open_err : "failed to open video-in source");
        return false;
    }
    if (uctx->rt->ft_vin != NULL) {
        ft_video_in_close(uctx->rt->ft_vin);
    }
    uctx->rt->ft_vin = new_vin;
    uctx->rt->ft_vin_last_us = emu_mono_ns() / UINT64_C(1000);
    if (api && api->vme_framethrower_set_video_frame) {
        const uint32_t *vrgba = NULL;
        uint32_t vw = 0U, vh = 0U, vseq = 0U;
        if (ft_video_in_poll(new_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, vrgba, vw, vh, vseq);
            ui_cb_unlock_state(uctx);
        }
    }
    snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
             "%.511s", s);
    return true;
}

static bool ui_cb_reconfigure_ft_video_out(void *ctx, const char *spec,
                                           char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    const char *s = (spec != NULL) ? spec : "";
    if (uctx->rt->ft_vout != NULL) {
        ft_video_out_close(uctx->rt->ft_vout);
        uctx->rt->ft_vout = NULL;
    }
    if (s[0] == '\0') {
        uctx->mcfg->framethrower_video_out[0] = '\0';
        return true;
    }
    char open_err[256] = "";
    FtVideoOut *new_vout = ft_video_out_open(s, 30U, open_err, sizeof(open_err));
    if (new_vout == NULL) {
        ui_set_err(err_buf, err_cap, open_err[0] != '\0' ? open_err : "failed to open video-out stream");
        return false;
    }
    uctx->rt->ft_vout = new_vout;
    snprintf(uctx->mcfg->framethrower_video_out, sizeof(uctx->mcfg->framethrower_video_out),
             "%.511s", s);
    return true;
}

static bool ui_cb_get_ft_status(void *ctx, FrameThrowerStatus *out) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !out || !uctx->board || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->core_loader->api->vme_framethrower_get_status) {
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = uctx->core_loader->api->vme_framethrower_get_status(uctx->board, out);
    ui_cb_unlock_state(uctx);
    return ok;
}

static uint16_t ui_cb_get_ft_video_in_bound_port(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->rt->ft_vin) {
        return 0U;
    }
    return ft_video_in_bound_port(uctx->rt->ft_vin);
}

static bool ui_cb_is_ft_video_out_active(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    return (uctx != NULL && uctx->rt != NULL && uctx->rt->ft_vout != NULL);
}

static void ui_cb_toggle_color_monitor(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->board) {
        return;
    }
    uint32_t ft_head = 0U;
    if (uctx->core_loader && uctx->core_loader->api && uctx->board->vme) {
        ft_head = main_find_vme_head_by_kind(uctx->core_loader->api, uctx->board->vme,
                                             VME_CARD_FRAMETHROWER);
    }
    bool vis = sdl_console_is_color_head_visible(&uctx->board->console, ft_head);
    sdl_console_set_color_head_visible(&uctx->board->console, ft_head, !vis);
}

static bool ui_cb_save_color_screenshot(void *ctx, const char *path,
                                        char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    uint32_t w = 0U, h = 0U;
    ui_cb_lock_state(uctx);
    uint32_t ft_head = 0U;
    if (uctx->core_loader && uctx->core_loader->api && uctx->board && uctx->board->vme) {
        ft_head = main_find_vme_head_by_kind(uctx->core_loader->api, uctx->board->vme,
                                             VME_CARD_FRAMETHROWER);
    }
    bool has_dim = main_video_rec_color_render(uctx, ft_head, NULL, &w, &h, 0U);
    if (!has_dim || w == 0U || h == 0U || w > 4096U || h > 4096U) {
        ui_cb_unlock_state(uctx);
        ui_set_err(err_buf, err_cap, "color display not active");
        return false;
    }
    size_t npx = (size_t)w * (size_t)h;
    uint32_t *argb = (uint32_t *)malloc(npx * sizeof(uint32_t));
    if (argb == NULL) {
        ui_cb_unlock_state(uctx);
        ui_set_err(err_buf, err_cap, "out of memory");
        return false;
    }
    bool rendered = main_video_rec_color_render(uctx, ft_head, argb, &w, &h, (uint32_t)npx);
    ui_cb_unlock_state(uctx);
    if (!rendered) {
        free(argb);
        ui_set_err(err_buf, err_cap, "failed to render color framebuffer");
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        free(argb);
        ui_set_err(err_buf, err_cap, "failed to open output PPM file");
        return false;
    }
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3U);
    bool ok = (row != NULL);
    if (ok) {
        for (uint32_t y = 0U; y < h; y++) {
            const uint32_t *src = argb + (size_t)y * (size_t)w;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t p = src[x];
                row[x * 3U + 0U] = (uint8_t)((p >> 16) & 0xFFU);
                row[x * 3U + 1U] = (uint8_t)((p >> 8) & 0xFFU);
                row[x * 3U + 2U] = (uint8_t)(p & 0xFFU);
            }
            if (fwrite(row, 1U, (size_t)w * 3U, fp) != (size_t)w * 3U) {
                ok = false;
                break;
            }
        }
        free(row);
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    free(argb);
    if (!ok) {
        ui_set_err(err_buf, err_cap, "failed writing color PPM file");
        return false;
    }
    return true;
}

static void ui_cb_emit_slb_packet(void *ctx, uint16_t slb_packet) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->board) {
        return;
    }
    if (uctx->input_ctx != NULL) {
        main_input_on_key(uctx->input_ctx, &uctx->board->console, slb_packet);
        if (uctx->rt != NULL) {
            emu_cond_broadcast(&uctx->rt->wake_cv);
        }
        return;
    }
    if (uctx->core_loader && uctx->core_loader->api) {
        ui_cb_lock_state(uctx);
        uctx->core_loader->api->console_hw_push_key(&uctx->board->console, slb_packet);
        uctx->board->dma_service_pending |= 0x01U;
        ui_cb_unlock_state(uctx);
    }
}

static void apply_cli_overrides_to_machine_cfg(EmuMachineConfig *mcfg, const EmuCliConfig *cli) {
    if (!mcfg || !cli) {
        return;
    }
    if (cli->rom_path) {
        snprintf(mcfg->rom_path, sizeof(mcfg->rom_path), "%s", cli->rom_path);
        mcfg->rom_hi_path[0] = '\0';
    }
    if (cli->rom_hi_path) {
        snprintf(mcfg->rom_hi_path, sizeof(mcfg->rom_hi_path), "%s", cli->rom_hi_path);
    }
    if (cli->autostart) {
        mcfg->autostart = true;
    }
    if (cli->kernel_path) {
        snprintf(mcfg->kernel_path, sizeof(mcfg->kernel_path), "%s", cli->kernel_path);
    }
    if (cli->load_snap_path) {
        snprintf(mcfg->snapshot_path, sizeof(mcfg->snapshot_path), "%s", cli->load_snap_path);
    }
    if (cli->nvram_path) {
        snprintf(mcfg->nvram_path, sizeof(mcfg->nvram_path), "%s", cli->nvram_path);
    }
    if (cli->rtc_y2k_shift) {
        mcfg->identity.rtc_offset_sec = XL1200_RTC_Y2K_SHIFT_SEC;
        mcfg->identity.update_rtc_offset = true;
    }
    if (cli->has_ram_mw) {
        mcfg->ram_mw = cli->ram_mw;
    }
    if (cli->clock_mode == CLOCK_MODE_REALTIME) {
        mcfg->clock_pref = EMU_CLOCK_REALTIME;
        mcfg->realtime_clock = true;
    } else if (cli->clock_mode == CLOCK_MODE_DETERMINISTIC) {
        mcfg->clock_pref = EMU_CLOCK_DETERMINISTIC;
        mcfg->realtime_clock = false;
    }
    if (cli->has_idle_yield) {
        mcfg->idle_yield = cli->idle_yield;
    }
    if (cli->has_overscan_trim) {
        mcfg->overscan_trim = cli->overscan_trim;
    }
    if (cli->has_mouse_capture) {
        mcfg->mouse_capture = cli->mouse_capture_mode;
    }
    if (cli->has_keymap) {
        mcfg->keymap_id = (uint32_t)cli->keymap_id;
    }
    if (cli->has_eth_mac) {
        memcpy(mcfg->identity.mac_addr, cli->eth_mac, 6U);
        mcfg->has_custom_mac = true;
    }

    if (cli->eth_tap_ifname) {
        mcfg->net_mode = ETH_BACKEND_TAP;
        snprintf(mcfg->net_ifname, sizeof(mcfg->net_ifname), "%s", cli->eth_tap_ifname);
        mcfg->net_chaos_addr[0] = '\0';
    } else if (cli->eth_veth_ifname) {
        mcfg->net_mode = ETH_BACKEND_PACKET;
        snprintf(mcfg->net_ifname, sizeof(mcfg->net_ifname), "%s", cli->eth_veth_ifname);
        mcfg->net_chaos_addr[0] = '\0';
    } else if (cli->eth_pcap_ifname) {
        mcfg->net_mode = ETH_BACKEND_PCAP;
        snprintf(mcfg->net_ifname, sizeof(mcfg->net_ifname), "%s", cli->eth_pcap_ifname);
        mcfg->net_chaos_addr[0] = '\0';
    } else if (cli->eth_user) {
        mcfg->net_mode = ETH_BACKEND_USER;
        if (cli->eth_chaos_addr) {
            snprintf(mcfg->net_chaos_addr, sizeof(mcfg->net_chaos_addr), "%s", cli->eth_chaos_addr);
        }
    } else if (cli->eth_chaos_addr) {
        mcfg->net_mode = ETH_BACKEND_CHAOS;
        snprintf(mcfg->net_chaos_addr, sizeof(mcfg->net_chaos_addr), "%s", cli->eth_chaos_addr);
    }
    if (cli->eth_net_cidr) {
        snprintf(mcfg->net_cidr, sizeof(mcfg->net_cidr), "%s", cli->eth_net_cidr);
    }
    if (cli->serial_a) {
        snprintf(mcfg->serial_a, sizeof(mcfg->serial_a), "%s", cli->serial_a);
    }
    if (cli->serial_b) {
        snprintf(mcfg->serial_b, sizeof(mcfg->serial_b), "%s", cli->serial_b);
    }
    if (cli->serial_console) {
        snprintf(mcfg->serial_console, sizeof(mcfg->serial_console), "%s", cli->serial_console);
    }
    if (cli->has_io_boards) {
        mcfg->io_boards = cli->io_boards;
    }

    if (cli->disk_path) {
        EmuMachineScsiCfg *s = &mcfg->scsi[0];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        s->read_only = true;
        snprintf(s->path, sizeof(s->path), "%s", cli->disk_path);
    } else if (cli->disk_rw_path) {
        EmuMachineScsiCfg *s = &mcfg->scsi[0];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        s->read_only = false;
        snprintf(s->path, sizeof(s->path), "%s", cli->disk_rw_path);
    } else if (cli->disk_overlay_path) {
        EmuMachineScsiCfg *s = &mcfg->scsi[0];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        s->overlay_enabled = true;
        snprintf(s->path, sizeof(s->path), "%s", cli->disk_overlay_path);
        if (cli->overlay_file_path) {
            snprintf(s->overlay_path, sizeof(s->overlay_path), "%s", cli->overlay_file_path);
        }
    }

    if (cli->cdrom_path) {
        EmuMachineScsiCfg *s = &mcfg->scsi[DEFAULT_CDROM_SCSI_ID];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_CDROM;
        s->read_only = true;
        snprintf(s->path, sizeof(s->path), "%s", cli->cdrom_path);
    }

    for (size_t i = 0U; i < cli->num_scsi_devs; i++) {
        const CliScsiSpec *sp = &cli->scsi_devs[i];
        if (sp->target_id >= EMU_MACHINE_MAX_SCSI) {
            continue;
        }
        EmuMachineScsiCfg *s = &mcfg->scsi[sp->target_id];
        memset(s, 0, sizeof(*s));
        s->kind = sp->kind;
        snprintf(s->path, sizeof(s->path), "%s", sp->path);
        if (sp->kind == SCSI_DEV_DISK) {
            if (sp->mode == CLI_SCSI_OVERLAY) {
                s->overlay_enabled = true;
                snprintf(s->overlay_path, sizeof(s->overlay_path), "%s", sp->overlay_path);
            } else {
                s->read_only = (sp->mode == CLI_SCSI_RO);
            }
        } else if (sp->kind == SCSI_DEV_TAPE) {
            s->read_only = (sp->mode == CLI_SCSI_RO);
        } else {
            s->read_only = true;
        }
    }

    for (size_t i = 0U; i < cli->num_esdi_devs; i++) {
        const CliScsiSpec *sp = &cli->esdi_devs[i];
        if (sp->target_id < 1U || sp->target_id > EMU_MACHINE_MAX_ESDI) {
            continue;
        }
        EmuMachineScsiCfg *s = &mcfg->esdi[sp->target_id - 1U];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        snprintf(s->path, sizeof(s->path), "%s", sp->path);
        if (sp->mode == CLI_SCSI_OVERLAY) {
            s->overlay_enabled = true;
            snprintf(s->overlay_path, sizeof(s->overlay_path), "%s", sp->overlay_path);
        } else {
            s->read_only = (sp->mode == CLI_SCSI_RO);
        }
    }

    for (size_t i = 0U; i < cli->num_io1_scsi_devs; i++) {
        const CliScsiSpec *sp = &cli->io1_scsi_devs[i];
        if (sp->target_id >= EMU_MACHINE_MAX_SCSI) {
            continue;
        }
        EmuMachineScsiCfg *s = &mcfg->io1_scsi[sp->target_id];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        snprintf(s->path, sizeof(s->path), "%s", sp->path);
        if (sp->mode == CLI_SCSI_OVERLAY) {
            s->overlay_enabled = true;
            snprintf(s->overlay_path, sizeof(s->overlay_path), "%s", sp->overlay_path);
        } else {
            s->read_only = (sp->mode == CLI_SCSI_RO);
        }
        if (mcfg->io_boards < 2U) {
            mcfg->io_boards = 2U;
        }
    }

    for (size_t i = 0U; i < cli->num_io1_esdi_devs; i++) {
        const CliScsiSpec *sp = &cli->io1_esdi_devs[i];
        if (sp->target_id < 1U || sp->target_id > EMU_MACHINE_MAX_ESDI) {
            continue;
        }
        EmuMachineScsiCfg *s = &mcfg->io1_esdi[sp->target_id - 1U];
        memset(s, 0, sizeof(*s));
        s->kind = SCSI_DEV_DISK;
        snprintf(s->path, sizeof(s->path), "%s", sp->path);
        if (sp->mode == CLI_SCSI_OVERLAY) {
            s->overlay_enabled = true;
            snprintf(s->overlay_path, sizeof(s->overlay_path), "%s", sp->overlay_path);
        } else {
            s->read_only = (sp->mode == CLI_SCSI_RO);
        }
        if (mcfg->io_boards < 2U) {
            mcfg->io_boards = 2U;
        }
    }

    if (cli->no_debug_sock) {
        mcfg->debug_local = false;
    }
    if (cli->debug_tcp_spec) {
        snprintf(mcfg->debug_tcp, sizeof(mcfg->debug_tcp), "%s", cli->debug_tcp_spec);
    }
    if (cli->has_ckpt_interval) {
        mcfg->ckpt_interval = cli->ckpt_interval;
    }
    if (cli->has_ckpt_max) {
        mcfg->ckpt_max = cli->ckpt_max;
    }
    if (cli->has_ckpt_ttl) {
        mcfg->ckpt_ttl = cli->ckpt_ttl;
    }
    if (cli->has_color_none) {
        mcfg->vme_univision = false;
        mcfg->vme_framethrower = false;
        mcfg->color_base_addr = UINT32_C(0xFFFFFFFF);
        mcfg->univision_base_addr = UINT32_C(0xFFFFFFFF);
        mcfg->framethrower_base_addr = UINT32_C(0xFFFFFFFF);
    } else if (cli->has_color) {
        if (cli->vme_univision) {
            mcfg->vme_univision = true;
            if (cli->univision_base_addr != UINT32_C(0xFFFFFFFF)) {
                mcfg->univision_base_addr = cli->univision_base_addr;
            }
        }
        if (cli->vme_framethrower) {
            mcfg->vme_framethrower = true;
            if (cli->framethrower_base_addr != UINT32_C(0xFFFFFFFF)) {
                mcfg->framethrower_base_addr = cli->framethrower_base_addr;
            }
        }
        if (cli->color_base_addr != UINT32_C(0xFFFFFFFF)) {
            mcfg->color_base_addr = cli->color_base_addr;
        }
    } else if (cli->vme_univision) {
        mcfg->vme_univision = true;
    }
    if (cli->has_color_primary) {
        mcfg->color_primary = cli->color_primary;
    }
    if (cli->has_framethrower_boards) {
        mcfg->framethrower_boards = cli->framethrower_boards;
    }
    if (cli->has_framethrower_mode) {
        mcfg->framethrower_mode = cli->framethrower_mode;
    }
    if (cli->has_framethrower_strict) {
        mcfg->framethrower_strict = cli->framethrower_strict;
    }
    if (cli->has_framethrower_fpu) {
        mcfg->framethrower_fpu = cli->framethrower_fpu;
    }
    if (cli->has_framethrower_avp) {
        mcfg->framethrower_avp_mask = cli->framethrower_avp_mask;
    }
    if (cli->has_framethrower_video_in) {
        snprintf(mcfg->framethrower_video_in, sizeof(mcfg->framethrower_video_in),
                 "%s", cli->framethrower_video_in);
    }
    if (cli->has_framethrower_video_out) {
        snprintf(mcfg->framethrower_video_out, sizeof(mcfg->framethrower_video_out),
                 "%s", cli->framethrower_video_out);
    }
    if (cli->has_color_headless) {
        mcfg->color_headless = cli->color_headless;
    }
    if (cli->has_univision_size) {
        mcfg->univision_width = cli->univision_width;
        mcfg->univision_height = cli->univision_height;
    }
    if (cli->vme_ivpv) {
        mcfg->vme_ivpv = true;
    }
    if (cli->vme_ivfb) {
        mcfg->vme_ivfb = true;
    }
    if (cli->has_ivfb_heads) {
        mcfg->ivfb_heads = cli->ivfb_heads;
    }
    if (cli->pv_host_dir) {
        snprintf(mcfg->pv_host_dir, sizeof(mcfg->pv_host_dir), "%s", cli->pv_host_dir);
    }
    if (cli->pv_rpc_socket) {
        snprintf(mcfg->pv_rpc_socket, sizeof(mcfg->pv_rpc_socket), "%s", cli->pv_rpc_socket);
    }
    if (cli->has_audio) {
        mcfg->audio_enabled = cli->audio_enabled;
    }
    if (cli->has_audio_volume) {
        mcfg->audio_volume = cli->audio_volume;
    }
}

static bool find_default_config_scm(char *out_path, size_t out_cap) {
    char exe_dir[512];
    if (emu_exe_dir(exe_dir, sizeof(exe_dir))) {
        int n = snprintf(out_path, out_cap, "%s/xl1200.scm", exe_dir);
        if (n > 0 && (size_t)n < out_cap && file_exists_readable(out_path)) {
            return true;
        }
        /* Support self-contained bundle layouts where the ELF or ld-linux lives in
         * <bundle>/bin/ or <bundle>/lib/ and xl1200.scm sits at <bundle>/xl1200.scm. */
        n = snprintf(out_path, out_cap, "%s/../xl1200.scm", exe_dir);
        if (n > 0 && (size_t)n < out_cap && file_exists_readable(out_path)) {
            return true;
        }
        if (out_cap > 0U) {
            out_path[0] = '\0';
        }
    }
    if (file_exists_readable("xl1200.scm")) {
        snprintf(out_path, out_cap, "xl1200.scm");
        return true;
    }
    return false;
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
    if (cfg.eth_list_ifs) {
        print_eth_ifs_list();
        return 0;
    }

    EmuMachineConfig mcfg;
    emu_machine_config_init_defaults(&mcfg);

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
    bool board_initialized = false;
    bool mem_ready = false;
    bool ckpts_ready = false;
    bool sdl_opened = false;
    bool unconfigured = false;
    bool cpu_mlocked = false;
    bool mem_mlocked = false;
    bool board_mlocked = false;
    MainEthBackends eth_backends;
    memset(&eth_backends, 0, sizeof(eth_backends));
    PvRpcHost *pv_rpc_host = NULL;
    EmuScriptCtx *script_ctx = NULL;
    UiWorkbench *ui_wb = NULL;
    Xl1200Audio *audio = NULL;
    uint32_t *color_rgba[SDL_CONSOLE_MAX_COLOR_HEADS];
    size_t color_rgba_cap[SDL_CONSOLE_MAX_COLOR_HEADS];
    memset(color_rgba, 0, sizeof(color_rgba));
    memset(color_rgba_cap, 0, sizeof(color_rgba_cap));

    IvoryCoreLoader core_loader;
    memset(&core_loader, 0, sizeof(core_loader));
    IvoryCheckpointStore ckpts;
    memset(&ckpts, 0, sizeof(ckpts));
    Xl1200SerialHost serial_host;
    serial_host_init(&serial_host);
    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.core = &core_loader;
    dbg.ckpts = &ckpts;
    dbg.serial_host = &serial_host;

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

    /* Create s7 scripting & configuration engine on Main Thread */
    uint64_t sync_step_ceiling = UINT64_MAX;
    uint32_t sync_pending_hooks = 0U;
    MainScriptCtx sctx;
    memset(&sctx, 0, sizeof(sctx));
    sctx.core_loader = &core_loader;
    sctx.cpu = cpu;
    sctx.mem = mem;
    sctx.board = board;
    sctx.dbg = &dbg;
    sctx.rt = NULL;
    sctx.break_vma = cfg.break_vma;
    sctx.has_break = cfg.has_break;
    sctx.sdl_opened = false;

    EmuScriptHost shost;
    memset(&shost, 0, sizeof(shost));
    shost.cfg = &mcfg;
    shost.cpu = cpu;
    shost.board = board;
    shost.mem = mem;
    shost.dbg = &dbg;
    shost.get_api = script_cb_get_api;
    shost.lock_state = script_cb_lock_state;
    shost.unlock_state = script_cb_unlock_state;
    shost.is_running = script_cb_is_running;
    shost.set_paused = script_cb_set_paused;
    shost.request_wake = script_cb_request_wake;
    shost.request_quit = script_cb_request_quit;
    shost.run_sync_steps = script_cb_run_sync_steps;
    shost.script_step_ceiling = &sync_step_ceiling;
    shost.pending_hooks = &sync_pending_hooks;
    shost.host_ctx = &sctx;

    {
        char sc_err[512];
        memset(sc_err, 0, sizeof(sc_err));
        script_ctx = emu_script_create(&shost, sc_err, sizeof(sc_err));
        if (!script_ctx) {
            fprintf(stderr, "error: failed to initialize s7 scripting engine: %s\n",
                    sc_err[0] != '\0' ? sc_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }

    /* Startup Precedence: --config <file.scm>, else argc==1 default xl1200.scm discovery */
    if (cfg.config_path) {
        char sc_err[512];
        memset(sc_err, 0, sizeof(sc_err));
        snprintf(shost.active_config_path, sizeof(shost.active_config_path), "%s", cfg.config_path);
        if (!emu_script_eval_file(script_ctx, cfg.config_path, sc_err, sizeof(sc_err))) {
            fprintf(stderr, "error: failed to load config '%s': %s\n",
                    cfg.config_path, sc_err[0] != '\0' ? sc_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    } else if (argc == 1) {
        char default_cfg[512];
        if (find_default_config_scm(default_cfg, sizeof(default_cfg))) {
            char sc_err[512];
            memset(sc_err, 0, sizeof(sc_err));
            snprintf(shost.active_config_path, sizeof(shost.active_config_path), "%s", default_cfg);
            if (!emu_script_eval_file(script_ctx, default_cfg, sc_err, sizeof(sc_err))) {
                fprintf(stderr, "error: failed to load default config '%s': %s\n",
                        default_cfg, sc_err[0] != '\0' ? sc_err : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        } else if (!cfg.headless) {
            unconfigured = true;
            dbg.paused = true;
        }
    }

    /* Apply explicit CLI overrides on top of (define-machine ...) */
    apply_cli_overrides_to_machine_cfg(&mcfg, &cfg);

    if (mcfg.color_primary && !mcfg.vme_framethrower) {
        fprintf(stderr,
                "error: --color-primary requires --color framethrower "
                "(primary CCU console is supported on FrameThrower only)\n");
        exit_code = 1;
        goto cleanup;
    }

    if (mcfg.rom_path[0] == '\0' && mcfg.kernel_path[0] == '\0' && mcfg.snapshot_path[0] == '\0') {
        if (!cfg.headless && argc == 1) {
            unconfigured = true;
            dbg.paused = true;
        } else {
            fprintf(stderr, "error: specify at least --rom, --kernel, --load, or --config\n");
            print_usage(argv[0]);
            exit_code = 1;
            goto cleanup;
        }
    }

    /* GUI sessions start powered off: the window, workbench and Machine Setup
     * come up first and the firmware is only loaded when the user presses
     * Power On. Headless, puppet, script and --autostart runs boot at once. */
    {
        bool puppet_requested = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) ||
                                cfg.puppet_stdio;
        bool auto_run = cfg.headless || puppet_requested || cfg.num_scripts > 0U ||
                        cfg.num_evals > 0U || cfg.has_steps || mcfg.autostart;
        if (mcfg.snapshot_path[0] != '\0') {
            /* A restored snapshot is already powered on; keep it paused in the GUI. */
            if (!auto_run) {
                dbg.paused = true;
            }
        } else if (unconfigured || !auto_run) {
            dbg.powered_off = true;
            dbg.paused = true;
        }
    }

    dbg.mouse_capture_mode = mcfg.mouse_capture;
    dbg.overscan_trim = mcfg.overscan_trim;
    dbg.idle_yield_enabled = mcfg.idle_yield;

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
    board_initialized = true;
    board->console.cpu_paused = dbg.paused;
    main_apply_identity_and_nvram(api, board, &mcfg);

    {
        char vme_err[256];
        memset(vme_err, 0, sizeof(vme_err));
        if (!main_sync_vme_cards(api, board, &mcfg, vme_err, sizeof(vme_err))) {
            fprintf(stderr, "error: %s\n", vme_err[0] ? vme_err : "failed to attach VME cards");
            exit_code = 1;
            goto cleanup;
        }
        if (mcfg.vme_framethrower) {
            uint32_t raw_fbase = (mcfg.framethrower_base_addr != VME_FRAMETHROWER_BASE_DEFAULT)
                                     ? mcfg.framethrower_base_addr
                                     : (mcfg.vme_univision ? VME_FRAMETHROWER_BASE_DEFAULT
                                                           : mcfg.color_base_addr);
            uint32_t fbase = (raw_fbase == VME_FRAMETHROWER_BASE_DEFAULT)
                                 ? (mcfg.color_primary ? VME_FRAMETHROWER_CCU_BASE
                                                       : VME_FRAMETHROWER_DEFAULT_BASE)
                                 : raw_fbase;
            uint32_t eff_boards = (mcfg.framethrower_boards == VME_FRAMETHROWER_BOARDS_1) ? 1U :
                                  (mcfg.framethrower_boards == VME_FRAMETHROWER_BOARDS_4) ? 4U :
                                  (mcfg.color_primary ? 1U : 4U);
            const char *ft_mode_str = (mcfg.framethrower_mode == (int)FT_MODE_HLE) ? "hle"
                                    : (mcfg.framethrower_mode == (int)FT_MODE_LLE) ? "lle"
                                                                                   : "auto";
            printf("VME: Symbolics FrameThrower at 0x%08X (%u-board, %s, mode=%s%s%s)\n",
                   fbase, eff_boards,
                   mcfg.color_primary ? "CCU primary console" : "secondary color monitor",
                   ft_mode_str,
                   mcfg.framethrower_strict ? ", strict" : "",
                   mcfg.framethrower_fpu ? ", fpu" : "");
        }
        if (mcfg.vme_univision) {
            uint32_t uw = mcfg.univision_width ? mcfg.univision_width : UNIVISION_DEFAULT_WIDTH;
            uint32_t uh = mcfg.univision_height ? mcfg.univision_height : UNIVISION_DEFAULT_HEIGHT;
            uint32_t ubase = (mcfg.univision_base_addr != UINT32_C(0xFFFFFFFF))
                                 ? mcfg.univision_base_addr
                                 : ((!mcfg.vme_framethrower &&
                                     mcfg.color_base_addr != UINT32_C(0xFFFFFFFF))
                                        ? mcfg.color_base_addr
                                        : VME_UNIVISION_DEFAULT_BASE);
            printf("VME: Univision UDC-3400 at 0x%08X (%ux%u, 32-bit default)\n",
                   ubase, (unsigned)uw, (unsigned)uh);
        }
        if (mcfg.vme_ivpv) {
            printf("VME: IVPV Paravirtual at 0x%08X%s%s%s\n",
                   VME_IVPV_DEFAULT_BASE,
                   mcfg.pv_host_dir[0] ? " HOST:=" : "",
                   mcfg.pv_host_dir[0] ? mcfg.pv_host_dir : "",
                   mcfg.pv_rpc_socket[0] ? " (RPC sidecar enabled)" : "");
        }
        if (mcfg.vme_ivfb) {
            uint32_t nh = (mcfg.ivfb_heads >= 1U && mcfg.ivfb_heads <= VME_IVFB_MAX_HEADS)
                              ? mcfg.ivfb_heads
                              : 1U;
            printf("VME: IVFB Linear Color at 0x%08X (%u head%s)\n",
                   VME_IVFB_DEFAULT_BASE, nh, (nh == 1U) ? "" : "s");
        }
    }

    if (mcfg.serial_a[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, 0U, mcfg.serial_a, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure serial Ch.A '%s': %s\n",
                    mcfg.serial_a, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (mcfg.serial_b[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, 1U, mcfg.serial_b, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure serial Ch.B '%s': %s\n",
                    mcfg.serial_b, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (mcfg.serial_console[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, XL1200_SERIAL_CH_CONSOLE,
                                   mcfg.serial_console, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure console serial '%s': %s\n",
                    mcfg.serial_console, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (api->console_hw_set_serial_callbacks) {
        Xl1200SerialCallbacks scb;
        serial_host_fill_callbacks(&serial_host, &scb);
        api->console_hw_set_serial_callbacks(&board->console, &scb);
    }
    {
        Xl1200SerialExtCallbacks ext_cb;
        serial_host_fill_ext_callbacks(&serial_host, &ext_cb);
        merlin_set_serial_ext_callbacks(board, &ext_cb);
    }

    main_apply_overscan_config(&board->console, mcfg.overscan_trim);
    sdl_console_set_keymap(&board->console, mcfg.keymap_id);
    board->console.input_sink.ctx = &input_ctx;
    board->console.input_sink.on_key = main_input_on_key;
    board->console.input_sink.on_mouse = main_input_on_mouse;
    if (cfg.no_status_bar) {
        board->console.status_bar_enabled = false;
    }

    if (mcfg.net_mode != ETH_BACKEND_NONE) {
        char net_err[256];
        memset(net_err, 0, sizeof(net_err));
        if (!main_eth_open_from_cfg(api, board, &mcfg,
                                    cfg.eth_hostfwds, cfg.num_eth_hostfwds,
                                    &eth_backends, net_err, sizeof(net_err))) {
            fprintf(stderr, "error: failed to initialize Ethernet backend (%s)\n",
                    net_err[0] != '\0' ? net_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }

    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        const EmuMachineScsiCfg *sc = &mcfg.scsi[tid];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, tid, sc->path, ovl);
            } else {
                st = api->scsi_wd33c93_attach_disk(&board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            st = api->scsi_wd33c93_attach_cdrom(&board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            st = api->scsi_wd33c93_attach_tape(&board->scsi, tid, sc->path, sc->read_only);
        }
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI target %u '%s' (status %d: %s)\n",
                    (unsigned)tid, sc->path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        snprintf(dbg.scsi_base_paths[tid], sizeof(dbg.scsi_base_paths[tid]), "%s", sc->path);
        if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
            snprintf(dbg.scsi_overlay_paths[tid], sizeof(dbg.scsi_overlay_paths[tid]),
                     "%s", sc->overlay_path);
        } else {
            dbg.scsi_overlay_paths[tid][0] = '\0';
        }
        if (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) {
            sdl_console_set_media_label(&board->console, tid, sc->path);
        }
    }

    /* Enable secondary Merlin I/O boards (Slots 1 & 2) and attach ESDI / IO1 disks */
    {
        uint32_t nb = (mcfg.io_boards >= 1U && mcfg.io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                          ? mcfg.io_boards
                          : 1U;
        if (api->merlin_io_enable_slot) {
            if (nb >= 2U) {
                IvoryStatus ist = api->merlin_io_enable_slot(board, 1U, true);
                if (ist != IVORY_OK) {
                    fprintf(stderr, "error: failed to enable Merlin I/O Board #1 (status %d)\n",
                            (int)ist);
                    exit_code = 1;
                    goto cleanup;
                }
            }
            if (nb >= 3U) {
                IvoryStatus ist = api->merlin_io_enable_slot(board, 2U, true);
                if (ist != IVORY_OK) {
                    fprintf(stderr, "error: failed to enable Merlin I/O Board #2 (status %d)\n",
                            (int)ist);
                    exit_code = 1;
                    goto cleanup;
                }
            }
        }
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &mcfg.esdi[i];
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                st = api->merlin_esdi_attach_disk_overlay(board, 0U, 0U,
                                                          (uint8_t)(i + 1U), ec->path, ovl);
            } else if (api->merlin_esdi_attach_disk) {
                st = api->merlin_esdi_attach_disk(board, 0U, 0U,
                                                  (uint8_t)(i + 1U), ec->path, ec->read_only);
            }
            if (st != IVORY_OK) {
                fprintf(stderr, "error: failed to attach ESDI drive %u '%s' (status %d: %s)\n",
                        (unsigned)(i + 1U), ec->path, (int)st, debug_ctl_status_name(st));
                exit_code = 1;
                goto cleanup;
            }
        }
        if (nb >= 2U) {
            for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
                const EmuMachineScsiCfg *sc = &mcfg.io1_scsi[tid];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                    st = api->merlin_io_attach_scsi_disk_overlay(board, 1U, tid, sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    st = api->merlin_io_attach_scsi_disk(board, 1U, tid, sc->path, sc->read_only);
                }
                if (st != IVORY_OK) {
                    fprintf(stderr, "error: failed to attach IO1 SCSI target %u '%s' (status %d: %s)\n",
                            (unsigned)tid, sc->path, (int)st, debug_ctl_status_name(st));
                    exit_code = 1;
                    goto cleanup;
                }
            }
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &mcfg.io1_esdi[i];
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                    st = api->merlin_esdi_attach_disk_overlay(board, 1U, 0U,
                                                              (uint8_t)(i + 1U), ec->path, ovl);
                } else if (api->merlin_esdi_attach_disk) {
                    st = api->merlin_esdi_attach_disk(board, 1U, 0U,
                                                      (uint8_t)(i + 1U), ec->path, ec->read_only);
                }
                if (st != IVORY_OK) {
                    fprintf(stderr, "error: failed to attach IO1 ESDI drive %u '%s' (status %d: %s)\n",
                            (unsigned)(i + 1U), ec->path, (int)st, debug_ctl_status_name(st));
                    exit_code = 1;
                    goto cleanup;
                }
            }
        }
    }

    {
        uint32_t ram_words = (mcfg.ram_mw > 0U && mcfg.ram_mw <= IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                                 ? (mcfg.ram_mw * UINT32_C(1048576))
                                 : IVORY_EMU_DEFAULT_RAM_WORDS;
        IvoryStatus st = api->ivory_mem_init(mem, ram_words, board);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_mem_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        mem_ready = true;
        print_ram_bank_split(mem, board);
    }

    {
        IvoryStatus st = ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_ckpt_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        ivory_ckpt_configure(&ckpts, mcfg.ckpt_max, mcfg.ckpt_ttl, mcfg.ckpt_interval);
        ckpts_ready = true;
    }

    api->ivory_boot_comm_init_xl1200(mem);

    uint32_t entry_vma = 0U;
    bool have_entry = false;

    if (!dbg.powered_off && mcfg.rom_path[0] != '\0') {
        IfepImage rom_img;
        IvoryStatus st = ifep_load_rom_files(mcfg.rom_path, mcfg.rom_hi_path, &rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load ROM '%s' (status %d: %s)\n",
                    mcfg.rom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("ROM", mcfg.rom_path, &rom_img);
        if (mcfg.rom_hi_path[0] != '\0') {
            printf("ROM high chip: %s\n", mcfg.rom_hi_path);
        }
        st = ifep_install(&rom_img, mem);
        entry_vma = rom_img.entry_vma;
        have_entry = true;
        ifep_free(&rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install ROM '%s' (status %d: %s)\n",
                    mcfg.rom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (!dbg.powered_off && mcfg.kernel_path[0] != '\0') {
        IfepImage kernel_img;
        IvoryStatus st = ifep_load_file(mcfg.kernel_path, &kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load kernel '%s' (status %d: %s)\n",
                    mcfg.kernel_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("Kernel", mcfg.kernel_path, &kernel_img);
        st = ifep_install(&kernel_img, mem);
        if (!have_entry) {
            entry_vma = kernel_img.entry_vma;
            have_entry = true;
        }
        ifep_free(&kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install kernel '%s' (status %d: %s)\n",
                    mcfg.kernel_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    dbg.boot_rom_path = (mcfg.rom_path[0] != '\0') ? mcfg.rom_path : NULL;
    dbg.boot_rom_hi_path = (mcfg.rom_hi_path[0] != '\0') ? mcfg.rom_hi_path : NULL;
    dbg.boot_kernel_path = (mcfg.kernel_path[0] != '\0') ? mcfg.kernel_path : NULL;
    dbg.boot_entry_vma = have_entry ? entry_vma : 0U;
    if (dbg.powered_off) {
        printf("Machine is powered off: configure it in Machine Setup, then press Power On.\n");
        fflush(stdout);
    }

    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, entry_vma);
    cpu->trace_enabled = cfg.trace;

    if (mcfg.snapshot_path[0] != '\0') {
        IvoryStatus st = ivory_snap_load_file(mcfg.snapshot_path, cpu, mem, board, &ckpts, api);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load snapshot '%s' (status %d: %s)\n",
                    mcfg.snapshot_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        board->console.input_sink.ctx = &input_ctx;
        board->console.input_sink.on_key = main_input_on_key;
        board->console.input_sink.on_mouse = main_input_on_mouse;
        main_apply_overscan_config(&board->console, mcfg.overscan_trim);
        if (cfg.trace) {
            cpu->trace_enabled = true;
        }
        printf("Snapshot: %s (instr=%" PRIu64 " pc=%s:0x%08X)\n",
               mcfg.snapshot_path, cpu->instr_count,
               pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }

    MainPvHostCtx pv_host_ctx;
    memset(&pv_host_ctx, 0, sizeof(pv_host_ctx));
    pv_host_ctx.core = &core_loader;
    pv_host_ctx.cpu = cpu;
    pv_host_ctx.mem = mem;
    pv_host_ctx.board = board;
    pv_host_ctx.rt = NULL;
    pv_host_ctx.sdl_opened = false;

    MainUiCtx ui_ctx;
    memset(&ui_ctx, 0, sizeof(ui_ctx));
    ui_ctx.mcfg = &mcfg;
    ui_ctx.cli = &cfg;
    ui_ctx.script_ctx = &script_ctx;
    ui_ctx.serial_host = &serial_host;
    ui_ctx.core_loader = &core_loader;
    ui_ctx.ckpts = &ckpts;
    ui_ctx.cpu = cpu;
    ui_ctx.mem = mem;
    ui_ctx.board = board;
    ui_ctx.dbg = &dbg;
    ui_ctx.input_ctx = &input_ctx;
    ui_ctx.eth_backends = &eth_backends;
    ui_ctx.pv_rpc_host = &pv_rpc_host;
    ui_ctx.pv_host_ctx = &pv_host_ctx;
    ui_ctx.sdl_opened_ptr = &sdl_opened;
    ui_ctx.unconfigured = &unconfigured;
    ui_ctx.rt = NULL;
    ui_ctx.lock_depth = 0;

    dbg.video_rec.color_render_cb = main_video_rec_color_render;
    dbg.video_rec.color_render_ctx = &ui_ctx;

    if (!cfg.headless) {
        const char *win_title = (mcfg.name[0] != '\0') ? mcfg.name : "Symbolics XL1200 — Ivory Rev 4";
        IvoryStatus st = sdl_console_open(&board->console, win_title);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: sdl_console_open failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;
        sctx.sdl_opened = true;
        shost.sdl_opened = true;
        pv_host_ctx.sdl_opened = true;
        sdl_console_set_keymap(&board->console, mcfg.keymap_id);
        sdl_console_set_powered_off(&board->console, dbg.powered_off);
        {
            Xl1200PvMouseSink pv_ms;
            memset(&pv_ms, 0, sizeof(pv_ms));
            pv_ms.ctx = &pv_host_ctx;
            pv_ms.is_abs_active = main_pv_is_abs_mouse_active;
            pv_ms.on_abs_mouse = main_pv_on_abs_mouse;
            pv_ms.on_clipboard_update = main_pv_on_clipboard_update;
            sdl_console_set_pv_mouse_sink(&board->console, &pv_ms);
        }
    }

    {
        char pv_err[256];
        memset(pv_err, 0, sizeof(pv_err));
        if (!main_sync_pv_rpc_host(api, board, mem, &dbg, &mcfg,
                                   &pv_rpc_host, &pv_host_ctx,
                                   sdl_opened, pv_err, sizeof(pv_err))) {
            fprintf(stderr, "error: IVPV host RPC init failed: %s\n",
                    pv_err[0] ? pv_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }

    {
        Xl1200AudioConfig acfg;
        memset(&acfg, 0, sizeof(acfg));
        acfg.enabled = mcfg.audio_enabled;
        acfg.headless = cfg.headless;
        acfg.muted = false;
        acfg.host_volume = (uint8_t)(mcfg.audio_volume <= 100U ? mcfg.audio_volume
                                                               : XL1200_AUDIO_DEFAULT_VOLUME);
        audio = sdl_audio_create(&acfg);
        if (audio) {
            sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
            Xl1200AudioCallback acb;
            sdl_audio_fill_callback(audio, &acb);
            merlin_set_audio_callback(board, &acb);
            sdl_audio_set_silenced(audio, dbg.paused || dbg.powered_off || cpu->halted);
            dbg.audio_host = audio;
            dbg.video_rec.audio_host = audio;
        }
    }

    if (sdl_opened) {
        UiWorkbenchHost ui_host;
        memset(&ui_host, 0, sizeof(ui_host));
        ui_host.host_ctx = &ui_ctx;
        ui_host.cfg = &mcfg;
        ui_host.active_config_path = shost.active_config_path;
        ui_host.active_config_path_cap = sizeof(shost.active_config_path);
        ui_host.unconfigured = &unconfigured;
        ui_host.script_ctx = &script_ctx;
        ui_host.dbg = &dbg;
        ui_host.serial_host = &serial_host;
        ui_host.audio = audio;
        ui_host.core_loader = &core_loader;
        ui_host.ckpts = &ckpts;
        ui_host.cpu = cpu;
        ui_host.board = board;
        ui_host.mem = mem;
        ui_host.con = &board->console;
        ui_host.lock_state = ui_cb_lock_state;
        ui_host.unlock_state = ui_cb_unlock_state;
        ui_host.request_wake = ui_cb_request_wake;
        ui_host.request_quit = ui_cb_request_quit;
        ui_host.set_paused = ui_cb_set_paused;
        ui_host.apply_identity_and_nvram = ui_cb_apply_identity_and_nvram;
        ui_host.cold_boot_from_cfg = ui_cb_cold_boot_from_cfg;
        ui_host.reload_core = ui_cb_reload_core;
        ui_host.reconfigure_net = ui_cb_reconfigure_net;
        ui_host.save_nvram_now = ui_cb_save_nvram_now;
        ui_host.save_snapshot = ui_cb_save_snapshot;
        ui_host.load_snapshot = ui_cb_load_snapshot;
        ui_host.take_screenshot = ui_cb_take_screenshot;
        ui_host.toggle_video_rec = ui_cb_toggle_video_rec;
        ui_host.save_bug_report = ui_cb_save_bug_report;
        ui_host.reconfigure_ft_video_in = ui_cb_reconfigure_ft_video_in;
        ui_host.reconfigure_ft_video_out = ui_cb_reconfigure_ft_video_out;
        ui_host.get_ft_status = ui_cb_get_ft_status;
        ui_host.get_ft_video_in_bound_port = ui_cb_get_ft_video_in_bound_port;
        ui_host.is_ft_video_out_active = ui_cb_is_ft_video_out_active;
        ui_host.toggle_color_monitor = ui_cb_toggle_color_monitor;
        ui_host.save_color_screenshot = ui_cb_save_color_screenshot;
        ui_host.emit_slb_packet = ui_cb_emit_slb_packet;

        ui_wb = ui_workbench_create(&ui_host);
        if (ui_wb) {
            Xl1200UiOverlay ov;
            memset(&ov, 0, sizeof(ov));
            ui_workbench_fill_overlay(ui_wb, &ov);
            sdl_console_set_overlay(&board->console, &ov);
            if (unconfigured) {
                ui_workbench_open_machine_setup(ui_wb);
            }
        }
    }

    IvoryStatus run_status = IVORY_OK;
    bool puppet_active = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) || cfg.puppet_stdio;
    bool script_batch_mode = cfg.headless && (cfg.num_scripts > 0U || cfg.num_evals > 0U) &&
                             !puppet_active && !cfg.has_steps;
    bool use_realtime = false;
    if (mcfg.clock_pref == EMU_CLOCK_REALTIME) {
        use_realtime = true;
    } else if (mcfg.clock_pref == EMU_CLOCK_DETERMINISTIC) {
        use_realtime = false;
    } else {
        use_realtime = !puppet_active && !cfg.has_steps && !script_batch_mode;
    }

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
    } else if (!cfg.headless && !cfg.no_debug_sock && mcfg.debug_local && !puppet_active) {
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

    if (mcfg.debug_tcp[0] != '\0') {
        char tcp_err[256];
        memset(tcp_err, 0, sizeof(tcp_err));
        IvoryStatus st = debug_ctl_open_tcp(&dbg, mcfg.debug_tcp, tcp_err, sizeof(tcp_err));
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open --debug-tcp '%s' (%s)\n",
                    mcfg.debug_tcp, tcp_err[0] != '\0' ? tcp_err : debug_ctl_status_name(st));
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
    } else if (script_batch_mode) {
        /* Headless synchronous s7 batch runner (--script / --eval) */
        FtVideoInput *batch_ft_vin = NULL;
        uint64_t batch_vin_last_us = emu_mono_ns() / UINT64_C(1000);
        if (mcfg.vme_framethrower && mcfg.framethrower_avp_mask != 0U &&
            mcfg.framethrower_video_in[0] != '\0') {
            char vin_err[256];
            vin_err[0] = '\0';
            batch_ft_vin = ft_video_in_open(mcfg.framethrower_video_in, vin_err, sizeof(vin_err));
            if (!batch_ft_vin && vin_err[0] != '\0') {
                fprintf(stderr, "warning: %s (falling back to SMPTE bars)\n", vin_err);
            } else if (batch_ft_vin && core_loader.api &&
                       core_loader.api->vme_framethrower_set_video_frame) {
                const uint32_t *vrgba = NULL;
                uint32_t vw = 0U, vh = 0U, vseq = 0U;
                if (ft_video_in_poll(batch_ft_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
                    core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                }
            }
        }
        if (script_ctx) {
            emu_script_tick(script_ctx, EMU_HOOK_BOOT);
            for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                char sc_err[512];
                memset(sc_err, 0, sizeof(sc_err));
                if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                    fprintf(stderr, "error: --script '%s' failed: %s\n",
                            cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                    exit_code = 1;
                }
            }
            for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                char sc_err[512];
                char eval_out[4096];
                memset(sc_err, 0, sizeof(sc_err));
                memset(eval_out, 0, sizeof(eval_out));
                if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                            eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                    fprintf(stderr, "error: --eval failed: %s\n",
                            sc_err[0] != '\0' ? sc_err : "unknown error");
                    exit_code = 1;
                } else if (eval_out[0] != '\0') {
                    printf("%s\n", eval_out);
                    fflush(stdout);
                }
            }
            while (exit_code == 0 && emu_script_task_count(script_ctx) > 0U &&
                   !dbg.quit_requested && !board->console.quit_requested && !g_stop_requested) {
                if (sync_step_ceiling != UINT64_MAX &&
                    sync_step_ceiling > cpu->instr_count && !cpu->halted) {
                    uint64_t step_n = sync_step_ceiling - cpu->instr_count;
                    run_status = debug_ctl_run_budget(cpu, board, mem, &dbg, step_n,
                                                      cfg.break_vma, cfg.has_break,
                                                      sdl_opened, NULL);
                    if ((int)run_status < 0) {
                        exit_code = 1;
                        break;
                    }
                }
                if (batch_ft_vin && core_loader.api &&
                    core_loader.api->vme_framethrower_set_video_frame) {
                    uint64_t now_us = emu_mono_ns() / UINT64_C(1000);
                    uint64_t dt_us = (now_us >= batch_vin_last_us) ? (now_us - batch_vin_last_us) : 0U;
                    batch_vin_last_us = now_us;
                    const uint32_t *vrgba = NULL;
                    uint32_t vw = 0U, vh = 0U, vseq = 0U;
                    if (ft_video_in_poll(batch_ft_vin, dt_us, &vrgba, &vw, &vh, &vseq)) {
                        core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                    }
                }
                uint32_t hooks = sync_pending_hooks;
                sync_pending_hooks = 0U;
                if (cpu->halted) {
                    hooks |= EMU_HOOK_HALT;
                }
                emu_script_tick(script_ctx, hooks);
                if (cpu->halted) {
                    break;
                }
            }
        }
        if (batch_ft_vin) {
            ft_video_in_close(batch_ft_vin);
            batch_ft_vin = NULL;
        }
        run_status = ((int)cpu->last_status < 0) ? cpu->last_status : IVORY_OK;
        if ((int)run_status < 0) {
            exit_code = 1;
        }
    } else {
        if (cfg.has_steps) {
            if (script_ctx) {
                emu_script_tick(script_ctx, EMU_HOOK_BOOT);
            }
            run_status = debug_ctl_run_budget(cpu, board, mem, &dbg,
                                              cfg.max_steps, cfg.break_vma, cfg.has_break,
                                              sdl_opened, NULL);
            if (sdl_opened && board->vme != NULL && core_loader.api != NULL) {
                MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
                uint32_t nheads = main_enum_vme_displays(core_loader.api, board->vme, heads);
                for (uint32_t hi = 0U; hi < nheads; hi++) {
                    const VmeDisplayInfo *cdinfo = &heads[hi].info;
                    if (cdinfo->width > 0U && cdinfo->height > 0U &&
                        cdinfo->width <= 4096U && cdinfo->height <= 4096U) {
                        size_t need_px = (size_t)cdinfo->width * (size_t)cdinfo->height;
                        if (need_px > color_rgba_cap[hi]) {
                            uint32_t *nb = (uint32_t *)realloc(color_rgba[hi], need_px * sizeof(uint32_t));
                            if (nb) {
                                color_rgba[hi] = nb;
                                color_rgba_cap[hi] = need_px;
                            }
                        }
                        if (color_rgba[hi] && color_rgba_cap[hi] >= need_px &&
                            core_loader.api->vme_bus_render_rgba &&
                            core_loader.api->vme_bus_render_rgba(board->vme, heads[hi].slot,
                                                                 heads[hi].sub_head,
                                                                 color_rgba[hi], (uint32_t)need_px)) {
                            sdl_console_present_color_head(&board->console, hi, color_rgba[hi],
                                                           cdinfo->width, cdinfo->height,
                                                           cdinfo->active, cdinfo->label);
                        }
                    }
                }
            }
            if (script_ctx && (int)run_status >= 0) {
                for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                    char sc_err[512];
                    memset(sc_err, 0, sizeof(sc_err));
                    if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --script '%s' failed: %s\n",
                                cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                    }
                }
                for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                    char sc_err[512];
                    char eval_out[4096];
                    memset(sc_err, 0, sizeof(sc_err));
                    memset(eval_out, 0, sizeof(eval_out));
                    if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                                eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --eval failed: %s\n",
                                sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                    } else if (eval_out[0] != '\0') {
                        printf("%s\n", eval_out);
                        fflush(stdout);
                    }
                }
            }
        } else {
            /* Strict 2-thread continuous execution: Main Thread = SDL/UI/s7/IPC, emu_thread = CPU */
            EmuRuntime rt;
            memset(&rt, 0, sizeof(rt));
            rt.cfg = &cfg;
            rt.mcfg = &mcfg;
            rt.script_ctx = script_ctx;
            rt.serial_host = &serial_host;
            rt.eth_backends = &eth_backends;
            rt.cpu = cpu;
            rt.mem = mem;
            rt.board = board;
            rt.dbg = &dbg;
            rt.core_loader = &core_loader;
            rt.ckpts = &ckpts;
            rt.break_vma = cfg.break_vma;
            rt.has_break = cfg.has_break;
            rt.sdl_opened = sdl_opened;
            rt.unconfigured = unconfigured;
            rt.run_status = IVORY_OK;
            rt.script_step_ceiling = UINT64_MAX;
            rt.pending_hooks = (unconfigured || dbg.powered_off) ? 0U : EMU_HOOK_BOOT;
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
            sctx.rt = &rt;
            ui_ctx.rt = &rt;
            pv_host_ctx.rt = &rt;
            shost.script_step_ceiling = &rt.script_step_ceiling;
            shost.pending_hooks = &rt.pending_hooks;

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
            rt.ft_vin = NULL;
            rt.ft_vout = NULL;
            rt.ft_vin_last_us = emu_mono_ns() / UINT64_C(1000);
            if (mcfg.vme_framethrower && mcfg.framethrower_avp_mask != 0U &&
                mcfg.framethrower_video_in[0] != '\0') {
                char vin_err[256];
                vin_err[0] = '\0';
                rt.ft_vin = ft_video_in_open(mcfg.framethrower_video_in, vin_err, sizeof(vin_err));
                if (!rt.ft_vin && vin_err[0] != '\0') {
                    fprintf(stderr, "warning: %s (falling back to SMPTE bars)\n", vin_err);
                } else if (rt.ft_vin && core_loader.api && core_loader.api->vme_framethrower_set_video_frame) {
                    const uint32_t *vrgba = NULL;
                    uint32_t vw = 0U, vh = 0U, vseq = 0U;
                    if (ft_video_in_poll(rt.ft_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
                        core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                    }
                }
            }
            if (mcfg.vme_framethrower && mcfg.framethrower_video_out[0] != '\0') {
                char vout_err[256];
                vout_err[0] = '\0';
                rt.ft_vout = ft_video_out_open(mcfg.framethrower_video_out, 30U,
                                               vout_err, sizeof(vout_err));
                if (!rt.ft_vout && vout_err[0] != '\0') {
                    fprintf(stderr, "warning: %s\n", vout_err);
                }
            }

            memset(&emu_tid, 0, sizeof(emu_tid));
            bool emu_started = emu_thread_create(&emu_tid, emu_thread_main, &rt);
            if (!emu_started) {
                fprintf(stderr, "error: failed to spawn emu_thread\n");
                exit_code = 1;
            }

            /* Evaluate post-init GUI --script / --eval on Main Thread (without holding state_mu) */
            if (emu_started && exit_code == 0 && script_ctx) {
                for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                    char sc_err[512];
                    memset(sc_err, 0, sizeof(sc_err));
                    if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --script '%s' failed: %s\n",
                                cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                        rt_signal_stop(&rt);
                    }
                }
                for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                    char sc_err[512];
                    char eval_out[4096];
                    memset(sc_err, 0, sizeof(sc_err));
                    memset(eval_out, 0, sizeof(eval_out));
                    if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                                eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --eval failed: %s\n",
                                sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                        rt_signal_stop(&rt);
                    } else if (eval_out[0] != '\0') {
                        printf("%s\n", eval_out);
                        fflush(stdout);
                    }
                }
            }

            if (emu_started && exit_code == 0) {
                uint32_t last_color_dirty_seq[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool last_color_active[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool last_color_visible[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool has_presented_color[SDL_CONSOLE_MAX_COLOR_HEADS];
                char last_color_label[SDL_CONSOLE_MAX_COLOR_HEADS][64];
                memset(last_color_dirty_seq, 0, sizeof(last_color_dirty_seq));
                memset(last_color_active, 0, sizeof(last_color_active));
                memset(last_color_visible, 0, sizeof(last_color_visible));
                memset(has_presented_color, 0, sizeof(has_presented_color));
                memset(last_color_label, 0, sizeof(last_color_label));
                while (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                       !atomic_load(&rt.emu_done)) {
                    uint32_t hooks = 0U;
                    bool has_tasks = (script_ctx != NULL && emu_script_task_count(script_ctx) > 0U);
                    if (sdl_opened || dbg.active || script_ctx != NULL || pv_rpc_host != NULL ||
                        rt.ft_vin != NULL || rt.ft_vout != NULL) {
                        bool color_present_now[SDL_CONSOLE_MAX_COLOR_HEADS];
                        uint32_t *color_present_ptr[SDL_CONSOLE_MAX_COLOR_HEADS];
                        VmeDisplayInfo color_dinfo[SDL_CONSOLE_MAX_COLOR_HEADS];
                        memset(color_present_now, 0, sizeof(color_present_now));
                        memset(color_present_ptr, 0, sizeof(color_present_ptr));
                        memset(color_dinfo, 0, sizeof(color_dinfo));

                        rt_lock_state(&rt);
                        ui_ctx.lock_depth = 1;
                        if (sdl_opened) {
                            sdl_console_poll_events(&board->console);
                        }
                        if (rt.ft_vin && core_loader.api && core_loader.api->vme_framethrower_set_video_frame) {
                            uint64_t now_us = emu_mono_ns() / UINT64_C(1000);
                            uint64_t dt_us = (now_us >= rt.ft_vin_last_us) ? (now_us - rt.ft_vin_last_us) : 0U;
                            rt.ft_vin_last_us = now_us;
                            const uint32_t *vrgba = NULL;
                            uint32_t vw = 0U, vh = 0U, vseq = 0U;
                            if (ft_video_in_poll(rt.ft_vin, dt_us, &vrgba, &vw, &vh, &vseq)) {
                                core_loader.api->vme_framethrower_set_video_frame(
                                    board, vrgba, vw, vh, vseq);
                            }
                        }
                        if (pv_rpc_host != NULL) {
                            (void)pv_rpc_host_poll_main_thread(pv_rpc_host);
                            if (dbg.paused || dbg.powered_off || cpu->halted) {
                                (void)pv_rpc_host_poll(pv_rpc_host);
                            }
                        }
                        bool dbg_handled = false;
                        if (dbg.active) {
                            dbg_handled = debug_ctl_poll(&dbg, cpu, board, mem, sdl_opened);
                            if (dbg.quit_requested || board->console.quit_requested) {
                                rt_signal_stop(&rt);
                            }
                        }
                        hooks = rt.pending_hooks;
                        rt.pending_hooks = 0U;
                        bool had_input = main_drain_panel_flags(&rt, &board->console) ||
                                         host_input_has_pending(&rt);
                        bool tex_dirty = sdl_opened ? sdl_console_prepare_frame(&board->console, mem)
                                                    : false;
                        if ((sdl_opened || rt.ft_vout != NULL) && board->vme != NULL && core_loader.api != NULL) {
                            MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
                            uint32_t nheads = main_enum_vme_displays(core_loader.api, board->vme, heads);
                            for (uint32_t hi = 0U; hi < nheads; hi++) {
                                color_dinfo[hi] = heads[hi].info;
                                bool cur_vis = sdl_opened ? sdl_console_is_color_head_visible(&board->console, hi) : false;
                                bool need_color = !has_presented_color[hi] ||
                                                  (color_dinfo[hi].dirty_seq != last_color_dirty_seq[hi]) ||
                                                  (color_dinfo[hi].active != last_color_active[hi]) ||
                                                  (cur_vis != last_color_visible[hi]) ||
                                                  (strncmp(last_color_label[hi], color_dinfo[hi].label,
                                                           sizeof(last_color_label[hi])) != 0);
                                if (need_color && color_dinfo[hi].width > 0U &&
                                    color_dinfo[hi].height > 0U &&
                                    color_dinfo[hi].width <= 4096U &&
                                    color_dinfo[hi].height <= 4096U) {
                                    size_t need_px = (size_t)color_dinfo[hi].width *
                                                     (size_t)color_dinfo[hi].height;
                                    uint32_t *dst_buf = sdl_opened ? sdl_console_acquire_color_head_buf(
                                        &board->console, hi,
                                        color_dinfo[hi].width, color_dinfo[hi].height) : NULL;
                                    if (!dst_buf) {
                                        if (need_px > color_rgba_cap[hi]) {
                                            uint32_t *nb = (uint32_t *)realloc(
                                                color_rgba[hi], need_px * sizeof(uint32_t));
                                            if (nb) {
                                                color_rgba[hi] = nb;
                                                color_rgba_cap[hi] = need_px;
                                            }
                                        }
                                        if (color_rgba[hi] && color_rgba_cap[hi] >= need_px) {
                                            dst_buf = color_rgba[hi];
                                        }
                                    }
                                    if (dst_buf &&
                                        core_loader.api->vme_bus_render_rgba &&
                                        core_loader.api->vme_bus_render_rgba(
                                            board->vme, heads[hi].slot, heads[hi].sub_head,
                                            dst_buf, (uint32_t)need_px)) {
                                        color_present_ptr[hi] = dst_buf;
                                        last_color_dirty_seq[hi] = color_dinfo[hi].dirty_seq;
                                        last_color_active[hi] = color_dinfo[hi].active;
                                        last_color_visible[hi] = cur_vis;
                                        snprintf(last_color_label[hi], sizeof(last_color_label[hi]),
                                                 "%s", color_dinfo[hi].label);
                                        has_presented_color[hi] = true;
                                        color_present_now[hi] = true;
                                    }
                                }
                            }
                            for (uint32_t hi = nheads; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                                has_presented_color[hi] = false;
                                last_color_label[hi][0] = '\0';
                            }
                        }
                        ui_ctx.lock_depth = 0;
                        rt_unlock_state(&rt, had_input || dbg_handled);

                        if (rt.ft_vout != NULL) {
                            uint32_t ft_hi = (board->vme && core_loader.api)
                                                 ? main_find_vme_head_by_kind(core_loader.api, board->vme,
                                                                              VME_CARD_FRAMETHROWER)
                                                 : 0U;
                            if (ft_hi < SDL_CONSOLE_MAX_COLOR_HEADS &&
                                color_present_now[ft_hi] && color_dinfo[ft_hi].active &&
                                color_present_ptr[ft_hi] != NULL) {
                                (void)ft_video_out_write_frame(rt.ft_vout, color_present_ptr[ft_hi],
                                                               color_dinfo[ft_hi].width,
                                                               color_dinfo[ft_hi].height);
                            }
                        }
                        if (sdl_opened) {
                            sdl_console_flush_present(&board->console, tex_dirty);
                            for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                                if (color_present_now[hi]) {
                                    sdl_console_present_color_head(&board->console, hi, color_present_ptr[hi],
                                                                   color_dinfo[hi].width,
                                                                   color_dinfo[hi].height,
                                                                   color_dinfo[hi].active,
                                                                   color_dinfo[hi].label);
                                }
                            }
                        }
                        serial_host_poll(&serial_host);
                        if (main_eth_has_rx(&eth_backends)) {
                            emu_cond_broadcast(&rt.wake_cv);
                        }
                        if (script_ctx && (hooks != 0U || has_tasks)) {
                            emu_script_tick(script_ctx, hooks);
                            if (dbg.quit_requested || board->console.quit_requested) {
                                rt_signal_stop(&rt);
                            }
                            has_tasks = (emu_script_task_count(script_ctx) > 0U);
                        }
                    }

                    if (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                        !atomic_load(&rt.emu_done)) {
                        uint64_t sleep_us = sdl_opened ? 8000U : 5000U;
                        if (has_tasks && rt.script_step_ceiling != UINT64_MAX) {
                            sleep_us = 1000U;
                        }
                        emu_sleep_us(sleep_us);
                    }
                }
            }
            if (rt.ft_vin) {
                ft_video_in_close(rt.ft_vin);
                rt.ft_vin = NULL;
            }
            if (rt.ft_vout) {
                ft_video_out_close(rt.ft_vout);
                rt.ft_vout = NULL;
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
            sctx.rt = NULL;
            ui_ctx.rt = NULL;
            ui_ctx.lock_depth = 0;
            shost.script_step_ceiling = &sync_step_ceiling;
            shost.pending_hooks = &sync_pending_hooks;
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
    if (script_ctx) {
        emu_script_destroy(script_ctx);
        script_ctx = NULL;
    }
    if (mcfg.nvram_path[0] != '\0' && board_initialized && core_ready &&
        core_loader.api && core_loader.api->nvram_mk48t02_save_file) {
        IvoryStatus nst = core_loader.api->nvram_mk48t02_save_file(&board->nvram, mcfg.nvram_path);
        if (nst != IVORY_OK) {
            fprintf(stderr, "warning: failed to save NVRAM '%s' (status %d: %s)\n",
                    mcfg.nvram_path, (int)nst, debug_ctl_status_name(nst));
        }
    }
    if (dbg.video_rec.active) {
        video_rec_stop(&dbg.video_rec, &board->console, mem);
    }
    debug_ctl_close(&dbg);
    serial_host_destroy(&serial_host);
    if (ui_wb) {
        if (sdl_opened) {
            sdl_console_set_overlay(&board->console, NULL);
        }
        ui_workbench_destroy(ui_wb);
        ui_wb = NULL;
    }
    if (audio) {
        if (board_initialized) {
            merlin_set_audio_callback(board, NULL);
        }
        dbg.audio_host = NULL;
        dbg.video_rec.audio_host = NULL;
        sdl_audio_destroy(audio);
        audio = NULL;
    }
    if (pv_rpc_host) {
        if (board_initialized && core_ready && core_loader.api &&
            core_loader.api->vme_ivpv_set_callbacks) {
            core_loader.api->vme_ivpv_set_callbacks(board, NULL);
        }
        dbg.pv_rpc_host = NULL;
        pv_rpc_host_destroy(pv_rpc_host);
        pv_rpc_host = NULL;
    }
    if (sdl_opened) {
        sdl_console_set_pv_mouse_sink(&board->console, NULL);
        sdl_console_close(&board->console);
    }
    for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
        free(color_rgba[hi]);
        color_rgba[hi] = NULL;
        color_rgba_cap[hi] = 0U;
    }
    if (ckpts_ready) {
        ivory_ckpt_destroy(&ckpts);
    }
    if (core_ready && core_loader.api) {
        core_loader.api->eth_82586_close(&board->eth);
        core_loader.api->scsi_wd33c93_detach_all(&board->scsi);
        if (board_initialized && core_loader.api->merlin_destroy) {
            core_loader.api->merlin_destroy(board);
        }
        if (mem_ready) {
            core_loader.api->ivory_mem_destroy(mem);
        }
    }
    main_eth_close_all(&eth_backends);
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
