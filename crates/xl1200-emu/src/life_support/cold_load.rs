//! Cold Load Stream Channel (`EmbColdLoadChannel`, Type 6).
//!
//! Provides the primary text console during cold booting, IFEP execution,
//! and emergency debugging, supporting display drawing opcodes and keyboard input.

use std::collections::VecDeque;
use std::io::Write;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::gui::TerminalState;
use crate::life_support::comm_area::{to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

/// Channel Type for Cold Load Stream (6).
pub const EMB_COLD_LOAD_CHANNEL_TYPE: u32 = 6;

/// Canonical window and character geometry.
pub const COLD_LOAD_DISPLAY_WIDTH: u32 = 640;
pub const COLD_LOAD_DISPLAY_HEIGHT: u32 = 384;
pub const COLD_LOAD_CHARACTER_WIDTH: u32 = 8;
pub const COLD_LOAD_LINE_HEIGHT: u32 = 16;
pub const COLD_LOAD_COLS: usize = 80;
pub const COLD_LOAD_ROWS: usize = 24;

/// Opcodes used by FEP / Cold-Load stream on display_output_queue.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ColdLoadOpcode {
    DrawChar,
    SetCursorpos,
    ClearRestOfLine,
    ClearRestOfWindow,
    DisplayLozengedString,
    LozengedChar,
    Beep,
    Select,
    Deselect,
    InputChar,
    SetSize,
    Unknown(u32),
}

impl ColdLoadOpcode {
    pub fn to_u32(self) -> u32 {
        match self {
            ColdLoadOpcode::DrawChar => 0o0000,
            ColdLoadOpcode::SetCursorpos => 0o0001,
            ColdLoadOpcode::ClearRestOfLine => 0o0002,
            ColdLoadOpcode::ClearRestOfWindow => 0o0003,
            ColdLoadOpcode::DisplayLozengedString => 0o0004,
            ColdLoadOpcode::LozengedChar => 0o0005,
            ColdLoadOpcode::Beep => 0o0012, // 10 decimal
            ColdLoadOpcode::Select => 0o0013,
            ColdLoadOpcode::Deselect => 0o0014,
            ColdLoadOpcode::InputChar => 0o0200,
            ColdLoadOpcode::SetSize => 0o0201,
            ColdLoadOpcode::Unknown(other) => other,
        }
    }
}

impl From<ColdLoadOpcode> for u32 {
    fn from(op: ColdLoadOpcode) -> Self {
        op.to_u32()
    }
}

impl From<u32> for ColdLoadOpcode {
    fn from(val: u32) -> Self {
        match val {
            0o0000 => ColdLoadOpcode::DrawChar,
            0o0001 => ColdLoadOpcode::SetCursorpos,
            0o0002 => ColdLoadOpcode::ClearRestOfLine,
            0o0003 => ColdLoadOpcode::ClearRestOfWindow,
            0o0004 => ColdLoadOpcode::DisplayLozengedString,
            0o0005 => ColdLoadOpcode::LozengedChar,
            0o0012 => ColdLoadOpcode::Beep,
            0o0013 => ColdLoadOpcode::Select,
            0o0014 => ColdLoadOpcode::Deselect,
            0o0200 => ColdLoadOpcode::InputChar,
            0o0201 => ColdLoadOpcode::SetSize,
            other => ColdLoadOpcode::Unknown(other),
        }
    }
}

/// Display packet decoded from a 32-bit word in the display output queue.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DisplayPacket {
    pub opcode: ColdLoadOpcode,
    pub modifiers: u16,
    pub arg: u32,
}

impl DisplayPacket {
    pub fn decode(word_val: u32) -> Self {
        let high_op = (word_val >> 24) & 0xFF;
        let (opcode_val, arg) = if high_op != 0 {
            (high_op, word_val & 0x00FF_FFFF)
        } else {
            let mid_op = (word_val >> 16) & 0xFF;
            if mid_op != 0 {
                (mid_op, word_val & 0xFFFF)
            } else {
                (0, word_val & 0x00FF_FFFF)
            }
        };
        Self {
            opcode: ColdLoadOpcode::from(opcode_val),
            modifiers: ((word_val >> 12) & 0xFFF) as u16,
            arg,
        }
    }
}

pub const COLD_LOAD_HISTORY_CAPACITY: usize = 128;

/// Output accumulator capturing stream transcript and command history ring buffer.
#[derive(Debug, Clone)]
pub struct OutputAccumulator {
    /// Linear stream transcript of all decoded characters.
    pub stream_transcript: String,
    /// Ring buffer of raw 32-bit display words matching EmbColdLoadChannel.command_history.
    pub command_history: VecDeque<u32>,
    /// Completed lines finalized by newline.
    pub completed_lines: Vec<String>,
}

impl Default for OutputAccumulator {
    fn default() -> Self {
        Self::new()
    }
}

