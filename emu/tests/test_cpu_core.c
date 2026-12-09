/*
 * SPDX-License-Identifier: MIT
 *
 * test_cpu_core.c — Unit tests for cpu.c, isa_call.c, and isa_sys.c
 */

#include "emu_os.h"
#include "ivory_asm_offsets.h"
#include "ivory_emu.h"
#include "ivory_jit_x64.h"
#include "test_rom_fixture.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Local Minimal Test Stubs (mem, merlin, isa_{stack,arith,lisp})             *
 * ========================================================================== */

#define TEST_RAM_BASE   UINT32_C(0x00000000)
#define TEST_RAM_WORDS  65536U
#define TEST_TRAP_BASE  UINT32_C(0x00040000)
#define TEST_TRAP_WORDS 8192U

static IvoryWord g_ram[TEST_RAM_WORDS];
static IvoryWord g_trap_mem[TEST_TRAP_WORDS];
static bool g_stub_high_irq_asserted = false;
static bool g_stub_low_irq_asserted = false;
static uint64_t g_stub_merlin_ticks = 0U;
static uint64_t g_stub_merlin_calls = 0U;
static uint64_t g_stub_dma_service_calls = 0U;
static uint64_t g_stub_icache_resolve_calls = 0U;
static bool g_stub_icache_enabled = true;
static uint64_t g_stub_us_until_timer_irq = UINT64_MAX;
static uint32_t g_stub_map_cache_invalidations = 0U;
static IvoryWord g_stub_boot_comm[IVORY_BOOT_COMM_AREA_WORDS];
static bool g_fault_read_enabled = false;
static uint32_t g_fault_read_vma = 0U;
static IvoryTrapVector g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;
static bool g_fault_write_enabled = false;
static uint32_t g_fault_write_vma = 0U;
static IvoryTrapVector g_fault_write_trap = IVORY_TRAP_PAGE_WRITE_FAULT;

static IvoryWord *lookup_test_mem(uint32_t vma, IvoryDataType dtp) {
    uint32_t pma = (dtp == DTP_PHYSICAL_ADDRESS) ? vma
                   : ((vma >= IVORY_VMA_EQUALS_PMA_BASE) ? (vma & IVORY_VMA_EQUALS_PMA_MASK) : vma);
    if (pma < TEST_RAM_WORDS) {
        return &g_ram[pma];
    }
    if (pma >= TEST_TRAP_BASE && pma < TEST_TRAP_BASE + TEST_TRAP_WORDS) {
        return &g_trap_mem[pma - TEST_TRAP_BASE];
    }
    if (pma >= IVORY_BOOT_COMM_AREA_PMA &&
        pma < IVORY_BOOT_COMM_AREA_PMA + IVORY_BOOT_COMM_AREA_WORDS) {
        return &g_stub_boot_comm[pma - IVORY_BOOT_COMM_AREA_PMA];
    }
    return NULL;
}

static void reset_test_env(IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board, uint32_t entry_vma) {
    memset(g_ram, 0, sizeof(g_ram));
    memset(g_trap_mem, 0, sizeof(g_trap_mem));
    memset(g_stub_boot_comm, 0, sizeof(g_stub_boot_comm));
    memset(mem, 0, sizeof(*mem));
    memset(board, 0, sizeof(*board));
    g_stub_high_irq_asserted = false;
    g_stub_low_irq_asserted = false;
    g_stub_merlin_ticks = 0U;
    g_stub_merlin_calls = 0U;
    g_stub_dma_service_calls = 0U;
    g_stub_icache_resolve_calls = 0U;
    g_stub_icache_enabled = true;
    g_stub_us_until_timer_irq = UINT64_MAX;
    g_stub_map_cache_invalidations = 0U;
    g_fault_read_enabled = false;
    g_fault_read_vma = 0U;
    g_fault_write_enabled = false;
    g_fault_write_vma = 0U;
    mem->ram = g_ram;
    mem->ram_words = TEST_RAM_WORDS;
    mem->board = board;
    ivory_cpu_init(cpu, mem);
    ivory_cpu_reset(cpu, entry_vma);
}

static IvoryWord pack_pair(IvoryCdrCode seq, uint32_t even_hw, uint32_t odd_hw) {
    IvoryWord w;
    w.raw = ((uint64_t)(seq & 3U) << 38) |
            (UINT64_C(0x30) << 32) |
            ((uint64_t)(odd_hw & 0x3FFFFU) << 18) |
            (uint64_t)(even_hw & 0x3FFFFU);
    return w;
}

static uint32_t hw_enc(uint8_t op, uint8_t mode, uint8_t off) {
    return ((uint32_t)op << 10) | ((uint32_t)(mode & 3U) << 8) | (uint32_t)off;
}

static uint32_t hw_imm10(uint8_t op, uint16_t imm10) {
    return ((uint32_t)op << 10) | (uint32_t)(imm10 & 0x3FFU);
}

static IvoryWord pack_entry(uint8_t op, uint8_t min_biased, uint8_t max_biased) {
    IvoryWord w;
    w.raw = 0U;
    w.entry_instr.seq_code = IVORY_CDR_JUMP;
    w.entry_instr.top_bits = 3U;
    w.entry_instr.opcode = op;
    w.entry_instr._mode_bits = 0U;
    w.entry_instr.min_args = min_biased;
    w.entry_instr.max_args = max_biased;
    return w;
}

void merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us) {
    (void)board;
    (void)cpu;
    g_stub_merlin_calls++;
    g_stub_merlin_ticks += delta_us;
}

void merlin_service_dma(MerlinBoard *board, IvoryCpu *cpu) {
    (void)board;
    (void)cpu;
    g_stub_dma_service_calls++;
}

void merlin_refresh_irq_cache(MerlinBoard *board) {
    if (!board) {
        return;
    }
    board->irq_active_cached =
        (g_stub_high_irq_asserted ? 1U : 0U) | (g_stub_low_irq_asserted ? 2U : 0U);
}

uint64_t merlin_us_until_next_timer_irq(const MerlinBoard *board) {
    (void)board;
    return g_stub_us_until_timer_irq;
}

bool merlin_irq_asserted(const MerlinBoard *board) {
    (void)board;
    return g_stub_high_irq_asserted || g_stub_low_irq_asserted;
}

bool merlin_high_prio_irq_asserted(const MerlinBoard *board) {
    (void)board;
    return g_stub_high_irq_asserted;
}

bool merlin_low_prio_irq_asserted(const MerlinBoard *board) {
    (void)board;
    return g_stub_low_irq_asserted;
}

bool vme_bus_direct_pma_is_nosync_vram(const VmeBus *bus, uint32_t pma) {
    (void)bus;
    (void)pma;
    return false;
}

void ivory_mem_invalidate_map_cache(IvoryMem *mem) {
    if (mem) {
        mem->map_epoch++;
        mem->code_map_epoch++;
        ivory_dcache_flush(mem->dcache);
    }
    g_stub_map_cache_invalidations++;
}

void ivory_mem_invalidate_map_entry(IvoryMem *mem, uint32_t vma) {
    if (mem) {
        mem->map_epoch++;
        mem->code_map_epoch++;
    }
    (void)vma;
}

void ivory_mem_load_map_entry(IvoryMem *mem, uint32_t vma, uint32_t pht1_raw, bool only_if_matching) {
    if (mem) {
        mem->map_epoch++;
        mem->code_map_epoch++;
    }
    (void)vma;
    (void)pht1_raw;
    (void)only_if_matching;
}

const IvoryWord *ivory_mem_resolve_icache_page(IvoryCpu *cpu, uint32_t vma,
                                               uint64_t *out_epoch,
                                               uint32_t *out_ppn_tag) {
    g_stub_icache_resolve_calls++;
    if (!g_stub_icache_enabled || !cpu || !cpu->mem) {
        return NULL;
    }
    bool tt = false;
    if (((vma >> 27) & 0x1FU) != IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
        IvoryMapCacheEntry *mc = &cpu->mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        if (mc->valid && mc->vpn == vpn) {
            mc->used_for_icache = true;
            tt = mc->transport_trap;
        }
    }
    uint32_t pma = (vma >= IVORY_VMA_EQUALS_PMA_BASE) ? (vma & IVORY_VMA_EQUALS_PMA_MASK) : vma;
    uint32_t base_pma = pma & ~UINT32_C(0xFF);
    if (base_pma < TEST_RAM_WORDS && (TEST_RAM_WORDS - base_pma) >= 256U) {
        if (out_epoch) {
            *out_epoch = cpu->mem->code_map_epoch;
        }
        if (out_ppn_tag) {
            *out_ppn_tag = (base_pma >> IVORY_PAGE_OFFSET_BITS) | (tt ? IVORY_DCACHE_TT_FLAG : 0U);
        }
        return &g_ram[base_pma];
    }
    return NULL;
}

bool ivory_mem_peek_vma(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out, uint32_t *out_pma) {
    (void)cpu;
    IvoryWord *slot = lookup_test_mem(vma, DTP_LOCATIVE);
    if (!slot) {
        return false;
    }
    if (out) {
        *out = *slot;
    }
    if (out_pma) {
        *out_pma = (vma >= IVORY_VMA_EQUALS_PMA_BASE) ? (vma & IVORY_VMA_EQUALS_PMA_MASK) : vma;
    }
    return true;
}

IvoryStatus ivory_mem_cycle_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord *out, uint32_t *resolved_vma) {
    (void)cpu;
    uint32_t cur_vma = vma;
    for (uint32_t hops = 0U; hops < IVORY_EMU_MAX_INDIRECTIONS; hops++) {
        if (g_fault_read_enabled && cur_vma == g_fault_read_vma) {
            return ivory_cpu_take_trap(cpu, g_fault_read_trap, cur_vma, 0U, false);
        }
        IvoryWord *slot = lookup_test_mem(cur_vma, addr_dtp);
        if (!slot) {
            return IVORY_ERR_BUS_FAULT;
        }
        IvoryWord w = *slot;
        if ((cycle == IVORY_MEM_DATA_READ &&
             (w.q.data_type == DTP_ONE_Q_FORWARD ||
              w.q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER ||
              w.q.data_type == DTP_HEADER_FORWARD ||
              w.q.data_type == DTP_ELEMENT_FORWARD)) ||
            (cycle == IVORY_MEM_CDR_READ &&
             (w.q.data_type == DTP_HEADER_FORWARD ||
              w.q.data_type == DTP_ELEMENT_FORWARD))) {
            cur_vma = (uint32_t)w.q.pointer;
            addr_dtp = DTP_LOCATIVE;
            continue;
        }
        if (cycle == IVORY_MEM_DATA_READ && w.q.data_type == DTP_NULL) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma, 0U, false);
        }
        if (cpu && slot >= g_ram && slot < g_ram + TEST_RAM_WORDS &&
            !(cycle == IVORY_MEM_RAW_READ && vma == (uint32_t)cpu->pc.q.pointer)) {
            cpu->memory_data = w;
        }
        if (resolved_vma) {
            *resolved_vma = cur_vma;
        }
        *out = w;
        return IVORY_OK;
    }
    return IVORY_ERR_BUS_FAULT;
}

IvoryStatus ivory_mem_cycle_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                  IvoryMemCycle cycle, IvoryWord val, uint32_t *resolved_vma) {
    if (g_fault_write_enabled && vma == g_fault_write_vma) {
        return ivory_cpu_take_trap(cpu, g_fault_write_trap, vma, 0U, false);
    }
    IvoryWord *slot = lookup_test_mem(vma, addr_dtp);
    if (!slot) {
        return IVORY_ERR_BUS_FAULT;
    }
    if (cycle == IVORY_MEM_DATA_WRITE || cycle == IVORY_MEM_BIND_WRITE) {
        val.q.cdr_code = slot->q.cdr_code;
    }
    *slot = val;
    if (cpu && cpu->mem && cpu->mem->dcache &&
        slot >= g_ram && slot < g_ram + TEST_RAM_WORDS) {
        uint32_t pma = (uint32_t)(slot - g_ram);
        ivory_dcache_invalidate_ppn(cpu->mem->dcache, pma >> IVORY_PAGE_OFFSET_BITS);
    }
    if (resolved_vma) {
        *resolved_vma = vma;
    }
    return IVORY_OK;
}

/* Note: ivory_cpu_resolve_address, ivory_cpu_resolve_operand, ivory_isa_exec_stack,
 * and ivory_isa_exec_arith are linked from the real isa_stack.o and isa_arith.o. */

IvoryStatus ivory_isa_exec_lisp(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    (void)cpu;
    (void)instr;
    return IVORY_ERR_UNIMPLEMENTED_OPCODE;
}

/* ========================================================================== *
 * Test Cases                                                                 *
 * ========================================================================== */

static void test_cold_boot_and_internal_regs(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8007162));

    assert(cpu.pc.q.data_type == DTP_EVEN_PC);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8007162));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_FEP);
    assert(cpu.cr.bits.argument_size == 2U);
    assert(cpu.fp.q.pointer == UINT32_C(0xF8000100));
    assert(cpu.lp.q.pointer == UINT32_C(0xF8000102));
    assert(cpu.sp.q.pointer == UINT32_C(0xF8000101));
    assert(cpu.stack_cache_lower_bound == UINT32_C(0xF8000100));
    assert(cpu.scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000].q.pointer == UINT32_C(0xF8000900));
    assert(cpu.scratchpad[IVORY_REG_CONTROL_STACK_EXTRA_LIMIT - 01000].q.pointer == UINT32_C(0xF8000B00));
    assert(cpu.scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer == UINT32_C(0xF8000B00));
    assert(cpu.scratchpad[IVORY_REG_BINDING_STACK_LIMIT - 01000].q.pointer == UINT32_C(0xF8000EFF));
    assert(cpu.icache_ctrl == 1U);
    assert(cpu.prefetcher_ctrl == 0xFDU);
    assert(cpu.chip_revision == 4U);

    IvoryWord w;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_CHIP_REVISION, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 4U && w.q.cdr_code == IVORY_CDR_NEXT);

    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_CONSTANT_NIL, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_NIL && w.q.pointer == UINT32_C(0xF8041200));

    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_CONSTANT_T, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_SYMBOL && w.q.pointer == UINT32_C(0xF8041208));

    /* Fixnum scratchpad counters/lengths/masks must reset to (DTP_FIXNUM, 0) (#72) */
    static const uint16_t fixnum_regs[] = {
        IVORY_REG_EVENT_COUNT,
        IVORY_REG_PHT_MASK,
        IVORY_REG_COUNT_MAP_RELOADS,
        IVORY_REG_LIST_CACHE_LENGTH,
        IVORY_REG_STRUCTURE_CACHE_LENGTH,
        IVORY_REG_DYNAMIC_BINDING_CACHE_MASK,
        IVORY_REG_MAPPING_TABLE_LENGTH
    };
    for (size_t i = 0; i < sizeof(fixnum_regs) / sizeof(fixnum_regs[0]); i++) {
        assert(ivory_cpu_read_internal_reg(&cpu, fixnum_regs[i], &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0U && w.q.cdr_code == IVORY_CDR_NEXT);
    }

    /* BAR1 write & PHT_HASH_1 read */
    IvoryWord bar1_val = ivory_make_word(IVORY_CDR_NIL, DTP_LOCATIVE, UINT32_C(0x12345600));
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_BAR_1, bar1_val) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_BAR_1, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0x12345600) && w.q.cdr_code == IVORY_CDR_NEXT);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_PHT_HASH_1, &w) == IVORY_OK);
    assert(w.q.pointer == ivory_pht_hash(UINT32_C(0x12345600)));

    /* Rev 4 ADDRESS_MASK & MICROSECOND_CLOCK */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_ADDRESS_MASK,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x07FFFFFFU)) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ADDRESS_MASK, &w) == IVORY_OK);
    assert(w.q.pointer == 0x07FFFFFFU);

    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_MICROSECOND_CLOCK,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 4242U)) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_MICROSECOND_CLOCK, &w) == IVORY_OK);
    assert(w.q.pointer == 4242U);

    /* PREEMPT_REGISTER reflects software bits <1:0>, low-prio IRQ bit <2>, high-prio IRQ bit <3> */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_PREEMPT_REGISTER,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0FU)) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_PREEMPT_REGISTER, &w) == IVORY_OK);
    assert(w.q.pointer == 0x03U);
    g_stub_low_irq_asserted = true;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_PREEMPT_REGISTER, &w) == IVORY_OK);
    assert(w.q.pointer == (0x03U | 0x04U));
    g_stub_high_irq_asserted = true;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_PREEMPT_REGISTER, &w) == IVORY_OK);
    assert(w.q.pointer == (0x03U | 0x04U | 0x08U));
    g_stub_low_irq_asserted = false;
    g_stub_high_irq_asserted = false;
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_PREEMPT_REGISTER,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
}

static void test_stack_cache_spill_and_fill(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));

    /* Push 160 fixnums (> 128 stack cache window) to force spill into g_ram */
    for (uint32_t i = 0U; i < 160U; i++) {
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, i)) == IVORY_OK);
    }
    assert(cpu.stack_cache_lower_bound > UINT32_C(0xF8000100));

    /* Read an older word below lower_bound via ivory_cpu_read_stack */
    IvoryWord old_w;
    assert(ivory_cpu_read_stack(&cpu, UINT32_C(0xF8000102), &old_w) == IVORY_OK);
    assert(old_w.q.data_type == DTP_FIXNUM && old_w.q.pointer == 0U);

    /* Pop all 160 fixnums back (forcing refill from memory) */
    for (uint32_t i = 160U; i > 0U; i--) {
        IvoryWord popped;
        assert(ivory_cpu_pop(&cpu, &popped) == IVORY_OK);
        assert(popped.q.data_type == DTP_FIXNUM && popped.q.pointer == (i - 1U));
    }

    /* Stack-switch transition (istack.lisp:1534-1555):
     * Move overflow_limit 32 words away in <6:2>, move lower_bound to 0xF8004000
     * while SP is still at 0xF8000001, then push/pop a locative without spurious
     * spill or RAM fallback. */
    uint32_t safe_limit = (uint32_t)cpu.sp.q.pointer + 32U;
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_STACK_CACHE_OVERFLOW_LIMIT,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, safe_limit)) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_STACK_CACHE_LOWER_BOUND,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8004000))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8004000))) == IVORY_OK);
    assert(cpu.stack_cache_lower_bound == UINT32_C(0xF8004000));
    IvoryWord sw;
    assert(ivory_cpu_pop(&cpu, &sw) == IVORY_OK);
    assert(sw.q.data_type == DTP_LOCATIVE && sw.q.pointer == UINT32_C(0xF8004000));

    /* Regression (#53/#57): overflow_limit triggering with < quantum active words
     * must cap the spill to active cached words so lower_bound never exceeds new_sp. */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_STACK_CACHE_LOWER_BOUND,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000000))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_STACK_CACHE_OVERFLOW_LIMIT,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000020))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_FP,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000000))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_SP,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000000))) == IVORY_OK);
    for (uint32_t i = 0U; i < 32U; i++) {
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xBEEF0000) + i)) == IVORY_OK);
        assert(cpu.stack_cache_lower_bound <= (uint32_t)cpu.sp.q.pointer);
    }
    assert((uint32_t)cpu.sp.q.pointer == UINT32_C(0xF8000020));
    assert(cpu.stack_cache_lower_bound == UINT32_C(0xF8000020));
    for (uint32_t i = 32U; i > 0U; i--) {
        IvoryWord popped;
        assert(ivory_cpu_pop(&cpu, &popped) == IVORY_OK);
        assert(popped.q.data_type == DTP_FIXNUM && popped.q.pointer == UINT32_C(0xBEEF0000) + (i - 1U));
    }
}

static void test_sequencer_evcp_calls_and_closures(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));

    /* Place a LexicalClosure [env=77, fn=0xF8001020] at 0xF8002000 */
    g_ram[0x2000] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 77U);
    g_ram[0x2001] = ivory_make_word(IVORY_CDR_NEXT, DTP_COMPILED_FUNCTION, UINT32_C(0xF8001020));
    /* Place closure pointer in symbol function cell at 0xF8002010 + 2 */
    g_ram[0x2012] = ivory_make_word(IVORY_CDR_NEXT, DTP_LEXICAL_CLOSURE, UINT32_C(0xF8002000));

    /* Place an EVCP cell at 0xF8002020 -> 0xF8002021 (fixnum 10) */
    g_ram[0x2020] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, UINT32_C(0xF8002021));
    g_ram[0x2021] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U);

    /* Caller at 0xF8001000:
     *   0x1000: DTP_CALL_INDIRECT (0o52) -> 0xF8002012 (reads lexical closure)
     *   0x1001: DTP_EXTERNAL_VALUE_CELL_POINTER (0o04) -> 0xF8002020 (pushes 10)
     *   0x1002: packed CDR_JUMP: PUSH imm 5 | pad
     *   0x1003: packed CDR_JUMP: FINISH_CALL_N (n=2 -> imm8=3, disp=VALUE (1) => 0x103)
     *   0x1004: packed CDR_JUMP: HALT
     */
    g_ram[0x1000] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_INDIRECT, UINT32_C(0xF8002012));
    g_ram[0x1001] = ivory_make_word(IVORY_CDR_JUMP, DTP_EXTERNAL_VALUE_CELL_POINTER, UINT32_C(0xF8002020));
    g_ram[0x1002] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U), 0U);
    g_ram[0x1003] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 3U), 0U);
    g_ram[0x1004] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

    /* Callee at 0xF8001020: (env, arg0, arg1) -> FP|2 + FP|3 + FP|4 = 77 + 10 + 5 = 92
     *   0x1020: ENTRY_REST_NOT_ACCEPTED min=5 (3+2), max=5 (3+2) [since extra_arg env counts in arg_size]
     *   0x1021: PUSH FP|2  | ADD FP|3
     *   0x1022: ADD FP|4   | RETURN_SINGLE TOS (01000)
     */
    g_ram[0x1020] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 5U, 5U);
    g_ram[0x1021] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                              hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
    g_ram[0x1022] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 4U),
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS));

    IvoryStatus st = ivory_cpu_run(&cpu, 100U, 0U, false);
    assert(st == IVORY_HALTED);
    assert(cpu.halted);
    IvoryWord tos = ivory_cpu_tos(&cpu);
    assert(tos.q.data_type == DTP_FIXNUM && tos.q.pointer == 92U);
    assert(cpu.fp.q.pointer == UINT32_C(0xF8000100));
    assert(g_stub_merlin_calls == (cpu.instr_count / IVORY_INSTRS_PER_US));
    assert(g_stub_merlin_ticks == (cpu.instr_count / IVORY_INSTRS_PER_US));
    assert(cpu.microsecond_clock == 0U); /* merlin_tick owns clock when board is attached */

    /* Verify exact 4-instruction-per-us pacing with board attached (merlin_tick called only on 4th instr) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001040));
    for (uint32_t w = 0U; w < 4U; w++) {
        g_ram[0x1040U + w] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    for (uint64_t step = 1U; step <= 8U; step++) {
        uint64_t prev_ticks = g_stub_merlin_ticks;
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
        assert(g_stub_merlin_calls == (step / IVORY_INSTRS_PER_US));
        uint64_t delta = g_stub_merlin_ticks - prev_ticks;
        assert(delta == (((step % IVORY_INSTRS_PER_US) == 0U) ? 1U : 0U));
    }
    assert(g_stub_merlin_ticks == 2U);
    assert(g_stub_dma_service_calls == 0U);

    /* Verify fallback microsecond_clock without a board increments by 1 every 4 instructions */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001040));
    mem.board = NULL;
    for (uint32_t w = 0U; w < 4U; w++) {
        g_ram[0x1040U + w] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    for (uint64_t step = 1U; step <= 8U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
        assert(cpu.microsecond_clock == (uint32_t)(step / IVORY_INSTRS_PER_US));
    }
    assert(g_stub_merlin_calls == 0U);

    /*
     * Verify external_clock (CLOCK_MONOTONIC real-time mode), DMA pending fast path,
     * stack-local 1-page I-cache + map_epoch invalidation, and page-aligned IvoryCpu ABI:
     */
    _Static_assert(sizeof(IvoryCpu) == 4096U && (sizeof(IvoryCpu) % 4096U) == 0U,
                   "IvoryCpu ABI size must be 4096 bytes");
    _Static_assert((sizeof(((IvoryCpu *)0)->_reserved) / sizeof(uint64_t)) == 248U,
                   "IvoryCpu._reserved must remain 248 uint64_t slots");
    _Static_assert(sizeof(((IvoryCpu *)0)->external_clock) + sizeof(((IvoryCpu *)0)->_clk_pad) == 8U,
                   "external_clock + _clk_pad must occupy 8 bytes");
    _Static_assert(sizeof(IvoryFpaState) == 48U,
                   "IvoryFpaState must occupy 48 bytes (6 uint64_t slots)");

    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001040));
    for (uint32_t w = 0U; w < 16U; w++) {
        g_ram[0x1040U + w] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    cpu.external_clock = true;
    board.dma_service_pending = 0U;
    for (uint64_t step = 1U; step <= 16U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
    }
    /* Zero per-instruction merlin_tick or DMA service calls when external_clock && !dma_pending */
    assert(g_stub_merlin_calls == 0U);
    assert(g_stub_merlin_ticks == 0U);
    assert(g_stub_dma_service_calls == 0U);
    assert(cpu.microsecond_clock == 0U);

    /* When dma_service_pending != 0 in external_clock mode, merlin_service_dma runs without merlin_tick */
    board.dma_service_pending = 1U;
    for (uint64_t step = 1U; step <= 4U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
    }
    assert(g_stub_merlin_calls == 0U);
    assert(g_stub_dma_service_calls == 4U);
    board.dma_service_pending = 0U;

    /* Toggle external_clock off -> resumes 1U merlin_tick every 4 instructions */
    cpu.external_clock = false;
    for (uint64_t step = 1U; step <= 8U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
    }
    assert(g_stub_merlin_calls == 2U);
    assert(g_stub_merlin_ticks == 2U);
    assert(g_stub_dma_service_calls == 4U);

    /* With external_clock == false and dma_service_pending != 0: 3 DMA calls + 1 merlin_tick per 4 instrs */
    board.dma_service_pending = 1U;
    for (uint64_t step = 1U; step <= 4U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
    }
    assert(g_stub_merlin_calls == 3U);
    assert(g_stub_merlin_ticks == 3U);
    assert(g_stub_dma_service_calls == 7U);
    board.dma_service_pending = 0U;

    /* Verify external_clock == true with no board attached leaves microsecond_clock unchanged */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001040));
    mem.board = NULL;
    for (uint32_t w = 0U; w < 8U; w++) {
        g_ram[0x1040U + w] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    cpu.external_clock = true;
    for (uint64_t step = 1U; step <= 16U; step++) {
        assert(ivory_cpu_step(&cpu) == IVORY_OK);
    }
    assert(cpu.microsecond_clock == 0U);
    assert(g_stub_merlin_calls == 0U);

    /* Reset preserves external_clock flag */
    ivory_cpu_reset(&cpu, UINT32_C(0xF8001040));
    assert(cpu.external_clock == true);

    /* Verify stack-local 1-page I-cache in ivory_cpu_run(), page crossing, and map_epoch invalidation */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF80010FE));
    /* Two words on page 0x10 (0x10FE, 0x10FF) + two words on page 0x11 (0x1100, 0x1101):
     * 0x10FE: NO_OP | NO_OP (1st resolve)
     * 0x10FF: NO_OP | NO_OP (same page -> cache hit)
     * 0x1100: WRITE_INTERNAL_REGISTER(MAP_CACHE_CONTROL=0o026) | NO_OP (page cross -> 2nd resolve;
     *         write with bit 0 == 0 calls ivory_mem_invalidate_map_cache -> bumps map_epoch!)
     * 0x1101: NO_OP | NO_OP (same page, but map_epoch bumped -> 3rd resolve!)
     */
    g_ram[0x10FE] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    g_ram[0x10FF] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    g_ram[0x1100] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_MAP_CACHE_CONTROL),
                              hw_enc(OP_NO_OP, 0U, 0U));
    g_ram[0x1101] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    uint32_t epoch_before = mem.map_epoch;
    assert(ivory_cpu_run(&cpu, 8U, 0U, false) == IVORY_OK);
    assert(cpu.instr_count == 8U);
    assert(mem.map_epoch == epoch_before + 1U);
    assert(g_stub_icache_resolve_calls == 3U); /* page 0x10, page 0x11, then post-epoch-bump re-resolve */
}

static void test_traps_fep_and_double_fault(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001100));

    /* Trap mode starts in FEP (3); FEP vector defaults to 0xF8040A47 (0xF8040000 + 0o5107) */
    g_trap_mem[IVORY_TRAP_FEP_MODE] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001200));

    /* Put illegal fullword DTP_NULL at 0xF8001100 */
    g_ram[0x1100] = ivory_make_word(IVORY_CDR_JUMP, DTP_NULL, UINT32_C(0x1234));
    /* Trap handler at 0xF8001200 simply halts */
    g_ram[0x1200] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

    IvoryStatus st = ivory_cpu_step(&cpu);
    assert(st == IVORY_TRAP_TAKEN);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001200));
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    /* Error trap frame has 4 args: vector_idx, fault_pc, microstate, fault_vma */
    assert(cpu.cr.bits.argument_size == 6U);
    IvoryWord arg_ustate, arg_vma;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &arg_ustate) == IVORY_OK);
    assert(arg_ustate.q.data_type == DTP_FIXNUM &&
           arg_ustate.q.pointer == IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 5U, &arg_vma) == IVORY_OK);
    assert(arg_vma.q.data_type == DTP_LOCATIVE && arg_vma.q.pointer == UINT32_C(0xF8001100));

    /* Test mode escalation in normal mode (0 -> 2) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001100));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_IO, DTP_EVEN_PC, UINT32_C(0xF8001200));
    g_ram[0x1100] = ivory_make_word(IVORY_CDR_JUMP, DTP_HEADER_I, 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_IO);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &arg_ustate) == IVORY_OK);
    assert(arg_ustate.q.data_type == DTP_FIXNUM &&
           arg_ustate.q.pointer == IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR);

    /* Test double fault when trap vector entry is invalid (DTP_NULL) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001100));
    g_trap_mem[IVORY_TRAP_FEP_MODE] = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
    g_ram[0x1100] = ivory_make_word(IVORY_CDR_JUMP, DTP_NULL, 0U);
    st = ivory_cpu_step(&cpu);
    assert(st == IVORY_ERR_DOUBLE_FAULT);
    assert(cpu.halted);
}

static void test_sys_bar_mem_and_catch_bind(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001300));

    /* Test BAR1 write + read + p_ldb + p_dpb + store_conditional */
    IvoryWord bar1 = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003000));
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_BAR_1, bar1) == IVORY_OK);

    /* Write 0xAABBCCDD (CDR_NIL) via BLOCK_1_WRITE imm/stack */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0xAABBCCDD))) == IVORY_OK);
    IvoryHalfwordInstr hw;
    hw.raw = hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(g_ram[0x3000].q.pointer == UINT32_C(0xAABBCCDD));
    assert(g_ram[0x3000].q.cdr_code == IVORY_CDR_NIL);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003001));

    /* Reset BAR1 to 0xF8003000 and BLOCK_1_READ (RAW_READ=11, set_cdr_next=0, no_inc=1) */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_BAR_1, bar1) == IVORY_OK);
    uint16_t bread_imm = (uint16_t)((IVORY_MEM_RAW_READ << 6) | (1U << 2));
    hw.raw = hw_imm10(OP_BLOCK_1_READ, bread_imm);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    IvoryWord tos = ivory_cpu_tos(&cpu);
    assert(tos.q.pointer == UINT32_C(0xAABBCCDD) && tos.q.cdr_code == IVORY_CDR_NIL);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003000));

    /* P_LDB byte (size=8, pos=8 -> rot=(32-8)&31=24) from 0xF8003000 -> 0xCC */
    assert(ivory_cpu_push(&cpu, bar1) == IVORY_OK);
    hw.raw = hw_imm10(OP_P_LDB, (uint16_t)((7U << 5) | ((32U - 8U) & 31U)));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_tos(&cpu).q.pointer == 0xCCU);

    /* P_TAG_LDB byte (size=2, pos=6 -> rot=(32-6)&31=26) from 0xF8003000 -> CDR_NIL (1) */
    assert(ivory_cpu_push(&cpu, bar1) == IVORY_OK);
    hw.raw = hw_imm10(OP_P_TAG_LDB, (uint16_t)((1U << 5) | ((32U - 6U) & 31U)));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_tos(&cpu).q.pointer == (uint32_t)IVORY_CDR_NIL);

    /* STORE_CONDITIONAL success & failure */
    assert(ivory_cpu_push(&cpu, bar1) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xAABBCCDD))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x11223344U)) == IVORY_OK);
    hw.raw = hw_enc(OP_STORE_CONDITIONAL, IVORY_ADDR_SP, 0U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_SYMBOL);
    assert(g_ram[0x3000].q.pointer == 0x11223344U);
    assert(g_ram[0x3000].q.cdr_code == IVORY_CDR_NIL);

    /* BIND_LOCATIVE_TO_VALUE + UNBIND_N (signed 8-bit immediate: 42) */
    g_ram[0x3100] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 111U);
    IvoryWord cell_loc = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003100));
    assert(ivory_cpu_push(&cpu, cell_loc) == IVORY_OK);
    hw.raw = hw_enc(OP_BIND_LOCATIVE_TO_VALUE, IVORY_ADDR_IMMEDIATE, 42U);
    assert(ivory_isa_exec_call(&cpu, hw) == IVORY_OK);
    assert(g_ram[0x3100].q.pointer == 42U && g_ram[0x3100].q.cdr_code == IVORY_CDR_NIL);
    assert(cpu.cr.bits.cleanup_bindings == 1U);

    hw.raw = hw_enc(OP_UNBIND_N, IVORY_ADDR_IMMEDIATE, 1U);
    assert(ivory_isa_exec_call(&cpu, hw) == IVORY_OK);
    assert(g_ram[0x3100].q.pointer == 111U && g_ram[0x3100].q.cdr_code == IVORY_CDR_NIL);
    assert(cpu.cr.bits.cleanup_bindings == 0U);

    /* CATCH_OPEN + CATCH_CLOSE (catch mode) */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8041208))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001399))) == IVORY_OK);
    hw.raw = hw_imm10(OP_CATCH_OPEN, (1U << 6)); /* bit 0=0 -> catch, disp=1 */
    assert(ivory_isa_exec_call(&cpu, hw) == IVORY_OK);
    assert(cpu.cr.bits.cleanup_catch == 1U);
    hw.raw = hw_enc(OP_CATCH_CLOSE, IVORY_ADDR_FP, 0U);
    assert(ivory_isa_exec_call(&cpu, hw) == IVORY_OK);
    assert(cpu.cr.bits.cleanup_catch == 0U);
}

static void test_entry_rest_return_multi_and_block_ops(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001400));

    /* Test ENTRY_REST_ACCEPTED packaging excess spread args into &rest list
     * Caller at 0xF8001400 calls 0xF8001420 with 3 args; callee wants min=1, max=1, &rest.
     *   0x1400: CALL_COMPILED_EVEN 0xF8001420
     *   0x1401: PUSH imm 11 | PUSH imm 22
     *   0x1402: PUSH imm 33 | FINISH_CALL_N (n=3 -> imm8=4, disp=MULTIPLE(3) => 0x304)
     *   0x1403: TAKE_VALUES 2 | HALT
     */
    g_ram[0x1400] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001420));
    g_ram[0x1401] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 11U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 22U));
    g_ram[0x1402] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 33U),
                              hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 4U));
    g_ram[0x1403] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 2U),
                              hw_imm10(OP_HALT, 0U));

    /* Callee at 0xF8001420: min_biased=3 (1 req + 2), max_biased=3 (1 max + 2)
     * Entry vector has 1 element for &rest default (at 0x1421), body starts at 0x1422.
     *   0x1420: ENTRY_REST_ACCEPTED min=3, max=3
     *   0x1421: NO_OP | NO_OP (rest default slot, skipped when &rest pushed)
     *   0x1422: LOCATE_LOCALS | PUSH FP|2 (first arg = 11)
     *   0x1423: PUSH LP|0 (&rest list) | RETURN_MULTIPLE imm 2
     */
    g_ram[0x1420] = pack_entry(OP_ENTRY_REST_ACCEPTED, 3U, 3U);
    g_ram[0x1421] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_NO_OP, 0U), hw_imm10(OP_NO_OP, 0U));
    g_ram[0x1422] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_LOCATE_LOCALS, 0U),
                              hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U));
    g_ram[0x1423] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_LP, 0U),
                              hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_IMMEDIATE, 2U));

    IvoryStatus st = ivory_cpu_run(&cpu, 100U, 0U, false);
    assert(st == IVORY_HALTED);

    IvoryWord rest_w, arg0_w;
    assert(ivory_cpu_pop(&cpu, &rest_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &arg0_w) == IVORY_OK);
    assert(arg0_w.q.data_type == DTP_FIXNUM && arg0_w.q.pointer == 11U);
    assert(rest_w.q.data_type == DTP_LIST);

    /* Test BLOCK_2_READ_SHIFT, BLOCK_2_READ_ALU, BLOCK_2_READ_TEST, P_DPB, P_TAG_DPB, P_TAG */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x3200] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);
    g_ram[0x3201] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000042U);

    IvoryWord bar2 = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003200));
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_BAR_2, bar2) == IVORY_OK);
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.byte_r = 8U;
    cpu.alu_ctrl.bits.byte_s = 15U; /* top 16 bits from rotated word */
    cpu.extension_reg = 0x0000CAFEU;

    IvoryHalfwordInstr hw;
    hw.raw = hw_imm10(OP_BLOCK_2_READ_SHIFT, (uint16_t)((IVORY_MEM_RAW_READ << 6) | (1U << 4)));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    /* 0x12345678 << 8 = 0x34567812; top 16 = 0x3456, bottom 16 from latch = 0xCAFE */
    assert(ivory_cpu_tos(&cpu).q.pointer == 0x3456CAFEU);
    assert(cpu.extension_reg == 0x34567812U);

    /* BLOCK_2_READ_TEST EQ against 0x00000042 at 0xF8003201 */
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 0U;
    cpu.alu_ctrl.bits.condition = 010U; /* EQ */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001999))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000042U)) == IVORY_OK);
    hw.raw = hw_imm10(OP_BLOCK_2_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001999));

    /* Test Ivory Rev 4 async interrupt priority, trap_mode gating, PREEMPT_REQUEST, and !call_started */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_trap_mem[IVORY_TRAP_HIGH_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_IO, DTP_EVEN_PC, UINT32_C(0xF8001600));
    g_trap_mem[IVORY_TRAP_LOW_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001610));
    g_trap_mem[IVORY_TRAP_PREEMPT_REQUEST] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EMULATOR, DTP_EVEN_PC, UINT32_C(0xF8001620));
    g_trap_mem[IVORY_TRAP_TRACE] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001630));

    /* 1) Priority: HIGH_PRIO beats LOW_PRIO, PREEMPT_REQUEST, and TRACE in EMULATOR mode */
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    cpu.preempt_reg = 0x01U;
    cpu.cr.bits.trace_pending = 1U;
    g_stub_low_irq_asserted = true;
    g_stub_high_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_HIGH_PRIO_SEQ_BREAK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001600));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_IO);

    /* 2) HIGH_PRIO still fires in EXTRA_STACK (mode 1), escalating to IO (mode 2) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_trap_mem[IVORY_TRAP_HIGH_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_IO, DTP_EVEN_PC, UINT32_C(0xF8001600));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EXTRA_STACK;
    g_stub_high_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_HIGH_PRIO_SEQ_BREAK);
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_IO);

    /* 3) HIGH_PRIO is masked in IO (mode 2) and FEP (mode 3) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_IO;
    g_stub_high_irq_asserted = true;
    g_stub_low_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    cpu.preempt_reg = 0x01U;
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001501));

    /* 4) LOW_PRIO beats PREEMPT_REQUEST and TRACE in EMULATOR mode, escalating to EXTRA_STACK */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_trap_mem[IVORY_TRAP_LOW_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001610));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    cpu.preempt_reg = 0x01U;
    cpu.cr.bits.trace_pending = 1U;
    g_stub_low_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_LOW_PRIO_SEQ_BREAK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001610));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK);

    /* 5) LOW_PRIO and PREEMPT_REQUEST are masked in EXTRA_STACK (mode 1) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EXTRA_STACK;
    g_stub_low_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    cpu.preempt_reg = 0x01U;
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001501));

    /* 6) PREEMPT_REQUEST beats TRACE in EMULATOR mode */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_trap_mem[IVORY_TRAP_PREEMPT_REQUEST] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EMULATOR, DTP_EVEN_PC, UINT32_C(0xF8001620));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    cpu.preempt_reg = 0x01U;
    cpu.cr.bits.trace_pending = 1U;
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_PREEMPT_REQUEST);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001620));

    /* 7) call_started == 1 masks ALL async traps (HIGH, LOW, PREEMPT, TRACE) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    cpu.cr.bits.call_started = 1U;
    cpu.preempt_reg = 0x01U;
    cpu.cr.bits.trace_pending = 1U;
    g_stub_high_irq_asserted = true;
    g_stub_low_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001501));

    /* 8) Cached IRQ gate: irq_active_cached == 0 skips IRQ polling until refreshed */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    g_ram[0x1500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_ram[0x1501] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    g_trap_mem[IVORY_TRAP_HIGH_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_IO, DTP_EVEN_PC, UINT32_C(0xF8001600));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_stub_high_irq_asserted = true;
    board.irq_active_cached = 0U;
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001501));
    merlin_refresh_irq_cache(&board);
    assert(board.irq_active_cached != 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_HIGH_PRIO_SEQ_BREAK);
}

