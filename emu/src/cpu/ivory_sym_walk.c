/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_sym_walk.c — Read-Only, Stack-Cache-Aware Genera Symbol, Stack & Trap Walker
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/sysdef.lisp (DTP-SYMBOL, DTP-STRING, DTP-HEADER-I, frames)
 *   - genera-original/sys.sct/sys/lcode.lisp & sys2/macro.lisp (CCA-EXTRA-INFO)
 */

#include "ivory_sym_walk.h"
#include "ivory_disasm.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static bool is_forwarding_dtp(uint8_t dtp) {
    return dtp == (uint8_t)DTP_ONE_Q_FORWARD ||
           dtp == (uint8_t)DTP_EXTERNAL_VALUE_CELL_POINTER ||
           dtp == (uint8_t)DTP_HEADER_FORWARD ||
           dtp == (uint8_t)DTP_ELEMENT_FORWARD;
}

bool ivory_sym_peek_vma(const IvoryCoreApi *api, const IvoryCpu *cpu,
                        uint32_t vma, IvoryWord *out, uint32_t *out_pma) {
    if (!cpu || !out) {
        return false;
    }

    uint32_t low = cpu->stack_cache_lower_bound;
    uint32_t sp = (uint32_t)cpu->sp.q.pointer;
    if (vma >= low && vma <= sp && (vma - low) < IVORY_EMU_STACK_CACHE_SIZE) {
        IvoryWord w = cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
        w.raw &= IVORY_WORD_MASK;
        *out = w;
        if (out_pma) {
            *out_pma = UINT32_C(0xFFFFFFFF);
        }
        return true;
    }

    if (api && api->ivory_mem_peek_vma) {
        return api->ivory_mem_peek_vma(cpu, vma, out, out_pma);
    }
    return false;
}

bool ivory_sym_follow_word(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           uint32_t vma, IvoryWord *out, uint32_t *resolved_vma) {
    if (!cpu || !out) {
        return false;
    }
    uint32_t cur = vma;
    for (uint32_t hop = 0U; hop < IVORY_SYM_MAX_IND_HOPS; hop++) {
        IvoryWord w;
        if (!ivory_sym_peek_vma(api, cpu, cur, &w, NULL)) {
            return false;
        }
        if (!is_forwarding_dtp((uint8_t)w.q.data_type)) {
            *out = w;
            if (resolved_vma) {
                *resolved_vma = cur;
            }
            return true;
        }
        uint32_t next = (uint32_t)w.q.pointer;
        if (next == cur) {
            return false;
        }
        cur = next;
    }
    return false;
}

static char sanitize_ascii(uint32_t ch) {
    uint8_t b = (uint8_t)(ch & 0xFFU);
    if (b >= 32U && b < 127U) {
        return (char)b;
    }
    return '?';
}

