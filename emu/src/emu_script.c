/*
 * SPDX-License-Identifier: MIT
 *
 * emu_script.c — Vendored s7 Scheme Machine Configuration, Hook Dispatch &
 *                Pure-Scheme call/cc Cooperative Workbench
 *
 * From-scratch C11 implementation. Strictly Main-Thread-owned: emu_thread never
 * calls any s7_* function. Callers invoke emu_script_* without holding
 * state_mu; C primitives acquire host->lock_state() / host->unlock_state()
 * briefly around emulator state access.
 */

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_script.h"
#include "ivory_video_in.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"

#include "../vendor/s7/s7.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EMU_SCRIPT_MAX_ACTIONS 64U
#define EMU_SCRIPT_DEFAULT_SLICE UINT64_C(50000)
#define EMU_SCRIPT_DEFAULT_MAX_STEPS UINT64_C(50000000)

struct EmuScriptCtx {
    s7_scheme      *s7;
    EmuScriptHost  *host;
    char            base_dir[512];
    EmuScriptAction actions[EMU_SCRIPT_MAX_ACTIONS];
    size_t          num_actions;
    UiSoftKeyDef    soft_keys[EMU_SCRIPT_MAX_SOFT_KEYS];
    size_t          num_soft_keys;
    char            last_error[512];
    bool            has_error;
};

/* ========================================================================== *
 * Internal Helpers: Locking, Host Access, Path & String Utilities            *
 * ========================================================================== */

static EmuScriptCtx *ctx_from_s7(s7_scheme *sc) {
    s7_pointer sym = s7_make_symbol(sc, "*emu-%ctx*");
    s7_pointer val = s7_let_ref(sc, s7_rootlet(sc), sym);
    if (s7_is_c_pointer(val)) {
        return (EmuScriptCtx *)s7_c_pointer(val);
    }
    return NULL;
}

static void host_lock(const EmuScriptHost *h) {
    if (h && h->lock_state) {
        h->lock_state(h->host_ctx);
    }
}

static void host_unlock(const EmuScriptHost *h) {
    if (h && h->unlock_state) {
        h->unlock_state(h->host_ctx);
    }
}

static const IvoryCoreApi *host_api(const EmuScriptHost *h) {
    if (!h) {
        return NULL;
    }
    if (h->get_api) {
        return h->get_api(h->host_ctx);
    }
    if (h->dbg && h->dbg->core) {
        return h->dbg->core->api;
    }
    return NULL;
}

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, cap, "%s", src);
}

static void set_err(char *err_buf, size_t err_cap, const char *msg) {
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "%s", msg ? msg : "unknown error");
    }
}

static bool ascii_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool is_abs_path(const char *p) {
    if (!p || p[0] == '\0') {
        return false;
    }
    if (p[0] == '/' || p[0] == '\\') {
        return true;
    }
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '/' || p[2] == '\\')) {
        return true;
    }
    return false;
}

static void extract_dirname(const char *path, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    out[0] = '\0';
    if (!path || path[0] == '\0') {
        return;
    }
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    const char *sep = slash;
    if (bslash && (!sep || bslash > sep)) {
        sep = bslash;
    }
    if (!sep) {
        return;
    }
    size_t len = (size_t)(sep - path);
    if (len == 0U) {
        safe_copy(out, cap, "/");
        return;
    }
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(out, path, len);
    out[len] = '\0';
}

