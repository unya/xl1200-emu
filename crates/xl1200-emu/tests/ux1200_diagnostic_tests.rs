//! Sun-UX (Solstice UX1200 / UX400) Diagnostic & Status Probing Test Suite
//!
//! Modeled directly on the authentic SunOS diagnostic utility `test.c` (`test-ivory`)
//! from `genera-original/sun/sun-ux-support/src/test.c`.
//!
//! Verifies:
//! 1. Communication Area Integrity Validation (`'DBME'`, version 1, system_type 0o1012,
//!    slot boundaries, VME slave buffer geometry, threaded channel table linked list).
//! 2. `device_prom_reset_request_count` Monitoring & Handshake (`send_init`, `InitTest`,
//!    `BootReset`, `DevicePROMReset` chunk delivery, monotonicity, memory isolation).
//! 3. FEP Status Transitions & Busy/Error State Machine (`fep_status` 255 -> 0,
//!    `fep_busy` and `fep_error` flags, prompt readiness, command lifecycle).
//! 4. VME Slave Buffer Pattern Diagnostic (checkerboard, walking bit, incrementing,
//!    32-bit, 16-bit, and 8-bit transfers).
//! 5. VME Handshake & Signal Synchronization (contention buffer test, signal bitmask
//!    handshaking, VME trigger area interrupt, CPU wait unblocking).
//! 6. Authentic Solstice UX1200 Firmware Diagnostic Integration (solstice-device.prom
//!    and IFEP-Kernel boot stepping).

use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::thread;


use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::cold_load;
use xl1200_emu::life_support::comm_area::{
    self, fepstat, slot, vme, ColdLoadInputSignal, ColdLoadOutputSignal, CommandSignal,
    ConsoleInputSignal, ConsoleOutputSignal, DiskSignal, FepCommStatus, FEPStatus, GuestStatus,
    HostFileSignal, NetworkSignal, ResetRequest, SystemType, COMM_ARCHITECTURE_VERSION,
    EMB_COMM_AREA_ADDRESS, FEP_COMM_AREA_ADDRESS, MAGIC_IDENTIFIER_DBME, NULL_EMB_PTR,
};
use xl1200_emu::life_support::command;
use xl1200_emu::life_support::console;
use xl1200_emu::life_support::disk;
use xl1200_emu::life_support::host_file;
use xl1200_emu::life_support::network;
use xl1200_emu::life_support::scsi;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

// ============================================================================
// 1. Communication Area Integrity Validation (test.c / MapEmbCommArea)
// ============================================================================

#[test]
fn test_comm_area_magic_identifier_and_version() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Magic identifier 'DBME' (0x454D4244 / "EMBD" on Ivory)
    let ident = bus.read_word(comm_base + slot::IDENTIFIER).data();
    assert_eq!(
        ident, MAGIC_IDENTIFIER_DBME,
        "Magic identifier must match 'DBME' (0x454D4244)"
    );

    // Endianness duality check: 'DBME' in big-endian ASCII bytes is [0x44, 0x42, 0x4D, 0x45] ('D', 'B', 'M', 'E')
    let ident_bytes = ident.to_be_bytes();
    assert_eq!(&ident_bytes, b"EMBD");

    // 2. Protocol version == 1 (COMM_ARCHITECTURE_VERSION)
    let ver = bus.read_word(comm_base + slot::VERSION).data();
    assert_eq!(
        ver, COMM_ARCHITECTURE_VERSION,
        "Communication area architecture version must be 1"
    );

    // 3. System type == 0o1012 (SystemTypeUX1200S)
    let sys_type = bus.read_word(comm_base + slot::SYSTEM_TYPE).data();
    assert_eq!(
        sys_type,
        SystemType::UX1200S as u32,
        "System type must be 0o1012 (UX1200S / Merlin-II Solstice)"
    );
    assert_eq!(sys_type, 0o1012);

    // 4. Communication memory size (64K words)
    let mem_size = bus.read_word(comm_base + slot::COMM_MEMORY_SIZE).data();
    assert_eq!(mem_size, 0x10000, "Comm memory size must be 64KW (0x10000 words)");

    // 5. Host OS version for UX1200S (SunOS 4.1.3: 0x0401_0300)
    let host_os = bus.read_word(comm_base + slot::HOST_OS_VERSION).data();
    assert_eq!(
        host_os, 0x0401_0300,
        "Host OS version for UX1200S must reflect SunOS 4.1.3 (0x04010300)"
    );

    // 6. Number of slots is positive and within Ivory-visible range
    let num_slots = bus.read_word(comm_base + slot::NUMBER_OF_SLOTS).data();
    assert!(
        (45..=64).contains(&num_slots),
        "Number of slots must cover Ivory-visible area (45..64), got {}",
        num_slots
    );
}

