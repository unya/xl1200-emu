//! Ivory CPU core: pipeline registers, ALU, and macroinstruction execution engine.

use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::instruction::{op, AddressingMode, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::registers::{reg, InternalRegisters};

/// Ivory CPU hardware execution engine.
pub struct IvoryCpu {
    /// Internal pipeline and hardware state
    pub state: CpuState,
    /// Hardware internal registers
    pub registers: InternalRegisters,
}

impl Default for IvoryCpu {
    fn default() -> Self {
        Self::new()
    }
}

impl IvoryCpu {
    /// Create a new CPU instance.
    pub fn new() -> Self {
        Self {
            state: CpuState::new(),
            registers: InternalRegisters::new(),
        }
    }

    /// Reset CPU to initial hardware power-on state (starts at 0o777400100:even).
    pub fn reset(&mut self) {
        self.state.reset();
        self.registers = InternalRegisters::new();
        self.sync_state_from_registers();
    }

    /// Synchronize CPU register file from current pipeline state.
    pub fn sync_registers_from_state(&mut self) {
        self.registers.write(reg::SP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.sp.as_u32()));
        self.registers.write(reg::FP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.fp.as_u32()));
        self.registers.write(reg::LP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.lp.as_u32()));
        self.registers.write(reg::TOS, self.state.tos);
    }

    /// Synchronize pipeline state from CPU register file.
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

    /// Check if word is Lisp NIL.
    #[inline]
    pub fn is_nil(word: Word) -> bool {
        word.tag() == DataType::Null || word.tag_bits() == 0
    }

    /// Make a canonical Lisp boolean word (Fixnum 1 for true, Null 0 for false).
    #[inline]
    pub fn make_boolean(val: bool) -> Word {
        if val {
            Word::new(CdrCode::Next, DataType::Fixnum, 1)
        } else {
            Word::new(CdrCode::Next, DataType::Null, 0)
        }
    }

    /// Resolve the effective memory address for an operand in FP, LP, or SP mode.
    pub fn get_operand_address(&self, inst: HalfwordInstruction) -> Address {
        match inst.mode {
            AddressingMode::FP => self.state.fp + (inst.offset as u32),
            AddressingMode::LP => self.state.lp + (inst.offset as u32),
            AddressingMode::SP => {
                if inst.offset == 0 {
                    self.state.sp
                } else {
                    let disp = (inst.offset as i32) - 255;
                    let sp_val = self.state.sp.as_u32() as i32;
                    Address((sp_val + disp).max(0) as u32)
                }
            }
            AddressingMode::Immediate => Address(inst.offset as u32),
        }
    }

    /// Read the operand value for an instruction.
    /// If mode is SP and offset == 0, pops the stack!
    pub fn read_operand(&mut self, inst: HalfwordInstruction, bus: &mut SystemBus) -> Word {
        match inst.mode {
            AddressingMode::Immediate => {
                Word::new(CdrCode::Next, DataType::Fixnum, inst.offset as u32)
            }
            AddressingMode::SP if inst.offset == 0 => {
                self.pop_stack(bus)
            }
            _ => {
                let addr = self.get_operand_address(inst);
                bus.read_word(addr)
            }
        }
    }

    /// Write a word to the operand location (e.g. for Pop or Movem).
    pub fn write_operand(&mut self, inst: HalfwordInstruction, val: Word, bus: &mut SystemBus) {
        match inst.mode {
            AddressingMode::Immediate => {
                tracing::warn!("Attempted write to immediate operand {:#04x}", inst.offset);
            }
            AddressingMode::SP if inst.offset == 0 => {
                bus.write_word(self.state.sp, val);
                self.state.tos = val;
            }
            _ => {
                let addr = self.get_operand_address(inst);
                bus.write_word(addr, val);
            }
        }
    }

    /// Apply a signed 10-bit halfword displacement to the program counter.
    pub fn apply_branch(&mut self, inst_pc: Pc, disp: i32) {
        let current_hw = (inst_pc.address.as_u32() << 1) | (if inst_pc.phase == Phase::Odd { 1 } else { 0 });
        let target_hw = (current_hw as i64 + disp as i64) as u32;
        self.state.pc.address = Address(target_hw >> 1);
        self.state.pc.phase = if (target_hw & 1) != 0 { Phase::Odd } else { Phase::Even };
    }

    /// Single-step one halfword instruction from memory bus.
    pub fn step(&mut self, bus: &mut SystemBus) -> Result<(), String> {
        if self.state.halted {
            return Err("CPU is halted".to_string());
        }

        let current_pc = self.state.pc;
        let word = bus.read_word(current_pc.address);

        // Fetch 18-bit halfword instruction depending on phase
        let (inst, next_phase) = match current_pc.phase {
            Phase::Even => (word.even_instruction(), Phase::Odd),
            Phase::Odd => (word.odd_instruction(), Phase::Even),
        };

        // Advance PC to default sequential successor
        match next_phase {
            Phase::Odd => self.state.pc.phase = Phase::Odd,
            Phase::Even => {
                self.state.pc.phase = Phase::Even;
                self.state.pc.address = self.state.pc.address + 1;
            }
        }

        self.execute_instruction(inst, current_pc, bus)?;
        self.state.cycle_count += 1;

        Ok(())
    }

    /// Execute a decoded halfword instruction.
    pub fn execute_instruction(&mut self, inst: HalfwordInstruction, inst_pc: Pc, bus: &mut SystemBus) -> Result<(), String> {
        match inst.opcode {
            // ============================================================
            // Control Flow & System
            // ============================================================
            op::NO_OP => {}

            op::HALT => {
                self.state.halted = true;
                tracing::info!("Ivory CPU halted by instruction at cycle {}", self.state.cycle_count);
            }

            op::CHECK_PREEMPT_REQUEST => {
                // Check if an interrupt or preempt request is pending
            }

            op::READ_INTERNAL_REGISTER => {
                let regno = (inst.raw & 0x3FF) as u32;
                if let Some(val) = self.registers.read(regno) {
                    self.push_stack(bus, val);
                } else {
                    return Err(format!("Read from undefined internal register {:#o}", regno));
                }
            }

            op::WRITE_INTERNAL_REGISTER => {
                let regno = (inst.raw & 0x3FF) as u32;
                let val = self.pop_stack(bus);
                if !self.registers.write(regno, val) {
                    tracing::warn!("Write to read-only register {:#o} ignored", regno);
                }
                self.sync_state_from_registers();
            }

            // ============================================================
            // Data Movement & Stack
            // ============================================================
            op::PUSH => {
                let val = self.read_operand(inst, bus);
                self.push_stack(bus, val);
            }

            op::PUSH_N_NILS => {
                let count = inst.offset as usize;
                for _ in 0..count {
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Null, 0));
                }
            }

            op::PUSH_ADDRESS => {
                let addr = self.get_operand_address(inst);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, addr.as_u32()));
            }

            op::PUSH_ADDRESS_SP_RELATIVE => {
                let disp = (inst.offset as i32) - 255;
                let sp_val = (self.state.sp.as_u32() as i32 + disp).max(0) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, sp_val));
            }

            op::POP => {
                let val = self.pop_stack(bus);
                self.write_operand(inst, val, bus);
            }

            op::MOVEM => {
                let val = self.state.tos;
                self.write_operand(inst, val, bus);
            }

            op::SET_SP_TO_ADDRESS => {
                let addr = self.get_operand_address(inst);
                self.state.sp = addr;
                self.state.tos = bus.read_word(self.state.sp);
                self.sync_registers_from_state();
            }

            op::SET_SP_TO_ADDRESS_SAVE_TOS => {
                let tos = self.state.tos;
                let addr = self.get_operand_address(inst);
                self.state.sp = addr;
                self.push_stack(bus, tos);
            }

            op::PUSH_LEXICAL_VAR_0..=op::PUSH_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::PUSH_LEXICAL_VAR_0) as u32;
                let val = bus.read_word(self.state.fp + var_idx);
                self.push_stack(bus, val);
            }

            op::POP_LEXICAL_VAR_0..=op::POP_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::POP_LEXICAL_VAR_0) as u32;
                let val = self.pop_stack(bus);
                bus.write_word(self.state.fp + var_idx, val);
            }

            op::MOVEM_LEXICAL_VAR_0..=op::MOVEM_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::MOVEM_LEXICAL_VAR_0) as u32;
                bus.write_word(self.state.fp + var_idx, self.state.tos);
            }

            // ============================================================
            // Branching
            // ============================================================
            op::BRANCH => {
                self.apply_branch(inst_pc, inst.branch_displacement());
            }

            op::BRANCH_TRUE | op::BRANCH_TRUE_EXTRA_POP => {
                let cond = !Self::is_nil(self.pop_stack(bus));
                if cond {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_TRUE_NO_POP => {
                let cond = !Self::is_nil(self.state.tos);
                if cond {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_TRUE_ELSE_NO_POP => {
                let cond = !Self::is_nil(self.state.tos);
                if cond {
                    self.pop_stack(bus);
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_FALSE | op::BRANCH_FALSE_EXTRA_POP => {
                let cond = Self::is_nil(self.pop_stack(bus));
                if cond {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_FALSE_NO_POP => {
                let cond = Self::is_nil(self.state.tos);
                if cond {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_FALSE_ELSE_NO_POP => {
                let cond = Self::is_nil(self.state.tos);
                if cond {
                    self.pop_stack(bus);
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::LOOP_DECREMENT_TOS => {
                let count = (self.state.tos.data() as i32) - 1;
                self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, count as u32);
                bus.write_word(self.state.sp, self.state.tos);
                if count > 0 {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::JUMP => {
                let target = self.read_operand(inst, bus);
                self.state.pc.address = Address(target.data() >> 1);
                self.state.pc.phase = if (target.data() & 1) != 0 { Phase::Odd } else { Phase::Even };
            }

            // ============================================================
            // Predicates & Comparisons
            // ============================================================
            op::ZEROP => {
                let op = self.read_operand(inst, bus);
                self.push_stack(bus, Self::make_boolean(op.data() == 0));
            }

            op::MINUSP => {
                let op = self.read_operand(inst, bus);
                self.push_stack(bus, Self::make_boolean((op.data() as i32) < 0));
            }

            op::PLUSP => {
                let op = self.read_operand(inst, bus);
                self.push_stack(bus, Self::make_boolean((op.data() as i32) > 0));
            }

            op::ENDP => {
                let op = self.read_operand(inst, bus);
                self.push_stack(bus, Self::make_boolean(Self::is_nil(op)));
            }

            op::EQ | op::EQ_NO_POP => {
                let arg1 = if inst.opcode == op::EQ { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = arg1.tag_bits() == arg2.tag_bits() && arg1.data() == arg2.data();
                self.push_stack(bus, Self::make_boolean(res));
            }

            op::EQL | op::EQL_NO_POP => {
                let arg1 = if inst.opcode == op::EQL { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = arg1.data() == arg2.data();
                self.push_stack(bus, Self::make_boolean(res));
            }

            op::EQUAL_NUMBER | op::EQUAL_NUMBER_NO_POP => {
                let arg1 = if inst.opcode == op::EQUAL_NUMBER { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = (arg1.data() as i32) == (arg2.data() as i32);
                self.push_stack(bus, Self::make_boolean(res));
            }

            op::LESSP | op::LESSP_NO_POP => {
                let arg1 = if inst.opcode == op::LESSP { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = (arg1.data() as i32) < (arg2.data() as i32);
                self.push_stack(bus, Self::make_boolean(res));
            }

            op::GREATERP | op::GREATERP_NO_POP => {
                let arg1 = if inst.opcode == op::GREATERP { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = (arg1.data() as i32) > (arg2.data() as i32);
                self.push_stack(bus, Self::make_boolean(res));
            }

            // ============================================================
            // Arithmetic & Logic
            // ============================================================
            op::ADD | op::PLUS_32_BIT => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let sum = arg1.data().wrapping_add(arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, sum));
            }

            op::SUB | op::DIFFERENCE_32_BIT => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let diff = arg1.data().wrapping_sub(arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
            }

            op::MULTIPLY => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let prod = (arg1.data() as i32).wrapping_mul(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, prod));
            }

            op::QUOTIENT | op::FLOOR | op::TRUNCATE => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let d2 = arg2.data() as i32;
                let quot = if d2 != 0 { (arg1.data() as i32) / d2 } else { 0 };
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, quot as u32));
            }

            op::MIN => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let m = (arg1.data() as i32).min(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, m));
            }

            op::MAX => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                let m = (arg1.data() as i32).max(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, m));
            }

            op::INCREMENT => {
                let arg = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg.data().wrapping_add(1)));
            }

            op::DECREMENT => {
                let arg = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg.data().wrapping_sub(1)));
            }

            op::UNARY_MINUS => {
                let arg = self.read_operand(inst, bus);
                let neg = (-(arg.data() as i32)) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, neg));
            }

            op::LOGAND => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() & arg2.data()));
            }

            op::LOGIOR => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() | arg2.data()));
            }

            op::LOGXOR => {
                let arg1 = self.pop_stack(bus);
                let arg2 = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() ^ arg2.data()));
            }

            op::LOGTEST | op::LOGTEST_NO_POP => {
                let arg1 = if inst.opcode == op::LOGTEST { self.pop_stack(bus) } else { self.state.tos };
                let arg2 = self.read_operand(inst, bus);
                let res = (arg1.data() & arg2.data()) != 0;
                self.push_stack(bus, Self::make_boolean(res));
            }

            op::ASH => {
                let count_word = self.pop_stack(bus);
                let val_word = self.read_operand(inst, bus);
                let count = count_word.data() as i32;
                let val = val_word.data() as i32;
                let res = if count >= 0 {
                    val << count.min(31)
                } else {
                    val >> (-count).min(31)
                };
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, res as u32));
            }

            op::POINTER_PLUS => {
                let offset = self.pop_stack(bus);
                let base = self.read_operand(inst, bus);
                let sum = base.data().wrapping_add(offset.data());
                self.push_stack(bus, Word::new(base.cdr(), base.tag(), sum));
            }

            op::POINTER_DIFFERENCE => {
                let arg2 = self.pop_stack(bus);
                let arg1 = self.read_operand(inst, bus);
                let diff = arg1.data().wrapping_sub(arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
            }

            op::POINTER_INCREMENT => {
                let ptr = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(ptr.cdr(), ptr.tag(), ptr.data().wrapping_add(1)));
            }

            // ============================================================
            // Lists & Memory
            // ============================================================
            op::CAR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = bus.read_word(Address(cell_ptr.data()));
                self.push_stack(bus, car);
            }

            op::CDR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = bus.read_word(Address(cell_ptr.data()));
                let cdr = match car.cdr() {
                    CdrCode::Next => bus.read_word(Address(cell_ptr.data() + 1)),
                    CdrCode::Jump => Word::new(CdrCode::Next, DataType::Null, 0),
                    _ => bus.read_word(Address(cell_ptr.data() + 1)),
                };
                self.push_stack(bus, cdr);
            }

            op::SET_TO_CAR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = bus.read_word(Address(cell_ptr.data()));
                self.write_operand(inst, car, bus);
            }

            op::SET_TO_CDR => {
                let cell_ptr = self.read_operand(inst, bus);
                let cdr = bus.read_word(Address(cell_ptr.data() + 1));
                self.write_operand(inst, cdr, bus);
            }

            op::RPLACA => {
                let new_car = self.pop_stack(bus);
                let cell_ptr = self.read_operand(inst, bus);
                let old_word = bus.read_word(Address(cell_ptr.data()));
                let updated = Word::new(old_word.cdr(), new_car.tag(), new_car.data());
                bus.write_word(Address(cell_ptr.data()), updated);
            }

            op::RPLACD => {
                let new_cdr = self.pop_stack(bus);
                let cell_ptr = self.read_operand(inst, bus);
                bus.write_word(Address(cell_ptr.data() + 1), new_cdr);
            }

            op::MEMORY_READ | op::MEMORY_READ_HEADER => {
                let ptr = self.read_operand(inst, bus);
                let val = bus.read_word(Address(ptr.data()));
                self.push_stack(bus, val);
            }

            op::MEMORY_WRITE => {
                let val = self.pop_stack(bus);
                let ptr = self.read_operand(inst, bus);
                bus.write_word(Address(ptr.data()), val);
            }

            op::BLOCK_0_WRITE..=op::BLOCK_3_WRITE => {
                let val = self.pop_stack(bus);
                let dest = self.read_operand(inst, bus);
                bus.write_word(Address(dest.data()), val);
            }

            op::BLOCK_0_READ..=op::BLOCK_3_READ => {
                let src = self.read_operand(inst, bus);
                let val = bus.read_word(Address(src.data()));
                self.push_stack(bus, val);
            }

            _ => {
                tracing::trace!("Unimplemented opcode {:#o} ({})", inst.opcode, inst.opcode);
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
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let test_val = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
        cpu.push_stack(&mut bus, test_val);

        // WriteInternalRegister SP (0o155)
        let write_inst = HalfwordInstruction::from_raw((op::WRITE_INTERNAL_REGISTER as u32) << 10 | (reg::SP & 0x3FF));
        cpu.execute_instruction(write_inst, Pc::default(), &mut bus).unwrap();

        assert_eq!(cpu.state.sp.as_u32(), 0x1234_5678);

        // ReadInternalRegister SP (0o154)
        let read_inst = HalfwordInstruction::from_raw((op::READ_INTERNAL_REGISTER as u32) << 10 | (reg::SP & 0x3FF));
        cpu.execute_instruction(read_inst, Pc::default(), &mut bus).unwrap();

        assert_eq!(cpu.state.tos.data(), 0x1234_5678);
    }

    #[test]
    fn test_push_pop_movem() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();
        cpu.state.fp = Address(0x1000);

        // Push immediate 42 onto stack
        let push_imm = HalfwordInstruction::from_raw(((op::PUSH as u32) << 10) | (3 << 8) | 42);
        cpu.execute_instruction(push_imm, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 42);

        // Pop to FP[5]
        let pop_fp = HalfwordInstruction::from_raw(((op::POP as u32) << 10) | (0 << 8) | 5);
        cpu.execute_instruction(pop_fp, Pc::default(), &mut bus).unwrap();
        assert_eq!(bus.read_word(Address(0x1005)).data(), 42);
    }

    #[test]
    fn test_arithmetic_add_sub() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        // Push 100, then Add immediate 50
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
        let add_imm = HalfwordInstruction::from_raw(((op::ADD as u32) << 10) | (3 << 8) | 50);
        cpu.execute_instruction(add_imm, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 150);

        // Sub immediate 30 -> 120
        let sub_imm = HalfwordInstruction::from_raw(((op::SUB as u32) << 10) | (3 << 8) | 30);
        cpu.execute_instruction(sub_imm, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 120);
    }

    #[test]
    fn test_branch_conditional() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let inst_pc = Pc { address: Address(0o777400100), phase: Phase::Even };

        // Push NIL, test BranchFalse with +4 displacement
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Null, 0));
        let br_false = HalfwordInstruction::from_raw(((op::BRANCH_FALSE as u32) << 10) | 4);
        cpu.execute_instruction(br_false, inst_pc, &mut bus).unwrap();

        // Initial hw_pc = (0o777400100 << 1) | 0. Target hw_pc = hw_pc + 4 => address = 0o777400102, phase = Even
        assert_eq!(cpu.state.pc.address, Address(0o777400102));
        assert_eq!(cpu.state.pc.phase, Phase::Even);
    }

    #[test]
    fn test_list_car_cdr() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        // Build a cons cell at address 0x2000: CAR=99 (CDR-NEXT), CDR=100
        bus.write_word(Address(0x2000), Word::new(CdrCode::Next, DataType::Fixnum, 99));
        bus.write_word(Address(0x2001), Word::new(CdrCode::Next, DataType::Fixnum, 100));

        // Push pointer to cons cell
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x2000));

        // CAR (operand is POP TOS)
        let car_inst = HalfwordInstruction::from_raw(((op::CAR as u32) << 10) | (2 << 8) | 0);
        cpu.execute_instruction(car_inst, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 99);
    }
}
