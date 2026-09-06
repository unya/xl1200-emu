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
use xl1200_emu::hw::*;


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

// ============================================================================
// Section 1: Z8530 SCC Stress Tests
// ============================================================================

#[test]
fn test_c2_z8530_baud_rate_generator_boundary_and_overflow() {
    // 1. Invalid / zero inputs
    assert_eq!(Z8530Uart::calculate_baud_time_constant(Z8530_DEFAULT_CLOCK_HZ, 0, 16), None);
    assert_eq!(Z8530Uart::calculate_baud_time_constant(Z8530_DEFAULT_CLOCK_HZ, 9600, 0), None);
    assert_eq!(Z8530Uart::calculate_baud_time_constant(0, 9600, 16), None);

    // 2. Clock frequency too low for requested baud rate: clock_hz < 2 * baud * clock_mode * 2
    // For 9600 baud, x16 mode: denom = 307_200, denom * 2 = 614_400
    assert_eq!(Z8530Uart::calculate_baud_time_constant(614_399, 9600, 16), None);
    assert_eq!(Z8530Uart::calculate_baud_time_constant(614_400, 9600, 16), Some(0)); // exact floor boundary

    // 3. Standard baud rates at 4.9152 MHz with clock mode x16
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 16), Some(14));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 19200, 16), Some(6));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 38400, 16), Some(2));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 76800, 16), Some(0));
    // 115200 requires denom * 2 = 7,372,800 > 4,915,200 -> None
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 115200, 16), None);

    // 4. Clock mode multipliers (x1, x16, x32, x64) at 9600 baud
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 1), Some(254));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 16), Some(14));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 32), Some(6));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 64), Some(2));

    // 5. Very low baud rate test (e.g. 50 baud, 300 baud)
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 300, 16), Some(510));
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 50, 16), Some(3070));

    // 6. Extreme low baud rate where TC exceeds u16 range (TC > 65535)
    // At 2 baud, 4915200 / (2 * 2 * 16) - 2 = 76800 - 2 = 76798.
    // 76798 as u16 = 11262 (truncation occurs).
    let tc_overflow = Z8530Uart::calculate_baud_time_constant(4_915_200, 2, 16);
    assert_eq!(tc_overflow, Some(11262));
}

#[test]
fn test_c2_z8530_fifo_saturation_and_rapid_bursts() {
    let mut uart = Z8530Uart::new();

    // 1. Rapid TX burst of 3,000 bytes
    for i in 0..3000u16 {
        uart.write_data((i & 0xFF) as u8);
        let status = uart.read_status();
        assert_ne!(status & rr0::TX_BUFFER_EMPTY, 0, "TX buffer empty flag must remain asserted");
    }
    assert_eq!(uart.tx_buffer.len(), 3000);
    for i in 0..3000u16 {
        assert_eq!(uart.tx_buffer[i as usize], (i & 0xFF) as u8);
    }

    // 2. Rapid RX burst of 3,000 bytes into rx_fifo
    for i in 0..3000u16 {
        uart.rx_fifo.push((i & 0xFF) as u8);
    }
    let status = uart.read_status();
    assert_ne!(status & rr0::RX_CHAR_AVAILABLE, 0, "RX available must be asserted");

    // Pop all 3,000 bytes and verify order
    for i in 0..3000u16 {
        assert_eq!(uart.read_data(), Some((i & 0xFF) as u8));
    }
    // Now FIFO should be empty
    assert_eq!(uart.read_data(), None);
    let status_empty = uart.read_status();
    assert_eq!(status_empty & rr0::RX_CHAR_AVAILABLE, 0, "RX available must clear when empty");

    // 3. Repeated empty reads must not panic
    for _ in 0..50 {
        assert_eq!(uart.read_data(), None);
    }

    // 4. Alternating burst: 100 cycles of (write 5, inject 5, read 5)
    for c in 0..100u8 {
        for b in 0..5u8 {
            uart.write_data(c.wrapping_add(b));
            uart.rx_fifo.push(c.wrapping_add(b));
        }
        for b in 0..5u8 {
            assert_eq!(uart.read_data(), Some(c.wrapping_add(b)));
        }
    }
    assert_eq!(uart.read_data(), None);
}

