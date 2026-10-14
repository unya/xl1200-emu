//! Authentic Symbolics Ivory FEP Filesystem (FEPFS) driver and tooling.
//!
//! Directly mirrors the canonical C implementation from Sun-UX embedding support software
//! (`genera-original/sun/sun-ux-support/src/fepfs.c` and `fepfs.h`).
//!
//! # On-Disk Invariants:
//! - Sector / Page size is **1,280 bytes** (320 32-bit words, or 256 40-bit tagged words).
//! - Integers are stored in big-endian 32-bit format.
//! - String character fields are stored in 32-bit words with little-endian byte ordering (`i ^ 3` XOR-3 swap).
//! - The first 64 blocks (DPN 0..63) contain 64 identical copies of the `LABL` disk label.
//! - Word 53 of `LABL` contains `fep_dpn`, pointing directly to the bootable FEP kernel file header (`FEPF`).

use byteorder::{BigEndian, ByteOrder};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;
use thiserror::Error;

pub const FEP_BLOCK_SIZE: usize = 1280;
pub const FEP_BLOCK_WORDS32: usize = 320;
pub const FEP_BLOCK_WORDS40: usize = 256;
pub const LABL_COPIES: usize = 64;

pub const LABL_MAGIC: [u8; 4] = *b"LABL";
pub const LABL_MAGIC_SWAPPED: [u8; 4] = *b"LBAL";

pub const FEPD_MAGIC: [u8; 4] = *b"FEPD";
pub const FEPD_MAGIC_SWAPPED: [u8; 4] = *b"DPEF";

pub const FEPF_MAGIC: [u8; 4] = *b"FEPF";
pub const FEPF_MAGIC_SWAPPED: [u8; 4] = *b"FPEF";

pub const FEPP_MAGIC: [u8; 4] = *b"FEPP";
pub const FEPP_MAGIC_SWAPPED: [u8; 4] = *b"PPEF";

pub const CURRENT_FEPH_HEADER_VERSION: u32 = 1;
pub const CURRENT_LABL_HEADER_VERSION: u32 = 2;
pub const CURRENT_FEPD_HEADER_VERSION: u32 = 1;

pub const FLAG_DIRECTORY: u32 = 1 << 0;
pub const FLAG_READ_ONLY: u32 = 1 << 1;
pub const FLAG_FIXED: u32 = 1 << 2;
pub const FLAG_DELETED: u32 = 1 << 3;

/// Universal Time constant: seconds between 1900-01-01 and 1970-01-01.
pub const UNIVERSAL_TIME_OFFSET: u64 = 2_208_988_800;

