/*
 * SPDX-License-Identifier: MIT
 *
 * ui_workbench.c — Lifecycle, setup staging, clone helper, SDL3 input & overlay hooks
 */

#include "ui_workbench_internal.h"


void wb_lock(UiWorkbench *wb) {
    if (wb && wb->host.lock_state) {
        wb->host.lock_state(wb->host.host_ctx);
    }
}

void wb_unlock(UiWorkbench *wb) {
    if (wb && wb->host.unlock_state) {
        wb->host.unlock_state(wb->host.host_ctx);
    }
}

void wb_set_status(UiWorkbench *wb, const char *msg) {
    if (!wb) {
        return;
    }
    snprintf(wb->status_msg, sizeof(wb->status_msg), "%s", msg ? msg : "");
}

Xl1200Audio *wb_audio(const UiWorkbench *wb) {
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

bool wb_is_audio_muted(const UiWorkbench *wb) {
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        return sdl_audio_is_muted(audio);
    }
    return wb ? wb->audio_muted_fallback : false;
}

uint8_t wb_get_audio_volume(const UiWorkbench *wb) {
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        return sdl_audio_get_volume(audio);
    }
    if (wb && wb->setup_audio_volume >= 0 && wb->setup_audio_volume <= 100) {
        return (uint8_t)wb->setup_audio_volume;
    }
    return XL1200_AUDIO_DEFAULT_VOLUME;
}

void wb_set_audio_muted(UiWorkbench *wb, bool muted) {
    if (!wb) {
        return;
    }
    wb->audio_muted_fallback = muted;
    Xl1200Audio *audio = wb_audio(wb);
    if (audio != NULL) {
        sdl_audio_set_muted(audio, muted);
    }
}

