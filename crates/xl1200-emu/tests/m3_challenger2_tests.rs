//! Milestone 3 Empirical Challenger 2 Stress Test Suite.
//!
//! Stress tests keyboard input queues, display output queues, and command
//! injection synchronization for xl1200-emu:
//! 1. Keyboard queue: buffer full / overflow, empty queue reads, circular wraparound,
//!    memory isolation at base + 80, host-to-guest signal assertion.
//! 2. Display queue: high-throughput bursts, circular wraparound, clear line/window
//!    opcodes and boundary clamping.
//! 3. Command injection: empty commands, commands > 80 characters (> queue capacity),
//!    special character conversions, and prompt synchronization.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    ascii_to_lispm_char, lispm_to_ascii_char, ColdLoadChannel, ColdLoadOpcode,
};
use xl1200_emu::life_support::comm_area::{slot, EMB_COMM_AREA_ADDRESS};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

#[test]
fn test_c2_keyboard_queue_overflow_and_pending_drain() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Keyboard queue has queue_size = 32, max capacity = 31 words.
    assert_eq!(cl.keyboard_queue.queue_size, 32);
    assert_eq!(cl.keyboard_queue.space(&bus), 31);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Inject 100 characters into pending_keys
    let test_chars: Vec<char> = (0..100).map(|i| (b'A' + (i % 26)) as char).collect();
    for &ch in &test_chars {
        cl.inject_keystroke(ch);
    }
    assert_eq!(cl.pending_keys.len(), 100);

    // Poll to fill the keyboard queue to its limit (31 elements)
    cl.poll(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
    assert_eq!(cl.pending_keys.len(), 69); // 100 - 31 = 69 remaining

    // Guest reads 10 elements from keyboard queue
    let mut drained_chars = Vec::new();
    for _ in 0..10 {
        let word = cl.keyboard_queue.take_word(&mut bus).expect("take failed");
        let op = (word >> 24) & 0xFF;
        assert_eq!(op, ColdLoadOpcode::InputChar.to_u32());
        drained_chars.push(lispm_to_ascii_char(word & 0xFF));
    }
    assert_eq!(drained_chars.len(), 10);
    assert_eq!(cl.keyboard_queue.filled(&bus), 21);
    assert_eq!(cl.keyboard_queue.space(&bus), 10);

    // Poll again: should transfer 10 more characters from pending_keys
    cl.poll(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
    assert_eq!(cl.pending_keys.len(), 59);

    // Drain all remaining characters in batches until pending_keys and queue are empty
    while cl.keyboard_queue.filled(&bus) > 0 || !cl.pending_keys.is_empty() {
        if let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            drained_chars.push(lispm_to_ascii_char(word & 0xFF));
        }
        cl.poll(&mut bus);
    }

    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert!(cl.pending_keys.is_empty());
    assert_eq!(drained_chars.len(), 100);
    assert_eq!(drained_chars, test_chars);
}

#[test]
fn test_c2_keyboard_queue_empty_reads_and_signals() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Empty queue take_word returns None
    assert_eq!(cl.keyboard_queue.take_word(&mut bus), None);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert_eq!(cl.keyboard_queue.space(&bus), 31);

    // Clear host-to-guest signals in communication area
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );

    // First key: queue was empty -> transition to non-empty asserts bit 0
    assert!(cl.send_char(&mut bus, 'K'));
    let sig1 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sig1 & 1, 1, "bit 0 of HOST_TO_GUEST_SIGNALS must be set");

    // Clear signal to test that subsequent keys while non-empty do NOT re-assert
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );

    // Second key while filled == 1
    assert!(cl.send_char(&mut bus, '2'));
    let sig2 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sig2 & 1, 0, "bit 0 must not be asserted when queue was not empty");

    // Drain both keys
    assert_eq!(cl.keyboard_queue.filled(&bus), 2);
    let _ = cl.keyboard_queue.take_word(&mut bus);
    let _ = cl.keyboard_queue.take_word(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Third key: queue is now empty again -> transition asserts bit 0
    assert!(cl.send_char(&mut bus, '3'));
    let sig3 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sig3 & 1, 1, "bit 0 must be asserted on empty -> non-empty");
}

