/*
 * SPDX-License-Identifier: MIT
 *
 * emu_script.c — s7 Scheme runtime lifecycle, define-machine & prelude
 */

#include "emu_script_internal.h"
#include "emu_prelude.inc"

/* ========================================================================== *
 * Internal Helpers: Locking, Host Access, Path & String Utilities            *
 * ========================================================================== */

EmuScriptCtx *ctx_from_s7(s7_scheme *sc) {
    s7_pointer sym = s7_make_symbol(sc, "*emu-%ctx*");
    s7_pointer val = s7_let_ref(sc, s7_rootlet(sc), sym);
    if (s7_is_c_pointer(val)) {
        return (EmuScriptCtx *)s7_c_pointer(val);
    }
    return NULL;
}

void host_lock(const EmuScriptHost *h) {
    if (h && h->lock_state) {
        h->lock_state(h->host_ctx);
    }
}

void host_unlock(const EmuScriptHost *h) {
    if (h && h->unlock_state) {
        h->unlock_state(h->host_ctx);
    }
}

const IvoryCoreApi *host_api(const EmuScriptHost *h) {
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

void safe_copy(char *dst, size_t cap, const char *src) {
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

bool ascii_ieq(const char *a, const char *b) {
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

const char *sym_or_kw_name(s7_scheme *sc, s7_pointer obj) {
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

bool kw_eq(s7_scheme *sc, s7_pointer obj, const char *name) {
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

int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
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

bool emu_eth_parse_extra_spec(const char *spec, EmuMachineExtraNetCfg *out) {
    if (!out) {
        return false;
    }
    uint8_t saved_mac[6];
    bool saved_has_mac = out->has_custom_mac;
    memcpy(saved_mac, out->mac, 6U);
    memset(out, 0, sizeof(*out));
    memcpy(out->mac, saved_mac, 6U);
    out->has_custom_mac = saved_has_mac;

    if (!spec || spec[0] == '\0' || strcmp(spec, "none") == 0) {
        out->net_mode = ETH_BACKEND_NONE;
        return true;
    }
    if (strcmp(spec, "user") == 0 || strcmp(spec, "slirp") == 0) {
        out->net_mode = ETH_BACKEND_USER;
        return true;
    }
    if (strncmp(spec, "user+chaos:", 11) == 0 && spec[11] != '\0') {
        out->net_mode = ETH_BACKEND_USER;
        safe_copy(out->net_chaos_addr, sizeof(out->net_chaos_addr), spec + 11);
        return true;
    }
    if (strncmp(spec, "tap:", 4) == 0 && spec[4] != '\0') {
        out->net_mode = ETH_BACKEND_TAP;
        safe_copy(out->net_ifname, sizeof(out->net_ifname), spec + 4);
        return true;
    }
    if ((strncmp(spec, "veth:", 5) == 0 && spec[5] != '\0') ||
        (strncmp(spec, "packet:", 7) == 0 && spec[7] != '\0')) {
        const char *ifn = (spec[0] == 'v') ? (spec + 5) : (spec + 7);
        out->net_mode = ETH_BACKEND_PACKET;
        safe_copy(out->net_ifname, sizeof(out->net_ifname), ifn);
        return true;
    }
    if (strncmp(spec, "pcap:", 5) == 0 && spec[5] != '\0') {
        out->net_mode = ETH_BACKEND_PCAP;
        safe_copy(out->net_ifname, sizeof(out->net_ifname), spec + 5);
        return true;
    }
    if (strncmp(spec, "chaos:", 6) == 0 && spec[6] != '\0') {
        out->net_mode = ETH_BACKEND_CHAOS;
        safe_copy(out->net_chaos_addr, sizeof(out->net_chaos_addr), spec + 6);
        return true;
    }
    return false;
}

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
    safe_copy(cfg->serial_io1_a, sizeof(cfg->serial_io1_a), "none");
    safe_copy(cfg->serial_io1_b, sizeof(cfg->serial_io1_b), "none");
    safe_copy(cfg->serial_io2_a, sizeof(cfg->serial_io2_a), "none");
    safe_copy(cfg->serial_io2_b, sizeof(cfg->serial_io2_b), "none");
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
            if (kw_eq(sc, v, "auto") || kw_eq(sc, v, "lle")) {
                tmp.framethrower_mode = (int)FT_MODE_AUTO;
            } else if (kw_eq(sc, v, "hle")) {
                fprintf(stderr, "warning: :framethrower-mode :hle is retired; using 56-bit ASQ LLE\n");
                tmp.framethrower_mode = (int)FT_MODE_AUTO;
            } else {
                return s7_wrong_type_arg_error(sc, "define-machine :framethrower-mode", 0, v,
                                               "'auto or 'lle (or string)");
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
        } else if (kw_eq(sc, k, "serial-io1-a")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_io1_a, sizeof(tmp.serial_io1_a))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-io1-a", 0, v, "serial spec");
            }
            if (tmp.io_boards < 2U) tmp.io_boards = 2U;
        } else if (kw_eq(sc, k, "serial-io1-b")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_io1_b, sizeof(tmp.serial_io1_b))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-io1-b", 0, v, "serial spec");
            }
            if (tmp.io_boards < 2U) tmp.io_boards = 2U;
        } else if (kw_eq(sc, k, "serial-io2-a")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_io2_a, sizeof(tmp.serial_io2_a))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-io2-a", 0, v, "serial spec");
            }
            if (tmp.io_boards < 3U) tmp.io_boards = 3U;
        } else if (kw_eq(sc, k, "serial-io2-b")) {
            if (!parse_serial_spec(sc, ctx, v, tmp.serial_io2_b, sizeof(tmp.serial_io2_b))) {
                return s7_wrong_type_arg_error(sc, "define-machine :serial-io2-b", 0, v, "serial spec");
            }
            if (tmp.io_boards < 3U) tmp.io_boards = 3U;
        } else if (kw_eq(sc, k, "eth1") || kw_eq(sc, k, "eth2")) {
            size_t eidx = kw_eq(sc, k, "eth1") ? 0U : 1U;
            if (!s7_is_string(v)) {
                return s7_wrong_type_arg_error(sc, "define-machine :eth1/:eth2", 0, v, "string spec");
            }
            if (!emu_eth_parse_extra_spec(s7_string(v), &tmp.extra_net[eidx])) {
                return s7_wrong_type_arg_error(sc, "define-machine :eth1/:eth2", 0, v,
                                               "none|user|tap:..|veth:..|pcap:..|chaos:..");
            }
            if (tmp.io_boards < (uint32_t)(eidx + 2U)) {
                tmp.io_boards = (uint32_t)(eidx + 2U);
            }
        } else if (kw_eq(sc, k, "eth1-mac") || kw_eq(sc, k, "eth2-mac")) {
            size_t eidx = kw_eq(sc, k, "eth1-mac") ? 0U : 1U;
            if (!s7_is_string(v) || !parse_mac_str(s7_string(v), tmp.extra_net[eidx].mac)) {
                return s7_wrong_type_arg_error(sc, "define-machine :eth1-mac/:eth2-mac", 0, v,
                                               "xx:xx:xx:xx:xx:xx");
            }
            tmp.extra_net[eidx].has_custom_mac = true;
            if (tmp.io_boards < (uint32_t)(eidx + 2U)) {
                tmp.io_boards = (uint32_t)(eidx + 2U);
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
 * Canonical (define-machine ...) Formatter & s7-Backed Config Splice         *
 * ========================================================================== */

typedef struct EmuStrBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} EmuStrBuf;

static void esb_free(EmuStrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0U;
    sb->cap = 0U;
}

static bool esb_reserve(EmuStrBuf *sb, size_t extra) {
    if (sb->oom) {
        return false;
    }
    size_t need = sb->len + extra + 1U;
    if (need <= sb->cap) {
        return true;
    }
    size_t ncap = sb->cap ? sb->cap : 2048U;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2U)) {
            sb->oom = true;
            return false;
        }
        ncap *= 2U;
    }
    char *p = (char *)realloc(sb->data, ncap);
    if (!p) {
        sb->oom = true;
        return false;
    }
    sb->data = p;
    sb->cap = ncap;
    return true;
}

