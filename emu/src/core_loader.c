#define _POSIX_C_SOURCE 200809L

/*
 * core_loader.c — Hot-Reloadable libivory_core.so Dynamic Loader
 *
 * Clean-room C11 POSIX dlopen/dlsym loader with unique temp-file copy
 * (/tmp/ivory-core-<pid>-<gen>.so) so rebuilds of build/libivory_core.so
 * are always freshly mapped and ABI-validated before swapping out the
 * previously active emulator core.
 */

#include "ivory_core_api.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_err(char *err_buf, size_t err_cap, const char *fmt, ...) {
    if (!err_buf || err_cap == 0U) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(err_buf, err_cap, fmt, ap);
    va_end(ap);
}

static bool resolve_default_core_path(char *out, size_t out_cap) {
    if (!out || out_cap == 0U) {
        return false;
    }

    char exe_path[512];
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1U);
    if (n > 0) {
        exe_path[(size_t)n] = '\0';
        char *slash = strrchr(exe_path, '/');
        if (slash) {
            *slash = '\0';
            int w = snprintf(out, out_cap, "%s/libivory_core.so", exe_path);
            if (w > 0 && (size_t)w < out_cap && access(out, R_OK) == 0) {
                return true;
            }
        }
    }

    static const char *const k_fallbacks[] = {
        "emu/build/libivory_core.so",
        "build/libivory_core.so",
        "./libivory_core.so"
    };
    for (size_t i = 0U; i < sizeof(k_fallbacks) / sizeof(k_fallbacks[0]); i++) {
        if (access(k_fallbacks[i], R_OK) == 0) {
            int w = snprintf(out, out_cap, "%s", k_fallbacks[i]);
            if (w > 0 && (size_t)w < out_cap) {
                return true;
            }
        }
    }

    /* Fall back to canonical path for error reporting */
    (void)snprintf(out, out_cap, "emu/build/libivory_core.so");
    return false;
}

static bool copy_so_file(const char *src_path, const char *dst_path,
                         char *err_buf, size_t err_cap) {
    int in_fd = open(src_path, O_RDONLY);
    if (in_fd < 0) {
        set_err(err_buf, err_cap, "cannot open '%s': %s", src_path, strerror(errno));
        return false;
    }

    int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out_fd < 0) {
        int saved = errno;
        close(in_fd);
        set_err(err_buf, err_cap, "cannot create temp '%s': %s", dst_path, strerror(saved));
        return false;
    }

    uint8_t buf[65536];
    bool ok = true;
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r == 0) {
            break;
        }
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            set_err(err_buf, err_cap, "read '%s' failed: %s", src_path, strerror(errno));
            ok = false;
            break;
        }
        size_t off = 0U;
        while (off < (size_t)r) {
            ssize_t w = write(out_fd, buf + off, (size_t)r - off);
            if (w > 0) {
                off += (size_t)w;
            } else if (w < 0 && errno == EINTR) {
                continue;
            } else {
                set_err(err_buf, err_cap, "write '%s' failed: %s", dst_path, strerror(errno));
                ok = false;
                break;
            }
        }
        if (!ok) {
            break;
        }
    }

    if (ok && chmod(dst_path, 0755) != 0) {
        set_err(err_buf, err_cap, "chmod '%s' failed: %s", dst_path, strerror(errno));
        ok = false;
    }

    close(in_fd);
    if (close(out_fd) != 0 && ok) {
        set_err(err_buf, err_cap, "close '%s' failed: %s", dst_path, strerror(errno));
        ok = false;
    }
    if (!ok) {
        (void)unlink(dst_path);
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
    if (!api->ivory_mem_init || !api->ivory_mem_destroy || !api->ivory_mem_peek_pma ||
        !api->ivory_mem_peek_vma || !api->ivory_cpu_init || !api->ivory_cpu_reset ||
        !api->ivory_cpu_step || !api->ivory_cpu_run || !api->merlin_init ||
        !api->merlin_tick || !api->merlin_us_until_next_timer_irq ||
        !api->merlin_refresh_irq_cache || !api->console_hw_push_key ||
        !api->console_hw_push_mouse || !api->scsi_wd33c93_export_overlay ||
        !api->scsi_wd33c93_import_overlay || !api->eth_82586_close) {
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

IvoryStatus ivory_core_loader_reload(IvoryCoreLoader *loader, const char *so_path_or_null,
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
            set_err(err_buf, err_cap, "core .so path too long");
            return IVORY_ERR_INVALID_ARG;
        }
    } else if (loader->source_path[0] != '\0') {
        snprintf(resolved_src, sizeof(resolved_src), "%s", loader->source_path);
    } else {
        (void)resolve_default_core_path(resolved_src, sizeof(resolved_src));
    }

    uint32_t next_gen = loader->generation + 1U;
    char tmp_path[512];
    int tw = snprintf(tmp_path, sizeof(tmp_path), "/tmp/ivory-core-%ld-%u.so",
                      (long)getpid(), next_gen);
    if (tw <= 0 || (size_t)tw >= sizeof(tmp_path)) {
        set_err(err_buf, err_cap, "temp path overflow");
        return IVORY_ERR_INVALID_ARG;
    }

    if (!copy_so_file(resolved_src, tmp_path, err_buf, err_cap)) {
        return IVORY_ERR_IO;
    }

    (void)dlerror();
    void *handle = dlopen(tmp_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *derr = dlerror();
        set_err(err_buf, err_cap, "dlopen('%s') failed: %s",
                resolved_src, derr ? derr : "unknown error");
        (void)unlink(tmp_path);
        return IVORY_ERR_IO;
    }

    union {
        void             *ptr;
        IvoryCoreGetApiFn fn;
    } sym;
    (void)dlerror();
    sym.ptr = dlsym(handle, "ivory_core_get_api");
    const char *sym_err = dlerror();
    if (sym_err != NULL || sym.ptr == NULL) {
        set_err(err_buf, err_cap, "dlsym('ivory_core_get_api') failed: %s",
                sym_err ? sym_err : "NULL symbol");
        dlclose(handle);
        (void)unlink(tmp_path);
        return IVORY_ERR_BAD_FORMAT;
    }

    const IvoryCoreApi *new_api = sym.fn();
    if (!validate_core_api(new_api, err_buf, err_cap)) {
        dlclose(handle);
        (void)unlink(tmp_path);
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Validation passed — swap out previous core cleanly */
    bool was_loaded = (loader->dl_handle != NULL);
    if (loader->owned_dl && loader->dl_handle != NULL) {
        dlclose(loader->dl_handle);
        loader->dl_handle = NULL;
    }
    if (loader->active_tmp_path[0] != '\0') {
        (void)unlink(loader->active_tmp_path);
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

void ivory_core_loader_close(IvoryCoreLoader *loader) {
    if (!loader) {
        return;
    }
    if (loader->owned_dl && loader->dl_handle != NULL) {
        dlclose(loader->dl_handle);
    }
    if (loader->active_tmp_path[0] != '\0') {
        (void)unlink(loader->active_tmp_path);
    }
    loader->dl_handle = NULL;
    loader->api = NULL;
    loader->owned_dl = false;
    loader->active_tmp_path[0] = '\0';
}
