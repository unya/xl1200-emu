/*
 * SPDX-License-Identifier: MIT
 *
 * isa_sys.c — Symbolics Ivory System, BAR Block, Memory & Subprimitive ISA
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - docs/hardware-reference/{01,02}
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 *   - genera-original/sys.sct/i-sys/{sysdef.lisp,block-functions.lisp,float.lisp}
 */

#include "ivory_emu.h"

#define IVORY_CANONICAL_NIL_VMA UINT32_C(0xF8041200)
#define IVORY_CANONICAL_T_VMA   UINT32_C(0xF8041208)
#define IVORY_COPROC_CLOCK_REG  01002U

static IvoryWord make_nil(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
}

static IvoryWord make_t(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, IVORY_CANONICAL_T_VMA);
}

static IvoryStatus sys_mem_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                IvoryMemCycle cycle, IvoryWord *out, uint32_t *resolved_vma) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }

    /*
     * %MEMORY-READ, %MEMORY-READ-ADDRESS, and %BLOCK-N-READ* legally accept write
     * cycle types (DATA_WRITE=1, BIND_WRITE=3, BIND_WRITE_NO_MONITOR=5) to perform
     * Table-13 forwarding-pointer resolution without DTP_NULL or transport traps
     * (e.g. FOLLOW-CELL-FORWARDING in sys/iprim.lisp:409-413).
     */
    if (cycle == IVORY_MEM_DATA_WRITE ||
        cycle == IVORY_MEM_BIND_WRITE ||
        cycle == IVORY_MEM_BIND_WRITE_NO_MONITOR) {
        uint32_t cur_vma = vma;
        IvoryDataType cur_dtp = addr_dtp;
        for (uint32_t hop = 0U; hop < IVORY_EMU_MAX_INDIRECTIONS; hop++) {
            IvoryWord word;
            IvoryStatus st = ivory_mem_cycle_read(cpu, cur_vma, cur_dtp,
                                                  IVORY_MEM_RAW_READ, &word, NULL);
            if (st != IVORY_OK) {
                return st;
            }
            cpu->memory_data = word;
            switch ((IvoryDataType)word.q.data_type) {
            case DTP_HEADER_P:
            case DTP_HEADER_I:
            case DTP_GC_FORWARD:
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                                           IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
            case DTP_HEADER_FORWARD:
            case DTP_ELEMENT_FORWARD:
            case DTP_ONE_Q_FORWARD:
                cur_vma = (uint32_t)word.q.pointer;
                cur_dtp = DTP_LOCATIVE;
                continue;
            case DTP_EXTERNAL_VALUE_CELL_POINTER:
                if (cycle == IVORY_MEM_DATA_WRITE) {
                    cur_vma = (uint32_t)word.q.pointer;
                    cur_dtp = DTP_LOCATIVE;
                    continue;
                }
                break;
            case DTP_MONITOR_FORWARD:
                if (cycle == IVORY_MEM_BIND_WRITE_NO_MONITOR) {
                    cur_vma = (uint32_t)word.q.pointer;
                    cur_dtp = DTP_LOCATIVE;
                    continue;
                }
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_MONITOR, cur_vma,
                                           (uint32_t)cycle, false);
            default:
                break;
            }
            if (resolved_vma) {
                *resolved_vma = cur_vma;
            }
            *out = word;
            return IVORY_OK;
        }
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                                   IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
    }

    return ivory_mem_cycle_read(cpu, vma, addr_dtp, cycle, out, resolved_vma);
}

static IvoryStatus sys_mem_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord val, uint32_t *resolved_vma) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }
    return ivory_mem_cycle_write(cpu, vma, addr_dtp, cycle, val, resolved_vma);
}

