/*
 * SPDX-License-Identifier: MIT
 *
 * ui_machine_wizard.c — New / Clone XL1200 Machine Wizard & Identity Generator
 *
 * Pure C11 implementation (zero SDL dependency; microui-only for UI draw).
 */

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_ui_wizard.h"
#include "microui.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#endif

/* -------------------------------------------------------------------------- *
 * Internal Helpers                                                           *
 * -------------------------------------------------------------------------- */

static void wiz_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1U;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void wiz_set_err(char *err, size_t err_cap, const char *msg) {
    if (!err || err_cap == 0U) {
        return;
    }
    wiz_copy_str(err, err_cap, msg ? msg : "unknown error");
}

static const char *wiz_basename(const char *path) {
    if (!path || path[0] == '\0') {
        return "";
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return (base[0] != '\0') ? base : path;
}

static bool wiz_mkdir_one(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return true;
    }
#if defined(_WIN32)
    if (_mkdir(dir) == 0 || errno == EEXIST) {
        return true;
    }
    DWORD attr = GetFileAttributesA(dir);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0U);
#else
    if (mkdir(dir, 0755) == 0 || errno == EEXIST) {
        return true;
    }
    struct stat st;
    return (stat(dir, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static bool wiz_mkdir_p(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return false;
    }
    char buf[1024];
    size_t len = strlen(dir);
    if (len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, dir, len + 1U);

    while (len > 1U && (buf[len - 1U] == '/' || buf[len - 1U] == '\\')) {
        if (len == 3U && buf[1] == ':') {
            break;
        }
        buf[--len] = '\0';
    }

    size_t start = 0U;
    if (buf[0] == '/' || buf[0] == '\\') {
        start = 1U;
    } else if (len >= 3U && isalpha((unsigned char)buf[0]) && buf[1] == ':' &&
               (buf[2] == '/' || buf[2] == '\\')) {
        start = 3U;
    }

    for (size_t i = start; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0] != '\0' && !wiz_mkdir_one(buf)) {
                return false;
            }
            buf[i] = saved;
        }
    }
    return wiz_mkdir_one(buf);
}

static bool wiz_join_path(char *out, size_t cap, const char *dir, const char *leaf) {
    if (!out || cap < 2U || !dir || !leaf) {
        return false;
    }
    size_t dlen = strlen(dir);
    while (dlen > 1U && (dir[dlen - 1U] == '/' || dir[dlen - 1U] == '\\')) {
        if (dlen == 3U && dir[1] == ':') {
            break;
        }
        dlen--;
    }
#if defined(_WIN32)
    char sep = '\\';
#else
    char sep = '/';
#endif
    bool need_sep = (dlen > 0U && dir[dlen - 1U] != '/' && dir[dlen - 1U] != '\\');
    int n = snprintf(out, cap, "%.*s%s%.*s",
                     (int)(dlen < cap ? dlen : cap - 1U), dir,
                     need_sep ? (sep == '\\' ? "\\" : "/") : "",
                     (int)(cap > 1U ? cap - 1U : 0U), leaf);
    return (n > 0 && (size_t)n < cap);
}

static bool wiz_copy_file(const char *src_path, const char *dst_path,
                          char *err, size_t err_cap) {
    if (!src_path || src_path[0] == '\0' || !dst_path || dst_path[0] == '\0') {
        wiz_set_err(err, err_cap, "invalid copy path");
        return false;
    }
    FILE *in = fopen(src_path, "rb");
    if (!in) {
        snprintf(err, err_cap, "cannot open source disk: %.*s",
                 (int)(err_cap > 32U ? err_cap - 32U : 0U), src_path);
        return false;
    }
    FILE *out = fopen(dst_path, "wb");
    if (!out) {
        fclose(in);
        snprintf(err, err_cap, "cannot create copied disk: %.*s",
                 (int)(err_cap > 32U ? err_cap - 32U : 0U), dst_path);
        return false;
    }

    uint8_t *buf = (uint8_t *)malloc(65536U);
    if (!buf) {
        fclose(out);
        fclose(in);
        (void)emu_unlink_file(dst_path);
        wiz_set_err(err, err_cap, "out of memory copying disk image");
        return false;
    }

    bool ok = true;
    while (true) {
        size_t got = fread(buf, 1U, 65536U, in);
        if (got > 0U) {
            if (fwrite(buf, 1U, got, out) != got) {
                ok = false;
                break;
            }
        }
        if (got < 65536U) {
            if (ferror(in)) {
                ok = false;
            }
            break;
        }
    }

    free(buf);
    if (fflush(out) != 0) {
        ok = false;
    }
    if (fclose(out) != 0) {
        ok = false;
    }
    fclose(in);

    if (!ok) {
        (void)emu_unlink_file(dst_path);
        snprintf(err, err_cap, "I/O error copying disk image to %.*s",
                 (int)(err_cap > 40U ? err_cap - 40U : 0U), dst_path);
        return false;
    }
    return true;
}

