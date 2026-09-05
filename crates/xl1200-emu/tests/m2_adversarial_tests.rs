//! Milestone 2 Adversarial Stress Test Suite & Empirical Oracles
//!
//! Author: Challenger 1 (EMPIRICAL CHALLENGER / critic / specialist)
//! Target: Embedded Life-Support Handshake & Memory Mapping
//! Scope:
//! - `crates/xl1200-emu/src/life_support/comm_area.rs`
//! - `crates/xl1200-emu/src/life_support/mod.rs`
//! - `crates/xl1200-emu/src/macivory.rs`

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::life_support::comm_area::{
    from_emb_ptr, slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
    EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{
    HostPersonality, LifeSupportManager,
};
use xl1200_emu::macivory::{
    self, ColdLoadOffset, CommAreaOffset, EmbQueueOffset, MacIvoryLifeSupport,
    DEVICE_PROM_WORDS, IFEP_KERNEL_WORDS, KERNEL_RAM_BASE, KERNEL_RAM_END,
};

// ============================================================================
// 1. FEPReset Handshake & Reset Request Edge Cases
// ============================================================================

#[test]
fn test_m2_fep_reset_handshake_positive_path() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state: Initializing (1), Halted (-1 / bitfield), NoReset (0)
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), ResetRequest::NoReset as u32);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Initializing as u32);
    let init_fep = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(init_fep.status, FEPStatus::Halted);

    // Issue FEPReset (-1 / 0xFFFF_FFFF)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).signed_data(), -1);

    // Poll life-support
    ls.poll(&mut bus);

    // Verify post-handshake contracts:
    // 1. RESET_REQUEST acknowledged to 0 (NoReset)
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "RESET_REQUEST must be cleared to NoReset (0)");
    // 2. FEP_STATUS transitions to Running (0)
    let post_fep = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(post_fep.status, FEPStatus::Running, "FEP status must transition to Running");
    // 3. GUEST_STATUS transitions to Running (5)
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32, "Guest status must transition to Running (5)");
}

#[test]
fn test_m2_fep_reset_multiple_consecutive_resets_with_data() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    for cycle in 1..=5 {
        // 1. Advance queue indices on multiple channels
        ls.cold_load.keyboard_queue.set_put_index(&mut bus, 10 * cycle);
        ls.cold_load.keyboard_queue.set_take_index(&mut bus, 5 * cycle);
        ls.cold_load.display_queue.set_put_index(&mut bus, 15 * cycle);
        ls.cold_load.display_queue.set_take_index(&mut bus, 8 * cycle);
        ls.cold_load.pending_keys.push_back('X');

        ls.disk.command_queue.set_put_index(&mut bus, 7 * cycle);
        ls.disk.command_queue.set_take_index(&mut bus, 3 * cycle);
        ls.host_file.command_queue.set_put_index(&mut bus, 4 * cycle);
        ls.host_file.reply_queue.set_put_index(&mut bus, 2 * cycle);
        ls.console.output_request_queue.set_put_index(&mut bus, 12 * cycle);
        ls.network.xmit_guest_to_host_queue.set_put_index(&mut bus, 6 * cycle);
        ls.command.guest_to_host_queue.set_put_index(&mut bus, 9 * cycle);

        // Verify queues are dirty
        assert_ne!(ls.cold_load.keyboard_queue.put_index(&bus), 0);
        assert_ne!(ls.cold_load.display_queue.put_index(&bus), 0);
        assert!(!ls.cold_load.pending_keys.is_empty());

        // 2. Issue FEPReset
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
        ls.poll(&mut bus);

        // 3. Verify complete cleanup across consecutive cycles
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
        assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32);
        assert_eq!(ls.cold_load.keyboard_queue.put_index(&bus), 0, "Keyboard put_index must be 0 on cycle {}", cycle);
        assert_eq!(ls.cold_load.keyboard_queue.take_index(&bus), 0, "Keyboard take_index must be 0 on cycle {}", cycle);
        assert_eq!(ls.cold_load.display_queue.put_index(&bus), 0, "Display put_index must be 0 on cycle {}", cycle);
        assert_eq!(ls.cold_load.display_queue.take_index(&bus), 0, "Display take_index must be 0 on cycle {}", cycle);
        assert!(ls.cold_load.pending_keys.is_empty(), "Pending keys must be empty on cycle {}", cycle);

        assert_eq!(ls.disk.command_queue.put_index(&bus), 0);
        assert_eq!(ls.disk.command_queue.take_index(&bus), 0);
        assert_eq!(ls.host_file.command_queue.put_index(&bus), 0);
        assert_eq!(ls.host_file.reply_queue.put_index(&bus), 0);
        assert_eq!(ls.console.output_request_queue.put_index(&bus), 0);
        assert_eq!(ls.network.xmit_guest_to_host_queue.put_index(&bus), 0);
        assert_eq!(ls.command.guest_to_host_queue.put_index(&bus), 0);
    }
}

