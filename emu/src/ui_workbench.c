/*
 * SPDX-License-Identifier: MIT
 *
 * ui_workbench.c — microui Top Menu Bar & Floating Workbenches for XL1200 SDL3 Shell
 *
 * From-scratch C11 host-shell implementation:
 *   - Embedded crisp 8x14 ASCII monospace bitmap font + UI icons rendered via a
 *     single SDL_Texture (SDL_SCALEMODE_NEAREST) in window coordinates.
 *   - 22px Top Menu Bar (Machine, Media, Net & Serial, Actions, Debug, View +
 *     right-aligned s7 task spinner / Stop Task, Pause/Resume, KM badge, capture hint),
 *     automatically hidden in fullscreen.
 *   - Floating microui workbenches:
 *       1. Machine Setup (Identity & NVRAM, Firmware & Memory, Disks & SCSI, Save & Power On)
 *       2. Disk & Image Tools (FEPFS/Blank/Tape creation, MacIvory convert, probe, overlay status)
 *       3. Network & Serial (slirp/tap/off + hostfwd rules + Ch.A/Ch.B live serial config)
 *       4. Actions menu + dynamic hotkey dispatch + Load Script
 *       5. Debug, Snapshots & Time-Travel Checkpoints + s7 Lisp REPL with history & clipboard
 *   - Native SDL3 Open/Save file dialogs with generation-guarded thread-safe mailbox.
 *
 * Threading invariant:
 *   All ui_workbench_* functions and overlay callbacks run strictly on the Main Thread.
 *   Direct reads/writes to shared cpu/mem/board/dbg are bracketed by host.lock_state /
 *   host.unlock_state; s7 Scheme calls run unlocked (emu_script locks internally).
 */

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
 * 1. Embedded Antialiased Proportional UI Font Atlases (Normal 15px / 18px)  *
 * ========================================================================== */

static const UiFontAtlas *ui_font_from_mu(mu_Font font) {
    return font ? (const UiFontAtlas *)font : &k_ui_font_normal_atlas;
}

static int ui_text_width(mu_Font font, const char *str, int len) {
    if (!str) {
        return 0;
    }
    const UiFontAtlas *at = ui_font_from_mu(font);
    if (len < 0) {
        len = (int)strlen(str);
    }
    int w = 0;
    for (int i = 0; i < len && str[i] != '\0'; i++) {
        unsigned char ch = (unsigned char)str[i];
        if (ch >= 0x20U && ch <= 0x7EU) {
            w += (int)at->glyphs[ch - 0x20U].advance;
        } else {
            w += (int)at->glyphs[0].advance;
        }
    }
    return w;
}

static int ui_text_height(mu_Font font) {
    return ui_font_from_mu(font)->line_height;
}

static SDL_Texture *ui_build_atlas_texture(SDL_Renderer *renderer, const UiFontAtlas *at) {
    if (!renderer || !at || !at->alpha || at->atlas_w <= 0 || at->atlas_h <= 0) {
        return NULL;
    }
    size_t n_px = (size_t)at->atlas_w * (size_t)at->atlas_h;
    uint32_t *rgba = (uint32_t *)malloc(n_px * sizeof(uint32_t));
    if (!rgba) {
        return NULL;
    }
    for (size_t i = 0U; i < n_px; i++) {
        /* SDL_PIXELFORMAT_RGBA32: little-endian 0xAABBGGRR -> white RGB with 8-bit glyph alpha */
        rgba[i] = UINT32_C(0x00FFFFFF) | ((uint32_t)at->alpha[i] << 24);
    }

    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STATIC,
                                         at->atlas_w, at->atlas_h);
    if (tex) {
        (void)SDL_UpdateTexture(tex, NULL, rgba, at->atlas_w * (int)sizeof(uint32_t));
        /* Use linear filtering on 2x HiDPI atlases (padded by 2px per glyph) so
         * fractional scales (1.25x, 1.5x, 1.75x) downsample smoothly without jaggies,
         * while keeping 1x atlases nearest-sampled for exact 1:1 pixel crispness. */
        (void)SDL_SetTextureScaleMode(tex, (at->pixel_scale > 1)
                                               ? SDL_SCALEMODE_LINEAR
                                               : SDL_SCALEMODE_NEAREST);
        (void)SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    }
    free(rgba);
    return tex;
}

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

static const SDL_DialogFileFilter k_scm_filters[2] = {
    { "Scheme Config / Script (*.scm)", "scm" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_rom_filters[2] = {
    { "ROM / Kernel (*.bin, *.dump, *.prom, *.fep, *.flod)", "bin;BIN;dump;prom;fep;flod" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_nvram_filters[2] = {
    { "NVRAM Image (*.nvram, *.bin)", "nvram;bin" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_disk_filters[2] = {
    { "Disk / CD / Tape (*.raw, *.vhd, *.img, *.dsk, *.hda, *.iso, *.cue, *.tap)", "raw;vhd;img;dsk;hda;iso;cue;tap;tpc" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_cd_filters[2] = {
    { "CD-ROM Image (*.iso, *.cue, *.bin, *.img)", "iso;cue;bin;img" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_tape_filters[2] = {
    { "SIMH Tape (*.tap, *.tpc)", "tap;tpc" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_overlay_filters[2] = {
    { "Disk Overlay (*.ovl, *.overlay)", "ovl;overlay" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_snap_filters[2] = {
    { "Snapshot (*.snap)", "snap" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_img_filters[2] = {
    { "Screenshot (*.ppm, *.pbm)", "ppm;pbm" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_y4m_filters[2] = {
    { "YUV4MPEG2 Video (*.y4m)", "y4m" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_ft_vin_filters[2] = {
    { "Video / Image (*.y4m, *.ppm)", "y4m;ppm" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_ppm_filters[2] = {
    { "PPM Image (*.ppm)", "ppm" },
    { "All Files", "*" }
};
static const SDL_DialogFileFilter k_zip_filters[2] = {
    { "Bug Report Archive (*.zip)", "zip" },
    { "All Files", "*" }
};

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

/* Global mutex protecting late file dialog callbacks after destroy */
static EmuMutex g_ui_dlg_mu;
static bool     g_ui_dlg_mu_ready = false;

static void ui_dlg_mu_ensure(void) {
    if (!g_ui_dlg_mu_ready) {
        emu_mutex_init(&g_ui_dlg_mu);
        g_ui_dlg_mu_ready = true;
    }
}

static void wb_lock(UiWorkbench *wb) {
    if (wb && wb->host.lock_state) {
        wb->host.lock_state(wb->host.host_ctx);
    }
}

static void wb_unlock(UiWorkbench *wb) {
    if (wb && wb->host.unlock_state) {
        wb->host.unlock_state(wb->host.host_ctx);
    }
}

static void wb_set_status(UiWorkbench *wb, const char *msg) {
    if (!wb) {
        return;
    }
    snprintf(wb->status_msg, sizeof(wb->status_msg), "%s", msg ? msg : "");
}

static Xl1200Audio *wb_audio(const UiWorkbench *wb) {
    if (!wb) {
        return NULL;
    }
    if (wb->host.audio != NULL) {
        return wb->host.audio;
    }
    if (wb->host.dbg != NULL && wb->host.dbg->audio_host != NULL) {
        return (Xl1200Audio *)wb->host.dbg->audio_host;
    }
    return NULL;
}

static bool wb_is_audio_muted(const UiWorkbench *wb) {
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        return sdl_audio_is_muted(audio);
    }
    return wb ? wb->audio_muted_fallback : false;
}

static uint8_t wb_get_audio_volume(const UiWorkbench *wb) {
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        return sdl_audio_get_volume(audio);
    }
    if (wb && wb->setup_audio_volume >= 0 && wb->setup_audio_volume <= 100) {
        return (uint8_t)wb->setup_audio_volume;
    }
    return XL1200_AUDIO_DEFAULT_VOLUME;
}

static void wb_set_audio_muted(UiWorkbench *wb, bool muted) {
    if (!wb) {
        return;
    }
    wb->audio_muted_fallback = muted;
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        sdl_audio_set_muted(audio, muted);
    }
}

static void wb_set_audio_volume(UiWorkbench *wb, uint8_t vol) {
    if (!wb) {
        return;
    }
    if (vol > 100U) {
        vol = 100U;
    }
    wb->setup_audio_volume = (int)vol;
    if (wb->host.cfg != NULL) {
        wb->host.cfg->audio_volume = (uint32_t)vol;
    }
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        sdl_audio_set_volume(audio, vol);
    }
}

static const char *path_basename(const char *path) {
    if (!path || path[0] == '\0') {
        return "(none)";
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return (base[0] != '\0') ? base : path;
}

static bool parse_mac_str(const char *s, uint8_t out_mac[6]) {
    unsigned b[6];
    if (!s || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
                     &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (b[i] > 0xFFU) {
            return false;
        }
        out_mac[i] = (uint8_t)b[i];
    }
    return true;
}

static bool parse_u32_auto(const char *s, uint32_t *out) {
    if (!s || s[0] == '\0' || !out) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    } else if (s[0] == '#' && (s[1] == 'o' || s[1] == 'O')) {
        base = 8;
        s += 2;
    } else if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) {
        base = 8;
        s += 2;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, base);
    if (!end || end == s) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool str_ends_with_ci(const char *s, const char *suffix) {
    if (!s || !suffix) {
        return false;
    }
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    const char *tail = s + (slen - suflen);
    for (size_t i = 0U; i < suflen; i++) {
        if (tolower((unsigned char)tail[i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static ScsiDeviceKind infer_scsi_kind_for_path(uint8_t tid, const char *path) {
    if (str_ends_with_ci(path, ".iso") || str_ends_with_ci(path, ".cue")) {
        return SCSI_DEV_CDROM;
    }
    if (str_ends_with_ci(path, ".tap") || str_ends_with_ci(path, ".tpc")) {
        return SCSI_DEV_TAPE;
    }
    if (tid == 4U) {
        return SCSI_DEV_CDROM;
    }
    if (tid == 5U) {
        return SCSI_DEV_TAPE;
    }
    return SCSI_DEV_DISK;
}

static void wb_sync_setup_from_cfg(UiWorkbench *wb) {
    if (!wb || !wb->host.cfg) {
        return;
    }
    const EmuMachineConfig *c = wb->host.cfg;
    snprintf(wb->buf_machine_name, sizeof(wb->buf_machine_name), "%s",
             c->name[0] ? c->name : "XL1200");
    snprintf(wb->buf_main_serial, sizeof(wb->buf_main_serial), "%u",
             (unsigned)(c->identity.main_serial ? c->identity.main_serial : 1200U));
    snprintf(wb->buf_main_mfg_days, sizeof(wb->buf_main_mfg_days), "%u",
             (unsigned)(c->identity.main_mfg_days ? c->identity.main_mfg_days : 3650U));
    snprintf(wb->buf_io_serial, sizeof(wb->buf_io_serial), "%u",
             (unsigned)c->identity.io0_serial);
    snprintf(wb->buf_io_part, sizeof(wb->buf_io_part), "%u",
             (unsigned)c->identity.io0_part_number);
    snprintf(wb->buf_main_rev, sizeof(wb->buf_main_rev), "%u", (unsigned)c->identity.io0_mfg_rev);
    snprintf(wb->buf_io_rev, sizeof(wb->buf_io_rev), "%u", (unsigned)c->identity.io0_func_rev);
    snprintf(wb->buf_mem_rev, sizeof(wb->buf_mem_rev), "%u", (unsigned)c->identity.io0_minor_rev);
    snprintf(wb->buf_bp_rev, sizeof(wb->buf_bp_rev), "%u", (unsigned)c->identity.io0_mfg_days);
    wb->chk_sony_monitor = (c->identity.monitor_type == 1U) ? 1 : 0;
    snprintf(wb->buf_mac, sizeof(wb->buf_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             c->identity.mac_addr[0], c->identity.mac_addr[1], c->identity.mac_addr[2],
             c->identity.mac_addr[3], c->identity.mac_addr[4], c->identity.mac_addr[5]);
    snprintf(wb->buf_nvram_path, sizeof(wb->buf_nvram_path), "%s", c->nvram_path);
    snprintf(wb->buf_rom_path, sizeof(wb->buf_rom_path), "%s",
             c->rom_path[0] ? c->rom_path : wb->prefs.default_rom_low);
    snprintf(wb->buf_rom_hi_path, sizeof(wb->buf_rom_hi_path), "%s",
             c->rom_hi_path[0] ? c->rom_hi_path : wb->prefs.default_rom_hi);
    snprintf(wb->buf_kernel_path, sizeof(wb->buf_kernel_path), "%s",
             c->kernel_path[0] ? c->kernel_path : wb->prefs.default_kernel);
    wb->setup_ram_mw = (c->ram_mw >= 1U && c->ram_mw <= IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                           ? (int)c->ram_mw
                           : 8;
    wb->setup_io_boards = (c->io_boards >= 1U && c->io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                              ? (int)c->io_boards
                              : 1;
    wb->chk_realtime_clock = c->realtime_clock ? 1 : 0;
    wb->chk_idle_yield = c->idle_yield ? 1 : 0;
    wb->chk_overscan_trim = c->overscan_trim ? 1 : 0;
    wb->chk_vme_univision = c->vme_univision ? 1 : 0;
    wb->chk_vme_framethrower = c->vme_framethrower ? 1 : 0;
    wb->chk_color_primary = (c->vme_framethrower && c->color_primary) ? 1 : 0;
    wb->setup_ft_boards = (c->framethrower_boards == 1U) ? 1
                          : (c->framethrower_boards == 4U) ? 4 : 0;
    wb->setup_ft_mode = (c->framethrower_mode == (int)FT_MODE_HLE) ? (int)FT_MODE_HLE
                      : (c->framethrower_mode == (int)FT_MODE_LLE) ? (int)FT_MODE_LLE
                                                                   : (int)FT_MODE_AUTO;
    wb->chk_ft_strict = c->framethrower_strict ? 1 : 0;
    wb->chk_ft_fpu = c->framethrower_fpu ? 1 : 0;
    wb->setup_ft_avp_mask = c->framethrower_avp_mask;
    snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "%s", c->framethrower_video_in);
    wb->chk_vme_ivpv = c->vme_ivpv ? 1 : 0;
    wb->chk_vme_ivfb = c->vme_ivfb ? 1 : 0;
    wb->setup_ivfb_heads = (c->ivfb_heads >= 1U && c->ivfb_heads <= 4U) ? (int)c->ivfb_heads : 1;
    snprintf(wb->buf_pv_host_dir, sizeof(wb->buf_pv_host_dir), "%s", c->pv_host_dir);
    snprintf(wb->buf_pv_rpc_socket, sizeof(wb->buf_pv_rpc_socket), "%s", c->pv_rpc_socket);
    wb->chk_audio_enabled = c->audio_enabled ? 1 : 0;
    wb->setup_audio_volume = (c->audio_volume <= 100U)
                                 ? (int)c->audio_volume
                                 : (int)XL1200_AUDIO_DEFAULT_VOLUME;
    wb->chk_rtc_y2k_shift = (c->identity.rtc_offset_sec == XL1200_RTC_Y2K_SHIFT_SEC) ? 1 : 0;
    if (wb->chk_rtc_y2k_shift) {
        wb->chk_rtc_historical = 0;
    }
    if (wb->buf_rtc_year[0] == '\0') {
        snprintf(wb->buf_rtc_year, sizeof(wb->buf_rtc_year), "1993");
    }
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        wb->setup_scsi[i] = c->scsi[i];
        wb->setup_io1_scsi[i] = c->io1_scsi[i];
    }
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
        wb->setup_esdi[i] = c->esdi[i];
        wb->setup_io1_esdi[i] = c->io1_esdi[i];
    }
    wb->setup_staged = true;
}

static void wb_stage_setup_to_cfg(UiWorkbench *wb) {
    if (!wb || !wb->host.cfg) {
        return;
    }
    EmuMachineConfig *c = wb->host.cfg;
    uint32_t v = 0U;
    snprintf(c->name, sizeof(c->name), "%s", wb->buf_machine_name);
    if (parse_u32_auto(wb->buf_main_serial, &v)) {
        c->identity.main_serial = v;
    }
    if (parse_u32_auto(wb->buf_main_mfg_days, &v)) {
        c->identity.main_mfg_days = (uint16_t)v;
    }
    if (parse_u32_auto(wb->buf_io_serial, &v)) {
        c->identity.io0_serial = v;
    }
    if (parse_u32_auto(wb->buf_io_part, &v)) {
        c->identity.io0_part_number = v;
    }
    if (parse_u32_auto(wb->buf_main_rev, &v)) {
        c->identity.io0_mfg_rev = (uint8_t)v;
    }
    if (parse_u32_auto(wb->buf_io_rev, &v)) {
        c->identity.io0_func_rev = (uint8_t)v;
    }
    if (parse_u32_auto(wb->buf_mem_rev, &v)) {
        c->identity.io0_minor_rev = (uint8_t)v;
    }
    if (parse_u32_auto(wb->buf_bp_rev, &v)) {
        c->identity.io0_mfg_days = (uint16_t)v;
    }
    c->identity.monitor_type = wb->chk_sony_monitor ? 1U : 0U;
    uint8_t parsed_mac[6];
    if (parse_mac_str(wb->buf_mac, parsed_mac)) {
        memcpy(c->identity.mac_addr, parsed_mac, 6U);
        c->has_custom_mac = true;
    }
    snprintf(c->nvram_path, sizeof(c->nvram_path), "%s", wb->buf_nvram_path);
    if (wb->chk_rtc_y2k_shift) {
        c->identity.rtc_offset_sec = XL1200_RTC_Y2K_SHIFT_SEC;
        c->identity.update_rtc_offset = true;
    } else if (wb->chk_rtc_historical) {
        uint32_t yr = 1993U;
        if (parse_u32_auto(wb->buf_rtc_year, &yr) && yr >= 1980U && yr <= 2099U) {
            int64_t yy = (int64_t)yr;
            int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
            int64_t yoe = yy - era * 400;
            int64_t doy = (153 * (6 - 3) + 2) / 5 + 15 - 1;
            int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
            int64_t days = era * 146097 + doe - 719468;
            int64_t target_utc = days * 86400 + 12 * 3600;
            c->identity.rtc_offset_sec = target_utc - (int64_t)time(NULL);
            c->identity.update_rtc_offset = true;
        }
    } else if (c->identity.rtc_offset_sec == XL1200_RTC_Y2K_SHIFT_SEC) {
        c->identity.rtc_offset_sec = 0;
        c->identity.update_rtc_offset = true;
    }
    snprintf(c->rom_path, sizeof(c->rom_path), "%s", wb->buf_rom_path);
    snprintf(c->rom_hi_path, sizeof(c->rom_hi_path), "%s", wb->buf_rom_hi_path);
    snprintf(c->kernel_path, sizeof(c->kernel_path), "%s", wb->buf_kernel_path);
    c->ram_mw = (wb->setup_ram_mw >= 1 && wb->setup_ram_mw <= (int)IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                    ? (uint32_t)wb->setup_ram_mw
                    : 8U;
    c->io_boards = (wb->setup_io_boards >= 1 && wb->setup_io_boards <= (int)EMU_MACHINE_MAX_IO_BOARDS)
                       ? (uint32_t)wb->setup_io_boards
                       : 1U;
    c->realtime_clock = (wb->chk_realtime_clock != 0);
    c->clock_pref = c->realtime_clock ? EMU_CLOCK_REALTIME : EMU_CLOCK_DETERMINISTIC;
    c->idle_yield = (wb->chk_idle_yield != 0);
    c->overscan_trim = (wb->chk_overscan_trim != 0);
    c->vme_univision = (wb->chk_vme_univision != 0);
    c->vme_framethrower = (wb->chk_vme_framethrower != 0);
    c->color_primary = (c->vme_framethrower && wb->chk_color_primary != 0);
    c->framethrower_boards = (wb->setup_ft_boards == 1) ? 1U
                             : (wb->setup_ft_boards == 4) ? 4U : 0U;
    c->framethrower_mode = (wb->setup_ft_mode == (int)FT_MODE_HLE) ? (int)FT_MODE_HLE
                         : (wb->setup_ft_mode == (int)FT_MODE_LLE) ? (int)FT_MODE_LLE
                                                                   : (int)FT_MODE_AUTO;
    c->framethrower_strict = (wb->chk_ft_strict != 0);
    c->framethrower_fpu = (wb->chk_ft_fpu != 0);
    c->framethrower_avp_mask = wb->setup_ft_avp_mask;
    snprintf(c->framethrower_video_in, sizeof(c->framethrower_video_in), "%s", wb->buf_ft_video_in);
    if (c->univision_width == 0U) {
        c->univision_width = UNIVISION_DEFAULT_WIDTH;
    }
    if (c->univision_height == 0U) {
        c->univision_height = UNIVISION_DEFAULT_HEIGHT;
    }
    c->vme_ivpv = (wb->chk_vme_ivpv != 0);
    c->vme_ivfb = (wb->chk_vme_ivfb != 0);
    c->ivfb_heads = (wb->setup_ivfb_heads >= 1 && wb->setup_ivfb_heads <= 4)
                        ? (uint32_t)wb->setup_ivfb_heads
                        : 1U;
    snprintf(c->pv_host_dir, sizeof(c->pv_host_dir), "%s", wb->buf_pv_host_dir);
    snprintf(c->pv_rpc_socket, sizeof(c->pv_rpc_socket), "%s", wb->buf_pv_rpc_socket);
    c->audio_enabled = (wb->chk_audio_enabled != 0);
    c->audio_volume = (wb->setup_audio_volume >= 0 && wb->setup_audio_volume <= 100)
                          ? (uint32_t)wb->setup_audio_volume
                          : XL1200_AUDIO_DEFAULT_VOLUME;
    bool any_io1_disk = false;
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        for (uint32_t slot = 0U; slot < 2U; slot++) {
            EmuMachineScsiCfg *src = (slot == 0U) ? &wb->setup_scsi[i] : &wb->setup_io1_scsi[i];
            EmuMachineScsiCfg *dst = (slot == 0U) ? &c->scsi[i] : &c->io1_scsi[i];
            EmuMachineScsiCfg sc = *src;
            if (sc.path[0] == '\0') {
                sc.kind = SCSI_DEV_NONE;
                sc.overlay_enabled = false;
                sc.overlay_path[0] = '\0';
                sc.read_only = false;
            } else if (sc.kind == SCSI_DEV_NONE) {
                sc.kind = infer_scsi_kind_for_path((uint8_t)i, sc.path);
                if (sc.kind == SCSI_DEV_CDROM) {
                    sc.read_only = true;
                    sc.overlay_enabled = false;
                }
            }
            if (sc.kind == SCSI_DEV_CDROM) {
                sc.read_only = true;
                sc.overlay_enabled = false;
                sc.overlay_path[0] = '\0';
            } else if (sc.kind == SCSI_DEV_TAPE) {
                sc.overlay_enabled = false;
                sc.overlay_path[0] = '\0';
            } else if (sc.kind == SCSI_DEV_DISK && sc.overlay_enabled) {
                sc.read_only = false;
            }
            if (slot == 1U && sc.kind != SCSI_DEV_NONE && sc.path[0] != '\0') {
                any_io1_disk = true;
            }
            *dst = sc;
            *src = sc;
        }
    }
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
        for (uint32_t slot = 0U; slot < 2U; slot++) {
            EmuMachineScsiCfg *src = (slot == 0U) ? &wb->setup_esdi[i] : &wb->setup_io1_esdi[i];
            EmuMachineScsiCfg *dst = (slot == 0U) ? &c->esdi[i] : &c->io1_esdi[i];
            EmuMachineScsiCfg ec = *src;
            if (ec.path[0] == '\0') {
                ec.kind = SCSI_DEV_NONE;
                ec.overlay_enabled = false;
                ec.overlay_path[0] = '\0';
                ec.read_only = false;
            } else {
                ec.kind = SCSI_DEV_DISK;
                if (ec.overlay_enabled) {
                    ec.read_only = false;
                }
            }
            if (slot == 1U && ec.kind != SCSI_DEV_NONE && ec.path[0] != '\0') {
                any_io1_disk = true;
            }
            *dst = ec;
            *src = ec;
        }
    }
    if (any_io1_disk && c->io_boards < 2U) {
        c->io_boards = 2U;
        wb->setup_io_boards = 2;
    }
    c->has_machine_def = true;
}

static void wb_sync_net_serial_from_cfg(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb->host.cfg) {
        snprintf(wb->buf_net_cidr, sizeof(wb->buf_net_cidr), "%s",
                 wb->host.cfg->net_cidr[0] ? wb->host.cfg->net_cidr : "10.0.2.0/24");
        snprintf(wb->buf_net_ifname, sizeof(wb->buf_net_ifname), "%s",
                 wb->host.cfg->net_ifname);
        snprintf(wb->buf_net_chaos, sizeof(wb->buf_net_chaos), "%s",
                 wb->host.cfg->net_chaos_addr);
        snprintf(wb->buf_serial_a, sizeof(wb->buf_serial_a), "%s",
                 wb->host.cfg->serial_a[0] ? wb->host.cfg->serial_a : "none");
        snprintf(wb->buf_serial_b, sizeof(wb->buf_serial_b), "%s",
                 wb->host.cfg->serial_b[0] ? wb->host.cfg->serial_b : "none");
        snprintf(wb->buf_serial_console, sizeof(wb->buf_serial_console), "%s",
                 wb->host.cfg->serial_console[0] ? wb->host.cfg->serial_console : "none");
    }
    wb->net_serial_synced = true;
}

static void wb_repl_append(UiWorkbench *wb, const char *text) {
    if (!wb || !text || text[0] == '\0') {
        return;
    }
    size_t cur_len = strlen(wb->repl_log);
    size_t add_len = strlen(text);
    if (cur_len + add_len + 2U >= UI_REPL_LOG_CAP) {
        /* Drop oldest half of transcript */
        size_t cut = cur_len / 2U;
        while (cut < cur_len && wb->repl_log[cut] != '\n') {
            cut++;
        }
        if (cut < cur_len) {
            cut++;
        }
        size_t keep = cur_len - cut;
        memmove(wb->repl_log, wb->repl_log + cut, keep + 1U);
        cur_len = keep;
    }
    if (cur_len + add_len + 1U < UI_REPL_LOG_CAP) {
        memcpy(wb->repl_log + cur_len, text, add_len + 1U);
        cur_len += add_len;
        if (cur_len > 0U && wb->repl_log[cur_len - 1U] != '\n' &&
            cur_len + 1U < UI_REPL_LOG_CAP) {
            wb->repl_log[cur_len++] = '\n';
            wb->repl_log[cur_len] = '\0';
        }
    }
}

/* ========================================================================== *
 * 3. Thread-Safe Native SDL3 File Dialog Dispatch                            *
 * ========================================================================== */

static void SDLCALL ui_sdl_dialog_cb(void *userdata, const char * const *filelist, int filter) {
    (void)filter;
    UiDialogRequest *req = (UiDialogRequest *)userdata;
    if (!req) {
        return;
    }

    emu_mutex_lock(&g_ui_dlg_mu);
    if (req->mb && req->gen == req->mb->active_gen) {
        req->mb->in_flight = false;
        if (filelist && filelist[0] && filelist[0][0] != '\0') {
            req->mb->result_ready = true;
            req->mb->purpose = req->purpose;
            req->mb->target_id = req->target_id;
            snprintf(req->mb->path, sizeof(req->mb->path), "%s", filelist[0]);
        }
    }
    emu_mutex_unlock(&g_ui_dlg_mu);
    free(req);
}

static void ui_launch_dialog_at(UiWorkbench *wb, UiDialogPurpose purpose, uint8_t target_id,
                                bool is_save, const SDL_DialogFileFilter *filters, int nfilters,
                                const char *default_location) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->in_flight) {
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    uint64_t gen = wb->dlg_mb->active_gen;
    wb->dlg_mb->in_flight = true;
    emu_mutex_unlock(&g_ui_dlg_mu);

    UiDialogRequest *req = (UiDialogRequest *)malloc(sizeof(UiDialogRequest));
    if (!req) {
        emu_mutex_lock(&g_ui_dlg_mu);
        if (wb->dlg_mb->active_gen == gen) {
            wb->dlg_mb->in_flight = false;
        }
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    req->mb = wb->dlg_mb;
    req->gen = gen;
    req->purpose = purpose;
    req->target_id = target_id;

    SDL_Window *parent = wb->atlas_renderer ? SDL_GetRenderWindow(wb->atlas_renderer) : NULL;
    if (is_save) {
        SDL_ShowSaveFileDialog(ui_sdl_dialog_cb, req, parent, filters, nfilters, default_location);
    } else {
        SDL_ShowOpenFileDialog(ui_sdl_dialog_cb, req, parent, filters, nfilters, default_location, false);
    }
}

static void ui_launch_dialog(UiWorkbench *wb, UiDialogPurpose purpose, uint8_t target_id,
                             bool is_save, const SDL_DialogFileFilter *filters, int nfilters) {
    ui_launch_dialog_at(wb, purpose, target_id, is_save, filters, nfilters, NULL);
}

static void ui_launch_folder_dialog(UiWorkbench *wb, UiDialogPurpose purpose,
                                    const char *default_location) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->in_flight) {
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    uint64_t gen = wb->dlg_mb->active_gen;
    wb->dlg_mb->in_flight = true;
    emu_mutex_unlock(&g_ui_dlg_mu);

    UiDialogRequest *req = (UiDialogRequest *)malloc(sizeof(UiDialogRequest));
    if (!req) {
        emu_mutex_lock(&g_ui_dlg_mu);
        if (wb->dlg_mb->active_gen == gen) {
            wb->dlg_mb->in_flight = false;
        }
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    req->mb = wb->dlg_mb;
    req->gen = gen;
    req->purpose = purpose;
    req->target_id = 0U;

    SDL_Window *parent = wb->atlas_renderer ? SDL_GetRenderWindow(wb->atlas_renderer) : NULL;
    SDL_ShowOpenFolderDialog(ui_sdl_dialog_cb, req, parent, default_location, false);
}

static void ui_launch_bug_report_dialog(UiWorkbench *wb) {
    char def_name[128];
    ivory_bug_report_default_filename(def_name, sizeof(def_name));
    ui_launch_dialog_at(wb, DLG_SAVE_BUG_REPORT, 0U, true, k_zip_filters, 2, def_name);
}

static void ui_video_default_filename(char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    time_t now = time(NULL);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
#ifdef _WIN32
    if (gmtime_s(&tm_utc, &now) != 0) {
        snprintf(out, cap, "ivory-video.y4m");
        return;
    }
#else
    if (gmtime_r(&now, &tm_utc) == NULL) {
        snprintf(out, cap, "ivory-video.y4m");
        return;
    }
#endif
    snprintf(out, cap, "ivory-video-%04d%02d%02d-%02d%02d%02d.y4m",
             tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
             tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
}

static void ui_video_format_y4m_path(const char *in_path, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if (!in_path || in_path[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (str_ends_with_ci(in_path, ".y4m")) {
        snprintf(out, cap, "%.*s", (int)(cap - 1U), in_path);
    } else {
        size_t max_base = (cap > 5U) ? (cap - 5U) : 0U;
        snprintf(out, cap, "%.*s.y4m", (int)max_base, in_path);
    }
}

static uint32_t ui_video_parse_fps(UiWorkbench *wb) {
    uint32_t v = (wb->video_fps >= 1 && wb->video_fps <= 60) ? (uint32_t)wb->video_fps : 15U;
    uint32_t parsed = 0U;
    if (parse_u32_auto(wb->buf_video_fps, &parsed) && parsed > 0U) {
        v = parsed;
    }
    if (v < 1U) {
        v = 1U;
    } else if (v > 60U) {
        v = 60U;
    }
    wb->video_fps = (int)v;
    snprintf(wb->buf_video_fps, sizeof(wb->buf_video_fps), "%u", (unsigned)v);
    return v;
}

static void ui_launch_video_save_dialog(UiWorkbench *wb, bool start_immediately) {
    char def_name[512];
    if (wb->buf_video_path[0] != '\0') {
        ui_video_format_y4m_path(wb->buf_video_path, def_name, sizeof(def_name));
    } else {
        ui_video_default_filename(def_name, sizeof(def_name));
    }
    ui_launch_dialog_at(wb, start_immediately ? DLG_START_VIDEO_REC : DLG_BROWSE_VIDEO_REC,
                        0U, true, k_y4m_filters, 2, def_name);
}

static void ui_video_stop_recording(UiWorkbench *wb) {
    if (!wb || !wb->host.dbg) {
        return;
    }
    char err[256] = "";
    uint64_t frames = 0U;
    bool ok = true;
    if (wb->host.toggle_video_rec) {
        ok = wb->host.toggle_video_rec(wb->host.host_ctx, NULL, (uint32_t)wb->video_fps,
                                       err, sizeof(err));
        wb_lock(wb);
        frames = wb->host.dbg->video_rec.frames_written;
        wb_unlock(wb);
    } else {
        wb_lock(wb);
        video_rec_stop(&wb->host.dbg->video_rec, wb->host.con, wb->host.mem);
        frames = wb->host.dbg->video_rec.frames_written;
        wb_unlock(wb);
    }
    if (ok) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Video recording stopped (%" PRIu64 " frames)", frames);
        wb_set_status(wb, msg);
    } else {
        wb_set_status(wb, err[0] ? err : "Failed to stop video recording");
    }
}

static void ui_video_start_recording(UiWorkbench *wb, const char *raw_path) {
    if (!wb || !raw_path || raw_path[0] == '\0') {
        return;
    }
    char y4m_path[512];
    ui_video_format_y4m_path(raw_path, y4m_path, sizeof(y4m_path));
    snprintf(wb->buf_video_path, sizeof(wb->buf_video_path), "%s", y4m_path);
    uint32_t fps = ui_video_parse_fps(wb);

    char err[256] = "";
    bool ok = false;
    if (wb->host.dbg) {
        wb_lock(wb);
        wb->host.dbg->video_rec.record_audio = (wb->chk_video_rec_audio != 0);
        wb->host.dbg->video_rec.target_head = (uint32_t)(wb->video_target_head > 0 ? wb->video_target_head : 0);
        if (wb_audio(wb) != NULL) {
            wb->host.dbg->video_rec.audio_host = wb_audio(wb);
        }
        wb_unlock(wb);
    }
    if (wb->host.toggle_video_rec) {
        ok = wb->host.toggle_video_rec(wb->host.host_ctx, y4m_path, fps, err, sizeof(err));
    } else if (wb->host.dbg && wb->host.con && wb->host.mem) {
        wb_lock(wb);
        uint32_t clk_us = wb->host.cpu ? wb->host.cpu->microsecond_clock : 0U;
        IvoryStatus st = video_rec_start(&wb->host.dbg->video_rec, y4m_path, fps,
                                         wb->host.con, wb->host.mem, clk_us);
        wb_unlock(wb);
        ok = (st == IVORY_OK);
        if (!ok) {
            snprintf(err, sizeof(err), "%s", debug_ctl_status_name(st));
        }
    } else {
        snprintf(err, sizeof(err), "Video recorder unavailable");
    }

    if (ok) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Recording: %.180s (%u fps)",
                 path_basename(y4m_path), (unsigned)fps);
        wb_set_status(wb, msg);
    } else {
        wb_set_status(wb, err[0] ? err : "Video rec start failed");
    }
}

static void ui_attach_media_target(UiWorkbench *wb, uint8_t tid, ScsiDeviceKind kind,
                                   const char *path, bool ro) {
    if (!wb || !path || path[0] == '\0' || tid >= WD33C93_MAX_TARGETS) {
        return;
    }
    const IvoryCoreApi *api = (wb->host.core_loader) ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board) {
        wb_set_status(wb, "ERR: core API unavailable");
        return;
    }

    IvoryStatus st = IVORY_ERR_IO;
    wb_lock(wb);
    if (kind == SCSI_DEV_CDROM) {
        st = api->scsi_wd33c93_attach_cdrom(&wb->host.board->scsi, tid, path);
    } else if (kind == SCSI_DEV_TAPE) {
        st = api->scsi_wd33c93_attach_tape(&wb->host.board->scsi, tid, path, ro);
    } else {
        st = api->scsi_wd33c93_attach_disk(&wb->host.board->scsi, tid, path, ro);
    }
    if (st == IVORY_OK) {
        if (wb->host.dbg) {
            snprintf(wb->host.dbg->scsi_base_paths[tid],
                     sizeof(wb->host.dbg->scsi_base_paths[tid]), "%s", path);
            wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
        }
        if (wb->host.cfg && tid < EMU_MACHINE_MAX_SCSI) {
            wb->host.cfg->scsi[tid].kind = kind;
            snprintf(wb->host.cfg->scsi[tid].path,
                     sizeof(wb->host.cfg->scsi[tid].path), "%s", path);
            wb->host.cfg->scsi[tid].read_only = ro;
            wb->host.cfg->scsi[tid].overlay_enabled = false;
            wb->host.cfg->scsi[tid].overlay_path[0] = '\0';
            wb->setup_scsi[tid] = wb->host.cfg->scsi[tid];
        }
        if (wb->host.con && (kind == SCSI_DEV_CDROM || kind == SCSI_DEV_TAPE)) {
            sdl_console_set_media_label(wb->host.con, tid, path);
        }
    }
    wb_unlock(wb);

    if (st == IVORY_OK) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Attached target %u: %s", (unsigned)tid, path_basename(path));
        wb_set_status(wb, msg);
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "ERR attaching target %u: %s",
                 (unsigned)tid, debug_ctl_status_name(st));
        wb_set_status(wb, msg);
    }
}

static void ui_detach_media_target(UiWorkbench *wb, uint8_t tid) {
    const IvoryCoreApi *api = (wb && wb->host.core_loader) ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board || tid >= WD33C93_MAX_TARGETS) {
        return;
    }
    wb_lock(wb);
    api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
    if (wb->host.dbg) {
        wb->host.dbg->scsi_base_paths[tid][0] = '\0';
        wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
    }
    if (wb->host.cfg && tid < EMU_MACHINE_MAX_SCSI) {
        wb->host.cfg->scsi[tid].kind = SCSI_DEV_NONE;
        wb->host.cfg->scsi[tid].path[0] = '\0';
        wb->host.cfg->scsi[tid].overlay_enabled = false;
        wb->host.cfg->scsi[tid].overlay_path[0] = '\0';
        wb->host.cfg->scsi[tid].read_only = false;
        wb->setup_scsi[tid] = wb->host.cfg->scsi[tid];
    }
    if (wb->host.con) {
        sdl_console_set_media_label(wb->host.con, tid, NULL);
    }
    wb_unlock(wb);
    char msg[128];
    snprintf(msg, sizeof(msg), "Detached SCSI target %u", (unsigned)tid);
    wb_set_status(wb, msg);
}

static void ui_apply_setup_scsi_live(UiWorkbench *wb) {
    if (!wb || !wb->host.cfg) {
        return;
    }
    wb_stage_setup_to_cfg(wb);
    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board) {
        wb_set_status(wb, "Staged SCSI config (will apply on Power On)");
        return;
    }

    char first_err[256] = "";
    wb_lock(wb);
    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        const EmuMachineScsiCfg *sc = &wb->host.cfg->scsi[tid];
        const ScsiDiskTarget *live = &wb->host.board->scsi.targets[tid];
        const char *live_base = wb->host.dbg ? wb->host.dbg->scsi_base_paths[tid] : "";
        const char *live_ovl = wb->host.dbg ? wb->host.dbg->scsi_overlay_paths[tid] : "";

        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            if (live->attached) {
                api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
            }
            if (wb->host.dbg) {
                wb->host.dbg->scsi_base_paths[tid][0] = '\0';
                wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid, NULL);
            }
            continue;
        }

        bool unchanged = live->attached &&
                         live->kind == sc->kind &&
                         live->read_only == sc->read_only &&
                         live->overlay_enabled == sc->overlay_enabled &&
                         strcmp(live_base, sc->path) == 0 &&
                         (!sc->overlay_enabled || strcmp(live_ovl, sc->overlay_path) == 0);
        if (unchanged) {
            continue;
        }

        if (live->attached) {
            api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
        }
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                st = api->scsi_wd33c93_attach_disk_overlay(&wb->host.board->scsi, tid, sc->path, ovl);
            } else {
                st = api->scsi_wd33c93_attach_disk(&wb->host.board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            st = api->scsi_wd33c93_attach_cdrom(&wb->host.board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            st = api->scsi_wd33c93_attach_tape(&wb->host.board->scsi, tid, sc->path, sc->read_only);
        }

        if (st == IVORY_OK) {
            if (wb->host.dbg) {
                snprintf(wb->host.dbg->scsi_base_paths[tid],
                         sizeof(wb->host.dbg->scsi_base_paths[tid]), "%s", sc->path);
                if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
                    snprintf(wb->host.dbg->scsi_overlay_paths[tid],
                             sizeof(wb->host.dbg->scsi_overlay_paths[tid]), "%s", sc->overlay_path);
                } else {
                    wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
                }
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid,
                    (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) ? sc->path : NULL);
            }
        } else {
            if (wb->host.dbg) {
                wb->host.dbg->scsi_base_paths[tid][0] = '\0';
                wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid, NULL);
            }
            if (first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "SCSI ID %u: %s",
                         (unsigned)tid, debug_ctl_status_name(st));
            }
        }
    }
    /* Apply IO0 ESDI drives 1..7 live */
    if (api->merlin_esdi_attach_disk && api->merlin_esdi_detach_disk) {
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &wb->host.cfg->esdi[i];
            uint8_t did = (uint8_t)(i + 1U);
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                api->merlin_esdi_detach_disk(wb->host.board, 0U, did);
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = ec->overlay_path[0] ? ec->overlay_path : NULL;
                st = api->merlin_esdi_attach_disk_overlay(wb->host.board, 0U, 0U, did,
                                                          ec->path, ovl);
            } else {
                st = api->merlin_esdi_attach_disk(wb->host.board, 0U, 0U, did,
                                                  ec->path, ec->read_only);
            }
            if (st != IVORY_OK && first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "IO0 ESDI %u: %s",
                         (unsigned)did, debug_ctl_status_name(st));
            }
        }
    }
    /* Apply IO1 SCSI & IO1 ESDI when I/O Boards >= 2 */
    if (wb->host.cfg->io_boards >= 2U && api->merlin_io_enable_slot) {
        (void)api->merlin_io_enable_slot(wb->host.board, 1U, true);
        for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
            const EmuMachineScsiCfg *sc = &wb->host.cfg->io1_scsi[tid];
            if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (sc->kind == SCSI_DEV_DISK) {
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = sc->overlay_path[0] ? sc->overlay_path : NULL;
                    st = api->merlin_io_attach_scsi_disk_overlay(wb->host.board, 1U, tid,
                                                                 sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    st = api->merlin_io_attach_scsi_disk(wb->host.board, 1U, tid,
                                                         sc->path, sc->read_only);
                }
            } else if (sc->kind == SCSI_DEV_CDROM && api->merlin_io_attach_scsi_cdrom) {
                st = api->merlin_io_attach_scsi_cdrom(wb->host.board, 1U, tid, sc->path);
            } else if (sc->kind == SCSI_DEV_TAPE && api->merlin_io_attach_scsi_tape) {
                st = api->merlin_io_attach_scsi_tape(wb->host.board, 1U, tid,
                                                     sc->path, sc->read_only);
            }
            if (st != IVORY_OK && first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "IO1 SCSI %u: %s",
                         (unsigned)tid, debug_ctl_status_name(st));
            }
        }
        if (api->merlin_esdi_attach_disk && api->merlin_esdi_detach_disk) {
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &wb->host.cfg->io1_esdi[i];
                uint8_t did = (uint8_t)(i + 1U);
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    api->merlin_esdi_detach_disk(wb->host.board, 1U, did);
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = ec->overlay_path[0] ? ec->overlay_path : NULL;
                    st = api->merlin_esdi_attach_disk_overlay(wb->host.board, 1U, 0U, did,
                                                              ec->path, ovl);
                } else {
                    st = api->merlin_esdi_attach_disk(wb->host.board, 1U, 0U, did,
                                                      ec->path, ec->read_only);
                }
                if (st != IVORY_OK && first_err[0] == '\0') {
                    snprintf(first_err, sizeof(first_err), "IO1 ESDI %u: %s",
                             (unsigned)did, debug_ctl_status_name(st));
                }
            }
        }
    }
    wb_unlock(wb);

    wb->confirm_commit_tid = -1;
    wb->confirm_reset_tid = -1;
    wb_set_status(wb, first_err[0] ? first_err : "Applied disk assignments (SCSI & ESDI)");
}

static void wb_emit_slb_cb(void *ctx, uint16_t slb_packet) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb) {
        return;
    }
    if (wb->host.emit_slb_packet) {
        wb->host.emit_slb_packet(wb->host.host_ctx, slb_packet);
        return;
    }
    if (wb->host.board && wb->host.core_loader && wb->host.core_loader->api) {
        wb_lock(wb);
        wb->host.core_loader->api->console_hw_push_key(&wb->host.board->console, slb_packet);
        wb->host.board->dma_service_pending |= 0x01U;
        wb_unlock(wb);
        if (wb->host.request_wake) {
            wb->host.request_wake(wb->host.host_ctx);
        }
    }
}

static bool wb_powered_off(const UiWorkbench *wb);

static void wb_start_clipboard_typing(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb_powered_off(wb)) {
        wb_set_status(wb, "Cannot type clipboard: machine is powered off");
        return;
    }
    if (wb->host.dbg && wb->host.dbg->paused) {
        wb_set_status(wb, "Cannot type clipboard: machine is paused");
        return;
    }
    char clip[4096];
    size_t clip_len = 0U;
    if (!sdl_console_clipboard_get(clip, sizeof(clip), &clip_len) || clip_len == 0U) {
        wb_set_status(wb, "Host clipboard is empty");
        return;
    }
    uint32_t delay_ms = (wb->prefs.clipboard_delay_ms >= 5U && wb->prefs.clipboard_delay_ms <= 500U)
                            ? wb->prefs.clipboard_delay_ms
                            : UI_CLIPBOARD_DEFAULT_DELAY_MS;
    size_t queued = ui_clipboard_typer_start(&wb->clip_typer, clip, clip_len, delay_ms);
    if (queued == 0U) {
        wb_set_status(wb, "Clipboard contains no typeable ASCII characters");
    } else {
        char msg[128];
        snprintf(msg, sizeof(msg), "Typing clipboard (%zu events)...", queued);
        wb_set_status(wb, msg);
    }
}

