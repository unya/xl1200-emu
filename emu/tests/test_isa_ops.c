/* SPDX-License-Identifier: MIT */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ivory_emu.h"
#include "ivory_hw.h"

/* -------------------------------------------------------------------------
 * Minimal local test harness & CPU/memory stubs (strictly unit-test local)
 * ------------------------------------------------------------------------- */

#define TEST_MEM_CAP 4096U
#define TEST_TRAP_STATUS IVORY_ERR_OOM

typedef struct {
    bool      used;
    uint32_t  vma;
    IvoryWord word;
} TestMemSlot;

static TestMemSlot g_mem[TEST_MEM_CAP];

static bool            g_trap_fired = false;
static IvoryTrapVector g_last_trap = 0;
static uint32_t        g_last_fault_vma = 0;
static uint32_t        g_last_microstate = 0;
static bool            g_last_post_trap = false;
static uint32_t        g_last_num_extra_args = 0;
static IvoryWord       g_last_extra_args[4];
static bool            g_fault_read_enabled = false;
static uint32_t        g_fault_read_vma = 0;
static IvoryTrapVector g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define TEST_NIL    ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, 0xF8041200U)
#define TEST_T      ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, 0xF8041208U)
#define TEST_FIX(n) ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)(int32_t)(n))

static void mem_reset(void) {
    memset(g_mem, 0, sizeof(g_mem));
}

static uint32_t mem_hash(uint32_t vma) {
    return (vma * 2654435761U) & (TEST_MEM_CAP - 1U);
}

static void mem_put(uint32_t vma, IvoryWord word) {
    uint32_t idx = mem_hash(vma);
    for (uint32_t i = 0; i < TEST_MEM_CAP; i++) {
        uint32_t pos = (idx + i) & (TEST_MEM_CAP - 1U);
        if (!g_mem[pos].used || g_mem[pos].vma == vma) {
            g_mem[pos].used = true;
            g_mem[pos].vma = vma;
            g_mem[pos].word = word;
            return;
        }
    }
    fprintf(stderr, "TEST_MEM_CAP overflow\n");
    abort();
}

static IvoryWord mem_get(uint32_t vma) {
    uint32_t idx = mem_hash(vma);
    for (uint32_t i = 0; i < TEST_MEM_CAP; i++) {
        uint32_t pos = (idx + i) & (TEST_MEM_CAP - 1U);
        if (!g_mem[pos].used) {
            break;
        }
        if (g_mem[pos].vma == vma) {
            return g_mem[pos].word;
        }
    }
    return TEST_NIL;
}

static void trap_reset(void) {
    g_trap_fired = false;
    g_last_trap = 0;
    g_last_fault_vma = 0;
    g_last_microstate = 0;
    g_last_post_trap = false;
    g_last_num_extra_args = 0;
    memset(g_last_extra_args, 0, sizeof(g_last_extra_args));
    g_fault_read_enabled = false;
    g_fault_read_vma = 0;
}

static void cpu_init_test(IvoryCpu *cpu) {
    memset(cpu, 0, sizeof(*cpu));
    mem_reset();
    trap_reset();

    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000100U);
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000110U);
    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000120U);
    cpu->stack_cache_lower_bound = 0xF8000100U;
    cpu->stack_cache_overflow_limit = 0xF8000170U;
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    cpu->fp_coprocessor_present = 1;

    mem_put(0xF8041200U, ivory_make_word(IVORY_CDR_NIL, DTP_NIL, 0xF8041200U));
    mem_put(0xF8041208U, ivory_make_word(IVORY_CDR_NIL, DTP_SYMBOL, 0xF8041208U));
}

IvoryStatus ivory_cpu_read_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord *out) {
    (void)cpu;
    *out = mem_get(vma);
    return IVORY_OK;
}

IvoryStatus ivory_cpu_write_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord val) {
    if ((uint32_t)(vma - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE) {
        cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] = val;
    }
    mem_put(vma, val);
    return IVORY_OK;
}

IvoryStatus ivory_cpu_push(IvoryCpu *cpu, IvoryWord val) {
    cpu->sp.q.pointer += 1U;
    uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
    if ((uint32_t)(sp_vma - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE) {
        cpu->stack_cache[sp_vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] = val;
    }
    cpu->scratchpad[0] = val;
    mem_put(sp_vma, val);
    return IVORY_OK;
}

IvoryStatus ivory_cpu_pop(IvoryCpu *cpu, IvoryWord *out) {
    *out = mem_get(cpu->sp.q.pointer);
    cpu->sp.q.pointer -= 1U;
    return IVORY_OK;
}

IvoryWord ivory_cpu_tos(const IvoryCpu *cpu) {
    return mem_get(cpu->sp.q.pointer);
}

IvoryStatus ivory_cpu_take_trap_args(IvoryCpu *cpu, IvoryTrapVector trap,
                                     uint32_t fault_vma, uint32_t microstate, bool post_trap,
                                     const IvoryWord *extra_args, uint32_t num_extra_args) {
    (void)cpu;
    g_trap_fired = true;
    g_last_trap = trap;
    g_last_fault_vma = fault_vma;
    g_last_microstate = microstate;
    g_last_post_trap = post_trap;
    g_last_num_extra_args = num_extra_args;
    for (uint32_t i = 0U; i < num_extra_args && i < 4U; i++) {
        g_last_extra_args[i] = extra_args[i];
    }
    return TEST_TRAP_STATUS;
}

IvoryStatus ivory_cpu_take_trap(IvoryCpu *cpu, IvoryTrapVector trap,
                                uint32_t fault_vma, uint32_t microstate, bool post_trap) {
    return ivory_cpu_take_trap_args(cpu, trap, fault_vma, microstate, post_trap, NULL, 0U);
}

static uint32_t follow_forwarding(uint32_t vma, IvoryMemCycle cycle, IvoryWord *out_word) {
    uint32_t cur = vma;
    for (int hop = 0; hop < 8; hop++) {
        IvoryWord w = mem_get(cur);
        IvoryDataType dtp = (IvoryDataType)w.q.data_type;
        bool forward = false;
        if (cycle == IVORY_MEM_DATA_READ || cycle == IVORY_MEM_DATA_WRITE) {
            if (dtp == DTP_ONE_Q_FORWARD || dtp == DTP_HEADER_FORWARD ||
                dtp == DTP_ELEMENT_FORWARD || dtp == DTP_EXTERNAL_VALUE_CELL_POINTER) {
                forward = true;
            }
        } else if (cycle == IVORY_MEM_CDR_READ) {
            if (dtp == DTP_HEADER_FORWARD || dtp == DTP_ELEMENT_FORWARD) {
                forward = true;
            }
        } else if (cycle == IVORY_MEM_HEADER_READ || cycle == IVORY_MEM_STRUCTURE_OFFSET) {
            if (dtp == DTP_HEADER_FORWARD) {
                forward = true;
            }
        }
        if (!forward) {
            *out_word = w;
            return cur;
        }
        cur = w.q.pointer;
    }
    *out_word = mem_get(cur);
    return cur;
}

IvoryStatus ivory_mem_cycle_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord *out,
                                 uint32_t *resolved_vma) {
    (void)addr_dtp;
    if (g_fault_read_enabled && vma == g_fault_read_vma) {
        return ivory_cpu_take_trap(cpu, g_fault_read_trap, vma, 0U, false);
    }
    IvoryWord w = TEST_NIL;
    uint32_t res = follow_forwarding(vma, cycle, &w);
    *out = w;
    if (resolved_vma != NULL) {
        *resolved_vma = res;
    }
    return IVORY_OK;
}

IvoryStatus ivory_fast_data_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryWord *out) {
    return ivory_mem_cycle_read(cpu, vma, addr_dtp, IVORY_MEM_DATA_READ, out, NULL);
}

IvoryStatus ivory_mem_cycle_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                  IvoryMemCycle cycle, IvoryWord val,
                                  uint32_t *resolved_vma) {
    (void)cpu;
    (void)addr_dtp;
    IvoryWord existing = TEST_NIL;
    uint32_t res = follow_forwarding(vma, cycle, &existing);
    if (cycle == IVORY_MEM_DATA_WRITE) {
        IvoryWord merged = ivory_make_word((IvoryCdrCode)existing.q.cdr_code,
                                           (IvoryDataType)val.q.data_type,
                                           val.q.pointer);
        mem_put(res, merged);
    } else {
        mem_put(res, val);
    }
    if (resolved_vma != NULL) {
        *resolved_vma = res;
    }
    return IVORY_OK;
}

/* -------------------------------------------------------------------------
 * Test assertion helpers
 * ------------------------------------------------------------------------- */

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define CHECK_WORD_EQ(actual, expected) do { \
    IvoryWord _a = (actual); \
    IvoryWord _e = (expected); \
    if (_a.raw != _e.raw) { \
        fprintf(stderr, "FAIL %s:%d: word mismatch: got cdr=%u dtp=0%02o ptr=0x%08X, " \
                "expected cdr=%u dtp=0%02o ptr=0x%08X\n", \
                __FILE__, __LINE__, \
                (unsigned)_a.q.cdr_code, (unsigned)_a.q.data_type, (unsigned)_a.q.pointer, \
                (unsigned)_e.q.cdr_code, (unsigned)_e.q.data_type, (unsigned)_e.q.pointer); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    g_tests_run++; \
    int _before = g_tests_failed; \
    fn(); \
    if (g_tests_failed == _before) { \
        printf("PASS %s\n", #fn); \
    } \
} while (0)

static IvoryHalfwordInstr make_stack_instr(uint16_t opcode, uint8_t mode, uint8_t offset) {
    IvoryHalfwordInstr instr;
    instr.raw = 0;
    instr.stack_op.opcode = opcode;
    instr.stack_op.mode = mode;
    instr.stack_op.offset = offset;
    return instr;
}

static IvoryHalfwordInstr make_immed10_instr(uint16_t opcode, int32_t imm10) {
    IvoryHalfwordInstr instr;
    instr.raw = 0;
    instr.immed10_op.opcode = opcode;
    instr.immed10_op.immed10 = (uint16_t)(imm10 & 0x3FF);
    return instr;
}

static uint32_t make_alu_ctl(uint8_t byte_r, uint8_t byte_s, uint8_t func_bits,
                             uint8_t func_class, uint8_t cond, uint8_t cond_sense,
                             uint8_t out_cond, uint8_t exc, uint8_t load_cin) {
    IvoryAluControlRegister r;
    r.raw = 0;
    r.bits.byte_r = byte_r;
    r.bits.byte_s = byte_s;
    r.bits.function_bits = func_bits;
    r.bits.function_class = func_class;
    r.bits.condition = cond;
    r.bits.condition_sense = cond_sense;
    r.bits.output_condition = out_cond;
    r.bits.enable_condition_exception = exc;
    r.bits.enable_load_cin = load_cin;
    return r.raw;
}

static IvoryWord make_array_hdr(IvoryArrayElementType elt_type, uint32_t packing,
                                uint32_t length, uint32_t leader_len) {
    IvoryWord w = TEST_NIL;
    w.q.cdr_code = IVORY_CDR_NEXT;
    w.q.data_type = DTP_HEADER_I;
    w.array_header.header_type = IVORY_HEADER_I_ARRAY;
    w.array_header.element_type = elt_type;
    w.array_header.byte_packing = packing;
    w.array_header.short_length = length;
    w.array_header.leader_length = leader_len;
    w.array_header.long_prefix_bit = 0;
    return w;
}

/* -------------------------------------------------------------------------
 * 1. Format 1 Operand & Stack Operations Tests (isa_stack.c)
 * ------------------------------------------------------------------------- */

static void test_format1_addressing_and_stack_ops(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    mem_put(cpu.fp.q.pointer + 2U, TEST_FIX(11));
    mem_put(cpu.lp.q.pointer + 3U, TEST_FIX(22));
    mem_put(cpu.sp.q.pointer - 1U, TEST_FIX(33));
    mem_put(cpu.sp.q.pointer,      TEST_FIX(44));

    IvoryWord out = TEST_NIL;
    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_FP, 2),
                                    false, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(11));

    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_LP, 3),
                                    false, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(22));

    /* Mode 2: SP-relative (SP + offset - 255): offset 254 -> SP - 1 */
    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_SP, 254),
                                    false, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(33));

    /* Mode 2 with offset 0 (SP-pop): pops TOS */
    uint32_t sp_before = cpu.sp.q.pointer;
    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_SP, 0),
                                    false, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(44));
    CHECK(cpu.sp.q.pointer == sp_before - 1U);

    /* Mode 3: signed vs unsigned immediate */
    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xFE),
                                    true, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(-2));
    CHECK(ivory_cpu_resolve_operand(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xFE),
                                    false, false, &out) == IVORY_OK);
    CHECK_WORD_EQ(out, TEST_FIX(254));

    /* PUSH, POP, MOVEM, PUSH-N-NILS, PUSH-ADDRESS, PUSH-ADDRESS-SP-RELATIVE */
    cpu_init_test(&cpu);
    mem_put(cpu.fp.q.pointer + 5U, TEST_FIX(99));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH, IVORY_ADDR_FP, 5)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(99));

    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_MOVEM, IVORY_ADDR_LP, 2)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.lp.q.pointer + 2U), TEST_FIX(99));
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(99));

    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_POP, IVORY_ADDR_LP, 4)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.lp.q.pointer + 4U), TEST_FIX(99));
    CHECK(cpu.sp.q.pointer == 0xF8000120U);

    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_N_NILS, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == 0xF8000123U);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer), TEST_NIL);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 2U), TEST_NIL);

    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_ADDRESS, IVORY_ADDR_FP, 5)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.fp.q.pointer + 5U));

    /* PUSH-ADDRESS-SP-RELATIVE: SP_initial - arg - 1 across Immediate, SP|255, SP-pop, FP, LP */
    uint32_t sp_rel_before = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_ADDRESS_SP_RELATIVE,
                                                      IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, sp_rel_before - 3U));

    /* SP|255 (mode=2, off=255): reads TOS fixnum without popping; result = sp_initial - tos - 1 */
    ivory_cpu_push(&cpu, TEST_FIX(4));
    sp_rel_before = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_ADDRESS_SP_RELATIVE,
                                                      IVORY_ADDR_SP, 255)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == sp_rel_before + 1U);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, sp_rel_before - 5U));

    /* SP-pop (mode=2, off=0): pops TOS fixnum, MUST use sp_initial BEFORE the pop */
    ivory_cpu_push(&cpu, TEST_FIX(3));
    sp_rel_before = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_ADDRESS_SP_RELATIVE,
                                                      IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == sp_rel_before);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, sp_rel_before - 4U));

    /* Non-fixnum operand on SP|255 must fire IVORY_TRAP_ERROR with WTA(1, FIXNUM) */
    trap_reset();
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PUSH_ADDRESS_SP_RELATIVE,
                                                      IVORY_ADDR_SP, 255)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR &&
          g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);

    /* SET-SP-TO-ADDRESS & SET-SP-TO-ADDRESS-SAVE-TOS (preserves all 40 bits & refreshes scratchpad[0]) */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(10));
    ivory_cpu_push(&cpu, TEST_FIX(20));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 777U));
    uint32_t save_target = cpu.sp.q.pointer - 2U;
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_SET_SP_TO_ADDRESS_SAVE_TOS,
                                                      IVORY_ADDR_SP, 253)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == save_target);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 777U));
    CHECK_WORD_EQ(cpu.scratchpad[0], ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 777U));
    ivory_cpu_write_stack(&cpu, cpu.lp.q.pointer + 1U, TEST_FIX(321));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_SET_SP_TO_ADDRESS,
                                                      IVORY_ADDR_LP, 1)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == cpu.lp.q.pointer + 1U);
    CHECK_WORD_EQ(cpu.scratchpad[0], TEST_FIX(321));

    /* STACK-BLT (to = pop, from = operand): copies from..sp to to.. and sets sp = to + count - 1 */
    cpu_init_test(&cpu);
    uint32_t src = cpu.fp.q.pointer + 32U; /* 0xF8000120.. */
    uint32_t dst = cpu.fp.q.pointer + 1U;  /* shift downward to fp+1..fp+3 */
    ivory_cpu_push(&cpu, TEST_FIX(101));
    ivory_cpu_push(&cpu, TEST_FIX(102));
    ivory_cpu_push(&cpu, TEST_FIX(103));
    CHECK(cpu.sp.q.pointer == src + 3U);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, dst));
    mem_put(cpu.fp.q.pointer + 10U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, src + 1U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_STACK_BLT, IVORY_ADDR_FP, 10)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(dst + 0U), TEST_FIX(101));
    CHECK_WORD_EQ(mem_get(dst + 1U), TEST_FIX(102));
    CHECK_WORD_EQ(mem_get(dst + 2U), TEST_FIX(103));
    CHECK(cpu.sp.q.pointer == dst + 2U);

    /* STACK-BLT-ADDRESS */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(201));
    ivory_cpu_push(&cpu, TEST_FIX(202));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.lp.q.pointer));
    /* source is SP - 1 (201) at sp-relative offset 254 (note to is popped AFTER resolving address!) */
    /* Wait: resolve_address(FP, 33) -> 0xF8000121 (slot containing 201) */
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_STACK_BLT_ADDRESS, IVORY_ADDR_FP, 33)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.lp.q.pointer + 0U), TEST_FIX(201));
    CHECK_WORD_EQ(mem_get(cpu.lp.q.pointer + 1U), TEST_FIX(202));
    CHECK(cpu.sp.q.pointer == cpu.lp.q.pointer + 1U);
}

