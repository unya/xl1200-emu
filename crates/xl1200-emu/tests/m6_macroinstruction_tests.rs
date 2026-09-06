//! Milestone M6: Ivory Macroinstruction Verification Suite (Part 1: Groups 1, 3, 4, 8)
//!
//! Verifies authentic execution of Ivory macroinstructions:
//! - Group 1: ROT (0o220), LSH (0o221), ALU (0o214), STORE_CONDITIONAL (0o233),
//!   TAG (0o12), SET_TAG (0o327), DEREFERENCE (0o13), MERGE_CDR_NO_POP (0o342),
//!   SET_CDR_CODE_1 (0o146), SET_CDR_CODE_2 (0o147)
//! - Group 3: TYPE_MEMBER_0..7 (0o40..0o47), UNSIGNED_LESSP (0o331),
//!   UNSIGNED_LESSP_NO_POP (0o335), LOOP_INCREMENT_TOS_LESS_THAN (0o375),
//!   LOOP_DECREMENT_TOS (0o175)
//! - Group 4: RGETF (0o225), MEMBER (0o226), ASSOC (0o227), UNIFY (0o237),
//!   LOGIC_TAIL_TEST (0o14), PUSH_GLOBAL_LOGIC_VARIABLE (0o55),
//!   PUSH_LOCAL_LOGIC_VARIABLES (0o103)
//! - Group 8: P_LDB (0o172), P_TAG_LDB (0o173), P_DPB (0o372), P_TAG_DPB (0o373)

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::{IvoryCpu, SYMBOL_NIL, SYMBOL_T};
use xl1200_emu::registers::reg;

fn setup_test_environment() -> (IvoryCpu, SystemBus) {
    let bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    (cpu, bus)
}

// =========================================================================
// Group 1: Logic, Bitwise, and Field Manipulation
// =========================================================================

#[test]
fn test_rot_left_circular() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Rotate 0x1234_5678 left by 4 -> 0x2345_6781
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    // Operand mode: SP pop (offset 0, mode 2)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    let inst = HalfwordInstruction::from_raw(((op::ROT as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x2345_6781);

    // Rotate by 32 (32 & 0x1F = 0) -> no change
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xABCD_EF01));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 32));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xABCD_EF01);
}

#[test]
fn test_lsh_logical_shift() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Shift left by 4 (positive count)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x0123_4567));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    let inst = HalfwordInstruction::from_raw(((op::LSH as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x1234_5670);

    // Shift right by 4 (negative count: -4 as i32)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-4i32) as u32));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x0123_4567);

    // Shift right by 32 -> 0
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-32i32) as u32));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0);

    // Shift left by 32 -> 0
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 32));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0);
}

#[test]
fn test_alu_operations() {
    let (mut cpu, mut bus) = setup_test_environment();

    // 1. Boolean AND (function_class 0, boole_op 1 -> 1 << 10)
    cpu.registers.write(reg::ALU_AND_ROTATE_CONTROL, Word::new(CdrCode::Next, DataType::Fixnum, 1 << 10));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xF0F0_AAAA));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x0F0F_FFFF));
    let inst = HalfwordInstruction::from_raw(((op::ALU as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x0000_AAAA);

    // 2. Boolean XOR (function_class 0, boole_op 6 -> 6 << 10)
    cpu.registers.write(reg::ALU_AND_ROTATE_CONTROL, Word::new(CdrCode::Next, DataType::Fixnum, 6 << 10));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_5555));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_0000));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x5555_5555);

    // 3. Adder (function_class 2 -> 2 << 14) with signed overflow detection
    cpu.registers.write(reg::ALU_AND_ROTATE_CONTROL, Word::new(CdrCode::Next, DataType::Fixnum, 2 << 14));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x7FFF_FFFF));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x8000_0000);
    assert!(cpu.alu_overflow, "ALU adder should signal overflow for 0x7FFF_FFFF + 1");
}

