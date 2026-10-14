//! System bus and memory interconnect for XL1200 hardware.

use crate::hw::HardwareManager;
use crate::pht::{PageHashTable, PhtEntry, PhtError};
use ivory_core::address::Address;
use ivory_core::types::{DataType, Word};
use ivory_rom::RomImage;
use std::collections::HashMap;

/// Zone 31 VMA base address (VMA = PMA): bits <31:27> = 31 (0o37).
pub const ZONE31_VMA_BASE: u32 = Address::ZONE31_VMA_BASE;

/// Standard 8 MegaWord main RAM capacity for authentic physical hardware (XL1200 / MacIvory Model 3).
/// Contiguous from 0x0000_0000 to 0x007F_FFFF (octal 0o000000000..=0o0037777777).
/// Sits strictly below the video framebuffer and motherboard I/O registers at 0x0088_0000.
pub const RAM_8MW_WORDS: usize = Address::RAM_8MW_WORDS;
/// Highest address in standard 8 MegaWord main RAM.
pub const RAM_8MW_MAX_ADDR: u32 = Address::RAM_8MW_MAX_ADDR;
/// Number of 256-word pages in 8 MegaWords of main RAM (32,768 pages).
pub const RAM_8MW_PAGES: usize = Address::RAM_8MW_PAGES;
/// Number of 64 KW quanta in 8 MegaWords of main RAM (128 quanta).
pub const RAM_8MW_QUANTA: usize = Address::RAM_8MW_QUANTA;

/// Physical RAM sizing configuration for the Ivory emulator.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MemoryConfig {
    /// Authentic physical hardware configuration (XL1200 / MacIvory Model 3):
    /// 8 MegaWords of main RAM (8,388,608 words = 40 MiB raw, 64 MiB host).
    /// Contiguous from 0x0000_0000 to 0x007F_FFFF, bounded by the framebuffer at 0x0088_0000.
    Ram8Mw,
    /// Power-of-two expanded configuration: 64 MegaWords (512 MiB host).
    Ram64Mw,
    /// Maximum contiguous VMA=PMA window: 127 MegaWords (1,016 MiB host).
    Ram127Mw,
    /// Full 28-bit physical bus capacity: 256 MegaWords (2 GiB host).
    Ram256Mw,
}

impl MemoryConfig {
    /// Capacity of main RAM in 40-bit words.
    #[inline]
    pub const fn ram_words(self) -> usize {
        match self {
            Self::Ram8Mw => RAM_8MW_WORDS,
            Self::Ram64Mw => 64 * 1024 * 1024,
            Self::Ram127Mw => 127 * 1024 * 1024,
            Self::Ram256Mw => 256 * 1024 * 1024,
        }
    }

    /// Highest address in main RAM.
    #[inline]
    pub const fn max_ram_pma(self) -> u32 {
        (self.ram_words() - 1) as u32
    }

    /// Number of 64 KW quanta in main RAM.
    #[inline]
    pub const fn quanta_count(self) -> u32 {
        (self.ram_words() / 65536) as u32
    }

    /// Number of 256-word pages in main RAM.
    #[inline]
    pub const fn page_count(self) -> u32 {
        (self.ram_words() / 256) as u32
    }
}

impl Default for MemoryConfig {
    fn default() -> Self {
        Self::Ram8Mw
    }
}

/// Authentic Ivory physical memory capacity: 8 MegaWords (8,388,608 words = 64 MiB).
pub const PHYSICAL_MEMORY_WORDS: usize = 8 * 1024 * 1024;
/// Physical memory size in bytes on host: 64 MiB.
pub const PHYSICAL_MEMORY_BYTES: usize = PHYSICAL_MEMORY_WORDS * 8;
/// 28-bit mask for 256MW address space.
pub const PHYSICAL_MEMORY_MASK: u32 = 0x0FFF_FFFF;

/// Chunk size in 40-bit words: 64 KWords (1 Quantum = 512 KiB).
pub const CHUNK_WORDS: usize = 65536;
pub const CHUNK_OFFSET_MASK: usize = CHUNK_WORDS - 1;
pub const CHUNK_SHIFT: usize = 16;
/// Maximum number of chunks in 8 MegaWords of RAM (128 chunks = 64 MiB).
pub const MAX_8MW_CHUNKS: usize = PHYSICAL_MEMORY_WORDS / CHUNK_WORDS;
/// Total directory size covering 28-bit physical bus space (4,096 entries = 32 KiB).
pub const NUM_CHUNKS: usize = 4096;

