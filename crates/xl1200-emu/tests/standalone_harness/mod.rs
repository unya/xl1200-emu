//! Standalone XL1200 / NXP1000 Hardware Platform Test Harness
//!
//! Provides authoritative specification models, binary layouts, protocol state machines,
//! and verification fixtures for Tiers 1-4 opaque-box integration tests across all 17 features.
//!
//! Derived strictly from:
//! - ORIGINAL_REQUEST.md (§R1-§R4)
//! - PROJECT.md & TEST_INFRA.md
//! - Survey ROM Explorer report (WD33C93 SCSI, Merlin bus, Reset vector, 1280-byte sector)
//! - Survey FS Explorer report (FEP filesystem, LABL, FEPF, extents, IFEP-Kernel)
//! - Survey Console Explorer report (1280x1024 framebuffer, SLB packets, Z8530 SCC, NXP1000)

#![allow(unused)]

use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};
use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;

// ============================================================================
// F1 & F8: Disk Geometry (1280-Byte Sector / 256 Ivory Words)
// ============================================================================

pub const SECTOR_BYTES: usize = 1280;
pub const SECTOR_WORDS32: usize = 320;
pub const SECTOR_IVORY_WORDS: usize = 256;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DiskGeometry {
    pub cylinders: u32,
    pub heads: u32,
    pub sectors_per_track: u32,
    pub bytes_per_sector: u32,
}

impl Default for DiskGeometry {
    fn default() -> Self {
        Self {
            cylinders: 1024,
            heads: 8,
            sectors_per_track: 17,
            bytes_per_sector: SECTOR_BYTES as u32,
        }
    }
}

impl DiskGeometry {
    pub fn total_sectors(&self) -> u32 {
        self.cylinders * self.heads * self.sectors_per_track
    }

    pub fn total_bytes(&self) -> u64 {
        self.total_sectors() as u64 * self.bytes_per_sector as u64
    }

    pub fn dpn_to_byte_offset(dpn: u32) -> u64 {
        dpn as u64 * SECTOR_BYTES as u64
    }

    pub fn byte_offset_to_dpn(offset: u64) -> u32 {
        (offset / SECTOR_BYTES as u64) as u32
    }

    pub fn chs_to_dpn(&self, c: u32, h: u32, s: u32) -> Option<u32> {
        if c >= self.cylinders || h >= self.heads || s >= self.sectors_per_track {
            return None;
        }
        Some((c * self.heads + h) * self.sectors_per_track + s)
    }

    pub fn dpn_to_chs(&self, dpn: u32) -> Option<(u32, u32, u32)> {
        if dpn >= self.total_sectors() {
            return None;
        }
        let s = dpn % self.sectors_per_track;
        let track = dpn / self.sectors_per_track;
        let h = track % self.heads;
        let c = track / self.heads;
        Some((c, h, s))
    }

    pub fn dpn_to_lba_512(dpn: u32) -> u64 {
        (dpn as u64 * 5) / 2
    }

    pub fn lba_512_to_dpn(lba: u64) -> u32 {
        ((lba * 2) / 5) as u32
    }
}

// ============================================================================
// F1: Volume Header / Disk Label ("LABL")
// ============================================================================

pub const DISK_LABEL_MAGIC: [u8; 4] = [b'L', b'A', b'B', b'L'];
pub const DISK_LABEL_MAGIC_U32: u32 = 0x4C41424C;
pub const DEFAULT_KERNEL_PATH: &str = ">I330-KERNEL.FEP.1";

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DiskLabel {
    pub magic: [u8; 4],
    pub version: u32,
    pub pack_name: String,
    pub creator: String,
    pub timestamp: u32,
    pub geometry: DiskGeometry,
    pub root_dir_dpn: u32,
    pub free_pages_dpn: u32,
    pub bad_blocks_dpn: u32,
    pub default_kernel: String,
}

impl Default for DiskLabel {
    fn default() -> Self {
        Self {
            magic: DISK_LABEL_MAGIC,
            version: 1,
            pack_name: "SYMBOLICS-FEP".to_string(),
            creator: "FEP-INSTALLER".to_string(),
            timestamp: 0x66DA3000,
            geometry: DiskGeometry::default(),
            root_dir_dpn: 1,
            free_pages_dpn: 2,
            bad_blocks_dpn: 3,
            default_kernel: DEFAULT_KERNEL_PATH.to_string(),
        }
    }
}

