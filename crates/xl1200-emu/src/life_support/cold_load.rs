//! Cold Load Stream Channel (`EmbColdLoadChannel`, Type 6).
//!
//! Provides the primary text console during cold booting, IFEP execution,
//! and emergency debugging, supporting display drawing opcodes and keyboard input.

use std::collections::VecDeque;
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

/// Cold Load Channel state and queues.
pub struct ColdLoadChannel {
    pub base_addr: Address,
    pub keyboard_queue: EmbQueue,
    pub display_queue: EmbQueue,
    pub pending_keys: VecDeque<char>,
    pub terminal: TerminalState,
    pub print_to_stdout: bool,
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

    /// Enqueue a keystroke for the guest to read.
    pub fn inject_keystroke(&mut self, ch: char) {
        self.pending_keys.push_back(ch);
    }

    /// Send a single Symbolics character code into the guest keyboard queue.
    pub fn send_key(&mut self, bus: &mut SystemBus, lispm_char: u32) -> bool {
        let command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
        let was_empty = self.keyboard_queue.filled(bus) == 0;
        let ok = self.keyboard_queue.put_word(bus, command);
        if ok && was_empty {
            // Assert host-to-guest signal (bit 0 for cold load input)
            let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
            let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
            bus.write_word(
                comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS,
                Word::new(CdrCode::Next, DataType::Fixnum, cur | crate::life_support::comm_area::signal::ColdLoadInputSignal),
            );
        }
        ok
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

    /// Process a single 32-bit display command word from the display queue.
    ///
    /// Canonical encoding puts opcode in bits <31:24> and argument in bits <23:0>.
    /// For backwards compatibility with legacy test words, bits <23:16> are also checked.
    pub fn process_display_word(&mut self, word_val: u32) {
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
        let opcode = ColdLoadOpcode::from(opcode_val);

        match opcode {
            ColdLoadOpcode::DrawChar => {
                let lispm_code = arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);
                self.terminal.draw_char(ch);
                if self.print_to_stdout {
                    print!("{ch}");
                    use std::io::Write;
                    let _ = std::io::stdout().flush();
                }
            }
            ColdLoadOpcode::SetCursorpos => {
                let raw_x = (arg & 0xFFF) as usize;
                let raw_y = ((arg >> 12) & 0xFFF) as usize;
                let x = raw_x / 8;
                let y = raw_y / 16;
                self.terminal.set_cursor(x, y);
            }
            ColdLoadOpcode::ClearRestOfLine => {
                self.terminal.clear_rest_of_line();
                if self.print_to_stdout {
                    print!("\x1b[K");
                }
            }
            ColdLoadOpcode::ClearRestOfWindow => {
                self.terminal.clear_rest_of_window();
                if self.print_to_stdout {
                    print!("\x1b[J");
                }
            }
            ColdLoadOpcode::LozengedChar => {
                let lispm_code = arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);
                self.terminal.draw_lozenged_char(ch);
                if self.print_to_stdout {
                    print!("[{ch}]");
                }
            }
            ColdLoadOpcode::Beep => {
                self.terminal.beep();
                if self.print_to_stdout {
                    print!("\x07");
                }
            }
            _ => {}
        }
    }
}

/// Convert an ASCII/UTF-8 character to a Symbolics LispM character code.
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
/// Matches `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c`.
pub fn lispm_to_ascii_char(code: u32) -> char {
    match code & 0xFF {
        0o215 => '\n',   // Symbolics Return (141) -> newline
        0o212 => '\n',   // Symbolics Line (138) -> newline
        0o211 => '\t',   // Tab (137)
        0o210 => '\x08', // Symbolics Backspace (136)
        0o177 => '\x08', // Rubout (127) -> backspace
        0o010 => '\x08', // ASCII BS (8) -> backspace
        0o012 => '\n',   // ASCII LF (10) -> newline
        0o015 => '\r',   // ASCII CR (13) -> carriage return
        0o237 => '\x1b', // Symbolics Abort -> Escape
        c if (0o40..=0o176).contains(&c) => (c as u8) as char,
        other => (other as u8) as char,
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
}