impl OutputAccumulator {
    pub fn new() -> Self {
        Self {
            stream_transcript: String::with_capacity(4096),
            command_history: VecDeque::with_capacity(COLD_LOAD_HISTORY_CAPACITY),
            completed_lines: Vec::new(),
        }
    }

    pub fn record_raw_word(&mut self, word: u32) {
        if self.command_history.len() >= COLD_LOAD_HISTORY_CAPACITY {
            self.command_history.pop_front();
        }
        self.command_history.push_back(word);
    }

    pub fn append_char(&mut self, ch: char) {
        self.stream_transcript.push(ch);
        if ch == '\n' {
            let last_line = self.stream_transcript
                .lines()
                .last()
                .unwrap_or("")
                .trim_end();
            self.completed_lines.push(last_line.to_string());
        }
    }

    pub fn has_prompt(&self, prompt: &str) -> bool {
        self.stream_transcript.contains(prompt) || self.stream_transcript.ends_with(prompt)
    }

    pub fn contains_output(&self, substring: &str) -> bool {
        self.stream_transcript.contains(substring)
    }

    pub fn clear(&mut self) {
        self.stream_transcript.clear();
        self.command_history.clear();
        self.completed_lines.clear();
    }

    pub fn transcript(&self) -> &str {
        &self.stream_transcript
    }
}

pub mod lispm_char {
    pub const SK_NULL: u32 = 0o200;
    pub const SK_SUSPEND: u32 = 0o201;
    pub const SK_CLEAR_INPUT: u32 = 0o202;
    pub const SK_FUNCTION: u32 = 0o204;
    pub const SK_HELP: u32 = 0o206;
    pub const SK_RUBOUT: u32 = 0o207;       // 135: Delete / Rubout (0x87)
    pub const SK_BACKSPACE: u32 = 0o210;    // 136: Backspace (0x88)
    pub const SK_TAB: u32 = 0o211;          // 137: Tab (0x89)
    pub const SK_LINE: u32 = 0o212;         // 138: Linefeed / Line (0x8A)
    pub const SK_REFRESH: u32 = 0o213;
    pub const SK_PAGE: u32 = 0o214;         // 140: Formfeed / Page (0x8C)
    pub const SK_RETURN: u32 = 0o215;       // 141: Carriage Return / Return (0x8D)
    pub const SK_ABORT: u32 = 0o221;        // 145: Abort (0x91)
    pub const SK_RESUME: u32 = 0o222;
    pub const SK_END: u32 = 0o224;
    pub const SK_ESCAPE: u32 = 0o237;       // 159: Escape (0x9F)
    pub const SK_COMPLETE: u32 = 0o240;
}

pub mod modifier {
    pub const CONTROL: u16 = 1 << 0; // 0x001
    pub const META: u16 = 1 << 1;    // 0x002
    pub const SUPER: u16 = 1 << 2;   // 0x004
    pub const HYPER: u16 = 1 << 3;   // 0x008
    pub const SHIFT: u16 = 1 << 4;   // 0x010
}

#[inline]
pub fn cl_make_input_char_op(lispm_code: u32, modifiers: u16) -> u32 {
    (ColdLoadOpcode::InputChar.to_u32() << 24)
        | (((modifiers as u32) & 0xFFF) << 12)
        | (lispm_code & 0xFFF)
}

#[inline]
pub fn make_input_char_packet(char_code: u32, modifiers: u16) -> u32 {
    cl_make_input_char_op(char_code, modifiers)
}

/// Convert an ASCII/UTF-8 character to a Symbolics LispM character code per Sun-UX specification (`symbolics_characters.h`).
pub fn ascii_to_lispm_ux(ch: char) -> u32 {
    match ch {
        '\x08' => lispm_char::SK_BACKSPACE, // 0010 octal -> 0210 octal (136)
        '\t' => lispm_char::SK_TAB,         // 0011 octal -> 0211 octal (137)
        '\n' => lispm_char::SK_RETURN,      // 0012 octal -> 0215 octal (141, Unix newline executes FEP commands!)
        '\x0c' => lispm_char::SK_PAGE,      // 0014 octal -> 0214 octal (140)
        '\r' => lispm_char::SK_LINE,        // 0015 octal -> 0212 octal (138)
        '\x7f' => lispm_char::SK_RUBOUT,    // 0177 octal -> 0207 octal (135, Rubout)
        '\x1b' => lispm_char::SK_ESCAPE,    // 0033 octal -> 0237 octal (159, Escape)
        c if c.is_ascii() => c as u32,
        _ => 0,
    }
}

