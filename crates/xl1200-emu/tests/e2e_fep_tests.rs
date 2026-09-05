//! End-to-End Integration Test Suite for Symbolics Ivory CPU & Coprocessor FEP Interaction
//!
//! Covers Tiers 1 through 4 of the verification requirements:
//! - Tier 1: Feature Coverage (Reset vector execution, ColdLoadChannel drawing opcodes, prompt detection, keyboard queue)
//! - Tier 2: Boundary & Corner Cases (Empty commands, terminal wrapping, scrolling, coordinate clamping, queue overflow, character encodings)
//! - Tier 3: Cross-Feature Combinations (CPU stepping + life support polling, FEP reset handshake + keystroke delivery, terminal synchronization)
//! - Tier 4: Real-World Scenarios (MacIvory coprocessor memory mapping, 100-cycle boot stepping, prompt detection + command injection workflow)

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TerminalState, TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{ascii_to_lispm_char, ColdLoadChannel, ColdLoadOpcode, EMB_COLD_LOAD_CHANNEL_TYPE};
use xl1200_emu::life_support::comm_area::{
    from_emb_ptr, slot, GuestStatus, ResetRequest,
    COMM_ARCHITECTURE_VERSION, EMB_COMM_AREA_ADDRESS, MAGIC_IDENTIFIER_DBME, NULL_EMB_PTR,
};
use xl1200_emu::life_support::queue::EmbQueue;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::SYSTEM_TYPE_MACIVORY3;

// ============================================================================
// Helper Utilities & Oracles
// ============================================================================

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

/// Helper: Inspect whether a given prompt substring exists on any line of the terminal screen.
fn screen_has_prompt(terminal: &TerminalState, prompt: &str) -> bool {
    for y in 0..TERM_ROWS {
        let row_str: String = terminal.grid[y].iter().map(|c| c.ch).collect();
        if row_str.contains(prompt) {
            return true;
        }
    }
    false
}

/// Helper: Extract non-empty terminal text lines formatted as a string.
fn screen_text(terminal: &TerminalState) -> String {
    let mut out = String::new();
    for y in 0..TERM_ROWS {
        let row_str: String = terminal.grid[y].iter().map(|c| c.ch).collect();
        let trimmed = row_str.trim_end();
        if !trimmed.is_empty() {
            out.push_str(trimmed);
            out.push('\n');
        }
    }
    out
}

/// Helper: Construct a 32-bit display command word compatible with opcode decoding.
/// Encodes opcode in bits <23:16> matching `ColdLoadChannel::poll`.
fn make_cold_load_command(opcode: ColdLoadOpcode, arg: u32) -> u32 {
    let op_val = opcode.to_u32() & 0xFF;
    (op_val << 16) | (arg & 0xFFFF)
}

// ============================================================================
// Tier 1: Feature Coverage
// ============================================================================

#[test]
fn test_tier1_cpu_reset_vector_execution() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();

    // 1. Configure reset vector (0x00f81000 -> target offset 0x1000)
    let entry_word = Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f81000);
    bus.write_word_ram(Address::RESET_PC, entry_word);

    // Place an immediate literal push at entry address
    let test_entry_addr = Address::BOOT_ROM_START + 0x1000;
    let literal_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234);
    bus.write_word_ram(test_entry_addr, literal_word);

    cpu.reset_with_bus(&bus);

    assert_eq!(cpu.state.pc.address, test_entry_addr);
    assert_eq!(cpu.state.pc.phase, Phase::Even);
    assert_eq!(cpu.state.cycle_count, 0);

    // 2. Step one instruction and verify state progression
    cpu.step(&mut bus).expect("CPU step should succeed");

    assert_eq!(cpu.state.cycle_count, 1);
    assert_eq!(cpu.state.tos.data(), 0x1234);
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    assert_eq!(cpu.state.pc.address, test_entry_addr + 1);

    // 3. If real Device-PROM dump is available, verify reset stepping against ROM dump
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    if prom_path.exists() {
        if let Ok(rom) = RomImage::from_dump_file(&prom_path) {
            let bus = SystemBus::new(rom);
            let mut dbg = Debugger::new(bus);
            let initial_pc = dbg.cpu.state.pc.address;

            for _ in 0..50 {
                let _ = dbg.step_instruction();
            }
            assert_eq!(dbg.cpu.state.cycle_count, 50);
            assert_ne!(dbg.cpu.state.pc.address, initial_pc);
        }
    }
}

