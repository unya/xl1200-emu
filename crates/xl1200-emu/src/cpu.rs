//! Symbolics Ivory CPU hardware execution engine.

use crate::bus::SystemBus;
use crate::registers::InternalRegisters;
use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Phase};
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{CdrCode, DataType, Word};

pub struct IvoryCpu {
    pub state: CpuState,
    pub registers: InternalRegisters,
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
            registers: InternalRegisters::new(),
        }
    }

    /// Perform a hardware reset: PC initialized to octal 777400100 (Even).
    pub fn reset(&mut self) {
        self.state.reset();
        self.registers = InternalRegisters::new();
        self.registers.continuation = Word::new(CdrCode::Next, DataType::EvenPc, self.state.pc.address.as_u32());
        tracing::info!("Ivory CPU reset: PC set to {}", self.state.pc);
    }

    /// Synchronize CPU state pointers with internal registers.
    pub fn sync_registers_from_state(&mut self) {
        self.registers.fp = Word::new(CdrCode::Next, DataType::Locative, self.state.fp.as_u32());
        self.registers.lp = Word::new(CdrCode::Next, DataType::Locative, self.state.lp.as_u32());
        self.registers.sp = Word::new(CdrCode::Next, DataType::Locative, self.state.sp.as_u32());
        self.registers.control = Word::new(CdrCode::Next, DataType::Fixnum, self.state.control);
        self.registers.tos = self.state.tos;
    }

    /// Synchronize CPU state pointers from internal registers.
    pub fn sync_state_from_registers(&mut self) {
        self.state.fp = Address(self.registers.fp.data());
        self.state.lp = Address(self.registers.lp.data());
        self.state.sp = Address(self.registers.sp.data());
        self.state.control = self.registers.control.data();
        self.state.tos = self.registers.tos;
    }

    /// Push a word onto the control stack in memory.
    pub fn push_stack(&mut self, bus: &mut SystemBus, word: Word) {
        self.state.sp = self.state.sp + 1;
        self.state.tos = word;
        bus.write_word(self.state.sp, word);
        self.sync_registers_from_state();
    }

    /// Pop a word from the control stack in memory.
    pub fn pop_stack(&mut self, bus: &mut SystemBus) -> Word {
        let val = bus.read_word(self.state.sp);
        if self.state.sp.as_u32() > 0 {
            self.state.sp = self.state.sp - 1;
            self.state.tos = bus.read_word(self.state.sp);
        }
        self.sync_registers_from_state();
        val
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

        self.execute_instruction(inst, bus)?;
        self.state.cycle_count += 1;

        Ok(())
    }

    /// Execute a decoded halfword instruction.
    pub fn execute_instruction(&mut self, inst: HalfwordInstruction, bus: &mut SystemBus) -> Result<(), String> {
        let raw = inst.raw;
        let inst_10 = raw >> 8;
        let op_idx = (inst_10 >> 2) as u16;

        match op_idx {
            // NoOp (0o0056)
            0o0056 => {}

            // Halt (0o0057)
            0o0057 => {
                self.state.halted = true;
                tracing::info!("Ivory CPU halted by instruction at cycle {}", self.state.cycle_count);
            }

            // ReadInternalRegister (0o0154 = 108)
            0o0154 => {
                let regno = (raw & 0x3FF) as u32;
                if let Some(val) = self.registers.read(regno) {
                    self.push_stack(bus, val);
                } else {
                    return Err(format!("Read from undefined internal register {:#o}", regno));
                }
            }

            // WriteInternalRegister (0o0155 = 109)
            0o0155 => {
                let regno = (raw & 0x3FF) as u32;
                let val = self.pop_stack(bus);
                if !self.registers.write(regno, val) {
                    tracing::warn!("Write to read-only register {:#o} ignored", regno);
                }
                self.sync_state_from_registers();
            }

            _ => {
                // Fall through for yet-unimplemented instructions during early boot
                tracing::trace!("Unimplemented opcode {:#o} ({})", op_idx, op_idx);
            }
        }

        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::registers::reg;
    use ivory_rom::RomImage;

    #[test]
    fn test_cpu_reset_and_registers() {
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        assert_eq!(cpu.state.pc.address, Address::RESET_PC);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // Continuation register initialized to reset address
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(cont.data(), Address::RESET_PC.as_u32());
    }

    #[test]
    fn test_read_write_internal_register_instructions() {
        let mut cpu = IvoryCpu::new();
        cpu.reset();
        let mut bus = SystemBus::new(RomImage::empty());

        // Preload FP with a known value
        cpu.registers.write(reg::FP, Word::new(CdrCode::Next, DataType::Locative, 0x54321));

        // Execute ReadInternalRegister for FP (opcode 0o0154, 10-bit reg 0o0001)
        let read_fp_inst = HalfwordInstruction::from_raw(((0o0154 as u32) << 10) | reg::FP);
        cpu.execute_instruction(read_fp_inst, &mut bus).expect("Execute ReadInternalRegister should succeed");

        assert_eq!(cpu.state.tos.data(), 0x54321);
        assert_eq!(cpu.state.tos.tag(), DataType::Locative);

        // Now execute WriteInternalRegister to SP using the TOS value
        let write_sp_inst = HalfwordInstruction::from_raw(((0o0155 as u32) << 10) | reg::SP);
        cpu.execute_instruction(write_sp_inst, &mut bus).expect("Execute WriteInternalRegister should succeed");

        let sp_val = cpu.registers.read(reg::SP).unwrap();
        assert_eq!(sp_val.data(), 0x54321);
    }
}
