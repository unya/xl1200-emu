//! Sun-UX (Solstice UX1200) Interactive Terminal Streaming & Regression Acceptance Test Suite
//!
//! Milestone 4 verification suite covering:
//! - Section 1: Stdio streaming pump & buffer mechanics (piped stdin, stdout transcript capture, lock-step stepping)
//! - Section 2: Interactive keystroke streaming & non-blocking input handling
//! - Section 3: ANSI and text Cold Load display opcode formatting
//! - Section 4: CLI invocation verification (--ux1200 --no-gui)
//! - Section 5: Anti-cheating & architectural invariants audit (AGENTS.md § 6)
//! - Section 6: Memory limit & performance compliance (Host 1GB limit / test_1gb.sh)

use std::collections::VecDeque;
use std::io::{Cursor, Read, Write};
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    ascii_to_lispm_ux, lispm_char, lispm_to_ascii_ux,
    ColdLoadChannel, ColdLoadOpcode, DisplayPacket, InjectionStatus,
};
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, ConsoleInputSignal, DiskSignal,
    NetworkSignal, FepCommStatus, FEPStatus, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

/// Locate the workspace root directory reliably.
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

/// Simulated Stdio Streaming Pump for In-Process Integration Testing
pub struct MockStdioPump<R: Read, W: Write> {
    pub stdin: R,
    pub stdout: W,
    pub pending_input: VecDeque<char>,
    pub ansi_mode: bool,
    pub eof_reached: bool,
    pub bytes_injected: usize,
    pub words_drained: usize,
}

impl<R: Read, W: Write> MockStdioPump<R, W> {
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

    /// Read available bytes from stdin into pending queue
    pub fn poll_stdin(&mut self) -> std::io::Result<usize> {
        if self.eof_reached {
            return Ok(0);
        }
        let mut buf = [0u8; 256];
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

    /// Inject pending input into ColdLoadChannel respecting flow control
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

    /// Drain display queue words and format to stdout
    pub fn pump_stdout(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> std::io::Result<usize> {
        let mut drained = 0;
        while let Some(word_val) = cold_load.display_queue.take_word(bus) {
            drained += 1;
            self.words_drained += 1;
            cold_load.accumulator.record_raw_word(word_val);
            let packet = DisplayPacket::decode(word_val);

            match packet.opcode {
                ColdLoadOpcode::DrawChar => {
                    let lispm_code = packet.arg & 0xFF;
                    let ch = lispm_to_ascii_ux(lispm_code);
                    if cold_load.lozenged_characters_left > 0 {
                        cold_load.lozenged_characters_left -= 1;
                        cold_load.terminal.draw_lozenged_char(ch);
                        if self.ansi_mode {
                            write!(self.stdout, "\x1b[7m{}\x1b[0m", ch)?;
                        } else {
                            write!(self.stdout, "[{}]", ch)?;
                        }
                    } else {
                        cold_load.terminal.draw_char(ch);
                        write!(self.stdout, "{}", ch)?;
                    }
                    cold_load.accumulator.append_char(ch);
                }
                ColdLoadOpcode::SetCursorpos => {
                    let raw_x = (packet.arg & 0xFFF) as usize;
                    let raw_y = ((packet.arg >> 12) & 0xFFF) as usize;
                    let cw = (cold_load.character_width as usize).max(1);
                    let lh = (cold_load.line_height as usize).max(1);
                    let x = (raw_x / cw).min(TERM_COLS - 1);
                    let y = (raw_y / lh).min(TERM_ROWS - 1);
                    cold_load.terminal.set_cursor(x, y);
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[{};{}H", y + 1, x + 1)?;
                    }
                }
                ColdLoadOpcode::ClearRestOfLine => {
                    cold_load.terminal.clear_rest_of_line();
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[K")?;
                    }
                }
                ColdLoadOpcode::ClearRestOfWindow => {
                    cold_load.terminal.clear_rest_of_window();
                    cold_load.terminal.run_lights = 0;
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[J")?;
                    }
                }
                ColdLoadOpcode::DisplayLozengedString => {
                    cold_load.lozenged_characters_left = (packet.arg & 0x00FF_FFFF) as usize;
                }
                ColdLoadOpcode::LozengedChar => {
                    let lispm_code = packet.arg & 0xFF;
                    let ch = lispm_to_ascii_ux(lispm_code);
                    cold_load.terminal.draw_lozenged_char(ch);
                    if cold_load.lozenged_characters_left > 0 {
                        cold_load.lozenged_characters_left -= 1;
                    }
                    cold_load.accumulator.append_char(ch);
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[7m{}\x1b[0m", ch)?;
                    } else {
                        write!(self.stdout, "[{}]", ch)?;
                    }
                }
                ColdLoadOpcode::Beep => {
                    cold_load.terminal.beep();
                    cold_load.beep_count += 1;
                    write!(self.stdout, "\x07")?;
                }
                ColdLoadOpcode::Select => {
                    cold_load.is_selected = true;
                    cold_load.lozenged_characters_left = 0;
                }
                ColdLoadOpcode::Deselect => {
                    cold_load.is_selected = false;
                }
                _ => {}
            }
        }
        self.stdout.flush()?;
        Ok(drained)
    }
}

// ============================================================================
// Section 1: Stdio Streaming Pump & Buffer Mechanics (Tests 1..5)
// ============================================================================

#[test]
fn test_stdio_pump_piped_stdin_line_injection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let input_bytes = b"Show Status\n";
    let stdin = Cursor::new(input_bytes);
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let injected = pump.pump_stdin(&mut bus, &mut cl).expect("Pump stdin failed");
    assert_eq!(injected, 12, "Must inject 11 chars + 1 newline");
    assert_eq!(cl.keyboard_queue.filled(&bus), 12);

    // Verify FIFO packet ordering
    let mut decoded = String::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
        let lispm = word & 0xFFF;
        decoded.push(lispm_to_ascii_ux(lispm));
    }
    assert_eq!(decoded, "Show Status\n");

    // Verify signal asserted
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & ColdLoadInputSignal, 0);
}