/// Abstract memory write interface for DMA controllers and block memory operations.
pub trait MemoryWriter {
    fn write_word(&mut self, pma: u32, word: Word);
}

/// Sparse, on-demand physical memory limited to 8 MegaWords (64 MiB host memory).
///
/// Allocates an initial 32 KiB directory of 4,096 chunk pointers covering the 28-bit physical bus.
/// Individual 64 KW (512 KiB) chunks are allocated on demand upon the first non-NULL write.
/// Total allocated chunks cannot exceed 128 chunks (8 MegaWords = 64 MiB), preventing host OOM.
pub struct PhysicalMemory {
    chunks: Box<[Option<Box<[Word]>>]>,
    populated_count: usize,
    allocated_chunks_count: usize,
}

impl PhysicalMemory {
    /// Allocate a new sparse physical memory array with a 32 KiB chunk directory.
    pub fn new() -> Self {
        Self {
            chunks: vec![None; NUM_CHUNKS].into_boxed_slice(),
            populated_count: 0,
            allocated_chunks_count: 0,
        }
    }

    /// Read a 40-bit word at the specified physical memory address (PMA).
    #[inline(always)]
    pub fn read_word(&self, pma: u32) -> Word {
        let chunk_idx = ((pma & PHYSICAL_MEMORY_MASK) >> CHUNK_SHIFT) as usize;
        let offset = (pma as usize) & CHUNK_OFFSET_MASK;
        if let Some(chunk) = self.chunks.get(chunk_idx).and_then(|c| c.as_ref()) {
            chunk[offset]
        } else {
            Word::NULL
        }
    }

    /// Write a 40-bit word at the specified physical memory address (PMA).
    #[inline(always)]
    pub fn write_word(&mut self, pma: u32, word: Word) {
        let chunk_idx = ((pma & PHYSICAL_MEMORY_MASK) >> CHUNK_SHIFT) as usize;
        let offset = (pma as usize) & CHUNK_OFFSET_MASK;

        if word == Word::NULL {
            if let Some(Some(chunk)) = self.chunks.get_mut(chunk_idx) {
                let old = chunk[offset];
                if old != Word::NULL {
                    chunk[offset] = Word::NULL;
                    self.populated_count = self.populated_count.saturating_sub(1);
                }
            }
            return;
        }

        if chunk_idx >= self.chunks.len() {
            panic!("PMA {:#010x} exceeds physical bus address space", pma);
        }

        if self.chunks[chunk_idx].is_none() {
            if self.allocated_chunks_count >= MAX_8MW_CHUNKS {
                panic!(
                    "Physical memory limit exceeded: 8 MegaWords ({} chunks = 64 MiB) allocated. Cannot allocate chunk {}",
                    MAX_8MW_CHUNKS, chunk_idx
                );
            }
            self.chunks[chunk_idx] = Some(vec![Word::NULL; CHUNK_WORDS].into_boxed_slice());
            self.allocated_chunks_count += 1;
        }

        let chunk = self.chunks[chunk_idx].as_mut().unwrap();
        let old = chunk[offset];
        if old == Word::NULL {
            self.populated_count += 1;
        }
        chunk[offset] = word;
    }

    /// Get a reference to the word at PMA if it is populated (non-NULL).
    #[inline(always)]
    pub fn get(&self, pma: &u32) -> Option<&Word> {
        let chunk_idx = ((*pma & PHYSICAL_MEMORY_MASK) >> CHUNK_SHIFT) as usize;
        let offset = (*pma as usize) & CHUNK_OFFSET_MASK;
        if let Some(chunk) = self.chunks.get(chunk_idx).and_then(|c| c.as_ref()) {
            let word = &chunk[offset];
            if *word != Word::NULL {
                Some(word)
            } else {
                None
            }
        } else {
            None
        }
    }

    /// Check if a word at PMA is populated (non-NULL).
    #[inline(always)]
    pub fn contains_key(&self, pma: &u32) -> bool {
        let chunk_idx = ((*pma & PHYSICAL_MEMORY_MASK) >> CHUNK_SHIFT) as usize;
        let offset = (*pma as usize) & CHUNK_OFFSET_MASK;
        if let Some(chunk) = self.chunks.get(chunk_idx).and_then(|c| c.as_ref()) {
            chunk[offset] != Word::NULL
        } else {
            false
        }
    }

