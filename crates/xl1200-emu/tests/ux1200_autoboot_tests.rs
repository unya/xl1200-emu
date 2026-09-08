//! Sun-UX (Solstice UX1200) Autoboot Cold Load Command Execution Test Suite
//!
//! Modeled directly on authentic Sun-UX life-support tools (`autoboot.c`, `cold_x.c`, `life.h`, `embed.h`).
//!
//! Verifies:
//! 1. Display Output Queue Packet Decoding (opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12, legacy fallbacks,
//!    scrolling, lozenged text, bell actuation, line/window clearing).
//! 2. Keyboard Input Queue Injection & Translation (`clsoInputChar`, modifiers, `ASCIItoLispM`
//!    character translations, circular ring buffer mechanics, signal handshakes).
//! 3. Flow Control Gating State Machine (`fep_status == Running && !fep_busy && !fep_error && space > 0`).
//! 4. Automated Command Runner & Prompt Detection (`AutobootRunner`, `Show Status`, `Help`, `Hello`,
//!    Rubout editing, multi-command pipeline).
//! 5. Authentic Solstice UX1200 Firmware Progression (`solstice-device.prom` + `IFEP-Kernel` stepping).
//! 6. Anti-Cheating & Architectural Invariants Audit (AGENTS.md § 6 compliance).

use std::path::PathBuf;

use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    self, ascii_to_lispm_ux, cl_make_input_char_op, lispm_char, lispm_to_ascii_ux, make_input_char_packet,
    modifier, AutobootError, AutobootRunner, ColdLoadChannel, ColdLoadOpcode, DisplayPacket,
    InjectionStatus,
};
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, FepCommStatus, FEPStatus, ResetRequest,
    SystemType, COMM_ARCHITECTURE_VERSION, EMB_COMM_AREA_ADDRESS, MAGIC_IDENTIFIER_DBME,
};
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
// Section 1: Display Output Queue Packet Decoding
// ============================================================================

#[test]
fn test_display_packet_opcode_unpacking_and_decoding() {
    // 1. DrawChar (opcode 0000L / 0)
    let p_draw = DisplayPacket::decode((ColdLoadOpcode::DrawChar.to_u32() << 24) | 'X' as u32);
    assert_eq!(p_draw.opcode, ColdLoadOpcode::DrawChar);
    assert_eq!(p_draw.arg & 0xFF, 'X' as u32);

    // 2. SetCursorpos (opcode 0001L / 1): Y in <23:12>, X in <11:0>
    let p_pos = DisplayPacket::decode((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (16 << 12) | 32);
    assert_eq!(p_pos.opcode, ColdLoadOpcode::SetCursorpos);
    assert_eq!(p_pos.arg & 0xFFF, 32);
    assert_eq!((p_pos.arg >> 12) & 0xFFF, 16);

    // 3. ClearRestOfLine (opcode 0002L / 2)
    let p_crl = DisplayPacket::decode(ColdLoadOpcode::ClearRestOfLine.to_u32() << 24);
    assert_eq!(p_crl.opcode, ColdLoadOpcode::ClearRestOfLine);

    // 4. ClearRestOfWindow (opcode 0003L / 3)
    let p_crw = DisplayPacket::decode(ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24);
    assert_eq!(p_crw.opcode, ColdLoadOpcode::ClearRestOfWindow);

    // 5. DisplayLozengedString (opcode 0004L / 4): count in <23:0>
    let p_dls = DisplayPacket::decode((ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 12);
    assert_eq!(p_dls.opcode, ColdLoadOpcode::DisplayLozengedString);
    assert_eq!(p_dls.arg, 12);

    // 6. LozengedChar (opcode 0005L / 5)
    let p_loz = DisplayPacket::decode((ColdLoadOpcode::LozengedChar.to_u32() << 24) | 'A' as u32);
    assert_eq!(p_loz.opcode, ColdLoadOpcode::LozengedChar);
    assert_eq!(p_loz.arg & 0xFF, 'A' as u32);

    // 7. Beep (opcode 0012L / 10 decimal)
    let p_beep = DisplayPacket::decode(ColdLoadOpcode::Beep.to_u32() << 24);
    assert_eq!(p_beep.opcode, ColdLoadOpcode::Beep);

    // 8. Select (opcode 0013L / 11 decimal) & Deselect (opcode 0014L / 12 decimal)
    let p_sel = DisplayPacket::decode(ColdLoadOpcode::Select.to_u32() << 24);
    assert_eq!(p_sel.opcode, ColdLoadOpcode::Select);
    let p_desel = DisplayPacket::decode(ColdLoadOpcode::Deselect.to_u32() << 24);
    assert_eq!(p_desel.opcode, ColdLoadOpcode::Deselect);

    // 9. Legacy 16-bit shifted fallback
    let p_mid = DisplayPacket::decode(ColdLoadOpcode::Beep.to_u32() << 16);
    assert_eq!(p_mid.opcode, ColdLoadOpcode::Beep);

    // 10. Unknown opcode does not panic
    let p_unk = DisplayPacket::decode((0xFF << 24) | 0x1234);
    assert_eq!(p_unk.opcode, ColdLoadOpcode::Unknown(0xFF));
}

#[test]
fn test_display_draw_char_ascii_rendering_and_cursor() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let banner = "Symbolics UX1200";
    for ch in banner.chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }

    for (col, expected) in banner.chars().enumerate() {
        assert_eq!(
            cl.terminal.grid[0][col].ch, expected,
            "Grid cell at col {} must contain '{}'",
            col, expected
        );
    }
    assert_eq!(cl.terminal.cursor_x, 16);
    assert_eq!(cl.terminal.cursor_y, 0);
}

