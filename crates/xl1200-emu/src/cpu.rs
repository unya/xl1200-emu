//! Ivory CPU core: pipeline registers, ALU, and macroinstruction execution engine.

use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::instruction::{op, AddressingMode, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::registers::{reg, InternalRegisters};
use crate::subprimitives::{AluSubprimitives, MemorySubprimitives};

pub const SYMBOL_T_ADDRESS: u32 = 0o001011005;
pub const SYMBOL_NIL_ADDRESS: u32 = 0o001011000;
pub const SYMBOL_T: Word = Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS);
pub const SYMBOL_NIL: Word = Word::new(CdrCode::Next, DataType::Nil, 0);

/// Ivory CPU hardware execution engine.
pub struct IvoryCpu {
    /// Internal pipeline and hardware state
    pub state: CpuState,
    /// Hardware internal registers
    pub registers: InternalRegisters,
    /// Hardware Base Address Registers (BAR0..BAR3)
    pub bar: [crate::subprimitives::BarRegister; 4],
    /// Binding stack pointer (BSP)
    pub binding_stack_pointer: Address,
    /// Binding stack upper limit
    pub binding_stack_limit: Address,
    /// True if CPU is waiting for an external event or signal
    pub waiting_for_event: bool,
    /// Pending interrupt or sequence break requested
    pub interrupt_pending: bool,
    /// ALU rotate latch register
    pub rotate_latch: u32,
    /// ALU overflow indicator
    pub alu_overflow: bool,
    /// ALU borrow indicator
    pub alu_borrow: bool,
    /// ALU signed less-than indicator
    pub alu_less_than: bool,
    /// Enable sub-sub-primitive execution tracing
    pub trace_ssp: bool,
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
            bar: [crate::subprimitives::BarRegister::default(); 4],
            binding_stack_pointer: Address(0o000030000),
            binding_stack_limit: Address(0o000040000),
            waiting_for_event: false,
            interrupt_pending: false,
            rotate_latch: 0,
            alu_overflow: false,
            alu_borrow: false,
            alu_less_than: false,
            trace_ssp: std::env::var("IVORY_TRACE_SSP").is_ok(),
        }
    }

    /// Reset CPU to initial hardware power-on state (starts at 0o777400100:even).
    pub fn reset(&mut self) {
        self.state.reset();
        self.registers = InternalRegisters::new();
        self.bar = [crate::subprimitives::BarRegister::default(); 4];
        self.binding_stack_pointer = Address(0o000030000);
        self.binding_stack_limit = Address(0o000040000);
        self.waiting_for_event = false;
        self.interrupt_pending = false;
        self.rotate_latch = 0;
        self.alu_overflow = false;
        self.alu_borrow = false;
        self.alu_less_than = false;
        self.sync_state_from_registers();
    }

    /// Reset CPU with bus access to inspect boot ROM reset vector.
    pub fn reset_with_bus(&mut self, bus: &SystemBus) {
        self.state.reset();
        self.registers = InternalRegisters::new();
        self.waiting_for_event = false;
        self.interrupt_pending = false;

        // Default initial stack and binding stack pointers to scratch RAM
        let default_stack = Address(0o000020000);
        let default_binding_stack = Address(0o000030000);
        let default_binding_limit = Address(0o000040000);

        self.state.sp = default_stack;
        self.state.fp = default_stack;
        self.state.lp = default_stack;
        self.binding_stack_pointer = default_binding_stack;
        self.binding_stack_limit = default_binding_limit;

        let initial_tos = Word::new(CdrCode::Next, DataType::Nil, 0);
        self.state.tos = initial_tos;
        self.registers.write(reg::TOS, initial_tos);

        self.registers.write(reg::SP, Word::new(CdrCode::Next, DataType::PhysicalAddress, default_stack.as_u32()));
        self.registers.write(reg::FP, Word::new(CdrCode::Next, DataType::PhysicalAddress, default_stack.as_u32()));
        self.registers.write(reg::LP, Word::new(CdrCode::Next, DataType::PhysicalAddress, default_stack.as_u32()));
        self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, default_binding_stack.as_u32()));
        self.registers.write(reg::BAR1, Word::new(CdrCode::Next, DataType::Locative, default_binding_limit.as_u32()));

        self.state.control = 2; // ArgumentSize = 2 (0 user arguments + 2 frame header words)
        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, 2));

        // 1. Inspect authentic FEP kernel entry point if loaded into RAM at 0x0000_C000 (word 0o20 = 0x0000_C010)
        let kernel_entry = bus.read_word(Address(0x0000_C010));
        if kernel_entry.tag() == DataType::CompiledFunction {
            let target_addr = Self::resolve_target_address(kernel_entry.data());
            self.state.pc = Pc::new(target_addr, Phase::Even);
        // 2. Inspect reset vector at 0o777400100 (EPROM / Device-PROM)
        } else {
            let reset_word = bus.read_word(Address::RESET_PC);
            if reset_word.tag() == DataType::CompiledFunction {
                let raw_data = reset_word.data();
                // Hardware reset vector in physical EPROMs (fep330/rom.dump, 26214 words)
                // has byte-swapped low 16-bit offset. Extracted/Coprocessor ROMs are unswapped.
                let target_idx = if bus.rom.word_count() == 26214 {
                    (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
                } else {
                    raw_data & 0x7_FFFF
                };
                // Authentic Ivory virtual Boot ROM routine pointer resolution:
                // High bits (0x00f8 prefix) indicate Boot ROM address space.
                // Lower 19 bits (& 0x7_FFFF) represent the word offset relative to BOOT_ROM_START.
                // For Solstice Device-PROM (18,464 words), the reset vector offset (0x8e40 = 36,416)
                // is relative to the IFEP-Kernel base loaded above Device-PROM.
                let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
                    Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
                } else {
                    Address::BOOT_ROM_START + target_idx
                };
                self.state.pc = Pc::new(target_addr, Phase::Even);
            } else {
                self.state.pc = Pc::RESET;
            }
        }

        self.sync_state_from_registers();
    }

    /// Synchronize CPU register file from current pipeline state.
    pub fn sync_registers_from_state(&mut self) {
        self.registers.write(reg::SP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.sp.as_u32()));
        self.registers.write(reg::FP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.fp.as_u32()));
        self.registers.write(reg::LP, Word::new(CdrCode::Next, DataType::PhysicalAddress, self.state.lp.as_u32()));
        self.registers.write(reg::TOS, self.state.tos);
        self.registers.write(reg::BINDING_STACK_POINTER, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
    }

    /// Synchronize pipeline state from CPU register file.
    pub fn sync_state_from_registers(&mut self) {
        self.state.fp = Address(self.registers.fp.data());
        self.state.lp = Address(self.registers.lp.data());
        self.state.sp = Address(self.registers.sp.data());
        self.state.control = self.registers.control.data();
        self.state.tos = self.registers.tos;
        self.binding_stack_pointer = Address(self.registers.binding_stack_pointer.data());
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
        let mem_val = bus.read_word(self.state.sp);
        let val = if mem_val.tag() == DataType::Null && self.state.tos.tag() != DataType::Null {
            self.state.tos
        } else {
            mem_val
        };
        if self.state.sp.as_u32() > 0 {
            self.state.sp = self.state.sp - 1;
            self.state.tos = bus.read_word(self.state.sp);
        }
        self.sync_registers_from_state();
        val
    }

    /// Check if word is Lisp NIL (DataType::Nil or Symbol NIL).
    #[inline]
    pub fn is_nil(word: Word) -> bool {
        word.tag() == DataType::Nil
            || (word.tag() == DataType::Symbol && word.data() == SYMBOL_NIL_ADDRESS)
    }

    /// Make a canonical Lisp boolean word (Fixnum 1 for true, Nil for false).
    #[inline]
    pub fn make_boolean(val: bool) -> Word {
        if val {
            Word::new(CdrCode::Next, DataType::Fixnum, 1)
        } else {
            Word::new(CdrCode::Next, DataType::Nil, 0)
        }
    }

    /// Check if host-to-guest signals unblock a waiting CPU.
    /// Returns true if unblocked (or not waiting).
    pub fn check_wait_unblock(&mut self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let signals = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
        if signals != 0 {
            self.waiting_for_event = false;
            self.interrupt_pending = true;
            true
        } else {
            !self.waiting_for_event
        }
    }

    /// Compute 32-bit bit-packed Gregorian calendar clock matching VLM / Genera:
    /// `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second`
    pub fn current_calendar_clock() -> u32 {
        current_calendar_clock()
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

    /// Authentic Ivory Car operation.
    pub fn car_internal(&self, bus: &SystemBus, cell: Word) -> Word {
        match cell.tag() {
            DataType::List => {
                let w = bus.read_word(Address(cell.data()));
                if w.tag() == DataType::Null && w.data() == 0 {
                    Word::new(CdrCode::Next, DataType::Nil, 0)
                } else {
                    w.with_cdr(CdrCode::Next)
                }
            }
            DataType::Nil => Word::new(CdrCode::Next, DataType::Nil, 0),
            DataType::Locative => {
                let w = bus.read_word(Address(cell.data()));
                w.with_cdr(CdrCode::Next)
            }
            _ => Word::new(CdrCode::Next, DataType::Nil, 0),
        }
    }

    /// Authentic Ivory Cdr operation respecting CDR codes (Next, Nil, Normal).
    pub fn cdr_internal(&self, bus: &SystemBus, cell: Word) -> Word {
        match cell.tag() {
            DataType::List => {
                let vma = cell.data();
                let car = bus.read_word(Address(vma));
                if car.tag() == DataType::Null && car.data() == 0 {
                    Word::new(CdrCode::Next, DataType::Nil, 0)
                } else {
                    match car.cdr() {
                        CdrCode::Next => Word::new(CdrCode::Next, DataType::List, vma.wrapping_add(1)),
                        CdrCode::Illegal => Word::new(CdrCode::Next, DataType::Nil, 0), // CDR-NIL
                        CdrCode::Normal => {
                            let next_cell = bus.read_word(Address(vma.wrapping_add(1)));
                            next_cell.with_cdr(CdrCode::Next)
                        }
                        CdrCode::Jump => Word::new(CdrCode::Next, DataType::Nil, 0),
                    }
                }
            }
            DataType::Nil => Word::new(CdrCode::Next, DataType::Nil, 0),
            DataType::Locative => {
                let w = bus.read_word(Address(cell.data()));
                w.with_cdr(CdrCode::Next)
            }
            _ => Word::new(CdrCode::Next, DataType::Nil, 0),
        }
    }

    /// Calculate the authentic Ivory hardware sequential successor PC from the current PC and word CDR code.
    pub fn next_sequential_pc(current_pc: Pc, cdr: CdrCode, is_fullword: bool) -> Result<Pc, String> {
        if is_fullword {
            match cdr {
                CdrCode::Normal => Ok(Pc::new(
                    Address(current_pc.address.as_u32().saturating_sub(1)),
                    Phase::Odd,
                )),
                _ => Ok(Pc::new(current_pc.address + 1, Phase::Even)),
            }
        } else {
            match (current_pc.phase, cdr) {
                (Phase::Even, CdrCode::Next) => Ok(Pc::new(current_pc.address, Phase::Odd)),
                (Phase::Odd, CdrCode::Next) => Ok(Pc::new(current_pc.address + 1, Phase::Even)),

                (Phase::Even, CdrCode::Normal) => Ok(Pc::new(
                    Address(current_pc.address.as_u32().saturating_sub(1)),
                    Phase::Odd,
                )),
                (Phase::Odd, CdrCode::Normal) => Ok(Pc::new(current_pc.address, Phase::Even)),

                (Phase::Even, CdrCode::Jump) => Ok(Pc::new(current_pc.address + 1, Phase::Even)),
                (Phase::Odd, CdrCode::Jump) => Ok(Pc::new(current_pc.address + 2, Phase::Even)),

                (_, CdrCode::Illegal) => Err(format!(
                    "Sequencer fence (CDR-NIL) encountered at packed PC {:?}",
                    current_pc
                )),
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

    /// Push an authentic call frame header for function calls.
    ///
    /// Stack frame header consists of:
    /// - `FP + 0`: Continuation (`ret_pc`, CDR code Jump)
    /// - `FP + 1`: Control Register (caller's saved control register, CDR code Jump)
    /// - `FP + 2`: Optional extra argument (e.g. lexical environment for closures)
    pub fn push_call_frame(&mut self, bus: &mut SystemBus, ret_pc: Pc) {
        crate::subprimitives::FrameSubprimitives::push_frame(
            &mut self.state,
            &mut self.registers,
            bus,
            ret_pc,
            None,
            self.trace_ssp,
        );
    }

    /// Push an authentic call frame header with an extra argument (e.g. lexical environment).
    pub fn push_call_frame_with_extra(&mut self, bus: &mut SystemBus, ret_pc: Pc, extra_arg: Option<Word>) {
        crate::subprimitives::FrameSubprimitives::push_frame(
            &mut self.state,
            &mut self.registers,
            bus,
            ret_pc,
            extra_arg,
            self.trace_ssp,
        );
    }

    /// Activate a call frame immediately for tail-call / jump calls where no subsequent
    /// instructions will push arguments or execute FinishCall.
    pub fn activate_jump_call_frame(&mut self, bus: &mut SystemBus) {
        let new_fp = Address(self.state.sp.as_u32().saturating_sub(1));
        let new_lp = self.state.sp + 1;
        let caller_frame_size = new_fp.as_u32().saturating_sub(self.state.fp.as_u32());
        let new_control = (self.state.control & !(0xFF << 9))
            | (1 << 22)
            | ((caller_frame_size & 0xFF) << 9);
        bus.write_word(self.state.sp, Word::new(CdrCode::Next, DataType::Fixnum, new_control));
        self.state.fp = new_fp;
        self.state.lp = new_lp;
        self.state.control = new_control;
        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, new_control));
        self.sync_registers_from_state();
    }

    /// Pull arguments from an applied list onto the evaluation stack (per VLM PullApplyArgsQuickly).
    pub fn pull_apply_args(&mut self, bus: &mut SystemBus, count: usize) -> Result<usize, String> {
        let applied_list = self.pop_stack(bus);
        let mut curr = applied_list;
        let supplied = (self.state.control & 0xFF) as usize;
        let mut pulled = 0;

        while pulled < count {
            if Self::is_nil(curr) || curr.data() == 0 {
                break;
            }
            if curr.tag() != DataType::List {
                return Err(format!("pull_apply_args: expected List, got {:?}", curr.tag()));
            }

            let cell_addr = Address(curr.data());
            let car_word = bus.read_word(cell_addr);
            self.push_stack(bus, Word::new(CdrCode::Next, car_word.tag(), car_word.data()));
            pulled += 1;

            match car_word.cdr() {
                CdrCode::Next => {
                    curr = Word::new(CdrCode::Next, DataType::List, cell_addr.as_u32() + 1);
                }
                CdrCode::Normal => {
                    let cdr_word = bus.read_word(cell_addr + 1);
                    curr = cdr_word;
                }
                CdrCode::Jump | CdrCode::Illegal => {
                    curr = Word::new(CdrCode::Next, DataType::Nil, 0);
                    break;
                }
            }
        }

        let new_supplied = supplied + pulled;
        let mut new_control = (self.state.control & !0xFF) | ((new_supplied as u32) & 0xFF);
        self.state.lp = Address(self.state.lp.as_u32() + (pulled as u32));

        if Self::is_nil(curr) || curr.data() == 0 {
            // All apply args consumed: clear ControlApply (bit 17)
            new_control &= !(1 << 17);
        } else {
            // Still have remaining apply arguments: push remaining list back
            self.push_stack(bus, curr);
        }

        self.state.control = new_control;
        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, new_control));
        self.sync_registers_from_state();

        Ok(pulled)
    }

    /// Take a pre-trap per Ivory architecture specification and VLM TakePreTrap.
    pub fn take_pre_trap(
        &mut self,
        bus: &mut SystemBus,
        index: u32,
        fault_pc: Pc,
        microstate: Option<Word>,
        vma: Option<Word>,
    ) -> Result<(), String> {
        let restart_sp = self.state.sp;
        let old_fp = self.state.fp;
        let ret_cont = self.registers.read(reg::CONTINUATION).unwrap_or_else(|| {
            let pc_tag = if fault_pc.phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
            Word::new(CdrCode::Jump, pc_tag, fault_pc.address.as_u32())
        });
        let saved_control = self.state.control;

        // Push trap frame header
        self.push_stack(bus, ret_cont.with_cdr(CdrCode::Jump));
        self.push_stack(bus, Word::new(CdrCode::Jump, DataType::Fixnum, saved_control));

        // Fixed trap arguments: index and faulting PC
        self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, index));
        let pc_tag = if fault_pc.phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
        self.push_stack(bus, Word::new(CdrCode::Next, pc_tag, fault_pc.address.as_u32()));

        // Optional extra trap arguments (microstate, vma)
        if let Some(m) = microstate {
            self.push_stack(bus, m.with_cdr(CdrCode::Next));
        }
        if let Some(v) = vma {
            self.push_stack(bus, v.with_cdr(CdrCode::Next));
        }

        let new_fp = restart_sp + 1;
        let new_lp = self.state.sp + 1;
        let arg_size = new_lp.as_u32().saturating_sub(new_fp.as_u32());
        let caller_frame_size = new_fp.as_u32().saturating_sub(old_fp.as_u32());

        let mut new_control = self.state.control & !(
            (1 << 17) // ControlApply
            | (0x7 << 24) // ControlCleanupBits
            | (1 << 8) // ControlExtraArgument
            | (1 << 22) // ControlCallStarted
            | 0xFF // ControlArgumentSize
            | (0x3 << 18) // ControlValueDisposition
            | (0xFF << 9) // ControlCallerFrameSize
        );
        new_control |= arg_size & 0xFF;
        // ValueDispositionEffect is 0
        new_control |= (caller_frame_size & 0xFF) << 9;

        // Return continuation points to the faulting instruction for pre-trap retry
        self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, pc_tag, fault_pc.address.as_u32()));

        // Resolve trap vector entry
        let trap_mode = (self.state.control >> 30) & 0x3;
        let fep_mode_vec_word = self.registers.read(reg::FEP_MODE_TRAP_VECTOR);
        let entry_vma = if trap_mode == 3 || fep_mode_vec_word.is_some() {
            let fep_vec = fep_mode_vec_word.map(|w| w.data()).unwrap_or(0xf804_0a47);
            Self::resolve_target_address(fep_vec)
        } else {
            let trap_base = 0xf804_0000u32;
            let pma = Self::resolve_target_address(trap_base.wrapping_add(index));
            let entry_word = bus.read_word(pma);
            if entry_word.tag() != DataType::Null && entry_word.data() != 0 {
                pma
            } else {
                let fep_vec = fep_mode_vec_word.map(|w| w.data()).unwrap_or(0xf804_0a47);
                Self::resolve_target_address(fep_vec)
            }
        };

        let entry = bus.read_word(entry_vma);
        if entry.tag() == DataType::Null && entry.data() == 0 {
            return Err(format!("take_pre_trap: uninitialized trap vector entry at {:?}", entry_vma));
        }

        let (target_pc, phase) = Self::resolve_function_entry(entry, entry_vma);

        // Update trap mode to max(current, entry.cdr)
        let entry_mode = entry.cdr() as u32;
        if ((new_control >> 30) & 0x3) < entry_mode {
            new_control = (new_control & !(0x3 << 30)) | (entry_mode << 30);
        }

        self.state.fp = new_fp;
        self.state.lp = new_lp;
        self.state.control = new_control;
        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, new_control));
        self.state.pc = Pc::new(target_pc, phase);
        self.sync_registers_from_state();

        tracing::info!(
            "take_pre_trap: index {:#o}, fault_pc {}, vector {:?}, dispatching to {}",
            index, fault_pc, entry_vma, self.state.pc
        );

        Ok(())
    }

    /// Resolve a raw 32-bit address (VMA/PMA/BootROM) to a physical bus address.
    #[inline]
    pub fn resolve_target_address(raw_addr: u32) -> Address {
        // 1. Direct physical Boot ROM address range (0o777400000..=0o777577777)
        if Address(raw_addr).is_boot_rom() {
            Address(raw_addr)
        // 2. Zone 31 VMA window (bits <31:27> == 31, 0xF800_0000..=0xFFFF_FFFF):
        //    Extract 27-bit Physical Memory Address (PMA). Evaluated before virtual
        //    ROM prefixes to prevent PMA aliasing (e.g. VMA 0xF8F8_0000 -> PMA 0x00F8_0000).
        } else if raw_addr >= Address::ZONE31_VMA_BASE {
            Address(raw_addr & 0x07FF_FFFF)
        // 3. Virtual Boot ROM routine pointers with authentic prefixes (0x00F8, 0x04F8, 0x0500):
        //    Lower 19 bits represent word offset relative to BOOT_ROM_START.
        } else if (raw_addr & 0x07F8_0000) == 0x00F8_0000
            || (raw_addr & 0x07F8_0000) == 0x04F8_0000
            || (raw_addr & 0xFFFF_0000) == 0x0500_0000
        {
            let offset = raw_addr & 0x7_FFFF;
            Address::BOOT_ROM_START + offset
        // 4. Default: 1:1 physical address
        } else {
            Address(raw_addr)
        }
    }

    /// Resolve a compiled function entry address and phase.
    #[inline]
    pub fn resolve_function_entry(fn_word: Word, fallback_addr: Address) -> (Address, Phase) {
        match fn_word.tag() {
            DataType::CompiledFunction => (Self::resolve_target_address(fn_word.data()), Phase::Even),
            DataType::EvenPc => (Self::resolve_target_address(fn_word.data()), Phase::Even),
            DataType::OddPc => (Self::resolve_target_address(fn_word.data()), Phase::Odd),
            _ => (fallback_addr, Phase::Even),
        }
    }

    /// Single-step one instruction from memory bus.
    pub fn step(&mut self, bus: &mut SystemBus) -> Result<(), String> {
        if self.state.halted {
            return Err("CPU is halted".to_string());
        }

        if self.waiting_for_event {
            let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
            let signals = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
            if signals != 0 {
                self.waiting_for_event = false;
                self.interrupt_pending = true;
            } else {
                self.state.cycle_count += 1;
                return Ok(());
            }
        }

        let current_pc = self.state.pc;
        let word = match bus.fetch_instruction_word(current_pc.address) {
            Ok(w) => w,
            Err(e) => {
                self.state.halted = true;
                return Err(e);
            }
        };



        // Validate that instruction word is not uninitialized DataType::Null
        if word.tag() == DataType::Null {
            self.state.halted = true;
            return Err(format!(
                "Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC {:?}",
                current_pc
            ));
        }

        // Check if word is a fullword instruction / inline literal (tag < 0o60)
        if word.tag_bits() < 0o60 {
            match word.tag() {
                DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
                    let target_addr = Self::resolve_target_address(word.data());
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
                    self.state.pc = ret_pc;
                }
                DataType::CallCompiledOdd | DataType::CallCompiledOddPrefetch => {
                    let target_addr = Self::resolve_target_address(word.data());
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::OddPc, target_addr.0));
                    self.state.pc = ret_pc;
                }
                DataType::CallIndirect | DataType::IndirectPrefetch => {
                    let mut phys_addr = Self::resolve_target_address(word.data());
                    let mut target_fn = bus.read_word(phys_addr);

                    // Follow authentic forwarding pointers (OneQForward, HeaderForward, ElementForward, MonitorForward)
                    // Up to 8 hops to protect against cyclic pointer structures.
                    for _ in 0..8 {
                        if target_fn.tag() == DataType::OneQForward
                            || target_fn.tag() == DataType::HeaderForward
                            || target_fn.tag() == DataType::ElementForward
                            || target_fn.tag() == DataType::MonitorForward
                        {
                            let next_addr = Self::resolve_target_address(target_fn.data());
                            if next_addr == Address::BOOT_ROM_START && target_fn.tag() == DataType::MonitorForward {
                                break;
                            }
                            phys_addr = next_addr;
                            target_fn = bus.read_word(phys_addr);
                        } else {
                            break;
                        }
                    }

                    // Strict positive callee validation per Ivory architecture spec (opdef.lisp & emulator.c):
                    // Only genuine compiled functions, direct PC entry points, generic functions,
                    // or packed instruction words are callable.
                    let is_callee = target_fn.tag() == DataType::CompiledFunction
                        || target_fn.tag() == DataType::EvenPc
                        || target_fn.tag() == DataType::OddPc
                        || target_fn.tag() == DataType::GenericFunction
                        || target_fn.tag() == DataType::LexicalClosure
                        || target_fn.tag() == DataType::Symbol
                        || target_fn.tag_bits() >= 0o60;

                    let is_diagnostic_vector = {
                        let raw = word.data() & 0x07FF_FFFF;
                        let next_word = bus.read_word(current_pc.address + 1);
                        let next_is_hw_param = (next_word.data() & 0xFFFF_0000) == 0x8400_0000
                            || (next_word.data() & 0xFF00_0000) == 0x0400_0000
                            || (next_word.data() & 0xFFFF_0000) == 0x0088_0000;
                        matches!(
                            raw,
                            0x00f80003
                                | 0x00f80300
                                | 0x00f80500
                                | 0x00f86003
                                | 0x00f86103
                                | 0x00f86203
                                | 0x00f86303
                                | 0x00f8a320
                                | 0x00f8d404
                        )
                            || phys_addr == Address::BOOT_ROM_START + 3
                            || matches!(
                                phys_addr.as_u32().wrapping_sub(Address::BOOT_ROM_START.as_u32()),
                                0x0300 | 0x0500 | 0x6003 | 0x6103 | 0x6203 | 0x6303 | 0xa320 | 0xd404
                            )
                            || target_fn.tag() == DataType::MonitorForward
                            || next_is_hw_param
                    };

                    if !is_callee {
                        if is_diagnostic_vector {
                            // FEP Boot ROM diagnostic probe dispatch with inline parameter calling convention
                            let param1 = bus.read_word(current_pc.address + 1);
                            let pma = bus.normalize_pma(Address(param1.data()));
                            let probe_word = bus.read_word(Address(pma));
                            let val = probe_word.data();

                            let mut param_words = 1;
                            while bus.read_word(current_pc.address + param_words).tag_bits() < 0o60 {
                                let param = bus.read_word(current_pc.address + param_words);
                                if param_words == 2 {
                                    if pma == crate::hw::Z8530_CHA_DAT_ADDR || pma == crate::hw::Z8530_CHB_DAT_ADDR || pma == 0x0088_0202 {
                                        let char_byte = (param.data() & 0xFF) as u8;
                                        if let Some(hw) = &bus.hw {
                                            hw.uart.borrow_mut().write_channel_data(0, char_byte);
                                        }
                                        bus.write_word(Address(pma), Word::new(CdrCode::Next, DataType::Fixnum, param.data()));
                                    } else if crate::hw::MerlinFramebuffer::contains_pma(pma) && param.data() > 0 {
                                        let word_count = (param.data() as usize).min(crate::hw::FB_TOTAL_WORDS);
                                        for i in 0..word_count {
                                            bus.write_word(Address(pma + (i * 4) as u32), Word::new(CdrCode::Next, DataType::Fixnum, 0));
                                        }
                                    }
                                }
                                param_words += 1;
                            }

                            if pma == crate::hw::WD33C93_PROBE_ADDR || pma == crate::hw::WD33C93_SASR_ADDR {
                                if let Some(hw) = &bus.hw {
                                    let needs_boot_dma = {
                                        let scsi = hw.scsi.borrow();
                                        scsi.command_count == 0 && scsi.attached_disk.is_some()
                                    };
                                    if needs_boot_dma {
                                        let mut scsi = hw.scsi.borrow_mut();
                                        scsi.write_sasr(0x03);
                                        scsi.write_scmd_byte(crate::hw::cdb_opcode::READ_6);
                                        scsi.write_sasr(0x07);
                                        scsi.write_scmd_byte(1);
                                        scsi.execute_command(crate::hw::scsi_cmd::SELECT_ATN_TRANSFER, None);
                                        scsi.arm_dma(0o001000000, 1280);
                                        scsi.transfer_dma_to_memory(&mut bus.memory, Address(0o001000000));
                                    }
                                }
                            }

                            if word.cdr() == CdrCode::Jump && self.state.fp.as_u32() > 0 {
                                let ret_cont = bus.read_word(self.state.fp);
                                if (ret_cont.tag() == DataType::EvenPc || ret_cont.tag() == DataType::OddPc) && ret_cont.data() != 0 {
                                    let control_register = bus.read_word(self.state.fp + 1);

                                    let caller_frame_size = (self.state.control >> 9) & 0xFF;
                                    let arg_size = control_register.data() & 0xFF;

                                    let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                                    self.state.pc = Pc::new(Address(ret_cont.data()), phase);

                                    let caller_fp = if self.state.fp.as_u32() >= caller_frame_size {
                                        self.state.fp - caller_frame_size
                                    } else {
                                        Address(0)
                                    };

                                    if caller_fp.as_u32() > 0 {
                                        let caller_cont = bus.read_word(caller_fp);
                                        self.registers.write(reg::CONTINUATION, caller_cont);
                                    } else {
                                        self.registers.write(reg::CONTINUATION, ret_cont);
                                    }

                                    self.state.sp = Address(self.state.fp.as_u32().saturating_sub(1));
                                    self.state.fp = caller_fp;
                                    self.state.lp = self.state.fp + arg_size;
                                    self.state.control = control_register.data();
                                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, val));
                                    self.sync_registers_from_state();
                                    self.state.cycle_count += 1;
                                    return Ok(());
                                }
                            }

                            self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, val));
                            self.state.pc = Pc::new(current_pc.address + param_words, Phase::Even);
                            self.state.cycle_count += 1;
                            return Ok(());
                        }

                        // NON-CALLABLE TARGET:
                        // Do NOT push a call frame! Do NOT advance SP! Do NOT assert cr.call-started!
                        // Raise an illegal operand exception / halt cleanly.
                        self.state.halted = true;
                        return Err(format!(
                            "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
                            phys_addr, target_fn.tag(), target_fn.data()
                        ));
                    }

                    // CALLEE CONFIRMED VALID:
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    let call_word = if target_fn.tag_bits() >= 0o60 {
                        Word::new(CdrCode::Next, DataType::EvenPc, phys_addr.0)
                    } else {
                        target_fn
                    };
                    if let Err(err) = crate::subprimitives::FrameSubprimitives::start_call(
                        &mut self.state,
                        &mut self.registers,
                        bus,
                        call_word,
                        ret_pc,
                        self.trace_ssp,
                    ) {
                        self.state.halted = true;
                        return Err(format!("call-indirect-non-callable-target: {}", err));
                    }
                    self.state.pc = ret_pc;
                }
                DataType::CallGeneric | DataType::GenericPrefetch => {
                    let target_addr = Self::resolve_target_address(word.data());
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::GenericFunction, target_addr.0));
                    self.state.pc = ret_pc;
                }
                DataType::ExternalValueCellPointer => {
                    // In VLM DispatchPushExternalValueCellPointer:
                    // MemoryReadData (cp->operand, sp + 1);
                    // sp++;
                    // sp->TAG &= TagTypeMask;
                    let target_addr = Self::resolve_target_address(word.data());
                    let val = match MemorySubprimitives::follow_forwarding(bus, bus.read_word(target_addr), 16) {
                        Ok((w, _)) => w.with_cdr(CdrCode::Next),
                        Err(_) => bus.read_word(target_addr).with_cdr(CdrCode::Next),
                    };
                    self.push_stack(bus, val);
                    self.state.pc = Self::next_sequential_pc(current_pc, word.cdr(), true)?;
                }
                _ => {
                    // Push constant / literal to evaluation stack (strip CDR code to Next)
                    self.push_stack(bus, word.with_cdr(CdrCode::Next));
                    self.state.pc = Self::next_sequential_pc(current_pc, word.cdr(), true)?;
                }
            }
            self.state.cycle_count += 1;
            return Ok(());
        }

        // Fetch 18-bit halfword instruction depending on phase
        let inst = match current_pc.phase {
            Phase::Even => word.even_instruction(),
            Phase::Odd => word.odd_instruction(),
        };

        // Advance PC to default sequential successor per hardware CDR sequencing code
        let next_pc = Self::next_sequential_pc(current_pc, word.cdr(), false)?;
        self.state.pc = next_pc;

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
                let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
                let signals = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
                if signals != 0 {
                    self.interrupt_pending = true;
                    self.waiting_for_event = false;
                }
            }

            op::READ_INTERNAL_REGISTER => {
                let regno = inst.raw & 0x3FF;
                if let Some(val) = self.registers.read(regno) {
                    self.push_stack(bus, val);
                } else {
                    return Err(format!("Read from undefined internal register {:#o}", regno));
                }
            }

            op::WRITE_INTERNAL_REGISTER => {
                let regno = inst.raw & 0x3FF;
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
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
                }
            }

            op::PUSH_ADDRESS => {
                let addr = self.get_operand_address(inst);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, addr.as_u32()));
            }

            op::PUSH_ADDRESS_SP_RELATIVE => {
                let sp_before = self.state.sp.as_u32();
                let offset = match inst.mode {
                    AddressingMode::Immediate => inst.offset as u32,
                    AddressingMode::SP if inst.offset == 0 => {
                        let w = self.pop_stack(bus);
                        w.data()
                    }
                    _ => {
                        let w = self.read_operand(inst, bus);
                        w.data()
                    }
                };
                let target_addr = sp_before
                    .checked_sub(offset + 1)
                    .ok_or("PUSH_ADDRESS_SP_RELATIVE underflow")?;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, target_addr));
            }

            op::TAKE_VALUES => {
                // In Ivory/VLM (emulator.c:3396-3404):
                // TOS must be a Fixnum representing the count of returned values.
                if self.state.tos.tag() != DataType::Fixnum {
                    return Err(format!("TAKE_VALUES requires Fixnum at TOS, got {:?}", self.state.tos.tag()));
                }
                let returned = self.state.tos.signed_data();
                // Pop the count of returned values
                self.pop_stack(bus);
                let expected = inst.offset as i32;
                let diff = expected - returned;
                if diff > 0 {
                    for _ in 0..diff {
                        self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
                    }
                } else if diff < 0 {
                    let discard = (-diff) as u32;
                    let new_sp = self.state.sp.as_u32().saturating_sub(discard);
                    self.state.sp = Address(new_sp);
                    self.state.tos = bus.read_word(Address(new_sp));
                    self.sync_registers_from_state();
                }
            }

            op::STACK_BLT_ADDRESS => {
                if self.state.tos.tag() != DataType::Locative {
                    return Err(format!("STACK_BLT_ADDRESS requires Locative at TOS, got {:?}", self.state.tos.tag()));
                }
                let to = self.state.tos.data();
                let from = self.get_operand_address(inst).as_u32();
                let sp = self.state.sp.as_u32();
                let fp = self.state.fp.as_u32();

                if to > from || to < fp || from >= sp {
                    return Err(format!(
                        "STACK_BLT_ADDRESS illegal operands: to=0o{:o}, from=0o{:o}, fp=0o{:o}, sp=0o{:o}",
                        to, from, fp, sp
                    ));
                }

                let count = sp - from;
                for j in 0..count {
                    let w = bus.read_word(Address(from + j));
                    bus.write_word(Address(to + j), w);
                }
                let new_sp = Address(to + count - 1);
                self.state.sp = new_sp;
                self.state.tos = bus.read_word(new_sp);
                self.sync_registers_from_state();
            }

            op::STACK_BLT => {
                let (from_word, to) = if inst.mode == AddressingMode::SP && inst.offset == 0 {
                    let from_w = self.pop_stack(bus);
                    if self.state.tos.tag() != DataType::Locative {
                        return Err(format!("STACK_BLT requires Locative at TOS, got {:?}", self.state.tos.tag()));
                    }
                    (from_w, self.state.tos.data())
                } else {
                    let from_w = self.read_operand(inst, bus);
                    if self.state.tos.tag() != DataType::Locative {
                        return Err(format!("STACK_BLT requires Locative at TOS, got {:?}", self.state.tos.tag()));
                    }
                    (from_w, self.state.tos.data())
                };

                if from_word.tag() != DataType::Locative {
                    return Err(format!("STACK_BLT requires Locative operand, got {:?}", from_word.tag()));
                }
                let from = from_word.data();
                let sp = self.state.sp.as_u32();
                let fp = self.state.fp.as_u32();

                if to > from || to < fp || from >= sp {
                    return Err(format!(
                        "STACK_BLT illegal operands: to=0o{:o}, from=0o{:o}, fp=0o{:o}, sp=0o{:o}",
                        to, from, fp, sp
                    ));
                }

                let count = sp - from;
                for j in 0..count {
                    let w = bus.read_word(Address(from + j));
                    bus.write_word(Address(to + j), w);
                }
                let new_sp = Address(to + count - 1);
                self.state.sp = new_sp;
                self.state.tos = bus.read_word(new_sp);
                self.sync_registers_from_state();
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
                bus.write_word(addr, tos);
                self.state.sp = addr;
                self.state.tos = tos;
                self.sync_registers_from_state();
            }

            op::PUSH_LEXICAL_VAR_0..=op::PUSH_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::PUSH_LEXICAL_VAR_0) as u32;
                let operand = self.read_operand(inst, bus);
                if let Err(err) = crate::subprimitives::LexicalSubprimitives::push_lexical_var(
                    &mut self.state,
                    bus,
                    operand,
                    var_idx,
                    self.trace_ssp,
                ) {
                    if let Err(trap_err) = self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, operand.data())),
                    ) {
                        self.state.halted = true;
                        return Err(format!("PushLexicalVar error at PC {:?}: {} (trap error: {})", inst_pc, err, trap_err));
                    }
                }
            }

            op::POP_LEXICAL_VAR_0..=op::POP_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::POP_LEXICAL_VAR_0) as u32;
                let operand = self.read_operand(inst, bus);
                if let Err(err) = crate::subprimitives::LexicalSubprimitives::pop_lexical_var(
                    &mut self.state,
                    bus,
                    operand,
                    var_idx,
                    self.trace_ssp,
                ) {
                    if let Err(trap_err) = self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, operand.data())),
                    ) {
                        self.state.halted = true;
                        return Err(format!("PopLexicalVar error at PC {:?}: {} (trap error: {})", inst_pc, err, trap_err));
                    }
                }
            }

            op::MOVEM_LEXICAL_VAR_0..=op::MOVEM_LEXICAL_VAR_7 => {
                let var_idx = (inst.opcode - op::MOVEM_LEXICAL_VAR_0) as u32;
                let operand = self.read_operand(inst, bus);
                if let Err(err) = crate::subprimitives::LexicalSubprimitives::movem_lexical_var(
                    &self.state,
                    bus,
                    operand,
                    var_idx,
                    self.trace_ssp,
                ) {
                    if let Err(trap_err) = self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, operand.data())),
                    ) {
                        self.state.halted = true;
                        return Err(format!("MovemLexicalVar error at PC {:?}: {} (trap error: {})", inst_pc, err, trap_err));
                    }
                }
            }

            // ============================================================
            // Branching
            // ============================================================
            op::BRANCH => {
                self.apply_branch(inst_pc, inst.branch_displacement());
            }

            op::BRANCH_TRUE
            | op::BRANCH_TRUE_ELSE_EXTRA_POP
            | op::BRANCH_TRUE_AND_EXTRA_POP
            | op::BRANCH_TRUE_EXTRA_POP
            | op::BRANCH_TRUE_NO_POP
            | op::BRANCH_TRUE_AND_NO_POP
            | op::BRANCH_TRUE_ELSE_NO_POP
            | op::BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => {
                let cond = !Self::is_nil(self.state.tos);
                let (pop_count, take) = match inst.opcode {
                    op::BRANCH_TRUE => (1, cond),
                    op::BRANCH_TRUE_ELSE_EXTRA_POP => (if cond { 1 } else { 2 }, cond),
                    op::BRANCH_TRUE_AND_EXTRA_POP => (if cond { 2 } else { 1 }, cond),
                    op::BRANCH_TRUE_EXTRA_POP => (2, cond),
                    op::BRANCH_TRUE_NO_POP => (0, cond),
                    op::BRANCH_TRUE_AND_NO_POP => (if cond { 0 } else { 1 }, cond),
                    op::BRANCH_TRUE_ELSE_NO_POP => (if cond { 1 } else { 0 }, cond),
                    op::BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => (1, cond),
                    _ => unreachable!(),
                };
                for _ in 0..pop_count {
                    self.pop_stack(bus);
                }
                if take {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::BRANCH_FALSE
            | op::BRANCH_FALSE_ELSE_EXTRA_POP
            | op::BRANCH_FALSE_AND_EXTRA_POP
            | op::BRANCH_FALSE_EXTRA_POP
            | op::BRANCH_FALSE_NO_POP
            | op::BRANCH_FALSE_AND_NO_POP
            | op::BRANCH_FALSE_ELSE_NO_POP
            | op::BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => {
                let cond = Self::is_nil(self.state.tos);
                let (pop_count, take) = match inst.opcode {
                    op::BRANCH_FALSE => (1, cond),
                    op::BRANCH_FALSE_ELSE_EXTRA_POP => (if cond { 1 } else { 2 }, cond),
                    op::BRANCH_FALSE_AND_EXTRA_POP => (if cond { 2 } else { 1 }, cond),
                    op::BRANCH_FALSE_EXTRA_POP => (2, cond),
                    op::BRANCH_FALSE_NO_POP => (0, cond),
                    op::BRANCH_FALSE_AND_NO_POP => (if cond { 0 } else { 1 }, cond),
                    op::BRANCH_FALSE_ELSE_NO_POP => (if cond { 1 } else { 0 }, cond),
                    op::BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => (1, cond),
                    _ => unreachable!(),
                };
                for _ in 0..pop_count {
                    self.pop_stack(bus);
                }
                if take {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::LOOP_DECREMENT_TOS => {
                if self.state.tos.tag() != DataType::Fixnum {
                    return Err(format!("unary-arithmetic-operand-type-error: LOOP_DECREMENT_TOS requires Fixnum TOS, got {:?}", self.state.tos.tag()));
                }
                let count = (self.state.tos.data() as i32) - 1;
                self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, count as u32);
                bus.write_word(self.state.sp, self.state.tos);
                if count > 0 {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::LOOP_INCREMENT_TOS_LESS_THAN => {
                if self.state.tos.tag() != DataType::Fixnum {
                    return Err(format!("binary-arithmetic-operand-type-error: LOOP_INCREMENT_TOS_LESS_THAN requires Fixnum TOS, got {:?}", self.state.tos.tag()));
                }
                let limit_word = bus.read_word(self.state.sp - 1);
                if limit_word.tag() != DataType::Fixnum {
                    return Err(format!("binary-arithmetic-operand-type-error: LOOP_INCREMENT_TOS_LESS_THAN requires Fixnum limit at SP-1, got {:?}", limit_word.tag()));
                }
                let new_idx = (self.state.tos.data() as i32) + 1;
                self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, new_idx as u32);
                bus.write_word(self.state.sp, self.state.tos);
                if new_idx <= (limit_word.data() as i32) {
                    self.apply_branch(inst_pc, inst.branch_displacement());
                }
            }

            op::ENTRY_REST_ACCEPTED => {
                let inst_word = bus.read_word(inst_pc.address);
                let min_args = (inst.raw & 0xFF) as i32;
                let max_args = inst_word.odd_instruction().offset as i32;
                let mut supplied = (self.state.control & 0xFF) as i32;

                let mut is_apply = (self.state.control & (1 << 17)) != 0;
                if is_apply {
                    if Self::is_nil(self.state.tos) || self.state.tos.data() == 0 {
                        self.pop_stack(bus);
                        self.state.control &= !(1 << 17);
                        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
                        is_apply = false;
                    } else if supplied > max_args {
                        // VLM emulator.c:3031-3039:
                        // sp[0].TAG = SetTagCdr(sp[0].TAG, CdrNil);
                        // sp[-1].TAG = SetTagCdr(sp[-1].TAG, CdrNormal);
                        // PushConstant (TypeList, ps->StackCacheBase + (fp - ps->StackCache) + maximum);
                        // lp++;
                        // WriteControlArgumentSize(ps->control, 1 + supplied);
                        // pc.DATA.u += (maximum - minimum + 2);
                        let top = bus.read_word(self.state.sp);
                        bus.write_word(self.state.sp, top.with_cdr(CdrCode::Nil));
                        let prev = bus.read_word(self.state.sp - 1);
                        bus.write_word(self.state.sp - 1, prev.with_cdr(CdrCode::Normal));
                        let rest_list_addr = self.state.fp + (max_args as u32);
                        self.push_stack(bus, Word::new(CdrCode::Next, DataType::List, rest_list_addr.as_u32()));
                        self.state.lp = self.state.lp + 1;
                        self.state.control = (self.state.control & !0xFF) | (((supplied + 1) as u32) & 0xFF);
                        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
                        let disp_words = ((max_args - min_args).max(0) + 2) as u32;
                        self.state.pc = Pc::new(inst_pc.address + disp_words, Phase::Even);
                        self.sync_registers_from_state();
                        return Ok(());
                    } else if supplied < max_args {
                        while is_apply && supplied < max_args {
                            if Self::is_nil(self.state.tos) || self.state.tos.data() == 0 {
                                self.pop_stack(bus);
                                self.state.control &= !(1 << 17);
                                self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
                                is_apply = false;
                                break;
                            } else {
                                let pull_count = (max_args - supplied) as usize;
                                self.pull_apply_args(bus, pull_count)?;
                                supplied = (self.state.control & 0xFF) as i32;
                                is_apply = (self.state.control & (1 << 17)) != 0;
                            }
                        }
                    } else {
                        // supplied == max_args: applied list at TOS already forms the &rest argument
                        let disp_words = ((max_args - min_args).max(0) + 2) as u32;
                        self.state.pc = Pc::new(inst_pc.address + disp_words, Phase::Even);
                        self.sync_registers_from_state();
                        return Ok(());
                    }
                }

                if !is_apply {
                    if supplied > max_args {
                        let top = bus.read_word(self.state.sp);
                        bus.write_word(self.state.sp, top.with_cdr(CdrCode::Nil));
                        let rest_list_addr = self.state.fp + (max_args as u32);
                        self.push_stack(bus, Word::new(CdrCode::Next, DataType::List, rest_list_addr.as_u32()));
                        let disp_words = ((max_args - min_args).max(0) + 2) as u32;
                        self.state.pc = Pc::new(inst_pc.address + disp_words, Phase::Even);
                    } else if supplied < min_args {
                        return Err(format!("too-few-arguments: supplied {} < min {}", supplied, min_args));
                    } else {
                        let diff_words = (supplied - min_args + 1) as u32;
                        self.state.pc = Pc::new(inst_pc.address + diff_words, Phase::Even);
                    }
                }
                self.sync_registers_from_state();
            }

            op::ENTRY_REST_NOT_ACCEPTED => {
                let inst_word = bus.read_word(inst_pc.address);
                let min_args = (inst.raw & 0xFF) as i32;
                let max_args = inst_word.odd_instruction().offset as i32;
                let mut supplied = (self.state.control & 0xFF) as i32;

                let mut is_apply = (self.state.control & (1 << 17)) != 0;
                while is_apply {
                    if Self::is_nil(self.state.tos) || self.state.tos.data() == 0 {
                        self.pop_stack(bus);
                        self.state.control &= !(1 << 17);
                        self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
                        break;
                    }
                    if supplied >= max_args {
                        return Err(format!("too-many-arguments: applied call with supplied {} >= max {}", supplied, max_args));
                    }
                    let pull_count = (max_args - supplied) as usize;
                    self.pull_apply_args(bus, pull_count)?;
                    supplied = (self.state.control & 0xFF) as i32;
                    is_apply = (self.state.control & (1 << 17)) != 0;
                }

                if supplied < min_args {
                    return Err(format!("too-few-arguments: supplied {} < min {}", supplied, min_args));
                } else if supplied > max_args {
                    return Err(format!("too-many-arguments: supplied {} > max {}", supplied, max_args));
                } else {
                    let diff_words = (supplied - min_args + 1) as u32;
                    self.state.pc = Pc::new(inst_pc.address + diff_words, Phase::Even);
                }
                self.sync_registers_from_state();
            }

            op::JUMP => {
                let target = self.read_operand(inst, bus);
                let (target_addr, phase) = match target.tag() {
                    DataType::EvenPc => (Self::resolve_target_address(target.data()), Phase::Even),
                    DataType::OddPc => (Self::resolve_target_address(target.data()), Phase::Odd),
                    DataType::CompiledFunction => (Self::resolve_target_address(target.data()), Phase::Even),
                    _ => (Self::resolve_target_address(target.data()), Phase::Even),
                };
                self.state.pc = Pc::new(target_addr, phase);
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
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = arg1.tag_bits() == arg2.tag_bits() && arg1.data() == arg2.data();
                let val = Self::make_boolean(res);
                if inst.opcode == op::EQ {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::EQL | op::EQL_NO_POP => {
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = arg1.data() == arg2.data() && arg1.tag() == arg2.tag();
                let val = Self::make_boolean(res);
                if inst.opcode == op::EQL {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::EQUAL_NUMBER | op::EQUAL_NUMBER_NO_POP => {
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = (arg1.data() as i32) == (arg2.data() as i32);
                let val = Self::make_boolean(res);
                if inst.opcode == op::EQUAL_NUMBER {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::LESSP | op::LESSP_NO_POP => {
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = (arg1.data() as i32) < (arg2.data() as i32);
                let val = Self::make_boolean(res);
                if inst.opcode == op::LESSP {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::GREATERP | op::GREATERP_NO_POP => {
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = (arg1.data() as i32) > (arg2.data() as i32);
                let val = Self::make_boolean(res);
                if inst.opcode == op::GREATERP {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::TYPE_MEMBER_0..=op::TYPE_MEMBER_7 => {
                // VLM emulator.c:1509-1540 (DispatchTypeMember / DispatchTypeMemberNoPop):
                // 12-bit unsigned immediate operand:
                // short n = (cp->operand >> 8) & 0x0F;
                // short mask = cp->operand & 0xFF;
                // short dtp = ((int) TagType(sp->TAG)) - (n * 4);
                // SetPredicate((0 <= dtp) && (dtp <= 7) && ((1 << dtp) & mask));
                let operand12 = inst.raw & 0xFFF;
                let n = ((operand12 >> 8) & 0x0F) as i32;
                let mask = (operand12 & 0xFF) as u32;
                let tag = (self.state.tos.tag_bits() & 0x3F) as i32;
                let dtp = tag - (n * 4);
                let matched = (0..=7).contains(&dtp) && ((mask >> dtp) & 1) != 0;
                let res = if matched {
                    Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS)
                } else {
                    Word::new(CdrCode::Next, DataType::Nil, 0)
                };
                if inst.opcode <= op::TYPE_MEMBER_3 {
                    // SetPredicate: replaces TOS
                    self.state.tos = res;
                    bus.write_word(self.state.sp, res);
                } else {
                    // PushPredicate: pushes to stack
                    self.push_stack(bus, res);
                }
            }

            op::UNSIGNED_LESSP | op::UNSIGNED_LESSP_NO_POP => {
                let arg2 = self.read_operand(inst, bus);
                let a = self.state.tos.data();
                let b = arg2.data();
                let matched = a < b;
                let res = if matched {
                    Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS)
                } else {
                    Word::new(CdrCode::Next, DataType::Nil, 0)
                };
                if inst.opcode == op::UNSIGNED_LESSP {
                    self.state.tos = res;
                    bus.write_word(self.state.sp, res);
                } else {
                    self.push_stack(bus, res);
                }
            }

            // ============================================================
            // Arithmetic & Logic
            // ============================================================
            op::ADD | op::PLUS_32_BIT => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                let sum = arg1.data().wrapping_add(arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, sum));
            }

            op::SUB | op::DIFFERENCE_32_BIT => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                let diff = arg1.data().wrapping_sub(arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
            }

            op::MULTIPLY => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                let prod = (arg1.data() as i32).wrapping_mul(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, prod));
            }

            op::QUOTIENT => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                if arg1.tag() != DataType::Fixnum || arg2.tag() != DataType::Fixnum {
                    return Err(format!("NumericTypeException: division operands must be Fixnum, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let d1 = arg1.data() as i32;
                let d2 = arg2.data() as i32;
                if d2 == 0 {
                    return Err("Divide by zero".to_string());
                }
                if d1 == i32::MIN && d2 == -1 {
                    return Err("Arithmetic overflow in division".to_string());
                }
                let quot = d1 / d2;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, quot as u32));
            }

            op::FLOOR | op::CEILING | op::TRUNCATE | op::ROUND => {
                let arg2 = match inst.mode {
                    AddressingMode::Immediate => {
                        // Truncate/Floor/Ceiling/Round immediate operands are signed per opdef.lisp
                        Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                    }
                    _ => self.read_operand(inst, bus),
                };
                let arg1 = self.pop_stack(bus);
                let is_numeric = |t: DataType| matches!(t, DataType::Fixnum | DataType::SingleFloat | DataType::DoubleFloat);
                if !is_numeric(arg1.tag()) || !is_numeric(arg2.tag()) {
                    return Err(format!("NumericTypeException: division operands must be Fixnum, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let d1 = arg1.data() as i32;
                let d2 = arg2.data() as i32;
                if d2 == 0 {
                    return Err("Divide by zero".to_string());
                }
                if d1 == i32::MIN && d2 == -1 {
                    return Err("Arithmetic overflow in division".to_string());
                }
                let (q, r) = match inst.opcode {
                    op::TRUNCATE => {
                        (d1 / d2, d1 % d2)
                    }
                    op::FLOOR => {
                        if (d1 ^ d2) < 0 && (d1 % d2 != 0) {
                            (d1 / d2 - 1, d1 % d2 + d2)
                        } else {
                            (d1 / d2, d1 % d2)
                        }
                    }
                    op::CEILING => {
                        if (d1 ^ d2) >= 0 && (d1 % d2 != 0) {
                            (d1 / d2 + 1, d1 % d2 - d2)
                        } else {
                            (d1 / d2, d1 % d2)
                        }
                    }
                    op::ROUND => {
                        let trunc_q = d1 / d2;
                        let rem = d1 % d2;
                        let q = if rem == 0 {
                            trunc_q
                        } else {
                            let abs_2rem = (rem as i64 * 2).abs();
                            let abs_d2 = (d2 as i64).abs();
                            if abs_2rem < abs_d2 {
                                trunc_q
                            } else if abs_2rem > abs_d2 {
                                if (d1 ^ d2) >= 0 { trunc_q + 1 } else { trunc_q - 1 }
                            } else {
                                // Ties round to nearest even
                                if trunc_q % 2 == 0 {
                                    trunc_q
                                } else if (d1 ^ d2) >= 0 {
                                    trunc_q + 1
                                } else {
                                    trunc_q - 1
                                }
                            }
                        };
                        let r = (d1 as i64 - (q as i64) * (d2 as i64)) as i32;
                        (q, r)
                    }
                    _ => unreachable!(),
                };
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, q as u32));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, r as u32));
            }

            op::RATIONAL_QUOTIENT => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                if arg1.tag() != DataType::Fixnum || arg2.tag() != DataType::Fixnum {
                    return Err(format!("NumericTypeException: division operands must be Fixnum, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let d1 = arg1.data() as i32;
                let d2 = arg2.data() as i32;
                if d2 == 0 {
                    return Err("Divide by zero".to_string());
                }
                if d1 == i32::MIN && d2 == -1 {
                    return Err("Arithmetic overflow in division".to_string());
                }
                if d1 % d2 != 0 {
                    return Err("RationalQuotient: Inexact division (RatioTrap)".to_string());
                }
                let q = d1 / d2;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, q as u32));
            }

            op::MIN => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                let m = (arg1.data() as i32).min(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, m));
            }

            op::MAX => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                let m = (arg1.data() as i32).max(arg2.data() as i32) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, m));
            }

            op::INCREMENT => {
                let addr = self.get_operand_address(inst);
                let word = bus.read_word(addr);
                let updated = Word::new(word.cdr(), word.tag(), word.data().wrapping_add(1));
                bus.write_word(addr, updated);
                if addr == self.state.sp {
                    self.state.tos = updated;
                }
                self.sync_registers_from_state();
            }

            op::DECREMENT => {
                let addr = self.get_operand_address(inst);
                let word = bus.read_word(addr);
                let updated = Word::new(word.cdr(), word.tag(), word.data().wrapping_sub(1));
                bus.write_word(addr, updated);
                if addr == self.state.sp {
                    self.state.tos = updated;
                }
                self.sync_registers_from_state();
            }

            op::UNARY_MINUS => {
                let arg = self.read_operand(inst, bus);
                let neg = (-(arg.data() as i32)) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, neg));
            }

            op::LOGAND => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() & arg2.data()));
            }

            op::LOGIOR => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() | arg2.data()));
            }

            op::LOGXOR => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, arg1.data() ^ arg2.data()));
            }

            op::LOGTEST | op::LOGTEST_NO_POP => {
                let arg2 = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let arg1 = self.state.tos;
                let res = (arg1.data() & arg2.data()) != 0;
                let val = Self::make_boolean(res);
                if inst.opcode == op::LOGTEST {
                    self.state.tos = val;
                    bus.write_word(self.state.sp, val);
                } else {
                    self.push_stack(bus, val);
                }
            }

            op::ASH => {
                let count_word = if inst.mode == AddressingMode::Immediate {
                    Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
                } else {
                    self.read_operand(inst, bus)
                };
                let val_word = self.pop_stack(bus);
                let count = count_word.data() as i32;
                let val = val_word.data() as i32;
                let res = if count >= 0 {
                    val << count.min(31)
                } else {
                    val >> (-count).min(31)
                };
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, res as u32));
            }

            op::ROT => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                if arg1.tag() != DataType::Fixnum || arg2.tag() != DataType::Fixnum {
                    return Err(format!("two-operand-fixnum-type-error: ROT requires Fixnum operands, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let res = AluSubprimitives::rot(arg1.data(), arg2.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, res));
            }

            op::LSH => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                if arg1.tag() != DataType::Fixnum || arg2.tag() != DataType::Fixnum {
                    return Err(format!("two-operand-fixnum-type-error: LSH requires Fixnum operands, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let res = AluSubprimitives::lsh(arg1.data(), arg2.signed_data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, res));
            }

            op::ALU => {
                let arg2 = self.read_operand(inst, bus);
                let arg1 = self.pop_stack(bus);
                if arg1.tag() != DataType::Fixnum || arg2.tag() != DataType::Fixnum {
                    return Err(format!("two-operand-fixnum-type-error: ALU requires Fixnum operands, got {:?} and {:?}", arg1.tag(), arg2.tag()));
                }
                let alu_ctrl = self.registers.alu_and_rotate_control.data();
                let alu_res = AluSubprimitives::alu_compute(alu_ctrl, arg1.data(), arg2.data(), &mut self.rotate_latch)?;
                self.alu_overflow = alu_res.overflow;
                self.alu_borrow = alu_res.borrow;
                self.alu_less_than = alu_res.less_than;
                if let Some(cin) = alu_res.new_carry_in {
                    let updated_ctrl = (alu_ctrl & !(1 << 10)) | (cin << 10);
                    self.registers.alu_and_rotate_control = Word::new(CdrCode::Next, DataType::Fixnum, updated_ctrl);
                }
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, alu_res.result));
            }

            op::POINTER_PLUS => {
                let op2 = if inst.mode == AddressingMode::Immediate {
                    (inst.offset as i8 as i32) as u32
                } else {
                    self.read_operand(inst, bus).data()
                };
                let sum = self.state.tos.data().wrapping_add(op2);
                self.state.tos = self.state.tos.with_data(sum);
                bus.write_word(self.state.sp, self.state.tos);
            }

            op::POINTER_DIFFERENCE => {
                let op2 = if inst.mode == AddressingMode::Immediate {
                    (inst.offset as i8 as i32) as u32
                } else {
                    self.read_operand(inst, bus).data()
                };
                let diff = self.state.tos.data().wrapping_sub(op2);
                self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, diff);
                bus.write_word(self.state.sp, self.state.tos);
            }

            op::POINTER_INCREMENT => {
                let addr = self.get_operand_address(inst);
                let old = bus.read_word(addr);
                let updated = old.with_data(old.data().wrapping_add(1));
                bus.write_word(addr, updated);
                if addr == self.state.sp {
                    self.state.tos = updated;
                }
            }

            // ============================================================
            // Lists & Memory
            // ============================================================
            op::CAR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = self.car_internal(bus, cell_ptr);
                self.push_stack(bus, car);
            }

            op::CDR => {
                let cell_ptr = self.read_operand(inst, bus);
                let cdr = self.cdr_internal(bus, cell_ptr);
                self.push_stack(bus, cdr);
            }

            op::SET_TO_CAR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = self.car_internal(bus, cell_ptr);
                let updated = Word::new(cell_ptr.cdr(), car.tag(), car.data());
                self.write_operand(inst, updated, bus);
            }

            op::SET_TO_CDR => {
                let cell_ptr = self.read_operand(inst, bus);
                let cdr = self.cdr_internal(bus, cell_ptr);
                let updated = Word::new(cell_ptr.cdr(), cdr.tag(), cdr.data());
                self.write_operand(inst, updated, bus);
            }

            op::SET_TO_CDR_PUSH_CAR => {
                let cell_ptr = self.read_operand(inst, bus);
                let car = self.car_internal(bus, cell_ptr);
                let cdr = self.cdr_internal(bus, cell_ptr);
                let updated = Word::new(cell_ptr.cdr(), cdr.tag(), cdr.data());
                self.write_operand(inst, updated, bus);
                self.push_stack(bus, car);
            }

            op::RPLACA | op::RPLACD => {
                let new_val = self.read_operand(inst, bus);
                let cell_ptr = self.pop_stack(bus);
                let target_addr = if cell_ptr.tag() == DataType::Locative {
                    Address(cell_ptr.data())
                } else if cell_ptr.tag() == DataType::List {
                    if inst.opcode == op::RPLACA {
                        Address(cell_ptr.data())
                    } else {
                        let car_word = bus.read_word(Address(cell_ptr.data()));
                        if car_word.cdr() == CdrCode::Normal {
                            Address(cell_ptr.data() + 1)
                        } else {
                            Address(cell_ptr.data())
                        }
                    }
                } else {
                    Address(cell_ptr.data())
                };
                let old_word = bus.read_word(target_addr);
                let updated = Word::new(old_word.cdr(), new_val.tag(), new_val.data());
                bus.write_word(target_addr, updated);
            }

            op::MEMORY_READ => {
                let cycle = ((inst.operand_10 & 0o1700) >> 6) as u8;
                let fixnum_only = (inst.operand_10 & 0o40) != 0;
                let cdr_next = (inst.operand_10 & 0o20) != 0;

                let mut curr_vma = self.state.tos.data();
                let mut final_word = Word::new(CdrCode::Next, DataType::Null, 0);

                for _ in 0..16 {
                    let target_addr = Self::resolve_target_address(curr_vma);
                    let word = bus.read_word(target_addr);
                    final_word = word;
                    let follow = match cycle {
                        6 | 7 => word.tag() == DataType::HeaderForward,
                        11 | 12 | 8 | 10 => false,
                        _ => word.is_forward(),
                    };
                    if follow {
                        curr_vma = word.data();
                    } else {
                        break;
                    }
                }

                if fixnum_only && final_word.tag() != DataType::Fixnum {
                    return self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, curr_vma)),
                    );
                }

                let mut result = final_word;
                if cdr_next {
                    result = result.with_cdr(CdrCode::Next);
                }
                self.state.tos = result;
                bus.write_word(self.state.sp, result);
            }

            op::MEMORY_READ_HEADER => {
                // Opcode 0o117 is %memory-read-address (defopcode %memory-read-address 117 (2 1 (10-bit-immediate)))
                let cycle = ((inst.operand_10 & 0o1700) >> 6) as u8;
                let fixnum_only = (inst.operand_10 & 0o40) != 0;
                let cdr_next = (inst.operand_10 & 0o20) != 0;

                let mut curr_vma = self.state.tos.data();
                let mut final_word = Word::new(CdrCode::Next, DataType::Null, 0);

                for _ in 0..16 {
                    let target_addr = Self::resolve_target_address(curr_vma);
                    let word = bus.read_word(target_addr);
                    final_word = word;
                    let follow = match cycle {
                        6 | 7 => word.tag() == DataType::HeaderForward,
                        11 | 12 | 8 | 10 => false,
                        _ => word.is_forward(),
                    };
                    if follow {
                        curr_vma = word.data();
                    } else {
                        break;
                    }
                }

                if fixnum_only && final_word.tag() != DataType::Fixnum {
                    return self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, curr_vma)),
                    );
                }

                let mut result = Word::new(self.state.tos.cdr(), self.state.tos.tag(), curr_vma);
                if cdr_next {
                    result = result.with_cdr(CdrCode::Next);
                }
                self.state.tos = result;
                bus.write_word(self.state.sp, result);
            }

            op::MEMORY_WRITE => {
                let val = self.read_operand(inst, bus);
                let addr_word = self.pop_stack(bus);
                let target_addr = Self::resolve_target_address(addr_word.data());
                bus.write_word(target_addr, val);
            }

            op::P_STORE_CONTENTS => {
                let val = self.read_operand(inst, bus);
                let addr_word = self.pop_stack(bus);
                let target_addr = Self::resolve_target_address(addr_word.data());
                let old_word = bus.read_word(target_addr);
                let updated = Word::new(old_word.cdr(), val.tag(), val.data());
                bus.write_word(target_addr, updated);
            }

            op::STORE_CONDITIONAL => {
                let new_val = self.read_operand(inst, bus);
                let old_val = self.pop_stack(bus);
                let loc_val = self.pop_stack(bus);
                if loc_val.tag() != DataType::Locative {
                    return Err(format!("operand-1-type-error: STORE_CONDITIONAL requires Locative, got {:?}", loc_val.tag()));
                }
                let addr = Address(loc_val.data());
                let cur_word = bus.read_word(addr);
                if cur_word.tag_bits() == old_val.tag_bits() && cur_word.data() == old_val.data() {
                    let written = Word::new(cur_word.cdr(), new_val.tag(), new_val.data());
                    bus.write_word(addr, written);
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS));
                } else {
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
                }
            }

            op::TAG => {
                let obj = self.read_operand(inst, bus);
                let tag_num = (obj.tag_bits() & 0x3F) as u32;
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, tag_num));
            }

            op::SET_TAG => {
                let tag_val = self.read_operand(inst, bus);
                if tag_val.tag() != DataType::Fixnum {
                    return Err(format!("one-operand-fixnum-type-error: SET_TAG requires Fixnum tag, got {:?}", tag_val.tag()));
                }
                let new_tag = DataType::from_bits((tag_val.data() & 0x3F) as u8);
                self.state.tos = Word::new(self.state.tos.cdr(), new_tag, self.state.tos.data());
                bus.write_word(self.state.sp, self.state.tos);
            }

            op::DEREFERENCE => {
                let var = self.read_operand(inst, bus);
                let mut curr = var;
                for _ in 0..16 {
                    match curr.tag() {
                        DataType::OneQForward
                        | DataType::ElementForward
                        | DataType::HeaderForward => {
                            curr = bus.read_word(Address(curr.data()));
                        }
                        DataType::LogicVariable => {
                            curr = Word::new(CdrCode::Next, DataType::OneQForward, curr.data());
                            break;
                        }
                        _ => break,
                    }
                }
                self.push_stack(bus, curr);
            }

            op::MERGE_CDR_NO_POP => {
                let op_addr = self.get_operand_address(inst);
                let op_word = bus.read_word(op_addr);
                let new_tos = Word::new(op_word.cdr(), self.state.tos.tag(), self.state.tos.data());
                self.state.tos = new_tos;
                bus.write_word(self.state.sp, new_tos);
            }

            op::SET_CDR_CODE_1 | op::SET_CDR_CODE_2 => {
                let op_addr = self.get_operand_address(inst);
                let w = bus.read_word(op_addr);
                let new_cdr = if inst.opcode == op::SET_CDR_CODE_1 {
                    CdrCode::Illegal
                } else {
                    CdrCode::Normal
                };
                let updated = Word::new(new_cdr, w.tag(), w.data());
                bus.write_word(op_addr, updated);
                if op_addr == self.state.sp {
                    self.state.tos = updated;
                }
            }

            op::MEMBER => {
                let list_arg = self.read_operand(inst, bus);
                let item = self.state.tos;
                let mut curr = list_arg;
                let mut found = None;
                while !Self::is_nil(curr) && curr.data() != 0 {
                    if curr.tag() != DataType::List {
                        return Err(format!("ListTypeException: MEMBER expected list, got {:?}", curr.tag()));
                    }
                    let car_word = bus.read_word(Address(curr.data()));
                    if car_word.tag_bits() == item.tag_bits() && car_word.data() == item.data() {
                        found = Some(Word::new(CdrCode::Next, DataType::List, curr.data()));
                        break;
                    }
                    curr = match car_word.cdr() {
                        CdrCode::Next => Word::new(CdrCode::Next, DataType::List, curr.data() + 1),
                        CdrCode::Normal => bus.read_word(Address(curr.data() + 1)),
                        CdrCode::Illegal => Word::new(CdrCode::Next, DataType::Nil, 0),
                        _ => Word::new(CdrCode::Next, DataType::Nil, 0),
                    };
                }
                let res = found.unwrap_or_else(|| Word::new(CdrCode::Next, DataType::Nil, 0));
                self.state.tos = res;
                bus.write_word(self.state.sp, self.state.tos);
            }

            op::ASSOC => {
                let alist_arg = self.read_operand(inst, bus);
                let item = self.state.tos;
                let mut curr = alist_arg;
                let mut found = None;
                while !Self::is_nil(curr) && curr.data() != 0 {
                    if curr.tag() != DataType::List {
                        return Err(format!("ListTypeException: ASSOC expected list, got {:?}", curr.tag()));
                    }
                    let pair_word = bus.read_word(Address(curr.data()));
                    if !Self::is_nil(pair_word) && pair_word.data() != 0 {
                        if pair_word.tag() != DataType::List {
                            return Err(format!("assoc-list-element-not-list: expected pair in alist, got {:?}", pair_word.tag()));
                        }
                        let key_word = bus.read_word(Address(pair_word.data()));
                        if key_word.tag_bits() == item.tag_bits() && key_word.data() == item.data() {
                            found = Some(Word::new(CdrCode::Next, DataType::List, pair_word.data()));
                            break;
                        }
                    }
                    curr = match pair_word.cdr() {
                        CdrCode::Next => Word::new(CdrCode::Next, DataType::List, curr.data() + 1),
                        CdrCode::Normal => bus.read_word(Address(curr.data() + 1)),
                        CdrCode::Illegal => Word::new(CdrCode::Next, DataType::Nil, 0),
                        _ => Word::new(CdrCode::Next, DataType::Nil, 0),
                    };
                }
                let res = found.unwrap_or_else(|| Word::new(CdrCode::Next, DataType::Nil, 0));
                self.state.tos = res;
                bus.write_word(self.state.sp, self.state.tos);
            }

            op::RGETF => {
                let plist_arg = self.read_operand(inst, bus);
                let key = self.state.tos;
                let mut scratch = plist_arg;
                loop {
                    if Self::is_nil(scratch) || scratch.data() == 0 {
                        self.state.tos = Word::new(CdrCode::Next, DataType::Nil, 0);
                        bus.write_word(self.state.sp, self.state.tos);
                        self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
                        break;
                    }
                    if scratch.tag() == DataType::Locative {
                        scratch = bus.read_word(Self::resolve_target_address(scratch.data()));
                        continue;
                    }
                    if scratch.tag() != DataType::List {
                        return Err(format!("ListTypeException: RGETF expected list, got {:?} ({:#x})", scratch.tag(), scratch.data()));
                    }
                    let car = bus.read_word(Self::resolve_target_address(scratch.data()));
                    let cdr = match car.cdr() {
                        CdrCode::Next => Word::new(CdrCode::Next, DataType::List, scratch.data().wrapping_add(1)),
                        CdrCode::Normal => bus.read_word(Self::resolve_target_address(scratch.data().wrapping_add(1))),
                        _ => Word::new(CdrCode::Next, DataType::Nil, 0),
                    };

                    if car.tag_bits() == key.tag_bits() && car.data() == key.data() {
                        if cdr.tag() == DataType::List {
                            let val = bus.read_word(Self::resolve_target_address(cdr.data()));
                            self.state.tos = Word::new(CdrCode::Next, val.tag(), val.data());
                            bus.write_word(self.state.sp, self.state.tos);
                            self.push_stack(bus, Word::new(CdrCode::Next, DataType::List, cdr.data()));
                            break;
                        } else {
                            return Err("odd-length plist in RGETF (key found without value)".to_string());
                        }
                    } else {
                        scratch = if Self::is_nil(cdr) || cdr.data() == 0 {
                            Word::new(CdrCode::Next, DataType::Nil, 0)
                        } else if cdr.tag() == DataType::List {
                            let cdr_elem = bus.read_word(Self::resolve_target_address(cdr.data()));
                            match cdr_elem.cdr() {
                                CdrCode::Next => Word::new(CdrCode::Next, DataType::List, cdr.data().wrapping_add(1)),
                                CdrCode::Normal => bus.read_word(Self::resolve_target_address(cdr.data().wrapping_add(1))),
                                _ => Word::new(CdrCode::Next, DataType::Nil, 0),
                            }
                        } else {
                            return Err(format!("Illegal operand in RGETF: cdr is {:?}", cdr.tag()));
                        };
                    }
                }
                self.sync_registers_from_state();
            }

            op::UNIFY => {
                let term2 = self.read_operand(inst, bus);
                let term1 = self.pop_stack(bus);
                if term1.tag_bits() == term2.tag_bits() && term1.data() == term2.data() {
                    // Identical terms unify trivially
                } else {
                    return Err(format!("unify-exception: trap to Lisp unification handler for term1={:?} term2={:?}", term1, term2));
                }
            }

            op::LOGIC_TAIL_TEST => {
                let loc = self.read_operand(inst, bus);
                let res = match loc.tag() {
                    DataType::List | DataType::ListInstance => {
                        Word::new(CdrCode::Next, DataType::Nil, 0)
                    }
                    DataType::OneQForward => {
                        Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS)
                    }
                    _ => {
                        return Err(format!("logic-tail-test-exception: invalid tag for logic tail test: {:?}", loc.tag()));
                    }
                };
                self.push_stack(bus, res);
            }

            op::PUSH_GLOBAL_LOGIC_VARIABLE => {
                let addr = self.bar[2].base;
                let evc = Word::new(CdrCode::Next, DataType::OneQForward, addr.as_u32());
                bus.write_word(addr, evc);
                self.bar[2].base = self.bar[2].base + 1;
                self.push_stack(bus, evc);
            }

            op::PUSH_LOCAL_LOGIC_VARIABLES => {
                let count_word = self.read_operand(inst, bus);
                if count_word.tag() == DataType::Fixnum {
                    let n = count_word.data() as usize;
                    for _ in 0..n {
                        self.state.sp = self.state.sp + 1;
                        let lvar = Word::new(CdrCode::Next, DataType::LogicVariable, self.state.sp.as_u32());
                        bus.write_word(self.state.sp, lvar);
                        self.state.tos = lvar;
                    }
                    if n > 0 {
                        self.sync_registers_from_state();
                    }
                } else {
                    tracing::trace!("PUSH_LOCAL_LOGIC_VARIABLES operand is not Fixnum: {:?}", count_word.tag());
                }
            }

            op::BLOCK_0_WRITE..=op::BLOCK_3_WRITE => {
                let bar_idx = (inst.opcode - op::BLOCK_0_WRITE) as usize;
                let bar_val = self.registers.bar[bar_idx];
                let vma = bar_val.data();
                let val = self.read_operand(inst, bus);
                bus.write_word(Address(vma), val);

                let next_vma = vma.wrapping_add(1);
                self.registers.bar[bar_idx] = Word::new(bar_val.cdr(), bar_val.tag(), next_vma);
                self.bar[bar_idx].base = Address(next_vma);
            }

            op::BLOCK_0_READ..=op::BLOCK_3_READ => {
                let bar_idx = (inst.opcode - op::BLOCK_0_READ) as usize;
                let bar_val = self.registers.bar[bar_idx];
                let vma = bar_val.data();

                let op = (inst.raw & 0x3FF) as u32;
                let no_increment = (op & 4) != 0;
                let cdr_code_next = (op & 16) != 0;
                let fixnum_only = (op & 32) != 0;

                let mut val = bus.read_word(Address(vma));
                if fixnum_only && val.tag() != DataType::Fixnum {
                    return Err(format!("block-read-fixnum-only violation: got {:?}", val.tag()));
                }
                if cdr_code_next {
                    val = Word::new(CdrCode::Next, val.tag(), val.data());
                }

                if !no_increment {
                    let next_vma = vma.wrapping_add(1);
                    self.registers.bar[bar_idx] = Word::new(bar_val.cdr(), bar_val.tag(), next_vma);
                    self.bar[bar_idx].base = Address(next_vma);
                }

                self.push_stack(bus, val);
            }

            op::BLOCK_0_READ_SHIFT..=op::BLOCK_3_READ_SHIFT => {
                let bar_idx = (inst.opcode - op::BLOCK_0_READ_SHIFT) as usize;
                let bar_val = self.registers.bar[bar_idx];
                let vma = bar_val.data();

                let op = (inst.raw & 0x3FF) as u32;
                let no_increment = (op & 4) != 0;
                let cdr_code_next = (op & 16) != 0;
                let fixnum_only = (op & 32) != 0;

                let mut val = bus.read_word(Address(vma));
                if fixnum_only && val.tag() != DataType::Fixnum {
                    return Err(format!("block-read-shift-fixnum-only violation: got {:?}", val.tag()));
                }
                if cdr_code_next {
                    val = Word::new(CdrCode::Next, val.tag(), val.data());
                }

                if !no_increment {
                    let next_vma = vma.wrapping_add(1);
                    self.registers.bar[bar_idx] = Word::new(bar_val.cdr(), bar_val.tag(), next_vma);
                    self.bar[bar_idx].base = Address(next_vma);
                }

                let alu_and_rotate = self.registers.alu_and_rotate_control.data();
                // ALUFunctionByte (class 1), DPB (func 1), enable rotate latch (bit 12), bgnd = rotate latch (bgnd 1)
                let alu_ctrl = (1 << 14) | (1 << 13) | (1 << 12) | (1 << 10) | (alu_and_rotate & 0x3FF);
                let alu_res = crate::subprimitives::AluSubprimitives::alu_compute(
                    alu_ctrl,
                    val.data(),
                    val.data(),
                    &mut self.rotate_latch,
                )?;
                let shifted_val = Word::new(val.cdr(), val.tag(), alu_res.result);
                self.push_stack(bus, shifted_val);
            }

            op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
                let arr_ptr = self.read_operand(inst, bus);
                if arr_ptr.tag() == DataType::Fixnum
                    || arr_ptr.tag() == DataType::Symbol
                    || arr_ptr.tag() == DataType::List
                    || arr_ptr.tag() == DataType::Character
                {
                    return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
                }
                if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
                    self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, 0));
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                    return Ok(());
                }
                let addr = Address(arr_ptr.data());
                let header = bus.read_word(addr);
                let len = if header.tag() == DataType::HeaderI {
                    header.data() & 0x7FFF
                } else {
                    header.data() & 0x00FF_FFFF
                };
                self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, header.data()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, (addr + 1).as_u32()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
                let _ = crate::subprimitives::BarSubprimitives::setup_array(&mut self.bar[0], header, addr);
            }

            op::BIND_LOCATIVE => {
                let loc = self.read_operand(inst, bus);
                let old_val = bus.read_word(Address(loc.data()));
                bus.write_word(self.binding_stack_pointer + 1, loc);
                bus.write_word(self.binding_stack_pointer + 2, old_val);
                self.binding_stack_pointer = self.binding_stack_pointer + 2;
                self.state.control |= 0x1;
                self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
            }

            op::BIND_LOCATIVE_TO_VALUE => {
                let new_val = self.read_operand(inst, bus);
                let loc = self.pop_stack(bus);
                let old_val = bus.read_word(Address(loc.data()));
                bus.write_word(self.binding_stack_pointer + 1, loc);
                bus.write_word(self.binding_stack_pointer + 2, old_val);
                self.binding_stack_pointer = self.binding_stack_pointer + 2;
                bus.write_word(Address(loc.data()), new_val);
                self.state.control |= 0x1;
                self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
            }

            op::RESTORE_BINDING_STACK => {
                let target_bsp = self.read_operand(inst, bus).data();
                while self.binding_stack_pointer.as_u32() > target_bsp && self.binding_stack_pointer.as_u32() >= 2 {
                    let old_val = bus.read_word(self.binding_stack_pointer);
                    let loc = bus.read_word(self.binding_stack_pointer - 1);
                    bus.write_word(Address(loc.data()), old_val);
                    self.binding_stack_pointer = self.binding_stack_pointer - 2;
                }
                self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
            }

            op::UNBIND_N => {
                let count = if inst.offset > 0 { inst.offset as usize } else { self.pop_stack(bus).data() as usize };
                for _ in 0..count {
                    if self.binding_stack_pointer.as_u32() >= 2 {
                        let old_val = bus.read_word(self.binding_stack_pointer);
                        let loc = bus.read_word(self.binding_stack_pointer - 1);
                        bus.write_word(Address(loc.data()), old_val);
                        self.binding_stack_pointer = self.binding_stack_pointer - 2;
                    }
                }
                self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
                self.registers.write(reg::BINDING_STACK_POINTER, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
            }

            op::CATCH_OPEN => {
                let newpointer = self.state.sp;
                let unwindprotect = (inst.offset & 1) != 0;

                // Push cbp[1]: binding stack pointer (CDR = unwindprotect ? Nil : Next)
                let bsp_cdr = if unwindprotect { CdrCode::Nil } else { CdrCode::Next };
                self.push_stack(bus, Word::new(bsp_cdr, DataType::Locative, self.binding_stack_pointer.as_u32()));

                // Push cbp[2]: previous catch block pointer
                // prev_flags = (extra_arg << 1) | cleanup_catch
                let extra_arg = (self.state.control >> 8) & 1;
                let cleanup_catch = (self.state.control >> 26) & 1;
                let prev_flags = ((extra_arg << 1) | cleanup_catch) as u8;
                let old_cbp = self.registers.read(reg::CATCH_BLOCK_POINTER).unwrap_or(Word::new(CdrCode::Next, DataType::Nil, 0));
                self.push_stack(bus, Word::new(CdrCode::from_bits(prev_flags), old_cbp.tag(), old_cbp.data()));

                // If not unwind-protect, push cbp[3]: continuation
                if !unwindprotect {
                    let cont = self.registers.read(reg::CONTINUATION).unwrap_or(Word::new(CdrCode::Next, DataType::EvenPc, 0));
                    let dest_cdr = (inst.offset >> 6) & 0x3;
                    self.push_stack(bus, Word::new(CdrCode::from_bits(dest_cdr), cont.tag(), cont.data()));
                }

                // Update CatchBlockPointer
                self.registers.write(reg::CATCH_BLOCK_POINTER, Word::new(CdrCode::Next, DataType::Locative, newpointer.as_u32()));

                // Set ControlCleanupCatch (bit 26)
                self.state.control |= 1 << 26;
                self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
                self.sync_registers_from_state();
            }

            op::CATCH_CLOSE => {
                let cbp_word = self.registers.read(reg::CATCH_BLOCK_POINTER).unwrap_or(Word::new(CdrCode::Next, DataType::Nil, 0));
                let cbp_addr = Address(cbp_word.data());
                let cbp0 = bus.read_word(cbp_addr);
                let cbp1 = bus.read_word(cbp_addr + 1);
                let cbp2 = bus.read_word(cbp_addr + 2);

                // Restore binding stack if needed
                let target_bsp = cbp1.data();
                while self.binding_stack_pointer.as_u32() > target_bsp && self.binding_stack_pointer.as_u32() >= 2 {
                    let old_val = bus.read_word(self.binding_stack_pointer);
                    let loc = bus.read_word(self.binding_stack_pointer - 1);
                    bus.write_word(Address(loc.data()), old_val);
                    self.binding_stack_pointer = self.binding_stack_pointer - 2;
                }
                self.registers.write(reg::BAR0, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));
                self.registers.write(reg::BINDING_STACK_POINTER, Word::new(CdrCode::Next, DataType::Locative, self.binding_stack_pointer.as_u32()));

                // Restore ExtraArgument (bit 8) and CleanupCatch (bit 26) from cbp[2].cdr()
                let cbp2_cdr = cbp2.cdr().as_bits();
                let extra_arg = (cbp2_cdr >> 1) & 1;
                let cleanup_catch = cbp2_cdr & 1;

                self.state.control = (self.state.control & !(1 << 8)) | ((extra_arg as u32) << 8);
                self.state.control = (self.state.control & !(1 << 26)) | ((cleanup_catch as u32) << 26);
                self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));

                // Restore CatchBlockPointer to cbp[2] with CDR Next
                self.registers.write(reg::CATCH_BLOCK_POINTER, cbp2.with_cdr(CdrCode::Next));

                // Check unwind-protect: bit 0 of cbp[1].cdr()
                let unwindprotect = (cbp1.cdr().as_bits() & 1) != 0;
                if unwindprotect {
                    let next_pc = self.state.pc;
                    let cleanup_in_progress = (self.state.control >> 23) & 1;
                    let ret_cdr = CdrCode::from_bits(2 | (cleanup_in_progress as u8));
                    let next_pc_tag = if next_pc.phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
                    self.push_stack(bus, Word::new(ret_cdr, next_pc_tag, next_pc.address.as_u32()));

                    self.state.control |= 1 << 23; // ControlCleanupInProgress = 1
                    self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));

                    let target_phase = if cbp0.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                    self.state.pc = Pc::new(Address(cbp0.data()), target_phase);
                }
                self.sync_registers_from_state();
            }

            op::EPHEMERALP => {
                let _val = self.read_operand(inst, bus);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
            }

            op::START_CALL => {
                let fn_val = self.read_operand(inst, bus);
                let ret_pc = self.state.pc;
                if let Err(err) = crate::subprimitives::FrameSubprimitives::start_call(
                    &mut self.state,
                    &mut self.registers,
                    bus,
                    fn_val,
                    ret_pc,
                    self.trace_ssp,
                ) {
                    self.state.halted = true;
                    return Err(format!("StartCall error at PC {:?}: {}", inst_pc, err));
                }
            }

            op::FINISH_CALL_N | op::FINISH_CALL_N_APPLY | op::FINISH_CALL_TOS | op::FINISH_CALL_TOS_APPLY => {
                let is_apply = inst.opcode == op::FINISH_CALL_N_APPLY || inst.opcode == op::FINISH_CALL_TOS_APPLY;
                let n_args_plus_1 = if inst.opcode == op::FINISH_CALL_TOS || inst.opcode == op::FINISH_CALL_TOS_APPLY {
                    self.pop_stack(bus).data().saturating_add(1)
                } else {
                    inst.raw & 0xFF
                };
                let val_disp = (inst.raw >> 8) & 0x3;
                let return_pc = self.state.pc;

                if let Err(err) = crate::subprimitives::FrameSubprimitives::finish_call(
                    &mut self.state,
                    &mut self.registers,
                    bus,
                    n_args_plus_1,
                    val_disp,
                    is_apply,
                    return_pc,
                    self.trace_ssp,
                ) {
                    self.state.halted = true;
                    return Err(format!("FinishCall error at PC {:?}: {}", inst_pc, err));
                }
                self.sync_registers_from_state();
            }

            op::RETURN_SINGLE => {
                let return_val = match inst.operand_10 {
                    0 | 0o1000 => bus.read_word(self.state.sp),
                    0o40 | 0o1040 => self.registers.read(reg::CONSTANT_NIL).unwrap_or_else(|| Word::new(CdrCode::Next, DataType::Nil, 0)),
                    0o41 | 0o1041 => self.registers.read(reg::CONSTANT_T).unwrap_or_else(|| Word::new(CdrCode::Next, DataType::Symbol, 0o001011005)),
                    regno => if let Some(w) = self.registers.read(regno as u32) {
                        w
                    } else {
                        self.read_operand(inst, bus)
                    },
                };

                if let Err(err) = crate::subprimitives::FrameSubprimitives::return_single(
                    &mut self.state,
                    &mut self.registers,
                    bus,
                    return_val,
                    self.trace_ssp,
                ) {
                    self.state.halted = true;
                    return Err(format!("ReturnSingle error at PC {:?}: {}", inst_pc, err));
                }
                self.sync_registers_from_state();
            }

            op::RETURN_MULTIPLE | op::RETURN_KLUDGE => {
                let count = if inst.offset > 0 {
                    inst.offset as usize
                } else if inst.is_pop() {
                    self.pop_stack(bus).data() as usize
                } else {
                    0
                };
                let mut vals = Vec::with_capacity(count);
                for _ in 0..count {
                    vals.push(self.pop_stack(bus));
                }
                while self.state.fp.as_u32() > 0 {
                    let val_disp = (self.state.control >> 18) & 0x3;
                    let ret_cont = bus.read_word(self.state.fp);
                    let control_register = bus.read_word(self.state.fp + 1);

                    let caller_frame_size = (self.state.control >> 9) & 0xFF;
                    let arg_size = control_register.data() & 0xFF;

                    if val_disp != 2 {
                        // Not ValueDispositionReturn: PC comes from CONTINUATION register
                        let cont = self.registers.read(reg::CONTINUATION).unwrap_or(ret_cont);
                        let phase = if cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                        self.state.pc = Pc::new(Address(cont.data()), phase);
                    }
                    // Restore caller's continuation from saved FP[0]
                    self.registers.write(reg::CONTINUATION, ret_cont);

                    let caller_fp = if self.state.fp.as_u32() >= caller_frame_size {
                        self.state.fp - caller_frame_size
                    } else {
                        Address(0)
                    };

                    self.state.sp = Address(self.state.fp.as_u32().saturating_sub(1));
                    self.state.tos = bus.read_word(self.state.sp);
                    self.state.fp = caller_fp;
                    self.state.lp = self.state.fp + arg_size;
                    self.state.control = control_register.data();
                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                    self.sync_registers_from_state();

                    if val_disp == 2 {
                        // ValueDispositionReturn: Tail-call return. Unwind caller frame as well.
                        continue;
                    }

                    match val_disp {
                        0 => {
                            // ValueDispositionEffect: Discard all values; caller SP remains at caller's initial SP.
                        }
                        1 => {
                            // ValueDispositionValue: If N > 1, return ONLY primary value V0. If N == 0, push Nil.
                            if count == 0 {
                                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
                            } else {
                                let v0 = vals.last().unwrap();
                                self.push_stack(bus, Word::new(CdrCode::Next, v0.tag(), v0.data()));
                            }
                        }
                        3 => {
                            // ValueDispositionMultiple: Push all N values (V0..VN-1) to caller stack, and THEN push Fixnum N to TOS.
                            for v in vals.iter().rev() {
                                self.push_stack(bus, Word::new(CdrCode::Next, v.tag(), v.data()));
                            }
                            self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, count as u32));
                        }
                        _ => {
                            for v in vals.iter().rev() {
                                self.push_stack(bus, *v);
                            }
                        }
                    }
                    break;
                }
            }

            op::COPROCESSOR_READ => {
                let reg_num = inst.raw & 0x3FF;
                let word = match reg_num {
                    0o1002 => { // CoprocessorRegisterMicrosecondClock
                        let now = std::time::SystemTime::now()
                            .duration_since(std::time::UNIX_EPOCH)
                            .unwrap_or_default();
                        Word::new(CdrCode::Next, DataType::Fixnum, now.as_micros() as u32)
                    }
                    0o1203 => { // CoprocessorRegisterCalendarClock
                        Word::new(CdrCode::Next, DataType::Fixnum, current_calendar_clock())
                    }
                    0o1210 => { // CoprocessorRegisterConsoleInputAvailableP
                        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
                        let sigs = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
                        let mut input_avail = (sigs & crate::life_support::comm_area::signal::ColdLoadInputSignal) != 0;

                        let cl_ptr = bus.read_word(comm_base + crate::life_support::comm_area::slot::COLD_LOAD_CHANNEL).data();
                        if cl_ptr != crate::life_support::comm_area::NULL_EMB_PTR {
                            let cl_addr = crate::life_support::comm_area::from_emb_ptr(cl_ptr);
                            let kbd_ptr = bus.read_word(cl_addr + 3).data();
                            if kbd_ptr != crate::life_support::comm_area::NULL_EMB_PTR {
                                let kbd_addr = crate::life_support::comm_area::from_emb_ptr(kbd_ptr);
                                let put = bus.read_word(kbd_addr + 2).data();
                                let take = bus.read_word(kbd_addr + 3).data();
                                if put != take {
                                    input_avail = true;
                                }
                            }
                        }

                        if input_avail {
                            Word::new(CdrCode::Next, DataType::Symbol, 0o001011005) // Symbol T
                        } else {
                            Word::new(CdrCode::Next, DataType::Symbol, 0o001011000) // Symbol NIL
                        }
                    }
                    0o1211 => { // CoprocessorRegisterWaitForEvent
                        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
                        let sigs = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
                        if sigs != 0 {
                            self.waiting_for_event = false;
                            self.interrupt_pending = true;
                        }
                        Word::new(CdrCode::Next, DataType::Symbol, 0o001011005) // Symbol T
                    }
                    0o1000..=0o1017 => { // MacIvory hardware registers
                        Word::new(CdrCode::Next, DataType::Fixnum, 0)
                    }
                    _ => Word::new(CdrCode::Next, DataType::Fixnum, 0),
                };
                self.push_stack(bus, word);
            }

            op::COPROCESSOR_WRITE => {
                let val = self.pop_stack(bus);
                let reg_num = inst.raw & 0x3FF;
                match reg_num {
                    0o1010 => {
                        // Host Interrupt / micrDiagnosticAddress: Notify life-support without clobbering signal bits
                        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
                        if val.data() != 0 {
                            let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::GUEST_TO_HOST_SIGNALS).data();
                            bus.write_word(
                                comm_base + crate::life_support::comm_area::slot::GUEST_TO_HOST_SIGNALS,
                                Word::new(CdrCode::Next, DataType::Fixnum, cur | val.data()),
                            );
                        }
                    }
                    0o1201 | 0o1202 => {
                        // FlushStackCache (0o1201) / FlushIDCaches (0o1202): caches coherent in emulator
                    }
                    0o1211 => {
                        // WaitForEvent
                        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
                        let sigs = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
                        if sigs != 0 {
                            self.waiting_for_event = false;
                            self.interrupt_pending = true;
                        } else {
                            self.waiting_for_event = true;
                        }
                    }
                    _ => {}
                }
            }

            op::LDB => {
                let rotation = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let from = self.pop_stack(bus);
                if matches!(from.tag(), DataType::List | DataType::Nil | DataType::Symbol | DataType::Locative | DataType::Character) {
                    return Err(format!("ldb-type-error: LDB rejects tag {:?}", from.tag()));
                }
                let result = crate::subprimitives::AluSubprimitives::ldb_rotated(size, rotation, from.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, result));
            }

            op::CHAR_LDB => {
                let rotation = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let from = self.pop_stack(bus);
                if from.tag() != DataType::Character {
                    return Err(format!("char-ldb-type-error: CHAR_LDB requires Character operand, got {:?}", from.tag()));
                }
                let result = crate::subprimitives::AluSubprimitives::ldb_rotated(size, rotation, from.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, result));
            }

            op::DPB => {
                let position = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let integer = self.pop_stack(bus);
                let newbyte = self.pop_stack(bus);
                if matches!(integer.tag(), DataType::List | DataType::Nil | DataType::Symbol | DataType::Locative)
                    || matches!(newbyte.tag(), DataType::List | DataType::Nil | DataType::Symbol | DataType::Locative)
                {
                    return Err(format!("dpb-type-error: DPB rejects operand tags: {:?} and {:?}", integer.tag(), newbyte.tag()));
                }
                let result = crate::subprimitives::AluSubprimitives::dpb(
                    newbyte.data(),
                    size,
                    position,
                    integer.data(),
                );
                self.push_stack(bus, Word::new(CdrCode::Next, integer.tag(), result));
            }

            op::CHAR_DPB => {
                let position = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let integer = self.pop_stack(bus);
                let newbyte = self.pop_stack(bus);
                if integer.tag() != DataType::Character {
                    return Err(format!("char-dpb-type-error: CHAR_DPB requires Character target, got {:?}", integer.tag()));
                }
                if newbyte.tag() != DataType::Fixnum {
                    return Err(format!("char-dpb-type-error: CHAR_DPB requires Fixnum newbyte, got {:?}", newbyte.tag()));
                }
                let result = crate::subprimitives::AluSubprimitives::dpb(
                    newbyte.data(),
                    size,
                    position,
                    integer.data(),
                );
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Character, result));
            }

            op::P_LDB => {
                let rotation = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let ptr = self.pop_stack(bus);
                let mem_word = bus.read_word(Address(ptr.data()));
                let result = AluSubprimitives::ldb_rotated(size, rotation, mem_word.data());
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, result));
            }

            op::P_TAG_LDB => {
                let rotation = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let ptr = self.pop_stack(bus);
                let mem_word = bus.read_word(Address(ptr.data()));
                let tag_byte = ((mem_word.as_u64() >> 32) & 0xFF) as u32;
                let result = AluSubprimitives::ldb_rotated(size, rotation, tag_byte);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, result));
            }

            op::P_DPB => {
                let position = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let ptr = self.pop_stack(bus);
                let newbyte = self.pop_stack(bus);
                if newbyte.tag() != DataType::Fixnum {
                    return Err(format!("%p-dpb-type-error: P_DPB requires Fixnum newbyte, got {:?}", newbyte.tag()));
                }
                let addr = Address(ptr.data());
                let mem_word = bus.read_word(addr);
                let new_payload = AluSubprimitives::dpb(newbyte.data(), size, position, mem_word.data());
                let updated = Word::new(mem_word.cdr(), mem_word.tag(), new_payload);
                bus.write_word(addr, updated);
            }

            op::P_TAG_DPB => {
                let position = (inst.raw & 0x1F) as u8;
                let size = (((inst.raw >> 5) & 0x1F) + 1) as u8;
                let ptr = self.pop_stack(bus);
                let newbyte = self.pop_stack(bus);
                if newbyte.tag() != DataType::Fixnum {
                    return Err(format!("%p-dpb-type-error: P_TAG_DPB requires Fixnum newbyte, got {:?}", newbyte.tag()));
                }
                let addr = Address(ptr.data());
                let mem_word = bus.read_word(addr);
                let old_tag_byte = ((mem_word.as_u64() >> 32) & 0xFF) as u32;
                let new_tag_byte = (AluSubprimitives::dpb(newbyte.data(), size, position, old_tag_byte) & 0xFF) as u64;
                let new_raw = (mem_word.as_u64() & 0x0000_0000_FFFF_FFFF) | (new_tag_byte << 32);
                bus.write_word(addr, Word::from_u64(new_raw));
            }

            op::AREF_1 => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                if array_word.tag() == DataType::Array || array_word.tag() == DataType::String {
                    let header = bus.read_word(Address(array_word.data()));
                    if header.tag() != DataType::HeaderI {
                        return Err(format!("AREF_1 invalid array header: got {:?}", header.tag()));
                    }
                    let length = header.data() & 0x7FFF;
                    let packing = (header.data() >> 27) & 0x7;
                    let elem_type = (header.data() >> 30) & 0x3;
                    if index >= length {
                        return Err(format!("Subscript bounds error: index {} >= length {}", index, length));
                    }
                    if packing == 0 {
                        let elem_addr = Self::resolve_target_address(array_word.data().wrapping_add(1).wrapping_add(index));
                        let elem = bus.read_word(elem_addr);
                        self.push_stack(bus, elem);
                    } else {
                        let word_index = index >> packing;
                        let elem_size = 32 >> packing;
                        let shift = (index & ((1 << packing) - 1)) * elem_size;
                        let mask = (1u32 << elem_size) - 1;
                        let raw_word = bus.read_word(Self::resolve_target_address(array_word.data().wrapping_add(1).wrapping_add(word_index))).data();
                        let raw_elem = (raw_word >> shift) & mask;
                        let elem_word = match elem_type {
                            1 => Word::new(CdrCode::Next, DataType::Character, raw_elem),
                            2 => Self::make_boolean(raw_elem != 0),
                            0 => Word::new(CdrCode::Next, DataType::Fixnum, raw_elem),
                            _ => {
                                if array_word.tag() == DataType::String {
                                    Word::new(CdrCode::Next, DataType::Character, raw_elem)
                                } else {
                                    Word::new(CdrCode::Next, DataType::Fixnum, raw_elem)
                                }
                            }
                        };
                        self.push_stack(bus, elem_word);
                    }
                } else if array_word.tag() == DataType::Locative {
                    let elem_addr = Self::resolve_target_address(array_word.data().wrapping_add(index));
                    let elem = bus.read_word(elem_addr);
                    self.push_stack(bus, elem);
                } else {
                    self.push_stack(bus, array_word);
                    return self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, array_word.data())),
                    );
                }
            }

            op::ASET_1 => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                let new_val = self.pop_stack(bus);
                if array_word.tag() == DataType::Array || array_word.tag() == DataType::String {
                    let phys_array = Self::resolve_target_address(array_word.data());
                    let header = bus.read_word(phys_array);
                    if header.tag() != DataType::HeaderI {
                        return Err(format!("ASET_1 invalid array header: got {:?}", header.tag()));
                    }
                    let length = header.data() & 0x7FFF;
                    let packing = (header.data() >> 27) & 0x7;
                    let elem_type = (header.data() >> 30) & 0x3;
                    if index >= length {
                        return Err(format!("Subscript bounds error: index {} >= length {}", index, length));
                    }
                    if packing == 0 {
                        let elem_addr = Self::resolve_target_address(array_word.data().wrapping_add(1).wrapping_add(index));
                        bus.write_word(elem_addr, new_val);
                    } else {
                        let word_index = index >> packing;
                        let elem_size = 32 >> packing;
                        let shift = (index & ((1 << packing) - 1)) * elem_size;
                        let mask = (1u32 << elem_size) - 1;
                        let val_bits = if elem_type == 2 {
                            if new_val.tag() == DataType::Nil || (new_val.tag() == DataType::Fixnum && new_val.data() == 0) {
                                0
                            } else {
                                1
                            }
                        } else {
                            new_val.data() & mask
                        };
                        let addr = Self::resolve_target_address(array_word.data().wrapping_add(1).wrapping_add(word_index));
                        let old_word = bus.read_word(addr);
                        let updated = (old_word.data() & !(mask << shift)) | ((val_bits & mask) << shift);
                        bus.write_word(addr, Word::new(old_word.cdr(), old_word.tag(), updated));
                    }
                } else if array_word.tag() == DataType::Locative {
                    let elem_addr = Self::resolve_target_address(array_word.data().wrapping_add(index));
                    bus.write_word(elem_addr, new_val);
                } else {
                    self.push_stack(bus, new_val);
                    self.push_stack(bus, array_word);
                    return self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, array_word.data())),
                    );
                }
            }

            op::FAST_AREF_1 => {
                let index = self.read_operand(inst, bus).data();
                match crate::subprimitives::BarSubprimitives::read_element(&self.bar[0], bus, index) {
                    Ok(elem) => self.push_stack(bus, elem),
                    Err(crate::subprimitives::ArrayFault::BoundsCheckError { index, length }) => {
                        return Err(format!("Subscript bounds error: index {} >= length {}", index, length));
                    }
                    Err(e) => return Err(format!("FAST_AREF_1 fault: {:?}", e)),
                }
            }

            op::FAST_ASET_1 => {
                let index = self.read_operand(inst, bus).data();
                let new_val = self.pop_stack(bus);
                match crate::subprimitives::BarSubprimitives::write_element(&self.bar[0], bus, index, new_val) {
                    Ok(()) => {},
                    Err(crate::subprimitives::ArrayFault::BoundsCheckError { index, length }) => {
                        return Err(format!("Subscript bounds error: index {} >= length {}", index, length));
                    }
                    Err(e) => return Err(format!("FAST_ASET_1 fault: {:?}", e)),
                }
            }

            op::ALOC_1 => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                if array_word.tag() == DataType::Array || array_word.tag() == DataType::String {
                    let header = bus.read_word(Address(array_word.data()));
                    if header.tag() != DataType::HeaderI {
                        return Err(format!("ALOC_1 invalid array header: got {:?}", header.tag()));
                    }
                    let length = header.data() & 0x7FFF;
                    let packing = (header.data() >> 27) & 0x7;
                    let elem_type = (header.data() >> 30) & 0x3;
                    if index >= length {
                        return Err(format!("Subscript bounds error: index {} >= length {}", index, length));
                    }
                    if packing != 0 || elem_type != 3 {
                        return Err("ALOC_1: cannot take locative of non-object/packed array".to_string());
                    }
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, array_word.data() + 1 + index));
                } else if array_word.tag() == DataType::Locative {
                    let elem_addr = Self::resolve_target_address(array_word.data() + index);
                    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, elem_addr.as_u32()));
                } else {
                    self.push_stack(bus, array_word);
                    return self.take_pre_trap(
                        bus,
                        0o5100, // %ERROR-TRAP-VECTOR
                        inst_pc,
                        Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
                        Some(Word::new(CdrCode::Next, DataType::Locative, array_word.data())),
                    );
                }
            }

            op::ARRAY_LEADER => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                if array_word.tag() != DataType::Array && array_word.tag() != DataType::String && array_word.tag() != DataType::Locative {
                    return Err(format!("ARRAY_LEADER requires Array, String, or Locative operand, got {:?}", array_word.tag()));
                }
                let header = bus.read_word(Address(array_word.data()));
                let leader_len = (header.data() >> 15) & 0xFF;
                if index >= leader_len {
                    return Err(format!("Leader subscript bounds error: index {} >= leader length {}", index, leader_len));
                }
                let slot_addr = Address(array_word.data().checked_sub(index + 1).ok_or("Leader address underflow")?);
                let val = bus.read_word(slot_addr);
                self.push_stack(bus, val);
            }

            op::STORE_ARRAY_LEADER => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                let new_val = self.pop_stack(bus);
                if array_word.tag() != DataType::Array && array_word.tag() != DataType::String && array_word.tag() != DataType::Locative {
                    return Err(format!("STORE_ARRAY_LEADER requires Array, String, or Locative operand, got {:?}", array_word.tag()));
                }
                let header = bus.read_word(Address(array_word.data()));
                let leader_len = (header.data() >> 15) & 0xFF;
                if index >= leader_len {
                    return Err(format!("Leader subscript bounds error: index {} >= leader length {}", index, leader_len));
                }
                let slot_addr = Address(array_word.data().checked_sub(index + 1).ok_or("Leader address underflow")?);
                bus.write_word(slot_addr, new_val);
            }

            op::ALOC_LEADER => {
                let index = self.read_operand(inst, bus).data();
                let array_word = self.pop_stack(bus);
                if array_word.tag() != DataType::Array && array_word.tag() != DataType::String && array_word.tag() != DataType::Locative {
                    return Err(format!("ALOC_LEADER requires Array, String, or Locative operand, got {:?}", array_word.tag()));
                }
                let header = bus.read_word(Address(array_word.data()));
                let leader_len = (header.data() >> 15) & 0xFF;
                if index >= leader_len {
                    return Err(format!("Leader subscript bounds error: index {} >= leader length {}", index, leader_len));
                }
                let slot_addr = Address(array_word.data().checked_sub(index + 1).ok_or("Leader address underflow")?);
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, slot_addr.as_u32()));
            }

            _ => {
                tracing::trace!("Unimplemented opcode {:#o} ({})", inst.opcode, inst.opcode);
            }
        }

        Ok(())
    }
}

