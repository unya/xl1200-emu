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
pub mod trace;

pub use hw::{HardwareManager, MerlinEsdiStub, MerlinIBusCsr, Wd33c93Controller};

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
pub use trace::ExecutionTracer;
