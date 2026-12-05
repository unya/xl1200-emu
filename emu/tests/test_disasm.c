/*
 * SPDX-License-Identifier: MIT
 *
 * test_disasm.c — Unit Tests for Ivory 40-Bit Disassembler & Genera Symbol Walker
 *
 * Also supports `--emit-golden <path>` to export a canonical C `--lisp` golden
 * vector file consumed by tools/ivasm/tests/test-golden-c.lisp for C <-> CL parity.
 */

#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_sym_walk.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static IvoryWord make_packed(uint8_t cdr, uint32_t hw_e, uint32_t hw_o) {
    IvoryWord w;
    w.raw = 0U;
    w.packed_instr.even_instr = hw_e & IVORY_HALFWORD_MASK;
    w.packed_instr.odd_instr = hw_o & IVORY_HALFWORD_MASK;
    w.packed_instr.top_bits = 3U; /* DTP 0o60..0o77 */
    w.packed_instr.seq_code = cdr & 3U;
    return w;
}

static uint32_t hw_op(uint8_t op, uint32_t imm10) {
    return (((uint32_t)op & 0xFFU) << 10) | (imm10 & 0x3FFU);
}

static uint32_t hw_addr(uint8_t op, IvoryAddressMode mode, uint8_t off) {
    return hw_op(op, (((uint32_t)mode & 3U) << 8) | (uint32_t)off);
}