#[test]
fn test_stdio_pump_stdout_transcript_drain() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    for &b in b"FEP> " {
        let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (b as u32);
        assert!(cl.display_queue.put_word(&mut bus, cmd));
    }

    let stdin = Cursor::new(Vec::new());
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, false);

    let drained = pump.pump_stdout(&mut bus, &mut cl).expect("Pump stdout failed");
    assert_eq!(drained, 5);
    assert_eq!(cl.display_queue.filled(&bus), 0);

    let out_str = String::from_utf8(pump.stdout).expect("Valid UTF-8");
    assert_eq!(out_str, "FEP> ");
    assert!(cl.accumulator.transcript().contains("FEP> "));
    assert!(cl.terminal.has_prompt("FEP> "));
}

#[test]
fn test_stdio_pump_bidirectional_lockstep_stepping() {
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

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    dbg.bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let stdin = Cursor::new(b"Help\n");
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    for _ in 0..19 {
        if let Some(ref mut ls) = dbg.life_support {
            let _ = pump.pump_stdin(&mut dbg.bus, &mut ls.cold_load);
        }
        let _ = dbg.step_instruction();
        if let Some(ref mut ls) = dbg.life_support {
            let _ = pump.pump_stdout(&mut dbg.bus, &mut ls.cold_load);
        }
    }

    assert_eq!(dbg.cpu.state.cycle_count, 19);
    if let Some(ref ls) = dbg.life_support {
        assert!(ls.cold_load.keyboard_queue.put_index(&dbg.bus) < ls.cold_load.keyboard_queue.queue_size);
        assert!(ls.cold_load.display_queue.put_index(&dbg.bus) < ls.cold_load.display_queue.queue_size);
    }
}

