//! Symbolics Ivory FEP Filesystem Manager and System File Generator.

use crate::block::{
    FepBlockHeader, CHECKWORD_A, CHECKWORD_B, FEPF_MAGIC,
};
use crate::dir::{
    coalesce_extents, DataMapExtent, DirError, FepDirEntry, FepFileEntry, FEP_BLOCK_DATA_SIZE,
    FEP_PAGE_SIZE, FLAG_BOOTABLE, FLAG_CONTIGUOUS, FLAG_LOCKED, FLAG_SYSTEM,
};
use crate::geometry::{DiskGeometry, SECTOR_SIZE_1280};
use crate::label::DiskLabel;
use byteorder::{BigEndian, ByteOrder};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;
use thiserror::Error;

pub const INITIAL_SEQUENCE_NUMBER: u32 = 100;
pub const ROOT_DIR_START_DPN: u32 = 1;
pub const ROOT_DIR_LENGTH_PAGES: u32 = 8;

pub const HELLO_BOOT_TEXT: &str = "\
; HELLO.BOOT - Symbolics Ivory XL1200 Cold Setup Script\n\
Scan I330-lisp.flod\n\
Scan I330-loaders.flod\n\
Scan I330-info.flod\n\
Scan I330-debug.flod\n\
Initialize Hardware Tables\n";

pub const BOOT_BOOT_TEXT: &str = "\
; BOOT.BOOT - Genera System Boot Script\n\
Load World\n\
Start\n";

