//! Adversarial, boundary, and corrupt-input stress tests for `ivory-disk`.
//!
//! Empirical Challenger Milestone 1 - Ivory XL1200 Project.

use byteorder::{BigEndian, ByteOrder};
use ivory_disk::block::{
    BLOCK_SIZE, CHECKWORD_A, CHECKWORD_B,
};
use ivory_disk::dir::{
    DataMapExtent, DirError, FepDirEntry, FepFileEntry,
    FEP_MAX_FILENAME_LEN, FLAG_SYSTEM,
};
use ivory_disk::fs::FepFilesystem;
use ivory_disk::geometry::{DiskGeometry, GeometryError, SECTOR_SIZE_1280, SECTOR_SIZE_512};
use ivory_disk::kernel::{
    KernelError, KernelPackager, IFEP_KERNEL_PAYLOAD_BYTES,
    KERNEL_COLD_BOOT_WORD_INDEX,
};
use ivory_disk::label::{DiskLabel, LabelError};
use ivory_disk::verify::{DiskVerifier, VerificationError};
use std::io::Cursor;
use std::time::Instant;

/// Helper to create a minimal in-memory formatted filesystem.
fn create_test_fs(size_mb: u64, sector_size: u32) -> FepFilesystem<Cursor<Vec<u8>>> {
    let geom = DiskGeometry::from_size_mb(size_mb, sector_size).unwrap();
    let total_bytes = (geom.total_pages() as usize) * (sector_size as usize);
    let buf = vec![0u8; total_bytes];
    let cursor = Cursor::new(buf);
    FepFilesystem::format(cursor, geom, "TESTPACK").expect("Failed to format test FS")
}

// =============================================================================
// SECTION 1: Boundary Conditions & Invalid Sector Sizes
// =============================================================================

#[test]
fn test_adversarial_sector_sizes_in_geometry() {
    let invalid_sizes = [0, 1, 255, 256, 511, 513, 1024, 1279, 1281, 2048, 4096, 65536, u32::MAX];
    for &sz in &invalid_sizes {
        let res = DiskGeometry::new(800, 16, 32, sz);
        assert_eq!(
            res,
            Err(GeometryError::InvalidSectorSize(sz)),
            "Sector size {sz} should be rejected"
        );

        let res_mb = DiskGeometry::from_size_mb(10, sz);
        assert_eq!(
            res_mb,
            Err(GeometryError::InvalidSectorSize(sz)),
            "from_size_mb with sector size {sz} should be rejected"
        );
    }

    // Valid sector sizes
    assert!(DiskGeometry::new(800, 16, 32, SECTOR_SIZE_1280).is_ok());
    assert!(DiskGeometry::new(800, 16, 32, SECTOR_SIZE_512).is_ok());
}

#[test]
fn test_adversarial_sector_sizes_in_label() {
    let geom = DiskGeometry::preset_500mb();
    let mut label = DiskLabel::new(&geom, "TEST").unwrap();

    let invalid_sizes = [0, 256, 1024, 2048, 4096];
    for &sz in &invalid_sizes {
        label.bytes_per_sector = sz;
        let err = label.validate().unwrap_err();
        assert_eq!(
            err,
            LabelError::InvalidSectorSize(sz),
            "Label validation must reject sector size {sz}"
        );

        let bytes = label.to_bytes();
        let parse_err = DiskLabel::from_bytes(&bytes).unwrap_err();
        assert_eq!(
            parse_err,
            LabelError::InvalidSectorSize(sz),
            "from_bytes must reject sector size {sz}"
        );
    }
}

#[test]
fn test_adversarial_geometry_dimensions() {
    assert!(DiskGeometry::new(0, 16, 32, 1280).is_err());
    assert!(DiskGeometry::new(800, 0, 32, 1280).is_err());
    assert!(DiskGeometry::new(800, 16, 0, 1280).is_err());
    assert!(DiskGeometry::from_size_mb(0, 1280).is_err());
}

