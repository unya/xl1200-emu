//! Symbolics 128-Bit Physical Shift-Register Keyboard Matrix & Keymap Translation.
//!
//! Replicates the authentic Symbolics physical keyboard hardware and scanning
//! protocol reverse-engineered in the `hanshuebner/symbolics-keyboard` project:
//! - Physical 128-bit serial shift-register matrix scanned via CLR, CLK, and DIN.
//! - Active-low switch contacts (`0` = pressed, `1` = released).
//! - Hardware latching switches (`Caps Lock` and `Mode Lock` / F-mode).
//! - Translation of modern PC/Mac/USB HID/SDL3 keycodes to authentic Symbolics
//!   scan codes (`#o000` - `#o177`).
//! - Dispatch of 16-bit Synchronous Line Board (SLB) console packets (`TYPE_KEY_DOWN`,
//!   `TYPE_KEY_UP`, `TYPE_ALL_KEYS_UP`).

use crate::hw::console_slb::{symbolics_scan_code, ConsoleSlbQueue};

/// Total bit capacity of the authentic Symbolics keyboard shift register.
pub const KEYBOARD_MATRIX_BITS: usize = 128;
/// Total byte count of the 128-bit shift register.
pub const KEYBOARD_MATRIX_BYTES: usize = KEYBOARD_MATRIX_BITS / 8; // 16 bytes

/// Physical 128-bit shift-register keyboard matrix.
///
/// On authentic Symbolics hardware, the Merlin Domino 8032 microcontroller or
/// Synchronous Line Board (SLB) interfaces with the keyboard over a 5-wire cable:
/// - GND, +5V
/// - CLR: Active-low clear/latch line. Pulsing low latches key switch contacts.
/// - CLK: Active-low shift clock. Advances the 128-bit shift register.
/// - DIN: Active-low serial data input. `0` = switch closed (key pressed),
///   `1` = switch open (idle).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SymbolicsKeyboardMatrix {
    /// 16 bytes representing 128 active-low switch contacts.
    /// Bit = 0 means pressed, Bit = 1 means released.
    raw_matrix: [u8; KEYBOARD_MATRIX_BYTES],
    /// Current bit pointer in the serial shift register (0..128).
    shift_pointer: usize,
    /// Mechanical latching Caps Lock switch state.
    pub caps_lock: bool,
    /// Mechanical latching Mode Lock switch state (toggles cursor F-mode).
    pub mode_lock: bool,
}

impl Default for SymbolicsKeyboardMatrix {
    fn default() -> Self {
        Self::new()
    }
}

impl SymbolicsKeyboardMatrix {
    /// Create a new keyboard matrix with all switches open/idle (all bits = 1).
    pub fn new() -> Self {
        Self {
            // All bits high (1) = active-low switches open / unpressed
            raw_matrix: [0xFF; KEYBOARD_MATRIX_BYTES],
            shift_pointer: 0,
            caps_lock: false,
            mode_lock: false,
        }
    }

    /// Reset all momentary key contacts to open/idle (high).
    /// Preserves mechanical latching switches (Caps Lock and Mode Lock).
    pub fn all_keys_up(&mut self) {
        let caps = self.caps_lock;
        let mode = self.mode_lock;
        self.raw_matrix = [0xFF; KEYBOARD_MATRIX_BYTES];
        self.set_caps_lock(caps);
        self.set_mode_lock(mode);
    }

    /// Query whether a specific 7-bit scan code (0..127) is currently pressed.
    #[inline]
    pub fn is_pressed(&self, scancode: u8) -> bool {
        let code = (scancode & 0x7F) as usize;
        let byte_idx = code / 8;
        let bit_idx = code % 8;
        (self.raw_matrix[byte_idx] & (1 << bit_idx)) == 0
    }

    /// Set the physical contact state for a 7-bit scan code.
    pub fn set_key_state(&mut self, scancode: u8, pressed: bool) {
        let code = (scancode & 0x7F) as usize;
        let byte_idx = code / 8;
        let bit_idx = code % 8;

        if pressed {
            // Active low: clear bit to 0
            self.raw_matrix[byte_idx] &= !(1 << bit_idx);
        } else {
            // Active low: set bit to 1
            self.raw_matrix[byte_idx] |= 1 << bit_idx;
        }

        // Keep latching switch flags in sync
        if scancode == symbolics_scan_code::CAPS_LOCK {
            self.caps_lock = pressed;
        } else if scancode == symbolics_scan_code::MODE_LOCK {
            self.mode_lock = pressed;
        }
    }