#[test]
fn test_c2_keyboard_queue_wraparound_memory_isolation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let base_addr = Address(0o1000);
    let cl = ColdLoadChannel::init(&mut bus, base_addr);

    // Base + 80 is kbd_queue_addr.
    // Header is 5 words: [base + 80 .. base + 84].
    // Storage is 32 words: [base + 85 .. base + 116].
    // Words [base + 0 .. base + 79] contain channel header and progress note.
    // Words [base + 117 .. base + 199] are reserved buffer space.
    // Words [base + 200 .. base + 332] are display queue.

    let sentinel = 0x5E47_10E1;

    // Fill adjacent regions with sentinel pattern
    for offset in 0..80 {
        bus.write_word(base_addr + offset, Word::new(CdrCode::Next, DataType::Fixnum, sentinel));
    }
    for offset in 117..200 {
        bus.write_word(base_addr + offset, Word::new(CdrCode::Next, DataType::Fixnum, sentinel));
    }
    for offset in 200..350 {
        bus.write_word(base_addr + offset, Word::new(CdrCode::Next, DataType::Fixnum, sentinel));
    }

    // Re-verify queue header pointers
    let kbd_queue = cl.keyboard_queue;
    kbd_queue.set_put_index(&mut bus, 0);
    kbd_queue.set_take_index(&mut bus, 0);

    // Perform 500 pushes and takes, cycling the circular queue ~16 times
    for cycle in 0..500 {
        let val = 0x1000 + cycle;
        assert!(kbd_queue.put_word(&mut bus, val));
        let read_val = kbd_queue.take_word(&mut bus).expect("take failed");
        assert_eq!(read_val, val);
    }

    // Check sentinels in pre-keyboard region (words 0..80)
    for offset in 0..80 {
        assert_eq!(
            bus.read_word(base_addr + offset).data(),
            sentinel,
            "Pre-keyboard region corrupted at offset {}",
            offset
        );
    }

    // Check sentinels in post-keyboard buffer (words 117..200)
    for offset in 117..200 {
        assert_eq!(
            bus.read_word(base_addr + offset).data(),
            sentinel,
            "Post-keyboard buffer corrupted at offset {}",
            offset
        );
    }

    // Check sentinels in display queue region (words 200..350)
    for offset in 200..350 {
        assert_eq!(
            bus.read_word(base_addr + offset).data(),
            sentinel,
            "Display queue region corrupted at offset {}",
            offset
        );
    }
}

#[test]
fn test_c2_display_queue_high_throughput_burst() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Display queue has queue_size = 128 (capacity 127).
    // Simulate pushing 2,000 characters in bursts of 50 characters, followed by poll().
    let total_chars = 2000;
    let mut pushed = 0;

    while pushed < total_chars {
        let burst = 50.min(total_chars - pushed);
        for _ in 0..burst {
            let ch = (b'a' + (pushed % 26) as u8) as char;
            let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32);
            assert!(cl.display_queue.put_word(&mut bus, cmd));
            pushed += 1;
        }
        cl.poll(&mut bus);
    }

    // All characters should be processed without panic
    assert_eq!(cl.display_queue.filled(&bus), 0);
    // Cursor must be within terminal bounds
    assert!(cl.terminal.cursor_x < TERM_COLS);
    assert!(cl.terminal.cursor_y < TERM_ROWS);
    // Screen must not be empty
    assert!(!cl.terminal.screen_text().is_empty());
}

#[test]
fn test_c2_display_clear_operations_matrix() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Fill screen with 'X'
    for y in 0..TERM_ROWS {
        for x in 0..TERM_COLS {
            cl.terminal.grid[y][x].ch = 'X';
        }
    }

    // 1. ClearRestOfLine at cursor_x = 40, cursor_y = 5
    cl.terminal.set_cursor(40, 5);
    let cmd_clear_line = ColdLoadOpcode::ClearRestOfLine.to_u32() << 24;
    cl.process_display_word(cmd_clear_line);

    for x in 0..40 {
        assert_eq!(cl.terminal.grid[5][x].ch, 'X', "cells before cursor must be preserved");
    }
    for x in 40..TERM_COLS {
        assert_eq!(cl.terminal.grid[5][x].ch, ' ', "cells from cursor to EOL must be cleared");
    }

    // 2. ClearRestOfWindow at cursor_x = 20, cursor_y = 10
    cl.terminal.set_cursor(20, 10);
    let cmd_clear_win = ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24;
    cl.process_display_word(cmd_clear_win);

    // Rows 0..9 should remain untouched ('X')
    for y in 0..10 {
        assert_eq!(cl.terminal.grid[y][0].ch, 'X');
    }
    // Row 10: cells 0..19 preserved, 20..79 cleared
    for x in 0..20 {
        assert_eq!(cl.terminal.grid[10][x].ch, 'X');
    }
    for x in 20..TERM_COLS {
        assert_eq!(cl.terminal.grid[10][x].ch, ' ');
    }
    // Rows 11..23 completely cleared
    for y in 11..TERM_ROWS {
        for x in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[y][x].ch, ' ');
        }
    }

    // 3. Test mid-byte opcode decoding compatibility (op in bits <23:16>)
    cl.terminal.grid[0][0].ch = 'Z';
    cl.terminal.grid[0][1].ch = 'Z';
    cl.terminal.set_cursor(1, 0);
    let cmd_mid_clear_line = ColdLoadOpcode::ClearRestOfLine.to_u32() << 16;
    cl.process_display_word(cmd_mid_clear_line);
    assert_eq!(cl.terminal.grid[0][0].ch, 'Z');
    assert_eq!(cl.terminal.grid[0][1].ch, ' ');
}