static void esb_putc(EmuStrBuf *sb, char ch) {
    if (!esb_reserve(sb, 1U)) {
        return;
    }
    sb->data[sb->len++] = ch;
    sb->data[sb->len] = '\0';
}

static void esb_puts(EmuStrBuf *sb, const char *s) {
    if (!s) {
        return;
    }
    size_t n = strlen(s);
    if (n == 0U || !esb_reserve(sb, n)) {
        return;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void esb_printf(EmuStrBuf *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        if (esb_reserve(sb, (size_t)n)) {
            memcpy(sb->data + sb->len, tmp, (size_t)n);
            sb->len += (size_t)n;
            sb->data[sb->len] = '\0';
        }
    } else {
        char *big = (char *)malloc((size_t)n + 1U);
        if (!big) {
            sb->oom = true;
            return;
        }
        va_start(ap, fmt);
        (void)vsnprintf(big, (size_t)n + 1U, fmt, ap);
        va_end(ap);
        esb_puts(sb, big);
        free(big);
    }
}

static const char *path_basename_only(const char *p) {
    if (!p) {
        return "";
    }
    const char *s1 = strrchr(p, '/');
    const char *s2 = strrchr(p, '\\');
    const char *sep = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    return sep ? (sep + 1) : p;
}

static void esb_append_escaped_str(EmuStrBuf *sb, const char *s) {
    esb_putc(sb, '"');
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch == '\\' || ch == '"') {
                esb_putc(sb, '\\');
                esb_putc(sb, (char)ch);
            } else if (ch == '\n') {
                esb_puts(sb, "\\n");
            } else if (ch == '\r') {
                esb_puts(sb, "\\r");
            } else if (ch == '\t') {
                esb_puts(sb, "\\t");
            } else {
                esb_putc(sb, (char)ch);
            }
        }
    }
    esb_putc(sb, '"');
}

static void esb_append_opt_path(EmuStrBuf *sb, const char *s, bool redact_paths) {
    if (!s || s[0] == '\0') {
        esb_puts(sb, "#f");
    } else {
        esb_append_escaped_str(sb, redact_paths ? path_basename_only(s) : s);
    }
}