#[test]
fn test_stdio_pump_eof_handling_and_safe_termination() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let stdin = Cursor::new(b"Hello\n");
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let first = pump.pump_stdin(&mut bus, &mut cl).expect("First pump");
    assert_eq!(first, 6);

    for _ in 0..5 {
        let res = pump.pump_stdin(&mut bus, &mut cl).expect("Subsequent pump");
        assert_eq!(res, 0);
        assert!(pump.eof_reached);
    }
}

#[test]
fn test_stdio_pump_empty_stdin_non_blocking_yield() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let stdin = Cursor::new(Vec::new());
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let n = pump.pump_stdin(&mut bus, &mut cl).expect("Pump empty stdin");
    assert_eq!(n, 0);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert!(pump.eof_reached);
}

// ============================================================================
// Section 2: Interactive Keystroke Streaming & Non-Blocking Input (Tests 6..10)
// ============================================================================

#[test]
fn test_keystroke_streaming_flow_control_gating_truth_table() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Running, busy=false, error=false -> Delivered
    let mut st = FepCommStatus::new(FEPStatus::Running);
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));
    assert_eq!(cl.send_char_gated(&mut bus, 'A'), InjectionStatus::Delivered);

    // 2. Running, busy=true -> GatedBusy
    st.busy = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));
    assert_eq!(cl.send_char_gated(&mut bus, 'B'), InjectionStatus::GatedBusy);

    // 3. Running, error=true -> GatedError
    st.busy = false;
    st.error = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));
    assert_eq!(cl.send_char_gated(&mut bus, 'C'), InjectionStatus::GatedError);

    // 4. Running, busy=true, error=true -> GatedError
    st.busy = true;
    st.error = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));
    assert_eq!(cl.send_char_gated(&mut bus, 'D'), InjectionStatus::GatedError);

    // 5. Halted -> GatedHalted
    let st_halt = FepCommStatus::new(FEPStatus::Halted);
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st_halt.to_u32()));
    assert_eq!(cl.send_char_gated(&mut bus, 'E'), InjectionStatus::GatedHalted);

    // 6. Running with full queue -> QueueFull
    let st_run = FepCommStatus::new(FEPStatus::Running);
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st_run.to_u32()));
    while cl.keyboard_queue.space(&bus) > 0 {
        assert_eq!(cl.send_char_gated(&mut bus, '.'), InjectionStatus::Delivered);
    }
    assert_eq!(cl.send_char_gated(&mut bus, 'F'), InjectionStatus::QueueFull);
}

#[test]
fn test_keystroke_streaming_backpressure_and_queue_saturation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let pattern: String = (0..100).map(|i| (b'0' + (i % 10) as u8) as char).collect();
    let stdin = Cursor::new(pattern.as_bytes().to_vec());
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    // Initial pump: saturates queue (31 items)
    let injected = pump.pump_stdin(&mut bus, &mut cl).expect("Initial burst");
    assert_eq!(injected, 31);
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
    assert_eq!(pump.pending_input.len(), 69);

    let mut drained_all = String::new();
    while drained_all.len() < 100 {
        let chunk_to_drain = 10.min(cl.keyboard_queue.filled(&bus));
        for _ in 0..chunk_to_drain {
            if let Some(w) = cl.keyboard_queue.take_word(&mut bus) {
                drained_all.push(lispm_to_ascii_ux(w & 0xFFF));
            }
        }
        let _ = pump.pump_stdin(&mut bus, &mut cl);
    }

    assert_eq!(drained_all, pattern);
    assert_eq!(pump.pending_input.len(), 0);
}

#[test]
fn test_keystroke_streaming_typeahead_buffering_during_busy() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Set FEP busy
    let mut st = FepCommStatus::new(FEPStatus::Running);
    st.busy = true;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));

    let stdin = Cursor::new(b"Show Status\n");
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let injected = pump.pump_stdin(&mut bus, &mut cl).expect("Pump during busy");
    assert_eq!(injected, 0, "No keys should be delivered during busy");
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert_eq!(pump.pending_input.len(), 12);

    // Clear busy flag
    st.busy = false;
    bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, st.to_u32()));

    let injected2 = pump.pump_stdin(&mut bus, &mut cl).expect("Pump after un-busy");
    assert_eq!(injected2, 12);
    assert_eq!(cl.keyboard_queue.filled(&bus), 12);
    assert_eq!(pump.pending_input.len(), 0);
}

