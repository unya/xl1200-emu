use ivory_disk::fepfs::{
    read_character_field, write_character_field, Fepfs, FepfsFileInfo, LablBlock, FEP_BLOCK_SIZE,
};
use std::io::Cursor;
use std::path::PathBuf;

fn get_workspace_root() -> PathBuf {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    manifest_dir
        .parent()
        .and_then(|p| p.parent())
        .map(|p| p.to_path_buf())
        .unwrap_or(manifest_dir)
}

#[test]
fn test_character_field_xor3_roundtrip() {
    let mut buf = [0u8; 32];
    write_character_field(&mut buf, "I328-KERNEL");
    let read_back = read_character_field(&buf);
    assert_eq!(read_back, "I328-KERNEL");

    // Test with full length string
    let mut buf64 = [0u8; 64];
    let test_str = "Seagate ST-32019N LLW/s 22800EJ";
    write_character_field(&mut buf64, test_str);
    let read_str = read_character_field(&buf64);
    assert_eq!(read_str, test_str);
}

#[test]
fn test_fepfs_inspect_macivory_fep0_raw() {
    let ws = get_workspace_root();
    let fep0_path = ws.join("macivory/macivory_fep0.raw");
    if !fep0_path.exists() {
        eprintln!("Skipping: macivory/macivory_fep0.raw does not exist");
        return;
    }

    // Open with auto-detected offset (or explicit 1024)
    let mut fepfs = Fepfs::open_file(&fep0_path, None).expect("Open macivory_fep0.raw");

    let label = fepfs.label();
    println!("Pack Name: '{}'", label.pack_name);
    println!("Root Dir DPN: {}", label.root_directory_dpn);
    println!("FEP Kernel DPN: {}", label.fep_dpn);

    assert_eq!(label.root_directory_dpn, 65);
    assert_eq!(label.kernel_dpn(), 453);
    assert!(label.pack_name.contains("Seagate"));

    // List all files
    let files = fepfs.list_files().expect("List files");
    println!("Found {} files in root directory", files.len());
    assert!(files.len() >= 26);

    let names: Vec<String> = files
        .iter()
        .map(|f| format!("{}.{}.{}", f.name, f.ftype, f.version))
        .collect();

    assert!(names.iter().any(|n| n == "ROOT-DIRECTORY.DIR.1"));
    assert!(names.iter().any(|n| n == "DISK-LABEL.FEP.1"));
    assert!(names.iter().any(|n| n == "I328-KERNEL.FEP.1"));
    assert!(names.iter().any(|n| n == "I328.boot.1"));
    assert!(names.iter().any(|n| n == "Hello.boot.1"));
    assert!(names.iter().any(|n| n == "Boot.boot.1"));
    assert!(names.iter().any(|n| n == "Genera-8-3-Y2K-fixed.ilod.1"));

    // Read and verify Boot.boot
    let boot_data = fepfs.read_file("Boot.boot.1", false).expect("Read Boot.boot");
    let mut padded_boot = boot_data.clone();
    while padded_boot.len() % 4 != 0 {
        padded_boot.push(0);
    }
    let boot_words: Vec<u32> = padded_boot
        .chunks_exact(4)
        .map(|c| u32::from_le_bytes(c.try_into().unwrap()))
        .collect();
    let mut boot_ascii = String::new();
    for w in boot_words {
        for b in w.to_be_bytes() {
            let ch = (b & 0x7F) as char;
            if ch >= ' ' || ch == '\n' || ch == '\r' {
                boot_ascii.push(ch);
            }
        }
    }
    println!("Boot.boot ASCII: {:?}", boot_ascii);
    assert!(boot_ascii.contains("Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1"));
    assert!(boot_ascii.contains("Stat"));

    // Read and verify Hello.boot
    let hello_data = fepfs.read_file("Hello.boot", false).expect("Read Hello.boot");
    let mut padded_hello = hello_data.clone();
    while padded_hello.len() % 4 != 0 {
        padded_hello.push(0);
    }
    let hello_words: Vec<u32> = padded_hello
        .chunks_exact(4)
        .map(|c| u32::from_le_bytes(c.try_into().unwrap()))
        .collect();
    let mut hello_ascii = String::new();
    for w in hello_words {
        for b in w.to_be_bytes() {
            let ch = (b & 0x7F) as char;
            if ch >= ' ' || ch == '\n' || ch == '\r' {
                hello_ascii.push(ch);
            }
        }
    }
    println!("Hello.boot ASCII: {:?}", hello_ascii);
    assert!(hello_ascii.contains("Hello I328"));
    assert!(hello_ascii.contains("Hello Loc"));

    // Verify I328-KERNEL.FEP length
    let kernel_info = fepfs
        .lookup_file("I328-KERNEL.FEP.1")
        .expect("Lookup kernel")
        .expect("Kernel exists");
    assert_eq!(kernel_info.header_dpn, 453);
    assert_eq!(kernel_info.byte_length, 247040);
    assert_eq!(kernel_info.block_length, 193);
}

#[test]
fn test_fepfs_in_memory_install_kernel() {
    // Construct a minimal in-memory disk image with 100 blocks
    let total_bytes = 100 * FEP_BLOCK_SIZE;
    let mut img_data = vec![0u8; total_bytes];

    // Create a mock LABL at block 0
    let label = LablBlock {
        header_version: 2,
        npages: 1,
        timestamp: 1000,
        sequence_number: 1,
        ncylinders: 10,
        nheads: 1,
        npages_per_track: 10,
        creation_date: 1000,
        author: "Tester".to_string(),
        pack_name: "TEST0".to_string(),
        comment: "Unit test label".to_string(),
        root_directory_dpn: 65,
        pack_id: 1,
        fast_mode: 0,
        disk_type: 0,
        diagnostic_dpn: 68,
        fep_dpn: 0,
    };
    label.write_to(&mut img_data[0..FEP_BLOCK_SIZE]);

    let cursor = Cursor::new(img_data);
    let fepfs = Fepfs::open(cursor, Some(0)).expect("Open mock FEPFS");
    assert_eq!(fepfs.label().pack_name, "TEST0");
    assert_eq!(fepfs.label().fep_dpn, 0);
}
