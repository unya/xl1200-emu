//! Call frame creation, function dispatch, and frame unwinding sub-sub-primitives.
//!
//! Directly based on Alpha VLM macros:
//! - `push-frame` (fcallmac.lisp:34-54)
//! - `start-call-dispatch` (fcallmac.lisp:57-155)
//! - `finish-call-guts` (fcallmac.lisp:198-252)
//! - `abandon-frame-simple` / `DoReturnSingle` (fcallmac.lisp:615-690, ifuncom1.as:119-180)

use crate::bus::SystemBus;
use crate::registers::{reg, InternalRegisters};
use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};

pub struct FrameSubprimitives;

impl FrameSubprimitives {
    /// Resolve raw address to 27-bit physical or boot ROM unmapped space.
    #[inline]
    pub fn resolve_target_address(raw_data: u32) -> Address {
        crate::cpu::IvoryCpu::resolve_target_address(raw_data)
    }

    /// Push a call frame header onto the stack (Alpha VLM `push-frame`).
    ///
    /// Stack frame header layout:
    /// - `FP + 0`: Continuation (`saved_cont`, CDR code Jump)
    /// - `FP + 1`: Control Register (`saved_control`, CDR code Jump, tag Fixnum)
    /// - `FP + 2`: Extra Argument (if provided, e.g. lexical environment)
    pub fn push_frame(
        state: &mut CpuState,
        registers: &mut InternalRegisters,
        bus: &mut SystemBus,
        ret_pc: Pc,
        extra_arg: Option<Word>,
        trace_ssp: bool,
    ) {
        let current_cont = registers.read(reg::CONTINUATION).unwrap_or_else(|| {
            let ret_tag = if ret_pc.phase == Phase::Even {
                DataType::EvenPc
            } else {
                DataType::OddPc
            };
            Word::new(CdrCode::Jump, ret_tag, ret_pc.address.as_u32())
        });
        // Force CDR code 3 (Jump) on saved continuation
        let saved_cont = Word::new(CdrCode::Jump, current_cont.tag(), current_cont.data());
        let saved_control = state.control;

        // FP + 0: Continuation
        state.sp = state.sp + 1;
        bus.write_word(state.sp, saved_cont);

        // FP + 1: Saved Control Register (CDR code Jump, tag Fixnum)
        state.sp = state.sp + 1;
        bus.write_word(state.sp, Word::new(CdrCode::Jump, DataType::Fixnum, saved_control));

        // Update control register in state
        state.control |= 1 << 22; // cr.call-started

        if let Some(extra) = extra_arg {
            state.control |= 1 << 8; // cr.extra-argument
            state.sp = state.sp + 1;
            bus.write_word(state.sp, extra);
            state.tos = extra;
            if trace_ssp {
                eprintln!(
                    "[SSP:FRAME] push_frame with extra_arg={:?} SP={:?}",
                    extra, state.sp
                );
            }
        } else {
            state.control &= !(1 << 8); // clear cr.extra-argument
            state.tos = Word::new(CdrCode::Jump, DataType::Fixnum, saved_control);
            if trace_ssp {
                eprintln!(
                    "[SSP:FRAME] push_frame without extra_arg SP={:?}",
                    state.sp
                );
            }
        }

        registers.write(
            reg::CONTROL_REGISTER,
            Word::new(CdrCode::Next, DataType::Fixnum, state.control),
        );
    }

