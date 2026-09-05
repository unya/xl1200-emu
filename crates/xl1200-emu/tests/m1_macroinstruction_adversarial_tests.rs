//! Milestone 1 Adversarial & Empirical Challenge Test Suite
//!
//! Stress tests the Milestone 1 macroinstruction implementation:
//! - Byte Field Operations: LDB, DPB, CHAR_LDB, CHAR_DPB
//! - Specialized Arithmetic: FLOOR, CEILING, TRUNCATE, ROUND, RATIONAL_QUOTIENT
//!
//! Focus areas:
//! - Extreme bitfield sizes (size = 32, position = 0, circular rotation past 32)
//! - Masking of upper bits in DPB when new_value exceeds size
//! - Division by zero traps
//! - Two's complement integer overflow (i32::MIN / -1)
//! - Exact division vs inexact RatioTrap in RATIONAL_QUOTIENT
//! - Negative numbers in FLOOR, CEILING, TRUNCATE, ROUND
//! - Halfway rounding ties (2.5 -> 2, 3.5 -> 4, -2.5 -> -2, -3.5 -> -4)

#![allow(clippy::identity_op)]

use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;

/// Helper: execute a 2-argument arithmetic division instruction using SP-pop for divisor.
/// Pushes dividend, pushes divisor, executes inst with SP pop mode, returns (quotient, remainder).
fn exec_div_two_val(cpu: &mut IvoryCpu, bus: &mut SystemBus, opcode: u8, a: i32, b: i32) -> Result<(i32, i32), String> {
    cpu.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, a as u32));
    cpu.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, b as u32));
    // AddressingMode::SP (mode 2) with offset 0 pops divisor
    let inst = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(inst, Pc::default(), bus)?;
    // TOS is remainder, SP[-1] is quotient
    let r = cpu.pop_stack(bus);
    let q = cpu.pop_stack(bus);
    assert_eq!(r.tag(), DataType::Fixnum, "Remainder must be Fixnum");
    assert_eq!(q.tag(), DataType::Fixnum, "Quotient must be Fixnum");
    Ok((q.data() as i32, r.data() as i32))
}

/// Helper: execute RationalQuotient with SP-pop for divisor.
fn exec_rational_quotient(cpu: &mut IvoryCpu, bus: &mut SystemBus, a: i32, b: i32) -> Result<i32, String> {
    cpu.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, a as u32));
    cpu.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, b as u32));
    let inst = HalfwordInstruction::from_raw(((op::RATIONAL_QUOTIENT as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(inst, Pc::default(), bus)?;
    let q = cpu.pop_stack(bus);
    assert_eq!(q.tag(), DataType::Fixnum, "RationalQuotient must return Fixnum");
    Ok(q.data() as i32)
}

// =========================================================================
// 1. Byte Field Operations: Extreme Sizes, Circular Rotation, Upper Bit Masking
// =========================================================================

#[test]
fn test_adv_ldb_extreme_sizes_and_rotations() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Full 32-bit field extraction: rot = 0, size = 32 (size - 1 = 31)
    let patterns: [u32; 7] = [
        0x0000_0000,
        0xFFFF_FFFF,
        0x8000_0000,
        0x7FFF_FFFF,
        0x1234_5678,
        0xAAAA_AAAA,
        0x5555_5555,
    ];
    let inst_ldb32 = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (31 << 5) | 0);
    for pat in patterns {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, pat));
        cpu.execute_instruction(inst_ldb32, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
        assert_eq!(cpu.state.tos.data(), pat, "Full 32-bit Ldb must preserve 0x{:08X}", pat);
    }

    // 2. Full 32-bit field with rotation: rot = 8, size = 32
    // 0x1234_5678 rotated left by 8 is 0x3456_7812
    let inst_ldb32_rot8 = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (31 << 5) | 8);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    cpu.execute_instruction(inst_ldb32_rot8, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x3456_7812);

    // 3. 1-bit fields at boundaries:
    // LSB: position = 0, size = 1 -> rot = 0, size-1 = 0
    let inst_ldb_lsb = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (0 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_AAA1));
    cpu.execute_instruction(inst_ldb_lsb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 1, "LSB of odd number must be 1");

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_AAA0));
    cpu.execute_instruction(inst_ldb_lsb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0, "LSB of even number must be 0");

    // MSB: position = 31, size = 1 -> rot = (32 - 31) & 0x1F = 1, size-1 = 0
    let inst_ldb_msb = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (0 << 5) | 1);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x8000_0000));
    cpu.execute_instruction(inst_ldb_msb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 1, "MSB of 0x8000_0000 must be 1");

    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x7FFF_FFFF));
    cpu.execute_instruction(inst_ldb_msb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0, "MSB of 0x7FFF_FFFF must be 0");

    // 4. Circular wrapping rotation past bit 32:
    // Field starts at position = 28, size = 8:
    // Bits [31:28] (high nibble) and bits [3:0] (low nibble) wrap into 8-bit byte.
    // rot = (32 - 28) & 0x1F = 4. size-1 = 7.
    let inst_ldb_wrap = HalfwordInstruction::from_raw(((op::LDB as u32) << 10) | (7 << 5) | 4);
    // Input: 0xF000_000E. Left rotate by 4 => 0x0000_0EF0. Low 8 bits => 0xEF.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xF000_000E));
    cpu.execute_instruction(inst_ldb_wrap, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xEF, "Wrapped circular byte must be 0xEF");

    // 5. Non-Fixnum operand rejection:
    let bad_tags = [
        DataType::List,
        DataType::Nil,
        DataType::Symbol,
        DataType::Locative,
        DataType::Character,
    ];
    for tag in bad_tags {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x1000));
        let res = cpu.execute_instruction(inst_ldb32, Pc::default(), &mut bus);
        assert!(res.is_err(), "LDB must reject tag {:?}", tag);
    }
}

