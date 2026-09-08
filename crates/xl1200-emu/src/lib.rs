//! `xl1200-emu`: Hardware-level emulator for Symbolics XL1200 Lisp machines.

pub mod bus;
pub mod cpu;
pub mod debugger;
pub mod fep;
pub mod gui;
pub mod hw;
pub mod interrupt;
pub mod life_support;
pub mod macivory;
pub mod pht;
pub mod registers;
pub mod snapshot;
pub mod subprimitives;
pub mod terminal;
pub mod trace;

pub use hw::{
    modifier_mask, reset_reg_bits, rr0, rr1, slb_packet, symbolics_key,
    symbolics_scan_code, wr0, wr14, wr3, wr4, wr5, ConsoleSlbQueue, DebugSwitchPosition,
    DisplayPolarity, Domino8032Controller, HardwareManager, HawleyMouseTracker,
    MemorySerialBackend, MerlinEsdiStub, MerlinFramebuffer, MerlinIBusCsr,
    Nxp1000SerialConsole, NullSerialBackend, PageDirtyMask, SerialBackend, StdioSerialBackend,
    Wd33c93Controller, Z8530Channel, Z8530Uart, CTRL_AT, CTRL_CARET, CTRL_LBRACKET,
    CTRL_UNDERSCORE, DOMINO_ECO_REG_ADDR, DOMINO_RESET_REG_ADDR, FB_BASE_ADDR, FB_END_ADDR,
    FB_HEIGHT, FB_PAGE_COUNT, FB_STRIDE_BYTES, FB_STRIDE_WORDS, FB_TOTAL_BYTES,
    FB_TOTAL_WORDS, FB_WIDTH, SLB_PORT_ADDR, Z8530_CHA_CTL_ADDR, Z8530_CHA_DAT_ADDR,
    Z8530_CHB_CTL_ADDR, Z8530_CHB_DAT_ADDR, Z8530_DEFAULT_BAUD, Z8530_DEFAULT_CLOCK_HZ,
    Z8530_DEFAULT_CLOCK_MODE, Z8530_DEFAULT_TIME_CONSTANT, Z8530_UART_BASE, Z8530_UART_END,
};

pub use bus::SystemBus;
pub use cpu::IvoryCpu;
pub use debugger::{Debugger, StopReason};
pub use fep::{FepCommArea, FepController};
pub use interrupt::InterruptHandle;
pub use life_support::xephyr::XephyrServer;
pub use life_support::{HostPersonality, LifeSupportManager};
pub use macivory::{ColdLoadOpcode, GuestStatus, MacIvoryLifeSupport, ResetRequest};
pub use pht::{pht_hashbox, pht_next, PageHashTable, PhtEntry, PhtError};
pub use registers::{reg, InternalRegisters};
pub use snapshot::EmulatorSnapshot;
pub use terminal::{NonBlockingStdinReader, RawTerminalGuard, StdinEvent};
pub use trace::ExecutionTracer;
