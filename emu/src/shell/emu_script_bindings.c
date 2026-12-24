/*
 * SPDX-License-Identifier: MIT
 *
 * emu_script_bindings.c — s7 Scheme C-API primitives for emulator control
 */

#include "emu_script_internal.h"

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
    bool ok = debug_ctl_exec_raw(ctx->host->dbg, &sink, cmd_str,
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

s7_pointer scm_emu_cmd(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_str = s7_car(args);
    if (!s7_is_string(p_str)) {
        return s7_wrong_type_arg_error(sc, "emu/cmd", 1, p_str, "string");
    }
    return run_debug_ctl_cmd_str(sc, ctx, s7_string(p_str));
}

s7_pointer scm_emu_cmd_raw(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_str = s7_car(args);
    if (!s7_is_string(p_str)) {
        return s7_wrong_type_arg_error(sc, "emu/%cmd-raw", 1, p_str, "string");
    }
    if (!ctx || !ctx->host || !ctx->host->dbg || !ctx->host->cpu || !ctx->host->board) {
        return s7_make_string(sc, "ERR emulator not initialized\n");
    }
    ScriptBufSink bs = { NULL, 0U, 0U };
    DebugCtlSink sink = { .write = script_buf_sink_write, .ctx = &bs };
    host_lock(ctx->host);
    (void)debug_ctl_exec_raw(ctx->host->dbg, &sink, s7_string(p_str),
                             ctx->host->cpu, ctx->host->board, ctx->host->mem,
                             ctx->host->sdl_opened, true);
    host_unlock(ctx->host);
    s7_pointer res = s7_make_string(sc, bs.buf ? bs.buf : "");
    free(bs.buf);
    return res;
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

static IvoryStatus create_disk_from_arg(s7_scheme *sc, const char *fn, s7_pointer arg,
                                        const char *path, bool format_fepfs,
                                        char *err, size_t err_cap, s7_pointer *out_err) {
    if (s7_is_integer(arg)) {
        if (s7_integer(arg) <= 0) {
            *out_err = s7_wrong_type_arg_error(sc, fn, 2, arg, "positive integer MiB or preset id");
            return IVORY_ERR_INVALID_ARG;
        }
        return format_fepfs
                   ? fep_tools_create_fepfs(path, (uint64_t)s7_integer(arg), err, err_cap)
                   : fep_tools_create_blank(path, (uint64_t)s7_integer(arg), err, err_cap);
    }
    const char *preset = sym_or_kw_name(sc, arg);
    if (!preset || preset[0] == '\0') {
        *out_err = s7_wrong_type_arg_error(sc, fn, 2, arg, "positive integer MiB or preset id");
        return IVORY_ERR_INVALID_ARG;
    }
    return fep_tools_create_preset(path, preset, format_fepfs, err, err_cap);
}

s7_pointer scm_emu_fep_create(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_path = s7_car(args);
    s7_pointer p_spec = s7_cadr(args);
    if (!s7_is_string(p_path)) {
        return s7_wrong_type_arg_error(sc, "emu/fep-create", 1, p_path, "string");
    }
    char err[256] = {0};
    s7_pointer arg_err = NULL;
    IvoryStatus st = create_disk_from_arg(sc, "emu/fep-create", p_spec,
                                          s7_string(p_path), true, err, sizeof(err), &arg_err);
    if (arg_err) {
        return arg_err;
    }
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : debug_ctl_status_name(st))));
    }
    return s7_t(sc);
}

s7_pointer scm_emu_disk_create_blank(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_path = s7_car(args);
    s7_pointer p_spec = s7_cadr(args);
    if (!s7_is_string(p_path)) {
        return s7_wrong_type_arg_error(sc, "emu/disk-create-blank", 1, p_path, "string");
    }
    char err[256] = {0};
    s7_pointer arg_err = NULL;
    IvoryStatus st = create_disk_from_arg(sc, "emu/disk-create-blank", p_spec,
                                          s7_string(p_path), false, err, sizeof(err), &arg_err);
    if (arg_err) {
        return arg_err;
    }
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : debug_ctl_status_name(st))));
    }
    return s7_t(sc);
}

s7_pointer scm_emu_tape_create(s7_scheme *sc, s7_pointer args) {
    s7_pointer p_path = s7_car(args);
    if (!s7_is_string(p_path)) {
        return s7_wrong_type_arg_error(sc, "emu/tape-create", 1, p_path, "string");
    }
    char err[256] = {0};
    IvoryStatus st = fep_tools_create_tape(s7_string(p_path), err, sizeof(err));
    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : debug_ctl_status_name(st))));
    }
    return s7_t(sc);
}

s7_pointer scm_emu_drive_presets(s7_scheme *sc, s7_pointer args) {
    (void)args;
    s7_pointer acc = s7_nil(sc);
    for (size_t i = IVORY_DRIVE_PRESET_COUNT; i > 0U; i--) {
        const IvoryDrivePreset *p = ivory_drive_preset_at(i - 1U);
        s7_pointer bus = s7_make_keyword(sc, (p->bus == IVORY_DRIVE_BUS_ESDI) ? "esdi" : "scsi");
        s7_pointer entry = s7_list(
            sc, 10,
            s7_make_string(sc, p->id),
            bus,
            s7_make_string(sc, p->btn_label),
            s7_make_integer(sc, (s7_int)p->size_mib),
            s7_make_integer(sc, (s7_int)p->cylinders),
            s7_make_integer(sc, (s7_int)p->heads),
            s7_make_integer(sc, (s7_int)p->sectors_per_track),
            s7_make_string(sc, p->scsi_vendor ? p->scsi_vendor : ""),
            s7_make_string(sc, p->scsi_product ? p->scsi_product : ""),
            s7_make_string(sc, p->scsi_rev ? p->scsi_rev : ""));
        acc = s7_cons(sc, entry, acc);
    }
    return acc;
}