#[derive(Error, Debug)]
pub enum FepfsError {
    #[error("I/O error: {0}")]
    Io(#[from] io::Error),

    #[error("Invalid block magic at DPN {dpn}: expected '{expected}', found '{actual}'")]
    InvalidBlockMagic {
        dpn: u32,
        expected: String,
        actual: String,
    },

    #[error("FEPFS disk label not found on image")]
    LabelNotFound,

    #[error("File not found: '{0}'")]
    FileNotFound(String),

    #[error("Directory full: cannot add entry")]
    DirectoryFull,

    #[error("Disk full: cannot allocate {requested} blocks")]
    DiskFull { requested: u32 },

    #[error("Invalid partition offset: {0}")]
    InvalidOffset(u64),

    #[error("FEPFS corruption: {0}")]
    Corrupt(String),
}

/// Read a null-terminated C string stored with little-endian XOR-3 character packing.
pub fn read_character_field(field: &[u8]) -> String {
    let mut chars = Vec::new();
    for i in 0..field.len() {
        let b = field[i ^ 3];
        if b == 0 {
            break;
        }
        chars.push(b);
    }
    String::from_utf8_lossy(&chars).to_string()
}

/// Write a string into a buffer using little-endian XOR-3 character packing and null padding.
pub fn write_character_field(field: &mut [u8], value: &str) {
    let val_bytes = value.as_bytes();
    let mut written = 0;
    for (i, &b) in val_bytes.iter().enumerate() {
        if i >= field.len() {
            break;
        }
        field[i ^ 3] = b;
        written += 1;
    }
    for i in written..field.len() {
        field[i ^ 3] = 0;
    }
}

/// Translate Genera characters (newlines, carriage returns, rubouts) to Unix ASCII.
pub fn translate_genera_to_unix(buf: &mut [u8]) {
    for b in buf.iter_mut() {
        *b = match *b {
            0o210 => 0o010, // Backspace
            0o211 => 0o011, // Tab
            0o215 => 0o012, // Return -> Line Feed (\n)
            0o212 => 0o015, // Line -> Carriage Return (\r)
            0o207 => 0o177, // Rubout -> DEL
            0o214 => 0o014, // Page / Form Feed
            other => other,
        };
    }
}

/// Translate Unix ASCII characters to Genera character set.
pub fn translate_unix_to_genera(buf: &mut [u8]) {
    for b in buf.iter_mut() {
        *b = match *b {
            0o010 => 0o210,
            0o011 => 0o211,
            0o012 => 0o215, // \n -> Return
            0o015 => 0o212, // \r -> Line
            0o177 => 0o207,
            0o014 => 0o214,
            other => other,
        };
    }
}

/// Swap bytes of 32-bit words in-place across a byte buffer.
pub fn bswap32_slice(buf: &mut [u8]) {
    for chunk in buf.chunks_exact_mut(4) {
        chunk.reverse();
    }
}

/// In-memory representation of an authentic FEPFS `LABL` block.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LablBlock {
    pub header_version: u32,
    pub npages: u32,
    pub timestamp: u32,
    pub sequence_number: u32,
    pub ncylinders: u32,
    pub nheads: u32,
    pub npages_per_track: u32,
    pub creation_date: u32,
    pub author: String,
    pub pack_name: String,
    pub comment: String,
    pub root_directory_dpn: u32,
    pub pack_id: u32,
    pub fast_mode: u32,
    pub disk_type: u32,
    pub diagnostic_dpn: u32,
    pub fep_dpn: u32,
}

impl LablBlock {
    /// Return the raw DPN of the bootable FEP kernel masked of any high tag/device bits.
    pub fn kernel_dpn(&self) -> u32 {
        self.fep_dpn & 0x07FF_FFFF
    }

    pub fn parse(buf: &[u8]) -> Result<Self, FepfsError> {
        if buf.len() < FEP_BLOCK_SIZE {
            return Err(FepfsError::Corrupt("Buffer smaller than 1280 bytes".to_string()));
        }
        let id_str = read_character_field(&buf[0..4]);
        if id_str != "LABL" && &buf[0..4] != b"LBAL" && &buf[0..4] != b"LABL" {
            return Err(FepfsError::InvalidBlockMagic {
                dpn: 0,
                expected: "LABL".to_string(),
                actual: id_str,
            });
        }

        Ok(Self {
            header_version: BigEndian::read_u32(&buf[4..8]),
            npages: BigEndian::read_u32(&buf[8..12]),
            timestamp: BigEndian::read_u32(&buf[12..16]),
            sequence_number: BigEndian::read_u32(&buf[16..20]),
            ncylinders: BigEndian::read_u32(&buf[20..24]),
            nheads: BigEndian::read_u32(&buf[24..28]),
            npages_per_track: BigEndian::read_u32(&buf[28..32]),
            creation_date: BigEndian::read_u32(&buf[32..36]),
            author: read_character_field(&buf[36..64]),
            pack_name: read_character_field(&buf[64..96]),
            comment: read_character_field(&buf[96..192]),
            root_directory_dpn: BigEndian::read_u32(&buf[192..196]),
            pack_id: BigEndian::read_u32(&buf[196..200]),
            fast_mode: BigEndian::read_u32(&buf[200..204]),
            disk_type: BigEndian::read_u32(&buf[204..208]),
            diagnostic_dpn: BigEndian::read_u32(&buf[208..212]),
            fep_dpn: BigEndian::read_u32(&buf[212..216]),
        })
    }

