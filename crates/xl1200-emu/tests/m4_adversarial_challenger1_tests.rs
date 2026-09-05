//! Milestone 4 Adversarial Challenger 1 Test Suite
//!
//! Author: Milestone 4 Challenger 1 (EMPIRICAL CHALLENGER / critic / specialist)
//! Target: Standalone XL1200 / NXP1000 Hardware Platform Emulation (`crates/xl1200-emu`)
//!
//! Objectives:
//! 1. Challenge `resolve_target_address` with boundary values, zone ranges, supervisor modifier
//!    bits (`0x04F8_xxxx` vs `0x00F8_xxxx` vs `0xF800_xxxx`), and RAM false-positive remapping.
//! 2. Challenge `CallIndirect` jump vs data cell fallthrough, stack frame pollution, and unhandled data types.
//! 3. Challenge `Setup1DArray` addressing mode differentiation (SP vs FP vs LP) and semantic integrity.
//! 4. Challenge RAM transparency under concurrent physical PMA writes and Zone 31 VMA reads (stale read defect).
//! 5. Verify authentic FEP 3.30 PROM reset stepping and byte-swapping invariants.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::hw::HardwareManager;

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

fn load_authentic_fep330_rom() -> Option<RomImage> {
    let rom_path = get_workspace_root().join("ivory-fep-roms/fep330/rom.dump");
    if rom_path.exists() {
        RomImage::from_dump_file(&rom_path).ok()
    } else {
        None
    }
}

// ============================================================================
// Suite 1: resolve_target_address Boundaries, Zones & Supervisor Modifier Bits
// ============================================================================

#[test]
fn test_challenge1_modifier_bits_0x04f8_vs_0x00f8_and_offsets() {
    // Test base addresses for 0x00F8_0000 and 0x04F8_0000 (Cycle 22 monitor modifier)
    let addr_standard = IvoryCpu::resolve_target_address(0x00F8_0000);
    assert_eq!(addr_standard, Address::BOOT_ROM_START, "0x00F8_0000 must resolve to BOOT_ROM_START");

    let addr_monitor = IvoryCpu::resolve_target_address(0x04F8_0000);
    assert_eq!(addr_monitor, Address::BOOT_ROM_START, "0x04F8_0000 (bit 26 set) must resolve to BOOT_ROM_START");

    // Offsets within legal 64K boot ROM range (0x100 = 256 words)
    let addr_off100 = IvoryCpu::resolve_target_address(0x00F8_0100);
    assert_eq!(addr_off100, Address::BOOT_ROM_START + 0x100);

    let addr_off100_mon = IvoryCpu::resolve_target_address(0x04F8_0100);
    assert_eq!(addr_off100_mon, Address::BOOT_ROM_START + 0x100);

    // Max legal boot ROM word: 65,535 (0xFFFF = 0o177777)
    let max_legal_offset = 0o177777;
    let addr_max = IvoryCpu::resolve_target_address(0x00F8_0000 | max_legal_offset);
    assert_eq!(addr_max, Address::BOOT_ROM_END, "Max offset must resolve to BOOT_ROM_END (0o777577777)");
    assert!(addr_max.is_boot_rom(), "Address must be recognized as boot ROM");
}

#[test]
fn test_challenge1_rom_offset_overflow_beyond_64k_boundary() {
    // Boot ROM is exactly 65,536 words (0o200000).
    // The mask in resolve_target_address uses 0x7_FFFF (19 bits = 524,288 words).
    // If raw_addr specifies an offset >= 65,536 (e.g. 0x00F9_0000), offset is 0x10000 (0o200000).
    let addr_overflow = IvoryCpu::resolve_target_address(0x00F9_0000);

    // Address resolves to BOOT_ROM_START + 65,536 = 0o777600000, which exceeds BOOT_ROM_END (0o777577777)
    assert_eq!(addr_overflow, Address(0o777600000));
    assert!(
        !addr_overflow.is_boot_rom(),
        "Resolved address 0o777600000 must NOT be within legal Boot ROM range (0o777400000..=0o777577777)"
    );
    assert_eq!(
        addr_overflow.boot_rom_offset(),
        None,
        "boot_rom_offset() must return None for out-of-range overflow addresses"
    );

    // Max 19-bit offset 0x7_FFFF:
    let addr_max_19bit = IvoryCpu::resolve_target_address(0x00F8_0000 | 0x7_FFFF);
    // BOOT_ROM_START (0o777400000 = 0x07FE_0000) + 0x7_FFFF = 0x0805_FFFF (0o1001377777)
    assert_eq!(addr_max_19bit, Address(0x0805_FFFF));
    assert!(!addr_max_19bit.is_boot_rom());
}

