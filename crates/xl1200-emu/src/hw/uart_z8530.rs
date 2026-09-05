//! Zilog Z8530 Serial Communications Controller (SCC) Emulation.
//!
//! Simulates the dual-channel Zilog Z8530 SCC mapped at base physical address
//! `0x00880200` (`0o0042001000`) on the Symbolics XL1200 ("Merlin") motherboard.
//!
//! # Architecture
//! - Base PMA: `0x00880200`
//! - Ports:
//!   - `0x00880200`: Channel A Control / Status (WR0–WR15, RR0–RR15)
//!   - `0x00880201`: Channel A Data (WR8 / RR8)
//!   - `0x00880202`: Channel B Control / Status (WR0–WR15, RR0–RR15)
//!   - `0x00880203`: Channel B Data (WR8 / RR8)
//! - Operating Mode: 9600 Baud, 8 Data Bits, 1 Stop Bit, No Parity (8N1)
//! - Clock: 4.9152 MHz PCLK, Clock Mode x16, Time Constant TC = 14 (`0x000E`)
//! - Polled Non-Blocking Transmission and Reception Lifecycle
//! - Pluggable Host Backend (In-Memory, Stdio, Stream)

use std::collections::VecDeque;
use std::fmt::Debug;
use std::io::Write;

/// Base Physical Memory Address for Z8530 SCC on Merlin bus.
pub const Z8530_UART_BASE: u32 = 0x0088_0200;
pub const Z8530_UART_END: u32 = 0x0088_0203;

/// Channel A Control / Status Port Address.
pub const Z8530_CHA_CTL_ADDR: u32 = 0x0088_0200;
/// Channel A Data Port Address.
pub const Z8530_CHA_DAT_ADDR: u32 = 0x0088_0201;
/// Channel B Control / Status Port Address.
pub const Z8530_CHB_CTL_ADDR: u32 = 0x0088_0202;
/// Channel B Data Port Address.
pub const Z8530_CHB_DAT_ADDR: u32 = 0x0088_0203;

/// Default master clock frequency for Merlin UART (4.9152 MHz).
pub const Z8530_DEFAULT_CLOCK_HZ: u32 = 4_915_200;
/// Default baud rate (9600 baud).
pub const Z8530_DEFAULT_BAUD: u32 = 9600;
/// Default clock mode multiplier (x16).
pub const Z8530_DEFAULT_CLOCK_MODE: u32 = 16;
/// Default time constant for 9600 8N1 at 4.9152 MHz (TC = 14).
pub const Z8530_DEFAULT_TIME_CONSTANT: u16 = 14;

/// Bit flags for Read Register 0 (RR0) - Transmit/Receive Buffer and External Status.
pub mod rr0 {
    /// Bit 0: Rx Character Available (1 = byte waiting in FIFO).
    pub const RX_CHAR_AVAILABLE: u8 = 1 << 0;
    /// Bit 1: Zero Count (BRG counter reached zero).
    pub const ZERO_COUNT: u8 = 1 << 1;
    /// Bit 2: Tx Buffer Empty (1 = transmitter ready for next byte).
    pub const TX_BUFFER_EMPTY: u8 = 1 << 2;
    /// Bit 3: Data Carrier Detect (DCD) status.
    pub const DCD: u8 = 1 << 3;
    /// Bit 4: Sync / Hunt status.
    pub const SYNC_HUNT: u8 = 1 << 4;
    /// Bit 5: Clear To Send (CTS) status.
    pub const CTS: u8 = 1 << 5;
    /// Bit 6: Transmitter Underrun / EOM.
    pub const TX_UNDERRUN: u8 = 1 << 6;
    /// Bit 7: Break / Abort detected on line.
    pub const BREAK_ABORT: u8 = 1 << 7;
}