    pub fn write_to(&self, buf: &mut [u8]) {
        buf.fill(0);
        write_character_field(&mut buf[0..4], "LABL");
        BigEndian::write_u32(&mut buf[4..8], self.header_version);
        BigEndian::write_u32(&mut buf[8..12], self.npages);
        BigEndian::write_u32(&mut buf[12..16], self.timestamp);
        BigEndian::write_u32(&mut buf[16..20], self.sequence_number);
        BigEndian::write_u32(&mut buf[20..24], self.ncylinders);
        BigEndian::write_u32(&mut buf[24..28], self.nheads);
        BigEndian::write_u32(&mut buf[28..32], self.npages_per_track);
        BigEndian::write_u32(&mut buf[32..36], self.creation_date);
        write_character_field(&mut buf[36..64], &self.author);
        write_character_field(&mut buf[64..96], &self.pack_name);
        write_character_field(&mut buf[96..192], &self.comment);
        BigEndian::write_u32(&mut buf[192..196], self.root_directory_dpn);
        BigEndian::write_u32(&mut buf[196..200], self.pack_id);
        BigEndian::write_u32(&mut buf[200..204], self.fast_mode);
        BigEndian::write_u32(&mut buf[204..208], self.disk_type);
        BigEndian::write_u32(&mut buf[208..212], self.diagnostic_dpn);
        BigEndian::write_u32(&mut buf[212..216], self.fep_dpn);
    }
}

/// A single file entry in an `FEPD` directory block (44 bytes).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FepdEntry {
    pub name: String,
    pub ftype: String,
    pub version: u32,
    pub address: u32, // DPN of the file's FEPF block
}

impl FepdEntry {
    pub const SIZE: usize = 44;

    pub fn parse(buf: &[u8]) -> Self {
        Self {
            name: read_character_field(&buf[0..32]),
            ftype: read_character_field(&buf[32..36]),
            version: BigEndian::read_u32(&buf[36..40]),
            address: BigEndian::read_u32(&buf[40..44]),
        }
    }

    pub fn write_to(&self, buf: &mut [u8]) {
        write_character_field(&mut buf[0..32], &self.name);
        write_character_field(&mut buf[32..36], &self.ftype);
        BigEndian::write_u32(&mut buf[36..40], self.version);
        BigEndian::write_u32(&mut buf[40..44], self.address);
    }

    pub fn canonical_name(&self) -> String {
        format!("{}.{}.{}", self.name, self.ftype, self.version)
    }
}

/// An extent pointer in an `FEPF` or `FEPP` block (8 bytes).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FepExtent {
    pub blocks: u32,
    pub indirect: bool,
    pub dpn: u32,
}

impl FepExtent {
    pub fn parse(buf: &[u8]) -> Self {
        let w0 = BigEndian::read_u32(&buf[0..4]);
        let w1 = BigEndian::read_u32(&buf[4..8]);
        Self {
            blocks: w0 & 0x00FF_FFFF,
            indirect: ((w0 >> 24) & 1) != 0,
            dpn: w1,
        }
    }

    pub fn write_to(&self, buf: &mut [u8]) {
        let w0 = (self.blocks & 0x00FF_FFFF) | if self.indirect { 1 << 24 } else { 0 };
        BigEndian::write_u32(&mut buf[0..4], w0);
        BigEndian::write_u32(&mut buf[4..8], self.dpn);
    }
}

/// In-memory representation of an `FEPF` file header block.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FepfBlock {
    pub header_version: u32,
    pub npages: u32,
    pub timestamp: u32,
    pub sequence_number: u32,
    pub owning_directory: u32,
    pub version: u32,
    pub ftype: String,
    pub creation_date: u32,
    pub author: String,
    pub name: String,
    pub comment: String,
    pub byte_length: u32,
    pub flags: u32,
    pub extents: Vec<FepExtent>,
}

