//! System bus and memory interconnect for XL1200 hardware.

use crate::pht::{PageHashTable, PhtError};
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
    /// Optional Page Hash Table address translation engine
    pub pht: Option<PageHashTable>,
    /// Whether writes to the Boot ROM address range are permitted (e.g. MacIvory NuBus RAM)
    pub allow_rom_writes: bool,
}

impl SystemBus {
    /// Create a new Bus initialized with the given Boot ROM image.
    pub fn new(rom: RomImage) -> Self {
        Self {
            rom,
            ram: HashMap::new(),
            pht: None,
            allow_rom_writes: false,
        }
    }

    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        // 1. Check RAM space first (allows RAM overrides and MacIvory writable BootROM)
        if let Some(&word) = self.ram.get(&addr.as_u32()) {
            return word;
        }

        // 2. Check Boot ROM space
        if addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(addr) {
                return word;
            }
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        if addr.is_boot_rom() && !self.allow_rom_writes {
            // Writes to ROM ignored or trigger bus exception on real hardware
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }
        self.ram.insert(addr.as_u32(), word);
    }

    /// Force write a 40-bit word directly to RAM ignoring ROM protection (e.g. for host setup).
    pub fn write_word_ram(&mut self, addr: Address, word: Word) {
        self.ram.insert(addr.as_u32(), word);
    }

    /// Translate a virtual memory address (VMA) to physical address (PMA).
    pub fn translate_vma(&self, vma: Address) -> Result<Address, PhtError> {
        let vma_u32 = vma.as_u32();

        // 1. Zone 31 (VMA=PMA): top 5 bits inverted (11111_2 -> 00000_2)
        if vma_u32 >= 0o3700000000 {
            return Ok(Address(vma_u32 & 0x07FF_FFFF));
        }

        // 2. Direct Boot ROM window (octal 0o777400000 - 0o777577777)
        if vma.is_boot_rom() {
            return Ok(vma);
        }

        // 3. Page Hash Table translation (if enabled)
        if let Some(pht) = &self.pht {
            let vpn = vma_u32 >> 8;
            let offset = vma_u32 & 0xFF;
            let entry = pht.lookup(vpn, |pma| self.read_word(pma))?;
            return Ok(Address((entry.ppn << 8) | offset));
        }

        // 4. Default: unmapped 1:1 identity fallback
        Ok(vma)
    }

    /// Read a 40-bit word using virtual memory address translation.
    pub fn read_virtual_word(&self, vma: Address) -> Result<Word, PhtError> {
        let pma = self.translate_vma(vma)?;
        Ok(self.read_word(pma))
    }

    /// Write a 40-bit word using virtual memory address translation.
    pub fn write_virtual_word(&mut self, vma: Address, word: Word) -> Result<(), PhtError> {
        let pma = self.translate_vma(vma)?;
        self.write_word(pma, word);
        Ok(())
    }
}
