//! Milestone 1: Extended Ivory Macroinstruction Set Verification Suite
//!
//! Verifies all 19 macroinstructions defined in Milestone 1:
//! - Byte Field Operations: LDB (0o170), DPB (0o370), CHAR_LDB (0o171), CHAR_DPB (0o371)
//! - 1D Array Operations: AREF_1 (0o312), ASET_1 (0o310), ALOC_1 (0o313),
//!   SETUP_1D_ARRAY (0o003), ARRAY_LEADER (0o316), STORE_ARRAY_LEADER (0o314), ALOC_LEADER (0o317)
//! - Calling & Return: RETURN_MULTIPLE (0o104), FINISH_CALL_N (0o134), FINISH_CALL_N_APPLY (0o135)
//! - Specialized Arithmetic: FLOOR (0o205), CEILING (0o204), TRUNCATE (0o206),
//!   ROUND (0o207), RATIONAL_QUOTIENT (0o211)

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{mnemonic, op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;

#[test]
fn test_opcode_constants_and_mnemonics() {
    let expected_ops: [(u8, &str); 19] = [
        (op::LDB, "Ldb"),
        (op::DPB, "Dpb"),
        (op::CHAR_LDB, "CharLdb"),
        (op::CHAR_DPB, "CharDpb"),
        (op::AREF_1, "Aref1"),
        (op::ASET_1, "Aset1"),
        (op::ALOC_1, "Aloc1"),
        (op::SETUP_1D_ARRAY, "Setup1DArray"),
        (op::ARRAY_LEADER, "ArrayLeader"),
        (op::STORE_ARRAY_LEADER, "StoreArrayLeader"),
        (op::ALOC_LEADER, "AlocLeader"),
        (op::RETURN_MULTIPLE, "ReturnMultiple"),
        (op::FINISH_CALL_N, "FinishCallN"),
        (op::FINISH_CALL_N_APPLY, "FinishCallNApply"),
        (op::FLOOR, "Floor"),
        (op::CEILING, "Ceiling"),
        (op::TRUNCATE, "Truncate"),
        (op::ROUND, "Round"),
        (op::RATIONAL_QUOTIENT, "RationalQuotient"),
    ];

    for (code, name) in expected_ops {
        assert_eq!(mnemonic(code), name, "Mnemonic mismatch for opcode 0o{:o}", code);
    }
}

// =========================================================================
// 1. Byte Field Operations
// =========================================================================

#[test]
fn test_ldb_basic_and_boundaries() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Extract 8-bit byte at position 8: rot = (32 - 8) & 0x1F = 24, size-1 = 7
    // Input: 0x1234_5678 -> byte at [15:8] is 0x56
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    let inst_ldb = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (7 << 5) | 24);
    cpu.execute_instruction(inst_ldb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x56);

    // 2. Full 32-bit field extraction: rot = 0, size-1 = 31
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF));
    let inst_ldb32 = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (31 << 5) | 0);
    cpu.execute_instruction(inst_ldb32, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xDEAD_BEEF);

    // 3. Circular wrapping rotation: rot = 4, size-1 = 15 (size = 16)
    // 0x1234_5678 rotated left by 4 = 0x2345_6781; low 16 bits = 0x6781
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    let inst_ldb_wrap = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (15 << 5) | 4);
    cpu.execute_instruction(inst_ldb_wrap, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x6781);

    // 4. Non-Fixnum operand error check
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x1000));
    let res = cpu.execute_instruction(inst_ldb, Pc::default(), &mut bus);
    assert!(res.is_err(), "LDB must reject non-Fixnum operand");
}

