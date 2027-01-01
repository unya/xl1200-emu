/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_shell.h — Host-Shell Interface Header (IFEP Loader, SDL3 Console,
 *                 Host Ethernet Backends & Live Debug Control Server)
 *
 * Core translation units (libivory_core.so/.dll) include only ivory_emu.h
 * and never see host IPC, SDL3 console, libslirp/TAP/pcap, or debug server
 * declarations.
 */

#ifndef IVORY_SHELL_H
#define IVORY_SHELL_H

#include "emu_ipc.h"
#include "ivory_emu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. IFEP PROM LOADER STRUCTURES & API (shell/loader.c)                      *
 * ========================================================================== */

#define IFEP_MAGIC_PREFIX_LEN 9U /* "IFEP prom" followed by LE u32 version at byte 9 */
#define IFEP_MAGIC_LEN        10U
#define IFEP_HEADER_WORDS     5U
#define IFEP_HEADER_BYTES     30U
#define IFEP_MAX_SECTIONS     64U
#define IFEP_SENTINEL         UINT32_C(0xFFFFFFFF)
#define IFEP_ROM_CHIP_BYTES   65536U   /* one 27C512 Boot PROM EPROM */
#define IFEP_ROM_LO_PART      "115988" /* low-half chip part number  */
#define IFEP_ROM_HI_PART      "115989" /* high-half chip part number */

typedef struct IfepSection {
    uint32_t   vma_base;
    uint32_t   word_count;
    uint32_t   checksum;
    IvoryWord *words;
} IfepSection;

typedef struct IfepImage {
    char        magic[IFEP_MAGIC_LEN + 1U];
    uint32_t    prom_version; /* LE u32 at byte offset 9 (e.g. 330 for fep330/rom.dump) */
    uint32_t    header_words[IFEP_HEADER_WORDS];
    IfepSection sections[IFEP_MAX_SECTIONS];
    size_t      num_sections;
    size_t      total_words;
    uint32_t    entry_vma;
    bool        checksums_verified;
} IfepImage;

IvoryStatus      ifep_load_file(const char *path, IfepImage *out);
IvoryStatus      ifep_load_buffer(const uint8_t *buf, size_t len, IfepImage *out);
/* Load a Boot PROM from either one combined IFEP image (hi_path NULL/empty) or
 * two raw EPROM chip dumps (115988 low + 115989 high) joined in order. A lone
 * 64 KiB low-chip dump is auto-paired with its 115989 sibling file. */
IvoryStatus      ifep_load_rom_files(const char *lo_path, const char *hi_path, IfepImage *out);
/* ".../115988-e.bin" -> ".../115989-e.bin" if that file exists (case variants tried). */
bool             ifep_guess_rom_hi_path(const char *lo_path, char *out, size_t cap);
void             ifep_free(IfepImage *img);
IvoryStatus      ifep_install(const IfepImage *img, IvoryMem *mem);
const IvoryWord *ifep_lookup_vma(const IfepImage *img, uint32_t vma);

/* ========================================================================== *
 * 2. SDL3 CONSOLE & VIDEO RECORDER (ui/sdl_console.c)                        *
 * ========================================================================== */

typedef struct Xl1200VideoRec {
    FILE     *fp;
    bool      active;
    uint32_t  fps;
    uint32_t  frame_interval_us;
    uint32_t  width;
    uint32_t  height;
    uint64_t  next_capture_us;
    bool      has_last_us;
    uint32_t  last_clock_us;
    uint64_t  virtual_us;
    uint64_t  frames_written;
    uint32_t *argb_buf;
    uint8_t  *y_buf;
    uint8_t  *u_buf;
    uint8_t  *v_buf;
    void     *worker;
    char      path[512];
    void     *audio_host;          /* Optional Xl1200Audio * for synchronized .wav sidecar */
    bool      record_audio;        /* True when .wav sidecar recording is enabled */
    char      wav_path[512];       /* Companion .wav path derived from path */
    uint32_t  target_head;         /* 0 = B&W console, 1..8 = VME color head */
    bool    (*color_render_cb)(void *ctx, uint32_t head_idx,
                               uint32_t *dst_argb, uint32_t *out_w, uint32_t *out_h,
                               uint32_t max_pixels);
    void     *color_render_ctx;
} Xl1200VideoRec;

