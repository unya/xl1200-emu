/*
 * SPDX-License-Identifier: MIT
 *
 * debug_ctl.c — Simultaneous Live IPC (AF_UNIX / Win32 Named Pipe / Dual-Stack TCP)
 *               Debug & Puppet Control Server + Unified DebugCtlSink Kernel
 *               + Shared Status, VRAM Metrics, and PBM/PPM Dump Helpers
 *
 * From-scratch C11 implementation providing non-blocking multi-client control
 * alongside interactive SDL3 GUI or headless execution on POSIX and Windows.
 */

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_audio.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_emu.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_pv_host.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEBUG_CTL_SLICE_STEPS        UINT64_C(50000)
#define DEBUG_CTL_RT_SLICE_STEPS     UINT64_C(50000)
#define DEBUG_CTL_RT_MAX_POLL_US     UINT64_C(20000)
#define DEBUG_CTL_RT_NON_EMU_CAP_US  UINT64_C(2500)
#define DEBUG_CTL_SDL_PRESENT_NS     UINT64_C(16667000)
#define DEBUG_CTL_KEY_EDGE_STEPS     UINT64_C(50000)
#define DEBUG_CTL_SAMPLE_TABLE    1024U
#define DEBUG_CTL_SAMPLE_MAX      UINT64_C(500000)
#define FNV1A_64_OFFSET           UINT64_C(0xCBF29CE484222325)
#define FNV1A_64_PRIME            UINT64_C(0x00000100000001B3)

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

static const char *pc_phase_str(IvoryWord pc) {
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

static bool send_fmt(const DebugCtlSink *sink, const char *fmt, ...) {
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

static bool parse_u64_base(const char *s, int base, uint64_t *out) {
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

static bool parse_hex_vma(const char *s, uint32_t *out) {
    uint64_t v = 0U;
    if (!parse_u64_base(s, 16, &v) || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static void format_mw_compact(uint64_t words, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if ((words % UINT64_C(1048576)) == 0U) {
        snprintf(out, cap, "%" PRIu64, words / UINT64_C(1048576));
    } else {
        snprintf(out, cap, "%.1f", (double)words / 1048576.0);
    }
}

static void format_mem_banks_compact(const IvoryMem *mem, char *out, size_t cap) {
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

static const IvoryCoreApi *srv_core_api(const DebugCtlServer *srv) {
    return (srv && srv->core) ? srv->core->api : NULL;
}

static bool find_vme_color_display(const IvoryCoreApi *api, const VmeBus *vme,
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
 * Sampling & Inspection Command Implementations                              *
 * ========================================================================== */

typedef struct SampleBucket {
    uint32_t pc;
    uint8_t  phase;
    bool     used;
    uint32_t count;
} SampleBucket;

static int cmp_sample_desc(const void *a, const void *b) {
    const SampleBucket *sa = (const SampleBucket *)a;
    const SampleBucket *sb = (const SampleBucket *)b;
    if (sa->count != sb->count) {
        return (sb->count > sa->count) ? 1 : -1;
    }
    if (sa->pc != sb->pc) {
        return (sa->pc < sb->pc) ? -1 : 1;
    }
    if (sa->phase != sb->phase) {
        return (sa->phase < sb->phase) ? -1 : 1;
    }
    return 0;
}

static bool handle_cmd_sample(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu,
                              MerlinBoard *board, IvoryMem *mem,
                              bool sdl_opened, const char *rest) {
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api) {
        return send_fmt(sink, "ERR sample core not loaded\n");
    }
    if (cpu->halted) {
        return send_fmt(sink, "ERR sample cpu is halted\n");
    }
    uint64_t n_samples = UINT64_C(20000);
    if (*rest != '\0') {
        if (!parse_u64_base(rest, 0, &n_samples) || n_samples == 0U) {
            return send_fmt(sink, "ERR sample invalid count '%s'\n", rest);
        }
        if (n_samples > DEBUG_CTL_SAMPLE_MAX) {
            n_samples = DEBUG_CTL_SAMPLE_MAX;
        }
    }

    SampleBucket *table = (SampleBucket *)calloc(DEBUG_CTL_SAMPLE_TABLE, sizeof(*table));
    if (!table) {
        return send_fmt(sink, "ERR sample out of memory\n");
    }

    uint64_t executed = 0U;
    uint64_t traps = 0U;
    size_t unique_pcs = 0U;
    IvoryStatus st = IVORY_OK;

    while (executed < n_samples && !cpu->halted && !board->console.quit_requested) {
        uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
        uint8_t cur_phase = (uint8_t)cpu->pc.q.data_type;

        if (executed > 0U && srv->num_breakpoints > 0U &&
            debug_ctl_has_breakpoint(srv, cur_pc)) {
            srv->paused = true;
            srv->break_hit = true;
            srv->break_hit_vma = cur_pc;
            break;
        }

        uint32_t h = (cur_pc * UINT32_C(2654435761)) ^ ((uint32_t)cur_phase * UINT32_C(40503));
        uint32_t slot = h & (DEBUG_CTL_SAMPLE_TABLE - 1U);
        for (uint32_t probe = 0U; probe < DEBUG_CTL_SAMPLE_TABLE; probe++) {
            uint32_t idx = (slot + probe) & (DEBUG_CTL_SAMPLE_TABLE - 1U);
            if (!table[idx].used) {
                table[idx].used = true;
                table[idx].pc = cur_pc;
                table[idx].phase = cur_phase;
                table[idx].count = 1U;
                unique_pcs++;
                break;
            }
            if (table[idx].pc == cur_pc && table[idx].phase == cur_phase) {
                table[idx].count++;
                break;
            }
        }

        st = api->ivory_cpu_step(cpu);
        executed++;
        if (st == IVORY_TRAP_TAKEN) {
            traps++;
        } else if (st != IVORY_OK) {
            break;
        }
        if (mem && mem->watch_hit) {
            srv->paused = true;
            board->console.cpu_paused = true;
            break;
        }

        if (srv->realtime_clock && !srv->paused && (executed % DEBUG_CTL_RT_SLICE_STEPS) == 0U) {
            debug_ctl_pump_realtime_clock(srv, cpu, board, api);
        }
        if (sdl_opened && (executed % DEBUG_CTL_SLICE_STEPS) == 0U) {
            sdl_console_poll_events(&board->console);
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = srv->paused;
            sdl_console_present(&board->console, mem);
        }
    }

    if (srv->realtime_clock) {
        debug_ctl_clock_reset_anchor(srv);
    }
    if (srv->ckpts) {
        (void)ivory_ckpt_maybe_auto(srv->ckpts, cpu, mem, board, api);
    }

    SampleBucket *compact = NULL;
    size_t n_compact = 0U;
    if (unique_pcs > 0U) {
        compact = (SampleBucket *)malloc(unique_pcs * sizeof(*compact));
        if (compact) {
            for (uint32_t i = 0U; i < DEBUG_CTL_SAMPLE_TABLE; i++) {
                if (table[i].used && n_compact < unique_pcs) {
                    compact[n_compact++] = table[i];
                }
            }
            qsort(compact, n_compact, sizeof(*compact), cmp_sample_desc);
        }
    }

    bool ok = true;
    size_t show = (n_compact < 16U) ? n_compact : 16U;
    for (size_t i = 0U; i < show && ok; i++) {
        IvoryWord w;
        uint32_t pma = 0U;
        bool mapped = api->ivory_mem_peek_vma(cpu, compact[i].pc, &w, &pma);
        double pct = (executed > 0U) ? (100.0 * (double)compact[i].count / (double)executed) : 0.0;
        const char *ph = (compact[i].phase == DTP_EVEN_PC) ? "EVEN"
                         : (compact[i].phase == DTP_ODD_PC) ? "ODD"
                                                            : "OTHER";
        if (mapped) {
            ok = send_fmt(sink,
                          "  #%02zu %s:0x%08X count=%u (%.1f%%) word=cdr:%u dtp:0o%02o ptr:0x%08X\n",
                          i + 1U, ph, compact[i].pc, compact[i].count, pct,
                          (unsigned)w.q.cdr_code, (unsigned)w.q.data_type,
                          (uint32_t)w.q.pointer);
        } else {
            ok = send_fmt(sink,
                          "  #%02zu %s:0x%08X count=%u (%.1f%%) word=<unmapped>\n",
                          i + 1U, ph, compact[i].pc, compact[i].count, pct);
        }
    }

    free(compact);
    free(table);

    if (!ok) {
        return false;
    }
    if ((int)st < 0) {
        return send_fmt(sink, "ERR sample status=%d (%s) executed=%" PRIu64 " traps=%" PRIu64 "\n",
                        (int)st, debug_ctl_status_name(st), executed, traps);
    }
    return send_fmt(sink, "OK sample executed=%" PRIu64 " traps=%" PRIu64 " unique_pcs=%zu\n",
                    executed, traps, unique_pcs);
}

static bool handle_cmd_regs(const DebugCtlSink *sink, const IvoryCpu *cpu) {
    if (!send_fmt(sink, "  PC           = %s:0x%08X  CONT = %s:0x%08X\n",
                  pc_phase_str(cpu->pc), (uint32_t)cpu->pc.q.pointer,
                  pc_phase_str(cpu->continuation), (uint32_t)cpu->continuation.q.pointer)) {
        return false;
    }
    if (!send_fmt(sink, "  FP           = 0x%08X  LP   = 0x%08X  SP = 0x%08X\n",
                  (uint32_t)cpu->fp.q.pointer, (uint32_t)cpu->lp.q.pointer,
                  (uint32_t)cpu->sp.q.pointer)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  CR           = 0x%08X (tm=%u csz=%u asz=%u disp=%u cs=%u extra=%u catch=%u env=%u trap_on_exit=%u)\n",
                  cpu->cr.raw,
                  (unsigned)cpu->cr.bits.trap_mode,
                  (unsigned)cpu->cr.bits.caller_frame_size,
                  (unsigned)cpu->cr.bits.argument_size,
                  (unsigned)cpu->cr.bits.value_disposition,
                  (unsigned)cpu->cr.bits.call_started,
                  (unsigned)cpu->cr.bits.extra_argument,
                  (unsigned)cpu->cr.bits.cleanup_catch,
                  (unsigned)cpu->cr.bits.cleanup_bindings,
                  (unsigned)cpu->cr.bits.trap_on_exit)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  BAR0..3      = 0x%08X 0x%08X 0x%08X 0x%08X\n",
                  (uint32_t)cpu->bar[0].q.pointer,
                  (uint32_t)cpu->bar[1].q.pointer,
                  (uint32_t)cpu->bar[2].q.pointer,
                  (uint32_t)cpu->bar[3].q.pointer)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  PREEMPT_REG  = 0x%08X  MICROSECOND_CLOCK = 0x%08X  CHIP_REV = %u\n",
                  cpu->preempt_reg, cpu->microsecond_clock, cpu->chip_revision)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  STACK_CACHE  = lower=0x%08X overflow=0x%08X\n",
                  cpu->stack_cache_lower_bound, cpu->stack_cache_overflow_limit)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  LAST         = status=%d (%s) trap=0o%04o fault_vma=0x%08X error=\"%s\"\n",
                  (int)cpu->last_status, debug_ctl_status_name(cpu->last_status),
                  (unsigned)cpu->last_trap, cpu->last_fault_vma, cpu->error_msg)) {
        return false;
    }
    return send_fmt(sink, "OK regs\n");
}

static bool handle_cmd_bt(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR bt core not loaded\n");
    }
    uint64_t max_frames = 16U;
    if (*rest != '\0') {
        if (!parse_u64_base(rest, 0, &max_frames) || max_frames == 0U) {
            return send_fmt(sink, "ERR bt invalid max_frames '%s'\n", rest);
        }
        if (max_frames > 64U) {
            max_frames = 64U;
        }
    }

    uint32_t cur_fp = (uint32_t)cpu->fp.q.pointer;
    IvoryWord cur_pc = cpu->pc;
    IvoryControlRegister cur_cr = cpu->cr;
    uint32_t frames = 0U;

    while (frames < (uint32_t)max_frames) {
        IvoryWord hdr0, hdr1;
        bool ok0 = ivory_sym_peek_vma(api, cpu, cur_fp, &hdr0, NULL);
        bool ok1 = ivory_sym_peek_vma(api, cpu, cur_fp + 1U, &hdr1, NULL);

        if (!ok0 || !ok1) {
            if (!send_fmt(sink, "  #%02u fp=0x%08X pc=%s:0x%08X <unmapped frame header>\n",
                          frames, cur_fp, pc_phase_str(cur_pc), (uint32_t)cur_pc.q.pointer)) {
                return false;
            }
            frames++;
            break;
        }

        if (!send_fmt(sink,
                      "  #%02u fp=0x%08X pc=%s:0x%08X cr=0x%08X(tm=%u csz=%u asz=%u) saved_cont=%s:0x%08X saved_cr=0x%08X\n",
                      frames,
                      cur_fp,
                      pc_phase_str(cur_pc),
                      (uint32_t)cur_pc.q.pointer,
                      cur_cr.raw,
                      (unsigned)cur_cr.bits.trap_mode,
                      (unsigned)cur_cr.bits.caller_frame_size,
                      (unsigned)cur_cr.bits.argument_size,
                      pc_phase_str(hdr0),
                      (uint32_t)hdr0.q.pointer,
                      (uint32_t)hdr1.q.pointer)) {
            return false;
        }
        frames++;

        uint32_t csz = cur_cr.bits.caller_frame_size;
        if (csz == 0U || cur_fp < csz) {
            break;
        }
        if (hdr0.q.data_type == DTP_NIL ||
            (hdr0.q.data_type != DTP_EVEN_PC && hdr0.q.data_type != DTP_ODD_PC)) {
            break;
        }

        uint32_t next_fp = cur_fp - csz;
        if (next_fp >= cur_fp) {
            break;
        }
        cur_fp = next_fp;
        cur_pc = hdr0;
        cur_cr.raw = (uint32_t)hdr1.q.pointer;
    }

    return send_fmt(sink, "OK bt frames=%u\n", frames);
}