static void format_define_machine_sexpr(EmuStrBuf *sb, const EmuMachineConfig *cfg,
                                        bool redact_paths) {
    const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)cfg->keymap_id);
    const char *km_name = kinfo ? kinfo->cli_name : "xl1200";
    bool clock_rt = (cfg->clock_pref == EMU_CLOCK_DETERMINISTIC) ? false : cfg->realtime_clock;

    esb_puts(sb, "(define-machine\n");
    esb_puts(sb, "  :name         ");
    esb_append_escaped_str(sb, cfg->name);
    esb_putc(sb, '\n');

    esb_printf(sb, "  :serial       %u\n", cfg->identity.main_serial);
    esb_printf(sb, "  :mfg-days     %u\n", (unsigned)cfg->identity.main_mfg_days);
    esb_printf(sb, "  :io-serial    %u\n", cfg->identity.io0_serial);
    esb_printf(sb, "  :io-part      %u\n", cfg->identity.io0_part_number);
    esb_printf(sb, "  :io-rev       '(%u %u %u)\n",
               (unsigned)cfg->identity.io0_mfg_rev,
               (unsigned)cfg->identity.io0_func_rev,
               (unsigned)cfg->identity.io0_minor_rev);
    if (cfg->identity.eco_reg != 0U) {
        esb_printf(sb, "  :eco          #x%08X\n", cfg->identity.eco_reg);
    }
    esb_printf(sb, "  :monitor      %s\n", (cfg->identity.monitor_type == 1U) ? ":sony" : ":philips");
    esb_printf(sb, "  :mac          \"%02x:%02x:%02x:%02x:%02x:%02x\"\n",
               (unsigned)cfg->identity.mac_addr[0], (unsigned)cfg->identity.mac_addr[1],
               (unsigned)cfg->identity.mac_addr[2], (unsigned)cfg->identity.mac_addr[3],
               (unsigned)cfg->identity.mac_addr[4], (unsigned)cfg->identity.mac_addr[5]);
    esb_puts(sb, "  :nvram        ");
    esb_append_opt_path(sb, cfg->nvram_path, redact_paths);
    esb_putc(sb, '\n');
    esb_printf(sb, "  :rtc-offset   %" PRId64 "\n", cfg->identity.rtc_offset_sec);
    esb_printf(sb, "  :ram-mw       %u\n", cfg->ram_mw ? cfg->ram_mw : 8U);
    esb_puts(sb, "  :rom          ");
    if (cfg->rom_path[0] != '\0' && cfg->rom_hi_path[0] != '\0') {
        esb_puts(sb, "'(");
        esb_append_escaped_str(sb, redact_paths ? path_basename_only(cfg->rom_path) : cfg->rom_path);
        esb_putc(sb, ' ');
        esb_append_escaped_str(sb, redact_paths ? path_basename_only(cfg->rom_hi_path) : cfg->rom_hi_path);
        esb_putc(sb, ')');
    } else {
        esb_append_opt_path(sb, cfg->rom_path, redact_paths);
    }
    esb_putc(sb, '\n');
    esb_puts(sb, "  :kernel       ");
    esb_append_opt_path(sb, cfg->kernel_path, redact_paths);
    esb_putc(sb, '\n');
    esb_puts(sb, "  :snapshot     ");
    esb_append_opt_path(sb, cfg->snapshot_path, redact_paths);
    esb_putc(sb, '\n');
    esb_printf(sb, "  :clock        %s\n", clock_rt ? ":realtime" : ":deterministic");
    esb_printf(sb, "  :idle-yield   %s\n", cfg->idle_yield ? "#t" : "#f");
    if (cfg->autostart) {
        esb_puts(sb, "  :autostart    #t\n");
    }
    if (cfg->vme_framethrower) {
        uint32_t fbase = (cfg->framethrower_base_addr != UINT32_C(0xFFFFFFFF))
                             ? cfg->framethrower_base_addr
                             : (cfg->vme_univision ? UINT32_C(0xFFFFFFFF) : cfg->color_base_addr);
        if (fbase != UINT32_C(0xFFFFFFFF)) {
            esb_printf(sb, "  :color        '(:framethrower #x%08X)\n", fbase);
        } else {
            esb_puts(sb, "  :color        :framethrower\n");
        }
    } else if (cfg->vme_univision) {
        uint32_t ubase = (cfg->univision_base_addr != UINT32_C(0xFFFFFFFF))
                             ? cfg->univision_base_addr
                             : cfg->color_base_addr;
        if (ubase != UINT32_C(0xFFFFFFFF)) {
            esb_printf(sb, "  :color        '(:univision #x%08X)\n", ubase);
        } else {
            esb_puts(sb, "  :color        :univision\n");
        }
    } else {
        esb_puts(sb, "  :color        :none\n");
    }
    if (cfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_1 ||
        cfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_4) {
        esb_printf(sb, "  :framethrower-boards %u\n", (unsigned)cfg->framethrower_boards);
    }
    if (cfg->framethrower_mode == (int)FT_MODE_LLE) {
        esb_puts(sb, "  :framethrower-mode :lle\n");
    }
    if (cfg->framethrower_strict) {
        esb_puts(sb, "  :framethrower-strict #t\n");
    }
    if (cfg->framethrower_fpu) {
        esb_puts(sb, "  :framethrower-fpu #t\n");
    }
    if (cfg->framethrower_avp_mask != 0U) {
        esb_printf(sb, "  :framethrower-avp \"%s\"\n", ft_avp_mask_name(cfg->framethrower_avp_mask));
    }
    if (cfg->framethrower_video_in[0] != '\0') {
        esb_puts(sb, "  :framethrower-video-in ");
        esb_append_escaped_str(sb, redact_paths && strchr(cfg->framethrower_video_in, ':') == NULL
                                       ? path_basename_only(cfg->framethrower_video_in)
                                       : cfg->framethrower_video_in);
        esb_putc(sb, '\n');
    }
    if (cfg->framethrower_video_out[0] != '\0') {
        esb_puts(sb, "  :framethrower-video-out ");
        esb_append_escaped_str(sb, redact_paths && strchr(cfg->framethrower_video_out, ':') == NULL
                                       ? path_basename_only(cfg->framethrower_video_out)
                                       : cfg->framethrower_video_out);
        esb_putc(sb, '\n');
    }
    if (cfg->color_primary) {
        esb_puts(sb, "  :color-primary #t\n");
    }
    if (cfg->color_headless) {
        esb_puts(sb, "  :color-headless #t\n");
    }
    esb_printf(sb, "  :vme-univision %s\n", cfg->vme_univision ? "#t" : "#f");
    if (cfg->vme_univision ||
        (cfg->univision_width != 0U && cfg->univision_width != UNIVISION_DEFAULT_WIDTH) ||
        (cfg->univision_height != 0U && cfg->univision_height != UNIVISION_DEFAULT_HEIGHT)) {
        uint32_t uw = cfg->univision_width ? cfg->univision_width : UNIVISION_DEFAULT_WIDTH;
        uint32_t uh = cfg->univision_height ? cfg->univision_height : UNIVISION_DEFAULT_HEIGHT;
        esb_printf(sb, "  :univision-size '(%u %u)\n", (unsigned)uw, (unsigned)uh);
    }
    esb_printf(sb, "  :vme-ivpv     %s\n", cfg->vme_ivpv ? "#t" : "#f");
    if (cfg->vme_ivfb || cfg->ivfb_heads > 1U) {
        esb_printf(sb, "  :vme-ivfb     %s\n", cfg->vme_ivfb ? "#t" : "#f");
        if (cfg->ivfb_heads >= 1U && cfg->ivfb_heads <= 4U && cfg->ivfb_heads != 1U) {
            esb_printf(sb, "  :ivfb-heads   %u\n", (unsigned)cfg->ivfb_heads);
        }
    }
    if (cfg->pv_host_dir[0] != '\0') {
        esb_puts(sb, "  :pv-host-dir  ");
        esb_append_opt_path(sb, cfg->pv_host_dir, redact_paths);
        esb_putc(sb, '\n');
    }
    esb_printf(sb, "  :audio        %s\n", cfg->audio_enabled ? "#t" : "#f");
    esb_printf(sb, "  :audio-volume %u\n",
               (unsigned)(cfg->audio_volume <= 100U ? cfg->audio_volume
                                                    : XL1200_AUDIO_DEFAULT_VOLUME));
    esb_printf(sb, "  :overscan     %s\n", cfg->overscan_trim ? ":trim" : ":full");
    esb_printf(sb, "  :keymap       :%s\n", km_name);
    esb_printf(sb, "  :mouse-mode   %s\n", cfg->mouse_capture ? ":capture" : ":relative");

    esb_puts(sb, "  :scsi         '(");
    bool first_scsi = true;
    for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
        const EmuMachineScsiCfg *sc = &cfg->scsi[i];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        if (!first_scsi) {
            esb_puts(sb, "\n                  ");
        }
        first_scsi = false;
        const char *kstr = (sc->kind == SCSI_DEV_CDROM) ? ":cdrom"
                           : (sc->kind == SCSI_DEV_TAPE) ? ":tape"
                                                         : ":disk";
        esb_printf(sb, "(%u %s ", i, kstr);
        esb_append_opt_path(sb, sc->path, redact_paths);
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                esb_puts(sb, " :mode :overlay");
                if (sc->overlay_path[0] != '\0') {
                    esb_puts(sb, " :overlay ");
                    esb_append_opt_path(sb, sc->overlay_path, redact_paths);
                }
            } else {
                esb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
            }
        } else if (sc->kind == SCSI_DEV_TAPE) {
            esb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
        }
        esb_putc(sb, ')');
    }
    esb_puts(sb, ")\n");

    esb_puts(sb, "  :net          '(:mode ");
    if (cfg->net_mode == ETH_BACKEND_USER) {
        esb_puts(sb, ":user :cidr ");
        esb_append_escaped_str(sb, cfg->net_cidr[0] ? cfg->net_cidr : "10.0.2.0/24");
        if (cfg->net_chaos_addr[0] != '\0') {
            esb_puts(sb, " :chaos ");
            esb_append_escaped_str(sb, cfg->net_chaos_addr);
        }
        if (cfg->num_hostfwds > 0U) {
            esb_puts(sb, " :hostfwd (");
            for (size_t i = 0U; i < cfg->num_hostfwds; i++) {
                if (i > 0U) {
                    esb_putc(sb, ' ');
                }
                esb_append_escaped_str(sb, cfg->hostfwds[i]);
            }
            esb_putc(sb, ')');
        }
    } else if (cfg->net_mode == ETH_BACKEND_CHAOS) {
        esb_puts(sb, ":chaos :chaos ");
        esb_append_escaped_str(sb, cfg->net_chaos_addr[0] ? cfg->net_chaos_addr : "127.0.0.1:42042");
    } else if (cfg->net_mode == ETH_BACKEND_PCAP) {
        esb_puts(sb, ":pcap :ifname ");
        esb_append_escaped_str(sb, cfg->net_ifname);
    } else if (cfg->net_mode == ETH_BACKEND_TAP) {
        esb_puts(sb, ":tap :ifname ");
        esb_append_escaped_str(sb, cfg->net_ifname);
    } else if (cfg->net_mode == ETH_BACKEND_PACKET) {
        esb_puts(sb, ":veth :ifname ");
        esb_append_escaped_str(sb, cfg->net_ifname);
    } else {
        esb_puts(sb, ":none");
    }
    esb_puts(sb, ")\n");

    esb_puts(sb, "  :serial-a     ");
    esb_append_escaped_str(sb, cfg->serial_a[0] ? cfg->serial_a : "none");
    esb_putc(sb, '\n');
    esb_puts(sb, "  :serial-b     ");
    esb_append_escaped_str(sb, cfg->serial_b[0] ? cfg->serial_b : "none");
    esb_putc(sb, '\n');
    if (cfg->serial_console[0] != '\0' && strcmp(cfg->serial_console, "none") != 0) {
        esb_puts(sb, "  :serial-console ");
        esb_append_escaped_str(sb, cfg->serial_console);
        esb_putc(sb, '\n');
    }
    if (cfg->serial_io1_a[0] != '\0' && strcmp(cfg->serial_io1_a, "none") != 0) {
        esb_puts(sb, "  :serial-io1-a ");
        esb_append_escaped_str(sb, cfg->serial_io1_a);
        esb_putc(sb, '\n');
    }
    if (cfg->serial_io1_b[0] != '\0' && strcmp(cfg->serial_io1_b, "none") != 0) {
        esb_puts(sb, "  :serial-io1-b ");
        esb_append_escaped_str(sb, cfg->serial_io1_b);
        esb_putc(sb, '\n');
    }
    if (cfg->serial_io2_a[0] != '\0' && strcmp(cfg->serial_io2_a, "none") != 0) {
        esb_puts(sb, "  :serial-io2-a ");
        esb_append_escaped_str(sb, cfg->serial_io2_a);
        esb_putc(sb, '\n');
    }
    if (cfg->serial_io2_b[0] != '\0' && strcmp(cfg->serial_io2_b, "none") != 0) {
        esb_puts(sb, "  :serial-io2-b ");
        esb_append_escaped_str(sb, cfg->serial_io2_b);
        esb_putc(sb, '\n');
    }
    for (size_t ei = 0U; ei < 2U; ei++) {
        const EmuMachineExtraNetCfg *en = &cfg->extra_net[ei];
        if (en->net_mode != ETH_BACKEND_NONE) {
            char espec[192];
            if (en->net_mode == ETH_BACKEND_USER) {
                if (en->net_chaos_addr[0] != '\0') {
                    snprintf(espec, sizeof(espec), "user+chaos:%.127s", en->net_chaos_addr);
                } else {
                    snprintf(espec, sizeof(espec), "user");
                }
            } else if (en->net_mode == ETH_BACKEND_TAP) {
                snprintf(espec, sizeof(espec), "tap:%.63s", en->net_ifname);
            } else if (en->net_mode == ETH_BACKEND_PACKET) {
                snprintf(espec, sizeof(espec), "veth:%.63s", en->net_ifname);
            } else if (en->net_mode == ETH_BACKEND_PCAP) {
                snprintf(espec, sizeof(espec), "pcap:%.63s", en->net_ifname);
            } else if (en->net_mode == ETH_BACKEND_CHAOS) {
                snprintf(espec, sizeof(espec), "chaos:%.127s",
                         en->net_chaos_addr[0] ? en->net_chaos_addr : "127.0.0.1:42042");
            } else {
                snprintf(espec, sizeof(espec), "none");
            }
            esb_printf(sb, "  :eth%u         ", (unsigned)(ei + 1U));
            esb_append_escaped_str(sb, espec);
            esb_putc(sb, '\n');
        }
        if (en->has_custom_mac) {
            esb_printf(sb, "  :eth%u-mac     \"%02x:%02x:%02x:%02x:%02x:%02x\"\n",
                       (unsigned)(ei + 1U),
                       (unsigned)en->mac[0], (unsigned)en->mac[1], (unsigned)en->mac[2],
                       (unsigned)en->mac[3], (unsigned)en->mac[4], (unsigned)en->mac[5]);
        }
    }
    if (cfg->io_boards > 1U && cfg->io_boards <= EMU_MACHINE_MAX_IO_BOARDS) {
        esb_printf(sb, "  :io-boards    %u\n", (unsigned)cfg->io_boards);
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
            esb_puts(sb, "  :esdi-disks   '(");
            bool first_esdi = true;
            for (uint32_t slot = 0U; slot < 2U; slot++) {
                const EmuMachineScsiCfg *arr = (slot == 0U) ? cfg->esdi : cfg->io1_esdi;
                for (uint32_t i = 0U; i < EMU_MACHINE_MAX_ESDI; i++) {
                    const EmuMachineScsiCfg *ec = &arr[i];
                    if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                        continue;
                    }
                    if (!first_esdi) {
                        esb_puts(sb, "\n                    ");
                    }
                    first_esdi = false;
                    esb_printf(sb, "(%u ", i + 1U);
                    esb_append_opt_path(sb, ec->path, redact_paths);
                    if (ec->overlay_enabled) {
                        esb_puts(sb, " :mode :overlay");
                        if (ec->overlay_path[0] != '\0') {
                            esb_puts(sb, " :overlay ");
                            esb_append_opt_path(sb, ec->overlay_path, redact_paths);
                        }
                    } else {
                        esb_printf(sb, " :mode %s", ec->read_only ? ":ro" : ":rw");
                    }
                    if (slot == 1U) {
                        esb_puts(sb, " :slot 1");
                    }
                    esb_putc(sb, ')');
                }
            }
            esb_puts(sb, ")\n");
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
            esb_puts(sb, "  :io1-scsi     '(");
            bool first_io1 = true;
            for (uint32_t i = 0U; i < EMU_MACHINE_MAX_SCSI; i++) {
                const EmuMachineScsiCfg *sc = &cfg->io1_scsi[i];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                if (!first_io1) {
                    esb_puts(sb, "\n                    ");
                }
                first_io1 = false;
                const char *kstr = (sc->kind == SCSI_DEV_CDROM) ? ":cdrom"
                                 : (sc->kind == SCSI_DEV_TAPE)  ? ":tape"
                                                                : ":disk";
                esb_printf(sb, "(%u %s ", (unsigned)i, kstr);
                esb_append_opt_path(sb, sc->path, redact_paths);
                if (sc->kind == SCSI_DEV_DISK) {
                    if (sc->overlay_enabled) {
                        esb_puts(sb, " :mode :overlay");
                        if (sc->overlay_path[0] != '\0') {
                            esb_puts(sb, " :overlay ");
                            esb_append_opt_path(sb, sc->overlay_path, redact_paths);
                        }
                    } else {
                        esb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
                    }
                } else if (sc->kind == SCSI_DEV_TAPE) {
                    esb_printf(sb, " :mode %s", sc->read_only ? ":ro" : ":rw");
                }
                esb_putc(sb, ')');
            }
            esb_puts(sb, ")\n");
        }
    }

    esb_printf(sb, "  :debug-local  %s\n", cfg->debug_local ? "#t" : "#f");
    esb_puts(sb, "  :debug-tcp    ");
    esb_append_opt_path(sb, cfg->debug_tcp, false);
    esb_putc(sb, '\n');
    esb_printf(sb, "  :ckpt         '(:interval %" PRIu64 " :max %u :ttl %" PRIu64 "))",
               cfg->ckpt_interval, cfg->ckpt_max, cfg->ckpt_ttl);
}

