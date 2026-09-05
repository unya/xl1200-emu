//! Continuous Execution & Graceful Interruption Tests for xl1200-emu.
//!
//! Verifies:
//! 1. `continue_exec(None)` runs without arbitrary 1,000,000 cycle limits.
//! 2. `continue_exec(Some(limit))` terminates with `StopReason::StepLimitReached`.
//! 3. Breakpoints pause continuous execution with `StopReason::Breakpoint`.
//! 4. HALT opcode stops continuous execution with `StopReason::Halted`.
//! 5. `InterruptHandle` interrupts continuous execution from another thread with `StopReason::Interrupted`.
//! 6. Execution can resume cleanly after being interrupted.
//! 7. Global OS signal interrupt triggering (`trigger_global_interrupt`) is detected and cleared.
//! 8. Stepping via `step_n` respects interruption requests.

use std::thread;
use std::time::Duration;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::{Debugger, StopReason};
use xl1200_emu::interrupt::{clear_global_interrupt, trigger_global_interrupt};

fn create_test_debugger() -> Debugger {
    let bus = SystemBus::new(RomImage::empty());
    Debugger::new(bus)
}

fn make_inst(opcode: u8, operand: u32) -> HalfwordInstruction {
    HalfwordInstruction::from_raw(((opcode as u32) << 10) | (operand & 0x3FF))
}

fn pack_instruction_word(even: HalfwordInstruction, odd: HalfwordInstruction, cdr: CdrCode) -> Word {
    let even_raw = even.raw & 0x3_FFFF;
    let odd_raw = odd.raw & 0x3_FFFF;
    let data = even_raw | ((odd_raw & 0x3FFF) << 18);
    let tag_bits = 0o60 | (((odd_raw >> 14) & 0xF) as u8);
    let tag = DataType::from_bits(tag_bits);
    Word::new(cdr, tag, data)
}

/// Helper to write an instruction pair (Even and Odd) into bus RAM.
fn write_instruction_word(bus: &mut SystemBus, addr: Address, even: HalfwordInstruction, odd: HalfwordInstruction) {
    let word = pack_instruction_word(even, odd, CdrCode::Next);
    bus.write_word_ram(addr, word);
}