static void test_verifier_regressions(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /* 1. CDR 3 -> 2 -> 3 interleaved constant sequencing (I-Machine Spec p. 74) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001700));
    /* Word 0x1700 (cdr=0): Even A = PUSH imm 1, Odd B = PUSH imm 2 */
    g_ram[0x1700] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 1U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 2U));
    /* Word 0x1701 (cdr=3): Constant C = 3 */
    g_ram[0x1701] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 3U);
    /* Word 0x1702 (cdr=3): Even D = PUSH imm 4, Odd F = PUSH imm 6 */
    g_ram[0x1702] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 4U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 6U));
    /* Word 0x1703 (cdr=2): Constant E = 5 (PC-1 -> 0x1702 Odd!) */
    g_ram[0x1703] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 5U);
    /* Word 0x1704 (cdr=0): Even G = PUSH imm 7, Odd H = HALT */
    g_ram[0x1704] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 7U),
                              hw_imm10(OP_HALT, 0U));

    assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
    /* Verify exact execution order: 1, 2, 3, 4, 5, 6, 7 */
    for (uint32_t expected = 7U; expected >= 1U; expected--) {
        IvoryWord w;
        assert(ivory_cpu_pop(&cpu, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == expected);
    }

    /* 1b. CDR=1 (IVORY_SEQ_FENCE) traps with IVORY_TRAP_ERROR and I_STAGE_ERROR microstate */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001710));
    g_trap_mem[IVORY_TRAP_FEP_MODE] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001720));
    g_ram[0x1710] = pack_pair(IVORY_CDR_NIL, hw_imm10(OP_NO_OP, 0U), hw_imm10(OP_HALT, 0U));
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001720));
    IvoryWord fence_ustate;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &fence_ustate) == IVORY_OK);
    assert(fence_ustate.q.data_type == DTP_FIXNUM &&
           fence_ustate.q.pointer == IVORY_REV4_USTATE_I_STAGE_ERROR);

    /* 1c. Explicit JUMP to self (old_pc) must NOT auto-advance PC */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001730));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001730))) == IVORY_OK);
    g_ram[0x1730] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U),
                              hw_imm10(OP_HALT, 0U));
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001730));

    /* 2. Ephemeral oldspace half-bit & Zone 31 exclusion via BLOCK_1_READ_TEST */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001740));
    cpu.zone_oldspace = UINT32_C(0xFFFFFFFE); /* zones 1..31 set; bit 0 clear so ephemeral_oldspace controls zone 0 */
    cpu.ephemeral_oldspace = (1U << 3); /* level 3: half=1 is oldspace, half=0 is newspace */
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.condition = 026U; /* OP1-OLDSPACEP */
    /* Slot 0: Zone 31 pointer (must NEVER be oldspace despite zone_oldspace all-1s) */
    g_ram[0x3300] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8001000));
    /* Slot 1: Ephemeral level 3, half 0 (bit 26 = 0): NOT oldspace */
    g_ram[0x3301] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x00600123));
    /* Slot 2: Ephemeral level 3, half 1 (bit 26 = 1): IS oldspace! */
    g_ram[0x3302] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x04600123));

    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003300))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001799))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    IvoryHalfwordInstr hw;
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    /* Slot 0 (Zone 31): fail -> BAR1 advances to 0x3301, PC unchanged */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001740));
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003301));
    /* Slot 1 (Eph level 3, half 0): fail -> BAR1 advances to 0x3302, PC unchanged */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001740));
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003302));
    /* Slot 2 (Eph level 3, half 1): pass -> branches to 0xF8001799, BAR1 stays 0x3302 */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001799));
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003302));

    /* 3. RETURN_MULTIPLE sp-pop with active unwind-protect cleanup handler */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001800));
    /* Caller at 0xF8001800:
     *   0x1800: CALL_COMPILED_EVEN 0xF8001810
     *   0x1801: FINISH_CALL_N (n=0 -> imm8=1, disp=MULTIPLE(3) => 0x301) | HALT
     */
    g_ram[0x1800] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001810));
    g_ram[0x1801] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 1U),
                              hw_imm10(OP_HALT, 0U));
    /* Callee at 0xF8001810:
     *   0x1810: ENTRY_REST_NOT_ACCEPTED min=2, max=2
     *   0x1811: Constant cleanup PC = (DTP_EVEN_PC, 0xF8001820)
     *   0x1812: CATCH_OPEN unwind-protect (imm=1) | PUSH imm 41
     *   0x1813: PUSH imm 42 | PUSH imm 2 (count for sp-pop)
     *   0x1814: RETURN_MULTIPLE sp-pop | NO_OP
     * Cleanup handler at 0xF8001820:
     *   0x1820: JUMP sp-pop (pops ret_pc from TOS, resumes 0x1814!) | HALT
     */
    g_ram[0x1810] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
    g_ram[0x1811] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8001820));
    g_ram[0x1812] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_CATCH_OPEN, 1U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 41U));
    g_ram[0x1813] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 42U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 2U));
    g_ram[0x1814] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_SP, 0U),
                              0U);
    g_ram[0x1820] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U),
                              0U);

    assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
    IvoryWord cnt_w, v2_w, v1_w;
    assert(ivory_cpu_pop(&cpu, &cnt_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v2_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v1_w) == IVORY_OK);
    assert(cnt_w.q.data_type == DTP_FIXNUM && cnt_w.q.pointer == 2U);
    assert(v2_w.q.data_type == DTP_FIXNUM && v2_w.q.pointer == 42U);
    assert(v1_w.q.data_type == DTP_FIXNUM && v1_w.q.pointer == 41U);
    assert(cpu.cr.bits.cleanup_in_progress == 0U);

    /* 4. BLOCK_1_READ_ALU: OP1 = mem[BAR], OP2 = stack[ea], CDR preserved from stack[ea],
     * Genera BOOLE-* table & wrapping Byte DPB/LDB + rotate_latch */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001900));
    g_ram[0x3400] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00FF0F0FU);
    g_ram[0x3401] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00FF0F0FU);
    g_ram[0x3402] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);
    g_ram[0x3403] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000000U);
    g_ram[0x3404] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000000U);
    g_ram[0x3405] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);

    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003400))) == IVORY_OK);
    /* Push op2 = 0x0F0F00FF at FP+2 with non-default CDR_NORMAL to verify CDR preservation */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x0F0F00FFU)) == IVORY_OK);

    /* BOOLE-AND (1): mem(0x00FF0F0F) & stack(0x0F0F00FF) = 0x000F000F, CDR_NORMAL preserved */
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 0U;
    cpu.alu_ctrl.bits.function_bits = 1U;
    hw.raw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    IvoryWord alu_out;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0x000F000FU);
    assert(alu_out.q.cdr_code == IVORY_CDR_NORMAL);

    /* BOOLE-ANDC2 (4): op1 & (~op2) = mem(0x00FF0F0F) & (~stack(0x000F000F)) = 0x00F00F00 */
    cpu.alu_ctrl.bits.function_bits = 4U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0x00F00F00U);
    assert(alu_out.q.cdr_code == IVORY_CDR_NORMAL);

    /* Byte DPB with load_latch (fn_bits = 0x4): op2 = stack[FP+2] = 0xAABBCCDD loads extension_reg */
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                 ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xAABBCCDDU)) == IVORY_OK);
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 1U;
    cpu.alu_ctrl.bits.function_bits = 0x04U;
    cpu.alu_ctrl.bits.byte_r = 0U;
    cpu.alu_ctrl.bits.byte_s = 0U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.extension_reg == 0xAABBCCDDU);
    /* DPB(r=0, s=0): bit 0 of op1(0x12345678) replaced by bit 0 of op2(0xAABBCCDD -> 1) => 0x12345679 */
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0x12345679U);
    assert(alu_out.q.cdr_code == IVORY_CDR_NIL);

    /* %ROTATE-LATCH low 16 bits via DPB(r=16, s=15, bg=1=latch, no load -> fn_bits=0x1) with op2=0 */
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    cpu.alu_ctrl.bits.function_bits = 0x01U;
    cpu.alu_ctrl.bits.byte_r = 16U;
    cpu.alu_ctrl.bits.byte_s = 15U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0x0000CCDDU);

    /* %ROTATE-LATCH high 16 bits via LDB(r=0, s=15, bg=1=latch, no load -> fn_bits=0x9) with op2=0 */
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    cpu.alu_ctrl.bits.function_bits = 0x09U;
    cpu.alu_ctrl.bits.byte_r = 0U;
    cpu.alu_ctrl.bits.byte_s = 15U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0xAABB0000U);

    /* Wrapping BYTE DPB via BLOCK_1_READ_ALU: S=10, R=28 -> mask 0xF000007F, op1=0x12345678, op2=0x5A5 */
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                 ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x000005A5U)) == IVORY_OK);
    cpu.alu_ctrl.bits.function_bits = 0x00U; /* DPB, bg=op1 */
    cpu.alu_ctrl.bits.byte_r = 28U;
    cpu.alu_ctrl.bits.byte_s = 10U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &alu_out) == IVORY_OK);
    assert(alu_out.q.pointer == 0x5234565AU);
    assert(alu_out.q.cdr_code == IVORY_CDR_NORMAL);

    /* 5. MEMORY_READ_ADDRESS with write cycle types (BIND_WRITE=3 / DATA_WRITE=1, rom.dump 0xF8002F6E) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001920));
    /* Cell 0x3500: DTP_NULL (must NOT trap on BIND_WRITE) */
    g_ram[0x3500] = ivory_make_word(IVORY_CDR_NIL, DTP_NULL, UINT32_C(0xF8003500));
    /* Cell 0x3501: DTP_ONE_Q_FORWARD -> 0x3502 (EVCP -> 0x3503) */
    g_ram[0x3501] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, UINT32_C(0xF8003502));
    g_ram[0x3502] = ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, UINT32_C(0xF8003503));
    g_ram[0x3503] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 99U);

    /* BIND_WRITE (3) + set_cdr_next (1<<4) = 0x0D0 on DTP_NULL cell */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003500))) == IVORY_OK);
    hw.raw = hw_imm10(OP_MEMORY_READ_ADDRESS, 0x0D0U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    IvoryWord mra_out;
    assert(ivory_cpu_pop(&cpu, &mra_out) == IVORY_OK);
    assert(mra_out.q.data_type == DTP_LOCATIVE && mra_out.q.pointer == UINT32_C(0xF8003500));
    assert(mra_out.q.cdr_code == IVORY_CDR_NEXT);

    /* BIND_WRITE (0x0D0) follows 1FWD (0x3501 -> 0x3502) and stops at EVCP */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003501))) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &mra_out) == IVORY_OK);
    assert(mra_out.q.data_type == DTP_LOCATIVE && mra_out.q.pointer == UINT32_C(0xF8003502));

    /* DATA_WRITE (1<<6 | 1<<4 = 0x050) follows both 1FWD and EVCP (0x3501 -> 0x3503) */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003501))) == IVORY_OK);
    hw.raw = hw_imm10(OP_MEMORY_READ_ADDRESS, (uint16_t)((IVORY_MEM_DATA_WRITE << 6) | (1U << 4)));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &mra_out) == IVORY_OK);
    assert(mra_out.q.data_type == DTP_LOCATIVE && mra_out.q.pointer == UINT32_C(0xF8003503));

    /* 6. ENTRY-REST-NOT-ACCEPTED with FINISH_CALL_N_APPLY pulling args (rom.dump 0xF8003750) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001A00));
    /* Build 2-element CDR-coded list (30 40) at 0xF8003600..0xF8003601 */
    g_ram[0x3600] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 30U);
    g_ram[0x3601] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 40U);
    /* Caller at 0xF8001A00: calls 0xF8001A20 with 2 spread args (10, 20) + apply list (30 40)
     * n_args = 3 (including apply list) -> imm8 = 4, disp = VALUE (1) => 0x104
     */
    g_ram[0x1A00] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001A20));
    g_ram[0x1A01] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 20U));
    g_ram[0x1A02] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, UINT32_C(0xF8003600));
    g_ram[0x1A03] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N_APPLY, (1U << 8) | 4U),
                              hw_imm10(OP_HALT, 0U));
    /* Callee at 0xF8001A20: ENTRY-REST-NOT-ACCEPTED min=6 (4+2), max=6 (4+2)
     * Must enter at 0xF8001A21 (NOT 0xF8001A22!) and sum FP|2 + FP|3 + FP|4 + FP|5 = 100.
     */
    g_ram[0x1A20] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 6U, 6U);
    g_ram[0x1A21] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                              hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
    g_ram[0x1A22] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 4U),
                              hw_enc(OP_ADD, IVORY_ADDR_FP, 5U));
    g_ram[0x1A23] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

    assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
    IvoryWord sum_w;
    assert(ivory_cpu_pop(&cpu, &sum_w) == IVORY_OK);
    assert(sum_w.q.data_type == DTP_FIXNUM && sum_w.q.pointer == 100U);

    /* 7. Post-trap extra_args inside trap frame + pre-trap macro_sp restore (#64/#66) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001B00));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    /* Install post-trap handler for OP_SETUP_1D_ARRAY (0o4003) */
    IvoryTrapVector setup_trap = (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_SETUP_1D_ARRAY);
    g_trap_mem[setup_trap] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001B80));
    /* Caller stack sentinel below trap frame */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x1111))) == IVORY_OK);
    uint32_t pre_trap_sp = (uint32_t)cpu.sp.q.pointer;
    cpu.macro_sp = cpu.sp;
    cpu.current_instruction = pack_pair(IVORY_CDR_NEXT,
                                        hw_enc(OP_SETUP_1D_ARRAY, IVORY_ADDR_FP, 2U),
                                        hw_imm10(OP_HALT, 0U));
    IvoryWord post_args[2] = {
        ivory_make_word(IVORY_CDR_NIL, DTP_ARRAY, UINT32_C(0xF8004000)),
        ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 77U)
    };
    assert(ivory_cpu_take_trap_args(&cpu, setup_trap, UINT32_C(0xF8001B00), 0U, true, post_args, 2U)
           == IVORY_TRAP_TAKEN);
    /* Trap frame starts immediately above caller's sentinel */
    assert((uint32_t)cpu.fp.q.pointer == pre_trap_sp + 1U);
    assert(cpu.cr.bits.argument_size == 6U); /* 4 + 2 extra_args */
    assert((uint32_t)cpu.lp.q.pointer == (uint32_t)cpu.fp.q.pointer + 6U);
    assert((uint32_t)cpu.sp.q.pointer == (uint32_t)cpu.fp.q.pointer + 5U);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001B80));
    /* Post-trap return continuation is advanced next PC (ODD:0xF8001B00), while FP|3 is fault PC */
    assert(cpu.continuation.q.data_type == DTP_ODD_PC && cpu.continuation.q.pointer == UINT32_C(0xF8001B00));
    IvoryWord tf_idx, tf_pc, tf_a0, tf_a1, sentinel;
    assert(ivory_cpu_read_stack(&cpu, pre_trap_sp, &sentinel) == IVORY_OK);
    assert(sentinel.q.data_type == DTP_FIXNUM && sentinel.q.pointer == UINT32_C(0x1111));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &tf_idx) == IVORY_OK);
    assert(tf_idx.q.data_type == DTP_FIXNUM && tf_idx.q.pointer == (uint32_t)setup_trap);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 3U, &tf_pc) == IVORY_OK);
    assert(tf_pc.q.data_type == DTP_EVEN_PC && tf_pc.q.pointer == UINT32_C(0xF8001B00));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &tf_a0) == IVORY_OK);
    assert(tf_a0.q.data_type == DTP_ARRAY && tf_a0.q.pointer == UINT32_C(0xF8004000) &&
           tf_a0.q.cdr_code == IVORY_CDR_NEXT);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 5U, &tf_a1) == IVORY_OK);
    assert(tf_a1.q.data_type == DTP_FIXNUM && tf_a1.q.pointer == 77U &&
           tf_a1.q.cdr_code == IVORY_CDR_NEXT);

    /* Pre-trap restores SP = macro_sp (undoing partial pops) and preserves unadvanced fault PC */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001C00));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_IO, DTP_EVEN_PC, UINT32_C(0xF8001C80));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xAAAA))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xBBBB))) == IVORY_OK);
    uint32_t start_sp = (uint32_t)cpu.sp.q.pointer;
    cpu.macro_sp = cpu.sp;
    /* Simulate partial pop before pre-trap */
    IvoryWord partial_pop;
    assert(ivory_cpu_pop(&cpu, &partial_pop) == IVORY_OK);
    assert((uint32_t)cpu.sp.q.pointer == start_sp - 1U);
    assert(ivory_cpu_take_trap_args(&cpu, IVORY_TRAP_ERROR, UINT32_C(0xF8001C00), 123U, false, NULL, 0U)
           == IVORY_TRAP_TAKEN);
    /* SP was restored to start_sp before pushing trap frame, preserving 0xBBBB below new_fp */
    assert((uint32_t)cpu.fp.q.pointer == start_sp + 1U);
    assert(cpu.cr.bits.argument_size == 6U); /* header(2) + idx + pc + microstate + fault_vma */
    assert(cpu.continuation.q.data_type == DTP_EVEN_PC && cpu.continuation.q.pointer == UINT32_C(0xF8001C00));
    IvoryWord kept_top, tf_ms, tf_vma;
    assert(ivory_cpu_read_stack(&cpu, start_sp, &kept_top) == IVORY_OK);
    assert(kept_top.q.data_type == DTP_FIXNUM && kept_top.q.pointer == UINT32_C(0xBBBB));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &tf_ms) == IVORY_OK);
    assert(tf_ms.q.data_type == DTP_FIXNUM && tf_ms.q.pointer == 123U);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 5U, &tf_vma) == IVORY_OK);
    assert(tf_vma.q.data_type == DTP_LOCATIVE && tf_vma.q.pointer == UINT32_C(0xF8001C00));

    /* 8. RETURN_SINGLE(TOS) tail-returning (IVORY_DISP_RETURN) through UNWIND-PROTECT (#125/#126) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001D00));
    uint32_t outer_sp_before = (uint32_t)cpu.sp.q.pointer;
    /* Outer caller at 0x1D00 calls mid at 0x1D10 with disp=VALUE */
    g_ram[0x1D00] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001D10));
    g_ram[0x1D01] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 1U),
                              hw_imm10(OP_HALT, 0U));
    /* Mid at 0x1D10 installs UNWIND-PROTECT (cleanup at 0x1D30), pushes stale local 99,
     * then tail-calls leaf at 0x1D20 with disp=RETURN (2) */
    g_ram[0x1D10] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
    g_ram[0x1D11] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8001D30));
    g_ram[0x1D12] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_CATCH_OPEN, 1U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U));
    g_ram[0x1D13] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001D20));
    g_ram[0x1D14] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 1U),
                              hw_imm10(OP_HALT, 0U));
    /* Leaf at 0x1D20 pushes (DTP_SYMBOL, 0xFC00004A) and executes RETURN_SINGLE(IVORY_REG_TOS) */
    g_ram[0x1D20] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
    g_ram[0x1D21] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, UINT32_C(0xFC00004A));
    g_ram[0x1D22] = pack_pair(IVORY_CDR_JUMP,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              0U);
    /* Cleanup at 0x1D30 pops ret_pc (0x1D22) and resumes RETURN_SINGLE(IVORY_REG_TOS) */
    g_ram[0x1D30] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U),
                              0U);

    assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
    assert((uint32_t)cpu.sp.q.pointer == outer_sp_before + 1U);
    assert(cpu.cr.bits.cleanup_in_progress == 0U);
    IvoryWord tail_ret;
    assert(ivory_cpu_pop(&cpu, &tail_ret) == IVORY_OK);
    assert(tail_ret.q.data_type == DTP_SYMBOL && tail_ret.q.pointer == UINT32_C(0xFC00004A));

    /* Also verify RETURN_SINGLE(TOS) tail-returning through a frame WITHOUT cleanup (no SP leak) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001D40));
    outer_sp_before = (uint32_t)cpu.sp.q.pointer;
    g_ram[0x1D40] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001D50));
    g_ram[0x1D41] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 1U),
                              hw_imm10(OP_HALT, 0U));
    g_ram[0x1D50] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
    g_ram[0x1D51] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001D60));
    g_ram[0x1D52] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 1U),
                              hw_imm10(OP_HALT, 0U));
    g_ram[0x1D60] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
    g_ram[0x1D61] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, UINT32_C(0xFC0000CB));
    g_ram[0x1D62] = pack_pair(IVORY_CDR_JUMP,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              0U);

    assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
    assert((uint32_t)cpu.sp.q.pointer == outer_sp_before + 1U);
    assert(ivory_cpu_pop(&cpu, &tail_ret) == IVORY_OK);
    assert(tail_ret.q.data_type == DTP_SYMBOL && tail_ret.q.pointer == UINT32_C(0xFC0000CB));

    /* 9. Wave 9: OP_HALT/OP_HACK post-trap vs uninitialized halt, RESET NMI, INIT, clock unification */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001E00));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    /* Install 0o4057 (OP_HALT) post-trap handler with CDR=3 (FEP mode) at 0xF8001E20 */
    IvoryTrapVector halt_trap = (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_HALT);
    g_trap_mem[halt_trap] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001E20));
    /* Caller at 0x1E00: Even=OP_HALT, Odd=PUSH imm 77; 0x1E01: Even=NO_OP */
    g_ram[0x1E00] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_HALT, 0U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 77U));
    g_ram[0x1E01] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_NO_OP, 0U), 0U);
    /* Handler at 0x1E20: RETURN_KLUDGE imm 0 -> resumes at ODD:0xF8001E00 (right after OP_HALT!) */
    g_ram[0x1E20] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0U),
                              0U);

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(!cpu.halted);
    assert(cpu.last_trap == halt_trap);
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_FEP);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001E20));
    assert(cpu.continuation.q.data_type == DTP_ODD_PC && cpu.continuation.q.pointer == UINT32_C(0xF8001E00));
    /* Execute RETURN_KLUDGE 0 -> resumes at ODD:0xF8001E00 in EMULATOR mode */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR);
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8001E00));
    /* Execute PUSH imm 77 right after OP_HALT */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    IvoryWord post_halt_val;
    assert(ivory_cpu_pop(&cpu, &post_halt_val) == IVORY_OK);
    assert(post_halt_val.q.data_type == DTP_FIXNUM && post_halt_val.q.pointer == 77U);

    /* OP_HALT with uninitialized 0o4057 (DTP_NULL) falls back to halting cleanly */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001E00));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x1E00] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
    assert(cpu.halted);

    /* ivory_cpu_assert_reset_pin with uninitialized 0o5101 stays halted cleanly */
    assert(ivory_cpu_assert_reset_pin(&cpu) == IVORY_HALTED);
    assert(cpu.halted);

    /* ivory_cpu_assert_reset_pin wakes halted CPU: TM_FEP routes via fep_mode_trap_vector_address; TM_EMULATOR via 0o5101 */
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_FEP;
    cpu.scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)IVORY_TRAP_FEP_MODE);
    g_trap_mem[IVORY_TRAP_FEP_MODE] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001E90));
    g_trap_mem[IVORY_TRAP_RESET] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001E40));
    uint32_t pre_nmi_pc = (uint32_t)cpu.pc.q.pointer;
    assert(ivory_cpu_assert_reset_pin(&cpu) == IVORY_TRAP_TAKEN);
    assert(!cpu.halted);
    assert(cpu.last_trap == IVORY_TRAP_RESET);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001E90));
    assert(cpu.continuation.q.pointer == pre_nmi_pc);

    /* From TM_EMULATOR, ivory_cpu_assert_reset_pin wakes halted CPU directly to 0o5101 */
    cpu.halted = true;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001E00));
    assert(ivory_cpu_assert_reset_pin(&cpu) == IVORY_TRAP_TAKEN);
    assert(!cpu.halted);
    assert(cpu.last_trap == IVORY_TRAP_RESET);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001E40));

    /* ivory_cpu_assert_init resets PC to EVEN:0xFFFE0040, trap_mode=3, clears halted, preserves RAM */
    g_ram[0x3777] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xDEADBEEF));
    cpu.halted = true;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    uint32_t inv_before = g_stub_map_cache_invalidations;
    assert(ivory_cpu_assert_init(&cpu) == IVORY_OK);
    assert(!cpu.halted);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xFFFE0040));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_FEP);
    assert(g_stub_map_cache_invalidations == inv_before + 1U);
    assert(g_ram[0x3777].q.pointer == UINT32_C(0xDEADBEEF));

    /* Microsecond clock unification: internal reg #o047 <-> coprocessor reg #o1002 */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_MICROSECOND_CLOCK,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x13579BDF))) == IVORY_OK);
    hw.raw = hw_imm10(OP_COPROCESSOR_READ, 01002U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    IvoryWord clk_w;
    assert(ivory_cpu_pop(&cpu, &clk_w) == IVORY_OK);
    assert(clk_w.q.data_type == DTP_FIXNUM && clk_w.q.pointer == UINT32_C(0x13579BDF));

    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x2468ACE0))) == IVORY_OK);
    hw.raw = hw_imm10(OP_COPROCESSOR_WRITE, 01002U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_MICROSECOND_CLOCK, &clk_w) == IVORY_OK);
    assert(clk_w.q.data_type == DTP_FIXNUM && clk_w.q.pointer == UINT32_C(0x2468ACE0));

    /* 10. %REGISTER-UCODE-ROM-CONTENTS (#o035) Rev 4A checksum & %REGISTER-LOOP-COUNTER (#o036) (#295) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001F00));
    /* Loop counter R/W */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_LOOP_COUNTER,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x5A5A5A5A))) == IVORY_OK);
    IvoryWord lc_w;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_LOOP_COUNTER, &lc_w) == IVORY_OK);
    assert(lc_w.q.data_type == DTP_FIXNUM && lc_w.q.pointer == UINT32_C(0x5A5A5A5A));

    /* Re-writing #o035 resets ucode_rom_word_idx back to 0 */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    IvoryWord r0, r1, r0_again;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS, &r0) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS, &r1) == IVORY_OK);
    assert(cpu.ucode_rom_word_idx == 2U);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(cpu.ucode_rom_word_idx == 0U);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS, &r0_again) == IVORY_OK);
    assert(r0_again.q.pointer == r0.q.pointer);

    /* Exact SI:READ-MICROCODE-ROM-CHECKSUM accumulation across addresses 0..2047 (wired.lisp:862-923) */
    uint32_t sum[6] = {0U, 0U, 0U, 0U, 0U, 0U};
    uint32_t carry[6] = {0U, 0U, 0U, 0U, 0U, 0U};
    for (uint32_t addr = 0U; addr < 2048U; addr++) {
        assert(ivory_cpu_write_internal_reg(
                   &cpu, IVORY_REG_UCODE_ROM_CONTENTS,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, addr)) == IVORY_OK);
        for (uint32_t k = 0U; k < 6U; k++) {
            IvoryWord raw_slice;
            assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_UCODE_ROM_CONTENTS, &raw_slice) == IVORY_OK);
            assert(raw_slice.q.data_type == DTP_FIXNUM);
            uint32_t w = (uint32_t)raw_slice.q.pointer ^ UINT32_C(0xFFFFFFFF);
            uint64_t acc = (uint64_t)w + (uint64_t)sum[k] + (uint64_t)carry[k];
            sum[k] = (uint32_t)acc;
            carry[k] = (uint32_t)(acc >> 32);
        }
    }
    /* Final carry-fold (wired.lisp:878-893) */
    for (uint32_t k = 1U; k < 6U; k++) {
        uint32_t c_in = sum[k - 1U];
        uint32_t carry_in = carry[k] + carry[k - 1U];
        uint64_t acc = (uint64_t)sum[k] + (uint64_t)c_in + (uint64_t)carry_in;
        sum[k] = (uint32_t)acc;
        carry[k] = (uint32_t)(acc >> 32);
    }
    uint32_t checksum1 = sum[0] + carry[0];
    uint32_t checksum6 = sum[5] + carry[5];
    assert(checksum1 == 007200027U); /* %IVORY-REVISION-4A */
    assert(checksum6 == 40959U);

    /* 11. IVORY_TRAP_PULL_APPLY_ARGS (#o5102) pops apply_arg, preserves tag, RETURN_KLUDGE restores (#308) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001F20));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_PULL_APPLY_ARGS] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001F40));
    /* Caller frame has spread arg 0x1111 at FP+2 and non-DTP_LIST apply tail (DTP_LIST_INSTANCE, 0xF8004444) at FP+3 */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x1111))) == IVORY_OK);
    uint32_t spread_slot = (uint32_t)cpu.sp.q.pointer;
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NIL, DTP_LIST_INSTANCE, UINT32_C(0xF8004444))) == IVORY_OK);
    uint32_t apply_slot = (uint32_t)cpu.sp.q.pointer;
    cpu.macro_sp = cpu.sp;
    /* Trap handler at 0xF8001F40 pushes 2 pulled args (22, 33) and executes RETURN_KLUDGE imm 2 */
    g_ram[0x1F40] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 22U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 33U));
    g_ram[0x1F41] = pack_pair(IVORY_CDR_JUMP,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 2U),
                              0U);

    assert(ivory_cpu_take_trap(&cpu, IVORY_TRAP_PULL_APPLY_ARGS, 0U, 2U, false) == IVORY_TRAP_TAKEN);
    /* apply_arg was popped off caller stack BEFORE trap frame header was pushed, so new_fp == apply_slot */
    assert((uint32_t)cpu.fp.q.pointer == apply_slot);
    assert(cpu.cr.bits.argument_size == 6U); /* header(2) + idx + pc + to_pull + apply_arg */
    assert(cpu.last_fault_vma == UINT32_C(0xF8004444));
    IvoryWord pa_spread, pa_count, pa_tail;
    assert(ivory_cpu_read_stack(&cpu, spread_slot, &pa_spread) == IVORY_OK);
    assert(pa_spread.q.data_type == DTP_FIXNUM && pa_spread.q.pointer == UINT32_C(0x1111));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &pa_count) == IVORY_OK);
    assert(pa_count.q.data_type == DTP_FIXNUM && pa_count.q.pointer == 2U);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 5U, &pa_tail) == IVORY_OK);
    assert(pa_tail.q.data_type == DTP_LIST_INSTANCE &&
           pa_tail.q.pointer == UINT32_C(0xF8004444) &&
           pa_tail.q.cdr_code == IVORY_CDR_NEXT);

    /* Run handler (PUSH 22, PUSH 33, RETURN_KLUDGE 2) -> lands 22 at apply_slot and 33 at apply_slot+1 */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001F20));
    assert((uint32_t)cpu.sp.q.pointer == apply_slot + 1U);
    IvoryWord rk0, rk1, rk2;
    assert(ivory_cpu_read_stack(&cpu, spread_slot, &rk0) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, apply_slot, &rk1) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, apply_slot + 1U, &rk2) == IVORY_OK);
    assert(rk0.q.data_type == DTP_FIXNUM && rk0.q.pointer == UINT32_C(0x1111));
    assert(rk1.q.data_type == DTP_FIXNUM && rk1.q.pointer == 22U);
    assert(rk2.q.data_type == DTP_FIXNUM && rk2.q.pointer == 33U);

    /* 12. Stack-cache range_ov safety net when SP is placed past OV with <6:2> != OV<6:2> (#308) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001F80));
    /* Seed lower stack slots 0xF8000000..0xF8000077 in stack cache, set SP = 0xF8000077 (active=119),
     * and set OV = 0xF8000070 so new_sp=0xF8000078 (active=120) has (new_sp & 0x7C)=0x78 != 0x70. */
    cpu.stack_cache_lower_bound = UINT32_C(0xF8000000);
    cpu.stack_cache_overflow_limit = UINT32_C(0xF8000070);
    for (uint32_t i = 0U; i < 120U; i++) {
        cpu.stack_cache[i] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xCAFE0000) + i);
    }
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000077));
    for (uint32_t j = 0U; j < 10U; j++) {
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFACE0000) + j)) == IVORY_OK);
        uint32_t cur_span = (uint32_t)((uint32_t)cpu.sp.q.pointer - cpu.stack_cache_lower_bound);
        assert(cur_span < 112U);
        assert(cpu.stack_cache_overflow_limit == cpu.stack_cache_lower_bound + 112U);
    }
    /* Verify lower spilled slots 0x00..0x3F landed intact in g_ram and were never clobbered */
    for (uint32_t i = 0U; i < 64U; i++) {
        IvoryWord spilled_w;
        assert(ivory_cpu_read_stack(&cpu, UINT32_C(0xF8000000) + i, &spilled_w) == IVORY_OK);
        assert(spilled_w.q.data_type == DTP_FIXNUM && spilled_w.q.pointer == UINT32_C(0xCAFE0000) + i);
    }
    /* Verify all 10 pushed values pop back cleanly */
    for (uint32_t j = 10U; j > 0U; j--) {
        IvoryWord pv;
        assert(ivory_cpu_pop(&cpu, &pv) == IVORY_OK);
        assert(pv.q.data_type == DTP_FIXNUM && pv.q.pointer == UINT32_C(0xFACE0000) + (j - 1U));
    }

    /* 13. %clear-map-cache on IVORY_REG_MAP_CACHE_CONTROL (#o026) & DTP_GC_FORWARD non-pointer (#317) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001FA0));
    uint32_t mc_inv = g_stub_map_cache_invalidations;
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_MAP_CACHE_CONTROL,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    assert(g_stub_map_cache_invalidations == mc_inv);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_MAP_CACHE_CONTROL,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(g_stub_map_cache_invalidations == mc_inv + 1U);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_MAP_CACHE_CONTROL,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    assert(g_stub_map_cache_invalidations == mc_inv + 1U);

    /* DTP_GC_FORWARD pointing into Zone 0 oldspace must NOT test true for EPHEMERALP or OP1-OLDSPACEP */
    cpu.ephemeral_oldspace = UINT32_C(0xFFFFFFFF); /* half=1 levels are oldspace -> 0x04000010 is oldspace */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, UINT32_C(0x04000010))) == IVORY_OK);
    hw.raw = hw_enc(OP_EPHEMERALP, IVORY_ADDR_SP, 0U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    IvoryWord eph_res;
    assert(ivory_cpu_pop(&cpu, &eph_res) == IVORY_OK);
    assert(eph_res.q.data_type == DTP_NIL);

    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0x04000010))) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &eph_res) == IVORY_OK);
    assert(eph_res.q.data_type == DTP_SYMBOL);

    /* BLOCK_1_READ_TEST with OP1-OLDSPACEP (condition 026): false for DTP_GC_FORWARD, true for DTP_LOCATIVE */
    g_ram[0x3900] = ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, UINT32_C(0x04000010));
    g_ram[0x3901] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0x04000010));
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_BAR_1,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003900))) == IVORY_OK);
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.condition = 026U; /* OP1-OLDSPACEP */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001FC0))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001FA0)); /* did NOT branch for DTP_GC_FORWARD */

    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001FC0)); /* DID branch for DTP_LOCATIVE in oldspace */

    /* 14. Table 11 BAR0..3 (loc/pa) and FP/LP/SP/MACRO-SP (loc) tag coercion (#346) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001FE0));
    static const uint16_t bar_regs[4] = {
        IVORY_REG_BAR_0, IVORY_REG_BAR_1, IVORY_REG_BAR_2, IVORY_REG_BAR_3
    };
    for (uint32_t b = 0U; b < 4U; b++) {
        uint32_t addr = UINT32_C(0x04010000) + (b << 8);
        /* DTP_FIXNUM -> coerced to DTP_LOCATIVE + CDR_NEXT */
        assert(ivory_cpu_write_internal_reg(&cpu, bar_regs[b],
                                            ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, addr)) == IVORY_OK);
        assert(cpu.bar[b].q.data_type == DTP_LOCATIVE &&
               cpu.bar[b].q.cdr_code == IVORY_CDR_NEXT &&
               cpu.bar[b].q.pointer == addr);
        IvoryWord br;
        assert(ivory_cpu_read_internal_reg(&cpu, bar_regs[b], &br) == IVORY_OK);
        assert(br.q.data_type == DTP_LOCATIVE && br.q.cdr_code == IVORY_CDR_NEXT && br.q.pointer == addr);

        /* DTP_PHYSICAL_ADDRESS -> preserved as DTP_PHYSICAL_ADDRESS + CDR_NEXT */
        uint32_t pa = UINT32_C(0x4402C000) + b;
        assert(ivory_cpu_write_internal_reg(&cpu, bar_regs[b],
                                            ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, pa)) == IVORY_OK);
        assert(cpu.bar[b].q.data_type == DTP_PHYSICAL_ADDRESS &&
               cpu.bar[b].q.cdr_code == IVORY_CDR_NEXT &&
               cpu.bar[b].q.pointer == pa);
        assert(ivory_cpu_read_internal_reg(&cpu, bar_regs[b], &br) == IVORY_OK);
        assert(br.q.data_type == DTP_PHYSICAL_ADDRESS && br.q.cdr_code == IVORY_CDR_NEXT && br.q.pointer == pa);
    }

    /* FP / LP / SP / MACRO-SP coerce to DTP_LOCATIVE + CDR_NEXT */
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_FP,
                                        ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0xF8000010))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_LP,
                                        ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0xF8000014))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_SP,
                                        ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0xF8000018))) == IVORY_OK);
    cpu.macro_sp = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, UINT32_C(0xF8000016));
    assert(cpu.fp.q.data_type == DTP_LOCATIVE && cpu.fp.q.pointer == UINT32_C(0xF8000010));
    assert(cpu.lp.q.data_type == DTP_LOCATIVE && cpu.lp.q.pointer == UINT32_C(0xF8000014));
    assert(cpu.sp.q.data_type == DTP_LOCATIVE && cpu.sp.q.pointer == UINT32_C(0xF8000018));
    IvoryWord sr;
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_FP, &sr) == IVORY_OK);
    assert(sr.q.data_type == DTP_LOCATIVE && sr.q.cdr_code == IVORY_CDR_NEXT && sr.q.pointer == UINT32_C(0xF8000010));
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_LP, &sr) == IVORY_OK);
    assert(sr.q.data_type == DTP_LOCATIVE && sr.q.cdr_code == IVORY_CDR_NEXT && sr.q.pointer == UINT32_C(0xF8000014));
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_SP, &sr) == IVORY_OK);
    assert(sr.q.data_type == DTP_LOCATIVE && sr.q.cdr_code == IVORY_CDR_NEXT && sr.q.pointer == UINT32_C(0xF8000018));
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_MACRO_SP, &sr) == IVORY_OK);
    assert(sr.q.data_type == DTP_LOCATIVE && sr.q.cdr_code == IVORY_CDR_NEXT && sr.q.pointer == UINT32_C(0xF8000016));
}