/* SplitMix64 mixer for plausible non-colliding identity generation */
static uint64_t wiz_next_rand64(void) {
    static uint64_t s_state = 0U;
    static uint64_t s_counter = 0U;
    s_counter++;
    uint64_t seed = s_state ^ emu_mono_ns() ^ ((uint64_t)emu_pid() << 32) ^
                    ((uint64_t)time(NULL) * UINT64_C(0x9E3779B97F4A7C15)) ^
                    (s_counter * UINT64_C(0xBF58476D1CE4E5B9));
    seed += UINT64_C(0x9E3779B97F4A7C15);
    uint64_t z = seed;
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    z = z ^ (z >> 31);
    s_state = z;
    return z;
}

/* -------------------------------------------------------------------------- *
 * Public Headless Helpers                                                    *
 * -------------------------------------------------------------------------- */

void ui_wizard_slugify(const char *name, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    size_t w = 0U;
    bool prev_dash = true;
    if (name) {
        for (const char *p = name; *p != '\0' && w + 1U < cap; p++) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c)) {
                out[w++] = (char)tolower(c);
                prev_dash = false;
            } else if (!prev_dash) {
                out[w++] = '-';
                prev_dash = true;
            }
        }
    }
    while (w > 0U && out[w - 1U] == '-') {
        w--;
    }
    out[w] = '\0';
    if (w == 0U) {
        wiz_copy_str(out, cap, "xl1200-machine");
    }
}

void ui_wizard_generate_identity(MerlinIdentityConfig *id, uint32_t avoid_serial) {
    if (!id) {
        return;
    }
    memset(id, 0, sizeof(*id));
    id->io0_part_number = UINT32_C(170082);
    id->io0_mfg_rev = 1U;
    id->io0_func_rev = 1U;
    id->io0_minor_rev = 0U;
    id->monitor_type = 0U;
    id->eco_reg = 0U;
    id->rtc_offset_sec = 0;
    id->update_rtc_offset = false;

    /* main_serial in 1000..9999, distinct from avoid_serial */
    uint32_t main_ser = 1000U + (uint32_t)(wiz_next_rand64() % UINT64_C(9000));
    if (avoid_serial >= 1000U && avoid_serial <= 9999U && main_ser == avoid_serial) {
        main_ser = (main_ser < 9999U) ? (main_ser + 1U) : 1000U;
    }
    id->main_serial = main_ser;

    /* io0_serial in 1000..9999 */
    id->io0_serial = 1000U + (uint32_t)(wiz_next_rand64() % UINT64_C(9000));

    /* Plausible XL1200 manufacturing date: 1990-01-01 (2922) .. 1994-12-31 (4747)
     * in days since 1982-01-01. */
    uint16_t mfg_days = (uint16_t)(2922U + (uint32_t)(wiz_next_rand64() % UINT64_C(1826)));
    id->main_mfg_days = mfg_days;
    id->io0_mfg_days = mfg_days;

    /* Symbolics OUI 08:00:05:xx:yy:zz (non-zero, non-broadcast low 24 bits) */
    uint32_t nic = (uint32_t)(wiz_next_rand64() & UINT64_C(0xFFFFFF));
    if (nic == 0U || nic == UINT32_C(0xFFFFFF)) {
        nic = UINT32_C(0x001200);
    }
    id->mac_addr[0] = 0x08U;
    id->mac_addr[1] = 0x00U;
    id->mac_addr[2] = 0x05U;
    id->mac_addr[3] = (uint8_t)((nic >> 16) & 0xFFU);
    id->mac_addr[4] = (uint8_t)((nic >> 8) & 0xFFU);
    id->mac_addr[5] = (uint8_t)(nic & 0xFFU);
}

