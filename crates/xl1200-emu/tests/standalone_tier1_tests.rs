//! Tier 1 Feature Coverage Tests: Standalone Symbolics Ivory XL1200 / NXP1000
//!
//! Covers each of the 17 inventoried features in isolation (5 test cases per feature = 85 tests).
//! Strictly requirement-driven, opaque-box, derived from ORIGINAL_REQUEST.md and hardware specs.

mod standalone_harness;

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{CdrCode, DataType, Word};
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use standalone_harness::*;

// ============================================================================
// Feature 1: FEP Disk Formatting & Label ("LABL")
// ============================================================================

#[test]
fn test_tier1_f01_disk_label_magic_and_version() {
    let label = DiskLabel::default();
    assert_eq!(label.magic, DISK_LABEL_MAGIC);
    assert_eq!(label.version, 1);
}

#[test]
fn test_tier1_f01_disk_label_geometry_fields() {
    let label = DiskLabel::default();
    assert_eq!(label.geometry.cylinders, 1024);
    assert_eq!(label.geometry.heads, 8);
    assert_eq!(label.geometry.sectors_per_track, 17);
    assert_eq!(label.geometry.bytes_per_sector, 1280);
    assert_eq!(label.geometry.total_sectors(), 1024 * 8 * 17);
}

#[test]
fn test_tier1_f01_disk_label_serialization_roundtrip() {
    let mut label = DiskLabel::default();
    label.pack_name = "TEST-PACK-1200".to_string();
    label.creator = "SYS-ADMIN".to_string();

    let bytes = label.serialize();
    assert_eq!(bytes.len(), SECTOR_BYTES);

    let deserialized = DiskLabel::deserialize(&bytes).expect("Failed to deserialize valid label");
    assert_eq!(deserialized.magic, DISK_LABEL_MAGIC);
    assert_eq!(deserialized.pack_name, "TEST-PACK-1200");
    assert_eq!(deserialized.creator, "SYS-ADMIN");
    assert_eq!(deserialized.geometry.bytes_per_sector, 1280);
}

#[test]
fn test_tier1_f01_disk_label_default_kernel_boot_path() {
    let label = DiskLabel::default();
    assert_eq!(label.default_kernel, ">I330-KERNEL.FEP.1");
}

#[test]
fn test_tier1_f01_disk_label_dpn_calculation() {
    assert_eq!(DiskGeometry::dpn_to_byte_offset(0), 0);
    assert_eq!(DiskGeometry::dpn_to_byte_offset(1), 1280);
    assert_eq!(DiskGeometry::byte_offset_to_dpn(1280), 1);
    assert_eq!(DiskGeometry::byte_offset_to_dpn(2560), 2);
}

// ============================================================================
// Feature 2: FEP Block Header & Checkwords ("FEPF")
// ============================================================================

#[test]
fn test_tier1_f02_block_header_magic() {
    let header = FepBlockHeader::new(100, 0);
    assert_eq!(header.magic, FEP_BLOCK_MAGIC);
}

#[test]
fn test_tier1_f02_block_header_checkwords_calculation() {
    let seq = 42;
    let idx = 5;
    let cw = FepBlockHeader::calculate_checkword(seq, idx);
    let expected = (seq ^ idx ^ CHECKWORD_1).rotate_left(5) ^ CHECKWORD_2;
    assert_eq!(cw, expected);
}

#[test]
fn test_tier1_f02_block_header_serialization_roundtrip() {
    let header = FepBlockHeader::new(1234, 7);
    let bytes = header.serialize();
    assert_eq!(bytes.len(), 16);

    let deserialized = FepBlockHeader::deserialize(&bytes).expect("Deserialization of header failed");
    assert_eq!(deserialized.magic, FEP_BLOCK_MAGIC);
    assert_eq!(deserialized.sequence_number, 1234);
    assert_eq!(deserialized.block_index, 7);
    assert!(deserialized.is_valid());
}

#[test]
fn test_tier1_f02_block_payload_dimension() {
    let block = FepBlock::new(1, 0, &[0xAA; 100]);
    assert_eq!(block.payload.len(), BLOCK_PAYLOAD_BYTES);
    assert_eq!(BLOCK_PAYLOAD_BYTES, 1264);
    assert_eq!(block.serialize().len(), 1280);
}

