/*
 * SPDX-License-Identifier: MIT
 *
 * isa_stack.c — Ivory Addressing Modes, Stack Movement, Predicates & Branches
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/{opdef.lisp,sysdef.lisp,sysdf1.lisp}
 *   - genera-original/sys.sct/i-compiler/disassemble.lisp
 *   - genera-original/sys.sct/sys/{iprim.lisp,iarithdefs.lisp}
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 */

#include "ivory_emu.h"

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define ISA_LIKELY(x)   __builtin_expect(!!(x), 1)
#define ISA_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define ISA_LIKELY(x)   (x)
#define ISA_UNLIKELY(x) (x)
#endif

#define ISA_DTP_BIT(t) (UINT64_C(1) << (uint32_t)(t))

static const uint64_t K_POINTER_DTP_MASK =
    ISA_DTP_BIT(DTP_NULL) |
    ISA_DTP_BIT(DTP_MONITOR_FORWARD) |
    ISA_DTP_BIT(DTP_HEADER_P) |
    ISA_DTP_BIT(DTP_EXTERNAL_VALUE_CELL_POINTER) |
    ISA_DTP_BIT(DTP_ONE_Q_FORWARD) |
    ISA_DTP_BIT(DTP_HEADER_FORWARD) |
    ISA_DTP_BIT(DTP_ELEMENT_FORWARD) |
    ISA_DTP_BIT(DTP_DOUBLE_FLOAT) |
    ISA_DTP_BIT(DTP_BIGNUM) |
    ISA_DTP_BIT(DTP_BIG_RATIO) |
    ISA_DTP_BIT(DTP_COMPLEX) |
    ISA_DTP_BIT(DTP_SPARE_NUMBER) |
    ISA_DTP_BIT(DTP_INSTANCE) |
    ISA_DTP_BIT(DTP_LIST_INSTANCE) |
    ISA_DTP_BIT(DTP_ARRAY_INSTANCE) |
    ISA_DTP_BIT(DTP_STRING_INSTANCE) |
    ISA_DTP_BIT(DTP_NIL) |
    ISA_DTP_BIT(DTP_LIST) |
    ISA_DTP_BIT(DTP_ARRAY) |
    ISA_DTP_BIT(DTP_STRING) |
    ISA_DTP_BIT(DTP_SYMBOL) |
    ISA_DTP_BIT(DTP_LOCATIVE) |
    ISA_DTP_BIT(DTP_LEXICAL_CLOSURE) |
    ISA_DTP_BIT(DTP_DYNAMIC_CLOSURE) |
    ISA_DTP_BIT(DTP_COMPILED_FUNCTION) |
    ISA_DTP_BIT(DTP_GENERIC_FUNCTION) |
    ISA_DTP_BIT(DTP_SPARE_POINTER_1) |
    ISA_DTP_BIT(DTP_SPARE_POINTER_2) |
    ISA_DTP_BIT(DTP_BOUND_LOCATION) |
    ISA_DTP_BIT(DTP_LOGIC_VARIABLE) |
    ISA_DTP_BIT(DTP_EVEN_PC) |
    ISA_DTP_BIT(DTP_ODD_PC) |
    ISA_DTP_BIT(DTP_CALL_COMPILED_EVEN) |
    ISA_DTP_BIT(DTP_CALL_COMPILED_ODD) |
    ISA_DTP_BIT(DTP_CALL_INDIRECT) |
    ISA_DTP_BIT(DTP_CALL_GENERIC) |
    ISA_DTP_BIT(DTP_CALL_COMPILED_EVEN_PREFETCH) |
    ISA_DTP_BIT(DTP_CALL_COMPILED_ODD_PREFETCH) |
    ISA_DTP_BIT(DTP_CALL_INDIRECT_PREFETCH) |
    ISA_DTP_BIT(DTP_CALL_GENERIC_PREFETCH);

static inline IvoryWord make_nil(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, UINT32_C(0xF8041200));
}

