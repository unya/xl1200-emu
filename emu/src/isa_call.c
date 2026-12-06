/*
 * SPDX-License-Identifier: MIT
 *
 * isa_call.c — Symbolics Ivory Function Calling, Entry, Return, Catch & Binding ISA
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - docs/hardware-reference/{01,02}
 *   - I_Machine/I-Machine_Architecture_Specification.pdf (Chapters 3 & 4)
 *   - genera-original/sys.sct/{i-sys/sysdef.lisp,sys/istack.lisp,sys/iprim.lisp}
 */

#include "ivory_emu.h"

#include <string.h>

#define IVORY_CANONICAL_NIL_VMA UINT32_C(0xF8041200)

static IvoryWord make_nil(void) {
    return ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_CANONICAL_NIL_VMA);
}

static IvoryStatus call_mem_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord *out) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }
    return ivory_mem_cycle_read(cpu, vma, addr_dtp, cycle, out, NULL);
}

static IvoryStatus call_mem_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                  IvoryMemCycle cycle, IvoryWord val) {
    if (!cpu->mem) {
        return IVORY_ERR_BUS_FAULT;
    }
    return ivory_mem_cycle_write(cpu, vma, addr_dtp, cycle, val, NULL);
}

/*
 * Shared two-phase StartCall helper (pre-trap atomic):
 *   1. Resolves callable target (CompiledFunction, Even/OddPC, Symbol,
 *      LexicalClosure, GenericFunction, Instance, or interpreter-function
 *      vector) into locals without mutating stack, CR, or continuation.
 *   2. Once resolved with zero memory faults, pushes (saved_cont, saved_cr)
 *      with CDR_JUMP plus any implicit extra argument, and updates CR and
 *      continuation.
 */
static IvoryStatus start_call_common(IvoryCpu *cpu, IvoryWord callable) {
    IvoryWord next_cont = make_nil();
    IvoryWord extra_word = make_nil();
    bool has_extra = false;
    bool resolved = false;
    IvoryStatus st = IVORY_OK;

    for (uint32_t hops = 0U; hops < IVORY_EMU_MAX_INDIRECTIONS; hops++) {
        IvoryDataType dtp = (IvoryDataType)callable.q.data_type;
        switch (dtp) {
        case DTP_COMPILED_FUNCTION:
            next_cont = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                        (uint32_t)callable.q.pointer);
            has_extra = false;
            resolved = true;
            break;

        case DTP_EVEN_PC:
        case DTP_ODD_PC:
            next_cont = callable;
            next_cont.q.cdr_code = IVORY_CDR_NEXT;
            has_extra = false;
            resolved = true;
            break;

        case DTP_SYMBOL: {
            /* Symbol function cell is at symbol_vma + 2 */
            IvoryWord fn_cell;
            st = call_mem_read(cpu, (uint32_t)callable.q.pointer + 2U, DTP_LOCATIVE,
                               IVORY_MEM_DATA_READ, &fn_cell);
            if (st != IVORY_OK) {
                return st;
            }
            callable = fn_cell;
            continue;
        }

        case DTP_LEXICAL_CLOSURE: {
            uint32_t clos_vma = (uint32_t)callable.q.pointer;
            IvoryWord env_word;
            IvoryWord inner_fn;
            st = call_mem_read(cpu, clos_vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &env_word);
            if (st != IVORY_OK) {
                return st;
            }
            st = call_mem_read(cpu, clos_vma + 1U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &inner_fn);
            if (st != IVORY_OK) {
                return st;
            }
            if (inner_fn.q.data_type == DTP_COMPILED_FUNCTION) {
                extra_word = env_word;
                extra_word.q.cdr_code = IVORY_CDR_NEXT;
                has_extra = true;
                next_cont = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                            (uint32_t)inner_fn.q.pointer);
                resolved = true;
                break;
            }
            IvoryWord interp;
            st = call_mem_read(cpu,
                               IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_INTERPRETER_FN_BASE +
                                   DTP_LEXICAL_CLOSURE,
                               DTP_LOCATIVE, IVORY_MEM_RAW_READ, &interp);
            if (st != IVORY_OK) {
                return st;
            }
            if (interp.q.data_type == DTP_COMPILED_FUNCTION) {
                interp.q.data_type = DTP_EVEN_PC;
            }
            interp.q.cdr_code = IVORY_CDR_NEXT;
            extra_word = callable;
            extra_word.q.cdr_code = IVORY_CDR_NEXT;
            has_extra = true;
            next_cont = interp;
            resolved = true;
            break;
        }

        case DTP_GENERIC_FUNCTION:
            extra_word = callable;
            extra_word.q.cdr_code = IVORY_CDR_NEXT;
            has_extra = true;
            next_cont = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                        IVORY_TRAP_VECTOR_BASE_VMA +
                                            IVORY_TRAP_GENERIC_DISPATCH);
            resolved = true;
            break;

        case DTP_INSTANCE:
            extra_word = callable;
            extra_word.q.cdr_code = IVORY_CDR_NEXT;
            has_extra = true;
            next_cont = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                        IVORY_TRAP_VECTOR_BASE_VMA +
                                            IVORY_TRAP_MESSAGE_DISPATCH);
            resolved = true;
            break;

        default: {
            IvoryWord interp;
            st = call_mem_read(cpu,
                               IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_INTERPRETER_FN_BASE +
                                   (uint32_t)dtp,
                               DTP_LOCATIVE, IVORY_MEM_RAW_READ, &interp);
            if (st != IVORY_OK) {
                return st;
            }
            if (interp.q.data_type == DTP_COMPILED_FUNCTION) {
                interp.q.data_type = DTP_EVEN_PC;
            }
            interp.q.cdr_code = IVORY_CDR_NEXT;
            extra_word = callable;
            extra_word.q.cdr_code = IVORY_CDR_NEXT;
            has_extra = true;
            next_cont = interp;
            resolved = true;
            break;
        }
        }
        if (resolved) {
            break;
        }
    }

    if (!resolved) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)callable.q.pointer,
                                   IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
    }

    IvoryWord saved_cont = cpu->continuation;
    saved_cont.q.cdr_code = IVORY_CDR_JUMP;
    IvoryWord saved_cr = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, cpu->cr.raw);

    st = ivory_cpu_push(cpu, saved_cont);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_push(cpu, saved_cr);
    if (st != IVORY_OK) {
        return st;
    }
    if (has_extra) {
        st = ivory_cpu_push(cpu, extra_word);
        if (st != IVORY_OK) {
            return st;
        }
    }

    cpu->cr.bits.call_started = 1U;
    cpu->cr.bits.extra_argument = has_extra ? 1U : 0U;
    cpu->continuation = next_cont;
    return IVORY_OK;
}