#[test]
fn test_c2_z8530_register_pointer_wrapping_and_index_switching() {
    let mut uart = Z8530Uart::new();

    // 1. Write WR1..WR7 using command 0
    let test_vals: [(u8, u8); 7] = [
        (1, 0x12), (2, 0x34), (3, 0x56), (4, 0x78), (5, 0x9A), (6, 0xBC), (7, 0xDE),
    ];
    for &(reg, val) in &test_vals {
        // First write: set register pointer
        uart.write_control(reg);
        assert_eq!(uart.reg_pointer, reg);
        // Second write: write value to selected register (pointer resets to 0)
        uart.write_control(val);
        assert_eq!(uart.reg_pointer, 0, "Pointer must reset to 0 after register write");
        assert_eq!(uart.channel_a.wr[reg as usize], val);
    }

    // 2. Write WR8..WR15 using command 1 (Point High)
    let high_vals: [(u8, u8); 7] = [
        (9, 0x09), (10, 0x0A), (11, 0x0B), (12, 0x0E), (13, 0x01), (14, 0x0E), (15, 0x0F),
    ];
    for &(reg, val) in &high_vals {
        let ptr_cmd = wr0::CMD_POINT_HIGH | (reg - 8);
        uart.write_control(ptr_cmd);
        assert_eq!(uart.reg_pointer, reg);
        uart.write_control(val);
        assert_eq!(uart.reg_pointer, 0, "Pointer must reset to 0 after register write");
        assert_eq!(uart.channel_a.wr[reg as usize], val);
    }

    // 3. WR12 and WR13 mirror into RR12 and RR13
    assert_eq!(uart.channel_a.rr[12], 0x0E);
    assert_eq!(uart.channel_a.rr[13], 0x01);

    // 4. Read register via Point High
    uart.write_control(wr0::CMD_POINT_HIGH | (12 - 8));
    assert_eq!(uart.reg_pointer, 12);
    let rr12 = uart.read_status();
    assert_eq!(rr12, 0x0E);
    assert_eq!(uart.reg_pointer, 0, "Pointer must reset to 0 after status read");

    // 5. WR8 write via control port is the data transmit register
    let initial_tx_len = uart.channel_a.tx_buffer.len();
    uart.write_control(wr0::CMD_POINT_HIGH | 0); // WR8
    uart.write_control(b'Q');
    assert_eq!(uart.reg_pointer, 0);
    assert_eq!(uart.channel_a.tx_buffer.len(), initial_tx_len + 1);
    assert_eq!(*uart.channel_a.tx_buffer.last().unwrap(), b'Q');

    // 6. Channel Reset restores defaults
    uart.write_control(wr0::CMD_CHANNEL_RESET);
    assert_eq!(uart.channel_a.reg_pointer, 0);
    assert_eq!(uart.channel_a.wr[4], wr4::CLOCK_X16 | wr4::STOP_1_BIT);
    assert_eq!(uart.channel_a.wr[12], (Z8530_DEFAULT_TIME_CONSTANT & 0xFF) as u8);
    assert_eq!(uart.channel_a.wr[13], ((Z8530_DEFAULT_TIME_CONSTANT >> 8) & 0xFF) as u8);
}

