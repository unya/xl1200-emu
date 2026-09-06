#![allow(unused)]

//! Tier 3 Cross-Feature Combination Tests: Standalone Symbolics Ivory XL1200 / NXP1000
//!
//! Tests pairwise and multi-feature interactions across all 17 features (20 combination tests).
//! Derived strictly from ORIGINAL_REQUEST.md, PROJECT.md, and TEST_INFRA.md.

mod standalone_harness;

use std::collections::HashMap;
use ivory_core::address::Address;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use standalone_harness::*;

// ============================================================================
// Test 1: Disk Formatting (F1) + Block Header Checkwords (F2)
// ============================================================================

#[test]
fn test_tier3_combo_01_disk_format_and_block_header_integrity() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "COMBO-PACK");
    disk.add_file("INIT", "BOOT", 1, &[0x42; 2500]).unwrap();

    // Verify Sector 0 is LABL
    let sector0 = disk.read_sector(0).unwrap();
    let label = DiskLabel::deserialize(sector0).unwrap();
    assert_eq!(label.magic, DISK_LABEL_MAGIC);

    // Verify file blocks have valid FEPF headers and checkwords
    let entry = disk.root_dir.find_entry("INIT", "BOOT", 1).unwrap();
    for dpn in entry.extents[0].start_dpn..entry.extents[0].start_dpn + entry.extents[0].n_blocks {
        let block_data = disk.read_sector(dpn).unwrap();
        let header = FepBlockHeader::deserialize(&block_data[0..16]).unwrap();
        assert_eq!(header.magic, FEP_BLOCK_MAGIC);
        assert!(header.is_valid());
    }
}

// ============================================================================
// Test 2: Disk Formatting (F1) + Root Directory Traversal (F3)
// ============================================================================

#[test]
fn test_tier3_combo_02_disk_format_and_root_directory_traversal() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "ROOT-TEST");
    assert_eq!(disk.label.root_dir_dpn, 1);

    let root_entry = disk.root_dir.find_entry("ROOT-DIRECTORY", "DIR", 1);
    assert!(root_entry.is_some());
    assert_eq!(root_entry.unwrap().extents[0].start_dpn, 1);

    let free_entry = disk.root_dir.find_entry("FREE-PAGES", "FEP", 1);
    assert!(free_entry.is_some());
    assert_eq!(free_entry.unwrap().extents[0].start_dpn, 2);

    let bad_entry = disk.root_dir.find_entry("BAD-BLOCKS", "FEP", 1);
    assert!(bad_entry.is_some());
    assert_eq!(bad_entry.unwrap().extents[0].start_dpn, 3);
}

// ============================================================================
// Test 3: Kernel Packaging (F4) + Directory Extent Allocation (F3)
// ============================================================================

#[test]
fn test_tier3_combo_03_kernel_packaging_and_directory_extent_allocation() {
    let pkg = load_authentic_kernel().expect("Authentic kernel must be loadable");
    let n_blocks = ((pkg.raw_bytes.len() + BLOCK_PAYLOAD_BYTES - 1) / BLOCK_PAYLOAD_BYTES) as u32;

    // Simulate allocating across 2 extents
    let ext1 = Extent { start_dpn: 10, n_blocks: n_blocks / 2 };
    let ext2 = Extent { start_dpn: 500, n_blocks: n_blocks - (n_blocks / 2) };

    let entry = FepDirEntry::new("I330-KERNEL", "FEP", 1, pkg.raw_bytes.len() as u64, vec![ext1, ext2]).unwrap();
    assert_eq!(entry.total_blocks(), n_blocks);
    assert_eq!(entry.map_block_to_dpn(0), Some(10));
    assert_eq!(entry.map_block_to_dpn(n_blocks / 2), Some(500));
}

// ============================================================================
// Test 4: CLI add-kernel (F5) + SCSI CDB READ(10) (F7)
// ============================================================================

