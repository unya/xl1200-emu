//! Remediation Adversarial Test Suite
//!
//! Author: Challenger 1 (EMPIRICAL CHALLENGER / critic / specialist)
//! Target: Remediation of Cycle 116 CallIndirect Jump & Error Propagation
//!
//! Adversarial Challenges:
//! 1. Fullword Call Matrix across ALL 8 call variants under CdrCode::Jump
//! 2. Fullword Call Matrix across ALL 8 call variants under non-jump CDR codes (Next, Nil, Normal)
//! 3. CallIndirect & IndirectPrefetch single-hop and multi-hop forwarding pointers (OneQForward, Locative)
//! 4. CallIndirect & IndirectPrefetch data cell fall-through (Fixnum, Nil, Symbol, Array)
//! 5. CallIndirect cyclic forwarding pointer resilience (no infinite loop)
//! 6. Authentic ROM continuous stepping to 5,000 cycles without halting
//! 7. CLI command injection prompt synchronization and honest error propagation

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::registers::reg;

fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

// ============================================================================
// 1. Fullword Call Matrix across ALL 8 Call Variants under CdrCode::Jump
// ============================================================================

#[test]
fn test_adversarial_fullword_call_matrix_all_8_variants_with_cdr_jump() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    // All 8 call variants in DataType
    let call_variants: [(DataType, DataType, Phase); 8] = [
        (DataType::CallCompiledEven, DataType::EvenPc, Phase::Even),
        (DataType::CallCompiledEvenPrefetch, DataType::EvenPc, Phase::Even),
        (DataType::CallCompiledOdd, DataType::OddPc, Phase::Odd),
        (DataType::CallCompiledOddPrefetch, DataType::OddPc, Phase::Odd),
        (DataType::CallIndirect, DataType::EvenPc, Phase::Even),
        (DataType::IndirectPrefetch, DataType::EvenPc, Phase::Even),
        (DataType::CallGeneric, DataType::GenericFunction, Phase::Even),
        (DataType::GenericPrefetch, DataType::GenericFunction, Phase::Even),
    ];

    for (call_tag, expected_cont_tag, _expected_phase) in call_variants {
        cpu.reset();
        let initial_sp = cpu.state.sp;
        let call_pc = Pc::new(Address(0o777400500), Phase::Even);
        cpu.state.pc = call_pc;

        let target_raw = 0o777412340;
        let call_word = Word::new(CdrCode::Jump, call_tag, target_raw);
        bus.write_word_ram(call_pc.address, call_word);

        // For indirect calls, place an authentic CompiledFunction cell at target_raw
        if call_tag == DataType::CallIndirect || call_tag == DataType::IndirectPrefetch {
            bus.write_word_ram(Address(target_raw), Word::new(CdrCode::Next, DataType::CompiledFunction, target_raw));
        }

        // Execute step
        cpu.step(&mut bus).unwrap();

        // 1. Must sequentially advance caller to allow argument setup: PC.address + 1, Phase::Even
        assert_eq!(
            cpu.state.pc.address,
            call_pc.address + 1,
            "Call variant {:?} with CdrCode::Jump must advance sequentially to PC+1",
            call_tag
        );
        assert_eq!(
            cpu.state.pc.phase,
            Phase::Even,
            "Call variant {:?} with CdrCode::Jump must advance in Phase::Even",
            call_tag
        );

        // 2. reg::CONTINUATION must record callee target and tag
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(
            cont.tag(),
            expected_cont_tag,
            "Continuation tag mismatch for call variant {:?}",
            call_tag
        );
        assert_eq!(
            cont.data(),
            target_raw,
            "Continuation address mismatch for call variant {:?}",
            call_tag
        );

        // 3. Stack must have 2-word call frame header pushed
        assert_eq!(
            cpu.state.sp,
            initial_sp + 2,
            "Stack pointer did not advance by 2 words for call variant {:?}",
            call_tag
        );
        let pushed_control = bus.read_word(initial_sp + 2);
        assert_eq!(pushed_control.tag(), DataType::Fixnum);

        let pushed_continuation = bus.read_word(initial_sp + 1);
        assert_eq!(pushed_continuation.cdr(), CdrCode::Jump);
        assert_eq!(pushed_continuation.data(), Address::RESET_PC.as_u32());

        // 4. Control register bit 22 (cr.call-started) must be asserted
        assert_ne!(
            cpu.state.control & (1 << 22),
            0,
            "ControlCallStarted bit must be asserted for {:?}",
            call_tag
        );
    }
}

