//! System bus and memory interconnect for XL1200 hardware.

use crate::hw::HardwareManager;
use crate::pht::{PageHashTable, PhtError};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use std::collections::HashMap;

/// Zone 31 VMA base address (VMA = PMA): bits <31:27> = 31 (0o37).
pub const ZONE31_VMA_BASE: u32 = Address::ZONE31_VMA_BASE;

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
    /// Optional motherboard hardware manager (for XL1200 standalone hardware peripherals)
    pub hw: Option<HardwareManager>,
}

impl SystemBus {
    /// Create a new Bus initialized with the given Boot ROM image.
    pub fn new(rom: RomImage) -> Self {
        Self {
            rom,
            ram: HashMap::new(),
            pht: None,
            allow_rom_writes: false,
            hw: None,
        }
    }

    /// Create a SystemBus with hardware manager attached.
    pub fn with_hardware(rom: RomImage, hw: HardwareManager) -> Self {
        Self {
            rom,
            ram: HashMap::new(),
            pht: None,
            allow_rom_writes: false,
            hw: Some(hw),
        }
    }

    /// Attach a hardware manager to an existing bus.
    pub fn attach_hardware(&mut self, hw: HardwareManager) {
        self.hw = Some(hw);
    }

    /// Attach a virtual disk to the motherboard SCSI controller if hardware is present.
    pub fn attach_disk<D: crate::hw::ScsiBlockDevice + 'static>(&self, disk: D) {
        if let Some(hw) = &self.hw {
            hw.attach_disk(disk);
        }
    }

    /// Arm the SCSI DMA controller if hardware is present.
    pub fn arm_scsi_dma(&self, dest_addr: u32, byte_count: u32) {
        if let Some(hw) = &self.hw {
            hw.arm_dma(dest_addr, byte_count);
        }
    }

    /// Access the hardware manager if attached.
    pub fn hardware(&self) -> Option<&HardwareManager> {
        self.hw.as_ref()
    }

    /// Access mutable hardware manager if attached.
    pub fn hardware_mut(&mut self) -> Option<&mut HardwareManager> {
        self.hw.as_mut()
    }

    /// Normalize an address to 27-bit Physical Memory Address (PMA).
    #[inline(always)]
    pub fn normalize_pma(&self, addr: Address) -> u32 {
        let raw = addr.as_u32();
        if raw >= Address::ZONE31_VMA_BASE {
            raw & 0x07FF_FFFF
        } else if (raw & 0xFFFF_0000) == 0x8400_0000 {
            0x0088_0000 | (raw & 0xFFFF)
        } else if (raw & 0xFF00_0000) == 0x0400_0000 && ((raw & 0x00FF_0000) == 0x00FB_0000 || (raw & 0x00FF_0000) == 0x00F8_0000) {
            0x0088_0000 | (raw & 0xFFFF)
        } else {
            raw
        }
    }

    /// Fetch an instruction word from the bus at the specified PC address.
    /// Returns Err if the address points to non-existent or unmapped memory.
    pub fn fetch_instruction_word(&self, addr: Address) -> Result<Word, String> {
        let pma = self.normalize_pma(addr);

        // 1. Hardware register space is data I/O, not executable memory
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                return Err(format!(
                    "Bus fault: instruction fetch attempted from hardware register space at PMA {:#010x}",
                    pma
                ));
            }
        }

        // 2. If allow_rom_writes is true (MacIvory coprocessor / RAM overlay), check RAM first
        if self.allow_rom_writes {
            if let Some(&word) = self.ram.get(&pma) {
                return Ok(word);
            }
        }

        // 3. Check Boot ROM space
        let pma_addr = Address(pma);
        if pma_addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(pma_addr) {
                if word.tag() != DataType::Null {
                    return Ok(word);
                }
            }
            // If ROM word is Null (e.g. RomImage::empty()), check RAM fallback
            if let Some(&word) = self.ram.get(&pma) {
                return Ok(word);
            }
            return Err(format!(
                "Bus fault: instruction fetch from unmapped ROM address 0o{:010o} (ROM contains {} words)",
                addr.as_u32(),
                self.rom.word_count()
            ));
        }

        // 4. Check RAM space (strictly keyed by normalized PMA)
        if let Some(&word) = self.ram.get(&pma) {
            return Ok(word);
        }

        // 5. Non-existent memory (NXM)
        Err(format!(
            "Bus fault: instruction fetch from unmapped physical address 0o{:010o} ({:#010x})",
            addr.as_u32(),
            addr.as_u32()
        ))
    }

    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if let Some(word) = hw.read_word(pma) {
                return word;
            }
        }

        // 2. Check RAM if allow_rom_writes is true (e.g. MacIvory coprocessor / kernel RAM overlay)
        if self.allow_rom_writes {
            if let Some(&word) = self.ram.get(&pma) {
                return word;
            }
        }

        // 3. Check Boot ROM space (PMA 0o777400000..=0o777577777).
        //    Evaluated before RAM when allow_rom_writes is false, so authentic Boot ROM firmware
        //    is protected from being shadowed by unmapped or stray RAM writes.
        let pma_addr = Address(pma);
        if pma_addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(pma_addr) {
                if word.tag() != DataType::Null {
                    return word;
                }
            }
        }

        // 4. Check RAM space (strictly keyed by normalized 27-bit PMA)
        if let Some(&word) = self.ram.get(&pma) {
            return word;
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                hw.write_word(pma, word, &mut self.ram);
                return;
            }
        }

        // 2. Check Boot ROM protection
        let pma_addr = Address(pma);
        if pma_addr.is_boot_rom() && !self.allow_rom_writes {
            // Writes to ROM ignored or trigger bus exception on real hardware
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }

        // 3. Unified RAM storage: keyed strictly by normalized PMA
        self.ram.insert(pma, word);
    }

    /// Force write a 40-bit word directly to RAM ignoring ROM protection (e.g. for host setup).
    pub fn write_word_ram(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);
        self.ram.insert(pma, word);
    }

    /// Translate a virtual memory address (VMA) to physical address (PMA).
    pub fn translate_vma(&self, vma: Address) -> Result<Address, PhtError> {
        let vma_u32 = vma.as_u32();

        // 1. Zone 31 (VMA=PMA): top 5 bits inverted (11111_2 -> 00000_2)
        if vma_u32 >= Address::ZONE31_VMA_BASE {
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

impl std::panic::RefUnwindSafe for SystemBus {}
impl std::panic::UnwindSafe for SystemBus {}
