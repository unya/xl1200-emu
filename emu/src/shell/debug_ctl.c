/*
 * SPDX-License-Identifier: MIT
 *
 * debug_ctl.c — Live IPC debug server, clock control, power/reset & command dispatch
 */

#include "debug_ctl_internal.h"


/* ========================================================================== *
 * Shared Status, VRAM Metrics & PBM/PPM Dump Helpers                         *
 * ========================================================================== */

const char *debug_ctl_status_name(IvoryStatus st) {
    switch (st) {
    case IVORY_OK:                       return "OK";
    case IVORY_HALTED:                   return "HALTED";
    case IVORY_TRAP_TAKEN:               return "TRAP_TAKEN";
    case IVORY_ERR_UNIMPLEMENTED_OPCODE: return "ERR_UNIMPLEMENTED_OPCODE";
    case IVORY_ERR_ILLEGAL_INSTRUCTION:  return "ERR_ILLEGAL_INSTRUCTION";
    case IVORY_ERR_BUS_FAULT:            return "ERR_BUS_FAULT";
    case IVORY_ERR_STACK_OVERFLOW:       return "ERR_STACK_OVERFLOW";
    case IVORY_ERR_STACK_UNDERFLOW:      return "ERR_STACK_UNDERFLOW";
    case IVORY_ERR_INVALID_ARG:          return "ERR_INVALID_ARG";
    case IVORY_ERR_IO:                   return "ERR_IO";
    case IVORY_ERR_BAD_FORMAT:           return "ERR_BAD_FORMAT";
    case IVORY_ERR_BAD_CHECKSUM:         return "ERR_BAD_CHECKSUM";
    case IVORY_ERR_OOM:                  return "ERR_OOM";
    case IVORY_ERR_DOUBLE_FAULT:         return "ERR_DOUBLE_FAULT";
    default:                             return "UNKNOWN";
    }
}

const char *pc_phase_str(IvoryWord pc) {
    if (pc.q.data_type == DTP_EVEN_PC) {
        return "EVEN";
    }
    if (pc.q.data_type == DTP_ODD_PC) {
        return "ODD";
    }
    return "OTHER";
}

typedef struct VramMetricsCache {
    bool             valid;
    const IvoryWord *vram_ptr;
    uint32_t         vram_words;
    uint64_t         vram_write_count;
    uint32_t         video_ctrl;
    uint32_t         width;
    uint32_t         height;
    uint32_t         stride;
    size_t           nonzero;
    size_t           nonbg;
    uint64_t         hash;
} VramMetricsCache;

static VramMetricsCache g_vram_metrics_cache;

static void vram_metrics_cache_invalidate(void) {
    g_vram_metrics_cache.valid = false;
}

void debug_ctl_compute_vram_metrics(const MerlinBoard *board, const IvoryMem *mem,
                                    size_t *out_nonzero, size_t *out_nonbg, uint64_t *out_hash) {
    size_t nonzero = 0U;
    size_t nonbg = 0U;
    uint64_t hash = FNV1A_64_OFFSET;

    if (mem && mem->vram) {
        uint32_t width = (board && board->console.width != 0U)
                             ? board->console.width
                             : XL1200_CONSOLE_WIDTH;
        uint32_t height = (board && board->console.height != 0U)
                              ? board->console.height
                              : XL1200_CONSOLE_HEIGHT;
        uint32_t stride = (board && board->console.words_per_line != 0U)
                              ? board->console.words_per_line
                              : XL1200_CONSOLE_WORDS_PER_LINE;

        /* O(1) cache hit when VRAM write counter & display geometry are unchanged.
         * Skip caching when board == NULL or vram_write_count == 0 so fresh test
         * boards and direct test writes into mem->vram never observe stale data. */
        if (board != NULL && board->vram_write_count > 0U &&
            g_vram_metrics_cache.valid &&
            g_vram_metrics_cache.vram_ptr == mem->vram &&
            g_vram_metrics_cache.vram_words == mem->vram_words &&
            g_vram_metrics_cache.vram_write_count == board->vram_write_count &&
            g_vram_metrics_cache.video_ctrl == board->console.video_ctrl &&
            g_vram_metrics_cache.width == width &&
            g_vram_metrics_cache.height == height &&
            g_vram_metrics_cache.stride == stride) {
            if (out_nonzero) {
                *out_nonzero = g_vram_metrics_cache.nonzero;
            }
            if (out_nonbg) {
                *out_nonbg = g_vram_metrics_cache.nonbg;
            }
            if (out_hash) {
                *out_hash = g_vram_metrics_cache.hash;
            }
            return;
        }

        for (uint32_t i = 0U; i < mem->vram_words; i++) {
            uint32_t w = (uint32_t)mem->vram[i].q.pointer;
            if (w != 0U) {
                nonzero++;
                if (w != UINT32_C(0xFFFFFFFF)) {
                    nonbg++;
                }
            }
        }

        uint32_t visible_words = (width + 31U) / 32U;

        for (uint32_t y = 0U; y < height; y++) {
            size_t row_base = (size_t)y * (size_t)stride;
            for (uint32_t wx = 0U; wx < visible_words; wx++) {
                size_t idx = row_base + (size_t)wx;
                uint32_t bits = (idx < (size_t)mem->vram_words)
                                    ? (uint32_t)mem->vram[idx].q.pointer
                                    : 0U;
                hash ^= (uint64_t)(bits & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 8) & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 16) & 0xFFU);
                hash *= FNV1A_64_PRIME;
                hash ^= (uint64_t)((bits >> 24) & 0xFFU);
                hash *= FNV1A_64_PRIME;
            }
        }

        if (board != NULL && board->vram_write_count > 0U) {
            g_vram_metrics_cache.valid = true;
            g_vram_metrics_cache.vram_ptr = mem->vram;
            g_vram_metrics_cache.vram_words = mem->vram_words;
            g_vram_metrics_cache.vram_write_count = board->vram_write_count;
            g_vram_metrics_cache.video_ctrl = board->console.video_ctrl;
            g_vram_metrics_cache.width = width;
            g_vram_metrics_cache.height = height;
            g_vram_metrics_cache.stride = stride;
            g_vram_metrics_cache.nonzero = nonzero;
            g_vram_metrics_cache.nonbg = nonbg;
            g_vram_metrics_cache.hash = hash;
        }
    }

    if (out_nonzero) {
        *out_nonzero = nonzero;
    }
    if (out_nonbg) {
        *out_nonbg = nonbg;
    }
    if (out_hash) {
        *out_hash = hash;
    }
}

IvoryStatus debug_ctl_dump_vram_pbm(const char *path, const MerlinBoard *board,
                                    const IvoryMem *mem, bool verbose) {
    if (!path || !board || !mem || !mem->vram) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t w = (board->console.width != 0U) ? board->console.width : XL1200_CONSOLE_WIDTH;
    uint32_t h = (board->console.height != 0U) ? board->console.height : XL1200_CONSOLE_HEIGHT;
    uint32_t stride = (board->console.words_per_line != 0U)
                          ? board->console.words_per_line
                          : XL1200_CONSOLE_WORDS_PER_LINE;
    if (w > 2048U) {
        w = 2048U;
    }
    if (h > 1024U) {
        h = 1024U;
    }
    bool bow_mode = (board->console.video_ctrl & UINT32_C(1)) == 0U;

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return IVORY_ERR_IO;
    }
    if (fprintf(fp, "P4\n%u %u\n", w, h) < 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }

    size_t row_bytes_len = (size_t)((w + 7U) / 8U);
    uint8_t *row_bytes = (uint8_t *)malloc(row_bytes_len);
    if (!row_bytes) {
        fclose(fp);
        return IVORY_ERR_OOM;
    }

    for (uint32_t y = 0U; y < h; y++) {
        memset(row_bytes, 0, row_bytes_len);
        size_t row_base = (size_t)y * (size_t)stride;
        for (uint32_t x = 0U; x < w; x++) {
            size_t word_idx = row_base + (size_t)(x >> 5);
            uint32_t bits = (word_idx < (size_t)mem->vram_words)
                                ? (uint32_t)mem->vram[word_idx].q.pointer
                                : 0U;
            bool px_on = ((bits >> (x & 31U)) & 1U) != 0U;
            bool is_black = bow_mode ? px_on : !px_on;
            if (is_black) {
                row_bytes[x >> 3] |= (uint8_t)(0x80U >> (x & 7U));
            }
        }
        if (fwrite(row_bytes, 1U, row_bytes_len, fp) != row_bytes_len) {
            free(row_bytes);
            fclose(fp);
            return IVORY_ERR_IO;
        }
    }

    free(row_bytes);
    if (fclose(fp) != 0) {
        return IVORY_ERR_IO;
    }
    if (verbose) {
        printf("  dumped PBM   = %s (%ux%u, stride=%u words/line, bow=%u)\n",
               path, w, h, stride, bow_mode ? 1U : 0U);
    }
    return IVORY_OK;
}

IvoryStatus debug_ctl_dump_panel_ppm(const char *path, Xl1200Console *con,
                                     const IvoryMem *mem, bool verbose) {
    if (!path || !con || !mem) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t full_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
    uint32_t full_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    if (full_w > 2048U) {
        full_w = 2048U;
    }
    if (full_h > 1024U) {
        full_h = 1024U;
    }
    uint32_t w = full_w;
    uint32_t h = full_h;
    if (con->overscan_trim) {
        uint32_t vx = (con->view_w != 0U) ? con->view_x : XL1200_OVERSCAN_TRIM_X;
        uint32_t vy = (con->view_h != 0U) ? con->view_y : XL1200_OVERSCAN_TRIM_Y;
        uint32_t vw = (con->view_w != 0U) ? con->view_w : XL1200_OVERSCAN_TRIM_W;
        uint32_t vh = (con->view_h != 0U) ? con->view_h : XL1200_OVERSCAN_TRIM_H;
        if (vx < full_w && vy < full_h) {
            if (vx + vw > full_w) {
                vw = full_w - vx;
            }
            if (vy + vh > full_h) {
                vh = full_h - vy;
            }
            if (vw > 0U && vh > 0U) {
                w = vw;
                h = vh;
            }
        }
    }
    uint32_t total_h = con->status_bar_enabled ? (h + XL1200_STATUS_BAR_HEIGHT) : h;

    size_t pixel_count = (size_t)w * (size_t)total_h;
    uint32_t *argb = (uint32_t *)malloc(pixel_count * sizeof(uint32_t));
    if (!argb) {
        return IVORY_ERR_OOM;
    }

    sdl_console_compose_frame(con, mem, argb, w, total_h);

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(argb);
        return IVORY_ERR_IO;
    }
    if (fprintf(fp, "P6\n%u %u\n255\n", w, total_h) < 0) {
        fclose(fp);
        free(argb);
        return IVORY_ERR_IO;
    }

    size_t row_rgb_len = (size_t)w * 3U;
    uint8_t *row_rgb = (uint8_t *)malloc(row_rgb_len);
    if (!row_rgb) {
        fclose(fp);
        free(argb);
        return IVORY_ERR_OOM;
    }

    for (uint32_t y = 0U; y < total_h; y++) {
        const uint32_t *src = argb + (size_t)y * (size_t)w;
        for (uint32_t x = 0U; x < w; x++) {
            uint32_t px = src[x];
            row_rgb[(size_t)x * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
            row_rgb[(size_t)x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
            row_rgb[(size_t)x * 3U + 2U] = (uint8_t)(px & 0xFFU);
        }
        if (fwrite(row_rgb, 1U, row_rgb_len, fp) != row_rgb_len) {
            free(row_rgb);
            fclose(fp);
            free(argb);
            return IVORY_ERR_IO;
        }
    }

    free(row_rgb);
    free(argb);
    if (fclose(fp) != 0) {
        return IVORY_ERR_IO;
    }
    if (verbose) {
        printf("  dumped panel = %s (%ux%u, status_bar=%u)\n",
               path, w, total_h, con->status_bar_enabled ? 1U : 0U);
    }
    return IVORY_OK;
}

/* ========================================================================== *
 * Socket & Parsing Helpers                                                   *
 * ========================================================================== */

static bool ep_sink_write(void *ctx, const char *buf, size_t len) {
    return emu_ipc_write_all((EmuEndpoint *)ctx, buf, len);
}

static bool send_all(const DebugCtlSink *sink, const char *buf, size_t len) {
    if (!sink || !sink->write) {
        return true;
    }
    return sink->write(sink->ctx, buf, len);
}

bool send_fmt(const DebugCtlSink *sink, const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return false;
    }
    size_t len = (size_t)n;
    if (len >= sizeof(buf)) {
        len = sizeof(buf) - 1U;
    }
    return send_all(sink, buf, len);
}