    /// Dispatch StartCall (Alpha VLM `start-call-dispatch`).
    /// Resolves function entry, pushes call frame (including closure extra args),
    /// and sets callee target in `CONTINUATION` register.
    pub fn start_call(
        state: &mut CpuState,
        registers: &mut InternalRegisters,
        bus: &mut SystemBus,
        fn_val: Word,
        ret_pc: Pc,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let (target_addr, phase, extra_arg) = match fn_val.tag() {
            DataType::CompiledFunction => {
                let target = Self::resolve_target_address(fn_val.data());
                (target, Phase::Even, None)
            }
            DataType::EvenPc => {
                let target = Self::resolve_target_address(fn_val.data());
                (target, Phase::Even, None)
            }
            DataType::OddPc => {
                let target = Self::resolve_target_address(fn_val.data());
                (target, Phase::Odd, None)
            }
            DataType::LexicalClosure => {
                let closure_addr = Self::resolve_target_address(fn_val.data());
                let env_word = bus.read_word(closure_addr);
                let fn_word = bus.read_word(closure_addr + 1);

                if trace_ssp {
                    eprintln!(
                        "[SSP:FRAME] StartCall LexicalClosure at {:?}: env={:?}, fn={:?}",
                        closure_addr, env_word, fn_word
                    );
                }

                let target = Self::resolve_target_address(fn_word.data());
                let phase = if fn_word.tag() == DataType::OddPc {
                    Phase::Odd
                } else {
                    Phase::Even
                };
                (target, phase, Some(env_word))
            }
            DataType::Symbol => {
                let sym_addr = Self::resolve_target_address(fn_val.data());
                let fn_cell = bus.read_word(sym_addr + 2);
                if trace_ssp {
                    eprintln!(
                        "[SSP:FRAME] StartCall Symbol at {:?}: fn_cell={:?}",
                        sym_addr, fn_cell
                    );
                }
                match fn_cell.tag() {
                    DataType::CompiledFunction => (Self::resolve_target_address(fn_cell.data()), Phase::Even, None),
                    DataType::EvenPc => (Self::resolve_target_address(fn_cell.data()), Phase::Even, None),
                    DataType::OddPc => (Self::resolve_target_address(fn_cell.data()), Phase::Odd, None),
                    DataType::LexicalClosure => {
                        let closure_addr = Self::resolve_target_address(fn_cell.data());
                        let env_word = bus.read_word(closure_addr);
                        let inner_fn = bus.read_word(closure_addr + 1);
                        let target = Self::resolve_target_address(inner_fn.data());
                        let phase = if inner_fn.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                        (target, phase, Some(env_word))
                    }
                    DataType::GenericFunction => {
                        let trap_base = 0xF804_0000u32;
                        let vec_addr = Self::resolve_target_address(trap_base + 0o5114); // %GENERIC-DISPATCH-TRAP-VECTOR
                        let trap_entry = bus.read_word(vec_addr);
                        if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::OddPc || trap_entry.tag() == DataType::CompiledFunction {
                            let target = Self::resolve_target_address(trap_entry.data());
                            let phase = if trap_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                            (target, phase, Some(fn_cell))
                        } else {
                            return Err(format!(
                                "call-indirect-non-callable-target: uninitialized generic dispatch trap vector at {:?} for symbol {:?} (tag={:?})",
                                vec_addr, fn_val, trap_entry.tag()
                            ));
                        }
                    }
                    DataType::Instance => {
                        let trap_base = 0xF804_0000u32;
                        let vec_addr = Self::resolve_target_address(trap_base + 0o5116); // %MESSAGE-DISPATCH-TRAP-VECTOR
                        let trap_entry = bus.read_word(vec_addr);
                        if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::OddPc || trap_entry.tag() == DataType::CompiledFunction {
                            let target = Self::resolve_target_address(trap_entry.data());
                            let phase = if trap_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                            (target, phase, Some(fn_cell))
                        } else {
                            return Err(format!(
                                "call-indirect-non-callable-target: uninitialized message dispatch trap vector at {:?} for symbol {:?} (tag={:?})",
                                vec_addr, fn_val, trap_entry.tag()
                            ));
                        }
                    }
                    _ => {
                        // Reconcile with Alpha VLM fcallmac.lisp:114-155 (start-call-escape on unbound symbol / non-callable cell)
                        // and Genera 8.3 istack.lisp:470-520 (start-call-values OTHERWISE branch).
                        // Read trap vector from TRAP_VECTOR_BASE (0xF804_0000) + %INTERPRETER-FUNCTION-VECTOR (0o4400) + tag.
                        let trap_base = 0xF804_0000u32;
                        let vec_vma = trap_base + 0o4400 + (fn_cell.tag_bits() as u32);
                        let vec_pma = Self::resolve_target_address(vec_vma);
                        let trap_entry = bus.read_word(vec_pma);
                        let extra = Word::new(CdrCode::Next, fn_cell.tag(), fn_cell.data());
                        if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::OddPc || trap_entry.tag() == DataType::CompiledFunction {
                            let target = Self::resolve_target_address(trap_entry.data());
                            let phase = if trap_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                            (target, phase, Some(extra))
                        } else {
                            // Check FEP mode trap vector register if available
                            let fep_vec_word = registers.read(crate::registers::reg::FEP_MODE_TRAP_VECTOR);
                            let fep_vec_addr = fep_vec_word.map(|w| w.data()).unwrap_or(0xf804_0a47);
                            let fep_entry = bus.read_word(Self::resolve_target_address(fep_vec_addr));
                            if fep_entry.tag() == DataType::EvenPc || fep_entry.tag() == DataType::OddPc || fep_entry.tag() == DataType::CompiledFunction {
                                let target = Self::resolve_target_address(fep_entry.data());
                                let phase = if fep_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                                (target, phase, Some(extra))
                            } else {
                                return Err(format!(
                                    "call-indirect-non-callable-target: unbound symbol {:?} function cell {:?} with uninitialized trap vector at {:?} (trap_entry tag={:?}, fep_entry tag={:?})",
                                    fn_val, fn_cell, vec_vma, trap_entry.tag(), fep_entry.tag()
                                ));
                            }
                        }
                    }
                }
            }
            DataType::GenericFunction => {
                let trap_base = 0xF804_0000u32;
                let vec_addr = Self::resolve_target_address(trap_base + 0o5114); // %GENERIC-DISPATCH-TRAP-VECTOR
                let trap_entry = bus.read_word(vec_addr);
                let (target, phase) = if trap_entry.tag() == DataType::OddPc {
                    (Self::resolve_target_address(trap_entry.data()), Phase::Odd)
                } else if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::CompiledFunction {
                    (Self::resolve_target_address(trap_entry.data()), Phase::Even)
                } else {
                    return Err(format!(
                        "call-indirect-non-callable-target: uninitialized generic dispatch trap vector at {:?}",
                        vec_addr
                    ));
                };
                (target, phase, Some(fn_val))
            }
            DataType::Instance => {
                let trap_base = 0xF804_0000u32;
                let vec_addr = Self::resolve_target_address(trap_base + 0o5116); // %MESSAGE-DISPATCH-TRAP-VECTOR
                let trap_entry = bus.read_word(vec_addr);
                let (target, phase) = if trap_entry.tag() == DataType::OddPc {
                    (Self::resolve_target_address(trap_entry.data()), Phase::Odd)
                } else if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::CompiledFunction {
                    (Self::resolve_target_address(trap_entry.data()), Phase::Even)
                } else {
                    return Err(format!(
                        "call-indirect-non-callable-target: uninitialized message dispatch trap vector at {:?}",
                        vec_addr
                    ));
                };
                (target, phase, Some(fn_val))
            }
            _other => {
                let trap_base = 0xF804_0000u32;
                let vec_vma = trap_base + 0o4400 + (fn_val.tag_bits() as u32);
                let vec_pma = Self::resolve_target_address(vec_vma);
                let trap_entry = bus.read_word(vec_pma);
                let extra = Word::new(CdrCode::Next, fn_val.tag(), fn_val.data());
                if trap_entry.tag() == DataType::EvenPc || trap_entry.tag() == DataType::OddPc || trap_entry.tag() == DataType::CompiledFunction {
                    let target = Self::resolve_target_address(trap_entry.data());
                    let phase = if trap_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                    (target, phase, Some(extra))
                } else {
                    let fep_vec_word = registers.read(crate::registers::reg::FEP_MODE_TRAP_VECTOR);
                    let fep_vec_addr = fep_vec_word.map(|w| w.data()).unwrap_or(0xf804_0a47);
                    let fep_entry = bus.read_word(Self::resolve_target_address(fep_vec_addr));
                    if fep_entry.tag() == DataType::EvenPc || fep_entry.tag() == DataType::OddPc || fep_entry.tag() == DataType::CompiledFunction {
                        let target = Self::resolve_target_address(fep_entry.data());
                        let phase = if fep_entry.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                        (target, phase, Some(extra))
                    } else {
                        return Err(format!(
                            "call-indirect-non-callable-target: non-callable function tag {:?} ({:?}) with uninitialized trap vector at {:?} (trap_entry tag={:?}, fep_vec={:?} tag={:?})",
                            fn_val.tag(), fn_val, vec_vma, trap_entry.tag(), fep_vec_addr, fep_entry.tag()
                        ));
                    }
                }
            }
        };

        // Push frame header (and extra_arg if closure)
        Self::push_frame(state, registers, bus, ret_pc, extra_arg, trace_ssp);

        // Callee target goes into CONTINUATION register
        let phase_tag = if phase == Phase::Odd {
            DataType::OddPc
        } else {
            DataType::EvenPc
        };
        registers.write(
            reg::CONTINUATION,
            Word::new(CdrCode::Next, phase_tag, target_addr.0),
        );

        if trace_ssp {
            eprintln!(
                "[SSP:FRAME] StartCall completed -> target={:?} phase={:?}",
                target_addr, phase
            );
        }

        Ok(())
    }

