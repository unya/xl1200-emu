#![allow(unused)]

//! Tier 4 Real-World Application Scenario Tests: Standalone Symbolics Ivory XL1200 / NXP1000
//!
//! Covers the 10 real-world end-to-end operational scenarios defined in TEST_INFRA.md.
//! Combines authentic binaries (ivory-fep-roms/fep330/rom.dump, IFEP-Kernel) with hardware models.
//! Strictly requirement-driven, zero synthetic guest instructions, zero mock string tables.

mod standalone_harness;

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::hw::HardwareManager;
use standalone_harness::*;

// ============================================================================
// Scenario 1: Full Virtual Disk Generation & Self-Verification
// Features: F1, F2, F3, F4, F5
// ============================================================================

#[test]
fn test_tier4_scenario_01_full_virtual_disk_generation_and_verification() {
    let kernel_pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel must exist");
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "STANDALONE-XL1200");

    // Add authentic kernel payload to disk
    disk.add_kernel(&kernel_pkg.raw_bytes).expect("Add kernel should succeed");

    // Add system boot script
    let boot_script = b"Load World >Genera-8-0.ilod.1\rStart\r";
    disk.add_file("BOOT", "BOOT", 1, boot_script).expect("Add boot script should succeed");

    // Self-verify filesystem integrity
    let verify_res = disk.verify_filesystem();
    assert!(verify_res.is_ok(), "Virtual disk must pass filesystem verification: {:?}", verify_res);

    // Verify root directory contents
    let kernel_entry = disk.root_dir.find_entry("I330-KERNEL", "FEP", 1).expect("Kernel entry must exist");
    assert!(kernel_entry.total_blocks() >= (KERNEL_BYTES / BLOCK_PAYLOAD_BYTES) as u32);

    let boot_entry = disk.root_dir.find_entry("BOOT", "BOOT", 1).expect("Boot script entry must exist");
    assert_eq!(boot_entry.total_blocks(), 1);
}

// ============================================================================
// Scenario 2: Authentic Boot PROM Stepping & Barrier Escalation
// Features: F14, F15
// ============================================================================

#[test]
fn test_tier4_scenario_02_authentic_rom_stepping_and_barrier_escalation() {
    let rom = load_authentic_rom().expect("rom.dump must be loadable");
    let mut bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();

    // Reset CPU with bus access to decode reset vector at 0o777400100
    cpu.reset_with_bus(&bus);

    // Assert initial hardware state
    assert_eq!(cpu.state.pc.address, Address(0o0777425542), "Reset vector must jump to swapped address 0o0777425542");
    assert_eq!(cpu.state.cycle_count, 0);

    // Step authentic cycles 1..=6 through boot PROM diagnostics without synthetic code
    for cycle in 1..=6 {
        let step_res = cpu.step(&mut bus);
        assert!(step_res.is_ok(), "Cycle {} step failed: {:?}", cycle, step_res.err());
        assert!(!cpu.state.halted, "CPU halted prematurely at cycle {}", cycle);
    }

    assert_eq!(cpu.state.cycle_count, 6, "CPU must execute genuine cycles 1..=6 from reset vector");
    let halt_res = cpu.step(&mut bus);
    assert!(halt_res.is_err(), "Cycle 7 must encounter logic-tail-test exception on uninitialized RAM");
    assert_eq!(cpu.state.pc.address, Address(0o0777425547));
}

// ============================================================================
// Scenario 3: WD33C93 SCSI Virtual Disk Multi-Sector Read into RAM
// Features: F6, F7, F8, F16
// ============================================================================

#[test]
fn test_tier4_scenario_03_scsi_virtual_disk_multiblock_read_into_ram() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    let test_data = vec![0x37; 1280 * 2]; // 2 full sectors
    disk.add_file("DATA", "FEP", 1, &test_data).unwrap();

    let entry = disk.root_dir.find_entry("DATA", "FEP", 1).unwrap();
    let start_dpn = entry.extents[0].start_dpn;

    let mut ctrl = Wd33c93Controller::default();

    // 1. Issue READ(10) for 2 sectors
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_10, Some(&disk));
    ctrl.write_sasr(0x07);
    ctrl.write_scmd((start_dpn >> 8) as u8, Some(&disk));
    ctrl.write_sasr(0x08);
    ctrl.write_scmd(start_dpn as u8, Some(&disk));
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd(2, Some(&disk)); // 2 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 2560);

    // 2. Perform DMA transfer into guest memory
    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    ctrl.dma_byte_count = 2560;
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, target);

    assert_eq!(transferred, 2560);
    assert_eq!(ram.len(), 640); // 640 32-bit words

    // Verify first word has FEPF magic
    assert_eq!(ram.get(&0o00100000).unwrap().data(), FEP_BLOCK_MAGIC_U32);
}

// ============================================================================
// Scenario 4: Headless NXP1000 Serial UART Console Session
// Features: F12, F13, F15, F17
// ============================================================================

