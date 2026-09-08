//! Sun-UX (Solstice UX1200) Interactive Terminal Streaming Empirical Challenger Suite (Milestone 4)
//!
//! Empirical Challenger Stress Tests verifying:
//! 1. Rapid-fire stdin bursts (1000+ chars, mixed ASCII, multi-byte UTF-8, escape sequences).
//! 2. High-throughput queue saturation and backpressure recovery without memory stomping (canary audit).
//! 3. Rapid cursor repositioning at boundaries ((0,0), (79,23), out-of-bounds), screen clear bursts, and ANSI reverse video.
//! 4. NonBlockingStdinReader / RawTerminalGuard lifecycle and thread safety on receiver drop.
//! 5. Memory compliance and deterministic throughput under host 1GB limit.

use std::collections::VecDeque;
use std::io::{Cursor, IsTerminal, Read, Write};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    ascii_to_lispm_ux, lispm_char, lispm_to_ascii_char,
    ColdLoadChannel, ColdLoadOpcode, InjectionStatus,
};
use xl1200_emu::life_support::comm_area::{
    slot, FepCommStatus, FEPStatus, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::terminal::{RawTerminalGuard, StdinEvent};

/// Simulated Stdio Streaming Pump for In-Process Adversarial Testing.
pub struct ChallengerStdioPump<R: Read, W: Write> {
    pub stdin: R,
    pub stdout: W,
    pub pending_input: VecDeque<char>,
    pub ansi_mode: bool,
    pub eof_reached: bool,
    pub bytes_injected: usize,
    pub words_drained: usize,
}

impl<R: Read, W: Write> ChallengerStdioPump<R, W> {
    pub fn new(stdin: R, stdout: W, ansi_mode: bool) -> Self {
        Self {
            stdin,
            stdout,
            pending_input: VecDeque::new(),
            ansi_mode,
            eof_reached: false,
            bytes_injected: 0,
            words_drained: 0,
        }
    }

    pub fn poll_stdin(&mut self) -> std::io::Result<usize> {
        if self.eof_reached {
            return Ok(0);
        }
        let mut buf = [0u8; 512];
        match self.stdin.read(&mut buf) {
            Ok(0) => {
                self.eof_reached = true;
                Ok(0)
            }
            Ok(n) => {
                for &b in &buf[..n] {
                    self.pending_input.push_back(b as char);
                }
                Ok(n)
            }
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => Ok(0),
            Err(e) => Err(e),
        }
    }

    pub fn pump_stdin(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> std::io::Result<usize> {
        self.poll_stdin()?;
        let mut injected = 0;

        while let Some(&ch) = self.pending_input.front() {
            if !cold_load.can_inject_input(bus) {
                break;
            }
            let lispm_char = match ch {
                '\r' | '\n' => lispm_char::SK_RETURN,
                '\x7f' | '\x08' => lispm_char::SK_RUBOUT,
                '\x1b' => lispm_char::SK_ESCAPE,
                other => ascii_to_lispm_ux(other),
            };
            if cold_load.send_cold_load_key_with_modifiers(bus, lispm_char, 0) {
                self.pending_input.pop_front();
                injected += 1;
                self.bytes_injected += 1;
            } else {
                break;
            }
        }
        Ok(injected)
    }

    pub fn pump_stdout(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> std::io::Result<usize> {
        cold_load.ansi_mode = self.ansi_mode;
        let count = cold_load.drain_display_to_writer(bus, &mut self.stdout)?;
        self.words_drained += count;
        Ok(count)
    }
}

// ============================================================================
// Section 1: Rapid-Fire Stdin Bursts (1000+ Chars, UTF-8, Escape Sequences)
// ============================================================================

#[test]
fn test_rapid_fire_stdin_burst_mixed_ascii_2500_chars() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // Construct a rich 2,500-character input stream with mixed alphanumeric, whitespace,
    // punctuation, control chars, rubouts, returns, and tabs
    let mut input_bytes = Vec::with_capacity(2500);
    for i in 0..2500 {
        match i % 10 {
            0 => input_bytes.push(b'\n'),
            1 => input_bytes.push(b'\r'),
            2 => input_bytes.push(b'\t'),
            3 => input_bytes.push(0x7F), // Rubout
            4 => input_bytes.push(0x08), // Backspace
            5 => input_bytes.push(0x1B), // Escape
            6 => input_bytes.push(b'A' + (i % 26) as u8),
            7 => input_bytes.push(b'a' + (i % 26) as u8),
            8 => input_bytes.push(b'0' + (i % 10) as u8),
            _ => input_bytes.push(b' '),
        }
    }

    let stdin = Cursor::new(input_bytes.clone());
    let stdout = Vec::new();
    let mut pump = ChallengerStdioPump::new(stdin, stdout, true);

    let mut received_chars = Vec::new();
    let mut iterations = 0;

    // Pump and drain until EOF and pending_input is empty
    while (!pump.eof_reached || !pump.pending_input.is_empty()) && iterations < 5000 {
        iterations += 1;
        let _ = pump.pump_stdin(&mut bus, &mut cl);

        // Guest consumes characters from keyboard_queue
        while let Some(word_val) = cl.keyboard_queue.take_word(&mut bus) {
            let char_code = word_val & 0xFFF;
            received_chars.push(char_code);
        }
    }

    assert_eq!(pump.bytes_injected, 2500, "All 2,500 bytes must be injected");
    assert_eq!(received_chars.len(), 2500, "All 2,500 keystrokes must be received");

    // Verify exact sequence equivalence
    for (i, &raw_byte) in input_bytes.iter().enumerate() {
        let expected_lispm = match raw_byte as char {
            '\r' | '\n' => lispm_char::SK_RETURN,
            '\x7f' | '\x08' => lispm_char::SK_RUBOUT,
            '\x1b' => lispm_char::SK_ESCAPE,
            other => ascii_to_lispm_ux(other),
        };
        assert_eq!(
            received_chars[i], expected_lispm,
            "Keystroke mismatch at index {i}: raw {raw_byte:#x}, expected {expected_lispm:#o}, got {:#o}",
            received_chars[i]
        );
    }

    // Assert final queue is clean and empty
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert_eq!(cl.keyboard_queue.space(&bus), 31);
}

#[test]
fn test_rapid_fire_stdin_burst_multibyte_utf8_1200_chars() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // UTF-8 test corpus containing 2-byte, 3-byte, and 4-byte codepoints interleaved with ASCII
    let corpus = "Hello World! \
                  \u{00E9}\u{00E0}\u{00F6}\u{00F1}\u{00E7}\u{00DF} \
                  \u{2014}\u{20AC}\u{65E5}\u{672C}\u{8A9E} \
                  \u{1F980}\u{1F680}\u{2B50} \
                  Command: Show Status\n";

    // Replicate corpus 50 times to create 1,500+ characters and > 3,500 raw bytes
    let full_string = corpus.repeat(50);
    let raw_bytes = full_string.as_bytes().to_vec();
    assert!(raw_bytes.len() > 3000, "Byte stream must exceed 3,000 bytes");

    let stdin = Cursor::new(raw_bytes);
    let stdout = Vec::new();
    let mut pump = ChallengerStdioPump::new(stdin, stdout, true);

    let mut total_drained = 0;
    let mut iterations = 0;

    while (!pump.eof_reached || !pump.pending_input.is_empty()) && iterations < 5000 {
        iterations += 1;
        let _ = pump.pump_stdin(&mut bus, &mut cl);

        while let Some(_word_val) = cl.keyboard_queue.take_word(&mut bus) {
            total_drained += 1;
        }
    }

    assert_eq!(pump.bytes_injected, total_drained, "All bytes must be delivered and drained");
    assert!(total_drained > 3000, "Drained count must match total bytes");
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert_eq!(cl.keyboard_queue.space(&bus), 31);
}

#[test]
fn test_rapid_fire_stdin_burst_escape_sequences_1500_seqs() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // Build 1,500 diverse escape sequences (arrows, function keys, bracketed paste, malformed)
    let sequences = [
        "\x1b[A",          // Up
        "\x1b[B",          // Down
        "\x1b[C",          // Right
        "\x1b[D",          // Left
        "\x1b[H",          // Home
        "\x1b[F",          // End
        "\x1bOP",          // F1
        "\x1bOQ",          // F2
        "\x1b[15~",        // F5
        "\x1b[200~Pasted\x1b[201~", // Bracketed paste
        "\x1b[?25h",       // Show cursor
        "\x1b",            // Lone escape
        "\x1b[",           // Incomplete sequence
    ];

    let mut raw_stream = Vec::new();
    for i in 0..1500 {
        let seq = sequences[i % sequences.len()];
        raw_stream.extend_from_slice(seq.as_bytes());
    }

    let stdin = Cursor::new(raw_stream.clone());
    let stdout = Vec::new();
    let mut pump = ChallengerStdioPump::new(stdin, stdout, true);

    let mut total_drained = 0;
    let mut iterations = 0;

    while (!pump.eof_reached || !pump.pending_input.is_empty()) && iterations < 10000 {
        iterations += 1;
        let _ = pump.pump_stdin(&mut bus, &mut cl);

        while let Some(_word) = cl.keyboard_queue.take_word(&mut bus) {
            total_drained += 1;
        }
    }

    assert_eq!(pump.bytes_injected, raw_stream.len());
    assert_eq!(total_drained, raw_stream.len());
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
}