static void test_all_opcodes_and_formats(void) {
    int defined_cnt = 0;
    int spare_cnt = 0;
    for (int op = 0; op < 256; op++) {
        IvoryWord w = make_packed(IVORY_CDR_NEXT, hw_op((uint8_t)op, 0x123U), hw_op(OP_NO_OP, 0U));
        IvoryDisasmLine lines[2];
        size_t nl = ivory_disasm_word(0xF8007162U, w, lines);
        assert(nl == 2U);
        assert(!lines[0].is_fullword && !lines[0].is_odd);
        assert(!lines[1].is_fullword && lines[1].is_odd);
        assert(lines[0].mnemonic[0] != '\0');
        if (ivory_disasm_opcode_is_defined((uint8_t)op)) {
            defined_cnt++;
            assert(strncmp(lines[0].mnemonic, "spare-op", 8) != 0);
        } else {
            spare_cnt++;
            assert(strncmp(lines[0].mnemonic, "spare-op-0o", 11) == 0);
        }
        char lisp[384];
        size_t len = ivory_disasm_format_lisp_word(0xF8007162U, w, NULL, lisp, sizeof(lisp));
        assert(len > 10U);
        assert(strstr(lisp, "(:word :cdr :next :even (") != NULL);
    }
    assert(defined_cnt == 219);
    assert(spare_cnt == 37);

    /* Format 1 addressing modes: FP, LP, SP-pop, SP-rel, signed/unsigned imm */
    {
        IvoryWord w = make_packed(IVORY_CDR_NEXT,
                                  hw_addr(OP_PUSH, IVORY_ADDR_FP, 3U),
                                  hw_addr(OP_ADD, IVORY_ADDR_SP, 0U));
        IvoryDisasmLine lines[2];
        assert(ivory_disasm_word(0xF8001000U, w, lines) == 2U);
        assert(strcmp(lines[0].mnemonic, "push") == 0);
        assert(strcmp(lines[0].operand, "(fp 3)") == 0);
        assert(strcmp(lines[1].mnemonic, "add") == 0);
        assert(strcmp(lines[1].operand, "(sp-pop)") == 0);

        IvoryWord w2 = make_packed(IVORY_CDR_NEXT,
                                   hw_addr(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xFEU),
                                   hw_addr(OP_PUSH_N_NILS, IVORY_ADDR_IMMEDIATE, 0xFEU));
        assert(ivory_disasm_word(0xF8001001U, w2, lines) == 2U);
        assert(strcmp(lines[0].operand, "(imm 254)") == 0);
        assert(strcmp(lines[1].operand, "(imm 254)") == 0);

        /* Verify Ivory opcode bit-6 immediate signedness across all 10 synced opcodes */
        static const uint8_t unsigned_ops[7] = {
            OP_PUSH, OP_PUSH_ADDRESS_SP_RELATIVE, OP_UNARY_MINUS,
            OP_ADD, OP_SUB, OP_32_BIT_PLUS, OP_32_BIT_DIFFERENCE
        };
        for (size_t i = 0; i < 7U; i++) {
            IvoryWord wu = make_packed(IVORY_CDR_NEXT,
                                       hw_addr(unsigned_ops[i], IVORY_ADDR_IMMEDIATE, 200U),
                                       hw_op(OP_NO_OP, 0U));
            assert(ivory_disasm_word(0xF8001002U, wu, lines) == 2U);
            assert(strcmp(lines[0].operand, "(imm 200)") == 0);
        }
        static const uint8_t signed_ops[3] = {
            OP_ROT, OP_LSH, OP_LSHC_BIGNUM_STEP
        };
        for (size_t i = 0; i < 3U; i++) {
            IvoryWord ws = make_packed(IVORY_CDR_NEXT,
                                       hw_addr(signed_ops[i], IVORY_ADDR_IMMEDIATE, 0xFFU),
                                       hw_addr(signed_ops[i], IVORY_ADDR_IMMEDIATE, 0xFEU));
            assert(ivory_disasm_word(0xF8001003U, ws, lines) == 2U);
            assert(strcmp(lines[0].operand, "(imm -1)") == 0);
            assert(strcmp(lines[1].operand, "(imm -2)") == 0);
        }
    }

    /* Format 2 branches: -512, 0 (trap-if), +511 */
    {
        IvoryWord w = make_packed(IVORY_CDR_NEXT,
                                  hw_op(OP_BRANCH_FALSE, 0x200U), /* -512 */
                                  hw_op(OP_BRANCH_TRUE, 0x1FFU)); /* +511 */
        IvoryDisasmLine lines[2];
        assert(ivory_disasm_word(0xF8002000U, w, lines) == 2U);
        assert(lines[0].has_branch_target);
        assert(lines[0].branch_target_vma == 0xF8001F00U && !lines[0].branch_target_odd);
        assert(lines[1].has_branch_target);
        assert(lines[1].branch_target_vma == 0xF8002100U && !lines[1].branch_target_odd);

        IvoryWord w0 = make_packed(IVORY_CDR_NEXT, hw_op(OP_BRANCH_FALSE, 0U), hw_op(OP_NO_OP, 0U));
        assert(ivory_disasm_word(0xF8002000U, w0, lines) == 2U);
        assert(strstr(lines[0].annotation, "trap-if") != NULL);
    }

    /* Format 3 LDB vs DPB byte specifier polarity */
    {
        /* LDB (byte 8 16): size-1=7 -> (7<<5)=0xE0, rot=(32-16)&31=16 -> 0xF0 */
        /* DPB (byte 8 16): size-1=7 -> (7<<5)=0xE0, pos=16 -> 0xF0 */
        /* LDB (byte 4 5): rot=(32-5)&31=27 -> (3<<5)|27 = 0x7B */
        /* DPB (byte 4 5): pos=5 -> (3<<5)|5 = 0x65 */
        IvoryWord w = make_packed(IVORY_CDR_NEXT, hw_op(OP_LDB, 0x7BU), hw_op(OP_DPB, 0x65U));
        IvoryDisasmLine lines[2];
        assert(ivory_disasm_word(0xF8003000U, w, lines) == 2U);
        assert(strcmp(lines[0].operand, "(byte 4 5)") == 0);
        assert(strcmp(lines[1].operand, "(byte 4 5)") == 0);
    }

    /* Format 4 ENTRY & CDR-JUMP / CDR-NIL */
    {
        IvoryWord w = make_packed(IVORY_CDR_NEXT,
                                  hw_op(OP_ENTRY_REST_NOT_ACCEPTED, 2U),
                                  hw_op(0U, 4U));
        IvoryDisasmLine lines[2];
        assert(ivory_disasm_word(0xF8004000U, w, lines) == 2U);
        assert(strcmp(lines[0].mnemonic, "entry-rest-not-accepted") == 0);
        assert(strcmp(lines[0].operand, "min=2 max=4") == 0);

        IvoryWord wj = make_packed(IVORY_CDR_JUMP, hw_op(OP_BRANCH, 4U), hw_op(OP_NO_OP, 0U));
        assert(ivory_disasm_word(0xF8004001U, wj, lines) == 2U);
        assert(strstr(lines[0].annotation, "CDR-JUMP") != NULL);

        IvoryWord wn = make_packed(IVORY_CDR_NIL, hw_op(OP_NO_OP, 0U), hw_op(OP_NO_OP, 0U));
        assert(ivory_disasm_word(0xF8004002U, wn, lines) == 2U);
        assert(strstr(lines[0].annotation, "CDR-NIL") != NULL);
    }

    /* Fullwords: all 8 call starters + inline constants + illegal fullword */
    for (int d = 0; d < 64; d++) {
        assert(ivory_disasm_dtp_name((uint8_t)d) != NULL);
        assert(ivory_disasm_dtp_keyword((uint8_t)d)[0] == ':');
        if (d < 060) {
            IvoryWord fw = ivory_make_word(IVORY_CDR_NEXT, (IvoryDataType)d, 0x12345678U);
            IvoryDisasmLine lines[2];
            assert(ivory_disasm_word(0xF8005000U, fw, lines) == 1U);
            assert(lines[0].is_fullword);
            char lisp[384];
            assert(ivory_disasm_format_lisp_word(0xF8005000U, fw, NULL, lisp, sizeof(lisp)) > 8U);
        }
    }

    printf("PASS test_all_opcodes_and_formats\n");
}

