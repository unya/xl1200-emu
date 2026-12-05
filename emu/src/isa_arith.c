/*
 * SPDX-License-Identifier: MIT
 *
 * isa_arith.c — Ivory ALU, Bitwise, Field Extraction, Arithmetic & Bignum Ops
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/{opdef.lisp,sysdef.lisp,float.lisp}
 *   - genera-original/sys.sct/sys2/macro.lisp
 *   - genera-original/sys.sct/sys/iarithdefs.lisp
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

static inline IvoryWord make_fixnum(int32_t v) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)v);
}

static inline bool is_numeric_dtp(uint32_t dtp) {
    return dtp >= DTP_FIXNUM && dtp <= DTP_SPARE_NUMBER;
}

static inline bool is_pointer_dtp(uint32_t dtp) {
    return (dtp < 64U) && (((K_POINTER_DTP_MASK >> dtp) & UINT64_C(1)) != 0U);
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

static IvoryStatus take_arith_trap1(IvoryCpu *cpu, uint32_t opcode, IvoryWord arg1) {
    IvoryWord args[1];
    args[0] = arg1;
    args[0].q.cdr_code = IVORY_CDR_NEXT;
    IvoryTrapVector vec = arith_trap_vector(opcode, (uint32_t)arg1.q.data_type, 0U);
    return ivory_cpu_take_trap_args(cpu, vec, cpu->pc.q.pointer, 0U, true, args, 1U);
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

static inline uint32_t rotl32(uint32_t val, uint32_t r) {
    r &= 31U;
    if (r == 0U) {
        return val;
    }
    return (val << r) | (val >> (32U - r));
}

/* Genera / Ivory 4-bit ALU boolean truth table (clcp/functions.lisp:815-830) */
static uint32_t eval_boole(uint32_t fn_bits, uint32_t x, uint32_t y) {
    switch (fn_bits & 0xFU) {
    case 0:  return 0U;            /* BOOLE-CLR   */
    case 1:  return x & y;         /* BOOLE-AND   */
    case 2:  return (~x) & y;      /* BOOLE-ANDC1 */
    case 3:  return y;             /* BOOLE-2     */
    case 4:  return x & (~y);      /* BOOLE-ANDC2 */
    case 5:  return x;             /* BOOLE-1     */
    case 6:  return x ^ y;         /* BOOLE-XOR   */
    case 7:  return x | y;         /* BOOLE-IOR   */
    case 8:  return ~(x | y);      /* BOOLE-NOR   */
    case 9:  return ~(x ^ y);      /* BOOLE-EQV   */
    case 10: return ~x;            /* BOOLE-C1    */
    case 11: return (~x) | y;      /* BOOLE-ORC1  */
    case 12: return ~y;            /* BOOLE-C2    */
    case 13: return x | (~y);      /* BOOLE-ORC2  */
    case 14: return ~(x & y);      /* BOOLE-NAND  */
    case 15: return UINT32_MAX;    /* BOOLE-SET   */
    default: return 0U;
    }
}

