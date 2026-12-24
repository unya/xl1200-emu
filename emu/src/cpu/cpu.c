/*
 * SPDX-License-Identifier: MIT
 *
 * cpu.c — Symbolics Ivory Processor Core, Stack Cache, Sequencer & Trap Dispatch
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - docs/hardware-reference/{01,02}
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 *   - genera-original/sys.sct/i-sys/{sysdef.lisp,sysdf1.lisp,opdef.lisp}
 */

#include "ivory_emu.h"
#include "ivory_asm_offsets.h"
#include "ivory_jit_x64.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define IVORY_STACK_CACHE_MASK (IVORY_EMU_STACK_CACHE_SIZE - 1U)
#define IVORY_CANONICAL_NIL_VMA UINT32_C(0xF8041200)
#define IVORY_CANONICAL_T_VMA   UINT32_C(0xF8041208)
#define IVORY_DEFAULT_FP_VMA    UINT32_C(0xF8000100)

#define K_CPU_POINTER_DTP_MASK (                            \
    (UINT64_C(1) << DTP_NULL)                         |     \
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |     \
    (UINT64_C(1) << DTP_HEADER_P)                     |     \
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |     \
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |     \
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |     \
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |     \
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |     \
    (UINT64_C(1) << DTP_BIGNUM)                       |     \
    (UINT64_C(1) << DTP_BIG_RATIO)                    |     \
    (UINT64_C(1) << DTP_COMPLEX)                      |     \
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |     \
    (UINT64_C(1) << DTP_INSTANCE)                     |     \
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |     \
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |     \
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |     \
    (UINT64_C(1) << DTP_NIL)                          |     \
    (UINT64_C(1) << DTP_LIST)                         |     \
    (UINT64_C(1) << DTP_ARRAY)                        |     \
    (UINT64_C(1) << DTP_STRING)                       |     \
    (UINT64_C(1) << DTP_SYMBOL)                       |     \
    (UINT64_C(1) << DTP_LOCATIVE)                     |     \
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |     \
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |     \
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |     \
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |     \
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |     \
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |     \
    (UINT64_C(1) << DTP_EVEN_PC)                      |     \
    (UINT64_C(1) << DTP_ODD_PC)                       |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |     \
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |     \
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH)              \
)

static inline bool cpu_is_pointer_dtp(IvoryDataType dtp) {
    uint32_t t = (uint32_t)dtp;
    return (t < 64U) && (((K_CPU_POINTER_DTP_MASK >> t) & UINT64_C(1)) != 0U);
}

static inline bool cpu_is_oldspace_vma(const IvoryCpu *cpu, uint32_t ptr) {
    uint32_t zone = (ptr >> 27) & 0x1FU;
    if (zone == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        return false;
    }
    if (zone == IVORY_EPHEMERAL_ZONE) {
        if ((cpu->zone_oldspace & 1U) != 0U) {
            return true;
        }
        uint32_t level = (ptr >> 21) & 0x1FU;
        uint32_t half = (ptr >> 26) & 1U;
        return ((cpu->ephemeral_oldspace >> level) & 1U) == half;
    }
    return ((cpu->zone_oldspace >> zone) & 1U) != 0U;
}

static inline bool cpu_is_stack_cache_shadowed(const IvoryCpu *cpu, uint32_t vma) {
    uint32_t lo = cpu->stack_cache_lower_bound;
    if (lo == 0U && cpu->sp.q.pointer == 0U) {
        return false;
    }
    return (uint32_t)(vma - lo) < IVORY_EMU_STACK_CACHE_SIZE;
}

#if defined(__GNUC__) || defined(__clang__)
#define IVORY_LIKELY(x)   __builtin_expect(!!(x), 1)
#define IVORY_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define IVORY_NOINLINE    __attribute__((noinline))
#else
#define IVORY_LIKELY(x)   (x)
#define IVORY_UNLIKELY(x) (x)
#define IVORY_NOINLINE
#endif

static bool cpu_is_in_stack_cache(const IvoryCpu *cpu, uint32_t vma) {
    /*
     * Ivory stack-operand references (FP/LP/SP-relative, push, pop, frame header)
     * resolve via the 128-word stack cache indexed by VMA<6:0>, except for spilled
     * words immediately below stack_cache_lower_bound ([lb - 128, lb)). This
     * matches hardware during INVOKE-ON-FEP-STACK and stack switches
     * (istack.lisp:1546-1555) where FP/SP are relocated before lower_bound updates.
     */
    uint32_t lb = cpu->stack_cache_lower_bound;
    if ((uint32_t)(lb - vma - 1U) < IVORY_EMU_STACK_CACHE_SIZE) {
        return false;
    }
    return true;
}

static IvoryStatus cpu_mem_raw_read_vma(IvoryCpu *cpu, uint32_t vma, IvoryWord *out) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }
    return ivory_mem_cycle_read(cpu, vma, DTP_LOCATIVE, IVORY_MEM_RAW_READ, out, NULL);
}

static IvoryStatus cpu_mem_raw_write_vma(IvoryCpu *cpu, uint32_t vma, IvoryWord val) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }
    return ivory_mem_cycle_write(cpu, vma, DTP_LOCATIVE, IVORY_MEM_RAW_READ, val, NULL);
}

static IvoryStatus cpu_spill_stack_cache(IvoryCpu *cpu, uint32_t count) {
    if (count == 0U) {
        return IVORY_OK;
    }
    if (count > IVORY_EMU_STACK_CACHE_SIZE) {
        count = IVORY_EMU_STACK_CACHE_SIZE;
    }

    uint32_t spilled = 0U;
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t spill_vma = cpu->stack_cache_lower_bound;
        IvoryWord w = cpu->stack_cache[spill_vma & IVORY_STACK_CACHE_MASK];
        /* Advance lower bound before memory write so mem.c writes to RAM, not stack cache */
        cpu->stack_cache_lower_bound = spill_vma + 1U;
        spilled++;
        if (cpu->mem) {
            IvoryStatus st = cpu_mem_raw_write_vma(cpu, spill_vma, w);
            if (st != IVORY_OK) {
                cpu->stack_cache_overflow_limit += spilled;
                return st;
            }
        }
    }
    cpu->stack_cache_overflow_limit += (spilled >= 4U) ? spilled : 4U;
    return IVORY_OK;
}

static IvoryStatus cpu_fill_stack_cache_down_to(IvoryCpu *cpu, uint32_t target_vma) {
    if (target_vma >= cpu->stack_cache_lower_bound) {
        return IVORY_OK;
    }
    if ((uint32_t)(cpu->sp.q.pointer - target_vma) >= IVORY_EMU_STACK_CACHE_SIZE) {
        return IVORY_ERR_STACK_UNDERFLOW;
    }

    /* Hardware refills stack cache in strictly decreasing VMA order */
    uint32_t loaded = 0U;
    while (cpu->stack_cache_lower_bound > target_vma) {
        uint32_t load_vma = cpu->stack_cache_lower_bound - 1U;
        IvoryWord w = ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
        if (cpu->mem) {
            IvoryStatus st = cpu_mem_raw_read_vma(cpu, load_vma, &w);
            if (st != IVORY_OK) {
                cpu->stack_cache_overflow_limit -= loaded;
                return st;
            }
        }
        cpu->stack_cache_lower_bound = load_vma;
        cpu->stack_cache[load_vma & IVORY_STACK_CACHE_MASK] = w;
        loaded++;
    }
    cpu->stack_cache_overflow_limit -= loaded;
    return IVORY_OK;
}

void ivory_cpu_init(IvoryCpu *cpu, IvoryMem *mem) {
    if (!cpu) {
        return;
    }
    memset(cpu, 0, sizeof(*cpu));
    cpu->mem = mem;
    ivory_cpu_reset(cpu, UINT32_C(0xFFFE0040));
}

void ivory_cpu_reset(IvoryCpu *cpu, uint32_t entry_vma) {
    if (!cpu) {
        return;
    }
    IvoryMem *mem = cpu->mem;
    bool trace = cpu->trace_enabled;
    bool ext_clk = cpu->external_clock;
    memset(cpu, 0, sizeof(*cpu));
    cpu->mem = mem;
    cpu->trace_enabled = trace;
    cpu->external_clock = ext_clk;
    if (cpu->mem && cpu->mem->dcache) {
        ivory_dcache_flush(cpu->mem->dcache);
    }

    IvoryWord nil_word = ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
    IvoryWord t_word = ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, IVORY_CANONICAL_T_VMA);

    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, entry_vma);
    cpu->d_pc = cpu->pc;
    cpu->continuation = nil_word;

    cpu->cr.raw = 0U;
    cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_FEP;
    cpu->cr.bits.argument_size = 2U;

    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, IVORY_DEFAULT_FP_VMA);
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, IVORY_DEFAULT_FP_VMA + 2U);
    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, IVORY_DEFAULT_FP_VMA + 1U);
    cpu->macro_sp = cpu->sp;
    cpu->ea = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0U);

    for (size_t i = 0; i < 4U; i++) {
        cpu->bar[i] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0U);
    }

    cpu->chip_revision = 4U;
    cpu->icache_ctrl = 1U;
    cpu->prefetcher_ctrl = UINT32_C(0xFD);
    cpu->address_mask = UINT32_C(0xFFFFFFFF);
    ivory_fpa_reset(&cpu->fpa);
    cpu->ucode_rom_addr = 0U;
    cpu->ucode_rom_word_idx = 0U;
    cpu->trap_depth = 0;
    cpu->stack_cache_lower_bound = IVORY_DEFAULT_FP_VMA;
    cpu->stack_cache_overflow_limit = IVORY_DEFAULT_FP_VMA + 112U;

    for (size_t i = 0; i < 64U; i++) {
        cpu->scratchpad[i] = nil_word;
    }
    IvoryWord zero_fixnum = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    cpu->scratchpad[IVORY_REG_TOS - 01000] = nil_word;
    cpu->scratchpad[IVORY_REG_EVENT_COUNT - 01000] = zero_fixnum;
    /* Boot stack spans 0xF8000100..0xF8000EFF (cleanly below Boot Data Area 0xF8000F00) */
    cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000B00));
    cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000] = nil_word;
    cpu->scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000900));
    cpu->scratchpad[IVORY_REG_CONTROL_STACK_EXTRA_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000B00));
    cpu->scratchpad[IVORY_REG_BINDING_STACK_LIMIT - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000EFF));
    cpu->scratchpad[IVORY_REG_PHT_MASK - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_LIST_CACHE_LENGTH - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_STRUCTURE_CACHE_LENGTH - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_DYNAMIC_BINDING_CACHE_MASK - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE,
                        IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_FEP_MODE);
    cpu->scratchpad[IVORY_REG_MAPPING_TABLE_LENGTH - 01000] = zero_fixnum;
    cpu->scratchpad[IVORY_REG_STACK_FRAME_MAXIMUM_SIZE - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 128U);
    cpu->scratchpad[IVORY_REG_STACK_CACHE_DUMP_QUANTUM - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 64U);
    cpu->scratchpad[IVORY_REG_CONSTANT_NIL - 01000] = nil_word;
    cpu->scratchpad[IVORY_REG_CONSTANT_T - 01000] = t_word;

    for (size_t i = 0; i < IVORY_EMU_STACK_CACHE_SIZE; i++) {
        cpu->stack_cache[i] = nil_word;
    }
    /* Seed initial frame header words at FP[0..1] with CDR=3 (CDR_JUMP/error) */
    cpu->stack_cache[IVORY_DEFAULT_FP_VMA & IVORY_STACK_CACHE_MASK] =
        ivory_make_word(IVORY_CDR_JUMP, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
    cpu->stack_cache[(IVORY_DEFAULT_FP_VMA + 1U) & IVORY_STACK_CACHE_MASK] =
        ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, cpu->cr.raw);

    cpu->memory_data = nil_word;
    cpu->current_instruction = nil_word;
    cpu->immediate_reg = nil_word;
}

IvoryStatus ivory_cpu_read_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord *out) {
    if (!cpu || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (cpu_is_in_stack_cache(cpu, vma)) {
        *out = cpu->stack_cache[vma & IVORY_STACK_CACHE_MASK];
        return IVORY_OK;
    }
    return cpu_mem_raw_read_vma(cpu, vma, out);
}

IvoryStatus ivory_cpu_write_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord val) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (cpu_is_in_stack_cache(cpu, vma)) {
        cpu->stack_cache[vma & IVORY_STACK_CACHE_MASK] = val;
        if (vma == (uint32_t)cpu->sp.q.pointer) {
            cpu->scratchpad[0] = val;
        }
        return IVORY_OK;
    }
    return cpu_mem_raw_write_vma(cpu, vma, val);
}

IvoryStatus ivory_cpu_push(IvoryCpu *cpu, IvoryWord val) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t new_sp = (uint32_t)cpu->sp.q.pointer + 1U;
    uint32_t active = (uint32_t)(new_sp - cpu->stack_cache_lower_bound);
    /* Hardware stack-cache overflow comparator (istack.lisp:1534-1536):
     *   (= D.SP<6:2> stack-cache-overflow-limit<6:2>)
     * Plus range safety net for active in [112..128] so a missed OV band never
     * silently wraps the 128-word ring buffer while preserving stack switches. */
    bool ov_match = ((new_sp & 0x7CU) == (cpu->stack_cache_overflow_limit & 0x7CU)) &&
                    (active < IVORY_EMU_STACK_CACHE_SIZE);
    bool range_ov = (active >= 112U && active <= IVORY_EMU_STACK_CACHE_SIZE);
    if (ov_match || range_ov) {
        uint32_t quantum = (uint32_t)cpu->scratchpad[IVORY_REG_STACK_CACHE_DUMP_QUANTUM - 01000].q.pointer;
        if (quantum < 4U || quantum > 64U) {
            quantum = 64U;
        }
        uint32_t to_spill = quantum;
        if (range_ov && (active - 111U) > to_spill) {
            to_spill = active - 111U;
        }
        if (to_spill > active) {
            to_spill = active;
        }
        if (to_spill > 0U) {
            IvoryStatus st = cpu_spill_stack_cache(cpu, to_spill);
            if (st != IVORY_OK) {
                return st;
            }
            if (range_ov) {
                cpu->stack_cache_overflow_limit = cpu->stack_cache_lower_bound + 112U;
            }
        } else {
            cpu->stack_cache_overflow_limit = cpu->stack_cache_lower_bound + 112U;
        }
    }

    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_sp);
    cpu->stack_cache[new_sp & IVORY_STACK_CACHE_MASK] = val;
    cpu->scratchpad[0] = val;
    return IVORY_OK;
}

IvoryStatus ivory_cpu_pop(IvoryCpu *cpu, IvoryWord *out) {
    if (!cpu || !out) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
    if (cur_sp < cpu->stack_cache_lower_bound &&
        (uint32_t)(cpu->stack_cache_lower_bound - cur_sp) <= IVORY_EMU_STACK_CACHE_SIZE) {
        IvoryStatus st = cpu_fill_stack_cache_down_to(cpu, cur_sp);
        if (st != IVORY_OK) {
            return st;
        }
    }

    IvoryStatus st = ivory_cpu_read_stack(cpu, cur_sp, out);
    if (st != IVORY_OK) {
        return st;
    }

    uint32_t next_sp = cur_sp - 1U;
    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, next_sp);
    if (cpu_is_in_stack_cache(cpu, next_sp)) {
        cpu->scratchpad[0] = cpu->stack_cache[next_sp & IVORY_STACK_CACHE_MASK];
    }
    return IVORY_OK;
}

IvoryWord ivory_cpu_tos(const IvoryCpu *cpu) {
    if (!cpu) {
        return ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
    }
    uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
    if (cpu_is_in_stack_cache(cpu, cur_sp)) {
        return cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
    }
    if (cpu->mem) {
        IvoryWord w;
        if (ivory_mem_cycle_read((IvoryCpu *)cpu, cur_sp, DTP_LOCATIVE,
                                 IVORY_MEM_RAW_READ, &w, NULL) == IVORY_OK) {
            return w;
        }
    }
    return cpu->scratchpad[0];
}

IvoryStatus ivory_cpu_read_internal_reg(IvoryCpu *cpu, uint16_t reg_no, IvoryWord *out) {
    if (!cpu || !out) {
        return IVORY_ERR_INVALID_ARG;
    }

    IvoryWord res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);

    if (reg_no >= 01000U && reg_no <= 01077U) {
        uint16_t idx = (uint16_t)(reg_no - 01000U);
        if (idx == 0U) {
            res = ivory_cpu_tos(cpu);
        } else {
            res = cpu->scratchpad[idx];
        }
        res.q.cdr_code = IVORY_CDR_NEXT;
        *out = res;
        return IVORY_OK;
    }

    if (reg_no > 0652U) {
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    uint16_t bar_idx = (reg_no >> 7) & 3U;
    uint16_t base = reg_no & 0177U;

    if (bar_idx != 0U && base != 006U && base != 007U) {
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    switch (base) {
    case 0000U: res = cpu->ea; break;
    case 0001U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->fp.q.pointer);
        break;
    case 0002U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->lp.q.pointer);
        break;
    case 0003U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->sp.q.pointer);
        break;
    case 0004U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->macro_sp.q.pointer);
        break;
    case 0005U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu->stack_cache_lower_bound);
        break;
    case 0006U: {
        IvoryDataType dt = ((IvoryDataType)cpu->bar[bar_idx].q.data_type == DTP_PHYSICAL_ADDRESS)
                               ? DTP_PHYSICAL_ADDRESS
                               : DTP_LOCATIVE;
        res = ivory_make_word(IVORY_CDR_NEXT, dt, (uint32_t)cpu->bar[bar_idx].q.pointer);
        break;
    }
    case 0007U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                              ivory_pht_hash((uint32_t)cpu->bar[bar_idx].q.pointer));
        break;
    case 0010U: res = cpu->pc; break;
    case 0011U: res = cpu->d_pc; break;
    case 0012U: res = cpu->continuation; break;
    case 0013U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->alu_ctrl.raw); break;
    case 0014U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->cr.raw); break;
    case 0015U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->cr.bits.argument_size); break;
    case 0016U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->ephemeral_oldspace); break;
    case 0017U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->zone_oldspace); break;
    case 0020U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->chip_revision); break;
    case 0021U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->fp_coprocessor_present); break;
    case 0022U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U); break;
    case 0023U: {
        uint32_t pv = cpu->preempt_reg & 0x03U;
        if (cpu->mem && cpu->mem->board) {
            if (merlin_low_prio_irq_asserted(cpu->mem->board)) {
                pv |= 0x04U; /* bit <2>: low-priority sequence break pin */
            }
            if (merlin_high_prio_irq_asserted(cpu->mem->board)) {
                pv |= 0x08U; /* bit <3>: high-priority sequence break pin */
            }
        }
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, pv);
        break;
    }
    case 0024U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->icache_ctrl); break;
    case 0025U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->prefetcher_ctrl); break;
    case 0026U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->map_cache_ctrl); break;
    case 0027U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->memory_ctrl); break;
    case 0030U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->ecc_log); break;
    case 0031U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->ecc_log_addr); break;
    case 0034U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cpu->stack_cache_overflow_limit); break;
    case 0035U: {
        /* Active-low 6x32-bit microcode ROM slice (wired.lisp:748-924, Rev 4A checksum) */
        uint32_t inv_word = UINT32_C(0xFFFFFFFF);
        if (cpu->ucode_rom_addr == 0U) {
            if (cpu->ucode_rom_word_idx == 0U) {
                inv_word = ~UINT32_C(0x001D0017); /* ~#o7200027 -> CHECKSUM1 */
            } else if (cpu->ucode_rom_word_idx == 5U) {
                inv_word = ~UINT32_C(0xFFE39FE7); /* folds with CHECKSUM1 -> 40959 */
            }
        }
        cpu->ucode_rom_word_idx = (uint8_t)((cpu->ucode_rom_word_idx + 1U) % 6U);
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, inv_word);
        break;
    }
    case 0036U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->loop_counter); break;
    case 0037U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->address_mask); break;
    case 0040U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                              (uint32_t)cpu->current_instruction.entry_instr.max_args);
        break;
    case 0041U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                              ((uint32_t)cpu->current_instruction.packed_instr.even_instr >> 10) & 7U);
        break;
    case 0042U: res = cpu->current_instruction; break;
    case 0044U: res = cpu->memory_data; break;
    case 0045U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->data_pins); break;
    case 0046U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->extension_reg); break;
    case 0047U: res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->microsecond_clock); break;
    case 0050U:
        res = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                              (uint32_t)cpu->memory_data.array_header.short_length);
        break;
    default:
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    res.q.cdr_code = IVORY_CDR_NEXT;
    *out = res;
    return IVORY_OK;
}