// =============================================================================
// SECTION 2: Filename & Filetype Length Boundaries
// =============================================================================

#[test]
fn test_adversarial_filename_and_type_boundaries() {
    // Exact 32 characters filename: should succeed
    let name_32 = "A".repeat(FEP_MAX_FILENAME_LEN);
    assert_eq!(name_32.len(), 32);
    let entry_32 = FepDirEntry::new(&name_32, "FEP", 1, 0, 1, 1, 0, 0, 1);
    assert!(entry_32.is_ok(), "32-character filename should be accepted");
    assert_eq!(entry_32.unwrap().name_str(), name_32);

    // 33 characters filename: must fail with FilenameTooLong
    let name_33 = "A".repeat(FEP_MAX_FILENAME_LEN + 1);
    assert_eq!(name_33.len(), 33);
    let entry_33 = FepDirEntry::new(&name_33, "FEP", 1, 0, 1, 1, 0, 0, 1);
    assert!(
        matches!(entry_33, Err(DirError::FilenameTooLong(ref s)) if s == &name_33),
        "33-character filename must return FilenameTooLong"
    );

    // Exact 4 characters filetype: should succeed
    let type_4 = "BOOT";
    assert_eq!(type_4.len(), 4);
    let entry_type4 = FepDirEntry::new("NAME", type_4, 1, 0, 1, 1, 0, 0, 1);
    assert!(entry_type4.is_ok(), "4-character filetype should be accepted");
    assert_eq!(entry_type4.unwrap().type_str(), type_4);

    // 5 characters filetype: must fail with FiletypeTooLong
    let type_5 = "BOOT1";
    assert_eq!(type_5.len(), 5);
    let entry_type5 = FepDirEntry::new("NAME", type_5, 1, 0, 1, 1, 0, 0, 1);
    assert!(
        matches!(entry_type5, Err(DirError::FiletypeTooLong(ref s)) if s == type_5),
        "5-character filetype must return FiletypeTooLong"
    );
}

#[test]
fn test_adversarial_label_string_overflow() {
    let geom = DiskGeometry::preset_500mb();
    let mut label = DiskLabel::new(&geom, "FEP0").unwrap();

    // Pack name max 32 bytes
    let valid_pack = "P".repeat(32);
    assert!(label.set_pack_name(&valid_pack).is_ok());
    let invalid_pack = "P".repeat(33);
    assert!(matches!(
        label.set_pack_name(&invalid_pack),
        Err(LabelError::StringOverflow { max_len: 32, actual_len: 33 })
    ));

    // Creator max 32 bytes
    let valid_creator = "C".repeat(32);
    assert!(label.set_creator(&valid_creator).is_ok());
    let invalid_creator = "C".repeat(33);
    assert!(matches!(
        label.set_creator(&invalid_creator),
        Err(LabelError::StringOverflow { max_len: 32, actual_len: 33 })
    ));

    // Kernel path max 64 bytes
    let valid_kpath = "K".repeat(64);
    assert!(label.set_kernel_path(&valid_kpath).is_ok());
    let invalid_kpath = "K".repeat(65);
    assert!(matches!(
        label.set_kernel_path(&invalid_kpath),
        Err(LabelError::StringOverflow { max_len: 64, actual_len: 65 })
    ));
}

// =============================================================================
// SECTION 3: Out-of-Bounds DPN Seeks & Zero-Length Files
// =============================================================================

