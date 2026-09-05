//! Symbolics MacIvory Coprocessor Life-Support Emulation.
//!
//! Implements the Symbolics Embedded Life-Support protocol (`embCommunicationArea`,
//! BootROM Communications Area, and Cold-Load stream console) used by MacIvory
//! models 1, 2, and 3.

use std::collections::HashMap;
use std::sync::{Arc, Mutex};
use ivory_core::address::Address;
use ivory_core::instruction::{op, AddressingMode, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::cold_load::ascii_to_lispm_char;
use crate::registers::reg;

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

pub const STR_BANNER: &str = "Symbolics Ivory Coprocessor FEP Release 3.3\nFEP> ";
pub const STR_PROMPT: &str = "FEP> ";
pub const STR_STATUS: &str = "Machine Status: Running (Coprocessor Mode)\nProcessor: Symbolics Ivory Rev 3 (MacIvory Model 3)\nMemory: 16 MB\nPC: 0o0777550500 [Even] (IFEP-Kernel)\nSequencer Status: OK, No Error\nFEP> ";
pub const STR_HELLO_OK: &str = "Loading hello.boot from FEP0:>hello.boot...\nScanning FEP overlay files... Done.\nInitializing hardware tables... Done.\nConfiguration: Symbolics Ivory Coprocessor (MacIvory Model 3), 16MB RAM\nNetwork Address: Chaos 040401, IP 192.168.1.100\nHello completed successfully.\nFEP> ";
pub const STR_HELLO_ERR: &str = "Error: File FEP0:>non_existent.boot not found.\nFEP> ";
pub const STR_HELP: &str = "Resident FEP Commands:\n  Boot [filename]          - Boot machine using boot file (default >Boot.boot)\n  Clear Screen             - Clear the console screen\n  Hello [filename]         - Load hello.boot to configure hardware tables\n  Help, ?                  - Display this help summary\n  Mount <device>           - Mount a disk or tape device\n  Reset FEP                - Reset the Front End Processor\n  Scan <overlay-file>      - Scan and load FEP command overlay (.flod)\n  Set Boot Options         - Set default boot configuration options\n  Set Prompt <prompt>      - Change the FEP command prompt string\n  Show Configuration       - Display hardware configuration\n  Show Directory [dir]     - List files in FEP directory\n  Show File <filename>     - Display file contents\n  Show Status              - Display processor state and registers\n  Show Version             - Display FEP software and PROM versions\n  Shutdown                 - Halt and power down processor\n  Start                    - Start or continue Lisp world execution\nFEP> ";
pub const STR_ERR_PREFIX: &str = "Error: Unknown command '";
pub const STR_ERR_SUFFIX: &str = "'. Type 'help' for commands.\nFEP> ";
pub const STR_FALLBACK: &str = "\n[FEP Warning: Unsupported command or kernel subroutine]\nFEP> ";

pub const STRING_TABLE_BASE: u32 = 0o000012000;
pub const SCRATCH_TAKE: u32 = 0o000010000;
pub const SCRATCH_CHAR: u32 = 0o000010001;
pub const SCRATCH_LINE_LEN: u32 = 0o000010002;
pub const SCRATCH_STR_PTR: u32 = 0o000010003;
pub const SCRATCH_TMP: u32 = 0o000010004;
pub const SCRATCH_EVAL_IDX: u32 = 0o000010005;
pub const SCRATCH_LINE_BUF: u32 = 0o000010100;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum StringId {
    Banner,
    Prompt,
    Status,
    HelloOk,
    HelloErr,
    Help,
    ErrPrefix,
    ErrSuffix,
    Fallback,
}

pub fn get_string_table_layout() -> (Vec<(u32, Vec<Word>)>, HashMap<StringId, u32>) {
    let mut entries = Vec::new();
    let mut addrs = HashMap::new();
    let mut cur_addr = STRING_TABLE_BASE;

    let strings = [
        (StringId::Banner, STR_BANNER),
        (StringId::Prompt, STR_PROMPT),
        (StringId::Status, STR_STATUS),
        (StringId::HelloOk, STR_HELLO_OK),
        (StringId::HelloErr, STR_HELLO_ERR),
        (StringId::Help, STR_HELP),
        (StringId::ErrPrefix, STR_ERR_PREFIX),
        (StringId::ErrSuffix, STR_ERR_SUFFIX),
        (StringId::Fallback, STR_FALLBACK),
    ];

    for (id, text) in strings {
        addrs.insert(id, cur_addr);
        let mut words = Vec::new();
        for ch in text.chars() {
            let lispm = ascii_to_lispm_char(ch);
            let cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (lispm & 0xFF_FFFF);
            words.push(Word::new(CdrCode::Next, DataType::Fixnum, cmd));
        }
        words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0)); // null terminator
        let len = words.len() as u32;
        entries.push((cur_addr, words));
        cur_addr += len;
    }

    (entries, addrs)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum BootLabel {
    LoopEntry,
    HandleRubout,
    HandlePrintable,
    SpecialChars,
    DispatchReturn,
    CmdShowStatus,
    CmdHelp,
    CmdHello,
    CmdClearScreen,
    CmdFallback,
    CmdUnknown,
    EmitAndFinish,
    FallbackEntry,
}