static bool handle_cmd_disasm(const DebugCtlSink *sink, const IvoryCoreApi *api,
                              const IvoryCpu *cpu, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR disasm core not loaded\n");
    }

    bool lisp_mode = false;
    char tok1[64] = {0};
    char tok2[64] = {0};
    char tok3[64] = {0};
    int ntok = sscanf(rest, "%63s %63s %63s", tok1, tok2, tok3);

    const char *saddr = NULL;
    const char *scnt = NULL;
    if (ntok >= 1 && strcmp(tok1, "--lisp") == 0) {
        lisp_mode = true;
        if (ntok >= 2) {
            saddr = tok2;
        }
        if (ntok >= 3) {
            scnt = tok3;
        }
    } else {
        if (ntok >= 1) {
            saddr = tok1;
        }
        if (ntok >= 2) {
            scnt = tok2;
        }
    }

    uint32_t pc_vma = (uint32_t)cpu->pc.q.pointer;
    bool pc_odd = ((IvoryDataType)cpu->pc.q.data_type == DTP_ODD_PC);
    uint32_t start_vma = pc_vma;
    uint64_t count = 16U;

    if (saddr != NULL) {
        if (!parse_hex_vma(saddr, &start_vma)) {
            return send_fmt(sink, "ERR disasm invalid vma '%s'\n", saddr);
        }
    } else if (!lisp_mode && pc_vma >= 4U) {
        start_vma = pc_vma - 4U;
    }

    if (scnt != NULL) {
        if (!parse_u64_base(scnt, 0, &count) || count == 0U) {
            return send_fmt(sink, "ERR disasm invalid count '%s'\n", scnt);
        }
        if (count > 256U) {
            count = 256U;
        }
    }

    if (lisp_mode) {
        if (!send_fmt(sink,
                      "(module :arch :ivory-rev4 :format :raw-words\n"
                      "  (section :vma #x%08X :name :code\n",
                      start_vma)) {
            return false;
        }
    }

    uint32_t decoded = 0U;
    for (uint32_t i = 0U; i < (uint32_t)count; i++) {
        uint32_t vma = start_vma + i;
        IvoryWord w;
        if (!ivory_sym_peek_vma(api, cpu, vma, &w, NULL)) {
            if (lisp_mode) {
                if (!send_fmt(sink, "  ;; #x%08X <unmapped>\n", vma)) {
                    return false;
                }
            } else {
                if (!send_fmt(sink, "  %s 0x%08X: <unmapped>\n",
                              (vma == pc_vma) ? "=>" : "  ", vma)) {
                    return false;
                }
            }
            continue;
        }

        decoded++;
        if (lisp_mode) {
            char sym_note[128];
            sym_note[0] = '\0';
            IvorySymFuncInfo fi;
            if (ivory_sym_resolve_pc(api, cpu, vma, &fi) && fi.found) {
                (void)snprintf(sym_note, sizeof(sym_note), "%.96s+0x%X",
                               fi.name, fi.word_offset);
            }
            char line_buf[384];
            (void)ivory_disasm_format_lisp_word(vma, w, sym_note, line_buf, sizeof(line_buf));
            if (!send_fmt(sink, "%s\n", line_buf)) {
                return false;
            }
        } else {
            IvoryDisasmLine dlines[2];
            size_t nl = ivory_disasm_word(vma, w, dlines);
            for (size_t li = 0U; li < nl; li++) {
                bool at_pc = (vma == pc_vma) &&
                             (dlines[li].is_fullword ? !pc_odd : (dlines[li].is_odd == pc_odd));
                char compact[256];
                (void)ivory_disasm_format_compact(&dlines[li], compact, sizeof(compact));
                char extra[128];
                extra[0] = '\0';
                if (dlines[li].is_fullword && ivory_is_call_starter(w)) {
                    IvorySymFuncInfo callee;
                    if (ivory_sym_resolve_pc(api, cpu, (uint32_t)w.q.pointer, &callee) &&
                        callee.found) {
                        (void)snprintf(extra, sizeof(extra), " ; -> %.96s", callee.name);
                    }
                }
                if (!send_fmt(sink, "  %s 0x%08X:%c [%u:%02o:%08X] %s%s\n",
                              at_pc ? "=>" : "  ", vma,
                              dlines[li].is_fullword ? 'W' : (dlines[li].is_odd ? 'O' : 'E'),
                              (unsigned)w.q.cdr_code, (unsigned)w.q.data_type,
                              (uint32_t)w.q.pointer, compact, extra)) {
                    return false;
                }
            }
        }
    }

    if (lisp_mode) {
        if (!send_fmt(sink, "  ))\n")) {
            return false;
        }
    }

    return send_fmt(sink, "OK disasm start=0x%08X words=%u mode=%s\n",
                    start_vma, decoded, lisp_mode ? "lisp" : "compact");
}

static bool handle_cmd_bt_sym(const DebugCtlSink *sink, const IvoryCoreApi *api,
                              const IvoryCpu *cpu, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR bt-sym core not loaded\n");
    }
    uint64_t max_frames = 16U;
    if (*rest != '\0') {
        if (!parse_u64_base(rest, 0, &max_frames) || max_frames == 0U) {
            return send_fmt(sink, "ERR bt-sym invalid max_frames '%s'\n", rest);
        }
        if (max_frames > IVORY_SYM_MAX_BT_FRAMES) {
            max_frames = IVORY_SYM_MAX_BT_FRAMES;
        }
    }

    IvorySymFrame frames[IVORY_SYM_MAX_BT_FRAMES];
    size_t n = ivory_sym_backtrace(api, cpu, frames, (size_t)max_frames);
    for (size_t i = 0U; i < n; i++) {
        const IvorySymFrame *fr = &frames[i];
        if (fr->fn.found) {
            if (!send_fmt(sink,
                          "  #%02u 0x%08X:%c  %.80s+0x%X  fp=0x%08X args=%u%s cr=0x%08X\n",
                          fr->index, fr->pc_vma, fr->pc_odd ? 'O' : 'E',
                          fr->fn.name, fr->fn.word_offset, fr->fp,
                          (unsigned)fr->arg_size, fr->extra_arg ? "+ext" : "", fr->cr_raw)) {
                return false;
            }
        } else {
            if (!send_fmt(sink,
                          "  #%02u 0x%08X:%c  <unknown>  fp=0x%08X args=%u%s cr=0x%08X\n",
                          fr->index, fr->pc_vma, fr->pc_odd ? 'O' : 'E', fr->fp,
                          (unsigned)fr->arg_size, fr->extra_arg ? "+ext" : "", fr->cr_raw)) {
                return false;
            }
        }
    }
    return send_fmt(sink, "OK bt-sym frames=%zu\n", n);
}

static bool handle_cmd_inspect(const DebugCtlSink *sink, const IvoryCoreApi *api,
                               const IvoryCpu *cpu, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR inspect core not loaded\n");
    }
    uint32_t vma = 0U;
    if (!parse_hex_vma(rest, &vma)) {
        return send_fmt(sink, "ERR inspect invalid hex_vma '%s'\n", rest);
    }

    IvoryWord w;
    uint32_t pma = 0U;
    if (!ivory_sym_peek_vma(api, cpu, vma, &w, &pma)) {
        return send_fmt(sink, "ERR inspect unmapped vma=0x%08X\n", vma);
    }

    char desc[160];
    ivory_sym_describe_word(api, cpu, w, desc, sizeof(desc));

    if (!send_fmt(sink, "  vma=0x%08X pma=0x%08X raw=0x%010" PRIX64 " cdr=%u(%s) dtp=0o%02o(%s) ptr=0x%08X\n",
                  vma, pma, w.raw & IVORY_WORD_MASK,
                  (unsigned)w.q.cdr_code, ivory_disasm_cdr_name((uint8_t)w.q.cdr_code),
                  (unsigned)w.q.data_type, ivory_disasm_dtp_name((uint8_t)w.q.data_type),
                  (uint32_t)w.q.pointer)) {
        return false;
    }
    if (!send_fmt(sink, "  summary=%s\n", desc)) {
        return false;
    }

    IvorySymFuncInfo fi;
    if (ivory_sym_resolve_pc(api, cpu, vma, &fi) && fi.found) {
        if (!send_fmt(sink, "  enclosing_fn=%s+0x%X (header=0x%08X entry=0x%08X)\n",
                      fi.name, fi.word_offset, fi.header_vma, fi.entry_vma)) {
            return false;
        }
    }

    return send_fmt(sink, "OK inspect vma=0x%08X\n", vma);
}

static bool handle_cmd_trap_info(const DebugCtlSink *sink, const IvoryCoreApi *api,
                                 const IvoryCpu *cpu) {
    IvorySymTrapInfo ti;
    ivory_sym_resolve_trap(api, cpu, &ti);

    if (!send_fmt(sink, "  trap_mode   = %u (%s)\n", (unsigned)ti.trap_mode, ti.trap_mode_name)) {
        return false;
    }
    if (!send_fmt(sink, "  last_trap   = 0o%04o (0x%04X) %s\n",
                  (unsigned)ti.last_trap, (unsigned)ti.last_trap, ti.trap_name)) {
        return false;
    }
    if (!send_fmt(sink, "  fault_vma   = 0x%08X\n", ti.fault_vma)) {
        return false;
    }
    if (!send_fmt(sink, "  handler     = 0x%08X%s%s\n",
                  ti.handler_vma,
                  (ti.handler_sym[0] != '\0') ? " " : "",
                  ti.handler_sym)) {
        return false;
    }
    if (ti.has_microstate) {
        if (!send_fmt(sink, "  microstate  = 0x%04X (0o%04o) %s\n",
                      (unsigned)ti.microstate, (unsigned)ti.microstate, ti.microstate_name)) {
            return false;
        }
    }
    return send_fmt(sink, "OK trap-info\n");
}

#define SAMPLE_SYM_CACHE_SIZE  512U
#define SAMPLE_SYM_STACK_TABLE 512U
#define SAMPLE_SYM_FUNC_TABLE  512U

typedef struct SampleSymCacheEntry {
    bool     used;
    uint32_t pc_vma;
    char     name[96];
} SampleSymCacheEntry;

typedef struct SampleSymCount {
    bool     used;
    uint64_t hash;
    uint64_t count;
    char     key[384];
} SampleSymCount;

static uint64_t fnv1a_str(const char *s) {
    uint64_t h = FNV1A_64_OFFSET;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        h ^= (uint64_t)*p;
        h *= FNV1A_64_PRIME;
    }
    return h;
}

static const char *sample_sym_lookup_pc(SampleSymCacheEntry *cache,
                                        const IvoryCoreApi *api, const IvoryCpu *cpu,
                                        uint32_t pc_vma) {
    uint32_t idx = (pc_vma * UINT32_C(2654435761)) & (SAMPLE_SYM_CACHE_SIZE - 1U);
    for (uint32_t p = 0U; p < 16U; p++) {
        SampleSymCacheEntry *e = &cache[(idx + p) & (SAMPLE_SYM_CACHE_SIZE - 1U)];
        if (e->used && e->pc_vma == pc_vma) {
            return e->name;
        }
        if (!e->used) {
            e->used = true;
            e->pc_vma = pc_vma;
            IvorySymFuncInfo fi;
            if (ivory_sym_resolve_pc(api, cpu, pc_vma, &fi) && fi.found) {
                (void)snprintf(e->name, sizeof(e->name), "%.95s", fi.name);
            } else {
                (void)snprintf(e->name, sizeof(e->name), "0x%08X", pc_vma);
            }
            return e->name;
        }
    }
    SampleSymCacheEntry *evict = &cache[idx];
    evict->used = true;
    evict->pc_vma = pc_vma;
    IvorySymFuncInfo fi;
    if (ivory_sym_resolve_pc(api, cpu, pc_vma, &fi) && fi.found) {
        (void)snprintf(evict->name, sizeof(evict->name), "%.95s", fi.name);
    } else {
        (void)snprintf(evict->name, sizeof(evict->name), "0x%08X", pc_vma);
    }
    return evict->name;
}

static void sample_sym_bump(SampleSymCount *tbl, size_t cap, const char *key) {
    uint64_t h = fnv1a_str(key);
    size_t mask = cap - 1U;
    size_t idx = (size_t)h & mask;
    for (size_t p = 0U; p < cap; p++) {
        SampleSymCount *e = &tbl[(idx + p) & mask];
        if (!e->used) {
            e->used = true;
            e->hash = h;
            e->count = 1U;
            (void)snprintf(e->key, sizeof(e->key), "%.*s", (int)(sizeof(e->key) - 1U), key);
            return;
        }
        if (e->hash == h && strcmp(e->key, key) == 0) {
            e->count++;
            return;
        }
    }
}

static int cmp_sample_sym_desc(const void *a, const void *b) {
    const SampleSymCount *sa = *(const SampleSymCount *const *)a;
    const SampleSymCount *sb = *(const SampleSymCount *const *)b;
    if (sa->count != sb->count) {
        return (sa->count < sb->count) ? 1 : -1;
    }
    return strcmp(sa->key, sb->key);
}

static bool handle_cmd_sample_sym(const DebugCtlSink *sink, DebugCtlServer *srv,
                                  IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                                  bool sdl_opened, const char *rest) {
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api) {
        return send_fmt(sink, "ERR sample-sym core not loaded\n");
    }
    if (cpu->halted) {
        return send_fmt(sink, "ERR sample-sym cpu is halted\n");
    }

    char arg1[64] = {0};
    char arg2[64] = {0};
    char out_path[512] = {0};
    int ntok = sscanf(rest, "%63s %63s %511s", arg1, arg2, out_path);

    uint64_t num_samples = 200U;
    uint64_t stride = 100U;
    if (ntok >= 1) {
        if (!parse_u64_base(arg1, 0, &num_samples) || num_samples == 0U) {
            return send_fmt(sink, "ERR sample-sym invalid samples '%s'\n", arg1);
        }
        if (num_samples > 10000U) {
            num_samples = 10000U;
        }
    }
    if (ntok >= 2) {
        if (!parse_u64_base(arg2, 0, &stride) || stride == 0U) {
            return send_fmt(sink, "ERR sample-sym invalid step_stride '%s'\n", arg2);
        }
        if (stride > 50000U) {
            stride = 50000U;
        }
    }

    SampleSymCacheEntry *pc_cache = (SampleSymCacheEntry *)calloc(SAMPLE_SYM_CACHE_SIZE, sizeof(*pc_cache));
    SampleSymCount *func_tbl = (SampleSymCount *)calloc(SAMPLE_SYM_FUNC_TABLE, sizeof(*func_tbl));
    SampleSymCount *stack_tbl = (SampleSymCount *)calloc(SAMPLE_SYM_STACK_TABLE, sizeof(*stack_tbl));
    if (!pc_cache || !func_tbl || !stack_tbl) {
        free(pc_cache);
        free(func_tbl);
        free(stack_tbl);
        return send_fmt(sink, "ERR sample-sym out of memory\n");
    }

    uint64_t taken = 0U;
    uint64_t total_steps = 0U;
    IvoryStatus st = IVORY_OK;

    for (uint64_t s = 0U; s < num_samples && !cpu->halted; s++) {
        uint64_t exec = 0U;
        st = debug_ctl_run_budget(cpu, board, mem, srv, stride, 0U, false, sdl_opened, &exec);
        total_steps += exec;

        IvorySymFrame frames[8];
        size_t nf = ivory_sym_backtrace(api, cpu, frames, 8U);
        const char *leaf = sample_sym_lookup_pc(pc_cache, api, cpu, (uint32_t)cpu->pc.q.pointer);
        sample_sym_bump(func_tbl, SAMPLE_SYM_FUNC_TABLE, leaf);

        /* Folded stack line: ROOT;...;CALLER;CALLEE */
        char folded[384];
        size_t pos = 0U;
        folded[0] = '\0';
        if (nf == 0U) {
            (void)snprintf(folded, sizeof(folded), "%s", leaf);
        } else {
            for (size_t idx = nf; idx > 0U; idx--) {
                const IvorySymFrame *fr = &frames[idx - 1U];
                const char *nm = (fr->fn.found && fr->fn.name[0] != '\0')
                                     ? fr->fn.name
                                     : sample_sym_lookup_pc(pc_cache, api, cpu, fr->pc_vma);
                int w = snprintf(folded + pos, sizeof(folded) - pos, "%s%s",
                                 (pos > 0U) ? ";" : "", nm);
                if (w < 0 || (size_t)w >= sizeof(folded) - pos) {
                    break;
                }
                pos += (size_t)w;
            }
        }
        sample_sym_bump(stack_tbl, SAMPLE_SYM_STACK_TABLE, folded);
        taken++;

        if (srv->break_hit || (mem && mem->watch_hit) || (int)st < 0) {
            break;
        }
    }

    srv->paused = !cpu->halted;
    board->console.cpu_halted = cpu->halted;
    board->console.cpu_paused = !cpu->halted;

    const SampleSymCount *sorted[SAMPLE_SYM_FUNC_TABLE];
    size_t n_funcs = 0U;
    for (size_t i = 0U; i < SAMPLE_SYM_FUNC_TABLE; i++) {
        if (func_tbl[i].used) {
            sorted[n_funcs++] = &func_tbl[i];
        }
    }
    qsort(sorted, n_funcs, sizeof(sorted[0]), cmp_sample_sym_desc);

    bool ok = true;
    size_t top = (n_funcs < 20U) ? n_funcs : 20U;
    for (size_t i = 0U; i < top && ok; i++) {
        double pct = (taken > 0U) ? (100.0 * (double)sorted[i]->count / (double)taken) : 0.0;
        ok = send_fmt(sink, "  #%02zu %6.2f%% (%5" PRIu64 ")  %s\n",
                      i + 1U, pct, sorted[i]->count, sorted[i]->key);
    }

    size_t stacks_written = 0U;
    if (ok && out_path[0] != '\0') {
        const SampleSymCount *st_sorted[SAMPLE_SYM_STACK_TABLE];
        size_t n_st = 0U;
        for (size_t i = 0U; i < SAMPLE_SYM_STACK_TABLE; i++) {
            if (stack_tbl[i].used) {
                st_sorted[n_st++] = &stack_tbl[i];
            }
        }
        qsort(st_sorted, n_st, sizeof(st_sorted[0]), cmp_sample_sym_desc);

        FILE *fp = fopen(out_path, "wb");
        if (!fp) {
            free(pc_cache);
            free(func_tbl);
            free(stack_tbl);
            return send_fmt(sink, "ERR sample-sym cannot write '%s'\n", out_path);
        }
        for (size_t i = 0U; i < n_st; i++) {
            fprintf(fp, "%s %" PRIu64 "\n", st_sorted[i]->key, st_sorted[i]->count);
            stacks_written++;
        }
        fclose(fp);
    }

    free(pc_cache);
    free(func_tbl);
    free(stack_tbl);

    if (!ok) {
        return false;
    }
    if (out_path[0] != '\0') {
        return send_fmt(sink,
                        "OK sample-sym samples=%" PRIu64 " steps=%" PRIu64
                        " unique_fns=%zu folded_lines=%zu path=%s\n",
                        taken, total_steps, n_funcs, stacks_written, out_path);
    }
    return send_fmt(sink, "OK sample-sym samples=%" PRIu64 " steps=%" PRIu64 " unique_fns=%zu\n",
                    taken, total_steps, n_funcs);
}

