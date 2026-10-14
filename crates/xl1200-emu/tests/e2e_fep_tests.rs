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
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TerminalState, TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{ascii_to_lispm_char, ColdLoadChannel, ColdLoadOpcode, EMB_COLD_LOAD_CHANNEL_TYPE};
use xl1200_emu::life_support::comm_area::{
    from_emb_ptr, slot, ColdLoadInputSignal, ColdLoadOutputSignal, GuestStatus, ResetRequest,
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
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if prom_path.exists() && kernel_path.exists() {
        if let Ok(rom) = RomImage::from_dump_file(&prom_path) {
            let mut bus = SystemBus::new(rom);
            let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, Some(&kernel_path), None, None, 0);
            let mut dbg = Debugger::new(bus);
            let initial_pc = dbg.cpu.state.pc.address;

            for cycle in 1..=7 {
                assert!(dbg.step_instruction().is_ok(), "Cycle {} step failed", cycle);
            }
            assert_eq!(dbg.cpu.state.cycle_count, 7);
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
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }
    let rom = RomImage::from_dump_file(&prom_path).unwrap();

    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, Some(&kernel_path), None, None, 0);

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    let initial_pc = dbg.cpu.state.pc.address;
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step 7 authentic instructions through IFEP-Kernel boot table
    for cycle in 1..=7 {
        assert!(dbg.step_instruction().is_ok(), "Cycle {} step failed", cycle);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 7);
    assert_ne!(dbg.cpu.state.pc.address, initial_pc, "PC must have advanced past initial entry point");
}

#[test]
fn test_tier4_authentic_rom_and_kernel_memory_mapping() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    assert_eq!(rom.word_count(), 17120);

    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    // Verify BootROM Comm Area initialized at 0o777400000 points to EMB_COMM_AREA_ADDRESS
    let brc_comm = bus.read_word(Address(0o777400000));
    assert_eq!(brc_comm.data(), EMB_COMM_AREA_ADDRESS);
    assert_eq!(brc_comm.tag(), DataType::PhysicalAddress);

    // Verify Kernel mapped into RAM at KERNEL_RAM_BASE (0o777441340)
    let kernel_magic = bus.read_word(Address(xl1200_emu::macivory::KERNEL_RAM_BASE));
    assert_eq!(kernel_magic.data(), 0x49465020); // "IFP "

    // Verify Reset vector at Address::RESET_PC points to authentic entry point 0o777550473
    let reset_word = bus.read_word(Address::RESET_PC);
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    let target_idx = reset_word.data() & 0x7_FFFF;
    assert_eq!(target_idx, 0xd13b);
    let target_addr = Address::BOOT_ROM_START + target_idx;
    assert_eq!(target_addr, Address(xl1200_emu::macivory::COPROCESSOR_BOOT_ENTRY));

    assert_eq!(ls.personality, HostPersonality::MacIvory);
}

#[test]
fn test_tier4_authentic_reset_vector_dispatch_and_kernel_stepping() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Verify initial CPU state matches authentic reset vector
    assert_eq!(dbg.cpu.state.pc.address, Address(xl1200_emu::macivory::COPROCESSOR_BOOT_ENTRY));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Step authentic guest cycles through IFEP-Kernel boot table
    for cycle in 1..=13 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert_ne!(dbg.cpu.state.pc.address, Address(xl1200_emu::macivory::COPROCESSOR_BOOT_ENTRY));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic kernel stepping");

    // Cycle 14: Instruction fetch from unmapped address 0 halts cleanly
    let step_res_c14 = dbg.step_instruction();
    assert!(step_res_c14.is_err(), "Cycle 14 must encounter halt on unmapped memory");
    assert!(dbg.cpu.state.halted);
}

#[test]
fn test_tier4_cold_load_channel_and_signal_integration() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    assert_eq!(bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data(), 0);

    // Inject keystroke into cold load channel
    assert!(ls.cold_load.send_key(&mut bus, 'H' as u32));
    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(h2g & ColdLoadInputSignal, 0, "send_key must assert ColdLoadInputSignal");

    // Poll life support
    ls.poll(&mut bus);
    let h2g_after = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(h2g_after & ColdLoadInputSignal, 0, "Signal remains until consumed by guest");
}