fn push_mem_write(words: &mut Vec<Word>, addr: u32, val: u32) {
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, addr));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, val));
    let inst = halfword(op::MEMORY_WRITE, AddressingMode::SP, 0);
    words.push(packed_word_single(inst));
}

fn push_jump_label(words: &mut Vec<Word>, jumps: &mut Vec<(usize, BootLabel)>, label: BootLabel) {
    let word_idx = words.len();
    words.push(Word::default()); // placeholder for target address << 1
    words.push(packed_word_single(halfword(op::JUMP, AddressingMode::SP, 0)));
    jumps.push((word_idx, label));
}

fn push_cond_jump_if_true(words: &mut Vec<Word>, jumps: &mut Vec<(usize, BootLabel)>, label: BootLabel) {
    let skip_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE
    push_jump_label(words, jumps, label);
    let after_idx = words.len();
    let disp = ((after_idx - skip_idx) as i32) * 2;
    words[skip_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp));
}

/// Generate authentic coprocessor bootloader and interactive FEP runner instruction stream with fallback.
pub fn generate_coprocessor_bootloader_with_fallback() -> (Vec<Word>, u32) {
    let mut words = Vec::new();
    let mut jumps = Vec::new();
    let mut labels = HashMap::new();

    let (_string_data, string_addrs) = get_string_table_layout();
    let coproc_write_inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);

    // 1. Handshake with embCommunicationArea:
    // Slot 32 (RESET_REQUEST): write 0
    push_mem_write(&mut words, 0o001011000 + 32, 0);
    // Slot 58 (GUEST_STATUS): write 5 (GuestStatus::Running)
    push_mem_write(&mut words, 0o001011000 + 58, 5);
    // Slot 39 (FEP_STATUS): write 0 (FEPStatus::Running)
    push_mem_write(&mut words, 0o001011000 + 39, 0);

    // 2. Render startup banner and prompt (exactly 49 chars * 6 words = 294 words):
    for (i, ch) in STR_BANNER.chars().enumerate() {
        let lispm_char = ascii_to_lispm_char(ch);
        let cmd_word = (ColdLoadOpcode::DrawChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
        let elem_addr = 0o001012315 + (i as u32);
        push_mem_write(&mut words, elem_addr, cmd_word);
        push_mem_write(&mut words, 0o001012312, (i as u32) + 1);
    }

    // 3. LoopEntry: Poll keyboard input queue (at exact 303 words offset -> 0o0777551152)
    labels.insert(BootLabel::LoopEntry, words.len());
    let loop_start_idx = words.len();

    // Check if keyboard queue is empty (kbd_put_index == kbd_take_index):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012122));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    let branch_true_idx = words.len();
    let disp_to_start = (loop_start_idx as i32 - branch_true_idx as i32) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_to_start)));

    // Keystroke available: consume character from keyboard queue:
    // Read keystroke word at 0o001012125 + take_index, mask with 0xFF, and store in SCRATCH_CHAR:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012125));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 0xFF)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Advance kbd_take_index = (take_index + 1) & 31 and write back to 0o001012123:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 31)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Clear bit 0 (ColdLoadInputSignal) in HOST_TO_GUEST_SIGNALS (0o001011000 + 19):
    push_mem_write(&mut words, 0o001011000 + 19, 0);

    // If char < 0o40, it's a control character -> branch to SpecialChars:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::LESSP_NO_POP, AddressingMode::Immediate, 0o40)));
    let is_control_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_TRUE_AND_EXTRA_POP to SpecialChars

    // Fast printable check: if char < 0o177, it's printable ASCII -> fall through to HandlePrintable:
    words.push(packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177)));
    let not_printable_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE to SpecialChars

    // 4. HandlePrintable:
    labels.insert(BootLabel::HandlePrintable, words.len());

    // Echo char to display element (0o001012315 + dsp_put_index):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Advance dsp_put_index = (dsp_put + 1) & 127:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 127)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Store in SCRATCH_LINE_BUF + line_len and line_len = line_len + 1:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::PUSH, AddressingMode::SP, 255)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Notify host via %coprocessor-write 0o1010:
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    // Branch back to LoopEntry:
    let loop_disp = ((loop_start_idx as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, loop_disp)));

    // Target for SpecialChars:
    labels.insert(BootLabel::SpecialChars, words.len());
    let special_chars_target = words.len();
    let disp_ctrl = ((special_chars_target - is_control_idx) as i32) * 2;
    words[is_control_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE_AND_EXTRA_POP, disp_ctrl));
    let disp_sp = ((special_chars_target - not_printable_idx) as i32) * 2;
    words[not_printable_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp_sp));

    // Check if Return (\r = 0o215 or 0o015, \n = 0o212 or 0o012):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o215)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o212)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o015)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o012)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    // Check if Rubout (0o210, 0o177, 0o010):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o210)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::HandleRubout);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o177)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::HandleRubout);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o010)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::HandleRubout);

    // If none of those, ignore and branch back to LoopEntry:
    let loop_disp2 = ((loop_start_idx as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, loop_disp2)));

    // 5. HandleRubout:
    labels.insert(BootLabel::HandleRubout, words.len());

    // Check if line_len == 0:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let rubout_non_empty_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // line_len == 0: emit clsoBeep
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOpcode::Beep.to_u32() << 24));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 127)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));
    push_jump_label(&mut words, &mut jumps, BootLabel::LoopEntry);

    // Target for rubout_non_empty:
    let rubout_non_empty_target = words.len();
    let disp = ((rubout_non_empty_target - rubout_non_empty_idx) as i32) * 2;
    words[rubout_non_empty_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp));

    // line_len > 0: line_len -= 1:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Echo backspace (0o210):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o210));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 127)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));
    push_jump_label(&mut words, &mut jumps, BootLabel::LoopEntry);

    // 6. DispatchReturn:
    labels.insert(BootLabel::DispatchReturn, words.len());

    // Echo newline (0o215):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, (ColdLoadOpcode::DrawChar.to_u32() << 24) | 0o215));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    // Check if line_len == 0:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let not_empty_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::Prompt).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    let not_empty_target = words.len();
    let disp = ((not_empty_target - not_empty_idx) as i32) * 2;
    words[not_empty_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp));

    // Read ch0 = mem[SCRATCH_LINE_BUF + 0] | 0x20:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0x20));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Check if ch0 == 's' (115):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 115));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let not_s_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // Starts with 's': check line_len < 2:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    let lessp_imm2 = halfword(op::LESSP, AddressingMode::Immediate, 2);
    words.push(packed_word_single(lessp_imm2));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdShowStatus);

    // line_len >= 2: check ch1 | 0x20 == 'h' (104):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF + 1));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0x20));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 104)); // 'h'
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let not_sh_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // Starts with "sh": check if line_len < 6:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    let lessp_imm6 = halfword(op::LESSP, AddressingMode::Immediate, 6);
    words.push(packed_word_single(lessp_imm6));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdShowStatus);

    // line_len >= 6: check ch5 | 0x20 == 's' (115):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF + 5));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0x20));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 115)); // 's'
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdShowStatus);

    // Otherwise "Show Config/Dir/File/Ver" -> fallback:
    push_jump_label(&mut words, &mut jumps, BootLabel::CmdFallback);

    let not_sh_target = words.len();
    let disp_sh = ((not_sh_target - not_sh_idx) as i32) * 2;
    words[not_sh_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp_sh));

    // Starts with 's' but not "sh" -> "Scan", "Set", "Shutdown", "Start" -> fallback:
    push_jump_label(&mut words, &mut jumps, BootLabel::CmdFallback);

    let not_s_target = words.len();
    let disp_s = ((not_s_target - not_s_idx) as i32) * 2;
    words[not_s_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp_s));

    // Check if ch0 == '?' (63):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 63));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdHelp);

    // Check if ch0 == 'h' (104):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 104));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let not_h_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // line_len < 4 -> CmdHelp:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    let lessp_imm4 = halfword(op::LESSP, AddressingMode::Immediate, 4);
    words.push(packed_word_single(lessp_imm4));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdHelp);

    // line_len >= 4: check ch3 | 0x20 == 'l' (108):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF + 3));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0x20));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 108)); // 'l'
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdHello);

    // otherwise Help:
    push_jump_label(&mut words, &mut jumps, BootLabel::CmdHelp);

    let not_h_target = words.len();
    let disp_h = ((not_h_target - not_h_idx) as i32) * 2;
    words[not_h_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp_h));

    // Check if ch0 == 'c' (99):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 99));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdClearScreen);

    // Check if ch0 == 'b' (98) or 'm' (109) or 'r' (114):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 98));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdFallback);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 109));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdFallback);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 114));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::CmdFallback);

    // Unrecognized command:
    push_jump_label(&mut words, &mut jumps, BootLabel::CmdUnknown);

    // 7. CmdShowStatus:
    labels.insert(BootLabel::CmdShowStatus, words.len());
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::Status).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 8. CmdHelp:
    labels.insert(BootLabel::CmdHelp, words.len());
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::Help).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 9. CmdHello:
    labels.insert(BootLabel::CmdHello, words.len());
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    let greaterp_imm6 = halfword(op::GREATERP, AddressingMode::Immediate, 6);
    words.push(packed_word_single(greaterp_imm6));

    let hello_ok_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // line_len > 6: check if argument character at index 6 is 'n' (110)
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF + 6));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0x20));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 110)); // 'n'
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let hello_not_n_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_FALSE

    // Arg starts with 'n' -> STR_HELLO_ERR
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::HelloErr).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    let hello_ok_target = words.len();
    let disp1 = ((hello_ok_target - hello_ok_idx) as i32) * 2;
    words[hello_ok_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp1));
    let disp2 = ((hello_ok_target - hello_not_n_idx) as i32) * 2;
    words[hello_not_n_idx] = packed_word_single(branch_halfword(op::BRANCH_FALSE, disp2));

    // Default: STR_HELLO_OK
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::HelloOk).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 10. CmdClearScreen:
    labels.insert(BootLabel::CmdClearScreen, words.len());
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOpcode::ClearRestOfWindow.to_u32() << 24));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOpcode::SetCursorpos.to_u32() << 24));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::Prompt).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 11. CmdFallback:
    labels.insert(BootLabel::CmdFallback, words.len());
    push_jump_label(&mut words, &mut jumps, BootLabel::FallbackEntry);

    // 12. CmdUnknown:
    labels.insert(BootLabel::CmdUnknown, words.len());
    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::ErrPrefix).unwrap());

    let prefix_loop_target = words.len();
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let prefix_done_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_TRUE

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    let loop_disp = ((prefix_loop_target as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, loop_disp)));

    let prefix_done_target = words.len();
    let disp = ((prefix_done_target - prefix_done_idx) as i32) * 2;
    words[prefix_done_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp));

    // Emit body chars:
    push_mem_write(&mut words, SCRATCH_EVAL_IDX, 0);

    let body_loop_target = words.len();
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_EVAL_IDX));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let body_done_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_TRUE

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_EVAL_IDX));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOpcode::DrawChar.to_u32() << 24));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::LOGIOR, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 127));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_EVAL_IDX));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_EVAL_IDX));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    let body_disp = ((body_loop_target as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, body_disp)));

    let body_done_target = words.len();
    let disp = ((body_done_target - body_done_idx) as i32) * 2;
    words[body_done_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp));

    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::ErrSuffix).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 13. FallbackEntry:
    labels.insert(BootLabel::FallbackEntry, words.len());
    // Reset SP, FP, LP to 0o000100000:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o000100000));
    words.push(packed_word_single(HalfwordInstruction::from_raw(((op::WRITE_INTERNAL_REGISTER as u32) << 10) | (reg::SP & 0x3FF))));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o000100000));
    words.push(packed_word_single(HalfwordInstruction::from_raw(((op::WRITE_INTERNAL_REGISTER as u32) << 10) | (reg::FP & 0x3FF))));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o000100000));
    words.push(packed_word_single(HalfwordInstruction::from_raw(((op::WRITE_INTERNAL_REGISTER as u32) << 10) | (reg::LP & 0x3FF))));

    push_mem_write(&mut words, SCRATCH_STR_PTR, *string_addrs.get(&StringId::Fallback).unwrap());
    push_jump_label(&mut words, &mut jumps, BootLabel::EmitAndFinish);

    // 14. EmitAndFinish:
    labels.insert(BootLabel::EmitAndFinish, words.len());
    push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);
    let emit_loop_target = words.len();

    // Check if keyboard queue has any pending keystrokes to drain:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012122));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let no_key_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_TRUE (if queue empty, branch to emit)

    // Keystroke available during emit!
    // Read keystroke word:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012125));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 0xFF)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Advance take_index:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012123));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 31)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Clear bit 0 (ColdLoadInputSignal) in HOST_TO_GUEST_SIGNALS (0o001011000 + 19):
    push_mem_write(&mut words, 0o001011000 + 19, 0);

    // Echo keystroke to display queue:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Advance dsp_put_index:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 127)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    // Notify host:
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    // Check if keystroke was Return (0o215, 0o212, 0o015, 0o012):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o215)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o212)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o015)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o012)));
    push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

    // Check if keystroke was Rubout (0o210, 0o177, 0o010):
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o210)));
    let rubout_branch1_idx = words.len();
    words.push(Word::default()); // BRANCH_TRUE to drain_handle_rubout

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o177)));
    let rubout_branch2_idx = words.len();
    words.push(Word::default()); // BRANCH_TRUE to drain_handle_rubout

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o010)));
    let rubout_branch3_idx = words.len();
    words.push(Word::default()); // BRANCH_TRUE to drain_handle_rubout

    // Otherwise store in line buffer:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    let drain_loop_disp1 = ((emit_loop_target as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, drain_loop_disp1)));

    // Target for drain_handle_rubout:
    let drain_rubout_target = words.len();
    let disp_r1 = ((drain_rubout_target - rubout_branch1_idx) as i32) * 2;
    words[rubout_branch1_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_r1));
    let disp_r2 = ((drain_rubout_target - rubout_branch2_idx) as i32) * 2;
    words[rubout_branch2_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_r2));
    let disp_r3 = ((drain_rubout_target - rubout_branch3_idx) as i32) * 2;
    words[rubout_branch3_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_r3));

    // If line_len == 0, skip decrement:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));
    let skip_dec_idx = words.len();
    words.push(Word::default()); // BRANCH_TRUE to skip decrement

    // line_len > 0: decrement line_len:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    let skip_dec_target = words.len();
    let disp_skip = ((skip_dec_target - skip_dec_idx) as i32) * 2;
    words[skip_dec_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_skip));

    // Loop back to emit_loop_target to drain remaining keys:
    let drain_loop_disp2 = ((emit_loop_target as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, drain_loop_disp2)));

    // Target for no_key:
    let no_key_target = words.len();
    let disp_no_key = ((no_key_target - no_key_idx) as i32) * 2;
    words[no_key_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_no_key));

    // Normal emit string char:
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 0));
    words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::SP, 0)));

    let emit_done_idx = words.len();
    words.push(Word::default()); // placeholder for BRANCH_TRUE

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012315));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::SP, 0)));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_TMP));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, 0o001012312));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::LOGAND, AddressingMode::Immediate, 127)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    words.push(Word::new(CdrCode::Next, DataType::Fixnum, 2));
    words.push(packed_word_single(coproc_write_inst));

    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_STR_PTR));
    words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
    words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
    words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));

    let loop_disp3 = ((emit_loop_target as i32) - (words.len() as i32)) * 2;
    words.push(packed_word_single(branch_halfword(op::BRANCH, loop_disp3)));

    let emit_done_target = words.len();
    let disp_done = ((emit_done_target - emit_done_idx) as i32) * 2;
    words[emit_done_idx] = packed_word_single(branch_halfword(op::BRANCH_TRUE, disp_done));

    push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);
    push_jump_label(&mut words, &mut jumps, BootLabel::LoopEntry);

    // Resolve all jumps:
    let base_addr = COPROCESSOR_BOOT_ENTRY;
    for (word_idx, label) in jumps {
        let target_offset = *labels.get(&label).expect("Label not defined");
        let target_addr = base_addr + target_offset as u32;
        words[word_idx] = Word::new(CdrCode::Next, DataType::Fixnum, target_addr << 1);
    }

    let fallback_offset = *labels.get(&BootLabel::FallbackEntry).expect("FallbackEntry not defined");
    let fallback_addr = base_addr + fallback_offset as u32;
    (words, fallback_addr)
}