    /// Set the Caps Lock switch state.
    pub fn set_caps_lock(&mut self, locked: bool) {
        self.caps_lock = locked;
        let code = symbolics_scan_code::CAPS_LOCK as usize;
        let byte_idx = code / 8;
        let bit_idx = code % 8;
        if locked {
            self.raw_matrix[byte_idx] &= !(1 << bit_idx);
        } else {
            self.raw_matrix[byte_idx] |= 1 << bit_idx;
        }
    }

    /// Set the Mode Lock (F-mode) switch state.
    pub fn set_mode_lock(&mut self, locked: bool) {
        self.mode_lock = locked;
        let code = symbolics_scan_code::MODE_LOCK as usize;
        let byte_idx = code / 8;
        let bit_idx = code % 8;
        if locked {
            self.raw_matrix[byte_idx] &= !(1 << bit_idx);
        } else {
            self.raw_matrix[byte_idx] |= 1 << bit_idx;
        }
    }

    // --- Serial Shift Register Protocol (Hans Huebner's timing) ---

    /// Pulse the active-low CLR line: latches all switch contacts and resets
    /// shift register pointer to bit 0.
    pub fn pulse_clear(&mut self) {
        self.shift_pointer = 0;
    }

    /// Read current bit present on the active-low DIN line without clocking.
    /// Returns `true` if active/pressed (`0` on DIN), `false` if idle (`1` on DIN).
    #[inline]
    pub fn read_din_active(&self) -> bool {
        if self.shift_pointer >= KEYBOARD_MATRIX_BITS {
            return false;
        }
        let byte_idx = self.shift_pointer / 8;
        let bit_idx = self.shift_pointer % 8;
        (self.raw_matrix[byte_idx] & (1 << bit_idx)) == 0
    }

    /// Read raw electrical logic level on DIN line (`0` = active/pressed, `1` = idle).
    #[inline]
    pub fn read_din_raw_level(&self) -> u8 {
        if self.read_din_active() {
            0
        } else {
            1
        }
    }

    /// Pulse the active-low CLK line: advances the shift register by one bit.
    pub fn pulse_clock(&mut self) {
        self.shift_pointer = (self.shift_pointer + 1) % KEYBOARD_MATRIX_BITS;
    }

    /// Scan the entire 128-bit shift register into a 16-byte buffer, exactly
    /// matching `poll_keyboard()` in `symbolics.c`.
    pub fn poll_keyboard_bytes(&mut self) -> [u8; KEYBOARD_MATRIX_BYTES] {
        self.pulse_clear();
        let mut out = [0u8; KEYBOARD_MATRIX_BYTES];
        for slot in out.iter_mut().take(KEYBOARD_MATRIX_BYTES) {
            let mut byte_val = 0u8;
            for _bit_idx in 0..8 {
                byte_val >>= 1;
                if self.read_din_active() {
                    byte_val |= 0x80;
                }
                self.pulse_clock();
            }
            *slot = byte_val;
        }
        out
    }
}

/// Generic host key identifiers representing standard PC/Mac/USB keyboard keys.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum HostKey {
    // Alphanumeric
    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,

    // Punctuation & Symbols
    Minus, Equals, LeftBracket, RightBracket, Backslash,
    Semicolon, Quote, Backquote, Comma, Period, Slash,

    // Standard Editing & Whitespace
    Space, Return, Backspace, Tab, Escape, Delete,

    // Function keys (Symbolics F1-F12 mappings)
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,

    // Navigation & Editing Cluster
    Home, End, PageUp, PageDown,
    Up, Down, Left, Right,
    Insert,

    // Modifiers
    LeftCtrl, RightCtrl,
    LeftShift, RightShift,
    LeftAlt, RightAlt,
    LeftSuper, RightSuper, // Windows / Command keys
    Menu,                  // App / Context Menu

    // Locking Keys
    CapsLock, ScrollLock, NumLock,

    // Numeric Keypad
    Kp0, Kp1, Kp2, Kp3, Kp4, Kp5, Kp6, Kp7, Kp8, Kp9,
    KpPlus, KpMinus, KpMultiply, KpDivide, KpEnter, KpPeriod,
}