/* -------------------------------------------------------------------------
 * 2. Predicates (canonical T/NIL + SP-pop evaluation order + NO-POP)
 * ------------------------------------------------------------------------- */

static void test_predicates_canonical_t_nil_and_order(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* EQ: explicit operand (SP-pop, offset=0) evaluated BEFORE implicit pop */
    ivory_cpu_push(&cpu, TEST_FIX(7));
    ivory_cpu_push(&cpu, TEST_FIX(7));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EQ, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    CHECK(cpu.sp.q.pointer == 0xF8000121U);

    /* EQ-NO-POP leaves arg1 on stack and pushes T/NIL */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(7));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EQ_NO_POP, IVORY_ADDR_IMMEDIATE, 8)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == 0xF8000122U);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(7));
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* LESSP & GREATERP: explicit operand is LAST arg */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_LESSP, IVORY_ADDR_IMMEDIATE, 10)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T); /* 5 < 10 -> T */
    CHECK(cpu.sp.q.pointer == 0xF8000121U);

    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_GREATERP, IVORY_ADDR_IMMEDIATE, 10)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* ZEROP, PLUSP, MINUSP, UNSIGNED_LESSP, LOGTEST */
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_ZEROP, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_MINUSP, IVORY_ADDR_IMMEDIATE, (uint8_t)-3)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_PLUSP, IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_UNSIGNED_LESSP,
                                                      IVORY_ADDR_IMMEDIATE, (uint8_t)-1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T); /* 1u < 0xFFFFFFFFu */

    /* UNSIGNED-LESSP / -NO-POP compare raw 32-bit unsigned pointers of ANY data types */
    mem_put(cpu.fp.q.pointer + 5U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8002000U));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0xF8001000U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_UNSIGNED_LESSP, IVORY_ADDR_FP, 5)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8003000U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_UNSIGNED_LESSP_NO_POP,
                                                      IVORY_ADDR_FP, 5)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8003000U));

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x00000010U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_UNSIGNED_LESSP,
                                                      IVORY_ADDR_IMMEDIATE, 0x20)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(0x0C));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_LOGTEST, IVORY_ADDR_IMMEDIATE, 0x05)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* EQUAL-NUMBER: +0.0 == -0.0 numerically */
    cpu_init_test(&cpu);
    uint32_t pos0 = 0x00000000U;
    uint32_t neg0 = 0x80000000U;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, pos0));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, neg0));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EQUAL_NUMBER, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* EQL: +0.0 vs -0.0 must be NIL (distinct bit patterns) */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, pos0));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, neg0));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EQL, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* TYPE-MEMBER-0..3 (Format 2 / immed10): bits <9:8> form low 2 bits of 4-bit field */
    cpu_init_test(&cpu);
    /* DTP_FIXNUM = 010 (8) -> field = 2 (8..15), bit 0 in mask = 0x01 */
    ivory_cpu_push(&cpu, TEST_FIX(42));
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_TYPE_MEMBER_0, (2 << 8) | 0x01)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* DTP_SINGLE_FLOAT = 013 (11) -> bit 3 = 0x08; check mask 0x01 returns NIL and leaves TOS */
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x3F800000U));
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_TYPE_MEMBER_NO_POP_0, (2 << 8) | 0x01)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x3F800000U));

    /*
     * Regression for -NO-POP arithmetic predicate post-traps (sys/iarithdefs.lisp:221-252):
     * All 5 -NO-POP handlers return 2 values (VALUES arg1 result), so the emulator MUST pop
     * arg1 before taking the post-trap (new_fp = sp + 1 == old_sp) so returning 2 values
     * overwrites arg1 at old_sp and pushes result at old_sp + 1 without shifting SP by +1.
     */
    const IvoryWord sf_075 = ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x3F400000U); /* 0.75 */
    const IvoryWord sf_nan = ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x7FC00000U); /* qNaN */
    const IvoryWord big_a = ivory_make_word(IVORY_CDR_NEXT, DTP_BIGNUM, 0x20001000U);
    const IvoryWord big_b = ivory_make_word(IVORY_CDR_NEXT, DTP_BIGNUM, 0x20002000U);

    /* GREATERP-NO-POP / LESSP-NO-POP / EQUAL-NUMBER-NO-POP: 0.75 vs immediate fixnum 0 */
    const uint8_t cmp_no_pop_ops[3] = {
        OP_GREATERP_NO_POP, OP_LESSP_NO_POP, OP_EQUAL_NUMBER_NO_POP
    };
    for (size_t i = 0; i < 3U; i++) {
        cpu_init_test(&cpu);
        trap_reset();
        ivory_cpu_push(&cpu, sf_075);
        uint32_t old_sp = cpu.sp.q.pointer;
        CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(cmp_no_pop_ops[i],
                                                          IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
        CHECK(g_trap_fired && g_last_post_trap);
        CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE |
                              (((uint32_t)cmp_no_pop_ops[i] & 0x1FU) << 6) |
                              ((DTP_SINGLE_FLOAT & 7U) << 3) | (DTP_FIXNUM & 7U)));
        CHECK(g_last_num_extra_args == 2U);
        CHECK_WORD_EQ(g_last_extra_args[0], sf_075);
        CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(0));
        /* arg1 popped: new_fp = cpu.sp + 1 == old_sp */
        CHECK(cpu.sp.q.pointer == old_sp - 1U);
        /* Simulate ReturnMultiple of 2 values (VALUES arg1 T): restores exact stack alignment */
        ivory_cpu_push(&cpu, g_last_extra_args[0]);
        ivory_cpu_push(&cpu, TEST_T);
        CHECK(cpu.sp.q.pointer == old_sp + 1U);
        CHECK_WORD_EQ(mem_get(old_sp), sf_075);
        CHECK_WORD_EQ(mem_get(old_sp + 1U), TEST_T);
    }

    /* GREATERP-NO-POP with single-float NaN (FPA enabled, SR2.INV=1) + FP operand also pops arg1 */
    cpu_init_test(&cpu);
    trap_reset();
    ivory_fpa_write(&cpu, 0624U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0600U, TEST_FIX((int32_t)(0x40U << 24)));
    ivory_fpa_write(&cpu, 0602U, TEST_FIX((int32_t)(0x7DU << 24))); /* INV enabled */
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    mem_put(cpu.fp.q.pointer + 5U, sf_075);
    ivory_cpu_push(&cpu, sf_nan);
    {
        uint32_t old_sp = cpu.sp.q.pointer;
        CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_GREATERP_NO_POP,
                                                          IVORY_ADDR_FP, 5)) == TEST_TRAP_STATUS);
        CHECK(g_trap_fired && g_last_post_trap);
        CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE |
                              ((OP_GREATERP_NO_POP & 0x1FU) << 6) |
                              ((DTP_SINGLE_FLOAT & 7U) << 3) | (DTP_SINGLE_FLOAT & 7U)));
        CHECK(cpu.sp.q.pointer == old_sp - 1U);
    }

    /* EQL-NO-POP: two distinct bignum pointers (SP-pop arg2) pops both arg2 and arg1 */
    cpu_init_test(&cpu);
    trap_reset();
    ivory_cpu_push(&cpu, big_a);
    uint32_t arg1_slot = cpu.sp.q.pointer;
    ivory_cpu_push(&cpu, big_b);
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EQL_NO_POP,
                                                      IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE |
                          ((OP_EQL_NO_POP & 0x1FU) << 6) |
                          ((DTP_BIGNUM & 7U) << 3) | (DTP_BIGNUM & 7U)));
    CHECK(g_last_num_extra_args == 2U);
    CHECK_WORD_EQ(g_last_extra_args[0], big_a);
    CHECK_WORD_EQ(g_last_extra_args[1], big_b);
    /* arg2 popped by SP-pop, arg1 popped by take_pred_arith_trap2 -> new_fp == arg1_slot */
    CHECK(cpu.sp.q.pointer == arg1_slot - 1U);
    ivory_cpu_push(&cpu, g_last_extra_args[0]);
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(cpu.sp.q.pointer == arg1_slot + 1U);
    CHECK_WORD_EQ(mem_get(arg1_slot), big_a);
    CHECK_WORD_EQ(mem_get(arg1_slot + 1U), TEST_NIL);

    /* LOGTEST-NO-POP: bignum vs immediate fixnum pops arg1 */
    cpu_init_test(&cpu);
    trap_reset();
    ivory_cpu_push(&cpu, big_a);
    {
        uint32_t old_sp = cpu.sp.q.pointer;
        CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_LOGTEST_NO_POP,
                                                          IVORY_ADDR_IMMEDIATE, 3)) == TEST_TRAP_STATUS);
        CHECK(g_trap_fired && g_last_post_trap);
        CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE |
                              ((OP_LOGTEST_NO_POP & 0x1FU) << 6) |
                              ((DTP_BIGNUM & 7U) << 3) | (DTP_FIXNUM & 7U)));
        CHECK(g_last_num_extra_args == 2U);
        CHECK_WORD_EQ(g_last_extra_args[0], big_a);
        CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(3));
        CHECK(cpu.sp.q.pointer == old_sp - 1U);
        ivory_cpu_push(&cpu, g_last_extra_args[0]);
        ivory_cpu_push(&cpu, TEST_T);
        CHECK(cpu.sp.q.pointer == old_sp + 1U);
        CHECK_WORD_EQ(mem_get(old_sp), big_a);
        CHECK_WORD_EQ(mem_get(old_sp + 1U), TEST_T);
    }
}

/* -------------------------------------------------------------------------
 * 3. Branches & Loop Instructions
 * ------------------------------------------------------------------------- */

