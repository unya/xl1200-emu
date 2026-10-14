//! Milestone 2 Challenger 2 Test Suite:
//! Empirical Verification of 1280-Byte DiskChannel & Partition Mounting against MacIvory_Virginal_9GB.img.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use std::path::PathBuf;
use std::time::Instant;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::hw::scsi_wd33c93::{FileBlockDevice, ScsiBlockDevice};
use xl1200_emu::life_support::comm_area::{
    self, slot, to_emb_ptr, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::disk::{
    DiskBacking, DiskChannel, DiskCmd, DiskStatus, MACIVORY_APM_FEP0_OFFSET,
    WORDS_PER_PAGE_32, WORDS_PER_PAGE_40,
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

/// Query current process Resident Set Size (RSS) in bytes via `/proc/self/statm`.
fn get_current_rss_bytes() -> usize {
    if let Ok(content) = std::fs::read_to_string("/proc/self/statm") {
        let parts: Vec<&str> = content.split_whitespace().collect();
        if parts.len() >= 2 {
            if let Ok(pages) = parts[1].parse::<usize>() {
                return pages * 4096;
            }
        }
    }
    0
}

// ============================================================================
// Test 1: Instant File Opening and APM Offset Auto-Detection
// ============================================================================
#[test]
fn test_challenge_macivory_disk_instant_open_and_offset_detection() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let file_len = std::fs::metadata(&img_path)
        .expect("Failed to get image metadata")
        .len();
    assert!(
        file_len > 8_000_000_000,
        "Image file must be > 8 GB (found {file_len} bytes)"
    );

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);

    let start_time = Instant::now();
    let disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path.clone())
        .expect("Failed to open MacIvory APM virtual disk");
    let elapsed = start_time.elapsed();

    // Verify instant open without memory exhaustion (must complete in < 200 ms)
    assert!(
        elapsed.as_millis() < 200,
        "DiskChannel::new_file took too long: {} ms (must be instantaneous streaming)",
        elapsed.as_millis()
    );

    // Verify auto-detected base offset and page count
    assert_eq!(
        disk.base_offset, MACIVORY_APM_FEP0_OFFSET,
        "Auto-detected base offset must match MACIVORY_APM_FEP0_OFFSET (0x87d4bb00)"
    );
    assert_eq!(
        disk.number_of_pages, 1_675_873,
        "MacIvory FEP0 partition must report exactly 1,675,873 pages"
    );

    // Verify backing is streaming File, NOT flat Memory
    match disk.backing {
        DiskBacking::File { .. } => {}
        DiskBacking::Memory(_) => panic!("DiskChannel must use DiskBacking::File, not DiskBacking::Memory"),
    }
}

