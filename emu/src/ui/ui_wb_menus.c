/*
 * SPDX-License-Identifier: MIT
 *
 * ui_wb_menus.c — Top 28px menu bar, power/reset actions & deterministic dropdowns
 */

#include "ui_workbench_internal.h"


bool wb_powered_off(const UiWorkbench *wb) {
    return wb && wb->host.dbg && wb->host.dbg->powered_off;
}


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
bool ui_power_on(UiWorkbench *wb) {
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

void ui_do_reload_core(UiWorkbench *wb) {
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

bool wb_format_ft_live_status(UiWorkbench *wb, char *out, size_t cap, bool compact) {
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
            snprintf(out, cap, "FT:LLE %uB %s%s haz=%" PRIu64,
                     nboards, state_tag,
                     ft.fpu_enabled ? (fpu_run_cnt > 0U ? " FPU*" : " FPU") : "",
                     ft.total_hazards);
        } else {
            snprintf(out, cap, "FT:LLE %uB %s%s",
                     nboards, state_tag,
                     ft.fpu_enabled ? (fpu_run_cnt > 0U ? " FPU*" : " FPU") : "");
        }
        return true;
    }

    char stall_part[24] = "";
    if (stall_cnt > 0U) {
        snprintf(stall_part, sizeof(stall_part), " stall=%u", stall_cnt);
    }
    snprintf(out, cap,
             "Live FT: latched=LLE %uB run=%u/%u%s fpu=%s%s%s haz=%" PRIu64,
             nboards, run_cnt, nboards, stall_part,
             ft.fpu_enabled ? (fpu_run_cnt > 0U ? "active" : "on") : "off",
             ft.strict_hazards ? " strict" : "",
             ft.ucode_dirty_since_latch ? " [ucode-dirty]" : "",
             ft.total_hazards);
    return true;
}

void ui_draw_top_menubar(UiWorkbench *wb, int out_w) {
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

        int w_mach = ui_btn_w(ctx, "Machine", 72);
        int w_act  = ui_btn_w(ctx, "Actions", 68);
        int w_view = ui_btn_w(ctx, "View", 52);

        int x_mach = 3;
        int x_act  = x_mach + w_mach + 4;
        int x_view = x_act  + w_act  + 4;

        int left_w = x_view + w_view + 4;
        int stop_w = (active_tasks > 0U) ? ui_btn_w(ctx, "| Stop Task", 96) : 0;
        int rec_w  = rec_active ? ui_btn_w(ctx, rec_lbl, 118) : 0;
        int bug_w = ui_btn_w(ctx, "Bug Dump", 82);
        int pause_w = ui_btn_w(ctx, "Power On", 84);
        int km_w = ui_btn_w(ctx, km_lbl, 68);
        int min_hint_w = ui_text_width(ctx->style->font, "Click screen to capture", -1) + 12;
        int hint_w = ui_text_width(ctx->style->font, hint, -1) + 12;
        if (hint_w < min_hint_w) {
            hint_w = min_hint_w;
        }
        int right_w = stop_w + (stop_w ? 4 : 0) +
                      rec_w  + (rec_w  ? 4 : 0) +
                      bug_w + 4 + pause_w + 4 + km_w + 4 + hint_w + 8;
        int spacer_w = out_w - left_w - right_w;
        if (spacer_w < 8) {
            spacer_w = 8;
        }

        int bar_row_h = XL1200_TOP_MENUBAR_HEIGHT - 6;
        int widths[12];
        int n_cols = 0;
        widths[n_cols++] = w_mach;
        widths[n_cols++] = w_act;
        widths[n_cols++] = w_view;
        widths[n_cols++] = spacer_w;
        if (active_tasks > 0U) {
            widths[n_cols++] = stop_w;
        }
        if (rec_active) {
            widths[n_cols++] = rec_w;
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
        if (mu_button(ctx, "Actions")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_ACTIONS) ? TOP_MENU_NONE : TOP_MENU_ACTIONS;
            wb->open_menu_x = x_act;
        }
        if (mu_button(ctx, "View")) {
            wb->open_menu = (wb->open_menu == TOP_MENU_VIEW) ? TOP_MENU_NONE : TOP_MENU_VIEW;
            wb->open_menu_x = x_view;
        }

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
                if (wb->host.toggle_video_rec) {
                    char err[128] = "";
                    (void)wb->host.toggle_video_rec(wb->host.host_ctx, NULL, rec_fps, err, sizeof(err));
                } else if (wb->host.dbg) {
                    wb_lock(wb);
                    video_rec_stop(&wb->host.dbg->video_rec, wb->host.con, wb->host.mem);
                    wb_unlock(wb);
                }
                wb_set_status(wb, "Video recording stopped");
            }
            ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
            ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
            ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;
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

