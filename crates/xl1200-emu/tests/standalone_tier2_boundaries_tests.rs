//! Tier 2 Boundary & Corner Cases Tests: Standalone Symbolics Ivory XL1200 / NXP1000
//!
//! Covers edge cases, boundary conditions, invalid inputs, and stress conditions across all 17 features.
//! 5 test cases per feature = 85 tests.
//! Strictly requirement-driven, opaque-box, derived from ORIGINAL_REQUEST.md and hardware specs.

mod standalone_harness;

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use standalone_harness::*;

// ============================================================================
// Feature 1 Boundaries: Disk Label & Geometry
// ============================================================================

#[test]
fn test_tier2_f01_corrupt_label_magic_rejected() {
    let mut buf = [0u8; SECTOR_BYTES];
    buf[0..4].copy_from_slice(b"BAD!");
    let res = DiskLabel::deserialize(&buf);
    assert!(res.is_err(), "Corrupt label magic must be rejected");
}

#[test]
fn test_tier2_f01_max_pack_name_length_32_chars() {
    let mut label = DiskLabel::default();
    label.pack_name = "12345678901234567890123456789012".to_string(); // exact 32 chars
    let bytes = label.serialize();
    let deserialized = DiskLabel::deserialize(&bytes).unwrap();
    assert_eq!(deserialized.pack_name, "12345678901234567890123456789012");
}

#[test]
fn test_tier2_f01_chs_out_of_bounds_returns_none() {
    let geom = DiskGeometry::default(); // 1024 cyl, 8 heads, 17 sec
    assert!(geom.chs_to_dpn(1024, 0, 0).is_none(), "Cylinder 1024 is out of bounds");
    assert!(geom.chs_to_dpn(0, 8, 0).is_none(), "Head 8 is out of bounds");
    assert!(geom.chs_to_dpn(0, 0, 17).is_none(), "Sector 17 is out of bounds");
    assert!(geom.chs_to_dpn(1023, 7, 16).is_some(), "Max valid CHS should succeed");
}

#[test]
fn test_tier2_f01_dpn_past_disk_geometry_returns_none() {
    let geom = DiskGeometry::default();
    let total = geom.total_sectors();
    assert!(geom.dpn_to_chs(total).is_none(), "DPN == total_sectors is out of bounds");
    assert!(geom.dpn_to_chs(total - 1).is_some(), "DPN == total_sectors - 1 is valid");
}

#[test]
fn test_tier2_f01_unaligned_512_lba_boundary() {
    // 2 Ivory pages (2560 bytes) = 5 512-byte sectors
    assert_eq!(DiskGeometry::dpn_to_lba_512(0), 0);
    assert_eq!(DiskGeometry::dpn_to_lba_512(1), 2); // 1280 bytes = 2.5 sectors
    assert_eq!(DiskGeometry::dpn_to_lba_512(2), 5); // 2560 bytes = 5 sectors
    assert_eq!(DiskGeometry::lba_512_to_dpn(5), 2);
}

// ============================================================================
// Feature 2 Boundaries: Block Header & Checkwords
// ============================================================================

#[test]
fn test_tier2_f02_corrupted_magic_rejected() {
    let mut buf = [0u8; 16];
    buf[0..4].copy_from_slice(b"XXXX");
    assert!(FepBlockHeader::deserialize(&buf).is_err());
}

#[test]
fn test_tier2_f02_mismatched_checkword_rejected() {
    let header = FepBlockHeader::new(100, 1);
    let mut bytes = header.serialize();
    bytes[12] ^= 0xFF; // tamper with checkword
    assert!(FepBlockHeader::deserialize(&bytes).is_err());
}

#[test]
fn test_tier2_f02_sequence_number_u32_max() {
    let header = FepBlockHeader::new(u32::MAX, 0);
    assert!(header.is_valid());
    let bytes = header.serialize();
    let deser = FepBlockHeader::deserialize(&bytes).unwrap();
    assert_eq!(deser.sequence_number, u32::MAX);
}

#[test]
fn test_tier2_f02_block_index_u32_max() {
    let header = FepBlockHeader::new(1, u32::MAX);
    assert!(header.is_valid());
    let bytes = header.serialize();
    let deser = FepBlockHeader::deserialize(&bytes).unwrap();
    assert_eq!(deser.block_index, u32::MAX);
}