static void resolve_cfg_path(const char *base_dir, const char *raw, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if (!raw || raw[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (is_abs_path(raw) || !base_dir || base_dir[0] == '\0') {
        safe_copy(out, cap, raw);
        return;
    }
    size_t blen = strlen(base_dir);
    bool has_sep = (base_dir[blen - 1U] == '/' || base_dir[blen - 1U] == '\\');
    if (has_sep) {
        snprintf(out, cap, "%s%s", base_dir, raw);
    } else {
        snprintf(out, cap, "%s/%s", base_dir, raw);
    }
}

static const char *sym_or_kw_name(s7_scheme *sc, s7_pointer obj) {
    if (s7_is_keyword(obj)) {
        return s7_symbol_name(s7_keyword_to_symbol(sc, obj));
    }
    if (s7_is_symbol(obj)) {
        const char *s = s7_symbol_name(obj);
        return (s && s[0] == ':') ? (s + 1) : s;
    }
    if (s7_is_string(obj)) {
        const char *s = s7_string(obj);
        return (s && s[0] == ':') ? (s + 1) : s;
    }
    return NULL;
}

static bool kw_eq(s7_scheme *sc, s7_pointer obj, const char *name) {
    const char *s = sym_or_kw_name(sc, obj);
    return s != NULL && ascii_ieq(s, name);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static bool parse_mac_str(const char *s, uint8_t out_mac[6]) {
    if (!s || strlen(s) != 17U) {
        return false;
    }
    char sep = s[2];
    if (sep != ':' && sep != '-') {
        return false;
    }
    for (size_t i = 0U; i < 6U; i++) {
        size_t off = i * 3U;
        int hi = hex_nibble(s[off]);
        int lo = hex_nibble(s[off + 1U]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        if (i < 5U && s[off + 2U] != sep) {
            return false;
        }
        out_mac[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
    int64_t yy = y - (m <= 2U ? 1 : 0);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400;
    int64_t mm = (int64_t)m;
    int64_t doy = (153 * (mm + (mm > 2 ? -3 : 9)) + 2) / 5 + (int64_t)d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* ========================================================================== *
 * EmuMachineConfig Defaults & (define-machine ...) Parser                    *
 * ========================================================================== */

void emu_machine_config_init_defaults(EmuMachineConfig *cfg) {
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    safe_copy(cfg->name, sizeof(cfg->name), "XL1200");
    cfg->identity.main_serial = 1200U;
    cfg->identity.main_mfg_days = 3650U;
    cfg->identity.io0_serial = 1200U;
    cfg->identity.io0_part_number = UINT32_C(170082);
    cfg->identity.io0_mfg_rev = 1U;
    cfg->identity.io0_func_rev = 1U;
    cfg->identity.io0_minor_rev = 0U;
    cfg->identity.io0_mfg_days = 3650U;
    cfg->identity.monitor_type = 0U;
    cfg->identity.mac_addr[0] = 0x08U;
    cfg->identity.mac_addr[1] = 0x00U;
    cfg->identity.mac_addr[2] = 0x05U;
    cfg->identity.mac_addr[3] = 0x00U;
    cfg->identity.mac_addr[4] = 0x00U;
    cfg->identity.mac_addr[5] = 0x01U;
    cfg->identity.eco_reg = 0U;
    cfg->identity.rtc_offset_sec = 0;
    cfg->identity.update_rtc_offset = false;
    cfg->has_custom_mac = false;
    cfg->has_machine_def = false;

    cfg->ram_mw = 8U;
    cfg->realtime_clock = true;
    cfg->clock_pref = EMU_CLOCK_AUTO;
    cfg->idle_yield = true;
    cfg->overscan_trim = true;
    cfg->keymap_id = (uint32_t)IVORY_KEYMAP_XL1200;
    cfg->mouse_capture = true;

    cfg->net_mode = ETH_BACKEND_NONE;
    safe_copy(cfg->net_cidr, sizeof(cfg->net_cidr), "10.0.2.0/24");
    cfg->net_chaos_addr[0] = '\0';
    safe_copy(cfg->serial_a, sizeof(cfg->serial_a), "none");
    safe_copy(cfg->serial_b, sizeof(cfg->serial_b), "none");
    safe_copy(cfg->serial_console, sizeof(cfg->serial_console), "none");
    cfg->io_boards = 1U;
    cfg->debug_local = true;
    cfg->ckpt_interval = 0U;
    cfg->ckpt_max = 16U;
    cfg->ckpt_ttl = 0U;
    cfg->vme_univision = false;
    cfg->univision_width = UNIVISION_DEFAULT_WIDTH;
    cfg->univision_height = UNIVISION_DEFAULT_HEIGHT;
    cfg->vme_ivpv = false;
    cfg->audio_enabled = true;
    cfg->audio_volume = XL1200_AUDIO_DEFAULT_VOLUME;
    cfg->vme_framethrower = false;
    cfg->framethrower_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
    cfg->framethrower_mode = (int)FT_MODE_AUTO;
    cfg->framethrower_strict = false;
    cfg->framethrower_fpu = false;
    cfg->framethrower_avp_mask = 0U;
    cfg->framethrower_video_in[0] = '\0';
    cfg->framethrower_video_out[0] = '\0';
    cfg->color_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->univision_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->framethrower_base_addr = UINT32_C(0xFFFFFFFF);
    cfg->color_primary = false;
    cfg->color_headless = false;
    cfg->vme_ivfb = false;
    cfg->ivfb_heads = 1U;
    cfg->pv_host_dir[0] = '\0';
    cfg->pv_rpc_socket[0] = '\0';
}

static bool parse_color_spec_str(const char *s, bool *out_uni, bool *out_ft,
                                 uint32_t *out_base,
                                 bool *out_has_ft_boards, uint8_t *out_ft_boards) {
    if (!s || s[0] == '\0') {
        return false;
    }
    const char *colon = strchr(s, ':');
    size_t klen = colon ? (size_t)(colon - s) : strlen(s);
    bool is_none = (klen == 4U && ascii_ieq(s, "none")) ||
                   (klen == 3U && (s[0] == 'o' || s[0] == 'O') && ascii_ieq(s, "off"));
    if (is_none && !colon) {
        *out_uni = false;
        *out_ft = false;
        *out_base = UINT32_C(0xFFFFFFFF);
        if (out_has_ft_boards) {
            *out_has_ft_boards = false;
        }
        if (out_ft_boards) {
            *out_ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
        }
        return true;
    }
    char kind[32];
    if (klen == 0U || klen >= sizeof(kind)) {
        return false;
    }
    memcpy(kind, s, klen);
    kind[klen] = '\0';
    bool uni = false;
    bool ft = false;
    if (ascii_ieq(kind, "univision") || ascii_ieq(kind, "udc3400") || ascii_ieq(kind, "udc-3400")) {
        uni = true;
    } else if (ascii_ieq(kind, "framethrower") || ascii_ieq(kind, "ft") || ascii_ieq(kind, "photon")) {
        ft = true;
    } else {
        return false;
    }
    uint32_t base = UINT32_C(0xFFFFFFFF);
    bool has_ft_boards = false;
    uint8_t ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
    if (colon) {
        if (uni) {
            const char *bstr = colon + 1;
            if (bstr[0] == '\0' || bstr[0] == '+' || bstr[0] == '-' || isspace((unsigned char)bstr[0])) {
                return false;
            }
            errno = 0;
            char *endp = NULL;
            unsigned long long parsed = strtoull(bstr, &endp, 16);
            if (errno != 0 || !endp || endp == bstr || *endp != '\0' || parsed > UINT32_MAX) {
                return false;
            }
            base = (uint32_t)parsed;
        } else {
            bool seen_base = false;
            const char *p = colon + 1;
            int ntok = 0;
            while (true) {
                if (*p == '\0' || ntok >= 2) {
                    return false;
                }
                const char *next = strchr(p, ':');
                size_t tlen = next ? (size_t)(next - p) : strlen(p);
                if (tlen == 0U || tlen >= 32U) {
                    return false;
                }
                char tok[32];
                memcpy(tok, p, tlen);
                tok[tlen] = '\0';
                if (ascii_ieq(tok, "1b")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_1;
                } else if (ascii_ieq(tok, "4b")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_4;
                } else if (ascii_ieq(tok, "auto")) {
                    if (has_ft_boards) {
                        return false;
                    }
                    has_ft_boards = true;
                    ft_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
                } else {
                    if (seen_base || tok[0] == '+' || tok[0] == '-' || isspace((unsigned char)tok[0])) {
                        return false;
                    }
                    errno = 0;
                    char *endp = NULL;
                    unsigned long long parsed = strtoull(tok, &endp, 16);
                    if (errno != 0 || !endp || endp == tok || *endp != '\0' || parsed > UINT32_MAX) {
                        return false;
                    }
                    seen_base = true;
                    base = (uint32_t)parsed;
                }
                ntok++;
                if (!next) {
                    break;
                }
                p = next + 1;
            }
        }
    }
    *out_uni = uni;
    *out_ft = ft;
    *out_base = base;
    if (out_has_ft_boards) {
        *out_has_ft_boards = has_ft_boards;
    }
    if (out_ft_boards) {
        *out_ft_boards = ft_boards;
    }
    return true;
}

static bool parse_scsi_entry(s7_scheme *sc, EmuScriptCtx *ctx, EmuMachineConfig *cfg,
                             s7_pointer entry) {
    if (!s7_is_pair(entry)) {
        return false;
    }
    s7_pointer p_id = s7_car(entry);
    s7_pointer rest = s7_cdr(entry);
    if (!s7_is_integer(p_id) || !s7_is_pair(rest)) {
        return false;
    }
    s7_int tid = s7_integer(p_id);
    if (tid < 0 || tid >= (s7_int)EMU_MACHINE_MAX_SCSI) {
        return false;
    }
    s7_pointer p_kind = s7_car(rest);
    rest = s7_cdr(rest);

    EmuMachineScsiCfg scfg;
    memset(&scfg, 0, sizeof(scfg));
    if (kw_eq(sc, p_kind, "none")) {
        scfg.kind = SCSI_DEV_NONE;
        cfg->scsi[tid] = scfg;
        return true;
    } else if (kw_eq(sc, p_kind, "disk")) {
        scfg.kind = SCSI_DEV_DISK;
        scfg.read_only = true;
    } else if (kw_eq(sc, p_kind, "cdrom")) {
        scfg.kind = SCSI_DEV_CDROM;
        scfg.read_only = true;
    } else if (kw_eq(sc, p_kind, "tape")) {
        scfg.kind = SCSI_DEV_TAPE;
        scfg.read_only = false;
    } else {
        return false;
    }

    if (!s7_is_pair(rest) || !s7_is_string(s7_car(rest))) {
        return false;
    }
    resolve_cfg_path(ctx->base_dir, s7_string(s7_car(rest)), scfg.path, sizeof(scfg.path));
    rest = s7_cdr(rest);

    while (s7_is_pair(rest)) {
        s7_pointer k = s7_car(rest);
        rest = s7_cdr(rest);
        if (!s7_is_pair(rest)) {
            return false;
        }
        s7_pointer v = s7_car(rest);
        rest = s7_cdr(rest);

        if (kw_eq(sc, k, "mode")) {
            if (kw_eq(sc, v, "ro")) {
                scfg.read_only = true;
                scfg.overlay_enabled = false;
            } else if (kw_eq(sc, v, "rw")) {
                scfg.read_only = false;
                scfg.overlay_enabled = false;
            } else if (kw_eq(sc, v, "overlay")) {
                scfg.read_only = false;
                scfg.overlay_enabled = true;
            } else {
                return false;
            }
        } else if (kw_eq(sc, k, "overlay")) {
            if (s7_is_string(v)) {
                scfg.overlay_enabled = true;
                scfg.read_only = false;
                resolve_cfg_path(ctx->base_dir, s7_string(v), scfg.overlay_path,
                                 sizeof(scfg.overlay_path));
            } else if (!s7_boolean(sc, v)) {
                scfg.overlay_path[0] = '\0';
            } else {
                return false;
            }
        } else if (kw_eq(sc, k, "read-only")) {
            scfg.read_only = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "slot")) {
            if (!s7_is_integer(v) || (s7_integer(v) != 0 && s7_integer(v) != 1)) {
                return false;
            }
            if (s7_integer(v) == 1) {
                cfg->io1_scsi[tid] = scfg;
                if (cfg->io_boards < 2U) {
                    cfg->io_boards = 2U;
                }
                return true;
            }
        } else {
            return false;
        }
    }

    cfg->scsi[tid] = scfg;
    return true;
}

static bool parse_esdi_entry(s7_scheme *sc, EmuScriptCtx *ctx, EmuMachineConfig *cfg,
                             s7_pointer entry) {
    if (!s7_is_pair(entry)) {
        return false;
    }
    s7_pointer p_id = s7_car(entry);
    s7_pointer rest = s7_cdr(entry);
    if (!s7_is_integer(p_id) || !s7_is_pair(rest)) {
        return false;
    }
    s7_int did = s7_integer(p_id);
    if (did < 1 || did > (s7_int)EMU_MACHINE_MAX_ESDI) {
        return false;
    }
    uint32_t idx = (uint32_t)(did - 1);
    uint32_t io_slot = 0U;

    EmuMachineScsiCfg scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.kind = SCSI_DEV_DISK;
    scfg.read_only = true;

    s7_pointer head = s7_car(rest);
    if (kw_eq(sc, head, "none")) {
        scfg.kind = SCSI_DEV_NONE;
        cfg->esdi[idx] = scfg;
        return true;
    }
    if (kw_eq(sc, head, "disk")) {
        rest = s7_cdr(rest);
        if (!s7_is_pair(rest)) {
            return false;
        }
        head = s7_car(rest);
    }
    if (!s7_is_string(head)) {
        return false;
    }
    resolve_cfg_path(ctx->base_dir, s7_string(head), scfg.path, sizeof(scfg.path));
    rest = s7_cdr(rest);

    while (s7_is_pair(rest)) {
        s7_pointer k = s7_car(rest);
        rest = s7_cdr(rest);
        if (!s7_is_pair(rest)) {
            return false;
        }
        s7_pointer v = s7_car(rest);
        rest = s7_cdr(rest);

        if (kw_eq(sc, k, "mode")) {
            if (kw_eq(sc, v, "ro")) {
                scfg.read_only = true;
                scfg.overlay_enabled = false;
            } else if (kw_eq(sc, v, "rw")) {
                scfg.read_only = false;
                scfg.overlay_enabled = false;
            } else if (kw_eq(sc, v, "overlay")) {
                scfg.read_only = false;
                scfg.overlay_enabled = true;
            } else {
                return false;
            }
        } else if (kw_eq(sc, k, "overlay")) {
            if (s7_is_string(v)) {
                scfg.overlay_enabled = true;
                scfg.read_only = false;
                resolve_cfg_path(ctx->base_dir, s7_string(v), scfg.overlay_path,
                                 sizeof(scfg.overlay_path));
            } else if (!s7_boolean(sc, v)) {
                scfg.overlay_path[0] = '\0';
            } else {
                return false;
            }
        } else if (kw_eq(sc, k, "read-only")) {
            scfg.read_only = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "slot")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > 1) {
                return false;
            }
            io_slot = (uint32_t)s7_integer(v);
        } else {
            return false;
        }
    }

    if (io_slot == 1U) {
        cfg->io1_esdi[idx] = scfg;
        if (cfg->io_boards < 2U) {
            cfg->io_boards = 2U;
        }
    } else {
        cfg->esdi[idx] = scfg;
    }
    return true;
}

static bool parse_serial_spec(s7_scheme *sc, EmuScriptCtx *ctx, s7_pointer val,
                              char *out, size_t cap) {
    if (s7_is_boolean(val) && !s7_boolean(sc, val)) {
        safe_copy(out, cap, "none");
        return true;
    }
    if (s7_is_string(val)) {
        const char *s = s7_string(val);
        if (strncmp(s, "file:", 5U) == 0 && s[5] != '\0') {
            char resolved[512];
            resolve_cfg_path(ctx->base_dir, s + 5, resolved, sizeof(resolved));
            size_t rlen = strlen(resolved);
            if (5U + rlen >= cap) {
                return false;
            }
            memcpy(out, "file:", 5U);
            memcpy(out + 5U, resolved, rlen + 1U);
        } else {
            safe_copy(out, cap, s);
        }
        return true;
    }
    if (!s7_is_pair(val)) {
        return false;
    }

    const char *mode = "none";
    const char *addr = "";
    const char *path = "";
    s7_pointer p = val;
    while (s7_is_pair(p)) {
        s7_pointer k = s7_car(p);
        p = s7_cdr(p);
        if (!s7_is_pair(p)) {
            return false;
        }
        s7_pointer v = s7_car(p);
        p = s7_cdr(p);
        if (kw_eq(sc, k, "mode")) {
            const char *m = sym_or_kw_name(sc, v);
            if (!m) {
                return false;
            }
            mode = m;
        } else if (kw_eq(sc, k, "addr")) {
            if (!s7_is_string(v)) {
                return false;
            }
            addr = s7_string(v);
        } else if (kw_eq(sc, k, "path")) {
            if (!s7_is_string(v)) {
                return false;
            }
            path = s7_string(v);
        } else {
            return false;
        }
    }

    if (ascii_ieq(mode, "none")) {
        safe_copy(out, cap, "none");
    } else if (ascii_ieq(mode, "script") || ascii_ieq(mode, "buffer")) {
        safe_copy(out, cap, "script");
    } else if (ascii_ieq(mode, "tcp-listen")) {
        snprintf(out, cap, "tcp-listen:%s", addr);
    } else if (ascii_ieq(mode, "tcp")) {
        snprintf(out, cap, "tcp:%s", addr);
    } else if (ascii_ieq(mode, "pipe")) {
        const char *tgt = (path[0] != '\0') ? path : addr;
        snprintf(out, cap, "pipe:%s", tgt);
    } else if (ascii_ieq(mode, "file")) {
        const char *tgt = (path[0] != '\0') ? path : addr;
        char resolved[512];
        resolve_cfg_path(ctx->base_dir, tgt, resolved, sizeof(resolved));
        size_t rlen = strlen(resolved);
        if (5U + rlen >= cap) {
            return false;
        }
        memcpy(out, "file:", 5U);
        memcpy(out + 5U, resolved, rlen + 1U);
    } else {
        return false;
    }
    return true;
}

static s7_pointer scm_define_machine(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cfg) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "define-machine: no host config attached")));
    }

    EmuMachineConfig tmp;
    emu_machine_config_init_defaults(&tmp);
    tmp.has_machine_def = true;

    s7_pointer p = args;
    while (s7_is_pair(p)) {
        s7_pointer k = s7_car(p);
        p = s7_cdr(p);
        if (!s7_is_pair(p)) {
            return s7_wrong_number_of_args_error(sc, "define-machine", args);
        }
        s7_pointer v = s7_car(p);
        p = s7_cdr(p);

        if (kw_eq(sc, k, "name")) {
            if (s7_is_string(v)) {
                safe_copy(tmp.name, sizeof(tmp.name), s7_string(v));
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :name", 0, v, "string");
            }
        } else if (kw_eq(sc, k, "serial")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > (s7_int)UINT32_MAX) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial", 0, v, "uint32");
            }
            tmp.identity.main_serial = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "mfg-days")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > 65535) {
                return s7_wrong_type_arg_error(sc, "define-machine :mfg-days", 0, v, "uint16");
            }
            tmp.identity.main_mfg_days = (uint16_t)s7_integer(v);
            tmp.identity.io0_mfg_days = (uint16_t)s7_integer(v);
        } else if (kw_eq(sc, k, "io-serial")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > (s7_int)UINT32_MAX) {
                return s7_wrong_type_arg_error(sc, "define-machine :io-serial", 0, v, "uint32");
            }
            tmp.identity.io0_serial = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "io-part")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > (s7_int)UINT32_MAX) {
                return s7_wrong_type_arg_error(sc, "define-machine :io-part", 0, v, "uint32");
            }
            tmp.identity.io0_part_number = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "io-rev")) {
            if (s7_list_length(sc, v) != 3) {
                return s7_wrong_type_arg_error(sc, "define-machine :io-rev", 0, v, "3-element list");
            }
            s7_pointer r0 = s7_car(v);
            s7_pointer r1 = s7_cadr(v);
            s7_pointer r2 = s7_caddr(v);
            if (!s7_is_integer(r0) || !s7_is_integer(r1) || !s7_is_integer(r2)) {
                return s7_wrong_type_arg_error(sc, "define-machine :io-rev", 0, v, "integer list");
            }
            tmp.identity.io0_mfg_rev = (uint8_t)s7_integer(r0);
            tmp.identity.io0_func_rev = (uint8_t)s7_integer(r1);
            tmp.identity.io0_minor_rev = (uint8_t)s7_integer(r2);
        } else if (kw_eq(sc, k, "eco")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > (s7_int)UINT32_MAX) {
                return s7_wrong_type_arg_error(sc, "define-machine :eco", 0, v, "uint32");
            }
            tmp.identity.eco_reg = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "monitor")) {
            if (kw_eq(sc, v, "philips")) {
                tmp.identity.monitor_type = 0U;
            } else if (kw_eq(sc, v, "sony")) {
                tmp.identity.monitor_type = 1U;
            } else if (s7_is_integer(v) && (s7_integer(v) == 0 || s7_integer(v) == 1)) {
                tmp.identity.monitor_type = (uint8_t)s7_integer(v);
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :monitor", 0, v, ":philips or :sony");
            }
        } else if (kw_eq(sc, k, "mac")) {
            if (!s7_is_string(v) || !parse_mac_str(s7_string(v), tmp.identity.mac_addr)) {
                return s7_wrong_type_arg_error(sc, "define-machine :mac", 0, v, "xx:xx:xx:xx:xx:xx");
            }
            tmp.has_custom_mac = true;
        } else if (kw_eq(sc, k, "nvram")) {
            if (s7_is_string(v)) {
                resolve_cfg_path(ctx->base_dir, s7_string(v), tmp.nvram_path, sizeof(tmp.nvram_path));
            } else if (!s7_boolean(sc, v)) {
                tmp.nvram_path[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :nvram", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "rtc-offset")) {
            if (!s7_is_integer(v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :rtc-offset", 0, v, "integer");
            }
            tmp.identity.rtc_offset_sec = (int64_t)s7_integer(v);
            tmp.identity.update_rtc_offset = true;
        } else if (kw_eq(sc, k, "ram-mw")) {
            if (!s7_is_integer(v) || s7_integer(v) <= 0 ||
                s7_integer(v) > (s7_int)IVORY_MERLIN_MAX_TOTAL_RAM_MW) {
                return s7_wrong_type_arg_error(sc, "define-machine :ram-mw", 0, v,
                                               "integer 1..776");
            }
            tmp.ram_mw = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "rom")) {
            /* "combined.dump" | '("115988-x.bin" "115989-x.bin") | #f */
            if (s7_is_string(v)) {
                resolve_cfg_path(ctx->base_dir, s7_string(v), tmp.rom_path, sizeof(tmp.rom_path));
                tmp.rom_hi_path[0] = '\0';
            } else if (s7_is_pair(v) && s7_list_length(sc, v) == 2 &&
                       s7_is_string(s7_car(v)) && s7_is_string(s7_cadr(v))) {
                resolve_cfg_path(ctx->base_dir, s7_string(s7_car(v)), tmp.rom_path,
                                 sizeof(tmp.rom_path));
                resolve_cfg_path(ctx->base_dir, s7_string(s7_cadr(v)), tmp.rom_hi_path,
                                 sizeof(tmp.rom_hi_path));
            } else if (!s7_boolean(sc, v)) {
                tmp.rom_path[0] = '\0';
                tmp.rom_hi_path[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :rom", 0, v,
                                               "string, list of 2 strings (low high), or #f");
            }
        } else if (kw_eq(sc, k, "autostart")) {
            tmp.autostart = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "vme-univision")) {
            tmp.vme_univision = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "vme-framethrower")) {
            tmp.vme_framethrower = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "color")) {
            if (s7_is_boolean(v) && !s7_boolean(sc, v)) {
                tmp.vme_univision = false;
                tmp.vme_framethrower = false;
                tmp.color_base_addr = UINT32_C(0xFFFFFFFF);
                tmp.univision_base_addr = UINT32_C(0xFFFFFFFF);
                tmp.framethrower_base_addr = UINT32_C(0xFFFFFFFF);
            } else if (s7_is_pair(v) && s7_list_length(sc, v) >= 1 && s7_list_length(sc, v) <= 2) {
                const char *cname = sym_or_kw_name(sc, s7_car(v));
                bool uni = false, ft = false;
                uint32_t base = UINT32_C(0xFFFFFFFF);
                bool has_ft_b = false;
                uint8_t ft_b = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
                if (!cname || !parse_color_spec_str(cname, &uni, &ft, &base, &has_ft_b, &ft_b)) {
                    return s7_wrong_type_arg_error(sc, "define-machine :color", 0, v,
                                                   ":none|:univision|:framethrower or '(board base)");
                }
                if (s7_list_length(sc, v) == 2) {
                    s7_pointer pb = s7_cadr(v);
                    if (!s7_is_integer(pb) || s7_integer(pb) < 0 || s7_integer(pb) > (s7_int)UINT32_MAX) {
                        return s7_wrong_type_arg_error(sc, "define-machine :color base", 0, pb, "uint32");
                    }
                    base = (uint32_t)s7_integer(pb);
                }
                if (!uni && !ft) {
                    tmp.vme_univision = false;
                    tmp.vme_framethrower = false;
                    tmp.color_base_addr = UINT32_C(0xFFFFFFFF);
                    tmp.univision_base_addr = UINT32_C(0xFFFFFFFF);
                    tmp.framethrower_base_addr = UINT32_C(0xFFFFFFFF);
                } else {
                    if (uni) {
                        tmp.vme_univision = true;
                        tmp.univision_base_addr = base;
                    }
                    if (ft) {
                        tmp.vme_framethrower = true;
                        tmp.framethrower_base_addr = base;
                    }
                    tmp.color_base_addr = base;
                }
                if (has_ft_b) {
                    tmp.framethrower_boards = ft_b;
                }
            } else {
                const char *cname = sym_or_kw_name(sc, v);
                bool uni = false, ft = false;
                uint32_t base = UINT32_C(0xFFFFFFFF);
                bool has_ft_b = false;
                uint8_t ft_b = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
                if (!cname || !parse_color_spec_str(cname, &uni, &ft, &base, &has_ft_b, &ft_b)) {
                    return s7_wrong_type_arg_error(sc, "define-machine :color", 0, v,
                                                   ":none|:univision|:framethrower or \"board[:hex_base][:1b|:4b]\"");
                }
                if (!uni && !ft) {
                    tmp.vme_univision = false;
                    tmp.vme_framethrower = false;
                    tmp.color_base_addr = UINT32_C(0xFFFFFFFF);
                    tmp.univision_base_addr = UINT32_C(0xFFFFFFFF);
                    tmp.framethrower_base_addr = UINT32_C(0xFFFFFFFF);
                } else {
                    if (uni) {
                        tmp.vme_univision = true;
                        tmp.univision_base_addr = base;
                    }
                    if (ft) {
                        tmp.vme_framethrower = true;
                        tmp.framethrower_base_addr = base;
                    }
                    tmp.color_base_addr = base;
                }
                if (has_ft_b) {
                    tmp.framethrower_boards = ft_b;
                }
            }
        } else if (kw_eq(sc, k, "framethrower-boards")) {
            if (s7_is_integer(v)) {
                s7_int nb = s7_integer(v);
                if (nb == 0 || nb == 1 || nb == 4) {
                    tmp.framethrower_boards = (uint8_t)nb;
                } else {
                    return s7_wrong_type_arg_error(sc, "define-machine :framethrower-boards", 0, v,
                                                   "0, 1, 4, :auto, :1b, or :4b");
                }
            } else if (kw_eq(sc, v, "auto")) {
                tmp.framethrower_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_AUTO;
            } else if (kw_eq(sc, v, "1b")) {
                tmp.framethrower_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_1;
            } else if (kw_eq(sc, v, "4b")) {
                tmp.framethrower_boards = (uint8_t)VME_FRAMETHROWER_BOARDS_4;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :framethrower-boards", 0, v,
                                               "0, 1, 4, :auto, :1b, or :4b");
            }
        } else if (kw_eq(sc, k, "framethrower-mode")) {
            if (kw_eq(sc, v, "auto")) {
                tmp.framethrower_mode = (int)FT_MODE_AUTO;
            } else if (kw_eq(sc, v, "hle")) {
                tmp.framethrower_mode = (int)FT_MODE_HLE;
            } else if (kw_eq(sc, v, "lle")) {
                tmp.framethrower_mode = (int)FT_MODE_LLE;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :framethrower-mode", 0, v,
                                               "'auto, 'hle, or 'lle (or string)");
            }
        } else if (kw_eq(sc, k, "framethrower-strict")) {
            tmp.framethrower_strict = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "framethrower-fpu")) {
            tmp.framethrower_fpu = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "framethrower-avp")) {
            const char *s = NULL;
            if (s7_is_string(v)) {
                s = s7_string(v);
            } else if (s7_is_keyword(v)) {
                s = s7_symbol_name(s7_keyword_to_symbol(sc, v));
            } else if (s7_is_symbol(v)) {
                s = s7_symbol_name(v);
            }
            uint8_t avp_m = 0U;
            if (!s || !ft_parse_avp_mask(s, &avp_m)) {
                return s7_error(sc, s7_make_symbol(sc, "config-error"),
                                s7_list(sc, 1, s7_make_string(sc,
                                    ":framethrower-avp must be :none, :ntsc, :601, :universal, :all, or comma list")));
            }
            tmp.framethrower_avp_mask = avp_m;
        } else if (kw_eq(sc, k, "framethrower-video-in")) {
            if (!s7_is_string(v)) {
                return s7_error(sc, s7_make_symbol(sc, "config-error"),
                                s7_list(sc, 1, s7_make_string(sc,
                                    ":framethrower-video-in must be a string (\"bars\", \"gradient\", \"camera[:idx]\", \"tcp-listen:[addr:]port\", or .ppm/.y4m path)")));
            }
            snprintf(tmp.framethrower_video_in, sizeof(tmp.framethrower_video_in),
                     "%s", s7_string(v));
        } else if (kw_eq(sc, k, "framethrower-video-out")) {
            if (!s7_is_string(v)) {
                return s7_error(sc, s7_make_symbol(sc, "config-error"),
                                s7_list(sc, 1, s7_make_string(sc,
                                    ":framethrower-video-out must be a string (\"tcp-connect:[addr:]port\" or .y4m path)")));
            }
            snprintf(tmp.framethrower_video_out, sizeof(tmp.framethrower_video_out),
                     "%s", s7_string(v));
        } else if (kw_eq(sc, k, "color-primary")) {
            tmp.color_primary = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "color-headless")) {
            tmp.color_headless = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "univision-size")) {
            if (s7_list_length(sc, v) != 2) {
                return s7_wrong_type_arg_error(sc, "define-machine :univision-size", 0, v,
                                               "2-element list (width height)");
            }
            s7_pointer pw = s7_car(v);
            s7_pointer ph = s7_cadr(v);
            if (!s7_is_integer(pw) || !s7_is_integer(ph) ||
                s7_integer(pw) < 64 || s7_integer(pw) > (s7_int)UNIVISION_FB_STRIDE_PIXELS ||
                s7_integer(ph) < 64 || s7_integer(ph) > (s7_int)UNIVISION_FB_MAX_HEIGHT) {
                return s7_wrong_type_arg_error(sc, "define-machine :univision-size", 0, v,
                                               "(width 64..2048 height 64..1024)");
            }
            tmp.univision_width = (uint32_t)s7_integer(pw);
            tmp.univision_height = (uint32_t)s7_integer(ph);
        } else if (kw_eq(sc, k, "vme-ivpv")) {
            tmp.vme_ivpv = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "vme-ivfb")) {
            if (s7_is_integer(v)) {
                s7_int nh = s7_integer(v);
                if (nh < 0 || nh > 4) {
                    return s7_wrong_type_arg_error(sc, "define-machine :vme-ivfb", 0, v,
                                                   "boolean or integer 0..4");
                }
                tmp.vme_ivfb = (nh > 0);
                tmp.ivfb_heads = (nh > 0) ? (uint32_t)nh : 1U;
            } else {
                tmp.vme_ivfb = s7_boolean(sc, v);
                if (tmp.vme_ivfb && (tmp.ivfb_heads == 0U || tmp.ivfb_heads > 4U)) {
                    tmp.ivfb_heads = 1U;
                }
            }
        } else if (kw_eq(sc, k, "ivfb-heads")) {
            if (!s7_is_integer(v) || s7_integer(v) < 1 || s7_integer(v) > 4) {
                return s7_wrong_type_arg_error(sc, "define-machine :ivfb-heads", 0, v, "integer 1..4");
            }
            tmp.ivfb_heads = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "pv-host-dir")) {
            if (s7_is_string(v)) {
                resolve_cfg_path(ctx->base_dir, s7_string(v), tmp.pv_host_dir, sizeof(tmp.pv_host_dir));
            } else if (!s7_boolean(sc, v)) {
                tmp.pv_host_dir[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :pv-host-dir", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "pv-rpc-socket")) {
            if (s7_is_string(v)) {
                safe_copy(tmp.pv_rpc_socket, sizeof(tmp.pv_rpc_socket), s7_string(v));
            } else if (!s7_boolean(sc, v)) {
                tmp.pv_rpc_socket[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :pv-rpc-socket", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "audio")) {
            tmp.audio_enabled = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "audio-volume")) {
            if (!s7_is_integer(v) || s7_integer(v) < 0 || s7_integer(v) > 100) {
                return s7_wrong_type_arg_error(sc, "define-machine :audio-volume", 0, v,
                                               "integer 0..100");
            }
            tmp.audio_volume = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "kernel")) {
            if (s7_is_string(v)) {
                resolve_cfg_path(ctx->base_dir, s7_string(v), tmp.kernel_path, sizeof(tmp.kernel_path));
            } else if (!s7_boolean(sc, v)) {
                tmp.kernel_path[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :kernel", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "snapshot")) {
            if (s7_is_string(v)) {
                resolve_cfg_path(ctx->base_dir, s7_string(v), tmp.snapshot_path,
                                 sizeof(tmp.snapshot_path));
            } else if (!s7_boolean(sc, v)) {
                tmp.snapshot_path[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :snapshot", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "clock")) {
            if (kw_eq(sc, v, "realtime")) {
                tmp.realtime_clock = true;
                tmp.clock_pref = EMU_CLOCK_REALTIME;
            } else if (kw_eq(sc, v, "deterministic")) {
                tmp.realtime_clock = false;
                tmp.clock_pref = EMU_CLOCK_DETERMINISTIC;
            } else if (kw_eq(sc, v, "auto")) {
                tmp.realtime_clock = true;
                tmp.clock_pref = EMU_CLOCK_AUTO;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :clock", 0, v,
                                               ":realtime or :deterministic");
            }
        } else if (kw_eq(sc, k, "idle-yield")) {
            tmp.idle_yield = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "overscan")) {
            if (kw_eq(sc, v, "trim")) {
                tmp.overscan_trim = true;
            } else if (kw_eq(sc, v, "full")) {
                tmp.overscan_trim = false;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :overscan", 0, v, ":trim or :full");
            }
        } else if (kw_eq(sc, k, "keymap")) {
            const char *kname = sym_or_kw_name(sc, v);
            IvoryKeymapId kid = IVORY_KEYMAP_XL1200;
            if (!kname || !ivory_keymap_parse_name(kname, &kid)) {
                return s7_wrong_type_arg_error(sc, "define-machine :keymap", 0, v, "keymap name");
            }
            tmp.keymap_id = (uint32_t)kid;
        } else if (kw_eq(sc, k, "mouse-mode")) {
            if (kw_eq(sc, v, "capture")) {
                tmp.mouse_capture = true;
            } else if (kw_eq(sc, v, "relative")) {
                tmp.mouse_capture = false;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :mouse-mode", 0, v,
                                               ":capture or :relative");
            }
        } else if (kw_eq(sc, k, "scsi")) {
            if (!s7_is_list(sc, v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :scsi", 0, v, "list");
            }
            for (s7_pointer it = v; s7_is_pair(it); it = s7_cdr(it)) {
                if (!parse_scsi_entry(sc, ctx, &tmp, s7_car(it))) {
                    return s7_wrong_type_arg_error(sc, "define-machine :scsi", 0, s7_car(it),
                                                   "valid SCSI spec");
                }
            }
        } else if (kw_eq(sc, k, "io1-scsi")) {
            if (!s7_is_list(sc, v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :io1-scsi", 0, v, "list");
            }
            for (s7_pointer it = v; s7_is_pair(it); it = s7_cdr(it)) {
                EmuMachineConfig sub = tmp;
                memset(sub.scsi, 0, sizeof(sub.scsi));
                if (!parse_scsi_entry(sc, ctx, &sub, s7_car(it))) {
                    return s7_wrong_type_arg_error(sc, "define-machine :io1-scsi", 0, s7_car(it),
                                                   "valid IO1 SCSI spec");
                }
                for (uint32_t j = 0U; j < EMU_MACHINE_MAX_SCSI; j++) {
                    if (sub.scsi[j].kind != SCSI_DEV_NONE || sub.scsi[j].path[0] != '\0') {
                        tmp.io1_scsi[j] = sub.scsi[j];
                        if (tmp.io_boards < 2U) {
                            tmp.io_boards = 2U;
                        }
                    }
                }
            }
        } else if (kw_eq(sc, k, "esdi-disks") || kw_eq(sc, k, "esdi")) {
            if (!s7_is_list(sc, v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :esdi-disks", 0, v, "list");
            }
            for (s7_pointer it = v; s7_is_pair(it); it = s7_cdr(it)) {
                if (!parse_esdi_entry(sc, ctx, &tmp, s7_car(it))) {
                    return s7_wrong_type_arg_error(sc, "define-machine :esdi-disks", 0, s7_car(it),
                                                   "valid ESDI disk spec");
                }
            }
        } else if (kw_eq(sc, k, "io-boards")) {
            if (!s7_is_integer(v) || s7_integer(v) < 1 ||
                s7_integer(v) > (s7_int)EMU_MACHINE_MAX_IO_BOARDS) {
                return s7_wrong_type_arg_error(sc, "define-machine :io-boards", 0, v,
                                               "integer 1..3");
            }
            tmp.io_boards = (uint32_t)s7_integer(v);
        } else if (kw_eq(sc, k, "net")) {
            if (!s7_boolean(sc, v)) {
                tmp.net_mode = ETH_BACKEND_NONE;
                tmp.net_chaos_addr[0] = '\0';
            } else if (s7_is_pair(v)) {
                s7_pointer np = v;
                while (s7_is_pair(np)) {
                    s7_pointer nk = s7_car(np);
                    np = s7_cdr(np);
                    if (!s7_is_pair(np)) {
                        return s7_wrong_type_arg_error(sc, "define-machine :net", 0, v, "plist");
                    }
                    s7_pointer nv = s7_car(np);
                    np = s7_cdr(np);
                    if (kw_eq(sc, nk, "mode")) {
                        if (kw_eq(sc, nv, "none")) {
                            tmp.net_mode = ETH_BACKEND_NONE;
                        } else if (kw_eq(sc, nv, "user")) {
                            tmp.net_mode = ETH_BACKEND_USER;
                        } else if (kw_eq(sc, nv, "tap")) {
                            tmp.net_mode = ETH_BACKEND_TAP;
                        } else if (kw_eq(sc, nv, "packet") || kw_eq(sc, nv, "veth")) {
                            tmp.net_mode = ETH_BACKEND_PACKET;
                        } else if (kw_eq(sc, nv, "pcap")) {
                            tmp.net_mode = ETH_BACKEND_PCAP;
                        } else if (kw_eq(sc, nv, "chaos")) {
                            tmp.net_mode = ETH_BACKEND_CHAOS;
                        } else {
                            return s7_wrong_type_arg_error(sc, "define-machine :net :mode", 0, nv,
                                                           ":none|:user|:tap|:veth|:packet|:pcap|:chaos");
                        }
                    } else if (kw_eq(sc, nk, "ifname")) {
                        if (s7_is_string(nv)) {
                            safe_copy(tmp.net_ifname, sizeof(tmp.net_ifname), s7_string(nv));
                        }
                    } else if (kw_eq(sc, nk, "cidr")) {
                        if (s7_is_string(nv)) {
                            safe_copy(tmp.net_cidr, sizeof(tmp.net_cidr), s7_string(nv));
                        }
                    } else if (kw_eq(sc, nk, "chaos")) {
                        if (s7_is_string(nv)) {
                            safe_copy(tmp.net_chaos_addr, sizeof(tmp.net_chaos_addr), s7_string(nv));
                        } else if (!s7_boolean(sc, nv)) {
                            tmp.net_chaos_addr[0] = '\0';
                        }
                    } else if (kw_eq(sc, nk, "hostfwd")) {
                        if (s7_is_string(nv)) {
                            if (tmp.num_hostfwds < EMU_MACHINE_MAX_HOSTFWDS) {
                                safe_copy(tmp.hostfwds[tmp.num_hostfwds++],
                                          sizeof(tmp.hostfwds[0]), s7_string(nv));
                            }
                        } else if (s7_is_list(sc, nv)) {
                            for (s7_pointer fi = nv; s7_is_pair(fi); fi = s7_cdr(fi)) {
                                if (s7_is_string(s7_car(fi)) &&
                                    tmp.num_hostfwds < EMU_MACHINE_MAX_HOSTFWDS) {
                                    safe_copy(tmp.hostfwds[tmp.num_hostfwds++],
                                              sizeof(tmp.hostfwds[0]), s7_string(s7_car(fi)));
                                }
                            }
                        }
                    }
                }
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :net", 0, v, "plist or #f");
            }
        } else if (kw_eq(sc, k, "serial-a")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_a, sizeof(tmp.serial_a))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-a", 0, v, "serial spec");
            }
        } else if (kw_eq(sc, k, "serial-b")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_b, sizeof(tmp.serial_b))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-b", 0, v, "serial spec");
            }
        } else if (kw_eq(sc, k, "serial-console")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_console, sizeof(tmp.serial_console))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-console", 0, v,
                                               "serial spec");
            }
        } else if (kw_eq(sc, k, "debug-local")) {
            tmp.debug_local = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "debug-tcp")) {
            if (s7_is_string(v)) {
                safe_copy(tmp.debug_tcp, sizeof(tmp.debug_tcp), s7_string(v));
            } else if (!s7_boolean(sc, v)) {
                tmp.debug_tcp[0] = '\0';
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :debug-tcp", 0, v, "string or #f");
            }
        } else if (kw_eq(sc, k, "ckpt")) {
            if (!s7_is_list(sc, v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :ckpt", 0, v, "plist");
            }
            s7_pointer cp = v;
            while (s7_is_pair(cp)) {
                s7_pointer ck = s7_car(cp);
                cp = s7_cdr(cp);
                if (!s7_is_pair(cp)) {
                    return s7_wrong_type_arg_error(sc, "define-machine :ckpt", 0, v, "plist");
                }
                s7_pointer cv = s7_car(cp);
                cp = s7_cdr(cp);
                if (kw_eq(sc, ck, "interval") && s7_is_integer(cv) && s7_integer(cv) >= 0) {
                    tmp.ckpt_interval = (uint64_t)s7_integer(cv);
                } else if (kw_eq(sc, ck, "max") && s7_is_integer(cv) && s7_integer(cv) >= 0) {
                    tmp.ckpt_max = (uint32_t)s7_integer(cv);
                } else if (kw_eq(sc, ck, "ttl") && s7_is_integer(cv) && s7_integer(cv) >= 0) {
                    tmp.ckpt_ttl = (uint64_t)s7_integer(cv);
                }
            }
        } else {
            return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                            s7_list(sc, 2, s7_make_string(sc, "define-machine: unknown keyword ~S"), k));
        }
    }

    *ctx->host->cfg = tmp;
    if (ctx->host->on_config_changed) {
        ctx->host->on_config_changed(ctx->host->host_ctx);
    }
    return s7_t(sc);
}