static void test_pre_trap_atomicity(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /* 1. OP_START_CALL (SP POP) on DTP_SYMBOL faulting on symbol+2 (PAGE_NOT_RESIDENT) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /* Trap handler at 0xF8002500: RETURN-SINGLE (returns to fault_pc and restores macro_sp) */
    g_ram[0x2500] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_RETURN_SINGLE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_PAGE_NOT_RESIDENT] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8002500));

    /* Code at 0xF8002000: Even = START-CALL (SP POP), Odd = FINISH-CALL-N 1 (0 args) */
    g_ram[0x2000] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0),
                              hw_imm10(OP_FINISH_CALL_N, 1));
    /* Target compiled function at 0xF8002600 */
    g_ram[0x2600] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0, 0), hw_enc(OP_NO_OP, 0, 0));
    /* Symbol at 0xF8003000 -> function cell at 0xF8003002 */
    IvoryWord sym = ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8003000));
    g_ram[0x3002] = ivory_make_word(IVORY_CDR_NEXT, DTP_COMPILED_FUNCTION, UINT32_C(0xF8002600));

    assert(ivory_cpu_push(&cpu, sym) == IVORY_OK);
    uint32_t macro_sp = (uint32_t)cpu.sp.q.pointer;

    g_fault_read_enabled = true;
    g_fault_read_vma = UINT32_C(0xF8003002);
    g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_PAGE_NOT_RESIDENT);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8002500));

    /* stack_cache[macro_sp] MUST still hold DTP_SYMBOL (not saved_cont) and saved_cr.call_started == 0 */
    IvoryWord preserved = cpu.stack_cache[macro_sp & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
    assert(preserved.q.data_type == DTP_SYMBOL && preserved.q.pointer == UINT32_C(0xF8003000));
    IvoryWord saved_cr_w;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 1U, &saved_cr_w) == IVORY_OK);
    IvoryControlRegister saved_cr;
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.call_started == 0U);

    /* Map page, return from trap, retry START-CALL and FINISH-CALL-N */
    g_fault_read_enabled = false;
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-SINGLE -> EVEN:0xF8002000 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002000));
    assert((uint32_t)cpu.sp.q.pointer == macro_sp);
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_SYMBOL);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* START-CALL (SP POP) succeeds */
    assert(cpu.cr.bits.call_started == 1U);
    assert(cpu.continuation.q.data_type == DTP_EVEN_PC &&
           cpu.continuation.q.pointer == UINT32_C(0xF8002600));
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002000));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* FINISH-CALL-N -> EVEN:0xF8002600 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002600));

    /* 2. OP_BIND_LOCATIVE_TO_VALUE faulting on IVORY_MEM_BIND_WRITE (PAGE_WRITE_FAULT) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002010));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x2500] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_RETURN_SINGLE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_PAGE_WRITE_FAULT] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8002500));

    g_ram[0x2010] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_BIND_LOCATIVE_TO_VALUE, IVORY_ADDR_IMMEDIATE, 42),
                              hw_enc(OP_NO_OP, 0, 0));
    g_ram[0x3100] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 111U);

    uint32_t init_bsp = UINT32_C(0xF8004000);
    cpu.scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, init_bsp);
    cpu.scratchpad[IVORY_REG_BINDING_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8004100));

    IvoryWord bind_loc = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003100));
    assert(ivory_cpu_push(&cpu, bind_loc) == IVORY_OK);
    macro_sp = (uint32_t)cpu.sp.q.pointer;

    g_fault_write_enabled = true;
    g_fault_write_vma = UINT32_C(0xF8003100);
    g_fault_write_trap = IVORY_TRAP_PAGE_WRITE_FAULT;

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_PAGE_WRITE_FAULT);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8002500));

    /* BSP and saved CR.cleanup_bindings MUST remain unchanged on trap */
    assert(cpu.scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer == init_bsp);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 1U, &saved_cr_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.cleanup_bindings == 0U);
    preserved = cpu.stack_cache[macro_sp & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
    assert(preserved.q.data_type == DTP_LOCATIVE && preserved.q.pointer == UINT32_C(0xF8003100));

    /* Clear write-protect, return from trap, retry */
    g_fault_write_enabled = false;
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-SINGLE -> EVEN:0xF8002010 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002010));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* BIND-LOCATIVE-TO-VALUE succeeds */
    assert(cpu.scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer == init_bsp + 2U);
    assert(cpu.cr.bits.cleanup_bindings == 1U);
    assert(g_ram[0x3100].q.data_type == DTP_FIXNUM && g_ram[0x3100].q.pointer == 42U);
    assert(g_ram[0x3100].q.cdr_code == IVORY_CDR_NORMAL);
    assert(g_ram[0x4002].q.data_type == DTP_FIXNUM && g_ram[0x4002].q.pointer == 111U);

    /* 3. OP_ENTRY_REST_NOT_ACCEPTED pulling 2-element apply list when 2nd element page-faults */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002020));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x2500] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_RETURN_SINGLE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_PAGE_NOT_RESIDENT] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8002500));

    g_ram[0x2020] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 4U, 4U);
    g_ram[0x2021] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0, 0), hw_enc(OP_NO_OP, 0, 0));

    /* Apply list: (10 20) across 0xF8003200 -> 0xF8003300 */
    g_ram[0x3200] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 10U);
    g_ram[0x3201] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0xF8003300));
    g_ram[0x3300] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 20U);

    cpu.cr.bits.argument_size = 2U;
    cpu.cr.bits.apply = 1U;
    IvoryWord apply_list = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0xF8003200));
    assert(ivory_cpu_push(&cpu, apply_list) == IVORY_OK);
    macro_sp = (uint32_t)cpu.sp.q.pointer;
    cpu.lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, macro_sp);

    g_fault_read_enabled = true;
    g_fault_read_vma = UINT32_C(0xF8003300);
    g_fault_read_trap = IVORY_TRAP_PAGE_NOT_RESIDENT;

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_PAGE_NOT_RESIDENT);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8002500));

    /* stack_cache[macro_sp] MUST still hold apply_list, and saved CR must keep apply=1, arg_size=2 */
    preserved = cpu.stack_cache[macro_sp & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
    assert(preserved.q.data_type == DTP_LIST && preserved.q.pointer == UINT32_C(0xF8003200));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 1U, &saved_cr_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.apply == 1U && saved_cr.bits.argument_size == 2U);

    /* Map 2nd element, return from trap, retry ENTRY */
    g_fault_read_enabled = false;
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-SINGLE -> EVEN:0xF8002020 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002020));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* ENTRY succeeds -> EVEN:0xF8002021 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002021));
    assert(cpu.cr.bits.apply == 0U && cpu.cr.bits.argument_size == 4U);
    IvoryWord a0, a1;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &a0) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 3U, &a1) == IVORY_OK);
    assert(a0.q.data_type == DTP_FIXNUM && a0.q.pointer == 10U);
    assert(a1.q.data_type == DTP_FIXNUM && a1.q.pointer == 20U);

    /*
     * 4. Regression (#354): OP_FINISH_CALL_TOS triggering IVORY_TRAP_STACK_OVERFLOW (0o5103)
     *    Must NOT un-pop n_args back onto the callee frame, and must preserve callee_pc
     *    as fault_pc / trap-return continuation so returning executes callee's ENTRY.
     */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002030));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /* STACK_OVERFLOW trap handler at 0xF8002510 (escalating to EXTRA_STACK via CDR=1):
     * executes RETURN-KLUDGE imm 0 to resume callee at EVEN:0xF8002610. */
    g_ram[0x2510] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_STACK_OVERFLOW] =
        ivory_make_word(IVORY_CDR_NIL /* 1 = EXTRA_STACK */, DTP_EVEN_PC, UINT32_C(0xF8002510));

    /* Caller at 0xF8002030:
     *   0x2030: fullword CALL_COMPILED_EVEN -> 0xF8002610 (pushes frame header)
     *   0x2031: packed (CDR_NEXT) Even = FINISH_CALL_TOS (disp=VALUE, imm10 = 1<<8), Odd = NO_OP
     * Note: CDR_NEXT on FINISH_CALL_TOS ensures that if post_trap=true were wrongly used,
     * callee_pc would be corrupted from EVEN:0x2610 to ODD:0x2610, skipping ENTRY! */
    g_ram[0x2030] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002610));
    g_ram[0x2031] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_TOS, (uint16_t)(IVORY_DISP_VALUE << 8)),
                              hw_enc(OP_NO_OP, 0, 0));

    /* Callee at 0xF8002610:
     *   0x2610: ENTRY_REST_NOT_ACCEPTED (min=4, max=4 -> exact 2 args)
     *   0x2611: RETURN_SINGLE TOS (returns 2nd arg = 20, NOT popped n_args = 2) */
    g_ram[0x2610] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 4U, 4U);
    g_ram[0x2611] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              hw_enc(OP_NO_OP, 0, 0));

    /* Step CALL_COMPILED_EVEN -> pushes 2-word frame header, advances to 0xF8002031 */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002031));

    /* Push 2 args (10, 20) + n_args (2) for FINISH_CALL_TOS */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 20U)) == IVORY_OK);
    uint32_t expected_callee_sp = (uint32_t)cpu.sp.q.pointer;
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
    uint32_t sp_before_finish_tos = (uint32_t)cpu.sp.q.pointer;
    assert(sp_before_finish_tos == expected_callee_sp + 1U);

    /* Set CONTROL_STACK_LIMIT = expected_callee_sp - 1 so post-pop sp_vma > limit */
    cpu.scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, expected_callee_sp - 1U);
    cpu.scratchpad[IVORY_REG_CONTROL_STACK_EXTRA_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, expected_callee_sp + 64U);

    /* Execute OP_FINISH_CALL_TOS -> must take IVORY_TRAP_STACK_OVERFLOW (0o5103) */
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_STACK_OVERFLOW);
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002510));

    /* Trap frame MUST start immediately after popped callee SP (at sp_before_finish_tos),
     * NOT at sp_before_finish_tos + 1 (which would have un-popped n_args = 2). */
    uint32_t trap_fp = (uint32_t)cpu.fp.q.pointer;
    assert(trap_fp == expected_callee_sp + 1U);
    assert(trap_fp == sp_before_finish_tos);

    /* Callee's TOS (trap_fp - 1) MUST be arg2 = 20, and saved callee CR has argument_size == 4 */
    IvoryWord callee_tos;
    assert(ivory_cpu_read_stack(&cpu, trap_fp - 1U, &callee_tos) == IVORY_OK);
    assert(callee_tos.q.data_type == DTP_FIXNUM && callee_tos.q.pointer == 20U);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 1U, &saved_cr_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.argument_size == 4U);
    assert(cpu.cr.bits.caller_frame_size == 4U);

    /* Trap continuation & fault_pc MUST be EVEN:0xF8002610 (callee ENTRY, not ODD:0x2610!) */
    assert(cpu.continuation.q.data_type == DTP_EVEN_PC &&
           cpu.continuation.q.pointer == UINT32_C(0xF8002610));
    IvoryWord fault_pc_w;
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 3U, &fault_pc_w) == IVORY_OK);
    assert(fault_pc_w.q.data_type == DTP_EVEN_PC && fault_pc_w.q.pointer == UINT32_C(0xF8002610));

    /* Raise limit, return from STACK_OVERFLOW handler -> resumes at EVEN:0xF8002610 */
    cpu.scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, expected_callee_sp + 32U);
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-KLUDGE 0 -> EVEN:0xF8002610 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002610));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR);
    assert((uint32_t)cpu.sp.q.pointer == expected_callee_sp);
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 20U);

    /* Step callee ENTRY_REST_NOT_ACCEPTED (min=4, max=4) -> succeeds -> EVEN:0xF8002611 */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002611));

    /* Step callee RETURN_SINGLE TOS -> returns 20 to caller at ODD:0xF8002031 */
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002031));
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 20U);
}

static void test_trap_on_exit_and_chained_return(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /*
     * Test A1: RETURN-SINGLE with CR.trap_on_exit == 1
     * Must dispatch IVORY_TRAP_ERROR (05100) with microstate == IVORY_REV4_TRAP_ON_EXIT_MICROSTATE
     * (0x04C9), preserve trap_on_exit == 1 in saved CR (trap_fp + 1), clear trap_on_exit in active
     * trap handler CR, and complete cleanly after handler clears bit 24 and runs RETURN-KLUDGE 0.
     */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002100));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /* ERROR-TRAP-HANDLER stub at 0xF8002520 (escalates to EXTRA_STACK via CDR=1): RETURN-KLUDGE 0 */
    g_ram[0x2520] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word(IVORY_CDR_NIL /* 1 = EXTRA_STACK */, DTP_EVEN_PC, UINT32_C(0xF8002520));

    /* Caller at 0xF8002100: CALL_COMPILED_EVEN 0xF8002620 -> FINISH_CALL_N 1 (0 args, disp=VALUE) */
    g_ram[0x2100] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002620));
    g_ram[0x2101] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_VALUE << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    /* Callee at 0xF8002620: RETURN_SINGLE TOS */
    g_ram[0x2620] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              hw_enc(OP_NO_OP, 0, 0));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* CALL_COMPILED_EVEN */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* FINISH_CALL_N -> EVEN:0xF8002620 */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 4242U)) == IVORY_OK);
    cpu.cr.bits.trap_on_exit = 1U;

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002520));
    assert(cpu.cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK);
    assert(cpu.cr.bits.trap_on_exit == 0U);

    uint32_t trap_fp = (uint32_t)cpu.fp.q.pointer;
    IvoryWord saved_cr_w, trap_idx_w, fault_pc_w, microstate_w;
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 1U, &saved_cr_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 2U, &trap_idx_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 3U, &fault_pc_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 4U, &microstate_w) == IVORY_OK);

    IvoryControlRegister saved_cr;
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.trap_on_exit == 1U);
    assert(trap_idx_w.q.data_type == DTP_FIXNUM && trap_idx_w.q.pointer == IVORY_TRAP_ERROR);
    assert(fault_pc_w.q.data_type == DTP_EVEN_PC && fault_pc_w.q.pointer == UINT32_C(0xF8002620));
    assert(microstate_w.q.data_type == DTP_FIXNUM &&
           microstate_w.q.pointer == IVORY_REV4_TRAP_ON_EXIT_MICROSTATE);

    /* Simulate HANDLE-TRAP-ON-EXIT clearing bit 24 in saved CR (trap_fp + 1) */
    saved_cr.bits.trap_on_exit = 0U;
    saved_cr_w.q.pointer = saved_cr.raw;
    assert(ivory_cpu_write_stack(&cpu, trap_fp + 1U, saved_cr_w) == IVORY_OK);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-KLUDGE 0 -> EVEN:0xF8002620 */
    assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002620));
    assert(cpu.cr.bits.trap_on_exit == 0U);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* retried RETURN-SINGLE -> ODD:0xF8002101 */
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002101));
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 4242U);

    /*
     * Test A2: RETURN-MULTIPLE SP|0 with CR.trap_on_exit == 1
     */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002110));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x2520] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word(IVORY_CDR_NIL, DTP_EVEN_PC, UINT32_C(0xF8002520));

    g_ram[0x2110] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002630));
    g_ram[0x2111] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_MULTIPLE << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    g_ram[0x2630] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_SP, 0),
                              hw_enc(OP_NO_OP, 0, 0));

    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(ivory_cpu_step(&cpu) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 101U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 202U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
    cpu.cr.bits.trap_on_exit = 1U;

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert(cpu.cr.bits.trap_on_exit == 0U);
    trap_fp = (uint32_t)cpu.fp.q.pointer;
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 1U, &saved_cr_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 4U, &microstate_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.trap_on_exit == 1U);
    assert(microstate_w.q.data_type == DTP_FIXNUM &&
           microstate_w.q.pointer == IVORY_REV4_TRAP_ON_EXIT_MICROSTATE);

    saved_cr.bits.trap_on_exit = 0U;
    saved_cr_w.q.pointer = saved_cr.raw;
    assert(ivory_cpu_write_stack(&cpu, trap_fp + 1U, saved_cr_w) == IVORY_OK);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-KLUDGE 0 -> EVEN:0xF8002630 */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* retried RETURN-MULTIPLE -> ODD:0xF8002111 */
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002111));
    IvoryWord cnt_w, v1_w, v0_w;
    assert(ivory_cpu_pop(&cpu, &cnt_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v1_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v0_w) == IVORY_OK);
    assert(cnt_w.q.data_type == DTP_FIXNUM && cnt_w.q.pointer == 2U);
    assert(v1_w.q.data_type == DTP_FIXNUM && v1_w.q.pointer == 202U);
    assert(v0_w.q.data_type == DTP_FIXNUM && v0_w.q.pointer == 101U);

    /*
     * Test B1: Chained IVORY_DISP_RETURN with RETURN-SINGLE TOS into caller having
     * CR.trap_on_exit == 1. Verifies macro_sp is committed after staging ret_val on caller's
     * stack so trap_fp sits directly above the staged value (not rolled back into dead callee).
     */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002120));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x2520] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word(IVORY_CDR_NIL, DTP_EVEN_PC, UINT32_C(0xF8002520));

    /* Grandparent at 0x2120 calls Caller at 0x2640 (disp=VALUE) */
    g_ram[0x2120] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002640));
    g_ram[0x2121] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_VALUE << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    /* Caller at 0x2640 tail-calls Callee at 0x2650 (disp=RETURN) */
    g_ram[0x2640] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002650));
    g_ram[0x2641] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_RETURN << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    /* Callee at 0x2650 executes RETURN_SINGLE TOS */
    g_ram[0x2650] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              hw_enc(OP_NO_OP, 0, 0));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Grandparent CALL_COMPILED_EVEN */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Grandparent FINISH_CALL_N -> Caller 0x2640 */
    uint32_t caller_fp = (uint32_t)cpu.fp.q.pointer;
    cpu.cr.bits.trap_on_exit = 1U;            /* Arm trap-on-exit on Caller frame! */

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Caller CALL_COMPILED_EVEN */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Caller FINISH_CALL_N (disp=RETURN) -> Callee 0x2650 */
    uint32_t callee_fp = (uint32_t)cpu.fp.q.pointer;
    /* Push dummy locals + ret_val = 777 so callee SP is far above caller's staged SP */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 777U)) == IVORY_OK);

    /* Callee RETURN_SINGLE TOS tears down Callee, stages 777 at callee_fp, hits Caller's trap_on_exit */
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    trap_fp = (uint32_t)cpu.fp.q.pointer;
    /* Staged 777 MUST sit at callee_fp, and trap_fp MUST sit directly above it at callee_fp + 1! */
    assert(trap_fp == callee_fp + 1U);
    assert(cpu.cr.bits.caller_frame_size == (trap_fp - caller_fp));

    IvoryWord staged_val;
    assert(ivory_cpu_read_stack(&cpu, callee_fp, &staged_val) == IVORY_OK);
    assert(staged_val.q.data_type == DTP_FIXNUM && staged_val.q.pointer == 777U);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 1U, &saved_cr_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 4U, &microstate_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.trap_on_exit == 1U);
    assert(saved_cr.bits.value_disposition == IVORY_DISP_VALUE);
    assert(microstate_w.q.data_type == DTP_FIXNUM &&
           microstate_w.q.pointer == IVORY_REV4_TRAP_ON_EXIT_MICROSTATE);

    /* Clear trap_on_exit in trap_fp + 1, RETURN-KLUDGE 0, retry RETURN_SINGLE TOS -> Grandparent */
    saved_cr.bits.trap_on_exit = 0U;
    saved_cr_w.q.pointer = saved_cr.raw;
    assert(ivory_cpu_write_stack(&cpu, trap_fp + 1U, saved_cr_w) == IVORY_OK);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-KLUDGE 0 -> Caller frame @ EVEN:0x2650 */
    assert((uint32_t)cpu.fp.q.pointer == caller_fp);
    assert((uint32_t)cpu.sp.q.pointer == callee_fp);
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 777U);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Retried RETURN_SINGLE TOS -> Grandparent ODD:0x2121 */
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002121));
    assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 777U);

    /*
     * Test B2: Chained IVORY_DISP_RETURN with RETURN-MULTIPLE SP|0 (sp-pop) into caller
     * having CR.trap_on_exit == 1. Verifies macro_sp commits staged vals + count on caller frame.
     */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002130));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_ram[0x2520] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_KLUDGE, IVORY_ADDR_IMMEDIATE, 0),
                              hw_enc(OP_NO_OP, 0, 0));
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word(IVORY_CDR_NIL, DTP_EVEN_PC, UINT32_C(0xF8002520));

    /* Grandparent at 0x2130 calls Caller at 0x2660 (disp=MULTIPLE) */
    g_ram[0x2130] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002660));
    g_ram[0x2131] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_MULTIPLE << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    /* Caller at 0x2660 tail-calls Callee at 0x2670 (disp=RETURN) */
    g_ram[0x2660] = ivory_make_word(IVORY_CDR_NEXT, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002670));
    g_ram[0x2661] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_FINISH_CALL_N, (uint16_t)((IVORY_DISP_RETURN << 8) | 1U)),
                              hw_enc(OP_NO_OP, 0, 0));
    /* Callee at 0x2670 executes RETURN_MULTIPLE SP|0 (sp-pop) */
    g_ram[0x2670] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_SP, 0),
                              hw_enc(OP_NO_OP, 0, 0));

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Grandparent CALL_COMPILED_EVEN */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Grandparent FINISH_CALL_N -> Caller 0x2660 */
    caller_fp = (uint32_t)cpu.fp.q.pointer;
    cpu.cr.bits.trap_on_exit = 1U;            /* Arm trap-on-exit on Caller frame! */

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Caller CALL_COMPILED_EVEN */
    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Caller FINISH_CALL_N (disp=RETURN) -> Callee 0x2670 */
    callee_fp = (uint32_t)cpu.fp.q.pointer;
    /* Push dummy locals + 2 return values (111, 222) + count (2) */
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 9U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 8U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 111U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 222U)) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);

    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    trap_fp = (uint32_t)cpu.fp.q.pointer;
    /* Staged [111, 222, 2] MUST sit at [callee_fp, callee_fp+1, callee_fp+2], trap_fp == callee_fp+3 */
    assert(trap_fp == callee_fp + 3U);
    assert(cpu.cr.bits.caller_frame_size == (trap_fp - caller_fp));

    IvoryWord sv0, sv1, scnt;
    assert(ivory_cpu_read_stack(&cpu, callee_fp + 0U, &sv0) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, callee_fp + 1U, &sv1) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, callee_fp + 2U, &scnt) == IVORY_OK);
    assert(sv0.q.data_type == DTP_FIXNUM && sv0.q.pointer == 111U);
    assert(sv1.q.data_type == DTP_FIXNUM && sv1.q.pointer == 222U);
    assert(scnt.q.data_type == DTP_FIXNUM && scnt.q.pointer == 2U);

    assert(ivory_cpu_read_stack(&cpu, trap_fp + 1U, &saved_cr_w) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, trap_fp + 4U, &microstate_w) == IVORY_OK);
    saved_cr.raw = (uint32_t)saved_cr_w.q.pointer;
    assert(saved_cr.bits.trap_on_exit == 1U);
    assert(saved_cr.bits.value_disposition == IVORY_DISP_MULTIPLE);
    assert(microstate_w.q.data_type == DTP_FIXNUM &&
           microstate_w.q.pointer == IVORY_REV4_TRAP_ON_EXIT_MICROSTATE);

    /* Clear trap_on_exit in trap_fp + 1, RETURN-KLUDGE 0, retry RETURN_MULTIPLE SP|0 -> Grandparent */
    saved_cr.bits.trap_on_exit = 0U;
    saved_cr_w.q.pointer = saved_cr.raw;
    assert(ivory_cpu_write_stack(&cpu, trap_fp + 1U, saved_cr_w) == IVORY_OK);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* RETURN-KLUDGE 0 -> Caller frame @ EVEN:0x2670 */
    assert((uint32_t)cpu.fp.q.pointer == caller_fp);
    assert((uint32_t)cpu.sp.q.pointer == callee_fp + 2U);

    assert(ivory_cpu_step(&cpu) == IVORY_OK); /* Retried RETURN_MULTIPLE SP|0 -> Grandparent ODD:0x2131 */
    assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002131));
    assert(ivory_cpu_pop(&cpu, &cnt_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v1_w) == IVORY_OK);
    assert(ivory_cpu_pop(&cpu, &v0_w) == IVORY_OK);
    assert(cnt_w.q.data_type == DTP_FIXNUM && cnt_w.q.pointer == 2U);
    assert(v1_w.q.data_type == DTP_FIXNUM && v1_w.q.pointer == 222U);
    assert(v0_w.q.data_type == DTP_FIXNUM && v0_w.q.pointer == 111U);
}

static void assert_error_trap_ustate(IvoryCpu *cpu, uint32_t expected_ustate) {
    assert(cpu->last_trap == IVORY_TRAP_ERROR);
    assert(cpu->cr.bits.argument_size == 6U);
    IvoryWord ustate_w;
    assert(ivory_cpu_read_stack(cpu, (uint32_t)cpu->fp.q.pointer + 4U, &ustate_w) == IVORY_OK);
    assert(ustate_w.q.data_type == DTP_FIXNUM && ustate_w.q.pointer == expected_ustate);
}

static void test_error_trap_microstates(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /* 1. I_STAGE_ERROR: Odd PC targeting a fullword instruction */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_ODD_PC, UINT32_C(0xF8002200));
    g_ram[0x2200] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 42U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_I_STAGE_ERROR);

    /* 2. ILLEGAL_FULLWORD_INSTR: Fullword instruction with illegal tag (DTP_LOGIC_VARIABLE) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOGIC_VARIABLE, 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR);

    /* 3. TOO_FEW_ARGUMENTS: ENTRY_REST_NOT_ACCEPTED with nargs_biased < min_biased */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 4U);
    cpu.cr.bits.argument_size = 2U; /* 0 args supplied, 1 required */
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS);

    /* 4. TOO_MANY_ARGUMENTS: ENTRY_REST_NOT_ACCEPTED with nargs_biased > max_biased */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 3U);
    cpu.cr.bits.argument_size = 4U; /* 2 args supplied, max 1 allowed */
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_TOO_MANY_ARGUMENTS);

    /* 5. BINDING_STACK_UNDERFLOW: UNBIND_N with cleanup_bindings == 0 */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_UNBIND_N, IVORY_ADDR_IMMEDIATE, 1U), 0U);
    cpu.cr.bits.cleanup_bindings = 0U;
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_BINDING_STACK_UNDERFLOW);

    /* 6. WTA_ARG1_LOCATIVE: BIND_LOCATIVE & BIND_LOCATIVE_TO_VALUE with non-locative */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_BIND_LOCATIVE, IVORY_ADDR_IMMEDIATE, 99U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_WTA_ARG1_LOCATIVE);

    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 77U)) == IVORY_OK);
    cpu.macro_sp = cpu.sp;
    g_ram[0x2200] =
        pack_pair(IVORY_CDR_JUMP, hw_enc(OP_BIND_LOCATIVE_TO_VALUE, IVORY_ADDR_IMMEDIATE, 42U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_WTA_ARG1_LOCATIVE);

    /* 7. Additional isa_call microstates: TAKE_VALUES_TYPE_ERROR, WTA_ARG1_PC, FRAME_OVERFLOW,
     *    and BINDING_STACK_OVERFLOW */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8041208))) == IVORY_OK);
    cpu.macro_sp = cpu.sp;
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 2U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_TAKE_VALUES_TYPE_ERROR);

    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_JUMP, IVORY_ADDR_IMMEDIATE, 1U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_WTA_ARG1_PC);

    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 65U)) == IVORY_OK);
    cpu.macro_sp = cpu.sp;
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_SP, 0U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_FRAME_OVERFLOW);

    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002200));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002520));
    uint32_t bsp =
        (uint32_t)cpu.scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer;
    cpu.scratchpad[IVORY_REG_BINDING_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, bsp + 1U);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003100))) == IVORY_OK);
    cpu.macro_sp = cpu.sp;
    g_ram[0x2200] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_BIND_LOCATIVE, IVORY_ADDR_SP, 0U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_BINDING_STACK_OVERFLOW);
}

static void test_boot_spy_halt_vector(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /* 1. FEP mode executing OP_HALT inside 0xFFFE0010..0xFFFE0012 halts cleanly */
    for (uint32_t off = 0U; off < IVORY_BOOT_SPY_HALT_WORDS; off++) {
        reset_test_env(&cpu, &mem, &board, IVORY_BOOT_SPY_HALT_VMA + off);
        g_trap_mem[IVORY_TRAP_FEP_MODE] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001200));
        for (uint32_t i = 0U; i < IVORY_BOOT_SPY_HALT_WORDS; i++) {
            g_stub_boot_comm[IVORY_BOOT_SPY_HALT_OFFSET + i] =
                pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), hw_imm10(OP_HALT, 0U));
        }
        assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        assert(cpu.halted == true);
    }

    /* 2. FEP mode executing OP_HALT outside the Stage-0 halt vector still traps to FEP vector */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001100));
    g_trap_mem[IVORY_TRAP_FEP_MODE] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001200));
    g_ram[0x1100] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.halted == false);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001200));

    /* 3. Emulator mode executing OP_HALT with valid trap vector 0o4057 still traps */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001100));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_HALT] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001300));
    g_ram[0x1100] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(cpu.halted == false);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001300));
}

static void setup_lockstep_program(IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                                   IvoryDcache *dcache) {
    reset_test_env(cpu, mem, board, UINT32_C(0xF80010FC));
    mem->dcache = dcache;
    cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /*
     * Program spanning page boundary 0x10 -> 0x11 exercising:
     *   - Fullword constants & CDR=3 -> CDR=2 -> CDR=3 interleaved sequencing
     *   - OP_PUSH (IMM, FP, LP, SP), OP_MOVEM, OP_POP, OP_ADD
     *   - Intra-page OP_BRANCH & OP_BRANCH_TRUE / OP_BRANCH_FALSE
     *   - Fullword CALL_COMPILED_EVEN + FINISH_CALL_N + ENTRY + RETURN_SINGLE
     *   - Page exit across 0x10FF -> 0x1100 and OP_HALT
     */
    /* 0x10FC (CDR=0): Even PUSH imm 200 (unsigned!), Odd MOVEM LP|0 (will store once pushed) */
    g_ram[0x10FC] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 200U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
    /* 0x10FD (CDR=0): Even POP SP|254 (overwrites 200 with 10), Odd PUSH imm 30 */
    g_ram[0x10FD] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_POP, IVORY_ADDR_SP, 254U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 30U));
    /* 0x10FE (CDR=0): Even ADD SP|0 (10 + 30 = 40), Odd BRANCH_TRUE_NO_POP +3 -> EVEN:0x1100 */
    g_ram[0x10FE] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_imm10(OP_BRANCH_TRUE_NO_POP, 3U));
    /* 0x10FF: skipped by branch (trap if reached) */
    g_ram[0x10FF] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

    /* Page 0x11: 0x1100 (CDR=3): fullword CALL_COMPILED_EVEN -> 0xF8001120 */
    g_ram[0x1100] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8001120));
    /* 0x1101 (CDR=0): Even PUSH imm 7 | Odd FINISH_CALL_N (1 arg -> imm8=2, disp=VALUE=1) */
    g_ram[0x1101] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 7U),
                              hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U));
    /* 0x1102 (CDR=0): Even ADD SP|0 (40 + callee_ret), Odd BRANCH +2 -> ODD:0x1103 */
    g_ram[0x1102] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_imm10(OP_BRANCH, 2U));
    /* 0x1103 (CDR=2 -> -1!): Even ADD SP|0 (executed after Odd!) | Odd PUSH imm 5 (jumps to EVEN:0x1103!) */
    /* Wait: CDR=2 on Even advances to ODD:0x1102! Instead test standard CDR=0 -> 3 -> 2 -> 3: */
    g_ram[0x1102] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_imm10(OP_BRANCH, 3U)); /* ODD:0x1102 + 3 = EVEN:0x1104 */
    g_ram[0x1103] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    /* 0x1104 (CDR=0): Even NO_OP | Odd PUSH imm 5 (falls through to 0x1105) */
    g_ram[0x1104] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_NO_OP, 0U, 0U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U));
    /* 0x1105 (CDR=3): Fullword constant 1000 (stride +2 -> EVEN:0x1106) */
    g_ram[0x1105] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 1000U);
    /* 0x1106 (CDR=0): Even ADD SP|0 (5 + 1000 = 1005) | Odd ADD SP|0 (acc + 1005) */
    g_ram[0x1106] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U));
    /* 0x1107 (CDR=3): Even HALT */
    g_ram[0x1107] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

    /* Callee at 0x1120: takes 1 arg (FP|2 = 7), pushes 11, adds -> 18, returns TOS */
    g_ram[0x1120] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
    g_ram[0x1121] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                              hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 11U));
    g_ram[0x1122] = pack_pair(IVORY_CDR_JUMP,
                              hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS),
                              0U);
}