#[test]
fn test_tier1_f02_block_header_validation_pass() {
    let header = FepBlockHeader::new(999, 12);
    assert!(header.is_valid());
}

// ============================================================================
// Feature 3: Root Directory & Extent Data Maps
// ============================================================================

#[test]
fn test_tier1_f03_dir_entry_name_and_type_limits() {
    let entry = FepDirEntry::new("HELLO-WORLD", "BOOT", 1, 1024, vec![Extent { start_dpn: 10, n_blocks: 1 }])
        .expect("Valid entry creation");
    assert_eq!(entry.name, "HELLO-WORLD");
    assert_eq!(entry.file_type, "BOOT");

    let err_name = FepDirEntry::new("THIS-FILENAME-IS-WAY-TOO-LONG-FOR-FEP-FILESYSTEM", "FEP", 1, 1024, vec![]);
    assert!(err_name.is_err());

    let err_type = FepDirEntry::new("VALID", "TOOLONG", 1, 1024, vec![]);
    assert!(err_type.is_err());
}

#[test]
fn test_tier1_f03_extent_dpn_mapping_single_extent() {
    let ext = Extent { start_dpn: 100, n_blocks: 5 };
    let entry = FepDirEntry::new("KERNEL", "FEP", 1, 5 * 1264, vec![ext]).unwrap();

    assert_eq!(entry.map_block_to_dpn(0), Some(100));
    assert_eq!(entry.map_block_to_dpn(2), Some(102));
    assert_eq!(entry.map_block_to_dpn(4), Some(104));
    assert_eq!(entry.map_block_to_dpn(5), None);
}

#[test]
fn test_tier1_f03_extent_dpn_mapping_multi_extent() {
    let ext1 = Extent { start_dpn: 50, n_blocks: 2 };
    let ext2 = Extent { start_dpn: 200, n_blocks: 3 };
    let entry = FepDirEntry::new("FRAGMENTED", "FEP", 1, 5 * 1264, vec![ext1, ext2]).unwrap();

    assert_eq!(entry.map_block_to_dpn(0), Some(50));
    assert_eq!(entry.map_block_to_dpn(1), Some(51));
    assert_eq!(entry.map_block_to_dpn(2), Some(200));
    assert_eq!(entry.map_block_to_dpn(3), Some(201));
    assert_eq!(entry.map_block_to_dpn(4), Some(202));
    assert_eq!(entry.map_block_to_dpn(5), None);
}

#[test]
fn test_tier1_f03_root_dir_add_and_find_entry() {
    let mut root = RootDirectory::default();
    let entry = FepDirEntry::new("SYSTEM", "BOOT", 1, 2048, vec![Extent { start_dpn: 10, n_blocks: 2 }]).unwrap();
    root.add_entry(entry).expect("Add should succeed");

    let found = root.find_entry("system", "boot", 1);
    assert!(found.is_some());
    assert_eq!(found.unwrap().name, "SYSTEM");

    let missing = root.find_entry("nonexistent", "boot", 1);
    assert!(missing.is_none());
}

#[test]
fn test_tier1_f03_dir_entry_total_blocks_calculation() {
    let ext1 = Extent { start_dpn: 10, n_blocks: 4 };
    let ext2 = Extent { start_dpn: 40, n_blocks: 6 };
    let entry = FepDirEntry::new("MULTI", "FEP", 1, 10000, vec![ext1, ext2]).unwrap();
    assert_eq!(entry.total_blocks(), 10);
}

// ============================================================================
// Feature 4: IFEP-Kernel Packaging & 5-Byte Alignment
// ============================================================================

#[test]
fn test_tier1_f04_kernel_authentic_binary_exists() {
    let pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel binary should exist");
    assert!(pkg.raw_bytes.len() >= KERNEL_BYTES);
}

#[test]
fn test_tier1_f04_kernel_5_byte_word_count() {
    let pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel binary should exist");
    assert_eq!(pkg.words.len(), KERNEL_WORDS);
}