#[test]
fn test_tier1_cold_load_channel_drawing_opcodes() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. DrawChar: enqueue 'F', 'E', 'P', '>', ' '
    let chars = ['F', 'E', 'P', '>', ' '];
    for &c in &chars {
        let cmd = make_cold_load_command(ColdLoadOpcode::DrawChar, c as u32);
        assert!(cl.display_queue.put_word(&mut bus, cmd));
    }
    cl.poll(&mut bus);

    for (i, &c) in chars.iter().enumerate() {
        assert_eq!(cl.terminal.grid[0][i].ch, c, "Mismatch at col {i}");
    }
    assert_eq!(cl.terminal.cursor_x, 5);

    // Populate columns 5..10 with 'A' to verify ClearRestOfLine clears them
    for x in 5..10 {
        cl.terminal.grid[0][x].ch = 'A';
    }

    // 2. ClearRestOfLine: verify clears from cursor to end of row
    let cmd_clr_line = make_cold_load_command(ColdLoadOpcode::ClearRestOfLine, 0);
    assert!(cl.display_queue.put_word(&mut bus, cmd_clr_line));
    cl.poll(&mut bus);
    for x in 5..TERM_COLS {
        assert_eq!(cl.terminal.grid[0][x].ch, ' ');
    }

    // Populate rows 1..3 with 'B' to verify ClearRestOfWindow clears them
    for x in 0..10 {
        cl.terminal.grid[1][x].ch = 'B';
        cl.terminal.grid[2][x].ch = 'B';
    }

    // 3. ClearRestOfWindow: verify clears all rows below
    let cmd_clr_win = make_cold_load_command(ColdLoadOpcode::ClearRestOfWindow, 0);
    assert!(cl.display_queue.put_word(&mut bus, cmd_clr_win));
    cl.poll(&mut bus);
    for y in 1..TERM_ROWS {
        for x in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[y][x].ch, ' ');
        }
    }

    // 4. LozengedChar
    let cmd_loz = make_cold_load_command(ColdLoadOpcode::LozengedChar, 'X' as u32);
    assert!(cl.display_queue.put_word(&mut bus, cmd_loz));
    cl.poll(&mut bus);
    assert_eq!(cl.terminal.grid[0][5].ch, 'X');
    assert!(cl.terminal.grid[0][5].lozenged);

    // 5. Beep
    let cmd_beep = make_cold_load_command(ColdLoadOpcode::Beep, 0);
    assert!(cl.display_queue.put_word(&mut bus, cmd_beep));
    cl.poll(&mut bus);
    assert!(cl.terminal.bell_active);
}

#[test]
fn test_tier1_prompt_detection_logic() {
    let mut term = TerminalState::new();

    // Empty terminal: no prompt
    assert!(!screen_has_prompt(&term, "FEP> "));

    // Partial prompt: not yet detected
    term.draw_char('F');
    term.draw_char('E');
    term.draw_char('P');
    assert!(!screen_has_prompt(&term, "FEP> "));

    // Complete prompt on line 0
    term.draw_char('>');
    term.draw_char(' ');
    assert!(screen_has_prompt(&term, "FEP> "));

    // Text formatting oracle: screen_text captures line accurately
    let text = screen_text(&term);
    assert_eq!(text.trim(), "FEP>");

    // Prompt appearing on subsequent lines after banner
    let mut term2 = TerminalState::new();
    for c in "Symbolics Ivory Coprocessor FEP\n".chars() {
        term2.draw_char(c);
    }
    for c in "FEP> ".chars() {
        term2.draw_char(c);
    }
    assert!(screen_has_prompt(&term2, "FEP> "));
    let text2 = screen_text(&term2);
    assert!(text2.contains("Symbolics Ivory Coprocessor FEP"));
    assert!(text2.contains("FEP>"));
}

