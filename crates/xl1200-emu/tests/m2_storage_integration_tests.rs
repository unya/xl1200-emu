//! Milestone 2 Storage Subsystem Integration Tests
//!
//! Verifies the Western Digital WD33C93A SCSI controller, Merlin ESDI stub,
//! Merlin I-Bus CSR, and motherboard bus interconnect in `crates/xl1200-emu`.
//!
//! Covers:
//! - SASR and SCMD port communication & register pointer masking (& 0x1F)
//! - Software Reset handshake, ASR polling, and interrupt deassertion on status read
//! - SCSI CDB Execution: TEST UNIT READY (0x00), INQUIRY (0x12), READ(6) (0x08), READ(10) (0x28)
//! - 1,280-byte sector geometry (320 32-bit words = 256 Ivory words)
//! - Merlin DMA transfer to guest RAM packed as Big-Endian 32-bit words with DataType::Fixnum
//! - Merlin ESDI stub (0x0088c0e8) clean ready status (0x0000_0001) & probe telemetry
//! - Merlin I-Bus CSR (0x00880036) clock frequency & parity modes
//! - Merlin Interrupt Acknowledge strobe (0x0088ff86) clearing motherboard interrupt line
//! - Zone 31 VMA to PMA normalization transparency via `SystemBus::normalize_pma`
//! - Full end-to-end storage lifecycle through `SystemBus::with_hardware`

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_disk::block::FepBlockHeader;
use ivory_disk::geometry::DiskGeometry;
use ivory_disk::label::DiskLabel;
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::hw::scsi_wd33c93::{
    asr, cdb_opcode, scsi_cmd, scsi_status, MemoryBlockDevice, RawImageBlockDevice,
    ScsiBlockDevice, Wd33c93Controller, MERLIN_IBUS_CSR_ADDR, MERLIN_INT_ACK_ADDR,
    MERLIN_SCSI_DMA_ADDR, SECTOR_BYTES, SECTOR_IVORY_WORDS, SECTOR_WORDS32, WD33C93_SASR_ADDR,
    WD33C93_SCMD_ADDR,
};
use xl1200_emu::hw::{ibus_bits, HardwareManager, MerlinEsdiStub, MerlinIBusCsr, MERLIN_ESDI_CSR_ADDR};

// ============================================================================
// 1. WD33C93 Reset & ASR Polling
// ============================================================================

#[test]
fn test_m2_wd33c93_software_reset_and_asr_polling() {
    let mut ctrl = Wd33c93Controller::new();

    // Power-on state: ASR has INT and DBR set (0x81), interrupt asserted
    assert_ne!(ctrl.read_sasr() & asr::INT, 0, "ASR.INT must be set on power-on reset");
    assert_ne!(ctrl.read_sasr() & asr::DBR, 0, "ASR.DBR must be set on power-on reset");
    assert!(ctrl.interrupt_asserted, "Motherboard interrupt must be asserted");

    // Reading SCSI Status (register 0x18) clears interrupt
    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, scsi_status::RESET_ADVANCED_FEATURES, "Expected reset status 0x01");
    assert_eq!(ctrl.read_sasr() & asr::INT, 0, "Reading status must clear ASR.INT");
    assert!(!ctrl.interrupt_asserted, "Reading status must deassert interrupt line");

    // Re-trigger software reset: Command 0x00 to register 0x19
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::RESET);

    // Verify interrupt is re-asserted and status reloaded
    assert_ne!(ctrl.read_sasr() & asr::INT, 0, "ASR.INT must be asserted after reset command");
    assert!(ctrl.interrupt_asserted);

    ctrl.write_sasr(0x18);
    let status2 = ctrl.read_scmd();
    assert_eq!(status2, 0x01);
    assert_eq!(ctrl.read_sasr() & asr::INT, 0);
    assert!(!ctrl.interrupt_asserted);
}

