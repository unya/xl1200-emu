//! `IFEP-Kernel` binary validation, cold-boot vector verification, and disk packager.

use crate::block::PAYLOAD_SIZE;
use crate::dir::FLAG_SYSTEM;
use crate::fs::FepFilesystem;
use std::fs;
use std::io::{Read, Seek, Write};
use std::path::Path;
use thiserror::Error;

pub const IFEP_KERNEL_WORDS: usize = 49_019;
pub const IFEP_KERNEL_PAYLOAD_BYTES: usize = IFEP_KERNEL_WORDS * 5; // 245,095
pub const KERNEL_WORDS_BEFORE_RAM: u32 = 17_120;
pub const KERNEL_COLD_BOOT_ENTRY_ADDR: u32 = 0o777550473;
pub const KERNEL_COLD_BOOT_WORD_INDEX: usize = 36_443; // 53,563 - 17,120

#[derive(Error, Debug)]
pub enum KernelError {
    #[error("I/O error reading kernel file: {0}")]
    Io(#[from] std::io::Error),

    #[error("Invalid kernel binary length: expected at least {expected} bytes, found {actual}")]
    InvalidLength { expected: usize, actual: usize },

    #[error("Invalid kernel header magic: expected \"IFEP promH\", found '{found}'")]
    InvalidHeader { found: String },

    #[error("Corrupt cold-boot entry vector at word {index}: expected valid instruction for 0o777550473")]
    InvalidEntryVector { index: usize },

    #[error("Filesystem allocation error: {0}")]
    FsError(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KernelInfo {
    pub word_count: usize,
    pub payload_bytes: usize,
    pub blocks_required: u32,
    pub entry_address: u32,
    pub entry_word_index: usize,
    pub header_tag: String,
}

pub struct KernelPackager;

impl KernelPackager {
    /// Inspect and validate a raw IFEP-Kernel binary.
    pub fn validate_kernel_bytes(bytes: &[u8]) -> Result<KernelInfo, KernelError> {
        if bytes.len() < IFEP_KERNEL_PAYLOAD_BYTES {
            return Err(KernelError::InvalidLength {
                expected: IFEP_KERNEL_PAYLOAD_BYTES,
                actual: bytes.len(),
            });
        }

        // 1. Verify "IFEP promH" header (first 10 bytes)
        let header_slice = &bytes[0..10];
        if header_slice != b"IFEP promH" {
            let found_str = String::from_utf8_lossy(header_slice).to_string();
            return Err(KernelError::InvalidHeader { found: found_str });
        }

        // 2. Verify cold-boot entry vector at word offset 36,443 (53,563 - 17,120)
        let entry_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
        if entry_offset + 5 > bytes.len() {
            return Err(KernelError::InvalidEntryVector {
                index: KERNEL_COLD_BOOT_WORD_INDEX,
            });
        }
        let b0 = bytes[entry_offset] as u32;
        let b1 = bytes[entry_offset + 1] as u32;
        let tag_byte = bytes[entry_offset + 2];
        let b3 = bytes[entry_offset + 3] as u32;
        let b4 = bytes[entry_offset + 4] as u32;
        let entry_data = (b0 << 24) | (b1 << 16) | (b3 << 8) | b4;

        if entry_data == 0 && tag_byte == 0 {
            return Err(KernelError::InvalidEntryVector {
                index: KERNEL_COLD_BOOT_WORD_INDEX,
            });
        }

        // 3. Compute blocks required in FEP filesystem (1,260 bytes payload per block)
        let blocks_required = (IFEP_KERNEL_PAYLOAD_BYTES.div_ceil(PAYLOAD_SIZE)) as u32;

        Ok(KernelInfo {
            word_count: IFEP_KERNEL_WORDS,
            payload_bytes: IFEP_KERNEL_PAYLOAD_BYTES,
            blocks_required,
            entry_address: KERNEL_COLD_BOOT_ENTRY_ADDR,
            entry_word_index: KERNEL_COLD_BOOT_WORD_INDEX,
            header_tag: "IFEP promH".to_string(),
        })
    }

    /// Load and validate kernel from a file path.
    pub fn load_and_validate<P: AsRef<Path>>(path: P) -> Result<(Vec<u8>, KernelInfo), KernelError> {
        let bytes = fs::read(path)?;
        let info = Self::validate_kernel_bytes(&bytes)?;
        Ok((bytes, info))
    }

    /// Package validated kernel into the virtual disk filesystem.
    pub fn package_kernel<T: Read + Write + Seek>(
        fs: &mut FepFilesystem<T>,
        kernel_bytes: &[u8],
        target_name: &str,
        set_default: bool,
    ) -> Result<KernelInfo, KernelError> {
        let info = Self::validate_kernel_bytes(kernel_bytes)?;

        // Slice exact 245,095 payload bytes (omits trailing padding)
        let payload = &kernel_bytes[0..IFEP_KERNEL_PAYLOAD_BYTES];

        // Parse target_name if it has extension
        let clean = target_name.trim().trim_start_matches('>');
        let (name, file_type) = if let Some((n, t)) = clean.split_once('.') {
            let ext = t.split('.').next().unwrap_or("FEP");
            (n, ext)
        } else {
            (clean, "FEP")
        };

        // Allocate and write file through FepFilesystem
        let entry = fs
            .create_file(name, file_type, payload, FLAG_SYSTEM)
            .map_err(|e| KernelError::FsError(e.to_string()))?;

        // If requested, set as default boot kernel in DiskLabel
        if set_default {
            let pathname = entry.pathname();
            fs.set_default_kernel_path(&pathname)
                .map_err(|e| KernelError::FsError(e.to_string()))?;
        }

        Ok(info)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_kernel_validation_synthetic() {
        let mut kernel_data = vec![0u8; IFEP_KERNEL_PAYLOAD_BYTES];
        // Header
        kernel_data[0..10].copy_from_slice(b"IFEP promH");
        // Entry vector at 36,443
        let entry_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
        kernel_data[entry_offset..entry_offset + 5].copy_from_slice(&[0x02, 0x01, 0x19, 0x00, 0x33]);

        let info = KernelPackager::validate_kernel_bytes(&kernel_data).unwrap();
        assert_eq!(info.word_count, IFEP_KERNEL_WORDS);
        assert_eq!(info.payload_bytes, 245_095);
        assert_eq!(info.blocks_required, 195);
        assert_eq!(info.entry_address, 0o777550473);

        // Corrupt header
        kernel_data[0] = b'X';
        assert!(KernelPackager::validate_kernel_bytes(&kernel_data).is_err());
    }
}
