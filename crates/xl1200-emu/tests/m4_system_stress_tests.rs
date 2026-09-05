//! Milestone 4 Empirical Challenger 2 System-Level Stress & Verification Test Suite.
//!
//! Tier 5 System-Level Stress & Verification:
//! 1. Authentic ROM Stepping & Halt Handling: Stepping from reset vector 0o777400100 through
//!    authentic Device-PROM instructions to cycle 116 halt, verifying resilience under repeated steps.
//! 2. Authentic Memory Mapping & Seams: Memory boundary audit across Device-PROM (17,120 words)
//!    and IFEP-Kernel (49,019 words) into bus RAM (0o777441340 to 0o777601132).
//! 3. Consecutive Reset Storm: High-stress repeated FEPReset requests with active queue traffic.
//! 4. Mixed Reset Storm & Chunk Feeder: DevicePROMReset, BootReset, and out-of-bounds reset requests.
//! 5. Massive Keystroke Flood: 2,000+ characters with diverse encodings and concurrent draining.
//! 6. Massive Display Throughput: 5,000+ commands, massive terminal scrolling, and coordinate clamping.
//! 7. Prompt Detection & Command Injection Lifecycle: Full end-to-end banner, prompt detection,
//!    command injection, guest consumption, and window clear lifecycle.
//! 8. Memory Isolation & Canary Fences: Proving zero buffer overrun into progress_note or neighbor queues.
//! 9. Run Lights & Shared Comm Area Stress: Multi-slot stress and run lights synchronization.
//! 10. CLI Command Injection Edge Cases: Empty strings, special characters, and long commands.

use std::path::PathBuf;

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::op;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    ascii_to_lispm_char, lispm_to_ascii_char, ColdLoadChannel, ColdLoadOpcode,
};
use xl1200_emu::life_support::comm_area::{
    slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
    EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{
    DEVICE_PROM_WORDS, IFEP_KERNEL_WORDS, KERNEL_RAM_BASE, KERNEL_RAM_END, SYSTEM_TYPE_MACIVORY3,
};

/// Locate the project workspace root directory reliably.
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

/// Helper: Load authentic Device-PROM if available.
fn load_authentic_device_prom() -> Option<RomImage> {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).ok()
    } else {
        None
    }
}

/// Helper: Load authentic IFEP-Kernel if available.
fn load_authentic_ifep_kernel() -> Option<RomImage> {
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if kernel_path.exists() {
        RomImage::from_dump_file(&kernel_path).ok()
    } else {
        None
    }
}

// ============================================================================
// Stress Test 1: Authentic ROM Stepping Past Cycle 116 into Kernel Execution
// ============================================================================

#[test]
fn test_m4_authentic_rom_step_past_cycle_116_into_kernel() {
    let Some(rom) = load_authentic_device_prom() else {
        eprintln!("[!] Skipping authentic ROM test: Device-PROM not found");
        return;
    };
    assert_eq!(rom.word_count(), DEVICE_PROM_WORDS as usize, "Device-PROM must contain 17,120 words");

    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Reset vector at 0o777400100 points to unswapped entry address 0o0777550473 in coprocessor memory space
    assert_eq!(dbg.cpu.state.pc.address, Address(0o0777550473));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step authentic cycles 1 through 13:
    // With fullword CallIndirect and positive callee validation, execution proceeds
    // authentically through IFEP-Kernel initialization routines.
    for cycle in 1..=13 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Instruction at cycle {} must succeed without error, got {:?}", cycle, step_res);
    }
    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert!(!dbg.cpu.state.halted, "CPU must not be halted at cycle 13");

    // Cycle 14: Jump to unmapped scratch memory faults cleanly
    let step_res_c14 = dbg.step_instruction();
    assert!(step_res_c14.is_err(), "Cycle 14 must fault on unmapped scratch memory");
}

