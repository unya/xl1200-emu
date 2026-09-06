//! Internal register and stack manipulation subprimitives.

use crate::bus::SystemBus;
use crate::registers::InternalRegisters;
use ivory_core::address::Address;
use ivory_core::cpu::CpuState;
use ivory_core::types::Word;

/// Subprimitives for accessing CPU internal register files and stack frames.
pub struct RegisterSubprimitives;

impl RegisterSubprimitives {
    /// Read an internal special-purpose register (SPR).
    #[inline(always)]
    pub fn read_spr(registers: &InternalRegisters, reg_no: u32) -> Option<Word> {
        registers.read(reg_no)
    }

    /// Write an internal special-purpose register (SPR).
    #[inline(always)]
    pub fn write_spr(registers: &mut InternalRegisters, reg_no: u32, word: Word) -> bool {
        registers.write(reg_no, word)
    }

    /// Push a 40-bit word onto the execution stack.
    #[inline(always)]
    pub fn stack_push(state: &mut CpuState, bus: &mut SystemBus, word: Word) {
        state.sp = state.sp + 1;
        bus.write_word(state.sp, word);
    }

    /// Pop a 40-bit word from the execution stack.
    #[inline(always)]
    pub fn stack_pop(state: &mut CpuState, bus: &SystemBus) -> Word {
        let val = bus.read_word(state.sp);
        state.sp = Address(state.sp.as_u32().saturating_sub(1));
        val
    }

    /// Peek the top of the execution stack without popping.
    #[inline(always)]
    pub fn stack_top(state: &CpuState, bus: &SystemBus) -> Word {
        bus.read_word(state.sp)
    }
}