bool emu_script_format_machine_config(const EmuMachineConfig *cfg,
                                      bool redact_paths,
                                      char *out_buf, size_t out_cap) {
    if (!cfg || !out_buf || out_cap == 0U) {
        return false;
    }
    EmuStrBuf sb = {0};
    format_define_machine_sexpr(&sb, cfg, redact_paths);
    if (sb.oom || !sb.data || sb.len + 1U > out_cap) {
        esb_free(&sb);
        return false;
    }
    memcpy(out_buf, sb.data, sb.len + 1U);
    esb_free(&sb);
    return true;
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

    EmuStrBuf form_sb = {0};
    format_define_machine_sexpr(&form_sb, cfg, false);
    if (form_sb.oom || !form_sb.data) {
        esb_free(&form_sb);
        free(orig);
        set_err(err_buf, err_cap, "out of memory formatting config");
        return false;
    }

    s7_scheme *sc = s7_init();
    if (!sc) {
        esb_free(&form_sb);
        free(orig);
        set_err(err_buf, err_cap, "s7_init() failed during config save");
        return false;
    }
    (void)s7_load_c_string(sc, g_s7_prelude, (s7_int)strlen(g_s7_prelude));
    s7_pointer fn = s7_name_to_value(sc, "emu/%splice-define-machine");
    s7_pointer res = s7_call(sc, fn,
                             s7_list(sc, 2,
                                     s7_make_string(sc, orig ? orig : ""),
                                     s7_make_string(sc, form_sb.data)));
    free(orig);
    esb_free(&form_sb);
    if (!s7_is_string(res)) {
        s7_free(sc);
        set_err(err_buf, err_cap, "s7 splice-define-machine failed");
        return false;
    }

    const char *out_text = s7_string(res);
    size_t out_len = (size_t)s7_string_length(res);

    char tmp_path[528];
    int nw = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (nw < 0 || (size_t)nw >= sizeof(tmp_path)) {
        s7_free(sc);
        set_err(err_buf, err_cap, "config path too long");
        return false;
    }

    FILE *out = fopen(tmp_path, "wb");
    if (!out) {
        s7_free(sc);
        set_err(err_buf, err_cap, "failed to open temporary config file for write");
        return false;
    }
    bool io_ok = (out_len == 0U || fwrite(out_text, 1U, out_len, out) == out_len);
    s7_free(sc);
    if (ferror(out) != 0 || fflush(out) != 0) {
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
 * Persistent User Preferences (prefs.scm) — Parsed via s7 Reader             *
 * ========================================================================== */

void emu_prefs_init_defaults(UiUserPrefs *prefs) {
    if (!prefs) {
        return;
    }
    memset(prefs, 0, sizeof(*prefs));
    prefs->scale_mode = 0;
    prefs->crt_mode = 0;
    prefs->release_hotkey = 0;
    prefs->large_font = false;
    prefs->overscan_trim = true;
    prefs->status_bar = true;
    prefs->audio_muted = false;
    prefs->audio_volume = 60U;
    prefs->clipboard_delay_ms = 20U;
    prefs->recent_count = 0U;
}

bool emu_prefs_default_path(char *buf, size_t cap) {
    return emu_os_prefs_default_path(buf, cap);
}

static bool prefs_parent_dir(const char *path, char *out, size_t cap) {
    if (!path || !out || cap < 2U) {
        return false;
    }
    extract_dirname(path, out, cap);
    return true;
}

bool emu_prefs_load(UiUserPrefs *prefs, const char *path_or_null) {
    if (!prefs) {
        return false;
    }
    emu_prefs_init_defaults(prefs);

    char resolved[1024];
    const char *path = path_or_null;
    if (!path || path[0] == '\0') {
        if (!emu_prefs_default_path(resolved, sizeof(resolved))) {
            return false;
        }
        path = resolved;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    int64_t fsz = emu_ftell64(fp);
    if (fsz <= 0 || fsz > (int64_t)(4U * 1024U * 1024U) || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return (fsz == 0);
    }

    size_t len = (size_t)fsz;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        return false;
    }
    if (fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        return false;
    }
    buf[len] = '\0';
    fclose(fp);

    s7_scheme *sc = s7_init();
    if (!sc) {
        free(buf);
        return false;
    }
    (void)s7_load_c_string(sc, g_s7_prelude, (s7_int)strlen(g_s7_prelude));
    s7_pointer fn = s7_name_to_value(sc, "emu/%parse-prefs-string");
    s7_pointer form = s7_call(sc, fn, s7_list(sc, 1, s7_make_string(sc, buf)));
    free(buf);

    if (!s7_is_pair(form)) {
        s7_free(sc);
        return false;
    }

    for (s7_pointer p = s7_cdr(form); s7_is_pair(p); p = s7_cdr(p)) {
        s7_pointer entry = s7_car(p);
        if (!s7_is_pair(entry) || !s7_is_symbol(s7_car(entry))) {
            continue;
        }
        const char *tag = s7_symbol_name(s7_car(entry));
        s7_pointer args = s7_cdr(entry);
        if (!s7_is_pair(args)) {
            continue;
        }
        s7_pointer v = s7_car(args);

        if (strcmp(tag, "scale-mode") == 0 && (s7_is_symbol(v) || s7_is_keyword(v) || s7_is_string(v))) {
            const char *s = s7_is_string(v) ? s7_string(v) : sym_or_kw_name(sc, v);
            if (ascii_ieq(s, "linear")) prefs->scale_mode = 1;
            else if (ascii_ieq(s, "integer")) prefs->scale_mode = 2;
            else prefs->scale_mode = 0;
        } else if (strcmp(tag, "crt-mode") == 0 && (s7_is_symbol(v) || s7_is_keyword(v) || s7_is_string(v))) {
            const char *s = s7_is_string(v) ? s7_string(v) : sym_or_kw_name(sc, v);
            if (ascii_ieq(s, "subtle")) prefs->crt_mode = 1;
            else if (ascii_ieq(s, "authentic")) prefs->crt_mode = 2;
            else prefs->crt_mode = 0;
        } else if (strcmp(tag, "release-hotkey") == 0 && (s7_is_symbol(v) || s7_is_keyword(v) || s7_is_string(v))) {
            const char *s = s7_is_string(v) ? s7_string(v) : sym_or_kw_name(sc, v);
            if (ascii_ieq(s, "ralt")) prefs->release_hotkey = 1;
            else if (ascii_ieq(s, "ctrl-alt")) prefs->release_hotkey = 2;
            else if (ascii_ieq(s, "f12")) prefs->release_hotkey = 3;
            else if (ascii_ieq(s, "scrolllock")) prefs->release_hotkey = 4;
            else prefs->release_hotkey = 0;
        } else if (strcmp(tag, "large-font") == 0) {
            prefs->large_font = s7_boolean(sc, v);
        } else if (strcmp(tag, "overscan-trim") == 0) {
            prefs->overscan_trim = s7_boolean(sc, v);
        } else if (strcmp(tag, "status-bar") == 0) {
            prefs->status_bar = s7_boolean(sc, v);
        } else if (strcmp(tag, "audio-muted") == 0) {
            prefs->audio_muted = s7_boolean(sc, v);
        } else if (strcmp(tag, "audio-volume") == 0 && s7_is_integer(v)) {
            s7_int iv = s7_integer(v);
            if (iv >= 0 && iv <= 100) prefs->audio_volume = (uint32_t)iv;
        } else if (strcmp(tag, "clipboard-delay-ms") == 0 && s7_is_integer(v)) {
            s7_int iv = s7_integer(v);
            if (iv >= 0 && iv <= 2000) prefs->clipboard_delay_ms = (uint32_t)iv;
        } else if (strcmp(tag, "default-rom-low") == 0 && s7_is_string(v)) {
            safe_copy(prefs->default_rom_low, sizeof(prefs->default_rom_low), s7_string(v));
        } else if (strcmp(tag, "default-rom-hi") == 0 && s7_is_string(v)) {
            safe_copy(prefs->default_rom_hi, sizeof(prefs->default_rom_hi), s7_string(v));
        } else if (strcmp(tag, "default-clean-rom") == 0 && s7_is_string(v)) {
            safe_copy(prefs->default_clean_rom, sizeof(prefs->default_clean_rom), s7_string(v));
        } else if (strcmp(tag, "default-kernel") == 0 && s7_is_string(v)) {
            safe_copy(prefs->default_kernel, sizeof(prefs->default_kernel), s7_string(v));
        } else if (strcmp(tag, "default-machines-dir") == 0 && s7_is_string(v)) {
            safe_copy(prefs->default_machines_dir, sizeof(prefs->default_machines_dir), s7_string(v));
        } else if (strcmp(tag, "recent") == 0) {
            prefs->recent_count = 0U;
            for (s7_pointer it = args; s7_is_pair(it) && prefs->recent_count < UI_PREFS_MAX_RECENT; it = s7_cdr(it)) {
                s7_pointer rec = s7_car(it);
                if (!s7_is_pair(rec) || !s7_is_string(s7_car(rec))) {
                    continue;
                }
                const char *rpath = s7_string(s7_car(rec));
                const char *rname = (s7_is_pair(s7_cdr(rec)) && s7_is_string(s7_cadr(rec)))
                                        ? s7_string(s7_cadr(rec)) : "";
                if (rpath[0] == '\0') {
                    continue;
                }
                safe_copy(prefs->recent[prefs->recent_count].path,
                          sizeof(prefs->recent[prefs->recent_count].path), rpath);
                safe_copy(prefs->recent[prefs->recent_count].name,
                          sizeof(prefs->recent[prefs->recent_count].name), rname);
                prefs->recent_count++;
            }
        }
    }

    s7_free(sc);
    return true;
}

bool emu_prefs_save(const UiUserPrefs *prefs, const char *path_or_null) {
    if (!prefs) {
        return false;
    }
    char resolved[1024];
    const char *path = path_or_null;
    if (!path || path[0] == '\0') {
        if (!emu_prefs_default_path(resolved, sizeof(resolved))) {
            return false;
        }
        path = resolved;
    }

    char dir[1024];
    if (prefs_parent_dir(path, dir, sizeof(dir)) && dir[0] != '\0') {
        if (!emu_os_mkdir_p(dir)) {
            return false;
        }
    }

    const char *scale_str = (prefs->scale_mode == 1) ? "linear"
                          : (prefs->scale_mode == 2) ? "integer" : "nearest";
    const char *crt_str = (prefs->crt_mode == 1) ? "subtle"
                        : (prefs->crt_mode == 2) ? "authentic" : "off";
    const char *hk_str = (prefs->release_hotkey == 1) ? "ralt"
                       : (prefs->release_hotkey == 2) ? "ctrl-alt"
                       : (prefs->release_hotkey == 3) ? "f12"
                       : (prefs->release_hotkey == 4) ? "scrolllock" : "rctrl";

    EmuStrBuf sb = {0};
    esb_puts(&sb, ";;; Ivory XL1200 user preferences\n(prefs\n");
    esb_printf(&sb, "  (scale-mode %s)\n", scale_str);
    esb_printf(&sb, "  (crt-mode %s)\n", crt_str);
    esb_printf(&sb, "  (release-hotkey %s)\n", hk_str);
    esb_printf(&sb, "  (large-font %s)\n", prefs->large_font ? "#t" : "#f");
    esb_printf(&sb, "  (overscan-trim %s)\n", prefs->overscan_trim ? "#t" : "#f");
    esb_printf(&sb, "  (status-bar %s)\n", prefs->status_bar ? "#t" : "#f");
    esb_printf(&sb, "  (audio-muted %s)\n", prefs->audio_muted ? "#t" : "#f");
    esb_printf(&sb, "  (audio-volume %u)\n", (unsigned)(prefs->audio_volume <= 100U ? prefs->audio_volume : 60U));
    esb_printf(&sb, "  (clipboard-delay-ms %u)\n", (unsigned)prefs->clipboard_delay_ms);
    if (prefs->default_rom_low[0] != '\0') {
        esb_puts(&sb, "  (default-rom-low "); esb_append_escaped_str(&sb, prefs->default_rom_low); esb_puts(&sb, ")\n");
    }
    if (prefs->default_rom_hi[0] != '\0') {
        esb_puts(&sb, "  (default-rom-hi "); esb_append_escaped_str(&sb, prefs->default_rom_hi); esb_puts(&sb, ")\n");
    }
    if (prefs->default_clean_rom[0] != '\0') {
        esb_puts(&sb, "  (default-clean-rom "); esb_append_escaped_str(&sb, prefs->default_clean_rom); esb_puts(&sb, ")\n");
    }
    if (prefs->default_kernel[0] != '\0') {
        esb_puts(&sb, "  (default-kernel "); esb_append_escaped_str(&sb, prefs->default_kernel); esb_puts(&sb, ")\n");
    }
    if (prefs->default_machines_dir[0] != '\0') {
        esb_puts(&sb, "  (default-machines-dir "); esb_append_escaped_str(&sb, prefs->default_machines_dir); esb_puts(&sb, ")\n");
    }
    esb_puts(&sb, "  (recent");
    for (size_t i = 0U; i < prefs->recent_count && i < UI_PREFS_MAX_RECENT; i++) {
        if (prefs->recent[i].path[0] == '\0') {
            continue;
        }
        esb_puts(&sb, "\n    (");
        esb_append_escaped_str(&sb, prefs->recent[i].path);
        esb_putc(&sb, ' ');
        esb_append_escaped_str(&sb, prefs->recent[i].name);
        esb_putc(&sb, ')');
    }
    esb_puts(&sb, "))\n");

    if (sb.oom || !sb.data) {
        esb_free(&sb);
        return false;
    }

    char tmp_path[1040];
    int nw = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (nw < 0 || (size_t)nw >= sizeof(tmp_path)) {
        esb_free(&sb);
        return false;
    }
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        esb_free(&sb);
        return false;
    }
    bool ok = (fwrite(sb.data, 1U, sb.len, fp) == sb.len);
    esb_free(&sb);
    if (ferror(fp) != 0 || fflush(fp) != 0) {
        ok = false;
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        (void)emu_unlink_file(tmp_path);
        return false;
    }
    if (emu_atomic_replace(tmp_path, path) != 0) {
        (void)emu_unlink_file(tmp_path);
        return false;
    }
    return true;
}

void emu_prefs_add_recent(UiUserPrefs *prefs, const char *path, const char *name) {
    if (!prefs || !path || path[0] == '\0') {
        return;
    }
    size_t existing = UI_PREFS_MAX_RECENT;
    for (size_t i = 0U; i < prefs->recent_count && i < UI_PREFS_MAX_RECENT; i++) {
        if (strcmp(prefs->recent[i].path, path) == 0) {
            existing = i;
            break;
        }
    }
    if (existing < UI_PREFS_MAX_RECENT) {
        for (size_t i = existing; i > 0U; i--) {
            prefs->recent[i] = prefs->recent[i - 1U];
        }
    } else {
        size_t new_count = (prefs->recent_count < UI_PREFS_MAX_RECENT)
                               ? (prefs->recent_count + 1U) : UI_PREFS_MAX_RECENT;
        for (size_t i = new_count - 1U; i > 0U; i--) {
            prefs->recent[i] = prefs->recent[i - 1U];
        }
        prefs->recent_count = new_count;
    }
    safe_copy(prefs->recent[0].path, sizeof(prefs->recent[0].path), path);
    safe_copy(prefs->recent[0].name, sizeof(prefs->recent[0].name), name ? name : path_basename_only(path));
}

void emu_prefs_clear_recent(UiUserPrefs *prefs) {
    if (!prefs) {
        return;
    }
    memset(prefs->recent, 0, sizeof(prefs->recent));
    prefs->recent_count = 0U;
}

/* ========================================================================== *
 * s7 Primitives for Prelude (Config Dir, Dir Listing, Action Sync, Format)   *
 * ========================================================================== */

static s7_pointer scm_emu_config_dir(s7_scheme *sc, s7_pointer args) {
    (void)args;
    char dir[1024];
    if (!emu_os_user_config_dir(dir, sizeof(dir))) {
        return s7_f(sc);
    }
    return s7_make_string(sc, dir);
}

static s7_pointer scm_emu_active_config_dir(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || ctx->host->active_config_path[0] == '\0') {
        return s7_f(sc);
    }
    char dir[512];
    extract_dirname(ctx->host->active_config_path, dir, sizeof(dir));
    if (dir[0] == '\0') {
        return s7_f(sc);
    }
    return s7_make_string(sc, dir);
}