#[test]
fn test_display_draw_char_newline_and_scrolling_semantics() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Advance to right margin col 79
    cl.terminal.set_cursor(79, 0);
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('Z' as u32));
    assert_eq!(cl.terminal.cursor_x, 0, "Col 79 write must wrap to col 0");
    assert_eq!(cl.terminal.cursor_y, 1, "Col 79 write must wrap to row 1");

    // 2. Carriage return '\r' resets cursor_x without moving cursor_y
    cl.terminal.set_cursor(10, 1);
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('\r' as u32));
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 1);

    // 3. Newline '\n' moves to next row col 0
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('\n' as u32));
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 2);

    // 4. Symbolics Return 0o215 (\u{8d}) moves to next row col 0
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215);
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 3);

    // 5. Fill rows down to bottom row 23 and emit newline
    for row in 0..TERM_ROWS {
        cl.terminal.grid[row][0].ch = (b'0' + (row % 10) as u8) as char;
    }
    cl.terminal.set_cursor(0, TERM_ROWS - 1);
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('\n' as u32));

    // Vertical scroll up: former row 0 is gone, former row 1 is now at row 0
    assert_eq!(cl.terminal.grid[0][0].ch, '1');
    assert_eq!(cl.terminal.grid[TERM_ROWS - 1][0].ch, ' ');
    assert_eq!(cl.terminal.cursor_y, TERM_ROWS - 1);
}

#[test]
fn test_display_set_cursor_position_and_clamping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Origin (0, 0)
    cl.process_display_word(ColdLoadOpcode::SetCursorpos.to_u32() << 24);
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 0);

    // Center (raw_x = 320 -> col 40, raw_y = 192 -> row 12)
    let center_arg = (192 << 12) | 320;
    cl.process_display_word((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | center_arg);
    assert_eq!(cl.terminal.cursor_x, 40);
    assert_eq!(cl.terminal.cursor_y, 12);

    // Max valid (raw_x = 632 -> col 79, raw_y = 368 -> row 23)
    let max_arg = (368 << 12) | 632;
    cl.process_display_word((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | max_arg);
    assert_eq!(cl.terminal.cursor_x, 79);
    assert_eq!(cl.terminal.cursor_y, 23);

    // Overflow clamping (raw_x = 1000, raw_y = 800)
    let over_arg = (800 << 12) | 1000;
    cl.process_display_word((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | over_arg);
    assert_eq!(cl.terminal.cursor_x, 79);
    assert_eq!(cl.terminal.cursor_y, 23);

    // Full 12-bit mask clamp (0xFFF = 4095)
    let mask_arg = (0xFFF << 12) | 0xFFF;
    cl.process_display_word((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | mask_arg);
    assert_eq!(cl.terminal.cursor_x, 79);
    assert_eq!(cl.terminal.cursor_y, 23);
}

#[test]
fn test_display_clear_rest_of_line_isolation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Fill row 0 with 'X'
    for col in 0..TERM_COLS {
        cl.terminal.grid[0][col].ch = 'X';
    }
    // Fill row 1 with 'Y'
    for col in 0..TERM_COLS {
        cl.terminal.grid[1][col].ch = 'Y';
    }

    // Set cursor to col 35, row 0 and clear rest of line
    cl.terminal.set_cursor(35, 0);
    cl.process_display_word(ColdLoadOpcode::ClearRestOfLine.to_u32() << 24);

    for col in 0..35 {
        assert_eq!(cl.terminal.grid[0][col].ch, 'X');
    }
    for col in 35..TERM_COLS {
        assert_eq!(cl.terminal.grid[0][col].ch, ' ');
    }
    // Row 1 untouched
    for col in 0..TERM_COLS {
        assert_eq!(cl.terminal.grid[1][col].ch, 'Y');
    }
}

#[test]
fn test_display_clear_rest_of_window_isolation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    cl.terminal.set_run_lights(0xAAAA);

    // Fill rows 0..10 with 'A'
    for r in 0..10 {
        for c in 0..TERM_COLS {
            cl.terminal.grid[r][c].ch = 'A';
        }
    }

    // Cursor at row 4, col 20
    cl.terminal.set_cursor(20, 4);
    cl.process_display_word(ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24);

    // Rows 0..3 intact
    for r in 0..4 {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, 'A');
        }
    }
    // Row 4 cols 0..20 intact, 20..80 cleared
    for c in 0..20 {
        assert_eq!(cl.terminal.grid[4][c].ch, 'A');
    }
    for c in 20..TERM_COLS {
        assert_eq!(cl.terminal.grid[4][c].ch, ' ');
    }
    // Rows 5..24 completely blanked
    for r in 5..TERM_ROWS {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, ' ');
        }
    }
    // Run lights reset per cold_x.c:942
    assert_eq!(cl.terminal.run_lights, 0);
}