#[test]
fn test_adversarial_dpn_geometry_boundaries() {
    let geom = DiskGeometry::preset_500mb();
    let total = geom.total_pages(); // 409,600

    // Exactly at total: out of bounds
    assert_eq!(
        geom.dpn_to_byte_offset(total),
        Err(GeometryError::DpnOutOfBounds { dpn: total, total_pages: total })
    );

    // Far out of bounds
    assert_eq!(
        geom.dpn_to_byte_offset(total + 10_000),
        Err(GeometryError::DpnOutOfBounds { dpn: total + 10_000, total_pages: total })
    );
    assert_eq!(
        geom.dpn_to_byte_offset(u32::MAX),
        Err(GeometryError::DpnOutOfBounds { dpn: u32::MAX, total_pages: total })
    );

    // Byte offset unaligned or out of bounds
    assert_eq!(
        geom.byte_offset_to_dpn(1),
        Err(GeometryError::UnalignedByteOffset { offset: 1 })
    );
    assert_eq!(
        geom.byte_offset_to_dpn(1279),
        Err(GeometryError::UnalignedByteOffset { offset: 1279 })
    );
    assert_eq!(
        geom.byte_offset_to_dpn((total as u64) * 1280),
        Err(GeometryError::DpnOutOfBounds { dpn: total, total_pages: total })
    );

    // CHS out of bounds
    assert!(geom.chs_to_dpn(geom.cylinders, 0, 0).is_err());
    assert!(geom.chs_to_dpn(0, geom.heads, 0).is_err());
    assert!(geom.chs_to_dpn(0, 0, geom.sectors_per_track).is_err());
}

#[test]
fn test_adversarial_dpn_seek_in_file_entry() {
    let header = FepDirEntry::new("TEST", "DAT", 1, 100, 3, 10, 0, 0, 2).unwrap();
    let extents = vec![DataMapExtent::new(2, 50), DataMapExtent::new(1, 60)];
    let entry = FepFileEntry::new(header, extents);

    // Valid blocks: 0, 1, 2
    assert_eq!(entry.block_index_to_dpn(0).unwrap(), 50);
    assert_eq!(entry.block_index_to_dpn(1).unwrap(), 51);
    assert_eq!(entry.block_index_to_dpn(2).unwrap(), 60);

    // Out of bounds block 3
    assert_eq!(
        entry.block_index_to_dpn(3),
        Err(DirError::BlockOutOfBounds { block_index: 3, total_blocks: 3 })
    );
    assert_eq!(
        entry.block_index_to_dpn(100),
        Err(DirError::BlockOutOfBounds { block_index: 100, total_blocks: 3 })
    );
    assert_eq!(
        entry.block_index_to_dpn(u32::MAX),
        Err(DirError::BlockOutOfBounds { block_index: u32::MAX, total_blocks: 3 })
    );
}

#[test]
fn test_adversarial_zero_length_file() {
    let mut fs = create_test_fs(10, 1280);

    // Create an empty file (0 bytes)
    let empty_file = fs
        .create_file("EMPTY", "DAT", &[], 0)
        .expect("Creating 0-byte file should succeed");

    assert_eq!(empty_file.length_in_bytes(), 0);
    assert_eq!(empty_file.length_in_pages(), 1); // 1 page allocated for header
    assert_eq!(empty_file.extents().len(), 1);

    // Read back
    let data = fs.read_file_data(&empty_file).expect("Reading empty file should succeed");
    assert!(data.is_empty(), "Read data must be empty");

    // Verify filesystem with DiskVerifier
    fs.flush().unwrap();
    let mut dev = fs.into_inner();
    let report = DiskVerifier::verify_device(&mut dev, false).expect("Verifier should run");
    assert!(report.is_ok(), "Clean filesystem with 0-byte file must pass: {:?}", report.errors);
}

// =============================================================================
// SECTION 4: Magic & Checkword Corruptions Detected by DiskVerifier
// =============================================================================

#[test]
fn test_adversarial_corrupt_label_magic() {
    let mut fs = create_test_fs(10, 1280);
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt "LABL" -> "XXXX"
    dev.get_mut()[0..4].copy_from_slice(b"XXXX");

    let res = DiskVerifier::verify_device(&mut dev, false);
    match res {
        Err(VerificationError::InvalidLabelMagic(magic)) => {
            assert_eq!(&magic, b"XXXX");
        }
        other => panic!("Expected InvalidLabelMagic, got {:?}", other),
    }
}

