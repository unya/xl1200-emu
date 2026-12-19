/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_ui_ft_panel.h — FrameThrower & AVP Quick Panel (Live Video-In Switching)
 *
 * Compact floating microui panel displaying live FrameThrower LLE/HLE/FPU/AVP
 * telemetry, 1-click live AVP video-in source switching (bars, gradient,
 * enumerated SDL3 cameras, TCP Y4M listen, .y4m/.ppm files) without rebooting,
 * and quick color monitor / screenshot / AVP video-out controls.
 */

#ifndef IVORY_UI_FT_PANEL_H
#define IVORY_UI_FT_PANEL_H

#include "ivory_framethrower.h"
#include "ivory_video_in.h"
#include "microui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_FT_PANEL_WINDOW_TITLE "FrameThrower & AVP"
#define UI_FT_PANEL_MAX_CAMERAS  16U

typedef struct UiFtPanelHost {
    void        *ctx;
    bool         large_font;

    /* Query live FrameThrower status (typically via core_loader->api->vme_framethrower_get_status
     * under host lock). Returns true if FrameThrower is attached and `out` was populated. */
    bool (*get_ft_status)(void *ctx, FrameThrowerStatus *out);

    /* Current host-managed AVP video-in / video-out / monitor state */
    const char  *active_video_in_spec;
    uint16_t     video_in_bound_port;
    const char  *active_video_out_spec;
    bool         video_out_active;
    bool         color_monitor_visible;

    /* Live reconfiguration & quick action callbacks (Main Thread) */
    bool (*reconfigure_ft_video_in)(void *ctx, const char *spec,
                                    char *err_buf, size_t err_cap);
    bool (*reconfigure_ft_video_out)(void *ctx, const char *spec,
                                     char *err_buf, size_t err_cap);
    void (*browse_video_in_file)(void *ctx);
    void (*browse_video_out_file)(void *ctx);
    void (*toggle_color_monitor)(void *ctx);
    void (*save_color_screenshot)(void *ctx);
    void (*set_status)(void *ctx, const char *msg);
} UiFtPanelHost;

typedef struct UiFtPanelState {
    bool         open;
    bool         reopen;
    bool         cameras_scanned;
    size_t       camera_count;
    FtCameraInfo cameras[UI_FT_PANEL_MAX_CAMERAS];
    char         tcp_port_buf[64];     /* Editable TCP Y4M port or addr:port (default "9500") */
    char         vout_spec_buf[256];   /* Editable AVP video-out path or tcp-connect: spec */
    char         status_msg[160];
    bool         status_is_error;
} UiFtPanelState;

void ui_ft_panel_init(UiFtPanelState *st);
void ui_ft_panel_refresh_cameras(UiFtPanelState *st);

/* Draw the floating FrameThrower & AVP Quick Panel microui window (Main Thread).
 * Returns true while the window remains open. */
bool ui_ft_panel_draw(UiFtPanelState *st, mu_Context *ctx,
                      const UiFtPanelHost *host);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_UI_FT_PANEL_H */