impl DiskLabel {
    pub fn serialize(&self) -> [u8; SECTOR_BYTES] {
        let mut buf = [0u8; SECTOR_BYTES];
        buf[0..4].copy_from_slice(&self.magic);
        buf[4..8].copy_from_slice(&self.version.to_be_bytes());

        let name_bytes = self.pack_name.as_bytes();
        let name_len = name_bytes.len().min(32);
        buf[8..8 + name_len].copy_from_slice(&name_bytes[..name_len]);

        let creator_bytes = self.creator.as_bytes();
        let creator_len = creator_bytes.len().min(32);
        buf[40..40 + creator_len].copy_from_slice(&creator_bytes[..creator_len]);

        buf[72..76].copy_from_slice(&self.timestamp.to_be_bytes());
        buf[76..80].copy_from_slice(&self.geometry.cylinders.to_be_bytes());
        buf[80..84].copy_from_slice(&self.geometry.heads.to_be_bytes());
        buf[84..88].copy_from_slice(&self.geometry.sectors_per_track.to_be_bytes());
        buf[88..92].copy_from_slice(&self.geometry.bytes_per_sector.to_be_bytes());
        buf[92..96].copy_from_slice(&self.root_dir_dpn.to_be_bytes());
        buf[96..100].copy_from_slice(&self.free_pages_dpn.to_be_bytes());
        buf[100..104].copy_from_slice(&self.bad_blocks_dpn.to_be_bytes());

        let kern_bytes = self.default_kernel.as_bytes();
        let kern_len = kern_bytes.len().min(32);
        buf[104..104 + kern_len].copy_from_slice(&kern_bytes[..kern_len]);

        buf
    }

    pub fn deserialize(buf: &[u8]) -> Result<Self, &'static str> {
        if buf.len() < SECTOR_BYTES {
            return Err("Buffer too small for disk label");
        }
        if &buf[0..4] != &DISK_LABEL_MAGIC {
            return Err("Invalid disk label magic signature");
        }
        let version = u32::from_be_bytes(buf[4..8].try_into().unwrap());
        let pack_name = String::from_utf8_lossy(&buf[8..40]).trim_matches('\0').trim().to_string();
        let creator = String::from_utf8_lossy(&buf[40..72]).trim_matches('\0').trim().to_string();
        let timestamp = u32::from_be_bytes(buf[72..76].try_into().unwrap());
        let cylinders = u32::from_be_bytes(buf[76..80].try_into().unwrap());
        let heads = u32::from_be_bytes(buf[80..84].try_into().unwrap());
        let sectors_per_track = u32::from_be_bytes(buf[84..88].try_into().unwrap());
        let bytes_per_sector = u32::from_be_bytes(buf[88..92].try_into().unwrap());
        let root_dir_dpn = u32::from_be_bytes(buf[92..96].try_into().unwrap());
        let free_pages_dpn = u32::from_be_bytes(buf[96..100].try_into().unwrap());
        let bad_blocks_dpn = u32::from_be_bytes(buf[100..104].try_into().unwrap());
        let default_kernel = String::from_utf8_lossy(&buf[104..136]).trim_matches('\0').trim().to_string();

        Ok(Self {
            magic: DISK_LABEL_MAGIC,
            version,
            pack_name,
            creator,
            timestamp,
            geometry: DiskGeometry {
                cylinders,
                heads,
                sectors_per_track,
                bytes_per_sector,
            },
            root_dir_dpn,
            free_pages_dpn,
            bad_blocks_dpn,
            default_kernel,
        })
    }
}

// ============================================================================
// F2: FEP Block Header & Checkwords ("FEPF")
// ============================================================================

pub const FEP_BLOCK_MAGIC: [u8; 4] = [b'F', b'E', b'P', b'F'];
pub const FEP_BLOCK_MAGIC_U32: u32 = 0x46455046;
pub const CHECKWORD_1: u32 = 0x555C0F55;
pub const CHECKWORD_2: u32 = 0xAA9DF8AA;
pub const BLOCK_PAYLOAD_BYTES: usize = SECTOR_BYTES - 16; // 1264 bytes

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FepBlockHeader {
    pub magic: [u8; 4],
    pub sequence_number: u32,
    pub block_index: u32,
    pub checkword: u32,
}

impl FepBlockHeader {
    pub fn new(sequence_number: u32, block_index: u32) -> Self {
        let checkword = Self::calculate_checkword(sequence_number, block_index);
        Self {
            magic: FEP_BLOCK_MAGIC,
            sequence_number,
            block_index,
            checkword,
        }
    }

    pub fn calculate_checkword(seq: u32, idx: u32) -> u32 {
        (seq ^ idx ^ CHECKWORD_1).rotate_left(5) ^ CHECKWORD_2
    }

    pub fn is_valid(&self) -> bool {
        self.magic == FEP_BLOCK_MAGIC
            && self.checkword == Self::calculate_checkword(self.sequence_number, self.block_index)
    }

    pub fn serialize(&self) -> [u8; 16] {
        let mut buf = [0u8; 16];
        buf[0..4].copy_from_slice(&self.magic);
        buf[4..8].copy_from_slice(&self.sequence_number.to_be_bytes());
        buf[8..12].copy_from_slice(&self.block_index.to_be_bytes());
        buf[12..16].copy_from_slice(&self.checkword.to_be_bytes());
        buf
    }

    pub fn deserialize(buf: &[u8]) -> Result<Self, &'static str> {
        if buf.len() < 16 {
            return Err("Buffer too short for block header");
        }
        if &buf[0..4] != &FEP_BLOCK_MAGIC {
            return Err("Invalid FEP block magic");
        }
        let sequence_number = u32::from_be_bytes(buf[4..8].try_into().unwrap());
        let block_index = u32::from_be_bytes(buf[8..12].try_into().unwrap());
        let checkword = u32::from_be_bytes(buf[12..16].try_into().unwrap());