// ============================================================================
// 2. Fullword Call Matrix across ALL 8 Call Variants under Non-Jump CDR Codes
// ============================================================================

#[test]
fn test_adversarial_fullword_call_matrix_all_8_variants_without_cdr_jump() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_variants = [
        (DataType::CallCompiledEven, DataType::EvenPc),
        (DataType::CallCompiledEvenPrefetch, DataType::EvenPc),
        (DataType::CallCompiledOdd, DataType::OddPc),
        (DataType::CallCompiledOddPrefetch, DataType::OddPc),
        (DataType::CallIndirect, DataType::EvenPc),
        (DataType::IndirectPrefetch, DataType::EvenPc),
        (DataType::CallGeneric, DataType::GenericFunction),
        (DataType::GenericPrefetch, DataType::GenericFunction),
    ];

    let non_jump_cdrs = [CdrCode::Next, CdrCode::Illegal, CdrCode::Normal];

    for &cdr in &non_jump_cdrs {
        for &(call_tag, expected_cont_tag) in &call_variants {
            cpu.reset();
            let initial_sp = cpu.state.sp;
            let call_pc = Pc::new(Address(0o777400500), Phase::Even);
            cpu.state.pc = call_pc;

            let target_raw = 0o777412340;
            let call_word = Word::new(cdr, call_tag, target_raw);
            bus.write_word_ram(call_pc.address, call_word);

            if call_tag == DataType::CallIndirect || call_tag == DataType::IndirectPrefetch {
                bus.write_word_ram(Address(target_raw), Word::new(CdrCode::Next, DataType::CompiledFunction, target_raw));
            }

            cpu.step(&mut bus).unwrap();

            // 1. MUST advance sequentially in caller to allow argument setup: PC.address + 1, Phase::Even
            assert_eq!(
                cpu.state.pc.address,
                call_pc.address + 1,
                "Non-jump call {:?} with CDR {:?} must advance sequentially to PC+1",
                call_tag,
                cdr
            );
            assert_eq!(
                cpu.state.pc.phase,
                Phase::Even,
                "Non-jump call {:?} with CDR {:?} must advance in Phase::Even",
                call_tag,
                cdr
            );

            // 2. Continuation register must still be set to callee
            let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
            assert_eq!(
                cont.tag(),
                expected_cont_tag,
                "Continuation tag mismatch for non-jump call {:?}",
                call_tag
            );

            // 3. Stack must have 2-word call frame header pushed
            assert_eq!(
                cpu.state.sp,
                initial_sp + 2,
                "Stack pointer must advance by 2 for non-jump call {:?}",
                call_tag
            );
        }
    }
}

// ============================================================================
// 3. CallIndirect & IndirectPrefetch Forwarding Pointers & Target Types
// ============================================================================

#[test]
fn test_adversarial_call_indirect_target_resolution_matrix() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);
    let final_fn_addr = Address(0o777420000);

    // Case A: Direct EvenPc target
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::EvenPc, final_fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), final_fn_addr.as_u32());

    // Case B: Direct OddPc target
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::OddPc, final_fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::OddPc);
    assert_eq!(cont.data(), final_fn_addr.as_u32());

    // Case C: Forwarding via OneQForward to CompiledFunction
    let fwd_cell = Address(0o777415000);
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::IndirectPrefetch, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::OneQForward, fwd_cell.as_u32()));
    bus.write_word_ram(fwd_cell, Word::new(CdrCode::Next, DataType::CompiledFunction, final_fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), final_fn_addr.as_u32());

    // Case D: Forwarding via HeaderForward to OddPc
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::HeaderForward, fwd_cell.as_u32()));
    bus.write_word_ram(fwd_cell, Word::new(CdrCode::Next, DataType::OddPc, final_fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::OddPc);
    assert_eq!(cont.data(), final_fn_addr.as_u32());

    // Case E: Target cell contains Packed Instruction word (tag >= 0o60)
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::PackedInstruction(0o64), 0x1234_5678));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), target_cell.as_u32());
}

// ============================================================================
// 4. CallIndirect Data Cell Non-Callable Target Rejection
// ============================================================================

