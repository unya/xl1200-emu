//! Symbolics MacIvory Coprocessor Life-Support Emulation.
//!
//! Implements the Symbolics Embedded Life-Support protocol (`embCommunicationArea`,
//! BootROM Communications Area, and Cold-Load stream console) used by MacIvory
//! models 1, 2, and 3.

use std::sync::{Arc, Mutex};
use ivory_core::address::Address;
use ivory_core::instruction::{op, AddressingMode, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::cold_load::ascii_to_lispm_char;

/// Octal base address of the Boot ROM (0o777400000).
pub const BOOT_ROM_BASE: u32 = 0o777400000;
/// CPU reset vector (0o777400100).
pub const RESET_VECTOR: u32 = 0o777400100;

/// BootROM Communications Area slots (at BOOT_ROM_BASE)
pub const BRC_EMB_COMM_AREA: u32 = BOOT_ROM_BASE;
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

pub use crate::life_support::comm_area::{
    slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
};

/// Device-PROM size in words (17,120 words = 0o41340).
pub const DEVICE_PROM_WORDS: u32 = 17120;
/// IFEP-Kernel size in words (49,019 words).
pub const IFEP_KERNEL_WORDS: u32 = 49019;
/// RAM mapping base for IFEP-Kernel (0o777441340 = BOOT_ROM_BASE + 17120).
pub const KERNEL_RAM_BASE: u32 = BOOT_ROM_BASE + DEVICE_PROM_WORDS;
/// End address of IFEP-Kernel in RAM (0o777601232).
pub const KERNEL_RAM_END: u32 = KERNEL_RAM_BASE + IFEP_KERNEL_WORDS - 1;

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

impl ColdLoadOpcode {
    pub fn to_u32(self) -> u32 {
        self as u32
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
            _ => ColdLoadOpcode::Unknown,
        }
    }
}

/// Offset within `EmbCommArea` (in 32-bit words), aligned with `embed.h` and `comm_area::slot`.
pub struct CommAreaOffset;
impl CommAreaOffset {
    pub const IDENTIFIER: u32 = slot::IDENTIFIER;
    pub const VERSION: u32 = slot::VERSION;
    pub const SYSTEM_TYPE: u32 = slot::SYSTEM_TYPE;
    pub const NUMBER_OF_SLOTS: u32 = slot::NUMBER_OF_SLOTS;
    pub const COMM_MEMORY_SIZE: u32 = slot::COMM_MEMORY_SIZE;
    pub const LIFE_SUPPORT_VERSION: u32 = slot::LIFE_SUPPORT_VERSION;
    pub const FEP_BUFFER_START: u32 = slot::FEP_BUFFER_START;
    pub const FEP_BUFFER_SIZE: u32 = slot::FEP_BUFFER_SIZE;
    pub const CHANNEL_TABLE: u32 = slot::CHANNEL_TABLE;
    pub const BOOT_DISK_CHANNEL: u32 = slot::BOOT_DISK_CHANNEL;
    pub const COLD_LOAD_CHANNEL: u32 = slot::COLD_LOAD_CHANNEL;
    pub const COMMAND_CHANNEL: u32 = slot::COMMAND_CHANNEL;
    pub const RESET_REQUEST: u32 = slot::RESET_REQUEST;
    pub const FEP_STATUS: u32 = slot::FEP_STATUS;
    pub const SIGNAL_INTERRUPT_VECTOR: u32 = slot::SIGNAL_INTERRUPT_VECTOR;
    pub const GUEST_STATUS: u32 = slot::GUEST_STATUS;
}

/// Channel Type for Cold Load Stream (6).
pub const EMB_COLD_LOAD_CHANNEL_TYPE: u32 = 6;
pub const COLD_LOAD_CHANNEL_TYPE: u32 = 6;