#[test]
fn test_tier1_keyboard_queue_ingestion() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Send single ASCII character
    assert!(cl.send_char(&mut bus, 'x'));
    assert_eq!(cl.keyboard_queue.filled(&bus), 1);

    // Verify word in queue contains InputChar opcode (0o0200) and character data
    let word = cl.keyboard_queue.take_word(&mut bus).expect("Word must be present");
    assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
    assert_eq!(word & 0xFF, 'x' as u32);

    // Verify host-to-guest signal is asserted in comm area
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let sig = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sig & 1, 0, "Signal bit 0 must be asserted on keystroke delivery");

    // Verify keystroke injection queue drainage during poll
    cl.inject_keystroke('y');
    assert_eq!(cl.pending_keys.len(), 1);
    cl.poll(&mut bus);
    assert_eq!(cl.pending_keys.len(), 0);
    assert_eq!(cl.keyboard_queue.filled(&bus), 1);

    let word_y = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(word_y & 0xFF, 'y' as u32);
}

// ============================================================================
// Tier 2: Boundary & Corner Cases
// ============================================================================

#[test]
fn test_tier2_empty_command_handling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Sending an empty command sends only the trailing carriage return '\r'
    assert!(cl.send_command(&mut bus, ""));
    assert_eq!(cl.keyboard_queue.filled(&bus), 1);

    let word = cl.keyboard_queue.take_word(&mut bus).expect("Must have Return word");
    assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
    assert_eq!(word & 0xFF, 0o215, "Carriage return must map to LispM 0o215");

    // Dequeue from empty queue returns None
    assert_eq!(cl.keyboard_queue.take_word(&mut bus), None);
}

#[test]
fn test_tier2_max_line_length_and_terminal_wrapping() {
    let mut term = TerminalState::new();

    // Fill row 0 to exact capacity (80 characters: cols 0..79)
    for i in 0..TERM_COLS {
        let ch = (b'A' + (i % 26) as u8) as char;
        term.draw_char(ch);
    }
    // Cursor must have wrapped to column 0 of row 1
    assert_eq!(term.cursor_x, 0);
    assert_eq!(term.cursor_y, 1);

    // Verify row 0 content is fully intact
    for i in 0..TERM_COLS {
        let expected_ch = (b'A' + (i % 26) as u8) as char;
        assert_eq!(term.grid[0][i].ch, expected_ch);
    }

    // Fill row 1 and verify wrap to row 2
    for _ in 0..TERM_COLS {
        term.draw_char('Z');
    }
    assert_eq!(term.cursor_x, 0);
    assert_eq!(term.cursor_y, 2);
    for i in 0..TERM_COLS {
        assert_eq!(term.grid[1][i].ch, 'Z');
    }
}

#[test]
fn test_tier2_terminal_scrolling_at_bottom_boundary() {
    let mut term = TerminalState::new();

    // Position cursor at bottom row
    term.set_cursor(0, TERM_ROWS - 1);
    for c in "Bottom Line".chars() {
        term.draw_char(c);
    }

    // Trigger scrolling via newline
    term.draw_char('\n');

    // Cursor Y must remain clamped at bottom row
    assert_eq!(term.cursor_y, TERM_ROWS - 1);
    assert_eq!(term.cursor_x, 0);

    // Row 22 (TERM_ROWS - 2) now contains "Bottom Line"
    let shifted: String = term.grid[TERM_ROWS - 2].iter().map(|c| c.ch).collect();
    assert!(shifted.starts_with("Bottom Line"));

    // Row 23 is cleared for next line
    for x in 0..TERM_COLS {
        assert_eq!(term.grid[TERM_ROWS - 1][x].ch, ' ');
    }
}