#[test]
fn test_keystroke_streaming_rubout_and_line_editing() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let stdin = Cursor::new(b"Shox\x7fw\n");
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let injected = pump.pump_stdin(&mut bus, &mut cl).expect("Pump rubout");
    assert_eq!(injected, 7);

    let mut line_buf = String::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        let code = word & 0xFFF;
        if code == lispm_char::SK_RUBOUT {
            line_buf.pop();
        } else {
            line_buf.push(lispm_to_ascii_ux(code));
        }
    }
    assert_eq!(line_buf, "Show\n");
}

#[test]
fn test_keystroke_streaming_signal_handshake_coexistence() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let prior_signals = DiskSignal | NetworkSignal | ConsoleInputSignal;
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, prior_signals),
    );

    let stdin = Cursor::new(b"A");
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    pump.pump_stdin(&mut bus, &mut cl).expect("Pump key");

    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & ColdLoadInputSignal, 0);
    assert_ne!(sigs & DiskSignal, 0);
    assert_ne!(sigs & NetworkSignal, 0);
    assert_ne!(sigs & ConsoleInputSignal, 0);
}

// ============================================================================
// Section 3: ANSI & Text Cold Load Opcode Formatting (Tests 11..17)
// ============================================================================

#[test]
fn test_ansi_formatting_draw_char_and_newlines() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // 'A', Return 0o215, 'B', Newline '\n'
    let words = [
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('A' as u32),
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215,
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('B' as u32),
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('\n' as u32),
    ];
    for &w in &words {
        assert!(cl.display_queue.put_word(&mut bus, w));
    }

    let stdin = Cursor::new(Vec::new());
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    pump.pump_stdout(&mut bus, &mut cl).expect("Pump stdout");
    let out = String::from_utf8(pump.stdout).expect("Valid UTF-8");
    assert_eq!(out, "A\nB\n");
}

#[test]
fn test_ansi_formatting_set_cursorpos_escape_sequence() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let cases = [
        (0, 0, "\x1b[1;1H", 0, 0),
        (160, 96, "\x1b[7;21H", 20, 6),
        (632, 368, "\x1b[24;80H", 79, 23),
        (2000, 1000, "\x1b[24;80H", 79, 23),
    ];

    for (raw_x, raw_y, expected_ansi, exp_x, exp_y) in cases {
        let arg = (raw_y << 12) | raw_x;
        let cmd = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (arg as u32);
        assert!(cl.display_queue.put_word(&mut bus, cmd));

        let stdin = Cursor::new(Vec::new());
        let stdout = Vec::new();
        let mut pump = MockStdioPump::new(stdin, stdout, true);

        pump.pump_stdout(&mut bus, &mut cl).expect("Pump stdout");
        let out = String::from_utf8(pump.stdout).expect("Valid UTF-8");
        assert_eq!(out, expected_ansi);
        assert_eq!(cl.terminal.cursor_x, exp_x);
        assert_eq!(cl.terminal.cursor_y, exp_y);
    }
}

#[test]
fn test_ansi_formatting_clear_line_and_clear_window() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // ClearRestOfLine
    let cmd_line = ColdLoadOpcode::ClearRestOfLine.to_u32() << 24;
    assert!(cl.display_queue.put_word(&mut bus, cmd_line));
    let mut pump1 = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump1.pump_stdout(&mut bus, &mut cl).expect("Pump line clear");
    assert_eq!(String::from_utf8(pump1.stdout).unwrap(), "\x1b[K");

    // ClearRestOfWindow
    let cmd_win = ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24;
    assert!(cl.display_queue.put_word(&mut bus, cmd_win));
    let mut pump2 = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump2.pump_stdout(&mut bus, &mut cl).expect("Pump win clear");
    assert_eq!(String::from_utf8(pump2.stdout).unwrap(), "\x1b[J");
}