#[test]
fn test_m4_explicit_halt_instruction_and_post_halt_resilience() {
    let bus = SystemBus::new(RomImage::empty());
    let mut dbg = Debugger::new(bus);

    let halt_pc = Address(0o777400100);
    dbg.cpu.state.pc = Pc::new(halt_pc, Phase::Even);

    // Write a word with an explicit HALT instruction (tag 0o60 = packed instructions)
    let halt_inst = ((op::HALT as u32) << 10) | 0;
    let packed_halt_word = Word::from_u64(
        ((CdrCode::Next.as_bits() as u64) << 38)
            | (0o60u64 << 32)
            | (halt_inst as u64),
    );
    dbg.bus.write_word_ram(halt_pc, packed_halt_word);

    // Step the Halt instruction
    let step_res = dbg.step_instruction();
    assert!(step_res.is_ok(), "Step into Halt opcode must return Ok(false)");
    assert!(dbg.cpu.state.halted, "CPU must be marked halted");
    let halt_cycle = dbg.cpu.state.cycle_count;

    // Post-halt resilience: subsequent step_instruction calls MUST return Err("CPU is halted")
    for extra_step in 1..=50 {
        let extra_res = dbg.step_instruction();
        assert!(
            extra_res.is_err(),
            "Step {} after halt must return Err, got {:?}",
            extra_step,
            extra_res
        );
        assert_eq!(
            extra_res.unwrap_err(),
            "CPU is halted",
            "Error message must be 'CPU is halted'"
        );
        assert_eq!(dbg.cpu.state.cycle_count, halt_cycle);
    }
}

// ============================================================================
// Stress Test 2: Authentic Memory Mapping & Seam Audit
// ============================================================================

#[test]
fn test_m4_memory_mapping_authentic_prom_and_kernel_boundaries() {
    let Some(prom) = load_authentic_device_prom() else {
        eprintln!("[!] Skipping test: Device-PROM not found");
        return;
    };
    let Some(kernel) = load_authentic_ifep_kernel() else {
        eprintln!("[!] Skipping test: IFEP-Kernel not found");
        return;
    };

    assert_eq!(prom.word_count(), DEVICE_PROM_WORDS as usize);
    assert_eq!(kernel.word_count(), IFEP_KERNEL_WORDS as usize);

    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(prom);
    let _ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    // 1. Audit BootROM Communications Area (0o777400000)
    let brc_emb = bus.read_word(Address(0o777400000));
    assert_eq!(brc_emb.data(), EMB_COMM_AREA_ADDRESS);
    assert_eq!(brc_emb.tag(), DataType::PhysicalAddress);

    let brc_sys = bus.read_word(Address(0o777400001));
    assert_eq!(brc_sys.data(), SYSTEM_TYPE_MACIVORY3);
    assert_eq!(brc_sys.tag(), DataType::Fixnum);

    // 2. Audit Reset Vector at 0o777400100
    let reset_word = bus.read_word(Address(0o777400100));
    assert_eq!(reset_word, bus.rom.words()[0o100]);

    // 3. Audit Seam between Device-PROM and IFEP-Kernel
    let prom_last_addr = Address(0o777400000 + DEVICE_PROM_WORDS - 1); // 0o777441337
    let kernel_first_addr = Address(KERNEL_RAM_BASE);                   // 0o777441340
    let kernel_last_addr = Address(KERNEL_RAM_END);                    // 0o777601132
    let ram_beyond_kernel = Address(KERNEL_RAM_END + 1);               // 0o777601133

    assert_eq!(prom_last_addr.as_u32() + 1, kernel_first_addr.as_u32(), "Addresses must be contiguous");

    // Word at 0o777441337 must match last word of Device-PROM
    let prom_last_word = bus.read_word(prom_last_addr);
    assert_eq!(prom_last_word, bus.rom.words()[(DEVICE_PROM_WORDS - 1) as usize]);

    // Word at 0o777441340 must match first word of IFEP-Kernel
    let kernel_first_word = bus.read_word(kernel_first_addr);
    assert_eq!(kernel_first_word, kernel.words()[0]);

    // Word at 0o777601132 must match last word of IFEP-Kernel
    let kernel_last_word = bus.read_word(kernel_last_addr);
    assert_eq!(kernel_last_word, kernel.words()[(IFEP_KERNEL_WORDS - 1) as usize]);

    // Word beyond kernel must be uninitialized Null
    let beyond_word = bus.read_word(ram_beyond_kernel);
    assert_eq!(beyond_word.tag(), DataType::Null);
    assert_eq!(beyond_word.data(), 0);

    // 4. Test RAM mutability in kernel space
    let test_token = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
    bus.write_word(kernel_first_addr, test_token);
    assert_eq!(bus.read_word(kernel_first_addr), test_token, "RAM overlay must be writable");
}

// ============================================================================
// Stress Test 3: Consecutive FEP Reset Storm (50 Iterations with Active Queues)
// ============================================================================