/* ========================================================================== *
 * Non-Destructive Byte-Span Splice for GUI Save Config                       *
 * ========================================================================== */

static void append_escaped_scm_str(FILE *fp, const char *s) {
    fputc('"', fp);
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch == '\\' || ch == '"') {
                fputc('\\', fp);
                fputc((int)ch, fp);
            } else if (ch == '\n') {
                fputs("\\n", fp);
            } else if (ch == '\r') {
                fputs("\\r", fp);
            } else if (ch == '\t') {
                fputs("\\t", fp);
            } else {
                fputc((int)ch, fp);
            }
        }
    }
    fputc('"', fp);
}

static void write_opt_scm_str(FILE *fp, const char *s) {
    if (!s || s[0] == '\0') {
        fputs("#f", fp);
    } else {
        append_escaped_scm_str(fp, s);
    }
}

static void write_define_machine_sexpr(FILE *fp, const EmuMachineConfig *cfg) {
    const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)cfg->keymap_id);
    const char *km_name = kinfo ? kinfo->cli_name : "xl1200";
    bool clock_rt = (cfg->clock_pref == EMU_CLOCK_DETERMINISTIC) ? false : cfg->realtime_clock;

    fputs("(define-machine\n", fp);
    fputs("  :name         ", fp);
    append_escaped_scm_str(fp, cfg->name);
    fputc('\n', fp);

    fprintf(fp, "  :serial       %u\n", cfg->identity.main_serial);
    fprintf(fp, "  :mfg-days     %u\n", (unsigned)cfg->identity.main_mfg_days);
    fprintf(fp, "  :io-serial    %u\n", cfg->identity.io0_serial);
    fprintf(fp, "  :io-part      %u\n", cfg->identity.io0_part_number);
    fprintf(fp, "  :io-rev       '(%u %u %u)\n",
            (unsigned)cfg->identity.io0_mfg_rev,
            (unsigned)cfg->identity.io0_func_rev,
            (unsigned)cfg->identity.io0_minor_rev);
    if (cfg->identity.eco_reg != 0U) {
        fprintf(fp, "  :eco          #x%08X\n", cfg->identity.eco_reg);
    }
    fprintf(fp, "  :monitor      %s\n", (cfg->identity.monitor_type == 1U) ? ":sony" : ":philips");
    fprintf(fp, "  :mac          \"%02x:%02x:%02x:%02x:%02x:%02x\"\n",
            (unsigned)cfg->identity.mac_addr[0], (unsigned)cfg->identity.mac_addr[1],
            (unsigned)cfg->identity.mac_addr[2], (unsigned)cfg->identity.mac_addr[3],
            (unsigned)cfg->identity.mac_addr[4], (unsigned)cfg->identity.mac_addr[5]);
    fputs("  :nvram        ", fp);
    write_opt_scm_str(fp, cfg->nvram_path);
    fputc('\n', fp);
    fprintf(fp, "  :rtc-offset   %" PRId64 "\n", cfg->identity.rtc_offset_sec);
    fprintf(fp, "  :ram-mw       %u\n", cfg->ram_mw ? cfg->ram_mw : 8U);
    fputs("  :rom          ", fp);
    if (cfg->rom_path[0] != '\0' && cfg->rom_hi_path[0] != '\0') {
        fputs("'(", fp);
        append_escaped_scm_str(fp, cfg->rom_path);
        fputc(' ', fp);
        append_escaped_scm_str(fp, cfg->rom_hi_path);
        fputc(')', fp);
    } else {
        write_opt_scm_str(fp, cfg->rom_path);
    }
    fputc('\n', fp);
    fputs("  :kernel       ", fp);
    write_opt_scm_str(fp, cfg->kernel_path);
    fputc('\n', fp);
    fputs("  :snapshot     ", fp);
    write_opt_scm_str(fp, cfg->snapshot_path);
    fputc('\n', fp);
    fprintf(fp, "  :clock        %s\n", clock_rt ? ":realtime" : ":deterministic");
    fprintf(fp, "  :idle-yield   %s\n", cfg->idle_yield ? "#t" : "#f");
    if (cfg->autostart) {
        fputs("  :autostart    #t\n", fp);
    }
    if (cfg->vme_framethrower) {
        uint32_t fbase = (cfg->framethrower_base_addr != UINT32_C(0xFFFFFFFF))
                             ? cfg->framethrower_base_addr
                             : (cfg->vme_univision ? UINT32_C(0xFFFFFFFF) : cfg->color_base_addr);
        if (fbase != UINT32_C(0xFFFFFFFF)) {
            fprintf(fp, "  :color        '(:framethrower #x%08X)\n", fbase);
        } else {
            fputs("  :color        :framethrower\n", fp);
        }
    } else if (cfg->vme_univision) {
        uint32_t ubase = (cfg->univision_base_addr != UINT32_C(0xFFFFFFFF))
                             ? cfg->univision_base_addr
                             : cfg->color_base_addr;
        if (ubase != UINT32_C(0xFFFFFFFF)) {
            fprintf(fp, "  :color        '(:univision #x%08X)\n", ubase);
        } else {
            fputs("  :color        :univision\n", fp);
        }
    } else {
        fputs("  :color        :none\n", fp);
    }
    if (cfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_1 ||
        cfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_4) {
        fprintf(fp, "  :framethrower-boards %u\n", (unsigned)cfg->framethrower_boards);
    }
    if (cfg->framethrower_mode == (int)FT_MODE_HLE) {
        fputs("  :framethrower-mode :hle\n", fp);
    } else if (cfg->framethrower_mode == (int)FT_MODE_LLE) {
        fputs("  :framethrower-mode :lle\n", fp);
    }
    if (cfg->framethrower_strict) {
        fputs("  :framethrower-strict #t\n", fp);
    }
    if (cfg->framethrower_fpu) {
        fputs("  :framethrower-fpu #t\n", fp);
    }
    if (cfg->framethrower_avp_mask != 0U) {
        fprintf(fp, "  :framethrower-avp \"%s\"\n", ft_avp_mask_name(cfg->framethrower_avp_mask));
    }
    if (cfg->framethrower_video_in[0] != '\0') {
        fprintf(fp, "  :framethrower-video-in \"%s\"\n", cfg->framethrower_video_in);
    }
    if (cfg->framethrower_video_out[0] != '\0') {
        fprintf(fp, "  :framethrower-video-out \"%s\"\n", cfg->framethrower_video_out);
    }
    if (cfg->color_primary) {
        fputs("  :color-primary #t\n", fp);
    }
    if (cfg->color_headless) {
        fputs("  :color-headless #t\n", fp);
    }
    fprintf(fp, "  :vme-univision %s\n", cfg->vme_univision ? "#t" : "#f");
    if (cfg->vme_univision ||
        (cfg->univision_width != 0U && cfg->univision_width != UNIVISION_DEFAULT_WIDTH) ||
        (cfg->univision_height != 0U && cfg->univision_height != UNIVISION_DEFAULT_HEIGHT)) {
        uint32_t uw = cfg->univision_width ? cfg->univision_width : UNIVISION_DEFAULT_WIDTH;
        uint32_t uh = cfg->univision_height ? cfg->univision_height : UNIVISION_DEFAULT_HEIGHT;
        fprintf(fp, "  :univision-size '(%u %u)\n", (unsigned)uw, (unsigned)uh);
    }
    fprintf(fp, "  :vme-ivpv     %s\n", cfg->vme_ivpv ? "#t" : "#f");
    if (cfg->vme_ivfb || cfg->ivfb_heads > 1U) {
        fprintf(fp, "  :vme-ivfb     %s\n", cfg->vme_ivfb ? "#t" : "#f");
        if (cfg->ivfb_heads >= 1U && cfg->ivfb_heads <= 4U && cfg->ivfb_heads != 1U) {
            fprintf(fp, "  :ivfb-heads   %u\n", (unsigned)cfg->ivfb_heads);
        }
    }
    if (cfg->pv_host_dir[0] != '\0') {
        fputs("  :pv-host-dir  ", fp);
        append_escaped_scm_str(fp, cfg->pv_host_dir);
        fputc('\n', fp);
    }
    if (cfg->pv_rpc_socket[0] != '\0') {
        fputs("  :pv-rpc-socket ", fp);
        append_escaped_scm_str(fp, cfg->pv_rpc_socket);
        fputc('\n', fp);
    }
    fprintf(fp, "  :audio        %s\n", cfg->audio_enabled ? "#t" : "#f");
    fprintf(fp, "  :audio-volume %u\n",
            (unsigned)(cfg->audio_volume <= 100U ? cfg->audio_volume
                                                 : XL1200_AUDIO_DEFAULT_VOLUME));
    fprintf(fp, "  :overscan     %s\n", cfg->overscan_trim ? ":trim" : ":full");
    fprintf(fp, "  :keymap       :%s\n", km_name);
    fprintf(fp, "  :mouse-mode   %s\n", cfg->mouse_capture ? ":capture" : ":relative");

    fputs("  :scsi         '(", fp);
    bool first_scsi = true;
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        const EmuMachineScsiCfg *sc = &cfg->scsi[i];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        if (!first_scsi) {
            fputs("\n                  ", fp);
        }
        first_scsi = false;
        const char *kstr = (sc->kind == SCSI_DEV_CDROM) ? ":cdrom"
                           : (sc->kind == SCSI_DEV_TAPE) ? ":tape"
                                                         : ":disk";
        fprintf(fp, "(%u %s ", i, kstr);
        append_escaped_scm_str(fp, sc->path);
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                fputs(" :mode :overlay", fp);
                if (sc->overlay_path[0] != '\0') {
                    fputs(" :overlay ", fp);
                    append_escaped_scm_str(fp, sc->overlay_path);
                }
            } else {
                fprintf(fp, " :mode %s", sc->read_only ? ":ro" : ":rw");
            }
        } else if (sc->kind == SCSI_DEV_TAPE) {
            fprintf(fp, " :mode %s", sc->read_only ? ":ro" : ":rw");
        }
        fputc(')', fp);
    }
    fputs(")\n", fp);

    fputs("  :net          '(:mode ", fp);
    if (cfg->net_mode == ETH_BACKEND_USER) {
        fputs(":user :cidr ", fp);
        append_escaped_scm_str(fp, cfg->net_cidr[0] ? cfg->net_cidr : "10.0.2.0/24");
        if (cfg->net_chaos_addr[0] != '\0') {
            fputs(" :chaos ", fp);
            append_escaped_scm_str(fp, cfg->net_chaos_addr);
        }
        if (cfg->num_hostfwds > 0U) {
            fputs(" :hostfwd (", fp);
            for (size_t i = 0U; i < cfg->num_hostfwds; i++) {
                if (i > 0U) {
                    fputc(' ', fp);
                }
                append_escaped_scm_str(fp, cfg->hostfwds[i]);
            }
            fputc(')', fp);
        }
    } else if (cfg->net_mode == ETH_BACKEND_CHAOS) {
        fputs(":chaos :chaos ", fp);
        append_escaped_scm_str(fp, cfg->net_chaos_addr[0] ? cfg->net_chaos_addr : "127.0.0.1:42042");
    } else if (cfg->net_mode == ETH_BACKEND_PCAP) {
        fputs(":pcap :ifname ", fp);
        append_escaped_scm_str(fp, cfg->net_ifname);
    } else if (cfg->net_mode == ETH_BACKEND_TAP) {
        fputs(":tap :ifname ", fp);
        append_escaped_scm_str(fp, cfg->net_ifname);
    } else if (cfg->net_mode == ETH_BACKEND_PACKET) {
        fputs(":veth :ifname ", fp);
        append_escaped_scm_str(fp, cfg->net_ifname);
    } else {
        fputs(":none", fp);
    }
    fputs(")\n", fp);

    fputs("  :serial-a     ", fp);
    append_escaped_scm_str(fp, cfg->serial_a[0] ? cfg->serial_a : "none");
    fputc('\n', fp);
    fputs("  :serial-b     ", fp);
    append_escaped_scm_str(fp, cfg->serial_b[0] ? cfg->serial_b : "none");
    fputc('\n', fp);
    if (cfg->serial_console[0] != '\0' && strcmp(cfg->serial_console, "none") != 0) {
        fputs("  :serial-console ", fp);
        append_escaped_scm_str(fp, cfg->serial_console);
        fputc('\n', fp);
    }
    if (cfg->io_boards > 1U && cfg->io_boards <= EMU_MACHINE_MAX_IO_BOARDS) {
        fprintf(fp, "  :io-boards    %u\n", (unsigned)cfg->io_boards);
    }
    {
        bool any_esdi = false;
        for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
            if ((cfg->esdi[i].kind != SCSI_DEV_NONE && cfg->esdi[i].path[0] != '\0') ||
                (cfg->io1_esdi[i].kind != SCSI_DEV_NONE && cfg->io1_esdi[i].path[0] != '\0')) {
                any_esdi = true;
                break;
            }
        }
        if (any_esdi) {
            fputs("  :esdi-disks   '(", fp);
            bool first_esdi = true;
            for (uint32_t slot = 0U; slot < 2U; slot++) {
                const EmuMachineScsiCfg *arr = (slot == 0U) ? cfg->esdi : cfg->io1_esdi;
                for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
                    const EmuMachineScsiCfg *ec = &arr[i];
                    if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                        continue;
                    }
                    if (!first_esdi) {
                        fputs("\n                    ", fp);
                    }
                    first_esdi = false;
                    fprintf(fp, "(%u ", i + 1U);
                    append_escaped_scm_str(fp, ec->path);
                    if (ec->overlay_enabled) {
                        fputs(" :mode :overlay", fp);
                        if (ec->overlay_path[0] != '\0') {
                            fputs(" :overlay ", fp);
                            append_escaped_scm_str(fp, ec->overlay_path);
                        }
                    } else {
                        fprintf(fp, " :mode %s", ec->read_only ? ":ro" : ":rw");
                    }
                    if (slot == 1U) {
                        fputs(" :slot 1", fp);
                    }
                    fputc(')', fp);
                }
            }
            fputs(")\n", fp);
        }
    }
    {
        bool any_io1_scsi = false;
        for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
            if (cfg->io1_scsi[i].kind != SCSI_DEV_NONE && cfg->io1_scsi[i].path[0] != '\0') {
                any_io1_scsi = true;
                break;
            }
        }
        if (any_io1_scsi) {
            fputs("  :io1-scsi     '(", fp);
            bool first_io1 = true;
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
                const EmuMachineScsiCfg *sc = &cfg->io1_scsi[i];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                if (!first_io1) {
                    fputs("\n                    ", fp);
                }
                first_io1 = false;
                const char *kstr = (sc->kind == SCSI_DEV_CDROM) ? ":cdrom"
                                 : (sc->kind == SCSI_DEV_TAPE)  ? ":tape"
                                                                : ":disk";
                fprintf(fp, "(%u %s ", (unsigned)i, kstr);
                append_escaped_scm_str(fp, sc->path);
                if (sc->kind == SCSI_DEV_DISK) {
                    if (sc->overlay_enabled) {
                        fputs(" :mode :overlay", fp);
                        if (sc->overlay_path[0] != '\0') {
                            fputs(" :overlay ", fp);
                            append_escaped_scm_str(fp, sc->overlay_path);
                        }
                    } else {
                        fprintf(fp, " :mode %s", sc->read_only ? ":ro" : ":rw");
                    }
                } else if (sc->kind == SCSI_DEV_TAPE) {
                    fprintf(fp, " :mode %s", sc->read_only ? ":ro" : ":rw");
                }
                fputc(')', fp);
            }
            fputs(")\n", fp);
        }
    }

    fprintf(fp, "  :debug-local  %s\n", cfg->debug_local ? "#t" : "#f");
    fputs("  :debug-tcp    ", fp);
    write_opt_scm_str(fp, cfg->debug_tcp);
    fputc('\n', fp);
    fprintf(fp, "  :ckpt         '(:interval %" PRIu64 " :max %u :ttl %" PRIu64 "))",
            cfg->ckpt_interval, cfg->ckpt_max, cfg->ckpt_ttl);
}

static size_t skip_ws_and_comments(const char *buf, size_t len, size_t pos) {
    while (pos < len) {
        unsigned char c = (unsigned char)buf[pos];
        if (isspace(c)) {
            pos++;
            continue;
        }
        if (c == ';') {
            pos++;
            while (pos < len && buf[pos] != '\n') {
                pos++;
            }
            continue;
        }
        if (c == '#' && pos + 1U < len && buf[pos + 1U] == '|') {
            pos += 2U;
            int depth = 1;
            while (pos < len && depth > 0) {
                if (buf[pos] == '#' && pos + 1U < len && buf[pos + 1U] == '|') {
                    depth++;
                    pos += 2U;
                } else if (buf[pos] == '|' && pos + 1U < len && buf[pos + 1U] == '#') {
                    depth--;
                    pos += 2U;
                } else {
                    pos++;
                }
            }
            continue;
        }
        break;
    }
    return pos;
}

static bool is_scm_delim(unsigned char c) {
    return isspace(c) || c == '(' || c == ')' || c == '[' || c == ']' ||
           c == '"' || c == ';' || c == '\'' || c == '`' || c == ',';
}