/// Bit flags for Read Register 1 (RR1) - Special Receive Condition Status.
pub mod rr1 {
    /// Bit 0: All Sent (transmitter shift register empty).
    pub const ALL_SENT: u8 = 1 << 0;
    /// Bit 4: Parity Error.
    pub const PARITY_ERROR: u8 = 1 << 4;
    /// Bit 5: Rx Overrun Error.
    pub const RX_OVERRUN: u8 = 1 << 5;
    /// Bit 6: CRC / Framing Error.
    pub const FRAMING_ERROR: u8 = 1 << 6;
    /// Bit 7: End of Frame (SDLC).
    pub const END_OF_FRAME: u8 = 1 << 7;
}

/// Bit flags for Write Register 0 (WR0) - Command and Pointer.
pub mod wr0 {
    /// Mask for register pointer bits <2:0>.
    pub const REG_POINTER_MASK: u8 = 0x07;
    /// Mask for command code bits <5:3>.
    pub const CMD_MASK: u8 = 0x38;
    /// Command 1: Point High (access registers 8..15).
    pub const CMD_POINT_HIGH: u8 = 0x08;
    /// Command 2: Reset External/Status Interrupts.
    pub const CMD_RESET_EXT_INT: u8 = 0x10;
    /// Command 3: Channel Reset.
    pub const CMD_CHANNEL_RESET: u8 = 0x18;
    /// Command 4: Enable Interrupt on Next Rx Character.
    pub const CMD_ENABLE_INT_NEXT_RX: u8 = 0x20;
    /// Command 5: Reset Tx Interrupt Pending.
    pub const CMD_RESET_TX_INT: u8 = 0x28;
    /// Command 6: Error Reset (clears parity/framing/overrun).
    pub const CMD_ERROR_RESET: u8 = 0x30;
    /// Command 7: Reset Highest Interrupt Under Service.
    pub const CMD_RESET_HIGHEST_IUS: u8 = 0x38;
}

/// Bit flags for Write Register 3 (WR3) - Receiver Parameters.
pub mod wr3 {
    /// Bit 0: Receiver Enable.
    pub const RX_ENABLE: u8 = 1 << 0;
    /// Bit 5: Auto Enables (CTS/DCD gating).
    pub const AUTO_ENABLES: u8 = 1 << 5;
    /// Bits <7:6>: 8 bits per character.
    pub const RX_8_BITS: u8 = 0xC0;
}

/// Bit flags for Write Register 4 (WR4) - Clock and Framing Modes.
pub mod wr4 {
    /// Bit 0: Parity Enable.
    pub const PARITY_ENABLE: u8 = 1 << 0;
    /// Bit 1: Even Parity.
    pub const PARITY_EVEN: u8 = 1 << 1;
    /// Bits <3:2>: 1 Stop Bit (`01_2` << 2 = `0x04`).
    pub const STOP_1_BIT: u8 = 1 << 2;
    /// Bits <3:2>: 2 Stop Bits (`11_2` << 2 = `0x0C`).
    pub const STOP_2_BITS: u8 = 3 << 2;
    /// Bits <7:6>: Clock Mode x16 (`01_2` << 6 = `0x40`).
    pub const CLOCK_X16: u8 = 1 << 6;
}

/// Bit flags for Write Register 5 (WR5) - Transmitter Parameters.
pub mod wr5 {
    /// Bit 1: Request To Send (RTS) line assertion.
    pub const RTS: u8 = 1 << 1;
    /// Bit 3: Transmitter Enable.
    pub const TX_ENABLE: u8 = 1 << 3;
    /// Bit 4: Send Break.
    pub const SEND_BREAK: u8 = 1 << 4;
    /// Bits <6:5>: 8 bits per character.
    pub const TX_8_BITS: u8 = 3 << 5;
    /// Bit 7: Data Terminal Ready (DTR) line assertion.
    pub const DTR: u8 = 1 << 7;
}

/// Bit flags for Write Register 14 (WR14) - Miscellaneous Control.
pub mod wr14 {
    /// Bit 0: Baud Rate Generator Enable.
    pub const BRG_ENABLE: u8 = 1 << 0;
    /// Bit 1: Baud Rate Generator Source = PCLK (1) vs RTxC (0).
    pub const BRG_SRC_PCLK: u8 = 1 << 1;
}