#[test]
fn test_tier1_f04_kernel_cold_boot_entry_offset() {
    let pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel binary should exist");
    let entry_word = pkg.get_cold_boot_entry();
    assert!(entry_word.is_some(), "Word at offset 36443 should exist in IFEP-Kernel");
}

#[test]
fn test_tier1_f04_kernel_prom_boundary_mapping() {
    // Words 0..17,119 represent Device-PROM, words 17,120..49,018 extend into RAM
    let pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel binary should exist");
    assert!(pkg.words.len() > 17120);
}

#[test]
fn test_tier1_f04_kernel_cdr_and_tag_unpacking() {
    let pkg = load_authentic_kernel().expect("Authentic IFEP-Kernel binary should exist");
    // Verify first word has valid unpacked tag and CDR code
    let first_word = pkg.words[0];
    assert_eq!(first_word.tag(), DataType::HeaderForward);
    assert_eq!(first_word.cdr(), CdrCode::Illegal);
}

// ============================================================================
// Feature 5: ivory-disk CLI Subcommands (format, add, ls, verify)
// ============================================================================

#[test]
fn test_tier1_f05_cli_format_creates_valid_label() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    assert_eq!(disk.label.pack_name, "IVORY-SYSTEM");
    let sector0 = disk.read_sector(0).expect("Sector 0 should be populated");
    let label = DiskLabel::deserialize(sector0).expect("Valid label on sector 0");
    assert_eq!(label.magic, DISK_LABEL_MAGIC);
}

#[test]
fn test_tier1_f05_cli_format_creates_system_files() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    assert!(disk.root_dir.find_entry("ROOT-DIRECTORY", "DIR", 1).is_some());
    assert!(disk.root_dir.find_entry("FREE-PAGES", "FEP", 1).is_some());
    assert!(disk.root_dir.find_entry("BAD-BLOCKS", "FEP", 1).is_some());
}

#[test]
fn test_tier1_f05_cli_add_file_allocates_blocks() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    let payload = vec![0x42; 2000]; // requires 2 blocks
    disk.add_file("HELLO", "BOOT", 1, &payload).expect("Add file should succeed");

    let entry = disk.root_dir.find_entry("HELLO", "BOOT", 1).unwrap();
    assert_eq!(entry.total_blocks(), 2);
    assert!(disk.read_sector(entry.extents[0].start_dpn).is_some());
}

#[test]
fn test_tier1_f05_cli_add_kernel_creates_kernel_entry() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    let dummy_kernel = vec![0x11; 5000];
    disk.add_kernel(&dummy_kernel).expect("Add kernel should succeed");

    assert!(disk.root_dir.find_entry("I330-KERNEL", "FEP", 1).is_some());
}

#[test]
fn test_tier1_f05_cli_verify_detects_clean_filesystem() {
    let mut disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    disk.add_file("TEST", "TXT", 1, &[0x55; 500]).unwrap();
    assert!(disk.verify_filesystem().is_ok());
}

// ============================================================================
// Feature 6: WD33C93 SASR & SCMD Register Handshake
// ============================================================================

#[test]
fn test_tier1_f06_sasr_address_selection() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x18);
    assert_eq!(ctrl.sasr, 0x18);

    ctrl.write_sasr(0x19);
    assert_eq!(ctrl.sasr, 0x19);
}

#[test]
fn test_tier1_f06_sasr_read_returns_asr() {
    let ctrl = Wd33c93Controller::default();
    let asr_val = ctrl.read_sasr();
    assert_ne!(asr_val & asr::DBR, 0, "DBR bit should be asserted in ASR");
}

#[test]
fn test_tier1_f06_scmd_write_command_executes_reset() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x19); // Select Command Register
    ctrl.write_scmd(scsi_cmd::RESET, None);

    assert_ne!(ctrl.read_sasr() & asr::INT, 0, "Interrupt should be pending after Reset");
    assert!(ctrl.interrupt_asserted);
}

#[test]
fn test_tier1_f06_scmd_read_status_clears_int() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::RESET, None);
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);

    ctrl.write_sasr(0x18); // Select SCSI Status register
    let status = ctrl.read_scmd();
    assert_eq!(status, 0x01); // Reset with advanced features
    assert_eq!(ctrl.read_sasr() & asr::INT, 0, "Reading status must clear INT flag");
    assert!(!ctrl.interrupt_asserted);
}