#[test]
fn test_c2_z8530_channel_isolation_and_cross_talk() {
    let mut uart = Z8530Uart::new();

    // 1. Separate register configurations
    // Channel A: 9600 baud (TC=14), WR4 = 0x44, WR3 = 0xC1
    uart.channel_a.wr[12] = 14;
    uart.channel_a.wr[13] = 0;
    uart.channel_a.wr[4] = 0x44;
    uart.channel_a.wr[3] = 0xC1;

    // Channel B: 19200 baud (TC=6), WR4 = 0x4C, WR3 = 0x01
    uart.channel_b.wr[12] = 6;
    uart.channel_b.wr[13] = 0;
    uart.channel_b.wr[4] = 0x4C;
    uart.channel_b.wr[3] = 0x01;

    // Channel A registers must not match Channel B
    assert_eq!(uart.channel_a.wr[12], 14);
    assert_eq!(uart.channel_b.wr[12], 6);
    assert_eq!(uart.channel_a.wr[4], 0x44);
    assert_eq!(uart.channel_b.wr[4], 0x4C);
    assert_eq!(uart.channel_a.wr[3], 0xC1);
    assert_eq!(uart.channel_b.wr[3], 0x01);

    // 2. Data transmission isolation
    for i in 0..500u16 {
        uart.write_channel_data(0, (b'A' as u16 + (i % 26)) as u8);
    }
    assert_eq!(uart.channel_a.tx_buffer.len(), 500);
    assert_eq!(uart.channel_b.tx_buffer.len(), 0, "Channel B tx_buffer must remain empty");

    for i in 0..300u16 {
        uart.write_channel_data(1, (b'0' as u16 + (i % 10)) as u8);
    }
    assert_eq!(uart.channel_a.tx_buffer.len(), 500);
    assert_eq!(uart.channel_b.tx_buffer.len(), 300);

    // 3. Receive FIFO isolation
    uart.channel_a.rx_fifo.extend(b"CMD_ALPHA".iter());
    uart.channel_b.rx_fifo.extend(b"CMD_BETA".iter());

    assert_eq!(uart.read_channel_data(0), Some(b'C'));
    assert_eq!(uart.read_channel_data(1), Some(b'C'));
    assert_eq!(uart.read_channel_data(0), Some(b'M'));
    assert_eq!(uart.read_channel_data(1), Some(b'M'));
    assert_eq!(uart.read_channel_data(0), Some(b'D'));
    assert_eq!(uart.read_channel_data(1), Some(b'D'));
    assert_eq!(uart.read_channel_data(0), Some(b'_'));
    assert_eq!(uart.read_channel_data(1), Some(b'_'));
    assert_eq!(uart.read_channel_data(0), Some(b'A'));
    assert_eq!(uart.read_channel_data(1), Some(b'B'));

    // 4. Pluggable backend isolation
    let mut backend_a = MemorySerialBackend::new();
    let mut backend_b = MemorySerialBackend::new();
    backend_a.inject_input(b"IN_A");
    backend_b.inject_input(b"IN_B");

    uart.channel_a.set_backend(Box::new(backend_a));
    uart.channel_b.set_backend(Box::new(backend_b));

    assert_eq!(uart.read_channel_data(0), Some(b'L')); // from remaining "LPHA"
    assert_eq!(uart.read_channel_data(1), Some(b'E')); // from remaining "ETA"

    // 5. Channel reset isolation: reset Channel A, Channel B remains untouched
    uart.write_channel_control(0, wr0::CMD_CHANNEL_RESET);
    assert_eq!(uart.channel_a.wr[12], 14); // reset to default TC=14
    assert_eq!(uart.channel_b.wr[12], 6);  // Channel B TC remains 6!
    assert_eq!(uart.channel_b.wr[4], 0x4C); // Channel B WR4 untouched!
}

// ============================================================================
// Section 2: Domino 8032 & Headless Console Stress Tests
// ============================================================================

#[test]
fn test_c2_domino_malformed_escape_sequences_fuzzing() {
    let mut console = Nxp1000SerialConsole::new();

    // Test a wide variety of unmapped characters after Ctrl-_
    let unmapped_chars = [
        b'j', b'k', b'm', b'o', b'q', b't', b'v', b'w', b'y', b'z',
        b'J', b'K', b'M', b'O', b'Q', b'T', b'V', b'W', b'Y', b'Z',
        b'4', b'5', b'6', b'7', b'8', b'9',
        b'!', b'"', b'#', b'$', b'%', b'&', b'\'', b'(', b')', b'*',
        b'+', b',', b'-', b'.', b'/', b':', b';', b'<', b'=', b'>',
        b'[', b'\\', b']', b'^', b'_', b'`', b'{', b'|', b'}', b'~',
        0x00, 0x01, 0x0E, 0x1B, 0x7F, 0x80, 0xAA, 0xFF,
    ];

    for &bad_c in &unmapped_chars {
        // Feed Ctrl-_: activates escape
        assert_eq!(console.feed_char(CTRL_UNDERSCORE), None);
        assert!(console.escape_active);

        // Feed unmapped char: should passthrough and deactivate escape
        let result = console.feed_char(bad_c);
        assert_eq!(result, Some(bad_c), "Unmapped char 0x{:02X} must pass through", bad_c);
        assert!(!console.escape_active, "Escape must be deactivated after unmapped char 0x{:02X}", bad_c);

        // Verify next normal char passes through unmodified without escape behavior
        assert_eq!(console.feed_char(b'a'), Some(b'a'), "Subsequent char must NOT be translated as ABORT");
    }

    // Consecutive Ctrl-_ storm (50 iterations)
    for i in 0..50 {
        let res = console.feed_char(CTRL_UNDERSCORE);
        if i % 2 == 0 {
            assert_eq!(res, None, "Even index Ctrl-_ must activate escape");
            assert!(console.escape_active);
        } else {
            assert_eq!(res, Some(CTRL_UNDERSCORE), "Odd index Ctrl-_ must toggle/cancel escape");
            assert!(!console.escape_active);
        }
    }
    assert!(!console.escape_active);

    // Reset clears active escape
    console.feed_char(CTRL_UNDERSCORE);
    assert!(console.escape_active);
    console.reset();
    assert!(!console.escape_active);
}

