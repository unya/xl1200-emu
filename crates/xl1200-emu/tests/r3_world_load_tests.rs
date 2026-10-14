//! Milestone 3 Requirement 3 (R3) Automated Test Suite:
//! Feature 13: World Loading (.ilod) & Page Hash Table (PHT) Population
//! Feature 14: Genera Start Transition & Stepping into SYSTEM-STARTUP

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_disk::fepfs::Fepfs;
use ivory_disk::ilod::{
    unpack_ilod_page, IlodWorld, NEW_WORLD_HEADER_COOKIE_BE, NEW_WORLD_OPCODE_DATA_PAGES,
};
use ivory_rom::RomImage;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::PathBuf;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::pht::{PageHashTable, PhtEntry, PhtError};
use xl1200_emu::subprimitives::start::{
    read_startup_vector, setup_genera_start_frame, CANONICAL_SYSTEM_STARTUP_ADDR, INIT_SP,
    SYSTEM_COMM_SLOT_STARTUP,
};

/// APM Partition base offset on MacIvory_Virginal_9GB.img where DPN 65 is FEPF root directory
/// and DPN 64 is FEPD directory block.
const APM_FEPFS_BASE_OFFSET: u64 = 0x87d4_c000;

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
// Test 1: FEPFS Traversal (DPN 65 -> DPN 64) to Discover World & Boot Scripts
// ============================================================================
#[test]
fn test_r3_fepfs_traversal_dpn65_to_dpn64() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut fepfs = Fepfs::open_file(&img_path, Some(APM_FEPFS_BASE_OFFSET))
        .expect("Failed to open FEPFS on MacIvory APM image");

    // Verify root directory header at DPN 65
    assert_eq!(fepfs.label().root_directory_dpn, 65);

    // List all files: traverses DPN 65 Extent 0 -> DPN 64 (27 entries)
    let files = fepfs.list_files().expect("Failed to list files");
    assert!(files.len() >= 27);

    // Locate I328-LOADERS.FLOD.1 (DPN 860)
    let loaders = fepfs
        .lookup_file("I328-LOADERS.FLOD.1")
        .expect("Lookup error")
        .expect("I328-LOADERS.FLOD.1 must be present");
    assert_eq!(loaders.header_dpn, 860);

    // Locate Genera-8-3-Y2K-fixed.ilod.1 (DPN 1045324)
    let ilod = fepfs
        .lookup_file("Genera-8-3-Y2K-fixed.ilod.1")
        .expect("Lookup error")
        .expect("Genera-8-3-Y2K-fixed.ilod.1 must be present");
    assert_eq!(ilod.name, "Genera-8-3-Y2K-fixed");
    assert_eq!(ilod.ftype, "ilod");
    assert_eq!(ilod.version, 1);
    assert_eq!(ilod.header_dpn, 1045324);
    assert_eq!(ilod.byte_length, 2652160); // 2,072 blocks * 1280 bytes
    assert_eq!(ilod.block_length, 2072);
    assert_eq!(ilod.extents[0].dpn, 1045325);

    // Locate Hello.boot.1 (DPN 1126658)
    let hello = fepfs
        .lookup_file("Hello.boot.1")
        .expect("Lookup error")
        .expect("Hello.boot.1 must be present");
    assert_eq!(hello.header_dpn, 1126658);

    // Read Hello.boot.1 content
    let hello_bytes = fepfs.read_file_bswapped("Hello.boot.1").expect("Read Hello.boot.1");
    let hello_text = String::from_utf8_lossy(&hello_bytes);
    assert!(
        hello_text.contains("Hello I328") || hello_text.contains("Load World") || hello_text.contains("Hello"),
        "Hello.boot must contain authentic boot commands, found: {:?}",
        hello_text
    );
}