#[test]
fn test_dpb_basic_and_boundaries() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Deposit 8-bit byte at position 8: pos = 8, size-1 = 7
    // newbyte = 0xAA, integer = 0x1234_0078 -> 0x1234_AA78
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAA));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_0078));
    let inst_dpb = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (7 << 5) | 8);
    cpu.execute_instruction(inst_dpb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x1234_AA78);

    // 2. High bits of new_value masked off: new_val = 0xFFFFFFAA, size = 8
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFAA));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x0000_0000));
    cpu.execute_instruction(inst_dpb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x0000_AA00);

    // 3. Target not Fixnum error
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x42));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x2000));
    let res = cpu.execute_instruction(inst_dpb, Pc::default(), &mut bus);
    assert!(res.is_err(), "DPB must reject non-Fixnum target");
}

#[test]
fn test_char_ldb_and_char_dpb() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // CHAR_LDB extracts subfield from Character:
    // Character: code 0x41 ('A'), font 2 (bits [15:8] = 2) -> 0x0241
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x0241));
    // Extract code: rot = (32 - 0) & 0x1F = 0, size-1 = 7
    let inst_char_ldb = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 0);
    cpu.execute_instruction(inst_char_ldb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum, "CHAR_LDB must return Fixnum");
    assert_eq!(cpu.state.tos.data(), 0x41);

    // CHAR_DPB deposits into Character word and returns Character:
    // newbyte = 0x5A ('Z'), target = Character 0x0241 -> 0x025A
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x5A));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x0241));
    let inst_char_dpb = HalfwordInstruction::from_raw(((op::CHAR_DPB as u32) << 10) | (7 << 5) | 0);
    cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character, "CHAR_DPB must produce Character");
    assert_eq!(cpu.state.tos.data(), 0x025A);

    // CHAR_DPB error if newbyte is not Fixnum
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x5A));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x0241));
    let res = cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus);
    assert!(res.is_err(), "CHAR_DPB must reject non-Fixnum newbyte");
}

// =========================================================================
// 2. 1D Array Operations
// =========================================================================