#define SDL_CONSOLE_MAX_COLOR_HEADS 8U

typedef enum Xl1200ScaleMode {
    XL1200_SCALE_NEAREST = 0,
    XL1200_SCALE_LINEAR  = 1,
    XL1200_SCALE_INTEGER = 2
} Xl1200ScaleMode;

typedef enum Xl1200CrtMode {
    XL1200_CRT_OFF       = 0,
    XL1200_CRT_SUBTLE    = 1,
    XL1200_CRT_AUTHENTIC = 2
} Xl1200CrtMode;

typedef enum Xl1200ReleaseHotkey {
    XL1200_RELEASE_RCTRL      = 0,
    XL1200_RELEASE_RALT       = 1,
    XL1200_RELEASE_CTRL_ALT   = 2,
    XL1200_RELEASE_F12        = 3,
    XL1200_RELEASE_SCROLLLOCK = 4
} Xl1200ReleaseHotkey;

IvoryStatus sdl_console_open(Xl1200Console *con, const char *title);
void        sdl_console_close(Xl1200Console *con);
bool        sdl_console_prepare_frame(Xl1200Console *con, const IvoryMem *mem);
void        sdl_console_flush_present(Xl1200Console *con, bool texture_dirty);
void        sdl_console_present(Xl1200Console *con, const IvoryMem *mem);
void        sdl_console_set_color_enabled(Xl1200Console *con, bool enabled);
bool        sdl_console_is_color_visible(const Xl1200Console *con);
void        sdl_console_set_color_visible(Xl1200Console *con, bool visible);
void        sdl_console_present_color(Xl1200Console *con, const uint32_t *rgba,
                                      uint32_t width, uint32_t height,
                                      bool video_on, const char *label);
void        sdl_console_set_color_head_enabled(Xl1200Console *con, uint32_t head_idx, bool enabled);
bool        sdl_console_is_color_head_visible(const Xl1200Console *con, uint32_t head_idx);
void        sdl_console_set_color_head_visible(Xl1200Console *con, uint32_t head_idx, bool visible);
uint32_t   *sdl_console_acquire_color_head_buf(Xl1200Console *con, uint32_t head_idx,
                                               uint32_t width, uint32_t height);
void        sdl_console_present_color_head(Xl1200Console *con, uint32_t head_idx,
                                           const uint32_t *rgba,
                                           uint32_t width, uint32_t height,
                                           bool video_on, const char *label);
void        sdl_console_set_color_primary(Xl1200Console *con, bool color_primary);
bool        sdl_console_is_color_primary(const Xl1200Console *con);
void        sdl_console_set_bw_visible(Xl1200Console *con, bool visible);
bool        sdl_console_is_bw_visible(const Xl1200Console *con);
bool        sdl_console_is_color_head_tabbed(const Xl1200Console *con, uint32_t head_idx);
void        sdl_console_set_color_head_tabbed(Xl1200Console *con, uint32_t head_idx, bool tabbed);
bool        sdl_console_is_bw_tabbed(const Xl1200Console *con);
void        sdl_console_set_bw_tabbed(Xl1200Console *con, bool tabbed);
int         sdl_console_get_active_tab(const Xl1200Console *con);
void        sdl_console_set_active_tab(Xl1200Console *con, int tab_id);
bool        sdl_console_has_tabbed_displays(const Xl1200Console *con);
void        sdl_console_compose_frame(Xl1200Console *con, const IvoryMem *mem,
                                      uint32_t *dst_argb, uint32_t width,
                                      uint32_t total_height);
void        sdl_console_poll_events(Xl1200Console *con);
int         sdl_console_scancode_to_symbolics_key(uint32_t sdl_scancode);

typedef enum Xl1200MediaOp {
    XL1200_MEDIA_NONE = 0,
    XL1200_MEDIA_ATTACH_CDROM = 1,
    XL1200_MEDIA_ATTACH_TAPE_RW = 2,
    XL1200_MEDIA_ATTACH_TAPE_RO = 3,
    XL1200_MEDIA_CREATE_TAPE_RW = 4,
    XL1200_MEDIA_DETACH = 5
} Xl1200MediaOp;