void ivory_alu_eval_op(const IvoryCpu *cpu, IvoryWord op1, IvoryWord op2,
                       IvoryAluResult *out) {
    uint32_t fn_class = cpu->alu_ctrl.bits.function_class;
    uint32_t fn_bits = cpu->alu_ctrl.bits.function_bits;

    out->res = 0U;
    out->new_extension_reg = cpu->extension_reg;
    out->signed_overflow = false;
    out->carry_out = false;
    out->op2_invert = false;
    out->is_adder = false;
    out->update_extension_reg = false;

    switch (fn_class) {
    case 0: /* %ALU-FUNCTION-CLASS-BOOLEAN */
        out->res = eval_boole(fn_bits, op1.q.pointer, op2.q.pointer);
        break;

    case 1: { /* %ALU-FUNCTION-CLASS-BYTE */
        uint32_t byte_r = cpu->alu_ctrl.bits.byte_r;
        uint32_t byte_s = cpu->alu_ctrl.bits.byte_s;
        bool is_ldb = ((fn_bits >> 3) & 1U) != 0U;
        bool set_latch = ((fn_bits >> 2) & 1U) != 0U;
        uint32_t bg_sel = fn_bits & 3U;

        uint32_t bg = (bg_sel == 0U) ? op1.q.pointer
                      : (bg_sel == 1U) ? cpu->extension_reg
                                       : 0U;
        uint32_t rot_op2 = rotl32(op2.q.pointer, byte_r);
        uint32_t base_mask = UINT32_MAX >> (31U - byte_s);

        if (is_ldb) {
            /* LDB: low (byte_s + 1) bits from rot_op2, high bits from background */
            out->res = (rot_op2 & base_mask) | (bg & ~base_mask);
        } else {
            /*
             * DPB: wrapping (BYTE (+ byte_s 1) byte_r) mask rotated left by byte_r
             * (Internals.pdf p. 1095, general-fill-array pp. 1115-1116).
             */
            uint32_t mask = rotl32(base_mask, byte_r);
            out->res = (rot_op2 & mask) | (bg & ~mask);
        }

        if (set_latch) {
            out->new_extension_reg = rot_op2;
            out->update_extension_reg = true;
        }
        break;
    }

    case 2: { /* %ALU-FUNCTION-CLASS-ADDER */
        out->is_adder = true;
        bool op2_invert = ((fn_bits >> 2) & 1U) != 0U;
        bool op2_zero = ((fn_bits >> 1) & 1U) != 0U;
        uint32_t cin = fn_bits & 1U;

        uint32_t a = op1.q.pointer;
        uint32_t b = op2_zero ? 0U : op2.q.pointer;
        if (op2_invert) {
            b = ~b;
        }
        uint64_t sum64 = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
        uint32_t res = (uint32_t)sum64;

        out->res = res;
        out->op2_invert = op2_invert;
        out->carry_out = ((sum64 >> 32) & 1U) != 0U;
        out->signed_overflow = ((((a ^ res) & (b ^ res)) >> 31) & 1U) != 0U;
        break;
    }

    case 3: /* %ALU-FUNCTION-CLASS-MULTIPLY-DIVIDE */
    default:
        out->res = op1.q.pointer;
        break;
    }
}