static void test_dcache_and_threaded_loop(void) {
    IvoryDcache *dcache = ivory_dcache_init();
    assert(dcache != NULL);
    assert(dcache->core_cookie != 0U);

    /* 1. Verify decoded strides, fullword tags, traps & boundary sentinels */
    IvoryWord raw_page[IVORY_SNAP_PAGE_WORDS];
    memset(raw_page, 0, sizeof(raw_page));
    /* Word 0 (CDR=2): Even PUSH imm 1 (stride -1 -> slot -1 = PAGE_EXIT), Odd NO_OP (stride -1 -> slot 0) */
    raw_page[0] = pack_pair(IVORY_CDR_NORMAL,
                            hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 1U),
                            hw_enc(OP_NO_OP, 0U, 0U));
    /* Word 1 (CDR=1 = FENCE): both Even & Odd -> HANDLER_TRAP_FENCE */
    raw_page[1] = pack_pair(IVORY_CDR_NIL, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    /* Word 2 (CDR=0): fullword Fixnum 0x1234 -> Even HANDLER_FW_PUSH_CONST (+2), Odd HANDLER_TRAP_ODD_FULLWORD */
    raw_page[2] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x1234));
    /* Word 3 (CDR=2): fullword EVCP -> Even HANDLER_FW_PUSH_EVCP (-1), Odd HANDLER_TRAP_ODD_FULLWORD */
    raw_page[3] = ivory_make_word(IVORY_CDR_NORMAL, DTP_EXTERNAL_VALUE_CELL_POINTER, UINT32_C(0xF8002000));
    /* Word 4 (CDR=3): fullword CALL_COMPILED_ODD -> Even HANDLER_FW_CALL_COMPILED_ODD (+2) */
    raw_page[4] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_ODD, UINT32_C(0xF8003000));
    /* Word 5 (CDR=0): illegal fullword DTP_NULL -> Even HANDLER_TRAP_ILLEGAL_FULLWORD */
    raw_page[5] = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
    /* Word 6 (CDR=0): Even unimplemented opcode 0374 -> HANDLER_TRAP_UNIMP_OPCODE */
    raw_page[6] = pack_pair(IVORY_CDR_NEXT, hw_enc(0374U, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    /* Word 255 (CDR=3): Even NO_OP (+2 -> slot 512 PAGE_EXIT), Odd NO_OP (+3 -> slot 514 PAGE_EXIT) */
    raw_page[255] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));

    IvoryDecodedPage *dp = ivory_dcache_lookup_or_decode(dcache, 0x10U, raw_page, 0U, 0U);
    assert(dp != NULL);
    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);

    /* Boundary sentinels: slot -1 and slots 512..514 */
    assert(slots[-1].handler_id == HANDLER_PAGE_EXIT && slots[-1].stride == 0);
    assert(slots[512].handler_id == HANDLER_PAGE_EXIT && slots[512].stride == 0);
    assert(slots[513].handler_id == HANDLER_PAGE_EXIT && slots[513].stride == 0);
    assert(slots[514].handler_id == HANDLER_PAGE_EXIT && slots[514].stride == 0);

    /* Word 0 (CDR=2) */
    assert(slots[0].handler_id == HANDLER_PUSH_IMM && slots[0].stride == -1);
    assert(slots[1].handler_id == OP_NO_OP && slots[1].stride == -1);
    /* Word 1 (CDR=1 FENCE) */
    assert(slots[2].handler_id == HANDLER_TRAP_FENCE);
    assert(slots[3].handler_id == HANDLER_TRAP_FENCE);
    /* Word 2 (Fullword constant) */
    assert(slots[4].handler_id == HANDLER_FW_PUSH_CONST && slots[4].stride == 2);
    assert(slots[4].aux == DTP_FIXNUM && slots[4].imm == UINT32_C(0x1234));
    assert(slots[5].handler_id == HANDLER_TRAP_ODD_FULLWORD);
    /* Word 3 (Fullword EVCP CDR=2 -> stride -1) */
    assert(slots[6].handler_id == HANDLER_FW_PUSH_EVCP && slots[6].stride == -1);
    assert(slots[7].handler_id == HANDLER_TRAP_ODD_FULLWORD);
    /* Word 4 (Fullword call starter) */
    assert(slots[8].handler_id == HANDLER_FW_CALL_COMPILED_ODD && slots[8].stride == 2);
    assert(slots[8].imm == UINT32_C(0xF8003000));
    /* Word 5 (Illegal fullword) */
    assert(slots[10].handler_id == HANDLER_TRAP_ILLEGAL_FULLWORD);
    /* Word 6 (Unimplemented opcode) */
    assert(slots[12].handler_id == HANDLER_TRAP_UNIMP_OPCODE && slots[12].aux == 0374U);
    /* Word 255 (CDR=3: Even +2 -> 512, Odd +3 -> 514) */
    assert(slots[510].handler_id == OP_NO_OP && slots[510].stride == 2);
    assert(slots[511].handler_id == OP_NO_OP && slots[511].stride == 3);
    assert(slots[510 + slots[510].stride].handler_id == HANDLER_PAGE_EXIT);
    assert(slots[511 + slots[511].stride].handler_id == HANDLER_PAGE_EXIT);
    assert(slots[0 + slots[0].stride].handler_id == HANDLER_PAGE_EXIT);

    /* 2. Verify core_cookie mismatch triggers automatic dcache flush (live reload safety) */
    uintptr_t valid_cookie = dcache->core_cookie;
    dcache->core_cookie ^= (uintptr_t)0x1234U;
    raw_page[6] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
    dp = ivory_dcache_lookup_or_decode(dcache, 0x10U, raw_page, 0U, 0U);
    assert(dp != NULL);
    assert(dcache->core_cookie == valid_cookie);
    assert(DPAGE_SLOTS(dp)[12].handler_id == OP_NO_OP);

    /* 3. Verify ivory_dcache_invalidate_ppn re-decodes modified page */
    raw_page[6] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 9U), hw_enc(OP_NO_OP, 0U, 0U));
    ivory_dcache_invalidate_ppn(dcache, 0x10U);
    dp = ivory_dcache_lookup_or_decode(dcache, 0x10U, raw_page, 0U, 0U);
    assert(dp != NULL);
    assert(DPAGE_SLOTS(dp)[12].handler_id == HANDLER_PUSH_IMM);

    /* 4. Threaded loop: BRANCH_TRUE delta==0 -> BRANCH_DOT_ERROR & Odd fullword -> I_STAGE_ERROR */
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001200));
    mem.dcache = dcache;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001280));
    g_ram[0x1280] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    g_ram[0x1200] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 1U),
                              hw_imm10(OP_BRANCH_TRUE, 0U)); /* delta == 0! */
    assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_BRANCH_DOT_ERROR);

    /* Odd PC on fullword constant -> I_STAGE_ERROR */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001210));
    mem.dcache = dcache;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001280));
    g_ram[0x1280] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    g_ram[0x1210] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 77U);
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_ODD_PC, UINT32_C(0xF8001210));
    assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_I_STAGE_ERROR);

    /* 5. Verify 256-us timer batching parity in threaded loop */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001300));
    mem.dcache = dcache;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    for (uint32_t w = 0U; w < 200U; w++) {
        g_ram[0x1300U + w] = pack_pair(IVORY_CDR_NEXT,
                                       hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    g_stub_us_until_timer_irq = UINT64_MAX;
    assert(ivory_cpu_run(&cpu, 400U, 0U, false) == IVORY_OK);
    assert(cpu.instr_count == 400U);
    assert(g_stub_merlin_ticks == 100U); /* exact 400 / 4 */
    assert(g_stub_merlin_calls == 1U);   /* batched into 1 single call! */

    /* Shorter PIT horizon (5 us = 20 instrs): 40 instrs -> 10 us across 2 batched calls */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001300));
    mem.dcache = dcache;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    for (uint32_t w = 0U; w < 32U; w++) {
        g_ram[0x1300U + w] = pack_pair(IVORY_CDR_NEXT,
                                       hw_enc(OP_NO_OP, 0U, 0U),
                                       hw_enc(OP_NO_OP, 0U, 0U));
    }
    g_stub_us_until_timer_irq = 5U;
    assert(ivory_cpu_run(&cpu, 40U, 0U, false) == IVORY_OK);
    assert(cpu.instr_count == 40U);
    assert(g_stub_merlin_ticks == 10U);
    assert(g_stub_merlin_calls == 2U);

    /* 6. Lockstep parity: cpu_step_internal (ivory_cpu_step) vs threaded ivory_cpu_run() */
    IvoryCpu cpu_ref, cpu_thr;
    IvoryMem mem_ref, mem_thr;
    MerlinBoard board_ref, board_thr;

    setup_lockstep_program(&cpu_ref, &mem_ref, &board_ref, NULL);
    IvoryStatus st_ref = IVORY_OK;
    for (uint32_t i = 0U; i < 200U && !cpu_ref.halted; i++) {
        st_ref = ivory_cpu_step(&cpu_ref);
        if (st_ref != IVORY_OK && st_ref != IVORY_TRAP_TAKEN) {
            break;
        }
    }
    uint64_t ref_ticks = g_stub_merlin_ticks;
    IvoryWord ref_tos = ivory_cpu_tos(&cpu_ref);

    setup_lockstep_program(&cpu_thr, &mem_thr, &board_thr, dcache);
    IvoryStatus st_thr = ivory_cpu_run(&cpu_thr, 200U, 0U, false);
    uint64_t thr_ticks = g_stub_merlin_ticks;
    IvoryWord thr_tos = ivory_cpu_tos(&cpu_thr);

    /* Expected result: ((10 + 30) + (7 + 11)) + (5 + 1000) = 40 + 18 + 1005 = 1063 */
    assert(st_ref == IVORY_HALTED && st_thr == IVORY_HALTED);
    assert(ref_tos.q.data_type == DTP_FIXNUM && ref_tos.q.pointer == 1063U);
    assert(thr_tos.raw == ref_tos.raw);
    assert(cpu_thr.instr_count == cpu_ref.instr_count);
    assert(cpu_thr.cycle_count == cpu_ref.cycle_count);
    assert(cpu_thr.pc.raw == cpu_ref.pc.raw);
    assert(cpu_thr.sp.raw == cpu_ref.sp.raw);
    assert(cpu_thr.fp.raw == cpu_ref.fp.raw);
    assert(cpu_thr.lp.raw == cpu_ref.lp.raw);
    assert(cpu_thr.cr.raw == cpu_ref.cr.raw);
    assert(thr_ticks == ref_ticks);

    ivory_dcache_destroy(dcache);
}

static void set_test_env_var(const char *name, const char *val) {
#if defined(_WIN32)
    _putenv_s(name, val ? val : "");
#else
    if (val != NULL) {
        setenv(name, val, 1);
    } else {
        unsetenv(name);
    }
#endif
}

static void test_avx512_decode_and_pht_parity(void) {
    /* 1. Verify runtime tier selection & IVORY_ACCEL=portable override */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64];
    bool had_env = false;
    if (orig_env != NULL) {
        size_t len = strlen(orig_env);
        if (len >= sizeof(saved_env)) {
            len = sizeof(saved_env) - 1U;
        }
        memcpy(saved_env, orig_env, len);
        saved_env[len] = '\0';
        had_env = true;
    }

    set_test_env_var("IVORY_ACCEL", "portable");
    assert(ivory_host_select_tier() == (uint8_t)IVORY_ACCEL_PORTABLE64);

    IvoryDcache *dc_port = ivory_dcache_init();
    assert(dc_port != NULL);
    assert(dc_port->accel_tier == (uint8_t)IVORY_ACCEL_PORTABLE64);
    ivory_dcache_destroy(dc_port);

    set_test_env_var("IVORY_ACCEL", "auto");
    uint8_t auto_tier = ivory_host_select_tier();
    uint8_t decode_tier = ivory_host_select_decode_tier();
    assert(auto_tier == (uint8_t)IVORY_ACCEL_PORTABLE64 ||
           auto_tier == (uint8_t)IVORY_ACCEL_AVX2_ASM ||
           auto_tier == (uint8_t)IVORY_ACCEL_AVX512_ASM ||
           auto_tier == (uint8_t)IVORY_ACCEL_JIT_X64);
    assert(decode_tier == (uint8_t)IVORY_ACCEL_PORTABLE64 ||
           decode_tier == (uint8_t)IVORY_ACCEL_AVX2_C ||
           decode_tier == (uint8_t)IVORY_ACCEL_AVX512_C);

    set_test_env_var("IVORY_ACCEL", "avx2_c");
    uint8_t avx2_c_tier = ivory_host_select_tier();
    assert(avx2_c_tier == ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)
                               ? (uint8_t)IVORY_ACCEL_AVX2_C
                               : (uint8_t)IVORY_ACCEL_PORTABLE64));

    set_test_env_var("IVORY_ACCEL", "v3_c");
    assert(ivory_host_select_tier() == avx2_c_tier);

    set_test_env_var("IVORY_ACCEL", "avx2");
    uint8_t avx2_asm_tier = ivory_host_select_tier();
    assert(avx2_asm_tier == ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)
                                 ? (uint8_t)IVORY_ACCEL_AVX2_ASM
                                 : (uint8_t)IVORY_ACCEL_PORTABLE64));

    set_test_env_var("IVORY_ACCEL", "v3");
    assert(ivory_host_select_tier() == avx2_asm_tier);

    set_test_env_var("IVORY_ACCEL", "avx512_c");
    uint8_t c_tier = ivory_host_select_tier();
    assert(c_tier == ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX512_C)
                          ? (uint8_t)IVORY_ACCEL_AVX512_C
                          : ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)
                                 ? (uint8_t)IVORY_ACCEL_AVX2_C
                                 : (uint8_t)IVORY_ACCEL_PORTABLE64)));

    set_test_env_var("IVORY_ACCEL", "avx512");
    assert(ivory_host_select_tier() == ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX512_C)
                                            ? (uint8_t)IVORY_ACCEL_AVX512_ASM
                                            : ((decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)
                                                   ? (uint8_t)IVORY_ACCEL_AVX2_ASM
                                                   : (uint8_t)IVORY_ACCEL_PORTABLE64)));

    set_test_env_var("IVORY_ACCEL", "jit");
    assert(ivory_host_select_tier() == auto_tier);

    /* Non-AVX-512 decode-tier safety: JIT tier must honor dcache->decode_tier */
    {
        IvoryDcache *dc_jit = ivory_dcache_init();
        assert(dc_jit != NULL);
        dc_jit->accel_tier = (uint8_t)IVORY_ACCEL_JIT_X64;
        dc_jit->decode_tier = (uint8_t)IVORY_ACCEL_AVX2_C;
        assert(ivory_dcache_effective_decode_tier(dc_jit) == (uint8_t)IVORY_ACCEL_AVX2_C);
        dc_jit->decode_tier = (uint8_t)IVORY_ACCEL_PORTABLE64;
        assert(ivory_dcache_effective_decode_tier(dc_jit) == (uint8_t)IVORY_ACCEL_PORTABLE64);
        ivory_dcache_destroy(dc_jit);
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);

    if (decode_tier < (uint8_t)IVORY_ACCEL_AVX2_C) {
        return;
    }

    /* 2. Bit-exact memcmp parity: scalar vs avx2 (and vs avx512 when available) */
    IvoryDecodedPage dp_scalar;
    IvoryDecodedPage dp_avx2;
    IvoryDecodedPage dp_avx512;
    IvoryWord raw_page[IVORY_SNAP_PAGE_WORDS];

    /* 2a. All 256 packed opcodes in Even & Odd lanes across CDR=0/1/2/3 + ENTRY + Wave 3.2 */
    for (uint32_t cdr = 0U; cdr < 4U; cdr++) {
        memset(raw_page, 0, sizeof(raw_page));
        for (uint32_t w = 0U; w < 256U; w++) {
            uint8_t op_e = (uint8_t)w;
            uint8_t op_o = (uint8_t)(255U - w);
            uint32_t hw_e = hw_enc(op_e, (uint8_t)(w & 3U), (uint8_t)((w * 7U + 3U) & 0xFFU));
            uint32_t hw_o = hw_enc(op_o, (uint8_t)((w >> 2) & 3U), (uint8_t)((w * 13U + 5U) & 0xFFU));
            raw_page[w] = pack_pair((IvoryCdrCode)cdr, hw_e, hw_o);
        }
        /* Explicit ENTRY_REST_ACCEPTED & ENTRY_REST_NOT_ACCEPTED pre-pairing check */
        raw_page[0] = pack_entry(OP_ENTRY_REST_ACCEPTED, 3U, 7U);
        raw_page[255] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 4U, 9U);
        raw_page[0].q.cdr_code = (uint64_t)cdr;
        raw_page[255].q.cdr_code = (uint64_t)cdr;
        /* Explicit Wave 3.2 PUSH/POP/MOVEM mode & SP-pop/IMM fallback checks */
        raw_page[1] = pack_pair((IvoryCdrCode)cdr,
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_PUSH, IVORY_ADDR_LP, 3U));
        raw_page[2] = pack_pair((IvoryCdrCode)cdr,
                                hw_enc(OP_PUSH, IVORY_ADDR_SP, 254U),
                                hw_enc(OP_PUSH, IVORY_ADDR_SP, 0U));
        raw_page[3] = pack_pair((IvoryCdrCode)cdr,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                                hw_enc(OP_POP, IVORY_ADDR_FP, 1U));
        raw_page[4] = pack_pair((IvoryCdrCode)cdr,
                                hw_enc(OP_POP, IVORY_ADDR_SP, 0U), /* must stay generic OP_POP */
                                hw_enc(OP_POP, IVORY_ADDR_IMMEDIATE, 0U)); /* must stay generic */
        raw_page[5] = pack_pair((IvoryCdrCode)cdr,
                                hw_enc(OP_MOVEM, IVORY_ADDR_LP, 4U),
                                hw_enc(OP_MOVEM, IVORY_ADDR_SP, 0U)); /* must stay generic */

        memset(&dp_scalar, 0xA5, sizeof(dp_scalar));
        memset(&dp_avx2, 0xA5, sizeof(dp_avx2));
        ivory_decode_page_scalar(&dp_scalar, 0x100U + cdr, raw_page, 0U, 0U);
        ivory_decode_page_avx2(&dp_avx2, 0x100U + cdr, raw_page, 0U, 0U);
        assert(memcmp(&dp_scalar, &dp_avx2, sizeof(IvoryDecodedPage)) == 0);
        if (auto_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
            memset(&dp_avx512, 0xA5, sizeof(dp_avx512));
            ivory_decode_page_avx512(&dp_avx512, 0x100U + cdr, raw_page, 0U, 0U);
            assert(memcmp(&dp_scalar, &dp_avx512, sizeof(IvoryDecodedPage)) == 0);
        }
        if (cdr != IVORY_CDR_NIL) {
            assert(DPAGE_SLOTS(&dp_avx2)[0].handler_id == OP_ENTRY_REST_ACCEPTED);
            assert(DPAGE_SLOTS(&dp_avx2)[0].aux == 7U);
            assert(DPAGE_SLOTS(&dp_avx2)[510].handler_id == OP_ENTRY_REST_NOT_ACCEPTED);
            assert(DPAGE_SLOTS(&dp_avx2)[510].aux == 9U);
            assert(DPAGE_SLOTS(&dp_avx2)[2].handler_id == HANDLER_PUSH_FP);
            assert(DPAGE_SLOTS(&dp_avx2)[3].handler_id == HANDLER_PUSH_LP);
            assert(DPAGE_SLOTS(&dp_avx2)[4].handler_id == HANDLER_PUSH_SP_IDX);
            assert(DPAGE_SLOTS(&dp_avx2)[5].handler_id == HANDLER_PUSH_SP_POP);
            assert(DPAGE_SLOTS(&dp_avx2)[6].handler_id == HANDLER_PUSH_IMM);
            assert(DPAGE_SLOTS(&dp_avx2)[7].handler_id == HANDLER_POP_FP);
            assert(DPAGE_SLOTS(&dp_avx2)[8].handler_id == OP_POP);
            assert(DPAGE_SLOTS(&dp_avx2)[9].handler_id == OP_POP);
            assert(DPAGE_SLOTS(&dp_avx2)[10].handler_id == HANDLER_MOVEM_LP);
            assert(DPAGE_SLOTS(&dp_avx2)[11].handler_id == OP_MOVEM);
        }
    }

    /* 2b. All 64 DTP tags (0..0o77) x all 4 CDR codes (0..3) = exact 256 words */
    memset(raw_page, 0, sizeof(raw_page));
    for (uint32_t w = 0U; w < 256U; w++) {
        uint32_t dtp = w & 0x3FU;
        uint32_t cdr = (w >> 6) & 0x03U;
        uint32_t payload = UINT32_C(0xA5000000) | (w << 8) | (w ^ 0x5AU);
        raw_page[w] = ivory_make_word((IvoryCdrCode)cdr, (IvoryDataType)dtp, payload);
    }
    memset(&dp_scalar, 0x5A, sizeof(dp_scalar));
    memset(&dp_avx2, 0x5A, sizeof(dp_avx2));
    ivory_decode_page_scalar(&dp_scalar, 0x200U, raw_page, 0U, 0U);
    ivory_decode_page_avx2(&dp_avx2, 0x200U, raw_page, 0U, 0U);
    assert(memcmp(&dp_scalar, &dp_avx2, sizeof(IvoryDecodedPage)) == 0);
    if (auto_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
        memset(&dp_avx512, 0x5A, sizeof(dp_avx512));
        ivory_decode_page_avx512(&dp_avx512, 0x200U, raw_page, 0U, 0U);
        assert(memcmp(&dp_scalar, &dp_avx512, sizeof(IvoryDecodedPage)) == 0);
    }

    /* 2b-ii. All 64 DTP tags x 4 CDR codes with IVORY_DCACHE_TT_FLAG=1 + zone/ephemeral oldspace */
    for (uint32_t pass = 0U; pass < 3U; pass++) {
        uint32_t z_old = (pass == 0U) ? (1U << 20) : ((pass == 1U) ? 1U : UINT32_C(0x55555554));
        uint32_t e_old = (pass == 0U) ? 0U : ((pass == 1U) ? UINT32_C(0xAAAAAAAA) : UINT32_C(0x0000FFFF));
        for (uint32_t w = 0U; w < 256U; w++) {
            uint32_t dtp = w & 0x3FU;
            uint32_t cdr = (w >> 6) & 0x03U;
            uint32_t payload;
            if (pass == 0U) {
                /* Mix Zone 20 (oldspace) and Zone 10 (newspace) */
                payload = (((w & 1U) ? 20U : 10U) << 27) | (w << 8) | 0x44U;
            } else if (pass == 1U) {
                /* Ephemeral Zone 0 with alternating halves and levels */
                payload = ((w & 1U) << 26) | ((w & 0x1FU) << 21) | (w << 4);
            } else {
                /* All 32 zones including Zone 31 (never oldspace!) */
                payload = ((w & 0x1FU) << 27) | ((w & 1U) << 26) | ((w & 0x1FU) << 21) | 0x22U;
            }
            raw_page[w] = ivory_make_word((IvoryCdrCode)cdr, (IvoryDataType)dtp, payload);
        }
        memset(&dp_scalar, 0x6B, sizeof(dp_scalar));
        memset(&dp_avx2, 0x6B, sizeof(dp_avx2));
        uint32_t tt_ppn = 0x200U | IVORY_DCACHE_TT_FLAG;
        ivory_decode_page_scalar(&dp_scalar, tt_ppn, raw_page, z_old, e_old);
        ivory_decode_page_avx2(&dp_avx2, tt_ppn, raw_page, z_old, e_old);
        assert(memcmp(&dp_scalar, &dp_avx2, sizeof(IvoryDecodedPage)) == 0);
        if (auto_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
            memset(&dp_avx512, 0x6B, sizeof(dp_avx512));
            ivory_decode_page_avx512(&dp_avx512, tt_ppn, raw_page, z_old, e_old);
            assert(memcmp(&dp_scalar, &dp_avx512, sizeof(IvoryDecodedPage)) == 0);
        }
    }

    /* 2c. Genuine physical EPROM binary (split 115988+115989 or rom.dump) full-image parity */
    char rom_lo[512];
    char rom_hi[512];
    if (test_find_fep330_rom(rom_lo, sizeof(rom_lo), rom_hi, sizeof(rom_hi))) {
        const char *chips[2] = { rom_lo, rom_hi[0] != '\0' ? rom_hi : NULL };
        uint32_t pg = 0U;
        for (int ci = 0; ci < 2 && chips[ci] != NULL; ci++) {
            FILE *rom_fp = fopen(chips[ci], "rb");
            assert(rom_fp != NULL);
            uint8_t page_bytes[IVORY_SNAP_PAGE_WORDS * 5U];
            for (;;) {
                size_t got = fread(page_bytes, 1U, sizeof(page_bytes), rom_fp);
                if (got < 5U) {
                    break;
                }
                uint32_t nwords = (uint32_t)(got / 5U);
                memset(raw_page, 0, sizeof(raw_page));
                for (uint32_t w = 0U; w < nwords; w++) {
                    raw_page[w] = ivory_unpack_prom_5bytes(&page_bytes[w * 5U]);
                }
                memset(&dp_scalar, 0x3C, sizeof(dp_scalar));
                memset(&dp_avx2, 0x3C, sizeof(dp_avx2));
                uint32_t ppn_tag = IVORY_DCACHE_PROM_SENTINEL | pg;
                ivory_decode_page_scalar(&dp_scalar, ppn_tag, raw_page, 0U, 0U);
                ivory_decode_page_avx2(&dp_avx2, ppn_tag, raw_page, 0U, 0U);
                assert(memcmp(&dp_scalar, &dp_avx2, sizeof(IvoryDecodedPage)) == 0);
                if (auto_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
                    memset(&dp_avx512, 0x3C, sizeof(dp_avx512));
                    ivory_decode_page_avx512(&dp_avx512, ppn_tag, raw_page, 0U, 0U);
                    assert(memcmp(&dp_scalar, &dp_avx512, sizeof(IvoryDecodedPage)) == 0);
                }
                pg++;
            }
            fclose(rom_fp);
        }
        assert(pg >= 100U);
    } else {
        TEST_SKIP_NO_ROM("test_zen4_avx512_parity EPROM full-image parity");
    }

    if (auto_tier < (uint8_t)IVORY_ACCEL_AVX512_C) {
        return;
    }

    /* 3. Exhaustive PHT hash parity: ivory_pht_hash_avx512 vs ivory_pht_hash */
    assert(ivory_pht_hash_avx512(0U) == ivory_pht_hash(0U));
    assert(ivory_pht_hash_avx512(UINT32_C(0xFFFFFFFF)) == ivory_pht_hash(UINT32_C(0xFFFFFFFF)));
    for (uint32_t bit = 0U; bit < 32U; bit++) {
        uint32_t v = UINT32_C(1) << bit;
        assert(ivory_pht_hash_avx512(v) == ivory_pht_hash(v));
    }
    uint32_t rng = UINT32_C(0x13579BDF);
    for (uint32_t i = 0U; i < 200000U; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        assert(ivory_pht_hash_avx512(rng) == ivory_pht_hash(rng));
    }

    /* 4. PHT 4-way bucket probe parity (lanes 0..3, odd-lane immunity, miss, end_collision_chain) */
    IvoryWord bucket[8];
    memset(bucket, 0, sizeof(bucket));
    for (uint32_t lane = 0U; lane < 4U; lane++) {
        IvoryPhtEntry e;
        memset(&e, 0, sizeof(e));
        e.pht0.bits.vpn = 0x001000U + lane;
        e.pht0.bits.data_type = DTP_FIXNUM;
        e.pht0.bits.age = lane + 1U;
        e.pht0.bits.fault_request = (lane & 1U);
        e.pht1.bits.ppn = 0x005000U + lane; /* Put distinct PPN in odd lane */
        e.pht1.bits.data_type = DTP_FIXNUM;
        e.pht1.bits.modified = 1U;
        bucket[lane * 2U].raw = e.pht0.raw;
        bucket[lane * 2U + 1U].raw = e.pht1.raw;
    }

    for (uint32_t lane = 0U; lane < 4U; lane++) {
        uint32_t out_lane = 99U;
        IvoryPhtEntry out_e;
        memset(&out_e, 0, sizeof(out_e));
        int rc = ivory_pht_probe_bucket_avx512(bucket, 0x001000U + lane, &out_lane, &out_e);
        assert(rc == 1);
        assert(out_lane == lane);
        assert((uint32_t)out_e.pht0.bits.vpn == 0x001000U + lane);
        assert((uint32_t)out_e.pht1.bits.ppn == 0x005000U + lane);
    }

    /* Odd-lane false-hit immunity: searching for a PPN stored only in pht1 (odd lane) MUST miss */
    assert(ivory_pht_probe_bucket_avx512(bucket, 0x005000U, NULL, NULL) == 0);
    assert(ivory_pht_probe_bucket_avx512(bucket, 0x005003U, NULL, NULL) == 0);

    /* End-collision-chain flag on entry 3 (bucket[6]) returns 2 on miss */
    IvoryPhtEntry last_e;
    last_e.pht0.raw = bucket[6].raw;
    last_e.pht0.bits.end_collision_chain = 1U;
    bucket[6].raw = last_e.pht0.raw;
    assert(ivory_pht_probe_bucket_avx512(bucket, 0x009999U, NULL, NULL) == 2);
}

static void setup_asm_edge_program(IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                                   IvoryDcache *dcache) {
    reset_test_env(cpu, mem, board, UINT32_C(0xF8001400));
    mem->dcache = dcache;
    cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /*
     * Exercises ASM-inlined handlers & slow-path trampoline interplay:
     *   - OP_PUSH (unsigned imm 200, FP, LP, SP, SP-pop)
     *   - OP_MOVEM, OP_POP, OP_NO_OP
     *   - OP_TAG, OP_POINTER_PLUS (signed imm -5), OP_POINTER_INCREMENT
     *   - OP_ADD (unsigned imm 15 & SP-pop)
     *   - OP_BRANCH (backward loop) & OP_BRANCH_TRUE/FALSE variants
     *   - Fullword constant push (HANDLER_FW_PUSH_CONST)
     *   - OP_COPROCESSOR_READ (microsecond clock via trampoline timer flush)
     */
    /* 0x1400: PUSH imm 200 | PUSH imm 10 -> stack [200, 10] */
    g_ram[0x1400] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 200U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
    /* 0x1401: ADD imm 15 (10+15=25) | TAG SP|0 -> Fixnum(DTP_FIXNUM=8) */
    g_ram[0x1401] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 15U),
                              hw_enc(OP_TAG, IVORY_ADDR_SP, 0U));
    /* 0x1402: ADD SP|0 (200+8=208) | POINTER_PLUS imm -5 (208-5=203) */
    g_ram[0x1402] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_enc(OP_POINTER_PLUS, IVORY_ADDR_IMMEDIATE, 0xFBU));
    /* 0x1403: POINTER_INCREMENT SP|255 (203->204) | PUSH SP|0 (clears CDR) */
    g_ram[0x1403] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_POINTER_INCREMENT, IVORY_ADDR_SP, 255U),
                              hw_enc(OP_PUSH, IVORY_ADDR_SP, 0U));
    /* 0x1404: Fullword Locative 0xF8002000 (CDR=3 -> EVEN:0x1405) */
    g_ram[0x1404] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8002000));
    /* 0x1405: POINTER_PLUS imm 4 (0xF8002004) | POP LP|4 (stores locative to LP|4, TOS=204) */
    g_ram[0x1405] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_POINTER_PLUS, IVORY_ADDR_IMMEDIATE, 4U),
                              hw_enc(OP_POP, IVORY_ADDR_LP, 4U));
    /* 0x1406: NO_OP | PUSH LP|4 */
    g_ram[0x1406] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_NO_OP, 0U, 0U),
                              hw_enc(OP_PUSH, IVORY_ADDR_LP, 4U));
    /* 0x1407: BRANCH_TRUE +3 -> ODD:0x1408 (pops LP|0 locative, jumps!) | HALT (skipped) */
    g_ram[0x1407] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_BRANCH_TRUE, 3U),
                              hw_imm10(OP_HALT, 0U));
    /* 0x1408: HALT (skipped) | PUSH imm 12 */
    g_ram[0x1408] = pack_pair(IVORY_CDR_NEXT,
                              hw_imm10(OP_HALT, 0U),
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 12U));
    /* 0x1409: ADD SP|0 (204+12=216) | HALT */
    g_ram[0x1409] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                              hw_imm10(OP_HALT, 0U));
}

static void test_zen4_asm_lockstep(void) {
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64];
    bool had_env = false;
    if (orig_env != NULL) {
        size_t len = strlen(orig_env);
        if (len >= sizeof(saved_env)) {
            len = sizeof(saved_env) - 1U;
        }
        memcpy(saved_env, orig_env, len);
        saved_env[len] = '\0';
        had_env = true;
    }

    /* 1. Compare portable vs avx512_c vs avx512 (ASM) on setup_lockstep_program */
    static const char *const tiers[3] = { "portable", "avx512_c", "avx512" };
    IvoryCpu cpus[3];
    IvoryWord tos_res[3];
    uint64_t ticks_res[3];
    IvoryStatus st_res[3];

    for (int t = 0; t < 3; t++) {
        set_test_env_var("IVORY_ACCEL", tiers[t]);
        IvoryDcache *dc = ivory_dcache_init();
        assert(dc != NULL);
        IvoryMem mem;
        MerlinBoard board;
        setup_lockstep_program(&cpus[t], &mem, &board, dc);
        st_res[t] = ivory_cpu_run(&cpus[t], 200U, 0U, false);
        ticks_res[t] = g_stub_merlin_ticks;
        tos_res[t] = ivory_cpu_tos(&cpus[t]);
        ivory_dcache_destroy(dc);
    }

    for (int t = 1; t < 3; t++) {
        assert(st_res[t] == IVORY_HALTED && st_res[t] == st_res[0]);
        assert(tos_res[t].raw == tos_res[0].raw);
        assert(cpus[t].instr_count == cpus[0].instr_count);
        assert(cpus[t].cycle_count == cpus[0].cycle_count);
        assert(cpus[t].pc.raw == cpus[0].pc.raw);
        assert(cpus[t].sp.raw == cpus[0].sp.raw);
        assert(cpus[t].fp.raw == cpus[0].fp.raw);
        assert(cpus[t].lp.raw == cpus[0].lp.raw);
        assert(cpus[t].cr.raw == cpus[0].cr.raw);
        assert(ticks_res[t] == ticks_res[0]);
    }

    /* 2. Compare portable vs avx512 (ASM) on setup_asm_edge_program */
    for (int t = 0; t < 3; t++) {
        set_test_env_var("IVORY_ACCEL", tiers[t]);
        IvoryDcache *dc = ivory_dcache_init();
        assert(dc != NULL);
        IvoryMem mem;
        MerlinBoard board;
        setup_asm_edge_program(&cpus[t], &mem, &board, dc);
        st_res[t] = ivory_cpu_run(&cpus[t], 200U, 0U, false);
        ticks_res[t] = g_stub_merlin_ticks;
        tos_res[t] = ivory_cpu_tos(&cpus[t]);
        ivory_dcache_destroy(dc);
    }
    assert(st_res[0] == IVORY_HALTED);
    assert(tos_res[0].q.data_type == DTP_FIXNUM && tos_res[0].q.pointer == 216U);
    for (int t = 1; t < 3; t++) {
        assert(st_res[t] == st_res[0]);
        assert(tos_res[t].raw == tos_res[0].raw);
        assert(cpus[t].instr_count == cpus[0].instr_count);
        assert(cpus[t].cycle_count == cpus[0].cycle_count);
        assert(cpus[t].pc.raw == cpus[0].pc.raw);
        assert(cpus[t].sp.raw == cpus[0].sp.raw);
        assert(cpus[t].fp.raw == cpus[0].fp.raw);
        assert(cpus[t].lp.raw == cpus[0].lp.raw);
        assert(cpus[t].cr.raw == cpus[0].cr.raw);
        assert(ticks_res[t] == ticks_res[0]);
    }

    /* 3. Verify BRANCH_DOT_ERROR trap & backward-branch IRQ under avx512 ASM */
    set_test_env_var("IVORY_ACCEL", "avx512");
    IvoryDcache *dc_asm = ivory_dcache_init();
    assert(dc_asm != NULL);
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001500));
    mem.dcache = dc_asm;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001580));
    g_ram[0x1580] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    g_ram[0x1500] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 1U),
                              hw_imm10(OP_BRANCH_TRUE, 0U)); /* delta == 0 */
    assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert_error_trap_ustate(&cpu, IVORY_REV4_USTATE_BRANCH_DOT_ERROR);

    /* Backward-branch IRQ wakeup in ASM tight loop */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001600));
    mem.dcache = dc_asm;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_HIGH_PRIO_SEQ_BREAK] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8001680));
    g_ram[0x1680] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
    g_ram[0x1600] = pack_pair(IVORY_CDR_NEXT,
                              hw_enc(OP_NO_OP, 0U, 0U),
                              hw_imm10(OP_BRANCH, (uint16_t)(-1 & 0x3FF)));
    g_stub_high_irq_asserted = true;
    merlin_refresh_irq_cache(&board);
    assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
    assert(cpu.last_trap == IVORY_TRAP_HIGH_PRIO_SEQ_BREAK);

    ivory_dcache_destroy(dc_asm);
    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
}

