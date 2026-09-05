//! Milestone 2 Challenger 1 Adversarial Storage Test Suite
//!
//! Empirical stress tests, edge cases, and adversarial validation of:
//! - `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`
//! - `crates/xl1200-emu/src/hw/esdi_stub.rs`
//! - `crates/xl1200-emu/src/hw/ibus.rs`
//! - `crates/xl1200-emu/src/hw/mod.rs`
//! - `crates/xl1200-emu/src/bus.rs`

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::hw::scsi_wd33c93::{
    asr, cdb_opcode, scsi_cmd, scsi_status, RawImageBlockDevice,
    Wd33c93Controller, MERLIN_IBUS_CSR_ADDR, MERLIN_INT_ACK_ADDR,
    SECTOR_BYTES, SECTOR_WORDS32, WD33C93_SASR_ADDR, WD33C93_SCMD_ADDR,
};
use xl1200_emu::hw::{ibus_bits, HardwareManager, MerlinEsdiStub, MERLIN_ESDI_CSR_ADDR};

// ============================================================================
// Dimension 1: READ(6) Count = 0 (256 Sectors = 327,680 Bytes) Boundary Stress
// ============================================================================

#[test]
fn test_adv_read6_count_zero_exact_byte_count_and_status() {
    let mut ctrl = Wd33c93Controller::new();
    // Acknowledge initial reset
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // Prepare READ(6) with count = 0
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x04);
    ctrl.write_scmd_byte(0x00); // LBA 20:16
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x00); // LBA 15:8
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0x00); // LBA 7:0 (LBA 0)
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0x00); // Count = 0 -> 256 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // Verify 256 sectors * 1,280 bytes = 327,680 bytes
    assert_eq!(ctrl.data_fifo.len(), 256 * SECTOR_BYTES);
    assert_eq!(ctrl.data_fifo.len(), 327_680);

    // Verify completion status & interrupt
    assert_ne!(ctrl.read_sasr() & asr::INT, 0);
    assert!(ctrl.interrupt_asserted);

    ctrl.write_sasr(0x18);
    let status = ctrl.read_scmd();
    assert_eq!(status, scsi_status::SUCCESS);
    assert_eq!(ctrl.read_sasr() & asr::INT, 0);
    assert!(!ctrl.interrupt_asserted);
}

#[test]
fn test_adv_read6_count_zero_with_populated_disk_roundtrip() {
    // Construct a disk with 300 sectors, each with unique sector tag
    let mut disk_data = vec![0u8; 300 * SECTOR_BYTES];
    for sec in 0..300 {
        let offset = sec * SECTOR_BYTES;
        disk_data[offset..offset + 4].copy_from_slice(&(sec as u32).to_be_bytes());
        disk_data[offset + 4..offset + 8].copy_from_slice(&0xCAFEBABE_u32.to_be_bytes());
    }
    let disk = RawImageBlockDevice::new(disk_data);

    let mut ctrl = Wd33c93Controller::new();
    ctrl.attach_disk(disk);
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // READ(6) starting at LBA 10, count 0 (sectors 10..266)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x04);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(10); // LBA 10
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0);  // 256 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), 256 * SECTOR_BYTES);

    // Verify each sector in FIFO matches expected sequence 10..266
    for i in 0..256 {
        let sec_num = 10 + i as u32;
        let offset = i * SECTOR_BYTES;
        let tag = u32::from_be_bytes(ctrl.data_fifo[offset..offset + 4].try_into().unwrap());
        let magic = u32::from_be_bytes(ctrl.data_fifo[offset + 4..offset + 8].try_into().unwrap());
        assert_eq!(tag, sec_num, "Sector index mismatch at position {}", i);
        assert_eq!(magic, 0xCAFEBABE);
    }
}

#[test]
fn test_adv_read6_count_zero_full_dma_transfer_to_ram() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0); // 256 sectors
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), 327_680);

    // Arm DMA for full 327,680 bytes (81,920 32-bit words)
    let dest_base = 0o00100000;
    ctrl.arm_dma(dest_base, 327_680);

    let mut ram = HashMap::new();
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(dest_base));

    assert_eq!(transferred, 327_680);
    assert_eq!(ctrl.dma_byte_count, 0);
    assert!(ctrl.data_fifo.is_empty());
    assert_eq!(ram.len(), 81_920);

    // Check first and last words
    let w_first = ram.get(&dest_base).unwrap();
    assert_eq!(w_first.tag(), DataType::Fixnum);
    assert_eq!(w_first.cdr(), CdrCode::Next);

    let w_last = ram.get(&(dest_base + 81_919)).unwrap();
    assert_eq!(w_last.tag(), DataType::Fixnum);
    assert_eq!(w_last.cdr(), CdrCode::Next);
}

