/*
 * SPDX-License-Identifier: MIT
 *
 * ui_wb_render.c — Font atlas rendering, microui SDL3 flush & native file dialogs
 */

#include "ui_workbench_internal.h"

const SDL_DialogFileFilter k_scm_filters[2] = {
    { "Scheme Config / Script (*.scm)", "scm" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_rom_filters[2] = {
    { "ROM / Kernel (*.bin, *.dump, *.prom, *.fep, *.flod)", "bin;BIN;dump;prom;fep;flod" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_nvram_filters[2] = {
    { "NVRAM Image (*.nvram, *.bin)", "nvram;bin" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_disk_filters[2] = {
    { "Disk / CD / Tape (*.raw, *.vhd, *.img, *.dsk, *.hda, *.iso, *.cue, *.tap)", "raw;vhd;img;dsk;hda;iso;cue;tap;tpc" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_cd_filters[2] = {
    { "CD-ROM Image (*.iso, *.cue, *.bin, *.img)", "iso;cue;bin;img" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_tape_filters[2] = {
    { "SIMH Tape (*.tap, *.tpc)", "tap;tpc" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_overlay_filters[2] = {
    { "Disk Overlay (*.ovl, *.overlay)", "ovl;overlay" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_snap_filters[2] = {
    { "Snapshot (*.snap)", "snap" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_img_filters[2] = {
    { "Screenshot (*.ppm, *.pbm)", "ppm;pbm" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_y4m_filters[2] = {
    { "YUV4MPEG2 Video (*.y4m)", "y4m" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_ft_vin_filters[2] = {
    { "Video / Image (*.y4m, *.ppm)", "y4m;ppm" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_ppm_filters[2] = {
    { "PPM Image (*.ppm)", "ppm" },
    { "All Files", "*" }
};
const SDL_DialogFileFilter k_zip_filters[2] = {
    { "Bug Report Archive (*.zip)", "zip" },
    { "All Files", "*" }
};

/* Global mutex protecting late file dialog callbacks after destroy */
EmuMutex g_ui_dlg_mu;
static bool     g_ui_dlg_mu_ready = false;

void ui_dlg_mu_ensure(void) {
    if (!g_ui_dlg_mu_ready) {
        emu_mutex_init(&g_ui_dlg_mu);
        g_ui_dlg_mu_ready = true;
    }
}

static const UiFontAtlas *ui_font_from_mu(mu_Font font) {
    return font ? (const UiFontAtlas *)font : &k_ui_font_normal_atlas;
}

int ui_text_width(mu_Font font, const char *str, int len) {
    if (!str) {
        return 0;
    }
    const UiFontAtlas *at = ui_font_from_mu(font);
    if (len < 0) {
        len = (int)strlen(str);
    }
    int w = 0;
    for (int i = 0; i < len && str[i] != '\0'; i++) {
        unsigned char ch = (unsigned char)str[i];
        if (ch >= 0x20U && ch <= 0x7EU) {
            w += (int)at->glyphs[ch - 0x20U].advance;
        } else {
            w += (int)at->glyphs[0].advance;
        }
    }
    return w;
}

int ui_text_height(mu_Font font) {
    return ui_font_from_mu(font)->line_height;
}

static SDL_Texture *ui_build_atlas_texture(SDL_Renderer *renderer, const UiFontAtlas *at) {
    if (!renderer || !at || !at->alpha || at->atlas_w <= 0 || at->atlas_h <= 0) {
        return NULL;
    }
    size_t n_px = (size_t)at->atlas_w * (size_t)at->atlas_h;
    uint32_t *rgba = (uint32_t *)malloc(n_px * sizeof(uint32_t));
    if (!rgba) {
        return NULL;
    }
    for (size_t i = 0U; i < n_px; i++) {
        /* SDL_PIXELFORMAT_RGBA32: little-endian 0xAABBGGRR -> white RGB with 8-bit glyph alpha */
        rgba[i] = UINT32_C(0x00FFFFFF) | ((uint32_t)at->alpha[i] << 24);
    }

    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STATIC,
                                         at->atlas_w, at->atlas_h);
    if (tex) {
        (void)SDL_UpdateTexture(tex, NULL, rgba, at->atlas_w * (int)sizeof(uint32_t));
        /* Use linear filtering on 2x HiDPI atlases (padded by 2px per glyph) so
         * fractional scales (1.25x, 1.5x, 1.75x) downsample smoothly without jaggies,
         * while keeping 1x atlases nearest-sampled for exact 1:1 pixel crispness. */
        (void)SDL_SetTextureScaleMode(tex, (at->pixel_scale > 1)
                                               ? SDL_SCALEMODE_LINEAR
                                               : SDL_SCALEMODE_NEAREST);
        (void)SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    }
    free(rgba);
    return tex;
}


static void SDLCALL ui_sdl_dialog_cb(void *userdata, const char * const *filelist, int filter) {
    (void)filter;
    UiDialogRequest *req = (UiDialogRequest *)userdata;
    if (!req) {
        return;
    }

    emu_mutex_lock(&g_ui_dlg_mu);
    if (req->mb && req->gen == req->mb->active_gen) {
        req->mb->in_flight = false;
        if (filelist && filelist[0] && filelist[0][0] != '\0') {
            req->mb->result_ready = true;
            req->mb->purpose = req->purpose;
            req->mb->target_id = req->target_id;
            snprintf(req->mb->path, sizeof(req->mb->path), "%s", filelist[0]);
        }
    }
    emu_mutex_unlock(&g_ui_dlg_mu);
    free(req);
}

static void ui_launch_dialog_at(UiWorkbench *wb, UiDialogPurpose purpose, uint8_t target_id,
                                bool is_save, const SDL_DialogFileFilter *filters, int nfilters,
                                const char *default_location) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->in_flight) {
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    uint64_t gen = wb->dlg_mb->active_gen;
    wb->dlg_mb->in_flight = true;
    emu_mutex_unlock(&g_ui_dlg_mu);

    UiDialogRequest *req = (UiDialogRequest *)malloc(sizeof(UiDialogRequest));
    if (!req) {
        emu_mutex_lock(&g_ui_dlg_mu);
        if (wb->dlg_mb->active_gen == gen) {
            wb->dlg_mb->in_flight = false;
        }
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    req->mb = wb->dlg_mb;
    req->gen = gen;
    req->purpose = purpose;
    req->target_id = target_id;

    SDL_Window *parent = wb->atlas_renderer ? SDL_GetRenderWindow(wb->atlas_renderer) : NULL;
    if (is_save) {
        SDL_ShowSaveFileDialog(ui_sdl_dialog_cb, req, parent, filters, nfilters, default_location);
    } else {
        SDL_ShowOpenFileDialog(ui_sdl_dialog_cb, req, parent, filters, nfilters, default_location, false);
    }
}

void ui_launch_dialog(UiWorkbench *wb, UiDialogPurpose purpose, uint8_t target_id,
                             bool is_save, const SDL_DialogFileFilter *filters, int nfilters) {
    ui_launch_dialog_at(wb, purpose, target_id, is_save, filters, nfilters, NULL);
}

void ui_launch_folder_dialog(UiWorkbench *wb, UiDialogPurpose purpose,
                                    const char *default_location) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->in_flight) {
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    uint64_t gen = wb->dlg_mb->active_gen;
    wb->dlg_mb->in_flight = true;
    emu_mutex_unlock(&g_ui_dlg_mu);

    UiDialogRequest *req = (UiDialogRequest *)malloc(sizeof(UiDialogRequest));
    if (!req) {
        emu_mutex_lock(&g_ui_dlg_mu);
        if (wb->dlg_mb->active_gen == gen) {
            wb->dlg_mb->in_flight = false;
        }
        emu_mutex_unlock(&g_ui_dlg_mu);
        return;
    }
    req->mb = wb->dlg_mb;
    req->gen = gen;
    req->purpose = purpose;
    req->target_id = 0U;

    SDL_Window *parent = wb->atlas_renderer ? SDL_GetRenderWindow(wb->atlas_renderer) : NULL;
    SDL_ShowOpenFolderDialog(ui_sdl_dialog_cb, req, parent, default_location, false);
}

void ui_launch_bug_report_dialog(UiWorkbench *wb) {
    char def_name[128];
    ivory_bug_report_default_filename(def_name, sizeof(def_name));
    ui_launch_dialog_at(wb, DLG_SAVE_BUG_REPORT, 0U, true, k_zip_filters, 2, def_name);
}

static void ui_video_default_filename(char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    time_t now = time(NULL);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
#ifdef _WIN32
    if (gmtime_s(&tm_utc, &now) != 0) {
        snprintf(out, cap, "ivory-video.y4m");
        return;
    }
#else
    if (gmtime_r(&now, &tm_utc) == NULL) {
        snprintf(out, cap, "ivory-video.y4m");
        return;
    }
#endif
    snprintf(out, cap, "ivory-video-%04d%02d%02d-%02d%02d%02d.y4m",
             tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
             tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
}

static void ui_video_format_y4m_path(const char *in_path, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if (!in_path || in_path[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (str_ends_with_ci(in_path, ".y4m")) {
        snprintf(out, cap, "%.*s", (int)(cap - 1U), in_path);
    } else {
        size_t max_base = (cap > 5U) ? (cap - 5U) : 0U;
        snprintf(out, cap, "%.*s.y4m", (int)max_base, in_path);
    }
}

static uint32_t ui_video_parse_fps(UiWorkbench *wb) {
    uint32_t v = (wb->video_fps >= 1 && wb->video_fps <= 60) ? (uint32_t)wb->video_fps : 15U;
    uint32_t parsed = 0U;
    if (parse_u32_auto(wb->buf_video_fps, &parsed) && parsed > 0U) {
        v = parsed;
    }
    if (v < 1U) {
        v = 1U;
    } else if (v > 60U) {
        v = 60U;
    }
    wb->video_fps = (int)v;
    snprintf(wb->buf_video_fps, sizeof(wb->buf_video_fps), "%u", (unsigned)v);
    return v;
}

void ui_launch_video_save_dialog(UiWorkbench *wb, bool start_immediately) {
    char def_name[512];
    if (wb->buf_video_path[0] != '\0') {
        ui_video_format_y4m_path(wb->buf_video_path, def_name, sizeof(def_name));
    } else {
        ui_video_default_filename(def_name, sizeof(def_name));
    }
    ui_launch_dialog_at(wb, start_immediately ? DLG_START_VIDEO_REC : DLG_BROWSE_VIDEO_REC,
                        0U, true, k_y4m_filters, 2, def_name);
}

void ui_video_stop_recording(UiWorkbench *wb) {
    if (!wb || !wb->host.dbg) {
        return;
    }
    char err[256] = "";
    uint64_t frames = 0U;
    bool ok = true;
    if (wb->host.toggle_video_rec) {
        ok = wb->host.toggle_video_rec(wb->host.host_ctx, NULL, (uint32_t)wb->video_fps,
                                       err, sizeof(err));
        wb_lock(wb);
        frames = wb->host.dbg->video_rec.frames_written;
        wb_unlock(wb);
    } else {
        wb_lock(wb);
        video_rec_stop(&wb->host.dbg->video_rec, wb->host.con, wb->host.mem);
        frames = wb->host.dbg->video_rec.frames_written;
        wb_unlock(wb);
    }
    if (ok) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Video recording stopped (%" PRIu64 " frames)", frames);
        wb_set_status(wb, msg);
    } else {
        wb_set_status(wb, err[0] ? err : "Failed to stop video recording");
    }
}

void ui_video_start_recording(UiWorkbench *wb, const char *raw_path) {
    if (!wb || !raw_path || raw_path[0] == '\0') {
        return;
    }
    char y4m_path[512];
    ui_video_format_y4m_path(raw_path, y4m_path, sizeof(y4m_path));
    snprintf(wb->buf_video_path, sizeof(wb->buf_video_path), "%s", y4m_path);
    uint32_t fps = ui_video_parse_fps(wb);

    char err[256] = "";
    bool ok = false;
    if (wb->host.dbg) {
        wb_lock(wb);
        wb->host.dbg->video_rec.record_audio = (wb->chk_video_rec_audio != 0);
        wb->host.dbg->video_rec.target_head = (uint32_t)(wb->video_target_head > 0 ? wb->video_target_head : 0);
        if (wb_audio(wb) != NULL) {
            wb->host.dbg->video_rec.audio_host = wb_audio(wb);
        }
        wb_unlock(wb);
    }
    if (wb->host.toggle_video_rec) {
        ok = wb->host.toggle_video_rec(wb->host.host_ctx, y4m_path, fps, err, sizeof(err));
    } else if (wb->host.dbg && wb->host.con && wb->host.mem) {
        wb_lock(wb);
        uint32_t clk_us = wb->host.cpu ? wb->host.cpu->microsecond_clock : 0U;
        IvoryStatus st = video_rec_start(&wb->host.dbg->video_rec, y4m_path, fps,
                                         wb->host.con, wb->host.mem, clk_us);
        wb_unlock(wb);
        ok = (st == IVORY_OK);
        if (!ok) {
            snprintf(err, sizeof(err), "%s", debug_ctl_status_name(st));
        }
    } else {
        snprintf(err, sizeof(err), "Video recorder unavailable");
    }

    if (ok) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Recording: %.180s (%u fps)",
                 path_basename(y4m_path), (unsigned)fps);
        wb_set_status(wb, msg);
    } else {
        wb_set_status(wb, err[0] ? err : "Video rec start failed");
    }
}

static void ui_attach_media_target(UiWorkbench *wb, uint8_t tid, ScsiDeviceKind kind,
                                   const char *path, bool ro) {
    if (!wb || !path || path[0] == '\0' || tid >= WD33C93_MAX_TARGETS) {
        return;
    }
    const IvoryCoreApi *api = (wb->host.core_loader) ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board) {
        wb_set_status(wb, "ERR: core API unavailable");
        return;
    }

    IvoryStatus st = IVORY_ERR_IO;
    wb_lock(wb);
    if (kind == SCSI_DEV_CDROM) {
        st = api->scsi_wd33c93_attach_cdrom(&wb->host.board->scsi, tid, path);
    } else if (kind == SCSI_DEV_TAPE) {
        st = api->scsi_wd33c93_attach_tape(&wb->host.board->scsi, tid, path, ro);
    } else {
        st = api->scsi_wd33c93_attach_disk(&wb->host.board->scsi, tid, path, ro);
    }
    if (st == IVORY_OK) {
        if (wb->host.dbg) {
            snprintf(wb->host.dbg->scsi_base_paths[tid],
                     sizeof(wb->host.dbg->scsi_base_paths[tid]), "%s", path);
            wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
        }
        if (wb->host.cfg && tid < EMU_MACHINE_MAX_SCSI) {
            wb->host.cfg->scsi[tid].kind = kind;
            snprintf(wb->host.cfg->scsi[tid].path,
                     sizeof(wb->host.cfg->scsi[tid].path), "%s", path);
            wb->host.cfg->scsi[tid].read_only = ro;
            wb->host.cfg->scsi[tid].overlay_enabled = false;
            wb->host.cfg->scsi[tid].overlay_path[0] = '\0';
            wb->setup_scsi[tid] = wb->host.cfg->scsi[tid];
        }
        if (wb->host.con && (kind == SCSI_DEV_CDROM || kind == SCSI_DEV_TAPE)) {
            sdl_console_set_media_label(wb->host.con, tid, path);
        }
    }
    wb_unlock(wb);

    if (st == IVORY_OK) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Attached target %u: %s", (unsigned)tid, path_basename(path));
        wb_set_status(wb, msg);
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "ERR attaching target %u: %s",
                 (unsigned)tid, debug_ctl_status_name(st));
        wb_set_status(wb, msg);
    }
}

void ui_detach_media_target(UiWorkbench *wb, uint8_t tid) {
    const IvoryCoreApi *api = (wb && wb->host.core_loader) ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board || tid >= WD33C93_MAX_TARGETS) {
        return;
    }
    wb_lock(wb);
    api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
    if (wb->host.dbg) {
        wb->host.dbg->scsi_base_paths[tid][0] = '\0';
        wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
    }
    if (wb->host.cfg && tid < EMU_MACHINE_MAX_SCSI) {
        wb->host.cfg->scsi[tid].kind = SCSI_DEV_NONE;
        wb->host.cfg->scsi[tid].path[0] = '\0';
        wb->host.cfg->scsi[tid].overlay_enabled = false;
        wb->host.cfg->scsi[tid].overlay_path[0] = '\0';
        wb->host.cfg->scsi[tid].read_only = false;
        wb->setup_scsi[tid] = wb->host.cfg->scsi[tid];
    }
    if (wb->host.con) {
        sdl_console_set_media_label(wb->host.con, tid, NULL);
    }
    wb_unlock(wb);
    char msg[128];
    snprintf(msg, sizeof(msg), "Detached SCSI target %u", (unsigned)tid);
    wb_set_status(wb, msg);
}

void ui_apply_setup_scsi_live(UiWorkbench *wb) {
    if (!wb || !wb->host.cfg) {
        return;
    }
    wb_stage_setup_to_cfg(wb);
    const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
    if (!api || !wb->host.board) {
        wb_set_status(wb, "Staged SCSI config (will apply on Power On)");
        return;
    }

    char first_err[256] = "";
    wb_lock(wb);
    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        const EmuMachineScsiCfg *sc = &wb->host.cfg->scsi[tid];
        const ScsiDiskTarget *live = &wb->host.board->scsi.targets[tid];
        const char *live_base = wb->host.dbg ? wb->host.dbg->scsi_base_paths[tid] : "";
        const char *live_ovl = wb->host.dbg ? wb->host.dbg->scsi_overlay_paths[tid] : "";

        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            if (live->attached) {
                api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
            }
            if (wb->host.dbg) {
                wb->host.dbg->scsi_base_paths[tid][0] = '\0';
                wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid, NULL);
            }
            continue;
        }

        bool unchanged = live->attached &&
                         live->kind == sc->kind &&
                         live->read_only == sc->read_only &&
                         live->overlay_enabled == sc->overlay_enabled &&
                         strcmp(live_base, sc->path) == 0 &&
                         (!sc->overlay_enabled || strcmp(live_ovl, sc->overlay_path) == 0);
        if (unchanged) {
            continue;
        }

        if (live->attached) {
            api->scsi_wd33c93_detach_target(&wb->host.board->scsi, tid);
        }
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                st = api->scsi_wd33c93_attach_disk_overlay(&wb->host.board->scsi, tid, sc->path, ovl);
            } else {
                st = api->scsi_wd33c93_attach_disk(&wb->host.board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            st = api->scsi_wd33c93_attach_cdrom(&wb->host.board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            st = api->scsi_wd33c93_attach_tape(&wb->host.board->scsi, tid, sc->path, sc->read_only);
        }

        if (st == IVORY_OK) {
            if (wb->host.dbg) {
                snprintf(wb->host.dbg->scsi_base_paths[tid],
                         sizeof(wb->host.dbg->scsi_base_paths[tid]), "%s", sc->path);
                if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
                    snprintf(wb->host.dbg->scsi_overlay_paths[tid],
                             sizeof(wb->host.dbg->scsi_overlay_paths[tid]), "%s", sc->overlay_path);
                } else {
                    wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
                }
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid,
                    (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) ? sc->path : NULL);
            }
        } else {
            if (wb->host.dbg) {
                wb->host.dbg->scsi_base_paths[tid][0] = '\0';
                wb->host.dbg->scsi_overlay_paths[tid][0] = '\0';
            }
            if (wb->host.con) {
                sdl_console_set_media_label(wb->host.con, tid, NULL);
            }
            if (first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "SCSI ID %u: %s",
                         (unsigned)tid, debug_ctl_status_name(st));
            }
        }
    }
    /* Apply IO0 ESDI drives 1..7 live */
    if (api->merlin_esdi_attach_disk && api->merlin_esdi_detach_disk) {
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &wb->host.cfg->esdi[i];
            uint8_t did = (uint8_t)(i + 1U);
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                api->merlin_esdi_detach_disk(wb->host.board, 0U, did);
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = ec->overlay_path[0] ? ec->overlay_path : NULL;
                st = api->merlin_esdi_attach_disk_overlay(wb->host.board, 0U, 0U, did,
                                                          ec->path, ovl);
            } else {
                st = api->merlin_esdi_attach_disk(wb->host.board, 0U, 0U, did,
                                                  ec->path, ec->read_only);
            }
            if (st != IVORY_OK && first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "IO0 ESDI %u: %s",
                         (unsigned)did, debug_ctl_status_name(st));
            }
        }
    }
    /* Apply IO1 SCSI & IO1 ESDI when I/O Boards >= 2 */
    if (wb->host.cfg->io_boards >= 2U && api->merlin_io_enable_slot) {
        (void)api->merlin_io_enable_slot(wb->host.board, 1U, true);
        for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
            const EmuMachineScsiCfg *sc = &wb->host.cfg->io1_scsi[tid];
            if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (sc->kind == SCSI_DEV_DISK) {
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = sc->overlay_path[0] ? sc->overlay_path : NULL;
                    st = api->merlin_io_attach_scsi_disk_overlay(wb->host.board, 1U, tid,
                                                                 sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    st = api->merlin_io_attach_scsi_disk(wb->host.board, 1U, tid,
                                                         sc->path, sc->read_only);
                }
            } else if (sc->kind == SCSI_DEV_CDROM && api->merlin_io_attach_scsi_cdrom) {
                st = api->merlin_io_attach_scsi_cdrom(wb->host.board, 1U, tid, sc->path);
            } else if (sc->kind == SCSI_DEV_TAPE && api->merlin_io_attach_scsi_tape) {
                st = api->merlin_io_attach_scsi_tape(wb->host.board, 1U, tid,
                                                     sc->path, sc->read_only);
            }
            if (st != IVORY_OK && first_err[0] == '\0') {
                snprintf(first_err, sizeof(first_err), "IO1 SCSI %u: %s",
                         (unsigned)tid, debug_ctl_status_name(st));
            }
        }
        if (api->merlin_esdi_attach_disk && api->merlin_esdi_detach_disk) {
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &wb->host.cfg->io1_esdi[i];
                uint8_t did = (uint8_t)(i + 1U);
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    api->merlin_esdi_detach_disk(wb->host.board, 1U, did);
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = ec->overlay_path[0] ? ec->overlay_path : NULL;
                    st = api->merlin_esdi_attach_disk_overlay(wb->host.board, 1U, 0U, did,
                                                              ec->path, ovl);
                } else {
                    st = api->merlin_esdi_attach_disk(wb->host.board, 1U, 0U, did,
                                                      ec->path, ec->read_only);
                }
                if (st != IVORY_OK && first_err[0] == '\0') {
                    snprintf(first_err, sizeof(first_err), "IO1 ESDI %u: %s",
                             (unsigned)did, debug_ctl_status_name(st));
                }
            }
        }
    }
    wb_unlock(wb);

    wb->confirm_commit_tid = -1;
    wb->confirm_reset_tid = -1;
    wb_set_status(wb, first_err[0] ? first_err : "Applied disk assignments (SCSI & ESDI)");
}

void wb_emit_slb_cb(void *ctx, uint16_t slb_packet) {
    UiWorkbench *wb = (UiWorkbench *)ctx;
    if (!wb) {
        return;
    }
    if (wb->host.emit_slb_packet) {
        wb->host.emit_slb_packet(wb->host.host_ctx, slb_packet);
        return;
    }
    if (wb->host.board && wb->host.core_loader && wb->host.core_loader->api) {
        wb_lock(wb);
        wb->host.core_loader->api->console_hw_push_key(&wb->host.board->console, slb_packet);
        wb->host.board->dma_service_pending |= 0x01U;
        wb_unlock(wb);
        if (wb->host.request_wake) {
            wb->host.request_wake(wb->host.host_ctx);
        }
    }
}


void wb_start_clipboard_typing(UiWorkbench *wb) {
    if (!wb) {
        return;
    }
    if (wb_powered_off(wb)) {
        wb_set_status(wb, "Cannot type clipboard: machine is powered off");
        return;
    }
    if (wb->host.dbg && wb->host.dbg->paused) {
        wb_set_status(wb, "Cannot type clipboard: machine is paused");
        return;
    }
    char clip[4096];
    size_t clip_len = 0U;
    if (!sdl_console_clipboard_get(clip, sizeof(clip), &clip_len) || clip_len == 0U) {
        wb_set_status(wb, "Host clipboard is empty");
        return;
    }
    uint32_t delay_ms = (wb->prefs.clipboard_delay_ms >= 5U && wb->prefs.clipboard_delay_ms <= 500U)
                            ? wb->prefs.clipboard_delay_ms
                            : UI_CLIPBOARD_DEFAULT_DELAY_MS;
    size_t queued = ui_clipboard_typer_start(&wb->clip_typer, clip, clip_len, delay_ms);
    if (queued == 0U) {
        wb_set_status(wb, "Clipboard contains no typeable ASCII characters");
    } else {
        char msg[128];
        snprintf(msg, sizeof(msg), "Typing clipboard (%zu events)...", queued);
        wb_set_status(wb, msg);
    }
}

bool wb_open_machine_config(UiWorkbench *wb, const char *path) {
    if (!wb || !path || path[0] == '\0') {
        return false;
    }
    char err[256] = "";
    EmuScriptCtx *sc = (wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
    if (sc && emu_script_eval_file(sc, path, err, sizeof(err))) {
        if (wb->host.active_config_path && wb->host.active_config_path_cap > 0U) {
            snprintf(wb->host.active_config_path, wb->host.active_config_path_cap, "%s", path);
        }
        if (wb->host.unconfigured) {
            *wb->host.unconfigured = false;
        }
        wb_sync_setup_from_cfg(wb);
        wb_sync_net_serial_from_cfg(wb);
        const char *mname = (wb->host.cfg && wb->host.cfg->name[0]) ? wb->host.cfg->name : NULL;
        emu_prefs_add_recent(&wb->prefs, path, mname);
        (void)emu_prefs_save(&wb->prefs, NULL);
        char msg[256];
        snprintf(msg, sizeof(msg), "Loaded config: %.200s", path_basename(path));
        wb_set_status(wb, msg);
        return true;
    }
    wb_set_status(wb, err[0] ? err : "Failed to load .scm");
    return false;
}

void ui_drain_dialog_result(UiWorkbench *wb) {
    if (!wb || !wb->dlg_mb) {
        return;
    }
    UiDialogPurpose purpose = DLG_NONE;
    uint8_t tid = 0U;
    char path[1024];
    bool ready = false;

    ui_dlg_mu_ensure();
    emu_mutex_lock(&g_ui_dlg_mu);
    if (wb->dlg_mb->result_ready) {
        ready = true;
        purpose = wb->dlg_mb->purpose;
        tid = wb->dlg_mb->target_id;
        snprintf(path, sizeof(path), "%s", wb->dlg_mb->path);
        wb->dlg_mb->result_ready = false;
        wb->dlg_mb->purpose = DLG_NONE;
        wb->dlg_mb->path[0] = '\0';
    }
    emu_mutex_unlock(&g_ui_dlg_mu);

    if (!ready) {
        return;
    }

    char err[256] = "";
    switch (purpose) {
    case DLG_OPEN_CONFIG: {
        (void)wb_open_machine_config(wb, path);
        break;
    }
    case DLG_SAVE_CONFIG_AS:
        wb_stage_setup_to_cfg(wb);
        if (wb->host.cfg && emu_script_save_machine_config(wb->host.cfg, path, err, sizeof(err))) {
            if (wb->host.active_config_path && wb->host.active_config_path_cap > 0U) {
                snprintf(wb->host.active_config_path, wb->host.active_config_path_cap, "%s", path);
            }
            emu_prefs_add_recent(&wb->prefs, path,
                                wb->host.cfg->name[0] ? wb->host.cfg->name : NULL);
            (void)emu_prefs_save(&wb->prefs, NULL);
            wb_set_status(wb, "Saved machine config");
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to save config");
        }
        break;

    case DLG_BROWSE_ROM: {
        snprintf(wb->buf_rom_path, sizeof(wb->buf_rom_path), "%.511s", path);
        /* Picking the 115988 low chip auto-fills its 115989 sibling. */
        char hi[512];
        if (ifep_guess_rom_hi_path(wb->buf_rom_path, hi, sizeof(hi))) {
            snprintf(wb->buf_rom_hi_path, sizeof(wb->buf_rom_hi_path), "%.511s", hi);
        } else {
            wb->buf_rom_hi_path[0] = '\0';
        }
        break;
    }
    case DLG_BROWSE_ROM_HI:
        snprintf(wb->buf_rom_hi_path, sizeof(wb->buf_rom_hi_path), "%.511s", path);
        break;
    case DLG_BROWSE_KERNEL:
        snprintf(wb->buf_kernel_path, sizeof(wb->buf_kernel_path), "%.511s", path);
        break;
    case DLG_BROWSE_NVRAM:
        snprintf(wb->buf_nvram_path, sizeof(wb->buf_nvram_path), "%.511s", path);
        break;
    case DLG_SETUP_SCSI_PATH: {
        uint8_t bus = (uint8_t)((tid >> 4) & 0x03U);
        uint8_t idx = (uint8_t)(tid & 0x0FU);
        EmuMachineScsiCfg *arr = (bus == 0U) ? wb->setup_scsi
                               : (bus == 1U) ? wb->setup_esdi
                               : (bus == 2U) ? wb->setup_io1_scsi
                                             : wb->setup_io1_esdi;
        uint8_t lim = (bus == 1U || bus == 3U) ? (uint8_t)EMU_MACHINE_MAX_ESDI
                                               : (uint8_t)EMU_MACHINE_MAX_SCSI;
        if (idx < lim) {
            EmuMachineScsiCfg *sc = &arr[idx];
            snprintf(sc->path, sizeof(sc->path), "%.511s", path);
            if (bus == 1U || bus == 3U) {
                sc->kind = SCSI_DEV_DISK;
            } else if (sc->kind == SCSI_DEV_NONE) {
                sc->kind = infer_scsi_kind_for_path(idx, sc->path);
                if (sc->kind == SCSI_DEV_CDROM) {
                    sc->read_only = true;
                    sc->overlay_enabled = false;
                }
            }
            if ((bus == 2U || bus == 3U) && wb->setup_io_boards < 2) {
                wb->setup_io_boards = 2;
            }
        }
        break;
    }
    case DLG_SETUP_SCSI_OVERLAY: {
        uint8_t bus = (uint8_t)((tid >> 4) & 0x03U);
        uint8_t idx = (uint8_t)(tid & 0x0FU);
        EmuMachineScsiCfg *arr = (bus == 0U) ? wb->setup_scsi
                               : (bus == 1U) ? wb->setup_esdi
                               : (bus == 2U) ? wb->setup_io1_scsi
                                             : wb->setup_io1_esdi;
        uint8_t lim = (bus == 1U || bus == 3U) ? (uint8_t)EMU_MACHINE_MAX_ESDI
                                               : (uint8_t)EMU_MACHINE_MAX_SCSI;
        if (idx < lim) {
            EmuMachineScsiCfg *sc = &arr[idx];
            snprintf(sc->overlay_path, sizeof(sc->overlay_path), "%.511s", path);
            sc->overlay_enabled = true;
            sc->read_only = false;
        }
        break;
    }

    case DLG_ATTACH_DISK:
        ui_attach_media_target(wb, tid, SCSI_DEV_DISK, path, false);
        break;
    case DLG_ATTACH_CDROM:
        ui_attach_media_target(wb, tid, SCSI_DEV_CDROM, path, true);
        break;
    case DLG_ATTACH_TAPE_RW:
        ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, false);
        break;
    case DLG_ATTACH_TAPE_RO:
        ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, true);
        break;
    case DLG_CREATE_TAPE:
        if (fep_tools_create_tape(path, err, sizeof(err)) == IVORY_OK) {
            ui_attach_media_target(wb, tid, SCSI_DEV_TAPE, path, false);
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create tape");
        }
        break;
    case DLG_CREATE_FEPFS: {
        uint32_t mb = 256U;
        (void)parse_u32_auto(wb->buf_create_mb, &mb);
        if (mb < 8U) {
            mb = 256U;
        }
        if (fep_tools_create_fepfs(path, (uint64_t)mb, err, sizeof(err)) == IVORY_OK) {
            wb_set_status(wb, "Created FEPFS disk image");
            if (wb->chk_attach_t0) {
                EmuMachineScsiCfg *sc0 = &wb->setup_scsi[0];
                sc0->kind = SCSI_DEV_DISK;
                snprintf(sc0->path, sizeof(sc0->path), "%.511s", path);
                sc0->read_only = false;
                sc0->overlay_enabled = false;
                sc0->overlay_path[0] = '\0';
                if (wb->host.cfg) {
                    wb->host.cfg->scsi[0] = *sc0;
                }
                if (wb->host.core_loader && wb->host.core_loader->api && wb->host.board) {
                    ui_attach_media_target(wb, 0U, SCSI_DEV_DISK, path, false);
                }
            }
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create FEPFS disk");
        }
        break;
    }
    case DLG_CREATE_BLANK: {
        uint32_t mb = 256U;
        (void)parse_u32_auto(wb->buf_create_mb, &mb);
        if (mb < 1U) {
            mb = 256U;
        }
        if (fep_tools_create_blank(path, (uint64_t)mb, err, sizeof(err)) == IVORY_OK) {
            wb_set_status(wb, "Created blank raw disk image");
        } else {
            wb_set_status(wb, err[0] ? err : "Failed to create blank disk");
        }
        break;
    }
    case DLG_CONVERT_SRC:
        snprintf(wb->buf_convert_src, sizeof(wb->buf_convert_src), "%.511s", path);
        ui_launch_dialog(wb, DLG_CONVERT_DST, 0U, true, k_disk_filters, 2);
        break;
    case DLG_CONVERT_DST: {
        memset(&wb->convert_res, 0, sizeof(wb->convert_res));
        if (fep_tools_convert_macivory_ex(wb->buf_convert_src, path, NULL,
                                          &wb->convert_res, err, sizeof(err)) == IVORY_OK) {
            if (wb->convert_res.count > 1U) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Converted %zu MacIvory FEP volumes (%s, ...)",
                         wb->convert_res.count,
                         path_basename(wb->convert_res.paths[0]));
                wb_set_status(wb, msg);
            } else {
                char msg[256];
                snprintf(msg, sizeof(msg), "Converted MacIvory image -> %.180s",
                         path_basename(wb->convert_res.count ? wb->convert_res.paths[0] : path));
                wb_set_status(wb, msg);
            }
        } else {
            wb_set_status(wb, err[0] ? err : "MacIvory conversion failed");
        }
        break;
    }
    case DLG_INSPECT_IMG:
        memset(&wb->probe_info, 0, sizeof(wb->probe_info));
        wb->probe_mac_vol_count = 0U;
        if (fep_tools_probe(path, &wb->probe_info, err, sizeof(err)) == IVORY_OK) {
            wb->has_probe_info = true;
            snprintf(wb->probe_path, sizeof(wb->probe_path), "%.511s", path);
            if (wb->probe_info.format == FEP_IMG_MACIVORY_APM ||
                wb->probe_info.format == FEP_IMG_MACIVORY_HFS) {
                char verr[128] = "";
                (void)fep_tools_list_macivory_volumes(path, wb->probe_mac_vols, 32U,
                                                      &wb->probe_mac_vol_count,
                                                      verr, sizeof(verr));
            }
            wb_set_status(wb, "Inspected image");
        } else {
            wb->has_probe_info = false;
            wb_set_status(wb, err[0] ? err : "Probe failed");
        }
        break;
    case DLG_LOAD_SCRIPT: {
        EmuScriptCtx *sc = (wb->host.script_ctx) ? *wb->host.script_ctx : NULL;
        if (sc && emu_script_eval_file(sc, path, err, sizeof(err))) {
            wb_set_status(wb, "Loaded script .scm");
        } else {
            wb_set_status(wb, err[0] ? err : "Script load failed");
        }
        break;
    }
    case DLG_SAVE_SNAP:
        if (wb->host.save_snapshot) {
            if (wb->host.save_snapshot(wb->host.host_ctx, path, err, sizeof(err))) {
                wb_set_status(wb, "Snapshot saved");
            } else {
                wb_set_status(wb, err[0] ? err : "Snapshot save failed");
            }
        } else if (wb->host.cpu && wb->host.board && wb->host.mem) {
            const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
            wb_lock(wb);
            IvoryStatus st = ivory_snap_save_file(path, wb->host.cpu, wb->host.mem,
                                                  wb->host.board, wb->host.ckpts, api);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Snapshot saved" : "Snapshot save failed");
        }
        break;
    case DLG_LOAD_SNAP:
        if (wb->host.load_snapshot) {
            if (wb->host.load_snapshot(wb->host.host_ctx, path, err, sizeof(err))) {
                wb_set_status(wb, "Snapshot loaded");
            } else {
                wb_set_status(wb, err[0] ? err : "Snapshot load failed");
            }
        } else if (wb->host.cpu && wb->host.board && wb->host.mem) {
            const IvoryCoreApi *api = wb->host.core_loader ? wb->host.core_loader->api : NULL;
            wb_lock(wb);
            IvoryStatus st = ivory_snap_load_file(path, wb->host.cpu, wb->host.mem,
                                                  wb->host.board, wb->host.ckpts, api);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Snapshot loaded" : "Snapshot load failed");
        }
        break;
    case DLG_SAVE_SCREENSHOT:
        if (wb->host.take_screenshot) {
            if (wb->host.take_screenshot(wb->host.host_ctx, path, true, err, sizeof(err))) {
                wb_set_status(wb, "Screenshot saved");
            } else {
                wb_set_status(wb, err[0] ? err : "Screenshot failed");
            }
        } else if (wb->host.con && wb->host.mem) {
            wb_lock(wb);
            IvoryStatus st = debug_ctl_dump_panel_ppm(path, wb->host.con, wb->host.mem, false);
            wb_unlock(wb);
            wb_set_status(wb, (st == IVORY_OK) ? "Screenshot saved" : "Screenshot failed");
        }
        break;
    case DLG_BROWSE_VIDEO_REC: {
        char y4m_path[512];
        ui_video_format_y4m_path(path, y4m_path, sizeof(y4m_path));
        snprintf(wb->buf_video_path, sizeof(wb->buf_video_path), "%s", y4m_path);
        char msg[256];
        snprintf(msg, sizeof(msg), "Video output: %.200s", path_basename(y4m_path));
        wb_set_status(wb, msg);
        break;
    }
    case DLG_START_VIDEO_REC:
        ui_video_start_recording(wb, path);
        break;
    case DLG_SAVE_BUG_REPORT: {
        char zip_path[1040];
        if (str_ends_with_ci(path, ".zip")) {
            snprintf(zip_path, sizeof(zip_path), "%s", path);
        } else {
            snprintf(zip_path, sizeof(zip_path), "%.1024s.zip", path);
        }
        if (ui_workbench_save_bug_report(wb, zip_path, err, sizeof(err))) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Saved bug dump: %.200s", path_basename(zip_path));
            wb_set_status(wb, msg);
        } else {
            wb_set_status(wb, err[0] ? err : "Bug dump failed");
        }
        break;
    }
    case DLG_WIZ_PARENT_DIR:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_PARENT_DIR, path);
        break;
    case DLG_WIZ_EXISTING_DISK:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_EXISTING_DISK, path);
        break;
    case DLG_WIZ_ROM_LOW:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_ROM_LOW, path);
        break;
    case DLG_WIZ_ROM_HI:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_ROM_HI, path);
        break;
    case DLG_WIZ_KERNEL:
        ui_wizard_apply_browse_result(&wb->wizard, UI_WIZ_BROWSE_KERNEL, path);
        break;
    case DLG_FT_VIDEO_IN_FILE:
        if (wb->host.reconfigure_ft_video_in) {
            if (wb->host.reconfigure_ft_video_in(wb->host.host_ctx, path, err, sizeof(err))) {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "Video-in: %.140s", path_basename(path));
                wb->ft_panel.status_is_error = false;
                wb_set_status(wb, wb->ft_panel.status_msg);
            } else {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "%.159s", err[0] ? err : "Video-in open failed");
                wb->ft_panel.status_is_error = true;
                wb_set_status(wb, wb->ft_panel.status_msg);
            }
        }
        break;
    case DLG_FT_VIDEO_OUT_FILE: {
        char y4m_path[512];
        ui_video_format_y4m_path(path, y4m_path, sizeof(y4m_path));
        snprintf(wb->ft_panel.vout_spec_buf, sizeof(wb->ft_panel.vout_spec_buf),
                 "%.255s", y4m_path);
        if (wb->host.reconfigure_ft_video_out) {
            if (wb->host.reconfigure_ft_video_out(wb->host.host_ctx, y4m_path, err, sizeof(err))) {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "Video-out: %.140s", path_basename(y4m_path));
                wb->ft_panel.status_is_error = false;
                wb_set_status(wb, wb->ft_panel.status_msg);
            } else {
                snprintf(wb->ft_panel.status_msg, sizeof(wb->ft_panel.status_msg),
                         "%.159s", err[0] ? err : "Video-out start failed");
                wb->ft_panel.status_is_error = true;
                wb_set_status(wb, wb->ft_panel.status_msg);
            }
        }
        break;
    }
    case DLG_FT_COLOR_SCREENSHOT: {
        char ppm_path[1040];
        if (str_ends_with_ci(path, ".ppm")) {
            snprintf(ppm_path, sizeof(ppm_path), "%s", path);
        } else {
            snprintf(ppm_path, sizeof(ppm_path), "%.1024s.ppm", path);
        }
        if (wb->host.save_color_screenshot) {
            if (wb->host.save_color_screenshot(wb->host.host_ctx, ppm_path, err, sizeof(err))) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Color screenshot: %.200s", path_basename(ppm_path));
                wb_set_status(wb, msg);
            } else {
                wb_set_status(wb, err[0] ? err : "Color screenshot failed");
            }
        }
        break;
    }
    default:
        break;
    }
}


