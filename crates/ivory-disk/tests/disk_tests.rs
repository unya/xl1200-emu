//! Integration tests for Symbolics Ivory virtual disk formatting, kernel packaging, and verification.

use ivory_disk::dir::DataMapExtent;
use ivory_disk::fs::FepFilesystem;
use ivory_disk::geometry::DiskGeometry;
use ivory_disk::kernel::{
    KernelError, KernelPackager, IFEP_KERNEL_PAYLOAD_BYTES, IFEP_KERNEL_WORDS,
    KERNEL_COLD_BOOT_ENTRY_ADDR, KERNEL_COLD_BOOT_WORD_INDEX,
};
use ivory_disk::label::{DiskLabel, LABEL_MAGIC};
use ivory_disk::verify::{DiskVerifier, VerificationError};
use std::fs::{self, File, OpenOptions};
use std::io::{Cursor, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

const AUTHENTIC_KERNEL_PATH: &str = "docs/reference/macivory/fep/IFEP-Kernel";

struct TempDiskFile {
    path: PathBuf,
}

impl TempDiskFile {
    fn new(suffix: &str) -> Self {
        let mut path = std::env::temp_dir();
        let id = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        path.push(format!("ivory_test_{}_{}.img", suffix, id));
        Self { path }
    }
}

impl Drop for TempDiskFile {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.path);
    }
}

// -----------------------------------------------------------------------------
// Test 1: Kernel Validation Success on Authentic Binary
// -----------------------------------------------------------------------------
#[test]
fn test_kernel_validation_success() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping authentic kernel test: file not found at {AUTHENTIC_KERNEL_PATH}");
        return;
    }

    let (bytes, info) = KernelPackager::load_and_validate(kernel_path).expect("Failed to validate authentic kernel");
    assert_eq!(info.word_count, IFEP_KERNEL_WORDS);
    assert_eq!(info.payload_bytes, IFEP_KERNEL_PAYLOAD_BYTES);
    assert_eq!(info.blocks_required, 195);
    assert_eq!(info.entry_address, KERNEL_COLD_BOOT_ENTRY_ADDR);
    assert_eq!(info.entry_word_index, KERNEL_COLD_BOOT_WORD_INDEX);
    assert_eq!(info.header_tag, "IFEP promH");
    assert!(bytes.len() >= IFEP_KERNEL_PAYLOAD_BYTES);
}

// -----------------------------------------------------------------------------
// Test 2: Kernel Validation Rejection on Corrupt Header
// -----------------------------------------------------------------------------
#[test]
fn test_kernel_validation_rejection_corrupt_header() {
    let mut synthetic = vec![0u8; IFEP_KERNEL_PAYLOAD_BYTES];
    synthetic[0..10].copy_from_slice(b"CORRUPT_HD");
    let entry_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
    synthetic[entry_offset..entry_offset + 5].copy_from_slice(&[0x02, 0x01, 0x19, 0x00, 0x33]);

    match KernelPackager::validate_kernel_bytes(&synthetic) {
        Err(KernelError::InvalidHeader { found }) => {
            assert_eq!(found, "CORRUPT_HD");
        }
        other => panic!("Expected InvalidHeader, got {:?}", other),
    }
}

// -----------------------------------------------------------------------------
// Test 3: Kernel Validation Rejection on Truncated File
// -----------------------------------------------------------------------------
#[test]
fn test_kernel_validation_rejection_truncated() {
    let truncated = vec![0u8; IFEP_KERNEL_PAYLOAD_BYTES - 1];
    match KernelPackager::validate_kernel_bytes(&truncated) {
        Err(KernelError::InvalidLength { expected, actual }) => {
            assert_eq!(expected, IFEP_KERNEL_PAYLOAD_BYTES);
            assert_eq!(actual, IFEP_KERNEL_PAYLOAD_BYTES - 1);
        }
        other => panic!("Expected InvalidLength, got {:?}", other),
    }
}

// -----------------------------------------------------------------------------
// Test 4: Disk Formatting & Label Integrity
// -----------------------------------------------------------------------------
#[test]
fn test_disk_formatting_and_label_integrity() {
    let temp = TempDiskFile::new("format_label");
    let size_mb = 10;
    let sector_size = 1280;

    let fs = FepFilesystem::format_new_image(&temp.path, size_mb, "FEP0", sector_size)
        .expect("Formatting failed");

    assert_eq!(fs.label().magic, LABEL_MAGIC);
    assert_eq!(fs.label().pack_name_str(), "FEP0");
    assert_eq!(fs.label().version, 1);
    assert_eq!(fs.label().bytes_per_sector, 1280);
    assert_eq!(fs.label().root_dir_start_dpn, 1);
    assert_eq!(fs.label().root_dir_length, 8);
    assert!(fs.label().free_pages_start_dpn > 8);
    assert!(fs.label().total_pages >= (size_mb * 1024 * 1024 / 1280) as u32);

    drop(fs);

    // Verify Sector 0 directly on the raw file
    let mut file = File::open(&temp.path).expect("Cannot open raw image");
    let mut sector0 = [0u8; 1280];
    file.read_exact(&mut sector0).expect("Cannot read sector 0");
    assert_eq!(&sector0[0..4], b"LABL");

    let parsed_label = DiskLabel::from_bytes(&sector0).expect("Cannot parse DiskLabel from sector 0");
    assert_eq!(parsed_label.pack_name_str(), "FEP0");
    assert!(parsed_label.validate().is_ok());
}