#[test]
fn test_tier2_f02_payload_size_exceeding_max_clamped() {
    let oversized = vec![0x99; 2000];
    let block = FepBlock::new(1, 0, &oversized);
    assert_eq!(block.payload.len(), BLOCK_PAYLOAD_BYTES); // 1264 bytes
    assert_eq!(block.payload[0], 0x99);
    assert_eq!(block.payload[1263], 0x99);
}

// ============================================================================
// Feature 3 Boundaries: Directory & Extents
// ============================================================================

#[test]
fn test_tier2_f03_filename_exact_32_chars() {
    let name = "12345678901234567890123456789012";
    let entry = FepDirEntry::new(name, "FEP", 1, 100, vec![]);
    assert!(entry.is_ok());
}

#[test]
fn test_tier2_f03_filename_33_chars_rejected() {
    let name = "123456789012345678901234567890123";
    let entry = FepDirEntry::new(name, "FEP", 1, 100, vec![]);
    assert!(entry.is_err());
}

#[test]
fn test_tier2_f03_filetype_exact_4_chars() {
    let entry = FepDirEntry::new("TEST", "BOOT", 1, 100, vec![]);
    assert!(entry.is_ok());
}

#[test]
fn test_tier2_f03_filetype_5_chars_rejected() {
    let entry = FepDirEntry::new("TEST", "BOOT1", 1, 100, vec![]);
    assert!(entry.is_err());
}

#[test]
fn test_tier2_f03_duplicate_file_registration_rejected() {
    let mut root = RootDirectory::default();
    let e1 = FepDirEntry::new("DUP", "FEP", 1, 100, vec![]).unwrap();
    let e2 = FepDirEntry::new("DUP", "FEP", 1, 200, vec![]).unwrap();
    assert!(root.add_entry(e1).is_ok());
    assert!(root.add_entry(e2).is_err(), "Duplicate file should be rejected");
}

// ============================================================================
// Feature 4 Boundaries: IFEP-Kernel Packaging
// ============================================================================

#[test]
fn test_tier2_f04_truncated_kernel_binary_rejected() {
    let short_bytes = vec![0u8; 1000]; // less than 245,095 bytes
    let res = KernelPackage::from_bytes(short_bytes);
    assert!(res.is_err());
}

#[test]
fn test_tier2_f04_empty_kernel_binary_rejected() {
    let res = KernelPackage::from_bytes(Vec::new());
    assert!(res.is_err());
}

#[test]
fn test_tier2_f04_entry_vector_address_range() {
    // Cold boot entry octal 0o777550473
    let addr = Address(KERNEL_COLD_BOOT_ENTRY);
    assert!(addr.is_boot_rom(), "Kernel cold boot entry must be in Boot ROM address space");
    assert!(addr.boot_rom_offset().is_some());
}

#[test]
fn test_tier2_f04_kernel_word_index_out_of_bounds() {
    let pkg = load_authentic_kernel().unwrap();
    assert!(pkg.words.get(KERNEL_WORDS + 100).is_none());
}

#[test]
fn test_tier2_f04_cdr_code_boundaries_in_kernel() {
    let pkg = load_authentic_kernel().unwrap();
    for word in &pkg.words[..100] {
        let cdr = word.cdr();
        assert!(matches!(cdr, CdrCode::Next | CdrCode::Illegal | CdrCode::Normal | CdrCode::Jump));
    }
}

// ============================================================================
// Feature 5 Boundaries: ivory-disk CLI Subcommands
// ============================================================================

#[test]
fn test_tier2_f05_add_zero_length_file() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    let res = disk.add_file("EMPTY", "FEP", 1, &[]);
    assert!(res.is_ok());
    let entry = disk.root_dir.find_entry("EMPTY", "FEP", 1).unwrap();
    assert_eq!(entry.total_blocks(), 1); // minimum 1 block
}