static char *trim_ws(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[--len] = '\0';
    }
    return s;
}

bool parse_u64_base(const char *s, int base, uint64_t *out) {
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, base);
    if (errno != 0 || !end || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool parse_i64_base(const char *s, int base, int64_t *out) {
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, base);
    if (errno != 0 || !end || *end != '\0') {
        return false;
    }
    *out = (int64_t)v;
    return true;
}

bool parse_hex_vma(const char *s, uint32_t *out) {
    uint64_t v = 0U;
    if (!parse_u64_base(s, 16, &v) || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

void format_mw_compact(uint64_t words, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if ((words % UINT64_C(1048576)) == 0U) {
        snprintf(out, cap, "%" PRIu64, words / UINT64_C(1048576));
    } else {
        snprintf(out, cap, "%.1f", (double)words / 1048576.0);
    }
}

void format_mem_banks_compact(const IvoryMem *mem, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    out[0] = '\0';
    if (!mem) {
        return;
    }
    static const char *const k_names[IVORY_MERLIN_NUM_MEM_BANKS] = {
        "Main", "Mem0", "Mem1", "Mem2"
    };
    size_t pos = 0U;
    for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
        uint32_t base_pma = 0U;
        uint32_t words = 0U;
        if (!ivory_mem_bank_info(mem, bi, &base_pma, &words)) {
            continue;
        }
        char mw_buf[24];
        format_mw_compact((uint64_t)words, mw_buf, sizeof(mw_buf));
        int n = snprintf(out + pos, cap - pos, "%s%s@0x%08X:%.20sMW",
                         (pos > 0U) ? "," : "", k_names[bi], base_pma, mw_buf);
        if (n <= 0 || (size_t)n >= cap - pos) {
            break;
        }
        pos += (size_t)n;
    }
}

const IvoryCoreApi *srv_core_api(const DebugCtlServer *srv) {
    return (srv && srv->core) ? srv->core->api : NULL;
}

bool find_vme_color_display(const IvoryCoreApi *api, const VmeBus *vme,
                                   uint32_t *out_slot, VmeDisplayInfo *out_info) {
    if (!api || !vme || !api->vme_bus_get_display_info) {
        return false;
    }
    for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
        VmeDisplayInfo info;
        memset(&info, 0, sizeof(info));
        if (api->vme_bus_get_display_info(vme, s, 0U, &info)) {
            if (out_slot) {
                *out_slot = s;
            }
            if (out_info) {
                *out_info = info;
            }
            return true;
        }
    }
    return false;
}

static bool send_state_reply(const DebugCtlSink *sink, const char *cmd, const DebugCtlServer *srv,
                             const IvoryCpu *cpu, const MerlinBoard *board,
                             const IvoryMem *mem) {
    size_t vram_nonzero = 0U;
    size_t vram_nonbg = 0U;
    uint64_t vram_hash = 0U;
    debug_ctl_compute_vram_metrics(board, mem, &vram_nonzero, &vram_nonbg, &vram_hash);
    char ram_mw_buf[24];
    char banks_buf[160];
    format_mw_compact(ivory_mem_total_words(mem), ram_mw_buf, sizeof(ram_mw_buf));
    format_mem_banks_compact(mem, banks_buf, sizeof(banks_buf));
    VmeDisplayInfo cdinfo;
    memset(&cdinfo, 0, sizeof(cdinfo));
    bool has_color = find_vme_color_display(srv_core_api(srv), board->vme, NULL, &cdinfo);
    uint64_t idle_cnt = srv ? srv->idle_yield_count : UINT64_C(0);
    if (mem && mem->watch_hit) {
        return send_fmt(sink,
                        "OK %s paused=%s halted=%s instr=%" PRIu64 " cycles=%" PRIu64
                        " pc=%s:0x%08X fp=0x%08X lp=0x%08X sp=0x%08X leds=0x%08X"
                        " scsi_act=%" PRIu64 " last_trap=0o%04o vram_nonzero=%zu vram_nonbg=%zu"
                        " vram_hash=0x%016" PRIX64 " video_ctrl=0x%08X"
                        " watch_hit=true watch_idx=%u watch_vma=0x%08X watch_pma=0x%08X"
                        " watch_old=0x%010" PRIX64 " watch_new=0x%010" PRIX64 " powered_off=%s"
                        " ram_mw=%s ram_banks=%s"
                        " pv_idle_yield_us=%u idle_yield_count=%" PRIu64
                        " color_active=%s color_size=%ux%u color_bpp=%u\n",
                        cmd,
                        (srv && srv->paused) ? "true" : "false",
                        cpu->halted ? "true" : "false",
                        cpu->instr_count,
                        cpu->cycle_count,
                        pc_phase_str(cpu->pc),
                        (uint32_t)cpu->pc.q.pointer,
                        (uint32_t)cpu->fp.q.pointer,
                        (uint32_t)cpu->lp.q.pointer,
                        (uint32_t)cpu->sp.q.pointer,
                        board->leds,
                        board->scsi.activity_count,
                        (unsigned)cpu->last_trap,
                        vram_nonzero,
                        vram_nonbg,
                        vram_hash,
                        board->console.video_ctrl,
                        mem->watch_hit_idx,
                        mem->watch_hit_vma,
                        mem->watch_hit_pma,
                        mem->watch_hit_old.raw,
                        mem->watch_hit_new.raw,
                        (srv && srv->powered_off) ? "true" : "false",
                        ram_mw_buf,
                        banks_buf[0] ? banks_buf : "none",
                        board->pv_idle_yield_us,
                        idle_cnt,
                        (has_color && cdinfo.active) ? "true" : "false",
                        has_color ? cdinfo.width : 0U,
                        has_color ? cdinfo.height : 0U,
                        has_color ? cdinfo.bpp : 0U);
    }
    return send_fmt(sink,
                    "OK %s paused=%s halted=%s instr=%" PRIu64 " cycles=%" PRIu64
                    " pc=%s:0x%08X fp=0x%08X lp=0x%08X sp=0x%08X leds=0x%08X"
                    " scsi_act=%" PRIu64 " last_trap=0o%04o vram_nonzero=%zu vram_nonbg=%zu"
                    " vram_hash=0x%016" PRIX64 " video_ctrl=0x%08X powered_off=%s"
                    " ram_mw=%s ram_banks=%s"
                    " pv_idle_yield_us=%u idle_yield_count=%" PRIu64
                    " color_active=%s color_size=%ux%u color_bpp=%u\n",
                    cmd,
                    (srv && srv->paused) ? "true" : "false",
                    cpu->halted ? "true" : "false",
                    cpu->instr_count,
                    cpu->cycle_count,
                    pc_phase_str(cpu->pc),
                    (uint32_t)cpu->pc.q.pointer,
                    (uint32_t)cpu->fp.q.pointer,
                    (uint32_t)cpu->lp.q.pointer,
                    (uint32_t)cpu->sp.q.pointer,
                    board->leds,
                    board->scsi.activity_count,
                    (unsigned)cpu->last_trap,
                    vram_nonzero,
                    vram_nonbg,
                    vram_hash,
                    board->console.video_ctrl,
                    (srv && srv->powered_off) ? "true" : "false",
                    ram_mw_buf,
                    banks_buf[0] ? banks_buf : "none",
                    board->pv_idle_yield_us,
                    idle_cnt,
                    (has_color && cdinfo.active) ? "true" : "false",
                    has_color ? cdinfo.width : 0U,
                    has_color ? cdinfo.height : 0U,
                    has_color ? cdinfo.bpp : 0U);
}

static void record_new_kbd_packets(DebugCtlServer *srv, uint64_t instr_count,
                                   const Xl1200Console *con, uint16_t old_tail) {
    if (!srv || !srv->ckpts || !con) {
        return;
    }
    uint16_t t = old_tail;
    while (t != con->kbd_tail) {
        ivory_ckpt_record_key(srv->ckpts, instr_count, con->kbd_queue[t]);
        t = (uint16_t)((t + 1U) & (XL1200_KBD_QUEUE_CAP - 1U));
    }
}

static uint64_t debug_ctl_now_mono_ns(void);

static IvoryStatus run_key_edge_steps(const IvoryCoreApi *api, IvoryCpu *cpu,
                                      MerlinBoard *board, IvoryMem *mem,
                                      DebugCtlServer *srv, bool sdl_opened) {
    uint64_t remaining = DEBUG_CTL_KEY_EDGE_STEPS;
    uint64_t last_present_ns = sdl_opened ? debug_ctl_now_mono_ns() : 0U;
    IvoryStatus st = IVORY_OK;
    while (remaining > 0U && !cpu->halted && !board->console.quit_requested) {
        uint64_t step_cap = (srv && srv->realtime_clock)
                                ? DEBUG_CTL_RT_SLICE_STEPS
                                : DEBUG_CTL_SLICE_STEPS;
        uint64_t slice = (remaining < step_cap) ? remaining : step_cap;
        uint64_t before = cpu->instr_count;
        st = api->ivory_cpu_run(cpu, slice, 0U, false);
        if (board->pv_idle_yield_us > 0U) {
            board->pv_idle_yield_us = 0U;
            if (srv) {
                srv->idle_yield_count++;
            }
        }
        uint64_t delta = cpu->instr_count - before;
        remaining = (delta >= remaining) ? 0U : (remaining - delta);
        if (srv && srv->ckpts) {
            (void)ivory_ckpt_maybe_auto(srv->ckpts, cpu, mem, board, api);
        }
        if (srv && srv->realtime_clock && !cpu->halted) {
            debug_ctl_pump_realtime_clock(srv, cpu, board, api);
        }
        if (sdl_opened) {
            sdl_console_poll_events(&board->console);
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = srv ? srv->paused : false;
            uint64_t now_ns = debug_ctl_now_mono_ns();
            if (now_ns - last_present_ns >= DEBUG_CTL_SDL_PRESENT_NS) {
                sdl_console_present(&board->console, mem);
                last_present_ns = now_ns;
            }
        }
        if (st != IVORY_OK || (mem && mem->watch_hit)) {
            break;
        }
    }
    return st;
}

/* ========================================================================== *
 * Server Lifecycle, Real-Time Clock Pumping & Breakpoints                    *
 * ========================================================================== */

static uint64_t debug_ctl_now_mono_ns(void) {
    return emu_mono_ns();
}

void debug_ctl_clock_reset_anchor(DebugCtlServer *srv) {
    if (!srv) {
        return;
    }
    srv->rt_last_ns = debug_ctl_now_mono_ns();
    srv->rt_rem_ns = 0U;
    srv->rt_pending_us = 0U;
}

void debug_ctl_set_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu, bool enabled) {
    if (srv) {
        srv->realtime_clock = enabled;
        debug_ctl_clock_reset_anchor(srv);
    }
    if (cpu) {
        cpu->external_clock = enabled;
    }
}

void debug_ctl_pump_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu,
                                   MerlinBoard *board, const IvoryCoreApi *api) {
    if (!srv || !srv->realtime_clock || !cpu || cpu->halted || !api || !api->merlin_tick) {
        return;
    }
    uint64_t now_ns = debug_ctl_now_mono_ns();
    if (srv->rt_last_ns == 0U) {
        srv->rt_last_ns = now_ns;
        return;
    }
    uint64_t delta_ns = (now_ns > srv->rt_last_ns) ? (now_ns - srv->rt_last_ns) : 0U;
    srv->rt_last_ns = now_ns;

    uint64_t total_ns = srv->rt_rem_ns + delta_ns;
    uint64_t elapsed_us = total_ns / UINT64_C(1000);
    srv->rt_rem_ns = total_ns % UINT64_C(1000);
    if (elapsed_us > DEBUG_CTL_RT_MAX_POLL_US) {
        elapsed_us = DEBUG_CTL_RT_MAX_POLL_US;
    }

    srv->rt_pending_us += elapsed_us;
    if (srv->rt_pending_us > DEBUG_CTL_RT_MAX_POLL_US) {
        srv->rt_pending_us = DEBUG_CTL_RT_MAX_POLL_US;
    }

    uint64_t deliver_us = srv->rt_pending_us;
    if (cpu->cr.bits.trap_mode != IVORY_TRAP_MODE_EMULATOR &&
        deliver_us > DEBUG_CTL_RT_NON_EMU_CAP_US) {
        deliver_us = DEBUG_CTL_RT_NON_EMU_CAP_US;
    }
    if (deliver_us > 0U) {
        if (srv->ckpts != NULL && (srv->ckpts->count > 0U || srv->ckpts->auto_interval > 0U)) {
            ivory_ckpt_record_timer_tick(srv->ckpts, cpu->instr_count, (uint32_t)deliver_us);
        }
        api->merlin_tick(board, cpu, deliver_us);
        srv->rt_pending_us -= deliver_us;
    }
}

