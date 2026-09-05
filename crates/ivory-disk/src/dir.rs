//! Symbolics Ivory FEP Filesystem Directory Architecture & Extents.

use std::io::{self, Read, Write};
use thiserror::Error;

/// Physical Ivory Page / Sector Size in bytes.
pub const FEP_PAGE_SIZE: usize = 1280;
/// Usable data payload per Ivory page after deducting the 20-byte FepBlockHeader.
pub const FEP_BLOCK_DATA_SIZE: usize = 1260;
/// Fixed size of the on-disk directory descriptor header.
pub const FEP_DIR_ENTRY_SIZE: usize = 64;
/// Fixed size of an on-disk extent descriptor.
pub const FEP_EXTENT_SIZE: usize = 8;
/// Maximum allowed length of a FEP filename in characters.
pub const FEP_MAX_FILENAME_LEN: usize = 32;
/// Maximum allowed length of a FEP filetype extension in characters.
pub const FEP_MAX_FILETYPE_LEN: usize = 4;

// Attribute Flags bitmask
pub const FLAG_LOCKED: u32     = 1 << 0;
pub const FLAG_SYSTEM: u32     = 1 << 1;
pub const FLAG_DELETED: u32    = 1 << 2;
pub const FLAG_CONTIGUOUS: u32 = 1 << 3;
pub const FLAG_BOOTABLE: u32   = 1 << 4;

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum DirError {
    #[error("I/O error: {0}")]
    Io(String),

    #[error("Filename exceeds {FEP_MAX_FILENAME_LEN} characters: '{0}'")]
    FilenameTooLong(String),

    #[error("Filetype exceeds {FEP_MAX_FILETYPE_LEN} characters: '{0}'")]
    FiletypeTooLong(String),

    #[error("Invalid pathname syntax: '{0}'")]
    InvalidPathname(String),

    #[error("Corrupt directory record: {0}")]
    CorruptRecord(String),

    #[error("Block index {block_index} out of bounds (total {total_blocks})")]
    BlockOutOfBounds { block_index: u32, total_blocks: u32 },
}

impl From<io::Error> for DirError {
    fn from(e: io::Error) -> Self {
        DirError::Io(e.to_string())
    }
}

/// 64-byte packed on-disk directory entry descriptor (16 32-bit words).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FepDirEntry {
    /// 0x00..0x20: Filename (ASCII, max 32 chars, space/null-padded)
    pub name: [u8; 32],
    /// 0x20..0x24: Extension (ASCII, max 4 chars, space-padded)
    pub file_type: [u8; 4],
    /// 0x24..0x28: Version number (1, 2...)
    pub version: u32,
    /// 0x28..0x2C: Exact payload length in bytes
    pub length_in_bytes: u32,
    /// 0x2C..0x30: Total allocated Ivory pages
    pub length_in_pages: u32,
    /// 0x30..0x34: Master sequence number
    pub sequence_number: u32,
    /// 0x34..0x38: Creation timestamp
    pub creation_timestamp: u32,
    /// 0x38..0x3C: Attribute flags
    pub flags: u32,
    /// 0x3C..0x40: Number of extents in Data Map following this entry
    pub extent_count: u32,
}