#[test]
fn test_adversarial_corrupt_fepf_magic_root_dir() {
    let mut fs = create_test_fs(10, 1280);
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt FEPF magic in Root Directory block (DPN 1)
    let root_dir_offset = 1 * BLOCK_SIZE;
    dev.get_mut()[root_dir_offset..root_dir_offset + 4].copy_from_slice(b"BAD!");

    let report = DiskVerifier::verify_device(&mut dev, false).expect("Verification should produce report");
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| matches!(e, VerificationError::InvalidBlockMagic { dpn: 1 }));
    assert!(found, "DiskVerifier must flag InvalidBlockMagic at DPN 1: {:?}", report.errors);
}

#[test]
fn test_adversarial_corrupt_fepf_magic_payload_block() {
    let mut fs = create_test_fs(10, 1280);
    let payload = vec![0x42; 2000]; // 2 blocks
    let file = fs.create_file("CORRUPT", "DAT", &payload, 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt FEPF magic of target_dpn -> "NOPE"
    let offset = (target_dpn as usize) * BLOCK_SIZE;
    dev.get_mut()[offset..offset + 4].copy_from_slice(b"NOPE");

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::InvalidBlockMagic { dpn } => *dpn == target_dpn,
        _ => false,
    });
    assert!(found, "DiskVerifier must flag InvalidBlockMagic at DPN {target_dpn}: {:?}", report.errors);
}

#[test]
fn test_adversarial_corrupt_checkword_a() {
    let mut fs = create_test_fs(10, 1280);
    let file = fs.create_file("CWTEST", "DAT", b"Test checkword A corruption", 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt Checkword A (offset 12 in block)
    let offset = (target_dpn as usize) * BLOCK_SIZE + 12;
    BigEndian::write_u32(&mut dev.get_mut()[offset..offset + 4], 0x1234_5678);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::CheckwordMismatch { dpn, cw_a, cw_b } => {
            *dpn == target_dpn && *cw_a == 0x1234_5678 && *cw_b == CHECKWORD_B
        }
        _ => false,
    });
    assert!(found, "DiskVerifier must flag CheckwordMismatch on cw_a at DPN {target_dpn}: {:?}", report.errors);
}

#[test]
fn test_adversarial_corrupt_checkword_b() {
    let mut fs = create_test_fs(10, 1280);
    let file = fs.create_file("CWTEST", "DAT", b"Test checkword B corruption", 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt Checkword B (offset 16 in block)
    let offset = (target_dpn as usize) * BLOCK_SIZE + 16;
    BigEndian::write_u32(&mut dev.get_mut()[offset..offset + 4], 0xDEAD_BEEF);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::CheckwordMismatch { dpn, cw_a, cw_b } => {
            *dpn == target_dpn && *cw_a == CHECKWORD_A && *cw_b == 0xDEAD_BEEF
        }
        _ => false,
    });
    assert!(found, "DiskVerifier must flag CheckwordMismatch on cw_b at DPN {target_dpn}: {:?}", report.errors);
}

#[test]
fn test_adversarial_corrupt_both_checkwords() {
    let mut fs = create_test_fs(10, 1280);
    let file = fs.create_file("CWTEST", "DAT", b"Both corrupted", 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    let offset_a = (target_dpn as usize) * BLOCK_SIZE + 12;
    let offset_b = (target_dpn as usize) * BLOCK_SIZE + 16;
    BigEndian::write_u32(&mut dev.get_mut()[offset_a..offset_a + 4], 0x0000_0000);
    BigEndian::write_u32(&mut dev.get_mut()[offset_b..offset_b + 4], 0xFFFF_FFFF);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::CheckwordMismatch { dpn, cw_a, cw_b } => {
            *dpn == target_dpn && *cw_a == 0x0000_0000 && *cw_b == 0xFFFF_FFFF
        }
        _ => false,
    });
    assert!(found, "DiskVerifier must flag CheckwordMismatch on both checkwords: {:?}", report.errors);
}

