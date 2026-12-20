/*
 * SPDX-License-Identifier: MIT
 *
 * isa_lisp.c — Ivory Lists, Arrays, Leaders, Lexical/Instance Vars, Logic & Dispatch
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/{opdef.lisp,sysdef.lisp,sysdf1.lisp}
 *   - genera-original/sys.sct/sys/{icons.lisp,lcons.lisp,i-allocate.lisp,lispfn.lisp}
 *   - genera-original/sys.sct/debugger/itrap.lisp
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 */

#include "ivory_emu.h"

#if defined(__GNUC__) || defined(__clang__)
#define LISP_LIKELY(x)   __builtin_expect(!!(x), 1)
#define LISP_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define LISP_LIKELY(x)   (x)
#define LISP_UNLIKELY(x) (x)
#endif

#define IVORY_MAX_LIST_WALK 1048576U

static inline IvoryWord make_nil(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, UINT32_C(0xF8041200));
}

static inline IvoryWord make_t(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8041208));
}

static inline IvoryWord make_fixnum(int32_t v) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)v);
}

static inline bool is_instance_dtp(uint32_t dtp) {
    return dtp >= DTP_INSTANCE && dtp <= DTP_STRING_INSTANCE;
}

static inline bool is_extended_number_dtp(uint32_t dtp) {
    return (dtp >= DTP_DOUBLE_FLOAT && dtp <= DTP_SPARE_NUMBER);
}

static inline bool words_eq(IvoryWord a, IvoryWord b) {
    return (a.q.data_type == b.q.data_type) && (a.q.pointer == b.q.pointer);
}

static IvoryStatus trap_error(IvoryCpu *cpu, uint32_t fault_vma, uint32_t microstate) {
    return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, fault_vma, microstate, false);
}

static IvoryStatus take_instr_trap1(IvoryCpu *cpu, uint32_t opcode, IvoryWord arg1) {
    IvoryWord args[1];
    args[0] = arg1;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    return ivory_cpu_take_trap_args(
        cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + opcode),
        cpu->pc.q.pointer, 0U, true, args, 1U);
}

static IvoryStatus take_instr_trap2(IvoryCpu *cpu, uint32_t opcode, IvoryWord arg1, IvoryWord arg2) {
    IvoryWord args[2];
    args[0] = arg1;
    args[1] = arg2;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    args[1].q.cdr_code = IVORY_CDR_NEXT;
    return ivory_cpu_take_trap_args(
        cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + opcode),
        cpu->pc.q.pointer, 0U, true, args, 2U);
}

static IvoryStatus take_instr_trap3(IvoryCpu *cpu, uint32_t opcode,
                                    IvoryWord arg1, IvoryWord arg2, IvoryWord arg3) {
    IvoryWord args[3];
    args[0] = arg1;
    args[1] = arg2;
    args[2] = arg3;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    args[1].q.cdr_code = IVORY_CDR_NEXT;
    args[2].q.cdr_code = IVORY_CDR_NEXT;
    return ivory_cpu_take_trap_args(
        cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + opcode),
        cpu->pc.q.pointer, 0U, true, args, 3U);
}

/* ========================================================================== *
 * List Helpers & Fast Cons/CDR Memory Access                                 *
 * ========================================================================== */

#define LISP_POINTER_DTP_MASK (                                \
    (UINT64_C(1) << DTP_NULL)                         |        \
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |        \
    (UINT64_C(1) << DTP_HEADER_P)                     |        \
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |        \
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |        \
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |        \
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |        \
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |        \
    (UINT64_C(1) << DTP_BIGNUM)                       |        \
    (UINT64_C(1) << DTP_BIG_RATIO)                    |        \
    (UINT64_C(1) << DTP_COMPLEX)                      |        \
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |        \
    (UINT64_C(1) << DTP_INSTANCE)                     |        \
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |        \
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |        \
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |        \
    (UINT64_C(1) << DTP_NIL)                          |        \
    (UINT64_C(1) << DTP_LIST)                         |        \
    (UINT64_C(1) << DTP_ARRAY)                        |        \
    (UINT64_C(1) << DTP_STRING)                       |        \
    (UINT64_C(1) << DTP_SYMBOL)                       |        \
    (UINT64_C(1) << DTP_LOCATIVE)                     |        \
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |        \
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |        \
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |        \
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |        \
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |        \
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |        \
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |        \
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |        \
    (UINT64_C(1) << DTP_EVEN_PC)                      |        \
    (UINT64_C(1) << DTP_ODD_PC)                       |        \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |        \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |        \
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |        \
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |        \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |        \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |        \
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |        \
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH)                 \
)

/* Table 13 IVORY_MEM_CDR_READ non-MEM_ACT_OK tags (see mem.c k_cycle_action) */
#define LISP_CDR_READ_SPECIAL_DTP_MASK (          \
    (UINT64_C(1) << DTP_HEADER_P)               | \
    (UINT64_C(1) << DTP_HEADER_I)               | \
    (UINT64_C(1) << DTP_HEADER_FORWARD)         | \
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)        | \
    (UINT64_C(1) << DTP_GC_FORWARD)               \
)

static inline IvoryWord lisp_mask_word(IvoryWord w) {
    w.raw &= IVORY_WORD_MASK;
    return w;
}

static inline bool lisp_is_stack_cache_shadowed(const IvoryCpu *cpu, uint32_t vma,
                                                IvoryDataType addr_dtp) {
    if (LISP_UNLIKELY(addr_dtp == DTP_PHYSICAL_ADDRESS)) {
        return false;
    }
    uint32_t lo = cpu->stack_cache_lower_bound;
    if (LISP_UNLIKELY(lo == 0U && cpu->sp.q.pointer == 0U)) {
        return false;
    }
    return (uint32_t)(vma - lo) < IVORY_EMU_STACK_CACHE_SIZE;
}

static inline bool lisp_is_oldspace_pointer(const IvoryCpu *cpu, IvoryWord word) {
    uint32_t t = (uint32_t)word.q.data_type;
    if (((LISP_POINTER_DTP_MASK >> t) & UINT64_C(1)) == 0U) {
        return false;
    }
    uint32_t ptr = word.q.pointer;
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

static inline IvoryStatus lisp_fast_data_read(IvoryCpu *cpu, uint32_t vma,
                                              IvoryDataType addr_dtp, IvoryWord *out) {
    if (LISP_LIKELY(cpu->mem != NULL &&
                    addr_dtp != DTP_PHYSICAL_ADDRESS &&
                    cpu->mem->num_watchpoints == 0U &&
                    !lisp_is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        IvoryMem *mem = cpu->mem;
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (LISP_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                IvoryWord word = lisp_mask_word(mem->ram[(size_t)pma]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD &&
                                dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    *out = word;
                    return IVORY_OK;
                }
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc =
                &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (LISP_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL)) {
                IvoryWord word = lisp_mask_word(mc->host_page[vma & 0xFFU]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD &&
                                dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    if (LISP_UNLIKELY(mc->transport_trap &&
                                      lisp_is_oldspace_pointer(cpu, word))) {
                        return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, vma,
                                                   (uint32_t)IVORY_MEM_DATA_READ, false);
                    }
                    *out = word;
                    return IVORY_OK;
                }
            }
        }
    }
    return ivory_mem_cycle_read(cpu, vma, addr_dtp, IVORY_MEM_DATA_READ, out, NULL);
}

/*
 * Fast-path Table-13 IVORY_MEM_CDR_READ mirroring ivory_fast_data_read().
 * Per Table 13, CDR_READ does NOT transport-trap on MEM_ACT_OK and only traps
 * or indirects on HEADER_P, HEADER_I, HEADER_FORWARD, ELEMENT_FORWARD, and
 * GC_FORWARD. Optionally returns a pointer to the adjacent word on the same
 * 256-word page (for zero-retranslation CDR_NORMAL resolution).
 */
static inline IvoryStatus ivory_fast_cdr_read(IvoryCpu *cpu, uint32_t vma,
                                              IvoryDataType addr_dtp, IvoryWord *out,
                                              uint32_t *resolved_vma,
                                              const IvoryWord **out_next_slot,
                                              bool *out_page_tt) {
    if (out_next_slot != NULL) {
        *out_next_slot = NULL;
    }
    if (out_page_tt != NULL) {
        *out_page_tt = false;
    }
    if (LISP_LIKELY(cpu->mem != NULL &&
                    addr_dtp != DTP_PHYSICAL_ADDRESS &&
                    cpu->mem->num_watchpoints == 0U &&
                    !lisp_is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        IvoryMem *mem = cpu->mem;
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (LISP_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                IvoryWord word = lisp_mask_word(mem->ram[(size_t)pma]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(((LISP_CDR_READ_SPECIAL_DTP_MASK >> dtp) & UINT64_C(1)) == 0U)) {
                    cpu->memory_data = word;
                    *out = word;
                    if (resolved_vma != NULL) {
                        *resolved_vma = vma;
                    }
                    if (out_next_slot != NULL && (vma & 0xFFU) < 0xFFU &&
                        (pma + 1U) < mem->ram_words) {
                        *out_next_slot = &mem->ram[(size_t)(pma + 1U)];
                    }
                    return IVORY_OK;
                }
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc =
                &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (LISP_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL)) {
                uint32_t off = vma & 0xFFU;
                IvoryWord word = lisp_mask_word(mc->host_page[off]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(((LISP_CDR_READ_SPECIAL_DTP_MASK >> dtp) & UINT64_C(1)) == 0U)) {
                    cpu->memory_data = word;
                    *out = word;
                    if (resolved_vma != NULL) {
                        *resolved_vma = vma;
                    }
                    if (out_next_slot != NULL && off < 0xFFU) {
                        *out_next_slot = &mc->host_page[off + 1U];
                    }
                    if (out_page_tt != NULL) {
                        *out_page_tt = mc->transport_trap;
                    }
                    return IVORY_OK;
                }
            }
        }
    }
    return ivory_mem_cycle_read(cpu, vma, addr_dtp, IVORY_MEM_CDR_READ, out, resolved_vma);
}

