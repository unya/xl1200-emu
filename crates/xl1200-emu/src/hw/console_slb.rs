//! Merlin Motherboard Synchronous Line Board (SLB) Console Controller.
//!
//! Simulates the physical SLB 16-bit packet receiver, 88-key Symbolics
//! keyboard scan code engine, and Hawley 3-button mouse tracker at PMA
//! `0x00880020` (`#o0042000040`).

use std::collections::VecDeque;
use ivory_core::types::{CdrCode, DataType, Word};

/// Physical memory address for the SLB console port in Zone 31.
pub const SLB_PORT_ADDR: u32 = 0x0088_0020;

/// Canonical SLB Packet Type Enumeration (*SLB-CONSOLE-BYTE-TYPES*).
pub mod slb_packet {
    /// Hawley mouse button switch event (bits <10:8> hold raw reversed buttons).
    pub const TYPE_MOUSE_SWITCH: u16 = 0x0000;
    /// Relative mouse displacement (bits <11:10> dx, bits <9:8> dy).
    pub const TYPE_MOUSE_MOVE: u16 = 0x1000;
    /// Global key release event (flushes keyboard matrix).
    pub const TYPE_ALL_KEYS_UP: u16 = 0x2000;
    /// Console hardware status (brightness, volume, switchpack, modem).
    pub const TYPE_STATUS: u16 = 0x3000;
    /// Physical key pressed (bits <7:0> contain scan code).
    pub const TYPE_KEY_DOWN: u16 = 0x4000;
    /// Physical key released (bits <7:0> contain scan code).
    pub const TYPE_KEY_UP: u16 = 0x5000;
    /// Flow control serial window size.
    pub const TYPE_SERIAL_WINDOW: u16 = 0x6000;
    /// Console serial input data byte.
    pub const TYPE_SERIAL_IN: u16 = 0x7000;

    // Legacy test harness compatibility constants
    pub const LEGACY_TYPE_MOUSE_MOVE: u16 = 0x2000;
    pub const LEGACY_TYPE_MOUSE_SWITCH: u16 = 0x3000;
}

/// Authentic 88-Key Symbolics Keyboard Scan Codes (#o000 - #o127).
pub mod symbolics_scan_code {
    // Row 0: Function Keys
    pub const FUNCTION: u8     = 0o060; // 0x30, 48
    pub const ESCAPE: u8       = 0o120; // 0x50, 80
    pub const REFRESH: u8      = 0o121; // 0x51, 81
    pub const SQUARE: u8       = 0o122; // 0x52, 82
    pub const CIRCLE: u8       = 0o123; // 0x53, 83
    pub const TRIANGLE: u8     = 0o124; // 0x54, 84
    pub const CLEAR_INPUT: u8  = 0o125; // 0x55, 85
    pub const SUSPEND: u8      = 0o126; // 0x56, 86
    pub const RESUME: u8       = 0o127; // 0x57, 87
    pub const ABORT: u8        = 0o027; // 0x17, 23

    // Row 1: Number Row
    pub const NETWORK: u8      = 0o050; // 0x28, 40
    pub const COLON: u8        = 0o100; // 0x40, 64
    pub const KEY_1: u8        = 0o110; // 0x48, 72
    pub const KEY_2: u8        = 0o101; // 0x41, 65
    pub const KEY_3: u8        = 0o111; // 0x49, 73
    pub const KEY_4: u8        = 0o102; // 0x42, 66
    pub const KEY_5: u8        = 0o112; // 0x4A, 74
    pub const KEY_6: u8        = 0o103; // 0x43, 67
    pub const KEY_7: u8        = 0o113; // 0x4B, 75
    pub const KEY_8: u8        = 0o104; // 0x44, 68
    pub const KEY_9: u8        = 0o114; // 0x4C, 76
    pub const KEY_0: u8        = 0o105; // 0x45, 69
    pub const MINUS: u8        = 0o115; // 0x4D, 77
    pub const EQUAL: u8        = 0o106; // 0x46, 70
    pub const BACKQUOTE: u8    = 0o116; // 0x4E, 78
    pub const BACKSLASH: u8    = 0o107; // 0x47, 71
    pub const BAR: u8          = 0o117; // 0x4F, 79
    pub const HELP: u8         = 0o037; // 0x1F, 31

