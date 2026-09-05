//! Challenger 2 Empirical Stress Test Suite for Milestone 2.
//!
//! Evaluates:
//! 1. Bus address mapping boundaries across 0o777400000 through 0o777601232.
//! 2. Life-support handshake robustness, reset request variants, and edge hangs.
//! 3. Channel header layout alignment, 32-bit big-endian structures, and cross-channel corruption risks.
//! 4. Queue underflow/overflow panic boundaries and integer overflow risks in pointer conversion.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::life_support::comm_area::{
    from_emb_ptr, slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
    EMB_COMM_AREA_ADDRESS, NULL_EMB_PTR,
};
use xl1200_emu::life_support::{
    cold_load::EMB_COLD_LOAD_CHANNEL_TYPE,
    queue::EmbQueue,
    HostPersonality, LifeSupportManager,
};
use xl1200_emu::macivory::{
    ColdLoadOffset, MacIvoryLifeSupport,
    BOOT_ROM_BASE, COLD_LOAD_CHANNEL_ADDRESS, DEVICE_PROM_WORDS, IFEP_KERNEL_WORDS,
    KERNEL_RAM_BASE, KERNEL_RAM_END, SYSTEM_TYPE_MACIVORY3,
};

// =========================================================================
// Category 1: Bus Address Mapping Boundary Stress Tests
// =========================================================================

#[test]
fn test_c2_bus_boundary_boot_rom_start_and_brc() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // Verify BootROM communications area at 0o777400000
    let brc_base = Address(BOOT_ROM_BASE);
    assert_eq!(brc_base.as_u32(), 0o777400000);

    // Slot 0: Pointer to EmbCommArea (0o001011000)
    let ca_ptr = bus.read_word(brc_base + 0);
    assert_eq!(ca_ptr.data(), EMB_COMM_AREA_ADDRESS);

    // Slot 1: System type MacIvory3 (0o1014)
    let sys_type = bus.read_word(brc_base + 1);
    assert_eq!(sys_type.data(), SYSTEM_TYPE_MACIVORY3);

    // Words directly below BOOT_ROM_START (0o777377777) belong to RAM
    let below_rom = Address(BOOT_ROM_BASE - 1);
    assert!(!below_rom.is_boot_rom());
    let ram_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
    bus.write_word(below_rom, ram_word);
    assert_eq!(bus.read_word(below_rom), ram_word);
}

#[test]
fn test_c2_bus_boundary_device_prom_seam_and_ifep_kernel() {
    let mut bus = SystemBus::new(RomImage::empty());
    let ls = MacIvoryLifeSupport::new(None);
    ls.initialize_memory(&mut bus);

    // Device-PROM size: 17,120 words (0o41340)
    assert_eq!(DEVICE_PROM_WORDS, 17120);
    assert_eq!(DEVICE_PROM_WORDS, 0o41340);

    // Last word of Device-PROM: 0o777400000 + 0o41340 - 1 = 0o777441337
    let last_prom_word_addr = Address(BOOT_ROM_BASE + DEVICE_PROM_WORDS - 1);
    assert_eq!(last_prom_word_addr.as_u32(), 0o777441337);

    // First word of IFEP-Kernel in RAM: 0o777441340
    let first_kernel_word_addr = Address(KERNEL_RAM_BASE);
    assert_eq!(first_kernel_word_addr.as_u32(), 0o777441340);
    assert_eq!(first_kernel_word_addr.as_u32(), last_prom_word_addr.as_u32() + 1);

    // Verify seam read/write across the boundary
    let w_prom_last = Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_BBBB);
    let w_kernel_first = Word::new(CdrCode::Next, DataType::Fixnum, 0xCCCC_DDDD);

    bus.write_word(last_prom_word_addr, w_prom_last);
    bus.write_word(first_kernel_word_addr, w_kernel_first);

    assert_eq!(bus.read_word(last_prom_word_addr), w_prom_last);
    assert_eq!(bus.read_word(first_kernel_word_addr), w_kernel_first);
}