static bool find_top_level_define_machine_span(const char *buf, size_t len,
                                               size_t *out_start, size_t *out_end) {
    int paren_depth = 0;
    bool in_string = false;
    bool in_line_comment = false;
    int block_comment_depth = 0;
    bool tracking_target = false;
    size_t target_start = 0U;

    size_t i = 0U;
    while (i < len) {
        char c = buf[i];
        if (in_line_comment) {
            if (c == '\n') {
                in_line_comment = false;
            }
            i++;
            continue;
        }
        if (block_comment_depth > 0) {
            if (c == '#' && i + 1U < len && buf[i + 1U] == '|') {
                block_comment_depth++;
                i += 2U;
            } else if (c == '|' && i + 1U < len && buf[i + 1U] == '#') {
                block_comment_depth--;
                i += 2U;
            } else {
                i++;
            }
            continue;
        }
        if (in_string) {
            if (c == '\\' && i + 1U < len) {
                i += 2U;
            } else if (c == '"') {
                in_string = false;
                i++;
            } else {
                i++;
            }
            continue;
        }

        if (c == ';') {
            in_line_comment = true;
            i++;
            continue;
        }
        if (c == '#' && i + 1U < len && buf[i + 1U] == '|') {
            block_comment_depth = 1;
            i += 2U;
            continue;
        }
        if (c == '#' && i + 1U < len && buf[i + 1U] == '\\') {
            i += 2U;
            if (i < len) {
                if (isalpha((unsigned char)buf[i])) {
                    while (i < len && isalpha((unsigned char)buf[i])) {
                        i++;
                    }
                } else {
                    i++;
                }
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            i++;
            continue;
        }
        if (c == '(') {
            if (!tracking_target && paren_depth == 0) {
                size_t head = skip_ws_and_comments(buf, len, i + 1U);
                static const char kw[] = "define-machine";
                size_t kwlen = sizeof(kw) - 1U;
                if (head + kwlen <= len && memcmp(buf + head, kw, kwlen) == 0 &&
                    (head + kwlen == len || is_scm_delim((unsigned char)buf[head + kwlen]))) {
                    tracking_target = true;
                    target_start = i;
                }
            }
            paren_depth++;
            i++;
            continue;
        }
        if (c == ')') {
            if (paren_depth > 0) {
                paren_depth--;
                if (tracking_target && paren_depth == 0) {
                    *out_start = target_start;
                    *out_end = i + 1U;
                    return true;
                }
            }
            i++;
            continue;
        }
        i++;
    }
    return false;
}

bool emu_script_save_machine_config(const EmuMachineConfig *cfg, const char *path,
                                    char *err_buf, size_t err_cap) {
    if (!cfg || !path || path[0] == '\0') {
        set_err(err_buf, err_cap, "invalid config or path");
        return false;
    }

    char *orig = NULL;
    size_t orig_len = 0U;
    FILE *in = fopen(path, "rb");
    if (in) {
        if (emu_fseek64(in, 0U, SEEK_END) != 0) {
            fclose(in);
            set_err(err_buf, err_cap, "failed to seek existing config file");
            return false;
        }
        int64_t sz = emu_ftell64(in);
        if (sz < 0 || emu_fseek64(in, 0U, SEEK_SET) != 0) {
            fclose(in);
            set_err(err_buf, err_cap, "failed to query existing config size");
            return false;
        }
        orig_len = (size_t)sz;
        orig = (char *)malloc(orig_len + 1U);
        if (!orig) {
            fclose(in);
            set_err(err_buf, err_cap, "out of memory reading config file");
            return false;
        }
        if (orig_len > 0U && fread(orig, 1U, orig_len, in) != orig_len) {
            free(orig);
            fclose(in);
            set_err(err_buf, err_cap, "failed to read existing config file");
            return false;
        }
        orig[orig_len] = '\0';
        fclose(in);
    }

    char tmp_path[528];
    int nw = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (nw < 0 || (size_t)nw >= sizeof(tmp_path)) {
        free(orig);
        set_err(err_buf, err_cap, "config path too long");
        return false;
    }

    FILE *out = fopen(tmp_path, "wb");
    if (!out) {
        free(orig);
        set_err(err_buf, err_cap, "failed to open temporary config file for write");
        return false;
    }

    size_t span_start = 0U;
    size_t span_end = 0U;
    if (orig && find_top_level_define_machine_span(orig, orig_len, &span_start, &span_end)) {
        if (span_start > 0U) {
            (void)fwrite(orig, 1U, span_start, out);
        }
        write_define_machine_sexpr(out, cfg);
        if (span_end < orig_len) {
            (void)fwrite(orig + span_end, 1U, orig_len - span_end, out);
        }
    } else if (orig && orig_len > 0U) {
        write_define_machine_sexpr(out, cfg);
        fputs("\n\n", out);
        (void)fwrite(orig, 1U, orig_len, out);
    } else {
        fputs(";;; XL1200 machine configuration & workbench\n", out);
        write_define_machine_sexpr(out, cfg);
        fputc('\n', out);
    }

    free(orig);
    bool io_ok = (ferror(out) == 0);
    if (fflush(out) != 0) {
        io_ok = false;
    }
    if (fclose(out) != 0) {
        io_ok = false;
    }
    if (!io_ok) {
        (void)emu_unlink_file(tmp_path);
        set_err(err_buf, err_cap, "failed writing temporary config file");
        return false;
    }

    if (emu_atomic_replace(tmp_path, path) != 0) {
        (void)emu_unlink_file(tmp_path);
        set_err(err_buf, err_cap, "failed to atomically replace config file");
        return false;
    }
    return true;
}

/* ========================================================================== *
 * s7 Primitives: DebugCtl Bridge, Fast State, Memory, Control, Input, Hooks  *
 * ========================================================================== */

typedef struct ScriptBufSink {
    char  *buf;
    size_t len;
    size_t cap;
} ScriptBufSink;

static bool script_buf_sink_write(void *ctx, const char *data, size_t len) {
    ScriptBufSink *s = (ScriptBufSink *)ctx;
    if (!s || (!data && len > 0U)) {
        return false;
    }
    if (len == 0U) {
        return true;
    }
    if (s->len + len + 1U > s->cap) {
        size_t next_cap = (s->cap == 0U) ? 1024U : (s->cap * 2U);
        while (next_cap < s->len + len + 1U) {
            next_cap *= 2U;
        }
        char *nb = (char *)realloc(s->buf, next_cap);
        if (!nb) {
            return false;
        }
        s->buf = nb;
        s->cap = next_cap;
    }
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->buf[s->len] = '\0';
    return true;
}

static s7_pointer make_word_plist(s7_scheme *sc, IvoryWord w) {
    return s7_list(sc, 8,
                   s7_make_keyword(sc, "dtp"), s7_make_integer(sc, (s7_int)w.q.data_type),
                   s7_make_keyword(sc, "cdr"), s7_make_integer(sc, (s7_int)w.q.cdr_code),
                   s7_make_keyword(sc, "ptr"), s7_make_integer(sc, (s7_int)(uint32_t)w.q.pointer),
                   s7_make_keyword(sc, "raw"), s7_make_integer(sc, (s7_int)(w.raw & IVORY_WORD_MASK)));
}

static const char *phase_kw_name(IvoryWord pc) {
    if (pc.q.data_type == DTP_EVEN_PC) {
        return "even";
    }
    if (pc.q.data_type == DTP_ODD_PC) {
        return "odd";
    }
    return "other";
}

static s7_pointer run_debug_ctl_cmd_str(s7_scheme *sc, EmuScriptCtx *ctx, const char *cmd_str) {
    if (!ctx || !ctx->host || !ctx->host->dbg || !ctx->host->cpu || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emulator not initialized")));
    }

    ScriptBufSink bs = { NULL, 0U, 0U };
    DebugCtlSink sink = { .write = script_buf_sink_write, .ctx = &bs };

    host_lock(ctx->host);
    bool ok = debug_ctl_exec(ctx->host->dbg, &sink, cmd_str,
                             ctx->host->cpu, ctx->host->board, ctx->host->mem,
                             ctx->host->sdl_opened, true);
    host_unlock(ctx->host);

    if (!bs.buf) {
        bs.buf = (char *)malloc(1U);
        if (bs.buf) {
            bs.buf[0] = '\0';
        }
    }
    while (bs.len > 0U && (bs.buf[bs.len - 1U] == '\n' || bs.buf[bs.len - 1U] == '\r')) {
        bs.buf[--bs.len] = '\0';
    }

    if (!ok || (bs.len >= 4U && strncmp(bs.buf, "ERR ", 4U) == 0)) {
        s7_pointer err_msg = s7_make_string(sc, (bs.buf && bs.buf[0]) ? bs.buf : "ERR command failed");
        free(bs.buf);
        return s7_error(sc, s7_make_symbol(sc, "emu-error"), s7_list(sc, 1, err_msg));
    }

    s7_pointer res = s7_make_string(sc, bs.buf ? bs.buf : "");
    free(bs.buf);
    return res;
}

static s7_pointer scm_emu_cmd(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_str = s7_car(args);
    if (!s7_is_string(p_str)) {
        return s7_wrong_type_arg_error(sc, "emu/cmd", 1, p_str, "string");
    }
    return run_debug_ctl_cmd_str(sc, ctx, s7_string(p_str));
}

static const char *fep_format_kw_name(FepImageFormat fmt) {
    switch (fmt) {
    case FEP_IMG_XL1200_FEPFS:   return "xl1200-fepfs";
    case FEP_IMG_MACIVORY_FEPFS: return "macivory-fepfs";
    case FEP_IMG_SIMH_TAP:       return "simh-tap";
    case FEP_IMG_BLANK_1280B:    return "blank-1280b";
    case FEP_IMG_MACIVORY_APM:   return "macivory-apm";
    case FEP_IMG_MACIVORY_HFS:   return "macivory-hfs";
    case FEP_IMG_MISTER_VHD:     return "mister-vhd";
    case FEP_IMG_UNKNOWN:
    default:                     return "unknown";
    }
}

static s7_pointer scm_emu_fep_create(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_path = s7_car(args);
    s7_pointer p_mb = s7_cadr(args);
    if (!s7_is_string(p_path)) {
        return s7_wrong_type_arg_error(sc, "emu/fep-create", 1, p_path, "string");
    }
    if (!s7_is_integer(p_mb) || s7_integer(p_mb) <= 0) {
        return s7_wrong_type_arg_error(sc, "emu/fep-create", 2, p_mb, "positive integer");
    }
    char err[256] = {0};
    IvoryStatus st = fep_tools_create_fepfs(s7_string(p_path), (uint64_t)s7_integer(p_mb),
                                            err, sizeof(err));
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : debug_ctl_status_name(st))));
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_fep_info(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_path = s7_car(args);
    if (!s7_is_string(p_path)) {
        return s7_wrong_type_arg_error(sc, "emu/fep-info", 1, p_path, "string");
    }
    FepImageInfo info;
    char err[256] = {0};
    IvoryStatus st = fep_tools_probe(s7_string(p_path), &info, err, sizeof(err));
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : debug_ctl_status_name(st))));
    }

    size_t count = info.num_entries;
    if (count > 64U) {
        count = 64U;
    }
    s7_pointer entries = s7_nil(sc);
    for (size_t i = count; i > 0U; i--) {
        const FepDirEntryInfo *e = &info.entries[i - 1U];
        s7_pointer eplist = s7_list(sc, 12,
                                    s7_make_keyword(sc, "name"), s7_make_string(sc, e->name),
                                    s7_make_keyword(sc, "type"), s7_make_string(sc, e->type),
                                    s7_make_keyword(sc, "version"), s7_make_integer(sc, (s7_int)e->version),
                                    s7_make_keyword(sc, "byte-length"), s7_make_integer(sc, (s7_int)e->byte_length),
                                    s7_make_keyword(sc, "first-dpn"), s7_make_integer(sc, (s7_int)e->first_dpn),
                                    s7_make_keyword(sc, "page-count"), s7_make_integer(sc, (s7_int)e->page_count));
        entries = s7_cons(sc, eplist, entries);
    }

    return s7_list(sc, 18,
                   s7_make_keyword(sc, "format"), s7_make_keyword(sc, fep_format_kw_name(info.format)),
                   s7_make_keyword(sc, "file-bytes"), s7_make_integer(sc, (s7_int)info.file_bytes),
                   s7_make_keyword(sc, "total-pages"), s7_make_integer(sc, (s7_int)info.total_pages),
                   s7_make_keyword(sc, "cylinders"), s7_make_integer(sc, (s7_int)info.cylinders),
                   s7_make_keyword(sc, "heads"), s7_make_integer(sc, (s7_int)info.heads),
                   s7_make_keyword(sc, "pages-per-track"), s7_make_integer(sc, (s7_int)info.pages_per_track),
                   s7_make_keyword(sc, "root-dir-dpn"), s7_make_integer(sc, (s7_int)info.root_dir_dpn),
                   s7_make_keyword(sc, "fep-dpn"), s7_make_integer(sc, (s7_int)info.fep_dpn),
                   s7_make_keyword(sc, "entries"), entries);
}

static s7_pointer scm_emu_overlay_commit(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_tid = s7_car(args);
    if (!s7_is_integer(p_tid) || s7_integer(p_tid) < 0 || s7_integer(p_tid) > 6) {
        return s7_wrong_type_arg_error(sc, "emu/overlay-commit", 1, p_tid, "target id 0..6");
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "scsi commit %lld", (long long)s7_integer(p_tid));
    return run_debug_ctl_cmd_str(sc, ctx, cmd);
}

static s7_pointer scm_emu_overlay_reset(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_tid = s7_car(args);
    if (!s7_is_integer(p_tid) || s7_integer(p_tid) < 0 || s7_integer(p_tid) > 6) {
        return s7_wrong_type_arg_error(sc, "emu/overlay-reset", 1, p_tid, "target id 0..6");
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "scsi reset-overlay %lld", (long long)s7_integer(p_tid));
    return run_debug_ctl_cmd_str(sc, ctx, cmd);
}

static bool parse_serial_ch_arg(s7_scheme *sc, s7_pointer p_ch, uint8_t *out_ch, char *out_letter) {
    if (s7_is_integer(p_ch)) {
        s7_int v = s7_integer(p_ch);
        if (v == 0) {
            if (out_ch) *out_ch = 0U;
            if (out_letter) *out_letter = 'a';
            return true;
        }
        if (v == 1) {
            if (out_ch) *out_ch = 1U;
            if (out_letter) *out_letter = 'b';
            return true;
        }
        return false;
    }
    const char *cname = sym_or_kw_name(sc, p_ch);
    if (cname && (ascii_ieq(cname, "a") || ascii_ieq(cname, "ch-a") || ascii_ieq(cname, "0"))) {
        if (out_ch) *out_ch = 0U;
        if (out_letter) *out_letter = 'a';
        return true;
    }
    if (cname && (ascii_ieq(cname, "b") || ascii_ieq(cname, "ch-b") || ascii_ieq(cname, "1"))) {
        if (out_ch) *out_ch = 1U;
        if (out_letter) *out_letter = 'b';
        return true;
    }
    return false;
}

static s7_pointer scm_emu_serial_set(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_ch = s7_car(args);
    s7_pointer p_spec = s7_cadr(args);

    char ch_letter = '\0';
    if (!parse_serial_ch_arg(sc, p_ch, NULL, &ch_letter)) {
        return s7_wrong_type_arg_error(sc, "emu/serial-set", 1, p_ch, ":a, :b, 0, or 1");
    }

    const char *spec = NULL;
    if (s7_is_string(p_spec)) {
        spec = s7_string(p_spec);
    } else if (s7_is_boolean(p_spec) && !s7_boolean(sc, p_spec)) {
        spec = "none";
    } else {
        return s7_wrong_type_arg_error(sc, "emu/serial-set", 2, p_spec, "string or #f");
    }

    char cmd[512];
    int nw = snprintf(cmd, sizeof(cmd), "serial %c %s", ch_letter, spec);
    if (nw < 0 || (size_t)nw >= sizeof(cmd)) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/serial-set: spec too long")));
    }
    return run_debug_ctl_cmd_str(sc, ctx, cmd);
}

static s7_pointer scm_emu_serial_read(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/serial-read: emulator not initialized")));
    }
    s7_pointer p_ch = s7_car(args);
    uint8_t ch = 0U;
    if (!parse_serial_ch_arg(sc, p_ch, &ch, NULL)) {
        return s7_wrong_type_arg_error(sc, "emu/serial-read", 1, p_ch, ":a, :b, 0, or 1");
    }

    uint8_t buf[XL1200_SERIAL_RING_SIZE];
    size_t got = 0U;
    Xl1200SerialHost *sh = (ctx->host->dbg && ctx->host->dbg->serial_host)
                               ? (Xl1200SerialHost *)ctx->host->dbg->serial_host
                               : NULL;
    if (sh && sh->initialized && sh->ch[ch].mode == SERIAL_MODE_SCRIPT) {
        got = serial_host_script_read(sh, ch, buf, sizeof(buf));
    } else {
        const IvoryCoreApi *api = host_api(ctx->host);
        if (api && api->console_hw_pop_serial_tx) {
            host_lock(ctx->host);
            uint8_t b = 0U;
            while (got < sizeof(buf) &&
                   api->console_hw_pop_serial_tx(&ctx->host->board->console, ch, &b)) {
                buf[got++] = b;
            }
            host_unlock(ctx->host);
        }
    }
    return s7_make_string_with_length(sc, (const char *)buf, (s7_int)got);
}

static s7_pointer scm_emu_serial_write(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/serial-write: emulator not initialized")));
    }
    s7_pointer p_ch = s7_car(args);
    s7_pointer p_str = s7_cadr(args);
    uint8_t ch = 0U;
    if (!parse_serial_ch_arg(sc, p_ch, &ch, NULL)) {
        return s7_wrong_type_arg_error(sc, "emu/serial-write", 1, p_ch, ":a, :b, 0, or 1");
    }
    if (!s7_is_string(p_str)) {
        return s7_wrong_type_arg_error(sc, "emu/serial-write", 2, p_str, "string");
    }
    const uint8_t *data = (const uint8_t *)s7_string(p_str);
    s7_int slen = s7_string_length(p_str);
    size_t len = (slen > 0) ? (size_t)slen : 0U;
    size_t wrote = 0U;

    Xl1200SerialHost *sh = (ctx->host->dbg && ctx->host->dbg->serial_host)
                               ? (Xl1200SerialHost *)ctx->host->dbg->serial_host
                               : NULL;
    if (sh && sh->initialized && sh->ch[ch].mode == SERIAL_MODE_SCRIPT) {
        wrote = serial_host_script_write(sh, ch, data, len);
        if (wrote > 0U) {
            host_lock(ctx->host);
            ctx->host->board->dma_service_pending |= 0x01U;
            host_unlock(ctx->host);
            if (ctx->host->request_wake) {
                ctx->host->request_wake(ctx->host->host_ctx);
            }
        }
    } else {
        const IvoryCoreApi *api = host_api(ctx->host);
        if (!api || !api->console_hw_push_serial_rx) {
            return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                            s7_list(sc, 1, s7_make_string(sc, "emu/serial-write: core API unavailable")));
        }
        host_lock(ctx->host);
        for (size_t i = 0U; i < len; i++) {
            if (!api->console_hw_push_serial_rx(&ctx->host->board->console, ch, data[i])) {
                break;
            }
            wrote++;
        }
        if (wrote > 0U) {
            ctx->host->board->dma_service_pending |= 0x01U;
        }
        host_unlock(ctx->host);
        if (wrote > 0U && ctx->host->request_wake) {
            ctx->host->request_wake(ctx->host->host_ctx);
        }
    }
    return s7_make_integer(sc, (s7_int)wrote);
}

static s7_pointer scm_emu_quit(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host) {
        return s7_f(sc);
    }
    if (ctx->host->request_quit) {
        ctx->host->request_quit(ctx->host->host_ctx);
    } else {
        host_lock(ctx->host);
        if (ctx->host->dbg) {
            ctx->host->dbg->quit_requested = true;
        }
        if (ctx->host->board) {
            ctx->host->board->console.quit_requested = true;
        }
        host_unlock(ctx->host);
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_state(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/state: emulator not initialized")));
    }

    host_lock(ctx->host);
    const IvoryCpu *cpu = ctx->host->cpu;
    const MerlinBoard *board = ctx->host->board;
    const IvoryMem *mem = ctx->host->mem;
    const DebugCtlServer *dbg = ctx->host->dbg;

    uint32_t pc = (uint32_t)cpu->pc.q.pointer;
    const char *phase = phase_kw_name(cpu->pc);
    uint32_t sp = (uint32_t)cpu->sp.q.pointer;
    uint32_t fp = (uint32_t)cpu->fp.q.pointer;
    uint32_t lp = (uint32_t)cpu->lp.q.pointer;
    uint64_t instr = cpu->instr_count;
    uint64_t cycles = cpu->cycle_count;
    uint32_t leds = board->leds;
    bool halted = cpu->halted;
    bool paused = dbg ? dbg->paused : false;
    uint32_t video_ctrl = board->console.video_ctrl;
    uint64_t scsi_act = board->scsi.activity_count;
    uint64_t eth_rx = board->eth.rx_packets;
    uint64_t eth_tx = board->eth.tx_packets;
    uint32_t last_trap = (uint32_t)cpu->last_trap;
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    debug_ctl_compute_vram_metrics(board, mem, &vram_nonzero, &vram_nonbg, &vram_hash);
    host_unlock(ctx->host);

    return s7_list(sc, 32,
                   s7_make_keyword(sc, "pc"), s7_make_integer(sc, (s7_int)pc),
                   s7_make_keyword(sc, "phase"), s7_make_keyword(sc, phase),
                   s7_make_keyword(sc, "sp"), s7_make_integer(sc, (s7_int)sp),
                   s7_make_keyword(sc, "fp"), s7_make_integer(sc, (s7_int)fp),
                   s7_make_keyword(sc, "lp"), s7_make_integer(sc, (s7_int)lp),
                   s7_make_keyword(sc, "instr"), s7_make_integer(sc, (s7_int)instr),
                   s7_make_keyword(sc, "cycles"), s7_make_integer(sc, (s7_int)cycles),
                   s7_make_keyword(sc, "leds"), s7_make_integer(sc, (s7_int)leds),
                   s7_make_keyword(sc, "halted"), s7_make_boolean(sc, halted),
                   s7_make_keyword(sc, "paused"), s7_make_boolean(sc, paused),
                   s7_make_keyword(sc, "vram-hash"), s7_make_integer(sc, (s7_int)vram_hash),
                   s7_make_keyword(sc, "vram-nonbg"), s7_make_integer(sc, (s7_int)vram_nonbg),
                   s7_make_keyword(sc, "vram-nonzero"), s7_make_integer(sc, (s7_int)vram_nonzero),
                   s7_make_keyword(sc, "video-ctrl"), s7_make_integer(sc, (s7_int)video_ctrl),
                   s7_make_keyword(sc, "scsi-act"), s7_make_integer(sc, (s7_int)scsi_act),
                   s7_make_keyword(sc, "eth-rx"), s7_make_integer(sc, (s7_int)eth_rx),
                   s7_make_keyword(sc, "eth-tx"), s7_make_integer(sc, (s7_int)eth_tx),
                   s7_make_keyword(sc, "last-trap"), s7_make_integer(sc, (s7_int)last_trap));
}