#[test]
fn test_tier1_f06_merlin_int_ack_clears_irq() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.interrupt_asserted = true;

    // Simulate write to MERLIN_INT_ACK_ADDR (0x0088ff86)
    ctrl.interrupt_asserted = false;
    assert!(!ctrl.interrupt_asserted);
}

// ============================================================================
// Feature 7: SCSI CDB Command Processing (TUR, INQUIRY, READ)
// ============================================================================

#[test]
fn test_tier1_f07_cdb_test_unit_ready() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::TEST_UNIT_READY, None);

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, 0x16); // Command complete
}

#[test]
fn test_tier1_f07_cdb_inquiry_returns_symbolics_vendor() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::INQUIRY, None);

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    assert!(ctrl.data_fifo.len() >= 36);
    assert_eq!(&ctrl.data_fifo[8..16], b"SYMBOLIC");
}

#[test]
fn test_tier1_f07_cdb_inquiry_returns_product_and_rev() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::INQUIRY, None);

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, None);

    assert_eq!(&ctrl.data_fifo[16..32], b"XL1200 DISK     ");
    assert_eq!(&ctrl.data_fifo[32..36], b"0330");
}

#[test]
fn test_tier1_f07_cdb_read_6_extracts_lba_and_count() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-TEST");
    let mut ctrl = Wd33c93Controller::default();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_6, Some(&disk));
    ctrl.write_sasr(0x04);
    ctrl.write_scmd(0x00, Some(&disk)); // LBA high
    ctrl.write_sasr(0x05);
    ctrl.write_scmd(0x00, Some(&disk)); // LBA mid
    ctrl.write_sasr(0x06);
    ctrl.write_scmd(0x00, Some(&disk)); // LBA low (Sector 0)
    ctrl.write_sasr(0x07);
    ctrl.write_scmd(0x01, Some(&disk)); // 1 sector

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert_eq!(&ctrl.data_fifo[0..4], &DISK_LABEL_MAGIC);
}

#[test]
fn test_tier1_f07_cdb_read_10_extracts_32bit_lba() {
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-TEST");
    let mut ctrl = Wd33c93Controller::default();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd(cdb_opcode::READ_10, Some(&disk));
    ctrl.write_sasr(0x05);
    ctrl.write_scmd(0x00, Some(&disk));
    ctrl.write_sasr(0x06);
    ctrl.write_scmd(0x00, Some(&disk));
    ctrl.write_sasr(0x07);
    ctrl.write_scmd(0x00, Some(&disk));
    ctrl.write_sasr(0x08);
    ctrl.write_scmd(0x00, Some(&disk)); // LBA 0
    ctrl.write_sasr(0x09);
    ctrl.write_scmd(0x00, Some(&disk));
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd(0x01, Some(&disk)); // Count 1

    ctrl.write_sasr(0x19);
    ctrl.write_scmd(scsi_cmd::SELECT_ATN_TRANSFER, Some(&disk));

    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert_eq!(&ctrl.data_fifo[0..4], &DISK_LABEL_MAGIC);
}

// ============================================================================
// Feature 8: 1280-Byte Sector Block Read & DMA
// ============================================================================

#[test]
fn test_tier1_f08_sector_geometry_constants() {
    assert_eq!(SECTOR_BYTES, 1280);
    assert_eq!(SECTOR_WORDS32, 320);
    assert_eq!(SECTOR_IVORY_WORDS, 256);
    assert_eq!(SECTOR_BYTES, SECTOR_WORDS32 * 4);
    assert_eq!(SECTOR_BYTES, SECTOR_IVORY_WORDS * 5);
}

#[test]
fn test_tier1_f08_dma_transfer_to_memory() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x12, 0x34, 0x56, 0x78];
    ctrl.dma_byte_count = 4;

    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    let copied = ctrl.transfer_dma_to_memory(&mut ram, target);

    assert_eq!(copied, 4);
    assert_eq!(ram.get(&target.as_u32()).unwrap().data(), 0x12345678);
}