// ============================================================================
// Host Serial Backend Abstraction
// ============================================================================

/// Trait abstracting the host-side communications backend for UART channels.
pub trait SerialBackend: Send + Debug {
    /// Transmit a byte to the host sink.
    fn write_byte(&mut self, byte: u8);
    /// Receive a byte from the host source (non-blocking).
    fn read_byte(&mut self) -> Option<u8>;
    /// Flush pending host buffers.
    fn flush(&mut self) {}
}

/// In-memory serial backend storing transmission and reception queues for testing.
#[derive(Debug, Default, Clone)]
pub struct MemorySerialBackend {
    pub tx_buffer: Vec<u8>,
    pub rx_queue: VecDeque<u8>,
}

impl MemorySerialBackend {
    pub fn new() -> Self {
        Self::default()
    }

    /// Inject bytes into the receive queue for the guest to read.
    pub fn inject_input(&mut self, bytes: &[u8]) {
        self.rx_queue.extend(bytes.iter().copied());
    }

    /// Take all emitted output bytes from the transmit buffer.
    pub fn take_output(&mut self) -> Vec<u8> {
        std::mem::take(&mut self.tx_buffer)
    }

    /// View output bytes without draining.
    pub fn output(&self) -> &[u8] {
        &self.tx_buffer
    }
}

impl SerialBackend for MemorySerialBackend {
    fn write_byte(&mut self, byte: u8) {
        self.tx_buffer.push(byte);
    }

    fn read_byte(&mut self) -> Option<u8> {
        self.rx_queue.pop_front()
    }
}

/// Standard I/O serial backend connecting UART traffic to host process stdin/stdout.
#[derive(Debug, Default)]
pub struct StdioSerialBackend;

impl SerialBackend for StdioSerialBackend {
    fn write_byte(&mut self, byte: u8) {
        let stdout = std::io::stdout();
        let mut handle = stdout.lock();
        let _ = handle.write_all(&[byte]);
        let _ = handle.flush();
    }

    fn read_byte(&mut self) -> Option<u8> {
        // Non-blocking single-byte read from stdin is platform-specific.
        // For standard Unix environments, this can be polled via select/termios or threaded channel.
        None
    }

    fn flush(&mut self) {
        let _ = std::io::stdout().flush();
    }
}

/// Null serial backend silently discarding writes and returning no incoming bytes.
#[derive(Debug, Default)]
pub struct NullSerialBackend;

impl SerialBackend for NullSerialBackend {
    fn write_byte(&mut self, _byte: u8) {}
    fn read_byte(&mut self) -> Option<u8> {
        None
    }
}

// ============================================================================
// Single Channel State Machine (Channel A or B)
// ============================================================================

/// State machine for one independent Z8530 communications channel.
#[derive(Debug)]
pub struct Z8530Channel {
    /// Write registers WR0–WR15.
    pub wr: [u8; 16],
    /// Read registers RR0–RR15.
    pub rr: [u8; 16],
    /// Current internal register index pointer (0–15).
    pub reg_pointer: u8,
    /// Transmit buffer holding transmitted bytes.
    pub tx_buffer: Vec<u8>,
    /// Receive FIFO queue holding incoming bytes.
    pub rx_fifo: Vec<u8>,
    /// Pluggable host backend.
    pub backend: Option<Box<dyn SerialBackend>>,
}

impl Default for Z8530Channel {
    fn default() -> Self {
        let mut ch = Self {
            wr: [0u8; 16],
            rr: [0u8; 16],
            reg_pointer: 0,
            tx_buffer: Vec::new(),
            rx_fifo: Vec::new(),
            backend: None,
        };
        ch.reset();
        ch
    }
}

impl Z8530Channel {
    pub fn new() -> Self {
        Self::default()
    }