static s7_pointer scm_emu_instr_count(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu) {
        return s7_make_integer(sc, 0);
    }
    host_lock(ctx->host);
    uint64_t cnt = ctx->host->cpu->instr_count;
    host_unlock(ctx->host);
    return s7_make_integer(sc, (s7_int)cnt);
}

static s7_pointer scm_emu_pc(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu) {
        return s7_make_integer(sc, 0);
    }
    host_lock(ctx->host);
    uint32_t pc = (uint32_t)ctx->host->cpu->pc.q.pointer;
    host_unlock(ctx->host);
    return s7_make_integer(sc, (s7_int)pc);
}

static s7_pointer scm_emu_reg(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/reg: emulator not initialized")));
    }
    s7_pointer sym = s7_car(args);
    const char *name = sym_or_kw_name(sc, sym);
    if (!name) {
        return s7_wrong_type_arg_error(sc, "emu/reg", 1, sym, "symbol or keyword");
    }

    host_lock(ctx->host);
    const IvoryCpu *cpu = ctx->host->cpu;
    const MerlinBoard *board = ctx->host->board;
    const IvoryMem *mem = ctx->host->mem;
    const DebugCtlServer *dbg = ctx->host->dbg;
    s7_pointer res = s7_f(sc);

    if (ascii_ieq(name, "pc")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->pc.q.pointer);
    } else if (ascii_ieq(name, "phase")) {
        res = s7_make_keyword(sc, phase_kw_name(cpu->pc));
    } else if (ascii_ieq(name, "sp")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->sp.q.pointer);
    } else if (ascii_ieq(name, "fp")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->fp.q.pointer);
    } else if (ascii_ieq(name, "lp")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->lp.q.pointer);
    } else if (ascii_ieq(name, "macro-sp")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->macro_sp.q.pointer);
    } else if (ascii_ieq(name, "continuation") || ascii_ieq(name, "cont")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->continuation.q.pointer);
    } else if (ascii_ieq(name, "ea")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->ea.q.pointer);
    } else if (ascii_ieq(name, "cr")) {
        res = s7_make_integer(sc, (s7_int)cpu->cr.raw);
    } else if (ascii_ieq(name, "alu-ctrl")) {
        res = s7_make_integer(sc, (s7_int)cpu->alu_ctrl.raw);
    } else if (ascii_ieq(name, "bar0")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->bar[0].q.pointer);
    } else if (ascii_ieq(name, "bar1")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->bar[1].q.pointer);
    } else if (ascii_ieq(name, "bar2")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->bar[2].q.pointer);
    } else if (ascii_ieq(name, "bar3")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->bar[3].q.pointer);
    } else if (ascii_ieq(name, "leds")) {
        res = s7_make_integer(sc, (s7_int)board->leds);
    } else if (ascii_ieq(name, "instr") || ascii_ieq(name, "instr-count")) {
        res = s7_make_integer(sc, (s7_int)cpu->instr_count);
    } else if (ascii_ieq(name, "cycles") || ascii_ieq(name, "cycle-count")) {
        res = s7_make_integer(sc, (s7_int)cpu->cycle_count);
    } else if (ascii_ieq(name, "preempt")) {
        res = s7_make_integer(sc, (s7_int)cpu->preempt_reg);
    } else if (ascii_ieq(name, "microsecond-clock")) {
        res = s7_make_integer(sc, (s7_int)cpu->microsecond_clock);
    } else if (ascii_ieq(name, "chip-revision")) {
        res = s7_make_integer(sc, (s7_int)cpu->chip_revision);
    } else if (ascii_ieq(name, "last-trap")) {
        res = s7_make_integer(sc, (s7_int)(uint32_t)cpu->last_trap);
    } else if (ascii_ieq(name, "last-status")) {
        res = s7_make_integer(sc, (s7_int)cpu->last_status);
    } else if (ascii_ieq(name, "halted")) {
        res = s7_make_boolean(sc, cpu->halted);
    } else if (ascii_ieq(name, "paused")) {
        res = s7_make_boolean(sc, dbg ? dbg->paused : false);
    } else if (ascii_ieq(name, "scsi-act")) {
        res = s7_make_integer(sc, (s7_int)board->scsi.activity_count);
    } else if (ascii_ieq(name, "eth-rx")) {
        res = s7_make_integer(sc, (s7_int)board->eth.rx_packets);
    } else if (ascii_ieq(name, "eth-tx")) {
        res = s7_make_integer(sc, (s7_int)board->eth.tx_packets);
    } else if (ascii_ieq(name, "video-ctrl")) {
        res = s7_make_integer(sc, (s7_int)board->console.video_ctrl);
    } else if (ascii_ieq(name, "vram-hash") || ascii_ieq(name, "vram-nonbg") ||
               ascii_ieq(name, "vram-nonzero")) {
        size_t nz = 0U, nb = 0U;
        uint64_t h = 0U;
        debug_ctl_compute_vram_metrics(board, mem, &nz, &nb, &h);
        if (ascii_ieq(name, "vram-hash")) {
            res = s7_make_integer(sc, (s7_int)h);
        } else if (ascii_ieq(name, "vram-nonbg")) {
            res = s7_make_integer(sc, (s7_int)nb);
        } else {
            res = s7_make_integer(sc, (s7_int)nz);
        }
    } else {
        host_unlock(ctx->host);
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 2, s7_make_string(sc, "emu/reg: unknown register ~S"), sym));
    }

    host_unlock(ctx->host);
    return res;
}

static s7_pointer scm_emu_vma_or_pma(s7_scheme *sc, s7_pointer args, bool is_vma) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const char *fn = is_vma ? "emu/vma" : "emu/pma";
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->mem) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "memory not initialized")));
    }
    const IvoryCoreApi *api = host_api(ctx->host);
    if (!api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "core API not loaded")));
    }
    s7_pointer p_addr = s7_car(args);
    if (!s7_is_integer(p_addr) || s7_integer(p_addr) < 0 || s7_integer(p_addr) > (s7_int)UINT32_MAX) {
        return s7_wrong_type_arg_error(sc, fn, 1, p_addr, "uint32 address");
    }
    uint32_t addr = (uint32_t)s7_integer(p_addr);
    s7_pointer rest = s7_cdr(args);
    bool list_mode = false;
    uint32_t count = 1U;
    if (s7_is_pair(rest)) {
        s7_pointer p_cnt = s7_car(rest);
        if (!s7_is_integer(p_cnt) || s7_integer(p_cnt) < 0 || s7_integer(p_cnt) > 4096) {
            return s7_wrong_type_arg_error(sc, fn, 2, p_cnt, "integer 0..4096");
        }
        list_mode = true;
        count = (uint32_t)s7_integer(p_cnt);
    }

    host_lock(ctx->host);
    if (!list_mode) {
        IvoryWord w;
        bool ok = is_vma ? api->ivory_mem_peek_vma(ctx->host->cpu, addr, &w, NULL)
                         : api->ivory_mem_peek_pma(ctx->host->mem, addr, &w);
        host_unlock(ctx->host);
        return ok ? make_word_plist(sc, w) : s7_f(sc);
    }

    s7_pointer out = s7_nil(sc);
    for (uint32_t i = count; i > 0U; i--) {
        uint32_t a = addr + (i - 1U);
        IvoryWord w;
        bool ok = is_vma ? api->ivory_mem_peek_vma(ctx->host->cpu, a, &w, NULL)
                         : api->ivory_mem_peek_pma(ctx->host->mem, a, &w);
        s7_pointer item = ok ? make_word_plist(sc, w) : s7_f(sc);
        out = s7_cons(sc, item, out);
    }
    host_unlock(ctx->host);
    return out;
}

static s7_pointer scm_emu_vma(s7_scheme *sc, s7_pointer args) {
    return scm_emu_vma_or_pma(sc, args, true);
}

static s7_pointer scm_emu_pma(s7_scheme *sc, s7_pointer args) {
    return scm_emu_vma_or_pma(sc, args, false);
}

static s7_pointer scm_emu_word(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_dtp = s7_car(args);
    s7_pointer p_ptr = s7_cadr(args);
    s7_pointer rest = s7_cddr(args);
    if (!s7_is_integer(p_dtp) || s7_integer(p_dtp) < 0 || s7_integer(p_dtp) > 63) {
        return s7_wrong_type_arg_error(sc, "emu/word", 1, p_dtp, "0..63 dtp");
    }
    if (!s7_is_integer(p_ptr)) {
        return s7_wrong_type_arg_error(sc, "emu/word", 2, p_ptr, "integer pointer");
    }
    uint8_t cdr = 0U;
    if (s7_is_pair(rest)) {
        s7_pointer p_cdr = s7_car(rest);
        if (!s7_is_integer(p_cdr) || s7_integer(p_cdr) < 0 || s7_integer(p_cdr) > 3) {
            return s7_wrong_type_arg_error(sc, "emu/word", 3, p_cdr, "0..3 cdr");
        }
        cdr = (uint8_t)s7_integer(p_cdr);
    }
    IvoryWord w = ivory_make_word((IvoryCdrCode)cdr, (IvoryDataType)s7_integer(p_dtp),
                                  (uint32_t)(uint64_t)s7_integer(p_ptr));
    return make_word_plist(sc, w);
}

static s7_pointer scm_emu_disasm(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->dbg) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/disasm: machine unavailable")));
    }

    bool has_vma = false;
    uint32_t vma = 0U;
    uint32_t count = 16U;
    bool lisp_mode = false;

    s7_pointer cur = args;
    int pos = 0;
    while (s7_is_pair(cur)) {
        s7_pointer item = s7_car(cur);
        if (s7_is_keyword(item) && strcmp(s7_symbol_name(s7_keyword_to_symbol(sc, item)), "lisp") == 0) {
            lisp_mode = true;
        } else if (pos == 0 && s7_is_integer(item)) {
            has_vma = true;
            vma = (uint32_t)(uint64_t)s7_integer(item);
            pos++;
        } else if (pos == 1 && s7_is_integer(item)) {
            s7_int c = s7_integer(item);
            if (c > 0 && c <= 256) {
                count = (uint32_t)c;
            }
            pos++;
        } else if (s7_is_boolean(item)) {
            lisp_mode = s7_boolean(sc, item);
        }
        cur = s7_cdr(cur);
    }

    char cmd[128];
    if (has_vma) {
        (void)snprintf(cmd, sizeof(cmd), "disasm %s0x%08X %u",
                       lisp_mode ? "--lisp " : "", vma, (unsigned)count);
    } else {
        (void)snprintf(cmd, sizeof(cmd), "disasm %s", lisp_mode ? "--lisp" : "");
    }
    return scm_emu_cmd(sc, s7_list(sc, 1, s7_make_string(sc, cmd)));
}

static s7_pointer scm_emu_bt_sym(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->get_api) {
        return s7_nil(sc);
    }
    const IvoryCoreApi *api = ctx->host->get_api(ctx->host->host_ctx);
    if (!api) {
        return s7_nil(sc);
    }
    size_t max_frames = 16U;
    if (s7_is_pair(args) && s7_is_integer(s7_car(args))) {
        s7_int m = s7_integer(s7_car(args));
        if (m > 0 && m <= (s7_int)IVORY_SYM_MAX_BT_FRAMES) {
            max_frames = (size_t)m;
        }
    }

    IvorySymFrame frames[IVORY_SYM_MAX_BT_FRAMES];
    host_lock(ctx->host);
    size_t n = ivory_sym_backtrace(api, ctx->host->cpu, frames, max_frames);
    host_unlock(ctx->host);

    s7_pointer out = s7_nil(sc);
    for (size_t i = n; i > 0U; i--) {
        const IvorySymFrame *fr = &frames[i - 1U];
        s7_pointer item = s7_list(sc, 14,
                                  s7_make_keyword(sc, "index"),  s7_make_integer(sc, (s7_int)fr->index),
                                  s7_make_keyword(sc, "fp"),     s7_make_integer(sc, (s7_int)fr->fp),
                                  s7_make_keyword(sc, "pc"),     s7_make_integer(sc, (s7_int)fr->pc_vma),
                                  s7_make_keyword(sc, "odd"),    fr->pc_odd ? s7_t(sc) : s7_f(sc),
                                  s7_make_keyword(sc, "args"),   s7_make_integer(sc, (s7_int)fr->arg_size),
                                  s7_make_keyword(sc, "fn"),     s7_make_string(sc, fr->fn.found ? fr->fn.name : ""),
                                  s7_make_keyword(sc, "offset"), s7_make_integer(sc, (s7_int)fr->fn.word_offset));
        out = s7_cons(sc, item, out);
    }
    return out;
}

static s7_pointer scm_emu_inspect(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->get_api) {
        return s7_f(sc);
    }
    const IvoryCoreApi *api = ctx->host->get_api(ctx->host->host_ctx);
    if (!api) {
        return s7_f(sc);
    }
    s7_pointer p_vma = s7_car(args);
    if (!s7_is_integer(p_vma)) {
        return s7_wrong_type_arg_error(sc, "emu/inspect", 1, p_vma, "integer vma");
    }
    uint32_t vma = (uint32_t)(uint64_t)s7_integer(p_vma);
    IvoryWord w;
    char desc[160];
    desc[0] = '\0';
    host_lock(ctx->host);
    bool ok = ivory_sym_peek_vma(api, ctx->host->cpu, vma, &w, NULL);
    if (ok) {
        ivory_sym_describe_word(api, ctx->host->cpu, w, desc, sizeof(desc));
    }
    host_unlock(ctx->host);
    if (!ok) {
        return s7_f(sc);
    }
    return s7_list(sc, 10,
                   s7_make_keyword(sc, "vma"),     s7_make_integer(sc, (s7_int)vma),
                   s7_make_keyword(sc, "cdr"),     s7_make_integer(sc, (s7_int)w.q.cdr_code),
                   s7_make_keyword(sc, "dtp"),     s7_make_integer(sc, (s7_int)w.q.data_type),
                   s7_make_keyword(sc, "pointer"), s7_make_integer(sc, (s7_int)(uint32_t)w.q.pointer),
                   s7_make_keyword(sc, "summary"), s7_make_string(sc, desc));
}

static s7_pointer scm_emu_trap_info(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu) {
        return s7_f(sc);
    }
    const IvoryCoreApi *api = ctx->host->get_api ? ctx->host->get_api(ctx->host->host_ctx) : NULL;
    IvorySymTrapInfo ti;
    host_lock(ctx->host);
    ivory_sym_resolve_trap(api, ctx->host->cpu, &ti);
    host_unlock(ctx->host);
    return s7_list(sc, 14,
                   s7_make_keyword(sc, "trap-mode"),  s7_make_string(sc, ti.trap_mode_name),
                   s7_make_keyword(sc, "last-trap"),  s7_make_integer(sc, (s7_int)ti.last_trap),
                   s7_make_keyword(sc, "trap-name"),  s7_make_string(sc, ti.trap_name),
                   s7_make_keyword(sc, "fault-vma"),  s7_make_integer(sc, (s7_int)ti.fault_vma),
                   s7_make_keyword(sc, "handler"),    s7_make_integer(sc, (s7_int)ti.handler_vma),
                   s7_make_keyword(sc, "microstate"), ti.has_microstate ? s7_make_integer(sc, (s7_int)ti.microstate) : s7_f(sc),
                   s7_make_keyword(sc, "microstate-name"), s7_make_string(sc, ti.microstate_name));
}

static s7_pointer scm_emu_pause(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board || !ctx->host->dbg) {
        return s7_f(sc);
    }
    host_lock(ctx->host);
    if (!ctx->host->cpu->halted) {
        ctx->host->dbg->paused = true;
        ctx->host->board->console.cpu_paused = true;
    } else {
        ctx->host->dbg->paused = false;
        ctx->host->board->console.cpu_halted = true;
        ctx->host->board->console.cpu_paused = false;
    }
    if (ctx->host->set_paused) {
        ctx->host->set_paused(ctx->host->host_ctx, ctx->host->dbg->paused);
    }
    host_unlock(ctx->host);
    return s7_t(sc);
}

static void sync_identity_and_nvram_locked(const EmuScriptHost *h);

static s7_pointer scm_emu_resume(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board || !ctx->host->dbg) {
        return s7_f(sc);
    }
    const IvoryCoreApi *api = host_api(ctx->host);
    host_lock(ctx->host);
    if (ctx->host->dbg->powered_off) {
        /* Resuming a powered-off machine == pressing Power On. */
        char err_buf[256] = {0};
        IvoryStatus st = debug_ctl_power_reset(ctx->host->dbg, ctx->host->cpu, ctx->host->board,
                                               true, err_buf, sizeof(err_buf));
        if (st == IVORY_OK) {
            sync_identity_and_nvram_locked(ctx->host);
            if (ctx->host->set_paused) {
                ctx->host->set_paused(ctx->host->host_ctx, false);
            }
        }
        host_unlock(ctx->host);
        if (st != IVORY_OK) {
            return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                            s7_list(sc, 1, s7_make_string(sc, err_buf[0] ? err_buf
                                                              : "power-on failed")));
        }
        if (ctx->host->request_wake) {
            ctx->host->request_wake(ctx->host->host_ctx);
        }
        return s7_t(sc);
    }
    if (ctx->host->cpu->halted) {
        host_unlock(ctx->host);
        return s7_f(sc);
    }
    if (api && ctx->host->mem) {
        api->ivory_mem_watch_clear_hit(ctx->host->mem);
    }
    ctx->host->dbg->paused = false;
    ctx->host->dbg->break_hit = false;
    ctx->host->board->console.cpu_paused = false;
    ctx->host->cpu->external_clock = ctx->host->dbg->realtime_clock;
    debug_ctl_clock_reset_anchor(ctx->host->dbg);
    if (ctx->host->set_paused) {
        ctx->host->set_paused(ctx->host->host_ctx, false);
    }
    host_unlock(ctx->host);
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_paused_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->dbg) {
        return s7_f(sc);
    }
    host_lock(ctx->host);
    bool p = ctx->host->dbg->paused;
    host_unlock(ctx->host);
    return s7_make_boolean(sc, p);
}

static s7_pointer scm_emu_halted_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu) {
        return s7_f(sc);
    }
    host_lock(ctx->host);
    bool h = ctx->host->cpu->halted;
    host_unlock(ctx->host);
    return s7_make_boolean(sc, h);
}

static s7_pointer scm_emu_nmi(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/nmi: core not initialized")));
    }
    host_lock(ctx->host);
    if (ctx->host->dbg && ctx->host->dbg->ckpts) {
        ivory_ckpt_record_nmi(ctx->host->dbg->ckpts, ctx->host->cpu->instr_count);
    }
    (void)ivory_host_assert_nmi(api, ctx->host->cpu, ctx->host->board, false);
    ctx->host->board->console.cpu_halted = ctx->host->cpu->halted;
    if (ctx->host->dbg) {
        if (!ctx->host->cpu->halted) {
            ctx->host->dbg->break_hit = false;
            ctx->host->board->console.cpu_paused = ctx->host->dbg->paused;
        } else {
            ctx->host->board->console.cpu_paused = false;
        }
    }
    host_unlock(ctx->host);
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return scm_emu_state(sc, s7_nil(sc));
}

static s7_pointer scm_emu_warm_reset(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/warm-reset: core not initialized")));
    }
    host_lock(ctx->host);
    if (ctx->host->dbg && ctx->host->dbg->ckpts) {
        ivory_ckpt_record_reset(ctx->host->dbg->ckpts, ctx->host->cpu->instr_count);
    }
    api->merlin_warm_reset(ctx->host->board);
    (void)api->ivory_cpu_assert_init(ctx->host->cpu);
    if (ctx->host->dbg) {
        ctx->host->dbg->break_hit = false;
        ctx->host->cpu->external_clock = ctx->host->dbg->realtime_clock;
        debug_ctl_clock_reset_anchor(ctx->host->dbg);
        if (ctx->host->dbg->video_rec.active) {
            ctx->host->dbg->video_rec.has_last_us = false;
        }
        ctx->host->board->console.cpu_paused = ctx->host->dbg->paused;
    }
    ctx->host->board->console.cpu_halted = false;
    host_unlock(ctx->host);
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return scm_emu_state(sc, s7_nil(sc));
}

static void sync_identity_and_nvram_locked(const EmuScriptHost *h) {
    const IvoryCoreApi *api = host_api(h);
    if (!h || !h->cfg || !h->board || !api) {
        return;
    }
    if (h->cfg->nvram_path[0] != '\0') {
        FILE *fp = fopen(h->cfg->nvram_path, "rb");
        if (fp) {
            fclose(fp);
            (void)api->nvram_mk48t02_load_file(&h->board->nvram, h->cfg->nvram_path);
        }
    }
    if (api->merlin_set_identity) {
        api->merlin_set_identity(h->board, &h->cfg->identity);
    }
    if (h->cfg->has_custom_mac) {
        api->merlin_set_mac(h->board, h->cfg->identity.mac_addr);
    }
    if (h->mem) {
        api->ivory_boot_comm_init_xl1200(h->mem);
    }
}