// -----------------------------------------------------------------------------
// Test 5: Kernel Packaging & Directory Entry
// -----------------------------------------------------------------------------
#[test]
fn test_kernel_packaging_and_directory_entry() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping test: authentic kernel not found");
        return;
    }

    let temp = TempDiskFile::new("kernel_pkg");
    let mut fs = FepFilesystem::format_new_image(&temp.path, 500, "FEP0", 1280)
        .expect("Format failed");

    let kernel_bytes = fs::read(kernel_path).expect("Failed to read kernel file");
    let info = KernelPackager::package_kernel(&mut fs, &kernel_bytes, "I330-KERNEL.FEP.1", true)
        .expect("Packaging kernel failed");

    assert_eq!(info.blocks_required, 195);
    assert_eq!(fs.label().kernel_path_str(), ">I330-KERNEL.FEP.1");

    // Inspect directory entry
    let kernel_entry = fs.find_file(">I330-KERNEL.FEP.1").expect("Kernel not in directory");
    assert_eq!(kernel_entry.name_str(), "I330-KERNEL");
    assert_eq!(kernel_entry.type_str(), "FEP");
    assert_eq!(kernel_entry.version(), 1);
    assert_eq!(kernel_entry.length_in_bytes(), IFEP_KERNEL_PAYLOAD_BYTES as u32);
    assert_eq!(kernel_entry.length_in_pages(), 195);
}

// -----------------------------------------------------------------------------
// Test 6: Stream Readability & Roundtrip
// -----------------------------------------------------------------------------
#[test]
fn test_stream_readability_and_roundtrip() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping test: authentic kernel not found");
        return;
    }

    let temp = TempDiskFile::new("roundtrip");
    let mut fs = FepFilesystem::format_new_image(&temp.path, 500, "FEP0", 1280)
        .expect("Format failed");

    let kernel_bytes = fs::read(kernel_path).expect("Failed to read kernel file");
    KernelPackager::package_kernel(&mut fs, &kernel_bytes, "I330-KERNEL.FEP.1", true)
        .expect("Packaging kernel failed");

    let kernel_entry = fs.find_file(">I330-KERNEL.FEP.1").unwrap().clone();
    let reassembled = fs.read_file_data(&kernel_entry).expect("Failed to reassemble kernel data");

    assert_eq!(reassembled.len(), IFEP_KERNEL_PAYLOAD_BYTES);
    assert_eq!(&reassembled[..], &kernel_bytes[0..IFEP_KERNEL_PAYLOAD_BYTES]);
}

// -----------------------------------------------------------------------------
// Test 7: Disk Verifier Clean Image
// -----------------------------------------------------------------------------
#[test]
fn test_disk_verifier_clean_image() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping test: authentic kernel not found");
        return;
    }

    let temp = TempDiskFile::new("verifier_clean");
    let mut fs = FepFilesystem::format_new_image(&temp.path, 500, "FEP0", 1280)
        .expect("Format failed");

    let kernel_bytes = fs::read(kernel_path).expect("Failed to read kernel file");
    KernelPackager::package_kernel(&mut fs, &kernel_bytes, "I330-KERNEL.FEP.1", true)
        .expect("Packaging kernel failed");
    fs.flush().expect("Flush failed");
    drop(fs);

    let report = DiskVerifier::verify_image(&temp.path, false)
        .expect("Verifier execution failed");

    assert!(report.is_ok(), "Verification failed: {:?}", report.errors);
    assert!(report.kernel_bootable, "Kernel should be bootable");
    assert_eq!(report.errors.len(), 0);
    assert!(report.verified_blocks >= 195);
}