static bool sys_is_pointer_type(IvoryDataType dtp) {
    switch (dtp) {
    case DTP_NULL:
    case DTP_MONITOR_FORWARD:
    case DTP_HEADER_P:
    case DTP_EXTERNAL_VALUE_CELL_POINTER:
    case DTP_ONE_Q_FORWARD:
    case DTP_HEADER_FORWARD:
    case DTP_ELEMENT_FORWARD:
    case DTP_DOUBLE_FLOAT:
    case DTP_BIGNUM:
    case DTP_BIG_RATIO:
    case DTP_COMPLEX:
    case DTP_SPARE_NUMBER:
    case DTP_INSTANCE:
    case DTP_LIST_INSTANCE:
    case DTP_ARRAY_INSTANCE:
    case DTP_STRING_INSTANCE:
    case DTP_NIL:
    case DTP_LIST:
    case DTP_ARRAY:
    case DTP_STRING:
    case DTP_SYMBOL:
    case DTP_LOCATIVE:
    case DTP_LEXICAL_CLOSURE:
    case DTP_DYNAMIC_CLOSURE:
    case DTP_COMPILED_FUNCTION:
    case DTP_GENERIC_FUNCTION:
    case DTP_SPARE_POINTER_1:
    case DTP_SPARE_POINTER_2:
    case DTP_BOUND_LOCATION:
    case DTP_LOGIC_VARIABLE:
    case DTP_EVEN_PC:
    case DTP_ODD_PC:
    case DTP_CALL_COMPILED_EVEN:
    case DTP_CALL_COMPILED_ODD:
    case DTP_CALL_INDIRECT:
    case DTP_CALL_GENERIC:
    case DTP_CALL_COMPILED_EVEN_PREFETCH:
    case DTP_CALL_COMPILED_ODD_PREFETCH:
    case DTP_CALL_INDIRECT_PREFETCH:
    case DTP_CALL_GENERIC_PREFETCH:
        return true;
    default:
        return false;
    }
}

static IvoryStatus exec_block_read_common(IvoryCpu *cpu, uint32_t bar_idx, uint32_t imm,
                                          bool shift, bool test) {
    IvoryMemCycle cycle = (IvoryMemCycle)((imm >> 6) & 0x0FU);
    bool fixnum_only = ((imm >> 5) & 1U) != 0U;
    bool set_cdr_next = ((imm >> 4) & 1U) != 0U;
    bool no_increment = ((imm >> 2) & 1U) != 0U;

    uint32_t bar_vma = (uint32_t)cpu->bar[bar_idx].q.pointer;
    IvoryDataType bar_dtp = (IvoryDataType)cpu->bar[bar_idx].q.data_type;

    IvoryWord word;
    uint32_t resolved_vma = bar_vma;
    IvoryStatus st = sys_mem_read(cpu, bar_vma, bar_dtp, cycle, &word, &resolved_vma);
    if (st != IVORY_OK) {
        return st;
    }

    if (fixnum_only && word.q.data_type != DTP_FIXNUM) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, resolved_vma,
                                   IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
    }

    if (test) {
        /*
         * Apply :set-cdr-next before ALU condition evaluation so
         * %ALU-CONDITION-RESULT-CDR-LOW (017) sees the masked CDR code
         * (Internals.pdf p. 1098, gc/igc.lisp:559).
         */
        if (set_cdr_next) {
            word.q.cdr_code = IVORY_CDR_NEXT;
        }
        /* Stack holds: [SP-1] = target_pc, [SP] = operand2 */
        IvoryWord op2 = ivory_cpu_tos(cpu);
        IvoryAluResult ar;
        ivory_alu_eval_op(cpu, word, op2, &ar);
        bool passed = ivory_alu_eval_condition(cpu, word, op2, &ar);
        if (passed) {
            IvoryWord target_pc;
            st = ivory_cpu_read_stack(cpu, (uint32_t)cpu->sp.q.pointer - 1U, &target_pc);
            if (st != IVORY_OK) {
                return st;
            }
            if (target_pc.q.data_type != DTP_EVEN_PC && target_pc.q.data_type != DTP_ODD_PC) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                           IVORY_REV4_USTATE_WTA_ARG1_PC, false);
            }
            ivory_alu_commit_side_effects(cpu, &ar);
            cpu->bar[bar_idx].q.pointer = resolved_vma;
            target_pc.q.cdr_code = IVORY_CDR_NEXT;
            cpu->pc = target_pc;
            return IVORY_OK;
        }
        ivory_alu_commit_side_effects(cpu, &ar);
        cpu->bar[bar_idx].q.pointer = resolved_vma + (no_increment ? 0U : 1U);
        return IVORY_OK;
    }

    cpu->bar[bar_idx].q.pointer = resolved_vma + (no_increment ? 0U : 1U);

    if (shift) {
        uint32_t r = cpu->alu_ctrl.bits.byte_r;
        uint32_t s = cpu->alu_ctrl.bits.byte_s;
        uint32_t raw_u32 = (uint32_t)word.q.pointer;
        uint32_t rot = (r == 0U) ? raw_u32 : ((raw_u32 << r) | (raw_u32 >> (32U - r)));
        uint32_t latch_bits = 31U - s;
        uint32_t latch_mask = (latch_bits >= 32U) ? UINT32_MAX : ((1U << latch_bits) - 1U);
        uint32_t combined = (rot & ~latch_mask) | (cpu->extension_reg & latch_mask);
        cpu->extension_reg = rot;
        word.q.pointer = combined;
        if (fixnum_only) {
            word.q.data_type = DTP_FIXNUM;
        }
    }

    if (set_cdr_next) {
        word.q.cdr_code = IVORY_CDR_NEXT;
    }

    return ivory_cpu_push(cpu, word);
}

