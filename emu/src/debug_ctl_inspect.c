/*
 * SPDX-License-Identifier: MIT
 *
 * debug_ctl_inspect.c — Live debugger inspection, disassembly & profiler commands
 */

#include "debug_ctl_internal.h"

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

bool handle_cmd_sample(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu,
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

bool handle_cmd_regs(const DebugCtlSink *sink, const IvoryCpu *cpu) {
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

bool handle_cmd_bt(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest) {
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

bool handle_cmd_disasm(const DebugCtlSink *sink, const IvoryCoreApi *api,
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

bool handle_cmd_bt_sym(const DebugCtlSink *sink, const IvoryCoreApi *api,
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

bool handle_cmd_inspect(const DebugCtlSink *sink, const IvoryCoreApi *api,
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

bool handle_cmd_trap_info(const DebugCtlSink *sink, const IvoryCoreApi *api,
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

bool handle_cmd_sample_sym(const DebugCtlSink *sink, DebugCtlServer *srv,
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

bool send_word_line(const DebugCtlSink *sink, const char *prefix, uint32_t addr, IvoryWord w,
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