typedef struct Xl1200UiCallbacks {
    void *ctx;
    void (*on_media_request)(void *ctx, Xl1200MediaOp op, uint8_t target_id, const char *path);
    void (*on_keymap_changed)(void *ctx, uint32_t keymap_id);
    void (*on_power_reset)(void *ctx);
} Xl1200UiCallbacks;

void        sdl_console_set_ui_callbacks(Xl1200Console *con, const Xl1200UiCallbacks *cb);
void        sdl_console_set_keymap(Xl1200Console *con, uint32_t keymap_id);
uint32_t    sdl_console_get_keymap(const Xl1200Console *con);
void        sdl_console_set_media_label(Xl1200Console *con, uint8_t target_id, const char *path_or_null);
/* Status bar shows "POWER OFF" until the machine is first powered on (GUI). */
void                sdl_console_set_powered_off(Xl1200Console *con, bool powered_off);

void                sdl_console_set_scale_mode(Xl1200Console *con, Xl1200ScaleMode mode);
Xl1200ScaleMode     sdl_console_get_scale_mode(const Xl1200Console *con);
void                sdl_console_resize_native_1x(Xl1200Console *con);
void                sdl_console_set_crt_mode(Xl1200Console *con, Xl1200CrtMode mode);
Xl1200CrtMode       sdl_console_get_crt_mode(const Xl1200Console *con);
void                sdl_console_set_release_hotkey(Xl1200Console *con, Xl1200ReleaseHotkey hk);
Xl1200ReleaseHotkey sdl_console_get_release_hotkey(const Xl1200Console *con);
const char         *sdl_console_release_hotkey_label(Xl1200ReleaseHotkey hk);

IvoryStatus video_rec_start(Xl1200VideoRec *rec, const char *path, uint32_t fps,
                            Xl1200Console *con, const IvoryMem *mem, uint32_t cur_clock_us);
void        video_rec_maybe_capture(Xl1200VideoRec *rec, Xl1200Console *con,
                                    const IvoryMem *mem, uint32_t cur_clock_us);
void        video_rec_stop(Xl1200VideoRec *rec, Xl1200Console *con, const IvoryMem *mem);

/* ========================================================================== *
 * 3. HOST ETHERNET BACKENDS (net/eth_*.c)                                    *
 * ========================================================================== */

/* Shell Linux TAP / AF_PACKET networking (eth_tap_linux.c) */
typedef struct EthTapBackend EthTapBackend;

EthTapBackend *eth_tap_linux_open_tap(const char *ifname, char *err_buf, size_t err_cap);
EthTapBackend *eth_tap_linux_open_packet(const char *ifname, char *err_buf, size_t err_cap);
void           eth_tap_linux_fill_callbacks(EthTapBackend *tap, EthHostCallbacks *out_cb);
const char    *eth_tap_linux_summary(const EthTapBackend *tap);
bool           eth_tap_linux_has_rx(const EthTapBackend *tap);
void           eth_tap_linux_close(EthTapBackend *tap);

/* Shell user-mode TCP/IP NAT networking (eth_slirp.c) */
typedef struct EthSlirpBackend EthSlirpBackend;

typedef struct EthSlirpHostFwd {
    bool     is_udp;
    char     host_addr[64];
    uint16_t host_port;
    char     guest_addr[64];
    uint16_t guest_port;
} EthSlirpHostFwd;

typedef struct EthSlirpConfig {
    const char            *net_cidr; /* NULL -> "10.0.2.0/24" */
    const EthSlirpHostFwd *hostfwds;
    size_t                 num_hostfwds;
} EthSlirpConfig;

bool             eth_slirp_parse_hostfwd(const char *spec, EthSlirpHostFwd *out);
EthSlirpBackend *eth_slirp_create(const EthSlirpConfig *cfg, char *err_buf, size_t err_cap);
void             eth_slirp_destroy(EthSlirpBackend *slirp);
void             eth_slirp_fill_callbacks(EthSlirpBackend *slirp, EthHostCallbacks *out_cb);
const char      *eth_slirp_summary(const EthSlirpBackend *slirp);

