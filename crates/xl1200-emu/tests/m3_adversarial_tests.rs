//! Adversarial Challenger Test Suite for Milestone 3
//! (Cold Load Console Drawing & Keyboard Queue Interaction)
//!
//! Evaluates coordinate bounds, opcode shifts, character translations,
//! prompt detection edge cases, queue saturation/recovery, and life-support signals.

use ivory_core::address::Address;
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::gui::terminal::{TerminalState, FONT_HEIGHT, FONT_WIDTH, TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    ascii_to_lispm_char, lispm_to_ascii_char, ColdLoadChannel, ColdLoadOpcode,
    COLD_LOAD_COLS, COLD_LOAD_DISPLAY_HEIGHT, COLD_LOAD_DISPLAY_WIDTH,
    COLD_LOAD_ROWS, EMB_COLD_LOAD_CHANNEL_TYPE,
};
use xl1200_emu::life_support::comm_area::{slot, to_emb_ptr, EMB_COMM_AREA_ADDRESS};

// ============================================================================
// 1. Coordinate Bounds & Unpacking Stress Tests
// ============================================================================

#[test]
fn test_adversarial_coordinate_bounds_and_clamping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Test 1: Exact window boundary (raw_x = 640, raw_y = 384)
    // In cell coordinates: 640 / 8 = 80, 384 / 16 = 24.
    // Must clamp to max column 79 and max row 23 without panic or out-of-bounds indexing.
    let cmd_boundary = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (384 << 12) | 640;
    cl.process_display_word(cmd_boundary);
    assert_eq!(cl.terminal.cursor_x, 79, "raw_x = 640 must clamp to 79");
    assert_eq!(cl.terminal.cursor_y, 23, "raw_y = 384 must clamp to 23");

    // Test 2: Far beyond window boundary (raw_x = 4095, raw_y = 4095, max 12-bit values)
    let cmd_overflow = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (0xFFF << 12) | 0xFFF;
    cl.process_display_word(cmd_overflow);
    assert_eq!(cl.terminal.cursor_x, 79, "raw_x = 4095 must clamp to 79");
    assert_eq!(cl.terminal.cursor_y, 23, "raw_y = 4095 must clamp to 23");

    // Test 3: Origin (0, 0)
    let cmd_origin = ColdLoadOpcode::SetCursorpos.to_u32() << 24;
    cl.process_display_word(cmd_origin);
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 0);

    // Test 4: Single-cell boundaries: (639, 383) -> (79, 23)
    let cmd_last_valid = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (383 << 12) | 639;
    cl.process_display_word(cmd_last_valid);
    assert_eq!(cl.terminal.cursor_x, 79);
    assert_eq!(cl.terminal.cursor_y, 23);

    // Test 5: Drawing at the bottom-right corner (79, 23)
    // Drawing a character at (79, 23) must advance cursor, scroll up, and wrap to (0, 23).
    let cmd_draw_corner = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('Z' as u32);
    cl.process_display_word(cmd_draw_corner);
    assert_eq!(cl.terminal.cursor_x, 0, "Cursor must wrap to col 0 after cell 79");
    assert_eq!(cl.terminal.cursor_y, 23, "Cursor must remain on line 23 after scroll");
    // Row 22 now contains what was at row 23 before scroll
    assert_eq!(cl.terminal.grid[22][79].ch, 'Z', "Corner char must have scrolled to row 22");

    // Test 6: Drawing a lozenged char at the bottom-right corner (79, 23)
    cl.terminal.set_cursor(79, 23);
    let cmd_draw_loz_corner = (ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('W' as u32);
    cl.process_display_word(cmd_draw_loz_corner);
    assert_eq!(cl.terminal.cursor_x, 0);
    assert_eq!(cl.terminal.cursor_y, 23);
    assert_eq!(cl.terminal.grid[22][79].ch, 'W');
    assert!(cl.terminal.grid[22][79].lozenged);
}

// ============================================================================
// 2. Clear Operations Stress Tests at All Screen Corners
// ============================================================================