#[test]
fn test_challenge1_zone31_pma_aliasing_and_shadowing() {
    // Zone 31 VMA base: 0xF800_0000 (VMA = PMA, bits <31:27> = 31)
    let pma_zero = IvoryCpu::resolve_target_address(0xF800_0000);
    assert_eq!(pma_zero, Address(0), "0xF800_0000 must resolve to PMA 0");

    let pma_fb = IvoryCpu::resolve_target_address(0xF888_0000);
    assert_eq!(pma_fb, Address(0x0088_0000), "0xF888_0000 must resolve to Framebuffer PMA 0x0088_0000");

    let pma_sasr = IvoryCpu::resolve_target_address(0xF888_4001);
    assert_eq!(pma_sasr, Address(0x0088_4001), "0xF888_4001 must resolve to SASR PMA 0x0088_4001");

    let pma_scmd = IvoryCpu::resolve_target_address(0xF888_0600);
    assert_eq!(pma_scmd, Address(0x0088_0600), "0xF888_0600 must resolve to SCMD PMA 0x0088_0600");

    // EMPIRICAL MASK SHADOWING DEFECT:
    // If a Zone 31 VMA accesses physical memory at PMA 0x00F8_xxxx (e.g. VMA = 0xF8F8_0000):
    // In `cpu.rs`: `if (raw_addr & 0x07F8_0000) == 0x00F8_0000`:
    // Because 0xF8F8_0000 & 0x07F8_0000 == 0x00F8_0000, branch 1 matches BEFORE the Zone 31 check!
    let vma_pma_collision = IvoryCpu::resolve_target_address(0xF8F8_0000);
    assert_eq!(
        vma_pma_collision,
        Address::BOOT_ROM_START,
        "Empirical finding: Zone 31 VMA 0xF8F8_0000 is shadowed by boot ROM mask and resolves to BOOT_ROM_START instead of PMA 0x00F8_0000"
    );
}

#[test]
fn test_challenge1_ram_512k_boundary_false_positive_remapping() {
    // In `cpu.rs:258`:
    // `else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000`
    // Intent: handle virtual ROM addresses in other spaces (e.g. 0x0500_xxxx).
    // Bug: It checks if low 19 bits are < 65,536 (0o200000) and raw_addr > 65,536.
    // This causes legitimate RAM addresses at the base of every 512K block to be misrouted to Boot ROM!

    // 1. RAM address at 512K words (0x0008_0000 = 524,288):
    // raw_addr & 0x7_FFFF = 0 (< 0o200000), raw_addr > 0o200000 is true!
    let ram_512k = IvoryCpu::resolve_target_address(0x0008_0000);
    assert_eq!(
        ram_512k, Address::BOOT_ROM_START,
        "Empirical finding: RAM address 0x0008_0000 is falsely remapped to BOOT_ROM_START"
    );

    // 2. RAM address at 1MW (0x0010_0000 = 1,048,576):
    let ram_1m = IvoryCpu::resolve_target_address(0x0010_0000);
    assert_eq!(
        ram_1m, Address::BOOT_ROM_START,
        "Empirical finding: RAM address 0x0010_0000 is falsely remapped to BOOT_ROM_START"
    );

    // 3. RAM address with offset 0x42 inside 512K block:
    let ram_512k_off = IvoryCpu::resolve_target_address(0x0008_0042);
    assert_eq!(
        ram_512k_off,
        Address::BOOT_ROM_START + 0x42,
        "Empirical finding: RAM address 0x0008_0042 is falsely remapped to BOOT_ROM_START + 0x42"
    );

    // 4. In contrast, RAM address with offset >= 64K inside 512K block (e.g. 0x0008_0000 + 0o200000 = 0x0009_0000):
    // raw_addr & 0x7_FFFF = 0o200000, so `< 0o200000` is FALSE, falling through to Address(raw_addr)
    let ram_512k_high = IvoryCpu::resolve_target_address(0x0009_0000);
    assert_eq!(
        ram_512k_high,
        Address(0x0009_0000),
        "RAM address with offset >= 64K correctly falls through to Address(0x0009_0000)"
    );
}