static bool wb_open_machine_config(UiWorkbench *wb, const char *path) {
    if (!wb || !path || path[0] == '\0') {
        return false;
    }
    char err[256] = "";
    EmuScriptCtx *sc = (wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
    if (sc && emu_script_eval_file(sc, path, err, sizeof(err))) {
        if (wb->host.active_config_path && wb->host.active_config_path_cap > 0U) {
            snprintf(wb->host.active_config_path, wb->host.active_config_path_cap, "%s", path);
        }
        if (wb->host.unconfigured) {
            *wb->host.unconfigured = false;
        }
        wb_sync_setup_from_cfg(wb);
        wb_sync_net_serial_from_cfg(wb);
        const char *mname = (wb->host.cfg && wb->host.cfg->name[0]) ? wb->host.cfg->name : NULL;
        ui_prefs_add_recent(&wb->prefs, path, mname);
        (void)ui_prefs_save(&wb->prefs, NULL);
        char msg[256];
        snprintf(msg, sizeof(msg), "Loaded config: %.200s", path_basename(path));
        wb_set_status(wb, msg);
        return true;
    }
    wb_set_status(wb, err[0] ? err : "Failed to load .scm");
    return false;
}

static void ui_drain_dialog_result(UiWorkbench *wb) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    UiDialogPurpose purpose = DLG_NONE;
    uint8_t tid = 0U;
    char path[1024];
    bool ready = false;

    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->result_ready) {
        ready = true;
        purpose = wb->dlg_mb->purpose;
        tid = wb->dlg_mb->target_id;
        snprintf(path, sizeof(path), "%s", wb->dlg_mb->path);
        wb->dlg_mb->result_ready = false;
        wb->dlg_mb->purpose = DLG_NONE;
        wb->dlg_mb->path[0] = '\0';
    }
    emu_mutex_unlock(&g_ui_dlg_mu);

    if (!ready) {
        return;
    }

    char err[256] = "";
    switch (purpose) {
    case DLG_OPEN_CONFIG: {
        (void)wb_open_machine_config(wb, path);
        break;
    }
    case DLG_SAVE_CONFIG_AS:
        wb_stage_setup_to_cfg(wb);
        if (wb->host.cfg && emu_script_save_machine_config(wb->host.cfg, path, err, sizeof(err))) {
            if (wb->host.active_config_path && wb->host.active_config_path_cap > 0U) {
                snprintf(wb->host.active_config_path, wb->host.active_config_path_cap, "%s", path);
            }
            ui_prefs_add_recent(&wb->prefs, path,
                                wb->host.cfg->name[0] ? wb->host.cfg->name : NULL);
            (void)ui_prefs_save(&wb->prefs, NULL);
            wb_set_status(wb, "Saved machine config");
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to save config");
        }
        break;

    case DLG_BROWSE_ROM: {
        snprintf(wb->buf_rom_path, sizeof(wb->buf_rom_path), "%.511s", path);
        /* Picking the 115988 low chip auto-fills its 115989 sibling. */
        char hi[512];
        if (ifep_guess_rom_hi_path(wb->buf_rom_path, hi, sizeof(hi))) {
            snprintf(wb->buf_rom_hi_path, sizeof(wb->buf_rom_hi_path), "%.511s", hi);
        } else {
            wb->buf_rom_hi_path[0] = '\0';
        }
        break;
    }
    case DLG_BROWSE_ROM_HI:
        snprintf(wb->buf_rom_hi_path, sizeof(wb->buf_rom_hi_path), "%.511s", path);
        break;
    case DLG_BROWSE_KERNEL:
        snprintf(wb->buf_kernel_path, sizeof(wb->buf_kernel_path), "%.511s", path);
        break;
    case DLG_BROWSE_NVRAM:
        snprintf(wb->buf_nvram_path, sizeof(wb->buf_nvram_path), "%.511s", path);
        break;
    case DLG_SETUP_SCSI_PATH: {
        uint8_t bus = (uint8_t)((tid >> 4) & 0x03U);
        uint8_t idx = (uint8_t)(tid & 0x0FU);
        EmuMachineScsiCfg *arr = (bus == 0U) ? wb->setup_scsi
                               : (bus == 1U) ? wb->setup_esdi
                               : (bus == 2U) ? wb->setup_io1_scsi
                                             : wb->setup_io1_esdi;
        uint8_t lim = (bus == 1U || bus == 3U) ? (uint8_t)EMU_MACHINE_MAX_ESDI
                                               : (uint8_t)EMU_MACHINE_MAX_SCSI;
        if (idx < lim) {
            EmuMachineScsiCfg *sc = &arr[idx];
            snprintf(sc->path, sizeof(sc->path), "%.511s", path);
            if (bus == 1U || bus == 3U) {
                sc->kind = SCSI_DEV_DISK;
            } else if (sc->kind == SCSI_DEV_NONE) {
                sc->kind = infer_scsi_kind_for_path(idx, sc->path);
                if (sc->kind == SCSI_DEV_CDROM) {
                    sc->read_only = true;
                    sc->overlay_enabled = false;
                }
            }
            if ((bus == 2U || bus == 3U) && wb->setup_io_boards < 2) {
                wb->setup_io_boards = 2;
            }
        }
        break;
    }
    case DLG_SETUP_SCSI_OVERLAY: {
        uint8_t bus = (uint8_t)((tid >> 4) & 0x03U);
        uint8_t idx = (uint8_t)(tid & 0x0FU);
        EmuMachineScsiCfg *arr = (bus == 0U) ? wb->setup_scsi
                               : (bus == 1U) ? wb->setup_esdi
                               : (bus == 2U) ? wb->setup_io1_scsi
                                             : wb->setup_io1_esdi;
        uint8_t lim = (bus == 1U || bus == 3U) ? (uint8_t)EMU_MACHINE_MAX_ESDI
                                               : (uint8_t)EMU_MACHINE_MAX_SCSI;
        if (idx < lim) {
            EmuMachineScsiCfg *sc = &arr[idx];
            snprintf(sc->overlay_path, sizeof(sc->overlay_path), "%.511s", path);
            sc->overlay_enabled = true;
            sc->read_only = false;
        }
        break;
    }

    case DLG_ATTACH_DISK:
        ui_attach_media_target(wb, tid, SCSI_DEV_DISK, path, false);
        break;
    case DLG_ATTACH_CDROM:
        ui_attach_media_target(wb, tid, SCSI_DEV_CDROM, path, true);
        break;
    case DLG_ATTACH_TAPE_RW:
        ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, false);
        break;
    case DLG_ATTACH_TAPE_RO:
        ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, true);
        break;
    case DLG_CREATE_TAPE:
        if (fep_tools_create_tape(path, err, sizeof(err)) == IVORY_OK) {
            ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, false);
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create tape");
        }
        break;
    case DLG_CREATE_FEPFS: {
        uint32_t mb = 256U;
        (void)parse_u32_auto(wb->buf_create_mb, &mb);
        if (mb < 8U) {
            mb = 256U;
        }
        if (fep_tools_create_fepfs(path, (uint64_t)mb, err, sizeof(err)) == IVORY_OK) {
            wb_set_status(wb, "Created FEPFS disk image");
            if (wb->chk_attach_t0) {
                EmuMachineScsiCfg *sc0 = &wb->setup_scsi[0];
                sc0->kind = SCSI_DEV_DISK;
                snprintf(sc0->path, sizeof(sc0->path), "%.511s", path);
                sc0->read_only = false;
                sc0->overlay_enabled = false;
                sc0->overlay_path[0] = '\0';
                if (wb->host.cfg) {
                    wb->host.cfg->scsi[0] = *sc0;
                }
                if (wb->host.core_loader && wb->host.core_loader->api && wb->host.board) {
                    ui_attach_media_target(wb, 0U, SCSI_DEV_DISK, path, false);
                }
            }
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create FEPFS disk");
        }
        break;
    }
    case DLG_CREATE_BLANK: {
        uint32_t mb = 256U;
        (void)parse_u32_auto(wb->buf_create_mb, &mb);
        if (mb < 1U) {
            mb = 256U;
        }
        if (fep_tools_create_blank(path, (uint64_t)mb, err, sizeof(err)) == IVORY_OK) {
            wb_set_status(wb, "Created blank raw disk image");
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create blank disk");
        }
        break;
    }
    case DLG_CONVERT_SRC:
        snprintf(wb->buf_convert_src, sizeof(wb->buf_convert_src), "%.511s", path);
        ui_launch_dialog(wb, DLG_CONVERT_DST, 0U, true, k_disk_filters, 2);
        break;
    case DLG_CONVERT_DST: {
        memset(&wb->convert_res, 0, sizeof(wb->convert_res));
        if (fep_tools_convert_macivory_ex(wb->buf_convert_src, path, NULL,
                                          &wb->convert_res, err, sizeof(err)) == IVORY_OK) {
            if (wb->convert_res.count > 1U) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Converted %zu MacIvory FEP volumes (%s, ...)",
                         wb->convert_res.count,
                         path_basename(wb->convert_res.paths[0]));
                wb_set_status(wb, msg);
            } else {
                char msg[256];
                snprintf(msg, sizeof(msg), "Converted MacIvory image -> %.180s",
                         path_basename(wb->convert_res.count ? wb->convert_res.paths[0] : path));
                wb_set_status(wb, msg);
            }
        } else {
            wb_set_status(wb, err[0] ? err : "MacIvory conversion failed");
        }
        break;
    }
    case DLG_INSPECT_IMG:
        memset(&wb->probe_info, 0, sizeof(wb->probe_info));
        wb->probe_mac_vol_count = 0U;
        if (fep_tools_probe(path, &wb->probe_info, err, sizeof(err)) == IVORY_OK) {
            wb->has_probe_info = true;
            snprintf(wb->probe_path, sizeof(wb->probe_path), "%.511s", path);
            if (wb->probe_info.format == FEP_IMG_MACIVORY_APM ||
                wb->probe_info.format == FEP_IMG_MACIVORY_HFS) {
                char verr[128] = "";
                (void)fep_tools_list_macivory_volumes(path, wb->probe_mac_vols, 32U,
                                                      &wb->probe_mac_vol_count,
                                                      verr, sizeof(verr));
            }
            wb_set_status(wb, "Inspected image");
        } else {
            wb->has_probe_info = false;
            wb_set_status(wb, err[0] ? err : "Probe failed");
        }
        break;
    case DLG_LOAD_SCRIPT: {
        EmuScriptCtx *sc = (wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
        if (sc && emu_script_eval_file(sc, path, err, sizeof(err))) {
            wb_set_status(wb, "Loaded script .scm");
        } else {
            wb_set_status(wb, err[0] ? err : "Script load failed");
        }
        break;
    }
    case DLG_SAVE_SNAP:
        if (wb->host.save_snapshot) {
            if (wb->host.save_snapshot(wb->host.host_ctx, path, err, sizeof(err))) {
                wb_set_status(wb, "Snapshot saved");
            } else {
                wb_set_status(wb, err[0] ? err : "Snapshot save failed");
            }
        } else if (wb->host.cpu && wb->host.board && wb->host.mem) {
            const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
            wb_lock(wb);
            IvoryStatus st = ivory_snap_save_file(path, wb->host.cpu, wb->host.mem,
                                                  wb->host.board, wb->host.ckpts, api);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Snapshot saved" : "Snapshot save failed");
        }
        break;
    case DLG_LOAD_SNAP:
        if (wb->host.load_snapshot) {
            if (wb->host.load_snapshot(wb->host.host_ctx, path, err, sizeof(err))) {
                wb_set_status(wb, "Snapshot loaded");
            } else {
                wb_set_status(wb, err[0] ? err : "Snapshot load failed");
            }
        } else if (wb->host.cpu && wb->host.board && wb->host.mem) {
            const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
            wb_lock(wb);
            IvoryStatus st = ivory_snap_load_file(path, wb->host.cpu, wb->host.mem,
                                                  wb->host.board, wb->host.ckpts, api);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Snapshot loaded" : "Snapshot load failed");
        }
        break;
    case DLG_SAVE_SCREENSHOT:
        if (wb->host.take_screenshot) {
            if (wb->host.take_screenshot(wb->host.host_ctx, path, true, err, sizeof(err))) {
                wb_set_status(wb, "Screenshot saved");
            } else {
                wb_set_status(wb, err[0] ? err : "Screenshot failed");
            }
        } else if (wb->host.con && wb->host.mem) {
            wb_lock(wb);
            IvoryStatus st = debug_ctl_dump_panel_ppm(path, wb->host.con, wb->host.mem, false);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Screenshot saved" : "Screenshot failed");
        }
        break;
    case DLG_BROWSE_VIDEO_REC: {
        char y4m_path[512];
        ui_video_format_y4m_path(path, y4m_path, sizeof(y4m_path));
        snprintf(wb->buf_video_path, sizeof(wb->buf_video_path), "%s", y4m_path);
        char msg[256];
        snprintf(msg, sizeof(msg), "Video output: %.200s", path_basename(y4m_path));
        wb_set_status(wb, msg);
        break;
    }
    case DLG_START_VIDEO_REC:
        ui_video_start_recording(wb, path);
        break;
    case DLG_SAVE_BUG_REPORT: {
        char zip_path[1040];
        if (str_ends_with_ci(path, ".zip")) {
            snprintf(zip_path, sizeof(zip_path), "%s", path);
        } else {
            snprintf(zip_path, sizeof(zip_path), "%.1024s.zip", path);
        }
        if (ui_workbench_save_bug_report(wb, zip_path, err, sizeof(err))) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Saved bug dump: %.200s", path_basename(zip_path));
            wb_set_status(wb, msg);
        } else {
            wb_set_status(wb, err[0] ? err : "Bug dump failed");
        }
        break;
    }
    case DLG_WIZ_PARENT_DIR:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_PARENT_DIR, path);
        break;
    case DLG_WIZ_EXISTING_DISK:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_EXISTING_DISK, path);
        break;
    case DLG_WIZ_ROM_LOW:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_ROM_LOW, path);
        break;
    case DLG_WIZ_ROM_HI:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_ROM_HI, path);
        break;
    case DLG_WIZ_KERNEL:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_KERNEL, path);
        break;
    case DLG_FT_VIDEO_IN_FILE:
        if (wb->host.reconfigure_ft_video_in) {
            if (wb->host.reconfigure_ft_video_in(wb->host.host_ctx, path, err, sizeof(err))) {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "Video-in: %.140s", path_basename(path));
                wb->ft_panel.status_is_error = false;
                wb_set_status(wb, wb->ft_panel.status_msg);
            } else {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "%.159s", err[0] ? err : "Video-in open failed");
                wb->ft_panel.status_is_error = true;
                wb_set_status(wb, wb->ft_panel.status_msg);
            }
        }
        break;
    case DLG_FT_VIDEO_OUT_FILE: {
        char y4m_path[512];
        ui_video_format_y4m_path(path, y4m_path, sizeof(y4m_path));
        snprintf(wb->ft_panel.vout_spec_buf, sizeof(wb->ft_panel.vout_spec_buf),
                 "%.255s", y4m_path);
        if (wb->host.reconfigure_ft_video_out) {
            if (wb->host.reconfigure_ft_video_out(wb->host.host_ctx, y4m_path, err, sizeof(err))) {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "Video-out: %.140s", path_basename(y4m_path));
                wb->ft_panel.status_is_error = false;
                wb_set_status(wb, wb->ft_panel.status_msg);
            } else {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "%.159s", err[0] ? err : "Video-out start failed");
                wb->ft_panel.status_is_error = true;
                wb_set_status(wb, wb->ft_panel.status_msg);
            }
        }
        break;
    }
    case DLG_FT_COLOR_SCREENSHOT: {
        char ppm_path[1040];
        if (str_ends_with_ci(path, ".ppm")) {
            snprintf(ppm_path, sizeof(ppm_path), "%s", path);
        } else {
            snprintf(ppm_path, sizeof(ppm_path), "%.1024s.ppm", path);
        }
        if (wb->host.save_color_screenshot) {
            if (wb->host.save_color_screenshot(wb->host.host_ctx, ppm_path, err, sizeof(err))) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Color screenshot: %.200s", path_basename(ppm_path));
                wb_set_status(wb, msg);
            } else {
                wb_set_status(wb, err[0] ? err : "Color screenshot failed");
            }
        }
        break;
    }
    default:
        break;
    }
}

/* ========================================================================== *
 * 4. microui Rendering into SDL3 SDL_Renderer                                *
 * ========================================================================== */

static void ui_apply_dark_theme(UiWorkbench *wb);

static int ui_btn_w(const mu_Context *ctx, const char *label, int min_w) {
    int w = ui_text_width(ctx->style->font, label, -1) + 18;
    return (w > min_w) ? w : min_w;
}

static float ui_snap_phys(float logical_coord, float scale) {
    if (scale <= 0.0f) {
        return logical_coord;
    }
    float p = logical_coord * scale;
    int pi = (p >= 0.0f) ? (int)(p + 0.5f) : (int)(p - 0.5f);
    return (float)pi / scale;
}

static void ui_flush_mu_commands(UiWorkbench *wb, SDL_Renderer *r) {
    if (!wb || !r) {
        return;
    }
    if (wb->atlas_renderer != r) {
        for (int i = 0; i < 4; i++) {
            if (wb->atlas_tex[i]) {
                SDL_DestroyTexture(wb->atlas_tex[i]);
                wb->atlas_tex[i] = NULL;
            }
        }
        wb->atlas_renderer = r;
        wb->atlas_tex[0] = ui_build_atlas_texture(r, &k_ui_font_normal_atlas);
        wb->atlas_tex[1] = ui_build_atlas_texture(r, &k_ui_font_large_atlas);
        wb->atlas_tex[2] = ui_build_atlas_texture(r, &k_ui_font_normal_2x_atlas);
        wb->atlas_tex[3] = ui_build_atlas_texture(r, &k_ui_font_large_2x_atlas);
    }

    float sx = 1.0f;
    float sy = 1.0f;
    (void)SDL_GetRenderScale(r, &sx, &sy);
    bool use_2x = (sx > 1.05f || sy > 1.05f);

    int font_idx = wb->large_font ? 1 : 0;
    const UiFontAtlas *at = wb->large_font
                                ? (use_2x ? &k_ui_font_large_2x_atlas : &k_ui_font_large_atlas)
                                : (use_2x ? &k_ui_font_normal_2x_atlas : &k_ui_font_normal_atlas);
    SDL_Texture *tex = wb->atlas_tex[font_idx + (use_2x ? 2 : 0)];
    if (!tex) {
        at = wb->large_font ? &k_ui_font_large_atlas : &k_ui_font_normal_atlas;
        tex = wb->atlas_tex[font_idx];
    }

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    mu_Command *cmd = NULL;
    while (mu_next_command(&wb->mu, &cmd)) {
        switch (cmd->type) {
        case MU_COMMAND_CLIP:
            if (cmd->clip.rect.w >= 0x1000000 || cmd->clip.rect.h >= 0x1000000) {
                SDL_SetRenderClipRect(r, NULL);
            } else {
                SDL_Rect cr = {
                    cmd->clip.rect.x,
                    cmd->clip.rect.y,
                    cmd->clip.rect.w,
                    cmd->clip.rect.h
                };
                SDL_SetRenderClipRect(r, &cr);
            }
            break;

        case MU_COMMAND_RECT: {
            SDL_FRect fr = {
                (float)cmd->rect.rect.x,
                (float)cmd->rect.rect.y,
                (float)cmd->rect.rect.w,
                (float)cmd->rect.rect.h
            };
            SDL_SetRenderDrawColor(r, cmd->rect.color.r, cmd->rect.color.g,
                                   cmd->rect.color.b, cmd->rect.color.a);
            SDL_RenderFillRect(r, &fr);
            break;
        }

        case MU_COMMAND_TEXT:
            if (tex) {
                const UiFontAtlas *cmd_at = ui_font_from_mu(cmd->text.font);
                bool cmd_large = (cmd_at == &k_ui_font_large_atlas ||
                                  cmd_at == &k_ui_font_large_2x_atlas);
                const UiFontAtlas *render_at = cmd_large
                                                   ? (use_2x ? &k_ui_font_large_2x_atlas
                                                             : &k_ui_font_large_atlas)
                                                   : (use_2x ? &k_ui_font_normal_2x_atlas
                                                             : &k_ui_font_normal_atlas);
                SDL_Texture *cmd_tex = wb->atlas_tex[(cmd_large ? 1 : 0) + (use_2x ? 2 : 0)];
                if (!cmd_tex) {
                    cmd_tex = wb->atlas_tex[cmd_large ? 1 : 0];
                    render_at = cmd_large ? &k_ui_font_large_atlas : &k_ui_font_normal_atlas;
                }
                if (!cmd_tex) {
                    cmd_tex = tex;
                    render_at = at;
                }
                float inv = (render_at->pixel_scale > 1)
                                ? (1.0f / (float)render_at->pixel_scale)
                                : 1.0f;
                SDL_SetTextureColorMod(cmd_tex, cmd->text.color.r, cmd->text.color.g,
                                       cmd->text.color.b);
                SDL_SetTextureAlphaMod(cmd_tex, cmd->text.color.a);
                int pen_x = cmd->text.pos.x;
                int pen_y = cmd->text.pos.y;
                for (const char *p = cmd->text.str; *p != '\0'; p++) {
                    unsigned char ch = (unsigned char)*p;
                    size_t gidx = (ch >= 0x20U && ch <= 0x7EU) ? (size_t)(ch - 0x20U) : 0U;
                    const UiFontGlyph *lg = &cmd_at->glyphs[gidx];
                    const UiFontGlyph *rg = &render_at->glyphs[gidx];
                    if (rg->w > 0U && rg->h > 0U) {
                        SDL_FRect src = {
                            (float)rg->x, (float)rg->y, (float)rg->w, (float)rg->h
                        };
                        float dx = (float)pen_x + (float)rg->xoff * inv;
                        float dy = (float)pen_y + (float)rg->yoff * inv;
                        if (use_2x) {
                            dx = ui_snap_phys(dx, sx);
                            dy = ui_snap_phys(dy, sy);
                        }
                        SDL_FRect dst = {
                            dx,
                            dy,
                            (float)rg->w * inv,
                            (float)rg->h * inv
                        };
                        SDL_RenderTexture(r, cmd_tex, &src, &dst);
                    }
                    pen_x += (int)lg->advance;
                }
            }
            break;

        case MU_COMMAND_ICON:
            if (tex && cmd->icon.id >= MU_ICON_CLOSE && cmd->icon.id < MU_ICON_MAX) {
                const UiFontIcon *ic = &at->icons[cmd->icon.id - MU_ICON_CLOSE];
                float inv = (at->pixel_scale > 1) ? (1.0f / (float)at->pixel_scale) : 1.0f;
                float iw = (float)ic->w * inv;
                float ih = (float)ic->h * inv;
                SDL_FRect src = {
                    (float)ic->x, (float)ic->y, (float)ic->w, (float)ic->h
                };
                float ix = (float)cmd->icon.rect.x + ((float)cmd->icon.rect.w - iw) * 0.5f;
                float iy = (float)cmd->icon.rect.y + ((float)cmd->icon.rect.h - ih) * 0.5f;
                if (use_2x) {
                    ix = ui_snap_phys(ix, sx);
                    iy = ui_snap_phys(iy, sy);
                }
                SDL_FRect dst = { ix, iy, iw, ih };
                SDL_SetTextureColorMod(tex, cmd->icon.color.r, cmd->icon.color.g,
                                       cmd->icon.color.b);
                SDL_SetTextureAlphaMod(tex, cmd->icon.color.a);
                SDL_RenderTexture(r, tex, &src, &dst);
            }
            break;

        default:
            break;
        }
    }
    SDL_SetRenderClipRect(r, NULL);
}