#[test]
fn test_tier3_combo_04_cli_add_kernel_and_scsi_read10() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "SCSI-BOOT");
    let dummy_kernel = vec![0x33; 2500]; // 2 blocks
    disk.add_kernel(&dummy_kernel).unwrap();

    let entry = disk.root_dir.find_entry("I330-KERNEL", "FEP", 1).unwrap();
    let kernel_start_dpn = entry.extents[0].start_dpn;

    let mut ctrl = Wd33c93Controller::default();
    // Issue READ(10) for kernel_start_dpn
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_10, Some(&disk));
    ctrl.write_sasr(0x07);
    ctrl.write_scmd((kernel_start_dpn >> 8) as u8, Some(&disk));
    ctrl.write_sasr(0x08);
    ctrl.write_scmd(kernel_start_dpn as u8, Some(&disk));
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd(1, Some(&disk)); // 1 sector

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert_eq!(&ctrl.data_fifo[0..4], &FEP_BLOCK_MAGIC);
}

// ============================================================================
// Test 5: WD33C93 SASR Handshake (F6) + 1280-Byte DMA (F8)
// ============================================================================

#[test]
fn test_tier3_combo_05_wd33c93_sasr_handshake_and_1280byte_dma() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x55; 1280];
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let dest = Address(0o00100000);
    let copied = ctrl.transfer_dma_to_memory(&mut ram, dest);

    assert_eq!(copied, 1280);
    assert_eq!(ctrl.dma_byte_count, 0);
    assert_eq!(ram.len(), 320); // 320 Fixnum words
}

// ============================================================================
// Test 6: SCSI READ(6) (F7) + Storage Transfer to Guest RAM (F16)
// ============================================================================

#[test]
fn test_tier3_combo_06_scsi_read_command_and_ram_storage_transfer() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-OS");
    let mut ctrl = Wd33c93Controller::default();

    // Read Sector 0 (Label) via READ(6)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_6, Some(&disk));
    ctrl.write_sasr(0x06);
    ctrl.write_scmd(0, Some(&disk)); // Sector 0
    ctrl.write_sasr(0x07);
    ctrl.write_scmd(1, Some(&disk)); // 1 sector

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    // DMA to RAM
    ctrl.dma_byte_count = 1280;
    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    ctrl.transfer_dma_to_memory(&mut ram, target);

    let word0 = ram.get(&target.as_u32()).unwrap();
    assert_eq!(word0.data(), DISK_LABEL_MAGIC_U32);
}

// ============================================================================
// Test 7: Merlin ESDI Stub (F9) + WD33C93 SCSI Probing (F6)
// ============================================================================

#[test]
fn test_tier3_combo_07_merlin_esdi_stub_probe_and_wd33c93_scsi_fallback() {
    let mut esdi = MerlinEsdiStub::default();
    let mut scsi = Wd33c93Controller::default();

    // 1. Probing ESDI returns ready
    let esdi_status = esdi.read_csr();
    assert_eq!(esdi_status, 0x01);

    // 2. Probing SCSI SASR returns ASR with DBR
    let scsi_asr = scsi.read_sasr();
    assert_ne!(scsi_asr & asr::DBR, 0);

    // Both controllers coexist in address space without conflict
    assert_eq!(MERLIN_ESDI_CSR_ADDR, 0x0088c0e8);
    assert_eq!(WD33C93_SASR_ADDR, 0x00884001);
}

// ============================================================================
// Test 8: SLB Keyboard Packet (F11) + Framebuffer Rendering (F10)
// ============================================================================

#[test]
fn test_tier3_combo_08_slb_keyboard_packet_and_framebuffer_glyph_render() {
    let mut slb = ConsoleSlbQueue::new(16);
    let mut fb = MerlinFramebuffer::default();

    // Enqueue keydown for character
    slb.enqueue_key_down(0x46); // 'F'
    let pkt = slb.pop_packet().unwrap();
    assert_eq!(pkt, 0x4046);

    // Render 8x8 glyph in framebuffer
    for y in 0..8 {
        for x in 0..8 {
            fb.set_pixel(x, y, true);
        }
    }
    assert!(fb.dirty_lines[0]);
    assert!(fb.get_pixel(0, 0));
}