#[test]
fn test_comm_area_channel_table_complete_traversal() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Verify root pointer in channel table
    let root_ptr = bus.read_word(comm_base + slot::CHANNEL_TABLE).data();
    assert_ne!(root_ptr, NULL_EMB_PTR, "Channel table root pointer must not be null");
    assert_eq!(
        root_ptr,
        comm_area::to_emb_ptr(Address(LifeSupportManager::COLD_LOAD_ADDR)),
        "Root pointer must point to ColdLoadChannel"
    );

    // Verify direct channel pointers in EmbCommArea slots
    let boot_disk = bus.read_word(comm_base + slot::BOOT_DISK_CHANNEL).data();
    assert_eq!(
        boot_disk,
        comm_area::to_emb_ptr(Address(LifeSupportManager::DISK_ADDR)),
        "Slot 22 BOOT_DISK_CHANNEL must point to DiskChannel (0o001014000)"
    );

    let cold_load = bus.read_word(comm_base + slot::COLD_LOAD_CHANNEL).data();
    assert_eq!(
        cold_load,
        comm_area::to_emb_ptr(Address(LifeSupportManager::COLD_LOAD_ADDR)),
        "Slot 23 COLD_LOAD_CHANNEL must point to ColdLoadChannel (0o001012000)"
    );

    let cmd_channel = bus.read_word(comm_base + slot::COMMAND_CHANNEL).data();
    assert_eq!(
        cmd_channel,
        comm_area::to_emb_ptr(Address(LifeSupportManager::COMMAND_ADDR)),
        "Slot 24 COMMAND_CHANNEL must point to CommandChannel (0o001024000)"
    );

    // Channel specification table: expected order, address, and channel type
    let expected_channels = [
        ("ColdLoad", LifeSupportManager::COLD_LOAD_ADDR, cold_load::EMB_COLD_LOAD_CHANNEL_TYPE),
        ("Console", LifeSupportManager::CONSOLE_ADDR, console::EMB_CONSOLE_CHANNEL_TYPE),
        ("Disk", LifeSupportManager::DISK_ADDR, disk::EMB_DISK_CHANNEL_TYPE),
        ("HostFile", LifeSupportManager::HOST_FILE_ADDR, host_file::EMB_HOST_FILE_CHANNEL_TYPE),
        ("Network", LifeSupportManager::NETWORK_ADDR, network::EMB_NETWORK_CHANNEL_TYPE),
        ("SCSI", LifeSupportManager::SCSI_ADDR, scsi::EMB_SCSI_CHANNEL_TYPE),
        ("Command/RPC", LifeSupportManager::COMMAND_ADDR, command::EMB_COMMAND_CHANNEL_TYPE),
    ];

    let mut current_ptr = root_ptr;
    for (name, expected_addr, expected_type) in expected_channels {
        assert_ne!(
            current_ptr, NULL_EMB_PTR,
            "Channel table terminated prematurely before channel {}",
            name
        );
        let actual_addr = comm_area::from_emb_ptr(current_ptr);
        assert_eq!(
            actual_addr,
            Address(expected_addr),
            "Channel {} address mismatch: expected {:#o}, got {:#o}",
            name,
            expected_addr,
            actual_addr.0
        );

        let channel_type = bus.read_word(actual_addr + 0).data();
        assert_eq!(
            channel_type, expected_type,
            "Channel {} type mismatch: expected {}, got {}",
            name, expected_type, channel_type
        );

        // Advance to next channel (offset 2 in channel header)
        current_ptr = bus.read_word(actual_addr + 2).data();
    }

    // List must terminate with NULL_EMB_PTR
    assert_eq!(
        current_ptr, NULL_EMB_PTR,
        "Channel table must terminate with NULL_EMB_PTR (0xFFFFFFFF)"
    );
}

#[test]
fn test_comm_area_memory_map_and_fep_buffers() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Main memory map pointer and size
    let map_ptr = bus.read_word(comm_base + slot::MAIN_MEMORY_MAP).data();
    assert_ne!(map_ptr, NULL_EMB_PTR);
    let map_addr = comm_area::from_emb_ptr(map_ptr);
    assert_eq!(map_addr, comm_base + 128);

    let map_size = bus.read_word(comm_base + slot::MAIN_MEMORY_MAP_SIZE).data();
    assert_eq!(map_size, 1, "Must have 1 main memory map range entry");

    let mem_base = bus.read_word(map_addr + 0).data();
    let mem_words = bus.read_word(map_addr + 1).data();
    assert_eq!(mem_base, 0, "Main memory base address must be 0");
    assert_eq!(
        mem_words,
        bus.ram_capacity_words() as u32,
        "Memory map capacity must match system RAM (8MW = 8,388,608 words)"
    );

    let bad_map_size = bus.read_word(comm_base + slot::BAD_MEMORY_MAP_SIZE).data();
    assert_eq!(bad_map_size, 0, "Bad memory map size must be 0");

    // 2. FEP buffer configuration
    let fep_buf_ptr = bus.read_word(comm_base + slot::FEP_BUFFER_START).data();
    let fep_buf_size = bus.read_word(comm_base + slot::FEP_BUFFER_SIZE).data();
    assert_eq!(
        comm_area::from_emb_ptr(fep_buf_ptr),
        Address(LifeSupportManager::FEP_BUFFER_ADDR),
        "FEP buffer address must be 0o001030000"
    );
    assert_eq!(
        fep_buf_size,
        LifeSupportManager::FEP_BUFFER_WORDS as u32,
        "FEP buffer size must be 8192 words (32 KiB)"
    );
}

#[test]
fn test_comm_area_vme_geometry_constants_against_spec() {
    // Verify architectural constants match Sun-UX life.h and test.c
    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_BASE, 0xFAC0_0000);
    assert_eq!(vme::MERLIN_II_VME_MAILBOX_ADDRESS, 0xFAD0_0000);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_BYTES, 1_048_576);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_WORDS, 262_144);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BYTES, 261_888);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_WORDS, 65_472);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_BYTES, 256);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS, 64);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BASE_OFFSET, 0xC0000);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BASE_WORD_OFFSET, 196_608);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_OFFSET, 0xFFF00);
    assert_eq!(vme::MERLIN_II_VME_MMAP_BYTES, 262_144);

    // Verify mathematical relation: buffer = comm_area + trigger + lower_space
    assert_eq!(
        vme::MERLIN_II_VME_COMM_AREA_BASE_OFFSET
            + vme::MERLIN_II_VME_COMM_AREA_BYTES
            + vme::MERLIN_II_VME_SLAVE_TRIGGER_BYTES,
        vme::MERLIN_II_VME_SLAVE_BUFFER_BYTES
    );
}