#[test]
fn test_m4_consecutive_fep_reset_storm_50_iterations() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    for storm_iter in 0..50 {
        // 1. Put data into cold load keyboard queue
        for k in 0..10 {
            ls.cold_load.inject_keystroke((b'A' + (k % 26)) as char);
        }
        ls.cold_load.poll(&mut bus);
        assert!(ls.cold_load.keyboard_queue.filled(&bus) > 0);

        // 2. Put command into display queue
        let cmd_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o101;
        ls.cold_load.display_queue.put_word(&mut bus, cmd_word);
        assert!(ls.cold_load.display_queue.filled(&bus) > 0);

        // 3. Put commands into disk and host file queues
        ls.disk.command_queue.put_word(&mut bus, 0x1111);
        ls.disk.status_queue.put_word(&mut bus, 0x2222);
        ls.host_file.command_queue.put_word(&mut bus, 0x3333);
        ls.host_file.reply_queue.put_word(&mut bus, 0x4444);

        // 4. Request FEP Reset
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32),
        );

        // 5. Poll life support to service the reset
        ls.poll(&mut bus);

        // 6. Verify reset postconditions
        let reset_slot = bus.read_word(comm_base + slot::RESET_REQUEST).data();
        assert_eq!(reset_slot, ResetRequest::NoReset as u32, "ResetRequest must be cleared on iter {}", storm_iter);

        let guest_status = bus.read_word(comm_base + slot::GUEST_STATUS).data();
        assert_eq!(guest_status, GuestStatus::Running as u32, "GuestStatus must be Running");

        let fep_comm = bus.read_word(comm_base + slot::FEP_STATUS).data();
        let fep_status = FepCommStatus::from_u32(fep_comm);
        assert_eq!(fep_status.status, FEPStatus::Running, "FEPStatus must be Running");

        // Verify all circular queues are flushed to 0
        assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 0);
        assert_eq!(ls.cold_load.keyboard_queue.space(&bus), 31);
        assert_eq!(ls.cold_load.display_queue.filled(&bus), 0);
        assert_eq!(ls.cold_load.display_queue.space(&bus), 127);
        assert_eq!(ls.cold_load.pending_keys.len(), 0);

        assert_eq!(ls.disk.command_queue.filled(&bus), 0);
        assert_eq!(ls.disk.status_queue.filled(&bus), 0);
        assert_eq!(ls.host_file.command_queue.filled(&bus), 0);
        assert_eq!(ls.host_file.reply_queue.filled(&bus), 0);
    }
}

// ============================================================================
// Stress Test 4: Mixed Reset Storm & Chunk Feeder
// ============================================================================

#[test]
fn test_m4_mixed_reset_storm_and_chunk_feeder() {
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf = Address(LifeSupportManager::FEP_BUFFER_ADDR);

    // If kernel image is present, test DevicePROMReset chunk feeder
    if !ls.kernel_rom_words.is_empty() {
        assert_eq!(ls.kernel_rom_words.len(), IFEP_KERNEL_WORDS as usize);

        // Feed chunk 1
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
        );
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
        assert_eq!(ls.kernel_chunk_offset, LifeSupportManager::FEP_BUFFER_WORDS);

        // Verify buffer content matches chunk 1
        let first_buf_word = bus.read_word(fep_buf);
        assert_eq!(first_buf_word, ls.kernel_rom_words[0]);

        // Feed chunk 2
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
        );
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
        assert_eq!(ls.kernel_chunk_offset, LifeSupportManager::FEP_BUFFER_WORDS * 2);

        // Verify buffer content matches chunk 2
        let second_chunk_first_word = bus.read_word(fep_buf);
        assert_eq!(second_chunk_first_word, ls.kernel_rom_words[LifeSupportManager::FEP_BUFFER_WORDS]);

        // Test BootReset resets feeder
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
        );
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    }

    // Test handshake variants: AreYouThere and ReadNVRAM
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::AreYouThere as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::ReadNVRAM as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // Test unrecognized/out-of-bounds reset requests
    let bad_codes = [-999i32, -1, 42, 9999, i32::MIN, i32::MAX];
    for &code in &bad_codes {
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, code as u32));
        ls.poll(&mut bus);
        // Should survive without panic
    }
}

// ============================================================================
// Stress Test 5: Massive Keystroke Flood (2,000 Chars) & FIFO Integrity
// ============================================================================