#[test]
fn test_c2_bus_boundary_boot_rom_end_and_extended_ram() {
    let mut bus = SystemBus::new(RomImage::empty());

    // Address::BOOT_ROM_END is 0o777577777 (65,536 words from BOOT_ROM_START)
    let rom_end = Address::BOOT_ROM_END;
    assert_eq!(rom_end.as_u32(), 0o777577777);
    assert!(rom_end.is_boot_rom());

    // 0o777600000 is the first word PAST boot ROM space
    let past_rom = Address(rom_end.as_u32() + 1);
    assert_eq!(past_rom.as_u32(), 0o777600000);
    assert!(!past_rom.is_boot_rom());

    // Test 1: When allow_rom_writes == false (default standalone XL1200)
    bus.allow_rom_writes = false;
    let test_w1 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1111);
    let test_w2 = Word::new(CdrCode::Next, DataType::Fixnum, 0x2222);

    bus.write_word(rom_end, test_w1); // blocked by ROM protection
    bus.write_word(past_rom, test_w2); // outside ROM -> succeeds in RAM

    assert_ne!(bus.read_word(rom_end), test_w1, "Write to read-only ROM_END must be rejected when allow_rom_writes is false");
    assert_eq!(bus.read_word(past_rom), test_w2, "Write past ROM_END goes to RAM and must succeed");

    // Test 2: When allow_rom_writes == true (MacIvory life-support mode)
    bus.allow_rom_writes = true;
    bus.write_word(rom_end, test_w1);
    assert_eq!(bus.read_word(rom_end), test_w1, "Write to ROM_END must succeed when allow_rom_writes is true");
}

#[test]
fn test_c2_bus_boundary_kernel_end_and_address_777601232() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // IFEP_KERNEL_WORDS = 49,019 words
    assert_eq!(IFEP_KERNEL_WORDS, 49019);
    // KERNEL_RAM_BASE (0o777441340) + 49019 - 1 = 0o777601132
    assert_eq!(KERNEL_RAM_END, 0o777601132);

    // Notice that KERNEL_RAM_END (0o777601132) extends PAST BOOT_ROM_END (0o777577777)!
    assert!(KERNEL_RAM_END > Address::BOOT_ROM_END.as_u32());
    let words_past_rom = KERNEL_RAM_END - Address::BOOT_ROM_END.as_u32();
    assert_eq!(words_past_rom, 603, "IFEP-Kernel extends 603 words past physical boot ROM into RAM");

    // Address 0o777601232 is 64 words past KERNEL_RAM_END
    let extended_addr = Address(0o777601232);
    assert_eq!(extended_addr.as_u32() - KERNEL_RAM_END, 0o100);

    // Stress write a contiguous sequence across this entire range
    for offset in 0..128 {
        let addr = Address(KERNEL_RAM_END - 64 + offset);
        let word = Word::new(CdrCode::Next, DataType::Fixnum, 0xE000_0000 + offset);
        bus.write_word(addr, word);
    }

    for offset in 0..128 {
        let addr = Address(KERNEL_RAM_END - 64 + offset);
        let expected = Word::new(CdrCode::Next, DataType::Fixnum, 0xE000_0000 + offset);
        assert_eq!(bus.read_word(addr), expected, "Mismatch at address {}", addr);
    }
}

// =========================================================================
// Category 2: Life-Support Handshake Robustness
// =========================================================================

#[test]
fn test_c2_handshake_fep_reset_full_cycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state before reset:
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), ResetRequest::NoReset as u32);
    let init_fep_st = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(init_fep_st.status, FEPStatus::Halted);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Initializing as u32);

    // Guest sets FEPReset (-1)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

    // Poll life support
    ls.poll(&mut bus);

    // Handshake contract:
    // 1. Host clears RESET_REQUEST to NoReset (0)
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), ResetRequest::NoReset as u32);
    // 2. Host sets FEP_STATUS to Running (0)
    let running_fep_st = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(running_fep_st.status, FEPStatus::Running);
    // 3. Host sets GUEST_STATUS to Running (5)
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32);
}