#[test]
fn test_challenge1_octal_literal_underflow_typo_in_zone31_check() {
    // CRITICAL DEFECT DISCOVERY:
    // In `cpu.rs:256` and `bus.rs:83`:
    //   `raw_addr >= Address::ZONE31_VMA_BASE || raw_addr >= 0o3700000000`
    // Note the octal literal `0o3700000000`:
    // It has 8 zeros: 31 << 24 = 0x1F00_0000 (520,093,696)!
    // To represent Zone 31 base (31 << 27 = 0xF800_0000), 9 zeros are needed: `0o37000000000`!
    // Because of this 8-zero typo:
    // ANY address >= 0x1F00_0000 (Zones 4 through 31) triggers the Zone 31 check and has
    // its upper bits masked off with `& 0x07FF_FFFF`!

    let octal_literal_val: u32 = 0o3700000000;
    assert_eq!(
        octal_literal_val, 0x1F00_0000,
        "Empirical finding: 0o3700000000 evaluates to 0x1F00_0000 (Zone 3.875) instead of 0xF800_0000 (Zone 31)"
    );
    assert_ne!(
        octal_literal_val, Address::ZONE31_VMA_BASE,
        "0o3700000000 does NOT equal ZONE31_VMA_BASE (0xF800_0000)"
    );

    // Demonstrate the effect on Zone 4 base (0x2000_0000 = 536,870,912):
    // Because 0x2000_0000 >= 0o3700000000, it enters the Zone 31 branch!
    // raw_addr & 0x07FF_FFFF strips bit 29, yielding Address(0)!
    let zone4_base = 4u32 << 27; // 0x2000_0000
    let resolved_zone4 = IvoryCpu::resolve_target_address(zone4_base);
    assert_eq!(
        resolved_zone4,
        Address(0),
        "Empirical finding: Zone 4 base (0x2000_0000) is corrupted to Address(0) due to 0o3700000000 typo"
    );
}

// ============================================================================
// Suite 2: CallIndirect Jump vs Data Cell Fallthrough and Frame Integrity
// ============================================================================

#[test]
fn test_challenge2_call_indirect_jump_to_valid_functions() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);
    let fn_addr = Address(0o777420000);

    // Case 1: CompiledFunction -> Even phase
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::CompiledFunction, fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, fn_addr);
    assert_eq!(cpu.state.pc.phase, Phase::Even);

    // Case 2: OddPc -> Odd phase
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::OddPc, fn_addr.as_u32()));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, fn_addr);
    assert_eq!(cpu.state.pc.phase, Phase::Odd);

    // Case 3: PackedInstruction -> Even phase at target_cell
    cpu.reset();
    cpu.state.pc = call_pc;
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::PackedInstruction(0o60), 0x1234_5678));
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.address, target_cell);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
}