static s7_pointer scm_emu_list_dir(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_dir = s7_car(args);
    if (!s7_is_string(p_dir)) {
        return s7_nil(sc);
    }
    char **names = NULL;
    size_t count = 0U;
    if (!emu_os_list_dir(s7_string(p_dir), &names, &count)) {
        return s7_nil(sc);
    }
    s7_pointer acc = s7_nil(sc);
    for (size_t i = count; i > 0U; i--) {
        acc = s7_cons(sc, s7_make_string(sc, names[i - 1U]), acc);
    }
    emu_os_list_dir_free(names, count);
    return acc;
}

static s7_pointer scm_emu_clear_actions_c(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (ctx) {
        ctx->num_actions = 0U;
    }
    return s7_t(sc);
}

static s7_pointer scm_emu_format_machine_config(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host || !ctx->host->cfg) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/%format-machine-config: no active config")));
    }
    bool redact = s7_is_pair(args) ? s7_boolean(sc, s7_car(args)) : false;
    EmuStrBuf sb = {0};
    format_define_machine_sexpr(&sb, ctx->host->cfg, redact);
    if (sb.oom || !sb.data) {
        esb_free(&sb);
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "out of memory formatting config")));
    }
    s7_pointer res = s7_make_string(sc, sb.data);
    esb_free(&sb);
    return res;
}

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
    s7_define_function(sc, "emu/%cmd-raw", scm_emu_cmd_raw, 1, 0, false,
                       "internal raw debug_ctl dispatcher");
    s7_define_function(sc, "emu/export-bug-report", scm_emu_export_bug_report, 0, 1, false,
                       "(emu/export-bug-report [dir]) export diagnostic bug report bundle directory");
    s7_define_function(sc, "emu/%config-dir", scm_emu_config_dir, 0, 0, false,
                       "internal user config directory resolver");
    s7_define_function(sc, "emu/%active-config-dir", scm_emu_active_config_dir, 0, 0, false,
                       "internal active machine config directory resolver");
    s7_define_function(sc, "emu/%list-dir", scm_emu_list_dir, 1, 0, false,
                       "internal sorted directory listing helper");
    s7_define_function(sc, "emu/%clear-actions-c!", scm_emu_clear_actions_c, 0, 0, false,
                       "internal C action cache clearer");
    s7_define_function(sc, "emu/%format-machine-config", scm_emu_format_machine_config, 0, 1, false,
                       "internal canonical define-machine formatter");
    s7_define_function(sc, "emu/fep-create", scm_emu_fep_create, 2, 0, false,
                       "(emu/fep-create path size-or-preset) create Initial FEPFS disk image");
    s7_define_function(sc, "emu/disk-create-blank", scm_emu_disk_create_blank, 2, 0, false,
                       "(emu/disk-create-blank path size-or-preset) create blank raw 1280B-sector disk");
    s7_define_function(sc, "emu/tape-create", scm_emu_tape_create, 1, 0, false,
                       "(emu/tape-create path) create blank SIMH .tap tape image");
    s7_define_function(sc, "emu/drive-presets", scm_emu_drive_presets, 0, 0, false,
                       "(emu/drive-presets) list period-correct XL1200 ESDI & SCSI drive presets");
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

