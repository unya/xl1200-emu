/*
 * SPDX-License-Identifier: MIT
 *
 * main_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_MAIN_INTERNAL_H
#define IVORY_MAIN_INTERNAL_H

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_audio.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_shell.h"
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
    const char      *serial_io1_a;
    const char      *serial_io1_b;
    const char      *serial_io2_a;
    const char      *serial_io2_b;
    const char      *eth1_spec;
    const char      *eth2_spec;
    bool             has_eth1_mac;
    uint8_t          eth1_mac[6];
    bool             has_eth2_mac;
    uint8_t          eth2_mac[6];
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
    bool          load_user_actions;
    bool          has_audio;
    bool          audio_enabled;
    bool          has_audio_volume;
    uint32_t      audio_volume;
} EmuCliConfig;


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
    EthSlirpBackend        *slirp;
    EthTapBackend          *tap;
    EthTapWin              *tap_win;
    EthChaosUdp            *chaos;
    EthMux                 *mux;
    EthPcap                *pcap;
    struct MainEthBackends *extra[2]; /* Optional IO1 (idx 0) & IO2 (idx 1) NIC backends */
} MainEthBackends;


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


typedef struct MainInputCtx {
    IvoryCoreLoader      *core;
    IvoryCheckpointStore *ckpts;
    const IvoryCpu       *cpu;
    MerlinBoard          *board;
    EmuRuntime           *rt;
} MainInputCtx;


typedef struct PuppetStdoutState {
    bool saw_err;
} PuppetStdoutState;


typedef struct MainVmeHeadDesc {
    uint32_t       slot;
    uint32_t       sub_head;
    VmeDisplayInfo info;
} MainVmeHeadDesc;


typedef struct MainPvHostCtx {
    IvoryCoreLoader *core;
    IvoryCpu        *cpu;
    IvoryMem        *mem;
    MerlinBoard     *board;
    EmuRuntime      *rt;
    bool             sdl_opened;
} MainPvHostCtx;


typedef struct MainScriptCtx {
    IvoryCoreLoader *core_loader;
    IvoryCpu        *cpu;
    IvoryMem        *mem;
    MerlinBoard     *board;
    DebugCtlServer  *dbg;
    EmuRuntime      *rt;
    int             *lock_depth;
    uint32_t         break_vma;
    bool             has_break;
    bool             sdl_opened;
} MainScriptCtx;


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



extern volatile sig_atomic_t g_stop_requested;

/* Cross-TU internal helpers */
void apply_cli_overrides_to_machine_cfg(EmuMachineConfig *mcfg, const EmuCliConfig *cli);
bool file_exists_readable(const char *path);
bool find_default_config_scm(char *out_path, size_t out_cap);
void host_input_push(EmuRuntime *rt, const HostInputEvent *ev);
void main_apply_identity_and_nvram(const IvoryCoreApi *api, MerlinBoard *board, const EmuMachineConfig *mcfg);
uint32_t main_enum_vme_displays(const IvoryCoreApi *api, const VmeBus *vme, MainVmeHeadDesc out[SDL_CONSOLE_MAX_COLOR_HEADS]);
void main_eth_close_all(MainEthBackends *eb);
bool main_eth_has_rx(const MainEthBackends *eb);
bool main_eth_open_from_cfg(const IvoryCoreApi *api, MerlinBoard *board, const EmuMachineConfig *mcfg, const EthSlirpHostFwd *cli_fwds, size_t num_cli_fwds, MainEthBackends *eb, char *err_buf, size_t err_cap);
bool main_eth_parse_extra_spec(const char *spec, EmuMachineExtraNetCfg *out);
void main_eth_format_extra_spec(const EmuMachineExtraNetCfg *cfg, char *out, size_t cap);
uint32_t main_find_vme_head_by_kind(const IvoryCoreApi *api, const VmeBus *vme, VmeCardKind kind);
bool main_pv_is_abs_mouse_active(void *ctx);
void main_pv_on_abs_mouse(void *ctx, uint8_t screen_id, uint16_t x, uint16_t y, bool in_window, uint8_t buttons, int8_t wheel_delta);
void main_pv_on_clipboard_update(void *ctx);
bool main_sync_pv_rpc_host(const IvoryCoreApi *api, MerlinBoard *board, IvoryMem *mem, DebugCtlServer *dbg, const EmuMachineConfig *mcfg, PvRpcHost **pv_host_ptr, MainPvHostCtx *pv_ctx, bool sdl_opened, char *err_buf, size_t err_cap);
bool main_sync_vme_cards(const IvoryCoreApi *api, MerlinBoard *board, const EmuMachineConfig *mcfg, char *err_buf, size_t err_cap);
bool parse_args(int argc, char **argv, EmuCliConfig *cfg, bool *show_help);
const char *pc_phase_name(const IvoryCpu *cpu);
void perform_cold_power_reset(IvoryCpu *cpu, MerlinBoard *board, DebugCtlServer *dbg, const EmuMachineConfig *mcfg, bool *halt_announced, IvoryStatus *run_status);
void print_eth_ifs_list(void);
void print_final_state(const IvoryCpu *cpu, const MerlinBoard *board, const IvoryMem *mem, IvoryStatus status);
void print_ifep_summary(const char *label, const char *path, const IfepImage *img);
void print_keymaps_list(void);
void print_usage(const char *prog);

#endif /* IVORY_MAIN_INTERNAL_H */
