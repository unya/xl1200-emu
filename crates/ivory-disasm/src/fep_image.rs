//! Parser for Symbolics IFEP kernel and BOL (`.fep`) binary images.
//!
//! Ground truth reverse engineered from Genera 8.3 `genera-original/sys.sct/ifep/`:
//! - Stored in 1,280-byte sector pages (256 words per page).
//! - Each 1,280-byte page is structured as 64 chunks of 20 bytes.
//! - Each 20-byte chunk packs 4 40-bit Ivory words:
//!   - 4 tag/CDR bytes: `[t0, t1, t2, t3]` (CDR in bits <7:6>, DTP in bits <5:0>).
//!   - 4 32-bit little-endian data words: `[d0, d1, d2, d3]`.

use anyhow::{bail, Context, Result};
use ivory_core::types::{CdrCode, DataType, Word};
use std::fs;
use std::path::Path;

pub const FEP_PAGE_BYTES: usize = 1280;
pub const FEP_WORDS_PER_PAGE: usize = 256;
pub const FEP_CHUNK_BYTES: usize = 20;
pub const FEP_WORDS_PER_CHUNK: usize = 4;

/// Parsed FEP kernel / BOL image consisting of decoded 40-bit Ivory words.
#[derive(Debug, Clone)]
pub struct FepImage {
    pub words: Vec<Word>,
    pub pages_count: usize,
}

impl FepImage {
    /// Parse a `.fep` image from raw bytes.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.is_empty() || bytes.len() % FEP_PAGE_BYTES != 0 {
            bail!(
                "Invalid FEP image size: expected multiple of {} bytes (sector page size), got {} bytes",
                FEP_PAGE_BYTES,
                bytes.len()
            );
        }

        let pages_count = bytes.len() / FEP_PAGE_BYTES;
        let total_words = pages_count * FEP_WORDS_PER_PAGE;
        let mut words = Vec::with_capacity(total_words);

        for page_idx in 0..pages_count {
            let page_start = page_idx * FEP_PAGE_BYTES;
            let page_slice = &bytes[page_start..page_start + FEP_PAGE_BYTES];

            for chunk_idx in 0..64 {
                let chunk_start = chunk_idx * FEP_CHUNK_BYTES;
                let tags = &page_slice[chunk_start..chunk_start + 4];

                for i in 0..4 {
                    let t_byte = tags[i];
                    let tag = t_byte & 0x3F;
                    let cdr = (t_byte >> 6) & 0x3;

                    let d_start = chunk_start + 4 + i * 4;
                    let d = u32::from_le_bytes(
                        page_slice[d_start..d_start + 4]
                            .try_into()
                            .expect("slice length 4"),
                    );

                    words.push(Word::new(
                        CdrCode::from_bits(cdr),
                        DataType::from_bits(tag),
                        d,
                    ));
                }
            }
        }

        Ok(Self { words, pages_count })
    }

    /// Load and parse a `.fep` image from filesystem.
    pub fn load_from_file<P: AsRef<Path>>(path: P) -> Result<Self> {
        let bytes = fs::read(path).context("Failed to read FEP image file")?;
        Self::parse(&bytes)
    }

    /// Read word at zero-based index.
    pub fn read_word(&self, index: usize) -> Option<Word> {
        self.words.get(index).copied()
    }

    /// Total word count.
    pub fn word_count(&self) -> usize {
        self.words.len()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_kernel_fep() {
        let path = "genera-original/sys.sct/ifep/i328-kernel.fep.~44~";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let fep = FepImage::load_from_file(path).expect("parse i328-kernel.fep");
        assert_eq!(fep.pages_count, 193);
        assert_eq!(fep.word_count(), 49408);

        // Word 771: Tag 0o10 (Fixnum), Data 0x49534353 ("SCSI" in little endian)
        let w771 = fep.read_word(771).expect("read word 771");
        assert_eq!(w771.tag(), DataType::Fixnum);
        let bytes = w771.data().to_le_bytes();
        assert_eq!(&bytes, b"SCSI");
    }

    #[test]
    fn test_parse_bol_fep() {
        let path = "genera-original/sys.sct/ifep/i325-bol.fep.~11~";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let bol = FepImage::load_from_file(path).expect("parse i325-bol.fep");
        assert_eq!(bol.pages_count, 305);
        assert_eq!(bol.word_count(), 78080);
    }
}