impl FepfBlock {
    pub fn parse(buf: &[u8]) -> Result<Self, FepfsError> {
        let id_str = read_character_field(&buf[0..4]);
        if id_str != "FEPF" && &buf[0..4] != b"FPEF" && &buf[0..4] != b"FEPF" {
            return Err(FepfsError::InvalidBlockMagic {
                dpn: 0,
                expected: "FEPF".to_string(),
                actual: id_str,
            });
        }

        let nentries = BigEndian::read_u32(&buf[200..204]) as usize;
        let mut extents = Vec::with_capacity(nentries);
        for i in 0..nentries.min(100) {
            let off = 204 + i * 8;
            if off + 8 <= buf.len() {
                let ext = FepExtent::parse(&buf[off..off + 8]);
                if ext.blocks > 0 || ext.dpn > 0 {
                    extents.push(ext);
                }
            }
        }

        Ok(Self {
            header_version: BigEndian::read_u32(&buf[4..8]),
            npages: BigEndian::read_u32(&buf[8..12]),
            timestamp: BigEndian::read_u32(&buf[12..16]),
            sequence_number: BigEndian::read_u32(&buf[16..20]),
            owning_directory: BigEndian::read_u32(&buf[20..24]),
            version: BigEndian::read_u32(&buf[24..28]),
            ftype: read_character_field(&buf[28..32]),
            creation_date: BigEndian::read_u32(&buf[32..36]),
            author: read_character_field(&buf[36..64]),
            name: read_character_field(&buf[64..96]),
            comment: read_character_field(&buf[96..192]),
            byte_length: BigEndian::read_u32(&buf[192..196]),
            flags: BigEndian::read_u32(&buf[196..200]),
            extents,
        })
    }

    pub fn write_to(&self, buf: &mut [u8]) {
        buf.fill(0);
        write_character_field(&mut buf[0..4], "FEPF");
        BigEndian::write_u32(&mut buf[4..8], self.header_version);
        BigEndian::write_u32(&mut buf[8..12], self.npages);
        BigEndian::write_u32(&mut buf[12..16], self.timestamp);
        BigEndian::write_u32(&mut buf[16..20], self.sequence_number);
        BigEndian::write_u32(&mut buf[20..24], self.owning_directory);
        BigEndian::write_u32(&mut buf[24..28], self.version);
        write_character_field(&mut buf[28..32], &self.ftype);
        BigEndian::write_u32(&mut buf[32..36], self.creation_date);
        write_character_field(&mut buf[36..64], &self.author);
        write_character_field(&mut buf[64..96], &self.name);
        write_character_field(&mut buf[96..192], &self.comment);
        BigEndian::write_u32(&mut buf[192..196], self.byte_length);
        BigEndian::write_u32(&mut buf[196..200], self.flags);
        BigEndian::write_u32(&mut buf[200..204], self.extents.len() as u32);
        for (i, ext) in self.extents.iter().enumerate() {
            let off = 204 + i * 8;
            if off + 8 <= buf.len() {
                ext.write_to(&mut buf[off..off + 8]);
            }
        }
    }

    pub fn is_directory(&self) -> bool {
        (self.flags & FLAG_DIRECTORY) != 0 || self.ftype == "DIR"
    }

    pub fn is_read_only(&self) -> bool {
        (self.flags & FLAG_READ_ONLY) != 0
    }
}

/// Summary description of a file entry in FEPFS.
#[derive(Debug, Clone)]
pub struct FepfsFileInfo {
    pub name: String,
    pub ftype: String,
    pub version: u32,
    pub header_dpn: u32,
    pub byte_length: u32,
    pub block_length: u32,
    pub is_directory: bool,
    pub is_read_only: bool,
    pub author: String,
    pub comment: String,
    pub extents: Vec<FepExtent>,
}

/// FEP Filesystem reader and manager.
pub struct Fepfs<T> {
    device: T,
    partition_offset: u64,
    disk_size_blocks: u32,
    label: LablBlock,
}

impl Fepfs<File> {
    /// Open a disk image or raw partition file.
    pub fn open_file<P: AsRef<Path>>(
        path: P,
        partition_offset: Option<u64>,
    ) -> Result<Self, FepfsError> {
        let file = OpenOptions::new().read(true).write(true).open(path)?;
        Self::open(file, partition_offset)
    }
}

impl<T: Read + Write + Seek> Fepfs<T> {
    /// Read a single 1,280-byte disk block at DPN.
    pub fn read_block(&mut self, dpn: u32) -> Result<[u8; FEP_BLOCK_SIZE], FepfsError> {
        let abs_offset = self.partition_offset + (dpn as u64) * (FEP_BLOCK_SIZE as u64);
        self.device.seek(SeekFrom::Start(abs_offset))?;
        let mut buf = [0u8; FEP_BLOCK_SIZE];
        self.device.read_exact(&mut buf)?;
        Ok(buf)
    }