#[test]
fn test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let initial_sp = cpu.state.sp;
    let initial_control = cpu.state.control;
    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);

    cpu.state.pc = call_pc;
    // CallIndirect with CdrCode::Jump targeting a Fixnum data cell
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
    bus.write_word_ram(target_cell, Word::new(CdrCode::Next, DataType::Fixnum, 0x1234));

    cpu.step(&mut bus).unwrap();

    // 1. PC correctly advances to sequential instruction PC + 1
    assert_eq!(cpu.state.pc.address, call_pc.address + 1);
    assert_eq!(cpu.state.pc.phase, Phase::Even);

    // 2. EMPIRICAL ARCHITECTURAL DEFECT:
    // `push_call_frame` was executed unconditionally BEFORE detecting `is_non_callee_data`!
    // As a result:
    // - Stack pointer SP has advanced by 2 words (orphaned call frame header).
    // - Control register has bit 22 (`cr.call-started`) set to 1!
    assert_eq!(
        cpu.state.sp,
        initial_sp + 2,
        "Empirical finding: CallIndirect to data cell pushes orphaned call frame onto stack (SP + 2)"
    );
    assert_ne!(
        cpu.state.control & (1 << 22),
        0,
        "Empirical finding: CallIndirect to data cell leaves cr.call-started bit asserted in control register"
    );

    // 3. Inspect the orphaned stack frame words
    let saved_continuation = bus.read_word(initial_sp + 1);
    let saved_control = bus.read_word(initial_sp + 2);
    assert_eq!(saved_continuation.tag(), DataType::EvenPc);
    assert_eq!(saved_continuation.data(), (call_pc.address + 1).as_u32());
    assert_eq!(saved_control.data(), initial_control);
}

#[test]
fn test_challenge2_call_indirect_unhandled_data_types_execution_hazard() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let target_cell = Address(0o777410000);

    // In `cpu.rs:341`:
    // `is_non_callee_data` checks ONLY: Fixnum, Nil, Symbol, Array, Character, String, OneQForward.
    // Omitted data types include: DataType::List, DataType::Null, DataType::Bignum.
    let unhandled_data_tags = [
        DataType::List,
        DataType::Null,
        DataType::Bignum,
    ];

    for &tag in &unhandled_data_tags {
        cpu.reset();
        cpu.state.pc = call_pc;

        bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, target_cell.as_u32()));
        // Put non-executable data word with unhandled tag into target_cell
        bus.write_word_ram(target_cell, Word::new(CdrCode::Next, tag, 0xDEADC0DE));

        cpu.step(&mut bus).unwrap();

        // EMPIRICAL FINDING:
        // Because `tag` is not in `is_non_callee_data`, `!is_non_callee_data` evaluates to TRUE!
        // The CPU jumps to target_cell and treats the List / Null / Bignum data cell as code!
        assert_eq!(
            cpu.state.pc.address, target_cell,
            "Empirical finding: CallIndirect to unhandled data type {:?} incorrectly branches into data cell",
            tag
        );
        assert_eq!(cpu.state.pc.phase, Phase::Even);
    }
}

#[test]
fn test_challenge2_call_indirect_multihop_forwarding_depth_limit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let call_pc = Pc::new(Address(0o777400500), Phase::Even);
    let mut current_addr = Address(0o777410000);

    // Chain of 7 forwarding hops to final CompiledFunction
    bus.write_word_ram(call_pc.address, Word::new(CdrCode::Jump, DataType::CallIndirect, current_addr.as_u32()));

    for _i in 1..=7 {
        let next_addr = current_addr + 1;
        bus.write_word_ram(current_addr, Word::new(CdrCode::Next, DataType::OneQForward, next_addr.as_u32()));
        current_addr = next_addr;
    }

    let final_fn = Address(0o777430000);
    bus.write_word_ram(current_addr, Word::new(CdrCode::Next, DataType::CompiledFunction, final_fn.as_u32()));

    cpu.state.pc = call_pc;
    cpu.step(&mut bus).unwrap();

    assert_eq!(cpu.state.pc.address, final_fn, "7-hop forwarding chain must resolve to final function");
    assert_eq!(cpu.state.pc.phase, Phase::Even);
}

// ============================================================================
// Suite 3: Setup1DArray Addressing Mode Incoherency & Semantic Integrity
// ============================================================================

