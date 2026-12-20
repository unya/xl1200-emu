/*
 * SPDX-License-Identifier: MIT
 *
 * ui_ft_panel.c — FrameThrower & AVP Quick Panel (Live Video-In Switching)
 *
 * From-scratch C11 microui panel for Symbolics FrameThrower telemetry and
 * live AVP video-in/video-out switching without rebooting the emulator.
 */

#include "ivory_ui_ft_panel.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void panel_set_status(UiFtPanelState *st, const UiFtPanelHost *host,
                             const char *msg, bool is_error) {
    copy_str(st->status_msg, sizeof(st->status_msg), msg);
    st->status_is_error = is_error;
    if (host && host->set_status && msg && msg[0] != '\0') {
        host->set_status(host->ctx, msg);
    }
}

static void panel_apply_video_in(UiFtPanelState *st, const UiFtPanelHost *host,
                                 const char *spec) {
    if (!host || !host->reconfigure_ft_video_in) {
        panel_set_status(st, host, "Live video-in switching unavailable", true);
        return;
    }
    char err[160] = {0};
    if (host->reconfigure_ft_video_in(host->ctx, spec, err, sizeof(err))) {
        char ok_msg[160];
        snprintf(ok_msg, sizeof(ok_msg), "AVP video-in switched to: %.120s",
                 (spec && spec[0] != '\0') ? spec : "bars");
        panel_set_status(st, host, ok_msg, false);
    } else {
        panel_set_status(st, host,
                         err[0] ? err : "Failed to switch AVP video-in source", true);
    }
}

static void format_avp_boards(uint8_t mask, char *buf, size_t cap) {
    if (mask == FT_AVP_MASK_NONE) {
        copy_str(buf, cap, "None");
        return;
    }
    char tmp[96];
    tmp[0] = '\0';
    if ((mask & FT_AVP_MASK_NTSC) != 0U) {
        copy_str(tmp, sizeof(tmp), "NTSC/PAL");
    }
    if ((mask & FT_AVP_MASK_601) != 0U) {
        size_t len = strlen(tmp);
        snprintf(tmp + len, sizeof(tmp) - len, "%s601", len ? ", " : "");
    }
    if ((mask & FT_AVP_MASK_UNIVERSAL) != 0U) {
        size_t len = strlen(tmp);
        snprintf(tmp + len, sizeof(tmp) - len, "%sUNIVERSAL", len ? ", " : "");
    }
    copy_str(buf, cap, tmp);
}

static const char *video_pattern_label(uint8_t pattern) {
    switch (pattern) {
    case FT_VIDEO_PATTERN_BARS:     return "bars";
    case FT_VIDEO_PATTERN_GRADIENT: return "gradient";
    case FT_VIDEO_PATTERN_HOST:     return "host";
    default:                        return "unknown";
    }
}

static bool spec_is_bars(const char *spec, const FrameThrowerStatus *ft) {
    if (!spec || spec[0] == '\0' || strcmp(spec, "bars") == 0) {
        return !ft || !ft->attached || ft->video_pattern == FT_VIDEO_PATTERN_BARS;
    }
    return false;
}

static bool spec_is_gradient(const char *spec, const FrameThrowerStatus *ft) {
    if (spec && strcmp(spec, "gradient") == 0) {
        return true;
    }
    return (!spec || spec[0] == '\0') && ft && ft->attached &&
           ft->video_pattern == FT_VIDEO_PATTERN_GRADIENT;
}

/* ========================================================================== *
 * Public API                                                                 *
 * ========================================================================== */

void ui_ft_panel_init(UiFtPanelState *st) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    copy_str(st->tcp_port_buf, sizeof(st->tcp_port_buf), "9500");
    copy_str(st->vout_spec_buf, sizeof(st->vout_spec_buf), "avp-out.y4m");
}

void ui_ft_panel_refresh_cameras(UiFtPanelState *st) {
    if (!st) {
        return;
    }
    size_t found = ft_video_in_list_cameras(st->cameras, UI_FT_PANEL_MAX_CAMERAS);
    if (found > UI_FT_PANEL_MAX_CAMERAS) {
        found = UI_FT_PANEL_MAX_CAMERAS;
    }
    st->camera_count = found;
    st->cameras_scanned = true;
}