static bool send_word_line(const DebugCtlSink *sink, const char *prefix, uint32_t addr, IvoryWord w,
                           bool has_pma, uint32_t pma) {
    uint8_t dtp = (uint8_t)w.q.data_type;
    if (dtp >= 060U) {
        uint32_t ev = (uint32_t)w.packed_instr.even_instr;
        uint32_t od = (uint32_t)w.packed_instr.odd_instr;
        if (has_pma) {
            return send_fmt(sink,
                            "  %s 0x%08X (pma=0x%08X): cdr=%u dtp=0o%02o ptr=0x%08X E=0o%06o O=0o%06o\n",
                            prefix, addr, pma, (unsigned)w.q.cdr_code, (unsigned)dtp,
                            (uint32_t)w.q.pointer, ev, od);
        }
        return send_fmt(sink,
                        "  %s 0x%08X: cdr=%u dtp=0o%02o ptr=0x%08X E=0o%06o O=0o%06o\n",
                        prefix, addr, (unsigned)w.q.cdr_code, (unsigned)dtp,
                        (uint32_t)w.q.pointer, ev, od);
    }
    if (has_pma) {
        return send_fmt(sink, "  %s 0x%08X (pma=0x%08X): cdr=%u dtp=0o%02o ptr=0x%08X\n",
                        prefix, addr, pma, (unsigned)w.q.cdr_code, (unsigned)dtp,
                        (uint32_t)w.q.pointer);
    }
    return send_fmt(sink, "  %s 0x%08X: cdr=%u dtp=0o%02o ptr=0x%08X\n",
                    prefix, addr, (unsigned)w.q.cdr_code, (unsigned)dtp,
                    (uint32_t)w.q.pointer);
}

static bool handle_cmd_mem(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR mem core not loaded\n");
    }
    char saddr[64] = {0};
    char scnt[64] = {0};
    int ntok = sscanf(rest, "%63s %63s", saddr, scnt);
    uint32_t vma = 0U;
    uint64_t count = 16U;
    if (ntok < 1 || !parse_hex_vma(saddr, &vma)) {
        return send_fmt(sink, "ERR mem invalid vma '%s'\n", rest);
    }
    if (ntok >= 2 && (!parse_u64_base(scnt, 0, &count) || count == 0U)) {
        return send_fmt(sink, "ERR mem invalid count '%s'\n", scnt);
    }
    if (count > 128U) {
        count = 128U;
    }

    for (uint64_t i = 0U; i < count; i++) {
        uint32_t cur = vma + (uint32_t)i;
        IvoryWord w;
        uint32_t pma = 0U;
        if (api->ivory_mem_peek_vma(cpu, cur, &w, &pma)) {
            if (!send_word_line(sink, "vma", cur, w, true, pma)) {
                return false;
            }
        } else {
            if (!send_fmt(sink, "  vma 0x%08X: <unmapped>\n", cur)) {
                return false;
            }
        }
    }
    return send_fmt(sink, "OK mem vma=0x%08X count=%" PRIu64 "\n", vma, count);
}

static bool handle_cmd_pma(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryMem *mem, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR pma core not loaded\n");
    }
    char saddr[64] = {0};
    char scnt[64] = {0};
    int ntok = sscanf(rest, "%63s %63s", saddr, scnt);
    uint32_t pma = 0U;
    uint64_t count = 16U;
    if (ntok < 1 || !parse_hex_vma(saddr, &pma)) {
        return send_fmt(sink, "ERR pma invalid pma '%s'\n", rest);
    }
    if (ntok >= 2 && (!parse_u64_base(scnt, 0, &count) || count == 0U)) {
        return send_fmt(sink, "ERR pma invalid count '%s'\n", scnt);
    }
    if (count > 128U) {
        count = 128U;
    }

    for (uint64_t i = 0U; i < count; i++) {
        uint32_t cur = pma + (uint32_t)i;
        IvoryWord w;
        if (api->ivory_mem_peek_pma(mem, cur, &w)) {
            if (!send_word_line(sink, "pma", cur, w, false, 0U)) {
                return false;
            }
        } else {
            if (!send_fmt(sink, "  pma 0x%08X: <unmapped/mmio>\n", cur)) {
                return false;
            }
        }
    }
    return send_fmt(sink, "OK pma pma=0x%08X count=%" PRIu64 "\n", pma, count);
}

static const char *eth_backend_name(EthBackendKind kind) {
    switch (kind) {
    case ETH_BACKEND_TAP:    return "tap";
    case ETH_BACKEND_PACKET: return "veth";
    case ETH_BACKEND_USER:   return "user";
    case ETH_BACKEND_NONE:
    default:                 return "none";
    }
}

static const char *scsi_kind_name(const ScsiDiskTarget *t) {
    if (t->kind == SCSI_DEV_TAPE) {
        return "tape";
    }
    if (t->kind == SCSI_DEV_CDROM || t->is_cdrom) {
        return "cdrom";
    }
    return "disk";
}

static const char *vme_card_kind_name(VmeCardKind kind) {
    switch (kind) {
    case VME_CARD_IVPV:         return "ivpv";
    case VME_CARD_UNIVISION:    return "univision";
    case VME_CARD_FRAMETHROWER: return "framethrower";
    case VME_CARD_IVFB:         return "ivfb";
    case VME_CARD_NONE:
    default:                    return "none";
    }
}

static bool handle_cmd_vme_list(const DebugCtlSink *sink, const IvoryCoreApi *api,
                                const MerlinBoard *board) {
    if (!api) {
        return send_fmt(sink, "ERR vme-list core not loaded\n");
    }
    uint32_t count = (board && board->vme && api->vme_bus_slot_count)
                         ? api->vme_bus_slot_count(board->vme)
                         : 0U;
    if (board && board->vme && api->vme_bus_get_slot_info) {
        for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
            VmeSlotInfo info;
            if (!api->vme_bus_get_slot_info(board->vme, s, &info) || !info.occupied) {
                continue;
            }
            uint32_t end_addr = (info.size_bytes > 0U)
                                    ? (info.base_addr + (info.size_bytes - 1U))
                                    : info.base_addr;
            const char *name = (info.name[0] != '\0') ? info.name : vme_card_kind_name(info.kind);
            if (!send_fmt(sink,
                          "  slot%u : kind=%s name=%.31s base=0x%08X..0x%08X size=0x%X am=0x%02X irq_mask=0x%02X vec=0x%02X\n",
                          info.slot_index,
                          vme_card_kind_name(info.kind),
                          name,
                          info.base_addr,
                          end_addr,
                          info.size_bytes,
                          (unsigned)info.addr_space_mask,
                          (unsigned)info.pending_irq_mask,
                          (unsigned)info.irq_vector)) {
                return false;
            }
            if (api->vme_bus_get_display_info) {
                for (uint32_t h = 0U; h < 4U; h++) {
                    VmeDisplayInfo di;
                    memset(&di, 0, sizeof(di));
                    if (!api->vme_bus_get_display_info(board->vme, s, h, &di)) {
                        break;
                    }
                    if (!send_fmt(sink,
                                  "    head%u : active=%s size=%ux%u bpp=%u dirty_seq=%u label=%.31s\n",
                                  h, di.active ? "true" : "false",
                                  di.width, di.height, di.bpp, di.dirty_seq,
                                  di.label[0] ? di.label : "-")) {
                        return false;
                    }
                }
            }
        }
    }
    return send_fmt(sink, "OK vme-list count=%u\n", count);
}

static bool handle_cmd_hw(const DebugCtlSink *sink, const DebugCtlServer *srv, const IvoryCoreApi *api,
                          const IvoryCpu *cpu, const MerlinBoard *board, const IvoryMem *mem) {
    if (!api) {
        return send_fmt(sink, "ERR hw core not loaded\n");
    }
    if (!mem && cpu) {
        mem = cpu->mem;
    }
    const Xl1200Console *con = &board->console;
    const Wd33c93Scsi *scsi = &board->scsi;
    const Eth82586 *eth = &board->eth;
    const Pit8254 *pit = &board->pit;
    uint16_t kbd_q = (uint16_t)((con->kbd_tail - con->kbd_head) & (XL1200_KBD_QUEUE_CAP - 1U));
    uint16_t rx_q = (uint16_t)((con->rx_tail - con->rx_head) & (XL1200_RX_FIFO_CAP - 1U));

    if (!send_fmt(sink,
                  "  merlin  : leds=0x%08X run_light=%d run_seen=%d irq_ctrl=0x%08X irq_cached=0x%08X proc_ctrl=0x%08X hi_irq=%u lo_irq=%u idle_yield=%s idle_yield_count=%" PRIu64 " count=%" PRIu64 " us=%" PRIu64 " pv_idle_yield_us=%u mlock=%s\n",
                  board->leds,
                  ((board->leds & UINT32_C(0x02)) != 0U) ? 1 : 0,
                  board->run_light_seen_active ? 1 : 0,
                  board->irq_ctrl.raw,
                  board->irq_active_cached,
                  board->proc_control.raw,
                  api->merlin_high_prio_irq_asserted(board) ? 1U : 0U,
                  api->merlin_low_prio_irq_asserted(board) ? 1U : 0U,
                  (srv && srv->idle_yield_enabled) ? "on" : "off",
                  srv ? srv->idle_yield_count : UINT64_C(0),
                  srv ? srv->idle_yield_count : UINT64_C(0),
                  srv ? srv->idle_yield_us : UINT64_C(0),
                  board->pv_idle_yield_us,
                  (srv && srv->state_mlocked) ? "on" : "off")) {
        return false;
    }
    if (mem) {
        uint64_t total_words = ivory_mem_total_words(mem);
        char total_mw_buf[24];
        char banks_buf[160];
        format_mw_compact(total_words, total_mw_buf, sizeof(total_mw_buf));
        format_mem_banks_compact(mem, banks_buf, sizeof(banks_buf));
        if (!send_fmt(sink,
                      "  memory  : total_mw=%s total_words=%" PRIu64 " eco=0x%08X banks=%s\n",
                      total_mw_buf, total_words, board->vme_timeout,
                      banks_buf[0] ? banks_buf : "none")) {
            return false;
        }
    }
    if (!send_fmt(sink,
                  "  timers  : clock=%s pit c0=%u(a=%u) c1=%u(a=%u) c2=%u(a=%u) irq=0x%02X us_clock=0x%08X interval_cnt=0x%08X interval_ctrl=0x%08X\n",
                  (srv && srv->realtime_clock) ? "realtime" : "deterministic",
                  (unsigned)pit->ch[0].count, pit->ch[0].armed ? 1U : 0U,
                  (unsigned)pit->ch[1].count, pit->ch[1].armed ? 1U : 0U,
                  (unsigned)pit->ch[2].count, pit->ch[2].armed ? 1U : 0U,
                  (unsigned)(board->timers[9] & 0xFFU),
                  cpu ? cpu->microsecond_clock : 0U,
                  board->interval_timer_count, board->interval_timer_ctrl)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  eth     : backend=%s if=%s mac=%02X:%02X:%02X:%02X:%02X:%02X ctrl=0x%02X reset=%u init=%u scb=0x%04X cu=%u ru=%u tx=%" PRIu64 " rx=%" PRIu64 " cd=%" PRIu64 " irq=%u\n",
                  eth_backend_name(eth->backend),
                  (eth->ifname[0] != '\0') ? eth->ifname : "-",
                  (unsigned)eth->mac_addr[0], (unsigned)eth->mac_addr[1],
                  (unsigned)eth->mac_addr[2], (unsigned)eth->mac_addr[3],
                  (unsigned)eth->mac_addr[4], (unsigned)eth->mac_addr[5],
                  (unsigned)eth->ctrl_bits,
                  eth->in_reset ? 1U : 0U,
                  eth->initialized ? 1U : 0U,
                  (unsigned)eth->scb_status,
                  (unsigned)eth->cu_state, (unsigned)eth->ru_state,
                  eth->tx_packets, eth->rx_packets, eth->cd_events,
                  (api->eth_82586_irq_pending ? (api->eth_82586_irq_pending(eth) ? 1U : 0U)
                                              : (eth->irq_pending ? 1U : 0U)))) {
        return false;
    }
    if (!send_fmt(sink,
                  "  console : video_ctrl=0x%08X vpos=%u serial_ctrl=0x%08X scc_irq=%u dmac_irq=%u kbd_q=%u rx_fifo=%u dmac0_addr=0x%04X dmac0_cnt=0x%04X dmac0_mode=0x%02X mask=0x%02X dmac_stat=0x%02X raster=%ux%u sw=0x%02X\n",
                  con->video_ctrl, con->video_vpos, con->serial_ctrl,
                  con->scc_irq_pending ? 1U : 0U,
                  con->dmac_irq_pending ? 1U : 0U,
                  (unsigned)kbd_q, (unsigned)rx_q,
                  (unsigned)con->dmac_ch_addr[0], (unsigned)con->dmac_ch_count[0],
                  (unsigned)con->dmac_ch_mode[0],
                  (unsigned)con->dmac_mask, (unsigned)con->dmac_status,
                  (unsigned)(con->width != 0U ? con->width : XL1200_CONSOLE_WIDTH),
                  (unsigned)(con->height != 0U ? con->height : XL1200_CONSOLE_HEIGHT),
                  (unsigned)con->slb_switchpack)) {
        return false;
    }
    if (!send_fmt(sink,
                  "  dmac1..3: ch1=(0x%04X,0x%04X,m=0x%02X) ch2=(0x%04X,0x%04X,m=0x%02X) ch3=(0x%04X,0x%04X,m=0x%02X)\n",
                  (unsigned)con->dmac_ch_addr[1], (unsigned)con->dmac_ch_count[1], (unsigned)con->dmac_ch_mode[1],
                  (unsigned)con->dmac_ch_addr[2], (unsigned)con->dmac_ch_count[2], (unsigned)con->dmac_ch_mode[2],
                  (unsigned)con->dmac_ch_addr[3], (unsigned)con->dmac_ch_count[3], (unsigned)con->dmac_ch_mode[3])) {
        return false;
    }
    if (!send_fmt(sink,
                  "  scsi    : aux=0x%02X stat=0x%02X irq=%u dma=%u pend_disc=%u mctrl=0x%02X act=%" PRIu64 " last_wr=%u\n",
                  (unsigned)scsi->aux_status, (unsigned)scsi->regs[0x17],
                  scsi->irq_pending ? 1U : 0U, scsi->dma_pending ? 1U : 0U,
                  scsi->pending_disconnect ? 1U : 0U,
                  (unsigned)(scsi->merlin_ctrl & 0xFFU),
                  scsi->activity_count, scsi->last_was_write ? 1U : 0U)) {
        return false;
    }
    for (uint32_t tid = 0U; tid < WD33C93_MAX_TARGETS; tid++) {
        const ScsiDiskTarget *t = &scsi->targets[tid];
        if (t->attached) {
            if (t->kind == SCSI_DEV_TAPE) {
                if (!send_fmt(sink,
                              "  target%u : kind=tape ro=%u tape_pos=%" PRIu64 " blk=%u bot=%u eom=%u loaded=%u\n",
                              tid, t->read_only ? 1U : 0U,
                              t->tape_pos, t->tape_block_len,
                              t->tape_bot ? 1U : 0U, t->tape_eom ? 1U : 0U,
                              t->tape_loaded ? 1U : 0U)) {
                    return false;
                }
            } else {
                if (!send_fmt(sink,
                              "  target%u : kind=%s ro=%u ovl=%u ovl_blocks=%u blk=%u size=%" PRIu64 "\n",
                              tid, scsi_kind_name(t),
                              t->read_only ? 1U : 0U, t->overlay_enabled ? 1U : 0U,
                              t->overlay_count, t->block_size, t->size_bytes)) {
                    return false;
                }
            }
        }
    }
    {
        uint32_t vme_slots = (board->vme && api->vme_bus_slot_count)
                                 ? api->vme_bus_slot_count(board->vme)
                                 : 0U;
        uint8_t vme_irq_mask = 0U;
        if (board->vme && api->vme_bus_get_slot_info) {
            for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
                VmeSlotInfo info;
                if (api->vme_bus_get_slot_info(board->vme, s, &info) && info.occupied) {
                    vme_irq_mask |= info.pending_irq_mask;
                }
            }
        }
        if (!send_fmt(sink,
                      "  vme     : bus=%s slots=%u irq_mask=0x%02X vme_hp=%u vme_lp=%u\n",
                      board->vme ? "active" : "none",
                      vme_slots,
                      (unsigned)vme_irq_mask,
                      ((board->irq_active_cached & UINT32_C(0x08)) != 0U) ? 1U : 0U,
                      ((board->irq_active_cached & UINT32_C(0x04)) != 0U) ? 1U : 0U)) {
            return false;
        }
        uint32_t cslot = 0U;
        VmeDisplayInfo cdinfo;
        memset(&cdinfo, 0, sizeof(cdinfo));
        if (find_vme_color_display(api, board->vme, &cslot, &cdinfo)) {
            if (!send_fmt(sink,
                          "  color   : slot=%u active=%s size=%ux%u bpp=%u dirty_seq=%u label=%.31s\n",
                          cslot,
                          cdinfo.active ? "true" : "false",
                          cdinfo.width,
                          cdinfo.height,
                          cdinfo.bpp,
                          cdinfo.dirty_seq,
                          cdinfo.label[0] ? cdinfo.label : "Color")) {
                return false;
            }
        } else {
            if (!send_fmt(sink, "  color   : active=false size=0x0 bpp=0\n")) {
                return false;
            }
        }
        if (board->vme && api->vme_framethrower_get_status) {
            FrameThrowerStatus ft;
            memset(&ft, 0, sizeof(ft));
            if (api->vme_framethrower_get_status(board, &ft) && ft.attached) {
                const char *ft_boards_tag = ((ft.main_control & FT_MC_BABY_BACKPLANE) != 0U)
                                                ? "4B" : "1B";
                const char *ft_exec_tag = (ft.latched_mode == FT_EXEC_LLE) ? "lle" : "hle";
                if (!send_fmt(sink,
                              "  ft      : %s mode=%s ccu=%s base=0x%08X %ux%u@%ubpp asq=%s folded=%s fp=0x%08X hle=%" PRIu64 " cyc=%" PRIu64 " haz=%" PRIu64 " vbl=%" PRIu64 "\n",
                              ft_boards_tag, ft_exec_tag,
                              ft.ccu_primary ? "true" : "false", ft.base_addr,
                              ft.width, ft.height, ft.bpp,
                              ft.asq_running ? "run" : "stop",
                              ft.folded_mode ? "true" : "false",
                              ft.frame_pointer, ft.hle_cmds_executed,
                              ft.total_asq_cycles, ft.total_hazards, ft.vblank_count)) {
                    return false;
                }
            }
        }
        if (board->vme && api->vme_ivpv_get_status) {
            IvpvStatusSnapshot pv;
            memset(&pv, 0, sizeof(pv));
            if (api->vme_ivpv_get_status(board, &pv) && pv.present) {
                if (!send_fmt(sink,
                              "  ivpv    : base=0x%08X ctrl=0x%X feat=0x%X irq_st=0x%X mask=0x%X vec=0x%02X idle=%u rpc_st=0x%08X\n",
                              pv.base_addr, pv.ctrl, pv.features,
                              pv.irq_status, pv.irq_mask, (unsigned)pv.irq_vector,
                              pv.idle_count, pv.rpc_status)) {
                    return false;
                }
            }
        }
    }
    return send_fmt(sink, "OK hw\n");
}