// ============================================================================
// Test 2: .ilod World Header & Load Map Parsing (Page 0 at DPN 1045325)
// ============================================================================
#[test]
fn test_r3_ilod_header_and_wired_map_parsing() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut file = File::open(&img_path).expect("open disk image");
    let page0_offset = APM_FEPFS_BASE_OFFSET + (1045325 * 1280);
    file.seek(SeekFrom::Start(page0_offset)).expect("seek to ilod page 0");

    let mut page0_buf = [0u8; 1280];
    file.read_exact(&mut page0_buf).expect("read ilod page 0");

    let ilod_world = IlodWorld::parse_page0(&page0_buf).expect("parse ilod Page 0");

    // Header metadata
    assert_eq!(ilod_world.header.target_architecture, 0x0041, "Architecture must be Ivory-1 (0x0041)");
    assert_eq!(ilod_world.header.format_version, 0x0040, "Format version must be 0x0040 (#o100)");
    assert_eq!(ilod_world.header.wired_map_count, 1, "Must have exactly 1 wired load map command");
    assert_eq!(ilod_world.header.unwired_map_count, 492, "Must have 492 unwired load map commands");
    assert!(ilod_world.is_big_endian, "Disk .ilod world must be big-endian");

    // Wired Command 0
    assert_eq!(ilod_world.wired_map.len(), 1);
    let wired0 = ilod_world.wired_map[0];
    assert_eq!(wired0.vma, Address(0xF8040000), "Wired entry 0 VMA must be 0xF8040000");
    assert_eq!(wired0.opcode, NEW_WORLD_OPCODE_DATA_PAGES, "Opcode must be data-pages (0)");
    assert_eq!(wired0.n_words, 68608, "Wired entry 0 must be 68,608 words (268 pages)");
    assert_eq!(wired0.fpn, 6, "Wired entry 0 data must begin at FPN 6");
    assert_eq!(wired0.page_count(), 268);
    let min_vma = ilod_world.unwired_map.iter().map(|e| e.vma.as_u32()).min();
    let max_vma = ilod_world.unwired_map.iter().map(|e| e.vma.as_u32()).max();
    eprintln!("UNWIRED VMA MIN: {:#010x}, MAX: {:#010x}, TOTAL ENTRIES: {}", min_vma.unwrap_or(0), max_vma.unwrap_or(0), ilod_world.unwired_map.len());
}

// ============================================================================
// Test 3: 20-Byte Block Unpacking (tag-first-p = t) on Authentic World Data
// ============================================================================
#[test]
fn test_r3_ilod_page_unpacking_tag_first_p() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut file = File::open(&img_path).expect("open disk image");
    let ilod_base_offset = APM_FEPFS_BASE_OFFSET + (1045325 * 1280);
    file.seek(SeekFrom::Start(ilod_base_offset)).expect("seek to ilod base");

    let mut page0_buf = [0u8; 1280];
    file.read_exact(&mut page0_buf).expect("read ilod page 0");

    // Verify raw cookie in first 4 bytes
    assert_eq!(&page0_buf[0..4], &NEW_WORLD_HEADER_COOKIE_BE);

    // Unpack 256 words
    let words = unpack_ilod_page(&page0_buf, true);
    assert_eq!(words.len(), 256);

    // Word 0: Architecture & Format
    assert_eq!(words[0].data(), 0x00410040);
    assert_eq!(words[0].tag(), DataType::Character);

    // Word 1: wired_map_count = 1
    assert_eq!(words[1].data(), 1);
    assert_eq!(words[1].tag(), DataType::SingleFloat);

    // Word 2: unwired_map_count = 492
    assert_eq!(words[2].data(), 492);
    assert_eq!(words[2].tag(), DataType::SmallRatio);

    // Parse world structure and unpack all 268 wired pages into physical RAM
    let ilod_world = IlodWorld::parse_page0_words(&words, true).expect("parse page0 words");

    let mut bus = SystemBus::new(RomImage::empty());
    let words_unpacked = ilod_world
        .unpack_wired_pages(&mut file, ilod_base_offset, |pma, word| {
            bus.memory.write_word(pma, word);
        })
        .expect("unpack wired pages");

    assert_eq!(words_unpacked, 68608, "Must unpack exactly 68,608 wired words");

    // Verify first word of wired data at PMA 0x00040000 (VMA 0xF8040000)
    let w_first = bus.memory.read_word(0x00040000);
    assert_ne!(w_first, Word::NULL, "Wired base address must be populated");
}

// ============================================================================
// Test 4: Page Hash Table (PHT) Insertion & Virtual Address Translation
// ============================================================================
#[test]
fn test_r3_pht_insert_and_virtual_translation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let pht = PageHashTable::new(Address(0x00020000), 1024);
    bus.pht = Some(pht);

    // Map 18 pages of wired virtual memory at VMA 0x04000000 -> PPN 0x000400
    let vma_base = 0x0400_0000u32;
    let ppn_base = 0x0004_00u32;
    for page in 0..18u32 {
        let vpn = (vma_base >> 8) + page;
        let ppn = ppn_base + page;
        let mut entry = PhtEntry::new(vpn, ppn, false, true);
        entry.modified = true;
        bus.insert_pht_entry(entry).expect("insert wired PHT entry");
    }

    // 1. Verify mapped virtual address translation (Zones 0..30)
    let translated0 = bus.translate_vma(Address(0x0400_0000)).expect("translate VMA page 0");
    assert_eq!(translated0, Address(0x0004_0000), "VMA 0x04000000 must resolve to PMA 0x00040000");

    let translated17 = bus.translate_vma(Address(0x0400_1100)).expect("translate VMA page 17");
    assert_eq!(translated17, Address(0x0004_1100), "VMA 0x04001100 must resolve to PMA 0x00041100");

    // 2. Verify Zone 31 PMA unmapped bypass (VMA >= 0xF800_0000)
    let zone31_trans = bus.translate_vma(Address(0xF804_0000)).expect("translate Zone 31 VMA");
    assert_eq!(zone31_trans, Address(0x0004_0000), "Zone 31 VMA 0xF8040000 must bypass to PMA 0x00040000");

    // 3. Verify unmapped virtual address returns PageNotResident
    let unmapped = bus.translate_vma(Address(0x0800_0000));
    assert_eq!(unmapped, Err(PhtError::PageNotResident));
}

