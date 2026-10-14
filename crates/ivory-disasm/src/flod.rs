//! Parser for Symbolics IFEP overlay (`.flod`) binary files.
//!
//! Ground truth reverse engineered from Genera 8.3 `genera-original/sys.sct/ifep/`:
//! - Magic header: `b"IFEP overlayH"` (13 bytes).
//! - 11-byte header metadata containing 64-bit kernel build UID.
//! - Pascal-string command directory (`name`, `docstring`, 32-bit dispatch address)
//!   terminated by a single `0x00` byte.
//! - Contiguous load section records: `[load_address (4B), word_count (4B), words (count*5B), trailer (4B)]`.
//! - File ends with sentinel `0xFFFFFFFF`.

use anyhow::{bail, Context, Result};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::fs;
use std::path::Path;

pub const FLOD_MAGIC: &[u8; 13] = b"IFEP overlayH";
pub const FLOD_SENTINEL: u32 = 0xFFFF_FFFF;

/// A command entry extracted from the FLOD overlay command directory.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FlodCommand {
    pub name: String,
    pub doc: String,
    pub entry_address: Address,
}

/// A load section in the FLOD overlay.
#[derive(Debug, Clone)]
pub struct FlodSection {
    pub load_address: Address,
    pub words: Vec<Word>,
    pub trailer: u32,
}

/// Parsed IFEP overlay file.
#[derive(Debug, Clone)]
pub struct FlodFile {
    pub version: u8,
    pub kernel_uid: [u8; 8],
    pub commands: Vec<FlodCommand>,
    pub sections: Vec<FlodSection>,
}