#[test]
fn test_ansi_formatting_lozenged_char_reverse_video() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let cmd = (ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('E' as u32);

    // ANSI mode
    assert!(cl.display_queue.put_word(&mut bus, cmd));
    let mut pump_ansi = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump_ansi.pump_stdout(&mut bus, &mut cl).expect("Pump ANSI");
    assert_eq!(String::from_utf8(pump_ansi.stdout).unwrap(), "\x1b[7mE\x1b[0m");

    // Plain mode
    assert!(cl.display_queue.put_word(&mut bus, cmd));
    let mut pump_plain = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), false);
    pump_plain.pump_stdout(&mut bus, &mut cl).expect("Pump Plain");
    assert_eq!(String::from_utf8(pump_plain.stdout).unwrap(), "[E]");
}

#[test]
fn test_ansi_formatting_lozenged_string_countdown() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // DisplayLozengedString count = 3
    let cmd_lozenge = (ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 3;
    assert!(cl.display_queue.put_word(&mut bus, cmd_lozenge));

    for &b in b"FEP>" {
        let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (b as u32);
        assert!(cl.display_queue.put_word(&mut bus, cmd));
    }

    let mut pump = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump.pump_stdout(&mut bus, &mut cl).expect("Pump lozenged string");
    let out = String::from_utf8(pump.stdout).unwrap();
    assert_eq!(out, "\x1b[7mF\x1b[0m\x1b[7mE\x1b[0m\x1b[7mP\x1b[0m>");
}

#[test]
fn test_ansi_formatting_beep_bell_character() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let cmd_beep = ColdLoadOpcode::Beep.to_u32() << 24;
    assert!(cl.display_queue.put_word(&mut bus, cmd_beep));

    let mut pump = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump.pump_stdout(&mut bus, &mut cl).expect("Pump beep");
    assert_eq!(pump.stdout, b"\x07");
    assert_eq!(cl.beep_count, 1);
    assert!(cl.terminal.bell_active);
}

#[test]
fn test_ansi_mode_vs_plain_mode_dual_formatter() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Sequence: SetCursorpos(0,0), LozengedChar 'E', DrawChar 'r', DrawChar 'r', Beep
    let ops = [
        ColdLoadOpcode::SetCursorpos.to_u32() << 24,
        (ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('E' as u32),
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('r' as u32),
        (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('r' as u32),
        ColdLoadOpcode::Beep.to_u32() << 24,
    ];

    // ANSI mode
    for &op in &ops {
        assert!(cl.display_queue.put_word(&mut bus, op));
    }
    let mut pump_ansi = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), true);
    pump_ansi.pump_stdout(&mut bus, &mut cl).expect("Pump ANSI");
    let ansi_str = String::from_utf8(pump_ansi.stdout).unwrap();
    assert!(ansi_str.contains("\x1b[1;1H"));
    assert!(ansi_str.contains("\x1b[7mE\x1b[0m"));
    assert!(ansi_str.contains("rr"));
    assert!(ansi_str.contains("\x07"));

    // Plain mode
    for &op in &ops {
        assert!(cl.display_queue.put_word(&mut bus, op));
    }
    let mut pump_plain = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), false);
    pump_plain.pump_stdout(&mut bus, &mut cl).expect("Pump Plain");
    let plain_str = String::from_utf8(pump_plain.stdout).unwrap();
    assert!(!plain_str.contains("\x1b["));
    assert!(plain_str.contains("[E]rr\x07"));
}

// ============================================================================
// Section 4: CLI Invocation Verification (--ux1200 --no-gui) (Tests 18..22)
// ============================================================================