#[test]
fn test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    // 1. AddressingMode::SP (mode 2, offset 0 = pop from stack) with non-array Fixnum operand:
    cpu.reset();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
    let inst_sp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (2 << 8) | 0);
    let res_sp = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
    assert!(
        res_sp.is_err(),
        "SETUP_1D_ARRAY via AddressingMode::SP must return Err on non-array operand"
    );
    assert_eq!(
        res_sp.unwrap_err(),
        "setup-array-operand-not-array: got Fixnum"
    );

    // 2. AddressingMode::FP (mode 0, offset 0 = read from FP[0]) with identical non-array Fixnum:
    cpu.reset();
    let fp_slot = cpu.state.fp;
    bus.write_word(fp_slot, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
    let sp_before_fp = cpu.state.sp;
    let inst_fp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (0 << 8) | 0);
    let res_fp = cpu.execute_instruction(inst_fp, Pc::default(), &mut bus);

    // EMPIRICAL INCOHERENCY:
    // While AddressingMode::SP fails with Err, AddressingMode::FP succeeds (Ok) and pushes 4 fake words!
    assert!(
        res_fp.is_ok(),
        "Empirical finding: SETUP_1D_ARRAY via AddressingMode::FP succeeds on non-array operand instead of returning Err"
    );
    assert_eq!(
        cpu.state.sp,
        sp_before_fp + 4,
        "SETUP_1D_ARRAY via FP pushed 4 words onto the stack"
    );

    // Inspect the 4 pushed words
    let w0 = bus.read_word(sp_before_fp + 1); // arr_ptr
    let w1 = bus.read_word(sp_before_fp + 2); // header dummy (0)
    let w2 = bus.read_word(sp_before_fp + 3); // locative to payload
    let w3 = bus.read_word(sp_before_fp + 4); // length dummy (0)
    assert_eq!(w0.tag(), DataType::Fixnum);
    assert_eq!(w0.data(), 12345);
    assert_eq!(w1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    assert_eq!(w2, Word::new(CdrCode::Next, DataType::Locative, 12345));
    assert_eq!(w3, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // 3. AddressingMode::LP (mode 1, offset 0 = read from LP[0]) with identical non-array Fixnum:
    cpu.reset();
    let lp_slot = cpu.state.lp;
    bus.write_word(lp_slot, Word::new(CdrCode::Next, DataType::Fixnum, 67890));
    let sp_before_lp = cpu.state.sp;
    let inst_lp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (1 << 8) | 0);
    let res_lp = cpu.execute_instruction(inst_lp, Pc::default(), &mut bus);
    assert!(
        res_lp.is_ok(),
        "Empirical finding: SETUP_1D_ARRAY via AddressingMode::LP succeeds on non-array operand instead of returning Err"
    );
    assert_eq!(cpu.state.sp, sp_before_lp + 4);
}

#[test]
fn test_challenge3_setup_1d_array_valid_array_descriptors() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Set up authentic array in memory:
    // Address 0x1000: HeaderI with length 250 (data: 250 & 0x7FFF)
    // Address 0x1001..: Elements
    let array_addr = Address(0x1000);
    let header_word = Word::new(CdrCode::Next, DataType::HeaderI, 250);
    bus.write_word(array_addr, header_word);

    // Push Array pointer onto stack and invoke via AddressingMode::SP
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Array, array_addr.as_u32()));
    let sp_before = cpu.state.sp - 1; // before array push

    let inst_sp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (2 << 8) | 0);
    let res = cpu.execute_instruction(inst_sp, Pc::default(), &mut bus);
    assert!(res.is_ok(), "SETUP_1D_ARRAY must succeed on genuine Array");

    assert_eq!(cpu.state.sp, sp_before + 4, "Must push 4 array descriptor words");
    let w0 = bus.read_word(sp_before + 1); // array pointer
    let w1 = bus.read_word(sp_before + 2); // header data
    let w2 = bus.read_word(sp_before + 3); // locative to element 0 (array_addr + 1)
    let w3 = bus.read_word(sp_before + 4); // array length

    assert_eq!(w0.tag(), DataType::Array);
    assert_eq!(w0.data(), array_addr.as_u32());
    assert_eq!(w1.tag(), DataType::Fixnum);
    assert_eq!(w1.data(), 250);
    assert_eq!(w2.tag(), DataType::Locative);
    assert_eq!(w2.data(), (array_addr + 1).as_u32());
    assert_eq!(w3.tag(), DataType::Fixnum);
    assert_eq!(w3.data(), 250);
}

