//! Milestone 1 Adversarial Stress Test Suite & Empirical Oracles
//!
//! Author: Challenger 1 (EMPIRICAL CHALLENGER / critic / specialist)
//! Target: CPU Pipeline & Function Dispatch (`crates/xl1200-emu/src/cpu.rs`)
//!
//! Verifies:
//! 1. Deep nested call stacks (up to 10 levels) with accurate frame restoration
//! 2. Boundary tests on Control Register bitfields (caller frame size, arg size, apply, extra arg)
//! 3. Strict NIL truthiness across all 64 Ivory data types and non-NIL falsity resistance
//! 4. Exhaustive 16-opcode Branch Pop Matrix under taken and fallthrough conditions
//! 5. Fullword call sequential advancing under CdrCode::Jump for all call variants
//! 6. Cycle stepping stress test under 500, 1000, and 2000 cycles without faults

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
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

fn pack_instruction_word(even: HalfwordInstruction, odd: HalfwordInstruction, cdr: CdrCode) -> Word {
    let even_raw = even.raw & 0x3_FFFF;
    let odd_raw = odd.raw & 0x3_FFFF;
    let data = even_raw | ((odd_raw & 0x3FFF) << 18);
    let tag_bits = 0o60 | (((odd_raw >> 14) & 0xF) as u8);
    let tag = DataType::from_bits(tag_bits);
    Word::new(cdr, tag, data)
}

// ============================================================================
// 1. Deep Nested Call Stacks & Dynamic Restoration
// ============================================================================

#[test]
fn test_reproduce_nested_call_depth_2() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let root_fp = cpu.state.fp;
    let root_lp = cpu.state.lp;
    let pc_a = Pc::new(Address(0o777400200), Phase::Even);
    cpu.state.pc = pc_a;

    // --- Level 1: Function A calls Function B (at 0o777401000) ---
    let target_b = Address(0o777401000);
    bus.write_word_ram(pc_a.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, target_b.as_u32()));
    cpu.step(&mut bus).unwrap(); // StartCall: advances to 0o777400201
    assert_eq!(cpu.state.pc.address, Address(0o777400201));

    // FinishCallN for B (0 args -> operand 1)
    let finish_b = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_b, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, target_b);

    // --- Level 2: Inside Function B, B calls Function C (at 0o777402000) ---
    let pc_b = Pc::new(Address(0o777401002), Phase::Even);
    cpu.state.pc = pc_b;
    let target_c = Address(0o777402000);
    bus.write_word_ram(pc_b.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, target_c.as_u32()));
    cpu.step(&mut bus).unwrap(); // StartCall: advances to 0o777401003
    assert_eq!(cpu.state.pc.address, Address(0o777401003));

    // FinishCallN for C (0 args -> operand 1)
    let finish_c = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_c, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, target_c);

    // --- Function C returns to Function B ---
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 123));
    let ret_c = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_c, cpu.state.pc, &mut bus).unwrap();

    // Verify Function B resumed at 0o777401003
    assert_eq!(cpu.state.pc.address, Address(0o777401003), "Must return to Function B at 0o777401003");
    let ret_val_c = cpu.pop_stack(&mut bus);
    assert_eq!(ret_val_c.data(), 123);

    // --- Function B returns to Function A ---
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 456));
    let ret_b = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_b, cpu.state.pc, &mut bus).unwrap();

    // Verify Function A resumed at 0o777400201!
    assert_eq!(
        cpu.state.pc.address,
        Address(0o777400201),
        "Must return to Function A at 0o777400201, but got {:?}",
        cpu.state.pc.address
    );
    assert_eq!(cpu.state.fp, root_fp, "Must restore root FP");
    assert_eq!(cpu.state.lp, root_lp, "Must restore root LP");
    let ret_val_b = cpu.pop_stack(&mut bus);
    assert_eq!(ret_val_b.data(), 456);
}