void ui_draw_display_tabbar(UiWorkbench *wb, int out_w) {
    if (!wb) {
        return;
    }
    mu_Context *ctx = &wb->mu;
    Xl1200Console *con = wb->host.con;
    bool has_tabs = (con != NULL) && sdl_console_has_tabbed_displays(con);
    mu_Container *bar = mu_get_container(ctx, "##tabbar");
    if (!has_tabs) {
        if (bar) {
            bar->open = 0;
        }
        return;
    }
    if (bar) {
        bar->rect = mu_rect(0, XL1200_TOP_MENUBAR_HEIGHT, out_w, XL1200_TABBAR_HEIGHT);
        bar->open = 1;
    }

    char head_labels[SDL_CONSOLE_MAX_COLOR_HEADS][48];
    uint32_t nheads = wb_enum_color_heads(wb, head_labels);
    bool color_prim = sdl_console_is_color_primary(con);
    int active_tab = sdl_console_get_active_tab(con);

    typedef struct {
        int  tab_id;
        char label[56];
    } TabEntry;
    TabEntry tabs[SDL_CONSOLE_MAX_COLOR_HEADS + 2U];
    int ntabs = 0;

    /* Primary display is always the first tab */
    tabs[ntabs].tab_id = -1;
    if (color_prim) {
        snprintf(tabs[ntabs].label, sizeof(tabs[ntabs].label), "%.48s",
                 (nheads > 0U && head_labels[0][0] != '\0') ? head_labels[0] : "FrameThrower CCU");
    } else {
        snprintf(tabs[ntabs].label, sizeof(tabs[ntabs].label), "B&W Console");
    }
    ntabs++;

    /* Docked B&W display when in color-primary mode */
    if (color_prim && sdl_console_is_bw_visible(con) && sdl_console_is_bw_tabbed(con)) {
        tabs[ntabs].tab_id = -2;
        snprintf(tabs[ntabs].label, sizeof(tabs[ntabs].label), "B&W Console");
        ntabs++;
    }

    /* Docked non-primary color heads */
    for (uint32_t hi = 0U; hi < nheads; hi++) {
        if (hi == 0U && color_prim) {
            continue;
        }
        if (sdl_console_is_color_head_visible(con, hi) &&
            sdl_console_is_color_head_tabbed(con, hi)) {
            tabs[ntabs].tab_id = (int)hi;
            snprintf(tabs[ntabs].label, sizeof(tabs[ntabs].label), "%.48s", head_labels[hi]);
            ntabs++;
        }
    }

    int old_pad = ctx->style->padding;
    int old_spc = ctx->style->spacing;
    ctx->style->padding = 2;
    ctx->style->spacing = 4;

    int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOSCROLL | MU_OPT_NOCLOSE;
    if (mu_begin_window_ex(ctx, "##tabbar",
                           mu_rect(0, XL1200_TOP_MENUBAR_HEIGHT, out_w, XL1200_TABBAR_HEIGHT),
                           opt)) {
        int widths[SDL_CONSOLE_MAX_COLOR_HEADS + 4U];
        int n_cols = 0;
        int used_w = 4;
        for (int i = 0; i < ntabs; i++) {
            int bw = ui_btn_w(ctx, tabs[i].label, 84);
            widths[n_cols++] = bw;
            used_w += bw + 4;
        }
        bool show_popout = (active_tab != -1);
        int pop_w = show_popout ? ui_btn_w(ctx, "Pop Out", 74) : 0;
        int right_w = show_popout ? (pop_w + 8) : 4;
        int spacer_w = out_w - used_w - right_w;
        if (spacer_w < 4) {
            spacer_w = 4;
        }
        widths[n_cols++] = spacer_w;
        if (show_popout) {
            widths[n_cols++] = pop_w;
        }

        int row_h = XL1200_TABBAR_HEIGHT - 4;
        mu_layout_row(ctx, n_cols, widths, row_h);

        mu_Color old_btn = ctx->style->colors[MU_COLOR_BUTTON];
        mu_Color old_hov = ctx->style->colors[MU_COLOR_BUTTONHOVER];
        mu_Color old_foc = ctx->style->colors[MU_COLOR_BUTTONFOCUS];

        for (int i = 0; i < ntabs; i++) {
            bool is_active = (tabs[i].tab_id == active_tab);
            if (is_active) {
                ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(62, 92, 138, 255);
                ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(76, 110, 162, 255);
                ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(92, 128, 184, 255);
            } else {
                ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
                ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
                ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;
            }
            mu_push_id(ctx, &tabs[i].tab_id, (int)sizeof(tabs[i].tab_id));
            if (mu_button(ctx, tabs[i].label)) {
                sdl_console_set_active_tab(con, tabs[i].tab_id);
            }
            mu_pop_id(ctx);
        }
        ctx->style->colors[MU_COLOR_BUTTON]      = old_btn;
        ctx->style->colors[MU_COLOR_BUTTONHOVER] = old_hov;
        ctx->style->colors[MU_COLOR_BUTTONFOCUS] = old_foc;

        mu_label(ctx, "");

        if (show_popout) {
            if (mu_button(ctx, "Pop Out")) {
                if (active_tab == -2) {
                    sdl_console_set_bw_tabbed(con, false);
                    wb_set_status(wb, "Popped out B&W Console");
                } else if (active_tab >= 0 && active_tab < (int)SDL_CONSOLE_MAX_COLOR_HEADS) {
                    sdl_console_set_color_head_tabbed(con, (uint32_t)active_tab, false);
                    char st_msg[96];
                    snprintf(st_msg, sizeof(st_msg), "Popped out %.48s",
                             ((uint32_t)active_tab < nheads && head_labels[active_tab][0] != '\0')
                                 ? head_labels[active_tab]
                                 : "Color Monitor");
                    wb_set_status(wb, st_msg);
                }
            }
        }
        mu_end_window(ctx);
    }

    ctx->style->padding = old_pad;
    ctx->style->spacing = old_spc;
}