static void test_ifetch_transport_stack_reloc_and_nmi_wake(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;

    /* 1. Instruction-fetch transport trap across step, threaded dcache, and AVX-512 tiers */
    static const char *const accel_modes[3] = { "portable", "avx512_c", "avx512" };
    const char *orig_accel = getenv("IVORY_ACCEL");
    char saved_accel[64] = {0};
    bool had_accel = (orig_accel != NULL);
    if (had_accel) {
        snprintf(saved_accel, sizeof(saved_accel), "%s", orig_accel);
    }

    for (size_t m = 0U; m < 3U; m++) {
        set_test_env_var("IVORY_ACCEL", accel_modes[m]);
        IvoryDcache *dc = ivory_dcache_init();
        assert(dc != NULL);

        /* Non-Zone-31 code VMA = 0x00002400 (Zone 0, vpn = 0x24) */
        const uint32_t code_vma = UINT32_C(0x00002400);
        const uint32_t code_vpn = code_vma >> IVORY_PAGE_OFFSET_BITS;
        reset_test_env(&cpu, &mem, &board, code_vma);
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu.zone_oldspace = (1U << 5); /* Zone 5 condemned as oldspace */

        /* Install TV_TRANSPORT (0o5106) handler at 0xF8002500 -> HALT */
        g_trap_mem[IVORY_TRAP_TRANSPORT] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8002500));
        g_ram[0x2500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* Place oldspace pointer constant (DTP_LIST -> Zone 5) at code_vma */
        g_ram[0x2400] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (5U << 27) | 0x44U);

        /* Mark page 0x24 with PHT1.transport_trap = 1 in map_cache */
        IvoryMapCacheEntry *mc = &mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        mc->valid = true;
        mc->vpn = code_vpn;
        mc->ppn = code_vpn;
        mc->transport_trap = true;

        /* 1a. ivory_cpu_step() fires IVORY_TRAP_TRANSPORT */
        assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
        assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
        assert(cpu.last_fault_vma == code_vma);
        assert(cpu.pc.q.pointer == UINT32_C(0xF8002500));

        /* 1b. ivory_cpu_run() (threaded / AVX-512 C / AVX-512 ASM) also fires IVORY_TRAP_TRANSPORT */
        reset_test_env(&cpu, &mem, &board, code_vma);
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu.zone_oldspace = (1U << 5);
        g_trap_mem[IVORY_TRAP_TRANSPORT] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8002500));
        g_ram[0x2500] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        g_ram[0x2400] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (5U << 27) | 0x44U);
        mc = &mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        mc->valid = true;
        mc->vpn = code_vpn;
        mc->ppn = code_vpn;
        mc->transport_trap = true;

        assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
        assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
        assert(cpu.last_fault_vma == code_vma);

        /* 1c. With transport_trap = 0, same oldspace constant executes cleanly (pushes onto stack) */
        reset_test_env(&cpu, &mem, &board, code_vma);
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu.zone_oldspace = (1U << 5);
        g_ram[0x2400] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (5U << 27) | 0x44U);
        g_ram[0x2401] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        mc = &mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        mc->valid = true;
        mc->vpn = code_vpn;
        mc->ppn = code_vpn;
        mc->transport_trap = false;

        assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
        assert(cpu.last_trap != IVORY_TRAP_TRANSPORT);
        IvoryWord top = {0};
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.sp.q.pointer, &top) == IVORY_OK);
        assert(top.q.data_type == DTP_LIST && top.q.pointer == ((5U << 27) | 0x44U));

        ivory_dcache_destroy(dc);
    }
    set_test_env_var("IVORY_ACCEL", had_accel ? saved_accel : NULL);

    /* 2. INVOKE-ON-FEP-STACK stack-cache relocation (FP moved by +256 before lower_bound updates) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.stack_cache_lower_bound = UINT32_C(0xF8000100);
    cpu.fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000200)); /* +256 above lb */
    g_ram[0x0205] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xBAD0U);
    IvoryWord reloc_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFE1234U);
    assert(ivory_cpu_write_stack(&cpu, UINT32_C(0xF8000205), reloc_val) == IVORY_OK);
    /* Must resolve via stack_cache[vma & 127], NOT backing RAM! */
    assert(cpu.stack_cache[0x0205U & 0x7FU].raw == reloc_val.raw);
    assert(g_ram[0x0205].q.pointer == 0xBAD0U);
    IvoryWord got_reloc = {0};
    assert(ivory_cpu_read_stack(&cpu, UINT32_C(0xF8000205), &got_reloc) == IVORY_OK);
    assert(got_reloc.raw == reloc_val.raw);
    /* Spilled memory under [lb - 128, lb) still accesses backing RAM */
    g_ram[0x00F0] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x55AA55AAU);
    assert(ivory_cpu_read_stack(&cpu, UINT32_C(0xF80000F0), &got_reloc) == IVORY_OK);
    assert(got_reloc.q.pointer == 0x55AA55AAU);

    /* 3. h-c-FUNCTION (kbd_nmi_pending) wakes a halted CPU and drains DMA first */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_RESET] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8002600));
    g_ram[0x2600] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                              hw_imm10(OP_HALT, 0U));
    cpu.halted = true;
    board.console.kbd_nmi_pending = true;
    uint64_t dma_before = g_stub_dma_service_calls;
    assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
    assert(!cpu.halted);
    assert(cpu.last_trap == IVORY_TRAP_RESET);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8002600));
    assert(g_stub_dma_service_calls > dma_before);

    /* Also verify ivory_cpu_run() wakes a halted CPU on kbd_nmi_pending */
    cpu.halted = true;
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    board.console.kbd_nmi_pending = true;
    assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
    assert(cpu.last_trap == IVORY_TRAP_RESET);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8002600));
    IvoryWord woke_tos = {0};
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.sp.q.pointer, &woke_tos) == IVORY_OK);
    assert(woke_tos.q.data_type == DTP_FIXNUM && woke_tos.q.pointer == 99U);

    /* 4. Internal reg flushes: PHT_BASE/PHT_MASK flush map cache; ICACHE_CONTROL<0>=0 bumps map_epoch */
    uint32_t inv_before = g_stub_map_cache_invalidations;
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_PHT_BASE,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, 0x50000U)) == IVORY_OK);
    assert(g_stub_map_cache_invalidations == inv_before + 1U);
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_PHT_MASK,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x7FF8U)) == IVORY_OK);
    assert(g_stub_map_cache_invalidations == inv_before + 2U);
    uint32_t epoch_before = mem.map_epoch;
    assert(ivory_cpu_write_internal_reg(&cpu, IVORY_REG_ICACHE_CONTROL,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(mem.map_epoch > epoch_before);

    printf("PASS: test_ifetch_transport_stack_reloc_and_nmi_wake\n");
}

static void test_wtl3164_fpa_hardware_fidelity(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.fp_coprocessor_present = 1U;

    /* Reset & configure WTL3164 (SR0: FPEX_STICKY=1, NEAREST; SR2: INV|DVZ|DNRM|OVF|UNF|IOVF = 0x7D) */
    ivory_fpa_write(&cpu, 0624U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0600U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x40U << 24));
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x7DU << 24));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));

    /* 1. R0<52:21>/R1<52:21> integer packing + WITH-FLOATING-POINT-STATUS-SAVED save/restore round-trip */
    int32_t a_int = -12345;
    int32_t b_int = 6789;
    int32_t prod = a_int * b_int; /* -83810205 */
    ivory_fpa_write(&cpu, 0374U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)a_int));
    ivory_fpa_write(&cpu, 0375U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)b_int));
    /* Check exact <52:21> bit packing in r0_hi / r0_lo */
    assert(cpu.fpa.r0_hi == ((uint32_t)prod >> 11));
    assert(cpu.fpa.r0_lo == ((uint32_t)prod << 21));
    /* Save raw R0_HI / R0_LO via 0002 / 0003 (as interrupt handler does) */
    IvoryWord saved_hi = ivory_fpa_read(&cpu, 0002U);
    IvoryWord saved_lo = ivory_fpa_read(&cpu, 0003U);
    assert(saved_hi.q.data_type == DTP_SINGLE_FLOAT && saved_lo.q.data_type == DTP_SINGLE_FLOAT);
    assert(saved_hi.q.pointer == cpu.fpa.r0_hi && saved_lo.q.pointer == cpu.fpa.r0_lo);
    /* Clobber R0 with an unrelated single-precision op */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)));
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x40000000)));
    /* Verify r0_lo == 0 after single-precision op! */
    assert(cpu.fpa.r0_lo == 0U);
    /* Restore raw R0_HI / R0_LO and read integer back via #o400 */
    ivory_fpa_write(&cpu, 0000U, saved_hi);
    ivory_fpa_write(&cpu, 0002U, saved_lo);
    IvoryWord restored_int = ivory_fpa_read(&cpu, 0400U);
    assert(restored_int.q.data_type == DTP_SINGLE_FLOAT);
    assert(restored_int.fixnum.value == prod);

    /* 2. SR4..SR10 status queue shifting on non-compare ops & preservation on compares */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    /* Trigger integer overflow (MSTAT=15 in SR6) */
    ivory_fpa_write(&cpu, 0374U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100000U));
    ivory_fpa_write(&cpu, 0375U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 100000U));
    assert((cpu.fpa.status_regs[6] & 0x0FU) == 15U);
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U); /* FPEX_TAKEN */
    /* Every FPA read (including 0600..0613 & 0001..0003) returns DTP_FIXNUM while FPEX_TAKEN=1 */
    assert(ivory_fpa_read(&cpu, 0606U).q.data_type == DTP_FIXNUM);
    assert(ivory_fpa_read(&cpu, 0002U).q.data_type == DTP_FIXNUM);
    /* Clear FPEX, execute a single compare: SR6/SR10 must NOT shift! */
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    uint8_t sr6_before_cmp = cpu.fpa.status_regs[6];
    uint8_t sr10_before_cmp = cpu.fpa.status_regs[10];
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)));
    ivory_fpa_write(&cpu, 0105U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x40000000))); /* 1.0 < 2.0 */
    assert(cpu.fpa.status_regs[6] == sr6_before_cmp);
    assert(cpu.fpa.status_regs[10] == sr10_before_cmp);
    assert((cpu.fpa.status_regs[11] & 0x20U) != 0U); /* FPCN=1 */
    /* Now execute a non-compare op (ADD): SR6 -> SR10 shift! */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)));
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x40000000)));
    assert((cpu.fpa.status_regs[10] & 0x0FU) == 15U); /* Shifted from SR6 -> SR10! */

    /* 3. UNRM underflow: ALWAYS produces UNRM + FPEX regardless of SR2.UNF; SR2.UNF selects rounded vs truncated */
    /* Single-precision: 2^-100 * (1.5 * 2^-100) -> exact exp=-200 < -126, with non-zero discarded bits! */
    uint32_t s_small1 = UINT32_C(0x0DC00001); /* exp=27 (-100), mant=1.5 + 2^-23 */
    uint32_t s_small2 = UINT32_C(0x0DC00001);
    /* Case A: SR2.UNF = 1 (0x04) -> rounded UNRM + FPEX */
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x04U << 24));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_small1));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_small2));
    IvoryWord unrm_rnd = ivory_fpa_read(&cpu, 0002U);
    assert(unrm_rnd.q.data_type == DTP_FIXNUM); /* FPEX asserted */
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U);
    assert((cpu.fpa.status_regs[3] & 0x04U) != 0U); /* UNF */
    /* Case B: SR2.UNF = 0 (masked) -> STILL produces UNRM + FPEX, with truncated significand */
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_small1));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_small2));
    IvoryWord unrm_trunc = ivory_fpa_read(&cpu, 0002U);
    assert(unrm_trunc.q.data_type == DTP_FIXNUM); /* FPEX STILL asserted even with SR2.UNF=0! */
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U);
    assert(unrm_rnd.q.pointer != 0U && unrm_trunc.q.pointer != 0U);
    /* Pick a case where guard=1 & sticky=1 (0x800801^2) so round-to-nearest rounds UP (rounded == truncated + 1) */
    uint32_t s_up1 = UINT32_C(0x0D800801);
    uint32_t s_up2 = UINT32_C(0x0D800801);
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x04U << 24));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_up1));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_up2));
    uint32_t up_rnd = ivory_fpa_read(&cpu, 0002U).q.pointer;
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_up1));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, s_up2));
    uint32_t up_trunc = ivory_fpa_read(&cpu, 0002U).q.pointer;
    assert(up_rnd == up_trunc + 1U);

    /* Double-precision UNRM underflow (portable 128-bit soft-float: 2^-600 * 2^-600 -> exp=-1200 < -1022) */
    uint32_t d_hi = UINT32_C(0x1A700000); /* biased exp = 423 (-600) */
    uint32_t d_lo = UINT32_C(0x00000000);
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x7DU << 24));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, d_hi));
    ivory_fpa_write(&cpu, 0002U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, d_lo));
    ivory_fpa_write(&cpu, 0003U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, d_lo));
    ivory_fpa_write(&cpu, 0211U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, d_hi));
    IvoryWord dunrm_hi = ivory_fpa_read(&cpu, 0002U);
    assert(dunrm_hi.q.data_type == DTP_FIXNUM); /* FPEX asserted */
    assert((cpu.fpa.status_regs[3] & 0x04U) != 0U); /* UNF */
    /* WTL3164 wraps 11-bit biased exponent mod 2048: (-1200 + 1023) & 0x7FF = (-177) & 0x7FF = 1871 */
    assert(((dunrm_hi.q.pointer >> 20) & 0x7FFU) == 1871U);

    /* 0440 (double->single, ALU unit) underflow sets FPA_STAT_UNF_64_TO_32 (14) in SR6<7:4> (ASTAT) */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0003U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0441U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x36000000))); /* ~2^-159 */
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U);
    assert(((cpu.fpa.status_regs[6] >> 4) & 0x0FU) == 14U); /* FPA_STAT_UNF_64_TO_32 in ASTAT (SR6<7:4>) */

    /* 4. SR2.DNRM denormal flushing to signed zero + FPA_FLAG_DNRM */
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x10U << 24)); /* DNRM=1 */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x80000001))); /* -denorm */
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x80000000))); /* -0.0 */
    IvoryWord flushed = ivory_fpa_read(&cpu, 0002U);
    assert(flushed.q.data_type == DTP_FIXNUM); /* FPEX raised */
    assert(flushed.q.pointer == UINT32_C(0x80000000)); /* flushed -denorm + -0.0 = -0.0 */
    assert((cpu.fpa.status_regs[3] & 0x10U) != 0U); /* FPA_FLAG_DNRM */

    /* 5. NEG (0061/0261) and ABS (0545/0555): pure logical sign-bit ops, NaN preserved, no exceptions */
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x7DU << 24));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0061U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC12345)));
    IvoryWord neg_nan = ivory_fpa_read(&cpu, 0002U);
    assert(neg_nan.q.data_type == DTP_SINGLE_FLOAT && neg_nan.q.pointer == UINT32_C(0xFFC12345));
    assert(cpu.fpa.status_regs[3] == 0U && (cpu.fpa.status_regs[11] & 0x80U) == 0U);

    ivory_fpa_write(&cpu, 0555U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0xFFC12345)));
    IvoryWord abs_nan = ivory_fpa_read(&cpu, 0002U);
    assert(abs_nan.q.data_type == DTP_SINGLE_FLOAT && abs_nan.q.pointer == UINT32_C(0x7FC12345));
    assert(cpu.fpa.status_regs[3] == 0U && (cpu.fpa.status_regs[11] & 0x80U) == 0U);

    /* 6. NaN flag rules (H1 verified against Genera float.lisp:370-389, 2488-2504):
     *    arith & float<->float conversions -> F_NAN ONLY (no F_INV, no FPEX when SR2.NAN=0) + default NaN;
     *    EQ/ZEROP -> NAN only; LT -> NAN|INV; S2I -> NAN|IOVF; true INV (Inf-Inf, 0/0, sqrt(-1)) -> F_INV + FPEX. */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    ivory_fpa_write(&cpu, 0001U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)));
    IvoryWord nan_add = ivory_fpa_read(&cpu, 0002U);
    assert(nan_add.q.data_type == DTP_SINGLE_FLOAT); /* SR2=0x7D has NAN=0 -> quiet propagation, no FPEX */
    assert(nan_add.q.pointer == UINT32_C(0x7FFFFFFF)); /* W3164 default single NaN */
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x80U); /* NAN=1, INV=0 */
    assert((cpu.fpa.status_regs[11] & 0x80U) == 0U);   /* FPEX_TAKEN=0 */

    /* 0450U (%CONVERT-SINGLE-TO-DOUBLE) on NaN: quiet propagation (FPEX=0), 0x7FFFFFFFFFFFFFFF, NAN only */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0451U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    IvoryWord s2d_hi = ivory_fpa_read(&cpu, 0002U);
    IvoryWord s2d_lo = ivory_fpa_read(&cpu, 0003U);
    assert(s2d_hi.q.data_type == DTP_SINGLE_FLOAT && s2d_hi.q.pointer == UINT32_C(0x7FFFFFFF));
    assert(s2d_lo.q.data_type == DTP_SINGLE_FLOAT && s2d_lo.q.pointer == UINT32_C(0xFFFFFFFF));
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x80U); /* NAN=1, INV=0 */
    assert((cpu.fpa.status_regs[11] & 0x80U) == 0U);

    /* 0440U (DOUBLE->SINGLE) on NaN: quiet propagation (FPEX=0), 0x7FFFFFFF, NAN only */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0003U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000001)));
    ivory_fpa_write(&cpu, 0441U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x7FF80000)));
    IvoryWord d2s_nan = ivory_fpa_read(&cpu, 0002U);
    assert(d2s_nan.q.data_type == DTP_SINGLE_FLOAT && d2s_nan.q.pointer == UINT32_C(0x7FFFFFFF));
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x80U); /* NAN=1, INV=0 */
    assert((cpu.fpa.status_regs[11] & 0x80U) == 0U);

    /* When SR2.NAN=1 (0x80), NaN arithmetic & 0450U DO raise FPEX=1 */
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x80U << 24));
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0451U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    assert(ivory_fpa_read(&cpu, 0002U).q.data_type == DTP_FIXNUM);
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U);
    ivory_fpa_write(&cpu, 0602U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x7DU << 24)); /* restore */

    /* True invalid operations (Inf - Inf, 0/0, sqrt(-1)): F_INV=1, F_NAN=0, FPEX=1 */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7F800000)));
    ivory_fpa_write(&cpu, 0005U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7F800000))); /* Inf - Inf */
    assert(ivory_fpa_read(&cpu, 0002U).q.data_type == DTP_FIXNUM);
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x40U); /* INV=1, NAN=0 */
    assert((cpu.fpa.status_regs[11] & 0x80U) != 0U);

    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0U));
    ivory_fpa_write(&cpu, 0015U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, 0U)); /* 0 / 0 */
    assert(ivory_fpa_read(&cpu, 0002U).q.data_type == DTP_FIXNUM);
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x40U);

    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0511U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0xBF800000))); /* sqrt(-1) */
    assert(ivory_fpa_read(&cpu, 0002U).q.data_type == DTP_FIXNUM);
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x40U);

    /* After-rounding tininess (M1): carry-to-min-normal (2^-126) with SR2.UNF=1 is NOT underflow */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    /* (2^24 - 2)*2^-149 * (2^23 + 1)*2^-24 = (2^47 - 2)*2^-173: biased_exp=0, frac=0xFFFFFF, G=1, S=1 -> rounds up to 2^-126 */
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x00FFFFFE)));
    ivory_fpa_write(&cpu, 0011U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F000001)));
    IvoryWord min_norm = ivory_fpa_read(&cpu, 0002U);
    assert(min_norm.q.data_type == DTP_SINGLE_FLOAT && min_norm.q.pointer == UINT32_C(0x00800000));
    assert((cpu.fpa.status_regs[3] & 0x04U) == 0U); /* No UNF on carry to min normal */
    assert((cpu.fpa.status_regs[11] & 0x80U) == 0U);

    /* EQ / ZEROP on NaN: F_NAN only (NOT F_INV!) */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0161U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0x80U); /* NAN=1, INV=0 */
    assert((ivory_fpa_read(&cpu, 0162U).q.pointer & 1U) == 0U);

    /* LT on NaN: F_NAN | F_INV */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0000U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    ivory_fpa_write(&cpu, 0105U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)));
    assert((cpu.fpa.status_regs[3] & 0xC0U) == 0xC0U); /* NAN | INV */

    /* S2I on NaN: F_NAN | F_IOVF */
    ivory_fpa_write(&cpu, 0603U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0613U, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U));
    ivory_fpa_write(&cpu, 0411U, ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x7FC00001)));
    assert((cpu.fpa.status_regs[3] & 0x81U) == 0x81U); /* NAN | IOVF */

    printf("PASS: test_wtl3164_fpa_hardware_fidelity\n");
}

static uint16_t core_rfc1071_fold16(uint32_t sum32) {
    uint32_t s = (sum32 & 0xFFFFU) + (sum32 >> 16);
    s = (s & 0xFFFFU) + (s >> 16);
    return (uint16_t)(s & 0xFFFFU);
}

static void setup_block_checksum_program(IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                                         IvoryDcache *dcache, const uint32_t *words,
                                         size_t word_count) {
    reset_test_env(cpu, mem, board, UINT32_C(0xF8002000));
    mem->dcache = dcache;
    cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

    /* Load packet words at 0xF8003800.. followed by a trailing 0 word to fold final CIN */
    for (size_t i = 0; i < word_count; i++) {
        g_ram[0x3800U + i] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, words[i]);
    }
    g_ram[0x3800U + word_count] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);

    /*
     * Compiled Ivory program at 0xF8002000:
     *   0x2000: fullword constant #x01038000 (enable_load_cin=1, cond=3, adder, CIN=0)
     *   0x2001: WRITE_INTERNAL_REGISTER #o0013 (ALU-AND-ROTATE-CONTROL) | NO_OP
     *   0x2002: fullword locative 0xF8003800
     *   0x2003: WRITE_INTERNAL_REGISTER BAR1 | PUSH imm 0 (accumulator at FP|2)
     *   0x2004..: word_count x OP_BLOCK_1_READ_ALU FP|2
     *   next:   READ_INTERNAL_REGISTER #o0013 (captures pre-fold CIN!) | OP_BLOCK_1_READ_ALU FP|2 (reads trailing 0 to fold CIN)
     *   next+1: READ_INTERNAL_REGISTER #o0013 (captures post-fold CIN!) | HALT
     */
    uint32_t pc = 0x2000U;
    g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, UINT32_C(0x01038000));
    g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                            hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                            hw_imm10(OP_NO_OP, 0U));
    g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003800));
    g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                            hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                            hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U));
    for (size_t i = 0; i < word_count; i += 2U) {
        uint32_t even_hw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
        uint32_t odd_hw = ((i + 1U) < word_count)
                              ? hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U)
                              : hw_imm10(OP_NO_OP, 0U);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, even_hw, odd_hw);
    }
    g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                            hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                            hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U));
    g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                            hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                            hw_imm10(OP_HALT, 0U));
}

static void test_alu_enable_load_cin_and_checksums(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    IvoryHalfwordInstr hw;
    IvoryWord w;

    /* 1. Internal register #o0013 R/W directly reflects bit 10 (CIN) */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x01038000))) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == UINT32_C(0x01038000));
    assert(cpu.alu_ctrl.bits.enable_load_cin == 1U && (cpu.alu_ctrl.bits.function_bits & 1U) == 0U);

    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x01038400))) == IVORY_OK);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == UINT32_C(0x01038400));
    assert((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);

    /* 2. Multi-tier lockstep RFC 1071 IPv4 & TCP checksums (step + portable + avx512_c + avx512) */
    static const uint32_t ipv4_hdr_zero[5] = {
        UINT32_C(0x45000073), UINT32_C(0x00004000), UINT32_C(0x40110000),
        UINT32_C(0xC0A80001), UINT32_C(0xC0A800C7)
    };
    static const uint32_t ipv4_hdr_valid[5] = {
        UINT32_C(0x45000073), UINT32_C(0x00004000), UINT32_C(0x4011B861),
        UINT32_C(0xC0A80001), UINT32_C(0xC0A800C7)
    };
    static const uint32_t tcp_seg_zero[12] = {
        UINT32_C(0xC0A80164), UINT32_C(0xC0A801C8), UINT32_C(0x00060024),
        UINT32_C(0xD4310050), UINT32_C(0xDEADBEEF), UINT32_C(0xCAFEBABE),
        UINT32_C(0x5018FAF0), UINT32_C(0x00000000),
        UINT32_C(0xFFFF0102), UINT32_C(0x80001234), UINT32_C(0x7FFF5678), UINT32_C(0xFEDCBA98)
    };
    static const uint32_t tcp_seg_valid[12] = {
        UINT32_C(0xC0A80164), UINT32_C(0xC0A801C8), UINT32_C(0x00060024),
        UINT32_C(0xD4310050), UINT32_C(0xDEADBEEF), UINT32_C(0xCAFEBABE),
        UINT32_C(0x5018FAF0), UINT32_C(0x154E0000),
        UINT32_C(0xFFFF0102), UINT32_C(0x80001234), UINT32_C(0x7FFF5678), UINT32_C(0xFEDCBA98)
    };

    const struct {
        const uint32_t *words;
        size_t          count;
        uint32_t        expected_sum32;
        uint16_t        expected_cksum;
        uint32_t        expected_pre_ctl;
        uint32_t        expected_post_ctl;
    } vectors[4] = {
        { ipv4_hdr_zero,  5U,  UINT32_C(0x0661413D), UINT16_C(0xB861), UINT32_C(0x01038400), UINT32_C(0x01038000) },
        { ipv4_hdr_valid, 5U,  UINT32_C(0x0661F99E), UINT16_C(0x0000), UINT32_C(0x01038400), UINT32_C(0x01038000) },
        { tcp_seg_zero,   12U, UINT32_C(0x4E279C8A), UINT16_C(0x154E), UINT32_C(0x01038400), UINT32_C(0x01038000) },
        { tcp_seg_valid,  12U, UINT32_C(0x63759C8A), UINT16_C(0x0000), UINT32_C(0x01038400), UINT32_C(0x01038000) }
    };

    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    static const char *const tiers[3] = { "portable", "avx512_c", "avx512" };
    for (size_t v = 0; v < 4U; v++) {
        /* Reference run via ivory_cpu_step */
        IvoryCpu cpu_ref;
        setup_block_checksum_program(&cpu_ref, &mem, &board, NULL, vectors[v].words, vectors[v].count);
        IvoryStatus st_ref = IVORY_OK;
        for (uint32_t step = 0U; step < 200U && !cpu_ref.halted; step++) {
            st_ref = ivory_cpu_step(&cpu_ref);
            if (st_ref != IVORY_OK) {
                break;
            }
        }
        assert(st_ref == IVORY_HALTED);
        IvoryWord ref_post_ctl, ref_pre_ctl, ref_sum;
        assert(ivory_cpu_pop(&cpu_ref, &ref_post_ctl) == IVORY_OK);
        assert(ivory_cpu_pop(&cpu_ref, &ref_pre_ctl) == IVORY_OK);
        assert(ivory_cpu_pop(&cpu_ref, &ref_sum) == IVORY_OK);
        assert(ref_sum.q.data_type == DTP_FIXNUM && ref_sum.q.pointer == vectors[v].expected_sum32);
        assert(ref_pre_ctl.q.pointer == vectors[v].expected_pre_ctl);
        assert(ref_post_ctl.q.pointer == vectors[v].expected_post_ctl);
        uint16_t folded = core_rfc1071_fold16(ref_sum.q.pointer);
        uint16_t cksum = (uint16_t)(~folded & 0xFFFFU);
        assert(cksum == vectors[v].expected_cksum);
        if (vectors[v].expected_cksum == 0U) {
            assert(folded == UINT16_C(0xFFFF));
        }

        /* Lockstep verification across portable, avx512_c, and avx512 */
        for (size_t t = 0; t < 3U; t++) {
            set_test_env_var("IVORY_ACCEL", tiers[t]);
            IvoryDcache *dc = ivory_dcache_init();
            assert(dc != NULL);
            setup_block_checksum_program(&cpu, &mem, &board, dc, vectors[v].words, vectors[v].count);
            assert(ivory_cpu_run(&cpu, 200U, 0U, false) == IVORY_HALTED);
            IvoryWord post_ctl, pre_ctl, sum_w;
            assert(ivory_cpu_pop(&cpu, &post_ctl) == IVORY_OK);
            assert(ivory_cpu_pop(&cpu, &pre_ctl) == IVORY_OK);
            assert(ivory_cpu_pop(&cpu, &sum_w) == IVORY_OK);
            assert(sum_w.raw == ref_sum.raw);
            assert(pre_ctl.raw == ref_pre_ctl.raw);
            assert(post_ctl.raw == ref_post_ctl.raw);
            assert(cpu.alu_ctrl.raw == cpu_ref.alu_ctrl.raw);
            assert(cpu.bar[1].raw == cpu_ref.bar[1].raw);
            assert(cpu.instr_count == cpu_ref.instr_count);
            assert(cpu.cycle_count == cpu_ref.cycle_count);
            assert(cpu.pc.raw == cpu_ref.pc.raw);
            assert(cpu.sp.raw == cpu_ref.sp.raw);
            ivory_dcache_destroy(dc);
        }
    }
    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);

    /* 3. Hardware semantics matrix on OP_BLOCK_0..3_READ_ALU */
    /* 3a. enable_load_cin == 0: CIN=0 stays 0 on carry-out, CIN=1 stays 1 on no carry-out */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    g_ram[0x3900] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U);
    g_ram[0x3901] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5U);
    g_ram[0x3902] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5U);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003900))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFFFFFFFF))) == IVORY_OK);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00038000))) == IVORY_OK); /* load_cin=0, CIN=0 */
    hw.raw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.pointer == 0U);
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0x00038000)); /* CIN still 0 */

    /* Static CIN=1 with enable_load_cin=0 stays 1 across multiple non-carrying adds */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00038400))) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.pointer == 6U); /* 0 + 5 + 1 */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.pointer == 12U); /* 6 + 5 + 1 */
    assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL, &w) == IVORY_OK);
    assert(w.q.pointer == UINT32_C(0x00038400)); /* CIN still 1 */

    /* 3b. Non-adder classes (BOOL=0, BYTE=1) with enable_load_cin=1 never touch bit 10 */
    static const uint32_t non_adder_ctls[4] = {
        UINT32_C(0x01001800), /* BOOL fn_bits=6 (bit10=0), load_cin=1 */
        UINT32_C(0x01001C00), /* BOOL fn_bits=7 (bit10=1), load_cin=1 */
        UINT32_C(0x01005800), /* BYTE fn_bits=6 (bit10=0), load_cin=1 */
        UINT32_C(0x01005C00)  /* BYTE fn_bits=7 (bit10=1), load_cin=1 */
    };
    for (size_t i = 0; i < 4U; i++) {
        g_ram[0x3910] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFFFFFFFF));
        assert(ivory_cpu_write_internal_reg(
                   &cpu, IVORY_REG_BAR_1,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003910))) == IVORY_OK);
        assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                     ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFFFFFFFF))) == IVORY_OK);
        assert(ivory_cpu_write_internal_reg(
                   &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, non_adder_ctls[i])) == IVORY_OK);
        assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
        assert(ivory_cpu_read_internal_reg(&cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL, &w) == IVORY_OK);
        assert(w.q.pointer == non_adder_ctls[i]);
    }

    /* 3c. Subtraction (op2_invert=1, fn_bits=5): OP1=mem[BAR] - OP2=stack[ea], uninverted cout across all 4 BARs */
    static const uint8_t block_alu_ops[4] = {
        OP_BLOCK_0_READ_ALU, OP_BLOCK_1_READ_ALU, OP_BLOCK_2_READ_ALU, OP_BLOCK_3_READ_ALU
    };
    static const uint16_t bar_regs[4] = {
        IVORY_REG_BAR_0, IVORY_REG_BAR_1, IVORY_REG_BAR_2, IVORY_REG_BAR_3
    };
    for (uint32_t b = 0U; b < 4U; b++) {
        g_ram[0x3920] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U); /* 3 - 10 -> borrow (cout=0) */
        g_ram[0x3921] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5U); /* 5 - 2 - 1 = 2 -> no borrow (cout=1) */
        assert(ivory_cpu_write_internal_reg(
                   &cpu, bar_regs[b],
                   ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003920))) == IVORY_OK);
        assert(ivory_cpu_write_internal_reg(
                   &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                   UINT32_C(0x01039400))) == IVORY_OK); /* adder, op2_invert=1, cin=1, load_cin=1 */
        assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                     ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U)) == IVORY_OK);
        hw.raw = hw_enc(block_alu_ops[b], IVORY_ADDR_FP, 2U);
        assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
        assert(w.q.pointer == UINT32_C(0xFFFFFFF9));
        assert((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);

        assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                     ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
        assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
        assert(w.q.pointer == 2U);
        assert((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);
    }

    /* 3d. Trapping OP_BLOCK_1_READ_ALU (enable_condition_exception=1 on SIGNED-OVERFLOW):
     *     traps to IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU (#o4161) passing DTP_LOCATIVE(ea_vma),
     *     and preserves pre-CIN, BAR1, and stack[ea]. */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001080));
    g_ram[0x3930] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x80000000));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003930))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x80000000))) == IVORY_OK);
    uint32_t ea_vma = (uint32_t)cpu.fp.q.pointer + 2U;
    /* enable_load_cin=1, enable_condition_exception=1, cond=3 (SIGNED-OVERFLOW), adder, CIN=0 */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x01838000))) == IVORY_OK);
    hw.raw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU));
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001080));
    /* Trap extra arg on TOS is DTP_LOCATIVE(ea_vma) */
    IvoryWord trap_arg;
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.sp.q.pointer, &trap_arg) == IVORY_OK);
    assert(trap_arg.q.data_type == DTP_LOCATIVE && trap_arg.q.pointer == ea_vma);
    assert(cpu.alu_ctrl.raw == UINT32_C(0x01838000)); /* CIN NOT modified on trap */
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003930)); /* BAR1 NOT incremented on trap */

    /* 3e. OP_BLOCK_1_READ_TEST with adder + enable_load_cin=1: fallthrough, branch-taken, and trap */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001090));
    /* Slot 0: 0xFFFFFFFF + 2 = 1 (cout=1, res!=0 -> fallthrough, CIN 0->1)
     * Slot 1: 0xFFFFFFFF + 0 + 1 = 0 (cout=1, res==0 -> branch-taken!)
     * Slot 2: 0x00000001 + 2 + 1 = 4 (cout=0, res!=0 -> fallthrough, CIN 1->0) */
    g_ram[0x3940] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFFFFFFFF));
    g_ram[0x3941] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000001));
    g_ram[0x3942] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xFFFFFFFF));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003940))) == IVORY_OK);
    /* cond=6 (ZERO), adder, CIN=0, enable_load_cin=1 -> 0x01068000 */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x01068000))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001777))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK);
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    /* Slot 0: 0xFFFFFFFF + 2 + 0 = 1 (cout=1, fallthrough -> CIN becomes 1) */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001000));
    assert((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);
    /* Slot 1: 1 + 2 + 1 = 4 (cout=0, fallthrough -> CIN becomes 0) */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001000));
    assert((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);
    /* Slot 2 with op2=1: 0xFFFFFFFF + 1 + 0 = 0 (cout=1, ZERO met -> branch taken, CIN becomes 1) */
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.sp.q.pointer,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001777));
    assert((cpu.alu_ctrl.bits.function_bits & 1U) == 1U);

    /* Bad non-PC target_pc traps BEFORE loading CIN (CIN=0 stays 0 despite cout=1) */
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_ALU_AND_ROTATE_CONTROL,
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x01068000))) == IVORY_OK);
    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.sp.q.pointer - 1U,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
    assert((cpu.alu_ctrl.bits.function_bits & 1U) == 0U);

    printf("PASS: test_alu_enable_load_cin_and_checksums\n");
}