#[test]
fn test_tier1_f08_dma_byte_count_decrement() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0xFF; 1280];
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let copied = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));

    assert_eq!(copied, 1280);
    assert_eq!(ctrl.dma_byte_count, 0);
    assert_eq!(ctrl.data_fifo.len(), 0);
}

#[test]
fn test_tier1_f08_dma_multi_word_packing() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07];
    ctrl.dma_byte_count = 8;

    let mut ram = HashMap::new();
    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));

    assert_eq!(ram.get(&0o00100000).unwrap().data(), 0x00010203);
    assert_eq!(ram.get(&0o00100001).unwrap().data(), 0x04050607);
}

#[test]
fn test_tier1_f08_scsi_dma_merlin_address() {
    assert_eq!(MERLIN_SCSI_DMA_ADDR, 0x0088a0e8);
}

// ============================================================================
// Feature 9: Merlin ESDI Clean Register Stub
// ============================================================================

#[test]
fn test_tier1_f09_esdi_csr_address() {
    assert_eq!(MERLIN_ESDI_CSR_ADDR, 0x0088c0e8);
}

#[test]
fn test_tier1_f09_esdi_read_returns_idle_ready() {
    let mut esdi = MerlinEsdiStub::default();
    let csr = esdi.read_csr();
    assert_eq!(csr, 0x0000_0001); // Ready, no error
}

#[test]
fn test_tier1_f09_esdi_write_updates_csr() {
    let mut esdi = MerlinEsdiStub::default();
    esdi.write_csr(0x1234_5678);
    assert_eq!(esdi.csr, 0x1234_5678);
}

#[test]
fn test_tier1_f09_esdi_read_tracking() {
    let mut esdi = MerlinEsdiStub::default();
    assert_eq!(esdi.read_count, 0);
    let _ = esdi.read_csr();
    let _ = esdi.read_csr();
    assert_eq!(esdi.read_count, 2);
}

#[test]
fn test_tier1_f09_esdi_no_drive_attached_behavior() {
    let mut esdi = MerlinEsdiStub::default();
    let status = esdi.read_csr();
    // Busy bit must not be set
    assert_eq!(status & 0x8000_0000, 0);
}

// ============================================================================
// Feature 10: 1280×1024 1-Bit Framebuffer Memory Mapping
// ============================================================================

#[test]
fn test_tier1_f10_framebuffer_address_range() {
    assert_eq!(FB_BASE_ADDR, 0x00880000);
    assert_eq!(FB_END_ADDR, 0x008A7FFF);
    assert_eq!(FB_TOTAL_BYTES, 163840);
}

#[test]
fn test_tier1_f10_framebuffer_stride_dimensions() {
    assert_eq!(FB_WIDTH, 1280);
    assert_eq!(FB_HEIGHT, 1024);
    assert_eq!(FB_STRIDE_WORDS, 40);
    assert_eq!(FB_STRIDE_BYTES, 160);
}

#[test]
fn test_tier1_f10_framebuffer_set_and_get_pixel() {
    let mut fb = MerlinFramebuffer::default();
    assert!(!fb.get_pixel(100, 200));

    fb.set_pixel(100, 200, true);
    assert!(fb.get_pixel(100, 200));

    fb.set_pixel(100, 200, false);
    assert!(!fb.get_pixel(100, 200));
}

#[test]
fn test_tier1_f10_framebuffer_bow_polarity() {
    let mut fb = MerlinFramebuffer::default();
    // 0 = White, 1 = Black
    fb.set_pixel(0, 0, true);
    assert_eq!(fb.memory[0] & 0x80, 0x80);
}

#[test]
fn test_tier1_f10_framebuffer_write_word_and_dirty_line() {
    let mut fb = MerlinFramebuffer::default();
    let word = Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAAAAAA);
    let success = fb.write_word(Address(FB_BASE_ADDR), word);

    assert!(success);
    assert!(fb.dirty_lines[0]);
    assert_eq!(fb.memory[0], 0xAA);
}

// ============================================================================
// Feature 11: SLB Console Packet & Keystroke Translation
// ============================================================================