#[test]
fn test_m2_wd33c93_sasr_pointer_masking_and_aliasing() {
    let mut ctrl = Wd33c93Controller::new();

    // SASR must mask input with 0x1F (5 bits)
    ctrl.write_sasr(0xFF);
    assert_eq!(ctrl.sasr, 0x1F);

    ctrl.write_sasr(0xE5); // 0xE5 & 0x1F = 0x05
    assert_eq!(ctrl.sasr, 0x05);

    // Destination ID aliasing: writing 0x16 must update 0x15, and vice versa
    ctrl.write_sasr(0x16);
    ctrl.write_scmd_byte(0x07);
    assert_eq!(ctrl.internal_regs[0x16], 0x07);
    assert_eq!(ctrl.internal_regs[0x15], 0x07);

    ctrl.write_sasr(0x15);
    ctrl.write_scmd_byte(0x02);
    assert_eq!(ctrl.internal_regs[0x15], 0x02);
    assert_eq!(ctrl.internal_regs[0x16], 0x02);
}

// ============================================================================
// 2. SCSI CDB Execution: TUR & INQUIRY
// ============================================================================

#[test]
fn test_m2_scsi_test_unit_ready_cdb_execution() {
    let mut ctrl = Wd33c93Controller::new();
    // Clear initial reset status
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // Write CDB byte 0: TEST UNIT READY (0x00)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::TEST_UNIT_READY);

    // Issue SELECT_ATN_TRANSFER (0x08)
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // Verify command completed successfully (Status 0x16) and interrupt asserted
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);
    assert!(ctrl.interrupt_asserted);

    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, scsi_status::SUCCESS, "TUR must return Command Complete (0x16)");
    assert_eq!(ctrl.read_sasr() & asr::INT, 0);
}

#[test]
fn test_m2_scsi_inquiry_cdb_execution() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // Write CDB byte 0: INQUIRY (0x12)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::INQUIRY);

    // Issue SELECT_ATN_TRANSFER
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // Check inquiry payload in data FIFO
    assert_eq!(ctrl.data_fifo.len(), 36, "Inquiry response must be 36 bytes");
    assert_eq!(ctrl.data_fifo[0], 0x00, "Device type: direct-access disk");
    assert_eq!(ctrl.data_fifo[1], 0x80, "RMB: Removable media pack");
    assert_eq!(ctrl.data_fifo[2], 0x02, "Version: ANSI SCSI-2");
    assert_eq!(ctrl.data_fifo[4], 31, "Additional length: 31 bytes");

    // Vendor: "SYMBOLIC"
    assert_eq!(&ctrl.data_fifo[8..16], b"SYMBOLIC");
    // Product: "XL1200 DISK     "
    assert_eq!(&ctrl.data_fifo[16..32], b"XL1200 DISK     ");
    // Revision: "0330" (FEP 3.30)
    assert_eq!(&ctrl.data_fifo[32..36], b"0330");

    // Check status completion
    ctrl.write_sasr(0x18);
    assert_eq!(ctrl.read_scmd(), scsi_status::SUCCESS);
}

// ============================================================================
// 3. Sector Geometry & SCSI READ(6) / READ(10) with DMA Transfer
// ============================================================================

#[test]
fn test_m2_sector_geometry_invariants() {
    assert_eq!(SECTOR_BYTES, 1280);
    assert_eq!(SECTOR_WORDS32, 320);
    assert_eq!(SECTOR_IVORY_WORDS, 256);
    assert_eq!(SECTOR_BYTES, SECTOR_WORDS32 * 4);
    assert_eq!(SECTOR_BYTES, SECTOR_IVORY_WORDS * 5);
}

#[test]
fn test_m2_memory_block_device_read_and_write() {
    let mut mem_dev = MemoryBlockDevice::new();
    let test_sector = [0x5Au8; SECTOR_BYTES];
    mem_dev.insert_sector(42, test_sector);

    assert_eq!(mem_dev.read_sector(42), Some(test_sector));
    assert_eq!(mem_dev.read_sector(99), None);

    let new_sector = [0xA5u8; SECTOR_BYTES];
    mem_dev.write_sector(99, &new_sector).unwrap();
    assert_eq!(mem_dev.read_sector(99), Some(new_sector));
}