static void write_ram_word(IvoryMem *mem, uint32_t vma, IvoryWord w) {
    uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
    assert(pma < mem->ram_words);
    mem->ram[pma] = w;
}

static void write_art_string(IvoryMem *mem, uint32_t vma, const char *s) {
    size_t len = strlen(s);
    IvoryWord hdr;
    hdr.raw = 0U;
    hdr.array_header.data_type = DTP_HEADER_I;
    hdr.array_header.header_type = IVORY_HEADER_I_ARRAY;
    hdr.array_header.element_type = IVORY_ARRAY_ELT_CHARACTER;
    hdr.array_header.byte_packing = 2U; /* 4 chars/word */
    hdr.array_header.long_prefix_bit = 0U;
    hdr.array_header.short_length = (uint32_t)len;
    write_ram_word(mem, vma, hdr);

    uint32_t nwords = (uint32_t)((len + 3U) / 4U);
    for (uint32_t i = 0U; i < nwords; i++) {
        uint32_t val = 0U;
        for (uint32_t b = 0U; b < 4U; b++) {
            size_t idx = (size_t)i * 4U + b;
            if (idx < len) {
                val |= ((uint32_t)(unsigned char)s[idx]) << (b * 8U);
            }
        }
        write_ram_word(mem, vma + 1U + i, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val));
    }
}