    /// Write a single 1,280-byte disk block at DPN.
    pub fn write_block(&mut self, dpn: u32, buf: &[u8; FEP_BLOCK_SIZE]) -> Result<(), FepfsError> {
        let abs_offset = self.partition_offset + (dpn as u64) * (FEP_BLOCK_SIZE as u64);
        self.device.seek(SeekFrom::Start(abs_offset))?;
        self.device.write_all(buf)?;
        Ok(())
    }

    /// Open an FEPFS instance on a device, auto-detecting the partition offset if None.
    pub fn open(mut device: T, partition_offset: Option<u64>) -> Result<Self, FepfsError> {
        let offset = match partition_offset {
            Some(off) => off,
            None => Self::detect_partition_offset(&mut device)?,
        };

        // Read label from first available copy in blocks 0..64
        let mut label_opt = None;
        let mut blk = [0u8; FEP_BLOCK_SIZE];
        for k in 0..64u64 {
            if device.seek(SeekFrom::Start(offset + k * (FEP_BLOCK_SIZE as u64))).is_ok()
                && device.read_exact(&mut blk).is_ok()
            {
                if let Ok(l) = LablBlock::parse(&blk) {
                    label_opt = Some(l);
                    break;
                }
            }
        }

        let label = label_opt.ok_or(FepfsError::LabelNotFound)?;

        let total_bytes = device.seek(SeekFrom::End(0))?;
        let avail_bytes = total_bytes.saturating_sub(offset);
        let disk_size_blocks = (avail_bytes / (FEP_BLOCK_SIZE as u64)) as u32;

        Ok(Self {
            device,
            partition_offset: offset,
            disk_size_blocks,
            label,
        })
    }

    /// Detect partition offset by searching for `LABL` / `LBAL` signature and verifying root directory.
    pub fn detect_partition_offset(device: &mut T) -> Result<u64, FepfsError> {
        // Probe candidates by scanning for LBAL/LABL blocks
        let mut blk = [0u8; FEP_BLOCK_SIZE];
        let max_scan = 32 * 1024 * 1024;
        let mut curr_pos = 0u64;

        // Check common fixed offsets first: 1024, 0
        for &cand in &[1024u64, 0u64] {
            if device.seek(SeekFrom::Start(cand)).is_ok()
                && Self::verify_partition_base(device, cand, &mut blk).is_ok()
            {
                return Ok(cand);
            }
        }

        let mut search_buf = [0u8; 65536];
        while curr_pos < max_scan {
            if device.seek(SeekFrom::Start(curr_pos)).is_err() {
                break;
            }
            let read_bytes = match device.read(&mut search_buf) {
                Ok(0) => break,
                Ok(n) => n,
                Err(_) => break,
            };

            for i in (0..read_bytes.saturating_sub(4)).step_by(512) {
                let sig = &search_buf[i..i + 4];
                if sig == b"LBAL" || sig == b"LABL" {
                    let candidate = curr_pos + i as u64;
                    // LBAL could be any copy k from 0..63 of the label.
                    // Search backwards by k * 1280 to find the true base where root directory is valid.
                    for k in 0..64u64 {
                        if candidate < k * (FEP_BLOCK_SIZE as u64) {
                            break;
                        }
                        let base = candidate - k * (FEP_BLOCK_SIZE as u64);
                        if let Ok(()) = Self::verify_partition_base(device, base, &mut blk) {
                            return Ok(base);
                        }
                    }
                }
            }

            curr_pos += read_bytes as u64;
        }

        Err(FepfsError::LabelNotFound)
    }