bool ivory_alu_eval_condition(const IvoryCpu *cpu, IvoryWord op1, IvoryWord op2,
                              const IvoryAluResult *ar) {
    uint32_t cond = cpu->alu_ctrl.bits.condition;
    uint32_t res = ar->res;
    bool sign = ((int32_t)res) < 0;
    bool xsign = ar->signed_overflow ^ sign;
    bool met = false;

    switch (cond) {
    case 000: /* %ALU-CONDITION-SIGNED-LESS-THAN-OR-EQUAL: Zero || XSign */
        met = (res == 0U) || xsign;
        break;
    case 001: /* %ALU-CONDITION-SIGNED-LESS-THAN: XSign */
        met = xsign;
        break;
    case 002: /* %ALU-CONDITION-NEGATIVE: Sign */
        met = sign;
        break;
    case 003: /* %ALU-CONDITION-SIGNED-OVERFLOW: Overflow */
        met = ar->signed_overflow;
        break;
    case 004: /* %ALU-CONDITION-UNSIGNED-LESS-THAN-OR-EQUAL: Zero || (op2_invert ^ Cout) */
        met = (res == 0U) || (ar->op2_invert ^ ar->carry_out);
        break;
    case 005: /* %ALU-CONDITION-UNSIGNED-LESS-THAN: op2_invert ^ Cout */
        met = ar->op2_invert ^ ar->carry_out;
        break;
    case 006: /* %ALU-CONDITION-ZERO */
        met = (res == 0U);
        break;
    case 007: /* %ALU-CONDITION-HIGH-25-ZERO */
        met = ((res >> 7) == 0U);
        break;
    case 010: /* %ALU-CONDITION-EQ (Internals.pdf p. 1098, block-functions.lisp:78-135) */
        met = (res == 0U) && (op1.q.data_type == op2.q.data_type);
        break;
    case 011: /* %ALU-CONDITION-OP1-EPHEMERALP */
        met = is_pointer_dtp((uint32_t)op1.q.data_type) && ((op1.q.pointer >> 27) == 0U);
        break;
    case 014: /* %ALU-CONDITION-RESULT-TYPE-NIL */
        met = (op1.q.data_type == DTP_NIL);
        break;
    case 015: /* %ALU-CONDITION-OP2-FIXNUM */
        met = (op2.q.data_type == DTP_FIXNUM);
        break;
    case 016: /* %ALU-CONDITION-FALSE */
        met = false;
        break;
    case 017: /* %ALU-CONDITION-RESULT-CDR-LOW */
        met = (op1.q.cdr_code & 1U) != 0U;
        break;
    case 020: /* %ALU-CONDITION-CLEANUP-BITS-SET */
        met = ((cpu->cr.raw >> 24) & 7U) != 0U;
        break;
    case 023: /* %ALU-CONDITION-EXTRA-STACK-MODE (I-Machine Spec p. 286: trap_mode != 0) */
        met = (cpu->cr.bits.trap_mode != IVORY_TRAP_MODE_EMULATOR);
        break;
    case 024: /* %ALU-CONDITION-FEP-MODE */
        met = (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP);
        break;
    case 025: /* %ALU-CONDITION-FP-COPROCESSOR-PRESENT */
        met = (cpu->fp_coprocessor_present & 1U) != 0U;
        break;
    case 026: { /* %ALU-CONDITION-OP1-OLDSPACEP (matches mem.c:90-108) */
        if (!is_pointer_dtp((uint32_t)op1.q.data_type)) {
            met = false;
        } else {
            uint32_t ptr = op1.q.pointer;
            uint32_t zone = (ptr >> 27) & 0x1FU;
            if (zone == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
                met = false;
            } else if (zone == IVORY_EPHEMERAL_ZONE) {
                if ((cpu->zone_oldspace & 1U) != 0U) {
                    met = true;
                } else {
                    uint32_t level = (ptr >> 21) & 0x1FU;
                    uint32_t half = (ptr >> 26) & 1U;
                    met = (((cpu->ephemeral_oldspace >> level) & 1U) == half);
                }
            } else {
                met = ((cpu->zone_oldspace >> zone) & 1U) != 0U;
            }
        }
        break;
    }
    case 030: /* %ALU-CONDITION-OR-LOGIC-VARIABLE */
        met = (op1.q.data_type == DTP_LOGIC_VARIABLE) ||
              (op2.q.data_type == DTP_LOGIC_VARIABLE);
        break;
    default:
        met = false;
        break;
    }

    if (cpu->alu_ctrl.bits.condition_sense != 0U) {
        met = !met;
    }
    return met;
}

void ivory_alu_commit_side_effects(IvoryCpu *cpu, const IvoryAluResult *ar) {
    if (ar->update_extension_reg) {
        cpu->extension_reg = ar->new_extension_reg;
    }
    /*
     * Rev 3+ %%ALU-ENABLE-LOAD-CIN (bit 24): on non-trapping adder-class ALU ops,
     * latch raw 32-bit adder carry-out directly into bit 10 (function_bits<0>) of
     * %REGISTER-ALU-AND-ROTATE-CONTROL (#o13). Behavior cross-checked against
     * sysdef.lisp:1729-1743, ip-tcp/ip-global.lisp:536-544, and Internals.pdf p. 1096.
     */
    if (ar->is_adder && cpu->alu_ctrl.bits.enable_load_cin != 0U) {
        cpu->alu_ctrl.bits.function_bits =
            ((uint32_t)cpu->alu_ctrl.bits.function_bits & 0xEU) | (ar->carry_out ? 1U : 0U);
    }
}