#[test]
fn test_m2_reset_request_no_reset_zero_preserves_state() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state: Initializing (1) and Halted (-1)
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Initializing as u32);
    let fep_init = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(fep_init.status, FEPStatus::Halted);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // Poll with RESET_REQUEST = 0 (NoReset)
    ls.poll(&mut bus);

    // Verify NoReset did NOT trigger FEPReset state transitions:
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Initializing as u32);
    let fep_post = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
    assert_eq!(fep_post.status, FEPStatus::Halted, "NoReset must preserve Halted status");
}


#[test]
fn test_m2_all_20_queues_zeroed_upon_fep_reset() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Explicitly set all 20 queues across all 7 channels to non-zero values
    // 1. ColdLoad (2 queues)
    ls.cold_load.keyboard_queue.set_put_index(&mut bus, 11);
    ls.cold_load.keyboard_queue.set_take_index(&mut bus, 1);
    ls.cold_load.display_queue.set_put_index(&mut bus, 12);
    ls.cold_load.display_queue.set_take_index(&mut bus, 2);

    // 2. Disk (2 queues)
    ls.disk.command_queue.set_put_index(&mut bus, 13);
    ls.disk.command_queue.set_take_index(&mut bus, 3);
    ls.disk.status_queue.set_put_index(&mut bus, 14);
    ls.disk.status_queue.set_take_index(&mut bus, 4);

    // 3. HostFile (2 queues)
    ls.host_file.command_queue.set_put_index(&mut bus, 15);
    ls.host_file.command_queue.set_take_index(&mut bus, 5);
    ls.host_file.reply_queue.set_put_index(&mut bus, 16);
    ls.host_file.reply_queue.set_take_index(&mut bus, 6);

    // 4. SCSI (2 queues)
    ls.scsi.command_queue.set_put_index(&mut bus, 17);
    ls.scsi.command_queue.set_take_index(&mut bus, 7);
    ls.scsi.reply_queue.set_put_index(&mut bus, 18);
    ls.scsi.reply_queue.set_take_index(&mut bus, 8);

    // 5. Console (4 queues)
    ls.console.output_request_queue.set_put_index(&mut bus, 19);
    ls.console.output_request_queue.set_take_index(&mut bus, 9);
    ls.console.output_reply_queue.set_put_index(&mut bus, 20);
    ls.console.output_reply_queue.set_take_index(&mut bus, 10);
    ls.console.input_request_queue.set_put_index(&mut bus, 21);
    ls.console.input_request_queue.set_take_index(&mut bus, 11);
    ls.console.input_reply_queue.set_put_index(&mut bus, 22);
    ls.console.input_reply_queue.set_take_index(&mut bus, 12);

    // 6. Network (4 queues)
    ls.network.xmit_guest_to_host_queue.set_put_index(&mut bus, 23);
    ls.network.xmit_guest_to_host_queue.set_take_index(&mut bus, 13);
    ls.network.xmit_host_to_guest_queue.set_put_index(&mut bus, 24);
    ls.network.xmit_host_to_guest_queue.set_take_index(&mut bus, 14);
    ls.network.recv_guest_to_host_queue.set_put_index(&mut bus, 25);
    ls.network.recv_guest_to_host_queue.set_take_index(&mut bus, 15);
    ls.network.recv_host_to_guest_queue.set_put_index(&mut bus, 26);
    ls.network.recv_host_to_guest_queue.set_take_index(&mut bus, 16);

    // 7. Command (4 queues)
    ls.command.guest_to_host_queue.set_put_index(&mut bus, 27);
    ls.command.guest_to_host_queue.set_take_index(&mut bus, 17);
    ls.command.host_to_guest_queue.set_put_index(&mut bus, 28);
    ls.command.host_to_guest_queue.set_take_index(&mut bus, 18);
    ls.command.guest_to_host_free_queue.set_put_index(&mut bus, 29);
    ls.command.guest_to_host_free_queue.set_take_index(&mut bus, 19);
    ls.command.host_to_guest_free_queue.set_put_index(&mut bus, 30);
    ls.command.host_to_guest_free_queue.set_take_index(&mut bus, 20);

    // Trigger FEPReset
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
    ls.poll(&mut bus);

    // Verify all 20 queues in bus memory:
    assert_eq!(ls.cold_load.keyboard_queue.put_index(&bus), 0);
    assert_eq!(ls.cold_load.keyboard_queue.take_index(&bus), 0);
    assert_eq!(ls.cold_load.display_queue.put_index(&bus), 0);
    assert_eq!(ls.cold_load.display_queue.take_index(&bus), 0);

    assert_eq!(ls.disk.command_queue.put_index(&bus), 0);
    assert_eq!(ls.disk.command_queue.take_index(&bus), 0);
    assert_eq!(ls.disk.status_queue.put_index(&bus), 0);
    assert_eq!(ls.disk.status_queue.take_index(&bus), 0);

    assert_eq!(ls.host_file.command_queue.put_index(&bus), 0);
    assert_eq!(ls.host_file.command_queue.take_index(&bus), 0);
    assert_eq!(ls.host_file.reply_queue.put_index(&bus), 0);
    assert_eq!(ls.host_file.reply_queue.take_index(&bus), 0);

    assert_eq!(ls.scsi.command_queue.put_index(&bus), 0);
    assert_eq!(ls.scsi.command_queue.take_index(&bus), 0);
    assert_eq!(ls.scsi.reply_queue.put_index(&bus), 0);
    assert_eq!(ls.scsi.reply_queue.take_index(&bus), 0);

    assert_eq!(ls.console.output_request_queue.put_index(&bus), 0);
    assert_eq!(ls.console.output_request_queue.take_index(&bus), 0);
    assert_eq!(ls.console.output_reply_queue.put_index(&bus), 0);
    assert_eq!(ls.console.output_reply_queue.take_index(&bus), 0);
    assert_eq!(ls.console.input_request_queue.put_index(&bus), 0);
    assert_eq!(ls.console.input_request_queue.take_index(&bus), 0);
    assert_eq!(ls.console.input_reply_queue.put_index(&bus), 0);
    assert_eq!(ls.console.input_reply_queue.take_index(&bus), 0);

    assert_eq!(ls.network.xmit_guest_to_host_queue.put_index(&bus), 0);
    assert_eq!(ls.network.xmit_guest_to_host_queue.take_index(&bus), 0);
    assert_eq!(ls.network.xmit_host_to_guest_queue.put_index(&bus), 0);
    assert_eq!(ls.network.xmit_host_to_guest_queue.take_index(&bus), 0);
    assert_eq!(ls.network.recv_guest_to_host_queue.put_index(&bus), 0);
    assert_eq!(ls.network.recv_guest_to_host_queue.take_index(&bus), 0);
    assert_eq!(ls.network.recv_host_to_guest_queue.put_index(&bus), 0);
    assert_eq!(ls.network.recv_host_to_guest_queue.take_index(&bus), 0);

    assert_eq!(ls.command.guest_to_host_queue.put_index(&bus), 0);
    assert_eq!(ls.command.guest_to_host_queue.take_index(&bus), 0);
    assert_eq!(ls.command.host_to_guest_queue.put_index(&bus), 0);
    assert_eq!(ls.command.host_to_guest_queue.take_index(&bus), 0);
    assert_eq!(ls.command.guest_to_host_free_queue.put_index(&bus), 0);
    assert_eq!(ls.command.guest_to_host_free_queue.take_index(&bus), 0);
    assert_eq!(ls.command.host_to_guest_free_queue.put_index(&bus), 0);
    assert_eq!(ls.command.host_to_guest_free_queue.take_index(&bus), 0);
}

