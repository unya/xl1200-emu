//! Milestone 1 Adversarial Empirical Challenge Test Suite
//!
//! Stress-tests:
//! 1. 1D Array boundary conditions (index == length, index < 0, leader_index == leader_length, negative leader index).
//! 2. 1D Array element types (Character, Fixnum, Boolean, Object).
//! 3. Bit-packed array element mutation isolation (1-bit, 2-bit, 4-bit, 8-bit, 16-bit without neighbour clobbering).
//! 4. Aloc1 rejection of subword packed arrays and non-object arrays.
//! 5. Setup1DArray type safety (rejecting non-array operands).
//! 6. ReturnMultiple value disposition matrix (Effect: 0 values; Value: 1 value or NIL; Multiple: N values + Fixnum N).
//! 7. Stack frame integrity and stack pointer balance across sequences of calls and returns.

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;

fn setup_test_env() -> (IvoryCpu, SystemBus) {
    let bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    (cpu, bus)
}

// =========================================================================
// 1. Boundary Conditions
// =========================================================================

#[test]
fn test_adversarial_aref1_boundary_conditions() {
    let (mut cpu, mut bus) = setup_test_env();

    let arr_addr = Address(0x10000);
    // Length = 5, leader = 0, packing = 0, elem_type = 3 (Object)
    let header_val = 5 | (0 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, header_val));
    for i in 0..5 {
        bus.write_word(arr_addr + 1 + i, Word::new(CdrCode::Next, DataType::Fixnum, 100 + i));
    }

    // Boundary 1: index == length (5)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aref_eq_len = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 5);
    let res = cpu.execute_instruction(aref_eq_len, Pc::default(), &mut bus);
    assert!(res.is_err(), "AREF_1 must reject index == length");

    // Boundary 2: index < 0 (passed as negative fixnum / 0xFFFF_FFFF)
    // Mode SP pop with -1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aref_neg = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (2 << 8) | 0);
    let res = cpu.execute_instruction(aref_neg, Pc::default(), &mut bus);
    assert!(res.is_err(), "AREF_1 must reject negative index (unsigned bounds check)");

    // Boundary 3: empty array (length == 0), index 0
    let empty_arr = Address(0x10100);
    let empty_header = 0 | (0 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(empty_arr, Word::new(CdrCode::Next, DataType::HeaderI, empty_header));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, empty_arr.as_u32()));
    let aref_zero = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 0);
    let res = cpu.execute_instruction(aref_zero, Pc::default(), &mut bus);
    assert!(res.is_err(), "AREF_1 on empty array (length 0) with index 0 must trap");
}

#[test]
fn test_adversarial_aset1_boundary_conditions() {
    let (mut cpu, mut bus) = setup_test_env();

    let arr_addr = Address(0x10200);
    let header_val = 5 | (0 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, header_val));

    // Boundary 1: index == length (5)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aset_eq_len = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 5);
    let res = cpu.execute_instruction(aset_eq_len, Pc::default(), &mut bus);
    assert!(res.is_err(), "ASET_1 must reject index == length");

    // Boundary 2: index < 0 (-1)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
    let aset_neg = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (2 << 8) | 0);
    let res = cpu.execute_instruction(aset_neg, Pc::default(), &mut bus);
    assert!(res.is_err(), "ASET_1 must reject negative index");
}