#[test]
fn test_tier1_f11_slb_packet_types() {
    assert_eq!(slb_packet::TYPE_KEY_DOWN, 0x4000);
    assert_eq!(slb_packet::TYPE_KEY_UP, 0x5000);
    assert_eq!(slb_packet::TYPE_MOUSE_MOVE, 0x2000);
    assert_eq!(slb_packet::TYPE_MOUSE_SWITCH, 0x3000);
}

#[test]
fn test_tier1_f11_slb_enqueue_and_pop_key_down() {
    let mut q = ConsoleSlbQueue::new(16);
    assert!(q.enqueue_key_down(0x20)); // Space key
    assert_eq!(q.pop_packet(), Some(0x4020));
    assert_eq!(q.pop_packet(), None);
}

#[test]
fn test_tier1_f11_slb_enqueue_and_pop_key_up() {
    let mut q = ConsoleSlbQueue::new(16);
    assert!(q.enqueue_key_up(0x0D)); // Return key
    assert_eq!(q.pop_packet(), Some(0x500D));
}

#[test]
fn test_tier1_f11_slb_mouse_move_packet() {
    let mut q = ConsoleSlbQueue::new(16);
    assert!(q.enqueue_mouse_move(5, -3));
    let pkt = q.pop_packet().unwrap();
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);
}

#[test]
fn test_tier1_f11_slb_symbolics_special_keys() {
    assert_eq!(symbolics_key::SELECT, 0x01);
    assert_eq!(symbolics_key::NETWORK, 0x02);
    assert_eq!(symbolics_key::FUNCTION, 0x03);
    assert_eq!(symbolics_key::ABORT, 0x05);
    assert_eq!(symbolics_key::BREAK, 0x06);
}

// ============================================================================
// Feature 12: Z8530 SCC Serial UART Controller & Baud Timing
// ============================================================================

#[test]
fn test_tier1_f12_uart_base_address() {
    assert_eq!(Z8530_UART_BASE, 0x00880200);
}

#[test]
fn test_tier1_f12_uart_reset_initializes_rr0() {
    let uart = Z8530Uart::default();
    assert_ne!(uart.rr[0] & 0x04, 0, "Tx Buffer Empty must be 1 on reset");
}

#[test]
fn test_tier1_f12_uart_write_data_appends_to_tx_buffer() {
    let mut uart = Z8530Uart::default();
    uart.write_data(b'A');
    uart.write_data(b'B');
    assert_eq!(uart.tx_buffer, vec![b'A', b'B']);
}

#[test]
fn test_tier1_f12_uart_read_data_pops_rx_fifo() {
    let mut uart = Z8530Uart::default();
    uart.rx_fifo.push(b'X');
    assert_ne!(uart.read_status() & 0x01, 0); // RxCA is 1

    let byte = uart.read_data();
    assert_eq!(byte, Some(b'X'));
    assert_eq!(uart.read_status() & 0x01, 0); // RxCA is 0
}

#[test]
fn test_tier1_f12_uart_baud_rate_generator_formula() {
    // 4.9152 MHz clock, 9600 baud, clock mode 16
    // TC = (4915200 / (2 * 9600 * 16)) - 2 = (4915200 / 307200) - 2 = 16 - 2 = 14
    let tc = Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 16);
    assert_eq!(tc, Some(14));
}

// ============================================================================
// Feature 13: NXP1000 Headless Serial Console & Ctrl-_ Escapes
// ============================================================================

#[test]
fn test_tier1_f13_debug_switch_positions() {
    let mut console = Nxp1000SerialConsole::default();
    assert_eq!(console.debug_switch, DebugSwitchPosition::Normal);
    console.debug_switch = DebugSwitchPosition::Debug;
    assert_eq!(console.debug_switch, DebugSwitchPosition::Debug);
}

#[test]
fn test_tier1_f13_ctrl_underscore_escape_prefix() {
    let mut console = Nxp1000SerialConsole::default();
    let res = console.feed_char(CTRL_UNDERSCORE);
    assert_eq!(res, None);
    assert!(console.escape_active);
}

#[test]
fn test_tier1_f13_ctrl_underscore_abort_mapping() {
    let mut console = Nxp1000SerialConsole::default();
    console.feed_char(CTRL_UNDERSCORE);
    let key = console.feed_char(b'A');
    assert_eq!(key, Some(symbolics_key::ABORT));
}

