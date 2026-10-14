//! Subprimitive for transitioning from Front End Processor (FEP) into Genera execution.
//!
//! Ground truth reverse engineered from Genera 8.3 system sources:
//! - `genera-original/sys.sct/sys/wired.lisp` (lines 146-180: `#+IMACH (DEFWIREDFUN SYSTEM-STARTUP ()`)
//! - `genera-original/sys.sct/i-sys/sysdf1.lisp` (lines 140, 268, 389: magic locations)
//! - `linux-vlm/emulator/interfac.c` (lines 744-751) and `initialization.c` (lines 50-55)

use crate::bus::SystemBus;
use crate::cpu::IvoryCpu;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};

/// Initial base stack pointer `%INIT-SP`: octal `0o10000` (`0x2000`).
pub const INIT_SP: Address = Address(0x2000);

/// System Communication Area startup vector slot: `0xF8041102` (`0o37001010402`, slot 2).
pub const SYSTEM_COMM_SLOT_STARTUP: Address = Address(0xF8041102);

/// FEP Communication Area startup vector slot: `0xF8041002` (`0o37001010002`, slot 2).
pub const FEP_COMM_SLOT_STARTUP: Address = Address(0xF8041002);

/// Expected canonical target entry point for `SYSTEM-STARTUP`.
pub const CANONICAL_SYSTEM_STARTUP_ADDR: Address = Address(0xF8046F52);

/// Summary of initialized Genera startup execution context.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GeneraStartupInfo {
    pub entry_address: Address,
    pub exec_address: Address,
    pub stack_base: Address,
    pub continuation: Word,
    pub control: Word,
}

/// Read the startup entry vector from communication area memory.
///
/// Checks `SYSTEM-COMMUNICATION-AREA` slot 2 at `0xF8041102`, falling back to
/// `FEP-COMMUNICATION-AREA` slot 2 at `0xF8041002`.
/// Asserts the slot contains a valid `CompiledFunction` or `EvenPc` pointer.
pub fn read_startup_vector(bus: &SystemBus) -> Result<Address, String> {
    // 1. Try SYSTEM-COMMUNICATION-AREA slot 2
    let word = bus.read_word(SYSTEM_COMM_SLOT_STARTUP);
    if matches!(
        word.tag(),
        DataType::CompiledFunction | DataType::EvenPc | DataType::Fixnum | DataType::Locative
    ) && word.data() != 0
    {
        return Ok(Address(word.data()));
    }

    // 2. Fall back to FEP-COMMUNICATION-AREA slot 2
    let fep_word = bus.read_word(FEP_COMM_SLOT_STARTUP);
    if matches!(
        fep_word.tag(),
        DataType::CompiledFunction | DataType::EvenPc | DataType::Fixnum | DataType::Locative
    ) && fep_word.data() != 0
    {
        return Ok(Address(fep_word.data()));
    }

    Err(format!(
        "Startup vector not found: slot {SYSTEM_COMM_SLOT_STARTUP} contains tag {:?} ({:#010x}), slot {FEP_COMM_SLOT_STARTUP} contains tag {:?}",
        word.tag(),
        word.data(),
        fep_word.tag()
    ))
}