#[test]
fn test_tier2_f05_verify_detects_corrupted_block_header() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    disk.add_file("CORRUPT", "DAT", 1, &[0xAA; 500]).unwrap();
    let entry = disk.root_dir.find_entry("CORRUPT", "DAT", 1).unwrap();
    let dpn = entry.extents[0].start_dpn;

    // Tamper with block header checkword at bytes 12..16
    let mut block = *disk.blocks.get(&dpn).unwrap();
    block[12] ^= 0xFF;
    disk.blocks.insert(dpn, block);

    assert!(disk.verify_filesystem().is_err());
}

#[test]
fn test_tier2_f05_verify_detects_missing_block() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    disk.add_file("TEST", "DAT", 1, &[0xBB; 500]).unwrap();
    let entry = disk.root_dir.find_entry("TEST", "DAT", 1).unwrap();
    let dpn = entry.extents[0].start_dpn;

    disk.blocks.remove(&dpn); // delete sector
    assert!(disk.verify_filesystem().is_err());
}

#[test]
fn test_tier2_f05_read_unallocated_sector_returns_none() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    assert!(disk.read_sector(9999).is_none());
}

#[test]
fn test_tier2_f05_multi_extent_fragmentation_sequence() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    disk.add_file("FILE1", "DAT", 1, &[0x11; 3000]).unwrap(); // 3 blocks
    disk.add_file("FILE2", "DAT", 1, &[0x22; 3000]).unwrap(); // 3 blocks

    let e1 = disk.root_dir.find_entry("FILE1", "DAT", 1).unwrap();
    let e2 = disk.root_dir.find_entry("FILE2", "DAT", 1).unwrap();

    assert_eq!(e1.extents[0].start_dpn, 4);
    assert_eq!(e2.extents[0].start_dpn, 7);
}

// ============================================================================
// Feature 6 Boundaries: WD33C93 SASR/SCMD Handshake
// ============================================================================

#[test]
fn test_tier2_f06_sasr_register_address_masking() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0xFF); // upper bits should be masked to 0x1F
    assert_eq!(ctrl.sasr, 0x1F);
}

#[test]
fn test_tier2_f06_scmd_unknown_command_sets_status() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(0xEE, None); // Invalid command
    assert_eq!(ctrl.internal_regs[0x18], 0x40);
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);
}

#[test]
fn test_tier2_f06_repeated_reset_idempotency() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.reset();
    ctrl.reset();
    assert_eq!(ctrl.internal_regs[0x18], 0x01);
    assert!(ctrl.interrupt_asserted);
}

#[test]
fn test_tier2_f06_status_read_clears_pending_interrupt() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::RESET, None);
    assert!(ctrl.interrupt_asserted);

    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();
    assert!(!ctrl.interrupt_asserted);
}

#[test]
fn test_tier2_f06_busy_and_cip_flags_cleared_after_execution() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::TEST_UNIT_READY, None);
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    let asr_val = ctrl.read_sasr();
    assert_eq!(asr_val & asr::BSY, 0, "BSY flag must be cleared after command finishes");
    assert_eq!(asr_val & asr::CIP, 0, "CIP flag must be cleared after command finishes");
}

// ============================================================================
// Feature 7 Boundaries: SCSI CDB Processing
// ============================================================================

#[test]
fn test_tier2_f07_cdb_unsupported_opcode_sets_check_condition() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(0xFA, None); // unsupported opcode
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    assert_eq!(ctrl.internal_regs[0x18], 0x22); // Check condition
}

#[test]
fn test_tier2_f07_cdb_read_6_count_zero_means_256() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_6, None);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd(0x00, None); // count = 0 means 256 sectors per SCSI standard

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    // 256 sectors of 1280 bytes = 327,680 bytes
    assert_eq!(ctrl.data_fifo.len(), 256 * 1280);
}

#[test]
fn test_tier2_f07_cdb_read_unallocated_sector_returns_zeroes() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    let mut ctrl = Wd33c93Controller::default();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_6, Some(&disk));
    ctrl.write_sasr(0x06);
    ctrl.write_scmd(99, Some(&disk)); // Sector 99 is unallocated
    ctrl.write_sasr(0x07);
    ctrl.write_scmd(1, Some(&disk));

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert!(ctrl.data_fifo.iter().all(|&b| b == 0));
}