    /// Reset the channel to power-on default state.
    pub fn reset(&mut self) {
        self.wr = [0u8; 16];
        self.rr = [0u8; 16];
        self.reg_pointer = 0;

        // Default initial register values:
        // RR0: Tx Buffer Empty (bit 2), CTS asserted (bit 5), DCD asserted (bit 3)
        self.rr[0] = rr0::TX_BUFFER_EMPTY | rr0::CTS | rr0::DCD;
        // RR1: All Sent (bit 0)
        self.rr[1] = rr1::ALL_SENT;

        // WR4: Default x16 clock mode, 1 stop bit
        self.wr[4] = wr4::CLOCK_X16 | wr4::STOP_1_BIT;
        // WR12/WR13: Default time constant for 9600 baud (TC=14)
        self.wr[12] = (Z8530_DEFAULT_TIME_CONSTANT & 0xFF) as u8;
        self.wr[13] = ((Z8530_DEFAULT_TIME_CONSTANT >> 8) & 0xFF) as u8;
    }

    /// Attach a host serial backend to this channel.
    pub fn set_backend(&mut self, backend: Box<dyn SerialBackend>) {
        self.backend = Some(backend);
    }

    /// Write to the Control port of this channel.
    pub fn write_control(&mut self, val: u8) {
        if self.reg_pointer == 0 {
            let cmd = (val >> 3) & 0x07;
            let reg = val & wr0::REG_POINTER_MASK;

            match cmd {
                0 => {
                    // Command 0: Null code, pointer selects register 0..7
                    self.reg_pointer = reg;
                }
                1 => {
                    // Command 1: Point High, pointer selects register 8..15
                    self.reg_pointer = 8 | reg;
                }
                2 => {
                    // Reset External/Status Interrupts
                    self.rr[0] &= !rr0::BREAK_ABORT;
                    self.reg_pointer = reg;
                }
                3 => {
                    // Channel Reset
                    self.reset();
                }
                5 => {
                    // Reset Tx Interrupt Pending
                    self.reg_pointer = reg;
                }
                6 => {
                    // Error Reset
                    self.rr[1] &= !(rr1::PARITY_ERROR | rr1::RX_OVERRUN | rr1::FRAMING_ERROR);
                    self.reg_pointer = reg;
                }
                _ => {
                    self.reg_pointer = reg;
                }
            }
        } else {
            // Write to the selected register and reset pointer back to 0
            let reg = (self.reg_pointer & 0x0F) as usize;
            self.wr[reg] = val;
            self.reg_pointer = 0;

            // Handle special side effects of write registers
            match reg {
                8 => {
                    // WR8 is the transmit data buffer! Writing here transmits a byte
                    self.write_data(val);
                }
                12 | 13 => {
                    // Update RR12/RR13 time constant readback
                    self.rr[reg] = val;
                }
                _ => {}
            }
        }
    }

    /// Read from the Control / Status port of this channel.
    pub fn read_status(&mut self) -> u8 {
        // Poll backend for any incoming characters before status evaluation
        self.poll_backend();

        let reg = (self.reg_pointer & 0x0F) as usize;
        let val = if reg == 0 {
            // RR0 status: update bit 0 based on RX FIFO state
            let mut status = self.rr[0];
            if !self.rx_fifo.is_empty() {
                status |= rr0::RX_CHAR_AVAILABLE;
            } else {
                status &= !rr0::RX_CHAR_AVAILABLE;
            }
            status |= rr0::TX_BUFFER_EMPTY;
            self.rr[0] = status;
            status
        } else if reg == 8 {
            // Reading RR8 from control port pops data buffer
            self.read_data().unwrap_or(0)
        } else {
            self.rr[reg]
        };

        // Reset pointer after read
        self.reg_pointer = 0;
        val
    }

    /// Write a data byte to the transmitter.
    pub fn write_data(&mut self, byte: u8) {
        self.tx_buffer.push(byte);
        if let Some(backend) = &mut self.backend {
            backend.write_byte(byte);
        }
        // Tx buffer remains empty in non-blocking polled simulation
        self.rr[0] |= rr0::TX_BUFFER_EMPTY;
        self.rr[1] |= rr1::ALL_SENT;
    }

