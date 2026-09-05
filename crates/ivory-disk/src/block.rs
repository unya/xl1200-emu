//! FEP filesystem block header ("FEPF"), checkword verification, and 1280-byte sector wrapper.

use byteorder::{BigEndian, ByteOrder};
use thiserror::Error;

pub const FEPF_MAGIC: [u8; 4] = *b"FEPF";
pub const FEPF_MAGIC_U32: u32 = 0x46455046;
pub const CHECKWORD_A: u32 = 0x555C_0F55;
pub const CHECKWORD_B: u32 = 0xAA9D_F8AA;
pub const BLOCK_SIZE: usize = 1280;
pub const HEADER_SIZE: usize = 20;
pub const PAYLOAD_SIZE: usize = 1260; // BLOCK_SIZE - HEADER_SIZE
pub const WORDS32_PER_BLOCK: usize = 320;
pub const WORDS32_HEADER: usize = 5;
pub const WORDS32_PAYLOAD: usize = 315;

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum BlockError {
    #[error("Invalid FEP block magic: expected {expected:?}, got {actual:?}")]
    InvalidMagic { expected: [u8; 4], actual: [u8; 4] },

    #[error("Checkword A mismatch: expected 0x{expected:08X}, got 0x{actual:08X}")]
    CheckwordAMismatch { expected: u32, actual: u32 },

    #[error("Checkword B mismatch: expected 0x{expected:08X}, got 0x{actual:08X}")]
    CheckwordBMismatch { expected: u32, actual: u32 },

    #[error("Sequence number mismatch: expected {expected}, got {actual}")]
    SequenceMismatch { expected: u32, actual: u32 },

    #[error("Block index mismatch: expected {expected}, got {actual}")]
    IndexMismatch { expected: u32, actual: u32 },

    #[error("Buffer too short: expected {expected} bytes, got {actual}")]
    BufferTooShort { expected: usize, actual: usize },

    #[error("Payload overflow: max {max} bytes, attempted {attempted}")]
    PayloadOverflow { max: usize, attempted: usize },
}

/// 20-byte FEP block header identifying a valid allocated filesystem block.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FepBlockHeader {
    pub magic: [u8; 4],
    pub sequence_number: u32,
    pub block_index_in_file: u32,
    pub checkword_a: u32,
    pub checkword_b: u32,
}

impl FepBlockHeader {
    /// Construct a valid header for a given file sequence number and block index.
    pub fn new(sequence_number: u32, block_index_in_file: u32) -> Self {
        Self {
            magic: FEPF_MAGIC,
            sequence_number,
            block_index_in_file,
            checkword_a: CHECKWORD_A,
            checkword_b: CHECKWORD_B,
        }
    }

    /// Serialize header to 20 Big-Endian bytes.
    pub fn to_bytes(&self) -> [u8; HEADER_SIZE] {
        let mut buf = [0u8; HEADER_SIZE];
        buf[0..4].copy_from_slice(&self.magic);
        BigEndian::write_u32(&mut buf[4..8], self.sequence_number);
        BigEndian::write_u32(&mut buf[8..12], self.block_index_in_file);
        BigEndian::write_u32(&mut buf[12..16], self.checkword_a);
        BigEndian::write_u32(&mut buf[16..20], self.checkword_b);
        buf
    }

    /// Deserialize header from a buffer slice.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, BlockError> {
        if buf.len() < HEADER_SIZE {
            return Err(BlockError::BufferTooShort {
                expected: HEADER_SIZE,
                actual: buf.len(),
            });
        }

        let mut magic = [0u8; 4];
        magic.copy_from_slice(&buf[0..4]);
        let sequence_number = BigEndian::read_u32(&buf[4..8]);
        let block_index_in_file = BigEndian::read_u32(&buf[8..12]);
        let checkword_a = BigEndian::read_u32(&buf[12..16]);
        let checkword_b = BigEndian::read_u32(&buf[16..20]);

        let header = Self {
            magic,
            sequence_number,
            block_index_in_file,
            checkword_a,
            checkword_b,
        };