    /// Verify whether a candidate base offset has a valid LABL, root FEPF, and FEPD directory.
    fn verify_partition_base(
        device: &mut T,
        base: u64,
        blk: &mut [u8; FEP_BLOCK_SIZE],
    ) -> Result<(), FepfsError> {
        // Read label at DPN 0 (or first available label)
        // Some labels start at k > 0, so find any valid label in base + k*1280
        let mut label_opt = None;
        for k in 0..64u64 {
            if device.seek(SeekFrom::Start(base + k * (FEP_BLOCK_SIZE as u64))).is_ok()
                && device.read_exact(blk).is_ok()
            {
                if let Ok(l) = LablBlock::parse(blk) {
                    label_opt = Some(l);
                    break;
                }
            }
        }

        let label = label_opt.ok_or(FepfsError::LabelNotFound)?;
        let root_hdr_off = base + (label.root_directory_dpn as u64) * (FEP_BLOCK_SIZE as u64);
        device.seek(SeekFrom::Start(root_hdr_off))?;
        device.read_exact(blk)?;
        let root_fepf = FepfBlock::parse(blk)?;

        if let Some(ext0) = root_fepf.extents.first() {
            let dir_dpn_off = base + (ext0.dpn as u64) * (FEP_BLOCK_SIZE as u64);
            device.seek(SeekFrom::Start(dir_dpn_off))?;
            device.read_exact(blk)?;
            let id_str = read_character_field(&blk[0..4]);
            if id_str == "FEPD" || &blk[0..4] == b"DPEF" || &blk[0..4] == b"FEPD" {
                return Ok(());
            }
        }

        Err(FepfsError::LabelNotFound)
    }

    /// Access the parsed Disk Label (`LABL`).
    pub fn label(&self) -> &LablBlock {
        &self.label
    }

    /// Return partition base byte offset within underlying container image.
    pub fn partition_offset(&self) -> u64 {
        self.partition_offset
    }

    /// Return total blocks available in this FEP filesystem.
    pub fn disk_size_blocks(&self) -> u32 {
        self.disk_size_blocks
    }

    /// List all files in the root directory.
    pub fn list_files(&mut self) -> Result<Vec<FepfsFileInfo>, FepfsError> {
        let root_hdr_dpn = self.label.root_directory_dpn;
        let root_hdr_blk = self.read_block(root_hdr_dpn)?;
        let root_fepf = FepfBlock::parse(&root_hdr_blk)?;

        let mut results = Vec::new();

        // Traverse each extent of the directory to read FEPD directory blocks
        for ext in &root_fepf.extents {
            if ext.indirect {
                continue; // Multi-level directories not used for root
            }
            for blk_idx in 0..ext.blocks {
                let fepd_dpn = ext.dpn + blk_idx;
                let fepd_raw = self.read_block(fepd_dpn)?;
                let id_str = read_character_field(&fepd_raw[0..4]);
                if id_str != "FEPD" && &fepd_raw[0..4] != b"DPEF" && &fepd_raw[0..4] != b"FEPD" {
                    continue;
                }

                let nentries = BigEndian::read_u32(&fepd_raw[52..56]) as usize;
                for e in 0..nentries.min(27) {
                    let off = 56 + e * FepdEntry::SIZE;
                    let entry = FepdEntry::parse(&fepd_raw[off..off + FepdEntry::SIZE]);

                    // Read file's FEPF header
                    if let Ok(file_hdr_raw) = self.read_block(entry.address) {
                        if let Ok(file_fepf) = FepfBlock::parse(&file_hdr_raw) {
                            let total_blocks: u32 =
                                file_fepf.extents.iter().map(|ex| ex.blocks).sum();
                            results.push(FepfsFileInfo {
                                name: entry.name,
                                ftype: entry.ftype,
                                version: entry.version,
                                header_dpn: entry.address,
                                byte_length: file_fepf.byte_length,
                                block_length: total_blocks,
                                is_directory: file_fepf.is_directory(),
                                is_read_only: file_fepf.is_read_only(),
                                author: file_fepf.author,
                                comment: file_fepf.comment,
                                extents: file_fepf.extents,
                            });
                        }
                    }
                }
            }
        }

        Ok(results)
    }