bool ui_wizard_create_new_machine(const UiWizardNewParams *p,
                                  char *out_scm_path, size_t cap,
                                  char *err, size_t err_cap) {
    if (out_scm_path && cap > 0U) {
        out_scm_path[0] = '\0';
    }
    if (err && err_cap > 0U) {
        err[0] = '\0';
    }
    if (!p || p->name[0] == '\0') {
        wiz_set_err(err, err_cap, "machine name is required");
        return false;
    }
    if (p->parent_dir[0] == '\0') {
        wiz_set_err(err, err_cap, "parent directory is required");
        return false;
    }

    char slug[96];
    ui_wizard_slugify(p->name, slug, sizeof(slug));

    char target_dir[512];
    if (!wiz_join_path(target_dir, sizeof(target_dir), p->parent_dir, slug)) {
        wiz_set_err(err, err_cap, "target machine directory path is too long");
        return false;
    }
    if (!wiz_mkdir_p(target_dir)) {
        wiz_set_err(err, err_cap, "failed to create target machine directory");
        return false;
    }

    EmuMachineConfig cfg;
    emu_machine_config_init_defaults(&cfg);
    cfg.has_machine_def = true;
    wiz_copy_str(cfg.name, sizeof(cfg.name), p->name);
    ui_wizard_generate_identity(&cfg.identity, 0U);
    cfg.has_custom_mac = true;

    /* Preset hardware configuration */
    switch (p->preset) {
    case UI_WIZ_PRESET_GENERA83_FT:
        cfg.ram_mw = 32U;
        cfg.vme_framethrower = true;
        cfg.framethrower_boards = VME_FRAMETHROWER_BOARDS_AUTO;
        cfg.framethrower_mode = FT_MODE_AUTO;
        break;
    case UI_WIZ_PRESET_GENERA811_SGRAPH:
        cfg.ram_mw = 16U;
        cfg.vme_framethrower = true;
        cfg.framethrower_boards = VME_FRAMETHROWER_BOARDS_4;
        cfg.framethrower_mode = FT_MODE_LLE;
        cfg.framethrower_fpu = true;
        cfg.framethrower_avp_mask = FT_AVP_MASK_ALL;
        break;
    case UI_WIZ_PRESET_MINIMAL_8MW:
        cfg.ram_mw = 8U;
        cfg.vme_framethrower = false;
        break;
    case UI_WIZ_PRESET_GENERA83_32MW:
    default:
        cfg.ram_mw = 32U;
        cfg.vme_framethrower = false;
        break;
    }
    if (p->ram_mw > 0U) {
        cfg.ram_mw = p->ram_mw;
    }

    /* Local NVRAM path inside target directory */
    char nvram_leaf[112];
    snprintf(nvram_leaf, sizeof(nvram_leaf), "%.*s.nvram", 96, slug);
    if (!wiz_join_path(cfg.nvram_path, sizeof(cfg.nvram_path), target_dir, nvram_leaf)) {
        wiz_set_err(err, err_cap, "NVRAM path is too long");
        return false;
    }

    /* Firmware paths: explicit params take priority, else pre-fill from prefs */
    if (p->rom_path[0] != '\0') {
        wiz_copy_str(cfg.rom_path, sizeof(cfg.rom_path), p->rom_path);
        if (p->rom_hi_path[0] != '\0') {
            wiz_copy_str(cfg.rom_hi_path, sizeof(cfg.rom_hi_path), p->rom_hi_path);
        }
    } else if (p->prefs) {
        if (p->prefs->default_rom_low[0] != '\0') {
            wiz_copy_str(cfg.rom_path, sizeof(cfg.rom_path), p->prefs->default_rom_low);
            if (p->rom_hi_path[0] != '\0') {
                wiz_copy_str(cfg.rom_hi_path, sizeof(cfg.rom_hi_path), p->rom_hi_path);
            } else if (p->prefs->default_rom_hi[0] != '\0') {
                wiz_copy_str(cfg.rom_hi_path, sizeof(cfg.rom_hi_path), p->prefs->default_rom_hi);
            }
        } else if (p->prefs->default_clean_rom[0] != '\0') {
            wiz_copy_str(cfg.rom_path, sizeof(cfg.rom_path), p->prefs->default_clean_rom);
        }
    }

    if (p->kernel_path[0] != '\0') {
        wiz_copy_str(cfg.kernel_path, sizeof(cfg.kernel_path), p->kernel_path);
    } else if (p->prefs && p->prefs->default_kernel[0] != '\0') {
        wiz_copy_str(cfg.kernel_path, sizeof(cfg.kernel_path), p->prefs->default_kernel);
    }

    /* Primary SCSI ID 0 disk */
    if (p->create_fepfs_disk) {
        char disk_leaf[120];
        snprintf(disk_leaf, sizeof(disk_leaf), "%.*s-fep0.dsk", 96, slug);
        char disk_path[512];
        if (!wiz_join_path(disk_path, sizeof(disk_path), target_dir, disk_leaf)) {
            wiz_set_err(err, err_cap, "FEPFS disk path is too long");
            return false;
        }
        uint64_t size_mb = (p->fepfs_size_mb > 0U) ? (uint64_t)p->fepfs_size_mb : UINT64_C(512);
        char fep_err[256] = {0};
        IvoryStatus fst = fep_tools_create_fepfs(disk_path, size_mb, fep_err, sizeof(fep_err));
        if (fst != IVORY_OK) {
            wiz_set_err(err, err_cap, fep_err[0] ? fep_err : "failed to create FEPFS disk");
            return false;
        }
        cfg.scsi[0].kind = SCSI_DEV_DISK;
        wiz_copy_str(cfg.scsi[0].path, sizeof(cfg.scsi[0].path), disk_path);
        cfg.scsi[0].read_only = false;
        cfg.scsi[0].overlay_enabled = false;
    } else if (p->existing_disk_path[0] != '\0') {
        cfg.scsi[0].kind = SCSI_DEV_DISK;
        wiz_copy_str(cfg.scsi[0].path, sizeof(cfg.scsi[0].path), p->existing_disk_path);
        cfg.scsi[0].read_only = false;
        cfg.scsi[0].overlay_enabled = false;
    }

    /* Save <target_dir>/<slug>.scm */
    char scm_leaf[112];
    snprintf(scm_leaf, sizeof(scm_leaf), "%.*s.scm", 96, slug);
    char scm_path[512];
    if (!wiz_join_path(scm_path, sizeof(scm_path), target_dir, scm_leaf)) {
        wiz_set_err(err, err_cap, "machine config path is too long");
        return false;
    }
    if (!emu_script_save_machine_config(&cfg, scm_path, err, err_cap)) {
        return false;
    }

    if (out_scm_path && cap > 0U) {
        wiz_copy_str(out_scm_path, cap, scm_path);
    }
    return true;
}