void debug_ctl_init(DebugCtlServer *srv) {
    if (!srv) {
        return;
    }
    memset(srv, 0, sizeof(*srv));
    emu_ipc_local_server_init(&srv->local_listener);
    emu_ipc_tcp_listener_init(&srv->tcp_listener);
    srv->mouse_capture_mode = true;
    srv->overscan_trim = true;
    srv->idle_yield_enabled = true;
    for (size_t i = 0U; i < DEBUG_CTL_MAX_CLIENTS; i++) {
        emu_ipc_endpoint_init(&srv->clients[i].ep);
    }
}

IvoryStatus debug_ctl_open(DebugCtlServer *srv, const char *sock_path) {
    if (!srv || !sock_path || sock_path[0] == '\0') {
        return IVORY_ERR_INVALID_ARG;
    }
    if (strlen(sock_path) >= DEBUG_CTL_PATH_CAP) {
        return IVORY_ERR_INVALID_ARG;
    }

    IvoryCoreLoader *saved_core = srv->core;
    IvoryCheckpointStore *saved_ckpts = srv->ckpts;
    void *saved_serial_host = srv->serial_host;
    void *saved_audio_host = srv->audio_host;
    void *saved_pv_rpc_host = srv->pv_rpc_host;
    char saved_scsi_base[WD33C93_MAX_TARGETS][512];
    char saved_scsi_ovl[WD33C93_MAX_TARGETS][512];
    memcpy(saved_scsi_base, srv->scsi_base_paths, sizeof(saved_scsi_base));
    memcpy(saved_scsi_ovl, srv->scsi_overlay_paths, sizeof(saved_scsi_ovl));
    bool saved_rt = srv->realtime_clock;
    bool saved_mouse_cap = srv->mouse_capture_mode;
    bool saved_overscan = srv->overscan_trim;
    bool saved_idle_en = srv->idle_yield_enabled;
    bool saved_mlocked = srv->state_mlocked;
    uint64_t saved_idle_cnt = srv->idle_yield_count;
    uint64_t saved_idle_us = srv->idle_yield_us;
    const char *saved_rom_path = srv->boot_rom_path;
    const char *saved_rom_hi_path = srv->boot_rom_hi_path;
    bool saved_paused = srv->paused;
    bool saved_powered_off = srv->powered_off;
    const char *saved_kernel_path = srv->boot_kernel_path;
    uint32_t saved_entry_vma = srv->boot_entry_vma;
    Xl1200VideoRec saved_video_rec = srv->video_rec;
    EmuTcpListener saved_tcp = srv->tcp_listener;
    char saved_tcp_spec[DEBUG_CTL_PATH_CAP];
    memcpy(saved_tcp_spec, srv->tcp_listen_spec, sizeof(saved_tcp_spec));

    memset(&srv->video_rec, 0, sizeof(srv->video_rec));
    emu_ipc_tcp_listener_init(&srv->tcp_listener);
    srv->tcp_listen_spec[0] = '\0';
    debug_ctl_close(srv);
    debug_ctl_init(srv);

    srv->core = saved_core;
    srv->ckpts = saved_ckpts;
    srv->serial_host = saved_serial_host;
    srv->audio_host = saved_audio_host;
    srv->pv_rpc_host = saved_pv_rpc_host;
    memcpy(srv->scsi_base_paths, saved_scsi_base, sizeof(srv->scsi_base_paths));
    memcpy(srv->scsi_overlay_paths, saved_scsi_ovl, sizeof(srv->scsi_overlay_paths));
    srv->realtime_clock = saved_rt;
    srv->mouse_capture_mode = saved_mouse_cap;
    srv->overscan_trim = saved_overscan;
    srv->idle_yield_enabled = saved_idle_en;
    srv->state_mlocked = saved_mlocked;
    srv->idle_yield_count = saved_idle_cnt;
    srv->idle_yield_us = saved_idle_us;
    srv->boot_rom_path = saved_rom_path;
    srv->boot_rom_hi_path = saved_rom_hi_path;
    srv->paused = saved_paused;
    srv->powered_off = saved_powered_off;
    srv->boot_kernel_path = saved_kernel_path;
    srv->boot_entry_vma = saved_entry_vma;
    srv->video_rec = saved_video_rec;
    srv->tcp_listener = saved_tcp;
    memcpy(srv->tcp_listen_spec, saved_tcp_spec, sizeof(srv->tcp_listen_spec));
    if (saved_rt) {
        debug_ctl_clock_reset_anchor(srv);
    }

    char err_buf[256];
    err_buf[0] = '\0';
    if (!emu_ipc_local_server_open(&srv->local_listener, sock_path, err_buf, sizeof(err_buf))) {
        srv->active = srv->tcp_listener.active;
        return IVORY_ERR_IO;
    }

    snprintf(srv->sock_path, sizeof(srv->sock_path), "%s", srv->local_listener.path);
    srv->active = true;
    return IVORY_OK;
}

IvoryStatus debug_ctl_open_tcp(DebugCtlServer *srv, const char *addr_port,
                               char *err_buf, size_t err_cap) {
    if (!srv || !addr_port || addr_port[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "invalid TCP listen address");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    if (!emu_ipc_tcp_listener_open(&srv->tcp_listener, addr_port, err_buf, err_cap)) {
        return IVORY_ERR_IO;
    }
    snprintf(srv->tcp_listen_spec, sizeof(srv->tcp_listen_spec), "%s", addr_port);
    srv->active = true;
    return IVORY_OK;
}

uint16_t debug_ctl_tcp_port(const DebugCtlServer *srv) {
    if (!srv) {
        return 0U;
    }
    return emu_ipc_bound_port(&srv->tcp_listener);
}

void debug_ctl_close(DebugCtlServer *srv) {
    if (!srv) {
        return;
    }
    if (srv->video_rec.active) {
        video_rec_stop(&srv->video_rec, NULL, NULL);
    }
    for (size_t i = 0U; i < DEBUG_CTL_MAX_CLIENTS; i++) {
        emu_ipc_endpoint_close(&srv->clients[i].ep);
        srv->clients[i].rx_len = 0U;
    }
    emu_ipc_local_server_close(&srv->local_listener);
    emu_ipc_tcp_listener_close(&srv->tcp_listener);
    srv->sock_path[0] = '\0';
    srv->tcp_listen_spec[0] = '\0';
    srv->active = false;
}

static void debug_ctl_rebind_audio(DebugCtlServer *srv, MerlinBoard *board, const IvoryCpu *cpu) {
    if (!srv || !srv->audio_host) {
        return;
    }
    Xl1200Audio *audio = (Xl1200Audio *)srv->audio_host;
    if (cpu) {
        sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
    }
    if (board) {
        Xl1200AudioCallback acb;
        sdl_audio_fill_callback(audio, &acb);
        merlin_set_audio_callback(board, &acb);
    }
    sdl_audio_set_silenced(audio, srv->paused || srv->powered_off ||
                                  (cpu != NULL && cpu->halted));
}

static IvoryStatus reload_ifep_path(const char *label, const char *path, const char *hi_path,
                                    IvoryMem *mem, uint32_t *out_entry_vma, bool *have_entry,
                                    char *err_buf, size_t err_cap) {
    IfepImage img;
    IvoryStatus st = ifep_load_rom_files(path, hi_path, &img);
    if (st != IVORY_OK) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to load %s '%s' (%s)",
                     label, path, debug_ctl_status_name(st));
        }
        return st;
    }
    st = ifep_install(&img, mem);
    uint32_t entry = img.entry_vma;
    ifep_free(&img);
    if (st != IVORY_OK) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to install %s '%s' (%s)",
                     label, path, debug_ctl_status_name(st));
        }
        return st;
    }
    if (!*have_entry) {
        *out_entry_vma = entry;
        *have_entry = true;
    }
    return IVORY_OK;
}

IvoryStatus debug_ctl_power_reset(DebugCtlServer *srv, IvoryCpu *cpu,
                                  MerlinBoard *board, bool unpause,
                                  char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (!srv || !srv->core || !srv->core->api) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "core not loaded");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    if (!cpu || !cpu->mem || !board) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "no memory or board");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    const IvoryCoreApi *api = srv->core->api;
    IvoryMem *m = cpu->mem;
    vram_metrics_cache_invalidate();

    if (srv->ckpts) {
        ivory_ckpt_record_reset(srv->ckpts, cpu->instr_count);
    }
    if (api->ivory_mem_reset) {
        api->ivory_mem_reset(m);
    } else {
        if (m->ram && m->ram_words > 0U) {
            memset(m->ram, 0, (size_t)m->ram_words * sizeof(IvoryWord));
        }
        if (m->vram && m->vram_words > 0U) {
            memset(m->vram, 0, (size_t)m->vram_words * sizeof(IvoryWord));
        }
        if (m->io_sram) {
            memset(m->io_sram, 0, (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
        }
        api->ivory_mem_invalidate_map_cache(m);
    }
    if (srv->ckpts && srv->ckpts->count > 0U) {
        if (m->banks != NULL) {
            for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
                const IvoryMemBank *b = &m->banks->bank[bi];
                if (b->word_count > 0U && b->dirty_bitmap != NULL && b->dirty_bm_words > 0U) {
                    uint32_t pages = (b->word_count + IVORY_SNAP_PAGE_WORDS - 1U) /
                                     IVORY_SNAP_PAGE_WORDS;
                    uint32_t full_words = pages >> 6;
                    uint32_t rem_bits = pages & 63U;
                    if (full_words > b->dirty_bm_words) {
                        full_words = b->dirty_bm_words;
                        rem_bits = 0U;
                    }
                    if (full_words > 0U) {
                        memset(b->dirty_bitmap, 0xFF, (size_t)full_words * sizeof(uint64_t));
                    }
                    if (rem_bits > 0U && full_words < b->dirty_bm_words) {
                        b->dirty_bitmap[full_words] |= ((UINT64_C(1) << rem_bits) - UINT64_C(1));
                    }
                }
            }
            if (m->ram_dirty_bitmap != NULL &&
                m->ram_dirty_bitmap != m->banks->bank[0].dirty_bitmap &&
                m->ram_words > 0U) {
                api->ivory_mem_mark_ram_dirty(m, 0U, m->ram_words);
            }
        } else if (m->ram_words > 0U) {
            api->ivory_mem_mark_ram_dirty(m, 0U, m->ram_words);
        }
    }
    api->merlin_reset(board);
    merlin_sync_eco_from_mem(board, m);
    if (srv->serial_host != NULL && api->console_hw_set_serial_callbacks != NULL) {
        Xl1200SerialCallbacks scb;
        serial_host_fill_callbacks((Xl1200SerialHost *)srv->serial_host, &scb);
        api->console_hw_set_serial_callbacks(&board->console, &scb);
    }
    api->ivory_boot_comm_init_xl1200(m);

    uint32_t reset_vma = 0U;
    bool have_entry = false;
    if (srv->boot_rom_path != NULL) {
        IvoryStatus st = reload_ifep_path("ROM", srv->boot_rom_path, srv->boot_rom_hi_path, m,
                                          &reset_vma, &have_entry, err_buf, err_cap);
        if (st != IVORY_OK) {
            return st;
        }
    }
    if (srv->boot_kernel_path != NULL) {
        IvoryStatus st = reload_ifep_path("kernel", srv->boot_kernel_path, NULL, m,
                                          &reset_vma, &have_entry, err_buf, err_cap);
        if (st != IVORY_OK) {
            return st;
        }
    }
    if (!have_entry) {
        reset_vma = (srv->boot_entry_vma != 0U)
                        ? srv->boot_entry_vma
                        : (IVORY_BOOT_COMM_AREA_VMA + 0100U);
    }

    api->ivory_cpu_reset(cpu, reset_vma);
    srv->break_hit = false;
    srv->powered_off = false;
    sdl_console_set_powered_off(&board->console, false);
    if (unpause) {
        srv->paused = false;
    }
    cpu->external_clock = srv->realtime_clock;
    debug_ctl_clock_reset_anchor(srv);
    if (srv->video_rec.active) {
        srv->video_rec.has_last_us = false;
    }
    board->console.cpu_halted = false;
    board->console.cpu_paused = srv->paused;
    debug_ctl_rebind_audio(srv, board, cpu);
    __atomic_store_n(&board->console.vram_dirty, true, __ATOMIC_RELEASE);
    return IVORY_OK;
}

bool debug_ctl_has_breakpoint(const DebugCtlServer *srv, uint32_t vma) {
    if (!srv) {
        return false;
    }
    for (size_t i = 0U; i < srv->num_breakpoints; i++) {
        if (srv->breakpoints[i] == vma) {
            return true;
        }
    }
    return false;
}