/// Convert a Symbolics LispM character code to an ASCII character per Sun-UX specification (`symbolics_characters.h`).
pub fn lispm_to_ascii_ux(code: u32) -> char {
    match code & 0xFF {
        lispm_char::SK_BACKSPACE => '\x08',
        lispm_char::SK_TAB => '\t',
        lispm_char::SK_RETURN => '\n',
        lispm_char::SK_PAGE => '\x0c',
        lispm_char::SK_LINE => '\r',
        lispm_char::SK_RUBOUT => '\x7f',
        lispm_char::SK_ABORT | lispm_char::SK_ESCAPE => '\x1b',
        c if (0o40..=0o176).contains(&c) => (c as u8) as char,
        other => (other as u8) as char,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InjectionStatus {
    Delivered,
    GatedBusy,
    GatedHalted,
    GatedError,
    QueueFull,
}

/// Cold Load Channel state and queues.
pub struct ColdLoadChannel {
    pub base_addr: Address,
    pub keyboard_queue: EmbQueue,
    pub display_queue: EmbQueue,
    pub pending_keys: VecDeque<char>,
    pub terminal: TerminalState,
    pub print_to_stdout: bool,
    pub accumulator: OutputAccumulator,
    pub lozenged_characters_left: usize,
    pub is_selected: bool,
    pub beep_count: usize,
    pub character_width: u32,
    pub line_height: u32,
    pub ansi_mode: bool,
    pub raw_tty_mode: bool,
}

impl ColdLoadChannel {
    /// Initialize the ColdLoadChannel in memory.
    pub fn init(bus: &mut SystemBus, base_addr: Address) -> Self {
        // Channel header:
        // [0]: type = 6
        // [1]: unit = 0
        // [2]: next = NULL
        // [3]: keyboard_input_queue
        // [4]: display_output_queue
        // [5]: display_width = 80
        // [6]: display_height = 24
        // [7]: character_width = 8
        // [8]: line_height = 16
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_COLD_LOAD_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        let kbd_queue_addr = base_addr + 80;
        let dsp_queue_addr = base_addr + 200;

        let keyboard_queue = EmbQueue::init(bus, kbd_queue_addr, 4, 32, -1);
        let display_queue = EmbQueue::init(bus, dsp_queue_addr, 4, 128, -1);

        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(kbd_queue_addr)));
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(dsp_queue_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 80));
        bus.write_word(base_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, 24));
        bus.write_word(base_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, 8));
        bus.write_word(base_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, 16));

        Self {
            base_addr,
            keyboard_queue,
            display_queue,
            pending_keys: VecDeque::new(),
            terminal: TerminalState::new(),
            print_to_stdout: true,
            accumulator: OutputAccumulator::new(),
            lozenged_characters_left: 0,
            is_selected: true,
            beep_count: 0,
            character_width: 8,
            line_height: 16,
            ansi_mode: true,
            raw_tty_mode: false,
        }
    }

    /// Check whether a prompt string appears on the terminal screen.
    pub fn has_prompt(&self, prompt: &str) -> bool {
        self.terminal.has_prompt(prompt)
    }

    /// Return formatted text of the terminal screen.
    pub fn screen_text(&self) -> String {
        self.terminal.screen_text()
    }

    /// Return the full transcript accumulated so far.
    pub fn transcript(&self) -> &str {
        self.accumulator.transcript()
    }

    /// Enqueue a keystroke for the guest to read.
    pub fn inject_keystroke(&mut self, ch: char) {
        self.pending_keys.push_back(ch);
    }

    /// Assert ColdLoadInputSignal (bit 0) in host_to_guest_signals.
    pub fn assert_input_signal(&self, bus: &mut SystemBus) {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
        bus.write_word(
            comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, cur | crate::life_support::comm_area::signal::ColdLoadInputSignal),
        );
    }

    /// Send a keystroke with modifiers into the guest keyboard queue.
    pub fn send_cold_load_key_with_modifiers(&mut self, bus: &mut SystemBus, char_code: u32, modifiers: u16) -> bool {
        let command = make_input_char_packet(char_code, modifiers);
        let was_empty = self.keyboard_queue.filled(bus) == 0;
        let ok = self.keyboard_queue.put_word(bus, command);
        if ok && was_empty {
            self.assert_input_signal(bus);
        }
        ok
    }

    /// Send an entire string using Sun-UX translation into the guest keyboard queue.
    pub fn send_cold_load_string(&mut self, bus: &mut SystemBus, s: &str) -> bool {
        for ch in s.chars() {
            let code = ascii_to_lispm_ux(ch);
            if !self.send_cold_load_key_with_modifiers(bus, code, 0) {
                return false;
            }
        }
        true
    }

    /// Send a single Symbolics character code into the guest keyboard queue.
    pub fn send_key(&mut self, bus: &mut SystemBus, lispm_char: u32) -> bool {
        self.send_cold_load_key_with_modifiers(bus, lispm_char, 0)
    }

    /// Send an ASCII/UTF-8 character into the guest keyboard queue.
    pub fn send_char(&mut self, bus: &mut SystemBus, ch: char) -> bool {
        let lispm_code = ascii_to_lispm_char(ch);
        self.send_key(bus, lispm_code)
    }

    /// Send an entire string followed by carriage return into the guest keyboard queue.
    pub fn send_command(&mut self, bus: &mut SystemBus, cmd: &str) -> bool {
        for ch in cmd.chars() {
            if !self.send_char(bus, ch) {
                return false;
            }
        }
        self.send_char(bus, '\r')
    }

    /// Read the current FEP status code from shared memory.
    pub fn fep_status(&self, bus: &SystemBus) -> crate::life_support::comm_area::FEPStatus {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.status
    }

    /// Check if the FEP is busy processing a command.
    pub fn is_fep_busy(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.busy
    }

    /// Check if the FEP has flagged an error.
    pub fn is_fep_error(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.error
    }

    /// Check whether FEP is running at prompt and ready for input.
    pub fn is_prompt_ready(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.is_prompt_ready()
    }

    /// Check whether input injection is permissible under flow control rules:
    /// `fep_status == Running && !busy && !error && space > 0`.
    pub fn can_inject_input(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.status == crate::life_support::comm_area::FEPStatus::Running
            && !status.busy
            && !status.error
            && self.keyboard_queue.space(bus) > 0
    }

    /// Send a single character with flow control gating.
    pub fn send_char_gated(&mut self, bus: &mut SystemBus, ch: char) -> InjectionStatus {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        if status.status == crate::life_support::comm_area::FEPStatus::Halted {
            return InjectionStatus::GatedHalted;
        }
        if status.error {
            return InjectionStatus::GatedError;
        }
        if status.busy {
            return InjectionStatus::GatedBusy;
        }
        if self.keyboard_queue.space(bus) == 0 {
            return InjectionStatus::QueueFull;
        }

        let lispm_code = match ch {
            '\r' | '\n' => lispm_char::SK_RETURN,
            '\x7f' | '\x08' => lispm_char::SK_RUBOUT,
            '\x1b' => lispm_char::SK_ESCAPE,
            other => ascii_to_lispm_ux(other),
        };
        let ok = self.send_cold_load_key_with_modifiers(bus, lispm_code, 0);
        if ok {
            InjectionStatus::Delivered
        } else {
            InjectionStatus::QueueFull
        }
    }

    /// Step gated injection from pending_keys into keyboard_queue.
    pub fn pump_pending_input(&mut self, bus: &mut SystemBus) {
        while let Some(&ch) = self.pending_keys.front() {
            match self.send_char_gated(bus, ch) {
                InjectionStatus::Delivered => {
                    self.pending_keys.pop_front();
                }
                _ => break,
            }
        }
    }

    /// Poll cold load queues: deliver pending keystrokes and process display output opcodes.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        // Feed keyboard input
        while let Some(&ch) = self.pending_keys.front() {
            if self.send_char(bus, ch) {
                self.pending_keys.pop_front();
            } else {
                break;
            }
        }

        // Consume display output
        while let Some(word_val) = self.display_queue.take_word(bus) {
            self.process_display_word(word_val);
        }
    }

    /// Process a single 32-bit display command word, optionally writing formatted output to a writer.
    pub fn process_display_word_to_writer<W: Write>(
        &mut self,
        word_val: u32,
        writer: &mut W,
    ) -> std::io::Result<()> {
        self.process_display_word_internal(word_val, Some(writer))
    }

    /// Drain all pending display queue words to the specified writer, flushing at completion.
    pub fn drain_display_to_writer<W: Write>(
        &mut self,
        bus: &mut SystemBus,
        writer: &mut W,
    ) -> std::io::Result<usize> {
        let mut count = 0;
        while let Some(word_val) = self.display_queue.take_word(bus) {
            self.process_display_word_to_writer(word_val, writer)?;
            count += 1;
        }
        writer.flush()?;
        Ok(count)
    }

    /// Process a single 32-bit display command word from the display queue.
    ///
    /// Canonical encoding puts opcode in bits <31:24> and argument in bits <23:0>.
    /// For backwards compatibility with legacy test words, bits <23:16> are also checked.
    pub fn process_display_word(&mut self, word_val: u32) {
        if self.print_to_stdout {
            let mut stdout = std::io::stdout();
            let _ = self.process_display_word_internal(word_val, Some(&mut stdout));
        } else {
            let _ = self.process_display_word_internal::<std::io::Sink>(word_val, None);
        }
    }

    fn process_display_word_internal<W: Write>(
        &mut self,
        word_val: u32,
        mut writer: Option<&mut W>,
    ) -> std::io::Result<()> {
        self.accumulator.record_raw_word(word_val);
        let packet = DisplayPacket::decode(word_val);

        match packet.opcode {
            ColdLoadOpcode::DrawChar => {
                let lispm_code = packet.arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);
                if self.lozenged_characters_left > 0 {
                    self.lozenged_characters_left -= 1;
                    self.terminal.draw_lozenged_char(ch);
                    if let Some(w) = writer.as_deref_mut() {
                        if self.ansi_mode {
                            write!(w, "\x1b[7m{}\x1b[0m", ch)?;
                        } else {
                            write!(w, "[{}]", ch)?;
                        }
                        let _ = w.flush();
                    }
                } else {
                    self.terminal.draw_char(ch);
                    if let Some(w) = writer.as_deref_mut() {
                        if self.raw_tty_mode && ch == '\n' {
                            write!(w, "\r\n")?;
                        } else {
                            write!(w, "{}", ch)?;
                        }
                        let _ = w.flush();
                    }
                }
                self.accumulator.append_char(ch);
            }
            ColdLoadOpcode::SetCursorpos => {
                let raw_x = (packet.arg & 0xFFF) as usize;
                let raw_y = ((packet.arg >> 12) & 0xFFF) as usize;
                let cw = (self.character_width as usize).max(1);
                let lh = (self.line_height as usize).max(1);
                let x = (raw_x / cw).min(crate::gui::terminal::TERM_COLS - 1);
                let y = (raw_y / lh).min(crate::gui::terminal::TERM_ROWS - 1);
                self.terminal.set_cursor(x, y);
                if let Some(w) = writer.as_deref_mut() {
                    if self.ansi_mode {
                        write!(w, "\x1b[{};{}H", y + 1, x + 1)?;
                    }
                    let _ = w.flush();
                }
            }
            ColdLoadOpcode::ClearRestOfLine => {
                self.terminal.clear_rest_of_line();
                if let Some(w) = writer.as_deref_mut() {
                    if self.ansi_mode {
                        write!(w, "\x1b[K")?;
                    }
                    let _ = w.flush();
                }
            }
            ColdLoadOpcode::ClearRestOfWindow => {
                self.terminal.clear_rest_of_window();
                self.terminal.run_lights = 0;
                if let Some(w) = writer.as_deref_mut() {
                    if self.ansi_mode {
                        write!(w, "\x1b[J")?;
                    }
                    let _ = w.flush();
                }
            }
            ColdLoadOpcode::DisplayLozengedString => {
                self.lozenged_characters_left = (packet.arg & 0x00FF_FFFF) as usize;
            }
            ColdLoadOpcode::LozengedChar => {
                let lispm_code = packet.arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);
                self.terminal.draw_lozenged_char(ch);
                if self.lozenged_characters_left > 0 {
                    self.lozenged_characters_left -= 1;
                }
                self.accumulator.append_char(ch);
                if let Some(w) = writer.as_deref_mut() {
                    if self.ansi_mode {
                        write!(w, "\x1b[7m{}\x1b[0m", ch)?;
                    } else {
                        write!(w, "[{}]", ch)?;
                    }
                    let _ = w.flush();
                }
            }
            ColdLoadOpcode::Beep => {
                self.terminal.beep();
                self.beep_count += 1;
                if let Some(w) = writer.as_mut() {
                    write!(w, "\x07")?;
                    let _ = w.flush();
                }
            }
            ColdLoadOpcode::Select => {
                self.is_selected = true;
                self.lozenged_characters_left = 0;
            }
            ColdLoadOpcode::Deselect => {
                self.is_selected = false;
            }
            _ => {}
        }
        Ok(())
    }
}

