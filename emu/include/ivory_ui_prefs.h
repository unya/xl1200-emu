/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_prefs.h — Persistent User Preferences, Recent Machines & ROM Library
 *
 * Zero-dependency C11 interface for loading/saving user-level emulator
 * preferences in clean S-expression format (prefs.scm).
 */

#ifndef IVORY_UI_PREFS_H
#define IVORY_UI_PREFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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

void ui_prefs_init_defaults(UiUserPrefs *prefs);
bool ui_prefs_default_path(char *buf, size_t cap);
bool ui_prefs_load(UiUserPrefs *prefs, const char *path_or_null);
bool ui_prefs_save(const UiUserPrefs *prefs, const char *path_or_null);
void ui_prefs_add_recent(UiUserPrefs *prefs, const char *path, const char *name);
void ui_prefs_clear_recent(UiUserPrefs *prefs);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_PREFS_H */
