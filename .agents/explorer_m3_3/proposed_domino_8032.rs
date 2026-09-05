//! Domino Intel 8032 Microcontroller & NXP1000 Headless Serial Console.
//!
//! Simulates the onboard Intel 8032 supervisory microcontroller (MCS-51 architecture)
//! and the headless serial console environment of the Symbolics NXP1000 departmental
//! compute server (`%SYSTEM-TYPE-NXP1000 = 0o1015` / `0x20D`).
//!
//! # Architecture
//! - Chassis 2-position Debug Switch (`Normal` vs `Debug`).
//!   - `Normal`: Unattended server mode. Auto-reboots on trap/condition, bypassing serial prompt.
//!   - `Debug`: Maintenance & triage mode. Routes cold load stream and interactive FEP prompt
//!     (`FEP> `) to serial port.
//! - ASCII Terminal `Control-_` (`0x1F`) Symbolics escape sequence translator:
//!   Maps ASCII terminal inputs to Symbolics system keys (`ABORT`, `RESUME`, `COMPLETE`,
//!   `SELECT`, `FUNCTION`, `REFRESH`, `CLEAR-INPUT`, etc.).
//! - Sticky modifier key state tracking (`Control`, `Meta`, `Shift`).
//! - 8032 Real-time battery-backed calendar clock and reset register (`%domino-reset-register`).

/// ASCII Control-_ character code (0x1F, Unit Separator).
pub const CTRL_UNDERSCORE: u8 = 0x1F;

/// ASCII Control-^ character code (0x1E, Record Separator) for sticky Control toggle.
pub const CTRL_CARET: u8 = 0x1E;

/// ASCII Escape / Control-[ character code (0x1B) for sticky Meta toggle.
pub const CTRL_LBRACKET: u8 = 0x1B;

/// ASCII Control-@ (0x00, Null) for sticky Shift toggle.
pub const CTRL_AT: u8 = 0x00;

/// Domino Reset Register PMA address.
pub const DOMINO_RESET_REG_ADDR: u32 = 0x0A00_0000;

/// Domino Electronic Serial & ECO Register address.
pub const DOMINO_ECO_REG_ADDR: u32 = 0x0088_0036;

/// Symbolics Key Code Definitions.
pub mod symbolics_key {
    pub const SELECT: u8 = 0x01;
    pub const NETWORK: u8 = 0x02;
    pub const FUNCTION: u8 = 0x03;
    pub const REFRESH: u8 = 0x04;
    pub const ABORT: u8 = 0x05;
    pub const BREAK: u8 = 0x06;
    pub const RESUME: u8 = 0x07;
    pub const CLEAR_INPUT: u8 = 0x08;
    pub const RETURN: u8 = 0x0D;
    pub const END: u8 = 0x0F;
    pub const SPACE: u8 = 0x20;
    pub const COMPLETE: u8 = 0x27;
    pub const LINE: u8 = 0x2F;
    pub const PAGE: u8 = 0x37;
    pub const BACKSPACE: u8 = 0x3F;
    pub const HELP_QUERY: u8 = 0x3F; // '?'
    pub const ESCAPE: u8 = 0x50;
    pub const SQUARE: u8 = 0x52;
    pub const CIRCLE: u8 = 0x53;
    pub const TRIANGLE: u8 = 0x54;
    pub const SCROLL: u8 = 0x06;
}

/// Modifier Bitmasks for 16-bit tagged keystrokes.
pub mod modifier_mask {
    pub const SHIFT: u16 = 0x0100;
    pub const CONTROL: u16 = 0x0200;
    pub const META: u16 = 0x0400;
    pub const SUPER: u16 = 0x0800;
    pub const HYPER: u16 = 0x1000;
}

/// Domino Reset Register bitfields (`%domino-reset-register`).
pub mod reset_reg_bits {
    /// Bit 0: Heartbeat LED (driven by bit 20 of Ivory microsecond clock).
    pub const HEARTBEAT_LED: u32 = 1 << 0;
    /// Bit 1: Cache Enable flag (`%%domino-cache-enable`).
    pub const CACHE_ENABLE: u32 = 1 << 1;
    /// Bit 2: System Run Light.
    pub const RUN_LIGHT: u32 = 1 << 2;
    /// Bit 3: Software Reset request.
    pub const SW_RESET: u32 = 1 << 3;
}