static bool debug_ctl_add_breakpoint(DebugCtlServer *srv, uint32_t vma) {
    if (debug_ctl_has_breakpoint(srv, vma)) {
        return true;
    }
    if (srv->num_breakpoints >= DEBUG_CTL_MAX_BREAKPOINTS) {
        return false;
    }
    srv->breakpoints[srv->num_breakpoints++] = vma;
    return true;
}

static bool debug_ctl_del_breakpoint(DebugCtlServer *srv, uint32_t vma) {
    for (size_t i = 0U; i < srv->num_breakpoints; i++) {
        if (srv->breakpoints[i] == vma) {
            for (size_t j = i + 1U; j < srv->num_breakpoints; j++) {
                srv->breakpoints[j - 1U] = srv->breakpoints[j];
            }
            srv->num_breakpoints--;
            return true;
        }
    }
    return false;
}

/* ========================================================================== *
 * Command Dispatcher                                                         *
 * ========================================================================== */

static bool debug_ctl_exec_line(DebugCtlServer *srv, const DebugCtlSink *sink, char *raw_line,
                                IvoryCpu *cpu, MerlinBoard *board,
                                IvoryMem *mem, bool sdl_opened, bool batch_mode) {
    const IvoryCoreApi *api = srv_core_api(srv);
    char *line = trim_ws(raw_line);
    if (line[0] == '\0' || line[0] == '#') {
        if (batch_mode) {
            return true;
        }
        return send_fmt(sink, "OK noop\n");
    }

    char *sp = line;
    while (*sp != '\0' && !isspace((unsigned char)*sp)) {
        sp++;
    }
    char *rest = sp;
    if (*sp != '\0') {
        *sp = '\0';
        rest = sp + 1;
        while (*rest != '\0' && (*rest == ' ' || *rest == '\t')) {
            rest++;
        }
    }

    if (strcmp(line, "help") == 0) {
        static const char help_body[] =
            "  state | status              - show paused/halted/PC/FP/LP/SP/LEDs/SCSI/VRAM/watch\n"
            "  pause | cont | resume       - pause or resume live CPU execution\n"
            "  step [N]                    - execute N instructions (default 1) then pause\n"
            "  wait-vram <max> [chunk]     - run up to <max> steps until VRAM hash changes\n"
            "  break <hex> | del <hex> | clear | list - manage up to 8 VMA breakpoints\n"
            "  watch pma|vma <hex> | list | clear [idx] - manage up to 4 write watchpoints\n"
            "  trace on | off              - toggle instruction trace\n"
            "  clock [realtime|deterministic] - query or switch timer pacing mode\n"
            "  idle-yield [on|off|status]  - query or toggle hardware-only idle yield\n"
            "  keymap [status|list|set <name>] - query, list, or switch host keyboard mapping\n"
            "  audio [on|off|mute|unmute|volume <0..100>|test [ms]|status] - console beeper audio\n"
            "  regs                        - dump full Ivory CPU register state\n"
            "  bt [max_frames]             - non-destructive stack frame backtrace\n"
            "  bt-sym [max_frames]         - symbolic Genera control-stack backtrace\n"
            "  disasm [--lisp] [vma] [N]   - disassemble Ivory instructions (compact or S-expr)\n"
            "  inspect <hex_vma>           - decode tagged word, symbol/string/function info\n"
            "  trap-info                   - decode active trap mode, vector, handler, microstate\n"
            "  sample [N]                  - run N steps (default 20000) and show top-16 hot PCs\n"
            "  sample-sym [S] [K] [file]   - symbolic sampler (S samples x K steps, optional .folded)\n"
            "  mem <hex_vma> [count]       - peek virtual memory (stack cache + Zone31 + PHT)\n"
            "  pma <hex_pma> [count]       - peek physical memory (RAM/PROM/VRAM/IO SRAM)\n"
            "  hw                          - dump Merlin-II LEDs, IRQs, PIT/timers, Ethernet, console, SCSI, VME\n"
            "  vme-list                    - list registered Merlin-II VMEbus slots, heads, and IRQ masks\n"
            "  ft status|regs|disasm|spad|bit|step|hazards - inspect/step FrameThrower ASQ\n"
            "  pv-status | pv-mouse <sid> <x> <y> [btn] [whl] - inspect IVPV/IVFB/RPC or inject abs mouse\n"
            "  rpc-ping | rpc-eval <pkg> <form> | rpc-compile-load <path> | rpc-last - Host->Guest PV RPC\n"
            "  nmi | reset | power-reset   - assert Ivory NMI (0o5101), VMEbus warm reset, or cold power reset\n"
            "  ckpt [take [lbl]|list|config|purge|pin|unpin|del|clear] - dirty-page COW checkpoints\n"
            "  rewind [id|-N] | goto <instr> - time-travel restore / deterministic input replay\n"
            "  save <path> | load <path>   - persistent versioned sparse .snap save/load\n"
            "  reload [path]               - hot-reload libivory_core live\n"
            "  type <text> | key <name> | keydown <name> | keyup <name> | mouse <dx> <dy> [btn] | serial-rx <ch> <hex>\n"
            "  record start <path> [fps] [audio|no-audio|color|bw] | stop | status - record YUV4MPEG2 (.y4m) video\n"
            "  dump <path.pbm> | dump-panel <path.ppm> - dump VRAM or composite LED panel\n"
            "  color-dump [head] <path.ppm> - dump VME color display framebuffer head (0..3) to P6 PPM\n"
            "  bug-report [path.zip]       - save single-archive beta bug report (.zip)\n"
            "  quit                        - cleanly stop emulator and close server\n";
        if (!send_all(sink, help_body, sizeof(help_body) - 1U)) {
            return false;
        }
        return send_fmt(sink, "OK help\n");
    }

    if (strcmp(line, "state") == 0 || strcmp(line, "status") == 0) {
        return send_state_reply(sink, line, srv, cpu, board, mem);
    }

    if (strcmp(line, "pause") == 0) {
        if (!cpu->halted) {
            srv->paused = true;
            board->console.cpu_paused = true;
        } else {
            srv->paused = false;
            board->console.cpu_halted = true;
            board->console.cpu_paused = false;
        }
        if (srv->audio_host) {
            sdl_audio_set_silenced((Xl1200Audio *)srv->audio_host,
                                   srv->paused || srv->powered_off || cpu->halted);
        }
        return send_state_reply(sink, "pause", srv, cpu, board, mem);
    }

    if (strcmp(line, "cont") == 0 || strcmp(line, "resume") == 0) {
        if (srv->powered_off) {
            return send_fmt(sink, "ERR cont machine is powered off (use power-on)\n");
        }
        if (cpu->halted) {
            return send_fmt(sink, "ERR cont cpu is halted\n");
        }
        if (api && mem) {
            api->ivory_mem_watch_clear_hit(mem);
        }
        srv->paused = false;
        srv->break_hit = false;
        board->console.cpu_paused = false;
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        if (srv->audio_host) {
            sdl_audio_set_silenced((Xl1200Audio *)srv->audio_host, false);
        }
        return send_state_reply(sink, "cont", srv, cpu, board, mem);
    }

    if (strcmp(line, "step") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR step core not loaded\n");
        }
        if (cpu->halted) {
            return send_fmt(sink, "ERR step cpu is halted\n");
        }
        uint64_t n = 1U;
        if (batch_mode) {
            if (!parse_u64_base(rest, 0, &n) || n == 0U) {
                return send_fmt(sink, "ERR step invalid count '%s'\n", rest);
            }
            uint64_t executed = 0U;
            IvoryStatus st = debug_ctl_run_budget(cpu, board, mem, srv, n,
                                                  0U, false, sdl_opened, &executed);
            if ((int)st < 0) {
                return send_fmt(sink, "ERR step status=%d (%s) executed=%" PRIu64 " pc=%s:0x%08X\n",
                                (int)st, debug_ctl_status_name(st), executed,
                                pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
            }
            return send_state_reply(sink, "step", srv, cpu, board, mem);
        }

        if (*rest != '\0' && (!parse_u64_base(rest, 0, &n) || n == 0U)) {
            return send_fmt(sink, "ERR step invalid count '%s'\n", rest);
        }
        if (mem) {
            api->ivory_mem_watch_clear_hit(mem);
        }
        uint64_t executed = 0U;
        IvoryStatus st = IVORY_OK;
        srv->break_hit = false;

        bool can_fast_run = (n > 1U) && (srv->num_breakpoints == 0U) &&
                            (!mem || mem->num_watchpoints == 0U);
        if (can_fast_run) {
            uint64_t remaining = n;
            while (remaining > 0U && !cpu->halted && !board->console.quit_requested) {
                uint64_t slice = (remaining < DEBUG_CTL_SLICE_STEPS) ? remaining : DEBUG_CTL_SLICE_STEPS;
                if (srv->ckpts && srv->ckpts->auto_interval > 0U &&
                    srv->ckpts->next_auto_instr > cpu->instr_count) {
                    uint64_t until_ckpt = srv->ckpts->next_auto_instr - cpu->instr_count;
                    if (until_ckpt < slice) {
                        slice = until_ckpt;
                    }
                }
                uint64_t before = cpu->instr_count;
                st = api->ivory_cpu_run(cpu, slice, 0U, false);
                if (board->pv_idle_yield_us > 0U) {
                    board->pv_idle_yield_us = 0U;
                    srv->idle_yield_count++;
                }
                uint64_t delta = cpu->instr_count - before;
                executed += delta;
                remaining = (delta >= remaining) ? 0U : (remaining - delta);
                if (srv->ckpts) {
                    (void)ivory_ckpt_maybe_auto(srv->ckpts, cpu, mem, board, api);
                }
                if (st != IVORY_OK || delta == 0U) {
                    break;
                }
            }
        } else {
            while (executed < n && !cpu->halted && !board->console.quit_requested) {
                uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
                if (executed > 0U && srv->num_breakpoints > 0U &&
                    debug_ctl_has_breakpoint(srv, cur_pc)) {
                    srv->break_hit = true;
                    srv->break_hit_vma = cur_pc;
                    break;
                }
                st = api->ivory_cpu_step(cpu);
                executed++;
                if (st != IVORY_OK && st != IVORY_TRAP_TAKEN) {
                    break;
                }
                if (mem && mem->watch_hit) {
                    break;
                }
            }
            if (srv->ckpts) {
                (void)ivory_ckpt_maybe_auto(srv->ckpts, cpu, mem, board, api);
            }
        }
        srv->paused = !cpu->halted;
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = !cpu->halted;
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        if ((int)st < 0) {
            return send_fmt(sink, "ERR step status=%d (%s) executed=%" PRIu64 " pc=%s:0x%08X\n",
                            (int)st, debug_ctl_status_name(st), executed,
                            pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
        }
        return send_state_reply(sink, "step", srv, cpu, board, mem);
    }

    if (strcmp(line, "wait-vram") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR wait-vram core not loaded\n");
        }
        char arg1[64] = {0};
        char arg2[64] = {0};
        int ntok = sscanf(rest, "%63s %63s", arg1, arg2);
        uint64_t max_steps = 0U;
        uint64_t chunk = DEBUG_CTL_SLICE_STEPS;
        if (ntok < 1 || !parse_u64_base(arg1, 0, &max_steps) || max_steps == 0U) {
            return send_fmt(sink, "ERR wait-vram invalid max_steps '%s'\n", rest);
        }
        if (ntok >= 2 && (!parse_u64_base(arg2, 0, &chunk) || chunk == 0U)) {
            return send_fmt(sink, "ERR wait-vram invalid chunk '%s'\n", arg2);
        }

        uint64_t initial_hash = 0U;
        debug_ctl_compute_vram_metrics(board, mem, NULL, NULL, &initial_hash);

        uint64_t total = 0U;
        bool changed = false;
        uint64_t cur_hash = initial_hash;
        IvoryStatus st = IVORY_OK;

        while (total < max_steps && !cpu->halted && !board->console.quit_requested) {
            uint64_t slice = (max_steps - total < chunk) ? (max_steps - total) : chunk;
            uint64_t exec = 0U;
            st = debug_ctl_run_budget(cpu, board, mem, srv, slice,
                                      0U, false, sdl_opened, &exec);
            total += exec;

            debug_ctl_compute_vram_metrics(board, mem, NULL, NULL, &cur_hash);
            if (cur_hash != initial_hash) {
                changed = true;
                break;
            }
            if (st != IVORY_OK || exec == 0U) {
                break;
            }
        }

        if ((int)st < 0) {
            return send_fmt(sink, "ERR wait-vram status=%d (%s) steps=%" PRIu64 " pc=%s:0x%08X\n",
                            (int)st, debug_ctl_status_name(st), total,
                            pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
        }

        size_t vram_nonzero = 0U;
        size_t vram_nonbg = 0U;
        debug_ctl_compute_vram_metrics(board, mem, &vram_nonzero, &vram_nonbg, &cur_hash);
        return send_fmt(sink,
                        "OK wait-vram changed=%s steps=%" PRIu64 " instr=%" PRIu64
                        " pc=%s:0x%08X leds=0x%08X vram_nonzero=%zu vram_nonbg=%zu"
                        " vram_hash=0x%016" PRIX64 " video_ctrl=0x%08X halted=%s\n",
                        changed ? "true" : "false",
                        total,
                        cpu->instr_count,
                        pc_phase_str(cpu->pc),
                        (uint32_t)cpu->pc.q.pointer,
                        board->leds,
                        vram_nonzero,
                        vram_nonbg,
                        cur_hash,
                        board->console.video_ctrl,
                        cpu->halted ? "true" : "false");
    }

    if (strcmp(line, "break") == 0) {
        char tok1[64] = {0};
        char tok2[64] = {0};
        int ntok = sscanf(rest, "%63s %63s", tok1, tok2);
        if (ntok < 1 || strcmp(tok1, "list") == 0) {
            for (size_t i = 0U; i < srv->num_breakpoints; i++) {
                if (!send_fmt(sink, "  bp[%zu] = 0x%08X\n", i, srv->breakpoints[i])) {
                    return false;
                }
            }
            return send_fmt(sink, "OK break count=%zu\n", srv->num_breakpoints);
        }
        if (strcmp(tok1, "clear") == 0) {
            srv->num_breakpoints = 0U;
            srv->break_hit = false;
            return send_fmt(sink, "OK break cleared\n");
        }
        if (strcmp(tok1, "del") == 0) {
            uint32_t vma = 0U;
            if (ntok < 2 || !parse_hex_vma(tok2, &vma)) {
                return send_fmt(sink, "ERR break del invalid vma '%s'\n", tok2);
            }
            if (!debug_ctl_del_breakpoint(srv, vma)) {
                return send_fmt(sink, "ERR break not found 0x%08X\n", vma);
            }
            return send_fmt(sink, "OK break del=0x%08X count=%zu\n", vma, srv->num_breakpoints);
        }
        uint32_t vma = 0U;
        if (!parse_hex_vma(tok1, &vma)) {
            return send_fmt(sink, "ERR break invalid vma '%s'\n", tok1);
        }
        if (!debug_ctl_add_breakpoint(srv, vma)) {
            return send_fmt(sink, "ERR break table full (max %u)\n", DEBUG_CTL_MAX_BREAKPOINTS);
        }
        return send_fmt(sink, "OK break vma=0x%08X count=%zu\n", vma, srv->num_breakpoints);
    }

    if (strcmp(line, "trace") == 0) {
        if (strcmp(rest, "on") == 0) {
            cpu->trace_enabled = true;
            return send_fmt(sink, "OK trace enabled=true\n");
        }
        if (strcmp(rest, "off") == 0) {
            cpu->trace_enabled = false;
            return send_fmt(sink, "OK trace enabled=false\n");
        }
        return send_fmt(sink, "ERR trace expected 'on' or 'off'\n");
    }

    if (strcmp(line, "regs") == 0) {
        return handle_cmd_regs(sink, cpu);
    }

    if (strcmp(line, "bt") == 0) {
        return handle_cmd_bt(sink, api, cpu, rest);
    }

    if (strcmp(line, "bt-sym") == 0) {
        return handle_cmd_bt_sym(sink, api, cpu, rest);
    }

    if (strcmp(line, "disasm") == 0) {
        return handle_cmd_disasm(sink, api, cpu, rest);
    }

    if (strcmp(line, "inspect") == 0) {
        return handle_cmd_inspect(sink, api, cpu, rest);
    }

    if (strcmp(line, "trap-info") == 0) {
        return handle_cmd_trap_info(sink, api, cpu);
    }

    if (strcmp(line, "sample") == 0) {
        return handle_cmd_sample(sink, srv, cpu, board, mem, sdl_opened, rest);
    }

    if (strcmp(line, "sample-sym") == 0) {
        return handle_cmd_sample_sym(sink, srv, cpu, board, mem, sdl_opened, rest);
    }

    if (strcmp(line, "mem") == 0) {
        return handle_cmd_mem(sink, api, cpu, rest);
    }

    if (strcmp(line, "pma") == 0) {
        return handle_cmd_pma(sink, api, mem, rest);
    }

    if (strcmp(line, "clock") == 0) {
        if (*rest == '\0') {
            return send_fmt(sink, "OK clock mode=%s\n",
                            srv->realtime_clock ? "realtime" : "deterministic");
        }
        if (strcmp(rest, "realtime") == 0) {
            debug_ctl_set_realtime_clock(srv, cpu, true);
            return send_fmt(sink, "OK clock mode=realtime\n");
        }
        if (strcmp(rest, "deterministic") == 0) {
            debug_ctl_set_realtime_clock(srv, cpu, false);
            return send_fmt(sink, "OK clock mode=deterministic\n");
        }
        return send_fmt(sink, "ERR clock expected 'realtime' or 'deterministic'\n");
    }

    if (strcmp(line, "idle-yield") == 0) {
        if (*rest == '\0' || strcmp(rest, "status") == 0) {
            return send_fmt(sink, "OK idle-yield enabled=%s count=%" PRIu64 " us=%" PRIu64 "\n",
                            srv->idle_yield_enabled ? "on" : "off",
                            srv->idle_yield_count, srv->idle_yield_us);
        }
        if (strcmp(rest, "on") == 0) {
            srv->idle_yield_enabled = true;
            return send_fmt(sink, "OK idle-yield enabled=on count=%" PRIu64 " us=%" PRIu64 "\n",
                            srv->idle_yield_count, srv->idle_yield_us);
        }
        if (strcmp(rest, "off") == 0) {
            srv->idle_yield_enabled = false;
            return send_fmt(sink, "OK idle-yield enabled=off count=%" PRIu64 " us=%" PRIu64 "\n",
                            srv->idle_yield_count, srv->idle_yield_us);
        }
        return send_fmt(sink, "ERR idle-yield expected 'on', 'off', or 'status'\n");
    }

    if (strcmp(line, "hw") == 0) {
        return handle_cmd_hw(sink, srv, api, cpu, board, mem);
    }

    if (strcmp(line, "vme-list") == 0) {
        return handle_cmd_vme_list(sink, api, board);
    }

    if (strcmp(line, "watch") == 0) {
        return handle_cmd_watch(sink, api, mem, rest);
    }

    if (strcmp(line, "ckpt") == 0) {
        return handle_cmd_ckpt(sink, srv, cpu, board, mem, rest);
    }

    if (strcmp(line, "rewind") == 0) {
        if (!srv->ckpts || srv->ckpts->count == 0U) {
            return send_fmt(sink, "ERR rewind no checkpoints available\n");
        }
        uint32_t target_id = 0U;
        if (*rest == '\0') {
            target_id = srv->ckpts->items[srv->ckpts->count - 1U]->id;
        } else if (rest[0] == '-') {
            uint64_t rel = 0U;
            if (!parse_u64_base(rest + 1, 10, &rel) || rel == 0U || rel > srv->ckpts->count) {
                return send_fmt(sink, "ERR rewind invalid relative offset '%s' (count=%u)\n",
                                rest, srv->ckpts->count);
            }
            target_id = srv->ckpts->items[srv->ckpts->count - (uint32_t)rel]->id;
        } else {
            uint64_t id_val = 0U;
            if (!parse_u64_base(rest, 0, &id_val) || id_val > UINT32_MAX) {
                return send_fmt(sink, "ERR rewind invalid id '%s'\n", rest);
            }
            target_id = (uint32_t)id_val;
        }
        IvoryStatus st = ivory_ckpt_restore(srv->ckpts, target_id, cpu, mem, board, api);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR rewind id=%u status=%d (%s)\n",
                            target_id, (int)st, debug_ctl_status_name(st));
        }
        vram_metrics_cache_invalidate();
        ivory_ckpt_truncate_log_after(srv->ckpts, cpu->instr_count);
        if (api && mem) {
            api->ivory_mem_watch_clear_hit(mem);
        }
        srv->paused = !cpu->halted;
        srv->break_hit = false;
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        if (srv->video_rec.active) {
            srv->video_rec.has_last_us = false;
        }
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = srv->paused;
        debug_ctl_rebind_audio(srv, board, cpu);
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        return send_fmt(sink, "OK rewind id=%u instr=%" PRIu64 " pc=%s:0x%08X halted=%s\n",
                        target_id, cpu->instr_count,
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer,
                        cpu->halted ? "true" : "false");
    }

    if (strcmp(line, "goto") == 0) {
        if (!api || !srv->ckpts) {
            return send_fmt(sink, "ERR goto core/checkpoints not ready\n");
        }
        uint64_t target_instr = 0U;
        if (*rest == '\0' || !parse_u64_base(rest, 0, &target_instr)) {
            return send_fmt(sink, "ERR goto invalid target instr '%s'\n", rest);
        }
        const IvoryCheckpoint *ck = ivory_ckpt_find_nearest(srv->ckpts, target_instr);
        if (!ck) {
            return send_fmt(sink, "ERR goto no checkpoint <= %" PRIu64 "\n", target_instr);
        }
        uint32_t ck_id = ck->id;
        IvoryStatus st = ivory_ckpt_restore(srv->ckpts, ck_id, cpu, mem, board, api);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR goto restore ckpt=%u status=%d (%s)\n",
                            ck_id, (int)st, debug_ctl_status_name(st));
        }
        vram_metrics_cache_invalidate();
        if (mem) {
            api->ivory_mem_watch_clear_hit(mem);
        }
        size_t cursor = 0U;
        while (cursor < srv->ckpts->input_count &&
               srv->ckpts->input_log[cursor].instr_count < cpu->instr_count) {
            cursor++;
        }
        uint32_t replayed = 0U;
        const char *stopped = "target";
        uint64_t executed = 0U;
        while (cpu->instr_count < target_instr && !cpu->halted && !board->console.quit_requested) {
            replayed += ivory_ckpt_replay_events_at(srv->ckpts, cpu->instr_count, &cursor,
                                                    cpu, board, api);
            uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
            if (executed > 0U && srv->num_breakpoints > 0U &&
                debug_ctl_has_breakpoint(srv, cur_pc)) {
                srv->break_hit = true;
                srv->break_hit_vma = cur_pc;
                stopped = "breakpoint";
                break;
            }
            st = api->ivory_cpu_step(cpu);
            executed++;
            if (mem && mem->watch_hit) {
                stopped = "watchpoint";
                break;
            }
            if ((int)st < 0) {
                stopped = "error";
                break;
            }
            if (cpu->halted || st == IVORY_HALTED) {
                stopped = "halted";
                break;
            }
        }
        srv->paused = !cpu->halted;
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        if (srv->video_rec.active) {
            srv->video_rec.has_last_us = false;
        }
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = srv->paused;
        debug_ctl_rebind_audio(srv, board, cpu);
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        if ((int)st < 0) {
            return send_fmt(sink, "ERR goto status=%d (%s) instr=%" PRIu64 " pc=%s:0x%08X\n",
                            (int)st, debug_ctl_status_name(st), cpu->instr_count,
                            pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
        }
        return send_fmt(sink,
                        "OK goto instr=%" PRIu64 " target=%" PRIu64 " ckpt=%u replayed=%u stopped=%s pc=%s:0x%08X\n",
                        cpu->instr_count, target_instr, ck_id, replayed, stopped,
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
    }

    if (strcmp(line, "save") == 0) {
        if (*rest == '\0') {
            return send_fmt(sink, "ERR save requires a path\n");
        }
        IvoryStatus st = ivory_snap_save_file(rest, cpu, mem, board, srv->ckpts, api);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR save path=%s status=%d (%s)\n",
                            rest, (int)st, debug_ctl_status_name(st));
        }
        return send_fmt(sink, "OK save path=%s instr=%" PRIu64 "\n", rest, cpu->instr_count);
    }

    if (strcmp(line, "load") == 0) {
        if (*rest == '\0') {
            return send_fmt(sink, "ERR load requires a path\n");
        }
        IvoryStatus st = ivory_snap_load_file(rest, cpu, mem, board, srv->ckpts, api);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR load path=%s status=%d (%s)\n",
                            rest, (int)st, debug_ctl_status_name(st));
        }
        vram_metrics_cache_invalidate();
        if (api && mem) {
            api->ivory_mem_watch_clear_hit(mem);
        }
        srv->paused = !cpu->halted;
        srv->break_hit = false;
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        if (srv->video_rec.active) {
            srv->video_rec.has_last_us = false;
        }
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = srv->paused;
        debug_ctl_rebind_audio(srv, board, cpu);
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        return send_fmt(sink, "OK load path=%s instr=%" PRIu64 " pc=%s:0x%08X\n",
                        rest, cpu->instr_count,
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
    }

    if (strcmp(line, "reload") == 0) {
        if (!srv->core) {
            return send_fmt(sink, "ERR reload core loader not configured\n");
        }
        char err_buf[256] = {0};
        IvoryStatus st = ivory_core_loader_reload_checked(srv->core, (*rest != '\0') ? rest : NULL,
                                                          board, err_buf, sizeof(err_buf));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR reload %s\n",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        }
        if (srv->core->api && srv->core->api->vme_bus_rebind_ops && board && board->vme) {
            srv->core->api->vme_bus_rebind_ops(board->vme);
        }
        if (srv->pv_rpc_host != NULL && srv->core->api && srv->core->api->vme_ivpv_set_callbacks && board) {
            IvpvHostCallbacks pvcb;
            pv_rpc_host_fill_ivpv_callbacks((PvRpcHost *)srv->pv_rpc_host, &pvcb);
            srv->core->api->vme_ivpv_set_callbacks(board, &pvcb);
        }
        const char *bid = (srv->core->api && srv->core->api->build_id)
                              ? srv->core->api->build_id
                              : "unknown";
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        return send_fmt(sink, "OK reload gen=%u reloads=%u build=\"%s\" path=%s\n",
                        srv->core->generation, srv->core->reload_count, bid,
                        srv->core->source_path);
    }

    if (strcmp(line, "nmi") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR nmi core not loaded\n");
        }
        if (srv->ckpts) {
            ivory_ckpt_record_nmi(srv->ckpts, cpu->instr_count);
        }
        IvoryStatus st = ivory_host_assert_nmi(api, cpu, board, false);
        board->console.cpu_halted = cpu->halted;
        if (!cpu->halted) {
            srv->break_hit = false;
            board->console.cpu_paused = srv->paused;
        } else {
            board->console.cpu_paused = false;
        }
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        return send_fmt(sink, "OK nmi pc=%s:0x%08X halted=%s status=%d (%s)\n",
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer,
                        cpu->halted ? "true" : "false",
                        (int)st, debug_ctl_status_name(st));
    }

    if (strcmp(line, "reset") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR reset core not loaded\n");
        }
        if (srv->ckpts) {
            ivory_ckpt_record_reset(srv->ckpts, cpu->instr_count);
        }
        api->merlin_warm_reset(board);
        if (srv->pv_rpc_host != NULL) {
            pv_rpc_host_reset((PvRpcHost *)srv->pv_rpc_host);
            if (api->vme_ivpv_set_callbacks != NULL) {
                IvpvHostCallbacks pvcb;
                pv_rpc_host_fill_ivpv_callbacks((PvRpcHost *)srv->pv_rpc_host, &pvcb);
                api->vme_ivpv_set_callbacks(board, &pvcb);
            }
        }
        if (srv->serial_host != NULL && api->console_hw_set_serial_callbacks != NULL) {
            Xl1200SerialCallbacks scb;
            serial_host_fill_callbacks((Xl1200SerialHost *)srv->serial_host, &scb);
            api->console_hw_set_serial_callbacks(&board->console, &scb);
        }
        vram_metrics_cache_invalidate();
        (void)api->ivory_cpu_assert_init(cpu);
        srv->break_hit = false;
        cpu->external_clock = srv->realtime_clock;
        debug_ctl_clock_reset_anchor(srv);
        if (srv->video_rec.active) {
            srv->video_rec.has_last_us = false;
        }
        board->console.cpu_halted = false;
        board->console.cpu_paused = srv->paused;
        debug_ctl_rebind_audio(srv, board, cpu);
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        return send_fmt(sink, "OK reset pc=%s:0x%08X halted=false\n",
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
    }

    if (strcmp(line, "power-reset") == 0 || strcmp(line, "power-on") == 0) {
        /* power-on: power-reset + run (the GUI Power On button over IPC) */
        bool power_on = (strcmp(line, "power-on") == 0);
        char err_buf[256];
        memset(err_buf, 0, sizeof(err_buf));
        IvoryStatus pst = debug_ctl_power_reset(srv, cpu, board, power_on, err_buf, sizeof(err_buf));
        if (pst != IVORY_OK) {
            return send_fmt(sink, "ERR %s %s\n", power_on ? "power-on" : "power-reset",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(pst));
        }
        if (sdl_opened) {
            sdl_console_present(&board->console, mem);
        }
        return send_fmt(sink, "OK %s pc=%s:0x%08X halted=false\n",
                        power_on ? "power-on" : "power-reset",
                        pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer);
    }

    if (strcmp(line, "keydown") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR keydown core not loaded\n");
        }
        uint16_t old_tail = board->console.kbd_tail;
        if (*rest == '\0' || !api->console_hw_push_named_key(&board->console, rest, true, false)) {
            return send_fmt(sink, "ERR keydown unknown '%s'\n", rest);
        }
        board->dma_service_pending |= 0x01U;
        record_new_kbd_packets(srv, cpu->instr_count, &board->console, old_tail);
        return send_fmt(sink, "OK keydown name=%s\n", rest);
    }

    if (strcmp(line, "keyup") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR keyup core not loaded\n");
        }
        uint16_t old_tail = board->console.kbd_tail;
        if (*rest == '\0' || !api->console_hw_push_named_key(&board->console, rest, false, true)) {
            return send_fmt(sink, "ERR keyup unknown '%s'\n", rest);
        }
        board->dma_service_pending |= 0x01U;
        record_new_kbd_packets(srv, cpu->instr_count, &board->console, old_tail);
        return send_fmt(sink, "OK keyup name=%s\n", rest);
    }

    if (strcmp(line, "key") == 0 || strcmp(line, "keys") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR key core not loaded\n");
        }
        if (cpu->halted) {
            return send_fmt(sink, "ERR key cpu is halted\n");
        }
        if (srv->paused) {
            return send_fmt(sink, "ERR key emulator is paused\n");
        }
        uint16_t old_tail = board->console.kbd_tail;
        if (*rest == '\0' || !api->console_hw_push_named_key(&board->console, rest, true, false)) {
            return send_fmt(sink, "ERR key unknown '%s'\n", rest);
        }
        board->dma_service_pending |= 0x01U;
        record_new_kbd_packets(srv, cpu->instr_count, &board->console, old_tail);
        IvoryStatus st = run_key_edge_steps(api, cpu, board, mem, srv, sdl_opened);
        if ((int)st < 0) {
            return send_fmt(sink, "ERR key status=%d (%s)\n", (int)st, debug_ctl_status_name(st));
        }
        old_tail = board->console.kbd_tail;
        (void)api->console_hw_push_named_key(&board->console, rest, false, true);
        board->dma_service_pending |= 0x01U;
        record_new_kbd_packets(srv, cpu->instr_count, &board->console, old_tail);
        st = run_key_edge_steps(api, cpu, board, mem, srv, sdl_opened);
        if ((int)st < 0) {
            return send_fmt(sink, "ERR key status=%d (%s)\n", (int)st, debug_ctl_status_name(st));
        }
        return send_state_reply(sink, "key", srv, cpu, board, mem);
    }

    if (strcmp(line, "type") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR type core not loaded\n");
        }
        if (cpu->halted) {
            return send_fmt(sink, "ERR type cpu is halted\n");
        }
        if (srv->paused) {
            return send_fmt(sink, "ERR type emulator is paused\n");
        }
        size_t sent = 0U;
        for (const char *p = rest; *p != '\0'; p++) {
            int ch = (unsigned char)*p;
            if (*p == '\\' && p[1] != '\0') {
                p++;
                switch (*p) {
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'b':  ch = '\b'; break;
                case 'e':  ch = 0x1B; break;
                case '\\': ch = '\\'; break;
                default:   ch = (unsigned char)*p; break;
                }
            }
            uint16_t old_tail = board->console.kbd_tail;
            if (!api->console_hw_push_ascii(&board->console, ch)) {
                return send_fmt(sink, "ERR type unsupported char 0x%02X\n", (unsigned)ch);
            }
            board->dma_service_pending |= 0x01U;
            record_new_kbd_packets(srv, cpu->instr_count, &board->console, old_tail);
            sent++;
            IvoryStatus st = run_key_edge_steps(api, cpu, board, mem, srv, sdl_opened);
            if ((int)st < 0) {
                return send_fmt(sink, "ERR type status=%d (%s) sent=%zu\n",
                                (int)st, debug_ctl_status_name(st), sent);
            }
        }
        return send_fmt(sink, "OK type chars=%zu instr=%" PRIu64 " pc=%s:0x%08X\n",
                        sent, cpu->instr_count, pc_phase_str(cpu->pc),
                        (uint32_t)cpu->pc.q.pointer);
    }

    if (strcmp(line, "mouse") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR mouse core not loaded\n");
        }
        char sdx[32] = {0};
        char sdy[32] = {0};
        char sbtn[32] = {0};
        int64_t dx = 0;
        int64_t dy = 0;
        uint64_t btn = board->console.mouse_buttons;
        int ntok = sscanf(rest, "%31s %31s %31s", sdx, sdy, sbtn);
        if (ntok < 2 || !parse_i64_base(sdx, 0, &dx) || !parse_i64_base(sdy, 0, &dy) ||
            (ntok >= 3 && (!parse_u64_base(sbtn, 0, &btn) || btn > 0xFFU))) {
            return send_fmt(sink, "ERR mouse invalid args '%s'\n", rest);
        }
        if (srv->ckpts) {
            ivory_ckpt_record_mouse(srv->ckpts, cpu->instr_count,
                                    (int32_t)dx, (int32_t)dy, (uint8_t)btn);
        }
        api->console_hw_push_mouse(&board->console, (int32_t)dx, (int32_t)dy, (uint8_t)btn);
        board->dma_service_pending |= 0x01U;
        return send_fmt(sink, "OK mouse dx=%" PRId64 " dy=%" PRId64 " buttons=0x%02X\n",
                        dx, dy, (unsigned)btn);
    }

    if (strcmp(line, "record") == 0) {
        char sub[32] = {0};
        char arg1[512] = {0};
        char arg2[32] = {0};
        char arg3[32] = {0};
        int ntok = sscanf(rest, "%31s %511s %31s %31s", sub, arg1, arg2, arg3);
        if (ntok < 1 || strcmp(sub, "status") == 0) {
            return send_fmt(sink, "OK record active=%s fps=%u frames=%" PRIu64 " path=%s wav=%s\n",
                            srv->video_rec.active ? "true" : "false",
                            srv->video_rec.fps,
                            srv->video_rec.frames_written,
                            (srv->video_rec.path[0] != '\0') ? srv->video_rec.path : "-",
                            (srv->video_rec.wav_path[0] != '\0') ? srv->video_rec.wav_path : "-");
        }
        if (strcmp(sub, "start") == 0) {
            if (ntok < 2 || arg1[0] == '\0') {
                return send_fmt(sink, "ERR record start requires <path> [fps] [audio|no-audio]\n");
            }
            uint64_t fps = 15U;
            if (ntok >= 3) {
                if (strcmp(arg2, "audio") == 0) {
                    srv->video_rec.record_audio = true;
                } else if (strcmp(arg2, "no-audio") == 0) {
                    srv->video_rec.record_audio = false;
                } else if (strcmp(arg2, "color") == 0) {
                    srv->video_rec.target_head = 1U;
                } else if (strcmp(arg2, "bw") == 0) {
                    srv->video_rec.target_head = 0U;
                } else if (!parse_u64_base(arg2, 0, &fps) || fps == 0U || fps > 60U) {
                    return send_fmt(sink, "ERR record start invalid fps '%s' (expected 1..60)\n", arg2);
                }
            }
            if (ntok >= 4) {
                if (strcmp(arg3, "audio") == 0) {
                    srv->video_rec.record_audio = true;
                } else if (strcmp(arg3, "no-audio") == 0) {
                    srv->video_rec.record_audio = false;
                } else if (strcmp(arg3, "color") == 0) {
                    srv->video_rec.target_head = 1U;
                } else if (strcmp(arg3, "bw") == 0) {
                    srv->video_rec.target_head = 0U;
                }
            }
            if (srv->audio_host != NULL && srv->video_rec.audio_host == NULL) {
                srv->video_rec.audio_host = srv->audio_host;
            }
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = cpu->halted ? false : srv->paused;
            IvoryStatus st = video_rec_start(&srv->video_rec, arg1, (uint32_t)fps,
                                             &board->console, mem, cpu->microsecond_clock);
            if (st != IVORY_OK) {
                return send_fmt(sink, "ERR record start path=%s status=%d (%s)\n",
                                arg1, (int)st, debug_ctl_status_name(st));
            }
            return send_fmt(sink, "OK record start path=%s fps=%u size=%ux%u frames=%" PRIu64 " wav=%s\n",
                            srv->video_rec.path, srv->video_rec.fps,
                            srv->video_rec.width, srv->video_rec.height,
                            srv->video_rec.frames_written,
                            (srv->video_rec.wav_path[0] != '\0') ? srv->video_rec.wav_path : "-");
        }
        if (strcmp(sub, "stop") == 0) {
            if (!srv->video_rec.active) {
                return send_fmt(sink, "OK record stop active=false frames=%" PRIu64 "\n",
                                srv->video_rec.frames_written);
            }
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = cpu->halted ? false : srv->paused;
            video_rec_stop(&srv->video_rec, &board->console, mem);
            return send_fmt(sink, "OK record stop path=%s frames=%" PRIu64 " wav=%s\n",
                            (srv->video_rec.path[0] != '\0') ? srv->video_rec.path : "-",
                            srv->video_rec.frames_written,
                            (srv->video_rec.wav_path[0] != '\0') ? srv->video_rec.wav_path : "-");
        }
        return send_fmt(sink, "ERR record expected start|stop|status\n");
    }

    if (strcmp(line, "serial-rx") == 0) {
        if (!api) {
            return send_fmt(sink, "ERR serial-rx core not loaded\n");
        }
        char sch[32] = {0};
        char sbyte[32] = {0};
        uint64_t ch = 0U;
        uint64_t bval = 0U;
        if (sscanf(rest, "%31s %31s", sch, sbyte) != 2 ||
            !parse_u64_base(sch, 0, &ch) || ch > 1U ||
            !parse_u64_base(sbyte, 16, &bval) || bval > 0xFFU) {
            return send_fmt(sink, "ERR serial-rx invalid args '%s'\n", rest);
        }
        if (srv->ckpts) {
            ivory_ckpt_record_serial_rx(srv->ckpts, cpu->instr_count, (uint8_t)ch, (uint8_t)bval);
        }
        (void)api->console_hw_push_serial_rx(&board->console, (uint8_t)ch, (uint8_t)bval);
        board->dma_service_pending |= 0x01U;
        return send_fmt(sink, "OK serial-rx ch=%u byte=0x%02X\n", (unsigned)ch, (unsigned)bval);
    }

    if (strcmp(line, "dump") == 0) {
        if (*rest == '\0') {
            return send_fmt(sink, "ERR dump requires a path\n");
        }
        IvoryStatus st = debug_ctl_dump_vram_pbm(rest, board, mem, false);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR dump path=%s status=%d (%s)\n",
                            rest, (int)st, debug_ctl_status_name(st));
        }
        uint64_t vram_hash = 0U;
        debug_ctl_compute_vram_metrics(board, mem, NULL, NULL, &vram_hash);
        return send_fmt(sink, "OK dump path=%s vram_hash=0x%016" PRIX64 "\n", rest, vram_hash);
    }

    if (strcmp(line, "dump-panel") == 0) {
        if (*rest == '\0') {
            return send_fmt(sink, "ERR dump-panel requires a path\n");
        }
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = cpu->halted ? false : srv->paused;
        IvoryStatus st = debug_ctl_dump_panel_ppm(rest, &board->console, mem, false);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR dump-panel path=%s status=%d (%s)\n",
                            rest, (int)st, debug_ctl_status_name(st));
        }
        uint64_t vram_hash = 0U;
        debug_ctl_compute_vram_metrics(board, mem, NULL, NULL, &vram_hash);
        return send_fmt(sink, "OK dump-panel path=%s vram_hash=0x%016" PRIX64 "\n", rest, vram_hash);
    }

    if (strcmp(line, "color-dump") == 0) {
        return handle_cmd_color_dump(sink, api, board, rest);
    }

    if (strcmp(line, "pv-status") == 0) {
        return handle_cmd_pv_status(sink, srv, api, board);
    }

    if (strcmp(line, "pv-mouse") == 0) {
        if (!api || !api->vme_ivpv_push_mouse_abs) {
            return send_fmt(sink, "ERR pv-mouse core API unavailable\n");
        }
        char s_sid[16] = {0}, s_x[16] = {0}, s_y[16] = {0}, s_btn[16] = {0}, s_whl[16] = {0};
        int n = sscanf(rest, "%15s %15s %15s %15s %15s", s_sid, s_x, s_y, s_btn, s_whl);
        uint64_t sid = 0U, x = 0U, y = 0U, btn = 0U;
        int64_t whl = 0;
        if (n < 3 || !parse_u64_base(s_sid, 0, &sid) || sid > 4U ||
            !parse_u64_base(s_x, 0, &x) || x > 4095U ||
            !parse_u64_base(s_y, 0, &y) || y > 4095U ||
            (n >= 4 && (!parse_u64_base(s_btn, 0, &btn) || btn > 7U)) ||
            (n >= 5 && (!parse_i64_base(s_whl, 0, &whl) || whl < -127 || whl > 127))) {
            return send_fmt(sink, "ERR pv-mouse usage: pv-mouse <screen 0..4> <x> <y> [btn 0..7] [wheel]\n");
        }
        api->vme_ivpv_push_mouse_abs(board, (uint8_t)sid, (uint16_t)x, (uint16_t)y,
                                     true, (uint8_t)btn, (int8_t)whl);
        return send_fmt(sink, "OK pv-mouse screen=%u x=%u y=%u btn=%u wheel=%d\n",
                        (unsigned)sid, (unsigned)x, (unsigned)y, (unsigned)btn, (int)whl);
    }

    if (strcmp(line, "rpc-last") == 0) {
        if (!g_last_rpc_reply.valid) {
            return send_fmt(sink, "OK rpc-last valid=false\n");
        }
        return send_fmt(sink, "OK rpc-last call_id=%u status=%u len=%u %s\n",
                        g_last_rpc_reply.call_id, g_last_rpc_reply.status,
                        g_last_rpc_reply.payload_len, g_last_rpc_reply.summary);
    }

    if (strcmp(line, "rpc-ping") == 0) {
        if (!srv->pv_rpc_host) {
            return send_fmt(sink, "ERR rpc-ping IVPV host RPC engine not active\n");
        }
        uint32_t cid = pv_rpc_host_call_guest((PvRpcHost *)srv->pv_rpc_host,
                                              PV_RPC_MOD_GUEST_CONTROL, PV_GPROC_PING,
                                              NULL, 0U, debug_ctl_on_rpc_reply, NULL);
        if (cid == 0U) {
            return send_fmt(sink, "ERR rpc-ping guest RPC channel not ready or ring full\n");
        }
        return send_fmt(sink, "OK rpc-ping queued call_id=%u\n", cid);
    }

    if (strcmp(line, "rpc-eval") == 0) {
        if (!srv->pv_rpc_host) {
            return send_fmt(sink, "ERR rpc-eval IVPV host RPC engine not active\n");
        }
        char pkg[128] = "CL-USER";
        const char *form = rest;
        if (*rest == '\0') {
            return send_fmt(sink, "ERR rpc-eval usage: rpc-eval <pkg> <form>\n");
        }
        const char *sp2 = rest;
        while (*sp2 != '\0' && !isspace((unsigned char)*sp2)) {
            sp2++;
        }
        if (*sp2 != '\0' && rest[0] != '(') {
            size_t plen = (size_t)(sp2 - rest);
            if (plen >= sizeof(pkg)) {
                plen = sizeof(pkg) - 1U;
            }
            memcpy(pkg, rest, plen);
            pkg[plen] = '\0';
            while (*sp2 == ' ' || *sp2 == '\t') {
                sp2++;
            }
            form = sp2;
        }
        uint8_t wbuf[4096];
        size_t off = pv_rpc_append_wire_str(wbuf, sizeof(wbuf), 0U, pkg);
        if (off > 0U) {
            off = pv_rpc_append_wire_str(wbuf, sizeof(wbuf), off, form);
        }
        if (off == 0U) {
            return send_fmt(sink, "ERR rpc-eval payload too large\n");
        }
        uint32_t cid = pv_rpc_host_call_guest((PvRpcHost *)srv->pv_rpc_host,
                                              PV_RPC_MOD_GUEST_CONTROL, PV_GPROC_EVAL_STRING,
                                              wbuf, (uint32_t)off, debug_ctl_on_rpc_reply, NULL);
        if (cid == 0U) {
            return send_fmt(sink, "ERR rpc-eval guest RPC channel not ready or ring full\n");
        }
        return send_fmt(sink, "OK rpc-eval queued call_id=%u pkg=%s\n", cid, pkg);
    }

    if (strcmp(line, "rpc-compile-load") == 0) {
        if (!srv->pv_rpc_host) {
            return send_fmt(sink, "ERR rpc-compile-load IVPV host RPC engine not active\n");
        }
        if (*rest == '\0') {
            return send_fmt(sink, "ERR rpc-compile-load requires <host_path>\n");
        }
        uint8_t wbuf[1024];
        size_t off = pv_rpc_append_wire_str(wbuf, sizeof(wbuf), 0U, rest);
        if (off == 0U) {
            return send_fmt(sink, "ERR rpc-compile-load path too long\n");
        }
        uint32_t cid = pv_rpc_host_call_guest((PvRpcHost *)srv->pv_rpc_host,
                                              PV_RPC_MOD_GUEST_CONTROL, PV_GPROC_COMPILE_LOAD_HOST,
                                              wbuf, (uint32_t)off, debug_ctl_on_rpc_reply, NULL);
        if (cid == 0U) {
            return send_fmt(sink, "ERR rpc-compile-load guest RPC channel not ready or ring full\n");
        }
        return send_fmt(sink, "OK rpc-compile-load queued call_id=%u path=%s\n", cid, rest);
    }

    if (strcmp(line, "bug-report") == 0) {
        char out_path[512];
        if (*rest != '\0') {
            snprintf(out_path, sizeof(out_path), "%s", rest);
        } else {
            ivory_bug_report_default_filename(out_path, sizeof(out_path));
        }
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = cpu->halted ? false : srv->paused;
        IvoryBugReportParams brp;
        memset(&brp, 0, sizeof(brp));
        brp.dbg = srv;
        brp.serial_host = (const Xl1200SerialHost *)srv->serial_host;
        brp.ckpts = srv->ckpts;
        brp.cpu = cpu;
        brp.mem = mem;
        brp.board = board;
        brp.api = api;
        brp.include_snapshot = true;
        char err[256] = "";
        IvoryStatus st = ivory_bug_report_save_zip(out_path, &brp, err, sizeof(err));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR bug-report path=%s status=%d (%s)\n",
                            out_path, (int)st, err[0] ? err : debug_ctl_status_name(st));
        }
        return send_fmt(sink, "OK bug-report path=%s\n", out_path);
    }

    if (strcmp(line, "scsi") == 0) {
        return handle_cmd_scsi(sink, srv, board, rest);
    }

    if (strcmp(line, "disk") == 0) {
        return handle_cmd_disk(sink, rest);
    }

    if (strcmp(line, "serial") == 0) {
        return handle_cmd_serial(sink, srv, rest);
    }

    if (strcmp(line, "keymap") == 0) {
        return handle_cmd_keymap(sink, board, rest);
    }

    if (strcmp(line, "audio") == 0) {
        return handle_cmd_audio(sink, srv, board, rest);
    }

    if (strcmp(line, "ft") == 0) {
        return handle_cmd_ft(sink, srv, board, rest);
    }

    if (strcmp(line, "quit") == 0) {
        srv->quit_requested = true;
        board->console.quit_requested = true;
        return send_fmt(sink, "OK quit\n");
    }

    return send_fmt(sink, "ERR unknown command '%s'\n", line);
}