bool ivory_sym_read_string(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           uint32_t str_vma, char *out_buf, size_t cap) {
    if (!cpu || !out_buf || cap < 2U) {
        return false;
    }
    out_buf[0] = '\0';

    IvoryWord hdr;
    uint32_t hdr_vma = str_vma;
    if (!ivory_sym_follow_word(api, cpu, str_vma, &hdr, &hdr_vma)) {
        return false;
    }

    /* Must be DTP-HEADER-I with array header_type (1) */
    if ((IvoryDataType)hdr.q.data_type != DTP_HEADER_I ||
        (IvoryHeaderIType)hdr.array_header.header_type != IVORY_HEADER_I_ARRAY) {
        return false;
    }

    uint32_t elt_type = (uint32_t)hdr.array_header.element_type;
    uint32_t packing = (uint32_t)hdr.array_header.byte_packing;
    if (elt_type != (uint32_t)IVORY_ARRAY_ELT_CHARACTER) {
        return false;
    }
    /* ART-STRING: packing=2 (4x8-bit/word); ART-FAT-STRING: packing=1 (2x16-bit/word) */
    if (packing != 2U && packing != 1U) {
        return false;
    }

    uint32_t len = 0U;
    uint32_t data_vma = hdr_vma + 1U;
    uint32_t char_offset = 0U;

    if (hdr.array_header.long_prefix_bit == 0U) {
        len = (uint32_t)hdr.array_header.short_length;
    } else {
        /* Long array prefix: +1=length, +2=offset, +3=indirect ptr */
        IvoryWord w_len, w_off, w_ind;
        if (!ivory_sym_peek_vma(api, cpu, hdr_vma + 1U, &w_len, NULL) ||
            !ivory_sym_peek_vma(api, cpu, hdr_vma + 2U, &w_off, NULL) ||
            !ivory_sym_peek_vma(api, cpu, hdr_vma + 3U, &w_ind, NULL)) {
            return false;
        }
        len = (uint32_t)w_len.q.pointer;
        char_offset = (uint32_t)w_off.q.pointer;

        if (hdr.long_array_header.displaced != 0U) {
            /* Follow displaced backing array header once (bounded) */
            if ((IvoryDataType)w_ind.q.data_type == DTP_STRING ||
                (IvoryDataType)w_ind.q.data_type == DTP_ARRAY) {
                IvoryWord bhdr;
                uint32_t bvma = (uint32_t)w_ind.q.pointer;
                if (!ivory_sym_follow_word(api, cpu, bvma, &bhdr, &bvma) ||
                    (IvoryDataType)bhdr.q.data_type != DTP_HEADER_I ||
                    (IvoryHeaderIType)bhdr.array_header.header_type != IVORY_HEADER_I_ARRAY ||
                    bhdr.array_header.long_prefix_bit != 0U) {
                    return false;
                }
                data_vma = bvma + 1U;
            } else {
                data_vma = (uint32_t)w_ind.q.pointer;
            }
        } else {
            uint32_t dims = (uint32_t)hdr.long_array_header.dimensions;
            data_vma = hdr_vma + 4U + (2U * dims);
        }
    }

    if (len > IVORY_SYM_MAX_STR_LEN) {
        len = IVORY_SYM_MAX_STR_LEN;
    }
    if (len >= cap) {
        len = (uint32_t)(cap - 1U);
    }

    size_t out_i = 0U;
    if (packing == 2U) {
        /* 4 x 8-bit chars per word (LE byte order) */
        for (uint32_t i = 0U; i < len; i++) {
            uint32_t idx = char_offset + i;
            IvoryWord dw;
            if (!ivory_sym_peek_vma(api, cpu, data_vma + (idx >> 2), &dw, NULL)) {
                break;
            }
            uint32_t shift = (idx & 3U) * 8U;
            out_buf[out_i++] = sanitize_ascii((uint32_t)(dw.q.pointer >> shift));
        }
    } else {
        /* 2 x 16-bit fat-chars per word */
        for (uint32_t i = 0U; i < len; i++) {
            uint32_t idx = char_offset + i;
            IvoryWord dw;
            if (!ivory_sym_peek_vma(api, cpu, data_vma + (idx >> 1), &dw, NULL)) {
                break;
            }
            uint32_t shift = (idx & 1U) * 16U;
            out_buf[out_i++] = sanitize_ascii((uint32_t)(dw.q.pointer >> shift));
        }
    }
    out_buf[out_i] = '\0';
    return out_i > 0U || len == 0U;
}

static bool extract_package_name(const IvoryCoreApi *api, const IvoryCpu *cpu,
                                 IvoryWord pkg_word, char *out_buf, size_t cap) {
    if (!out_buf || cap < 2U) {
        return false;
    }
    out_buf[0] = '\0';
    IvoryDataType dtp = (IvoryDataType)pkg_word.q.data_type;
    if (dtp == DTP_NIL || dtp == DTP_NULL) {
        return false;
    }

    /* Package cell in Genera is typically a DTP-INSTANCE or DTP-ARRAY whose early
     * slots contain the package name string (usually slot +1 or +2). Probe cleanly. */
    if (dtp == DTP_STRING) {
        return ivory_sym_read_string(api, cpu, (uint32_t)pkg_word.q.pointer, out_buf, cap);
    }
    if (dtp == DTP_INSTANCE || dtp == DTP_ARRAY || dtp == DTP_LIST) {
        uint32_t base = (uint32_t)pkg_word.q.pointer;
        for (uint32_t off = 1U; off <= 4U; off++) {
            IvoryWord slot;
            if (!ivory_sym_follow_word(api, cpu, base + off, &slot, NULL)) {
                break;
            }
            if ((IvoryDataType)slot.q.data_type == DTP_STRING) {
                if (ivory_sym_read_string(api, cpu, (uint32_t)slot.q.pointer, out_buf, cap) &&
                    out_buf[0] != '\0') {
                    return true;
                }
            }
        }
    }
    return false;
}

