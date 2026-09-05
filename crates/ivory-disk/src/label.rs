//! Disk label ("LABL") Volume Header definition, serialization, and validation.

use crate::geometry::{DiskGeometry, SECTOR_SIZE_1280, SECTOR_SIZE_512};
use byteorder::{BigEndian, ByteOrder};
use std::io::{Read, Write};
use thiserror::Error;

pub const LABEL_MAGIC: [u8; 4] = *b"LABL";
pub const LABEL_MAGIC_U32: u32 = 0x4C41424C;
pub const LABEL_VERSION_CURRENT: u32 = 1;
pub const LABEL_SIZE_BYTES: usize = 1280;
pub const LABEL_SIZE_WORDS32: usize = 320;
pub const UNIX_TO_UNIVERSAL_TIME_OFFSET: u64 = 2_208_988_800;
pub const DEFAULT_PACK_NAME: &str = "FEP0";
pub const DEFAULT_CREATOR: &str = "FEP-INSTALLER";
pub const DEFAULT_KERNEL_PATH: &str = ">I330-KERNEL.FEP.1";

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum LabelError {
    #[error("Invalid disk label magic: expected {expected:?}, got {actual:?}")]
    InvalidMagic { expected: [u8; 4], actual: [u8; 4] },

    #[error("Unsupported disk label version: expected {expected}, got {actual}")]
    UnsupportedVersion { expected: u32, actual: u32 },

    #[error("Invalid sector size in label: {0} (must be 1280 or 512)")]
    InvalidSectorSize(u32),

    #[error("Geometry mismatch: total_pages={total_pages} != cylinders({cylinders}) * heads({heads}) * spt({spt}) = {expected}")]
    GeometryMismatch {
        total_pages: u32,
        cylinders: u32,
        heads: u32,
        spt: u32,
        expected: u32,
    },

    #[error("Buffer too short: expected {expected} bytes, got {actual}")]
    BufferTooShort { expected: usize, actual: usize },

    #[error("String field overflow: max {max_len} bytes, got {actual_len}")]
    StringOverflow { max_len: usize, actual_len: usize },

    #[error("I/O error during label operation: {0}")]
    Io(String),
}

/// Symbolics Disk Label (Volume Header) occupying DPN 0.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DiskLabel {
    pub magic: [u8; 4],
    pub version: u32,
    pub pack_name: [u8; 32],
    pub creator: [u8; 32],
    pub creation_timestamp: u32,
    pub modification_timestamp: u32,
    pub cylinders: u32,
    pub heads: u32,
    pub sectors_per_track: u32,
    pub total_pages: u32,
    pub bytes_per_sector: u32,
    pub root_dir_start_dpn: u32,
    pub root_dir_length: u32,
    pub free_pages_start_dpn: u32,
    pub bad_blocks_start_dpn: u32,
    pub seq_num_start_dpn: u32,
    pub kernel_path: [u8; 64],
    pub color_startup_path: [u8; 64],
    pub reserved: [u32; 258],
}

impl DiskLabel {
    /// Initialize a brand new DiskLabel for a formatted pack.
    pub fn new(geometry: &DiskGeometry, pack_name: &str) -> Result<Self, LabelError> {
        let mut label = Self {
            magic: LABEL_MAGIC,
            version: LABEL_VERSION_CURRENT,
            pack_name: [0; 32],
            creator: [0; 32],
            creation_timestamp: 0,
            modification_timestamp: 0,
            cylinders: geometry.cylinders,
            heads: geometry.heads,
            sectors_per_track: geometry.sectors_per_track,
            total_pages: geometry.total_pages(),
            bytes_per_sector: geometry.bytes_per_sector,
            root_dir_start_dpn: 1,
            root_dir_length: 8,
            free_pages_start_dpn: 0,
            bad_blocks_start_dpn: 0,
            seq_num_start_dpn: 0,
            kernel_path: [0; 64],
            color_startup_path: [0; 64],
            reserved: [0; 258],
        };

        label.set_pack_name(pack_name)?;
        label.set_creator(DEFAULT_CREATOR)?;
        label.set_kernel_path(DEFAULT_KERNEL_PATH)?;

        let current_ut = Self::unix_to_universal_time(
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_secs())
                .unwrap_or(0),
        );
        label.creation_timestamp = current_ut;
        label.modification_timestamp = current_ut;