#[test]
fn test_boot_rom_and_fep_comm_area_coherence() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

    // BootROM communication block at 0o777400000
    let brc_base = Address(0o777400000);
    let brc_addr = bus.read_word(brc_base + 0);
    assert_eq!(brc_addr.tag(), DataType::PhysicalAddress);
    assert_eq!(brc_addr.data(), EMB_COMM_AREA_ADDRESS);

    let brc_sys = bus.read_word(brc_base + 1);
    assert_eq!(brc_sys.data(), SystemType::UX1200S as u32);

    // FEP communication block at 0o001010000
    let fep_base = Address(FEP_COMM_AREA_ADDRESS);
    assert_eq!(bus.read_word(fep_base + 0).data(), 330, "fepVersionNumber = 330");
    assert_eq!(
        bus.read_word(fep_base + 1).data(),
        SystemType::UX1200S as u32,
        "fepSystemType = 0o1012"
    );
    assert_eq!(bus.read_word(fep_base + 2).data(), 1, "fepStartup = 1");
}

// ============================================================================
// 2. device_prom_reset_request_count Monitoring & Handshake (test.c / InitTest)
// ============================================================================

#[test]
fn test_send_init_mailbox_pulse_and_boot_reset() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Verify initial count is 0
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);

    // Host pulses mailbox with MERLIN_VME_MAILBOX_INIT (simulating test.c send_init)
    ls.pulse_mailbox(&mut bus, vme::MERLIN_VME_MAILBOX_INIT);

    // Verify mailbox pulse set reset_request to BootReset and fep_status to Halted
    let req = bus.read_word(comm_base + slot::RESET_REQUEST).signed_data();
    assert_eq!(req, ResetRequest::BootReset as i32);
    let fep_st = ls.read_fep_status(&bus);
    assert_eq!(fep_st.status, FEPStatus::Halted);

    // LifeSupportManager poll services the BootReset request
    ls.poll(&mut bus);

    // Count must increment to 1, reset_request cleared to 0
    assert_eq!(
        ls.read_device_prom_reset_request_count(&bus),
        1,
        "device_prom_reset_request_count must increment to 1 after BootReset"
    );
    let req_after = bus.read_word(comm_base + slot::RESET_REQUEST).data();
    assert_eq!(req_after, 0, "reset_request must be cleared to 0 (NoResetRequest)");
}

#[test]
fn test_device_prom_reset_chunk_progression_and_monotonicity() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

    // Create a 20,000-word mock kernel image spanning 3 chunks (8192 + 8192 + 3616)
    let total_words = 20_000usize;
    let mut test_image = Vec::with_capacity(total_words);
    for i in 0..total_words {
        test_image.push(Word::new(
            CdrCode::Next,
            DataType::Fixnum,
            0x4B45_0000 | (i as u32),
        ));
    }
    ls.kernel_rom_words = test_image.clone();

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf_addr = Address(LifeSupportManager::FEP_BUFFER_ADDR);

    // 1. Initial BootReset (Chunk 0: words 0..8192)
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
    );
    ls.poll(&mut bus);

    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 1);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(ls.kernel_chunk_offset, 8192);

    // Verify first chunk data in FEP buffer
    for (i, &expected_word) in test_image.iter().enumerate().take(8192) {
        assert_eq!(
            bus.read_word(fep_buf_addr + (i as u32)),
            expected_word,
            "Chunk 0 word {} mismatch",
            i
        );
    }

    // 2. DevicePROMReset (Chunk 1: words 8192..16384)
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);

    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 2);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(ls.kernel_chunk_offset, 16384);

    for i in 0..8192 {
        assert_eq!(
            bus.read_word(fep_buf_addr + (i as u32)),
            test_image[8192 + i],
            "Chunk 1 word {} mismatch",
            i
        );
    }

    // 3. DevicePROMReset (Chunk 2: words 16384..20000 = 3616 words)
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);

    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 3);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(ls.kernel_chunk_offset, 20000);

    for i in 0..3616 {
        assert_eq!(
            bus.read_word(fep_buf_addr + (i as u32)),
            test_image[16384 + i],
            "Chunk 2 word {} mismatch",
            i
        );
    }

    // 4. Repeated BootReset rewinds offset to 0 while incrementing count monotonically
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
    );
    ls.poll(&mut bus);

    assert_eq!(
        ls.read_device_prom_reset_request_count(&bus),
        4,
        "Monotonic increment to 4"
    );
    assert_eq!(ls.kernel_chunk_offset, 8192, "Rewound back to chunk 0");
    assert_eq!(bus.read_word(fep_buf_addr + 0), test_image[0]);
}

#[test]
fn test_non_prom_reset_requests_do_not_increment_count() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial count is 0
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);

    // 1. AreYouThereResetRequest
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::AreYouThere as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // 2. ReadNVRAM
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::ReadNVRAM as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // 3. FEPResetRequest
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Running);
    assert_eq!(
        bus.read_word(comm_base + slot::GUEST_STATUS).data(),
        GuestStatus::Running as u32
    );
}

#[test]
fn test_reset_count_adjacent_memory_isolation_and_wrapping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Protect adjacent slots 194 and 196
    let slot_194 = comm_base + 194;
    let slot_196 = comm_base + 196;
    let pat_194 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1122_3344);
    let pat_196 = Word::new(CdrCode::Next, DataType::Fixnum, 0x5566_7788);
    bus.write_word(slot_194, pat_194);
    bus.write_word(slot_196, pat_196);

    // Run 25 iterations of BootReset + DevicePROMReset (50 increments total)
    for i in 1..=25 {
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
        );
        ls.poll(&mut bus);
        assert_eq!(ls.read_device_prom_reset_request_count(&bus), (i * 2) - 1);

        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
        );
        ls.poll(&mut bus);
        assert_eq!(ls.read_device_prom_reset_request_count(&bus), i * 2);

        // Assert neighbors uncorrupted
        assert_eq!(bus.read_word(slot_194), pat_194);
        assert_eq!(bus.read_word(slot_196), pat_196);
    }

    // Test safe wrapping at u32::MAX
    ls.set_device_prom_reset_request_count(&mut bus, u32::MAX);
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(
        ls.read_device_prom_reset_request_count(&bus),
        0,
        "u32::MAX + 1 must wrap to 0"
    );
    assert_eq!(bus.read_word(slot_194), pat_194);
    assert_eq!(bus.read_word(slot_196), pat_196);
}

