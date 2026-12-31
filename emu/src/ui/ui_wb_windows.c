/*
 * SPDX-License-Identifier: MIT
 *
 * ui_wb_windows.c — Machine Setup floating window (4-window UI; REPL in ui_repl.c)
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
    const mu_Rect def_rect = mu_rect(52, 42, wb->large_font ? 920 : 840, wb->large_font ? 860 : 820);
    ui_prepare_window_open(wb, &wb->reopen_machine_setup, "Machine Setup", def_rect);

    if (mu_begin_window(ctx, "Machine Setup", def_rect)) {
        const char *cfg_p = (wb->host.active_config_path && wb->host.active_config_path[0])
                                ? wb->host.active_config_path
                                : "(unsaved)";
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "Profile: %s", path_basename(cfg_p));
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, hdr);

        mu_layout_row(ctx, 5, (int[]){ 120, 74, 102, 134, -1 }, rh_btn);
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
        if (mu_button(ctx, "Clone / Save As...")) {
            if (wb->host.cfg) {
                wb_stage_setup_to_cfg(wb);
                EmuMachineConfig cloned;
                if (ui_clone_machine_config(wb->host.cfg, NULL, NULL, &cloned)) {
                    *wb->host.cfg = cloned;
                    wb_sync_setup_from_cfg(wb);
                    if (wb->host.active_config_path && wb->host.active_config_path_cap > 0U) {
                        wb->host.active_config_path[0] = '\0';
                    }
                    wb_set_status(wb, "Cloned machine config (pick path to save)");
                    ui_launch_dialog(wb, DLG_SAVE_CONFIG_AS, 0U, true, k_scm_filters, 2);
                }
            }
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
        mu_layout_row(ctx, 4, (int[]){ 186, 194, 186, -1 }, rh_btn);
        if (mu_button(ctx, wb->setup_tab == 0 ? "[Identity & NVRAM]" : "Identity & NVRAM")) {
            wb->setup_tab = 0;
        }
        if (mu_button(ctx, wb->setup_tab == 1 ? "[Firmware & Memory]" : "Firmware & Memory")) {
            wb->setup_tab = 1;
        }
        if (mu_button(ctx, wb->setup_tab == 2 ? "[Disks & Storage]" : "Disks & Storage")) {
            wb->setup_tab = 2;
        }
        if (mu_button(ctx, wb->setup_tab == 3 ? "[Net & Serial]" : "Net & Serial")) {
            wb->setup_tab = 3;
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
            mu_label(ctx, "IO0 Mfg / Func Rev:");
            mu_textbox(ctx, wb->buf_io_mfg_rev, (int)sizeof(wb->buf_io_mfg_rev));
            mu_textbox(ctx, wb->buf_io_func_rev, (int)sizeof(wb->buf_io_func_rev));
            mu_checkbox(ctx, "Sony Monitor", &wb->chk_sony_monitor);

            mu_layout_row(ctx, 4, (int[]){ 168, 96, 126, -1 }, rh_inp);
            mu_label(ctx, "IO0 Minor Rev:");
            mu_textbox(ctx, wb->buf_io_minor_rev, (int)sizeof(wb->buf_io_minor_rev));
            mu_label(ctx, "IO0 Mfg Days:");
            mu_textbox(ctx, wb->buf_bp_rev, (int)sizeof(wb->buf_bp_rev));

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
                if (emu_prefs_save(&wb->prefs, NULL)) {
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
            mu_layout_row(ctx, 2, (int[]){ 360, -1 }, rh_inp);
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
        } else if (wb->setup_tab == 2) {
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
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth+Ser)" : "");
            } else if (wb->setup_disk_bus == 1) {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 0 DP8466 ESDI Drives 1..7 (FEP0..6) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth+Ser)" : "");
            } else if (wb->setup_disk_bus == 2) {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 1 SCSI Targets 0..6 (FEP23..29) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth+Ser)" : "");
            } else {
                snprintf(bus_hint, sizeof(bus_hint),
                         "IO Board 1 DP8466 ESDI Drives 1..7 (FEP16..22) | Active I/O Boards: %d%s",
                         eff_io_boards, eff_io_boards == 3 ? " (IO2: Eth+Ser)" : "");
            }
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, bus_hint);

            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_btn);
            if (mu_button(ctx, "Apply Disk Changes Live")) {
                ui_apply_setup_scsi_live(wb);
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

            if (mu_header_ex(ctx, "Create Disk / Tape Image", MU_OPT_EXPANDED)) {
                uint32_t cur_mb = 0U;
                (void)parse_u32_auto(wb->buf_create_mb, &cur_mb);

                mu_layout_row(ctx, 5, (int[]){ 104, 64, 64, 72, -1 }, rh_btn);
                mu_label(ctx, "Size (MiB):");
                if (mu_button(ctx, "256")) {
                    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "256");
                    wb->create_preset_idx = -1;
                }
                if (mu_button(ctx, "512")) {
                    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "512");
                    wb->create_preset_idx = -1;
                }
                if (mu_button(ctx, "1024")) {
                    snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "1024");
                    wb->create_preset_idx = -1;
                }
                int mb_res = mu_textbox(ctx, wb->buf_create_mb, (int)sizeof(wb->buf_create_mb));
                if ((mb_res & MU_RES_CHANGE) != 0) {
                    wb->create_preset_idx = -1;
                }

                int w_plbl = wb->large_font ? 148 : 132;
                mu_layout_row(ctx, 6, (int[]){ 104, w_plbl, w_plbl, w_plbl, w_plbl, -1 }, rh_btn);
                mu_label(ctx, "ESDI:");
                for (size_t pi = 0U; pi < IVORY_DRIVE_PRESET_COUNT; pi++) {
                    const IvoryDrivePreset *p = ivory_drive_preset_at(pi);
                    if (!p || p->bus != IVORY_DRIVE_BUS_ESDI) {
                        continue;
                    }
                    bool sel = (wb->create_preset_idx == (int)pi);
                    char plbl[40];
                    snprintf(plbl, sizeof(plbl), sel ? "[%s]" : "%s", p->btn_label);
                    mu_push_id(ctx, p, (int)sizeof(*p));
                    if (mu_button(ctx, plbl)) {
                        wb->create_preset_idx = (int)pi;
                        snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "%u",
                                 (unsigned)p->size_mib);
                    }
                    mu_pop_id(ctx);
                }

                mu_layout_row(ctx, 6, (int[]){ 104, w_plbl, w_plbl, w_plbl, w_plbl, -1 }, rh_btn);
                mu_label(ctx, "SCSI:");
                for (size_t pi = 0U; pi < IVORY_DRIVE_PRESET_COUNT; pi++) {
                    const IvoryDrivePreset *p = ivory_drive_preset_at(pi);
                    if (!p || p->bus != IVORY_DRIVE_BUS_SCSI) {
                        continue;
                    }
                    bool sel = (wb->create_preset_idx == (int)pi);
                    char plbl[40];
                    snprintf(plbl, sizeof(plbl), sel ? "[%s]" : "%s", p->btn_label);
                    mu_push_id(ctx, p, (int)sizeof(*p));
                    if (mu_button(ctx, plbl)) {
                        wb->create_preset_idx = (int)pi;
                        snprintf(wb->buf_create_mb, sizeof(wb->buf_create_mb), "%u",
                                 (unsigned)p->size_mib);
                    }
                    mu_pop_id(ctx);
                }

                const IvoryDrivePreset *sel_p = (wb->create_preset_idx >= 0)
                                                    ? ivory_drive_preset_at((size_t)wb->create_preset_idx)
                                                    : NULL;
                if (sel_p != NULL) {
                    char info[220];
                    if (sel_p->bus == IVORY_DRIVE_BUS_ESDI) {
                        snprintf(info, sizeof(info),
                                 "Preset [ESDI]: %s -- %uc x %uh x %us (%u MiB)",
                                 sel_p->labl_drive_type,
                                 (unsigned)sel_p->cylinders,
                                 (unsigned)sel_p->heads,
                                 (unsigned)sel_p->sectors_per_track,
                                 (unsigned)sel_p->size_mib);
                    } else {
                        snprintf(info, sizeof(info),
                                 "Preset [SCSI]: %.8s %.16s (Rev %.4s) -- %u MiB",
                                 sel_p->scsi_vendor, sel_p->scsi_product,
                                 sel_p->scsi_rev, (unsigned)sel_p->size_mib);
                    }
                    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
                    mu_label(ctx, info);
                }

                mu_layout_row(ctx, 3, (int[]){ 250, 250, -1 }, rh_btn);
                if (mu_button(ctx, "Create FEPFS Disk...")) {
                    ui_launch_dialog(wb, DLG_CREATE_FEPFS, 0U, true, k_disk_filters, 2);
                }
                if (mu_button(ctx, "Create Blank Disk...")) {
                    ui_launch_dialog(wb, DLG_CREATE_BLANK, 0U, true, k_disk_filters, 2);
                }
                if (mu_button(ctx, "Create Blank Tape...")) {
                    ui_launch_dialog(wb, DLG_CREATE_TAPE, 5U, true, k_tape_filters, 2);
                }
            }
        } else {
            /* Tab 3: Net & Serial */
            static const char *const k_net_modes[6] = {
                "None", "User NAT (slirp)", "TAP", "Veth / Packet", "PCAP", "Chaos UDP"
            };
            int nm = (wb->setup_net_mode >= 0 && wb->setup_net_mode <= 5) ? wb->setup_net_mode : 0;
            mu_layout_row(ctx, 3, (int[]){ 156, 220, -1 }, rh_btn);
            mu_label(ctx, "IO0 Ethernet Mode:");
            char nmlbl[48];
            snprintf(nmlbl, sizeof(nmlbl), "Mode: %s", k_net_modes[nm]);
            if (mu_button(ctx, nmlbl)) {
                wb->setup_net_mode = (nm + 1) % 6;
            }
            if (mu_button(ctx, "Apply Net & Serial Now")) {
                char err[256] = "";
                wb_stage_setup_to_cfg(wb);
                bool ok_net = true;
                if (wb->host.reconfigure_net) {
                    ok_net = wb->host.reconfigure_net(wb->host.host_ctx, err, sizeof(err));
                }
                if (wb->host.serial_host && wb->host.cfg) {
                    const EmuMachineConfig *c = wb->host.cfg;
                    (void)serial_host_configure(wb->host.serial_host, 0U, c->serial_a, NULL, 0U);
                    (void)serial_host_configure(wb->host.serial_host, 1U, c->serial_b, NULL, 0U);
                    (void)serial_host_configure(wb->host.serial_host, XL1200_SERIAL_CH_CONSOLE,
                                                c->serial_console, NULL, 0U);
                    if (c->io_boards >= 2U) {
                        (void)serial_host_configure(wb->host.serial_host, XL1200_SERIAL_CH_IO1_A,
                                                    c->serial_io1_a, NULL, 0U);
                        (void)serial_host_configure(wb->host.serial_host, XL1200_SERIAL_CH_IO1_B,
                                                    c->serial_io1_b, NULL, 0U);
                    }
                    if (c->io_boards >= 3U) {
                        (void)serial_host_configure(wb->host.serial_host, XL1200_SERIAL_CH_IO2_A,
                                                    c->serial_io2_a, NULL, 0U);
                        (void)serial_host_configure(wb->host.serial_host, XL1200_SERIAL_CH_IO2_B,
                                                    c->serial_io2_b, NULL, 0U);
                    }
                }
                wb_set_status(wb, ok_net ? "Applied Net & Serial configuration"
                                         : (err[0] ? err : "Network reconfigure failed"));
            }

            mu_layout_row(ctx, 4, (int[]){ 156, 180, 120, -1 }, rh_inp);
            mu_label(ctx, "Interface / CIDR:");
            mu_textbox(ctx, wb->buf_net_ifname, (int)sizeof(wb->buf_net_ifname));
            mu_label(ctx, "User CIDR:");
            mu_textbox(ctx, wb->buf_net_cidr, (int)sizeof(wb->buf_net_cidr));

            mu_layout_row(ctx, 2, (int[]){ 156, -1 }, rh_inp);
            mu_label(ctx, "Chaosnet UDP Peer:");
            mu_textbox(ctx, wb->buf_net_chaos, (int)sizeof(wb->buf_net_chaos));

            int eff_io = (wb->setup_io_boards >= 1 &&
                          wb->setup_io_boards <= (int)EMU_MACHINE_MAX_IO_BOARDS)
                             ? wb->setup_io_boards
                             : 1;
            if (eff_io >= 2) {
                mu_layout_row(ctx, 4, (int[]){ 156, -260, 74, -1 }, rh_inp);
                mu_label(ctx, "IO1 Ethernet:");
                mu_textbox(ctx, wb->buf_eth1_spec, (int)sizeof(wb->buf_eth1_spec));
                mu_label(ctx, "IO1 MAC:");
                mu_textbox(ctx, wb->buf_eth1_mac, (int)sizeof(wb->buf_eth1_mac));
            }
            if (eff_io >= 3) {
                mu_layout_row(ctx, 4, (int[]){ 156, -260, 74, -1 }, rh_inp);
                mu_label(ctx, "IO2 Ethernet:");
                mu_textbox(ctx, wb->buf_eth2_spec, (int)sizeof(wb->buf_eth2_spec));
                mu_label(ctx, "IO2 MAC:");
                mu_textbox(ctx, wb->buf_eth2_mac, (int)sizeof(wb->buf_eth2_mac));
            }

            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
            mu_label(ctx, "Serial Ports (none|terminal|pty:|dev:<path>,9600,8N1|tcp-listen:<p>|hdlc-tcp-listen:<p>|hdlc-udp:<l:r>):");

            static const char *const k_ser_presets[] = {
                "none", "terminal", "pty:", "tcp-listen:4001",
                "hdlc-tcp-listen:5501", "dev:/dev/ttyUSB0,9600,8N1"
            };
            const size_t n_sp = sizeof(k_ser_presets) / sizeof(k_ser_presets[0]);
            struct { const char *lbl; char *buf; size_t cap; bool show; } srows[7] = {
                { "IO0 Ch.A (Diag):",    wb->buf_serial_a,       sizeof(wb->buf_serial_a),       true },
                { "IO0 Ch.B (RS-232):",  wb->buf_serial_b,       sizeof(wb->buf_serial_b),       true },
                { "IO0 Console (SLB):",  wb->buf_serial_console, sizeof(wb->buf_serial_console), true },
                { "IO1 Ch.A:",           wb->buf_serial_io1_a,   sizeof(wb->buf_serial_io1_a),   eff_io >= 2 },
                { "IO1 Ch.B:",           wb->buf_serial_io1_b,   sizeof(wb->buf_serial_io1_b),   eff_io >= 2 },
                { "IO2 Ch.A:",           wb->buf_serial_io2_a,   sizeof(wb->buf_serial_io2_a),   eff_io >= 3 },
                { "IO2 Ch.B:",           wb->buf_serial_io2_b,   sizeof(wb->buf_serial_io2_b),   eff_io >= 3 }
            };
            for (size_t si = 0U; si < 7U; si++) {
                if (!srows[si].show) {
                    continue;
                }
                mu_push_id(ctx, &si, (int)sizeof(si));
                mu_layout_row(ctx, 3, (int[]){ 156, -94, -1 }, rh_inp);
                mu_label(ctx, srows[si].lbl);
                mu_textbox(ctx, srows[si].buf, (int)srows[si].cap);
                if (mu_button(ctx, "Preset..")) {
                    size_t next_idx = 0U;
                    for (size_t pi = 0U; pi < n_sp; pi++) {
                        if (strcmp(srows[si].buf, k_ser_presets[pi]) == 0) {
                            next_idx = (pi + 1U) % n_sp;
                            break;
                        }
                    }
                    snprintf(srows[si].buf, srows[si].cap, "%s", k_ser_presets[next_idx]);
                }
                mu_pop_id(ctx);
            }
        }

        mu_end_window(ctx);
    } else {
        wb->win_machine_setup = false;
    }
}