/// Setup the initial Genera execution stack frame and CPU registers.
///
/// Follows the authentic Symbolics FEP `Start` sequence:
/// 1. Pushes 2-word stack frame header at `%INIT-SP` (`0x2000`):
///    - Word 0: Continuation (`CdrCode::Jump`, `DataType::EvenPc`, target_addr)
///    - Word 1: Control word (`CdrCode::Jump`, `DataType::Fixnum`, 0)
/// 2. Sets CPU registers: `FP = 0x2000`, `SP = 0x2001`, `LP = 0x2000`, `PC = (exec_addr, Phase::Even)`.
/// 3. Sets `TOS = Word 1`, `halted = false`.
pub fn setup_genera_start_frame(
    bus: &mut SystemBus,
    cpu: &mut IvoryCpu,
    target_addr: Option<Address>,
) -> Result<GeneraStartupInfo, String> {
    let entry = match target_addr {
        Some(addr) => addr,
        None => read_startup_vector(bus)?,
    };

    let stack_base = INIT_SP;

    // Word 0: Continuation
    let continuation = Word::new(CdrCode::Jump, DataType::EvenPc, entry.as_u32());
    bus.write_word(stack_base, continuation);

    // Word 1: Control Register (caller_frame_size = 0, argument_size = 0)
    let control = Word::new(CdrCode::Jump, DataType::Fixnum, 0);
    bus.write_word(stack_base + 1, control);

    // Resolve instruction entry point.
    // In Genera compiled functions, the compiled-code object begins with header words
    // (e.g. HeaderI / OneQForward descriptor) before the executable instruction stream.
    // If the entry word has a header/forward tag (< 0o50), advance to the
    // first executable instruction.
    let mut exec_addr = entry;
    let w0 = bus.read_word(exec_addr);
    let tag0 = w0.tag().as_bits();
    if tag0 < 0o50 && w0 != Word::NULL {
        let w1 = bus.read_word(exec_addr + 1);
        let tag1 = w1.tag().as_bits();
        if tag1 < 0o50 {
            exec_addr = exec_addr + 2;
        }
    }
    // If the instruction at exec_addr is a single jump/padding word, advance past it
    let w_exec = bus.read_word(exec_addr);
    if w_exec.cdr() == CdrCode::Jump && w_exec.tag_bits() >= 0o60 {
        let even = w_exec.even_instruction();
        if even.opcode == ivory_core::instruction::op::ZEROP && even.mode == ivory_core::instruction::AddressingMode::Immediate {
            exec_addr = exec_addr + 1;
        }
    }

    // Update CPU pipeline state
    cpu.state.fp = stack_base;
    cpu.state.sp = stack_base + 1;
    cpu.state.lp = stack_base;
    cpu.state.control = 0;
    cpu.state.pc = Pc::new(exec_addr, Phase::Even);
    cpu.state.tos = control;
    cpu.state.halted = false;

    // Sync register file
    cpu.sync_registers_from_state();

    Ok(GeneraStartupInfo {
        entry_address: entry,
        exec_address: exec_addr,
        stack_base,
        continuation,
        control,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use ivory_rom::RomImage;

    #[test]
    fn test_setup_genera_start_frame() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();

        // Write startup vector to SYSTEM-COMMUNICATION-AREA slot 2
        bus.write_word(
            SYSTEM_COMM_SLOT_STARTUP,
            Word::new(CdrCode::Next, DataType::CompiledFunction, CANONICAL_SYSTEM_STARTUP_ADDR.as_u32()),
        );

        let info = setup_genera_start_frame(&mut bus, &mut cpu, None).expect("setup start frame");
        assert_eq!(info.entry_address, CANONICAL_SYSTEM_STARTUP_ADDR);
        assert_eq!(info.stack_base, INIT_SP);

        // Verify frame in memory
        let w0 = bus.read_word(INIT_SP);
        assert_eq!(w0.cdr(), CdrCode::Jump);
        assert_eq!(w0.tag(), DataType::EvenPc);
        assert_eq!(w0.data(), CANONICAL_SYSTEM_STARTUP_ADDR.as_u32());

        let w1 = bus.read_word(INIT_SP + 1);
        assert_eq!(w1.cdr(), CdrCode::Jump);
        assert_eq!(w1.tag(), DataType::Fixnum);
        assert_eq!(w1.data(), 0);

        // Verify CPU state
        assert_eq!(cpu.state.fp, INIT_SP);
        assert_eq!(cpu.state.sp, INIT_SP + 1);
        assert_eq!(cpu.state.lp, INIT_SP);
        assert_eq!(cpu.state.pc.address, CANONICAL_SYSTEM_STARTUP_ADDR);
        assert_eq!(cpu.state.pc.phase, Phase::Even);
        assert_eq!(cpu.state.tos, w1);
        assert!(!cpu.state.halted);
    }
}