#[derive(Error, Debug)]
pub enum FsError {
    #[error("Directory error: {0}")]
    Dir(#[from] DirError),

    #[error("I/O error: {0}")]
    Io(#[from] io::Error),

    #[error("Disk full: requested {requested} pages, only {available} available")]
    DiskFull { requested: u32, available: u32 },

    #[error("File already exists: '{0}'")]
    FileAlreadyExists(String),

    #[error("File not found: '{0}'")]
    FileNotFound(String),

    #[error("File is locked: '{0}'")]
    FileLocked(String),

    #[error("Corrupt block at DPN {dpn}: {reason}")]
    CorruptBlock { dpn: u32, reason: String },

    #[error("Filesystem integrity error: {0}")]
    Integrity(String),
}

/// Free pages allocation bitmap manager.
#[derive(Clone, Debug)]
pub struct FreePagesBitmap {
    pub total_pages: u32,
    pub bits: Vec<u8>,
}

impl FreePagesBitmap {
    pub fn new(total_pages: u32) -> Self {
        let num_bytes = total_pages.div_ceil(8) as usize;
        Self {
            total_pages,
            bits: vec![0u8; num_bytes],
        }
    }

    pub fn from_bytes(total_pages: u32, bytes: &[u8]) -> Self {
        let num_bytes = total_pages.div_ceil(8) as usize;
        let mut bits = vec![0u8; num_bytes];
        let copy_len = std::cmp::min(num_bytes, bytes.len());
        bits[..copy_len].copy_from_slice(&bytes[..copy_len]);
        Self { total_pages, bits }
    }

    pub fn is_allocated(&self, dpn: u32) -> bool {
        if dpn >= self.total_pages {
            return true;
        }
        let byte_idx = (dpn / 8) as usize;
        let bit_mask = 1u8 << (dpn % 8);
        (self.bits[byte_idx] & bit_mask) != 0
    }

    pub fn set_allocated(&mut self, dpn: u32, allocated: bool) {
        if dpn >= self.total_pages {
            return;
        }
        let byte_idx = (dpn / 8) as usize;
        let bit_mask = 1u8 << (dpn % 8);
        if allocated {
            self.bits[byte_idx] |= bit_mask;
        } else {
            self.bits[byte_idx] &= !bit_mask;
        }
    }

    /// Allocate a contiguous run of `n_blocks`.
    pub fn allocate_contiguous(&mut self, n_blocks: u32) -> Result<DataMapExtent, FsError> {
        let mut count = 0;
        let mut start = 0;
        for dpn in 0..self.total_pages {
            if !self.is_allocated(dpn) {
                if count == 0 {
                    start = dpn;
                }
                count += 1;
                if count == n_blocks {
                    for i in start..start + n_blocks {
                        self.set_allocated(i, true);
                    }
                    return Ok(DataMapExtent::new(n_blocks, start));
                }
            } else {
                count = 0;
            }
        }
        Err(FsError::DiskFull {
            requested: n_blocks,
            available: self.count_free_pages(),
        })
    }

    /// Allocate `n_blocks`, preferring contiguous run but falling back to multiple extents.
    pub fn allocate_extents(&mut self, n_blocks: u32) -> Result<Vec<DataMapExtent>, FsError> {
        if self.count_free_pages() < n_blocks {
            return Err(FsError::DiskFull {
                requested: n_blocks,
                available: self.count_free_pages(),
            });
        }

        // Try contiguous first
        if let Ok(ext) = self.allocate_contiguous(n_blocks) {
            return Ok(vec![ext]);
        }

        // Fragmented allocation
        let mut extents = Vec::new();
        let mut remaining = n_blocks;
        let mut cur_start = None;
        let mut cur_count = 0;

        for dpn in 0..self.total_pages {
            if remaining == 0 {
                break;
            }
            if !self.is_allocated(dpn) {
                if cur_start.is_none() {
                    cur_start = Some(dpn);
                    cur_count = 0;
                }
                cur_count += 1;
                remaining -= 1;
            } else if let Some(start) = cur_start {
                extents.push(DataMapExtent::new(cur_count, start));
                cur_start = None;
                cur_count = 0;
            }
        }

        if let Some(start) = cur_start {
            extents.push(DataMapExtent::new(cur_count, start));
        }

        for ext in &extents {
            for i in ext.start_dpn..ext.start_dpn + ext.n_blocks {
                self.set_allocated(i, true);
            }
        }

        coalesce_extents(&mut extents);
        Ok(extents)
    }

    pub fn free_extent(&mut self, ext: &DataMapExtent) {
        for dpn in ext.start_dpn..ext.start_dpn + ext.n_blocks {
            self.set_allocated(dpn, false);
        }
    }

    pub fn count_free_pages(&self) -> u32 {
        let mut free = 0;
        for dpn in 0..self.total_pages {
            if !self.is_allocated(dpn) {
                free += 1;
            }
        }
        free
    }
}

/// FEP Filesystem Volume Controller.
pub struct FepFilesystem<T> {
    device: T,
    label: DiskLabel,
    free_pages: FreePagesBitmap,
    next_sequence_number: u32,
    entries: Vec<FepFileEntry>,
}

impl FepFilesystem<File> {
    /// Create and format a brand new disk image file.
    pub fn format_new_image<P: AsRef<Path>>(
        path: P,
        size_mb: u64,
        pack_name: &str,
        sector_size: u32,
    ) -> Result<Self, FsError> {
        let geom = DiskGeometry::from_size_mb(size_mb, sector_size)
            .map_err(|e| FsError::Integrity(e.to_string()))?;

        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(true)
            .open(path)?;

        // Pre-allocate the entire image with zeroes
        file.set_len(geom.total_bytes())?;

        Self::format(file, geom, pack_name)
    }

    /// Open an existing disk image file and load its filesystem.
    pub fn open<P: AsRef<Path>>(path: P) -> Result<Self, FsError> {
        let file = OpenOptions::new().read(true).write(true).open(path)?;
        Self::load(file)
    }
}

impl<T: Read + Write + Seek> FepFilesystem<T> {
    /// Format a blank storage device with canonical FEP structures and system files.
    pub fn format(
        device: T,
        geometry: DiskGeometry,
        pack_name: &str,
    ) -> Result<Self, FsError> {
        let total_pages = geometry.total_pages();
        let mut free_pages = FreePagesBitmap::new(total_pages);
        // Reserve Block 0 (DiskLabel)
        free_pages.set_allocated(0, true);

        // 1. Allocate Root Directory (DPN 1..8)
        let root_dir_ext = free_pages.allocate_contiguous(ROOT_DIR_LENGTH_PAGES)?;

        // 2. Allocate >FREE-PAGES.FEP.1
        let free_pages_payload_size = free_pages.bits.len();
        let free_pages_blocks = (free_pages_payload_size.div_ceil(FEP_BLOCK_DATA_SIZE)) as u32;
        let free_pages_ext = free_pages.allocate_contiguous(free_pages_blocks)?;

        // 3. Allocate >BAD-BLOCKS.FEP.1 (2 pages)
        let bad_blocks_ext = free_pages.allocate_contiguous(2)?;

        // 4. Allocate >SEQUENCE-NUMBER.FEP.1 (1 page)
        let seq_num_ext = free_pages.allocate_contiguous(1)?;

        // 5. Allocate >HELLO.BOOT.1 (1 page)
        let hello_ext = free_pages.allocate_contiguous(1)?;

        // 6. Allocate >BOOT.BOOT.1 (1 page)
        let boot_ext = free_pages.allocate_contiguous(1)?;

        // Initialize DiskLabel
        let mut label = DiskLabel::new(&geometry, pack_name)
            .map_err(|e| FsError::Integrity(e.to_string()))?;
        label.root_dir_start_dpn = root_dir_ext.start_dpn;
        label.root_dir_length = root_dir_ext.n_blocks;
        label.free_pages_start_dpn = free_pages_ext.start_dpn;
        label.bad_blocks_start_dpn = bad_blocks_ext.start_dpn;
        label.seq_num_start_dpn = seq_num_ext.start_dpn;

        // Construct System File Entries
        let mut entries = Vec::new();

        // Entry 0: >ROOT-DIRECTORY.DIR.1
        let root_dir_entry = FepFileEntry::new(
            FepDirEntry::new(
                "ROOT-DIRECTORY",
                "DIR",
                1,
                ROOT_DIR_LENGTH_PAGES * FEP_PAGE_SIZE as u32,
                ROOT_DIR_LENGTH_PAGES,
                1,
                label.creation_timestamp,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![root_dir_ext],
        );
        entries.push(root_dir_entry);

        // Entry 1: >FREE-PAGES.FEP.1
        let free_entry = FepFileEntry::new(
            FepDirEntry::new(
                "FREE-PAGES",
                "FEP",
                1,
                free_pages_payload_size as u32,
                free_pages_blocks,
                2,
                label.creation_timestamp,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![free_pages_ext],
        );
        entries.push(free_entry);

        // Entry 2: >BAD-BLOCKS.FEP.1
        let bad_entry = FepFileEntry::new(
            FepDirEntry::new(
                "BAD-BLOCKS",
                "FEP",
                1,
                32,
                2,
                3,
                label.creation_timestamp,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![bad_blocks_ext],
        );
        entries.push(bad_entry);

        // Entry 3: >SEQUENCE-NUMBER.FEP.1
        let seq_entry = FepFileEntry::new(
            FepDirEntry::new(
                "SEQUENCE-NUMBER",
                "FEP",
                1,
                32,
                1,
                4,
                label.creation_timestamp,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![seq_num_ext],
        );
        entries.push(seq_entry);

        // Entry 4: >HELLO.BOOT.1
        let hello_bytes = HELLO_BOOT_TEXT.as_bytes();
        let hello_entry = FepFileEntry::new(
            FepDirEntry::new(
                "HELLO",
                "BOOT",
                1,
                hello_bytes.len() as u32,
                1,
                5,
                label.creation_timestamp,
                FLAG_BOOTABLE | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![hello_ext],
        );
        entries.push(hello_entry);

        // Entry 5: >BOOT.BOOT.1
        let boot_bytes = BOOT_BOOT_TEXT.as_bytes();
        let boot_entry = FepFileEntry::new(
            FepDirEntry::new(
                "BOOT",
                "BOOT",
                1,
                boot_bytes.len() as u32,
                1,
                6,
                label.creation_timestamp,
                FLAG_BOOTABLE | FLAG_CONTIGUOUS,
                1,
            )?,
            vec![boot_ext],
        );
        entries.push(boot_entry);

        let mut fs = Self {
            device,
            label,
            free_pages,
            next_sequence_number: INITIAL_SEQUENCE_NUMBER,
            entries,
        };

        fs.flush_system_files()?;
        Ok(fs)
    }

    /// Load and inspect an existing FEP filesystem from a storage device.
    pub fn load(mut device: T) -> Result<Self, FsError> {
        // 1. Read Block 0: DiskLabel
        device.seek(SeekFrom::Start(0))?;
        let label = DiskLabel::read_from(&mut device)
            .map_err(|e| FsError::Integrity(format!("Invalid disk label: {e}")))?;

        // 2. Read Root Directory
        let root_dir_offset = (label.root_dir_start_dpn as u64) * (SECTOR_SIZE_1280 as u64);
        device.seek(SeekFrom::Start(root_dir_offset))?;
        let mut dir_raw_pages = vec![0u8; (label.root_dir_length as usize) * FEP_PAGE_SIZE];
        device.read_exact(&mut dir_raw_pages)?;

        // Extract payload across root directory blocks
        let mut dir_payload = Vec::with_capacity((label.root_dir_length as usize) * FEP_BLOCK_DATA_SIZE);
        for i in 0..label.root_dir_length as usize {
            let start = i * FEP_PAGE_SIZE;
            let blk_bytes = &dir_raw_pages[start..start + FEP_PAGE_SIZE];
            let hdr = FepBlockHeader::from_bytes(&blk_bytes[0..20])
                .map_err(|e| FsError::CorruptBlock {
                    dpn: label.root_dir_start_dpn + i as u32,
                    reason: format!("Corrupt root directory block header: {e}"),
                })?;
            hdr.validate().map_err(|e| FsError::CorruptBlock {
                dpn: label.root_dir_start_dpn + i as u32,
                reason: format!("Invalid block checkwords in directory: {e}"),
            })?;
            dir_payload.extend_from_slice(&blk_bytes[20..FEP_PAGE_SIZE]);
        }

        let entries = FepFileEntry::parse_directory_table(&dir_payload)?;

        // 3. Reconstruct FreePagesBitmap
        let free_pages_entry = entries
            .iter()
            .find(|e| e.name_str() == "FREE-PAGES")
            .ok_or_else(|| FsError::Integrity("Missing >FREE-PAGES system file".to_string()))?;
        let free_pages_extents = free_pages_entry.extents().to_vec();
        let free_pages_bytes_len = free_pages_entry.length_in_bytes() as usize;

        let mut fs_temp = Self {
            device,
            label,
            free_pages: FreePagesBitmap::new(0),
            next_sequence_number: INITIAL_SEQUENCE_NUMBER,
            entries,
        };

        let free_pages_bytes = fs_temp.read_file_blocks(
            &free_pages_extents,
            free_pages_bytes_len,
        )?;
        let free_pages = FreePagesBitmap::from_bytes(fs_temp.label.total_pages, &free_pages_bytes);

        // 4. Find max sequence number to set next_sequence_number
        let mut max_seq = INITIAL_SEQUENCE_NUMBER;
        for entry in &fs_temp.entries {
            if entry.sequence_number() >= max_seq {
                max_seq = entry.sequence_number() + 1;
            }
        }

        fs_temp.free_pages = free_pages;
        fs_temp.next_sequence_number = max_seq;

        Ok(fs_temp)
    }

    pub fn into_inner(self) -> T {
        self.device
    }

    pub fn entries_mut(&mut self) -> &mut Vec<FepFileEntry> {
        &mut self.entries
    }

    pub fn label(&self) -> &DiskLabel {
        &self.label
    }

    pub fn label_mut(&mut self) -> &mut DiskLabel {
        &mut self.label
    }

    pub fn geometry(&self) -> DiskGeometry {
        self.label.geometry()
    }

    pub fn list_files(&self) -> Result<&[FepFileEntry], FsError> {
        Ok(&self.entries)
    }

    pub fn find_file(&self, path: &str) -> Option<&FepFileEntry> {
        self.entries.iter().find(|e| e.matches_path(path))
    }

    /// Create a new file, allocating blocks and appending to directory.
    pub fn create_file(
        &mut self,
        name: &str,
        file_type: &str,
        data: &[u8],
        flags: u32,
    ) -> Result<FepFileEntry, FsError> {
        let clean_name = name.trim().to_ascii_uppercase();
        let clean_type = file_type.trim().to_ascii_uppercase();

        for entry in &self.entries {
            if entry.name_str() == clean_name && entry.type_str() == clean_type {
                return Err(FsError::FileAlreadyExists(format!("{clean_name}.{clean_type}")));
            }
        }

        let length_in_bytes = data.len() as u32;
        let mut length_in_pages = (data.len().div_ceil(FEP_BLOCK_DATA_SIZE)) as u32;
        if length_in_pages == 0 {
            length_in_pages = 1;
        }

        let extents = self.free_pages.allocate_extents(length_in_pages)?;
        let seq_num = self.next_sequence_number;
        self.next_sequence_number += 1;

        let now_ut = DiskLabel::unix_to_universal_time(
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_secs())
                .unwrap_or(0),
        );

        let header = FepDirEntry::new(
            &clean_name,
            &clean_type,
            1,
            length_in_bytes,
            length_in_pages,
            seq_num,
            now_ut,
            flags,
            extents.len() as u32,
        )?;

        let file_entry = FepFileEntry::new(header, extents.clone());

        // Write file blocks with headers and checkwords
        self.write_file_blocks(&extents, seq_num, data)?;

        self.entries.push(file_entry.clone());
        self.flush_system_files()?;

        Ok(file_entry)
    }

    /// Read raw data payload of an active file.
    pub fn read_file_data(&mut self, entry: &FepFileEntry) -> Result<Vec<u8>, FsError> {
        self.read_file_blocks(entry.extents(), entry.length_in_bytes() as usize)
    }

    /// Read raw data payload of an active file by pathname.
    pub fn read_file_by_name(&mut self, path: &str) -> Result<Vec<u8>, FsError> {
        let entry = self
            .find_file(path)
            .cloned()
            .ok_or_else(|| FsError::FileNotFound(path.to_string()))?;
        self.read_file_data(&entry)
    }

    /// Update default boot kernel in DiskLabel.
    pub fn set_default_kernel_path(&mut self, kernel_path: &str) -> Result<(), FsError> {
        self.label
            .set_kernel_path(kernel_path)
            .map_err(|e| FsError::Integrity(e.to_string()))?;
        self.flush_label()?;
        Ok(())
    }

    /// Write payload data into allocated blocks, framing each with a valid FepBlockHeader.
    pub fn write_file_blocks(
        &mut self,
        extents: &[DataMapExtent],
        sequence_number: u32,
        data: &[u8],
    ) -> Result<(), FsError> {
        let total_pages: u32 = extents.iter().map(|e| e.n_blocks).sum();
        let dummy_file = FepFileEntry {
            header: FepDirEntry::new("TMP", "TMP", 1, 0, total_pages, sequence_number, 0, 0, extents.len() as u32)?,
            extents: extents.to_vec(),
        };

        for block_idx in 0..total_pages {
            let dpn = dummy_file.block_index_to_dpn(block_idx)?;
            let mut page_buf = [0u8; FEP_PAGE_SIZE];

            // 20-byte Header (Big-Endian)
            page_buf[0..4].copy_from_slice(&FEPF_MAGIC);
            BigEndian::write_u32(&mut page_buf[4..8], sequence_number);
            BigEndian::write_u32(&mut page_buf[8..12], block_idx);
            BigEndian::write_u32(&mut page_buf[12..16], CHECKWORD_A);
            BigEndian::write_u32(&mut page_buf[16..20], CHECKWORD_B);

            // Payload chunk (up to 1,260 bytes)
            let start = (block_idx as usize) * FEP_BLOCK_DATA_SIZE;
            if start < data.len() {
                let end = std::cmp::min(start + FEP_BLOCK_DATA_SIZE, data.len());
                page_buf[20..20 + (end - start)].copy_from_slice(&data[start..end]);
            }

            self.device
                .seek(SeekFrom::Start((dpn as u64) * (FEP_PAGE_SIZE as u64)))?;
            self.device.write_all(&page_buf)?;
        }
        Ok(())
    }

    /// Read file blocks, validating headers, and reassemble payload bytes.
    pub fn read_file_blocks(
        &mut self,
        extents: &[DataMapExtent],
        total_bytes: usize,
    ) -> Result<Vec<u8>, FsError> {
        let total_pages: u32 = extents.iter().map(|e| e.n_blocks).sum();
        let dummy_file = FepFileEntry {
            header: FepDirEntry::new("TMP", "TMP", 1, total_bytes as u32, total_pages, 0, 0, 0, extents.len() as u32)?,
            extents: extents.to_vec(),
        };

        let mut out = Vec::with_capacity(total_bytes);
        for block_idx in 0..total_pages {
            let dpn = dummy_file.block_index_to_dpn(block_idx)?;
            let mut page_buf = [0u8; FEP_PAGE_SIZE];
            self.device
                .seek(SeekFrom::Start((dpn as u64) * (FEP_PAGE_SIZE as u64)))?;
            self.device.read_exact(&mut page_buf)?;

            let hdr = FepBlockHeader::from_bytes(&page_buf[0..20])
                .map_err(|e| FsError::CorruptBlock {
                    dpn,
                    reason: format!("Block header error: {e}"),
                })?;
            hdr.validate().map_err(|e| FsError::CorruptBlock {
                dpn,
                reason: format!("Checkword validation failed: {e}"),
            })?;

            let remaining = total_bytes.saturating_sub(out.len());
            let take = std::cmp::min(FEP_BLOCK_DATA_SIZE, remaining);
            out.extend_from_slice(&page_buf[20..20 + take]);
        }

        Ok(out)
    }

    /// Flush DiskLabel (Block 0) to disk.
    pub fn flush_label(&mut self) -> Result<(), FsError> {
        self.device.seek(SeekFrom::Start(0))?;
        self.label
            .write_to(&mut self.device)
            .map_err(|e| FsError::Integrity(e.to_string()))?;
        self.device.flush()?;
        Ok(())
    }

    /// Flush in-memory directory, bitmap, sequence number, and boot scripts to disk.
    pub fn flush_system_files(&mut self) -> Result<(), FsError> {
        // 1. Serialize directory entries
        let mut dir_bytes = Vec::new();
        for entry in &self.entries {
            entry.write_to(&mut dir_bytes)?;
        }
        let root_dir_ext = self.entries[0].extents.clone();
        self.write_file_blocks(&root_dir_ext, 1, &dir_bytes)?;

        // 2. Write >FREE-PAGES.FEP.1
        let free_ext = self.entries[1].extents.clone();
        let free_bits = self.free_pages.bits.clone();
        self.write_file_blocks(&free_ext, 2, &free_bits)?;

        // 3. Write >BAD-BLOCKS.FEP.1
        let mut bad_blocks_payload = [0u8; 32];
        bad_blocks_payload[0..4].copy_from_slice(b"BADB");
        let bad_ext = self.entries[2].extents.clone();
        self.write_file_blocks(&bad_ext, 3, &bad_blocks_payload)?;

        // 4. Write >SEQUENCE-NUMBER.FEP.1
        let mut seq_payload = [0u8; 32];
        seq_payload[0..4].copy_from_slice(b"SEQN");
        BigEndian::write_u32(&mut seq_payload[4..8], self.next_sequence_number);
        BigEndian::write_u32(&mut seq_payload[8..12], self.label.modification_timestamp);
        let seq_ext = self.entries[3].extents.clone();
        self.write_file_blocks(&seq_ext, 4, &seq_payload)?;

        // 5. Write >HELLO.BOOT.1
        let hello_ext = self.entries[4].extents.clone();
        self.write_file_blocks(&hello_ext, 5, HELLO_BOOT_TEXT.as_bytes())?;

        // 6. Write >BOOT.BOOT.1
        let boot_ext = self.entries[5].extents.clone();
        self.write_file_blocks(&boot_ext, 6, BOOT_BOOT_TEXT.as_bytes())?;

        // 7. Flush DiskLabel
        self.flush_label()?;

        Ok(())
    }

    pub fn flush(&mut self) -> Result<(), FsError> {
        self.flush_system_files()?;
        self.device.flush()?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_format_and_load_in_memory() {
        // In memory test with a 10 MB simulated disk to be fast
        let geom10 = DiskGeometry::from_size_mb(10, 1280).unwrap();
        let buffer = vec![0u8; (geom10.total_pages() as usize) * 1280];
        let cursor = io::Cursor::new(buffer);

        let mut fs = FepFilesystem::format(cursor, geom10, "TESTPACK").unwrap();
        assert_eq!(fs.entries.len(), 6);
        assert_eq!(fs.entries[0].name_str(), "ROOT-DIRECTORY");
        assert_eq!(fs.entries[1].name_str(), "FREE-PAGES");
        assert_eq!(fs.entries[4].name_str(), "HELLO");
        assert_eq!(fs.entries[5].name_str(), "BOOT");

        // Verify reading hello.boot
        let hello_data = fs.read_file_by_name(">HELLO.BOOT.1").unwrap();
        assert_eq!(String::from_utf8_lossy(&hello_data), HELLO_BOOT_TEXT);

        // Add a new file
        let sample_payload = b"Symbolics Genera 8.3 FEP Disk Payload Test Data";
        let new_file = fs.create_file("SAMPLE", "TEXT", sample_payload, 0).unwrap();
        assert_eq!(new_file.name_str(), "SAMPLE");
        assert_eq!(new_file.type_str(), "TEXT");
        assert_eq!(fs.entries.len(), 7);

        let read_back = fs.read_file_data(&new_file).unwrap();
        assert_eq!(&read_back, sample_payload);

        // Re-load filesystem from cursor
        let cursor_reloaded = fs.device;
        let mut reloaded_fs = FepFilesystem::load(cursor_reloaded).unwrap();
        assert_eq!(reloaded_fs.entries.len(), 7);
        let reloaded_data = reloaded_fs.read_file_by_name(">SAMPLE.TEXT.1").unwrap();
        assert_eq!(&reloaded_data, sample_payload);
    }
}
