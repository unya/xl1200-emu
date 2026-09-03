//! Symbolics MacIvory Coprocessor Life-Support Emulation.
//!
//! Implements the Symbolics Embedded Life-Support protocol (`embCommunicationArea`,
//! BootROM Communications Area, and Cold-Load stream console) used by MacIvory
//! models 1, 2, and 3.

use std::sync::{Arc, Mutex};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;

/// Octal base address of the Boot ROM (0o777400000).
pub const BOOT_ROM_BASE: u32 = 0o777400000;
/// CPU reset vector (0o777400100).
pub const RESET_VECTOR: u32 = 0o777400100;

/// BootROM Communications Area slots (at BOOT_ROM_BASE)
pub const BRC_EMB_COMM_AREA: u32 = BOOT_ROM_BASE + 0;
pub const BRC_SYSTEM_TYPE: u32 = BOOT_ROM_BASE + 1;
pub const BRC_STACK_BASE: u32 = BOOT_ROM_BASE + 2;
pub const BRC_STACK_SIZE: u32 = BOOT_ROM_BASE + 3;
pub const BRC_SPY_PC: u32 = BOOT_ROM_BASE + 4;
pub const BRC_SPY_COMMAND: u32 = BOOT_ROM_BASE + 5;
pub const BRC_SPY_STATUS: u32 = BOOT_ROM_BASE + 6;
pub const BRC_SPY_BLOCK: u32 = BOOT_ROM_BASE + 7;

/// Physical memory address of the Embedded Communication Area (0o001011000).
pub const EMB_COMM_AREA_ADDRESS: u32 = 0o001011000;
/// Physical memory address of the Cold Load Stream Channel (0o001012000).
pub const COLD_LOAD_CHANNEL_ADDRESS: u32 = 0o001012000;
/// Physical memory address of the FEP buffer area (0o001020000).
pub const FEP_BUFFER_ADDRESS: u32 = 0o001020000;
/// FEP buffer size in 32-bit words (32 KiB = 8192 words).
pub const FEP_BUFFER_SIZE_WORDS: u32 = 0x2000;

/// Magic identifier 'DBME' (0x454D4244 in big-endian ASCII: "EMBD").
pub const MAGIC_IDENTIFIER_DBME: u32 = 0x454D4244;
/// Communication architecture version 1.
pub const COMM_ARCHITECTURE_VERSION: u32 = 1;

/// System type for MacIvory Model 3 (octal 01014 = 524).
pub const SYSTEM_TYPE_MACIVORY3: u32 = 0o1014;

/// Guest Status codes from embed.h
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum GuestStatus {
    Nonexistent = -2,
    Broken = -1,
    Uninitialized = 0,
    Initializing = 1,
    Initialized = 2,
    Started = 3,
    Crashed = 4,
    Running = 5,
}

/// Reset Request codes from embed.h
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum ResetRequest {
    ReadNVRAM = -6,
    WriteNVRAM = -5,
    AreYouThere = -4,
    BootReset = -3,
    DevicePROMReset = -2,
    FEPReset = -1,
    NoReset = 0,
    LispReset = 1,
}

impl From<i32> for ResetRequest {
    fn from(val: i32) -> Self {
        match val {
            -6 => ResetRequest::ReadNVRAM,
            -5 => ResetRequest::WriteNVRAM,
            -4 => ResetRequest::AreYouThere,
            -3 => ResetRequest::BootReset,
            -2 => ResetRequest::DevicePROMReset,
            -1 => ResetRequest::FEPReset,
            1 => ResetRequest::LispReset,
            _ => ResetRequest::NoReset,
        }
    }
}

/// Cold Load Stream command opcodes from Cold-Load.c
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
    SetSize = 0o0201,
    Unknown = 0o0377,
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
            _ => ColdLoadOpcode::Unknown,
        }
    }
}

/// Offset within `EmbCommArea` (in 32-bit words).
pub struct CommAreaOffset;
impl CommAreaOffset {
    pub const IDENTIFIER: u32 = 0;
    pub const VERSION: u32 = 1;
    pub const SYSTEM_TYPE: u32 = 2;
    pub const NUMBER_OF_SLOTS: u32 = 3;
    pub const COMM_MEMORY_SIZE: u32 = 4;
    pub const LIFE_SUPPORT_VERSION: u32 = 5;
    pub const FEP_BUFFER_START: u32 = 15;
    pub const FEP_BUFFER_SIZE: u32 = 16;
    pub const CHANNEL_TABLE: u32 = 21;
    pub const COLD_LOAD_CHANNEL: u32 = 23;
    pub const RESET_REQUEST: u32 = 32;
    pub const GUEST_STATUS: u32 = 46;
}