#[test]
fn test_cli_ux1200_no_gui_batch_execution() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let start = Instant::now();
    let output = Command::new(exe)
        .current_dir(get_workspace_root())
        .args(["--ux1200", "--no-gui", "-s", "100"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to execute xl1200-emu CLI");

    assert!(start.elapsed() < Duration::from_secs(5), "CLI execution must finish within 5s");
    assert!(output.status.success(), "CLI must exit with code 0");

    let stdout_str = String::from_utf8_lossy(&output.stdout);
    assert!(stdout_str.contains("Symbolics UX1200 Coprocessor Emulator"));
    assert!(stdout_str.contains("Batch stepping complete. Final cycle count:"));
}

#[test]
fn test_cli_ux1200_no_gui_piped_stdin_command() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let mut child = Command::new(exe)
        .current_dir(get_workspace_root())
        .args(["--ux1200", "--no-gui", "-s", "500"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Failed to spawn xl1200-emu");

    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(b"Show Status\n");
        let _ = stdin.flush();
    }

    let start = Instant::now();
    let status = child.wait().expect("Child wait failed");
    assert!(start.elapsed() < Duration::from_secs(10), "Child must finish within timeout");
    assert!(status.success(), "Piped stdin child must exit cleanly with code 0");
}

#[test]
fn test_cli_ux1200_no_gui_send_command_flag() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let output = Command::new(exe)
        .current_dir(get_workspace_root())
        .args(["--ux1200", "--no-gui", "--send-command", "Help", "-s", "1000"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to run xl1200-emu with --send-command");

    assert!(output.status.success(), "Must exit cleanly with code 0");
    let stdout_str = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout_str.contains("Queued command to FEP console")
            || stdout_str.contains("injected command")
            || stdout_str.contains("Prompt FEP>"),
        "Stdout must report command queueing or prompt interaction"
    );
}

#[test]
fn test_cli_ux1200_no_gui_cycle_limit_and_heartbeat() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let output = Command::new(exe)
        .current_dir(get_workspace_root())
        .args(["--ux1200", "--no-gui", "--max-cycles", "15"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to run xl1200-emu with --max-cycles");

    assert!(output.status.success(), "Must exit cleanly on max cycles");
    let stdout_str = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout_str.contains("Reached max cycle limit (15 cycles). Stopping execution."),
        "Stdout must confirm stopping at cycle limit"
    );
}

#[test]
fn test_cli_timeout_guard_safety() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let start = Instant::now();
    let output = Command::new(exe)
        .current_dir(get_workspace_root())
        .args(["--ux1200", "--no-gui", "-s", "50"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to execute child process");

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "Must complete within 5s safety timeout");
    assert!(output.status.success());
}

// ============================================================================
// Section 5: Anti-Cheating & Architectural Invariants Audit (Tests 23..26)
// ============================================================================

#[test]
fn test_anti_cheating_authentic_solstice_prom_and_kernel_assets() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    assert!(prom_path.exists(), "solstice-device.prom must exist");
    assert!(kernel_path.exists(), "IFEP-Kernel must exist");

    let prom = RomImage::from_dump_file(&prom_path).expect("Load PROM");
    assert_eq!(prom.word_count(), 18464, "Solstice PROM must be exactly 18,464 words");
    assert_eq!(prom.read_word_at_index(0).unwrap().data(), 0x49465020, "Word 0 must be 'IFP '");

    let kernel = RomImage::from_dump_file(&kernel_path).expect("Load Kernel");
    assert_eq!(kernel.word_count(), 49019, "IFEP-Kernel must be exactly 49,019 words");
    assert_eq!(kernel.read_word_at_index(0).unwrap().data(), 0x49465020, "Word 0 must be 'IFP '");

    // Reset vector at 0o777400100 targets 0o777507100
    let reset_word = prom.read_word(Address::RESET_PC).expect("Reset vector word");
    let target_idx = reset_word.data() & 0x7_FFFF;
    assert_eq!(target_idx, 0x8E40, "Reset vector unswapped payload must be 0x8E40 (36,416)");
    let callee = Address::BOOT_ROM_START + target_idx;
    assert_eq!(callee, Address(0o777507100), "Cold boot entry point must be 0o777507100");
}

