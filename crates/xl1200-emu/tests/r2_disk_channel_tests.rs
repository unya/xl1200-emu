//! Milestone 2 Requirement 2 (R2) Automated Test Suite:
//! Authentic 1280-Byte DiskChannel & Partition Mounting.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use std::path::PathBuf;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::life_support::comm_area::{
    self, slot, to_emb_ptr, NULL_EMB_PTR, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::disk::{
    DiskBacking, DiskChannel, DiskCmd, DiskStatus, FEP_PAGE_SIZE,
    HFS_RAW_FEP0_OFFSET, MACIVORY_APM_FEP0_OFFSET, WORDS_PER_PAGE_32, WORDS_PER_PAGE_40,
};

fn find_macivory_image() -> Option<PathBuf> {
    for candidate in &[
        "macivory/MacIvory_Virginal_9GB.img",
        "../../macivory/MacIvory_Virginal_9GB.img",
    ] {
        let p = PathBuf::from(candidate);
        if p.exists() {
            return Some(p);
        }
    }
    None
}

fn find_fep0_raw_image() -> Option<PathBuf> {
    for candidate in &[
        "macivory/macivory_fep0.raw",
        "../../macivory/macivory_fep0.raw",
    ] {
        let p = PathBuf::from(candidate);
        if p.exists() {
            return Some(p);
        }
    }
    None
}

// ============================================================================
// Test 1: Authentic 1280-Byte Page Offsets
// ============================================================================
#[test]
fn test_r2_disk_channel_1280_byte_page_offsets() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    // Create 120-page memory backing
    let total_bytes = 120 * FEP_PAGE_SIZE as usize;
    let mut mem = vec![0u8; total_bytes];

    // Seed distinct markers at authentic 1280-byte offsets
    let markers: [(u32, u32); 4] = [
        (0, 0x1122_3344),
        (1, 0x2233_4455),
        (65, 0x6565_6565),
        (100, 0x9988_7766),
    ];

    for &(dpn, val) in &markers {
        let offset = (dpn as u64 * FEP_PAGE_SIZE) as usize;
        mem[offset..offset + 4].copy_from_slice(&val.to_be_bytes());
    }

    let mut disk = DiskChannel::new_memory_with_offset(&mut bus, disk_addr, 0, 0, 120, mem);

    for &(dpn, expected_val) in &markers {
        // Read DPN
        bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
        bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, dpn));
        bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
        bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 DAP
        bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
        bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

        disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        disk.poll(&mut bus);

        assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
        assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

        let read_val = bus.read_word(buf_addr).data();
        assert_eq!(
            read_val, expected_val,
            "DPN {dpn} did not read from authentic offset {off}",
            off = dpn as u64 * FEP_PAGE_SIZE
        );
    }

    // Now test write byte offset: write to DPN 65
    bus.write_word(buf_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0xAABB_CCDD));
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 65));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 1));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    if let DiskBacking::Memory(ref m) = disk.backing {
        let off65 = (65 * FEP_PAGE_SIZE) as usize;
        assert_eq!(&m[off65..off65 + 4], &[0xAA, 0xBB, 0xCC, 0xDD]);
        // Confirm page 64 and page 66 boundaries are untouched
        let off64 = (64 * FEP_PAGE_SIZE) as usize;
        assert_eq!(&m[off64..off64 + 4], &[0, 0, 0, 0]);
        let off66 = (66 * FEP_PAGE_SIZE) as usize;
        assert_eq!(&m[off66..off66 + 4], &[0, 0, 0, 0]);
    } else {
        panic!("Expected DiskBacking::Memory");
    }
}

// ============================================================================
// Test 2: Untagged 32-Bit Buffered I/O (320 Words / Page)
// ============================================================================
#[test]
fn test_r2_disk_channel_untagged_32bit_buffered_io() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let write_buf_addr = Address(0o001060000);
    let read_buf_addr = Address(0o001070000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 20);

    // Populate 320 distinct words in guest memory for buffered write
    for i in 0..WORDS_PER_PAGE_32 {
        let val = 0x1000_0000 | (i * 0x1234);
        bus.write_word(write_buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, val));
    }

    // Submit %toy-disk-write: #o22 (18) = cmd 2 (Write), buffered=1, tagged=0
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 0o22));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 5)); // Page 5
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 DAP
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(write_buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_32));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Clear read buffer in guest memory
    for i in 0..WORDS_PER_PAGE_32 {
        bus.write_word(read_buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }

    // Submit %toy-disk-read: #o21 (17) = cmd 1 (Read), buffered=1, tagged=0
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 0o21));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 5));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(read_buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_32));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify all 320 words match perfectly with CdrCode::Next and DataType::Fixnum
    for i in 0..WORDS_PER_PAGE_32 {
        let expected_val = 0x1000_0000 | (i * 0x1234);
        let w = bus.read_word(read_buf_addr + i);
        assert_eq!(w.cdr(), CdrCode::Next);
        assert_eq!(w.tag(), DataType::Fixnum);
        assert_eq!(w.data(), expected_val, "Mismatch at word {i}");
    }
}