        let header = Self {
            magic: FEP_BLOCK_MAGIC,
            sequence_number,
            block_index,
            checkword,
        };
        if !header.is_valid() {
            return Err("Mismatched FEP block checkword");
        }
        Ok(header)
    }
}

pub struct FepBlock {
    pub header: FepBlockHeader,
    pub payload: [u8; BLOCK_PAYLOAD_BYTES],
}

impl FepBlock {
    pub fn new(seq: u32, idx: u32, data: &[u8]) -> Self {
        let header = FepBlockHeader::new(seq, idx);
        let mut payload = [0u8; BLOCK_PAYLOAD_BYTES];
        let copy_len = data.len().min(BLOCK_PAYLOAD_BYTES);
        payload[..copy_len].copy_from_slice(&data[..copy_len]);
        Self { header, payload }
    }

    pub fn serialize(&self) -> [u8; SECTOR_BYTES] {
        let mut buf = [0u8; SECTOR_BYTES];
        buf[0..16].copy_from_slice(&self.header.serialize());
        buf[16..SECTOR_BYTES].copy_from_slice(&self.payload);
        buf
    }

    pub fn deserialize(buf: &[u8]) -> Result<Self, &'static str> {
        if buf.len() < SECTOR_BYTES {
            return Err("Buffer too short for FepBlock");
        }
        let header = FepBlockHeader::deserialize(&buf[0..16])?;
        let mut payload = [0u8; BLOCK_PAYLOAD_BYTES];
        payload.copy_from_slice(&buf[16..SECTOR_BYTES]);
        Ok(Self { header, payload })
    }
}

// ============================================================================
// F3: Root Directory & Extent Data Maps
// ============================================================================

pub const MAX_FILENAME_LEN: usize = 32;
pub const MAX_FILETYPE_LEN: usize = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Extent {
    pub start_dpn: u32,
    pub n_blocks: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FepDirEntry {
    pub name: String,
    pub file_type: String,
    pub version: u32,
    pub byte_size: u64,
    pub word_size: u64,
    pub extents: Vec<Extent>,
    pub created_at: u32,
}

impl FepDirEntry {
    pub fn new(name: &str, file_type: &str, version: u32, byte_size: u64, extents: Vec<Extent>) -> Result<Self, &'static str> {
        if name.len() > MAX_FILENAME_LEN {
            return Err("Filename exceeds 32 characters");
        }
        if file_type.len() > MAX_FILETYPE_LEN {
            return Err("Filetype exceeds 4 characters");
        }
        let word_size = (byte_size + 4) / 5;
        Ok(Self {
            name: name.to_uppercase(),
            file_type: file_type.to_uppercase(),
            version,
            byte_size,
            word_size,
            extents,
            created_at: 0x66DA3000,
        })
    }

    pub fn total_blocks(&self) -> u32 {
        self.extents.iter().map(|e| e.n_blocks).sum()
    }

    pub fn map_block_to_dpn(&self, block_idx: u32) -> Option<u32> {
        let mut current_offset = 0;
        for ext in &self.extents {
            if block_idx < current_offset + ext.n_blocks {
                let offset_within_extent = block_idx - current_offset;
                return Some(ext.start_dpn + offset_within_extent);
            }
            current_offset += ext.n_blocks;
        }
        None
    }
}

#[derive(Debug, Default, Clone)]
pub struct RootDirectory {
    pub entries: Vec<FepDirEntry>,
}

impl RootDirectory {
    pub fn add_entry(&mut self, entry: FepDirEntry) -> Result<(), &'static str> {
        if self.find_entry(&entry.name, &entry.file_type, entry.version).is_some() {
            return Err("File entry already exists");
        }
        self.entries.push(entry);
        Ok(())
    }

    pub fn find_entry(&self, name: &str, file_type: &str, version: u32) -> Option<&FepDirEntry> {
        let name_upper = name.to_uppercase();
        let type_upper = file_type.to_uppercase();
        self.entries.iter().find(|e| {
            e.name == name_upper && e.file_type == type_upper && (version == 0 || e.version == version)
        })
    }
}

// ============================================================================
// F4: IFEP-Kernel Packaging & 5-Byte Alignment
// ============================================================================

pub const KERNEL_WORDS: usize = 49019;
pub const KERNEL_BYTES: usize = 245095;
pub const KERNEL_COLD_BOOT_ENTRY: u32 = 0o777550473; // 0xd13b words relative to 0o777400000
pub const KERNEL_OFFSET_IN_IMAGE: usize = 36443; // offset in IFEP-Kernel

#[derive(Debug)]
pub struct KernelPackage {
    pub raw_bytes: Vec<u8>,
    pub words: Vec<Word>,
}

impl KernelPackage {
    pub fn load_from_file<P: AsRef<Path>>(path: P) -> Result<Self, String> {
        let bytes = fs::read(path).map_err(|e| format!("IO error reading kernel: {}", e))?;
        Self::from_bytes(bytes)
    }