IvoryStatus ivory_cpu_write_internal_reg(IvoryCpu *cpu, uint16_t reg_no, IvoryWord val) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (reg_no >= 01000U && reg_no <= 01077U) {
        uint16_t idx = (uint16_t)(reg_no - 01000U);
        cpu->scratchpad[idx] = val;
        if (idx == 0U) {
            return ivory_cpu_write_stack(cpu, (uint32_t)cpu->sp.q.pointer, val);
        }
        if ((reg_no == IVORY_REG_PHT_BASE || reg_no == IVORY_REG_PHT_MASK) && cpu->mem != NULL) {
            ivory_mem_invalidate_map_cache(cpu->mem);
        }
        return IVORY_OK;
    }

    if (reg_no > 0652U) {
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    uint16_t bar_idx = (reg_no >> 7) & 3U;
    uint16_t base = reg_no & 0177U;

    if (bar_idx != 0U &&
        base != 006U && base != 032U && base != 033U && base != 052U) {
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    switch (base) {
    case 0000U: cpu->ea = val; break;
    case 0001U:
        cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)val.q.pointer);
        break;
    case 0002U:
        cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)val.q.pointer);
        break;
    case 0003U:
        cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)val.q.pointer);
        if (cpu_is_in_stack_cache(cpu, (uint32_t)val.q.pointer)) {
            cpu->scratchpad[0] = cpu->stack_cache[val.q.pointer & IVORY_STACK_CACHE_MASK];
        }
        break;
    case 0005U: cpu->stack_cache_lower_bound = (uint32_t)val.q.pointer; break;
    case 0006U: {
        IvoryDataType dt = ((IvoryDataType)val.q.data_type == DTP_PHYSICAL_ADDRESS)
                               ? DTP_PHYSICAL_ADDRESS
                               : DTP_LOCATIVE;
        cpu->bar[bar_idx] = ivory_make_word(IVORY_CDR_NEXT, dt, (uint32_t)val.q.pointer);
        break;
    }
    case 0010U: cpu->pc = val; break;
    case 0012U: cpu->continuation = val; break;
    case 0013U: cpu->alu_ctrl.raw = (uint32_t)val.q.pointer; break;
    case 0014U: cpu->cr.raw = (uint32_t)val.q.pointer; break;
    case 0016U: {
        uint32_t nv = (uint32_t)val.q.pointer;
        if (nv != cpu->ephemeral_oldspace) {
            cpu->ephemeral_oldspace = nv;
            if (cpu->mem && cpu->mem->dcache) {
                IvoryDcache *dc = cpu->mem->dcache;
                (void)ivory_dcache_invalidate_oldspace(dc, false, true);
                dc->cached_zone_oldspace = cpu->zone_oldspace;
                dc->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
            }
        }
        break;
    }
    case 0017U: {
        uint32_t nv = (uint32_t)val.q.pointer;
        if (nv != cpu->zone_oldspace) {
            cpu->zone_oldspace = nv;
            if (cpu->mem && cpu->mem->dcache) {
                IvoryDcache *dc = cpu->mem->dcache;
                (void)ivory_dcache_invalidate_oldspace(dc, true, false);
                dc->cached_zone_oldspace = cpu->zone_oldspace;
                dc->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
            }
        }
        break;
    }
    case 0021U: cpu->fp_coprocessor_present = (uint32_t)val.q.pointer & 1U; break;
    case 0023U: cpu->preempt_reg = (uint32_t)val.q.pointer & 0x03U; break;
    case 0024U:
        cpu->icache_ctrl = (uint32_t)val.q.pointer;
        if (cpu->mem && (cpu->icache_ctrl & 1U) == 0U) {
            ivory_dcache_flush(cpu->mem->dcache);
            cpu->mem->map_epoch++;
            cpu->mem->code_map_epoch++;
        }
        break;
    case 0025U: cpu->prefetcher_ctrl = (uint32_t)val.q.pointer; break;
    case 0026U:
        cpu->map_cache_ctrl = (uint32_t)val.q.pointer;
        if (cpu->mem && (cpu->map_cache_ctrl & 1U) == 0U) {
            ivory_mem_invalidate_map_cache(cpu->mem);
        }
        break;
    case 0027U: cpu->memory_ctrl = (uint32_t)val.q.pointer; break;
    case 0032U:
        if (cpu->mem) {
            ivory_mem_invalidate_map_entry(cpu->mem, (uint32_t)cpu->bar[bar_idx].q.pointer);
        }
        break;
    case 0033U:
        if (cpu->mem) {
            ivory_mem_load_map_entry(cpu->mem, (uint32_t)cpu->bar[bar_idx].q.pointer,
                                     (uint32_t)val.q.pointer, false);
        }
        break;
    case 0034U: cpu->stack_cache_overflow_limit = (uint32_t)val.q.pointer; break;
    case 0035U:
        cpu->ucode_rom_addr = (uint32_t)val.q.pointer & 0x7FFU;
        cpu->ucode_rom_word_idx = 0U;
        break;
    case 0036U: cpu->loop_counter = (uint32_t)val.q.pointer; break;
    case 0037U: cpu->address_mask = (uint32_t)val.q.pointer; break;
    case 0043U: cpu->immediate_reg = val; break;
    case 0045U: cpu->data_pins = (uint32_t)val.q.pointer; break;
    case 0046U: cpu->extension_reg = (uint32_t)val.q.pointer; break;
    case 0047U: cpu->microsecond_clock = (uint32_t)val.q.pointer; break;
    case 0052U:
        if (cpu->mem) {
            ivory_mem_load_map_entry(cpu->mem, (uint32_t)cpu->bar[bar_idx].q.pointer,
                                     (uint32_t)val.q.pointer, true);
        }
        break;
    default:
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    return IVORY_OK;
}

void ivory_cpu_advance_pc_sequential(IvoryCpu *cpu, IvoryCdrCode seq_code, bool is_fullword) {
    if (!cpu) {
        return;
    }
    uint32_t vma = (uint32_t)cpu->pc.q.pointer;
    bool is_odd = (cpu->pc.q.data_type == DTP_ODD_PC);
    uint64_t hw_pc = ((uint64_t)vma << 1) | (is_odd ? 1U : 0U);
    uint64_t next_hw_pc;

    switch ((IvoryInstructionSequenceCode)seq_code) {
    case IVORY_SEQ_PC_MINUS_1:
        next_hw_pc = hw_pc - 1U;
        break;
    case IVORY_SEQ_PC_EVEN_2_ODD_3:
        next_hw_pc = hw_pc + (is_odd ? 3U : 2U);
        break;
    case IVORY_SEQ_PC_PLUS_1:
    default:
        next_hw_pc = hw_pc + (is_fullword ? 2U : 1U);
        break;
    }

    cpu->pc = ivory_make_word(IVORY_CDR_NEXT,
                              (next_hw_pc & 1U) ? DTP_ODD_PC : DTP_EVEN_PC,
                              (uint32_t)(next_hw_pc >> 1));
}

IvoryStatus ivory_cpu_take_trap_args(IvoryCpu *cpu, IvoryTrapVector trap,
                                     uint32_t fault_vma, uint32_t microstate, bool post_trap,
                                     const IvoryWord *extra_args, uint32_t num_extra_args) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (cpu->trap_depth > 0 ||
        (trap == IVORY_TRAP_STACK_OVERFLOW && cpu->cr.bits.trap_mode >= IVORY_TRAP_MODE_EXTRA_STACK)) {
        cpu->halted = true;
        cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
        snprintf(cpu->error_msg, sizeof(cpu->error_msg),
                 "Double fault taking trap 0o%04o (mode=%u, fault_vma=0x%08X)",
                 (unsigned)trap, (unsigned)cpu->cr.bits.trap_mode, fault_vma);
        return IVORY_ERR_DOUBLE_FAULT;
    }

    cpu->trap_depth++;

    cpu->last_trap = trap;
    cpu->last_fault_vma = fault_vma;

    uint32_t vec_vma;
    if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP) {
        vec_vma = (uint32_t)cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000].q.pointer;
    } else {
        vec_vma = IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)trap;
    }

    IvoryWord entry = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
    IvoryStatus st = cpu_mem_raw_read_vma(cpu, vec_vma, &entry);
    if (st != IVORY_OK) {
        cpu->trap_depth--;
        cpu->halted = true;
        cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
        snprintf(cpu->error_msg, sizeof(cpu->error_msg),
                 "Double fault reading trap vector at 0x%08X (st=%d)", vec_vma, (int)st);
        return IVORY_ERR_DOUBLE_FAULT;
    }

    IvoryDataType target_dtp = (IvoryDataType)entry.q.data_type;
    if (target_dtp == DTP_COMPILED_FUNCTION) {
        target_dtp = DTP_EVEN_PC;
    }
    if (target_dtp != DTP_EVEN_PC && target_dtp != DTP_ODD_PC) {
        cpu->trap_depth--;
        cpu->halted = true;
        cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
        snprintf(cpu->error_msg, sizeof(cpu->error_msg),
                 "Invalid trap vector entry tag 0o%02o at 0x%08X",
                 (unsigned)entry.q.data_type, vec_vma);
        return IVORY_ERR_DOUBLE_FAULT;
    }

    IvoryWord pull_apply_arg = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, fault_vma);
    if (!post_trap) {
        /* I-Machine Spec § 5.1 (p. 284): Restore stack to its state at instruction start */
        cpu->sp = cpu->macro_sp;
        uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
        if (cpu_is_in_stack_cache(cpu, sp_vma)) {
            cpu->scratchpad[0] = cpu->stack_cache[sp_vma & IVORY_STACK_CACHE_MASK];
        }
        /* I-Machine Spec § 5.5.9 (p. 293): pull-apply-args pops the apply argument
         * off the caller's stack before pushing the trap frame and preserves its tag. */
        if (trap == IVORY_TRAP_PULL_APPLY_ARGS && num_extra_args == 0U) {
            if (ivory_cpu_pop(cpu, &pull_apply_arg) != IVORY_OK) {
                cpu->trap_depth--;
                cpu->halted = true;
                cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
                return IVORY_ERR_DOUBLE_FAULT;
            }
            cpu->last_fault_vma = (uint32_t)pull_apply_arg.q.pointer;
            pull_apply_arg.q.cdr_code = IVORY_CDR_NEXT;
        }
    }

    uint32_t old_fp = (uint32_t)cpu->fp.q.pointer;
    uint32_t saved_cr_raw = cpu->cr.raw;
    if (post_trap && cpu->cr.bits.instruction_trace) {
        saved_cr_raw |= (1U << 27); /* trace_pending */
    }

    IvoryWord saved_cont = cpu->continuation;
    saved_cont.q.cdr_code = IVORY_CDR_JUMP;
    IvoryWord saved_cr = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, saved_cr_raw);

    if (ivory_cpu_push(cpu, saved_cont) != IVORY_OK ||
        ivory_cpu_push(cpu, saved_cr) != IVORY_OK) {
        cpu->trap_depth--;
        cpu->halted = true;
        cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
        return IVORY_ERR_DOUBLE_FAULT;
    }

    uint32_t new_fp = (uint32_t)cpu->sp.q.pointer - 1U;

    IvoryWord fault_pc = cpu->pc;
    fault_pc.q.cdr_code = IVORY_CDR_NEXT;

    /* Push standard trap arguments: (trap-vector-index, fault-pc, ...) */
    if (ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)trap)) != IVORY_OK ||
        ivory_cpu_push(cpu, fault_pc) != IVORY_OK) {
        cpu->trap_depth--;
        cpu->halted = true;
        cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
        return IVORY_ERR_DOUBLE_FAULT;
    }

    if (num_extra_args > 0U && extra_args != NULL) {
        for (uint32_t i = 0U; i < num_extra_args; i++) {
            IvoryWord arg = extra_args[i];
            arg.q.cdr_code = IVORY_CDR_NEXT;
            if (ivory_cpu_push(cpu, arg) != IVORY_OK) {
                cpu->trap_depth--;
                cpu->halted = true;
                cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
                return IVORY_ERR_DOUBLE_FAULT;
            }
        }
    } else if (trap == IVORY_TRAP_ERROR) {
        if (ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, microstate)) != IVORY_OK ||
            ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fault_vma)) != IVORY_OK) {
            cpu->trap_depth--;
            cpu->halted = true;
            cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
            return IVORY_ERR_DOUBLE_FAULT;
        }
    } else if (trap == IVORY_TRAP_TRANSPORT ||
               trap == IVORY_TRAP_MONITOR ||
               trap == IVORY_TRAP_PAGE_NOT_RESIDENT ||
               trap == IVORY_TRAP_PAGE_FAULT_REQUEST ||
               trap == IVORY_TRAP_PAGE_WRITE_FAULT ||
               trap == IVORY_TRAP_UNCORRECTABLE_MEM ||
               trap == IVORY_TRAP_MEMORY_BUS_ERROR) {
        if (ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, fault_vma)) != IVORY_OK) {
            cpu->trap_depth--;
            cpu->halted = true;
            cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
            return IVORY_ERR_DOUBLE_FAULT;
        }
    } else if (trap == IVORY_TRAP_PULL_APPLY_ARGS) {
        if (ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, microstate)) != IVORY_OK ||
            ivory_cpu_push(cpu, pull_apply_arg) != IVORY_OK) {
            cpu->trap_depth--;
            cpu->halted = true;
            cpu->last_status = IVORY_ERR_DOUBLE_FAULT;
            return IVORY_ERR_DOUBLE_FAULT;
        }
    }

    /* Update Control Register for trap frame */
    uint32_t new_mode = cpu->cr.bits.trap_mode;
    if ((uint32_t)entry.q.cdr_code > new_mode) {
        new_mode = (uint32_t)entry.q.cdr_code;
    }

    cpu->cr.bits.trap_mode = new_mode;
    cpu->cr.bits.extra_argument = 0U;
    cpu->cr.bits.trace_pending = 0U;
    cpu->cr.bits.call_trace = 0U;
    cpu->cr.bits.instruction_trace = 0U;
    cpu->cr.bits.call_started = 0U;
    cpu->cr.bits.apply = 0U;
    cpu->cr.bits.cleanup_in_progress = 0U;
    cpu->cr.bits.trap_on_exit = 0U;
    cpu->cr.bits.cleanup_bindings = 0U;
    cpu->cr.bits.cleanup_catch = 0U;
    cpu->cr.bits.value_disposition = IVORY_DISP_EFFECT;
    cpu->cr.bits.caller_frame_size = (new_fp - old_fp) & 0xFFU;
    cpu->cr.bits.argument_size = ((uint32_t)cpu->sp.q.pointer - new_fp + 1U) & 0xFFU;

    /* Set return address for return-kludge and transfer PC to trap handler */
    if (post_trap) {
        if (trap == (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_DECREMENT_TOS) ||
            trap == (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + OP_LOOP_INCREMENT_TOS_LESS_THAN)) {
            /*
             * Per I-Machine Spec pp. 167-168 and genera-original/sys.sct/i-sys/float.lisp:3184-3207,
             * loop instruction exception traps set CONTINUATION to the loop branch target
             * (PC + sign_extend_10(immed10)), not the sequential successor PC.
             */
            uint32_t hw_raw = (fault_pc.q.data_type == DTP_ODD_PC)
                                  ? (uint32_t)cpu->current_instruction.packed_instr.odd_instr
                                  : (uint32_t)cpu->current_instruction.packed_instr.even_instr;
            uint32_t imm10 = hw_raw & UINT32_C(0x3FF);
            int32_t offset = (imm10 & UINT32_C(0x200))
                                 ? (int32_t)(imm10 | UINT32_C(0xFFFFFC00))
                                 : (int32_t)imm10;
            uint64_t cur_hw = ((uint64_t)fault_pc.q.pointer << 1) |
                              ((fault_pc.q.data_type == DTP_ODD_PC) ? 1ULL : 0ULL);
            uint64_t tgt_hw = (uint64_t)((int64_t)cur_hw + (int64_t)offset);
            cpu->continuation = ivory_make_word(IVORY_CDR_NEXT,
                                                (tgt_hw & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,
                                                (uint32_t)(tgt_hw >> 1));
        } else {
            bool is_fw = !ivory_is_packed_instruction(cpu->current_instruction);
            ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)cpu->current_instruction.q.cdr_code, is_fw);
            cpu->continuation = cpu->pc;
        }
    } else {
        cpu->continuation = fault_pc;
    }

    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_fp);
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->sp.q.pointer + 1U);
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, target_dtp, (uint32_t)entry.q.pointer);

    cpu->trap_depth--;
    cpu->last_status = IVORY_TRAP_TAKEN;

    /* Per I-Machine Spec §5.1-5.2, trap entry performs a finish-call and checks
     * control-stack overflow against the active trap mode's stack limit. */
    uint32_t post_sp = (uint32_t)cpu->sp.q.pointer;
    if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
        uint32_t limit = (uint32_t)cpu->scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000].q.pointer;
        if (limit > 0U && post_sp > limit) {
            cpu->macro_sp = cpu->sp;
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_STACK_OVERFLOW, post_sp, 0U, false);
        }
    } else if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK) {
        uint32_t extra_limit =
            (uint32_t)cpu->scratchpad[IVORY_REG_CONTROL_STACK_EXTRA_LIMIT - 01000].q.pointer;
        if (extra_limit > 0U && post_sp > extra_limit) {
            cpu->macro_sp = cpu->sp;
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_STACK_OVERFLOW, post_sp, 0U, false);
        }
    }

    return IVORY_TRAP_TAKEN;
}

IvoryStatus ivory_cpu_take_trap(IvoryCpu *cpu, IvoryTrapVector trap,
                                uint32_t fault_vma, uint32_t microstate, bool post_trap) {
    return ivory_cpu_take_trap_args(cpu, trap, fault_vma, microstate, post_trap, NULL, 0U);
}

IvoryStatus ivory_cpu_assert_reset_pin(IvoryCpu *cpu) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t vec_vma = (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP)
                           ? (uint32_t)cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000].q.pointer
                           : (IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)IVORY_TRAP_RESET);
    IvoryWord entry = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
    if (!cpu->mem || !ivory_mem_peek_vma(cpu, vec_vma, &entry, NULL)) {
        cpu->halted = true;
        cpu->last_status = IVORY_HALTED;
        return IVORY_HALTED;
    }
    IvoryDataType dtp = (IvoryDataType)entry.q.data_type;
    if (dtp != DTP_EVEN_PC && dtp != DTP_ODD_PC && dtp != DTP_COMPILED_FUNCTION) {
        cpu->halted = true;
        cpu->last_status = IVORY_HALTED;
        return IVORY_HALTED;
    }
    if (cpu->mem->board != NULL) {
        merlin_service_dma(cpu->mem->board, cpu);
    }
    cpu->halted = false;
    cpu->macro_sp = cpu->sp;
    return ivory_cpu_take_trap(cpu, IVORY_TRAP_RESET,
                               (uint32_t)cpu->pc.q.pointer, 0U, false);
}

IvoryStatus ivory_cpu_assert_init(IvoryCpu *cpu) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (cpu->mem) {
        ivory_mem_invalidate_map_cache(cpu->mem);
    }
    ivory_cpu_reset(cpu, IVORY_BOOT_COMM_AREA_VMA + 0100U);
    return IVORY_OK;
}