/// Keymap translator translating modern PC / Mac keyboard events into
/// authentic Symbolics 88-key scan codes.
pub struct SymbolicsKeyMapper;

impl SymbolicsKeyMapper {
    /// Map a `HostKey` to the authentic Symbolics scan code (`symbolics_scan_code`).
    ///
    /// Adopts Hans Huebner's `make-keymap.lisp` mapping:
    /// - `F1` $\rightarrow$ `Select`
    /// - `F2` $\rightarrow$ `Network`
    /// - `F3` $\rightarrow$ `Function`
    /// - `F4` $\rightarrow$ `Suspend`
    /// - `F5` $\rightarrow$ `Resume`
    /// - `F6` $\rightarrow$ `Abort`
    /// - `F7` $\rightarrow$ `SuperL`
    /// - `F8` $\rightarrow$ `HyperL`
    /// - `F9` $\rightarrow$ `Scroll`
    /// - `F10` $\rightarrow$ `ClearInput`
    /// - `F11` $\rightarrow$ `Complete`
    /// - `F12` $\rightarrow$ `Help`
    /// - `Delete` / `Backspace` $\rightarrow$ `RubOut` / `Backspace`
    /// - Keypad numbers $\rightarrow$ Symbolics shapes (`Circle`, `Square`, `Triangle`),
    ///   `Line`, `Page`, `Refresh`, `Symbol`
    pub fn host_key_to_symbolics(key: HostKey) -> Option<u8> {
        use symbolics_scan_code::*;
        Some(match key {
            // Letters
            HostKey::A => KEY_A,
            HostKey::B => KEY_B,
            HostKey::C => KEY_C,
            HostKey::D => KEY_D,
            HostKey::E => KEY_E,
            HostKey::F => KEY_F,
            HostKey::G => KEY_G,
            HostKey::H => KEY_H,
            HostKey::I => KEY_I,
            HostKey::J => KEY_J,
            HostKey::K => KEY_K,
            HostKey::L => KEY_L,
            HostKey::M => KEY_M,
            HostKey::N => KEY_N,
            HostKey::O => KEY_O,
            HostKey::P => KEY_P,
            HostKey::Q => KEY_Q,
            HostKey::R => KEY_R,
            HostKey::S => KEY_S,
            HostKey::T => KEY_T,
            HostKey::U => KEY_U,
            HostKey::V => KEY_V,
            HostKey::W => KEY_W,
            HostKey::X => KEY_X,
            HostKey::Y => KEY_Y,
            HostKey::Z => KEY_Z,

            // Digits
            HostKey::Num0 => KEY_0,
            HostKey::Num1 => KEY_1,
            HostKey::Num2 => KEY_2,
            HostKey::Num3 => KEY_3,
            HostKey::Num4 => KEY_4,
            HostKey::Num5 => KEY_5,
            HostKey::Num6 => KEY_6,
            HostKey::Num7 => KEY_7,
            HostKey::Num8 => KEY_8,
            HostKey::Num9 => KEY_9,

            // Punctuation
            HostKey::Minus => MINUS,
            HostKey::Equals => EQUAL,
            HostKey::LeftBracket => LBRACKET,
            HostKey::RightBracket => RBRACKET,
            HostKey::Backslash => BACKSLASH,
            HostKey::Semicolon => SEMICOLON,
            HostKey::Quote => QUOTE,
            HostKey::Backquote => BACKQUOTE,
            HostKey::Comma => COMMA,
            HostKey::Period => PERIOD,
            HostKey::Slash => SLASH,

            // Whitespace & Controls
            HostKey::Space => SPACE,
            HostKey::Return => RETURN,
            HostKey::Backspace => BACKSPACE,
            HostKey::Delete => RUB_OUT,
            HostKey::Tab => TAB,
            HostKey::Escape => ESCAPE,

            // Function Keys -> System Commands
            HostKey::F1 => SELECT,
            HostKey::F2 => NETWORK,
            HostKey::F3 => FUNCTION,
            HostKey::F4 => SUSPEND,
            HostKey::F5 => RESUME,
            HostKey::F6 => ABORT,
            HostKey::F7 => LEFT_SUPER,
            HostKey::F8 => LEFT_HYPER,
            HostKey::F9 => SCROLL,
            HostKey::F10 => CLEAR_INPUT,
            HostKey::F11 => COMPLETE,
            HostKey::F12 => HELP,

            // Navigation & Editing Cluster
            HostKey::Home => COMPLETE,
            HostKey::End => END,
            HostKey::PageUp => REPEAT,
            HostKey::PageDown => PAGE,
            HostKey::ScrollLock => SCROLL,

            // Modifiers
            HostKey::LeftCtrl => LEFT_CONTROL,
            HostKey::RightCtrl => RIGHT_CONTROL,
            HostKey::LeftShift => LEFT_SHIFT,
            HostKey::RightShift => RIGHT_SHIFT,
            HostKey::LeftAlt => LEFT_META,
            HostKey::RightAlt => RIGHT_META,
            HostKey::LeftSuper => LOCAL,        // Win / Command -> Local key
            HostKey::RightSuper => RIGHT_SUPER, // Right Win -> Super
            HostKey::Menu => RIGHT_HYPER,       // App / Context menu -> Hyper
            HostKey::CapsLock => CAPS_LOCK,

            // Keypad Special Keys (Shapes, Lisp commands, and Modifiers)
            HostKey::Kp0 => REFRESH,
            HostKey::Kp1 => END,
            HostKey::Kp2 => TRIANGLE,
            HostKey::Kp3 => CIRCLE,
            HostKey::Kp4 => SQUARE,
            HostKey::Kp5 => RIGHT_SYMBOL,
            HostKey::Kp6 => PAGE,
            HostKey::Kp7 => LINE,
            HostKey::Kp8 => LEFT_SYMBOL,
            HostKey::Kp9 => HELP,
            HostKey::KpPlus => RIGHT_HYPER,
            HostKey::KpMinus => BAR,
            HostKey::KpMultiply => COLON,
            HostKey::KpDivide => REPEAT,
            HostKey::KpPeriod => RIGHT_SUPER,
            HostKey::KpEnter => RETURN,

            // Arrow Keys
            HostKey::Left => LEFT_META,
            HostKey::Right => RIGHT_META,
            HostKey::Up => LEFT_SUPER,
            HostKey::Down => RIGHT_SUPER,

            _ => return None,
        })
    }