static s7_pointer scm_emu_power_reset(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board || !ctx->host->dbg) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/power-reset: not initialized")));
    }
    bool unpause = s7_is_pair(args) ? s7_boolean(sc, s7_car(args)) : false;
    char err_buf[256] = {0};

    host_lock(ctx->host);
    IvoryStatus st = debug_ctl_power_reset(ctx->host->dbg, ctx->host->cpu, ctx->host->board,
                                           unpause, err_buf, sizeof(err_buf));
    if (st == IVORY_OK) {
        sync_identity_and_nvram_locked(ctx->host);
        if (ctx->host->set_paused) {
            ctx->host->set_paused(ctx->host->host_ctx, ctx->host->dbg->paused);
        }
    }
    host_unlock(ctx->host);

    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err_buf[0] ? err_buf : "power-reset failed")));
    }
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return scm_emu_state(sc, s7_nil(sc));
}

static s7_pointer scm_emu_nvram_save(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->board || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/nvram-save: not initialized")));
    }
    const char *path = NULL;
    if (s7_is_pair(args)) {
        if (!s7_is_string(s7_car(args))) {
            return s7_wrong_type_arg_error(sc, "emu/nvram-save", 1, s7_car(args), "string");
        }
        path = s7_string(s7_car(args));
    } else if (ctx->host->cfg && ctx->host->cfg->nvram_path[0] != '\0') {
        path = ctx->host->cfg->nvram_path;
    }
    if (!path || path[0] == '\0') {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/nvram-save: no nvram path configured")));
    }
    host_lock(ctx->host);
    IvoryStatus st = api->nvram_mk48t02_save_file(&ctx->host->board->nvram, path);
    host_unlock(ctx->host);
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/nvram-save: I/O error")));
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_rtc_year(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_year = s7_car(args);
    if (!s7_is_integer(p_year)) {
        return s7_wrong_type_arg_error(sc, "emu/rtc-year", 1, p_year, "integer year");
    }
    int64_t year = (int64_t)s7_integer(p_year);
    uint32_t month = 6U;
    uint32_t day = 15U;
    int64_t hour = 12;
    int64_t min = 0;
    int64_t sec = 0;

    s7_pointer r = s7_cdr(args);
    if (s7_is_pair(r)) {
        month = (uint32_t)s7_integer(s7_car(r));
        r = s7_cdr(r);
        if (s7_is_pair(r)) {
            day = (uint32_t)s7_integer(s7_car(r));
            r = s7_cdr(r);
            if (s7_is_pair(r)) {
                hour = (int64_t)s7_integer(s7_car(r));
                r = s7_cdr(r);
                if (s7_is_pair(r)) {
                    min = (int64_t)s7_integer(s7_car(r));
                    r = s7_cdr(r);
                    if (s7_is_pair(r)) {
                        sec = (int64_t)s7_integer(s7_car(r));
                    }
                }
            }
        }
    }
    if (month < 1U || month > 12U || day < 1U || day > 31U) {
        return s7_out_of_range_error(sc, "emu/rtc-year", 0, p_year, "invalid month/day");
    }
    int64_t days = days_from_civil(year, month, day);
    int64_t target_utc = days * 86400 + hour * 3600 + min * 60 + sec;
    int64_t now_utc = (int64_t)time(NULL);
    return s7_make_integer(sc, (s7_int)(target_utc - now_utc));
}

static s7_pointer scm_emu_rtc_shift_28y(s7_scheme *sc, s7_pointer args) {
    (void)args;
    return s7_make_integer(sc, (s7_int)XL1200_RTC_Y2K_SHIFT_SEC);
}

static s7_pointer scm_emu_push_named_key(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->board || !ctx->host->cpu || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/key: emulator not initialized")));
    }
    s7_pointer p_name = s7_car(args);
    bool down = s7_boolean(sc, s7_cadr(args));
    bool up = s7_boolean(sc, s7_caddr(args));
    if (!s7_is_string(p_name)) {
        return s7_wrong_type_arg_error(sc, "emu/%push-named-key", 1, p_name, "string");
    }

    host_lock(ctx->host);
    Xl1200Console *con = &ctx->host->board->console;
    uint16_t old_tail = con->kbd_tail;
    bool ok = api->console_hw_push_named_key(con, s7_string(p_name), down, up);
    if (ok) {
        ctx->host->board->dma_service_pending |= 0x01U;
        if (ctx->host->dbg && ctx->host->dbg->ckpts) {
            uint16_t t = old_tail;
            while (t != con->kbd_tail) {
                ivory_ckpt_record_key(ctx->host->dbg->ckpts,
                                      ctx->host->cpu->instr_count, con->kbd_queue[t]);
                t = (uint16_t)((t + 1U) & (XL1200_KBD_QUEUE_CAP - 1U));
            }
        }
    }
    host_unlock(ctx->host);
    if (!ok) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 2, s7_make_string(sc, "unknown key name: ~A"), p_name));
    }
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_push_ascii(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->board || !ctx->host->cpu || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/type-line: emulator not initialized")));
    }
    s7_pointer p_ch = s7_car(args);
    if (!s7_is_integer(p_ch)) {
        return s7_wrong_type_arg_error(sc, "emu/%push-ascii", 1, p_ch, "integer");
    }
    int ch = (int)s7_integer(p_ch);

    host_lock(ctx->host);
    Xl1200Console *con = &ctx->host->board->console;
    uint16_t old_tail = con->kbd_tail;
    bool ok = api->console_hw_push_ascii(con, ch);
    if (ok) {
        ctx->host->board->dma_service_pending |= 0x01U;
        if (ctx->host->dbg && ctx->host->dbg->ckpts) {
            uint16_t t = old_tail;
            while (t != con->kbd_tail) {
                ivory_ckpt_record_key(ctx->host->dbg->ckpts,
                                      ctx->host->cpu->instr_count, con->kbd_queue[t]);
                t = (uint16_t)((t + 1U) & (XL1200_KBD_QUEUE_CAP - 1U));
            }
        }
    }
    host_unlock(ctx->host);
    if (!ok) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 2, s7_make_string(sc, "unsupported ASCII char: ~S"), p_ch));
    }
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_mouse(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    if (!ctx || !ctx->host || !ctx->host->board || !ctx->host->cpu || !api) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/mouse: emulator not initialized")));
    }
    s7_pointer p_dx = s7_car(args);
    s7_pointer p_dy = s7_cadr(args);
    s7_pointer rest = s7_cddr(args);
    if (!s7_is_integer(p_dx) || !s7_is_integer(p_dy)) {
        return s7_wrong_type_arg_error(sc, "emu/mouse", 1, p_dx, "integer");
    }
    int32_t dx = (int32_t)s7_integer(p_dx);
    int32_t dy = (int32_t)s7_integer(p_dy);

    host_lock(ctx->host);
    uint8_t btn = ctx->host->board->console.mouse_buttons;
    if (s7_is_pair(rest)) {
        btn = (uint8_t)s7_integer(s7_car(rest));
    }
    if (ctx->host->dbg && ctx->host->dbg->ckpts) {
        ivory_ckpt_record_mouse(ctx->host->dbg->ckpts, ctx->host->cpu->instr_count, dx, dy, btn);
    }
    api->console_hw_push_mouse(&ctx->host->board->console, dx, dy, btn);
    ctx->host->board->dma_service_pending |= 0x01U;
    host_unlock(ctx->host);
    if (ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_is_async_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    bool async = (ctx && ctx->host && ctx->host->is_running &&
                  ctx->host->is_running(ctx->host->host_ctx));
    return s7_make_boolean(sc, async);
}

static s7_pointer scm_emu_quit_requested_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host) {
        return s7_f(sc);
    }
    host_lock(ctx->host);
    bool q = (ctx->host->dbg && ctx->host->dbg->quit_requested) ||
             (ctx->host->board && ctx->host->board->console.quit_requested);
    host_unlock(ctx->host);
    return s7_make_boolean(sc, q);
}

static s7_pointer scm_emu_set_ceiling(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->script_step_ceiling) {
        return s7_f(sc);
    }
    s7_pointer p_val = s7_car(args);
    uint64_t next_ceil = UINT64_MAX;
    if (s7_is_integer(p_val) && s7_integer(p_val) > 0) {
        next_ceil = (uint64_t)s7_integer(p_val);
    }
    host_lock(ctx->host);
    uint64_t prev = *ctx->host->script_step_ceiling;
    *ctx->host->script_step_ceiling = next_ceil;
    host_unlock(ctx->host);
    if (next_ceil != prev && ctx->host->request_wake) {
        ctx->host->request_wake(ctx->host->host_ctx);
    }
    return s7_make_boolean(sc, next_ceil != UINT64_MAX);
}

static s7_pointer scm_emu_sync_step(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cpu || !ctx->host->board) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/wait: emulator not initialized")));
    }
    s7_pointer p_n = s7_car(args);
    if (!s7_is_integer(p_n) || s7_integer(p_n) <= 0) {
        return s7_make_integer(sc, 0);
    }
    uint64_t steps = (uint64_t)s7_integer(p_n);

    uint64_t before = ctx->host->cpu->instr_count;
    IvoryStatus st = IVORY_OK;
    if (ctx->host->run_sync_steps) {
        st = ctx->host->run_sync_steps(ctx->host->host_ctx, steps);
    } else {
        st = debug_ctl_run_budget(ctx->host->cpu, ctx->host->board, ctx->host->mem,
                                  ctx->host->dbg, steps, 0U, false,
                                  ctx->host->sdl_opened, NULL);
    }
    uint64_t executed = ctx->host->cpu->instr_count - before;
    if ((int)st < 0) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 2, s7_make_string(sc, "guest execution failed: ~A"),
                                s7_make_string(sc, debug_ctl_status_name(st))));
    }
    return s7_make_integer(sc, (s7_int)executed);
}

static s7_pointer scm_emu_register_action_c(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx) {
        return s7_f(sc);
    }
    const char *sym = sym_or_kw_name(sc, s7_car(args));
    const char *label = s7_is_string(s7_cadr(args)) ? s7_string(s7_cadr(args)) : "";
    const char *menu = s7_is_string(s7_caddr(args)) ? s7_string(s7_caddr(args)) : "Custom";
    const char *hotkey = s7_is_string(s7_cadddr(args)) ? s7_string(s7_cadddr(args)) : "";
    if (!sym || sym[0] == '\0') {
        return s7_f(sc);
    }

    size_t idx = ctx->num_actions;
    for (size_t i = 0U; i < ctx->num_actions; i++) {
        if (strcmp(ctx->actions[i].sym, sym) == 0) {
            idx = i;
            break;
        }
    }
    if (idx >= EMU_SCRIPT_MAX_ACTIONS) {
        return s7_f(sc);
    }
    if (idx == ctx->num_actions) {
        ctx->num_actions++;
    }
    safe_copy(ctx->actions[idx].sym, sizeof(ctx->actions[idx].sym), sym);
    safe_copy(ctx->actions[idx].label, sizeof(ctx->actions[idx].label),
              label[0] ? label : sym);
    safe_copy(ctx->actions[idx].menu, sizeof(ctx->actions[idx].menu),
              menu[0] ? menu : "Custom");
    safe_copy(ctx->actions[idx].hotkey, sizeof(ctx->actions[idx].hotkey), hotkey);
    return s7_t(sc);
}

static s7_pointer scm_emu_add_break_c(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_vma = s7_car(args);
    if (!s7_is_integer(p_vma) || s7_integer(p_vma) < 0 || s7_integer(p_vma) > (s7_int)UINT32_MAX) {
        return s7_wrong_type_arg_error(sc, "emu/on-break", 1, p_vma, "uint32 vma");
    }
    if (!ctx || !ctx->host || !ctx->host->dbg) {
        return s7_f(sc);
    }
    uint32_t vma = (uint32_t)s7_integer(p_vma);
    host_lock(ctx->host);
    DebugCtlServer *dbg = ctx->host->dbg;
    bool ok = debug_ctl_has_breakpoint(dbg, vma);
    if (!ok && dbg->num_breakpoints < DEBUG_CTL_MAX_BREAKPOINTS) {
        dbg->breakpoints[dbg->num_breakpoints++] = vma;
        ok = true;
    }
    host_unlock(ctx->host);
    return s7_make_boolean(sc, ok);
}

static s7_pointer scm_emu_add_watch_c(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    const IvoryCoreApi *api = ctx ? host_api(ctx->host) : NULL;
    s7_pointer p_kind = s7_car(args);
    s7_pointer p_addr = s7_cadr(args);
    bool is_vma = kw_eq(sc, p_kind, "vma");
    if (!is_vma && !kw_eq(sc, p_kind, "pma")) {
        return s7_wrong_type_arg_error(sc, "emu/on-watch", 1, p_kind, ":pma or :vma");
    }
    if (!s7_is_integer(p_addr) || s7_integer(p_addr) < 0 || s7_integer(p_addr) > (s7_int)UINT32_MAX) {
        return s7_wrong_type_arg_error(sc, "emu/on-watch", 2, p_addr, "uint32 address");
    }
    if (!ctx || !ctx->host || !ctx->host->mem || !api) {
        return s7_f(sc);
    }
    uint32_t idx = 0U;
    host_lock(ctx->host);
    bool ok = api->ivory_mem_watch_add(ctx->host->mem, is_vma, (uint32_t)s7_integer(p_addr), &idx);
    host_unlock(ctx->host);
    return s7_make_boolean(sc, ok);
}

static s7_pointer scm_emu_record_task_err(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (ctx && s7_is_string(s7_car(args))) {
        safe_copy(ctx->last_error, sizeof(ctx->last_error), s7_string(s7_car(args)));
        ctx->has_error = true;
        fprintf(stderr, "[s7] %s\n", ctx->last_error);
    }
    return s7_unspecified(sc);
}

static Xl1200Audio *host_audio(const EmuScriptHost *h) {
    return (h && h->dbg && h->dbg->audio_host) ? (Xl1200Audio *)h->dbg->audio_host : NULL;
}

static s7_pointer scm_emu_audio_muted_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (audio) {
        return s7_make_boolean(sc, sdl_audio_is_muted(audio));
    }
    if (ctx && ctx->host && ctx->host->cfg) {
        return s7_make_boolean(sc, !ctx->host->cfg->audio_enabled);
    }
    return s7_f(sc);
}

static s7_pointer scm_emu_audio_mute_set(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    bool muted = s7_boolean(sc, s7_car(args));
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (audio) {
        sdl_audio_set_muted(audio, muted);
    }
    return s7_make_boolean(sc, muted);
}

static s7_pointer scm_emu_audio_volume(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (audio) {
        return s7_make_integer(sc, (s7_int)sdl_audio_get_volume(audio));
    }
    if (ctx && ctx->host && ctx->host->cfg) {
        uint32_t v = ctx->host->cfg->audio_volume;
        return s7_make_integer(sc, (s7_int)(v <= 100U ? v : XL1200_AUDIO_DEFAULT_VOLUME));
    }
    return s7_make_integer(sc, (s7_int)XL1200_AUDIO_DEFAULT_VOLUME);
}

static s7_pointer scm_emu_audio_volume_set(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_vol = s7_car(args);
    if (!s7_is_integer(p_vol) || s7_integer(p_vol) < 0 || s7_integer(p_vol) > 100) {
        return s7_wrong_type_arg_error(sc, "emu/audio-volume!", 1, p_vol, "integer 0..100");
    }
    uint8_t vol = (uint8_t)s7_integer(p_vol);
    if (ctx && ctx->host && ctx->host->cfg) {
        ctx->host->cfg->audio_volume = (uint32_t)vol;
    }
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (audio) {
        sdl_audio_set_volume(audio, vol);
    }
    return s7_make_integer(sc, (s7_int)vol);
}

static s7_pointer scm_emu_audio_beep(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    uint32_t dur_ms = XL1200_AUDIO_TEST_BEEP_MS;
    if (s7_is_pair(args)) {
        s7_pointer p_ms = s7_car(args);
        if (!s7_is_integer(p_ms) || s7_integer(p_ms) <= 0 || s7_integer(p_ms) > 5000) {
            return s7_wrong_type_arg_error(sc, "emu/audio-beep", 1, p_ms, "integer 1..5000 ms");
        }
        dur_ms = (uint32_t)s7_integer(p_ms);
    }
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (!audio) {
        return s7_f(sc);
    }
    sdl_audio_test_beep(audio, dur_ms);
    return s7_t(sc);
}

/* ========================================================================== *
 * Pure-Scheme Prelude (call/cc *emu-tasks*, Macros, Waits, Hooks, Actions)   *
 * ========================================================================== */