#[test]
fn test_c2_domino_sticky_modifier_chords() {
    let mut console = Nxp1000SerialConsole::new();

    // Verify all 8 possible modifier combinations (None, S, C, CS, M, MS, CM, CMS)
    for mask_val in 0..8u16 {
        let want_shift = (mask_val & 1) != 0;
        let want_control = (mask_val & 2) != 0;
        let want_meta = (mask_val & 4) != 0;

        console.sticky_shift = want_shift;
        console.sticky_control = want_control;
        console.sticky_meta = want_meta;

        let expected_flags = (if want_shift { modifier_mask::SHIFT } else { 0 })
            | (if want_control { modifier_mask::CONTROL } else { 0 })
            | (if want_meta { modifier_mask::META } else { 0 });

        // 1. Regular ASCII char
        let tagged_char = console.feed_char_tagged(b'k').expect("tagged key");
        assert_eq!(tagged_char, (b'k' as u16) | expected_flags);

        // 2. Escape translated key (Ctrl-_ A -> ABORT)
        assert_eq!(console.feed_char_tagged(CTRL_UNDERSCORE), None);
        let tagged_abort = console.feed_char_tagged(b'a').expect("tagged abort");
        assert_eq!(tagged_abort, (symbolics_key::ABORT as u16) | expected_flags);

        // 3. Escape translated key (Ctrl-_ C -> COMPLETE)
        assert_eq!(console.feed_char_tagged(CTRL_UNDERSCORE), None);
        let tagged_complete = console.feed_char_tagged(b'c').expect("tagged complete");
        assert_eq!(tagged_complete, (symbolics_key::COMPLETE as u16) | expected_flags);
    }

    // Toggle storm: toggle each modifier 500 times
    console.reset();
    for i in 0..500 {
        console.feed_char(CTRL_CARET);
        assert_eq!(console.sticky_control, (i % 2) == 0);
    }
    assert!(!console.sticky_control);

    for i in 0..500 {
        console.feed_char(CTRL_LBRACKET);
        assert_eq!(console.sticky_meta, (i % 2) == 0);
    }
    assert!(!console.sticky_meta);

    for i in 0..500 {
        console.feed_char(CTRL_AT);
        assert_eq!(console.sticky_shift, (i % 2) == 0);
    }
    assert!(!console.sticky_shift);
}

#[test]
fn test_c2_domino_debug_switch_transitions_under_traffic() {
    let mut console = Nxp1000SerialConsole::new();

    // 1. Heavy serial output under switch toggling
    for chunk in 0..500 {
        if chunk % 2 == 0 {
            console.debug_switch = DebugSwitchPosition::Debug;
        } else {
            console.debug_switch = DebugSwitchPosition::Normal;
        }
        console.write_output(b"FEP_PROMPT_DATA_12345\n");
    }
    assert_eq!(console.output_stream.len(), 500 * 22);

    // 2. Toggling debug switch during an incomplete escape sequence
    assert_eq!(console.feed_char(CTRL_UNDERSCORE), None);
    assert!(console.escape_active);

    console.debug_switch = DebugSwitchPosition::Debug;
    assert!(console.escape_active, "Switch toggle must not clobber active escape");

    let abort_key = console.feed_char(b'b');
    assert_eq!(abort_key, Some(symbolics_key::BREAK));
    assert!(!console.escape_active);

    // 3. Toggling debug switch with active sticky modifiers
    console.sticky_control = true;
    console.sticky_meta = true;
    console.debug_switch = DebugSwitchPosition::Normal;

    assert!(console.sticky_control);
    assert!(console.sticky_meta);
    let tagged = console.feed_char_tagged(b'q').expect("tagged key");
    assert_eq!(tagged, (b'q' as u16) | modifier_mask::CONTROL | modifier_mask::META);
}

// ============================================================================
// Section 3: HardwareManager Interconnect & Precedence Stress Tests
// ============================================================================

