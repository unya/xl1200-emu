//! System bus and memory interconnect for XL1200 hardware.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use std::collections::HashMap;

/// XL1200 system bus routing memory reads and writes across Boot ROM, RAM, and I/O.
pub struct SystemBus {
    /// Boot ROM mapped at octal 777400000 - 777577777
    pub rom: RomImage,
    /// Main RAM storage (sparse map of 40-bit words)
    pub ram: HashMap<u32, Word>,
}

impl SystemBus {
    pub fn new(rom: RomImage) -> Self {
        Self {
            rom,
            ram: HashMap::new(),
        }
    }

    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        // 1. Check Boot ROM space
        if addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(addr) {
                return word;
            }
        }

        // 2. Check RAM space
        if let Some(&word) = self.ram.get(&addr.as_u32()) {
            return word;
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        if addr.is_boot_rom() {
            // Writes to ROM ignored or trigger bus exception on real hardware
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }
        self.ram.insert(addr.as_u32(), word);
    }
}