static bool find_vme_color_display_head(const IvoryCoreApi *api, const VmeBus *vme,
                                        uint32_t want_flat_head,
                                        uint32_t *out_slot, uint32_t *out_head,
                                        VmeDisplayInfo *out_info) {
    if (!api || !vme || !api->vme_bus_get_display_info) {
        return false;
    }
    uint32_t seen = 0U;
    for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
        for (uint32_t h = 0U; h < 4U; h++) {
            VmeDisplayInfo di;
            memset(&di, 0, sizeof(di));
            if (!api->vme_bus_get_display_info(vme, s, h, &di)) {
                break;
            }
            if (seen == want_flat_head) {
                if (out_slot) *out_slot = s;
                if (out_head) *out_head = h;
                if (out_info) *out_info = di;
                return true;
            }
            seen++;
        }
    }
    return false;
}

static bool handle_cmd_color_dump(const DebugCtlSink *sink, const IvoryCoreApi *api,
                                  const MerlinBoard *board, const char *rest) {
    if (!api) {
        return send_fmt(sink, "ERR color-dump core not loaded\n");
    }
    if (!rest || rest[0] == '\0') {
        return send_fmt(sink, "ERR color-dump requires [head_idx] <path>\n");
    }
    if (!board || !board->vme || !api->vme_bus_render_rgba) {
        return send_fmt(sink, "ERR color-dump no VME bus\n");
    }

    uint32_t want_head = 0U;
    const char *path = rest;
    char tok1[512] = {0};
    char tok2[512] = {0};
    int ntok = sscanf(rest, "%511s %511s", tok1, tok2);
    if (ntok == 2) {
        uint64_t hidx = 0U;
        if (parse_u64_base(tok1, 10, &hidx) && hidx < 4U) {
            want_head = (uint32_t)hidx;
            path = tok2;
        }
    }

    uint32_t cslot = 0U;
    uint32_t chead = 0U;
    VmeDisplayInfo dinfo;
    memset(&dinfo, 0, sizeof(dinfo));
    if (!find_vme_color_display_head(api, board->vme, want_head, &cslot, &chead, &dinfo) ||
        dinfo.width == 0U || dinfo.height == 0U ||
        dinfo.width > 4096U || dinfo.height > 4096U) {
        return send_fmt(sink, "ERR color-dump no color display attached (head=%u)\n", want_head);
    }

    uint32_t pixel_count = dinfo.width * dinfo.height;
    uint32_t *argb = (uint32_t *)malloc((size_t)pixel_count * sizeof(uint32_t));
    if (!argb) {
        return send_fmt(sink, "ERR color-dump out of memory\n");
    }

    if (!api->vme_bus_render_rgba(board->vme, cslot, chead, argb, pixel_count)) {
        free(argb);
        return send_fmt(sink, "ERR color-dump render failed\n");
    }

    size_t row_rgb_len = (size_t)dinfo.width * 3U;
    uint8_t *row_rgb = (uint8_t *)malloc(row_rgb_len);
    if (!row_rgb) {
        free(argb);
        return send_fmt(sink, "ERR color-dump out of memory\n");
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(row_rgb);
        free(argb);
        return send_fmt(sink, "ERR color-dump path=%s status=%d (%s)\n",
                        path, (int)IVORY_ERR_IO, debug_ctl_status_name(IVORY_ERR_IO));
    }

    bool io_ok = (fprintf(fp, "P6\n%u %u\n255\n", dinfo.width, dinfo.height) > 0);
    for (uint32_t y = 0U; y < dinfo.height && io_ok; y++) {
        const uint32_t *src = argb + (size_t)y * (size_t)dinfo.width;
        for (uint32_t x = 0U; x < dinfo.width; x++) {
            uint32_t px = src[x];
            row_rgb[(size_t)x * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
            row_rgb[(size_t)x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
            row_rgb[(size_t)x * 3U + 2U] = (uint8_t)(px & 0xFFU);
        }
        if (fwrite(row_rgb, 1U, row_rgb_len, fp) != row_rgb_len) {
            io_ok = false;
        }
    }

    free(row_rgb);
    free(argb);
    if (fclose(fp) != 0) {
        io_ok = false;
    }
    if (!io_ok) {
        return send_fmt(sink, "ERR color-dump path=%s status=%d (%s)\n",
                        path, (int)IVORY_ERR_IO, debug_ctl_status_name(IVORY_ERR_IO));
    }
    return send_fmt(sink, "OK color-dump path=%s head=%u width=%u height=%u bpp=%u active=%s\n",
                    path, want_head, dinfo.width, dinfo.height, dinfo.bpp,
                    dinfo.active ? "true" : "false");
}

typedef struct DebugCtlLastRpcReply {
    bool     valid;
    uint32_t call_id;
    uint32_t status;
    uint32_t payload_len;
    char     summary[512];
} DebugCtlLastRpcReply;

static DebugCtlLastRpcReply g_last_rpc_reply;

static void debug_ctl_on_rpc_reply(void *user_ctx, uint32_t call_id, uint32_t status,
                                   const uint8_t *payload, uint32_t payload_len) {
    (void)user_ctx;
    g_last_rpc_reply.valid = true;
    g_last_rpc_reply.call_id = call_id;
    g_last_rpc_reply.status = status;
    g_last_rpc_reply.payload_len = payload_len;
    g_last_rpc_reply.summary[0] = '\0';
    if (payload && payload_len >= 4U) {
        size_t pos = 0U;
        size_t out = 0U;
        uint32_t first_u32 = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                             ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
        /* Extract printable ASCII segments for quick inspection */
        int n = snprintf(g_last_rpc_reply.summary, sizeof(g_last_rpc_reply.summary),
                         "u32[0]=%u len=%u text=\"", first_u32, payload_len);
        if (n > 0 && (size_t)n < sizeof(g_last_rpc_reply.summary)) {
            out = (size_t)n;
        }
        while (pos < (size_t)payload_len && out + 3U < sizeof(g_last_rpc_reply.summary)) {
            unsigned char c = payload[pos++];
            if (c >= 0x20U && c < 0x7FU && c != '"') {
                g_last_rpc_reply.summary[out++] = (char)c;
            } else if (c == '\n' || c == '\t') {
                g_last_rpc_reply.summary[out++] = ' ';
            }
        }
        if (out + 2U < sizeof(g_last_rpc_reply.summary)) {
            g_last_rpc_reply.summary[out++] = '"';
            g_last_rpc_reply.summary[out] = '\0';
        }
    }
}

static size_t pv_rpc_append_wire_str(uint8_t *dst, size_t cap, size_t off, const char *s) {
    size_t slen = s ? strlen(s) : 0U;
    size_t padded = (slen + 3U) & ~3U;
    if (off + 4U + padded > cap) {
        return 0U;
    }
    dst[off + 0U] = (uint8_t)(slen & 0xFFU);
    dst[off + 1U] = (uint8_t)((slen >> 8) & 0xFFU);
    dst[off + 2U] = (uint8_t)((slen >> 16) & 0xFFU);
    dst[off + 3U] = (uint8_t)((slen >> 24) & 0xFFU);
    if (slen > 0U) {
        memcpy(dst + off + 4U, s, slen);
    }
    if (padded > slen) {
        memset(dst + off + 4U + slen, 0, padded - slen);
    }
    return off + 4U + padded;
}

static bool handle_cmd_pv_status(const DebugCtlSink *sink, const DebugCtlServer *srv,
                                 const IvoryCoreApi *api, const MerlinBoard *board) {
    if (!api || !board) {
        return send_fmt(sink, "ERR pv-status core not loaded\n");
    }
    IvpvStatusSnapshot pv;
    memset(&pv, 0, sizeof(pv));
    if (api->vme_ivpv_get_status && api->vme_ivpv_get_status(board, &pv) && pv.present) {
        if (!send_fmt(sink,
                      "  ivpv    : base=0x%08X feat=0x%X ctrl=0x%X abs_mouse=%u rpc_en=%u vma_mode=%u irq_st=0x%X mask=0x%X vec=0x%02X idle=%u\n",
                      pv.base_addr, pv.features, pv.ctrl,
                      ((pv.ctrl & PV_CTRL_ABS_MOUSE_EN) != 0U) ? 1U : 0U,
                      ((pv.ctrl & PV_CTRL_RPC_EN) != 0U) ? 1U : 0U,
                      ((pv.ctrl & PV_CTRL_RPC_VMA_MODE) != 0U) ? 1U : 0U,
                      pv.irq_status, pv.irq_mask, (unsigned)pv.irq_vector, pv.idle_count)) {
            return false;
        }
        if (!send_fmt(sink,
                      "  regs    : mouse_xy=0x%08X mouse_btn=0x%08X rpc_chan=0x%08X rpc_st=0x%08X clip_st=0x%08X clip_len=%u\n",
                      pv.mouse_xy, pv.mouse_btn, pv.rpc_chan_pma,
                      pv.rpc_status, pv.clip_status, pv.clip_len)) {
            return false;
        }
    } else {
        if (!send_fmt(sink, "  ivpv    : not attached\n")) {
            return false;
        }
    }
    if (api->vme_ivfb_head_count) {
        uint32_t nh = api->vme_ivfb_head_count(board);
        if (nh > 0U && !send_fmt(sink, "  ivfb    : heads=%u\n", nh)) {
            return false;
        }
    }
    if (srv && srv->pv_rpc_host) {
        PvRpcHostStats ps;
        memset(&ps, 0, sizeof(ps));
        pv_rpc_host_get_stats((const PvRpcHost *)srv->pv_rpc_host, &ps);
        if (!send_fmt(sink,
                      "  rpc     : chan_valid=%s vma_mode=%s fs=%s sidecar=%s(port=%u clients=%u mods=%u) open_files=%u\n",
                      ps.chan_valid ? "true" : "false",
                      ps.vma_mode ? "true" : "false",
                      ps.host_fs_enabled ? "true" : "false",
                      ps.sidecar_listening ? "true" : "false",
                      (unsigned)ps.sidecar_tcp_port, ps.sidecar_clients, ps.sidecar_modules,
                      ps.open_files)) {
            return false;
        }
        if (!send_fmt(sink,
                      "  counts  : g2h=%" PRIu64 " h2g=%" PRIu64 " dma_r=%" PRIu64 " dma_w=%" PRIu64 " sandbox_rej=%" PRIu64 "\n",
                      ps.g2h_calls_total, ps.h2g_calls_total,
                      ps.dma_bytes_read, ps.dma_bytes_written, ps.sandbox_rejections)) {
            return false;
        }
    }
    return send_fmt(sink, "OK pv-status present=%s\n", pv.present ? "true" : "false");
}

static bool handle_cmd_ckpt(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu,
                            MerlinBoard *board, IvoryMem *mem, const char *rest) {
    const IvoryCoreApi *api = srv_core_api(srv);
    IvoryCheckpointStore *store = srv->ckpts;
    if (!store) {
        return send_fmt(sink, "ERR ckpt checkpoint store not initialized\n");
    }

    char sub[64] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(sub)) {
        sub[slen++] = *p++;
    }
    sub[slen] = '\0';
    while (*p == ' ' || *p == '\t') {
        p++;
    }

    if (sub[0] == '\0' || strcmp(sub, "take") == 0) {
        uint32_t id = 0U;
        IvoryStatus st = ivory_ckpt_take(store, cpu, mem, board, api,
                                         (*p != '\0') ? p : NULL, false, &id);
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR ckpt take status=%d (%s)\n", (int)st, debug_ctl_status_name(st));
        }
        uint64_t upages = ivory_ckpt_unique_pages(store);
        uint64_t mbytes = ivory_ckpt_memory_bytes(store);
        return send_fmt(sink, "OK ckpt id=%u instr=%" PRIu64 " unique_pages=%" PRIu64 " mem_kb=%" PRIu64 "\n",
                        id, cpu->instr_count, upages, mbytes / 1024U);
    }

    if (strcmp(sub, "list") == 0) {
        for (uint32_t i = 0U; i < store->count; i++) {
            const IvoryCheckpoint *ck = store->items[i];
            if (!ck) {
                continue;
            }
            if (!send_fmt(sink, "  id=%u instr=%" PRIu64 " pinned=%s label=%s\n",
                          ck->id, ck->instr_count, ck->pinned ? "true" : "false",
                          ck->label[0] != '\0' ? ck->label : "-")) {
                return false;
            }
        }
        uint64_t upages = ivory_ckpt_unique_pages(store);
        uint64_t mbytes = ivory_ckpt_memory_bytes(store);
        return send_fmt(sink,
                        "OK ckpt count=%u unique_pages=%" PRIu64 " mem_kb=%" PRIu64
                        " max=%u ttl=%" PRIu64 " interval=%" PRIu64 "\n",
                        store->count, upages, mbytes / 1024U,
                        store->max_checkpoints, store->ttl_seconds, store->auto_interval);
    }

    if (strcmp(sub, "config") == 0) {
        uint32_t max_ck = store->max_checkpoints;
        uint64_t ttl_s = store->ttl_seconds;
        uint64_t interval = store->auto_interval;
        char tok[64];
        char val[64];
        while (*p != '\0') {
            int nread = 0;
            if (sscanf(p, "%63s %63s%n", tok, val, &nread) != 2) {
                return send_fmt(sink, "ERR ckpt config invalid args '%s'\n", p);
            }
            uint64_t num = 0U;
            if (!parse_u64_base(val, 0, &num)) {
                return send_fmt(sink, "ERR ckpt config invalid value '%s'\n", val);
            }
            if (strcmp(tok, "interval") == 0) {
                interval = num;
            } else if (strcmp(tok, "max") == 0) {
                max_ck = (uint32_t)num;
            } else if (strcmp(tok, "ttl") == 0) {
                ttl_s = num;
            } else {
                return send_fmt(sink, "ERR ckpt config unknown key '%s'\n", tok);
            }
            p += nread;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
        }
        ivory_ckpt_configure(store, max_ck, ttl_s, interval);
        return send_fmt(sink, "OK ckpt config max=%u ttl=%" PRIu64 " interval=%" PRIu64 "\n",
                        store->max_checkpoints, store->ttl_seconds, store->auto_interval);
    }

    if (strcmp(sub, "purge") == 0) {
        uint64_t age_s = 0U;
        if (!parse_u64_base(p, 0, &age_s)) {
            return send_fmt(sink, "ERR ckpt purge invalid age '%s'\n", p);
        }
        uint32_t purged = ivory_ckpt_purge_older_than(store, age_s);
        return send_fmt(sink, "OK ckpt purged=%u remaining=%u\n", purged, store->count);
    }

    if (strcmp(sub, "pin") == 0 || strcmp(sub, "unpin") == 0) {
        uint64_t id = 0U;
        if (!parse_u64_base(p, 0, &id) || id > UINT32_MAX) {
            return send_fmt(sink, "ERR ckpt %s invalid id '%s'\n", sub, p);
        }
        bool pin_val = (strcmp(sub, "pin") == 0);
        if (!ivory_ckpt_pin(store, (uint32_t)id, pin_val)) {
            return send_fmt(sink, "ERR ckpt id %" PRIu64 " not found\n", id);
        }
        return send_fmt(sink, "OK ckpt pin id=%u pinned=%s\n", (unsigned)id, pin_val ? "true" : "false");
    }

    if (strcmp(sub, "del") == 0) {
        uint64_t id = 0U;
        if (!parse_u64_base(p, 0, &id) || id > UINT32_MAX) {
            return send_fmt(sink, "ERR ckpt del invalid id '%s'\n", p);
        }
        if (!ivory_ckpt_delete(store, (uint32_t)id)) {
            return send_fmt(sink, "ERR ckpt id %" PRIu64 " not found\n", id);
        }
        return send_fmt(sink, "OK ckpt del id=%u remaining=%u\n", (unsigned)id, store->count);
    }

    if (strcmp(sub, "clear") == 0) {
        bool inc_pinned = (strcmp(p, "all") == 0);
        uint32_t cleared = ivory_ckpt_clear(store, inc_pinned);
        return send_fmt(sink, "OK ckpt cleared=%u remaining=%u\n", cleared, store->count);
    }

    return send_fmt(sink, "ERR ckpt unknown subcommand '%s'\n", sub);
}