bool ui_ft_panel_draw(UiFtPanelState *st, mu_Context *ctx,
                      const UiFtPanelHost *host) {
    if (!st || !ctx || !st->open) {
        return false;
    }

    if (st->tcp_port_buf[0] == '\0') {
        copy_str(st->tcp_port_buf, sizeof(st->tcp_port_buf), "9500");
    }
    if (!st->cameras_scanned) {
        ui_ft_panel_refresh_cameras(st);
    }

    const int large = (host && host->large_font) ? 1 : 0;
    const int rh_lbl = large ? 22 : 18;
    const int rh_btn = large ? 30 : 26;
    const mu_Rect def_rect = mu_rect(140, 84, 560, 500);

    if (st->reopen && ctx->id_stack.idx == 0) {
        mu_Container *cnt = mu_get_container(ctx, UI_FT_PANEL_WINDOW_TITLE);
        if (cnt) {
            cnt->open = 1;
            if (cnt->rect.w <= 0 || cnt->rect.h <= 0) {
                cnt->rect = def_rect;
            }
            mu_bring_to_front(ctx, cnt);
        }
        st->reopen = false;
    }

    if (!mu_begin_window(ctx, UI_FT_PANEL_WINDOW_TITLE, def_rect)) {
        st->open = false;
        return false;
    }

    FrameThrowerStatus ft;
    memset(&ft, 0, sizeof(ft));
    bool attached = false;
    if (host && host->get_ft_status) {
        attached = host->get_ft_status(host->ctx, &ft) && ft.attached;
    }

    /* ---------------------------------------------------------------------- *
     * 1. Live Telemetry                                                      *
     * ---------------------------------------------------------------------- */
    if (!attached) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "FrameThrower: Not attached");
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "Enable FrameThrower in Machine Setup -> Firmware & Memory.");
    } else {
        const char *exec_str = (ft.latched_mode == FT_EXEC_LLE || ft.lle_active) ? "LLE" : "HLE";
        const char *pol_str = (ft.mode_policy == FT_MODE_HLE) ? "HLE"
                            : (ft.mode_policy == FT_MODE_LLE) ? "LLE" : "AUTO";
        const char *boards_str = (ft.num_photons >= 4U) ? "4B" : "1B";
        const char *fpu_str = ft.fpu_enabled ? "TMS34082" : "Off";

        char avp_buf[96];
        format_avp_boards(ft.avp_mask, avp_buf, sizeof(avp_buf));

        char line1[192];
        snprintf(line1, sizeof(line1), "Mode: %s (policy %s)  Boards: %s%s  ASQ: %s",
                 exec_str, pol_str, boards_str,
                 ft.ccu_primary ? " CCU" : "",
                 ft.asq_running ? "Running" : "Halted");
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, line1);

        char line2[192];
        snprintf(line2, sizeof(line2), "Display: %ux%u @ %ubpp  FPU: %s  AVP: %.48s",
                 (unsigned)ft.width, (unsigned)ft.height, (unsigned)ft.bpp,
                 fpu_str, avp_buf);
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, line2);

        const char *active_spec = (host && host->active_video_in_spec &&
                                   host->active_video_in_spec[0] != '\0')
                                      ? host->active_video_in_spec
                                      : video_pattern_label(ft.video_pattern);
        char line3[224];
        if (host && host->video_in_bound_port != 0U) {
            snprintf(line3, sizeof(line3), "Video-In: %.96s  (TCP port: %u)",
                     active_spec, (unsigned)host->video_in_bound_port);
        } else if (ft.avp_host_w != 0U && ft.avp_host_h != 0U) {
            snprintf(line3, sizeof(line3), "Video-In: %.96s  (%ux%u seq %u)",
                     active_spec, (unsigned)ft.avp_host_w, (unsigned)ft.avp_host_h,
                     (unsigned)ft.avp_frame_seq);
        } else {
            snprintf(line3, sizeof(line3), "Video-In: %.128s", active_spec);
        }
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, line3);
    }

    /* ---------------------------------------------------------------------- *
     * 2. Live AVP Video-In Source Switcher (Zero Reboot)                     *
     * ---------------------------------------------------------------------- */
    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    mu_label(ctx, "--- Live AVP Video-In Source ---");

    const char *cur_vin = (host && host->active_video_in_spec) ? host->active_video_in_spec : "";
    bool is_bars = spec_is_bars(cur_vin, &ft);
    bool is_grad = spec_is_gradient(cur_vin, &ft);

    mu_layout_row(ctx, 3, (int[]){ 140, 140, -1 }, rh_btn);
    if (mu_button(ctx, is_bars ? "[Color Bars]" : "Color Bars")) {
        panel_apply_video_in(st, host, "bars");
    }
    if (mu_button(ctx, is_grad ? "[Gradient]" : "Gradient")) {
        panel_apply_video_in(st, host, "gradient");
    }
    if (mu_button(ctx, "File (.y4m/.ppm)...")) {
        if (host && host->browse_video_in_file) {
            host->browse_video_in_file(host->ctx);
        } else {
            panel_set_status(st, host, "File browser callback not wired", true);
        }
    }

    /* Enumerated SDL3 cameras */
    char cam_hdr[64];
    snprintf(cam_hdr, sizeof(cam_hdr), "SDL3 Cameras (%u):", (unsigned)st->camera_count);
    mu_layout_row(ctx, 2, (int[]){ -156, -1 }, rh_btn);
    mu_label(ctx, cam_hdr);
    if (mu_button(ctx, "Refresh Cameras")) {
        ui_ft_panel_refresh_cameras(st);
        char msg[80];
        snprintf(msg, sizeof(msg), "Detected %u SDL3 camera(s)", (unsigned)st->camera_count);
        panel_set_status(st, host, msg, false);
    }

    if (st->camera_count == 0U) {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, "  (No SDL3 cameras detected)");
    } else {
        for (size_t i = 0U; i < st->camera_count; i++) {
            char spec_cam[32];
            snprintf(spec_cam, sizeof(spec_cam), "camera:%u", (unsigned)st->cameras[i].index);
            bool active_cam = (strcmp(cur_vin, spec_cam) == 0) ||
                              (i == 0U && strcmp(cur_vin, "camera") == 0);
            char cam_lbl[168];
            snprintf(cam_lbl, sizeof(cam_lbl),
                     active_cam ? "[Camera %u: %.110s]" : "Camera %u: %.110s",
                     (unsigned)st->cameras[i].index,
                     st->cameras[i].name[0] ? st->cameras[i].name : "Camera");
            mu_layout_row(ctx, 1, (int[]){ -1 }, rh_btn);
            mu_push_id(ctx, &st->cameras[i].index, (int)sizeof(st->cameras[i].index));
            if (mu_button(ctx, cam_lbl)) {
                panel_apply_video_in(st, host, spec_cam);
            }
            mu_pop_id(ctx);
        }
    }

    /* TCP Y4M Listen (editable port + Apply) */
    mu_layout_row(ctx, 3, (int[]){ 156, -96, -1 }, rh_btn);
    mu_label(ctx, "TCP Y4M Listen:");
    mu_push_id(ctx, "ft_tcp_port", 11);
    int tcp_res = mu_textbox(ctx, st->tcp_port_buf, (int)sizeof(st->tcp_port_buf));
    bool apply_tcp = ((tcp_res & MU_RES_SUBMIT) != 0);
    if (mu_button(ctx, "Apply")) {
        apply_tcp = true;
    }
    mu_pop_id(ctx);

    if (apply_tcp) {
        const char *port_in = st->tcp_port_buf;
        char spec_tcp[96];
        if (strchr(port_in, ':') != NULL) {
            snprintf(spec_tcp, sizeof(spec_tcp), "tcp-listen:%.78s", port_in);
        } else if (port_in[0] != '\0') {
            snprintf(spec_tcp, sizeof(spec_tcp), "tcp-listen:127.0.0.1:%.60s", port_in);
        } else {
            copy_str(spec_tcp, sizeof(spec_tcp), "tcp-listen:127.0.0.1:0");
        }
        panel_apply_video_in(st, host, spec_tcp);
    }

    /* ---------------------------------------------------------------------- *
     * 3. Quick Controls & Live AVP Video-Out                                 *
     * ---------------------------------------------------------------------- */
    mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
    mu_label(ctx, "--- Quick Controls & AVP Video-Out ---");

    bool mon_vis = (host && host->color_monitor_visible);
    mu_layout_row(ctx, 2, (int[]){ 240, -1 }, rh_btn);
    if (mu_button(ctx, mon_vis ? "Hide Color Monitor" : "Show Color Monitor")) {
        if (host && host->toggle_color_monitor) {
            host->toggle_color_monitor(host->ctx);
        }
    }
    if (mu_button(ctx, "Save Color Screenshot...")) {
        if (host && host->save_color_screenshot) {
            host->save_color_screenshot(host->ctx);
        }
    }

    bool vout_on = (host && host->video_out_active);
    if (vout_on && host->active_video_out_spec && host->active_video_out_spec[0] != '\0') {
        char vout_lbl[200];
        snprintf(vout_lbl, sizeof(vout_lbl), "AVP Video-Out Active: %.150s",
                 host->active_video_out_spec);
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, vout_lbl);
    }

    mu_layout_row(ctx, 3, (int[]){ -210, 88, -1 }, rh_btn);
    mu_push_id(ctx, "ft_vout_spec", 12);
    int vout_res = mu_textbox(ctx, st->vout_spec_buf, (int)sizeof(st->vout_spec_buf));
    if (mu_button(ctx, "Browse...")) {
        if (host && host->browse_video_out_file) {
            host->browse_video_out_file(host->ctx);
        }
    }
    bool toggle_vout = ((vout_res & MU_RES_SUBMIT) != 0);
    if (mu_button(ctx, vout_on ? "Stop Out" : "Start Out")) {
        toggle_vout = true;
    }
    mu_pop_id(ctx);

    if (toggle_vout) {
        if (!host || !host->reconfigure_ft_video_out) {
            panel_set_status(st, host, "AVP video-out control unavailable", true);
        } else {
            char err[160] = {0};
            const char *target_spec = vout_on ? "" : st->vout_spec_buf;
            if (host->reconfigure_ft_video_out(host->ctx, target_spec, err, sizeof(err))) {
                panel_set_status(st, host,
                                 vout_on ? "AVP video-out stopped" : "AVP video-out started",
                                 false);
            } else {
                panel_set_status(st, host,
                                 err[0] ? err : "Failed to reconfigure AVP video-out", true);
            }
        }
    }

    if (st->status_msg[0] != '\0') {
        mu_layout_row(ctx, 1, (int[]){ -1 }, rh_lbl);
        mu_label(ctx, st->status_msg);
    }

    mu_end_window(ctx);
    return true;
}