static void test_alu_unify_and_loop_regressions(void) {
    IvoryCpu cpu;
    IvoryMem mem;
    MerlinBoard board;
    IvoryHalfwordInstr hw;
    IvoryWord w;
    const uint32_t k_nil_vma = UINT32_C(0xF8041200);
    const uint32_t k_t_vma = UINT32_C(0xF8041208);
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    g_ram[0x3A00] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 41U);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A00))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0U)) == IVORY_OK);
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 2U; /* ADDER */
    cpu.alu_ctrl.bits.function_bits = 3U;  /* op2_invert=0, op2_zero=1, cin=1 -> OP1 + 0 + 1 */
    hw.raw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 42U && w.q.cdr_code == IVORY_CDR_NIL);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003A01));

    /* 2. OP_BLOCK_n_READ_ALU: non-fixnum trap on mem[BAR] AND stack[ea], output_condition, deferred extension_reg */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001090));
    g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001098));

    /* 2a. Non-fixnum mem[BAR] -> IVORY_TRAP_ERROR + IVORY_REV4_USTATE_MEMORY_DATA_ERROR, BAR untouched */
    g_ram[0x3A10] = ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, k_t_vma);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A10))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 7U)) == IVORY_OK);
    cpu.extension_reg = 0x11223344U;
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 1U;
    cpu.alu_ctrl.bits.function_bits = 4U; /* BYTE DPB + set_latch */
    hw.raw = hw_enc(OP_BLOCK_1_READ_ALU, IVORY_ADDR_FP, 2U);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert(cpu.last_fault_vma == UINT32_C(0xF8003A10));
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003A10));
    assert(cpu.extension_reg == 0x11223344U);

    /* 2b. Non-fixnum stack[ea] -> IVORY_TRAP_ERROR + IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, BAR untouched */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001090));
    g_ram[0x3A11] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 99U);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A11))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, k_nil_vma)) == IVORY_OK);
    uint32_t bad_ea = (uint32_t)cpu.fp.q.pointer + 2U;
    cpu.extension_reg = 0x55667788U;
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 1U;
    cpu.alu_ctrl.bits.function_bits = 4U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == IVORY_TRAP_ERROR);
    assert(cpu.last_fault_vma == bad_ea);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003A11));
    assert(cpu.extension_reg == 0x55667788U);

    /* 2c. OP_BLOCK_1_READ_ALU output_condition (bit 22) -> T / NIL preserving stack[ea] CDR */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    g_ram[0x3A20] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 123U);
    g_ram[0x3A21] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 456U);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A20))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 123U)) == IVORY_OK);
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 0U;
    cpu.alu_ctrl.bits.function_bits = 6U;  /* BOOLE-XOR */
    cpu.alu_ctrl.bits.condition = 006U;    /* ZERO */
    cpu.alu_ctrl.bits.output_condition = 1U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_SYMBOL && w.q.pointer == k_t_vma);
    assert(w.q.cdr_code == IVORY_CDR_NORMAL);

    assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U,
                                 ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 123U)) == IVORY_OK);
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 2U, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_NIL && w.q.pointer == k_nil_vma);
    assert(w.q.cdr_code == IVORY_CDR_NIL);

    /* 2d. Condition-exception trap with BYTE DPB + set_latch must NOT mutate extension_reg */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001098));
    g_ram[0x3A22] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A22))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xDEADBEEFU)) == IVORY_OK);
    cpu.extension_reg = 0xCAFEBABEU;
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 1U;
    cpu.alu_ctrl.bits.function_bits = 4U; /* DPB + set_latch */
    cpu.alu_ctrl.bits.condition = 016U;   /* FALSE */
    cpu.alu_ctrl.bits.condition_sense = 1U; /* inverted -> always true */
    cpu.alu_ctrl.bits.enable_condition_exception = 1U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
    assert(cpu.last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_BLOCK_1_READ_ALU));
    assert(cpu.extension_reg == 0xCAFEBABEU);
    assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003A22));

    /* 3. OP_BLOCK_1_READ_TEST: %BLOCK-SEARCH-DATA-TYPE, conds 000/001/004/005 on ADD & SUB,
     *    :set-cdr-next BEFORE RESULT-CDR-LOW (017), and deferred extension_reg on trap */
    reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
    cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
    g_trap_mem[IVORY_TRAP_ERROR] =
        ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001090));
    g_ram[0x3A30] = ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8011111));
    g_ram[0x3A31] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xF8022222));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A30))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001777))) == IVORY_OK);
    assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8022222))) == IVORY_OK);
    /* BOOLE-CLR (res=0) + EQ (010): matches same DTP even with different pointers! */
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 0U;
    cpu.alu_ctrl.bits.function_bits = 0U; /* BOOLE-CLR */
    cpu.alu_ctrl.bits.condition = 010U;   /* EQ */
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001777)); /* branched! */

    /* BOOLE-SET (res=0xFFFFFFFF != 0) + EQ (010): must NOT branch even when DTP matches */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001000));
    cpu.alu_ctrl.bits.function_bits = 15U; /* BOOLE-SET */
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001000)); /* fell through; BAR incremented to 0x3A31 */

    /* Different DTP (FIXNUM vs SYMBOL) with BOOLE-CLR + EQ (010): falls through */
    cpu.alu_ctrl.bits.function_bits = 0U;
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001000));

    /* Condition codes 000/001/004/005 on ADD & SUB in OP_BLOCK_1_READ_TEST */
    static const struct {
        uint8_t fn_bits;
        uint8_t cond;
        uint32_t mem_v;
        uint32_t stk_v;
        bool expect_branch;
    } block_test_conds[] = {
        /* SUB (fn_bits=5) */
        { 5U, 000U, 0x80000000U, 0x7FFFFFFFU, true  }, /* INT32_MIN <= INT32_MAX */
        { 5U, 000U, 0x7FFFFFFFU, 0x80000000U, false },
        { 5U, 001U, (uint32_t)-5, 3U,         true  },
        { 5U, 001U, 3U,           3U,         false },
        { 5U, 004U, 0x7FFFFFFFU, 0x80000000U, true  },
        { 5U, 005U, 0x80000000U, 0x7FFFFFFFU, false },
        /* ADD (fn_bits=0) */
        { 0U, 000U, 0x40000000U, 0x40000000U, false }, /* ovf=1, sign=1 -> xsign=0, res!=0 */
        { 0U, 001U, 0x80000000U, 0x80000000U, true  }, /* ovf=1, sign=0 -> xsign=1 */
        { 0U, 004U, 0xFFFFFFFFU, 2U,          true  }, /* cout=1 */
        { 0U, 005U, 1U,          2U,          false }, /* cout=0 */
    };
    for (size_t i = 0; i < sizeof(block_test_conds) / sizeof(block_test_conds[0]); i++) {
        cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001000));
        g_ram[0x3A40] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, block_test_conds[i].mem_v);
        assert(ivory_cpu_write_internal_reg(
                   &cpu, IVORY_REG_BAR_1,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A40))) == IVORY_OK);
        assert(ivory_cpu_write_stack(&cpu, (uint32_t)cpu.sp.q.pointer,
                                     ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, block_test_conds[i].stk_v)) == IVORY_OK);
        cpu.alu_ctrl.raw = 0U;
        cpu.alu_ctrl.bits.function_class = 2U;
        cpu.alu_ctrl.bits.function_bits = block_test_conds[i].fn_bits;
        cpu.alu_ctrl.bits.condition = block_test_conds[i].cond;
        assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
        assert((cpu.pc.q.pointer == UINT32_C(0xF8001777)) == block_test_conds[i].expect_branch);
    }

    /* :set-cdr-next (bit 4 = 0x10) applied BEFORE RESULT-CDR-LOW (017) */
    g_ram[0x3A41] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0U); /* CDR_NIL = 1 -> low bit 1 */
    cpu.alu_ctrl.raw = 0U;
    cpu.alu_ctrl.bits.function_class = 0U;
    cpu.alu_ctrl.bits.function_bits = 5U; /* BOOLE-1 */
    cpu.alu_ctrl.bits.condition = 017U;   /* RESULT-CDR-LOW */
    /* Without :set-cdr-next -> low bit is 1 -> branches */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001000));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A41))) == IVORY_OK);
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001777));
    /* With :set-cdr-next (0x10) -> CDR masked to CDR_NEXT (0) BEFORE cond 017 -> falls through! */
    cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8001000));
    assert(ivory_cpu_write_internal_reg(
               &cpu, IVORY_REG_BAR_1,
               ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A41))) == IVORY_OK);
    hw.raw = hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)((IVORY_MEM_RAW_READ << 6) | 0x10U));
    assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_OK);
    assert(cpu.pc.q.pointer == UINT32_C(0xF8001000));

    /* 4. OP_P_DPB & OP_P_TAG_DPB: non-fixnum arg1 traps WTA_ARG1_FIXNUM without modifying memory */
    static const uint8_t pdpb_ops[2] = { OP_P_DPB, OP_P_TAG_DPB };
    for (size_t i = 0; i < 2U; i++) {
        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001000));
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        g_trap_mem[IVORY_TRAP_ERROR] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001090));
        IvoryWord orig = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, UINT32_C(0x13579BDF));
        g_ram[0x3A50] = orig;
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, k_nil_vma)) == IVORY_OK); /* arg1 */
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8003A50))) == IVORY_OK); /* ptr */
        hw.raw = hw_imm10(pdpb_ops[i], (uint16_t)((7U << 5) | 0U));
        assert(ivory_isa_exec_sys(&cpu, hw) == IVORY_TRAP_TAKEN);
        assert(cpu.last_trap == IVORY_TRAP_ERROR);
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 4U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
        assert(g_ram[0x3A50].raw == orig.raw); /* Memory untouched! */
    }

    /* 5. OP_LOOP_DECREMENT_TOS (0175) & OP_LOOP_INCREMENT_TOS_LESS_THAN (0375) across ALL 4 tiers
     *    (ivory_cpu_step, portable, avx512_c, avx512):
     *    5a. Trap CONTINUATION == loop branch target (on DTP_SINGLE_FLOAT, DTP_BIGNUM, INT32_MIN/INT32_MAX)
     *    5b. Offset 0 self-loop decrements/increments in place until terminating cleanly */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }
    static const char *const tiers[4] = { NULL, "portable", "avx512_c", "avx512" };

    /* 5a-i. OP_LOOP_DECREMENT_TOS trap continuation == branch target */
    const IvoryWord dec_trap_vals[3] = {
        ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x40400000)), /* 3.0f */
        ivory_make_word(IVORY_CDR_NEXT, DTP_BIGNUM,       UINT32_C(0xF8004000)),
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,       UINT32_C(0x80000000)), /* INT32_MIN */
    };
    for (size_t vi = 0; vi < 3U; vi++) {
        for (size_t ti = 0; ti < 4U; ti++) {
            IvoryDcache *dc = NULL;
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
                dc = ivory_dcache_init();
                assert(dc != NULL);
            }
            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001200));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            /* Loop instr at 0xF8001200 odd with rel -1 -> branch target is 0xF8001200 EVEN (seq next = 0xF8001201 EVEN) */
            g_ram[0x1200] = pack_pair(IVORY_CDR_NEXT,
                                      hw_imm10(OP_NO_OP, 0U),
                                      hw_imm10(OP_LOOP_DECREMENT_TOS, (uint16_t)((-1) & 0x3FF)));
            g_ram[0x1201] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
            g_ram[0x1300] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
            g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_DECREMENT_TOS] =
                ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001300));
            assert(ivory_cpu_push(&cpu, dec_trap_vals[vi]) == IVORY_OK);

            if (tiers[ti] == NULL) {
                assert(ivory_cpu_step(&cpu) == IVORY_OK);         /* NO_OP */
                assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN); /* LOOP_DECREMENT_TOS trap */
                assert(ivory_cpu_step(&cpu) == IVORY_HALTED);     /* HALT in handler */
            } else {
                assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_DECREMENT_TOS));
            assert(cpu.pc.q.pointer == UINT32_C(0xF8001300));
            assert(cpu.continuation.q.data_type == DTP_EVEN_PC);
            assert(cpu.continuation.q.pointer == UINT32_C(0xF8001200));
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    /* 5a-ii. OP_LOOP_INCREMENT_TOS_LESS_THAN trap continuation == branch target (odd PC) */
    const IvoryWord inc_trap_vals[3] = {
        ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, UINT32_C(0x3F800000)), /* 1.0f */
        ivory_make_word(IVORY_CDR_NEXT, DTP_BIGNUM,       UINT32_C(0xF8004010)),
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,       UINT32_C(0x7FFFFFFF)), /* INT32_MAX */
    };
    for (size_t vi = 0; vi < 3U; vi++) {
        for (size_t ti = 0; ti < 4U; ti++) {
            IvoryDcache *dc = NULL;
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
                dc = ivory_dcache_init();
                assert(dc != NULL);
            }
            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001202));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            /* Loop instr at 0xF8001202 even with rel -3 -> branch target is 0xF8001200 ODD (seq next = 0xF8001202 ODD) */
            g_ram[0x1202] = pack_pair(IVORY_CDR_NEXT,
                                      hw_imm10(OP_LOOP_INCREMENT_TOS_LESS_THAN, (uint16_t)((-3) & 0x3FF)),
                                      hw_imm10(OP_HALT, 0U));
            g_ram[0x1304] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
            g_trap_mem[IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_INCREMENT_TOS_LESS_THAN] =
                ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8001304));
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U)) == IVORY_OK); /* bound */
            assert(ivory_cpu_push(&cpu, inc_trap_vals[vi]) == IVORY_OK); /* counter */

            if (tiers[ti] == NULL) {
                assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
                assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
            } else {
                assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap == (IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_INCREMENT_TOS_LESS_THAN));
            assert(cpu.pc.q.pointer == UINT32_C(0xF8001304));
            assert(cpu.continuation.q.data_type == DTP_ODD_PC);
            assert(cpu.continuation.q.pointer == UINT32_C(0xF8001200));
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    /* 5b. Offset 0 self-loop (immed10 == 0) for BOTH loop opcodes across ALL 4 tiers */
    for (size_t ti = 0; ti < 4U; ti++) {
        IvoryDcache *dc = NULL;
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }

        /* OP_LOOP_DECREMENT_TOS (rel 0): 4 -> 3 -> 2 -> 1 -> 0, then HALT at odd slot */
        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001210));
        mem.dcache = dc;
        g_ram[0x1210] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_LOOP_DECREMENT_TOS, 0U),
                                  hw_imm10(OP_HALT, 0U));
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 4U)) == IVORY_OK);
        if (tiers[ti] == NULL) {
            for (uint32_t it = 0U; it < 3U; it++) {
                assert(ivory_cpu_step(&cpu) == IVORY_OK);
                assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001210));
            }
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
            assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8001210));
            assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        } else {
            assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
        }
        assert(cpu.instr_count == 5ULL);
        assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8001210));
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.sp.q.pointer, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 0U);

        /* OP_LOOP_INCREMENT_TOS_LESS_THAN (rel 0): bound=4, counter 1->2->3->4->5, then HALT at odd slot */
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }
        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8001212));
        mem.dcache = dc;
        g_ram[0x1212] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_LOOP_INCREMENT_TOS_LESS_THAN, 0U),
                                  hw_imm10(OP_HALT, 0U));
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 4U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_OK);
        if (tiers[ti] == NULL) {
            for (uint32_t it = 0U; it < 3U; it++) {
                assert(ivory_cpu_step(&cpu) == IVORY_OK);
                assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8001212));
            }
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
            assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8001212));
            assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        } else {
            assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
        }
        assert(cpu.instr_count == 5ULL);
        assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8001212));
        assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.sp.q.pointer, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 5U);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_alu_unify_and_loop_regressions\n");
}

static void test_entry_apply_forwarded_cons_lockstep(void) {
    /*
     * Regression test for ENTRY-REST-ACCEPTED / PULL-APPLY-ARGS across
     * DTP_ELEMENT_FORWARD -> CDR_NORMAL / CDR_NEXT and DTP_ONE_Q_FORWARD cells
     * (reproducing Graphic Editor GRAPHICS::SOME-POINT-INSIDE-TRIANGLE-P where
     * RPLACD converted a CDR-coded polygon vertex cell into DTP_ELEMENT_FORWARD).
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    static const char *const tiers[4] = { NULL, "portable", "avx512_c", "avx512" };

    for (size_t ti = 0U; ti < 4U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }

        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        /* Case A: 6-arg + &rest (min=8, max=8), element 5 is DTP_ELEMENT_FORWARD ->
         * 2-word CDR_NORMAL cons cell (166 . tail_list) where tail_list = 0xF8003020. */
        const uint32_t fn_vma   = UINT32_C(0xF8001300);
        const uint32_t list_vma = UINT32_C(0xF8003000);
        const uint32_t fwd_vma  = UINT32_C(0xF8003006);
        const uint32_t tail_vma = UINT32_C(0xF8003020);

        reset_test_env(&cpu, &mem, &board, fn_vma);
        mem.dcache = dc;

        /* Callee at 0xF8001300: ENTRY-REST-ACCEPTED min=8 max=8; +1: PUSH-NIL; +2: HALT */
        g_ram[0x1300] = pack_entry(OP_ENTRY_REST_ACCEPTED, 8U, 8U);
        g_ram[0x1301] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_ZEROP, IVORY_ADDR_IMMEDIATE, 1U), 0U);
        g_ram[0x1302] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* CDR-coded list at 0xF8003000: [264, 152, 278, 138, 292, ELEM_FWD->0xF8003006] */
        g_ram[0x3000] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 264U);
        g_ram[0x3001] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 152U);
        g_ram[0x3002] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 278U);
        g_ram[0x3003] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 138U);
        g_ram[0x3004] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 292U);
        g_ram[0x3005] = ivory_make_word(IVORY_CDR_NIL,  DTP_ELEMENT_FORWARD, fwd_vma);
        /* Out-of-line 2-word cons cell at 0xF8003006..0xF8003007: (166 . tail_vma) */
        g_ram[0x3006] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 166U);
        g_ram[0x3007] = ivory_make_word(IVORY_CDR_NIL,    DTP_LIST,   tail_vma);
        /* Tail list at 0xF8003020: (999) */
        g_ram[0x3020] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 999U);

        /* Set up callee frame right after FINISH-CALL-N-APPLY nargs=1 (apply list at FP+2) */
        uint32_t fp_vma = (uint32_t)cpu.fp.q.pointer;
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, list_vma)) == IVORY_OK);
        cpu.lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fp_vma + 2U);
        cpu.cr.bits.argument_size = 2U;
        cpu.cr.bits.apply = 1U;

        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
            assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == fn_vma + 2U);
            assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        } else {
            assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
        }

        assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == fn_vma + 2U);
        assert(cpu.cr.bits.argument_size == 8U);
        assert(cpu.cr.bits.apply == 1U);
        assert((uint32_t)cpu.lp.q.pointer == fp_vma + 8U);
        assert((uint32_t)cpu.sp.q.pointer == fp_vma + 8U);

        static const uint32_t want_args[6] = { 264U, 152U, 278U, 138U, 292U, 166U };
        IvoryWord w = {0};
        for (uint32_t i = 0U; i < 6U; i++) {
            assert(ivory_cpu_read_stack(&cpu, fp_vma + 2U + i, &w) == IVORY_OK);
            assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == want_args[i]);
        }
        /* FP+8 (LP+0 = &rest COORDS) MUST be DTP_LIST tail_vma (NOT fixnum 166!) */
        assert(ivory_cpu_read_stack(&cpu, fp_vma + 8U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_LIST && w.q.pointer == tail_vma);
        assert(w.q.cdr_code == IVORY_CDR_NIL);

        /* Case B: DTP_ELEMENT_FORWARD -> CDR_NEXT cell & DTP_ONE_Q_FORWARD CAR value */
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }
        const uint32_t fn2_vma   = UINT32_C(0xF8001310);
        const uint32_t list2_vma = UINT32_C(0xF8003100);
        const uint32_t oqf_val   = UINT32_C(0xF8003140);
        const uint32_t fwd2_vma  = UINT32_C(0xF8003150);

        reset_test_env(&cpu, &mem, &board, fn2_vma);
        mem.dcache = dc;

        /* Callee at 0xF8001310: ENTRY-REST-ACCEPTED min=5 max=5 (3 fixed args + &rest) */
        g_ram[0x1310] = pack_entry(OP_ENTRY_REST_ACCEPTED, 5U, 5U);
        g_ram[0x1311] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_ZEROP, IVORY_ADDR_IMMEDIATE, 1U), 0U);
        g_ram[0x1312] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* Element 0: ONE_Q_FORWARD -> 0xF8003140 (value 111), CDR_NEXT -> 0xF8003101
         * Element 1: ELEMENT_FORWARD -> 0xF8003150 (value 222, CDR_NEXT -> 0xF8003151)
         * Element 2 at 0xF8003151: value 333, CDR_NIL (so &rest must be NIL via +1 PUSH-NIL) */
        g_ram[0x3100] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD,   oqf_val);
        g_ram[0x3101] = ivory_make_word(IVORY_CDR_NIL,  DTP_ELEMENT_FORWARD, fwd2_vma);
        g_ram[0x3102] = ivory_make_word(IVORY_CDR_NIL,  DTP_FIXNUM,          9999U); /* decoy */
        g_ram[0x3140] = ivory_make_word(IVORY_CDR_NIL,  DTP_FIXNUM,          111U);
        g_ram[0x3150] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,          222U);
        g_ram[0x3151] = ivory_make_word(IVORY_CDR_NIL,  DTP_FIXNUM,          333U);

        fp_vma = (uint32_t)cpu.fp.q.pointer;
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, list2_vma)) == IVORY_OK);
        cpu.lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fp_vma + 2U);
        cpu.cr.bits.argument_size = 2U;
        cpu.cr.bits.apply = 1U;

        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
            assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == fn2_vma + 1U);
            assert(ivory_cpu_step(&cpu) == IVORY_OK); /* ZEROP 1 -> pushes NIL */
            assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        } else {
            assert(ivory_cpu_run(&cpu, 10U, 0U, false) == IVORY_HALTED);
        }

        assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == fn2_vma + 2U);
        assert(cpu.cr.bits.argument_size == 5U);
        assert(cpu.cr.bits.apply == 0U);
        assert((uint32_t)cpu.lp.q.pointer == fp_vma + 5U);
        assert((uint32_t)cpu.sp.q.pointer == fp_vma + 5U);

        assert(ivory_cpu_read_stack(&cpu, fp_vma + 2U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 111U);
        assert(ivory_cpu_read_stack(&cpu, fp_vma + 3U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 222U);
        assert(ivory_cpu_read_stack(&cpu, fp_vma + 4U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_FIXNUM && w.q.pointer == 333U);
        assert(ivory_cpu_read_stack(&cpu, fp_vma + 5U, &w) == IVORY_OK);
        assert(w.q.data_type == DTP_NIL);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_entry_apply_forwarded_cons_lockstep\n");
}

static void test_phase_a_lockstep_regressions(void) {
    /*
     * Phase A multi-engine lockstep regressions across all 4 tiers
     * (step oracle, portable, avx512_c, avx512):
     *   1. PHT1.transport_trap == 1 code page: packed instructions and non-oldspace
     *      fullwords execute at full speed; oldspace pointer fullwords (both zone and
     *      ephemeral oldspace) raise IVORY_TRAP_TRANSPORT with exact fault_vma == pc_vma
     *      and memory_data == instr_word; flipping 0016/0017 immediately invalidates
     *      cached decodes and changes trap behavior.
     *   2. Non-MMIO physical-RAM BAR writes/reads + BAR/ALU-CONTROL internal reg writes
     *      do NOT flush timers on every instruction, while MMIO physical-address writes
     *      outside RAM DO sync timers.
     *   3. Self-modifying code on a cached code page invalidates dcache + asm_l0 via
     *      dcache->inval_epoch and executes the newly written instruction identically.
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    static const char *const tiers[4] = { NULL, "portable", "avx512_c", "avx512" };

    /* ----------------------------------------------------------------------
     * Case 1: PHT1.transport_trap == 1 code page + live 0016/0017 oldspace flip
     * ---------------------------------------------------------------------- */
    IvoryCpu  ref_cpu;
    IvoryWord ref_tos = {0};
    uint64_t  ref_ticks = 0U;
    memset(&ref_cpu, 0, sizeof(ref_cpu));

    for (size_t ti = 0U; ti < 4U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        /* Mapped code page in Zone 0: vma = 0x00002600 (vpn = 0x26, ppn = 0x26) */
        const uint32_t code_vma = UINT32_C(0x00002600);
        const uint32_t code_vpn = code_vma >> IVORY_PAGE_OFFSET_BITS;
        reset_test_env(&cpu, &mem, &board, code_vma);
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        /* Initially Zone 5 is oldspace; ephemeral level 3 half 1 (0x0460_0000) is oldspace */
        cpu.zone_oldspace = (1U << 5);
        cpu.ephemeral_oldspace = (1U << 3); /* level 3: bit=1 -> half 1 is oldspace */

        /* Transport trap handler at 0xF8002700: HALT */
        g_trap_mem[IVORY_TRAP_TRANSPORT] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8002700));
        g_ram[0x2700] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* Code on transport_trap=1 page 0x26:
         *  0x2600: packed PUSH imm 10 | ADD imm 5             -> TOS=15 (packed never traps!)
         *  0x2601: fullword DTP_FIXNUM 100 (non-pointer)      -> TOS=100
         *  0x2602: fullword DTP_LIST -> Zone 4 (non-oldspace) -> executes normally!
         *  0x2603: fullword DTP_SYMBOL -> Zone 0 lvl 3 half 0 -> non-oldspace (half 1 is old)!
         *  0x2604: packed PUSH imm (1<<4) | WRITE_INTERNAL_REG 0017 (zone_oldspace = Zone 4!)
         *  0x2605: packed BRANCH -6 -> 0x2602 EVEN (re-fetches 0x2602, NOW Zone 4 is oldspace -> TRAP!)
         */
        g_ram[0x2600] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 5U));
        g_ram[0x2601] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 100U);
        g_ram[0x2602] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (4U << 27) | 0x123U);
        g_ram[0x2603] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, (0U << 26) | (3U << 21) | 0x55U);
        g_ram[0x2604] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, (1U << 4)),
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, 0017U));
        /* At 0x2605 EVEN, rel = -6 halfwords -> 0x2602 EVEN */
        g_ram[0x2605] = pack_pair(IVORY_CDR_JUMP,
                                  hw_imm10(OP_BRANCH, (uint16_t)((-6) & 0x3FF)),
                                  0U);

        IvoryMapCacheEntry *mc = &mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        mc->valid = true;
        mc->vpn = code_vpn;
        mc->ppn = code_vpn;
        mc->transport_trap = true;

        if (tiers[ti] == NULL) {
            bool saw_tt = false;
            for (uint32_t s = 0U; s < 50U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_TRAP_TAKEN || st == IVORY_HALTED);
                if (st == IVORY_TRAP_TAKEN && cpu.last_trap == IVORY_TRAP_TRANSPORT) {
                    assert(cpu.memory_data.raw == g_ram[0x2602].raw);
                    saw_tt = true;
                }
            }
            assert(cpu.halted && saw_tt);
        } else {
            assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
            assert(cpu.memory_data.raw == g_ram[0x2602].raw);
        }

        assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
        assert(cpu.last_fault_vma == UINT32_C(0x00002602));
        assert(cpu.pc.q.pointer == UINT32_C(0xF8002700));
        assert(cpu.zone_oldspace == (1U << 4));

        if (ti == 0U) {
            ref_cpu = cpu;
            ref_tos = ivory_cpu_tos(&cpu);
            ref_ticks = g_stub_merlin_ticks;
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.cycle_count == ref_cpu.cycle_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
            assert(ivory_cpu_tos(&cpu).raw == ref_tos.raw);
            assert(g_stub_merlin_ticks == ref_ticks);
        }

        /* Case 1b: Ephemeral oldspace flip via 0016 (level 3 half 0 becomes oldspace -> traps at 0x2603) */
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }
        reset_test_env(&cpu, &mem, &board, code_vma);
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu.zone_oldspace = 0U;
        cpu.ephemeral_oldspace = (1U << 3); /* level 3: half 1 oldspace -> half 0 safe */

        g_trap_mem[IVORY_TRAP_TRANSPORT] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8002700));
        g_ram[0x2700] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        g_ram[0x2600] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2601] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, (0U << 26) | (3U << 21) | 0x55U);
        /* Flip ephemeral_oldspace = 0 so half 0 becomes oldspace! */
        g_ram[0x2602] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, 0016U));
        /* At 0x2603 EVEN, rel = -4 -> 0x2601 EVEN (now traps!) */
        g_ram[0x2603] = pack_pair(IVORY_CDR_JUMP,
                                  hw_imm10(OP_BRANCH, (uint16_t)((-4) & 0x3FF)),
                                  0U);

        mc = &mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        mc->valid = true;
        mc->vpn = code_vpn;
        mc->ppn = code_vpn;
        mc->transport_trap = true;

        if (tiers[ti] == NULL) {
            bool saw_tt = false;
            for (uint32_t s = 0U; s < 50U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_TRAP_TAKEN || st == IVORY_HALTED);
                if (st == IVORY_TRAP_TAKEN && cpu.last_trap == IVORY_TRAP_TRANSPORT) {
                    assert(cpu.memory_data.raw == g_ram[0x2601].raw);
                    saw_tt = true;
                }
            }
            assert(cpu.halted && saw_tt);
        } else {
            assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
            assert(cpu.memory_data.raw == g_ram[0x2601].raw);
        }
        assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
        assert(cpu.last_fault_vma == UINT32_C(0x00002601));
        assert(cpu.ephemeral_oldspace == 0U);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* ----------------------------------------------------------------------
     * Case 2: Non-MMIO physical-RAM BAR writes/reads vs MMIO BAR writes/reads
     *         (verifies Wave 1.2 timer-batching without spurious merlin_tick!)
     * ---------------------------------------------------------------------- */
    for (size_t ti = 0U; ti < 4U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002800));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        g_stub_us_until_timer_irq = UINT64_MAX;

        /* Program: set BAR1 = DTP_PHYSICAL_ADDRESS 0x00003400 (plain RAM!),
         * write 8 words via BLOCK-1-WRITE, write ALU-CONTROL, read back via BLOCK-1-READ. */
        g_ram[0x2800] = ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, UINT32_C(0x00003400));
        g_ram[0x2801] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U));
        g_ram[0x2802] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                  hw_enc(OP_NO_OP, 0U, 0U));
        for (uint32_t i = 0U; i < 8U; i++) {
            g_ram[0x2803U + i] = pack_pair(IVORY_CDR_NEXT,
                                           hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, (uint8_t)(10U + i)),
                                           hw_enc(OP_NO_OP, 0U, 0U));
        }
        /* Reset BAR1 to 0x00003400 and read 1st word back */
        g_ram[0x280B] = ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, UINT32_C(0x00003400));
        g_ram[0x280C] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                  hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        g_ram[0x280D] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                assert(ivory_cpu_step(&cpu) != IVORY_ERR_UNIMPLEMENTED_OPCODE);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
            /* All 24 instructions fit in a single timer batch -> at most 1 merlin_tick call! */
            assert(g_stub_merlin_calls <= 1U);
        }
        assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 10U);
        for (uint32_t i = 0U; i < 8U; i++) {
            assert(g_ram[0x3400U + i].q.pointer == (10U + i));
        }

        /* Now test MMIO-like physical address OUTSIDE RAM (0x00040100 in g_trap_mem):
         * must flush timers (need_sync) and still match exact state across all tiers! */
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }
        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002820));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        g_stub_us_until_timer_irq = UINT64_MAX;

        /* 4 NO_OPs (= 1 us) then physical-address write to 0x00040100 (outside RAM!), then 4 NO_OPs, HALT */
        g_ram[0x2820] = ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, UINT32_C(0x00040100));
        g_ram[0x2821] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                  hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2822] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2823] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                  hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 77U));
        g_ram[0x2824] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2825] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2826] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 50U && !cpu.halted; s++) {
                (void)ivory_cpu_step(&cpu);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
            /* At least 2 timer flushes: one at MMIO BLOCK-1-WRITE, one at HALT/exit! */
            assert(g_stub_merlin_calls >= 2U);
        }
        assert(g_trap_mem[0x0100].q.pointer == 77U);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* ----------------------------------------------------------------------
     * Case 3: Self-modifying code on cached code page invalidates dcache + asm_l0
     * ---------------------------------------------------------------------- */
    for (size_t ti = 0U; ti < 4U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002900));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* Pre-store replacement instruction word at 0xF8003500: PUSH imm 42 | HALT */
        g_ram[0x3500] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 42U),
                                  hw_imm10(OP_HALT, 0U));

        /* Code on page 0x29:
         *  0x2900: PUSH imm 1 | ADD imm 2 (warms page 0x29 in dcache + asm_l0!)
         *  0x2901: fullword DTP_LOCATIVE 0xF8003500 -> BAR2 (source of new instruction)
         *  0x2902: WRITE_INTERNAL_REG BAR2 | BLOCK-2-READ RAW_READ (pushes replacement word)
         *  0x2903: fullword DTP_LOCATIVE 0xF8002905 -> BAR1 (target inside CURRENT code page!)
         *  0x2904: WRITE_INTERNAL_REG BAR1 | BLOCK-1-WRITE SP|0 (overwrites 0x2905 in-place!)
         *  0x2905: initially PUSH imm 99 | HALT -> MUST execute new PUSH imm 42 | HALT!
         */
        g_ram[0x2900] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 1U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 2U));
        g_ram[0x2901] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003500));
        g_ram[0x2902] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_2),
                                  hw_imm10(OP_BLOCK_2_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        g_ram[0x2903] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8002905));
        g_ram[0x2904] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                  hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U));
        g_ram[0x2905] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                                  hw_imm10(OP_HALT, 0U));

        uint64_t inv_before = dc ? dc->inval_epoch : 0U;
        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 50U && !cpu.halted; s++) {
                (void)ivory_cpu_step(&cpu);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
            assert(dc->inval_epoch > inv_before);
        }
        assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 42U);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_phase_a_lockstep_regressions\n");
}

static void test_phase_b_asm_waves_lockstep(void) {
    /*
     * Phase B 6-tier lockstep suite (step, portable, avx2_c, avx2, avx512_c, avx512)
     * verifying Wave 2.3 & Wave 3.2 ASM handlers against the single-step C oracle:
     *   - Wave 3.2 specialized PUSH/POP/MOVEM (FP, LP, SP_IDX, IMM, SP_POP) + split
     *     branch-conds (0060..0077) + JUMP (with cleanup_in_progress)
     *   - Wave 2.3 BLOCK-0..3-WRITE (signed imm), BLOCK-0..3-READ, BLOCK-0..3-READ-TEST
     *     (Boolean & Adder conds, memory_data before set_cdr_next, set_cdr_next before
     *     RESULT-CDR-LOW, BAR unchanged on branch taken, self-modifying bailout)
     *   - READ/WRITE-INTERNAL-REGISTER (BAR 33-bit tag stripping, ALU-CONTROL, EXTENSION-REG,
     *     MEMORY-DATA, FP/LP/SP, scratchpads, PHT_BASE/MASK bailout)
     *   - MEMORY-READ / MEMORY-WRITE (signed imm)
     *   - EQL / EQL-NO-POP, LOGAND/IOR/XOR, LOGTEST/NO-POP, LSH, ASH (incl. INT32_MIN shift
     *     count & overflow trap), POINTER-DIFFERENCE, PUSH-N-NILS (0/1/5/16/20)
     *   - CHAR-LDB, DPB, P-LDB, P-DPB (incl. memory_data == old_word)
     *   - LOOP-DEC-TOS & LOOP-INC-TOS-LT (normal + delta==0 + overflow trap)
     *   - Widened RETURN-SINGLE (scratchpad, BAR, DISP_MULTIPLE, atomic 1-hop DISP_RETURN)
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    static const char *const tiers[7] = {
        NULL, "portable", "avx2_c", "avx2", "avx512_c", "avx512", "jit"
    };

    /* ----------------------------------------------------------------------
     * Subtest 1: Bitwise/shift/EQL/byte/PUSH-N-NILS/BAR/MEMORY/BLOCK/specialized
     *            PUSH-POP-MOVEM/split-branches/POINTER-DIFFERENCE
     * ---------------------------------------------------------------------- */
    IvoryCpu  ref_cpu;
    IvoryWord ref_ram_snap[16];
    IvoryWord ref_stk[32];
    uint32_t  ref_stk_n = 0U;
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_ram_snap, 0, sizeof(ref_ram_snap));
    memset(ref_stk, 0, sizeof(ref_stk));

    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002A00));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* Seed RAM at 0x3600..0x360F */
        g_ram[0x3600] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0x12345678));
        g_ram[0x3601] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00000055));
        g_ram[0x3602] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, UINT32_C(0x00ABCDEF));

        uint32_t pc = 0x2A00U;
        /* PUSH-N-NILS 5, then PUSH imm 0x5A, POP LP|1, PUSH LP|1, MOVEM LP|2 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH_N_NILS, IVORY_ADDR_IMMEDIATE, 5U),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x5AU));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_POP, IVORY_ADDR_LP, 1U),
                                hw_enc(OP_PUSH, IVORY_ADDR_LP, 1U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_MOVEM, IVORY_ADDR_LP, 2U),
                                hw_enc(OP_LOGAND, IVORY_ADDR_IMMEDIATE, 0x0FU)); /* 0x5A & 0x0F = 0x0A */
        /* LOGIOR 0x30 -> 0x3A, LOGXOR 0x0F -> 0x35 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_LOGIOR, IVORY_ADDR_IMMEDIATE, 0x30U),
                                hw_enc(OP_LOGXOR, IVORY_ADDR_IMMEDIATE, 0x0FU));
        /* LOGTEST-NO-POP 0x20 -> pushes T (TOS=T, NOS=0x35), LOGTEST 0x08 -> NIL (pops 0x35?)
         * Wait: LOGTEST pops TOS=T -> non-fixnum! So POP LP|3 first, then LOGTEST on 0x35! */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_LOGTEST_NO_POP, IVORY_ADDR_IMMEDIATE, 0x20U),
                                hw_enc(OP_POP, IVORY_ADDR_LP, 3U)); /* LP|3 = T, TOS = 0x35 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_LOGTEST, IVORY_ADDR_IMMEDIATE, 0x08U), /* 0x35 & 8 == 0 -> NIL */
                                hw_enc(OP_POP, IVORY_ADDR_LP, 4U)); /* LP|4 = NIL */
        /* LSH +4 and -2, ASH -1 and +3 (signed immediate!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x15U),
                                hw_enc(OP_LSH, IVORY_ADDR_IMMEDIATE, 4U)); /* 0x150 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_LSH, IVORY_ADDR_IMMEDIATE, (uint8_t)-2), /* 0x54 */
                                hw_enc(OP_ASH, IVORY_ADDR_IMMEDIATE, (uint8_t)-1)); /* 0x2A */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_ASH, IVORY_ADDR_IMMEDIATE, 3U), /* 0x150 */
                                hw_enc(OP_EQL_NO_POP, IVORY_ADDR_IMMEDIATE, 0x15U)); /* NIL (0x150 != 0x15) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_BRANCH_FALSE, 0U, 2U), /* taken: skip odd slot? rel +2 from EVEN -> EVEN next word! */
                                hw_imm10(OP_HALT, 0U));
        /* EQL TOS with LP|1 (0x5A) -> NIL; PUSH 0x5A; EQL LP|1 -> T */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_EQL, IVORY_ADDR_LP, 1U),
                                hw_enc(OP_POP, IVORY_ADDR_LP, 0U)); /* LP|0 = NIL */
        /* CHAR-LDB (size=4 [3<<5], pos=4 -> rot=(32-4)&31=28) on DTP_CHARACTER 0x1234 -> 3 */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CHARACTER, 0x1234U);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_CHAR_LDB, (uint16_t)((3U << 5) | 28U)), /* 3 */
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x7FU));
        /* DPB size=4 (3<<5), pos=8 -> rot=24: deposit 3 into 0x7F at bit 8 -> 0x37F */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_DPB, (uint16_t)((3U << 5) | 24U)),
                                hw_enc(OP_POP, IVORY_ADDR_LP, 1U)); /* LP|1 = 0x37F */
        /* P-LDB & P-DPB on 0xF8003600 (0x12345678, CDR_NIL): read byte[15:8]=0x56, deposit 0xAB into [15:8] */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003600));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_P_LDB, (uint16_t)((7U << 5) | 24U)), /* 0x56 */
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xABU));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003600));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_P_DPB, (uint16_t)((7U << 5) | 24U)), /* mem[0x3600] = 0x1234AB78, CDR_NIL preserved */
                                hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_MEMORY_DATA)); /* pushes old word 0x12345678 */
        /* BAR1 33-bit tag stripping: write DTP_COMPILED_FUNCTION 0xF8003600 -> reads back as DTP_LOCATIVE! */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_COMPILED_FUNCTION, UINT32_C(0xF8003600));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_BAR_1));
        /* BLOCK-1-WRITE signed immediate -3 to 0x3600 -> BAR1 becomes 0x3601; MEMORY-WRITE signed -7 to 0x3603 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, (uint8_t)-3),
                                hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6))); /* reads 0x3601=0x55, BAR1=0x3602 */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003603));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_MEMORY_WRITE, IVORY_ADDR_IMMEDIATE, (uint8_t)-7),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U));
        /* MEMORY-READ RAW_READ from 0xF8003603 -> -7 */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003603));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_MEMORY_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)),
                                hw_enc(OP_POINTER_DIFFERENCE, IVORY_ADDR_SP, 255U)); /* (-7) - (-7) == 0 */
        /* Scratchpad write/read (#o1020) + BAR1 BLOCK-1-READ-TEST:
         * 0x3602 has CDR_NORMAL (2, low bit 0) -> with cond 017 (RESULT-CDR-LOW) + set-cdr-next=0: falls through (BAR1 -> 0x3603)!
         * 0x3603 has -7 (CDR_NEXT=0); set 0x3604 = CDR_NIL(1) -> branches and leaves BAR1 at 0x3604! */
        g_ram[0x3604] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x77U);
        /* ALU-CONTROL: BOOLE-1 (fn_class=0, fn_bits=5), cond=017 (RESULT-CDR-LOW) -> (017<<16)|(5<<10) = 0x000F1400 */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, UINT32_C(0x000F1400));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003604));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U)); /* op2 */
        /* Push branch target (pc + 3 -> HALT_OK), push op2, run BLOCK-1-READ-TEST -> branches! */
        uint32_t branch_target = pc + 3U;
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8000000) | branch_target);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        /* Skipped trap/sentinel if branch failed */
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xEEU), 0U);
        /* branch_target: write/read scratchpad 01020, PUSH-N-NILS 20 (>16 slow path), HALT */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x42U),
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, 01020U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_READ_INTERNAL_REGISTER, 01020U),
                                hw_imm10(OP_HALT, 0U));

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 200U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 200U, 0U, false) == IVORY_HALTED);
        }

        /* Sanity check key results */
        assert(cpu.bar[1].q.data_type == DTP_LOCATIVE && cpu.bar[1].q.pointer == UINT32_C(0xF8003604)); /* NOT incremented on branch taken! */
        assert(cpu.scratchpad[01020U - 01000U].q.pointer == 0x42U);
        assert(g_ram[0x3600].q.pointer == (uint32_t)(int32_t)-3);
        assert(g_ram[0x3603].q.pointer == (uint32_t)(int32_t)-7);
        assert(ivory_cpu_tos(&cpu).q.pointer == 0x42U);

        uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 32U);

        if (ti == 0U) {
            ref_cpu = cpu;
            memcpy(ref_ram_snap, &g_ram[0x3600], sizeof(ref_ram_snap));
            ref_stk_n = nstk;
            for (uint32_t k = 0U; k < nstk; k++) {
                assert(ivory_cpu_read_stack(&cpu, fp_v + k, &ref_stk[k]) == IVORY_OK);
            }
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.cycle_count == ref_cpu.cycle_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
            assert(cpu.alu_ctrl.raw == ref_cpu.alu_ctrl.raw);
            assert(cpu.bar[1].raw == ref_cpu.bar[1].raw);
            /* On ti>0 (cached fetch), memory_data holds last data/block read (g_ram[0x3604]) */
            assert(cpu.memory_data.raw == g_ram[0x3604].raw);
            assert(memcmp(ref_ram_snap, &g_ram[0x3600], sizeof(ref_ram_snap)) == 0);
            assert(nstk == ref_stk_n);
            for (uint32_t k = 0U; k < nstk; k++) {
                IvoryWord w = {0};
                assert(ivory_cpu_read_stack(&cpu, fp_v + k, &w) == IVORY_OK);
                assert(w.raw == ref_stk[k].raw);
            }
        }
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* ----------------------------------------------------------------------
     * Subtest 2: Widened RETURN-SINGLE (DISP_RETURN 1-hop chain + DISP_MULTIPLE
     *            + scratchpad/BAR operand) + JUMP (cleanup_in_progress) +
     *            ASH overflow trap + INT32_MIN shift count
     * ---------------------------------------------------------------------- */
    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002B00));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* Top caller at 0x2B00 calls middle at 0x2B10 (disp=VALUE=1), then calls leaf at 0x2B20 (disp=MULTIPLE=3), HALT */
        g_ram[0x2B00] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002B10));
        g_ram[0x2B01] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 77U),
                                  hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U)); /* disp=VALUE, 1 arg */
        g_ram[0x2B02] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002B20));
        g_ram[0x2B03] = pack_pair(IVORY_CDR_NEXT,
                                  hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 1U), /* disp=MULTIPLE, 0 args */
                                  hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 1U));
        g_ram[0x2B04] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_ADD, IVORY_ADDR_SP, 0U), /* 77 + 88 = 165 */
                                  hw_imm10(OP_HALT, 0U));

        /* Middle at 0x2B10: tail-calls leaf2 at 0x2B30 with disp=RETURN (2)! */
        g_ram[0x2B10] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2B11] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002B30));
        g_ram[0x2B12] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 2U)); /* disp=RETURN! */

        /* Leaf2 at 0x2B30: returns FP|2 via scratchpad 01021 using RETURN-SINGLE (hits DISP_RETURN 1-hop!) */
        g_ram[0x2B30] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2B31] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_WRITE_INTERNAL_REGISTER, 01021U));
        g_ram[0x2B32] = pack_pair(IVORY_CDR_JUMP,
                                  hw_imm10(OP_RETURN_SINGLE, 01021U), /* scratchpad + DISP_RETURN! */
                                  0U);

        /* Leaf at 0x2B20: uses JUMP (with CDR=0) to 0x2B24, then RETURN-SINGLE TOS into DISP_MULTIPLE! */
        g_ram[0x2B20] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
        g_ram[0x2B21] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8002B24));
        g_ram[0x2B22] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U), 0U);
        g_ram[0x2B23] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        g_ram[0x2B24] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 88U),
                                  hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS)); /* DISP_MULTIPLE! */

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                (void)ivory_cpu_step(&cpu);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
        }
        assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 165U);
        if (ti == 0U) {
            ref_cpu = cpu;
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
        }

        /* Subtest 2b: ASH left-shift overflow traps identically across all 6 tiers */
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
            dc = ivory_dcache_init();
            assert(dc != NULL);
        }
        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002B40));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        uint32_t ash_trap_vec = IVORY_TRAP_ARITH_EXCEPTION_BASE + (((uint32_t)OP_ASH & 0x1FU) << 6);
        g_trap_mem[ash_trap_vec] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002B80));
        g_ram[0x2B80] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        g_ram[0x2B40] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, UINT32_C(0x40000000));
        g_ram[0x2B41] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_ASH, IVORY_ADDR_IMMEDIATE, 1U), /* overflows signed 32-bit! */
                                  hw_imm10(OP_HALT, 0U));
        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
            assert(ivory_cpu_step(&cpu) == IVORY_TRAP_TAKEN);
            assert(ivory_cpu_step(&cpu) == IVORY_HALTED);
        } else {
            assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
        }
        assert(cpu.last_trap == (IvoryTrapVector)ash_trap_vec);
        assert(cpu.pc.q.pointer == UINT32_C(0xF8002B80));

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_phase_b_asm_waves_lockstep\n");
}