#[test]
fn test_aref1_unpacked_and_packed() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Unpacked Array (packing = 0, length = 5, element_type = Object (3))
    // Header bits: length = 5, leader_length = 0, packing = 0, element_type = 3
    let arr_addr = Address(0x3000);
    let header_val = 5 | (0 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, header_val));
    for i in 0..5 {
        bus.write_word(arr_addr + 1 + i, Word::new(CdrCode::Next, DataType::Fixnum, 1000 + i));
    }

    // AREF_1 with index = 2
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aref_inst = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 2); // immediate 2
    cpu.execute_instruction(aref_inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 1002);
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);

    // Bounds check: index = 5 >= length 5
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aref_oob = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 5);
    let res = cpu.execute_instruction(aref_oob, Pc::default(), &mut bus);
    assert!(res.is_err(), "AREF_1 must trap out-of-bounds index");

    // 2. Packed 8-bit String (packing = 2, length = 8, element_type = 1 (Character))
    // Header bits: length = 8, leader_len = 0, packing = 2, elem_type = 1
    let str_addr = Address(0x3100);
    let str_header = 8 | (2 << 27) | (1 << 30);
    bus.write_word(str_addr, Word::new(CdrCode::Next, DataType::HeaderI, str_header));
    // Word 0 holds characters 0, 1, 2, 3: 'A' (0x41), 'B' (0x42), 'C' (0x43), 'D' (0x44)
    // Little-endian subword packing: byte 0 at [7:0], byte 1 at [15:8], byte 2 at [23:16], byte 3 at [31:24]
    let word0 = 0x41 | (0x42 << 8) | (0x43 << 16) | (0x44 << 24);
    bus.write_word(str_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, word0));

    // Read index 2 -> should be 'C' (0x43) with Character tag
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::String, str_addr.as_u32()));
    let aref_str2 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 2);
    cpu.execute_instruction(aref_str2, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character);
    assert_eq!(cpu.state.tos.data(), 0x43);

    // Read index 3 -> should be 'D' (0x44)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::String, str_addr.as_u32()));
    let aref_str3 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(aref_str3, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character);
    assert_eq!(cpu.state.tos.data(), 0x44);

    // 3. Packed 1-bit Booleans (packing = 5, length = 32, element_type = 2 (Boolean))
    let bool_addr = Address(0x3200);
    let bool_header = 32 | (5 << 27) | (2 << 30);
    bus.write_word(bool_addr, Word::new(CdrCode::Next, DataType::HeaderI, bool_header));
    // Set bit 0 = 1 (T), bit 1 = 0 (NIL)
    bus.write_word(bool_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0b01));

    // Read index 0 -> true (Fixnum 1)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, bool_addr.as_u32()));
    let aref_b0 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(aref_b0, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 1);

    // Read index 1 -> NIL (Nil 0)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, bool_addr.as_u32()));
    let aref_b1 = HalfwordInstruction::from_raw(((op::AREF_1 as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(aref_b1, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Nil);
    assert_eq!(cpu.state.tos.data(), 0);
}

#[test]
fn test_aset1_unpacked_and_packed() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Unpacked Array write
    let arr_addr = Address(0x4000);
    let header_val = 10 | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, header_val));
    for i in 0..10 {
        bus.write_word(arr_addr + 1 + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }

    // ASET_1: push new_val (999), push array, operand = index (4)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aset_inst = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 4);
    cpu.execute_instruction(aset_inst, Pc::default(), &mut bus).unwrap();

    // Verify element 4 was modified in memory
    assert_eq!(bus.read_word(arr_addr + 1 + 4).data(), 999);

    // 2. Packed 8-bit String mutation
    let str_addr = Address(0x4100);
    let str_header = 4 | (2 << 27) | (1 << 30);
    bus.write_word(str_addr, Word::new(CdrCode::Next, DataType::HeaderI, str_header));
    // Initial string "ABCD": 0x44434241
    let init_word = 0x41 | (0x42 << 8) | (0x43 << 16) | (0x44 << 24);
    bus.write_word(str_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, init_word));

    // Mutate byte at index 1 to 'X' (0x58)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x58));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::String, str_addr.as_u32()));
    let aset_str = HalfwordInstruction::from_raw(((op::ASET_1 as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(aset_str, Pc::default(), &mut bus).unwrap();

    let updated_word = bus.read_word(str_addr + 1).data();
    assert_eq!((updated_word >> 8) & 0xFF, 0x58, "Byte 1 must be 'X'");
    assert_eq!(updated_word & 0xFF, 0x41, "Byte 0 ('A') must be preserved");
    assert_eq!((updated_word >> 16) & 0xFF, 0x43, "Byte 2 ('C') must be preserved");
    assert_eq!((updated_word >> 24) & 0xFF, 0x44, "Byte 3 ('D') must be preserved");
}

#[test]
fn test_aloc1_object_vs_packed() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Object array (packing = 0, elem_type = 3) -> valid locative
    let arr_addr = Address(0x5000);
    let hdr_val = 10 | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, hdr_val));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let aloc_inst = HalfwordInstruction::from_raw(((op::ALOC_1 as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Locative);
    assert_eq!(cpu.state.tos.data(), (arr_addr + 1 + 3).as_u32());

    // Packed array (packing = 2) -> ALOC_1 must trap
    let pack_addr = Address(0x5100);
    let pack_hdr = 10 | (2 << 27) | (1 << 30);
    bus.write_word(pack_addr, Word::new(CdrCode::Next, DataType::HeaderI, pack_hdr));

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, pack_addr.as_u32()));
    let res = cpu.execute_instruction(aloc_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "ALOC_1 must reject packed subword array");
}