bool debug_ctl_exec(DebugCtlServer *srv, const DebugCtlSink *sink, const char *line,
                    IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                    bool sdl_opened, bool batch_mode) {
    if (!srv || !line || !cpu || !board) {
        return false;
    }
    char buf[4096];
    int w = snprintf(buf, sizeof(buf), "%s", line);
    if (w < 0 || (size_t)w >= sizeof(buf)) {
        return send_fmt(sink, "ERR command line too long\n");
    }
    return debug_ctl_exec_line(srv, sink, buf, cpu, board, mem, sdl_opened, batch_mode);
}

/* ========================================================================== *
 * Non-Blocking Poll & Execution Budget Loop                                  *
 * ========================================================================== */

static void debug_ctl_install_client(DebugCtlServer *srv, EmuEndpoint *ep) {
    for (size_t i = 0U; i < DEBUG_CTL_MAX_CLIENTS; i++) {
        if (!emu_ipc_endpoint_is_open(&srv->clients[i].ep)) {
            srv->clients[i].ep = *ep;
            srv->clients[i].rx_len = 0U;
            return;
        }
    }
    DebugCtlSink busy_sink = { .write = ep_sink_write, .ctx = ep };
    (void)send_fmt(&busy_sink, "ERR server busy (max %u clients)\n", DEBUG_CTL_MAX_CLIENTS);
    emu_ipc_endpoint_close(ep);
}