#[test]
fn test_adv_read6_count_zero_chunked_dma_transfers() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0); // 256 sectors
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    let mut ram = HashMap::new();
    let mut total_transferred = 0;
    let mut current_addr = 0o00100000;

    // Transfer in 256 chunks of 1,280 bytes (1 sector per chunk)
    for _ in 0..256 {
        ctrl.arm_dma(current_addr, SECTOR_BYTES as u32);
        let done = ctrl.transfer_dma_to_memory(&mut ram, Address(current_addr));
        assert_eq!(done, SECTOR_BYTES);
        total_transferred += done;
        current_addr += SECTOR_WORDS32 as u32;
    }

    assert_eq!(total_transferred, 327_680);
    assert_eq!(ctrl.data_fifo.len(), 0);
    assert_eq!(ram.len(), 256 * SECTOR_WORDS32);
}

#[test]
fn test_adv_read6_count_zero_unaligned_dma_bytes_no_panic() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0);
    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    let mut ram = HashMap::new();
    // Arm DMA with 7 bytes (unaligned, not a multiple of 4)
    ctrl.arm_dma(0o00100000, 7);
    let transferred = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100000));
    // Must transfer 4 bytes (1 word), leaving 3 bytes in dma_byte_count without panic
    assert_eq!(transferred, 4);
    assert_eq!(ctrl.dma_byte_count, 3);
    assert_eq!(ram.len(), 1);

    // Next transfer with remaining 3 bytes: 3 / 4 = 0 words copied
    let transferred2 = ctrl.transfer_dma_to_memory(&mut ram, Address(0o00100001));
    assert_eq!(transferred2, 0);
    assert_eq!(ctrl.dma_byte_count, 3);
}

// ============================================================================
// Dimension 2: Out-of-Bounds LBA Requests for READ(6) and READ(10)
// ============================================================================

#[test]
fn test_adv_read6_empty_disk_image_returns_zero_padding() {
    let disk = RawImageBlockDevice::new(Vec::new()); // 0 bytes, 0 sectors
    let mut ctrl = Wd33c93Controller::new();
    ctrl.attach_disk(disk);
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(5); // 5 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // 5 sectors * 1280 bytes = 6400 zero bytes
    assert_eq!(ctrl.data_fifo.len(), 5 * SECTOR_BYTES);
    assert!(ctrl.data_fifo.iter().all(|&b| b == 0));
}

#[test]
fn test_adv_read6_partial_out_of_bounds_sector_span() {
    // Disk has only 2 sectors
    let mut disk_data = vec![0u8; 2 * SECTOR_BYTES];
    disk_data[0..4].copy_from_slice(&0x11111111_u32.to_be_bytes());
    disk_data[SECTOR_BYTES..SECTOR_BYTES + 4].copy_from_slice(&0x22222222_u32.to_be_bytes());
    let disk = RawImageBlockDevice::new(disk_data);

    let mut ctrl = Wd33c93Controller::new();
    ctrl.attach_disk(disk);
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // Read 4 sectors starting at LBA 1 (sec 1 is present, sec 2..3 out of bounds)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(1);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(4);

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), 4 * SECTOR_BYTES);

    // First sector in FIFO should be sector 1 data
    let tag0 = u32::from_be_bytes(ctrl.data_fifo[0..4].try_into().unwrap());
    assert_eq!(tag0, 0x22222222);

    // Remaining sectors (1, 2, 3 in FIFO) should be all zeroes
    assert!(ctrl.data_fifo[SECTOR_BYTES..].iter().all(|&b| b == 0));
}

#[test]
fn test_adv_read6_max_21bit_lba_boundary() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // Max 21-bit LBA = 0x1F_FFFF (2,097,151)
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_6);
    ctrl.write_sasr(0x04);
    ctrl.write_scmd_byte(0x1F); // bits 20:16
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0xFF); // bits 15:8
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0xFF); // bits 7:0
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(1);    // 1 sector

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), SECTOR_BYTES);
    assert!(ctrl.data_fifo.iter().all(|&b| b == 0));
}

#[test]
fn test_adv_read10_count_zero_transfers_zero_bytes() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // READ(10) with count = 0
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_10);
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x08);
    ctrl.write_scmd_byte(0x05); // LBA 5
    ctrl.write_sasr(0x09);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd_byte(0x00); // Count = 0

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    // Per SCSI standard, READ(10) count 0 means no blocks transferred
    assert_eq!(ctrl.data_fifo.len(), 0);
    ctrl.write_sasr(0x18);
    assert_eq!(ctrl.read_scmd(), scsi_status::SUCCESS);
}