static void test_branches_and_loops(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* Unconditional BRANCH (+3 halfwords from 0x10000 even -> 0x10001 odd) */
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH, 3)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010001U && cpu.pc.q.data_type == DTP_ODD_PC);

    /* BRANCH-TRUE (060): pops 1 */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_T);
    uint32_t sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE, 4)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010002U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(cpu.sp.q.pointer == sp0 - 1U);

    /* BRANCH-TRUE-NO-POP (064): taken -> NO pop; not taken -> NO pop */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_T);
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE_NO_POP, 2)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010001U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(cpu.sp.q.pointer == sp0);

    /* BRANCH-TRUE-ELSE-NO-POP (061): taken -> pops; not taken -> does NOT pop */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_NIL);
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE_ELSE_NO_POP, 2)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(cpu.sp.q.pointer == sp0);

    /* BRANCH-TRUE-AND-EXTRA-POP (062): taken -> pops 2; not taken -> pops 1 */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_FIX(123));
    ivory_cpu_push(&cpu, TEST_T);
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE_AND_EXTRA_POP, 2)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010001U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(cpu.sp.q.pointer == sp0 - 2U);

    /* BRANCH-TRUE-ELSE-EXTRA-POP (061): taken -> pops 1; not taken -> pops 2 */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_FIX(123));
    ivory_cpu_push(&cpu, TEST_NIL);
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_BRANCH_TRUE_ELSE_EXTRA_POP, 2)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == sp0 - 2U);

    /* OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP (077): pops 1 */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_NIL);
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP, 2)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0x00010001U && cpu.sp.q.pointer == sp0 - 1U);

    /* LOOP-DECREMENT-TOS: decrements TOS; branches while > 0; NEVER pops on exit */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_FIX(2));
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, -4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));
    CHECK(cpu.pc.q.pointer == 0x0000FFFEU && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(cpu.sp.q.pointer == sp0);

    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    cpu.current_instruction.raw = 0U;
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, -4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_ODD_PC);
    CHECK(cpu.sp.q.pointer == sp0); /* NOT popped */

    /* LOOP-DECREMENT-TOS offset 0 self-loop: stays at old_pc while > 0, then advances */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    cpu.current_instruction.raw = 0U;
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_ODD_PC);

    /* LOOP-INCREMENT-TOS-LESS-THAN: limit NOS, counter TOS; NEVER pops on exit */
    cpu_init_test(&cpu);
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    cpu.current_instruction.raw = 0U;
    ivory_cpu_push(&cpu, TEST_FIX(2)); /* limit */
    ivory_cpu_push(&cpu, TEST_FIX(1)); /* counter */
    sp0 = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, -2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(2));
    CHECK(cpu.pc.q.pointer == 0x0000FFFFU && cpu.sp.q.pointer == sp0);

    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, -2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(3));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_ODD_PC);
    CHECK(cpu.sp.q.pointer == sp0); /* NOT popped */

    /* LOOP-INCREMENT-TOS-LESS-THAN offset 0 self-loop */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    ivory_cpu_push(&cpu, TEST_FIX(2));
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(2));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_EVEN_PC);
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(3));
    CHECK(cpu.pc.q.pointer == 0x00010000U && cpu.pc.q.data_type == DTP_ODD_PC);

    /* Zone 31 (bit 31 set) branch & loop regression: 0xF8003F36 + 12 halfwords -> 0xF8003F3C */
    cpu_init_test(&cpu);
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8003F36U);
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH, 12)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0xF8003F3CU && cpu.pc.q.data_type == DTP_EVEN_PC);

    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_ODD_PC, 0xF8003F36U);
    ivory_cpu_push(&cpu, TEST_T);
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE, -3)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0xF8003F35U && cpu.pc.q.data_type == DTP_EVEN_PC);

    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8003F36U);
    ivory_cpu_push(&cpu, TEST_FIX(3));
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, -5)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0xF8003F33U && cpu.pc.q.data_type == DTP_ODD_PC);

    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8003F36U);
    ivory_cpu_push(&cpu, TEST_FIX(5));
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, -2)) == IVORY_OK);
    CHECK(cpu.pc.q.pointer == 0xF8003F35U && cpu.pc.q.data_type == DTP_EVEN_PC);

    /* Post-trap extra_args regression for LOOP_DECREMENT_TOS & LOOP_INCREMENT_TOS_LESS_THAN */
    cpu_init_test(&cpu);
    uint32_t sp_base = cpu.sp.q.pointer;
    ivory_cpu_push(&cpu, TEST_FIX(INT32_MIN));
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_LOOP_DECREMENT_TOS, -2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_DECREMENT_TOS));
    CHECK(g_last_num_extra_args == 1U);
    CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(INT32_MIN));
    CHECK(cpu.sp.q.pointer == sp_base); /* popped off caller stack, passed via extra_args */

    cpu_init_test(&cpu);
    sp_base = cpu.sp.q.pointer;
    ivory_cpu_push(&cpu, TEST_FIX(10));
    ivory_cpu_push(&cpu, TEST_FIX(INT32_MAX));
    CHECK(ivory_isa_exec_stack(&cpu,
                               make_immed10_instr(OP_LOOP_INCREMENT_TOS_LESS_THAN, -2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_INCREMENT_TOS_LESS_THAN));
    CHECK(g_last_num_extra_args == 2U);
    CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(10));
    CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(INT32_MAX));
    CHECK(cpu.sp.q.pointer == sp_base);
}

/* -------------------------------------------------------------------------
 * 4. Arithmetic, ALU, Byte Fields, Bignum Steps, Single Float & Traps
 * ------------------------------------------------------------------------- */

static void test_arith_fixnum_and_traps(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* ADD & SUB order: explicit operand is LAST arg */
    ivory_cpu_push(&cpu, TEST_FIX(30));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_IMMEDIATE, 12)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(42));

    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_SUB, IVORY_ADDR_IMMEDIATE, 10)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(32)); /* 42 - 10 */

    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_UNARY_MINUS, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-32));

    /* INCREMENT / DECREMENT preserve CDR code */
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 99U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_INCREMENT, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 1U), ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 100U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DECREMENT, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 1U), ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 99U));

    /* MULTIPLY, QUOTIENT, REMAINDER, FLOOR, CEILING, TRUNCATE, ROUND, RATIONAL_QUOTIENT */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MULTIPLY, IVORY_ADDR_IMMEDIATE, 6)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-42));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_FLOOR, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(-3)); /* q */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(2));            /* r */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_CEILING, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(-2)); /* q */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));           /* r */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_TRUNCATE, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(-2)); /* q */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));           /* r */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ROUND, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(2));  /* q (bank rounding: 2.5 -> 2) */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));            /* r */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_REMAINDER, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(12));
    CHECK(ivory_isa_exec_arith(&cpu,
                               make_stack_instr(OP_RATIONAL_QUOTIENT, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(4));

    /* Exact vs trap for RATIONAL_QUOTIENT when inexact */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_arith(&cpu,
                               make_stack_instr(OP_RATIONAL_QUOTIENT, IVORY_ADDR_IMMEDIATE, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired);
    CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE | ((OP_RATIONAL_QUOTIENT & 0x1FU) << 6) |
                          ((DTP_FIXNUM & 7U) << 3) | (DTP_FIXNUM & 7U)));

    /* MAX, MIN, 32-BIT-PLUS, 32-BIT-DIFFERENCE */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(10));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MAX, IVORY_ADDR_IMMEDIATE, 25)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(25));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MIN, IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(4));

    /* 32-BIT-PLUS / 32-BIT-DIFFERENCE wrap mod 2^32 without trapping */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(0x7FFFFFFF));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_32_BIT_PLUS, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX((int32_t)0x80000000U));
    CHECK(ivory_isa_exec_arith(&cpu,
                               make_stack_instr(OP_32_BIT_DIFFERENCE, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x7FFFFFFF));

    /* ADD overflow MUST fire architectural arithmetic post-trap with args via extra_args (not caller stack) */
    cpu_init_test(&cpu);
    uint32_t sp_before_add = cpu.sp.q.pointer;
    ivory_cpu_push(&cpu, TEST_FIX(0x7FFFFFFF));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_IMMEDIATE, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE | ((OP_ADD & 0x1FU) << 6) |
                          ((DTP_FIXNUM & 7U) << 3) | (DTP_FIXNUM & 7U)));
    CHECK(g_last_num_extra_args == 2U);
    CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(0x7FFFFFFF));
    CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(1));
    CHECK(cpu.sp.q.pointer == sp_before_add);

    /* Non-fixnum numeric ADD (double-float) traps with exact tag-based #o0000 vector */
    cpu_init_test(&cpu);
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_DOUBLE_FLOAT, 0x2000U));
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_FP, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired);
    CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE | ((OP_ADD & 0x1FU) << 6) |
                          ((DTP_FIXNUM & 7U) << 3) | (DTP_DOUBLE_FLOAT & 7U)));

    /* Non-numeric ADD (NIL) fires IVORY_TRAP_ERROR (#o5100) with WTA(bin, NUMBER) */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_FP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired);
    CHECK(g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_WTA_BIN_NUMBERS);

    /* SINGLE_FLOAT with FPA present vs absent */
    cpu_init_test(&cpu);
    float f1 = 1.5f, f2 = 2.25f, fexp = 3.75f;
    uint32_t u1, u2, uexp;
    memcpy(&u1, &f1, 4);
    memcpy(&u2, &f2, 4);
    memcpy(&uexp, &fexp, 4);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, u1));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, u2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, uexp));

    cpu.fp_coprocessor_present = 0;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, u2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired);
}

