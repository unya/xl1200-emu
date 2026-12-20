/*
 * SPDX-License-Identifier: MIT
 *
 * ui_workbench_internal.h — Internal state & cross-TU helpers for ui_workbench*.c
 */

#ifndef IVORY_UI_WORKBENCH_INTERNAL_H
#define IVORY_UI_WORKBENCH_INTERNAL_H

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_audio.h"
#include "ivory_ui.h"
#include "ivory_ui_prefs.h"
#include "ivory_ui_wizard.h"
#include "ivory_ui_kbd.h"
#include "ivory_ui_serial_term.h"
#include "ivory_ui_ft_panel.h"
#include "ivory_video_in.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"
#include "ui_font_atlas.h"
#include "microui.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ========================================================================== *
 * 2. Workbench Internal State & File Dialog Mailbox                          *
 * ========================================================================== */

typedef enum UiTopMenu {
    TOP_MENU_NONE   = 0,
    TOP_MENU_MACHINE,
    TOP_MENU_RECENT,
    TOP_MENU_MEDIA,
    TOP_MENU_NET,
    TOP_MENU_ACTIONS,
    TOP_MENU_DEBUG,
    TOP_MENU_VIEW,
    TOP_MENU_KEYMAP
} UiTopMenu;

typedef enum UiDialogPurpose {
    DLG_NONE = 0,
    DLG_OPEN_CONFIG,
    DLG_SAVE_CONFIG_AS,
    DLG_BROWSE_ROM,
    DLG_BROWSE_ROM_HI,
    DLG_BROWSE_KERNEL,
    DLG_BROWSE_NVRAM,
    DLG_SETUP_SCSI_PATH,
    DLG_SETUP_SCSI_OVERLAY,
    DLG_ATTACH_DISK,
    DLG_ATTACH_CDROM,
    DLG_ATTACH_TAPE_RW,
    DLG_ATTACH_TAPE_RO,
    DLG_CREATE_TAPE,
    DLG_CREATE_FEPFS,
    DLG_CREATE_BLANK,
    DLG_CONVERT_SRC,
    DLG_CONVERT_DST,
    DLG_INSPECT_IMG,
    DLG_LOAD_SCRIPT,
    DLG_SAVE_SNAP,
    DLG_LOAD_SNAP,
    DLG_SAVE_SCREENSHOT,
    DLG_BROWSE_VIDEO_REC,
    DLG_START_VIDEO_REC,
    DLG_SAVE_BUG_REPORT,
    DLG_WIZ_PARENT_DIR,
    DLG_WIZ_EXISTING_DISK,
    DLG_WIZ_ROM_LOW,
    DLG_WIZ_ROM_HI,
    DLG_WIZ_KERNEL,
    DLG_FT_VIDEO_IN_FILE,
    DLG_FT_VIDEO_OUT_FILE,
    DLG_FT_COLOR_SCREENSHOT
} UiDialogPurpose;

typedef struct UiDialogMailbox {
    EmuMutex        mu;
    uint64_t        active_gen;
    bool            in_flight;
    bool            result_ready;
    UiDialogPurpose purpose;
    uint8_t         target_id;
    char            path[1024];
} UiDialogMailbox;

typedef struct UiDialogRequest {
    UiDialogMailbox *mb;
    uint64_t         gen;
    UiDialogPurpose  purpose;
    uint8_t          target_id;
} UiDialogRequest;


#define UI_REPL_LOG_CAP     8192U
#define UI_REPL_HIST_CAP    32U
#define UI_REPL_INPUT_CAP   512U

struct UiWorkbench {
    UiWorkbenchHost host;
    mu_Context      mu;
    SDL_Texture    *atlas_tex[4]; /* 0: Normal 1x, 1: Large 1x, 2: Normal 2x, 3: Large 2x */
    SDL_Renderer   *atlas_renderer;
    bool            large_font;
    UiDialogMailbox *dlg_mb; /* Heap-allocated; ref-kept or generation-guarded */

    /* Menu & floating window visibility */
    UiTopMenu       open_menu;
    int             open_menu_x;
    mu_Rect         dropdown_rect;
    bool            last_click_dismissed_menu;
    bool            win_machine_setup;
    bool            reopen_machine_setup;
    bool            win_media_manager;
    bool            reopen_media_manager;
    bool            win_net_serial;
    bool            reopen_net_serial;
    bool            win_debug;
    bool            reopen_debug;
    bool            win_video_rec;
    bool            reopen_video_rec;
    bool            win_repl;
    bool            reopen_repl;

    /* Status banner */
    char            status_msg[256];
    uint32_t        frame_counter;

