//! Authentic Symbolics Genera `.ilod` World Image Parser and Page Unpacker.
//!
//! Ground truth reverse engineered from Genera 8.3 system sources:
//! - `genera-original/sys.sct/netboot/world-substrate.lisp` (lines 838-962, 1466-1522)
//! - `genera-original/sys.sct/storage/disk-driver.lisp`
//! - `linux-vlm/src/world_tools.c` (lines 1345-1373)
//!
//! # On-Disk Invariants:
//! - Sector / Page size is **1,280 bytes** (256 40-bit tagged words).
//! - New-world format identified by `%new-world-header-cookie` = `0x634a4948` (`#o14322444510`).
//! - 20-byte block packing factor (`tag-first-p = t`):
//!   Each 256-word page contains 64 blocks of 20 bytes each ($64 \times 20 = 1280$ bytes).
//!   In each 20-byte block:
//!     - Bytes 0..3: 4 tag bytes for Words 0..3 (CDR `<7:6>`, DTP `<5:0>`).
//!     - Bytes 4..19: 4 32-bit payloads for Words 0..3.

use anyhow::{bail, Context, Result};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::io::{Read, Seek, SeekFrom};

/// `%new-world-header-cookie`: `#o14322444510` (`0x634a4948` big-endian).
/// Corresponds to tags `[Character (#o43), SingleFloat (#o12), SmallRatio (#o11), Fixnum (#o10)]` with CDR 1.
pub const NEW_WORLD_HEADER_COOKIE_BE: [u8; 4] = [0x63, 0x4a, 0x49, 0x48];
pub const NEW_WORLD_HEADER_COOKIE_LE: [u8; 4] = [0x48, 0x49, 0x4a, 0x63];

/// Load map command opcodes.
pub const NEW_WORLD_OPCODE_DATA_PAGES: u8 = 0;
pub const NEW_WORLD_OPCODE_CONSTANT: u8 = 1;
pub const NEW_WORLD_OPCODE_CONSTANT_INCREMENTED: u8 = 2;
pub const NEW_WORLD_OPCODE_COPY: u8 = 3;

/// In-memory representation of an authentic `.ilod` world header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IlodHeader {
    pub target_architecture: u16,
    pub format_version: u16,
    pub wired_map_count: usize,
    pub unwired_map_count: usize,
    pub sparse_load_count: usize,
}

/// A single load map command entry (3 40-bit words in `.ilod` page 0).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct IlodMapEntry {
    /// Starting Virtual Memory Address
    pub vma: Address,
    /// Command opcode (`NEW_WORLD_OPCODE_*`)
    pub opcode: u8,
    /// Number of 40-bit words to load/fill
    pub n_words: u32,
    /// File Page Number (0-indexed from start of .ilod file) or constant value
    pub fpn: u32,
}

impl IlodMapEntry {
    /// Decode a 3-word command sequence into an `IlodMapEntry`.
    pub fn decode(w0: Word, w1: Word, w2: Word) -> Self {
        let vma = Address(w0.data());
        let w1_data = w1.data();
        let opcode = ((w1_data >> 24) & 0xFF) as u8;
        let n_words = w1_data & 0x00FF_FFFF;
        let fpn = w2.data();

        Self {
            vma,
            opcode,
            n_words,
            fpn,
        }
    }

    /// Number of 256-word Ivory pages spanned by this entry.
    pub fn page_count(&self) -> u32 {
        (self.n_words + 255) / 256
    }
}

/// Detect whether raw page 0 bytes indicate big-endian format.
pub fn detect_ilod_endianness(raw_page: &[u8; 1280]) -> bool {
    if raw_page[0..4] == NEW_WORLD_HEADER_COOKIE_BE {
        true
    } else if raw_page[0..4] == NEW_WORLD_HEADER_COOKIE_LE {
        false
    } else {
        // Default to big-endian (MacIvory APM / Genera disk format standard)
        true
    }
}