#[test]
fn test_store_conditional_success_and_failure() {
    let (mut cpu, mut bus) = setup_test_environment();

    let target_addr = Address(0x0005_0000);
    // Initial memory word has CDR Normal, DataType Fixnum, value 42
    bus.write_word(target_addr, Word::new(CdrCode::Normal, DataType::Fixnum, 42));

    // Case 1: Matching old value -> successful store
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42)); // expected old value
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 99)); // new value
    let inst = HalfwordInstruction::from_raw(((op::STORE_CONDITIONAL as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos, SYMBOL_T);
    let updated_mem = bus.read_word(target_addr);
    assert_eq!(updated_mem.data(), 99);
    assert_eq!(updated_mem.cdr(), CdrCode::Normal, "STORE_CONDITIONAL must preserve memory CDR code");

    // Case 2: Mismatched old value -> failed store
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1000)); // wrong old value
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 777));  // new value
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos, SYMBOL_NIL);
    let unchanged_mem = bus.read_word(target_addr);
    assert_eq!(unchanged_mem.data(), 99, "Memory must not be modified on mismatch");
}

#[test]
fn test_tag_and_set_tag() {
    let (mut cpu, mut bus) = setup_test_environment();

    // 1. TAG: extracts tag from Fixnum (0o10 = 8)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234));
    let inst_tag = HalfwordInstruction::from_raw(((op::TAG as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_tag, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0o10);

    // 2. SET_TAG: replaces tag on TOS with new tag (e.g. List = 0o25)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x5000));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0o25));
    let inst_set_tag = HalfwordInstruction::from_raw(((op::SET_TAG as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_set_tag, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::List);
    assert_eq!(cpu.state.tos.data(), 0x5000);
}

#[test]
fn test_dereference_chains() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Setup multi-hop forwarding chain:
    // Addr 0x1000 -> OneQForward to 0x2000
    // Addr 0x2000 -> HeaderForward to 0x3000
    // Addr 0x3000 -> Fixnum(12345)
    bus.write_word(Address(0x1000), Word::new(CdrCode::Next, DataType::OneQForward, 0x2000));
    bus.write_word(Address(0x2000), Word::new(CdrCode::Next, DataType::HeaderForward, 0x3000));
    bus.write_word(Address(0x3000), Word::new(CdrCode::Next, DataType::Fixnum, 12345));

    // Pointer starting at 0x1000
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::OneQForward, 0x1000));
    let inst = HalfwordInstruction::from_raw(((op::DEREFERENCE as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 12345);

    // Test LogicVariable -> converts to OneQForward
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::LogicVariable, 0x4000));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::OneQForward);
    assert_eq!(cpu.state.tos.data(), 0x4000);
}

#[test]
fn test_merge_cdr_and_set_cdr() {
    let (mut cpu, mut bus) = setup_test_environment();

    // MERGE_CDR_NO_POP:
    let operand_addr = Address(0x0006_0000);
    bus.write_word(operand_addr, Word::new(CdrCode::Jump, DataType::Nil, 0));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));

    let sp_before = cpu.state.sp;
    // Operand mode FP/immediate or read memory
    let inst_merge = HalfwordInstruction::from_raw(((op::MERGE_CDR_NO_POP as u32) << 10) | (3 << 8) | 0);
    // Point immediate offset to operand_addr or use SP
    bus.write_word(Address(0), Word::new(CdrCode::Jump, DataType::Nil, 0));
    cpu.execute_instruction(inst_merge, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.sp, sp_before, "MERGE_CDR_NO_POP must not alter SP");
    assert_eq!(cpu.state.tos.cdr(), CdrCode::Jump);
    assert_eq!(cpu.state.tos.data(), 42);

    // SET_CDR_CODE_1: writes CdrCode::Illegal (1)
    let cell_addr = Address(0x0007_0000);
    bus.write_word(cell_addr, Word::new(CdrCode::Next, DataType::Fixnum, 100));
    let inst_cdr1 = HalfwordInstruction::from_raw(((op::SET_CDR_CODE_1 as u32) << 10) | (0 << 8) | 0); // FP offset 0
    cpu.state.fp = cell_addr;
    cpu.execute_instruction(inst_cdr1, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(cell_addr).cdr(), CdrCode::Illegal);

    // SET_CDR_CODE_2: writes CdrCode::Normal (2)
    let inst_cdr2 = HalfwordInstruction::from_raw(((op::SET_CDR_CODE_2 as u32) << 10) | (0 << 8) | 0);
    cpu.execute_instruction(inst_cdr2, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(cell_addr).cdr(), CdrCode::Normal);
}