#[test]
fn test_adversarial_clear_operations_at_all_screen_corners() {
    let mut term = TerminalState::new();

    // Populate the entire grid with 'X'
    for y in 0..TERM_ROWS {
        for x in 0..TERM_COLS {
            term.grid[y][x].ch = 'X';
        }
    }

    // Corner 1: ClearRestOfLine at (79, 0)
    term.set_cursor(79, 0);
    term.clear_rest_of_line();
    assert_eq!(term.grid[0][78].ch, 'X');
    assert_eq!(term.grid[0][79].ch, ' ', "Only column 79 cleared");

    // Corner 2: ClearRestOfLine at (0, 0)
    term.set_cursor(0, 0);
    term.clear_rest_of_line();
    for x in 0..TERM_COLS {
        assert_eq!(term.grid[0][x].ch, ' ', "Entire row 0 cleared");
    }
    assert_eq!(term.grid[1][0].ch, 'X', "Row 1 preserved");

    // Corner 3: ClearRestOfWindow at (79, 23) (very last cell)
    term.set_cursor(79, 23);
    term.clear_rest_of_window();
    assert_eq!(term.grid[23][78].ch, 'X');
    assert_eq!(term.grid[23][79].ch, ' ');

    // Corner 4: ClearRestOfWindow at (0, 0) (clears entire screen)
    term.set_cursor(0, 0);
    term.clear_rest_of_window();
    for y in 0..TERM_ROWS {
        for x in 0..TERM_COLS {
            assert_eq!(term.grid[y][x].ch, ' ', "All cells must be cleared");
        }
    }
}

// ============================================================================
// 3. Rapid Newlines & Massive Scrolling Stress Tests
// ============================================================================

#[test]
fn test_adversarial_rapid_newlines_and_massive_scrolling() {
    let mut term = TerminalState::new();

    // 1. Rapid newlines with Symbolics Return (0o215 / \u{8d})
    for _ in 0..100 {
        term.draw_char('\u{8d}');
        assert_eq!(term.cursor_x, 0);
        assert!(term.cursor_y < TERM_ROWS);
    }
    assert_eq!(term.cursor_y, TERM_ROWS - 1);

    // 2. Rapid newlines with ASCII LF ('\n')
    for _ in 0..100 {
        term.draw_char('\n');
        assert_eq!(term.cursor_x, 0);
        assert_eq!(term.cursor_y, TERM_ROWS - 1);
    }

    // 3. Write 50 numbered lines and verify scrolling FIFO window
    term.clear_all();
    for i in 1..=50 {
        let line = format!("Line {i:03}\n");
        for ch in line.chars() {
            term.draw_char(ch);
        }
    }

    // Since screen has 24 rows, and 50 newlines were issued:
    // Line 50's newline scrolled Line 50 to row 22, leaving row 23 empty.
    // Lines 1..=27 have scrolled off. Lines 28..=50 are visible in rows 0..=22.
    let text = term.screen_text();
    assert!(!text.contains("Line 001"), "Line 001 must have scrolled off");
    assert!(!text.contains("Line 027"), "Line 027 must have scrolled off");
    assert!(text.contains("Line 028"), "Line 028 must be on screen");
    assert!(text.contains("Line 050"), "Line 050 must be on screen");

    for row in 0..23 {
        let expected_num = 28 + row;
        let expected_str = format!("Line {expected_num:03}");
        assert_eq!(term.line_text(row), expected_str);
    }
    assert_eq!(term.line_text(23), "", "Row 23 must be empty after trailing newline");
}

// ============================================================================
// 4. Backspace, Rubout & Tab Stop Boundaries
// ============================================================================

#[test]
fn test_adversarial_backspace_rubout_and_tabs() {
    let mut term = TerminalState::new();

    // 1. Backspace at cursor_x = 0: must not underflow
    term.set_cursor(0, 5);
    term.draw_char('\x08'); // Backspace
    assert_eq!(term.cursor_x, 0, "Backspace at x=0 must stay at 0");
    term.draw_char('\x7f'); // Rubout
    assert_eq!(term.cursor_x, 0, "Rubout at x=0 must stay at 0");

    // Multiple backspaces at origin
    term.set_cursor(0, 0);
    for _ in 0..10 {
        term.draw_char('\x08');
        term.draw_char('\x7f');
    }
    assert_eq!(term.cursor_x, 0);
    assert_eq!(term.cursor_y, 0);

    // 2. Backspace after characters
    term.draw_char('A');
    term.draw_char('B');
    term.draw_char('C');
    assert_eq!(term.cursor_x, 3);
    term.draw_char('\x08');
    assert_eq!(term.cursor_x, 2);
    term.draw_char('\x7f');
    assert_eq!(term.cursor_x, 1);

    // 3. Tab stops (multiples of 8)
    term.clear_all();
    // Col 0 -> 8
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 8);
    // Col 8 -> 16
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 16);
    // Col 18 (after typing two chars) -> 24
    term.draw_char('X');
    term.draw_char('Y');
    assert_eq!(term.cursor_x, 18);
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 24);

    // Tab near end of line: col 75 -> clamps to 79 (TERM_COLS - 1)
    term.set_cursor(75, 0);
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 79, "Tab at col 75 must clamp to 79");

    // Tab at col 79 -> stays at 79 without wrapping
    term.draw_char('\t');
    assert_eq!(term.cursor_x, 79, "Tab at col 79 must stay at 79");
    assert_eq!(term.cursor_y, 0, "Tab must not advance row");
}