bool ivory_sym_format_symbol(const IvoryCoreApi *api, const IvoryCpu *cpu,
                             IvoryWord sym_word, char *out_buf, size_t cap) {
    if (!cpu || !out_buf || cap < 2U) {
        return false;
    }
    out_buf[0] = '\0';

    IvoryDataType dtp = (IvoryDataType)sym_word.q.data_type;
    if (dtp == DTP_NIL) {
        (void)snprintf(out_buf, cap, "NIL");
        return true;
    }
    if (dtp != DTP_SYMBOL) {
        return false;
    }

    uint32_t sym_vma = (uint32_t)sym_word.q.pointer;
    IvoryWord pname_hdr;
    if (!ivory_sym_follow_word(api, cpu, sym_vma, &pname_hdr, NULL)) {
        return false;
    }
    if ((IvoryDataType)pname_hdr.q.data_type != DTP_HEADER_P) {
        return false;
    }

    char pname[96];
    if (!ivory_sym_read_string(api, cpu, (uint32_t)pname_hdr.q.pointer, pname, sizeof(pname))) {
        return false;
    }

    /* Package cell is at sym_vma + 4 (sysdef.lisp:660-665) */
    char pkg[48];
    pkg[0] = '\0';
    IvoryWord pkg_cell;
    if (ivory_sym_follow_word(api, cpu, sym_vma + 4U, &pkg_cell, NULL)) {
        (void)extract_package_name(api, cpu, pkg_cell, pkg, sizeof(pkg));
    }

    if (pkg[0] != '\0') {
        if (strcmp(pkg, "KEYWORD") == 0) {
            (void)snprintf(out_buf, cap, ":%.*s", (int)(cap - 2U), pname);
        } else {
            (void)snprintf(out_buf, cap, "%.40s:%.80s", pkg, pname);
        }
    } else {
        (void)snprintf(out_buf, cap, "%.*s", (int)(cap - 1U), pname);
    }
    return true;
}

static bool format_fn_name_rec(const IvoryCoreApi *api, const IvoryCpu *cpu,
                               IvoryWord w, int depth, char *out_buf, size_t cap) {
    if (!out_buf || cap < 2U || depth > 4) {
        return false;
    }
    out_buf[0] = '\0';

    IvoryDataType dtp = (IvoryDataType)w.q.data_type;
    if (dtp == DTP_SYMBOL || dtp == DTP_NIL) {
        return ivory_sym_format_symbol(api, cpu, w, out_buf, cap);
    }
    if (dtp == DTP_STRING) {
        char s[96];
        if (!ivory_sym_read_string(api, cpu, (uint32_t)w.q.pointer, s, sizeof(s))) {
            return false;
        }
        (void)snprintf(out_buf, cap, "\"%.90s\"", s);
        return true;
    }
    if (dtp == DTP_FIXNUM) {
        (void)snprintf(out_buf, cap, "%d", (int)(int32_t)w.q.pointer);
        return true;
    }
    if (dtp == DTP_LIST) {
        /* Format short list specs like (:METHOD FLAVOR :OP) or (:INTERNAL PARENT 0) */
        size_t pos = 0U;
        if (pos + 2U < cap) {
            out_buf[pos++] = '(';
            out_buf[pos] = '\0';
        }
        uint32_t cur = (uint32_t)w.q.pointer;
        for (int elem = 0; elem < 6; elem++) {
            IvoryWord cell;
            if (!ivory_sym_follow_word(api, cpu, cur, &cell, NULL)) {
                break;
            }
            char piece[64];
            if (!format_fn_name_rec(api, cpu, cell, depth + 1, piece, sizeof(piece))) {
                (void)snprintf(piece, sizeof(piece), "0x%08X", (uint32_t)cell.q.pointer);
            }
            int written = snprintf(out_buf + pos, cap - pos, "%s%s",
                                   (elem > 0) ? " " : "", piece);
            if (written < 0 || (size_t)written >= cap - pos) {
                pos = cap - 1U;
                break;
            }
            pos += (size_t)written;

            uint8_t cdr = (uint8_t)cell.q.cdr_code;
            if (cdr == IVORY_CDR_NIL) {
                break;
            } else if (cdr == IVORY_CDR_NEXT) {
                cur = cur + 1U;
            } else if (cdr == IVORY_CDR_NORMAL) {
                IvoryWord cdr_w;
                if (!ivory_sym_follow_word(api, cpu, cur + 1U, &cdr_w, NULL)) {
                    break;
                }
                if ((IvoryDataType)cdr_w.q.data_type == DTP_NIL) {
                    break;
                }
                if ((IvoryDataType)cdr_w.q.data_type != DTP_LIST) {
                    break;
                }
                cur = (uint32_t)cdr_w.q.pointer;
            } else {
                break;
            }
        }
        if (pos + 1U < cap) {
            out_buf[pos++] = ')';
            out_buf[pos] = '\0';
        }
        return pos > 2U;
    }
    return false;
}

