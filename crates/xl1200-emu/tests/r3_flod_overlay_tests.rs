//! Milestone 3 Automated Test Suite:
//! Feature 11: FEP Filesystem Traversal & Endianness
//! Feature 12: Dynamic .flod Overlay Loading & Zone 31 RAM Population

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType};
use ivory_disasm::flod::FlodFile;
use ivory_disk::fepfs::Fepfs;
use ivory_rom::RomImage;
use std::fs;
use std::path::{Path, PathBuf};
use xl1200_emu::bus::SystemBus;
use xl1200_emu::fep::FepManager;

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

// ============================================================================
// Test 1: FLOD Byte-Swapping Auto-Detection (b"PEFI" vs b"IFEP overlayH")
// ============================================================================
#[test]
fn test_flod_bswap_autodetection() {
    let path = "genera-original/sys.sct/ifep/i328-loaders.flod.~24~";
    if !Path::new(path).exists() {
        eprintln!("[SKIP] i328-loaders.flod.~24~ not present in workspace");
        return;
    }

    // 1. Parse canonical file
    let canonical_bytes = fs::read(path).expect("read loaders.flod");
    let flod_canonical = FlodFile::parse(&canonical_bytes).expect("parse canonical flod");

    assert_eq!(flod_canonical.version, 1);
    assert_eq!(flod_canonical.kernel_uid, [92, 57, 49, 174, 243, 231, 90, 147]);
    assert_eq!(flod_canonical.commands.len(), 28);
    assert_eq!(flod_canonical.total_words(), 11034);

    let start_cmd = flod_canonical.lookup_command("Start").expect("Start command");
    assert_eq!(start_cmd.entry_address, Address(0xF8001ADD));

    let load_cmd = flod_canonical.lookup_command("Load World").expect("Load World command");
    assert_eq!(load_cmd.entry_address, Address(0xF80028C4));

    // 2. Synthesize on-disk 32-bit byte-swapped format (PEFI header)
    let mut disk_bytes = canonical_bytes.clone();
    let padded_len = (disk_bytes.len() + 3) & !3;
    disk_bytes.resize(padded_len, 0);
    for chunk in disk_bytes.chunks_exact_mut(4) {
        chunk.reverse();
    }
    assert_eq!(&disk_bytes[0..4], b"PEFI");

    // 3. Parse PEFI-swapped bytes with auto-detection
    let flod_swapped = FlodFile::parse(&disk_bytes).expect("parse PEFI-swapped flod");

    assert_eq!(flod_swapped.version, flod_canonical.version);
    assert_eq!(flod_swapped.kernel_uid, flod_canonical.kernel_uid);
    assert_eq!(flod_swapped.commands.len(), flod_canonical.commands.len());
    assert_eq!(flod_swapped.total_words(), flod_canonical.total_words());

    let start_swapped = flod_swapped.lookup_command("Start").expect("Start command");
    assert_eq!(start_swapped.entry_address, Address(0xF8001ADD));
}

// ============================================================================
// Test 2: FEPFS Directory Traversal to I328-LOADERS.FLOD.1 (DPN 65 -> DPN 64 -> DPN 860)
// ============================================================================
#[test]
fn test_fepfs_directory_traversal_to_flod() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    // APM FEPFS filesystem base where DPN 65 is FEPF root directory and DPN 64 is FEPD directory block
    let mut fepfs = Fepfs::open_file(&img_path, Some(0x87d4_c000))
        .expect("Failed to open FEPFS on MacIvory APM image");

    // Verify root directory header at DPN 65
    assert_eq!(fepfs.label().root_directory_dpn, 65);

    // List all files: traverses DPN 65 Extent 0 -> DPN 64 (27 entries)
    let files = fepfs.list_files().expect("Failed to list files");
    assert!(files.len() >= 27, "Must locate at least 27 directory entries");

    // Locate I328-LOADERS.FLOD.1
    let flod_info = fepfs
        .lookup_file("I328-LOADERS.FLOD.1")
        .expect("Lookup error")
        .expect("I328-LOADERS.FLOD.1 must be present");

    assert_eq!(flod_info.name, "I328-LOADERS");
    assert_eq!(flod_info.ftype, "FLOD");
    assert_eq!(flod_info.version, 1);
    assert_eq!(flod_info.header_dpn, 860);
    assert_eq!(flod_info.byte_length, 57125);
    assert_eq!(flod_info.block_length, 45);
    assert_eq!(flod_info.extents.len(), 1);
    assert_eq!(flod_info.extents[0].dpn, 861);
    assert_eq!(flod_info.extents[0].blocks, 45);

    // Read bswapped file bytes from disk
    let flod_data = fepfs
        .read_file_bswapped("I328-LOADERS.FLOD.1")
        .expect("Read I328-LOADERS.FLOD.1");
    assert!(flod_data.len() >= 57125);

    let parsed = FlodFile::parse(&flod_data).expect("Parse loaders.flod from disk");
    assert_eq!(parsed.version, 1);
    assert_eq!(parsed.commands.len(), 28);
}