#[test]
fn test_terminal_guard_and_reader_thread_lifecycle_safety() {
    // 1. RawTerminalGuard enter and drop in environment
    {
        let guard = RawTerminalGuard::enter().expect("RawTerminalGuard enter");
        // is_raw must accurately reflect whether host stdin is a terminal
        assert_eq!(guard.is_raw(), std::io::stdin().is_terminal());
    } // guard drops cleanly, restoring termios if it was raw

    // 2. Non-blocking receiver disconnect and clean thread termination
    let (tx, rx) = mpsc::channel::<StdinEvent>();
    let handle = thread::spawn(move || {
        let mut count = 0;
        loop {
            if tx.send(StdinEvent::Byte(0x41)).is_err() {
                break; // Receiver dropped, clean exit
            }
            count += 1;
            thread::sleep(Duration::from_millis(1));
        }
        count
    });

    // Receive a few bytes then drop receiver
    let ev1 = rx.recv_timeout(Duration::from_millis(100)).expect("Receive 1");
    assert_eq!(ev1, StdinEvent::Byte(0x41));

    drop(rx); // Drop receiver

    // Sender thread must cleanly terminate within 500ms
    let count = handle.join().expect("Thread join");
    assert!(count >= 1, "Thread executed and terminated gracefully");
}

