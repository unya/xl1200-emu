/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_script.h — s7 Scheme Machine Configuration, Hooks & Cooperative Workbench
 *
 * From-scratch C11 public interface between the emulator host shell (main.c,
 * ui_workbench.c, tests) and the vendored s7 Scheme runtime (emu_script.c).
 *
 * Threading invariant:
 *   All emu_script_* functions MUST be called exclusively from the Main Thread.
 *   Callers invoke emu_script_tick(), emu_script_eval_*(), and action helpers
 *   WITHOUT holding state_mu; emu_script.c acquires host->lock_state() /
 *   host->unlock_state() internally when reading/mutating cpu/mem/board/dbg.
 */

#ifndef IVORY_SCRIPT_H
#define IVORY_SCRIPT_H

#include "ivory_shell.h"
#include "ivory_keymap.h"
#include "ivory_ui_kbd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Event hook bitmask (shared between emu_thread pending_hooks and Main Thread) */
#define EMU_HOOK_BOOT  (1U << 0)
#define EMU_HOOK_HALT  (1U << 1)
#define EMU_HOOK_BREAK (1U << 2)
#define EMU_HOOK_WATCH (1U << 3)

#define EMU_MACHINE_MAX_SCSI      7U
#define EMU_MACHINE_MAX_ESDI      7U
#define EMU_MACHINE_MAX_IO_BOARDS 3U
#define EMU_MACHINE_MAX_HOSTFWDS  16U
#define EMU_SCRIPT_MAX_SOFT_KEYS  32U

typedef enum EmuClockPref {
    EMU_CLOCK_AUTO          = 0,
    EMU_CLOCK_REALTIME      = 1,
    EMU_CLOCK_DETERMINISTIC = 2
} EmuClockPref;

typedef struct EmuMachineScsiCfg {
    ScsiDeviceKind kind;
    char           path[512];
    char           overlay_path[512];
    bool           read_only;
    bool           overlay_enabled;
} EmuMachineScsiCfg;

typedef struct EmuMachineExtraNetCfg {
    EthBackendKind net_mode;
    char           net_ifname[64];
    char           net_cidr[64];
    char           net_chaos_addr[128];
    uint8_t        mac[6];
    bool           has_custom_mac;
} EmuMachineExtraNetCfg;