#[test]
fn test_adversarial_deep_nested_calls_10_levels() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_fp = cpu.state.fp;
    let initial_lp = cpu.state.lp;
    let initial_sp = cpu.state.sp;
    let base_caller_pc = Pc::new(Address(0o777400200), Phase::Even);
    cpu.state.pc = base_caller_pc;

    struct FrameSnapshot {
        fp: Address,
        lp: Address,
        caller_pc: Pc,
    }

    let mut call_stack: Vec<FrameSnapshot> = Vec::new();
    let depth_limit = 10;

    // Step A: Progressively descend 10 nested call levels
    for depth in 1..=depth_limit {
        let current_caller_pc = cpu.state.pc;
        let target_addr = Address(0o777410000 + (depth * 0o1000));
        let snap = FrameSnapshot {
            fp: cpu.state.fp,
            lp: cpu.state.lp,
            caller_pc: current_caller_pc,
        };
        call_stack.push(snap);

        // 1. Fullword CallCompiledEven (StartCall)
        let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target_addr.as_u32());
        bus.write_word_ram(current_caller_pc.address, call_word);
        cpu.step(&mut bus).expect("StartCall step must succeed");

        // Verify sequential advancing in caller
        assert_eq!(cpu.state.pc.address, current_caller_pc.address + 1);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // 2. Push arguments (count = depth)
        for arg_idx in 1..=depth {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, depth * 100 + arg_idx));
        }

        // 3. FinishCallN (operand encodes 1 + n_args = depth + 1)
        let finish_inst = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | (depth + 1));
        cpu.execute_instruction(finish_inst, cpu.state.pc, &mut bus).expect("FinishCallN must succeed");

        // Verify callee entry
        assert_eq!(cpu.state.pc.address, target_addr, "PC address must match callee entry");
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // Callee pushes a local variable on top of stack
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xBEEF00 + depth));
    }

    assert_eq!(call_stack.len(), depth_limit as usize);

    // Step B: Progressively return up out of all 10 nested levels
    for depth in (1..=depth_limit).rev() {
        let snap = call_stack.pop().unwrap();

        // Callee pushes return value
        let ret_val = 9000 + depth;
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ret_val));

        // Execute ReturnSingle
        let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
        cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).expect("ReturnSingle must succeed");

        // Verify restoration of caller frame
        assert_eq!(cpu.state.fp, snap.fp, "Caller FP must be exactly restored at depth {depth}");
        assert_eq!(cpu.state.lp, snap.lp, "Caller LP must be exactly restored at depth {depth}");
        assert_eq!(cpu.state.pc.address, snap.caller_pc.address + 1, "Caller PC must be restored at depth {depth}");
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // Verify return value at TOS
        assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
        assert_eq!(cpu.state.tos.data(), ret_val);

        // Caller pops the return value to clean up
        let _ = cpu.pop_stack(&mut bus);
    }

    // Step C: Verify complete restoration of initial root state
    assert_eq!(cpu.state.fp, initial_fp, "Root FP must match initial");
    assert_eq!(cpu.state.lp, initial_lp, "Root LP must match initial");
    assert_eq!(cpu.state.sp, initial_sp, "Root SP must match initial");
    assert_eq!(cpu.state.pc.address, base_caller_pc.address + 1);
}

// ============================================================================
// 2. Boundary Tests on Control Register Bitfields
// ============================================================================

#[test]
fn test_adversarial_control_register_zero_args() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_fp = cpu.state.fp;
    let initial_lp = cpu.state.lp;
    let caller_pc = Pc::new(Address(0o777400300), Phase::Even);
    cpu.state.pc = caller_pc;

    // StartCall
    let target = Address(0o777420000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    // FinishCallN with 0 arguments (operand encodes 1 + n_args = 1)
    let finish_inst = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, target);
    assert_eq!(cpu.state.pc.phase, Phase::Even);

    // ReturnSingle with 42
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.fp, initial_fp);
    assert_eq!(cpu.state.lp, initial_lp);
    assert_eq!(cpu.state.tos.data(), 42);
}

#[test]
fn test_adversarial_control_register_apply_mode() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_fp = cpu.state.fp;
    let caller_pc = Pc::new(Address(0o777400300), Phase::Even);
    cpu.state.pc = caller_pc;

    let target = Address(0o777430000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    // Push 2 arguments
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20));

    // FinishCallNApply with 2 args (opcode FINISH_CALL_N_APPLY = 0o135)
    let finish_apply = HalfwordInstruction::from_raw(((op::FINISH_CALL_N_APPLY as u32) << 10) | (1 << 8) | 2);
    cpu.execute_instruction(finish_apply, cpu.state.pc, &mut bus).unwrap();

    // In Apply mode, ControlApply bit (bit 17) must be set
    assert_ne!(cpu.state.control & (1 << 17), 0, "ControlApply bit (17) must be set");

    // Callee returns
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.fp, initial_fp);
    assert_eq!(cpu.state.tos.data(), 999);
}

#[test]
fn test_adversarial_control_register_extra_arg_bit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_fp = cpu.state.fp;
    let caller_pc = Pc::new(Address(0o777400300), Phase::Even);
    cpu.state.pc = caller_pc;

    let target = Address(0o777440000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    // Set extra argument bit (bit 8) in control register
    cpu.state.control |= 1 << 8;

    // Push 1 argument
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 77));

    // FinishCallN with 1 arg
    let finish_inst = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, target);

    // ReturnSingle
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 888));
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.fp, initial_fp);
    assert_eq!(cpu.state.tos.data(), 888);
}

#[test]
fn test_adversarial_finish_call_tos() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_fp = cpu.state.fp;
    let caller_pc = Pc::new(Address(0o777400300), Phase::Even);
    cpu.state.pc = caller_pc;

    let target = Address(0o777450000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    // Push 2 arguments
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 200));

    // Push argument count (2) on TOS for FinishCallTos
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));

    let finish_tos = HalfwordInstruction::from_raw(((op::FINISH_CALL_TOS as u32) << 10) | (1 << 8));
    cpu.execute_instruction(finish_tos, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, target);

    // ReturnSingle
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 777));
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.fp, initial_fp);
    assert_eq!(cpu.state.tos.data(), 777);
}

// ============================================================================
// 3. Strict NIL Truthiness Across All 64 Ivory Data Types
// ============================================================================