static void test_arith_alu_byte_and_bignum(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* LOGAND, LOGIOR, LOGXOR, ASH, LSH, ROT */
    ivory_cpu_push(&cpu, TEST_FIX(0xF0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_LOGAND, IVORY_ADDR_IMMEDIATE, 0x3C)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x30));

    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_LOGIOR, IVORY_ADDR_IMMEDIATE, 0x05)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x35));

    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_LOGXOR, IVORY_ADDR_IMMEDIATE, 0xFF)) == IVORY_OK);
    /* LOGXOR immediate is signed 8-bit: 0xFF -> -1 => 0x35 ^ 0xFFFFFFFF = 0xFFFFFFCA */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX((int32_t)0xFFFFFFCAU));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(3));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ASH, IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(48));
    CHECK(ivory_isa_exec_arith(&cpu,
                               make_stack_instr(OP_ASH, IVORY_ADDR_IMMEDIATE, (uint8_t)-2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(12));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)0x80000001U));
    CHECK(ivory_isa_exec_arith(&cpu,
                               make_stack_instr(OP_LSH, IVORY_ADDR_IMMEDIATE, (uint8_t)-1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x40000000));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(0x12345678));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ROT, IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x23456781));

    /* LDB / DPB / CHAR_LDB / CHAR_DPB: LDB encodes rot=(32-pos)&31, DPB encodes pos directly */
    cpu_init_test(&cpu);
    uint16_t ldb_spec = ((4U - 1U) << 5) | ((32U - 8U) & 31U);
    uint16_t dpb_spec = ((4U - 1U) << 5) | 8U;
    ivory_cpu_push(&cpu, TEST_FIX(0xABCD));
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_LDB, (int32_t)ldb_spec)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0xB));

    ivory_cpu_push(&cpu, TEST_FIX(0x5));    /* new byte */
    ivory_cpu_push(&cpu, TEST_FIX(0xABCD)); /* target */
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_DPB, (int32_t)dpb_spec)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0xA5CD));

    cpu_init_test(&cpu);
    uint16_t cldb_spec = ((8U - 1U) << 5) | ((32U - 8U) & 31U);
    uint16_t cdpb_spec = ((8U - 1U) << 5) | 8U;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x0141U));
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_CHAR_LDB, (int32_t)cldb_spec)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x01));

    ivory_cpu_push(&cpu, TEST_FIX(0x02));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x0141U));
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_CHAR_DPB, (int32_t)cdpb_spec)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x0241U));

    /* ALU Boolean truth table (clcp/functions.lisp:815-830) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 1 /* BOOLE-AND */, 0 /* BOOLEAN */, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x5A));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x3C)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x5A & 0x3C));

    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 6 /* BOOLE-XOR */, 0 /* BOOLEAN */, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x5A));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x3C)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x5A ^ 0x3C));

    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 2 /* BOOLE-ANDC1 = (~x)&y */, 0, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x5A));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x3C)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX((~0x5A) & 0x3C));

    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 15 /* BOOLE-SET */, 0 /* BOOLEAN */, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x00));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x00)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));

    /* ALU Conditions: OP1-OLDSPACEP (026) & OP1-EPHEMERALP (011) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5 /* BOOLE-1 */, 0, 026 /* OP1-OLDSPACEP */, 0, 1 /* out_cond */, 0, 0);
    cpu.ephemeral_oldspace = 0U;
    cpu.zone_oldspace = UINT32_MAX & ~1U; /* zone 0 bit cleared so ephemeral_oldspace controls zone 0 */

    /* Non-pointer in zone 0 -> NIL */
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* Zone 31 pointer -> NIL even when zone_oldspace is all 1s */
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0xF8001000U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* Ephemeral zone 0, level 3: half=0 oldspace iff bit 3 == 0; half=1 oldspace iff bit 3 == 1 */
    uint32_t eph_l3_h0 = (3U << 21);
    uint32_t eph_l3_h1 = (1U << 26) | (3U << 21);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    cpu.ephemeral_oldspace = (1U << 3);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* zone_oldspace<0> == 1 condemns ALL of zone 0 regardless of ephemeral_oldspace (mem.c:99-106) */
    cpu.zone_oldspace = 1U;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, eph_l3_h1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* OP1-EPHEMERALP (011): non-pointer DTP_SMALL_RATIO & DTP_GC_FORWARD -> NIL; DTP_LIST in zone 0 -> T */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 011 /* OP1-EPHEMERALP */, 0, 1, 0, 0);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SMALL_RATIO, 0x00000100U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, 0x00000100U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, 0x00000100U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_EPHEMERALP, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x00000100U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* ALU Byte DPB loads cpu->extension_reg rotate latch; ALU Byte LDB reads it back.
     * Wrapping (BYTE (+ s 1) r) mask: r=4, s=3 -> mask = rotl(0xF, 4) = 0xF0 (<7:4>). */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(4, 3, 4 /* DPB + set_latch, bg=op1 */,
                                    1 /* BYTE */, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x12345678)); /* op1 (background) */
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x0F)) == IVORY_OK);
    /* rotl(0x0F, 4) = 0xF0; bits <7:4> of op1 replaced by 0xF => 0x123456F8 */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x123456F8));
    CHECK(cpu.extension_reg == 0xF0U);
    CHECK(cpu.scratchpad[63].raw == 0U);

    /* Non-wrapping BYTE DPB: S=5, R=3 -> mask <8:3> = 0x000001F8 */
    cpu.alu_ctrl.raw = make_alu_ctl(3, 5, 0 /* DPB, bg=op1 */, 1 /* BYTE */, 0, 0, 0, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)0xFFFFFFFFU));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX((int32_t)0xFFFFFE07U));

    /* Wrapping BYTE DPB (Internals.pdf p. 1095): S=10, R=28 -> mask <31:28>|<6:0> = 0xF000007F */
    cpu.alu_ctrl.raw = make_alu_ctl(28, 10, 0 /* DPB, bg=op1 */, 1 /* BYTE */, 0, 0, 0, 0, 0);
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX(0x000005A5));
    ivory_cpu_push(&cpu, TEST_FIX(0x12345678));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    /* rotl(0x5A5, 28) = 0x5000005A -> (0x5000005A & 0xF000007F) | (0x12345678 & 0x0FFFFF80) = 0x5234565A */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x5234565A));

    /* Now LDB (fn=8 | bg_sel=1 -> 9) takes low 4 bits of rotl(0x0A, 0)=0x0A + upper bits of latch(0xF0) */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 3, 9 /* LDB, bg=rotate_latch */,
                                    1 /* BYTE */, 0, 0, 0, 0, 0);
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x0A)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0xFA));

    /* Deferred latch commit: BYTE DPB + set_latch trapping on condition exception must NOT mutate extension_reg */
    trap_reset();
    cpu.extension_reg = 0xCAFEBABEU;
    cpu.alu_ctrl.raw = make_alu_ctl(4, 3, 4 /* DPB + set_latch */, 1 /* BYTE */,
                                    016 /* FALSE */, 1 /* sense=1 -> always true */, 0, 1 /* exc=1 */, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x12345678));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x0F)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_ALU));
    CHECK(cpu.extension_reg == 0xCAFEBABEU);

    /* %ALU-CONDITION-EQ (010): (res == 0) && (op1.dtp == op2.dtp) (%BLOCK-SEARCH-DATA-TYPE pattern) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0 /* BOOLE-CLR -> res=0 */, 0 /* BOOL */,
                                    010 /* EQ */, 0, 1 /* out_cond */, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(0x1111));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0x22)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T); /* res==0 and both DTP_FIXNUM despite different pointers */

    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x1111U));
    ivory_cpu_push(&cpu, TEST_FIX(0x1111));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL); /* different DTP -> NIL */

    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 15 /* BOOLE-SET -> res!=0 */, 0 /* BOOL */,
                                    010 /* EQ */, 0, 1 /* out_cond */, 0, 0);
    ivory_cpu_push(&cpu, TEST_FIX(42));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 42)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL); /* res!=0 -> NIL even when op1==op2 */

    /* ALU condition codes 000/001/004/005 on BOTH SUB and ADD */
    cpu_init_test(&cpu);
    /* SUB (op2_invert=1, cin=1 -> fn_bits=5) */
    static const struct {
        uint8_t cond;
        uint32_t op1;
        uint32_t op2;
        bool expect;
    } sub_cond_cases[] = {
        { 000, (uint32_t)-5, (uint32_t)-5, true  },
        { 000, (uint32_t)-5, 3U,           true  },
        { 000, 3U,           (uint32_t)-5, false },
        { 000, 0x80000000U,  0x7FFFFFFFU,  true  }, /* INT32_MIN <= INT32_MAX (signed ovf) */
        { 000, 0x7FFFFFFFU,  0x80000000U,  false }, /* INT32_MAX <= INT32_MIN (signed ovf) */
        { 001, (uint32_t)-5, (uint32_t)-5, false },
        { 001, (uint32_t)-5, 3U,           true  },
        { 001, 0x80000000U,  0x7FFFFFFFU,  true  },
        { 001, 0x7FFFFFFFU,  0x80000000U,  false },
        { 004, 5U,           5U,           true  },
        { 004, 5U,           10U,          true  },
        { 004, 10U,          5U,           false },
        { 004, 0x7FFFFFFFU,  0x80000000U,  true  },
        { 004, 0x80000000U,  0x7FFFFFFFU,  false },
        { 005, 5U,           5U,           false },
        { 005, 5U,           10U,          true  },
        { 005, 10U,          5U,           false },
        { 005, 0x7FFFFFFFU,  0x80000000U,  true  },
        { 005, 0x80000000U,  0x7FFFFFFFU,  false },
    };
    for (size_t i = 0; i < sizeof(sub_cond_cases) / sizeof(sub_cond_cases[0]); i++) {
        cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5 /* SUB: op2_invert=1, cin=1 */, 2 /* ADDER */,
                                        sub_cond_cases[i].cond, 0, 1 /* out_cond */, 0, 0);
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)sub_cond_cases[i].op2));
        ivory_cpu_push(&cpu, TEST_FIX((int32_t)sub_cond_cases[i].op1));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), sub_cond_cases[i].expect ? TEST_T : TEST_NIL);
    }
    /* ADD (op2_invert=0, cin=0 -> fn_bits=0) */
    static const struct {
        uint8_t cond;
        uint32_t op1;
        uint32_t op2;
        bool expect;
    } add_cond_cases[] = {
        { 000, 0U,          0U,          true  }, /* Zero -> true */
        { 000, 0x40000000U, 0x40000000U, false }, /* ovf=1, sign=1 -> xsign=0, res!=0 -> false */
        { 000, 0x80000000U, 0x80000000U, true  }, /* res=0, ovf=1, sign=0 -> xsign=1 -> true */
        { 001, 0U,          0U,          false },
        { 001, (uint32_t)-5, 2U,         true  }, /* ovf=0, sign=1 -> xsign=1 */
        { 001, 0x40000000U, 0x40000000U, false }, /* ovf=1, sign=1 -> xsign=0 */
        { 001, 0x80000000U, 0x80000000U, true  }, /* ovf=1, sign=0 -> xsign=1 */
        { 004, 1U,          2U,          false }, /* res=3, cout=0 -> false */
        { 004, 0U,          0U,          true  }, /* res=0 -> true */
        { 004, 0xFFFFFFFFU, 2U,          true  }, /* cout=1 -> true */
        { 005, 1U,          2U,          false }, /* cout=0 -> false */
        { 005, 0U,          0U,          false }, /* cout=0 -> false */
        { 005, 0xFFFFFFFFU, 2U,          true  }, /* cout=1 -> true */
    };
    for (size_t i = 0; i < sizeof(add_cond_cases) / sizeof(add_cond_cases[0]); i++) {
        cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0 /* ADD: op2_invert=0, cin=0 */, 2 /* ADDER */,
                                        add_cond_cases[i].cond, 0, 1 /* out_cond */, 0, 0);
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)add_cond_cases[i].op2));
        ivory_cpu_push(&cpu, TEST_FIX((int32_t)add_cond_cases[i].op1));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), add_cond_cases[i].expect ? TEST_T : TEST_NIL);
    }

    /* Unified conditions 014, 015, 023 (modes 0/1/2/3), 025, 030 */
    cpu_init_test(&cpu);
    /* 014 RESULT-TYPE-NIL */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 014, 0, 1, 0, 0);
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* 015 OP2-FIXNUM */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 015, 0, 1, 0, 0);
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX(7));
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    mem_put(cpu.fp.q.pointer + 1U, TEST_NIL);
    ivory_cpu_push(&cpu, TEST_FIX(7));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* 023 EXTRA-STACK-MODE: false in mode 0, true in modes 1, 2, 3 */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 023, 0, 1, 0, 0);
    for (uint32_t tm = 0U; tm <= 3U; tm++) {
        cpu.cr.bits.trap_mode = tm;
        ivory_cpu_push(&cpu, TEST_FIX(0));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), (tm != 0U) ? TEST_T : TEST_NIL);
    }

    /* 025 FP-COPROCESSOR-PRESENT */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 025, 0, 1, 0, 0);
    cpu.fp_coprocessor_present = 0U;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);
    cpu.fp_coprocessor_present = 1U;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* 030 OR-LOGIC-VARIABLE */
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 5, 0, 030, 0, 1, 0, 0);
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX(1));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, 0x100U));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, 0x200U));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    /* Bignum steps */
    cpu_init_test(&cpu);
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX(0x00010000));
    ivory_cpu_push(&cpu, TEST_FIX(0x00010000));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MULTIPLY_DOUBLE, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(0)); /* low (1st value) */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));            /* high (2nd value) */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)0xFFFFFFFFU));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ADD_BIGNUM_STEP, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(2)); /* sum */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));            /* carry */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_SUB_BIGNUM_STEP, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(-1)); /* diff */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));             /* borrow */

    cpu_init_test(&cpu);
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX(0x00020000));
    ivory_cpu_push(&cpu, TEST_FIX(0x00010000));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MULTIPLY_BIGNUM_STEP, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX(0)); /* low */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(2));            /* high */

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(0x00000000)); /* arg1 = low */
    ivory_cpu_push(&cpu, TEST_FIX(0x00000001)); /* arg2 = high */
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX((int32_t)0x80000000U)); /* quotient */
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0));                               /* remainder */

    /* OP_DIVIDE_BIGNUM_STEP: max valid quotient (arg2 = arg3 - 1) succeeds */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)0xFFFFFFFFU));
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.sp.q.pointer - 1U), TEST_FIX((int32_t)0xFFFFFFFFU));
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(1));

    /* OP_DIVIDE_BIGNUM_STEP: quotient overflow (arg2 >= arg3) traps IVORY_REV4_USTATE_DIVIDE_OVERFLOW (0x07FB) */
    cpu_init_test(&cpu);
    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(0));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_DIVIDE_OVERFLOW);

    cpu_init_test(&cpu);
    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(0x1234));
    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 3)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_DIVIDE_OVERFLOW);

    /* OP_ASH portable negative arithmetic right shift */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(-16));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ASH, IVORY_ADDR_IMMEDIATE, (uint8_t)-2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-4));
    ivory_cpu_push(&cpu, TEST_FIX(-1));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ASH, IVORY_ADDR_IMMEDIATE, (uint8_t)-1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));
    ivory_cpu_push(&cpu, TEST_FIX(INT32_MIN));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ASH, IVORY_ADDR_IMMEDIATE, (uint8_t)-31)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(-1));

    /* OP_POINTER_DIFFERENCE: 0x80000000 - 0x00000001 -> 0x7FFFFFFF cleanly without signed UB */
    cpu_init_test(&cpu);
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x00000001U));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x80000000U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_POINTER_DIFFERENCE, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x7FFFFFFF));

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)0x9ABCDEF0U));  /* arg1 = low */
    ivory_cpu_push(&cpu, TEST_FIX(0x12345678));            /* arg2 = high */
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_LSHC_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x23456789));
    CHECK(cpu.extension_reg == 0x23456789U);
}

/* -------------------------------------------------------------------------
 * 5. Lisp Lists, Arrays, Lexical & Instance Vars, Logic & Dispatch (isa_lisp.c)
 * ------------------------------------------------------------------------- */

static void test_lisp_lists_and_allocation(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* Build list (10 20 . 30) at 0x2000 */
    mem_put(0x2000U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 10U));
    mem_put(0x2001U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2010U));
    mem_put(0x2010U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 20U));
    mem_put(0x2011U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 30U));

    IvoryWord lst = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2000U);
    mem_put(cpu.fp.q.pointer + 1U, lst);

    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_CAR, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(10));

    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_CDR, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2010U));

    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ENDP, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* SET-TO-CDR-PUSH-CAR on CDR-NEXT encoded cons (0x2010), preserving operand's CDR code */
    mem_put(cpu.fp.q.pointer + 2U, ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, 0x2010U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(20));
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 2U),
                  ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, 0x2011U));

    /* SET-TO-CDR on DTP_NIL, DTP_LOCATIVE, and DTP_LIST_INSTANCE (pushes locative ea!) */
    mem_put(cpu.fp.q.pointer + 4U, ivory_make_word(IVORY_CDR_NIL, DTP_NIL, 0xF8041200U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR, IVORY_ADDR_FP, 4)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 4U),
                  ivory_make_word(IVORY_CDR_NIL, DTP_NIL, 0xF8041200U));

    mem_put(0x2020U, TEST_FIX(555));
    mem_put(cpu.fp.q.pointer + 5U, ivory_make_word(IVORY_CDR_NORMAL, DTP_LOCATIVE, 0x2020U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR, IVORY_ADDR_FP, 5)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 5U),
                  ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 555U));

    trap_reset();
    uint32_t sp_before_trap = cpu.sp.q.pointer;
    mem_put(cpu.fp.q.pointer + 6U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST_INSTANCE, 0x7000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR, IVORY_ADDR_FP, 6)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_SET_TO_CDR));
    CHECK(g_last_num_extra_args == 1U);
    CHECK_WORD_EQ(g_last_extra_args[0],
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.fp.q.pointer + 6U));
    CHECK(cpu.sp.q.pointer == sp_before_trap);

    trap_reset();
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CAR, IVORY_ADDR_FP, 6)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_SET_TO_CAR));
    CHECK(g_last_num_extra_args == 1U);
    CHECK_WORD_EQ(g_last_extra_args[0],
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.fp.q.pointer + 6U));
    CHECK(cpu.sp.q.pointer == sp_before_trap);

    /* RPLACA preserves CDR code of car cell */
    ivory_cpu_push(&cpu, lst);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RPLACA, IVORY_ADDR_IMMEDIATE, 99)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x2000U), ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 99U));

    /* RPLACD on CDR_NORMAL writes cdr cell */
    ivory_cpu_push(&cpu, lst);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 77)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x2001U), TEST_FIX(77));

    /* RPLACD on CDR_NEXT (compressed cons) must trap */
    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2010U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 55)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired);

    /* MEMBER & ASSOC */
    cpu_init_test(&cpu);
    mem_put(0x3000U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U));
    mem_put(0x3001U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 2U));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MEMBER, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    mem_put(cpu.fp.q.pointer + 3U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3000U));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MEMBER, IVORY_ADDR_FP, 3)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3001U));

    /* ALLOCATE-LIST-BLOCK */
    cpu_init_test(&cpu);
    cpu.scratchpad[IVORY_REG_LIST_CACHE_AREA - 01000U] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x10000U);
    cpu.scratchpad[IVORY_REG_LIST_CACHE_ADDRESS - 01000U] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x10100U);
    cpu.scratchpad[IVORY_REG_LIST_CACHE_LENGTH - 01000U] = TEST_FIX(16);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x10000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ALLOCATE_LIST_BLOCK,
                                                     IVORY_ADDR_IMMEDIATE, 4)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x10100U));
    CHECK(cpu.scratchpad[IVORY_REG_LIST_CACHE_ADDRESS - 01000U].q.pointer == 0x10104U);
    CHECK_WORD_EQ(cpu.scratchpad[IVORY_REG_LIST_CACHE_LENGTH - 01000U], TEST_FIX(12));
    CHECK_WORD_EQ(cpu.bar[1], ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x10100U));

    /* ALLOCATE-STRUCTURE-BLOCK: BAR1 must carry DTP_LOCATIVE (IVORY_CDR_NEXT) even
     * when STRUCTURE-CACHE-ADDRESS holds DTP_FIXNUM (I-Machine Spec Table 11: loc/pa). */
    cpu_init_test(&cpu);
    cpu.scratchpad[IVORY_REG_STRUCTURE_CACHE_AREA - 01000U] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x20000U);
    cpu.scratchpad[IVORY_REG_STRUCTURE_CACHE_ADDRESS - 01000U] = TEST_FIX(0x20200);
    cpu.scratchpad[IVORY_REG_STRUCTURE_CACHE_LENGTH - 01000U] = TEST_FIX(32);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x20000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ALLOCATE_STRUCTURE_BLOCK,
                                                     IVORY_ADDR_IMMEDIATE, 8)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0x20200));
    CHECK(cpu.scratchpad[IVORY_REG_STRUCTURE_CACHE_ADDRESS - 01000U].q.pointer == 0x20208U);
    CHECK_WORD_EQ(cpu.scratchpad[IVORY_REG_STRUCTURE_CACHE_LENGTH - 01000U], TEST_FIX(24));
    CHECK_WORD_EQ(cpu.bar[1], ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x20200U));
    CHECK(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK);
}