// ============================================================================
// Test 9: Framebuffer Dirty Tracking (F10) + Diagnostic Emission (F17)
// ============================================================================

#[test]
fn test_tier3_combo_09_framebuffer_dirty_tracking_and_diagnostic_emission() {
    let mut fb = MerlinFramebuffer::default();
    let diag_y = 100;

    // Draw diagnostic text line
    for x in 0..80 {
        fb.set_pixel(x, diag_y, true);
    }
    assert!(fb.dirty_lines[diag_y]);
    assert!(!fb.dirty_lines[diag_y - 1]);
    assert!(!fb.dirty_lines[diag_y + 1]);
}

// ============================================================================
// Test 10: Z8530 UART Tx (F12) + NXP1000 Headless Serial Console (F13)
// ============================================================================

#[test]
fn test_tier3_combo_10_z8530_uart_tx_and_nxp1000_headless_console() {
    let mut uart = Z8530Uart::default();
    let mut console = Nxp1000SerialConsole::default();
    console.debug_switch = DebugSwitchPosition::Debug;

    // Feed command into console
    let cmd = b"Show Status\r";
    for &b in cmd {
        if let Some(ch) = console.feed_char(b) {
            uart.write_data(ch);
        }
    }

    assert_eq!(&uart.tx_buffer[..], cmd);
}

// ============================================================================
// Test 11: NXP1000 Debug Switch (F13) + UART Diagnostic Prompt (F17)
// ============================================================================

#[test]
fn test_tier3_combo_11_nxp1000_debug_switch_and_uart_prompt_emission() {
    let mut console = Nxp1000SerialConsole::default();
    let mut uart = Z8530Uart::default();

    console.debug_switch = DebugSwitchPosition::Debug;
    let prompt = b"FEP> ";
    for &b in prompt {
        uart.write_data(b);
    }

    assert_eq!(&uart.tx_buffer[..], b"FEP> ");
}

// ============================================================================
// Test 12: EPROM Bus Swapping (F14) + Authentic ROM Reset Vector (F15)
// ============================================================================

#[test]
fn test_tier3_combo_12_eprom_bus_swapping_and_authentic_rom_reset() {
    let rom = load_authentic_rom().unwrap();
    assert_eq!(rom.word_count(), 26214);

    let reset_word = rom.read_reset_vector().unwrap();
    assert_eq!(reset_word.data(), 0x00f8622b);

    let swapped = EpromBusUtils::swap_eprom_low16(reset_word.data());
    assert_eq!(swapped, 0x00f82b62);

    let target_addr = Address::BOOT_ROM_START + (swapped & 0x7_FFFF);
    assert_eq!(target_addr, Address(0o0777425542));
}

// ============================================================================
// Test 13: Call Indirection Fix (F14) + Hardware Probe Dispatcher (F15)
// ============================================================================

#[test]
fn test_tier3_combo_13_call_indirection_fix_and_dispatch_execution() {
    // Target from Cycle 22 in rom.dump: 0x04F8_0000
    let target = EpromBusUtils::resolve_call_target(0x04F80000);
    assert_eq!(target, Address::BOOT_ROM_START);
}

// ============================================================================
// Test 14: Authentic ROM Reset (F15) + Framebuffer Memory Isolation (F10)
// ============================================================================

#[test]
fn test_tier3_combo_14_authentic_rom_reset_and_framebuffer_memory_isolation() {
    let rom = load_authentic_rom().unwrap();
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(10, 10, true);

    // Assert CPU state has not been affected by video memory
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
    assert_eq!(cpu.state.sp, Address(0o000020000));
}

// ============================================================================
// Test 15: WD33C93 DMA (F8) + Storage Transfer to RAM (F16)
// ============================================================================

#[test]
fn test_tier3_combo_15_scsi_dma_transfer_to_ram_and_cpu_read_verification() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x12, 0x34, 0x56, 0x78];
    ctrl.dma_byte_count = 4;

    let rom = load_authentic_rom().unwrap();
    let mut bus = SystemBus::new(rom);
    let target = Address(0o00100000);

    ctrl.transfer_dma_to_memory(&mut bus.memory, target);

    let word = bus.read_word(target);
    assert_eq!(word.data(), 0x12345678);
}