#[test]
fn test_adv_dpb_masking_and_extreme_sizes() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Extreme size: size = 32, position = 0 (size-1 = 31, pos = 0)
    // Completely replaces target word with new_value
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF)); // new_value
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_2222)); // target
    let inst_dpb32 = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (31 << 5) | 0);
    cpu.execute_instruction(inst_dpb32, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xDEAD_BEEF, "32-bit Dpb must completely overwrite target");

    // 2. Masking of upper bits in Dpb when new_value exceeds size:
    // Field: pos = 8, size = 8 (size-1 = 7).
    // new_value = 0xFFFF_FFAA. Only 0xAA (low 8 bits) must be deposited.
    // target = 0x0000_0000 -> result must be 0x0000_AA00.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFAA));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x0000_0000));
    let inst_dpb8_pos8 = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (7 << 5) | 8);
    cpu.execute_instruction(inst_dpb8_pos8, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x0000_AA00, "Upper bits of new_value must be masked off");

    // Target = 0xFFFF_FFFF -> result must be 0xFFFF_AAFF.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_56AA));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFFF));
    cpu.execute_instruction(inst_dpb8_pos8, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xFFFF_AAFF, "Only target bits [15:8] must be replaced");

    // 3. Masking when new_value is i32::MIN (bit 31 set) into 4-bit field:
    // Field: pos = 12, size = 4 (size-1 = 3).
    // new_value = i32::MIN (0x8000_0000). Low 4 bits are 0.
    // target = 0x0000_F000 -> bits [15:12] must become 0 -> 0x0000_0000.
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x0000_F000));
    let inst_dpb4_pos12 = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (3 << 5) | 12);
    cpu.execute_instruction(inst_dpb4_pos12, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x0000_0000, "Masked new_value must clear field to 0");

    // 4. Boundary 1-bit fields:
    // LSB: pos = 0, size = 1 (size-1 = 0)
    let inst_dpb_lsb = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (0 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_AAA0));
    cpu.execute_instruction(inst_dpb_lsb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xAAAA_AAA1);

    // MSB: pos = 31, size = 1 (size-1 = 0)
    let inst_dpb_msb = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (0 << 5) | 31);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x7FFF_FFFF));
    cpu.execute_instruction(inst_dpb_msb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0xFFFF_FFFF);

    // 5. Non-Fixnum operand rejection:
    let bad_tags = [DataType::List, DataType::Nil, DataType::Symbol, DataType::Locative];
    for tag in bad_tags {
        // Bad target
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x2000));
        assert!(cpu.execute_instruction(inst_dpb32, Pc::default(), &mut bus).is_err());

        // Bad new_value
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x2000));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 42));
        assert!(cpu.execute_instruction(inst_dpb32, Pc::default(), &mut bus).is_err());
    }
}