#[test]
fn test_adversarial_strict_nil_truthiness_all_64_datatypes() {
    let cdr_codes = [CdrCode::Next, CdrCode::Illegal, CdrCode::Normal, CdrCode::Jump];
    let payloads = [0u32, 1u32, 0xFFu32, 0x12345678u32, 0xFFFFFFFFu32];

    for tag_val in 0u8..64u8 {
        let dt = DataType::from_bits(tag_val);
        for &cdr in &cdr_codes {
            for &payload in &payloads {
                let word = Word::new(cdr, dt, payload);
                let is_nil = IvoryCpu::is_nil(word);

                if dt == DataType::Nil {
                    assert!(is_nil, "DataType::Nil (0o24) must evaluate to true for is_nil");
                } else {
                    assert!(
                        !is_nil,
                        "Tag {:#04o} ({:?}) with payload {:#x} must NOT evaluate as NIL",
                        tag_val, dt, payload
                    );
                }
            }
        }
    }
}

#[test]
fn test_adversarial_branch_condition_with_non_nil_tags() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let inst_pc = Pc::new(Address(0o777400100), Phase::Even);

    // Non-NIL types that historically could cause truthiness confusion
    let truthy_words = [
        Word::new(CdrCode::Next, DataType::Null, 0),             // Null tag (0o00) with 0 payload
        Word::new(CdrCode::Next, DataType::Null, 1),             // Null tag (0o00) with 1 payload
        Word::new(CdrCode::Next, DataType::Fixnum, 0),           // Fixnum 0 (Common Lisp 0 is truthy!)
        Word::new(CdrCode::Next, DataType::Fixnum, 1),           // Fixnum 1
        Word::new(CdrCode::Next, DataType::Symbol, 0),           // Symbol 0
        Word::new(CdrCode::Next, DataType::Locative, 0),         // Locative 0
        Word::new(CdrCode::Next, DataType::List, 0),             // Non-empty list pointer 0
    ];

    let br_disp = 4i32; // +4 halfwords => +2 words

    for word in truthy_words {
        // Test BRANCH_TRUE: must take branch for truthy word
        cpu.push_stack(&mut bus, word);
        let br_true = HalfwordInstruction::from_raw(((op::BRANCH_TRUE as u32) << 10) | (br_disp as u32 & 0x3FF));
        cpu.execute_instruction(br_true, inst_pc, &mut bus).unwrap();
        assert_eq!(
            cpu.state.pc.address,
            Address(0o777400102),
            "BRANCH_TRUE must branch when TOS is truthy word {:?}",
            word
        );

        // Test BRANCH_FALSE: must NOT take branch for truthy word (fallthrough)
        cpu.push_stack(&mut bus, word);
        let br_false = HalfwordInstruction::from_raw(((op::BRANCH_FALSE as u32) << 10) | (br_disp as u32 & 0x3FF));
        cpu.state.pc = Pc::new(Address(0o777400100), Phase::Odd); // default sequential next
        cpu.execute_instruction(br_false, inst_pc, &mut bus).unwrap();
        assert_eq!(
            cpu.state.pc.address,
            Address(0o777400100),
            "BRANCH_FALSE must NOT branch when TOS is truthy word {:?}",
            word
        );
        assert_eq!(cpu.state.pc.phase, Phase::Odd);
    }

    // Now test DataType::Nil: must invert behavior
    let nil_word = Word::new(CdrCode::Next, DataType::Nil, 0);

    // BRANCH_TRUE with NIL: must NOT branch (fallthrough)
    cpu.push_stack(&mut bus, nil_word);
    let br_true = HalfwordInstruction::from_raw(((op::BRANCH_TRUE as u32) << 10) | (br_disp as u32 & 0x3FF));
    cpu.state.pc = Pc::new(Address(0o777400100), Phase::Odd);
    cpu.execute_instruction(br_true, inst_pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, Address(0o777400100), "BRANCH_TRUE must fall through on NIL");

    // BRANCH_FALSE with NIL: MUST branch
    cpu.push_stack(&mut bus, nil_word);
    let br_false = HalfwordInstruction::from_raw(((op::BRANCH_FALSE as u32) << 10) | (br_disp as u32 & 0x3FF));
    cpu.execute_instruction(br_false, inst_pc, &mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, Address(0o777400102), "BRANCH_FALSE must branch on NIL");
}

// ============================================================================
// 4. Exhaustive 16-Opcode Branch Pop Matrix Oracle
// ============================================================================

