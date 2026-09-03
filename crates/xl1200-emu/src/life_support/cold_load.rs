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

/// Opcodes used by FEP / Cold-Load stream on display_output_queue.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum ColdLoadOpcode {
    DrawChar = 0o0000,
    SetCursorpos = 0o0001,
    ClearRestOfLine = 0o0002,
    ClearRestOfWindow = 0o0003,
    DisplayLozengedString = 0o0004,
    LozengedChar = 0o0005,
    Beep = 0o0012,
    Select = 0o0013,
    Deselect = 0o0014,
    InputChar = 0o0200,
    Unknown(u32),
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

        let kbd_queue_addr = base_addr + 32;
        let dsp_queue_addr = base_addr + 96;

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

    /// Enqueue a keystroke for the guest to read.
    pub fn inject_keystroke(&mut self, ch: char) {
        self.pending_keys.push_back(ch);
    }

    /// Poll cold load queues: deliver pending keystrokes and process display output opcodes.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        // Feed keyboard input
        while let Some(&ch) = self.pending_keys.front() {
            if self.keyboard_queue.put_word(bus, ch as u32) {
                self.pending_keys.pop_front();
            } else {
                break;
            }
        }

        // Consume display output
        while let Some(word_val) = self.display_queue.take_word(bus) {
            let opcode_val = (word_val >> 16) & 0xFFFF;
            let arg = word_val & 0xFFFF;
            let opcode = ColdLoadOpcode::from(opcode_val);

            match opcode {
                ColdLoadOpcode::DrawChar => {
                    let ch = (arg & 0xFF) as u8 as char;
                    self.terminal.draw_char(ch);
                    if self.print_to_stdout {
                        print!("{ch}");
                        use std::io::Write;
                        let _ = std::io::stdout().flush();
                    }
                }
                ColdLoadOpcode::SetCursorpos => {
                    let x = ((arg >> 8) & 0xFF) as usize;
                    let y = (arg & 0xFF) as usize;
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
                    let ch = (arg & 0xFF) as u8 as char;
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
}