enum {
    CPU_OP_ROUTE_TRAP  = 0U,
    CPU_OP_ROUTE_STACK = 1U,
    CPU_OP_ROUTE_ARITH = 2U,
    CPU_OP_ROUTE_LISP  = 3U,
    CPU_OP_ROUTE_CALL  = 4U,
    CPU_OP_ROUTE_SYS   = 5U
};

static const uint8_t k_opcode_router[256] = {
    /* Call, frame, binding & catch instructions -> isa_call.c (19 opcodes) */
    [OP_BIND_LOCATIVE]                                = CPU_OP_ROUTE_CALL,
    [OP_RESTORE_BINDING_STACK]                        = CPU_OP_ROUTE_CALL,
    [OP_START_CALL]                                   = CPU_OP_ROUTE_CALL,
    [OP_JUMP]                                         = CPU_OP_ROUTE_CALL,
    [OP_LOCATE_LOCALS]                                = CPU_OP_ROUTE_CALL,
    [OP_CATCH_CLOSE]                                  = CPU_OP_ROUTE_CALL,
    [OP_RETURN_MULTIPLE]                              = CPU_OP_ROUTE_CALL,
    [OP_RETURN_KLUDGE]                                = CPU_OP_ROUTE_CALL,
    [OP_TAKE_VALUES]                                  = CPU_OP_ROUTE_CALL,
    [OP_UNBIND_N]                                     = CPU_OP_ROUTE_CALL,
    [OP_RETURN_SINGLE]                                = CPU_OP_ROUTE_CALL,
    [OP_FINISH_CALL_N]                                = CPU_OP_ROUTE_CALL,
    [OP_FINISH_CALL_N_APPLY]                          = CPU_OP_ROUTE_CALL,
    [OP_FINISH_CALL_TOS]                              = CPU_OP_ROUTE_CALL,
    [OP_FINISH_CALL_TOS_APPLY]                        = CPU_OP_ROUTE_CALL,
    [OP_ENTRY_REST_ACCEPTED]                          = CPU_OP_ROUTE_CALL,
    [OP_ENTRY_REST_NOT_ACCEPTED]                      = CPU_OP_ROUTE_CALL,
    [OP_BIND_LOCATIVE_TO_VALUE]                       = CPU_OP_ROUTE_CALL,
    [OP_CATCH_OPEN]                                   = CPU_OP_ROUTE_CALL,

    /* System, BAR, internal reg, memory & subprimitive instructions -> isa_sys.c (46 opcodes) */
    [OP_EPHEMERALP]                                   = CPU_OP_ROUTE_SYS,
    [OP_TAG]                                          = CPU_OP_ROUTE_SYS,
    [OP_PROC_BREAKPOINT]                              = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_0_WRITE]                                = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_1_WRITE]                                = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_2_WRITE]                                = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_3_WRITE]                                = CPU_OP_ROUTE_SYS,
    [OP_CHECK_PREEMPT_REQUEST]                        = CPU_OP_ROUTE_SYS,
    [OP_NO_OP]                                        = CPU_OP_ROUTE_SYS,
    [OP_HALT]                                         = CPU_OP_ROUTE_SYS,
    [OP_MEMORY_READ]                                  = CPU_OP_ROUTE_SYS,
    [OP_MEMORY_READ_ADDRESS]                          = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_0_READ]                                 = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_1_READ]                                 = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_2_READ]                                 = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_3_READ]                                 = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_0_READ_SHIFT]                           = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_1_READ_SHIFT]                           = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_2_READ_SHIFT]                           = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_3_READ_SHIFT]                           = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_0_READ_TEST]                            = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_1_READ_TEST]                            = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_2_READ_TEST]                            = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_3_READ_TEST]                            = CPU_OP_ROUTE_SYS,
    [OP_POINTER_INCREMENT]                            = CPU_OP_ROUTE_SYS,
    [OP_SET_CDR_CODE_1]                               = CPU_OP_ROUTE_SYS,
    [OP_SET_CDR_CODE_2]                               = CPU_OP_ROUTE_SYS,
    [OP_READ_INTERNAL_REGISTER]                       = CPU_OP_ROUTE_SYS,
    [OP_WRITE_INTERNAL_REGISTER]                      = CPU_OP_ROUTE_SYS,
    [OP_COPROCESSOR_READ]                             = CPU_OP_ROUTE_SYS,
    [OP_COPROCESSOR_WRITE]                            = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_0_READ_ALU]                             = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_1_READ_ALU]                             = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_2_READ_ALU]                             = CPU_OP_ROUTE_SYS,
    [OP_BLOCK_3_READ_ALU]                             = CPU_OP_ROUTE_SYS,
    [OP_P_LDB]                                        = CPU_OP_ROUTE_SYS,
    [OP_P_TAG_LDB]                                    = CPU_OP_ROUTE_SYS,
    [OP_POINTER_PLUS]                                 = CPU_OP_ROUTE_SYS,
    [OP_POINTER_DIFFERENCE]                           = CPU_OP_ROUTE_SYS,
    [OP_STORE_CONDITIONAL]                            = CPU_OP_ROUTE_SYS,
    [OP_MEMORY_WRITE]                                 = CPU_OP_ROUTE_SYS,
    [OP_P_STORE_CONTENTS]                             = CPU_OP_ROUTE_SYS,
    [OP_MERGE_CDR_NO_POP]                             = CPU_OP_ROUTE_SYS,
    [OP_P_DPB]                                        = CPU_OP_ROUTE_SYS,
    [OP_P_TAG_DPB]                                    = CPU_OP_ROUTE_SYS,
    [OP_HACK]                                         = CPU_OP_ROUTE_SYS,

    /* Stack movement, predicates, branches & loops -> isa_stack.c (54 opcodes) */
    [OP_ZEROP]                                        = CPU_OP_ROUTE_STACK,
    [OP_MINUSP]                                       = CPU_OP_ROUTE_STACK,
    [OP_PLUSP]                                        = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_0]                                = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_1]                                = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_2]                                = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_3]                                = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_NO_POP_0]                         = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_NO_POP_1]                         = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_NO_POP_2]                         = CPU_OP_ROUTE_STACK,
    [OP_TYPE_MEMBER_NO_POP_3]                         = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE]                                  = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_ELSE_EXTRA_POP]                   = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_AND_EXTRA_POP]                    = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_EXTRA_POP]                        = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_NO_POP]                           = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_AND_NO_POP]                       = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_ELSE_NO_POP]                      = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP] = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE]                                 = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_ELSE_EXTRA_POP]                  = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_AND_EXTRA_POP]                   = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_EXTRA_POP]                       = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_NO_POP]                          = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_AND_NO_POP]                      = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_ELSE_NO_POP]                     = CPU_OP_ROUTE_STACK,
    [OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP] = CPU_OP_ROUTE_STACK,
    [OP_PUSH]                                         = CPU_OP_ROUTE_STACK,
    [OP_PUSH_N_NILS]                                  = CPU_OP_ROUTE_STACK,
    [OP_PUSH_ADDRESS_SP_RELATIVE]                     = CPU_OP_ROUTE_STACK,
    [OP_PUSH_ADDRESS]                                 = CPU_OP_ROUTE_STACK,
    [OP_SET_SP_TO_ADDRESS]                            = CPU_OP_ROUTE_STACK,
    [OP_SET_SP_TO_ADDRESS_SAVE_TOS]                   = CPU_OP_ROUTE_STACK,
    [OP_BRANCH]                                       = CPU_OP_ROUTE_STACK,
    [OP_LOOP_DECREMENT_TOS]                           = CPU_OP_ROUTE_STACK,
    [OP_STACK_BLT]                                    = CPU_OP_ROUTE_STACK,
    [OP_EQUAL_NUMBER]                                 = CPU_OP_ROUTE_STACK,
    [OP_LESSP]                                        = CPU_OP_ROUTE_STACK,
    [OP_GREATERP]                                     = CPU_OP_ROUTE_STACK,
    [OP_EQL]                                          = CPU_OP_ROUTE_STACK,
    [OP_EQUAL_NUMBER_NO_POP]                          = CPU_OP_ROUTE_STACK,
    [OP_LESSP_NO_POP]                                 = CPU_OP_ROUTE_STACK,
    [OP_GREATERP_NO_POP]                              = CPU_OP_ROUTE_STACK,
    [OP_EQL_NO_POP]                                   = CPU_OP_ROUTE_STACK,
    [OP_EQ]                                           = CPU_OP_ROUTE_STACK,
    [OP_LOGTEST]                                      = CPU_OP_ROUTE_STACK,
    [OP_EQ_NO_POP]                                    = CPU_OP_ROUTE_STACK,
    [OP_LOGTEST_NO_POP]                               = CPU_OP_ROUTE_STACK,
    [OP_UNSIGNED_LESSP]                               = CPU_OP_ROUTE_STACK,
    [OP_UNSIGNED_LESSP_NO_POP]                        = CPU_OP_ROUTE_STACK,
    [OP_POP]                                          = CPU_OP_ROUTE_STACK,
    [OP_MOVEM]                                        = CPU_OP_ROUTE_STACK,
    [OP_STACK_BLT_ADDRESS]                            = CPU_OP_ROUTE_STACK,
    [OP_LOOP_INCREMENT_TOS_LESS_THAN]                 = CPU_OP_ROUTE_STACK,

    /* Arithmetic, ALU, bitwise, shifts & field extraction -> isa_arith.c (34 opcodes) */
    [OP_UNARY_MINUS]                                  = CPU_OP_ROUTE_ARITH,
    [OP_INCREMENT]                                    = CPU_OP_ROUTE_ARITH,
    [OP_DECREMENT]                                    = CPU_OP_ROUTE_ARITH,
    [OP_LDB]                                          = CPU_OP_ROUTE_ARITH,
    [OP_CHAR_LDB]                                     = CPU_OP_ROUTE_ARITH,
    [OP_MULTIPLY]                                     = CPU_OP_ROUTE_ARITH,
    [OP_QUOTIENT]                                     = CPU_OP_ROUTE_ARITH,
    [OP_CEILING]                                      = CPU_OP_ROUTE_ARITH,
    [OP_FLOOR]                                        = CPU_OP_ROUTE_ARITH,
    [OP_TRUNCATE]                                     = CPU_OP_ROUTE_ARITH,
    [OP_ROUND]                                        = CPU_OP_ROUTE_ARITH,
    [OP_REMAINDER]                                    = CPU_OP_ROUTE_ARITH,
    [OP_RATIONAL_QUOTIENT]                            = CPU_OP_ROUTE_ARITH,
    [OP_MIN]                                          = CPU_OP_ROUTE_ARITH,
    [OP_MAX]                                          = CPU_OP_ROUTE_ARITH,
    [OP_ALU]                                          = CPU_OP_ROUTE_ARITH,
    [OP_LOGAND]                                       = CPU_OP_ROUTE_ARITH,
    [OP_LOGXOR]                                       = CPU_OP_ROUTE_ARITH,
    [OP_LOGIOR]                                       = CPU_OP_ROUTE_ARITH,
    [OP_ROT]                                          = CPU_OP_ROUTE_ARITH,
    [OP_LSH]                                          = CPU_OP_ROUTE_ARITH,
    [OP_MULTIPLY_DOUBLE]                              = CPU_OP_ROUTE_ARITH,
    [OP_LSHC_BIGNUM_STEP]                             = CPU_OP_ROUTE_ARITH,
    [OP_ASH]                                          = CPU_OP_ROUTE_ARITH,
    [OP_ADD]                                          = CPU_OP_ROUTE_ARITH,
    [OP_SUB]                                          = CPU_OP_ROUTE_ARITH,
    [OP_32_BIT_PLUS]                                  = CPU_OP_ROUTE_ARITH,
    [OP_32_BIT_DIFFERENCE]                            = CPU_OP_ROUTE_ARITH,
    [OP_ADD_BIGNUM_STEP]                              = CPU_OP_ROUTE_ARITH,
    [OP_SUB_BIGNUM_STEP]                              = CPU_OP_ROUTE_ARITH,
    [OP_MULTIPLY_BIGNUM_STEP]                         = CPU_OP_ROUTE_ARITH,
    [OP_DIVIDE_BIGNUM_STEP]                           = CPU_OP_ROUTE_ARITH,
    [OP_DPB]                                          = CPU_OP_ROUTE_ARITH,
    [OP_CHAR_DPB]                                     = CPU_OP_ROUTE_ARITH,

    /* Lists, arrays, lexical/instance vars, logic & dispatch -> isa_lisp.c (66 opcodes) */
    [OP_CAR]                                          = CPU_OP_ROUTE_LISP,
    [OP_CDR]                                          = CPU_OP_ROUTE_LISP,
    [OP_ENDP]                                         = CPU_OP_ROUTE_LISP,
    [OP_SETUP_1D_ARRAY]                               = CPU_OP_ROUTE_LISP,
    [OP_SETUP_FORCE_1D_ARRAY]                         = CPU_OP_ROUTE_LISP,
    [OP_DEREFERENCE]                                  = CPU_OP_ROUTE_LISP,
    [OP_LOGIC_TAIL_TEST]                              = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_0]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_1]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_2]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_3]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_4]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_5]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_6]                           = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LEXICAL_VAR_7]                           = CPU_OP_ROUTE_LISP,
    [OP_GENERIC_DISPATCH]                             = CPU_OP_ROUTE_LISP,
    [OP_MESSAGE_DISPATCH]                             = CPU_OP_ROUTE_LISP,
    [OP_PUSH_GLOBAL_LOGIC_VARIABLE]                   = CPU_OP_ROUTE_LISP,
    [OP_PUSH_LOCAL_LOGIC_VARIABLES]                   = CPU_OP_ROUTE_LISP,
    [OP_PUSH_INSTANCE_VARIABLE]                       = CPU_OP_ROUTE_LISP,
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE]               = CPU_OP_ROUTE_LISP,
    [OP_PUSH_INSTANCE_VARIABLE_ORDERED]               = CPU_OP_ROUTE_LISP,
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED]       = CPU_OP_ROUTE_LISP,
    [OP_SET_TO_CAR]                                   = CPU_OP_ROUTE_LISP,
    [OP_SET_TO_CDR]                                   = CPU_OP_ROUTE_LISP,
    [OP_SET_TO_CDR_PUSH_CAR]                          = CPU_OP_ROUTE_LISP,
    [OP_RPLACA]                                       = CPU_OP_ROUTE_LISP,
    [OP_RPLACD]                                       = CPU_OP_ROUTE_LISP,
    [OP_RGETF]                                        = CPU_OP_ROUTE_LISP,
    [OP_MEMBER]                                       = CPU_OP_ROUTE_LISP,
    [OP_ASSOC]                                        = CPU_OP_ROUTE_LISP,
    [OP_UNIFY]                                        = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_0]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_1]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_2]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_3]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_4]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_5]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_6]                            = CPU_OP_ROUTE_LISP,
    [OP_POP_LEXICAL_VAR_7]                            = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_0]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_1]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_2]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_3]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_4]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_5]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_6]                          = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_LEXICAL_VAR_7]                          = CPU_OP_ROUTE_LISP,
    [OP_ASET_1]                                       = CPU_OP_ROUTE_LISP,
    [OP_ALLOCATE_LIST_BLOCK]                          = CPU_OP_ROUTE_LISP,
    [OP_AREF_1]                                       = CPU_OP_ROUTE_LISP,
    [OP_ALOC_1]                                       = CPU_OP_ROUTE_LISP,
    [OP_STORE_ARRAY_LEADER]                           = CPU_OP_ROUTE_LISP,
    [OP_ALLOCATE_STRUCTURE_BLOCK]                     = CPU_OP_ROUTE_LISP,
    [OP_ARRAY_LEADER]                                 = CPU_OP_ROUTE_LISP,
    [OP_ALOC_LEADER]                                  = CPU_OP_ROUTE_LISP,
    [OP_POP_INSTANCE_VARIABLE]                        = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_INSTANCE_VARIABLE]                      = CPU_OP_ROUTE_LISP,
    [OP_POP_INSTANCE_VARIABLE_ORDERED]                = CPU_OP_ROUTE_LISP,
    [OP_MOVEM_INSTANCE_VARIABLE_ORDERED]              = CPU_OP_ROUTE_LISP,
    [OP_INSTANCE_REF]                                 = CPU_OP_ROUTE_LISP,
    [OP_INSTANCE_SET]                                 = CPU_OP_ROUTE_LISP,
    [OP_INSTANCE_LOC]                                 = CPU_OP_ROUTE_LISP,
    [OP_SET_TAG]                                      = CPU_OP_ROUTE_LISP,
    [OP_FAST_AREF_1]                                  = CPU_OP_ROUTE_LISP,
    [OP_FAST_ASET_1]                                  = CPU_OP_ROUTE_LISP,
};

static const uint8_t k_always_sets_pc[256] = {
    [OP_JUMP]                         = 1U,
    [OP_BRANCH]                       = 1U,
    [OP_LOOP_DECREMENT_TOS]           = 1U,
    [OP_LOOP_INCREMENT_TOS_LESS_THAN] = 1U,
    [OP_FINISH_CALL_N]                = 1U,
    [OP_FINISH_CALL_N_APPLY]          = 1U,
    [OP_FINISH_CALL_TOS]              = 1U,
    [OP_FINISH_CALL_TOS_APPLY]        = 1U,
    [OP_ENTRY_REST_ACCEPTED]          = 1U,
    [OP_ENTRY_REST_NOT_ACCEPTED]      = 1U,
    [OP_RETURN_SINGLE]                = 1U,
    [OP_RETURN_MULTIPLE]              = 1U,
    [OP_RETURN_KLUDGE]                = 1U,
};

static inline IvoryStatus cpu_dispatch_packed_opcode(IvoryCpu *cpu, IvoryHalfwordInstr hw, uint8_t op) {
    switch (k_opcode_router[op]) {
    case CPU_OP_ROUTE_STACK:
        return ivory_isa_exec_stack(cpu, hw);
    case CPU_OP_ROUTE_ARITH:
        return ivory_isa_exec_arith(cpu, hw);
    case CPU_OP_ROUTE_LISP:
        return ivory_isa_exec_lisp(cpu, hw);
    case CPU_OP_ROUTE_CALL:
        return ivory_isa_exec_call(cpu, hw);
    case CPU_OP_ROUTE_SYS:
        return ivory_isa_exec_sys(cpu, hw);
    default:
        return ivory_cpu_take_trap(cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                                   (uint32_t)cpu->pc.q.pointer, op, true);
    }
}

/* Fallback stack-local 64-entry I-cache size when dcache is unavailable */
#define CPU_ICACHE_FALLBACK_SLOTS 64U
#define CPU_ICACHE_FALLBACK_MASK  (CPU_ICACHE_FALLBACK_SLOTS - 1U)

static void cpu_service_kbd_nmi(IvoryCpu *cpu, MerlinBoard *board) {
    if (board == NULL || !board->console.kbd_nmi_pending) {
        return;
    }
    board->console.kbd_nmi_pending = false;
    if (cpu == NULL || cpu->mem == NULL) {
        return;
    }
    /*
     * Drain pending console SLB RX DMA into io_sram BEFORE taking the reset
     * trap so PROCESS-RESET-TRAP sees the Function/modifier chord bytes.
     */
    merlin_service_dma(board, cpu);
    /*
     * Assert Ivory RESET pin (0o5101) when a valid reset-trap vector is installed
     * (via fep_mode_trap_vector_address in TM_FEP, or 0xF8040A41 otherwise);
     * ignore cleanly during early Boot PROM before any handler is installed.
     */
    uint32_t vec_vma = (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP)
                           ? (uint32_t)cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000].q.pointer
                           : (IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)IVORY_TRAP_RESET);
    IvoryWord vec = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
    if (!ivory_mem_peek_vma(cpu, vec_vma, &vec, NULL)) {
        return;
    }
    IvoryDataType dtp = (IvoryDataType)vec.q.data_type;
    if (dtp != DTP_EVEN_PC && dtp != DTP_ODD_PC && dtp != DTP_COMPILED_FUNCTION) {
        return;
    }
    (void)ivory_cpu_assert_reset_pin(cpu);
    board->console.cpu_halted = cpu->halted;
}