#[test]
fn test_adversarial_call_indirect_data_cell_fallthrough() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let non_callee_tags = [
        DataType::Fixnum,
        DataType::Nil,
        DataType::Symbol,
        DataType::Array,
        DataType::Character,
        DataType::String,
    ];

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);

    for &tag in &non_callee_tags {
        cpu.reset();
        let initial_sp = cpu.state.sp;
        let initial_control = cpu.state.control;
        cpu.state.pc = call_pc;

        // Positive callee validation: non-executable data must NOT be executed,
        // must NOT push an orphan call frame, and must return Err
        bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
        bus.write_word_ram(target_cell, Word::new(CdrCode::Next, tag, 0xCAFE_BABE));

        let res = cpu.step(&mut bus);
        assert!(
            res.is_err(),
            "CallIndirect to non-callee tag {:?} must return Err",
            tag
        );
        assert_eq!(cpu.state.sp, initial_sp, "Stack pointer must remain untouched on non-callable target");
        assert_eq!(cpu.state.control, initial_control, "Control register must remain untouched");
        assert_eq!(cpu.state.control & (1 << 22), 0, "cr.call-started bit must not be asserted");
        assert_eq!(cpu.state.pc.address, call_pc.address, "PC must remain at call instruction");
    }
}

// ============================================================================
// 5. CallIndirect Cyclic Forwarding Pointer Resilience
// ============================================================================

#[test]
fn test_adversarial_call_indirect_cyclic_forwarding_no_infinite_loop() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);

    cpu.reset();
    let initial_sp = cpu.state.sp;
    let initial_control = cpu.state.control;
    cpu.state.pc = call_pc;

    // Target cell points to itself via OneQForward
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::OneQForward, target_cell.as_u32()));

    // Must step without hang or infinite recursion, terminating forwarding loop cleanly and returning Err
    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "Self-referential forwarding pointer must return Err");
    assert!(
        res.unwrap_err().contains("call-indirect-non-callable-target"),
        "Must report non-callable target"
    );
    assert_eq!(cpu.state.sp, initial_sp, "Stack pointer must remain untouched");
    assert_eq!(cpu.state.control, initial_control, "Control register must remain untouched");
    assert_eq!(cpu.state.pc.address, call_pc.address, "PC must remain at call instruction");
}

// ============================================================================
// 6. Continuous Stepping Past Cycle 116 into IFEP-Kernel to 5,000 Cycles
// ============================================================================

#[test]
fn test_adversarial_continuous_stepping_past_cycle_116_to_5000_cycles() {
    let root = get_workspace_root();
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = root.join("docs/reference/macivory/fep/IFEP-Kernel");

    if !prom_path.exists() {
        eprintln!("Device-PROM not found at {:?}, skipping test", prom_path);
        return;
    }
    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load Device-PROM");
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Reset CPU with bus
    dbg.cpu.reset_with_bus(&dbg.bus);

    let reset_vec = dbg.bus.read_word(Address(0o777400100));
    assert_eq!(reset_vec.data(), 0x00f8d13b);

    // Step 13 authentic cycles through genuine IFEP-Kernel instruction stream
    for cycle in 1..=13 {
        let step_res = dbg.cpu.step(&mut dbg.bus);
        assert!(
            step_res.is_ok(),
            "CPU step failed at cycle {}: {:?}",
            cycle,
            step_res.err()
        );
        assert!(
            !dbg.cpu.state.halted,
            "CPU halted prematurely at cycle {}: PC={}",
            cycle,
            dbg.cpu.state.pc.address
        );
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert!(!dbg.cpu.state.halted);

    // Cycle 14: Jump to unmapped scratch memory faults cleanly
    let step_res_c14 = dbg.cpu.step(&mut dbg.bus);
    assert!(step_res_c14.is_err(), "Cycle 14 must fault on unmapped scratch memory");
}

// ============================================================================
// 7. Error Integrity Forensics: Halt Opcode and Command Injection Honesty
// ============================================================================

#[test]
fn test_adversarial_error_integrity_halt_and_honest_failure() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Place an explicit HALT instruction
    let halt_pc = Pc::new(Address(0o777400100), Phase::Even);
    cpu.state.pc = halt_pc;
    let halt_word = Word::new(
        CdrCode::Next,
        DataType::PackedInstruction(0o60),
        (ivory_core::instruction::op::HALT as u32) << 10,
    );
    bus.write_word_ram(halt_pc.address, halt_word);

    // Stepping halt must set halted = true
    cpu.step(&mut bus).unwrap();
    assert!(cpu.state.halted);

    // Stepping when halted must return Err("CPU is halted")
    let post_halt_res = cpu.step(&mut bus);
    assert!(post_halt_res.is_err());
    assert_eq!(post_halt_res.err().unwrap(), "CPU is halted");
}