    pub fn from_bytes(bytes: Vec<u8>) -> Result<Self, String> {
        if bytes.len() < KERNEL_BYTES {
            return Err(format!("Kernel file too small: {} < {}", bytes.len(), KERNEL_BYTES));
        }

        let word_count = bytes.len() / 5;
        let mut words = Vec::with_capacity(word_count);

        for i in 0..word_count {
            let offset = i * 5;
            let b0 = bytes[offset] as u32;
            let b1 = bytes[offset + 1] as u32;
            let tag_byte = bytes[offset + 2];
            let b3 = bytes[offset + 3] as u32;
            let b4 = bytes[offset + 4] as u32;

            let data = (b0 << 24) | (b1 << 16) | (b3 << 8) | b4;
            let cdr = CdrCode::from_bits((tag_byte >> 6) & 0x3);
            let tag = DataType::from_bits(tag_byte & 0x3F);

            words.push(Word::new(cdr, tag, data));
        }

        Ok(Self { raw_bytes: bytes, words })
    }

    pub fn verify_structure(&self) -> bool {
        self.words.len() >= KERNEL_WORDS
    }

    pub fn get_cold_boot_entry(&self) -> Option<Word> {
        self.words.get(KERNEL_OFFSET_IN_IMAGE).copied()
    }
}

// ============================================================================
// F5: ivory-disk CLI Subcommand Model
// ============================================================================

#[derive(Debug)]
pub struct VirtualDisk {
    pub geometry: DiskGeometry,
    pub label: DiskLabel,
    pub root_dir: RootDirectory,
    pub blocks: HashMap<u32, [u8; SECTOR_BYTES]>,
    pub next_free_dpn: u32,
    pub next_seq: u32,
}

impl VirtualDisk {
    pub fn format(geometry: DiskGeometry, pack_name: &str) -> Self {
        let label = DiskLabel {
            pack_name: pack_name.to_string(),
            geometry,
            root_dir_dpn: 1,
            free_pages_dpn: 2,
            bad_blocks_dpn: 3,
            ..Default::default()
        };

        let mut root_dir = RootDirectory::default();
        // Insert system files
        let _ = root_dir.add_entry(FepDirEntry::new("ROOT-DIRECTORY", "DIR", 1, SECTOR_BYTES as u64, vec![Extent { start_dpn: 1, n_blocks: 1 }]).unwrap());
        let _ = root_dir.add_entry(FepDirEntry::new("FREE-PAGES", "FEP", 1, SECTOR_BYTES as u64, vec![Extent { start_dpn: 2, n_blocks: 1 }]).unwrap());
        let _ = root_dir.add_entry(FepDirEntry::new("BAD-BLOCKS", "FEP", 1, SECTOR_BYTES as u64, vec![Extent { start_dpn: 3, n_blocks: 1 }]).unwrap());

        let mut blocks = HashMap::new();
        blocks.insert(0, label.serialize());

        Self {
            geometry,
            label,
            root_dir,
            blocks,
            next_free_dpn: 4,
            next_seq: 10,
        }
    }

    pub fn add_file(&mut self, name: &str, file_type: &str, version: u32, data: &[u8]) -> Result<(), String> {
        let n_blocks = ((data.len() + BLOCK_PAYLOAD_BYTES - 1) / BLOCK_PAYLOAD_BYTES).max(1) as u32;
        let start_dpn = self.next_free_dpn;
        self.next_free_dpn += n_blocks;

        for (idx, chunk) in data.chunks(BLOCK_PAYLOAD_BYTES).enumerate() {
            let dpn = start_dpn + idx as u32;
            let block = FepBlock::new(self.next_seq, idx as u32, chunk);
            self.blocks.insert(dpn, block.serialize());
            self.next_seq += 1;
        }

        let entry = FepDirEntry::new(name, file_type, version, data.len() as u64, vec![Extent { start_dpn, n_blocks }])?;
        self.root_dir.add_entry(entry).map_err(|e| e.to_string())
    }

    pub fn add_kernel(&mut self, kernel_bytes: &[u8]) -> Result<(), String> {
        self.add_file("I330-KERNEL", "FEP", 1, kernel_bytes)
    }

    pub fn read_sector(&self, dpn: u32) -> Option<&[u8; SECTOR_BYTES]> {
        self.blocks.get(&dpn)
    }
}

impl xl1200_emu::hw::ScsiBlockDevice for VirtualDisk {
    fn read_sector(&self, dpn: u32) -> Option<[u8; xl1200_emu::hw::SECTOR_BYTES]> {
        self.blocks.get(&dpn).copied()
    }
}

impl VirtualDisk {