/// Hardware position of the front-panel Debug Switch on NXP1000 chassis.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DebugSwitchPosition {
    /// Normal unattended server operation: auto-reboots on crash, bypasses serial prompt.
    Normal,
    /// Maintenance / diagnostic triage mode: drops into interactive serial FEP prompt.
    Debug,
}

impl Default for DebugSwitchPosition {
    fn default() -> Self {
        DebugSwitchPosition::Normal
    }
}

// ============================================================================
// NXP1000 Headless Serial Console Translator
// ============================================================================

/// Translates standard ASCII terminal keystrokes into Symbolics Genera keys
/// via the `Control-_` escape protocol, tracking Debug Switch and modifier state.
#[derive(Debug)]
pub struct Nxp1000SerialConsole {
    /// Front panel 2-position Debug Switch state.
    pub debug_switch: DebugSwitchPosition,
    /// Whether an escape prefix (`Ctrl-_`) is currently active.
    pub escape_active: bool,
    /// Host output byte stream (emitted by the guest).
    pub output_stream: Vec<u8>,
    /// Host input byte stream (fed by user/terminal).
    pub input_stream: Vec<u8>,

    // Sticky modifier tracking
    pub sticky_control: bool,
    pub sticky_meta: bool,
    pub sticky_shift: bool,
}

impl Default for Nxp1000SerialConsole {
    fn default() -> Self {
        Self {
            debug_switch: DebugSwitchPosition::Normal,
            escape_active: false,
            output_stream: Vec::new(),
            input_stream: Vec::new(),
            sticky_control: false,
            sticky_meta: false,
            sticky_shift: false,
        }
    }
}

impl Nxp1000SerialConsole {
    pub fn new() -> Self {
        Self::default()
    }

    /// Reset escape and modifier state.
    pub fn reset(&mut self) {
        self.escape_active = false;
        self.sticky_control = false;
        self.sticky_meta = false;
        self.sticky_shift = false;
        self.output_stream.clear();
        self.input_stream.clear();
    }

    /// Feed a raw incoming ASCII character through the escape sequence translator.
    ///
    /// # Protocol
    /// - If `c == CTRL_UNDERSCORE (0x1F)` and not in escape mode:
    ///   Activates escape mode and returns `None`.
    /// - If in escape mode and `c == CTRL_UNDERSCORE`:
    ///   Deactivates escape mode and returns `Some(CTRL_UNDERSCORE)` (toggles escape).
    /// - If in escape mode:
    ///   Translates key according to the NXP1000 Symbolics escape table (case-insensitive)
    ///   and returns `Some(translated_key)`.
    /// - Otherwise:
    ///   Passes character through unmodified (`Some(c)`).
    pub fn feed_char(&mut self, c: u8) -> Option<u8> {
        if self.escape_active {
            self.escape_active = false;
            match c {
                // Abort (Ctrl-_ A)
                b'a' | b'A' => Some(symbolics_key::ABORT),
                // Break / Rubout (Ctrl-_ B)
                b'b' | b'B' => Some(symbolics_key::BREAK),
                // Complete (Ctrl-_ C)
                b'c' | b'C' => Some(symbolics_key::COMPLETE),
                // End (Ctrl-_ E or D)
                b'e' | b'E' | b'd' | b'D' => Some(symbolics_key::END),
                // Function (Ctrl-_ F)
                b'f' | b'F' => Some(symbolics_key::FUNCTION),
                // Refresh (Ctrl-_ R)
                b'r' | b'R' => Some(symbolics_key::REFRESH),
                // Help (Ctrl-_ H or ?)
                b'h' | b'H' => Some(symbolics_key::HELP_QUERY),
                // Clear Input (Ctrl-_ I)
                b'i' | b'I' => Some(symbolics_key::CLEAR_INPUT),
                // Line (Ctrl-_ L)
                b'l' | b'L' => Some(symbolics_key::LINE),
                // Network (Ctrl-_ N)
                b'n' | b'N' => Some(symbolics_key::NETWORK),
                // Page (Ctrl-_ P)
                b'p' | b'P' => Some(symbolics_key::PAGE),
                // Resume (Ctrl-_ U or Alt-R)
                b'u' | b'U' => Some(symbolics_key::RESUME),
                // Select (Ctrl-_ S or @)
                b's' | b'S' | b'@' => Some(symbolics_key::SELECT),
                // Escape (Ctrl-_ X)
                b'x' | b'X' => Some(symbolics_key::ESCAPE),
                // Graphic glyphs
                b'1' => Some(symbolics_key::SQUARE),
                b'2' => Some(symbolics_key::CIRCLE),
                b'3' => Some(symbolics_key::TRIANGLE),
                b'0' => Some(0x00), // Null
                b' ' => Some(symbolics_key::SCROLL),
                // Second Ctrl-_ toggles/cancels escape
                CTRL_UNDERSCORE => Some(CTRL_UNDERSCORE),
                // Unmapped escape character passes through
                _ => Some(c),
            }
        } else if c == CTRL_UNDERSCORE {
            self.escape_active = true;
            None
        } else {
            // Handle sticky modifier key toggles
            match c {
                CTRL_CARET => {
                    self.sticky_control = !self.sticky_control;
                    None
                }
                CTRL_LBRACKET => {
                    self.sticky_meta = !self.sticky_meta;
                    None
                }
                CTRL_AT => {
                    self.sticky_shift = !self.sticky_shift;
                    None
                }
                _ => Some(c),
            }
        }
    }