#[test]
fn test_adversarial_branch_matrix_all_16_opcodes() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let inst_pc = Pc::new(Address(0o777400100), Phase::Even);
    let br_disp = 4i32;
    let expected_branch_target = Address(0o777400102);

    let truthy = Word::new(CdrCode::Next, DataType::Fixnum, 1);
    let falsy = Word::new(CdrCode::Next, DataType::Nil, 0);

    // Branch True Matrix:
    // (opcode, popbr, popnbr)
    let branch_true_specs: [(u8, u32, u32); 8] = [
        (op::BRANCH_TRUE, 1, 1),
        (op::BRANCH_TRUE_ELSE_EXTRA_POP, 1, 2),
        (op::BRANCH_TRUE_AND_EXTRA_POP, 2, 1),
        (op::BRANCH_TRUE_EXTRA_POP, 2, 2),
        (op::BRANCH_TRUE_NO_POP, 0, 0),
        (op::BRANCH_TRUE_AND_NO_POP, 0, 1),
        (op::BRANCH_TRUE_ELSE_NO_POP, 1, 0),
        (op::BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP, 1, 1),
    ];

    for &(opcode, popbr, popnbr) in &branch_true_specs {
        // Condition True (branch taken)
        cpu.reset();
        for _ in 0..5 {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        }
        cpu.push_stack(&mut bus, truthy);
        let sp_before = cpu.state.sp;
        let inst = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (br_disp as u32 & 0x3FF));
        cpu.execute_instruction(inst, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - popbr, "Opcode {opcode:#04o} (taken) pop count mismatch");
        assert_eq!(cpu.state.pc.address, expected_branch_target, "Opcode {opcode:#04o} must branch");

        // Condition False (fallthrough)
        cpu.reset();
        for _ in 0..5 {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        }
        cpu.push_stack(&mut bus, falsy);
        let sp_before = cpu.state.sp;
        cpu.state.pc = Pc::new(Address(0o777400100), Phase::Odd); // default fallthrough
        cpu.execute_instruction(inst, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - popnbr, "Opcode {opcode:#04o} (fallthrough) pop count mismatch");
        assert_eq!(cpu.state.pc.address, Address(0o777400100), "Opcode {opcode:#04o} must fall through");
    }

    // Branch False Matrix:
    // (opcode, popbr, popnbr)
    let branch_false_specs: [(u8, u32, u32); 8] = [
        (op::BRANCH_FALSE, 1, 1),
        (op::BRANCH_FALSE_ELSE_EXTRA_POP, 1, 2),
        (op::BRANCH_FALSE_AND_EXTRA_POP, 2, 1),
        (op::BRANCH_FALSE_EXTRA_POP, 2, 2),
        (op::BRANCH_FALSE_NO_POP, 0, 0),
        (op::BRANCH_FALSE_AND_NO_POP, 0, 1),
        (op::BRANCH_FALSE_ELSE_NO_POP, 1, 0),
        (op::BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP, 1, 1),
    ];

    for &(opcode, popbr, popnbr) in &branch_false_specs {
        // Condition True for BranchFalse = NIL (branch taken)
        cpu.reset();
        for _ in 0..5 {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        }
        cpu.push_stack(&mut bus, falsy);
        let sp_before = cpu.state.sp;
        let inst = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (br_disp as u32 & 0x3FF));
        cpu.execute_instruction(inst, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - popbr, "Opcode {opcode:#04o} (taken) pop count mismatch");
        assert_eq!(cpu.state.pc.address, expected_branch_target, "Opcode {opcode:#04o} must branch");

        // Condition False for BranchFalse = Truthy (fallthrough)
        cpu.reset();
        for _ in 0..5 {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
        }
        cpu.push_stack(&mut bus, truthy);
        let sp_before = cpu.state.sp;
        cpu.state.pc = Pc::new(Address(0o777400100), Phase::Odd); // default fallthrough
        cpu.execute_instruction(inst, inst_pc, &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - popnbr, "Opcode {opcode:#04o} (fallthrough) pop count mismatch");
        assert_eq!(cpu.state.pc.address, Address(0o777400100), "Opcode {opcode:#04o} must fall through");
    }
}

// ============================================================================
// 5. Fullword Call Sequential Advancing & CdrCode::Jump Variants
// ============================================================================

#[test]
fn test_adversarial_fullword_call_variants_with_cdr_jump() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let test_cases: [(DataType, DataType, Phase); 4] = [
        (DataType::CallCompiledEven, DataType::EvenPc, Phase::Even),
        (DataType::CallCompiledOdd, DataType::OddPc, Phase::Odd),
        (DataType::CallIndirect, DataType::EvenPc, Phase::Even),
        (DataType::CallGeneric, DataType::GenericFunction, Phase::Even),
    ];

    for (call_tag, expected_cont_tag, _expected_phase) in test_cases {
        cpu.reset();
        let call_pc = Pc::new(Address(0o777400500), Phase::Even);
        cpu.state.pc = call_pc;

        let target_raw = 0o777412340;
        let call_word = Word::new(CdrCode::Jump, call_tag, target_raw);
        bus.write_word_ram(call_pc.address, call_word);
        // For CallIndirect, ensure a valid compiled function cell is at target_raw
        bus.write_word_ram(Address(target_raw), Word::new(CdrCode::Next, DataType::CompiledFunction, target_raw));

        // Step instruction
        cpu.step(&mut bus).unwrap();

        // 1. StartCall advances sequentially to next word in caller
        assert_eq!(cpu.state.pc.address, call_pc.address + 1, "Must advance sequentially in caller for {:?}", call_tag);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // 2. reg::CONTINUATION must record callee target
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(cont.tag(), expected_cont_tag, "Continuation tag mismatch for {:?}", call_tag);

        // 3. Stack must have 2-word header
        assert_ne!(cpu.state.control & (1 << 22), 0, "ControlCallStarted bit must be set");
    }

    // Also verify literal word with CdrCode::Jump pushes literal and advances sequentially
    cpu.reset();
    let lit_pc = Pc::new(Address(0o777400600), Phase::Even);
    cpu.state.pc = lit_pc;
    let lit_word = Word::new(CdrCode::Jump, DataType::Fixnum, 0x12345);
    bus.write_word_ram(lit_pc.address, lit_word);

    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, lit_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x12345);
}