// ============================================================================
// Test 3: FepManager Zone 31 Physical RAM Population
// ============================================================================
#[test]
fn test_fep_manager_zone31_ram_population() {
    let path = "genera-original/sys.sct/ifep/i328-loaders.flod.~24~";
    if !Path::new(path).exists() {
        eprintln!("[SKIP] i328-loaders.flod.~24~ not present in workspace");
        return;
    }

    let mut bus = SystemBus::new(RomImage::empty());
    let mut fep_mgr = FepManager::new();

    let bytes = fs::read(path).expect("read loaders.flod");
    let overlay = fep_mgr
        .load_overlay_bytes(&mut bus, &bytes)
        .expect("load overlay into Zone 31 RAM");

    assert_eq!(overlay.commands.len(), 28);
    assert_eq!(overlay.total_words, 11034);

    // Verify Section 0 at 0xF800C099 (PMA 0x0000C099): hooks overlay vector to 0xF8001100
    let w_sec0 = bus.read_word(Address(0xF800C099));
    assert_eq!(w_sec0.tag(), DataType::CompiledFunction);
    assert_eq!(w_sec0.data(), 0xF8001100);

    // Verify Section 2 at 0xF8001000 (PMA 0x00001000)
    let w_sec2 = bus.read_word(Address(0xF8001000));
    assert_eq!(w_sec2.tag(), DataType::Null);

    // Verify Section 1 entry point instructions:
    // 1. 'Start' entry at 0xF8001ADD
    let w_start = bus.read_word(Address(0xF8001ADD));
    assert_eq!(w_start.tag(), DataType::PackedInstruction(0o60));
    assert_eq!(w_start.cdr(), CdrCode::Jump);
    // Instruction even halfword: bits <17:10> opcode = 0o176 (EntryRestAccepted)
    let start_even_opcode = (w_start.data() >> 10) & 0x3FF;
    assert_eq!(start_even_opcode, 0o176, "Start entry must begin with EntryRestAccepted (0o176)");

    // 2. 'Load World' entry at 0xF80028C4
    let w_load = bus.read_word(Address(0xF80028C4));
    assert_eq!(w_load.tag(), DataType::PackedInstruction(0o60));
    assert_eq!(w_load.cdr(), CdrCode::Jump);
    let load_even_opcode = (w_load.data() >> 10) & 0x3FF;
    assert_eq!(load_even_opcode, 0o176, "Load World entry must begin with EntryRestAccepted (0o176)");
}

// ============================================================================
// Test 4: FEP Command Directory Registration & Dispatch Lookup
// ============================================================================
#[test]
fn test_fep_command_directory_registration() {
    let path = "genera-original/sys.sct/ifep/i328-loaders.flod.~24~";
    if !Path::new(path).exists() {
        eprintln!("[SKIP] i328-loaders.flod.~24~ not present in workspace");
        return;
    }

    let mut bus = SystemBus::new(RomImage::empty());
    let mut fep_mgr = FepManager::new();

    // Prior to loading: only resident commands exist
    assert!(fep_mgr.lookup_command("Show Status").is_some());
    assert!(fep_mgr.lookup_command("Hello").is_some());
    assert!(fep_mgr.lookup_command("Start").is_none());
    assert!(fep_mgr.lookup_command("Load World").is_none());

    let bytes = fs::read(path).expect("read loaders.flod");
    fep_mgr
        .load_overlay_bytes(&mut bus, &bytes)
        .expect("load overlay");

    // Both resident and overlay commands must now be queryable
    assert!(fep_mgr.commands.len() >= 36);
    assert_eq!(fep_mgr.commands.len(), fep_mgr.command_table.len());

    // Exact and case-insensitive lookups
    let start_cmd = fep_mgr.lookup_command("Start").expect("lookup Start");
    assert_eq!(start_cmd.name, "Start");
    assert_eq!(start_cmd.entry_address, Address(0xF8001ADD));

    let load_cmd = fep_mgr.lookup_command("load world").expect("lookup load world");
    assert_eq!(load_cmd.name, "Load World");
    assert_eq!(load_cmd.entry_address, Address(0xF80028C4));

    // Prefix matching
    let prefix_match = fep_mgr.lookup_command("INITIALIZE HARD").expect("prefix match");
    assert_eq!(prefix_match.name, "Initialize Hardware Tables");
    assert_eq!(prefix_match.entry_address, Address(0xF8002929));
}