IvoryStatus ivory_isa_exec_sys(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint8_t op = (uint8_t)instr.stack_op.opcode;

    switch (op) {
    case OP_NO_OP:
        return IVORY_OK;

    case OP_HALT:
    case OP_HACK: {
        if (op == OP_HALT &&
            cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP &&
            (uint32_t)cpu->pc.q.pointer >= IVORY_BOOT_SPY_HALT_VMA &&
            (uint32_t)cpu->pc.q.pointer < (IVORY_BOOT_SPY_HALT_VMA + IVORY_BOOT_SPY_HALT_WORDS)) {
            cpu->halted = true;
            return IVORY_HALTED;
        }
        uint32_t vec_vma =
            (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP)
                ? (uint32_t)cpu->scratchpad[IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS - 01000].q.pointer
                : (IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)IVORY_TRAP_INSTR_EXCEPTION_BASE + (uint32_t)op);
        IvoryWord vec_entry;
        if (cpu->mem && ivory_mem_peek_vma(cpu, vec_vma, &vec_entry, NULL)) {
            IvoryDataType dtp = (IvoryDataType)vec_entry.q.data_type;
            if (dtp == DTP_EVEN_PC || dtp == DTP_ODD_PC || dtp == DTP_COMPILED_FUNCTION) {
                return ivory_cpu_take_trap(cpu,
                                           (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                                           (uint32_t)cpu->pc.q.pointer, 0U, true);
            }
        }
        cpu->halted = true;
        return IVORY_HALTED;
    }

    case OP_PROC_BREAKPOINT:
        return ivory_cpu_take_trap(cpu,
                                   (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                                   (uint32_t)cpu->pc.q.pointer, 0U, true);

    case OP_CHECK_PREEMPT_REQUEST:
        if ((cpu->preempt_reg & 0x02U) != 0U) {
            cpu->preempt_reg |= 0x01U;
        }
        return IVORY_OK;

    case OP_READ_INTERNAL_REGISTER: {
        IvoryWord reg_val;
        IvoryStatus st = ivory_cpu_read_internal_reg(cpu, (uint16_t)instr.immed10_op.immed10, &reg_val);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(cpu, reg_val);
    }

    case OP_WRITE_INTERNAL_REGISTER: {
        IvoryWord val;
        IvoryStatus st = ivory_cpu_pop(cpu, &val);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_write_internal_reg(cpu, (uint16_t)instr.immed10_op.immed10, val);
    }

    case OP_COPROCESSOR_READ: {
        uint32_t reg = instr.immed10_op.immed10;
        if (reg == IVORY_COPROC_CLOCK_REG) {
            return ivory_cpu_push(
                cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->microsecond_clock));
        }
        return ivory_cpu_push(cpu, ivory_fpa_read(cpu, reg));
    }

    case OP_COPROCESSOR_WRITE: {
        IvoryWord val;
        IvoryStatus st = ivory_cpu_pop(cpu, &val);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t reg = instr.immed10_op.immed10;
        if (reg == IVORY_COPROC_CLOCK_REG) {
            cpu->microsecond_clock = (uint32_t)val.q.pointer;
        } else {
            ivory_fpa_write(cpu, reg, val);
        }
        return IVORY_OK;
    }

    case OP_BLOCK_0_WRITE:
    case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE:
    case OP_BLOCK_3_WRITE: {
        uint32_t bar_idx = op & 3U;
        IvoryWord val;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &val);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t bar_vma = (uint32_t)cpu->bar[bar_idx].q.pointer;
        IvoryDataType bar_dtp = (IvoryDataType)cpu->bar[bar_idx].q.data_type;
        st = sys_mem_write(cpu, bar_vma, bar_dtp, IVORY_MEM_RAW_READ, val, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->bar[bar_idx].q.pointer = bar_vma + 1U;
        return IVORY_OK;
    }

    case OP_BLOCK_0_READ:
    case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ:
    case OP_BLOCK_3_READ:
        return exec_block_read_common(cpu, op & 3U, instr.immed10_op.immed10, false, false);

    case OP_BLOCK_0_READ_SHIFT:
    case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT:
    case OP_BLOCK_3_READ_SHIFT:
        return exec_block_read_common(cpu, op & 3U, instr.immed10_op.immed10, true, false);

    case OP_BLOCK_0_READ_TEST:
    case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST:
    case OP_BLOCK_3_READ_TEST:
        return exec_block_read_common(cpu, op & 3U, instr.immed10_op.immed10, false, true);

    case OP_BLOCK_0_READ_ALU:
    case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU:
    case OP_BLOCK_3_READ_ALU: {
        uint32_t bar_idx = op & 3U;
        uint32_t ea_vma = 0U;
        IvoryStatus st = ivory_cpu_resolve_address(cpu, instr, &ea_vma);
        if (st != IVORY_OK) {
            return st;
        }
        /*
         * OP1 = memory word at BAR, OP2 = stack word at ea_vma
         * (Internals.pdf p. 1091, block-functions.lisp:309-347 %BLOCK-INCREMENT).
         */
        IvoryWord op1, op2;
        st = ivory_cpu_read_stack(cpu, ea_vma, &op2);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t bar_vma = (uint32_t)cpu->bar[bar_idx].q.pointer;
        IvoryDataType bar_dtp = (IvoryDataType)cpu->bar[bar_idx].q.data_type;
        uint32_t resolved_vma = bar_vma;
        st = sys_mem_read(cpu, bar_vma, bar_dtp, IVORY_MEM_DATA_READ, &op1, &resolved_vma);
        if (st != IVORY_OK) {
            return st;
        }
        if (op1.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, resolved_vma,
                                       IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
        }
        if (op2.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, ea_vma,
                                       IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, false);
        }

        IvoryAluResult ar;
        ivory_alu_eval_op(cpu, op1, op2, &ar);
        bool cond_met = ivory_alu_eval_condition(cpu, op1, op2, &ar);
        if (cpu->alu_ctrl.bits.enable_condition_exception != 0U && cond_met) {
            IvoryWord loc = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, ea_vma);
            return ivory_cpu_take_trap_args(
                cpu, (IvoryTrapVector)(IVORY_TRAP_INSTR_EXCEPTION_BASE + op),
                (uint32_t)cpu->pc.q.pointer, 0U, true, &loc, 1U);
        }

        IvoryWord out = (cpu->alu_ctrl.bits.output_condition != 0U)
                            ? (cond_met ? make_t() : make_nil())
                            : ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, ar.res);
        out.q.cdr_code = op2.q.cdr_code;
        st = ivory_cpu_write_stack(cpu, ea_vma, out);
        if (st != IVORY_OK) {
            return st;
        }
        ivory_alu_commit_side_effects(cpu, &ar);
        cpu->bar[bar_idx].q.pointer = resolved_vma + 1U;
        return IVORY_OK;
    }

    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS: {
        IvoryWord addr;
        IvoryStatus st = ivory_cpu_pop(cpu, &addr);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t imm = instr.immed10_op.immed10;
        IvoryMemCycle cycle = (IvoryMemCycle)((imm >> 6) & 0x0FU);
        bool fixnum_only = ((imm >> 5) & 1U) != 0U;
        bool set_cdr_next = ((imm >> 4) & 1U) != 0U;

        IvoryWord word;
        uint32_t resolved_vma = (uint32_t)addr.q.pointer;
        st = sys_mem_read(cpu, (uint32_t)addr.q.pointer, (IvoryDataType)addr.q.data_type,
                          cycle, &word, &resolved_vma);
        if (st != IVORY_OK) {
            return st;
        }
        if (fixnum_only && word.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, resolved_vma,
                                       IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
        }
        if (op == OP_MEMORY_READ_ADDRESS) {
            IvoryWord res = addr;
            res.q.pointer = resolved_vma;
            res.q.cdr_code = set_cdr_next ? IVORY_CDR_NEXT : word.q.cdr_code;
            return ivory_cpu_push(cpu, res);
        }
        if (set_cdr_next) {
            word.q.cdr_code = IVORY_CDR_NEXT;
        }
        return ivory_cpu_push(cpu, word);
    }

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS: {
        IvoryWord val, addr;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &val);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &addr);
        if (st != IVORY_OK) {
            return st;
        }
        if (op == OP_P_STORE_CONTENTS) {
            IvoryWord cur;
            st = sys_mem_read(cpu, (uint32_t)addr.q.pointer, (IvoryDataType)addr.q.data_type,
                              IVORY_MEM_RAW_READ, &cur, NULL);
            if (st != IVORY_OK) {
                return st;
            }
            val.q.cdr_code = cur.q.cdr_code;
        }
        return sys_mem_write(cpu, (uint32_t)addr.q.pointer, (IvoryDataType)addr.q.data_type,
                             IVORY_MEM_RAW_READ, val, NULL);
    }

    case OP_P_LDB:
    case OP_P_TAG_LDB: {
        IvoryWord ptr;
        IvoryStatus st = ivory_cpu_pop(cpu, &ptr);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord word;
        st = sys_mem_read(cpu, (uint32_t)ptr.q.pointer, (IvoryDataType)ptr.q.data_type,
                          IVORY_MEM_RAW_READ, &word, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t imm = instr.immed10_op.immed10;
        uint32_t rot = imm & 0x1FU;
        uint32_t size = ((imm >> 5) & 0x1FU) + 1U;
        uint32_t mask = (size >= 32U) ? UINT32_MAX : ((1U << size) - 1U);
        uint32_t src = (op == OP_P_TAG_LDB) ? (uint32_t)word.tagged_u32.tag : (uint32_t)word.q.pointer;
        uint32_t rotated = (rot == 0U) ? src : ((src << rot) | (src >> (32U - rot)));
        uint32_t extracted = rotated & mask;
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, extracted));
    }

    case OP_P_DPB:
    case OP_P_TAG_DPB: {
        IvoryWord ptr, new_byte;
        IvoryStatus st = ivory_cpu_pop(cpu, &ptr);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &new_byte);
        if (st != IVORY_OK) {
            return st;
        }
        if (new_byte.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, false);
        }
        IvoryWord word;
        st = sys_mem_read(cpu, (uint32_t)ptr.q.pointer, (IvoryDataType)ptr.q.data_type,
                          IVORY_MEM_RAW_READ, &word, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t imm = instr.immed10_op.immed10;
        uint32_t pos = imm & 0x1FU;
        uint32_t size = ((imm >> 5) & 0x1FU) + 1U;
        uint32_t mask = (size >= 32U) ? UINT32_MAX : ((1U << size) - 1U);
        uint32_t field = ((uint32_t)new_byte.q.pointer & mask) << pos;
        uint32_t shifted_mask = mask << pos;
        if (op == OP_P_TAG_DPB) {
            word.tagged_u32.tag = (uint8_t)(((uint32_t)word.tagged_u32.tag & ~shifted_mask) | field);
        } else {
            word.q.pointer = ((uint32_t)word.q.pointer & ~shifted_mask) | field;
        }
        return sys_mem_write(cpu, (uint32_t)ptr.q.pointer, (IvoryDataType)ptr.q.data_type,
                             IVORY_MEM_RAW_READ, word, NULL);
    }

    case OP_TAG: {
        IvoryWord arg;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        return ivory_cpu_push(
            cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)arg.tagged_u32.tag));
    }

    case OP_STORE_CONDITIONAL: {
        IvoryWord new_val, old_val, addr;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &new_val);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &old_val);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &addr);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord cur;
        uint32_t resolved_vma = (uint32_t)addr.q.pointer;
        st = sys_mem_read(cpu, (uint32_t)addr.q.pointer, (IvoryDataType)addr.q.data_type,
                          IVORY_MEM_DATA_READ, &cur, &resolved_vma);
        if (st != IVORY_OK) {
            return st;
        }
        if (cur.q.data_type == old_val.q.data_type && cur.q.pointer == old_val.q.pointer) {
            st = sys_mem_write(cpu, resolved_vma, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                               new_val, NULL);
            if (st != IVORY_OK) {
                return st;
            }
            return ivory_cpu_push(cpu, make_t());
        }
        return ivory_cpu_push(cpu, make_nil());
    }

    case OP_EPHEMERALP: {
        IvoryWord arg;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &arg);
        if (st != IVORY_OK) {
            return st;
        }
        bool is_eph = sys_is_pointer_type((IvoryDataType)arg.q.data_type) &&
                      (((uint32_t)arg.q.pointer >> 27) == 0U);
        return ivory_cpu_push(cpu, is_eph ? make_t() : make_nil());
    }

    case OP_POINTER_PLUS: {
        IvoryWord offset, ptr;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &offset);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &ptr);
        if (st != IVORY_OK) {
            return st;
        }
        ptr.q.pointer = (uint32_t)ptr.q.pointer + (uint32_t)offset.q.pointer;
        ptr.q.cdr_code = IVORY_CDR_NEXT;
        return ivory_cpu_push(cpu, ptr);
    }

    case OP_POINTER_DIFFERENCE: {
        IvoryWord ptr2, ptr1;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &ptr2);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &ptr1);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t diff = (uint32_t)ptr1.q.pointer - (uint32_t)ptr2.q.pointer;
        return ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, diff));
    }

    case OP_POINTER_INCREMENT: {
        uint32_t ea_vma = 0U;
        IvoryStatus st = ivory_cpu_resolve_address(cpu, instr, &ea_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea_vma, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.pointer = (uint32_t)w.q.pointer + 1U;
        return ivory_cpu_write_stack(cpu, ea_vma, w);
    }

    case OP_SET_CDR_CODE_1:
    case OP_SET_CDR_CODE_2: {
        uint32_t ea_vma = 0U;
        IvoryStatus st = ivory_cpu_resolve_address(cpu, instr, &ea_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea_vma, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.cdr_code = (op == OP_SET_CDR_CODE_1) ? IVORY_CDR_NIL : IVORY_CDR_NORMAL;
        return ivory_cpu_write_stack(cpu, ea_vma, w);
    }

    case OP_MERGE_CDR_NO_POP: {
        uint32_t ea_vma = 0U;
        IvoryStatus st = ivory_cpu_resolve_address(cpu, instr, &ea_vma);
        if (st != IVORY_OK) {
            return st;
        }
        IvoryWord w;
        st = ivory_cpu_read_stack(cpu, ea_vma, &w);
        if (st != IVORY_OK) {
            return st;
        }
        w.q.cdr_code = ivory_cpu_tos(cpu).q.cdr_code;
        return ivory_cpu_write_stack(cpu, ea_vma, w);
    }

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }
}
