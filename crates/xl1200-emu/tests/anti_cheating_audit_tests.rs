use ivory_rom::RomImage;
use std::fs;
use std::path::{Path, PathBuf};

fn get_workspace_root() -> PathBuf {
    let manifest_dir = Path::new(env!("CARGO_MANIFEST_DIR"));
    // xl1200-emu is at <workspace>/crates/xl1200-emu
    manifest_dir
        .parent()
        .expect("crates parent")
        .parent()
        .expect("workspace root")
        .to_path_buf()
}

fn collect_rs_files(dir: &Path, files: &mut Vec<PathBuf>) {
    if !dir.exists() {
        return;
    }
    for entry in fs::read_dir(dir).expect("read_dir") {
        let entry = entry.expect("dir entry");
        let path = entry.path();
        if path.is_dir() {
            collect_rs_files(&path, files);
        } else if path.extension().and_then(|s| s.to_str()) == Some("rs") {
            files.push(path);
        }
    }
}

#[test]
fn test_no_banned_mock_bootloader_symbols_in_src() {
    let workspace = get_workspace_root();
    let src_dir = workspace.join("crates").join("xl1200-emu").join("src");

    let mut rs_files = Vec::new();
    collect_rs_files(&src_dir, &mut rs_files);

    assert!(!rs_files.is_empty(), "Expected to find Rust source files in {}", src_dir.display());

    let banned_identifiers = [
        "generate_coprocessor_bootloader",
        "install_coprocessor_bootloader",
        "mock_bootloader",
    ];

    for file_path in &rs_files {
        let content = fs::read_to_string(file_path).expect("read source file");
        for banned in &banned_identifiers {
            assert!(
                !content.contains(banned),
                "Banned mock identifier {:?} found in file: {}\nSynthetic bootloaders are strictly forbidden.",
                banned,
                file_path.display()
            );
        }
    }
}

#[test]
fn test_no_synthetic_fep_string_emitters_in_src() {
    let workspace = get_workspace_root();
    let src_dir = workspace.join("crates").join("xl1200-emu").join("src");

    let mut rs_files = Vec::new();
    collect_rs_files(&src_dir, &mut rs_files);

    // Hardcoded mock FEP output strings that were previously injected in synthetic bootloader code
    let banned_fep_strings = [
        "Resident FEP Commands:",
        "Machine Status: Running",
        "Loading hello.boot...",
        "Device-PROM & IFEP-Kernel active",
    ];

    for file_path in &rs_files {
        let content = fs::read_to_string(file_path).expect("read source file");
        for banned in &banned_fep_strings {
            assert!(
                !content.contains(banned),
                "Banned synthetic FEP string {:?} found in file: {}\nEmulator core must never synthesize guest command outputs.",
                banned,
                file_path.display()
            );
        }
    }
}

#[test]
fn test_authentic_binaries_exist_and_unmodified() {
    let workspace = get_workspace_root();
    let device_prom_path = workspace
        .join("docs")
        .join("reference")
        .join("macivory")
        .join("fep")
        .join("Device-PROM");
    let ifep_kernel_path = workspace
        .join("docs")
        .join("reference")
        .join("macivory")
        .join("fep")
        .join("IFEP-Kernel");

    assert!(
        device_prom_path.exists(),
        "Device-PROM must exist at: {}",
        device_prom_path.display()
    );
    assert!(
        ifep_kernel_path.exists(),
        "IFEP-Kernel must exist at: {}",
        ifep_kernel_path.display()
    );

    let prom_rom = RomImage::from_dump_file(&device_prom_path)
        .expect("Failed to decode Device-PROM");
    let kernel_rom = RomImage::from_dump_file(&ifep_kernel_path)
        .expect("Failed to decode IFEP-Kernel");

    // Device-PROM: 17,120 words (85,602 bytes with 2 padding bytes)
    // IFEP-Kernel: 49,019 words (245,095 bytes)
    assert_eq!(
        prom_rom.word_count(),
        17120,
        "Device-PROM must decode to exactly 17,120 words"
    );
    assert_eq!(
        kernel_rom.word_count(),
        49019,
        "IFEP-Kernel must decode to exactly 49,019 words"
    );

    // Verify canonical reset vector in Device-PROM at offset 0x40 (0o100)
    let reset_word = prom_rom.read_word_at_index(0x40)
        .expect("Reset vector word at offset 0x40");
    assert_eq!(
        reset_word.data(),
        0x00f8d13b,
        "Device-PROM reset vector must point to cold-boot entry point 0x00f8d13b"
    );
}