// ============================================================================
// Test 2: DPN 65 FEP Root Directory Full 27-Entry Verification
// ============================================================================
#[test]
fn test_challenge_dpn_65_fep_root_directory_full_27_entries() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    // Read DPN 65 (1 page = 320 words)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 65));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_32));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify Word 0 magic: b"DPEF" (0x4450_4546) or b"FEPD" (0x4645_5044)
    let magic = bus.read_word(buf_addr).data();
    assert!(
        magic == 0x4450_4546 || magic == 0x4645_5044,
        "DPN 65 magic must be DPEF or FEPD, found {magic:#010X}"
    );

    // Verify Word 13: entry count = 27 (0x0000_001B)
    let num_entries = bus.read_word(buf_addr + 13).data();
    assert_eq!(
        num_entries, 27,
        "DPN 65 must report exactly 27 FEP directory entries, found {num_entries}"
    );

    // Expected catalog of all 27 entries: (index, name, extension, version, dpn)
    let expected_entries: [(usize, &str, &str, u32, u32); 27] = [
        (0, "ROOT-DIRECTORY", "DIR", 1, 65),
        (1, "DISK-LABEL", "FEP", 1, 66),
        (2, "BAD-BLOCKS", "FEP", 1, 67),
        (3, "FREE-PAGES", "FEP", 1, 297),
        (4, "SEQUENCE-NUMBER", "FEP", 1, 299),
        (5, "DIAGNOSTIC", "FEP", 1, 132),
        (6, "I328", "boot", 1, 300),
        (7, "I328-DEBUG", "FLOD", 1, 302),
        (8, "I328-DISK", "FLOD", 1, 386),
        (9, "I328-FRAMETHROWER", "SYNC", 1, 435),
        (10, "I328-INFO", "FLOD", 1, 440),
        (11, "I328-KERNEL", "FEP", 1, 453),
        (12, "I328-KERNEL-BACKUP", "FEP", 1, 647),
        (13, "I328-LISP", "FLOD", 1, 841),
        (14, "I328-LOADERS", "FLOD", 1, 860),
        (15, "I328-TESTS", "FLOD", 1, 906),
        (16, "page", "page", 1, 919),
        (17, "page", "page", 2, 500920),
        (18, "Genera-8-3", "ilod", 1, 1000921),
        (19, "Genera-8-3-Y2K-fixed", "ilod", 1, 1045324),
        (20, "Genera-8-3-netboot-core", "ilod", 1, 1047397),
        (21, "animation-mac-6-2", "ilod", 1, 1047667),
        (22, "patches", "DIR", 1, 1126587),
        (23, "Boot", "boot", 1, 1126656),
        (24, "Hello", "boot", 1, 1126658),
        (25, "Local", "boot", 1, 1126660),
        (26, "fspt", "fspt", 1, 1126662),
    ];

    for (idx, exp_name, exp_type, exp_ver, exp_dpn) in expected_entries {
        let entry_base = buf_addr + 14 + (idx as u32 * 11);
        let mut name_bytes = Vec::with_capacity(32);
        for w_idx in 0..8 {
            let val = bus.read_word(entry_base + w_idx).data();
            name_bytes.extend_from_slice(&val.to_le_bytes());
        }
        while let Some(&0) = name_bytes.last() {
            name_bytes.pop();
        }
        let name_str = String::from_utf8_lossy(&name_bytes);

        let type_val = bus.read_word(entry_base + 8).data();
        let mut type_bytes = type_val.to_le_bytes().to_vec();
        while let Some(&0) = type_bytes.last() {
            type_bytes.pop();
        }
        let type_str = String::from_utf8_lossy(&type_bytes);

        let ver = bus.read_word(entry_base + 9).data();
        let dpn = bus.read_word(entry_base + 10).data();

        assert_eq!(name_str, exp_name, "Entry [{idx}] name mismatch");
        assert_eq!(type_str, exp_type, "Entry [{idx}] type mismatch");
        assert_eq!(ver, exp_ver, "Entry [{idx}] version mismatch");
        assert_eq!(dpn, exp_dpn, "Entry [{idx}] starting DPN mismatch");
    }
}

// ============================================================================
// Test 3: DPN 66 DISK-LABEL Verification
// ============================================================================
#[test]
fn test_challenge_dpn_66_disk_label_verification() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    // Read DPN 66 (DISK-LABEL.FEP.1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 66));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_32));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify Word 0 magic: b"FPEF" (0x4650_4546) or b"FEPF" (0x4645_5046)
    let magic = bus.read_word(buf_addr).data();
    assert!(
        magic == 0x4650_4546 || magic == 0x4645_5046,
        "DPN 66 magic must be FPEF or FEPF, found {magic:#010X}"
    );

    // Verify Word 7: 0x00524944 ("DIR")
    assert_eq!(bus.read_word(buf_addr + 7).data(), 0x0052_4944);

    // Verify Word 9 & 10: "Benson" pack author
    assert_eq!(bus.read_word(buf_addr + 9).data(), 0x736e_6542); // "sneB" -> "Bens"
    assert_eq!(bus.read_word(buf_addr + 10).data(), 0x0000_6e6f); // "on"

    // Verify Word 16: "ROOT" (0x544f4f52)
    assert_eq!(bus.read_word(buf_addr + 16).data(), 0x544f_4f52);
}