// ============================================================================
// 5. Character Code Translation Matrix & Roundtrips
// ============================================================================

#[test]
fn test_adversarial_character_translation_matrix() {
    // 1. Printable ASCII roundtrip
    for b in 0x20u8..=0x7Eu8 {
        let ch = b as char;
        let lispm = ascii_to_lispm_char(ch);
        assert_eq!(lispm, b as u32, "ASCII {ch} must preserve byte value");
        let ascii = lispm_to_ascii_char(lispm);
        assert_eq!(ascii, ch, "Roundtrip must preserve character {ch}");
    }

    // 2. Control characters & Symbolics LispM conventions
    assert_eq!(ascii_to_lispm_char('\r'), 0o215); // Return (141)
    assert_eq!(ascii_to_lispm_char('\n'), 0o212); // Line (138)
    assert_eq!(ascii_to_lispm_char('\t'), 0o211); // Tab (137)
    assert_eq!(ascii_to_lispm_char('\x08'), 0o210); // Backspace (136)
    assert_eq!(ascii_to_lispm_char('\x7f'), 0o177); // Rubout (127)
    assert_eq!(ascii_to_lispm_char('\x1b'), 0o237); // Abort (159)

    assert_eq!(lispm_to_ascii_char(0o215), '\n');
    assert_eq!(lispm_to_ascii_char(0o212), '\n');
    assert_eq!(lispm_to_ascii_char(0o211), '\t');
    assert_eq!(lispm_to_ascii_char(0o210), '\x08');
    assert_eq!(lispm_to_ascii_char(0o177), '\x08');
    assert_eq!(lispm_to_ascii_char(0o010), '\x08');
    assert_eq!(lispm_to_ascii_char(0o012), '\n');
    assert_eq!(lispm_to_ascii_char(0o015), '\r');
    assert_eq!(lispm_to_ascii_char(0o237), '\x1b');

    // 3. Non-ASCII character mapped to 0 in ascii_to_lispm_char
    assert_eq!(ascii_to_lispm_char('€'), 0);
    assert_eq!(ascii_to_lispm_char('日'), 0);
}

// ============================================================================
// 6. Prompt Detection Edge Cases & Screen Queries
// ============================================================================

#[test]
fn test_adversarial_prompt_detection_edge_cases() {
    let mut term = TerminalState::new();

    // Fill row with 'X' characters to isolate trailing space matching
    for x in 0..TERM_COLS {
        term.grid[0][x].ch = 'X';
    }
    term.set_cursor(0, 0);

    // 1. Partial match on filled row: "FEP>" followed by 'X' must NOT match "FEP> "
    for c in "FEP>".chars() {
        term.draw_char(c);
    }
    assert!(!term.has_prompt("FEP> "), "Prompt followed by non-space must not match 'FEP> '");
    assert!(term.has_prompt("FEP>"), "Exact substring 'FEP>' matches");

    // Once space is drawn, it matches "FEP> "
    term.draw_char(' ');
    assert!(term.has_prompt("FEP> "));

    // 2. On an empty row, uninitialized cells are spaces (' '), so "FEP>" matches "FEP> " immediately
    let mut term_empty = TerminalState::new();
    for c in "FEP>".chars() {
        term_empty.draw_char(c);
    }
    assert!(term_empty.has_prompt("FEP> "), "Unwritten trailing cells are ' ' so 'FEP> ' matches");

    // 3. Prompt with extra trailing spaces
    term.draw_char(' ');
    term.draw_char(' ');
    assert!(term.has_prompt("FEP> "), "Prompt with extra trailing spaces matches prefix");

    // 4. Prompt in middle of text line
    let mut term2 = TerminalState::new();
    for c in "Host ok. FEP> ready".chars() {
        term2.draw_char(c);
    }
    assert!(term2.has_prompt("FEP> "));

    // 5. Prompt split across lines:
    // If "FEP" is at end of line 0, and "> " is at start of line 1:
    let mut term3 = TerminalState::new();
    term3.set_cursor(77, 0);
    for c in "FEP".chars() {
        term3.draw_char(c); // wraps at col 80 to line 1
    }
    for c in "> ".chars() {
        term3.draw_char(c);
    }
    // has_prompt is per-line, so split prompt does not match either line
    assert!(!term3.has_prompt("FEP> "), "Prompt split across line boundary does not match per-line has_prompt");

    // 6. Out-of-bounds line_text query returns empty string
    assert_eq!(term.line_text(24), "");
    assert_eq!(term.line_text(100), "");

    // 7. Empty prompt string matches any line
    assert!(term.has_prompt(""));
}