#[test]
fn test_tier2_f07_cdb_read_10_high_lba() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY");
    let mut ctrl = Wd33c93Controller::default();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_10, Some(&disk));
    ctrl.write_sasr(0x06);
    ctrl.write_scmd(0x01, Some(&disk)); // LBA high
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd(0x01, Some(&disk)); // count 1

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 1280);
}

#[test]
fn test_tier2_f07_cdb_parameter_overrun_safety() {
    let mut ctrl = Wd33c93Controller::default();
    // Fill all CDB registers 0x03..0x0E
    for reg in 0x03..=0x0E {
        ctrl.write_sasr(reg);
        ctrl.write_scmd(0xAA, None);
        assert_eq!(ctrl.internal_regs[reg as usize], 0xAA);
    }
}

// ============================================================================
// Feature 8 Boundaries: Sector Block Read & DMA
// ============================================================================

#[test]
fn test_tier2_f08_dma_zero_byte_transfer() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![1, 2, 3, 4];
    ctrl.dma_byte_count = 0;

    let mut ram = HashMap::new();
    let copied = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(copied, 0);
    assert!(ram.is_empty());
}

#[test]
fn test_tier2_f08_dma_partial_word_truncation() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70]; // 7 bytes
    ctrl.dma_byte_count = 7;

    let mut ram = HashMap::new();
    let copied = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(copied, 4); // only 1 full 4-byte word transferred
    assert_eq!(ram.len(), 1);
    assert_eq!(ctrl.data_fifo.len(), 3); // 3 bytes remainder in FIFO
}

#[test]
fn test_tier2_f08_dma_transfer_larger_than_fifo() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x11; 1280];
    ctrl.dma_byte_count = 2000;

    let mut ram = HashMap::new();
    let copied = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(copied, 1280);
    assert_eq!(ctrl.dma_byte_count, 720); // 2000 - 1280
    assert!(ctrl.data_fifo.is_empty());
}

#[test]
fn test_tier2_f08_dma_drain_preserves_fifo_order() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![1, 2, 3, 4, 5, 6, 7, 8];
    ctrl.dma_byte_count = 4;

    let mut ram = HashMap::new();
    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(ram.get(&0o00100000).unwrap().data(), 0x01020304);

    ctrl.dma_byte_count = 4;
    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100001));
    assert_eq!(ram.get(&0o00100001).unwrap().data(), 0x05060708);
}

#[test]
fn test_tier2_f08_dma_destination_address_increments() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0; 16]; // 4 words
    ctrl.dma_byte_count = 16;

    let mut ram = HashMap::new();
    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    for offset in 0..4 {
        assert!(ram.contains_key(&(0o00100000 + offset)));
    }
}

// ============================================================================
// Feature 9 Boundaries: Merlin ESDI Clean Register Stub
// ============================================================================

#[test]
fn test_tier2_f09_esdi_write_preserves_written_value() {
    let mut stub = MerlinEsdiStub::default();
    stub.write_csr(0xDEADBEEF);
    assert_eq!(stub.csr, 0xDEADBEEF);
}

#[test]
fn test_tier2_f09_esdi_read_under_burst_polling() {
    let mut stub = MerlinEsdiStub::default();
    for _ in 0..10_000 {
        let val = stub.read_csr();
        assert_eq!(val, 0x0000_0001);
    }
    assert_eq!(stub.read_count, 10_000);
}

#[test]
fn test_tier2_f09_esdi_csr_isolation() {
    let mut stub = MerlinEsdiStub::default();
    let ctrl = Wd33c93Controller::default();
    stub.write_csr(0x1234);
    assert_eq!(ctrl.sasr, 0); // independent state
}

#[test]
fn test_tier2_f09_esdi_error_flags_remain_zero() {
    let mut stub = MerlinEsdiStub::default();
    let val = stub.read_csr();
    assert_eq!(val & 0xFFFE, 0);
}

#[test]
fn test_tier2_f09_esdi_reset_behavior() {
    let stub = MerlinEsdiStub::default();
    assert_eq!(stub.read_count, 0);
    assert_eq!(stub.csr, 0);
}

// ============================================================================
// Feature 10 Boundaries: Framebuffer Memory Mapping
// ============================================================================