        Ok(label)
    }

    /// Convert Unix timestamp (seconds since 1970) to Symbolics Universal Time (seconds since 1900).
    #[inline]
    pub fn unix_to_universal_time(unix_secs: u64) -> u32 {
        (unix_secs + UNIX_TO_UNIVERSAL_TIME_OFFSET) as u32
    }

    /// Convert Symbolics Universal Time to Unix timestamp.
    #[inline]
    pub fn universal_to_unix_time(universal_secs: u32) -> u64 {
        (universal_secs as u64).saturating_sub(UNIX_TO_UNIVERSAL_TIME_OFFSET)
    }

    /// Read pack name as clean ASCII string.
    pub fn pack_name_str(&self) -> String {
        Self::decode_ascii_field(&self.pack_name)
    }

    /// Set pack name string.
    pub fn set_pack_name(&mut self, name: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.pack_name, name)
    }

    /// Read creator as clean ASCII string.
    pub fn creator_str(&self) -> String {
        Self::decode_ascii_field(&self.creator)
    }

    /// Set creator string.
    pub fn set_creator(&mut self, creator: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.creator, creator)
    }

    /// Read kernel path as clean ASCII string.
    pub fn kernel_path_str(&self) -> String {
        Self::decode_ascii_field(&self.kernel_path)
    }

    /// Set kernel path string.
    pub fn set_kernel_path(&mut self, path: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.kernel_path, path)
    }

    /// Read color startup path as clean ASCII string.
    pub fn color_startup_path_str(&self) -> String {
        Self::decode_ascii_field(&self.color_startup_path)
    }

    /// Set color startup path string.
    pub fn set_color_startup_path(&mut self, path: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.color_startup_path, path)
    }

    /// Extract DiskGeometry from this label.
    pub fn geometry(&self) -> DiskGeometry {
        DiskGeometry {
            cylinders: self.cylinders,
            heads: self.heads,
            sectors_per_track: self.sectors_per_track,
            bytes_per_sector: self.bytes_per_sector,
        }
    }

    /// Validate internal label consistency.
    pub fn validate(&self) -> Result<(), LabelError> {
        if self.magic != LABEL_MAGIC {
            return Err(LabelError::InvalidMagic {
                expected: LABEL_MAGIC,
                actual: self.magic,
            });
        }
        if self.version != LABEL_VERSION_CURRENT {
            return Err(LabelError::UnsupportedVersion {
                expected: LABEL_VERSION_CURRENT,
                actual: self.version,
            });
        }
        if self.bytes_per_sector != SECTOR_SIZE_1280 && self.bytes_per_sector != SECTOR_SIZE_512 {
            return Err(LabelError::InvalidSectorSize(self.bytes_per_sector));
        }
        let expected_pages = self.cylinders * self.heads * self.sectors_per_track;
        if self.total_pages != expected_pages {
            return Err(LabelError::GeometryMismatch {
                total_pages: self.total_pages,
                cylinders: self.cylinders,
                heads: self.heads,
                spt: self.sectors_per_track,
                expected: expected_pages,
            });
        }
        Ok(())
    }

    /// Serialize DiskLabel to a 1280-byte Big-Endian buffer.
    pub fn to_bytes(&self) -> [u8; LABEL_SIZE_BYTES] {
        let mut buf = [0u8; LABEL_SIZE_BYTES];

        buf[0..4].copy_from_slice(&self.magic);
        BigEndian::write_u32(&mut buf[4..8], self.version);
        buf[8..40].copy_from_slice(&self.pack_name);
        buf[40..72].copy_from_slice(&self.creator);
        BigEndian::write_u32(&mut buf[72..76], self.creation_timestamp);
        BigEndian::write_u32(&mut buf[76..80], self.modification_timestamp);
        BigEndian::write_u32(&mut buf[80..84], self.cylinders);
        BigEndian::write_u32(&mut buf[84..88], self.heads);
        BigEndian::write_u32(&mut buf[88..92], self.sectors_per_track);
        BigEndian::write_u32(&mut buf[92..96], self.total_pages);
        BigEndian::write_u32(&mut buf[96..100], self.bytes_per_sector);
        BigEndian::write_u32(&mut buf[100..104], self.root_dir_start_dpn);
        BigEndian::write_u32(&mut buf[104..108], self.root_dir_length);
        BigEndian::write_u32(&mut buf[108..112], self.free_pages_start_dpn);
        BigEndian::write_u32(&mut buf[112..116], self.bad_blocks_start_dpn);
        BigEndian::write_u32(&mut buf[116..120], self.seq_num_start_dpn);
        buf[120..184].copy_from_slice(&self.kernel_path);
        buf[184..248].copy_from_slice(&self.color_startup_path);

        for (i, &word) in self.reserved.iter().enumerate() {
            let offset = 248 + i * 4;
            BigEndian::write_u32(&mut buf[offset..offset + 4], word);
        }

        buf
    }

    /// Deserialize DiskLabel from a 1280-byte buffer and validate.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, LabelError> {
        if buf.len() < LABEL_SIZE_BYTES {
            return Err(LabelError::BufferTooShort {
                expected: LABEL_SIZE_BYTES,
                actual: buf.len(),
            });
        }

        let mut magic = [0u8; 4];
        magic.copy_from_slice(&buf[0..4]);
        if magic != LABEL_MAGIC {
            return Err(LabelError::InvalidMagic {
                expected: LABEL_MAGIC,
                actual: magic,
            });
        }

        let version = BigEndian::read_u32(&buf[4..8]);
        if version != LABEL_VERSION_CURRENT {
            return Err(LabelError::UnsupportedVersion {
                expected: LABEL_VERSION_CURRENT,
                actual: version,
            });
        }

        let mut pack_name = [0u8; 32];
        pack_name.copy_from_slice(&buf[8..40]);

        let mut creator = [0u8; 32];
        creator.copy_from_slice(&buf[40..72]);

        let creation_timestamp = BigEndian::read_u32(&buf[72..76]);
        let modification_timestamp = BigEndian::read_u32(&buf[76..80]);
        let cylinders = BigEndian::read_u32(&buf[80..84]);
        let heads = BigEndian::read_u32(&buf[84..88]);
        let sectors_per_track = BigEndian::read_u32(&buf[88..92]);
        let total_pages = BigEndian::read_u32(&buf[92..96]);
        let bytes_per_sector = BigEndian::read_u32(&buf[96..100]);
        let root_dir_start_dpn = BigEndian::read_u32(&buf[100..104]);
        let root_dir_length = BigEndian::read_u32(&buf[104..108]);
        let free_pages_start_dpn = BigEndian::read_u32(&buf[108..112]);
        let bad_blocks_start_dpn = BigEndian::read_u32(&buf[112..116]);
        let seq_num_start_dpn = BigEndian::read_u32(&buf[116..120]);

        let mut kernel_path = [0u8; 64];
        kernel_path.copy_from_slice(&buf[120..184]);

        let mut color_startup_path = [0u8; 64];
        color_startup_path.copy_from_slice(&buf[184..248]);

        let mut reserved = [0u32; 258];
        for (i, slot) in reserved.iter_mut().enumerate() {
            let offset = 248 + i * 4;
            *slot = BigEndian::read_u32(&buf[offset..offset + 4]);
        }

        let label = Self {
            magic,
            version,
            pack_name,
            creator,
            creation_timestamp,
            modification_timestamp,
            cylinders,
            heads,
            sectors_per_track,
            total_pages,
            bytes_per_sector,
            root_dir_start_dpn,
            root_dir_length,
            free_pages_start_dpn,
            bad_blocks_start_dpn,
            seq_num_start_dpn,
            kernel_path,
            color_startup_path,
            reserved,
        };

        label.validate()?;
        Ok(label)
    }

    /// Read label directly from an I/O stream.
    pub fn read_from<R: Read>(reader: &mut R) -> Result<Self, LabelError> {
        let mut buf = [0u8; LABEL_SIZE_BYTES];
        reader
            .read_exact(&mut buf)
            .map_err(|e| LabelError::Io(e.to_string()))?;
        Self::from_bytes(&buf)
    }

    /// Write label directly to an I/O stream.
    pub fn write_to<W: Write>(&self, writer: &mut W) -> Result<(), LabelError> {
        let bytes = self.to_bytes();
        writer
            .write_all(&bytes)
            .map_err(|e| LabelError::Io(e.to_string()))?;
        Ok(())
    }

    fn decode_ascii_field(buf: &[u8]) -> String {
        let end = buf
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(buf.len());
        let slice = &buf[..end];
        let trimmed = match std::str::from_utf8(slice) {
            Ok(s) => s.trim_end(),
            Err(_) => return String::from_utf8_lossy(slice).trim_end().to_string(),
        };
        trimmed.to_string()
    }

    fn encode_ascii_field(buf: &mut [u8], value: &str) -> Result<(), LabelError> {
        let bytes = value.as_bytes();
        if bytes.len() > buf.len() {
            return Err(LabelError::StringOverflow {
                max_len: buf.len(),
                actual_len: bytes.len(),
            });
        }
        buf.fill(0);
        buf[..bytes.len()].copy_from_slice(bytes);
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_disk_label_creation_and_validation() {
        let geom = DiskGeometry::preset_500mb();
        let label = DiskLabel::new(&geom, "FEP0").unwrap();
        assert_eq!(label.magic, LABEL_MAGIC);
        assert_eq!(label.version, 1);
        assert_eq!(label.pack_name_str(), "FEP0");
        assert_eq!(label.creator_str(), DEFAULT_CREATOR);
        assert_eq!(label.kernel_path_str(), DEFAULT_KERNEL_PATH);
        assert_eq!(label.total_pages, 409_600);
        assert_eq!(label.bytes_per_sector, 1280);
        assert!(label.validate().is_ok());
    }

    #[test]
    fn test_disk_label_roundtrip_bytes() {
        let geom = DiskGeometry::preset_1gb();
        let mut label = DiskLabel::new(&geom, "MYPACK").unwrap();
        label.set_kernel_path(">CUSTOM-KERNEL.FEP.1").unwrap();
        label.root_dir_start_dpn = 10;
        label.root_dir_length = 16;

        let bytes = label.to_bytes();
        assert_eq!(bytes.len(), 1280);

        let parsed = DiskLabel::from_bytes(&bytes).unwrap();
        assert_eq!(label, parsed);
        assert_eq!(parsed.pack_name_str(), "MYPACK");
        assert_eq!(parsed.kernel_path_str(), ">CUSTOM-KERNEL.FEP.1");
    }

    #[test]
    fn test_label_time_conversion() {
        let unix_now = 1_700_000_000u64;
        let ut = DiskLabel::unix_to_universal_time(unix_now);
        assert_eq!(ut as u64, unix_now + UNIX_TO_UNIVERSAL_TIME_OFFSET);
        let back = DiskLabel::universal_to_unix_time(ut);
        assert_eq!(back, unix_now);
    }
}