#[test]
fn test_m2_scsi_read6_sector0_dma_to_memory() {
    // 1. Construct authentic FEP disk label for Sector 0
    let geom = DiskGeometry::preset_500mb();
    let label = DiskLabel::new(&geom, "SYMBOLICS-FEP").unwrap();
    let label_bytes = label.to_bytes();

    // 2. Put into virtual disk image
    let mut image_data = vec![0u8; SECTOR_BYTES * 10];
    image_data[0..ivory_disk::label::LABEL_SIZE_BYTES].copy_from_slice(&label_bytes);
    let disk = RawImageBlockDevice::new(image_data);

    // 3. Initialize controller and attach disk
    let mut ctrl = Wd33c93Controller::new();
    ctrl.attach_disk(disk);
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // 4. Issue READ(6) for LBA 0, count 1
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x04);
    ctrl.write_scmd_byte(0x00); // LBA bits 20:16
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x00); // LBA bits 15:8
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0x00); // LBA bits 7:0 (Sector 0)
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0x01); // Sector count: 1

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // 5. Verify FIFO loaded with 1,280 bytes
    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert_eq!(&ctrl.data_fifo[0..4], b"LABL");

    // 6. Arm DMA and transfer to guest RAM at physical address 0o00100000
    ctrl.arm_dma(0o00100000, 1280);
    let mut ram = HashMap::new();
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));

    assert_eq!(transferred, 1280);
    assert_eq!(ctrl.dma_byte_count, 0);
    assert!(ctrl.data_fifo.is_empty(), "FIFO must be empty after full transfer");

    // 7. Verify RAM words: 320 32-bit words (256 Ivory words)
    assert_eq!(ram.len(), 320);

    // Word 0 at 0o00100000 must be Big-Endian 0x4C41424C ("LABL")
    let word0 = ram.get(&0o00100000).expect("Word 0 must be present in RAM");
    assert_eq!(word0.data(), 0x4C41424C);
    assert_eq!(word0.tag(), DataType::Fixnum);
    assert_eq!(word0.cdr(), CdrCode::Next);

    // Word 1 at 0o00100001 must be version (1)
    let word1 = ram.get(&0o00100001).expect("Word 1 must be present in RAM");
    assert_eq!(word1.data(), 1);
}

#[test]
fn test_m2_scsi_read10_kernel_block_dma_transfer() {
    // 1. Construct authentic FEP Block Header for DPN 4
    let header = FepBlockHeader::new(100, 0);
    let header_bytes = header.to_bytes();

    let mut sector_data = [0u8; SECTOR_BYTES];
    sector_data[0..20].copy_from_slice(&header_bytes);
    // Add some known test payload words
    sector_data[20..24].copy_from_slice(&0x12345678u32.to_be_bytes());
    sector_data[24..28].copy_from_slice(&0xDEADBEEFu32.to_be_bytes());

    let mut disk_image = vec![0u8; SECTOR_BYTES * 10];
    disk_image[4 * SECTOR_BYTES..(4 + 1) * SECTOR_BYTES].copy_from_slice(&sector_data);
    let disk = RawImageBlockDevice::new(disk_image);

    // 2. Initialize controller and attach disk
    let mut ctrl = Wd33c93Controller::new();
    ctrl.attach_disk(disk);
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // 3. Issue READ(10) for 32-bit LBA 4, count 1
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_10);
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x00); // LBA bits 31:24
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0x00); // LBA bits 23:16
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0x00); // LBA bits 15:8
    ctrl.write_sasr(0x08);
    ctrl.write_scmd_byte(0x04); // LBA bits 7:0 (DPN 4)
    ctrl.write_sasr(0x09);
    ctrl.write_scmd_byte(0x00); // Transfer length high
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd_byte(0x01); // Transfer length low: 1 sector

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // 4. Verify FIFO contains "FEPF" block
    assert_eq!(ctrl.data_fifo.len(), 1280);
    assert_eq!(&ctrl.data_fifo[0..4], b"FEPF");

    // 5. Transfer to RAM at 0o00200000
    let mut ram = HashMap::new();
    ctrl.arm_dma(0o00200000, 1280);
    ctrl.transfer_dma_to_memory(&mut ram, Address(0o00200000));

    // Word 0 at 0o00200000 must be "FEPF" magic (0x46455046)
    let word0 = ram.get(&0o00200000).unwrap();
    assert_eq!(word0.data(), 0x46455046);

    // Word 1: Sequence number (100)
    let word1 = ram.get(&0o00200001).unwrap();
    assert_eq!(word1.data(), 100);

    // Word 2: Block index (0)
    let word2 = ram.get(&0o00200002).unwrap();
    assert_eq!(word2.data(), 0);

    // Word 3: Checkword A
    let word3 = ram.get(&0o00200003).unwrap();
    assert_eq!(word3.data(), header.checkword_a);

    // Word 4: Checkword B
    let word4 = ram.get(&0o00200004).unwrap();
    assert_eq!(word4.data(), header.checkword_b);

    // Word 5: Payload word 0 (0x12345678)
    let word5 = ram.get(&0o00200005).unwrap();
    assert_eq!(word5.data(), 0x12345678);

    // Word 6: Payload word 1 (0xDEADBEEF)
    let word6 = ram.get(&0o00200006).unwrap();
    assert_eq!(word6.data(), 0xDEADBEEF);
}

