/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_wizard.h — New / Clone XL1200 Machine Wizard & Identity Generator
 *
 * Separates pure headless creation/cloning helpers from the floating microui
 * wizard window so both interactive GUI and automated unit tests can invoke
 * machine creation, cloning, and identity generation directly.
 */

#ifndef IVORY_UI_WIZARD_H
#define IVORY_UI_WIZARD_H

#include "ivory_script.h"
#include "ivory_ui_prefs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mu_Context mu_Context;

#define UI_WIZARD_WINDOW_TITLE "Machine Wizard"

typedef enum UiWizardMode {
    UI_WIZ_MODE_NEW   = 0,
    UI_WIZ_MODE_CLONE = 1
} UiWizardMode;

typedef enum UiWizardPreset {
    UI_WIZ_PRESET_GENERA83_32MW    = 0, /* Genera 8.3 (32 MW) */
    UI_WIZ_PRESET_GENERA83_FT      = 1, /* Genera 8.3 + FrameThrower (32 MW) */
    UI_WIZ_PRESET_GENERA811_SGRAPH = 2, /* Genera 8.1.1 S-Graphics (16 MW + 4B FT + FPU + AVP) */
    UI_WIZ_PRESET_MINIMAL_8MW      = 3  /* Minimal (8 MW) */
} UiWizardPreset;

typedef enum UiWizardDiskPolicy {
    UI_WIZ_DISK_OVERLAY  = 0, /* COW .ovl referencing source image */
    UI_WIZ_DISK_COPY     = 1, /* Copy image file into target directory */
    UI_WIZ_DISK_SHARE_RO = 2, /* Reference source image read-only */
    UI_WIZ_DISK_SKIP     = 3  /* Omit this SCSI target from clone */
} UiWizardDiskPolicy;

typedef enum UiWizardBrowseKind {
    UI_WIZ_BROWSE_PARENT_DIR    = 0,
    UI_WIZ_BROWSE_EXISTING_DISK = 1,
    UI_WIZ_BROWSE_ROM_LOW       = 2,
    UI_WIZ_BROWSE_ROM_HI        = 3,
    UI_WIZ_BROWSE_KERNEL        = 4
} UiWizardBrowseKind;

typedef struct UiWizardNewParams {
    char               name[128];
    char               parent_dir[512];
    UiWizardPreset     preset;
    uint32_t           ram_mw;                  /* 0 = use preset default */
    bool               create_fepfs_disk;
    uint32_t           fepfs_size_mb;           /* e.g. 256, 512, 1200 (0 = 512) */
    char               existing_disk_path[512]; /* used when !create_fepfs_disk */
    char               rom_path[512];           /* optional; falls back to prefs */
    char               rom_hi_path[512];        /* optional; falls back to prefs */
    char               kernel_path[512];        /* optional; falls back to prefs */
    const UiUserPrefs *prefs;                   /* optional; pre-fills ROMs if unset */
} UiWizardNewParams;

typedef struct UiWizardCloneParams {
    char               name[128];
    char               parent_dir[512];
    UiWizardDiskPolicy disk_policy[EMU_MACHINE_MAX_SCSI];
} UiWizardCloneParams;

typedef struct UiWizardCallbacks {
    void *ctx;
    void (*on_browse)(void *ctx, UiWizardBrowseKind kind);
    void (*on_machine_created)(void *ctx, const char *scm_path, const char *name);
} UiWizardCallbacks;

typedef struct UiWizardState {
    bool               open;
    bool               reopen;
    UiWizardMode       mode;

    /* New Machine form state */
    char               new_name[128];
    char               parent_dir[512];
    UiWizardPreset     preset;
    int                disk_mode;        /* 0=create FEPFS, 1=attach existing, 2=none */
    int                fepfs_size_idx;   /* 0=256 MiB, 1=512 MiB, 2=1200 MiB */
    char               existing_disk[512];
    char               rom_low[512];
    char               rom_hi[512];
    char               kernel_path[512];

    /* Clone Current Machine form state */
    char               clone_name[128];
    UiWizardDiskPolicy clone_policy[EMU_MACHINE_MAX_SCSI];

    /* Status / error banner */
    char               status_msg[256];
    bool               status_is_error;
} UiWizardState;

/* Headless core helpers */
void ui_wizard_slugify(const char *name, char *out, size_t cap);
void ui_wizard_generate_identity(MerlinIdentityConfig *id, uint32_t avoid_serial);
bool ui_wizard_create_new_machine(const UiWizardNewParams *p,
                                  char *out_scm_path, size_t cap,
                                  char *err, size_t err_cap);
bool ui_wizard_clone_machine(const EmuMachineConfig *src,
                             const UiWizardCloneParams *p,
                             char *out_scm_path, size_t cap,
                             char *err, size_t err_cap);

/* Floating microui wizard lifecycle & rendering */
void ui_wizard_init(UiWizardState *st, const UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg);
void ui_wizard_open(UiWizardState *st, UiWizardMode mode,
                    const UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg);
void ui_wizard_apply_browse_result(UiWizardState *st, UiWizardBrowseKind kind,
                                   const char *path);
bool ui_wizard_draw(UiWizardState *st, mu_Context *ctx,
                    const UiWizardCallbacks *cb,
                    UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_WIZARD_H */