void ui_open_window(bool *win_flag, bool *reopen_flag) {
    if (win_flag) {
        *win_flag = true;
    }
    if (reopen_flag) {
        *reopen_flag = true;
    }
}

/* Must be called at top level (outside any active mu_begin_window) so
 * mu_get_container hashes the top-level window ID rather than a nested ID. */
void ui_prepare_window_open(UiWorkbench *wb, bool *reopen_flag,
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
    int min_y = wb->last_is_fullscreen
                    ? 0
                    : (XL1200_TOP_MENUBAR_HEIGHT +
                       ((wb->host.con && sdl_console_has_tabbed_displays(wb->host.con))
                            ? XL1200_TABBAR_HEIGHT
                            : 0));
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

uint32_t wb_enum_color_heads(UiWorkbench *wb,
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
    case TOP_MENU_MACHINE: return 10;
    case TOP_MENU_RECENT:  return (wb->prefs.recent_count > 0U) ? (int)(wb->prefs.recent_count + 1U) : 1;
    case TOP_MENU_ACTIONS: {
        EmuScriptCtx *sc = wb->host.script_ctx ? *wb->host.script_ctx : NULL;
        size_t n_act = sc ? emu_script_action_count(sc) : 0U;
        return (int)((n_act > 0U ? n_act : 1U) + 8U);
    }
    case TOP_MENU_VIEW: {
        bool color_prim = (wb->host.con != NULL) && sdl_console_is_color_primary(wb->host.con);
        uint32_t nheads = wb_enum_color_heads(wb, NULL);
        int count = 13; /* 5 top + 8 bottom fixed items */
        if (nheads == 0U) {
            count += 1;
        } else {
            int dockable_color = color_prim ? (int)(nheads - 1U) : (int)nheads;
            count += (int)nheads + dockable_color;
        }
        if (color_prim) {
            count += 2; /* B&W visibility + B&W Dock/Pop Out */
        }
        if (color_prim || nheads > 0U) {
            count += 1; /* Dock All / Pop Out All */
        }
        return count;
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

void ui_draw_open_dropdown(UiWorkbench *wb, int out_w) {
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
            if (mu_button_ex(ctx, "Machine Setup...", 0, 0)) {
                if (!wb->win_machine_setup) {
                    wb_sync_setup_from_cfg(wb);
                }
                ui_open_window(&wb->win_machine_setup, &wb->reopen_machine_setup);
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
                        emu_prefs_add_recent(&wb->prefs, p,
                                             wb->host.cfg->name[0] ? wb->host.cfg->name : NULL);
                        (void)emu_prefs_save(&wb->prefs, NULL);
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
                    emu_prefs_clear_recent(&wb->prefs);
                    (void)emu_prefs_save(&wb->prefs, NULL);
                    wb_set_status(wb, "Cleared recent machines");
                    wb->open_menu = TOP_MENU_NONE;
                }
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
            if (mu_button_ex(ctx, "Reload Action Scripts", 0, 0)) {
                char err[256] = "";
                if (!sc) {
                    wb_set_status(wb, "s7 script runtime unavailable");
                } else if (emu_script_reload_action_scripts(sc, err, sizeof(err))) {
                    wb_set_status(wb, "Reloaded action scripts");
                } else {
                    wb_set_status(wb, err[0] ? err : "Action script reload failed");
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Cancel Running Actions", 0, 0)) {
                if (sc) {
                    emu_script_cancel_all_tasks(sc);
                }
                wb_set_status(wb, "Cancelled actions");
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "s7 Listener...", 0, 0)) {
                ui_open_window(&wb->repl.open, &wb->repl.reopen);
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
                    (void)emu_prefs_save(&wb->prefs, NULL);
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
                    (void)emu_prefs_save(&wb->prefs, NULL);
                }
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, wb->large_font ? "* Large UI Font (18px)" : "  Large UI Font (18px)", 0, 0)) {
                wb->large_font = !wb->large_font;
                wb->prefs.large_font = wb->large_font;
                ui_apply_dark_theme(wb);
                (void)emu_prefs_save(&wb->prefs, NULL);
                wb_set_status(wb, wb->large_font ? "UI Font: Large (18px)" : "UI Font: Normal (15px)");
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Keyboard Mapping...", 0, 0)) {
                wb->open_menu = TOP_MENU_KEYMAP;
            }
            {
                char head_labels[SDL_CONSOLE_MAX_COLOR_HEADS][48];
                uint32_t nheads = wb_enum_color_heads(wb, head_labels);
                bool color_prim = (wb->host.con != NULL) && sdl_console_is_color_primary(wb->host.con);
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
                                if (hi == 0U && color_prim) {
                                    next_vis = true;
                                }
                                sdl_console_set_color_head_visible(wb->host.con, hi, next_vis);
                                char st_msg[96];
                                snprintf(st_msg, sizeof(st_msg), "%.48s: %s",
                                         head_labels[hi], next_vis ? "Visible" : "Hidden");
                                wb_set_status(wb, st_msg);
                            }
                            wb->open_menu = TOP_MENU_NONE;
                        }
                        if (!(hi == 0U && color_prim)) {
                            bool is_tabbed = wb->host.con
                                                 ? sdl_console_is_color_head_tabbed(wb->host.con, hi)
                                                 : false;
                            char dock_lbl[96];
                            if (nheads == 1U) {
                                snprintf(dock_lbl, sizeof(dock_lbl), "%s",
                                         is_tabbed ? "* Pop Out Color Window" : "  Dock Color as Tab");
                            } else {
                                snprintf(dock_lbl, sizeof(dock_lbl),
                                         is_tabbed ? "* Pop Out %.40s" : "  Dock %.40s as Tab",
                                         head_labels[hi]);
                            }
                            if (mu_button_ex(ctx, dock_lbl, 0, 0)) {
                                if (wb->host.con) {
                                    sdl_console_set_color_head_tabbed(wb->host.con, hi, !is_tabbed);
                                    char st_msg[96];
                                    snprintf(st_msg, sizeof(st_msg), "%.48s: %s",
                                             head_labels[hi],
                                             !is_tabbed ? "Docked as tab" : "Popped out");
                                    wb_set_status(wb, st_msg);
                                }
                                wb->open_menu = TOP_MENU_NONE;
                            }
                        }
                    }
                }
                if (color_prim) {
                    bool bw_vis = sdl_console_is_bw_visible(wb->host.con);
                    if (mu_button_ex(ctx, bw_vis ? "* B&W Console (Debug)" : "  B&W Console (Debug)", 0, 0)) {
                        sdl_console_set_bw_visible(wb->host.con, !bw_vis);
                        wb_set_status(wb, !bw_vis ? "B&W Debug Console: Visible"
                                                  : "B&W Debug Console: Hidden");
                        wb->open_menu = TOP_MENU_NONE;
                    }
                    bool bw_tabbed = sdl_console_is_bw_tabbed(wb->host.con);
                    if (mu_button_ex(ctx,
                                     bw_tabbed ? "* Pop Out B&W Window" : "  Dock B&W as Tab",
                                     0, 0)) {
                        sdl_console_set_bw_tabbed(wb->host.con, !bw_tabbed);
                        wb_set_status(wb, !bw_tabbed ? "B&W Console: Docked as tab"
                                                     : "B&W Console: Popped out");
                        wb->open_menu = TOP_MENU_NONE;
                    }
                }
                if (color_prim || nheads > 0U) {
                    bool any_tabbed = (wb->host.con != NULL) &&
                                      sdl_console_has_tabbed_displays(wb->host.con);
                    if (mu_button_ex(ctx,
                                     any_tabbed ? "Pop Out All Tabs" : "Dock All Displays as Tabs",
                                     0, 0)) {
                        if (wb->host.con) {
                            bool target = !any_tabbed;
                            if (color_prim) {
                                sdl_console_set_bw_tabbed(wb->host.con, target);
                            }
                            for (uint32_t hi = 0U; hi < nheads; hi++) {
                                if (hi == 0U && color_prim) {
                                    continue;
                                }
                                sdl_console_set_color_head_tabbed(wb->host.con, hi, target);
                            }
                            if (target) {
                                sdl_console_set_active_tab(wb->host.con, -1);
                            }
                            wb_set_status(wb, target ? "Docked all displays as tabs"
                                                     : "Popped out all display tabs");
                        }
                        wb->open_menu = TOP_MENU_NONE;
                    }
                }
            }
            {
                bool muted = wb_is_audio_muted(wb);
                if (mu_button_ex(ctx, muted ? "* Mute Console Audio" : "  Mute Console Audio", 0, 0)) {
                    bool next_muted = !muted;
                    wb_set_audio_muted(wb, next_muted);
                    wb->prefs.audio_muted = next_muted;
                    (void)emu_prefs_save(&wb->prefs, NULL);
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
                    (void)emu_prefs_save(&wb->prefs, NULL);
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
                    (void)emu_prefs_save(&wb->prefs, NULL);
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
                    (void)emu_prefs_save(&wb->prefs, NULL);
                    snprintf(lbl, sizeof(lbl), "Release Hotkey: %.32s",
                             sdl_console_release_hotkey_label(next));
                    wb_set_status(wb, lbl);
                    wb->open_menu = TOP_MENU_NONE;
                }
            }
            if (mu_button_ex(ctx, "Serial Console...", 0, 0)) {
                ui_open_window(&wb->serial_term.open, &wb->serial_term.reopen);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "Keyboard Reference...", 0, 0)) {
                ui_open_window(&wb->win_kbd_sheet, &wb->reopen_kbd_sheet);
                wb->open_menu = TOP_MENU_NONE;
            }
            if (mu_button_ex(ctx, "s7 Listener...", 0, 0)) {
                ui_open_window(&wb->repl.open, &wb->repl.reopen);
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