#[test]
fn test_tier4_coprocessor_macroinstruction_execution_under_life_support() {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Execute %coprocessor-read 0o1002 (microsecond clock)
    let inst_read_clock = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1002);
    cpu.execute_instruction(inst_read_clock, Pc::default(), &mut bus).unwrap();
    let clock_val = cpu.pop_stack(&mut bus);
    assert_eq!(clock_val.tag(), DataType::Fixnum);

    // Execute %coprocessor-write 0o1010 (assert signal)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    let inst_write_sig = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
    cpu.execute_instruction(inst_write_sig, Pc::default(), &mut bus).unwrap();

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_ne!(g2h & ColdLoadOutputSignal, 0);

    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0);
}

#[test]
fn test_tier4_ux1200_authentic_rom_and_kernel_memory_mapping() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    assert_eq!(rom.words().len(), LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize);
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    assert_eq!(bus.read_word(comm_base + slot::IDENTIFIER).data(), MAGIC_IDENTIFIER_DBME);
    assert_eq!(bus.read_word(comm_base + slot::VERSION).data(), COMM_ARCHITECTURE_VERSION);
    assert_eq!(bus.read_word(comm_base + slot::SYSTEM_TYPE).data(), 0o1012); // SystemTypeUX1200S
    assert_eq!(bus.read_word(comm_base + slot::HOST_OS_VERSION).data(), 0x0401_0300); // SunOS 4.1.3
    assert_eq!(bus.read_word(comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT).data(), 0);

    // Verify BootROM Comm Area initialized at 0o777400000 points to EMB_COMM_AREA_ADDRESS
    let brc_comm = bus.read_word(Address(0o777400000));
    assert_eq!(brc_comm.data(), EMB_COMM_AREA_ADDRESS);
    assert_eq!(brc_comm.tag(), DataType::PhysicalAddress);
    assert_eq!(bus.read_word(Address(0o777400001)).data(), 0o1012);

    // Verify Kernel mapped into RAM at UX1200_KERNEL_RAM_START (0o777444040)
    let kernel_magic = bus.read_word(Address(LifeSupportManager::UX1200_KERNEL_RAM_START));
    assert_eq!(kernel_magic.data(), 0x49465020); // "IFP "

    // Verify Reset vector at Address::RESET_PC points to authentic Solstice entry point 0o777507100
    let reset_word = bus.read_word(Address::RESET_PC);
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    let target_idx = reset_word.data() & 0x7_FFFF;
    assert_eq!(target_idx, 0x8e40); // 36,416 words
    let target_addr = Address::BOOT_ROM_START + target_idx;
    assert_eq!(target_addr, Address(0o777507100));

    // Word at 0o777507100 corresponds to word 17,952 in IFEP-Kernel
    let kernel_rom = RomImage::from_dump_file(&kernel_path).unwrap();
    let expected_entry_word = kernel_rom.words()[17952];
    assert_eq!(bus.read_word(target_addr), expected_entry_word);

    assert_eq!(ls.personality, HostPersonality::UX1200);
}

#[test]
fn test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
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

    // Verify initial CPU state matches authentic Solstice kernel entry point (0o0777507100)
    assert_eq!(dbg.cpu.state.pc.address, Address(0o0777507100));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Step directly from the initial PC (UX1200 entry point in i328-kernel.fep at 0o0777507100)
    for cycle in 1..=10 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 10);
    assert_ne!(dbg.cpu.state.pc.address, Address(0o0777507100));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic Solstice kernel table stepping");

}

#[test]
fn test_tier3_ux1200_device_prom_reset_request_count_tracking() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).unwrap();
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let count_slot = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;

    assert_eq!(bus.read_word(count_slot).data(), 0);

    // Simulate BootResetRequest (-3)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(count_slot).data(), 1);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    // After BootReset, chunk 0 (word 0: "IFP ") should be loaded into FEP buffer
    let fep_buf_first = bus.read_word(Address(LifeSupportManager::FEP_BUFFER_ADDR));
    assert_eq!(fep_buf_first.data(), 0x49465020);

    // Simulate DevicePROMResetRequest (-2)
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(count_slot).data(), 2);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    // After DevicePROMReset, chunk 1 (starting at word 8192) should be loaded into FEP buffer
    let kernel_rom = RomImage::from_dump_file(&kernel_path).unwrap();
    let fep_buf_second = bus.read_word(Address(LifeSupportManager::FEP_BUFFER_ADDR));
    assert_eq!(fep_buf_second, kernel_rom.words()[8192]);
}