#[test]
fn test_setup_1d_array_contract() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let arr_addr = Address(0x6000);
    let hdr_val = 42 | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, hdr_val));

    // Pop mode: operand pops array from stack
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let setup_inst = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(setup_inst, Pc::default(), &mut bus).unwrap();

    // Verify 4-value frame:
    // TOS: Length = 42
    let w_len = cpu.pop_stack(&mut bus);
    assert_eq!(w_len.data(), 42);
    assert_eq!(w_len.tag(), DataType::Fixnum);

    // Next: Storage Locative = arr_addr + 1
    let w_loc = cpu.pop_stack(&mut bus);
    assert_eq!(w_loc.data(), (arr_addr + 1).as_u32());
    assert_eq!(w_loc.tag(), DataType::Locative);

    // Next: Control / Header Word
    let w_hdr = cpu.pop_stack(&mut bus);
    assert_eq!(w_hdr.data(), hdr_val);

    // Next: Array pointer
    let w_arr = cpu.pop_stack(&mut bus);
    assert_eq!(w_arr.data(), arr_addr.as_u32());
    assert_eq!(w_arr.tag(), DataType::Array);

    // Non-array object (e.g. List, Fixnum, Symbol) traps error
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, arr_addr.as_u32()));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject List operand");

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject Fixnum operand");

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Symbol, 0x5000));
    let res = cpu.execute_instruction(setup_inst, Pc::default(), &mut bus);
    assert!(res.is_err(), "SETUP_1D_ARRAY must reject Symbol operand");
}

#[test]
fn test_array_leader_read_store_aloc() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let arr_addr = Address(0x7000);
    // Leader length = 3 (bits [22:15] = 3), total elements = 10
    let hdr_val = 10 | (3 << 15) | (0 << 27) | (3 << 30);
    bus.write_word(arr_addr, Word::new(CdrCode::Next, DataType::HeaderI, hdr_val));

    // Slots preceding header:
    // slot 0 at arr_addr - 1
    // slot 1 at arr_addr - 2
    // slot 2 at arr_addr - 3
    bus.write_word(arr_addr - 1, Word::new(CdrCode::Next, DataType::Fixnum, 111));
    bus.write_word(arr_addr - 2, Word::new(CdrCode::Next, DataType::Fixnum, 222));
    bus.write_word(arr_addr - 3, Word::new(CdrCode::Next, DataType::Fixnum, 333));

    // ARRAY_LEADER index 0 -> 111
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_leader0 = HalfwordInstruction::from_raw(((op::ARRAY_LEADER as u32) << 10) | (3 << 8) | 0);
    cpu.execute_instruction(inst_leader0, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 111);

    // ARRAY_LEADER index 1 -> 222
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_leader1 = HalfwordInstruction::from_raw(((op::ARRAY_LEADER as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(inst_leader1, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 222);

    // STORE_ARRAY_LEADER index 1 with 888
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 888));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_store = HalfwordInstruction::from_raw(((op::STORE_ARRAY_LEADER as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(inst_store, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(arr_addr - 2).data(), 888);

    // ALOC_LEADER index 2 -> Locative to arr_addr - 3
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_aloc_leader = HalfwordInstruction::from_raw(((op::ALOC_LEADER as u32) << 10) | (3 << 8) | 2);
    cpu.execute_instruction(inst_aloc_leader, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Locative);
    assert_eq!(cpu.state.tos.data(), (arr_addr - 3).as_u32());

    // Out-of-bounds leader index (3 >= 3) traps error
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, arr_addr.as_u32()));
    let inst_leader_oob = HalfwordInstruction::from_raw(((op::ARRAY_LEADER as u32) << 10) | (3 << 8) | 3);
    let res = cpu.execute_instruction(inst_leader_oob, Pc::default(), &mut bus);
    assert!(res.is_err(), "ARRAY_LEADER must trap on out-of-bounds leader index");
}

// =========================================================================
// 3. Calling & Return Operations
// =========================================================================

#[test]
fn test_return_multiple_disposition_matrix() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let caller_pc = Pc::new(Address(0o777420000), Phase::Even);
    let initial_sp = cpu.state.sp;

    // Case 1: Multiple disposition (val_disp = 3), returning 3 values
    cpu.state.pc = caller_pc;
    let call_target = Address(0o777421000);
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, call_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    let finish_mult = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (3 << 8) | 1);
    cpu.execute_instruction(finish_mult, cpu.state.pc, &mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 20));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 30));

    let ret_mult = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_mult, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 4);
    let count_val = cpu.pop_stack(&mut bus);
    assert_eq!(count_val.tag(), DataType::Fixnum);
    assert_eq!(count_val.data(), 3);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 30);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 20);
    assert_eq!(cpu.pop_stack(&mut bus).data(), 10);

    // Case 2: Value disposition (val_disp = 1), returning 0 values -> pushes NIL
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, call_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    let finish_val = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_val, cpu.state.pc, &mut bus).unwrap();

    let ret_zero = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 0);
    cpu.execute_instruction(ret_zero, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 1);
    let ret_word = cpu.pop_stack(&mut bus);
    assert_eq!(ret_word.tag(), DataType::Nil, "RETURN_MULTIPLE(0) with val_disp=1 must push NIL");

    // Case 2b: Value disposition (val_disp = 1), returning 3 values -> pushes only V0 (100)
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, call_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    let finish_val2 = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 1);
    cpu.execute_instruction(finish_val2, cpu.state.pc, &mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 200));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 300));

    let ret_three = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_three, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp + 1);
    let ret_word2 = cpu.pop_stack(&mut bus);
    assert_eq!(ret_word2.data(), 100, "RETURN_MULTIPLE(3) with val_disp=1 must push only V0");

    // Case 3: Effect disposition (val_disp = 0), returning 3 values -> discards all
    cpu.state.pc = caller_pc;
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, call_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    let finish_eff = HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (0 << 8) | 1);
    cpu.execute_instruction(finish_eff, cpu.state.pc, &mut bus).unwrap();

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 3));

    let ret_eff = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
    cpu.execute_instruction(ret_eff, cpu.state.pc, &mut bus).unwrap();

    assert_eq!(cpu.state.sp, initial_sp, "RETURN_MULTIPLE with val_disp=0 must discard all return values");
}