#[test]
fn test_m2_queue_wraparound_state_flushing() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Simulate wraparound in keyboard queue (size = 32)
    // take_index (28) > put_index (4)
    ls.cold_load.keyboard_queue.set_take_index(&mut bus, 28);
    ls.cold_load.keyboard_queue.set_put_index(&mut bus, 4);
    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 8); // (32 + 4 - 28 = 8)

    // Issue FEPReset
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
    ls.poll(&mut bus);

    // Verify indices both zeroed and queue is empty
    assert_eq!(ls.cold_load.keyboard_queue.put_index(&bus), 0);
    assert_eq!(ls.cold_load.keyboard_queue.take_index(&bus), 0);
    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 0);
}

// ============================================================================
// 2. Memory Boundary: Device-PROM (17,120) & IFEP-Kernel (49,019)
// ============================================================================

#[test]
fn test_m2_memory_boundary_device_prom_and_ifep_kernel() {
    assert_eq!(DEVICE_PROM_WORDS, 17120);
    assert_eq!(IFEP_KERNEL_WORDS, 49019);
    assert_eq!(KERNEL_RAM_BASE, 0o777441340);
    assert_eq!(KERNEL_RAM_END, 0o777601132);

    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // In LifeSupportManager, allow_rom_writes must be true
    assert!(bus.allow_rom_writes, "bus.allow_rom_writes must be enabled for coprocessor mode");

    let prom_last_addr = Address(KERNEL_RAM_BASE - 1); // 0o777441337
    let kernel_first_addr = Address(KERNEL_RAM_BASE);     // 0o777441340
    let kernel_second_addr = Address(KERNEL_RAM_BASE + 1); // 0o777441341
    let kernel_end_addr = Address(KERNEL_RAM_END);        // 0o777601132
    let rom_window_end = Address(0o777577777);
    let ram_above_rom = Address(0o777600000);

    // Verify Address::is_boot_rom properties:
    assert!(prom_last_addr.is_boot_rom(), "0o777441337 must be in boot ROM range");
    assert!(kernel_first_addr.is_boot_rom(), "0o777441340 must be in boot ROM range (0o777400000..=0o777577777)");
    assert!(rom_window_end.is_boot_rom(), "0o777577777 is the end of boot ROM range");
    assert!(!ram_above_rom.is_boot_rom(), "0o777600000 is outside boot ROM range");
    assert!(!kernel_end_addr.is_boot_rom(), "0o777601132 is outside boot ROM range");

    // Write words across the exact seam
    let w_prom_last = Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_1111);
    let w_kernel_first = Word::new(CdrCode::Next, DataType::Fixnum, 0x2222_2222);
    let w_kernel_second = Word::new(CdrCode::Next, DataType::Fixnum, 0x3333_3333);
    let w_kernel_end = Word::new(CdrCode::Next, DataType::Fixnum, 0x4444_4444);

    bus.write_word(prom_last_addr, w_prom_last);
    bus.write_word(kernel_first_addr, w_kernel_first);
    bus.write_word(kernel_second_addr, w_kernel_second);
    bus.write_word(kernel_end_addr, w_kernel_end);

    // Verify all words read back accurately without ROM interception
    assert_eq!(bus.read_word(prom_last_addr), w_prom_last);
    assert_eq!(bus.read_word(kernel_first_addr), w_kernel_first);
    assert_eq!(bus.read_word(kernel_second_addr), w_kernel_second);
    assert_eq!(bus.read_word(kernel_end_addr), w_kernel_end);
}