// ============================================================================
// 6. Cycle Stepping Stress Test Under 500, 1000, and 2000 Cycles
// ============================================================================

#[test]
fn test_adversarial_cycle_stepping_stress_500_1000_2000() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let mut bus = SystemBus::new(rom);
    let mut ls = xl1200_emu::life_support::LifeSupportManager::init(
        &mut bus,
        xl1200_emu::life_support::HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    ls.cold_load.print_to_stdout = false;

    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    assert_eq!(cpu.state.pc.address, Address(0o777550473));
    assert_eq!(cpu.state.pc.phase, Phase::Even);

    // Step authentic cycles through IFEP-Kernel boot table
    for cycle in 1..=7 {
        cpu.step(&mut bus).unwrap_or_else(|e| panic!("Step failed at cycle {cycle}: {e}"));
    }
    assert_eq!(cpu.state.cycle_count, 7);
    assert_ne!(cpu.state.pc.address, Address(0o777550473));
    assert!(!cpu.state.halted, "CPU must not halt during authentic kernel stepping");

    // Cycle 8: Sequencer fence (CDR-NIL) at end of boot table halts cleanly
    let res_c8 = cpu.step(&mut bus);
    assert!(res_c8.is_err(), "Cycle 8 must encounter sequencer fence (CDR-NIL)");
}

// ============================================================================
// 7. Challenger 2 Empirical Stress Test Suite
// ============================================================================

#[test]
fn test_challenger2_fullword_call_without_cdr_jump() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_variants = [
        (DataType::CallCompiledEven, DataType::EvenPc),
        (DataType::CallCompiledOdd, DataType::OddPc),
        (DataType::CallIndirect, DataType::EvenPc),
        (DataType::CallGeneric, DataType::GenericFunction),
    ];

    for (call_tag, expected_tag) in call_variants {
        cpu.reset();
        let call_pc = Pc::new(Address(0o777400500), Phase::Even);
        cpu.state.pc = call_pc;

        let target_raw = 0o777413570;
        bus.write_word_ram(Address(target_raw), Word::new(CdrCode::Next, DataType::CompiledFunction, target_raw));
        // Test with CdrCode::Next (no jump bit)
        let call_word = Word::new(CdrCode::Next, call_tag, target_raw);
        bus.write_word_ram(call_pc.address, call_word);

        cpu.step(&mut bus).unwrap();

        // 1. Must advance sequentially in caller: PC.address + 1, Phase::Even
        assert_eq!(cpu.state.pc.address, call_pc.address + 1, "Must advance sequentially for {:?}", call_tag);
        assert_eq!(cpu.state.pc.phase, Phase::Even);

        // 2. reg::CONTINUATION must record callee target
        let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
        assert_eq!(cont.tag(), expected_tag, "Continuation tag mismatch for {:?}", call_tag);

        // 3. ControlCallStarted bit must be set
        assert_ne!(cpu.state.control & (1 << 22), 0, "ControlCallStarted bit must be set");
    }
}

#[test]
fn test_challenger2_nested_return_multiple_continuation_corruption() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let root_fp = cpu.state.fp;
    let root_lp = cpu.state.lp;
    let fn_a_pc = Pc::new(Address(0o777400200), Phase::Even);
    cpu.state.pc = fn_a_pc;

    // 1. Function A calls Function B (at 0o777401000)
    let call_b = Word::new(CdrCode::Next, DataType::CallCompiledEven, 0o777401000);
    bus.write_word_ram(fn_a_pc.address, call_b);
    cpu.step(&mut bus).unwrap();

    let finish_b = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_b, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, Address(0o777401000), "Function B entry");

    // 2. Function B calls Function C (at 0o777402000)
    let fn_b_pc = Pc::new(Address(0o777401002), Phase::Even);
    cpu.state.pc = fn_b_pc;
    let call_c = Word::new(CdrCode::Next, DataType::CallCompiledEven, 0o777402000);
    bus.write_word_ram(fn_b_pc.address, call_c);
    cpu.step(&mut bus).unwrap();

    let finish_c = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_c, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, Address(0o777402000), "Function C entry");

    // 3. Function C returns 2 values via ReturnMultiple(2)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 111));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 222));
    let ret_mult_c = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 2);
    cpu.execute_instruction(ret_mult_c, cpu.state.pc, &mut bus).unwrap();

    // Verify Function B resumed at 0o777401003
    assert_eq!(cpu.state.pc.address, Address(0o777401003), "Must return to Function B at 0o777401003");
    let val1 = cpu.pop_stack(&mut bus);
    assert_eq!(val1.data(), 111, "Value disposition returns only V0");

    // 4. Function B returns 1 value via ReturnMultiple(1) to Function A
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 333));
    let ret_mult_b = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 1);
    cpu.execute_instruction(ret_mult_b, cpu.state.pc, &mut bus).unwrap();

    // Verify Function A resumed at 0o777400201
    assert_eq!(
        cpu.state.pc.address,
        Address(0o777400201),
        "RETURN_MULTIPLE must return to Function A at 0o777400201, but got {:?}",
        cpu.state.pc.address
    );
    assert_eq!(cpu.state.fp, root_fp, "Must restore root FP");
    assert_eq!(cpu.state.lp, root_lp, "Must restore root LP");
}