typedef struct EmuMachineConfig {
    char                 name[128];
    MerlinIdentityConfig identity;
    bool                 has_custom_mac;
    bool                 has_machine_def;
    char                 nvram_path[512];
    char                 rom_path[512];     /* combined IFEP image, or 115988 low chip */
    char                 rom_hi_path[512];  /* optional 115989 high chip dump          */
    char                 kernel_path[512];
    char                 snapshot_path[512];
    uint32_t             ram_mw;
    bool                 realtime_clock;
    EmuClockPref         clock_pref;
    bool                 idle_yield;
    bool                 overscan_trim;
    uint32_t             keymap_id;
    bool                 mouse_capture;
    EmuMachineScsiCfg    scsi[EMU_MACHINE_MAX_SCSI];
    EthBackendKind       net_mode;
    char                 net_ifname[64];
    char                 net_cidr[64];
    char                 net_chaos_addr[128];
    char                 hostfwds[EMU_MACHINE_MAX_HOSTFWDS][128];
    size_t               num_hostfwds;
    char                 serial_a[256];
    char                 serial_b[256];
    char                 serial_console[256];
    char                 serial_io1_a[256];
    char                 serial_io1_b[256];
    char                 serial_io2_a[256];
    char                 serial_io2_b[256];
    EmuMachineExtraNetCfg extra_net[2];     /* Secondary NICs: idx 0 = IO1, idx 1 = IO2 */
    uint32_t             io_boards;         /* 1..3 Merlin I/O boards (default 1 = IO0 only) */
    EmuMachineScsiCfg    esdi[EMU_MACHINE_MAX_ESDI];      /* IO0 ESDI drives 1..7 (idx id-1) */
    EmuMachineScsiCfg    io1_scsi[EMU_MACHINE_MAX_SCSI];  /* IO1 SCSI targets 0..6 */
    EmuMachineScsiCfg    io1_esdi[EMU_MACHINE_MAX_ESDI];  /* IO1 ESDI drives 1..7 (idx id-1) */
    bool                 debug_local;
    char                 debug_tcp[256];
    uint64_t             ckpt_interval;
    uint32_t             ckpt_max;
    uint64_t             ckpt_ttl;
    bool                 autostart;         /* GUI: power on immediately at launch */
    bool                 vme_univision;     /* Attach Univision UDC-3400 VME color card */
    uint32_t             univision_width;   /* Univision raster width (default 1280)    */
    uint32_t             univision_height;  /* Univision raster height (default 1024)   */
    bool                 vme_ivpv;          /* Attach IVPV paravirtual card             */
    bool                 audio_enabled;     /* Console beeper audio enabled (default #t) */
    uint32_t             audio_volume;      /* Host console audio volume 0..100 (def 60) */
    bool                 vme_framethrower;    /* Attach Symbolics FrameThrower color card */
    uint8_t              framethrower_boards; /* 0=auto (4B sec / 1B CCU), 1=1-board, 4=4-board */
    int                  framethrower_mode;   /* FrameThrowerMode: 0=auto, 1=hle, 2=lle   */
    bool                 framethrower_strict; /* Enable FrameThrower strict hazard checks */
    bool                 framethrower_fpu;    /* Enable Phase 2 TI TMS34082 FPU (def #f)  */
    uint8_t              framethrower_avp_mask; /* FT_AVP_MASK_{NONE,NTSC,601,UNIVERSAL,ALL} */
    char                 framethrower_video_in[512];  /* bars|gradient|camera[:idx]|tcp-listen:...|file */
    char                 framethrower_video_out[512]; /* optional Y4M file or tcp-connect:[addr:]port */
    uint32_t             color_base_addr;     /* 0xFFFFFFFFU = board default, else VME A32 */
    uint32_t             univision_base_addr; /* 0xFFFFFFFFU = default 0x90000000          */
    uint32_t             framethrower_base_addr; /* 0xFFFFFFFFU = default 0x20000000/CCU   */
    bool                 color_primary;     /* FrameThrower CCU primary console mode    */
    bool                 color_headless;    /* Attach color board without auto SDL win  */
    bool                 vme_ivfb;          /* Attach decoupled IVFB linear color card  */
    uint32_t             ivfb_heads;        /* IVFB head count 1..4 (default 1)         */
    char                 pv_host_dir[512];  /* IVPV HOST: virtual filesystem root dir   */
} EmuMachineConfig;

typedef struct EmuScriptAction {
    char sym[64];
    char label[96];
    char menu[48];
    char hotkey[32];
} EmuScriptAction;

typedef struct EmuScriptCtx EmuScriptCtx;

typedef struct EmuScriptHost {
    EmuMachineConfig   *cfg;
    char                active_config_path[512];
    bool                sdl_opened;
    IvoryCpu           *cpu;
    MerlinBoard        *board;
    IvoryMem           *mem;
    DebugCtlServer     *dbg;

    const IvoryCoreApi *(*get_api)(void *ctx);
    void                (*lock_state)(void *ctx);
    void                (*unlock_state)(void *ctx);
    bool                (*is_running)(void *ctx);
    void                (*set_paused)(void *ctx, bool paused);
    void                (*request_wake)(void *ctx);
    void                (*request_quit)(void *ctx);
    IvoryStatus         (*run_sync_steps)(void *ctx, uint64_t max_steps);
    void                (*on_config_changed)(void *ctx);

    uint64_t           *script_step_ceiling;
    uint32_t           *pending_hooks;
    void               *host_ctx;
} EmuScriptHost;

void          emu_machine_config_init_defaults(EmuMachineConfig *cfg);
bool          emu_eth_parse_extra_spec(const char *spec, EmuMachineExtraNetCfg *out);