static inline IvoryStatus cpu_step_internal(IvoryCpu *cpu, IvoryIcL0Entry *ic, uint32_t ic_mask) {
    if (IVORY_UNLIKELY(!cpu)) {
        return IVORY_ERR_INVALID_ARG;
    }

    IvoryMem *mem = cpu->mem;
    MerlinBoard *board = (mem != NULL) ? mem->board : NULL;

    /* Per I-Machine Spec §5.5, RESET pin / h-c-FUNCTION wakes a halted CPU. */
    if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
        cpu_service_kbd_nmi(cpu, board);
        if (cpu->last_trap == IVORY_TRAP_RESET && !cpu->halted) {
            return IVORY_TRAP_TAKEN;
        }
    }

    if (IVORY_UNLIKELY(cpu->halted)) {
        return IVORY_HALTED;
    }

    /* Record instruction-start SP before any pre-fetch or instruction pre-trap */
    cpu->macro_sp = cpu->sp;

    /* Check asynchronous interrupts / preempt / trace pending before fetch
     * Priority per I-Machine Spec § 5.5.6-5.5.7 (pp. 290-292):
     *   1. HIGH_PRIO_SEQ_BREAK (0o5111) when trap_mode <= EXTRA_STACK (1)
     *   2. LOW_PRIO_SEQ_BREAK  (0o5110) when trap_mode == EMULATOR (0)
     *   3. PREEMPT_REQUEST     (0o5105) when preempt_pending && trap_mode == EMULATOR (0)
     *   4. TRACE               (0o5104) when cr.trace_pending
     */
    if (IVORY_LIKELY(!cpu->cr.bits.call_started)) {
        if (IVORY_UNLIKELY((board != NULL && board->irq_active_cached != 0U) ||
                           (cpu->preempt_reg & 0x01U) != 0U ||
                           cpu->cr.bits.trace_pending != 0U)) {
            if (board != NULL && board->irq_active_cached != 0U) {
                if (merlin_high_prio_irq_asserted(board) &&
                    cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) {
                    return ivory_cpu_take_trap(cpu, IVORY_TRAP_HIGH_PRIO_SEQ_BREAK,
                                               (uint32_t)cpu->pc.q.pointer, 0U, false);
                }
                if (merlin_low_prio_irq_asserted(board) &&
                    cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                    return ivory_cpu_take_trap(cpu, IVORY_TRAP_LOW_PRIO_SEQ_BREAK,
                                               (uint32_t)cpu->pc.q.pointer, 0U, false);
                }
            }
            if ((cpu->preempt_reg & 0x01U) != 0U &&
                cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_PREEMPT_REQUEST,
                                           (uint32_t)cpu->pc.q.pointer, 0U, false);
            }
            if (cpu->cr.bits.trace_pending != 0U) {
                cpu->cr.bits.trace_pending = 0U;
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRACE,
                                           (uint32_t)cpu->pc.q.pointer, 0U, false);
            }
        }
    }

    IvoryDataType pc_dtp = (IvoryDataType)cpu->pc.q.data_type;
    if (IVORY_UNLIKELY(pc_dtp != DTP_EVEN_PC && pc_dtp != DTP_ODD_PC)) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                   (uint32_t)cpu->pc.q.pointer,
                                   IVORY_REV4_USTATE_I_STAGE_ERROR, false);
    }

    bool was_instr_trace = (cpu->cr.bits.instruction_trace != 0U);

    uint32_t fetch_vma = (uint32_t)cpu->pc.q.pointer;
    IvoryWord instr_word;
    IvoryStatus st;
    bool slow_fetch = true;
    bool page_has_tt = false;
    if (IVORY_LIKELY(!cpu->trace_enabled && ic != NULL && mem != NULL)) {
        uint32_t vpn = fetch_vma >> IVORY_PAGE_OFFSET_BITS;
        IvoryIcL0Entry *e = &ic[vpn & ic_mask];
        const IvoryWord *page = e->page;
        uint32_t resolved_ppn_tag = e->ppn_tag;
        if (IVORY_UNLIKELY(page == NULL || e->vpn != vpn ||
                           e->epoch != mem->code_map_epoch)) {
            uint64_t resolved_epoch = 0U;
            resolved_ppn_tag = IVORY_DCACHE_EMPTY_PPN;
            page = ivory_mem_resolve_icache_page(cpu, fetch_vma, &resolved_epoch, &resolved_ppn_tag);
            e->page = page;
            e->vpn = (page != NULL) ? vpn : UINT32_MAX;
            e->epoch = resolved_epoch;
            e->ppn_tag = resolved_ppn_tag;
        }
        if (IVORY_LIKELY(page != NULL)) {
            instr_word = page[fetch_vma & 0xFFU];
            instr_word.raw &= IVORY_WORD_MASK;
            st = IVORY_OK;
            slow_fetch = false;
            page_has_tt = (resolved_ppn_tag & IVORY_DCACHE_TT_FLAG) != 0U;
        } else {
            st = cpu_mem_raw_read_vma(cpu, fetch_vma, &instr_word);
        }
    } else {
        st = cpu_mem_raw_read_vma(cpu, fetch_vma, &instr_word);
    }
    if (IVORY_UNLIKELY(st != IVORY_OK)) {
        if (st == IVORY_ERR_BUS_FAULT) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_MEMORY_BUS_ERROR, fetch_vma, 0U, false);
        }
        cpu->last_status = st;
        return st;
    }

    /* Instruction-fetch transport trap: if fetched from a non-Zone-31 page with
     * PHT1.transport_trap=1 and the instruction word is a non-NULL oldspace
     * pointer, take IVORY_TRAP_TRANSPORT (0o5106) with fault_vma = fetch_vma. */
    bool check_tt = page_has_tt;
    if (!check_tt && slow_fetch && mem != NULL &&
        ((fetch_vma >> 27) & 0x1FU) != IVORY_WIRED_VMA_EQUALS_PMA_ZONE &&
        !cpu_is_stack_cache_shadowed(cpu, fetch_vma)) {
        uint32_t vpn = fetch_vma >> IVORY_PAGE_OFFSET_BITS;
        const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        check_tt = (mc->valid && mc->vpn == vpn && mc->transport_trap);
    }
    if (IVORY_UNLIKELY(check_tt)) {
        IvoryDataType idtp = (IvoryDataType)instr_word.q.data_type;
        if (idtp != DTP_NULL && cpu_is_pointer_dtp(idtp) &&
            cpu_is_oldspace_vma(cpu, (uint32_t)instr_word.q.pointer)) {
            cpu->memory_data = instr_word;
            st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, fetch_vma, 0U, false);
            cpu->last_status = st;
            return st;
        }
    }

    cpu->current_instruction = instr_word;
    cpu->d_pc = cpu->pc;
    IvoryWord old_pc = cpu->pc;

    if (IVORY_UNLIKELY(cpu->trace_enabled)) {
        fprintf(stderr, "[TRACE] PC=%c:%08X raw=%010" PRIX64 " FP=%08X SP=%08X CR=%08X\n",
                (pc_dtp == DTP_EVEN_PC) ? 'E' : 'O',
                fetch_vma, instr_word.raw & IVORY_WORD_MASK,
                (uint32_t)cpu->fp.q.pointer, (uint32_t)cpu->sp.q.pointer, cpu->cr.raw);
    }

    if (IVORY_UNLIKELY((IvoryInstructionSequenceCode)instr_word.q.cdr_code == IVORY_SEQ_FENCE)) {
        /* CDR=1 (SEQUENCING-FENCE) is non-executable and always traps */
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, fetch_vma,
                                 IVORY_REV4_USTATE_I_STAGE_ERROR, false);
    } else if (IVORY_LIKELY(ivory_is_packed_instruction(instr_word))) {
        uint32_t hw_raw = (pc_dtp == DTP_ODD_PC)
                              ? (uint32_t)instr_word.packed_instr.odd_instr
                              : (uint32_t)instr_word.packed_instr.even_instr;
        IvoryHalfwordInstr hw;
        hw.raw = hw_raw & IVORY_HALFWORD_MASK;
        uint8_t op = (uint8_t)hw.stack_op.opcode;
        st = cpu_dispatch_packed_opcode(cpu, hw, op);
        if (IVORY_LIKELY(st == IVORY_OK) && !k_always_sets_pc[op] && cpu->pc.raw == old_pc.raw) {
            IvoryInstructionSequenceCode seq = (IvoryInstructionSequenceCode)instr_word.q.cdr_code;
            if (IVORY_LIKELY(seq == IVORY_SEQ_PC_PLUS_1)) {
                if (pc_dtp == DTP_EVEN_PC) {
                    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_ODD_PC, fetch_vma);
                } else {
                    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, fetch_vma + 1U);
                }
            } else if (seq == IVORY_SEQ_PC_EVEN_2_ODD_3) {
                cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                          fetch_vma + ((pc_dtp == DTP_ODD_PC) ? 2U : 1U));
            } else {
                ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)seq, false);
            }
        }
    } else if (pc_dtp == DTP_ODD_PC) {
        /* Fullword instructions/constants cannot begin at Odd PC */
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, fetch_vma,
                                 IVORY_REV4_USTATE_I_STAGE_ERROR, false);
    } else if (ivory_is_call_starter(instr_word)) {
        st = ivory_isa_exec_fullword_call(cpu, instr_word);
        if (st == IVORY_OK && cpu->pc.raw == old_pc.raw) {
            ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)instr_word.q.cdr_code, true);
        }
    } else if (instr_word.q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER) {
        IvoryWord val;
        if (!mem) {
            st = IVORY_ERR_BUS_FAULT;
        } else {
            st = ivory_mem_cycle_read(cpu, (uint32_t)instr_word.q.pointer,
                                      DTP_EXTERNAL_VALUE_CELL_POINTER,
                                      IVORY_MEM_DATA_READ, &val, NULL);
        }
        if (st == IVORY_OK) {
            val.q.cdr_code = IVORY_CDR_NEXT;
            st = ivory_cpu_push(cpu, val);
        }
        if (st == IVORY_OK && cpu->pc.raw == old_pc.raw) {
            ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)instr_word.q.cdr_code, true);
        }
    } else if (ivory_is_fullword_constant(instr_word)) {
        IvoryWord val = instr_word;
        val.q.cdr_code = IVORY_CDR_NEXT;
        st = ivory_cpu_push(cpu, val);
        if (st == IVORY_OK && cpu->pc.raw == old_pc.raw) {
            ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)instr_word.q.cdr_code, true);
        }
    } else {
        /* Illegal fullword tag */
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, fetch_vma,
                                 IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR, false);
    }

    cpu->instr_count++;
    cpu->cycle_count++;

    if (!cpu->external_clock) {
        uint64_t tick_us = ((cpu->cycle_count % IVORY_INSTRS_PER_US) == 0U) ? 1U : 0U;
        if (tick_us > 0U) {
            if (board != NULL) {
                merlin_tick(board, cpu, tick_us);
            } else {
                cpu->microsecond_clock += (uint32_t)tick_us;
            }
        } else if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
            merlin_service_dma(board, cpu);
        }
    } else if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
        merlin_service_dma(board, cpu);
    }

    if (IVORY_UNLIKELY(was_instr_trace && st == IVORY_OK && !cpu->halted)) {
        cpu->cr.bits.trace_pending = 1U;
    }

    if (IVORY_UNLIKELY(cpu->halted)) {
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }

    cpu->last_status = st;
    return st;
}

IvoryStatus ivory_cpu_step(IvoryCpu *cpu) {
    return cpu_step_internal(cpu, NULL, 0U);
}

#if defined(__GNUC__)
_Static_assert(IVORY_INSTRS_PER_US == 4U,
               "Threaded timer batching shift assumes IVORY_INSTRS_PER_US == 4");

static inline void dcache_ensure_ready(const IvoryCpu *cpu, IvoryMem *mem, IvoryDcache *dcache) {
    if (IVORY_UNLIKELY(dcache->core_cookie != (uintptr_t)&ivory_dcache_flush)) {
        if (dcache->jit != NULL) {
            ivory_jit_destroy(dcache->jit);
            dcache->jit = NULL;
        }
        memset(dcache->ic_map_cache, 0, sizeof(dcache->ic_map_cache));
        memset(dcache->ic_map_plru, 0, sizeof(dcache->ic_map_plru));
        ivory_dcache_flush(dcache);
        dcache->cached_zone_oldspace = cpu->zone_oldspace;
        dcache->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
    } else if (IVORY_UNLIKELY(dcache->cached_zone_oldspace != cpu->zone_oldspace ||
                              dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace)) {
        bool zone_ch = (dcache->cached_zone_oldspace != cpu->zone_oldspace);
        bool eph_ch  = (dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace);
        (void)ivory_dcache_invalidate_oldspace(dcache, zone_ch, eph_ch);
        dcache->cached_zone_oldspace = cpu->zone_oldspace;
        dcache->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
    }
    if (IVORY_UNLIKELY(mem->code_map_epoch == 0U)) {
        mem->code_map_epoch = ++dcache->next_zero_epoch;
    }
}

/*
 * True iff `pma` routes to side-effecting Merlin-II / I/O-Board-0 / VMEbus MMIO
 * (mirrors is_merlin_mmio_pma() in mem.c). Pure memory arrays — main/expansion
 * RAM, Boot PROM/comm, I/O Board 0 SRAM (0x40000000..0x4000FFFF), on-board
 * monochrome VRAM (0x48000000..0x4807FFFF), and VME cards' nosync VRAM
 * apertures (IVFB linear VRAM, FrameThrower VRAM/DP) — never depend on or
 * mutate timers/IRQs.
 */
static inline bool cpu_pma_needs_mmio_sync(const IvoryMem *mem, uint32_t pma) {
    if (pma >= MERLIN_TIMER_BASE_PMA && pma < MERLIN_MEM_BOARD0_BASE_PMA) {
        return true;
    }
    if (pma >= (MERLIN_IO_BOARD0_BASE_PMA + MERLIN_IO_SRAM_WORDS) &&
        pma < MERLIN_VRAM_BASE_PMA) {
        return true;
    }
    if (pma >= UINT32_C(0x60000000)) {
        if (pma >= MERLIN_VME_DIRECT_BASE_PMA &&
            mem != NULL && mem->board != NULL && mem->board->vme != NULL &&
            vme_bus_direct_pma_is_nosync_vram(mem->board->vme, pma)) {
            return false;
        }
        return true;
    }
    return false;
}