#[test]
fn test_adv_char_ldb_and_char_dpb() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // CHAR_LDB:
    // Character: code = 'A' (0x41), font = 3 (bits [15:8] = 3), modifiers = 0x12 (bits [23:16] = 0x12)
    // Word payload = 0x0012_0341
    let char_word = Word::new(CdrCode::Next, DataType::Character, 0x0012_0341);

    // 1. Extract character code (pos = 0, size = 8 -> rot = 0, size-1 = 7)
    let inst_code = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 0);
    cpu.push_stack(&mut bus, char_word);
    cpu.execute_instruction(inst_code, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x41);

    // 2. Extract font number (pos = 8, size = 8 -> rot = (32 - 8) = 24, size-1 = 7)
    let inst_font = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 24);
    cpu.push_stack(&mut bus, char_word);
    cpu.execute_instruction(inst_font, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 3);

    // 3. Extract modifiers (pos = 16, size = 8 -> rot = (32 - 16) = 16, size-1 = 7)
    let inst_mod = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 16);
    cpu.push_stack(&mut bus, char_word);
    cpu.execute_instruction(inst_mod, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.tos.data(), 0x12);

    // CHAR_DPB:
    // Target is Character(0x0012_0341). Deposit new code 'Z' (0x5A) with upper bits masked off:
    // new_value = Fixnum(0xFFFF_FF5A), size = 8, pos = 0
    let inst_dpb_code = HalfwordInstruction::from_raw(((op::CHAR_DPB as u32) << 10) | (7 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FF5A));
    cpu.push_stack(&mut bus, char_word);
    cpu.execute_instruction(inst_dpb_code, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character);
    assert_eq!(cpu.state.tos.data(), 0x0012_035A, "CHAR_DPB must update code and preserve font/modifiers");

    // Deposit font 9 into bits [15:8]: size = 8, pos = 8
    let inst_dpb_font = HalfwordInstruction::from_raw(((op::CHAR_DPB as u32) << 10) | (7 << 5) | 8);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 9));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x0012_035A));
    cpu.execute_instruction(inst_dpb_font, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character);
    assert_eq!(cpu.state.tos.data(), 0x0012_095A);

    // Operand rejection: CHAR_DPB rejects non-Fixnum newbyte
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 9));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x0012_095A));
    assert!(cpu.execute_instruction(inst_dpb_font, Pc::default(), &mut bus).is_err());
}

// =========================================================================
// 2. Specialized Arithmetic: Division by Zero & Two's Complement Overflow
// =========================================================================

#[test]
fn test_adv_division_by_zero_all_ops() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let div_opcodes = [
        (op::TRUNCATE, "Truncate"),
        (op::FLOOR, "Floor"),
        (op::CEILING, "Ceiling"),
        (op::ROUND, "Round"),
        (op::RATIONAL_QUOTIENT, "RationalQuotient"),
    ];

    let dividends = [0, 1, -1, 42, -42, i32::MAX, i32::MIN];

    for (opcode, name) in div_opcodes {
        for dividend in dividends {
            // Test 1: Immediate mode divisor 0
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, dividend as u32));
            let inst_imm0 = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (3 << 8) | 0);
            let res_imm = cpu.execute_instruction(inst_imm0, Pc::default(), &mut bus);
            assert!(
                res_imm.is_err(),
                "{} must trap divide-by-zero for dividend {} with immediate divisor 0",
                name,
                dividend
            );

            // Test 2: Stack SP-pop mode divisor 0
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, dividend as u32));
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
            let inst_sp0 = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
            let res_sp = cpu.execute_instruction(inst_sp0, Pc::default(), &mut bus);
            assert!(
                res_sp.is_err(),
                "{} must trap divide-by-zero for dividend {} with stack divisor 0",
                name,
                dividend
            );
        }
    }
}