EmuScriptCtx *emu_script_create(EmuScriptHost *host, char *err_buf, size_t err_cap);
void          emu_script_destroy(EmuScriptCtx *sc);

bool          emu_script_eval_file(EmuScriptCtx *sc, const char *path,
                                   char *err_buf, size_t err_cap);
bool          emu_script_eval_string(EmuScriptCtx *sc, const char *expr,
                                     const char *base_dir_or_null,
                                     char *out_buf, size_t out_cap,
                                     char *err_buf, size_t err_cap);

void          emu_script_tick(EmuScriptCtx *sc, uint32_t fired_hooks);
size_t        emu_script_task_count(const EmuScriptCtx *sc);
void          emu_script_cancel_all_tasks(EmuScriptCtx *sc);

size_t        emu_script_action_count(const EmuScriptCtx *sc);
bool          emu_script_action_get(const EmuScriptCtx *sc, size_t idx, EmuScriptAction *out);
bool          emu_script_run_action(EmuScriptCtx *sc, const char *sym_name,
                                    char *err_buf, size_t err_cap);
bool          emu_script_trigger_hotkey(EmuScriptCtx *sc, const char *hotkey,
                                        char *err_buf, size_t err_cap);

size_t        emu_script_soft_key_count(const EmuScriptCtx *sc);
bool          emu_script_soft_key_get(const EmuScriptCtx *sc, size_t idx, UiSoftKeyDef *out);

#define UI_PREFS_MAX_RECENT 10U

typedef struct UiRecentMachine {
    char path[512];
    char name[128];
} UiRecentMachine;

typedef struct UiUserPrefs {
    /* Display & input preferences */
    int             scale_mode;         /* 0=nearest, 1=linear, 2=integer (default 0) */
    int             crt_mode;           /* 0=off, 1=subtle, 2=authentic (default 0)   */
    int             release_hotkey;     /* 0=rctrl, 1=ralt, 2=ctrl-alt, 3=f12, 4=scrolllock */
    bool            large_font;         /* default false */
    bool            overscan_trim;      /* default true  */
    bool            status_bar;         /* default true  */
    bool            audio_muted;        /* default false */
    uint32_t        audio_volume;       /* 0..100 (default 60) */
    uint32_t        clipboard_delay_ms; /* pacing ms per key transition (default 20) */

    /* Saved ROM library & default machines directory */
    char            default_rom_low[512];
    char            default_rom_hi[512];
    char            default_clean_rom[512];
    char            default_kernel[512];
    char            default_machines_dir[512];

    /* Recent machines MRU list (index 0 = most recent) */
    UiRecentMachine recent[UI_PREFS_MAX_RECENT];
    size_t          recent_count;
} UiUserPrefs;

void          emu_prefs_init_defaults(UiUserPrefs *prefs);
bool          emu_prefs_default_path(char *buf, size_t cap);
bool          emu_prefs_load(UiUserPrefs *prefs, const char *path_or_null);
bool          emu_prefs_save(const UiUserPrefs *prefs, const char *path_or_null);
void          emu_prefs_add_recent(UiUserPrefs *prefs, const char *path, const char *name);
void          emu_prefs_clear_recent(UiUserPrefs *prefs);

bool          emu_script_format_machine_config(const EmuMachineConfig *cfg,
                                               bool redact_paths,
                                               char *out_buf, size_t out_cap);
bool          emu_script_save_machine_config(const EmuMachineConfig *cfg, const char *path,
                                             char *err_buf, size_t err_cap);
bool          emu_script_load_action_scripts(EmuScriptCtx *sc, char *err_buf, size_t err_cap);
bool          emu_script_reload_action_scripts(EmuScriptCtx *sc, char *err_buf, size_t err_cap);
bool          emu_script_dispatch_ctl(EmuScriptCtx *sc, const char *line,
                                      char *out_buf, size_t out_cap,
                                      char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SCRIPT_H */