/// Unpack a 1,280-byte `.ilod` page (64 blocks of 20 bytes) into 256 40-bit tagged Words.
///
/// In each 20-byte block:
/// - Bytes 0..3: 4 tag bytes for Words 0..3.
/// - Bytes 4..19: 4 32-bit integer payloads for Words 0..3.
pub fn unpack_ilod_page(raw_page: &[u8; 1280], is_big_endian: bool) -> [Word; 256] {
    let mut words = [Word::NULL; 256];

    for blk in 0..64 {
        let blk_off = blk * 20;
        let b = &raw_page[blk_off..blk_off + 20];

        let tags = [b[0], b[1], b[2], b[3]];

        for q in 0..4 {
            let tag_byte = tags[q];
            let p_bytes = &b[4 + q * 4..8 + q * 4];
            let data = if is_big_endian {
                u32::from_be_bytes(p_bytes.try_into().unwrap())
            } else {
                u32::from_le_bytes(p_bytes.try_into().unwrap())
            };
            let cdr = (tag_byte >> 6) & 0x03;
            let dtp = tag_byte & 0x3F;

            words[blk * 4 + q] = Word::new(
                CdrCode::from_bits(cdr),
                DataType::from_bits(dtp),
                data,
            );
        }
    }

    words
}

/// Parsed `.ilod` world description and load maps.
#[derive(Debug, Clone)]
pub struct IlodWorld {
    pub header: IlodHeader,
    pub wired_map: Vec<IlodMapEntry>,
    pub unwired_map: Vec<IlodMapEntry>,
    pub is_big_endian: bool,
}

impl IlodWorld {
    /// Parse Page 0 of an `.ilod` world from raw 1,280 bytes.
    pub fn parse_page0(page0_bytes: &[u8; 1280]) -> Result<Self> {
        let is_big_endian = detect_ilod_endianness(page0_bytes);
        let words = unpack_ilod_page(page0_bytes, is_big_endian);
        Self::parse_page0_words(&words, is_big_endian)
    }

    /// Parse Page 0 from already-unpacked 256 Ivory words.
    pub fn parse_page0_words(words: &[Word; 256], is_big_endian: bool) -> Result<Self> {
        // Verify cookie in block 0
        // In unpacked words, Word 0..3 tags match NEW_WORLD_HEADER_COOKIE
        let tag0 = words[0].tag().as_bits() | (words[0].cdr().as_bits() << 6);
        let tag1 = words[1].tag().as_bits() | (words[1].cdr().as_bits() << 6);
        let tag2 = words[2].tag().as_bits() | (words[2].cdr().as_bits() << 6);
        let tag3 = words[3].tag().as_bits() | (words[3].cdr().as_bits() << 6);

        let tags = [tag0, tag1, tag2, tag3];
        if tags != NEW_WORLD_HEADER_COOKIE_BE && tags != NEW_WORLD_HEADER_COOKIE_LE {
            bail!(
                "Invalid .ilod header cookie: expected {:?} or {:?}, got {:?}",
                NEW_WORLD_HEADER_COOKIE_BE,
                NEW_WORLD_HEADER_COOKIE_LE,
                tags
            );
        }

        let w0_data = words[0].data();
        let target_architecture = ((w0_data >> 16) & 0xFFFF) as u16;
        let format_version = (w0_data & 0xFFFF) as u16;

        let wired_map_count = words[1].data() as usize;
        let unwired_map_count = words[2].data() as usize;
        let sparse_load_count = words[3].data() as usize;

        let header = IlodHeader {
            target_architecture,
            format_version,
            wired_map_count,
            unwired_map_count,
            sparse_load_count,
        };

        // Load map entries start at Word 8 (after 8-word header)
        let mut word_idx = 8;
        let mut wired_map = Vec::with_capacity(wired_map_count);

        for _ in 0..wired_map_count {
            if word_idx + 3 > words.len() {
                bail!("Truncated wired load map in .ilod Page 0");
            }
            let entry = IlodMapEntry::decode(words[word_idx], words[word_idx + 1], words[word_idx + 2]);
            wired_map.push(entry);
            word_idx += 3;
        }

        let mut unwired_map = Vec::with_capacity(unwired_map_count);
        // Note: in Page 0 there are 256 words, so up to (256 - 8) / 3 = 82 commands fit on page 0.
        // Commands beyond page 0 reside on subsequent map pages if count > 82.
        let available_unwired_in_page0 = (words.len().saturating_sub(word_idx)) / 3;
        for _ in 0..unwired_map_count.min(available_unwired_in_page0) {
            let entry = IlodMapEntry::decode(words[word_idx], words[word_idx + 1], words[word_idx + 2]);
            unwired_map.push(entry);
            word_idx += 3;
        }

        Ok(Self {
            header,
            wired_map,
            unwired_map,
            is_big_endian,
        })
    }

