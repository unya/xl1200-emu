/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_sym_walk.h — Read-Only, Stack-Cache-Aware Genera Symbol, Stack & Trap Walker
 *
 * Strictly host-shell only (SHELL_SRCS). Never mutates IvoryCpu/IvoryMem state,
 * never triggers PHT traps or GC transport barriers, and enforces bounded
 * indirection/string/frame limits against corrupted or mid-GC memory.
 */

#ifndef IVORY_SYM_WALK_H
#define IVORY_SYM_WALK_H

#include "ivory_core_api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IVORY_SYM_MAX_IND_HOPS       8U
#define IVORY_SYM_MAX_STR_LEN        128U
#define IVORY_SYM_MAX_BT_FRAMES      64U
#define IVORY_SYM_MAX_FN_SCAN_WORDS  4096U

typedef struct IvorySymFuncInfo {
    bool     found;
    uint32_t header_vma; /* CCA header (DTP-HEADER-I) VMA */
    uint32_t entry_vma;  /* First instruction word (header_vma + 2) */
    uint32_t word_offset;/* pc_vma - entry_vma */
    char     name[128];
} IvorySymFuncInfo;

typedef struct IvorySymFrame {
    uint32_t index;
    uint32_t fp;
    uint32_t pc_vma;
    bool     pc_odd;
    uint32_t cr_raw;
    uint8_t  arg_size;
    uint8_t  caller_frame_size;
    bool     extra_arg;
    IvorySymFuncInfo fn;
} IvorySymFrame;

typedef struct IvorySymTrapInfo {
    uint8_t  trap_mode;
    const char *trap_mode_name;
    uint32_t last_trap;
    const char *trap_name;
    uint32_t fault_vma;
    uint32_t handler_vma;
    char     handler_sym[128];
    bool     has_microstate;
    uint32_t microstate;
    const char *microstate_name;
} IvorySymTrapInfo;

/*
 * Stack-cache-aware, strictly read-only VMA peek.
 * Checks cpu->stack_cache first (if vma is inside the active ring window),
 * then delegates to api->ivory_mem_peek_vma().
 */
bool ivory_sym_peek_vma(const IvoryCoreApi *api, const IvoryCpu *cpu,
                        uint32_t vma, IvoryWord *out, uint32_t *out_pma);

/* Follow forwarding pointers (1FWD/EVCP/HFWD/EFWD) up to IVORY_SYM_MAX_IND_HOPS. */
bool ivory_sym_follow_word(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           uint32_t vma, IvoryWord *out, uint32_t *resolved_vma);

/* Decode DTP-STRING / ART-STRING / ART-FAT-STRING into UTF-8/ASCII buffer. */
bool ivory_sym_read_string(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           uint32_t str_vma, char *out_buf, size_t cap);

/* Format a DTP-SYMBOL (or DTP-NIL) as "PKG:NAME" or "NAME". */
bool ivory_sym_format_symbol(const IvoryCoreApi *api, const IvoryCpu *cpu,
                             IvoryWord sym_word, char *out_buf, size_t cap);

/* Format a Genera function-name object (symbol, (:METHOD ...), (:INTERNAL ...), etc.). */
bool ivory_sym_format_fn_name(const IvoryCoreApi *api, const IvoryCpu *cpu,
                              IvoryWord name_word, char *out_buf, size_t cap);

/* Format a concise one-line description of any arbitrary 40-bit Ivory word. */
void ivory_sym_describe_word(const IvoryCoreApi *api, const IvoryCpu *cpu,
                             IvoryWord word, char *out_buf, size_t cap);

/* Scan backward from pc_vma to find enclosing DTP-HEADER-I compiled function. */
bool ivory_sym_resolve_pc(const IvoryCoreApi *api, const IvoryCpu *cpu,
                          uint32_t pc_vma, IvorySymFuncInfo *out);

/* Walk up to max_frames (capped at IVORY_SYM_MAX_BT_FRAMES) control-stack frames. */
size_t ivory_sym_backtrace(const IvoryCoreApi *api, const IvoryCpu *cpu,
                           IvorySymFrame *out_frames, size_t max_frames);

/* Resolve current trap mode, vector name, handler symbol, and Rev 4 microstate. */
void ivory_sym_resolve_trap(const IvoryCoreApi *api, const IvoryCpu *cpu,
                            IvorySymTrapInfo *out);

const char *ivory_sym_trap_vector_name(uint32_t trap_vec);
const char *ivory_sym_rev4_microstate_name(uint32_t microstate);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SYM_WALK_H */