/// Convert an ASCII/UTF-8 character to a Symbolics LispM character code (MacIvory table).
///
/// Matches `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c`.
pub fn ascii_to_lispm_char(ch: char) -> u32 {
    match ch {
        '\r' => 0o215,   // Return
        '\n' => 0o212,   // Line
        '\t' => 0o211,   // Tab
        '\x08' => 0o210, // Backspace
        '\x7f' => 0o177, // Rubout
        '\x1b' => 0o237, // Abort
        c if c.is_ascii() => c as u32,
        _ => 0,
    }
}

/// Convert a Symbolics LispM character code to an ASCII/UTF-8 character.
///
/// Matches `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c` and Sun-UX extensions.
pub fn lispm_to_ascii_char(code: u32) -> char {
    match code & 0xFF {
        0o215 => '\n',   // Symbolics Return (141) -> newline
        0o212 => '\n',   // Symbolics Line (138) -> newline
        0o211 => '\t',   // Tab (137)
        0o210 => '\x08', // Symbolics Backspace (136)
        0o207 => '\x7f', // Symbolics Rubout (135) -> Rubout / DEL
        0o177 => '\x08', // Rubout (127) -> backspace
        0o010 => '\x08', // ASCII BS (8) -> backspace
        0o012 => '\n',   // ASCII LF (10) -> newline
        0o015 => '\r',   // ASCII CR (13) -> carriage return
        0o237 => '\x1b', // Symbolics Abort -> Escape
        0o221 => '\x1b', // Symbolics Abort
        c if (0o40..=0o176).contains(&c) => (c as u8) as char,
        other => (other as u8) as char,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AutobootError {
    FepHalted,
    FepError,
    QueueFull,
    Timeout,
}

#[derive(Debug, Clone)]
pub struct CommandExecutionResult {
    pub command: String,
    pub output_transcript: String,
    pub start_cycle: u64,
    pub end_cycle: u64,
    pub success: bool,
    pub error_detected: bool,
}

/// Scripted autoboot runner executing Cold Load commands with flow control gating.
#[derive(Debug, Clone)]
pub struct AutobootRunner {
    pub pending_input: VecDeque<char>,
    pub transcript: String,
    pub busy_wait_cycles: usize,
    pub poll_limit: usize,
    pub max_wait_cycles: u64,
}

impl Default for AutobootRunner {
    fn default() -> Self {
        Self::new(1000)
    }
}

impl AutobootRunner {
    pub fn new(poll_limit: usize) -> Self {
        Self {
            pending_input: VecDeque::new(),
            transcript: String::new(),
            busy_wait_cycles: 0,
            poll_limit,
            max_wait_cycles: 10_000,
        }
    }

    /// Enqueue a command string followed by carriage return ('\r')
    pub fn queue_command(&mut self, cmd: &str) {
        for ch in cmd.chars() {
            self.pending_input.push_back(ch);
        }
        self.pending_input.push_back('\r');
    }

    /// Step flow control injection matching autoboot.c:82-98.
    /// Returns Ok(true) if a command line was completed, Ok(false) if paused/gated, or Err.
    pub fn step_input(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> Result<bool, AutobootError> {
        let fep_st = cold_load.fep_status(bus);
        if fep_st == crate::life_support::comm_area::FEPStatus::Halted {
            return Err(AutobootError::FepHalted);
        }
        if cold_load.is_fep_error(bus) {
            return Err(AutobootError::FepError);
        }
        if cold_load.is_fep_busy(bus) {
            self.busy_wait_cycles += 1;
            return Ok(false);
        }

        while let Some(&ch) = self.pending_input.front() {
            if cold_load.keyboard_queue.space(bus) == 0 {
                return Ok(false);
            }
            let lispm_char = ascii_to_lispm_ux(ch);
            if cold_load.send_cold_load_key_with_modifiers(bus, lispm_char, 0) {
                self.pending_input.pop_front();
                if ch == '\r' || ch == '\n' {
                    return Ok(true);
                }
            } else {
                break;
            }
        }
        Ok(true)
    }

    /// Poll output queue and capture transcript into runner.
    pub fn poll_output(&mut self, bus: &mut SystemBus, cold_load: &mut ColdLoadChannel) {
        cold_load.poll(bus);
        self.transcript = cold_load.screen_text();
    }

    /// Check if cold load terminal or accumulator contains prompt.
    pub fn has_prompt(&self, cold_load: &ColdLoadChannel, prompt: &str) -> bool {
        cold_load.has_prompt(prompt)
    }

    /// Wait for prompt while stepping a Debugger instance.
    pub fn wait_for_prompt(
        &mut self,
        dbg: &mut crate::debugger::Debugger,
        prompt: &str,
    ) -> Result<u64, String> {
        let start = dbg.cpu.state.cycle_count;
        while dbg.cpu.state.cycle_count.saturating_sub(start) < self.max_wait_cycles {
            if let Some(ref ls) = dbg.life_support {
                if ls.cold_load.is_prompt_ready(&dbg.bus) && ls.cold_load.has_prompt(prompt) {
                    return Ok(dbg.cpu.state.cycle_count);
                }
            }
            dbg.step_instruction()
                .map_err(|e| format!("CPU error while waiting for prompt: {}", e))?;
            if dbg.cpu.state.halted {
                return Err(format!(
                    "CPU halted prematurely at cycle {}",
                    dbg.cpu.state.cycle_count
                ));
            }
        }
        Err(format!(
            "Timed out after {} cycles waiting for prompt '{}'",
            self.max_wait_cycles, prompt
        ))
    }

    /// Execute a command string via Debugger with flow control gating and capture response.
    pub fn execute_command(
        &mut self,
        dbg: &mut crate::debugger::Debugger,
        command_line: &str,
    ) -> Result<CommandExecutionResult, String> {
        let _ = self.wait_for_prompt(dbg, "FEP> ")?;
        let start_cycle = dbg.cpu.state.cycle_count;

        if let Some(ref mut ls) = dbg.life_support {
            ls.cold_load.accumulator.stream_transcript.clear();
        }

        let full_cmd = format!("{}\n", command_line.trim_end());
        for ch in full_cmd.chars() {
            let mut attempts = 0;
            loop {
                let status = {
                    let ls = dbg.life_support.as_mut().ok_or("No life support")?;
                    ls.cold_load.send_char_gated(&mut dbg.bus, ch)
                };
                match status {
                    InjectionStatus::Delivered => break,
                    InjectionStatus::GatedError => {
                        return Err("FEP signaled command error during injection".to_string())
                    }
                    InjectionStatus::GatedBusy | InjectionStatus::QueueFull => {
                        dbg.step_instruction().map_err(|e| format!("Step failed: {}", e))?;
                        attempts += 1;
                        if attempts > 10_000 {
                            return Err("Timed out waiting to deliver keystroke".to_string());
                        }
                    }
                    InjectionStatus::GatedHalted => {
                        return Err("FEP halted during injection".to_string())
                    }
                }
            }
        }

        let mut saw_busy = false;
        while dbg.cpu.state.cycle_count.saturating_sub(start_cycle) < self.max_wait_cycles {
            dbg.step_instruction().map_err(|e| format!("Step failed: {}", e))?;
            if dbg.cpu.state.halted {
                return Err(format!(
                    "CPU halted during command execution at cycle {}",
                    dbg.cpu.state.cycle_count
                ));
            }

            let (is_ready, is_error, has_prompt) = {
                let ls = dbg.life_support.as_ref().ok_or("No life support")?;
                (
                    ls.cold_load.is_prompt_ready(&dbg.bus),
                    ls.cold_load.is_fep_error(&dbg.bus),
                    ls.cold_load.has_prompt("FEP> "),
                )
            };

            if !is_ready {
                saw_busy = true;
            }

            if is_error {
                let output = dbg
                    .life_support
                    .as_ref()
                    .unwrap()
                    .cold_load
                    .accumulator
                    .stream_transcript
                    .clone();
                return Ok(CommandExecutionResult {
                    command: command_line.to_string(),
                    output_transcript: output,
                    start_cycle,
                    end_cycle: dbg.cpu.state.cycle_count,
                    success: false,
                    error_detected: true,
                });
            }

            if saw_busy && is_ready && has_prompt {
                let output = dbg
                    .life_support
                    .as_ref()
                    .unwrap()
                    .cold_load
                    .accumulator
                    .stream_transcript
                    .clone();
                return Ok(CommandExecutionResult {
                    command: command_line.to_string(),
                    output_transcript: output,
                    start_cycle,
                    end_cycle: dbg.cpu.state.cycle_count,
                    success: true,
                    error_detected: false,
                });
            }
        }

        Err(format!(
            "Command '{}' timed out after {} cycles",
            command_line, self.max_wait_cycles
        ))
    }
}


#[cfg(test)]
pub mod tests {
    use super::*;
    use ivory_rom::RomImage;

    #[test]
    fn test_ascii_to_lispm_conversion() {
        assert_eq!(ascii_to_lispm_char('\r'), 0o215);
        assert_eq!(ascii_to_lispm_char('\n'), 0o212);
        assert_eq!(ascii_to_lispm_char('A'), 0x41);
        assert_eq!(ascii_to_lispm_char(' '), 0x20);
        assert_eq!(ascii_to_lispm_char('\x7f'), 0o177);
    }

    #[test]
    fn test_lispm_to_ascii_conversion() {
        assert_eq!(lispm_to_ascii_char(0o215), '\n');
        assert_eq!(lispm_to_ascii_char(0o212), '\n');
        assert_eq!(lispm_to_ascii_char(0o211), '\t');
        assert_eq!(lispm_to_ascii_char(0o210), '\x08');
        assert_eq!(lispm_to_ascii_char(0o177), '\x08');
        assert_eq!(lispm_to_ascii_char(0x41), 'A');
        assert_eq!(lispm_to_ascii_char(0x20), ' ');
    }

    #[test]
    fn test_cold_load_send_key_and_signals() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
        assert!(cl.send_char(&mut bus, 'x'));
        assert_eq!(cl.keyboard_queue.filled(&bus), 1);

        let word = cl.keyboard_queue.take_word(&mut bus).unwrap();
        assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
        assert_eq!(word & 0xFF, 'x' as u32);
    }

    #[test]
    fn test_cold_load_opcode_extraction_high_byte() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
        cl.print_to_stdout = false;

        // DrawChar with opcode in bits <31:24>
        let cmd_draw = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('F' as u32);
        cl.process_display_word(cmd_draw);
        assert_eq!(cl.terminal.grid[0][0].ch, 'F');
        assert_eq!(cl.terminal.cursor_x, 1);

        // Draw Return 0o215 moves to next line
        let cmd_ret = (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215;
        cl.process_display_word(cmd_ret);
        assert_eq!(cl.terminal.cursor_x, 0);
        assert_eq!(cl.terminal.cursor_y, 1);

        // LozengedChar with opcode in bits <31:24>
        let cmd_loz = (ColdLoadOpcode::LozengedChar.to_u32() << 24) | ('Z' as u32);
        cl.process_display_word(cmd_loz);
        assert_eq!(cl.terminal.grid[1][0].ch, 'Z');
        assert!(cl.terminal.grid[1][0].lozenged);

        // Beep with opcode in bits <31:24>
        let cmd_beep = ColdLoadOpcode::Beep.to_u32() << 24;
        cl.process_display_word(cmd_beep);
        assert!(cl.terminal.bell_active);
    }

    #[test]
    fn test_cold_load_coordinate_unpacking() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
        cl.print_to_stdout = false;

        // Pixel coordinates: x = 160 (cell 20 = 160/8), y = 64 (cell 4 = 64/16)
        let raw_x = 160u32;
        let raw_y = 64u32;
        let arg = (raw_y << 12) | (raw_x & 0xFFF);
        let cmd_pos = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | arg;
        cl.process_display_word(cmd_pos);

        assert_eq!(cl.terminal.cursor_x, 20);
        assert_eq!(cl.terminal.cursor_y, 4);
    }

    #[test]
    fn test_cold_load_queue_relocation() {
        let mut bus = SystemBus::new(RomImage::empty());
        let cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

        // Queues must be relocated to base + 80 (kbd) and base + 200 (dsp)
        // to avoid collision with progress_note (words 9..=76)
        assert_eq!(cl.keyboard_queue.base_addr, Address(0o1000 + 80));
        assert_eq!(cl.display_queue.base_addr, Address(0o1000 + 200));

        // Pointers in channel header at offsets 3 and 4 match
        let kbd_ptr = bus.read_word(Address(0o1000 + 3)).data();
        let dsp_ptr = bus.read_word(Address(0o1000 + 4)).data();
        assert_eq!(kbd_ptr, to_emb_ptr(Address(0o1000 + 80)));
        assert_eq!(dsp_ptr, to_emb_ptr(Address(0o1000 + 200)));
    }

    #[test]
    fn test_cold_load_has_prompt_and_screen_text() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
        cl.print_to_stdout = false;

        for c in "FEP> ".chars() {
            let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (c as u32);
            cl.process_display_word(cmd);
        }

        assert!(cl.has_prompt("FEP> "));
        assert_eq!(cl.screen_text(), "FEP>\n");
    }

    #[test]
    fn test_ascii_to_lispm_ux_conversions() {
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

        assert_eq!(lispm_to_ascii_ux(0o215), '\n');
        assert_eq!(lispm_to_ascii_ux(0o212), '\r');
        assert_eq!(lispm_to_ascii_ux(0o207), '\x7f');
        assert_eq!(lispm_to_ascii_ux(0o210), '\x08');
        assert_eq!(lispm_to_ascii_ux(0o211), '\t');
        assert_eq!(lispm_to_ascii_ux(0o214), '\x0c');
        assert_eq!(lispm_to_ascii_ux(0o237), '\x1b');
    }

    #[test]
    fn test_display_packet_decoding_and_accumulator() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
        cl.print_to_stdout = false;

        // Opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12
        let p_draw = DisplayPacket::decode((ColdLoadOpcode::DrawChar.to_u32() << 24) | 'H' as u32);
        assert_eq!(p_draw.opcode, ColdLoadOpcode::DrawChar);
        assert_eq!(p_draw.arg, 'H' as u32);

        let p_pos = DisplayPacket::decode((ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (16 << 12) | 32);
        assert_eq!(p_pos.opcode, ColdLoadOpcode::SetCursorpos);

        let p_lozs = DisplayPacket::decode((ColdLoadOpcode::DisplayLozengedString.to_u32() << 24) | 3);
        assert_eq!(p_lozs.opcode, ColdLoadOpcode::DisplayLozengedString);
        assert_eq!(p_lozs.arg, 3);

        let p_sel = DisplayPacket::decode(ColdLoadOpcode::Select.to_u32() << 24);
        assert_eq!(p_sel.opcode, ColdLoadOpcode::Select);

        let p_desel = DisplayPacket::decode(ColdLoadOpcode::Deselect.to_u32() << 24);
        assert_eq!(p_desel.opcode, ColdLoadOpcode::Deselect);

        // Process display words
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | 'H' as u32);
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | 'i' as u32);
        cl.process_display_word((ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215);

        assert_eq!(cl.accumulator.completed_lines.len(), 1);
        assert_eq!(cl.accumulator.completed_lines[0], "Hi");
        assert!(cl.accumulator.contains_output("Hi"));
        assert_eq!(cl.accumulator.command_history.len(), 3);
    }

    #[test]
    fn test_send_cold_load_key_with_modifiers_and_flow_control() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));

        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        // Setup FEP Running, !busy, !error
        bus.write_word(
            comm_base + crate::life_support::comm_area::slot::FEP_STATUS,
            Word::new(CdrCode::Next, DataType::Fixnum, crate::life_support::comm_area::FepCommStatus::new(crate::life_support::comm_area::FEPStatus::Running).to_u32()),
        );

        assert!(cl.can_inject_input(&bus));
        assert!(cl.is_prompt_ready(&bus));
        assert!(!cl.is_fep_busy(&bus));
        assert!(!cl.is_fep_error(&bus));

        let ok = cl.send_cold_load_key_with_modifiers(&mut bus, 'Z' as u32, modifier::CONTROL | modifier::META);
        assert!(ok);
        assert_eq!(cl.keyboard_queue.filled(&bus), 1);

        let word = cl.keyboard_queue.take_word(&mut bus).unwrap();
        assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
        assert_eq!((word >> 12) & 0xFFF, (modifier::CONTROL | modifier::META) as u32);
        assert_eq!(word & 0xFF, 'Z' as u32);

        // String injection
        assert!(cl.send_cold_load_string(&mut bus, "Show Status\n"));
    }
}

