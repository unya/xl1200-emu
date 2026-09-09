//! Adversarial Empirical Challenger Tests for UX1200 Milestone 1
//!
//! Stress-testing boundary conditions in compute_rom_base,
//! reset vector dispatch to 0o777507100, and
//! device_prom_reset_request_count monotonic incrementing.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::comm_area::{slot, EMB_COMM_AREA_ADDRESS, ResetRequest, GuestStatus};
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

fn words_to_bytes(words: &[Word]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(words.len() * 5);
    for w in words {
        let d = w.data();
        let tag_cdr = ((w.cdr() as u8) << 6) | (w.tag().as_bits() & 0x3F);
        bytes.push((d >> 24) as u8);
        bytes.push((d >> 16) as u8);
        bytes.push(tag_cdr);
        bytes.push((d >> 8) as u8);
        bytes.push(d as u8);
    }
    bytes
}

// ---------------------------------------------------------------------------
// 1. Boundary conditions in `compute_rom_base`
// ---------------------------------------------------------------------------

#[test]
fn challenge_compute_rom_base_empty_rom() {
    // 1. Literal 0-word ROM from empty byte slice
    let rom_zero = RomImage::from_bytes(vec![]).unwrap();
    assert_eq!(rom_zero.word_count(), 0);
    let bus_zero = SystemBus::new(rom_zero);

    let mac_base_0 = LifeSupportManager::compute_rom_base(&bus_zero, HostPersonality::MacIvory);
    assert_eq!(mac_base_0, LifeSupportManager::DEVICE_PROM_WORDS);
    assert_eq!(mac_base_0, 17120);

    let ux_base_0 = LifeSupportManager::compute_rom_base(&bus_zero, HostPersonality::UX1200);
    assert_eq!(ux_base_0, LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS);
    assert_eq!(ux_base_0, 18464);

    // 2. RomImage::empty() which has BOOT_ROM_WORDS (65,536) default null words
    let bus_empty = SystemBus::new(RomImage::empty());
    assert_eq!(bus_empty.rom.word_count(), Address::BOOT_ROM_WORDS);

    let mac_base = LifeSupportManager::compute_rom_base(&bus_empty, HostPersonality::MacIvory);
    assert_eq!(mac_base, LifeSupportManager::DEVICE_PROM_WORDS);
    assert_eq!(mac_base, 17120);

    let ux_base = LifeSupportManager::compute_rom_base(&bus_empty, HostPersonality::UX1200);
    assert_eq!(ux_base, LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS);
    assert_eq!(ux_base, 18464);
}

#[test]
fn challenge_compute_rom_base_exact_prom_sizes() {
    // Exact Solstice Device-PROM size: 18464 words
    let rom_solstice = RomImage::from_bytes(vec![0u8; 18464 * 5]).unwrap();
    let bus_solstice = SystemBus::new(rom_solstice);
    assert_eq!(bus_solstice.rom.word_count(), 18464);

    let base_ux = LifeSupportManager::compute_rom_base(&bus_solstice, HostPersonality::UX1200);
    assert_eq!(base_ux, 18464);
    let base_mac = LifeSupportManager::compute_rom_base(&bus_solstice, HostPersonality::MacIvory);
    assert_eq!(base_mac, 18464);

    // Exact MacIvory Device-PROM size: 17120 words
    let rom_mac = RomImage::from_bytes(vec![0u8; 17120 * 5]).unwrap();
    let bus_mac = SystemBus::new(rom_mac);
    assert_eq!(bus_mac.rom.word_count(), 17120);

    let base_ux2 = LifeSupportManager::compute_rom_base(&bus_mac, HostPersonality::UX1200);
    assert_eq!(base_ux2, 17120);
    let base_mac2 = LifeSupportManager::compute_rom_base(&bus_mac, HostPersonality::MacIvory);
    assert_eq!(base_mac2, 17120);
}