#[test]
fn test_display_lozenged_char_and_string_highlighting() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Direct lozenged char
    cl.process_display_word((ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('K' as u32));
    assert_eq!(cl.terminal.grid[0][0].ch, 'K');
    assert!(cl.terminal.grid[0][0].lozenged);
    assert!(cl.terminal.grid[0][0].inverse);
    assert_eq!(cl.terminal.cursor_x, 1);

    // 2. Lozenged string countdown via opcode 4
    cl.process_display_word((ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 3);
    assert_eq!(cl.lozenged_characters_left, 3);

    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('E' as u32));
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('R' as u32));
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('N' as u32));
    assert!(cl.terminal.grid[0][1].lozenged);
    assert!(cl.terminal.grid[0][2].lozenged);
    assert!(cl.terminal.grid[0][3].lozenged);
    assert_eq!(cl.lozenged_characters_left, 0);

    // 4th char is plain
    cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | ('!' as u32));
    assert!(!cl.terminal.grid[0][4].lozenged);
}

#[test]
fn test_display_beep_and_visual_bell() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    assert!(!cl.terminal.bell_active);
    assert_eq!(cl.beep_count, 0);

    cl.process_display_word(ColdLoadOpcode::Beep.to_u32() << 24);
    assert!(cl.terminal.bell_active);
    assert_eq!(cl.beep_count, 1);

    cl.terminal.bell_active = false;
    assert!(!cl.terminal.bell_active);
}

// ============================================================================
// Section 2: Keyboard Input Queue Injection & Translation
// ============================================================================