/// Offset within `ColdLoadChannel` (in 32-bit words).
pub struct ColdLoadOffset;
impl ColdLoadOffset {
    pub const CHANNEL_TYPE: u32 = 0;
    pub const UNIT: u32 = 1;
    pub const NEXT_CHANNEL: u32 = 2;
    pub const DISPLAY_QUEUE_PTR: u32 = 8;
    pub const KEYBOARD_QUEUE_PTR: u32 = 9;
    pub const QUEUE_HEADER_BASE: u32 = 16;
}

/// Offset within an `EmbQueue` struct (in 32-bit words).
pub struct EmbQueueOffset;
impl EmbQueueOffset {
    pub const ELEMENT_SIZE: u32 = 0;
    pub const QUEUE_SIZE: u32 = 1;
    pub const PUT_INDEX: u32 = 2;
    pub const TAKE_INDEX: u32 = 3;
    pub const SIGNAL: u32 = 4;
    pub const FIRST_ELEMENT: u32 = 5;
}

/// MacIvory Host Life-Support Controller.
pub struct MacIvoryLifeSupport {
    /// Cold-load console text output buffer
    console_output: Arc<Mutex<Vec<u8>>>,
    /// Kernel image bytes to feed upon chunk requests
    kernel_image: Option<Vec<u8>>,
    /// Current byte offset into the kernel image
    kernel_offset: usize,
}

impl MacIvoryLifeSupport {
    /// Create a new MacIvory life-support instance.
    pub fn new(kernel_image: Option<Vec<u8>>) -> Self {
        Self {
            console_output: Arc::new(Mutex::new(Vec::new())),
            kernel_image,
            kernel_offset: 0,
        }
    }

    /// Access the captured console output buffer.
    pub fn console_output(&self) -> Arc<Mutex<Vec<u8>>> {
        Arc::clone(&self.console_output)
    }

    /// Set up physical memory for the MacIvory life-support environment.
    pub fn initialize_memory(&self, bus: &mut SystemBus) {
        bus.allow_rom_writes = true;

        // 1. Setup BootROM Communications Area (at 0o777400000)
        // Word 0: pointer to EmbCommArea (DataType::PhysicalAddress)
        bus.write_word_ram(
            Address(BRC_EMB_COMM_AREA),
            Word::new(CdrCode::Next, DataType::PhysicalAddress, EMB_COMM_AREA_ADDRESS),
        );
        // Word 1: SystemTypeMacIvory3 (DataType::Fixnum)
        bus.write_word_ram(
            Address(BRC_SYSTEM_TYPE),
            Word::new(CdrCode::Next, DataType::Fixnum, SYSTEM_TYPE_MACIVORY3),
        );
        // Word 2: Stack base (0o000100000)
        bus.write_word_ram(
            Address(BRC_STACK_BASE),
            Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o000100000),
        );
        // Word 3: Stack size (0o10000 = 4096 words)
        bus.write_word_ram(
            Address(BRC_STACK_SIZE),
            Word::new(CdrCode::Next, DataType::Fixnum, 0o10000),
        );