static void test_option_a_call_return_sys_asm_lockstep(void) {
    /*
     * Stage 1 Option A 6-tier lockstep suite (step, portable, avx2_c, avx2, avx512_c, avx512):
     *   - OP_START_CALL (COMPILED_FUNCTION, EVEN_PC, ODD_PC, 1-hop SYMBOL, LEXICAL_CLOSURE)
     *   - OP_RETURN_MULTIPLE (0, 1, 3, 8 vals across DISP_EFFECT/VALUE/MULTIPLE + 1-hop DISP_RETURN,
     *     both immediate and SP-pop count)
     *   - Widened OP_RETURN_SINGLE (3-hop DISP_RETURN chain + same-page stack-cache underflow refill)
     *   - OP_STORE_CONDITIONAL (match + mismatch + CDR preservation)
     *   - OP_BLOCK_1_READ (RAW_READ / BIND_READ / BIND_READ_NO_MONITOR, no_inc, set_cdr_next)
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    static const char *const tiers[7] = {
        NULL, "portable", "avx2_c", "avx2", "avx512_c", "avx512", "jit"
    };

    IvoryCpu  ref_cpu;
    IvoryWord ref_stk[64];
    uint32_t  ref_stk_n = 0U;
    IvoryWord ref_ram[16];
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_stk, 0, sizeof(ref_stk));
    memset(ref_ram, 0, sizeof(ref_ram));

    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002C00));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* Seed Symbol at 0xF8003800: +2 function cell = DTP_COMPILED_FUNCTION 0xF8002D40 */
        g_ram[0x3802] = ivory_make_word(IVORY_CDR_NEXT, DTP_COMPILED_FUNCTION, UINT32_C(0xF8002D40));
        /* Seed Lexical Closure at 0xF8003810: [env=700, fn=DTP_COMPILED_FUNCTION 0xF8002D50] */
        g_ram[0x3810] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 700U);
        g_ram[0x3811] = ivory_make_word(IVORY_CDR_NEXT, DTP_COMPILED_FUNCTION, UINT32_C(0xF8002D50));
        /* Seed CAS / BLOCK_1_READ test cells at 0xF8003820..0xF8003823 */
        g_ram[0x3820] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 1234U);
        g_ram[0x3821] = ivory_make_word(IVORY_CDR_NORMAL, DTP_NULL, 0U);
        g_ram[0x3822] = ivory_make_word(IVORY_CDR_NIL, DTP_EXTERNAL_VALUE_CELL_POINTER, UINT32_C(0xF8003820));

        /* Main program at 0xF8002C00 */
        uint32_t pc = 0x2C00U;
        /* 1. OP_START_CALL via DTP_COMPILED_FUNCTION -> 0x2D00 (returns 3 vals via RETURN_MULTIPLE imm 3, DISP_MULTIPLE) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_COMPILED_FUNCTION, UINT32_C(0xF8002D00));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 2U), /* DISP_MULTIPLE, 1 arg */
                                hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 3U));
        /* 2. OP_START_CALL via DTP_EVEN_PC -> 0x2D10 (returns 0 vals via RETURN_MULTIPLE imm 0, DISP_VALUE -> NIL) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8002D10));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0U),
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 1U)); /* DISP_VALUE, 0 args */
        /* 3. OP_START_CALL via DTP_ODD_PC -> 0x2D20:ODD (returns 8 vals via SP-pop RETURN_MULTIPLE -> DISP_EFFECT) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ODD_PC, UINT32_C(0xF8002D20));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0U),
                                hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U)); /* DISP_EFFECT, 0 args */
        /* 4. OP_START_CALL via 1-hop DTP_SYMBOL (0xF8003800) -> 0x2D40 (returns 1 val via RETURN_MULTIPLE imm 1, DISP_VALUE) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, UINT32_C(0xF8003800));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 55U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 5. OP_START_CALL via DTP_LEXICAL_CLOSURE (0xF8003810) -> 0x2D50 (adds env=700 + arg=7 = 707) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LEXICAL_CLOSURE, UINT32_C(0xF8003810));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_START_CALL, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 7U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 6. 3-hop DISP_RETURN chain (0x2D60 -> 0x2D70 -> 0x2D80) ending in DISP_MULTIPLE via widened RETURN_SINGLE */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002D60));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 91U),
                                hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 2U)); /* DISP_MULTIPLE */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 1U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 7. 1-hop DISP_RETURN + RETURN_MULTIPLE (0x2D90 -> 0x2D00) into DISP_MULTIPLE */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002D90));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 20U),
                                hw_imm10(OP_FINISH_CALL_N, (3U << 8) | 2U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_TAKE_VALUES, IVORY_ADDR_IMMEDIATE, 2U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 8. Same-page stack-cache underflow refill on RETURN_SINGLE (0x2DA0 spills sc_lower past caller FP!) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002DA0));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 1U), /* DISP_VALUE */
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 9. STORE_CONDITIONAL match (1234 -> 5678, CDR_NIL preserved) then mismatch (1234 -> 9999 fails -> NIL) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003820));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 1234U);
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 5678U);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_STORE_CONDITIONAL, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003820));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 1234U);
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 9999U);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_STORE_CONDITIONAL, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* 10. BLOCK_1_READ BIND_READ (cyc=2) & BIND_READ_NO_MONITOR (cyc=4) on DTP_NULL & EVCP + no_inc/set_cdr_next */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003821));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_imm10(OP_BLOCK_1_READ, (uint16_t)((IVORY_MEM_BIND_READ << 6) | (1U << 4)))); /* set_cdr_next=1, inc BAR1 -> 0x3822 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_BLOCK_1_READ, (uint16_t)((IVORY_MEM_BIND_READ_NO_MONITOR << 6) | (1U << 2))), /* no_inc=1 -> BAR1 stays 0x3822 */
                                hw_imm10(OP_HALT, 0U));

        /* Callee 0x2D00: takes 1 arg (FP|2), returns 3 values (arg+1, arg+2, arg+3) via RETURN_MULTIPLE imm 3 */
        g_ram[0x2D00] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D01] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 1U));
        g_ram[0x2D02] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 2U));
        g_ram[0x2D03] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 3U));
        g_ram[0x2D04] = pack_pair(IVORY_CDR_JUMP,
                                  hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_IMMEDIATE, 3U), 0U);

        /* Callee 0x2D10: 0 args, returns 0 vals via RETURN_MULTIPLE imm 0 */
        g_ram[0x2D10] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
        g_ram[0x2D11] = pack_pair(IVORY_CDR_JUMP,
                                  hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_IMMEDIATE, 0U), 0U);

        /* Callee 0x2D20:ODD: pushes 8 vals + count=8, RETURN_MULTIPLE SP|0 (SP-pop) */
        g_ram[0x2D20] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_HALT, 0U),
                                  hw_enc(OP_PUSH_N_NILS, IVORY_ADDR_IMMEDIATE, 8U));
        g_ram[0x2D21] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 8U),
                                  hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_SP, 0U));

        /* Callee 0x2D40 (symbol target): returns 1 val (FP|2 + 1) via RETURN_MULTIPLE imm 1 */
        g_ram[0x2D40] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D41] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 1U));
        g_ram[0x2D42] = pack_pair(IVORY_CDR_JUMP,
                                  hw_enc(OP_RETURN_MULTIPLE, IVORY_ADDR_IMMEDIATE, 1U), 0U);

        /* Callee 0x2D50 (closure target): FP|2=env(700), FP|3=arg(7) -> returns 707 */
        g_ram[0x2D50] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 4U, 4U);
        g_ram[0x2D51] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
        g_ram[0x2D52] = pack_pair(IVORY_CDR_JUMP,
                                  hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

        /* 3-hop DISP_RETURN chain: 0x2D60 -> 0x2D70 -> 0x2D80 */
        g_ram[0x2D60] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D61] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002D70));
        g_ram[0x2D62] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 2U)); /* DISP_RETURN */
        g_ram[0x2D70] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D71] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002D80));
        g_ram[0x2D72] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 2U)); /* DISP_RETURN */
        g_ram[0x2D80] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D81] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS));

        /* 1-hop DISP_RETURN into RETURN_MULTIPLE (0x2D90 -> 0x2D00) */
        g_ram[0x2D90] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x2D91] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8002D00));
        g_ram[0x2D92] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_FINISH_CALL_N, (2U << 8) | 2U)); /* DISP_RETURN */

        /* Callee 0x2DA0: pushes 112 NILs (same page 0xF80001xx) so sc_lower > caller FP (0xF8000100),
         * then returns 4242 via RETURN_SINGLE, exercising same-page stack-cache underflow refill! */
        g_ram[0x2DA0] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
        for (uint32_t k = 0U; k < 7U; k++) {
            g_ram[0x2DA1U + k] = pack_pair(IVORY_CDR_NEXT,
                                           hw_enc(OP_PUSH_N_NILS, IVORY_ADDR_IMMEDIATE, 16U),
                                           hw_enc(OP_NO_OP, 0U, 0U));
        }
        g_ram[0x2DA8] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 4242U);
        g_ram[0x2DA9] = pack_pair(IVORY_CDR_JUMP,
                                  hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 500U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 500U, 0U, false) == IVORY_HALTED);
        }

        /* Verify key architectural outcomes */
        assert(g_ram[0x3820].q.cdr_code == IVORY_CDR_NIL && g_ram[0x3820].q.pointer == 5678U);
        assert(cpu.bar[1].q.pointer == UINT32_C(0xF8003822));
        assert(cpu.fp.q.pointer == UINT32_C(0xF8000100));

        uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 64U);

        /* Verify pushed values from bottom (FP+2) upward:
         * [2..4]=11,12,13; [5]=NIL; [6]=56; [7]=707; [8]=91; [9..10]=21,22; [11]=4242;
         * [12]=T (CAS ok); [13]=NIL (CAS fail); [14]=DTP_NULL(CDR_NEXT); [15]=EVCP(CDR_NIL) */
        IvoryWord stk[64];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(&cpu, fp_v + k, &stk[k]) == IVORY_OK);
        }
        assert(nstk == 16U);
        assert(stk[2].q.pointer == 11U && stk[3].q.pointer == 12U && stk[4].q.pointer == 13U);
        assert(stk[5].q.data_type == DTP_NIL);
        assert(stk[6].q.pointer == 56U);
        assert(stk[7].q.pointer == 707U);
        assert(stk[8].q.pointer == 91U);
        assert(stk[9].q.pointer == 21U && stk[10].q.pointer == 22U);
        assert(stk[11].q.pointer == 4242U);
        assert(stk[12].q.data_type == DTP_SYMBOL);
        assert(stk[13].q.data_type == DTP_NIL);
        assert(stk[14].q.data_type == DTP_NULL && stk[14].q.cdr_code == IVORY_CDR_NEXT);
        assert(stk[15].q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER &&
               stk[15].q.cdr_code == IVORY_CDR_NIL && stk[15].q.pointer == UINT32_C(0xF8003820));

        if (ti == 0U) {
            ref_cpu = cpu;
            ref_stk_n = nstk;
            memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
            memcpy(ref_ram, &g_ram[0x3820], sizeof(ref_ram));
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.cycle_count == ref_cpu.cycle_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
            assert(cpu.bar[1].raw == ref_cpu.bar[1].raw);
            assert(cpu.memory_data.raw == g_ram[0x3822].raw);
            assert(nstk == ref_stk_n);
            assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
            assert(memcmp(ref_ram, &g_ram[0x3820], sizeof(ref_ram)) == 0);
        }

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_option_a_call_return_sys_asm_lockstep\n");
}

static void test_option_b_superinstructions_decode_and_lockstep(void) {
    /*
     * Stage 2 (Option B) verification suite:
     *   Part 1: scalar == avx2 == avx512 memcmp decode parity with all 13 superinstructions (283..295)
     *   Part 2: 6-tier lockstep (step, portable, avx2_c, avx2, avx512_c, avx512) covering all 13
     *           superinstructions (taken/not-taken, backward loop, cross-page branch relative to op2,
     *           direct jump into slot[j], BLOCK_1_WRITE page-boundary & self-mod dcache bailout)
     *   Part 3: max_steps == 1 low-budget boundary executes ONLY op1 & stops at PC(op2)
     *   Part 4: Op2 traps (non-fixnum on LDB, LESSP, ZEROP) match bit-for-bit across all 6 tiers
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }

    /* ----------------------------------------------------------------------
     * Part 1: Decode parity (scalar == avx2 == avx512) across all 13 fused IDs
     * ---------------------------------------------------------------------- */
    {
        set_test_env_var("IVORY_ACCEL", "auto");
        uint8_t decode_tier = ivory_host_select_decode_tier();
        IvoryWord raw_page[IVORY_SNAP_PAGE_WORDS];
        memset(raw_page, 0, sizeof(raw_page));
        uint32_t w = 0U;
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U)); /* 283 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_LDB, (uint16_t)((3U << 5) | 28U))); /* 284 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_POINTER_PLUS, IVORY_ADDR_IMMEDIATE, 4U)); /* 285 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_TYPE_MEMBER_1, 0x001U)); /* 286 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U)); /* 287 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_SET_TAG, IVORY_ADDR_IMMEDIATE, DTP_FIXNUM)); /* 288 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_TYPE_MEMBER_1, 0x001U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U)); /* 289 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ, IVORY_ADDR_IMMEDIATE, 5U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U)); /* 290 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 5U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U)); /* 291 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 5U),
                                  hw_imm10(OP_BRANCH_TRUE, 4U)); /* 292 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ_NO_POP, IVORY_ADDR_IMMEDIATE, 5U),
                                  hw_imm10(OP_BRANCH_TRUE_AND_EXTRA_POP, 4U)); /* 293 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U)); /* 294 */
        raw_page[w++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 1U),
                                  hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 2U)); /* 295 */
        /* Backward stride (CDR_NORMAL = 2 -> odd slot has stride = -1) MUST NOT fuse! */
        raw_page[w++] = pack_pair(IVORY_CDR_NORMAL, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U));

        IvoryDecodedPage dp_s, dp_v3, dp_v4;
        memset(&dp_s, 0xA5, sizeof(dp_s));
        ivory_decode_page_scalar(&dp_s, 0x100U, raw_page, 0U, 0U);
        for (uint32_t k = 0U; k < 13U; k++) {
            assert(DPAGE_SLOTS(&dp_s)[k * 2U].handler_id == (uint16_t)(HANDLER_SUPER_START + k));
            assert(DPAGE_SLOTS(&dp_s)[k * 2U].stride == 1);
        }
        /* Backward odd slot (index 27, stride=-1) must remain unfused HANDLER_PUSH_FP */
        assert(DPAGE_SLOTS(&dp_s)[27].stride == -1);
        assert(DPAGE_SLOTS(&dp_s)[27].handler_id == HANDLER_PUSH_FP);

        if (decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C) {
            memset(&dp_v3, 0xA5, sizeof(dp_v3));
            ivory_decode_page_avx2(&dp_v3, 0x100U, raw_page, 0U, 0U);
            assert(memcmp(&dp_s, &dp_v3, sizeof(IvoryDecodedPage)) == 0);
        }
        if (decode_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
            memset(&dp_v4, 0xA5, sizeof(dp_v4));
            ivory_decode_page_avx512(&dp_v4, 0x100U, raw_page, 0U, 0U);
            assert(memcmp(&dp_s, &dp_v4, sizeof(IvoryDecodedPage)) == 0);
        }
    }

    static const char *const tiers[7] = {
        NULL, "portable", "avx2_c", "avx2", "avx512_c", "avx512", "jit"
    };

    /* ----------------------------------------------------------------------
     * Part 2: 7-tier lockstep across all 13 superinstructions + branch targets
     *         (taken/not-taken/backward/cross-page/jump-into-slot-j/BLOCK_1_WRITE)
     * ---------------------------------------------------------------------- */
    IvoryCpu  ref_cpu;
    IvoryWord ref_stk[64];
    uint32_t  ref_stk_n = 0U;
    IvoryWord ref_ram[16];
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_stk, 0, sizeof(ref_stk));
    memset(ref_ram, 0, sizeof(ref_ram));

    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002E00));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* Seed locals: FP+2 = fixnum 0x1234, FP+3 = NIL, FP+4 = fixnum 3 (loop counter), FP+5 = fixnum 10 */
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1234U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, UINT32_C(0xF8041200))) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 3U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U)) == IVORY_OK);

        /* Replacement word at 0x3910 for self-mod BLOCK_1_WRITE test: PUSH imm 77 | HALT */
        g_ram[0x3910] = pack_pair(IVORY_CDR_NEXT,
                                  hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 77U),
                                  hw_imm10(OP_HALT, 0U));

        uint32_t pc = 0x2E00U;
        /* [283] PUSH_FP 2 -> PUSH_FP 5 (pushes 0x1234, 10); then ADD SP|0 -> 0x123E */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        /* [284] PUSH_FP 2 -> LDB (size=4 [3<<5], pos=4 [rot=28]) -> pushes 3 */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_imm10(OP_LDB, (uint16_t)((3U << 5) | 28U)));
        /* [285] PUSH_FP 2 -> POINTER_PLUS imm 6 -> pushes 0x123A */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_POINTER_PLUS, IVORY_ADDR_IMMEDIATE, 6U));
        /* [286] PUSH_FP 2 -> TYPE_MEMBER_1 (DTP_FIXNUM=010 -> bank 1 bit 0 -> mask 0x001 => T) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_imm10(OP_TYPE_MEMBER_1, 0x001U));
        /* [287] PUSH_FP 3 (NIL) -> BRANCH_FALSE +3 (from ODD -> skips next word to pc+2 EVEN!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        /* [287] PUSH_FP 2 (non-NIL) -> BRANCH_FALSE +3 (NOT taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        /* [289] TYPE_MEMBER_1 (mask 0x001=FIXNUM on CHAR -> NIL) -> BRANCH_FALSE +3 (taken!) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CHARACTER, 0x1234U);
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_TYPE_MEMBER_1, 0x001U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        /* [289] TYPE_MEMBER_1 on FIXNUM (FP+2) -> T -> BRANCH_FALSE +3 (NOT taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_TYPE_MEMBER_1, 0x001U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        /* [290] EQ imm 5 on 10 -> NIL -> BRANCH_FALSE +3 (taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ, IVORY_ADDR_IMMEDIATE, 5U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        /* [290] EQ imm 10 on 10 -> T -> BRANCH_FALSE +3 (NOT taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ, IVORY_ADDR_IMMEDIATE, 10U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        /* [291] Backward loop using LESSP -> BRANCH_FALSE (counts FP+4 from 3 down to 0!)
         *   loop_hdr (pc):   DEC FP|4 | PUSH FP|4
         *   loop_cmp (pc+1): LESSP imm 1 | BRANCH_FALSE -3 (from (pc+1):ODD -> loop_hdr:EVEN!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 4U),
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 4U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 1U),
                                hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-3 & 0x3FF)));
        /* [292] LESSP -> BRANCH_TRUE: 10 < 20 (T -> taken!) and 10 < 5 (NIL -> not-taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 20U),
                                hw_imm10(OP_BRANCH_TRUE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 5U),
                                hw_imm10(OP_BRANCH_TRUE, 3U));
        /* [293] EQ_NO_POP -> BRANCH_TRUE_AND_EXTRA_POP:
         *   push 10; EQ_NO_POP 9 -> NIL -> NOT taken (keeps 10 on stack!)
         *   EQ_NO_POP 10 -> T -> TAKEN (extra-pops 10!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ_NO_POP, IVORY_ADDR_IMMEDIATE, 9U),
                                hw_imm10(OP_BRANCH_TRUE_AND_EXTRA_POP, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ_NO_POP, IVORY_ADDR_IMMEDIATE, 10U),
                                hw_imm10(OP_BRANCH_TRUE_AND_EXTRA_POP, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        /* [294] ZEROP -> BRANCH_FALSE: FP+4 == 0 (T -> not-taken), FP+5 == 10 (NIL -> taken!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_FP, 4U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_FP, 5U),
                                hw_imm10(OP_BRANCH_FALSE, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
        /* Direct jump into slot[j] (second half of fused [283] PUSH_FP 3 | PUSH_FP 5):
         *   BRANCH +3 (from EVEN -> lands on (pc+1):ODD = PUSH_FP 5, skipping PUSH_FP 3!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_BRANCH, 3U),
                                hw_imm10(OP_HALT, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U), /* fused [283] op1 (skipped!) */
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U)); /* slot[j] target -> pushes 10! */
        /* [295] BLOCK_1_WRITE -> BLOCK_1_WRITE:
         *   (a) Same-page RAM 0xF80038F8: signed negative imm -5, then SP-pop (pushes 0x61 first) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF80038F8));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x61U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, (uint8_t)-5),
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U));
        /*   (b) Same-page dual SP-pop ordering: push 0x71 (first popped? NO: push 0x72, push 0x71 -> 0x71 then 0x72!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x72U),
                                hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x71U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U),
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U));
        /*   (c) Page-boundary (bar1 & 0xFF) == 0xFF bailout: write 0x38FF and 0x3900 */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF80038FF));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x11U),
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x22U));
        /* Cross-page fused branch [290] from 0x2EFE:EVEN|ODD to 0x2F02:EVEN!
         * Place at 0x2EFE: EQ imm 99 (on FP+5=10 -> NIL) | BRANCH_FALSE +7 (from 0x2EFE:ODD -> 0x2F02:EVEN!) */
        while (pc < 0x2EFDU) {
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U));
        }
        g_ram[0x2EFD] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 5U), hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[0x2EFE] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ, IVORY_ADDR_IMMEDIATE, 99U),
                                  hw_imm10(OP_BRANCH_FALSE, 7U)); /* 0x2EFE:ODD (hw=0x5DFD) + 7 = 0x5E04 = 0x2F02:EVEN! */
        g_ram[0x2EFF] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        g_ram[0x2F00] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);
        g_ram[0x2F01] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* Cross-page landing at 0x2F02: test [295] self-modifying code page dcache bailout!
         * Write replacement instruction (g_ram[0x3910] = PUSH imm 77 | HALT) into 0x2F08 via [295]! */
        uint32_t pc2 = 0x2F02U;
        g_ram[pc2++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003910));
        g_ram[pc2++] = pack_pair(IVORY_CDR_NEXT,
                                 hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_2),
                                 hw_imm10(OP_BLOCK_2_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        g_ram[pc2++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8002F07));
        g_ram[pc2++] = pack_pair(IVORY_CDR_NEXT,
                                 hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                 hw_enc(OP_NO_OP, 0U, 0U));
        /* [295] writes 0x2F07 (NO_OP|NO_OP -> actually 0x33) and 0x2F08 (SP-pop = PUSH imm 77 | HALT!) */
        /* Put target at 0x2F08 & 0x2F09 so 0x2F07 isn't executed! */
        g_ram[0x2F04] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8002F08));
        g_ram[pc2++] = pack_pair(IVORY_CDR_NEXT,
                                 hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U), /* writes 0x2F08 = PUSH 77 | HALT */
                                 hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x44U)); /* writes 0x2F09 */
        g_ram[pc2++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U), hw_enc(OP_NO_OP, 0U, 0U)); /* 0x2F07 */
        g_ram[0x2F08] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                                  hw_imm10(OP_HALT, 0U)); /* overwritten with PUSH 77 | HALT! */

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 1000U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 1000U, 0U, false) == IVORY_HALTED);
        }

        assert(ivory_cpu_tos(&cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(&cpu).q.pointer == 77U);
        assert(g_ram[0x38F8].q.pointer == (uint32_t)(int32_t)-5);
        assert(g_ram[0x38F9].q.pointer == 0x61U);
        assert(g_ram[0x38FA].q.pointer == 0x71U);
        assert(g_ram[0x38FB].q.pointer == 0x72U);
        assert(g_ram[0x38FF].q.pointer == 0x11U);
        assert(g_ram[0x3900].q.pointer == 0x22U);

        uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 64U);
        IvoryWord stk[64];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(&cpu, fp_v + k, &stk[k]) == IVORY_OK);
        }

        if (ti == 0U) {
            ref_cpu = cpu;
            ref_stk_n = nstk;
            memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
            memcpy(ref_ram, &g_ram[0x38F8], sizeof(ref_ram));
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.cycle_count == ref_cpu.cycle_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
            assert(cpu.bar[1].raw == ref_cpu.bar[1].raw);
            assert(nstk == ref_stk_n);
            assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
            assert(memcmp(ref_ram, &g_ram[0x38F8], sizeof(ref_ram)) == 0);
        }
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* ----------------------------------------------------------------------
     * Part 3: max_steps == 1 low-budget boundary executes ONLY op1 on fused pairs
     * ---------------------------------------------------------------------- */
    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002F40));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 42U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 99U)) == IVORY_OK);
        /* Fused [283] PUSH_FP 2 | PUSH_FP 3, followed by fused [290] EQ imm 1 | BRANCH_FALSE +4 */
        g_ram[0x2F40] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U));
        g_ram[0x2F41] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_EQ, IVORY_ADDR_IMMEDIATE, 1U),
                                  hw_imm10(OP_BRANCH_FALSE, 4U));

        /* Step 1: ONLY op1 of [283] executes -> stops at 0x2F40:ODD with TOS=42 */
        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
        } else {
            assert(ivory_cpu_run(&cpu, 1U, 0U, false) == IVORY_OK);
        }
        assert(cpu.instr_count == 1U);
        assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002F40));
        assert(ivory_cpu_tos(&cpu).q.pointer == 42U);

        /* Step 2: op2 of [283] executes -> stops at 0x2F41:EVEN with TOS=99 */
        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
        } else {
            assert(ivory_cpu_run(&cpu, 1U, 0U, false) == IVORY_OK);
        }
        assert(cpu.instr_count == 2U);
        assert(cpu.pc.q.data_type == DTP_EVEN_PC && cpu.pc.q.pointer == UINT32_C(0xF8002F41));
        assert(ivory_cpu_tos(&cpu).q.pointer == 99U);

        /* Step 3: ONLY op1 of [290] (EQ) executes -> stops at 0x2F41:ODD with TOS=NIL */
        if (tiers[ti] == NULL) {
            assert(ivory_cpu_step(&cpu) == IVORY_OK);
        } else {
            assert(ivory_cpu_run(&cpu, 1U, 0U, false) == IVORY_OK);
        }
        assert(cpu.instr_count == 3U);
        assert(cpu.pc.q.data_type == DTP_ODD_PC && cpu.pc.q.pointer == UINT32_C(0xF8002F41));
        assert(ivory_cpu_tos(&cpu).q.data_type == DTP_NIL);

        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* ----------------------------------------------------------------------
     * Part 4: Op2 traps (non-fixnum on [284] LDB, [291] LESSP, [294] ZEROP)
     * ---------------------------------------------------------------------- */
    for (uint32_t tcase = 0U; tcase < 3U; tcase++) {
        IvoryCpu trap_ref;
        memset(&trap_ref, 0, sizeof(trap_ref));
        for (size_t ti = 0U; ti < 7U; ti++) {
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
            }
            IvoryCpu cpu;
            IvoryMem mem;
            MerlinBoard board;
            IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8002F60));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

            /* Point all error & arith exception vectors to 0x2F90 (HALT) */
            g_trap_mem[IVORY_TRAP_ERROR] =
                ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8002F90));
            for (uint32_t v = IVORY_TRAP_ARITH_EXCEPTION_BASE; v < IVORY_TRAP_ARITH_EXCEPTION_BASE + 2048U; v++) {
                g_trap_mem[v] = ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK,
                                                DTP_EVEN_PC, UINT32_C(0xF8002F90));
            }
            g_ram[0x2F90] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

            /* FP+2 = non-fixnum (DTP_SYMBOL) */
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8041208))) == IVORY_OK);

            if (tcase == 0U) {
                /* [284] PUSH_FP 2 (SYMBOL) -> LDB (traps on non-fixnum!) */
                g_ram[0x2F60] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                          hw_imm10(OP_LDB, (uint16_t)((3U << 5) | 28U)));
            } else if (tcase == 1U) {
                /* [291] LESSP on SYMBOL -> BRANCH_FALSE (traps on non-fixnum!) */
                g_ram[0x2F60] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_LESSP, IVORY_ADDR_IMMEDIATE, 5U),
                                          hw_imm10(OP_BRANCH_FALSE, 4U));
            } else {
                /* [294] ZEROP on SYMBOL -> BRANCH_FALSE (traps on non-fixnum!) */
                g_ram[0x2F60] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_FP, 2U),
                                          hw_imm10(OP_BRANCH_FALSE, 4U));
            }

            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 20U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                assert(ivory_cpu_run(&cpu, 20U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.pc.q.pointer == UINT32_C(0xF8002F90));

            if (ti == 0U) {
                trap_ref = cpu;
            } else {
                assert(cpu.instr_count == trap_ref.instr_count);
                assert(cpu.last_trap == trap_ref.last_trap);
                assert(cpu.pc.raw == trap_ref.pc.raw);
                assert(cpu.sp.raw == trap_ref.sp.raw);
                assert(cpu.fp.raw == trap_ref.fp.raw);
                assert(cpu.cr.raw == trap_ref.cr.raw);
            }
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_option_b_superinstructions_decode_and_lockstep\n");
}