IvoryStatus ivory_isa_exec_fullword_call(IvoryCpu *cpu, IvoryWord call_word) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }

    IvoryDataType dtp = (IvoryDataType)call_word.q.data_type;
    uint32_t target_vma = (uint32_t)call_word.q.pointer;
    IvoryWord callable;

    switch (dtp) {
    case DTP_CALL_COMPILED_EVEN:
    case DTP_CALL_COMPILED_EVEN_PREFETCH:
        callable = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, target_vma);
        break;

    case DTP_CALL_COMPILED_ODD:
    case DTP_CALL_COMPILED_ODD_PREFETCH:
        callable = ivory_make_word(IVORY_CDR_NEXT, DTP_ODD_PC, target_vma);
        break;

    case DTP_CALL_INDIRECT:
    case DTP_CALL_INDIRECT_PREFETCH: {
        IvoryStatus st = call_mem_read(cpu, target_vma, DTP_LOCATIVE,
                                       IVORY_MEM_DATA_READ, &callable);
        if (st != IVORY_OK) {
            return st;
        }
        break;
    }

    case DTP_CALL_GENERIC:
    case DTP_CALL_GENERIC_PREFETCH:
        callable = ivory_make_word(IVORY_CDR_NEXT, DTP_GENERIC_FUNCTION, target_vma);
        break;

    default:
        return IVORY_ERR_ILLEGAL_INSTRUCTION;
    }

    IvoryStatus st = start_call_common(cpu, callable);
    if (st == IVORY_OK) {
        ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)call_word.q.cdr_code, true);
    }
    return st;
}

static IvoryStatus exec_finish_call(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    uint8_t op = (uint8_t)instr.immed10_op.opcode;
    bool is_apply = (op == OP_FINISH_CALL_N_APPLY || op == OP_FINISH_CALL_TOS_APPLY);
    bool is_tos = (op == OP_FINISH_CALL_TOS || op == OP_FINISH_CALL_TOS_APPLY);
    uint32_t disp = (instr.immed10_op.immed10 >> 8) & 3U;

    uint32_t n_args = 0U;
    if (is_tos) {
        IvoryWord n_word;
        IvoryStatus st = ivory_cpu_pop(cpu, &n_word);
        if (st != IVORY_OK) {
            return st;
        }
        if (n_word.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, false);
        }
        n_args = (uint32_t)n_word.q.pointer;
    } else {
        /* FINISH_CALL_N low 8 bits encode (1 + n_args) */
        uint32_t imm8 = instr.immed10_op.immed10 & 0xFFU;
        if (imm8 == 0U) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_I_STAGE_ERROR, false);
        }
        n_args = imm8 - 1U;
    }

    uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
    uint32_t extra = cpu->cr.bits.extra_argument;
    uint32_t new_fp = sp_vma - n_args - extra - 1U;
    uint32_t new_lp = sp_vma + 1U - (is_apply ? 1U : 0U);
    uint32_t old_fp = (uint32_t)cpu->fp.q.pointer;

    IvoryWord callee_pc = cpu->continuation;
    if (callee_pc.q.data_type == DTP_COMPILED_FUNCTION) {
        callee_pc.q.data_type = DTP_EVEN_PC;
    }
    callee_pc.q.cdr_code = IVORY_CDR_NEXT;

    /* Advance PC to compute the caller's return address */
    ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)cpu->current_instruction.q.cdr_code, false);
    cpu->continuation = cpu->pc;

    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_fp);
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_lp);

    cpu->cr.bits.caller_frame_size = (new_fp - old_fp) & 0xFFU;
    cpu->cr.bits.argument_size = (new_lp - new_fp) & 0xFFU;
    cpu->cr.bits.apply = is_apply ? 1U : 0U;
    cpu->cr.bits.value_disposition = disp;
    cpu->cr.bits.extra_argument = 0U;
    cpu->cr.bits.call_started = 0U;
    cpu->cr.bits.cleanup_in_progress = 0U;
    cpu->cr.bits.trap_on_exit = 0U;
    cpu->cr.bits.cleanup_bindings = 0U;
    cpu->cr.bits.cleanup_catch = 0U;

    if (cpu->cr.bits.call_trace) {
        cpu->cr.bits.trace_pending = 1U;
    }

    cpu->pc = callee_pc;

    /*
     * Per I-Machine Architecture Specification p. 255 (PDF p. 281):
     * "If the stack overflows in normal mode, a stack-overflow trap will be
     * taken after the end of the finish-call instruction before executing the
     * first instruction of the target function."
     * Commit the completed finish-call SP to macro_sp before taking the
     * pre-trap at callee_pc so that:
     *   1. OP_FINISH_CALL_TOS does not un-pop n_args back onto the callee frame,
     *   2. fault_pc and trap-return continuation remain callee_pc (rather than
     *      post_trap advancing callee_pc with the caller's finish-call CDR).
     */
    cpu->macro_sp = cpu->sp;

    /* Check control stack overflow against current mode's limit */
    if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
        uint32_t limit = (uint32_t)cpu->scratchpad[IVORY_REG_CONTROL_STACK_LIMIT - 01000].q.pointer;
        if (limit > 0U && sp_vma > limit) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_STACK_OVERFLOW, sp_vma, 0U, false);
        }
    } else if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EXTRA_STACK) {
        uint32_t extra_limit =
            (uint32_t)cpu->scratchpad[IVORY_REG_CONTROL_STACK_EXTRA_LIMIT - 01000].q.pointer;
        if (extra_limit > 0U && sp_vma > extra_limit) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_STACK_OVERFLOW, sp_vma, 0U, false);
        }
    }

    return IVORY_OK;
}