static inline IvoryWord make_t(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, UINT32_C(0xF8041208));
}

static inline bool is_numeric_dtp(uint32_t dtp) {
    return dtp >= DTP_FIXNUM && dtp <= DTP_SPARE_NUMBER;
}

static inline bool is_pointer_dtp(uint32_t dtp) {
    return (dtp < 64U) && (((K_POINTER_DTP_MASK >> dtp) & UINT64_C(1)) != 0U);
}

static inline int32_t sign_extend_10(uint32_t immed10) {
    uint32_t v = immed10 & UINT32_C(0x3FF);
    if (v & UINT32_C(0x200)) {
        v |= UINT32_C(0xFFFFFC00);
    }
    return (int32_t)v;
}

static inline IvoryTrapVector arith_trap_vector(uint32_t opcode, uint32_t dtp1, uint32_t dtp2) {
    uint32_t offset = ((opcode & 0x1FU) << 6) | ((dtp1 & 0x7U) << 3) | (dtp2 & 0x7U);
    return (IvoryTrapVector)(IVORY_TRAP_ARITH_EXCEPTION_BASE + offset);
}

static IvoryStatus trap_error(IvoryCpu *cpu, uint32_t fault_vma, uint32_t microstate) {
    return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, fault_vma, microstate, false);
}

static IvoryStatus take_arith_trap2(IvoryCpu *cpu, uint32_t opcode, IvoryWord arg1, IvoryWord arg2) {
    IvoryWord args[2];
    args[0] = arg1;
    args[1] = arg2;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    args[1].q.cdr_code = IVORY_CDR_NEXT;
    IvoryTrapVector vec = arith_trap_vector(opcode, (uint32_t)arg1.q.data_type,
                                            (uint32_t)arg2.q.data_type);
    return ivory_cpu_take_trap_args(cpu, vec, cpu->pc.q.pointer, 0U, true, args, 2U);
}

static IvoryStatus take_pred_arith_trap2(IvoryCpu *cpu, uint32_t opcode, bool no_pop,
                                         IvoryWord arg1, IvoryWord arg2) {
    if (no_pop) {
        /*
         * Per genera-original/sys.sct/sys/iarithdefs.lisp:221-252, all 5
         * -NO-POP binary arithmetic predicate trap handlers return 2 values
         * (VALUES arg1 result). Pop arg1 before taking the post-trap so the
         * trap frame starts at arg1's slot and returning 2 values overwrites
         * arg1 and pushes result without shifting SP by +1.
         */
        IvoryWord discard;
        IvoryStatus ps = ivory_cpu_pop(cpu, &discard);
        if (ps != IVORY_OK) {
            return ps;
        }
    }
    return take_arith_trap2(cpu, opcode, arg1, arg2);
}

static IvoryStatus take_arith_trap1(IvoryCpu *cpu, uint32_t opcode, IvoryWord arg1) {
    IvoryWord args[1];
    args[0] = arg1;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    IvoryTrapVector vec = arith_trap_vector(opcode, (uint32_t)arg1.q.data_type, 0U);
    return ivory_cpu_take_trap_args(cpu, vec, cpu->pc.q.pointer, 0U, true, args, 1U);
}

static IvoryStatus take_loop_trap1(IvoryCpu *cpu, uint32_t opcode) {
    IvoryWord arg1;
    IvoryStatus st = ivory_cpu_pop(cpu, &arg1);
    if (st != IVORY_OK) {
        return st;
    }
    arg1.q.cdr_code = IVORY_CDR_NEXT;
    return ivory_cpu_take_trap_args(
        cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + opcode),
        cpu->pc.q.pointer, 0U, true, &arg1, 1U);
}