// ============================================================================
// Test 3: Tagged 40-Bit I/O (256 Words / Page, 5 Bytes / Word)
// ============================================================================
#[test]
fn test_r2_disk_channel_tagged_40bit_io() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let write_buf_addr = Address(0o001060000);
    let read_buf_addr = Address(0o001070000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // Create 256 tagged words with varied CDR codes and DataTypes
    let dtps = [
        DataType::Fixnum,
        DataType::SingleFloat,
        DataType::Character,
        DataType::Symbol,
        DataType::Locative,
        DataType::List,
    ];
    let cdrs = [CdrCode::Next, CdrCode::Nil, CdrCode::Jump];

    for i in 0..WORDS_PER_PAGE_40 {
        let cdr = cdrs[(i as usize) % cdrs.len()];
        let dtp = dtps[(i as usize) % dtps.len()];
        let val = (i * 0x1000) ^ 0xCAFE_BABE;
        bus.write_word(write_buf_addr + i, Word::new(cdr, dtp, val));
    }

    // Submit tagged write: op = 2 | 0x08 = 0x0A (cmd 2, tagged = 1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 2 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 2)); // Page 2
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 DAP
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(write_buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_40));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify 5-byte packing on disk backing
    if let DiskBacking::Memory(ref mem) = disk.backing {
        let base_off = (2 * FEP_PAGE_SIZE) as usize;
        for i in 0..WORDS_PER_PAGE_40 {
            let off = base_off + (i as usize) * 5;
            let expected_cdr = cdrs[(i as usize) % cdrs.len()];
            let expected_dtp = dtps[(i as usize) % dtps.len()];
            let expected_val = (i * 0x1000) ^ 0xCAFE_BABE;

            let b0123 = u32::from_be_bytes([mem[off], mem[off + 1], mem[off + 2], mem[off + 3]]);
            let tag_b = mem[off + 4];
            let actual_cdr = CdrCode::from_bits((tag_b >> 6) & 0x3);
            let actual_dtp = DataType::from_bits(tag_b & 0x3F);

            assert_eq!(b0123, expected_val);
            assert_eq!(actual_cdr, expected_cdr);
            assert_eq!(actual_dtp, expected_dtp);
        }
    }

    // Submit tagged read: op = 1 | 0x08 = 0x09 (cmd 1, tagged = 1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(read_buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_40));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify all 256 words reconstructed with perfect CDR, DTP, and payload
    for i in 0..WORDS_PER_PAGE_40 {
        let expected_cdr = cdrs[(i as usize) % cdrs.len()];
        let expected_dtp = dtps[(i as usize) % dtps.len()];
        let expected_val = (i * 0x1000) ^ 0xCAFE_BABE;

        let w = bus.read_word(read_buf_addr + i);
        assert_eq!(w.cdr(), expected_cdr, "CDR mismatch at word {i}");
        assert_eq!(w.tag(), expected_dtp, "DataType mismatch at word {i}");
        assert_eq!(w.data(), expected_val, "Payload mismatch at word {i}");
    }
}

// ============================================================================
// Test 4: Multi-DAP Scatter-Gather I/O
// ============================================================================
#[test]
fn test_r2_disk_channel_multi_dap_scatter_gather() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 20);

    // 4 source buffers of 80 words each = 320 words total (1 page)
    let bufs = [
        Address(0o001060000),
        Address(0o001061000),
        Address(0o001062000),
        Address(0o001063000),
    ];

    for (buf_idx, &buf) in bufs.iter().enumerate() {
        for i in 0..80 {
            let val = ((buf_idx as u32 + 1) << 24) | i;
            bus.write_word(buf + i, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Submit multi-DAP write with 4 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 7)); // Page 7
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 4)); // 4 DAPs

    for (dap_idx, &buf) in bufs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 80));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Read back using 4 destination buffers
    let rbufs = [
        Address(0o001070000),
        Address(0o001071000),
        Address(0o001072000),
        Address(0o001073000),
    ];

    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 4));

    for (dap_idx, &rbuf) in rbufs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rbuf)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 80));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify all 4 destination buffers received the correct chunk
    for (buf_idx, &rbuf) in rbufs.iter().enumerate() {
        for i in 0..80 {
            let expected_val = ((buf_idx as u32 + 1) << 24) | i;
            assert_eq!(bus.read_word(rbuf + i).data(), expected_val);
        }
    }

    // Test DAP skipping null or zero-word entries
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 3)); // 3 DAPs
    // DAP 0: valid 40 words
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rbufs[0])));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 40));
    // DAP 1: null pointer (skipped)
    bus.write_word(cmd_addr + 10, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
    bus.write_word(cmd_addr + 11, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    // DAP 2: valid 40 words
    bus.write_word(cmd_addr + 12, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rbufs[1])));
    bus.write_word(cmd_addr + 13, Word::new(CdrCode::Next, DataType::Fixnum, 40));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
}