static bool run_action_scripts_proc(EmuScriptCtx *sc, const char *proc_name,
                                    char *err_buf, size_t err_cap) {
    if (!sc || !sc->s7) {
        set_err(err_buf, err_cap, "invalid script context");
        return false;
    }
    s7_pointer fn = s7_name_to_value(sc->s7, proc_name);
    if (!s7_is_procedure(fn)) {
        set_err(err_buf, err_cap, "missing action script loader procedure");
        return false;
    }
    s7_pointer res = s7_call(sc->s7, fn, s7_nil(sc->s7));
    if (s7_is_pair(res)) {
        /* (:loaded n :errors ((path . msg) ...)) */
        for (s7_pointer p = res; s7_is_pair(p) && s7_is_pair(s7_cdr(p)); p = s7_cddr(p)) {
            if (kw_eq(sc->s7, s7_car(p), "errors")) {
                s7_pointer errs = s7_cadr(p);
                if (s7_is_pair(errs)) {
                    s7_pointer first = s7_car(errs);
                    if (s7_is_pair(first) && s7_is_string(s7_car(first)) && s7_is_string(s7_cdr(first))) {
                        char msg[512];
                        snprintf(msg, sizeof(msg), "%s: %s", s7_string(s7_car(first)), s7_string(s7_cdr(first)));
                        set_err(err_buf, err_cap, msg);
                    } else {
                        set_err(err_buf, err_cap, "action script error(s) occurred");
                    }
                    return false;
                }
            }
        }
    }
    return true;
}