#[test]
fn test_m2_allow_rom_writes_boundary_enforcement() {
    // If allow_rom_writes is FALSE (standalone XL1200 hardware mode),
    // writes to 0o777441340 MUST be blocked because it falls within is_boot_rom().
    let mut bus = SystemBus::new(RomImage::empty());
    assert!(!bus.allow_rom_writes);

    let kernel_first_addr = Address(KERNEL_RAM_BASE); // 0o777441340
    let test_word = Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAA_BBBB);

    bus.write_word(kernel_first_addr, test_word);

    // Word should NOT have been written to RAM because allow_rom_writes is false
    assert_ne!(bus.read_word(kernel_first_addr), test_word, "Write to 0o777441340 must be blocked when allow_rom_writes is false");

    // Conversely, writes above 0o777577777 (which are NOT in boot ROM range) must succeed:
    let ram_addr = Address(0o777600000);
    bus.write_word(ram_addr, test_word);
    assert_eq!(bus.read_word(ram_addr), test_word, "Writes above 0o777577777 must succeed regardless of allow_rom_writes");
}

// ============================================================================
// 3. Slot Alignment Matrix Verification against embed.h
// ============================================================================

#[test]
fn test_m2_comm_area_slot_alignment_comprehensive_matrix() {
    // Exact slot mapping from docs/reference/macivory/substrate/embed.h lines 96-200
    assert_eq!(slot::IDENTIFIER, 0);
    assert_eq!(slot::VERSION, 1);
    assert_eq!(slot::SYSTEM_TYPE, 2);
    assert_eq!(slot::NUMBER_OF_SLOTS, 3);
    assert_eq!(slot::COMM_MEMORY_SIZE, 4);

    assert_eq!(slot::LIFE_SUPPORT_VERSION, 5);
    assert_eq!(slot::SUPPORT_LIBRARY_VERSION, 6);
    assert_eq!(slot::GUEST_MAJOR_VERSION, 7);
    assert_eq!(slot::GUEST_MINOR_VERSION, 8);
    assert_eq!(slot::FEP_MAJOR_VERSION, 9);
    assert_eq!(slot::FEP_MINOR_VERSION, 10);

    assert_eq!(slot::GUEST_BUFFER_START, 11);
    assert_eq!(slot::GUEST_BUFFER_SIZE, 12);
    assert_eq!(slot::HOST_BUFFER_START, 13);
    assert_eq!(slot::HOST_BUFFER_SIZE, 14);
    assert_eq!(slot::FEP_BUFFER_START, 15);
    assert_eq!(slot::FEP_BUFFER_SIZE, 16);

    assert_eq!(slot::GUEST_TO_HOST_SIGNALS, 17);
    assert_eq!(slot::LIVE_GUEST_TO_HOST_SIGNALS, 18);
    assert_eq!(slot::HOST_TO_GUEST_SIGNALS, 19);
    assert_eq!(slot::LIVE_HOST_TO_GUEST_SIGNALS, 20);

    assert_eq!(slot::CHANNEL_TABLE, 21);
    assert_eq!(slot::BOOT_DISK_CHANNEL, 22);
    assert_eq!(slot::COLD_LOAD_CHANNEL, 23);
    assert_eq!(slot::COMMAND_CHANNEL, 24);

    assert_eq!(slot::MAIN_MEMORY_MAP, 25);
    assert_eq!(slot::MAIN_MEMORY_MAP_SIZE, 26);
    assert_eq!(slot::BAD_MEMORY_MAP, 27);
    assert_eq!(slot::BAD_MEMORY_MAP_SIZE, 28);

    assert_eq!(slot::CLOCK_SIGNAL, 29);
    assert_eq!(slot::CLOCK_INTERVAL, 30);
    assert_eq!(slot::RUN_LIGHTS, 31);
    assert_eq!(slot::RESET_REQUEST, 32);
    assert_eq!(slot::BOARD_SERIAL_NUMBER, 33);
    assert_eq!(slot::BOARD_MAJOR_VERSION, 34);
    assert_eq!(slot::BOARD_MINOR_VERSION, 35);
    assert_eq!(slot::SPY_COMMAND, 36);
    assert_eq!(slot::SPY_STATUS, 37);
    assert_eq!(slot::STOP_REQUEST, 38);
    assert_eq!(slot::FEP_STATUS, 39);
    assert_eq!(slot::RESTART_APPLICATIONS, 40);
    assert_eq!(slot::SIGNAL_INTERRUPT_VECTOR, 41);
    assert_eq!(slot::BASE_REGISTER, 42);
    assert_eq!(slot::HOST_OS_VERSION, 43);
    assert_eq!(slot::SYMBOLICS_KEYBOARD_VERSION, 44);
    assert_eq!(slot::MACIVORY_NVRAM_SETTINGS, 45);
    assert_eq!(slot::PAD0, 46);
    assert_eq!(slot::MACIVORY_SLOT, 56);
    assert_eq!(slot::NUMBER_OF_FAKED_INTERRUPTS_TO_IVORY, 57);
    assert_eq!(slot::GUEST_STATUS, 58);
    assert_eq!(slot::PAD2, 59);

    // Verify CommAreaOffset re-exports in macivory.rs match exactly
    assert_eq!(CommAreaOffset::IDENTIFIER, slot::IDENTIFIER);
    assert_eq!(CommAreaOffset::VERSION, slot::VERSION);
    assert_eq!(CommAreaOffset::SYSTEM_TYPE, slot::SYSTEM_TYPE);
    assert_eq!(CommAreaOffset::NUMBER_OF_SLOTS, slot::NUMBER_OF_SLOTS);
    assert_eq!(CommAreaOffset::COMM_MEMORY_SIZE, slot::COMM_MEMORY_SIZE);
    assert_eq!(CommAreaOffset::LIFE_SUPPORT_VERSION, slot::LIFE_SUPPORT_VERSION);
    assert_eq!(CommAreaOffset::FEP_BUFFER_START, slot::FEP_BUFFER_START);
    assert_eq!(CommAreaOffset::FEP_BUFFER_SIZE, slot::FEP_BUFFER_SIZE);
    assert_eq!(CommAreaOffset::CHANNEL_TABLE, slot::CHANNEL_TABLE);
    assert_eq!(CommAreaOffset::BOOT_DISK_CHANNEL, slot::BOOT_DISK_CHANNEL);
    assert_eq!(CommAreaOffset::COLD_LOAD_CHANNEL, slot::COLD_LOAD_CHANNEL);
    assert_eq!(CommAreaOffset::COMMAND_CHANNEL, slot::COMMAND_CHANNEL);
    assert_eq!(CommAreaOffset::RESET_REQUEST, slot::RESET_REQUEST);
    assert_eq!(CommAreaOffset::FEP_STATUS, slot::FEP_STATUS);
    assert_eq!(CommAreaOffset::SIGNAL_INTERRUPT_VECTOR, slot::SIGNAL_INTERRUPT_VECTOR);
    assert_eq!(CommAreaOffset::GUEST_STATUS, slot::GUEST_STATUS);
}