static IvoryStatus exec_alu(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    IvoryWord op2, op1;
    IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &op2);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }
    st = ivory_cpu_pop(cpu, &op1);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    IvoryAluResult ar;
    ivory_alu_eval_op(cpu, op1, op2, &ar);
    bool cond_met = ivory_alu_eval_condition(cpu, op1, op2, &ar);
    if (ISA_UNLIKELY(cpu->alu_ctrl.bits.enable_condition_exception != 0U && cond_met)) {
        return take_instr_trap2(cpu, OP_ALU, op1, op2);
    }

    IvoryWord out = (cpu->alu_ctrl.bits.output_condition != 0U)
                        ? (cond_met ? make_t() : make_nil())
                        : make_fixnum((int32_t)ar.res);
    st = ivory_cpu_push(cpu, out);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    ivory_alu_commit_side_effects(cpu, &ar);
    return IVORY_OK;
}

static IvoryStatus exec_binary_arith(IvoryCpu *cpu, IvoryHalfwordInstr instr, bool signed_imm) {
    uint32_t opcode = instr.stack_op.opcode;
    IvoryWord arg2, arg1;
    IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, signed_imm, false, &arg2);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }
    st = ivory_cpu_pop(cpu, &arg1);
    if (ISA_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    uint32_t t1 = (uint32_t)arg1.q.data_type;
    uint32_t t2 = (uint32_t)arg2.q.data_type;

    /* Hardware fast path: Fixnum + Fixnum (guaranteed numeric) */
    if (ISA_LIKELY(t1 == DTP_FIXNUM && t2 == DTP_FIXNUM)) {
        int32_t a = arg1.fixnum.value;
        int32_t b = arg2.fixnum.value;

        switch (opcode) {
        case OP_ADD: {
            int64_t s = (int64_t)a + (int64_t)b;
            if (ISA_UNLIKELY(s < INT32_MIN || s > INT32_MAX)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum((int32_t)s));
        }
        case OP_SUB: {
            int64_t d = (int64_t)a - (int64_t)b;
            if (ISA_UNLIKELY(d < INT32_MIN || d > INT32_MAX)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum((int32_t)d));
        }
        case OP_MULTIPLY: {
            if ((cpu->fp_coprocessor_present & 1U) != 0U) {
                ivory_fpa_write(cpu, 0374U, arg1);
                ivory_fpa_write(cpu, 0375U, arg2);
                IvoryWord res = ivory_fpa_read(cpu, 0400U);
                if (ISA_UNLIKELY(res.q.data_type != DTP_SINGLE_FLOAT)) {
                    return take_arith_trap2(cpu, opcode, arg1, arg2);
                }
                return ivory_cpu_push(cpu, make_fixnum(res.fixnum.value));
            }
            int64_t p = (int64_t)a * (int64_t)b;
            if (ISA_UNLIKELY(p < INT32_MIN || p > INT32_MAX)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum((int32_t)p));
        }
        case OP_QUOTIENT:
            if (ISA_UNLIKELY(b == 0)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_BY_ZERO);
            }
            if (ISA_UNLIKELY(a == INT32_MIN && b == -1)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum(a / b));

        case OP_REMAINDER:
            if (ISA_UNLIKELY(b == 0)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_BY_ZERO);
            }
            if (ISA_UNLIKELY(a == INT32_MIN && b == -1)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum(a % b));

        case OP_RATIONAL_QUOTIENT:
            if (ISA_UNLIKELY(b == 0)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_BY_ZERO);
            }
            if (ISA_UNLIKELY((a == INT32_MIN && b == -1) || ((a % b) != 0))) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum(a / b));

        case OP_CEILING:
        case OP_FLOOR:
        case OP_TRUNCATE:
        case OP_ROUND: {
            if (ISA_UNLIKELY(b == 0)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_BY_ZERO);
            }
            if (ISA_UNLIKELY(a == INT32_MIN && b == -1)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            int64_t a64 = (int64_t)a;
            int64_t b64 = (int64_t)b;
            int64_t q = a64 / b64;
            int64_t r = a64 % b64;

            if (opcode == OP_FLOOR) {
                if (r != 0 && ((r < 0) != (b64 < 0))) {
                    q -= 1;
                    r += b64;
                }
            } else if (opcode == OP_CEILING) {
                if (r != 0 && ((r > 0) == (b64 > 0))) {
                    q += 1;
                    r -= b64;
                }
            } else if (opcode == OP_ROUND) {
                uint64_t abs_r = (uint64_t)(r < 0 ? -r : r);
                uint64_t abs_b = (uint64_t)(b64 < 0 ? -b64 : b64);
                uint64_t twice_r = abs_r * 2ULL;
                if (twice_r > abs_b || (twice_r == abs_b && ((q & 1LL) != 0))) {
                    if ((a64 < 0) == (b64 < 0)) {
                        q += 1;
                        r -= b64;
                    } else {
                        q -= 1;
                        r += b64;
                    }
                }
            }
            st = ivory_cpu_push(cpu, make_fixnum((int32_t)q));
            if (ISA_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            return ivory_cpu_push(cpu, make_fixnum((int32_t)r));
        }

        case OP_MIN:
            return ivory_cpu_push(cpu, make_fixnum((a < b) ? a : b));

        case OP_MAX:
            return ivory_cpu_push(cpu, make_fixnum((a > b) ? a : b));

        case OP_LOGAND:
            return ivory_cpu_push(cpu, make_fixnum((int32_t)(arg1.q.pointer & arg2.q.pointer)));

        case OP_LOGIOR:
            return ivory_cpu_push(cpu, make_fixnum((int32_t)(arg1.q.pointer | arg2.q.pointer)));

        case OP_LOGXOR:
            return ivory_cpu_push(cpu, make_fixnum((int32_t)(arg1.q.pointer ^ arg2.q.pointer)));

        case OP_ASH: {
            if (b == 0 || a == 0) {
                return ivory_cpu_push(cpu, make_fixnum(a));
            }
            if (b < 0) {
                if (ISA_UNLIKELY(b <= -32)) {
                    return ivory_cpu_push(cpu, make_fixnum((a < 0) ? -1 : 0));
                }
                uint32_t sh = (uint32_t)(-b);
                uint32_t ua = (uint32_t)a;
                uint32_t shifted_u = (a < 0) ? ~((~ua) >> sh) : (ua >> sh);
                return ivory_cpu_push(cpu, make_fixnum((int32_t)shifted_u));
            }
            if (ISA_UNLIKELY(b >= 32)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            int64_t shifted = (int64_t)((uint64_t)(int64_t)a << (uint32_t)b);
            if (ISA_UNLIKELY(shifted < INT32_MIN || shifted > INT32_MAX)) {
                return take_arith_trap2(cpu, opcode, arg1, arg2);
            }
            return ivory_cpu_push(cpu, make_fixnum((int32_t)shifted));
        }

        default:
            break;
        }
    }

    if (ISA_UNLIKELY(!is_numeric_dtp(t1) || !is_numeric_dtp(t2))) {
        return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_NUMBERS);
    }

    /* Hardware fast path: Single-Float + Single-Float (when FPA present) */
    if (t1 == DTP_SINGLE_FLOAT && t2 == DTP_SINGLE_FLOAT &&
        (cpu->fp_coprocessor_present & 1U) != 0U) {
        uint32_t fpa_op = UINT32_MAX;
        switch (opcode) {
        case OP_ADD:               fpa_op = 0000U; break;
        case OP_SUB:               fpa_op = 0004U; break;
        case OP_MULTIPLY:          fpa_op = 0010U; break;
        case OP_QUOTIENT:          fpa_op = 0014U; break;
        case OP_RATIONAL_QUOTIENT: fpa_op = 0044U; break;
        default: break;
        }
        if (fpa_op != UINT32_MAX) {
            IvoryWord out;
            if (ivory_fpa_exec_single_op(cpu, fpa_op, arg1, arg2, &out)) {
                return ivory_cpu_push(cpu, out);
            }
            return take_arith_trap2(cpu, opcode, arg1, arg2);
        }
    }

    /* Mixed types, non-FPA single-float ops (MIN/MAX), extended numbers, or FPA absent */
    return take_arith_trap2(cpu, opcode, arg1, arg2);
}