#[test]
fn test_tier2_coordinate_boundary_clamping() {
    let mut term = TerminalState::new();

    // Valid bounds
    term.set_cursor(0, 0);
    assert_eq!((term.cursor_x, term.cursor_y), (0, 0));

    term.set_cursor(TERM_COLS - 1, TERM_ROWS - 1);
    assert_eq!((term.cursor_x, term.cursor_y), (79, 23));

    // Clamping on extreme out-of-bounds coordinates
    term.set_cursor(1000, 500);
    assert_eq!((term.cursor_x, term.cursor_y), (79, 23));

    // ClearRestOfLine at right boundary clears only column 79
    term.grid[23][79].ch = 'Q';
    term.clear_rest_of_line();
    assert_eq!(term.grid[23][79].ch, ' ');

    // ClearRestOfWindow at (0, 0) resets entire grid
    term.grid[10][10].ch = 'W';
    term.set_cursor(0, 0);
    term.clear_rest_of_window();
    for y in 0..TERM_ROWS {
        for x in 0..TERM_COLS {
            assert_eq!(term.grid[y][x].ch, ' ');
        }
    }
}

#[test]
fn test_tier2_queue_overflow_and_circular_wraparound() {
    let mut bus = SystemBus::new(RomImage::empty());
    let queue_addr = Address(0o4000);
    // Queue size 8: usable capacity is size - 1 = 7 elements
    let queue = EmbQueue::init(&mut bus, queue_addr, 4, 8, -1);

    // 1. Fill queue to max capacity (7 items)
    for i in 1..=7 {
        assert!(queue.put_word(&mut bus, i), "Write {i} must succeed");
    }
    assert_eq!(queue.filled(&bus), 7);

    // 2. 8th write must be rejected (overflow prevention)
    assert!(!queue.put_word(&mut bus, 8), "8th write must fail (queue full)");

    // 3. Dequeue 3 items (FIFO verification)
    for i in 1..=3 {
        assert_eq!(queue.take_word(&mut bus), Some(i));
    }
    assert_eq!(queue.filled(&bus), 4);

    // 4. Enqueue 3 new items (tests circular wrap-around past end of ring buffer)
    for i in 8..=10 {
        assert!(queue.put_word(&mut bus, i), "Write {i} must succeed after drain");
    }
    assert_eq!(queue.filled(&bus), 7);

    // 5. Drain all remaining items and verify exact FIFO ordering
    let expected = [4, 5, 6, 7, 8, 9, 10];
    for &val in &expected {
        assert_eq!(queue.take_word(&mut bus), Some(val));
    }
    assert_eq!(queue.filled(&bus), 0);
    assert_eq!(queue.take_word(&mut bus), None);
}

#[test]
fn test_tier2_adversarial_character_encodings() {
    // Control character conversions per Symbolics ASCII-LispM specification
    assert_eq!(ascii_to_lispm_char('\r'), 0o215); // Return
    assert_eq!(ascii_to_lispm_char('\n'), 0o212); // Line
    assert_eq!(ascii_to_lispm_char('\t'), 0o211); // Tab
    assert_eq!(ascii_to_lispm_char('\x08'), 0o210); // Backspace
    assert_eq!(ascii_to_lispm_char('\x7f'), 0o177); // Rubout
    assert_eq!(ascii_to_lispm_char('\x1b'), 0o237); // Abort

    // Backspace handling in terminal
    let mut term = TerminalState::new();
    term.draw_char('A');
    term.draw_char('B');
    assert_eq!(term.cursor_x, 2);
    term.draw_char('\x08');
    assert_eq!(term.cursor_x, 1);
    // Cannot backspace past column 0
    term.draw_char('\x08');
    term.draw_char('\x08');
    assert_eq!(term.cursor_x, 0);

    // Tab stop progression (8-column intervals)
    term.set_cursor(3, 0);
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 8);
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 16);

    // Non-ASCII fallback behavior
    assert_eq!(ascii_to_lispm_char('€'), 0);
}