    // Row 2: QWERTY Upper Row
    pub const LOCAL: u8        = 0o000; // 0x00,  0
    pub const TAB: u8          = 0o070; // 0x38, 56
    pub const KEY_Q: u8        = 0o071; // 0x39, 57
    pub const KEY_W: u8        = 0o061; // 0x31, 49
    pub const KEY_E: u8        = 0o072; // 0x3A, 58
    pub const KEY_R: u8        = 0o062; // 0x32, 50
    pub const KEY_T: u8        = 0o073; // 0x3B, 59
    pub const KEY_Y: u8        = 0o063; // 0x33, 51
    pub const KEY_U: u8        = 0o074; // 0x3C, 60
    pub const KEY_I: u8        = 0o064; // 0x34, 52
    pub const KEY_O: u8        = 0o075; // 0x3D, 61
    pub const KEY_P: u8        = 0o065; // 0x35, 53
    pub const LBRACKET: u8     = 0o076; // 0x3E, 62
    pub const RBRACKET: u8     = 0o066; // 0x36, 54
    pub const BACKSPACE: u8    = 0o077; // 0x3F, 63
    pub const PAGE: u8         = 0o067; // 0x37, 55
    pub const COMPLETE: u8     = 0o047; // 0x27, 39

    // Row 3: Home Row
    pub const SELECT: u8       = 0o010; // 0x08,  8
    pub const RUB_OUT: u8      = 0o040; // 0x20, 32
    pub const KEY_A: u8        = 0o051; // 0x29, 41
    pub const KEY_S: u8        = 0o041; // 0x21, 33
    pub const KEY_D: u8        = 0o052; // 0x2A, 42
    pub const KEY_F: u8        = 0o042; // 0x22, 34
    pub const KEY_G: u8        = 0o053; // 0x2B, 43
    pub const KEY_H: u8        = 0o043; // 0x23, 35
    pub const KEY_J: u8        = 0o054; // 0x2C, 44
    pub const KEY_K: u8        = 0o044; // 0x24, 36
    pub const KEY_L: u8        = 0o055; // 0x2D, 45
    pub const SEMICOLON: u8    = 0o045; // 0x25, 37
    pub const QUOTE: u8        = 0o056; // 0x2E, 46
    pub const RETURN: u8       = 0o046; // 0x26, 38
    pub const LINE: u8         = 0o057; // 0x2F, 47
    pub const END: u8          = 0o017; // 0x0F, 15

    // Row 4: Lower Row
    pub const CAPS_LOCK: u8    = 0o001; // 0x01,  1
    pub const LEFT_SYMBOL: u8  = 0o011; // 0x09,  9
    pub const LEFT_SHIFT: u8   = 0o030; // 0x18, 24
    pub const KEY_Z: u8        = 0o020; // 0x10, 16
    pub const KEY_X: u8        = 0o031; // 0x19, 25
    pub const KEY_C: u8        = 0o021; // 0x11, 17
    pub const KEY_V: u8        = 0o032; // 0x1A, 26
    pub const KEY_B: u8        = 0o022; // 0x12, 18
    pub const KEY_N: u8        = 0o033; // 0x1B, 27
    pub const KEY_M: u8        = 0o023; // 0x13, 19
    pub const COMMA: u8        = 0o034; // 0x1C, 28
    pub const PERIOD: u8       = 0o024; // 0x14, 20
    pub const SLASH: u8        = 0o035; // 0x1D, 29
    pub const RIGHT_SHIFT: u8  = 0o025; // 0x15, 21
    pub const RIGHT_SYMBOL: u8 = 0o036; // 0x1E, 30
    pub const REPEAT: u8       = 0o026; // 0x16, 22
    pub const MODE_LOCK: u8    = 0o007; // 0x07,  7

    // Row 5: Modifier & Space Row
    pub const LEFT_HYPER: u8   = 0o002; // 0x02,  2
    pub const LEFT_SUPER: u8   = 0o012; // 0x0A, 10
    pub const LEFT_META: u8    = 0o003; // 0x03,  3
    pub const LEFT_CONTROL: u8 = 0o013; // 0x0B, 11
    pub const SPACE: u8        = 0o014; // 0x0C, 12
    pub const RIGHT_CONTROL: u8= 0o004; // 0x04,  4
    pub const RIGHT_META: u8   = 0o015; // 0x0D, 13
    pub const RIGHT_SUPER: u8  = 0o005; // 0x05,  5
    pub const RIGHT_HYPER: u8  = 0o016; // 0x0E, 14
    pub const SCROLL: u8       = 0o006; // 0x06,  6
}


/// Hawley Mouse Tracker with 24-bit bit-reversal rotation lookup.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct HawleyMouseTracker {
    pub buttons: u8,
    pub x: i32,
    pub y: i32,
}

impl HawleyMouseTracker {
    pub const REVERSAL_MAGIC: u32 = 0o73516240; // 0x00EE_9CA0

    /// Reverse 3 button bits matching Genera's `#o73516240` rotation lookup.
    #[inline]
    pub fn reverse_3bits(val: u8) -> u8 {
        ((val & 1) << 2) | (val & 2) | ((val & 4) >> 2)
    }

    /// Rotation lookup using the authentic `#o73516240` constant.
    #[inline]
    pub fn reverse_3bits_rot(val: u8) -> u8 {
        let shift = (val & 0x07) * 3;
        ((Self::REVERSAL_MAGIC >> shift) & 0x07) as u8
    }

