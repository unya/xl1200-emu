/*
 * SPDX-License-Identifier: MIT
 *
 * main_cli.c — CLI argument parsing, usage, defaults & .scm override application
 */

#include "main_internal.h"

void print_keymaps_list(void) {
    printf("Available keyboard mappings (%u profiles):\n", (unsigned)IVORY_KEYMAP_COUNT);
    for (uint32_t i = 0U; i < (uint32_t)IVORY_KEYMAP_COUNT; i++) {
        const IvoryKeymapInfo *info = ivory_keymap_info((IvoryKeymapId)i);
        if (info) {
            printf("  %-12s [%-4s] %-34s (%s)\n",
                   info->cli_name, info->badge_tag, info->display_name, info->source_ref);
        }
    }
}

void print_usage(const char *prog) {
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
            "  --serial-a <spec>       Attach Serial Ch.A (none|terminal|script|tcp-listen:<a:p>|tcp:<a:p>|pipe:<n>|file:<p>|dev:<path>[,baud[,8N1]]|pty:[link]|hdlc-tcp-listen:<a:p>|hdlc-tcp:<a:p>|hdlc-udp:<l:r>)\n"
            "  --serial-b <spec>       Attach Serial Ch.B (same specs as --serial-a)\n"
            "  --serial-console <spec> Attach Console SLB Serial Ch.2 (same specs as --serial-a)\n"
            "  --serial-io1-a <spec>   Attach IO1 Serial Ch.A (implies --io-boards 2)\n"
            "  --serial-io1-b <spec>   Attach IO1 Serial Ch.B (implies --io-boards 2)\n"
            "  --serial-io2-a <spec>   Attach IO2 Serial Ch.A (implies --io-boards 3)\n"
            "  --serial-io2-b <spec>   Attach IO2 Serial Ch.B (implies --io-boards 3)\n"
            "  --eth1 <spec>           Attach IO1 Ethernet (none|user|tap:<if>|veth:<if>|pcap:<if>|chaos:<a:p>|user+chaos:<a:p>)\n"
            "  --eth1-mac <mac>        Override IO1 Ethernet MAC address (xx:xx:xx:xx:xx:xx)\n"
            "  --eth2 <spec>           Attach IO2 Ethernet (same specs as --eth1; implies --io-boards 3)\n"
            "  --eth2-mac <mac>        Override IO2 Ethernet MAC address (xx:xx:xx:xx:xx:xx)\n"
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
            "  --load-user-actions     Auto-load $CONFIG_DIR/action-scripts/*.scm even in headless mode\n"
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
            "  --cmd <commands|->      Run semicolon/newline-separated control commands ('-' reads stdin)\n"
            "  --headless              Disable SDL3 console window\n"
            "  --no-audio              Disable SDL3 console beeper audio playback\n"
            "  --audio-volume <0..100> Initial console beeper volume (default: 60)\n"
            "  --trace                 Enable instruction execution trace\n"
            "  --steps <count>         Stop after <count> instructions\n"
            "  --break <hex_vma>       Break at VMA (hex, e.g. 0xF8007162)\n"
            "  --clock <realtime|deterministic>\n"
            "                          Timer pacing mode (default: realtime for continuous runs,\n"
            "                          deterministic for --steps / --cmd)\n"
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

const char *pc_phase_name(const IvoryCpu *cpu) {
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
        fprintf(stderr, "warning: --framethrower-mode hle is retired; using 56-bit ASQ LLE\n");
        *out_mode = (int)FT_MODE_AUTO;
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

bool parse_args(int argc, char **argv, EmuCliConfig *cfg, bool *show_help) {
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
        } else if (strcmp(arg, "--serial-io1-a") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-io1-a requires a backend spec\n");
                return false;
            }
            cfg->serial_io1_a = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
        } else if (strcmp(arg, "--serial-io1-b") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-io1-b requires a backend spec\n");
                return false;
            }
            cfg->serial_io1_b = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
        } else if (strcmp(arg, "--serial-io2-a") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-io2-a requires a backend spec\n");
                return false;
            }
            cfg->serial_io2_a = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 3U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 3U;
            }
        } else if (strcmp(arg, "--serial-io2-b") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --serial-io2-b requires a backend spec\n");
                return false;
            }
            cfg->serial_io2_b = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 3U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 3U;
            }
        } else if (strcmp(arg, "--eth1") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth1 requires a backend spec\n");
                return false;
            }
            cfg->eth1_spec = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
        } else if (strcmp(arg, "--eth1-mac") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth1-mac requires xx:xx:xx:xx:xx:xx\n");
                return false;
            }
            const char *ms = argv[++i];
            if (!parse_eth_mac(ms, cfg->eth1_mac)) {
                fprintf(stderr, "error: invalid --eth1-mac '%s'\n", ms);
                return false;
            }
            cfg->has_eth1_mac = true;
            if (!cfg->has_io_boards || cfg->io_boards < 2U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 2U;
            }
        } else if (strcmp(arg, "--eth2") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth2 requires a backend spec\n");
                return false;
            }
            cfg->eth2_spec = argv[++i];
            if (!cfg->has_io_boards || cfg->io_boards < 3U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 3U;
            }
        } else if (strcmp(arg, "--eth2-mac") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --eth2-mac requires xx:xx:xx:xx:xx:xx\n");
                return false;
            }
            const char *ms = argv[++i];
            if (!parse_eth_mac(ms, cfg->eth2_mac)) {
                fprintf(stderr, "error: invalid --eth2-mac '%s'\n", ms);
                return false;
            }
            cfg->has_eth2_mac = true;
            if (!cfg->has_io_boards || cfg->io_boards < 3U) {
                cfg->has_io_boards = true;
                cfg->io_boards = 3U;
            }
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
        } else if (strcmp(arg, "--load-user-actions") == 0) {
            cfg->load_user_actions = true;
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
        } else if (strcmp(arg, "--cmd") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --cmd requires a command string or '-'\n");
                return false;
            }
            if (strcmp(argv[i + 1], "-") == 0) {
                cfg->puppet_stdio = true;
                i++;
            } else {
                cfg->puppet_inline = argv[++i];
            }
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
        fprintf(stderr, "error: specify at most one --cmd mode\n");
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