#[test]
fn test_c2_handshake_are_you_there_and_read_nvram() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // AreYouThere (-4)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::AreYouThere as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "AreYouThere must be acknowledged by clearing to 0");

    // ReadNVRAM (-6)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::ReadNVRAM as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "ReadNVRAM must be acknowledged by clearing to 0");
}

#[test]
fn test_c2_handshake_unhandled_reset_variants_risk() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Test WriteNVRAM (-5)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::WriteNVRAM as u32));
    ls.poll(&mut bus);
    let val_after_write_nvram = bus.read_word(comm_base + slot::RESET_REQUEST).signed_data();
    // Observation: WriteNVRAM is currently unhandled and remains uncleared in memory
    assert_eq!(val_after_write_nvram, ResetRequest::WriteNVRAM as i32);

    // Test LispReset (1)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::LispReset as u32));
    ls.poll(&mut bus);
    let val_after_lisp_reset = bus.read_word(comm_base + slot::RESET_REQUEST).signed_data();
    assert_eq!(val_after_lisp_reset, ResetRequest::LispReset as i32);
}

#[test]
fn test_c2_handshake_empty_kernel_hang_risk() {
    let mut bus = SystemBus::new(RomImage::empty());
    // Initialize life support with NO kernel rom words provided
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    assert!(ls.kernel_rom_words.is_empty());

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Guest issues DevicePROMReset (-2)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
    ls.poll(&mut bus);

    let val = bus.read_word(comm_base + slot::RESET_REQUEST).signed_data();
    // When kernel_rom_words is empty, ResetRequest::DevicePROMReset is NOT acknowledged because the clear is inside `if !self.kernel_rom_words.is_empty()`
    assert_eq!(val, ResetRequest::DevicePROMReset as i32, "DevicePROMReset hangs uncleared if kernel_rom_words is empty");
}

// =========================================================================
// Category 3: Channel Header Structure & Layout Discrepancies
// =========================================================================

#[test]
fn test_c2_cold_load_channel_header_layout_comparison() {
    // 1. LifeSupportManager / cold_load.rs implementation:
    let mut bus1 = SystemBus::new(RomImage::empty());
    let _ls1 = LifeSupportManager::init(&mut bus1, HostPersonality::MacIvory, None, None, None, 0);
    let clc_addr1 = Address(LifeSupportManager::COLD_LOAD_ADDR);

    assert_eq!(bus1.read_word(clc_addr1 + 0).data(), EMB_COLD_LOAD_CHANNEL_TYPE); // 6
    assert_eq!(bus1.read_word(clc_addr1 + 1).data(), 0); // unit
    assert_ne!(bus1.read_word(clc_addr1 + 2).data(), NULL_EMB_PTR); // next link

    // In cold_load.rs (pending M3 Feature 9 update):
    // Offsets 5 and 6 store cell dimensions (80, 24)
    assert_eq!(bus1.read_word(clc_addr1 + 5).data(), 80);
    assert_eq!(bus1.read_word(clc_addr1 + 6).data(), 24);
    assert_eq!(bus1.read_word(clc_addr1 + 7).data(), 8);   // character_width
    assert_eq!(bus1.read_word(clc_addr1 + 8).data(), 16);  // line_height

    // 2. MacIvoryLifeSupport in macivory.rs:
    let mut bus2 = SystemBus::new(RomImage::empty());
    let ls2 = MacIvoryLifeSupport::new(None);
    ls2.initialize_memory(&mut bus2);
    let clc_addr2 = Address(COLD_LOAD_CHANNEL_ADDRESS);

    // CRITICAL EMPIRICAL FINDING: macivory.rs has CHANNEL_TYPE = 5 instead of 6!
    let macivory_chan_type = bus2.read_word(clc_addr2 + ColdLoadOffset::CHANNEL_TYPE).data();
    assert_eq!(macivory_chan_type, 5, "In macivory.rs, CHANNEL_TYPE is written as 5 (EmbSCSIChannelType) instead of 6 (EmbColdLoadChannelType)");

    // CRITICAL EMPIRICAL FINDING: In macivory.rs, DISPLAY_QUEUE_PTR is at offset 8 (which is line_height in embed.h)
    assert_eq!(ColdLoadOffset::DISPLAY_QUEUE_PTR, 8);
    // and KEYBOARD_QUEUE_PTR is at offset 9 (which is progress_note.numerator in embed.h)
    assert_eq!(ColdLoadOffset::KEYBOARD_QUEUE_PTR, 9);
}