static void test_option_c_jit_x64_targeted_lockstep(void) {
    /*
     * Stage 3 (Option C: W^X Basic-Block x86-64 JIT) targeted 7-tier lockstep suite:
     *   1. Hot multi-block cross-page call/return loop (12 iterations so hit_count >= 4
     *      triggers native JIT compilation & cross-page jit_l0 chaining, exercising
     *      flag-fused branches, arith, bitwise, LDB/DPB, TYPE_MEMBER, LOOP_DEC_TOS,
     *      and COPROCESSOR_READ 01002!).
     *   2. Low-budget handoff (max_steps == 1..7) on an ALREADY-COMPILED JIT page!
     *   3. Mid-block trap (ADD overflow) on an ALREADY-COMPILED JIT page!
     *   4. Self-modifying code invalidation on an ALREADY-COMPILED JIT page!
     *   5. 0016/0017 oldspace write invalidating compiled JIT pages!
     *   6. Arbitrary OP_JUMP into a non-leader slot inside a compiled JIT page!
     *   7. Simulated core_cookie hot-reload destroying & regenerating dcache->jit!
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }
    static const char *const tiers[7] = {
        NULL, "portable", "avx2_c", "avx2", "avx512_c", "avx512", "jit"
    };

    /* 1. Hot multi-block cross-page loop + low-budget 1..7 stepping + non-leader OP_JUMP +
     *    0017 zone_oldspace flush + self-mod invalidation */
    IvoryCpu ref_cpu;
    IvoryWord ref_stk[32];
    uint32_t ref_stk_n = 0U;
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_stk, 0, sizeof(ref_stk));

    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003000));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

        /* FP+2 = acc(0), FP+3 = iter(12) */
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 12U)) == IVORY_OK);

        /* Replacement word at 0x3A00: PUSH imm 88 | HALT */
        g_ram[0x3A00] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 88U),
                                  hw_imm10(OP_HALT, 0U));

        /* Page 0x30 (caller loop): calls callee on Page 0x31 12 times! */
        uint32_t pc = 0x3000U;
        /* Loop top (0x3000): call 0xF8003100(FP+3) -> returns (arg*2 + 1) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003100));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U),
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U)); /* DISP_VALUE, 1 arg */
        /* acc += ret; iter-- */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_POP, IVORY_ADDR_FP, 2U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 3U),
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U));
        /* Fused ZEROP -> BRANCH_FALSE back to 0x3000 (delta = -9 from 0x3004:ODD!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U),
                                hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-9 & 0x3FF)));
        /* Write zone_oldspace (0017) -> flushes JIT + dcache! */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ZONE_OLDSPACE));
        /* Call 0xF8003100 one more time (arg=5) after flush -> re-executes cleanly */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003100));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U),
                                hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_POP, IVORY_ADDR_FP, 2U));
        /* Arbitrary OP_JUMP into a NON-LEADER slot (0x300C:ODD = ADD imm 7, mid-block!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_NO_OP, 0U, 0U));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ODD_PC, UINT32_C(0xF800300C));
        g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U), 0U); /* pops target=0x300C:ODD, TOS=acc! */
        /* 0x300C: EVEN is PUSH imm 99 (skipped!), ODD is ADD imm 7 (non-leader!) */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                                hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 7U));
        /* Self-modifying code on Page 0x30 (overwrite 0x3011 with PUSH imm 88 | HALT) */
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003A00));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_2),
                                hw_imm10(OP_BLOCK_2_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003011));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U));
        g_ram[0x3011] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 123U),
                                  hw_imm10(OP_HALT, 0U));

        /* Page 0x31 (hot callee): (arg * 2 + 1) using ADD, TYPE_MEMBER, LDB, COPROCESSOR_READ(01002) */
        g_ram[0x3100] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
        g_ram[0x3101] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_COPROCESSOR_READ, 01002U),
                                  hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_SP, 255U)); /* pop clock */
        g_ram[0x3102] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_FP, 2U));
        g_ram[0x3103] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 1U),
                                  hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS));

        /* First run 60 instructions so pages 0x30 & 0x31 compile into JIT (hit_count >= 4) */
        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 60U; s++) {
                assert(ivory_cpu_step(&cpu) == IVORY_OK);
            }
            /* Low-budget stepping: 1, 2, 3, 4, 5, 6, 7 instructions on compiled JIT page! */
            for (uint32_t b = 1U; b <= 7U; b++) {
                for (uint32_t s = 0U; s < b && !cpu.halted; s++) {
                    assert(ivory_cpu_step(&cpu) == IVORY_OK);
                }
            }
            for (uint32_t s = 0U; s < 500U && !cpu.halted; s++) {
                IvoryStatus st = ivory_cpu_step(&cpu);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 60U, 0U, false) == IVORY_OK);
            /* Simulate core_cookie hot-reload mid-run right after JIT compilation! */
            dc->core_cookie ^= UINT64_C(0x12345678);
            for (uint32_t b = 1U; b <= 7U; b++) {
                IvoryStatus st = ivory_cpu_run(&cpu, b, 0U, false);
                assert(st == IVORY_OK);
            }
            assert(ivory_cpu_run(&cpu, 500U, 0U, false) == IVORY_HALTED);
        }

        /* Expected acc = sum_{k=1..12}(2k+1) + (2*5+1) = 168 + 11 = 179; +7 after non-leader jump = 186; TOS = 88! */
        assert(ivory_cpu_tos(&cpu).q.pointer == 88U);
        uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 32U);
        IvoryWord stk[32];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(&cpu, fp_v + k, &stk[k]) == IVORY_OK);
        }
        assert(stk[nstk - 2U].q.pointer == 186U);

        if (ti == 0U) {
            ref_cpu = cpu;
            ref_stk_n = nstk;
            memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
        } else {
            assert(cpu.instr_count == ref_cpu.instr_count);
            assert(cpu.cycle_count == ref_cpu.cycle_count);
            assert(cpu.pc.raw == ref_cpu.pc.raw);
            assert(cpu.sp.raw == ref_cpu.sp.raw);
            assert(cpu.fp.raw == ref_cpu.fp.raw);
            assert(cpu.lp.raw == ref_cpu.lp.raw);
            assert(cpu.cr.raw == ref_cpu.cr.raw);
            assert(nstk == ref_stk_n);
            assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
        }
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* 2. Mid-block trap (ADD overflow) on an ALREADY-COMPILED JIT page (hits loop 6x, overflows on 6th!) */
    IvoryCpu trap_ref;
    memset(&trap_ref, 0, sizeof(trap_ref));
    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003200));
        mem.dcache = dc;
        cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        uint32_t add_vec = IVORY_TRAP_ARITH_EXCEPTION_BASE + (((uint32_t)OP_ADD & 0x1FU) << 6);
        g_trap_mem[add_vec] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EXTRA_STACK, DTP_EVEN_PC, UINT32_C(0xF8003280));
        g_ram[0x3280] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

        /* FP+2 = 0x7FFFFFFB; each iteration adds +1 (overflows on 6th iteration after JIT compile!) */
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x7FFFFFFB))) == IVORY_OK);
        g_ram[0x3200] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                  hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 1U)); /* mid-block ADD overflow on iter 6! */
        g_ram[0x3201] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 2U),
                                  hw_imm10(OP_BRANCH, (uint16_t)(-3 & 0x3FF)));

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                (void)ivory_cpu_step(&cpu);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
        }
        assert(cpu.last_trap == (IvoryTrapVector)add_vec);
        assert(cpu.pc.q.pointer == UINT32_C(0xF8003280));
        if (ti == 0U) {
            trap_ref = cpu;
        } else {
            assert(cpu.instr_count == trap_ref.instr_count);
            assert(cpu.last_trap == trap_ref.last_trap);
            assert(cpu.pc.raw == trap_ref.pc.raw);
            assert(cpu.sp.raw == trap_ref.sp.raw);
            assert(cpu.fp.raw == trap_ref.fp.raw);
            assert(cpu.cr.raw == trap_ref.cr.raw);
        }
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    /* 3. Unsigned vs Signed 8-bit immediate parity on an ALREADY-COMPILED JIT page:
     *    OP_ADD / OP_SUB / OP_32_BIT_PLUS / OP_32_BIT_DIFFERENCE use UNSIGNED imm8 (0..255),
     *    while OP_POINTER_PLUS / OP_POINTER_DIFFERENCE / OP_LOGAND / OP_LOGIOR / OP_LOGXOR /
     *    OP_LESSP use SIGNED imm8 (-128..127). Includes exact FEP page-align sequence
     *    (107048 + 255 -> DPB(byte 8 0, 0) = 107264 = 0x1A300). */
    IvoryCpu imm_ref;
    memset(&imm_ref, 0, sizeof(imm_ref));
    IvoryWord imm_ref_stk[32];
    uint32_t imm_ref_stk_n = 0U;
    for (size_t ti = 0U; ti < 7U; ti++) {
        if (tiers[ti] != NULL) {
            set_test_env_var("IVORY_ACCEL", tiers[ti]);
        }
        IvoryCpu cpu;
        IvoryMem mem;
        MerlinBoard board;
        IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

        reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003300));
        mem.dcache = dc;
        /* FP+2 = loop counter (8 iterations -> triggers JIT compile after 4),
         * FP+3 = accumulator starting at 107048 (0x1A228). */
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 8U)) == IVORY_OK);
        assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 107048U)) == IVORY_OK);

        uint32_t pc = 0x3300U;
        /* Loop body on Page 0x33:
         *   0x3300:E PUSH imm 0          (DPB newbyte = 0)
         *   0x3300:O PUSH (fp 3)         (acc)
         *   0x3301:E ADD  (imm 255)      (+255 unsigned, NOT -1!)
         *   0x3301:O DPB  (byte 8 0)     (imm10 = ((8-1)<<5)|0 = 0xE0)
         *   0x3302:E 32_BIT_PLUS (imm 200)
         *   0x3302:O 32_BIT_DIFFERENCE (imm 128)
         *   0x3303:E SUB  (imm 150)
         *   0x3303:O POINTER_PLUS (imm 255)  (signed -1!)
         *   0x3304:E POINTER_DIFFERENCE (imm 255) (signed -1 -> +1!)
         *   0x3304:O LOGAND (imm 255)        (signed -1 = 0xFFFFFFFF -> identity!)
         *   0x3305:E POP  (fp 3)
         *   0x3305:O DECREMENT (fp 2)
         *   0x3306:E PUSH (fp 2)
         *   0x3306:O ZEROP (sp-pop)
         *   0x3307:E BRANCH_FALSE (-14 -> 0x3300:E)
         *   0x3307:O HALT */
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 255U),
                                hw_imm10(OP_DPB, (7U << 5) | 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_32_BIT_PLUS, IVORY_ADDR_IMMEDIATE, 200U),
                                hw_enc(OP_32_BIT_DIFFERENCE, IVORY_ADDR_IMMEDIATE, 128U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_SUB, IVORY_ADDR_IMMEDIATE, 150U),
                                hw_enc(OP_POINTER_PLUS, IVORY_ADDR_IMMEDIATE, 255U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POINTER_DIFFERENCE, IVORY_ADDR_IMMEDIATE, 255U),
                                hw_enc(OP_LOGAND, IVORY_ADDR_IMMEDIATE, 255U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 2U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U));
        g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-14 & 0x3FF)),
                                hw_imm10(OP_HALT, 0U));

        if (tiers[ti] == NULL) {
            for (uint32_t s = 0U; s < 500U && !cpu.halted; s++) {
                (void)ivory_cpu_step(&cpu);
            }
            assert(cpu.halted);
        } else {
            assert(ivory_cpu_run(&cpu, 500U, 0U, false) == IVORY_HALTED);
        }

        uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 32U);
        IvoryWord stk[32];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(&cpu, fp_v + k, &stk[k]) == IVORY_OK);
        }
        /* Iter 1: align_up(107048) = 107264; +200 -128 -150 -1 -(-1) = 107186.
         * Iter 2..8: align_up(107186)=107264 -> fixed point 107186! */
        assert(stk[3].q.data_type == DTP_FIXNUM && stk[3].q.pointer == 107186U);
        if (ti == 0U) {
            imm_ref = cpu;
            imm_ref_stk_n = nstk;
            memcpy(imm_ref_stk, stk, nstk * sizeof(IvoryWord));
        } else {
            assert(cpu.instr_count == imm_ref.instr_count);
            assert(cpu.cycle_count == imm_ref.cycle_count);
            assert(cpu.pc.raw == imm_ref.pc.raw);
            assert(cpu.sp.raw == imm_ref.sp.raw);
            assert(nstk == imm_ref_stk_n);
            assert(memcmp(imm_ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
        }
        if (dc != NULL) {
            ivory_dcache_destroy(dc);
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_option_c_jit_x64_targeted_lockstep\n");
}

#if defined(__linux__)
static uint32_t test_count_proc_self_rwx_mappings(void) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) {
        return 0U;
    }
    char line[512];
    uint32_t rwx = 0U;
    while (fgets(line, sizeof(line), fp) != NULL) {
        char *sp = strchr(line, ' ');
        if (sp && sp[1] == 'r' && sp[2] == 'w' && sp[3] == 'x') {
            rwx++;
        }
    }
    fclose(fp);
    return rwx;
}
#endif

static void test_jit_wave2_arena_wx_and_core_lockstep(void) {
    /*
     * JIT Wave 2 (Fixes 1-5 + #87 selective oldspace & 2 MiB THP W^X slabs):
     *   1. Arena/W^X slab packing: 2 compiled pages packed at 16 B alignment inside
     *      the same W^X slab, 0 RWX mappings in /proc/self/maps, and new_leader_pending
     *      recompile suppression (no recompile when !new_leader_pending).
     *   2. Selective oldspace invalidation across all 7 tiers:
     *      - TT_FLAG=1 page WITH Zone-0 pointer fullword IS invalidated on 0016 flip.
     *      - TT_FLAG=1 page WITHOUT pointer fullwords is PRESERVED on 0016 & 0017 flips.
     *      - TT_FLAG=1 page WITH Zone-5 pointer fullword is PRESERVED on 0016 flip,
     *        and IS invalidated on 0017 flip (zero full JIT flushes / arena_resets == 0!).
     *   3. 7-tier lockstep (with guaranteed JIT compilation, pages_compiled >= 1):
     *      - Widened OP_ENTRY_REST_ACCEPTED (0176): exact arity, optional arg,
     *        spread rest args (!apply && nargs > max_b), apply rest (apply && nargs == max_b).
     *      - OP_STACK_BLT_ADDRESS (0352): non-overlapping, overlapping downward (to < from),
     *        and overlapping upward (to > from).
     *      - OP_BLOCK_0..3_READ_TEST: intra-page taken + not-taken + back-edge IRQ
     *        (EMULATOR mode takes IRQ; FEP mode suppresses low/high IRQ!).
     */
    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64] = {0};
    bool had_env = (orig_env != NULL);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", orig_env);
    }
    static const char *const tiers[7] = {
        NULL, "portable", "avx2_c", "avx2", "avx512_c", "avx512", "jit"
    };

    /* ----------------------------------------------------------------------
     * Part 1: Arena/W^X chunk packing + new_leader_pending suppression
     * ---------------------------------------------------------------------- */
    {
        set_test_env_var("IVORY_ACCEL", "jit");
        IvoryDcache *dc = ivory_dcache_init();
        assert(dc != NULL);
        if (dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64) {
            IvoryCpu cpu;
            IvoryMem mem;
            MerlinBoard board;
            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003400));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;

            /* FP+2 = counter (80 iterations) */
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 80U)) == IVORY_OK);

            /* Page 0x34 (0xF8003400): calls callee on Page 0x35 (0xF8003500) in a loop,
             * then jumps to a non-leader mid-block slot 0x3408:ODD! */
            uint32_t pc = 0x3400U;
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003500));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                    hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 2U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U),
                                    hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-7 & 0x3FF)));
            /* Non-leader OP_JUMP test loop (FP+3 = 40 iterations -> pushes hit_count >= 64 -> 1 recompile) */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 40U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* 0x3405: jump target loop top -> jumps into non-leader 0x3407:ODD */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ODD_PC, UINT32_C(0xF8003407));
            g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_enc(OP_JUMP, IVORY_ADDR_SP, 0U), 0U);
            /* 0x3407: EVEN is NO_OP (leader), ODD is DECREMENT FP|3 (initially NON-LEADER!) */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                    hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-9 & 0x3FF)),
                                    hw_imm10(OP_HALT, 0U));

            /* Page 0x35 (0xF8003500): returns arg - 1 */
            g_ram[0x3500] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 3U, 3U);
            g_ram[0x3501] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                      hw_enc(OP_SUB, IVORY_ADDR_IMMEDIATE, 1U));
            g_ram[0x3502] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

            /* Step in small slices (3 insns/slice) until BOTH Page 0x34 and Page 0x35 compile! */
            uint32_t slices = 0U;
            while (!cpu.halted && slices < 300U) {
                IvoryStatus st = ivory_cpu_run(&cpu, 3U, 0U, false);
                assert(st == IVORY_OK || st == IVORY_HALTED);
                slices++;
                if (dc->jit != NULL && dc->jit->pages_compiled >= 2U) {
                    break;
                }
            }
            assert(dc->jit != NULL);
            assert(dc->jit->pages_compiled >= 2U);
            assert(dc->jit->arena_resets == 0U);

            /* Locate both compiled pages and verify 16 B packing inside the SAME W^X chunk! */
            IvoryJitPage *jp34 = NULL;
            IvoryJitPage *jp35 = NULL;
            for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
                if (dc->jit->pages[0x34U][w].compiled && dc->jit->pages[0x34U][w].ppn_tag == 0x34U) {
                    jp34 = &dc->jit->pages[0x34U][w];
                }
                if (dc->jit->pages[0x35U][w].compiled && dc->jit->pages[0x35U][w].ppn_tag == 0x35U) {
                    jp35 = &dc->jit->pages[0x35U][w];
                }
            }
            assert(jp34 != NULL && jp35 != NULL);
            assert(jp34->code_base != NULL && jp35->code_base != NULL);
            assert(((uintptr_t)jp34->code_base & (IVORY_JIT_CODE_ALIGN - 1U)) == 0U);
            assert(((uintptr_t)jp35->code_base & (IVORY_JIT_CODE_ALIGN - 1U)) == 0U);
            uintptr_t chunk_lo = (uintptr_t)(dc->jit->arena_base + dc->jit->chunk_base_off);
            uintptr_t chunk_hi = (uintptr_t)(dc->jit->arena_base + dc->jit->chunk_end_off);
            assert((uintptr_t)jp34->code_base >= chunk_lo && (uintptr_t)jp34->code_base < chunk_hi);
            assert((uintptr_t)jp35->code_base >= chunk_lo && (uintptr_t)jp35->code_base < chunk_hi);
            assert(jp34->new_leader_pending == 0U);
            assert(jp35->new_leader_pending == 0U);

#if defined(__linux__)
            assert(test_count_proc_self_rwx_mappings() == 0U);
#endif

            /* Run remainder (triggers non-leader 0x3407:ODD -> sets new_leader_pending ->
             * recompiles ONCE at hit_count=64, then suppresses further bogus recompiles!) */
            uint32_t comp_before = dc->jit->pages_compiled;
            assert(ivory_cpu_run(&cpu, 2000U, 0U, false) == IVORY_HALTED);
            assert(dc->jit->pages_compiled <= comp_before + 1U);
            assert(jp34->new_leader_pending == 0U);
            assert(dc->jit->arena_resets == 0U);

#if defined(__linux__)
            assert(test_count_proc_self_rwx_mappings() == 0U);
#endif
        }
        ivory_dcache_destroy(dc);
    }

    /* ----------------------------------------------------------------------
     * Part 2: Selective oldspace invalidation (0016 / 0017) across 7 tiers
     * ---------------------------------------------------------------------- */
    {
        IvoryCpu ref_cpu;
        memset(&ref_cpu, 0, sizeof(ref_cpu));
        for (size_t ti = 0U; ti < 7U; ti++) {
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
            }
            IvoryCpu cpu;
            IvoryMem mem;
            MerlinBoard board;
            IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

            /* Driver page at 0xF8003900 calls 3 non-Zone-31 TT_FLAG=1 pages:
             *   Page A (0x00003600): NO pointer fullwords -> preserved across 0016 & 0017!
             *   Page B (0x00003700): Zone-0 DTP_LIST fullword (level 1 = 0x00200044) -> invalidated on 0016!
             *   Page C (0x00003800): Zone-5 DTP_LIST fullword ((5<<27)|0x44) -> preserved on 0016, invalidated on 0017! */
            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003900));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            cpu.zone_oldspace = 0U;
            cpu.ephemeral_oldspace = 0U;

            /* Install TV_TRANSPORT handler at 0xF8003980: pops trap frame? No, just increments FP+3?
             * Simpler: TV_TRANSPORT halts at 0x3980 and we check each phase cleanly! */
            g_trap_mem[IVORY_TRAP_TRANSPORT] =
                ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8003980));
            g_ram[0x3980] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

            /* Map Pages A (0x36), B (0x37), C (0x38) with transport_trap = 1 */
            const uint32_t vpns[3] = { 0x36U, 0x37U, 0x38U };
            for (uint32_t i = 0U; i < 3U; i++) {
                IvoryMapCacheEntry *mc = &mem.map_cache[vpns[i] & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
                mc->valid = true;
                mc->vpn = vpns[i];
                mc->ppn = vpns[i];
                mc->transport_trap = true;
            }

            /* Page A (0x3600): pure fixnum arithmetic, zero pointer fullwords */
            g_ram[0x3600] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
            g_ram[0x3601] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 11U),
                                      hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS));

            /* Page B (0x3700): pushes Zone-0 half=1 level-1 DTP_LIST fullword ((1<<26)|(1<<21)|0x44):
             *   Phase 1 (ephemeral_oldspace=0): ((0>>1)&1)=0 != half(1) -> NOT oldspace!
             *   Phase 2 (ephemeral_oldspace=2): ((2>>1)&1)=1 == half(1) -> OLDSPACE! */
            g_ram[0x3700] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
            g_ram[0x3701] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (1U << 26) | (1U << 21) | 0x44U);
            g_ram[0x3702] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

            /* Page C (0x3800): pushes Zone-5 DTP_LIST fullword ((5<<27)|0x44), returns it */
            g_ram[0x3800] = pack_entry(OP_ENTRY_REST_NOT_ACCEPTED, 2U, 2U);
            g_ram[0x3801] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (5U << 27) | 0x44U);
            g_ram[0x3802] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

            /* Driver at 0x3900:
             *   FP+2 = warm-up counter (36 iterations so Pages A, B, C all decode & JIT-compile!) */
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 36U)) == IVORY_OK);
            uint32_t pc = 0x3900U;
            /* Loop top (0x3900): call A, B, C (discard values), dec counter */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003600));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003700));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003800));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 2U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                    hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_BRANCH_FALSE, (uint16_t)(-14 & 0x3FF)),
                                    hw_imm10(OP_HALT, 0U)); /* Phase 1 pause: all 3 pages warm! */

            /* Phase 2 (0x3908): flip 0016 (ephemeral_oldspace = 1<<1), call A & C (must NOT trap!), then halt */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 2U),
                                    hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_EPHEMERAL_OLDSPACE));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003600));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003800));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_imm10(OP_HALT, 0U));

            /* Phase 3 (0x390D): call B -> MUST fire IVORY_TRAP_TRANSPORT at 0x00003701! */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003700));
            g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U), 0U);

            /* Phase 4 (0x390F): flip 0017 (zone_oldspace = 1<<5), call A (preserved!), then call C -> MUST trap at 0x00003801! */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 32U),
                                    hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ZONE_OLDSPACE));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003600));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0x00003800));
            g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_FINISH_CALL_N, (0U << 8) | 1U), 0U);

            /* Run Phase 1 in small slices so A, B, C all compile into JIT! */
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 3000U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                while (!cpu.halted) {
                    IvoryStatus st = ivory_cpu_run(&cpu, 3U, 0U, false);
                    assert(st == IVORY_OK || st == IVORY_HALTED);
                }
            }

            /* Verify selective tt_fw_flags & JIT compilation before 0016 flip */
            if (dc != NULL && dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && dc->jit != NULL) {
                bool found_a = false, found_b = false, found_c = false;
                for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
                    if (dc->ppn_tags[0x36U][w] == (0x36U | IVORY_DCACHE_TT_FLAG)) {
                        assert(dc->tt_fw_flags[0x36U][w] == 0U);
                        assert(dc->jit->pages[0x36U][w].compiled == 1U);
                        found_a = true;
                    }
                    if (dc->ppn_tags[0x37U][w] == (0x37U | IVORY_DCACHE_TT_FLAG)) {
                        assert((dc->tt_fw_flags[0x37U][w] & IVORY_DCACHE_FW_EPH_PTR) != 0U);
                        assert(dc->jit->pages[0x37U][w].compiled == 1U);
                        found_b = true;
                    }
                    if (dc->ppn_tags[0x38U][w] == (0x38U | IVORY_DCACHE_TT_FLAG)) {
                        assert(dc->tt_fw_flags[0x38U][w] == IVORY_DCACHE_FW_ZONE_PTR);
                        assert(dc->jit->pages[0x38U][w].compiled == 1U);
                        found_c = true;
                    }
                }
                assert(found_a && found_b && found_c);
            }

            /* Run Phase 2 (flip 0016, call A & C — must preserve A & C and invalidate ONLY B!) */
            cpu.halted = false;
            cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF8003908));
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap != IVORY_TRAP_TRANSPORT);
            if (dc != NULL && dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && dc->jit != NULL) {
                assert(dc->jit->arena_resets == 0U);
                bool a_still_compiled = false, c_still_compiled = false, b_present = false;
                for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
                    if (dc->ppn_tags[0x36U][w] == (0x36U | IVORY_DCACHE_TT_FLAG) &&
                        dc->jit->pages[0x36U][w].compiled == 1U) {
                        a_still_compiled = true;
                    }
                    if (dc->ppn_tags[0x38U][w] == (0x38U | IVORY_DCACHE_TT_FLAG) &&
                        dc->jit->pages[0x38U][w].compiled == 1U) {
                        c_still_compiled = true;
                    }
                    if (dc->ppn_tags[0x37U][w] == (0x37U | IVORY_DCACHE_TT_FLAG)) {
                        b_present = true;
                    }
                }
                assert(a_still_compiled && c_still_compiled && !b_present);
            }

            /* Run Phase 3 (call B -> MUST fire IVORY_TRAP_TRANSPORT at 0x00003701!) */
            cpu.halted = false;
            cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF800390D));
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
            assert(cpu.last_fault_vma == UINT32_C(0x00003701));

            /* Run Phase 4 (flip 0017 = Zone 5, call A preserved, call C -> MUST trap at 0x00003801!) */
            cpu.halted = false;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            cpu.last_trap = (IvoryTrapVector)0;
            cpu.pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF800390F));
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 100U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                assert(ivory_cpu_run(&cpu, 100U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap == IVORY_TRAP_TRANSPORT);
            assert(cpu.last_fault_vma == UINT32_C(0x00003801));
            if (dc != NULL && dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && dc->jit != NULL) {
                assert(dc->jit->arena_resets == 0U);
                bool a_still_compiled = false;
                for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
                    if (dc->ppn_tags[0x36U][w] == (0x36U | IVORY_DCACHE_TT_FLAG) &&
                        dc->jit->pages[0x36U][w].compiled == 1U) {
                        a_still_compiled = true;
                    }
                }
                assert(a_still_compiled);
            }

            if (ti == 0U) {
                ref_cpu = cpu;
            } else {
                assert(cpu.instr_count == ref_cpu.instr_count);
                assert(cpu.cycle_count == ref_cpu.cycle_count);
                assert(cpu.pc.raw == ref_cpu.pc.raw);
                assert(cpu.sp.raw == ref_cpu.sp.raw);
                assert(cpu.fp.raw == ref_cpu.fp.raw);
                assert(cpu.cr.raw == ref_cpu.cr.raw);
                assert(cpu.last_trap == ref_cpu.last_trap);
                assert(cpu.last_fault_vma == ref_cpu.last_fault_vma);
            }
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    /* ----------------------------------------------------------------------
     * Part 3: Widened OP_ENTRY_REST_ACCEPTED (optional + spread rest + apply rest),
     *         OP_STACK_BLT_ADDRESS (non-overlap, overlap-down, overlap-up),
     *         OP_BLOCK_N_READ_TEST (intra-page taken + not-taken + back-edge IRQ)
     * ---------------------------------------------------------------------- */
    {
        IvoryCpu ref_cpu;
        IvoryWord ref_stk[32];
        uint32_t ref_stk_n = 0U;
        memset(&ref_cpu, 0, sizeof(ref_cpu));
        memset(ref_stk, 0, sizeof(ref_stk));

        for (size_t ti = 0U; ti < 7U; ti++) {
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
            }
            IvoryCpu cpu;
            IvoryMem mem;
            MerlinBoard board;
            IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003B00));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            cpu.zone_oldspace = (1U << 6);

            /* FP+2 = loop counter (40 iterations), FP+3 = acc (0) */
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 40U)) == IVORY_OK);
            assert(ivory_cpu_push(&cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

            /* Data block at 0x3D00..0x3D03 for OP_BLOCK_1_READ_TEST:
             *   0x3D00: Fixnum 10 (not oldspace -> not-taken)
             *   0x3D01: DTP_LIST Zone 2 (not oldspace -> not-taken)
             *   0x3D02: DTP_LIST Zone 6 (oldspace! -> taken!)
             *   0x3D03: Fixnum 99 */
            g_ram[0x3D00] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U);
            g_ram[0x3D01] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 27) | 0x10U);
            g_ram[0x3D02] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (6U << 27) | 0x20U);
            g_ram[0x3D03] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 99U);

            /* Callee at 0x3C00: OP_ENTRY_REST_ACCEPTED min=3 (1 req), max=4 (1 opt), rest allowed!
             * Full-word EVEN_PC dispatch table right after 0x3C00 (entry):
             *   0x3C01:E (nargs==3) -> BRANCH +12 -> 0x3C07:E (FP+2 + 100)
             *   0x3C02:E (nargs==4) -> BRANCH +6  -> 0x3C05:E (FP+2 + FP+3)
             *   0x3C03:E (rest)     -> returns FP+2 + FP+3 + 7 */
            g_ram[0x3C00] = pack_entry(OP_ENTRY_REST_ACCEPTED, 3U, 4U);
            g_ram[0x3C01] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_BRANCH, 12U), 0U); /* slot 2+12=14 (0x3C07:E) */
            g_ram[0x3C02] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_BRANCH, 6U), 0U);  /* slot 4+6=10  (0x3C05:E) */
            /* 0x3C03..0x3C04: rest entry (FP+2=arg1, FP+3=arg2, TOS=rest_list) */
            g_ram[0x3C03] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                      hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[0x3C04] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 7U),
                                      hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS));
            /* 0x3C05..0x3C06: nargs==4 (2 args, no rest) -> returns FP+2 + FP+3 */
            g_ram[0x3C05] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                      hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[0x3C06] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);
            /* 0x3C07..0x3C08: nargs==3 (1 arg, opt omitted) -> returns FP+2 + 100 */
            g_ram[0x3C07] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                      hw_enc(OP_ADD, IVORY_ADDR_IMMEDIATE, 100U));
            g_ram[0x3C08] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_RETURN_SINGLE, IVORY_REG_TOS), 0U);

            /* Caller page at 0x3B00 */
            uint32_t pc = 0x3B00U;
            /* (a) Call 0x3C00 with 1 arg (optional omitted: 5 -> 105) */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003C00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U),
                                    hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 2U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_POP, IVORY_ADDR_FP, 3U));
            /* (b) Call 0x3C00 with 2 args (optional supplied: 5, 10 -> 15) */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003C00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 3U),
                                    hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* (c) Call 0x3C00 with 4 spread args (nargs > max_b -> rest_slot: 5, 10, 20, 30 -> 5+10+7=22!) */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003C00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 20U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 30U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N, (1U << 8) | 5U),
                                    hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* (d) Call 0x3C00 with FINISH_CALL_N_APPLY and 2 spread args + NIL rest (apply && nargs==max_b -> rest_slot: 5+10+7=22!) */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CALL_COMPILED_EVEN, UINT32_C(0xF8003C00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 5U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_NIL, IVORY_VMA_EQUALS_PMA_BASE | IVORY_NIL_PMA);
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_FINISH_CALL_N_APPLY, (1U << 8) | 4U),
                                    hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* (e) OP_STACK_BLT_ADDRESS:
             *   Push [101, 102, 103, 104, 105] at FP+4..FP+8:
             *   1) Overlapping downward (to=FP+5, from=FP+6 -> moves [103,104,105] to FP+5..FP+7, SP=FP+7)
             *   2) Non-overlapping downward (push 201,202 at FP+8..FP+9; to=FP+4, from=FP+8 -> [201,202] at FP+4..FP+5, SP=FP+5)
             *   3) Overlapping upward (push 203 at FP+6; to=FP+5, from=FP+4 -> [201,202,203] at FP+5..FP+7, SP=FP+7)
             *   Then sum FP+5 + FP+6 + FP+7 into FP+3 and reset SP to FP+3! */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 101U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 102U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 103U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 104U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 105U),
                                    hw_enc(OP_PUSH_ADDRESS, IVORY_ADDR_FP, 5U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_STACK_BLT_ADDRESS, IVORY_ADDR_FP, 6U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 201U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 202U),
                                    hw_enc(OP_PUSH_ADDRESS, IVORY_ADDR_FP, 4U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_STACK_BLT_ADDRESS, IVORY_ADDR_FP, 8U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 203U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH_ADDRESS, IVORY_ADDR_FP, 5U),
                                    hw_enc(OP_STACK_BLT_ADDRESS, IVORY_ADDR_FP, 4U));
            /* Stack now has FP+4=201, FP+5=201, FP+6=202, FP+7=203 (SP=FP+7) */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 5U),
                                    hw_enc(OP_ADD, IVORY_ADDR_FP, 6U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ADD, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_POP, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* (f) OP_BLOCK_1_READ_TEST intra-page scan:
             *   Set ALU_CONTROL = OP1_OLDSPACEP (cond=026 << 16)
             *   Set BAR1 = 0xF8003D00; push target_pc (intra-page hit label) & op2=0
             *   Loop: BLOCK_1_READ_TEST (RAW_READ) -> scans 3D00 (nt), 3D01 (nt), 3D02 (taken -> hit!) */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, (026U << 16));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003D00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            uint32_t brt_hit_vma = UINT32_C(0xF8000000) + pc + 4U; /* 4 words ahead */
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, brt_hit_vma);
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* brt_loop (pc): BLOCK_1_READ_TEST (RAW_READ) | BRANCH -1 (back to brt_loop:EVEN!) */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT,
                                    hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6)),
                                    hw_imm10(OP_BRANCH, (uint16_t)(-1 & 0x3FF)));
            g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U); /* skipped */
            /* brt_hit_vma: discard target_pc & op2 (set SP back to FP+3), read BAR1, subtract 0xF8003D00 -> Fixnum 2! */
            assert((UINT32_C(0xF8000000) + pc) == brt_hit_vma);
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_FP, 3U),
                                    hw_imm10(OP_READ_INTERNAL_REGISTER, IVORY_REG_BAR_1));
            g_ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003D00));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POINTER_DIFFERENCE, IVORY_ADDR_SP, 0U),
                                    hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                    hw_enc(OP_NO_OP, 0U, 0U));
            /* Loop footer: dec FP+2; if != 0 branch back to 0x3B00:EVEN! */
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 2U),
                                    hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U));
            int32_t back_delta = 0 - (int32_t)((pc - 0x3B00U) * 2U + 1U);
            g_ram[pc++] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U),
                                    hw_imm10(OP_BRANCH_FALSE, (uint16_t)(back_delta & 0x3FF)));
            g_ram[pc++] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

            /* Warm up via 4-step slices so both 0x3B and 0x3C compile into JIT, then finish! */
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 50000U && !cpu.halted; s++) {
                    IvoryStatus st = ivory_cpu_step(&cpu);
                    assert(st == IVORY_OK || st == IVORY_HALTED);
                }
                assert(cpu.halted);
            } else {
                for (uint32_t sl = 0U; sl < 200U && !cpu.halted; sl++) {
                    IvoryStatus st = ivory_cpu_run(&cpu, 4U, 0U, false);
                    assert(st == IVORY_OK || st == IVORY_HALTED);
                }
                if (!cpu.halted) {
                    assert(ivory_cpu_run(&cpu, 50000U, 0U, false) == IVORY_HALTED);
                }
                if (dc != NULL && dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && dc->jit != NULL) {
                    assert(dc->jit->pages_compiled >= 2U);
                }
            }

            /* Expected per iter: 105 + 15 + 22 + 22 + (201+202+203=606) + 2 = 772; 40 * 772 = 30880! */
            IvoryWord acc_w = {0};
            assert(ivory_cpu_read_stack(&cpu, (uint32_t)cpu.fp.q.pointer + 3U, &acc_w) == IVORY_OK);
            assert(acc_w.q.data_type == DTP_FIXNUM && acc_w.q.pointer == 30880U);

            uint32_t sp_v = (uint32_t)cpu.sp.q.pointer;
            uint32_t fp_v = (uint32_t)cpu.fp.q.pointer;
            uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
            assert(nstk <= 32U);
            IvoryWord stk[32];
            for (uint32_t k = 0U; k < nstk; k++) {
                assert(ivory_cpu_read_stack(&cpu, fp_v + k, &stk[k]) == IVORY_OK);
            }
            if (ti == 0U) {
                ref_cpu = cpu;
                ref_stk_n = nstk;
                memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
            } else {
                assert(cpu.instr_count == ref_cpu.instr_count);
                assert(cpu.cycle_count == ref_cpu.cycle_count);
                assert(cpu.pc.raw == ref_cpu.pc.raw);
                assert(cpu.sp.raw == ref_cpu.sp.raw);
                assert(cpu.fp.raw == ref_cpu.fp.raw);
                assert(cpu.lp.raw == ref_cpu.lp.raw);
                assert(cpu.cr.raw == ref_cpu.cr.raw);
                assert(cpu.bar[1].raw == ref_cpu.bar[1].raw);
                assert(cpu.memory_data.raw == ref_cpu.memory_data.raw);
                assert(nstk == ref_stk_n);
                assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
            }
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    /* ----------------------------------------------------------------------
     * Part 4: OP_BLOCK_1_READ_TEST taken back-edge IRQ wakeup (7 tiers)
     * ---------------------------------------------------------------------- */
    {
        IvoryCpu irq_ref;
        memset(&irq_ref, 0, sizeof(irq_ref));
        for (size_t ti = 0U; ti < 7U; ti++) {
            if (tiers[ti] != NULL) {
                set_test_env_var("IVORY_ACCEL", tiers[ti]);
            }
            IvoryCpu cpu;
            IvoryMem mem;
            MerlinBoard board;
            IvoryDcache *dc = (tiers[ti] != NULL) ? ivory_dcache_init() : NULL;

            reset_test_env(&cpu, &mem, &board, UINT32_C(0xF8003E00));
            mem.dcache = dc;
            cpu.cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
            g_trap_mem[IVORY_TRAP_HIGH_PRIO_SEQ_BREAK] =
                ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_FEP, DTP_EVEN_PC, UINT32_C(0xF8003E80));
            g_ram[0x3E80] = pack_pair(IVORY_CDR_JUMP, hw_imm10(OP_HALT, 0U), 0U);

            /* 0x3D10 holds Fixnum 0; ALU_CONTROL = EQ (cond=010 << 16) with op2 = 0 -> ALWAYS taken! */
            g_ram[0x3D10] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
            g_ram[0x3E00] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, (010U << 16));
            g_ram[0x3E01] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                      hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[0x3E02] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8003D10));
            g_ram[0x3E03] = pack_pair(IVORY_CDR_NEXT, hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                      hw_enc(OP_NO_OP, 0U, 0U));
            /* Target PC = 0xF8003E06:EVEN (self-looping back-edge through BLOCK_1_READ_TEST!) */
            g_ram[0x3E04] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, UINT32_C(0xF8003E06));
            g_ram[0x3E05] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                      hw_enc(OP_NO_OP, 0U, 0U));
            g_ram[0x3E06] = pack_pair(IVORY_CDR_NEXT, hw_enc(OP_NO_OP, 0U, 0U),
                                      hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6)));

            /* Warm up 40 slices of 3 insns WITHOUT IRQ so page 0x3E compiles into JIT! */
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 120U; s++) {
                    assert(ivory_cpu_step(&cpu) == IVORY_OK);
                }
            } else {
                for (uint32_t sl = 0U; sl < 40U; sl++) {
                    assert(ivory_cpu_run(&cpu, 3U, 0U, false) == IVORY_OK);
                }
                if (dc != NULL && dc->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && dc->jit != NULL) {
                    assert(dc->jit->pages_compiled >= 1U);
                }
            }
            /* Now assert high-priority IRQ -> taken BLOCK_1_READ_TEST back-edge MUST wake up! */
            g_stub_high_irq_asserted = true;
            merlin_refresh_irq_cache(&board);
            if (tiers[ti] == NULL) {
                for (uint32_t s = 0U; s < 50U && !cpu.halted; s++) {
                    (void)ivory_cpu_step(&cpu);
                }
                assert(cpu.halted);
            } else {
                assert(ivory_cpu_run(&cpu, 50U, 0U, false) == IVORY_HALTED);
            }
            assert(cpu.last_trap == IVORY_TRAP_HIGH_PRIO_SEQ_BREAK);
            assert(cpu.pc.q.pointer == UINT32_C(0xF8003E80));
            if (ti == 0U) {
                irq_ref = cpu;
            } else {
                assert(cpu.instr_count == irq_ref.instr_count);
                assert(cpu.cycle_count == irq_ref.cycle_count);
                assert(cpu.pc.raw == irq_ref.pc.raw);
                assert(cpu.last_trap == irq_ref.last_trap);
            }
            if (dc != NULL) {
                ivory_dcache_destroy(dc);
            }
        }
    }

    set_test_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);
    printf("PASS: test_jit_wave2_arena_wx_and_core_lockstep\n");
}

int main(void) {
    test_cold_boot_and_internal_regs();
    test_stack_cache_spill_and_fill();
    test_sequencer_evcp_calls_and_closures();
    test_traps_fep_and_double_fault();
    test_sys_bar_mem_and_catch_bind();
    test_entry_rest_return_multi_and_block_ops();
    test_verifier_regressions();
    test_pre_trap_atomicity();
    test_trap_on_exit_and_chained_return();
    test_error_trap_microstates();
    test_boot_spy_halt_vector();
    test_dcache_and_threaded_loop();
    test_avx512_decode_and_pht_parity();
    test_zen4_asm_lockstep();
    test_ifetch_transport_stack_reloc_and_nmi_wake();
    test_wtl3164_fpa_hardware_fidelity();
    test_alu_enable_load_cin_and_checksums();
    test_alu_unify_and_loop_regressions();
    test_entry_apply_forwarded_cons_lockstep();
    test_phase_a_lockstep_regressions();
    test_phase_b_asm_waves_lockstep();
    test_option_a_call_return_sys_asm_lockstep();
    test_option_b_superinstructions_decode_and_lockstep();
    test_option_c_jit_x64_targeted_lockstep();
    test_jit_wave2_arena_wx_and_core_lockstep();
    printf("test_cpu_core: ALL TESTS PASSED\n");
    return 0;
}