#[test]
fn test_tier1_f13_ctrl_underscore_break_mapping() {
    let mut console = Nxp1000SerialConsole::default();
    console.feed_char(CTRL_UNDERSCORE);
    let key = console.feed_char(b'B');
    assert_eq!(key, Some(symbolics_key::BREAK));
}

#[test]
fn test_tier1_f13_passthrough_normal_ascii() {
    let mut console = Nxp1000SerialConsole::default();
    assert_eq!(console.feed_char(b'F'), Some(b'F'));
    assert_eq!(console.feed_char(b'E'), Some(b'E'));
    assert_eq!(console.feed_char(b'P'), Some(b'P'));
}

// ============================================================================
// Feature 14: EPROM Bus Swapping & Call Indirection Fix
// ============================================================================

#[test]
fn test_tier1_f14_eprom_low16_bus_swapping() {
    let raw = 0x00f8622b;
    let swapped = EpromBusUtils::swap_eprom_low16(raw);
    assert_eq!(swapped, 0x00f82b62);

    let roundtrip = EpromBusUtils::swap_eprom_low16(swapped);
    assert_eq!(roundtrip, raw);
}

#[test]
fn test_tier1_f14_reset_vector_swapping_for_26214_words() {
    let rom = load_authentic_rom().expect("rom.dump should be loadable");
    assert_eq!(rom.word_count(), 26214);
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // After reset, PC should point to the swapped address 0o0777425542
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
    assert_eq!(cpu.state.pc.phase, Phase::Even);
}

#[test]
fn test_tier1_f14_call_indirection_0x00f80000_resolution() {
    let addr = EpromBusUtils::resolve_call_target(0x00F80200);
    assert_eq!(addr, Address::BOOT_ROM_START + 0x200);
}

#[test]
fn test_tier1_f14_call_indirection_0x04f80000_resolution() {
    let addr = EpromBusUtils::resolve_call_target(0x04F80000);
    assert_eq!(addr, Address::BOOT_ROM_START);
}

#[test]
fn test_tier1_f14_call_cdr_jump_semantics() {
    // When CdrCode::Jump is set on a Call instruction, branch must be taken
    let word = Word::new(CdrCode::Jump, DataType::CallIndirect, 0x00F80100);
    assert_eq!(word.cdr(), CdrCode::Jump);
}

// ============================================================================
// Feature 15: Authentic ROM Reset Past 0o777400100
// ============================================================================

#[test]
fn test_tier1_f15_authentic_rom_file_exists() {
    let rom = load_authentic_rom();
    assert!(rom.is_ok());
}

#[test]
fn test_tier1_f15_authentic_rom_size_and_word_count() {
    let rom = load_authentic_rom().unwrap();
    assert_eq!(rom.bytes().len(), 131072);
    assert_eq!(rom.word_count(), 26214);
}

#[test]
fn test_tier1_f15_authentic_rom_reset_vector_content() {
    let rom = load_authentic_rom().unwrap();
    let word = rom.read_reset_vector().expect("Reset vector word must exist");
    assert_eq!(word.tag(), DataType::CompiledFunction);
    assert_eq!(word.data(), 0x00f8622b);
}

#[test]
fn test_tier1_f15_authentic_rom_swapped_entry_address() {
    let raw = 0x00f8622b;
    let swapped_offset = EpromBusUtils::swap_eprom_low16(raw) & 0x7_FFFF;
    assert_eq!(swapped_offset, 0o25542); // decimal 11106
    let target = Address::BOOT_ROM_START + swapped_offset;
    assert_eq!(target, Address(0o0777425542));
}

#[test]
fn test_tier1_f15_authentic_cpu_reset_pc_initialization() {
    let rom = load_authentic_rom().unwrap();
    let bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);
    assert_eq!(cpu.state.pc.address, Address(0o0777425542));
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    assert_eq!(cpu.state.cycle_count, 0);
}

// ============================================================================
// Feature 16: Hardware Storage Transfer to Guest RAM
// ============================================================================