/* ========================================================================== *
 * 5. Top 22px Menu Bar & Dropdown Menus                                      *
 * ========================================================================== */

static bool wb_powered_off(const UiWorkbench *wb) {
    return wb && wb->host.dbg && wb->host.dbg->powered_off;
}

static void ui_open_setup_tab(UiWorkbench *wb, int tab);
static bool ui_power_on(UiWorkbench *wb);

static void ui_toggle_pause(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb_powered_off(wb)) {
        (void)ui_power_on(wb);
        return;
    }
    bool cur_paused = (wb->host.con) ? wb->host.con->cpu_paused : false;
    if (wb->host.set_paused) {
        wb->host.set_paused(wb->host.host_ctx, !cur_paused);
    } else if (wb->host.dbg && wb->host.con) {
        wb_lock(wb);
        wb->host.dbg->paused = !cur_paused;
        wb->host.con->cpu_paused = !cur_paused;
        wb_unlock(wb);
    }
}

static void ui_do_cold_reset(UiWorkbench *wb, bool unpause) {
    char err[256] = "";
    if (wb->host.cold_boot_from_cfg) {
        if (wb->host.cold_boot_from_cfg(wb->host.host_ctx, unpause, err, sizeof(err))) {
            wb_set_status(wb, "Cold power reset complete");
        } else {
            wb_set_status(wb, err[0] ? err : "Cold reset failed");
        }
    } else if (wb->host.dbg && wb->host.cpu && wb->host.board) {
        wb_lock(wb);
        IvoryStatus st = debug_ctl_power_reset(wb->host.dbg, wb->host.cpu, wb->host.board,
                                               unpause, err, sizeof(err));
        wb_unlock(wb);
        wb_set_status(wb, (st == IVORY_OK) ? "Cold power reset complete"
                                           : (err[0] ? err : "Cold reset failed"));
    }
}

/* Power On: load the configured Boot PROM / kernel and start the CPU. On
 * failure the machine stays powered off and Machine Setup opens on the
 * Firmware tab with the error in the status line. */
static bool ui_power_on(UiWorkbench *wb) {
    char err[256] = "";
    bool ok = false;
    if (wb->host.cold_boot_from_cfg) {
        ok = wb->host.cold_boot_from_cfg(wb->host.host_ctx, true, err, sizeof(err));
    } else if (wb->host.dbg && wb->host.cpu && wb->host.board) {
        wb_lock(wb);
        ok = debug_ctl_power_reset(wb->host.dbg, wb->host.cpu, wb->host.board,
                                   true, err, sizeof(err)) == IVORY_OK;
        wb_unlock(wb);
    }
    if (ok) {
        if (wb->host.unconfigured) {
            *wb->host.unconfigured = false;
        }
        wb_set_status(wb, "Powered on");
    } else {
        char msg[240];
        snprintf(msg, sizeof(msg), "Power On failed: %.200s", err[0] ? err : "no Boot PROM configured");
        wb_set_status(wb, msg);
        ui_open_setup_tab(wb, (strncmp(err, "SCSI", 4) == 0) ? 2 : 1);
    }
    return ok;
}

static void ui_do_reload_core(UiWorkbench *wb) {
    char err[256] = "";
    if (wb->host.reload_core) {
        if (wb->host.reload_core(wb->host.host_ctx, err, sizeof(err))) {
            wb_set_status(wb, "Core hot-reloaded");
        } else {
            wb_set_status(wb, err[0] ? err : "Hot-reload failed");
        }
    } else if (wb->host.core_loader) {
        wb_lock(wb);
        IvoryStatus st = ivory_core_loader_reload_checked(wb->host.core_loader, NULL,
                                                          wb->host.board, err, sizeof(err));
        wb_unlock(wb);
        wb_set_status(wb, (st == IVORY_OK) ? "Core hot-reloaded"
                                           : (err[0] ? err : "Hot-reload failed"));
    }
}

static bool wb_format_ft_live_status(UiWorkbench *wb, char *out, size_t cap, bool compact) {
    if (!wb || !out || cap == 0U || wb_powered_off(wb)) {
        return false;
    }
    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    if (!api || !api->vme_framethrower_get_status || !wb->host.board || !wb->host.board->vme) {
        return false;
    }
    FrameThrowerStatus ft;
    memset(&ft, 0, sizeof(ft));
    FrameThrowerBoardStatus bs[FT_NUM_PHOTONS];
    memset(bs, 0, sizeof(bs));
    uint32_t nboards = 0U;
    bool attached = false;

    wb_lock(wb);
    if (api->vme_framethrower_get_status(wb->host.board, &ft) && ft.attached) {
        attached = true;
        nboards = (ft.num_photons >= 1U && ft.num_photons <= FT_NUM_PHOTONS)
                      ? ft.num_photons
                      : (((ft.main_control & FT_MC_BABY_BACKPLANE) != 0U) ? 4U : 1U);
        if (api->vme_framethrower_get_board_status) {
            for (uint32_t i = 0U; i < nboards; i++) {
                (void)api->vme_framethrower_get_board_status(wb->host.board, i, &bs[i]);
            }
        }
    }
    wb_unlock(wb);

    if (!attached) {
        return false;
    }

    uint32_t run_cnt = 0U;
    uint32_t stall_cnt = 0U;
    uint32_t fpu_run_cnt = 0U;
    for (uint32_t i = 0U; i < nboards; i++) {
        if (!bs[i].present) {
            continue;
        }
        if (bs[i].asq_running && !bs[i].idle_parked) {
            run_cnt++;
        }
        if (bs[i].asq_stalled || bs[i].p3_stalled || bs[i].run_state == FT_RUN_STALLED) {
            stall_cnt++;
        }
        if (bs[i].fpu_present && bs[i].fpu_running) {
            fpu_run_cnt++;
        }
    }
    const char *latched = (ft.latched_mode == FT_EXEC_LLE) ? "LLE" : "HLE";
    const char *policy = (ft.mode_policy == FT_MODE_HLE) ? "hle"
                       : (ft.mode_policy == FT_MODE_LLE) ? "lle"
                                                         : "auto";
    if (compact) {
        char state_tag[32];
        if (stall_cnt > 0U) {
            snprintf(state_tag, sizeof(state_tag), "STALL(%u)", stall_cnt);
        } else if (ft.lle_active || run_cnt > 0U) {
            snprintf(state_tag, sizeof(state_tag), "RUN(%u/%u)", run_cnt, nboards);
        } else if (ft.asq_running) {
            snprintf(state_tag, sizeof(state_tag), "IDLE");
        } else {
            snprintf(state_tag, sizeof(state_tag), "STOP");
        }
        if (ft.total_hazards > 0U) {
            snprintf(out, cap, "FT:%s %uB %s%s haz=%" PRIu64,
                     latched, nboards, state_tag,
                     ft.fpu_enabled ? (fpu_run_cnt > 0U ? " FPU*" : " FPU") : "",
                     ft.total_hazards);
        } else {
            snprintf(out, cap, "FT:%s %uB %s%s",
                     latched, nboards, state_tag,
                     ft.fpu_enabled ? (fpu_run_cnt > 0U ? " FPU*" : " FPU") : "");
        }
        return true;
    }

    char stall_part[24] = "";
    if (stall_cnt > 0U) {
        snprintf(stall_part, sizeof(stall_part), " stall=%u", stall_cnt);
    }
    snprintf(out, cap,
             "Live FT: latched=%s (policy=%s) %uB run=%u/%u%s fpu=%s%s%s haz=%" PRIu64,
             latched, policy, nboards, run_cnt, nboards, stall_part,
             ft.fpu_enabled ? (fpu_run_cnt > 0U ? "active" : "on") : "off",
             ft.strict_hazards ? " strict" : "",
             ft.ucode_dirty_since_latch ? " [ucode-dirty]" : "",
             ft.total_hazards);
    return true;
}

static void ui_draw_top_menubar(UiWorkbench *wb, int out_w) {
    mu_Context *ctx = &wb->mu;
    mu_Container *bar = mu_get_container(ctx, "##menubar");
    if (bar) {
        bar->rect = mu_rect(0, 0, out_w, XL1200_TOP_MENUBAR_HEIGHT);
        bar->open = 1;
    }

    int old_pad = ctx->style->padding;
    int old_spc = ctx->style->spacing;
    ctx->style->padding = 3;
    ctx->style->spacing = 4;

    int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOSCROLL | MU_OPT_NOCLOSE;
    if (mu_begin_window_ex(ctx, "##menubar", mu_rect(0, 0, out_w, XL1200_TOP_MENUBAR_HEIGHT), opt)) {
        EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
        size_t active_tasks = sc ? emu_script_task_count(sc) : 0U;
        bool is_paused = wb->host.con ? wb->host.con->cpu_paused : false;
        bool is_unconf = wb->host.unconfigured ? *wb->host.unconfigured : false;
        bool is_off = wb_powered_off(wb);
        bool rec_active = false;
        uint32_t rec_fps = 15U;
        uint64_t rec_frames = 0U;
        if (wb->host.dbg) {
            wb_lock(wb);
            rec_active = wb->host.dbg->video_rec.active;
            rec_fps = wb->host.dbg->video_rec.fps;
            rec_frames = wb->host.dbg->video_rec.frames_written;
            wb_unlock(wb);
        }
        uint32_t km_id = wb->host.con ? sdl_console_get_keymap(wb->host.con) : 0U;
        const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)km_id);

        char km_lbl[24];
        snprintf(km_lbl, sizeof(km_lbl), "KM:%s", (kinfo && kinfo->badge_tag) ? kinfo->badge_tag : "XL");

        char rec_lbl[32] = "";
        if (rec_active) {
            uint64_t secs = (rec_fps > 0U) ? (rec_frames / (uint64_t)rec_fps) : 0U;
            snprintf(rec_lbl, sizeof(rec_lbl), "Stop REC %02u:%02u",
                     (unsigned)(secs / 60U), (unsigned)(secs % 60U));
        }

        const char *pwr_lbl = is_off ? "Power On" : is_paused ? "Resume" : "Pause";
        char hint_buf[96];
        if (is_unconf) {
            snprintf(hint_buf, sizeof(hint_buf), "Setup Machine to Boot");
        } else if (is_off) {
            snprintf(hint_buf, sizeof(hint_buf), "Powered off (Power On)");
        } else if (is_paused) {
            snprintf(hint_buf, sizeof(hint_buf), "Paused (Click Resume)");
        } else if (wb->host.con && wb->host.con->mouse_captured) {
            Xl1200ReleaseHotkey hk = sdl_console_get_release_hotkey(wb->host.con);
            snprintf(hint_buf, sizeof(hint_buf), "Captured - %.32s to release",
                     sdl_console_release_hotkey_label(hk));
        } else {
            snprintf(hint_buf, sizeof(hint_buf), "Click screen to capture");
        }
        const char *hint = hint_buf;

        bool typing_active = ui_clipboard_typer_active(&wb->clip_typer);
        char typing_lbl[48] = "";
        if (typing_active) {
            snprintf(typing_lbl, sizeof(typing_lbl), "Stop Typing (%zu)",
                     ui_clipboard_typer_remaining(&wb->clip_typer));
        }

        bool ft_attached = (wb->host.cfg && wb->host.cfg->vme_framethrower);
        if (!ft_attached && wb->host.get_ft_status) {
            FrameThrowerStatus ft_st;
            memset(&ft_st, 0, sizeof(ft_st));
            ft_attached = wb->host.get_ft_status(wb->host.host_ctx, &ft_st);
        }

        /* Compute proportional widths from active font metrics so labels never clip */
        int w_mach = ui_btn_w(ctx, "Machine", 72);
        int w_med  = ui_btn_w(ctx, "Media", 58);
        int w_net  = ui_btn_w(ctx, "Net & Serial", 98);
        int w_act  = ui_btn_w(ctx, "Actions", 68);
        int w_dbg  = ui_btn_w(ctx, "Debug", 62);
        int w_view = ui_btn_w(ctx, "View", 52);

        int x_mach = 3;
        int x_med  = x_mach + w_mach + 4;
        int x_net  = x_med  + w_med  + 4;
        int x_act  = x_net  + w_net  + 4;
        int x_dbg  = x_act  + w_act  + 4;
        int x_view = x_dbg  + w_dbg  + 4;

        int left_w = x_view + w_view + 4;
        int typing_w = typing_active ? ui_btn_w(ctx, typing_lbl, 118) : 0;
        int stop_w = (active_tasks > 0U) ? ui_btn_w(ctx, "| Stop Task", 96) : 0;
        int rec_w  = rec_active ? ui_btn_w(ctx, rec_lbl, 118) : 0;
        int ft_w   = ft_attached ? ui_btn_w(ctx, "FT", 34) : 0;
        int bug_w = ui_btn_w(ctx, "Bug Dump", 82);
        int pause_w = ui_btn_w(ctx, "Power On", 84);
        int km_w = ui_btn_w(ctx, km_lbl, 68);
        int min_hint_w = ui_text_width(ctx->style->font, "Click screen to capture", -1) + 12;
        int hint_w = ui_text_width(ctx->style->font, hint, -1) + 12;
        if (hint_w < min_hint_w) {
            hint_w = min_hint_w;
        }
        int right_w = typing_w + (typing_w ? 4 : 0) +
                      stop_w + (stop_w ? 4 : 0) +
                      rec_w  + (rec_w  ? 4 : 0) +
                      ft_w   + (ft_w   ? 4 : 0) +
                      bug_w + 4 + pause_w + 4 + km_w + 4 + hint_w + 8;
        int spacer_w = out_w - left_w - right_w;
        if (spacer_w < 8) {
            spacer_w = 8;
        }

        int bar_row_h = XL1200_TOP_MENUBAR_HEIGHT - 6;
        int widths[15];
        int n_cols = 0;
        widths[n_cols++] = w_mach;
        widths[n_cols++] = w_med;
        widths[n_cols++] = w_net;
        widths[n_cols++] = w_act;
        widths[n_cols++] = w_dbg;
        widths[n_cols++] = w_view;
        widths[n_cols++] = spacer_w;
        if (typing_active) {
            widths[n_cols++] = typing_w;
        }
        if (active_tasks > 0U) {
            widths[n_cols++] = stop_w;
        }
        if (rec_active) {
            widths[n_cols++] = rec_w;
        }
        if (ft_attached) {
            widths[n_cols++] = ft_w;
        }
        widths[n_cols++] = bug_w;
        widths[n_cols++] = pause_w;
        widths[n_cols++] = km_w;
        widths[n_cols++] = hint_w;
        mu_layout_row(ctx, n_cols, widths, bar_row_h);

        if (mu_button(ctx, "Machine")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_MACHINE) ? TOP_MENU_NONE : TOP_MENU_MACHINE;
            wb->open_menu_x = x_mach;
        }
        if (mu_button(ctx, "Media")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_MEDIA) ? TOP_MENU_NONE : TOP_MENU_MEDIA;
            wb->open_menu_x = x_med;
        }
        if (mu_button(ctx, "Net & Serial")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_NET) ? TOP_MENU_NONE : TOP_MENU_NET;
            wb->open_menu_x = x_net;
        }
        if (mu_button(ctx, "Actions")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_ACTIONS) ? TOP_MENU_NONE : TOP_MENU_ACTIONS;
            wb->open_menu_x = x_act;
        }
        if (mu_button(ctx, "Debug")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_DEBUG) ? TOP_MENU_NONE : TOP_MENU_DEBUG;
            wb->open_menu_x = x_dbg;
        }
        if (mu_button(ctx, "View")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_VIEW) ? TOP_MENU_NONE : TOP_MENU_VIEW;
            wb->open_menu_x = x_view;
        }

        /* Flexible spacer / brief status notice (or live FrameThrower badge when idle) */
        if (wb->status_msg[0] != '\0') {
            mu_label(ctx, wb->status_msg);
        } else {
            char ft_badge[96];
            if (wb_format_ft_live_status(wb, ft_badge, sizeof(ft_badge), true)) {
                mu_label(ctx, ft_badge);
            } else {
                mu_label(ctx, "");
            }
        }

        if (typing_active) {
            mu_Color old_btn = ctx->style->colors[MU_COLOR_BUTTON];
            mu_Color old_hov = ctx->style->colors[MU_COLOR_BUTTONHOVER];
            mu_Color old_foc = ctx->style->colors[MU_COLOR_BUTTONFOCUS];
            ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(178, 92, 24, 255);
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(204, 110, 32, 255);
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(224, 128, 44, 255);
            if (mu_button(ctx, typing_lbl)) {
                ui_clipboard_typer_stop(&wb->clip_typer, wb_emit_slb_cb, wb);
                wb_set_status(wb, "Stopped clipboard typing");
            }
            ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;
        }

        if (active_tasks > 0U) {
            static const char k_spin[4] = { '|', '/', '-', '\\' };
            char stop_lbl[32];
            snprintf(stop_lbl, sizeof(stop_lbl), "%c Stop Task",
                     k_spin[(wb->frame_counter >> 2) & 3U]);
            if (mu_button(ctx, stop_lbl) && sc) {
                emu_script_cancel_all_tasks(sc);
                wb_set_status(wb, "Cancelled s7 tasks");
            }
        }

        if (rec_active) {
            mu_Color old_btn = ctx->style->colors[MU_COLOR_BUTTON];
            mu_Color old_hov = ctx->style->colors[MU_COLOR_BUTTONHOVER];
            mu_Color old_foc = ctx->style->colors[MU_COLOR_BUTTONFOCUS];
            ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(168, 38, 44, 255);
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(196, 52, 58, 255);
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(214, 68, 74, 255);
            if (mu_button(ctx, rec_lbl)) {
                wb->open_menu = TOP_MENU_NONE;
                ui_video_stop_recording(wb);
            }
            ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;
        }

        if (ft_attached) {
            if (mu_button(ctx, "FT")) {
                wb->open_menu = TOP_MENU_NONE;
                if (wb->ft_panel.open) {
                    wb->ft_panel.open = false;
                } else {
                    wb->ft_panel.open = true;
                    wb->ft_panel.reopen = true;
                }
            }
        }

        if (mu_button(ctx, "Bug Dump")) {
            wb->open_menu = TOP_MENU_NONE;
            ui_launch_bug_report_dialog(wb);
        }

        if (mu_button(ctx, pwr_lbl)) {
            ui_toggle_pause(wb);
        }

        if (mu_button(ctx, km_lbl)) {
            wb->open_menu = (wb->open_menu == TOP_MENU_KEYMAP) ? TOP_MENU_NONE : TOP_MENU_KEYMAP;
            wb->open_menu_x = out_w - 340;
            if (wb->open_menu_x < 4) {
                wb->open_menu_x = 4;
            }
        }

        mu_label(ctx, hint);

        mu_end_window(ctx);
    }

    ctx->style->padding = old_pad;
    ctx->style->spacing = old_spc;
}

static void ui_open_window(bool *win_flag, bool *reopen_flag) {
    if (win_flag) {
        *win_flag = true;
    }
    if (reopen_flag) {
        *reopen_flag = true;
    }
}

/* Must be called at top level (outside any active mu_begin_window) so
 * mu_get_container hashes the top-level window ID rather than a nested ID. */
static void ui_prepare_window_open(UiWorkbench *wb, bool *reopen_flag,
                                   const char *title, mu_Rect default_rect) {
    if (!wb || !reopen_flag || !*reopen_flag || !title) {
        return;
    }
    *reopen_flag = false;
    mu_Container *cnt = mu_get_container(&wb->mu, title);
    if (!cnt) {
        return;
    }
    cnt->open = 1;
    if (cnt->rect.w <= 0 || cnt->rect.h <= 0) {
        cnt->rect = default_rect;
    }
    int out_w = (wb->last_out_w > 0) ? wb->last_out_w : (int)XL1200_OVERSCAN_TRIM_W;
    int out_h = (wb->last_out_h > 0) ? wb->last_out_h : 862;
    int min_y = wb->last_is_fullscreen ? 0 : XL1200_TOP_MENUBAR_HEIGHT;
    if (cnt->rect.w > out_w - 8) {
        cnt->rect.w = (out_w > 120) ? (out_w - 8) : default_rect.w;
    }
    if (cnt->rect.h > out_h - min_y - 8) {
        cnt->rect.h = (out_h - min_y > 120) ? (out_h - min_y - 8) : default_rect.h;
    }
    if (cnt->rect.x + cnt->rect.w > out_w - 4) {
        cnt->rect.x = out_w - cnt->rect.w - 4;
    }
    if (cnt->rect.x < 4) {
        cnt->rect.x = 4;
    }
    if (cnt->rect.y + cnt->rect.h > out_h - 4) {
        cnt->rect.y = out_h - cnt->rect.h - 4;
    }
    if (cnt->rect.y < min_y + 4) {
        cnt->rect.y = min_y + 4;
    }
    mu_bring_to_front(&wb->mu, cnt);
}

static uint32_t wb_enum_color_heads(UiWorkbench *wb,
                                    char labels[SDL_CONSOLE_MAX_COLOR_HEADS][48]) {
    uint32_t count = 0U;
    if (!wb) {
        return 0U;
    }
    if (wb->host.board && wb->host.board->vme &&
        wb->host.core_loader && wb->host.core_loader->api &&
        wb->host.core_loader->api->vme_bus_get_display_info) {
        wb_lock(wb);
        for (uint32_t s = 0U; s < VME_MAX_DEVICES && count < SDL_CONSOLE_MAX_COLOR_HEADS; s++) {
            for (uint32_t h = 0U; h < 4U && count < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                VmeDisplayInfo di;
                memset(&di, 0, sizeof(di));
                if (!wb->host.core_loader->api->vme_bus_get_display_info(
                        wb->host.board->vme, s, h, &di)) {
                    break;
                }
                if (labels) {
                    const char *lbl = (di.label[0] != '\0') ? di.label : "Color Monitor";
                    snprintf(labels[count], 48U, "%s", lbl);
                }
                count++;
            }
        }
        wb_unlock(wb);
    }
    if (count == 0U && wb->host.cfg) {
        if (wb->host.cfg->vme_framethrower && count < SDL_CONSOLE_MAX_COLOR_HEADS) {
            if (labels) {
                snprintf(labels[count], 48U, "%s",
                         wb->host.cfg->color_primary ? "FrameThrower CCU" : "FrameThrower");
            }
            count++;
        }
        if (wb->host.cfg->vme_univision && count < SDL_CONSOLE_MAX_COLOR_HEADS) {
            if (labels) {
                snprintf(labels[count], 48U, "Univision UDC-3400");
            }
            count++;
        }
        if (wb->host.cfg->vme_ivfb) {
            uint32_t nh = (wb->host.cfg->ivfb_heads >= 1U && wb->host.cfg->ivfb_heads <= 4U)
                              ? wb->host.cfg->ivfb_heads
                              : 1U;
            for (uint32_t h = 0U; h < nh && count < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                if (labels) {
                    snprintf(labels[count], 48U, "IVFB Head %u", h + 1U);
                }
                count++;
            }
        }
    }
    return count;
}

static int ui_dropdown_item_count(UiWorkbench *wb) {
    switch (wb->open_menu) {
    case TOP_MENU_MACHINE: return 13;
    case TOP_MENU_RECENT:  return (wb->prefs.recent_count > 0U) ? (int)(wb->prefs.recent_count + 1U) : 1;
    case TOP_MENU_MEDIA:   return 8;
    case TOP_MENU_NET:     return 2;
    case TOP_MENU_ACTIONS: {
        EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
        size_t n_act = sc ? emu_script_action_count(sc) : 0U;
        return (int)((n_act > 0U ? n_act : 1U) + 2U);
    }
    case TOP_MENU_DEBUG:   return 8;
    case TOP_MENU_VIEW: {
        uint32_t nheads = wb_enum_color_heads(wb, NULL);
        int extra_color = (nheads > 1U) ? (int)(nheads - 1U) : 0;
        return ((wb->host.con && sdl_console_is_color_primary(wb->host.con)) ? 15 : 14) + extra_color;
    }
    case TOP_MENU_KEYMAP:  return (int)IVORY_KEYMAP_COUNT;
    default:               return 1;
    }
}

static const char *ui_scale_mode_label(Xl1200ScaleMode mode) {
    switch (mode) {
    case XL1200_SCALE_LINEAR:  return "Linear";
    case XL1200_SCALE_INTEGER: return "Integer";
    case XL1200_SCALE_NEAREST:
    default:                   return "Nearest";
    }
}

static const char *ui_crt_mode_label(Xl1200CrtMode mode) {
    switch (mode) {
    case XL1200_CRT_SUBTLE:    return "Subtle";
    case XL1200_CRT_AUTHENTIC: return "Authentic";
    case XL1200_CRT_OFF:
    default:                   return "Off";
    }
}