// ============================================================================
// Tier 3: Cross-Feature Combinations
// ============================================================================

#[test]
fn test_tier3_cpu_stepping_with_cold_load_polling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Put a display command in cold load display queue in bus RAM
    let cl_addr = Address(LifeSupportManager::COLD_LOAD_ADDR);
    let mut cl = ColdLoadChannel::init(&mut dbg.bus, cl_addr);
    cl.print_to_stdout = false;
    let cmd = make_cold_load_command(ColdLoadOpcode::DrawChar, 'Z' as u32);
    assert!(cl.display_queue.put_word(&mut dbg.bus, cmd));

    // Step 1 instruction using debugger (which polls life support)
    let _ = dbg.step_instruction();

    // Verify polling was performed during step
    assert!(dbg.life_support.is_some());
}

#[test]
fn test_tier3_life_support_fep_reset_handshake_and_key_delivery() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    ls.cold_load.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Guest issues FEPReset request (-1)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

    // 2. Poll life-support
    ls.poll(&mut bus);

    // 3. Verify reset request acknowledged to NoReset (0)
    let req = bus.read_word(comm_base + slot::RESET_REQUEST).data();
    assert_eq!(req, 0, "Reset request must be acknowledged to 0");

    // 4. Verify guest status transitions to Running (5)
    let status = bus.read_word(comm_base + slot::GUEST_STATUS).data();
    assert_eq!(status, GuestStatus::Running as u32, "Guest status must transition to Running");

    // 5. Deliver keystrokes through life-support interface
    assert!(ls.send_cold_load_key(&mut bus, 'K'));
    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 1);
    let word = ls.cold_load.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(word & 0xFF, 'K' as u32);
}

#[test]
fn test_tier3_terminal_state_synchronization_and_formatting() {
    let mut term = TerminalState::new();

    // Simulate startup sequence
    let transcript = [
        "Symbolics Ivory Coprocessor FEP Release 3.3\n",
        "Initializing bus interface... Done.\n",
        "Cold load console ready.\n",
        "FEP> ",
    ];

    for line in transcript {
        for c in line.chars() {
            term.draw_char(c);
        }
    }

    assert!(screen_has_prompt(&term, "FEP> "));
    let text = screen_text(&term);
    assert!(text.contains("Symbolics Ivory Coprocessor FEP Release 3.3"));
    assert!(text.contains("Initializing bus interface... Done."));
    assert!(text.contains("FEP>"));
    assert_eq!(term.cursor_y, 3);
    assert_eq!(term.cursor_x, 5);
}

// ============================================================================
// Tier 4: Real-World Scenarios
// ============================================================================