impl FlodFile {
    /// Parse a FLOD file from raw bytes.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.len() < 25 {
            bail!("FLOD file is too small ({} bytes)", bytes.len());
        }

        let mut swapped_buf;
        let bytes = if bytes.len() >= 4 && &bytes[0..4] == b"PEFI" {
            swapped_buf = bytes.to_vec();
            let padded_len = (swapped_buf.len() + 3) & !3;
            swapped_buf.resize(padded_len, 0);
            for chunk in swapped_buf.chunks_exact_mut(4) {
                chunk.reverse();
            }
            &swapped_buf[..]
        } else {
            bytes
        };

        if bytes.len() < 25 {
            bail!("FLOD file is too small ({} bytes)", bytes.len());
        }

        if &bytes[0..13] != FLOD_MAGIC {
            bail!(
                "Invalid FLOD magic: expected {:?}, got {:?}",
                String::from_utf8_lossy(FLOD_MAGIC),
                String::from_utf8_lossy(&bytes[0..13.min(bytes.len())])
            );
        }

        let version = bytes[13];
        let mut kernel_uid = [0u8; 8];
        kernel_uid.copy_from_slice(&bytes[16..24]);

        let mut idx = 24;
        let mut commands = Vec::new();

        while idx < bytes.len() && bytes[idx] != 0 {
            let name_len = bytes[idx] as usize;
            if idx + 1 + name_len >= bytes.len() {
                bail!("Unexpected EOF reading command name in FLOD");
            }
            let name = String::from_utf8_lossy(&bytes[idx + 1..idx + 1 + name_len]).to_string();

            let doc_len_pos = idx + 1 + name_len;
            let doc_len = bytes[doc_len_pos] as usize;
            if doc_len_pos + 1 + doc_len + 4 > bytes.len() {
                bail!("Unexpected EOF reading command docstring in FLOD");
            }
            let doc = String::from_utf8_lossy(&bytes[doc_len_pos + 1..doc_len_pos + 1 + doc_len]).to_string();

            let entry_pos = doc_len_pos + 1 + doc_len;
            let entry_val = u32::from_le_bytes(
                bytes[entry_pos..entry_pos + 4]
                    .try_into()
                    .context("Invalid command entry address bytes")?,
            );

            commands.append(&mut vec![FlodCommand {
                name,
                doc,
                entry_address: Address(entry_val),
            }]);

            idx = entry_pos + 4;
        }

        if idx >= bytes.len() || bytes[idx] != 0 {
            bail!("Missing 0x00 terminator after command directory in FLOD");
        }

        // Section records follow the terminator byte
        let mut pos = idx + 1;
        let mut sections = Vec::new();

        while pos < bytes.len() {
            if pos + 8 > bytes.len() {
                break;
            }

            let load_addr = u32::from_le_bytes(bytes[pos..pos + 4].try_into().unwrap());
            let count = u32::from_le_bytes(bytes[pos + 4..pos + 8].try_into().unwrap());

            if load_addr == FLOD_SENTINEL || count == FLOD_SENTINEL {
                break;
            }

            let word_count = count as usize;
            let words_bytes_len = word_count * 5;
            let words_start = pos + 8;
            let trailer_pos = words_start + words_bytes_len;

            if trailer_pos + 4 > bytes.len() {
                bail!(
                    "Truncated section at pos {}: requested {} words ({} bytes), only {} bytes available",
                    pos,
                    word_count,
                    words_bytes_len,
                    bytes.len() - words_start
                );
            }

            let mut words = Vec::with_capacity(word_count);
            for w_idx in 0..word_count {
                let chunk_start = words_start + w_idx * 5;
                let b0 = bytes[chunk_start] as u32;
                let b1 = bytes[chunk_start + 1] as u32;
                let b2 = bytes[chunk_start + 2] as u32;
                let b3 = bytes[chunk_start + 3] as u32;
                let tag_b = bytes[chunk_start + 4];

                let data = (b3 << 24) | (b2 << 16) | (b1 << 8) | b0;
                let tag = tag_b & 0x3F;
                let cdr = (tag_b >> 6) & 0x3;

                words.push(Word::new(
                    CdrCode::from_bits(cdr),
                    DataType::from_bits(tag),
                    data,
                ));
            }

            let trailer = u32::from_le_bytes(bytes[trailer_pos..trailer_pos + 4].try_into().unwrap());
            sections.push(FlodSection {
                load_address: Address(load_addr),
                words,
                trailer,
            });

            pos = trailer_pos + 4;
        }

        Ok(Self {
            version,
            kernel_uid,
            commands,
            sections,
        })
    }

    /// Load and parse a FLOD file from filesystem.
    pub fn load_from_file<P: AsRef<Path>>(path: P) -> Result<Self> {
        let bytes = fs::read(path).context("Failed to read FLOD file")?;
        Self::parse(&bytes)
    }

    /// Total number of 40-bit Ivory words across all load sections.
    pub fn total_words(&self) -> usize {
        self.sections.iter().map(|s| s.words.len()).sum()
    }

    /// Lookup a command by name (case-insensitive).
    pub fn lookup_command(&self, name: &str) -> Option<&FlodCommand> {
        self.commands.iter().find(|c| c.name.eq_ignore_ascii_case(name))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_debug_flod() {
        let path = "genera-original/sys.sct/ifep/i328-debug.flod.~24~";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let flod = FlodFile::load_from_file(path).expect("parse debug.flod");
        assert_eq!(flod.version, 1);
        assert_eq!(flod.kernel_uid, [92, 57, 49, 174, 243, 231, 90, 147]);
        assert_eq!(flod.commands.len(), 2);
        assert_eq!(flod.commands[0].name, "Debug");
        assert_eq!(flod.commands[0].entry_address, Address(0xF8006308));
        assert_eq!(flod.commands[1].name, "Show Version");
        assert_eq!(flod.commands[1].entry_address, Address(0xF8002263));

        assert_eq!(flod.sections.len(), 4);
        assert_eq!(flod.sections[0].load_address, Address(0xF800C001));
        assert_eq!(flod.sections[0].words.len(), 2);
        assert_eq!(flod.sections[2].load_address, Address(0xF8001100));
        assert_eq!(flod.sections[2].words.len(), 21128);
        assert_eq!(flod.total_words(), 21187);
    }

    #[test]
    fn test_parse_loaders_flod() {
        let path = "genera-original/sys.sct/ifep/i328-loaders.flod.~24~";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let flod = FlodFile::load_from_file(path).expect("parse loaders.flod");
        assert_eq!(flod.version, 1);
        assert_eq!(flod.kernel_uid, [92, 57, 49, 174, 243, 231, 90, 147]);
        assert_eq!(flod.commands.len(), 28);
        let cmd_names: Vec<&str> = flod.commands.iter().map(|c| c.name.as_str()).collect();
        assert!(cmd_names.contains(&"Load World"));
        assert!(cmd_names.contains(&"Netboot"));
        assert!(cmd_names.contains(&"Start"));
        assert_eq!(flod.total_words(), 11034);
    }

    #[test]
    fn test_parse_pefi_swapped_flod() {
        let path = "genera-original/sys.sct/ifep/i328-loaders.flod.~24~";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let mut raw = fs::read(path).expect("read loaders.flod");
        let padded_len = (raw.len() + 3) & !3;
        raw.resize(padded_len, 0);
        for chunk in raw.chunks_exact_mut(4) {
            chunk.reverse();
        }
        assert_eq!(&raw[0..4], b"PEFI");

        let flod = FlodFile::parse(&raw).expect("parse PEFI-swapped flod");
        assert_eq!(flod.version, 1);
        assert_eq!(flod.kernel_uid, [92, 57, 49, 174, 243, 231, 90, 147]);
        assert_eq!(flod.commands.len(), 28);
        let start_cmd = flod.lookup_command("Start").expect("Start command");
        assert_eq!(start_cmd.entry_address, Address(0xF8001ADD));
        let load_cmd = flod.lookup_command("Load World").expect("Load World command");
        assert_eq!(load_cmd.entry_address, Address(0xF80028C4));
        assert_eq!(flod.total_words(), 11034);
    }
}