// =============================================================================
// SECTION 5: Structural Corruptions & Inconsistencies
// =============================================================================

#[test]
fn test_adversarial_sequence_number_mismatch() {
    let mut fs = create_test_fs(10, 1280);
    let file = fs.create_file("SEQTEST", "DAT", b"Sequence test", 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;
    let expected_seq = file.sequence_number();
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt block sequence number (offset 4)
    let offset = (target_dpn as usize) * BLOCK_SIZE + 4;
    BigEndian::write_u32(&mut dev.get_mut()[offset..offset + 4], expected_seq + 99);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::SequenceMismatch {
            dpn,
            block_seq,
            file_seq,
            ..
        } => *dpn == target_dpn && *block_seq == expected_seq + 99 && *file_seq == expected_seq,
        _ => false,
    });
    assert!(found, "DiskVerifier must flag SequenceMismatch: {:?}", report.errors);
}

#[test]
fn test_adversarial_block_index_mismatch() {
    let mut fs = create_test_fs(10, 1280);
    let payload = vec![0x11; 3000]; // 3 blocks: indices 0, 1, 2
    let file = fs.create_file("IDXTEST", "DAT", &payload, 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn + 1; // block index 1
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt block index (offset 8) to 42
    let offset = (target_dpn as usize) * BLOCK_SIZE + 8;
    BigEndian::write_u32(&mut dev.get_mut()[offset..offset + 4], 42);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::BlockIndexMismatch {
            dpn,
            block_idx,
            expected_idx,
        } => *dpn == target_dpn && *block_idx == 42 && *expected_idx == 1,
        _ => false,
    });
    assert!(found, "DiskVerifier must flag BlockIndexMismatch: {:?}", report.errors);
}

#[test]
fn test_adversarial_free_page_bitmap_inconsistency() {
    let mut fs = create_test_fs(10, 1280);
    let file = fs.create_file("BITTEST", "DAT", b"Bitmap consistency test", 0).unwrap();
    let target_dpn = file.extents()[0].start_dpn;

    // Clear bit in bitmap so file block appears unallocated
    let free_entry = fs.entries_mut().iter_mut().find(|e| e.name_str() == "FREE-PAGES").unwrap();
    let free_dpn = free_entry.extents()[0].start_dpn;
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Free pages data starts at byte 20 of free_dpn
    let byte_idx = (target_dpn / 8) as usize;
    let bit_mask = 1u8 << (target_dpn % 8);
    let bitmap_offset = (free_dpn as usize) * BLOCK_SIZE + 20 + byte_idx;
    dev.get_mut()[bitmap_offset] &= !bit_mask; // Clear bit

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::BitmapInconsistency {
            dpn,
            allocated,
            bitmap_used,
        } => *dpn == target_dpn && *allocated && !*bitmap_used,
        _ => false,
    });
    assert!(found, "DiskVerifier must flag BitmapInconsistency: {:?}", report.errors);
}

#[test]
fn test_adversarial_extent_out_of_bounds_dpn0() {
    let mut fs = create_test_fs(10, 1280);
    fs.create_file("BADEXT", "DAT", b"Test extent starting at 0", 0).unwrap();

    // Corrupt extent start_dpn to 0 (reserved for DISK-LABEL)
    let bad_entry = fs.entries_mut().iter_mut().find(|e| e.name_str() == "BADEXT").unwrap();
    bad_entry.extents = vec![DataMapExtent::new(1, 0)];
    fs.flush_system_files().unwrap();
    let mut dev = fs.into_inner();

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::OutOfBoundsExtent { file, start, .. } => {
            file.contains("BADEXT") && *start == 0
        }
        _ => false,
    });
    assert!(found, "DiskVerifier must reject extent starting at DPN 0: {:?}", report.errors);
}