    pub fn verify_filesystem(&self) -> Result<(), String> {
        // 1. Verify block 0 is LABL
        let label_blk = self.blocks.get(&0).ok_or("Missing sector 0")?;
        let _ = DiskLabel::deserialize(label_blk).map_err(|e| format!("Invalid label: {}", e))?;

        // 2. Verify all allocated file blocks have valid FEPF headers
        for entry in &self.root_dir.entries {
            if entry.name == "ROOT-DIRECTORY" || entry.name == "FREE-PAGES" || entry.name == "BAD-BLOCKS" {
                continue;
            }
            let mut blk_idx = 0;
            for ext in &entry.extents {
                for dpn in ext.start_dpn..ext.start_dpn + ext.n_blocks {
                    let blk = self.blocks.get(&dpn).ok_or(format!("Missing DPN {} for file {}", dpn, entry.name))?;
                    let header = FepBlockHeader::deserialize(&blk[0..16]).map_err(|e| format!("Corrupt header at DPN {}: {}", dpn, e))?;
                    if header.block_index != blk_idx {
                        return Err(format!("Block index mismatch: expected {}, got {}", blk_idx, header.block_index));
                    }
                    blk_idx += 1;
                }
            }
        }
        Ok(())
    }
}

// ============================================================================
// F6 & F7 & F8: Western Digital WD33C93 SCSI Controller & DMA
// ============================================================================

pub const WD33C93_SASR_ADDR: u32 = 0x00884001;
pub const WD33C93_SCMD_ADDR: u32 = 0x00880600;
pub const MERLIN_SCSI_DMA_ADDR: u32 = 0x0088a0e8;
pub const MERLIN_INT_ACK_ADDR: u32 = 0x0088ff86;
pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x00880036;

pub mod asr {
    pub const INT: u8 = 1 << 7; // Interrupt pending
    pub const LST: u8 = 1 << 6; // Last byte transferred
    pub const BSY: u8 = 1 << 5; // Busy
    pub const CIP: u8 = 1 << 4; // Command in progress
    pub const DBR: u8 = 1 << 0; // Data buffer ready
}

pub mod scsi_cmd {
    pub const RESET: u8 = 0x00;
    pub const ABORT: u8 = 0x01;
    pub const DISCONNECT: u8 = 0x04;
    pub const SELECT_ATN_TRANSFER: u8 = 0x08;
    pub const TRANSFER_INFO: u8 = 0x20;
}

pub mod cdb_opcode {
    pub const TEST_UNIT_READY: u8 = 0x00;
    pub const READ_6: u8 = 0x08;
    pub const INQUIRY: u8 = 0x12;
    pub const READ_10: u8 = 0x28;
}

#[derive(Debug, Clone)]
pub struct Wd33c93Controller {
    pub sasr: u8,
    pub internal_regs: [u8; 32],
    pub asr: u8,
    pub data_fifo: Vec<u8>,
    pub dma_byte_count: u32,
    pub dma_buffer_addr: u32,
    pub dma_active: bool,
    pub interrupt_asserted: bool,
}

impl Default for Wd33c93Controller {
    fn default() -> Self {
        let mut c = Self {
            sasr: 0,
            internal_regs: [0u8; 32],
            asr: asr::DBR,
            data_fifo: Vec::new(),
            dma_byte_count: 0,
            dma_buffer_addr: 0,
            dma_active: false,
            interrupt_asserted: false,
        };
        c.reset();
        c
    }
}

impl Wd33c93Controller {
    pub fn reset(&mut self) {
        self.sasr = 0;
        self.internal_regs = [0u8; 32];
        self.internal_regs[0x18] = 0x01; // Reset completed with advanced features
        self.asr = asr::INT | asr::DBR;
        self.interrupt_asserted = true;
        self.data_fifo.clear();
        self.dma_active = false;
    }

    pub fn write_sasr(&mut self, val: u8) {
        self.sasr = val & 0x1F;
    }

    pub fn read_sasr(&self) -> u8 {
        self.asr
    }