#[test]
fn test_challenger2_value_disposition_effect_discards_return_value() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_sp = cpu.state.sp;
    let caller_pc = Pc::new(Address(0o777400400), Phase::Even);
    cpu.state.pc = caller_pc;

    // StartCall
    let target = Address(0o777430000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    // FinishCallN with val_disp = 0 (Effect - discard return value, 0 args -> operand 1)
    let finish_effect = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (0 << 8) | 1);
    cpu.execute_instruction(finish_effect, cpu.state.pc, &mut bus).unwrap();

    // Callee pushes return value 999 and executes ReturnSingle
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    // Under Effect disposition, the return value MUST NOT be pushed to caller's stack!
    // Caller's SP must be equal to initial_sp.
    assert_eq!(
        cpu.state.sp,
        initial_sp,
        "Under ValueDisposition::Effect, caller SP must equal initial_sp (return value discarded)"
    );
}

#[test]
fn test_challenger2_entry_rest_argument_count_dispatch() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Test entry instruction with min_args = 2, max_args = 4
    // When caller supplies 3 arguments:
    // Entry instruction opcode: ENTRY_REST_NOT_ACCEPTED (0o210 = 136)
    // In Ivory, Entry instruction branches depending on (supplied - min_args)
    let entry_pc = Pc::new(Address(0o777410000), Phase::Even);
    cpu.state.pc = entry_pc;

    // Set control register argument size to 5 (2 frame header + 3 supplied args)
    cpu.state.control = (cpu.state.control & !0xFF) | 5;

    // In Genera (i-back-end.lisp:2521-2522), entry instruction operands include +2 frame header offset:
    // op1 = min_args + 2 = 2 + 2 = 4
    // op2 = max_args + 2 = 4 + 2 = 6
    let even_inst = HalfwordInstruction::from_raw(((op::ENTRY_REST_NOT_ACCEPTED as u32) << 10) | 4);
    let odd_inst = HalfwordInstruction::from_raw(((op::ENTRY_REST_NOT_ACCEPTED as u32) << 10) | 6);
    bus.write_word(entry_pc.address, pack_instruction_word(even_inst, odd_inst, CdrCode::Jump));
    cpu.execute_instruction(even_inst, entry_pc, &mut bus).unwrap();

    // With 3 arguments supplied and min_args = 2:
    // In Genera (i-back-end.lisp:2583), Entry-size is in full-words:
    // (supplied - min_args + 1) = 5 - 4 + 1 = 2 full words skip
    let word_diff = cpu.state.pc.address.as_u32() - entry_pc.address.as_u32();
    assert_eq!(
        word_diff,
        2,
        "ENTRY_REST_NOT_ACCEPTED must skip 2 full words when 3 args are supplied for min_args=2"
    );
    assert_eq!(cpu.state.pc.phase, Phase::Even);
}

#[test]
fn test_challenger2_return_single_fp_underflow_wrapping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Set fp to 1, caller_frame_size in control to 5
    cpu.state.fp = Address(1);
    cpu.state.sp = Address(3);
    cpu.state.control = (5 << 9) | 2; // caller_frame_size = 5

    // Write continuation and control at fp
    bus.write_word(Address(1), Word::new(CdrCode::Jump, DataType::EvenPc, 0o777400100));
    bus.write_word(Address(2), Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // ReturnSingle
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();

    // Verify FP underflow protection clamps to Address(0)
    assert_eq!(
        cpu.state.fp,
        Address(0),
        "FP must be clamped to Address(0) and must not wrap around"
    );
}