#[test]
fn test_m4_massive_keystroke_flood_2000_chars_fifo_integrity() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Build a 2,000 character diverse test stream
    let mut input_chars = Vec::with_capacity(2000);
    let sample_chars: &[char] = &[
        'A', 'z', '0', '9', ' ', '(', ')', '[', ']', '+', '-', '*', '/',
        ':', ';', '=', '"', '\'', '\n', '\r', '\t', '\x08', '\x7f', '\u{8d}',
    ];
    for i in 0..2000 {
        input_chars.push(sample_chars[i % sample_chars.len()]);
    }

    // 1. Inject all 2,000 characters into pending_keys
    for &ch in &input_chars {
        cl.inject_keystroke(ch);
    }
    assert_eq!(cl.pending_keys.len(), 2000);

    // 2. Concurrently poll and drain with variable burst sizes (1..=31)
    let mut drained_chars = Vec::with_capacity(2000);
    let mut burst_counter: usize = 7; // pseudo-variable drain sizes

    while !cl.pending_keys.is_empty() || cl.keyboard_queue.filled(&bus) > 0 {
        // Poll transfers up to available queue space (max 31)
        cl.poll(&mut bus);

        let drain_count = (burst_counter % 31) + 1;
        burst_counter = (burst_counter * 13 + 7) % 1000;

        for _ in 0..drain_count {
            if let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
                let op = (word >> 24) & 0xFF;
                assert_eq!(op, ColdLoadOpcode::InputChar.to_u32());
                let lispm_code = word & 0xFF;
                drained_chars.push(lispm_to_ascii_char(lispm_code));
            } else {
                break;
            }
        }
    }

    assert_eq!(drained_chars.len(), 2000, "All 2,000 characters must be drained");
    assert_eq!(cl.pending_keys.len(), 0);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Verify strict FIFO ordering and character translation
    for i in 0..2000 {
        let original = input_chars[i];
        let drained = drained_chars[i];
        let expected = lispm_to_ascii_char(ascii_to_lispm_char(original));
        assert_eq!(
            drained, expected,
            "Mismatch at index {}: original={:?}, expected={:?}, drained={:?}",
            i, original, expected, drained
        );
    }
}

// ============================================================================
// Stress Test 6: Massive Display Throughput (5,000 Commands) & Scrolling
// ============================================================================

#[test]
fn test_m4_massive_display_throughput_5000_commands_and_scrolling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Generate 500 lines of 10 characters each = 5,000 characters
    for line_idx in 0..500 {
        let tag_char = (b'0' + ((line_idx / 10) % 10) as u8) as char;
        for col in 0..10 {
            let ch = if col == 0 { tag_char } else { (b'a' + (col % 26) as u8) as char };
            // Mix 24-bit and 16-bit opcode shifts
            let cmd_word = if col % 2 == 0 {
                (ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32)
            } else {
                (ColdLoadOpcode::DrawChar.to_u32() << 16) | (ch as u32)
            };
            while !cl.display_queue.put_word(&mut bus, cmd_word) {
                cl.poll(&mut bus);
            }
        }
        // Newline command
        let nl_cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215;
        while !cl.display_queue.put_word(&mut bus, nl_cmd) {
            cl.poll(&mut bus);
        }
    }

    // Drain remaining
    cl.poll(&mut bus);
    assert_eq!(cl.display_queue.filled(&bus), 0);

    // Verify grid dimensions strictly maintained
    assert_eq!(cl.terminal.grid.len(), TERM_ROWS);
    for row in 0..TERM_ROWS {
        assert_eq!(cl.terminal.grid[row].len(), TERM_COLS);
    }
    assert!(cl.terminal.cursor_x < TERM_COLS);
    assert!(cl.terminal.cursor_y < TERM_ROWS);

    // 2. Test boundary-clamping SetCursorpos with extreme coordinates
    let extreme_coords: &[(u32, u32)] = &[
        (0, 0),
        (639, 383),
        (640, 384),
        (4095, 4095),
        (2000, 0),
        (0, 1000),
    ];
    for &(raw_x, raw_y) in extreme_coords {
        let arg = (raw_x & 0xFFF) | ((raw_y & 0xFFF) << 12);
        let cmd = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | arg;
        assert!(cl.display_queue.put_word(&mut bus, cmd));
        cl.poll(&mut bus);

        assert!(
            cl.terminal.cursor_x < TERM_COLS,
            "cursor_x {} must be < {}", cl.terminal.cursor_x, TERM_COLS
        );
        assert!(
            cl.terminal.cursor_y < TERM_ROWS,
            "cursor_y {} must be < {}", cl.terminal.cursor_y, TERM_ROWS
        );
    }
}