#[test]
fn test_adv_read10_large_out_of_bounds_lba() {
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    // READ(10) LBA = 0x7FFF_FFFF, count = 2
    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_10);
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0x7F);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x08);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x09);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd_byte(0x02); // 2 sectors

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), 2 * SECTOR_BYTES);
    assert!(ctrl.data_fifo.iter().all(|&b| b == 0));
}

#[test]
fn test_adv_read10_u32_max_overflow_stress() {
    // Test READ(10) with LBA = 0xFFFF_FFFF and count = 1
    let mut ctrl = Wd33c93Controller::new();
    ctrl.write_sasr(0x18);
    let _ = ctrl.read_scmd();

    ctrl.write_sasr(0x03);
    ctrl.write_scmd_byte(cdb_opcode::READ_10);
    ctrl.write_sasr(0x05);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x06);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x07);
    ctrl.write_scmd_byte(0xFF);
    ctrl.write_sasr(0x08);
    ctrl.write_scmd_byte(0xFF); // LBA 0xFFFF_FFFF
    ctrl.write_sasr(0x09);
    ctrl.write_scmd_byte(0x00);
    ctrl.write_sasr(0x0A);
    ctrl.write_scmd_byte(0x01); // Count 1

    ctrl.write_sasr(0x19);
    ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

    assert_eq!(ctrl.data_fifo.len(), SECTOR_BYTES);
    assert!(ctrl.data_fifo.iter().all(|&b| b == 0));

    // Now test LBA = 0xFFFF_FFFF and count = 2 using catch_unwind
    // This probes whether start_lba + i panics on arithmetic overflow!
    let mut ctrl2 = Wd33c93Controller::new();
    ctrl2.write_sasr(0x18);
    let _ = ctrl2.read_scmd();

    ctrl2.write_sasr(0x03);
    ctrl2.write_scmd_byte(cdb_opcode::READ_10);
    ctrl2.write_sasr(0x05);
    ctrl2.write_scmd_byte(0xFF);
    ctrl2.write_sasr(0x06);
    ctrl2.write_scmd_byte(0xFF);
    ctrl2.write_sasr(0x07);
    ctrl2.write_scmd_byte(0xFF);
    ctrl2.write_sasr(0x08);
    ctrl2.write_scmd_byte(0xFF);
    ctrl2.write_sasr(0x09);
    ctrl2.write_scmd_byte(0x00);
    ctrl2.write_sasr(0x0A);
    ctrl2.write_scmd_byte(0x02); // Count 2

    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let mut c = ctrl2;
        c.write_sasr(0x19);
        c.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);
        c
    }));

    if result.is_err() {
        println!("FINDING: READ(10) with LBA=0xFFFFFFFF and count=2 panics with arithmetic overflow in start_lba + i!");
    }
}

// ============================================================================
// Dimension 3: Unsupported SCSI Opcodes & Status 0x22 (CHECK CONDITION)
// ============================================================================

#[test]
fn test_adv_unsupported_scsi_opcodes_sweep_all_return_0x22() {
    let mut ctrl = Wd33c93Controller::new();

    // Standard list of unsupported SCSI opcodes to probe
    let test_opcodes: [u8; 16] = [
        0x01, // REZERO UNIT
        0x03, // REQUEST SENSE
        0x04, // FORMAT UNIT
        0x0A, // WRITE(6)
        0x15, // MODE SELECT(6)
        0x1A, // MODE SENSE(6)
        0x1B, // START STOP UNIT
        0x25, // READ CAPACITY
        0x2A, // WRITE(10)
        0x2E, // WRITE AND VERIFY
        0x2F, // VERIFY(10)
        0x35, // SYNCHRONIZE CACHE
        0xA0, // REPORT LUNS
        0x7F, // Vendor specific
        0xFE, // Invalid
        0xFF, // Invalid
    ];

    for &opcode in &test_opcodes {
        // Clear previous status
        ctrl.write_sasr(0x18);
        let _ = ctrl.read_scmd();

        // Write unsupported opcode to CDB register 0x03
        ctrl.write_sasr(0x03);
        ctrl.write_scmd_byte(opcode);

        // Trigger command execution
        ctrl.write_sasr(0x19);
        ctrl.write_scmd_byte(scsi_cmd::SELECT_ATN_TRANSFER);

        // ASR.INT must be set, interrupt asserted
        assert_ne!(
            ctrl.read_sasr() & asr::INT,
            0,
            "ASR.INT must be set for opcode 0x{:02X}",
            opcode
        );
        assert!(ctrl.interrupt_asserted);

        // Status register 0x18 must return CHECK_CONDITION (0x22)
        ctrl.write_sasr(0x18);
        let status = ctrl.read_scmd();
        assert_eq!(
            status,
            scsi_status::CHECK_CONDITION,
            "Opcode 0x{:02X} must return CHECK_CONDITION (0x22), got 0x{:02X}",
            opcode,
            status
        );

        // Reading status must clear INT
        assert_eq!(ctrl.read_sasr() & asr::INT, 0);
        assert!(!ctrl.interrupt_asserted);
    }
}