bool ivory_sym_format_fn_name(const IvoryCoreApi *api, const IvoryCpu *cpu,
                              IvoryWord name_word, char *out_buf, size_t cap) {
    return format_fn_name_rec(api, cpu, name_word, 0, out_buf, cap);
}

bool ivory_sym_resolve_pc(const IvoryCoreApi *api, const IvoryCpu *cpu,
                          uint32_t pc_vma, IvorySymFuncInfo *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!cpu || pc_vma == 0U) {
        return false;
    }

    /* Trap vector table (0xF8040000..+05130) has no compiled-function header */
    if (pc_vma >= IVORY_TRAP_VECTOR_BASE_VMA &&
        pc_vma < IVORY_TRAP_VECTOR_BASE_VMA + 05140U) {
        uint32_t off = pc_vma - IVORY_TRAP_VECTOR_BASE_VMA;
        out->found = true;
        out->header_vma = pc_vma;
        out->entry_vma = pc_vma;
        out->word_offset = 0U;
        (void)snprintf(out->name, sizeof(out->name), "TRAP-VEC:%s",
                       ivory_sym_trap_vector_name(off));
        return true;
    }

    uint32_t max_back = (pc_vma > IVORY_SYM_MAX_FN_SCAN_WORDS) ? IVORY_SYM_MAX_FN_SCAN_WORDS : pc_vma;
    for (uint32_t back = 2U; back <= max_back; back++) {
        uint32_t cca = pc_vma - back;
        IvoryWord w;
        if (!ivory_sym_peek_vma(api, cpu, cca, &w, NULL)) {
            break;
        }
        if ((IvoryDataType)w.q.data_type == DTP_HEADER_I &&
            (IvoryHeaderIType)w.compiled_fn_header.header_type == IVORY_HEADER_I_COMPILED_FUNCTION) {
            uint32_t total_size = (uint32_t)w.compiled_fn_header.total_size;
            uint32_t suffix_size = (uint32_t)w.compiled_fn_header.suffix_size;
            if (total_size < 3U || suffix_size > total_size) {
                continue;
            }
            uint32_t code_end = cca + (total_size - suffix_size);
            uint32_t entry = cca + 2U;
            if (pc_vma >= entry && pc_vma < code_end) {
                out->found = true;
                out->header_vma = cca;
                out->entry_vma = entry;
                out->word_offset = pc_vma - entry;

                /* CCA-EXTRA-INFO sits at cca + (total_size - suffix_size).
                 * CAR(extra_info) is the function name (symbol or spec list). */
                bool got_name = false;
                if (suffix_size >= 1U) {
                    IvoryWord extra;
                    if (ivory_sym_follow_word(api, cpu, code_end, &extra, NULL)) {
                        if ((IvoryDataType)extra.q.data_type == DTP_LIST) {
                            IvoryWord car_w;
                            if (ivory_sym_follow_word(api, cpu, (uint32_t)extra.q.pointer, &car_w, NULL)) {
                                got_name = ivory_sym_format_fn_name(api, cpu, car_w,
                                                                    out->name, sizeof(out->name));
                            }
                        } else {
                            got_name = ivory_sym_format_fn_name(api, cpu, extra,
                                                                out->name, sizeof(out->name));
                        }
                    }
                }
                if (!got_name) {
                    (void)snprintf(out->name, sizeof(out->name), "FN@0x%08X", entry);
                }
                return true;
            }
            /* Reached an earlier function header that does not span pc_vma */
            break;
        }
    }
    return false;
}