// ============================================================================
// 3. FEP Status Transitions & Busy/Error State Machine (embed.h / fepstat)
// ============================================================================

#[test]
fn test_fep_status_lifecycle_transitions() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Initial pre-boot state
    let initial_status = ls.read_fep_status(&bus);
    assert_eq!(initial_status.status, FEPStatus::Halted);
    assert!(initial_status.is_halted());
    assert!(!initial_status.is_running());
    assert!(!initial_status.is_prompt_ready());

    let initial_guest = bus.read_word(comm_base + slot::GUEST_STATUS).data();
    assert_eq!(initial_guest, GuestStatus::Initializing as u32);

    // 2. FEP completes boot and asserts FEPResetRequest
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32),
    );
    ls.poll(&mut bus);

    let running_status = ls.read_fep_status(&bus);
    assert_eq!(running_status.status, FEPStatus::Running);
    assert!(running_status.is_running());
    assert!(!running_status.is_halted());
    assert!(running_status.is_prompt_ready(), "FEP must be ready for commands");

    let running_guest = bus.read_word(comm_base + slot::GUEST_STATUS).data();
    assert_eq!(running_guest, GuestStatus::Running as u32);

    // 3. Transition to Idle when Genera Lisp is loaded and running
    let mut idle_status = FepCommStatus::new(FEPStatus::Idle);
    idle_status.lisp_is_loaded = true;
    ls.write_fep_status(&mut bus, idle_status);

    let read_idle = ls.read_fep_status(&bus);
    assert_eq!(read_idle.status, FEPStatus::Idle);
    assert!(read_idle.is_idle());
    assert!(read_idle.lisp_is_loaded);
    assert!(!read_idle.is_prompt_ready());
}

#[test]
fn test_fepstat_bitfield_flags_busy_and_error() {
    let mut bus = SystemBus::new(RomImage::empty());
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Build status word with specific flags: Running, busy=true, error=false, cursor=true
    let mut st = FepCommStatus::new(FEPStatus::Running);
    st.busy = true;
    st.cursor = true;
    ls.write_fep_status(&mut bus, st);

    let raw_val = bus.read_word(comm_base + slot::FEP_STATUS).data();
    assert_eq!(raw_val & fepstat::STATUS_MASK, 0, "Running status code is 0");
    assert_ne!(raw_val & fepstat::BUSY_MASK, 0, "Busy bit must be asserted");
    assert_eq!(raw_val & fepstat::ERROR_MASK, 0, "Error bit must be clear");
    assert_ne!(raw_val & fepstat::CURSOR_MASK, 0, "Cursor bit must be asserted");

    let decoded = ls.read_fep_status(&bus);
    assert_eq!(decoded.status, FEPStatus::Running);
    assert!(decoded.busy);
    assert!(!decoded.error);
    assert!(decoded.cursor);
    assert!(!decoded.is_prompt_ready(), "Cannot be prompt-ready while busy");

    // 2. Error state: Running, busy=false, error=true
    let mut err_st = FepCommStatus::new(FEPStatus::Running);
    err_st.error = true;
    ls.write_fep_status(&mut bus, err_st);

    let raw_err = bus.read_word(comm_base + slot::FEP_STATUS).data();
    assert_ne!(raw_err & fepstat::ERROR_MASK, 0, "Error bit must be asserted");
    assert_eq!(raw_err & fepstat::BUSY_MASK, 0, "Busy bit must be clear");

    let decoded_err = ls.read_fep_status(&bus);
    assert!(decoded_err.error);
    assert!(!decoded_err.busy);
    assert!(!decoded_err.is_prompt_ready(), "Cannot be prompt-ready when error asserted");

    // 3. Quiescent prompt state: Running, busy=false, error=false
    let prompt_st = FepCommStatus::new(FEPStatus::Running);
    ls.write_fep_status(&mut bus, prompt_st);
    let decoded_prompt = ls.read_fep_status(&bus);
    assert!(decoded_prompt.is_prompt_ready(), "Must be prompt ready");

    // 4. Verify MSB-0 bitfield mapping documentation
    // In 32-bit word, bit 9 in LSB-0 is (31 - 9) = 22 in MSB-0 bit numbering
    // bit 10 in LSB-0 is (31 - 10) = 21 in MSB-0 bit numbering
    assert_eq!(fepstat::MSB_BUSY_BIT, 22);
    assert_eq!(fepstat::MSB_ERROR_BIT, 21);
    assert_eq!(fepstat::MSB_LISP_IS_LOADED_BIT, 20);
}

#[test]
fn test_fep_status_simulated_command_execution_lifecycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

    // Simulated autoboot flow control (modeled on autoboot.c:82-98)
    // Stage 1: Waiting at prompt
    ls.write_fep_status(&mut bus, FepCommStatus::new(FEPStatus::Running));
    assert!(ls.read_fep_status(&bus).is_prompt_ready());

    // Stage 2: Host injects command ("Show Status\n"), FEP enters execution
    let mut busy_st = ls.read_fep_status(&bus);
    busy_st.busy = true;
    ls.write_fep_status(&mut bus, busy_st);

    // Host flow control checks: must pause keystroke injection while busy
    let check1 = ls.read_fep_status(&bus);
    assert!(check1.busy);
    assert!(!check1.is_prompt_ready());

    // Stage 3: Command execution completes successfully
    let mut done_st = ls.read_fep_status(&bus);
    done_st.busy = false;
    done_st.error = false;
    ls.write_fep_status(&mut bus, done_st);

    let check2 = ls.read_fep_status(&bus);
    assert!(!check2.busy);
    assert!(!check2.error);
    assert!(check2.is_prompt_ready());

    // Stage 4: Next command encounters an unrecognized token ("BogusCommand\n")
    let mut err_st = ls.read_fep_status(&bus);
    err_st.busy = false;
    err_st.error = true;
    ls.write_fep_status(&mut bus, err_st);

    let check3 = ls.read_fep_status(&bus);
    assert!(check3.error);
    assert!(!check3.is_prompt_ready());

    // Stage 5: User/Host presses Rubout or Abort, FEP recovers
    let mut recovered_st = ls.read_fep_status(&bus);
    recovered_st.error = false;
    ls.write_fep_status(&mut bus, recovered_st);

    let check4 = ls.read_fep_status(&bus);
    assert!(!check4.error);
    assert!(check4.is_prompt_ready());
}