static void ui_draw_open_dropdown(UiWorkbench *wb, int out_w) {
    if (wb->open_menu == TOP_MENU_NONE) {
        wb->dropdown_rect = mu_rect(0, 0, 0, 0);
        return;
    }
    mu_Context *ctx = &wb->mu;
    int drop_row_h = wb->large_font ? 30 : 26;
    int drop_w = (wb->open_menu == TOP_MENU_KEYMAP)  ? (wb->large_font ? 390 : 336)
               : (wb->open_menu == TOP_MENU_RECENT)  ? (wb->large_font ? 360 : 310)
               : (wb->open_menu == TOP_MENU_VIEW)    ? (wb->large_font ? 340 : 296)
               : (wb->open_menu == TOP_MENU_ACTIONS) ? (wb->large_font ? 310 : 272)
                                                     : (wb->large_font ? 300 : 260);
    int drop_x = wb->open_menu_x;
    if (drop_x + drop_w > out_w - 4) {
        drop_x = out_w - drop_w - 4;
    }
    if (drop_x < 2) {
        drop_x = 2;
    }

    int n_items = ui_dropdown_item_count(wb);
    int drop_h = n_items * drop_row_h +
                 (n_items > 1 ? (n_items - 1) * ctx->style->spacing : 0) +
                 ctx->style->padding * 2 + 2;
    mu_Rect drop_rect = mu_rect(drop_x, XL1200_TOP_MENUBAR_HEIGHT, drop_w, drop_h);
    wb->dropdown_rect = drop_rect;

    int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOSCROLL | MU_OPT_NOCLOSE;
    mu_Container *cnt = mu_get_container(ctx, "##dropdown");
    if (cnt) {
        cnt->rect = drop_rect;
        cnt->open = 1;
        mu_bring_to_front(ctx, cnt);
    }

    if (mu_begin_window_ex(ctx, "##dropdown", drop_rect, opt)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, drop_row_h);

        if (wb->open_menu == TOP_MENU_MACHINE) {
            if (mu_button_ex(ctx, "Configure Machine...", 0, 0)) {
                if (!wb->win_machine_setup) {
                    wb_sync_setup_from_cfg(wb);
                }
                ui_open_window(&wb->win_machine_setup, &wb->reopen_machine_setup);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "New Machine...", 0, 0)) {
                ui_wizard_open(&wb->wizard, UI_WIZ_MODE_NEW, &wb->prefs, wb->host.cfg);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Clone Current Machine...", 0, 0)) {
                wb_stage_setup_to_cfg(wb);
                ui_wizard_open(&wb->wizard, UI_WIZ_MODE_CLONE, &wb->prefs, wb->host.cfg);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Open Config (.scm)...", 0, 0)) {
                ui_launch_dialog(wb, DLG_OPEN_CONFIG, 0U, false, k_scm_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Recent Machines...", 0, 0)) {
                wb->open_menu = TOP_MENU_RECENT;
            }
            if (mu_button_ex(ctx, "Save Config", 0, 0)) {
                const char *p = (wb->host.active_config_path && wb->host.active_config_path[0])
                                    ? wb->host.active_config_path
                                    : NULL;
                if (p && wb->host.cfg) {
                    char err[256] = "";
                    wb_stage_setup_to_cfg(wb);
                    if (emu_script_save_machine_config(wb->host.cfg, p, err, sizeof(err))) {
                        ui_prefs_add_recent(&wb->prefs, p,
                                            wb->host.cfg->name[0] ? wb->host.cfg->name : NULL);
                        (void)ui_prefs_save(&wb->prefs, NULL);
                        wb_set_status(wb, "Saved config");
                    } else {
                        wb_set_status(wb, err[0] ? err : "Save failed");
                    }
                } else {
                    ui_launch_dialog(wb, DLG_SAVE_CONFIG_AS, 0U, true, k_scm_filters, 2);
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Save Config As...", 0, 0)) {
                ui_launch_dialog(wb, DLG_SAVE_CONFIG_AS, 0U, true, k_scm_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Type Clipboard into Guest", 0, 0)) {
                wb_start_clipboard_typing(wb);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, wb_powered_off(wb) ? "Power On" : "Pause / Resume", 0, 0)) {
                ui_toggle_pause(wb);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Send NMI (Drop to FEP)", 0, 0)) {
                if (wb_powered_off(wb)) {
                    wb_set_status(wb, "Machine is powered off");
                } else if (wb->host.con) {
                    wb_lock(wb);
                    const IvoryCoreApi *api = (wb->host.core_loader) ? wb->host.core_loader->api : NULL;
                    bool already_fep = ivory_host_cpu_in_fep_shell(api, wb->host.cpu);
                    if (!already_fep) {
                        wb->host.con->nmi_requested = true;
                    }
                    wb_unlock(wb);
                    wb_set_status(wb, already_fep ? "Already in FEP mode" : "NMI sent (Drop to FEP)");
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Warm VME Reset", 0, 0)) {
                if (wb->host.con) {
                    wb_lock(wb);
                    wb->host.con->reset_requested = true;
                    wb_unlock(wb);
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Cold Power Reset", 0, 0)) {
                ui_do_cold_reset(wb, true);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Quit", 0, 0)) {
                if (wb->host.request_quit) {
                    wb->host.request_quit(wb->host.host_ctx);
                } else if (wb->host.con) {
                    wb->host.con->quit_requested = true;
                }
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_RECENT) {
            if (wb->prefs.recent_count == 0U) {
                mu_label(ctx, "(No recent machines)");
            } else {
                for (size_t i = 0U; i < wb->prefs.recent_count; i++) {
                    const UiRecentMachine *rm = &wb->prefs.recent[i];
                    char line[192];
                    if (rm->name[0] != '\0') {
                        snprintf(line, sizeof(line), "%.64s (%.96s)", rm->name, path_basename(rm->path));
                    } else {
                        snprintf(line, sizeof(line), "%.160s", path_basename(rm->path));
                    }
                    mu_push_id(ctx, &i, (int)sizeof(i));
                    if (mu_button_ex(ctx, line, 0, 0)) {
                        char sel_path[512];
                        snprintf(sel_path, sizeof(sel_path), "%.511s", rm->path);
                        wb->open_menu = TOP_MENU_NONE;
                        (void)wb_open_machine_config(wb, sel_path);
                    }
                    mu_pop_id(ctx);
                }
                if (mu_button_ex(ctx, "Clear Recent Machines", 0, 0)) {
                    ui_prefs_clear_recent(&wb->prefs);
                    (void)ui_prefs_save(&wb->prefs, NULL);
                    wb_set_status(wb, "Cleared recent machines");
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
        } else if (wb->open_menu == TOP_MENU_MEDIA) {
            if (mu_button_ex(ctx, "Configure SCSI Disks...", 0, 0)) {
                ui_open_setup_tab(wb, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Disk & Image Tools...", 0, 0)) {
                ui_open_window(&wb->win_media_manager, &wb->reopen_media_manager);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Insert / Swap CD (ID 4)...", 0, 0)) {
                ui_launch_dialog(wb, DLG_ATTACH_CDROM, 4U, false, k_cd_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Eject CD-ROM (ID 4)", 0, 0)) {
                ui_detach_media_target(wb, 4U);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Insert Tape RW (ID 5)...", 0, 0)) {
                ui_launch_dialog(wb, DLG_ATTACH_TAPE_RW, 5U, false, k_tape_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Insert Tape RO (ID 5)...", 0, 0)) {
                ui_launch_dialog(wb, DLG_ATTACH_TAPE_RO, 5U, false, k_tape_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Create Blank Tape...", 0, 0)) {
                ui_launch_dialog(wb, DLG_CREATE_TAPE, 5U, true, k_tape_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Eject Tape (ID 5)", 0, 0)) {
                ui_detach_media_target(wb, 5U);
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_NET) {
            if (mu_button_ex(ctx, "Network & Serial...", 0, 0)) {
                if (!wb->win_net_serial) {
                    wb_sync_net_serial_from_cfg(wb);
                }
                ui_open_window(&wb->win_net_serial, &wb->reopen_net_serial);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Serial Console...", 0, 0)) {
                wb->serial_term.open = true;
                wb->serial_term.reopen = true;
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_ACTIONS) {
            EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
            size_t n_act = sc ? emu_script_action_count(sc) : 0U;
            if (n_act == 0U) {
                mu_label(ctx, "(No actions defined)");
            }
            for (size_t i = 0U; i < n_act; i++) {
                EmuScriptAction act;
                if (emu_script_action_get(sc, i, &act)) {
                    char row[144];
                    if (act.hotkey[0] != '\0') {
                        snprintf(row, sizeof(row), "%s [%s]", act.label, act.hotkey);
                    } else {
                        snprintf(row, sizeof(row), "%s", act.label);
                    }
                    mu_push_id(ctx, &i, (int)sizeof(i));
                    if (mu_button_ex(ctx, row, 0, 0)) {
                        char err[256] = "";
                        if (!emu_script_run_action(sc, act.sym, err, sizeof(err))) {
                            wb_set_status(wb, err[0] ? err : "Action error");
                        } else {
                            wb_set_status(wb, "Action started");
                        }
                        wb->open_menu = TOP_MENU_NONE;
                    }
                    mu_pop_id(ctx);
                }
            }
            if (mu_button_ex(ctx, "Load Script (.scm)...", 0, 0)) {
                ui_launch_dialog(wb, DLG_LOAD_SCRIPT, 0U, false, k_scm_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Cancel Running Actions", 0, 0)) {
                if (sc) {
                    emu_script_cancel_all_tasks(sc);
                }
                wb_set_status(wb, "Cancelled actions");
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_DEBUG) {
            if (mu_button_ex(ctx, "Debug & Snapshots...", 0, 0)) {
                ui_open_window(&wb->win_debug, &wb->reopen_debug);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "s7 Lisp REPL...", 0, 0)) {
                ui_open_window(&wb->win_repl, &wb->reopen_repl);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Save Snapshot...", 0, 0)) {
                ui_launch_dialog(wb, DLG_SAVE_SNAP, 0U, true, k_snap_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Load Snapshot...", 0, 0)) {
                ui_launch_dialog(wb, DLG_LOAD_SNAP, 0U, false, k_snap_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Save Screenshot...", 0, 0)) {
                ui_launch_dialog(wb, DLG_SAVE_SCREENSHOT, 0U, true, k_img_filters, 2);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Video Recording...", 0, 0)) {
                ui_open_window(&wb->win_video_rec, &wb->reopen_video_rec);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Save Bug Dump (.zip)...", 0, 0)) {
                ui_launch_bug_report_dialog(wb);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Hot-Reload Core", 0, 0)) {
                ui_do_reload_core(wb);
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_VIEW) {
            if (mu_button_ex(ctx, "Toggle Fullscreen (F11)", 0, 0)) {
                if (wb->host.toggle_fullscreen) {
                    wb->host.toggle_fullscreen(wb->host.host_ctx);
                } else if (wb->atlas_renderer) {
                    SDL_Window *w = SDL_GetRenderWindow(wb->atlas_renderer);
                    if (w) {
                        bool fs = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != 0U;
                        (void)SDL_SetWindowFullscreen(w, !fs);
                    }
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Toggle Overscan Trim", 0, 0)) {
                if (wb->host.con) {
                    wb_lock(wb);
                    wb->host.con->overscan_trim = !wb->host.con->overscan_trim;
                    wb->prefs.overscan_trim = wb->host.con->overscan_trim;
                    __atomic_store_n(&wb->host.con->vram_dirty, true, __ATOMIC_RELEASE);
                    wb_unlock(wb);
                    (void)ui_prefs_save(&wb->prefs, NULL);
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Toggle Status LED Bezel", 0, 0)) {
                if (wb->host.con) {
                    wb_lock(wb);
                    wb->host.con->status_bar_enabled = !wb->host.con->status_bar_enabled;
                    wb->prefs.status_bar = wb->host.con->status_bar_enabled;
                    __atomic_store_n(&wb->host.con->vram_dirty, true, __ATOMIC_RELEASE);
                    wb_unlock(wb);
                    (void)ui_prefs_save(&wb->prefs, NULL);
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, wb->large_font ? "* Large UI Font (18px)" : "  Large UI Font (18px)", 0, 0)) {
                wb->large_font = !wb->large_font;
                wb->prefs.large_font = wb->large_font;
                ui_apply_dark_theme(wb);
                (void)ui_prefs_save(&wb->prefs, NULL);
                wb_set_status(wb, wb->large_font ? "UI Font: Large (18px)" : "UI Font: Normal (15px)");
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Video Recording...", 0, 0)) {
                ui_open_window(&wb->win_video_rec, &wb->reopen_video_rec);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Keyboard Mapping...", 0, 0)) {
                wb->open_menu = TOP_MENU_KEYMAP;
            }
            {
                char head_labels[SDL_CONSOLE_MAX_COLOR_HEADS][48];
                uint32_t nheads = wb_enum_color_heads(wb, head_labels);
                if (nheads == 0U) {
                    if (mu_button_ex(ctx, "  Show Color Monitor", 0, 0)) {
                        wb_set_status(wb, "Color Monitor unavailable (enable Univision/FrameThrower/IVFB in Machine Setup)");
                        wb->open_menu = TOP_MENU_NONE;
                    }
                } else {
                    for (uint32_t hi = 0U; hi < nheads; hi++) {
                        bool color_vis = wb->host.con
                                             ? sdl_console_is_color_head_visible(wb->host.con, hi)
                                             : false;
                        char item_lbl[80];
                        if (nheads == 1U) {
                            snprintf(item_lbl, sizeof(item_lbl), "%s Show Color Monitor",
                                     color_vis ? "*" : " ");
                        } else {
                            snprintf(item_lbl, sizeof(item_lbl), "%s Color: %.48s",
                                     color_vis ? "*" : " ", head_labels[hi]);
                        }
                        if (mu_button_ex(ctx, item_lbl, 0, 0)) {
                            if (wb->host.con) {
                                bool next_vis = !color_vis;
                                if (hi == 0U && sdl_console_is_color_primary(wb->host.con)) {
                                    next_vis = true; /* Primary CCU monitor remains visible */
                                }
                                sdl_console_set_color_head_visible(wb->host.con, hi, next_vis);
                                char st_msg[96];
                                snprintf(st_msg, sizeof(st_msg), "%.48s: %s",
                                         head_labels[hi], next_vis ? "Visible" : "Hidden");
                                wb_set_status(wb, st_msg);
                            }
                            wb->open_menu = TOP_MENU_NONE;
                        }
                    }
                }
            }
            if (wb->host.con && sdl_console_is_color_primary(wb->host.con)) {
                bool bw_vis = sdl_console_is_bw_visible(wb->host.con);
                if (mu_button_ex(ctx, bw_vis ? "* B&W Console (Debug)" : "  B&W Console (Debug)", 0, 0)) {
                    sdl_console_set_bw_visible(wb->host.con, !bw_vis);
                    wb_set_status(wb, !bw_vis ? "B&W Debug Console: Visible"
                                              : "B&W Debug Console: Hidden");
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            {
                bool muted = wb_is_audio_muted(wb);
                if (mu_button_ex(ctx, muted ? "* Mute Console Audio" : "  Mute Console Audio", 0, 0)) {
                    bool next_muted = !muted;
                    wb_set_audio_muted(wb, next_muted);
                    wb->prefs.audio_muted = next_muted;
                    (void)ui_prefs_save(&wb->prefs, NULL);
                    wb_set_status(wb, next_muted ? "Console Audio: Muted" : "Console Audio: Unmuted");
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            {
                Xl1200ScaleMode sm = wb->host.con ? sdl_console_get_scale_mode(wb->host.con)
                                                  : (Xl1200ScaleMode)wb->prefs.scale_mode;
                char lbl[64];
                snprintf(lbl, sizeof(lbl), "Scaling: %s", ui_scale_mode_label(sm));
                if (mu_button_ex(ctx, lbl, 0, 0)) {
                    Xl1200ScaleMode next = (Xl1200ScaleMode)(((int)sm + 1) % 3);
                    wb->prefs.scale_mode = (int)next;
                    if (wb->host.con) {
                        sdl_console_set_scale_mode(wb->host.con, next);
                    }
                    (void)ui_prefs_save(&wb->prefs, NULL);
                    snprintf(lbl, sizeof(lbl), "Scaling: %s", ui_scale_mode_label(next));
                    wb_set_status(wb, lbl);
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            if (mu_button_ex(ctx, "Resize Window 1:1 Native", 0, 0)) {
                if (wb->host.con) {
                    sdl_console_resize_native_1x(wb->host.con);
                }
                wb_set_status(wb, "Resized window to 1:1 native");
                wb->open_menu = TOP_MENU_NONE;
            }
            {
                Xl1200CrtMode cm = wb->host.con ? sdl_console_get_crt_mode(wb->host.con)
                                                : (Xl1200CrtMode)wb->prefs.crt_mode;
                char lbl[64];
                snprintf(lbl, sizeof(lbl), "B&W CRT: %s", ui_crt_mode_label(cm));
                if (mu_button_ex(ctx, lbl, 0, 0)) {
                    Xl1200CrtMode next = (Xl1200CrtMode)(((int)cm + 1) % 3);
                    wb->prefs.crt_mode = (int)next;
                    if (wb->host.con) {
                        sdl_console_set_crt_mode(wb->host.con, next);
                    }
                    (void)ui_prefs_save(&wb->prefs, NULL);
                    snprintf(lbl, sizeof(lbl), "B&W CRT: %s", ui_crt_mode_label(next));
                    wb_set_status(wb, lbl);
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            {
                Xl1200ReleaseHotkey hk = wb->host.con ? sdl_console_get_release_hotkey(wb->host.con)
                                                      : (Xl1200ReleaseHotkey)wb->prefs.release_hotkey;
                char lbl[64];
                snprintf(lbl, sizeof(lbl), "Release Hotkey: %.32s",
                         sdl_console_release_hotkey_label(hk));
                if (mu_button_ex(ctx, lbl, 0, 0)) {
                    Xl1200ReleaseHotkey next = (Xl1200ReleaseHotkey)(((int)hk + 1) % 5);
                    wb->prefs.release_hotkey = (int)next;
                    if (wb->host.con) {
                        sdl_console_set_release_hotkey(wb->host.con, next);
                    }
                    (void)ui_prefs_save(&wb->prefs, NULL);
                    snprintf(lbl, sizeof(lbl), "Release Hotkey: %.32s",
                             sdl_console_release_hotkey_label(next));
                    wb_set_status(wb, lbl);
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            if (mu_button_ex(ctx, "Keyboard Reference & Soft-Keys...", 0, 0)) {
                ui_open_window(&wb->win_kbd_sheet, &wb->reopen_kbd_sheet);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "FrameThrower & AVP...", 0, 0)) {
                wb->ft_panel.open = true;
                wb->ft_panel.reopen = true;
                wb->open_menu = TOP_MENU_NONE;
            }
        } else if (wb->open_menu == TOP_MENU_KEYMAP) {
            uint32_t cur_km = wb->host.con ? sdl_console_get_keymap(wb->host.con) : 0U;
            for (uint32_t i = 0U; i < (uint32_t)IVORY_KEYMAP_COUNT; i++) {
                const IvoryKeymapInfo *info = ivory_keymap_info((IvoryKeymapId)i);
                char line[128];
                snprintf(line, sizeof(line), "%c [%s] %s",
                         (i == cur_km) ? '*' : ' ',
                         (info && info->badge_tag) ? info->badge_tag : "?",
                         (info && info->display_name) ? info->display_name : "Unknown");
                mu_push_id(ctx, &i, (int)sizeof(i));
                if (mu_button_ex(ctx, line, 0, 0)) {
                    if (wb->host.con) {
                        sdl_console_set_keymap(wb->host.con, i);
                    }
                    if (wb->host.cfg) {
                        wb->host.cfg->keymap_id = i;
                    }
                    wb->open_menu = TOP_MENU_NONE;
                }
                mu_pop_id(ctx);
            }
        }
        mu_end_window(ctx);
    }
}

/* ========================================================================== *
 * 6. Floating Workbench Windows (§6.3)                                       *
 * ========================================================================== */

static void wb_format_bank_words(const uint32_t bw[IVORY_MERLIN_NUM_MEM_BANKS],
                                 char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    uint32_t main_mw = bw[0] / UINT32_C(1048576);
    uint64_t exp_words = (uint64_t)bw[1] + (uint64_t)bw[2] + (uint64_t)bw[3];
    if (exp_words == 0U) {
        if ((bw[0] % UINT32_C(1048576)) == 0U) {
            snprintf(out, cap, "Main %u MW (Mainboard only)", (unsigned)main_mw);
        } else {
            snprintf(out, cap, "Main %.2f MW (Mainboard only)", (double)bw[0] / 1048576.0);
        }
        return;
    }
    uint32_t exp_mw = (uint32_t)(exp_words / UINT64_C(1048576));
    char exp_list[96];
    exp_list[0] = '\0';
    size_t pos = 0U;
    for (uint32_t i = 1U; i < IVORY_MERLIN_NUM_MEM_BANKS; i++) {
        if (bw[i] == 0U) {
            continue;
        }
        int n = snprintf(exp_list + pos, sizeof(exp_list) - pos, "%sMem%u %u",
                         (pos > 0U) ? ", " : "",
                         (unsigned)(i - 1U),
                         (unsigned)(bw[i] / UINT32_C(1048576)));
        if (n > 0 && (size_t)n < sizeof(exp_list) - pos) {
            pos += (size_t)n;
        }
    }
    snprintf(out, cap, "Main %u MW + Exp %u MW (%.80s)",
             (unsigned)main_mw, (unsigned)exp_mw, exp_list);
}

static void ui_draw_machine_setup(UiWorkbench *wb) {
    if (!wb->win_machine_setup) {
        return;
    }
    if (!wb->setup_staged) {
        wb_sync_setup_from_cfg(wb);
    }
    mu_Context *ctx = &wb->mu;
    const int rh_lbl = wb->large_font ? 25 : 22;
    const int rh_inp = wb->large_font ? 28 : 25;
    const int rh_btn = wb->large_font ? 31 : 27;
    const mu_Rect def_rect = mu_rect(52, 42, wb->large_font ? 920 : 840, wb->large_font ? 810 : 760);
    ui_prepare_window_open(wb, &wb->reopen_machine_setup, "Machine Setup", def_rect);

    if (mu_begin_window(ctx, "Machine Setup", def_rect)) {
        const char *cfg_p = (wb->host.active_config_path && wb->host.active_config_path[0])
                                ? wb->host.active_config_path
                                : "(unsaved)";
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "Profile: %s", path_basename(cfg_p));
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, hdr);

        mu_layout_row(ctx, 4, (int[]){ 132, 88, 114, -1 }, rh_btn);
        if (mu_button(ctx, "Open .scm...")) {
            ui_launch_dialog(wb, DLG_OPEN_CONFIG, 0U, false, k_scm_filters, 2);
        }
        if (mu_button(ctx, "Save")) {
            if (wb->host.active_config_path && wb->host.active_config_path[0] && wb->host.cfg) {
                char err[256] = "";
                wb_stage_setup_to_cfg(wb);
                if (emu_script_save_machine_config(wb->host.cfg, wb->host.active_config_path,
                                                   err, sizeof(err))) {
                    wb_set_status(wb, "Saved config");
                } else {
                    wb_set_status(wb, err[0] ? err : "Save failed");
                }
            } else {
                ui_launch_dialog(wb, DLG_SAVE_CONFIG_AS, 0U, true, k_scm_filters, 2);
            }
        }
        if (mu_button(ctx, "Save As...")) {
            ui_launch_dialog(wb, DLG_SAVE_CONFIG_AS, 0U, true, k_scm_filters, 2);
        }
        if (mu_button(ctx, "Save & Power On")) {
            char err[256] = "";
            wb_stage_setup_to_cfg(wb);
            if (wb->host.active_config_path && wb->host.active_config_path[0] && wb->host.cfg) {
                (void)emu_script_save_machine_config(wb->host.cfg, wb->host.active_config_path,
                                                     err, sizeof(err));
            }
            if (wb->host.apply_identity_and_nvram) {
                (void)wb->host.apply_identity_and_nvram(wb->host.host_ctx, err, sizeof(err));
            }
            if (ui_power_on(wb)) {
                wb->win_machine_setup = false;
            }
        }

        /* Tabs */
        mu_layout_row(ctx, 3, (int[]){ 238, 246, -1 }, rh_btn);
        if (mu_button(ctx, wb->setup_tab == 0 ? "[Identity & NVRAM]" : "Identity & NVRAM")) {
            wb->setup_tab = 0;
        }
        if (mu_button(ctx, wb->setup_tab == 1 ? "[Firmware & Memory]" : "Firmware & Memory")) {
            wb->setup_tab = 1;
        }
        if (mu_button(ctx, wb->setup_tab == 2 ? "[Disks & Storage]" : "Disks & Storage")) {
            wb->setup_tab = 2;
        }

        if (wb->setup_tab == 0) {
            mu_layout_row(ctx, 2, (int[]){ 168, -1 }, rh_inp);
            mu_label(ctx, "Machine Name:");
            mu_textbox(ctx, wb->buf_machine_name, (int)sizeof(wb->buf_machine_name));

            mu_layout_row(ctx, 4, (int[]){ 168, 130, 126, -1 }, rh_inp);
            mu_label(ctx, "Main Serial:");
            mu_textbox(ctx, wb->buf_main_serial, (int)sizeof(wb->buf_main_serial));
            mu_label(ctx, "Mfg Days:");
            mu_textbox(ctx, wb->buf_main_mfg_days, (int)sizeof(wb->buf_main_mfg_days));

            mu_layout_row(ctx, 4, (int[]){ 168, 130, 126, -1 }, rh_inp);
            mu_label(ctx, "I/O #0 Serial:");
            mu_textbox(ctx, wb->buf_io_serial, (int)sizeof(wb->buf_io_serial));
            mu_label(ctx, "I/O Part #:");
            mu_textbox(ctx, wb->buf_io_part, (int)sizeof(wb->buf_io_part));

            mu_layout_row(ctx, 4, (int[]){ 168, 96, 120, -1 }, rh_inp);
            mu_label(ctx, "Main / IO Rev:");
            mu_textbox(ctx, wb->buf_main_rev, (int)sizeof(wb->buf_main_rev));
            mu_textbox(ctx, wb->buf_io_rev, (int)sizeof(wb->buf_io_rev));
            mu_checkbox(ctx, "Sony Monitor", &wb->chk_sony_monitor);

            mu_layout_row(ctx, 3, (int[]){ 168, 220, -1 }, rh_inp);
            mu_label(ctx, "MAC (08:00:05..):");
            mu_textbox(ctx, wb->buf_mac, (int)sizeof(wb->buf_mac));
            if (mu_button(ctx, "Gen Symbolics MAC")) {
                uint64_t t = emu_mono_ns() ^ ((uint64_t)emu_pid() << 16);
                snprintf(wb->buf_mac, sizeof(wb->buf_mac), "08:00:05:%02X:%02X:%02X",
                         (unsigned)((t >> 16) & 0xFFU),
                         (unsigned)((t >> 8) & 0xFFU),
                         (unsigned)(t & 0xFFU));
            }

            mu_layout_row(ctx, 3, (int[]){ 168, -110, -1 }, rh_inp);
            mu_label(ctx, "NVRAM File:");
            mu_textbox(ctx, wb->buf_nvram_path, (int)sizeof(wb->buf_nvram_path));
            if (mu_button(ctx, "Browse...")) {
                ui_launch_dialog(wb, DLG_BROWSE_NVRAM, 0U, false, k_nvram_filters, 2);
            }

            mu_layout_row(ctx, 3, (int[]){ 168, 180, -1 }, rh_btn);
            if (mu_checkbox(ctx, "Historical RTC", &wb->chk_rtc_historical) &&
                wb->chk_rtc_historical) {
                wb->chk_rtc_y2k_shift = 0;
            }
            mu_textbox(ctx, wb->buf_rtc_year, (int)sizeof(wb->buf_rtc_year));
            if (mu_button(ctx, "Save NVRAM Now")) {
                char err[256] = "";
                wb_stage_setup_to_cfg(wb);
                if (wb->host.save_nvram_now) {
                    if (wb->host.save_nvram_now(wb->host.host_ctx, err, sizeof(err))) {
                        wb_set_status(wb, "Saved NVRAM");
                    } else {
                        wb_set_status(wb, err[0] ? err : "NVRAM save failed");
                    }
                }
            }

            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_inp);
            if (mu_checkbox(ctx, "-28y Y2K shift (Genera 8.3)", &wb->chk_rtc_y2k_shift)) {
                if (wb->chk_rtc_y2k_shift) {
                    wb->chk_rtc_historical = 0;
                }
                wb_stage_setup_to_cfg(wb);
                if (wb->host.board) {
                    wb_lock(wb);
                    wb->host.board->nvram.time_offset_sec =
                        wb->host.cfg ? wb->host.cfg->identity.rtc_offset_sec : 0;
                    wb_unlock(wb);
                }
                wb_set_status(wb, wb->chk_rtc_y2k_shift
                                      ? "RTC offset: -28y Y2K shift (-883612800 s)"
                                      : "RTC offset: Host UTC (0 s)");
            }
        } else if (wb->setup_tab == 1) {
            mu_layout_row(ctx, 3, (int[]){ 156, -110, -1 }, rh_inp);
            mu_label(ctx, "Boot PROM low:");
            mu_push_id(ctx, "rom_lo", 6);
            mu_textbox(ctx, wb->buf_rom_path, (int)sizeof(wb->buf_rom_path));
            if (mu_button(ctx, "Browse...")) {
                ui_launch_dialog(wb, DLG_BROWSE_ROM, 0U, false, k_rom_filters, 2);
            }
            mu_pop_id(ctx);

            mu_layout_row(ctx, 3, (int[]){ 156, -110, -1 }, rh_inp);
            mu_label(ctx, "Boot PROM high:");
            mu_push_id(ctx, "rom_hi", 6);
            mu_textbox(ctx, wb->buf_rom_hi_path, (int)sizeof(wb->buf_rom_hi_path));
            if (mu_button(ctx, "Browse...")) {
                ui_launch_dialog(wb, DLG_BROWSE_ROM_HI, 0U, false, k_rom_filters, 2);
            }
            mu_pop_id(ctx);

            mu_layout_row(ctx, 2, (int[]){ -210, -1 }, rh_lbl);
            mu_label(ctx, "Low = 115988 (or combined rom.dump); high = 115989.");
            if (mu_button(ctx, "Save as Default ROMs")) {
                snprintf(wb->prefs.default_rom_low, sizeof(wb->prefs.default_rom_low),
                         "%.511s", wb->buf_rom_path);
                snprintf(wb->prefs.default_rom_hi, sizeof(wb->prefs.default_rom_hi),
                         "%.511s", wb->buf_rom_hi_path);
                snprintf(wb->prefs.default_kernel, sizeof(wb->prefs.default_kernel),
                         "%.511s", wb->buf_kernel_path);
                if (ui_prefs_save(&wb->prefs, NULL)) {
                    wb_set_status(wb, "Saved default ROM paths to prefs.scm");
                } else {
                    wb_set_status(wb, "Failed to save prefs.scm");
                }
            }

            mu_layout_row(ctx, 3, (int[]){ 156, -110, -1 }, rh_inp);
            mu_label(ctx, "IFEP Kernel:");
            mu_textbox(ctx, wb->buf_kernel_path, (int)sizeof(wb->buf_kernel_path));
            if (mu_button(ctx, "Browse...")) {
                ui_launch_dialog(wb, DLG_BROWSE_KERNEL, 0U, false, k_rom_filters, 2);
            }

            static const int k_ram_presets[8] = { 8, 12, 16, 20, 32, 64, 128, 256 };
            mu_layout_row(ctx, 5, (int[]){ 156, 86, 86, 86, 86 }, rh_btn);
            mu_label(ctx, "RAM Size:");
            for (int ri = 0; ri < 4; ri++) {
                char blbl[20];
                snprintf(blbl, sizeof(blbl),
                         (wb->setup_ram_mw == k_ram_presets[ri]) ? "[%d MW]" : "%d MW",
                         k_ram_presets[ri]);
                if (mu_button(ctx, blbl)) {
                    wb->setup_ram_mw = k_ram_presets[ri];
                }
            }
            mu_layout_row(ctx, 5, (int[]){ 156, 86, 86, 86, 86 }, rh_btn);
            mu_label(ctx, "");
            for (int ri = 4; ri < 8; ri++) {
                char blbl[20];
                snprintf(blbl, sizeof(blbl),
                         (wb->setup_ram_mw == k_ram_presets[ri]) ? "[%d MW]" : "%d MW",
                         k_ram_presets[ri]);
                if (mu_button(ctx, blbl)) {
                    wb->setup_ram_mw = k_ram_presets[ri];
                }
            }
            {
                uint32_t sel_mw = (wb->setup_ram_mw >= 1 &&
                                   wb->setup_ram_mw <= (int)IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                                      ? (uint32_t)wb->setup_ram_mw
                                      : 8U;
                uint32_t sel_bw[IVORY_MERLIN_NUM_MEM_BANKS];
                ivory_mem_compute_bank_split(sel_mw * UINT32_C(1048576), sel_bw);
                char split_buf[160];
                wb_format_bank_words(sel_bw, split_buf, sizeof(split_buf));
                {
                    int nb = (wb->setup_io_boards >= 1 &&
                              wb->setup_io_boards <= (int)EMU_MACHINE_MAX_IO_BOARDS)
                                 ? wb->setup_io_boards
                                 : 1;
                    char io_lbl[48];
                    snprintf(io_lbl, sizeof(io_lbl), "I/O Boards: %d (%s)",
                             nb, (nb == 1) ? "IO0" : (nb == 2) ? "IO0+IO1" : "IO0+IO1+IO2");
                    mu_layout_row(ctx, 3, (int[]){ 156, -210, -1 }, rh_lbl);
                    mu_label(ctx, "Memory Banks:");
                    mu_label(ctx, split_buf);
                    if (mu_button(ctx, io_lbl)) {
                        wb->setup_io_boards = (nb % (int)EMU_MACHINE_MAX_IO_BOARDS) + 1;
                    }
                }

                if (wb->host.mem && wb->host.dbg && !wb->host.dbg->powered_off) {
                    uint32_t live_bw[IVORY_MERLIN_NUM_MEM_BANKS] = { 0U, 0U, 0U, 0U };
                    wb_lock(wb);
                    uint64_t live_total = ivory_mem_total_words(wb->host.mem);
                    for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
                        uint32_t dummy_pma = 0U;
                        (void)ivory_mem_bank_info(wb->host.mem, bi, &dummy_pma, &live_bw[bi]);
                    }
                    wb_unlock(wb);
                    if (live_total != (uint64_t)sel_mw * UINT64_C(1048576)) {
                        char live_split[160];
                        char live_lbl[200];
                        wb_format_bank_words(live_bw, live_split, sizeof(live_split));
                        snprintf(live_lbl, sizeof(live_lbl), "%.150s (pending Cold Reset)",
                                 live_split);
                        mu_layout_row(ctx, 2, (int[]){ 156, -1 }, rh_lbl);
                        mu_label(ctx, "Live Banks:");
                        mu_label(ctx, live_lbl);
                    }
                }
            }

            mu_layout_row(ctx, 2, (int[]){ 340, -1 }, rh_inp);
            mu_checkbox(ctx, "Realtime Microsecond Clock", &wb->chk_realtime_clock);
            mu_checkbox(ctx, "CPU Idle-Yield Power Saving", &wb->chk_idle_yield);
            mu_layout_row(ctx, 2, (int[]){ 340, -1 }, rh_inp);
            mu_checkbox(ctx, "Overscan Trim (1024x846)", &wb->chk_overscan_trim);
            {
                int chk_typematic = (wb->host.con && wb->host.con->console_typematic) ? 1 : 0;
                if (mu_checkbox(ctx, "Host Key Repeat (Typematic)", &chk_typematic) &&
                    wb->host.con) {
                    wb_lock(wb);
                    wb->host.con->console_typematic = (chk_typematic != 0);
                    wb_unlock(wb);
                    wb_set_status(wb, chk_typematic
                                          ? "Keyboard: Host typematic repeat enabled"
                                          : "Keyboard: Authentic SLB (repeat suppressed)");
                }
            }

            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, "VMEbus Expansion Cards (applied on Cold Reset / Power On):");
            /* Keep Univision at left col row 1 (y=518) and IVPV at left col row 2 (y=549) */
            mu_layout_row(ctx, 2, (int[]){ 360, -1 }, rh_inp);
            mu_checkbox(ctx, "Univision UDC-3400 Color (0x90000000)", &wb->chk_vme_univision);
            if (mu_checkbox(ctx, "FrameThrower Color Board", &wb->chk_vme_framethrower)) {
                if (!wb->chk_vme_framethrower) {
                    wb->chk_color_primary = 0;
                }
            }
            mu_layout_row(ctx, 3, (int[]){ 360, 200, -1 }, rh_inp);
            mu_checkbox(ctx, "IVPV Paravirtual (VME 0xFE000000)", &wb->chk_vme_ivpv);
            if (mu_checkbox(ctx, "Color Primary (CCU)", &wb->chk_color_primary) &&
                wb->chk_color_primary) {
                wb->chk_vme_framethrower = 1;
            }
            {
                const char *ft_blbl = (wb->setup_ft_boards == 4) ? "FT: 4 Boards"
                                      : (wb->setup_ft_boards == 1) ? "FT: 1 Board"
                                                                   : "FT: Auto (4B/1B)";
                if (mu_button(ctx, ft_blbl)) {
                    wb->setup_ft_boards = (wb->setup_ft_boards == 0) ? 4
                                          : (wb->setup_ft_boards == 4) ? 1 : 0;
                }
            }
            mu_layout_row(ctx, 3, (int[]){ 200, 180, -1 }, rh_inp);
            {
                const char *ft_mlbl = (wb->setup_ft_mode == (int)FT_MODE_HLE) ? "FT Mode: HLE (Legacy)"
                                    : (wb->setup_ft_mode == (int)FT_MODE_LLE) ? "FT Mode: LLE"
                                                                              : "FT Mode: Auto (LLE)";
                if (mu_button(ctx, ft_mlbl)) {
                    wb->setup_ft_mode = (wb->setup_ft_mode == (int)FT_MODE_AUTO) ? (int)FT_MODE_LLE
                                      : (wb->setup_ft_mode == (int)FT_MODE_LLE)  ? (int)FT_MODE_HLE
                                                                                 : (int)FT_MODE_AUTO;
                }
            }
            mu_checkbox(ctx, "FT Strict Hazards", &wb->chk_ft_strict);
            mu_checkbox(ctx, "FT FPU (TMS34082)", &wb->chk_ft_fpu);
            {
                const char *avp_lbl =
                    (wb->setup_ft_avp_mask == FT_AVP_MASK_NTSC)      ? "FT AVP: NTSC/PAL" :
                    (wb->setup_ft_avp_mask == FT_AVP_MASK_601)       ? "FT AVP: 601" :
                    (wb->setup_ft_avp_mask == FT_AVP_MASK_UNIVERSAL) ? "FT AVP: Universal" :
                    (wb->setup_ft_avp_mask == FT_AVP_MASK_ALL)       ? "FT AVP: All 3" :
                    (wb->setup_ft_avp_mask != 0U)                    ? "FT AVP: Custom" :
                                                                       "FT AVP: None";
                mu_layout_row(ctx, 3, (int[]){ 150, 72, -1 }, rh_btn);
                if (mu_button(ctx, avp_lbl)) {
                    wb->setup_ft_avp_mask =
                        (wb->setup_ft_avp_mask == FT_AVP_MASK_NONE)      ? FT_AVP_MASK_NTSC :
                        (wb->setup_ft_avp_mask == FT_AVP_MASK_NTSC)      ? FT_AVP_MASK_601 :
                        (wb->setup_ft_avp_mask == FT_AVP_MASK_601)       ? FT_AVP_MASK_UNIVERSAL :
                        (wb->setup_ft_avp_mask == FT_AVP_MASK_UNIVERSAL) ? FT_AVP_MASK_ALL :
                                                                           FT_AVP_MASK_NONE;
                }
                if (mu_button(ctx, "Src..")) {
                    if (wb->buf_ft_video_in[0] == '\0' || strcmp(wb->buf_ft_video_in, "bars") == 0) {
                        snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "gradient");
                    } else if (strcmp(wb->buf_ft_video_in, "gradient") == 0) {
                        FtCameraInfo cams[8];
                        size_t ncams = ft_video_in_list_cameras(cams, 8U);
                        if (ncams > 0U) {
                            snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "camera:0");
                        } else {
                            snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "camera");
                        }
                    } else if (strncmp(wb->buf_ft_video_in, "camera:", 7U) == 0) {
                        FtCameraInfo cams[8];
                        size_t ncams = ft_video_in_list_cameras(cams, 8U);
                        uint32_t cur = (uint32_t)strtoul(wb->buf_ft_video_in + 7, NULL, 10);
                        if (ncams > 1U && cur + 1U < (uint32_t)ncams) {
                            snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in),
                                     "camera:%u", cur + 1U);
                        } else {
                            snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in),
                                     "tcp-listen:9000");
                        }
                    } else if (strcmp(wb->buf_ft_video_in, "camera") == 0) {
                        snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "tcp-listen:9000");
                    } else {
                        snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "bars");
                    }
                }
                mu_textbox(ctx, wb->buf_ft_video_in, (int)sizeof(wb->buf_ft_video_in));
            }
            {
                char ft_live[160];
                if (wb_format_ft_live_status(wb, ft_live, sizeof(ft_live), false)) {
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    mu_label(ctx, ft_live);
                }
            }
            mu_layout_row(ctx, 2, (int[]){ 360, -1 }, rh_inp);
            mu_checkbox(ctx, "IVFB Linear Color (VME 0xF8000000)", &wb->chk_vme_ivfb);
            {
                char hlbl[40];
                int nh = (wb->setup_ivfb_heads >= 1 && wb->setup_ivfb_heads <= 4)
                             ? wb->setup_ivfb_heads
                             : 1;
                snprintf(hlbl, sizeof(hlbl), "IVFB Heads: %d (cycle)", nh);
                if (mu_button(ctx, hlbl)) {
                    wb->setup_ivfb_heads = (nh % 4) + 1;
                }
            }
            mu_layout_row(ctx, 2, (int[]){ 156, -1 }, rh_inp);
            mu_label(ctx, "PV HOST: Root Dir:");
            mu_textbox(ctx, wb->buf_pv_host_dir, (int)sizeof(wb->buf_pv_host_dir));
            mu_layout_row(ctx, 2, (int[]){ 156, -1 }, rh_inp);
            mu_label(ctx, "PV RPC Sidecar:");
            mu_textbox(ctx, wb->buf_pv_rpc_socket, (int)sizeof(wb->buf_pv_rpc_socket));

            {
                bool muted = wb_is_audio_muted(wb);
                uint8_t cur_vol = wb_get_audio_volume(wb);
                mu_push_id(ctx, "audio_vol", 9);
                mu_layout_row(ctx, 6, (int[]){ 156, 72, 68, 68, 76, -1 }, rh_btn);
                mu_label(ctx, "Console Audio:");
                if (mu_button(ctx, muted ? "[Mute]" : "Mute")) {
                    wb_set_audio_muted(wb, !muted);
                    wb_set_status(wb, !muted ? "Console Audio: Muted" : "Console Audio: Unmuted");
                }
                static const uint8_t k_vol_presets[3] = { 25U, 60U, 100U };
                for (int vi = 0; vi < 3; vi++) {
                    char vlbl[16];
                    bool sel = (!muted && cur_vol == k_vol_presets[vi]);
                    snprintf(vlbl, sizeof(vlbl), sel ? "[%u%%]" : "%u%%",
                             (unsigned)k_vol_presets[vi]);
                    if (mu_button(ctx, vlbl)) {
                        wb_set_audio_muted(wb, false);
                        wb_set_audio_volume(wb, k_vol_presets[vi]);
                        char sm[64];
                        snprintf(sm, sizeof(sm), "Console Audio: Volume %u%%",
                                 (unsigned)k_vol_presets[vi]);
                        wb_set_status(wb, sm);
                    }
                }
                if (mu_button(ctx, "Test Beep")) {
                    Xl1200Audio *audio = wb_audio(wb);
                    if (audio != NULL) {
                        sdl_audio_test_beep(audio, XL1200_AUDIO_TEST_BEEP_MS);
                        wb_set_status(wb, "Console Audio: Test beep");
                    } else {
                        wb_set_status(wb, "Console Audio unavailable");
                    }
                }
                mu_pop_id(ctx);
            }
        } else {
            /* Count attached entries per bus for tab badges */
            uint32_t cnt_bus[4] = { 0U, 0U, 0U, 0U };
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
                if (wb->setup_scsi[i].kind != SCSI_DEV_NONE && wb->setup_scsi[i].path[0] != '\0') {
                    cnt_bus[0]++;
                }
                if (wb->setup_io1_scsi[i].kind != SCSI_DEV_NONE && wb->setup_io1_scsi[i].path[0] != '\0') {
                    cnt_bus[2]++;
                }
            }
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
                if (wb->setup_esdi[i].kind != SCSI_DEV_NONE && wb->setup_esdi[i].path[0] != '\0') {
                    cnt_bus[1]++;
                }
                if (wb->setup_io1_esdi[i].kind != SCSI_DEV_NONE && wb->setup_io1_esdi[i].path[0] != '\0') {
                    cnt_bus[3]++;
                }
            }

            int eff_io_boards = (wb->setup_io_boards >= 1 &&
                                 wb->setup_io_boards <= (int)EMU_MACHINE_MAX_IO_BOARDS)
                                    ? wb->setup_io_boards
                                    : 1;
            if (eff_io_boards < 2 && wb->setup_disk_bus >= 2) {
                wb->setup_disk_bus = 0;
            }

            /* Dynamic bus selector reflecting configured I/O Boards (1..3) */
            if (eff_io_boards < 2) {
                mu_layout_row(ctx, 3, (int[]){ 154, 154, -1 }, rh_btn);
                {
                    static const char *const k_bus_names[2] = { "IO0 SCSI", "IO0 ESDI" };
                    for (int b = 0; b < 2; b++) {
                        char blbl[32];
                        if (wb->setup_disk_bus == b) {
                            snprintf(blbl, sizeof(blbl), "[%s (%u)]", k_bus_names[b], (unsigned)cnt_bus[b]);
                        } else {
                            snprintf(blbl, sizeof(blbl), "%s (%u)", k_bus_names[b], (unsigned)cnt_bus[b]);
                        }
                        if (mu_button(ctx, blbl)) {
                            wb->setup_disk_bus = b;
                        }
                    }
                    if (mu_button(ctx, "+ Enable IO1 (SCSI/ESDI)")) {
                        wb->setup_io_boards = 2;
                        wb->setup_disk_bus = 2;
                    }
                }
            } else {
                mu_layout_row(ctx, 4, (int[]){ 154, 154, 154, -1 }, rh_btn);
                {
                    static const char *const k_bus_names[4] = {
                        "IO0 SCSI", "IO0 ESDI", "IO1 SCSI", "IO1 ESDI"
                    };
                    for (int b = 0; b < 4; b++) {
                        char blbl[32];
                        if (wb->setup_disk_bus == b) {
                            snprintf(blbl, sizeof(blbl), "[%s (%u)]", k_bus_names[b], (unsigned)cnt_bus[b]);
                        } else {
                            snprintf(blbl, sizeof(blbl), "%s (%u)", k_bus_names[b], (unsigned)cnt_bus[b]);
                        }
                        if (mu_button(ctx, blbl)) {
                            wb->setup_disk_bus = b;
                        }
                    }
                }
            }

            bool is_esdi = (wb->setup_disk_bus == 1 || wb->setup_disk_bus == 3);
            bool is_io1 = (wb->setup_disk_bus == 2 || wb->setup_disk_bus == 3);
            char bus_hint[160];
            if (wb->setup_disk_bus == 0) {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 0 SCSI Targets 0..6 (FEP7..13) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth only)" : "");
            } else if (wb->setup_disk_bus == 1) {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 0 DP8466 ESDI Drives 1..7 (FEP0..6) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth only)" : "");
            } else if (wb->setup_disk_bus == 2) {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 1 SCSI Targets 0..6 (FEP23..29) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth only)" : "");
            } else {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 1 DP8466 ESDI Drives 1..7 (FEP16..22) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth only)" : "");
            }
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, bus_hint);

            mu_layout_row(ctx, 2, (int[]){ 238, -1 }, rh_btn);
            if (mu_button(ctx, "Apply Disk Changes Live")) {
                ui_apply_setup_scsi_live(wb);
            }
            if (mu_button(ctx, "Open Disk & Image Tools...")) {
                ui_open_window(&wb->win_media_manager, &wb->reopen_media_manager);
            }

            EmuMachineScsiCfg *bus_arr = (wb->setup_disk_bus == 0) ? wb->setup_scsi
                                       : (wb->setup_disk_bus == 1) ? wb->setup_esdi
                                       : (wb->setup_disk_bus == 2) ? wb->setup_io1_scsi
                                                                   : wb->setup_io1_esdi;
            uint8_t bus_cnt = is_esdi ? (uint8_t)EMU_MACHINE_MAX_ESDI : (uint8_t)EMU_MACHINE_MAX_SCSI;
            for (uint8_t tid = 0U; tid < bus_cnt; tid++) {
                EmuMachineScsiCfg *sc = &bus_arr[tid];
                bool live_ovl = false;
                uint32_t live_ovl_blocks = 0U;
                if (wb->setup_disk_bus == 0 && wb->host.board) {
                    wb_lock(wb);
                    const ScsiDiskTarget *lt = &wb->host.board->scsi.targets[tid];
                    live_ovl = lt->attached && lt->overlay_enabled;
                    live_ovl_blocks = lt->overlay_count;
                    wb_unlock(wb);
                }

                char id_lbl[24];
                if (is_esdi) {
                    uint32_t fep_u = is_io1 ? (16U + tid) : (uint32_t)tid;
                    snprintf(id_lbl, sizeof(id_lbl), "ID %u (F%u)", (unsigned)(tid + 1U), (unsigned)fep_u);
                } else {
                    uint32_t fep_u = is_io1 ? (23U + tid) : (7U + tid);
                    snprintf(id_lbl, sizeof(id_lbl), "ID %u (F%u)", (unsigned)tid, (unsigned)fep_u);
                }

                const char *kind_lbl = is_esdi
                                     ? ((sc->kind == SCSI_DEV_DISK) ? "ESDI" : "Empty")
                                     : ((sc->kind == SCSI_DEV_DISK)  ? "Disk"
                                      : (sc->kind == SCSI_DEV_CDROM) ? "CD-ROM"
                                      : (sc->kind == SCSI_DEV_TAPE)  ? "Tape"
                                                                     : "Empty");
                const char *mode_lbl = "--";
                if (sc->kind == SCSI_DEV_DISK) {
                    mode_lbl = sc->overlay_enabled ? "Ovl" : (sc->read_only ? "RO" : "RW");
                } else if (sc->kind == SCSI_DEV_CDROM) {
                    mode_lbl = "RO";
                } else if (sc->kind == SCSI_DEV_TAPE) {
                    mode_lbl = sc->read_only ? "RO" : "RW";
                }

                uint8_t row_id = (uint8_t)(((wb->setup_disk_bus & 3) << 4) | (tid & 0x0F));
                mu_push_id(ctx, &row_id, (int)sizeof(row_id));
                int w_id = wb->large_font ? 102 : 90;
                int w_kind = wb->large_font ? 90 : 76;
                int w_mode = wb->large_font ? 62 : 54;
                int w_browse = wb->large_font ? 104 : 92;
                int w_tail = wb->large_font ? -186 : -166;
                mu_layout_row(ctx, 6, (int[]){ w_id, w_kind, w_mode, w_tail, w_browse, -1 }, rh_inp);
                mu_label(ctx, id_lbl);

                if (mu_button(ctx, kind_lbl)) {
                    if (is_esdi) {
                        sc->kind = (sc->kind == SCSI_DEV_NONE) ? SCSI_DEV_DISK : SCSI_DEV_NONE;
                        sc->read_only = false;
                        sc->overlay_enabled = false;
                    } else if (sc->kind == SCSI_DEV_NONE) {
                        sc->kind = SCSI_DEV_DISK;
                        sc->read_only = false;
                        sc->overlay_enabled = false;
                    } else if (sc->kind == SCSI_DEV_DISK) {
                        sc->kind = SCSI_DEV_CDROM;
                        sc->read_only = true;
                        sc->overlay_enabled = false;
                    } else if (sc->kind == SCSI_DEV_CDROM) {
                        sc->kind = SCSI_DEV_TAPE;
                        sc->read_only = false;
                        sc->overlay_enabled = false;
                    } else {
                        sc->kind = SCSI_DEV_NONE;
                        sc->read_only = false;
                        sc->overlay_enabled = false;
                    }
                }

                if (sc->kind == SCSI_DEV_DISK) {
                    if (mu_button(ctx, mode_lbl)) {
                        if (!sc->read_only && !sc->overlay_enabled) {
                            sc->read_only = true;
                        } else if (sc->read_only) {
                            sc->read_only = false;
                            sc->overlay_enabled = true;
                        } else {
                            sc->overlay_enabled = false;
                            sc->read_only = false;
                        }
                    }
                } else if (sc->kind == SCSI_DEV_TAPE) {
                    if (mu_button(ctx, mode_lbl)) {
                        sc->read_only = !sc->read_only;
                    }
                } else {
                    mu_label(ctx, mode_lbl);
                }

                int tb_res = mu_textbox(ctx, sc->path, (int)sizeof(sc->path));
                if ((tb_res & MU_RES_CHANGE) != 0 && sc->path[0] != '\0' &&
                    sc->kind == SCSI_DEV_NONE) {
                    if (is_esdi) {
                        sc->kind = SCSI_DEV_DISK;
                    } else {
                        sc->kind = infer_scsi_kind_for_path(tid, sc->path);
                        if (sc->kind == SCSI_DEV_CDROM) {
                            sc->read_only = true;
                            sc->overlay_enabled = false;
                        }
                    }
                    if (is_io1 && wb->setup_io_boards < 2) {
                        wb->setup_io_boards = 2;
                    }
                }

                if (mu_button(ctx, "Browse...")) {
                    const SDL_DialogFileFilter *flt = k_disk_filters;
                    if (!is_esdi) {
                        if (sc->kind == SCSI_DEV_CDROM || (sc->kind == SCSI_DEV_NONE && tid == 4U)) {
                            flt = k_cd_filters;
                        } else if (sc->kind == SCSI_DEV_TAPE || (sc->kind == SCSI_DEV_NONE && tid == 5U)) {
                            flt = k_tape_filters;
                        }
                    }
                    ui_launch_dialog(wb, DLG_SETUP_SCSI_PATH, row_id, false, flt, 2);
                }
                if (mu_button(ctx, "Clear")) {
                    sc->kind = SCSI_DEV_NONE;
                    sc->path[0] = '\0';
                    sc->overlay_path[0] = '\0';
                    sc->read_only = false;
                    sc->overlay_enabled = false;
                }

                if (sc->kind == SCSI_DEV_DISK && sc->overlay_enabled) {
                    mu_push_id(ctx, "ovl", 3);
                    int w_ovl_lbl = wb->large_font ? 196 : 172;
                    mu_layout_row(ctx, 4, (int[]){ w_ovl_lbl, w_tail, w_browse, -1 }, rh_inp);
                    mu_label(ctx, "  Overlay (.ovl):");
                    mu_textbox(ctx, sc->overlay_path, (int)sizeof(sc->overlay_path));
                    if (mu_button(ctx, "Browse...")) {
                        ui_launch_dialog(wb, DLG_SETUP_SCSI_OVERLAY, row_id, true, k_overlay_filters, 2);
                    }
                    if (mu_button(ctx, "Auto")) {
                        sc->overlay_path[0] = '\0';
                    }
                    mu_pop_id(ctx);
                }

                if (live_ovl) {
                    char ovl_lbl[96];
                    snprintf(ovl_lbl, sizeof(ovl_lbl), "  Live overlay active: %u dirty blocks",
                             (unsigned)live_ovl_blocks);
                    mu_push_id(ctx, "live_ovl", 8);
                    mu_layout_row(ctx, 3, (int[]){ -250, 120, -1 }, rh_inp);
                    mu_label(ctx, ovl_lbl);
                    bool arm_c = (wb->confirm_commit_tid == (int)tid);
                    if (mu_button(ctx, arm_c ? "Sure Commit?" : "Commit Ovl")) {
                        if (!arm_c) {
                            wb->confirm_commit_tid = (int)tid;
                            wb->confirm_reset_tid = -1;
                        } else {
                            char err[256] = "";
                            wb_lock(wb);
                            IvoryStatus st = scsi_overlay_commit_to_base(wb->host.dbg,
                                                                         wb->host.board,
                                                                         tid, err, sizeof(err));
                            wb_unlock(wb);
                            wb->confirm_commit_tid = -1;
                            wb_set_status(wb, (st == IVORY_OK) ? "Committed overlay to base"
                                                               : (err[0] ? err : "Commit failed"));
                        }
                    }
                    bool arm_r = (wb->confirm_reset_tid == (int)tid);
                    if (mu_button(ctx, arm_r ? "Sure Reset?" : "Reset Ovl")) {
                        if (!arm_r) {
                            wb->confirm_reset_tid = (int)tid;
                            wb->confirm_commit_tid = -1;
                        } else {
                            char err[256] = "";
                            wb_lock(wb);
                            IvoryStatus st = scsi_overlay_reset(wb->host.dbg,
                                                                wb->host.board,
                                                                tid, err, sizeof(err));
                            wb_unlock(wb);
                            wb->confirm_reset_tid = -1;
                            wb_set_status(wb, (st == IVORY_OK) ? "Overlay reset"
                                                               : (err[0] ? err : "Reset failed"));
                        }
                    }
                    mu_pop_id(ctx);
                }
                mu_pop_id(ctx);
            }
        }

        mu_end_window(ctx);
    } else {
        wb->win_machine_setup = false;
    }
}

static void ui_draw_media_manager(UiWorkbench *wb) {
    if (!wb->win_media_manager) {
        return;
    }
    mu_Context *ctx = &wb->mu;
    const int rh_lbl = wb->large_font ? 25 : 22;
    const int rh_inp = wb->large_font ? 28 : 25;
    const int rh_btn = wb->large_font ? 31 : 27;
    const mu_Rect def_rect = mu_rect(64, 48, wb->large_font ? 880 : 820, wb->large_font ? 760 : 700);
    ui_prepare_window_open(wb, &wb->reopen_media_manager, "Disk & Image Tools", def_rect);

    if (mu_begin_window(ctx, "Disk & Image Tools", def_rect)) {
        mu_layout_row(ctx, 2, (int[]){ -230, -1 }, rh_btn);
        mu_label(ctx, "Disk assignments live in Machine Setup -> Disks & Storage.");
        if (mu_button(ctx, "Configure Disks & Storage...")) {
            ui_open_setup_tab(wb, 2);
        }

        {
            uint32_t eff_io = (wb->host.cfg && wb->host.cfg->io_boards >= 1U &&
                               wb->host.cfg->io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                                  ? wb->host.cfg->io_boards
                                  : 1U;
            if (wb->host.board && wb->host.core_loader && wb->host.core_loader->api &&
                wb->host.core_loader->api->merlin_io_slot_enabled) {
                wb_lock(wb);
                if (wb->host.core_loader->api->merlin_io_slot_enabled(wb->host.board, 2U)) {
                    eff_io = 3U;
                } else if (wb->host.core_loader->api->merlin_io_slot_enabled(wb->host.board, 1U) &&
                           eff_io < 2U) {
                    eff_io = 2U;
                }
                wb_unlock(wb);
            }
            char hdr_lbl[128];
            snprintf(hdr_lbl, sizeof(hdr_lbl),
                     "Attached Storage Status (%u I/O Board%s: %s)",
                     (unsigned)eff_io, (eff_io == 1U) ? "" : "s",
                     (eff_io == 1U) ? "IO0 SCSI/ESDI"
                   : (eff_io == 2U) ? "IO0 + IO1 SCSI/ESDI"
                                    : "IO0 + IO1 Storage, IO2 Eth");
            if (mu_header_ex(ctx, hdr_lbl, MU_OPT_EXPANDED)) {
                int attached_count = 0;
                for (uint8_t tid = 0U; tid < WD33C93_MAX_TARGETS; tid++) {
                    bool attached = false;
                    ScsiDeviceKind kind = SCSI_DEV_NONE;
                    bool ro = false;
                    bool ovl = false;
                    uint32_t ovl_blocks = 0U;
                    uint64_t size_bytes = 0U;
                    char base_p[512] = "";

                    if (wb->host.board) {
                        wb_lock(wb);
                        const ScsiDiskTarget *t = &wb->host.board->scsi.targets[tid];
                        attached = t->attached;
                        kind = t->kind;
                        ro = t->read_only;
                        ovl = t->overlay_enabled;
                        ovl_blocks = t->overlay_count;
                        size_bytes = t->size_bytes;
                        if (wb->host.dbg) {
                            snprintf(base_p, sizeof(base_p), "%s", wb->host.dbg->scsi_base_paths[tid]);
                        }
                        wb_unlock(wb);
                    }
                    if (!attached) {
                        continue;
                    }
                    attached_count++;

                    const char *kstr = kind == SCSI_DEV_CDROM ? "CD-ROM"
                                     : kind == SCSI_DEV_TAPE  ? "Tape"
                                                              : "Disk";
                    char row_lbl[200];
                    if (ovl) {
                        snprintf(row_lbl, sizeof(row_lbl), "IO0 SCSI %u (F%u) %-6s %.64s [OVL:%u blk, %" PRIu64 "MB]",
                                 (unsigned)tid, (unsigned)(7U + tid), kstr,
                                 path_basename(base_p), (unsigned)ovl_blocks,
                                 size_bytes / (UINT64_C(1024) * UINT64_C(1024)));
                    } else {
                        snprintf(row_lbl, sizeof(row_lbl), "IO0 SCSI %u (F%u) %-6s %.64s [%s, %" PRIu64 "MB]",
                                 (unsigned)tid, (unsigned)(7U + tid), kstr,
                                 path_basename(base_p), ro ? "RO" : "RW",
                                 size_bytes / (UINT64_C(1024) * UINT64_C(1024)));
                    }

                    mu_push_id(ctx, &tid, (int)sizeof(tid));
                    if (ovl) {
                        mu_layout_row(ctx, 3, (int[]){ -250, 120, -1 }, rh_inp);
                        mu_label(ctx, row_lbl);
                        bool arm_c = (wb->confirm_commit_tid == (int)tid);
                        if (mu_button(ctx, arm_c ? "Sure Commit?" : "Commit Ovl")) {
                            if (!arm_c) {
                                wb->confirm_commit_tid = (int)tid;
                                wb->confirm_reset_tid = -1;
                            } else {
                                char err[256] = "";
                                wb_lock(wb);
                                IvoryStatus st = scsi_overlay_commit_to_base(wb->host.dbg,
                                                                             wb->host.board,
                                                                             tid, err, sizeof(err));
                                wb_unlock(wb);
                                wb->confirm_commit_tid = -1;
                                wb_set_status(wb, (st == IVORY_OK) ? "Committed overlay to base"
                                                                   : (err[0] ? err : "Commit failed"));
                            }
                        }
                        bool arm_r = (wb->confirm_reset_tid == (int)tid);
                        if (mu_button(ctx, arm_r ? "Sure Reset?" : "Reset Ovl")) {
                            if (!arm_r) {
                                wb->confirm_reset_tid = (int)tid;
                                wb->confirm_commit_tid = -1;
                            } else {
                                char err[256] = "";
                                wb_lock(wb);
                                IvoryStatus st = scsi_overlay_reset(wb->host.dbg,
                                                                    wb->host.board,
                                                                    tid, err, sizeof(err));
                                wb_unlock(wb);
                                wb->confirm_reset_tid = -1;
                                wb_set_status(wb, (st == IVORY_OK) ? "Overlay reset"
                                                                   : (err[0] ? err : "Reset failed"));
                            }
                        }
                    } else {
                        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                        mu_label(ctx, row_lbl);
                    }
                    mu_pop_id(ctx);
                }
                if (wb->host.cfg) {
                    /* IO0 ESDI Drives 1..7 */
                    for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                        const EmuMachineScsiCfg *ec = &wb->host.cfg->esdi[i];
                        if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                            continue;
                        }
                        attached_count++;
                        char row_lbl[200];
                        snprintf(row_lbl, sizeof(row_lbl), "IO0 ESDI %u (F%u) Disk   %.64s [%s]",
                                 (unsigned)(i + 1U), (unsigned)i, path_basename(ec->path),
                                 ec->overlay_enabled ? "OVL" : (ec->read_only ? "RO" : "RW"));
                        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                        mu_label(ctx, row_lbl);
                    }
                    /* IO1 SCSI & IO1 ESDI when I/O Boards >= 2 */
                    if (eff_io >= 2U) {
                        for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
                            const EmuMachineScsiCfg *sc = &wb->host.cfg->io1_scsi[tid];
                            if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                                continue;
                            }
                            attached_count++;
                            const char *kstr = sc->kind == SCSI_DEV_CDROM ? "CD-ROM"
                                             : sc->kind == SCSI_DEV_TAPE  ? "Tape"
                                                                          : "Disk";
                            char row_lbl[200];
                            snprintf(row_lbl, sizeof(row_lbl), "IO1 SCSI %u (F%u) %-6s %.64s [%s]",
                                     (unsigned)tid, (unsigned)(23U + tid), kstr, path_basename(sc->path),
                                     sc->overlay_enabled ? "OVL" : (sc->read_only ? "RO" : "RW"));
                            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                            mu_label(ctx, row_lbl);
                        }
                        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                            const EmuMachineScsiCfg *ec = &wb->host.cfg->io1_esdi[i];
                            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                                continue;
                            }
                            attached_count++;
                            char row_lbl[200];
                            snprintf(row_lbl, sizeof(row_lbl), "IO1 ESDI %u (F%u) Disk   %.64s [%s]",
                                     (unsigned)(i + 1U), (unsigned)(16U + i), path_basename(ec->path),
                                     ec->overlay_enabled ? "OVL" : (ec->read_only ? "RO" : "RW"));
                            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                            mu_label(ctx, row_lbl);
                        }
                    }
                }
                if (attached_count == 0) {
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    mu_label(ctx, "(No SCSI or ESDI disks currently attached)");
                }
            }
        }

        if (mu_header_ex(ctx, "FEPFS & Disk Image Toolkit", MU_OPT_EXPANDED)) {
            typedef struct {
                const char *btn_label;
                const char *model_desc;
                const char *bus_tag;
                uint32_t    size_mib;
            } Xl1200DrivePreset;

            static const Xl1200DrivePreset k_esdi_presets[5] = {
                { "Wren V 338M",   "CDC/Imprimis Wren V 94186-383 (5.25\" FH, 1989)",   "ESDI", 338U },
                { "XT-8380E 360M", "Maxtor XT-8380E (5.25\" FH, 380 MB class)",         "ESDI", 360U },
                { "Wren VI 664M",  "CDC/Imprimis Wren VI 94196-766 (5.25\" FH, 1990)",  "ESDI", 664U },
                { "XT-8760E 677M", "Maxtor XT-8760E (5.25\" FH, XL1200 760 MB class)",  "ESDI", 677U },
                { "M2263E 687M",   "Fujitsu M2263E (5.25\" FH, 778 MB class)",          "ESDI", 687U }
            };
            static const Xl1200DrivePreset k_scsi_presets[5] = {
                { "Wren VII 1050M", "CDC/Seagate Wren VII ST41200N (5.25\" FH, 1990)",       "SCSI", 1050U },
                { "M2266S 1079M",   "Fujitsu M2266S (5.25\" FH, 1.08 GB, 1990)",             "SCSI", 1079U },
                { "Maxtor 4000S",   "Maxtor Panther 4000S (5.25\" FH, 1.2 GB, Genera 8.3)",  "SCSI", 1202U },
                { "Hawk 2 2148M",   "Seagate Hawk 2 ST12400N (3.5\" HH, 2.1 GB, 1992)",      "SCSI", 2148U },
                { "Barracuda 4.3G", "Seagate Barracuda 4 ST15150N (3.5\" HH, 4.3 GB, 1993)", "SCSI", 4294U }
            };

            uint32_t cur_mb = 0U;
            (void)parse_u32_auto(wb->buf_create_mb, &cur_mb);
            const Xl1200DrivePreset *matched_preset = NULL;

            mu_layout_row(ctx, 5, (int[]){ 104, 76, 76, 80, -1 }, rh_inp);
            mu_label(ctx, "Size (MiB):");
            if (mu_button(ctx, "256")) {
                snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "256");
                cur_mb = 256U;
            }
            if (mu_button(ctx, "512")) {
                snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "512");
                cur_mb = 512U;
            }
            if (mu_button(ctx, "1024")) {
                snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "1024");
                cur_mb = 1024U;
            }
            mu_textbox(ctx, wb->buf_create_mb, (int)sizeof(wb->buf_create_mb));

            mu_layout_row(ctx, 6, (int[]){ 104, 132, 132, 132, 132, -1 }, rh_btn);
            mu_label(ctx, "ESDI Drives:");
            for (size_t pi = 0U; pi < 5U; pi++) {
                char plbl[40];
                bool sel = (cur_mb == k_esdi_presets[pi].size_mib);
                if (sel) {
                    matched_preset = &k_esdi_presets[pi];
                }
                snprintf(plbl, sizeof(plbl), sel ? "[%s]" : "%s", k_esdi_presets[pi].btn_label);
                mu_push_id(ctx, &k_esdi_presets[pi], (int)sizeof(k_esdi_presets[pi]));
                if (mu_button(ctx, plbl)) {
                    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "%u",
                             (unsigned)k_esdi_presets[pi].size_mib);
                    cur_mb = k_esdi_presets[pi].size_mib;
                    matched_preset = &k_esdi_presets[pi];
                }
                mu_pop_id(ctx);
            }

            mu_layout_row(ctx, 6, (int[]){ 104, 132, 132, 132, 132, -1 }, rh_btn);
            mu_label(ctx, "SCSI Drives:");
            for (size_t pi = 0U; pi < 5U; pi++) {
                char plbl[40];
                bool sel = (cur_mb == k_scsi_presets[pi].size_mib);
                if (sel) {
                    matched_preset = &k_scsi_presets[pi];
                }
                snprintf(plbl, sizeof(plbl), sel ? "[%s]" : "%s", k_scsi_presets[pi].btn_label);
                mu_push_id(ctx, &k_scsi_presets[pi], (int)sizeof(k_scsi_presets[pi]));
                if (mu_button(ctx, plbl)) {
                    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "%u",
                             (unsigned)k_scsi_presets[pi].size_mib);
                    cur_mb = k_scsi_presets[pi].size_mib;
                    matched_preset = &k_scsi_presets[pi];
                }
                mu_pop_id(ctx);
            }

            if (matched_preset != NULL) {
                uint64_t sectors = ((uint64_t)matched_preset->size_mib * UINT64_C(1048576)) / UINT64_C(1280);
                char info_line[192];
                snprintf(info_line, sizeof(info_line),
                         "Preset [%s]: %s -- %u MiB (%" PRIu64 " x 1280B sectors)",
                         matched_preset->bus_tag, matched_preset->model_desc,
                         (unsigned)matched_preset->size_mib, sectors);
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                mu_label(ctx, info_line);
            }

            mu_layout_row(ctx, 2, (int[]){ 268, -1 }, rh_btn);
            mu_checkbox(ctx, "Attach Created FEPFS to ID 0", &wb->chk_attach_t0);
            if (mu_button(ctx, "Create Initialized XL1200 FEPFS Disk...")) {
                ui_launch_dialog(wb, DLG_CREATE_FEPFS, 0U, true, k_disk_filters, 2);
            }

            mu_layout_row(ctx, 4, (int[]){ 174, 174, 190, -1 }, rh_btn);
            if (mu_button(ctx, "Create Blank Disk...")) {
                ui_launch_dialog(wb, DLG_CREATE_BLANK, 0U, true, k_disk_filters, 2);
            }
            if (mu_button(ctx, "Create Blank Tape...")) {
                ui_launch_dialog(wb, DLG_CREATE_TAPE, 5U, true, k_tape_filters, 2);
            }
            if (mu_button(ctx, "Convert Mac/VHD...")) {
                ui_launch_dialog(wb, DLG_CONVERT_SRC, 0U, false, k_disk_filters, 2);
            }
            if (mu_button(ctx, "Inspect Image...")) {
                ui_launch_dialog(wb, DLG_INSPECT_IMG, 0U, false, k_disk_filters, 2);
            }

            if (wb->convert_res.count > 0U) {
                char hdr[160];
                snprintf(hdr, sizeof(hdr),
                         "Converted %zu MacIvory FEP volume%s:",
                         wb->convert_res.count, (wb->convert_res.count == 1U) ? "" : "s");
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                mu_label(ctx, hdr);
                int panel_h = (wb->convert_res.count > 3U) ? 104 : (int)(wb->convert_res.count * (size_t)rh_lbl + 16U);
                mu_layout_row(ctx, 1, (int[]){ -1 }, panel_h);
                mu_begin_panel(ctx, "convert_results");
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                for (size_t i = 0U; i < wb->convert_res.count; i++) {
                    const MacIvoryVolumeInfo *vi = &wb->convert_res.vols[i];
                    double mib = (double)(vi->total_pages * UINT64_C(1280)) / (1024.0 * 1024.0);
                    char line[256];
                    snprintf(line, sizeof(line), "[%zu] %.24s (%.1f MiB%s) -> %.140s",
                             i,
                             vi->hfs_vol_name[0] ? vi->hfs_vol_name
                                                 : (vi->file_name[0] ? vi->file_name : "FEP"),
                             mib,
                             (vi->fep_dpn != 0U) ? ", boot" : "",
                             path_basename(wb->convert_res.paths[i]));
                    mu_label(ctx, line);
                }
                mu_end_panel(ctx);
            }

            if (wb->has_probe_info) {
                const FepImageInfo *pi = &wb->probe_info;
                const char *fmt = (pi->format == FEP_IMG_XL1200_FEPFS)   ? "XL1200 FEPFS (LABL)"
                                : (pi->format == FEP_IMG_MISTER_VHD)     ? "MiSTer XL1200 VHD (1536B)"
                                : (pi->format == FEP_IMG_MACIVORY_FEPFS) ? "MacIvory FEPFS (LBAL)"
                                : (pi->format == FEP_IMG_MACIVORY_APM)   ? "MacIvory APM/HFS Disk"
                                : (pi->format == FEP_IMG_MACIVORY_HFS)   ? "MacIvory HFS Volume"
                                : (pi->format == FEP_IMG_SIMH_TAP)       ? "SIMH .tap"
                                : (pi->format == FEP_IMG_BLANK_1280B)    ? "Blank 1280B"
                                                                         : "Unknown";
                char summary[256];
                if (wb->probe_mac_vol_count > 0U) {
                    snprintf(summary, sizeof(summary),
                             "%.100s: %s | %zu MacIvory FEP volume%s found",
                             path_basename(wb->probe_path), fmt, wb->probe_mac_vol_count,
                             (wb->probe_mac_vol_count == 1U) ? "" : "s");
                } else {
                    snprintf(summary, sizeof(summary),
                             "%.100s: %s | %" PRIu64 " pages (%ux%ux%u) | fep_dpn=%u | %zu files",
                             path_basename(wb->probe_path), fmt, pi->total_pages,
                             (unsigned)pi->cylinders, (unsigned)pi->heads,
                             (unsigned)pi->pages_per_track, (unsigned)pi->fep_dpn,
                             pi->num_entries);
                }
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                mu_label(ctx, summary);

                if (wb->probe_mac_vol_count > 0U) {
                    mu_layout_row(ctx, 1, (int[]){ -1 }, 110);
                    mu_begin_panel(ctx, "probe_mac_vols");
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    for (size_t i = 0U; i < wb->probe_mac_vol_count; i++) {
                        const MacIvoryVolumeInfo *vi = &wb->probe_mac_vols[i];
                        double mib = (double)(vi->total_pages * UINT64_C(1280)) / (1024.0 * 1024.0);
                        char line[192];
                        snprintf(line, sizeof(line),
                                 "[%zu] part=%u %.16s / %.24s%s | %.1f MiB (%u ext)%s",
                                 i, (unsigned)vi->part_index,
                                 vi->hfs_vol_name[0] ? vi->hfs_vol_name : "raw",
                                 vi->file_name[0] ? vi->file_name : "-",
                                 vi->is_hidden ? " [hidden]" : "",
                                 mib, (unsigned)vi->extent_count,
                                 (vi->fep_dpn != 0U) ? " [boot]" : "");
                        mu_label(ctx, line);
                    }
                    mu_end_panel(ctx);
                } else if (pi->num_entries > 0U) {
                    mu_layout_row(ctx, 1, (int[]){ -1 }, 120);
                    mu_begin_panel(ctx, "probe_entries");
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    for (size_t i = 0U; i < pi->num_entries; i++) {
                        char line[128];
                        snprintf(line, sizeof(line), "%-24s.%-6s v%-3u dpn=%-6u pages=%u",
                                 pi->entries[i].name, pi->entries[i].type,
                                 (unsigned)pi->entries[i].version,
                                 (unsigned)pi->entries[i].first_dpn,
                                 (unsigned)pi->entries[i].page_count);
                        mu_label(ctx, line);
                    }
                    mu_end_panel(ctx);
                }
            }
        }
        mu_end_window(ctx);
    } else {
        wb->win_media_manager = false;
    }
}