int ui_btn_w(const mu_Context *ctx, const char *label, int min_w) {
    int w = ui_text_width(ctx->style->font, label, -1) + 18;
    return (w > min_w) ? w : min_w;
}

static float ui_snap_phys(float logical_coord, float scale) {
    if (scale <= 0.0f) {
        return logical_coord;
    }
    float p = logical_coord * scale;
    int pi = (p >= 0.0f) ? (int)(p + 0.5f) : (int)(p - 0.5f);
    return (float)pi / scale;
}

void ui_flush_mu_commands(UiWorkbench *wb, SDL_Renderer *r) {
    if (!wb || !r) {
        return;
    }
    if (wb->atlas_renderer != r) {
        for (int i = 0; i < 4; i++) {
            if (wb->atlas_tex[i]) {
                SDL_DestroyTexture(wb->atlas_tex[i]);
                wb->atlas_tex[i] = NULL;
            }
        }
        wb->atlas_renderer = r;
        wb->atlas_tex[0] = ui_build_atlas_texture(r, &k_ui_font_normal_atlas);
        wb->atlas_tex[1] = ui_build_atlas_texture(r, &k_ui_font_large_atlas);
        wb->atlas_tex[2] = ui_build_atlas_texture(r, &k_ui_font_normal_2x_atlas);
        wb->atlas_tex[3] = ui_build_atlas_texture(r, &k_ui_font_large_2x_atlas);
    }

    float sx = 1.0f;
    float sy = 1.0f;
    (void)SDL_GetRenderScale(r, &sx, &sy);
    bool use_2x = (sx > 1.05f || sy > 1.05f);

    int font_idx = wb->large_font ? 1 : 0;
    const UiFontAtlas *at = wb->large_font
                                ? (use_2x ? &k_ui_font_large_2x_atlas : &k_ui_font_large_atlas)
                                : (use_2x ? &k_ui_font_normal_2x_atlas : &k_ui_font_normal_atlas);
    SDL_Texture *tex = wb->atlas_tex[font_idx + (use_2x ? 2 : 0)];
    if (!tex) {
        at = wb->large_font ? &k_ui_font_large_atlas : &k_ui_font_normal_atlas;
        tex = wb->atlas_tex[font_idx];
    }

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    mu_Command *cmd = NULL;
    while (mu_next_command(&wb->mu, &cmd)) {
        switch (cmd->type) {
        case MU_COMMAND_CLIP:
            if (cmd->clip.rect.w >= 0x1000000 || cmd->clip.rect.h >= 0x1000000) {
                SDL_SetRenderClipRect(r, NULL);
            } else {
                SDL_Rect cr = {
                    cmd->clip.rect.x,
                    cmd->clip.rect.y,
                    cmd->clip.rect.w,
                    cmd->clip.rect.h
                };
                SDL_SetRenderClipRect(r, &cr);
            }
            break;

        case MU_COMMAND_RECT: {
            SDL_FRect fr = {
                (float)cmd->rect.rect.x,
                (float)cmd->rect.rect.y,
                (float)cmd->rect.rect.w,
                (float)cmd->rect.rect.h
            };
            SDL_SetRenderDrawColor(r, cmd->rect.color.r, cmd->rect.color.g,
                                   cmd->rect.color.b, cmd->rect.color.a);
            SDL_RenderFillRect(r, &fr);
            break;
        }

        case MU_COMMAND_TEXT:
            if (tex) {
                const UiFontAtlas *cmd_at = ui_font_from_mu(cmd->text.font);
                bool cmd_large = (cmd_at == &k_ui_font_large_atlas ||
                                  cmd_at == &k_ui_font_large_2x_atlas);
                const UiFontAtlas *render_at = cmd_large
                                                   ? (use_2x ? &k_ui_font_large_2x_atlas
                                                             : &k_ui_font_large_atlas)
                                                   : (use_2x ? &k_ui_font_normal_2x_atlas
                                                             : &k_ui_font_normal_atlas);
                SDL_Texture *cmd_tex = wb->atlas_tex[(cmd_large ? 1 : 0) + (use_2x ? 2 : 0)];
                if (!cmd_tex) {
                    cmd_tex = wb->atlas_tex[cmd_large ? 1 : 0];
                    render_at = cmd_large ? &k_ui_font_large_atlas : &k_ui_font_normal_atlas;
                }
                if (!cmd_tex) {
                    cmd_tex = tex;
                    render_at = at;
                }
                float inv = (render_at->pixel_scale > 1)
                                ? (1.0f / (float)render_at->pixel_scale)
                                : 1.0f;
                SDL_SetTextureColorMod(cmd_tex, cmd->text.color.r, cmd->text.color.g,
                                       cmd->text.color.b);
                SDL_SetTextureAlphaMod(cmd_tex, cmd->text.color.a);
                int pen_x = cmd->text.pos.x;
                int pen_y = cmd->text.pos.y;
                for (const char *p = cmd->text.str; *p != '\0'; p++) {
                    unsigned char ch = (unsigned char)*p;
                    size_t gidx = (ch >= 0x20U && ch <= 0x7EU) ? (size_t)(ch - 0x20U) : 0U;
                    const UiFontGlyph *lg = &cmd_at->glyphs[gidx];
                    const UiFontGlyph *rg = &render_at->glyphs[gidx];
                    if (rg->w > 0U && rg->h > 0U) {
                        SDL_FRect src = {
                            (float)rg->x, (float)rg->y, (float)rg->w, (float)rg->h
                        };
                        float dx = (float)pen_x + (float)rg->xoff * inv;
                        float dy = (float)pen_y + (float)rg->yoff * inv;
                        if (use_2x) {
                            dx = ui_snap_phys(dx, sx);
                            dy = ui_snap_phys(dy, sy);
                        }
                        SDL_FRect dst = {
                            dx,
                            dy,
                            (float)rg->w * inv,
                            (float)rg->h * inv
                        };
                        SDL_RenderTexture(r, cmd_tex, &src, &dst);
                    }
                    pen_x += (int)lg->advance;
                }
            }
            break;

        case MU_COMMAND_ICON:
            if (tex && cmd->icon.id >= MU_ICON_CLOSE && cmd->icon.id < MU_ICON_MAX) {
                const UiFontIcon *ic = &at->icons[cmd->icon.id - MU_ICON_CLOSE];
                float inv = (at->pixel_scale > 1) ? (1.0f / (float)at->pixel_scale) : 1.0f;
                float iw = (float)ic->w * inv;
                float ih = (float)ic->h * inv;
                SDL_FRect src = {
                    (float)ic->x, (float)ic->y, (float)ic->w, (float)ic->h
                };
                float ix = (float)cmd->icon.rect.x + ((float)cmd->icon.rect.w - iw) * 0.5f;
                float iy = (float)cmd->icon.rect.y + ((float)cmd->icon.rect.h - ih) * 0.5f;
                if (use_2x) {
                    ix = ui_snap_phys(ix, sx);
                    iy = ui_snap_phys(iy, sy);
                }
                SDL_FRect dst = { ix, iy, iw, ih };
                SDL_SetTextureColorMod(tex, cmd->icon.color.r, cmd->icon.color.g,
                                       cmd->icon.color.b);
                SDL_SetTextureAlphaMod(tex, cmd->icon.color.a);
                SDL_RenderTexture(r, tex, &src, &dst);
            }
            break;

        default:
            break;
        }
    }
    SDL_SetRenderClipRect(r, NULL);
}