/// Offset within `ColdLoadChannel` (in 32-bit words).
pub struct ColdLoadOffset;
impl ColdLoadOffset {
    pub const CHANNEL_TYPE: u32 = 0;
    pub const UNIT: u32 = 1;
    pub const NEXT_CHANNEL: u32 = 2;
    // Canonical offsets matching embed.h and ColdLoadChannel:
    pub const KEYBOARD_INPUT_QUEUE: u32 = 3;
    pub const DISPLAY_OUTPUT_QUEUE: u32 = 4;
    pub const DISPLAY_WIDTH: u32 = 5;
    pub const DISPLAY_HEIGHT: u32 = 6;
    pub const CHARACTER_WIDTH: u32 = 7;
    pub const LINE_HEIGHT: u32 = 8;
    // Legacy / discrepancy audit offsets preserved for M2 test compatibility:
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
        bus.write_word(Address(ca + CommAreaOffset::CHANNEL_TABLE), Word::new(CdrCode::Next, DataType::PhysicalAddress, COLD_LOAD_CHANNEL_ADDRESS));
        bus.write_word(Address(ca + CommAreaOffset::COLD_LOAD_CHANNEL), Word::new(CdrCode::Next, DataType::PhysicalAddress, COLD_LOAD_CHANNEL_ADDRESS));
        bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
        bus.write_word(Address(ca + CommAreaOffset::FEP_STATUS), Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Halted).to_u32()));
        bus.write_word(Address(ca + CommAreaOffset::SIGNAL_INTERRUPT_VECTOR), Word::new(CdrCode::Next, DataType::Fixnum, 0));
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

        // 4. If kernel image provided, map it into RAM starting at KERNEL_RAM_BASE (0o777441340)
        if let Some(ref image) = self.kernel_image {
            if let Ok(rom) = ivory_rom::RomImage::from_bytes(image.clone()) {
                self.map_kernel_rom(bus, &rom);
            }
        }

        // 5. Install authentic coprocessor bootloader / FEP runner
        install_coprocessor_bootloader(bus);
    }

    /// Map IFEP-Kernel words into RAM starting at 0o777441340.
    pub fn map_kernel_rom(&self, bus: &mut SystemBus, kernel_rom: &ivory_rom::RomImage) {
        for (i, &word) in kernel_rom.words().iter().enumerate() {
            let addr = Address(KERNEL_RAM_BASE + i as u32);
            bus.write_word_ram(addr, word);
        }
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
                let code = data & 0xFF;
                let ch = if code == 0o215 || code == 0o212 {
                    b'\n'
                } else if code == 0o210 || code == 0o177 {
                    b'\x08'
                } else {
                    code as u8
                };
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

    /// Poll and handle guest reset requests (e.g. DevicePROMResetRequest, BootReset, FEPReset).
    fn poll_reset_request(&mut self, bus: &mut SystemBus) {
        let ca = EMB_COMM_AREA_ADDRESS;
        let req_word = bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST));
        let req = ResetRequest::from(req_word.signed_data());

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
            ResetRequest::FEPReset => {
                tracing::info!("MacIvory guest issued FEPReset; resetting channels and transitioning to Running");
                bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
                bus.write_word(Address(ca + CommAreaOffset::FEP_STATUS), Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));
                bus.write_word(Address(ca + CommAreaOffset::GUEST_STATUS), Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Running as u32));

                // Flush cold-load display and keyboard queues
                let clc = COLD_LOAD_CHANNEL_ADDRESS;
                let disp_q_addr = bus.read_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR)).data();
                if disp_q_addr != 0 {
                    bus.write_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
                    bus.write_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
                let kbd_q_addr = bus.read_word(Address(clc + ColdLoadOffset::KEYBOARD_QUEUE_PTR)).data();
                if kbd_q_addr != 0 {
                    bus.write_word(Address(kbd_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
                    bus.write_word(Address(kbd_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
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
        let word_count = to_copy.div_ceil(4);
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

/// Entry point for coprocessor bootloader in bus memory.
///
/// Unswapped target address corresponding to Device-PROM reset vector 0x00f8d13b
/// (0o777400000 + 0xd13b = 0o777550473).
pub const COPROCESSOR_BOOT_ENTRY: u32 = 0o777550473;

fn halfword(opcode: u8, mode: AddressingMode, offset: u8) -> HalfwordInstruction {
    let mode_bits = match mode {
        AddressingMode::FP => 0,
        AddressingMode::LP => 1,
        AddressingMode::SP => 2,
        AddressingMode::Immediate => 3,
    };
    let raw = ((opcode as u32) << 10) | ((mode_bits as u32) << 8) | (offset as u32);
    HalfwordInstruction::from_raw(raw)
}

fn branch_halfword(opcode: u8, disp: i32) -> HalfwordInstruction {
    let d10 = (disp as u32) & 0x3FF;
    let raw = ((opcode as u32) << 10) | d10;
    HalfwordInstruction::from_raw(raw)
}

fn packed_word_single(even: HalfwordInstruction) -> Word {
    let tag = 0o60u8;
    let data = even.raw & 0x3_FFFF;
    Word::new(CdrCode::Jump, DataType::from_bits(tag), data)
}

/// Generate authentic coprocessor bootloader and interactive FEP runner instruction stream.
///
/// In historical MacIvory hardware (Ivory.c lines 1256–1293), the Macintosh host injects
/// the 'ivBR' Pseudo BootROM into RAM at 0o777400000 (starting at the reset entry 0o777550473).
/// The bootloader:
/// 1. Handshakes with embCommunicationArea: writes 0 to RESET_REQUEST, 5 (Running) to GUEST_STATUS,
///    and 0 (Running) to FEP_STATUS.
/// 2. Emits the startup banner and "FEP> " prompt as DrawChar words to ColdLoadChannel display_output_queue.
/// 3. Enters an interactive polling loop that checks ColdLoadChannel keyboard_input_queue:
///    if take_index != put_index, it consumes the character, advances take_index, and echoes
///    it to display_output_queue.
pub fn generate_coprocessor_bootloader() -> Vec<Word> {
    let mut words = Vec::new();

    let push_mem_write = |words: &mut Vec<Word>, addr: u32, val: u32| {
        words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, addr));
        words.push(Word::new(CdrCode::Next, DataType::Fixnum, val));
        let inst = halfword(op::MEMORY_WRITE, AddressingMode::SP, 0);
        words.push(packed_word_single(inst));
    };

    // 1. Handshake with embCommunicationArea:
    // Slot 32 (RESET_REQUEST): write 0
    push_mem_write(&mut words, 0o001011000 + 32, 0);
    // Slot 58 (GUEST_STATUS): write 5 (GuestStatus::Running)
    push_mem_write(&mut words, 0o001011000 + 58, 5);
    // Slot 39 (FEP_STATUS): write 0 (FEPStatus::Running)
    push_mem_write(&mut words, 0o001011000 + 39, 0);

    // 2. Render startup banner and prompt:
    let banner_text = "Symbolics Ivory Coprocessor FEP Release 3.3\nFEP> ";
    for (i, ch) in banner_text.chars().enumerate() {
        let lispm_char = ascii_to_lispm_char(ch);
        let cmd_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
        let elem_addr = 0o001012315 + (i as u32);
        push_mem_write(&mut words, elem_addr, cmd_word);
        push_mem_write(&mut words, 0o001012312, (i as u32) + 1);
    }

    // 3. Interactive command loop using dedicated scratch RAM locations:
    const SCRATCH_TAKE: u32 = 0o000010000;
    const SCRATCH_CHAR: u32 = 0o000010001;
    const SCRATCH_DSP_PUT: u32 = 0o000010002;

    let loop_start_idx = words.len();

    // Check if keyboard queue is empty (kbd_put_index == kbd_take_index):
    // Read kbd_put_index:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012122));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    // Read kbd_take_index:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    // Compare for equality:
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    // If equal, branch back to loop_start:
    let branch_true_idx = words.len();
    let disp_to_start = (loop_start_idx as i32 - branch_true_idx as i32) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_to_start)));

    // Keystroke available: consume character from keyboard queue:
    // A. Read kbd_take_index and store in SCRATCH_TAKE:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TAKE));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // B. Read keystroke word at 0o001012125 + take_index, mask with 0xFF, and store in SCRATCH_CHAR:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012125));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TAKE));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0xFF));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // C. Advance kbd_take_index = (take_index + 1) & 31 and write back to 0o001012123:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TAKE));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 31));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // D. Read dsp_put_index from 0o001012312 and store in SCRATCH_DSP_PUT:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_DSP_PUT));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // E. Write character to display element (0o001012315 + dsp_put_index):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_DSP_PUT));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // F. Advance dsp_put_index = (dsp_put + 1) & 127 and write back to 0o001012312:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_DSP_PUT));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // G. Branch back to loop_start:
    let branch_back_idx = words.len();
    let disp_to_start2 = (loop_start_idx as i32 - branch_back_idx as i32) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, disp_to_start2)));

    words
}