#[test]
fn test_anti_cheating_genuine_display_queue_stream_provenance() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    // Initially display queue is empty; no characters emitted
    assert_eq!(cl.display_queue.filled(&bus), 0);
    let mut pump = MockStdioPump::new(Cursor::new(Vec::new()), Vec::new(), false);
    pump.pump_stdout(&mut bus, &mut cl).expect("Pump empty");
    assert!(pump.stdout.is_empty(), "Stdout must be empty when queue is empty");

    // Enqueue genuine display packet into bus memory
    let word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('Z' as u32);
    let put_before = cl.display_queue.put_index(&bus);
    assert!(cl.display_queue.put_word(&mut bus, word));
    assert_eq!(cl.display_queue.put_index(&bus), put_before + 1);

    // Drain and verify take_index increments
    let take_before = cl.display_queue.take_index(&bus);
    pump.pump_stdout(&mut bus, &mut cl).expect("Pump stdout");
    assert_eq!(cl.display_queue.take_index(&bus), take_before + 1);
    assert_eq!(pump.stdout, b"Z");
}

#[test]
fn test_anti_cheating_no_fake_string_injectors() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

    // Terminal grid cells must initially be all spaces
    for r in 0..TERM_ROWS {
        for c in 0..TERM_COLS {
            assert_eq!(cl.terminal.grid[r][c].ch, ' ', "Grid cell ({r}, {c}) must be space");
        }
    }
    assert!(cl.accumulator.transcript().is_empty(), "Transcript must initially be empty");
    assert!(!cl.has_prompt("FEP> "), "No fake FEP prompt before guest emits it");
}

#[test]
fn test_anti_cheating_genuine_cpu_cycles_and_pc_movement() {
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("Load PROM");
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

    let initial_pc = dbg.cpu.state.pc;
    assert_eq!(initial_pc.address, Address(0o777553140), "Authentic Solstice kernel reset entry");
    assert_eq!(initial_pc.phase, Phase::Even);

    for i in 1..=19 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Instruction step {i} must execute cleanly");
        assert_eq!(dbg.cpu.state.cycle_count, i as u64);
        assert!(!dbg.cpu.state.halted, "CPU must not halt during valid stepping");
    }

    // Step 20 hits DataType::Null at 0o777553163 and transitions cleanly to halted
    let step_res_20 = dbg.step_instruction();
    assert!(step_res_20.is_err(), "Step 20 must halt on DataType::Null");
    assert!(dbg.cpu.state.halted, "CPU must be halted after step 20");

    assert_ne!(dbg.cpu.state.pc, initial_pc, "PC must have advanced authentically");
}

// ============================================================================
// Section 6: Memory Limit & Performance Compliance (Host 1GB Limit) (Tests 27..28)
// ============================================================================

#[test]
fn test_memory_limit_1gb_compliance_streaming_pump() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // Verify SystemBus RAM chunk allocation is bounded to <= 128 chunks (64 MiB total)
    let chunks_allocated = bus.memory.allocated_chunks();
    assert!(chunks_allocated <= 128, "Allocated chunks must not exceed 128 (64 MiB host memory)");

    // Run 500 pump operations and verify bounded memory
    let input = Cursor::new(vec![b'A'; 500]);
    let mut pump = MockStdioPump::new(input, Vec::new(), false);

    for _ in 0..20 {
        let _ = pump.pump_stdin(&mut bus, &mut cl);
        while cl.keyboard_queue.take_word(&mut bus).is_some() {}
    }

    assert!(pump.pending_input.capacity() <= 1024, "Input buffer capacity must remain bounded");
    assert!(cl.accumulator.command_history.len() <= 128, "Command history must not exceed ring buffer capacity");
}

#[test]
fn test_streaming_performance_deterministic_completion_budget() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let start = Instant::now();
    let count = 10_000;

    for i in 0..count {
        let _ = cl.send_cold_load_key_with_modifiers(&mut bus, 0x41 + (i % 26), 0);
        let _ = cl.keyboard_queue.take_word(&mut bus);
    }

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(1), "10,000 queue operations must complete within 1s (took {:?})", elapsed);
}