static IvoryStatus exec_bind_locative_common(IvoryCpu *cpu, IvoryWord loc, bool write_new_val,
                                             IvoryWord new_val) {
    if (loc.q.data_type != DTP_LOCATIVE && loc.q.data_type != DTP_PHYSICAL_ADDRESS) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                   IVORY_REV4_USTATE_WTA_ARG1_LOCATIVE, false);
    }

    uint32_t bsp = (uint32_t)cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer;
    uint32_t bsp_limit =
        (uint32_t)cpu->scratchpad[IVORY_REG_BINDING_STACK_LIMIT - 01000].q.pointer;
    if (bsp_limit > 0U && (bsp + 2U) > bsp_limit) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, bsp + 2U,
                                   IVORY_REV4_USTATE_BINDING_STACK_OVERFLOW, false);
    }

    IvoryWord old_val;
    IvoryStatus st = call_mem_read(cpu, (uint32_t)loc.q.pointer,
                                   (IvoryDataType)loc.q.data_type,
                                   IVORY_MEM_BIND_READ, &old_val);
    if (st != IVORY_OK) {
        return st;
    }

    /* Word 0 at bsp+1: binding-stack-cell (locative + chain_bit = CR.cleanup_bindings in bit 38) */
    IvoryWord cell_entry = loc;
    cell_entry.q.cdr_code = cpu->cr.bits.cleanup_bindings ? 1U : 0U;
    st = call_mem_write(cpu, bsp + 1U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, cell_entry);
    if (st != IVORY_OK) {
        return st;
    }

    /* Word 1 at bsp+2: saved contents of bound cell */
    st = call_mem_write(cpu, bsp + 2U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, old_val);
    if (st != IVORY_OK) {
        return st;
    }

    if (write_new_val) {
        st = call_mem_write(cpu, (uint32_t)loc.q.pointer,
                            (IvoryDataType)loc.q.data_type,
                            IVORY_MEM_BIND_WRITE, new_val);
        if (st != IVORY_OK) {
            return st;
        }
    }

    cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, bsp + 2U);
    cpu->cr.bits.cleanup_bindings = 1U;

    return IVORY_OK;
}

static IvoryStatus exec_unbind_one(IvoryCpu *cpu, bool *chain_bit_out) {
    uint32_t bsp = (uint32_t)cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer;
    IvoryWord cell_entry;
    IvoryWord old_val;

    IvoryStatus st = call_mem_read(cpu, bsp - 1U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &cell_entry);
    if (st != IVORY_OK) {
        return st;
    }
    st = call_mem_read(cpu, bsp, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &old_val);
    if (st != IVORY_OK) {
        return st;
    }

    st = call_mem_write(cpu, (uint32_t)cell_entry.q.pointer, DTP_LOCATIVE,
                        IVORY_MEM_BIND_WRITE, old_val);
    if (st != IVORY_OK) {
        return st;
    }

    bool chain = (cell_entry.q.cdr_code & 1U) != 0U;
    cpu->cr.bits.cleanup_bindings = chain ? 1U : 0U;
    cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, bsp - 2U);
    if (chain_bit_out) {
        *chain_bit_out = chain;
    }
    return IVORY_OK;
}

static IvoryStatus restore_binding_stack_to(IvoryCpu *cpu, uint32_t target_bsp) {
    uint32_t cur_bsp =
        (uint32_t)cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer;
    if (cur_bsp == target_bsp) {
        return IVORY_OK;
    }
    while ((uint32_t)cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000].q.pointer >
           target_bsp) {
        if (!cpu->cr.bits.cleanup_bindings) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_BINDING_STACK_UNDERFLOW, false);
        }
        IvoryStatus st = exec_unbind_one(cpu, NULL);
        if (st != IVORY_OK) {
            return st;
        }
    }
    if (cpu->preempt_reg & 0x02U) {
        cpu->preempt_reg |= 0x01U;
    }
    return IVORY_OK;
}