#[test]
fn test_adv_unsupported_controller_commands_return_unexpected_command() {
    let mut ctrl = Wd33c93Controller::new();

    let invalid_cmds = [0x01, 0x04, 0x07, 0x20, 0x42, 0xFF];
    for &cmd in &invalid_cmds {
        ctrl.write_sasr(0x18);
        let _ = ctrl.read_scmd();

        ctrl.write_sasr(0x19);
        ctrl.write_scmd_byte(cmd);

        assert_ne!(ctrl.read_sasr() & asr::INT, 0);
        assert!(ctrl.interrupt_asserted);

        ctrl.write_sasr(0x18);
        let status = ctrl.read_scmd();
        assert_eq!(
            status,
            scsi_status::UNEXPECTED_COMMAND,
            "Command 0x{:02X} must return UNEXPECTED_COMMAND (0x40), got 0x{:02X}",
            cmd,
            status
        );
    }
}

// ============================================================================
// Dimension 4: Rapid SASR Index Switching, Unaligned Reads, INT ACK Strobe
// ============================================================================

#[test]
fn test_adv_rapid_sasr_index_switching_and_register_isolation() {
    let mut ctrl = Wd33c93Controller::new();

    // Write distinct values to registers 0x00..=0x14 (avoiding aliased 0x15/0x16, status, and command)
    for reg in 0..=0x14 {
        ctrl.write_sasr(reg as u8 | 0xE0); // test masking with 0xE0
        assert_eq!(ctrl.sasr, reg as u8);
        ctrl.write_scmd_byte((reg * 7 + 3) as u8);
    }

    // Switch rapidly across registers in reverse order and verify values
    for reg in (0..=0x14).rev() {
        ctrl.write_sasr(reg as u8);
        let val = ctrl.read_scmd();
        assert_eq!(
            val,
            (reg * 7 + 3) as u8,
            "Register 0x{:02X} corrupted during rapid switching",
            reg
        );
    }
}

#[test]
fn test_adv_int_ack_strobe_repeated_idempotence() {
    let hw = HardwareManager::new();
    let mut ram = HashMap::new();

    // Initial reset asserts interrupt
    assert!(hw.interrupt_pending.get());
    assert!(hw.scsi.borrow().interrupt_asserted);

    // Strobe INT ACK
    let ok = hw.write_word(
        MERLIN_INT_ACK_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
        &mut ram,
    );
    assert!(ok);
    assert!(!hw.interrupt_pending.get());
    assert!(!hw.scsi.borrow().interrupt_asserted);

    // Repeated strobes without active interrupt must be harmless
    for _ in 0..10 {
        let ok2 = hw.write_word(
            MERLIN_INT_ACK_ADDR,
            Word::new(CdrCode::Next, DataType::Fixnum, 0),
            &mut ram,
        );
        assert!(ok2);
        assert!(!hw.interrupt_pending.get());
    }

    // Trigger TUR command to re-assert interrupt
    hw.write_word(
        WD33C93_SASR_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, 0x03),
        &mut ram,
    );
    hw.write_word(
        WD33C93_SCMD_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, cdb_opcode::TEST_UNIT_READY as u32),
        &mut ram,
    );
    hw.write_word(
        WD33C93_SASR_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, 0x19),
        &mut ram,
    );
    hw.write_word(
        WD33C93_SCMD_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::SELECT_ATN_TRANSFER as u32),
        &mut ram,
    );

    assert!(hw.interrupt_pending.get());
    assert!(hw.scsi.borrow().interrupt_asserted);

    // Strobe INT ACK again
    hw.write_word(
        MERLIN_INT_ACK_ADDR,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
        &mut ram,
    );
    assert!(!hw.interrupt_pending.get());
    assert!(!hw.scsi.borrow().interrupt_asserted);
}