        header.validate()?;
        Ok(header)
    }

    /// Validate magic and checkwords.
    pub fn validate(&self) -> Result<(), BlockError> {
        if self.magic != FEPF_MAGIC {
            return Err(BlockError::InvalidMagic {
                expected: FEPF_MAGIC,
                actual: self.magic,
            });
        }
        if self.checkword_a != CHECKWORD_A {
            return Err(BlockError::CheckwordAMismatch {
                expected: CHECKWORD_A,
                actual: self.checkword_a,
            });
        }
        if self.checkword_b != CHECKWORD_B {
            return Err(BlockError::CheckwordBMismatch {
                expected: CHECKWORD_B,
                actual: self.checkword_b,
            });
        }
        Ok(())
    }

    /// Validate header against expected sequence number and block index.
    pub fn validate_for_file(
        &self,
        expected_sequence: u32,
        expected_index: u32,
    ) -> Result<(), BlockError> {
        self.validate()?;
        if self.sequence_number != expected_sequence {
            return Err(BlockError::SequenceMismatch {
                expected: expected_sequence,
                actual: self.sequence_number,
            });
        }
        if self.block_index_in_file != expected_index {
            return Err(BlockError::IndexMismatch {
                expected: expected_index,
                actual: self.block_index_in_file,
            });
        }
        Ok(())
    }
}

/// 1,280-byte container wrapping a 20-byte header and 1,260 bytes of payload.
#[derive(Clone, PartialEq, Eq)]
pub struct FepBlock {
    pub header: FepBlockHeader,
    pub payload: [u8; PAYLOAD_SIZE],
}

impl FepBlock {
    /// Create a zero-initialized block with valid header.
    pub fn new(sequence_number: u32, block_index_in_file: u32) -> Self {
        Self {
            header: FepBlockHeader::new(sequence_number, block_index_in_file),
            payload: [0u8; PAYLOAD_SIZE],
        }
    }

    /// Create a block initialized from a data slice (up to 1,260 bytes).
    pub fn from_payload(
        sequence_number: u32,
        block_index_in_file: u32,
        data: &[u8],
    ) -> Result<Self, BlockError> {
        if data.len() > PAYLOAD_SIZE {
            return Err(BlockError::PayloadOverflow {
                max: PAYLOAD_SIZE,
                attempted: data.len(),
            });
        }
        let mut block = Self::new(sequence_number, block_index_in_file);
        block.payload[..data.len()].copy_from_slice(data);
        Ok(block)
    }

    /// Serialize entire 1,280-byte block.
    pub fn to_bytes(&self) -> [u8; BLOCK_SIZE] {
        let mut buf = [0u8; BLOCK_SIZE];
        buf[0..HEADER_SIZE].copy_from_slice(&self.header.to_bytes());
        buf[HEADER_SIZE..BLOCK_SIZE].copy_from_slice(&self.payload);
        buf
    }

    /// Deserialize entire 1,280-byte block.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, BlockError> {
        if buf.len() < BLOCK_SIZE {
            return Err(BlockError::BufferTooShort {
                expected: BLOCK_SIZE,
                actual: buf.len(),
            });
        }
        let header = FepBlockHeader::from_bytes(&buf[0..HEADER_SIZE])?;
        let mut payload = [0u8; PAYLOAD_SIZE];
        payload.copy_from_slice(&buf[HEADER_SIZE..BLOCK_SIZE]);
        Ok(Self { header, payload })
    }

    /// Decode the 1,280-byte block into 320 32-bit words (Big-Endian).
    pub fn to_words32(&self) -> [u32; WORDS32_PER_BLOCK] {
        let bytes = self.to_bytes();
        let mut words = [0u32; WORDS32_PER_BLOCK];
        for (i, word) in words.iter_mut().enumerate() {
            *word = BigEndian::read_u32(&bytes[i * 4..(i + 1) * 4]);
        }
        words
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_fep_block_header_creation_and_validation() {
        let header = FepBlockHeader::new(100, 3);
        assert_eq!(header.magic, FEPF_MAGIC);
        assert_eq!(header.sequence_number, 100);
        assert_eq!(header.block_index_in_file, 3);
        assert_eq!(header.checkword_a, CHECKWORD_A);
        assert_eq!(header.checkword_b, CHECKWORD_B);
        assert!(header.validate().is_ok());
        assert!(header.validate_for_file(100, 3).is_ok());
        assert!(header.validate_for_file(100, 4).is_err());
        assert!(header.validate_for_file(101, 3).is_err());
    }

    #[test]
    fn test_fep_block_roundtrip() {
        let data = b"Hello Symbolics Ivory FEP Block!";
        let block = FepBlock::from_payload(50, 0, data).unwrap();
        let bytes = block.to_bytes();
        assert_eq!(bytes.len(), 1280);

        let parsed = FepBlock::from_bytes(&bytes).unwrap();
        assert_eq!(parsed.header, block.header);
        assert_eq!(&parsed.payload[0..data.len()], data);
        assert_eq!(parsed.payload[data.len()], 0);
    }

    #[test]
    fn test_fep_block_corrupted_checkword() {
        let mut block_bytes = FepBlock::new(1, 0).to_bytes();
        // Corrupt checkword A
        block_bytes[12] ^= 0xFF;
        assert!(FepBlock::from_bytes(&block_bytes).is_err());
    }
}