#[test]
fn test_adversarial_extent_out_of_bounds_past_capacity() {
    let mut fs = create_test_fs(10, 1280);
    let total_pages = fs.label().total_pages;
    fs.create_file("OVERFLOW", "DAT", b"Past capacity", 0).unwrap();

    // Corrupt extent to reach beyond total_pages
    let bad_entry = fs.entries_mut().iter_mut().find(|e| e.name_str() == "OVERFLOW").unwrap();
    bad_entry.extents = vec![DataMapExtent::new(10, total_pages - 5)];
    fs.flush_system_files().unwrap();
    let mut dev = fs.into_inner();

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| match e {
        VerificationError::OutOfBoundsExtent {
            file,
            start,
            end,
            total_pages: tp,
        } => file.contains("OVERFLOW") && *start == total_pages - 5 && *end == total_pages + 5 && *tp == total_pages,
        _ => false,
    });
    assert!(found, "DiskVerifier must flag OutOfBoundsExtent exceeding total pages: {:?}", report.errors);
}

#[test]
fn test_adversarial_geometry_file_size_mismatch() {
    let mut fs = create_test_fs(10, 1280);
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Truncate device buffer by 1280 bytes
    let cur_len = dev.get_ref().len();
    dev.get_mut().truncate(cur_len - 1280);

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());

    let found = report.errors.iter().any(|e| matches!(e, VerificationError::GeometryMismatch { .. }));
    assert!(found, "DiskVerifier must flag GeometryMismatch on truncated image: {:?}", report.errors);
}

// =============================================================================
// SECTION 6: Kernel Packaging & Boot Vector Edge Cases
// =============================================================================

#[test]
fn test_adversarial_kernel_zeroed_boot_vector() {
    let mut fs = create_test_fs(50, 1280);
    let mut synthetic_kernel = vec![0u8; IFEP_KERNEL_PAYLOAD_BYTES];
    synthetic_kernel[0..10].copy_from_slice(b"IFEP promH");
    // Leave entry vector at 36,443 all zeroes!

    assert!(matches!(
        KernelPackager::validate_kernel_bytes(&synthetic_kernel),
        Err(KernelError::InvalidEntryVector { index: 36443 })
    ));

    // Force package into disk image bypassing KernelPackager to test DiskVerifier Tier 6
    let entry = fs.create_file("I330-KERNEL", "FEP", &synthetic_kernel, FLAG_SYSTEM).unwrap();
    let pathname = entry.pathname();
    fs.set_default_kernel_path(&pathname).unwrap();
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    assert!(!report.is_ok());
    assert!(!report.kernel_bootable);

    let found = report.errors.iter().any(|e| match e {
        VerificationError::KernelInvalid(msg) => msg.contains("Cold boot entry vector contains all zeroes"),
        _ => false,
    });
    assert!(found, "DiskVerifier must flag zeroed cold boot entry vector: {:?}", report.errors);
}

#[test]
fn test_adversarial_kernel_corrupt_prom_header() {
    let mut synthetic_kernel = vec![0u8; IFEP_KERNEL_PAYLOAD_BYTES];
    synthetic_kernel[0..10].copy_from_slice(b"BOGUS_PROM");
    let entry_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
    synthetic_kernel[entry_offset..entry_offset + 5].copy_from_slice(&[0x02, 0x01, 0x19, 0x00, 0x33]);

    let res = KernelPackager::validate_kernel_bytes(&synthetic_kernel);
    assert!(matches!(res, Err(KernelError::InvalidHeader { ref found }) if found == "BOGUS_PROM"));
}

// =============================================================================
// SECTION 7: Advanced Stress & Subtle Edge Cases
// =============================================================================