    /// Convert an ASCII character into a Symbolics scan code and required Shift state.
    pub fn ascii_to_symbolics(ch: char) -> Option<(u8, bool)> {
        use symbolics_scan_code::*;
        Some(match ch {
            'a'..='z' => {
                let offset = (ch as u8) - b'a';
                let code = Self::host_key_to_symbolics(match offset {
                    0 => HostKey::A, 1 => HostKey::B, 2 => HostKey::C, 3 => HostKey::D,
                    4 => HostKey::E, 5 => HostKey::F, 6 => HostKey::G, 7 => HostKey::H,
                    8 => HostKey::I, 9 => HostKey::J, 10 => HostKey::K, 11 => HostKey::L,
                    12 => HostKey::M, 13 => HostKey::N, 14 => HostKey::O, 15 => HostKey::P,
                    16 => HostKey::Q, 17 => HostKey::R, 18 => HostKey::S, 19 => HostKey::T,
                    20 => HostKey::U, 21 => HostKey::V, 22 => HostKey::W, 23 => HostKey::X,
                    24 => HostKey::Y, 25 => HostKey::Z, _ => unreachable!(),
                })?;
                (code, false)
            }
            'A'..='Z' => {
                let offset = (ch as u8) - b'A';
                let code = Self::host_key_to_symbolics(match offset {
                    0 => HostKey::A, 1 => HostKey::B, 2 => HostKey::C, 3 => HostKey::D,
                    4 => HostKey::E, 5 => HostKey::F, 6 => HostKey::G, 7 => HostKey::H,
                    8 => HostKey::I, 9 => HostKey::J, 10 => HostKey::K, 11 => HostKey::L,
                    12 => HostKey::M, 13 => HostKey::N, 14 => HostKey::O, 15 => HostKey::P,
                    16 => HostKey::Q, 17 => HostKey::R, 18 => HostKey::S, 19 => HostKey::T,
                    20 => HostKey::U, 21 => HostKey::V, 22 => HostKey::W, 23 => HostKey::X,
                    24 => HostKey::Y, 25 => HostKey::Z, _ => unreachable!(),
                })?;
                (code, true)
            }
            '0'..='9' => {
                let code = match ch {
                    '0' => KEY_0, '1' => KEY_1, '2' => KEY_2, '3' => KEY_3, '4' => KEY_4,
                    '5' => KEY_5, '6' => KEY_6, '7' => KEY_7, '8' => KEY_8, '9' => KEY_9,
                    _ => unreachable!(),
                };
                (code, false)
            }
            ' ' => (SPACE, false),
            '\r' | '\n' => (RETURN, false),
            '\t' => (TAB, false),
            '\x08' => (BACKSPACE, false),
            '\x1B' => (ESCAPE, false),
            '\x7F' => (RUB_OUT, false),
            '-' => (MINUS, false),
            '_' => (MINUS, true),
            '=' => (EQUAL, false),
            '+' => (EQUAL, true),
            '[' => (LBRACKET, false),
            '{' => (LBRACKET, true),
            ']' => (RBRACKET, false),
            '}' => (RBRACKET, true),
            '\\' => (BACKSLASH, false),
            '|' => (BAR, false),
            ';' => (SEMICOLON, false),
            ':' => (COLON, false),
            '\'' => (QUOTE, false),
            '"' => (QUOTE, true),
            ',' => (COMMA, false),
            '<' => (COMMA, true),
            '.' => (PERIOD, false),
            '>' => (PERIOD, true),
            '/' => (SLASH, false),
            '?' => (HELP, false),
            '`' => (BACKQUOTE, false),
            '~' => (BACKQUOTE, true),
            '!' => (KEY_1, true),
            '@' => (KEY_2, true),
            '#' => (KEY_3, true),
            '$' => (KEY_4, true),
            '%' => (KEY_5, true),
            '^' => (KEY_6, true),
            '&' => (KEY_7, true),
            '*' => (KEY_8, true),
            '(' => (KEY_9, true),
            ')' => (KEY_0, true),
            _ => return None,
        })
    }