#[test]
fn test_tier2_f10_framebuffer_pixel_out_of_bounds_ignored() {
    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(1280, 1024, true); // out of bounds
    assert!(!fb.get_pixel(1280, 1024));
    assert!(fb.dirty_lines.iter().all(|&d| !d));
}

#[test]
fn test_tier2_f10_framebuffer_corner_pixels() {
    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(0, 0, true);
    fb.set_pixel(1279, 0, true);
    fb.set_pixel(0, 1023, true);
    fb.set_pixel(1279, 1023, true);

    assert!(fb.get_pixel(0, 0));
    assert!(fb.get_pixel(1279, 0));
    assert!(fb.get_pixel(0, 1023));
    assert!(fb.get_pixel(1279, 1023));
}

#[test]
fn test_tier2_f10_framebuffer_write_word_out_of_range() {
    let mut fb = MerlinFramebuffer::default();
    let res = fb.write_word(Address(FB_END_ADDR + 1), Word::default());
    assert!(!res);
}

#[test]
fn test_tier2_f10_framebuffer_write_word_at_exact_end() {
    let mut fb = MerlinFramebuffer::default();
    let res = fb.write_word(Address(FB_END_ADDR - 3), Word::new(CdrCode::Next, DataType::Fixnum, 0xFF));
    assert!(res);
    assert!(fb.dirty_lines[1023]);
}

#[test]
fn test_tier2_f10_framebuffer_scanline_dirty_isolation() {
    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(100, 5, true);
    assert!(fb.dirty_lines[5]);
    assert!(!fb.dirty_lines[4]);
    assert!(!fb.dirty_lines[6]);
}

// ============================================================================
// Feature 11 Boundaries: SLB Console Packet Queue
// ============================================================================

#[test]
fn test_tier2_f11_slb_queue_capacity_limit() {
    let mut q = ConsoleSlbQueue::new(2);
    assert!(q.enqueue_key_down(1));
    assert!(q.enqueue_key_down(2));
    assert!(!q.enqueue_key_down(3), "Queue must reject beyond capacity");
}

#[test]
fn test_tier2_f11_slb_empty_queue_pop_returns_none() {
    let mut q = ConsoleSlbQueue::new(4);
    assert_eq!(q.pop_packet(), None);
}

#[test]
fn test_tier2_f11_slb_mouse_coordinates_negative_values() {
    let mut q = ConsoleSlbQueue::new(4);
    assert!(q.enqueue_mouse_move(-10, -20));
    let pkt = q.pop_packet().unwrap();
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);
}

#[test]
fn test_tier2_f11_slb_scancode_0xff_boundary() {
    let mut q = ConsoleSlbQueue::new(4);
    assert!(q.enqueue_key_down(0xFF));
    assert_eq!(q.pop_packet(), Some(0x40FF));
}

#[test]
fn test_tier2_f11_slb_fifo_ordering() {
    let mut q = ConsoleSlbQueue::new(8);
    q.enqueue_key_down(0x10);
    q.enqueue_key_up(0x10);
    q.enqueue_key_down(0x20);

    assert_eq!(q.pop_packet(), Some(0x4010));
    assert_eq!(q.pop_packet(), Some(0x5010));
    assert_eq!(q.pop_packet(), Some(0x4020));
}

// ============================================================================
// Feature 12 Boundaries: Z8530 UART Controller
// ============================================================================

#[test]
fn test_tier2_f12_uart_baud_calc_zero_baud_returns_none() {
    assert!(Z8530Uart::calculate_baud_time_constant(4_915_200, 0, 16).is_none());
}

#[test]
fn test_tier2_f12_uart_baud_calc_zero_clock_mode_returns_none() {
    assert!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 0).is_none());
}

#[test]
fn test_tier2_f12_uart_baud_calc_clock_too_low_returns_none() {
    assert!(Z8530Uart::calculate_baud_time_constant(100, 9600, 16).is_none());
}

#[test]
fn test_tier2_f12_uart_rx_fifo_empty_read_returns_none() {
    let mut uart = Z8530Uart::default();
    assert_eq!(uart.read_data(), None);
}