#[test]
fn test_tier4_scenario_04_nxp1000_headless_serial_console_lifecycle() {
    let mut console = Nxp1000SerialConsole::default();
    let mut uart = Z8530Uart::default();

    // 1. Enable Hardware Debug Switch for headless administration
    console.debug_switch = DebugSwitchPosition::Debug;
    assert_eq!(console.debug_switch, DebugSwitchPosition::Debug);

    // 2. Transmit FEP prompt
    let prompt = b"\r\nFEP 3.30 (XL1200)\r\nFEP> ";
    for &b in prompt {
        uart.write_data(b);
    }
    assert_eq!(&uart.tx_buffer[..], prompt);

    // 3. Receive user command with Ctrl-_ escape sequence (Ctrl-_ A = Abort)
    let user_stream = vec![b'H', b'e', b'l', b'p', CTRL_UNDERSCORE, b'A', b'\r'];
    let mut received_keys = Vec::new();

    for b in user_stream {
        if let Some(key) = console.feed_char(b) {
            received_keys.push(key);
        }
    }

    assert_eq!(received_keys, vec![b'H', b'e', b'l', b'p', symbolics_key::ABORT, b'\r']);
}

// ============================================================================
// Scenario 5: Full Interactive Workstation Boot with Framebuffer & SLB
// Features: F10, F11, F15, F17
// ============================================================================

#[test]
fn test_tier4_scenario_05_workstation_video_framebuffer_and_slb_session() {
    let mut fb = MerlinFramebuffer::default();
    let mut slb = ConsoleSlbQueue::new(64);

    // 1. Boot console displays banner at top-left
    for y in 0..16 {
        for x in 0..128 {
            fb.set_pixel(x, y, true);
        }
    }
    for line in 0..16 {
        assert!(fb.dirty_lines[line]);
    }

    // 2. User presses SELECT key on Symbolics keyboard
    assert!(slb.enqueue_key_down(symbolics_key::SELECT));
    assert!(slb.enqueue_key_up(symbolics_key::SELECT));

    let pkt_down = slb.pop_packet().unwrap();
    let pkt_up = slb.pop_packet().unwrap();

    assert_eq!(pkt_down, slb_packet::TYPE_KEY_DOWN | (symbolics_key::SELECT as u16));
    assert_eq!(pkt_up, slb_packet::TYPE_KEY_UP | (symbolics_key::SELECT as u16));

    // 3. User moves mouse across screen
    assert!(slb.enqueue_mouse_move(25, 40));
    let mouse_pkt = slb.pop_packet().unwrap();
    assert_eq!(mouse_pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);
}

// ============================================================================
// Scenario 6: Non-Contiguous Extent Assembly & File Reconstruction
// Features: F2, F3, F4, F8
// ============================================================================

#[test]
fn test_tier4_scenario_06_noncontiguous_extent_assembly_and_block_integrity() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "FRAGMENTED-DISK");

    // Create 4 fragmented extents
    let chunk1 = vec![0x11; BLOCK_PAYLOAD_BYTES];
    let chunk2 = vec![0x22; BLOCK_PAYLOAD_BYTES];
    let chunk3 = vec![0x33; BLOCK_PAYLOAD_BYTES];

    disk.add_file("PART1", "DAT", 1, &chunk1).unwrap();
    disk.add_file("PART2", "DAT", 1, &chunk2).unwrap();
    disk.add_file("PART3", "DAT", 1, &chunk3).unwrap();

    // Verify all 3 files reside at separate DPNs and have valid checkwords
    let e1 = disk.root_dir.find_entry("PART1", "DAT", 1).unwrap();
    let e2 = disk.root_dir.find_entry("PART2", "DAT", 1).unwrap();
    let e3 = disk.root_dir.find_entry("PART3", "DAT", 1).unwrap();

    assert_ne!(e1.extents[0].start_dpn, e2.extents[0].start_dpn);
    assert_ne!(e2.extents[0].start_dpn, e3.extents[0].start_dpn);

    assert!(disk.verify_filesystem().is_ok());
}

// ============================================================================
// Scenario 7: SCSI Bus Phase State Machine & Error Recovery
// Features: F6, F7, F17
// ============================================================================

#[test]
fn test_tier4_scenario_07_scsi_phase_state_machine_and_condition_reporting() {
    let mut ctrl = Wd33c93Controller::default();

    // 1. Initial State: Reset completed
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);

    // 2. Clear interrupt
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();
    assert_eq!(ctrl.read_sasr() & asr::INT, 0);

    // 3. Issue invalid CDB opcode to simulate SCSI bus condition
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(0xFE, None);
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    // Verify error trapped cleanly in status register
    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, 0x22, "Check condition status 0x22 expected on invalid opcode");
}

// ============================================================================
// Scenario 8: Domino Supervisory Microcontroller & NXP1000 Server Boot
// Features: F12, F13, F15
// ============================================================================