void ivory_sym_describe_word(const IvoryCoreApi *api, const IvoryCpu *cpu,
                             IvoryWord word, char *out_buf, size_t cap) {
    if (!out_buf || cap == 0U) {
        return;
    }
    word.raw &= IVORY_WORD_MASK;
    IvoryDataType dtp = (IvoryDataType)word.q.data_type;
    uint32_t ptr = (uint32_t)word.q.pointer;
    char tmp[112];

    switch (dtp) {
    case DTP_NIL:
        (void)snprintf(out_buf, cap, "NIL");
        return;
    case DTP_FIXNUM:
        (void)snprintf(out_buf, cap, "FIXNUM %d (0x%08X)", (int)(int32_t)ptr, ptr);
        return;
    case DTP_CHARACTER:
        if (ptr >= 32U && ptr < 127U) {
            (void)snprintf(out_buf, cap, "CHAR #\\%c (0x%02X)", (char)ptr, ptr);
        } else {
            (void)snprintf(out_buf, cap, "CHAR 0x%08X", ptr);
        }
        return;
    case DTP_SINGLE_FLOAT: {
        float f = 0.0f;
        memcpy(&f, &ptr, sizeof(f));
        (void)snprintf(out_buf, cap, "FLOAT %g", (double)f);
        return;
    }
    case DTP_SYMBOL:
        if (ivory_sym_format_symbol(api, cpu, word, tmp, sizeof(tmp))) {
            (void)snprintf(out_buf, cap, "SYMBOL %.*s", (int)(cap - 8U), tmp);
            return;
        }
        break;
    case DTP_STRING:
        if (ivory_sym_read_string(api, cpu, ptr, tmp, sizeof(tmp))) {
            (void)snprintf(out_buf, cap, "STRING \"%.*s\"", (int)(cap - 10U), tmp);
            return;
        }
        break;
    case DTP_COMPILED_FUNCTION:
    case DTP_EVEN_PC:
    case DTP_ODD_PC: {
        IvorySymFuncInfo fi;
        if (ivory_sym_resolve_pc(api, cpu, ptr, &fi) && fi.found) {
            (void)snprintf(out_buf, cap, "%s %.80s+0x%X",
                           ivory_disasm_dtp_name((uint8_t)dtp), fi.name, fi.word_offset);
            return;
        }
        break;
    }
    case DTP_HEADER_I:
        if ((IvoryHeaderIType)word.array_header.header_type == IVORY_HEADER_I_ARRAY) {
            (void)snprintf(out_buf, cap, "ARRAY-HDR elt=%u pack=%u %s len=%u",
                           (unsigned)word.array_header.element_type,
                           (unsigned)word.array_header.byte_packing,
                           word.array_header.long_prefix_bit ? "long" : "short",
                           (unsigned)word.array_header.short_length);
            return;
        } else if ((IvoryHeaderIType)word.compiled_fn_header.header_type == IVORY_HEADER_I_COMPILED_FUNCTION) {
            (void)snprintf(out_buf, cap, "FN-HDR total=%u suffix=%u",
                           (unsigned)word.compiled_fn_header.total_size,
                           (unsigned)word.compiled_fn_header.suffix_size);
            return;
        }
        break;
    default:
        break;
    }

    (void)snprintf(out_buf, cap, "%s 0x%08X", ivory_disasm_dtp_name((uint8_t)dtp), ptr);
}

size_t ivory_sym_backtrace(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           IvorySymFrame *out_frames, size_t max_frames) {
    if (!cpu || !out_frames || max_frames == 0U) {
        return 0U;
    }
    if (max_frames > IVORY_SYM_MAX_BT_FRAMES) {
        max_frames = IVORY_SYM_MAX_BT_FRAMES;
    }

    size_t count = 0U;
    uint32_t cur_fp = (uint32_t)cpu->fp.q.pointer;
    IvoryControlRegister cur_cr = cpu->cr;
    uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
    bool cur_odd = ((IvoryDataType)cpu->pc.q.data_type == DTP_ODD_PC);

    while (count < max_frames) {
        IvorySymFrame *fr = &out_frames[count];
        memset(fr, 0, sizeof(*fr));
        fr->index = (uint32_t)count;
        fr->fp = cur_fp;
        fr->pc_vma = cur_pc;
        fr->pc_odd = cur_odd;
        fr->cr_raw = cur_cr.raw;
        fr->arg_size = (uint8_t)cur_cr.bits.argument_size;
        fr->caller_frame_size = (uint8_t)cur_cr.bits.caller_frame_size;
        fr->extra_arg = (cur_cr.bits.extra_argument != 0U);
        (void)ivory_sym_resolve_pc(api, cpu, cur_pc, &fr->fn);
        count++;

        uint32_t csz = (uint32_t)cur_cr.bits.caller_frame_size;
        if (cur_fp == 0U || csz == 0U || csz > cur_fp) {
            break;
        }

        /* Ground truth (sysdef.lisp:877-879, isa_call.c:177-179):
         *   FP + 0 = FRAME-CALLER-CONTINUATION (DTP-EVEN-PC / DTP-ODD-PC)
         *   FP + 1 = FRAME-CALLER-CONTROL-REGISTER (DTP-FIXNUM) */
        IvoryWord saved_cont, saved_cr;
        if (!ivory_sym_peek_vma(api, cpu, cur_fp, &saved_cont, NULL) ||
            !ivory_sym_peek_vma(api, cpu, cur_fp + 1U, &saved_cr, NULL)) {
            break;
        }
        IvoryDataType cdtp = (IvoryDataType)saved_cont.q.data_type;
        if (cdtp != DTP_EVEN_PC && cdtp != DTP_ODD_PC) {
            break;
        }

        cur_fp -= csz;
        cur_pc = (uint32_t)saved_cont.q.pointer;
        cur_odd = (cdtp == DTP_ODD_PC);
        cur_cr.raw = (uint32_t)saved_cr.q.pointer;
    }

    return count;
}