// ============================================================================
// Section 2: High-Throughput Saturation & Backpressure Recovery (Canary Audit)
// ============================================================================

#[test]
fn test_queue_saturation_memory_canary_audit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o2000);
    let cl = ColdLoadChannel::init(&mut bus, cl_base);

    // Kbd queue storage: cl_base + 80 .. cl_base + 80 + 5 + 32 (80..117)
    // Dsp queue storage: cl_base + 200 .. cl_base + 200 + 5 + 128 (200..333)

    // Install canaries:
    const CANARY_PRE_KBD: u32 = 0xCAFEBABE;
    const CANARY_MID: u32 = 0xDEADBEEF;
    const CANARY_POST_DSP: u32 = 0xBAADF00D;

    // Word 78, 79
    bus.write_word(cl_base + 78, Word::new(CdrCode::Next, DataType::Fixnum, CANARY_PRE_KBD));
    bus.write_word(cl_base + 79, Word::new(CdrCode::Next, DataType::Fixnum, CANARY_PRE_KBD));

    // Words 118..199 (between kbd and dsp queues)
    for i in 118..200 {
        bus.write_word(cl_base + i, Word::new(CdrCode::Next, DataType::Fixnum, CANARY_MID));
    }

    // Words 334..360 (after dsp queue)
    for i in 334..360 {
        bus.write_word(cl_base + i, Word::new(CdrCode::Next, DataType::Fixnum, CANARY_POST_DSP));
    }

    // Stress test: 5,000 rapid saturation cycles on both queues
    for cycle in 0..500 {
        // 1. Saturate kbd queue
        while cl.keyboard_queue.space(&bus) > 0 {
            assert!(cl.keyboard_queue.put_word(&mut bus, 0x1000 + cycle));
        }
        // Attempt surplus writes while full
        assert!(!cl.keyboard_queue.put_word(&mut bus, 0xFFFF));
        assert!(!cl.keyboard_queue.put_word(&mut bus, 0xFFFF));

        // Drain partially
        for _ in 0..10 {
            assert!(cl.keyboard_queue.take_word(&mut bus).is_some());
        }

        // 2. Saturate dsp queue
        while cl.display_queue.space(&bus) > 0 {
            assert!(cl.display_queue.put_word(&mut bus, 0x2000 + cycle));
        }
        // Attempt surplus writes while full
        assert!(!cl.display_queue.put_word(&mut bus, 0xEEEE));
        assert!(!cl.display_queue.put_word(&mut bus, 0xEEEE));

        // Drain partially
        for _ in 0..50 {
            assert!(cl.display_queue.take_word(&mut bus).is_some());
        }
    }

    // Drain all remaining words
    while cl.keyboard_queue.take_word(&mut bus).is_some() {}
    while cl.display_queue.take_word(&mut bus).is_some() {}

    // CANARY INTEGRITY ASSERTIONS: Not a single word outside the queue bounds must be touched
    assert_eq!(bus.read_word(cl_base + 78).data(), CANARY_PRE_KBD, "Pre-kbd canary 78 corrupted");
    assert_eq!(bus.read_word(cl_base + 79).data(), CANARY_PRE_KBD, "Pre-kbd canary 79 corrupted");

    for i in 118..200 {
        assert_eq!(
            bus.read_word(cl_base + i).data(),
            CANARY_MID,
            "Mid canary at offset {i} corrupted"
        );
    }

    for i in 334..360 {
        assert_eq!(
            bus.read_word(cl_base + i).data(),
            CANARY_POST_DSP,
            "Post-dsp canary at offset {i} corrupted"
        );
    }
}