s7_pointer scm_emu_fep_info(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_overlay_commit(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    s7_pointer p_tid = s7_car(args);
    if (!s7_is_integer(p_tid) || s7_integer(p_tid) < 0 || s7_integer(p_tid) > 6) {
        return s7_wrong_type_arg_error(sc, "emu/overlay-commit", 1, p_tid, "target id 0..6");
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "scsi commit %lld", (long long)s7_integer(p_tid));
    return run_debug_ctl_cmd_str(sc, ctx, cmd);
}

s7_pointer scm_emu_overlay_reset(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_serial_set(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_serial_read(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_serial_write(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_quit(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_state(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_instr_count(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_pc(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_reg(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_vma(s7_scheme *sc, s7_pointer args) {
    return scm_emu_vma_or_pma(sc, args, true);
}

s7_pointer scm_emu_pma(s7_scheme *sc, s7_pointer args) {
    return scm_emu_vma_or_pma(sc, args, false);
}

s7_pointer scm_emu_word(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_disasm(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_bt_sym(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_inspect(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_trap_info(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_pause(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_resume(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_paused_p(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_halted_p(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_nmi(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_warm_reset(s7_scheme *sc, s7_pointer args) {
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
        if (ctx->host->dbg->pv_rpc_host) {
            pv_rpc_host_reset((PvRpcHost *)ctx->host->dbg->pv_rpc_host);
        }
        if (ctx->host->dbg->audio_host) {
            Xl1200Audio *audio = (Xl1200Audio *)ctx->host->dbg->audio_host;
            sdl_audio_set_clock_source(audio, &ctx->host->cpu->microsecond_clock);
            Xl1200AudioCallback acb;
            sdl_audio_fill_callback(audio, &acb);
            merlin_set_audio_callback(ctx->host->board, &acb);
            sdl_audio_set_silenced(audio, ctx->host->dbg->paused);
        }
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

s7_pointer scm_emu_power_reset(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_nvram_save(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_rtc_year(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_rtc_shift_28y(s7_scheme *sc, s7_pointer args) {
    (void)args;
    return s7_make_integer(sc, (s7_int)XL1200_RTC_Y2K_SHIFT_SEC);
}

s7_pointer scm_emu_push_named_key(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_push_ascii(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_mouse(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_is_async_p(s7_scheme *sc, s7_pointer args) {
    (void)args;
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    bool async = (ctx && ctx->host && ctx->host->is_running &&
                  ctx->host->is_running(ctx->host->host_ctx));
    return s7_make_boolean(sc, async);
}

s7_pointer scm_emu_quit_requested_p(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_set_ceiling(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_sync_step(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_register_action_c(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_add_break_c(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_add_watch_c(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_record_task_err(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_audio_muted_p(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_audio_mute_set(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    bool muted = s7_boolean(sc, s7_car(args));
    Xl1200Audio *audio = ctx ? host_audio(ctx->host) : NULL;
    if (audio) {
        sdl_audio_set_muted(audio, muted);
    }
    return s7_make_boolean(sc, muted);
}

s7_pointer scm_emu_audio_volume(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_audio_volume_set(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_audio_beep(s7_scheme *sc, s7_pointer args) {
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

s7_pointer scm_emu_export_bug_report(s7_scheme *sc, s7_pointer args) {
    EmuScriptCtx *ctx = ctx_from_s7(sc);
    if (!ctx || !ctx->host) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, "emu/export-bug-report: not initialized")));
    }
    const char *dir = NULL;
    char def_dir[256];
    if (s7_is_pair(args)) {
        s7_pointer p_dir = s7_car(args);
        if (!s7_is_string(p_dir)) {
            return s7_wrong_type_arg_error(sc, "emu/export-bug-report", 1, p_dir, "string");
        }
        dir = s7_string(p_dir);
    }
    if (!dir || dir[0] == '\0') {
        ivory_bug_report_default_filename(def_dir, sizeof(def_dir));
        dir = def_dir;
    }

    char err[256] = {0};
    host_lock(ctx->host);
    const IvoryCoreApi *api = host_api(ctx->host);
    IvoryBugReportParams brp;
    memset(&brp, 0, sizeof(brp));
    brp.cfg              = ctx->host->cfg;
    brp.active_cfg_path  = ctx->host->active_config_path;
    brp.dbg              = ctx->host->dbg;
    brp.serial_host      = (ctx->host->dbg && ctx->host->dbg->serial_host)
                               ? (const Xl1200SerialHost *)ctx->host->dbg->serial_host
                               : NULL;
    brp.ckpts            = (ctx->host->dbg) ? ctx->host->dbg->ckpts : NULL;
    brp.cpu              = ctx->host->cpu;
    brp.mem              = ctx->host->mem;
    brp.board            = ctx->host->board;
    brp.api              = api;
    brp.include_snapshot = (api != NULL && ctx->host->cpu != NULL &&
                            ctx->host->mem != NULL && ctx->host->board != NULL &&
                            !(ctx->host->dbg && ctx->host->dbg->powered_off));
    IvoryStatus st = ivory_bug_report_save_dir(dir, &brp, err, sizeof(err));
    host_unlock(ctx->host);

    if (st != IVORY_OK) {
        return s7_error(sc, s7_make_symbol(sc, "emu-error"),
                        s7_list(sc, 1, s7_make_string(sc, err[0] ? err : "bug report export failed")));
    }
    return s7_make_string(sc, dir);
}