impl FepDirEntry {
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        name_str: &str,
        type_str: &str,
        version: u32,
        length_in_bytes: u32,
        length_in_pages: u32,
        sequence_number: u32,
        creation_timestamp: u32,
        flags: u32,
        extent_count: u32,
    ) -> Result<Self, DirError> {
        let clean_name = name_str.trim().to_ascii_uppercase();
        if clean_name.len() > FEP_MAX_FILENAME_LEN {
            return Err(DirError::FilenameTooLong(name_str.to_string()));
        }
        let clean_type = type_str.trim().to_ascii_uppercase();
        if clean_type.len() > FEP_MAX_FILETYPE_LEN {
            return Err(DirError::FiletypeTooLong(type_str.to_string()));
        }

        let mut name_bytes = [0u8; 32];
        name_bytes[..clean_name.len()].copy_from_slice(clean_name.as_bytes());

        let mut type_bytes = [b' '; 4];
        type_bytes[..clean_type.len()].copy_from_slice(clean_type.as_bytes());

        Ok(Self {
            name: name_bytes,
            file_type: type_bytes,
            version,
            length_in_bytes,
            length_in_pages,
            sequence_number,
            creation_timestamp,
            flags,
            extent_count,
        })
    }

    pub fn name_str(&self) -> String {
        let end = self.name.iter().position(|&b| b == 0 || b == b' ').unwrap_or(32);
        String::from_utf8_lossy(&self.name[..end]).to_string()
    }

    pub fn type_str(&self) -> String {
        let end = self.file_type.iter().position(|&b| b == 0 || b == b' ').unwrap_or(4);
        String::from_utf8_lossy(&self.file_type[..end]).to_string()
    }

    pub fn is_locked(&self) -> bool { (self.flags & FLAG_LOCKED) != 0 }
    pub fn is_system(&self) -> bool { (self.flags & FLAG_SYSTEM) != 0 }
    pub fn is_deleted(&self) -> bool { (self.flags & FLAG_DELETED) != 0 }
    pub fn is_contiguous(&self) -> bool { (self.flags & FLAG_CONTIGUOUS) != 0 }
    pub fn is_bootable(&self) -> bool { (self.flags & FLAG_BOOTABLE) != 0 }

    pub fn pathname(&self) -> String {
        format!(">{}.{}.{}", self.name_str(), self.type_str(), self.version)
    }

    pub fn matches_path(&self, path: &str) -> bool {
        let clean = path.trim().trim_start_matches("FEP0:").trim_start_matches('>').to_ascii_uppercase();
        let parts: Vec<&str> = clean.split('.').collect();
        if parts.is_empty() {
            return false;
        }

        let name_match = self.name_str() == parts[0];
        if !name_match {
            return false;
        }

        if parts.len() > 1 && !parts[1].is_empty()
            && self.type_str() != parts[1] {
                return false;
            }

        if parts.len() > 2 && !parts[2].is_empty() {
            if let Ok(ver) = parts[2].parse::<u32>() {
                if self.version != ver {
                    return false;
                }
            }
        }

        true
    }

    pub fn to_bytes(&self) -> [u8; FEP_DIR_ENTRY_SIZE] {
        let mut buf = [0u8; FEP_DIR_ENTRY_SIZE];
        buf[0..32].copy_from_slice(&self.name);
        buf[32..36].copy_from_slice(&self.file_type);
        buf[36..40].copy_from_slice(&self.version.to_le_bytes());
        buf[40..44].copy_from_slice(&self.length_in_bytes.to_le_bytes());
        buf[44..48].copy_from_slice(&self.length_in_pages.to_le_bytes());
        buf[48..52].copy_from_slice(&self.sequence_number.to_le_bytes());
        buf[52..56].copy_from_slice(&self.creation_timestamp.to_le_bytes());
        buf[56..60].copy_from_slice(&self.flags.to_le_bytes());
        buf[60..64].copy_from_slice(&self.extent_count.to_le_bytes());
        buf
    }

    pub fn from_bytes(buf: &[u8; FEP_DIR_ENTRY_SIZE]) -> Self {
        let mut name = [0u8; 32];
        name.copy_from_slice(&buf[0..32]);
        let mut file_type = [0u8; 4];
        file_type.copy_from_slice(&buf[32..36]);
        let version = u32::from_le_bytes(buf[36..40].try_into().unwrap());
        let length_in_bytes = u32::from_le_bytes(buf[40..44].try_into().unwrap());
        let length_in_pages = u32::from_le_bytes(buf[44..48].try_into().unwrap());
        let sequence_number = u32::from_le_bytes(buf[48..52].try_into().unwrap());
        let creation_timestamp = u32::from_le_bytes(buf[52..56].try_into().unwrap());
        let flags = u32::from_le_bytes(buf[56..60].try_into().unwrap());
        let extent_count = u32::from_le_bytes(buf[60..64].try_into().unwrap());

        Self {
            name,
            file_type,
            version,
            length_in_bytes,
            length_in_pages,
            sequence_number,
            creation_timestamp,
            flags,
            extent_count,
        }
    }
}