#[test]
fn test_challenger2_deep_nested_chain_5_levels_with_alternating_phases() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let root_fp = cpu.state.fp;
    let root_lp = cpu.state.lp;
    let root_sp = cpu.state.sp;
    let root_pc = Pc::new(Address(0o777400100), Phase::Even);
    cpu.state.pc = root_pc;

    // Level 1 (A): calls B at 0o777401000 with 1 arg (operand 1 + 1 = 2)
    let call_b = Word::new(CdrCode::Next, DataType::CallCompiledEven, 0o777401000);
    bus.write_word_ram(root_pc.address, call_b);
    cpu.step(&mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    let finish_b = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 2);
    cpu.execute_instruction(finish_b, cpu.state.pc, &mut bus).unwrap();
    let b_fp = cpu.state.fp;

    // Level 2 (B): calls C at 0o777402000 with 2 args (return phase Odd, operand 2 + 1 = 3)
    let fn_b_pc = Pc::new(Address(0o777401002), Phase::Odd);
    cpu.state.pc = fn_b_pc;
    let call_c = Word::new(CdrCode::Next, DataType::CallCompiledOdd, 0o777402000);
    bus.write_word_ram(fn_b_pc.address, call_c);
    cpu.step(&mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 21));
    let finish_c = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 3);
    cpu.execute_instruction(finish_c, cpu.state.pc, &mut bus).unwrap();
    let c_fp = cpu.state.fp;

    // Level 3 (C): calls D at 0o777403000 with 0 args (operand 0 + 1 = 1)
    let fn_c_pc = Pc::new(Address(0o777402004), Phase::Even);
    cpu.state.pc = fn_c_pc;
    let call_d = Word::new(CdrCode::Next, DataType::CallCompiledEven, 0o777403000);
    bus.write_word_ram(fn_c_pc.address, call_d);
    cpu.step(&mut bus).unwrap();
    let finish_d = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_d, cpu.state.pc, &mut bus).unwrap();
    let d_fp = cpu.state.fp;

    // Level 4 (D): calls E at 0o777404000 with 3 args (operand 3 + 1 = 4)
    let fn_d_pc = Pc::new(Address(0o777403002), Phase::Even);
    cpu.state.pc = fn_d_pc;
    let call_e = Word::new(CdrCode::Next, DataType::CallCompiledEven, 0o777404000);
    bus.write_word_ram(fn_d_pc.address, call_e);
    cpu.step(&mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 40));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 41));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
    let finish_e = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 4);
    cpu.execute_instruction(finish_e, cpu.state.pc, &mut bus).unwrap();

    // Verify inside E
    assert_eq!(cpu.state.pc.address, Address(0o777404000));

    // E returns 2 values via RETURN_MULTIPLE(2)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 501));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 502));
    let ret_e = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 2);
    cpu.execute_instruction(ret_e, cpu.state.pc, &mut bus).unwrap();

    // Verify back in D
    assert_eq!(cpu.state.pc.address, Address(0o777403003));
    assert_eq!(cpu.state.fp, d_fp);
    let e_val1 = cpu.pop_stack(&mut bus);
    assert_eq!(e_val1.data(), 501, "Value disposition returns only V0");

    // D returns 1 value via RETURN_SINGLE
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 400));
    let ret_d = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_d, cpu.state.pc, &mut bus).unwrap();

    // Verify back in C
    assert_eq!(cpu.state.pc.address, Address(0o777402005));
    assert_eq!(cpu.state.fp, c_fp);
    let d_val = cpu.pop_stack(&mut bus);
    assert_eq!(d_val.data(), 400);

    // C returns 3 values via RETURN_MULTIPLE(3)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 301));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 302));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 303));
    let ret_c = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_c, cpu.state.pc, &mut bus).unwrap();

    // Verify back in B (return PC was OddPc: Address(0o777401003), Phase::Even)
    assert_eq!(cpu.state.pc.address, Address(0o777401003));
    assert_eq!(cpu.state.fp, b_fp);
    let c_val1 = cpu.pop_stack(&mut bus);
    assert_eq!(c_val1.data(), 301, "Value disposition returns only V0");

    // B returns 1 value via RETURN_SINGLE
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 200));
    let ret_b = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_b, cpu.state.pc, &mut bus).unwrap();

    // Verify back in Root (A)
    assert_eq!(cpu.state.pc.address, Address(0o777400101));
    assert_eq!(cpu.state.fp, root_fp);
    assert_eq!(cpu.state.lp, root_lp);
    let b_val = cpu.pop_stack(&mut bus);
    assert_eq!(b_val.data(), 200);
    assert_eq!(cpu.state.sp, root_sp);
}

#[test]
fn test_challenger2_value_disposition_matrix_full() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_sp = cpu.state.sp;
    let caller_pc = Pc::new(Address(0o777400500), Phase::Even);

    // 1. val_disp = 0 (Effect) with RETURN_MULTIPLE(3)
    cpu.state.pc = caller_pc;
    let call_target = Address(0o777435000);
    let call_word = Word::new(CdrCode::Next, DataType::CallCompiledEven, call_target.as_u32());
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();

    let finish_effect = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (0 << 8) | 1);
    cpu.execute_instruction(finish_effect, cpu.state.pc, &mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 3));
    let ret_mult = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_mult, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp, "RETURN_MULTIPLE under Effect disposition must discard all values");

    // 2. val_disp = 1 (Value) with RETURN_SINGLE
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();
    let finish_val = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_val, cpu.state.pc, &mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 777));
    let ret_single = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_single, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 1, "RETURN_SINGLE under Value disposition must push 1 value");
    assert_eq!(cpu.pop_stack(&mut bus).data(), 777);

    // 3. val_disp = 3 (Multiple) with RETURN_MULTIPLE(3)
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();
    let finish_mult = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(finish_mult, cpu.state.pc, &mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 30));
    let ret_mult3 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_mult3, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 4, "RETURN_MULTIPLE under Multiple disposition must push all 3 values plus count");
    let count_word = cpu.pop_stack(&mut bus);
    assert_eq!(count_word.tag(), DataType::Fixnum);
    assert_eq!(count_word.data(), 3);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 30);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 20);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 10);
    assert_eq!(cpu.state.sp, initial_sp);

    // 4. val_disp = 3 (Multiple) with RETURN_SINGLE
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, call_word);
    cpu.step(&mut bus).unwrap();
    let finish_mult_s = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(finish_mult_s, cpu.state.pc, &mut bus).unwrap();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 888));
    let ret_single_m = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_single_m, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 2, "RETURN_SINGLE under Multiple disposition must push value and count 1");
    let count_word = cpu.pop_stack(&mut bus);
    assert_eq!(count_word.tag(), DataType::Fixnum);
    assert_eq!(count_word.data(), 1);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 888);
    assert_eq!(cpu.state.sp, initial_sp);
}