// ============================================================================
// Test 4: DPN 860 I328-LOADERS.FLOD Header Verification
// ============================================================================
#[test]
fn test_challenge_dpn_860_i328_loaders_flod_header() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    // 1. 32-bit Untagged Read
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 860));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify first 4 words of untagged payload
    assert_eq!(bus.read_word(buf_addr + 0).data(), 0x804E_E30D);
    assert_eq!(bus.read_word(buf_addr + 1).data(), 0x0410_3D33);
    assert_eq!(bus.read_word(buf_addr + 2).data(), 0xC007_D9F8);
    assert_eq!(bus.read_word(buf_addr + 3).data(), 0x00C4_F800);

    // 2. 40-bit Tagged Read (opcode 1 | 0x08 = 0x09)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 860));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_40));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // In 40-bit tagged mode:
    // Word 0: payload 0x804ee30d, tag 0x04 (cdr=0, dtp=0o04 = ExternalValueCellPointer)
    let w0 = bus.read_word(buf_addr + 0);
    assert_eq!(w0.data(), 0x804E_E30D);
    assert_eq!(w0.cdr(), CdrCode::Next);
    assert_eq!(w0.tag(), DataType::ExternalValueCellPointer);

    // Word 1: payload 0x103d33c0, tag 0x07 (cdr=0, dtp=0o07 = ElementForward)
    let w1 = bus.read_word(buf_addr + 1);
    assert_eq!(w1.data(), 0x103D_33C0);
    assert_eq!(w1.cdr(), CdrCode::Next);
    assert_eq!(w1.tag(), DataType::ElementForward);

    // Word 2: payload 0xd9f800c4, tag 0xf8 (cdr=3 CdrCode::Jump, dtp=0o70)
    let w2 = bus.read_word(buf_addr + 2);
    assert_eq!(w2.data(), 0xD9F8_00C4);
    assert_eq!(w2.cdr(), CdrCode::Jump);
    assert_eq!(w2.tag(), DataType::PackedInstruction(0o70));
}

// ============================================================================
// Test 5: DPN 1045324 Genera-8-3-Y2K-fixed.ilod Header Verification
// ============================================================================
#[test]
fn test_challenge_dpn_1045324_genera_y2k_ilod_header() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    // 1. 32-bit Untagged Read at high DPN 1,045,324
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1_045_324));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify first 8 words of Genera-8-3-Y2K-fixed.ilod header
    assert_eq!(bus.read_word(buf_addr + 0).data(), 0xC8D4_C8D4);
    assert_eq!(bus.read_word(buf_addr + 1).data(), 0xF804_1200);
    assert_eq!(bus.read_word(buf_addr + 2).data(), 0x0100_0000);
    assert_eq!(bus.read_word(buf_addr + 3).data(), 0xF804_1200);
    assert_eq!(bus.read_word(buf_addr + 4).data(), 0x0100_0000);
    assert_eq!(bus.read_word(buf_addr + 5).data(), 0xC8E6_141C);
    assert_eq!(bus.read_word(buf_addr + 6).data(), 0x8083_9F89);
    assert_eq!(bus.read_word(buf_addr + 7).data(), 0xF804_1200);

    // 2. 40-bit Tagged Read
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1_045_324));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_PAGE_40));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify Word 0: payload 0xC8D4C8D4, tag 0xF8 (cdr=3 CdrCode::Jump, dtp=0o70)
    let w0 = bus.read_word(buf_addr + 0);
    assert_eq!(w0.data(), 0xC8D4_C8D4);
    assert_eq!(w0.cdr(), CdrCode::Jump);
    assert_eq!(w0.tag(), DataType::PackedInstruction(0o70));

    // Verify Word 1: payload 0x04120001, tag 0x00 (cdr=0, dtp=0o00 = Null)
    let w1 = bus.read_word(buf_addr + 1);
    assert_eq!(w1.data(), 0x0412_0001);
    assert_eq!(w1.cdr(), CdrCode::Next);
    assert_eq!(w1.tag(), DataType::Null);
}