static inline bool cpu_addr_needs_mmio_sync(const IvoryMem *mem, IvoryWord addr) {
    IvoryDataType dtp = (IvoryDataType)addr.q.data_type;
    uint32_t ptr = (uint32_t)addr.q.pointer;
    if (dtp == DTP_PHYSICAL_ADDRESS) {
        return cpu_pma_needs_mmio_sync(mem, ptr);
    }
    if (((ptr >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        return false;
    }
    uint32_t vpn = ptr >> IVORY_PAGE_OFFSET_BITS;
    const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
    if (mc->valid && mc->vpn == vpn && mc->host_page == NULL) {
        uint32_t pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | (ptr & 0xFFU);
        return cpu_pma_needs_mmio_sync(mem, pma);
    }
    return false;
}

static inline bool cpu_peek_stack_for_sync(const IvoryCpu *cpu, uint32_t delta,
                                           IvoryWord *out) {
    uint32_t vma = (uint32_t)cpu->sp.q.pointer - delta;
    if (IVORY_LIKELY(cpu_is_in_stack_cache(cpu, vma))) {
        *out = cpu->stack_cache[vma & IVORY_STACK_CACHE_MASK];
        return true;
    }
    return false;
}

static inline bool cpu_sys_op_needs_sync(const IvoryCpu *cpu, const IvoryMem *mem,
                                         uint8_t op, IvoryHalfwordInstr hw) {
    switch (op) {
    case OP_BLOCK_0_READ:
    case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ:
    case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT:
    case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT:
    case OP_BLOCK_3_READ_SHIFT:
    case OP_BLOCK_0_READ_TEST:
    case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST:
    case OP_BLOCK_3_READ_TEST:
    case OP_BLOCK_0_READ_ALU:
    case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU:
    case OP_BLOCK_3_READ_ALU:
    case OP_BLOCK_0_WRITE:
    case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE:
    case OP_BLOCK_3_WRITE:
        return cpu_addr_needs_mmio_sync(mem, cpu->bar[op & 3U]);

    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS: {
        IvoryWord addr;
        if (!cpu_peek_stack_for_sync(cpu, 0U, &addr)) {
            return true;
        }
        return cpu_addr_needs_mmio_sync(mem, addr);
    }

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS: {
        bool is_sp_pop = (((hw.raw >> 8) & 3U) == IVORY_ADDR_SP) &&
                         ((hw.raw & 0xFFU) == 0U);
        IvoryWord addr;
        if (!cpu_peek_stack_for_sync(cpu, is_sp_pop ? 1U : 0U, &addr)) {
            return true;
        }
        return cpu_addr_needs_mmio_sync(mem, addr);
    }

    case OP_STORE_CONDITIONAL: {
        bool is_sp_pop = (((hw.raw >> 8) & 3U) == IVORY_ADDR_SP) &&
                         ((hw.raw & 0xFFU) == 0U);
        IvoryWord addr;
        if (!cpu_peek_stack_for_sync(cpu, is_sp_pop ? 2U : 1U, &addr)) {
            return true;
        }
        return cpu_addr_needs_mmio_sync(mem, addr);
    }

    case OP_READ_INTERNAL_REGISTER: {
        uint16_t reg = (uint16_t)hw.immed10_op.immed10;
        return (reg == 0023U || reg == 0047U);
    }

    case OP_WRITE_INTERNAL_REGISTER: {
        /* Only writing microsecond_clock (0047) depends on flushing pending timer deltas.
         * Map-cache/oldspace/icache writes are tracked via code_map_epoch/inval_epoch, and
         * CR (0014) / preempt_reg (0023) unmask checks happen post-exec without ticking timers. */
        uint16_t reg = (uint16_t)hw.immed10_op.immed10;
        return (reg == 0047U);
    }

    case OP_COPROCESSOR_READ:
    case OP_COPROCESSOR_WRITE:
        return ((uint32_t)hw.immed10_op.immed10 == 01002U);

    case OP_CHECK_PREEMPT_REQUEST:
    case OP_NO_OP:
    case OP_EPHEMERALP:
    case OP_TAG:
    case OP_POINTER_INCREMENT:
    case OP_SET_CDR_CODE_1:
    case OP_SET_CDR_CODE_2:
    case OP_P_LDB:
    case OP_P_TAG_LDB:
    case OP_POINTER_PLUS:
    case OP_POINTER_DIFFERENCE:
    case OP_MERGE_CDR_NO_POP:
    case OP_P_DPB:
    case OP_P_TAG_DPB:
        return false;

    default:
        /* OP_HALT, OP_HACK, OP_PROC_BREAKPOINT */
        return true;
    }
}

static inline uint32_t cpu_pit_effective_count(uint16_t raw, bool bcd) {
    if (IVORY_UNLIKELY(bcd)) {
        uint32_t d0 = (uint32_t)(raw & 0x000FU);
        uint32_t d1 = (uint32_t)((raw >> 4) & 0x000FU);
        uint32_t d2 = (uint32_t)((raw >> 8) & 0x000FU);
        uint32_t d3 = (uint32_t)((raw >> 12) & 0x000FU);
        if (d0 > 9U) d0 = 9U;
        if (d1 > 9U) d1 = 9U;
        if (d2 > 9U) d2 = 9U;
        if (d3 > 9U) d3 = 9U;
        uint32_t v = d3 * 1000U + d2 * 100U + d1 * 10U + d0;
        return (v == 0U) ? 10000U : v;
    }
    return (raw == 0U) ? 65536U : (uint32_t)raw;
}

static inline uint64_t cpu_compute_horizon_us(const IvoryCpu *cpu, const MerlinBoard *board,
                                              uint64_t flushed_us) {
    if (cpu->external_clock) {
        return UINT64_MAX;
    }
    uint64_t h = 1024U;
    if (board != NULL) {
        if ((board->irq_ctrl.raw & UINT32_C(0x0C)) != 0U ||
            board->eth.host_cb.poll_rx_frame != NULL) {
            h = 256U;
        }
        uint64_t next_irq = merlin_us_until_next_timer_irq(board);
        if (next_irq > 0U) {
            if (next_irq < h) {
                h = next_irq;
            }
        } else {
            /*
             * At least one timer output is already asserted. In Modes 0/1/4/5
             * (used by Genera's 82C54 periodic & interval timers), an asserted
             * OUT stays HIGH until reprogrammed via MMIO (which syncs), so only
             * still-counting channels bound the horizon. Periodic Modes 2/3 can
             * toggle OUT 1->0 autonomously and keep a 1 us bound for exactness.
             */
            const Pit8254Channel *ch2 = &board->pit.ch[2];
            const Pit8254Channel *ch1 = &board->pit.ch[1];
            const Pit8254Channel *ch0 = &board->pit.ch[0];
            bool ch2_periodic_hi = ch2->out && ch2->armed && ch2->gate &&
                                   (ch2->mode == 2U || ch2->mode == 3U);
            bool ch0_periodic_hi = ch0->out && ch0->armed && ch0->gate &&
                                   ch1->armed && ch1->gate &&
                                   (ch0->mode == 2U || ch0->mode == 3U);
            if (ch2_periodic_hi || ch0_periodic_hi) {
                h = 1U;
            } else {
                if (ch2->armed && ch2->gate && !ch2->out) {
                    uint32_t cur2 = cpu_pit_effective_count(ch2->count, ch2->bcd);
                    uint64_t us2 = ((uint64_t)cur2 + 9U) / 10U;
                    if (us2 < 1U) {
                        us2 = 1U;
                    }
                    if (us2 < h) {
                        h = us2;
                    }
                }
                if (ch1->armed && ch1->gate && ch0->armed && ch0->gate &&
                    !ch0->out && (board->timers[9] & 0x04U) == 0U) {
                    uint32_t cur1 = cpu_pit_effective_count(ch1->count, ch1->bcd);
                    uint32_t rel1 = cpu_pit_effective_count(ch1->reload, ch1->bcd);
                    if (ch1->mode == 3U && rel1 < 2U) {
                        rel1 = 2U;
                    }
                    uint32_t cur0 = cpu_pit_effective_count(ch0->count, ch0->bcd) +
                                    (ch0->null_count ? 1U : 0U);
                    uint64_t us0 = (uint64_t)cur1 +
                                   ((cur0 > 1U) ? (uint64_t)(cur0 - 1U) * (uint64_t)rel1 : 0U);
                    if (us0 < h) {
                        h = us0;
                    }
                }
                if ((board->interval_timer_ctrl & 0x01U) != 0U &&
                    board->interval_timer_count > 0U &&
                    (board->timers[9] & 0x04U) == 0U) {
                    uint64_t us_cb = (uint64_t)board->interval_timer_count;
                    if (us_cb < h) {
                        h = us_cb;
                    }
                }
            }
        }
    }
    if (h < 1U) {
        h = 1U;
    }
    return flushed_us + h;
}

static IVORY_NOINLINE IvoryStatus cpu_run_threaded_ex(IvoryCpu *cpu, uint64_t max_steps,
                                                      uint64_t *flushed_us_io,
                                                      uint64_t *horizon_target_us_io,
                                                      bool flush_on_budget_exit) {
    static const void * const k_disp[HANDLER_TABLE_SIZE] = {
        /* Hot inlined stack, branch & no-op handlers */
        [OP_NO_OP]                                         = &&L_op_noop,
        [OP_PUSH]                                          = &&L_op_push,
        [OP_POP]                                           = &&L_op_pop,
        [OP_MOVEM]                                         = &&L_op_movem,
        [OP_BRANCH]                                        = &&L_op_branch,
        [OP_BRANCH_TRUE]                                   = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_ELSE_EXTRA_POP]                    = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_AND_EXTRA_POP]                     = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_EXTRA_POP]                         = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_NO_POP]                            = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_AND_NO_POP]                        = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_ELSE_NO_POP]                       = &&L_op_branch_cond,
        [OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP]  = &&L_op_branch_cond,
        [OP_BRANCH_FALSE]                                  = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_ELSE_EXTRA_POP]                   = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_AND_EXTRA_POP]                    = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_EXTRA_POP]                        = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_NO_POP]                           = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_AND_NO_POP]                       = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_ELSE_NO_POP]                      = &&L_op_branch_cond,
        [OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP] = &&L_op_branch_cond,

        /* Remaining stack, predicate & loop instructions -> isa_stack.c */
        [OP_ZEROP]                                         = &&L_exec_stack,
        [OP_MINUSP]                                        = &&L_exec_stack,
        [OP_PLUSP]                                         = &&L_exec_stack,
        [OP_TYPE_MEMBER_0]                                 = &&L_exec_stack,
        [OP_TYPE_MEMBER_1]                                 = &&L_exec_stack,
        [OP_TYPE_MEMBER_2]                                 = &&L_exec_stack,
        [OP_TYPE_MEMBER_3]                                 = &&L_exec_stack,
        [OP_TYPE_MEMBER_NO_POP_0]                          = &&L_exec_stack,
        [OP_TYPE_MEMBER_NO_POP_1]                          = &&L_exec_stack,
        [OP_TYPE_MEMBER_NO_POP_2]                          = &&L_exec_stack,
        [OP_TYPE_MEMBER_NO_POP_3]                          = &&L_exec_stack,
        [OP_PUSH_N_NILS]                                   = &&L_exec_stack,
        [OP_PUSH_ADDRESS_SP_RELATIVE]                      = &&L_exec_stack,
        [OP_PUSH_ADDRESS]                                  = &&L_exec_stack,
        [OP_SET_SP_TO_ADDRESS]                             = &&L_exec_stack,
        [OP_SET_SP_TO_ADDRESS_SAVE_TOS]                    = &&L_exec_stack,
        [OP_LOOP_DECREMENT_TOS]                            = &&L_exec_stack,
        [OP_STACK_BLT]                                     = &&L_exec_stack,
        [OP_EQUAL_NUMBER]                                  = &&L_exec_stack,
        [OP_LESSP]                                         = &&L_exec_stack,
        [OP_GREATERP]                                      = &&L_exec_stack,
        [OP_EQL]                                           = &&L_exec_stack,
        [OP_EQUAL_NUMBER_NO_POP]                           = &&L_exec_stack,
        [OP_LESSP_NO_POP]                                  = &&L_exec_stack,
        [OP_GREATERP_NO_POP]                               = &&L_exec_stack,
        [OP_EQL_NO_POP]                                    = &&L_exec_stack,
        [OP_EQ]                                            = &&L_exec_stack,
        [OP_LOGTEST]                                       = &&L_exec_stack,
        [OP_EQ_NO_POP]                                     = &&L_exec_stack,
        [OP_LOGTEST_NO_POP]                                = &&L_exec_stack,
        [OP_UNSIGNED_LESSP]                                = &&L_exec_stack,
        [OP_UNSIGNED_LESSP_NO_POP]                         = &&L_exec_stack,
        [OP_STACK_BLT_ADDRESS]                             = &&L_exec_stack,
        [OP_LOOP_INCREMENT_TOS_LESS_THAN]                  = &&L_exec_stack,

        /* Arithmetic, ALU, bitwise & shift instructions -> isa_arith.c */
        [OP_UNARY_MINUS]                                   = &&L_exec_arith,
        [OP_INCREMENT]                                     = &&L_exec_arith,
        [OP_DECREMENT]                                     = &&L_exec_arith,
        [OP_LDB]                                           = &&L_exec_arith,
        [OP_CHAR_LDB]                                      = &&L_exec_arith,
        [OP_MULTIPLY]                                      = &&L_exec_arith,
        [OP_QUOTIENT]                                      = &&L_exec_arith,
        [OP_CEILING]                                       = &&L_exec_arith,
        [OP_FLOOR]                                         = &&L_exec_arith,
        [OP_TRUNCATE]                                      = &&L_exec_arith,
        [OP_ROUND]                                         = &&L_exec_arith,
        [OP_REMAINDER]                                     = &&L_exec_arith,
        [OP_RATIONAL_QUOTIENT]                             = &&L_exec_arith,
        [OP_MIN]                                           = &&L_exec_arith,
        [OP_MAX]                                           = &&L_exec_arith,
        [OP_ALU]                                           = &&L_exec_arith,
        [OP_LOGAND]                                        = &&L_exec_arith,
        [OP_LOGXOR]                                        = &&L_exec_arith,
        [OP_LOGIOR]                                        = &&L_exec_arith,
        [OP_ROT]                                           = &&L_exec_arith,
        [OP_LSH]                                           = &&L_exec_arith,
        [OP_MULTIPLY_DOUBLE]                               = &&L_exec_arith,
        [OP_LSHC_BIGNUM_STEP]                              = &&L_exec_arith,
        [OP_ASH]                                           = &&L_exec_arith,
        [OP_ADD]                                           = &&L_exec_arith,
        [OP_SUB]                                           = &&L_exec_arith,
        [OP_32_BIT_PLUS]                                   = &&L_exec_arith,
        [OP_32_BIT_DIFFERENCE]                             = &&L_exec_arith,
        [OP_ADD_BIGNUM_STEP]                               = &&L_exec_arith,
        [OP_SUB_BIGNUM_STEP]                               = &&L_exec_arith,
        [OP_MULTIPLY_BIGNUM_STEP]                          = &&L_exec_arith,
        [OP_DIVIDE_BIGNUM_STEP]                            = &&L_exec_arith,
        [OP_DPB]                                           = &&L_exec_arith,
        [OP_CHAR_DPB]                                      = &&L_exec_arith,

        /* Lists, arrays, lexical/instance vars & dispatch -> isa_lisp.c */
        [OP_CAR]                                           = &&L_exec_lisp,
        [OP_CDR]                                           = &&L_exec_lisp,
        [OP_ENDP]                                          = &&L_exec_lisp,
        [OP_SETUP_1D_ARRAY]                                = &&L_exec_lisp,
        [OP_SETUP_FORCE_1D_ARRAY]                          = &&L_exec_lisp,
        [OP_DEREFERENCE]                                   = &&L_exec_lisp,
        [OP_LOGIC_TAIL_TEST]                               = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_0]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_1]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_2]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_3]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_4]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_5]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_6]                            = &&L_exec_lisp,
        [OP_PUSH_LEXICAL_VAR_7]                            = &&L_exec_lisp,
        [OP_GENERIC_DISPATCH]                              = &&L_exec_lisp,
        [OP_MESSAGE_DISPATCH]                              = &&L_exec_lisp,
        [OP_PUSH_GLOBAL_LOGIC_VARIABLE]                    = &&L_exec_lisp,
        [OP_PUSH_LOCAL_LOGIC_VARIABLES]                    = &&L_exec_lisp,
        [OP_PUSH_INSTANCE_VARIABLE]                        = &&L_exec_lisp,
        [OP_PUSH_ADDRESS_INSTANCE_VARIABLE]                = &&L_exec_lisp,
        [OP_PUSH_INSTANCE_VARIABLE_ORDERED]                = &&L_exec_lisp,
        [OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED]        = &&L_exec_lisp,
        [OP_SET_TO_CAR]                                    = &&L_exec_lisp,
        [OP_SET_TO_CDR]                                    = &&L_exec_lisp,
        [OP_SET_TO_CDR_PUSH_CAR]                           = &&L_exec_lisp,
        [OP_RPLACA]                                        = &&L_exec_lisp,
        [OP_RPLACD]                                        = &&L_exec_lisp,
        [OP_RGETF]                                         = &&L_exec_lisp,
        [OP_MEMBER]                                        = &&L_exec_lisp,
        [OP_ASSOC]                                         = &&L_exec_lisp,
        [OP_UNIFY]                                         = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_0]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_1]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_2]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_3]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_4]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_5]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_6]                             = &&L_exec_lisp,
        [OP_POP_LEXICAL_VAR_7]                             = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_0]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_1]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_2]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_3]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_4]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_5]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_6]                           = &&L_exec_lisp,
        [OP_MOVEM_LEXICAL_VAR_7]                           = &&L_exec_lisp,
        [OP_ASET_1]                                        = &&L_exec_lisp,
        [OP_ALLOCATE_LIST_BLOCK]                           = &&L_exec_lisp,
        [OP_AREF_1]                                        = &&L_exec_lisp,
        [OP_ALOC_1]                                        = &&L_exec_lisp,
        [OP_STORE_ARRAY_LEADER]                            = &&L_exec_lisp,
        [OP_ALLOCATE_STRUCTURE_BLOCK]                      = &&L_exec_lisp,
        [OP_ARRAY_LEADER]                                  = &&L_exec_lisp,
        [OP_ALOC_LEADER]                                   = &&L_exec_lisp,
        [OP_POP_INSTANCE_VARIABLE]                         = &&L_exec_lisp,
        [OP_MOVEM_INSTANCE_VARIABLE]                       = &&L_exec_lisp,
        [OP_POP_INSTANCE_VARIABLE_ORDERED]                 = &&L_exec_lisp,
        [OP_MOVEM_INSTANCE_VARIABLE_ORDERED]               = &&L_exec_lisp,
        [OP_INSTANCE_REF]                                  = &&L_exec_lisp,
        [OP_INSTANCE_SET]                                  = &&L_exec_lisp,
        [OP_INSTANCE_LOC]                                  = &&L_exec_lisp,
        [OP_SET_TAG]                                       = &&L_exec_lisp,
        [OP_FAST_AREF_1]                                   = &&L_exec_lisp,
        [OP_FAST_ASET_1]                                   = &&L_exec_lisp,

        /* Call, frame, binding & catch -> isa_call.c */
        [OP_BIND_LOCATIVE]                                 = &&L_exec_call,
        [OP_START_CALL]                                    = &&L_exec_call,
        [OP_JUMP]                                          = &&L_exec_call,
        [OP_LOCATE_LOCALS]                                 = &&L_exec_call,
        [OP_TAKE_VALUES]                                   = &&L_exec_call,
        [OP_FINISH_CALL_N]                                 = &&L_exec_call,
        [OP_FINISH_CALL_N_APPLY]                           = &&L_exec_call,
        [OP_FINISH_CALL_TOS]                               = &&L_exec_call,
        [OP_FINISH_CALL_TOS_APPLY]                         = &&L_exec_call,
        [OP_ENTRY_REST_ACCEPTED]                           = &&L_exec_call,
        [OP_ENTRY_REST_NOT_ACCEPTED]                       = &&L_exec_call,
        [OP_BIND_LOCATIVE_TO_VALUE]                        = &&L_exec_call,
        [OP_CATCH_OPEN]                                    = &&L_exec_call,
        /* Returns & unwinds that may unmask IRQs/preempt -> L_exec_call_sync */
        [OP_RETURN_SINGLE]                                 = &&L_exec_call_sync,
        [OP_RETURN_MULTIPLE]                               = &&L_exec_call_sync,
        [OP_RETURN_KLUDGE]                                 = &&L_exec_call_sync,
        [OP_UNBIND_N]                                      = &&L_exec_call_sync,
        [OP_RESTORE_BINDING_STACK]                         = &&L_exec_call_sync,
        [OP_CATCH_CLOSE]                                   = &&L_exec_call_sync,

        /* Fast register-only sys instructions (no MMIO/clock/preempt) -> isa_sys.c */
        [OP_EPHEMERALP]                                    = &&L_exec_sys_fast,
        [OP_TAG]                                           = &&L_exec_sys_fast,
        [OP_POINTER_INCREMENT]                             = &&L_exec_sys_fast,
        [OP_SET_CDR_CODE_1]                                = &&L_exec_sys_fast,
        [OP_SET_CDR_CODE_2]                                = &&L_exec_sys_fast,
        [OP_P_LDB]                                         = &&L_exec_sys_fast,
        [OP_P_TAG_LDB]                                     = &&L_exec_sys_fast,
        [OP_POINTER_PLUS]                                  = &&L_exec_sys_fast,
        [OP_POINTER_DIFFERENCE]                            = &&L_exec_sys_fast,
        [OP_MERGE_CDR_NO_POP]                              = &&L_exec_sys_fast,
        [OP_P_DPB]                                         = &&L_exec_sys_fast,
        [OP_P_TAG_DPB]                                     = &&L_exec_sys_fast,

        /* Sync sys instructions (internal reg, coproc, MMIO, block ops, halt) -> isa_sys.c */
        [OP_PROC_BREAKPOINT]                               = &&L_exec_sys_sync,
        [OP_BLOCK_0_WRITE]                                 = &&L_exec_sys_sync,
        [OP_BLOCK_1_WRITE]                                 = &&L_exec_sys_sync,
        [OP_BLOCK_2_WRITE]                                 = &&L_exec_sys_sync,
        [OP_BLOCK_3_WRITE]                                 = &&L_exec_sys_sync,
        [OP_CHECK_PREEMPT_REQUEST]                         = &&L_exec_sys_sync,
        [OP_HALT]                                          = &&L_exec_sys_sync,
        [OP_MEMORY_READ]                                   = &&L_exec_sys_sync,
        [OP_MEMORY_READ_ADDRESS]                           = &&L_exec_sys_sync,
        [OP_BLOCK_0_READ]                                  = &&L_exec_sys_sync,
        [OP_BLOCK_1_READ]                                  = &&L_exec_sys_sync,
        [OP_BLOCK_2_READ]                                  = &&L_exec_sys_sync,
        [OP_BLOCK_3_READ]                                  = &&L_exec_sys_sync,
        [OP_BLOCK_0_READ_SHIFT]                            = &&L_exec_sys_sync,
        [OP_BLOCK_1_READ_SHIFT]                            = &&L_exec_sys_sync,
        [OP_BLOCK_2_READ_SHIFT]                            = &&L_exec_sys_sync,
        [OP_BLOCK_3_READ_SHIFT]                            = &&L_exec_sys_sync,
        [OP_BLOCK_0_READ_TEST]                             = &&L_exec_sys_sync,
        [OP_BLOCK_1_READ_TEST]                             = &&L_exec_sys_sync,
        [OP_BLOCK_2_READ_TEST]                             = &&L_exec_sys_sync,
        [OP_BLOCK_3_READ_TEST]                             = &&L_exec_sys_sync,
        [OP_READ_INTERNAL_REGISTER]                        = &&L_exec_sys_sync,
        [OP_WRITE_INTERNAL_REGISTER]                       = &&L_exec_sys_sync,
        [OP_COPROCESSOR_READ]                              = &&L_exec_sys_sync,
        [OP_COPROCESSOR_WRITE]                             = &&L_exec_sys_sync,
        [OP_BLOCK_0_READ_ALU]                              = &&L_exec_sys_sync,
        [OP_BLOCK_1_READ_ALU]                              = &&L_exec_sys_sync,
        [OP_BLOCK_2_READ_ALU]                              = &&L_exec_sys_sync,
        [OP_BLOCK_3_READ_ALU]                              = &&L_exec_sys_sync,
        [OP_STORE_CONDITIONAL]                             = &&L_exec_sys_sync,
        [OP_MEMORY_WRITE]                                  = &&L_exec_sys_sync,
        [OP_P_STORE_CONTENTS]                              = &&L_exec_sys_sync,
        [OP_HACK]                                          = &&L_exec_sys_sync,

        /* Fullword instructions, traps & decoded-page boundary sentinel */
        [HANDLER_FW_PUSH_CONST]                            = &&L_fw_push_const,
        [HANDLER_FW_PUSH_EVCP]                             = &&L_fw_push_evcp,
        [HANDLER_FW_CALL_COMPILED_EVEN]                    = &&L_fw_call,
        [HANDLER_FW_CALL_COMPILED_ODD]                     = &&L_fw_call,
        [HANDLER_FW_CALL_INDIRECT]                         = &&L_fw_call,
        [HANDLER_FW_CALL_GENERIC]                          = &&L_fw_call,
        [HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH]           = &&L_fw_call,
        [HANDLER_FW_CALL_COMPILED_ODD_PREFETCH]            = &&L_fw_call,
        [HANDLER_FW_CALL_INDIRECT_PREFETCH]                = &&L_fw_call,
        [HANDLER_FW_CALL_GENERIC_PREFETCH]                 = &&L_fw_call,
        [HANDLER_TRAP_FENCE]                               = &&L_trap_fence,
        [HANDLER_TRAP_ODD_FULLWORD]                        = &&L_trap_odd_fullword,
        [HANDLER_TRAP_ILLEGAL_FULLWORD]                    = &&L_trap_illegal_fullword,
        [HANDLER_TRAP_UNIMP_OPCODE]                        = &&L_trap_unimp,
        [HANDLER_PAGE_EXIT]                                = &&L_page_exit,
        [HANDLER_TRAP_FETCH_TRANSPORT]                     = &&L_trap_fetch_transport,

        /* Wave 3.2 addressing-mode specialized packed handlers */
        [HANDLER_PUSH_FP]                                  = &&L_op_push,
        [HANDLER_PUSH_LP]                                  = &&L_op_push,
        [HANDLER_PUSH_SP_IDX]                              = &&L_op_push,
        [HANDLER_PUSH_IMM]                                 = &&L_op_push,
        [HANDLER_PUSH_SP_POP]                              = &&L_op_push,
        [HANDLER_POP_FP]                                   = &&L_op_pop,
        [HANDLER_POP_LP]                                   = &&L_op_pop,
        [HANDLER_POP_SP_IDX]                               = &&L_op_pop,
        [HANDLER_MOVEM_FP]                                 = &&L_op_movem,
        [HANDLER_MOVEM_LP]                                 = &&L_op_movem,
        [HANDLER_MOVEM_SP_IDX]                             = &&L_op_movem,
    };

    IvoryMem *mem = cpu->mem;
    IvoryDcache *dcache = mem->dcache;
    MerlinBoard *board = mem->board;

    dcache_ensure_ready(cpu, mem, dcache);
    IvoryIcL0Entry *ic_l0 = dcache->ic_l0;

    uint64_t steps = 0U;
    uint64_t flushed_us = flushed_us_io ? *flushed_us_io : (cpu->cycle_count >> 2);
    uint64_t horizon_target_us = horizon_target_us_io
                                     ? *horizon_target_us_io
                                     : cpu_compute_horizon_us(cpu, board, flushed_us);

    IvoryDecodedPage *dp = NULL;
    const IvoryDecodedSlot *slots = NULL;
    const IvoryDecodedSlot *ip = NULL;
    IvoryDecodedSlot cur = {0U, 0, 0U, 0U};
    uint32_t cur_page_base_vma = 0U;
    uint32_t cur_ppn_tag = IVORY_DCACHE_EMPTY_PPN;
    uint64_t slice_budget = 0U;