    /// Process a host key press: updates matrix and pushes `TYPE_KEY_DOWN` into SLB queue.
    pub fn process_key_down(
        key: HostKey,
        queue: &mut ConsoleSlbQueue,
        matrix: &mut SymbolicsKeyboardMatrix,
    ) -> bool {
        if let Some(scancode) = Self::host_key_to_symbolics(key) {
            matrix.set_key_state(scancode, true);
            queue.enqueue_key_down(scancode);
            true
        } else {
            false
        }
    }

    /// Process a host key release: updates matrix and pushes `TYPE_KEY_UP` into SLB queue.
    pub fn process_key_up(
        key: HostKey,
        queue: &mut ConsoleSlbQueue,
        matrix: &mut SymbolicsKeyboardMatrix,
    ) -> bool {
        if let Some(scancode) = Self::host_key_to_symbolics(key) {
            matrix.set_key_state(scancode, false);
            queue.enqueue_key_up(scancode);
            true
        } else {
            false
        }
    }

    /// Process all keys up event (e.g. window focus lost).
    pub fn process_all_keys_up(
        queue: &mut ConsoleSlbQueue,
        matrix: &mut SymbolicsKeyboardMatrix,
    ) {
        matrix.all_keys_up();
        queue.enqueue_all_keys_up();
    }
}