#[test]
fn challenge_compute_rom_base_unexpected_word_counts() {
    // 1 word boundary
    let rom_1 = RomImage::from_bytes(vec![0u8; 5]).unwrap();
    let bus_1 = SystemBus::new(rom_1);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_1, HostPersonality::UX1200), 1);

    // Odd arbitrary word count: 321 words
    let rom_321 = RomImage::from_bytes(vec![0u8; 321 * 5]).unwrap();
    let bus_321 = SystemBus::new(rom_321);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_321, HostPersonality::UX1200), 321);

    // Standalone EPROM size: 26214 words (fep330/rom.dump)
    let rom_26214 = RomImage::from_bytes(vec![0u8; 26214 * 5]).unwrap();
    let bus_26214 = SystemBus::new(rom_26214);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_26214, HostPersonality::UX1200), 26214);

    // Upper boundary: BOOT_ROM_WORDS - 1 = 65535
    let rom_65535 = RomImage::from_bytes(vec![0u8; 65535 * 5]).unwrap();
    let bus_65535 = SystemBus::new(rom_65535);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_65535, HostPersonality::UX1200), 65535);

    // Upper boundary: BOOT_ROM_WORDS = 65536
    // Since count is not < BOOT_ROM_WORDS, it falls back to personality default
    let rom_65536 = RomImage::from_bytes(vec![0u8; 65536 * 5]).unwrap();
    let bus_65536 = SystemBus::new(rom_65536);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_65536, HostPersonality::UX1200), 18464);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_65536, HostPersonality::MacIvory), 17120);

    // Excessive word count: 70000 words
    let rom_70000 = RomImage::from_bytes(vec![0u8; 70000 * 5]).unwrap();
    let bus_70000 = SystemBus::new(rom_70000);
    assert_eq!(LifeSupportManager::compute_rom_base(&bus_70000, HostPersonality::UX1200), 18464);
}

#[test]
fn challenge_boundary_kernel_mapping_no_prom_corruption() {
    // Construct simulated 18,464-word Solstice Device-PROM
    // Fill with distinct marker pattern: word i = 0xAA00_0000 | i
    let mut prom_words = Vec::with_capacity(18464);
    for i in 0..18464u32 {
        prom_words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0xAA00_0000 | i));
    }
    let prom_bytes = words_to_bytes(&prom_words);
    let prom_image = RomImage::from_bytes(prom_bytes).unwrap();
    let mut bus = SystemBus::new(prom_image);

    // Create 100 kernel words with pattern: word j = 0xBB00_0000 | j
    let mut kernel_words = Vec::with_capacity(100);
    for j in 0..100u32 {
        kernel_words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0xBB00_0000 | j));
    }
    let kernel_bytes = words_to_bytes(&kernel_words);
    let kernel_image = RomImage::from_bytes(kernel_bytes).unwrap();

    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    ls.load_kernel_rom(&mut bus, &kernel_image);

    // Check last word of PROM: index 18463 at 0o777444037
    let prom_last_addr = Address::BOOT_ROM_START + 18463;
    assert_eq!(prom_last_addr, Address(0o777444037));
    assert_eq!(bus.read_word(prom_last_addr).data(), 0xAA00_0000 | 18463, "Last PROM word must not be overwritten");

    // Check first word of Kernel: index 0 at 0o777444040
    let kernel_first_addr = Address::BOOT_ROM_START + 18464;
    assert_eq!(kernel_first_addr, Address(LifeSupportManager::UX1200_KERNEL_RAM_START));
    assert_eq!(kernel_first_addr, Address(0o777444040));
    assert_eq!(bus.read_word(kernel_first_addr).data(), 0xBB00_0000, "First kernel word must be at UX1200_KERNEL_RAM_START");

    // Check last word of this 100-word kernel: index 99 at 0o777444040 + 99
    let kernel_last_addr = kernel_first_addr + 99;
    assert_eq!(bus.read_word(kernel_last_addr).data(), 0xBB00_0000 | 99);
}

// ---------------------------------------------------------------------------
// 2. Reset vector dispatch & CPU stepping from 0o777507100
// ---------------------------------------------------------------------------

#[test]
fn challenge_reset_vector_dispatch_and_stepping_at_reset_pc() {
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

    // Initial PC set organically by reset_with_bus to authentic Solstice UX1200 table in IFEP-Kernel
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Step from authentic reset PC (10 cycles through Truncate)
    for cycle in 1..=10 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} from authentic reset PC failed: {:?}", cycle, step_res.err());
    }
    assert_eq!(dbg.cpu.state.cycle_count, 10);
    assert!(!dbg.cpu.state.halted);

    // Also verify that un-relocated address 0o777507100 (Kernel[17952]) would fail if entered on empty stack
    let mut dbg_cca = Debugger::new(SystemBus::new(RomImage::from_dump_file(&prom_path).unwrap()));
    dbg_cca.life_support = Some(LifeSupportManager::init(&mut dbg_cca.bus, HostPersonality::UX1200, Some(&kernel_path), None, None, 0));
    dbg_cca.cpu.state.pc = Pc::new(Address(0o777507100), Phase::Even);
    let step_res = dbg_cca.step_instruction();
    assert!(step_res.is_err(), "Stepping from 0o777507100 on empty stack must fail");
    let err_msg = step_res.unwrap_err();
    assert!(err_msg.contains("NumericTypeException: division operands must be Fixnum"), "Unexpected error: {}", err_msg);
}

