//! Symbolics Ivory CPU hardware execution engine.

use crate::bus::SystemBus;
use ivory_core::cpu::{CpuState, Phase};
use ivory_core::instruction::HalfwordInstruction;

pub struct IvoryCpu {
    pub state: CpuState,
}

impl Default for IvoryCpu {
    fn default() -> Self {
        Self::new()
    }
}

impl IvoryCpu {
    pub fn new() -> Self {
        Self {
            state: CpuState::new(),
        }
    }

    /// Perform a hardware reset: PC initialized to octal 777400100 (Even).
    pub fn reset(&mut self) {
        self.state.reset();
        tracing::info!("Ivory CPU reset: PC set to {}", self.state.pc);
    }

    /// Single-step one halfword instruction from memory bus.
    pub fn step(&mut self, bus: &mut SystemBus) -> Result<(), String> {
        if self.state.halted {
            return Err("CPU is halted".to_string());
        }

        let current_pc = self.state.pc;
        let word = bus.read_word(current_pc.address);

        // Fetch halfword instruction depending on phase
        let (inst, next_phase) = match current_pc.phase {
            Phase::Even => {
                let halfword = word.even_halfword();
                (HalfwordInstruction::from_raw(halfword as u32), Phase::Odd)
            }
            Phase::Odd => {
                let halfword = word.odd_halfword();
                (HalfwordInstruction::from_raw(halfword as u32), Phase::Even)
            }
        };

        // Advance PC
        match next_phase {
            Phase::Odd => self.state.pc.phase = Phase::Odd,
            Phase::Even => {
                self.state.pc.phase = Phase::Even;
                self.state.pc.address = self.state.pc.address + 1;
            }
        }

        self.state.cycle_count += 1;
        tracing::trace!("Executed cycle {}: PC={} inst={:?}", self.state.cycle_count, current_pc, inst);

        Ok(())
    }
}