// ============================================================================
// Test 5: DiskSignal Completion Handshake Assertion
// ============================================================================
#[test]
fn test_r2_disk_channel_disk_signal_assertion() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // Verify status_queue signal is initialized to 4
    assert_eq!(disk.status_queue.signal, 4);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    // Explicitly zero out HOST_TO_GUEST_SIGNALS
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Queue and poll a command
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Reset.opcode()));
    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    // Check that DiskSignal (0x0000_0010) is asserted
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & comm_area::signal::DISK, 0, "DiskSignal bit 4 must be asserted in HOST_TO_GUEST_SIGNALS");
}

// ============================================================================
// Test 6: MacIvory APM Mounting (MacIvory_Virginal_9GB.img)
// ============================================================================
#[test]
fn test_r2_disk_channel_macivory_apm_mounting() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open MacIvory APM virtual disk");

    // 1. Verify auto-detected base offset and page count
    assert_eq!(
        disk.base_offset, MACIVORY_APM_FEP0_OFFSET,
        "APM FEP0 partition base offset must be 0x87d4bb00"
    );
    assert_eq!(
        disk.number_of_pages, 1_675_873,
        "MacIvory FEP0 partition must report 1,675,873 pages"
    );

    // 2. Read DPN 65 (FEP Root Directory Header)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 65));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    let magic65 = bus.read_word(buf_addr).data();
    // In big-endian integer, b"DPEF" is 0x44504546 (or b"FEPD" 0x46455044)
    assert!(
        magic65 == 0x4450_4546 || magic65 == 0x4645_5044,
        "DPN 65 must contain DPEF or FEPD directory magic, found {magic65:#010X}"
    );

    // 3. Read DPN 66 (FEP Disk Label Header)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 66));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    let magic66 = bus.read_word(buf_addr).data();
    // b"FPEF" is 0x46504546 (or b"FEPF" 0x46455046)
    assert!(
        magic66 == 0x4650_4546 || magic66 == 0x4645_5046,
        "DPN 66 must contain FPEF or FEPF label magic, found {magic66:#010X}"
    );

    // 4. Read DPN 860 (I328-LOADERS.FLOD extent start)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 860));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
}

// ============================================================================
// Test 7: MacIvory Raw Partition Mounting (macivory_fep0.raw)
// ============================================================================
#[test]
fn test_r2_disk_channel_macivory_fep0_raw_mounting() {
    let raw_path = match find_fep0_raw_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] macivory_fep0.raw not present in workspace");
            return;
        }
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, raw_path)
        .expect("Failed to open raw FEP0 virtual disk");

    // 1. Verify auto-detected base offset is 1024 (HFS boot blocks skip)
    assert_eq!(
        disk.base_offset, HFS_RAW_FEP0_OFFSET,
        "Raw FEP0 partition base offset must be 1024"
    );

    // 2. Read DPN 65
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 65));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    let magic = bus.read_word(buf_addr).data();
    assert!(
        magic == 0x4650_4546 || magic == 0x4450_4546 || magic == 0x4645_5046 || magic == 0x4645_5044,
        "DPN 65 must contain valid FEP magic, found {magic:#010X}"
    );
}

// ============================================================================
// Test 8: Bounds Checking and Error Handling
// ============================================================================
#[test]
fn test_r2_disk_channel_bounds_and_error_handling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    // 10-page disk
    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);
    assert_eq!(disk.number_of_pages, 10);

    // Case 1: Out of bounds read: page 15 > 10
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 15));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 22, "Out of bounds read must return EINVAL (22)");

    // Case 2: Out of bounds with count: page 8 + count 5 = 13 > 10
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 8));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 5));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 22, "Page + count out of bounds must return EINVAL (22)");

    // Case 3: Integer overflow on page + count (u32::MAX + 1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, u32::MAX));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 22, "Integer overflow must return EINVAL (22)");

    // Case 4: Invalid opcode 7
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 7));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 22, "Invalid opcode must return EINVAL (22)");
}
