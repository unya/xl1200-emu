/*
 * SPDX-License-Identifier: MIT
 *
 * ui_wb_windows.c — Floating workbench windows (Setup, Media, Net, Debug, Video, REPL)
 */

#include "ui_workbench_internal.h"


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

void ui_draw_machine_setup(UiWorkbench *wb) {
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

void ui_draw_media_manager(UiWorkbench *wb) {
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

void ui_draw_net_serial(UiWorkbench *wb) {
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

void ui_draw_debug_window(UiWorkbench *wb) {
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

void ui_draw_video_rec_window(UiWorkbench *wb) {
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

void ui_draw_repl_window(UiWorkbench *wb) {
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