// -----------------------------------------------------------------------------
// Test 8: Disk Verifier Corrupt Checkword Detection
// -----------------------------------------------------------------------------
#[test]
fn test_disk_verifier_corrupt_checkword_detection() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping test: authentic kernel not found");
        return;
    }

    let temp = TempDiskFile::new("verifier_corrupt_cw");
    let mut fs = FepFilesystem::format_new_image(&temp.path, 500, "FEP0", 1280)
        .expect("Format failed");

    let kernel_bytes = fs::read(kernel_path).expect("Failed to read kernel file");
    KernelPackager::package_kernel(&mut fs, &kernel_bytes, "I330-KERNEL.FEP.1", true)
        .expect("Packaging kernel failed");
    fs.flush().expect("Flush failed");

    let target_dpn = fs.find_file(">I330-KERNEL.FEP.1").unwrap().extents()[0].start_dpn + 5;
    drop(fs);

    // Corrupt checkword A on target_dpn
    let mut file = OpenOptions::new().read(true).write(true).open(&temp.path).unwrap();
    let offset = (target_dpn as u64) * 1280 + 12; // checkword_a offset
    file.seek(SeekFrom::Start(offset)).unwrap();
    file.write_all(&[0x00, 0x00, 0x00, 0x00]).unwrap();
    file.flush().unwrap();
    drop(file);

    let report = DiskVerifier::verify_image(&temp.path, false).expect("Verifier execution failed");
    assert!(!report.is_ok());
    let found = report.errors.iter().any(|e| match e {
        VerificationError::CheckwordMismatch { dpn, .. } => *dpn == target_dpn,
        _ => false,
    });
    assert!(found, "Expected CheckwordMismatch at DPN {}", target_dpn);
}

// -----------------------------------------------------------------------------
// Test 9: Disk Verifier Extent Overlap Detection
// -----------------------------------------------------------------------------
#[test]
fn test_disk_verifier_extent_overlap_detection() {
    let geom = DiskGeometry::from_size_mb(10, 1280).unwrap();
    let buffer = vec![0u8; (geom.total_pages() as usize) * 1280];
    let cursor = Cursor::new(buffer);

    let mut fs = FepFilesystem::format(cursor, geom, "TESTPACK").unwrap();
    let file_a = fs.create_file("FILE-A", "TXT", b"First file", 0).unwrap();
    let _file_b = fs.create_file("FILE-B", "TXT", b"Second file", 0).unwrap();

    // Force extent of file_b to overlap file_a
    let overlap_dpn = file_a.extents()[0].start_dpn;
    fs.entries_mut().iter_mut().find(|e| e.name_str() == "FILE-B").unwrap().extents = vec![
        DataMapExtent::new(1, overlap_dpn),
    ];
    fs.flush_system_files().unwrap();

    let mut cursor_dev = fs.into_inner();
    let report = DiskVerifier::verify_device(&mut cursor_dev, false).unwrap();
    assert!(!report.is_ok());
    let found = report.errors.iter().any(|e| match e {
        VerificationError::ExtentOverlap { dpn, .. } => *dpn == overlap_dpn,
        _ => false,
    });
    assert!(found, "Expected ExtentOverlap error at DPN {}", overlap_dpn);
}

// -----------------------------------------------------------------------------
// Test 10: CLI Subcommands End-to-End
// -----------------------------------------------------------------------------
#[test]
fn test_cli_subcommands_end_to_end() {
    let kernel_path = Path::new(AUTHENTIC_KERNEL_PATH);
    if !kernel_path.exists() {
        eprintln!("[!] Skipping CLI test: authentic kernel not found");
        return;
    }

    let temp = TempDiskFile::new("cli_e2e");
    let exe = env!("CARGO_BIN_EXE_ivory-disk");

    // 1. format
    let status = Command::new(exe)
        .args([
            "format",
            "--image",
            temp.path.to_str().unwrap(),
            "--size-mb",
            "500",
            "--pack-name",
            "FEP0",
        ])
        .status()
        .expect("Failed to run ivory-disk format");
    assert!(status.success(), "Format command failed");

    // 2. add-kernel
    let status = Command::new(exe)
        .args([
            "add-kernel",
            "--image",
            temp.path.to_str().unwrap(),
            "--kernel",
            kernel_path.to_str().unwrap(),
            "--target-name",
            "I330-KERNEL.FEP.1",
        ])
        .status()
        .expect("Failed to run ivory-disk add-kernel");
    assert!(status.success(), "AddKernel command failed");

    // 3. add-file
    let mut dummy_file = temp.path.clone();
    dummy_file.set_extension("txt");
    fs::write(&dummy_file, b"; Custom Boot Script\nStart\n").unwrap();

    let status = Command::new(exe)
        .args([
            "add-file",
            "--image",
            temp.path.to_str().unwrap(),
            "--local-file",
            dummy_file.to_str().unwrap(),
            "--target-name",
            "CUSTOM.BOOT.1",
        ])
        .status()
        .expect("Failed to run ivory-disk add-file");
    let _ = fs::remove_file(&dummy_file);
    assert!(status.success(), "AddFile command failed");

    // 4. ls
    let output = Command::new(exe)
        .args(["ls", "--image", temp.path.to_str().unwrap()])
        .output()
        .expect("Failed to run ivory-disk ls");
    assert!(output.status.success(), "Ls command failed");
    let ls_str = String::from_utf8_lossy(&output.stdout);
    assert!(ls_str.contains("I330-KERNEL"));
    assert!(ls_str.contains("CUSTOM"));

    // 5. verify
    let status = Command::new(exe)
        .args(["verify", "--image", temp.path.to_str().unwrap()])
        .status()
        .expect("Failed to run ivory-disk verify");
    assert!(status.success(), "Verify command failed");
}