bool debug_ctl_poll(DebugCtlServer *srv, IvoryCpu *cpu,
                    MerlinBoard *board, IvoryMem *mem,
                    bool sdl_opened) {
    if (!srv || !srv->active) {
        return false;
    }

    bool handled = false;

    /* 1a. Accept pending local IPC clients (AF_UNIX on POSIX / Named Pipe on Win32) */
    if (srv->local_listener.active) {
        for (;;) {
            EmuEndpoint ep;
            int ar = emu_ipc_local_server_accept(&srv->local_listener, &ep);
            if (ar <= 0) {
                break;
            }
            debug_ctl_install_client(srv, &ep);
        }
    }

    /* 1b. Accept pending dual-stack TCP clients */
    if (srv->tcp_listener.active) {
        for (;;) {
            EmuEndpoint ep;
            int ar = emu_ipc_tcp_listener_accept(&srv->tcp_listener, &ep);
            if (ar <= 0) {
                break;
            }
            debug_ctl_install_client(srv, &ep);
        }
    }

    /* 2. Drain non-blocking RX from all connected clients */
    for (size_t i = 0U; i < DEBUG_CTL_MAX_CLIENTS; i++) {
        DebugCtlClient *cl = &srv->clients[i];
        if (!emu_ipc_endpoint_is_open(&cl->ep)) {
            continue;
        }
        DebugCtlSink cl_sink = { .write = ep_sink_write, .ctx = &cl->ep };

        for (;;) {
            if (cl->rx_len >= sizeof(cl->rx_buf) - 1U) {
                cl->rx_len = 0U;
                if (!send_fmt(&cl_sink, "ERR command line too long\n")) {
                    emu_ipc_endpoint_close(&cl->ep);
                }
                break;
            }
            int64_t n = emu_ipc_read_nonblock(&cl->ep, cl->rx_buf + cl->rx_len,
                                              (sizeof(cl->rx_buf) - 1U) - cl->rx_len);
            if (n > 0) {
                cl->rx_len += (size_t)n;
                cl->rx_buf[cl->rx_len] = '\0';

                char *start = cl->rx_buf;
                char *nl = NULL;
                while ((nl = strchr(start, '\n')) != NULL) {
                    *nl = '\0';
                    handled = true;
                    bool ok = debug_ctl_exec_line(srv, &cl_sink, start, cpu, board, mem,
                                                  sdl_opened, false);
                    if (!ok) {
                        emu_ipc_endpoint_close(&cl->ep);
                        cl->rx_len = 0U;
                        break;
                    }
                    start = nl + 1;
                }
                if (!emu_ipc_endpoint_is_open(&cl->ep)) {
                    break;
                }
                size_t rem = (size_t)((cl->rx_buf + cl->rx_len) - start);
                if (rem > 0U && start != cl->rx_buf) {
                    memmove(cl->rx_buf, start, rem);
                }
                cl->rx_len = rem;
                cl->rx_buf[cl->rx_len] = '\0';
                continue;
            }
            if (n == 0) {
                break;
            }
            emu_ipc_endpoint_close(&cl->ep);
            cl->rx_len = 0U;
            break;
        }
    }

    return handled;
}