// =========================================================================
// Group 3: Type Predicates and Loop Conditionals
// =========================================================================

#[test]
fn test_type_member_predicates() {
    let (mut cpu, mut bus) = setup_test_environment();

    // TYPE_MEMBER_0 (opcode 0o040, pop/overwrite variant):
    // slice nibble = ((raw >> 8) & 0xF). With opcode 0o40 and mode 2, slice is 2.
    // Shift is 2 * 4 = 8 bits. Fixnum has tag 0o10 (8), which is bit 0 of the shifted mask.
    // So byte mask 0x01 matches tag 8 (Fixnum).
    let raw_inst_match = ((op::TYPE_MEMBER_0 as u32) << 10) | (2 << 8) | 0x01;
    let inst_match = HalfwordInstruction::from_raw(raw_inst_match);

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.execute_instruction(inst_match, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_T, "TYPE_MEMBER should match Fixnum with mask bit 0");

    // Mask with bit 0 clear (0x02) should not match Fixnum
    let raw_inst_nomatch = ((op::TYPE_MEMBER_0 as u32) << 10) | (2 << 8) | 0x02;
    let inst_nomatch = HalfwordInstruction::from_raw(raw_inst_nomatch);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.execute_instruction(inst_nomatch, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_NIL, "TYPE_MEMBER should return NIL on non-matching mask");
}

#[test]
fn test_unsigned_lessp_semantics() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Unsigned comparison: 0x8000_0000 vs 0x0000_0001
    // Signed: -2147483648 < 1 is true.
    // Unsigned: 2147483648 < 1 is FALSE.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x8000_0000));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    let inst = HalfwordInstruction::from_raw(((op::UNSIGNED_LESSP as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_NIL, "0x8000_0000 is unsigned greater than 1");

    // 1 < 0x8000_0000 is true
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x8000_0000));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_T);
}

#[test]
fn test_loop_increment_and_decrement() {
    let (mut cpu, mut bus) = setup_test_environment();

    let start_pc = Pc::new(Address(0x100), Phase::Even);

    // LOOP_DECREMENT_TOS:
    // count = 2 -> decrements to 1. 1 > 0 -> branch taken.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    // Branch displacement = +4 halfwords
    let inst_dec = HalfwordInstruction::from_raw(((op::LOOP_DECREMENT_TOS as u32) << 10) | 4);
    cpu.execute_instruction(inst_dec, start_pc, &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 1);
    assert_eq!(cpu.state.pc, Pc::new(Address(0x102), Phase::Even), "Branch should be taken when decremented count > 0");

    // count = 1 -> decrements to 0. 0 > 0 is false -> fallthrough (PC not branched).
    cpu.state.pc = start_pc;
    cpu.execute_instruction(inst_dec, start_pc, &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0);
    assert_eq!(cpu.state.pc, start_pc, "Fallthrough leaves PC unchanged for step_instruction to advance");

    // LOOP_INCREMENT_TOS_LESS_THAN:
    // Limit is at SP-1 (10), idx is at TOS (8).
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10)); // Limit
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 8));  // Idx
    let inst_inc = HalfwordInstruction::from_raw(((op::LOOP_INCREMENT_TOS_LESS_THAN as u32) << 10) | 6);
    cpu.state.pc = start_pc;
    cpu.execute_instruction(inst_inc, start_pc, &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 9);
    assert_eq!(cpu.state.pc, Pc::new(Address(0x103), Phase::Even), "Branch should be taken when incremented idx <= limit");
}

// =========================================================================
// Group 4: List, Search, and Logic Variables
// =========================================================================