// ============================================================================
// 4. ResetRequest Enum Edge Case Values & Unhandled Behaviors
// ============================================================================

#[test]
fn test_m2_reset_request_enum_mappings() {
    assert_eq!(ResetRequest::from(-6), ResetRequest::ReadNVRAM);
    assert_eq!(ResetRequest::from(-5), ResetRequest::WriteNVRAM);
    assert_eq!(ResetRequest::from(-4), ResetRequest::AreYouThere);
    assert_eq!(ResetRequest::from(-3), ResetRequest::BootReset);
    assert_eq!(ResetRequest::from(-2), ResetRequest::DevicePROMReset);
    assert_eq!(ResetRequest::from(-1), ResetRequest::FEPReset);
    assert_eq!(ResetRequest::from(0), ResetRequest::NoReset);
    assert_eq!(ResetRequest::from(1), ResetRequest::LispReset);

    // Any arbitrary value maps to NoReset
    assert_eq!(ResetRequest::from(42), ResetRequest::NoReset);
    assert_eq!(ResetRequest::from(-99), ResetRequest::NoReset);
}

#[test]
fn test_m2_reset_request_lisp_reset_behavior() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Guest sets LispReset (1)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::LispReset as u32));

    ls.poll(&mut bus);

    // In current implementation, LispReset (1) is NOT acknowledged because poll() lacks a arm for LispReset
    let remaining_req = bus.read_word(comm_base + slot::RESET_REQUEST).data();
    assert_eq!(remaining_req, 1, "FINDING: LispReset (1) is currently unhandled by poll() and remains unacknowledged in memory");
}