void wb_set_audio_volume(UiWorkbench *wb, uint8_t vol) {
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

const char *path_basename(const char *path) {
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

bool parse_u32_auto(const char *s, uint32_t *out) {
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

bool str_ends_with_ci(const char *s, const char *suffix) {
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

ScsiDeviceKind infer_scsi_kind_for_path(uint8_t tid, const char *path) {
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

bool ui_clone_machine_config(const EmuMachineConfig *src,
                             const char *new_name,
                             const char *new_nvram_path,
                             EmuMachineConfig *dst) {
    if (!src || !dst) {
        return false;
    }
    EmuMachineConfig out = *src;
    if (new_name && new_name[0] != '\0') {
        snprintf(out.name, sizeof(out.name), "%s", new_name);
    } else if (src->name[0] != '\0') {
        snprintf(out.name, sizeof(out.name), "%.110s Copy", src->name);
    } else {
        snprintf(out.name, sizeof(out.name), "XL1200 Copy");
    }

    if (new_nvram_path && new_nvram_path[0] != '\0') {
        snprintf(out.nvram_path, sizeof(out.nvram_path), "%s", new_nvram_path);
    } else if (src->nvram_path[0] != '\0') {
        const char *dot = strrchr(src->nvram_path, '.');
        const char *slash = strrchr(src->nvram_path, '/');
        const char *bslash = strrchr(src->nvram_path, '\\');
        const char *sep = (bslash && (!slash || bslash > slash)) ? bslash : slash;
        if (dot && (!sep || dot > sep)) {
            int stem_len = (int)(dot - src->nvram_path);
            if (stem_len > 480) {
                stem_len = 480;
            }
            snprintf(out.nvram_path, sizeof(out.nvram_path), "%.*s-copy%.20s",
                     stem_len, src->nvram_path, dot);
        } else {
            snprintf(out.nvram_path, sizeof(out.nvram_path), "%.490s-copy.nvram",
                     src->nvram_path);
        }
    }

    /* Fresh unique hardware identity (serials + Symbolics OUI MAC). */
    uint64_t seed = emu_mono_ns() ^ ((uint64_t)emu_pid() << 16) ^
                    ((uint64_t)src->identity.main_serial * UINT64_C(2654435761));
    uint32_t main_ser = (uint32_t)(1000U + (seed % 9000U));
    if (main_ser == src->identity.main_serial) {
        main_ser = (main_ser >= 9999U) ? 1000U : (main_ser + 1U);
    }
    uint32_t io_ser = (uint32_t)(1000U + (((seed >> 13) ^ UINT64_C(0x5A5A)) % 9000U));
    if (io_ser == src->identity.io0_serial) {
        io_ser = (io_ser >= 9999U) ? 1000U : (io_ser + 1U);
    }
    out.identity.main_serial = main_ser;
    out.identity.io0_serial = io_ser;
    out.identity.mac_addr[0] = 0x08U;
    out.identity.mac_addr[1] = 0x00U;
    out.identity.mac_addr[2] = 0x05U;
    out.identity.mac_addr[3] = (uint8_t)((seed >> 24) & 0xFFU);
    out.identity.mac_addr[4] = (uint8_t)((seed >> 16) & 0xFFU);
    out.identity.mac_addr[5] = (uint8_t)((seed >> 8) & 0xFFU);
    if (memcmp(out.identity.mac_addr, src->identity.mac_addr, 6U) == 0) {
        out.identity.mac_addr[5] ^= 0x01U;
    }
    out.has_custom_mac = true;

    /* Explicitly preserve all 4 disk buses (Bug F fix). */
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        out.scsi[i] = src->scsi[i];
        out.io1_scsi[i] = src->io1_scsi[i];
    }
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
        out.esdi[i] = src->esdi[i];
        out.io1_esdi[i] = src->io1_esdi[i];
    }
    out.has_machine_def = true;
    *dst = out;
    return true;
}

void wb_sync_setup_from_cfg(UiWorkbench *wb) {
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
    snprintf(wb->buf_io_mfg_rev, sizeof(wb->buf_io_mfg_rev), "%u",
             (unsigned)c->identity.io0_mfg_rev);
    snprintf(wb->buf_io_func_rev, sizeof(wb->buf_io_func_rev), "%u",
             (unsigned)c->identity.io0_func_rev);
    snprintf(wb->buf_io_minor_rev, sizeof(wb->buf_io_minor_rev), "%u",
             (unsigned)c->identity.io0_minor_rev);
    snprintf(wb->buf_bp_rev, sizeof(wb->buf_bp_rev), "%u",
             (unsigned)c->identity.io0_mfg_days);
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
    wb->chk_ft_strict = c->framethrower_strict ? 1 : 0;
    wb->chk_ft_fpu = c->framethrower_fpu ? 1 : 0;
    wb->setup_ft_avp_mask = c->framethrower_avp_mask;
    snprintf(wb->buf_ft_video_in, sizeof(wb->buf_ft_video_in), "%s", c->framethrower_video_in);
    wb->chk_vme_ivpv = c->vme_ivpv ? 1 : 0;
    wb->chk_vme_ivfb = c->vme_ivfb ? 1 : 0;
    wb->setup_ivfb_heads = (c->ivfb_heads >= 1U && c->ivfb_heads <= 4U) ? (int)c->ivfb_heads : 1;
    snprintf(wb->buf_pv_host_dir, sizeof(wb->buf_pv_host_dir), "%s", c->pv_host_dir);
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
    wb->setup_net_mode = (int)c->net_mode;
    snprintf(wb->buf_net_ifname, sizeof(wb->buf_net_ifname), "%s", c->net_ifname);
    snprintf(wb->buf_net_cidr, sizeof(wb->buf_net_cidr), "%s",
             c->net_cidr[0] ? c->net_cidr : "10.0.2.0/24");
    snprintf(wb->buf_net_chaos, sizeof(wb->buf_net_chaos), "%s", c->net_chaos_addr);
    for (size_t ei = 0U; ei < 2U; ei++) {
        char *sp = (ei == 0U) ? wb->buf_eth1_spec : wb->buf_eth2_spec;
        size_t sp_cap = (ei == 0U) ? sizeof(wb->buf_eth1_spec) : sizeof(wb->buf_eth2_spec);
        char *mp = (ei == 0U) ? wb->buf_eth1_mac : wb->buf_eth2_mac;
        size_t mp_cap = (ei == 0U) ? sizeof(wb->buf_eth1_mac) : sizeof(wb->buf_eth2_mac);
        const EmuMachineExtraNetCfg *en = &c->extra_net[ei];
        if (en->net_mode == ETH_BACKEND_USER) {
            if (en->net_chaos_addr[0]) {
                snprintf(sp, sp_cap, "user+chaos:%.127s", en->net_chaos_addr);
            } else {
                snprintf(sp, sp_cap, "user");
            }
        } else if (en->net_mode == ETH_BACKEND_TAP) {
            snprintf(sp, sp_cap, "tap:%.63s", en->net_ifname);
        } else if (en->net_mode == ETH_BACKEND_PACKET) {
            snprintf(sp, sp_cap, "veth:%.63s", en->net_ifname);
        } else if (en->net_mode == ETH_BACKEND_PCAP) {
            snprintf(sp, sp_cap, "pcap:%.63s", en->net_ifname);
        } else if (en->net_mode == ETH_BACKEND_CHAOS) {
            snprintf(sp, sp_cap, "chaos:%.127s",
                     en->net_chaos_addr[0] ? en->net_chaos_addr : "127.0.0.1:42042");
        } else {
            snprintf(sp, sp_cap, "none");
        }
        if (en->has_custom_mac) {
            snprintf(mp, mp_cap, "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)en->mac[0], (unsigned)en->mac[1], (unsigned)en->mac[2],
                     (unsigned)en->mac[3], (unsigned)en->mac[4], (unsigned)en->mac[5]);
        } else {
            mp[0] = '\0';
        }
    }
    snprintf(wb->buf_serial_a, sizeof(wb->buf_serial_a), "%s",
             c->serial_a[0] ? c->serial_a : "none");
    snprintf(wb->buf_serial_b, sizeof(wb->buf_serial_b), "%s",
             c->serial_b[0] ? c->serial_b : "none");
    snprintf(wb->buf_serial_console, sizeof(wb->buf_serial_console), "%s",
             c->serial_console[0] ? c->serial_console : "none");
    snprintf(wb->buf_serial_io1_a, sizeof(wb->buf_serial_io1_a), "%s",
             c->serial_io1_a[0] ? c->serial_io1_a : "none");
    snprintf(wb->buf_serial_io1_b, sizeof(wb->buf_serial_io1_b), "%s",
             c->serial_io1_b[0] ? c->serial_io1_b : "none");
    snprintf(wb->buf_serial_io2_a, sizeof(wb->buf_serial_io2_a), "%s",
             c->serial_io2_a[0] ? c->serial_io2_a : "none");
    snprintf(wb->buf_serial_io2_b, sizeof(wb->buf_serial_io2_b), "%s",
             c->serial_io2_b[0] ? c->serial_io2_b : "none");
    wb->setup_staged = true;
}

void wb_stage_setup_to_cfg(UiWorkbench *wb) {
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
    if (parse_u32_auto(wb->buf_io_mfg_rev, &v)) {
        c->identity.io0_mfg_rev = (uint8_t)v;
    }
    if (parse_u32_auto(wb->buf_io_func_rev, &v)) {
        c->identity.io0_func_rev = (uint8_t)v;
    }
    if (parse_u32_auto(wb->buf_io_minor_rev, &v)) {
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
    c->framethrower_mode = (int)FT_MODE_AUTO;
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
    c->net_mode = (EthBackendKind)wb->setup_net_mode;
    snprintf(c->net_ifname, sizeof(c->net_ifname), "%s", wb->buf_net_ifname);
    snprintf(c->net_cidr, sizeof(c->net_cidr), "%s", wb->buf_net_cidr);
    snprintf(c->net_chaos_addr, sizeof(c->net_chaos_addr), "%s", wb->buf_net_chaos);
    for (size_t ei = 0U; ei < 2U; ei++) {
        const char *es = (ei == 0U) ? wb->buf_eth1_spec : wb->buf_eth2_spec;
        const char *ms = (ei == 0U) ? wb->buf_eth1_mac : wb->buf_eth2_mac;
        EmuMachineExtraNetCfg *en = &c->extra_net[ei];
        en->net_ifname[0] = '\0';
        en->net_chaos_addr[0] = '\0';
        if (!es || es[0] == '\0' || strcmp(es, "none") == 0) {
            en->net_mode = ETH_BACKEND_NONE;
        } else if (strcmp(es, "user") == 0 || strcmp(es, "slirp") == 0) {
            en->net_mode = ETH_BACKEND_USER;
        } else if (strncmp(es, "user+chaos:", 11) == 0 && es[11] != '\0') {
            en->net_mode = ETH_BACKEND_USER;
            snprintf(en->net_chaos_addr, sizeof(en->net_chaos_addr), "%.127s", es + 11);
        } else if (strncmp(es, "tap:", 4) == 0 && es[4] != '\0') {
            en->net_mode = ETH_BACKEND_TAP;
            snprintf(en->net_ifname, sizeof(en->net_ifname), "%.63s", es + 4);
        } else if (strncmp(es, "veth:", 5) == 0 && es[5] != '\0') {
            en->net_mode = ETH_BACKEND_PACKET;
            snprintf(en->net_ifname, sizeof(en->net_ifname), "%.63s", es + 5);
        } else if (strncmp(es, "pcap:", 5) == 0 && es[5] != '\0') {
            en->net_mode = ETH_BACKEND_PCAP;
            snprintf(en->net_ifname, sizeof(en->net_ifname), "%.63s", es + 5);
        } else if (strncmp(es, "chaos:", 6) == 0 && es[6] != '\0') {
            en->net_mode = ETH_BACKEND_CHAOS;
            snprintf(en->net_chaos_addr, sizeof(en->net_chaos_addr), "%.127s", es + 6);
        } else {
            en->net_mode = ETH_BACKEND_NONE;
        }
        uint8_t pm[6];
        if (ms && ms[0] != '\0' && parse_mac_str(ms, pm)) {
            memcpy(en->mac, pm, 6U);
            en->has_custom_mac = true;
        } else {
            en->has_custom_mac = false;
        }
    }
    snprintf(c->serial_a, sizeof(c->serial_a), "%s", wb->buf_serial_a[0] ? wb->buf_serial_a : "none");
    snprintf(c->serial_b, sizeof(c->serial_b), "%s", wb->buf_serial_b[0] ? wb->buf_serial_b : "none");
    snprintf(c->serial_console, sizeof(c->serial_console), "%s",
             wb->buf_serial_console[0] ? wb->buf_serial_console : "none");
    snprintf(c->serial_io1_a, sizeof(c->serial_io1_a), "%s",
             wb->buf_serial_io1_a[0] ? wb->buf_serial_io1_a : "none");
    snprintf(c->serial_io1_b, sizeof(c->serial_io1_b), "%s",
             wb->buf_serial_io1_b[0] ? wb->buf_serial_io1_b : "none");
    snprintf(c->serial_io2_a, sizeof(c->serial_io2_a), "%s",
             wb->buf_serial_io2_a[0] ? wb->buf_serial_io2_a : "none");
    snprintf(c->serial_io2_b, sizeof(c->serial_io2_b), "%s",
             wb->buf_serial_io2_b[0] ? wb->buf_serial_io2_b : "none");
    c->has_machine_def = true;
}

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

static bool wb_repl_eval_cb(void *ctx, const char *expr,
                            char *out_buf, size_t out_cap,
                            char *err_buf, size_t err_cap) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    EmuScriptCtx *sc = (wb && wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
    if (!sc) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "s7 script runtime not initialized");
        }
        return false;
    }
    return emu_script_eval_string(sc, expr, NULL, out_buf, out_cap, err_buf, err_cap);
}

static bool wb_repl_complete_cb(void *ctx, const char *prefix,
                                char *out_list, size_t out_cap) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    EmuScriptCtx *sc = (wb && wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
    if (!sc || !out_list || out_cap == 0U) {
        return false;
    }
    char esc[192];
    size_t o = 0U;
    for (const char *p = prefix ? prefix : ""; *p != '\0' && o + 3U < sizeof(esc); p++) {
        if (*p == '\\' || *p == '"') {
            esc[o++] = '\\';
        }
        esc[o++] = *p;
    }
    esc[o] = '\0';

    char expr[256];
    snprintf(expr, sizeof(expr), "(emu/complete \"%s\")", esc);
    char err[256] = "";
    return emu_script_eval_string(sc, expr, NULL, out_list, out_cap, err, sizeof(err));
}

static void wb_repl_copy_cb(void *ctx, const char *text) {
    (void)ctx;
    if (text && text[0] != '\0') {
        (void)sdl_console_clipboard_set(text, strlen(text));
    }
}

static void wb_fill_repl_host(UiWorkbench *wb, UiReplHost *out) {
    memset(out, 0, sizeof(*out));
    out->ctx = wb;
    out->large_font = wb->large_font;
    out->eval_expr = wb_repl_eval_cb;
    out->complete_prefix = wb_repl_complete_cb;
    out->copy_clipboard = wb_repl_copy_cb;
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

    int top_chrome_h = XL1200_TOP_MENUBAR_HEIGHT +
                       ((wb->host.con && sdl_console_has_tabbed_displays(wb->host.con))
                            ? XL1200_TABBAR_HEIGHT
                            : 0);

    switch (ev->type) {
    case SDL_EVENT_MOUSE_MOTION: {
        int mx = (int)ev->motion.x;
        int my = (int)ev->motion.y;
        mu_input_mousemove(&wb->mu, mx, my);
        if ((!is_fullscreen && my < top_chrome_h) ||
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
        bool over_tabbar = (!is_fullscreen && my >= XL1200_TOP_MENUBAR_HEIGHT && my < top_chrome_h);
        bool over_drop = (wb->open_menu != TOP_MENU_NONE &&
                          mx >= wb->dropdown_rect.x &&
                          mx < (wb->dropdown_rect.x + wb->dropdown_rect.w) &&
                          my >= wb->dropdown_rect.y &&
                          my < (wb->dropdown_rect.y + wb->dropdown_rect.h));
        bool over_ui = over_bar || over_tabbar || over_drop || ui_point_over_container(&wb->mu, mx, my);

        if (ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            if (wb->open_menu != TOP_MENU_NONE && !over_bar && !over_drop) {
                wb->open_menu = TOP_MENU_NONE;
                wb->dropdown_rect = mu_rect(0, 0, 0, 0);
                if (!over_ui) {
                    wb->last_click_dismissed_menu = true;
                    return true;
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
            if (is_down && ev->key.scancode == SDL_SCANCODE_V &&
                (ev->key.mod & SDL_KMOD_CTRL) != 0U) {
                char *clip = SDL_GetClipboardText();
                if (clip) {
                    ui_queue_text_input(wb, clip);
                    SDL_free(clip);
                }
                return true;
            }
            bool in_repl = (wb->repl.input_id != 0U && wb->mu.focus == (mu_Id)wb->repl.input_id);
            if (is_down && in_repl) {
                if (ev->key.scancode == SDL_SCANCODE_C &&
                    (ev->key.mod & SDL_KMOD_CTRL) != 0U && wb->repl.input[0] != '\0') {
                    (void)SDL_SetClipboardText(wb->repl.input);
                    return true;
                }
                if (ev->key.scancode == SDL_SCANCODE_TAB) {
                    UiReplHost rhost;
                    wb_fill_repl_host(wb, &rhost);
                    (void)ui_repl_tab_complete(&wb->repl, &rhost);
                    return true;
                }
                if (ev->key.scancode == SDL_SCANCODE_UP) {
                    ui_repl_history_step(&wb->repl, -1);
                    return true;
                }
                if (ev->key.scancode == SDL_SCANCODE_DOWN) {
                    ui_repl_history_step(&wb->repl, +1);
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
        } else if (ch == 1U) {
            snprintf(wb->host.cfg->serial_b, sizeof(wb->host.cfg->serial_b), "terminal");
        } else if (ch == XL1200_SERIAL_CH_CONSOLE) {
            snprintf(wb->host.cfg->serial_console, sizeof(wb->host.cfg->serial_console), "terminal");
        } else if (ch == XL1200_SERIAL_CH_IO1_A) {
            snprintf(wb->host.cfg->serial_io1_a, sizeof(wb->host.cfg->serial_io1_a), "terminal");
        } else if (ch == XL1200_SERIAL_CH_IO1_B) {
            snprintf(wb->host.cfg->serial_io1_b, sizeof(wb->host.cfg->serial_io1_b), "terminal");
        } else if (ch == XL1200_SERIAL_CH_IO2_A) {
            snprintf(wb->host.cfg->serial_io2_a, sizeof(wb->host.cfg->serial_io2_a), "terminal");
        } else if (ch == XL1200_SERIAL_CH_IO2_B) {
            snprintf(wb->host.cfg->serial_io2_b, sizeof(wb->host.cfg->serial_io2_b), "terminal");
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

    UiKbdSheetDrawParams params;
    memset(&params, 0, sizeof(params));
    params.profile = wb->host.con ? (IvoryKeymapId)sdl_console_get_keymap(wb->host.con)
                                  : IVORY_KEYMAP_PC_101;
    params.host_keymap = NULL;
    params.emit = wb_emit_slb_cb;
    params.emit_ctx = wb;
    params.custom_keys = (custom_count > 0U) ? custom_keys : NULL;
    params.custom_key_count = custom_count;

    bool still_open = ui_kbd_sheet_draw_window(&wb->mu, &wb->kbd_sheet, title,
                                               def_rect.x, def_rect.y, def_rect.w, def_rect.h,
                                               &params);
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

void ui_draw_repl_window(UiWorkbench *wb) {
    if (!wb->repl.open) {
        return;
    }
    mu_Rect def_rect = mu_rect(180, 72, wb->large_font ? 720 : 640, wb->large_font ? 440 : 380);
    ui_prepare_window_open(wb, &wb->repl.reopen, UI_REPL_WINDOW_TITLE, def_rect);

    UiReplHost rhost;
    wb_fill_repl_host(wb, &rhost);
    (void)ui_repl_draw(&wb->repl, &wb->mu, &rhost);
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

    ui_drain_dialog_result(wb);
    ui_drain_pending_text(wb);

    if (is_fullscreen) {
        wb->open_menu = TOP_MENU_NONE;
        mu_Container *tb = mu_get_container(&wb->mu, "##tabbar");
        if (tb) {
            tb->open = 0;
        }
    }

    mu_begin(&wb->mu);
    if (!is_fullscreen) {
        ui_draw_top_menubar(wb, out_w);
        ui_draw_display_tabbar(wb, out_w);
        ui_draw_open_dropdown(wb, out_w);
    }
    ui_draw_machine_setup(wb);
    ui_draw_serial_term_window(wb);
    ui_draw_kbd_sheet_window(wb);
    ui_draw_repl_window(wb);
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

void ui_apply_dark_theme(UiWorkbench *wb) {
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
    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "256");
    wb->create_preset_idx = -1;
    wb->setup_ram_mw = 8;
    wb->setup_ivfb_heads = 1;
    wb->chk_audio_enabled = 1;
    wb->setup_audio_volume = (int)XL1200_AUDIO_DEFAULT_VOLUME;

    bool prefs_loaded = emu_prefs_load(&wb->prefs, NULL);
    if (prefs_loaded) {
        wb->large_font = wb->prefs.large_font;
        if (wb->host.con) {
            sdl_console_set_scale_mode(wb->host.con, (Xl1200ScaleMode)wb->prefs.scale_mode);
            sdl_console_set_crt_mode(wb->host.con, (Xl1200CrtMode)wb->prefs.crt_mode);
            sdl_console_set_release_hotkey(wb->host.con,
                                           (Xl1200ReleaseHotkey)wb->prefs.release_hotkey);
            if (!wb->host.cli_has_overscan_trim) {
                wb->host.con->overscan_trim = wb->prefs.overscan_trim;
            }
            if (!wb->host.cli_no_status_bar) {
                wb->host.con->status_bar_enabled = wb->prefs.status_bar;
            }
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
        emu_prefs_add_recent(&wb->prefs, wb->host.active_config_path, mname);
        (void)emu_prefs_save(&wb->prefs, NULL);
    }

    ui_kbd_sheet_init(&wb->kbd_sheet);
    ui_serial_term_init(&wb->serial_term);
    if (wb->host.serial_host) {
        serial_host_set_tap(wb->host.serial_host, ui_serial_term_on_bytes, &wb->serial_term);
    }
    ui_repl_init(&wb->repl);

    mu_init(&wb->mu);
    wb->mu.text_width = ui_text_width;
    wb->mu.text_height = ui_text_height;
    ui_apply_dark_theme(wb);
    wb_sync_setup_from_cfg(wb);
    return wb;
}

void ui_workbench_destroy(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb->host.serial_host) {
        serial_host_set_tap(wb->host.serial_host, NULL, NULL);
    }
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

void ui_open_setup_tab(UiWorkbench *wb, int tab) {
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
    IvoryStatus st = ivory_bug_report_save_dir(path, &brp, err_buf, err_cap);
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
    out->repl_open = wb->repl.open;
    out->kbd_sheet_open = wb->win_kbd_sheet;
    out->serial_term_open = wb->serial_term.open;
    out->want_text_input = wb->last_want_text_input;
    out->hover_any = wb->last_hover_any;
    out->allow_mouse_capture = ui_overlay_allow_mouse_capture((void *)wb);
    out->last_out_w = wb->last_out_w;
    out->last_out_h = wb->last_out_h;
    out->last_is_fullscreen = wb->last_is_fullscreen;
    out->audio_muted = wb_is_audio_muted(wb);
    out->audio_volume = wb_get_audio_volume(wb);
}