bool ui_wizard_clone_machine(const EmuMachineConfig *src,
                             const UiWizardCloneParams *p,
                             char *out_scm_path, size_t cap,
                             char *err, size_t err_cap) {
    if (out_scm_path && cap > 0U) {
        out_scm_path[0] = '\0';
    }
    if (err && err_cap > 0U) {
        err[0] = '\0';
    }
    if (!src) {
        wiz_set_err(err, err_cap, "source machine config is required");
        return false;
    }
    if (!p || p->name[0] == '\0') {
        wiz_set_err(err, err_cap, "clone machine name is required");
        return false;
    }
    if (p->parent_dir[0] == '\0') {
        wiz_set_err(err, err_cap, "parent directory is required");
        return false;
    }

    char slug[96];
    ui_wizard_slugify(p->name, slug, sizeof(slug));

    char target_dir[512];
    if (!wiz_join_path(target_dir, sizeof(target_dir), p->parent_dir, slug)) {
        wiz_set_err(err, err_cap, "target clone directory path is too long");
        return false;
    }
    if (!wiz_mkdir_p(target_dir)) {
        wiz_set_err(err, err_cap, "failed to create target clone directory");
        return false;
    }

    EmuMachineConfig dst = *src;
    dst.has_machine_def = true;
    wiz_copy_str(dst.name, sizeof(dst.name), p->name);

    /* Fresh non-colliding XL1200 identity & MAC */
    ui_wizard_generate_identity(&dst.identity, src->identity.main_serial);
    dst.has_custom_mac = true;

    /* Fresh local NVRAM; clear inherited snapshot path */
    char nvram_leaf[112];
    snprintf(nvram_leaf, sizeof(nvram_leaf), "%.*s.nvram", 96, slug);
    if (!wiz_join_path(dst.nvram_path, sizeof(dst.nvram_path), target_dir, nvram_leaf)) {
        wiz_set_err(err, err_cap, "clone NVRAM path is too long");
        return false;
    }
    dst.snapshot_path[0] = '\0';

    /* Apply per-SCSI target policy */
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        const EmuMachineScsiCfg *s = &src->scsi[i];
        EmuMachineScsiCfg *d = &dst.scsi[i];
        if (s->kind == SCSI_DEV_NONE || s->path[0] == '\0') {
            memset(d, 0, sizeof(*d));
            continue;
        }

        switch (p->disk_policy[i]) {
        case UI_WIZ_DISK_OVERLAY: {
            char ovl_leaf[128];
            snprintf(ovl_leaf, sizeof(ovl_leaf), "%.*s-id%u.ovl", 96, slug, (unsigned)i);
            if (!wiz_join_path(d->overlay_path, sizeof(d->overlay_path), target_dir, ovl_leaf)) {
                wiz_set_err(err, err_cap, "overlay path is too long");
                return false;
            }
            d->kind = s->kind;
            wiz_copy_str(d->path, sizeof(d->path), s->path);
            d->overlay_enabled = true;
            d->read_only = false;
            break;
        }
        case UI_WIZ_DISK_COPY: {
            const char *base = wiz_basename(s->path);
            char copy_leaf[200];
            snprintf(copy_leaf, sizeof(copy_leaf), "%.*s-id%u-%.*s",
                     64, slug, (unsigned)i, 120, base[0] ? base : "disk.img");
            char copy_path[512];
            if (!wiz_join_path(copy_path, sizeof(copy_path), target_dir, copy_leaf)) {
                wiz_set_err(err, err_cap, "copied disk path is too long");
                return false;
            }
            if (!wiz_copy_file(s->path, copy_path, err, err_cap)) {
                return false;
            }
            d->kind = s->kind;
            wiz_copy_str(d->path, sizeof(d->path), copy_path);
            d->overlay_enabled = false;
            d->overlay_path[0] = '\0';
            d->read_only = s->read_only;
            break;
        }
        case UI_WIZ_DISK_SHARE_RO:
            d->kind = s->kind;
            wiz_copy_str(d->path, sizeof(d->path), s->path);
            d->read_only = true;
            d->overlay_enabled = false;
            d->overlay_path[0] = '\0';
            break;
        case UI_WIZ_DISK_SKIP:
        default:
            memset(d, 0, sizeof(*d));
            break;
        }
    }

    char scm_leaf[112];
    snprintf(scm_leaf, sizeof(scm_leaf), "%.*s.scm", 96, slug);
    char scm_path[512];
    if (!wiz_join_path(scm_path, sizeof(scm_path), target_dir, scm_leaf)) {
        wiz_set_err(err, err_cap, "clone config path is too long");
        return false;
    }
    if (!emu_script_save_machine_config(&dst, scm_path, err, err_cap)) {
        return false;
    }

    if (out_scm_path && cap > 0U) {
        wiz_copy_str(out_scm_path, cap, scm_path);
    }
    return true;
}

/* -------------------------------------------------------------------------- *
 * Floating microui Machine Wizard                                            *
 * -------------------------------------------------------------------------- */