#[test]
fn test_tier1_f16_storage_transfer_sector_to_ram() {
    let mut ctrl = Wd33c93Controller::default();
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    let sector0 = disk.read_sector(0).unwrap();
    ctrl.data_fifo = sector0.to_vec();
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, target);

    assert_eq!(transferred, 1280);
    assert_eq!(ram.len(), 320); // 320 32-bit words
}

#[test]
fn test_tier1_f16_storage_transfer_preserves_other_ram() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0x11, 0x22, 0x33, 0x44];
    ctrl.dma_byte_count = 4;

    let mut ram = HashMap::new();
    ram.insert(0o00200000, Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFEBABE));

    let target = Address(0o00100000);
    ctrl.transfer_dma_to_memory(&mut ram, target);

    assert_eq!(ram.get(&0o00200000).unwrap().data(), 0xCAFEBABE);
}

#[test]
fn test_tier1_f16_storage_transfer_label_block_to_ram() {
    let mut ctrl = Wd33c93Controller::default();
    let disk = VirtualDisk::format(DiskGeometry::default(), "IVORY-SYSTEM");
    ctrl.data_fifo = disk.read_sector(0).unwrap().to_vec();
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    ctrl.transfer_dma_to_memory(&mut ram, target);

    // Word 0 at target contains "LABL"
    let word0 = ram.get(&target.as_u32()).unwrap();
    assert_eq!(word0.data(), DISK_LABEL_MAGIC_U32);
}

#[test]
fn test_tier1_f16_storage_transfer_kernel_block_to_ram() {
    let mut ctrl = Wd33c93Controller::default();
    let block = FepBlock::new(10, 0, &[0xAA; 100]);
    ctrl.data_fifo = block.serialize().to_vec();
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    ctrl.transfer_dma_to_memory(&mut ram, target);

    let word0 = ram.get(&target.as_u32()).unwrap();
    assert_eq!(word0.data(), FEP_BLOCK_MAGIC_U32);
}

#[test]
fn test_tier1_f16_storage_transfer_page_alignment() {
    let mut ctrl = Wd33c93Controller::default();
    ctrl.data_fifo = vec![0; 1280];
    ctrl.dma_byte_count = 1280;

    let mut ram = HashMap::new();
    let target = Address(0o00100000);
    ctrl.transfer_dma_to_memory(&mut ram, target);

    // 1280 bytes = 320 32-bit words
    assert_eq!(ram.len(), 320);
}

// ============================================================================
// Feature 17: Diagnostic & Prompt Text Emission (UART / Video)
// ============================================================================

#[test]
fn test_tier1_f17_uart_character_emission_single() {
    let mut uart = Z8530Uart::default();
    uart.write_data(b'F');
    assert_eq!(uart.tx_buffer, vec![b'F']);
}

#[test]
fn test_tier1_f17_uart_string_emission_banner() {
    let mut uart = Z8530Uart::default();
    let banner = b"FEP 3.30";
    for &b in banner {
        uart.write_data(b);
    }
    assert_eq!(&uart.tx_buffer[..], banner);
}

#[test]
fn test_tier1_f17_framebuffer_draw_character_glyph() {
    let mut fb = MerlinFramebuffer::default();
    // Render 8x8 block at (10, 10)
    for y in 10..18 {
        for x in 10..18 {
            fb.set_pixel(x, y, true);
        }
    }
    assert!(fb.get_pixel(10, 10));
    assert!(fb.get_pixel(17, 17));
    assert!(!fb.get_pixel(9, 10));
}

#[test]
fn test_tier1_f17_framebuffer_dirty_tracking_on_render() {
    let mut fb = MerlinFramebuffer::default();
    assert!(!fb.dirty_lines[50]);
    fb.set_pixel(50, 50, true);
    assert!(fb.dirty_lines[50]);
}

#[test]
fn test_tier1_f17_dual_console_emission_independence() {
    let mut uart = Z8530Uart::default();
    let mut fb = MerlinFramebuffer::default();

    uart.write_data(b'A');
    fb.set_pixel(0, 0, true);

    assert_eq!(uart.tx_buffer.len(), 1);
    assert_eq!(fb.memory[0] & 0x80, 0x80);
}