static IvoryStatus exec_catch_close(IvoryCpu *cpu, bool from_return) {
    IvoryWord cb_ptr = cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000];
    if (cb_ptr.q.data_type == DTP_NIL || cb_ptr.q.data_type == DTP_NULL) {
        cpu->cr.bits.cleanup_catch = 0U;
        return IVORY_OK;
    }
    uint32_t cb_vma = (uint32_t)cb_ptr.q.pointer;
    IvoryWord cb_pc, cb_bsp, cb_prev;

    IvoryStatus r0 = (cpu->mem && cb_vma < cpu->stack_cache_lower_bound)
                         ? call_mem_read(cpu, cb_vma, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &cb_pc)
                         : ivory_cpu_read_stack(cpu, cb_vma, &cb_pc);
    IvoryStatus r1 = (cpu->mem && (cb_vma + 1U) < cpu->stack_cache_lower_bound)
                         ? call_mem_read(cpu, cb_vma + 1U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &cb_bsp)
                         : ivory_cpu_read_stack(cpu, cb_vma + 1U, &cb_bsp);
    IvoryStatus r2 = (cpu->mem && (cb_vma + 2U) < cpu->stack_cache_lower_bound)
                         ? call_mem_read(cpu, cb_vma + 2U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &cb_prev)
                         : ivory_cpu_read_stack(cpu, cb_vma + 2U, &cb_prev);
    if (r0 != IVORY_OK || r1 != IVORY_OK || r2 != IVORY_OK) {
        return IVORY_ERR_STACK_UNDERFLOW;
    }

    IvoryStatus st = restore_binding_stack_to(cpu, (uint32_t)cb_bsp.q.pointer);
    if (st != IVORY_OK) {
        return st;
    }

    /* Restore catch_block_list, cleanup_catch (<38>), and extra_argument (<39>) */
    cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000] = cb_prev;
    cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000].q.cdr_code = IVORY_CDR_NEXT;
    cpu->cr.bits.cleanup_catch = (cb_prev.q.cdr_code & 1U) ? 1U : 0U;
    cpu->cr.bits.extra_argument = (cb_prev.q.cdr_code & 2U) ? 1U : 0U;

    bool is_unwind_protect = (cb_bsp.q.cdr_code & 1U) != 0U;
    if (is_unwind_protect) {
        if (!from_return) {
            ivory_cpu_advance_pc_sequential(cpu, (IvoryCdrCode)cpu->current_instruction.q.cdr_code,
                                            false);
        }
        IvoryWord ret_pc = cpu->pc;
        /* Bit 39 = 1, Bit 38 = old cleanup_in_progress */
        ret_pc.q.cdr_code = (uint8_t)(2U | (cpu->cr.bits.cleanup_in_progress ? 1U : 0U));
        st = ivory_cpu_push(cpu, ret_pc);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->cr.bits.cleanup_in_progress = 1U;
        cb_pc.q.cdr_code = IVORY_CDR_NEXT;
        cpu->pc = cb_pc;
    }
    return IVORY_OK;
}

/*
 * Performs frame cleanup before returning.
 * Returns IVORY_OK if ready to tear down frame, IVORY_TRAP_TAKEN if diverted to
 * unwind-protect cleanup handler or trap-on-exit error trap.
 */
static IvoryStatus perform_frame_cleanup(IvoryCpu *cpu, bool *diverted) {
    *diverted = false;
    while (cpu->cr.bits.cleanup_catch || cpu->cr.bits.cleanup_bindings || cpu->cr.bits.trap_on_exit) {
        if (cpu->cr.bits.cleanup_catch) {
            IvoryWord old_pc = cpu->pc;
            IvoryStatus st = exec_catch_close(cpu, true);
            if (st != IVORY_OK) {
                return st;
            }
            if (cpu->pc.raw != old_pc.raw) {
                *diverted = true;
                return IVORY_OK;
            }
            continue;
        }
        if (cpu->cr.bits.cleanup_bindings) {
            bool chain = true;
            while (chain) {
                IvoryStatus st = exec_unbind_one(cpu, &chain);
                if (st != IVORY_OK) {
                    return st;
                }
            }
            if (cpu->preempt_reg & 0x02U) {
                cpu->preempt_reg |= 0x01U;
            }
            continue;
        }
        if (cpu->cr.bits.trap_on_exit) {
            /*
             * Per I-Machine Architecture Specification pp. 268-271 (PDF pp. 302-305)
             * and genera-original/sys.sct/debugger/itrap-dispatch.lisp:
             * Leave CR.trap_on_exit = 1 in the saved CR at trap_fp + 1 so
             * HANDLE-TRAP-ON-EXIT can inspect and clear it; ivory_cpu_take_trap()
             * clears trap_on_exit in the active trap handler CR.
             */
            *diverted = true;
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_TRAP_ON_EXIT_MICROSTATE, false);
        }
    }
    return IVORY_OK;
}

static IvoryStatus restore_caller_frame(IvoryCpu *cpu, IvoryWord *next_pc_out, uint32_t *disp_out) {
    uint32_t fp_vma = (uint32_t)cpu->fp.q.pointer;
    IvoryWord fp0, fp1;
    IvoryStatus st = ivory_cpu_read_stack(cpu, fp_vma, &fp0);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_read_stack(cpu, fp_vma + 1U, &fp1);
    if (st != IVORY_OK) {
        return st;
    }

    *next_pc_out = cpu->continuation;
    *disp_out = cpu->cr.bits.value_disposition;

    uint32_t caller_frame_size = cpu->cr.bits.caller_frame_size;
    uint32_t new_fp = fp_vma - caller_frame_size;
    uint32_t new_sp = fp_vma - 1U;

    cpu->continuation = fp0;
    cpu->continuation.q.cdr_code = IVORY_CDR_NEXT;
    cpu->cr.raw = (uint32_t)fp1.q.pointer;
    cpu->fp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_fp);
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_fp + cpu->cr.bits.argument_size);
    cpu->sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, new_sp);

    if (new_fp < cpu->stack_cache_lower_bound) {
        /* Ensure caller's frame words are back in stack cache (cap at CONTROL-STACK-MAX-FRAME-SIZE = 112) */
        uint32_t fill_to = new_fp;
        if ((uint32_t)(new_sp - fill_to) >= 112U) {
            fill_to = new_sp - 111U;
        }
        uint32_t loaded = 0U;
        for (uint32_t addr = cpu->stack_cache_lower_bound; addr > fill_to; addr--) {
            uint32_t load_vma = addr - 1U;
            IvoryWord w = make_nil();
            if (cpu->mem) {
                st = call_mem_read(cpu, load_vma, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &w);
                if (st != IVORY_OK) {
                    cpu->stack_cache_overflow_limit -= loaded;
                    return st;
                }
            }
            cpu->stack_cache_lower_bound = load_vma;
            cpu->stack_cache[load_vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] = w;
            loaded++;
        }
        cpu->stack_cache_overflow_limit -= loaded;
    }
    if ((uint32_t)(new_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE) {
        cpu->scratchpad[0] = cpu->stack_cache[new_sp & (IVORY_EMU_STACK_CACHE_SIZE - 1U)];
    }

    return IVORY_OK;
}