#[test]
fn test_adversarial_array_leader_boundary_conditions() {
    let (mut cpu, mut bus) = setup_test_env();

    let arr_addr = Address(0x10300);
    // leader_length = 3, array length = 10
    let header_val = 10 | (3 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, header_val));
    bus.write_word(arr_addr - 1, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    bus.write_word(arr_addr - 2, Word::new(CdrCode::Next, DataType::Fixnum, 20));
    bus.write_word(arr_addr - 3, Word::new(CdrCode::Next, DataType::Fixnum, 30));

    // Boundary 1: ARRAY_LEADER index == leader_length (3)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_leader_eq = HalfwordInstruction::from_raw(((op::ARRAY_LEADER as u32) << 10) | (3 << 8) | 3);
    let res = cpu.execute_instruction(inst_leader_eq, Pc::default(), &mut bus);
    assert!(res.is_err(), "ARRAY_LEADER must reject index == leader_length");

    // Boundary 2: STORE_ARRAY_LEADER index == leader_length (3)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 777));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_store_eq = HalfwordInstruction::from_raw(((op::STORE_ARRAY_LEADER as u32) << 10) | (3 << 8) | 3);
    let res = cpu.execute_instruction(inst_store_eq, Pc::default(), &mut bus);
    assert!(res.is_err(), "STORE_ARRAY_LEADER must reject index == leader_length");

    // Boundary 3: ALOC_LEADER index == leader_length (3)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_aloc_eq = HalfwordInstruction::from_raw(((op::ALOC_LEADER as u32) << 10) | (3 << 8) | 3);
    let res = cpu.execute_instruction(inst_aloc_eq, Pc::default(), &mut bus);
    assert!(res.is_err(), "ALOC_LEADER must reject index == leader_length");

    // Boundary 4: leader_length = 0, access index 0
    let no_leader_arr = Address(0x10400);
    let no_leader_hdr = 10 | (0 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(no_leader_arr, Word::new(CdrCode::Next, DataType::HeaderI, no_leader_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, no_leader_arr.as_u32()));
    let inst_no_leader = HalfwordInstruction::from_raw(((op::ARRAY_LEADER as u32) << 10) | (3 << 8) | 0);
    let res = cpu.execute_instruction(inst_no_leader, Pc::default(), &mut bus);
    assert!(res.is_err(), "ARRAY_LEADER on array with leader_length 0 must reject index 0");
}

// =========================================================================
// 2. Element Types: Character, Fixnum, Boolean, Object
// =========================================================================

#[test]
fn test_adversarial_element_types() {
    let (mut cpu, mut bus) = setup_test_env();

    // 1. Character array (elem_type = 1, packing = 2 (8-bit))
    let char_arr = Address(0x10500);
    let char_hdr = 4 | (2 << 27) | (1 << 30);
    bus.write_word(char_arr, Word::new(CdrCode::Next, DataType::HeaderI, char_hdr));
    bus.write_word(char_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0x41 | (0x42 << 8)));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, char_arr.as_u32()));
    let aref0 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aref0, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character, "Character array element must have Character tag");
    assert_eq!(cpu.state.tos.data(), 0x41);

    // 2. Fixnum array (elem_type = 0, packing = 1 (16-bit))
    let fix_arr = Address(0x10600);
    let fix_hdr = 2 | (1 << 27) | (0 << 30);
    bus.write_word(fix_arr, Word::new(CdrCode::Next, DataType::HeaderI, fix_hdr));
    bus.write_word(fix_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 1234 | (5678 << 16)));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, fix_arr.as_u32()));
    let aref_fix1 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(aref_fix1, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum, "Fixnum array element must have Fixnum tag");
    assert_eq!(cpu.state.tos.data(), 5678);

    // 3. Boolean array (elem_type = 2, packing = 5 (1-bit))
    let bool_arr = Address(0x10700);
    let bool_hdr = 32 | (5 << 27) | (2 << 30);
    bus.write_word(bool_arr, Word::new(CdrCode::Next, DataType::HeaderI, bool_hdr));
    bus.write_word(bool_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0b10)); // bit 0 = 0, bit 1 = 1

    // Index 0 -> false (NIL)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, bool_arr.as_u32()));
    cpu.execute_instruction(aref0, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Nil, "Bit 0 (0) must evaluate to NIL");

    // Index 1 -> true (Fixnum 1)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, bool_arr.as_u32()));
    let aref1 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(aref1, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum, "Bit 1 (1) must evaluate to true (Fixnum 1)");
    assert_eq!(cpu.state.tos.data(), 1);

    // 4. Object array (elem_type = 3, packing = 0)
    let obj_arr = Address(0x10800);
    let obj_hdr = 3 | (0 << 27) | (3 << 30);
    bus.write_word(obj_arr, Word::new(CdrCode::Next, DataType::HeaderI, obj_hdr));
    bus.write_word(obj_arr + 1, Word::new(CdrCode::Next, DataType::Symbol, 0xABCD));
    bus.write_word(obj_arr + 2, Word::new(CdrCode::Next, DataType::List, 0x1234));
    bus.write_word(obj_arr + 3, Word::new(CdrCode::Next, DataType::Locative, 0x5678));

    // Index 0 -> Symbol
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, obj_arr.as_u32()));
    cpu.execute_instruction(aref0, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0xABCD);

    // Index 1 -> List
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, obj_arr.as_u32()));
    cpu.execute_instruction(aref1, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::List);
    assert_eq!(cpu.state.tos.data(), 0x1234);
}