static void ui_draw_net_serial(UiWorkbench *wb) {
    if (!wb->win_net_serial) {
        return;
    }
    if (!wb->net_serial_synced) {
        wb_sync_net_serial_from_cfg(wb);
    }
    mu_Context *ctx = &wb->mu;
    const int rh_lbl = wb->large_font ? 25 : 22;
    const int rh_inp = wb->large_font ? 28 : 25;
    const int rh_btn = wb->large_font ? 31 : 27;
    const mu_Rect def_rect = mu_rect(76, 48, wb->large_font ? 860 : 780, wb->large_font ? 760 : 700);
    ui_prepare_window_open(wb, &wb->reopen_net_serial, "Network & Serial", def_rect);

    if (mu_begin_window(ctx, "Network & Serial", def_rect)) {
        if (mu_header_ex(ctx, "Ethernet (Intel 82586)", MU_OPT_EXPANDED)) {
            uint64_t tx = 0U, rx = 0U, cd = 0U;
            EthBackendKind cur_be = wb->host.cfg ? wb->host.cfg->net_mode : ETH_BACKEND_NONE;
            if (wb->host.board) {
                wb_lock(wb);
                tx = wb->host.board->eth.tx_packets;
                rx = wb->host.board->eth.rx_packets;
                cd = wb->host.board->eth.cd_events;
                wb_unlock(wb);
            }

            char stat_line[128];
            snprintf(stat_line, sizeof(stat_line),
                     "Counters: TX=%" PRIu64 "  RX=%" PRIu64 "  CD=%" PRIu64, tx, rx, cd);
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, stat_line);

            bool is_nat_only = (cur_be == ETH_BACKEND_USER && wb->buf_net_chaos[0] == '\0');
            bool is_nat_chaos = (cur_be == ETH_BACKEND_USER && wb->buf_net_chaos[0] != '\0');
            bool is_pcap_or_pkt = (cur_be == ETH_BACKEND_PCAP || cur_be == ETH_BACKEND_PACKET);

            mu_layout_row(ctx, 3, (int[]){ 196, 196, -1 }, rh_btn);
            if (mu_button(ctx, cur_be == ETH_BACKEND_NONE ? "[Off]" : "Off")) {
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_NONE;
                }
            }
            if (mu_button(ctx, is_nat_only ? "[User NAT]" : "User NAT")) {
                wb->buf_net_chaos[0] = '\0';
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_USER;
                    wb->host.cfg->net_chaos_addr[0] = '\0';
                }
            }
            if (mu_button(ctx, is_nat_chaos ? "[NAT + Chaos]" : "NAT + Chaos")) {
                if (wb->buf_net_chaos[0] == '\0') {
                    snprintf(wb->buf_net_chaos, sizeof(wb->buf_net_chaos), "127.0.0.1:42042");
                }
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_USER;
                    snprintf(wb->host.cfg->net_chaos_addr, sizeof(wb->host.cfg->net_chaos_addr),
                             "%s", wb->buf_net_chaos);
                }
            }

            mu_layout_row(ctx, 3, (int[]){ 196, 196, -1 }, rh_btn);
            if (mu_button(ctx, cur_be == ETH_BACKEND_CHAOS ? "[Chaosnet]" : "Chaosnet")) {
                if (wb->buf_net_chaos[0] == '\0') {
                    snprintf(wb->buf_net_chaos, sizeof(wb->buf_net_chaos), "127.0.0.1:42042");
                }
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_CHAOS;
                    snprintf(wb->host.cfg->net_chaos_addr, sizeof(wb->host.cfg->net_chaos_addr),
                             "%s", wb->buf_net_chaos);
                }
            }
            if (mu_button(ctx, cur_be == ETH_BACKEND_TAP ? "[TAP]" : "TAP")) {
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_TAP;
                }
            }
            if (mu_button(ctx, is_pcap_or_pkt ? "[PCAP / veth]" : "PCAP / veth")) {
                if (wb->host.cfg) {
                    wb->host.cfg->net_mode = ETH_BACKEND_PCAP;
                }
            }

            mu_layout_row(ctx, 2, (int[]){ 180, -1 }, rh_btn);
            if (mu_button(ctx, "Apply Net")) {
                if (wb->host.cfg) {
                    snprintf(wb->host.cfg->net_cidr, sizeof(wb->host.cfg->net_cidr),
                             "%s", wb->buf_net_cidr);
                    snprintf(wb->host.cfg->net_ifname, sizeof(wb->host.cfg->net_ifname),
                             "%s", wb->buf_net_ifname);
                    snprintf(wb->host.cfg->net_chaos_addr, sizeof(wb->host.cfg->net_chaos_addr),
                             "%s", wb->buf_net_chaos);
                }
                char err[256] = "";
                if (wb->host.reconfigure_net) {
                    if (wb->host.reconfigure_net(wb->host.host_ctx, err, sizeof(err))) {
                        wb_set_status(wb, "Reconfigured network");
                    } else {
                        wb_set_status(wb, err[0] ? err : "Network reconfigure failed");
                    }
                }
            }
            if (mu_button(ctx, "Refresh Interfaces")) {
                wb->net_if_count = 0U;
                wb->net_if_err[0] = '\0';
                size_t n = eth_pcap_list_interfaces(wb->net_ifs, 32U,
                                                    wb->net_if_err, sizeof(wb->net_if_err));
                wb->net_if_count = n;
#ifdef _WIN32
                if (wb->net_if_count < 32U) {
                    char terr[128] = "";
                    size_t nt = eth_tap_win_list_adapters(wb->net_ifs + wb->net_if_count,
                                                          32U - wb->net_if_count,
                                                          terr, sizeof(terr));
                    wb->net_if_count += nt;
                    if (wb->net_if_count == 0U && wb->net_if_err[0] == '\0' && terr[0] != '\0') {
                        snprintf(wb->net_if_err, sizeof(wb->net_if_err), "%.120s", terr);
                    }
                }
#endif
                if (wb->net_if_count == 0U && wb->net_if_err[0] == '\0') {
                    snprintf(wb->net_if_err, sizeof(wb->net_if_err), "No interfaces discovered");
                }
            }

            mu_layout_row(ctx, 4, (int[]){ 112, 180, 108, -1 }, rh_inp);
            mu_label(ctx, "Subnet CIDR:");
            mu_textbox(ctx, wb->buf_net_cidr, (int)sizeof(wb->buf_net_cidr));
            mu_label(ctx, "Interface:");
            mu_textbox(ctx, wb->buf_net_ifname, (int)sizeof(wb->buf_net_ifname));

            mu_layout_row(ctx, 2, (int[]){ 210, -1 }, rh_inp);
            mu_label(ctx, "Chaosnet CHUDP (host:port):");
            mu_textbox(ctx, wb->buf_net_chaos, (int)sizeof(wb->buf_net_chaos));

            if (wb->net_if_count > 0U) {
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                mu_label(ctx, "Discovered Interfaces (click to select):");
                size_t show_n = (wb->net_if_count < 8U) ? wb->net_if_count : 8U;
                for (size_t i = 0U; i < show_n; i++) {
                    char btn_lbl[128];
                    if (wb->net_ifs[i].description[0] != '\0') {
                        snprintf(btn_lbl, sizeof(btn_lbl), "%.40s — %.64s",
                                 wb->net_ifs[i].name, wb->net_ifs[i].description);
                    } else {
                        snprintf(btn_lbl, sizeof(btn_lbl), "%.96s", wb->net_ifs[i].name);
                    }
                    mu_push_id(ctx, &i, (int)sizeof(i));
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_btn);
                    if (mu_button(ctx, btn_lbl)) {
                        snprintf(wb->buf_net_ifname, sizeof(wb->buf_net_ifname),
                                 "%.63s", wb->net_ifs[i].name);
                    }
                    mu_pop_id(ctx);
                }
            } else if (wb->net_if_err[0] != '\0') {
                mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                mu_label(ctx, wb->net_if_err);
            }

            if (wb->host.cfg) {
                mu_layout_row(ctx, 3, (int[]){ 112, -92, -1 }, rh_inp);
                mu_label(ctx, "Add hostfwd:");
                mu_textbox(ctx, wb->buf_hostfwd_new, (int)sizeof(wb->buf_hostfwd_new));
                if (mu_button(ctx, "Add") && wb->buf_hostfwd_new[0] != '\0') {
                    if (wb->host.cfg->num_hostfwds < EMU_MACHINE_MAX_HOSTFWDS) {
                        snprintf(wb->host.cfg->hostfwds[wb->host.cfg->num_hostfwds],
                                 sizeof(wb->host.cfg->hostfwds[0]), "%s", wb->buf_hostfwd_new);
                        wb->host.cfg->num_hostfwds++;
                        wb->buf_hostfwd_new[0] = '\0';
                    }
                }

                for (size_t i = 0U; i < wb->host.cfg->num_hostfwds; i++) {
                    mu_push_id(ctx, &i, (int)sizeof(i));
                    mu_layout_row(ctx, 2, (int[]){ -92, -1 }, rh_inp);
                    mu_label(ctx, wb->host.cfg->hostfwds[i]);
                    if (mu_button(ctx, "Remove")) {
                        if (i + 1U < wb->host.cfg->num_hostfwds) {
                            memmove(wb->host.cfg->hostfwds[i],
                                    wb->host.cfg->hostfwds[i + 1U],
                                    (wb->host.cfg->num_hostfwds - i - 1U) *
                                        sizeof(wb->host.cfg->hostfwds[0]));
                        }
                        wb->host.cfg->num_hostfwds--;
                        mu_pop_id(ctx);
                        break;
                    }
                    mu_pop_id(ctx);
                }
            }
        }

        if (mu_header_ex(ctx, "Serial Ports (DUSCC Ch.A, Ch.B & Console SLB)", MU_OPT_EXPANDED)) {
            static const char *const k_ser_labels[XL1200_SERIAL_NUM_CHANNELS] = {
                "Ch.A (Diag):", "Ch.B (Bulk):", "Console (SLB):"
            };
            static const char *const k_ser_applied[XL1200_SERIAL_NUM_CHANNELS] = {
                "Applied Serial Ch.A", "Applied Serial Ch.B", "Applied Console (SLB) Serial"
            };
            for (uint8_t ch = 0U; ch < XL1200_SERIAL_NUM_CHANNELS; ch++) {
                char *buf = (ch == 0U) ? wb->buf_serial_a
                            : (ch == 1U) ? wb->buf_serial_b
                                         : wb->buf_serial_console;
                size_t cap = sizeof(wb->buf_serial_a);
                mu_push_id(ctx, &ch, (int)sizeof(ch));

                mu_layout_row(ctx, 3, (int[]){ 118, -96, -1 }, rh_inp);
                mu_label(ctx, k_ser_labels[ch]);
                mu_textbox(ctx, buf, (int)cap);
                if (mu_button(ctx, "Apply")) {
                    char err[256] = "";
                    if (wb->host.serial_host) {
                        if (serial_host_configure(wb->host.serial_host, ch, buf, err, sizeof(err))) {
                            if (wb->host.cfg) {
                                char *dst = (ch == 0U) ? wb->host.cfg->serial_a
                                            : (ch == 1U) ? wb->host.cfg->serial_b
                                                         : wb->host.cfg->serial_console;
                                snprintf(dst, sizeof(wb->host.cfg->serial_a), "%s", buf);
                            }
                            wb_set_status(wb, k_ser_applied[ch]);
                        } else {
                            wb_set_status(wb, err[0] ? err : "Serial config failed");
                        }
                    }
                }

                if (wb->host.serial_host) {
                    Xl1200SerialChannelStatus st;
                    serial_host_get_status(wb->host.serial_host, ch, &st);
                    char info[192];
                    snprintf(info, sizeof(info),
                             "  %s port=%u DTR=%u RTS=%u DCD=%u CTS=%u DSR=%u TX=%" PRIu64 " RX=%" PRIu64 " %s",
                             st.connected ? "ONLINE" : "IDLE",
                             (unsigned)st.bound_port,
                             (unsigned)(st.dtr ? 1U : 0U),
                             (unsigned)(st.rts ? 1U : 0U),
                             (unsigned)((st.dcd_cts_dsr & XL1200_SERIAL_MODEM_DCD) != 0U),
                             (unsigned)((st.dcd_cts_dsr & XL1200_SERIAL_MODEM_CTS) != 0U),
                             (unsigned)((st.dcd_cts_dsr & XL1200_SERIAL_MODEM_DSR) != 0U),
                             st.tx_bytes, st.rx_bytes,
                             st.last_error[0] ? st.last_error : "");
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    mu_label(ctx, info);
                }
                mu_pop_id(ctx);
            }
        }
        mu_end_window(ctx);
    } else {
        wb->win_net_serial = false;
    }
}