#[cfg(feature = "gui")]
impl SymbolicsKeyMapper {
    /// Convert an SDL3 `Keycode` to `HostKey`.
    pub fn from_sdl_keycode(kc: sdl3::keyboard::Keycode) -> Option<HostKey> {
        use sdl3::keyboard::Keycode;
        Some(match kc {
            Keycode::A => HostKey::A,
            Keycode::B => HostKey::B,
            Keycode::C => HostKey::C,
            Keycode::D => HostKey::D,
            Keycode::E => HostKey::E,
            Keycode::F => HostKey::F,
            Keycode::G => HostKey::G,
            Keycode::H => HostKey::H,
            Keycode::I => HostKey::I,
            Keycode::J => HostKey::J,
            Keycode::K => HostKey::K,
            Keycode::L => HostKey::L,
            Keycode::M => HostKey::M,
            Keycode::N => HostKey::N,
            Keycode::O => HostKey::O,
            Keycode::P => HostKey::P,
            Keycode::Q => HostKey::Q,
            Keycode::R => HostKey::R,
            Keycode::S => HostKey::S,
            Keycode::T => HostKey::T,
            Keycode::U => HostKey::U,
            Keycode::V => HostKey::V,
            Keycode::W => HostKey::W,
            Keycode::X => HostKey::X,
            Keycode::Y => HostKey::Y,
            Keycode::Z => HostKey::Z,

            Keycode::_0 => HostKey::Num0,
            Keycode::_1 => HostKey::Num1,
            Keycode::_2 => HostKey::Num2,
            Keycode::_3 => HostKey::Num3,
            Keycode::_4 => HostKey::Num4,
            Keycode::_5 => HostKey::Num5,
            Keycode::_6 => HostKey::Num6,
            Keycode::_7 => HostKey::Num7,
            Keycode::_8 => HostKey::Num8,
            Keycode::_9 => HostKey::Num9,

            Keycode::Minus => HostKey::Minus,
            Keycode::Equals => HostKey::Equals,
            Keycode::LeftBracket => HostKey::LeftBracket,
            Keycode::RightBracket => HostKey::RightBracket,
            Keycode::Backslash => HostKey::Backslash,
            Keycode::Semicolon => HostKey::Semicolon,
            Keycode::Apostrophe => HostKey::Quote,
            Keycode::Grave => HostKey::Backquote,
            Keycode::Comma => HostKey::Comma,
            Keycode::Period => HostKey::Period,
            Keycode::Slash => HostKey::Slash,

            Keycode::Space => HostKey::Space,
            Keycode::Return => HostKey::Return,
            Keycode::Backspace => HostKey::Backspace,
            Keycode::Delete => HostKey::Delete,
            Keycode::Tab => HostKey::Tab,
            Keycode::Escape => HostKey::Escape,

            Keycode::F1 => HostKey::F1,
            Keycode::F2 => HostKey::F2,
            Keycode::F3 => HostKey::F3,
            Keycode::F4 => HostKey::F4,
            Keycode::F5 => HostKey::F5,
            Keycode::F6 => HostKey::F6,
            Keycode::F7 => HostKey::F7,
            Keycode::F8 => HostKey::F8,
            Keycode::F9 => HostKey::F9,
            Keycode::F10 => HostKey::F10,
            Keycode::F11 => HostKey::F11,
            Keycode::F12 => HostKey::F12,

            Keycode::Home => HostKey::Home,
            Keycode::End => HostKey::End,
            Keycode::PageUp => HostKey::PageUp,
            Keycode::PageDown => HostKey::PageDown,
            Keycode::ScrollLock => HostKey::ScrollLock,

            Keycode::LCtrl => HostKey::LeftCtrl,
            Keycode::RCtrl => HostKey::RightCtrl,
            Keycode::LShift => HostKey::LeftShift,
            Keycode::RShift => HostKey::RightShift,
            Keycode::LAlt => HostKey::LeftAlt,
            Keycode::RAlt => HostKey::RightAlt,
            Keycode::LGui => HostKey::LeftSuper,
            Keycode::RGui => HostKey::RightSuper,
            Keycode::Application => HostKey::Menu,
            Keycode::CapsLock => HostKey::CapsLock,

            Keycode::Kp0 => HostKey::Kp0,
            Keycode::Kp1 => HostKey::Kp1,
            Keycode::Kp2 => HostKey::Kp2,
            Keycode::Kp3 => HostKey::Kp3,
            Keycode::Kp4 => HostKey::Kp4,
            Keycode::Kp5 => HostKey::Kp5,
            Keycode::Kp6 => HostKey::Kp6,
            Keycode::Kp7 => HostKey::Kp7,
            Keycode::Kp8 => HostKey::Kp8,
            Keycode::Kp9 => HostKey::Kp9,
            Keycode::KpPlus => HostKey::KpPlus,
            Keycode::KpMinus => HostKey::KpMinus,
            Keycode::KpMultiply => HostKey::KpMultiply,
            Keycode::KpDivide => HostKey::KpDivide,
            Keycode::KpEnter => HostKey::KpEnter,
            Keycode::KpPeriod => HostKey::KpPeriod,

            Keycode::Left => HostKey::Left,
            Keycode::Right => HostKey::Right,
            Keycode::Up => HostKey::Up,
            Keycode::Down => HostKey::Down,
            Keycode::Insert => HostKey::Insert,

            _ => return None,
        })
    }
}