static IvoryStatus take_loop_trap2(IvoryCpu *cpu, uint32_t opcode) {
    IvoryWord arg2, arg1;
    IvoryStatus st = ivory_cpu_pop(cpu, &arg2);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_pop(cpu, &arg1);
    if (st != IVORY_OK) {
        return st;
    }
    IvoryWord args[2];
    args[0] = arg1;
    args[1] = arg2;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    args[1].q.cdr_code = IVORY_CDR_NEXT;
    return ivory_cpu_take_trap_args(
        cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + opcode),
        cpu->pc.q.pointer, 0U, true, args, 2U);
}

static IvoryStatus branch_to_offset(IvoryCpu *cpu, int32_t offset) {
    uint64_t cur_hw = ((uint64_t)cpu->pc.q.pointer << 1) |
                      ((cpu->pc.q.data_type == DTP_ODD_PC) ? 1ULL : 0ULL);
    uint64_t target_hw = (uint64_t)((int64_t)cur_hw + (int64_t)offset);
    IvoryDataType pc_dtp = (target_hw & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC;
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, pc_dtp, (uint32_t)(target_hw >> 1));
    return IVORY_OK;
}

static void advance_pc_sequential(IvoryCpu *cpu) {
    uint32_t vma = (uint32_t)cpu->pc.q.pointer;
    bool is_odd = (cpu->pc.q.data_type == DTP_ODD_PC);
    uint64_t hw_pc = ((uint64_t)vma << 1) | (is_odd ? 1ULL : 0ULL);
    uint64_t next_hw_pc;
    switch ((IvoryInstructionSequenceCode)cpu->current_instruction.q.cdr_code) {
    case IVORY_SEQ_PC_MINUS_1:
        next_hw_pc = hw_pc - 1ULL;
        break;
    case IVORY_SEQ_PC_EVEN_2_ODD_3:
        next_hw_pc = hw_pc + (is_odd ? 3ULL : 2ULL);
        break;
    case IVORY_SEQ_PC_PLUS_1:
    default:
        next_hw_pc = hw_pc + 1ULL;
        break;
    }
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT,
                              (next_hw_pc & 1ULL) ? DTP_ODD_PC : DTP_EVEN_PC,
                              (uint32_t)(next_hw_pc >> 1));
}

IvoryStatus ivory_cpu_resolve_address(IvoryCpu *cpu, IvoryHalfwordInstr instr, uint32_t *out_vma) {
    if (ISA_UNLIKELY(cpu == NULL || out_vma == NULL)) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t mode = instr.stack_op.mode;
    uint32_t offset = instr.stack_op.offset;

    switch (mode) {
    case IVORY_ADDR_FP:
        *out_vma = cpu->fp.q.pointer + offset;
        return IVORY_OK;
    case IVORY_ADDR_LP:
        *out_vma = cpu->lp.q.pointer + offset;
        return IVORY_OK;
    case IVORY_ADDR_SP:
        if (ISA_UNLIKELY(offset == 0U)) {
            /* SP-pop is illegal as an address-operand */
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_I_STAGE_ERROR);
        }
        *out_vma = cpu->sp.q.pointer + offset - 255U;
        return IVORY_OK;
    case IVORY_ADDR_IMMEDIATE:
    default:
        /* Immediate is illegal as an address-operand */
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_I_STAGE_ERROR);
    }
}

IvoryStatus ivory_cpu_resolve_operand(IvoryCpu *cpu, IvoryHalfwordInstr instr,
                                      bool signed_imm, bool float_imm, IvoryWord *out) {
    if (ISA_UNLIKELY(cpu == NULL || out == NULL)) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t mode = instr.stack_op.mode;
    uint32_t offset = instr.stack_op.offset;

    switch (mode) {
    case IVORY_ADDR_FP:
        return ivory_cpu_read_stack(cpu, cpu->fp.q.pointer + offset, out);
    case IVORY_ADDR_LP:
        return ivory_cpu_read_stack(cpu, cpu->lp.q.pointer + offset, out);
    case IVORY_ADDR_SP:
        if (offset == 0U) {
            return ivory_cpu_pop(cpu, out);
        }
        return ivory_cpu_read_stack(cpu, cpu->sp.q.pointer + offset - 255U, out);
    case IVORY_ADDR_IMMEDIATE:
        if (ISA_UNLIKELY(float_imm)) {
            float f = (float)(int8_t)offset;
            uint32_t bits = 0U;
            memcpy(&bits, &f, sizeof(bits));
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_SINGLE_FLOAT, bits);
        } else if (signed_imm) {
            int32_t sval = (int32_t)(int8_t)offset;
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)sval);
        } else {
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, offset);
        }
        return IVORY_OK;
    default:
        return IVORY_ERR_INVALID_ARG;
    }
}