static uint32_t fepfs_size_mb_from_idx(int idx) {
    switch (idx) {
    case 0:  return 256U;
    case 2:  return 1200U;
    case 3:  return 338U;  /* CDC Wren V 94186-383 (ESDI) */
    case 4:  return 677U;  /* Maxtor XT-8760E (ESDI) */
    case 5:  return 1050U; /* CDC/Seagate Wren VII ST41200N (SCSI) */
    case 6:  return 1202U; /* Maxtor Panther 4000S (SCSI) */
    case 7:  return 2148U; /* Seagate Hawk 2 ST12400N (SCSI) */
    case 8:  return 4294U; /* Seagate Barracuda 4 ST15150N (SCSI) */
    case 1:
    default: return 512U;
    }
}

static const char *scsi_kind_short(ScsiDeviceKind kind) {
    switch (kind) {
    case SCSI_DEV_DISK:  return "DISK";
    case SCSI_DEV_CDROM: return "CDROM";
    case SCSI_DEV_TAPE:  return "TAPE";
    case SCSI_DEV_NONE:
    default:             return "NONE";
    }
}

static const char *disk_policy_label(UiWizardDiskPolicy pol) {
    switch (pol) {
    case UI_WIZ_DISK_OVERLAY:  return "COW Overlay (.ovl)";
    case UI_WIZ_DISK_COPY:     return "Copy File";
    case UI_WIZ_DISK_SHARE_RO: return "Share RO";
    case UI_WIZ_DISK_SKIP:
    default:                   return "Skip";
    }
}

static void wiz_sync_from_prefs_and_cfg(UiWizardState *st,
                                        const UiUserPrefs *prefs,
                                        const EmuMachineConfig *cur_cfg) {
    if (!st) {
        return;
    }
    if (st->new_name[0] == '\0') {
        wiz_copy_str(st->new_name, sizeof(st->new_name), "My XL1200");
    }
    if (st->parent_dir[0] == '\0') {
        if (prefs && prefs->default_machines_dir[0] != '\0') {
            wiz_copy_str(st->parent_dir, sizeof(st->parent_dir), prefs->default_machines_dir);
        } else {
            wiz_copy_str(st->parent_dir, sizeof(st->parent_dir), ".");
        }
    }
    if (prefs) {
        if (st->rom_low[0] == '\0') {
            if (prefs->default_rom_low[0] != '\0') {
                wiz_copy_str(st->rom_low, sizeof(st->rom_low), prefs->default_rom_low);
            } else if (prefs->default_clean_rom[0] != '\0') {
                wiz_copy_str(st->rom_low, sizeof(st->rom_low), prefs->default_clean_rom);
            }
        }
        if (st->rom_hi[0] == '\0' && prefs->default_rom_hi[0] != '\0') {
            wiz_copy_str(st->rom_hi, sizeof(st->rom_hi), prefs->default_rom_hi);
        }
        if (st->kernel_path[0] == '\0' && prefs->default_kernel[0] != '\0') {
            wiz_copy_str(st->kernel_path, sizeof(st->kernel_path), prefs->default_kernel);
        }
    }

    if (cur_cfg) {
        const char *src_name = cur_cfg->name[0] ? cur_cfg->name : "XL1200";
        snprintf(st->clone_name, sizeof(st->clone_name), "%.*s Clone", 118, src_name);
        for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
            if (cur_cfg->scsi[i].kind == SCSI_DEV_CDROM) {
                st->clone_policy[i] = UI_WIZ_DISK_SHARE_RO;
            } else if (cur_cfg->scsi[i].kind == SCSI_DEV_DISK ||
                       cur_cfg->scsi[i].kind == SCSI_DEV_TAPE) {
                st->clone_policy[i] = UI_WIZ_DISK_OVERLAY;
            } else {
                st->clone_policy[i] = UI_WIZ_DISK_SKIP;
            }
        }
    } else if (st->clone_name[0] == '\0') {
        wiz_copy_str(st->clone_name, sizeof(st->clone_name), "XL1200 Clone");
    }
}

void ui_wizard_init(UiWizardState *st, const UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->mode = UI_WIZ_MODE_NEW;
    st->preset = UI_WIZ_PRESET_GENERA83_32MW;
    st->disk_mode = 0;      /* Create blank FEPFS */
    st->fepfs_size_idx = 1; /* 512 MiB */
    wiz_sync_from_prefs_and_cfg(st, prefs, cur_cfg);
}

void ui_wizard_open(UiWizardState *st, UiWizardMode mode,
                    const UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg) {
    if (!st) {
        return;
    }
    st->mode = mode;
    st->open = true;
    st->reopen = true;
    st->status_msg[0] = '\0';
    st->status_is_error = false;
    wiz_sync_from_prefs_and_cfg(st, prefs, cur_cfg);
}