#[test]
fn test_finish_call_n_and_apply() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let caller_pc = Pc::new(Address(0o777425000), Phase::Even);
    cpu.state.pc = caller_pc;
    let callee_target = Address(0o777426000);
    bus.write_word_ram(caller_pc.address, Word::new(CdrCode::Next, DataType::CallCompiledEven, callee_target.as_u32()));
    cpu.step(&mut bus).unwrap();

    // Push 2 arguments to callee frame
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 200));

    // FINISH_CALL_N_APPLY with 2 arguments: opcode 0o135, disposition = 1, n-args-+1 = 3
    let finish_apply = HalfwordInstruction::from_raw(((op::FINISH_CALL_N_APPLY as u32) << 10) | (1 << 8) | 3);
    cpu.execute_instruction(finish_apply, cpu.state.pc, &mut bus).unwrap();

    // Verify PC entered callee
    assert_eq!(cpu.state.pc.address, callee_target);
    // Verify ControlApply bit (bit 17) is set
    assert_ne!(cpu.state.control & (1 << 17), 0, "ControlApply bit 17 must be set for FINISH_CALL_N_APPLY");
    // Verify LP equals SP under Apply
    assert_eq!(cpu.state.lp, cpu.state.sp, "LP must equal SP under Apply mode");
}

// =========================================================================
// 4. Specialized Arithmetic
// =========================================================================

