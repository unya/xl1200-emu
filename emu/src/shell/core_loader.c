/*
 * SPDX-License-Identifier: MIT
 *
 * core_loader.c — Hot-Reloadable libivory_core (.so / .dll) Dynamic Loader
 *
 * From-scratch C11 portable dynamic loader with unique temp-file copy
 * (<temp_dir>/ivory-core-<pid>-<gen>.<ext>) so rebuilds of libivory_core
 * are always freshly mapped and ABI-validated before swapping out the
 * previously active emulator core. Always unloads the previous handle
 * before unlinking its temporary image (required on Windows).
 */

#include "emu_os.h"
#include "ivory_core_api.h"

_Static_assert(IVORY_CORE_ABI_VERSION == 6U, "core_loader expects Ivory Core ABI v6");

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#  include <sys/stat.h>
#endif

/* Process-wide monotonic ID so multiple IvoryCoreLoader instances in the same
 * process never overwrite each other's dlopen()-mapped temporary core images. */
static uint32_t g_core_tmp_seq = 0U;

static void set_err(char *err_buf, size_t err_cap, const char *fmt, ...) {
    if (!err_buf || err_cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err_buf, err_cap, fmt, ap);
    va_end(ap);
}

static bool file_is_readable(const char *path) {
    if (!path || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

static bool resolve_default_core_path(char *out, size_t out_cap) {
    if (!out || out_cap == 0U) {
        return false;
    }

    const char *env_core = getenv("IVORY_CORE_SO");
    if (env_core && env_core[0] != '\0' && file_is_readable(env_core)) {
        int w = snprintf(out, out_cap, "%s", env_core);
        if (w > 0 && (size_t)w < out_cap) {
            return true;
        }
    }

    char exe_dir[512];
    if (emu_exe_dir(exe_dir, sizeof(exe_dir))) {
        int w = snprintf(out, out_cap, "%s/%s", exe_dir, IVORY_CORE_FILENAME);
        if (w > 0 && (size_t)w < out_cap && file_is_readable(out)) {
            return true;
        }
        /* Support linux-bundle where /proc/self/exe is <root>/lib/ld-linux*.so.* */
        w = snprintf(out, out_cap, "%s/../bin/%s", exe_dir, IVORY_CORE_FILENAME);
        if (w > 0 && (size_t)w < out_cap && file_is_readable(out)) {
            return true;
        }
    }

    static const char *const k_fallbacks[] = {
#if defined(_WIN32)
        "emu/build-win/" IVORY_CORE_FILENAME,
        "build-win/" IVORY_CORE_FILENAME,
        "./" IVORY_CORE_FILENAME
#else
        "emu/build/" IVORY_CORE_FILENAME,
        "build/" IVORY_CORE_FILENAME,
        "./" IVORY_CORE_FILENAME
#endif
    };
    for (size_t i = 0U; i < sizeof(k_fallbacks) / sizeof(k_fallbacks[0]); i++) {
        if (file_is_readable(k_fallbacks[i])) {
            int w = snprintf(out, out_cap, "%s", k_fallbacks[i]);
            if (w > 0 && (size_t)w < out_cap) {
                return true;
            }
        }
    }

    /* Fall back to canonical path for error reporting */
    (void)snprintf(out, out_cap, "%s", k_fallbacks[0]);
    return false;
}

static bool copy_core_file(const char *src_path, const char *dst_path,
                           char *err_buf, size_t err_cap) {
    FILE *in_fp = fopen(src_path, "rb");
    if (!in_fp) {
        set_err(err_buf, err_cap, "cannot open '%s': %s", src_path, strerror(errno));
        return false;
    }

    FILE *out_fp = fopen(dst_path, "wb");
    if (!out_fp) {
        int saved = errno;
        fclose(in_fp);
        set_err(err_buf, err_cap, "cannot create temp '%s': %s", dst_path, strerror(saved));
        return false;
    }

    uint8_t buf[65536];
    bool ok = true;
    for (;;) {
        size_t r = fread(buf, 1U, sizeof(buf), in_fp);
        if (r > 0U) {
            if (fwrite(buf, 1U, r, out_fp) != r) {
                set_err(err_buf, err_cap, "write '%s' failed: %s", dst_path, strerror(errno));
                ok = false;
                break;
            }
        }
        if (r < sizeof(buf)) {
            if (ferror(in_fp)) {
                set_err(err_buf, err_cap, "read '%s' failed: %s", src_path, strerror(errno));
                ok = false;
            }
            break;
        }
    }

    fclose(in_fp);
    if (fclose(out_fp) != 0 && ok) {
        set_err(err_buf, err_cap, "close '%s' failed: %s", dst_path, strerror(errno));
        ok = false;
    }
#if !defined(_WIN32)
    if (ok && chmod(dst_path, 0755) != 0) {
        set_err(err_buf, err_cap, "chmod '%s' failed: %s", dst_path, strerror(errno));
        ok = false;
    }
#endif
    if (!ok) {
        (void)emu_unlink_file(dst_path);
    }
    return ok;
}

static bool validate_core_api(const IvoryCoreApi *api, char *err_buf, size_t err_cap) {
    if (!api) {
        set_err(err_buf, err_cap, "ivory_core_get_api() returned NULL");
        return false;
    }
    if (api->abi_version != IVORY_CORE_ABI_VERSION) {
        set_err(err_buf, err_cap, "ABI version mismatch: got %u, expected %u",
                api->abi_version, IVORY_CORE_ABI_VERSION);
        return false;
    }
    if (api->struct_size != (uint32_t)sizeof(IvoryCoreApi)) {
        set_err(err_buf, err_cap, "IvoryCoreApi struct_size mismatch: got %u, expected %zu",
                api->struct_size, sizeof(IvoryCoreApi));
        return false;
    }
    if (api->cpu_size != (uint32_t)sizeof(IvoryCpu)) {
        set_err(err_buf, err_cap, "IvoryCpu size mismatch: got %u, expected %zu",
                api->cpu_size, sizeof(IvoryCpu));
        return false;
    }
    if (api->mem_size != (uint32_t)sizeof(IvoryMem)) {
        set_err(err_buf, err_cap, "IvoryMem size mismatch: got %u, expected %zu",
                api->mem_size, sizeof(IvoryMem));
        return false;
    }
    if (api->board_size != (uint32_t)sizeof(MerlinBoard)) {
        set_err(err_buf, err_cap, "MerlinBoard size mismatch: got %u, expected %zu",
                api->board_size, sizeof(MerlinBoard));
        return false;
    }
    if (api->ft_ctx_version == 0U || api->ft_ctx_size == 0U) {
        set_err(err_buf, err_cap, "IvoryCoreApi invalid FrameThrower ctx metadata (v%u/%uB)",
                api->ft_ctx_version, api->ft_ctx_size);
        return false;
    }
    if (!api->ivory_mem_init || !api->ivory_mem_destroy || !api->ivory_mem_peek_pma ||
        !api->ivory_mem_peek_vma || !api->ivory_cpu_init || !api->ivory_cpu_reset ||
        !api->ivory_cpu_step || !api->ivory_cpu_run || !api->merlin_init ||
        !api->merlin_destroy || !api->merlin_set_identity || !api->merlin_tick ||
        !api->merlin_us_until_next_timer_irq || !api->merlin_refresh_irq_cache ||
        !api->console_hw_push_key || !api->console_hw_push_mouse ||
        !api->console_hw_set_serial_callbacks || !api->scsi_wd33c93_export_overlay ||
        !api->scsi_wd33c93_import_overlay || !api->eth_82586_set_callbacks ||
        !api->eth_82586_close || !api->vme_bus_reset || !api->vme_bus_register ||
        !api->vme_bus_unregister || !api->vme_bus_slot_count ||
        !api->vme_bus_get_slot_info || !api->vme_bus_get_display_info ||
        !api->vme_bus_render_rgba || !api->vme_bus_rebind_ops ||
        !api->vme_univision_attach || !api->vme_univision_set_sync_size ||
        !api->vme_ivpv_attach || !api->vme_ivpv_set_callbacks ||
        !api->vme_ivpv_push_mouse_abs || !api->vme_ivpv_raise_irq ||
        !api->vme_ivpv_set_rpc_status || !api->vme_ivpv_complete_clip_op ||
        !api->vme_ivpv_notify_clip_changed || !api->vme_ivpv_get_ctrl ||
        !api->vme_ivpv_get_status || !api->vme_ivpv_save_state ||
        !api->vme_ivpv_load_state || !api->vme_ivfb_attach ||
        !api->vme_ivfb_head_count || !api->vme_ivfb_save_state ||
        !api->vme_ivfb_load_state || !api->vme_framethrower_attach ||
        !api->vme_framethrower_set_sync_size || !api->vme_framethrower_serialize ||
        !api->vme_framethrower_deserialize || !api->vme_framethrower_get_status ||
        !api->vme_framethrower_attach_config || !api->vme_framethrower_validate ||
        !api->vme_framethrower_has_active_lle || !api->vme_framethrower_ctx_meta ||
        !api->vme_framethrower_ckpt_ctrl_size || !api->vme_framethrower_ckpt_save_ctrl ||
        !api->vme_framethrower_ckpt_validate_ctrl || !api->vme_framethrower_ckpt_restore_ctrl ||
        !api->vme_framethrower_ckpt_page_count || !api->vme_framethrower_ckpt_take_dirty_mask ||
        !api->vme_framethrower_ckpt_read_page || !api->vme_framethrower_ckpt_write_page ||
        !api->vme_framethrower_ckpt_mark_all_dirty || !api->vme_framethrower_ckpt_post_restore ||
        !api->vme_framethrower_get_board_status || !api->vme_framethrower_get_board_regs ||
        !api->vme_framethrower_get_hazards || !api->vme_framethrower_get_switch_log ||
        !api->vme_framethrower_disasm_asq || !api->vme_framethrower_disasm_words ||
        !api->vme_framethrower_read_spad || !api->vme_framethrower_debug_step ||
        !api->vme_framethrower_step_cycles) {
        set_err(err_buf, err_cap, "IvoryCoreApi missing required function pointers");
        return false;
    }
    return true;
}

void ivory_core_loader_init_static(IvoryCoreLoader *loader, const IvoryCoreApi *api) {
    if (!loader) {
        return;
    }
    memset(loader, 0, sizeof(*loader));
    loader->api = api;
    loader->owned_dl = false;
}

IvoryStatus ivory_core_loader_open(IvoryCoreLoader *loader, const char *so_path,
                                   char *err_buf, size_t err_cap) {
    if (!loader) {
        set_err(err_buf, err_cap, "invalid NULL loader");
        return IVORY_ERR_INVALID_ARG;
    }
    memset(loader, 0, sizeof(*loader));
    return ivory_core_loader_reload(loader, so_path, err_buf, err_cap);
}

IvoryStatus ivory_core_loader_reload_checked(IvoryCoreLoader *loader,
                                             const char *so_path_or_null,
                                             const MerlinBoard *board_or_null,
                                             char *err_buf, size_t err_cap) {
    if (!loader) {
        set_err(err_buf, err_cap, "invalid NULL loader");
        return IVORY_ERR_INVALID_ARG;
    }
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }

    char resolved_src[512];
    if (so_path_or_null && so_path_or_null[0] != '\0') {
        int w = snprintf(resolved_src, sizeof(resolved_src), "%s", so_path_or_null);
        if (w <= 0 || (size_t)w >= sizeof(resolved_src)) {
            set_err(err_buf, err_cap, "core library path too long");
            return IVORY_ERR_INVALID_ARG;
        }
    } else if (loader->source_path[0] != '\0') {
        snprintf(resolved_src, sizeof(resolved_src), "%s", loader->source_path);
    } else {
        (void)resolve_default_core_path(resolved_src, sizeof(resolved_src));
    }

    char tmp_dir[384];
    if (!emu_temp_dir(tmp_dir, sizeof(tmp_dir))) {
        snprintf(tmp_dir, sizeof(tmp_dir), ".");
    }

    uint32_t next_gen = loader->generation + 1U;
    uint32_t seq      = __atomic_add_fetch(&g_core_tmp_seq, 1U, __ATOMIC_RELAXED);
    char tmp_path[512];
    int tw = snprintf(tmp_path, sizeof(tmp_path), "%s/ivory-core-%u-%u-%u%s",
                      tmp_dir, (unsigned)emu_pid(), seq, next_gen, IVORY_CORE_EXT);
    if (tw <= 0 || (size_t)tw >= sizeof(tmp_path)) {
        set_err(err_buf, err_cap, "temp path overflow");
        return IVORY_ERR_INVALID_ARG;
    }

    if (!copy_core_file(resolved_src, tmp_path, err_buf, err_cap)) {
        return IVORY_ERR_IO;
    }

    void *handle = emu_dlopen(tmp_path);
    if (!handle) {
        char derr[256];
        emu_dlerror_str(derr, sizeof(derr));
        set_err(err_buf, err_cap, "emu_dlopen('%s') failed: %s", resolved_src, derr);
        (void)emu_unlink_file(tmp_path);
        return IVORY_ERR_IO;
    }

    union {
        void             *ptr;
        IvoryCoreGetApiFn fn;
    } sym;
    sym.ptr = emu_dlsym(handle, "ivory_core_get_api");
    if (sym.ptr == NULL) {
        char derr[256];
        emu_dlerror_str(derr, sizeof(derr));
        set_err(err_buf, err_cap, "emu_dlsym('ivory_core_get_api') failed: %s", derr);
        emu_dlclose(handle);
        (void)emu_unlink_file(tmp_path);
        return IVORY_ERR_BAD_FORMAT;
    }

    const IvoryCoreApi *new_api = sym.fn();
    if (!validate_core_api(new_api, err_buf, err_cap)) {
        emu_dlclose(handle);
        (void)emu_unlink_file(tmp_path);
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Pre-unload FrameThrower context layout guard: abort before unloading old core */
    if (board_or_null != NULL && loader->api != NULL &&
        loader->api->vme_framethrower_ctx_meta != NULL) {
        uint32_t live_ver = 0U;
        uint32_t live_size = 0U;
        if (loader->api->vme_framethrower_ctx_meta(board_or_null, &live_ver, &live_size)) {
            if (new_api->ft_ctx_version != live_ver || new_api->ft_ctx_size != live_size) {
                set_err(err_buf, err_cap,
                        "FrameThrower ctx mismatch (live v%u/%uB vs new v%u/%uB); reload aborted",
                        live_ver, live_size, new_api->ft_ctx_version, new_api->ft_ctx_size);
                emu_dlclose(handle);
                (void)emu_unlink_file(tmp_path);
                return IVORY_ERR_BAD_FORMAT;
            }
        }
    }

    /* Validation passed — unload previous handle BEFORE deleting temp image (Win32 lock rule) */
    bool was_loaded = (loader->dl_handle != NULL);
    if (loader->owned_dl && loader->dl_handle != NULL) {
        emu_dlclose(loader->dl_handle);
        loader->dl_handle = NULL;
    }
    if (loader->active_tmp_path[0] != '\0') {
        (void)emu_unlink_file(loader->active_tmp_path);
        loader->active_tmp_path[0] = '\0';
    }

    loader->dl_handle = handle;
    loader->owned_dl = true;
    loader->api = new_api;
    loader->generation = next_gen;
    if (was_loaded) {
        loader->reload_count++;
    }
    snprintf(loader->source_path, sizeof(loader->source_path), "%s", resolved_src);
    snprintf(loader->active_tmp_path, sizeof(loader->active_tmp_path), "%s", tmp_path);

    return IVORY_OK;
}

IvoryStatus ivory_core_loader_reload(IvoryCoreLoader *loader, const char *so_path_or_null,
                                     char *err_buf, size_t err_cap) {
    return ivory_core_loader_reload_checked(loader, so_path_or_null, NULL, err_buf, err_cap);
}

void ivory_core_loader_close(IvoryCoreLoader *loader) {
    if (!loader) {
        return;
    }
    if (loader->owned_dl && loader->dl_handle != NULL) {
        emu_dlclose(loader->dl_handle);
    }
    if (loader->active_tmp_path[0] != '\0') {
        (void)emu_unlink_file(loader->active_tmp_path);
    }
    memset(loader, 0, sizeof(*loader));
}