    /// Complete function invocation (Alpha VLM `finish-call-guts`).
    /// Computes callee FP and LP, updates control register, and branches to callee PC.
    pub fn finish_call(
        state: &mut CpuState,
        registers: &mut InternalRegisters,
        _bus: &mut SystemBus,
        n_args_plus_1: u32,
        val_disp: u32,
        is_apply: bool,
        return_pc: Pc,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let extra_arg = if (state.control & (1 << 8)) != 0 { 1 } else { 0 };
        let new_fp = Address(state.sp.as_u32().saturating_sub(n_args_plus_1 + extra_arg));
        let new_lp = if is_apply { state.sp } else { state.sp + 1 };
        let arg_size = new_lp.as_u32().saturating_sub(new_fp.as_u32());
        let caller_frame_size = new_fp.as_u32().saturating_sub(state.fp.as_u32());

        let mut new_control = state.control & !(
            (1 << 17) // ControlApply
            | (0x7 << 24) // ControlCleanupBits
            | (1 << 8) // ControlExtraArgument
            | (1 << 22) // ControlCallStarted
            | 0xFF // ControlArgumentSize
            | (0x3 << 18) // ControlValueDisposition
            | (0xFF << 9) // ControlCallerFrameSize
        );
        if is_apply {
            new_control |= 1 << 17;
        }
        new_control |= arg_size & 0xFF;
        new_control |= (val_disp & 0x3) << 18;
        new_control |= (caller_frame_size & 0xFF) << 9;

        let callee_target = registers.read(reg::CONTINUATION).unwrap_or_default();
        let phase = if callee_target.tag() == DataType::OddPc {
            Phase::Odd
        } else {
            Phase::Even
        };
        let target_addr = Address(callee_target.data());

        // Save caller's return address in CONTINUATION register
        let ret_tag = if return_pc.phase == Phase::Odd {
            DataType::OddPc
        } else {
            DataType::EvenPc
        };
        registers.write(
            reg::CONTINUATION,
            Word::new(CdrCode::Next, ret_tag, return_pc.address.as_u32()),
        );

        state.fp = new_fp;
        state.lp = new_lp;
        state.control = new_control;
        registers.write(
            reg::CONTROL_REGISTER,
            Word::new(CdrCode::Next, DataType::Fixnum, new_control),
        );
        state.pc = Pc::new(target_addr, phase);

        if trace_ssp {
            eprintln!(
                "[SSP:FRAME] FinishCall -> callee={:?} phase={:?} new_fp={:?} new_lp={:?} cr=0x{:08X}",
                target_addr, phase, new_fp, new_lp, new_control
            );
        }

        Ok(())
    }