const char *ivory_sym_trap_vector_name(uint32_t trap_vec) {
    if (trap_vec >= IVORY_TRAP_INSTR_EXCEPTION_BASE &&
        trap_vec < IVORY_TRAP_INSTR_EXCEPTION_BASE + 0400U) {
        return "INSTRUCTION-EXCEPTION";
    }
    if (trap_vec >= IVORY_TRAP_INTERPRETER_FN_BASE &&
        trap_vec < IVORY_TRAP_INTERPRETER_FN_BASE + 0100U) {
        return "INTERPRETER-FUNCTION";
    }
    switch (trap_vec) {
    case IVORY_TRAP_ERROR:               return "ERROR";
    case IVORY_TRAP_RESET:               return "RESET";
    case IVORY_TRAP_PULL_APPLY_ARGS:     return "PULL-APPLY-ARGS";
    case IVORY_TRAP_STACK_OVERFLOW:      return "STACK-OVERFLOW";
    case IVORY_TRAP_TRACE:               return "TRACE";
    case IVORY_TRAP_PREEMPT_REQUEST:     return "PREEMPT-REQUEST";
    case IVORY_TRAP_TRANSPORT:           return "TRANSPORT";
    case IVORY_TRAP_FEP_MODE:            return "FEP-MODE";
    case IVORY_TRAP_LOW_PRIO_SEQ_BREAK:  return "LOW-PRIO-SEQ-BREAK";
    case IVORY_TRAP_HIGH_PRIO_SEQ_BREAK: return "HIGH-PRIO-SEQ-BREAK";
    case IVORY_TRAP_MONITOR:             return "MONITOR";
    case IVORY_TRAP_GENERIC_DISPATCH:    return "GENERIC-DISPATCH";
    case IVORY_TRAP_MESSAGE_DISPATCH:    return "MESSAGE-DISPATCH";
    case IVORY_TRAP_PAGE_NOT_RESIDENT:   return "PAGE-NOT-RESIDENT";
    case IVORY_TRAP_PAGE_FAULT_REQUEST:  return "PAGE-FAULT-REQUEST";
    case IVORY_TRAP_PAGE_WRITE_FAULT:    return "PAGE-WRITE-FAULT";
    case IVORY_TRAP_UNCORRECTABLE_MEM:   return "UNCORRECTABLE-MEMORY-ERROR";
    case IVORY_TRAP_MEMORY_BUS_ERROR:    return "MEMORY-BUS-ERROR";
    case IVORY_TRAP_DB_CACHE_MISS:       return "DB-CACHE-MISS";
    case IVORY_TRAP_DB_UNWIND_FRAME:     return "DB-UNWIND-FRAME";
    case IVORY_TRAP_DB_UNWIND_CATCH:     return "DB-UNWIND-CATCH";
    default:                             return "UNKNOWN-TRAP";
    }
}