static inline void sync_tos_cache(IvoryCpu *cpu) {
    uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
    if (ISA_LIKELY((uint32_t)(sp_vma - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
        cpu->scratchpad[0] = cpu->stack_cache[sp_vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
    }
}

static IvoryStatus exec_stack_blt_range(IvoryCpu *cpu, uint32_t to_vma, uint32_t from_vma) {
    uint32_t sp_vma = cpu->sp.q.pointer;
    if (from_vma > sp_vma) {
        return trap_error(cpu, from_vma, IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR);
    }

    uint32_t count = sp_vma - from_vma + 1U;
    if (to_vma <= from_vma) {
        for (uint32_t i = 0U; i < count; i++) {
            IvoryWord w;
            IvoryStatus st = ivory_cpu_read_stack(cpu, from_vma + i, &w);
            if (st != IVORY_OK) {
                return st;
            }
            st = ivory_cpu_write_stack(cpu, to_vma + i, w);
            if (st != IVORY_OK) {
                return st;
            }
        }
    } else {
        for (uint32_t i = count; i > 0U; i--) {
            IvoryWord w;
            IvoryStatus st = ivory_cpu_read_stack(cpu, from_vma + i - 1U, &w);
            if (st != IVORY_OK) {
                return st;
            }
            st = ivory_cpu_write_stack(cpu, to_vma + i - 1U, w);
            if (st != IVORY_OK) {
                return st;
            }
        }
    }

    cpu->sp.q.pointer = to_vma + count - 1U;
    sync_tos_cache(cpu);
    return IVORY_OK;
}

static IvoryStatus exec_binary_pred(IvoryCpu *cpu, IvoryHalfwordInstr instr,
                                    bool no_pop, bool signed_imm) {
    uint32_t opcode = instr.stack_op.opcode;
    IvoryWord arg2;
    IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, signed_imm, false, &arg2);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    IvoryWord arg1;
    if (no_pop) {
        arg1 = ivory_cpu_tos(cpu);
    } else {
        st = ivory_cpu_pop(cpu, &arg1);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
    }

    bool result = false;

    switch (opcode) {
    case OP_EQ:
    case OP_EQ_NO_POP:
        result = (arg1.q.data_type == arg2.q.data_type) &&
                 (arg1.q.pointer == arg2.q.pointer);
        break;

    case OP_EQL:
    case OP_EQL_NO_POP:
        if (arg1.q.data_type != arg2.q.data_type) {
            result = false;
        } else if (arg1.q.pointer == arg2.q.pointer) {
            result = true;
        } else {
            switch ((IvoryDataType)arg1.q.data_type) {
            case DTP_DOUBLE_FLOAT:
            case DTP_BIGNUM:
            case DTP_BIG_RATIO:
            case DTP_COMPLEX:
            case DTP_SPARE_NUMBER:
                return take_pred_arith_trap2(cpu, opcode, no_pop, arg1, arg2);
            default:
                /* Note: for DTP_SINGLE_FLOAT, +0.0 and -0.0 have different bit patterns */
                result = false;
                break;
            }
        }
        break;

    case OP_LOGTEST:
    case OP_LOGTEST_NO_POP:
        if (ISA_LIKELY(arg1.q.data_type == DTP_FIXNUM && arg2.q.data_type == DTP_FIXNUM)) {
            result = ((arg1.q.pointer & arg2.q.pointer) != 0U);
            break;
        }
        if (ISA_UNLIKELY(!is_numeric_dtp((uint32_t)arg1.q.data_type) ||
                         !is_numeric_dtp((uint32_t)arg2.q.data_type))) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_NUMBERS);
        }
        return take_pred_arith_trap2(cpu, opcode, no_pop, arg1, arg2);

    case OP_UNSIGNED_LESSP:
    case OP_UNSIGNED_LESSP_NO_POP:
        /* Compares raw 32-bit unsigned pointer fields of any data types */
        result = ((uint32_t)arg1.q.pointer < (uint32_t)arg2.q.pointer);
        break;

    case OP_EQUAL_NUMBER:
    case OP_EQUAL_NUMBER_NO_POP:
    case OP_LESSP:
    case OP_LESSP_NO_POP:
    case OP_GREATERP:
    case OP_GREATERP_NO_POP: {
        uint32_t t1 = (uint32_t)arg1.q.data_type;
        uint32_t t2 = (uint32_t)arg2.q.data_type;
        if (ISA_LIKELY(t1 == DTP_FIXNUM && t2 == DTP_FIXNUM)) {
            int32_t v1 = arg1.fixnum.value;
            int32_t v2 = arg2.fixnum.value;
            if (opcode == OP_EQUAL_NUMBER || opcode == OP_EQUAL_NUMBER_NO_POP) {
                result = (v1 == v2);
            } else if (opcode == OP_LESSP || opcode == OP_LESSP_NO_POP) {
                result = (v1 < v2);
            } else {
                result = (v1 > v2);
            }
        } else if (ISA_UNLIKELY(!is_numeric_dtp(t1) || !is_numeric_dtp(t2))) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_NUMBERS);
        } else if (t1 == DTP_SINGLE_FLOAT && t2 == DTP_SINGLE_FLOAT &&
                   (cpu->fp_coprocessor_present & 1U) != 0U) {
            uint32_t fpa_op = 0100U;
            switch (opcode) {
            case OP_EQUAL_NUMBER:        fpa_op = 0100U; break;
            case OP_LESSP:               fpa_op = 0104U; break;
            case OP_GREATERP:            fpa_op = 0110U; break;
            case OP_EQUAL_NUMBER_NO_POP: fpa_op = 0120U; break;
            case OP_LESSP_NO_POP:        fpa_op = 0124U; break;
            case OP_GREATERP_NO_POP:     fpa_op = 0130U; break;
            default: break;
            }
            ivory_fpa_write(cpu, 0000U, arg1);
            ivory_fpa_write(cpu, fpa_op + 1U, arg2);
            IvoryWord res = ivory_fpa_read(cpu, fpa_op + 2U);
            if (ISA_UNLIKELY(res.q.data_type != DTP_SINGLE_FLOAT)) {
                return take_pred_arith_trap2(cpu, opcode, no_pop, arg1, arg2);
            }
            result = ((res.q.pointer & 1U) != 0U);
        } else {
            return take_pred_arith_trap2(cpu, opcode, no_pop, arg1, arg2);
        }
        break;
    }

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }

    return ivory_cpu_push(cpu, result ? make_t() : make_nil());
}