/* Host network interface enumeration entry (eth_pcap.c / eth_tap_win.c) */
typedef struct EthIfInfo {
    char name[128];
    char description[192];
    bool is_loopback;
} EthIfInfo;

/* Shell Chaosnet-over-UDP (cbridge / CHUDP) networking (eth_chaos_udp.c) */
typedef struct EthChaosUdp EthChaosUdp;

EthChaosUdp *eth_chaos_udp_open(const char *host_port, const uint8_t guest_mac[6],
                                char *err_buf, size_t err_cap);
void         eth_chaos_udp_close(EthChaosUdp *c);
void         eth_chaos_udp_callbacks(EthChaosUdp *c, EthHostCallbacks *out_cb);
bool         eth_chaos_udp_has_rx(EthChaosUdp *c);
uint16_t     eth_chaos_udp_local_port(const EthChaosUdp *c);
const char  *eth_chaos_udp_summary(const EthChaosUdp *c);

/* Shell EtherType multiplexer: IP (slirp) + Chaosnet (CHUDP) (eth_mux.c) */
typedef struct EthMux EthMux;

EthMux *eth_mux_create(const EthHostCallbacks *ip_cb,
                       bool (*ip_has_rx)(void *ctx),
                       const EthHostCallbacks *chaos_cb,
                       bool (*chaos_has_rx)(void *ctx));
void    eth_mux_destroy(EthMux *m);
void    eth_mux_callbacks(EthMux *m, EthHostCallbacks *out_cb);
bool    eth_mux_has_rx(EthMux *m);

/* Shell dynamically-loaded libpcap / Npcap backend (eth_pcap.c) */
typedef struct EthPcap EthPcap;

EthPcap    *eth_pcap_open(const char *ifname, const uint8_t guest_mac[6],
                          char *err_buf, size_t err_cap);
void        eth_pcap_close(EthPcap *p);
void        eth_pcap_callbacks(EthPcap *p, EthHostCallbacks *out_cb);
bool        eth_pcap_has_rx(EthPcap *p);
const char *eth_pcap_summary(const EthPcap *p);
size_t      eth_pcap_list_interfaces(EthIfInfo *out, size_t cap,
                                     char *err_buf, size_t err_cap);

/* Shell Windows TAP-Windows6 L2 adapter backend (eth_tap_win.c) */
typedef struct EthTapWin EthTapWin;

EthTapWin  *eth_tap_win_open(const char *ifname, char *err_buf, size_t err_cap);
void        eth_tap_win_close(EthTapWin *t);
void        eth_tap_win_callbacks(EthTapWin *t, EthHostCallbacks *out_cb);
bool        eth_tap_win_has_rx(EthTapWin *t);
const char *eth_tap_win_summary(const EthTapWin *t);
size_t      eth_tap_win_list_adapters(EthIfInfo *out, size_t cap,
                                      char *err_buf, size_t err_cap);

/* ========================================================================== *
 * 4. LIVE DEBUG & CONTROL SERVER (shell/debug_ctl.c)                         *
 * ========================================================================== */

#define DEBUG_CTL_MAX_CLIENTS     8U
#define DEBUG_CTL_MAX_BREAKPOINTS 8U
#define DEBUG_CTL_PATH_CAP        256U

typedef struct DebugCtlSink {
    bool (*write)(void *ctx, const char *buf, size_t len);
    void  *ctx;
} DebugCtlSink;

typedef struct DebugCtlClient {
    EmuEndpoint ep;
    char        rx_buf[4096];
    size_t      rx_len;
} DebugCtlClient;