const char *ivory_sym_rev4_microstate_name(uint32_t ms) {
    switch (ms) {
    case IVORY_REV4_TRAP_ON_EXIT_MICROSTATE:                   return "TRAP-ON-EXIT";
    case IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR:             return "ILLEGAL-FULLWORD-INSTRUCTION";
    case IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS:                  return "TOO-FEW-ARGUMENTS";
    case IVORY_REV4_USTATE_FIXNUM_ARRAY_ASET_TYPE_ERROR:       return "FIXNUM-ARRAY-ASET-TYPE-ERROR";
    case IVORY_REV4_USTATE_CHAR_ARRAY_ASET_TYPE_ERROR:         return "CHAR-ARRAY-ASET-TYPE-ERROR";
    case IVORY_REV4_USTATE_MEMORY_DATA_ERROR:                  return "MEMORY-DATA-ERROR";
    case IVORY_REV4_USTATE_BYTE_ARRAY_WORD_TYPE_CHECK:         return "BYTE-ARRAY-WORD-TYPE-CHECK";
    case IVORY_REV4_USTATE_NON_16_BIT_CHARACTER:               return "NON-16-BIT-CHARACTER";
    case IVORY_REV4_USTATE_NON_8_BIT_CHARACTER:                return "NON-8-BIT-CHARACTER";
    case IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST:              return "LIST-OP-TAIL-NOT-LIST";
    case IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY:             return "BAD-CDR-CODE-IN-MEMORY";
    case IVORY_REV4_USTATE_SHALLOW_BIND_IN_DEEP_MODE:          return "SHALLOW-BIND-IN-DEEP-MODE";
    case IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR:             return "SUBSCRIPT-BOUNDS-ERROR";
    case IVORY_REV4_USTATE_ALOC_NON_OBJECT_ARRAY:              return "ALOC-NON-OBJECT-ARRAY";
    case IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR:             return "ARRAY-REG-FORMAT-ERROR";
    case IVORY_REV4_USTATE_FRAME_OVERFLOW:                     return "FRAME-OVERFLOW";
    case IVORY_REV4_USTATE_I_STAGE_ERROR:                      return "I-STAGE-ERROR";
    case IVORY_REV4_USTATE_GENERIC_SEARCH_ENTRY_NOT_PC:        return "GENERIC-SEARCH-ENTRY-NOT-PC";
    case IVORY_REV4_USTATE_SELF_MAPPING_TABLE_TYPE_ERROR:      return "SELF-MAPPING-TABLE-TYPE-ERROR";
    case IVORY_REV4_USTATE_SELF_TYPE_ERROR:                    return "SELF-TYPE-ERROR";
    case IVORY_REV4_USTATE_DIVIDE_BY_ZERO:                     return "DIVIDE-BY-ZERO";
    case IVORY_REV4_USTATE_TAKE_VALUES_TYPE_ERROR:             return "TAKE-VALUES-TYPE-ERROR";
    case IVORY_REV4_USTATE_BRANCH_DOT_ERROR:                   return "BRANCH-DOT-ERROR";
    case IVORY_REV4_USTATE_ASSOC_LIST_ELEMENT_NOT_LIST:        return "ASSOC-LIST-ELEMENT-NOT-LIST";
    case IVORY_REV4_USTATE_TOO_MANY_ARGUMENTS:                 return "TOO-MANY-ARGUMENTS";
    case IVORY_REV4_USTATE_INSTANCE_FLAVOR_TABLE_NOT_LOCATIVE: return "INSTANCE-FLAVOR-TABLE-NOT-LOCATIVE";
    case IVORY_REV4_USTATE_FLAVOR_SEARCH_MASK_NOT_FIXNUM:      return "FLAVOR-SEARCH-MASK-NOT-FIXNUM";
    case IVORY_REV4_USTATE_FLAVOR_SEARCH_TABLE_NOT_LOCATIVE:   return "FLAVOR-SEARCH-TABLE-NOT-LOCATIVE";
    case IVORY_REV4_USTATE_INTERPRETER_TABLE_NOT_PC:           return "INTERPRETER-TABLE-NOT-PC";
    case IVORY_REV4_USTATE_BINDING_STACK_UNDERFLOW:            return "BINDING-STACK-UNDERFLOW";
    case IVORY_REV4_USTATE_BINDING_STACK_OVERFLOW:             return "BINDING-STACK-OVERFLOW";
    case IVORY_REV4_USTATE_DIVIDE_OVERFLOW:                    return "DIVIDE-OVERFLOW";
    case IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_NIL:               return "WTA-ARG1-LIST-OR-NIL";
    case IVORY_REV4_USTATE_WTA_ARG1_ARRAY:                     return "WTA-ARG1-ARRAY";
    case IVORY_REV4_USTATE_WTA_ARG1_LOCATIVE:                  return "WTA-ARG1-LOCATIVE";
    case IVORY_REV4_USTATE_WTA_ARG1_PC:                        return "WTA-ARG1-PC";
    case IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_LOCATIVE:          return "WTA-ARG1-LIST-OR-LOCATIVE";
    case IVORY_REV4_USTATE_WTA_ARG1_NUMBER:                    return "WTA-ARG1-NUMBER";
    case IVORY_REV4_USTATE_WTA_ARG1_CONS_OR_LOCATIVE:          return "WTA-ARG1-CONS-OR-LOCATIVE";
    case IVORY_REV4_USTATE_WTA_ARG1_LIST_LOCATIVE_OR_NIL:      return "WTA-ARG1-LIST-LOCATIVE-OR-NIL";
    case IVORY_REV4_USTATE_WTA_ARG1_FIXNUM:                    return "WTA-ARG1-FIXNUM";
    case IVORY_REV4_USTATE_WTA_ARG1_CHARACTER:                 return "WTA-ARG1-CHARACTER";
    case IVORY_REV4_USTATE_WTA_ARG2_LIST_OR_LOCATIVE:          return "WTA-ARG2-LIST-OR-LOCATIVE";
    case IVORY_REV4_USTATE_WTA_ARG2_FIXNUM:                    return "WTA-ARG2-FIXNUM";
    case IVORY_REV4_USTATE_WTA_BIN_NUMBERS:                    return "WTA-BIN-NUMBERS";
    case IVORY_REV4_USTATE_WTA_BIN_FIXNUMS:                    return "WTA-BIN-FIXNUMS";
    case IVORY_REV4_USTATE_WTA_BIN_LOCATIVES:                  return "WTA-BIN-LOCATIVES";
    case IVORY_REV4_USTATE_WTA_BIN_ARRAY_FIXNUM:               return "WTA-BIN-ARRAY-FIXNUM";
    case IVORY_REV4_USTATE_WTA_BIN_INSTANCE_FIXNUM:            return "WTA-BIN-INSTANCE-FIXNUM";
    case IVORY_REV4_USTATE_WTA_BIN_CHAR_FIXNUM:                return "WTA-BIN-CHAR-FIXNUM";
    case IVORY_REV4_USTATE_WTA_TERN_FIXNUMS:                   return "WTA-TERN-FIXNUMS";
    case IVORY_REV4_USTATE_WTA_TERN_ARRAY_FIXNUM:              return "WTA-TERN-ARRAY-FIXNUM";
    case IVORY_REV4_USTATE_WTA_TERN_INSTANCE_FIXNUM:           return "WTA-TERN-INSTANCE-FIXNUM";
    case IVORY_REV4_USTATE_ARRAY_ACCESS_BIN:                   return "ARRAY-ACCESS-BIN";
    case IVORY_REV4_USTATE_ARRAY_ACCESS_TERN:                  return "ARRAY-ACCESS-TERN";
    case IVORY_REV4_USTATE_DIVIDE_BIGNUM_STEP:                 return "DIVIDE-BIGNUM-STEP";
    case IVORY_REV4_USTATE_ARRAY_REG_OR_INDEX:                 return "ARRAY-REG-OR-INDEX";
    default:                                                   return "UNKNOWN-MICROSTATE";
    }
}