    /// Number of populated (non-NULL) words in memory.
    #[inline(always)]
    pub fn len(&self) -> usize {
        self.populated_count
    }

    /// Whether memory contains no populated words.
    #[inline(always)]
    pub fn is_empty(&self) -> bool {
        self.populated_count == 0
    }

    /// Iterate over populated (non-NULL) words.
    pub fn values(&self) -> impl Iterator<Item = &Word> {
        self.chunks
            .iter()
            .filter_map(|c| c.as_ref())
            .flat_map(|c| c.iter())
            .filter(|&&w| w != Word::NULL)
    }

    /// Insert a word at PMA, returning the previous word if it was non-NULL.
    pub fn insert(&mut self, pma: u32, word: Word) -> Option<Word> {
        let old = self.read_word(pma);
        self.write_word(pma, word);
        if old != Word::NULL {
            Some(old)
        } else {
            None
        }
    }

    /// Convert populated entries into a sparse HashMap (for compact snapshots and diagnostics).
    pub fn to_sparse_map(&self) -> HashMap<u32, Word> {
        let mut map = HashMap::with_capacity(self.populated_count);
        for (chunk_idx, chunk_opt) in self.chunks.iter().enumerate() {
            if let Some(chunk) = chunk_opt {
                let base_pma = (chunk_idx << CHUNK_SHIFT) as u32;
                for (offset, &word) in chunk.iter().enumerate() {
                    if word != Word::NULL {
                        map.insert(base_pma + offset as u32, word);
                    }
                }
            }
        }
        map
    }

    /// Populate memory from a sparse map (for restoring snapshots or test initialization).
    pub fn load_sparse_map(&mut self, map: &HashMap<u32, Word>) {
        for (&pma, &word) in map {
            self.write_word(pma, word);
        }
    }

    /// Clear all physical memory back to unallocated state.
    pub fn clear(&mut self) {
        for chunk in self.chunks.iter_mut() {
            *chunk = None;
        }
        self.populated_count = 0;
        self.allocated_chunks_count = 0;
    }

    /// Capacity of memory address space in 40-bit words.
    #[inline(always)]
    pub fn capacity_words(&self) -> usize {
        PHYSICAL_MEMORY_WORDS
    }

    /// Number of 64 KW chunks currently allocated in host memory.
    #[inline(always)]
    pub fn allocated_chunks(&self) -> usize {
        self.allocated_chunks_count
    }

    /// Actual host heap bytes allocated for directory and active chunks.
    #[inline(always)]
    pub fn allocated_bytes(&self) -> usize {
        (self.chunks.len() * std::mem::size_of::<Option<Box<[Word]>>>())
            + (self.allocated_chunks_count * CHUNK_WORDS * std::mem::size_of::<Word>())
    }
}

impl Default for PhysicalMemory {
    fn default() -> Self {
        Self::new()
    }
}

impl MemoryWriter for PhysicalMemory {
    #[inline(always)]
    fn write_word(&mut self, pma: u32, word: Word) {
        PhysicalMemory::write_word(self, pma, word);
    }
}

impl MemoryWriter for HashMap<u32, Word> {
    #[inline(always)]
    fn write_word(&mut self, pma: u32, word: Word) {
        self.insert(pma, word);
    }
}

/// XL1200 system bus routing memory reads and writes across Boot ROM, RAM, and I/O.
pub struct SystemBus {
    /// Boot ROM mapped at octal 777400000 - 777577777
    pub rom: RomImage,
    /// Main RAM storage (256MW linear physical memory array)
    pub memory: PhysicalMemory,
    /// Optional Page Hash Table address translation engine
    pub pht: Option<PageHashTable>,
    /// Whether writes to the Boot ROM address range are permitted (e.g. MacIvory NuBus RAM)
    pub allow_rom_writes: bool,
    /// Optional motherboard hardware manager (for XL1200 standalone hardware peripherals)
    pub hw: Option<HardwareManager>,
    /// Active physical memory configuration (defaults to authentic 8MW)
    pub memory_config: MemoryConfig,
}