    /// Unpack all wired data pages directly into memory via a word writer closure.
    ///
    /// Reads pages directly from the underlying device at `file_base_offset` + `fpn * 1280`.
    pub fn unpack_wired_pages<R, W>(
        &self,
        reader: &mut R,
        file_base_offset: u64,
        mut write_word: W,
    ) -> Result<usize>
    where
        R: Read + Seek,
        W: FnMut(u32, Word),
    {
        let mut total_words = 0;
        let mut page_buf = [0u8; 1280];

        for entry in &self.wired_map {
            if entry.opcode != NEW_WORLD_OPCODE_DATA_PAGES {
                continue;
            }

            let start_pma = entry.vma.as_u32() & 0x07FF_FFFF;
            let n_pages = entry.page_count();

            for p in 0..n_pages {
                let fpn = entry.fpn + p;
                let page_offset = file_base_offset + (fpn as u64) * 1280;
                reader
                    .seek(SeekFrom::Start(page_offset))
                    .with_context(|| format!("Failed to seek to .ilod FPN {} at offset {:#x}", fpn, page_offset))?;
                reader
                    .read_exact(&mut page_buf)
                    .with_context(|| format!("Failed to read .ilod FPN {} at offset {:#x}", fpn, page_offset))?;

                let page_words = unpack_ilod_page(&page_buf, self.is_big_endian);
                let page_base_pma = start_pma + p * 256;

                for (w_idx, &word) in page_words.iter().enumerate() {
                    write_word(page_base_pma + w_idx as u32, word);
                    total_words += 1;
                }
            }
        }

        Ok(total_words)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_ilod_page_unpacking_roundtrip() {
        let mut raw_page = [0u8; 1280];
        // Populate block 0: tags [0x63, 0x4a, 0x49, 0x48], payloads [0x00410040, 1, 492, 0]
        raw_page[0] = 0x63;
        raw_page[1] = 0x4a;
        raw_page[2] = 0x49;
        raw_page[3] = 0x48;
        raw_page[4..8].copy_from_slice(&0x00410040u32.to_be_bytes());
        raw_page[8..12].copy_from_slice(&1u32.to_be_bytes());
        raw_page[12..16].copy_from_slice(&492u32.to_be_bytes());
        raw_page[16..20].copy_from_slice(&0u32.to_be_bytes());

        let words = unpack_ilod_page(&raw_page, true);
        assert_eq!(words[0].data(), 0x00410040);
        assert_eq!(words[0].tag(), DataType::Character);
        assert_eq!(words[0].cdr(), CdrCode::Nil);

        assert_eq!(words[1].data(), 1);
        assert_eq!(words[1].tag(), DataType::SingleFloat);

        assert_eq!(words[2].data(), 492);
        assert_eq!(words[2].tag(), DataType::SmallRatio);

        assert_eq!(words[3].data(), 0);
        assert_eq!(words[3].tag(), DataType::Fixnum);
    }
}