#[test]
fn test_adv_twos_complement_overflow_min_divided_by_neg1() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // i32::MIN / -1 cannot fit in signed 32-bit integer.
    // Must trap ArithmeticException (error) without panicking host emulator!
    let div_opcodes = [
        (op::TRUNCATE, "Truncate"),
        (op::FLOOR, "Floor"),
        (op::CEILING, "Ceiling"),
        (op::ROUND, "Round"),
        (op::RATIONAL_QUOTIENT, "RationalQuotient"),
    ];

    for (opcode, name) in div_opcodes {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
        let inst = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
        let res = cpu.execute_instruction(inst, Pc::default(), &mut bus);
        assert!(
            res.is_err(),
            "{} must trap arithmetic overflow on i32::MIN / -1",
            name
        );
    }
}

// =========================================================================
// 3. RationalQuotient: Exact Division vs Inexact RatioTrap
// =========================================================================

#[test]
fn test_adv_rational_quotient_exact_and_inexact() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Exact division cases: must succeed and return exact quotient
    let exact_cases: [(i32, i32, i32); 10] = [
        (10, 2, 5),
        (-10, 2, -5),
        (10, -2, -5),
        (-10, -2, 5),
        (0, 7, 0),
        (42, 42, 1),
        (i32::MAX, 1, i32::MAX),
        (i32::MIN, 1, i32::MIN),
        (i32::MIN, 2, -1073741824),
        (1_000_000, 1_000, 1_000),
    ];

    for (a, b, expected_q) in exact_cases {
        let q = exec_rational_quotient(&mut cpu, &mut bus, a, b).unwrap();
        assert_eq!(q, expected_q, "RationalQuotient({}, {}) must equal {}", a, b, expected_q);
    }

    // 2. Inexact division cases: must trap (RatioTrap)
    let inexact_cases: [(i32, i32); 10] = [
        (7, 3),
        (-7, 3),
        (7, -3),
        (-7, -3),
        (1, 2),
        (-1, 2),
        (5, 2),
        (i32::MAX, 2),
        (i32::MIN + 1, 2),
        (100, 3),
    ];

    for (a, b) in inexact_cases {
        let res = exec_rational_quotient(&mut cpu, &mut bus, a, b);
        assert!(
            res.is_err(),
            "RationalQuotient({}, {}) is inexact and must trap (RatioTrap)",
            a,
            b
        );
    }
}

// =========================================================================
// 4. Specialized Arithmetic: Negative Numbers in Floor, Ceiling, Truncate, Round
// =========================================================================

#[test]
fn test_adv_negative_numbers_specialized_division_matrix() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Verification matrix for (a, b):
    // Checks (q, r) for Truncate, Floor, Ceiling, Round, verifying:
    // q * b + r == a holds in ALL cases!

    struct ExpectedResult {
        trunc: (i32, i32),
        floor: (i32, i32),
        ceil: (i32, i32),
        round: (i32, i32),
    }

    let matrix: [(i32, i32, ExpectedResult); 8] = [
        // (+7, +3) -> 2.333...
        (7, 3, ExpectedResult {
            trunc: (2, 1),
            floor: (2, 1),
            ceil: (3, -2),
            round: (2, 1),
        }),
        // (-7, +3) -> -2.333...
        (-7, 3, ExpectedResult {
            trunc: (-2, -1),
            floor: (-3, 2),
            ceil: (-2, -1),
            round: (-2, -1),
        }),
        // (+7, -3) -> -2.333...
        (7, -3, ExpectedResult {
            trunc: (-2, 1),
            floor: (-3, -2),
            ceil: (-2, 1),
            round: (-2, 1),
        }),
        // (-7, -3) -> +2.333...
        (-7, -3, ExpectedResult {
            trunc: (2, -1),
            floor: (2, -1),
            ceil: (3, 2),
            round: (2, -1),
        }),
        // (+8, +3) -> 2.666...
        (8, 3, ExpectedResult {
            trunc: (2, 2),
            floor: (2, 2),
            ceil: (3, -1),
            round: (3, -1),
        }),
        // (-8, +3) -> -2.666...
        (-8, 3, ExpectedResult {
            trunc: (-2, -2),
            floor: (-3, 1),
            ceil: (-2, -2),
            round: (-3, 1),
        }),
        // (+8, -3) -> -2.666...
        (8, -3, ExpectedResult {
            trunc: (-2, 2),
            floor: (-3, -1),
            ceil: (-2, 2),
            round: (-3, -1),
        }),
        // (-8, -3) -> +2.666...
        (-8, -3, ExpectedResult {
            trunc: (2, -2),
            floor: (2, -2),
            ceil: (3, 1),
            round: (3, 1),
        }),
    ];

    for (a, b, exp) in matrix {
        // Truncate
        let (q_t, r_t) = exec_div_two_val(&mut cpu, &mut bus, op::TRUNCATE, a, b).unwrap();
        assert_eq!((q_t, r_t), exp.trunc, "Truncate({}, {}) mismatch", a, b);
        assert_eq!(q_t as i64 * b as i64 + r_t as i64, a as i64, "q*b + r != a for Truncate({}, {})", a, b);

        // Floor
        let (q_f, r_f) = exec_div_two_val(&mut cpu, &mut bus, op::FLOOR, a, b).unwrap();
        assert_eq!((q_f, r_f), exp.floor, "Floor({}, {}) mismatch", a, b);
        assert_eq!(q_f as i64 * b as i64 + r_f as i64, a as i64, "q*b + r != a for Floor({}, {})", a, b);

        // Ceiling
        let (q_c, r_c) = exec_div_two_val(&mut cpu, &mut bus, op::CEILING, a, b).unwrap();
        assert_eq!((q_c, r_c), exp.ceil, "Ceiling({}, {}) mismatch", a, b);
        assert_eq!(q_c as i64 * b as i64 + r_c as i64, a as i64, "q*b + r != a for Ceiling({}, {})", a, b);

        // Round
        let (q_r, r_r) = exec_div_two_val(&mut cpu, &mut bus, op::ROUND, a, b).unwrap();
        assert_eq!((q_r, r_r), exp.round, "Round({}, {}) mismatch", a, b);
        assert_eq!(q_r as i64 * b as i64 + r_r as i64, a as i64, "q*b + r != a for Round({}, {})", a, b);
    }
}