// ============================================================================
// Test 6: Host Memory Under 100 MB During High DPN Reads
// ============================================================================
#[test]
fn test_challenge_memory_under_100mb_during_high_dpn_streaming() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    // Perform reads across a range of low, medium, and extreme high DPN offsets
    let dpns_to_test: [u32; 10] = [
        65,
        66,
        300,
        860,
        919,
        500_920,
        1_000_921,
        1_045_324,
        1_126_658,
        1_675_872, // The very last page in the partition
    ];

    for &dpn in &dpns_to_test {
        bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
        bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, dpn));
        bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
        bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
        bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
        bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

        disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        disk.poll(&mut bus);

        assert_eq!(
            bus.read_word(cmd_addr + 6).data(),
            DiskStatus::Won as u32,
            "Failed reading DPN {dpn}"
        );
    }

    // Perform multi-DAP scatter-gather read at DPN 1,045,324
    let bufs = [
        Address(0o001060000),
        Address(0o001061000),
        Address(0o001062000),
        Address(0o001063000),
    ];
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1_045_324));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 4));

    for (i, &b) in bufs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (i as u32 * 2);
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(b)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 80));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);
    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    // Verify process RSS memory usage
    let rss = get_current_rss_bytes();
    let max_allowed = 100 * 1024 * 1024; // 100 MB limit
    println!(
        "[*] Host process RSS during 8.5 GB high-DPN streaming: {} MB (Limit: 100 MB)",
        rss / (1024 * 1024)
    );

    assert!(
        rss < max_allowed,
        "Host memory exceeded 100 MB ceiling: {} bytes ({} MB)",
        rss,
        rss / (1024 * 1024)
    );
}

// ============================================================================
// Test 7: SCSI FileBlockDevice Streaming & Memory Limit
// ============================================================================
#[test]
fn test_challenge_scsi_file_block_device_streaming_and_memory() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let dev = FileBlockDevice::open(&img_path)
        .expect("Failed to open SCSI FileBlockDevice");

    let total_sec = dev.total_sectors();
    assert!(
        total_sec > 7_000_000,
        "Total sectors must be > 7 million for 8.5GB image (found {total_sec})"
    );

    // Read sectors across spread LBAs
    let test_lbas: [u32; 6] = [0, 1, 65, 860, 1_045_324, total_sec - 1];
    for &lba in &test_lbas {
        let sec = dev.read_sector(lba);
        assert!(sec.is_some(), "read_sector({lba}) returned None");
    }

    // Out of bounds check
    assert!(dev.read_sector(total_sec).is_none());
    assert!(dev.read_sector(total_sec + 100).is_none());

    let rss = get_current_rss_bytes();
    assert!(
        rss < 100 * 1024 * 1024,
        "SCSI streaming exceeded 100 MB: {} MB",
        rss / (1024 * 1024)
    );
}

// ============================================================================
// Test 8: Boundary Conditions and Signal Assertion on Real Disk
// ============================================================================
#[test]
fn test_challenge_boundary_conditions_and_signals_on_real_disk() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => return,
    };

    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, img_path)
        .expect("Failed to open virtual disk");

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Case 1: Read past partition end (page = 1_675_873 == number_of_pages)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1_675_873));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err1 = bus.read_word(cmd_addr + 7).data();
    assert!(err1 == 5 || err1 == 22, "Expected EIO (5) or authentic EINVAL (22), got {err1}");

    // DiskSignal must still be asserted to inform guest of completion
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & comm_area::signal::DISK, 0);

    // Case 2: Read crossing partition boundary (page = 1_675_870, count = 10)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1_675_870));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err2 = bus.read_word(cmd_addr + 7).data();
    assert!(err2 == 5 || err2 == 22, "Expected EIO (5) or authentic EINVAL (22), got {err2}");

    // Case 3: Overflow page arithmetic (u32::MAX)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, u32::MAX));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err3 = bus.read_word(cmd_addr + 7).data();
    assert!(err3 == 5 || err3 == 22, "Expected EIO (5) or authentic EINVAL (22), got {err3}");
}