#define FLUSH_TIMERS()                                                           \
    do {                                                                         \
        uint64_t now_us_ = cpu->cycle_count >> 2;                                \
        if (now_us_ > flushed_us) {                                              \
            uint64_t delta_us_ = now_us_ - flushed_us;                           \
            flushed_us = now_us_;                                                \
            if (!cpu->external_clock) {                                          \
                if (board != NULL) {                                             \
                    merlin_tick(board, cpu, delta_us_);                          \
                } else {                                                         \
                    cpu->microsecond_clock += (uint32_t)delta_us_;               \
                }                                                                \
            }                                                                    \
        }                                                                        \
        if (flushed_us_io != NULL) {                                             \
            *flushed_us_io = flushed_us;                                         \
        }                                                                        \
        if (horizon_target_us_io != NULL) {                                      \
            *horizon_target_us_io = horizon_target_us;                           \
        }                                                                        \
    } while (0)

#define CUR_SLOT_IDX() ((int32_t)(ip - slots))

#define MATERIALIZE_PC_AND_INSTR()                                               \
    do {                                                                         \
        int32_t sidx_ = CUR_SLOT_IDX();                                          \
        uint32_t vma_ = cur_page_base_vma + (uint32_t)(sidx_ >> 1);              \
        IvoryDataType dtp_ = (sidx_ & 1) ? DTP_ODD_PC : DTP_EVEN_PC;             \
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, dtp_, vma_);                   \
        cpu->d_pc = cpu->pc;                                                     \
        IvoryWord iw_ = dp->raw_page[sidx_ >> 1];                                \
        iw_.raw &= IVORY_WORD_MASK;                                              \
        cpu->current_instruction = iw_;                                          \
    } while (0)

#define MATERIALIZE_PC_FROM_IP()                                                 \
    do {                                                                         \
        int64_t next_hw_ = ((int64_t)cur_page_base_vma << 1) +                   \
                           (int64_t)(ip - slots);                                \
        uint64_t nhw_ = (uint64_t)next_hw_;                                      \
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT,                                \
                                  (nhw_ & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,      \
                                  (uint32_t)(nhw_ >> 1));                        \
    } while (0)

#define DISPATCH_NEXT_STRIDE()                                                   \
    do {                                                                         \
        cpu->instr_count++;                                                      \
        cpu->cycle_count++;                                                      \
        steps++;                                                                 \
        ip += cur.stride;                                                        \
        if (IVORY_UNLIKELY(--slice_budget == 0U)) {                              \
            goto L_budget_exhausted;                                             \
        }                                                                        \
        cur = *ip;                                                               \
        goto *k_disp[cur.handler_id];                                            \
    } while (0)

#define THREADED_FINISH_CALLOUT(st_, op_, old_pc_, force_reload_)                \
    do {                                                                         \
        cpu->instr_count++;                                                      \
        cpu->cycle_count++;                                                      \
        steps++;                                                                 \
        if (IVORY_UNLIKELY(cpu->halted)) {                                       \
            FLUSH_TIMERS();                                                      \
            cpu->last_status =                                                   \
                ((st_) == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT       \
                                                  : IVORY_HALTED;                \
            return cpu->last_status;                                             \
        }                                                                        \
        cpu->last_status = (st_);                                                \
        if (IVORY_UNLIKELY((st_) != IVORY_OK)) {                                 \
            if ((st_) != IVORY_TRAP_TAKEN) {                                     \
                FLUSH_TIMERS();                                                  \
                return (st_);                                                    \
            }                                                                    \
            goto L_outer_reload;                                                 \
        }                                                                        \
        if (!k_always_sets_pc[(op_)] && cpu->pc.raw == (old_pc_).raw) {          \
            ip += cur.stride;                                                    \
            if ((force_reload_) || IVORY_UNLIKELY(--slice_budget == 0U)) {       \
                goto L_page_exit;                                                \
            }                                                                    \
            cur = *ip;                                                           \
            goto *k_disp[cur.handler_id];                                        \
        }                                                                        \
        goto L_outer_reload;                                                     \
    } while (0)

L_outer_reload:
    if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
        cpu_service_kbd_nmi(cpu, board);
    }
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        return (cpu->last_status == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
    }
    if (IVORY_UNLIKELY(max_steps > 0U && steps >= max_steps)) {
        if (flush_on_budget_exit) {
            FLUSH_TIMERS();
        } else {
            if (flushed_us_io != NULL) {
                *flushed_us_io = flushed_us;
            }
            if (horizon_target_us_io != NULL) {
                *horizon_target_us_io = horizon_target_us;
            }
        }
        return IVORY_OK;
    }
    if (IVORY_UNLIKELY(board != NULL && board->pv_idle_yield_us != 0U)) {
        FLUSH_TIMERS();
        return IVORY_OK;
    }

    if (IVORY_UNLIKELY(!cpu->external_clock && (cpu->cycle_count >> 2) >= horizon_target_us)) {
        FLUSH_TIMERS();
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    }

    if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
        merlin_service_dma(board, cpu);
    }

    /* Check asynchronous interrupts / preempt / trace pending before fetch */
    if (IVORY_LIKELY(!cpu->cr.bits.call_started)) {
        if (IVORY_UNLIKELY((board != NULL && board->irq_active_cached != 0U) ||
                           (cpu->preempt_reg & 0x01U) != 0U ||
                           cpu->cr.bits.trace_pending != 0U)) {
            IvoryStatus irq_st = IVORY_OK;
            bool took_irq = false;
            cpu->macro_sp = cpu->sp;
            if (board != NULL && board->irq_active_cached != 0U) {
                if (merlin_high_prio_irq_asserted(board) &&
                    cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) {
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_HIGH_PRIO_SEQ_BREAK,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                } else if (merlin_low_prio_irq_asserted(board) &&
                           cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_LOW_PRIO_SEQ_BREAK,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                }
            }
            if (!took_irq && (cpu->preempt_reg & 0x01U) != 0U &&
                cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_PREEMPT_REQUEST,
                                             (uint32_t)cpu->pc.q.pointer, 0U, false);
                took_irq = true;
            }
            if (!took_irq && cpu->cr.bits.trace_pending != 0U) {
                cpu->cr.bits.trace_pending = 0U;
                irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRACE,
                                             (uint32_t)cpu->pc.q.pointer, 0U, false);
                took_irq = true;
            }
            if (took_irq) {
                steps++;
                if (IVORY_UNLIKELY(irq_st != IVORY_OK && irq_st != IVORY_TRAP_TAKEN)) {
                    FLUSH_TIMERS();
                    return irq_st;
                }
                goto L_outer_reload;
            }
        }
    }

    /* Fall back to single-step interpreter if trace/watchpoints active */
    if (IVORY_UNLIKELY(cpu->trace_enabled || mem->num_watchpoints != 0U ||
                       (cpu->cr.raw & UINT32_C(0x38000000)) != 0U)) {
        FLUSH_TIMERS();
        IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
        flushed_us = cpu->cycle_count >> 2;
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
        steps++;
        if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
            return fb_st;
        }
        goto L_outer_reload;
    }

    IvoryDataType pc_dtp = (IvoryDataType)cpu->pc.q.data_type;
    if (IVORY_UNLIKELY(pc_dtp != DTP_EVEN_PC && pc_dtp != DTP_ODD_PC)) {
        cpu->macro_sp = cpu->sp;
        IvoryStatus trap_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                                  (uint32_t)cpu->pc.q.pointer,
                                                  IVORY_REV4_USTATE_I_STAGE_ERROR, false);
        steps++;
        if (IVORY_UNLIKELY(trap_st != IVORY_OK && trap_st != IVORY_TRAP_TAKEN)) {
            FLUSH_TIMERS();
            return trap_st;
        }
        goto L_outer_reload;
    }

    uint32_t fetch_vma = (uint32_t)cpu->pc.q.pointer;
    uint32_t vpn = fetch_vma >> IVORY_PAGE_OFFSET_BITS;
    IvoryIcL0Entry *ic_ent = &ic_l0[vpn & IVORY_IC_L0_PAGES_MASK];
    const IvoryWord *raw_page = ic_ent->page;
    cur_ppn_tag = ic_ent->ppn_tag;
    if (IVORY_UNLIKELY(raw_page == NULL || ic_ent->vpn != vpn ||
                       ic_ent->epoch != mem->code_map_epoch)) {
        uint64_t resolved_epoch = 0U;
        cur_ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        raw_page = ivory_mem_resolve_icache_page(cpu, fetch_vma, &resolved_epoch, &cur_ppn_tag);
        ic_ent->page = raw_page;
        ic_ent->vpn = (raw_page != NULL) ? vpn : UINT32_MAX;
        ic_ent->epoch = resolved_epoch;
        ic_ent->ppn_tag = cur_ppn_tag;
    }
    if (IVORY_UNLIKELY(raw_page == NULL)) {
        /* Page fault, stack-cache overlap, or Boot PROM page 0: step once via slow path */
        FLUSH_TIMERS();
        IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
        flushed_us = cpu->cycle_count >> 2;
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
        steps++;
        if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
            return fb_st;
        }
        goto L_outer_reload;
    }

    dp = ivory_dcache_lookup_or_decode(dcache, cur_ppn_tag, raw_page,
                                       cpu->zone_oldspace, cpu->ephemeral_oldspace);
    if (IVORY_UNLIKELY(dp == NULL)) {
        FLUSH_TIMERS();
        IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
        flushed_us = cpu->cycle_count >> 2;
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
        steps++;
        if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
            return fb_st;
        }
        goto L_outer_reload;
    }

    cur_page_base_vma = vpn << IVORY_PAGE_OFFSET_BITS;
    slots = DPAGE_SLOTS(dp);
    ip = &slots[((fetch_vma & 0xFFU) << 1) | ((pc_dtp == DTP_ODD_PC) ? 1U : 0U)];

    slice_budget = (max_steps > 0U) ? (max_steps - steps) : UINT64_C(4096);
    if (!cpu->external_clock) {
        uint64_t target_cycles = horizon_target_us << 2;
        uint64_t cth = (target_cycles > cpu->cycle_count) ? (target_cycles - cpu->cycle_count) : 1U;
        if (cth < slice_budget) {
            slice_budget = cth;
        }
    }

    cur = *ip;
    goto *k_disp[cur.handler_id];

L_budget_exhausted:
    MATERIALIZE_PC_FROM_IP();
    if (flush_on_budget_exit ||
        (!cpu->external_clock && (cpu->cycle_count >> 2) >= horizon_target_us)) {
        FLUSH_TIMERS();
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    }
    goto L_outer_reload;

L_page_exit:
    MATERIALIZE_PC_FROM_IP();
    goto L_outer_reload;

L_op_noop:
    DISPATCH_NEXT_STRIDE();

L_fw_push_const: {
    IvoryWord val;
    val.raw = ((uint64_t)cur.aux << 32) | (uint64_t)cur.imm;
    uint32_t new_sp = (uint32_t)cpu->sp.q.pointer + 1U;
    uint32_t active = (uint32_t)(new_sp - cpu->stack_cache_lower_bound);
    if (IVORY_LIKELY(((new_sp & 0x7CU) != (cpu->stack_cache_overflow_limit & 0x7CU)) &&
                     active < 112U)) {
        cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_sp);
        cpu->stack_cache[new_sp & IVORY_STACK_CACHE_MASK] = val;
        cpu->scratchpad[0] = val;
        DISPATCH_NEXT_STRIDE();
    }
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryStatus st = ivory_cpu_push(cpu, val);
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK)) {
        if (st != IVORY_TRAP_TAKEN) {
            FLUSH_TIMERS();
            return st;
        }
        goto L_outer_reload;
    }
    ip += cur.stride;
    if (IVORY_UNLIKELY(--slice_budget == 0U)) {
        goto L_budget_exhausted;
    }
    cur = *ip;
    goto *k_disp[cur.handler_id];
}

L_fw_push_evcp: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryWord val;
    IvoryStatus st = ivory_mem_cycle_read(cpu, cur.imm, DTP_EXTERNAL_VALUE_CELL_POINTER,
                                          IVORY_MEM_DATA_READ, &val, NULL);
    if (IVORY_LIKELY(st == IVORY_OK)) {
        val.q.cdr_code = IVORY_CDR_NEXT;
        st = ivory_cpu_push(cpu, val);
    }
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK)) {
        if (st != IVORY_TRAP_TAKEN) {
            FLUSH_TIMERS();
            return st;
        }
        goto L_outer_reload;
    }
    if (IVORY_LIKELY(cpu->pc.raw == old_pc.raw)) {
        ip += cur.stride;
        if (IVORY_UNLIKELY(--slice_budget == 0U)) {
            goto L_budget_exhausted;
        }
        cur = *ip;
        goto *k_disp[cur.handler_id];
    }
    goto L_outer_reload;
}

L_fw_call: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryStatus st = ivory_isa_exec_fullword_call(cpu, cpu->current_instruction);
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK)) {
        if (st != IVORY_TRAP_TAKEN) {
            FLUSH_TIMERS();
            return st;
        }
        goto L_outer_reload;
    }
    if (IVORY_LIKELY(cpu->pc.raw == old_pc.raw)) {
        ip += cur.stride;
        if (IVORY_UNLIKELY(--slice_budget == 0U)) {
            goto L_budget_exhausted;
        }
        cur = *ip;
        goto *k_disp[cur.handler_id];
    }
    goto L_outer_reload;
}

L_op_push: {
    uint32_t mode = (cur.imm >> 8) & 3U;
    uint32_t off = cur.imm & 0xFFU;
    IvoryWord val;
    if (mode == IVORY_ADDR_IMMEDIATE) {
        /* OP_PUSH uses unsigned 8-bit immediate fixnum (isa_stack.c:458) */
        val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, off);
    } else if (mode == IVORY_ADDR_FP) {
        uint32_t ea = (uint32_t)cpu->fp.q.pointer + off;
        if (IVORY_UNLIKELY((uint32_t)(ea - cpu->stack_cache_lower_bound) >= IVORY_EMU_STACK_CACHE_SIZE)) {
            goto L_exec_stack;
        }
        val = cpu->stack_cache[ea & IVORY_STACK_CACHE_MASK];
        val.q.cdr_code = IVORY_CDR_NEXT;
    } else if (mode == IVORY_ADDR_LP) {
        uint32_t ea = (uint32_t)cpu->lp.q.pointer + off;
        if (IVORY_UNLIKELY((uint32_t)(ea - cpu->stack_cache_lower_bound) >= IVORY_EMU_STACK_CACHE_SIZE)) {
            goto L_exec_stack;
        }
        val = cpu->stack_cache[ea & IVORY_STACK_CACHE_MASK];
        val.q.cdr_code = IVORY_CDR_NEXT;
    } else {
        /* IVORY_ADDR_SP */
        uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
        if (off == 0U) {
            /* SP-pop then push: net effect clears TOS CDR code */
            if (IVORY_UNLIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) >= IVORY_EMU_STACK_CACHE_SIZE)) {
                goto L_exec_stack;
            }
            IvoryWord tos = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
            tos.q.cdr_code = IVORY_CDR_NEXT;
            cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK] = tos;
            cpu->scratchpad[0] = tos;
            DISPATCH_NEXT_STRIDE();
        }
        uint32_t ea = cur_sp + off - 255U;
        if (IVORY_UNLIKELY((uint32_t)(ea - cpu->stack_cache_lower_bound) >= IVORY_EMU_STACK_CACHE_SIZE)) {
            goto L_exec_stack;
        }
        val = cpu->stack_cache[ea & IVORY_STACK_CACHE_MASK];
        val.q.cdr_code = IVORY_CDR_NEXT;
    }
    uint32_t new_sp = (uint32_t)cpu->sp.q.pointer + 1U;
    uint32_t active = (uint32_t)(new_sp - cpu->stack_cache_lower_bound);
    if (IVORY_LIKELY(((new_sp & 0x7CU) != (cpu->stack_cache_overflow_limit & 0x7CU)) &&
                     active < 112U)) {
        cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_sp);
        cpu->stack_cache[new_sp & IVORY_STACK_CACHE_MASK] = val;
        cpu->scratchpad[0] = val;
        DISPATCH_NEXT_STRIDE();
    }
    goto L_exec_stack;
}

L_op_pop: {
    uint32_t mode = (cur.imm >> 8) & 3U;
    uint32_t off = cur.imm & 0xFFU;
    uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
    uint32_t ea;
    if (mode == IVORY_ADDR_FP) {
        ea = (uint32_t)cpu->fp.q.pointer + off;
    } else if (mode == IVORY_ADDR_LP) {
        ea = (uint32_t)cpu->lp.q.pointer + off;
    } else if (mode == IVORY_ADDR_SP && off != 0U) {
        ea = cur_sp + off - 255U;
    } else {
        goto L_exec_stack;
    }
    if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE &&
                     cur_sp > cpu->stack_cache_lower_bound &&
                     (uint32_t)(ea - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
        IvoryWord val = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
        uint32_t next_sp = cur_sp - 1U;
        cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, next_sp);
        cpu->stack_cache[ea & IVORY_STACK_CACHE_MASK] = val;
        cpu->scratchpad[0] = cpu->stack_cache[next_sp & IVORY_STACK_CACHE_MASK];
        DISPATCH_NEXT_STRIDE();
    }
    goto L_exec_stack;
}