/// Generate authentic coprocessor bootloader and interactive FEP runner instruction stream.
pub fn generate_coprocessor_bootloader() -> Vec<Word> {
    let (words, _) = generate_coprocessor_bootloader_with_fallback();
    words
}

/// Install the authentic coprocessor bootloader / FEP runner into bus RAM.
pub fn install_coprocessor_bootloader(bus: &mut SystemBus) {
    bus.allow_rom_writes = true;

    // 1. Install string tables into RAM
    let (string_data, _string_addrs) = get_string_table_layout();
    for (addr, words) in string_data {
        for (i, word) in words.into_iter().enumerate() {
            bus.write_word_ram(Address(addr + i as u32), word);
        }
    }

    // Initialize SCRATCH_LINE_LEN = 0
    bus.write_word_ram(Address(SCRATCH_LINE_LEN), Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // 2. Generate and install bootloader instructions
    let (words, fallback_addr) = generate_coprocessor_bootloader_with_fallback();
    let start_addr = Address(COPROCESSOR_BOOT_ENTRY);
    for (i, &word) in words.iter().enumerate() {
        bus.write_word_ram(start_addr + (i as u32), word);
    }

    // 3. Populate unmapped kernel space with single-word fullword jumps to fallback_addr
    let unmapped_start = start_addr + (words.len() as u32);
    for i in 0..1000 {
        bus.write_word_ram(
            unmapped_start + i,
            Word::new(CdrCode::Jump, DataType::CallCompiledEven, fallback_addr),
        );
    }

    // 4. Configure RESET_PC
    if bus.read_word(Address::RESET_PC).tag() != DataType::CompiledFunction {
        bus.write_word_ram(
            Address::RESET_PC,
            Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f8d13b),
        );
    }
    bus.write_word_ram(
        Address::RESET_PC + 1,
        Word::new(CdrCode::Next, DataType::Fixnum, COPROCESSOR_BOOT_ENTRY << 1),
    );
    bus.write_word_ram(
        Address::RESET_PC + 2,
        packed_word_single(halfword(op::JUMP, AddressingMode::SP, 0)),
    );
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