#[test]
fn test_keyboard_input_packet_structure() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    let char_code = 'Q' as u32;
    let mods = modifier::CONTROL | modifier::META;
    let packet = make_input_char_packet(char_code, mods);
    let packet_cl = cl_make_input_char_op(char_code, mods);
    assert_eq!(packet, packet_cl);

    assert_eq!((packet >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
    assert_eq!((packet >> 12) & 0xFFF, mods as u32);
    assert_eq!(packet & 0xFFF, char_code);

    assert!(cl.send_cold_load_key_with_modifiers(&mut bus, char_code, mods));
    let popped = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(popped, packet);
}

#[test]
fn test_keyboard_ascii_to_lispm_character_translation() {
    // Sun-UX canonical translations from symbolics_characters.h
    assert_eq!(ascii_to_lispm_ux('\n'), 0o215); // SK_Return (141)
    assert_eq!(ascii_to_lispm_ux('\r'), 0o212); // SK_Line (138)
    assert_eq!(ascii_to_lispm_ux('\x7f'), 0o207); // SK_Rubout (135)
    assert_eq!(ascii_to_lispm_ux('\x08'), 0o210); // SK_Backspace (136)
    assert_eq!(ascii_to_lispm_ux('\t'), 0o211); // SK_Tab (137)
    assert_eq!(ascii_to_lispm_ux('\x0c'), 0o214); // SK_Page (140)
    assert_eq!(ascii_to_lispm_ux('\x1b'), 0o237); // SK_Escape (159)
    assert_eq!(ascii_to_lispm_ux('A'), 0x41);
    assert_eq!(ascii_to_lispm_ux('0'), 0x30);
    assert_eq!(ascii_to_lispm_ux('€'), 0);

    // Reverse translation lispm_to_ascii_ux
    assert_eq!(lispm_to_ascii_ux(0o215), '\n');
    assert_eq!(lispm_to_ascii_ux(0o212), '\r');
    assert_eq!(lispm_to_ascii_ux(0o207), '\x7f');
    assert_eq!(lispm_to_ascii_ux(0o210), '\x08');
    assert_eq!(lispm_to_ascii_ux(0o211), '\t');
    assert_eq!(lispm_to_ascii_ux(0o214), '\x0c');
    assert_eq!(lispm_to_ascii_ux(0o237), '\x1b');
    assert_eq!(lispm_to_ascii_ux(0x41), 'A');
}

#[test]
fn test_keyboard_queue_circular_wrap_around_and_fifo_order() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Fill 25 elements
    for i in 0..25 {
        assert!(cl.send_key(&mut bus, i as u32));
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 25);

    // Drain 15 elements
    for i in 0..15 {
        let val = cl.keyboard_queue.take_word(&mut bus).unwrap();
        assert_eq!(val & 0xFFF, i as u32);
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 10);

    // Put 18 elements to trigger wrap-around of put_index across 32
    for i in 25..43 {
        assert!(cl.send_key(&mut bus, i as u32));
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 28);

    // Drain all remaining elements and verify strict FIFO order
    for i in 15..43 {
        let val = cl.keyboard_queue.take_word(&mut bus).unwrap();
        assert_eq!(val & 0xFFF, i as u32, "Mismatch at sequence element {}", i);
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
}

#[test]
fn test_keyboard_queue_backpressure_and_overflow_rejection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    let cap = cl.keyboard_queue.queue_size - 1; // 31
    for i in 0..cap {
        assert!(cl.send_key(&mut bus, i), "Write {} must succeed", i);
    }
    assert_eq!(cl.keyboard_queue.space(&bus), 0);

    // Over-capacity write fails
    let put_before = cl.keyboard_queue.put_index(&bus);
    assert!(!cl.send_key(&mut bus, 999));
    assert_eq!(cl.keyboard_queue.put_index(&bus), put_before);

    // Consuming 1 element restores capacity
    let first = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(first & 0xFFF, 0);
    assert_eq!(cl.keyboard_queue.space(&bus), 1);

    assert!(cl.send_key(&mut bus, 1000));
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
}

#[test]
fn test_keyboard_signal_assertion_on_empty_to_nonempty() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Inject first key into empty queue
    assert!(cl.send_char(&mut bus, 'a'));
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & ColdLoadInputSignal, 0, "ColdLoadInputSignal must be asserted");

    // Clear signal manually (simulating guest acknowledgment)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Inject second key into now non-empty queue: does not re-assert signal
    assert!(cl.send_char(&mut bus, 'b'));
    let sigs2 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sigs2 & ColdLoadInputSignal, 0, "Signal must not re-assert on non-empty queue");
}

// ============================================================================
// Section 3: Flow Control Gating State Machine
// ============================================================================

#[test]
fn test_flow_control_gating_fep_status_halted() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Set FEPStatus to Halted (255)
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Halted).to_u32()),
    );

    assert!(!cl.can_inject_input(&bus));
    assert_eq!(cl.send_char_gated(&mut bus, 'A'), InjectionStatus::GatedHalted);

    let mut runner = AutobootRunner::new(100);
    runner.queue_command("Show Status");
    assert_eq!(runner.step_input(&mut bus, &mut cl), Err(AutobootError::FepHalted));

    // Transition to Running unblocks
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );
    assert!(cl.can_inject_input(&bus));
    assert_eq!(cl.send_char_gated(&mut bus, 'B'), InjectionStatus::Delivered);
}