static IvoryStatus exec_return_single(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    uint16_t reg_no = (uint16_t)instr.immed10_op.immed10;
    IvoryWord ret_val;
    IvoryStatus st = ivory_cpu_read_internal_reg(cpu, reg_no, &ret_val);
    if (st != IVORY_OK) {
        return st;
    }
    ret_val.q.cdr_code = IVORY_CDR_NEXT;

    for (;;) {
        bool diverted = false;
        st = perform_frame_cleanup(cpu, &diverted);
        if (st != IVORY_OK) {
            return st;
        }
        if (diverted) {
            return IVORY_OK;
        }

        IvoryWord next_pc;
        uint32_t disp = 0U;
        st = restore_caller_frame(cpu, &next_pc, &disp);
        if (st != IVORY_OK) {
            return st;
        }

        if (disp == IVORY_DISP_EFFECT) {
            cpu->pc = next_pc;
            return IVORY_OK;
        } else if (disp == IVORY_DISP_VALUE) {
            st = ivory_cpu_push(cpu, ret_val);
            if (st != IVORY_OK) {
                return st;
            }
            cpu->pc = next_pc;
            return IVORY_OK;
        } else if (disp == IVORY_DISP_MULTIPLE) {
            st = ivory_cpu_push(cpu, ret_val);
            if (st != IVORY_OK) {
                return st;
            }
            st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U));
            if (st != IVORY_OK) {
                return st;
            }
            cpu->pc = next_pc;
            return IVORY_OK;
        }
        /* IVORY_DISP_RETURN: stage TOS return value on caller frame before caller cleanup */
        if (reg_no == IVORY_REG_TOS) {
            st = ivory_cpu_push(cpu, ret_val);
            if (st != IVORY_OK) {
                return st;
            }
        }
        /* Commit caller frame SP so any pre-trap during caller cleanup preserves staged values */
        cpu->macro_sp = cpu->sp;
    }
}

static IvoryStatus exec_return_multi_common(IvoryCpu *cpu, IvoryHalfwordInstr instr, bool is_kludge) {
    uint32_t count = 0U;
    bool is_sp_pop = false;

    if (instr.stack_op.mode == IVORY_ADDR_IMMEDIATE) {
        count = instr.stack_op.offset;
    } else if (instr.stack_op.mode == IVORY_ADDR_SP && instr.stack_op.offset == 0U) {
        /* Peek count at TOS without popping so unwind-protect diversion keeps ret_pc on TOS */
        is_sp_pop = true;
        IvoryWord count_word = ivory_cpu_tos(cpu);
        if (count_word.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, false);
        }
        count = (uint32_t)count_word.q.pointer;
    } else {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                   IVORY_REV4_USTATE_I_STAGE_ERROR, false);
    }

    if (count > 64U) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                   IVORY_REV4_USTATE_FRAME_OVERFLOW, false);
    }

    IvoryWord vals[64];
    uint32_t values_top_vma = (uint32_t)cpu->sp.q.pointer - (is_sp_pop ? 1U : 0U);
    for (uint32_t i = 0U; i < count; i++) {
        IvoryStatus st = ivory_cpu_read_stack(cpu, values_top_vma - count + 1U + i, &vals[i]);
        if (st != IVORY_OK) {
            return st;
        }
        vals[i].q.cdr_code = IVORY_CDR_NEXT;
    }

    for (;;) {
        bool diverted = false;
        IvoryStatus st = perform_frame_cleanup(cpu, &diverted);
        if (st != IVORY_OK) {
            return st;
        }
        if (diverted) {
            return IVORY_OK;
        }

        IvoryWord next_pc;
        uint32_t disp = 0U;
        st = restore_caller_frame(cpu, &next_pc, &disp);
        if (st != IVORY_OK) {
            return st;
        }

        if (is_kludge) {
            for (uint32_t i = 0U; i < count; i++) {
                st = ivory_cpu_push(cpu, vals[i]);
                if (st != IVORY_OK) {
                    return st;
                }
            }
            cpu->pc = next_pc;
            return IVORY_OK;
        }

        if (disp == IVORY_DISP_EFFECT) {
            cpu->pc = next_pc;
            return IVORY_OK;
        } else if (disp == IVORY_DISP_VALUE) {
            IvoryWord v = (count > 0U) ? vals[0] : make_nil();
            st = ivory_cpu_push(cpu, v);
            if (st != IVORY_OK) {
                return st;
            }
            cpu->pc = next_pc;
            return IVORY_OK;
        } else if (disp == IVORY_DISP_MULTIPLE) {
            for (uint32_t i = 0U; i < count; i++) {
                st = ivory_cpu_push(cpu, vals[i]);
                if (st != IVORY_OK) {
                    return st;
                }
            }
            st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, count));
            if (st != IVORY_OK) {
                return st;
            }
            cpu->pc = next_pc;
            return IVORY_OK;
        }

        /* IVORY_DISP_RETURN: stage values on caller frame before checking caller cleanup */
        for (uint32_t i = 0U; i < count; i++) {
            st = ivory_cpu_push(cpu, vals[i]);
            if (st != IVORY_OK) {
                return st;
            }
        }
        if (is_sp_pop) {
            st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, count));
            if (st != IVORY_OK) {
                return st;
            }
        }
        /* Commit caller frame SP so any pre-trap during caller cleanup preserves staged values */
        cpu->macro_sp = cpu->sp;
    }
}