static void test_lisp_arrays_and_fast_aref(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* Short 1D array of DTP_FIXNUM (packing=0) of length 4 at 0x4000 */
    mem_put(0x4000U, make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 0U, 4U, 0U));
    mem_put(0x4001U, TEST_FIX(100));
    mem_put(0x4002U, TEST_FIX(200));
    mem_put(0x4003U, TEST_FIX(300));
    mem_put(0x4004U, TEST_FIX(400));

    IvoryWord arr = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4000U);
    ivory_cpu_push(&cpu, arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(300));

    ivory_cpu_push(&cpu, TEST_FIX(777));
    ivory_cpu_push(&cpu, arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x4002U), TEST_FIX(777));

    /* SETUP-1D-ARRAY + FAST-AREF-1 + FAST-ASET-1 */
    cpu_init_test(&cpu);
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(7);
    mem_put(0x4000U, make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U));
    mem_put(0x4001U, TEST_FIX(11));
    mem_put(0x4002U, TEST_FIX(22));
    mem_put(0x4003U, TEST_FIX(33));
    mem_put(0x4004U, TEST_FIX(44));

    /* SETUP-1D-ARRAY pushes 4-word array register block onto stack */
    uint32_t reg_base = cpu.sp.q.pointer + 1U;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SETUP_1D_ARRAY, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == reg_base + 3U);

    /* ctrl word is at reg_base + 1 = FP + 34 (since FP=0xF8000100, reg_base=0xF8000121) */
    uint8_t ctrl_fp_off = (uint8_t)((reg_base + 1U) - cpu.fp.q.pointer);
    ivory_cpu_push(&cpu, TEST_FIX(3));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_AREF_1, IVORY_ADDR_FP, ctrl_fp_off)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(44));

    ivory_cpu_push(&cpu, TEST_FIX(88));
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_ASET_1, IVORY_ADDR_FP, ctrl_fp_off)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x4002U), TEST_FIX(88));

    /* Stale EVENT_COUNT on short-prefix 1D array MUST refresh in place without trapping */
    trap_reset();
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(8);
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_AREF_1, IVORY_ADDR_FP, ctrl_fp_off)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(11));
    CHECK((mem_get(reg_base + 1U).q.pointer & UINT32_C(0x3FFFFF)) == 8U);

    /* Stale EVENT_COUNT on short-prefix 1D array in FAST-ASET-1 also refreshes in place */
    trap_reset();
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(9);
    ivory_cpu_push(&cpu, TEST_FIX(99));
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_ASET_1, IVORY_ADDR_FP, ctrl_fp_off)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(mem_get(0x4001U), TEST_FIX(99));
    CHECK((mem_get(reg_base + 1U).q.pointer & UINT32_C(0x3FFFFF)) == 9U);

    /* Stale EVENT_COUNT on short-prefix DTP_STRING ("FEP0:") refreshes in place without trapping */
    mem_put(0x4200U, make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 5U, 0U));
    mem_put(0x4201U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                     ('0' << 24) | ('P' << 16) | ('E' << 8) | 'F'));
    mem_put(0x4202U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ':'));
    uint32_t str_reg_base = cpu.sp.q.pointer + 1U;
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x4200U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SETUP_1D_ARRAY, IVORY_ADDR_SP, 0)) == IVORY_OK);
    uint8_t str_ctrl_off = (uint8_t)((str_reg_base + 1U) - cpu.fp.q.pointer);
    trap_reset();
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(10);
    ivory_cpu_push(&cpu, TEST_FIX(4));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_AREF_1, IVORY_ADDR_FP, str_ctrl_off)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, ':'));
    CHECK((mem_get(str_reg_base + 1U).q.pointer & UINT32_C(0x3FFFFF)) == 10U);

    /* Stale EVENT_COUNT on long-prefix array MUST trap 0o4350 / 0o4351 with extra_args */
    IvoryWord long_hdr = make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 1U, 0U);
    long_hdr.array_header.long_prefix_bit = 1;
    mem_put(0x4100U, long_hdr);
    mem_put(reg_base, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4100U));

    trap_reset();
    uint32_t sp_before_fast = cpu.sp.q.pointer;
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(10);
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_lisp(&cpu,
                              make_stack_instr(OP_FAST_AREF_1, IVORY_ADDR_FP, ctrl_fp_off)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_FAST_AREF_1));
    CHECK(g_last_num_extra_args == 2U);
    CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(0));
    CHECK_WORD_EQ(g_last_extra_args[1],
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.fp.q.pointer + ctrl_fp_off));
    CHECK(cpu.sp.q.pointer == sp_before_fast);

    trap_reset();
    sp_before_fast = cpu.sp.q.pointer;
    ivory_cpu_push(&cpu, TEST_FIX(123));
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_lisp(&cpu,
                              make_stack_instr(OP_FAST_ASET_1, IVORY_ADDR_FP, ctrl_fp_off)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_FAST_ASET_1));
    CHECK(g_last_num_extra_args == 3U);
    CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(123));
    CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(0));
    CHECK_WORD_EQ(g_last_extra_args[2],
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu.fp.q.pointer + ctrl_fp_off));
    CHECK(cpu.sp.q.pointer == sp_before_fast);

    /* SETUP-1D-ARRAY on DTP_ARRAY_INSTANCE traps 0o4003 passing array_w via extra_args */
    trap_reset();
    IvoryWord arr_inst = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY_INSTANCE, 0x7000U);
    mem_put(cpu.fp.q.pointer + 2U, arr_inst);
    sp_before_fast = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SETUP_1D_ARRAY, IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_SETUP_1D_ARRAY));
    CHECK(g_last_num_extra_args == 1U);
    CHECK_WORD_EQ(g_last_extra_args[0], arr_inst);
    CHECK(cpu.sp.q.pointer == sp_before_fast);

    /* String packing (8-bit chars: packing=2 => 4 chars/word) & Array leader */
    cpu_init_test(&cpu);
    mem_put(0x5000U - 2U, TEST_FIX(555)); /* leader element 1 */
    mem_put(0x5000U - 1U, TEST_FIX(444)); /* leader element 0 */
    mem_put(0x5000U, make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 4U, 2U));
    mem_put(0x5001U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                     ('D' << 24) | ('C' << 16) | ('B' << 8) | 'A'));
    IvoryWord sarr = ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x5000U);
    ivory_cpu_push(&cpu, sarr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 'C'));

    ivory_cpu_push(&cpu, sarr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ARRAY_LEADER, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(555));

    ivory_cpu_push(&cpu, TEST_FIX(666));
    ivory_cpu_push(&cpu, sarr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_STORE_ARRAY_LEADER,
                                                     IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x5000U - 2U), TEST_FIX(666));
}

static void test_lisp_lexical_instance_logic_and_dispatch(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* Lexical vars: FP|1 -> (111 222) */
    mem_put(0x6000U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 111U));
    mem_put(0x6001U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 222U));
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x6000U));

    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_LEXICAL_VAR_0, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(111));

    ivory_cpu_push(&cpu, TEST_FIX(333));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_POP_LEXICAL_VAR_0 + 1U,
                                                     IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x6001U), ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 333U));

    /* Instance vars: FP|3 = self (DTP_INSTANCE -> 0x7000), FP|2 = mapping table array */
    mem_put(0x7100U, TEST_FIX(4));
    mem_put(0x7101U, TEST_FIX(7));
    mem_put(0x7102U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x7200U));
    mem_put(0x7000U, ivory_make_word((IvoryCdrCode)IVORY_HEADER_P_INSTANCE, DTP_HEADER_P, 0x7101U));
    mem_put(0x7002U, TEST_FIX(808)); /* slot 2 */

    mem_put(0x7300U, make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U));
    mem_put(0x7302U, TEST_FIX(2));
    mem_put(cpu.fp.q.pointer + 2U, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x7300U));
    mem_put(cpu.fp.q.pointer + 3U, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U));

    /* CLOS instance-variable opcodes ignore mode bits <9:8> (raw 8-bit immediate even for modes 0,1,2) */
    for (uint8_t mode = 0U; mode <= 3U; mode++) {
        uint32_t sp0 = cpu.sp.q.pointer;
        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_INSTANCE_VARIABLE,
                                                         mode, 1)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(808));
        CHECK(cpu.sp.q.pointer == sp0 + 1U);

        ivory_cpu_push(&cpu, TEST_FIX(810 + (int32_t)mode));
        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MOVEM_INSTANCE_VARIABLE,
                                                         mode, 1)) == IVORY_OK);
        /* Fast-path MOVEM keeps value on TOS */
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(810 + (int32_t)mode));
        CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(810 + (int32_t)mode));

        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_POP_INSTANCE_VARIABLE,
                                                         mode, 1)) == IVORY_OK);
        CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(810 + (int32_t)mode));
        CHECK(cpu.sp.q.pointer == sp0 + 1U);

        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_ADDRESS_INSTANCE_VARIABLE,
                                                         mode, 1)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x7002U));

        /* Ordered variants also ignore mode bits <9:8> (index directly into instance slots) */
        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_INSTANCE_VARIABLE_ORDERED,
                                                         mode, 2)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(810 + (int32_t)mode));

        ivory_cpu_push(&cpu, TEST_FIX(808));
        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MOVEM_INSTANCE_VARIABLE_ORDERED,
                                                         mode, 2)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(808));
        CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(808));

        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_POP_INSTANCE_VARIABLE_ORDERED,
                                                         mode, 2)) == IVORY_OK);
        CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(808));

        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED,
                                                         mode, 2)) == IVORY_OK);
        CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x7002U));

        /* Restore sp */
        cpu.sp.q.pointer = sp0;
    }

    /* OP_MOVEM_INSTANCE_VARIABLE non-fixnum mapping entry pops VAL BEFORE trap (no +1 stack leak!) */
    mem_put(0x7303U, ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, 0xF8041208U)); /* non-fixnum map entry */
    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(777));
    {
        uint32_t sp_before_movem = cpu.sp.q.pointer;
        CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MOVEM_INSTANCE_VARIABLE,
                                                         IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
        CHECK(g_trap_fired && g_last_post_trap);
        CHECK(g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_MOVEM_INSTANCE_VARIABLE));
        CHECK(g_last_num_extra_args == 2U);
        CHECK_WORD_EQ(g_last_extra_args[0], TEST_FIX(777));
        CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(2));
        /* VAL was popped before taking trap, so handler returning (VALUES VAL) leaves sp == sp_before_movem */
        CHECK(cpu.sp.q.pointer == sp_before_movem - 1U);
    }

    ivory_cpu_push(&cpu, TEST_FIX(909));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_POP_INSTANCE_VARIABLE,
                                                     IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(909));

    /* INSTANCE-REF / INSTANCE-SET / INSTANCE-LOC */
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_INSTANCE_REF, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(909));

    ivory_cpu_push(&cpu, TEST_FIX(919));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_INSTANCE_SET, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(mem_get(0x7002U), TEST_FIX(919));

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_INSTANCE_LOC, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x7002U));

    /* SET-TAG & Joshua Logic-Variable Suite (LOGIC-TAIL-TEST, DEREFERENCE, PUSH-{LOCAL,GLOBAL}-LOGIC-VARIABLE, UNIFY) */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(0x1234));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TAG,
                                                     IVORY_ADDR_IMMEDIATE, DTP_CHARACTER)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x1234U));

    /* LOGIC-TAIL-TEST: EVCP -> T; LIST / LIST_INSTANCE -> NIL; other (e.g. FIXNUM/LOGIC_VAR) -> instr trap */
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x100U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_LOGIC_TAIL_TEST, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_LOGIC_TAIL_TEST, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST_INSTANCE, 0x2004U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_LOGIC_TAIL_TEST, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(123));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_LOGIC_TAIL_TEST, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOGIC_TAIL_TEST));

    /* DEREFERENCE: EVCP/1FWD/EFWD/HFWD dereferenced via DATA_READ; DTP_LOGIC_VARIABLE -> EVCP; others unchanged */
    mem_put(0x101U, TEST_FIX(42));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_DEREFERENCE, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(0));

    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x101U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_DEREFERENCE, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(42));

    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, 0x100U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_DEREFERENCE, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x100U));

    /* PUSH-LOCAL-LOGIC-VARIABLES */
    uint32_t sp_before_lvars = cpu.sp.q.pointer;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_LOCAL_LOGIC_VARIABLES,
                                                     IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK(cpu.sp.q.pointer == sp_before_lvars + 2U);
    CHECK_WORD_EQ(mem_get(sp_before_lvars + 1U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, sp_before_lvars + 1U));
    CHECK_WORD_EQ(mem_get(sp_before_lvars + 2U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, sp_before_lvars + 2U));

    /* PUSH-GLOBAL-LOGIC-VARIABLE uses BAR-2, writes DTP_LOGIC_VARIABLE(addr), pushes EVCP(addr) */
    cpu_init_test(&cpu);
    cpu.bar[2] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x9000U);
    cpu.bar[3] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xA000U);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_GLOBAL_LOGIC_VARIABLE,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x9000U));
    CHECK(cpu.bar[2].q.pointer == 0x9001U);
    CHECK(cpu.bar[3].q.pointer == 0xA000U); /* BAR-3 untouched */
    CHECK_WORD_EQ(mem_get(0x9000U), ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, 0x9000U));

    /* UNIFY always takes instruction exception (2 args) per Ivory hardware */
    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x104U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_UNIFY, IVORY_ADDR_IMMEDIATE, 77)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_UNIFY));
    CHECK(g_last_num_extra_args == 2U);
    CHECK_WORD_EQ(g_last_extra_args[0], ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, 0x104U));
    CHECK_WORD_EQ(g_last_extra_args[1], TEST_FIX(77));

    /* GENERIC-DISPATCH & MESSAGE-DISPATCH */
    cpu_init_test(&cpu);
    cpu.cr.bits.argument_size = 4;
    mem_put(0x7100U, TEST_FIX(4));
    mem_put(0x7101U, TEST_FIX(7));
    mem_put(0x7102U, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0x7200U));
    mem_put(0x7000U, ivory_make_word((IvoryCdrCode)IVORY_HEADER_P_INSTANCE, DTP_HEADER_P, 0x7101U));

    IvoryWord gkey = TEST_FIX(3); /* probe index 3 * 3 = +9 */
    IvoryWord inst = ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U);
    IvoryWord meth_pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00022220U);
    IvoryWord map_arr = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x7300U);
    mem_put(0x7209U, gkey);
    mem_put(0x720AU, meth_pc);
    mem_put(0x720BU, map_arr);

    mem_put(cpu.fp.q.pointer + 2U, gkey);
    mem_put(cpu.fp.q.pointer + 3U, inst);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_GENERIC_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(cpu.pc, meth_pc);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 2U), map_arr);

    /* MESSAGE-DISPATCH pre-trap atomicity: PAGE_NOT_RESIDENT on flavor hash table
     * MUST NOT swap FP|2 and FP|3 before retrying */
    trap_reset();
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0x00010000U);
    mem_put(cpu.fp.q.pointer + 2U, inst);
    mem_put(cpu.fp.q.pointer + 3U, gkey);
    g_fault_read_enabled = true;
    g_fault_read_vma = 0x7209U;
    g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MESSAGE_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_PAGE_NOT_RESIDENT && !g_last_post_trap);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 2U), inst);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 3U), gkey);
    CHECK(cpu.pc.q.pointer == 0x00010000U);

    /* Clear fault and retry MESSAGE-DISPATCH: swaps FP|2<->FP|3 and dispatches */
    trap_reset();
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MESSAGE_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK_WORD_EQ(cpu.pc, meth_pc);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 2U), map_arr);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 3U), inst);

    /* GENERIC-DISPATCH & MESSAGE-DISPATCH with argument_size < 4 and apply=1 -> IVORY_TRAP_PULL_APPLY_ARGS
     * with microstate = to_pull (4 - argument_size) and !post_trap */
    trap_reset();
    cpu.cr.bits.argument_size = 2;
    cpu.cr.bits.apply = 1;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_GENERIC_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && !g_last_post_trap);
    CHECK(g_last_trap == IVORY_TRAP_PULL_APPLY_ARGS);
    CHECK(g_last_fault_vma == 0U && g_last_microstate == 2U);

    trap_reset();
    cpu.cr.bits.argument_size = 2;
    cpu.cr.bits.apply = 1;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MESSAGE_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && !g_last_post_trap);
    CHECK(g_last_trap == IVORY_TRAP_PULL_APPLY_ARGS);
    CHECK(g_last_fault_vma == 0U && g_last_microstate == 2U);

    trap_reset();
    cpu.cr.bits.argument_size = 3;
    cpu.cr.bits.apply = 1;
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_GENERIC_DISPATCH,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && !g_last_post_trap);
    CHECK(g_last_trap == IVORY_TRAP_PULL_APPLY_ARGS);
    CHECK(g_last_fault_vma == 0U && g_last_microstate == 1U);
}