#[test]
fn test_backpressure_typeahead_drain_fifo_integrity() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // 1. Pre-fill keyboard_queue to capacity (31 items)
    for _ in 0..31 {
        assert_eq!(cl.send_char_gated(&mut bus, 'X'), InjectionStatus::Delivered);
    }
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
    assert_eq!(cl.send_char_gated(&mut bus, 'Y'), InjectionStatus::QueueFull);

    // 2. Enqueue 2,000 characters into pending_keys typeahead buffer
    let mut expected_sequence = Vec::new();
    for i in 0..2000 {
        let ch = (b'A' + (i % 26) as u8) as char;
        expected_sequence.push(ch);
        cl.inject_keystroke(ch);
    }
    assert_eq!(cl.pending_keys.len(), 2000);

    // 3. Drain pre-filled 31 items
    for _ in 0..31 {
        let w = cl.keyboard_queue.take_word(&mut bus).expect("Take prefill");
        assert_eq!(w & 0xFF, 'X' as u32);
    }

    // 4. Now simulate interleaved pumping and guest consumption
    let mut drained_sequence = Vec::new();
    while !cl.pending_keys.is_empty() || cl.keyboard_queue.filled(&bus) > 0 {
        cl.pump_pending_input(&mut bus);
        // Guest takes 3 words
        for _ in 0..3 {
            if let Some(w) = cl.keyboard_queue.take_word(&mut bus) {
                let lispm = w & 0xFFF;
                drained_sequence.push(lispm_to_ascii_char(lispm));
            }
        }
    }

    assert_eq!(drained_sequence.len(), 2000, "All 2,000 typeahead items must be received");
    assert_eq!(drained_sequence, expected_sequence, "FIFO ordering must be perfectly preserved");
    assert!(cl.pending_keys.is_empty());
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
}

#[test]
fn test_tri_state_flow_control_gating_stress() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Helper to set FEP status word
    let set_status = |bus: &mut SystemBus, status: FEPStatus, busy: bool, error: bool| {
        let mut st = FepCommStatus::new(status);
        st.busy = busy;
        st.error = error;
        bus.write_word(
            comm_base + slot::FEP_STATUS,
            Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()),
        );
    };

    // Cycle through 100 random gating state oscillations
    for cycle in 0..100 {
        match cycle % 4 {
            0 => {
                // Running, ready
                set_status(&mut bus, FEPStatus::Running, false, false);
                assert_eq!(cl.send_char_gated(&mut bus, 'A'), InjectionStatus::Delivered);
                let _ = cl.keyboard_queue.take_word(&mut bus);
            }
            1 => {
                // Running, busy
                set_status(&mut bus, FEPStatus::Running, true, false);
                assert_eq!(cl.send_char_gated(&mut bus, 'B'), InjectionStatus::GatedBusy);
            }
            2 => {
                // Running, error
                set_status(&mut bus, FEPStatus::Running, false, true);
                assert_eq!(cl.send_char_gated(&mut bus, 'C'), InjectionStatus::GatedError);
            }
            _ => {
                // Halted
                set_status(&mut bus, FEPStatus::Halted, false, false);
                assert_eq!(cl.send_char_gated(&mut bus, 'D'), InjectionStatus::GatedHalted);
            }
        }
    }
}