    /* Machine Setup staging buffers */
    int             setup_tab; /* 0 = Identity & NVRAM, 1 = Firmware & Memory, 2 = Disks & SCSI */
    bool            setup_staged;
    char            buf_machine_name[128];
    char            buf_main_serial[32];
    char            buf_main_mfg_days[32];
    char            buf_io_serial[32];
    char            buf_io_part[32];
    char            buf_main_rev[16];
    char            buf_io_rev[16];
    char            buf_mem_rev[16];
    char            buf_bp_rev[16];
    int             chk_sony_monitor;
    char            buf_mac[32];
    char            buf_nvram_path[512];
    int             chk_rtc_historical;
    int             chk_rtc_y2k_shift;
    char            buf_rtc_year[16];
    char            buf_rom_path[512];
    char            buf_rom_hi_path[512];
    char            buf_kernel_path[512];
    int             setup_ram_mw;
    int             setup_io_boards;
    int             chk_realtime_clock;
    int             chk_idle_yield;
    int             chk_overscan_trim;
    int             chk_vme_univision;
    int             chk_vme_framethrower;
    int             chk_color_primary;
    int             setup_ft_boards;
    int             setup_ft_mode;
    int             chk_ft_strict;
    int             chk_ft_fpu;
    uint8_t         setup_ft_avp_mask;
    char            buf_ft_video_in[512];
    int             chk_vme_ivpv;
    int             chk_vme_ivfb;
    int             setup_ivfb_heads;
    char            buf_pv_host_dir[512];
    char            buf_pv_rpc_socket[256];
    int             chk_audio_enabled;
    int             setup_audio_volume;
    bool            audio_muted_fallback;
    int             video_target_head; /* 0 = B&W console, 1 = Color head 1 */
    int             setup_disk_bus;    /* 0=IO0 SCSI, 1=IO0 ESDI, 2=IO1 SCSI, 3=IO1 ESDI */
    EmuMachineScsiCfg setup_scsi[EMU_MACHINE_MAX_SCSI];
    EmuMachineScsiCfg setup_esdi[EMU_MACHINE_MAX_ESDI];
    EmuMachineScsiCfg setup_io1_scsi[EMU_MACHINE_MAX_SCSI];
    EmuMachineScsiCfg setup_io1_esdi[EMU_MACHINE_MAX_ESDI];

    /* Media Manager staging state */
    int             confirm_commit_tid;
    int             confirm_reset_tid;
    char            buf_create_mb[32];
    int             chk_attach_t0;
    char            buf_convert_src[512];
    FepConvertResult convert_res;
    bool            has_probe_info;
    char            probe_path[512];
    FepImageInfo    probe_info;
    size_t          probe_mac_vol_count;
    MacIvoryVolumeInfo probe_mac_vols[32];

    /* Network & Serial staging buffers */
    char            buf_net_cidr[64];
    char            buf_net_ifname[64];
    char            buf_net_chaos[128];
    char            buf_hostfwd_new[128];
    char            buf_serial_a[256];
    char            buf_serial_b[256];
    char            buf_serial_console[256];
    EthIfInfo       net_ifs[32];
    size_t          net_if_count;
    char            net_if_err[128];
    bool            net_serial_synced;

    /* Debug & Checkpoints staging buffers */
    int             debug_tab; /* 0=Overview, 1=Registers, 2=Disasm & Stack, 3=Memory */
    int             debug_follow_pc;
    uint32_t        debug_disasm_addr;
    uint32_t        debug_mem_addr;
    int             debug_mem_pma;
    char            buf_debug_disasm_addr[32];
    char            buf_debug_mem_addr[32];
    char            buf_ckpt_label[64];
    int             chk_ckpt_pin;
    char            buf_ckpt_interval[32];
    char            buf_bp_addr[32];
    char            buf_wp_addr[32];

    /* Video Recording staging buffers */
    char            buf_video_path[512];
    char            buf_video_fps[16];
    int             video_fps;
    int             chk_video_rec_audio;

    /* Overflow queue for long clipboard pastes / IME text (>31B microui input_text limit) */
    char            pending_text[512];

    /* s7 REPL state */
    char            repl_log[UI_REPL_LOG_CAP];
    char            repl_input[UI_REPL_INPUT_CAP];
    char            repl_hist[UI_REPL_HIST_CAP][UI_REPL_INPUT_CAP];
    size_t          repl_hist_count;
    int             repl_hist_pos;
    mu_Id           repl_input_id;

    /* QoL Overhaul subsystems (prefs, wizard, keyboard sheet, clipboard typer, serial term, FT panel) */
    UiUserPrefs       prefs;
    UiWizardState     wizard;
    UiKbdSheetState   kbd_sheet;
    bool              win_kbd_sheet;
    bool              reopen_kbd_sheet;
    UiClipboardTyper  clip_typer;
    UiSerialTermState serial_term;
    UiFtPanelState    ft_panel;

    /* Test & capture guard state */
    bool            last_want_text_input;
    bool            last_hover_any;
    int             last_out_w;
    int             last_out_h;
    bool            last_is_fullscreen;
};