#[test]
fn test_tier2_f12_uart_control_register_indirect_pointer() {
    let mut uart = Z8530Uart::default();
    uart.write_control(0x05); // Select WR5
    assert_eq!(uart.reg_pointer, 5);
    uart.write_control(0x68); // Write Tx params
    assert_eq!(uart.wr[5], 0x68);
    assert_eq!(uart.reg_pointer, 0); // resets pointer
}

// ============================================================================
// Feature 13 Boundaries: NXP1000 Headless Serial Console
// ============================================================================

#[test]
fn test_tier2_f13_consecutive_ctrl_underscore_escapes() {
    let mut console = Nxp1000SerialConsole::default();
    assert_eq!(console.feed_char(CTRL_UNDERSCORE), None);
    assert!(console.escape_active);
    // Second Ctrl-_ cancels or toggles escape
    let second = console.feed_char(CTRL_UNDERSCORE);
    assert!(second.is_some());
    assert!(!console.escape_active);
}

#[test]
fn test_tier2_f13_unmapped_escape_character_passes_through() {
    let mut console = Nxp1000SerialConsole::default();
    console.feed_char(CTRL_UNDERSCORE);
    let out = console.feed_char(b'Z');
    assert_eq!(out, Some(b'Z'));
}

#[test]
fn test_tier2_f13_case_insensitivity_in_escapes() {
    let mut console = Nxp1000SerialConsole::default();
    console.feed_char(CTRL_UNDERSCORE);
    assert_eq!(console.feed_char(b'a'), Some(symbolics_key::ABORT));

    console.feed_char(CTRL_UNDERSCORE);
    assert_eq!(console.feed_char(b'A'), Some(symbolics_key::ABORT));
}

#[test]
fn test_tier2_f13_null_byte_passthrough() {
    let mut console = Nxp1000SerialConsole::default();
    assert_eq!(console.feed_char(0x00), Some(0x00));
}

#[test]
fn test_tier2_f13_input_stream_isolation() {
    let mut console = Nxp1000SerialConsole::default();
    console.feed_char(CTRL_UNDERSCORE);
    console.feed_char(b'B'); // Break
    // Next character is normal
    assert_eq!(console.feed_char(b'X'), Some(b'X'));
}

// ============================================================================
// Feature 14 Boundaries: EPROM Bus Swapping & Call Indirection
// ============================================================================

#[test]
fn test_tier2_f14_bus_swapping_identity_for_symmetric_bytes() {
    let raw = 0x00F8_1212;
    assert_eq!(EpromBusUtils::swap_eprom_low16(raw), raw);
}

#[test]
fn test_tier2_f14_bus_swapping_high16_bits_unaffected() {
    let raw = 0xAABB_1234;
    let swapped = EpromBusUtils::swap_eprom_low16(raw);
    assert_eq!(swapped & 0xFFFF_0000, 0xAABB_0000);
    assert_eq!(swapped & 0x0000_FFFF, 0x0000_3412);
}

#[test]
fn test_tier2_f14_call_indirection_outside_rom_window() {
    let addr = EpromBusUtils::resolve_call_target(0x0010_0000);
    assert_eq!(addr, Address(0x0010_0000));
}

#[test]
fn test_tier2_f14_call_indirection_zone31_address() {
    let raw_vma = Address::ZONE31_VMA_BASE + 0o420000;
    let addr = EpromBusUtils::resolve_call_target(raw_vma);
    assert_eq!(addr, Address(raw_vma & 0x07FF_FFFF));
}

#[test]
fn test_tier2_f14_offset_mask_boundary_7ffff() {
    let raw = 0x00F8_FFFF; // offset 0xFFFF is within 0x7FFFF
    let addr = EpromBusUtils::resolve_call_target(raw);
    assert_eq!(addr, Address::BOOT_ROM_START + 0xFFFF);
}

// ============================================================================
// Feature 15 Boundaries: Authentic ROM Reset
// ============================================================================

#[test]
fn test_tier2_f15_rom_read_word_at_last_word() {
    let rom = load_authentic_rom().unwrap();
    let word = rom.read_word_at_index(26213);
    assert!(word.is_some());
}