IvoryStatus ivory_isa_exec_arith(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    if (ISA_UNLIKELY(cpu == NULL)) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t opcode = instr.stack_op.opcode;
    IvoryStatus st;

    switch (opcode) {
    case OP_ALU:
        return exec_alu(cpu, instr);

    /* Bitwise & Shift ops */
    case OP_LOGAND:
    case OP_LOGIOR:
    case OP_LOGXOR:
    case OP_ASH:
        return exec_binary_arith(cpu, instr, true);

    case OP_ROT: {
        IvoryWord count_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &count_w);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(val_w.q.data_type != DTP_FIXNUM || count_w.q.data_type != DTP_FIXNUM)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);
        }
        uint32_t res = rotl32(val_w.q.pointer, count_w.q.pointer & 31U);
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    case OP_LSH: {
        IvoryWord count_w, val_w;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &count_w);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &val_w);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(val_w.q.data_type != DTP_FIXNUM || count_w.q.data_type != DTP_FIXNUM)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);
        }
        int32_t cnt = count_w.fixnum.value;
        uint32_t res = 0U;
        if (ISA_UNLIKELY(cnt >= 32 || cnt <= -32)) {
            res = 0U;
        } else if (cnt > 0) {
            res = val_w.q.pointer << (uint32_t)cnt;
        } else if (cnt < 0) {
            res = val_w.q.pointer >> (uint32_t)(-cnt);
        } else {
            res = val_w.q.pointer;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    /* Byte / Char field extract & deposit */
    case OP_LDB: {
        uint32_t size = ((instr.immed10_op.immed10 >> 5) & 0x1FU) + 1U;
        uint32_t rot = instr.immed10_op.immed10 & 0x1FU;
        IvoryWord val;
        st = ivory_cpu_pop(cpu, &val);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(val.q.data_type != DTP_FIXNUM)) {
            if (!is_numeric_dtp((uint32_t)val.q.data_type)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_NUMBER);
            }
            return take_instr_trap1(cpu, opcode, val);
        }
        uint32_t mask = (size == 32U) ? UINT32_MAX : ((UINT32_C(1) << size) - 1U);
        uint32_t res = rotl32(val.q.pointer, rot) & mask;
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    case OP_CHAR_LDB: {
        uint32_t size = ((instr.immed10_op.immed10 >> 5) & 0x1FU) + 1U;
        uint32_t rot = instr.immed10_op.immed10 & 0x1FU;
        IvoryWord val;
        st = ivory_cpu_pop(cpu, &val);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(val.q.data_type != DTP_CHARACTER)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_CHARACTER);
        }
        uint32_t mask = (size == 32U) ? UINT32_MAX : ((UINT32_C(1) << size) - 1U);
        uint32_t res = rotl32(val.q.pointer, rot) & mask;
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    case OP_DPB: {
        uint32_t size = ((instr.immed10_op.immed10 >> 5) & 0x1FU) + 1U;
        uint32_t pos = instr.immed10_op.immed10 & 0x1FU;
        IvoryWord target, new_byte;
        st = ivory_cpu_pop(cpu, &target);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &new_byte);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(new_byte.q.data_type != DTP_FIXNUM || target.q.data_type != DTP_FIXNUM)) {
            if (!is_numeric_dtp((uint32_t)new_byte.q.data_type) ||
                !is_numeric_dtp((uint32_t)target.q.data_type)) {
                return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_NUMBERS);
            }
            return take_instr_trap2(cpu, opcode, new_byte, target);
        }
        uint64_t mask64 = (size == 32U) ? UINT64_C(0xFFFFFFFF) : ((UINT64_C(1) << size) - 1ULL);
        uint32_t shifted_mask = (uint32_t)(mask64 << pos);
        uint32_t bits = (uint32_t)(((uint64_t)new_byte.q.pointer & mask64) << pos);
        uint32_t res = (target.q.pointer & ~shifted_mask) | (bits & shifted_mask);
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    case OP_CHAR_DPB: {
        uint32_t size = ((instr.immed10_op.immed10 >> 5) & 0x1FU) + 1U;
        uint32_t pos = instr.immed10_op.immed10 & 0x1FU;
        IvoryWord target, new_byte;
        st = ivory_cpu_pop(cpu, &target);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &new_byte);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(new_byte.q.data_type != DTP_FIXNUM || target.q.data_type != DTP_CHARACTER)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_CHAR_FIXNUM);
        }
        uint64_t mask64 = (size == 32U) ? UINT64_C(0xFFFFFFFF) : ((UINT64_C(1) << size) - 1ULL);
        uint32_t shifted_mask = (uint32_t)(mask64 << pos);
        uint32_t bits = (uint32_t)(((uint64_t)new_byte.q.pointer & mask64) << pos);
        uint32_t res = (target.q.pointer & ~shifted_mask) | (bits & shifted_mask);
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, res));
    }

    /* Arithmetic ops */
    case OP_ADD:
    case OP_SUB:
        return exec_binary_arith(cpu, instr, false);

    case OP_MULTIPLY:
    case OP_QUOTIENT:
    case OP_CEILING:
    case OP_FLOOR:
    case OP_TRUNCATE:
    case OP_ROUND:
    case OP_REMAINDER:
    case OP_RATIONAL_QUOTIENT:
    case OP_MIN:
    case OP_MAX:
        return exec_binary_arith(cpu, instr, true);

    case OP_UNARY_MINUS: {
        IvoryWord arg;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        uint32_t dtp = (uint32_t)arg.q.data_type;
        if (ISA_LIKELY(dtp == DTP_FIXNUM)) {
            if (ISA_UNLIKELY(arg.fixnum.value == INT32_MIN)) {
                return take_arith_trap1(cpu, opcode, arg);
            }
            return ivory_cpu_push(cpu, make_fixnum(-arg.fixnum.value));
        }
        if (ISA_UNLIKELY(!is_numeric_dtp(dtp))) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_ARG1_NUMBER);
        }
        if (dtp == DTP_SINGLE_FLOAT && (cpu->fp_coprocessor_present & 1U) != 0U) {
            ivory_fpa_write(cpu, 0061U, arg);
            IvoryWord res = ivory_fpa_read(cpu, 0002U);
            if (ISA_UNLIKELY(res.q.data_type != DTP_SINGLE_FLOAT)) {
                return take_arith_trap1(cpu, opcode, arg);
            }
            return ivory_cpu_push(cpu, res);
        }
        return take_arith_trap1(cpu, opcode, arg);
    }

    case OP_INCREMENT:
    case OP_DECREMENT: {
        uint32_t ea = 0U;
        st = ivory_cpu_resolve_address(cpu, instr, &ea);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea, &w);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        uint32_t dtp = (uint32_t)w.q.data_type;
        if (ISA_LIKELY(dtp == DTP_FIXNUM)) {
            if (opcode == OP_INCREMENT) {
                if (ISA_UNLIKELY(w.fixnum.value == INT32_MAX)) {
                    return take_instr_trap1(cpu, opcode,
                                            ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
                }
                w.fixnum.value += 1;
            } else {
                if (ISA_UNLIKELY(w.fixnum.value == INT32_MIN)) {
                    return take_instr_trap1(cpu, opcode,
                                            ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
                }
                w.fixnum.value -= 1;
            }
            return ivory_cpu_write_stack(cpu, ea, w);
        }
        if (ISA_UNLIKELY(!is_numeric_dtp(dtp))) {
            return trap_error(cpu, ea, IVORY_REV4_USTATE_WTA_ARG1_NUMBER);
        }
        return take_instr_trap1(cpu, opcode, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea));
    }

    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE: {
        IvoryWord arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg2);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (ISA_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (ISA_UNLIKELY(arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);
        }
        uint32_t res = (opcode == OP_32_BIT_PLUS)
                           ? (arg1.q.pointer + arg2.q.pointer)
                           : (arg1.q.pointer - arg2.q.pointer);
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    /* Bignum & double-width step ops */
    case OP_MULTIPLY_DOUBLE: {
        IvoryWord arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);
        }
        int64_t prod = (int64_t)arg1.fixnum.value * (int64_t)arg2.fixnum.value;
        uint64_t uprod = (uint64_t)prod;
        st = ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)uprod));
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)(uprod >> 32)));
    }

    case OP_ADD_BIGNUM_STEP: {
        IvoryWord arg3, arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg3);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM ||
            arg3.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_TERN_FIXNUMS);
        }
        uint64_t sum = (uint64_t)arg1.q.pointer + (uint64_t)arg2.q.pointer +
                       (uint64_t)arg3.q.pointer;
        st = ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)sum));
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)(sum >> 32)));
    }

    case OP_SUB_BIGNUM_STEP: {
        IvoryWord arg3, arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg3);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM ||
            arg3.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_TERN_FIXNUMS);
        }
        uint64_t a = (uint64_t)arg1.q.pointer;
        uint64_t sub = (uint64_t)arg2.q.pointer + (uint64_t)arg3.q.pointer;
        uint32_t diff = (uint32_t)(a - sub);
        uint32_t borrow = 0U;
        if (a < sub) {
            borrow = ((a + UINT64_C(0x100000000)) >= sub) ? 1U : 2U;
        }
        st = ivory_cpu_push(cpu, make_fixnum((int32_t)diff));
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)borrow));
    }

    case OP_MULTIPLY_BIGNUM_STEP: {
        IvoryWord arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_BIN_FIXNUMS);
        }
        uint64_t prod = (uint64_t)arg1.q.pointer * (uint64_t)arg2.q.pointer;
        st = ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)prod));
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)(uint32_t)(prod >> 32)));
    }

    case OP_DIVIDE_BIGNUM_STEP: {
        IvoryWord arg3, arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, false, false, &arg3);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_TERN_FIXNUMS);
        }
        if (arg2.q.data_type != DTP_FIXNUM || arg3.q.data_type != DTP_FIXNUM ||
            arg3.q.pointer == 0U) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_BIGNUM_STEP);
        }
        if (ISA_UNLIKELY(arg2.q.pointer >= arg3.q.pointer)) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_DIVIDE_OVERFLOW);
        }
        uint64_t dividend = ((uint64_t)arg2.q.pointer << 32) | (uint64_t)arg1.q.pointer;
        uint64_t divisor = (uint64_t)arg3.q.pointer;
        uint32_t q = (uint32_t)(dividend / divisor);
        uint32_t r = (uint32_t)(dividend % divisor);
        st = ivory_cpu_push(cpu, make_fixnum((int32_t)q));
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, make_fixnum((int32_t)r));
    }

    case OP_LSHC_BIGNUM_STEP: {
        IvoryWord arg3, arg2, arg1;
        st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg3);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &arg1);
        if (st != IVORY_OK) {
            return st;
        }
        if (arg1.q.data_type != DTP_FIXNUM || arg2.q.data_type != DTP_FIXNUM ||
            arg3.q.data_type != DTP_FIXNUM) {
            return trap_error(cpu, cpu->pc.q.pointer, IVORY_REV4_USTATE_WTA_TERN_FIXNUMS);
        }
        uint32_t shift = arg3.q.pointer;
        uint32_t res = 0U;
        if (shift == 0U) {
            res = arg2.q.pointer;
        } else if (shift == 32U) {
            res = arg1.q.pointer;
        } else if (shift < 32U) {
            res = (arg2.q.pointer << shift) | (arg1.q.pointer >> (32U - shift));
        } else {
            uint64_t combined = ((uint64_t)arg2.q.pointer << 32) | (uint64_t)arg1.q.pointer;
            res = (uint32_t)((combined << (shift & 31U)) >> 32);
        }
        cpu->extension_reg = res;
        return ivory_cpu_push(cpu, make_fixnum((int32_t)res));
    }

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }
}