// =========================================================================
// 3. Bit-Packed Array Element Mutation Isolation
// =========================================================================

#[test]
fn test_adversarial_bit_packed_mutation_isolation() {
    let (mut cpu, mut bus) = setup_test_env();

    // 1. 1-bit booleans: packing = 5 (32 elements per word). Length = 64 (2 words)
    let b1_arr = Address(0x11000);
    let b1_hdr = 64 | (5 << 27) | (2 << 30);
    bus.write_word(b1_arr, Word::new(CdrCode::Next, DataType::HeaderI, b1_hdr));
    // Initialize with alternating bits: 0x5555_5555 (010101...) and 0xAAAA_AAAA (101010...)
    bus.write_word(b1_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0x5555_5555));
    bus.write_word(b1_arr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_AAAA));

    // Mutate bit 0 to 0 (it was 1). All other 31 bits in word 0 must remain unchanged.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, b1_arr.as_u32()));
    let aset_b0 = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aset_b0, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(b1_arr + 1).data(), 0x5555_5554, "Mutating bit 0 must preserve bits 1..31");
    assert_eq!(bus.read_word(b1_arr + 2).data(), 0xAAAA_AAAA, "Word 1 must be untouched");

    // Mutate bit 31 in word 0 to 1 (it was 0).
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, b1_arr.as_u32()));
    let aset_b31 = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 31);
    cpu.execute_instruction(aset_b31, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(b1_arr + 1).data(), 0xD555_5554, "Mutating bit 31 must preserve bits 0..30");

    // Mutate across word boundary: bit 32 (bit 0 of word 1) to 1 (it was 0 in 0xAAAA_AAAA)
    // SP-pop mode: stack order is new_val (1), array (b1_arr), index (32 on TOS)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, b1_arr.as_u32()));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 32));
    let aset_pop = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(aset_pop, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(b1_arr + 2).data(), 0xAAAA_AAAB, "Bit 32 (word 1 bit 0) mutation must preserve word 1 bits 1..31");
    assert_eq!(bus.read_word(b1_arr + 1).data(), 0xD555_5554, "Word 0 must be untouched by word 1 mutation");

    // 2. 4-bit nibbles: packing = 3 (8 nibbles per word)
    let n4_arr = Address(0x11100);
    let n4_hdr = 8 | (3 << 27) | (0 << 30);
    bus.write_word(n4_arr, Word::new(CdrCode::Next, DataType::HeaderI, n4_hdr));
    bus.write_word(n4_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0x8765_4321));

    // Mutate nibble 3 (which was 4) to 0xF. High bits of new_val should be masked off.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFF0F)); // high bits dirty
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, n4_arr.as_u32()));
    let aset_n3 = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(aset_n3, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(n4_arr + 1).data(), 0x8765_F321, "Mutating nibble 3 must preserve all other nibbles");

    // 3. 16-bit halfwords: packing = 1 (2 halfwords per word)
    let h16_arr = Address(0x11200);
    let h16_hdr = 2 | (1 << 27) | (0 << 30);
    bus.write_word(h16_arr, Word::new(CdrCode::Next, DataType::HeaderI, h16_hdr));
    bus.write_word(h16_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF));

    // Mutate low halfword (index 0) to 0x1234
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, h16_arr.as_u32()));
    let aset_h0 = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aset_h0, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(h16_arr + 1).data(), 0xDEAD_1234, "Mutating halfword 0 must preserve halfword 1");
}