#[test]
fn test_flow_control_gating_fep_busy_flag() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Set FEP Running but Busy
    let mut st = FepCommStatus::new(FEPStatus::Running);
    st.busy = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));

    assert!(!cl.can_inject_input(&bus));
    assert_eq!(cl.send_char_gated(&mut bus, 'C'), InjectionStatus::GatedBusy);

    let mut runner = AutobootRunner::new(100);
    runner.queue_command("Help");
    assert_eq!(runner.step_input(&mut bus, &mut cl), Ok(false));
    assert_eq!(runner.busy_wait_cycles, 1);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Clear busy
    st.busy = false;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));
    assert!(cl.can_inject_input(&bus));
    assert_eq!(runner.step_input(&mut bus, &mut cl), Ok(true));
    assert!(cl.keyboard_queue.filled(&bus) > 0);
}

#[test]
fn test_flow_control_gating_fep_error_flag() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Set FEP Error flag
    let mut st = FepCommStatus::new(FEPStatus::Running);
    st.error = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));

    assert!(!cl.can_inject_input(&bus));
    assert_eq!(cl.send_char_gated(&mut bus, 'D'), InjectionStatus::GatedError);

    let mut runner = AutobootRunner::new(100);
    runner.queue_command("Hello");
    assert_eq!(runner.step_input(&mut bus, &mut cl), Err(AutobootError::FepError));
}

#[test]
fn test_flow_control_combined_truth_table() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let test_matrix = [
        // (status, busy, error, fill_queue, expected_can_inject)
        (FEPStatus::Running, false, false, false, true),
        (FEPStatus::Running, true,  false, false, false),
        (FEPStatus::Running, false, true,  false, false),
        (FEPStatus::Running, true,  true,  false, false),
        (FEPStatus::Halted,  false, false, false, false),
        (FEPStatus::Idle,    false, false, false, false),
        (FEPStatus::Running, false, false, true,  false), // queue full
    ];

    for (status, busy, error, fill_q, expected) in test_matrix {
        let mut st = FepCommStatus::new(status);
        st.busy = busy;
        st.error = error;
        bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));

        if fill_q {
            let cap = cl.keyboard_queue.queue_size - 1;
            for i in 0..cap {
                let _ = cl.send_key(&mut bus, i);
            }
        } else {
            cl.keyboard_queue.set_put_index(&mut bus, 0);
            cl.keyboard_queue.set_take_index(&mut bus, 0);
        }

        assert_eq!(
            cl.can_inject_input(&bus),
            expected,
            "Failed for status={:?}, busy={}, error={}, fill_q={}",
            status, busy, error, fill_q
        );
    }
}

// ============================================================================
// Section 4: Automated Command Runner & Prompt Detection
// ============================================================================

#[test]
fn test_prompt_detection_various_grid_positions() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    assert!(!cl.has_prompt("FEP> "));

    // Top row (0, 0)
    for ch in "FEP> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    assert!(cl.has_prompt("FEP> "));

    // Clear and place indented at (5, 8)
    cl.terminal.clear_all();
    cl.terminal.set_cursor(5, 8);
    for ch in "FEP> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    assert!(cl.has_prompt("FEP> "));

    // Negative matches
    assert!(!cl.has_prompt("Command: "));
    assert!(!cl.has_prompt("SPY> "));
}

#[test]
fn test_autoboot_runner_command_show_status() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial prompt
    for ch in "FEP> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));

    let mut runner = AutobootRunner::new(500);
    runner.queue_command("Show Status");
    assert!(runner.step_input(&mut bus, &mut cl).unwrap());

    // Verify command was queued into keyboard queue
    let mut received_cmd = String::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        let lispm = word & 0xFFF;
        received_cmd.push(lispm_to_ascii_ux(lispm));
    }
    assert_eq!(received_cmd, "Show Status\r");

    // Simulated FEP processes command, emits status text, and restores prompt
    let response = "Architecture: UX1200S\nMemory: 8MW\nState: Running\nFEP> ";
    for ch in response.chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }

    runner.poll_output(&mut bus, &mut cl);
    assert!(runner.transcript.contains("Architecture: UX1200S"));
    assert!(runner.transcript.contains("Memory: 8MW"));
    assert!(runner.has_prompt(&cl, "FEP> "));
}