    pub fn write_scmd(&mut self, val: u8, disk: Option<&VirtualDisk>) {
        let reg = self.sasr as usize;
        self.internal_regs[reg] = val;

        if reg == 0x19 {
            // Command Register
            self.execute_command(val, disk);
        } else if reg == 0x18 {
            // Clear status
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
    }

    pub fn read_scmd(&mut self) -> u8 {
        let reg = self.sasr as usize;
        let val = self.internal_regs[reg];

        if reg == 0x18 {
            // Reading SCSI Status clears INT
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
        val
    }

    pub fn execute_command(&mut self, cmd: u8, disk: Option<&VirtualDisk>) {
        match cmd {
            scsi_cmd::RESET => {
                self.reset();
            }
            scsi_cmd::SELECT_ATN_TRANSFER => {
                self.asr |= asr::CIP | asr::BSY;
                self.internal_regs[0x18] = 0; // Clear previous status
                self.process_cdb(disk);
                self.asr &= !(asr::CIP | asr::BSY);
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
                if self.internal_regs[0x18] == 0 {
                    self.internal_regs[0x18] = 0x16; // Command completed successfully
                }
            }
            _ => {
                self.internal_regs[0x18] = 0x40; // Unexpected command
                self.asr |= asr::INT;
            }
        }
    }

    pub fn process_cdb(&mut self, disk: Option<&VirtualDisk>) {
        let opcode = self.internal_regs[0x03];
        match opcode {
            cdb_opcode::TEST_UNIT_READY => {
                self.internal_regs[0x18] = 0x00; // Good status
            }
            cdb_opcode::INQUIRY => {
                // Return 36-byte inquiry string
                let mut inq = vec![0u8; 36];
                inq[0] = 0x00; // Direct access device (disk)
                inq[1] = 0x80; // Removable / compliant
                inq[2] = 0x02; // SCSI-2
                inq[3] = 0x02;
                inq[4] = 31;   // Additional length
                inq[8..16].copy_from_slice(b"SYMBOLIC");
                inq[16..32].copy_from_slice(b"XL1200 DISK     ");
                inq[32..36].copy_from_slice(b"0330");
                self.data_fifo = inq;
            }
            cdb_opcode::READ_6 => {
                let lba = (((self.internal_regs[0x04] & 0x1F) as u32) << 16)
                    | ((self.internal_regs[0x05] as u32) << 8)
                    | (self.internal_regs[0x06] as u32);
                let count = if self.internal_regs[0x07] == 0 { 256 } else { self.internal_regs[0x07] as u32 };
                self.read_sectors_from_disk(disk, lba, count);
            }
            cdb_opcode::READ_10 => {
                let lba = ((self.internal_regs[0x05] as u32) << 24)
                    | ((self.internal_regs[0x06] as u32) << 16)
                    | ((self.internal_regs[0x07] as u32) << 8)
                    | (self.internal_regs[0x08] as u32);
                let count = ((self.internal_regs[0x09] as u32) << 8) | (self.internal_regs[0x0A] as u32);
                self.read_sectors_from_disk(disk, lba, count);
            }
            _ => {
                self.internal_regs[0x18] = 0x22; // Check condition / invalid opcode
            }
        }
    }

    fn read_sectors_from_disk(&mut self, disk: Option<&VirtualDisk>, start_lba: u32, count: u32) {
        self.data_fifo.clear();
        for i in 0..count {
            let dpn = start_lba + i;
            if let Some(sector) = disk.and_then(|d| d.read_sector(dpn)) {
                self.data_fifo.extend_from_slice(sector);
            } else {
                self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
            }
        }
    }

    pub fn transfer_dma_to_memory<M: xl1200_emu::bus::MemoryWriter>(&mut self, ram: &mut M, dest_addr: Address) -> usize {
        let bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize);
        let words_to_copy = bytes_to_copy / 4;
        let actual_bytes = words_to_copy * 4;

        for i in 0..words_to_copy {
            let offset = i * 4;
            let b0 = self.data_fifo[offset] as u32;
            let b1 = self.data_fifo[offset + 1] as u32;
            let b2 = self.data_fifo[offset + 2] as u32;
            let b3 = self.data_fifo[offset + 3] as u32;
            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

            let target = dest_addr + (i as u32);
            ram.write_word(target.as_u32(), Word::new(CdrCode::Next, DataType::Fixnum, val));
        }

        self.dma_byte_count = self.dma_byte_count.saturating_sub(actual_bytes as u32);
        self.data_fifo.drain(0..actual_bytes);
        actual_bytes
    }
}

// ============================================================================
// F9: Merlin ESDI Clean Register Stub
// ============================================================================

pub const MERLIN_ESDI_CSR_ADDR: u32 = 0x0088c0e8;

#[derive(Debug, Default)]
pub struct MerlinEsdiStub {
    pub csr: u32,
    pub read_count: usize,
}

impl MerlinEsdiStub {
    pub fn read_csr(&mut self) -> u32 {
        self.read_count += 1;
        // Clean ready / no drive attached status: Ready=1, Busy=0, Fault=0
        0x0000_0001
    }

    pub fn write_csr(&mut self, val: u32) {
        self.csr = val;
    }
}

// ============================================================================
// F10: 1280x1024 1-Bit Framebuffer Memory Mapping
// ============================================================================

pub const FB_BASE_ADDR: u32 = 0x00880000;
pub const FB_END_ADDR: u32 = 0x008A7FFF;
pub const FB_WIDTH: usize = 1280;
pub const FB_HEIGHT: usize = 1024;
pub const FB_STRIDE_WORDS: usize = 40; // 40 32-bit words = 160 bytes per scanline
pub const FB_STRIDE_BYTES: usize = 160;
pub const FB_TOTAL_BYTES: usize = FB_STRIDE_BYTES * FB_HEIGHT; // 163,840 bytes = 160 pages

pub struct MerlinFramebuffer {
    pub memory: [u8; FB_TOTAL_BYTES],
    pub dirty_lines: [bool; FB_HEIGHT],
}

impl Default for MerlinFramebuffer {
    fn default() -> Self {
        Self {
            memory: [0u8; FB_TOTAL_BYTES],
            dirty_lines: [false; FB_HEIGHT],
        }
    }
}

impl MerlinFramebuffer {
    pub fn set_pixel(&mut self, x: usize, y: usize, black: bool) {
        if x >= FB_WIDTH || y >= FB_HEIGHT {
            return;
        }
        let line_offset = y * FB_STRIDE_BYTES;
        let byte_offset = line_offset + (x / 8);
        let bit_mask = 1 << (7 - (x % 8));

        if black {
            self.memory[byte_offset] |= bit_mask;
        } else {
            self.memory[byte_offset] &= !bit_mask;
        }
        self.dirty_lines[y] = true;
    }

