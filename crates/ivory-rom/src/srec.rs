//! Motorola S-Record parser for Symbolics PROM files.

use thiserror::Error;

#[derive(Error, Debug)]
pub enum SRecordError {
    #[error("Invalid line format: {0}")]
    InvalidFormat(String),
    #[error("Checksum mismatch on line: expected {expected:#x}, got {actual:#x}")]
    ChecksumMismatch { expected: u8, actual: u8 },
    #[error("Hex decode error: {0}")]
    HexError(#[from] std::num::ParseIntError),
    #[error("IO error: {0}")]
    Io(#[from] std::io::Error),
}

/// A parsed Motorola S-Record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SRecord {
    /// S0: Header record with ASCII or comment data
    Header(Vec<u8>),
    /// S1/S2/S3: Data record with address and bytes
    Data { address: u32, data: Vec<u8> },
    /// S5/S6: Count record
    Count(u32),
    /// S7/S8/S9: Termination record with entry point address
    Termination(u32),
}

impl SRecord {
    /// Parse a single line of S-Record text.
    pub fn parse_line(line: &str) -> Result<Option<Self>, SRecordError> {
        let line = line.trim();
        if line.is_empty() {
            return Ok(None);
        }
        if !line.starts_with('S') && !line.starts_with('s') {
            return Err(SRecordError::InvalidFormat("Line does not start with 'S'".into()));
        }

        let record_type = line.chars().nth(1).unwrap();
        let count_str = &line[2..4];
        let count = usize::from_str_radix(count_str, 16)?;

        let bytes_hex = &line[2..2 + count * 2];
        let mut raw_bytes = Vec::with_capacity(count);
        for chunk in bytes_hex.as_bytes().chunks(2) {
            let s = std::str::from_utf8(chunk).map_err(|_| SRecordError::InvalidFormat("Non-UTF8 hex".into()))?;
            raw_bytes.push(u8::from_str_radix(s, 16)?);
        }

        let checksum_str = &line[2 + count * 2..2 + count * 2 + 2];
        let checksum = u8::from_str_radix(checksum_str, 16)?;

        // Checksum verification: sum of count + address + data + checksum == 0xFF
        let sum: u8 = raw_bytes.iter().fold(0u8, |acc, &b| acc.wrapping_add(b));
        if sum.wrapping_add(checksum) != 0xFF {
            return Err(SRecordError::ChecksumMismatch {
                expected: 0xFF - sum,
                actual: checksum,
            });
        }

        match record_type {
            '0' => {
                // Header (S0): 16-bit address (usually 0x0000) followed by payload
                let payload = raw_bytes[3..].to_vec();
                Ok(Some(SRecord::Header(payload)))
            }
            '1' => {
                // S1: 16-bit address
                let addr = ((raw_bytes[1] as u32) << 8) | (raw_bytes[2] as u32);
                let data = raw_bytes[3..].to_vec();
                Ok(Some(SRecord::Data { address: addr, data }))
            }
            '2' => {
                // S2: 24-bit address
                let addr = ((raw_bytes[1] as u32) << 16) | ((raw_bytes[2] as u32) << 8) | (raw_bytes[3] as u32);
                let data = raw_bytes[4..].to_vec();
                Ok(Some(SRecord::Data { address: addr, data }))
            }
            '3' => {
                // S3: 32-bit address
                let addr = ((raw_bytes[1] as u32) << 24)
                    | ((raw_bytes[2] as u32) << 16)
                    | ((raw_bytes[3] as u32) << 8)
                    | (raw_bytes[4] as u32);
                let data = raw_bytes[5..].to_vec();
                Ok(Some(SRecord::Data { address: addr, data }))
            }
            '7' => {
                let addr = ((raw_bytes[1] as u32) << 24)
                    | ((raw_bytes[2] as u32) << 16)
                    | ((raw_bytes[3] as u32) << 8)
                    | (raw_bytes[4] as u32);
                Ok(Some(SRecord::Termination(addr)))
            }
            '8' => {
                let addr = ((raw_bytes[1] as u32) << 16) | ((raw_bytes[2] as u32) << 8) | (raw_bytes[3] as u32);
                Ok(Some(SRecord::Termination(addr)))
            }
            '9' => {
                let addr = ((raw_bytes[1] as u32) << 8) | (raw_bytes[2] as u32);
                Ok(Some(SRecord::Termination(addr)))
            }
            _ => Ok(None),
        }
    }

    /// Parse an entire S-Record file from string content.
    pub fn parse_file(content: &str) -> Result<Vec<Self>, SRecordError> {
        let mut records = Vec::new();
        for line in content.lines() {
            if let Some(record) = Self::parse_line(line)? {
                records.push(record);
            }
        }
        Ok(records)
    }
}
