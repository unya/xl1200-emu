//! Adversarial Challenger Tests for TRUNCATE Edge Cases (Milestone 1 Iteration 2)
//!
//! Stress-tests:
//! 1. Fixnum division by zero (immediate 0, pop 0, positive/negative/zero/extreme dividends).
//! 2. Float division by zero (SingleFloat/DoubleFloat operands with zero divisors).
//! 3. Positive signed immediate offsets (+1, +2, +3, +127).
//! 4. Negative signed immediate offsets (-1, -2, -3, -128).
//! 5. Arithmetic overflow (i32::MIN / -1 in immediate and pop modes).
//! 6. Non-numeric operand type exceptions (Null, Symbol, List).
//! 7. Authentic Solstice IFEP-Kernel stepping through Truncate IMM[0xfe] at 0o777553145 and stack verification.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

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

/// Helper to execute a single TRUNCATE instruction with immediate offset.
fn exec_truncate_imm(dividend_tag: DataType, dividend_val: u32, imm_offset: u8) -> Result<(i32, i32), String> {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, dividend_tag, dividend_val));
    // Mode 3 = Immediate, opcode = op::TRUNCATE (0o206 = 0x86)
    let raw_inst = ((op::TRUNCATE as u32) << 10) | (3 << 8) | (imm_offset as u32);
    let inst = HalfwordInstruction::from_raw(raw_inst);
    cpu.execute_instruction(inst, Pc::default(), &mut bus)?;

    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    Ok((q.data() as i32, r.data() as i32))
}

/// Helper to execute a single TRUNCATE instruction with stack pop mode (mode 2).
fn exec_truncate_pop(dividend_tag: DataType, dividend_val: u32, divisor_tag: DataType, divisor_val: u32) -> Result<(i32, i32), String> {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // In pop mode: arg1 (dividend) is pushed first, arg2 (divisor) is pushed second
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, dividend_tag, dividend_val));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, divisor_tag, divisor_val));

    // Mode 2 = SP pop, opcode = op::TRUNCATE
    let raw_inst = ((op::TRUNCATE as u32) << 10) | (2 << 8) | 0;
    let inst = HalfwordInstruction::from_raw(raw_inst);
    cpu.execute_instruction(inst, Pc::default(), &mut bus)?;

    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    Ok((q.data() as i32, r.data() as i32))
}

// =========================================================================
// 1. Fixnum Division by Zero
// =========================================================================