#[test]
fn test_c2_macivory_reset_channels_cross_channel_corruption_risk() {
    let mut bus = SystemBus::new(RomImage::empty());
    // If memory is initialized with the canonical ColdLoad layout (where offset 8 is line_height = 16)
    let clc = Address(COLD_LOAD_CHANNEL_ADDRESS);
    bus.write_word(clc + 8, Word::new(CdrCode::Next, DataType::Fixnum, 16)); // line_height = 16
    bus.write_word(clc + 9, Word::new(CdrCode::Next, DataType::Fixnum, 0));  // progress_note = 0

    // Also set FEPReset in CommArea
    let ca = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(ca + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

    let mut ls = MacIvoryLifeSupport::new(None);
    // When MacIvoryLifeSupport::poll polls reset request:
    ls.poll(&mut bus);

    // MacIvoryLifeSupport reads disp_q_addr from clc + 8 (which is 16),
    // and writes 0 to Address(disp_q_addr + EmbQueueOffset::PUT_INDEX) = Address(16 + 2) = Address(18)!
    let corrupted_word = bus.read_word(Address(18));
    assert_eq!(corrupted_word.data(), 0, "macivory.rs poll_reset_request writes to Address(18) when reading offset 8 (line_height)");
}

// =========================================================================
// Category 4: Arithmetic Overflow & Panic Conditions
// =========================================================================

#[test]
fn test_c2_from_emb_ptr_boundary() {
    // Normal pointer
    let normal_ptr = 0x1000;
    let addr = from_emb_ptr(normal_ptr);
    assert_eq!(addr.as_u32(), EMB_COMM_AREA_ADDRESS + normal_ptr);

    // NULL pointer
    let null_addr = from_emb_ptr(NULL_EMB_PTR);
    assert_eq!(null_addr, Address(0));

    // Boundary right below NULL_EMB_PTR:
    // If ptr is very large (e.g. 0xFFFF_FFFE), EMB_COMM_AREA_ADDRESS + ptr overflows u32!
    let will_overflow = std::panic::catch_unwind(|| {
        let large_ptr = 0xFFFF_FFFE;
        from_emb_ptr(large_ptr)
    });
    if cfg!(debug_assertions) {
        assert!(will_overflow.is_err(), "from_emb_ptr must panic on u32 overflow in debug assertions mode");
    }
}

#[test]
fn test_c2_emb_queue_space_underflow_boundary() {
    let mut bus = SystemBus::new(RomImage::empty());
    let q_addr = Address(0o001050000);
    let queue = EmbQueue::init(&mut bus, q_addr, 4, 32, -1);

    // Normal empty queue: space = queue_size - 1 = 31
    assert_eq!(queue.space(&bus), 31);

    // Fill queue to 31 elements
    queue.set_put_index(&mut bus, 31);
    queue.set_take_index(&mut bus, 0);
    assert_eq!(queue.space(&bus), 0);

    // Corrupted / guest-overfilled state:
    // If guest sets put_index = 32 and take_index = 0, filled = 32.
    // space() executes `32 - 32 - 1` -> unsigned underflow panic!
    queue.set_put_index(&mut bus, 32);
    queue.set_take_index(&mut bus, 0);

    let space_result = std::panic::catch_unwind(|| {
        queue.space(&bus)
    });
    if cfg!(debug_assertions) {
        assert!(space_result.is_err(), "EmbQueue::space panics on unsigned underflow when filled >= queue_size");
    }
}