    /// Return from current frame (Alpha VLM `abandon-frame-simple` / `DoReturnSingle`).
    pub fn return_single(
        state: &mut CpuState,
        registers: &mut InternalRegisters,
        bus: &mut SystemBus,
        ret_val: Word,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let current_ret_val = ret_val;

        loop {
            let val_disp = (state.control >> 18) & 0x3;
            let ret_cont = bus.read_word(state.fp);
            let control_reg_word = bus.read_word(state.fp + 1);
            let caller_frame_size = (state.control >> 9) & 0xFF;

            if val_disp == 2 {
                // ValueDispositionReturn: Tail-call return pass-through.
                // In Alpha VLM: if arg4 == 0 (disposition == Return), skip PC restoration,
                // restore caller continuation, unwind frame, push TOS value, and retry ReturnSingle in caller.
                registers.write(reg::CONTINUATION, ret_cont);

                let caller_fp = if state.fp.as_u32() >= caller_frame_size {
                    Address(state.fp.as_u32() - caller_frame_size)
                } else {
                    Address(0)
                };

                state.sp = Address(state.fp.as_u32().saturating_sub(1));
                state.fp = caller_fp;
                state.control = control_reg_word.data();
                registers.write(reg::CONTROL_REGISTER, control_reg_word);

                let arg_size = control_reg_word.data() & 0xFF;
                state.lp = Address(state.fp.as_u32() + arg_size);

                // Push current_ret_val to caller stack so it is available on TOS
                state.sp = state.sp + 1;
                bus.write_word(state.sp, current_ret_val);
                state.tos = current_ret_val;

                if trace_ssp {
                    eprintln!(
                        "[SSP:FRAME] return_single tail-return pass-through to caller_fp={:?} caller_lp={:?} val={:?}",
                        state.fp, state.lp, current_ret_val
                    );
                }

                if state.fp.as_u32() == 0 {
                    break;
                }

                // Re-evaluate return with caller's frame and disposition!
                continue;
            }

            // Normal return (val_disp != 2):
            // Restore PC from CONTINUATION register (set by caller's FinishCall)
            let cont = registers.read(reg::CONTINUATION).unwrap_or(ret_cont);
            let phase = if cont.tag() == DataType::OddPc {
                Phase::Odd
            } else {
                Phase::Even
            };
            state.pc = Pc::new(Address(cont.data()), phase);

            // Restore caller's continuation from saved FP[0]
            registers.write(reg::CONTINUATION, ret_cont);

            let caller_fp = if state.fp.as_u32() >= caller_frame_size {
                Address(state.fp.as_u32() - caller_frame_size)
            } else {
                Address(0)
            };

            state.sp = Address(state.fp.as_u32().saturating_sub(1));
            state.fp = caller_fp;
            state.control = control_reg_word.data();
            registers.write(reg::CONTROL_REGISTER, control_reg_word);

            let arg_size = control_reg_word.data() & 0xFF;
            state.lp = Address(state.fp.as_u32() + arg_size);

            match val_disp {
                0 => {
                    // ValueDispositionEffect: discard, reload TOS
                    state.tos = bus.read_word(state.sp);
                }
                1 => {
                    // ValueDispositionValue: push single value
                    state.sp = state.sp + 1;
                    bus.write_word(state.sp, current_ret_val);
                    state.tos = current_ret_val;
                }
                3 => {
                    // ValueDispositionMultiple: push value and count Fixnum(1)
                    state.sp = state.sp + 1;
                    bus.write_word(state.sp, current_ret_val);
                    state.sp = state.sp + 1;
                    let count_word = Word::new(CdrCode::Next, DataType::Fixnum, 1);
                    bus.write_word(state.sp, count_word);
                    state.tos = count_word;
                }
                _ => unreachable!(),
            }

            if trace_ssp {
                eprintln!(
                    "[SSP:FRAME] return_single completed: returned to PC={:?} caller_fp={:?} val_disp={}",
                    state.pc, state.fp, val_disp
                );
            }

            break;
        }

        Ok(())
    }
}