static const char g_s7_prelude[] =
    "(define *emu-tasks* '())\n"
    "(define *emu-actions* '())\n"
    "(define *emu-hooks* (make-hash-table 8))\n"
    "(define *emu-next-task-id* 1)\n"
    "(define *emu-yield-esc* #f)\n"
    "\n"
    "(define (emu/%format-catch args)\n"
    "  (if (and (pair? args) (pair? (cdr args)) (pair? (cadr args))\n"
    "           (string? (car (cadr args))))\n"
    "      (catch #t\n"
    "        (lambda () (apply format #f (cadr args)))\n"
    "        (lambda _ (object->string args)))\n"
    "      (object->string args)))\n"
    "\n"
    "(define (emu/%recompute-ceiling!)\n"
    "  (let ((best #f))\n"
    "    (for-each\n"
    "      (lambda (task)\n"
    "        (let ((c ((list-ref task 4))))\n"
    "          (if (and (integer? c) (> c 0))\n"
    "              (if (or (not best) (< c best))\n"
    "                  (set! best c)))))\n"
    "      *emu-tasks*)\n"
    "    (emu/%set-ceiling! (if best best 0))))\n"
    "\n"
    "(define (emu/spawn label thunk)\n"
    "  (let ((id *emu-next-task-id*))\n"
    "    (set! *emu-next-task-id* (+ id 1))\n"
    "    (set! *emu-tasks*\n"
    "          (append *emu-tasks*\n"
    "                  (list (list id label thunk (lambda () #t) (lambda () 0)))))\n"
    "    (emu/%recompute-ceiling!)\n"
    "    id))\n"
    "\n"
    "(define (emu/cancel-task! id-or-all)\n"
    "  (set! *emu-tasks*\n"
    "        (if (eq? id-or-all #t)\n"
    "            '()\n"
    "            (let loop ((xs *emu-tasks*) (acc '()))\n"
    "              (cond ((null? xs) (reverse acc))\n"
    "                    ((= (caar xs) id-or-all) (loop (cdr xs) acc))\n"
    "                    (else (loop (cdr xs) (cons (car xs) acc)))))))\n"
    "  (emu/%recompute-ceiling!))\n"
    "\n"
    "(define (emu/%run-sync-until! ready? ceiling-fn)\n"
    "  (let loop ()\n"
    "    (cond ((ready?) #t)\n"
    "          ((or (emu/halted?) (emu/%quit-requested?)) (ready?))\n"
    "          (else\n"
    "            (let* ((cur (emu/instr-count))\n"
    "                   (target (ceiling-fn))\n"
    "                   (steps (if (and (integer? target) (> target cur))\n"
    "                              (- target cur)\n"
    "                              50000)))\n"
    "              (if (<= steps 0)\n"
    "                  (ready?)\n"
    "                  (let ((exec (emu/%sync-step! steps)))\n"
    "                    (if (<= exec 0)\n"
    "                        (ready?)\n"
    "                        (loop)))))))))\n"
    "\n"
    "(define (emu/yield-until label ready? ceiling-fn)\n"
    "  (if *emu-yield-esc*\n"
    "      (call/cc\n"
    "        (lambda (k)\n"
    "          (let ((id *emu-next-task-id*))\n"
    "            (set! *emu-next-task-id* (+ id 1))\n"
    "            (set! *emu-tasks*\n"
    "                  (append *emu-tasks*\n"
    "                          (list (list id label (lambda () (k #t)) ready? ceiling-fn))))\n"
    "            (emu/%recompute-ceiling!)\n"
    "            (*emu-yield-esc* 'yielded))))\n"
    "      (emu/%run-sync-until! ready? ceiling-fn)))\n"
    "\n"
    "(define (emu/%run-coop thunk)\n"
    "  (call/cc\n"
    "    (lambda (esc)\n"
    "      (set! *emu-yield-esc* esc)\n"
    "      (catch #t\n"
    "        thunk\n"
    "        (lambda args\n"
    "          (emu/%record-task-err (emu/%format-catch args))\n"
    "          #f))))\n"
    "  (set! *emu-yield-esc* #f))\n"
    "\n"
    "(define (emu/%tick-tasks!)\n"
    "  (let ((cur *emu-tasks*)\n"
    "        (kept '())\n"
    "        (to-run '()))\n"
    "    (for-each\n"
    "      (lambda (task)\n"
    "        (if ((list-ref task 3))\n"
    "            (set! to-run (cons task to-run))\n"
    "            (set! kept (cons task kept))))\n"
    "      cur)\n"
    "    (set! *emu-tasks* (reverse kept))\n"
    "    (for-each (lambda (task) (emu/%run-coop (list-ref task 2)))\n"
    "              (reverse to-run))\n"
    "    (emu/%recompute-ceiling!)))\n"
    "\n"
    "(define-macro (with-paused-cpu . body)\n"
    "  `(let ((was-paused (emu/paused?)))\n"
    "     (dynamic-wind\n"
    "       (lambda () (emu/pause))\n"
    "       (lambda () ,@body)\n"
    "       (lambda () (if (not was-paused) (emu/resume))))))\n"
    "\n"
    "(define (emu/wait-steps n)\n"
    "  (if (<= n 0)\n"
    "      #t\n"
    "      (let ((target (+ (emu/instr-count) n)))\n"
    "        (emu/yield-until 'wait-steps\n"
    "                         (lambda () (or (>= (emu/instr-count) target)\n"
    "                                        (emu/halted?)\n"
    "                                        (emu/%quit-requested?)))\n"
    "                         (lambda () target)))))\n"
    "\n"
    "(define* (emu/wait-until pred? (max-steps 50000000) (slice 50000))\n"
    "  (let ((deadline (+ (emu/instr-count) max-steps)))\n"
    "    (emu/yield-until 'wait-until\n"
    "                     (lambda () (or (pred?)\n"
    "                                    (>= (emu/instr-count) deadline)\n"
    "                                    (emu/halted?)\n"
    "                                    (emu/%quit-requested?)))\n"
    "                     (lambda ()\n"
    "                       (let ((next (+ (emu/instr-count) slice)))\n"
    "                         (if (< next deadline) next deadline))))\n"
    "    (if (pred?) #t #f)))\n"
    "\n"
    "(define* (emu/wait-pc vma (max-steps 50000000) (slice 50000))\n"
    "  (emu/wait-until (lambda () (= (emu/pc) vma)) :max-steps max-steps :slice slice))\n"
    "\n"
    "(define* (emu/wait-leds mask val (max-steps 50000000) (slice 50000))\n"
    "  (emu/wait-until (lambda () (= (logand (emu/reg 'leds) mask) val))\n"
    "                  :max-steps max-steps :slice slice))\n"
    "\n"
    "(define* (emu/wait-vram-change (max-steps 20000000) (slice 50000))\n"
    "  (let ((init-hash (emu/reg 'vram-hash)))\n"
    "    (emu/wait-until (lambda () (not (= (emu/reg 'vram-hash) init-hash)))\n"
    "                    :max-steps max-steps :slice slice)))\n"
    "\n"
    "(define* (emu/wait-vram-stable (quiet-steps 200000) (max-steps 20000000) (slice 50000))\n"
    "  (let ((last-hash (emu/reg 'vram-hash))\n"
    "        (last-change (emu/instr-count)))\n"
    "    (emu/wait-until\n"
    "      (lambda ()\n"
    "        (let ((h (emu/reg 'vram-hash))\n"
    "              (now (emu/instr-count)))\n"
    "          (if (not (= h last-hash))\n"
    "              (begin (set! last-hash h) (set! last-change now) #f)\n"
    "              (>= (- now last-change) quiet-steps))))\n"
    "      :max-steps max-steps :slice slice)))\n"
    "\n"
    "(define* (emu/wait-genera-idle (quiet-steps 200000) (max-steps 50000000) (slice 50000))\n"
    "  (let ((last-scsi (emu/reg 'scsi-act))\n"
    "        (last-change (emu/instr-count)))\n"
    "    (emu/wait-until\n"
    "      (lambda ()\n"
    "        (let ((sa (emu/reg 'scsi-act))\n"
    "              (leds (emu/reg 'leds))\n"
    "              (now (emu/instr-count)))\n"
    "          (if (not (= sa last-scsi))\n"
    "              (begin (set! last-scsi sa) (set! last-change now) #f)\n"
    "              (and (zero? (logand leds #x02))\n"
    "                   (>= (- now last-change) quiet-steps)))))\n"
    "      :max-steps max-steps :slice slice)))\n"
    "\n"
    "(define (emu/%key-name name)\n"
    "  (cond ((string? name) name)\n"
    "        ((keyword? name) (symbol->string (keyword->symbol name)))\n"
    "        ((symbol? name) (symbol->string name))\n"
    "        (else (error 'wrong-type-arg \"key name expects string or symbol\"))))\n"
    "\n"
    "(define (emu/keydown name)\n"
    "  (emu/%push-named-key (emu/%key-name name) #t #f))\n"
    "\n"
    "(define (emu/keyup name)\n"
    "  (emu/%push-named-key (emu/%key-name name) #f #t))\n"
    "\n"
    "(define (emu/key name . opts)\n"
    "  (let* ((sname (emu/%key-name name))\n"
    "         (gap (cond ((null? opts) 50000)\n"
    "                    ((integer? (car opts)) (car opts))\n"
    "                    (else (emu/%plist-get opts :gap 50000)))))\n"
    "    (emu/%push-named-key sname #t #f)\n"
    "    (emu/wait-steps gap)\n"
    "    (emu/%push-named-key sname #f #t)\n"
    "    (emu/wait-steps gap)\n"
    "    (emu/state)))\n"
    "\n"
    "(define (emu/chord . keys)\n"
    "  (for-each (lambda (k) (emu/keydown k) (emu/wait-steps 25000)) keys)\n"
    "  (emu/wait-steps 50000)\n"
    "  (for-each (lambda (k) (emu/keyup k) (emu/wait-steps 25000)) (reverse keys))\n"
    "  (emu/state))\n"
    "\n"
    "(define *emu-serial-bufs* (vector \"\" \"\"))\n"
    "\n"
    "(define (emu/%serial-ch-idx ch)\n"
    "  (cond ((and (integer? ch) (or (= ch 0) (= ch 1))) ch)\n"
    "        ((or (eq? ch :a) (eq? ch 'a) (eq? ch :ch-a) (eq? ch 'ch-a)) 0)\n"
    "        ((or (eq? ch :b) (eq? ch 'b) (eq? ch :ch-b) (eq? ch 'ch-b)) 1)\n"
    "        ((and (string? ch) (or (string-ci=? ch \"a\") (string-ci=? ch \"0\"))) 0)\n"
    "        ((and (string? ch) (or (string-ci=? ch \"b\") (string-ci=? ch \"1\"))) 1)\n"
    "        (else (error 'wrong-type-arg \"serial channel expects :a, :b, 0, or 1\"))))\n"
    "\n"
    "(define (emu/%string-find hay needle)\n"
    "  (let ((hlen (string-length hay))\n"
    "        (nlen (string-length needle)))\n"
    "    (cond ((= nlen 0) 0)\n"
    "          ((> nlen hlen) #f)\n"
    "          (else\n"
    "            (let ((limit (- hlen nlen)))\n"
    "              (let outer ((i 0))\n"
    "                (cond ((> i limit) #f)\n"
    "                      (else\n"
    "                        (let inner ((j 0))\n"
    "                          (cond ((= j nlen) i)\n"
    "                                ((char=? (string-ref hay (+ i j)) (string-ref needle j))\n"
    "                                 (inner (+ j 1)))\n"
    "                                (else (outer (+ i 1)))))))))))))\n"
    "\n"
    "(define (emu/serial-drain! ch)\n"
    "  (let* ((idx (emu/%serial-ch-idx ch))\n"
    "         (chunk (emu/serial-read idx)))\n"
    "    (if (> (string-length chunk) 0)\n"
    "        (vector-set! *emu-serial-bufs* idx\n"
    "                     (string-append (vector-ref *emu-serial-bufs* idx) chunk)))\n"
    "    chunk))\n"
    "\n"
    "(define (emu/serial-buffer ch)\n"
    "  (emu/serial-drain! ch)\n"
    "  (vector-ref *emu-serial-bufs* (emu/%serial-ch-idx ch)))\n"
    "\n"
    "(define (emu/serial-clear! ch)\n"
    "  (emu/serial-drain! ch)\n"
    "  (vector-set! *emu-serial-bufs* (emu/%serial-ch-idx ch) \"\")\n"
    "  \"\")\n"
    "\n"
    "(define (emu/wait-serial-text ch pattern . opts)\n"
    "  (let* ((idx (emu/%serial-ch-idx ch))\n"
    "         (max-steps (cond ((null? opts) 50000000)\n"
    "                          ((integer? (car opts)) (car opts))\n"
    "                          (else (emu/%plist-get opts :max-steps 50000000))))\n"
    "         (slice (cond ((and (pair? opts) (integer? (car opts)) (pair? (cdr opts)))\n"
    "                       (cadr opts))\n"
    "                      (else (emu/%plist-get opts :slice 50000))))\n"
    "         (match-pos #f))\n"
    "    (if (not (string? pattern))\n"
    "        (error 'wrong-type-arg \"emu/wait-serial-text expects string pattern\"))\n"
    "    (emu/wait-until\n"
    "      (lambda ()\n"
    "        (emu/serial-drain! idx)\n"
    "        (let ((pos (emu/%string-find (vector-ref *emu-serial-bufs* idx) pattern)))\n"
    "          (if pos (begin (set! match-pos pos) #t) #f)))\n"
    "      :max-steps max-steps :slice slice)\n"
    "    (if match-pos\n"
    "        (let* ((buf (vector-ref *emu-serial-bufs* idx))\n"
    "               (cut (+ match-pos (string-length pattern)))\n"
    "               (out (substring buf 0 cut))\n"
    "               (rem (substring buf cut (string-length buf))))\n"
    "          (vector-set! *emu-serial-bufs* idx rem)\n"
    "          out)\n"
    "        #f)))\n"
    "\n"
    "(define emu/wait-serial emu/wait-serial-text)\n"
    "\n"
    "(define* (emu/attach-cdrom path (tid 4))\n"
    "  (emu/cmd (format #f \"scsi attach ~D cdrom ~A\" tid path)))\n"
    "\n"
    "(define* (emu/attach-disk path (tid 0) (mode \"rw\"))\n"
    "  (emu/cmd (format #f \"scsi attach ~D disk ~A ~A\" tid path mode)))\n"
    "\n"
    "(define (emu/detach-scsi tid)\n"
    "  (emu/cmd (format #f \"scsi detach ~D\" tid)))\n"
    "\n"
    "(define* (emu/type-line str (gap 50000))\n"
    "  (let ((n (string-length str)))\n"
    "    (let loop ((i 0))\n"
    "      (if (< i n)\n"
    "          (begin\n"
    "            (emu/%push-ascii (char->integer (string-ref str i)))\n"
    "            (emu/wait-steps gap)\n"
    "            (loop (+ i 1)))))\n"
    "    n))\n"
    "\n"
    "(define (emu/send-keys . items)\n"
    "  (for-each\n"
    "    (lambda (item)\n"
    "      (cond ((string? item) (emu/type-line item))\n"
    "            ((or (symbol? item) (keyword? item)) (emu/key item))\n"
    "            ((integer? item) (emu/wait-steps item))\n"
    "            (else (error 'wrong-type-arg \"emu/send-keys expects string, symbol, or integer\"))))\n"
    "    items))\n"
    "\n"
    "(define (emu/%plist-get plist key default)\n"
    "  (let loop ((p plist))\n"
    "    (cond ((or (null? p) (null? (cdr p))) default)\n"
    "          ((eq? (car p) key) (cadr p))\n"
    "          (else (loop (cddr p))))))\n"
    "\n"
    "(define (emu/%register-action! sym meta fn)\n"
    "  (let* ((label (emu/%plist-get meta :label (symbol->string sym)))\n"
    "         (menu (emu/%plist-get meta :menu \"Custom\"))\n"
    "         (hotkey (or (emu/%plist-get meta :hotkey \"\") \"\"))\n"
    "         (entry (list sym label menu hotkey fn))\n"
    "         (existing (assq sym *emu-actions*)))\n"
    "    (if existing\n"
    "        (set-cdr! existing (cdr entry))\n"
    "        (set! *emu-actions* (append *emu-actions* (list entry))))\n"
    "    (emu/%register-action-c sym label menu hotkey)\n"
    "    sym))\n"
    "\n"
    "(define-macro (define-action sym meta . body)\n"
    "  `(emu/%register-action! ',sym ',meta (lambda () ,@body)))\n"
    "\n"
    "(define (emu/%add-hook! tag fn)\n"
    "  (let ((cur (or (hash-table-ref *emu-hooks* tag) '())))\n"
    "    (hash-table-set! *emu-hooks* tag (append cur (list fn)))\n"
    "    fn))\n"
    "\n"
    "(define (emu/on-boot fn) (emu/%add-hook! 'boot fn))\n"
    "(define (emu/on-halt fn) (emu/%add-hook! 'halt fn))\n"
    "(define (emu/on-break vma fn)\n"
    "  (emu/%add-break-c vma)\n"
    "  (emu/%add-hook! 'break (cons vma fn)))\n"
    "(define (emu/on-watch kind addr fn)\n"
    "  (emu/%add-watch-c kind addr)\n"
    "  (emu/%add-hook! 'watch fn))\n"
    "\n"
    "(define (emu/%fire-hook! tag)\n"
    "  (let ((fns (or (hash-table-ref *emu-hooks* tag) '())))\n"
    "    (for-each\n"
    "      (lambda (entry)\n"
    "        (cond ((eq? tag 'break)\n"
    "               (let ((vma (car entry)) (fn (cdr entry)))\n"
    "                 (if (= (emu/pc) vma)\n"
    "                     (emu/%run-coop fn))))\n"
    "              (else (emu/%run-coop entry))))\n"
    "      fns)))\n"
    "\n"
    "(define (emu/%run-action-sym sym)\n"
    "  (let ((entry (assq sym *emu-actions*)))\n"
    "    (if (not entry)\n"
    "        #f\n"
    "        (begin\n"
    "          (if (emu/%is-async?)\n"
    "              (emu/spawn sym (list-ref entry 4))\n"
    "              (emu/%run-coop (list-ref entry 4)))\n"
    "          #t))))\n"
    "\n"
    "(define (emu/%eval-protected-string str)\n"
    "  (let ((out-p (open-output-string))\n"
    "        (prev-out (current-output-port))\n"
    "        (prev-err (current-error-port))\n"
    "        (res #<unspecified>)\n"
    "        (err-msg #f))\n"
    "    (dynamic-wind\n"
    "      (lambda ()\n"
    "        (set-current-output-port out-p)\n"
    "        (set-current-error-port out-p))\n"
    "      (lambda ()\n"
    "        (catch #t\n"
    "          (lambda ()\n"
    "            (let ((in-p (open-input-string str)))\n"
    "              (let loop ((last #<unspecified>))\n"
    "                (let ((form (read in-p)))\n"
    "                  (if (eof-object? form)\n"
    "                      (begin (set! res last) last)\n"
    "                      (loop (eval form (rootlet))))))))\n"
    "          (lambda args\n"
    "            (set! err-msg (emu/%format-catch args))\n"
    "            #f)))\n"
    "      (lambda ()\n"
    "        (set-current-output-port prev-out)\n"
    "        (set-current-error-port prev-err)))\n"
    "    (let ((captured (get-output-string out-p)))\n"
    "      (close-output-port out-p)\n"
    "      (list (if err-msg #f #t)\n"
    "            captured\n"
    "            (if (or err-msg (eq? res #<unspecified>)) \"\" (object->string res))\n"
    "            (or err-msg \"\")))))\n"
    "\n"
    "(define (emu/%eval-protected-file path)\n"
    "  (let ((err-msg #f))\n"
    "    (catch #t\n"
    "      (lambda () (load path))\n"
    "      (lambda args (set! err-msg (emu/%format-catch args)) #f))\n"
    "    (or err-msg #t)))\n";

/* ========================================================================== *
 * Public Lifecycle & Execution API                                           *
 * ========================================================================== */

static bool soft_key_name_match(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca == '_' || ca == ' ') ca = '-';
        if (cb == '_' || cb == ' ') cb = '-';
        if (tolower(ca) != tolower(cb)) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

static bool resolve_soft_key_token(const char *tok, uint8_t *out_slb, bool *out_need_shift) {
    if (!tok || tok[0] == '\0' || !out_slb) {
        return false;
    }
    if (out_need_shift) {
        *out_need_shift = false;
    }
    if (soft_key_name_match(tok, "ctrl") || soft_key_name_match(tok, "control") ||
        soft_key_name_match(tok, "l-ctrl") || soft_key_name_match(tok, "l-control")) {
        *out_slb = (uint8_t)SLB_LEFT_CONTROL;
        return true;
    }
    if (soft_key_name_match(tok, "r-ctrl") || soft_key_name_match(tok, "r-control") ||
        soft_key_name_match(tok, "rctrl")) {
        *out_slb = (uint8_t)SLB_RIGHT_CONTROL;
        return true;
    }
    if (soft_key_name_match(tok, "meta") || soft_key_name_match(tok, "l-meta")) {
        *out_slb = (uint8_t)SLB_LEFT_META;
        return true;
    }
    if (soft_key_name_match(tok, "r-meta") || soft_key_name_match(tok, "rmeta")) {
        *out_slb = (uint8_t)SLB_RIGHT_META;
        return true;
    }
    if (soft_key_name_match(tok, "super") || soft_key_name_match(tok, "l-super")) {
        *out_slb = (uint8_t)SLB_LEFT_SUPER;
        return true;
    }
    if (soft_key_name_match(tok, "r-super") || soft_key_name_match(tok, "rsuper")) {
        *out_slb = (uint8_t)SLB_RIGHT_SUPER;
        return true;
    }
    if (soft_key_name_match(tok, "hyper") || soft_key_name_match(tok, "l-hyper")) {
        *out_slb = (uint8_t)SLB_LEFT_HYPER;
        return true;
    }
    if (soft_key_name_match(tok, "r-hyper") || soft_key_name_match(tok, "rhyper")) {
        *out_slb = (uint8_t)SLB_RIGHT_HYPER;
        return true;
    }
    if (soft_key_name_match(tok, "shift") || soft_key_name_match(tok, "l-shift") ||
        soft_key_name_match(tok, "sh")) {
        *out_slb = (uint8_t)SLB_LEFT_SHIFT;
        return true;
    }
    if (soft_key_name_match(tok, "r-shift") || soft_key_name_match(tok, "rshift")) {
        *out_slb = (uint8_t)SLB_RIGHT_SHIFT;
        return true;
    }
    if (soft_key_name_match(tok, "symbol") || soft_key_name_match(tok, "l-symbol")) {
        *out_slb = (uint8_t)SLB_LEFT_SYMBOL;
        return true;
    }
    if (soft_key_name_match(tok, "r-symbol") || soft_key_name_match(tok, "rsymbol")) {
        *out_slb = (uint8_t)SLB_RIGHT_SYMBOL;
        return true;
    }
    if (soft_key_name_match(tok, "clear") || soft_key_name_match(tok, "clear-input")) {
        *out_slb = (uint8_t)SLB_CLEAR_INPUT;
        return true;
    }
    if (soft_key_name_match(tok, "esc") || soft_key_name_match(tok, "escape")) {
        *out_slb = (uint8_t)SLB_ESCAPE;
        return true;
    }
    if (soft_key_name_match(tok, "ret") || soft_key_name_match(tok, "return") ||
        soft_key_name_match(tok, "enter")) {
        *out_slb = (uint8_t)SLB_RETURN;
        return true;
    }
    if (soft_key_name_match(tok, "bs") || soft_key_name_match(tok, "backspace")) {
        *out_slb = (uint8_t)SLB_BACKSPACE;
        return true;
    }
    if (soft_key_name_match(tok, "del") || soft_key_name_match(tok, "rubout") ||
        soft_key_name_match(tok, "delete")) {
        *out_slb = (uint8_t)SLB_RUBOUT;
        return true;
    }
    if (soft_key_name_match(tok, "spc") || soft_key_name_match(tok, "space")) {
        *out_slb = (uint8_t)SLB_SPACE;
        return true;
    }
    if (soft_key_name_match(tok, "func") || soft_key_name_match(tok, "function")) {
        *out_slb = (uint8_t)SLB_FUNCTION;
        return true;
    }
    if (soft_key_name_match(tok, "net") || soft_key_name_match(tok, "network")) {
        *out_slb = (uint8_t)SLB_NETWORK;
        return true;
    }
    if (soft_key_name_match(tok, "caps") || soft_key_name_match(tok, "caps-lock")) {
        *out_slb = (uint8_t)SLB_CAPS_LOCK;
        return true;
    }
    if (soft_key_name_match(tok, "mode") || soft_key_name_match(tok, "mode-lock")) {
        *out_slb = (uint8_t)SLB_MODE_LOCK;
        return true;
    }

    for (uint8_t code = 0U; code < (uint8_t)SLB_KEY_COUNT; code++) {
        const char *name = ivory_keymap_slb_name(code);
        if (name && soft_key_name_match(tok, name)) {
            *out_slb = code;
            return true;
        }
    }

    if (tok[1] == '\0') {
        bool need_shift = false;
        if (ivory_keymap_ascii_to_slb(tok[0], out_slb, &need_shift)) {
            if (out_need_shift) {
                *out_need_shift = need_shift;
            }
            return true;
        }
    }
    return false;
}

