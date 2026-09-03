//! Ivory CPU registers and processor state.

use crate::address::Address;
use crate::types::{CdrCode, DataType, Word};
use serde::{Deserialize, Serialize};

/// Halfword execution phase (Even or Odd instruction in a packed word).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
pub enum Phase {
    #[default]
    Even,
    Odd,
}

impl Phase {
    #[inline]
    pub fn toggle(self) -> Self {
        match self {
            Phase::Even => Phase::Odd,
            Phase::Odd => Phase::Even,
        }
    }

    #[inline]
    pub fn is_even(self) -> bool {
        matches!(self, Phase::Even)
    }

    #[inline]
    pub fn is_odd(self) -> bool {
        matches!(self, Phase::Odd)
    }
}

/// Program counter (PC) combining word address and halfword phase.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub struct Pc {
    pub address: Address,
    pub phase: Phase,
}

impl Pc {
    /// Reset vector default: word 0o777400100, phase Even.
    pub const RESET: Pc = Pc {
        address: Address::RESET_PC,
        phase: Phase::Even,
    };

    #[inline]
    pub const fn new(address: Address, phase: Phase) -> Self {
        Self { address, phase }
    }

    /// Advance PC to next halfword.
    #[inline]
    pub fn advance(&mut self) {
        match self.phase {
            Phase::Even => self.phase = Phase::Odd,
            Phase::Odd => {
                self.phase = Phase::Even;
                self.address = self.address + 1;
            }
        }
    }
}

impl Default for Pc {
    fn default() -> Self {
        Self::RESET
    }
}

impl std::fmt::Display for Pc {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let suffix = match self.phase {
            Phase::Even => "even",
            Phase::Odd => "odd",
        };
        write!(f, "{}:{}", self.address, suffix)
    }
}

/// Core Ivory processor execution registers.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct CpuState {
    /// Program Counter
    pub pc: Pc,
    /// Stack Pointer (SP)
    pub sp: Address,
    /// Frame Pointer (FP)
    pub fp: Address,
    /// Local Pointer (LP)
    pub lp: Address,
    /// Continuation register (return PC)
    pub continuation: Word,
    /// Control register
    pub control: u32,
    /// Top-of-stack cache register
    pub tos: Word,
    /// Whether CPU is halted
    pub halted: bool,
    /// Cycle count
    pub cycle_count: u64,
}

impl Default for CpuState {
    fn default() -> Self {
        Self::new()
    }
}

impl CpuState {
    pub fn new() -> Self {
        Self {
            pc: Pc::RESET,
            sp: Address(0),
            fp: Address(0),
            lp: Address(0),
            continuation: Word::new(CdrCode::Next, DataType::Null, 0),
            control: 0,
            tos: Word::new(CdrCode::Next, DataType::Null, 0),
            halted: false,
            cycle_count: 0,
        }
    }

    /// Reset CPU registers to initial boot state.
    pub fn reset(&mut self) {
        self.pc = Pc::RESET;
        self.sp = Address(0);
        self.fp = Address(0);
        self.lp = Address(0);
        self.continuation = Word::new(CdrCode::Next, DataType::Null, 0);
        self.control = 0;
        self.tos = Word::new(CdrCode::Next, DataType::Null, 0);
        self.halted = false;
        self.cycle_count = 0;
    }
}