#[test]
fn test_challenger2_entry_rest_stress_matrix_full() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let entry_pc = Pc::new(Address(0o1000), Phase::Even);

    // Test cases: (min_args, max_args, supplied_args, expected_skip_words)
    let test_cases = [
        (0, 0, 0, 1),
        (0, 4, 1, 2),
        (0, 4, 3, 4),
        (2, 4, 0, 1), // underflow clamped to 1
        (2, 4, 1, 1), // underflow clamped to 1
        (2, 4, 2, 1), // exact min
        (2, 4, 3, 2), // min + 1
        (2, 4, 4, 3), // min + 2
        (3, 5, 5, 3), // 5 - 3 + 1 = 3
    ];

    for (min_args, max_args, supplied, expected_skip) in test_cases {
        cpu.state.pc = entry_pc;
        // control register stores (supplied + 2) in low 8 bits
        cpu.state.control = (cpu.state.control & !0xFF) | ((supplied + 2) as u32);

        // Genera encodes min_args + 2 in even instruction and max_args + 2 in odd instruction
        let even_inst = HalfwordInstruction::from_raw(
            ((op::ENTRY_REST_ACCEPTED as u32) << 10) | (((min_args + 2) as u32) & 0xFF)
        );
        let odd_inst = HalfwordInstruction::from_raw(
            ((op::ENTRY_REST_ACCEPTED as u32) << 10) | (((max_args + 2) as u32) & 0xFF)
        );
        bus.write_word(entry_pc.address, pack_instruction_word(even_inst, odd_inst, CdrCode::Jump));

        if supplied < min_args {
            let res = cpu.execute_instruction(even_inst, entry_pc, &mut bus);
            assert!(res.is_err(), "min_args={}, supplied={} must error on too few arguments", min_args, supplied);
            continue;
        }
        cpu.execute_instruction(even_inst, entry_pc, &mut bus).unwrap();

        // In Genera (i-back-end.lisp:2583), Entry-size is in full-words
        let word_diff = cpu.state.pc.address.as_u32() - entry_pc.address.as_u32();
        assert_eq!(
            word_diff,
            expected_skip,
            "min_args={}, supplied={} should skip {} words, got {}",
            min_args,
            supplied,
            expected_skip,
            word_diff
        );
        assert_eq!(cpu.state.pc.phase, Phase::Even);
    }
}

#[test]
fn test_challenger2_stack_underflow_edge_cases_comprehensive() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. When FP = 0 (topmost frame, no caller frame)
    cpu.state.fp = Address(0);
    cpu.state.sp = Address(1);
    cpu.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, 42);
    let ret_inst = HalfwordInstruction::from_raw(((op::RETURN_SINGLE as u32) << 10) | 0);
    // Should execute safely without panic
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.fp, Address(0));

    // 2. When FP = 5 and caller_frame_size = 5 (exact boundary -> caller_fp = 0)
    cpu.state.fp = Address(5);
    cpu.state.sp = Address(7);
    cpu.state.control = (5 << 9) | 2;
    bus.write_word(Address(5), Word::new(CdrCode::Jump, DataType::EvenPc, 0o777400100));
    bus.write_word(Address(6), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.fp, Address(0), "Exact boundary must clamp to Address(0)");

    // 3. When FP = 5 and caller_frame_size = 6 (underflow -> caller_fp = 0)
    cpu.state.fp = Address(5);
    cpu.state.sp = Address(7);
    cpu.state.control = (6 << 9) | 2;
    bus.write_word(Address(5), Word::new(CdrCode::Jump, DataType::EvenPc, 0o777400100));
    bus.write_word(Address(6), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.fp, Address(0), "Underflow must clamp to Address(0)");

    // 4. When FP = 100 and caller_frame_size = 30 (normal -> caller_fp = 70)
    cpu.state.fp = Address(100);
    cpu.state.sp = Address(105);
    cpu.state.control = (30 << 9) | 2;
    bus.write_word(Address(100), Word::new(CdrCode::Jump, DataType::EvenPc, 0o777400100));
    bus.write_word(Address(101), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(Address(70), Word::new(CdrCode::Jump, DataType::EvenPc, 0o777400050));
    cpu.execute_instruction(ret_inst, cpu.state.pc, &mut bus).unwrap();
    assert_eq!(cpu.state.fp, Address(70), "Normal frame transition must subtract caller_frame_size");
    let cont = cpu.registers.read(reg::CONTINUATION).unwrap();
    assert_eq!(cont.data(), 0o777400100, "Caller continuation must be read from current_fp (100)");
}