/// Compute 32-bit bit-packed Gregorian calendar clock matching VLM / Genera:
/// `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second`
pub fn current_calendar_clock() -> u32 {
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default();
    let total_secs = now.as_secs();
    let second = (total_secs % 60) as u32;
    let total_mins = total_secs / 60;
    let minute = (total_mins % 60) as u32;
    let total_hours = total_mins / 60;
    let hour = (total_hours % 24) as u32;
    let total_days = (total_hours / 24) as i64;

    // Euclidean affine algorithm for Gregorian date from days since 1970-01-01
    let z = total_days + 719468;
    let era = (if z >= 0 { z } else { z - 146096 }) / 146097;
    let doe = (z - era * 146097) as u32;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = (yoe as i64) + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = (if month <= 2 { y + 1 } else { y }) as i32;

    let year_offset = ((year - 1990).max(0) as u32) & 0x3F;
    ((year_offset & 0x3F) << 26)
        | ((month & 0x0F) << 22)
        | ((day & 0x1F) << 17)
        | ((hour & 0x1F) << 12)
        | ((minute & 0x3F) << 6)
        | (second & 0x3F)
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
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Nil, 0));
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

    #[test]
    fn test_bind_locative_and_unbind() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let loc_addr = Address(0x5000);
        bus.write_word(loc_addr, Word::new(CdrCode::Next, DataType::Fixnum, 111));

        // BIND_LOCATIVE to loc_addr (TOS has locative)
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, loc_addr.as_u32()));
        let bind_inst = HalfwordInstruction::from_raw(((op::BIND_LOCATIVE as u32) << 10) | (2 << 8) | 0);
        cpu.execute_instruction(bind_inst, Pc::default(), &mut bus).unwrap();

        // Mutate bound cell
        bus.write_word(loc_addr, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        assert_eq!(bus.read_word(loc_addr).data(), 999);

        // UNBIND_N 1
        let unbind_inst = HalfwordInstruction::from_raw(((op::UNBIND_N as u32) << 10) | 1);
        cpu.execute_instruction(unbind_inst, Pc::default(), &mut bus).unwrap();

        // Value should be restored to 111
        assert_eq!(bus.read_word(loc_addr).data(), 111);
    }

    #[test]
    fn test_reset_vector_resolution() {
        let mut bus = SystemBus::new(RomImage::empty());
        // Write a CompiledFunction reset vector pointing to entry offset 0xd13b (Device-PROM)
        let entry_word = Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f8d13b);
        bus.write_word_ram(Address::RESET_PC, entry_word);

        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        // For non-EPROM (empty / extracted ROM), unswapped entry offset is used directly
        assert_eq!(cpu.state.pc.address, Address::BOOT_ROM_START + 0xd13b);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // For physical EPROMs (word_count == 26214), low 16 bits are byte-swapped (0x622b -> 0x2b62)
        let mut eprom_bytes = vec![0u8; 26214 * 5];
        let word_offset = 0o100 * 5;
        eprom_bytes[word_offset] = 0x00;
        eprom_bytes[word_offset + 1] = 0xf8;
        eprom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::CompiledFunction.as_bits() & 0x3F);
        eprom_bytes[word_offset + 3] = 0x62;
        eprom_bytes[word_offset + 4] = 0x2b;
        let eprom_rom = RomImage::from_bytes(eprom_bytes).unwrap();
        assert_eq!(eprom_rom.word_count(), 26214);
        let eprom_bus = SystemBus::new(eprom_rom);
        let mut eprom_cpu = IvoryCpu::new();
        eprom_cpu.reset_with_bus(&eprom_bus);
        assert_eq!(eprom_cpu.state.pc.address, Address::BOOT_ROM_START + 0x2b62);
        assert_eq!(eprom_cpu.state.pc.phase, Phase::Even);
    }

    #[test]
    fn test_extended_macroinstructions_ldb_dpb() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        // Test LDB: byte size 8, pos 8 from 0x12345678 => 0x56
        // pp = 8, ss - 1 = 7 => ss = 7
        // In Ldb: pp = (32 - operand) & 0x1F => 32 - 8 = 24.
        // ss = operand >> 5 => 7 << 5 = 224 => operand = 224 | 24 = 248 = 0o370.
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x12345678));
        let ldb_inst = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | 248);
        cpu.execute_instruction(ldb_inst, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 0x56);

        // Test DPB: insert 0xAB into byte pos 8, size 8 of 0x12345678 => 0x1234AB78
        // For Dpb: pp = operand & 0x1F = 8, ss = 7 => operand = (7 << 5) | 8 = 232
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAB));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x12345678));
        let dpb_inst = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | 232);
        cpu.execute_instruction(dpb_inst, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.data(), 0x1234AB78);
    }

    #[test]
    fn test_coprocessor_read_clock() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        // Read microsecond clock (reg 0o1002 = 514, operand = 514)
        let read_clock = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 514);
        cpu.execute_instruction(read_clock, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
        assert!(cpu.state.tos.data() > 0);
    }

    #[test]
    fn test_strict_nil_truthiness() {
        assert!(IvoryCpu::is_nil(Word::new(CdrCode::Next, DataType::Nil, 0)));
        assert!(IvoryCpu::is_nil(Word::new(CdrCode::Jump, DataType::Nil, 0x1234)));

        assert!(!IvoryCpu::is_nil(Word::new(CdrCode::Next, DataType::Null, 0)));
        assert!(!IvoryCpu::is_nil(Word::new(CdrCode::Next, DataType::Fixnum, 0)));
        assert!(!IvoryCpu::is_nil(Word::new(CdrCode::Next, DataType::Fixnum, 1)));
        assert!(!IvoryCpu::is_nil(Word::new(CdrCode::Next, DataType::Symbol, 0)));
    }

    #[test]
    fn test_fullword_call_sequential_advancing() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let initial_sp = cpu.state.sp;
        let call_pc = Pc::new(Address(0o777400100), Phase::Even);
        cpu.state.pc = call_pc;

        // CallCompiledEven with CdrCode::Next (sequential multi-word call with arguments following)
        let target_raw = 0o777410000;
        let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target_raw);
        bus.write_word_ram(call_pc.address, call_word);

        cpu.step(&mut bus).unwrap();

        // 1. Must advance sequentially in caller: PC.address + 1, Phase::Even
        assert_eq!(cpu.state.pc.address, call_pc.address + 1);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // 2. reg::CONTINUATION must record target entry
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(cont.tag(), DataType::EvenPc);
        assert_eq!(cont.data(), target_raw);

        // 3. Two-word stack frame header must be pushed
        // 3. Two-word stack frame header must be pushed (FP[0] holds caller's saved continuation)
        assert_eq!(cpu.state.sp, initial_sp + 2);
        let pushed_ret_pc = bus.read_word(initial_sp + 1);
        let pushed_control = bus.read_word(initial_sp + 2);
        assert_eq!(pushed_ret_pc.tag(), DataType::EvenPc);
        assert_eq!(pushed_ret_pc.data(), call_pc.address.as_u32());
        assert_eq!(pushed_control.tag(), DataType::Fixnum);

        // 4. Control register must have call-started bit (bit 22) set
        assert_ne!(cpu.state.control & (1 << 22), 0);
    }

    #[test]
    fn test_fullword_call_jump_branching() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let initial_sp = cpu.state.sp;
        let call_pc = Pc::new(Address(0o777400100), Phase::Even);
        cpu.state.pc = call_pc;

        // CallCompiledEven with CdrCode::Jump (zero-argument immediate jump call)
        let target_raw = 0o777410000;
        let call_word = Word::new(CdrCode::Jump, DataType::CallCompiledEven, target_raw);
        bus.write_word_ram(call_pc.address, call_word);

        cpu.step(&mut bus).unwrap();

        // 1. Fullword call instructions are Call Starters (StartCall). Regardless of CdrCode::Jump,
        // sequential execution advances to caller's next instruction (call_pc.address + 1) to allow
        // argument pushes, while reg::CONTINUATION holds target entry point until FinishCall branches.
        assert_eq!(cpu.state.pc.address, call_pc.address + 1);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // 2. reg::CONTINUATION must record target entry
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(cont.tag(), DataType::EvenPc);
        assert_eq!(cont.data(), target_raw);

        // 3. Two-word stack frame header must be pushed with caller's saved continuation
        assert_eq!(cpu.state.sp, initial_sp + 2);
        let pushed_ret_pc = bus.read_word(initial_sp + 1);
        let pushed_control = bus.read_word(initial_sp + 2);
        assert_eq!(pushed_ret_pc.tag(), DataType::EvenPc);
        assert_eq!(pushed_ret_pc.data(), call_pc.address.as_u32());
        assert_eq!(pushed_control.tag(), DataType::Fixnum);

        // 4. Control register must have call-started bit (bit 22) set
        assert_ne!(cpu.state.control & (1 << 22), 0);
    }

    #[test]
    fn test_two_word_stack_frame_finish_and_return() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let initial_fp = cpu.state.fp;
        let initial_lp = cpu.state.lp;
        let initial_sp = cpu.state.sp;
        let caller_pc = Pc::new(Address(0o777400200), Phase::Even);
        cpu.state.pc = caller_pc;

        // Step 1: StartCall
        let target_fn_addr = Address(0o777405000);
        let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target_fn_addr.as_u32());
        bus.write_word_ram(caller_pc.address, call_word);
        cpu.step(&mut bus).unwrap();

        // Step 2: Push 2 arguments
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 99));

        // Step 3: FinishCallN with 2 args (n_args_+1 = 3, val_disp = 1 -> Value)
        let finish_call_inst = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 3);
        cpu.execute_instruction(finish_call_inst, cpu.state.pc, &mut bus).unwrap();

        // Verify state inside callee:
        assert_eq!(cpu.state.pc.address, target_fn_addr);
        assert_eq!(cpu.state.pc.phase, Phase::Even);
        assert_eq!(cpu.state.fp, initial_sp + 1); // points to continuation
        let caller_fs = (cpu.state.control >> 9) & 0xFF;
        assert_eq!(caller_fs, (initial_sp + 1).as_u32() - initial_fp.as_u32());

        // Step 4: Callee pushes return value 141 and executes ReturnSingle
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 141));
        let return_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
        cpu.execute_instruction(return_inst, cpu.state.pc, &mut bus).unwrap();

        // Verify state restored in caller:
        assert_eq!(cpu.state.fp, initial_fp);
        assert_eq!(cpu.state.lp, initial_lp);
        assert_eq!(cpu.state.pc.address, caller_pc.address + 1);
        assert_eq!(cpu.state.tos.data(), 141);
        assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    }

    #[test]
    fn test_branch_pop_matrix() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        let inst_pc = Pc::new(Address(0o777400100), Phase::Even);

        // 1. BranchFalse (pop on branch, pop on fallthrough)
        // With NIL -> takes branch, pops 1
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Nil, 0));
        let sp_before = cpu.state.sp;
        let br_false = HalfwordInstruction::from_raw(((op::BRANCH_FALSE as u32) << 10) | 4);
        cpu.execute_instruction(br_false, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - 1);
        assert_eq!(cpu.state.pc.address, Address(0o777400102));

        // 2. BranchFalseAndNoPop (no pop on branch, pop on fallthrough)
        // With NIL -> takes branch, does NOT pop
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Nil, 0));
        let sp_before = cpu.state.sp;
        let br_false_np = HalfwordInstruction::from_raw(((op::BRANCH_FALSE_AND_NO_POP as u32) << 10) | 4);
        cpu.execute_instruction(br_false_np, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before);

        // With Fixnum (truthy) -> falls through, pops 1
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 123));
        let sp_before = cpu.state.sp;
        cpu.execute_instruction(br_false_np, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - 1);

        // 3. BranchFalseElseExtraPop (pop 1 on branch, pop 2 on fallthrough)
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 123)); // truthy
        let sp_before = cpu.state.sp;
        let br_false_extra = HalfwordInstruction::from_raw(((op::BRANCH_FALSE_ELSE_EXTRA_POP as u32) << 10) | 4);
        cpu.execute_instruction(br_false_extra, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - 2);
    }
}