#[test]
fn test_autoboot_runner_command_help() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    for ch in "FEP> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));

    let mut runner = AutobootRunner::new(500);
    runner.queue_command("Help");
    assert!(runner.step_input(&mut bus, &mut cl).unwrap());

    let catalog = "Resident Commands:\n  Show Status\n  Help\n  Hello\n  Set Boot Options\nFEP> ";
    for ch in catalog.chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }

    runner.poll_output(&mut bus, &mut cl);
    assert!(runner.transcript.contains("Resident Commands:"));
    assert!(runner.transcript.contains("Show Status"));
    assert!(runner.has_prompt(&cl, "FEP> "));
}

#[test]
fn test_autoboot_runner_command_hello() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    for ch in "FEP> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));

    let mut runner = AutobootRunner::new(500);
    runner.queue_command("Hello");
    assert!(runner.step_input(&mut bus, &mut cl).unwrap());

    let hello_out = "Booting Genera 8.3...\nLoading System...\n";
    for ch in hello_out.chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
    }
    // FEP transitions to IdleFEPStatus (1) when Lisp begins running
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Idle).to_u32()));

    runner.poll_output(&mut bus, &mut cl);
    assert!(runner.transcript.contains("Booting Genera 8.3..."));
    let final_status = cl.fep_status(&bus);
    assert_eq!(final_status, FEPStatus::Idle);
}

#[test]
fn test_autoboot_runner_keystroke_rubout_editing() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Host sends: 'S', 'h', 'o', 'e', Rubout (0x7f -> 0207), 'w', ' ', 'S', 't', 'a', 't', 'u', 's', \r
    let keystrokes = ['S', 'h', 'o', 'e', '\x7f', 'w', ' ', 'S', 't', 'a', 't', 'u', 's', '\r'];
    for &k in &keystrokes {
        let code = ascii_to_lispm_ux(k);
        assert!(cl.send_cold_load_key_with_modifiers(&mut bus, code, 0));
    }

    // Simulated guest rubout editor
    let mut line_buf = Vec::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        let lispm = word & 0xFFF;
        if lispm == lispm_char::SK_RUBOUT {
            line_buf.pop();
        } else if lispm == lispm_char::SK_LINE || lispm == lispm_char::SK_RETURN {
            break;
        } else {
            line_buf.push(lispm_to_ascii_ux(lispm));
        }
    }

    let final_cmd: String = line_buf.into_iter().collect();
    assert_eq!(final_cmd, "Show Status");
}

#[test]
fn test_autoboot_runner_multi_command_pipeline() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let commands = ["Show Status", "Help", "Hello"];
    let mut runner = AutobootRunner::new(500);

    for cmd in commands {
        // Ready prompt
        bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));
        for ch in "FEP> ".chars() {
            cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
        }

        runner.queue_command(cmd);
        assert!(runner.step_input(&mut bus, &mut cl).unwrap());

        // Drain keyboard queue on guest
        let mut read_cmd = String::new();
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            read_cmd.push(lispm_to_ascii_ux(word & 0xFFF));
        }
        assert_eq!(read_cmd, format!("{}\r", cmd));

        // Guest emits response
        let resp = format!("Executed: {}\n", cmd);
        for ch in resp.chars() {
            cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32));
        }
        runner.poll_output(&mut bus, &mut cl);
        assert!(runner.transcript.contains(&format!("Executed: {}", cmd)));
    }
}

// ============================================================================
// Section 5: Authentic Solstice UX1200 Firmware Progression
// ============================================================================

#[test]
fn test_authentic_solstice_firmware_cold_load_channel_setup() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load solstice-device.prom");
    assert_eq!(
        rom.word_count(),
        LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize,
        "Authentic Solstice PROM must be 18,464 words"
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

    // Verify EmbCommArea
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    assert_eq!(bus.read_word(comm_base + slot::IDENTIFIER).data(), MAGIC_IDENTIFIER_DBME);
    assert_eq!(bus.read_word(comm_base + slot::VERSION).data(), COMM_ARCHITECTURE_VERSION);
    assert_eq!(bus.read_word(comm_base + slot::SYSTEM_TYPE).data(), SystemType::UX1200S as u32);

    // Verify ColdLoadChannel header at 0o001012000
    let cl_base = Address(LifeSupportManager::COLD_LOAD_ADDR);
    assert_eq!(bus.read_word(cl_base + 0).data(), cold_load::EMB_COLD_LOAD_CHANNEL_TYPE);
    assert_eq!(ls.cold_load.keyboard_queue.base_addr, cl_base + 80);
    assert_eq!(ls.cold_load.display_queue.base_addr, cl_base + 200);
}