#[test]
fn test_adversarial_non_utf8_boot_script_warning() {
    let mut fs = create_test_fs(10, 1280);

    // Create a BOOT file with non-UTF8 binary payload (0xFF, 0xFE, 0xFD)
    let non_utf8_data = [0xFF, 0xFE, 0xFD, 0x80, 0x81];
    fs.create_file("CORRUPT", "BOOT", &non_utf8_data, 0).unwrap();
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
    // Non-UTF8 boot script produces a warning in report.warnings
    let warning_found = report.warnings.iter().any(|w| w.contains("contains non-UTF-8 bytes"));
    assert!(warning_found, "DiskVerifier Tier 7 must warn about non-UTF-8 boot script: {:?}", report.warnings);
}

#[test]
fn test_adversarial_extent_overflow_behavior() {
    // Test that arithmetic overflow in extent descriptors is handled or observable
    let ext = DataMapExtent::new(5, u32::MAX - 2);
    // In Rust debug mode, ext.start_dpn.checked_add(ext.n_blocks) avoids a panic:
    assert_eq!(ext.start_dpn.checked_add(ext.n_blocks), None);
}

#[test]
fn test_adversarial_error_classification_label_mismatch() {
    // Observe that label errors are mapped to VerificationError::KernelInvalid
    let mut fs = create_test_fs(10, 1280);
    fs.flush().unwrap();
    let mut dev = fs.into_inner();

    // Corrupt version number in label to 999
    BigEndian::write_u32(&mut dev.get_mut()[4..8], 999);

    let res = DiskVerifier::verify_device(&mut dev, false);
    match res {
        Err(VerificationError::KernelInvalid(msg)) => {
            assert!(msg.contains("Unsupported disk label version"));
        }
        other => panic!("Expected KernelInvalid containing label error, got {:?}", other),
    }
}

// =============================================================================
// SECTION 8: Empirical Stress Tests & Benchmarking
// =============================================================================

#[test]
fn test_empirical_stress_many_files_allocation() {
    let mut fs = create_test_fs(20, 1280);
    let file_count = 50;
    let start_time = Instant::now();

    for i in 0..file_count {
        let name = format!("STRESS_{i:03}");
        let payload = format!("Stress test payload content for file {i}. Symbolics XL1200 disk test.");
        fs.create_file(&name, "TXT", payload.as_bytes(), 0)
            .expect("File creation in stress loop failed");
    }

    let alloc_duration = start_time.elapsed();
    fs.flush().expect("Flush failed");

    // Verify all 50 files
    let verify_start = Instant::now();
    let mut dev = fs.into_inner();
    let report = DiskVerifier::verify_device(&mut dev, false).expect("Verification failed");
    let verify_duration = verify_start.elapsed();

    assert!(report.is_ok(), "50-file stress pack must be verified clean: {:?}", report.errors);
    assert_eq!(report.verified_files, file_count + 6); // 50 user files + 6 system files

    println!(
        "[BENCHMARK] 20 MB disk: 50 files allocated in {:?}, verified in {:?}",
        alloc_duration, verify_duration
    );
}

#[test]
fn test_empirical_benchmark_formatting_and_verification() {
    for &size_mb in &[10, 50, 100] {
        let fmt_start = Instant::now();
        let mut fs = create_test_fs(size_mb, 1280);
        let fmt_dur = fmt_start.elapsed();

        // Write a 1 MB file
        let big_data = vec![0x5A; 1024 * 1024];
        fs.create_file("BIGFILE", "BIN", &big_data, 0).unwrap();
        fs.flush().unwrap();

        let ver_start = Instant::now();
        let mut dev = fs.into_inner();
        let report = DiskVerifier::verify_device(&mut dev, false).unwrap();
        let ver_dur = ver_start.elapsed();

        assert!(report.is_ok());
        println!(
            "[BENCHMARK] Size: {:>3} MB | Format: {:>8.2?} | Verify ({} blocks): {:>8.2?}",
            size_mb,
            fmt_dur,
            report.verified_blocks,
            ver_dur
        );
    }
}