    /// Feed character and return 16-bit tagged representation including sticky modifier bits.
    pub fn feed_char_tagged(&mut self, c: u8) -> Option<u16> {
        let key = self.feed_char(c)?;
        let mut tagged = key as u16;
        if self.sticky_control {
            tagged |= modifier_mask::CONTROL;
        }
        if self.sticky_meta {
            tagged |= modifier_mask::META;
        }
        if self.sticky_shift {
            tagged |= modifier_mask::SHIFT;
        }
        Some(tagged)
    }

    /// Queue guest output bytes destined for the serial terminal.
    pub fn write_output(&mut self, bytes: &[u8]) {
        self.output_stream.extend_from_slice(bytes);
    }
}

// ============================================================================
// Intel 8032 Supervisory Microcontroller Emulation
// ============================================================================

/// Intel 8032 auxiliary microcontroller subsystem on Domino motherboard.
#[derive(Debug)]
pub struct Domino8032Controller {
    /// Front-panel serial console subsystem.
    pub console: Nxp1000SerialConsole,
    /// System Reset & Status Register (`%domino-reset-register`).
    pub reset_register: u32,
    /// Board ECO level and hardware configuration register.
    pub eco_register: u32,
    /// Interval timer counter (microseconds / ticks).
    pub interval_timer: u32,
    /// Battery-backed real-time calendar clock registers:
    /// `[seconds (0..59), minutes (0..59), hours (0..23), day (1..31), month (1..12), year (0..99), day_of_week (0..6)]`.
    pub calendar_clock: [u8; 7],
}

impl Default for Domino8032Controller {
    fn default() -> Self {
        Self {
            console: Nxp1000SerialConsole::default(),
            reset_register: reset_reg_bits::CACHE_ENABLE,
            eco_register: 0x0000_0006, // Rev 6 hardware
            interval_timer: 0,
            // Default calendar: 1996-09-05 12:00:00 Thursday (DOW 4)
            calendar_clock: [0, 0, 12, 5, 9, 96, 4],
        }
    }
}

impl Domino8032Controller {
    pub fn new() -> Self {
        Self::default()
    }

    /// Reset 8032 microcontroller state.
    pub fn reset(&mut self) {
        self.console.reset();
        self.reset_register = reset_reg_bits::CACHE_ENABLE;
        self.interval_timer = 0;
    }

    /// Read Reset Register value.
    pub fn read_reset_register(&self) -> u32 {
        self.reset_register
    }

    /// Write Reset Register value.
    pub fn write_reset_register(&mut self, val: u32) {
        self.reset_register = val;
    }

    /// Read 7-tuple calendar clock: `(seconds, minutes, hours, day, month, year, day_of_week)`.
    pub fn read_calendar_clock(&self) -> (u8, u8, u8, u8, u8, u8, u8) {
        (
            self.calendar_clock[0],
            self.calendar_clock[1],
            self.calendar_clock[2],
            self.calendar_clock[3],
            self.calendar_clock[4],
            self.calendar_clock[5],
            self.calendar_clock[6],
        )
    }

    /// Set calendar clock values.
    pub fn set_calendar_clock(
        &mut self,
        sec: u8,
        min: u8,
        hour: u8,
        day: u8,
        month: u8,
        year: u8,
        dow: u8,
    ) {
        self.calendar_clock = [sec, min, hour, day, month, year, dow];
    }
}