#[test]
fn challenge_truncate_fixnum_division_by_zero_immediate() {
    // 1. Positive dividend / 0
    let res = exec_truncate_imm(DataType::Fixnum, 100, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // 2. Negative dividend / 0
    let res = exec_truncate_imm(DataType::Fixnum, (-100i32) as u32, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // 3. Zero dividend / 0
    let res = exec_truncate_imm(DataType::Fixnum, 0, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // 4. Extreme values / 0
    let res = exec_truncate_imm(DataType::Fixnum, i32::MAX as u32, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    let res = exec_truncate_imm(DataType::Fixnum, i32::MIN as u32, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));
}

#[test]
fn challenge_truncate_fixnum_division_by_zero_stack_pop() {
    let res = exec_truncate_pop(DataType::Fixnum, 42, DataType::Fixnum, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    let res = exec_truncate_pop(DataType::Fixnum, (-42i32) as u32, DataType::Fixnum, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    let res = exec_truncate_pop(DataType::Fixnum, 0, DataType::Fixnum, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));
}

// =========================================================================
// 2. Float Division by Zero
// =========================================================================

#[test]
fn challenge_truncate_float_division_by_zero() {
    // SingleFloat(42.0) / Fixnum(0)
    let float_val = 42.0f32.to_bits();
    let res = exec_truncate_imm(DataType::SingleFloat, float_val, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // SingleFloat(42.0) / SingleFloat(0.0)
    let res = exec_truncate_pop(DataType::SingleFloat, float_val, DataType::SingleFloat, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // Fixnum(100) / SingleFloat(0.0)
    let res = exec_truncate_pop(DataType::Fixnum, 100, DataType::SingleFloat, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // DoubleFloat(0x132bc835) / Fixnum(0) via immediate
    let res = exec_truncate_imm(DataType::DoubleFloat, 0x132bc835, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));

    // DoubleFloat(0x132bc835) / DoubleFloat(0) via pop
    let res = exec_truncate_pop(DataType::DoubleFloat, 0x132bc835, DataType::DoubleFloat, 0);
    assert_eq!(res, Err("Divide by zero".to_string()));
}

// =========================================================================
// 3. Positive Signed Immediate Offsets
// =========================================================================

#[test]
fn challenge_truncate_positive_signed_immediate_offsets() {
    // +1 (offset 0x01)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 100, 0x01).unwrap();
    assert_eq!(q, 100);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-100i32) as u32, 0x01).unwrap();
    assert_eq!(q, -100);
    assert_eq!(r, 0);

    // +2 (offset 0x02)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 7, 0x02).unwrap();
    assert_eq!(q, 3);
    assert_eq!(r, 1);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-7i32) as u32, 0x02).unwrap();
    assert_eq!(q, -3);
    assert_eq!(r, -1);

    // +3 (offset 0x03)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 7, 0x03).unwrap();
    assert_eq!(q, 2);
    assert_eq!(r, 1);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-7i32) as u32, 0x03).unwrap();
    assert_eq!(q, -2);
    assert_eq!(r, -1);

    // +127 (offset 0x7F, maximum positive signed 8-bit offset)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 254, 0x7F).unwrap();
    assert_eq!(q, 2);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, 300, 0x7F).unwrap();
    assert_eq!(q, 2);
    assert_eq!(r, 46);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-300i32) as u32, 0x7F).unwrap();
    assert_eq!(q, -2);
    assert_eq!(r, -46);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, i32::MAX as u32, 0x7F).unwrap();
    assert_eq!(q, 2147483647 / 127);
    assert_eq!(r, 2147483647 % 127);
}

// =========================================================================
// 4. Negative Signed Immediate Offsets
// =========================================================================

#[test]
fn challenge_truncate_negative_signed_immediate_offsets() {
    // -1 (offset 0xFF)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 100, 0xFF).unwrap();
    assert_eq!(q, -100);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-100i32) as u32, 0xFF).unwrap();
    assert_eq!(q, 100);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, 0, 0xFF).unwrap();
    assert_eq!(q, 0);
    assert_eq!(r, 0);

    // -2 (offset 0xFE, the authentic Solstice kernel offset)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 10, 0xFE).unwrap();
    assert_eq!(q, -5);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, 7, 0xFE).unwrap();
    assert_eq!(q, -3);
    assert_eq!(r, 1);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-7i32) as u32, 0xFE).unwrap();
    assert_eq!(q, 3);
    assert_eq!(r, -1);

    // Authentic value from Solstice IFEP-Kernel word 36,424 (DoubleFloat 0x132bc835 / -2)
    let (q, r) = exec_truncate_imm(DataType::DoubleFloat, 0x132bc835, 0xFE).unwrap();
    assert_eq!(q, -160818202);
    assert_eq!(r, 1);

    // -3 (offset 0xFD)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 7, 0xFD).unwrap();
    assert_eq!(q, -2);
    assert_eq!(r, 1);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-7i32) as u32, 0xFD).unwrap();
    assert_eq!(q, 2);
    assert_eq!(r, -1);

    // -128 (offset 0x80, minimum negative signed 8-bit offset)
    let (q, r) = exec_truncate_imm(DataType::Fixnum, 256, 0x80).unwrap();
    assert_eq!(q, -2);
    assert_eq!(r, 0);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, 300, 0x80).unwrap();
    assert_eq!(q, -2);
    assert_eq!(r, 44);

    let (q, r) = exec_truncate_imm(DataType::Fixnum, (-300i32) as u32, 0x80).unwrap();
    assert_eq!(q, 2);
    assert_eq!(r, -44);
}

// =========================================================================
// 5. Overflow Edge Cases (i32::MIN / -1)
// =========================================================================