        // 2. Setup EmbCommArea at EMB_COMM_AREA_ADDRESS (0o001011000)
        let ca = EMB_COMM_AREA_ADDRESS;
        bus.write_word(Address(ca + CommAreaOffset::IDENTIFIER), Word::new(CdrCode::Next, DataType::Fixnum, MAGIC_IDENTIFIER_DBME));
        bus.write_word(Address(ca + CommAreaOffset::VERSION), Word::new(CdrCode::Next, DataType::Fixnum, COMM_ARCHITECTURE_VERSION));
        bus.write_word(Address(ca + CommAreaOffset::SYSTEM_TYPE), Word::new(CdrCode::Next, DataType::Fixnum, SYSTEM_TYPE_MACIVORY3));
        bus.write_word(Address(ca + CommAreaOffset::NUMBER_OF_SLOTS), Word::new(CdrCode::Next, DataType::Fixnum, 128));
        bus.write_word(Address(ca + CommAreaOffset::COMM_MEMORY_SIZE), Word::new(CdrCode::Next, DataType::Fixnum, 0x10000));
        bus.write_word(Address(ca + CommAreaOffset::LIFE_SUPPORT_VERSION), Word::new(CdrCode::Next, DataType::Fixnum, 420));
        bus.write_word(Address(ca + CommAreaOffset::FEP_BUFFER_START), Word::new(CdrCode::Next, DataType::PhysicalAddress, FEP_BUFFER_ADDRESS));
        bus.write_word(Address(ca + CommAreaOffset::FEP_BUFFER_SIZE), Word::new(CdrCode::Next, DataType::Fixnum, FEP_BUFFER_SIZE_WORDS));
        bus.write_word(Address(ca + CommAreaOffset::COLD_LOAD_CHANNEL), Word::new(CdrCode::Next, DataType::PhysicalAddress, COLD_LOAD_CHANNEL_ADDRESS));
        bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
        bus.write_word(Address(ca + CommAreaOffset::GUEST_STATUS), Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Initializing as u32));

        // 3. Setup ColdLoadChannel at COLD_LOAD_CHANNEL_ADDRESS (0o001012000)
        let clc = COLD_LOAD_CHANNEL_ADDRESS;
        bus.write_word(Address(clc + ColdLoadOffset::CHANNEL_TYPE), Word::new(CdrCode::Next, DataType::Fixnum, 5)); // ChannelTypeColdLoad = 5
        bus.write_word(Address(clc + ColdLoadOffset::UNIT), Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(Address(clc + ColdLoadOffset::NEXT_CHANNEL), Word::new(CdrCode::Next, DataType::Null, 0));

        // Display output queue starts at clc + 32
        let disp_q_addr = clc + 32;
        bus.write_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR), Word::new(CdrCode::Next, DataType::PhysicalAddress, disp_q_addr));
        Self::init_emb_queue(bus, disp_q_addr, 4, 1024);

        // Keyboard input queue starts at clc + 32 + 5 + 1024
        let kbd_q_addr = disp_q_addr + EmbQueueOffset::FIRST_ELEMENT + 1024;
        bus.write_word(Address(clc + ColdLoadOffset::KEYBOARD_QUEUE_PTR), Word::new(CdrCode::Next, DataType::PhysicalAddress, kbd_q_addr));
        Self::init_emb_queue(bus, kbd_q_addr, 4, 256);
    }

    /// Initialize an `EmbQueue` struct in bus RAM.
    fn init_emb_queue(bus: &mut SystemBus, base_addr: u32, element_size: u32, queue_size: u32) {
        bus.write_word(Address(base_addr + EmbQueueOffset::ELEMENT_SIZE), Word::new(CdrCode::Next, DataType::Fixnum, element_size));
        bus.write_word(Address(base_addr + EmbQueueOffset::QUEUE_SIZE), Word::new(CdrCode::Next, DataType::Fixnum, queue_size));
        bus.write_word(Address(base_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(Address(base_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(Address(base_addr + EmbQueueOffset::SIGNAL), Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFFF)); // -1 (no signal)
    }

    /// Poll life-support channels and requests (called periodically or on memory access).
    pub fn poll(&mut self, bus: &mut SystemBus) {
        self.poll_cold_load_display(bus);
        self.poll_reset_request(bus);
    }

    /// Poll the Cold Load Channel display queue and decode pending commands.
    fn poll_cold_load_display(&mut self, bus: &mut SystemBus) {
        let clc = COLD_LOAD_CHANNEL_ADDRESS;
        let disp_q_word = bus.read_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR));
        let disp_q_addr = disp_q_word.data();
        if disp_q_addr == 0 {
            return;
        }

        let queue_size = bus.read_word(Address(disp_q_addr + EmbQueueOffset::QUEUE_SIZE)).data();
        let put_idx = bus.read_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX)).data();
        let mut take_idx = bus.read_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX)).data();

        if queue_size == 0 || put_idx == take_idx {
            return;
        }

        while take_idx != put_idx {
            let elem_addr = disp_q_addr + EmbQueueOffset::FIRST_ELEMENT + take_idx;
            let command_word = bus.read_word(Address(elem_addr)).data();

            let opcode = ColdLoadOpcode::from((command_word >> 24) & 0xFF);
            let data = command_word & 0x00FF_FFFF;

            self.handle_cold_load_command(opcode, data);

            take_idx = (take_idx + 1) % queue_size;
        }

        bus.write_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, take_idx));
    }

    /// Decode and execute a cold-load stream command.
    fn handle_cold_load_command(&mut self, opcode: ColdLoadOpcode, data: u32) {
        match opcode {
            ColdLoadOpcode::DrawChar => {
                let ch = (data & 0xFF) as u8;
                let mut out = self.console_output.lock().unwrap();
                out.push(ch);
                print!("{}", ch as char);
            }
            ColdLoadOpcode::SetCursorpos => {
                let x = data & 0xFFF;
                if x == 0 {
                    let mut out = self.console_output.lock().unwrap();
                    out.push(b'\n');
                    println!();
                }
            }
            ColdLoadOpcode::ClearRestOfLine => {}
            ColdLoadOpcode::ClearRestOfWindow => {
                let mut out = self.console_output.lock().unwrap();
                out.extend_from_slice(b"\n--- [Screen Cleared] ---\n");
                println!("\n--- [Screen Cleared] ---");
            }
            ColdLoadOpcode::Beep => {
                print!("\x07");
            }
            _ => {}
        }
    }

    /// Poll and handle guest reset requests (e.g. DevicePROMResetRequest or BootReset).
    fn poll_reset_request(&mut self, bus: &mut SystemBus) {
        let ca = EMB_COMM_AREA_ADDRESS;
        let req_word = bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST));
        let req = ResetRequest::from(req_word.data() as i32);

        match req {
            ResetRequest::BootReset => {
                tracing::info!("MacIvory guest issued BootResetRequest; resetting kernel feeder");
                self.kernel_offset = 0;
                bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
            }
            ResetRequest::DevicePROMReset => {
                self.feed_kernel_chunk(bus);
                bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
            }
            _ => {}
        }
    }

    /// Feed the next chunk of the kernel image into `fep_buffer_start`.
    fn feed_kernel_chunk(&mut self, bus: &mut SystemBus) {
        let Some(image) = &self.kernel_image else {
            return;
        };

        if self.kernel_offset >= image.len() {
            tracing::info!("MacIvory: kernel feeder reached end of file");
            return;
        }

        let chunk_words = FEP_BUFFER_SIZE_WORDS as usize;
        let chunk_bytes = chunk_words * 4;
        let remaining = image.len() - self.kernel_offset;
        let to_copy = remaining.min(chunk_bytes);

        tracing::info!("MacIvory: feeding {} bytes of kernel into buffer at offset {}", to_copy, self.kernel_offset);

        // Copy big-endian 32-bit words into fep_buffer_start
        let word_count = (to_copy + 3) / 4;
        for w in 0..word_count {
            let b_idx = self.kernel_offset + w * 4;
            let b0 = image.get(b_idx).copied().unwrap_or(0) as u32;
            let b1 = image.get(b_idx + 1).copied().unwrap_or(0) as u32;
            let b2 = image.get(b_idx + 2).copied().unwrap_or(0) as u32;
            let b3 = image.get(b_idx + 3).copied().unwrap_or(0) as u32;

            let data = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
            bus.write_word(Address(FEP_BUFFER_ADDRESS + w as u32), Word::new(CdrCode::Next, DataType::Fixnum, data));
        }

        self.kernel_offset += to_copy;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ivory_rom::RomImage;

    #[test]
    fn test_macivory_memory_initialization() {
        let mut bus = SystemBus::new(RomImage::empty());
        let ls = MacIvoryLifeSupport::new(None);
        ls.initialize_memory(&mut bus);

        // 1. Verify BootROM Comm Area
        let comm_ptr = bus.read_word(Address(BRC_EMB_COMM_AREA));
        assert_eq!(comm_ptr.data(), EMB_COMM_AREA_ADDRESS);
        assert_eq!(comm_ptr.tag(), DataType::PhysicalAddress);

        let sys_type = bus.read_word(Address(BRC_SYSTEM_TYPE));
        assert_eq!(sys_type.data(), SYSTEM_TYPE_MACIVORY3);

        // 2. Verify EmbCommArea
        let id_word = bus.read_word(Address(EMB_COMM_AREA_ADDRESS + CommAreaOffset::IDENTIFIER));
        assert_eq!(id_word.data(), MAGIC_IDENTIFIER_DBME);

        let ver_word = bus.read_word(Address(EMB_COMM_AREA_ADDRESS + CommAreaOffset::VERSION));
        assert_eq!(ver_word.data(), COMM_ARCHITECTURE_VERSION);

        let fep_buf = bus.read_word(Address(EMB_COMM_AREA_ADDRESS + CommAreaOffset::FEP_BUFFER_START));
        assert_eq!(fep_buf.data(), FEP_BUFFER_ADDRESS);
    }

    #[test]
    fn test_cold_load_output_stream_decoding() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = MacIvoryLifeSupport::new(None);
        ls.initialize_memory(&mut bus);

        // Write 'H', 'e', 'l', 'l', 'o' to display output queue
        let clc = COLD_LOAD_CHANNEL_ADDRESS;
        let disp_q_addr = bus.read_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR)).data();

        let chars = b"Hello";
        for (i, &c) in chars.iter().enumerate() {
            let cmd = ((ColdLoadOpcode::DrawChar as u32) << 24) | (c as u32);
            bus.write_word(Address(disp_q_addr + EmbQueueOffset::FIRST_ELEMENT + i as u32), Word::new(CdrCode::Next, DataType::Fixnum, cmd));
        }
        bus.write_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, chars.len() as u32));

        // Poll life-support
        ls.poll(&mut bus);

        // Verify captured characters
        let captured = ls.console_output().lock().unwrap().clone();
        assert_eq!(captured, b"Hello");

        // Verify take index was advanced
        let take_idx = bus.read_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX)).data();
        assert_eq!(take_idx, chars.len() as u32);
    }
}