static IvoryStatus exec_entry(IvoryCpu *cpu, bool rest_accepted) {
    uint32_t min_biased = (uint32_t)cpu->current_instruction.entry_instr.min_args;
    uint32_t max_biased = (uint32_t)cpu->current_instruction.entry_instr.max_args;
    uint32_t nargs_biased = cpu->cr.bits.argument_size;
    bool apply_supplied = (cpu->cr.bits.apply != 0U);
    uint32_t entry_vma = (uint32_t)cpu->pc.q.pointer;

    /*
     * Step 1: If an apply list was supplied and fewer than max_args spread args
     * are on the stack, resolve up to (max_biased - nargs_biased) elements into
     * a local buffer BEFORE mutating the stack, LP, or CR (pre-trap atomic).
     */
    if (apply_supplied && nargs_biased < max_biased) {
        IvoryWord apply_arg = ivory_cpu_tos(cpu);
        uint32_t to_pull = max_biased - nargs_biased;

        if (apply_arg.q.data_type == DTP_NIL) {
            IvoryWord discarded;
            IvoryStatus st = ivory_cpu_pop(cpu, &discarded);
            if (st != IVORY_OK) {
                return st;
            }
            cpu->cr.bits.apply = 0U;
            cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE,
                                      (uint32_t)cpu->sp.q.pointer + 1U);
            apply_supplied = false;
        } else if (apply_arg.q.data_type != DTP_LIST) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_PULL_APPLY_ARGS, 0U, to_pull, false);
        } else {
            IvoryWord pulled_vals[256];
            uint32_t pulled = 0U;
            IvoryWord cur = apply_arg;
            IvoryStatus st = IVORY_OK;

            while (pulled < to_pull && pulled < 256U && cur.q.data_type == DTP_LIST) {
                uint32_t cell_vma = (uint32_t)cur.q.pointer;
                IvoryWord car_val, cdr_val;
                if (!cpu->mem && cell_vma >= cpu->stack_cache_lower_bound &&
                    cell_vma <= (uint32_t)cpu->sp.q.pointer) {
                    st = ivory_cpu_read_stack(cpu, cell_vma, &car_val);
                    if (st != IVORY_OK) {
                        return st;
                    }
                    IvoryCdrCode c = (IvoryCdrCode)car_val.q.cdr_code;
                    car_val.q.cdr_code = IVORY_CDR_NEXT;
                    if (c == IVORY_CDR_NEXT) {
                        cur = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, cell_vma + 1U);
                    } else if (c == IVORY_CDR_NIL) {
                        cur = make_nil();
                    } else if (c == IVORY_CDR_NORMAL) {
                        st = ivory_cpu_read_stack(cpu, cell_vma + 1U, &cur);
                        if (st != IVORY_OK) {
                            return st;
                        }
                        cur.q.cdr_code = IVORY_CDR_NEXT;
                    } else {
                        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cell_vma,
                                                   IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY, false);
                    }
                } else {
                    if (!cpu->mem) {
                        return IVORY_ERR_BUS_FAULT;
                    }
                    /* Resolve DTP_ELEMENT_FORWARD / DTP_HEADER_FORWARD via CDR_READ first
                     * so CDR_NEXT (+1) and CDR_NORMAL (DATA_READ at +1) use resolved_vma. */
                    uint32_t resolved_vma = cell_vma;
                    IvoryWord raw_cell;
                    st = ivory_mem_cycle_read(cpu, cell_vma, DTP_LIST,
                                              IVORY_MEM_CDR_READ, &raw_cell, &resolved_vma);
                    if (st != IVORY_OK) {
                        return st;
                    }
                    st = call_mem_read(cpu, resolved_vma, DTP_LIST,
                                       IVORY_MEM_DATA_READ, &car_val);
                    if (st != IVORY_OK) {
                        return st;
                    }
                    car_val.q.cdr_code = IVORY_CDR_NEXT;
                    IvoryCdrCode c = (IvoryCdrCode)raw_cell.q.cdr_code;
                    if (c == IVORY_CDR_NEXT) {
                        cur = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, resolved_vma + 1U);
                    } else if (c == IVORY_CDR_NIL) {
                        cur = make_nil();
                    } else if (c == IVORY_CDR_NORMAL) {
                        st = call_mem_read(cpu, resolved_vma + 1U, DTP_LIST,
                                           IVORY_MEM_DATA_READ, &cdr_val);
                        if (st != IVORY_OK) {
                            return st;
                        }
                        cdr_val.q.cdr_code = IVORY_CDR_NEXT;
                        cur = cdr_val;
                    } else {
                        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, resolved_vma,
                                                   IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY, false);
                    }
                }
                pulled_vals[pulled++] = car_val;
            }

            /* Non-NIL, non-LIST tail before reaching to_pull: delegate atomically to PULL-APPLY-ARGS trap */
            if (pulled < to_pull && cur.q.data_type != DTP_NIL && cur.q.data_type != DTP_LIST) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_PULL_APPLY_ARGS, 0U, to_pull, false);
            }

            /* All list reads succeeded — commit stack, LP, and CR atomically */
            IvoryWord discarded;
            st = ivory_cpu_pop(cpu, &discarded);
            if (st != IVORY_OK) {
                return st;
            }
            for (uint32_t i = 0U; i < pulled; i++) {
                st = ivory_cpu_push(cpu, pulled_vals[i]);
                if (st != IVORY_OK) {
                    return st;
                }
            }

            cpu->cr.bits.argument_size = (cpu->cr.bits.argument_size + pulled) & 0xFFU;
            if (cur.q.data_type == DTP_NIL) {
                cpu->cr.bits.apply = 0U;
                cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE,
                                          (uint32_t)cpu->sp.q.pointer + 1U);
            } else {
                st = ivory_cpu_push(cpu, cur);
                if (st != IVORY_OK) {
                    return st;
                }
                cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->sp.q.pointer);
            }

            nargs_biased = cpu->cr.bits.argument_size;
            apply_supplied = (cpu->cr.bits.apply != 0U);
        }
    }

    /* Step 2: 4-way Figure-25 argument matchup */
    if (!rest_accepted && !apply_supplied) {
        if (nargs_biased < min_biased) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, entry_vma,
                                       IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS, false);
        }
        if (nargs_biased > max_biased) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, entry_vma,
                                       IVORY_REV4_USTATE_TOO_MANY_ARGUMENTS, false);
        }
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                  entry_vma + 1U + (nargs_biased - min_biased));
        return IVORY_OK;
    }

    if (!rest_accepted && apply_supplied) {
        if (nargs_biased == max_biased && ivory_cpu_tos(cpu).q.data_type == DTP_NIL) {
            IvoryWord dummy;
            IvoryStatus st = ivory_cpu_pop(cpu, &dummy);
            if (st != IVORY_OK) {
                return st;
            }
            cpu->cr.bits.apply = 0U;
            cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE,
                                      (uint32_t)cpu->sp.q.pointer + 1U);
            cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                      entry_vma + 1U + (max_biased - min_biased));
            return IVORY_OK;
        }
        return ivory_cpu_take_trap(
            cpu, IVORY_TRAP_ERROR, entry_vma,
            (nargs_biased < min_biased) ? IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS
                                        : IVORY_REV4_USTATE_TOO_MANY_ARGUMENTS,
            false);
    }

    if (rest_accepted && !apply_supplied) {
        if (nargs_biased < min_biased) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, entry_vma,
                                       IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS, false);
        }
        if (nargs_biased <= max_biased) {
            cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                      entry_vma + 1U + (nargs_biased - min_biased));
            return IVORY_OK;
        }
        /* Push-apply-args: package excess spread args into CDR-coded stack list */
        uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
        IvoryWord last;
        IvoryStatus st = ivory_cpu_read_stack(cpu, sp_vma, &last);
        if (st != IVORY_OK) {
            return st;
        }
        last.q.cdr_code = IVORY_CDR_NIL;
        st = ivory_cpu_write_stack(cpu, sp_vma, last);
        if (st != IVORY_OK) {
            return st;
        }
        uint32_t rest_head = (uint32_t)cpu->fp.q.pointer + max_biased;
        st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, rest_head));
        if (st != IVORY_OK) {
            return st;
        }
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                  entry_vma + 1U + (max_biased - min_biased + 1U));
        return IVORY_OK;
    }

    /* rest_accepted && apply_supplied */
    if (nargs_biased < min_biased) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, entry_vma,
                                   IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS, false);
    }
    if (nargs_biased == max_biased) {
        uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
        IvoryWord tos;
        IvoryStatus st = ivory_cpu_read_stack(cpu, sp_vma, &tos);
        if (st != IVORY_OK) {
            return st;
        }
        tos.q.cdr_code = IVORY_CDR_NIL;
        st = ivory_cpu_write_stack(cpu, sp_vma, tos);
        if (st != IVORY_OK) {
            return st;
        }
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                                  entry_vma + 1U + (max_biased - min_biased + 1U));
        return IVORY_OK;
    }

    /* nargs_biased > max_biased && apply_supplied: push-apply-args with tail */
    uint32_t sp_vma = (uint32_t)cpu->sp.q.pointer;
    IvoryWord last, prev;
    IvoryStatus st = ivory_cpu_read_stack(cpu, sp_vma, &last);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_read_stack(cpu, sp_vma - 1U, &prev);
    if (st != IVORY_OK) {
        return st;
    }
    last.q.cdr_code = IVORY_CDR_NIL;
    prev.q.cdr_code = IVORY_CDR_NORMAL;
    st = ivory_cpu_write_stack(cpu, sp_vma, last);
    if (st != IVORY_OK) {
        return st;
    }
    st = ivory_cpu_write_stack(cpu, sp_vma - 1U, prev);
    if (st != IVORY_OK) {
        return st;
    }

    uint32_t rest_head = (uint32_t)cpu->fp.q.pointer + max_biased;
    st = ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, rest_head));
    if (st != IVORY_OK) {
        return st;
    }
    cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->lp.q.pointer + 1U);
    cpu->cr.bits.argument_size = (cpu->cr.bits.argument_size + 1U) & 0xFFU;
    cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC,
                              entry_vma + 1U + (max_biased - min_biased + 1U));
    return IVORY_OK;
}