    /// Encode a mouse switch packet with hardware-reversed button bits.
    pub fn encode_switch_packet(&self, buttons: u8) -> u16 {
        let raw_reversed = Self::reverse_3bits(buttons & 0x07);
        slb_packet::TYPE_MOUSE_SWITCH | (((raw_reversed as u16) & 0x07) << 8)
    }

    /// Decode raw reversed button bits from an SLB packet back to Genera conventions.
    pub fn decode_mouse_switch_packet(packet: u16) -> u8 {
        let raw_reversed = ((packet >> 8) & 0x07) as u8;
        Self::reverse_3bits(raw_reversed)
    }

    /// Encode micro-motion into an authentic %TYPE-MOUSE-MOVE packet.
    pub fn encode_move_packet(dx: i8, dy: i8) -> u16 {
        let x_code = match dx.signum() {
            0 => 0u16,
            1 => 1u16,
            -1 => 2u16,
            _ => 0u16,
        };
        let y_code = match dy.signum() {
            0 => 0u16,
            1 => 1u16,
            -1 => 2u16,
            _ => 0u16,
        };
        let cmd = (x_code << 2) | y_code;
        slb_packet::TYPE_MOUSE_MOVE | (cmd << 8)
    }
}

/// Fixed-capacity circular ring buffer for SLB console packets.
#[derive(Debug, Clone)]
pub struct ConsoleSlbQueue {
    queue: VecDeque<u16>,
    capacity: usize,
    pub overrun: bool,
    pub meter_bad_bytes: usize,
    pub mouse: HawleyMouseTracker,
}

impl Default for ConsoleSlbQueue {
    fn default() -> Self {
        Self::new(64)
    }
}

impl ConsoleSlbQueue {
    pub fn new(capacity: usize) -> Self {
        let cap = capacity.max(1);
        Self {
            queue: VecDeque::with_capacity(cap),
            capacity: cap,
            overrun: false,
            meter_bad_bytes: 0,
            mouse: HawleyMouseTracker::default(),
        }
    }

    pub fn is_empty(&self) -> bool {
        self.queue.is_empty()
    }

    pub fn is_full(&self) -> bool {
        self.queue.len() >= self.capacity
    }

    pub fn len(&self) -> usize {
        self.queue.len()
    }

    pub fn capacity(&self) -> usize {
        self.capacity
    }

    pub fn clear(&mut self) {
        self.queue.clear();
        self.overrun = false;
    }

    /// Push raw 16-bit packet into the FIFO.
    pub fn push_packet(&mut self, packet: u16) -> bool {
        if self.is_full() {
            self.overrun = true;
            self.meter_bad_bytes += 1;
            return false;
        }
        self.queue.push_back(packet);
        true
    }

    /// Pop next 16-bit packet from the FIFO.
    pub fn pop_packet(&mut self) -> Option<u16> {
        self.queue.pop_front()
    }

    /// Enqueue a physical key-down event.
    pub fn enqueue_key_down(&mut self, scancode: u8) -> bool {
        self.push_packet(slb_packet::TYPE_KEY_DOWN | (scancode as u16))
    }

    /// Enqueue a physical key-up event.
    pub fn enqueue_key_up(&mut self, scancode: u8) -> bool {
        self.push_packet(slb_packet::TYPE_KEY_UP | (scancode as u16))
    }

    /// Enqueue an authentic mouse micro-motion packet.
    pub fn enqueue_mouse_move(&mut self, dx: i8, dy: i8) -> bool {
        let pkt = HawleyMouseTracker::encode_move_packet(dx, dy);
        self.push_packet(pkt)
    }

    /// Enqueue a mouse motion packet with legacy test harness delta encoding.
    pub fn enqueue_mouse_move_compat(&mut self, dx: i8, dy: i8) -> bool {
        let delta = ((dx as u16 & 0xFF) << 8) | (dy as u16 & 0xFF);
        self.push_packet(slb_packet::LEGACY_TYPE_MOUSE_MOVE | (delta & 0x0FFF))
    }

    /// Enqueue a mouse button event.
    pub fn enqueue_mouse_switch(&mut self, buttons: u8) -> bool {
        self.mouse.buttons = buttons;
        let pkt = self.mouse.encode_switch_packet(buttons);
        self.push_packet(pkt)
    }

    /// Enqueue an all-keys-up matrix clear packet.
    pub fn enqueue_all_keys_up(&mut self) -> bool {
        self.push_packet(slb_packet::TYPE_ALL_KEYS_UP)
    }

    /// Hardware port read handler returning a 40-bit Word.
    pub fn read_word(&mut self) -> Word {
        let val = self.pop_packet().unwrap_or(0);
        Word::new(CdrCode::Next, DataType::Fixnum, val as u32)
    }

    /// Hardware port write handler.
    pub fn write_word(&mut self, word: Word) {
        if word.data() == 0 {
            self.clear();
        }
    }
}