/// 8-byte packed on-disk extent descriptor.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DataMapExtent {
    pub n_blocks: u32,
    pub start_dpn: u32,
}

impl DataMapExtent {
    pub fn new(n_blocks: u32, start_dpn: u32) -> Self {
        Self {
            n_blocks,
            start_dpn,
        }
    }

    pub fn to_bytes(&self) -> [u8; FEP_EXTENT_SIZE] {
        let mut buf = [0u8; FEP_EXTENT_SIZE];
        buf[0..4].copy_from_slice(&self.n_blocks.to_le_bytes());
        buf[4..8].copy_from_slice(&self.start_dpn.to_le_bytes());
        buf
    }

    pub fn from_bytes(bytes: &[u8; FEP_EXTENT_SIZE]) -> Self {
        let n_blocks = u32::from_le_bytes(bytes[0..4].try_into().unwrap());
        let start_dpn = u32::from_le_bytes(bytes[4..8].try_into().unwrap());
        Self::new(n_blocks, start_dpn)
    }
}

/// In-memory representation of an active directory file record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FepFileEntry {
    pub header: FepDirEntry,
    pub extents: Vec<DataMapExtent>,
}

impl FepFileEntry {
    pub fn new(header: FepDirEntry, extents: Vec<DataMapExtent>) -> Self {
        let mut entry = Self { header, extents };
        entry.header.extent_count = entry.extents.len() as u32;
        entry
    }

    pub fn name_str(&self) -> String { self.header.name_str() }
    pub fn type_str(&self) -> String { self.header.type_str() }
    pub fn version(&self) -> u32 { self.header.version }
    pub fn length_in_bytes(&self) -> u32 { self.header.length_in_bytes }
    pub fn length_in_pages(&self) -> u32 { self.header.length_in_pages }
    pub fn sequence_number(&self) -> u32 { self.header.sequence_number }
    pub fn flags(&self) -> u32 { self.header.flags }
    pub fn extents(&self) -> &[DataMapExtent] { &self.extents }
    pub fn pathname(&self) -> String { self.header.pathname() }

    pub fn matches_path(&self, path: &str) -> bool {
        self.header.matches_path(path)
    }

    pub fn block_index_to_dpn(&self, block_index: u32) -> Result<u32, DirError> {
        let mut remaining = block_index;
        for ext in &self.extents {
            if remaining < ext.n_blocks {
                return Ok(ext.start_dpn + remaining);
            }
            remaining -= ext.n_blocks;
        }
        Err(DirError::BlockOutOfBounds {
            block_index,
            total_blocks: self.header.length_in_pages,
        })
    }

    pub fn dpn_to_block_index(&self, dpn: u32) -> Option<u32> {
        let mut accumulated = 0;
        for ext in &self.extents {
            if dpn >= ext.start_dpn && dpn < ext.start_dpn + ext.n_blocks {
                return Some(accumulated + (dpn - ext.start_dpn));
            }
            accumulated += ext.n_blocks;
        }
        None
    }

    pub fn write_to<W: Write>(&self, writer: &mut W) -> io::Result<()> {
        let mut header = self.header;
        header.extent_count = self.extents.len() as u32;
        writer.write_all(&header.to_bytes())?;
        for ext in &self.extents {
            writer.write_all(&ext.to_bytes())?;
        }
        Ok(())
    }

    pub fn read_from<R: Read>(reader: &mut R) -> Result<Option<Self>, DirError> {
        let mut header_buf = [0u8; FEP_DIR_ENTRY_SIZE];
        match reader.read_exact(&mut header_buf) {
            Ok(()) => {}
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(None),
            Err(e) => return Err(DirError::Io(e.to_string())),
        }

        // Sentinel check: all-zero header indicates empty / end of entries
        if header_buf.iter().all(|&b| b == 0) {
            return Ok(None);
        }

        let header = FepDirEntry::from_bytes(&header_buf);
        let extent_count = header.extent_count as usize;
        let mut extents = Vec::with_capacity(extent_count);

        for _ in 0..extent_count {
            let mut ext_buf = [0u8; FEP_EXTENT_SIZE];
            reader.read_exact(&mut ext_buf)?;
            extents.push(DataMapExtent::from_bytes(&ext_buf));
        }

        Ok(Some(Self { header, extents }))
    }