// ============================================================================
// 7. Opcode Shifts & Dual Opcode Extraction Vulnerability
// ============================================================================

#[test]
fn test_adversarial_opcode_shifts_and_dual_extraction() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Valid 24-bit shifted opcodes
    let cmd_24_draw = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('A' as u32);
    let cmd_24_pos = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (32 << 12) | 40;
    let cmd_24_beep = ColdLoadOpcode::Beep.to_u32() << 24;

    cl.process_display_word(cmd_24_draw);
    assert_eq!(cl.terminal.grid[0][0].ch, 'A');

    cl.process_display_word(cmd_24_pos);
    assert_eq!(cl.terminal.cursor_x, 5); // 40 / 8
    assert_eq!(cl.terminal.cursor_y, 2); // 32 / 16

    cl.process_display_word(cmd_24_beep);
    assert!(cl.terminal.bell_active);

    // 2. 16-bit legacy shifted opcodes (fallback compatibility):
    // In 16-bit format, `word_val & 0xFFFF` masks the argument to 16 bits.
    // Notice that Y coordinate is shifted by 12 bits: `(arg >> 12) & 0xFFF`.
    // In 16-bit commands, only 4 bits (bits 12..15) remain for Y!
    // Since pixel rows require multiples of 16, any `raw_y >= 16` has bit 16 set,
    // which collides with the 16-bit opcode in bits 16..23!
    // Therefore, 16-bit legacy commands can only represent raw_y in 0..15 (which is row 0).
    let cmd_16_pos = (ColdLoadOpcode::SetCursorpos.to_u32() << 16) | (8 << 12) | 16;
    cl.process_display_word(cmd_16_pos);
    assert_eq!(cl.terminal.cursor_x, 2); // 16 / 8 = 2
    assert_eq!(cl.terminal.cursor_y, 0); // 8 / 16 = 0

    // 3. CRITICAL EMPIRICAL VULNERABILITY OBSERVATION:
    // When DrawChar (opcode 0) has bits <23:16> non-zero (e.g. font / modifier bits = 1):
    // word = 0x0001_0041 (opcode 0, arg = 0x010041).
    // The dual extraction logic in cold_load.rs checks (word >> 24) & 0xFF == 0,
    // then falls back to (word >> 16) & 0xFF == 1, which it mistakes for SetCursorpos!
    let cmd_ambiguous_draw = 0x0001_0041;
    let initial_cursor_x = cl.terminal.cursor_x;
    cl.process_display_word(cmd_ambiguous_draw);

    // In an authentic MacIvory C substrate, this draws character 0x41 ('A').
    // But due to the 16-bit fallback, it misinterprets it as SetCursorpos:
    // arg = 0x0041 -> raw_x = 0x41 = 65, raw_y = 0.
    // x = 65 / 8 = 8, y = 0.
    assert_ne!(cl.terminal.cursor_x, initial_cursor_x);
    assert_eq!(cl.terminal.cursor_x, 8, "Vulnerability: DrawChar with font 1 is misparsed as SetCursorpos due to 16-bit fallback");
}

// ============================================================================
// 8. Keyboard Queue Saturation, Recovery & Interrupt Signals
// ============================================================================