#[test]
fn challenge_stepping_from_function_entry_17955() {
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

    // Test stepping from word 17,955 (0o777507103), the authentic EntryRestAccepted instruction
    dbg.cpu.state.control = 24; // Min args required by function entry header
    dbg.cpu.state.pc = Pc::new(Address(0o777507103), Phase::Even);
    println!("Word at 0o777507103: {:?}", dbg.bus.read_word(Address(0o777507103)));
    let step_res = dbg.step_instruction();
    println!("Step 1 from EntryRestAccepted (0o777507103): {:?}", step_res);
    assert!(step_res.is_ok(), "EntryRestAccepted must execute cleanly: {:?}", step_res.err());
    println!("PC after EntryRestAccepted: {:?}", dbg.cpu.state.pc);
}

#[test]
fn challenge_stepping_from_table_36416_worker_override() {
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

    // This reproduces what the worker wrote in test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping:
    // It overrides PC to 0o777553140 (word 36,416 in IFEP-Kernel)
    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);
    for cycle in 1..=8 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 8);
    assert_ne!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert!(!dbg.cpu.state.halted);
}

// ---------------------------------------------------------------------------
// 3. Monotonicity of device_prom_reset_request_count & isolation
// ---------------------------------------------------------------------------

#[test]
fn challenge_device_prom_reset_request_count_monotonicity_and_isolation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    ls.kernel_rom_words = vec![Word::new(CdrCode::Next, DataType::Fixnum, 0x49465020); 16384];
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let count_slot = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;

    // Adjacent slots to verify isolation:
    // Slot 194 is adjacent predecessor
    // Slot 196 is adjacent successor
    let slot_194 = comm_base + 194;
    let slot_196 = comm_base + 196;
    let sentinel_194 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
    let sentinel_196 = Word::new(CdrCode::Next, DataType::Fixnum, 0x8765_4321);
    bus.write_word(slot_194, sentinel_194);
    bus.write_word(slot_196, sentinel_196);

    assert_eq!(bus.read_word(count_slot).data(), 0);

    // Repeatedly trigger BootReset and DevicePROMReset 100 times
    let mut expected_count = 0u32;
    for iteration in 0..50 {
        // 1. BootReset
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32));
        ls.poll(&mut bus);
        expected_count += 1;
        assert_eq!(bus.read_word(count_slot).data(), expected_count, "BootReset iteration {} count mismatch", iteration);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "Reset request must be cleared");

        // 2. DevicePROMReset
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
        ls.poll(&mut bus);
        expected_count += 1;
        assert_eq!(bus.read_word(count_slot).data(), expected_count, "DevicePROMReset iteration {} count mismatch", iteration);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "Reset request must be cleared");

        // Verify adjacent memory slots were NOT corrupted
        assert_eq!(bus.read_word(slot_194), sentinel_194, "Slot 194 corrupted at iteration {}", iteration);
        assert_eq!(bus.read_word(slot_196), sentinel_196, "Slot 196 corrupted at iteration {}", iteration);
    }

    assert_eq!(bus.read_word(count_slot).data(), 100);

    // 3. FEPReset should NOT increment device_prom_reset_request_count
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(count_slot).data(), 100, "FEPReset must NOT increment device_prom_reset_request_count");
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32);

    // 4. Wrapping behavior: if count is at u32::MAX, wrapping_add wraps safely to 0
    bus.write_word(count_slot, Word::new(CdrCode::Next, DataType::Fixnum, u32::MAX));
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(count_slot).data(), 0, "u32::MAX + 1 must wrap to 0 without panic");
    assert_eq!(bus.read_word(slot_194), sentinel_194, "Slot 194 corrupted after wrap");
    assert_eq!(bus.read_word(slot_196), sentinel_196, "Slot 196 corrupted after wrap");
}