// =========================================================================
// 5. Round: Halfway Rounding Ties to Nearest Even Integer
// =========================================================================

#[test]
fn test_adv_round_halfway_ties_even() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // In Common Lisp, round tie-breaks exact halves to the nearest EVEN integer:
    // 0.5 -> 0, 1.5 -> 2, 2.5 -> 2, 3.5 -> 4, 4.5 -> 4, 5.5 -> 6
    // -0.5 -> 0, -1.5 -> -2, -2.5 -> -2, -3.5 -> -4, -4.5 -> -4, -5.5 -> -6
    let halfway_cases: [(i32, i32, i32, i32); 16] = [
        // a, b, expected_q, expected_r
        (1, 2, 0, 1),       // 0.5 -> 0, r = 1
        (3, 2, 2, -1),      // 1.5 -> 2, r = -1
        (5, 2, 2, 1),       // 2.5 -> 2, r = 1
        (7, 2, 4, -1),      // 3.5 -> 4, r = -1
        (9, 2, 4, 1),       // 4.5 -> 4, r = 1
        (11, 2, 6, -1),     // 5.5 -> 6, r = -1
        (-1, 2, 0, -1),     // -0.5 -> 0, r = -1
        (-3, 2, -2, 1),     // -1.5 -> -2, r = 1
        (-5, 2, -2, -1),    // -2.5 -> -2, r = -1
        (-7, 2, -4, 1),     // -3.5 -> -4, r = 1
        (-9, 2, -4, -1),    // -4.5 -> -4, r = -1
        (-11, 2, -6, 1),    // -5.5 -> -6, r = 1

        // Negative divisor:
        (5, -2, -2, 1),     // -2.5 -> -2, r = 1
        (7, -2, -4, -1),    // -3.5 -> -4, r = -1
        (-5, -2, 2, -1),    // +2.5 -> 2, r = -1
        (-7, -2, 4, 1),     // +3.5 -> 4, r = 1
    ];

    for (a, b, exp_q, exp_r) in halfway_cases {
        let (q, r) = exec_div_two_val(&mut cpu, &mut bus, op::ROUND, a, b).unwrap();
        assert_eq!(q, exp_q, "Round({}, {}) quotient expected {}, got {}", a, b, exp_q, q);
        assert_eq!(r, exp_r, "Round({}, {}) remainder expected {}, got {}", a, b, exp_r, r);
        assert_eq!(q % 2, 0, "Round({}, {}) quotient {} must be EVEN", a, b, q);
        assert_eq!(q as i64 * b as i64 + r as i64, a as i64, "q*b + r != a for Round({}, {})", a, b);
    }
}