#[test]
fn test_m2_scsi_read6_count_zero_means_256_sectors() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0x00); // count = 0 per SCSI standard means 256 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // 256 sectors * 1,280 bytes = 327,680 bytes
    assert_eq!(ctrl.data_fifo.len(), 256 * 1280);
}

#[test]
fn test_m2_scsi_unsupported_opcode_sets_check_condition() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(0xFE); // invalid/unsupported opcode

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // ASR.INT must be asserted upon completion of command
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);
    assert!(ctrl.interrupt_asserted);

    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, scsi_status::CHECK_CONDITION, "Unsupported opcode must set Check Condition (0x22)");
    // Reading status must clear INT
    assert_eq!(ctrl.read_sasr() & asr::INT, 0);
    assert!(!ctrl.interrupt_asserted);
}

// ============================================================================
// 4. Merlin ESDI Stub & Motherboard I-Bus CSR
// ============================================================================

#[test]
fn test_m2_merlin_esdi_stub_probe_coexistence() {
    let mut stub = MerlinEsdiStub::new();

    // Fresh stub read returns clean ready/idle (0x0000_0001)
    let val = stub.read_csr();
    assert_eq!(val, 0x0000_0001, "ESDI CSR must return Ready=1, Busy=0, Fault=0");
    assert_eq!(stub.read_count, 1);

    // Multiple reads increment telemetry
    for _ in 0..99 {
        let v = stub.read_csr();
        assert_eq!(v, 0x0000_0001);
    }
    assert_eq!(stub.read_count, 100);

    // Configuration write stores value
    stub.write_csr(0x1234_5678);
    assert_eq!(stub.csr, 0x1234_5678);
    assert_eq!(stub.write_count, 1);
}

#[test]
fn test_m2_merlin_ibus_csr_clock_and_parity_modes() {
    let mut ibus = MerlinIBusCsr::new();

    // Default reset: 100MHz clock and parity check enabled (0x0000_0003)
    let val = ibus.read_csr();
    assert_eq!(val, ibus_bits::PARITY_ENABLE | ibus_bits::CLOCK_100MHZ);
    assert!(ibus.is_100mhz());
    assert!(ibus.is_parity_enabled());

    // Switch to 80MHz clock mode (clear bit 1)
    ibus.write_csr(ibus_bits::PARITY_ENABLE);
    assert!(!ibus.is_100mhz());
    assert!(ibus.is_parity_enabled());
    assert_eq!(ibus.read_csr(), ibus_bits::PARITY_ENABLE);
}

#[test]
fn test_m2_merlin_interrupt_ack_strobe_clears_irq() {
    let hw = HardwareManager::new();

    // On reset, scsi asserts interrupt
    assert!(hw.interrupt_pending.get(), "Hardware manager must report pending interrupt on reset");

    // Write strobe to MERLIN_INT_ACK_ADDR (0x0088ff86)
    let mut ram = HashMap::new();
    let handled = hw.write_word(
        MERLIN_INT_ACK_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
        &mut ram,
    );
    assert!(handled, "INT_ACK strobe write must be handled by HardwareManager");
    assert!(!hw.interrupt_pending.get(), "INT_ACK strobe must deassert interrupt line");
    assert!(!hw.scsi.borrow().interrupt_asserted);
}

// ============================================================================
// 5. SystemBus Interconnect, Zone 31 Normalization, & End-to-End Lifecycle
// ============================================================================