static bool handle_cmd_watch(const DebugCtlSink *sink, const IvoryCoreApi *api, IvoryMem *mem, const char *rest) {
    if (!api || !mem) {
        return send_fmt(sink, "ERR watch core/memory not ready\n");
    }
    char tok1[64] = {0};
    char tok2[64] = {0};
    int ntok = sscanf(rest, "%63s %63s", tok1, tok2);
    if (ntok < 1 || strcmp(tok1, "list") == 0) {
        for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
            if (mem->watchpoints[i].active) {
                if (!send_fmt(sink, "  wp[%u] kind=%s addr=0x%08X\n",
                              i, mem->watchpoints[i].is_vma ? "vma" : "pma",
                              mem->watchpoints[i].addr)) {
                    return false;
                }
            }
        }
        return send_fmt(sink, "OK watch count=%u\n", mem->num_watchpoints);
    }
    if (strcmp(tok1, "clear") == 0) {
        if (ntok < 2) {
            (void)api->ivory_mem_watch_clear(mem, -1);
            return send_fmt(sink, "OK watch cleared count=%u\n", mem->num_watchpoints);
        }
        uint64_t idx = 0U;
        if (!parse_u64_base(tok2, 0, &idx) || idx >= IVORY_MAX_WATCHPOINTS) {
            return send_fmt(sink, "ERR watch clear invalid idx '%s'\n", tok2);
        }
        if (!api->ivory_mem_watch_clear(mem, (int)idx)) {
            return send_fmt(sink, "ERR watch idx=%u not active\n", (unsigned)idx);
        }
        return send_fmt(sink, "OK watch cleared idx=%u count=%u\n", (unsigned)idx, mem->num_watchpoints);
    }
    if (strcmp(tok1, "pma") == 0 || strcmp(tok1, "vma") == 0) {
        uint32_t addr = 0U;
        if (ntok < 2 || !parse_hex_vma(tok2, &addr)) {
            return send_fmt(sink, "ERR watch %s invalid addr '%s'\n", tok1, tok2);
        }
        bool is_vma = (strcmp(tok1, "vma") == 0);
        uint32_t idx = 0U;
        if (!api->ivory_mem_watch_add(mem, is_vma, addr, &idx)) {
            return send_fmt(sink, "ERR watch table full (max %u)\n", IVORY_MAX_WATCHPOINTS);
        }
        return send_fmt(sink, "OK watch idx=%u kind=%s addr=0x%08X count=%u\n",
                        idx, tok1, addr, mem->num_watchpoints);
    }
    return send_fmt(sink, "ERR watch expected pma|vma|list|clear\n");
}

IvoryStatus scsi_overlay_reset(DebugCtlServer *srv, MerlinBoard *board,
                               uint8_t target_id, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api || !board || target_id >= WD33C93_MAX_TARGETS) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "invalid arguments or core unavailable");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    const ScsiDiskTarget *t = &board->scsi.targets[target_id];
    if (!t->attached || !t->overlay_enabled) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "target %u does not have an active COW overlay",
                     (unsigned)target_id);
        }
        return IVORY_ERR_INVALID_ARG;
    }
    if (!api->scsi_wd33c93_import_overlay) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "scsi_wd33c93_import_overlay unavailable in core");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    IvoryStatus st = api->scsi_wd33c93_import_overlay(&board->scsi, target_id, NULL, 0U);
    if (st != IVORY_OK && err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "import_overlay reset failed (status %d)", (int)st);
    }
    return st;
}

IvoryStatus scsi_overlay_commit_to_base(DebugCtlServer *srv, MerlinBoard *board,
                                        uint8_t target_id, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api || !board || target_id >= WD33C93_MAX_TARGETS) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "invalid arguments or core unavailable");
        }
        return IVORY_ERR_INVALID_ARG;
    }
    const ScsiDiskTarget *t = &board->scsi.targets[target_id];
    if (!t->attached || !t->overlay_enabled) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "target %u does not have an active COW overlay",
                     (unsigned)target_id);
        }
        return IVORY_ERR_INVALID_ARG;
    }
    if (srv->scsi_base_paths[target_id][0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "base image path unknown for target %u",
                     (unsigned)target_id);
        }
        return IVORY_ERR_INVALID_ARG;
    }
    if (!api->scsi_wd33c93_export_overlay || !api->scsi_wd33c93_detach_target ||
        !api->scsi_wd33c93_attach_disk_overlay || !api->scsi_wd33c93_import_overlay) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "required SCSI overlay API unavailable in core");
        }
        return IVORY_ERR_INVALID_ARG;
    }

    char base_path[512];
    char ovl_path[512];
    snprintf(base_path, sizeof(base_path), "%s", srv->scsi_base_paths[target_id]);
    snprintf(ovl_path, sizeof(ovl_path), "%s", srv->scsi_overlay_paths[target_id]);

    ScsiOverlayBlock *blocks = NULL;
    uint32_t count = 0U;
    uint32_t backing_stride = (uint32_t)board->scsi.targets[target_id].backing_stride;
    IvoryStatus st = api->scsi_wd33c93_export_overlay(&board->scsi, target_id, &blocks, &count);
    if (st != IVORY_OK) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "export_overlay failed (status %d)", (int)st);
        }
        return st;
    }

    api->scsi_wd33c93_detach_target(&board->scsi, target_id);

    IvoryStatus write_st = IVORY_OK;
    if (count > 0U) {
        FILE *fp = fopen(base_path, "r+b");
        if (!fp) {
            write_st = IVORY_ERR_IO;
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "failed to open base image '%s' r+b: %s",
                         base_path, strerror(errno));
            }
        } else {
            for (uint32_t i = 0U; i < count; i++) {
                uint64_t stride = (backing_stride >= blocks[i].block_size)
                                      ? (uint64_t)backing_stride
                                      : (uint64_t)blocks[i].block_size;
                uint64_t off = (uint64_t)blocks[i].lba * stride;
                if (blocks[i].block_size > 0U && blocks[i].data != NULL) {
                    if (!emu_pwrite(fp, blocks[i].data, (size_t)blocks[i].block_size, off)) {
                        write_st = IVORY_ERR_IO;
                        if (err_buf && err_cap > 0U) {
                            snprintf(err_buf, err_cap,
                                     "emu_pwrite failed at LBA %" PRIu64 " (off=%" PRIu64 ")",
                                     blocks[i].lba, off);
                        }
                        break;
                    }
                }
            }
            if (fflush(fp) != 0 && write_st == IVORY_OK) {
                write_st = IVORY_ERR_IO;
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "fflush failed on '%s'", base_path);
                }
            }
            if (fclose(fp) != 0 && write_st == IVORY_OK) {
                write_st = IVORY_ERR_IO;
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "fclose failed on '%s'", base_path);
                }
            }
        }
    }

    const char *ovl_arg = (ovl_path[0] != '\0') ? ovl_path : NULL;
    IvoryStatus reattach_st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, target_id,
                                                                     base_path, ovl_arg);
    if (reattach_st == IVORY_OK) {
        snprintf(srv->scsi_base_paths[target_id], sizeof(srv->scsi_base_paths[target_id]),
                 "%s", base_path);
        snprintf(srv->scsi_overlay_paths[target_id], sizeof(srv->scsi_overlay_paths[target_id]),
                 "%s", ovl_path);
        if (write_st == IVORY_OK) {
            (void)api->scsi_wd33c93_import_overlay(&board->scsi, target_id, NULL, 0U);
        }
    } else if (write_st == IVORY_OK) {
        write_st = reattach_st;
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "re-attach overlay failed (status %d)", (int)reattach_st);
        }
    }

    if (blocks) {
        if (api->scsi_wd33c93_free_overlay_blocks) {
            api->scsi_wd33c93_free_overlay_blocks(blocks, count);
        } else {
            for (uint32_t i = 0U; i < count; i++) {
                free(blocks[i].data);
            }
            free(blocks);
        }
    }
    return write_st;
}