L_op_movem: {
    uint32_t mode = (cur.imm >> 8) & 3U;
    uint32_t off = cur.imm & 0xFFU;
    uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
    uint32_t ea;
    if (mode == IVORY_ADDR_FP) {
        ea = (uint32_t)cpu->fp.q.pointer + off;
    } else if (mode == IVORY_ADDR_LP) {
        ea = (uint32_t)cpu->lp.q.pointer + off;
    } else if (mode == IVORY_ADDR_SP && off != 0U) {
        ea = cur_sp + off - 255U;
    } else {
        goto L_exec_stack;
    }
    if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE &&
                     (uint32_t)(ea - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
        IvoryWord tos = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
        cpu->stack_cache[ea & IVORY_STACK_CACHE_MASK] = tos;
        if (ea == cur_sp) {
            cpu->scratchpad[0] = tos;
        }
        DISPATCH_NEXT_STRIDE();
    }
    goto L_exec_stack;
}

L_op_branch: {
    int32_t delta = (int32_t)(int16_t)((cur.imm & 0x3FFU) << 6) >> 6;
    int32_t next_slot = CUR_SLOT_IDX() + delta;
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_LIKELY(next_slot >= 0 && next_slot < 512)) {
        ip = &slots[next_slot];
        if (IVORY_UNLIKELY(--slice_budget == 0U ||
                           (delta < 0 && !cpu->cr.bits.call_started &&
                            ((board != NULL && board->irq_active_cached != 0U) ||
                             (cpu->preempt_reg & 0x01U) != 0U ||
                             cpu->cr.bits.trace_pending != 0U)))) {
            goto L_budget_exhausted;
        }
        cur = *ip;
        goto *k_disp[cur.handler_id];
    }
    int64_t next_hw = ((int64_t)cur_page_base_vma << 1) + (int64_t)next_slot;
    uint64_t nhw = (uint64_t)next_hw;
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT,
                              (nhw & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,
                              (uint32_t)(nhw >> 1));
    goto L_outer_reload;
}

L_op_branch_cond: {
    uint32_t op = (uint32_t)cur.handler_id;
    bool branch_on_true = ((op & 8U) == 0U);
    uint32_t no_pop_base = (op >> 2) & 1U;
    uint32_t taken_pops = 1U + ((op >> 1) & 1U) - no_pop_base;
    uint32_t else_pops = 1U + (op & 1U) - no_pop_base;
    int32_t delta = (int32_t)(int16_t)((cur.imm & 0x3FFU) << 6) >> 6;

    uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
    if (IVORY_UNLIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) >= IVORY_EMU_STACK_CACHE_SIZE)) {
        goto L_exec_stack;
    }
    IvoryWord tos = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
    bool is_true = (tos.q.data_type != DTP_NIL);
    bool taken = branch_on_true ? is_true : !is_true;

    if (IVORY_UNLIKELY(taken && delta == 0)) {
        cpu->macro_sp = cpu->sp;
        MATERIALIZE_PC_AND_INSTR();
        IvoryStatus st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                             (uint32_t)cpu->pc.q.pointer,
                                             IVORY_REV4_USTATE_BRANCH_DOT_ERROR, false);
        cpu->instr_count++;
        cpu->cycle_count++;
        steps++;
        cpu->last_status = st;
        if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
            FLUSH_TIMERS();
            return st;
        }
        goto L_outer_reload;
    }

    uint32_t pops = taken ? taken_pops : else_pops;
    if (pops > 0U) {
        if (IVORY_LIKELY((cur_sp - cpu->stack_cache_lower_bound) >= pops)) {
            uint32_t next_sp = cur_sp - pops;
            cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, next_sp);
            cpu->scratchpad[0] = cpu->stack_cache[next_sp & IVORY_STACK_CACHE_MASK];
        } else {
            goto L_exec_stack;
        }
    }

    if (taken) {
        int32_t next_slot = CUR_SLOT_IDX() + delta;
        cpu->instr_count++;
        cpu->cycle_count++;
        steps++;
        if (IVORY_LIKELY(next_slot >= 0 && next_slot < 512)) {
            ip = &slots[next_slot];
            if (IVORY_UNLIKELY(--slice_budget == 0U ||
                               (delta < 0 && !cpu->cr.bits.call_started &&
                                ((board != NULL && board->irq_active_cached != 0U) ||
                                 (cpu->preempt_reg & 0x01U) != 0U ||
                                 cpu->cr.bits.trace_pending != 0U)))) {
                goto L_budget_exhausted;
            }
            cur = *ip;
            goto *k_disp[cur.handler_id];
        }
        int64_t next_hw = ((int64_t)cur_page_base_vma << 1) + (int64_t)next_slot;
        uint64_t nhw = (uint64_t)next_hw;
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT,
                                  (nhw & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,
                                  (uint32_t)(nhw >> 1));
        goto L_outer_reload;
    }
    DISPATCH_NEXT_STRIDE();
}

L_exec_stack: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    IvoryStatus st = ivory_isa_exec_stack(cpu, hw);
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, false);
}

L_exec_arith: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    IvoryStatus st = ivory_isa_exec_arith(cpu, hw);
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, false);
}

L_exec_lisp: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    uint64_t inv0 = dcache->inval_epoch;
    IvoryStatus st = ivory_isa_exec_lisp(cpu, hw);
    bool need_reload = (dcache->inval_epoch != inv0) ||
                       (board != NULL && (board->dma_service_pending != 0U ||
                                          board->pv_idle_yield_us != 0U));
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, need_reload);
}

L_exec_call: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    uint64_t inv0 = dcache->inval_epoch;
    IvoryStatus st = ivory_isa_exec_call(cpu, hw);
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, dcache->inval_epoch != inv0);
}

L_exec_call_sync: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    IvoryStatus st = ivory_isa_exec_call(cpu, hw);
    /* Returns/unbinds/catch-close may unmask IRQs, preempt_reg, or trace bits */
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, true);
}

L_exec_sys_fast: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    uint64_t inv0 = dcache->inval_epoch;
    IvoryStatus st = ivory_isa_exec_sys(cpu, hw);
    THREADED_FINISH_CALLOUT(st, (uint8_t)hw.stack_op.opcode, old_pc, dcache->inval_epoch != inv0);
}

L_exec_sys_sync: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    IvoryWord old_pc = cpu->pc;
    IvoryHalfwordInstr hw;
    hw.raw = cur.imm;
    uint8_t sop = (uint8_t)hw.stack_op.opcode;
    uint64_t inv0 = dcache->inval_epoch;
    uint64_t cmep0 = mem->code_map_epoch;
    uint64_t mmio0 = (board != NULL) ? board->mmio_activity_count : 0U;
    bool need_sync = cpu_sys_op_needs_sync(cpu, mem, sop, hw);
    if (need_sync) {
        FLUSH_TIMERS();
    }
    IvoryStatus st = ivory_isa_exec_sys(cpu, hw);
    bool did_mmio = (board != NULL && board->mmio_activity_count != mmio0);
    bool need_reload = (dcache->inval_epoch != inv0) ||
                       (mem->code_map_epoch != cmep0);
    if (need_sync || did_mmio) {
        horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
        if (!cpu->external_clock) {
            uint64_t target_cycles = horizon_target_us << 2;
            uint64_t next_cyc = cpu->cycle_count + 1U;
            uint64_t rem = (target_cycles > next_cyc) ? (target_cycles - next_cyc) : 0U;
            if (rem == 0U) {
                need_reload = true;
            } else if ((rem + 1U) < slice_budget) {
                slice_budget = rem + 1U;
            }
        }
        if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
            cpu_service_kbd_nmi(cpu, board);
            need_reload = true;
        }
        if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
            merlin_service_dma(board, cpu);
        }
        if ((board != NULL && (board->irq_active_cached != 0U ||
                               board->dma_service_pending != 0U ||
                               board->pv_idle_yield_us != 0U)) ||
            (cpu->preempt_reg & 0x01U) != 0U ||
            (cpu->cr.raw & UINT32_C(0x38000000)) != 0U) {
            need_reload = true;
        }
    } else {
        if (IVORY_UNLIKELY(board != NULL &&
                           (board->dma_service_pending != 0U ||
                            board->pv_idle_yield_us != 0U))) {
            if (board->dma_service_pending != 0U) {
                merlin_service_dma(board, cpu);
            }
            need_reload = true;
        }
        if ((sop == OP_WRITE_INTERNAL_REGISTER &&
             (hw.immed10_op.immed10 == 0014U || hw.immed10_op.immed10 == 0023U)) ||
            sop == OP_CHECK_PREEMPT_REQUEST) {
            if ((board != NULL && board->irq_active_cached != 0U) ||
                (cpu->preempt_reg & 0x01U) != 0U ||
                (cpu->cr.raw & UINT32_C(0x38000000)) != 0U) {
                need_reload = true;
            }
        }
    }
    THREADED_FINISH_CALLOUT(st, sop, old_pc, need_reload);
}

L_trap_fetch_transport: {
    cpu->macro_sp = cpu->sp;
    int32_t sidx_ = CUR_SLOT_IDX();
    uint32_t fetch_vma_ = cur_page_base_vma + (uint32_t)(sidx_ >> 1);
    IvoryDataType dtp_ = (sidx_ & 1) ? DTP_ODD_PC : DTP_EVEN_PC;
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, dtp_, fetch_vma_);
    IvoryWord iw_ = dp->raw_page[sidx_ >> 1];
    iw_.raw &= IVORY_WORD_MASK;
    cpu->memory_data = iw_;
    FLUSH_TIMERS();
    IvoryStatus st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, fetch_vma_, 0U, false);
    /* Pre-fetch trap: matches cpu_step_internal() (steps++ only; no instr/cycle bump) */
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
        FLUSH_TIMERS();
        return st;
    }
    horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    goto L_outer_reload;
}

L_trap_fence:
L_trap_odd_fullword: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    FLUSH_TIMERS();
    IvoryStatus st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                         (uint32_t)cpu->pc.q.pointer,
                                         IVORY_REV4_USTATE_I_STAGE_ERROR, false);
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
        FLUSH_TIMERS();
        return st;
    }
    horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    goto L_outer_reload;
}

L_trap_illegal_fullword: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    FLUSH_TIMERS();
    IvoryStatus st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                         (uint32_t)cpu->pc.q.pointer,
                                         IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR, false);
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
        FLUSH_TIMERS();
        return st;
    }
    horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    goto L_outer_reload;
}

L_trap_unimp: {
    cpu->macro_sp = cpu->sp;
    MATERIALIZE_PC_AND_INSTR();
    FLUSH_TIMERS();
    uint8_t op = cur.aux;
    IvoryStatus st = ivory_cpu_take_trap(cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                                         (uint32_t)cpu->pc.q.pointer, op, true);
    cpu->instr_count++;
    cpu->cycle_count++;
    steps++;
    if (IVORY_UNLIKELY(cpu->halted)) {
        FLUSH_TIMERS();
        cpu->last_status = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        return cpu->last_status;
    }
    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
        FLUSH_TIMERS();
        return st;
    }
    horizon_target_us = cpu_compute_horizon_us(cpu, board, flushed_us);
    goto L_outer_reload;
}

#undef FLUSH_TIMERS
#undef CUR_SLOT_IDX
#undef MATERIALIZE_PC_AND_INSTR
#undef MATERIALIZE_PC_FROM_IP
#undef DISPATCH_NEXT_STRIDE
#undef THREADED_FINISH_CALLOUT
}

#if (defined(__x86_64__) || defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)

static inline void dcache_bump_asm_l0_gen(IvoryDcache *dcache) {
    if (++dcache->asm_l0_gen == 0U) {
        for (uint32_t i = 0U; i < IVORY_ASM_L0_PAGES_COUNT; i++) {
            dcache->asm_l0[i].gen = 0U;
        }
        dcache->asm_l0_gen = 1U;
    }
}

static inline void asm_ctx_flush_timers(IvoryAsmLoopCtx *ctx, IvoryCpu *cpu, MerlinBoard *board) {
    uint64_t now_us = cpu->cycle_count >> 2;
    if (now_us > ctx->flushed_us) {
        uint64_t delta_us = now_us - ctx->flushed_us;
        ctx->flushed_us = now_us;
        if (!cpu->external_clock) {
            if (board != NULL) {
                merlin_tick(board, cpu, delta_us);
            } else {
                cpu->microsecond_clock += (uint32_t)delta_us;
            }
        }
    }
}

static inline bool cpu_op_is_call_sync(uint8_t op) {
    switch (op) {
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_RETURN_KLUDGE:
    case OP_UNBIND_N:
    case OP_RESTORE_BINDING_STACK:
    case OP_CATCH_CLOSE:
        return true;
    default:
        return false;
    }
}