#[test]
fn test_c2_command_injection_empty_string() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Sending empty command should send carriage return ('\r' -> 0o215)
    assert!(cl.send_command(&mut bus, ""));
    assert_eq!(cl.keyboard_queue.filled(&bus), 1);

    let word = cl.keyboard_queue.take_word(&mut bus).expect("take failed");
    let op = (word >> 24) & 0xFF;
    let data = word & 0xFF;
    assert_eq!(op, ColdLoadOpcode::InputChar.to_u32());
    assert_eq!(data, 0o215, "Carriage return must be 0o215 (Symbolics Return)");
}

#[test]
fn test_c2_command_injection_long_command_exceeding_queue() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // A command with 120 characters + '\r' = 121 keystrokes
    let cmd = "Show Disk Status And Display All Active Channel Offsets With Very Long Parameter Arguments In Coprocessor Mode";
    assert_eq!(cmd.len(), 110);

    for ch in cmd.chars() {
        cl.inject_keystroke(ch);
    }
    cl.inject_keystroke('\r');
    assert_eq!(cl.pending_keys.len(), 111);

    let mut received = String::new();

    // Loop draining queue and polling until completely consumed
    while !cl.pending_keys.is_empty() || cl.keyboard_queue.filled(&bus) > 0 {
        cl.poll(&mut bus);
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            let lispm_char = word & 0xFF;
            let ascii = lispm_to_ascii_char(lispm_char);
            received.push(ascii);
        }
    }

    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert!(cl.pending_keys.is_empty());
    // lispm_to_ascii_char maps 0o215 ('\r') to '\n'
    assert_eq!(received, format!("{cmd}\n"));
}

#[test]
fn test_c2_command_injection_special_characters_matrix() {
    assert_eq!(ascii_to_lispm_char('\r'), 0o215); // Return
    assert_eq!(ascii_to_lispm_char('\n'), 0o212); // Line
    assert_eq!(ascii_to_lispm_char('\t'), 0o211); // Tab
    assert_eq!(ascii_to_lispm_char('\x08'), 0o210); // Backspace
    assert_eq!(ascii_to_lispm_char('\x7f'), 0o177); // Rubout
    assert_eq!(ascii_to_lispm_char('\x1b'), 0o237); // Abort (Escape)

    // Roundtrip back to ASCII
    assert_eq!(lispm_to_ascii_char(0o215), '\n');
    assert_eq!(lispm_to_ascii_char(0o212), '\n');
    assert_eq!(lispm_to_ascii_char(0o211), '\t');
    assert_eq!(lispm_to_ascii_char(0o210), '\x08');
    assert_eq!(lispm_to_ascii_char(0o177), '\x08');
    assert_eq!(lispm_to_ascii_char(0o237), '\x1b');

    // Non-ASCII characters return 0 (NIL / null)
    assert_eq!(ascii_to_lispm_char('€'), 0);
    assert_eq!(ascii_to_lispm_char('🚀'), 0);
}

#[test]
fn test_c2_prompt_detection_synchronization_lifecycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 1. Initial screen: no prompt
    assert!(!cl.has_prompt("FEP> "));

    // 2. Banner printed: still no prompt
    for c in "Symbolics Ivory FEP 3.30\n".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (c as u32));
    }
    assert!(!cl.has_prompt("FEP> "));

    // 3. Partial prompt "FEP": still no prompt
    for c in "FEP".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (c as u32));
    }
    assert!(!cl.has_prompt("FEP> "));

    // 4. Prompt complete "> "
    for c in "> ".chars() {
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | (c as u32));
    }
    assert!(cl.has_prompt("FEP> "));

    // 5. Inject command upon detection
    assert!(cl.send_command(&mut bus, "Show Status"));
    assert_eq!(cl.keyboard_queue.filled(&bus), 12); // 11 chars + '\r'
}

#[test]
fn test_c2_fep_reset_channel_flush_preserves_geometry() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // Populate queues and pending keys with dirty data
    ls.cold_load.inject_keystroke('A');
    ls.cold_load.inject_keystroke('B');
    ls.cold_load.poll(&mut bus);
    assert!(ls.cold_load.keyboard_queue.filled(&bus) > 0);

    // Call reset_channels
    ls.reset_channels(&mut bus);

    // Queues must be flushed
    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 0);
    assert_eq!(ls.cold_load.display_queue.filled(&bus), 0);
    assert!(ls.cold_load.pending_keys.is_empty());

    // Channel header geometry in memory must remain intact
    let cl_base = Address(LifeSupportManager::COLD_LOAD_ADDR);
    assert_eq!(bus.read_word(cl_base + 0).data(), 6); // Type 6
    assert_eq!(bus.read_word(cl_base + 5).data(), 80); // Width 80
    assert_eq!(bus.read_word(cl_base + 6).data(), 24); // Height 24
    assert_eq!(bus.read_word(cl_base + 7).data(), 8); // Char width 8
    assert_eq!(bus.read_word(cl_base + 8).data(), 16); // Line height 16
}