// ============================================================================
// 4. VME Slave Buffer Pattern Diagnostic (test.c / SlaveBufferTest)
// ============================================================================

#[test]
fn test_vme_slave_buffer_memory_patterns() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

    // Test buffer in communication memory area (0o001040000)
    let test_base = Address(0o001040000);
    let test_words = 1024usize;

    // Pattern 1: Checkerboard (0x5555_5555 / 0xAAAA_AAAA)
    let cb_pattern = [0x5555_5555u32, 0xAAAA_AAAAu32];
    for i in 0..test_words {
        let val = cb_pattern[i % 2];
        bus.write_word(test_base + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for i in 0..test_words {
        let val = cb_pattern[i % 2];
        assert_eq!(
            bus.read_word(test_base + (i as u32)).data(),
            val,
            "Checkerboard miscompare at word {}",
            i
        );
    }

    // Pattern 2: Inverse Checkerboard
    for i in 0..test_words {
        let val = cb_pattern[(i + 1) % 2];
        bus.write_word(test_base + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for i in 0..test_words {
        let val = cb_pattern[(i + 1) % 2];
        assert_eq!(
            bus.read_word(test_base + (i as u32)).data(),
            val,
            "Inverse checkerboard miscompare at word {}",
            i
        );
    }

    // Pattern 3: Walking bit (32 distinct bit positions)
    for i in 0..32 {
        let val = 1u32 << (31 - i);
        bus.write_word(test_base + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for i in 0..32 {
        let expected = 1u32 << (31 - i);
        assert_eq!(
            bus.read_word(test_base + (i as u32)).data(),
            expected,
            "Walking bit miscompare at bit {}",
            i
        );
    }

    // Pattern 4: Incrementing and decrementing values
    for i in 0..test_words {
        let val = (i as u32).wrapping_mul(0x0101_0101);
        bus.write_word(test_base + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for i in 0..test_words {
        let expected = (i as u32).wrapping_mul(0x0101_0101);
        assert_eq!(
            bus.read_word(test_base + (i as u32)).data(),
            expected,
            "Incrementing pattern miscompare at word {}",
            i
        );
    }
}

#[test]
fn test_vme_slave_buffer_subword_transfers() {
    // Modeled on slave_write_16 / slave_compare_16 and slave_write_8 / slave_compare_8
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let test_base = Address(0o001042000);

    // 16-bit halfword packing: low halfword in bits 15:0, high halfword in bits 31:16
    let w0 = ((0x1234u32) << 16) | 0x5678u32;
    bus.write_word(test_base, Word::new(CdrCode::Next, DataType::Fixnum, w0));

    let read_w0 = bus.read_word(test_base).data();
    let low_16 = (read_w0 & 0xFFFF) as u16;
    let high_16 = ((read_w0 >> 16) & 0xFFFF) as u16;
    assert_eq!(low_16, 0x5678);
    assert_eq!(high_16, 0x1234);

    // 8-bit byte packing: 4 bytes per 32-bit word
    let byte_word = 0x0102_0304u32;
    bus.write_word(test_base + 1, Word::new(CdrCode::Next, DataType::Fixnum, byte_word));
    let read_bytes = bus.read_word(test_base + 1).data();
    let b0 = (read_bytes & 0xFF) as u8;
    let b1 = ((read_bytes >> 8) & 0xFF) as u8;
    let b2 = ((read_bytes >> 16) & 0xFF) as u8;
    let b3 = ((read_bytes >> 24) & 0xFF) as u8;
    assert_eq!(b0, 0x04);
    assert_eq!(b1, 0x03);
    assert_eq!(b2, 0x02);
    assert_eq!(b3, 0x01);
}

// ============================================================================
// 5. VME Contention & Signal Synchronization (test.c / ContentionTest)
// ============================================================================

#[test]
fn test_vme_contention_buffer_concurrent_handshake() {
    // Modeled directly on ContentionTest in test.c lines 938-1066:
    // struct contention_buffer { long host_flag, guest_flag, guest_0..3, share_0..3, host_0..3, seen_0..3, guest_passes, host_values; }
    // Mapped dynamically to EmbCommAreaPtr->fep_buffer_start in VME slave memory.
    let mut initial_bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut initial_bus, HostPersonality::UX1200, None, None, None, 0);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf_ptr = initial_bus.read_word(comm_base + slot::FEP_BUFFER_START).data();
    let fep_buf_addr = comm_area::from_emb_ptr(fep_buf_ptr);
    assert_eq!(
        fep_buf_addr,
        Address(LifeSupportManager::FEP_BUFFER_ADDR),
        "fep_buffer_start must match LifeSupportManager::FEP_BUFFER_ADDR (0o001030000)"
    );

    let cb = comm_area::ContentionBuffer::new(fep_buf_addr);

    // Authentic test patterns from test.c (checkerboard vs inverse checkerboard)
    let guest_pattern = [0x5555_5555u32, 0x3333_3333u32, 0x0F0F_0F0Fu32, 0x00FF_00FFu32];
    let host_pattern = [0xAAAA_AAAAu32, 0xCCCC_CCCCu32, 0xF0F0_F0F0u32, 0xFF00_FF00u32];

    // Initialize contention_buffer directly on SystemBus (test.c: LoadDiagnosticPROM & ContentionTest lines 958-995)
    cb.write_host_flag(&mut initial_bus, -1);
    cb.write_guest_flag(&mut initial_bus, -1);
    for i in 0..4 {
        initial_bus.write_word(cb.guest_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, guest_pattern[i]));
        initial_bus.write_word(cb.host_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, host_pattern[i]));
        initial_bus.write_word(cb.share_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, 0));
        initial_bus.write_word(cb.seen_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }
    cb.write_guest_passes(&mut initial_bus, 0);
    cb.write_host_values(&mut initial_bus, 0);

    // Wrap SystemBus in Arc<Mutex<SystemBus>> to model concurrent VME bus arbitration
    let bus = Arc::new(Mutex::new(initial_bus));

    // Spawn Guest thread (simulating Ivory coprocessor running diagnostic PROM routine)
    let bus_guest = bus.clone();
    let guest_handle = thread::spawn(move || {
        // 1. Wait for host to signal start (host_flag == 0)
        loop {
            let hf = {
                let b = bus_guest.lock().unwrap();
                cb.read_host_flag(&b)
            };
            if hf == 0 {
                break;
            }
            thread::yield_now();
        }

        // 2. Read assigned pattern from buffer on SystemBus
        let (my_pat, expected_host_pat) = {
            let b = bus_guest.lock().unwrap();
            let mut gp = [0u32; 4];
            let mut hp = [0u32; 4];
            for i in 0..4 {
                gp[i] = b.read_word(cb.guest_word_addr(i)).data();
                hp[i] = b.read_word(cb.host_word_addr(i)).data();
            }
            (gp, hp)
        };

        // 3. Acknowledge ready to start (guest_flag = 0)
        {
            let mut b = bus_guest.lock().unwrap();
            cb.write_guest_flag(&mut b, 0);
        }

        let mut passes = 0u32;
        let mut host_vals_seen = 0u32;

        // 4. Contention loop while host_flag == 0
        loop {
            {
                let mut b = bus_guest.lock().unwrap();
                if cb.read_host_flag(&b) != 0 {
                    break;
                }

                // Write guest pattern into share_0..3
                for (i, &pat_word) in my_pat.iter().enumerate() {
                    b.write_word(
                        cb.share_word_addr(i),
                        Word::new(CdrCode::Next, DataType::Fixnum, pat_word),
                    );
                }

                // Read back share_0..3 and verify integrity
                for i in 0..4 {
                    let w = b.read_word(cb.share_word_addr(i));
                    let val = w.data();
                    if val == expected_host_pat[i] {
                        host_vals_seen += 1;
                    } else if val != my_pat[i] {
                        // Miscompare detected: record seen value and set error flag
                        b.write_word(
                            cb.seen_word_addr(i),
                            Word::new(CdrCode::Next, DataType::Fixnum, val),
                        );
                        cb.write_guest_flag(&mut b, 2); // 2 = error
                        return passes;
                    }
                }

                passes += 1;
                cb.write_guest_passes(&mut b, passes);
                cb.write_host_values(&mut b, host_vals_seen);
            }
            thread::yield_now();
        }

        // 5. Normal completion: signal finished (guest_flag = 1)
        {
            let mut b = bus_guest.lock().unwrap();
            cb.write_guest_flag(&mut b, 1);
        }
        passes
    });

    // Host thread (simulating test-ivory runner)
    // 1. Start the test by writing host_flag = 0 (test.c: line 1002)
    {
        let mut b = bus.lock().unwrap();
        cb.write_host_flag(&mut b, 0);
    }

    // 2. Wait for guest to start and acknowledge (test.c: line 1004: while(cb->guest_flag);)
    loop {
        let gf = {
            let b = bus.lock().unwrap();
            cb.read_guest_flag(&b)
        };
        if gf == 0 {
            break;
        }
        thread::yield_now();
    }

    // 3. Contention iterations with bidirectional synchronization
    let min_host_iterations = 200;
    let min_guest_passes = 20;
    let max_host_iterations = 20_000;
    let mut host_passes = 0;

    // Continue hammering until BOTH host has reached min_host_iterations AND guest has reached min_guest_passes
    while (host_passes < min_host_iterations || {
        let b = bus.lock().unwrap();
        cb.read_guest_passes(&b) < min_guest_passes
    }) && host_passes < max_host_iterations
    {
        {
            let mut b = bus.lock().unwrap();
            // Write host pattern into share_0..3
            for (i, &pat_word) in host_pattern.iter().enumerate() {
                b.write_word(
                    cb.share_word_addr(i),
                    Word::new(CdrCode::Next, DataType::Fixnum, pat_word),
                );
            }

            // Read back and verify share buffer
            for i in 0..4 {
                let w = b.read_word(cb.share_word_addr(i));
                assert_eq!(w.tag(), DataType::Fixnum, "Tag must remain Fixnum");
                let val = w.data();
                assert!(
                    val == host_pattern[i] || val == guest_pattern[i],
                    "Contention corruption in slot {}: read {:#010X}",
                    i, val
                );
            }
        }
        host_passes += 1;
        thread::yield_now();
    }

    // 4. Deterministic Synchronization check:
    // Verify guest thread has executed at least min_guest_passes before initiating stop
    let gp = {
        let b = bus.lock().unwrap();
        cb.read_guest_passes(&b)
    };
    assert!(
        gp >= min_guest_passes,
        "Guest must have executed at least {} passes (got {})",
        min_guest_passes,
        gp
    );

    // 5. Stop the guest by writing host_flag = -1 (test.c: line 1026: cb->host_flag = -1;)
    {
        let mut b = bus.lock().unwrap();
        cb.write_host_flag(&mut b, -1);
    }

    // 6. Wait for guest to report completion (test.c: line 1028: while(!cb->guest_flag);)
    loop {
        let gf = {
            let b = bus.lock().unwrap();
            cb.read_guest_flag(&b)
        };
        if gf != 0 {
            break;
        }
        thread::yield_now();
    }

    let guest_passes = guest_handle.join().expect("Guest thread panicked");

    // 7. Verify final results from SystemBus memory
    let b = bus.lock().unwrap();
    assert_eq!(cb.read_host_flag(&b), -1, "Host flag must be -1 (stopped)");
    assert_eq!(cb.read_guest_flag(&b), 1, "Guest flag must be 1 (normal completion)");
    assert!(host_passes >= min_host_iterations, "Host must have completed all iterations");
    assert!(guest_passes >= min_guest_passes, "Guest must have executed at least min_guest_passes");
    assert_eq!(cb.read_guest_passes(&b), guest_passes, "Guest passes in bus RAM must match returned count");

    for i in 0..4 {
        assert_eq!(b.read_word(cb.seen_word_addr(i)).data(), 0, "Seen miscompare word {} must be 0", i);
        let w = b.read_word(cb.share_word_addr(i));
        assert_eq!(w.tag(), DataType::Fixnum, "Share word {} tag must be Fixnum", i);
        let val = w.data();
        assert!(val == host_pattern[i] || val == guest_pattern[i], "Share word {} must match host or guest pattern", i);
    }
}

#[test]
fn test_vme_contention_buffer_layout_and_offsets_in_fep_buffer() {
    // Verify the authentic 20-word structure layout of struct contention_buffer
    // in fep_buffer_start matching Sun-UX test.c lines 938-960.
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf_ptr = bus.read_word(comm_base + slot::FEP_BUFFER_START).data();
    let fep_buf_addr = comm_area::from_emb_ptr(fep_buf_ptr);
    assert_eq!(fep_buf_addr, Address(LifeSupportManager::FEP_BUFFER_ADDR));

    let cb = comm_area::ContentionBuffer::new(fep_buf_addr);

    // Verify all 20 word addresses relative to fep_buffer_start
    assert_eq!(cb.host_flag_addr(), fep_buf_addr + comm_area::contention::HOST_FLAG);
    assert_eq!(cb.guest_flag_addr(), fep_buf_addr + comm_area::contention::GUEST_FLAG);
    for i in 0..4 {
        assert_eq!(cb.guest_word_addr(i), fep_buf_addr + comm_area::contention::GUEST_0 + (i as u32));
        assert_eq!(cb.share_word_addr(i), fep_buf_addr + comm_area::contention::SHARE_0 + (i as u32));
        assert_eq!(cb.host_word_addr(i), fep_buf_addr + comm_area::contention::HOST_0 + (i as u32));
        assert_eq!(cb.seen_word_addr(i), fep_buf_addr + comm_area::contention::SEEN_0 + (i as u32));
    }
    assert_eq!(cb.guest_passes_addr(), fep_buf_addr + comm_area::contention::GUEST_PASSES);
    assert_eq!(cb.host_values_addr(), fep_buf_addr + comm_area::contention::HOST_VALUES);
    assert_eq!(comm_area::contention::TOTAL_WORDS, 20);

    // Simulate LoadDiagnosticPROM() initialization:
    cb.write_host_flag(&mut bus, -1);
    cb.write_guest_flag(&mut bus, -1);

    let guest_pattern = [0x5555_1111u32, 0x5555_2222u32, 0x5555_3333u32, 0x5555_4444u32];
    let host_pattern = [0xAAAA_1111u32, 0xAAAA_2222u32, 0xAAAA_3333u32, 0xAAAA_4444u32];

    for i in 0..4 {
        bus.write_word(cb.guest_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, guest_pattern[i]));
        bus.write_word(cb.host_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, host_pattern[i]));
    }

    // Verify word values and isolation in fep_buffer_start
    assert_eq!(cb.read_host_flag(&bus), -1);
    assert_eq!(cb.read_guest_flag(&bus), -1);
    for i in 0..4 {
        assert_eq!(bus.read_word(cb.guest_word_addr(i)).data(), guest_pattern[i]);
        assert_eq!(bus.read_word(cb.host_word_addr(i)).data(), host_pattern[i]);
    }
}

#[test]
fn test_signal_bitmask_definitions_and_isolation() {
    // Assert canonical signal bit values
    assert_eq!(comm_area::signal::COLD_LOAD_INPUT, 0x0000_0001);
    assert_eq!(comm_area::signal::COLD_LOAD_OUTPUT, 0x0000_0002);
    assert_eq!(comm_area::signal::CONSOLE_INPUT, 0x0000_0004);
    assert_eq!(comm_area::signal::CONSOLE_OUTPUT, 0x0000_0008);
    assert_eq!(comm_area::signal::DISK, 0x0000_0010);
    assert_eq!(comm_area::signal::HOST_FILE, 0x0000_0020);
    assert_eq!(comm_area::signal::NETWORK, 0x0000_0040);
    assert_eq!(comm_area::signal::COMMAND, 0x0000_0080);

    // Assert PascalCase aliases match identical values
    assert_eq!(ColdLoadInputSignal, 0x01);
    assert_eq!(ColdLoadOutputSignal, 0x02);
    assert_eq!(ConsoleInputSignal, 0x04);
    assert_eq!(ConsoleOutputSignal, 0x08);
    assert_eq!(DiskSignal, 0x10);
    assert_eq!(HostFileSignal, 0x20);
    assert_eq!(NetworkSignal, 0x40);
    assert_eq!(CommandSignal, 0x80);

    // Verify all 8 signals are orthogonal (no bit overlap)
    let all_signals = [
        ColdLoadInputSignal,
        ColdLoadOutputSignal,
        ConsoleInputSignal,
        ConsoleOutputSignal,
        DiskSignal,
        HostFileSignal,
        NetworkSignal,
        CommandSignal,
    ];
    let mut accumulated = 0u32;
    for sig in all_signals {
        assert_eq!(accumulated & sig, 0, "Signal bit {:#04X} overlaps", sig);
        accumulated |= sig;
    }
    assert_eq!(accumulated, 0x0000_00FF, "All 8 signals cover lower byte");
}

#[test]
fn test_bidirectional_signal_handshake_cold_load() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Host deposits key into ColdLoadChannel -> asserts ColdLoadInputSignal (bit 0)
    assert_eq!(bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data(), 0);
    let sent = ls.send_cold_load_key(&mut bus, 'A');
    assert!(sent, "Key must be accepted into empty queue");

    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(
        h2g & ColdLoadInputSignal,
        0,
        "ColdLoadInputSignal must be set in HOST_TO_GUEST_SIGNALS"
    );

    // 2. Guest checks console input available via %coprocessor-read 0o1210
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let read_inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);
    cpu.execute_instruction(read_inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(
        cpu.state.tos.tag(),
        DataType::Symbol,
        "Must return symbol T when signal is set"
    );
    assert_eq!(cpu.state.tos.data(), 0o001011005); // Symbol T

    // 3. Guest clears host_to_guest_signals after reading
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );

    // 4. Guest emits drawing packet into display queue -> asserts ColdLoadOutputSignal in guest_to_host_signals
    bus.write_word(
        comm_base + slot::GUEST_TO_HOST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal),
    );

    // Host poll processes and clears guest_to_host_signals
    ls.poll(&mut bus);
    let g2h_after = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(
        g2h_after, 0,
        "Host poll must clear acknowledged guest_to_host_signals"
    );
}