void ivory_sym_resolve_trap(const IvoryCoreApi *api, const IvoryCpu *cpu,
                            IvorySymTrapInfo *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!cpu) {
        out->trap_mode_name = "NONE";
        out->trap_name = "NONE";
        out->microstate_name = "NONE";
        return;
    }

    static const char *const k_modes[4] = {
        "EMULATOR", "EXTRA-STACK", "IO", "FEP"
    };
    out->trap_mode = (uint8_t)(cpu->cr.bits.trap_mode & 3U);
    out->trap_mode_name = k_modes[out->trap_mode];
    out->last_trap = cpu->last_trap;
    out->trap_name = ivory_sym_trap_vector_name(cpu->last_trap);
    out->fault_vma = cpu->last_fault_vma;
    out->microstate_name = "NONE";

    uint32_t vec_vma = (out->trap_mode == (uint8_t)IVORY_TRAP_MODE_FEP)
                           ? (uint32_t)cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000].q.pointer
                           : (IVORY_TRAP_VECTOR_BASE_VMA + cpu->last_trap);

    IvoryWord handler_w;
    if (vec_vma != 0U && ivory_sym_peek_vma(api, cpu, vec_vma, &handler_w, NULL)) {
        out->handler_vma = (uint32_t)handler_w.q.pointer;
        IvorySymFuncInfo fi;
        if (ivory_sym_resolve_pc(api, cpu, out->handler_vma, &fi) && fi.found) {
            (void)snprintf(out->handler_sym, sizeof(out->handler_sym), "%.*s",
                           (int)(sizeof(out->handler_sym) - 1U), fi.name);
        }
    }

    /* When stopped in an ERROR trap handler, FP+2 carries the microstate fixnum arg */
    if (cpu->last_trap == (uint32_t)IVORY_TRAP_ERROR) {
        uint32_t fp = (uint32_t)cpu->fp.q.pointer;
        IvoryWord ms_w;
        if (fp != 0U && ivory_sym_peek_vma(api, cpu, fp + 2U, &ms_w, NULL) &&
            (IvoryDataType)ms_w.q.data_type == DTP_FIXNUM) {
            out->has_microstate = true;
            out->microstate = (uint32_t)ms_w.q.pointer;
            out->microstate_name = ivory_sym_rev4_microstate_name(out->microstate);
        }
    }
}