// =========================================================================
// 6. Systematic Algebraic Invariant Sweep
// =========================================================================

#[test]
fn test_adv_systematic_division_invariants_sweep() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Test a wide variety of dividend and divisor pairs
    let test_dividends: [i32; 14] = [
        0, 1, -1, 2, -2, 5, -5, 17, -17, 100, -100, 12345, -12345, i32::MAX,
    ];
    let test_divisors: [i32; 10] = [
        1, -1, 2, -2, 3, -3, 7, -7, 10, -10,
    ];

    for &a in &test_dividends {
        for &b in &test_divisors {
            // Skip overflow case i32::MIN / -1 (already tested)
            if a == i32::MIN && b == -1 {
                continue;
            }

            // Truncate
            let (q_t, r_t) = exec_div_two_val(&mut cpu, &mut bus, op::TRUNCATE, a, b).unwrap();
            assert_eq!(q_t as i64 * b as i64 + r_t as i64, a as i64, "Truncate: q*b+r == a for ({}, {})", a, b);
            assert!(r_t.abs() < b.abs(), "Truncate: |r| < |b| for ({}, {})", a, b);
            if r_t != 0 {
                assert_eq!(r_t.signum(), a.signum(), "Truncate: sign(r) == sign(a) for ({}, {})", a, b);
            }

            // Floor
            let (q_f, r_f) = exec_div_two_val(&mut cpu, &mut bus, op::FLOOR, a, b).unwrap();
            assert_eq!(q_f as i64 * b as i64 + r_f as i64, a as i64, "Floor: q*b+r == a for ({}, {})", a, b);
            assert!(r_f.abs() < b.abs(), "Floor: |r| < |b| for ({}, {})", a, b);
            if r_f != 0 {
                assert_eq!(r_f.signum(), b.signum(), "Floor: sign(r) == sign(b) for ({}, {})", a, b);
            }

            // Ceiling
            let (q_c, r_c) = exec_div_two_val(&mut cpu, &mut bus, op::CEILING, a, b).unwrap();
            assert_eq!(q_c as i64 * b as i64 + r_c as i64, a as i64, "Ceiling: q*b+r == a for ({}, {})", a, b);
            assert!(r_c.abs() < b.abs(), "Ceiling: |r| < |b| for ({}, {})", a, b);
            if r_c != 0 {
                assert_eq!(r_c.signum(), -b.signum(), "Ceiling: sign(r) == -sign(b) for ({}, {})", a, b);
            }

            // Round
            let (q_r, r_r) = exec_div_two_val(&mut cpu, &mut bus, op::ROUND, a, b).unwrap();
            assert_eq!(q_r as i64 * b as i64 + r_r as i64, a as i64, "Round: q*b+r == a for ({}, {})", a, b);
            assert!(r_r.abs() as i64 * 2 <= b.abs() as i64, "Round: |r| <= |b|/2 for ({}, {})", a, b);
            if r_r.abs() as i64 * 2 == b.abs() as i64 {
                assert_eq!(q_r % 2, 0, "Round: tie must be even for ({}, {})", a, b);
            }
        }
    }
}

#[test]
fn test_adv_char_ldb_char_dpb_tag_behavior() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Non-Fixnum, non-Character operands MUST be rejected by CHAR_LDB
    let inst_char_ldb = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x1000));
    assert!(cpu.execute_instruction(inst_char_ldb, Pc::default(), &mut bus).is_err());

    // 2. Non-Fixnum, non-Character targets MUST be rejected by CHAR_DPB
    let inst_char_dpb = HalfwordInstruction::from_raw(((op::CHAR_DPB as u32) << 10) | (7 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x5A));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::List, 0x1000));
    assert!(cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus).is_err());

    // 3. CHAR_DPB with Character target produces Character tag
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x5A));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x41));
    cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Character);
}

#[test]
fn test_adv_dpb_size32_position_zero() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // size = 32, position = 0 (size-1 = 31, pos = 0)
    // Completely deposits 32 bits of new_val into target
    let inst_dpb = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (31 << 5) | 0);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x9ABC_DEF0));
    cpu.execute_instruction(inst_dpb, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.data(), 0x1234_5678);
}

// =========================================================================
// 7. Empirical Challenge Round 2 Stress Tests
// =========================================================================