static uint32_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void f64_bits(double d, uint32_t *hi, uint32_t *lo) {
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    *hi = (uint32_t)(u >> 32);
    *lo = (uint32_t)u;
}

static double bits_to_f64(uint32_t hi, uint32_t lo) {
    uint64_t u = ((uint64_t)hi << 32) | (uint64_t)lo;
    double d;
    memcpy(&d, &u, sizeof(d));
    return d;
}

static void test_fpa_w3x64(void) {
    IvoryCpu cpu;
    cpu_init_test(&cpu);

    /* Reset + INITIALIZE-W3X64 default setup (SR0: FPEX-STICKY=1, NEAREST; SR2: INV|DVZ|DNRM|OVF|UNF|IOVF = 0x7D) */
    ivory_fpa_write(&cpu, 0624U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0600U, TEST_FIX((int32_t)(0x40U << 24)));
    ivory_fpa_write(&cpu, 0602U, TEST_FIX((int32_t)(0x7DU << 24)));
    ivory_fpa_write(&cpu, 0606U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));

    /* 1. W3X64-EXISTS-P exact probe (float.lisp:341-346) */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0xAAAAAAAAU));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0xEA200000U));
    IvoryWord probe = ivory_fpa_read(&cpu, 0002U);
    CHECK_WORD_EQ(probe, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x55555554U));
    CHECK(cpu.fpa.last_fpex == 0U);
    CHECK((ivory_fpa_read(&cpu, 0613U).q.pointer & (0xC0U << 24)) == 0U); /* FPEX=0, DSR=0 */

    /* 2. Single-precision add/sub/mul/div/sqrt/abs/unary-minus/compares */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(12.5f)));
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.25f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(15.75f)));

    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(12.5f)));
    ivory_fpa_write(&cpu, 0005U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.25f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(9.25f)));

    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(7.0f)));
    ivory_fpa_write(&cpu, 0015U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(2.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.5f)));

    ivory_fpa_write(&cpu, 0511U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(9.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.0f)));

    ivory_fpa_write(&cpu, 0061U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(4.5f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-4.5f)));

    ivory_fpa_write(&cpu, 0555U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-4.5f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(4.5f)));

    /* Single compares: LT, EQ, GT, ZEROP, MINUSP, PLUSP -> (DTP_SINGLE_FLOAT, cond & 1) when !FPEX */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(2.0f)));
    ivory_fpa_write(&cpu, 0105U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(5.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0106U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 1U));
    ivory_fpa_write(&cpu, 0111U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(5.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0112U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0U));
    ivory_fpa_write(&cpu, 0161U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-0.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0162U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 1U));
    ivory_fpa_write(&cpu, 0165U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-1.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0166U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 1U));
    ivory_fpa_write(&cpu, 0171U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.0f)));
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0172U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 1U));

    /* Rounding modes in SR0<2:1>: 0=nearest, 1=zero, 2=+inf, 3=-inf on 1.0f / 3.0f */
    ivory_fpa_write(&cpu, 0600U, TEST_FIX((int32_t)((0x40U | (2U << 1)) << 24))); /* UPWARD */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.0f)));
    ivory_fpa_write(&cpu, 0015U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.0f)));
    uint32_t third_up = ivory_fpa_read(&cpu, 0002U).q.pointer;
    ivory_fpa_write(&cpu, 0600U, TEST_FIX((int32_t)((0x40U | (3U << 1)) << 24))); /* DOWNWARD */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.0f)));
    ivory_fpa_write(&cpu, 0015U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.0f)));
    uint32_t third_down = ivory_fpa_read(&cpu, 0002U).q.pointer;
    CHECK(third_up == third_down + 1U);
    ivory_fpa_write(&cpu, 0600U, TEST_FIX((int32_t)(0x40U << 24))); /* restore NEAREST */

    /* 3. Double-precision add/sub/mul/div/sqrt/compare */
    uint32_t ahi, alo, bhi, blo;
    f64_bits(10.5, &ahi, &alo);
    f64_bits(2.25, &bhi, &blo);
    ivory_fpa_write(&cpu, 0000U, TEST_FIX((int32_t)ahi));
    ivory_fpa_write(&cpu, 0002U, TEST_FIX((int32_t)alo));
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0201U, TEST_FIX((int32_t)bhi)); /* DOUBLE-ADD */
    IvoryWord dhi = ivory_fpa_read(&cpu, 0002U);
    IvoryWord dlo = ivory_fpa_read(&cpu, 0003U);
    CHECK(dhi.q.data_type == DTP_SINGLE_FLOAT);
    CHECK(bits_to_f64(dhi.q.pointer, dlo.q.pointer) == 12.75);

    ivory_fpa_write(&cpu, 0000U, TEST_FIX((int32_t)ahi));
    ivory_fpa_write(&cpu, 0002U, TEST_FIX((int32_t)alo));
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0211U, TEST_FIX((int32_t)bhi)); /* DOUBLE-MULTIPLY */
    CHECK(bits_to_f64(ivory_fpa_read(&cpu, 0002U).q.pointer,
                      ivory_fpa_read(&cpu, 0003U).q.pointer) == 23.625);

    f64_bits(16.0, &bhi, &blo);
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0501U, TEST_FIX((int32_t)bhi)); /* DOUBLE-SQRT */
    CHECK(bits_to_f64(ivory_fpa_read(&cpu, 0002U).q.pointer,
                      ivory_fpa_read(&cpu, 0003U).q.pointer) == 4.0);

    f64_bits(3.0, &ahi, &alo);
    f64_bits(5.0, &bhi, &blo);
    ivory_fpa_write(&cpu, 0000U, TEST_FIX((int32_t)ahi));
    ivory_fpa_write(&cpu, 0002U, TEST_FIX((int32_t)alo));
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0305U, TEST_FIX((int32_t)bhi)); /* DOUBLE-LESSP */
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0306U), ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 1U));

    /* 4. Conversions: FIXNUM<->SINGLE/DOUBLE, SINGLE<->DOUBLE, round vs trunc */
    ivory_fpa_write(&cpu, 0435U, TEST_FIX(-42)); /* FIXNUM->SINGLE */
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-42.0f)));

    ivory_fpa_write(&cpu, 0431U, TEST_FIX(123456789)); /* FIXNUM->DOUBLE */
    CHECK(bits_to_f64(ivory_fpa_read(&cpu, 0002U).q.pointer,
                      ivory_fpa_read(&cpu, 0003U).q.pointer) == 123456789.0);

    ivory_fpa_write(&cpu, 0411U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(2.5f)));
    IvoryWord s2i_r = ivory_fpa_read(&cpu, 0400U); /* SINGLE->FIXNUM round-to-even -> 2 */
    CHECK(s2i_r.q.data_type == DTP_SINGLE_FLOAT && s2i_r.fixnum.value == 2);

    ivory_fpa_write(&cpu, 0415U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-3.9f)));
    IvoryWord s2i_t = ivory_fpa_read(&cpu, 0400U); /* SINGLE->FIXNUM trunc -> -3 */
    CHECK(s2i_t.q.data_type == DTP_SINGLE_FLOAT && s2i_t.fixnum.value == -3);

    f64_bits(3.5, &bhi, &blo);
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0401U, TEST_FIX((int32_t)bhi)); /* DOUBLE->FIXNUM round-to-even -> 4 */
    CHECK(ivory_fpa_read(&cpu, 0400U).fixnum.value == 4);

    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0405U, TEST_FIX((int32_t)bhi)); /* DOUBLE->FIXNUM trunc -> 3 */
    CHECK(ivory_fpa_read(&cpu, 0400U).fixnum.value == 3);

    ivory_fpa_write(&cpu, 0451U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(6.25f)));
    CHECK(bits_to_f64(ivory_fpa_read(&cpu, 0002U).q.pointer,
                      ivory_fpa_read(&cpu, 0003U).q.pointer) == 6.25);

    f64_bits(-7.5, &bhi, &blo);
    ivory_fpa_write(&cpu, 0003U, TEST_FIX((int32_t)blo));
    ivory_fpa_write(&cpu, 0441U, TEST_FIX((int32_t)bhi)); /* DOUBLE->SINGLE */
    CHECK_WORD_EQ(ivory_fpa_read(&cpu, 0002U),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-7.5f)));

    /* 5. FIXNUM-MULTIPLY normal + overflow setting IOVF + MSTAT=15 + last_fpex=1 */
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0374U, TEST_FIX(1000));
    ivory_fpa_write(&cpu, 0375U, TEST_FIX(-250));
    IvoryWord fmul_ok = ivory_fpa_read(&cpu, 0400U);
    CHECK(fmul_ok.q.data_type == DTP_SINGLE_FLOAT && fmul_ok.fixnum.value == -250000);
    CHECK(cpu.fpa.last_fpex == 0U);

    ivory_fpa_write(&cpu, 0374U, TEST_FIX(100000));
    ivory_fpa_write(&cpu, 0375U, TEST_FIX(100000)); /* 10^10 > INT32_MAX */
    IvoryWord fmul_ovf = ivory_fpa_read(&cpu, 0400U);
    CHECK(fmul_ovf.q.data_type == DTP_FIXNUM);
    CHECK(cpu.fpa.last_fpex == 1U);
    CHECK((cpu.fpa.status_regs[3] & 0x01U) != 0U); /* IOVF */
    CHECK((cpu.fpa.status_regs[6] & 0x0FU) == 15U); /* %W3X64-INTEGER-OVERFLOW */
    CHECK((cpu.fpa.status_regs[11] & 0x80U) != 0U); /* FPEX-TAKEN */

    /* 6. Denormalized input sets DNRM + DTP_FIXNUM result when enabled */
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x00000001U));
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.0f)));
    IvoryWord dnrm_res = ivory_fpa_read(&cpu, 0002U);
    CHECK(dnrm_res.q.data_type == DTP_FIXNUM);
    CHECK(cpu.fpa.last_fpex == 1U);
    CHECK((cpu.fpa.status_regs[3] & 0x10U) != 0U); /* DNRM */

    /* 7. OP_QUOTIENT single-float div-by-zero takes arith trap + populates FPA status */
    trap_reset();
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.0f)));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(0.0f)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_QUOTIENT, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK(g_last_trap == (IVORY_TRAP_ARITH_EXCEPTION_BASE | ((OP_QUOTIENT & 0x1FU) << 6) |
                          ((DTP_SINGLE_FLOAT & 7U) << 3) | (DTP_SINGLE_FLOAT & 7U)));
    CHECK(cpu.fpa.last_fpex == 1U);
    CHECK((cpu.fpa.status_regs[3] & 0x20U) != 0U);  /* DVZ */
    CHECK((cpu.fpa.status_regs[11] & 0x80U) != 0U); /* FPEX-TAKEN */

    /* 8. OP_UNARY_MINUS routes through WTL3164 NEG (pure sign-bit op: flips NaN sign without trapping) */
    trap_reset();
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0)); /* Clear sticky FPEX from #7 */
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(3.5f)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_UNARY_MINUS, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-3.5f)));

    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x7FC00000U)); /* qNaN */
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_UNARY_MINUS, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu),
                  ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0xFFC00000U));

    /* 9. Fixnum OP_MULTIPLY routes through FPA 0374 -> overflow sets SR3.IOVF & SR11.FPEX_TAKEN */
    trap_reset();
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    ivory_cpu_push(&cpu, TEST_FIX(100000));
    ivory_cpu_push(&cpu, TEST_FIX(100000));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MULTIPLY, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK((cpu.fpa.status_regs[3] & 0x01U) != 0U);  /* SR3.IOVF */
    CHECK((cpu.fpa.status_regs[11] & 0x80U) != 0U); /* SR11.FPEX_TAKEN */

    /* 10. Single-float MIN/MAX/INCREMENT/DECREMENT route through arithmetic exception traps */
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.5f)));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(2.5f)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_MIN, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);

    trap_reset();
    mem_put(cpu.fp.q.pointer + 2U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(1.5f)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_INCREMENT, IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);

    /* 11. Single-float ZEROP/MINUSP/PLUSP route through FPA */
    ivory_fpa_write(&cpu, 0603U, TEST_FIX(0));
    ivory_fpa_write(&cpu, 0613U, TEST_FIX(0));
    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, f32_bits(-2.0f)));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_MINUSP, IVORY_ADDR_SP, 0)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_T);
    /* NaN on MINUSP with SR2.INV=1 traps via FPA with F_NAN|F_INV */
    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0x7FC00000U));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_MINUSP, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_post_trap);
    CHECK((cpu.fpa.status_regs[3] & 0xC0U) == 0xC0U); /* NAN | INV */
}