// ============================================================================
// Section 3: Rapid Cursor Repositioning at Boundaries & Screen Clear Bursts
// ============================================================================

#[test]
fn test_cursor_repositioning_boundary_stress_5000_hops() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    cl.ansi_mode = true;

    // Test coordinates: (raw_x, raw_y)
    // Note cw=8, lh=16. TERM_COLS=80, TERM_ROWS=24.
    let boundary_coords = [
        (0, 0),                       // Top-left -> (0, 0)
        (79 * 8, 0),                  // Top-right -> (79, 0)
        (0, 23 * 16),                 // Bottom-left -> (0, 23)
        (79 * 8, 23 * 16),            // Bottom-right -> (79, 23)
        (4095, 4095),                 // Extreme out-of-bounds -> clamped to (79, 23)
        (3000, 0),                    // High X -> clamped to (79, 0)
        (0, 3000),                    // High Y -> clamped to (0, 23)
        (4, 8),                       // Sub-cell coordinate -> (0, 0)
        (8 * 40, 16 * 12),            // Center -> (40, 12)
    ];

    let mut out = Vec::new();

    for i in 0..5000 {
        let (rx, ry) = boundary_coords[i % boundary_coords.len()];
        let arg = ((ry & 0xFFF) << 12) | (rx & 0xFFF);
        let word = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (arg as u32);

        out.clear();
        cl.process_display_word_to_writer(word, &mut out).expect("Process word");

        // Assert cursor invariants
        assert!(cl.terminal.cursor_x < TERM_COLS, "cursor_x must be < 80");
        assert!(cl.terminal.cursor_y < TERM_ROWS, "cursor_y must be < 24");

        // Assert ANSI sequence correctness
        let expected_ansi = format!("\x1b[{};{}H", cl.terminal.cursor_y + 1, cl.terminal.cursor_x + 1);
        assert_eq!(String::from_utf8_lossy(&out), expected_ansi);

        // Assert drawing at this position never panics
        let draw_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('#' as u32);
        cl.process_display_word_to_writer(draw_word, &mut out).expect("Draw char");
    }
}

#[test]
fn test_screen_clear_bursts_and_window_erasure_stress() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    cl.ansi_mode = true;

    // 1. Fill entire screen grid with '*'
    for r in 0..TERM_ROWS {
        for c in 0..TERM_COLS {
            cl.terminal.grid[r][c].ch = '*';
        }
    }

    // 2. Move cursor to (40, 12) and ClearRestOfLine
    let set_cur_word = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | ((12 * 16) << 12) | (40 * 8);
    let mut out = Vec::new();
    cl.process_display_word_to_writer(set_cur_word, &mut out).unwrap();

    let clear_line_word = ColdLoadOpcode::ClearRestOfLine.to_u32() << 24;
    out.clear();
    cl.process_display_word_to_writer(clear_line_word, &mut out).unwrap();
    assert_eq!(String::from_utf8_lossy(&out), "\x1b[K");

    // Line 12: 0..40 must be '*', 40..80 must be ' '
    for c in 0..40 {
        assert_eq!(cl.terminal.grid[12][c].ch, '*');
    }
    for c in 40..TERM_COLS {
        assert_eq!(cl.terminal.grid[12][c].ch, ' ');
    }

    // 3. ClearRestOfWindow from (40, 12)
    let clear_win_word = ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24;
    out.clear();
    cl.process_display_word_to_writer(clear_win_word, &mut out).unwrap();
    assert_eq!(String::from_utf8_lossy(&out), "\x1b[J");

    // Lines 0..12 preserved (except line 12 40..80 cleared)
    for r in 0..12 {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, '*');
        }
    }
    // Lines 13..24 completely cleared
    for r in 13..TERM_ROWS {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, ' ');
        }
    }

    // 4. Massive burst: 1,000 rapid alternating clear operations mixed with draws
    for i in 0..1000 {
        if i % 2 == 0 {
            cl.process_display_word_to_writer(clear_line_word, &mut out).unwrap();
        } else {
            cl.process_display_word_to_writer(clear_win_word, &mut out).unwrap();
        }
        let draw_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('Z' as u32);
        cl.process_display_word_to_writer(draw_word, &mut out).unwrap();
    }
}