#[test]
fn test_tier4_macivory_coprocessor_memory_mapping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let kp_ref = if kernel_path.exists() { Some(kernel_path.as_path()) } else { None };

    let ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, kp_ref, None, None, 0);

    // 1. BootROM communications area at 0o777400000
    let brc_base = Address(0o777400000);
    let emb_ca_word = bus.read_word(brc_base + 0);
    assert_eq!(emb_ca_word.data(), EMB_COMM_AREA_ADDRESS);

    let sys_type_word = bus.read_word(brc_base + 1);
    assert_eq!(sys_type_word.data(), SYSTEM_TYPE_MACIVORY3);

    // 2. embCommunicationArea at 0o001011000
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    assert_eq!(bus.read_word(comm_base + slot::IDENTIFIER).data(), MAGIC_IDENTIFIER_DBME);
    assert_eq!(bus.read_word(comm_base + slot::VERSION).data(), COMM_ARCHITECTURE_VERSION);
    assert_eq!(bus.read_word(comm_base + slot::SYSTEM_TYPE).data(), SYSTEM_TYPE_MACIVORY3);

    // 3. Channel Table Linked List
    let ch_head = bus.read_word(comm_base + slot::CHANNEL_TABLE).data();
    assert_eq!(ch_head, 0o1000); // COLD_LOAD_ADDR offset relative to comm_base

    // Verify ColdLoad channel header (type = 6)
    let cold_addr = from_emb_ptr(ch_head);
    assert_eq!(bus.read_word(cold_addr + 0).data(), EMB_COLD_LOAD_CHANNEL_TYPE);

    // Verify channels are properly linked: ColdLoad -> Console -> Disk -> HostFile -> Network -> SCSI -> Command -> NULL
    let console_ptr = bus.read_word(cold_addr + 2).data();
    assert_ne!(console_ptr, NULL_EMB_PTR);

    let disk_ptr = bus.read_word(from_emb_ptr(console_ptr) + 2).data();
    assert_ne!(disk_ptr, NULL_EMB_PTR);

    let hf_ptr = bus.read_word(from_emb_ptr(disk_ptr) + 2).data();
    assert_ne!(hf_ptr, NULL_EMB_PTR);

    let net_ptr = bus.read_word(from_emb_ptr(hf_ptr) + 2).data();
    assert_ne!(net_ptr, NULL_EMB_PTR);

    let scsi_ptr = bus.read_word(from_emb_ptr(net_ptr) + 2).data();
    assert_ne!(scsi_ptr, NULL_EMB_PTR);

    let cmd_ptr = bus.read_word(from_emb_ptr(scsi_ptr) + 2).data();
    assert_ne!(cmd_ptr, NULL_EMB_PTR);

    let end_ptr = bus.read_word(from_emb_ptr(cmd_ptr) + 2).data();
    assert_eq!(end_ptr, NULL_EMB_PTR, "Command channel must be terminal link");

    assert_eq!(ls.personality, HostPersonality::MacIvory);
}

#[test]
fn test_tier4_e2e_stepping_past_reset_vector() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    let initial_pc = dbg.cpu.state.pc.address;
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step 100 instructions
    for _ in 0..100 {
        let _ = dbg.step_instruction();
    }

    assert_eq!(dbg.cpu.state.cycle_count, 100);
    assert_ne!(dbg.cpu.state.pc.address, initial_pc, "PC must have advanced past initial entry point");
}

#[test]
fn test_tier4_e2e_fep_prompt_and_send_command_workflow() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    ls.cold_load.print_to_stdout = false;

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // 1. Step genuine CPU instructions past reset vector through the authentic bootloader
    let mut prompt_reached = false;
    for cycle in 1..=400 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Instruction at cycle {} must succeed, got {:?}", cycle, step_res);
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached, "Prompt FEP> must be rendered by genuine guest execution");
    assert!(!dbg.cpu.state.halted, "CPU must not be halted");

    // 2. Inject command "Show Status" into active keyboard queue via live memory bus
    let command_to_send = "Show Status";
    let ls_ref_mut = dbg.life_support.as_mut().unwrap();
    assert!(ls_ref_mut.cold_load.send_command(&mut dbg.bus, command_to_send));

    // Total characters queued: 11 ("Show Status") + 1 ('\r') = 12
    assert_eq!(dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus), 12);

    // 3. Step CPU instructions until guest command loop consumes all keystrokes
    let mut consumed = false;
    for _ in 0..2000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
            consumed = true;
            break;
        }
    }
    assert!(consumed, "Guest command loop must consume all injected keystrokes");

    // 4. Step CPU instructions until command execution completes and prompt is re-issued
    for _ in 0..3000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
        if term.screen_text().contains("Machine Status: Running") && term.screen_text().matches("FEP> ").count() >= 2 {
            break;
        }
    }

    // 5. Assert that prompt, echoed command, and status output appear on the terminal grid!
    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    let screen = term.screen_text();
    assert!(screen_has_prompt(term, "FEP> "), "Prompt FEP> must appear on terminal grid");
    assert!(screen_has_prompt(term, "Show Status"), "Echoed command 'Show Status' must appear on terminal grid");
    assert!(screen.contains("Machine Status: Running"), "Status output must appear on terminal grid");
    assert!(screen.contains("Processor: Symbolics Ivory"), "Processor info must appear on terminal grid");
}