#[test]
fn test_m2_reset_request_unrecognized_value_behavior() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Guest writes unknown value 99
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 99));

    ls.poll(&mut bus);

    // In current implementation, ResetRequest::from(99) is NoReset, which matches _ => {}, leaving 99 unacknowledged
    let remaining_req = bus.read_word(comm_base + slot::RESET_REQUEST).data();
    assert_eq!(remaining_req, 99, "FINDING: Unrecognized reset request 99 is not acknowledged to 0 by poll()");
}

// ============================================================================
// 5. Channel Table EmbPtr Addressing Invariant
// ============================================================================

#[test]
fn test_m2_channel_table_emb_ptr_offset_vs_absolute_address() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Channel table slot must contain an EmbPtr (relative word offset from EMB_COMM_AREA_ADDRESS)
    let ch_head = bus.read_word(comm_base + slot::CHANNEL_TABLE).data();
    assert_eq!(ch_head, 0o1000, "LifeSupportManager correctly writes word offset 0o1000");

    // Converting back using from_emb_ptr must reconstruct the absolute address 0o001012000
    let abs_addr = from_emb_ptr(ch_head);
    assert_eq!(abs_addr.as_u32(), 0o001012000);
}

// ============================================================================
// 6. MacIvoryLifeSupport Subsystem Adversarial Tests & Structure Audit
// ============================================================================