#[test]
fn test_authentic_solstice_firmware_cpu_boot_stepping() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load solstice-device.prom");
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

    // Initial PC at Solstice kernel entry in IFEP-Kernel (0o777553140)
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Step 12 authentic cycles through Truncate sequence
    for cycle in 1..=12 {
        let res = dbg.step_instruction();
        assert!(res.is_ok(), "Cycle {} execution failed: {:?}", cycle, res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 12);
    assert!(!dbg.cpu.state.halted);
    assert!(dbg.cpu.state.pc.address.0 >= 0o777400000, "PC must stay in valid firmware space");
}

#[test]
fn test_authentic_solstice_firmware_fep_status_readiness() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load solstice-device.prom");
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    // Initial status is Halted
    assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Halted);
    assert!(!ls.can_inject_input(&bus));

    // Bootloader issues FEPReset request (-1)
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
    ls.poll(&mut bus);

    // Status transitions to Running
    assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Running);
    assert!(ls.can_inject_input(&bus));
    assert!(ls.is_prompt_ready(&bus));
}

// ============================================================================
// Section 6: Anti-Cheating & Architectural Invariants Audit
// ============================================================================

#[test]
fn test_anti_cheating_audit_no_synthetic_code_in_boot_ranges() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Failed to load solstice-device.prom");
    let mut bus = SystemBus::new(rom);
    let _ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    // 1. Check Solstice PROM word 0 in ROM image: must be authentic "IFP " header
    assert_eq!(bus.rom.words()[0].data(), 0x49465020, "Bus PROM word 0 must be authentic 'IFP ' HeaderForward");

    // 2. Check kernel start at UX1200_KERNEL_RAM_START (0o777444040): must be authentic "IFP " header
    let kword0 = bus.read_word(Address(LifeSupportManager::UX1200_KERNEL_RAM_START));
    assert_eq!(kword0.data(), 0x49465020, "Kernel word 0 must be authentic 'IFP ' HeaderForward");

    // 3. Verify that entry vector 0o777553140 is NOT a synthetic infinite loop (e.g. 0o020000 or self-jump)
    let entry_word = bus.read_word(Address(0o777553140));
    assert_ne!(entry_word.data(), 0, "Entry word must not be zero");
    assert_ne!(entry_word.even_instruction().opcode, 0, "Opcode must not be NOP or HALT placeholder");
}

#[test]
fn test_anti_cheating_audit_no_hardcoded_prompt_injection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Terminal grid cells must be blank initially
    for r in 0..TERM_ROWS {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, ' ', "Grid must be empty initially");
        }
    }
    assert!(!cl.has_prompt("FEP> "));

    // Screen text is produced SOLELY through genuine process_display_word transactions
    let p = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('F' as u32);
    cl.process_display_word(p);
    assert_eq!(cl.terminal.grid[0][0].ch, 'F');
    assert_eq!(cl.accumulator.transcript(), "F");
}

#[test]
fn test_anti_cheating_audit_genuine_bus_transactions() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Keyboard queue base address is 0o1080 (0o1000 + 80)
    let kbd_base = Address(0o1000 + 80);

    // Queue header offsets:
    // [0]: element_size (4)
    // [1]: queue_size (32)
    // [2]: put_index (0)
    // [3]: take_index (0)
    // [4]: signal (-1)
    assert_eq!(bus.read_word(kbd_base + 0).data(), 4);
    assert_eq!(bus.read_word(kbd_base + 1).data(), 32);
    assert_eq!(bus.read_word(kbd_base + 2).data(), 0);
    assert_eq!(bus.read_word(kbd_base + 3).data(), 0);
    assert_eq!(bus.read_word(kbd_base + 4).signed_data(), -1);

    // Enqueue a key: verify put_index in physical bus memory increments truthfully
    assert!(cl.send_key(&mut bus, 0o123));
    assert_eq!(
        bus.read_word(kbd_base + 2).data(),
        1,
        "Physical bus memory put_index must be incremented to 1"
    );

    // Verify written data word at offset header (5 words) + 0 is the packet
    let packet = bus.read_word(kbd_base + 5).data();
    assert_eq!((packet >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
    assert_eq!(packet & 0xFFF, 0o123);

    // Take word: verify take_index in physical bus memory increments truthfully
    let popped = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(popped, packet);
    assert_eq!(
        bus.read_word(kbd_base + 3).data(),
        1,
        "Physical bus memory take_index must be incremented to 1"
    );
}