IvoryStatus debug_ctl_run_budget(IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                                 DebugCtlServer *dbg, uint64_t steps,
                                 uint32_t break_vma, bool has_break,
                                 bool sdl_opened, uint64_t *out_executed) {
    const IvoryCoreApi *api = srv_core_api(dbg);
    if (!api) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint64_t start_instr = cpu->instr_count;
    IvoryStatus st = IVORY_OK;

    bool dbg_active = (dbg != NULL && dbg->active);
    bool realtime = (dbg != NULL && dbg->realtime_clock);
    bool has_auto_ckpt = (dbg != NULL && dbg->ckpts != NULL && dbg->ckpts->auto_interval > 0U);
    bool has_watch = (mem != NULL && mem->num_watchpoints > 0U);
    bool has_video_rec = (dbg != NULL && dbg->video_rec.active);
    bool has_pv_rpc = (dbg != NULL && dbg->pv_rpc_host != NULL);
    bool bounded = (steps > 0U);

    /* Pure fast path when neither SDL, debug server, watchpoints, auto-checkpoints, realtime clock,
     * video recording, nor IVPV host RPC are active */
    if (!sdl_opened && !dbg_active && !has_watch && !has_auto_ckpt && !realtime &&
        !has_video_rec && !has_pv_rpc) {
        uint64_t rem = steps;
        for (;;) {
            uint64_t before = cpu->instr_count;
            st = api->ivory_cpu_run(cpu, rem, break_vma, has_break);
            uint64_t delta = cpu->instr_count - before;
            if (bounded) {
                rem = (delta >= rem) ? 0U : (rem - delta);
            }
            if (board && board->pv_idle_yield_us > 0U) {
                /* Deterministic non-realtime batch mode: clear yield without sleeping */
                board->pv_idle_yield_us = 0U;
                if (dbg) {
                    dbg->idle_yield_count++;
                }
                if (st == IVORY_OK && !cpu->halted && (!bounded || rem > 0U) &&
                    !(has_break && (uint32_t)cpu->pc.q.pointer == break_vma)) {
                    continue;
                }
            }
            break;
        }
        if (out_executed) {
            *out_executed = cpu->instr_count - start_instr;
        }
        return st;
    }

    uint64_t last_present_ns = sdl_opened ? debug_ctl_now_mono_ns() : 0U;
    uint64_t remaining = steps;
    while (!board->console.quit_requested && !(dbg_active && dbg->quit_requested)) {
        if (dbg && dbg->pv_rpc_host != NULL) {
            (void)pv_rpc_host_poll((PvRpcHost *)dbg->pv_rpc_host);
        }
        if (dbg_active) {
            (void)debug_ctl_poll(dbg, cpu, board, mem, sdl_opened);
            /* Reload may have swapped core_loader->api; live 'clock' cmd may toggle realtime */
            api = srv_core_api(dbg);
            realtime = dbg->realtime_clock;
            if (!api) {
                st = IVORY_ERR_INVALID_ARG;
                break;
            }
            if (dbg->quit_requested || board->console.quit_requested) {
                break;
            }
        }

        if (dbg_active && dbg->paused) {
            debug_ctl_clock_reset_anchor(dbg);
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = true;
            if (dbg->audio_host) {
                sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host, true);
            }
            if (sdl_opened) {
                sdl_console_poll_events(&board->console);
                sdl_console_present(&board->console, mem);
            }
            emu_sleep_us(16000U);
            continue;
        }

        if (cpu->halted) {
            st = ((int)cpu->last_status < 0) ? cpu->last_status : IVORY_HALTED;
            break;
        }
        if (mem && mem->watch_hit) {
            if (dbg_active) {
                dbg->paused = true;
                board->console.cpu_paused = true;
            }
            break;
        }
        if (bounded && remaining == 0U) {
            break;
        }

        uint64_t slice = realtime ? DEBUG_CTL_RT_SLICE_STEPS : DEBUG_CTL_SLICE_STEPS;
        if (bounded && remaining < slice) {
            slice = remaining;
        }
        if (dbg && dbg->ckpts && dbg->ckpts->auto_interval > 0U &&
            dbg->ckpts->next_auto_instr > cpu->instr_count) {
            uint64_t until_ckpt = dbg->ckpts->next_auto_instr - cpu->instr_count;
            if (until_ckpt < slice) {
                slice = until_ckpt;
            }
        }

        uint64_t before = cpu->instr_count;
        bool need_step = (dbg_active && dbg->num_breakpoints > 0U) ||
                         (mem != NULL && mem->num_watchpoints > 0U);
        if (need_step) {
            uint64_t done = 0U;
            while (done < slice && !cpu->halted) {
                uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
                if (has_break && cur_pc == break_vma) {
                    break;
                }
                if (dbg_active && dbg->num_breakpoints > 0U &&
                    debug_ctl_has_breakpoint(dbg, cur_pc)) {
                    if (!dbg->break_hit || dbg->break_hit_vma != cur_pc) {
                        dbg->paused = true;
                        dbg->break_hit = true;
                        dbg->break_hit_vma = cur_pc;
                        break;
                    }
                } else if (dbg_active) {
                    dbg->break_hit = false;
                }
                st = api->ivory_cpu_step(cpu);
                done++;
                if (mem && mem->watch_hit) {
                    if (dbg_active) {
                        dbg->paused = true;
                        board->console.cpu_paused = true;
                    }
                    break;
                }
                if (st != IVORY_OK && st != IVORY_TRAP_TAKEN) {
                    break;
                }
            }
            if (st == IVORY_TRAP_TAKEN) {
                st = IVORY_OK;
            }
        } else {
            st = api->ivory_cpu_run(cpu, slice, break_vma, has_break);
        }

        uint64_t delta = cpu->instr_count - before;
        if (bounded) {
            remaining = (delta >= remaining) ? 0U : (remaining - delta);
        }

        if (dbg && dbg->ckpts && !cpu->halted) {
            (void)ivory_ckpt_maybe_auto(dbg->ckpts, cpu, mem, board, api);
        }

        if (realtime && !cpu->halted && !(dbg_active && dbg->paused)) {
            debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
        }
        if (!cpu->halted && !(dbg_active && dbg->paused) && mem && mem->io_sram) {
            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
            api->merlin_refresh_irq_cache(board);
        }

        if (board && board->pv_idle_yield_us > 0U) {
            uint32_t req_us = board->pv_idle_yield_us;
            board->pv_idle_yield_us = 0U;
            if (realtime && dbg && dbg->idle_yield_enabled &&
                !cpu->halted && !(dbg_active && dbg->paused) &&
                (board->irq_active_cached == 0U)) {
                uint64_t wait_us = (uint64_t)req_us;
                if (api->merlin_us_until_next_timer_irq) {
                    uint64_t next_irq_us = api->merlin_us_until_next_timer_irq(board);
                    if (next_irq_us < wait_us) {
                        wait_us = next_irq_us;
                    }
                }
                uint64_t max_wait_us = (board->eth.backend != ETH_BACKEND_NONE)
                                           ? UINT64_C(1000)
                                           : UINT64_C(10000);
                if (wait_us > max_wait_us) {
                    wait_us = max_wait_us;
                }
                if (wait_us > 0U) {
                    uint64_t t0_ns = debug_ctl_now_mono_ns();
                    emu_sleep_us(wait_us);
                    uint64_t t1_ns = debug_ctl_now_mono_ns();
                    uint64_t slept_us = (t1_ns > t0_ns)
                                            ? ((t1_ns - t0_ns) / UINT64_C(1000))
                                            : 0U;
                    dbg->idle_yield_count++;
                    dbg->idle_yield_us += slept_us;
                    debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
                    if (mem && mem->io_sram) {
                        api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
                        api->merlin_refresh_irq_cache(board);
                    }
                } else {
                    dbg->idle_yield_count++;
                }
            } else if (dbg) {
                dbg->idle_yield_count++;
            }
        }

        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = dbg_active ? dbg->paused : false;
        if (dbg && dbg->audio_host) {
            sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host,
                                   cpu->halted || dbg->powered_off ||
                                   (dbg_active && dbg->paused));
        }
        if (dbg && dbg->video_rec.active) {
            video_rec_maybe_capture(&dbg->video_rec, &board->console, mem, cpu->microsecond_clock);
        }
        if (sdl_opened) {
            sdl_console_poll_events(&board->console);
            uint64_t now_ns = debug_ctl_now_mono_ns();
            if (now_ns - last_present_ns >= DEBUG_CTL_SDL_PRESENT_NS) {
                sdl_console_present(&board->console, mem);
                last_present_ns = now_ns;
            }
        }

        if (st != IVORY_OK) {
            break;
        }
        if (mem && mem->watch_hit) {
            break;
        }
        if (has_break && (uint32_t)cpu->pc.q.pointer == break_vma) {
            break;
        }
    }

    if (out_executed) {
        *out_executed = cpu->instr_count - start_instr;
    }
    return st;
}