#[test]
fn test_adversarial_keyboard_queue_saturation_and_signal_assertion() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, ivory_core::types::Word::new(
        ivory_core::types::CdrCode::Next,
        ivory_core::types::DataType::Fixnum,
        0,
    ));

    // 1. Sending first character asserts bit 0 in HOST_TO_GUEST_SIGNALS
    assert!(cl.send_char(&mut bus, 'K'));
    let sig = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sig & 1, 1, "Host-to-guest signal bit 0 must be asserted on first keystroke");

    // 2. Subsequent keystrokes do not double-assert or corrupt other signal bits
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, ivory_core::types::Word::new(
        ivory_core::types::CdrCode::Next,
        ivory_core::types::DataType::Fixnum,
        0x04, // e.g. bit 2 asserted by network
    ));
    assert!(cl.send_char(&mut bus, 'L'));
    // Queue was already non-empty, so signal was not re-asserted
    let sig2 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sig2, 0x04);

    // 3. Fill keyboard queue to capacity (32 words total, capacity = 31)
    let filled_init = cl.keyboard_queue.filled(&bus);
    assert_eq!(filled_init, 2);

    for i in 0..29 {
        let ch = (b'a' + (i % 26)) as char;
        assert!(cl.send_char(&mut bus, ch), "Must succeed until capacity 31");
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.keyboard_queue.space(&bus), 0);

    // 4. Queue is now saturated: further send_char must return false without dropping
    assert!(!cl.send_char(&mut bus, '!'), "Must reject when queue is full");

    // 5. Inject keys into pending queue while hardware queue is saturated
    cl.inject_keystroke('1');
    cl.inject_keystroke('2');
    cl.poll(&mut bus); // poll cannot drain pending_keys because hardware queue is full
    assert_eq!(cl.pending_keys.len(), 2, "Keys must remain in pending buffer when hardware queue is full");

    // 6. Guest drains 5 items from hardware queue
    for _ in 0..5 {
        assert!(cl.keyboard_queue.take_word(&mut bus).is_some());
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 26);
    assert_eq!(cl.keyboard_queue.space(&bus), 5);

    // 7. Poll now successfully drains pending keys into hardware queue
    cl.poll(&mut bus);
    assert!(cl.pending_keys.is_empty(), "Pending keys must now be drained into hardware queue");
    assert_eq!(cl.keyboard_queue.filled(&bus), 28);
}

// ============================================================================
// 9. Channel Header Dimensions Discrepancy Audit
// ============================================================================

#[test]
fn test_adversarial_channel_header_dimensions_audit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let base_addr = Address(0o001012000);
    let _cl = ColdLoadChannel::init(&mut bus, base_addr);

    // Observation of channel header offsets:
    // [0]: type = 6
    assert_eq!(bus.read_word(base_addr + 0).data(), EMB_COLD_LOAD_CHANNEL_TYPE);
    // [1]: unit = 0
    assert_eq!(bus.read_word(base_addr + 1).data(), 0);
    // [3]: keyboard_input_queue ptr
    assert_eq!(bus.read_word(base_addr + 3).data(), to_emb_ptr(base_addr + 80));
    // [4]: display_output_queue ptr
    assert_eq!(bus.read_word(base_addr + 4).data(), to_emb_ptr(base_addr + 200));

    // Words [5] and [6]:
    // embed.h defines:
    //   long display_width;  /* width in pixels of window */
    //   long display_height; /* height in pixels of window */
    // PROJECT.md specifies 640 and 384.
    // However, cold_load.rs initializes words [5] and [6] to character cell counts (80 and 24):
    let w5 = bus.read_word(base_addr + 5).data();
    let w6 = bus.read_word(base_addr + 6).data();
    assert_eq!(w5, 80, "cold_load.rs sets display_width to 80 cells instead of 640 pixels");
    assert_eq!(w6, 24, "cold_load.rs sets display_height to 24 cells instead of 384 pixels");

    let w7 = bus.read_word(base_addr + 7).data();
    let w8 = bus.read_word(base_addr + 8).data();
    assert_eq!(w7, 8, "character_width is 8");
    assert_eq!(w8, 16, "line_height is 16");

    // Pixel dimensions defined as module constants:
    assert_eq!(COLD_LOAD_DISPLAY_WIDTH, 640);
    assert_eq!(COLD_LOAD_DISPLAY_HEIGHT, 384);
    assert_eq!(COLD_LOAD_COLS, 80);
    assert_eq!(COLD_LOAD_ROWS, 24);
    assert_eq!(FONT_WIDTH, 8);
    assert_eq!(FONT_HEIGHT, 16);
}