#[test]
fn challenge_truncate_overflow_protection() {
    // i32::MIN / -1 in immediate mode (offset 0xFF = -1)
    let res = exec_truncate_imm(DataType::Fixnum, i32::MIN as u32, 0xFF);
    assert_eq!(res, Err("Arithmetic overflow in division".to_string()));

    // i32::MIN / -1 in stack pop mode
    let res = exec_truncate_pop(DataType::Fixnum, i32::MIN as u32, DataType::Fixnum, (-1i32) as u32);
    assert_eq!(res, Err("Arithmetic overflow in division".to_string()));
}

// =========================================================================
// 6. Non-Numeric Operand Exceptions
// =========================================================================

#[test]
fn challenge_truncate_non_numeric_type_exceptions() {
    // Null dividend
    let res = exec_truncate_imm(DataType::Null, 0, 0x02);
    assert!(res.is_err());
    assert!(res.unwrap_err().contains("NumericTypeException"));

    // Symbol dividend
    let res = exec_truncate_imm(DataType::Symbol, 0x1234, 0x02);
    assert!(res.is_err());
    assert!(res.unwrap_err().contains("NumericTypeException"));

    // List dividend
    let res = exec_truncate_imm(DataType::List, 0x5678, 0x02);
    assert!(res.is_err());
    assert!(res.unwrap_err().contains("NumericTypeException"));

    // Null divisor in pop mode
    let res = exec_truncate_pop(DataType::Fixnum, 10, DataType::Null, 0);
    assert!(res.is_err());
    assert!(res.unwrap_err().contains("NumericTypeException"));
}

// =========================================================================
// 7. Authentic Solstice IFEP-Kernel Stepping & Stack Verification
// =========================================================================

#[test]
fn challenge_authentic_solstice_truncate_stack_state() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Organic reset lands on authentic reset entry
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
    // Test Truncate instruction execution sequence at 0o777553140 in IFEP-Kernel
    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);

    // Step 9 cycles: pushes 8 literals + 1 DoubleFloat
    for cycle in 1..=9 {
        let res = dbg.step_instruction();
        assert!(res.is_ok(), "Cycle {} failed: {:?}", cycle, res.err());
    }

    // Stack top before Truncate is DoubleFloat(0x132bc835)
    let pre_tos = dbg.cpu.state.tos;
    assert_eq!(pre_tos.tag(), DataType::DoubleFloat);
    assert_eq!(pre_tos.data(), 0x132bc835);

    // Step cycle 10: executes Truncate IMM[0xfe]
    let res = dbg.step_instruction();
    assert!(res.is_ok(), "Cycle 10 (Truncate) failed: {:?}", res.err());

    // After Truncate: TOS is remainder (1), stack under TOS is quotient (-160818202)
    let tos = dbg.cpu.state.tos;
    assert_eq!(tos.tag(), DataType::Fixnum);
    assert_eq!(tos.data(), 1, "TOS remainder must be 1");

    // Pop remainder to inspect quotient
    let rem = dbg.cpu.pop_stack(&mut dbg.bus);
    assert_eq!(rem.data(), 1);
    let quot = dbg.cpu.pop_stack(&mut dbg.bus);
    assert_eq!(quot.tag(), DataType::Fixnum);
    assert_eq!(quot.data() as i32, -160818202, "Quotient must be -160818202");
}

#[test]
fn challenge_authentic_solstice_cycles_1_to_25_trace() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    println!("Starting trace from organic reset PC: {:?}", dbg.cpu.state.pc);
    for cycle in 1..=25 {
        let pc_before = dbg.cpu.state.pc;
        let word = dbg.bus.read_word(pc_before.address);
        let step_res = dbg.step_instruction();
        println!("Cycle {:2}: PC {:?} Word: {:?} -> step: {:?}, halted: {}", cycle, pc_before, word, step_res, dbg.cpu.state.halted);
        if dbg.cpu.state.halted || step_res.is_err() {
            println!("Stopping trace at cycle {}", cycle);
            break;
        }
    }
}