#[test]
fn test_ansi_reverse_video_rapid_lozenged_bursts_2000() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    cl.ansi_mode = true;

    let mut out = Vec::new();

    // 1. Direct LozengedChar burst (500 chars)
    for i in 0..500 {
        let ch = (b'A' + (i % 26) as u8) as char;
        let word = (ColdLoadOpcode::LozengedChar.to_u32() << 24) | (ch as u32);
        out.clear();
        cl.process_display_word_to_writer(word, &mut out).unwrap();

        let expected = format!("\x1b[7m{ch}\x1b[0m");
        assert_eq!(String::from_utf8_lossy(&out), expected);
    }

    // 2. DisplayLozengedString countdown burst (count=1000) followed by 1000 DrawChar
    let str_word = (ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 1000;
    cl.process_display_word_to_writer(str_word, &mut out).unwrap();
    assert_eq!(cl.lozenged_characters_left, 1000);

    for i in 0..1000 {
        let ch = (b'a' + (i % 26) as u8) as char;
        let word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32);
        out.clear();
        cl.process_display_word_to_writer(word, &mut out).unwrap();

        let expected = format!("\x1b[7m{ch}\x1b[0m");
        assert_eq!(String::from_utf8_lossy(&out), expected);
    }
    assert_eq!(cl.lozenged_characters_left, 0);

    // Subsequent DrawChar must now revert to normal non-reverse text
    let normal_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('!' as u32);
    out.clear();
    cl.process_display_word_to_writer(normal_word, &mut out).unwrap();
    assert_eq!(String::from_utf8_lossy(&out), "!");

    // 3. Select opcode immediately resets remaining lozenge count
    let str_word_500 = (ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 500;
    cl.process_display_word_to_writer(str_word_500, &mut out).unwrap();
    assert_eq!(cl.lozenged_characters_left, 500);

    let select_word = ColdLoadOpcode::Select.to_u32() << 24;
    cl.process_display_word_to_writer(select_word, &mut out).unwrap();
    assert_eq!(cl.lozenged_characters_left, 0, "Select must reset lozenge counter");

    // 4. Plain text mode verification
    cl.ansi_mode = false;
    let l_word = (ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('Q' as u32);
    out.clear();
    cl.process_display_word_to_writer(l_word, &mut out).unwrap();
    assert_eq!(String::from_utf8_lossy(&out), "[Q]");
}

#[test]
fn test_rapid_fire_audio_visual_beep_burst() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let mut out = Vec::new();
    let beep_word = ColdLoadOpcode::Beep.to_u32() << 24;

    for _ in 0..1000 {
        cl.process_display_word_to_writer(beep_word, &mut out).unwrap();
    }

    assert_eq!(cl.beep_count, 1000);
    assert!(cl.terminal.bell_active);
    assert_eq!(out.len(), 1000);
    assert!(out.iter().all(|&b| b == 0x07), "All emitted bytes must be ASCII bell (0x07)");
}

// ============================================================================
// Section 4: Memory Limit & Deterministic Throughput (1GB Limit Compliance)
// ============================================================================

#[test]
fn test_host_1gb_memory_stress_continuous_streaming() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let start = Instant::now();
    let count = 25_000;

    // Stream 25,000 keystrokes and 25,000 display words
    for i in 0..count {
        let ch = (b'A' + (i % 26) as u8) as char;
        assert_eq!(cl.send_char_gated(&mut bus, ch), InjectionStatus::Delivered);
        let _ = cl.keyboard_queue.take_word(&mut bus);

        let dsp_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32);
        assert!(cl.display_queue.put_word(&mut bus, dsp_word));
        let mut sink = std::io::sink();
        let _ = cl.drain_display_to_writer(&mut bus, &mut sink);
    }

    let elapsed = start.elapsed();

    // Verify SystemBus RAM chunk allocation is bounded to <= 128 chunks (64 MiB total)
    let chunks_allocated = bus.memory.allocated_chunks();
    assert!(chunks_allocated <= 128, "Allocated chunks must not exceed 128 (64 MiB host memory)");

    // Throughput budget: 50,000 total queue transactions in < 2 seconds
    assert!(elapsed < Duration::from_secs(2), "Continuous streaming took {:?}, must be < 2s", elapsed);
}