/*
 * Single-lookup cons-cell read valid simultaneously for DATA_READ (CAR) and
 * CDR_READ (CDR code) on the common 0-hop RAM/Map-Cache hit.
 * Returns:
 *   > 0: Fast hit; *out_cell has masked 40-bit word (CAR + CDR code) and
 *        cpu->memory_data is updated.
 *   < 0: DATA_READ transport trap taken; *out_status holds IVORY_TRAP_TAKEN.
 *     0: Non-trivial case (forwarding, DTP_NULL, DTP_LOGIC_VARIABLE, trap DTP,
 *        Map-Cache miss, stack-cache shadow, watchpoint); caller falls back.
 */
static inline int lisp_fast_cons_peek_cell(IvoryCpu *cpu, uint32_t vma,
                                           IvoryWord *out_cell,
                                           const IvoryWord **out_next_slot,
                                           bool *out_page_tt,
                                           IvoryStatus *out_status) {
    if (LISP_LIKELY(cpu->mem != NULL &&
                    cpu->mem->num_watchpoints == 0U &&
                    !lisp_is_stack_cache_shadowed(cpu, vma, DTP_LIST))) {
        IvoryMem *mem = cpu->mem;
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (LISP_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                IvoryWord word = lisp_mask_word(mem->ram[(size_t)pma]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD &&
                                dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    *out_cell = word;
                    *out_next_slot = ((vma & 0xFFU) < 0xFFU && (pma + 1U) < mem->ram_words)
                                         ? &mem->ram[(size_t)(pma + 1U)]
                                         : NULL;
                    *out_page_tt = false;
                    return 1;
                }
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc =
                &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (LISP_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL)) {
                uint32_t off = vma & 0xFFU;
                IvoryWord word = lisp_mask_word(mc->host_page[off]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (LISP_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD &&
                                dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    if (LISP_UNLIKELY(mc->transport_trap &&
                                      lisp_is_oldspace_pointer(cpu, word))) {
                        *out_status = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, vma,
                                                          (uint32_t)IVORY_MEM_DATA_READ, false);
                        return -1;
                    }
                    *out_cell = word;
                    *out_next_slot = (off < 0xFFU) ? &mc->host_page[off + 1U] : NULL;
                    *out_page_tt = mc->transport_trap;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static inline IvoryStatus lisp_resolve_cdr_from_cell(IvoryCpu *cpu, uint32_t resolved,
                                                     IvoryWord cell,
                                                     const IvoryWord *next_slot,
                                                     bool page_transport_trap,
                                                     IvoryWord *out_cdr) {
    switch ((IvoryCdrCode)cell.q.cdr_code) {
    case IVORY_CDR_NEXT:
        cpu->memory_data = cell;
        *out_cdr = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, resolved + 1U);
        return IVORY_OK;
    case IVORY_CDR_NIL:
        cpu->memory_data = cell;
        *out_cdr = make_nil();
        return IVORY_OK;
    case IVORY_CDR_NORMAL: {
        uint32_t next_vma = resolved + 1U;
        if (LISP_LIKELY(next_slot != NULL &&
                        !lisp_is_stack_cache_shadowed(cpu, next_vma, DTP_LIST))) {
            IvoryWord val = lisp_mask_word(*next_slot);
            uint32_t dtp = (uint32_t)val.q.data_type;
            if (LISP_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD &&
                            dtp != DTP_LOGIC_VARIABLE)) {
                cpu->memory_data = val;
                if (LISP_UNLIKELY(page_transport_trap &&
                                  lisp_is_oldspace_pointer(cpu, val))) {
                    return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, next_vma,
                                               (uint32_t)IVORY_MEM_DATA_READ, false);
                }
                val.q.cdr_code = IVORY_CDR_NEXT;
                *out_cdr = val;
                return IVORY_OK;
            }
        }
        IvoryWord val;
        IvoryStatus st = lisp_fast_data_read(cpu, next_vma, DTP_LIST, &val);
        if (LISP_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        *out_cdr = val;
        return IVORY_OK;
    }
    case IVORY_CDR_JUMP:
    default:
        cpu->memory_data = cell;
        return trap_error(cpu, resolved, IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);
    }
}

static IvoryStatus compute_car(IvoryCpu *cpu, uint32_t opcode, IvoryWord list_w,
                               IvoryWord *out_car) {
    uint32_t dtp = (uint32_t)list_w.q.data_type;
    if (LISP_LIKELY(dtp == DTP_LIST || dtp == DTP_LOCATIVE)) {
        IvoryWord val;
        IvoryStatus st = lisp_fast_data_read(cpu, list_w.q.pointer, (IvoryDataType)dtp, &val);
        if (LISP_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        *out_car = val;
        return IVORY_OK;
    }
    if (dtp == DTP_NIL) {
        *out_car = make_nil();
        return IVORY_OK;
    }
    if (dtp == DTP_LIST_INSTANCE) {
        return take_instr_trap1(cpu, opcode, list_w);
    }
    return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_LIST_LOCATIVE_OR_NIL);
}

static IvoryStatus compute_cdr(IvoryCpu *cpu, uint32_t opcode, IvoryWord list_w,
                               IvoryWord *out_cdr) {
    uint32_t dtp = (uint32_t)list_w.q.data_type;
    if (LISP_LIKELY(dtp == DTP_LIST)) {
        IvoryWord cell;
        uint32_t resolved = list_w.q.pointer;
        const IvoryWord *next_slot = NULL;
        bool page_tt = false;
        IvoryStatus st = ivory_fast_cdr_read(cpu, list_w.q.pointer, DTP_LIST, &cell, &resolved,
                                             &next_slot, &page_tt);
        if (LISP_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        return lisp_resolve_cdr_from_cell(cpu, resolved, cell, next_slot, page_tt, out_cdr);
    }
    if (dtp == DTP_NIL) {
        *out_cdr = make_nil();
        return IVORY_OK;
    }
    if (dtp == DTP_LOCATIVE) {
        IvoryWord val;
        IvoryStatus st = lisp_fast_data_read(cpu, list_w.q.pointer, DTP_LOCATIVE, &val);
        if (LISP_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        *out_cdr = val;
        return IVORY_OK;
    }
    if (dtp == DTP_LIST_INSTANCE) {
        return take_instr_trap1(cpu, opcode, list_w);
    }
    return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_LIST_LOCATIVE_OR_NIL);
}

static inline IvoryStatus compute_car_and_cdr(IvoryCpu *cpu, uint32_t opcode,
                                              IvoryWord list_w, IvoryWord *out_car,
                                              IvoryWord *out_cdr) {
    uint32_t dtp = (uint32_t)list_w.q.data_type;
    if (LISP_LIKELY(dtp == DTP_LIST)) {
        uint32_t vma = list_w.q.pointer;
        IvoryWord cell;
        const IvoryWord *next_slot = NULL;
        bool page_tt = false;
        IvoryStatus fast_st = IVORY_OK;
        int rc = lisp_fast_cons_peek_cell(cpu, vma, &cell, &next_slot, &page_tt, &fast_st);
        if (LISP_LIKELY(rc > 0)) {
            IvoryWord car_w = cell;
            car_w.q.cdr_code = IVORY_CDR_NEXT;
            IvoryStatus st =
                lisp_resolve_cdr_from_cell(cpu, vma, cell, next_slot, page_tt, out_cdr);
            if (LISP_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            *out_car = car_w;
            return IVORY_OK;
        }
        if (rc < 0) {
            return fast_st;
        }
    } else if (dtp == DTP_NIL) {
        *out_car = make_nil();
        *out_cdr = make_nil();
        return IVORY_OK;
    }

    IvoryStatus st = compute_car(cpu, opcode, list_w, out_car);
    if (st != IVORY_OK) {
        return st;
    }
    return compute_cdr(cpu, opcode, list_w, out_cdr);
}

/* ========================================================================== *
 * Array Element Packing / Unpacking Helpers                                  *
 * ========================================================================== */

static IvoryStatus array_read_element(IvoryCpu *cpu, uint32_t base_vma, IvoryDataType base_dtp,
                                      uint32_t elt_type, uint32_t packing,
                                      uint32_t eff_index, IvoryWord *out_val) {
    if (packing > 5U) {
        return trap_error(cpu, base_vma, IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR);
    }

    uint32_t word_vma = base_vma + (eff_index >> packing);
    IvoryWord raw;
    IvoryStatus st = ivory_fast_data_read(cpu, word_vma, base_dtp, &raw);
    if (st != IVORY_OK) {
        return st;
    }

    if (elt_type == IVORY_ARRAY_ELT_OBJECT && packing == 0U) {
        raw.q.cdr_code = IVORY_CDR_NEXT;
        *out_val = raw;
        return IVORY_OK;
    }

    if (packing > 0U && raw.q.data_type != DTP_FIXNUM) {
        return trap_error(cpu, word_vma, IVORY_REV4_USTATE_BYTE_ARRAY_WORD_TYPE_CHECK);
    }

    uint32_t bits_per_elt = 32U >> packing;
    uint32_t sub_idx = eff_index & ((1U << packing) - 1U);
    uint32_t shift = sub_idx * bits_per_elt;
    uint32_t mask = (bits_per_elt == 32U) ? UINT32_MAX : ((UINT32_C(1) << bits_per_elt) - 1U);
    uint32_t field = (raw.q.pointer >> shift) & mask;

    switch (elt_type) {
    case IVORY_ARRAY_ELT_FIXNUM:
        *out_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, field);
        return IVORY_OK;
    case IVORY_ARRAY_ELT_CHARACTER:
        *out_val = ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, field);
        return IVORY_OK;
    case IVORY_ARRAY_ELT_BOOLEAN:
        *out_val = (field != 0U) ? make_t() : make_nil();
        return IVORY_OK;
    default:
        return trap_error(cpu, word_vma, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }
}

static IvoryStatus array_write_element(IvoryCpu *cpu, uint32_t base_vma, IvoryDataType base_dtp,
                                       uint32_t elt_type, uint32_t packing,
                                       uint32_t eff_index, IvoryWord val) {
    if (packing > 5U) {
        return trap_error(cpu, base_vma, IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR);
    }

    uint32_t word_vma = base_vma + (eff_index >> packing);

    if (elt_type == IVORY_ARRAY_ELT_OBJECT && packing == 0U) {
        return ivory_mem_cycle_write(cpu, word_vma, base_dtp,
                                     IVORY_MEM_DATA_WRITE, val, NULL);
    }

    uint32_t bits_per_elt = 32U >> packing;
    uint32_t sub_idx = eff_index & ((1U << packing) - 1U);
    uint32_t shift = sub_idx * bits_per_elt;
    uint32_t mask = (bits_per_elt == 32U) ? UINT32_MAX : ((UINT32_C(1) << bits_per_elt) - 1U);
    uint32_t payload = 0U;

    switch (elt_type) {
    case IVORY_ARRAY_ELT_FIXNUM:
        if (val.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, word_vma, IVORY_REV4_USTATE_FIXNUM_ARRAY_ASET_TYPE_ERROR);
        }
        payload = val.q.pointer & mask;
        break;
    case IVORY_ARRAY_ELT_CHARACTER:
        if (val.q.data_type != DTP_CHARACTER) {
            return trap_error(cpu, word_vma, IVORY_REV4_USTATE_CHAR_ARRAY_ASET_TYPE_ERROR);
        }
        if ((val.q.pointer & ~mask) != 0U) {
            return trap_error(cpu, word_vma,
                              (packing == 1U) ? IVORY_REV4_USTATE_NON_16_BIT_CHARACTER
                                              : IVORY_REV4_USTATE_NON_8_BIT_CHARACTER);
        }
        payload = val.q.pointer & mask;
        break;
    case IVORY_ARRAY_ELT_BOOLEAN:
        payload = (val.q.data_type != DTP_NIL) ? 1U : 0U;
        break;
    default:
        return trap_error(cpu, word_vma, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }

    if (packing == 0U) {
        IvoryWord w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, payload);
        return ivory_mem_cycle_write(cpu, word_vma, base_dtp,
                                     IVORY_MEM_DATA_WRITE, w, NULL);
    }

    IvoryWord word;
    IvoryStatus st = ivory_fast_data_read(cpu, word_vma, base_dtp, &word);
    if (st != IVORY_OK) {
        return st;
    }
    uint32_t shifted_mask = mask << shift;
    word.q.pointer = (word.q.pointer & ~shifted_mask) | ((payload << shift) & shifted_mask);
    return ivory_mem_cycle_write(cpu, word_vma, base_dtp,
                                 IVORY_MEM_DATA_WRITE, word, NULL);
}

static IvoryStatus read_short_array_header(IvoryCpu *cpu, uint32_t opcode, IvoryWord array_w,
                                           IvoryWord *out_hdr, uint32_t *out_hdr_vma,
                                           bool *out_trapped, uint32_t n_trap_args,
                                           IvoryWord trap_arg0, IvoryWord trap_arg1,
                                           IvoryWord trap_arg2) {
    *out_trapped = false;
    uint32_t dtp = (uint32_t)array_w.q.data_type;
    if (dtp == DTP_ARRAY_INSTANCE || dtp == DTP_STRING_INSTANCE) {
        *out_trapped = true;
        if (n_trap_args == 1U) {
            return take_instr_trap1(cpu, opcode, trap_arg0);
        }
        if (n_trap_args == 2U) {
            return take_instr_trap2(cpu, opcode, trap_arg0, trap_arg1);
        }
        return take_instr_trap3(cpu, opcode, trap_arg0, trap_arg1, trap_arg2);
    }
    if (dtp != DTP_ARRAY && dtp != DTP_STRING) {
        *out_trapped = true;
        uint32_t ustate = IVORY_REV4_USTATE_WTA_ARG1_ARRAY;
        switch (opcode) {
        case OP_AREF_1:
        case OP_ALOC_1:
            ustate = IVORY_REV4_USTATE_ARRAY_ACCESS_BIN;
            break;
        case OP_ASET_1:
            ustate = IVORY_REV4_USTATE_ARRAY_ACCESS_TERN;
            break;
        case OP_ARRAY_LEADER:
        case OP_ALOC_LEADER:
            ustate = IVORY_REV4_USTATE_WTA_BIN_ARRAY_FIXNUM;
            break;
        case OP_STORE_ARRAY_LEADER:
            ustate = IVORY_REV4_USTATE_WTA_TERN_ARRAY_FIXNUM;
            break;
        default:
            break;
        }
        return trap_error(cpu, cpu->pc.q.pointer, ustate);
    }

    uint32_t resolved = array_w.q.pointer;
    IvoryWord hdr;
    IvoryStatus st = ivory_mem_cycle_read(cpu, array_w.q.pointer, (IvoryDataType)dtp,
                                          IVORY_MEM_HEADER_READ, &hdr, &resolved);
    if (st != IVORY_OK) {
        *out_trapped = true;
        return st;
    }
    if (hdr.q.data_type != DTP_HEADER_I ||
        hdr.array_header.header_type != IVORY_HEADER_I_ARRAY) {
        *out_trapped = true;
        return trap_error(cpu, resolved, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }
    *out_hdr = hdr;
    *out_hdr_vma = resolved;
    return IVORY_OK;
}

static void build_short_array_register(IvoryWord hdr, uint32_t hdr_vma, uint32_t cur_evt,
                                       IvoryWord *out_ctrl, IvoryWord *out_base,
                                       IvoryWord *out_len) {
    uint32_t ctrl_bits = (hdr.q.pointer & UINT32_C(0xF8000000)) | (cur_evt & UINT32_C(0x003FFFFF));
    *out_ctrl = make_fixnum((int32_t)ctrl_bits);
    *out_base = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, hdr_vma + 1U);
    *out_len = make_fixnum((int32_t)hdr.array_header.short_length);
}

static IvoryStatus refresh_short_array_register(IvoryCpu *cpu, uint32_t ea, uint32_t cur_evt,
                                                IvoryWord *io_ctrl, IvoryWord *io_base,
                                                IvoryWord *io_len, bool *out_refreshed) {
    *out_refreshed = false;

    IvoryWord array_w;
    IvoryStatus st = ivory_cpu_read_stack(cpu, ea - 1U, &array_w);
    if (st != IVORY_OK) {
        return st;
    }

    uint32_t dtp = (uint32_t)array_w.q.data_type;
    if (dtp == DTP_ARRAY_INSTANCE || dtp == DTP_STRING_INSTANCE ||
        dtp == DTP_SPARE_POINTER_1 || dtp == DTP_SPARE_POINTER_2) {
        /* Instruction exception handled by caller (long/instance/spare arrays) */
        return IVORY_OK;
    }
    if (dtp != DTP_ARRAY && dtp != DTP_STRING) {
        return trap_error(cpu, ea, IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR);
    }

    uint32_t hdr_vma = array_w.q.pointer;
    IvoryWord hdr;
    st = ivory_mem_cycle_read(cpu, array_w.q.pointer, (IvoryDataType)dtp,
                              IVORY_MEM_HEADER_READ, &hdr, &hdr_vma);
    if (st != IVORY_OK) {
        return st;
    }

    if (hdr.q.data_type != DTP_HEADER_I ||
        hdr.array_header.header_type != IVORY_HEADER_I_ARRAY) {
        return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }
    if (hdr.array_header.long_prefix_bit != 0U) {
        return IVORY_OK;
    }

    IvoryWord new_ctrl, new_base, new_len;
    build_short_array_register(hdr, hdr_vma, cur_evt, &new_ctrl, &new_base, &new_len);

    st = ivory_cpu_write_stack(cpu, ea, new_ctrl);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_write_stack(cpu, ea + 1U, new_base);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_write_stack(cpu, ea + 2U, new_len);
    if (st != IVORY_OK) {
        return st;
    }

    *io_ctrl = new_ctrl;
    *io_base = new_base;
    *io_len = new_len;
    *out_refreshed = true;
    return IVORY_OK;
}

/* ========================================================================== *
 * Instance Variable & Dispatch Helpers                                       *
 * ========================================================================== */

static IvoryStatus resolve_self_slot_mapped(IvoryCpu *cpu, uint32_t opcode,
                                            IvoryWord idx_w, bool has_val, IvoryWord val,
                                            uint32_t *out_slot_vma, bool *out_handled) {
    *out_handled = false;
    if (idx_w.q.data_type != DTP_FIXNUM) {
        *out_handled = true;
        return trap_error(cpu, cpu->pc.q.pointer,
                          has_val ? IVORY_REV4_USTATE_WTA_ARG2_FIXNUM
                                  : IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
    }

    IvoryWord mt, self;
    IvoryStatus st = ivory_cpu_read_stack(cpu, cpu->fp.q.pointer + 2U, &mt);
    if (st != IVORY_OK) {
        *out_handled = true;
        return st;
    }
    st = ivory_cpu_read_stack(cpu, cpu->fp.q.pointer + 3U, &self);
    if (st != IVORY_OK) {
        *out_handled = true;
        return st;
    }

    if (mt.q.data_type != DTP_ARRAY) {
        *out_handled = true;
        return trap_error(cpu, cpu->pc.q.pointer,
                          IVORY_REV4_USTATE_SELF_MAPPING_TABLE_TYPE_ERROR);
    }
    if (!is_instance_dtp((uint32_t)self.q.data_type)) {
        *out_handled = true;
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_SELF_TYPE_ERROR);
    }

    uint32_t mt_hdr_vma = mt.q.pointer;
    IvoryWord mt_hdr;
    st = ivory_mem_cycle_read(cpu, mt.q.pointer, DTP_ARRAY, IVORY_MEM_HEADER_READ,
                              &mt_hdr, &mt_hdr_vma);
    if (st != IVORY_OK) {
        *out_handled = true;
        return st;
    }
    if (idx_w.q.pointer >= mt_hdr.array_header.short_length) {
        *out_handled = true;
        return trap_error(cpu, mt_hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
    }

    IvoryWord entry;
    st = ivory_fast_data_read(cpu, mt_hdr_vma + 1U + idx_w.q.pointer, DTP_ARRAY, &entry);
    if (st != IVORY_OK) {
        *out_handled = true;
        return st;
    }
    if (entry.q.data_type != DTP_FIXNUM) {
        *out_handled = true;
        if (has_val) {
            /* Per debugger/itrap.lisp:1340-1342, MOVEM-INSTANCE-VARIABLE pops VAL
             * before taking the instruction exception so (VALUES VAL) restores it
             * without leaking a stack word. */
            if (opcode == OP_MOVEM_INSTANCE_VARIABLE) {
                IvoryWord popped_val;
                st = ivory_cpu_pop(cpu, &popped_val);
                if (st != IVORY_OK) {
                    return st;
                }
                val = popped_val;
            }
            return take_instr_trap2(cpu, opcode, val, idx_w);
        }
        return take_instr_trap1(cpu, opcode, idx_w);
    }

    uint32_t inst_base = self.q.pointer;
    if (self.q.cdr_code == IVORY_CDR_NEXT) {
        IvoryWord inst_hdr;
        st = ivory_mem_cycle_read(cpu, self.q.pointer, (IvoryDataType)self.q.data_type,
                                  IVORY_MEM_STRUCTURE_OFFSET, &inst_hdr, &inst_base);
        if (st != IVORY_OK) {
            *out_handled = true;
            return st;
        }
        if (inst_base == self.q.pointer) {
            self.q.cdr_code = IVORY_CDR_NIL;
            st = ivory_cpu_write_stack(cpu, cpu->fp.q.pointer + 3U, self);
            if (st != IVORY_OK) {
                *out_handled = true;
                return st;
            }
        }
    }

    *out_slot_vma = inst_base + entry.q.pointer;
    return IVORY_OK;
}

static IvoryStatus resolve_self_slot_ordered(IvoryCpu *cpu, IvoryWord offset_w, bool has_val,
                                             uint32_t *out_slot_vma) {
    if (offset_w.q.data_type != DTP_FIXNUM) {
        return trap_error(cpu, cpu->pc.q.pointer,
                          has_val ? IVORY_REV4_USTATE_WTA_ARG2_FIXNUM
                                  : IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
    }
    if (offset_w.q.pointer == 0U) {
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
    }
    IvoryWord self;
    IvoryStatus st = ivory_cpu_read_stack(cpu, cpu->fp.q.pointer + 3U, &self);
    if (st != IVORY_OK) {
        return st;
    }
    if (!is_instance_dtp((uint32_t)self.q.data_type)) {
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_SELF_TYPE_ERROR);
    }

    uint32_t inst_base = self.q.pointer;
    if (self.q.cdr_code == IVORY_CDR_NEXT) {
        IvoryWord inst_hdr;
        st = ivory_mem_cycle_read(cpu, self.q.pointer, (IvoryDataType)self.q.data_type,
                                  IVORY_MEM_STRUCTURE_OFFSET, &inst_hdr, &inst_base);
        if (st != IVORY_OK) {
            return st;
        }
        if (inst_base == self.q.pointer) {
            self.q.cdr_code = IVORY_CDR_NIL;
            st = ivory_cpu_write_stack(cpu, cpu->fp.q.pointer + 3U, self);
            if (st != IVORY_OK) {
                return st;
            }
        }
    }

    *out_slot_vma = inst_base + offset_w.q.pointer;
    return IVORY_OK;
}

static IvoryStatus resolve_arbitrary_instance_slot(IvoryCpu *cpu, IvoryWord inst_w,
                                                 IvoryWord offset_w, bool is_three_arg,
                                                 uint32_t *out_slot_vma) {
    if (!is_instance_dtp((uint32_t)inst_w.q.data_type) || offset_w.q.data_type != DTP_FIXNUM) {
        return trap_error(cpu, cpu->pc.q.pointer,
                          is_three_arg ? IVORY_REV4_USTATE_WTA_TERN_INSTANCE_FIXNUM
                                       : IVORY_REV4_USTATE_WTA_BIN_INSTANCE_FIXNUM);
    }
    uint32_t inst_base = inst_w.q.pointer;
    IvoryWord inst_hdr;
    IvoryStatus st = ivory_mem_cycle_read(cpu, inst_w.q.pointer,
                                          (IvoryDataType)inst_w.q.data_type,
                                          IVORY_MEM_HEADER_READ, &inst_hdr, &inst_base);
    if (st != IVORY_OK) {
        return st;
    }
    if (inst_hdr.q.data_type != DTP_HEADER_P ||
        inst_hdr.q.cdr_code != IVORY_HEADER_P_INSTANCE) {
        return trap_error(cpu, inst_base, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }

    /* Instance header points to %FLAVOR-HASH-MASK; %FLAVOR-INSTANCE-SIZE is at -1 */
    IvoryWord size_w;
    st = ivory_fast_data_read(cpu, inst_hdr.q.pointer - 1U, DTP_LOCATIVE, &size_w);
    if (st != IVORY_OK) {
        return st;
    }
    if (size_w.q.data_type != DTP_FIXNUM) {
        return trap_error(cpu, inst_hdr.q.pointer - 1U, IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    }
    if (offset_w.q.pointer >= size_w.q.pointer) {
        return trap_error(cpu, inst_base, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
    }

    *out_slot_vma = inst_base + offset_w.q.pointer;
    return IVORY_OK;
}

/* ========================================================================== *
 * Generic Function & Message Dispatch Helpers                                *
 * ========================================================================== */

static IvoryStatus exec_generic_or_message_dispatch(IvoryCpu *cpu, bool is_message) {
    if (cpu->cr.bits.argument_size < 4U) {
        if (cpu->cr.bits.apply != 0U) {
            uint32_t to_pull = 4U - cpu->cr.bits.argument_size;
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_PULL_APPLY_ARGS,
                                       0U, to_pull, false);
        }
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS);
    }

    uint32_t fp = cpu->fp.q.pointer;
    IvoryWord w2, w3;
    IvoryStatus st = ivory_cpu_read_stack(cpu, fp + 2U, &w2);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_read_stack(cpu, fp + 3U, &w3);
    if (st != IVORY_OK) {
        return st;
    }

    IvoryWord key = is_message ? w3 : w2;
    IvoryWord instance = is_message ? w2 : w3;
    bool inst_forwarded = false;
    uint32_t flavor_hash_mask_vma = 0U;

    if (is_instance_dtp((uint32_t)instance.q.data_type)) {
        uint32_t inst_base = instance.q.pointer;
        IvoryWord inst_hdr;
        st = ivory_mem_cycle_read(cpu, instance.q.pointer,
                                  (IvoryDataType)instance.q.data_type,
                                  IVORY_MEM_HEADER_READ, &inst_hdr, &inst_base);
        if (st != IVORY_OK) {
            return st;
        }
        if (inst_base != instance.q.pointer) {
            instance.q.pointer = inst_base;
            inst_forwarded = true;
        }
        flavor_hash_mask_vma = inst_hdr.q.pointer;
    } else {
        uint32_t tbl_vma = IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_GENERIC_DISPATCH_TBL +
                           (uint32_t)instance.q.data_type;
        IvoryWord tbl_entry;
        st = ivory_fast_data_read(cpu, tbl_vma, DTP_LOCATIVE, &tbl_entry);
        if (st != IVORY_OK) {
            return st;
        }
        if (tbl_entry.q.data_type == DTP_NULL || tbl_entry.q.data_type == DTP_NIL) {
            return trap_error(cpu, tbl_vma,
                              IVORY_REV4_USTATE_INSTANCE_FLAVOR_TABLE_NOT_LOCATIVE);
        }
        flavor_hash_mask_vma = tbl_entry.q.pointer;
    }

    IvoryWord hash_mask_w, hash_addr_w;
    st = ivory_fast_data_read(cpu, flavor_hash_mask_vma, DTP_LOCATIVE, &hash_mask_w);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_fast_data_read(cpu, flavor_hash_mask_vma + 1U, DTP_LOCATIVE, &hash_addr_w);
    if (st != IVORY_OK) {
        return st;
    }

    uint32_t probe = (key.q.pointer & hash_mask_w.q.pointer) * 3U;
    uint32_t entry_vma = hash_addr_w.q.pointer + probe;
    IvoryWord entry_key, entry_method, entry_param;

    for (uint32_t iter = 0U; iter < IVORY_MAX_LIST_WALK; iter++) {
        st = ivory_fast_data_read(cpu, entry_vma, DTP_LOCATIVE, &entry_key);
        if (st != IVORY_OK) {
            return st;
        }
        if (words_eq(entry_key, key) || entry_key.q.data_type == DTP_NIL) {
            break;
        }
        entry_vma += 3U;
    }

    st = ivory_fast_data_read(cpu, entry_vma + 1U, DTP_LOCATIVE, &entry_method);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_fast_data_read(cpu, entry_vma + 2U, DTP_LOCATIVE, &entry_param);
    if (st != IVORY_OK) {
        return st;
    }

    if (entry_method.q.data_type != DTP_EVEN_PC && entry_method.q.data_type != DTP_ODD_PC) {
        return trap_error(cpu, entry_vma + 1U, IVORY_REV4_USTATE_GENERIC_SEARCH_ENTRY_NOT_PC);
    }

    /* All reads and validation succeeded — commit stack updates and PC atomically */
    if (entry_param.q.data_type != DTP_NIL) {
        st = ivory_cpu_write_stack(cpu, fp + 2U, entry_param);
        if (st != IVORY_OK) {
            return st;
        }
    } else if (is_message) {
        st = ivory_cpu_write_stack(cpu, fp + 2U, key);
        if (st != IVORY_OK) {
            return st;
        }
    }

    if (is_message || inst_forwarded) {
        st = ivory_cpu_write_stack(cpu, fp + 3U, instance);
        if (st != IVORY_OK) {
            return st;
        }
    }

    entry_method.q.cdr_code = IVORY_CDR_NEXT;
    cpu->pc = entry_method;
    return IVORY_OK;
}

/* ========================================================================== *
 * Main Lisp ISA Dispatcher                                                   *
 * ========================================================================== */

IvoryStatus ivory_isa_exec_lisp(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    if (cpu == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t opcode = instr.stack_op.opcode;
    IvoryStatus st;

    switch (opcode) {
    /* List Operations */
    case OP_CAR: {
        IvoryWord arg, res;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        st = compute_car(cpu, opcode, arg, &res);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, res);
    }

    case OP_CDR: {
        IvoryWord arg, res;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        st = compute_cdr(cpu, opcode, arg, &res);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, res);
    }

    case OP_ENDP: {
        IvoryWord arg;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg.q.data_type == DTP_NIL) {
            return ivory_cpu_push(cpu, make_t());
        }
        if (arg.q.data_type == DTP_LIST || arg.q.data_type == DTP_LIST_INSTANCE) {
            return ivory_cpu_push(cpu, make_nil());
        }
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_NIL);
    }

    case OP_SET_TO_CAR: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord orig, car_w;
        st = ivory_cpu_read_stack(cpu, ea, &orig);
        if (st != IVORY_OK) {
            return st;
        }
        if (orig.q.data_type == DTP_LIST_INSTANCE) {
            return take_instr_trap1(cpu, opcode,
                                    ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
        }
        st = compute_car(cpu, opcode, orig, &car_w);
        if (st != IVORY_OK) {
            return st;
        }
        car_w.q.cdr_code = orig.q.cdr_code;
        return ivory_cpu_write_stack(cpu, ea, car_w);
    }

    case OP_SET_TO_CDR: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord orig, cdr_w;
        st = ivory_cpu_read_stack(cpu, ea, &orig);
        if (st != IVORY_OK) {
            return st;
        }
        if (orig.q.data_type == DTP_LIST_INSTANCE) {
            return take_instr_trap1(cpu, opcode,
                                    ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
        }
        st = compute_cdr(cpu, opcode, orig, &cdr_w);
        if (st != IVORY_OK) {
            return st;
        }
        cdr_w.q.cdr_code = orig.q.cdr_code;
        return ivory_cpu_write_stack(cpu, ea, cdr_w);
    }

    case OP_SET_TO_CDR_PUSH_CAR: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord orig, car_w, cdr_w;
        st = ivory_cpu_read_stack(cpu, ea, &orig);
        if (st != IVORY_OK) {
            return st;
        }
        if (orig.q.data_type == DTP_LIST_INSTANCE) {
            return take_instr_trap1(cpu, opcode,
                                    ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
        }
        st = compute_car_and_cdr(cpu, opcode, orig, &car_w, &cdr_w);
        if (st != IVORY_OK) {
            return st;
        }
        cdr_w.q.cdr_code = orig.q.cdr_code;
        st = ivory_cpu_write_stack(cpu, ea, cdr_w);
        if (st != IVORY_OK) {
            return st;
        }
        car_w.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, car_w);
    }

    case OP_RPLACA: {
        IvoryWord new_car, list_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &new_car);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &list_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t dtp = (uint32_t)list_w.q.data_type;
        if (dtp == DTP_LIST_INSTANCE) {
            return take_instr_trap2(cpu, opcode, list_w, new_car);
        }
        if (dtp != DTP_LIST && dtp != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_CONS_OR_LOCATIVE);
        }
        return ivory_mem_cycle_write(cpu, list_w.q.pointer, (IvoryDataType)dtp,
                                     IVORY_MEM_DATA_WRITE, new_car, NULL);
    }

    case OP_RPLACD: {
        IvoryWord new_cdr, list_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &new_cdr);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &list_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t dtp = (uint32_t)list_w.q.data_type;
        if (dtp == DTP_LIST_INSTANCE) {
            return take_instr_trap2(cpu, opcode, list_w, new_cdr);
        }
        if (dtp == DTP_LOCATIVE) {
            return ivory_mem_cycle_write(cpu, list_w.q.pointer, DTP_LOCATIVE,
                                         IVORY_MEM_DATA_WRITE, new_cdr, NULL);
        }
        if (dtp != DTP_LIST) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_CONS_OR_LOCATIVE);
        }
        IvoryWord cell;
        uint32_t resolved = list_w.q.pointer;
        st = ivory_fast_cdr_read(cpu, list_w.q.pointer, DTP_LIST, &cell, &resolved, NULL, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        if (cell.q.cdr_code == IVORY_CDR_NORMAL) {
            return ivory_mem_cycle_write(cpu, resolved + 1U, DTP_LIST,
                                         IVORY_MEM_DATA_WRITE, new_cdr, NULL);
        }
        if (cell.q.cdr_code == IVORY_CDR_NEXT || cell.q.cdr_code == IVORY_CDR_NIL) {
            return take_instr_trap2(cpu, opcode, list_w, new_cdr);
        }
        return trap_error(cpu, resolved, IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY);
    }

    case OP_MEMBER: {
        IvoryWord list_w, item_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &list_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &item_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (is_extended_number_dtp((uint32_t)item_w.q.data_type)) {
            return take_instr_trap2(cpu, opcode, item_w, list_w);
        }
        IvoryWord cur = list_w;
        for (uint32_t step = 0U; step < IVORY_MAX_LIST_WALK; step++) {
            if (cur.q.data_type == DTP_NIL) {
                return ivory_cpu_push(cpu, make_nil());
            }
            if (LISP_UNLIKELY(cur.q.data_type != DTP_LIST)) {
                if (cur.q.data_type == DTP_LIST_INSTANCE) {
                    return take_instr_trap2(cpu, opcode, item_w, list_w);
                }
                return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
            }
            uint32_t cur_vma = cur.q.pointer;
            IvoryWord cell;
            const IvoryWord *next_slot = NULL;
            bool page_tt = false;
            IvoryStatus fast_st = IVORY_OK;
            int rc = lisp_fast_cons_peek_cell(cpu, cur_vma, &cell, &next_slot, &page_tt, &fast_st);
            if (LISP_LIKELY(rc > 0)) {
                if (words_eq(cell, item_w)) {
                    cur.q.cdr_code = IVORY_CDR_NEXT;
                    return ivory_cpu_push(cpu, cur);
                }
                st = lisp_resolve_cdr_from_cell(cpu, cur_vma, cell, next_slot, page_tt, &cur);
                if (LISP_UNLIKELY(st != IVORY_OK)) {
                    return st;
                }
                continue;
            }
            if (rc < 0) {
                return fast_st;
            }
            IvoryWord elem;
            st = compute_car(cpu, opcode, cur, &elem);
            if (st != IVORY_OK) {
                return st;
            }
            if (words_eq(elem, item_w)) {
                cur.q.cdr_code = IVORY_CDR_NEXT;
                return ivory_cpu_push(cpu, cur);
            }
            st = compute_cdr(cpu, opcode, cur, &cur);
            if (st != IVORY_OK) {
                return st;
            }
        }
        return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
    }

    case OP_ASSOC: {
        IvoryWord alist_w, key_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &alist_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &key_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (is_extended_number_dtp((uint32_t)key_w.q.data_type)) {
            return take_instr_trap2(cpu, opcode, key_w, alist_w);
        }
        IvoryWord cur = alist_w;
        for (uint32_t step = 0U; step < IVORY_MAX_LIST_WALK; step++) {
            if (cur.q.data_type == DTP_NIL) {
                return ivory_cpu_push(cpu, make_nil());
            }
            if (LISP_UNLIKELY(cur.q.data_type != DTP_LIST)) {
                if (cur.q.data_type == DTP_LIST_INSTANCE) {
                    return take_instr_trap2(cpu, opcode, key_w, alist_w);
                }
                return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
            }
            uint32_t cur_vma = cur.q.pointer;
            IvoryWord cell;
            const IvoryWord *next_slot = NULL;
            bool page_tt = false;
            IvoryStatus fast_st = IVORY_OK;
            int rc = lisp_fast_cons_peek_cell(cpu, cur_vma, &cell, &next_slot, &page_tt, &fast_st);
            if (LISP_LIKELY(rc > 0)) {
                IvoryWord entry = cell;
                entry.q.cdr_code = IVORY_CDR_NEXT;
                if (entry.q.data_type == DTP_LIST) {
                    IvoryWord entry_key;
                    st = lisp_fast_data_read(cpu, entry.q.pointer, DTP_LIST, &entry_key);
                    if (LISP_UNLIKELY(st != IVORY_OK)) {
                        return st;
                    }
                    if (words_eq(entry_key, key_w)) {
                        return ivory_cpu_push(cpu, entry);
                    }
                } else if (entry.q.data_type == DTP_LIST_INSTANCE) {
                    return take_instr_trap2(cpu, opcode, key_w, alist_w);
                } else if (entry.q.data_type != DTP_NIL) {
                    return trap_error(cpu, cur_vma,
                                      IVORY_REV4_USTATE_ASSOC_LIST_ELEMENT_NOT_LIST);
                }
                st = lisp_resolve_cdr_from_cell(cpu, cur_vma, cell, next_slot, page_tt, &cur);
                if (LISP_UNLIKELY(st != IVORY_OK)) {
                    return st;
                }
                continue;
            }
            if (rc < 0) {
                return fast_st;
            }
            IvoryWord entry;
            st = compute_car(cpu, opcode, cur, &entry);
            if (st != IVORY_OK) {
                return st;
            }
            if (entry.q.data_type == DTP_LIST) {
                IvoryWord entry_key;
                st = compute_car(cpu, opcode, entry, &entry_key);
                if (st != IVORY_OK) {
                    return st;
                }
                if (words_eq(entry_key, key_w)) {
                    entry.q.cdr_code = IVORY_CDR_NEXT;
                    return ivory_cpu_push(cpu, entry);
                }
            } else if (entry.q.data_type == DTP_LIST_INSTANCE) {
                return take_instr_trap2(cpu, opcode, key_w, alist_w);
            } else if (entry.q.data_type != DTP_NIL) {
                return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_ASSOC_LIST_ELEMENT_NOT_LIST);
            }
            st = compute_cdr(cpu, opcode, cur, &cur);
            if (st != IVORY_OK) {
                return st;
            }
        }
        return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
    }

    case OP_RGETF: {
        IvoryWord plist_w, ind_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &plist_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &ind_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (is_extended_number_dtp((uint32_t)ind_w.q.data_type)) {
            return take_instr_trap2(cpu, opcode, ind_w, plist_w);
        }
        IvoryWord cur = plist_w;
        for (uint32_t step = 0U; step < IVORY_MAX_LIST_WALK; step++) {
            if (cur.q.data_type == DTP_NIL) {
                st = ivory_cpu_push(cpu, make_nil());
                if (st != IVORY_OK) {
                    return st;
                }
                return ivory_cpu_push(cpu, make_nil());
            }
            if (LISP_UNLIKELY(cur.q.data_type != DTP_LIST)) {
                if (cur.q.data_type == DTP_LIST_INSTANCE) {
                    return take_instr_trap2(cpu, opcode, ind_w, plist_w);
                }
                return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
            }
            IvoryWord car_ind, tail;
            st = compute_car_and_cdr(cpu, opcode, cur, &car_ind, &tail);
            if (LISP_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            if (words_eq(car_ind, ind_w)) {
                if (tail.q.data_type == DTP_LIST_INSTANCE || tail.q.data_type == DTP_NIL) {
                    return take_instr_trap2(cpu, opcode, ind_w, plist_w);
                }
                if (tail.q.data_type != DTP_LIST) {
                    return trap_error(cpu, tail.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
                }
                IvoryWord prop_val;
                st = compute_car(cpu, opcode, tail, &prop_val);
                if (st != IVORY_OK) {
                    return st;
                }
                tail.q.cdr_code = IVORY_CDR_NEXT;
                st = ivory_cpu_push(cpu, prop_val);
                if (st != IVORY_OK) {
                    return st;
                }
                return ivory_cpu_push(cpu, tail);
            }
            if (tail.q.data_type == DTP_NIL) {
                st = ivory_cpu_push(cpu, make_nil());
                if (st != IVORY_OK) {
                    return st;
                }
                return ivory_cpu_push(cpu, make_nil());
            }
            if (LISP_UNLIKELY(tail.q.data_type != DTP_LIST)) {
                if (tail.q.data_type == DTP_LIST_INSTANCE) {
                    return take_instr_trap2(cpu, opcode, ind_w, plist_w);
                }
                return trap_error(cpu, tail.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
            }
            st = compute_cdr(cpu, opcode, tail, &cur);
            if (LISP_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
        }
        return trap_error(cpu, cur.q.pointer, IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST);
    }

    case OP_ALLOCATE_LIST_BLOCK:
    case OP_ALLOCATE_STRUCTURE_BLOCK: {
        IvoryWord size_w, area_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &size_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &area_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t base_reg = (opcode == OP_ALLOCATE_LIST_BLOCK)
                                ? IVORY_REG_LIST_CACHE_AREA
                                : IVORY_REG_STRUCTURE_CACHE_AREA;
        uint32_t area_idx = base_reg - 01000U;
        uint32_t addr_idx = area_idx + 1U;
        uint32_t len_idx = area_idx + 2U;

        IvoryWord cache_area = cpu->scratchpad[area_idx];
        IvoryWord cache_addr = cpu->scratchpad[addr_idx];
        IvoryWord cache_len = cpu->scratchpad[len_idx];

        if (!words_eq(area_w, cache_area) ||
            size_w.q.data_type != DTP_FIXNUM || size_w.fixnum.value < 0 ||
            cache_len.q.data_type != DTP_FIXNUM ||
            size_w.q.pointer > cache_len.q.pointer) {
            return take_instr_trap2(cpu, opcode, area_w, size_w);
        }

        cpu->scratchpad[len_idx].q.pointer = cache_len.q.pointer - size_w.q.pointer;
        IvoryWord allocated = cache_addr;
        allocated.q.cdr_code = IVORY_CDR_NEXT;
        /* I-Machine Spec Table 11: BAR0..BAR3 carry hardware type loc/pa.
         * Coerce BAR1 to DTP_LOCATIVE so Ephemeral GC relocates it across
         * preemption even when STRUCTURE/LIST-CACHE-ADDRESS holds DTP_FIXNUM. */
        cpu->bar[1] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE,
                                      (uint32_t)cache_addr.q.pointer);
        if (cpu->cr.bits.trap_mode < IVORY_TRAP_MODE_EXTRA_STACK) {
            cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EXTRA_STACK;
        }
        cpu->scratchpad[addr_idx].q.pointer = cache_addr.q.pointer + size_w.q.pointer;
        return ivory_cpu_push(cpu, allocated);
    }

    /* Arrays & Leaders */
    case OP_AREF_1: {
        IvoryWord index_w, array_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     2U, array_w, index_w, make_nil());
        if (trapped) {
            return st;
        }
        if (hdr.array_header.long_prefix_bit != 0U) {
            return take_instr_trap2(cpu, opcode, array_w, index_w);
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_ARRAY_ACCESS_BIN);
        }
        if (index_w.q.pointer >= hdr.array_header.short_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        IvoryWord elt;
        st = array_read_element(cpu, hdr_vma + 1U, (IvoryDataType)array_w.q.data_type,
                                (uint32_t)hdr.array_header.element_type,
                                (uint32_t)hdr.array_header.byte_packing,
                                index_w.q.pointer, &elt);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, elt);
    }

    case OP_ASET_1: {
        IvoryWord index_w, array_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     3U, val_w, array_w, index_w);
        if (trapped) {
            return st;
        }
        if (hdr.array_header.long_prefix_bit != 0U) {
            return take_instr_trap3(cpu, opcode, val_w, array_w, index_w);
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_ARRAY_ACCESS_TERN);
        }
        if (index_w.q.pointer >= hdr.array_header.short_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        return array_write_element(cpu, hdr_vma + 1U, (IvoryDataType)array_w.q.data_type,
                                   (uint32_t)hdr.array_header.element_type,
                                   (uint32_t)hdr.array_header.byte_packing,
                                   index_w.q.pointer, val_w);
    }

    case OP_ALOC_1: {
        IvoryWord index_w, array_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     2U, array_w, index_w, make_nil());
        if (trapped) {
            return st;
        }
        if (hdr.array_header.long_prefix_bit != 0U) {
            return take_instr_trap2(cpu, opcode, array_w, index_w);
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_ARRAY_ACCESS_BIN);
        }
        if (hdr.array_header.element_type != IVORY_ARRAY_ELT_OBJECT ||
            hdr.array_header.byte_packing != 0U) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_ALOC_NON_OBJECT_ARRAY);
        }
        if (index_w.q.pointer >= hdr.array_header.short_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        return ivory_cpu_push(
            cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, hdr_vma + 1U + index_w.q.pointer));
    }

    case OP_SETUP_1D_ARRAY:
    case OP_SETUP_FORCE_1D_ARRAY: {
        IvoryWord array_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     1U, array_w, make_nil(), make_nil());
        if (trapped) {
            return st;
        }
        if (hdr.array_header.long_prefix_bit != 0U) {
            return take_instr_trap1(cpu, opcode, array_w);
        }
        uint32_t evt = cpu->scratchpad[IVORY_REG_EVENT_COUNT - 01000U].q.pointer & UINT32_C(0x3FFFFF);
        IvoryWord ctrl_w, base_w, len_w;
        build_short_array_register(hdr, hdr_vma, evt, &ctrl_w, &base_w, &len_w);

        array_w.q.cdr_code = IVORY_CDR_NEXT;
        st = ivory_cpu_push(cpu, array_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_push(cpu, ctrl_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_push(cpu, base_w);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, len_w);
    }

    case OP_FAST_AREF_1: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord index_w;
        st = ivory_cpu_pop(cpu, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord ctrl, base, len;
        st = ivory_cpu_read_stack(cpu, ea, &ctrl);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_read_stack(cpu, ea + 1U, &base);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_read_stack(cpu, ea + 2U, &len);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t cur_evt = cpu->scratchpad[IVORY_REG_EVENT_COUNT - 01000U].q.pointer & UINT32_C(0x3FFFFF);
        uint32_t reg_evt = ctrl.q.pointer & UINT32_C(0x3FFFFF);
        if (ctrl.q.data_type != DTP_FIXNUM || cur_evt != reg_evt) {
            bool refreshed = false;
            st = refresh_short_array_register(cpu, ea, cur_evt, &ctrl, &base, &len, &refreshed);
            if (st != IVORY_OK) {
                return st;
            }
            if (!refreshed) {
                return take_instr_trap2(cpu, opcode, index_w,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
            }
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_ARRAY_REG_OR_INDEX);
        }
        if (len.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR);
        }
        if (index_w.q.pointer >= len.q.pointer) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        uint32_t byte_offset = (ctrl.q.pointer >> 22) & 0x1FU;
        uint32_t packing = (ctrl.q.pointer >> 27) & 0x7U;
        uint32_t elt_type = (ctrl.q.pointer >> 30) & 0x3U;
        IvoryWord elt;
        st = array_read_element(cpu, base.q.pointer, (IvoryDataType)base.q.data_type,
                                elt_type, packing, index_w.q.pointer + byte_offset, &elt);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, elt);
    }

    case OP_FAST_ASET_1: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord index_w, val_w;
        st = ivory_cpu_pop(cpu, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord ctrl, base, len;
        st = ivory_cpu_read_stack(cpu, ea, &ctrl);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_read_stack(cpu, ea + 1U, &base);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_read_stack(cpu, ea + 2U, &len);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t cur_evt = cpu->scratchpad[IVORY_REG_EVENT_COUNT - 01000U].q.pointer & UINT32_C(0x3FFFFF);
        uint32_t reg_evt = ctrl.q.pointer & UINT32_C(0x3FFFFF);
        if (ctrl.q.data_type != DTP_FIXNUM || cur_evt != reg_evt) {
            bool refreshed = false;
            st = refresh_short_array_register(cpu, ea, cur_evt, &ctrl, &base, &len, &refreshed);
            if (st != IVORY_OK) {
                return st;
            }
            if (!refreshed) {
                return take_instr_trap3(cpu, opcode, val_w, index_w,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
            }
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_ARRAY_REG_OR_INDEX);
        }
        if (len.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR);
        }
        if (index_w.q.pointer >= len.q.pointer) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        uint32_t byte_offset = (ctrl.q.pointer >> 22) & 0x1FU;
        uint32_t packing = (ctrl.q.pointer >> 27) & 0x7U;
        uint32_t elt_type = (ctrl.q.pointer >> 30) & 0x3U;
        return array_write_element(cpu, base.q.pointer, (IvoryDataType)base.q.data_type,
                                   elt_type, packing, index_w.q.pointer + byte_offset, val_w);
    }

    case OP_ARRAY_LEADER: {
        IvoryWord index_w, array_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     2U, array_w, index_w, make_nil());
        if (trapped) {
            return st;
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_WTA_BIN_ARRAY_FIXNUM);
        }
        if (index_w.q.pointer >= hdr.array_header.leader_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        IvoryWord val;
        st = ivory_fast_data_read(cpu, hdr_vma - 1U - index_w.q.pointer,
                                  (IvoryDataType)array_w.q.data_type, &val);
        if (st != IVORY_OK) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_STORE_ARRAY_LEADER: {
        IvoryWord index_w, array_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     3U, val_w, array_w, index_w);
        if (trapped) {
            return st;
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_WTA_TERN_ARRAY_FIXNUM);
        }
        if (index_w.q.pointer >= hdr.array_header.leader_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        return ivory_mem_cycle_write(cpu, hdr_vma - 1U - index_w.q.pointer,
                                     (IvoryDataType)array_w.q.data_type,
                                     IVORY_MEM_DATA_WRITE, val_w, NULL);
    }

    case OP_ALOC_LEADER: {
        IvoryWord index_w, array_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &index_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &array_w);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord hdr;
        uint32_t hdr_vma = 0U;
        bool trapped = false;
        st = read_short_array_header(cpu, opcode, array_w, &hdr, &hdr_vma, &trapped,
                                     2U, array_w, index_w, make_nil());
        if (trapped) {
            return st;
        }
        if (index_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_WTA_BIN_ARRAY_FIXNUM);
        }
        if (index_w.q.pointer >= hdr.array_header.leader_length) {
            return trap_error(cpu, hdr_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
        }
        return ivory_cpu_push(
            cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, hdr_vma - 1U - index_w.q.pointer));
    }

    /* Lexical Variables */
    case OP_PUSH_LEXICAL_VAR_0:
    case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2:
    case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4:
    case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6:
    case OP_PUSH_LEXICAL_VAR_7: {
        uint32_t slot = opcode & 7U;
        IvoryWord env_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &env_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (env_w.q.data_type != DTP_LIST && env_w.q.data_type != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_LOCATIVE);
        }
        IvoryWord val;
        st = ivory_fast_data_read(cpu, env_w.q.pointer + slot, (IvoryDataType)env_w.q.data_type,
                                  &val);
        if (st != IVORY_OK) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_POP_LEXICAL_VAR_0:
    case OP_POP_LEXICAL_VAR_1:
    case OP_POP_LEXICAL_VAR_2:
    case OP_POP_LEXICAL_VAR_3:
    case OP_POP_LEXICAL_VAR_4:
    case OP_POP_LEXICAL_VAR_5:
    case OP_POP_LEXICAL_VAR_6:
    case OP_POP_LEXICAL_VAR_7: {
        uint32_t slot = opcode & 7U;
        IvoryWord env_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &env_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (env_w.q.data_type != DTP_LIST && env_w.q.data_type != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG2_LIST_OR_LOCATIVE);
        }
        return ivory_mem_cycle_write(cpu, env_w.q.pointer + slot, (IvoryDataType)env_w.q.data_type,
                                     IVORY_MEM_DATA_WRITE, val_w, NULL);
    }

    case OP_MOVEM_LEXICAL_VAR_0:
    case OP_MOVEM_LEXICAL_VAR_1:
    case OP_MOVEM_LEXICAL_VAR_2:
    case OP_MOVEM_LEXICAL_VAR_3:
    case OP_MOVEM_LEXICAL_VAR_4:
    case OP_MOVEM_LEXICAL_VAR_5:
    case OP_MOVEM_LEXICAL_VAR_6:
    case OP_MOVEM_LEXICAL_VAR_7: {
        uint32_t slot = opcode & 7U;
        IvoryWord env_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &env_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (env_w.q.data_type != DTP_LIST && env_w.q.data_type != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG2_LIST_OR_LOCATIVE);
        }
        IvoryWord tos = ivory_cpu_tos(cpu);
        return ivory_mem_cycle_write(cpu, env_w.q.pointer + slot, (IvoryDataType)env_w.q.data_type,
                                     IVORY_MEM_DATA_WRITE, tos, NULL);
    }

    /* Instance Variables (Mapped Self): raw 8-bit immediate in <7:0>, ignoring mode <9:8> */
    case OP_PUSH_INSTANCE_VARIABLE: {
        IvoryWord idx_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        uint32_t slot_vma = 0U;
        bool handled = false;
        st = resolve_self_slot_mapped(cpu, opcode, idx_w, false, make_nil(), &slot_vma, &handled);
        if (handled) {
            return st;
        }
        IvoryWord val;
        st = ivory_fast_data_read(cpu, slot_vma, DTP_LOCATIVE, &val);
        if (st != IVORY_OK) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_POP_INSTANCE_VARIABLE: {
        IvoryWord idx_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        IvoryWord val_w;
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t slot_vma = 0U;
        bool handled = false;
        st = resolve_self_slot_mapped(cpu, opcode, idx_w, true, val_w, &slot_vma, &handled);
        if (handled) {
            return st;
        }
        return ivory_mem_cycle_write(cpu, slot_vma, DTP_LOCATIVE,
                                     IVORY_MEM_DATA_WRITE, val_w, NULL);
    }

    case OP_MOVEM_INSTANCE_VARIABLE: {
        IvoryWord idx_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        IvoryWord tos = ivory_cpu_tos(cpu);
        uint32_t slot_vma = 0U;
        bool handled = false;
        st = resolve_self_slot_mapped(cpu, opcode, idx_w, true, tos, &slot_vma, &handled);
        if (handled) {
            return st;
        }
        return ivory_mem_cycle_write(cpu, slot_vma, DTP_LOCATIVE,
                                     IVORY_MEM_DATA_WRITE, tos, NULL);
    }

    case OP_PUSH_ADDRESS_INSTANCE_VARIABLE: {
        IvoryWord idx_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        uint32_t slot_vma = 0U;
        bool handled = false;
        st = resolve_self_slot_mapped(cpu, opcode, idx_w, false, make_nil(), &slot_vma, &handled);
        if (handled) {
            return st;
        }
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, slot_vma));
    }

    /* Instance Variables (Ordered Self): raw 8-bit immediate in <7:0>, ignoring mode <9:8> */
    case OP_PUSH_INSTANCE_VARIABLE_ORDERED: {
        IvoryWord off_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        uint32_t slot_vma = 0U;
        st = resolve_self_slot_ordered(cpu, off_w, false, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord val;
        st = ivory_fast_data_read(cpu, slot_vma, DTP_LOCATIVE, &val);
        if (st != IVORY_OK) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_POP_INSTANCE_VARIABLE_ORDERED: {
        IvoryWord off_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        IvoryWord val_w;
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t slot_vma = 0U;
        st = resolve_self_slot_ordered(cpu, off_w, true, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_mem_cycle_write(cpu, slot_vma, DTP_LOCATIVE,
                                     IVORY_MEM_DATA_WRITE, val_w, NULL);
    }

    case OP_MOVEM_INSTANCE_VARIABLE_ORDERED: {
        IvoryWord off_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        uint32_t slot_vma = 0U;
        st = resolve_self_slot_ordered(cpu, off_w, true, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord tos = ivory_cpu_tos(cpu);
        return ivory_mem_cycle_write(cpu, slot_vma, DTP_LOCATIVE,
                                     IVORY_MEM_DATA_WRITE, tos, NULL);
    }

    case OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED: {
        IvoryWord off_w = make_fixnum((int32_t)(uint32_t)instr.stack_op.offset);
        uint32_t slot_vma = 0U;
        st = resolve_self_slot_ordered(cpu, off_w, false, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, slot_vma));
    }

    /* Arbitrary Instance Operations */
    case OP_INSTANCE_REF: {
        IvoryWord off_w, inst_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &off_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &inst_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t slot_vma = 0U;
        st = resolve_arbitrary_instance_slot(cpu, inst_w, off_w, false, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord val;
        st = ivory_fast_data_read(cpu, slot_vma, DTP_LOCATIVE, &val);
        if (st != IVORY_OK) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_INSTANCE_SET: {
        IvoryWord off_w, inst_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &off_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &inst_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t slot_vma = 0U;
        st = resolve_arbitrary_instance_slot(cpu, inst_w, off_w, true, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_mem_cycle_write(cpu, slot_vma, DTP_LOCATIVE,
                                     IVORY_MEM_DATA_WRITE, val_w, NULL);
    }

    case OP_INSTANCE_LOC: {
        IvoryWord off_w, inst_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &off_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &inst_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t slot_vma = 0U;
        st = resolve_arbitrary_instance_slot(cpu, inst_w, off_w, false, &slot_vma);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, slot_vma));
    }

    case OP_SET_TAG: {
        IvoryWord tag_w, word_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &tag_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &word_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (tag_w.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG2_FIXNUM);
        }
        word_w.tagged_u32.tag = (uint8_t)(tag_w.q.pointer & 0xFFU);
        return ivory_cpu_push(cpu, word_w);
    }

    /* Logic / Joshua / Prolog Operations */
    case OP_DEREFERENCE: {
        IvoryWord arg, res;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t dtp = (uint32_t)arg.q.data_type;
        if (dtp == DTP_EXTERNAL_VALUE_CELL_POINTER ||
            dtp == DTP_ONE_Q_FORWARD ||
            dtp == DTP_ELEMENT_FORWARD ||
            dtp == DTP_HEADER_FORWARD) {
            st = ivory_mem_cycle_read(cpu, (uint32_t)arg.q.pointer, (IvoryDataType)dtp,
                                      IVORY_MEM_DATA_READ, &res, NULL);
            if (st != IVORY_OK) {
                return st;
            }
        } else if (dtp == DTP_LOGIC_VARIABLE) {
            res = arg;
            res.q.data_type = DTP_EXTERNAL_VALUE_CELL_POINTER;
        } else {
            res = arg;
        }
        res.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, res);
    }

    case OP_LOGIC_TAIL_TEST: {
        IvoryWord arg;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t dtp = (uint32_t)arg.q.data_type;
        if (dtp == DTP_LIST || dtp == DTP_LIST_INSTANCE) {
            return ivory_cpu_push(cpu, make_nil());
        }
        if (dtp == DTP_EXTERNAL_VALUE_CELL_POINTER) {
            return ivory_cpu_push(cpu, make_t());
        }
        return take_instr_trap1(cpu, opcode, arg);
    }

    case OP_PUSH_GLOBAL_LOGIC_VARIABLE: {
        uint32_t addr = (uint32_t)cpu->bar[2].q.pointer;
        IvoryDataType bar_dtp = (IvoryDataType)cpu->bar[2].q.data_type;
        IvoryWord var_cell = ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, addr);
        st = ivory_mem_cycle_write(cpu, addr, bar_dtp, IVORY_MEM_DATA_WRITE, var_cell, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->bar[2].q.pointer = addr + 1U;
        return ivory_cpu_push(
            cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_EXTERNAL_VALUE_CELL_POINTER, addr));
    }

    case OP_PUSH_LOCAL_LOGIC_VARIABLES: {
        IvoryWord count_w;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &count_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (count_w.q.data_type != DTP_FIXNUM || count_w.fixnum.value < 0) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
        }
        uint32_t n = count_w.q.pointer;
        for (uint32_t i = 0U; i < n; i++) {
            uint32_t next_sp = cpu->sp.q.pointer + 1U;
            st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, next_sp));
            if (st != IVORY_OK) {
                return st;
            }
        }
        return IVORY_OK;
    }

    case OP_UNIFY: {
        IvoryWord arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        return take_instr_trap2(cpu, opcode, arg1, arg2);
    }

    case OP_GENERIC_DISPATCH:
        return exec_generic_or_message_dispatch(cpu, false);

    case OP_MESSAGE_DISPATCH:
        return exec_generic_or_message_dispatch(cpu, true);

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }
}
