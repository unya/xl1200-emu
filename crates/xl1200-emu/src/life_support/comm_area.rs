//! Embedded Communication Area (`embCommunicationArea`) structure & definitions.
//!
//! Maps to `docs/reference/macivory/substrate/embed.h`, `genera-original/sun/sun-ux-support/src/embed.h`,
//! and `genera-original/sys.sct/embedding/`.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;

/// Octal physical address of the Embedded Communication Area (0o001011000).
pub const EMB_COMM_AREA_ADDRESS: u32 = 0o001011000;

/// Magic identifier 'DBME' (0x454D4244 in big-endian ASCII: "EMBD").
pub const MAGIC_IDENTIFIER_DBME: u32 = 0x454D4244;
/// Communication architecture version 1.
pub const COMM_ARCHITECTURE_VERSION: u32 = 1;

/// System types for Symbolics Ivory coprocessor systems.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum SystemType {
    UX400G = 0o1003,      // SGI Iris box with Merlin board
    XL400 = 0o1004,       // Standalone Merlin-I system
    MacIvory1 = 0o1005,   // 2-card NuBus Ivory Mac coprocessor (240ns)
    MacIvory2 = 0o1006,   // 2-card NuBus Ivory Mac coprocessor (140ns)
    UX400S = 0o1007,      // Sun-3/Sun-4 running SunOS with Merlin board (Solstice)
    XL1200 = 0o1011,      // Standalone Merlin-II system
    UX1200S = 0o1012,     // Sun-3/Sun-4 running SunOS with Merlin-II board (Solstice)
    UX1200G = 0o1013,     // SGI box with Merlin-II board
    MacIvory3 = 0o1014,   // 1-card NuBus Ivory Mac coprocessor (65ns)
    NXP1000 = 0o1015,     // Domino board standalone system
    VLM = 0o1016,         // Virtual Lisp Machine
}

/// VMEbus Slave Buffer and Control Architecture Constants for Sun-UX (Solstice UX1200S / UX400S).
/// Maps directly to `genera-original/sun/sun-ux-support/src/life.h` and `test.c`.
pub mod vme {
    // Merlin-II / UX1200S (Solstice)
    pub const MERLIN_II_VME_SLAVE_BUFFER_BASE: u32 = 0xFAC0_0000;
    pub const MERLIN_II_VME_MAILBOX_ADDRESS: u32 = 0xFAD0_0000;
    pub const MERLIN_II_VME_SLAVE_BUFFER_BYTES: usize = 256 * 1024 * 4; // 1 MiB (1,048,576 bytes)
    pub const MERLIN_II_VME_SLAVE_BUFFER_WORDS: usize = 256 * 1024;     // 262,144 words
    pub const MERLIN_II_VME_SLAVE_TRIGGER_BYTES: usize = 64 * 4;         // 256 bytes
    pub const MERLIN_II_VME_SLAVE_TRIGGER_WORDS: usize = 64;             // 64 words
    pub const MERLIN_II_VME_COMM_AREA_BYTES: usize = (64 * 1024 * 4) - MERLIN_II_VME_SLAVE_TRIGGER_BYTES; // 261,888 bytes
    pub const MERLIN_II_VME_COMM_AREA_WORDS: usize = 64 * 1024 - MERLIN_II_VME_SLAVE_TRIGGER_WORDS;       // 65,472 words
    pub const MERLIN_II_VME_COMM_AREA_BASE_OFFSET: usize = MERLIN_II_VME_SLAVE_BUFFER_BYTES - MERLIN_II_VME_COMM_AREA_BYTES - MERLIN_II_VME_SLAVE_TRIGGER_BYTES; // 0xC0000 = 786,432 bytes
    pub const MERLIN_II_VME_COMM_AREA_BASE_WORD_OFFSET: usize = MERLIN_II_VME_COMM_AREA_BASE_OFFSET / 4; // 196,608 words
    pub const MERLIN_II_VME_SLAVE_TRIGGER_OFFSET: usize = MERLIN_II_VME_SLAVE_BUFFER_BYTES - MERLIN_II_VME_SLAVE_TRIGGER_BYTES; // 0xFFF00 = 1,048,320 bytes
    pub const MERLIN_II_VME_MMAP_BYTES: usize = MERLIN_II_VME_COMM_AREA_BYTES + MERLIN_II_VME_SLAVE_TRIGGER_BYTES; // 262,144 bytes

