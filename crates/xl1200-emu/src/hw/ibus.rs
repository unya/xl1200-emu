//! Merlin Motherboard I-Bus Control & Status Register (CSR).
//!
//! Controls and reports motherboard clock frequency (100MHz vs 80MHz),
//! memory parity checking enable, and bus error flags at PMA `0x00880036` (`0o0042000066`).

use ivory_core::types::{CdrCode, DataType, Word};

pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x0088_0036;

pub mod ibus_bits {
    pub const PARITY_ENABLE: u32 = 1 << 0;  // Bit 0: Parity check enable
    pub const CLOCK_100MHZ: u32 = 1 << 1;   // Bit 1: 1 = 100MHz clock, 0 = 80MHz
    pub const BUS_ERROR: u32 = 1 << 2;      // Bit 2: Bus timeout or parity fault
    pub const REFRESH_ENABLE: u32 = 1 << 3; // Bit 3: DRAM refresh active
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MerlinIBusCsr {
    pub csr: u32,
    pub read_count: usize,
    pub write_count: usize,
}

impl Default for MerlinIBusCsr {
    fn default() -> Self {
        Self {
            csr: ibus_bits::PARITY_ENABLE | ibus_bits::CLOCK_100MHZ, // 0x0000_0003
            read_count: 0,
            write_count: 0,
        }
    }
}

impl MerlinIBusCsr {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn reset(&mut self) {
        *self = Self::default();
    }

    pub fn read_csr(&mut self) -> u32 {
        self.read_count += 1;
        self.csr
    }

    pub fn write_csr(&mut self, val: u32) {
        self.write_count += 1;
        self.csr = val;
    }

    pub fn is_100mhz(&self) -> bool {
        (self.csr & ibus_bits::CLOCK_100MHZ) != 0
    }

    pub fn is_parity_enabled(&self) -> bool {
        (self.csr & ibus_bits::PARITY_ENABLE) != 0
    }

    pub fn read_word(&mut self) -> Word {
        Word::new(CdrCode::Next, DataType::Fixnum, self.read_csr())
    }

    pub fn write_word(&mut self, word: Word) {
        self.write_csr(word.data());
    }
}