#[test]
fn test_adversarial_aset1_boolean_truth_values() {
    let (mut cpu, mut bus) = setup_test_env();

    // 1-bit boolean array (packing = 5, elem_type = 2)
    let b_arr = Address(0x11300);
    let b_hdr = 32 | (5 << 27) | (2 << 30);
    bus.write_word(b_arr, Word::new(CdrCode::Next, DataType::HeaderI, b_hdr));
    bus.write_word(b_arr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // initially all false

    // Store non-nil symbol 'T' with address 0x2000 (even address, bit 0 is 0)
    let sym_t = Word::new(CdrCode::Next, DataType::Symbol, 0x2000);
    cpu.push_stack(&mut bus, sym_t);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, b_arr.as_u32()));
    let aset_b0 = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aset_b0, Pc::default(), &mut bus).unwrap();

    // Read back with AREF_1: must return true (Fixnum 1), NOT Nil!
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, b_arr.as_u32()));
    let aref_b0 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aref_b0, Pc::default(), &mut bus).unwrap();
    assert_ne!(cpu.state.tos.tag(), DataType::Nil, "Storing non-nil Symbol T must set boolean bit to true (not NIL)");
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 1, "AREF_1 must return 1 for true boolean element");
}

// =========================================================================
// 4. Aloc1 Rejection of Subword Packed Arrays and Non-Object Arrays
// =========================================================================

#[test]
fn test_adversarial_aloc1_rejection_rules() {
    let (mut cpu, mut bus) = setup_test_env();

    // 1. Packed 8-bit String (packing = 2) -> must reject
    let str_addr = Address(0x12000);
    let str_hdr = 10 | (2 << 27) | (1 << 30);
    bus.write_word(str_addr, Word::new(CdrCode::Next, DataType::HeaderI, str_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::String, str_addr.as_u32()));
    let aloc_inst = HalfwordInstruction::from_raw(((op::ALOC_1 as u32) << 10) | (3 << 8) | 2);
    let res = cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "ALOC_1 must reject 8-bit packed array");

    // 2. Packed 1-bit Boolean array (packing = 5) -> must reject
    let bool_addr = Address(0x12100);
    let bool_hdr = 32 | (5 << 27) | (2 << 30);
    bus.write_word(bool_addr, Word::new(CdrCode::Next, DataType::HeaderI, bool_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, bool_addr.as_u32()));
    let res = cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "ALOC_1 must reject 1-bit boolean array");

    // 3. Unpacked Fixnum array (packing = 0, elem_type = 0) -> must reject
    let fix_addr = Address(0x12200);
    let fix_hdr = 10 | (0 << 27) | (0 << 30);
    bus.write_word(fix_addr, Word::new(CdrCode::Next, DataType::HeaderI, fix_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, fix_addr.as_u32()));
    let res = cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "ALOC_1 must reject non-object array even if packing == 0");

    // 4. Object array (packing = 0, elem_type = 3) -> must succeed!
    let obj_addr = Address(0x12300);
    let obj_hdr = 10 | (0 << 27) | (3 << 30);
    bus.write_word(obj_addr, Word::new(CdrCode::Next, DataType::HeaderI, obj_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, obj_addr.as_u32()));
    let res = cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus);
    assert!(res.is_ok(), "ALOC_1 must succeed for object array");
    assert_eq!(cpu.state.tos.tag(), DataType::Locative);
    assert_eq!(cpu.state.tos.data(), (obj_addr + 1 + 2).as_u32());
}

// =========================================================================
// 5. Setup1DArray Type Validation Stress
// =========================================================================

#[test]
fn test_adversarial_setup_1d_array_type_safety() {
    let (mut cpu, mut bus) = setup_test_env();

    let setup_inst = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (2 << 8) | 0);

    // List is rejected
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x1000));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject List");

    // Fixnum must be rejected!
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject Fixnum operand");

    // Symbol must be rejected!
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Symbol, 0x2000));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject Symbol operand");

    // Character must be rejected!
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x41));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject Character operand");
}

// =========================================================================
// 6. ReturnMultiple Value Disposition Matrix
// =========================================================================