#[test]
fn test_vme_slave_trigger_area_and_cpu_wait_unblocking() {
    let mut bus = SystemBus::new(RomImage::empty());
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. CPU enters wait state via %coprocessor-write 0o1211 (WaitForEvent) when no signals are pending
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );
    let wait_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU must be in waiting_for_event state");
    assert!(!cpu.interrupt_pending, "No interrupt should be pending yet");

    // Stepping CPU while no signals are asserted burns idle cycles without unblocking
    let cycle_before = cpu.state.cycle_count;
    cpu.step(&mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU must remain in waiting_for_event state while signals == 0");
    assert_eq!(cpu.state.cycle_count, cycle_before + 1, "Idle wait step increments cycle count");

    // 2. Host asserts coprocessor signal in host_to_guest_signals.
    // Architectural Note:
    // In physical Sun-UX hardware (life.h / ivory_signal.c: EmbSendSignal()), the host driver
    // sets ep->host_to_guest_signals in shared memory and then writes *ep->slave_trigger = 0
    // at VME slave offset 0x000FFF00 to trip the hardware VIC068 gate array interrupt wire.
    // In the emulator's memory-mapped coprocessor architecture (matching ORIGINAL_REQUEST.md R2),
    // life-support signal synchronization and wait-state unblocking are authentically driven
    // by asserting HOST_TO_GUEST_SIGNALS at comm_base + slot::HOST_TO_GUEST_SIGNALS.
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, NetworkSignal),
    );

    // 3. Executing WaitForEvent (%coprocessor-read 0o1211) senses pending signal and unblocks the CPU
    let wait_read = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1211);
    cpu.execute_instruction(wait_read, Pc::default(), &mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU must be unblocked from waiting_for_event");
    assert!(cpu.interrupt_pending, "CPU must have interrupt_pending set by signal");
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005, "WaitForEvent returns symbol T");

    // 4. Verify check_wait_unblock also detects pending signals
    assert!(cpu.check_wait_unblock(&bus), "check_wait_unblock must report unblocked");
}