#[test]
fn test_m2_zone31_vma_to_pma_transparency() {
    let rom = RomImage::empty();
    let hw = HardwareManager::new();
    let bus = SystemBus::with_hardware(rom, hw);

    // Zone 31 VMA 0o370042040001 (0xF888_4001) should normalize to physical PMA 0x0088_4001
    assert_eq!(bus.normalize_pma(Address(0xF888_4001)), WD33C93_SASR_ADDR);
    assert_eq!(bus.normalize_pma(Address(WD33C93_SASR_ADDR)), WD33C93_SASR_ADDR);

    // Reading SASR via Zone 31 VMA returns ASR
    let word_vma = bus.read_word(Address(0xF888_4001));
    let word_pma = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_eq!(word_vma.data(), word_pma.data());
    assert_ne!(word_vma.data() & asr::INT as u32, 0);

    // Reading ESDI CSR via Zone 31 VMA 0xF888_C0E8
    let esdi_vma = bus.read_word(Address(0xF888_C0E8));
    let esdi_pma = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_vma.data(), 0x0000_0001);
    assert_eq!(esdi_pma.data(), 0x0000_0001);

    // Reading I-Bus CSR via Zone 31 VMA 0xF888_0036
    let ibus_vma = bus.read_word(Address(0xF888_0036));
    let ibus_pma = bus.read_word(Address(MERLIN_IBUS_CSR_ADDR));
    assert_eq!(ibus_vma.data(), 0x0000_0003);
    assert_eq!(ibus_pma.data(), 0x0000_0003);
}

#[test]
fn test_m2_full_system_bus_with_hardware_lifecycle() {
    // 1. Create a formatted virtual disk image with ivory-disk DiskLabel
    let geom = DiskGeometry::preset_500mb();
    let label = DiskLabel::new(&geom, "SYMBOLICS-FEP").unwrap();
    let mut disk_data = vec![0u8; SECTOR_BYTES * 20];
    disk_data[0..ivory_disk::label::LABEL_SIZE_BYTES].copy_from_slice(&label.to_bytes());
    let disk = RawImageBlockDevice::new(disk_data);

    // 2. Set up bus with hardware manager and attach disk
    let rom = RomImage::empty();
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(rom, hw);
    bus.attach_disk(disk);

    // 3. Step through firmware SASR/SCMD handshake via bus writes
    // Step 3a: Read SCSI Status to clear power-on reset
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x18));
    let reset_status = bus.read_word(Address(WD33C93_SCMD_ADDR));
    assert_eq!(reset_status.data(), 0x01);

    // Step 3b: Issue software reset command
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x19));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::RESET as u32));

    // Step 3c: Poll SASR for INT
    let asr_val = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_ne!(asr_val.data() & asr::INT as u32, 0);

    // Step 3d: Read status to acknowledge reset
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x18));
    let ack_status = bus.read_word(Address(WD33C93_SCMD_ADDR));
    assert_eq!(ack_status.data(), 0x01);

    // Step 3e: Set up READ(6) CDB for Sector 0 (LBA 0, count 1)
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

    // Step 3f: Trigger SELECT_ATN_TRANSFER
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x19));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::SELECT_ATN_TRANSFER as u32));

    // Step 3g: Verify command completion
    let completion_asr = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_ne!(completion_asr.data() & asr::INT as u32, 0);

    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x18));
    let comp_status = bus.read_word(Address(WD33C93_SCMD_ADDR));
    assert_eq!(comp_status.data(), scsi_status::SUCCESS as u32);

    // Step 3h: Arm DMA to transfer Sector 0 into physical RAM at 0o00100000
    bus.arm_scsi_dma(0o00100000, 1280);
    bus.write_word(Address(MERLIN_SCSI_DMA_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 1280));

    // 4. Verify RAM content: Sector 0 DiskLabel header
    let word0 = bus.read_word(Address(0o00100000));
    assert_eq!(word0.data(), 0x4C41424C, "Word 0 must be 'LABL' magic");
    assert_eq!(word0.tag(), DataType::Fixnum);

    let word1 = bus.read_word(Address(0o00100001));
    assert_eq!(word1.data(), 1, "Word 1 must be label version 1");

    // 5. Verify ESDI stub remains independent and accessible on the same bus
    let esdi_val = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_val.data(), 0x0000_0001);
}