#[test]
fn test_member_and_assoc() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Construct list (10 20 30)
    // Addr 0x1000: Fixnum(10), CDR-NEXT -> Addr 0x1001: Fixnum(20), CDR-NEXT -> Addr 0x1002: Fixnum(30), CDR-NIL
    bus.write_word(Address(0x1000), Word::new(CdrCode::Next, DataType::Fixnum, 10));
    bus.write_word(Address(0x1001), Word::new(CdrCode::Next, DataType::Fixnum, 20));
    bus.write_word(Address(0x1002), Word::new(CdrCode::Illegal, DataType::Fixnum, 30));

    let list_ptr = Word::new(CdrCode::Next, DataType::List, 0x1000);

    // Search for 20 in list -> returns sublist starting at 0x1001
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20));
    cpu.push_stack(&mut bus, list_ptr);
    let inst_member = HalfwordInstruction::from_raw(((op::MEMBER as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_member, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::List);
    assert_eq!(cpu.state.tos.data(), 0x1001);

    // Search for 99 in list -> returns NIL
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 99));
    cpu.push_stack(&mut bus, list_ptr);
    cpu.execute_instruction(inst_member, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_NIL);

    // Construct alist ((1 . 100) (2 . 200))
    // Pair 1 at 0x2000: Fixnum(1), CDR-NORMAL -> 0x2001: Fixnum(100)
    // Pair 2 at 0x2002: Fixnum(2), CDR-NORMAL -> 0x2003: Fixnum(200)
    // Alist cells at 0x2010: List(0x2000), CDR-NEXT -> 0x2011: List(0x2002), CDR-NIL
    bus.write_word(Address(0x2000), Word::new(CdrCode::Normal, DataType::Fixnum, 1));
    bus.write_word(Address(0x2001), Word::new(CdrCode::Illegal, DataType::Fixnum, 100));
    bus.write_word(Address(0x2002), Word::new(CdrCode::Normal, DataType::Fixnum, 2));
    bus.write_word(Address(0x2003), Word::new(CdrCode::Illegal, DataType::Fixnum, 200));

    bus.write_word(Address(0x2010), Word::new(CdrCode::Next, DataType::List, 0x2000));
    bus.write_word(Address(0x2011), Word::new(CdrCode::Illegal, DataType::List, 0x2002));

    let alist_ptr = Word::new(CdrCode::Next, DataType::List, 0x2010);

    // ASSOC for key 2 -> returns Pair 2 at 0x2002
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    cpu.push_stack(&mut bus, alist_ptr);
    let inst_assoc = HalfwordInstruction::from_raw(((op::ASSOC as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_assoc, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::List);
    assert_eq!(cpu.state.tos.data(), 0x2002);
}

#[test]
fn test_rgetf_property_list() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Construct plist (:k1 111 :k2 222)
    // 0x3000: Fixnum(1), CDR-NEXT -> 0x3001: Fixnum(111), CDR-NEXT
    // 0x3002: Fixnum(2), CDR-NEXT -> 0x3003: Fixnum(222), CDR-NIL
    bus.write_word(Address(0x3000), Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(Address(0x3001), Word::new(CdrCode::Next, DataType::Fixnum, 111));
    bus.write_word(Address(0x3002), Word::new(CdrCode::Next, DataType::Fixnum, 2));
    bus.write_word(Address(0x3003), Word::new(CdrCode::Illegal, DataType::Fixnum, 222));

    let plist_ptr = Word::new(CdrCode::Next, DataType::List, 0x3000);

    // RGETF for key 2:
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    cpu.push_stack(&mut bus, plist_ptr);
    let inst = HalfwordInstruction::from_raw(((op::RGETF as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    // TOS should be tail plist, TOS-1 is value 222
    let _tail = cpu.pop_stack(&mut bus);
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 222);
}

#[test]
fn test_logic_variables_and_tail_test() {
    let (mut cpu, mut bus) = setup_test_environment();

    // PUSH_GLOBAL_LOGIC_VARIABLE: uses BAR2
    cpu.bar[2].base = Address(0x0004_0000);
    let inst_pg = HalfwordInstruction::from_raw((op::PUSH_GLOBAL_LOGIC_VARIABLE as u32) << 10);
    cpu.execute_instruction(inst_pg, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.bar[2].base, Address(0x0004_0001));
    assert_eq!(cpu.state.tos.tag(), DataType::OneQForward);
    assert_eq!(cpu.state.tos.data(), 0x0004_0000);

    // PUSH_LOCAL_LOGIC_VARIABLES (count = 3)
    let sp_before = cpu.state.sp;
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 3));
    let inst_pl = HalfwordInstruction::from_raw(((op::PUSH_LOCAL_LOGIC_VARIABLES as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_pl, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.sp, sp_before + 3);
    assert_eq!(cpu.state.tos.tag(), DataType::LogicVariable);

    // LOGIC_TAIL_TEST:
    // List -> returns NIL
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x1234));
    let inst_tail = HalfwordInstruction::from_raw(((op::LOGIC_TAIL_TEST as u32) << 10) | (2 << 8));
    cpu.execute_instruction(inst_tail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_NIL);

    // OneQForward -> returns Symbol T
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::OneQForward, 0x1234));
    cpu.execute_instruction(inst_tail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos, SYMBOL_T);
}