#[test]
fn test_adversarial_return_multiple_disposition_effect() {
    let (mut cpu, mut bus) = setup_test_env();
    let caller_pc = Pc::new(Address(0o777420000), Phase::Even);
    let callee_target = Address(0o777421000);

    for count in [0, 1, 3] {
        cpu.state.pc = caller_pc;
        let init_sp = cpu.state.sp;
        bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
        cpu.step(&mut bus).unwrap();

        let finish_eff = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (0 << 8) | 1);
        cpu.execute_instruction(finish_eff, cpu.state.pc, &mut bus).unwrap();

        for i in 0..count {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100 + i));
        }

        let ret_mult = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | count);
        cpu.execute_instruction(ret_mult, cpu.state.pc, &mut bus).unwrap();

        assert_eq!(
            cpu.state.sp, init_sp,
            "Effect disposition with count {} must leave SP unchanged (0 values on caller stack)",
            count
        );
    }
}

#[test]
fn test_adversarial_return_multiple_disposition_value_count0_and_count1() {
    let (mut cpu, mut bus) = setup_test_env();
    let caller_pc = Pc::new(Address(0o777420000), Phase::Even);
    let callee_target = Address(0o777421000);

    // Count 0 -> must push NIL
    {
        cpu.state.pc = caller_pc;
        let init_sp = cpu.state.sp;
        bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
        cpu.step(&mut bus).unwrap();

        let finish_val = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
        cpu.execute_instruction(finish_val, cpu.state.pc, &mut bus).unwrap();

        let ret_0 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 0);
        cpu.execute_instruction(ret_0, cpu.state.pc, &mut bus).unwrap();

        assert_eq!(cpu.state.sp, init_sp + 1);
        let top = cpu.pop_stack(&mut bus);
        assert_eq!(top.tag(), DataType::Nil, "Value disposition with count 0 must push NIL");
    }

    // Count 1 -> must push V0
    {
        cpu.state.pc = caller_pc;
        let init_sp = cpu.state.sp;
        bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
        cpu.step(&mut bus).unwrap();

        let finish_val = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
        cpu.execute_instruction(finish_val, cpu.state.pc, &mut bus).unwrap();

        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
        let ret_1 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 1);
        cpu.execute_instruction(ret_1, cpu.state.pc, &mut bus).unwrap();

        assert_eq!(cpu.state.sp, init_sp + 1);
        let top = cpu.pop_stack(&mut bus);
        assert_eq!(top.data(), 42);
    }
}

#[test]
fn test_adversarial_return_multiple_disposition_value_prune_multiple() {
    let (mut cpu, mut bus) = setup_test_env();
    let caller_pc = Pc::new(Address(0o777420000), Phase::Even);
    let callee_target = Address(0o777421000);

    // Count 3 -> MUST push ONLY V_0 (1 value, not 3!)
    cpu.state.pc = caller_pc;
    let init_sp = cpu.state.sp;
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    let finish_val = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_val, cpu.state.pc, &mut bus).unwrap();

    // Push V0, V1, V2
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10)); // V0
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20)); // V1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 30)); // V2

    let ret_3 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_3, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(
        cpu.state.sp,
        init_sp + 1,
        "Value disposition with count 3 MUST push exactly 1 value (V0), pruning remaining values to prevent stack leak"
    );
    let top = cpu.pop_stack(&mut bus);
    assert_eq!(top.data(), 10, "Value disposition must return first value V0");
}

