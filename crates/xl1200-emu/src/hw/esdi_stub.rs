//! Merlin ESDI Disk Controller Clean Register Stub.
//!
//! Provides a minimal register stub at physical PMA `0x0088c0e8` (`0o0042140350`)
//! returning idle/ready status (`0x0000_0001`) so that FEP 3.30 boot probing
//! completes without hanging or raising `PESDI-CONTROLLER-ERROR`.

use ivory_core::types::{CdrCode, DataType, Word};

pub const MERLIN_ESDI_CSR_ADDR: u32 = 0x0088_C0E8;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MerlinEsdiStub {
    /// Latched CSR register value from previous writes
    pub csr: u32,
    /// Diagnostic telemetry counter tracking total probe reads
    pub read_count: usize,
    /// Diagnostic telemetry counter tracking total configuration writes
    pub write_count: usize,
}

impl Default for MerlinEsdiStub {
    fn default() -> Self {
        Self {
            csr: 0,
            read_count: 0,
            write_count: 0,
        }
    }
}

impl MerlinEsdiStub {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn reset(&mut self) {
        self.csr = 0;
        self.read_count = 0;
        self.write_count = 0;
    }

    /// Read the ESDI CSR.
    /// Always returns Ready=1, Busy=0, Fault=0 (`0x0000_0001`).
    pub fn read_csr(&mut self) -> u32 {
        self.read_count += 1;
        0x0000_0001
    }

    /// Write to the ESDI CSR.
    /// Stores the written control word for diagnostic inspection.
    pub fn write_csr(&mut self, val: u32) {
        self.write_count += 1;
        self.csr = val;
    }

    /// Read CSR as an Ivory 40-bit tagged Word (DataType::Fixnum).
    pub fn read_word(&mut self) -> Word {
        Word::new(CdrCode::Next, DataType::Fixnum, self.read_csr())
    }

    /// Write CSR from an Ivory 40-bit tagged Word.
    pub fn write_word(&mut self, word: Word) {
        self.write_csr(word.data());
    }
}