static IvoryStatus exec_unary_arith_pred(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    uint32_t opcode = instr.stack_op.opcode;
    IvoryWord arg;
    IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    uint32_t dtp = (uint32_t)arg.q.data_type;
    bool result = false;
    if (ISA_LIKELY(dtp == DTP_FIXNUM)) {
        int32_t v = arg.fixnum.value;
        if (opcode == OP_ZEROP) {
            result = (v == 0);
        } else if (opcode == OP_MINUSP) {
            result = (v < 0);
        } else {
            result = (v > 0);
        }
    } else if (ISA_UNLIKELY(!is_numeric_dtp(dtp))) {
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_NUMBER);
    } else if (dtp == DTP_SINGLE_FLOAT && (cpu->fp_coprocessor_present & 1U) != 0U) {
        uint32_t fpa_op = (opcode == OP_ZEROP)  ? 0160U
                        : (opcode == OP_MINUSP) ? 0164U
                                                : 0170U;
        ivory_fpa_write(cpu, fpa_op + 1U, arg);
        IvoryWord res = ivory_fpa_read(cpu, fpa_op + 2U);
        if (ISA_UNLIKELY(res.q.data_type != DTP_SINGLE_FLOAT)) {
            return take_arith_trap1(cpu, opcode, arg);
        }
        result = ((res.q.pointer & 1U) != 0U);
    } else {
        return take_arith_trap1(cpu, opcode, arg);
    }

    return ivory_cpu_push(cpu, result ? make_t() : make_nil());
}