    /// Read a data byte from the receiver FIFO (non-blocking).
    pub fn read_data(&mut self) -> Option<u8> {
        self.poll_backend();
        if self.rx_fifo.is_empty() {
            None
        } else {
            let byte = self.rx_fifo.remove(0);
            if self.rx_fifo.is_empty() {
                self.rr[0] &= !rr0::RX_CHAR_AVAILABLE;
            }
            Some(byte)
        }
    }

    /// Check backend for new incoming bytes and push to FIFO.
    pub fn poll_backend(&mut self) {
        if let Some(backend) = &mut self.backend {
            while let Some(b) = backend.read_byte() {
                self.rx_fifo.push(b);
            }
        }
        if !self.rx_fifo.is_empty() {
            self.rr[0] |= rr0::RX_CHAR_AVAILABLE;
        } else {
            self.rr[0] &= !rr0::RX_CHAR_AVAILABLE;
        }
    }
}

// ============================================================================
// Dual-Channel Z8530 UART Controller
// ============================================================================

/// Full Zilog Z8530 SCC device with Channel A (Console) and Channel B (Bulkhead).
#[derive(Debug)]
pub struct Z8530Uart {
    /// Channel A (Primary console serial port, mapped at 0x00880200 / 0x00880201)
    pub channel_a: Z8530Channel,
    /// Channel B (Bulkhead serial port, mapped at 0x00880202 / 0x00880203)
    pub channel_b: Z8530Channel,

    // ------------------------------------------------------------------------
    // Compatibility fields mapped directly to Channel A for tests and harness
    // ------------------------------------------------------------------------
    pub wr: [u8; 16],
    pub rr: [u8; 16],
    pub tx_buffer: Vec<u8>,
    pub rx_fifo: Vec<u8>,
    pub reg_pointer: u8,
}

impl Default for Z8530Uart {
    fn default() -> Self {
        let mut u = Self {
            channel_a: Z8530Channel::new(),
            channel_b: Z8530Channel::new(),
            wr: [0u8; 16],
            rr: [0u8; 16],
            tx_buffer: Vec::new(),
            rx_fifo: Vec::new(),
            reg_pointer: 0,
        };
        u.reset();
        u
    }
}

impl Z8530Uart {
    pub fn new() -> Self {
        Self::default()
    }

    /// Reset both channels to initial power-on state.
    pub fn reset(&mut self) {
        self.channel_a.reset();
        self.channel_b.reset();
        self.sync_compat_from_channel_a();
    }

    /// Synchronize compatibility fields from Channel A.
    fn sync_compat_from_channel_a(&mut self) {
        self.wr = self.channel_a.wr;
        self.rr = self.channel_a.rr;
        self.reg_pointer = self.channel_a.reg_pointer;
        self.tx_buffer = self.channel_a.tx_buffer.clone();
        self.rx_fifo = self.channel_a.rx_fifo.clone();
    }

    /// Synchronize compatibility mutations back into Channel A.
    fn sync_compat_to_channel_a(&mut self) {
        if !self.rx_fifo.is_empty() && self.channel_a.rx_fifo.is_empty() {
            self.channel_a.rx_fifo = self.rx_fifo.clone();
        } else if self.rx_fifo.is_empty() && !self.channel_a.rx_fifo.is_empty() {
            self.rx_fifo = self.channel_a.rx_fifo.clone();
        } else if !self.rx_fifo.is_empty() {
            self.channel_a.rx_fifo = self.rx_fifo.clone();
        }

        if !self.tx_buffer.is_empty() && self.channel_a.tx_buffer.is_empty() {
            self.channel_a.tx_buffer = self.tx_buffer.clone();
        } else if self.tx_buffer.is_empty() && !self.channel_a.tx_buffer.is_empty() {
            self.tx_buffer = self.channel_a.tx_buffer.clone();
        }

        self.channel_a.wr = self.wr;
        self.channel_a.rr = self.rr;
        self.channel_a.reg_pointer = self.reg_pointer;
    }

    // ------------------------------------------------------------------------
    // Harness & Compatibility Methods (Delegating to Channel A)
    // ------------------------------------------------------------------------

    pub fn write_control(&mut self, val: u8) {
        self.sync_compat_to_channel_a();
        self.channel_a.write_control(val);
        self.sync_compat_from_channel_a();
    }