static s7_pointer scm_define_soft_key(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "define-soft-key: missing script context")));
    }

    UiSoftKeyDef def;
    memset(&def, 0, sizeof(def));

    s7_pointer p = args;
    while (s7_is_pair(p)) {
        s7_pointer k = s7_car(p);
        p = s7_cdr(p);
        if (!s7_is_pair(p)) {
            return s7_wrong_number_of_args_error(sc, "define-soft-key", args);
        }
        s7_pointer v = s7_car(p);
        p = s7_cdr(p);

        if (kw_eq(sc, k, "label")) {
            if (!s7_is_string(v)) {
                return s7_wrong_type_arg_error(sc, "define-soft-key :label", 0, v, "string");
            }
            safe_copy(def.label, sizeof(def.label), s7_string(v));
        } else if (kw_eq(sc, k, "sequence")) {
            def.is_sequence = s7_boolean(sc, v);
        } else if (kw_eq(sc, k, "slb")) {
            if (!s7_is_pair(v)) {
                return s7_wrong_type_arg_error(sc, "define-soft-key :slb", 0, v, "non-empty list");
            }
            def.count = 0U;
            for (s7_pointer it = v; s7_is_pair(it); it = s7_cdr(it)) {
                s7_pointer elem = s7_car(it);
                if (!s7_is_integer(elem)) {
                    return s7_wrong_type_arg_error(sc, "define-soft-key :slb", 0, elem, "integer");
                }
                s7_int code = s7_integer(elem);
                if (code < 0 || code >= (s7_int)SLB_KEY_COUNT) {
                    return s7_out_of_range_error(sc, "define-soft-key :slb", 0, elem, "0..87");
                }
                if (def.count < UI_SOFT_KEY_MAX_SLB) {
                    def.slb_codes[def.count++] = (uint8_t)code;
                }
            }
        } else if (kw_eq(sc, k, "keys")) {
            if (!s7_is_pair(v)) {
                return s7_wrong_type_arg_error(sc, "define-soft-key :keys", 0, v, "non-empty list");
            }
            def.count = 0U;
            for (s7_pointer it = v; s7_is_pair(it); it = s7_cdr(it)) {
                s7_pointer elem = s7_car(it);
                uint8_t slb = 0U;
                bool need_shift = false;
                bool ok = false;
                if (s7_is_integer(elem)) {
                    s7_int code = s7_integer(elem);
                    if (code >= 0 && code < (s7_int)SLB_KEY_COUNT) {
                        slb = (uint8_t)code;
                        ok = true;
                    }
                } else if (s7_is_character(elem)) {
                    char ch = (char)s7_character(elem);
                    ok = ivory_keymap_ascii_to_slb(ch, &slb, &need_shift);
                } else if (s7_is_symbol(elem)) {
                    ok = resolve_soft_key_token(s7_symbol_name(elem), &slb, &need_shift);
                } else if (s7_is_string(elem)) {
                    ok = resolve_soft_key_token(s7_string(elem), &slb, &need_shift);
                }
                if (!ok) {
                    return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                                    s7_list(sc, 2, s7_make_string(sc, "define-soft-key: unknown key ~S"), elem));
                }
                if (need_shift && !def.is_sequence && def.count < UI_SOFT_KEY_MAX_SLB) {
                    bool has_shift = false;
                    for (uint8_t j = 0U; j < def.count; j++) {
                        if (def.slb_codes[j] == (uint8_t)SLB_LEFT_SHIFT ||
                            def.slb_codes[j] == (uint8_t)SLB_RIGHT_SHIFT) {
                            has_shift = true;
                            break;
                        }
                    }
                    if (!has_shift) {
                        def.slb_codes[def.count++] = (uint8_t)SLB_LEFT_SHIFT;
                    }
                }
                if (def.count < UI_SOFT_KEY_MAX_SLB) {
                    def.slb_codes[def.count++] = slb;
                }
            }
        } else {
            return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                            s7_list(sc, 2, s7_make_string(sc, "define-soft-key: unknown keyword ~S"), k));
        }
    }

    if (def.label[0] == '\0' || def.count == 0U) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "define-soft-key requires :label and :keys or :slb")));
    }

    for (size_t i = 0U; i < ctx->num_soft_keys; i++) {
        if (strcmp(ctx->soft_keys[i].label, def.label) == 0) {
            ctx->soft_keys[i] = def;
            return s7_t(sc);
        }
    }
    if (ctx->num_soft_keys >= EMU_SCRIPT_MAX_SOFT_KEYS) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "define-soft-key: maximum 32 custom soft keys reached")));
    }
    ctx->soft_keys[ctx->num_soft_keys++] = def;
    return s7_t(sc);
}

EmuScriptCtx *emu_script_create(EmuScriptHost *host, char *err_buf, size_t err_cap) {
    if (!host || !host->cfg) {
        set_err(err_buf, err_cap, "emu_script_create: host and host->cfg are required");
        return NULL;
    }

    EmuScriptCtx *ctx = (EmuScriptCtx *)calloc(1U, sizeof(*ctx));
    if (!ctx) {
        set_err(err_buf, err_cap, "out of memory allocating EmuScriptCtx");
        return NULL;
    }
    ctx->host = host;

    s7_scheme *sc = s7_init();
    if (!sc) {
        free(ctx);
        set_err(err_buf, err_cap, "s7_init() failed");
        return NULL;
    }
    ctx->s7 = sc;

    s7_define_constant(sc, "*emu-%ctx*", s7_make_c_pointer(sc, ctx));
    s7_define_function(sc, "define-machine", scm_define_machine, 0, 0, true,
                       "(define-machine :key val ...) configure XL1200 hardware profile");
    s7_define_function(sc, "define-soft-key", scm_define_soft_key, 0, 0, true,
                       "(define-soft-key :label str :keys list [:sequence bool]) register custom keyboard soft-key");
    s7_define_function(sc, "emu/cmd", scm_emu_cmd, 1, 0, false,
                       "(emu/cmd str) execute debug_ctl command string");
    s7_define_function(sc, "emu/fep-create", scm_emu_fep_create, 2, 0, false,
                       "(emu/fep-create path size-mb) create Initial FEPFS disk image");
    s7_define_function(sc, "emu/fep-info", scm_emu_fep_info, 1, 0, false,
                       "(emu/fep-info path) probe disk/tape image and FEPFS directory");
    s7_define_function(sc, "emu/overlay-commit", scm_emu_overlay_commit, 1, 0, false,
                       "(emu/overlay-commit target-id) commit SCSI COW overlay to base image");
    s7_define_function(sc, "emu/overlay-reset", scm_emu_overlay_reset, 1, 0, false,
                       "(emu/overlay-reset target-id) discard SCSI COW overlay blocks");
    s7_define_function(sc, "emu/serial-set", scm_emu_serial_set, 2, 0, false,
                       "(emu/serial-set ch spec) configure serial Ch.A/Ch.B host backend");
    s7_define_function(sc, "emu/serial-read", scm_emu_serial_read, 1, 0, false,
                       "(emu/serial-read ch) read pending guest serial TX bytes as string");
    s7_define_function(sc, "emu/serial-write", scm_emu_serial_write, 2, 0, false,
                       "(emu/serial-write ch str) inject bytes into guest serial RX");
    s7_define_function(sc, "emu/quit", scm_emu_quit, 0, 0, false,
                       "(emu/quit) cleanly stop the emulator");
    s7_define_function(sc, "emu/state", scm_emu_state, 0, 0, false,
                       "(emu/state) return machine state plist");
    s7_define_function(sc, "emu/instr-count", scm_emu_instr_count, 0, 0, false,
                       "(emu/instr-count) return current guest instruction counter");
    s7_define_function(sc, "emu/pc", scm_emu_pc, 0, 0, false,
                       "(emu/pc) return current guest PC address");
    s7_define_function(sc, "emu/reg", scm_emu_reg, 1, 0, false,
                       "(emu/reg sym) read CPU/board register or counter");
    s7_define_function(sc, "emu/vma", scm_emu_vma, 1, 1, false,
                       "(emu/vma addr [count]) peek 40-bit Ivory word(s) at VMA");
    s7_define_function(sc, "emu/pma", scm_emu_pma, 1, 1, false,
                       "(emu/pma addr [count]) peek 40-bit Ivory word(s) at PMA");
    s7_define_function(sc, "emu/word", scm_emu_word, 2, 1, false,
                       "(emu/word dtp ptr [cdr]) construct 40-bit IvoryWord plist");
    s7_define_function(sc, "emu/disasm", scm_emu_disasm, 0, 0, true,
                       "(emu/disasm [vma] [count] [:lisp]) disassemble Ivory instructions");
    s7_define_function(sc, "emu/bt-sym", scm_emu_bt_sym, 0, 1, false,
                       "(emu/bt-sym [max-frames]) return symbolic Genera control-stack frames");
    s7_define_function(sc, "emu/inspect", scm_emu_inspect, 1, 0, false,
                       "(emu/inspect vma) decode 40-bit Ivory word and Genera object summary");
    s7_define_function(sc, "emu/trap-info", scm_emu_trap_info, 0, 0, false,
                       "(emu/trap-info) decode active trap mode, vector, handler, and microstate");
    s7_define_function(sc, "emu/pause", scm_emu_pause, 0, 0, false,
                       "(emu/pause) pause CPU execution");
    s7_define_function(sc, "emu/resume", scm_emu_resume, 0, 0, false,
                       "(emu/resume) resume CPU execution");
    s7_define_function(sc, "emu/paused?", scm_emu_paused_p, 0, 0, false,
                       "(emu/paused?) return #t if CPU is paused");
    s7_define_function(sc, "emu/halted?", scm_emu_halted_p, 0, 0, false,
                       "(emu/halted?) return #t if CPU is halted");
    s7_define_function(sc, "emu/nmi", scm_emu_nmi, 0, 0, false,
                       "(emu/nmi) assert Ivory NMI");
    s7_define_function(sc, "emu/warm-reset", scm_emu_warm_reset, 0, 0, false,
                       "(emu/warm-reset) perform VMEbus warm reset");
    s7_define_function(sc, "emu/power-reset", scm_emu_power_reset, 0, 1, false,
                       "(emu/power-reset [unpause?]) perform cold power reset");
    s7_define_function(sc, "emu/nvram-save", scm_emu_nvram_save, 0, 1, false,
                       "(emu/nvram-save [path]) persist MK48T02 NVRAM to file");
    s7_define_function(sc, "emu/rtc-year", scm_emu_rtc_year, 1, 5, false,
                       "(emu/rtc-year year [month day hour min sec]) compute :rtc-offset");
    s7_define_function(sc, "emu/rtc-shift-28y", scm_emu_rtc_shift_28y, 0, 0, false,
                       "(emu/rtc-shift-28y) return -28-year Y2K :rtc-offset (-883612800 s)");
    s7_define_function(sc, "emu/mouse", scm_emu_mouse, 2, 1, false,
                       "(emu/mouse dx dy [buttons]) inject relative mouse packet");
    s7_define_function(sc, "emu/audio-muted?", scm_emu_audio_muted_p, 0, 0, false,
                       "(emu/audio-muted?) return #t if console audio is muted");
    s7_define_function(sc, "emu/audio-mute!", scm_emu_audio_mute_set, 1, 0, false,
                       "(emu/audio-mute! bool) mute or unmute console audio");
    s7_define_function(sc, "emu/audio-volume", scm_emu_audio_volume, 0, 0, false,
                       "(emu/audio-volume) return host console audio volume (0..100)");
    s7_define_function(sc, "emu/audio-volume!", scm_emu_audio_volume_set, 1, 0, false,
                       "(emu/audio-volume! vol) set host console audio volume (0..100)");
    s7_define_function(sc, "emu/audio-beep", scm_emu_audio_beep, 0, 1, false,
                       "(emu/audio-beep [ms]) trigger a test console beep");
    s7_define_function(sc, "emu/%push-named-key", scm_emu_push_named_key, 3, 0, false,
                       "internal named key injector");
    s7_define_function(sc, "emu/%push-ascii", scm_emu_push_ascii, 1, 0, false,
                       "internal ASCII key injector");
    s7_define_function(sc, "emu/%is-async?", scm_emu_is_async_p, 0, 0, false,
                       "internal async runtime predicate");
    s7_define_function(sc, "emu/%quit-requested?", scm_emu_quit_requested_p, 0, 0, false,
                       "internal quit predicate");
    s7_define_function(sc, "emu/%set-ceiling!", scm_emu_set_ceiling, 1, 0, false,
                       "internal script_step_ceiling updater");
    s7_define_function(sc, "emu/%sync-step!", scm_emu_sync_step, 1, 0, false,
                       "internal synchronous batch step driver");
    s7_define_function(sc, "emu/%register-action-c", scm_emu_register_action_c, 4, 0, false,
                       "internal C action metadata cache updater");
    s7_define_function(sc, "emu/%add-break-c", scm_emu_add_break_c, 1, 0, false,
                       "internal breakpoint registrar");
    s7_define_function(sc, "emu/%add-watch-c", scm_emu_add_watch_c, 2, 0, false,
                       "internal watchpoint registrar");
    s7_define_function(sc, "emu/%record-task-err", scm_emu_record_task_err, 1, 0, false,
                       "internal cooperative task error recorder");

    (void)s7_load_c_string(sc, g_s7_prelude, (s7_int)strlen(g_s7_prelude));
    return ctx;
}

void emu_script_destroy(EmuScriptCtx *sc) {
    if (!sc) {
        return;
    }
    if (sc->s7) {
        s7_free(sc->s7);
        sc->s7 = NULL;
    }
    free(sc);
}

bool emu_script_eval_file(EmuScriptCtx *sc, const char *path,
                          char *err_buf, size_t err_cap) {
    if (!sc || !sc->s7 || !path || path[0] == '\0') {
        set_err(err_buf, err_cap, "invalid script context or file path");
        return false;
    }

    FILE *probe = fopen(path, "rb");
    if (!probe) {
        char msg[600];
        snprintf(msg, sizeof(msg), "cannot open script file '%s': %s", path, strerror(errno));
        set_err(err_buf, err_cap, msg);
        return false;
    }
    fclose(probe);

    char prev_base[512];
    safe_copy(prev_base, sizeof(prev_base), sc->base_dir);
    extract_dirname(path, sc->base_dir, sizeof(sc->base_dir));

    /* Temporarily push sc->base_dir onto *load-path* (deduplicated) for nested (load ...),
     * restoring the prior list afterward unless the evaluated script mutated *load-path*. */
    s7_pointer prev_lp = s7_load_path(sc->s7);
    s7_pointer added_lp = s7_nil(sc->s7);
    bool pushed_lp = false;
    s7_int prev_lp_gc = -1;
    s7_int added_lp_gc = -1;
    if (sc->base_dir[0] != '\0') {
        bool already_in_lp = false;
        for (s7_pointer p = prev_lp; s7_is_pair(p); p = s7_cdr(p)) {
            s7_pointer item = s7_car(p);
            if (s7_is_string(item) && strcmp(s7_string(item), sc->base_dir) == 0) {
                already_in_lp = true;
                break;
            }
        }
        if (!already_in_lp) {
            prev_lp_gc = s7_gc_protect(sc->s7, prev_lp);
            added_lp = s7_add_to_load_path(sc->s7, sc->base_dir);
            added_lp_gc = s7_gc_protect(sc->s7, added_lp);
            pushed_lp = true;
        }
    }

    sc->has_error = false;
    sc->last_error[0] = '\0';

    s7_pointer fn = s7_name_to_value(sc->s7, "emu/%eval-protected-file");
    s7_pointer res = s7_call(sc->s7, fn, s7_list(sc->s7, 1, s7_make_string(sc->s7, path)));

    if (pushed_lp) {
        if (s7_load_path(sc->s7) == added_lp) {
            s7_symbol_set_value(sc->s7, s7_make_symbol(sc->s7, "*load-path*"), prev_lp);
        }
        s7_gc_unprotect_at(sc->s7, added_lp_gc);
        s7_gc_unprotect_at(sc->s7, prev_lp_gc);
    }
    safe_copy(sc->base_dir, sizeof(sc->base_dir), prev_base);

    if (s7_is_string(res)) {
        set_err(err_buf, err_cap, s7_string(res));
        return false;
    }
    if (sc->has_error) {
        set_err(err_buf, err_cap, sc->last_error);
        return false;
    }
    if (!s7_boolean(sc->s7, res)) {
        set_err(err_buf, err_cap, "script evaluation failed");
        return false;
    }
    return true;
}

bool emu_script_eval_string(EmuScriptCtx *sc, const char *expr,
                            const char *base_dir_or_null,
                            char *out_buf, size_t out_cap,
                            char *err_buf, size_t err_cap) {
    if (out_buf && out_cap > 0U) {
        out_buf[0] = '\0';
    }
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (!sc || !sc->s7 || !expr) {
        set_err(err_buf, err_cap, "invalid script context or expression");
        return false;
    }

    char prev_base[512];
    safe_copy(prev_base, sizeof(prev_base), sc->base_dir);
    if (base_dir_or_null) {
        safe_copy(sc->base_dir, sizeof(sc->base_dir), base_dir_or_null);
    }

    sc->has_error = false;
    sc->last_error[0] = '\0';

    s7_pointer fn = s7_name_to_value(sc->s7, "emu/%eval-protected-string");
    s7_pointer res = s7_call(sc->s7, fn, s7_list(sc->s7, 1, s7_make_string(sc->s7, expr)));

    safe_copy(sc->base_dir, sizeof(sc->base_dir), prev_base);

    if (!s7_is_list(sc->s7, res) || s7_list_length(sc->s7, res) < 4) {
        set_err(err_buf, err_cap, "internal s7 eval failure");
        return false;
    }

    bool ok = s7_boolean(sc->s7, s7_car(res));
    const char *captured = s7_is_string(s7_cadr(res)) ? s7_string(s7_cadr(res)) : "";
    const char *val_str = s7_is_string(s7_caddr(res)) ? s7_string(s7_caddr(res)) : "";
    const char *err_str = s7_is_string(s7_cadddr(res)) ? s7_string(s7_cadddr(res)) : "";

    if (out_buf && out_cap > 0U) {
        if (captured[0] != '\0' && val_str[0] != '\0') {
            snprintf(out_buf, out_cap, "%s%s%s",
                     captured,
                     (captured[strlen(captured) - 1U] == '\n') ? "" : "\n",
                     val_str);
        } else if (captured[0] != '\0') {
            snprintf(out_buf, out_cap, "%s", captured);
        } else if (val_str[0] != '\0') {
            snprintf(out_buf, out_cap, "%s", val_str);
        }
    }

    if (!ok) {
        set_err(err_buf, err_cap, err_str[0] ? err_str : "evaluation error");
        return false;
    }
    if (sc->has_error) {
        set_err(err_buf, err_cap, sc->last_error);
        return false;
    }
    return true;
}

void emu_script_tick(EmuScriptCtx *sc, uint32_t fired_hooks) {
    if (!sc || !sc->s7) {
        return;
    }

    if (fired_hooks != 0U) {
        s7_pointer fire_fn = s7_name_to_value(sc->s7, "emu/%fire-hook!");
        if (s7_is_procedure(fire_fn)) {
            if ((fired_hooks & EMU_HOOK_BOOT) != 0U) {
                (void)s7_call(sc->s7, fire_fn, s7_list(sc->s7, 1, s7_make_symbol(sc->s7, "boot")));
            }
            if ((fired_hooks & EMU_HOOK_BREAK) != 0U) {
                (void)s7_call(sc->s7, fire_fn, s7_list(sc->s7, 1, s7_make_symbol(sc->s7, "break")));
            }
            if ((fired_hooks & EMU_HOOK_WATCH) != 0U) {
                (void)s7_call(sc->s7, fire_fn, s7_list(sc->s7, 1, s7_make_symbol(sc->s7, "watch")));
            }
            if ((fired_hooks & EMU_HOOK_HALT) != 0U) {
                (void)s7_call(sc->s7, fire_fn, s7_list(sc->s7, 1, s7_make_symbol(sc->s7, "halt")));
            }
        }
    }

    s7_pointer tick_fn = s7_name_to_value(sc->s7, "emu/%tick-tasks!");
    if (s7_is_procedure(tick_fn)) {
        (void)s7_call(sc->s7, tick_fn, s7_nil(sc->s7));
    }
}

size_t emu_script_task_count(const EmuScriptCtx *sc) {
    if (!sc || !sc->s7) {
        return 0U;
    }
    s7_pointer tasks = s7_name_to_value(sc->s7, "*emu-tasks*");
    s7_int len = s7_list_length(sc->s7, tasks);
    return (len > 0) ? (size_t)len : 0U;
}

void emu_script_cancel_all_tasks(EmuScriptCtx *sc) {
    if (!sc || !sc->s7) {
        return;
    }
    s7_pointer fn = s7_name_to_value(sc->s7, "emu/cancel-task!");
    if (s7_is_procedure(fn)) {
        (void)s7_call(sc->s7, fn, s7_list(sc->s7, 1, s7_t(sc->s7)));
    }
}

size_t emu_script_action_count(const EmuScriptCtx *sc) {
    return sc ? sc->num_actions : 0U;
}

bool emu_script_action_get(const EmuScriptCtx *sc, size_t idx, EmuScriptAction *out) {
    if (!sc || !out || idx >= sc->num_actions) {
        return false;
    }
    *out = sc->actions[idx];
    return true;
}

bool emu_script_run_action(EmuScriptCtx *sc, const char *sym_name,
                           char *err_buf, size_t err_cap) {
    if (!sc || !sc->s7 || !sym_name || sym_name[0] == '\0') {
        set_err(err_buf, err_cap, "invalid action symbol");
        return false;
    }
    sc->has_error = false;
    sc->last_error[0] = '\0';

    s7_pointer fn = s7_name_to_value(sc->s7, "emu/%run-action-sym");
    s7_pointer res = s7_call(sc->s7, fn, s7_list(sc->s7, 1, s7_make_symbol(sc->s7, sym_name)));
    if (!s7_boolean(sc->s7, res)) {
        set_err(err_buf, err_cap, "unknown action symbol");
        return false;
    }
    if (sc->has_error) {
        set_err(err_buf, err_cap, sc->last_error);
        return false;
    }
    return true;
}

bool emu_script_trigger_hotkey(EmuScriptCtx *sc, const char *hotkey,
                               char *err_buf, size_t err_cap) {
    if (!sc || !hotkey || hotkey[0] == '\0') {
        return false;
    }
    for (size_t i = 0U; i < sc->num_actions; i++) {
        if (sc->actions[i].hotkey[0] != '\0' && ascii_ieq(sc->actions[i].hotkey, hotkey)) {
            return emu_script_run_action(sc, sc->actions[i].sym, err_buf, err_cap);
        }
    }
    return false;
}

size_t emu_script_soft_key_count(const EmuScriptCtx *sc) {
    return sc ? sc->num_soft_keys : 0U;
}

bool emu_script_soft_key_get(const EmuScriptCtx *sc, size_t idx, UiSoftKeyDef *out) {
    if (!sc || !out || idx >= sc->num_soft_keys) {
        return false;
    }
    *out = sc->soft_keys[idx];
    return true;
}