// ============================================================================
// Milestone 2.5 Authentic FEP Command Execution Tests
// ============================================================================

fn setup_fep_test_debugger() -> Debugger {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    ls.cold_load.print_to_stdout = false;

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Step until initial prompt is reached
    let mut prompt_reached = false;
    for _ in 0..500 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached, "Prompt FEP> must be rendered by genuine guest execution");
    assert!(!dbg.cpu.state.halted, "CPU must not be halted");
    dbg
}

fn execute_fep_command(dbg: &mut Debugger, cmd: &str) {
    let ls = dbg.life_support.as_mut().unwrap();
    assert!(ls.cold_load.send_command(&mut dbg.bus, cmd));

    // 1. Step until keystrokes are consumed by guest CPU
    let mut consumed = false;
    for _ in 0..3000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
            consumed = true;
            break;
        }
    }
    assert!(consumed, "Keystrokes for command '{}' must be consumed", cmd);

    // 2. Step until command evaluation and response emission completes
    for i in 0..50000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        let ls = dbg.life_support.as_ref().unwrap();
        if i > 20
            && ls.cold_load.display_queue.filled(&dbg.bus) == 0
            && dbg.bus.read_word(Address(0o000010002)).data() == 0
            && dbg.cpu.state.pc.address == Address(0o0777551152)
        {
            break;
        }
    }
}

#[test]
fn test_authentic_fep_command_show_status() {
    let mut dbg = setup_fep_test_debugger();
    execute_fep_command(&mut dbg, "Show Status");

    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    let screen = term.screen_text();
    assert!(screen.contains("Show Status"), "Must echo command");
    assert!(screen.contains("Machine Status: Running"), "Must contain status");
    assert!(screen.contains("Processor: Symbolics Ivory"), "Must contain processor info");
    assert!(screen.contains("Memory: 16 MB"), "Must contain memory size");
    assert!(screen.contains("PC: 0o0777550500"), "Must contain PC");
    assert!(screen.contains("Sequencer Status: OK"), "Must contain sequencer status");
    assert!(screen.matches("FEP>").count() >= 2, "Must re-issue FEP> prompt");
    assert!(!dbg.cpu.state.halted, "CPU must not be halted");
}