typedef struct DebugCtlServer {
    EmuLocalServer        local_listener;
    EmuTcpListener        tcp_listener;
    char                  sock_path[DEBUG_CTL_PATH_CAP];
    char                  tcp_listen_spec[DEBUG_CTL_PATH_CAP];
    bool                  active;
    bool                  paused;
    bool                  quit_requested;
    uint64_t              step_budget;
    uint32_t              breakpoints[DEBUG_CTL_MAX_BREAKPOINTS];
    size_t                num_breakpoints;
    bool                  break_hit;
    uint32_t              break_hit_vma;
    DebugCtlClient        clients[DEBUG_CTL_MAX_CLIENTS];
    IvoryCoreLoader      *core;
    IvoryCheckpointStore *ckpts;
    bool                  realtime_clock;
    uint64_t              rt_last_ns;
    uint64_t              rt_rem_ns;
    uint64_t              rt_pending_us;
    bool                  mouse_capture_mode;
    bool                  overscan_trim;
    bool                  idle_yield_enabled;
    bool                  state_mlocked;
    uint64_t              idle_yield_count;
    uint64_t              idle_yield_us;
    const char           *boot_rom_path;
    const char           *boot_rom_hi_path; /* optional 115989 high chip */
    const char           *boot_kernel_path;
    bool                  powered_off;      /* GUI: no firmware loaded until Power On */
    uint32_t              boot_entry_vma;
    Xl1200VideoRec        video_rec;
    void                 *serial_host; /* Xl1200SerialHost * (shell-owned) */
    void                 *audio_host;  /* Xl1200Audio * (shell-owned) */
    void                 *pv_rpc_host; /* PvRpcHost * (shell-owned) */
    void                 *script_ctx;  /* EmuScriptCtx * (optional s7 dispatcher) */
    struct EmuMachineConfig *cfg;      /* optional active machine config */
    bool                  in_script_dispatch;
    char                  scsi_base_paths[WD33C93_MAX_TARGETS][512];
    char                  scsi_overlay_paths[WD33C93_MAX_TARGETS][512];
} DebugCtlServer;

void        debug_ctl_init(DebugCtlServer *srv);
void        debug_ctl_set_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu, bool enabled);
void        debug_ctl_clock_reset_anchor(DebugCtlServer *srv);
void        debug_ctl_pump_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu,
                                          MerlinBoard *board, const IvoryCoreApi *api);
IvoryStatus debug_ctl_open(DebugCtlServer *srv, const char *sock_path);
IvoryStatus debug_ctl_open_tcp(DebugCtlServer *srv, const char *addr_port,
                               char *err_buf, size_t err_cap);
uint16_t    debug_ctl_tcp_port(const DebugCtlServer *srv);
void        debug_ctl_close(DebugCtlServer *srv);
bool        debug_ctl_has_breakpoint(const DebugCtlServer *srv, uint32_t vma);
bool        debug_ctl_exec(DebugCtlServer *srv, const DebugCtlSink *sink, const char *line,
                           IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                           bool sdl_opened, bool batch_mode);
bool        debug_ctl_exec_raw(DebugCtlServer *srv, const DebugCtlSink *sink, const char *line,
                               IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                               bool sdl_opened, bool batch_mode);
IvoryStatus debug_ctl_run_budget(IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                                 DebugCtlServer *dbg, uint64_t steps,
                                 uint32_t break_vma, bool has_break,
                                 bool sdl_opened, uint64_t *out_executed);
bool        debug_ctl_poll(DebugCtlServer *srv, IvoryCpu *cpu,
                           MerlinBoard *board, IvoryMem *mem,
                           bool sdl_opened);
IvoryStatus debug_ctl_power_reset(DebugCtlServer *srv, IvoryCpu *cpu,
                                  MerlinBoard *board, bool unpause,
                                  char *err_buf, size_t err_cap);
IvoryStatus scsi_overlay_commit_to_base(DebugCtlServer *srv, MerlinBoard *board,
                                        uint8_t target_id, char *err_buf, size_t err_cap);
IvoryStatus scsi_overlay_reset(DebugCtlServer *srv, MerlinBoard *board,
                               uint8_t target_id, char *err_buf, size_t err_cap);

/* Shared status/VRAM/dump helpers used by both main.c and debug_ctl.c */
const char *debug_ctl_status_name(IvoryStatus st);
void        debug_ctl_compute_vram_metrics(const MerlinBoard *board, const IvoryMem *mem,
                                           size_t *out_nonzero, size_t *out_nonbg,
                                           uint64_t *out_hash);
IvoryStatus debug_ctl_dump_vram_pbm(const char *path, const MerlinBoard *board,
                                    const IvoryMem *mem, bool verbose);
IvoryStatus debug_ctl_dump_panel_ppm(const char *path, Xl1200Console *con,
                                     const IvoryMem *mem, bool verbose);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SHELL_H */