    pub fn parse_directory_table(data: &[u8]) -> Result<Vec<Self>, DirError> {
        let mut cursor = io::Cursor::new(data);
        let mut entries = Vec::new();
        while let Some(entry) = Self::read_from(&mut cursor)? {
            entries.push(entry);
        }
        Ok(entries)
    }
}

/// Coalesce contiguous adjacent extents in a list.
pub fn coalesce_extents(extents: &mut Vec<DataMapExtent>) {
    if extents.len() <= 1 {
        return;
    }
    let mut merged: Vec<DataMapExtent> = Vec::with_capacity(extents.len());
    for ext in extents.drain(..) {
        if ext.n_blocks == 0 {
            continue;
        }
        if let Some(last) = merged.last_mut() {
            if last.start_dpn + last.n_blocks == ext.start_dpn {
                last.n_blocks += ext.n_blocks;
                continue;
            }
        }
        merged.push(ext);
    }
    *extents = merged;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_fep_dir_entry_layout() {
        let entry = FepDirEntry::new(
            "I330-KERNEL",
            "FEP",
            1,
            245095,
            195,
            100,
            123456,
            FLAG_LOCKED | FLAG_SYSTEM,
            1,
        )
        .unwrap();

        let bytes = entry.to_bytes();
        assert_eq!(bytes.len(), FEP_DIR_ENTRY_SIZE);

        let parsed = FepDirEntry::from_bytes(&bytes);
        assert_eq!(entry, parsed);
        assert_eq!(parsed.name_str(), "I330-KERNEL");
        assert_eq!(parsed.type_str(), "FEP");
        assert_eq!(parsed.pathname(), ">I330-KERNEL.FEP.1");
        assert!(parsed.matches_path(">I330-KERNEL.FEP.1"));
        assert!(parsed.matches_path("FEP0:>I330-KERNEL.FEP.1"));
        assert!(parsed.matches_path("i330-kernel"));
        assert!(!parsed.matches_path("HELLO"));
    }

    #[test]
    fn test_extent_translation() {
        let header = FepDirEntry::new(
            "TEST", "FILE", 1, 1000, 35, 10, 0, 0, 3
        ).unwrap();
        let extents = vec![
            DataMapExtent::new(10, 100),
            DataMapExtent::new(20, 200),
            DataMapExtent::new(5, 300),
        ];
        let file = FepFileEntry::new(header, extents);

        assert_eq!(file.block_index_to_dpn(0).unwrap(), 100);
        assert_eq!(file.block_index_to_dpn(9).unwrap(), 109);
        assert_eq!(file.block_index_to_dpn(10).unwrap(), 200);
        assert_eq!(file.block_index_to_dpn(29).unwrap(), 219);
        assert_eq!(file.block_index_to_dpn(30).unwrap(), 300);
        assert_eq!(file.block_index_to_dpn(34).unwrap(), 304);
        assert!(file.block_index_to_dpn(35).is_err());

        assert_eq!(file.dpn_to_block_index(100), Some(0));
        assert_eq!(file.dpn_to_block_index(109), Some(9));
        assert_eq!(file.dpn_to_block_index(200), Some(10));
        assert_eq!(file.dpn_to_block_index(219), Some(29));
        assert_eq!(file.dpn_to_block_index(300), Some(30));
        assert_eq!(file.dpn_to_block_index(304), Some(34));
        assert_eq!(file.dpn_to_block_index(99), None);
        assert_eq!(file.dpn_to_block_index(150), None);
    }

    #[test]
    fn test_coalesce_extents() {
        let mut extents = vec![
            DataMapExtent::new(5, 10),
            DataMapExtent::new(10, 15),
            DataMapExtent::new(3, 30),
            DataMapExtent::new(2, 33),
        ];
        coalesce_extents(&mut extents);
        assert_eq!(extents.len(), 2);
        assert_eq!(extents[0], DataMapExtent::new(15, 10));
        assert_eq!(extents[1], DataMapExtent::new(5, 30));
    }
}