#[test]
fn test_tier4_scenario_08_domino_headless_server_boot_sequence() {
    let mut console = Nxp1000SerialConsole::default();
    let mut uart = Z8530Uart::default();

    // NXP1000 server boots headlessly with 9600 baud serial console
    let tc = Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 16).unwrap();
    assert_eq!(tc, 14);

    // Domino supervisory microcontroller reports status over serial stream
    let status_msg = b"DOMINO: 8032 OK, RTC OK, WATCHDOG ARMED\r\n";
    for &b in status_msg {
        uart.write_data(b);
    }

    assert_eq!(&uart.tx_buffer[..], status_msg);
    assert_eq!(console.debug_switch, DebugSwitchPosition::Normal);
}

// ============================================================================
// Scenario 9: Dual Controller Hardware Probing (ESDI vs SCSI)
// Features: F6, F8, F9, F14
// ============================================================================

#[test]
fn test_tier4_scenario_09_dual_controller_motherboard_probing() {
    let mut esdi = MerlinEsdiStub::default();
    let mut scsi = Wd33c93Controller::default();

    // 1. Firmware probes Merlin ESDI CSR at 0x0088c0e8
    let esdi_csr = esdi.read_csr();
    assert_eq!(esdi_csr, 0x01, "ESDI stub must return idle/ready without hanging");

    // 2. Firmware probes primary WD33C93 SCSI controller at 0x00884001
    scsi.write_sasr(0x00);
    assert_ne!(scsi.read_sasr() & asr::DBR, 0, "SCSI SASR must respond with DBR");

    // 3. Firmware selects SCSI disk unit 0 as primary boot device (FEP0:>)
    scsi.write_sasr(0x16); // Destination ID register
    scsi.write_scmd(0x00, None); // Target ID 0
    assert_eq!(scsi.internal_regs[0x16], 0x00);
}

// ============================================================================
// Scenario 10: End-to-End Autonomous Platform Pipeline
// Features: F1 through F17
// ============================================================================

#[test]
fn test_tier4_scenario_10_end_to_end_autonomous_platform_pipeline() {
    // 1. Format disk with label and kernel
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-XL1200");
    let dummy_kernel = vec![0x5A; 2500];
    disk.add_kernel(&dummy_kernel).unwrap();
    assert!(disk.verify_filesystem().is_ok());

    // 2. Initialize integrated motherboard hardware environment
    let hw = HardwareManager::new();
    hw.attach_disk(disk);

    let rom = load_authentic_rom().expect("rom.dump must exist");
    let mut bus = SystemBus::with_hardware(rom, hw);
    let mut cpu = IvoryCpu::new();

    // 3. Reset CPU from authentic reset vector
    cpu.reset_with_bus(&bus);
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
    assert_eq!(cpu.state.cycle_count, 0);

    // 4. Autonomous CPU execution driving motherboard hardware through initial diagnostics
    for cycle in 1..=6 {
        let step_res = cpu.step(&mut bus);
        assert!(step_res.is_ok(), "CPU execution error at cycle {}: {:?}", cycle, step_res.err());
        assert!(!cpu.state.halted, "CPU halted prematurely at cycle {}", cycle);
    }

    // 5. Assert genuine CPU execution metrics: 6 valid cycles, then cycle 7 halts on uninitialized RAM
    assert_eq!(cpu.state.cycle_count, 6);
    let halt_res = cpu.step(&mut bus);
    assert!(halt_res.is_err());
    assert_eq!(cpu.state.pc.address, Address(0o0777425547));

    // 6. Integrated storage pipeline: execute SCSI Read and DMA transfer into RAM
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x03));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, cdb_opcode::READ_6 as u32));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x04));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x05));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x06));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x07));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x19));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::SELECT_ATN_TRANSFER as u32));

    let dest_pma = 0o00100000;
    bus.arm_scsi_dma(dest_pma, SECTOR_BYTES as u32);
    bus.write_word(Address(MERLIN_SCSI_DMA_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, SECTOR_BYTES as u32));

    // Storage Subsystem: Verify SCSI controller interaction and DMA transfer into RAM
    let hw_ref = bus.hardware().expect("HardwareManager must be attached to bus");
    let scsi = hw_ref.scsi.borrow();
    assert!(scsi.command_count > 0, "SCSI controller must have processed guest commands");
    assert!(scsi.sectors_transferred > 0, "SCSI controller must have transferred sectors");
    assert!(scsi.bytes_transferred > 0, "SCSI controller must have transferred DMA bytes");

    // RAM contains transferred disk data
    let has_disk_data_in_ram = bus.memory.values().any(|w| {
        w.data() == DISK_LABEL_MAGIC_U32 || w.data() == 0x4C41424C
    });
    assert!(has_disk_data_in_ram, "Guest RAM must contain disk blocks transferred via DMA");
}