    pub fn get_pixel(&self, x: usize, y: usize) -> bool {
        if x >= FB_WIDTH || y >= FB_HEIGHT {
            return false;
        }
        let line_offset = y * FB_STRIDE_BYTES;
        let byte_offset = line_offset + (x / 8);
        let bit_mask = 1 << (7 - (x % 8));
        (self.memory[byte_offset] & bit_mask) != 0
    }

    pub fn write_word(&mut self, addr: Address, word: Word) -> bool {
        let pma = addr.as_u32();
        if (FB_BASE_ADDR..=FB_END_ADDR).contains(&pma) {
            let offset = (pma - FB_BASE_ADDR) as usize;
            if offset + 3 < FB_TOTAL_BYTES {
                let data = word.data();
                self.memory[offset] = (data >> 24) as u8;
                self.memory[offset + 1] = (data >> 16) as u8;
                self.memory[offset + 2] = (data >> 8) as u8;
                self.memory[offset + 3] = data as u8;
                let line = offset / FB_STRIDE_BYTES;
                if line < FB_HEIGHT {
                    self.dirty_lines[line] = true;
                }
                return true;
            }
        }
        false
    }
}

// ============================================================================
// F11: SLB Console Packet & Keystroke Translation
// ============================================================================

pub const SLB_PORT_ADDR: u32 = 0x00880020;

pub mod slb_packet {
    pub const TYPE_KEY_DOWN: u16 = 0x4000;
    pub const TYPE_KEY_UP: u16 = 0x5000;
    pub const TYPE_MOUSE_MOVE: u16 = 0x2000;
    pub const TYPE_MOUSE_SWITCH: u16 = 0x3000;
}

pub mod symbolics_key {
    pub const SELECT: u8 = 0x01;
    pub const NETWORK: u8 = 0x02;
    pub const FUNCTION: u8 = 0x03;
    pub const REFRESH: u8 = 0x04;
    pub const ABORT: u8 = 0x05;
    pub const BREAK: u8 = 0x06;
    pub const RESUME: u8 = 0x07;
    pub const CLEAR_INPUT: u8 = 0x08;
    pub const SPACE: u8 = 0x20;
    pub const RETURN: u8 = 0x0D;
}

#[derive(Debug, Default)]
pub struct ConsoleSlbQueue {
    pub queue: Vec<u16>,
    pub max_capacity: usize,
}

impl ConsoleSlbQueue {
    pub fn new(capacity: usize) -> Self {
        Self {
            queue: Vec::with_capacity(capacity),
            max_capacity: capacity,
        }
    }

    pub fn enqueue_key_down(&mut self, scancode: u8) -> bool {
        if self.queue.len() >= self.max_capacity {
            return false;
        }
        self.queue.push(slb_packet::TYPE_KEY_DOWN | (scancode as u16));
        true
    }

    pub fn enqueue_key_up(&mut self, scancode: u8) -> bool {
        if self.queue.len() >= self.max_capacity {
            return false;
        }
        self.queue.push(slb_packet::TYPE_KEY_UP | (scancode as u16));
        true
    }

    pub fn enqueue_mouse_move(&mut self, dx: i8, dy: i8) -> bool {
        if self.queue.len() >= self.max_capacity {
            return false;
        }
        let delta = ((dx as u16 & 0xFF) << 8) | (dy as u16 & 0xFF);
        self.queue.push(slb_packet::TYPE_MOUSE_MOVE | (delta & 0x0FFF));
        true
    }

    pub fn pop_packet(&mut self) -> Option<u16> {
        if self.queue.is_empty() {
            None
        } else {
            Some(self.queue.remove(0))
        }
    }
}

// ============================================================================
// F12: Z8530 SCC Serial UART Controller & Baud Timing
// ============================================================================

pub const Z8530_UART_BASE: u32 = 0x00880200;

#[derive(Debug)]
pub struct Z8530Uart {
    pub wr: [u8; 16],
    pub rr: [u8; 16],
    pub tx_buffer: Vec<u8>,
    pub rx_fifo: Vec<u8>,
    pub reg_pointer: u8,
}

impl Default for Z8530Uart {
    fn default() -> Self {
        let mut u = Self {
            wr: [0u8; 16],
            rr: [0u8; 16],
            tx_buffer: Vec::new(),
            rx_fifo: Vec::new(),
            reg_pointer: 0,
        };
        u.reset();
        u
    }
}

impl Z8530Uart {
    pub fn reset(&mut self) {
        self.wr = [0u8; 16];
        self.rr = [0u8; 16];
        self.rr[0] = 0x04; // Tx Buffer Empty (bit 2)
        self.reg_pointer = 0;
    }