    // Merlin-I / UX400S
    pub const MERLIN_VME_SLAVE_BUFFER_BASE: u32 = 0xFADC_0000;
    pub const MERLIN_VME_MAILBOX_ADDRESS: u32 = 0xFADE_0000;
    pub const MERLIN_VME_SLAVE_BUFFER_BYTES: usize = 32 * 1024 * 4;  // 128 KiB (131,072 bytes)
    pub const MERLIN_VME_SLAVE_BUFFER_WORDS: usize = 32 * 1024;      // 32,768 words
    pub const MERLIN_VME_SLAVE_TRIGGER_BYTES: usize = 64 * 4;        // 256 bytes
    pub const MERLIN_VME_COMM_AREA_BYTES: usize = (16 * 1024 * 4) - MERLIN_VME_SLAVE_TRIGGER_BYTES; // 65,280 bytes
    pub const MERLIN_VME_COMM_AREA_WORDS: usize = 16 * 1024 - 64;    // 16,320 words
    pub const MERLIN_VME_COMM_AREA_BASE_OFFSET: usize = 0x10000;     // 65,536 bytes
    pub const MERLIN_VME_COMM_AREA_BASE_WORD_OFFSET: usize = 0x4000; // 16,384 words

    // Mailbox commands
    pub const MERLIN_VME_MAILBOX_SIZE: usize = 4;
    pub const MERLIN_VME_MAILBOX_RESET: u32 = 1;
    pub const MERLIN_VME_MAILBOX_INIT: u32 = 2;
}

/// VMEbus Contention Buffer structure layout matching Sun-UX `life.h` / `test.c` (lines 938-952).
/// Located at `EmbCommArea.fep_buffer_start` in VME slave buffer memory.
pub mod contention {
    pub const HOST_FLAG: u32 = 0;       // Host test state: -1 = halted, 0 = running
    pub const GUEST_FLAG: u32 = 1;      // Guest test state: -1 = halted, 0 = running/ready, 1 = normal exit, 2 = error
    pub const GUEST_0: u32 = 2;         // Pattern word 0 to be written by guest
    pub const GUEST_1: u32 = 3;
    pub const GUEST_2: u32 = 4;
    pub const GUEST_3: u32 = 5;
    pub const SHARE_0: u32 = 6;         // Shared contention word 0
    pub const SHARE_1: u32 = 7;
    pub const SHARE_2: u32 = 8;
    pub const SHARE_3: u32 = 9;
    pub const HOST_0: u32 = 10;        // Pattern word 0 to be written by host
    pub const HOST_1: u32 = 11;
    pub const HOST_2: u32 = 12;
    pub const HOST_3: u32 = 13;
    pub const SEEN_0: u32 = 14;        // Miscompare diagnostic: unexpected word read in slot 0
    pub const SEEN_1: u32 = 15;
    pub const SEEN_2: u32 = 16;
    pub const SEEN_3: u32 = 17;
    pub const GUEST_PASSES: u32 = 18;  // Total guest contention passes completed
    pub const HOST_VALUES: u32 = 19;   // Count of host values observed in share buffer
    pub const TOTAL_WORDS: usize = 20; // 20 words = 80 bytes
}

/// Helper wrapper representing `struct contention_buffer` at a base address in `SystemBus`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ContentionBuffer {
    pub base: Address,
}

impl ContentionBuffer {
    #[inline]
    pub const fn new(base: Address) -> Self {
        Self { base }
    }

    #[inline]
    pub fn host_flag_addr(&self) -> Address { self.base + contention::HOST_FLAG }
    #[inline]
    pub fn guest_flag_addr(&self) -> Address { self.base + contention::GUEST_FLAG }
    #[inline]
    pub fn guest_word_addr(&self, i: usize) -> Address { self.base + contention::GUEST_0 + (i as u32) }
    #[inline]
    pub fn share_word_addr(&self, i: usize) -> Address { self.base + contention::SHARE_0 + (i as u32) }
    #[inline]
    pub fn host_word_addr(&self, i: usize) -> Address { self.base + contention::HOST_0 + (i as u32) }
    #[inline]
    pub fn seen_word_addr(&self, i: usize) -> Address { self.base + contention::SEEN_0 + (i as u32) }
    #[inline]
    pub fn guest_passes_addr(&self) -> Address { self.base + contention::GUEST_PASSES }
    #[inline]
    pub fn host_values_addr(&self) -> Address { self.base + contention::HOST_VALUES }