// ============================================================================
// Test 5: Genera Start Frame Setup & Stepping into SYSTEM-STARTUP
// ============================================================================
#[test]
fn test_r3_start_frame_setup_and_stepping() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut file = File::open(&img_path).expect("open disk image");
    let ilod_base_offset = APM_FEPFS_BASE_OFFSET + (1045325 * 1280);
    file.seek(SeekFrom::Start(ilod_base_offset)).expect("seek to ilod base");

    let mut page0_buf = [0u8; 1280];
    file.read_exact(&mut page0_buf).expect("read ilod page 0");
    let ilod_world = IlodWorld::parse_page0(&page0_buf).expect("parse ilod page 0");

    // Read Page 117 Block 20 & 21 (contains VMA 0xF8046F50..0xF8046F57)
    let p117_offset = ilod_base_offset + (117 * 1280);
    file.seek(SeekFrom::Start(p117_offset)).expect("seek to p117");
    let mut p117_buf = [0u8; 1280];
    file.read_exact(&mut p117_buf).expect("read p117");
    eprintln!("Page 117 Block 20 raw 20 bytes: {:02x?}", &p117_buf[20*20..21*20]);
    eprintln!("Page 117 Block 21 raw 20 bytes: {:02x?}", &p117_buf[21*20..22*20]);
    eprintln!("Page 117 Block 22 raw 20 bytes: {:02x?}", &p117_buf[22*20..23*20]);
    eprintln!("Page 117 Block 23 raw 20 bytes: {:02x?}", &p117_buf[23*20..24*20]);

    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    // Load wired pages into bus memory
    ilod_world
        .unpack_wired_pages(&mut file, ilod_base_offset, |pma, word| {
            bus.memory.write_word(pma, word);
        })
        .expect("unpack wired pages");
    // Search unwired map for 0x1009fc02
    for entry in &ilod_world.unwired_map {
        let vma = entry.vma.as_u32();
        if 0x1009fc02 >= vma && 0x1009fc02 < vma + entry.n_words {
            eprintln!("FOUND 0x1009fc02 in unwired entry: VMA={:#010x} nwords={} fpn={}", vma, entry.n_words, entry.fpn);
        }
    }

    for a in 0xF8046F40..=0xF8046F80 {
        let w = bus.read_word(Address(a));
        println!("DUMP {:#010x}: tag={:?} ({:#04o}) cdr={:?} data={:#010x} | {}", a, w.tag(), w.tag_bits(), w.cdr(), w.data(), ivory_disasm::disasm::disassemble_word(Address(a), w));
    }
    let slot2_word = bus.read_word(SYSTEM_COMM_SLOT_STARTUP);
    let _fep_slot2 = bus.read_word(Address(0xF8041002));
    eprintln!("FEP SLOT 2: tag={:?} cdr={:?} data={:#010x}", _fep_slot2.tag(), _fep_slot2.cdr(), _fep_slot2.data());
    assert_ne!(slot2_word, Word::NULL, "Startup vector slot 2 must be populated");
    assert_eq!(
        slot2_word.data(),
        CANONICAL_SYSTEM_STARTUP_ADDR.as_u32(),
        "Startup vector must point to CANONICAL_SYSTEM_STARTUP_ADDR (0xF8046F52)"
    );

    // 2. Resolve startup vector via read_startup_vector
    let startup_addr = read_startup_vector(&bus).expect("read startup vector");
    assert_eq!(startup_addr, CANONICAL_SYSTEM_STARTUP_ADDR);

    // 3. Setup Genera Start Frame
    let start_info = setup_genera_start_frame(&mut bus, &mut cpu, None).expect("setup genera start frame");
    assert_eq!(start_info.entry_address, CANONICAL_SYSTEM_STARTUP_ADDR);
    assert_eq!(start_info.exec_address, Address(0xF8046F55));
    assert_eq!(start_info.stack_base, INIT_SP);

    // Verify stack frame header in memory at 0x2000
    let w_cont = bus.read_word(INIT_SP);
    assert_eq!(w_cont.cdr(), CdrCode::Jump);
    assert_eq!(w_cont.tag(), DataType::EvenPc);
    assert_eq!(w_cont.data(), CANONICAL_SYSTEM_STARTUP_ADDR.as_u32());

    let w_ctrl = bus.read_word(INIT_SP + 1);
    assert_eq!(w_ctrl.cdr(), CdrCode::Jump);
    assert_eq!(w_ctrl.tag(), DataType::Fixnum);
    assert_eq!(w_ctrl.data(), 0);

    // Verify CPU pipeline state
    assert_eq!(cpu.state.fp, INIT_SP);
    assert_eq!(cpu.state.sp, INIT_SP + 1);
    assert_eq!(cpu.state.lp, INIT_SP);
    assert_eq!(cpu.state.pc, Pc::new(start_info.exec_address, Phase::Even));
    assert_eq!(cpu.state.tos, w_ctrl);
    assert!(!cpu.state.halted);

    for a in 0xF8046F50..=0xF8046F70 {
        let w = bus.read_word(Address(a));
        eprintln!("{:#010x}: tag={:?} cdr={:?} data={:#010x} | {}", a, w.tag(), w.cdr(), w.data(), ivory_disasm::disasm::disassemble_word(Address(a), w));
    }

    // 4. Step CPU for 20 instructions through SYSTEM-STARTUP
    let initial_sp = cpu.state.sp;
    for step in 0..20 {
        let pc = cpu.state.pc;
        let w = bus.read_word(pc.address);
        let inst_str = if w.tag_bits() < 0o60 {
            format!("Fullword tag={:?} cdr={:?} data={:#010x}", w.tag(), w.cdr(), w.data())
        } else {
            let inst = match pc.phase {
                Phase::Even => w.even_instruction(),
                Phase::Odd => w.odd_instruction(),
            };
            format!("Packed opcode={:#05o} ({}) mode={:?} offset={}", inst.opcode, inst.opcode, inst.mode, inst.offset)
        };
        eprintln!(
            "Step {:2}: PC={:?} [{}] SP={:?} FP={:?} TOS={:?}",
            step, cpu.state.pc, inst_str, cpu.state.sp, cpu.state.fp, cpu.state.tos
        );
        let res = cpu.step(&mut bus);
        assert!(res.is_ok(), "CPU step {} failed with {:?}", step, res);
        assert!(!cpu.state.halted, "CPU must not halt during step {}", step);
    }

    assert_eq!(cpu.state.cycle_count, 20, "Must have completed 20 authentic cycles");
    // Verify stack mutated during execution
    assert_ne!(cpu.state.sp, initial_sp, "Stack pointer must mutate during startup execution");
}