#[test]
fn test_unify_identical_and_mismatch() {
    let (mut cpu, mut bus) = setup_test_environment();

    // Identical terms unify trivially without error
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
    let inst = HalfwordInstruction::from_raw(((op::UNIFY as u32) << 10) | (2 << 8));
    let res = cpu.execute_instruction(inst, Pc::default(), &mut bus);
    assert!(res.is_ok());

    // Mismatched terms trigger unify-exception trap
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 99));
    let err = cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap_err();
    assert!(err.contains("unify-exception"));
}

// =========================================================================
// Group 8: Physical Word Bitfield Operations
// =========================================================================

#[test]
fn test_physical_word_bitfield_ops() {
    let (mut cpu, mut bus) = setup_test_environment();

    let target_addr = Address(0x0008_0000);
    // Initial memory word: CDR Normal (2), DataType Fixnum (0o10 = 8), data 0x1234_5678
    bus.write_word(target_addr, Word::new(CdrCode::Normal, DataType::Fixnum, 0x1234_5678));

    // 1. P_LDB: extract 8 bits at position 8 (bits 15:8 = 0x56)
    // Operand encoding: size-1 = 7 (bits 9:5), rotation = (32 - 8) & 0x1F = 24 (bits 4:0) -> (7 << 5) | 24
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    let inst_p_ldb = HalfwordInstruction::from_raw(((op::P_LDB as u32) << 10) | (7 << 5) | 24);
    cpu.execute_instruction(inst_p_ldb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x56);

    // 2. P_TAG_LDB: extract raw tag byte (CDR 2 << 6 | tag 8 = 0x88)
    // Extract lower 6 bits (the DTP tag): size-1 = 5, rotation = 0
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    let inst_p_tag_ldb = HalfwordInstruction::from_raw(((op::P_TAG_LDB as u32) << 10) | (5 << 5) | 0);
    cpu.execute_instruction(inst_p_tag_ldb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0o10);

    // 3. P_DPB: deposit 0xFF into byte at position 8 (bits 15:8)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFF));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    let inst_p_dpb = HalfwordInstruction::from_raw(((op::P_DPB as u32) << 10) | (7 << 5) | 8);
    cpu.execute_instruction(inst_p_dpb, Pc::default(), &mut bus).unwrap();
    let mem_after_dpb = bus.read_word(target_addr);
    assert_eq!(mem_after_dpb.data(), 0x1234_FF78);
    assert_eq!(mem_after_dpb.tag(), DataType::Fixnum);

    // 4. P_TAG_DPB: deposit DataType::List (0o25 = 21) into lower 6 bits of tag byte
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0o25));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Locative, target_addr.as_u32()));
    let inst_p_tag_dpb = HalfwordInstruction::from_raw(((op::P_TAG_DPB as u32) << 10) | (5 << 5) | 0);
    cpu.execute_instruction(inst_p_tag_dpb, Pc::default(), &mut bus).unwrap();
    let mem_after_tag_dpb = bus.read_word(target_addr);
    assert_eq!(mem_after_tag_dpb.tag(), DataType::List);
    assert_eq!(mem_after_tag_dpb.cdr(), CdrCode::Normal, "CDR code should be preserved when depositing into bits 5:0");
    assert_eq!(mem_after_tag_dpb.data(), 0x1234_FF78, "Payload should be unaffected by tag deposit");
}