    pub fn read_status(&mut self) -> u8 {
        self.sync_compat_to_channel_a();
        let status = self.channel_a.read_status();
        self.sync_compat_from_channel_a();
        status
    }

    pub fn write_data(&mut self, byte: u8) {
        self.sync_compat_to_channel_a();
        self.channel_a.write_data(byte);
        self.sync_compat_from_channel_a();
    }

    pub fn read_data(&mut self) -> Option<u8> {
        self.sync_compat_to_channel_a();
        let data = self.channel_a.read_data();
        self.sync_compat_from_channel_a();
        data
    }

    // ------------------------------------------------------------------------
    // Multi-Channel Bus Routing Methods
    // ------------------------------------------------------------------------

    /// Write to channel control register (0 = Channel A, 1 = Channel B).
    pub fn write_channel_control(&mut self, channel: usize, val: u8) {
        if channel == 0 {
            self.write_control(val);
        } else {
            self.channel_b.write_control(val);
        }
    }

    /// Read from channel control / status register (0 = Channel A, 1 = Channel B).
    pub fn read_channel_control(&mut self, channel: usize) -> u8 {
        if channel == 0 {
            self.read_status()
        } else {
            self.channel_b.read_status()
        }
    }

    /// Write to channel data register (0 = Channel A, 1 = Channel B).
    pub fn write_channel_data(&mut self, channel: usize, byte: u8) {
        if channel == 0 {
            self.write_data(byte);
        } else {
            self.channel_b.write_data(byte);
        }
    }

    /// Read from channel data register (0 = Channel A, 1 = Channel B).
    pub fn read_channel_data(&mut self, channel: usize) -> Option<u8> {
        if channel == 0 {
            self.read_data()
        } else {
            self.channel_b.read_data()
        }
    }

    /// Dispatch physical memory address read at Zone 31 PMA.
    pub fn read_pma(&mut self, pma: u32) -> Option<u8> {
        match pma {
            Z8530_CHA_CTL_ADDR => Some(self.read_channel_control(0)),
            Z8530_CHA_DAT_ADDR => Some(self.read_channel_data(0).unwrap_or(0)),
            Z8530_CHB_CTL_ADDR => Some(self.read_channel_control(1)),
            Z8530_CHB_DAT_ADDR => Some(self.read_channel_data(1).unwrap_or(0)),
            _ => None,
        }
    }

    /// Dispatch physical memory address write at Zone 31 PMA.
    pub fn write_pma(&mut self, pma: u32, val: u8) -> bool {
        match pma {
            Z8530_CHA_CTL_ADDR => {
                self.write_channel_control(0, val);
                true
            }
            Z8530_CHA_DAT_ADDR => {
                self.write_channel_data(0, val);
                true
            }
            Z8530_CHB_CTL_ADDR => {
                self.write_channel_control(1, val);
                true
            }
            Z8530_CHB_DAT_ADDR => {
                self.write_channel_data(1, val);
                true
            }
            _ => false,
        }
    }

    // ------------------------------------------------------------------------
    // Baud Rate Generator Calculations
    // ------------------------------------------------------------------------

    /// Calculate Baud Rate Generator Time Constant (TC) from clock frequency,
    /// desired baud rate, and clock mode factor.
    ///
    /// # Formula
    /// `TC = floor(clock_hz / (2 * baud * clock_mode)) - 2`
    ///
    /// For 4.9152 MHz clock, 9600 baud, and clock mode 16:
    /// `TC = (4_915_200 / (2 * 9600 * 16)) - 2 = (4_915_200 / 307_200) - 2 = 16 - 2 = 14`
    pub fn calculate_baud_time_constant(clock_hz: u32, baud: u32, clock_mode: u32) -> Option<u16> {
        if baud == 0 || clock_mode == 0 {
            return None;
        }
        let denom = 2 * baud * clock_mode;
        if clock_hz < denom * 2 {
            return None;
        }
        Some(((clock_hz / denom) - 2) as u16)
    }
}