void print_ifep_summary(const char *label, const char *path, const IfepImage *img) {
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

void print_final_state(const IvoryCpu *cpu, const MerlinBoard *board,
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

void apply_cli_overrides_to_machine_cfg(EmuMachineConfig *mcfg, const EmuCliConfig *cli) {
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
    if (cli->serial_io1_a) {
        snprintf(mcfg->serial_io1_a, sizeof(mcfg->serial_io1_a), "%s", cli->serial_io1_a);
    }
    if (cli->serial_io1_b) {
        snprintf(mcfg->serial_io1_b, sizeof(mcfg->serial_io1_b), "%s", cli->serial_io1_b);
    }
    if (cli->serial_io2_a) {
        snprintf(mcfg->serial_io2_a, sizeof(mcfg->serial_io2_a), "%s", cli->serial_io2_a);
    }
    if (cli->serial_io2_b) {
        snprintf(mcfg->serial_io2_b, sizeof(mcfg->serial_io2_b), "%s", cli->serial_io2_b);
    }
    if (cli->eth1_spec) {
        (void)main_eth_parse_extra_spec(cli->eth1_spec, &mcfg->extra_net[0]);
    }
    if (cli->has_eth1_mac) {
        memcpy(mcfg->extra_net[0].mac, cli->eth1_mac, 6U);
        mcfg->extra_net[0].has_custom_mac = true;
    }
    if (cli->eth2_spec) {
        (void)main_eth_parse_extra_spec(cli->eth2_spec, &mcfg->extra_net[1]);
    }
    if (cli->has_eth2_mac) {
        memcpy(mcfg->extra_net[1].mac, cli->eth2_mac, 6U);
        mcfg->extra_net[1].has_custom_mac = true;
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
    if (cli->has_audio) {
        mcfg->audio_enabled = cli->audio_enabled;
    }
    if (cli->has_audio_volume) {
        mcfg->audio_volume = cli->audio_volume;
    }
}

bool find_default_config_scm(char *out_path, size_t out_cap) {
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