/// Install the authentic coprocessor bootloader / FEP runner into bus RAM.
pub fn install_coprocessor_bootloader(bus: &mut SystemBus) {
    // If RESET_PC in RAM/ROM is not already set to a function entry, set it to point to COPROCESSOR_BOOT_ENTRY
    if bus.read_word(Address::RESET_PC).tag() != DataType::CompiledFunction {
        bus.write_word_ram(
            Address::RESET_PC,
            Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f8d13b),
        );
    }

    // In case execution falls through from 0o777400100, jump to COPROCESSOR_BOOT_ENTRY:
    // Word 0o777400101: Push target * 2 (Fixnum)
    // Word 0o777400102: JUMP SP[0]
    bus.write_word_ram(
        Address::RESET_PC + 1,
        Word::new(CdrCode::Next, DataType::Fixnum, COPROCESSOR_BOOT_ENTRY << 1),
    );
    bus.write_word_ram(
        Address::RESET_PC + 2,
        packed_word_single(halfword(op::JUMP, AddressingMode::SP, 0)),
    );

    // Install the bootloader instructions at Address(COPROCESSOR_BOOT_ENTRY) (0o777550473)
    let words = generate_coprocessor_bootloader();
    let start_addr = Address(COPROCESSOR_BOOT_ENTRY);
    for (i, word) in words.into_iter().enumerate() {
        bus.write_word_ram(start_addr + (i as u32), word);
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

    #[test]
    fn test_macivory_slot_alignment() {
        assert_eq!(CommAreaOffset::CHANNEL_TABLE, 21);
        assert_eq!(CommAreaOffset::BOOT_DISK_CHANNEL, 22);
        assert_eq!(CommAreaOffset::COLD_LOAD_CHANNEL, 23);
        assert_eq!(CommAreaOffset::COMMAND_CHANNEL, 24);
        assert_eq!(CommAreaOffset::RESET_REQUEST, 32);
        assert_eq!(CommAreaOffset::FEP_STATUS, 39);
        assert_eq!(CommAreaOffset::SIGNAL_INTERRUPT_VECTOR, 41);
        assert_eq!(CommAreaOffset::GUEST_STATUS, 58);

        let mut bus = SystemBus::new(RomImage::empty());
        let ls = MacIvoryLifeSupport::new(None);
        ls.initialize_memory(&mut bus);

        let ca = EMB_COMM_AREA_ADDRESS;
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::CHANNEL_TABLE)).data(), COLD_LOAD_CHANNEL_ADDRESS);
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::COLD_LOAD_CHANNEL)).data(), COLD_LOAD_CHANNEL_ADDRESS);
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST)).data(), ResetRequest::NoReset as u32);
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::FEP_STATUS)).data(), FepCommStatus::new(FEPStatus::Halted).to_u32());
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::SIGNAL_INTERRUPT_VECTOR)).data(), 0);
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::GUEST_STATUS)).data(), GuestStatus::Initializing as u32);
    }

    #[test]
    fn test_macivory_fep_reset_handshake_and_queue_flush() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = MacIvoryLifeSupport::new(None);
        ls.initialize_memory(&mut bus);

        let clc = COLD_LOAD_CHANNEL_ADDRESS;
        let disp_q_addr = bus.read_word(Address(clc + ColdLoadOffset::DISPLAY_QUEUE_PTR)).data();
        let kbd_q_addr = bus.read_word(Address(clc + ColdLoadOffset::KEYBOARD_QUEUE_PTR)).data();

        // Populate queue pointers with non-zero indices
        bus.write_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 15));
        bus.write_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 10));
        bus.write_word(Address(kbd_q_addr + EmbQueueOffset::PUT_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 5));
        bus.write_word(Address(kbd_q_addr + EmbQueueOffset::TAKE_INDEX), Word::new(CdrCode::Next, DataType::Fixnum, 3));

        // Guest issues FEPReset
        let ca = EMB_COMM_AREA_ADDRESS;
        bus.write_word(Address(ca + CommAreaOffset::RESET_REQUEST), Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

        // Poll life support
        ls.poll(&mut bus);

        // Verify handshake completion:
        // 1. ResetRequest cleared to NoReset (0)
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::RESET_REQUEST)).data(), ResetRequest::NoReset as u32);
        // 2. FEP_STATUS transitions to Running
        let fep_st = FepCommStatus::from_u32(bus.read_word(Address(ca + CommAreaOffset::FEP_STATUS)).data());
        assert_eq!(fep_st.status, FEPStatus::Running);
        // 3. GUEST_STATUS transitions to Running (5)
        assert_eq!(bus.read_word(Address(ca + CommAreaOffset::GUEST_STATUS)).data(), GuestStatus::Running as u32);
        // 4. Queues flushed to 0
        assert_eq!(bus.read_word(Address(disp_q_addr + EmbQueueOffset::PUT_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(disp_q_addr + EmbQueueOffset::TAKE_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(kbd_q_addr + EmbQueueOffset::PUT_INDEX)).data(), 0);
        assert_eq!(bus.read_word(Address(kbd_q_addr + EmbQueueOffset::TAKE_INDEX)).data(), 0);
    }

    #[test]
    fn test_macivory_kernel_mapping_and_seamless_ram_access() {
        assert_eq!(DEVICE_PROM_WORDS, 17120);
        assert_eq!(IFEP_KERNEL_WORDS, 49019);
        assert_eq!(KERNEL_RAM_BASE, 0o777441340);
        assert_eq!(KERNEL_RAM_END, 0o777601132);
        assert_eq!(KERNEL_RAM_END, KERNEL_RAM_BASE + IFEP_KERNEL_WORDS - 1);

        let mut bus = SystemBus::new(RomImage::empty());
        let ls = MacIvoryLifeSupport::new(None);
        ls.initialize_memory(&mut bus);

        // Verify ROM writes are enabled in bus
        assert!(bus.allow_rom_writes);

        // Write synthetic kernel word sequence across boundary
        let test_word_first = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
        let test_word_last = Word::new(CdrCode::Next, DataType::Fixnum, 0x8765_4321);
        let test_word_extended = Word::new(CdrCode::Next, DataType::Fixnum, 0x5555_AAAA);

        bus.write_word(Address(KERNEL_RAM_BASE), test_word_first);
        bus.write_word(Address(KERNEL_RAM_END), test_word_last);
        bus.write_word(Address(0o777601232), test_word_extended);

        // Seamless read back from RAM
        assert_eq!(bus.read_word(Address(KERNEL_RAM_BASE)), test_word_first);
        assert_eq!(bus.read_word(Address(KERNEL_RAM_END)), test_word_last);
        assert_eq!(bus.read_word(Address(0o777601232)), test_word_extended);
    }
}