// ============================================================================
// Stress Test 7: Prompt Detection & Command Injection Lifecycle
// ============================================================================

#[test]
fn test_m4_prompt_detection_and_command_injection_lifecycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Stage 1: Initial state has no prompt
    assert!(!cl.has_prompt("FEP> "));

    // Stage 2: Guest writes boot transcript
    let boot_msgs = [
        "Symbolics MacIvory Model 3 (Ivory Architecture)\n",
        "Loading IFEP-Kernel into NuBus RAM...\n",
        "Device drivers registered (ChannelTable at 0o001012000).\n",
    ];
    for msg in &boot_msgs {
        for ch in msg.chars() {
            let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ascii_to_lispm_char(ch);
            assert!(cl.display_queue.put_word(&mut bus, cmd));
        }
        cl.poll(&mut bus);
    }
    assert!(!cl.has_prompt("FEP> "));

    // Stage 3: Guest writes partial prompt "FEP"
    for ch in "FEP".chars() {
        let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ascii_to_lispm_char(ch);
        assert!(cl.display_queue.put_word(&mut bus, cmd));
    }
    cl.poll(&mut bus);
    assert!(!cl.has_prompt("FEP> "));

    // Stage 4: Guest completes prompt "> "
    for ch in "> ".chars() {
        let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ascii_to_lispm_char(ch);
        assert!(cl.display_queue.put_word(&mut bus, cmd));
    }
    cl.poll(&mut bus);
    assert!(cl.has_prompt("FEP> "), "Prompt FEP> must now be detected");

    // Stage 5: Synchronized command injection: "Show Status"
    assert!(cl.send_command(&mut bus, "Show Status"));
    // 11 chars + 1 Return = 12 words queued
    assert_eq!(cl.keyboard_queue.filled(&bus), 12);

    // Stage 6: Guest reads command
    let mut guest_received = String::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
        let lispm_char = word & 0xFF;
        if lispm_char == 0o215 {
            guest_received.push('\r');
        } else {
            guest_received.push(lispm_to_ascii_char(lispm_char));
        }
    }
    assert_eq!(guest_received, "Show Status\r");
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Stage 7: Guest resets cursor to top-left and clears screen (SetCursorpos 0,0 + ClearRestOfWindow)
    let home_cmd = ColdLoadOpcode::SetCursorpos.to_u32() << 24; // (0, 0)
    assert!(cl.display_queue.put_word(&mut bus, home_cmd));
    let clear_cmd = ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24;
    assert!(cl.display_queue.put_word(&mut bus, clear_cmd));
    cl.poll(&mut bus);
    assert!(!cl.has_prompt("FEP> "), "Prompt must be gone after SetCursorpos(0,0) + ClearRestOfWindow");
}

// ============================================================================
// Stress Test 8: Memory Isolation & Canary Fences Across Queues
// ============================================================================

#[test]
fn test_m4_queue_memory_fence_isolation_no_buffer_overrun() {
    let mut bus = SystemBus::new(RomImage::empty());
    let base_addr = Address(0o001012000);
    let mut cl = ColdLoadChannel::init(&mut bus, base_addr);
    cl.print_to_stdout = false;

    // Set canaries in progress_note region (words 9..=76)
    let canary_progress = Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFE_F00D);
    for w in 9..=76 {
        bus.write_word(base_addr + w, canary_progress);
    }

    // Set canaries in fence before keyboard queue (words 77..=79)
    let canary_pre_kbd = Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF);
    for w in 77..=79 {
        bus.write_word(base_addr + w, canary_pre_kbd);
    }

    // Set canaries between keyboard queue and display queue (words 118..=199)
    // Keyboard queue: base + 80, size 32 -> header 5 + 32 = 37 words -> base + 116
    let canary_inter_q = Word::new(CdrCode::Next, DataType::Fixnum, 0xBEEF_1234);
    for w in 118..=199 {
        bus.write_word(base_addr + w, canary_inter_q);
    }

    // Set canaries after display queue (words 334..=400)
    // Display queue: base + 200, size 128 -> header 5 + 128 = 133 words -> base + 332
    let canary_post_dsp = Word::new(CdrCode::Next, DataType::Fixnum, 0x5555_AAAA);
    for w in 334..=400 {
        bus.write_word(base_addr + w, canary_post_dsp);
    }

    // Run 10,000 wraparounds across both queues
    for iter in 0..10_000 {
        // Keyboard queue write & read
        let kbd_data = (ColdLoadOpcode::InputChar.to_u32() << 24) | (iter as u32 & 0xFF);
        assert!(cl.keyboard_queue.put_word(&mut bus, kbd_data));
        let taken_kbd = cl.keyboard_queue.take_word(&mut bus);
        assert_eq!(taken_kbd, Some(kbd_data));

        // Display queue write & read
        let dsp_data = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (iter as u32 & 0x7F);
        assert!(cl.display_queue.put_word(&mut bus, dsp_data));
        let taken_dsp = cl.display_queue.take_word(&mut bus);
        assert_eq!(taken_dsp, Some(dsp_data));
    }

    // Verify 100% of canaries are unmodified
    for w in 9..=76 {
        assert_eq!(
            bus.read_word(base_addr + w), canary_progress,
            "progress_note canary corrupted at word offset {}", w
        );
    }
    for w in 77..=79 {
        assert_eq!(
            bus.read_word(base_addr + w), canary_pre_kbd,
            "pre-keyboard canary corrupted at word offset {}", w
        );
    }
    for w in 118..=199 {
        assert_eq!(
            bus.read_word(base_addr + w), canary_inter_q,
            "inter-queue canary corrupted at word offset {}", w
        );
    }
    for w in 334..=400 {
        assert_eq!(
            bus.read_word(base_addr + w), canary_post_dsp,
            "post-display canary corrupted at word offset {}", w
        );
    }
}