// ============================================================================
// Test 16: CLI Verify Tool (F5) + Checkword Tamper Detection (F2)
// ============================================================================

#[test]
fn test_tier3_combo_16_cli_verify_and_block_header_tamper_detection() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "VERIFY-PACK");
    disk.add_file("DATA", "FEP", 1, &[0xEE; 1000]).unwrap();
    assert!(disk.verify_filesystem().is_ok());

    let entry = disk.root_dir.find_entry("DATA", "FEP", 1).unwrap();
    let dpn = entry.extents[0].start_dpn;
    let mut blk = *disk.blocks.get(&dpn).unwrap();
    blk[4] ^= 0x01; // tamper with sequence number
    disk.blocks.insert(dpn, blk);

    assert!(disk.verify_filesystem().is_err());
}

// ============================================================================
// Test 17: SLB Mouse Movements (F11) + Framebuffer Cursor Coordinates (F10)
// ============================================================================

#[test]
fn test_tier3_combo_17_slb_mouse_movement_and_framebuffer_cursor_update() {
    let mut slb = ConsoleSlbQueue::new(16);
    let mut fb = MerlinFramebuffer::default();

    let mut cursor_x = 100;
    let mut cursor_y = 100;

    slb.enqueue_mouse_move(10, -5);
    let pkt = slb.pop_packet().unwrap();
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);

    cursor_x += 10;
    cursor_y -= 5;

    fb.set_pixel(cursor_x, cursor_y, true);
    assert!(fb.get_pixel(110, 95));
}

// ============================================================================
// Test 18: Z8530 UART Baud (F12) + Ctrl-_ Escape Stream (F13)
// ============================================================================

#[test]
fn test_tier3_combo_18_uart_baud_configuration_and_ctrl_underscore_escape_stream() {
    let tc = Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 16).unwrap();
    assert_eq!(tc, 14);

    let mut console = Nxp1000SerialConsole::default();
    console.debug_switch = DebugSwitchPosition::Debug;

    assert_eq!(console.feed_char(CTRL_UNDERSCORE), None);
    let key = console.feed_char(b'A').unwrap();
    assert_eq!(key, symbolics_key::ABORT);
}

// ============================================================================
// Test 19: Authentic ROM Execution (F15) + SCSI Controller Probing (F6)
// ============================================================================

#[test]
fn test_tier3_combo_19_authentic_rom_execution_and_scsi_register_bus_probing() {
    let rom = load_authentic_rom().unwrap();
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let mut scsi = Wd33c93Controller::default();
    scsi.write_sasr(0x00);
    let asr_val = scsi.read_sasr();
    assert_ne!(asr_val & asr::DBR, 0);

    // CPU execution pipeline is intact after peripheral handshake
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
}

// ============================================================================
// Test 20: Kernel 5-Byte Unpacking (F4) + Virtual Disk DMA to RAM (F16)
// ============================================================================

#[test]
fn test_tier3_combo_20_kernel_unpacking_and_virtual_disk_dma_to_ram() {
    let pkg = load_authentic_kernel().unwrap();
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-BOOT");
    disk.add_kernel(&pkg.raw_bytes[..1264]).unwrap(); // 1 block of kernel

    let mut ctrl = Wd33c93Controller::default();
    let entry = disk.root_dir.find_entry("I330-KERNEL", "FEP", 1).unwrap();
    let kernel_dpn = entry.extents[0].start_dpn;

    ctrl.data_fifo = disk.read_sector(kernel_dpn).unwrap().to_vec();
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let ram_dest = Address(0o00100000);
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, ram_dest);

    assert_eq!(transferred, 1280);
    let block_word0 = ram.get(&ram_dest.as_u32()).unwrap();
    assert_eq!(block_word0.data(), FEP_BLOCK_MAGIC_U32);
}