#[test]
fn test_continue_exec_step_limit() {
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00001000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    // Fill a sequence of NO_OP instructions
    for i in 0..10 {
        let addr = start_addr + i;
        write_instruction_word(
            &mut dbg.bus,
            addr,
            make_inst(op::NO_OP, 0),
            make_inst(op::NO_OP, 0),
        );
    }

    let initial_cycle = dbg.cpu.state.cycle_count;
    let limit = 12;
    let reason = dbg.continue_exec(Some(limit)).expect("Execution failed");

    assert_eq!(reason, StopReason::StepLimitReached);
    assert_eq!(dbg.cpu.state.cycle_count - initial_cycle, limit as u64);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_continue_exec_breakpoint() {
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00002000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    for i in 0..10 {
        let addr = start_addr + i;
        write_instruction_word(
            &mut dbg.bus,
            addr,
            make_inst(op::NO_OP, 0),
            make_inst(op::NO_OP, 0),
        );
    }

    let bp_addr = start_addr + 4;
    dbg.add_breakpoint(bp_addr);

    let reason = dbg.continue_exec(None).expect("Execution failed");
    assert_eq!(reason, StopReason::Breakpoint(bp_addr));
    assert_eq!(dbg.cpu.state.pc.address, bp_addr);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_continue_exec_halt() {
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00003000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    // Address 0: NO_OP, NO_OP
    write_instruction_word(
        &mut dbg.bus,
        start_addr,
        make_inst(op::NO_OP, 0),
        make_inst(op::NO_OP, 0),
    );
    // Address 1: HALT, NO_OP
    write_instruction_word(
        &mut dbg.bus,
        start_addr + 1,
        make_inst(op::HALT, 0),
        make_inst(op::NO_OP, 0),
    );

    let reason = dbg.continue_exec(None).expect("Execution failed");
    assert_eq!(reason, StopReason::Halted);
    assert!(dbg.cpu.state.halted);
}

static TEST_MUTEX: std::sync::Mutex<()> = std::sync::Mutex::new(());

#[test]
fn test_continue_exec_past_one_million_cycles() {
    let _guard = TEST_MUTEX.lock().unwrap();
    clear_global_interrupt();
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00004000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    // Infinite loop: Branch to self (displacement 0)
    let branch_self = make_inst(op::BRANCH, 0);
    let no_op = make_inst(op::NO_OP, 0);
    write_instruction_word(&mut dbg.bus, start_addr, branch_self, no_op);

    // Verify it easily passes the old 1,000,000 threshold without error
    let target_steps = 1_000_100;
    let reason = dbg.continue_exec(Some(target_steps)).expect("Execution failed");
    assert_eq!(reason, StopReason::StepLimitReached);
    assert_eq!(dbg.cpu.state.cycle_count, target_steps as u64);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_continue_exec_graceful_interrupt_and_resume() {
    let _guard = TEST_MUTEX.lock().unwrap();
    clear_global_interrupt();
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00005000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    // Loop indefinitely
    let branch_self = make_inst(op::BRANCH, 0);
    let no_op = make_inst(op::NO_OP, 0);
    write_instruction_word(&mut dbg.bus, start_addr, branch_self, no_op);

    let interrupt = dbg.interrupt_handle();

    // Spawn a thread that interrupts after 20 milliseconds
    let interrupt_clone = interrupt.clone();
    let bg_thread = thread::spawn(move || {
        thread::sleep(Duration::from_millis(20));
        interrupt_clone.interrupt();
    });

    // Run continuously with NO step limit
    let reason = dbg.continue_exec(None).expect("Execution failed");
    bg_thread.join().unwrap();

    assert_eq!(reason, StopReason::Interrupted);
    assert!(!dbg.cpu.state.halted, "CPU must not be marked halted after interrupt");
    assert!(dbg.cpu.state.cycle_count > 0, "CPU must have advanced cycles before interrupt");
    let cycle_after_interrupt = dbg.cpu.state.cycle_count;

    // Verify CPU can resume execution seamlessly after interrupt
    let resume_steps = 50;
    let resume_reason = dbg.continue_exec(Some(resume_steps)).expect("Resume failed");
    assert_eq!(resume_reason, StopReason::StepLimitReached);
    assert_eq!(dbg.cpu.state.cycle_count, cycle_after_interrupt + resume_steps as u64);
}

#[test]
fn test_step_n_interruption() {
    let _guard = TEST_MUTEX.lock().unwrap();
    clear_global_interrupt();
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00006000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    let branch_self = make_inst(op::BRANCH, 0);
    let no_op = make_inst(op::NO_OP, 0);
    write_instruction_word(&mut dbg.bus, start_addr, branch_self, no_op);

    let interrupt = dbg.interrupt_handle();
    let bg_thread = thread::spawn(move || {
        thread::sleep(Duration::from_millis(20));
        interrupt.interrupt();
    });

    // Request 50,000,000 steps, which would take several seconds without interrupt
    let reason = dbg.step_n(50_000_000).expect("Step_n failed");
    bg_thread.join().unwrap();

    assert_eq!(reason, StopReason::Interrupted);
    assert!(!dbg.cpu.state.halted);
    assert!(dbg.cpu.state.cycle_count > 0);
    assert!(dbg.cpu.state.cycle_count < 50_000_000);
}

#[test]
fn test_global_signal_interrupt_detection() {
    let _guard = TEST_MUTEX.lock().unwrap();
    clear_global_interrupt();
    let mut dbg = create_test_debugger();
    let start_addr = Address(0o00007000);
    dbg.cpu.state.pc = Pc::new(start_addr, Phase::Even);

    let branch_self = make_inst(op::BRANCH, 0);
    let no_op = make_inst(op::NO_OP, 0);
    write_instruction_word(&mut dbg.bus, start_addr, branch_self, no_op);

    // Trigger global interrupt from another thread
    let bg_thread = thread::spawn(|| {
        thread::sleep(Duration::from_millis(15));
        trigger_global_interrupt();
    });

    let reason = dbg.continue_exec(None).expect("Execution failed");
    bg_thread.join().unwrap();

    assert_eq!(reason, StopReason::Interrupted);
    clear_global_interrupt();
}