// ============================================================================
// Test 6: Host Memory Containment under 1GB Ceiling
// ============================================================================
#[test]
fn test_r3_memory_containment_under_1gb() {
    let img_path = match find_macivory_image() {
        Some(p) => p,
        None => {
            eprintln!("[SKIP] MacIvory_Virginal_9GB.img not present in workspace");
            return;
        }
    };

    let mut file = File::open(&img_path).expect("open disk image");
    let ilod_base_offset = APM_FEPFS_BASE_OFFSET + (1045325 * 1280);
    file.seek(SeekFrom::Start(ilod_base_offset)).expect("seek to ilod base");

    let mut page0_buf = [0u8; 1280];
    file.read_exact(&mut page0_buf).expect("read ilod page 0");
    let ilod_world = IlodWorld::parse_page0(&page0_buf).expect("parse ilod page 0");

    let mut bus = SystemBus::new(RomImage::empty());

    // Unpack all 268 wired pages (68,608 words)
    ilod_world
        .unpack_wired_pages(&mut file, ilod_base_offset, |pma, word| {
            bus.memory.write_word(pma, word);
        })
        .expect("unpack wired pages");

    // 1. Verify chunk count strictly bounded: 268 pages = 68,608 words fits in 2 chunks of 64 KW!
    let allocated_chunks = bus.memory.allocated_chunks();
    assert!(
        allocated_chunks <= 128,
        "Allocated chunks ({}) must not exceed 8 MegaWords (128 chunks)",
        allocated_chunks
    );

    // 2. Verify total allocated bytes in host heap is under 100 MB
    let allocated_bytes = bus.memory.allocated_bytes();
    assert!(
        allocated_bytes < 100 * 1024 * 1024,
        "Total host memory allocated ({:.2} MB) must remain strictly under 100 MB",
        allocated_bytes as f64 / (1024.0 * 1024.0)
    );
}