static bool ui_dbg_has_breakpoint_locked(const DebugCtlServer *dbg, uint32_t vma) {
    if (!dbg) {
        return false;
    }
    for (size_t i = 0U; i < dbg->num_breakpoints && i < DEBUG_CTL_MAX_BREAKPOINTS; i++) {
        if (dbg->breakpoints[i] == vma) {
            return true;
        }
    }
    return false;
}

static void ui_dbg_toggle_breakpoint(UiWorkbench *wb, uint32_t vma) {
    if (!wb || !wb->host.dbg) {
        return;
    }
    wb_lock(wb);
    DebugCtlServer *dbg = wb->host.dbg;
    bool removed = false;
    for (size_t i = 0U; i < dbg->num_breakpoints && i < DEBUG_CTL_MAX_BREAKPOINTS; i++) {
        if (dbg->breakpoints[i] == vma) {
            for (size_t j = i + 1U; j < dbg->num_breakpoints; j++) {
                dbg->breakpoints[j - 1U] = dbg->breakpoints[j];
            }
            dbg->num_breakpoints--;
            removed = true;
            break;
        }
    }
    if (!removed && dbg->num_breakpoints < DEBUG_CTL_MAX_BREAKPOINTS) {
        dbg->breakpoints[dbg->num_breakpoints++] = vma;
    }
    wb_unlock(wb);
}

static void ui_dbg_step_n(UiWorkbench *wb, uint64_t n) {
    if (!wb || !wb->host.dbg || !wb->host.cpu || !wb->host.board || !wb->host.mem) {
        return;
    }
    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    if (!api) {
        return;
    }
    wb_lock(wb);
    if (!wb->host.dbg->powered_off && !wb->host.cpu->halted) {
        uint64_t exec = 0U;
        (void)debug_ctl_run_budget(wb->host.cpu, wb->host.board, wb->host.mem,
                                   wb->host.dbg, n, 0U, false, false, &exec);
        wb->host.dbg->paused = !wb->host.cpu->halted;
        if (wb->host.con) {
            wb->host.con->cpu_paused = wb->host.dbg->paused;
            wb->host.con->cpu_halted = wb->host.cpu->halted;
        }
    }
    wb_unlock(wb);
}