impl SystemBus {
    /// Create a new Bus initialized with the given Boot ROM image.
    pub fn new(rom: RomImage) -> Self {
        Self {
            rom,
            memory: PhysicalMemory::new(),
            pht: None,
            allow_rom_writes: false,
            hw: None,
            memory_config: MemoryConfig::default(),
        }
    }

    /// Create a SystemBus with hardware manager attached.
    pub fn with_hardware(rom: RomImage, hw: HardwareManager) -> Self {
        Self {
            rom,
            memory: PhysicalMemory::new(),
            pht: None,
            allow_rom_writes: false,
            hw: Some(hw),
            memory_config: MemoryConfig::default(),
        }
    }

    /// Active memory configuration.
    #[inline]
    pub fn memory_config(&self) -> MemoryConfig {
        self.memory_config
    }

    /// Update the memory configuration.
    #[inline]
    pub fn set_memory_config(&mut self, config: MemoryConfig) {
        self.memory_config = config;
    }

    /// Check if a physical address falls within the active main RAM space.
    #[inline]
    pub fn is_main_ram(&self, pma: u32) -> bool {
        pma <= self.memory_config.max_ram_pma()
    }

    /// Capacity of active main RAM in 40-bit words.
    #[inline]
    pub fn ram_capacity_words(&self) -> usize {
        self.memory_config.ram_words()
    }

    /// Number of 64 KW quanta in active main RAM.
    #[inline]
    pub fn ram_quanta_count(&self) -> u32 {
        self.memory_config.quanta_count()
    }

    /// Number of 256-word pages in active main RAM.
    #[inline]
    pub fn ram_page_count(&self) -> u32 {
        self.memory_config.page_count()
    }

    /// Generate main memory map entries (quantum, n_quanta) for Genera's storage system.
    pub fn main_memory_map_entries(&self) -> Vec<(u32, u32)> {
        vec![(0, self.ram_quanta_count())]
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
        let pma_addr = if self.pht.is_some() && addr.as_u32() < Address::ZONE31_VMA_BASE && !addr.is_boot_rom() {
            match self.translate_vma(addr) {
                Ok(p) => p,
                Err(e) => {
                    return Err(format!(
                        "Bus fault: instruction fetch page fault at VMA {:#010x}: {:?}",
                        addr.as_u32(),
                        e
                    ))
                }
            }
        } else {
            addr
        };
        let pma = self.normalize_pma(pma_addr);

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
            let word = self.memory.read_word(pma);
            if word != Word::NULL {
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
            let word = self.memory.read_word(pma);
            if word != Word::NULL {
                return Ok(word);
            }
            return Err(format!(
                "Bus fault: instruction fetch from unmapped ROM address 0o{:010o} (ROM contains {} words)",
                addr.as_u32(),
                self.rom.word_count()
            ));
        }

        // 4. Check RAM space (strictly keyed by normalized PMA)
        let word = self.memory.read_word(pma);
        if word != Word::NULL {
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
            let word = self.memory.read_word(pma);
            if word != Word::NULL {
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
        self.memory.read_word(pma)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                hw.write_word(pma, word, &mut self.memory);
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
        self.memory.write_word(pma, word);
    }

    /// Force write a 40-bit word directly to RAM ignoring ROM protection (e.g. for host setup).
    pub fn write_word_ram(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);
        self.memory.write_word(pma, word);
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

    /// Insert an entry into the active Page Hash Table (PHT).
    pub fn insert_pht_entry(&mut self, entry: PhtEntry) -> Result<(), PhtError> {
        let pht = self.pht.clone().ok_or(PhtError::PageNotResident)?;
        pht.insert(entry, |addr, write_val| {
            if let Some(word) = write_val {
                self.write_word(addr, word);
                Word::NULL
            } else {
                self.read_word(addr)
            }
        })
    }

    /// Synchronize the active Page Hash Table from CPU internal registers (%REGISTER-PHT-BASE, %REGISTER-PHT-MASK).
    pub fn sync_pht_from_registers(&mut self, regs: &crate::registers::InternalRegisters) {
        let base = Address(regs.pht_base.data() & 0x07FF_FFFF);
        let mask = regs.pht_mask.data() & 0x0FFF_FFF8;
        let num_buckets = (((mask >> 3) + 1) as usize).next_power_of_two().max(1);
        self.pht = Some(PageHashTable::new(base, num_buckets));
    }
}

impl std::panic::RefUnwindSafe for SystemBus {}
impl std::panic::UnwindSafe for SystemBus {}