IvoryStatus ivory_isa_exec_call(IvoryCpu *cpu, IvoryHalfwordInstr instr) {
    if (!cpu) {
        return IVORY_ERR_INVALID_ARG;
    }

    switch (instr.stack_op.opcode) {
    case OP_START_CALL: {
        IvoryWord callable;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &callable);
        if (st != IVORY_OK) {
            return st;
        }
        return start_call_common(cpu, callable);
    }

    case OP_FINISH_CALL_N:
    case OP_FINISH_CALL_N_APPLY:
    case OP_FINISH_CALL_TOS:
    case OP_FINISH_CALL_TOS_APPLY:
        return exec_finish_call(cpu, instr);

    case OP_ENTRY_REST_ACCEPTED:
        return exec_entry(cpu, true);

    case OP_ENTRY_REST_NOT_ACCEPTED:
        return exec_entry(cpu, false);

    case OP_LOCATE_LOCALS: {
        IvoryStatus st = ivory_cpu_push(
            cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, cpu->cr.bits.argument_size - 2U));
        if (st != IVORY_OK) {
            return st;
        }
        cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->sp.q.pointer - 1U);
        cpu->cr.bits.argument_size =
            ((uint32_t)cpu->lp.q.pointer - (uint32_t)cpu->fp.q.pointer) & 0xFFU;
        return IVORY_OK;
    }

    case OP_RETURN_SINGLE:
        return exec_return_single(cpu, instr);

    case OP_RETURN_MULTIPLE:
        return exec_return_multi_common(cpu, instr, false);

    case OP_RETURN_KLUDGE:
        return exec_return_multi_common(cpu, instr, true);

    case OP_TAKE_VALUES: {
        uint32_t wanted = instr.stack_op.offset;
        IvoryWord cnt_w;
        IvoryStatus st = ivory_cpu_pop(cpu, &cnt_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (cnt_w.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_TAKE_VALUES_TYPE_ERROR, false);
        }
        uint32_t actual = (uint32_t)cnt_w.q.pointer;
        while (actual > wanted) {
            IvoryWord discard;
            st = ivory_cpu_pop(cpu, &discard);
            if (st != IVORY_OK) {
                return st;
            }
            actual--;
        }
        while (actual < wanted) {
            st = ivory_cpu_push(cpu, make_nil());
            if (st != IVORY_OK) {
                return st;
            }
            actual++;
        }
        return IVORY_OK;
    }

    case OP_JUMP: {
        IvoryWord target;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &target);
        if (st != IVORY_OK) {
            return st;
        }
        if (target.q.data_type != DTP_EVEN_PC && target.q.data_type != DTP_ODD_PC) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_WTA_ARG1_PC, false);
        }
        if (target.q.cdr_code & 2U) {
            cpu->cr.bits.cleanup_in_progress = (target.q.cdr_code & 1U) ? 1U : 0U;
        }
        target.q.cdr_code = IVORY_CDR_NEXT;
        cpu->pc = target;
        return IVORY_OK;
    }

    case OP_CATCH_OPEN: {
        uint32_t imm = instr.immed10_op.immed10;
        bool is_unwind_protect = (imm & 1U) != 0U;
        uint32_t disp = (imm >> 6) & 3U;
        uint32_t cb_pc_vma = (uint32_t)cpu->sp.q.pointer; /* catch-block-pc at TOS */

        IvoryWord bsp = cpu->scratchpad[IVORY_REG_BINDING_STACK_POINTER - 01000];
        bsp.q.cdr_code = is_unwind_protect ? 1U : 0U;
        IvoryStatus st = ivory_cpu_push(cpu, bsp);
        if (st != IVORY_OK) {
            return st;
        }

        IvoryWord prev_cb = cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000];
        prev_cb.q.cdr_code = (uint8_t)((cpu->cr.bits.extra_argument ? 2U : 0U) |
                                       (cpu->cr.bits.cleanup_catch ? 1U : 0U));
        st = ivory_cpu_push(cpu, prev_cb);
        if (st != IVORY_OK) {
            return st;
        }

        if (!is_unwind_protect) {
            IvoryWord cont = cpu->continuation;
            cont.q.cdr_code = (uint8_t)disp;
            st = ivory_cpu_push(cpu, cont);
            if (st != IVORY_OK) {
                return st;
            }
        }

        cpu->scratchpad[IVORY_REG_CATCH_BLOCK_LIST - 01000] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, cb_pc_vma);
        cpu->cr.bits.cleanup_catch = 1U;
        return IVORY_OK;
    }

    case OP_CATCH_CLOSE:
        return exec_catch_close(cpu, false);

    case OP_BIND_LOCATIVE: {
        IvoryWord loc;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &loc);
        if (st != IVORY_OK) {
            return st;
        }
        return exec_bind_locative_common(cpu, loc, false, make_nil());
    }

    case OP_BIND_LOCATIVE_TO_VALUE: {
        IvoryWord new_val, loc;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &new_val);
        if (st != IVORY_OK) {
            return st;
        }
        st = ivory_cpu_pop(cpu, &loc);
        if (st != IVORY_OK) {
            return st;
        }
        return exec_bind_locative_common(cpu, loc, true, new_val);
    }

    case OP_UNBIND_N: {
        IvoryWord cnt_w;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, false, false, &cnt_w);
        if (st != IVORY_OK) {
            return st;
        }
        if (cnt_w.q.data_type != DTP_FIXNUM) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                       IVORY_REV4_USTATE_WTA_ARG1_FIXNUM, false);
        }
        uint32_t n = (uint32_t)cnt_w.q.pointer;
        for (uint32_t i = 0U; i < n; i++) {
            if (!cpu->cr.bits.cleanup_bindings) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, (uint32_t)cpu->pc.q.pointer,
                                           IVORY_REV4_USTATE_BINDING_STACK_UNDERFLOW, false);
            }
            st = exec_unbind_one(cpu, NULL);
            if (st != IVORY_OK) {
                return st;
            }
        }
        if (cpu->preempt_reg & 0x02U) {
            cpu->preempt_reg |= 0x01U;
        }
        return IVORY_OK;
    }

    case OP_RESTORE_BINDING_STACK: {
        IvoryWord target_bsp;
        IvoryStatus st = ivory_cpu_resolve_operand(cpu, instr, true, false, &target_bsp);
        if (st != IVORY_OK) {
            return st;
        }
        return restore_binding_stack_to(cpu, (uint32_t)target_bsp.q.pointer);
    }

    default:
        return IVORY_ERR_UNIMPLEMENTED_OPCODE;
    }
}