#[test]
fn test_m2_macivory_life_support_fep_reset_multiple_times() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = MacIvoryLifeSupport::new(None);
    ls.initialize_memory(&mut bus);

    let clc = macivory::COLD_LOAD_CHANNEL_ADDRESS;
    let disp_q_addr = bus.read_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR)).data();
    let kbd_q_addr = bus.read_word(Address(clc + ColdLoadOffset::KEYBOARD_QUEUE_PTR)).data();
    let ca = macivory::EMB_COMM_AREA_ADDRESS;

    for i in 1..=3 {
        // Advance queues
        bus.write_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 10 * i));
        bus.write_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 5 * i));
        bus.write_word(Address(kbd_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 4 * i));
        bus.write_word(Address(kbd_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 2 * i));

        // Issue FEPReset
        bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
        ls.poll(&mut bus);

        // Verify acknowledgment and queue flush
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST)).data(), 0);
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::GUEST_STATUS)).data(), GuestStatus::Running as u32);
        let fep_st = FepCommStatus::from_u32(bus.read_word(Address(ca + CommAreaOffset::FEP_STATUS)).data());
        assert_eq!(fep_st.status, FEPStatus::Running);

        assert_eq!(bus.read_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(kbd_q_addr + EmbQueueOffset::PUT_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(kbd_q_addr + EmbQueueOffset::TAKE_INDEX)).data(), 0);
    }
}

#[test]
fn test_m2_macivory_life_support_unhandled_reset_request_empirical() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = MacIvoryLifeSupport::new(None);
    ls.initialize_memory(&mut bus);
    let ca = macivory::EMB_COMM_AREA_ADDRESS;

    // Issue AreYouThere (-4)
    bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::AreYouThere as u32));
    ls.poll(&mut bus);

    // FINDING: In MacIvoryLifeSupport::poll_reset_request, AreYouThere (-4) is NOT handled (unlike LifeSupportManager::poll)
    let rem = bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST)).signed_data();
    assert_eq!(rem, -4, "FINDING: MacIvoryLifeSupport leaves AreYouThere unacknowledged (-4)");
}

#[test]
fn test_m2_macivory_structure_audit_discrepancy() {
    // Audit of macivory.rs vs embed.h:
    // In embed.h line 570-578:
    // - Offset 0: type (EmbColdLoadChannelType = 6)
    // - Offset 3: keyboard_input_queue
    // - Offset 4: display_output_queue
    // - Offset 8: line_height
    //
    // In macivory.rs:
    // - ColdLoadOffset::DISPLAY_QUEUE_PTR is defined as 8 (which is line_height in embed.h)
    // - ColdLoadOffset::KEYBOARD_QUEUE_PTR is defined as 9 (which is progress_note.numerator in embed.h)
    // - CHANNEL_TYPE is written as 5 (which is EmbSCSIChannelType in embed.h)
    assert_eq!(ColdLoadOffset::DISPLAY_QUEUE_PTR, 8);
    assert_eq!(ColdLoadOffset::KEYBOARD_QUEUE_PTR, 9);
    assert_ne!(ColdLoadOffset::DISPLAY_QUEUE_PTR, 4, "DISCREPANCY: DISPLAY_QUEUE_PTR is 8 instead of 4 (embed.h)");
    assert_ne!(ColdLoadOffset::KEYBOARD_QUEUE_PTR, 3, "DISCREPANCY: KEYBOARD_QUEUE_PTR is 9 instead of 3 (embed.h)");
}