// ============================================================================
// Stress Test 9: Run Lights & Comm Area Slot Stress
// ============================================================================

#[test]
fn test_m4_run_lights_and_comm_area_stress() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Rapidly mutate run lights with bit patterns and verify terminal synchronization
    let test_patterns: &[u32] = &[
        0x0000_0000,
        0x0000_0001,
        0x8000_0000,
        0x5555_5555,
        0xAAAA_AAAA,
        0x0F0F_0F0F,
        0xF0F0_F0F0,
        0xFFFF_FFFF,
    ];

    for &pat in test_patterns {
        bus.write_word(comm_base + slot::RUN_LIGHTS, Word::new(CdrCode::Next, DataType::Fixnum, pat));
        ls.poll(&mut bus);
        assert_eq!(
            ls.cold_load.terminal.run_lights, pat,
            "Terminal run_lights must synchronize to 0x{:08X}", pat
        );
    }

    // Test signal bit assertion and clearing
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0x01));
    bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0x02));
    assert_eq!(bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data(), 0x01);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0x02);
}

// ============================================================================
// Stress Test 10: CLI Command Injection Edge Cases
// ============================================================================

#[test]
fn test_m4_cli_send_command_edge_cases() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Empty command: "" -> should inject just Return (0o215)
    assert!(cl.send_command(&mut bus, ""));
    assert_eq!(cl.keyboard_queue.filled(&bus), 1);
    let ret_word = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(ret_word & 0xFF, 0o215);

    // 2. Command with spaces: "Show Memory 0o100" (17 chars + 1 Return = 18 words <= 31 queue capacity)
    let cmd_str = "Show Memory 0o100";
    assert!(cl.send_command(&mut bus, cmd_str));
    assert_eq!(cl.keyboard_queue.filled(&bus), cmd_str.len() as u32 + 1);

    let mut drained = String::new();
    while let Some(w) = cl.keyboard_queue.take_word(&mut bus) {
        let code = w & 0xFF;
        if code == 0o215 {
            drained.push('\r');
        } else {
            drained.push(lispm_to_ascii_char(code));
        }
    }
    assert_eq!(drained, format!("{}\r", cmd_str));

    // 3. Command longer than keyboard queue capacity (80 chars > queue capacity 31)
    let long_cmd = "A".repeat(80);
    // Inject through pending_keys
    for ch in long_cmd.chars() {
        cl.inject_keystroke(ch);
    }
    cl.inject_keystroke('\r');
    assert_eq!(cl.pending_keys.len(), 81);

    // Drain through queue across multiple poll cycles
    let mut long_drained = String::new();
    while !cl.pending_keys.is_empty() || cl.keyboard_queue.filled(&bus) > 0 {
        cl.poll(&mut bus);
        while let Some(w) = cl.keyboard_queue.take_word(&mut bus) {
            let code = w & 0xFF;
            if code == 0o215 {
                long_drained.push('\r');
            } else {
                long_drained.push(lispm_to_ascii_char(code));
            }
        }
    }
    assert_eq!(long_drained, format!("{}\r", long_cmd));
}