bool emu_script_load_action_scripts(EmuScriptCtx *sc, char *err_buf, size_t err_cap) {
    return run_action_scripts_proc(sc, "emu/load-action-scripts!", err_buf, err_cap);
}

bool emu_script_reload_action_scripts(EmuScriptCtx *sc, char *err_buf, size_t err_cap) {
    return run_action_scripts_proc(sc, "emu/reload-action-scripts!", err_buf, err_cap);
}

bool emu_script_dispatch_ctl(EmuScriptCtx *sc, const char *line,
                             char *out_buf, size_t out_cap,
                             char *err_buf, size_t err_cap) {
    if (out_buf && out_cap > 0U) {
        out_buf[0] = '\0';
    }
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (!sc || !sc->s7 || !line) {
        set_err(err_buf, err_cap, "invalid script context or ctl line");
        return false;
    }
    s7_pointer fn = s7_name_to_value(sc->s7, "emu/dispatch-ctl");
    if (!s7_is_procedure(fn)) {
        set_err(err_buf, err_cap, "missing emu/dispatch-ctl");
        return false;
    }
    s7_pointer res = s7_call(sc->s7, fn, s7_list(sc->s7, 1, s7_make_string(sc->s7, line)));
    if (s7_is_string(res)) {
        if (out_buf && out_cap > 0U) {
            snprintf(out_buf, out_cap, "%s", s7_string(res));
        }
        return true;
    }
    set_err(err_buf, err_cap, "emu/dispatch-ctl returned non-string");
    return false;
}