IvoryStatus ivory_isa_exec_stack(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    if (ISA_UNLIKELY(cpu == NULL)) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t opcode = instr.stack_op.opcode;
    IvoryStatus st;

    switch (opcode) {
    case OP_PUSH: {
        IvoryWord val;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &val);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        val.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, val);
    }

    case OP_POP: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        IvoryWord val;
        st = ivory_cpu_pop(cpu, &val);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        return ivory_cpu_write_stack(cpu, ea, val);
    }

    case OP_MOVEM: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        IvoryWord tos = ivory_cpu_tos(cpu);
        return ivory_cpu_write_stack(cpu, ea, tos);
    }

    case OP_PUSH_N_NILS: {
        IvoryWord count_word;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &count_word);
        if (st != IVORY_OK) {
            return st;
        }
        if (count_word.q.data_type != DTP_FIXNUM || count_word.fixnum.value < 0) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
        }
        uint32_t n = count_word.q.pointer;
        IvoryWord nil_w = make_nil();
        for (uint32_t i = 0U; i < n; i++) {
            st = ivory_cpu_push(cpu, nil_w);
            if (st != IVORY_OK) {
                return st;
            }
        }
        return IVORY_OK;
    }

    case OP_PUSH_ADDRESS: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
    }

    case OP_PUSH_ADDRESS_SP_RELATIVE: {
        uint32_t sp_initial = cpu->sp.q.pointer;
        IvoryWord arg;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_FIXNUM);
        }
        uint32_t addr = sp_initial - arg.q.pointer - 1U;
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, addr));
    }

    case OP_SET_SP_TO_ADDRESS: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->sp.q.pointer = ea;
        sync_tos_cache(cpu);
        return IVORY_OK;
    }

    case OP_SET_SP_TO_ADDRESS_SAVE_TOS: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord tos = ivory_cpu_tos(cpu);
        st = ivory_cpu_write_stack(cpu, ea, tos);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->sp.q.pointer = ea;
        sync_tos_cache(cpu);
        return IVORY_OK;
    }

    case OP_STACK_BLT: {
        IvoryWord from_w, to_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &from_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &to_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (to_w.q.data_type != DTP_LOCATIVE || from_w.q.data_type != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_LOCATIVES);
        }
        return exec_stack_blt_range(cpu, to_w.q.pointer, from_w.q.pointer);
    }

    case OP_STACK_BLT_ADDRESS: {
        uint32_t from_vma = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &from_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord to_w;
        st = ivory_cpu_pop(cpu, &to_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (to_w.q.data_type != DTP_LOCATIVE) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_LOCATIVES);
        }
        return exec_stack_blt_range(cpu, to_w.q.pointer, from_vma);
    }

    case OP_EPHEMERALP: {
        IvoryWord obj;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &obj);
        if (st != IVORY_OK) {
            return st;
        }
        bool eph = is_pointer_dtp((uint32_t)obj.q.data_type) &&
                   ((obj.q.pointer >> 27) == 0U);
        return ivory_cpu_push(cpu, eph ? make_t() : make_nil());
    }

    case OP_TAG: {
        IvoryWord obj;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &obj);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                                                   (uint32_t)obj.tagged_u32.tag));
    }

    case OP_POINTER_PLUS: {
        IvoryWord offset_w, ptr_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &offset_w);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &ptr_w);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t new_ptr = ptr_w.q.pointer + offset_w.q.pointer;
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT,
                                                   (IvoryDataType)ptr_w.q.data_type,
                                                   new_ptr));
    }

    case OP_POINTER_DIFFERENCE: {
        IvoryWord p2, p1;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &p2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &p1);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t diff = (uint32_t)p1.q.pointer - (uint32_t)p2.q.pointer;
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, diff));
    }

    case OP_POINTER_INCREMENT: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.pointer += 1U;
        return ivory_cpu_write_stack(cpu, ea, w);
    }

    case OP_SET_CDR_CODE_1:
    case OP_SET_CDR_CODE_2: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.cdr_code = (opcode == OP_SET_CDR_CODE_1) ? IVORY_CDR_NIL : IVORY_CDR_NORMAL;
        return ivory_cpu_write_stack(cpu, ea, w);
    }

    case OP_MERGE_CDR_NO_POP: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord tos = ivory_cpu_tos(cpu);
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.cdr_code = tos.q.cdr_code;
        return ivory_cpu_write_stack(cpu, ea, w);
    }

    /* Unary numeric predicates */
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
        return exec_unary_arith_pred(cpu, instr);

    /* Type-member predicates */
    case OP_TYPE_MEMBER_0:
    case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2:
    case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0:
    case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2:
    case OP_TYPE_MEMBER_NO_POP_3: {
        bool no_pop = (opcode >= OP_TYPE_MEMBER_NO_POP_0);
        uint32_t field = ((opcode & 0x3U) << 2) | ((instr.immed10_op.immed10 >> 8) & 0x3U);
        uint32_t mask = instr.immed10_op.immed10 & 0xFFU;
        IvoryWord obj;
        if (no_pop) {
            obj = ivory_cpu_tos(cpu);
        } else {
            st = ivory_cpu_pop(cpu, &obj);
            if (st != IVORY_OK) {
                return st;
            }
        }
        uint32_t bit_idx = ((uint32_t)obj.q.data_type - (field << 2)) & 0x3FU;
        bool match = (bit_idx < 8U) && (((mask >> bit_idx) & 1U) != 0U);
        return ivory_cpu_push(cpu, match ? make_t() : make_nil());
    }

    /* Binary predicates (popping) */
    case OP_EQ:
    case OP_EQL:
    case OP_EQUAL_NUMBER:
    case OP_LESSP:
    case OP_GREATERP:
    case OP_LOGTEST:
        return exec_binary_pred(cpu, instr, false, true);

    case OP_UNSIGNED_LESSP:
        return exec_binary_pred(cpu, instr, false, false);

    /* Binary predicates (no-pop) */
    case OP_EQ_NO_POP:
    case OP_EQL_NO_POP:
    case OP_EQUAL_NUMBER_NO_POP:
    case OP_LESSP_NO_POP:
    case OP_GREATERP_NO_POP:
    case OP_LOGTEST_NO_POP:
        return exec_binary_pred(cpu, instr, true, true);

    case OP_UNSIGNED_LESSP_NO_POP:
        return exec_binary_pred(cpu, instr, true, false);

    /* Unconditional branch */
    case OP_BRANCH:
        return branch_to_offset(cpu, sign_extend_10(instr.immed10_op.immed10));

    /* Conditional branches (#o060 .. #o077) */
    case OP_BRANCH_TRUE:
    case OP_BRANCH_TRUE_ELSE_EXTRA_POP:
    case OP_BRANCH_TRUE_AND_EXTRA_POP:
    case OP_BRANCH_TRUE_EXTRA_POP:
    case OP_BRANCH_TRUE_NO_POP:
    case OP_BRANCH_TRUE_AND_NO_POP:
    case OP_BRANCH_TRUE_ELSE_NO_POP:
    case OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP:
    case OP_BRANCH_FALSE:
    case OP_BRANCH_FALSE_ELSE_EXTRA_POP:
    case OP_BRANCH_FALSE_AND_EXTRA_POP:
    case OP_BRANCH_FALSE_EXTRA_POP:
    case OP_BRANCH_FALSE_NO_POP:
    case OP_BRANCH_FALSE_AND_NO_POP:
    case OP_BRANCH_FALSE_ELSE_NO_POP:
    case OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP: {
        bool branch_on_true = ((opcode & 8U) == 0U);
        uint32_t no_pop_base = (opcode >> 2) & 1U;
        uint32_t taken_pops = 1U + ((opcode >> 1) & 1U) - no_pop_base;
        uint32_t else_pops = 1U + (opcode & 1U) - no_pop_base;

        IvoryWord tos = ivory_cpu_tos(cpu);
        bool is_true = (tos.q.data_type != DTP_NIL);
        bool taken = branch_on_true ? is_true : !is_true;
        int32_t offset = sign_extend_10(instr.immed10_op.immed10);

        if (ISA_UNLIKELY(taken && offset == 0)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_BRANCH_DOT_ERROR);
        }

        uint32_t pops = taken ? taken_pops : else_pops;
        for (uint32_t i = 0U; i < pops; i++) {
            IvoryWord discard;
            st = ivory_cpu_pop(cpu, &discard);
            if (ISA_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
        }

        if (taken) {
            return branch_to_offset(cpu, offset);
        }
        return IVORY_OK;
    }

    case OP_LOOP_DECREMENT_TOS: {
        IvoryWord tos = ivory_cpu_tos(cpu);
        if (ISA_LIKELY(tos.q.data_type == DTP_FIXNUM)) {
            if (ISA_UNLIKELY(tos.fixnum.value == INT32_MIN)) {
                return take_loop_trap1(cpu, OP_LOOP_DECREMENT_TOS);
            }
            int32_t next_val = tos.fixnum.value - 1;
            IvoryWord updated = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)next_val);
            st = ivory_cpu_write_stack(cpu, cpu->sp.q.pointer, updated);
            if (ISA_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            if (next_val > 0) {
                return branch_to_offset(cpu, sign_extend_10(instr.immed10_op.immed10));
            }
            advance_pc_sequential(cpu);
            return IVORY_OK;
        }
        if (ISA_UNLIKELY(!is_numeric_dtp((uint32_t)tos.q.data_type))) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_NUMBER);
        }
        return take_loop_trap1(cpu, OP_LOOP_DECREMENT_TOS);
    }

    case OP_LOOP_INCREMENT_TOS_LESS_THAN: {
        IvoryWord tos, nos;
        st = ivory_cpu_read_stack(cpu, cpu->sp.q.pointer, &tos);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_read_stack(cpu, cpu->sp.q.pointer - 1U, &nos);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_LIKELY(nos.q.data_type == DTP_FIXNUM && tos.q.data_type == DTP_FIXNUM)) {
            int32_t bound = nos.fixnum.value;
            int32_t idx = tos.fixnum.value;
            if (ISA_UNLIKELY(idx == INT32_MAX)) {
                return take_loop_trap2(cpu, OP_LOOP_INCREMENT_TOS_LESS_THAN);
            }
            bool take = (idx < bound);
            int32_t next_idx = idx + 1;
            IvoryWord updated = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)next_idx);
            st = ivory_cpu_write_stack(cpu, cpu->sp.q.pointer, updated);
            if (ISA_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            if (take) {
                return branch_to_offset(cpu, sign_extend_10(instr.immed10_op.immed10));
            }
            advance_pc_sequential(cpu);
            return IVORY_OK;
        }
        if (ISA_UNLIKELY(!is_numeric_dtp((uint32_t)nos.q.data_type) ||
                         !is_numeric_dtp((uint32_t)tos.q.data_type))) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_NUMBERS);
        }
        return take_loop_trap2(cpu, OP_LOOP_INCREMENT_TOS_LESS_THAN);
    }

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }
}