#[test]
fn test_adv_dpb_size32_pos_1_to_31_no_overflow() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Test vectors for (integer, newbyte)
    let vectors: [(u32, u32); 6] = [
        (0xAAAA_AAAA, 0x5555_5555),
        (0xFFFF_FFFF, 0x0000_0000),
        (0x0000_0000, 0xFFFF_FFFF),
        (0x1234_5678, 0xDEAD_BEEF),
        (0x8000_0001, 0x7FFF_FFFF),
        (0xCAFE_BABE, 0xBABE_CAFE),
    ];

    // Sweep all positions pos = 1..=31 with size = 32
    for pos in 1..=31 {
        // Operand encoding: bits <4:0> = pos, bits <9:5> = size - 1 = 31
        let inst_dpb = HalfwordInstruction::from_raw(((op::DPB as u32) << 10) | (31 << 5) | pos);

        for (integer, newbyte) in vectors {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, newbyte));
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, integer));

            let res = cpu.execute_instruction(inst_dpb, Pc::default(), &mut bus);
            assert!(
                res.is_ok(),
                "DPB with size = 32, pos = {} must not panic or error: {:?}",
                pos,
                res.err()
            );

            // Low `pos` bits are preserved from `integer`, bits [31:pos] come from `newbyte`
            let low_mask = (1u32 << pos) - 1;
            let expected = (integer & low_mask) | (newbyte << pos);

            assert_eq!(
                cpu.state.tos.tag(),
                DataType::Fixnum,
                "DPB result must have Fixnum tag"
            );
            assert_eq!(
                cpu.state.tos.data(),
                expected,
                "DPB size=32, pos={} mismatch: expected 0x{:08X}, got 0x{:08X} (integer=0x{:08X}, newbyte=0x{:08X})",
                pos,
                expected,
                cpu.state.tos.data(),
                integer,
                newbyte
            );
        }
    }
}

#[test]
fn test_adv_all_division_instructions_min_div_neg1_and_zero_panic_free() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Division Instructions: QUOTIENT, TRUNCATE, FLOOR, CEILING, ROUND, RATIONAL_QUOTIENT
    // Must cleanly trap overflow on i32::MIN / -1 with SP-pop mode without any panic.
    let all_div_ops: [(u8, &str); 6] = [
        (op::QUOTIENT, "Quotient"),
        (op::TRUNCATE, "Truncate"),
        (op::FLOOR, "Floor"),
        (op::CEILING, "Ceiling"),
        (op::ROUND, "Round"),
        (op::RATIONAL_QUOTIENT, "RationalQuotient"),
    ];

    for (opcode, name) in all_div_ops {
        // Test with SP-pop mode divisor
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
        let inst_sp = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
        let res = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
        assert!(
            res.is_err(),
            "{} must cleanly trap overflow on i32::MIN / -1 with Fixnum operands",
            name
        );
        let err_msg = res.unwrap_err();
        assert!(
            err_msg.contains("overflow") || err_msg.contains("Arithmetic"),
            "{} error message should indicate overflow, got: {}",
            name,
            err_msg
        );
    }

    // 2. Also test QUOTIENT with memory operand (SP-offset 1):
    // Stack contains dividend i32::MIN at SP. SP+1 contains divisor -1.
    // Must cleanly trap overflow without panicking.
    let mem_target = cpu.state.sp + 1;
    bus.write_word(mem_target, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
    // SP-relative mode (mode 2) with offset 1 reads divisor from memory
    let inst_mem = HalfwordInstruction::from_raw(((op::QUOTIENT as u32) << 10) | (2 << 8) | 1);
    let res_quot_mem = cpu.execute_instruction(inst_mem, Pc::default(), &mut bus);
    assert!(
        res_quot_mem.is_err(),
        "QUOTIENT with memory operand must trap overflow on i32::MIN / -1"
    );

    // Also verify authentic division result in SP-pop mode: 100 / 5 = 20
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 100));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 5));
    let inst_div = HalfwordInstruction::from_raw(((op::QUOTIENT as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(inst_div, Pc::default(), &mut bus).expect("100 / 5 must succeed");
    let result = cpu.pop_stack(&mut bus);
    assert_eq!(result.tag(), DataType::Fixnum);
    assert_eq!(result.data(), 20, "QUOTIENT in SP-pop mode must compute dividend / divisor (100 / 5 = 20)");

    // 2. i32::MIN / -1 with invalid / non-Fixnum tags: must cleanly trap NumericTypeException without panic
    let bad_tags = [
        DataType::List,
        DataType::Nil,
        DataType::Symbol,
        DataType::Locative,
        DataType::Character,
        DataType::Array,
        DataType::String,
    ];

    for (opcode, name) in all_div_ops {
        for tag in bad_tags {
            // Bad dividend
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, i32::MIN as u32));
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, (-1i32) as u32));
            let inst_sp = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
            let res1 = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
            assert!(
                res1.is_err(),
                "{} must cleanly reject non-Fixnum dividend tag {:?}",
                name,
                tag
            );

            // Bad divisor
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, i32::MIN as u32));
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, (-1i32) as u32));
            let res2 = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
            assert!(
                res2.is_err(),
                "{} must cleanly reject non-Fixnum divisor tag {:?}",
                name,
                tag
            );
        }
    }

    // 3. Division by zero with non-Fixnum operands: must cleanly reject tags before dividing
    for (opcode, name) in all_div_ops {
        for tag in bad_tags {
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 42));
            cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0));
            let inst_sp = HalfwordInstruction::from_raw(((opcode as u32) << 10) | (2 << 8) | 0);
            let res = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
            assert!(
                res.is_err(),
                "{} must cleanly reject non-Fixnum operands even when divisor is 0",
                name
            );
        }
    }
}