static void test_error_trap_microstates(void) {
    IvoryCpu cpu;

    /* 1. DIVIDE_BY_ZERO & DIVIDE_BIGNUM_STEP */
    const uint16_t div_ops[4] = {
        OP_QUOTIENT, OP_REMAINDER, OP_RATIONAL_QUOTIENT, OP_FLOOR
    };
    for (size_t i = 0; i < 4U; i++) {
        cpu_init_test(&cpu);
        ivory_cpu_push(&cpu, TEST_FIX(10));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(div_ops[i],
                                                          IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
        CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR && !g_last_post_trap);
        CHECK(g_last_microstate == IVORY_REV4_USTATE_DIVIDE_BY_ZERO);
    }

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_DIVIDE_BIGNUM_STEP);

    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_NIL);
    ivory_cpu_push(&cpu, TEST_FIX(0));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_DIVIDE_BIGNUM_STEP,
                                                      IVORY_ADDR_IMMEDIATE, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_WTA_TERN_FIXNUMS);

    /* 2. BAD_CDR_CODE_IN_MEMORY (CDR=3 in CDR and RPLACD) */
    cpu_init_test(&cpu);
    mem_put(0x2100U, ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 42U));
    IvoryWord bad_cdr_list = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x2100U);
    mem_put(cpu.fp.q.pointer + 1U, bad_cdr_list);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_CDR, IVORY_ADDR_FP, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_fault_vma == 0x2100U);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);

    trap_reset();
    ivory_cpu_push(&cpu, bad_cdr_list);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 99)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_fault_vma == 0x2100U);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);

    /* 3. SUBSCRIPT_BOUNDS_ERROR (AREF-1, ASET-1, ALOC-1, ARRAY-LEADER, FAST-AREF-1, INSTANCE-REF) */
    cpu_init_test(&cpu);
    mem_put(0x4000U, make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 2U));
    IvoryWord obj_arr = ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4000U);

    ivory_cpu_push(&cpu, obj_arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, obj_arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, obj_arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ALOC_1, IVORY_ADDR_IMMEDIATE, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, obj_arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ARRAY_LEADER,
                                                     IVORY_ADDR_IMMEDIATE, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);

    /* FAST-AREF-1 OOB & non-fixnum index */
    cpu_init_test(&cpu);
    cpu.scratchpad[IVORY_REG_EVENT_COUNT - 01000U] = TEST_FIX(1);
    mem_put(0x4000U, make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U));
    uint32_t reg_base = cpu.sp.q.pointer + 1U;
    ivory_cpu_push(&cpu, obj_arr);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SETUP_1D_ARRAY, IVORY_ADDR_SP, 0)) == IVORY_OK);
    uint8_t ctrl_fp_off = (uint8_t)((reg_base + 1U) - cpu.fp.q.pointer);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(4));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_AREF_1,
                                                     IVORY_ADDR_FP, ctrl_fp_off)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_FAST_AREF_1,
                                                     IVORY_ADDR_FP, ctrl_fp_off)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_ARRAY_REG_OR_INDEX);

    /* 4. ALOC_NON_OBJECT_ARRAY */
    cpu_init_test(&cpu);
    mem_put(0x4300U, make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 4U, 0U));
    mem_put(0x4310U, make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 0U, 4U, 0U));

    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x4300U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ALOC_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_ALOC_NON_OBJECT_ARRAY);

    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4310U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ALOC_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_ALOC_NON_OBJECT_ARRAY);

    /* 5. Representative WTA, array element, list, instance, and control traps */
    cpu_init_test(&cpu);
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_CAR, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_LIST_LOCATIVE_OR_NIL);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ENDP, IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_NIL);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RPLACA, IVORY_ADDR_IMMEDIATE, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_CONS_OR_LOCATIVE);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SETUP_1D_ARRAY,
                                                     IVORY_ADDR_SP, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_ARRAY);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_ARRAY_ACCESS_BIN);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, obj_arr);
    mem_put(0x4000U, make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U));
    mem_put(cpu.fp.q.pointer + 2U, TEST_NIL);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_ARRAY_ACCESS_TERN);

    /* Specialized array ASET type checks */
    trap_reset();
    mem_put(0x4300U, make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 4U, 0U));
    mem_put(0x4310U, make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 0U, 4U, 0U));
    ivory_cpu_push(&cpu, TEST_NIL);
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, 0x4310U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_FIXNUM_ARRAY_ASET_TYPE_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(65));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x4300U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_CHAR_ARRAY_ASET_TYPE_ERROR);

    trap_reset();
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x100U));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x4300U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_NON_8_BIT_CHARACTER);

    trap_reset();
    mem_put(0x4320U, make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 1U, 4U, 0U));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 0x10000U));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_STRING, 0x4320U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_NON_16_BIT_CHARACTER);

    /* Lexical / SET-TAG / Instance WTA traps */
    trap_reset();
    mem_put(cpu.fp.q.pointer + 3U, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_PUSH_LEXICAL_VAR_0,
                                                     IVORY_ADDR_FP, 3)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_LOCATIVE);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(99));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_POP_LEXICAL_VAR_0,
                                                     IVORY_ADDR_FP, 3)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG2_LIST_OR_LOCATIVE);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TAG, IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG2_FIXNUM);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_INSTANCE_REF,
                                                     IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_BIN_INSTANCE_FIXNUM);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, 0x7000U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_INSTANCE_SET,
                                                     IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_TERN_INSTANCE_FIXNUM);

    /* Stack / Arith WTA + BRANCH_DOT_ERROR + I_STAGE_ERROR */
    trap_reset();
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_ZEROP, IVORY_ADDR_FP, 2)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_NUMBER);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(65));
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_CHAR_LDB, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_ARG1_CHARACTER);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    ivory_cpu_push(&cpu, TEST_FIX(65));
    CHECK(ivory_isa_exec_arith(&cpu, make_immed10_instr(OP_CHAR_DPB, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_BIN_CHAR_FIXNUM);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_NIL);
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_LSH, IVORY_ADDR_IMMEDIATE, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(1));
    CHECK(ivory_isa_exec_stack(&cpu, make_stack_instr(OP_STACK_BLT,
                                                      IVORY_ADDR_IMMEDIATE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_WTA_BIN_LOCATIVES);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_T);
    CHECK(ivory_isa_exec_stack(&cpu, make_immed10_instr(OP_BRANCH_TRUE, 0)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_BRANCH_DOT_ERROR);

    trap_reset();
    uint32_t ea = 0U;
    CHECK(ivory_cpu_resolve_address(&cpu, make_stack_instr(OP_POP, IVORY_ADDR_IMMEDIATE, 0),
                                    &ea) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_I_STAGE_ERROR);

    /* List tail & assoc element errors */
    trap_reset();
    mem_put(0x3100U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 1U));
    mem_put(0x3101U, TEST_FIX(99));
    mem_put(cpu.fp.q.pointer + 4U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3100U));
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MEMBER, IVORY_ADDR_FP, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);

    trap_reset();
    ivory_cpu_push(&cpu, TEST_FIX(2));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASSOC, IVORY_ADDR_FP, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_ASSOC_LIST_ELEMENT_NOT_LIST);
}

static uint16_t rfc1071_fold16(uint32_t sum32) {
    uint32_t s = (sum32 & 0xFFFFU) + (sum32 >> 16);
    s = (s & 0xFFFFU) + (s >> 16);
    return (uint16_t)(s & 0xFFFFU);
}