#[test]
fn test_c2_hw_discrete_register_precedence_over_framebuffer() {
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(RomImage::empty(), hw);

    // Ensure framebuffer is initially 100% clean
    assert!(!bus.hardware().unwrap().framebuffer.borrow().dirty_pages.any_dirty());
    assert_eq!(bus.hardware().unwrap().framebuffer.borrow().dirty_pages.count_dirty(), 0);

    // All 11 discrete registers sharing 0x0088_xxxx address prefix with framebuffer:
    let discrete_regs = [
        (SLB_PORT_ADDR, "SLB"),
        (MERLIN_IBUS_CSR_ADDR, "IBUS"),
        (Z8530_CHA_CTL_ADDR, "UART_CHA_CTL"),
        (Z8530_CHA_DAT_ADDR, "UART_CHA_DAT"),
        (Z8530_CHB_CTL_ADDR, "UART_CHB_CTL"),
        (Z8530_CHB_DAT_ADDR, "UART_CHB_DAT"),
        (WD33C93_SCMD_ADDR, "SCSI_SCMD"),
        (WD33C93_SASR_ADDR, "SCSI_SASR"),
        (MERLIN_SCSI_DMA_ADDR, "SCSI_DMA"),
        (MERLIN_ESDI_CSR_ADDR, "ESDI_CSR"),
        (MERLIN_INT_ACK_ADDR, "INT_ACK"),
    ];

    for &(addr, name) in &discrete_regs {
        // 1. Read discrete register
        let word_read = bus.read_word(Address(addr));
        assert_eq!(word_read.tag(), DataType::Fixnum, "Register {} read must return Fixnum", name);

        // Framebuffer must NOT be marked dirty by register read
        assert!(
            !bus.hardware().unwrap().framebuffer.borrow().dirty_pages.any_dirty(),
            "Register {} read must not mark framebuffer dirty",
            name
        );

        // 2. Write to discrete register
        let write_val = Word::new(CdrCode::Next, DataType::Fixnum, 0x55AA_1234);
        bus.write_word(Address(addr), write_val);

        // Framebuffer must NOT be marked dirty by register write
        assert!(
            !bus.hardware().unwrap().framebuffer.borrow().dirty_pages.any_dirty(),
            "Register {} write must not mark framebuffer dirty",
            name
        );

        // Memory byte offset in framebuffer must remain 0
        let fb_offset = (addr - FB_BASE_ADDR) as usize;
        if fb_offset + 4 <= FB_TOTAL_BYTES {
            let mem = &bus.hardware().unwrap().framebuffer.borrow().memory[fb_offset..fb_offset + 4];
            assert_eq!(
                mem,
                &[0, 0, 0, 0],
                "Framebuffer memory at register {} (0x{:08X}) was overwritten!",
                name,
                addr
            );
        }
    }

    // Now test writes to exact adjacent framebuffer memory addresses (non-registers)
    let non_reg_addrs = [
        FB_BASE_ADDR + 0x10,
        FB_BASE_ADDR + 0x1C,
        FB_BASE_ADDR + 0x24,
        FB_BASE_ADDR + 0x1FC,
        FB_BASE_ADDR + 0x204,
        FB_BASE_ADDR + 0x5FC,
        FB_BASE_ADDR + 0x604,
        FB_BASE_ADDR + 0x4000,
        FB_BASE_ADDR + 0x4004,
        FB_BASE_ADDR + 0xA0E4,
        FB_BASE_ADDR + 0xA0EC,
    ];

    for &addr in &non_reg_addrs {
        let pattern = 0xDEAD_0000 | (addr & 0xFFFF);
        bus.write_word(Address(addr), Word::new(CdrCode::Next, DataType::Fixnum, pattern));
        let read_back = bus.read_word(Address(addr));
        assert_eq!(read_back.data(), pattern, "Non-register address 0x{:08X} write/read mismatch", addr);
    }

    // Framebuffer MUST now be marked dirty from the valid framebuffer writes
    assert!(bus.hardware().unwrap().framebuffer.borrow().dirty_pages.any_dirty());
    assert!(bus.hardware().unwrap().framebuffer.borrow().dirty_pages.count_dirty() > 0);
}