#[test]
fn test_challenge3_setup_force_1d_array_variants() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    // Test op::SETUP_FORCE_1D_ARRAY behaves symmetrically to op::SETUP_1D_ARRAY
    cpu.reset();
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Symbol, 0x5555));
    let inst_force_sp = HalfwordInstruction::from_raw(((op::SETUP_FORCE_1D_ARRAY as u32) << 10) | (2 << 8) | 0);
    let res_force_sp = cpu.execute_instruction(inst_force_sp, Pc::default(), &mut bus);
    assert!(res_force_sp.is_err(), "SETUP_FORCE_1D_ARRAY via SP must reject Symbol");

    // Via FP mode:
    cpu.reset();
    let fp_slot = cpu.state.fp;
    bus.write_word(fp_slot, Word::new(CdrCode::Next, DataType::Symbol, 0x5555));
    let inst_force_fp = HalfwordInstruction::from_raw(((op::SETUP_FORCE_1D_ARRAY as u32) << 10) | (0 << 8) | 0);
    let res_force_fp = cpu.execute_instruction(inst_force_fp, Pc::default(), &mut bus);
    assert!(res_force_fp.is_ok(), "SETUP_FORCE_1D_ARRAY via FP pushes dummy frame");
}

// ============================================================================
// Suite 4: RAM Transparency & Concurrent PMA Writes / Zone 31 VMA Reads
// ============================================================================

#[test]
fn test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write() {
    let mut bus = SystemBus::new(RomImage::empty());

    let vma = Address(0xFA00_0100); // Zone 31 VMA (bits 31:27 = 31)
    let pma = Address(0x0200_0100); // 27-bit PMA = 0xFA00_0100 & 0x07FF_FFFF
    assert_eq!(bus.normalize_pma(vma), pma.as_u32());

    // Step 1: Software writes via Zone 31 VMA: value 0x1111_1111
    bus.write_word(vma, Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_1111));

    // Both VMA and PMA reads initially see 0x1111_1111
    assert_eq!(bus.read_word(vma).data(), 0x1111_1111);
    assert_eq!(bus.read_word(pma).data(), 0x1111_1111);

    // Step 2: DMA controller or physical hardware writes to PMA: value 0x2222_2222
    bus.write_word(pma, Word::new(CdrCode::Next, DataType::Fixnum, 0x2222_2222));

    // PMA read returns the newly written 0x2222_2222
    assert_eq!(bus.read_word(pma).data(), 0x2222_2222);

    // Step 3: Software reads back via Zone 31 VMA
    let vma_read = bus.read_word(vma);

    // EMPIRICAL BUG DEMONSTRATION:
    // In `bus.rs:102`: `self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))`
    // Because `write_word(pma)` only updated `self.ram[&0x0200_0100]`, the entry at
    // `self.ram[&0xFA00_0100]` was NOT updated!
    // Since `ram.get(&addr.as_u32())` is evaluated first, Zone 31 VMA returns STALE 0x1111_1111!
    assert_eq!(
        vma_read.data(),
        0x1111_1111,
        "Empirical finding: Zone 31 VMA read returns STALE data because PMA write did not update raw VMA key"
    );
    assert_ne!(
        vma_read.data(),
        0x2222_2222,
        "Empirical finding: Concurrent PMA write is INVISIBLE to Zone 31 VMA reader"
    );
}

#[test]
fn test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync() {
    let mut bus = SystemBus::new(RomImage::empty());

    let buffer_vma = Address(0xFA10_0000);
    let buffer_pma = Address(0x0210_0000);

    // Software zeroes buffer using Zone 31 VMA before DMA
    bus.write_word(buffer_vma, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Simulated DMA block transfer writes 4 words directly to PMA
    for i in 0..4u32 {
        bus.write_word(
            buffer_pma + i,
            Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFE_0000 | i),
        );
    }

    // Direct PMA reads confirm DMA transfer succeeded
    for i in 0..4u32 {
        assert_eq!(bus.read_word(buffer_pma + i).data(), 0xCAFE_0000 | i);
    }

    // Software reads word 0 through Zone 31 VMA
    let vma_word0 = bus.read_word(buffer_vma);

    // Proves coherence breakdown: software still reads 0 instead of DMA transfer!
    assert_eq!(
        vma_word0.data(),
        0,
        "Empirical finding: Pre-initialized Zone 31 VMA masks subsequent DMA transfer into PMA"
    );
}