#[test]
fn test_arithmetic_truncate_floor_ceiling_round() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. TRUNCATE: 7 / 3 -> q = 2, r = 1
    // Dividend = 7 on stack, Divisor = 3 (immediate operand)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    let inst_trunc = HalfwordInstruction::from_raw(((op::TRUNCATE as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(inst_trunc, Pc::default(), &mut bus).unwrap();
    // TOS is remainder (1), stack below TOS is quotient (2)
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data(), 1, "Truncate(7, 3) remainder must be 1");
    assert_eq!(q.data(), 2, "Truncate(7, 3) quotient must be 2");

    // TRUNCATE: -7 / 3 -> q = -2, r = -1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-7i32) as u32));
    cpu.execute_instruction(inst_trunc, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, -1);
    assert_eq!(q.data() as i32, -2);

    // 2. FLOOR: -7 / 3 -> q = -3, r = +2 (sign(r) == sign(divisor))
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-7i32) as u32));
    let inst_floor = HalfwordInstruction::from_raw(((op::FLOOR as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(inst_floor, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, 2, "Floor(-7, 3) remainder must be +2");
    assert_eq!(q.data() as i32, -3, "Floor(-7, 3) quotient must be -3");

    // 3. CEILING: 7 / 3 -> q = 3, r = -2 (sign(r) == -sign(divisor))
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    let inst_ceil = HalfwordInstruction::from_raw(((op::CEILING as u32) << 10) | (3 << 8) | 3);
    cpu.execute_instruction(inst_ceil, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, -2, "Ceiling(7, 3) remainder must be -2");
    assert_eq!(q.data() as i32, 3, "Ceiling(7, 3) quotient must be 3");

    // 4. ROUND: ties round to nearest even integer
    // 5 / 2 = 2.5 -> nearest even is 2, remainder = 1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 5));
    let inst_round2 = HalfwordInstruction::from_raw(((op::ROUND as u32) << 10) | (3 << 8) | 2);
    cpu.execute_instruction(inst_round2, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, 1);
    assert_eq!(q.data() as i32, 2, "Round(5, 2) must tie-break to even 2");

    // 7 / 2 = 3.5 -> nearest even is 4, remainder = -1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    cpu.execute_instruction(inst_round2, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, -1);
    assert_eq!(q.data() as i32, 4, "Round(7, 2) must tie-break to even 4");

    // -5 / 2 = -2.5 -> nearest even is -2, remainder = -1
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-5i32) as u32));
    cpu.execute_instruction(inst_round2, Pc::default(), &mut bus).unwrap();
    let r = cpu.pop_stack(&mut bus);
    let q = cpu.pop_stack(&mut bus);
    assert_eq!(r.data() as i32, -1);
    assert_eq!(q.data() as i32, -2, "Round(-5, 2) must tie-break to even -2");
}

#[test]
fn test_arithmetic_rational_quotient() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Exact division: 6 / 2 -> q = 3 (single value pushed)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 6));
    let inst_rq2 = HalfwordInstruction::from_raw(((op::RATIONAL_QUOTIENT as u32) << 10) | (3 << 8) | 2);
    cpu.execute_instruction(inst_rq2, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 3);
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);

    // Inexact division: 7 / 3 -> must trap (RatioTrap)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    let inst_rq3 = HalfwordInstruction::from_raw(((op::RATIONAL_QUOTIENT as u32) << 10) | (3 << 8) | 3);
    let res = cpu.execute_instruction(inst_rq3, Pc::default(), &mut bus);
    assert!(res.is_err(), "RATIONAL_QUOTIENT must trap on inexact division (RatioTrap)");
}

#[test]
fn test_arithmetic_division_by_zero_and_overflow() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Divide by zero traps error
    let div_ops = [op::TRUNCATE, op::FLOOR, op::CEILING, op::ROUND, op::RATIONAL_QUOTIENT];
    for opcode in div_ops {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 10));
        let inst_zero = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (3 << 8) | 0);
        let res = cpu.execute_instruction(inst_zero, Pc::default(), &mut bus);
        assert!(res.is_err(), "Opcode 0o{:o} must trap divide by zero", opcode);
    }

    // Overflow: i32::MIN / -1 traps error
    // divisor = -1 (represented in operand mode SP pop)
    for opcode in [op::TRUNCATE, op::FLOOR, op::CEILING, op::ROUND, op::RATIONAL_QUOTIENT] {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
        let inst_pop = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
        let res = cpu.execute_instruction(inst_pop, Pc::default(), &mut bus);
        assert!(res.is_err(), "Opcode 0o{:o} must trap on i32::MIN / -1 overflow", opcode);
    }
}