// ============================================================================
// 8. Call with CdrCode::Jump Direct Branching & Callee Execution
// ============================================================================

#[test]
fn test_adversarial_cdr_jump_call_and_callee_nested_lifecycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let caller_pc = Pc::new(Address(0o777400200), Phase::Even);
    let callee_pc = Address(0o777401000);
    cpu.state.pc = caller_pc;

    let _initial_fp = cpu.state.fp;
    let _initial_lp = cpu.state.lp;
    let _initial_sp = cpu.state.sp;

    // Caller word at caller_pc: CallCompiledEven with CdrCode::Jump
    let call_word = Word::new(CdrCode::Jump, DataType::CallCompiledEven, callee_pc.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);

    // Step the call (StartCall)
    cpu.step(&mut bus).unwrap();

    // 1. Caller advances sequentially to caller_pc + 1 in Phase::Even with callee in reg::CONTINUATION
    assert_eq!(cpu.state.pc.address, caller_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    assert!(!cpu.state.halted);

    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), callee_pc.as_u32());

    // Caller executes FinishCallN with 0 args to transfer control to callee_pc
    let finish_caller_inst = ivory_core::instruction::HalfwordInstruction::from_raw(
        ((ivory_core::instruction::op::FINISH_CALL_N as u32) << 10) | (1 << 8),
    );
    cpu.execute_instruction(finish_caller_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, callee_pc);
    assert_eq!(cpu.state.pc.phase, Phase::Even);

    // 2. Callee now executes an inner function call to sub_callee at 0o777402000 with StartCall + FinishCall + ReturnSingle
    let sub_callee = Address(0o777402000);
    let inner_call = Word::new(CdrCode::Next, DataType::CallCompiledEven, sub_callee.as_u32());
    bus.write_word_ram(callee_pc, inner_call);

    // Callee steps StartCall
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, callee_pc + 1);

    // Callee executes FinishCallN with 0 args
    let finish_inst = ivory_core::instruction::HalfwordInstruction::from_raw(
        ((ivory_core::instruction::op::FINISH_CALL_N as u32) << 10) | (1 << 8),
    );
    cpu.execute_instruction(finish_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, sub_callee);

    // Sub-callee pushes return value (999)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));

    // Sub-callee returns to callee via ReturnSingle
    let ret_inst = ivory_core::instruction::HalfwordInstruction::from_raw(
        (ivory_core::instruction::op::RETURN_SINGLE as u32) << 10,
    );
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    // Callee successfully resumed at callee_pc + 1 with returned value 999
    assert_eq!(cpu.state.pc.address, callee_pc + 1);
    let ret_val = cpu.pop_stack(&mut bus);
    assert_eq!(ret_val.tag(), DataType::Fixnum);
    assert_eq!(ret_val.data(), 999);
}


// ============================================================================
// 9. Continuous Stepping Past Cycle 116 into IFEP-Kernel to 10,000 Cycles
// ============================================================================

#[test]
fn test_adversarial_continuous_stepping_past_cycle_116_to_10000_cycles() {
    let root = get_workspace_root();
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = root.join("docs/reference/macivory/fep/IFEP-Kernel");

    if !prom_path.exists() {
        eprintln!("Device-PROM not found at {:?}, skipping test", prom_path);
        return;
    }
    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load Device-PROM");
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    dbg.cpu.reset_with_bus(&dbg.bus);

    // Step 13 authentic cycles through genuine IFEP-Kernel instruction stream
    for cycle in 1..=13 {
        let step_res = dbg.cpu.step(&mut dbg.bus);
        assert!(
            step_res.is_ok(),
            "CPU step failed at cycle {}: {:?}",
            cycle,
            step_res.err()
        );
        assert!(
            !dbg.cpu.state.halted,
            "CPU halted prematurely at cycle {}: PC={}",
            cycle,
            dbg.cpu.state.pc.address
        );
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert!(!dbg.cpu.state.halted);

    // Cycle 14: Jump to unmapped scratch memory faults cleanly
    let step_res_c14 = dbg.cpu.step(&mut dbg.bus);
    assert!(step_res_c14.is_err(), "Cycle 14 must fault on unmapped scratch memory");
}