#[test]
fn test_challenge4_ram_transparency_dual_key_memory_inflation() {
    let mut bus = SystemBus::new(RomImage::empty());

    let initial_entries = bus.ram.len();
    assert_eq!(initial_entries, 0);

    // Writing 10 words via Zone 31 VMA
    for i in 0..10u32 {
        let vma = Address(0xFA20_0000 | i);
        bus.write_word(vma, Word::new(CdrCode::Next, DataType::Fixnum, i));
    }

    // Each Zone 31 write inserts 2 entries: raw VMA and normalized PMA
    assert_eq!(
        bus.ram.len(),
        20,
        "Empirical finding: Dual-key storage doubles RAM map entry count from 10 to 20"
    );

    // Writing 10 words via physical PMA directly
    for i in 0..10u32 {
        let pma = Address(0x0230_0000 | i);
        bus.write_word(pma, Word::new(CdrCode::Next, DataType::Fixnum, i));
    }

    // PMA writes only insert 1 entry each
    assert_eq!(
        bus.ram.len(),
        30,
        "PMA writes insert single entry, resulting in asymmetric map state"
    );
}

// ============================================================================
// Suite 5: Authentic Boot ROM Stepping & Reset Invariants
// ============================================================================

#[test]
fn test_challenge5_authentic_fep330_stepping_and_register_integrity() {
    let Some(rom) = load_authentic_fep330_rom() else {
        eprintln!("[!] Skipping test: ivory-fep-roms/fep330/rom.dump not found");
        return;
    };
    assert_eq!(rom.word_count(), 26214);

    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(rom, hw);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // Verify initial reset vector decode:
    // rom.dump word 0o100 has 0x00f8622b -> bus byte-swapped to 0x2b62 -> PC = 0o0777425542
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    assert_eq!(cpu.state.cycle_count, 0);
    assert!(!cpu.state.halted);

    // Step 50,000 cycles without halting
    for cycle in 1..=50_000 {
        let step_res = cpu.step(&mut bus);
        assert!(step_res.is_ok(), "Step failed at cycle {}: {:?}", cycle, step_res.err());
        assert!(!cpu.state.halted, "CPU halted at cycle {}", cycle);
    }

    assert_eq!(cpu.state.cycle_count, 50_000);
    assert!(cpu.state.sp.as_u32() < 0o001000000, "SP must stay in scratch RAM");
}

#[test]
fn test_challenge5_reset_vector_byte_swap_distinction() {
    let root = get_workspace_root();
    let rom_path = root.join("ivory-fep-roms/fep330/rom.dump");
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");

    if rom_path.exists() {
        let rom = RomImage::from_dump_file(&rom_path).unwrap();
        let raw_reset = rom.read_word(Address::RESET_PC).unwrap();
        // Raw word: 0x00f8622b
        let low16 = raw_reset.data() & 0xFFFF;
        assert_eq!(low16, 0x622b, "Physical EPROM raw reset vector has low 16 bits 0x622b");

        // Swapping across 16-bit bus yields 0x2b62
        let swapped = ((low16 & 0xFF) << 8) | ((low16 >> 8) & 0xFF);
        assert_eq!(swapped, 0x2b62, "Swapped vector must be 0x2b62 (11,106 words = 0o25542)");
        let entry = Address::BOOT_ROM_START + swapped;
        assert_eq!(entry, Address(0o0777425542), "Entry PC must be 0o0777425542");
    }

    if prom_path.exists() {
        let prom = RomImage::from_dump_file(&prom_path).unwrap();
        let raw_reset = prom.read_word(Address::RESET_PC).unwrap();
        // Extracted Device-PROM: 0x00f8d13b (already canonical 32-bit word, NO bus swap!)
        let target_idx = raw_reset.data() & 0x7_FFFF;
        assert_eq!(target_idx, 0xd13b, "Extracted PROM has unswapped word offset 0xd13b (53,563)");
    }
}