    #[inline]
    pub fn write_host_flag(&self, bus: &mut SystemBus, val: i32) {
        bus.write_word(self.host_flag_addr(), Word::new(CdrCode::Next, DataType::Fixnum, val as u32));
    }

    #[inline]
    pub fn read_host_flag(&self, bus: &SystemBus) -> i32 {
        bus.read_word(self.host_flag_addr()).data() as i32
    }

    #[inline]
    pub fn write_guest_flag(&self, bus: &mut SystemBus, val: i32) {
        bus.write_word(self.guest_flag_addr(), Word::new(CdrCode::Next, DataType::Fixnum, val as u32));
    }

    #[inline]
    pub fn read_guest_flag(&self, bus: &SystemBus) -> i32 {
        bus.read_word(self.guest_flag_addr()).data() as i32
    }

    #[inline]
    pub fn write_guest_passes(&self, bus: &mut SystemBus, val: u32) {
        bus.write_word(self.guest_passes_addr(), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }

    #[inline]
    pub fn read_guest_passes(&self, bus: &SystemBus) -> u32 {
        bus.read_word(self.guest_passes_addr()).data()
    }

    #[inline]
    pub fn write_host_values(&self, bus: &mut SystemBus, val: u32) {
        bus.write_word(self.host_values_addr(), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }

    #[inline]
    pub fn read_host_values(&self, bus: &SystemBus) -> u32 {
        bus.read_word(self.host_values_addr()).data()
    }
}

/// Slot offsets (in 32-bit words) from EMB_COMM_AREA_ADDRESS matching `docs/reference/macivory/substrate/embed.h`.
pub mod slot {
    pub const IDENTIFIER: u32 = 0;
    pub const VERSION: u32 = 1;
    pub const SYSTEM_TYPE: u32 = 2;
    pub const NUMBER_OF_SLOTS: u32 = 3;
    pub const COMM_MEMORY_SIZE: u32 = 4;

    pub const LIFE_SUPPORT_VERSION: u32 = 5;
    pub const SUPPORT_LIBRARY_VERSION: u32 = 6;
    pub const GUEST_MAJOR_VERSION: u32 = 7;
    pub const GUEST_MINOR_VERSION: u32 = 8;
    pub const FEP_MAJOR_VERSION: u32 = 9;
    pub const FEP_MINOR_VERSION: u32 = 10;

    pub const GUEST_BUFFER_START: u32 = 11;
    pub const GUEST_BUFFER_SIZE: u32 = 12;
    pub const HOST_BUFFER_START: u32 = 13;
    pub const HOST_BUFFER_SIZE: u32 = 14;
    pub const FEP_BUFFER_START: u32 = 15;
    pub const FEP_BUFFER_SIZE: u32 = 16;

    pub const GUEST_TO_HOST_SIGNALS: u32 = 17;
    pub const LIVE_GUEST_TO_HOST_SIGNALS: u32 = 18;
    pub const HOST_TO_GUEST_SIGNALS: u32 = 19;
    pub const LIVE_HOST_TO_GUEST_SIGNALS: u32 = 20;

    pub const CHANNEL_TABLE: u32 = 21;
    pub const BOOT_DISK_CHANNEL: u32 = 22;
    pub const COLD_LOAD_CHANNEL: u32 = 23;
    pub const COMMAND_CHANNEL: u32 = 24;

    pub const MAIN_MEMORY_MAP: u32 = 25;
    pub const MAIN_MEMORY_MAP_SIZE: u32 = 26;
    pub const BAD_MEMORY_MAP: u32 = 27;
    pub const BAD_MEMORY_MAP_SIZE: u32 = 28;

    pub const CLOCK_SIGNAL: u32 = 29;
    pub const CLOCK_INTERVAL: u32 = 30;
    pub const RUN_LIGHTS: u32 = 31;
    pub const RESET_REQUEST: u32 = 32;
    pub const BOARD_SERIAL_NUMBER: u32 = 33;
    pub const BOARD_MAJOR_VERSION: u32 = 34;
    pub const BOARD_MINOR_VERSION: u32 = 35;
    pub const SPY_COMMAND: u32 = 36;
    pub const SPY_STATUS: u32 = 37;
    pub const STOP_REQUEST: u32 = 38;
    pub const FEP_STATUS: u32 = 39;
    pub const RESTART_APPLICATIONS: u32 = 40;
    pub const SIGNAL_INTERRUPT_VECTOR: u32 = 41;
    #[deprecated(note = "Slot 41 is signal_interrupt_vector in embed.h; ConsoleChannel is accessed via channel_table")]
    pub const CONSOLE_CHANNEL: u32 = 41;
    pub const BASE_REGISTER: u32 = 42;
    pub const HOST_OS_VERSION: u32 = 43;
    pub const SYMBOLICS_KEYBOARD_VERSION: u32 = 44;
    pub const MACIVORY_NVRAM_SETTINGS: u32 = 45;
    pub const PAD0: u32 = 46;
    pub const MACIVORY_SLOT: u32 = 56;
    pub const NUMBER_OF_FAKED_INTERRUPTS_TO_IVORY: u32 = 57;
    pub const GUEST_STATUS: u32 = 58;
    pub const PAD2: u32 = 59;
    pub const RESET_REQUEST_COUNT: u32 = 188;
    pub const DEVICE_PROM_RESET_REQUEST_COUNT: u32 = 195;
}

/// Signal bitmask definitions for `GUEST_TO_HOST_SIGNALS` and `HOST_TO_GUEST_SIGNALS`.
pub mod signal {
    pub const COLD_LOAD_INPUT: u32 = 0x0000_0001;  // Bit 0: Cold-Load keyboard input available
    pub const COLD_LOAD_OUTPUT: u32 = 0x0000_0002; // Bit 1: Cold-Load display output ready
    pub const CONSOLE_INPUT: u32 = 0x0000_0004;   // Bit 2: Console/X11 input events available
    pub const CONSOLE_OUTPUT: u32 = 0x0000_0008;  // Bit 3: Console/X11 draw requests queued
    pub const DISK: u32 = 0x0000_0010;            // Bit 4: Disk command queued / I/O completion
    pub const HOST_FILE: u32 = 0x0000_0020;       // Bit 5: Host filesystem request / reply
    pub const NETWORK: u32 = 0x0000_0040;         // Bit 6: Network packet transmit / receive
    pub const COMMAND: u32 = 0x0000_0080;         // Bit 7: RPC command request / reply

    // Aliases matching PascalCase names in report / requirements:
    #[allow(non_upper_case_globals)]
    pub const ColdLoadInputSignal: u32 = COLD_LOAD_INPUT;
    #[allow(non_upper_case_globals)]
    pub const ColdLoadOutputSignal: u32 = COLD_LOAD_OUTPUT;
    #[allow(non_upper_case_globals)]
    pub const ConsoleInputSignal: u32 = CONSOLE_INPUT;
    #[allow(non_upper_case_globals)]
    pub const ConsoleOutputSignal: u32 = CONSOLE_OUTPUT;
    #[allow(non_upper_case_globals)]
    pub const DiskSignal: u32 = DISK;
    #[allow(non_upper_case_globals)]
    pub const HostFileSignal: u32 = HOST_FILE;
    #[allow(non_upper_case_globals)]
    pub const NetworkSignal: u32 = NETWORK;
    #[allow(non_upper_case_globals)]
    pub const CommandSignal: u32 = COMMAND;
}

pub use signal::{
    ColdLoadInputSignal, ColdLoadOutputSignal, ConsoleInputSignal, ConsoleOutputSignal,
    DiskSignal, HostFileSignal, NetworkSignal, CommandSignal,
};

/// Octal physical address of the FEP Communication Area (0o001010000).
pub const FEP_COMM_AREA_ADDRESS: u32 = 0o001010000;

/// Initialize the FEP Communication Area in shared memory.
pub fn initialize_fep_comm_area(bus: &mut SystemBus, system_type: SystemType) {
    let base = Address(FEP_COMM_AREA_ADDRESS);
    for i in 0..256 {
        bus.write_word(base + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }
    // FEPCommArea slots from FEPComm.h
    bus.write_word(base + 0, Word::new(CdrCode::Next, DataType::Fixnum, 330)); // fepVersionNumber
    bus.write_word(base + 1, Word::new(CdrCode::Next, DataType::Fixnum, system_type as u32));
    bus.write_word(base + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // fepStartup = 1
}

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

impl From<i32> for GuestStatus {
    fn from(val: i32) -> Self {
        match val {
            -2 => GuestStatus::Nonexistent,
            -1 => GuestStatus::Broken,
            0 => GuestStatus::Uninitialized,
            1 => GuestStatus::Initializing,
            2 => GuestStatus::Initialized,
            3 => GuestStatus::Started,
            4 => GuestStatus::Crashed,
            5 => GuestStatus::Running,
            _ => GuestStatus::Uninitialized,
        }
    }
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

/// FEP Status codes from embed.h (values for EmbCommArea.fep.status)
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i8)]
pub enum FEPStatus {
    Halted = -1,
    Running = 0,
    Idle = 1,
}

impl From<i8> for FEPStatus {
    fn from(val: i8) -> Self {
        match val {
            -1 => FEPStatus::Halted,
            0 => FEPStatus::Running,
            1 => FEPStatus::Idle,
            _ => FEPStatus::Halted,
        }
    }
}

/// Helper for encoding/decoding EmbCommArea.fep bitfield (Slot 39).
/// Matches `docs/reference/macivory/substrate/embed.h`:
/// - bits 7:0: status (8 bits)
/// - bit 8: cursor (1 bit)
/// - bit 9: busy (1 bit)
/// - bit 10: error (1 bit)
/// - bit 11: lisp_is_loaded (1 bit)
/// - bits 31:12: padding (20 bits)
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FepCommStatus {
    pub status: FEPStatus,
    pub cursor: bool,
    pub busy: bool,
    pub error: bool,
    pub lisp_is_loaded: bool,
}

impl FepCommStatus {
    pub fn new(status: FEPStatus) -> Self {
        Self {
            status,
            cursor: false,
            busy: false,
            error: false,
            lisp_is_loaded: false,
        }
    }

    pub fn to_u32(self) -> u32 {
        let status_byte = (self.status as i8) as u8 as u32;
        let mut val = status_byte & 0xFF;
        if self.cursor {
            val |= 1 << 8;
        }
        if self.busy {
            val |= 1 << 9;
        }
        if self.error {
            val |= 1 << 10;
        }
        if self.lisp_is_loaded {
            val |= 1 << 11;
        }
        val
    }

    pub fn from_u32(val: u32) -> Self {
        let status_byte = (val & 0xFF) as u8 as i8;
        Self {
            status: FEPStatus::from(status_byte),
            cursor: (val & (1 << 8)) != 0,
            busy: (val & (1 << 9)) != 0,
            error: (val & (1 << 10)) != 0,
            lisp_is_loaded: (val & (1 << 11)) != 0,
        }
    }

    pub fn is_halted(&self) -> bool {
        self.status == FEPStatus::Halted
    }

    pub fn is_running(&self) -> bool {
        self.status == FEPStatus::Running
    }

    pub fn is_idle(&self) -> bool {
        self.status == FEPStatus::Idle
    }

    /// True if FEP is actively running at command prompt and ready for input
    pub fn is_prompt_ready(&self) -> bool {
        self.status == FEPStatus::Running && !self.busy && !self.error
    }
}

/// Bit position and mask definitions for `fepstat` word (Slot 39).
/// Matches `genera-original/sun/sun-ux-support/src/embed.h`.
pub mod fepstat {
    /// LSB-0 bit positions (standard Little-Endian bit indices)
    pub const CURSOR_BIT: u32 = 8;
    pub const BUSY_BIT: u32 = 9;
    pub const ERROR_BIT: u32 = 10;
    pub const LISP_IS_LOADED_BIT: u32 = 11;

    /// Bitmasks in 32-bit fepstat word
    pub const STATUS_MASK: u32 = 0x0000_00FF;
    pub const CURSOR_MASK: u32 = 1 << CURSOR_BIT;        // 0x0000_0100
    pub const BUSY_MASK: u32 = 1 << BUSY_BIT;            // 0x0000_0200
    pub const ERROR_MASK: u32 = 1 << ERROR_BIT;          // 0x0000_0400
    pub const LISP_IS_LOADED_MASK: u32 = 1 << LISP_IS_LOADED_BIT; // 0x0000_0800

    /// Big-Endian bit numbers (MSB = 0) matching Motorola/Sun C struct bitfields:
    /// struct { int pad:20, lisp_is_loaded:1, error:1, busy:1, cursor:1, status:8; }
    pub const MSB_LISP_IS_LOADED_BIT: u32 = 20; // 31 - 11 = 20
    pub const MSB_ERROR_BIT: u32 = 21;          // 31 - 10 = 21
    pub const MSB_BUSY_BIT: u32 = 22;           // 31 - 9 = 22
    pub const MSB_CURSOR_BIT: u32 = 23;         // 31 - 8 = 23
}


/// Null pointer representation in communication area (word offset -1).
pub const NULL_EMB_PTR: u32 = 0xFFFF_FFFF;

/// Convert an absolute memory address to an EmbPtr word offset from EMB_COMM_AREA_ADDRESS.
#[inline]
pub fn to_emb_ptr(addr: Address) -> u32 {
    let base = EMB_COMM_AREA_ADDRESS;
    let u = addr.as_u32();
    if u >= base {
        u - base
    } else {
        NULL_EMB_PTR
    }
}

/// Convert an EmbPtr word offset to an absolute physical Address.
#[inline]
pub fn from_emb_ptr(ptr: u32) -> Address {
    if ptr == NULL_EMB_PTR {
        Address(0)
    } else {
        Address(EMB_COMM_AREA_ADDRESS + ptr)
    }
}

/// Initialize the EmbCommArea in shared memory.
pub fn initialize_comm_area(bus: &mut SystemBus, system_type: SystemType, total_ram_words: u32) {
    let base = Address(EMB_COMM_AREA_ADDRESS);

    // Zero out the 512-word header
    for i in 0..512 {
        bus.write_word(base + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }

    bus.write_word(base + slot::IDENTIFIER, Word::new(CdrCode::Next, DataType::Fixnum, MAGIC_IDENTIFIER_DBME));
    bus.write_word(base + slot::VERSION, Word::new(CdrCode::Next, DataType::Fixnum, COMM_ARCHITECTURE_VERSION));
    bus.write_word(base + slot::SYSTEM_TYPE, Word::new(CdrCode::Next, DataType::Fixnum, system_type as u32));
    bus.write_word(base + slot::NUMBER_OF_SLOTS, Word::new(CdrCode::Next, DataType::Fixnum, 64));
    bus.write_word(base + slot::COMM_MEMORY_SIZE, Word::new(CdrCode::Next, DataType::Fixnum, 0x10000)); // 64K words

    bus.write_word(base + slot::LIFE_SUPPORT_VERSION, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(base + slot::SUPPORT_LIBRARY_VERSION, Word::new(CdrCode::Next, DataType::Fixnum, 1));

    // Channels initially null
    bus.write_word(base + slot::CHANNEL_TABLE, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
    bus.write_word(base + slot::BOOT_DISK_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
    bus.write_word(base + slot::COLD_LOAD_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
    bus.write_word(base + slot::COMMAND_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

    // Memory map: 1 map entry covering total_ram_words
    let map_addr = base + 128;
    bus.write_word(map_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // base = 0
    bus.write_word(map_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, total_ram_words));
    bus.write_word(base + slot::MAIN_MEMORY_MAP, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(map_addr)));
    bus.write_word(base + slot::MAIN_MEMORY_MAP_SIZE, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(base + slot::BAD_MEMORY_MAP_SIZE, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    bus.write_word(base + slot::CLOCK_SIGNAL, Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFFF));
    bus.write_word(base + slot::CLOCK_INTERVAL, Word::new(CdrCode::Next, DataType::Fixnum, 16667)); // 60 Hz (~16.6ms)

    bus.write_word(base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
    bus.write_word(base + slot::BOARD_SERIAL_NUMBER, Word::new(CdrCode::Next, DataType::Fixnum, 42001));
    bus.write_word(base + slot::BOARD_MAJOR_VERSION, Word::new(CdrCode::Next, DataType::Fixnum, 3));
    bus.write_word(base + slot::BOARD_MINOR_VERSION, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    bus.write_word(base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Halted).to_u32()));
    bus.write_word(base + slot::SIGNAL_INTERRUPT_VECTOR, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Host OS version (e.g. System 7.1 / SunOS 4.1.3)
    let os_ver = match system_type {
        SystemType::UX1200S | SystemType::UX400S => 0x0401_0300, // SunOS 4.1.3
        _ => 0x0710_0000, // MacOS 7.1.0
    };
    bus.write_word(base + slot::HOST_OS_VERSION, Word::new(CdrCode::Next, DataType::Fixnum, os_ver));

    // Guest Status initialized to Initializing (running in BootROM or DevicePROM)
    bus.write_word(base + slot::GUEST_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Initializing as u32));

    // Device PROM reset request count initialized to 0
    bus.write_word(base + slot::DEVICE_PROM_RESET_REQUEST_COUNT, Word::new(CdrCode::Next, DataType::Fixnum, 0));
}