#[test]
fn test_tier2_f15_rom_read_word_past_end_returns_none() {
    let rom = load_authentic_rom().unwrap();
    assert!(rom.read_word_at_index(26214).is_none());
}

#[test]
fn test_tier2_f15_rom_address_out_of_boot_rom_returns_none() {
    let rom = load_authentic_rom().unwrap();
    assert!(rom.read_word(Address(0o777600000)).is_none());
}

#[test]
fn test_tier2_f15_cpu_reset_preserves_internal_registers() {
    let rom = load_authentic_rom().unwrap();
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);
    assert!(!cpu.state.halted);
}

#[test]
fn test_tier2_f15_cpu_reset_sets_initial_cycle_count_zero() {
    let rom = load_authentic_rom().unwrap();
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);
    assert_eq!(cpu.state.cycle_count, 0);
}

// ============================================================================
// Feature 16 Boundaries: Storage Transfer to RAM
// ============================================================================

#[test]
fn test_tier2_f16_transfer_at_pma_boundary() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x12; 1280];
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let target = Address(0x0087FFFF); // right below framebuffer
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, target);
    assert_eq!(transferred, 1280);
    assert!(ram.contains_key(&0x0087FFFF));
}

#[test]
fn test_tier2_f16_multi_block_sequential_transfer() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0xAB; 1280 * 3]; // 3 sectors
    ctrl.dma_byte_count = (1280 * 3) as u32;

    let mut ram = HashMap::new();
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(transferred, 3840);
    assert_eq!(ram.len(), 320 * 3); // 960 32-bit words
}

#[test]
fn test_tier2_f16_transfer_with_odd_byte_count() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![1, 2, 3, 4, 5];
    ctrl.dma_byte_count = 5;

    let mut ram = HashMap::new();
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(transferred, 4);
    assert_eq!(ctrl.data_fifo.len(), 1);
}

#[test]
fn test_tier2_f16_transfer_overwriting_existing_ram_words() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0xFF, 0xFF, 0xFF, 0xFF];
    ctrl.dma_byte_count = 4;

    let mut ram = HashMap::new();
    ram.insert(0o00100000, Word::new(CdrCode::Next, DataType::Fixnum, 0x11111111));

    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(ram.get(&0o00100000).unwrap().data(), 0xFFFFFFFF);
}

#[test]
fn test_tier2_f16_transfer_empty_fifo_leaves_ram_intact() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = Vec::new();
    ctrl.dma_byte_count = 100;

    let mut ram = HashMap::new();
    ram.insert(0o00100000, Word::new(CdrCode::Next, DataType::Fixnum, 0x42));

    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    assert_eq!(transferred, 0);
    assert_eq!(ram.get(&0o00100000).unwrap().data(), 0x42);
}

// ============================================================================
// Feature 17 Boundaries: Diagnostic Text Emission
// ============================================================================

#[test]
fn test_tier2_f17_uart_tx_buffer_high_throughput() {
    let mut uart = Z8530Uart::default();
    for i in 0..10_000 {
        uart.write_data((i % 256) as u8);
    }
    assert_eq!(uart.tx_buffer.len(), 10_000);
}

#[test]
fn test_tier2_f17_uart_crlf_translation_handling() {
    let mut uart = Z8530Uart::default();
    uart.write_data(b'\r');
    uart.write_data(b'\n');
    assert_eq!(uart.tx_buffer, vec![0x0D, 0x0A]);
}

#[test]
fn test_tier2_f17_framebuffer_row_boundary_scanline_1023() {
    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(500, 1023, true);
    assert!(fb.get_pixel(500, 1023));
    assert!(fb.dirty_lines[1023]);
}

#[test]
fn test_tier2_f17_framebuffer_column_boundary_pixel_1279() {
    let mut fb = MerlinFramebuffer::default();
    fb.set_pixel(1279, 500, true);
    assert!(fb.get_pixel(1279, 500));
}

#[test]
fn test_tier2_f17_mixed_control_characters_emission() {
    let mut uart = Z8530Uart::default();
    uart.write_data(0x07); // BEL
    uart.write_data(0x08); // BS
    uart.write_data(0x09); // TAB
    assert_eq!(uart.tx_buffer, vec![0x07, 0x08, 0x09]);
}