    /// Lookup a file by pathname (case-insensitive, matching `name.type.version` or `name.type`).
    pub fn lookup_file(&mut self, pathname: &str) -> Result<Option<FepfsFileInfo>, FepfsError> {
        let files = self.list_files()?;
        let clean = pathname.trim().trim_start_matches('>').to_ascii_uppercase();

        for f in files {
            let full_name = format!("{}.{}.{}", f.name, f.ftype, f.version).to_ascii_uppercase();
            let short_name = format!("{}.{}", f.name, f.ftype).to_ascii_uppercase();
            let base_name = f.name.to_ascii_uppercase();

            if clean == full_name || clean == short_name || clean == base_name {
                return Ok(Some(f));
            }
        }

        Ok(None)
    }

    /// Read raw file bytes following its extents.
    pub fn read_file(
        &mut self,
        pathname: &str,
        translate_chars: bool,
    ) -> Result<Vec<u8>, FepfsError> {
        let info = self
            .lookup_file(pathname)?
            .ok_or_else(|| FepfsError::FileNotFound(pathname.to_string()))?;

        self.read_file_by_info(&info, translate_chars)
    }

    /// Read raw file bytes and apply 32-bit word byte-swapping matching Sun-UX read-fep-file.c.
    pub fn read_file_bswapped(&mut self, pathname: &str) -> Result<Vec<u8>, FepfsError> {
        let mut data = self.read_file(pathname, false)?;
        let padded_len = (data.len() + 3) & !3;
        data.resize(padded_len, 0);
        bswap32_slice(&mut data);
        Ok(data)
    }

    /// Read file bytes given its parsed `FepfsFileInfo`.
    pub fn read_file_by_info(
        &mut self,
        info: &FepfsFileInfo,
        translate_chars: bool,
    ) -> Result<Vec<u8>, FepfsError> {
        let mut data = Vec::with_capacity(info.byte_length as usize);
        let mut remaining = info.byte_length as usize;

        for ext in &info.extents {
            if remaining == 0 {
                break;
            }
            if ext.indirect {
                // Read indirect page table
                let indirect_blk = self.read_block(ext.dpn)?;
                let nentries = BigEndian::read_u32(&indirect_blk[200..204]) as usize;
                for i in 0..nentries {
                    if remaining == 0 {
                        break;
                    }
                    let off = 204 + i * 8;
                    let sub_ext = FepExtent::parse(&indirect_blk[off..off + 8]);
                    for b in 0..sub_ext.blocks {
                        if remaining == 0 {
                            break;
                        }
                        let blk_data = self.read_block(sub_ext.dpn + b)?;
                        let take = remaining.min(FEP_BLOCK_SIZE);
                        data.extend_from_slice(&blk_data[..take]);
                        remaining -= take;
                    }
                }
            } else {
                for b in 0..ext.blocks {
                    if remaining == 0 {
                        break;
                    }
                    let blk_data = self.read_block(ext.dpn + b)?;
                    let take = remaining.min(FEP_BLOCK_SIZE);
                    data.extend_from_slice(&blk_data[..take]);
                    remaining -= take;
                }
            }
        }

        if translate_chars {
            translate_genera_to_unix(&mut data);
        }

        Ok(data)
    }

    /// Extract a file from FEPFS directly to local host disk.
    pub fn extract_file_to_disk<P: AsRef<Path>>(
        &mut self,
        pathname: &str,
        dest_path: P,
        translate_chars: bool,
    ) -> Result<usize, FepfsError> {
        let data = self.read_file(pathname, translate_chars)?;
        std::fs::write(dest_path, &data)?;
        Ok(data.len())
    }

    /// Install an FEP kernel by updating `fep_dpn` in all 64 copies of `LABL`.
    pub fn install_kernel(&mut self, filename: &str) -> Result<u32, FepfsError> {
        let info = self
            .lookup_file(filename)?
            .ok_or_else(|| FepfsError::FileNotFound(filename.to_string()))?;

        let header_dpn = info.header_dpn;
        self.label.fep_dpn = header_dpn;

        let mut buf = [0u8; FEP_BLOCK_SIZE];
        self.label.write_to(&mut buf);

        // Write to all 64 copies of the label
        for i in 0..LABL_COPIES as u32 {
            self.write_block(i, &buf)?;
        }

        self.device.flush()?;
        Ok(header_dpn)
    }

    /// Flush pending writes to underlying device.
    pub fn flush(&mut self) -> Result<(), FepfsError> {
        self.device.flush()?;
        Ok(())
    }
}