static bool handle_cmd_scsi(const DebugCtlSink *sink, DebugCtlServer *srv, MerlinBoard *board, const char *rest) {
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api) {
        return send_fmt(sink, "ERR scsi core api unavailable\n");
    }

    char sub[32] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(sub)) {
        sub[slen++] = *p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    if (sub[0] == '\0' || strcmp(sub, "list") == 0) {
        uint32_t count = 0U;
        for (uint32_t tid = 0U; tid < WD33C93_MAX_TARGETS; tid++) {
            const ScsiDiskTarget *t = &board->scsi.targets[tid];
            if (!t->attached) {
                continue;
            }
            count++;
            if (t->kind == SCSI_DEV_TAPE) {
                if (!send_fmt(sink,
                              "  target%u : kind=tape ro=%u tape_pos=%" PRIu64 " blk=%u bot=%u eom=%u loaded=%u\n",
                              tid, t->read_only ? 1U : 0U,
                              t->tape_pos, t->tape_block_len,
                              t->tape_bot ? 1U : 0U, t->tape_eom ? 1U : 0U,
                              t->tape_loaded ? 1U : 0U)) {
                    return false;
                }
            } else {
                if (!send_fmt(sink,
                              "  target%u : kind=%s ro=%u ovl=%u ovl_blocks=%u blk=%u size=%" PRIu64 "\n",
                              tid, scsi_kind_name(t),
                              t->read_only ? 1U : 0U, t->overlay_enabled ? 1U : 0U,
                              t->overlay_count, t->block_size, t->size_bytes)) {
                    return false;
                }
            }
        }
        return send_fmt(sink, "OK scsi targets=%u\n", count);
    }

    if (strcmp(sub, "detach") == 0) {
        uint64_t tid = 0U;
        char stid[32] = {0};
        if (sscanf(p, "%31s", stid) != 1 || !parse_u64_base(stid, 10, &tid) || tid > 6U) {
            return send_fmt(sink, "ERR scsi detach requires target id 0..6\n");
        }
        if (!board->scsi.targets[tid].attached) {
            return send_fmt(sink, "ERR scsi target %u is not attached\n", (unsigned)tid);
        }
        if (!api->scsi_wd33c93_detach_target) {
            return send_fmt(sink, "ERR scsi_wd33c93_detach_target unavailable in core\n");
        }
        api->scsi_wd33c93_detach_target(&board->scsi, (uint8_t)tid);
        srv->scsi_base_paths[tid][0] = '\0';
        srv->scsi_overlay_paths[tid][0] = '\0';
        sdl_console_set_media_label(&board->console, (uint8_t)tid, NULL);
        return send_fmt(sink, "OK scsi detach target=%u\n", (unsigned)tid);
    }

    if (strcmp(sub, "reset-overlay") == 0) {
        uint64_t tid = 0U;
        char stid[32] = {0};
        if (sscanf(p, "%31s", stid) != 1 || !parse_u64_base(stid, 10, &tid) || tid > 6U) {
            return send_fmt(sink, "ERR scsi reset-overlay requires target id 0..6\n");
        }
        char err_buf[256] = {0};
        IvoryStatus st = scsi_overlay_reset(srv, board, (uint8_t)tid, err_buf, sizeof(err_buf));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR scsi reset-overlay %s\n",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        }
        return send_fmt(sink, "OK scsi reset-overlay target=%u\n", (unsigned)tid);
    }

    if (strcmp(sub, "commit") == 0) {
        uint64_t tid = 0U;
        char stid[32] = {0};
        if (sscanf(p, "%31s", stid) != 1 || !parse_u64_base(stid, 10, &tid) || tid > 6U) {
            return send_fmt(sink, "ERR scsi commit requires target id 0..6\n");
        }
        uint32_t dirty_before = board->scsi.targets[tid].overlay_count;
        char err_buf[256] = {0};
        IvoryStatus st = scsi_overlay_commit_to_base(srv, board, (uint8_t)tid, err_buf, sizeof(err_buf));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR scsi commit %s\n",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        }
        return send_fmt(sink, "OK scsi commit target=%u committed=%u\n",
                        (unsigned)tid, dirty_before);
    }

    if (strcmp(sub, "attach") == 0) {
        char stid[32] = {0};
        char skind[32] = {0};
        char spath[512] = {0};
        char smode[528] = {0};
        int n = sscanf(p, "%31s %31s %511s %527s", stid, skind, spath, smode);
        uint64_t tid = 0U;
        if (n < 3 || !parse_u64_base(stid, 10, &tid) || tid > 6U) {
            return send_fmt(sink,
                            "ERR scsi attach usage: scsi attach <0..6> <disk|cdrom|tape> <path> [ro|rw|overlay[=<ovl>]]\n");
        }

        const char *ovl_path = NULL;
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (strcmp(skind, "disk") == 0) {
            if (n < 4 || strcmp(smode, "ro") == 0) {
                st = api->scsi_wd33c93_attach_disk(&board->scsi, (uint8_t)tid, spath, true);
            } else if (strcmp(smode, "rw") == 0) {
                st = api->scsi_wd33c93_attach_disk(&board->scsi, (uint8_t)tid, spath, false);
            } else if (strcmp(smode, "overlay") == 0) {
                st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, (uint8_t)tid, spath, NULL);
            } else if (strncmp(smode, "overlay=", 8U) == 0 && smode[8] != '\0') {
                ovl_path = smode + 8;
                st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, (uint8_t)tid, spath, ovl_path);
            } else {
                return send_fmt(sink, "ERR scsi invalid disk mode '%s'\n", smode);
            }
        } else if (strcmp(skind, "cdrom") == 0) {
            st = api->scsi_wd33c93_attach_cdrom(&board->scsi, (uint8_t)tid, spath);
        } else if (strcmp(skind, "tape") == 0) {
            bool ro = (n >= 4 && strcmp(smode, "ro") == 0);
            if (n >= 4 && !ro && strcmp(smode, "rw") != 0) {
                return send_fmt(sink, "ERR scsi invalid tape mode '%s'\n", smode);
            }
            st = api->scsi_wd33c93_attach_tape(&board->scsi, (uint8_t)tid, spath, ro);
        } else {
            return send_fmt(sink, "ERR scsi unknown kind '%s' (disk|cdrom|tape)\n", skind);
        }

        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR scsi attach target=%u status=%d (%s)\n",
                            (unsigned)tid, (int)st, debug_ctl_status_name(st));
        }
        snprintf(srv->scsi_base_paths[tid], sizeof(srv->scsi_base_paths[tid]), "%s", spath);
        if (ovl_path) {
            size_t olen = strlen(ovl_path);
            if (olen >= sizeof(srv->scsi_overlay_paths[tid])) {
                olen = sizeof(srv->scsi_overlay_paths[tid]) - 1U;
            }
            memcpy(srv->scsi_overlay_paths[tid], ovl_path, olen);
            srv->scsi_overlay_paths[tid][olen] = '\0';
        } else {
            srv->scsi_overlay_paths[tid][0] = '\0';
        }
        if (strcmp(skind, "cdrom") == 0 || strcmp(skind, "tape") == 0) {
            sdl_console_set_media_label(&board->console, (uint8_t)tid, spath);
        }
        return send_fmt(sink, "OK scsi attach target=%u kind=%s blk=%u size=%" PRIu64 "\n",
                        (unsigned)tid, scsi_kind_name(&board->scsi.targets[tid]),
                        board->scsi.targets[tid].block_size, board->scsi.targets[tid].size_bytes);
    }

    return send_fmt(sink, "ERR unknown scsi subcommand '%s'\n", sub);
}

static const char *fep_img_format_name(FepImageFormat fmt) {
    switch (fmt) {
    case FEP_IMG_XL1200_FEPFS:   return "xl1200-fepfs";
    case FEP_IMG_MACIVORY_FEPFS: return "macivory-fepfs";
    case FEP_IMG_SIMH_TAP:       return "simh-tap";
    case FEP_IMG_BLANK_1280B:    return "blank-1280b";
    case FEP_IMG_MACIVORY_APM:   return "macivory-apm";
    case FEP_IMG_MACIVORY_HFS:   return "macivory-hfs";
    case FEP_IMG_MISTER_VHD:     return "mister-vhd";
    default:                     return "unknown";
    }
}