/* File dialog filter tables (defined in ui_wb_render.c) */
extern const SDL_DialogFileFilter k_scm_filters[2];
extern const SDL_DialogFileFilter k_rom_filters[2];
extern const SDL_DialogFileFilter k_nvram_filters[2];
extern const SDL_DialogFileFilter k_disk_filters[2];
extern const SDL_DialogFileFilter k_cd_filters[2];
extern const SDL_DialogFileFilter k_tape_filters[2];
extern const SDL_DialogFileFilter k_overlay_filters[2];
extern const SDL_DialogFileFilter k_snap_filters[2];
extern const SDL_DialogFileFilter k_img_filters[2];
extern const SDL_DialogFileFilter k_y4m_filters[2];
extern const SDL_DialogFileFilter k_ft_vin_filters[2];
extern const SDL_DialogFileFilter k_ppm_filters[2];
extern const SDL_DialogFileFilter k_zip_filters[2];

/* Late-callback dialog mutex (defined in ui_wb_render.c) */
extern EmuMutex g_ui_dlg_mu;

/* Cross-TU internal helpers */
ScsiDeviceKind infer_scsi_kind_for_path(uint8_t tid, const char *path);
bool parse_u32_auto(const char *s, uint32_t *out);
const char *path_basename(const char *path);
bool str_ends_with_ci(const char *s, const char *suffix);
void ui_apply_dark_theme(UiWorkbench *wb);
void ui_apply_setup_scsi_live(UiWorkbench *wb);
int ui_btn_w(const mu_Context *ctx, const char *label, int min_w);
void ui_detach_media_target(UiWorkbench *wb, uint8_t tid);
void ui_dlg_mu_ensure(void);
void ui_do_reload_core(UiWorkbench *wb);
void ui_drain_dialog_result(UiWorkbench *wb);
void ui_draw_debug_window(UiWorkbench *wb);
void ui_draw_machine_setup(UiWorkbench *wb);
void ui_draw_media_manager(UiWorkbench *wb);
void ui_draw_net_serial(UiWorkbench *wb);
void ui_draw_open_dropdown(UiWorkbench *wb, int out_w);
void ui_draw_repl_window(UiWorkbench *wb);
void ui_draw_top_menubar(UiWorkbench *wb, int out_w);
void ui_draw_video_rec_window(UiWorkbench *wb);
void ui_flush_mu_commands(UiWorkbench *wb, SDL_Renderer *r);
void ui_launch_bug_report_dialog(UiWorkbench *wb);
void ui_launch_dialog(UiWorkbench *wb, UiDialogPurpose purpose, uint8_t target_id, bool is_save, const SDL_DialogFileFilter *filters, int nfilters);
void ui_launch_folder_dialog(UiWorkbench *wb, UiDialogPurpose purpose, const char *default_location);
void ui_launch_video_save_dialog(UiWorkbench *wb, bool start_immediately);
void ui_open_setup_tab(UiWorkbench *wb, int tab);
void ui_open_window(bool *win_flag, bool *reopen_flag);
bool ui_power_on(UiWorkbench *wb);
void ui_prepare_window_open(UiWorkbench *wb, bool *reopen_flag, const char *title, mu_Rect default_rect);
int ui_text_height(mu_Font font);
int ui_text_width(mu_Font font, const char *str, int len);
void ui_video_start_recording(UiWorkbench *wb, const char *raw_path);
void ui_video_stop_recording(UiWorkbench *wb);
Xl1200Audio *wb_audio(const UiWorkbench *wb);
void wb_emit_slb_cb(void *ctx, uint16_t slb_packet);
uint32_t wb_enum_color_heads(UiWorkbench *wb, char labels[SDL_CONSOLE_MAX_COLOR_HEADS][48]);
bool wb_format_ft_live_status(UiWorkbench *wb, char *out, size_t cap, bool compact);
uint8_t wb_get_audio_volume(const UiWorkbench *wb);
bool wb_is_audio_muted(const UiWorkbench *wb);
void wb_lock(UiWorkbench *wb);
bool wb_open_machine_config(UiWorkbench *wb, const char *path);
bool wb_powered_off(const UiWorkbench *wb);
void wb_repl_append(UiWorkbench *wb, const char *text);
void wb_set_audio_muted(UiWorkbench *wb, bool muted);
void wb_set_audio_volume(UiWorkbench *wb, uint8_t vol);
void wb_set_status(UiWorkbench *wb, const char *msg);
void wb_stage_setup_to_cfg(UiWorkbench *wb);
void wb_start_clipboard_typing(UiWorkbench *wb);
void wb_sync_net_serial_from_cfg(UiWorkbench *wb);
void wb_sync_setup_from_cfg(UiWorkbench *wb);
void wb_unlock(UiWorkbench *wb);

#endif /* IVORY_UI_WORKBENCH_INTERNAL_H */
