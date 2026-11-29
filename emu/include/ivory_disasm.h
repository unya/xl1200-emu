/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_disasm.h — From-Scratch 40-Bit Ivory Rev 4/4A Instruction Disassembler
 *
 * Pure, stateless host-shell module (zero libivory_core ABI impact).
 * Produces both compact debugger strings (for ui_workbench.c / report.txt)
 * and canonical Lisp S-expression output compatible with tools/ivasm/.
 *
 * Reference sources:
 *   - emu/include/ivory_hw.h
 *   - emu/src/cpu_decode.c
 *   - docs/hardware-reference/{01-cpu-data-types-and-registers.md,02-isa-and-execution-semantics.md}
 *   - docs/assembler-disassembler-plan.md
 */

#ifndef IVORY_DISASM_H
#define IVORY_DISASM_H

#include "ivory_hw.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IvoryDisasmLine {
    uint32_t vma;
    bool     is_odd;
    uint8_t  cdr;
    uint8_t  dtp;
    bool     is_fullword;
    bool     has_branch_target;
    uint32_t branch_target_vma;
    bool     branch_target_odd;
    uint8_t  opcode;      /* Valid when !is_fullword */
    uint32_t raw_imm;     /* 10-bit halfword immediate or 32-bit fullword pointer */
    char     mnemonic[56];
    char     operand[96];
    char     annotation[128];
} IvoryDisasmLine;

/* Static lookup tables (always return non-NULL strings) */
const char *ivory_disasm_cdr_name(uint8_t cdr);
const char *ivory_disasm_cdr_keyword(uint8_t cdr);
const char *ivory_disasm_dtp_name(uint8_t dtp);
const char *ivory_disasm_dtp_keyword(uint8_t dtp);
const char *ivory_disasm_opcode_name(uint8_t opcode);
bool        ivory_disasm_opcode_is_defined(uint8_t opcode);
const char *ivory_disasm_internal_reg_name(uint16_t reg_no);

/*
 * Decode a single 40-bit Ivory word at `vma` into 1 (fullword) or 2 (packed even+odd)
 * IvoryDisasmLine entries. Returns the number of decoded lines (1 or 2).
 */
size_t ivory_disasm_word(uint32_t vma, IvoryWord word, IvoryDisasmLine out_lines[2]);

/*
 * Format a single decoded halfword or fullword in compact single-line debugger layout
 * (e.g. "branch-false  0xF8007170:O (+5)"). Returns characters written (excluding NUL).
 */
size_t ivory_disasm_format_compact(const IvoryDisasmLine *line, char *buf, size_t cap);

/*
 * Format a single 18-bit halfword instruction as a canonical Lisp S-expression
 * (e.g. "(push (imm 2))", "(ldb (byte 8 16))", "(branch-false (target :vma #xF8007170 :slot :odd))").
 * Returns characters written (excluding NUL).
 */
size_t ivory_disasm_format_lisp_halfword(uint32_t vma, bool is_odd, uint32_t hw18,
                                         char *buf, size_t cap);

/*
 * Format a complete 40-bit word as a canonical, bit-exact Lisp S-expression form
 * directly accepted by `tools/ivasm/` (`ivasm asm`), with an optional `;` comment.
 * Returns characters written (excluding NUL).
 */
size_t ivory_disasm_format_lisp_word(uint32_t vma, IvoryWord word,
                                     const char *sym_comment, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_DISASM_H */