#[test]
fn test_adversarial_return_multiple_disposition_multiple_pushes_count() {
    let (mut cpu, mut bus) = setup_test_env();
    let caller_pc = Pc::new(Address(0o777420000), Phase::Even);
    let callee_target = Address(0o777421000);

    // Multiple disposition (val_disp = 3) with count = 0 -> must push Fixnum 0 (SP = init + 1)
    {
        cpu.state.pc = caller_pc;
        let init_sp = cpu.state.sp;
        bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
        cpu.step(&mut bus).unwrap();

        let finish_mult = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (3 << 8) | 1);
        cpu.execute_instruction(finish_mult, cpu.state.pc, &mut bus).unwrap();

        let ret_0 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 0);
        cpu.execute_instruction(ret_0, cpu.state.pc, &mut bus).unwrap();

        assert_eq!(
            cpu.state.sp,
            init_sp + 1,
            "Multiple disposition with count 0 must push Fixnum 0 on caller stack (SP = init + 1)"
        );
        let top = cpu.pop_stack(&mut bus);
        assert_eq!(top.tag(), DataType::Fixnum);
        assert_eq!(top.data(), 0, "Top of stack must be Fixnum 0");
    }

    // Multiple disposition (val_disp = 3) with count = 3 -> must push V0, V1, V2 + Fixnum 3 (SP = init + 4)
    {
        cpu.state.pc = caller_pc;
        let init_sp = cpu.state.sp;
        bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
        cpu.step(&mut bus).unwrap();

        let finish_mult = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (3 << 8) | 1);
        cpu.execute_instruction(finish_mult, cpu.state.pc, &mut bus).unwrap();

        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 200));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 300));

        let ret_3 = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
        cpu.execute_instruction(ret_3, cpu.state.pc, &mut bus).unwrap();

        assert_eq!(
            cpu.state.sp,
            init_sp + 4,
            "Multiple disposition with count 3 must push V0, V1, V2 and Fixnum 3 (SP = init + 4)"
        );
        let n_val = cpu.pop_stack(&mut bus);
        assert_eq!(n_val.tag(), DataType::Fixnum);
        assert_eq!(n_val.data(), 3, "TOS must be Fixnum count (3)");
        let v2 = cpu.pop_stack(&mut bus);
        assert_eq!(v2.data(), 300);
        let v1 = cpu.pop_stack(&mut bus);
        assert_eq!(v1.data(), 200);
        let v0 = cpu.pop_stack(&mut bus);
        assert_eq!(v0.data(), 100);
    }
}

// =========================================================================
// 7. Stack Frame Integrity Across Nested Sequences of Calls & Returns
// =========================================================================

#[test]
fn test_adversarial_nested_calls_and_returns_stack_balance() {
    let (mut cpu, mut bus) = setup_test_env();

    let root_pc = Pc::new(Address(0o777410000), Phase::Even);
    let fn_a_addr = Address(0o777411000);
    let fn_b_addr = Address(0o777412000);

    cpu.state.pc = root_pc;
    let initial_sp = cpu.state.sp;
    let initial_fp = cpu.state.fp;
    let initial_control = cpu.state.control;

    // --- Root calls Function A (1 argument, Value disposition) ---
    bus.write_word_ram(root_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, fn_a_addr.as_u32()));
    cpu.step(&mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 99)); // arg to A
    let finish_a = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 2);
    cpu.execute_instruction(finish_a, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, fn_a_addr);
    let fp_a = cpu.state.fp;

    // --- Function A calls Function B (2 arguments, Value disposition) ---
    bus.write_word_ram(fn_a_addr, Word::new(CdrCode::Next, DataType::CallCompiledEven, fn_b_addr.as_u32()));
    cpu.step(&mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 11)); // arg 1 to B
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 22)); // arg 2 to B
    let finish_b = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 3);
    cpu.execute_instruction(finish_b, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, fn_b_addr);

    // --- Function B returns single value 33 via RETURN_SINGLE ---
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 33));
    let ret_single = HalfwordInstruction::from_raw((op::RETURN_SINGLE as u32) << 10);
    cpu.execute_instruction(ret_single, cpu.state.pc, &mut bus).unwrap();

    // Control returns to Function A:
    assert_eq!(cpu.state.fp, fp_a, "FP must restore to Function A's frame");
    // Function A sees the return value 33
    let b_result = cpu.pop_stack(&mut bus);
    assert_eq!(b_result.data(), 33);

    // --- Function A returns result to Root via RETURN_SINGLE ---
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 55));
    cpu.execute_instruction(ret_single, cpu.state.pc, &mut bus).unwrap();

    // Control returns to Root:
    assert_eq!(cpu.state.fp, initial_fp, "FP must restore to root frame");
    assert_eq!(cpu.state.control, initial_control, "Control register must restore to root value");
    assert_eq!(cpu.state.sp, initial_sp + 1, "Root stack must receive exactly 1 return value");
    let final_val = cpu.pop_stack(&mut bus);
    assert_eq!(final_val.data(), 55);
    assert_eq!(cpu.state.sp, initial_sp, "Stack must be perfectly balanced after popping return value");
}