static void test_alu_enable_load_cin(void) {
    IvoryCpu cpu;

    /* Exact Genera 8.3 TCP::BLOCK-CHECKSUM control word (#x01038000):
     * enable_load_cin=1 (bit 24), condition=3 (SIGNED-OVERFLOW, bits 20:16),
     * function_class=2 (ADDER, bits 15:14), function_bits=0 (OP2, PASS, CIN=0). */
    const uint32_t cksum_ctl = make_alu_ctl(0, 0, 0, 2, 3, 0, 0, 0, 1);
    CHECK(cksum_ctl == UINT32_C(0x01038000));

    /* 1. Classic 20-byte IPv4 header RFC 1071 checksum (compute + verify) via OP_ALU + OP_ALU 0 */
    static const uint32_t ipv4_hdr_zero[5] = {
        UINT32_C(0x45000073), UINT32_C(0x00004000), UINT32_C(0x40110000),
        UINT32_C(0xC0A80001), UINT32_C(0xC0A800C7)
    };
    static const uint32_t ipv4_hdr_valid[5] = {
        UINT32_C(0x45000073), UINT32_C(0x00004000), UINT32_C(0x4011B861),
        UINT32_C(0xC0A80001), UINT32_C(0xC0A800C7)
    };
    static const uint8_t ipv4_expected_cin[5] = { 0U, 0U, 0U, 1U, 1U };

    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = cksum_ctl;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    for (size_t i = 0; i < 5U; i++) {
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)ipv4_hdr_zero[i]));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
        CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == ipv4_expected_cin[i]);
        CHECK(((cpu.alu_ctrl.raw >> 10) & 1U) == ipv4_expected_cin[i]);
    }
    /* Pending carry before final %ALU 0 */
    CHECK((cpu.alu_ctrl.raw & (UINT32_C(1) << 10)) != 0U);
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK((cpu.alu_ctrl.raw & (UINT32_C(1) << 10)) == 0U);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0x0661413D));
    CHECK((uint16_t)(~rfc1071_fold16(ivory_cpu_tos(&cpu).q.pointer) & 0xFFFFU) == UINT16_C(0xB861));

    /* Verify checksummed IPv4 header folds to 0xFFFF (~0xFFFF == 0x0000) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = cksum_ctl;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    for (size_t i = 0; i < 5U; i++) {
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)ipv4_hdr_valid[i]));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    }
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0x0661F99E));
    CHECK(rfc1071_fold16(ivory_cpu_tos(&cpu).q.pointer) == UINT16_C(0xFFFF));
    CHECK((uint16_t)(~rfc1071_fold16(ivory_cpu_tos(&cpu).q.pointer) & 0xFFFFU) == UINT16_C(0x0000));

    /* 2. TCP segment (IPv4 pseudo-header + TCP header + 16B payload, multiple 0->1, 1->1, 1->0 carries) */
    static const uint32_t tcp_words_zero[12] = {
        UINT32_C(0xC0A80164), UINT32_C(0xC0A801C8), UINT32_C(0x00060024),
        UINT32_C(0xD4310050), UINT32_C(0xDEADBEEF), UINT32_C(0xCAFEBABE),
        UINT32_C(0x5018FAF0), UINT32_C(0x00000000),
        UINT32_C(0xFFFF0102), UINT32_C(0x80001234), UINT32_C(0x7FFF5678), UINT32_C(0xFEDCBA98)
    };
    static const uint8_t tcp_expected_cin[12] = { 0U, 1U, 0U, 1U, 1U, 0U, 1U, 0U, 1U, 0U, 1U, 1U };

    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = cksum_ctl;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    for (size_t i = 0; i < 12U; i++) {
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)tcp_words_zero[i]));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
        CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == tcp_expected_cin[i]);
    }
    /* Final %ALU 0 folds pending CIN=1 into 0x4E279C89 -> 0x4E279C8A and clears CIN -> 0 */
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0x4E279C89));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0x4E279C8A));
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);
    uint16_t tcp_cksum = (uint16_t)(~rfc1071_fold16(ivory_cpu_tos(&cpu).q.pointer) & 0xFFFFU);
    CHECK(tcp_cksum == UINT16_C(0x154E));

    /* Verify checksummed TCP segment yields 0xFFFF (~0xFFFF == 0x0000) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = cksum_ctl;
    ivory_cpu_push(&cpu, TEST_FIX(0));
    for (size_t i = 0; i < 12U; i++) {
        uint32_t w = (i == 7U) ? ((uint32_t)tcp_cksum << 16) : tcp_words_zero[i];
        mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)w));
        CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == IVORY_OK);
    }
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0x63759C8A));
    CHECK(rfc1071_fold16(ivory_cpu_tos(&cpu).q.pointer) == UINT16_C(0xFFFF));

    /* Corner case: %ALU 0 with sum=0xFFFFFFFF and CIN=1 wraps to 0x00000000 and keeps CIN=1 */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = cksum_ctl | (UINT32_C(1) << 10);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)UINT32_C(0xFFFFFFFF)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 0)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 0U);
    CHECK((cpu.alu_ctrl.raw & (UINT32_C(1) << 10)) != 0U);

    /* 3. enable_load_cin == 0: CIN stays fixed at static fn_bits<0> (never overwritten!) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0 /* CIN=0 */, 2 /* ADDER */, 3, 0, 0, 0, 0 /* load_cin=0 */);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)UINT32_C(0xFFFFFFFF)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 0U);
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 0U); /* Carry-out NOT loaded */

    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 1 /* CIN=1 */, 2 /* ADDER */, 3, 0, 0, 0, 0 /* load_cin=0 */);
    ivory_cpu_push(&cpu, TEST_FIX(10));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 5)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 16U); /* 10 + 5 + 1 */
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 1U); /* Static CIN=1 NOT cleared */
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 5)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 22U); /* 16 + 5 + 1 */
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);

    /* 4. Non-adder classes (BOOL=0, BYTE=1, MUL/DIV=3) with enable_load_cin=1 must NOT touch bit 10 */
    static const uint8_t non_adder_classes[3] = { 0U, 1U, 3U };
    for (size_t c = 0; c < 3U; c++) {
        for (uint8_t bit0 = 0U; bit0 <= 1U; bit0++) {
            cpu_init_test(&cpu);
            cpu.alu_ctrl.raw = make_alu_ctl(0, 0, (uint8_t)(0x06U | bit0), non_adder_classes[c],
                                            0, 0, 0, 0, 1 /* load_cin=1 */);
            uint32_t raw_before = cpu.alu_ctrl.raw;
            ivory_cpu_push(&cpu, TEST_FIX((int32_t)UINT32_C(0xFFFFFFFF)));
            CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 1)) == IVORY_OK);
            CHECK(cpu.alu_ctrl.raw == raw_before);
        }
    }

    /* 5. Subtraction / inverted op2 (op2_invert=1, fn_bits=0x5): raw cout uninverted (1=no-borrow, 0=borrow) */
    cpu_init_test(&cpu);
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0x05U /* op2_invert=1, op2_zero=0, cin=1 */,
                                    2 /* ADDER */, 3, 0, 0, 0, 1 /* load_cin=1 */);
    /* 10 - 3 = 7, no borrow -> cout=1 -> bit 10 stays 1 */
    ivory_cpu_push(&cpu, TEST_FIX(10));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 3)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 7U);
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);

    /* Multi-word 64-bit subtraction: (0x00000005_00000003) - (0x00000002_0000000A) = 0x00000002_FFFFFFF9 */
    ivory_cpu_push(&cpu, TEST_FIX(3));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 10)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == UINT32_C(0xFFFFFFF9));
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 0U); /* borrow -> cout=0 */
    ivory_cpu_push(&cpu, TEST_FIX(5));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 2)) == IVORY_OK);
    CHECK(ivory_cpu_tos(&cpu).q.pointer == 2U); /* 5 + (~2) + 0 = 5 - 2 - 1 = 2 */
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 1U); /* no borrow -> cout=1 */

    /* 6. Trapping %ALU (enable_condition_exception=1 when cond met) preserves pre-instruction CIN */
    cpu_init_test(&cpu);
    trap_reset();
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0 /* CIN=0 */, 2 /* ADDER */,
                                    3 /* SIGNED-OVERFLOW */, 0, 0, 1 /* exc=1 */, 1 /* load_cin=1 */);
    /* 0x80000000 + 0x80000000 -> signed_overflow=1 AND carry_out=1; must trap and keep CIN=0! */
    mem_put(cpu.fp.q.pointer + 1U, TEST_FIX((int32_t)UINT32_C(0x80000000)));
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)UINT32_C(0x80000000)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_FP, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_ALU));
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);

    /* Also test ZERO condition trap with carry_out=1 (0xFFFFFFFF + 1 == 0) keeping pre-CIN=0 */
    trap_reset();
    cpu.alu_ctrl.raw = make_alu_ctl(0, 0, 0 /* CIN=0 */, 2 /* ADDER */,
                                    6 /* ZERO */, 0, 0, 1 /* exc=1 */, 1 /* load_cin=1 */);
    ivory_cpu_push(&cpu, TEST_FIX((int32_t)UINT32_C(0xFFFFFFFF)));
    CHECK(ivory_isa_exec_arith(&cpu, make_stack_instr(OP_ALU, IVORY_ADDR_IMMEDIATE, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_ALU));
    CHECK((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);
}

static void test_phase_a_lisp_fast_cons_ops(void) {
    IvoryCpu cpu;

    /* 1. OP_RGETF across CDR_NEXT, CDR_NORMAL, CDR_NIL, NIL plist, forwarding pointers, and CDR_ERROR */
    cpu_init_test(&cpu);
    /* Plist at 0x3400: (101 1001 102 1002 103 1003) using mixed CDR_NEXT, CDR_NORMAL, ONE_Q_FORWARD, CDR_NIL */
    mem_put(0x3400U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 101U));
    mem_put(0x3401U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 1001U));
    mem_put(0x3402U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3410U));
    /* Forwarded key at 0x3410 -> 0x3420 (fixnum 102), value at 0x3411 (CDR_NORMAL -> 0x3430) */
    mem_put(0x3410U, ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, 0x3420U));
    mem_put(0x3411U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 1002U));
    mem_put(0x3412U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3430U));
    mem_put(0x3420U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 102U));
    /* Final pair at 0x3430: key 103 (CDR_NEXT), val 1003 (CDR_NIL) */
    mem_put(0x3430U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 103U));
    mem_put(0x3431U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 1003U));

    IvoryWord plist = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3400U);
    mem_put(cpu.fp.q.pointer + 1U, plist);

    /* Hit 1st pair (CDR_NEXT) */
    ivory_cpu_push(&cpu, TEST_FIX(101));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 1)) == IVORY_OK);
    IvoryWord r_tail = TEST_NIL, r_val = TEST_NIL;
    CHECK(ivory_cpu_pop(&cpu, &r_tail) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_val) == IVORY_OK);
    CHECK_WORD_EQ(r_val, TEST_FIX(1001));
    CHECK_WORD_EQ(r_tail, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3401U));

    /* Hit 2nd pair (ONE_Q_FORWARD key) */
    ivory_cpu_push(&cpu, TEST_FIX(102));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_tail) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_val) == IVORY_OK);
    CHECK_WORD_EQ(r_val, TEST_FIX(1002));
    CHECK_WORD_EQ(r_tail, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3411U));

    /* Hit 3rd pair (CDR_NIL terminated) */
    ivory_cpu_push(&cpu, TEST_FIX(103));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_tail) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_val) == IVORY_OK);
    CHECK_WORD_EQ(r_val, TEST_FIX(1003));
    CHECK_WORD_EQ(r_tail, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3431U));

    /* Miss -> pushes (NIL, NIL) */
    ivory_cpu_push(&cpu, TEST_FIX(999));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_tail) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_val) == IVORY_OK);
    CHECK_WORD_EQ(r_val, TEST_NIL);
    CHECK_WORD_EQ(r_tail, TEST_NIL);

    /* NIL plist -> pushes (NIL, NIL) */
    mem_put(cpu.fp.q.pointer + 2U, TEST_NIL);
    ivory_cpu_push(&cpu, TEST_FIX(101));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 2)) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_tail) == IVORY_OK);
    CHECK(ivory_cpu_pop(&cpu, &r_val) == IVORY_OK);
    CHECK_WORD_EQ(r_val, TEST_NIL);
    CHECK_WORD_EQ(r_tail, TEST_NIL);

    /* CDR_ERROR (CDR_JUMP=3) inside plist traps BAD_CDR_CODE_IN_MEMORY */
    trap_reset();
    mem_put(0x3440U, ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 101U));
    mem_put(cpu.fp.q.pointer + 3U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3440U));
    ivory_cpu_push(&cpu, TEST_FIX(101));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_RGETF, IVORY_ADDR_FP, 3)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_ERROR);
    CHECK(g_last_microstate == IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);

    /* 2. OP_MEMBER & OP_ASSOC: deferred CDR fault on match vs mismatch, forwarding pointers */
    cpu_init_test(&cpu);
    /* List at 0x3500: (10 . <faulting cdr at 0x3501>) -> matching 10 MUST NOT read/fault 0x3501! */
    mem_put(0x3500U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 10U));
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3500U));
    g_fault_read_enabled = true;
    g_fault_read_vma = 0x3501U;
    g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;
    ivory_cpu_push(&cpu, TEST_FIX(10));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MEMBER, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK(!g_trap_fired);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3500U));

    /* Mismatch MUST fault on 0x3501 */
    trap_reset();
    g_fault_read_enabled = true;
    g_fault_read_vma = 0x3501U;
    g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;
    ivory_cpu_push(&cpu, TEST_FIX(20));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_MEMBER, IVORY_ADDR_FP, 1)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_trap == IVORY_TRAP_PAGE_NOT_RESIDENT && g_last_fault_vma == 0x3501U);

    /* OP_ASSOC with NIL entries, CDR_NEXT, CDR_NORMAL, forwarded entry, and match-before-CDR-fault */
    cpu_init_test(&cpu);
    mem_put(0x3600U, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, 0xF8041200U)); /* skipped NIL */
    mem_put(0x3601U, ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, 0x3610U));  /* (55 . 550) */
    mem_put(0x3602U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3620U));
    mem_put(0x3610U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 55U));
    mem_put(0x3611U, TEST_FIX(550));
    mem_put(0x3620U, ivory_make_word(IVORY_CDR_NIL, DTP_ONE_Q_FORWARD, 0x3630U));
    mem_put(0x3630U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3640U));    /* (66 . 660) */
    mem_put(0x3640U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 66U));
    mem_put(0x3641U, TEST_FIX(660));
    mem_put(cpu.fp.q.pointer + 2U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3600U));

    ivory_cpu_push(&cpu, TEST_FIX(66));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASSOC, IVORY_ADDR_FP, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3640U));

    ivory_cpu_push(&cpu, TEST_FIX(77));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_ASSOC, IVORY_ADDR_FP, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);

    /* 3. OP_SET_TO_CDR_PUSH_CAR across CDR_NIL, CDR_NORMAL, CDR_ERROR, NIL, forwarding */
    cpu_init_test(&cpu);
    mem_put(0x3700U, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 701U));
    mem_put(0x3704U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 702U));
    mem_put(0x3705U, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3710U));
    mem_put(0x3708U, ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 703U));

    /* CDR_NIL */
    mem_put(cpu.fp.q.pointer + 1U, ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, 0x3700U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 1)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(701));
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 1U),
                  ivory_make_word(IVORY_CDR_NORMAL, DTP_NIL, 0xF8041200U));

    /* CDR_NORMAL */
    mem_put(cpu.fp.q.pointer + 2U, ivory_make_word(IVORY_CDR_NIL, DTP_LIST, 0x3704U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 2)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_FIX(702));
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 2U),
                  ivory_make_word(IVORY_CDR_NIL, DTP_LIST, 0x3710U));

    /* NIL operand -> stays NIL, pushes NIL */
    mem_put(cpu.fp.q.pointer + 3U, ivory_make_word(IVORY_CDR_NORMAL, DTP_NIL, 0xF8041200U));
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 3)) == IVORY_OK);
    CHECK_WORD_EQ(ivory_cpu_tos(&cpu), TEST_NIL);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 3U),
                  ivory_make_word(IVORY_CDR_NORMAL, DTP_NIL, 0xF8041200U));

    /* CDR_ERROR -> traps WITHOUT mutating stack slot or SP */
    trap_reset();
    uint32_t sp_saved = cpu.sp.q.pointer;
    IvoryWord orig_slot = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x3708U);
    mem_put(cpu.fp.q.pointer + 4U, orig_slot);
    CHECK(ivory_isa_exec_lisp(&cpu, make_stack_instr(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 4)) == TEST_TRAP_STATUS);
    CHECK(g_trap_fired && g_last_microstate == IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);
    CHECK(cpu.sp.q.pointer == sp_saved);
    CHECK_WORD_EQ(mem_get(cpu.fp.q.pointer + 4U), orig_slot);
}

int main(void) {
    RUN_TEST(test_format1_addressing_and_stack_ops);
    RUN_TEST(test_predicates_canonical_t_nil_and_order);
    RUN_TEST(test_branches_and_loops);
    RUN_TEST(test_arith_fixnum_and_traps);
    RUN_TEST(test_arith_alu_byte_and_bignum);
    RUN_TEST(test_alu_enable_load_cin);
    RUN_TEST(test_lisp_lists_and_allocation);
    RUN_TEST(test_phase_a_lisp_fast_cons_ops);
    RUN_TEST(test_lisp_arrays_and_fast_aref);
    RUN_TEST(test_lisp_lexical_instance_logic_and_dispatch);
    RUN_TEST(test_fpa_w3x64);
    RUN_TEST(test_error_trap_microstates);

    printf("\nSummary: %d run, %d failed\n", g_tests_run, g_tests_failed);
    return g_tests_failed == 0 ? 0 : 1;
}