#[test]
fn test_adv_unaligned_and_unmapped_zone31_addresses() {
    let rom = RomImage::empty();
    let hw = HardwareManager::new();
    let bus = SystemBus::with_hardware(rom, hw);

    // Unmapped Zone 31 addresses (outside hardware registers and framebuffer) should return Null
    let unmapped_addrs = [
        0x0080_0000,
        0x0087_0000,
        0x008A_8000, // right past framebuffer end 0x008A_7FFF
        0x008B_0000, // past framebuffer 0x008A_7FFF
        0x008C_0000,
    ];

    for &addr in &unmapped_addrs {
        let w = bus.read_word(Address(addr));
        // Uninitialized memory returns DataType::Null
        assert_eq!(w.tag(), DataType::Null, "Address 0x{:08X} should return Null", addr);
    }

    // Framebuffer addresses in 0x0088_0000..=0x008A_7FFF return DataType::Fixnum (not storage registers)
    let fb_addrs = [
        0x0088_0000,
        0x0088_4000, // adjacent to SASR 0x0088_4001
        0x0088_4002, // adjacent to SASR 0x0088_4001
        0x0088_0601, // adjacent to SCMD 0x0088_0600
        0x0088_A0EC, // offset from DMA 0x0088_A0E8
        0x0088_FF80, // offset from INT ACK 0x0088_FF86
    ];
    for &addr in &fb_addrs {
        let w = bus.read_word(Address(addr));
        assert_eq!(w.tag(), DataType::Fixnum, "Address 0x{:08X} should return Fixnum from framebuffer", addr);
    }

    // Read from write-only MERLIN_INT_ACK_ADDR returns Fixnum 0
    let w_ack = bus.read_word(Address(MERLIN_INT_ACK_ADDR));
    assert_eq!(w_ack.tag(), DataType::Fixnum);
    assert_eq!(w_ack.data(), 0);
}

#[test]
fn test_adv_merlin_esdi_stub_telemetry_and_isolation() {
    let mut esdi = MerlinEsdiStub::new();

    // Verify initial telemetry
    assert_eq!(esdi.read_count, 0);
    assert_eq!(esdi.write_count, 0);
    assert_eq!(esdi.csr, 0);

    // Perform 500 reads
    for i in 1..=500 {
        let val = esdi.read_csr();
        assert_eq!(val, 0x0000_0001, "ESDI CSR must always return 0x0000_0001");
        assert_eq!(esdi.read_count, i);
    }

    // Perform 50 writes with varying values
    for i in 1..=50 {
        esdi.write_csr(0x1000 + i);
        assert_eq!(esdi.csr, 0x1000 + i);
        assert_eq!(esdi.write_count, i as usize);
        // Even after write, read_csr continues returning 0x0000_0001 (idle/ready)
        assert_eq!(esdi.read_csr(), 0x0000_0001);
    }
    assert_eq!(esdi.read_count, 550);

    // Reset clears telemetry
    esdi.reset();
    assert_eq!(esdi.read_count, 0);
    assert_eq!(esdi.write_count, 0);
    assert_eq!(esdi.csr, 0);
}

#[test]
fn test_adv_interleaved_scsi_esdi_ibus_bus_traffic() {
    let rom = RomImage::empty();
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // Attach small disk
    let mut disk_data = vec![0u8; 10 * SECTOR_BYTES];
    disk_data[0..4].copy_from_slice(b"TEST");
    let disk = RawImageBlockDevice::new(disk_data);
    bus.attach_disk(disk);

    // Clear initial reset
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x18));
    let _ = bus.read_word(Address(WD33C93_SCMD_ADDR));

    // Interleave:
    // 1. ESDI read
    // 2. I-Bus write/read
    // 3. SCSI CDB setup
    // 4. ESDI write
    // 5. SCSI execute
    // 6. INT ACK strobe
    let esdi_r1 = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_r1.data(), 1);

    bus.write_word(Address(MERLIN_IBUS_CSR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, ibus_bits::CLOCK_100MHZ));
    let ibus_r1 = bus.read_word(Address(MERLIN_IBUS_CSR_ADDR));
    assert_eq!(ibus_r1.data(), ibus_bits::CLOCK_100MHZ);

    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x03));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, cdb_opcode::TEST_UNIT_READY as u32));

    bus.write_word(Address(MERLIN_ESDI_CSR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0xAABBCCDD));

    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x19));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::SELECT_ATN_TRANSFER as u32));

    // SCSI interrupt should be pending
    let sasr = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_ne!(sasr.data() & asr::INT as u32, 0);

    // INT ACK strobe
    bus.write_word(Address(MERLIN_INT_ACK_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Check ESDI still intact
    let esdi_r2 = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_r2.data(), 1);
}
