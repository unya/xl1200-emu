/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui.h — SDL3 Overlay Contract & microui Workbench API
 *
 * From-scratch C11 public interface connecting sdl_console.c (passive hardware
 * VRAM + 28px LED strip + SDL3 window) with ui_workbench.c (22px top menu bar
 * and floating microui workbenches).
 *
 * Isolation invariant:
 *   sdl_console.c depends ONLY on Xl1200UiOverlay and sdl_console_set_overlay()
 *   defined here — zero link-time dependency on microui.o, ui_workbench.o, or
 *   emu_script.o, keeping test_console lean and libivory_core 100% UI-free.
 */

#ifndef IVORY_UI_H
#define IVORY_UI_H

#include "ivory_shell.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XL1200_TOP_MENUBAR_HEIGHT 28
#define XL1200_TABBAR_HEIGHT      26

/* Forward declarations so sdl_console.c stays free of script/serial/snapshot headers */
struct EmuMachineConfig;
struct EmuScriptCtx;
struct Xl1200SerialHost;
struct Xl1200Audio;
struct FrameThrowerStatus;

/* ========================================================================== *
 * 1. SDL3 Console Overlay Hook (implemented in sdl_console.c)                *
 * ========================================================================== */

typedef struct Xl1200UiOverlay {
    void *ctx;
    /* Feed an SDL_Event in window coordinates; returns true if consumed by UI. */
    bool (*handle_event)(void *ctx, const void *sdl_event,
                         int out_w, int out_h, bool is_fullscreen);
    /* Render UI overlay into SDL_Renderer after the console texture; sets *want_text_input. */
    void (*render)(void *ctx, void *sdl_renderer,
                   int out_w, int out_h, bool is_fullscreen,
                   bool *want_text_input);
    /* Returns true if clicking inside the VRAM rect is permitted to enter mouse capture. */
    bool (*allow_mouse_capture)(void *ctx);
} Xl1200UiOverlay;

void sdl_console_set_overlay(Xl1200Console *con, const Xl1200UiOverlay *ov);
bool sdl_console_get_vram_rect(const Xl1200Console *con,
                               float *x, float *y, float *w, float *h);

/* Uncaptured multi-head host pointer + clipboard bridge for IVPV (shell-only) */
typedef struct Xl1200PvMouseSink {
    void *ctx;
    bool (*is_abs_active)(void *ctx);
    void (*on_abs_mouse)(void *ctx, uint8_t screen_id,
                         uint16_t x, uint16_t y, bool in_window,
                         uint8_t buttons, int8_t wheel_delta);
    void (*on_clipboard_update)(void *ctx);
} Xl1200PvMouseSink;

void sdl_console_set_pv_mouse_sink(Xl1200Console *con, const Xl1200PvMouseSink *sink);
bool sdl_console_clipboard_get(char *dst, size_t cap, size_t *out_len);
bool sdl_console_clipboard_set(const char *text, size_t len);

/* ========================================================================== *
 * 2. microui Workbench Host Contract (implemented in ui_workbench.c)         *
 * ========================================================================== */

typedef struct UiWorkbench UiWorkbench;

typedef struct UiWorkbenchHost {
    void                    *host_ctx;

    /* Shared emulator runtime state (Main Thread owned or protected by lock_state) */
    struct EmuMachineConfig *cfg;
    char                    *active_config_path;
    size_t                   active_config_path_cap;
    bool                    *unconfigured;
    struct EmuScriptCtx    **script_ctx;
    DebugCtlServer          *dbg;
    struct Xl1200SerialHost *serial_host;
    struct Xl1200Audio      *audio;
    IvoryCoreLoader         *core_loader;
    IvoryCheckpointStore    *ckpts;
    IvoryCpu                *cpu;
    MerlinBoard             *board;
    IvoryMem                *mem;
    Xl1200Console           *con;
    bool                     cli_has_overscan_trim;
    bool                     cli_no_status_bar;

    /* Runtime synchronization & lifecycle hooks (all called on Main Thread) */
    void (*lock_state)(void *ctx);
    void (*unlock_state)(void *ctx);
    void (*request_wake)(void *ctx);
    void (*request_quit)(void *ctx);
    void (*set_paused)(void *ctx, bool paused);

    /* Optional high-level machine actions (NULL falls back to direct debug_ctl/core calls) */
    bool (*apply_identity_and_nvram)(void *ctx, char *err_buf, size_t err_cap);
    bool (*cold_boot_from_cfg)(void *ctx, bool unpause, char *err_buf, size_t err_cap);
    bool (*reload_core)(void *ctx, char *err_buf, size_t err_cap);
    bool (*reconfigure_net)(void *ctx, char *err_buf, size_t err_cap);
    bool (*save_nvram_now)(void *ctx, char *err_buf, size_t err_cap);
    bool (*toggle_fullscreen)(void *ctx);
    bool (*save_snapshot)(void *ctx, const char *path, char *err_buf, size_t err_cap);
    bool (*load_snapshot)(void *ctx, const char *path, char *err_buf, size_t err_cap);
    bool (*take_screenshot)(void *ctx, const char *path, bool include_panel,
                            char *err_buf, size_t err_cap);
    bool (*toggle_video_rec)(void *ctx, const char *path_or_null, uint32_t fps,
                             char *err_buf, size_t err_cap);
    bool (*save_bug_report)(void *ctx, const char *path, char *err_buf, size_t err_cap);

    /* FrameThrower / AVP live hooks & SLB soft-key / clipboard injection */
    bool (*reconfigure_ft_video_in)(void *ctx, const char *spec,
                                    char *err_buf, size_t err_cap);
    bool (*reconfigure_ft_video_out)(void *ctx, const char *spec,
                                     char *err_buf, size_t err_cap);
    bool (*get_ft_status)(void *ctx, struct FrameThrowerStatus *out);
    uint16_t (*get_ft_video_in_bound_port)(void *ctx);
    bool (*is_ft_video_out_active)(void *ctx);
    void (*toggle_color_monitor)(void *ctx);
    bool (*save_color_screenshot)(void *ctx, const char *path,
                                  char *err_buf, size_t err_cap);
    void (*emit_slb_packet)(void *ctx, uint16_t slb_packet);
} UiWorkbenchHost;

typedef struct UiWorkbenchTestState {
    bool menubar_open;
    bool machine_setup_open;
    bool repl_open;
    bool kbd_sheet_open;
    bool serial_term_open;
    bool want_text_input;
    bool hover_any;
    bool allow_mouse_capture;
    int  last_out_w;
    int  last_out_h;
    bool last_is_fullscreen;
    bool audio_muted;
    uint8_t audio_volume;
} UiWorkbenchTestState;

UiWorkbench *ui_workbench_create(const UiWorkbenchHost *host);
void         ui_workbench_destroy(UiWorkbench *wb);
void         ui_workbench_open_machine_setup(UiWorkbench *wb);
bool         ui_workbench_save_bug_report(UiWorkbench *wb, const char *path,
                                          char *err_buf, size_t err_cap);
void         ui_workbench_fill_overlay(UiWorkbench *wb, Xl1200UiOverlay *out_ov);
void         ui_workbench_get_state_for_test(const UiWorkbench *wb,
                                             UiWorkbenchTestState *out);
bool         ui_workbench_find_label_rect(const UiWorkbench *wb, const char *label,
                                          int *x, int *y, int *w, int *h);
bool         ui_clone_machine_config(const struct EmuMachineConfig *src,
                                     const char *new_name,
                                     const char *new_nvram_path,
                                     struct EmuMachineConfig *dst);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_H */