static void ui_draw_debug_tab_registers(UiWorkbench *wb, mu_Context *ctx, int rh_lbl) {
    if (!wb->host.cpu || !wb->host.board || (wb->host.dbg && wb->host.dbg->powered_off)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "Machine is powered off (Power On to inspect CPU/FPA/Merlin state).");
        return;
    }

    IvoryCpu cpu_copy;
    uint32_t leds = 0U, cache_ctrl = 0U, irq_ctrl = 0U;
    bool irq_active = false, eth_irq = false, scsi_irq = false;
    IvorySymTrapInfo ti;
    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;

    wb_lock(wb);
    cpu_copy = *wb->host.cpu;
    leds = wb->host.board->leds;
    cache_ctrl = wb->host.board->cache_control;
    irq_ctrl = wb->host.board->irq_ctrl.raw;
    irq_active = wb->host.board->irq_active_cached;
    scsi_irq = wb->host.board->scsi.irq_pending;
    eth_irq = api && api->eth_82586_irq_pending ? api->eth_82586_irq_pending(&wb->host.board->eth) : false;
    ivory_sym_resolve_trap(api, wb->host.cpu, &ti);
    wb_unlock(wb);

    char c1[96], c2[96], c3[96];

    mu_layout_row(ctx, 1, (int[]){ -1 }, 420);
    mu_begin_panel(ctx, "dbg_regs_panel");

    mu_layout_row(ctx, 3, (int[]){ 215, 215, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "PC: %c:0x%08X",
             (cpu_copy.pc.q.data_type == DTP_ODD_PC) ? 'O' : 'E', (uint32_t)cpu_copy.pc.q.pointer);
    snprintf(c2, sizeof(c2), "CONT: %c:0x%08X",
             (cpu_copy.continuation.q.data_type == DTP_ODD_PC) ? 'O' : 'E',
             (uint32_t)cpu_copy.continuation.q.pointer);
    snprintf(c3, sizeof(c3), "D-PC: 0x%08X", (uint32_t)cpu_copy.d_pc.q.pointer);
    mu_label(ctx, c1); mu_label(ctx, c2); mu_label(ctx, c3);

    mu_layout_row(ctx, 3, (int[]){ 215, 215, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "FP: 0x%08X", (uint32_t)cpu_copy.fp.q.pointer);
    snprintf(c2, sizeof(c2), "LP: 0x%08X", (uint32_t)cpu_copy.lp.q.pointer);
    snprintf(c3, sizeof(c3), "SP: 0x%08X", (uint32_t)cpu_copy.sp.q.pointer);
    mu_label(ctx, c1); mu_label(ctx, c2); mu_label(ctx, c3);

    mu_layout_row(ctx, 3, (int[]){ 215, 215, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "MACRO-SP: 0x%08X", (uint32_t)cpu_copy.macro_sp.q.pointer);
    snprintf(c2, sizeof(c2), "EA: 0x%08X", (uint32_t)cpu_copy.ea.q.pointer);
    snprintf(c3, sizeof(c3), "FAULT-VMA: 0x%08X", cpu_copy.last_fault_vma);
    mu_label(ctx, c1); mu_label(ctx, c2); mu_label(ctx, c3);

    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    char cr_buf[192];
    snprintf(cr_buf, sizeof(cr_buf),
             "CR=0x%08X  tm=%u(%s) call=%u extra=%u arg_sz=%u caller_sz=%u disp=%u toe=%u",
             cpu_copy.cr.raw,
             (unsigned)cpu_copy.cr.bits.trap_mode, ti.trap_mode_name,
             (unsigned)cpu_copy.cr.bits.call_started,
             (unsigned)cpu_copy.cr.bits.extra_argument,
             (unsigned)cpu_copy.cr.bits.argument_size,
             (unsigned)cpu_copy.cr.bits.caller_frame_size,
             (unsigned)cpu_copy.cr.bits.value_disposition,
             (unsigned)cpu_copy.cr.bits.trap_on_exit);
    mu_label(ctx, cr_buf);

    mu_layout_row(ctx, 2, (int[]){ 320, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "BAR0=0x%08X  BAR1=0x%08X",
             (uint32_t)cpu_copy.bar[0].q.pointer, (uint32_t)cpu_copy.bar[1].q.pointer);
    snprintf(c2, sizeof(c2), "BAR2=0x%08X  BAR3=0x%08X",
             (uint32_t)cpu_copy.bar[2].q.pointer, (uint32_t)cpu_copy.bar[3].q.pointer);
    mu_label(ctx, c1); mu_label(ctx, c2);

    mu_layout_row(ctx, 2, (int[]){ 320, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "US-CLK=0x%08X  PREEMPT=0x%08X",
             cpu_copy.microsecond_clock, cpu_copy.preempt_reg);
    snprintf(c2, sizeof(c2), "ZONE-OLD=0x%08X  EPH-OLD=0x%08X",
             cpu_copy.zone_oldspace, cpu_copy.ephemeral_oldspace);
    mu_label(ctx, c1); mu_label(ctx, c2);

    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    char trap_buf[192];
    snprintf(trap_buf, sizeof(trap_buf), "Trap: %s (0o%04o) handler=0x%08X %s%s",
             ti.trap_name, (unsigned)ti.last_trap, ti.handler_vma,
             ti.has_microstate ? "ustate=" : "",
             ti.has_microstate ? ti.microstate_name : "");
    mu_label(ctx, trap_buf);

    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    mu_label(ctx, "--- Weitek W3x64 FPA ---");
    mu_layout_row(ctx, 2, (int[]){ 320, -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "R0=%08X_%08X  R1=%08X_%08X",
             cpu_copy.fpa.r0_hi, cpu_copy.fpa.r0_lo, cpu_copy.fpa.r1_hi, cpu_copy.fpa.r1_lo);
    snprintf(c2, sizeof(c2), "R2=%08X_%08X  RES=%08X_%08X",
             cpu_copy.fpa.r2_hi, cpu_copy.fpa.r2_lo, cpu_copy.fpa.res_hi, cpu_copy.fpa.res_lo);
    mu_label(ctx, c1); mu_label(ctx, c2);

    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    snprintf(c1, sizeof(c1), "FPA last_op=0x%04X  cond=0x%02X  fpex=0x%02X",
             (unsigned)cpu_copy.fpa.last_op, (unsigned)cpu_copy.fpa.last_cond,
             (unsigned)cpu_copy.fpa.last_fpex);
    mu_label(ctx, c1);

    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    mu_label(ctx, "--- Merlin-II Board ---");
    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    snprintf(cr_buf, sizeof(cr_buf),
             "LED=0x%02X  CacheMode=%u  IRQ_CTRL=0x%08X  IRQ=%s  SCSI_IRQ=%s  ETH_IRQ=%s",
             leds & 0xFFU, cache_ctrl & 3U, irq_ctrl,
             irq_active ? "Y" : "N", scsi_irq ? "Y" : "N", eth_irq ? "Y" : "N");
    mu_label(ctx, cr_buf);

    mu_end_panel(ctx);
}

static void ui_draw_debug_tab_disasm(UiWorkbench *wb, mu_Context *ctx,
                                     int rh_lbl, int rh_inp, int rh_btn) {
    if (!wb->host.cpu || !wb->host.mem || (wb->host.dbg && wb->host.dbg->powered_off)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "Machine is powered off (Power On to disassemble or walk stack).");
        return;
    }

    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    bool paused = wb->host.dbg ? wb->host.dbg->paused : false;

    /* Controls bar */
    mu_layout_row(ctx, 6, (int[]){ 100, 128, 46, 78, 86, -1 }, rh_btn);
    mu_checkbox(ctx, "Follow PC", &wb->debug_follow_pc);
    mu_textbox(ctx, wb->buf_debug_disasm_addr, (int)sizeof(wb->buf_debug_disasm_addr));
    if (mu_button(ctx, "Go")) {
        uint32_t addr = 0U;
        if (parse_u32_auto(wb->buf_debug_disasm_addr, &addr)) {
            wb->debug_follow_pc = 0;
            wb->debug_disasm_addr = addr;
        }
    }
    if (mu_button(ctx, "Step 1")) {
        ui_dbg_step_n(wb, 1U);
    }
    if (mu_button(ctx, "Step 10")) {
        ui_dbg_step_n(wb, 10U);
    }
    if (mu_button(ctx, paused ? "Continue" : "Pause") && wb->host.dbg) {
        wb_lock(wb);
        if (!wb->host.cpu->halted) {
            wb->host.dbg->paused = !wb->host.dbg->paused;
            if (wb->host.con) {
                wb->host.con->cpu_paused = wb->host.dbg->paused;
            }
        }
        wb_unlock(wb);
    }

    /* Snapshot 16 words around target + 16 backtrace frames under lock */
    uint32_t pc_vma = 0U;
    bool pc_odd = false;
    uint32_t base_vma = 0U;
    bool word_ok[16];
    IvoryWord words[16];
    bool has_bp[16];
    IvorySymFrame frames[16];
    size_t nframes = 0U;

    wb_lock(wb);
    pc_vma = (uint32_t)wb->host.cpu->pc.q.pointer;
    pc_odd = ((IvoryDataType)wb->host.cpu->pc.q.data_type == DTP_ODD_PC);
    if (wb->debug_follow_pc) {
        base_vma = (pc_vma >= 4U) ? (pc_vma - 4U) : 0U;
        wb->debug_disasm_addr = base_vma;
    } else {
        base_vma = wb->debug_disasm_addr;
    }
    for (uint32_t i = 0U; i < 16U; i++) {
        uint32_t a = base_vma + i;
        word_ok[i] = ivory_sym_peek_vma(api, wb->host.cpu, a, &words[i], NULL);
        has_bp[i] = ui_dbg_has_breakpoint_locked(wb->host.dbg, a);
    }
    nframes = ivory_sym_backtrace(api, wb->host.cpu, frames, 16U);
    wb_unlock(wb);

    /* Scrollable disassembly panel */
    mu_layout_row(ctx, 1, (int[]){ -1 }, 230);
    mu_begin_panel(ctx, "dbg_disasm_panel");
    for (uint32_t i = 0U; i < 16U; i++) {
        uint32_t a = base_vma + i;
        if (!word_ok[i]) {
            mu_layout_row(ctx, 3, (int[]){ 42, 118, -1 }, rh_lbl);
            mu_label(ctx, "");
            char abuf[32];
            snprintf(abuf, sizeof(abuf), "0x%08X", a);
            mu_label(ctx, abuf);
            mu_label(ctx, "<unmapped>");
            continue;
        }
        IvoryDisasmLine dlines[2];
        size_t nl = ivory_disasm_word(a, words[i], dlines);
        for (size_t li = 0U; li < nl; li++) {
            bool at_pc = (a == pc_vma) &&
                         (dlines[li].is_fullword ? !pc_odd : (dlines[li].is_odd == pc_odd));
            mu_push_id(ctx, &a, (int)sizeof(a));
            int slot_tag = (int)li;
            mu_push_id(ctx, &slot_tag, (int)sizeof(slot_tag));
            mu_layout_row(ctx, 4, (int[]){ 46, 124, 184, -1 }, rh_inp);
            if (li == 0U) {
                if (mu_button(ctx, has_bp[i] ? "*BP" : "BP")) {
                    ui_dbg_toggle_breakpoint(wb, a);
                }
            } else {
                mu_label(ctx, "");
            }
            char abuf[36];
            snprintf(abuf, sizeof(abuf), "%s%08X:%c",
                     at_pc ? ">" : " ", a,
                     dlines[li].is_fullword ? 'W' : (dlines[li].is_odd ? 'O' : 'E'));
            mu_label(ctx, abuf);
            mu_label(ctx, dlines[li].mnemonic);
            char opbuf[160];
            if (dlines[li].annotation[0] != '\0') {
                snprintf(opbuf, sizeof(opbuf), "%.80s ; %.60s",
                         dlines[li].operand, dlines[li].annotation);
            } else {
                snprintf(opbuf, sizeof(opbuf), "%.120s", dlines[li].operand);
            }
            mu_label(ctx, opbuf);
            mu_pop_id(ctx);
            mu_pop_id(ctx);
        }
    }
    mu_end_panel(ctx);

    /* Scrollable symbolic backtrace list */
    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    mu_label(ctx, "Symbolic Control-Stack Backtrace (click frame to jump):");
    mu_layout_row(ctx, 1, (int[]){ -1 }, 135);
    mu_begin_panel(ctx, "dbg_stack_panel");
    for (size_t i = 0U; i < nframes; i++) {
        const IvorySymFrame *fr = &frames[i];
        int fid = (int)i;
        mu_push_id(ctx, &fid, (int)sizeof(fid));
        mu_layout_row(ctx, 4, (int[]){ 40, 110, 74, -1 }, rh_inp);
        char idx_s[16], pc_s[32], arg_s[24], fn_s[128];
        snprintf(idx_s, sizeof(idx_s), "#%u", fr->index);
        snprintf(pc_s, sizeof(pc_s), "0x%08X:%c", fr->pc_vma, fr->pc_odd ? 'O' : 'E');
        snprintf(arg_s, sizeof(arg_s), "args=%u", (unsigned)fr->arg_size);
        if (fr->fn.found) {
            snprintf(fn_s, sizeof(fn_s), "%.96s+0x%X", fr->fn.name, fr->fn.word_offset);
        } else {
            snprintf(fn_s, sizeof(fn_s), "<unknown> (FP=0x%08X)", fr->fp);
        }
        mu_label(ctx, idx_s);
        if (mu_button(ctx, pc_s)) {
            wb->debug_follow_pc = 0;
            wb->debug_disasm_addr = fr->pc_vma;
            snprintf(wb->buf_debug_disasm_addr, sizeof(wb->buf_debug_disasm_addr),
                     "0x%08X", fr->pc_vma);
        }
        mu_label(ctx, arg_s);
        mu_label(ctx, fn_s);
        mu_pop_id(ctx);
    }
    mu_end_panel(ctx);
}

static void ui_draw_debug_tab_memory(UiWorkbench *wb, mu_Context *ctx,
                                     int rh_lbl, int rh_inp, int rh_btn) {
    if (!wb->host.cpu || !wb->host.mem || (wb->host.dbg && wb->host.dbg->powered_off)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "Machine is powered off (Power On to inspect memory).");
        return;
    }

    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;

    mu_layout_row(ctx, 5, (int[]){ 96, 150, 56, 70, -1 }, rh_btn);
    if (mu_button(ctx, wb->debug_mem_pma ? "Mode: PMA" : "Mode: VMA")) {
        wb->debug_mem_pma = !wb->debug_mem_pma;
    }
    mu_textbox(ctx, wb->buf_debug_mem_addr, (int)sizeof(wb->buf_debug_mem_addr));
    if (mu_button(ctx, "Go")) {
        uint32_t addr = 0U;
        if (parse_u32_auto(wb->buf_debug_mem_addr, &addr)) {
            wb->debug_mem_addr = addr;
        }
    }
    if (mu_button(ctx, "-16")) {
        wb->debug_mem_addr = (wb->debug_mem_addr >= 16U) ? (wb->debug_mem_addr - 16U) : 0U;
        snprintf(wb->buf_debug_mem_addr, sizeof(wb->buf_debug_mem_addr), "0x%08X", wb->debug_mem_addr);
    }
    if (mu_button(ctx, "+16")) {
        wb->debug_mem_addr += 16U;
        snprintf(wb->buf_debug_mem_addr, sizeof(wb->buf_debug_mem_addr), "0x%08X", wb->debug_mem_addr);
    }

    bool ok[16];
    IvoryWord words[16];
    char descs[16][128];
    uint32_t base = wb->debug_mem_addr;

    wb_lock(wb);
    for (uint32_t i = 0U; i < 16U; i++) {
        uint32_t a = base + i;
        descs[i][0] = '\0';
        if (wb->debug_mem_pma) {
            ok[i] = (api && api->ivory_mem_peek_pma)
                        ? api->ivory_mem_peek_pma(wb->host.mem, a, &words[i])
                        : false;
        } else {
            ok[i] = ivory_sym_peek_vma(api, wb->host.cpu, a, &words[i], NULL);
        }
        if (ok[i]) {
            ivory_sym_describe_word(api, wb->host.cpu, words[i], descs[i], sizeof(descs[i]));
        }
    }
    wb_unlock(wb);

    mu_layout_row(ctx, 1, (int[]){ -1 }, 390);
    mu_begin_panel(ctx, "dbg_mem_panel");
    mu_layout_row(ctx, 4, (int[]){ 102, 118, 128, -1 }, rh_lbl);
    mu_label(ctx, wb->debug_mem_pma ? "PMA" : "VMA");
    mu_label(ctx, "Raw 40-bit");
    mu_label(ctx, "CDR / DTP");
    mu_label(ctx, "Decoded");

    for (uint32_t i = 0U; i < 16U; i++) {
        uint32_t a = base + i;
        char abuf[24], rbuf[32], tbuf[48];
        snprintf(abuf, sizeof(abuf), "0x%08X", a);
        mu_layout_row(ctx, 4, (int[]){ 102, 118, 128, -1 }, rh_inp);
        mu_label(ctx, abuf);
        if (!ok[i]) {
            mu_label(ctx, "<unmapped>");
            mu_label(ctx, "");
            mu_label(ctx, "");
            continue;
        }
        snprintf(rbuf, sizeof(rbuf), "0x%010" PRIX64, words[i].raw & IVORY_WORD_MASK);
        snprintf(tbuf, sizeof(tbuf), "c=%u 0o%02o",
                 (unsigned)words[i].q.cdr_code, (unsigned)words[i].q.data_type);
        mu_label(ctx, rbuf);
        mu_label(ctx, tbuf);
        mu_label(ctx, descs[i]);
    }
    mu_end_panel(ctx);
}

static void ui_draw_debug_window(UiWorkbench *wb) {
    if (!wb->win_debug) {
        return;
    }
    mu_Context *ctx = &wb->mu;
    const int rh_lbl = wb->large_font ? 25 : 22;
    const int rh_inp = wb->large_font ? 28 : 25;
    const int rh_btn = wb->large_font ? 31 : 27;
    const mu_Rect def_rect = mu_rect(108, 68, 720, 560);
    ui_prepare_window_open(wb, &wb->reopen_debug, "Debug & Snapshots", def_rect);

    if (mu_begin_window(ctx, "Debug & Snapshots", def_rect)) {
        /* Tab strip matching Machine Setup convention */
        mu_layout_row(ctx, 4, (int[]){ 175, 165, 185, -1 }, rh_btn);
        if (mu_button(ctx, (wb->debug_tab == 0) ? "[Overview & Controls]" : "Overview & Controls")) {
            wb->debug_tab = 0;
        }
        if (mu_button(ctx, (wb->debug_tab == 1) ? "[Registers & State]" : "Registers & State")) {
            wb->debug_tab = 1;
        }
        if (mu_button(ctx, (wb->debug_tab == 2) ? "[Disassembly & Stack]" : "Disassembly & Stack")) {
            wb->debug_tab = 2;
        }
        if (mu_button(ctx, (wb->debug_tab == 3) ? "[Memory]" : "Memory")) {
            wb->debug_tab = 3;
        }

        if (wb->debug_tab == 1) {
            ui_draw_debug_tab_registers(wb, ctx, rh_lbl);
            mu_end_window(ctx);
            return;
        }
        if (wb->debug_tab == 2) {
            ui_draw_debug_tab_disasm(wb, ctx, rh_lbl, rh_inp, rh_btn);
            mu_end_window(ctx);
            return;
        }
        if (wb->debug_tab == 3) {
            ui_draw_debug_tab_memory(wb, ctx, rh_lbl, rh_inp, rh_btn);
            mu_end_window(ctx);
            return;
        }

        /* Tab 0: Overview & Controls (existing layout) */
        /* 1. Live CPU Readout */
        if (wb->host.cpu && wb->host.board) {
            uint32_t pc = 0U, sp = 0U, fp = 0U, lp = 0U, leds = 0U;
            uint64_t instr = 0U;
            bool halted = false, paused = false;
            wb_lock(wb);
            pc = (uint32_t)wb->host.cpu->pc.q.pointer;
            sp = (uint32_t)wb->host.cpu->sp.q.pointer;
            fp = (uint32_t)wb->host.cpu->fp.q.pointer;
            lp = (uint32_t)wb->host.cpu->lp.q.pointer;
            instr = wb->host.cpu->instr_count;
            halted = wb->host.cpu->halted;
            leds = wb->host.board->leds;
            paused = wb->host.con ? wb->host.con->cpu_paused : false;
            wb_unlock(wb);

            char reg_line[192];
            snprintf(reg_line, sizeof(reg_line),
                     "PC=0x%08X SP=0x%08X FP=0x%08X LP=0x%08X | LED=0x%X %s%s",
                     pc, sp, fp, lp, leds & 0x0FU,
                     paused ? "PAUSED " : "RUN ",
                     halted ? "HALTED" : "");
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, reg_line);

            char cnt_line[128];
            snprintf(cnt_line, sizeof(cnt_line), "Instructions: %" PRIu64, instr);
            mu_label(ctx, cnt_line);
        }

        /* 2. Snapshots, Capture, Bug Dump & Hot-Reload */
        mu_layout_row(ctx, 3, (int[]){ 220, 220, -1 }, rh_btn);
        if (mu_button(ctx, "Save Bug Dump (.zip)...")) {
            ui_launch_bug_report_dialog(wb);
        }
        if (mu_button(ctx, "Save .snap...")) {
            ui_launch_dialog(wb, DLG_SAVE_SNAP, 0U, true, k_snap_filters, 2);
        }
        if (mu_button(ctx, "Load .snap...")) {
            ui_launch_dialog(wb, DLG_LOAD_SNAP, 0U, false, k_snap_filters, 2);
        }
        mu_layout_row(ctx, 3, (int[]){ 220, 220, -1 }, rh_btn);
        bool rec_active = (wb->host.dbg) ? wb->host.dbg->video_rec.active : false;
        if (mu_button(ctx, rec_active ? "Stop .y4m Rec" : "Video Recording...")) {
            if (rec_active) {
                ui_video_stop_recording(wb);
            } else {
                ui_open_window(&wb->win_video_rec, &wb->reopen_video_rec);
            }
        }
        if (mu_button(ctx, "Screenshot...")) {
            ui_launch_dialog(wb, DLG_SAVE_SCREENSHOT, 0U, true, k_img_filters, 2);
        }
        if (mu_button(ctx, "Reload Core")) {
            ui_do_reload_core(wb);
        }

        /* 3. Time-Travel Checkpoints */
        if (mu_header_ex(ctx, "Time-Travel Checkpoints", MU_OPT_EXPANDED)) {
            mu_layout_row(ctx, 4, (int[]){ 186, 74, 152, -1 }, rh_inp);
            mu_textbox(ctx, wb->buf_ckpt_label, (int)sizeof(wb->buf_ckpt_label));
            mu_checkbox(ctx, "Pin", &wb->chk_ckpt_pin);
            if (mu_button(ctx, "Take Checkpoint") && wb->host.ckpts && wb->host.cpu &&
                wb->host.board && wb->host.mem) {
                const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
                uint32_t new_id = 0U;
                wb_lock(wb);
                IvoryStatus st = ivory_ckpt_take(wb->host.ckpts, wb->host.cpu,
                                                 wb->host.mem, wb->host.board, api,
                                                 wb->buf_ckpt_label, wb->chk_ckpt_pin != 0,
                                                 &new_id);
                wb_unlock(wb);
                wb_set_status(wb, (st == IVORY_OK) ? "Checkpoint taken" : "Checkpoint failed");
            }
            if (wb->host.ckpts) {
                wb_lock(wb);
                uint64_t upages = ivory_ckpt_unique_pages(wb->host.ckpts);
                uint64_t mem_kb = ivory_ckpt_memory_bytes(wb->host.ckpts) / 1024U;
                wb_unlock(wb);
                char mem_lbl[96];
                snprintf(mem_lbl, sizeof(mem_lbl), "COW: %" PRIu64 " pg (%" PRIu64 " KiB)",
                         upages, mem_kb);
                mu_label(ctx, mem_lbl);
            }

            mu_layout_row(ctx, 3, (int[]){ 186, 136, -1 }, rh_inp);
            mu_label(ctx, "Auto-Interval (ins):");
            mu_textbox(ctx, wb->buf_ckpt_interval, (int)sizeof(wb->buf_ckpt_interval));
            if (mu_button(ctx, "Apply Auto") && wb->host.ckpts) {
                uint32_t iv = 0U;
                if (parse_u32_auto(wb->buf_ckpt_interval, &iv)) {
                    wb_lock(wb);
                    ivory_ckpt_configure(wb->host.ckpts, wb->host.ckpts->max_checkpoints,
                                         wb->host.ckpts->ttl_seconds, (uint64_t)iv);
                    wb_unlock(wb);
                    wb_set_status(wb, "Updated auto-checkpoint interval");
                }
            }

            if (wb->host.ckpts) {
                mu_layout_row(ctx, 1, (int[]){ -1 }, 130);
                mu_begin_panel(ctx, "ckpt_list");
                wb_lock(wb);
                size_t n_ck = wb->host.ckpts->count;
                uint32_t ids[64];
                uint64_t ins[64];
                bool pins[64];
                char lbls[64][64];
                if (n_ck > 64U) {
                    n_ck = 64U;
                }
                for (size_t i = 0U; i < n_ck; i++) {
                    const IvoryCheckpoint *ck = wb->host.ckpts->items[i];
                    ids[i] = ck->id;
                    ins[i] = ck->instr_count;
                    pins[i] = ck->pinned;
                    snprintf(lbls[i], sizeof(lbls[i]), "%s", ck->label);
                }
                wb_unlock(wb);

                for (size_t i = 0U; i < n_ck; i++) {
                    mu_push_id(ctx, &ids[i], (int)sizeof(ids[i]));
                    mu_layout_row(ctx, 4, (int[]){ -220, 82, 68, -1 }, rh_inp);
                    char row[144];
                    snprintf(row, sizeof(row), "#%u  %" PRIu64 "  %s %.63s",
                             (unsigned)ids[i], ins[i],
                             pins[i] ? "[PIN]" : "     ", lbls[i]);
                    mu_label(ctx, row);
                    if (mu_button(ctx, "Rewind") && wb->host.cpu && wb->host.board && wb->host.mem) {
                        const IvoryCoreApi *api = wb->host.core_loader
                                                      ? wb->host.core_loader->api
                                                      : NULL;
                        wb_lock(wb);
                        IvoryStatus st = ivory_ckpt_restore(wb->host.ckpts, ids[i],
                                                            wb->host.cpu, wb->host.mem,
                                                            wb->host.board, api);
                        wb_unlock(wb);
                        wb_set_status(wb, (st == IVORY_OK) ? "Rewound checkpoint"
                                                           : "Rewind failed");
                    }
                    if (mu_button(ctx, pins[i] ? "Unpin" : "Pin")) {
                        wb_lock(wb);
                        (void)ivory_ckpt_pin(wb->host.ckpts, ids[i], !pins[i]);
                        wb_unlock(wb);
                    }
                    if (mu_button(ctx, "Del")) {
                        wb_lock(wb);
                        (void)ivory_ckpt_delete(wb->host.ckpts, ids[i]);
                        wb_unlock(wb);
                    }
                    mu_pop_id(ctx);
                }
                mu_end_panel(ctx);
            }
        }

        /* 4. Breakpoints & Watchpoints */
        if (mu_header_ex(ctx, "Breakpoints (0..7) & Watchpoints (0..3)", MU_OPT_EXPANDED)) {
            mu_layout_row(ctx, 4, (int[]){ 154, 146, 118, -1 }, rh_inp);
            mu_label(ctx, "BP VMA (hex/oct):");
            mu_textbox(ctx, wb->buf_bp_addr, (int)sizeof(wb->buf_bp_addr));
            if (mu_button(ctx, "Add BP") && wb->host.dbg) {
                uint32_t addr = 0U;
                if (parse_u32_auto(wb->buf_bp_addr, &addr)) {
                    wb_lock(wb);
                    if (wb->host.dbg->num_breakpoints < DEBUG_CTL_MAX_BREAKPOINTS) {
                        wb->host.dbg->breakpoints[wb->host.dbg->num_breakpoints++] = addr;
                    }
                    wb_unlock(wb);
                }
            }
            if (mu_button(ctx, "Clear All BPs") && wb->host.dbg) {
                wb_lock(wb);
                wb->host.dbg->num_breakpoints = 0U;
                wb_unlock(wb);
            }

            mu_layout_row(ctx, 4, (int[]){ 154, 146, 118, -1 }, rh_inp);
            mu_label(ctx, "WP Addr:");
            mu_textbox(ctx, wb->buf_wp_addr, (int)sizeof(wb->buf_wp_addr));
            if (mu_button(ctx, "Add WP VMA") && wb->host.mem) {
                const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
                uint32_t addr = 0U;
                if (api && parse_u32_auto(wb->buf_wp_addr, &addr)) {
                    uint32_t idx = 0U;
                    wb_lock(wb);
                    (void)api->ivory_mem_watch_add(wb->host.mem, true, addr, &idx);
                    wb_unlock(wb);
                }
            }
            if (mu_button(ctx, "Clear WPs") && wb->host.mem) {
                const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
                if (api) {
                    wb_lock(wb);
                    (void)api->ivory_mem_watch_clear(wb->host.mem, -1);
                    wb_unlock(wb);
                }
            }
        }
        mu_end_window(ctx);
    } else {
        wb->win_debug = false;
    }
}

static void ui_draw_video_rec_window(UiWorkbench *wb) {
    if (!wb->win_video_rec) {
        return;
    }
    mu_Context *ctx = &wb->mu;
    const int rh_lbl = wb->large_font ? 25 : 22;
    const int rh_inp = wb->large_font ? 28 : 25;
    const int rh_btn = wb->large_font ? 34 : 30;
    const mu_Rect def_rect = mu_rect(124, 84, 620, 418);
    ui_prepare_window_open(wb, &wb->reopen_video_rec, "Video Recording", def_rect);

    if (mu_begin_window(ctx, "Video Recording", def_rect)) {
        bool rec_active = false;
        uint32_t rec_fps = 15U;
        uint32_t rec_w = 0U, rec_h = 0U;
        uint64_t rec_frames = 0U;
        char rec_path[512] = "";
        char rec_wav_path[512] = "";
        bool trim = wb->host.con ? wb->host.con->overscan_trim : true;
        bool bezel = wb->host.con ? wb->host.con->status_bar_enabled : true;

        wb_lock(wb);
        if (wb->host.con) {
            trim = wb->host.con->overscan_trim;
            bezel = wb->host.con->status_bar_enabled;
        }
        if (wb->host.dbg) {
            rec_active = wb->host.dbg->video_rec.active;
            rec_fps = wb->host.dbg->video_rec.fps;
            rec_w = wb->host.dbg->video_rec.width;
            rec_h = wb->host.dbg->video_rec.height;
            rec_frames = wb->host.dbg->video_rec.frames_written;
            snprintf(rec_path, sizeof(rec_path), "%s", wb->host.dbg->video_rec.path);
            snprintf(rec_wav_path, sizeof(rec_wav_path), "%s", wb->host.dbg->video_rec.wav_path);
        }
        wb_unlock(wb);

        uint32_t cap_w = trim ? XL1200_OVERSCAN_TRIM_W : XL1200_CONSOLE_WIDTH;
        uint32_t cap_h = (trim ? XL1200_OVERSCAN_TRIM_H : XL1200_CONSOLE_HEIGHT) +
                         (bezel ? (uint32_t)XL1200_STATUS_BAR_HEIGHT : 0U);
        cap_w &= ~1U;
        cap_h &= ~1U;

        /* Row 1: Live Status & Telemetry */
        char status_line[256];
        if (rec_active) {
            uint64_t secs = (rec_fps > 0U) ? (rec_frames / (uint64_t)rec_fps) : 0U;
            snprintf(status_line, sizeof(status_line),
                     "RECORDING: %.96s  |  %ux%u @ %u fps  |  %" PRIu64 " frames (%02u:%02u)",
                     path_basename(rec_path), (unsigned)rec_w, (unsigned)rec_h,
                     (unsigned)rec_fps, rec_frames,
                     (unsigned)(secs / 60U), (unsigned)(secs % 60U));
        } else {
            snprintf(status_line, sizeof(status_line),
                     "IDLE  |  Capture: %ux%u (YUV4MPEG2 .y4m)  |  Target FPS: %d",
                     (unsigned)cap_w, (unsigned)cap_h, wb->video_fps);
        }
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, status_line);

        /* Row 2: Output File (.y4m) + Browse */
        mu_layout_row(ctx, 3, (int[]){ 118, -104, -1 }, rh_inp);
        mu_label(ctx, "Output (.y4m):");
        mu_textbox(ctx, wb->buf_video_path, (int)sizeof(wb->buf_video_path));
        if (mu_button(ctx, "Browse...") && !rec_active) {
            ui_launch_video_save_dialog(wb, false);
        }

        /* Row 3: Frame Rate Presets + Custom FPS */
        static const int k_fps_presets[5] = { 10, 15, 24, 30, 60 };
        mu_layout_row(ctx, 7, (int[]){ 118, 56, 56, 56, 56, 56, -1 }, rh_inp);
        mu_label(ctx, "Frame Rate:");
        for (int i = 0; i < 5; i++) {
            char flbl[16];
            snprintf(flbl, sizeof(flbl), "%d", k_fps_presets[i]);
            bool sel = (wb->video_fps == k_fps_presets[i]);
            mu_Color old_btn = ctx->style->colors[MU_COLOR_BUTTON];
            if (sel) {
                ctx->style->colors[MU_COLOR_BUTTON] = ctx->style->colors[MU_COLOR_BUTTONFOCUS];
            }
            if (mu_button(ctx, flbl) && !rec_active) {
                wb->video_fps = k_fps_presets[i];
                snprintf(wb->buf_video_fps, sizeof(wb->buf_video_fps), "%d", wb->video_fps);
            }
            ctx->style->colors[MU_COLOR_BUTTON] = old_btn;
        }
        mu_textbox(ctx, wb->buf_video_fps, (int)sizeof(wb->buf_video_fps));

        /* Row 4: Capture Geometry Options */
        if (rec_active) {
            char lock_line[224];
            uint32_t act_head = wb->host.dbg ? wb->host.dbg->video_rec.target_head : 0U;
            snprintf(lock_line, sizeof(lock_line),
                     "Geometry locked (%ux%u, %s%s%s)",
                     (unsigned)rec_w, (unsigned)rec_h,
                     (act_head > 0U) ? "VME Color Head"
                                     : (trim ? "B&W trimmed" : "B&W 1152x880"),
                     (act_head == 0U && bezel) ? ", LED bezel" : "",
                     rec_wav_path[0] ? ", + .wav audio" : "");
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_inp);
            mu_label(ctx, lock_line);
        } else {
            int chk_trim = trim ? 1 : 0;
            int chk_bezel = bezel ? 1 : 0;
            mu_layout_row(ctx, 2, (int[]){ 280, -1 }, rh_inp);
            if (mu_checkbox(ctx, "Trim Overscan Border", &chk_trim) && wb->host.con) {
                wb_lock(wb);
                wb->host.con->overscan_trim = (chk_trim != 0);
                __atomic_store_n(&wb->host.con->vram_dirty, true, __ATOMIC_RELEASE);
                wb_unlock(wb);
            }
            if (mu_checkbox(ctx, "Include Status LED Bezel", &chk_bezel) && wb->host.con) {
                wb_lock(wb);
                wb->host.con->status_bar_enabled = (chk_bezel != 0);
                __atomic_store_n(&wb->host.con->vram_dirty, true, __ATOMIC_RELEASE);
                wb_unlock(wb);
            }
        }

        /* Row 5: Start / Stop Primary Controls */
        mu_layout_row(ctx, 2, (int[]){ 220, -1 }, rh_btn);
        {
            mu_Color old_btn = ctx->style->colors[MU_COLOR_BUTTON];
            mu_Color old_hov = ctx->style->colors[MU_COLOR_BUTTONHOVER];
            mu_Color old_foc = ctx->style->colors[MU_COLOR_BUTTONFOCUS];
            if (rec_active) {
                ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(168, 38, 44, 255);
                ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(196, 52, 58, 255);
                ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(214, 68, 74, 255);
                if (mu_button(ctx, "Stop Recording")) {
                    ui_video_stop_recording(wb);
                }
            } else {
                ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(38, 126, 72, 255);
                ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(48, 152, 88, 255);
                ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(60, 174, 102, 255);
                if (mu_button(ctx, "Start Recording")) {
                    if (wb->buf_video_path[0] != '\0') {
                        ui_video_start_recording(wb, wb->buf_video_path);
                    } else {
                        ui_launch_video_save_dialog(wb, true);
                    }
                }
            }
            ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;
        }
        if (rec_active) {
            char prog_line[128];
            uint64_t secs = (rec_fps > 0U) ? (rec_frames / (uint64_t)rec_fps) : 0U;
            snprintf(prog_line, sizeof(prog_line),
                     "Async encoder active: %" PRIu64 " frames (%02u:%02u)",
                     rec_frames, (unsigned)(secs / 60U), (unsigned)(secs % 60U));
            mu_label(ctx, prog_line);
        } else {
            if (mu_button(ctx, "Save As & Start...")) {
                ui_launch_video_save_dialog(wb, true);
            }
        }

        /* Row 6: Optional Audio Sidecar (.wav) Toggle */
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_inp);
        if (rec_active) {
            char wav_line[224];
            if (rec_wav_path[0] != '\0') {
                snprintf(wav_line, sizeof(wav_line),
                         "Audio sidecar active: %.160s (48 kHz S16 mono)",
                         path_basename(rec_wav_path));
            } else {
                snprintf(wav_line, sizeof(wav_line), "Audio sidecar: disabled for this recording");
            }
            mu_label(ctx, wav_line);
        } else {
            if (mu_checkbox(ctx, "Record Audio Sidecar (.wav)", &wb->chk_video_rec_audio) &&
                wb->host.dbg) {
                wb_lock(wb);
                wb->host.dbg->video_rec.record_audio = (wb->chk_video_rec_audio != 0);
                wb_unlock(wb);
            }
        }

        /* Row 6b: Optional Color Head Selector (placed below Row 6 so Start/Stop & Audio coords stay fixed) */
        if (!rec_active) {
            char head_labels[SDL_CONSOLE_MAX_COLOR_HEADS][48];
            uint32_t nheads = wb_enum_color_heads(wb, head_labels);
            if (nheads > 0U) {
                if (wb->video_target_head > (int)nheads) {
                    wb->video_target_head = (int)nheads;
                }
                mu_layout_row(ctx, 3, (int[]){ 118, 170, -1 }, rh_inp);
                mu_label(ctx, "Capture Head:");
                if (mu_button(ctx, wb->video_target_head == 0 ? "[B&W Console]" : "B&W Console")) {
                    wb->video_target_head = 0;
                }
                {
                    int cur_c = (wb->video_target_head > 0) ? wb->video_target_head : 1;
                    char clbl[80];
                    if (nheads == 1U) {
                        snprintf(clbl, sizeof(clbl), "%s",
                                 wb->video_target_head == 1 ? "[Color Head 1]" : "Color Head 1");
                    } else if (wb->video_target_head > 0) {
                        snprintf(clbl, sizeof(clbl), "[Color %d/%u: %.24s]",
                                 cur_c, (unsigned)nheads, head_labels[cur_c - 1]);
                    } else {
                        snprintf(clbl, sizeof(clbl), "Color 1/%u: %.24s",
                                 (unsigned)nheads, head_labels[0]);
                    }
                    if (mu_button(ctx, clbl)) {
                        if (wb->video_target_head <= 0) {
                            wb->video_target_head = 1;
                        } else if ((uint32_t)wb->video_target_head < nheads) {
                            wb->video_target_head++;
                        } else {
                            wb->video_target_head = 1;
                        }
                    }
                }
            } else {
                wb->video_target_head = 0;
            }
        }

        /* Row 7-8: FFmpeg Conversion Hint */
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        if (wb->chk_video_rec_audio || rec_wav_path[0] != '\0') {
            mu_label(ctx, "Tip: Mux YUV4MPEG2 (.y4m) + PCM (.wav) to MP4 with ffmpeg:");
            mu_label(ctx, "  ffmpeg -i out.y4m -i out.wav -c:v libx264 -c:a aac out.mp4");
        } else {
            mu_label(ctx, "Tip: Convert YUV4MPEG2 (.y4m) to MP4 with ffmpeg:");
            mu_label(ctx, "  ffmpeg -i <file>.y4m -c:v libx264 -pix_fmt yuv420p out.mp4");
        }

        mu_end_window(ctx);
    } else {
        wb->win_video_rec = false;
    }
}

static void ui_eval_repl_input(UiWorkbench *wb) {
    if (!wb || wb->repl_input[0] == '\0') {
        return;
    }
    char expr[UI_REPL_INPUT_CAP];
    snprintf(expr, sizeof(expr), "%s", wb->repl_input);

    /* Record history */
    if (wb->repl_hist_count < UI_REPL_HIST_CAP) {
        snprintf(wb->repl_hist[wb->repl_hist_count], UI_REPL_INPUT_CAP, "%s", expr);
        wb->repl_hist_count++;
    } else {
        memmove(wb->repl_hist[0], wb->repl_hist[1],
                (UI_REPL_HIST_CAP - 1U) * UI_REPL_INPUT_CAP);
        snprintf(wb->repl_hist[UI_REPL_HIST_CAP - 1U], UI_REPL_INPUT_CAP, "%s", expr);
    }
    wb->repl_hist_pos = (int)wb->repl_hist_count;
    wb->repl_input[0] = '\0';

    char prompt_line[UI_REPL_INPUT_CAP + 4U];
    snprintf(prompt_line, sizeof(prompt_line), "> %s", expr);
    wb_repl_append(wb, prompt_line);

    EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
    if (!sc) {
        wb_repl_append(wb, "ERR: s7 script runtime not initialized");
        return;
    }
    char out[2048] = "";
    char err[512] = "";
    if (emu_script_eval_string(sc, expr, NULL, out, sizeof(out), err, sizeof(err))) {
        wb_repl_append(wb, out[0] ? out : "#<unspecified>");
    } else {
        wb_repl_append(wb, err[0] ? err : "ERR: evaluation failed");
    }
}

static void ui_draw_repl_window(UiWorkbench *wb) {
    if (!wb->win_repl) {
        return;
    }
    mu_Context *ctx = &wb->mu;
    const int rh_btn = wb->large_font ? 31 : 27;
    const mu_Rect def_rect = mu_rect(124, 92, 660, 420);
    ui_prepare_window_open(wb, &wb->reopen_repl, "s7 Lisp REPL", def_rect);

    if (mu_begin_window(ctx, "s7 Lisp REPL", def_rect)) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, -(rh_btn + 8));
        mu_begin_panel(ctx, "repl_out");
        mu_layout_row(ctx, 1, (int[]){ -1 }, -1);
        mu_text(ctx, wb->repl_log[0] ? wb->repl_log : "; s7 Scheme REPL ready. Type (emu/state) and press Enter.");
        mu_end_panel(ctx);

        mu_layout_row(ctx, 3, (int[]){ -156, 72, -1 }, rh_btn);
        int res = mu_textbox(ctx, wb->repl_input, (int)sizeof(wb->repl_input));
        wb->repl_input_id = ctx->last_id;
        if ((res & MU_RES_SUBMIT) != 0) {
            mu_set_focus(ctx, wb->repl_input_id);
            ui_eval_repl_input(wb);
        }
        if (mu_button(ctx, "Eval")) {
            ui_eval_repl_input(wb);
        }
        if (mu_button(ctx, "Clear")) {
            wb->repl_log[0] = '\0';
        }
        mu_end_window(ctx);
    } else {
        wb->win_repl = false;
    }
}

/* ========================================================================== *
 * 7. SDL3 Input Translation, Hotkeys & Overlay Hooks                         *
 * ========================================================================== */

static int sdl_key_to_mu_key(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LSHIFT:
    case SDL_SCANCODE_RSHIFT:    return MU_KEY_SHIFT;
    case SDL_SCANCODE_LCTRL:
    case SDL_SCANCODE_RCTRL:     return MU_KEY_CTRL;
    case SDL_SCANCODE_LALT:
    case SDL_SCANCODE_RALT:      return MU_KEY_ALT;
    case SDL_SCANCODE_BACKSPACE: return MU_KEY_BACKSPACE;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:  return MU_KEY_RETURN;
    default:                     return 0;
    }
}

static bool format_hotkey_string(const SDL_KeyboardEvent *kev, char *out, size_t cap) {
    if (!kev || !out || cap < 8U) {
        return false;
    }
    const char *keyname = NULL;
    char single[2] = { 0, 0 };
    if (kev->scancode >= SDL_SCANCODE_F1 && kev->scancode <= SDL_SCANCODE_F12) {
        static const char *const k_fkeys[12] = {
            "F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12"
        };
        keyname = k_fkeys[kev->scancode - SDL_SCANCODE_F1];
    } else if (kev->scancode >= SDL_SCANCODE_A && kev->scancode <= SDL_SCANCODE_Z &&
               (kev->mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) != 0U) {
        single[0] = (char)('A' + (kev->scancode - SDL_SCANCODE_A));
        keyname = single;
    } else {
        return false;
    }

    snprintf(out, cap, "%s%s%s%s",
             ((kev->mod & SDL_KMOD_CTRL) != 0U)  ? "Ctrl+"  : "",
             ((kev->mod & SDL_KMOD_ALT) != 0U)   ? "Alt+"   : "",
             ((kev->mod & SDL_KMOD_SHIFT) != 0U) ? "Shift+" : "",
             keyname);
    return true;
}

static void ui_queue_text_input(UiWorkbench *wb, const char *text) {
    if (!wb || !text || text[0] == '\0') {
        return;
    }
    size_t cap = sizeof(wb->mu.input_text);
    size_t cur = strlen(wb->mu.input_text);
    size_t room = (cur + 1U < cap) ? (cap - 1U - cur) : 0U;
    size_t len = strlen(text);

    /* If nothing is queued yet, push the leading slice immediately into mu.input_text. */
    size_t offset = 0U;
    if (wb->pending_text[0] == '\0' && room > 0U) {
        size_t take = (len < room) ? len : room;
        char chunk[32];
        if (take >= sizeof(chunk)) {
            take = sizeof(chunk) - 1U;
        }
        memcpy(chunk, text, take);
        chunk[take] = '\0';
        mu_input_text(&wb->mu, chunk);
        offset = take;
    }
    if (offset < len) {
        size_t plen = strlen(wb->pending_text);
        size_t proom = (plen + 1U < sizeof(wb->pending_text))
                           ? (sizeof(wb->pending_text) - 1U - plen)
                           : 0U;
        size_t add = len - offset;
        if (add > proom) {
            add = proom;
        }
        if (add > 0U) {
            memcpy(wb->pending_text + plen, text + offset, add);
            wb->pending_text[plen + add] = '\0';
        }
    }
}