static void test_symbol_walker_and_stack(void) {
    IvoryCoreLoader loader;
    memset(&loader, 0, sizeof(loader));
    char err[256] = {0};
    const char *so_path =
#if defined(_WIN32)
        "build-win/libivory_core.dll";
#else
        "build/libivory_core.so";
#endif
    assert(ivory_core_loader_open(&loader, so_path, err, sizeof(err)) == IVORY_OK);
    const IvoryCoreApi *api = loader.api;

    IvoryCpu *cpu = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(cpu && mem && board);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 262144U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);

    /* 1. Build synthetic ART-STRING ("FOO-FN") and package ("SI") */
    uint32_t str_fn_vma = 0xF8010000U;
    uint32_t str_pkg_vma = 0xF8010020U;
    uint32_t pkg_obj_vma = 0xF8010040U;
    uint32_t sym_vma = 0xF8010060U;

    write_art_string(mem, str_fn_vma, "FOO-FN");
    write_art_string(mem, str_pkg_vma, "SI");
    write_ram_word(mem, pkg_obj_vma + 0U, ivory_make_word(IVORY_CDR_NEXT, DTP_HEADER_P, 0U));
    write_ram_word(mem, pkg_obj_vma + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, str_pkg_vma));

    /* DTP-SYMBOL: +0=DTP-HEADER-P(pname), +1=val, +2=fn, +3=plist, +4=package */
    write_ram_word(mem, sym_vma + 0U, ivory_make_word(IVORY_CDR_NEXT, DTP_HEADER_P, str_fn_vma));
    write_ram_word(mem, sym_vma + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U));
    write_ram_word(mem, sym_vma + 2U, ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U));
    write_ram_word(mem, sym_vma + 3U, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, 0xF8041200U));
    write_ram_word(mem, sym_vma + 4U, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, pkg_obj_vma));

    char buf[128];
    assert(ivory_sym_read_string(api, cpu, str_fn_vma, buf, sizeof(buf)));
    assert(strcmp(buf, "FOO-FN") == 0);

    assert(ivory_sym_format_symbol(api, cpu,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, sym_vma),
                                   buf, sizeof(buf)));
    assert(strcmp(buf, "SI:FOO-FN") == 0);

    /* 2. Forwarding cycle cap (must terminate cleanly and return false) */
    uint32_t cyc_a = 0xF8010100U;
    uint32_t cyc_b = 0xF8010101U;
    write_ram_word(mem, cyc_a, ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, cyc_b));
    write_ram_word(mem, cyc_b, ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, cyc_a));
    IvoryWord tmp;
    assert(!ivory_sym_follow_word(api, cpu, cyc_a, &tmp, NULL));

    /* 3. Synthetic DTP-COMPILED-FUNCTION with CCA-EXTRA-INFO list (SI:FOO-FN . NIL) */
    uint32_t cca_vma = 0xF8011000U;
    uint32_t extra_cons_vma = 0xF8011040U;
    write_ram_word(mem, extra_cons_vma, ivory_make_word(IVORY_CDR_NIL, DTP_SYMBOL, sym_vma));

    IvoryWord fn_hdr;
    fn_hdr.raw = 0U;
    fn_hdr.compiled_fn_header.data_type = DTP_HEADER_I;
    fn_hdr.compiled_fn_header.header_type = IVORY_HEADER_I_COMPILED_FUNCTION;
    fn_hdr.compiled_fn_header.total_size = 10U;  /* 2 hdr + 7 code + 1 suffix */
    fn_hdr.compiled_fn_header.suffix_size = 1U;
    write_ram_word(mem, cca_vma + 0U, fn_hdr);
    write_ram_word(mem, cca_vma + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U));
    for (uint32_t i = 2U; i < 9U; i++) {
        write_ram_word(mem, cca_vma + i, make_packed(IVORY_CDR_NEXT, hw_op(OP_NO_OP, 0U), hw_op(OP_NO_OP, 0U)));
    }
    write_ram_word(mem, cca_vma + 9U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, extra_cons_vma));

    IvorySymFuncInfo fi;
    assert(ivory_sym_resolve_pc(api, cpu, cca_vma + 5U, &fi));
    assert(fi.found && fi.entry_vma == cca_vma + 2U && fi.word_offset == 3U);
    assert(strcmp(fi.name, "SI:FOO-FN") == 0);

    /* 4. Stack-cache-resident frames (verifies stack_cache ring indexing + FP+0/FP+1 order) */
    cpu->stack_cache_lower_bound = 0xF8000000U;
    uint32_t fp0 = 0xF8000000U;
    uint32_t fp1 = 0xF8000008U;
    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fp1);
    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fp1 + 3U);
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, cca_vma + 5U);
    cpu->cr.raw = 0U;
    cpu->cr.bits.caller_frame_size = 8U;
    cpu->cr.bits.argument_size = 3U;
    cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    IvoryControlRegister caller_cr;
    caller_cr.raw = 0U;
    caller_cr.bits.caller_frame_size = 0U;
    caller_cr.bits.argument_size = 2U;

    /* Put frame 1 header ONLY in cpu->stack_cache (RAM stays zeroed) */
    cpu->stack_cache[fp1 & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] =
        ivory_make_word(IVORY_CDR_JUMP, DTP_ODD_PC, cca_vma + 3U);
    cpu->stack_cache[(fp1 + 1U) & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] =
        ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, caller_cr.raw);
    cpu->stack_cache[(fp1 + 2U) & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    (void)fp0;

    IvorySymFrame frames[8];
    size_t nf = ivory_sym_backtrace(api, cpu, frames, 8U);
    assert(nf == 2U);
    assert(frames[0].fp == fp1 && frames[0].pc_vma == cca_vma + 5U && !frames[0].pc_odd);
    assert(strcmp(frames[0].fn.name, "SI:FOO-FN") == 0 && frames[0].fn.word_offset == 3U);
    assert(frames[1].fp == fp0 && frames[1].pc_vma == cca_vma + 3U && frames[1].pc_odd);
    assert(strcmp(frames[1].fn.name, "SI:FOO-FN") == 0 && frames[1].fn.word_offset == 1U);

    /* 5. Trap info resolution with ERROR microstate on stack */
    cpu->last_trap = IVORY_TRAP_ERROR;
    cpu->last_fault_vma = 0xF8012345U;
    IvorySymTrapInfo ti;
    ivory_sym_resolve_trap(api, cpu, &ti);
    assert(strcmp(ti.trap_name, "ERROR") == 0);
    assert(ti.has_microstate && ti.microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    assert(strcmp(ti.microstate_name, "MEMORY-DATA-ERROR") == 0);

    api->ivory_mem_destroy(mem);
    free(cpu);
    free(mem);
    free(board);
    ivory_core_loader_close(&loader);
    printf("PASS test_symbol_walker_and_stack\n");
}

static int emit_golden_corpus(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "cannot open %s\n", path);
        return 1;
    }

    static const uint32_t k_base = 0xF8007162U;
    fprintf(fp, "(module :arch :ivory-rev4 :format :raw-words\n");
    fprintf(fp, "  (section :vma #x%08X :name :code\n", k_base);

    uint32_t vma = k_base;
    /* Emit all 256 opcodes + key edge cases + all 4 CDR codes + fullwords */
    for (int op = 0; op < 256; op++) {
        uint32_t imm_e = (uint32_t)((op * 17 + 3) & 0x3FF);
        uint32_t imm_o = (uint32_t)((op * 29 + 7) & 0x3FF);
        if (op == OP_NO_OP || op == OP_HALT || op == OP_LOCATE_LOCALS) {
            imm_e = 0U;
        }
        IvoryWord w = make_packed((uint8_t)(op & 3), hw_op((uint8_t)op, imm_e),
                                  hw_op((uint8_t)((255 - op) & 0xFF), imm_o));
        char buf[384];
        (void)ivory_disasm_format_lisp_word(vma, w, NULL, buf, sizeof(buf));
        fprintf(fp, "%s\n", buf);
        vma++;
    }

    /* Fullwords: all 8 call starters across all 4 CDR codes + sample constants */
    for (int d = 0; d < 060; d++) {
        IvoryWord fw = ivory_make_word((IvoryCdrCode)(d & 3), (IvoryDataType)d,
                                       0xF8000000U + ((uint32_t)d * 0x101U));
        char buf[384];
        (void)ivory_disasm_format_lisp_word(vma, fw, NULL, buf, sizeof(buf));
        fprintf(fp, "%s\n", buf);
        vma++;
    }

    fprintf(fp, "  ))\n");
    fclose(fp);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--emit-golden") == 0) {
        return emit_golden_corpus(argv[2]);
    }
    test_all_opcodes_and_formats();
    test_symbol_walker_and_stack();
    printf("ALL test_disasm PASSED\n");
    return 0;
}