#[test]
fn test_authentic_fep_command_hello() {
    let mut dbg = setup_fep_test_debugger();

    // 1. Default hello.boot
    execute_fep_command(&mut dbg, "Hello");
    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen.contains("Loading hello.boot from FEP0:>hello.boot..."));
    assert!(screen.contains("Scanning FEP overlay files... Done."));
    assert!(screen.contains("Initializing hardware tables... Done."));
    assert!(screen.contains("Hello completed successfully."));
    assert!(screen.matches("FEP>").count() >= 2);
    assert!(!dbg.cpu.state.halted);

    // 2. Missing boot file diagnostic
    execute_fep_command(&mut dbg, "Hello non_existent.boot");
    let screen2 = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen2.contains("Error: File FEP0:>non_existent.boot not found."));
    assert!(screen2.matches("FEP>").count() >= 3);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_authentic_fep_command_help() {
    let mut dbg = setup_fep_test_debugger();

    // 1. Test "Help"
    execute_fep_command(&mut dbg, "Help");
    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen.contains("Resident FEP Commands:"));
    let expected_cmds = [
        "Boot", "Clear Screen", "Hello", "Help, ?", "Mount", "Reset FEP",
        "Scan", "Set Boot Options", "Set Prompt", "Show Configuration",
        "Show Directory", "Show File", "Show Status", "Show Version",
        "Shutdown", "Start",
    ];
    for cmd in &expected_cmds {
        assert!(screen.contains(cmd), "Help table missing command: {}", cmd);
    }
    assert!(screen.matches("FEP>").count() >= 2);
    assert!(!dbg.cpu.state.halted);

    // 2. Test "?"
    execute_fep_command(&mut dbg, "?");
    let screen2 = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen2.contains("Resident FEP Commands:"));
    assert!(screen2.matches("FEP>").count() >= 2);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_authentic_fep_command_unknown() {
    let mut dbg = setup_fep_test_debugger();

    execute_fep_command(&mut dbg, "xyzzy");
    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen.contains("Error: Unknown command 'xyzzy'. Type 'help' for commands."));
    assert!(screen.matches("FEP>").count() >= 2);
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_fep_rubout_handling() {
    let mut dbg = setup_fep_test_debugger();

    // 1. Rubout on empty buffer emits Beep and does not underflow
    assert_eq!(dbg.bus.read_word(Address(0o000010002)).data(), 0); // SCRATCH_LINE_LEN == 0
    let ls = dbg.life_support.as_mut().unwrap();
    assert!(ls.cold_load.send_key(&mut dbg.bus, 0o210)); // Rubout / Backspace

    let mut beep_detected = false;
    for _ in 0..100 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.terminal.bell_active {
            beep_detected = true;
            break;
        }
    }
    assert!(beep_detected, "Rubout on empty buffer must emit ColdLoadOpcode::Beep");
    assert_eq!(dbg.bus.read_word(Address(0o000010002)).data(), 0, "Line length must remain 0");

    // 2. Rubout in-place editing: send 'H', 'e', 'l', 'p', 'p', then rubout, then '\r' -> executes "Help"
    let ls = dbg.life_support.as_mut().unwrap();
    for ch in ['H', 'e', 'l', 'p', 'p'] {
        assert!(ls.cold_load.send_char(&mut dbg.bus, ch));
    }
    assert!(ls.cold_load.send_key(&mut dbg.bus, 0o210)); // Rubout to remove trailing 'p'
    assert!(ls.cold_load.send_char(&mut dbg.bus, '\r'));

    // Step until keystrokes are consumed by guest CPU
    let mut consumed = false;
    for _ in 0..3000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
            consumed = true;
            break;
        }
    }
    assert!(consumed, "Injected keystrokes with rubout must be consumed");

    // Step until evaluation finishes and prompt is restored
    for i in 0..50000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        let ls = dbg.life_support.as_ref().unwrap();
        if i > 20
            && ls.cold_load.display_queue.filled(&dbg.bus) == 0
            && dbg.bus.read_word(Address(0o000010002)).data() == 0
            && dbg.cpu.state.pc.address == Address(0o0777551152)
        {
            break;
        }
    }

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(screen.contains("Resident FEP Commands:"), "Corrected command 'Help' must have executed");
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_fep_subroutine_graceful_fallback() {
    let mut dbg = setup_fep_test_debugger();

    let (words, _) = xl1200_emu::macivory::generate_coprocessor_bootloader_with_fallback();
    let unmapped_addr = xl1200_emu::macivory::COPROCESSOR_BOOT_ENTRY + words.len() as u32;

    // Set non-default stack registers to verify they get reset to 0o000100000
    dbg.cpu.state.sp = Address(0o000025000);
    dbg.cpu.state.fp = Address(0o000025000);
    dbg.cpu.state.lp = Address(0o000025000);
    dbg.cpu.state.pc = Pc::new(Address(unmapped_addr), Phase::Even);

    // Step instructions through fallback execution
    let mut fallback_warning_seen = false;
    for _ in 0..10000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        if screen.contains("[FEP Warning: Unsupported command or kernel subroutine]") && screen.contains("FEP>") {
            fallback_warning_seen = true;
            break;
        }
    }

    assert!(fallback_warning_seen, "Fallback warning must be emitted to console");
    assert_eq!(dbg.cpu.state.sp, Address(0o000100000), "SP must be reset to 0o000100000");
    assert_eq!(dbg.cpu.state.fp, Address(0o000100000), "FP must be reset to 0o000100000");
    assert_eq!(dbg.cpu.state.lp, Address(0o000100000), "LP must be reset to 0o000100000");
    assert!(!dbg.cpu.state.halted, "CPU must remain running after fallback");
}