static void ui_drain_pending_text(UiWorkbench *wb) {
    if (!wb || wb->pending_text[0] == '\0') {
        return;
    }
    if (wb->mu.focus == 0) {
        wb->pending_text[0] = '\0';
        return;
    }
    size_t cap = sizeof(wb->mu.input_text);
    size_t cur = strlen(wb->mu.input_text);
    size_t room = (cur + 1U < cap) ? (cap - 1U - cur) : 0U;
    if (room == 0U) {
        return;
    }
    size_t plen = strlen(wb->pending_text);
    size_t take = (plen < room) ? plen : room;
    char chunk[32];
    if (take >= sizeof(chunk)) {
        take = sizeof(chunk) - 1U;
    }
    memcpy(chunk, wb->pending_text, take);
    chunk[take] = '\0';
    mu_input_text(&wb->mu, chunk);
    memmove(wb->pending_text, wb->pending_text + take, plen - take + 1U);
}

static bool ui_point_over_container(const mu_Context *ctx, int x, int y) {
    for (int i = 0; i < ctx->root_list.idx; i++) {
        const mu_Container *c = ctx->root_list.items[i];
        if (c && c->open &&
            x >= c->rect.x && x < (c->rect.x + c->rect.w) &&
            y >= c->rect.y && y < (c->rect.y + c->rect.h)) {
            return true;
        }
    }
    return false;
}

static bool ui_overlay_handle_event(void *vctx, const void *sdl_event,
                                    int out_w, int out_h, bool is_fullscreen) {
    UiWorkbench *wb = (UiWorkbench *)vctx;
    const SDL_Event *ev = (const SDL_Event *)sdl_event;
    if (!wb || !ev) {
        return false;
    }
    (void)out_w;
    (void)out_h;

    wb->last_click_dismissed_menu = false;

    switch (ev->type) {
    case SDL_EVENT_MOUSE_MOTION: {
        int mx = (int)ev->motion.x;
        int my = (int)ev->motion.y;
        mu_input_mousemove(&wb->mu, mx, my);
        if ((!is_fullscreen && my < XL1200_TOP_MENUBAR_HEIGHT) ||
            wb->open_menu != TOP_MENU_NONE ||
            ui_point_over_container(&wb->mu, mx, my)) {
            return true;
        }
        return false;
    }

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        int mx = (int)ev->button.x;
        int my = (int)ev->button.y;
        int mb = 0;
        if (ev->button.button == SDL_BUTTON_LEFT) {
            mb = MU_MOUSE_LEFT;
        } else if (ev->button.button == SDL_BUTTON_RIGHT) {
            mb = MU_MOUSE_RIGHT;
        } else if (ev->button.button == SDL_BUTTON_MIDDLE) {
            mb = MU_MOUSE_MIDDLE;
        }
        bool over_bar = (!is_fullscreen && my < XL1200_TOP_MENUBAR_HEIGHT);
        bool over_drop = (wb->open_menu != TOP_MENU_NONE &&
                          mx >= wb->dropdown_rect.x &&
                          mx < (wb->dropdown_rect.x + wb->dropdown_rect.w) &&
                          my >= wb->dropdown_rect.y &&
                          my < (wb->dropdown_rect.y + wb->dropdown_rect.h));
        bool over_ui = over_bar || over_drop || ui_point_over_container(&wb->mu, mx, my);

        if (ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            if (wb->open_menu != TOP_MENU_NONE && !over_bar && !over_drop) {
                wb->open_menu = TOP_MENU_NONE;
                wb->dropdown_rect = mu_rect(0, 0, 0, 0);
                if (!over_ui) {
                    wb->last_click_dismissed_menu = true;
                    return true; /* Dismiss dropdown WITHOUT clicking through to mouse capture */
                }
            }
            if (mb) {
                mu_input_mousedown(&wb->mu, mx, my, mb);
            }
            return over_ui;
        } else {
            if (mb) {
                mu_input_mouseup(&wb->mu, mx, my, mb);
            }
            return over_ui || (wb->mu.focus != 0);
        }
    }

    case SDL_EVENT_MOUSE_WHEEL:
        if (wb->mu.hover_root != NULL) {
            mu_input_scroll(&wb->mu, (int)(ev->wheel.x * -30.0f), (int)(ev->wheel.y * -30.0f));
            return true;
        }
        return false;

    case SDL_EVENT_TEXT_INPUT:
        if (wb->mu.focus != 0) {
            ui_queue_text_input(wb, ev->text.text);
            return true;
        }
        return false;

    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        bool is_down = (ev->type == SDL_EVENT_KEY_DOWN);
        int mk = sdl_key_to_mu_key(ev->key.scancode);

        if (is_down && ev->key.scancode == SDL_SCANCODE_ESCAPE && wb->open_menu != TOP_MENU_NONE) {
            wb->open_menu = TOP_MENU_NONE;
            return true;
        }

        if (wb->mu.focus != 0) {
            /* Clipboard Ctrl+V paste into focused microui textbox */
            if (is_down && ev->key.scancode == SDL_SCANCODE_V &&
                (ev->key.mod & SDL_KMOD_CTRL) != 0U) {
                char *clip = SDL_GetClipboardText();
                if (clip) {
                    ui_queue_text_input(wb, clip);
                    SDL_free(clip);
                }
                return true;
            }
            /* Clipboard Ctrl+C copy of REPL input when focused */
            if (is_down && ev->key.scancode == SDL_SCANCODE_C &&
                (ev->key.mod & SDL_KMOD_CTRL) != 0U &&
                wb->mu.focus == wb->repl_input_id && wb->repl_input[0] != '\0') {
                (void)SDL_SetClipboardText(wb->repl_input);
                return true;
            }
            /* REPL Up/Down history recall */
            if (is_down && wb->mu.focus == wb->repl_input_id && wb->repl_hist_count > 0U) {
                if (ev->key.scancode == SDL_SCANCODE_UP) {
                    if (wb->repl_hist_pos > 0) {
                        wb->repl_hist_pos--;
                    }
                    snprintf(wb->repl_input, sizeof(wb->repl_input), "%s",
                             wb->repl_hist[wb->repl_hist_pos]);
                    return true;
                } else if (ev->key.scancode == SDL_SCANCODE_DOWN) {
                    if (wb->repl_hist_pos + 1 < (int)wb->repl_hist_count) {
                        wb->repl_hist_pos++;
                        snprintf(wb->repl_input, sizeof(wb->repl_input), "%s",
                                 wb->repl_hist[wb->repl_hist_pos]);
                    } else {
                        wb->repl_hist_pos = (int)wb->repl_hist_count;
                        wb->repl_input[0] = '\0';
                    }
                    return true;
                }
            }
            if (mk) {
                if (is_down) {
                    mu_input_keydown(&wb->mu, mk);
                } else {
                    mu_input_keyup(&wb->mu, mk);
                }
            }
            return true;
        }

        /* Unfocused hotkeys (F11 fullscreen + registered s7 actions) */
        if (is_down && !ev->key.repeat && wb->open_menu == TOP_MENU_NONE) {
            if (ev->key.scancode == SDL_SCANCODE_F11) {
                if (wb->host.toggle_fullscreen) {
                    wb->host.toggle_fullscreen(wb->host.host_ctx);
                } else if (wb->atlas_renderer) {
                    SDL_Window *w = SDL_GetRenderWindow(wb->atlas_renderer);
                    if (w) {
                        bool fs = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != 0U;
                        (void)SDL_SetWindowFullscreen(w, !fs);
                    }
                }
                return true;
            }
            EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
            char hk[48];
            if (sc && format_hotkey_string(&ev->key, hk, sizeof(hk))) {
                char err[256] = "";
                if (emu_script_trigger_hotkey(sc, hk, err, sizeof(err))) {
                    wb_set_status(wb, "Triggered hotkey action");
                    return true;
                }
            }
        }
        return false;
    }

    default:
        return false;
    }
}

static bool ui_overlay_allow_mouse_capture(void *vctx) {
    const UiWorkbench *wb = (const UiWorkbench *)vctx;
    if (!wb) {
        return true;
    }
    if ((wb->host.unconfigured && *wb->host.unconfigured) || wb_powered_off(wb)) {
        return false;
    }
    if (wb->open_menu != TOP_MENU_NONE || wb->last_click_dismissed_menu) {
        return false;
    }
    if (wb->mu.focus != 0 || wb->mu.hover_root != NULL || wb->last_hover_any) {
        return false;
    }
    return true;
}

static bool wb_serial_term_attach(void *ctx, uint8_t ch, char *err_buf, size_t err_cap) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb || !wb->host.serial_host) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "serial host unavailable");
        }
        return false;
    }
    bool ok = serial_host_configure(wb->host.serial_host, ch, "terminal", err_buf, err_cap);
    if (ok && wb->host.cfg) {
        if (ch == 0U) {
            snprintf(wb->host.cfg->serial_a, sizeof(wb->host.cfg->serial_a), "terminal");
            snprintf(wb->buf_serial_a, sizeof(wb->buf_serial_a), "terminal");
        } else if (ch == 1U) {
            snprintf(wb->host.cfg->serial_b, sizeof(wb->host.cfg->serial_b), "terminal");
            snprintf(wb->buf_serial_b, sizeof(wb->buf_serial_b), "terminal");
        } else if (ch == XL1200_SERIAL_CH_CONSOLE) {
            snprintf(wb->host.cfg->serial_console, sizeof(wb->host.cfg->serial_console), "terminal");
            snprintf(wb->buf_serial_console, sizeof(wb->buf_serial_console), "terminal");
        }
    }
    return ok;
}

static bool wb_serial_term_copy_clip(void *ctx, const char *text, size_t len) {
    (void)ctx;
    return sdl_console_clipboard_set(text, len);
}

static void wb_subwin_set_status(void *ctx, const char *msg) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    wb_set_status(wb, msg);
}

static void wb_wizard_on_browse(void *ctx, UiWizardBrowseKind kind) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb) {
        return;
    }
    switch (kind) {
    case UI_WIZ_BROWSE_PARENT_DIR:
        ui_launch_folder_dialog(wb, DLG_WIZ_PARENT_DIR,
                                wb->wizard.parent_dir[0] ? wb->wizard.parent_dir : NULL);
        break;
    case UI_WIZ_BROWSE_EXISTING_DISK:
        ui_launch_dialog(wb, DLG_WIZ_EXISTING_DISK, 0U, false, k_disk_filters, 2);
        break;
    case UI_WIZ_BROWSE_ROM_LOW:
        ui_launch_dialog(wb, DLG_WIZ_ROM_LOW, 0U, false, k_rom_filters, 2);
        break;
    case UI_WIZ_BROWSE_ROM_HI:
        ui_launch_dialog(wb, DLG_WIZ_ROM_HI, 0U, false, k_rom_filters, 2);
        break;
    case UI_WIZ_BROWSE_KERNEL:
        ui_launch_dialog(wb, DLG_WIZ_KERNEL, 0U, false, k_rom_filters, 2);
        break;
    default:
        break;
    }
}

static void wb_wizard_on_machine_created(void *ctx, const char *scm_path, const char *name) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb || !scm_path || scm_path[0] == '\0') {
        return;
    }
    (void)name;
    (void)wb_open_machine_config(wb, scm_path);
}

static bool wb_ft_get_status_cb(void *ctx, FrameThrowerStatus *out) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb || !out) {
        return false;
    }
    if (wb->host.get_ft_status) {
        return wb->host.get_ft_status(wb->host.host_ctx, out);
    }
    if (wb->host.board && wb->host.core_loader && wb->host.core_loader->api &&
        wb->host.core_loader->api->vme_framethrower_get_status) {
        wb_lock(wb);
        bool ok = wb->host.core_loader->api->vme_framethrower_get_status(wb->host.board, out);
        wb_unlock(wb);
        return ok;
    }
    return false;
}

static bool wb_ft_reconfig_vin_cb(void *ctx, const char *spec, char *err_buf, size_t err_cap) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb || !wb->host.reconfigure_ft_video_in) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "live video-in switching unavailable");
        }
        return false;
    }
    return wb->host.reconfigure_ft_video_in(wb->host.host_ctx, spec, err_buf, err_cap);
}

static bool wb_ft_reconfig_vout_cb(void *ctx, const char *spec, char *err_buf, size_t err_cap) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb || !wb->host.reconfigure_ft_video_out) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "live video-out switching unavailable");
        }
        return false;
    }
    return wb->host.reconfigure_ft_video_out(wb->host.host_ctx, spec, err_buf, err_cap);
}

static void wb_ft_browse_vin_cb(void *ctx) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    ui_launch_dialog(wb, DLG_FT_VIDEO_IN_FILE, 0U, false, k_ft_vin_filters, 2);
}

static void wb_ft_browse_vout_cb(void *ctx) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    ui_launch_dialog(wb, DLG_FT_VIDEO_OUT_FILE, 0U, true, k_y4m_filters, 2);
}

static void wb_ft_toggle_monitor_cb(void *ctx) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb) {
        return;
    }
    if (wb->host.toggle_color_monitor) {
        wb->host.toggle_color_monitor(wb->host.host_ctx);
    } else if (wb->host.con) {
        bool vis = sdl_console_is_color_head_visible(wb->host.con, 0U);
        sdl_console_set_color_head_visible(wb->host.con, 0U, !vis);
    }
}

static void wb_ft_save_screenshot_cb(void *ctx) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    ui_launch_dialog(wb, DLG_FT_COLOR_SCREENSHOT, 0U, true, k_ppm_filters, 2);
}

static void ui_draw_kbd_sheet_window(UiWorkbench *wb) {
    if (!wb->win_kbd_sheet) {
        return;
    }
    const char *title = "Symbolics Keyboard & Soft-Keys";
    mu_Rect def_rect = mu_rect(36, 48, wb->large_font ? 1000 : 920, wb->large_font ? 440 : 390);
    ui_prepare_window_open(wb, &wb->reopen_kbd_sheet, title, def_rect);

    UiSoftKeyDef custom_keys[EMU_SCRIPT_MAX_SOFT_KEYS];
    size_t custom_count = 0U;
    EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
    if (sc) {
        size_t n = emu_script_soft_key_count(sc);
        if (n > EMU_SCRIPT_MAX_SOFT_KEYS) {
            n = EMU_SCRIPT_MAX_SOFT_KEYS;
        }
        for (size_t i = 0U; i < n; i++) {
            if (emu_script_soft_key_get(sc, i, &custom_keys[custom_count])) {
                custom_count++;
            }
        }
    }

    bool req_type_clip = false;
    bool req_stop_clip = false;
    UiKbdSheetDrawParams params;
    memset(&params, 0, sizeof(params));
    params.profile = wb->host.con ? (IvoryKeymapId)sdl_console_get_keymap(wb->host.con)
                                  : IVORY_KEYMAP_PC_101;
    params.host_keymap = NULL;
    params.emit = wb_emit_slb_cb;
    params.emit_ctx = wb;
    params.custom_keys = (custom_count > 0U) ? custom_keys : NULL;
    params.custom_key_count = custom_count;
    params.clipboard_typing_active = ui_clipboard_typer_active(&wb->clip_typer);
    params.clipboard_typing_remaining = ui_clipboard_typer_remaining(&wb->clip_typer);
    params.out_request_type_clipboard = &req_type_clip;
    params.out_request_stop_clipboard = &req_stop_clip;

    bool still_open = ui_kbd_sheet_draw_window(&wb->mu, &wb->kbd_sheet, title,
                                               def_rect.x, def_rect.y, def_rect.w, def_rect.h,
                                               &params);
    if (req_type_clip) {
        wb_start_clipboard_typing(wb);
    }
    if (req_stop_clip) {
        ui_clipboard_typer_stop(&wb->clip_typer, wb_emit_slb_cb, wb);
        wb_set_status(wb, "Stopped clipboard typing");
    }
    if (!still_open) {
        wb->win_kbd_sheet = false;
        ui_kbd_sheet_release_all(&wb->kbd_sheet, wb_emit_slb_cb, wb);
    }
}

static void ui_draw_serial_term_window(UiWorkbench *wb) {
    if (!wb->serial_term.open) {
        return;
    }
    mu_Rect def_rect = mu_rect(120, 64, wb->large_font ? 780 : 700, wb->large_font ? 520 : 460);
    ui_prepare_window_open(wb, &wb->serial_term.reopen, UI_SERIAL_TERM_WINDOW_TITLE, def_rect);

    UiSerialTermHost st_host;
    memset(&st_host, 0, sizeof(st_host));
    st_host.ctx = wb;
    st_host.serial_host = wb->host.serial_host;
    st_host.large_font = wb->large_font;
    st_host.attach_terminal = wb_serial_term_attach;
    st_host.copy_clipboard = wb_serial_term_copy_clip;
    st_host.set_status = wb_subwin_set_status;

    (void)ui_serial_term_draw(&wb->serial_term, &wb->mu, &st_host);
}

static void ui_draw_ft_panel_window(UiWorkbench *wb) {
    if (!wb->ft_panel.open) {
        return;
    }
    mu_Rect def_rect = mu_rect(160, 60, wb->large_font ? 580 : 520, wb->large_font ? 520 : 460);
    ui_prepare_window_open(wb, &wb->ft_panel.reopen, UI_FT_PANEL_WINDOW_TITLE, def_rect);

    UiFtPanelHost ft_host;
    memset(&ft_host, 0, sizeof(ft_host));
    ft_host.ctx = wb;
    ft_host.large_font = wb->large_font;
    ft_host.get_ft_status = wb_ft_get_status_cb;
    ft_host.active_video_in_spec = (wb->host.cfg && wb->host.cfg->framethrower_video_in[0])
                                       ? wb->host.cfg->framethrower_video_in
                                       : "bars";
    ft_host.video_in_bound_port = wb->host.get_ft_video_in_bound_port
                                      ? wb->host.get_ft_video_in_bound_port(wb->host.host_ctx)
                                      : 0U;
    ft_host.active_video_out_spec = (wb->host.cfg) ? wb->host.cfg->framethrower_video_out : "";
    ft_host.video_out_active = wb->host.is_ft_video_out_active
                                   ? wb->host.is_ft_video_out_active(wb->host.host_ctx)
                                   : false;
    ft_host.color_monitor_visible = wb->host.con
                                        ? sdl_console_is_color_head_visible(wb->host.con, 0U)
                                        : false;
    ft_host.reconfigure_ft_video_in = wb_ft_reconfig_vin_cb;
    ft_host.reconfigure_ft_video_out = wb_ft_reconfig_vout_cb;
    ft_host.browse_video_in_file = wb_ft_browse_vin_cb;
    ft_host.browse_video_out_file = wb_ft_browse_vout_cb;
    ft_host.toggle_color_monitor = wb_ft_toggle_monitor_cb;
    ft_host.save_color_screenshot = wb_ft_save_screenshot_cb;
    ft_host.set_status = wb_subwin_set_status;

    (void)ui_ft_panel_draw(&wb->ft_panel, &wb->mu, &ft_host);
}

static void ui_draw_machine_wizard_window(UiWorkbench *wb) {
    if (!wb->wizard.open) {
        return;
    }
    mu_Rect def_rect = mu_rect(170, 52, wb->large_font ? 760 : 720, wb->large_font ? 640 : 600);
    ui_prepare_window_open(wb, &wb->wizard.reopen, UI_WIZARD_WINDOW_TITLE, def_rect);

    UiWizardCallbacks wcb;
    memset(&wcb, 0, sizeof(wcb));
    wcb.ctx = wb;
    wcb.on_browse = wb_wizard_on_browse;
    wcb.on_machine_created = wb_wizard_on_machine_created;

    (void)ui_wizard_draw(&wb->wizard, &wb->mu, &wcb, &wb->prefs, wb->host.cfg);
}

static void ui_overlay_render(void *vctx, void *sdl_renderer,
                              int out_w, int out_h, bool is_fullscreen,
                              bool *want_text_input) {
    UiWorkbench *wb = (UiWorkbench *)vctx;
    SDL_Renderer *r = (SDL_Renderer *)sdl_renderer;
    if (!wb) {
        if (want_text_input) {
            *want_text_input = false;
        }
        return;
    }

    wb->frame_counter++;
    wb->last_out_w = out_w;
    wb->last_out_h = out_h;
    wb->last_is_fullscreen = is_fullscreen;

    /* Drain any completed native SDL3 file dialog results on Main Thread */
    ui_drain_dialog_result(wb);
    ui_drain_pending_text(wb);

    /* Tick paced clipboard typer on Main Thread; stop cleanly on power-off or pause */
    if (ui_clipboard_typer_active(&wb->clip_typer)) {
        if (wb_powered_off(wb) || (wb->host.dbg && wb->host.dbg->paused)) {
            ui_clipboard_typer_stop(&wb->clip_typer, wb_emit_slb_cb, wb);
        } else {
            (void)ui_clipboard_typer_tick(&wb->clip_typer, emu_mono_ns(), wb_emit_slb_cb, wb);
        }
    }

    if (is_fullscreen) {
        wb->open_menu = TOP_MENU_NONE;
    }

    mu_begin(&wb->mu);
    if (!is_fullscreen) {
        ui_draw_top_menubar(wb, out_w);
        ui_draw_open_dropdown(wb, out_w);
    }
    ui_draw_machine_setup(wb);
    ui_draw_media_manager(wb);
    ui_draw_net_serial(wb);
    ui_draw_debug_window(wb);
    ui_draw_video_rec_window(wb);
    ui_draw_repl_window(wb);
    ui_draw_kbd_sheet_window(wb);
    ui_draw_serial_term_window(wb);
    ui_draw_ft_panel_window(wb);
    ui_draw_machine_wizard_window(wb);
    mu_end(&wb->mu);

    if (r) {
        ui_flush_mu_commands(wb, r);
    }

    wb->last_hover_any = (wb->mu.hover_root != NULL) ||
                         (wb->open_menu != TOP_MENU_NONE);
    wb->last_want_text_input = (wb->mu.focus != 0);
    if (want_text_input) {
        *want_text_input = wb->last_want_text_input;
    }
}

/* ========================================================================== *
 * 8. Public Lifecycle & Test Introspection API                               *
 * ========================================================================== */

static void ui_apply_dark_theme(UiWorkbench *wb) {
    mu_Style *s = wb->mu.style;
    s->font           = (mu_Font)(wb->large_font ? &k_ui_font_large_atlas : &k_ui_font_normal_atlas);
    s->title_height   = wb->large_font ? 32 : 28;
    s->padding        = wb->large_font ? 9 : 8;
    s->spacing        = wb->large_font ? 7 : 6;
    s->scrollbar_size = 14;
    s->thumb_size     = 12;
    s->colors[MU_COLOR_TEXT]        = mu_color(238, 243, 250, 255);
    s->colors[MU_COLOR_BORDER]      = mu_color(84,  98,  120, 255);
    s->colors[MU_COLOR_WINDOWBG]    = mu_color(22,  26,  33,  252);
    s->colors[MU_COLOR_TITLEBG]     = mu_color(31,  38,  50,  255);
    s->colors[MU_COLOR_TITLETEXT]   = mu_color(232, 240, 252, 255);
    s->colors[MU_COLOR_PANELBG]     = mu_color(16,  20,  26,  255);
    s->colors[MU_COLOR_BUTTON]      = mu_color(48,  58,  74,  255);
    s->colors[MU_COLOR_BUTTONHOVER] = mu_color(68,  84,  108, 255);
    s->colors[MU_COLOR_BUTTONFOCUS] = mu_color(88,  110, 144, 255);
    s->colors[MU_COLOR_BASE]        = mu_color(13,  16,  22,  255);
    s->colors[MU_COLOR_BASEHOVER]   = mu_color(20,  26,  36,  255);
    s->colors[MU_COLOR_BASEFOCUS]   = mu_color(26,  36,  52,  255);
    s->colors[MU_COLOR_SCROLLBASE]  = mu_color(18,  22,  28,  255);
    s->colors[MU_COLOR_SCROLLTHUMB] = mu_color(82,  96,  118, 255);
}

UiWorkbench *ui_workbench_create(const UiWorkbenchHost *host) {
    UiWorkbench *wb = (UiWorkbench *)calloc(1U, sizeof(UiWorkbench));
    if (!wb) {
        return NULL;
    }
    if (host) {
        wb->host = *host;
    }
    ui_dlg_mu_ensure();
    wb->dlg_mb = (UiDialogMailbox *)calloc(1U, sizeof(UiDialogMailbox));
    if (!wb->dlg_mb) {
        free(wb);
        return NULL;
    }
    wb->dlg_mb->active_gen = 1U;
    wb->confirm_commit_tid = -1;
    wb->confirm_reset_tid = -1;
    wb->setup_ram_mw = 8;
    wb->setup_ivfb_heads = 1;
    wb->chk_audio_enabled = 1;
    wb->setup_audio_volume = (int)XL1200_AUDIO_DEFAULT_VOLUME;
    wb->chk_video_rec_audio = (wb->host.dbg && wb->host.dbg->video_rec.record_audio) ? 1 : 0;
    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "256");
    snprintf(wb->buf_ckpt_interval, sizeof(wb->buf_ckpt_interval), "0");
    wb->video_fps = 15;
    snprintf(wb->buf_video_fps, sizeof(wb->buf_video_fps), "15");
    wb->chk_attach_t0 = 1;
    wb->debug_follow_pc = 1;
    wb->debug_mem_addr = UINT32_C(0xF8007162);
    snprintf(wb->buf_debug_disasm_addr, sizeof(wb->buf_debug_disasm_addr), "0xF8007162");
    snprintf(wb->buf_debug_mem_addr, sizeof(wb->buf_debug_mem_addr), "0xF8007162");

    /* Load persistent user preferences (prefs.scm) and apply when present */
    bool prefs_loaded = ui_prefs_load(&wb->prefs, NULL);
    if (prefs_loaded) {
        wb->large_font = wb->prefs.large_font;
        if (wb->host.con) {
            sdl_console_set_scale_mode(wb->host.con, (Xl1200ScaleMode)wb->prefs.scale_mode);
            sdl_console_set_crt_mode(wb->host.con, (Xl1200CrtMode)wb->prefs.crt_mode);
            sdl_console_set_release_hotkey(wb->host.con,
                                           (Xl1200ReleaseHotkey)wb->prefs.release_hotkey);
            wb->host.con->overscan_trim = wb->prefs.overscan_trim;
            wb->host.con->status_bar_enabled = wb->prefs.status_bar;
        }
        if (wb->prefs.audio_muted) {
            wb_set_audio_muted(wb, true);
        }
        if (wb->prefs.audio_volume <= 100U && wb->host.cfg &&
            wb->host.cfg->audio_volume == XL1200_AUDIO_DEFAULT_VOLUME &&
            wb->prefs.audio_volume != XL1200_AUDIO_DEFAULT_VOLUME) {
            wb_set_audio_volume(wb, (uint8_t)wb->prefs.audio_volume);
        }
    }
    if (wb->host.cfg) {
        if (wb->host.cfg->rom_path[0] == '\0' && wb->prefs.default_rom_low[0] != '\0') {
            snprintf(wb->host.cfg->rom_path, sizeof(wb->host.cfg->rom_path),
                     "%.511s", wb->prefs.default_rom_low);
        }
        if (wb->host.cfg->rom_hi_path[0] == '\0' && wb->prefs.default_rom_hi[0] != '\0') {
            snprintf(wb->host.cfg->rom_hi_path, sizeof(wb->host.cfg->rom_hi_path),
                     "%.511s", wb->prefs.default_rom_hi);
        }
        if (wb->host.cfg->kernel_path[0] == '\0' && wb->prefs.default_kernel[0] != '\0') {
            snprintf(wb->host.cfg->kernel_path, sizeof(wb->host.cfg->kernel_path),
                     "%.511s", wb->prefs.default_kernel);
        }
    }
    if (wb->host.active_config_path && wb->host.active_config_path[0] != '\0') {
        const char *mname = (wb->host.cfg && wb->host.cfg->name[0]) ? wb->host.cfg->name : NULL;
        ui_prefs_add_recent(&wb->prefs, wb->host.active_config_path, mname);
        (void)ui_prefs_save(&wb->prefs, NULL);
    }

    ui_wizard_init(&wb->wizard, &wb->prefs, wb->host.cfg);
    ui_kbd_sheet_init(&wb->kbd_sheet);
    ui_clipboard_typer_init(&wb->clip_typer);
    ui_serial_term_init(&wb->serial_term);
    if (wb->host.serial_host) {
        serial_host_set_tap(wb->host.serial_host, ui_serial_term_on_bytes, &wb->serial_term);
    }
    ui_ft_panel_init(&wb->ft_panel);

    mu_init(&wb->mu);
    wb->mu.text_width = ui_text_width;
    wb->mu.text_height = ui_text_height;
    ui_apply_dark_theme(wb);
    wb_sync_setup_from_cfg(wb);
    wb_sync_net_serial_from_cfg(wb);
    return wb;
}

void ui_workbench_destroy(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb->host.serial_host) {
        serial_host_set_tap(wb->host.serial_host, NULL, NULL);
    }
    ui_clipboard_typer_stop(&wb->clip_typer, wb_emit_slb_cb, wb);
    ui_kbd_sheet_release_all(&wb->kbd_sheet, wb_emit_slb_cb, wb);
    ui_serial_term_destroy(&wb->serial_term);
    if (wb->dlg_mb) {
        bool still_in_flight = false;
        ui_dlg_mu_ensure();
        emu_mutex_lock(&g_ui_dlg_mu);
        wb->dlg_mb->active_gen++;
        still_in_flight = wb->dlg_mb->in_flight;
        emu_mutex_unlock(&g_ui_dlg_mu);
        if (!still_in_flight) {
            free(wb->dlg_mb);
        }
        /* If a native portal dialog callback is still in-flight on exit, leaking
         * the tiny 1KB mailbox avoids any UAF when the callback later returns. */
        wb->dlg_mb = NULL;
    }
    for (int i = 0; i < 4; i++) {
        if (wb->atlas_tex[i]) {
            SDL_DestroyTexture(wb->atlas_tex[i]);
            wb->atlas_tex[i] = NULL;
        }
    }
    free(wb);
}

static void ui_open_setup_tab(UiWorkbench *wb, int tab) {
    if (!wb) {
        return;
    }
    if (!wb->win_machine_setup) {
        wb_sync_setup_from_cfg(wb);
    }
    wb->setup_tab = tab;
    wb->win_machine_setup = true;
    wb->reopen_machine_setup = true;
}

void ui_workbench_open_machine_setup(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    wb_sync_setup_from_cfg(wb);
    wb->win_machine_setup = true;
    wb->reopen_machine_setup = true;
}

bool ui_workbench_save_bug_report(UiWorkbench *wb, const char *path,
                                  char *err_buf, size_t err_cap) {
    if (!wb || !path || path[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "invalid arguments");
        }
        return false;
    }
    if (wb->host.save_bug_report) {
        return wb->host.save_bug_report(wb->host.host_ctx, path, err_buf, err_cap);
    }
    wb_lock(wb);
    IvoryBugReportParams brp;
    memset(&brp, 0, sizeof(brp));
    brp.cfg = wb->host.cfg;
    brp.active_cfg_path = wb->host.active_config_path;
    brp.dbg = wb->host.dbg;
    brp.serial_host = wb->host.serial_host;
    brp.ckpts = wb->host.ckpts;
    brp.cpu = wb->host.cpu;
    brp.mem = wb->host.mem;
    brp.board = wb->host.board;
    brp.api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    brp.include_snapshot = true;
    IvoryStatus st = ivory_bug_report_save_zip(path, &brp, err_buf, err_cap);
    wb_unlock(wb);
    return st == IVORY_OK;
}

void ui_workbench_fill_overlay(UiWorkbench *wb, Xl1200UiOverlay *out_ov) {
    if (!out_ov) {
        return;
    }
    memset(out_ov, 0, sizeof(*out_ov));
    if (!wb) {
        return;
    }
    out_ov->ctx = wb;
    out_ov->handle_event = ui_overlay_handle_event;
    out_ov->render = ui_overlay_render;
    out_ov->allow_mouse_capture = ui_overlay_allow_mouse_capture;
}

void ui_workbench_get_state_for_test(const UiWorkbench *wb,
                                     UiWorkbenchTestState *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!wb) {
        return;
    }
    out->menubar_open = (wb->open_menu != TOP_MENU_NONE);
    out->machine_setup_open = wb->win_machine_setup;
    out->media_manager_open = wb->win_media_manager;
    out->net_serial_open = wb->win_net_serial;
    out->debug_open = wb->win_debug;
    out->debug_tab = wb->debug_tab;
    out->video_rec_open = wb->win_video_rec;
    out->repl_open = wb->win_repl;
    out->kbd_sheet_open = wb->win_kbd_sheet;
    out->serial_term_open = wb->serial_term.open;
    out->ft_panel_open = wb->ft_panel.open;
    out->machine_wizard_open = wb->wizard.open;
    out->want_text_input = wb->last_want_text_input;
    out->hover_any = wb->last_hover_any;
    out->allow_mouse_capture = ui_overlay_allow_mouse_capture((void *)wb);
    out->last_out_w = wb->last_out_w;
    out->last_out_h = wb->last_out_h;
    out->last_is_fullscreen = wb->last_is_fullscreen;
    out->audio_muted = wb_is_audio_muted(wb);
    out->audio_volume = wb_get_audio_volume(wb);
    out->video_rec_audio = (wb->chk_video_rec_audio != 0);
}

void ui_workbench_open_debug_tab(UiWorkbench *wb, int tab) {
    if (!wb) {
        return;
    }
    if (tab < 0 || tab > 3) {
        tab = 0;
    }
    wb->debug_tab = tab;
    wb->win_debug = true;
    wb->reopen_debug = true;
}