#[test]
fn test_adv_char_ldb_and_char_dpb_invalid_tags_comprehensive_matrix() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let invalid_tags = [
        DataType::Fixnum,
        DataType::Nil,
        DataType::Symbol,
        DataType::List,
        DataType::Locative,
        DataType::Array,
        DataType::String,
        DataType::HeaderI,
        DataType::CompiledFunction,
        DataType::EvenPc,
        DataType::OddPc,
        DataType::SingleFloat,
    ];

    // 1. CHAR_LDB: Any tag other than DataType::Character MUST be rejected with error
    let inst_char_ldb = HalfwordInstruction::from_raw(((op::CHAR_LDB as u32) << 10) | (7 << 5) | 0);
    for tag in invalid_tags {
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x41));
        let res = cpu.execute_instruction(inst_char_ldb, Pc::default(), &mut bus);
        assert!(
            res.is_err(),
            "CHAR_LDB must reject tag {:?}, but succeeded",
            tag
        );
        let err = res.unwrap_err();
        assert!(
            err.contains("CHAR_LDB requires Character operand"),
            "CHAR_LDB error for tag {:?} unexpected: {}",
            tag,
            err
        );
    }

    // 2. CHAR_DPB Target Rejection: Any target tag other than DataType::Character MUST be rejected
    let inst_char_dpb = HalfwordInstruction::from_raw(((op::CHAR_DPB as u32) << 10) | (7 << 5) | 0);
    for tag in invalid_tags {
        // newbyte is valid Fixnum, target has invalid tag
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0x5A));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x41));
        let res = cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus);
        assert!(
            res.is_err(),
            "CHAR_DPB must reject target tag {:?}, but succeeded",
            tag
        );
        let err = res.unwrap_err();
        assert!(
            err.contains("CHAR_DPB requires Character target"),
            "CHAR_DPB error for target tag {:?} unexpected: {}",
            tag,
            err
        );
    }

    // 3. CHAR_DPB Newbyte Rejection: Any newbyte tag other than DataType::Fixnum MUST be rejected
    for tag in invalid_tags {
        if tag == DataType::Fixnum {
            continue; // Fixnum is the ONLY valid tag for newbyte
        }
        // target is valid Character, newbyte has invalid tag
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, tag, 0x5A));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Character, 0x41));
        let res = cpu.execute_instruction(inst_char_dpb, Pc::default(), &mut bus);
        assert!(
            res.is_err(),
            "CHAR_DPB must reject newbyte tag {:?}, but succeeded",
            tag
        );
        let err = res.unwrap_err();
        assert!(
            err.contains("CHAR_DPB requires Fixnum newbyte"),
            "CHAR_DPB error for newbyte tag {:?} unexpected: {}",
            tag,
            err
        );
    }
}