void ui_wizard_apply_browse_result(UiWizardState *st, UiWizardBrowseKind kind,
                                   const char *path) {
    if (!st || !path || path[0] == '\0') {
        return;
    }
    switch (kind) {
    case UI_WIZ_BROWSE_PARENT_DIR:
        wiz_copy_str(st->parent_dir, sizeof(st->parent_dir), path);
        break;
    case UI_WIZ_BROWSE_EXISTING_DISK:
        wiz_copy_str(st->existing_disk, sizeof(st->existing_disk), path);
        break;
    case UI_WIZ_BROWSE_ROM_LOW:
        wiz_copy_str(st->rom_low, sizeof(st->rom_low), path);
        break;
    case UI_WIZ_BROWSE_ROM_HI:
        wiz_copy_str(st->rom_hi, sizeof(st->rom_hi), path);
        break;
    case UI_WIZ_BROWSE_KERNEL:
        wiz_copy_str(st->kernel_path, sizeof(st->kernel_path), path);
        break;
    }
}

static bool wiz_preset_btn(mu_Context *ctx, const char *label, bool active) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s%.*s", active ? "* " : "", 90, label);
    return mu_button(ctx, buf) != 0;
}

bool ui_wizard_draw(UiWizardState *st, mu_Context *ctx,
                    const UiWizardCallbacks *cb,
                    UiUserPrefs *prefs,
                    const EmuMachineConfig *cur_cfg) {
    if (!st || !ctx) {
        return false;
    }

    if (st->reopen && ctx->id_stack.idx == 0) {
        mu_Container *cnt = mu_get_container(ctx, UI_WIZARD_WINDOW_TITLE);
        if (cnt) {
            cnt->open = 1;
            mu_bring_to_front(ctx, cnt);
        }
        st->reopen = false;
    }

    if (!st->open) {
        return false;
    }

    if (!mu_begin_window_ex(ctx, UI_WIZARD_WINDOW_TITLE, mu_rect(170, 52, 640, 520), 0)) {
        st->open = false;
        return false;
    }

    /* Mode selector tabs */
    int tab_w[2] = { -310, -1 };
    mu_layout_row(ctx, 2, tab_w, 24);
    if (wiz_preset_btn(ctx, "New Machine", st->mode == UI_WIZ_MODE_NEW)) {
        st->mode = UI_WIZ_MODE_NEW;
        st->status_msg[0] = '\0';
    }
    if (wiz_preset_btn(ctx, "Clone Current Machine", st->mode == UI_WIZ_MODE_CLONE)) {
        st->mode = UI_WIZ_MODE_CLONE;
        st->status_msg[0] = '\0';
    }

    if (st->mode == UI_WIZ_MODE_NEW) {
        int row2[2] = { 125, -1 };
        int row3[3] = { 125, -90, -1 };

        mu_layout_row(ctx, 2, row2, 24);
        mu_label(ctx, "Machine Name:");
        mu_textbox(ctx, st->new_name, (int)sizeof(st->new_name));

        mu_layout_row(ctx, 3, row3, 24);
        mu_label(ctx, "Parent Folder:");
        mu_textbox(ctx, st->parent_dir, (int)sizeof(st->parent_dir));
        mu_push_id(ctx, "wiz_dir", 7);
        if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
            cb->on_browse(cb->ctx, UI_WIZ_BROWSE_PARENT_DIR);
        }
        mu_pop_id(ctx);

        char slug[96];
        ui_wizard_slugify(st->new_name, slug, sizeof(slug));
        char preview[256];
        snprintf(preview, sizeof(preview), "Target: %.*s/%.*s/%.*s.scm",
                 80, st->parent_dir[0] ? st->parent_dir : ".",
                 64, slug, 64, slug);
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, preview);

        /* Presets */
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, "Hardware Preset:");
        int pre_w[2] = { -310, -1 };
        mu_layout_row(ctx, 2, pre_w, 24);
        if (wiz_preset_btn(ctx, "Genera 8.3 (32 MW)", st->preset == UI_WIZ_PRESET_GENERA83_32MW)) {
            st->preset = UI_WIZ_PRESET_GENERA83_32MW;
        }
        if (wiz_preset_btn(ctx, "Genera 8.3 + FrameThrower (32 MW)", st->preset == UI_WIZ_PRESET_GENERA83_FT)) {
            st->preset = UI_WIZ_PRESET_GENERA83_FT;
        }
        mu_layout_row(ctx, 2, pre_w, 24);
        if (wiz_preset_btn(ctx, "Genera 8.1.1 S-Graphics (16M+4B+FPU+AVP)", st->preset == UI_WIZ_PRESET_GENERA811_SGRAPH)) {
            st->preset = UI_WIZ_PRESET_GENERA811_SGRAPH;
        }
        if (wiz_preset_btn(ctx, "Minimal (8 MW)", st->preset == UI_WIZ_PRESET_MINIMAL_8MW)) {
            st->preset = UI_WIZ_PRESET_MINIMAL_8MW;
        }

        /* Primary Disk */
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, "Primary SCSI Disk (ID 0):");
        int dmode_w[3] = { 200, 200, -1 };
        mu_layout_row(ctx, 3, dmode_w, 24);
        if (wiz_preset_btn(ctx, "Create Blank FEPFS", st->disk_mode == 0)) st->disk_mode = 0;
        if (wiz_preset_btn(ctx, "Attach Existing Disk", st->disk_mode == 1)) st->disk_mode = 1;
        if (wiz_preset_btn(ctx, "No Disk", st->disk_mode == 2)) st->disk_mode = 2;

        if (st->disk_mode == 0) {
            int sz_w[4] = { 125, 140, 140, -1 };
            mu_layout_row(ctx, 4, sz_w, 24);
            mu_label(ctx, "FEPFS Size:");
            if (wiz_preset_btn(ctx, "256 MiB", st->fepfs_size_idx == 0)) st->fepfs_size_idx = 0;
            if (wiz_preset_btn(ctx, "512 MiB", st->fepfs_size_idx == 1)) st->fepfs_size_idx = 1;
            if (wiz_preset_btn(ctx, "1200 MiB", st->fepfs_size_idx == 2)) st->fepfs_size_idx = 2;

            int drv_w[4] = { 125, 180, 180, -1 };
            mu_layout_row(ctx, 4, drv_w, 24);
            mu_label(ctx, "ESDI Presets:");
            if (wiz_preset_btn(ctx, "Wren V (338M)", st->fepfs_size_idx == 3)) st->fepfs_size_idx = 3;
            if (wiz_preset_btn(ctx, "XT-8760E (677M)", st->fepfs_size_idx == 4)) st->fepfs_size_idx = 4;
            mu_label(ctx, "Maxtor / CDC 5.25\" FH");

            int scsi_w[5] = { 125, 138, 138, 138, -1 };
            mu_layout_row(ctx, 5, scsi_w, 24);
            mu_label(ctx, "SCSI Presets:");
            if (wiz_preset_btn(ctx, "Wren VII (1050M)", st->fepfs_size_idx == 5)) st->fepfs_size_idx = 5;
            if (wiz_preset_btn(ctx, "Maxtor 4000S", st->fepfs_size_idx == 6)) st->fepfs_size_idx = 6;
            if (wiz_preset_btn(ctx, "Hawk 2 (2148M)", st->fepfs_size_idx == 7)) st->fepfs_size_idx = 7;
            if (wiz_preset_btn(ctx, "Barracuda 4.3G", st->fepfs_size_idx == 8)) st->fepfs_size_idx = 8;
        } else if (st->disk_mode == 1) {
            mu_layout_row(ctx, 3, row3, 24);
            mu_label(ctx, "Existing Disk:");
            mu_textbox(ctx, st->existing_disk, (int)sizeof(st->existing_disk));
            mu_push_id(ctx, "wiz_dsk", 7);
            if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
                cb->on_browse(cb->ctx, UI_WIZ_BROWSE_EXISTING_DISK);
            }
            mu_pop_id(ctx);
        }

        /* ROM Library fields */
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, "Firmware (pre-filled from Saved ROM Library):");

        mu_layout_row(ctx, 3, row3, 24);
        mu_label(ctx, "Boot PROM / Lo:");
        mu_textbox(ctx, st->rom_low, (int)sizeof(st->rom_low));
        mu_push_id(ctx, "wiz_rlo", 7);
        if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
            cb->on_browse(cb->ctx, UI_WIZ_BROWSE_ROM_LOW);
        }
        mu_pop_id(ctx);

        mu_layout_row(ctx, 3, row3, 24);
        mu_label(ctx, "Boot PROM Hi:");
        mu_textbox(ctx, st->rom_hi, (int)sizeof(st->rom_hi));
        mu_push_id(ctx, "wiz_rhi", 7);
        if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
            cb->on_browse(cb->ctx, UI_WIZ_BROWSE_ROM_HI);
        }
        mu_pop_id(ctx);

        mu_layout_row(ctx, 3, row3, 24);
        mu_label(ctx, "FEP Kernel:");
        mu_textbox(ctx, st->kernel_path, (int)sizeof(st->kernel_path));
        mu_push_id(ctx, "wiz_krn", 7);
        if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
            cb->on_browse(cb->ctx, UI_WIZ_BROWSE_KERNEL);
        }
        mu_pop_id(ctx);
    } else {
        /* Clone Current Machine mode */
        int row2[2] = { 125, -1 };
        int row3[3] = { 125, -90, -1 };

        char src_info[192];
        if (cur_cfg) {
            snprintf(src_info, sizeof(src_info), "Source: %.*s (Serial #%u, %u MW RAM)",
                     96, cur_cfg->name[0] ? cur_cfg->name : "XL1200",
                     (unsigned)cur_cfg->identity.main_serial,
                     (unsigned)cur_cfg->ram_mw);
        } else {
            wiz_copy_str(src_info, sizeof(src_info), "Source: (no active machine config)");
        }
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, src_info);

        mu_layout_row(ctx, 2, row2, 24);
        mu_label(ctx, "Clone Name:");
        mu_textbox(ctx, st->clone_name, (int)sizeof(st->clone_name));

        mu_layout_row(ctx, 3, row3, 24);
        mu_label(ctx, "Parent Folder:");
        mu_textbox(ctx, st->parent_dir, (int)sizeof(st->parent_dir));
        mu_push_id(ctx, "wiz_cdir", 8);
        if (mu_button(ctx, "Browse...") && cb && cb->on_browse) {
            cb->on_browse(cb->ctx, UI_WIZ_BROWSE_PARENT_DIR);
        }
        mu_pop_id(ctx);

        char slug[96];
        ui_wizard_slugify(st->clone_name, slug, sizeof(slug));
        char preview[256];
        snprintf(preview, sizeof(preview), "Target: %.*s/%.*s/%.*s.scm",
                 80, st->parent_dir[0] ? st->parent_dir : ".",
                 64, slug, 64, slug);
        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, preview);

        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, "Fresh serial numbers, Symbolics OUI MAC, and local .nvram will be generated.");

        mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
        mu_label(ctx, "SCSI Media Policy (click to cycle):");

        bool any_scsi = false;
        if (cur_cfg) {
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
                if (cur_cfg->scsi[i].kind == SCSI_DEV_NONE || cur_cfg->scsi[i].path[0] == '\0') {
                    continue;
                }
                any_scsi = true;
                int srow[2] = { -210, -1 };
                mu_layout_row(ctx, 2, srow, 24);
                char slabel[192];
                snprintf(slabel, sizeof(slabel), "ID %u [%s] %.*s",
                         (unsigned)i, scsi_kind_short(cur_cfg->scsi[i].kind),
                         140, wiz_basename(cur_cfg->scsi[i].path));
                mu_label(ctx, slabel);

                mu_push_id(ctx, &i, (int)sizeof(i));
                if (mu_button(ctx, disk_policy_label(st->clone_policy[i]))) {
                    st->clone_policy[i] = (UiWizardDiskPolicy)(((int)st->clone_policy[i] + 1) % 4);
                }
                mu_pop_id(ctx);
            }
        }
        if (!any_scsi) {
            mu_layout_row(ctx, 1, (int[]){ -1 }, 20);
            mu_label(ctx, "  (No SCSI devices attached on current machine)");
        }
    }

    if (st->status_msg[0] != '\0') {
        mu_layout_row(ctx, 1, (int[]){ -1 }, 22);
        mu_label(ctx, st->status_msg);
    }

    /* Footer action buttons */
    int foot_w[3] = { -260, 150, -1 };
    mu_layout_row(ctx, 3, foot_w, 26);
    mu_label(ctx, "");
    if (mu_button(ctx, "Create & Load")) {
        char out_scm[512] = {0};
        char err[256] = {0};
        bool ok = false;
        const char *created_name = NULL;

        if (st->mode == UI_WIZ_MODE_NEW) {
            UiWizardNewParams np;
            memset(&np, 0, sizeof(np));
            wiz_copy_str(np.name, sizeof(np.name), st->new_name);
            wiz_copy_str(np.parent_dir, sizeof(np.parent_dir), st->parent_dir);
            np.preset = st->preset;
            np.ram_mw = 0U;
            np.create_fepfs_disk = (st->disk_mode == 0);
            np.fepfs_size_mb = fepfs_size_mb_from_idx(st->fepfs_size_idx);
            if (st->disk_mode == 1) {
                wiz_copy_str(np.existing_disk_path, sizeof(np.existing_disk_path), st->existing_disk);
            }
            wiz_copy_str(np.rom_path, sizeof(np.rom_path), st->rom_low);
            wiz_copy_str(np.rom_hi_path, sizeof(np.rom_hi_path), st->rom_hi);
            wiz_copy_str(np.kernel_path, sizeof(np.kernel_path), st->kernel_path);
            np.prefs = prefs;
            ok = ui_wizard_create_new_machine(&np, out_scm, sizeof(out_scm), err, sizeof(err));
            created_name = st->new_name;
        } else {
            UiWizardCloneParams cp;
            memset(&cp, 0, sizeof(cp));
            wiz_copy_str(cp.name, sizeof(cp.name), st->clone_name);
            wiz_copy_str(cp.parent_dir, sizeof(cp.parent_dir), st->parent_dir);
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
                cp.disk_policy[i] = st->clone_policy[i];
            }
            ok = ui_wizard_clone_machine(cur_cfg, &cp, out_scm, sizeof(out_scm), err, sizeof(err));
            created_name = st->clone_name;
        }

        if (ok) {
            if (prefs) {
                if (prefs->default_machines_dir[0] == '\0' && st->parent_dir[0] != '\0') {
                    wiz_copy_str(prefs->default_machines_dir, sizeof(prefs->default_machines_dir),
                                 st->parent_dir);
                }
                emu_prefs_add_recent(prefs, out_scm, created_name);
                (void)emu_prefs_save(prefs, NULL);
            }
            st->status_msg[0] = '\0';
            st->status_is_error = false;
            st->open = false;
            if (cb && cb->on_machine_created) {
                cb->on_machine_created(cb->ctx, out_scm, created_name ? created_name : "");
            }
        } else {
            wiz_copy_str(st->status_msg, sizeof(st->status_msg),
                         err[0] ? err : "failed to create machine");
            st->status_is_error = true;
        }
    }
    if (mu_button(ctx, "Cancel")) {
        st->open = false;
    }

    mu_end_window(ctx);
    return st->open;
}
