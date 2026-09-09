//! Lexical variable accessor sub-sub-primitives.
//!
//! Directly based on Alpha VLM macros:
//! - `DoPushLexicalVarN` (ifunlexi.as:11-26)
//! - `DoPopLexicalVarN` (ifunlexi.as:28-43)
//! - `DoMovemLexicalVarN` (ifunlexi.as:45-59)
//! - `compute-lexical-var-address` (imaclexi.lisp:8-19)

use crate::bus::SystemBus;
use crate::subprimitives::frame::FrameSubprimitives;
use ivory_core::address::Address;
use ivory_core::cpu::CpuState;
use ivory_core::types::{DataType, Word};

pub struct LexicalSubprimitives;

impl LexicalSubprimitives {
    /// Compute the memory address of the lexical variable from environment operand and index.
    /// In Genera / Ivory, the lexical environment operand must be a Locative or List.
    #[inline]
    pub fn compute_address(operand: Word, var_idx: u32) -> Result<Address, String> {
        let tag = operand.tag();
        if tag != DataType::List && tag != DataType::Locative {
            return Err(format!(
                "Lexical environment type error: expected List (0o11) or Locative (0o07), found tag {:?} ({:?})",
                tag, operand
            ));
        }
        let base = FrameSubprimitives::resolve_target_address(operand.data());
        Ok(base + var_idx)
    }

    /// PushLexicalVarN: reads lexical variable at `env[var_idx]` and pushes it to stack.
    pub fn push_lexical_var(
        state: &mut CpuState,
        bus: &mut SystemBus,
        operand: Word,
        var_idx: u32,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let addr = Self::compute_address(operand, var_idx)?;
        let val = bus.read_word(addr);
        state.sp = state.sp + 1;
        bus.write_word(state.sp, val);
        state.tos = val;

        if trace_ssp {
            eprintln!(
                "[SSP:LEXICAL] PushLexicalVar{} env={:?} addr={:?} -> {:?}",
                var_idx, operand, addr, val
            );
        }

        Ok(())
    }

    /// PopLexicalVarN: pops value from stack and stores it into `env[var_idx]`.
    pub fn pop_lexical_var(
        state: &mut CpuState,
        bus: &mut SystemBus,
        operand: Word,
        var_idx: u32,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let addr = Self::compute_address(operand, var_idx)?;
        let val = bus.read_word(state.sp);
        state.sp = Address(state.sp.as_u32().saturating_sub(1));
        state.tos = bus.read_word(state.sp);
        bus.write_word(addr, val);

        if trace_ssp {
            eprintln!(
                "[SSP:LEXICAL] PopLexicalVar{} env={:?} addr={:?} <- {:?}",
                var_idx, operand, addr, val
            );
        }

        Ok(())
    }

    /// MovemLexicalVarN: stores current TOS into `env[var_idx]` without popping.
    pub fn movem_lexical_var(
        state: &CpuState,
        bus: &mut SystemBus,
        operand: Word,
        var_idx: u32,
        trace_ssp: bool,
    ) -> Result<(), String> {
        let addr = Self::compute_address(operand, var_idx)?;
        bus.write_word(addr, state.tos);

        if trace_ssp {
            eprintln!(
                "[SSP:LEXICAL] MovemLexicalVar{} env={:?} addr={:?} <- TOS {:?}",
                var_idx, operand, addr, state.tos
            );
        }

        Ok(())
    }
}
