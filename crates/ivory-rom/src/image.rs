//! Ivory Boot ROM image representation and memory mapping.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::fs;
use std::path::Path;
use thiserror::Error;

#[derive(Error, Debug)]
pub enum RomError {
    #[error("ROM file I/O error: {0}")]
    Io(#[from] std::io::Error),
    #[error("S-Record parse error: {0}")]
    SRecord(#[from] crate::srec::SRecordError),
    #[error("Invalid ROM size: expected {expected} bytes, got {actual}")]
    InvalidSize { expected: usize, actual: usize },
    #[error("Address out of ROM bounds: {0}")]
    OutOfBounds(Address),
}

/// Symbolics Ivory Boot ROM image (octal 777400000 - 777577777).
///
/// On hardware XL1200 / Ivory systems, the boot ROM consists of two 64KB EPROMs
/// (115988 and 115989), totaling 128KB (65,536 words).
pub struct RomImage {
    /// Raw byte buffer (128 KiB = 131,072 bytes)
    bytes: Vec<u8>,
    /// Decoded 40-bit Ivory words (65,536 words)
    words: Vec<Word>,
}

impl RomImage {
    /// Total bytes in full boot ROM dump (128 KiB).
    pub const ROM_BYTE_SIZE: usize = 131072;
    /// Total 40-bit words in boot ROM space (65,536 words = 0o200000).
    pub const ROM_WORD_COUNT: usize = Address::BOOT_ROM_WORDS;

    /// Create an empty ROM image filled with zeroes.
    pub fn empty() -> Self {
        Self {
            bytes: vec![0; Self::ROM_BYTE_SIZE],
            words: vec![Word::default(); Self::ROM_WORD_COUNT],
        }
    }

    /// Load boot ROM from a combined 128 KiB binary dump file (e.g. `rom.dump`).
    pub fn from_dump_file<P: AsRef<Path>>(path: P) -> Result<Self, RomError> {
        let bytes = fs::read(path)?;
        Self::from_bytes(bytes)
    }

    /// Load boot ROM from two 64 KiB PROM binaries (115988 and 115989).
    pub fn from_pair_files<P: AsRef<Path>>(path_88: P, path_89: P) -> Result<Self, RomError> {
        let mut b88 = fs::read(path_88)?;
        let b89 = fs::read(path_89)?;
        if b88.len() != 65536 || b89.len() != 65536 {
            return Err(RomError::InvalidSize {
                expected: 65536,
                actual: b88.len(),
            });
        }
        b88.extend_from_slice(&b89);
        Self::from_bytes(b88)
    }

    /// Load boot ROM from raw byte vector.
    pub fn from_bytes(bytes: Vec<u8>) -> Result<Self, RomError> {
        let mut rom = Self::empty();
        let copy_len = bytes.len().min(Self::ROM_BYTE_SIZE);
        rom.bytes[..copy_len].copy_from_slice(&bytes[..copy_len]);

        // Total 40-bit words stored across 128 KiB: 131072 / 5 = 26214 words
        let word_count = copy_len / 5;
        rom.words = Vec::with_capacity(word_count);

        for i in 0..word_count {
            let offset = i * 5;
            let b0 = rom.bytes[offset] as u32;
            let b1 = rom.bytes[offset + 1] as u32;
            let tag_byte = rom.bytes[offset + 2];
            let b3 = rom.bytes[offset + 3] as u32;
            let b4 = rom.bytes[offset + 4] as u32;

            let data = (b0 << 24) | (b1 << 16) | (b3 << 8) | b4;
            let cdr = CdrCode::from_bits((tag_byte >> 6) & 0x3);
            let tag = DataType::from_bits(tag_byte & 0x3F);

            rom.words.push(Word::new(cdr, tag, data));
        }

        Ok(rom)
    }

    /// Get reference to raw ROM bytes.
    pub fn bytes(&self) -> &[u8] {
        &self.bytes
    }

    /// Read 40-bit word at given address within boot ROM space.
    pub fn read_word(&self, addr: Address) -> Option<Word> {
        addr.boot_rom_offset().and_then(|idx| self.words.get(idx).copied())
    }

    /// Read 40-bit word at zero-based word index.
    pub fn read_word_at_index(&self, index: usize) -> Option<Word> {
        self.words.get(index).copied()
    }

    /// Slice of all decoded words in the ROM.
    pub fn words(&self) -> &[Word] {
        &self.words
    }

    /// Number of decoded words in the ROM.
    pub fn word_count(&self) -> usize {
        self.words.len()
    }

    /// Read raw 16-bit halfword at word index.
    pub fn read_halfword(&self, word_idx: usize) -> Option<u16> {
        let offset = word_idx * 2;
        if offset + 1 < self.bytes.len() {
            Some(u16::from_be_bytes([self.bytes[offset], self.bytes[offset + 1]]))
        } else {
            None
        }
    }

    /// Read word at CPU reset vector (0o777400100).
    pub fn read_reset_vector(&self) -> Option<Word> {
        self.read_word(Address::RESET_PC)
    }
}