#[test]
fn test_c2_hw_zone31_vma_to_pma_rapid_interleaved_cycles() {
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(RomImage::empty(), hw);

    let zone31_prefix: u32 = 0xF800_0000;

    // 1,000 rapid interleaved cycles
    for cycle in 0..1000u32 {
        let fb_offset = 0x1000 + (cycle % 40) * 4; // non-register framebuffer words
        let pma_fb = FB_BASE_ADDR + fb_offset;
        let vma_fb = zone31_prefix | pma_fb;

        // VMA write -> PMA read
        let data_vma = 0xAA00_0000 | cycle;
        bus.write_word(Address(vma_fb), Word::new(CdrCode::Next, DataType::Fixnum, data_vma));
        let read_pma = bus.read_word(Address(pma_fb));
        assert_eq!(read_pma.data(), data_vma);

        // PMA write -> VMA read
        let data_pma = 0x5500_0000 | cycle;
        bus.write_word(Address(pma_fb), Word::new(CdrCode::Next, DataType::Fixnum, data_pma));
        let read_vma = bus.read_word(Address(vma_fb));
        assert_eq!(read_vma.data(), data_pma);

        // SLB queue: VMA enqueue -> PMA pop
        bus.hardware().unwrap().console_slb.borrow_mut().enqueue_key_down((cycle & 0x7F) as u8);
        let slb_pma = bus.read_word(Address(SLB_PORT_ADDR));
        assert_eq!(slb_pma.data(), 0x4000 | (cycle & 0x7F));

        // UART Channel A Data: VMA write -> verify tx_buffer
        let char_val = (b'0' + ((cycle % 10) as u8)) as u32;
        let vma_uart = zone31_prefix | Z8530_CHA_DAT_ADDR;
        bus.write_word(Address(vma_uart), Word::new(CdrCode::Next, DataType::Fixnum, char_val));
        assert_eq!(bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.last(), Some(&(char_val as u8)));

        // SCSI SASR: VMA write sets internal sasr pointer; reading returns ASR
        let sasr_reg = (cycle % 32) as u32;
        let vma_sasr = zone31_prefix | WD33C93_SASR_ADDR;
        bus.write_word(Address(vma_sasr), Word::new(CdrCode::Next, DataType::Fixnum, sasr_reg));
        assert_eq!(bus.hardware().unwrap().scsi.borrow().sasr as u32, sasr_reg);
        // Reading SASR returns ASR; verify VMA read matches PMA read
        let asr_vma = bus.read_word(Address(vma_sasr));
        let asr_pma = bus.read_word(Address(WD33C93_SASR_ADDR));
        assert_eq!(asr_vma.data(), asr_pma.data());

        // IBUS CSR: VMA write -> PMA read
        let ibus_val = cycle & 0xFFFF;
        let vma_ibus = zone31_prefix | MERLIN_IBUS_CSR_ADDR;
        bus.write_word(Address(vma_ibus), Word::new(CdrCode::Next, DataType::Fixnum, ibus_val));
        let ibus_pma = bus.read_word(Address(MERLIN_IBUS_CSR_ADDR));
        assert_eq!(ibus_pma.data(), ibus_val);
    }
}

#[test]
fn test_c2_hw_domino_zone31_vma_truncation_vulnerability() {
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(RomImage::empty(), hw);

    // Direct PMA access works as expected
    assert_eq!(DOMINO_RESET_REG_ADDR, 0x0A00_0000);
    bus.write_word(
        Address(DOMINO_RESET_REG_ADDR),
        Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678),
    );
    let pma_read = bus.read_word(Address(DOMINO_RESET_REG_ADDR));
    assert_eq!(pma_read.data(), 0x1234_5678);

    // EMPIRICAL BUG DEMONSTRATION:
    // When accessed via Zone 31 VMA (0xF800_0000 | 0x0A00_0000 = 0xFA00_0000):
    // normalize_pma applies 27-bit mask (0x07FF_FFFF).
    // Because 0x0A00_0000 has bit 27 set (0x0800_0000 + 0x0200_0000),
    // normalize_pma strips bit 27, yielding 0x0200_0000!
    let vma_domino = Address(0xFA00_0000);
    let normalized = bus.normalize_pma(vma_domino);
    assert_eq!(
        normalized, 0x0200_0000,
        "normalize_pma stripped bit 27 from DOMINO_RESET_REG_ADDR"
    );
    assert_ne!(
        normalized, DOMINO_RESET_REG_ADDR,
        "Zone 31 VMA does not resolve to DOMINO_RESET_REG_ADDR"
    );

    // Writing via Zone 31 VMA writes to RAM at 0xFA00_0000, NOT the Domino register!
    bus.write_word(
        vma_domino,
        Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF),
    );
    // Domino register is UNTOUCHED (still 0x1234_5678)
    assert_eq!(bus.hardware().unwrap().domino.borrow().read_reset_register(), 0x1234_5678);
    // Instead, it landed in RAM at normalized PMA:
    assert_eq!(bus.read_word(vma_domino).data(), 0xDEAD_BEEF);
    assert_eq!(bus.memory.get(&normalized).unwrap().data(), 0xDEAD_BEEF);
}