IVORY_NOINLINE int ivory_cpu_slow_trampoline(IvoryAsmLoopCtx *ctx, uint32_t slot_idx) {
    IvoryCpu *cpu = ctx->cpu;
    IvoryMem *mem = cpu->mem;
    MerlinBoard *board = mem->board;
    IvoryDcache *dcache = mem->dcache;
    const IvoryDecodedSlot cur = ctx->slots_base[slot_idx];
    const IvoryWord old_pc = cpu->pc;
    const uint16_t hid = cur.handler_id;
    const uint64_t old_code_map_epoch = mem->code_map_epoch;
    const uint64_t inv0 = dcache->inval_epoch;
    const uint64_t mmio0 = (board != NULL) ? board->mmio_activity_count : 0U;

    IvoryStatus st = IVORY_OK;
    bool is_packed = false;
    uint8_t packed_op = 0U;
    bool force_exit = false;

    if (hid < 256U || (hid >= HANDLER_SPEC_START && hid <= HANDLER_SPEC_END)) {
        is_packed = true;
        packed_op = (hid < 256U) ? (uint8_t)hid : (uint8_t)((cur.imm >> 10) & 0xFFU);
        IvoryHalfwordInstr hw;
        hw.raw = cur.imm;
        switch (k_opcode_router[packed_op]) {
        case CPU_OP_ROUTE_STACK:
            st = ivory_isa_exec_stack(cpu, hw);
            break;
        case CPU_OP_ROUTE_ARITH:
            st = ivory_isa_exec_arith(cpu, hw);
            break;
        case CPU_OP_ROUTE_LISP:
            st = ivory_isa_exec_lisp(cpu, hw);
            if (board != NULL && (board->dma_service_pending != 0U ||
                                  board->pv_idle_yield_us != 0U)) {
                force_exit = true;
            }
            break;
        case CPU_OP_ROUTE_CALL:
            st = ivory_isa_exec_call(cpu, hw);
            if (cpu_op_is_call_sync(packed_op)) {
                force_exit = true;
            }
            break;
        case CPU_OP_ROUTE_SYS: {
            bool need_sync = cpu_sys_op_needs_sync(cpu, mem, packed_op, hw);
            if (need_sync) {
                asm_ctx_flush_timers(ctx, cpu, board);
            }
            st = ivory_isa_exec_sys(cpu, hw);
            bool did_mmio = (board != NULL && board->mmio_activity_count != mmio0);
            if (need_sync || did_mmio) {
                ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
                if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
                    cpu_service_kbd_nmi(cpu, board);
                    force_exit = true;
                }
                if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
                    merlin_service_dma(board, cpu);
                }
                if ((board != NULL && (board->irq_active_cached != 0U ||
                                       board->dma_service_pending != 0U ||
                                       board->pv_idle_yield_us != 0U)) ||
                    (cpu->preempt_reg & 0x01U) != 0U ||
                    (cpu->cr.raw & UINT32_C(0x38000000)) != 0U) {
                    force_exit = true;
                }
            } else {
                if (IVORY_UNLIKELY(board != NULL &&
                                   (board->dma_service_pending != 0U ||
                                    board->pv_idle_yield_us != 0U))) {
                    if (board->dma_service_pending != 0U) {
                        merlin_service_dma(board, cpu);
                    }
                    force_exit = true;
                }
                if ((packed_op == OP_WRITE_INTERNAL_REGISTER &&
                     (hw.immed10_op.immed10 == 0014U || hw.immed10_op.immed10 == 0023U)) ||
                    packed_op == OP_CHECK_PREEMPT_REQUEST) {
                    if ((board != NULL && board->irq_active_cached != 0U) ||
                        (cpu->preempt_reg & 0x01U) != 0U ||
                        (cpu->cr.raw & UINT32_C(0x38000000)) != 0U) {
                        force_exit = true;
                    }
                }
            }
            break;
        }
        default:
            asm_ctx_flush_timers(ctx, cpu, board);
            st = ivory_cpu_take_trap(cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + packed_op),
                                     (uint32_t)cpu->pc.q.pointer, packed_op, true);
            ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
            force_exit = true;
            break;
        }
    } else if (hid == HANDLER_FW_PUSH_CONST) {
        IvoryWord val;
        val.raw = ((uint64_t)cur.aux << 32) | (uint64_t)cur.imm;
        st = ivory_cpu_push(cpu, val);
    } else if (hid == HANDLER_FW_PUSH_EVCP) {
        IvoryWord val;
        st = ivory_mem_cycle_read(cpu, cur.imm, DTP_EXTERNAL_VALUE_CELL_POINTER,
                                  IVORY_MEM_DATA_READ, &val, NULL);
        if (IVORY_LIKELY(st == IVORY_OK)) {
            val.q.cdr_code = IVORY_CDR_NEXT;
            st = ivory_cpu_push(cpu, val);
        }
    } else if (hid >= HANDLER_FW_CALL_COMPILED_EVEN &&
               hid <= HANDLER_FW_CALL_GENERIC_PREFETCH) {
        st = ivory_isa_exec_fullword_call(cpu, cpu->current_instruction);
    } else if (hid == HANDLER_TRAP_FETCH_TRANSPORT) {
        asm_ctx_flush_timers(ctx, cpu, board);
        cpu->memory_data = cpu->current_instruction;
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT,
                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
        ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
        /* Pre-fetch trap: matches cpu_step_internal() (no instr_count / cycle_count bump) */
        ctx->executed++;
        if (ctx->rem_budget > 0U) {
            ctx->rem_budget--;
        }
        if (IVORY_UNLIKELY(cpu->halted)) {
            asm_ctx_flush_timers(ctx, cpu, board);
            IvoryStatus hst = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
            cpu->last_status = hst;
            ctx->exit_status = (int32_t)hst;
            return ASM_TRAMP_EXIT;
        }
        cpu->last_status = st;
        ctx->exit_status = (int32_t)((st == IVORY_OK || st == IVORY_TRAP_TAKEN) ? IVORY_OK : st);
        return ASM_TRAMP_EXIT;
    } else if (hid == HANDLER_TRAP_FENCE || hid == HANDLER_TRAP_ODD_FULLWORD) {
        asm_ctx_flush_timers(ctx, cpu, board);
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                 IVORY_REV4_USTATE_I_STAGE_ERROR, false);
        ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
        force_exit = true;
    } else if (hid == HANDLER_TRAP_ILLEGAL_FULLWORD) {
        asm_ctx_flush_timers(ctx, cpu, board);
        st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                 IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR, false);
        ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
        force_exit = true;
    } else if (hid == HANDLER_TRAP_UNIMP_OPCODE) {
        asm_ctx_flush_timers(ctx, cpu, board);
        uint8_t op = cur.aux;
        st = ivory_cpu_take_trap(cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                                 (uint32_t)cpu->pc.q.pointer, op, true);
        ctx->horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx->flushed_us);
        force_exit = true;
    } else {
        asm_ctx_flush_timers(ctx, cpu, board);
        ctx->exit_status = (int32_t)IVORY_ERR_UNIMPLEMENTED_OPCODE;
        return ASM_TRAMP_EXIT;
    }

    if (IVORY_UNLIKELY(dcache->inval_epoch != inv0 ||
                       mem->code_map_epoch != old_code_map_epoch)) {
        dcache_bump_asm_l0_gen(dcache);
        ctx->l0_gen = dcache->asm_l0_gen;
        dcache->asm_l0_inval_epoch = dcache->inval_epoch;
        dcache->asm_l0_code_map_epoch = mem->code_map_epoch;
        force_exit = true;
    }

    cpu->instr_count++;
    cpu->cycle_count++;
    ctx->executed++;
    if (ctx->rem_budget > 0U) {
        ctx->rem_budget--;
    }

    if (IVORY_UNLIKELY(cpu->halted)) {
        asm_ctx_flush_timers(ctx, cpu, board);
        IvoryStatus hst = (st == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        cpu->last_status = hst;
        ctx->exit_status = (int32_t)hst;
        return ASM_TRAMP_EXIT;
    }

    cpu->last_status = st;
    if (IVORY_UNLIKELY(st != IVORY_OK)) {
        if (st != IVORY_TRAP_TAKEN) {
            asm_ctx_flush_timers(ctx, cpu, board);
            ctx->exit_status = (int32_t)st;
            return ASM_TRAMP_EXIT;
        }
        ctx->exit_status = (int32_t)IVORY_OK;
        return ASM_TRAMP_EXIT;
    }

    bool seq_advance = (!is_packed || !k_always_sets_pc[packed_op]) && (cpu->pc.raw == old_pc.raw);
    if (seq_advance) {
        const IvoryDecodedSlot *next_ip = ctx->ip + cur.stride;
        ctx->ip = next_ip;
        int32_t next_idx = (int32_t)(next_ip - ctx->slots_base);
        bool budget_done = (ctx->rem_budget == 0U);
        if (!budget_done && !cpu->external_clock) {
            uint64_t target_cycles = ctx->horizon_target_us << 2;
            uint64_t cth = (target_cycles > cpu->cycle_count)
                               ? (target_cycles - cpu->cycle_count) : 0U;
            if (cth == 0U) {
                budget_done = true;
            } else if (cth < ctx->rem_budget) {
                ctx->rem_budget = cth;
            }
        }
        if (force_exit || budget_done || next_idx < 0 || next_idx >= 512) {
            int64_t nhw_s = ((int64_t)ctx->page_base_vma << 1) + (int64_t)next_idx;
            uint64_t nhw = (uint64_t)nhw_s;
            cpu->pc = ivory_make_word(IVORY_CDR_NEXT,
                                      (nhw & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,
                                      (uint32_t)(nhw >> 1));
            ctx->exit_status = (int32_t)IVORY_OK;
            return ASM_TRAMP_EXIT;
        }
        uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
        if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
            cpu->scratchpad[0] = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
        }
        return ASM_TRAMP_CONTINUE;
    }

    /* Instruction modified PC (e.g., FINISH_CALL_N, JUMP, ENTRY, LOOP_*): fast intra-page resume */
    if (!force_exit && ctx->rem_budget > 0U &&
        (cpu->pc.q.data_type == DTP_EVEN_PC || cpu->pc.q.data_type == DTP_ODD_PC)) {
        uint32_t new_vma = (uint32_t)cpu->pc.q.pointer;
        if ((new_vma & ~UINT32_C(0xFF)) == ctx->page_base_vma &&
            !cpu->trace_enabled && mem->num_watchpoints == 0U &&
            (cpu->cr.raw & UINT32_C(0x38000000)) == 0U) {
            bool irq_pending = !cpu->cr.bits.call_started &&
                               ((board != NULL && board->irq_active_cached != 0U) ||
                                (cpu->preempt_reg & 0x01U) != 0U ||
                                cpu->cr.bits.trace_pending != 0U);
            bool horizon_ok = true;
            if (!cpu->external_clock) {
                uint64_t target_cycles = ctx->horizon_target_us << 2;
                uint64_t cth = (target_cycles > cpu->cycle_count)
                                   ? (target_cycles - cpu->cycle_count) : 0U;
                if (cth == 0U) {
                    horizon_ok = false;
                } else if (cth < ctx->rem_budget) {
                    ctx->rem_budget = cth;
                }
            }
            if (!irq_pending && horizon_ok) {
                uint32_t nslot = ((new_vma & 0xFFU) << 1) |
                                 ((cpu->pc.q.data_type == DTP_ODD_PC) ? 1U : 0U);
                ctx->ip = &ctx->slots_base[nslot];
                uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
                if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
                    cpu->scratchpad[0] = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
                }
                return ASM_TRAMP_CONTINUE;
            }
        }
    }

    ctx->exit_status = (int32_t)IVORY_OK;
    return ASM_TRAMP_EXIT;
}

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
static IVORY_NOINLINE IvoryStatus cpu_run_asm_driver(IvoryCpu *cpu, uint64_t max_steps) {
    static const uint32_t k_zero_irq = 0U; /* pure .rodata sentinel when board == NULL */

    IvoryMem *mem = cpu->mem;
    IvoryDcache *dcache = mem->dcache;
    MerlinBoard *board = mem->board;

    dcache_ensure_ready(cpu, mem, dcache);
    IvoryIcL0Entry *ic_l0 = dcache->ic_l0;
    IvoryAsmL0Page *asm_l0 = dcache->asm_l0;

    if (IVORY_UNLIKELY(mem->code_map_epoch != dcache->asm_l0_code_map_epoch ||
                       dcache->inval_epoch != dcache->asm_l0_inval_epoch)) {
        dcache_bump_asm_l0_gen(dcache);
        dcache->asm_l0_code_map_epoch = mem->code_map_epoch;
        dcache->asm_l0_inval_epoch = dcache->inval_epoch;
    }

    uint64_t steps = 0U;
    IvoryAsmLoopCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cpu = cpu;
    ctx.irq_active_ptr = (board != NULL) ? &board->irq_active_cached : &k_zero_irq;
    ctx.l0_gen = dcache->asm_l0_gen;
    ctx.l0_pages = asm_l0;
    ctx.flushed_us = cpu->cycle_count >> 2;
    ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);

    for (;;) {
        if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
            cpu_service_kbd_nmi(cpu, board);
        }
        if (IVORY_UNLIKELY(cpu->halted)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            return (cpu->last_status == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        }
        if (IVORY_UNLIKELY(max_steps > 0U && steps >= max_steps)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            return IVORY_OK;
        }
        if (IVORY_UNLIKELY(board != NULL && board->pv_idle_yield_us != 0U)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            return IVORY_OK;
        }

        if (IVORY_UNLIKELY(!cpu->external_clock && (cpu->cycle_count >> 2) >= ctx.horizon_target_us)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);
        }

        if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
            merlin_service_dma(board, cpu);
        }

        /* Check asynchronous interrupts / preempt / trace pending before fetch */
        if (IVORY_LIKELY(!cpu->cr.bits.call_started)) {
            if (IVORY_UNLIKELY((board != NULL && board->irq_active_cached != 0U) ||
                               (cpu->preempt_reg & 0x01U) != 0U ||
                               cpu->cr.bits.trace_pending != 0U)) {
                IvoryStatus irq_st = IVORY_OK;
                bool took_irq = false;
                cpu->macro_sp = cpu->sp;
                if (board != NULL && board->irq_active_cached != 0U) {
                    if (merlin_high_prio_irq_asserted(board) &&
                        cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) {
                        irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_HIGH_PRIO_SEQ_BREAK,
                                                     (uint32_t)cpu->pc.q.pointer, 0U, false);
                        took_irq = true;
                    } else if (merlin_low_prio_irq_asserted(board) &&
                               cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                        irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_LOW_PRIO_SEQ_BREAK,
                                                     (uint32_t)cpu->pc.q.pointer, 0U, false);
                        took_irq = true;
                    }
                }
                if (!took_irq && (cpu->preempt_reg & 0x01U) != 0U &&
                    cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_PREEMPT_REQUEST,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                }
                if (!took_irq && cpu->cr.bits.trace_pending != 0U) {
                    cpu->cr.bits.trace_pending = 0U;
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRACE,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                }
                if (took_irq) {
                    steps++;
                    if (IVORY_UNLIKELY(irq_st != IVORY_OK && irq_st != IVORY_TRAP_TAKEN)) {
                        asm_ctx_flush_timers(&ctx, cpu, board);
                        return irq_st;
                    }
                    continue;
                }
            }
        }

        /* Fall back to single-step interpreter if trace/watchpoints active */
        if (IVORY_UNLIKELY(cpu->trace_enabled || mem->num_watchpoints != 0U ||
                           (cpu->cr.raw & UINT32_C(0x38000000)) != 0U)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
            ctx.flushed_us = cpu->cycle_count >> 2;
            ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        IvoryDataType pc_dtp = (IvoryDataType)cpu->pc.q.data_type;
        if (IVORY_UNLIKELY(pc_dtp != DTP_EVEN_PC && pc_dtp != DTP_ODD_PC)) {
            cpu->macro_sp = cpu->sp;
            IvoryStatus trap_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                                      (uint32_t)cpu->pc.q.pointer,
                                                      IVORY_REV4_USTATE_I_STAGE_ERROR, false);
            steps++;
            if (IVORY_UNLIKELY(trap_st != IVORY_OK && trap_st != IVORY_TRAP_TAKEN)) {
                asm_ctx_flush_timers(&ctx, cpu, board);
                return trap_st;
            }
            continue;
        }

        uint32_t fetch_vma = (uint32_t)cpu->pc.q.pointer;
        uint32_t vpn = fetch_vma >> IVORY_PAGE_OFFSET_BITS;
        IvoryIcL0Entry *ic_ent = &ic_l0[vpn & IVORY_IC_L0_PAGES_MASK];
        const IvoryWord *raw_page = ic_ent->page;
        uint32_t ppn_tag = ic_ent->ppn_tag;
        if (IVORY_UNLIKELY(raw_page == NULL || ic_ent->vpn != vpn ||
                           ic_ent->epoch != mem->code_map_epoch)) {
            uint64_t resolved_epoch = 0U;
            ppn_tag = IVORY_DCACHE_EMPTY_PPN;
            raw_page = ivory_mem_resolve_icache_page(cpu, fetch_vma, &resolved_epoch, &ppn_tag);
            ic_ent->page = raw_page;
            ic_ent->vpn = (raw_page != NULL) ? vpn : UINT32_MAX;
            ic_ent->epoch = resolved_epoch;
            ic_ent->ppn_tag = ppn_tag;
        }
        if (IVORY_UNLIKELY(raw_page == NULL)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
            ctx.flushed_us = cpu->cycle_count >> 2;
            ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        /* If code_map_epoch or dcache inval_epoch changed, bump persistent ASM L0 gen in O(1) */
        if (IVORY_UNLIKELY(mem->code_map_epoch != dcache->asm_l0_code_map_epoch ||
                           dcache->inval_epoch != dcache->asm_l0_inval_epoch)) {
            dcache_bump_asm_l0_gen(dcache);
            dcache->asm_l0_code_map_epoch = mem->code_map_epoch;
            dcache->asm_l0_inval_epoch = dcache->inval_epoch;
        }

        IvoryDecodedPage *dp = ivory_dcache_lookup_or_decode(
            dcache, ppn_tag, raw_page, cpu->zone_oldspace, cpu->ephemeral_oldspace);
        if (IVORY_UNLIKELY(dp == NULL)) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            IvoryStatus fb_st = cpu_step_internal(cpu, ic_l0, IVORY_IC_L0_PAGES_MASK);
            ctx.flushed_us = cpu->cycle_count >> 2;
            ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        /* Sync ctx.l0_gen & populate persistent 512-entry ASM L0 decoded page cache */
        ctx.l0_gen = dcache->asm_l0_gen;
        asm_l0[vpn & ASM_L0_PAGES_MASK].vpn = vpn;
        asm_l0[vpn & ASM_L0_PAGES_MASK].gen = ctx.l0_gen;
        asm_l0[vpn & ASM_L0_PAGES_MASK].dpage = dp;

        uint64_t slice_budget = (max_steps > 0U) ? (max_steps - steps) : UINT64_C(4096);
        if (!cpu->external_clock) {
            uint64_t target_cycles = ctx.horizon_target_us << 2;
            uint64_t cth = (target_cycles > cpu->cycle_count)
                               ? (target_cycles - cpu->cycle_count) : 1U;
            if (cth < slice_budget) {
                slice_budget = cth;
            }
        }

        /* Ensure scratchpad[0] mirrors TOS before loading %r12 in ASM */
        uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
        if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
            cpu->scratchpad[0] = cpu->stack_cache[cur_sp & IVORY_STACK_CACHE_MASK];
        }

        const IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);
        ctx.dpage = dp;
        ctx.slots_base = slots;
        ctx.ip = &slots[((fetch_vma & 0xFFU) << 1) | ((pc_dtp == DTP_ODD_PC) ? 1U : 0U)];
        ctx.page_base_vma = vpn << IVORY_PAGE_OFFSET_BITS;
        ctx.cur_ppn_tag = ppn_tag;
        ctx.cur_set = ivory_dcache_set_idx(ppn_tag);
        ctx.rem_budget = slice_budget;
        ctx.executed = 0U;
        ctx.exit_status = (int32_t)IVORY_OK;
        ctx.exit_reason = ASM_EXIT_BUDGET;

        IvoryStatus asm_st = ivory_cpu_run_arm64_asm(&ctx);
        steps += ctx.executed;

        if (IVORY_UNLIKELY(asm_st != IVORY_OK)) {
            return asm_st;
        }
        if (ctx.exit_reason == ASM_EXIT_BUDGET) {
            asm_ctx_flush_timers(&ctx, cpu, board);
            ctx.horizon_target_us = cpu_compute_horizon_us(cpu, board, ctx.flushed_us);
        }
    }
}
#endif /* (__aarch64__ || _M_ARM64) && !IVORY_FORCE_PORTABLE */
#endif /* (__x86_64__ || __aarch64__ || _M_ARM64) && !IVORY_FORCE_PORTABLE */
#endif /* __GNUC__ */

uint64_t ivory_cpu_compute_horizon_us(const IvoryCpu *cpu, const MerlinBoard *board,
                                      uint64_t flushed_us) {
#if defined(__GNUC__)
    return cpu_compute_horizon_us(cpu, board, flushed_us);
#else
    (void)board;
    if (cpu != NULL && cpu->external_clock) {
        return UINT64_MAX;
    }
    return flushed_us + 256U;
#endif
}

void ivory_cpu_service_kbd_nmi(IvoryCpu *cpu, MerlinBoard *board) {
    cpu_service_kbd_nmi(cpu, board);
}

static IVORY_NOINLINE IvoryStatus cpu_run_threaded(IvoryCpu *cpu, uint64_t max_steps) {
    return cpu_run_threaded_ex(cpu, max_steps, NULL, NULL, true);
}

IvoryStatus ivory_cpu_run_threaded_slice(IvoryCpu *cpu, uint64_t max_steps,
                                         uint64_t *flushed_us_io,
                                         uint64_t *horizon_target_us_io) {
#if defined(__GNUC__)
    return cpu_run_threaded_ex(cpu, max_steps, flushed_us_io, horizon_target_us_io, false);
#else
    (void)flushed_us_io;
    (void)horizon_target_us_io;
    return ivory_cpu_run(cpu, max_steps, 0U, false);
#endif
}

IvoryStatus ivory_cpu_run_asm_fallback(IvoryCpu *cpu, uint64_t max_steps) {
#if defined(__GNUC__) && (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
    return cpu_run_asm_driver(cpu, max_steps);
#elif defined(__GNUC__)
    return cpu_run_threaded(cpu, max_steps);
#else
    return ivory_cpu_run(cpu, max_steps, 0U, false);
#endif
}

IvoryStatus ivory_cpu_run(IvoryCpu *cpu, uint64_t max_steps, uint32_t break_vma, bool has_break) {
    if (IVORY_UNLIKELY(!cpu)) {
        return IVORY_ERR_INVALID_ARG;
    }
#if defined(__GNUC__)
    if (IVORY_LIKELY(!has_break && cpu->mem != NULL && cpu->mem->dcache != NULL &&
                     !cpu->trace_enabled && cpu->mem->num_watchpoints == 0U &&
                     (cpu->cr.raw & UINT32_C(0x38000000)) == 0U)) {
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
        if (ivory_accel_uses_jit(cpu->mem->dcache->accel_tier)) {
            return ivory_cpu_run_jit_x64_driver(cpu, max_steps);
        }
#endif
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
        if (ivory_accel_uses_asm(cpu->mem->dcache->accel_tier)) {
            return cpu_run_asm_driver(cpu, max_steps);
        }
#endif
        return cpu_run_threaded(cpu, max_steps);
    }
#endif
    IvoryIcL0Entry ic[CPU_ICACHE_FALLBACK_SLOTS];
    for (uint32_t i = 0U; i < CPU_ICACHE_FALLBACK_SLOTS; i++) {
        ic[i].vpn = UINT32_MAX;
        ic[i].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        ic[i].epoch = UINT64_MAX;
        ic[i].page = NULL;
    }
    MerlinBoard *board = (cpu->mem != NULL) ? cpu->mem->board : NULL;
    if (IVORY_UNLIKELY(cpu->halted && board != NULL && board->console.kbd_nmi_pending)) {
        cpu_service_kbd_nmi(cpu, board);
    }
    uint64_t steps = 0U;
    while (IVORY_LIKELY(!cpu->halted)) {
        if (IVORY_UNLIKELY(max_steps > 0U && steps >= max_steps)) {
            return IVORY_OK;
        }
        if (IVORY_UNLIKELY(board != NULL && board->pv_idle_yield_us != 0U)) {
            return IVORY_OK;
        }
        if (IVORY_UNLIKELY(has_break && (uint32_t)cpu->pc.q.pointer == break_vma)) {
            return IVORY_OK;
        }
        IvoryStatus st = cpu_step_internal(cpu, ic, CPU_ICACHE_FALLBACK_MASK);
        steps++;
        if (IVORY_UNLIKELY(st != IVORY_OK && st != IVORY_TRAP_TAKEN)) {
            return st;
        }
    }
    return cpu->last_status == IVORY_ERR_DOUBLE_FAULT ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
}

void ivory_cpu_dump_state(const IvoryCpu *cpu, FILE *out) {
    if (!cpu || !out) {
        return;
    }
    fprintf(out,
            "IvoryCpu State:\n"
            "  PC   = %s:0x%08X  CONT = %s:0x%08X\n"
            "  FP   = 0x%08X  LP = 0x%08X  SP = 0x%08X  SC_LB = 0x%08X\n"
            "  CR   = 0x%08X (mode=%u arg_size=%u caller_sz=%u disp=%u apply=%u ea=%u cs=%u)\n"
            "  BAR0 = 0x%08X  BAR1 = 0x%08X  BAR2 = 0x%08X  BAR3 = 0x%08X\n"
            "  INSN = %" PRIu64 "  CYCLES = %" PRIu64 "  HALTED = %d  LAST_TRAP = 0o%04o\n",
            (cpu->pc.q.data_type == DTP_EVEN_PC) ? "EVEN" :
            (cpu->pc.q.data_type == DTP_ODD_PC) ? "ODD" : "TAG?",
            (uint32_t)cpu->pc.q.pointer,
            (cpu->continuation.q.data_type == DTP_EVEN_PC) ? "EVEN" :
            (cpu->continuation.q.data_type == DTP_ODD_PC) ? "ODD" : "OTHER",
            (uint32_t)cpu->continuation.q.pointer,
            (uint32_t)cpu->fp.q.pointer,
            (uint32_t)cpu->lp.q.pointer,
            (uint32_t)cpu->sp.q.pointer,
            cpu->stack_cache_lower_bound,
            cpu->cr.raw,
            (unsigned)cpu->cr.bits.trap_mode,
            (unsigned)cpu->cr.bits.argument_size,
            (unsigned)cpu->cr.bits.caller_frame_size,
            (unsigned)cpu->cr.bits.value_disposition,
            (unsigned)cpu->cr.bits.apply,
            (unsigned)cpu->cr.bits.extra_argument,
            (unsigned)cpu->cr.bits.call_started,
            (uint32_t)cpu->bar[0].q.pointer,
            (uint32_t)cpu->bar[1].q.pointer,
            (uint32_t)cpu->bar[2].q.pointer,
            (uint32_t)cpu->bar[3].q.pointer,
            cpu->instr_count,
            cpu->cycle_count,
            cpu->halted ? 1 : 0,
            (unsigned)cpu->last_trap);
}