    pub fn write_control(&mut self, val: u8) {
        if self.reg_pointer == 0 {
            let cmd = (val >> 3) & 0x7;
            let reg = val & 0x07;
            if cmd == 0 {
                self.reg_pointer = reg;
            } else if cmd == 1 {
                self.reg_pointer = 8 | reg;
            }
        } else {
            let reg = self.reg_pointer as usize;
            self.wr[reg] = val;
            self.reg_pointer = 0;
        }
    }

    pub fn read_status(&mut self) -> u8 {
        let mut status = self.rr[0];
        if !self.rx_fifo.is_empty() {
            status |= 0x01; // Rx Character Available (bit 0)
        } else {
            status &= !0x01;
        }
        status |= 0x04; // Tx Buffer Empty (bit 2)
        self.rr[0] = status;
        status
    }

    pub fn write_data(&mut self, byte: u8) {
        self.tx_buffer.push(byte);
    }

    pub fn read_data(&mut self) -> Option<u8> {
        if self.rx_fifo.is_empty() {
            None
        } else {
            Some(self.rx_fifo.remove(0))
        }
    }

    pub fn calculate_baud_time_constant(clock_hz: u32, baud: u32, clock_mode: u32) -> Option<u16> {
        if baud == 0 || clock_mode == 0 {
            return None;
        }
        let denom = 2 * baud * clock_mode;
        if clock_hz < denom * 2 {
            return None;
        }
        Some(((clock_hz / denom) - 2) as u16)
    }
}

// ============================================================================
// F13: NXP1000 Headless Serial Console & Ctrl-_ Escapes
// ============================================================================

pub const CTRL_UNDERSCORE: u8 = 0x1F;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DebugSwitchPosition {
    Normal,
    Debug,
}

#[derive(Debug)]
pub struct Nxp1000SerialConsole {
    pub debug_switch: DebugSwitchPosition,
    pub escape_active: bool,
    pub output_stream: Vec<u8>,
    pub input_stream: Vec<u8>,
}

impl Default for Nxp1000SerialConsole {
    fn default() -> Self {
        Self {
            debug_switch: DebugSwitchPosition::Normal,
            escape_active: false,
            output_stream: Vec::new(),
            input_stream: Vec::new(),
        }
    }
}

impl Nxp1000SerialConsole {
    pub fn feed_char(&mut self, c: u8) -> Option<u8> {
        if self.escape_active {
            self.escape_active = false;
            match c {
                b'a' | b'A' => Some(symbolics_key::ABORT),
                b'b' | b'B' => Some(symbolics_key::BREAK),
                b's' | b'S' => Some(symbolics_key::SELECT),
                b'n' | b'N' => Some(symbolics_key::NETWORK),
                b'h' | b'H' => Some(0x3F), // Help '?'
                b'f' | b'F' => Some(symbolics_key::FUNCTION),
                b'r' | b'R' => Some(symbolics_key::REFRESH),
                _ => Some(c),
            }
        } else if c == CTRL_UNDERSCORE {
            self.escape_active = true;
            None
        } else {
            Some(c)
        }
    }
}

// ============================================================================
// F14: EPROM Bus Swapping & Call Indirection Resolver
// ============================================================================

pub struct EpromBusUtils;

impl EpromBusUtils {
    pub fn swap_eprom_low16(raw: u32) -> u32 {
        let low16 = raw & 0xFFFF;
        let high16 = raw & 0xFFFF_0000;
        let swapped = ((low16 & 0xFF) << 8) | ((low16 >> 8) & 0xFF);
        high16 | swapped
    }

    pub fn resolve_call_target(raw_addr: u32) -> Address {
        if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
            let offset = raw_addr & 0x7_FFFF;
            Address::BOOT_ROM_START + offset
        } else if raw_addr >= Address::ZONE31_VMA_BASE {
            Address(raw_addr & 0x07FF_FFFF)
        } else {
            Address(raw_addr)
        }
    }
}

// ============================================================================
// F15 & F16 & F17: Motherboard Bus Integration & Genuine Reset Stepping
// ============================================================================

pub fn get_workspace_root() -> PathBuf {
    let manifest_dir = Path::new(env!("CARGO_MANIFEST_DIR"));
    manifest_dir
        .parent()
        .expect("crates parent")
        .parent()
        .expect("workspace root")
        .to_path_buf()
}

pub fn load_authentic_rom() -> Result<RomImage, String> {
    let workspace = get_workspace_root();
    let rom_path = workspace.join("ivory-fep-roms").join("fep330").join("rom.dump");
    if !rom_path.exists() {
        return Err(format!("rom.dump not found at {}", rom_path.display()));
    }
    RomImage::from_dump_file(&rom_path).map_err(|e| format!("Rom load error: {}", e))
}

pub fn load_authentic_kernel() -> Result<KernelPackage, String> {
    let workspace = get_workspace_root();
    let kernel_path = workspace.join("docs").join("reference").join("macivory").join("fep").join("IFEP-Kernel");
    if !kernel_path.exists() {
        return Err(format!("IFEP-Kernel not found at {}", kernel_path.display()));
    }
    KernelPackage::load_from_file(&kernel_path)
}