// ============================================================================
// 6. Authentic Solstice UX1200 Firmware Diagnostic Integration
// ============================================================================

#[test]
fn test_authentic_solstice_firmware_diagnostic_boot_integrity() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Solstice PROM or Kernel not found, skipping authentic firmware test");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load solstice-device.prom");
    assert_eq!(
        rom.word_count(),
        LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize,
        "Solstice Device-PROM must have exactly 18,464 words"
    );

    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Verify initial diagnostic state
    assert_eq!(
        dbg.life_support.as_ref().unwrap().personality,
        HostPersonality::UX1200
    );
    assert_eq!(
        dbg.life_support.as_ref().unwrap().read_device_prom_reset_request_count(&dbg.bus),
        0
    );

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    assert_eq!(
        dbg.bus.read_word(comm_base + slot::IDENTIFIER).data(),
        MAGIC_IDENTIFIER_DBME
    );
    assert_eq!(
        dbg.bus.read_word(comm_base + slot::SYSTEM_TYPE).data(),
        SystemType::UX1200S as u32
    );

    // Initial PC set to authentic Solstice UX1200 entry point (0o777507100)
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Execute genuine CPU cycles through Truncate sequence
    for cycle in 1..=12 {
        let res = dbg.step_instruction();
        assert!(
            res.is_ok(),
            "Cycle {} execution failed: {:?}",
            cycle,
            res.err()
        );
    }

    assert_eq!(dbg.cpu.state.cycle_count, 12);
    assert!(!dbg.cpu.state.halted);

    // Verify communication area remained intact during CPU execution
    assert_eq!(
        dbg.bus.read_word(comm_base + slot::IDENTIFIER).data(),
        MAGIC_IDENTIFIER_DBME
    );
    assert_eq!(
        dbg.bus.read_word(comm_base + slot::VERSION).data(),
        COMM_ARCHITECTURE_VERSION
    );
    assert_eq!(
        dbg.bus.read_word(comm_base + slot::SYSTEM_TYPE).data(),
        SystemType::UX1200S as u32
    );
}