static bool handle_cmd_disk(const DebugCtlSink *sink, const char *rest) {
    char sub[32] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(sub)) {
        sub[slen++] = *p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    if (strcmp(sub, "create-fepfs") == 0) {
        char path[512] = {0};
        char smb[32] = {0};
        uint64_t size_mb = 0U;
        if (sscanf(p, "%511s %31s", path, smb) != 2 || !parse_u64_base(smb, 10, &size_mb) || size_mb == 0U) {
            return send_fmt(sink, "ERR disk create-fepfs usage: disk create-fepfs <path> <size_mb>\n");
        }
        char err_buf[256] = {0};
        IvoryStatus st = fep_tools_create_fepfs(path, size_mb, err_buf, sizeof(err_buf));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR disk create-fepfs %s\n",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        }
        return send_fmt(sink, "OK disk create-fepfs path=%s size_mb=%" PRIu64 "\n", path, size_mb);
    }

    if (strcmp(sub, "info") == 0) {
        char path[512] = {0};
        if (sscanf(p, "%511s", path) != 1) {
            return send_fmt(sink, "ERR disk info usage: disk info <path>\n");
        }
        FepImageInfo info;
        char err_buf[256] = {0};
        IvoryStatus st = fep_tools_probe(path, &info, err_buf, sizeof(err_buf));
        if (st != IVORY_OK) {
            return send_fmt(sink, "ERR disk info %s\n",
                            err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        }
        if (!send_fmt(sink,
                      "  format=%s file_bytes=%" PRIu64 " total_pages=%" PRIu64
                      " geom=%ux%ux%u root_dir_dpn=%u fep_dpn=%u\n",
                      fep_img_format_name(info.format), info.file_bytes, info.total_pages,
                      info.cylinders, info.heads, info.pages_per_track,
                      info.root_dir_dpn, info.fep_dpn)) {
            return false;
        }
        for (size_t i = 0U; i < info.num_entries; i++) {
            const FepDirEntryInfo *e = &info.entries[i];
            if (!send_fmt(sink, "  entry[%zu] : %s.%s;%u bytes=%u dpn=%u pages=%u\n",
                          i, e->name, e->type, e->version,
                          e->byte_length, e->first_dpn, e->page_count)) {
                return false;
            }
        }
        return send_fmt(sink, "OK disk info format=%s entries=%zu\n",
                        fep_img_format_name(info.format), info.num_entries);
    }

    return send_fmt(sink, "ERR disk expected create-fepfs|info\n");
}

static bool handle_cmd_serial(const DebugCtlSink *sink, DebugCtlServer *srv, const char *rest) {
    Xl1200SerialHost *sh = (Xl1200SerialHost *)srv->serial_host;
    if (!sh) {
        return send_fmt(sink, "ERR serial host backend not initialized\n");
    }

    char schan[32] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(schan)) {
        schan[slen++] = *p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    if (schan[0] == '\0' || strcmp(schan, "status") == 0) {
        for (uint8_t ch = 0U; ch < XL1200_SERIAL_NUM_CHANNELS; ch++) {
            Xl1200SerialChannelStatus st;
            serial_host_get_status(sh, ch, &st);
            if (!send_fmt(sink,
                          "  ch=%c mode=%u connected=%s port=%u modem=0x%02X tx=%" PRIu64 " rx=%" PRIu64 " spec=%s\n",
                          ch == 0U ? 'a' : 'b', (unsigned)st.mode,
                          st.connected ? "true" : "false", (unsigned)st.bound_port,
                          (unsigned)st.dcd_cts_dsr, st.tx_bytes, st.rx_bytes,
                          st.spec[0] != '\0' ? st.spec : "none")) {
                return false;
            }
        }
        return send_fmt(sink, "OK serial\n");
    }

    uint8_t ch = 0U;
    if (strcmp(schan, "a") == 0 || strcmp(schan, "A") == 0 || strcmp(schan, "0") == 0) {
        ch = 0U;
    } else if (strcmp(schan, "b") == 0 || strcmp(schan, "B") == 0 || strcmp(schan, "1") == 0) {
        ch = 1U;
    } else {
        return send_fmt(sink, "ERR serial channel must be a|b|status\n");
    }

    if (*p == '\0') {
        Xl1200SerialChannelStatus st;
        serial_host_get_status(sh, ch, &st);
        return send_fmt(sink,
                        "OK serial ch=%c mode=%u connected=%s port=%u modem=0x%02X tx=%" PRIu64 " rx=%" PRIu64 " spec=%s\n",
                        ch == 0U ? 'a' : 'b', (unsigned)st.mode,
                        st.connected ? "true" : "false", (unsigned)st.bound_port,
                        (unsigned)st.dcd_cts_dsr, st.tx_bytes, st.rx_bytes,
                        st.spec[0] != '\0' ? st.spec : "none");
    }

    char err_buf[256] = {0};
    if (!serial_host_configure(sh, ch, p, err_buf, sizeof(err_buf))) {
        return send_fmt(sink, "ERR serial %s\n", err_buf[0] != '\0' ? err_buf : "configure failed");
    }
    Xl1200SerialChannelStatus st;
    serial_host_get_status(sh, ch, &st);
    return send_fmt(sink, "OK serial ch=%c mode=%u port=%u spec=%s\n",
                    ch == 0U ? 'a' : 'b', (unsigned)st.mode,
                    (unsigned)st.bound_port, st.spec[0] != '\0' ? st.spec : "none");
}

static bool handle_cmd_keymap(const DebugCtlSink *sink, MerlinBoard *board, const char *rest) {
    char sub[32] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(sub)) {
        sub[slen++] = *p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    if (sub[0] == '\0' || strcmp(sub, "status") == 0) {
        IvoryKeymapId cur = (IvoryKeymapId)sdl_console_get_keymap(&board->console);
        const IvoryKeymapInfo *info = ivory_keymap_info(cur);
        return send_fmt(sink, "OK keymap id=%s tag=%s name=%s\n",
                        info ? info->cli_name : "unknown",
                        info ? info->badge_tag : "?",
                        info ? info->display_name : "unknown");
    }

    if (strcmp(sub, "list") == 0) {
        for (uint32_t i = 0U; i < (uint32_t)IVORY_KEYMAP_COUNT; i++) {
            const IvoryKeymapInfo *info = ivory_keymap_info((IvoryKeymapId)i);
            if (info && !send_fmt(sink, "  %-12s [%-4s] %s\n",
                                  info->cli_name, info->badge_tag, info->display_name)) {
                return false;
            }
        }
        return send_fmt(sink, "OK keymap count=%u\n", (unsigned)IVORY_KEYMAP_COUNT);
    }

    if (strcmp(sub, "set") == 0) {
        char kname[64] = {0};
        size_t klen = 0U;
        while (*p != '\0' && !isspace((unsigned char)*p) && klen + 1U < sizeof(kname)) {
            kname[klen++] = *p++;
        }
        IvoryKeymapId kid = IVORY_KEYMAP_XL1200;
        if (kname[0] == '\0' || !ivory_keymap_parse_name(kname, &kid)) {
            return send_fmt(sink, "ERR unknown keymap '%s'\n", kname);
        }
        sdl_console_set_keymap(&board->console, (uint32_t)kid);
        const IvoryKeymapInfo *info = ivory_keymap_info(kid);
        return send_fmt(sink, "OK keymap id=%s tag=%s\n",
                        info ? info->cli_name : "unknown",
                        info ? info->badge_tag : "?");
    }

    return send_fmt(sink, "ERR keymap expected status|list|set <name>\n");
}

static bool send_audio_status_reply(const DebugCtlSink *sink, Xl1200Audio *audio,
                                    const MerlinBoard *board) {
    if (!audio) {
        uint8_t slb_vol = board ? board->console.slb_volume : XL1200_SLB_VOLUME_DEFAULT;
        bool spk = board ? board->console.speaker_bit : false;
        return send_fmt(sink,
                        "OK audio enabled=false device_open=false muted=false silenced=true"
                        " volume=0 slb_vol=%u hw_en=%u freq_hi=0 transitions=0"
                        " wav=false wav_samples=0 driver=none\n",
                        (unsigned)slb_vol, spk ? 1U : 0U);
    }
    Xl1200AudioStatus st;
    sdl_audio_get_status(audio, &st);
    return send_fmt(sink,
                    "OK audio enabled=%s device_open=%s muted=%s silenced=%s"
                    " volume=%u slb_vol=%u hw_en=%u freq_hi=%u transitions=%" PRIu64
                    " wav=%s wav_samples=%" PRIu64 " driver=%.63s\n",
                    st.enabled ? "true" : "false",
                    st.device_open ? "true" : "false",
                    st.muted ? "true" : "false",
                    st.silenced ? "true" : "false",
                    (unsigned)st.host_volume,
                    (unsigned)st.slb_volume,
                    st.hw_enabled ? 1U : 0U,
                    st.hw_freq_hi ? 1U : 0U,
                    st.transition_count,
                    st.wav_active ? "true" : "false",
                    st.wav_samples,
                    st.driver_name[0] ? st.driver_name : "none");
}

static bool handle_cmd_audio(const DebugCtlSink *sink, DebugCtlServer *srv,
                             const MerlinBoard *board, const char *rest) {
    char sub[32] = {0};
    const char *p = rest;
    size_t slen = 0U;
    while (*p != '\0' && !isspace((unsigned char)*p) && slen + 1U < sizeof(sub)) {
        sub[slen++] = *p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    Xl1200Audio *audio = (srv && srv->audio_host) ? (Xl1200Audio *)srv->audio_host : NULL;
    if (sub[0] == '\0' || strcmp(sub, "status") == 0) {
        return send_audio_status_reply(sink, audio, board);
    }
    if (!audio) {
        return send_fmt(sink, "ERR audio host audio not initialized\n");
    }

    if (strcmp(sub, "on") == 0) {
        sdl_audio_set_enabled(audio, true);
        return send_audio_status_reply(sink, audio, board);
    }
    if (strcmp(sub, "off") == 0) {
        sdl_audio_set_enabled(audio, false);
        return send_audio_status_reply(sink, audio, board);
    }
    if (strcmp(sub, "mute") == 0) {
        sdl_audio_set_muted(audio, true);
        return send_audio_status_reply(sink, audio, board);
    }
    if (strcmp(sub, "unmute") == 0) {
        sdl_audio_set_muted(audio, false);
        return send_audio_status_reply(sink, audio, board);
    }
    if (strcmp(sub, "volume") == 0) {
        char sval[32] = {0};
        uint64_t vol = 0U;
        if (sscanf(p, "%31s", sval) != 1 || !parse_u64_base(sval, 10, &vol) || vol > 100U) {
            return send_fmt(sink, "ERR audio volume expected integer 0..100\n");
        }
        sdl_audio_set_volume(audio, (uint8_t)vol);
        return send_audio_status_reply(sink, audio, board);
    }
    if (strcmp(sub, "test") == 0) {
        uint32_t dur_ms = XL1200_AUDIO_TEST_BEEP_MS;
        if (*p != '\0') {
            char sm[32] = {0};
            uint64_t parsed = 0U;
            if (sscanf(p, "%31s", sm) != 1 || !parse_u64_base(sm, 10, &parsed) ||
                parsed == 0U || parsed > 5000U) {
                return send_fmt(sink, "ERR audio test expected duration 1..5000 ms\n");
            }
            dur_ms = (uint32_t)parsed;
        }
        sdl_audio_test_beep(audio, dur_ms);
        return send_fmt(sink, "OK audio test duration_ms=%u\n", (unsigned)dur_ms);
    }

    return send_fmt(sink, "ERR audio expected on|off|mute|unmute|volume <0..100>|test [ms]|status\n");
}

/* ========================================================================== *
 * FrameThrower (Photon Rev 2) Live Debug Command Family (`ft ...`)           *
 * ========================================================================== */

static const char *ft_policy_name(FrameThrowerMode m) {
    switch (m) {
    case FT_MODE_HLE: return "hle";
    case FT_MODE_LLE: return "lle";
    default:          return "auto";
    }
}

static const char *ft_exec_name(FrameThrowerExecMode m) {
    return (m == FT_EXEC_LLE) ? "LLE" : "HLE";
}

static const char *ft_run_state_name(FrameThrowerRunState s) {
    switch (s) {
    case FT_RUN_HALTED:      return "HALTED";
    case FT_RUN_RUNNING:     return "RUNNING";
    case FT_RUN_IDLE_PARK:   return "IDLE_PARK";
    case FT_RUN_P3_WAIT_RX:  return "P3_WAIT_RX";
    case FT_RUN_P3_WAIT_TX:  return "P3_WAIT_TX";
    case FT_RUN_VSYNC_WAIT:  return "VSYNC_WAIT";
    case FT_RUN_SINGLE_STEP: return "SINGLE_STEP";
    case FT_RUN_STALLED:     return "STALLED";
    default:                 return "UNKNOWN";
    }
}

static const char *ft_hazard_name(FrameThrowerHazardKind k) {
    switch (k) {
    case FT_HAZARD_NONE:                       return "NONE";
    case FT_HAZARD_READ_FIFO_UNDERFLOW:        return "READ_FIFO_UNDERFLOW";
    case FT_HAZARD_READ_FIFO_OVERFLOW:         return "READ_FIFO_OVERFLOW";
    case FT_HAZARD_SLOW_LOCAL_BACK_TO_BACK:    return "SLOW_LOCAL_BACK_TO_BACK";
    case FT_HAZARD_LOCAL_READ_AFTER_MEM_READ:  return "LOCAL_READ_AFTER_MEM_READ";
    case FT_HAZARD_DIV_DURING_ABORT:           return "DIV_DURING_ABORT";
    case FT_HAZARD_NO_PREEMPT_TOO_LONG:        return "NO_PREEMPT_TOO_LONG";
    case FT_HAZARD_FIFO_PUSH_POP_TIMING:       return "FIFO_PUSH_POP_TIMING";
    case FT_HAZARD_DP_ADDR_GEN_DURING_RAS:     return "DP_ADDR_GEN_DURING_RAS";
    case FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT: return "INTERBOARD_WITH_NO_PREEMPT";
    case FT_HAZARD_CALL_STACK_OVERFLOW:        return "CALL_STACK_OVERFLOW";
    case FT_HAZARD_CALL_STACK_UNDERFLOW:       return "CALL_STACK_UNDERFLOW";
    case FT_HAZARD_ILLEGAL_DELAY_SLOT:         return "ILLEGAL_DELAY_SLOT";
    case FT_HAZARD_P3_FIFO_OVERFLOW:           return "P3_FIFO_OVERFLOW";
    case FT_HAZARD_P3_FIFO_UNDERFLOW:          return "P3_FIFO_UNDERFLOW";
    case FT_HAZARD_P3_DEADLOCK:                return "P3_DEADLOCK";
    case FT_HAZARD_DP_CONFIG_WHILE_ENABLED:    return "DP_CONFIG_WHILE_ENABLED";
    case FT_HAZARD_UNDECODED_BANK1_OP:         return "UNDECODED_BANK1_OP";
    case FT_HAZARD_POP_DURING_RAS:             return "POP_DURING_RAS";
    default:                                   return "UNKNOWN";
    }
}

static bool ft_str_looks_hex(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        return true;
    }
    for (const char *p = s; *p != '\0'; p++) {
        if ((*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
            return true;
        }
    }
    return false;
}

static bool ft_parse_slot_token(const char *s, uint32_t nboards, uint32_t *out_slot) {
    if (!s || s[0] == '\0' || s[1] != '\0') {
        return false;
    }
    if (s[0] < '0' || s[0] > '3') {
        return false;
    }
    uint32_t sl = (uint32_t)(s[0] - '0');
    if (sl >= nboards) {
        return false;
    }
    *out_slot = sl;
    return true;
}

static bool ft_dump_board_regs(const DebugCtlSink *sink, const FrameThrowerBoardRegs *r) {
    if (!send_fmt(sink,
                  "board[%u]: mc=0x%08X vc=0x%08X ib=0x%08X\n"
                  "  PSU(8136): ca=0x%04X next=0x%04X lvl=%u sp=%u ssr=0x%08X tim=0x%08X\n"
                  "             iea=0x%08X ifa=0x%08X brk=0x%04X ibr=0x%04X ext=0x%02X neut=%u dslot=%u\n"
                  "  IPU(8137): bank=%u psr=0x%08X adr=0x%08X am=0x%08X al=0x%08X flr=0x%08X sar=0x%08X\n",
                  r->slot, r->main_control, r->video_config, r->interboard_ctrl,
                  r->ca, r->next_ca, r->intr_level, r->sp, r->ssr, r->tim,
                  r->iea, r->ifa, r->brk, r->ibr, r->ext_pending,
                  r->neut_next ? 1U : 0U, r->delay_slot ? 1U : 0U,
                  r->bank_sel ? 1U : 0U, r->psr, r->adr, r->am, r->al, r->flr, r->sar)) {
        return false;
    }
    for (uint32_t i = 0U; i < 32U; i += 4U) {
        if (!send_fmt(sink,
                      "    R%02u=%08X R%02u=%08X R%02u=%08X R%02u=%08X\n",
                      i, r->r[i], i + 1U, r->r[i + 1U],
                      i + 2U, r->r[i + 2U], i + 3U, r->r[i + 3U])) {
            return false;
        }
    }
    if (!send_fmt(sink,
                  "    R28P=%08X R29P=%08X R30P=%08X R31P=%08X\n"
                  "  ASQ ASIC : sync_ctrl=0x%08X sync_tim=0x%08X blank_tim=0x%08X bus_comm=0x%08X\n"
                  "             diff=(op0=0x%04X acc=0x%04X op1=0x%04X) dp_addr=(acc=0x%04X inc=0x%04X)\n"
                  "             agen=(op0=0x%08X ctrl=0x%08X op1=0x%08X acc=0x%08X last=0x%08X)\n"
                  "             fg=(inc=0x%08X cur_a=0x%08X nxt_a=0x%08X cur_c=0x%08X nxt_c=0x%08X)\n"
                  "             pmult=(in=0x%08X prod=0x%08X fudge=0x%08X) matte=0x%08X\n"
                  "  DMM[0..7]: %08X %08X %08X %08X %08X %08X %08X %08X\n"
                  "  DP pmask : %08X %08X %08X %08X  alu: %08X %08X %08X %08X\n"
                  "  DP fillA : %08X %08X %08X %08X  fillB: %08X %08X %08X %08X\n"
                  "  DP cfg0-7: %08X %08X %08X %08X %08X %08X %08X %08X\n"
                  "  DP ctrl  : draw=0x%08X src_shift=0x%08X mask_shift=0x%08X\n",
                  r->rp[0], r->rp[1], r->rp[2], r->rp[3],
                  r->sync_control, r->sync_timing, r->blank_timing, r->bus_comm,
                  r->diff_op0, r->diff_acc, r->diff_op1, r->dp_addr_acc, r->dp_addr_inc,
                  r->addr_gen_op0, r->addr_gen_ctrl, r->addr_gen_op1,
                  r->addr_gen_acc, r->addr_gen_last_edge,
                  r->fg_inc, r->fg_curr_addr, r->fg_next_addr,
                  r->fg_curr_count, r->fg_next_count,
                  r->pix_mult_in, r->pix_mult_prod, r->pix_mult_prod_fudged, r->soft_matte_sum,
                  r->display_mem_mode[0], r->display_mem_mode[1],
                  r->display_mem_mode[2], r->display_mem_mode[3],
                  r->display_mem_mode[4], r->display_mem_mode[5],
                  r->display_mem_mode[6], r->display_mem_mode[7],
                  r->dp_plane_mask[0], r->dp_plane_mask[1],
                  r->dp_plane_mask[2], r->dp_plane_mask[3],
                  r->dp_alu[0], r->dp_alu[1], r->dp_alu[2], r->dp_alu[3],
                  r->dp_fill_data_a[0], r->dp_fill_data_a[1],
                  r->dp_fill_data_a[2], r->dp_fill_data_a[3],
                  r->dp_fill_data_b[0], r->dp_fill_data_b[1],
                  r->dp_fill_data_b[2], r->dp_fill_data_b[3],
                  r->dp_config[0], r->dp_config[1], r->dp_config[2], r->dp_config[3],
                  r->dp_config[4], r->dp_config[5], r->dp_config[6], r->dp_config[7],
                  r->dp_draw_ctrl, r->dp_src_shift, r->dp_mask_shift)) {
        return false;
    }
    if (r->fpu_present) {
        if (!send_fmt(sink,
                      "  FPU(34082): run=%u coint=%u pc=0x%04X cr=0x%08X st=0x%08X\n",
                      r->fpu_running ? 1U : 0U, r->fpu_coint ? 1U : 0U,
                      r->fpu_pc, r->fpu_cr, r->fpu_st)) {
            return false;
        }
    }
    return true;
}

static bool handle_cmd_ft(const DebugCtlSink *sink, DebugCtlServer *srv,
                          MerlinBoard *board, const char *rest) {
    const IvoryCoreApi *api = srv_core_api(srv);
    if (!api || !board || !board->vme || !api->vme_framethrower_get_status) {
        return send_fmt(sink, "ERR ft FrameThrower API unavailable\n");
    }

    FrameThrowerStatus st;
    memset(&st, 0, sizeof(st));
    if (!api->vme_framethrower_get_status(board, &st) || !st.attached) {
        return send_fmt(sink, "ERR ft FrameThrower not attached\n");
    }
    uint32_t nboards = (st.num_photons >= 1U && st.num_photons <= FT_NUM_PHOTONS)
                           ? st.num_photons
                           : (((st.main_control & FT_MC_BABY_BACKPLANE) != 0U) ? 4U : 1U);

    char sub[32] = "status";
    const char *p = rest ? rest : "";
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }
    if (*p != '\0') {
        size_t i = 0U;
        while (*p != '\0' && !isspace((unsigned char)*p) && i + 1U < sizeof(sub)) {
            sub[i++] = *p++;
        }
        sub[i] = '\0';
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }
    }

    if (strcmp(sub, "status") == 0) {
        if (!send_fmt(sink,
                      "FrameThrower: boards=%u base=0x%08X %ux%u@%ubpp ccu=%s folded=%s\n"
                      "  mode   : policy=%s latched=%s lle_active=%s asq_run=%s strict=%s fpu=%s ucode_dirty=%s\n"
                      "  regs   : fp=0x%08X bit_fp=0x%08X mc=0x%08X vc=0x%08X mode0=0x%08X dirty_seq=%u\n"
                      "  stats  : cycles=%" PRIu64 " vram_wr=%" PRIu64 " hle_cmds=%" PRIu64
                      " hle_unimpl=%" PRIu64 "(last_op=%u,fp=0x%08X) vbl=%" PRIu64
                      " hazards=%" PRIu64 " switches=%u\n"
                      "  hashes : main=0x%016" PRIX64 " sync=0x%016" PRIX64 " profile=%s\n"
                      "  avp    : mask=0x%02X(ntsc=%u,601=%u,univ=%u) pattern=%u field=%u line=%u frame=%u host=%ux%u\n",
                      nboards, st.base_addr, st.width, st.height, st.bpp,
                      st.ccu_primary ? "true" : "false",
                      st.folded_mode ? "true" : "false",
                      ft_policy_name(st.mode_policy), ft_exec_name(st.latched_mode),
                      st.lle_active ? "true" : "false",
                      st.asq_running ? "true" : "false",
                      st.strict_hazards ? "true" : "false",
                      st.fpu_enabled ? "true" : "false",
                      st.ucode_dirty_since_latch ? "true" : "false",
                      st.frame_pointer, st.bit_frame_pointer,
                      st.main_control, st.video_config, st.mode0, st.dirty_seq,
                      st.total_asq_cycles, st.vram_writes, st.hle_cmds_executed,
                      st.hle_unimpl_count, st.hle_last_unimpl_op, st.hle_last_unimpl_fp,
                      st.vblank_count, st.total_hazards, st.switch_count,
                      st.main_hash, st.sync_hash,
                      st.matched_profile[0] ? st.matched_profile : "-",
                      (unsigned)st.avp_mask,
                      (st.avp_mask & FT_AVP_MASK_NTSC) ? 1U : 0U,
                      (st.avp_mask & FT_AVP_MASK_601) ? 1U : 0U,
                      (st.avp_mask & FT_AVP_MASK_UNIVERSAL) ? 1U : 0U,
                      (unsigned)st.video_pattern,
                      st.avp_field_id, st.avp_scanline_y, st.avp_frame_seq,
                      st.avp_host_w, st.avp_host_h)) {
            return false;
        }
        if (api->vme_framethrower_get_board_status) {
            for (uint32_t s = 0U; s < nboards; s++) {
                FrameThrowerBoardStatus bs;
                memset(&bs, 0, sizeof(bs));
                if (!api->vme_framethrower_get_board_status(board, s, &bs) || !bs.present) {
                    continue;
                }
                if (!send_fmt(sink,
                              "  board[%u]: comp=%u state=%s latched=%s pc=0x%04X(lvl=%u) sp=%u"
                              " cyc=%" PRIu64 " irq=(sync:%" PRIu64 ",fg:%" PRIu64 ",bus:%" PRIu64 ")"
                              " p3=(rx:%u,stall:%u) haz=%" PRIu64
                              " fpu=%s(run=%u,coint=%u,pc=0x%04X)"
                              " hash=(0x%016" PRIX64 ",0x%016" PRIX64 ")\n",
                              bs.slot, bs.component, ft_run_state_name(bs.run_state),
                              ft_exec_name(bs.latched_mode), bs.pc, bs.intr_level, bs.stack_depth,
                              bs.cycle_count, bs.sync_irq_count, bs.ext2_irq_count, bs.ext4_irq_count,
                              bs.p3_rx_depth, bs.p3_tx_stalls, bs.hazard_count,
                              bs.fpu_present ? "on" : "off",
                              bs.fpu_running ? 1U : 0U, bs.fpu_coint ? 1U : 0U, bs.fpu_pc,
                              bs.main_hash, bs.sync_hash)) {
                    return false;
                }
            }
        }
        return send_fmt(sink, "OK ft status\n");
    }

    if (strcmp(sub, "regs") == 0) {
        if (!api->vme_framethrower_get_board_regs) {
            return send_fmt(sink, "ERR ft regs API unavailable\n");
        }
        bool dump_all = false;
        uint32_t slot = 0U;
        if (*p != '\0') {
            char tok[32] = {0};
            if (sscanf(p, "%31s", tok) == 1) {
                if (strcmp(tok, "all") == 0 || strcmp(tok, "*") == 0) {
                    dump_all = true;
                } else if (!ft_parse_slot_token(tok, nboards, &slot)) {
                    return send_fmt(sink, "ERR ft regs invalid slot '%s' (expected 0..%u or all)\n",
                                    tok, nboards - 1U);
                }
            }
        }
        uint32_t s_lo = dump_all ? 0U : slot;
        uint32_t s_hi = dump_all ? nboards : (slot + 1U);
        for (uint32_t s = s_lo; s < s_hi; s++) {
            FrameThrowerBoardRegs r;
            memset(&r, 0, sizeof(r));
            if (!api->vme_framethrower_get_board_regs(board, s, &r) || !r.present) {
                continue;
            }
            if (!ft_dump_board_regs(sink, &r)) {
                return false;
            }
        }
        return send_fmt(sink, "OK ft regs\n");
    }

    if (strcmp(sub, "disasm") == 0) {
        if (!api->vme_framethrower_disasm_asq) {
            return send_fmt(sink, "ERR ft disasm API unavailable\n");
        }
        char t0[32] = {0}, t1[32] = {0}, t2[32] = {0};
        int nt = sscanf(p, "%31s %31s %31s", t0, t1, t2);
        uint32_t slot = 0U;
        uint32_t addr = 0U;
        bool has_addr = false;
        uint32_t count = 16U;

        if (nt == 1) {
            if (ft_parse_slot_token(t0, nboards, &slot)) {
                /* slot only -> disassemble from slot's PC */
            } else {
                if (!parse_hex_vma(t0, &addr)) {
                    return send_fmt(sink, "ERR ft disasm usage: ft disasm [slot] [addr] [N]\n");
                }
                has_addr = true;
            }
        } else if (nt == 2) {
            uint64_t v = 0U;
            if (ft_parse_slot_token(t0, nboards, &slot)) {
                if (!parse_hex_vma(t1, &addr)) {
                    return send_fmt(sink, "ERR ft disasm invalid addr '%s'\n", t1);
                }
                has_addr = true;
            } else if (parse_hex_vma(t0, &addr) && parse_u64_base(t1, 10, &v) && v > 0U) {
                has_addr = true;
                count = (v > 256U) ? 256U : (uint32_t)v;
            } else {
                return send_fmt(sink, "ERR ft disasm usage: ft disasm [slot] [addr] [N]\n");
            }
        } else if (nt >= 3) {
            uint64_t v = 0U;
            if (!ft_parse_slot_token(t0, nboards, &slot) ||
                !parse_hex_vma(t1, &addr) ||
                !parse_u64_base(t2, 10, &v) || v == 0U) {
                return send_fmt(sink, "ERR ft disasm usage: ft disasm [slot] [addr] [N]\n");
            }
            has_addr = true;
            count = (v > 256U) ? 256U : (uint32_t)v;
        }

        uint32_t cur_pc = UINT32_MAX;
        if (api->vme_framethrower_get_board_status) {
            FrameThrowerBoardStatus bs;
            memset(&bs, 0, sizeof(bs));
            if (api->vme_framethrower_get_board_status(board, slot, &bs) && bs.present) {
                cur_pc = bs.pc & UINT32_C(0x7FFF);
            }
        }
        if (!has_addr) {
            addr = (cur_pc != UINT32_MAX) ? cur_pc : 0U;
        }
        addr &= UINT32_C(0x7FFF);

        for (uint32_t i = 0U; i < count; i++) {
            uint32_t a = (addr + i) & UINT32_C(0x7FFF);
            uint32_t b0 = 0U, b1 = 0U;
            char text[256];
            text[0] = '\0';
            if (!api->vme_framethrower_disasm_asq(board, slot, a, text, sizeof(text), &b0, &b1)) {
                return send_fmt(sink, "ERR ft disasm failed at slot=%u addr=0x%04X\n", slot, a);
            }
            if (!send_fmt(sink, "  %s 0x%04X: %08X %06X  %s\n",
                          (a == cur_pc) ? "=>" : "  ",
                          a, b0, b1 & UINT32_C(0x00FFFFFF), text)) {
                return false;
            }
        }
        return send_fmt(sink, "OK ft disasm slot=%u addr=0x%04X count=%u\n", slot, addr, count);
    }

    if (strcmp(sub, "spad") == 0) {
        if (!api->vme_framethrower_read_spad) {
            return send_fmt(sink, "ERR ft spad API unavailable\n");
        }
        char t0[32] = {0}, t1[32] = {0}, t2[32] = {0};
        int nt = sscanf(p, "%31s %31s %31s", t0, t1, t2);
        if (nt < 1) {
            return send_fmt(sink, "ERR ft spad usage: ft spad [slot] <addr> [N]\n");
        }
        uint32_t slot = 0U;
        uint32_t addr = 0U;
        uint32_t count = 16U;
        if (nt == 1) {
            if (!parse_hex_vma(t0, &addr)) {
                return send_fmt(sink, "ERR ft spad invalid addr '%s'\n", t0);
            }
        } else if (nt == 2) {
            uint64_t v = 0U;
            if (ft_parse_slot_token(t0, nboards, &slot) && ft_str_looks_hex(t1) &&
                parse_hex_vma(t1, &addr)) {
                count = 16U;
            } else if (parse_hex_vma(t0, &addr) && parse_u64_base(t1, 10, &v) && v > 0U) {
                slot = 0U;
                count = (v > 256U) ? 256U : (uint32_t)v;
            } else {
                return send_fmt(sink, "ERR ft spad usage: ft spad [slot] <addr> [N]\n");
            }
        } else {
            uint64_t v = 0U;
            if (!ft_parse_slot_token(t0, nboards, &slot) ||
                !parse_hex_vma(t1, &addr) ||
                !parse_u64_base(t2, 10, &v) || v == 0U) {
                return send_fmt(sink, "ERR ft spad usage: ft spad [slot] <addr> [N]\n");
            }
            count = (v > 256U) ? 256U : (uint32_t)v;
        }
        addr &= (FT_WORD_SCRATCHPAD_SIZE - 1U);
        if (addr + count > FT_WORD_SCRATCHPAD_SIZE) {
            count = FT_WORD_SCRATCHPAD_SIZE - addr;
        }
        uint32_t words[256];
        if (!api->vme_framethrower_read_spad(board, slot, addr, words, count)) {
            return send_fmt(sink, "ERR ft spad read failed slot=%u addr=0x%04X\n", slot, addr);
        }
        for (uint32_t i = 0U; i < count; i += 4U) {
            if (!send_fmt(sink, "  0x%04X:", addr + i)) {
                return false;
            }
            for (uint32_t j = 0U; j < 4U && (i + j) < count; j++) {
                if (!send_fmt(sink, " %08X", words[i + j])) {
                    return false;
                }
            }
            if (!send_fmt(sink, "\n")) {
                return false;
            }
        }
        return send_fmt(sink, "OK ft spad slot=%u addr=0x%04X count=%u\n", slot, addr, count);
    }

    if (strcmp(sub, "bit") == 0) {
        if (!api->vme_framethrower_read_spad) {
            return send_fmt(sink, "ERR ft bit API unavailable\n");
        }
        uint32_t start_bp = st.bit_frame_pointer & (FT_WORD_SCRATCHPAD_SIZE - 1U);
        if (!send_fmt(sink, "BIT frame_pointer=0x%08X (start=0x%04X)\n",
                      st.bit_frame_pointer, start_bp)) {
            return false;
        }
        uint32_t visited[64];
        uint32_t nblk = 0U;
        uint32_t bp = start_bp;
        while (nblk < 64U && bp != 0U && bp + 10U <= FT_WORD_SCRATCHPAD_SIZE) {
            bool dup = false;
            for (uint32_t k = 0U; k < nblk; k++) {
                if (visited[k] == bp) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                break;
            }
            uint32_t w[10];
            if (!api->vme_framethrower_read_spad(board, 0U, bp, w, 10U)) {
                break;
            }
            uint32_t nlines = w[8];
            uint32_t next_bp = w[9] & (FT_WORD_SCRATCHPAD_SIZE - 1U);
            if (nlines == 0U || nlines > 4096U) {
                break;
            }
            visited[nblk] = bp;
            uint32_t vdp2 = w[7] & 0xFFU;
            uint32_t vdp3 = (w[7] >> 8) & 0x0FU;
            if (!send_fmt(sink,
                          "  blk[%02u] @0x%04X: vid=0x%08X inc=0x%04X len=0x%04X start=%d"
                          " pan=%u xzoom=%u yzoom=%u map=0x%04X(vdp2=0x%02X,vdp3=0x%X)"
                          " lines=%u next=0x%04X\n",
                          nblk, bp, w[0], w[1], w[2], (int32_t)w[3],
                          w[4] & 0x1FU, (w[5] & 0xFFU) + 1U, w[6],
                          w[7], vdp2, vdp3, nlines, next_bp)) {
                return false;
            }
            nblk++;
            if (next_bp == start_bp || next_bp < FT_SPAD_BIT_QUEUE ||
                next_bp >= FT_SPAD_VERTICAL_QUEUE) {
                break;
            }
            bp = next_bp;
        }
        if (nblk == 0U) {
            if (!send_fmt(sink, "  (no active BIT video blocks)\n")) {
                return false;
            }
        }
        return send_fmt(sink, "OK ft bit blocks=%u\n", nblk);
    }

    if (strcmp(sub, "step") == 0) {
        if (!api->vme_framethrower_debug_step) {
            return send_fmt(sink, "ERR ft step API unavailable\n");
        }
        char t0[32] = {0}, t1[32] = {0};
        int nt = sscanf(p, "%31s %31s", t0, t1);
        int32_t slot_arg = -1;
        uint32_t steps = 1U;
        if (nt == 1) {
            uint32_t sl = 0U;
            uint64_t n = 0U;
            if (strcmp(t0, "all") == 0 || strcmp(t0, "*") == 0) {
                slot_arg = -1;
            } else if (ft_parse_slot_token(t0, nboards, &sl)) {
                slot_arg = (int32_t)sl;
            } else if (parse_u64_base(t0, 10, &n) && n > 0U) {
                slot_arg = -1;
                steps = (n > 1000000U) ? 1000000U : (uint32_t)n;
            } else {
                return send_fmt(sink, "ERR ft step usage: ft step [slot|all] [N]\n");
            }
        } else if (nt >= 2) {
            uint32_t sl = 0U;
            uint64_t n = 0U;
            if (strcmp(t0, "all") == 0 || strcmp(t0, "*") == 0) {
                slot_arg = -1;
            } else if (ft_parse_slot_token(t0, nboards, &sl)) {
                slot_arg = (int32_t)sl;
            } else {
                return send_fmt(sink, "ERR ft step invalid slot '%s' (expected 0..%u or all)\n",
                                t0, nboards - 1U);
            }
            if (!parse_u64_base(t1, 10, &n) || n == 0U) {
                return send_fmt(sink, "ERR ft step invalid count '%s'\n", t1);
            }
            steps = (n > 1000000U) ? 1000000U : (uint32_t)n;
        }
        uint32_t executed = api->vme_framethrower_debug_step(board, slot_arg, steps);
        if (api->vme_framethrower_get_board_status) {
            uint32_t s_lo = (slot_arg < 0) ? 0U : (uint32_t)slot_arg;
            uint32_t s_hi = (slot_arg < 0) ? nboards : ((uint32_t)slot_arg + 1U);
            for (uint32_t s = s_lo; s < s_hi; s++) {
                FrameThrowerBoardStatus bs;
                memset(&bs, 0, sizeof(bs));
                if (api->vme_framethrower_get_board_status(board, s, &bs) && bs.present) {
                    if (!send_fmt(sink,
                                  "  board[%u]: pc=0x%04X(lvl=%u) state=%s sp=%u cyc=%" PRIu64 "\n",
                                  bs.slot, bs.pc, bs.intr_level,
                                  ft_run_state_name(bs.run_state), bs.stack_depth, bs.cycle_count)) {
                        return false;
                    }
                }
            }
        }
        return send_fmt(sink, "OK ft step executed=%u\n", executed);
    }

    if (strcmp(sub, "hazards") == 0) {
        if (!api->vme_framethrower_get_hazards) {
            return send_fmt(sink, "ERR ft hazards API unavailable\n");
        }
        FrameThrowerHazardEntry entries[FT_HAZARD_RING_CAP];
        memset(entries, 0, sizeof(entries));
        uint64_t total = 0U;
        uint32_t n = api->vme_framethrower_get_hazards(board, entries, FT_HAZARD_RING_CAP, &total);
        if (!send_fmt(sink, "FrameThrower hazards: strict=%s total=%" PRIu64 " recent=%u\n",
                      st.strict_hazards ? "true" : "false", total, n)) {
            return false;
        }
        for (uint32_t i = 0U; i < n; i++) {
            uint32_t pc_addr = entries[i].pc & UINT32_C(0x7FFF);
            uint32_t lvl = (entries[i].pc >> 31) & 1U;
            if (!send_fmt(sink,
                          "  [%02u] cyc=%" PRIu64 " board=%u pc=0x%04X(lvl=%u) kind=%u(%s) detail=0x%08X\n",
                          i, entries[i].cycle, entries[i].board_slot, pc_addr, lvl,
                          (unsigned)entries[i].kind, ft_hazard_name(entries[i].kind),
                          entries[i].detail)) {
                return false;
            }
        }
        return send_fmt(sink, "OK ft hazards total=%" PRIu64 " count=%u\n", total, n);
    }

    return send_fmt(sink,
                    "ERR ft usage: ft status | regs [slot|all] | disasm [slot] [addr] [N] |"
                    " spad [slot] <addr> [N] | bit | step [slot|all] [N] | hazards\n");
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
