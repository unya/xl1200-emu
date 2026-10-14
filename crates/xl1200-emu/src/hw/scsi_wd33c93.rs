//! Western Digital WD33C93A SCSI Controller Emulation.
//!
//! Implements SASR (0x00884001), SCMD (0x00880600), Merlin DMA (0x0088a0e8),
//! Merlin Interrupt Acknowledge (0x0088ff86), SCSI CDB parsing (TUR, INQUIRY,
//! READ(6), READ(10)), 1,280-byte sector reading, and DMA transfer to guest physical RAM.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::collections::HashMap;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::sync::{Arc, Mutex};

// Motherboard physical PMA addresses (Zone 31)
pub const WD33C93_SASR_ADDR: u32 = 0x0088_4001; // 0o0042040001
pub const WD33C93_SCMD_ADDR: u32 = 0x0088_0600; // 0o0042003000
pub const WD33C93_PROBE_ADDR: u32 = 0x0088_0400; // 0o0042002000 (FEP diagnostic probe)
pub const MERLIN_SCSI_DMA_ADDR: u32 = 0x0088_A0E8; // 0o0042120350
pub const MERLIN_INT_ACK_ADDR: u32 = 0x0088_FF86; // 0o0042177606
pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x0088_0036; // 0o0042000066

// Sector geometry constants
pub const SECTOR_BYTES: usize = 1280;
pub const SECTOR_WORDS32: usize = 320;
pub const SECTOR_IVORY_WORDS: usize = 256;

/// Auxiliary Status Register (ASR) bit flags
pub mod asr {
    pub const INT: u8 = 1 << 7; // Bit 7: Interrupt pending
    pub const LST: u8 = 1 << 6; // Bit 6: Last byte transferred
    pub const BSY: u8 = 1 << 5; // Bit 5: SCSI core busy
    pub const CIP: u8 = 1 << 4; // Bit 4: Command in progress
    pub const DBR: u8 = 1 << 0; // Bit 0: Data buffer ready
}

/// WD33C93 controller commands (written to register 0x19)
pub mod scsi_cmd {
    pub const RESET: u8 = 0x00;
    pub const ABORT: u8 = 0x01;
    pub const DISCONNECT: u8 = 0x04;
    pub const SELECT_ATN_TRANSFER: u8 = 0x08;
    pub const TRANSFER_INFO: u8 = 0x20;
}

/// SCSI Command Descriptor Block (CDB) opcodes (internal reg 0x03)
pub mod cdb_opcode {
    pub const TEST_UNIT_READY: u8 = 0x00;
    pub const READ_6: u8 = 0x08;
    pub const INQUIRY: u8 = 0x12;
    pub const READ_10: u8 = 0x28;
}

/// SCSI status register codes (internal reg 0x18 / 0x17)
pub mod scsi_status {
    pub const RESET_ADVANCED_FEATURES: u8 = 0x01;
    pub const SUCCESS: u8 = 0x16; // Command complete
    pub const CHECK_CONDITION: u8 = 0x22;
    pub const UNEXPECTED_COMMAND: u8 = 0x40;
}

/// Abstract block device trait for virtual disks or in-memory sector stores.
pub trait ScsiBlockDevice: std::fmt::Debug + Send + Sync {
    /// Read a 1,280-byte sector at the specified Disk Page Number (DPN) / LBA.
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]>;

    /// Optional write support.
    fn write_sector(&mut self, _dpn: u32, _data: &[u8; SECTOR_BYTES]) -> Result<(), String> {
        Ok(())
    }
}

/// Raw byte-slice virtual disk device.
#[derive(Debug, Default, Clone)]
pub struct RawImageBlockDevice {
    pub data: Vec<u8>,
}

impl RawImageBlockDevice {
    pub fn new(data: Vec<u8>) -> Self {
        Self { data }
    }
}

impl ScsiBlockDevice for RawImageBlockDevice {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        let offset = dpn as usize * SECTOR_BYTES;
        if offset + SECTOR_BYTES <= self.data.len() {
            let mut buf = [0u8; SECTOR_BYTES];
            buf.copy_from_slice(&self.data[offset..offset + SECTOR_BYTES]);
            Some(buf)
        } else {
            None
        }
    }
}

impl ScsiBlockDevice for Vec<u8> {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        let offset = dpn as usize * SECTOR_BYTES;
        if offset + SECTOR_BYTES <= self.len() {
            let mut buf = [0u8; SECTOR_BYTES];
            buf.copy_from_slice(&self[offset..offset + SECTOR_BYTES]);
            Some(buf)
        } else {
            None
        }
    }
}

/// In-memory sector store for unit testing.
#[derive(Debug, Default, Clone)]
pub struct MemoryBlockDevice {
    pub sectors: HashMap<u32, [u8; SECTOR_BYTES]>,
}

impl MemoryBlockDevice {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn insert_sector(&mut self, dpn: u32, data: [u8; SECTOR_BYTES]) {
        self.sectors.insert(dpn, data);
    }
}

impl ScsiBlockDevice for MemoryBlockDevice {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        self.sectors.get(&dpn).copied()
    }

    fn write_sector(&mut self, dpn: u32, data: &[u8; SECTOR_BYTES]) -> Result<(), String> {
        self.sectors.insert(dpn, *data);
        Ok(())
    }
}

/// On-demand streaming file-backed block device for SCSI disks under 1GB memory limit.
pub struct FileBlockDevice {
    file: Mutex<File>,
    base_offset: u64,
    total_sectors: u32,
}

impl std::fmt::Debug for FileBlockDevice {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("FileBlockDevice")
            .field("base_offset", &self.base_offset)
            .field("total_sectors", &self.total_sectors)
            .finish()
    }
}

impl FileBlockDevice {
    pub fn open<P: AsRef<std::path::Path>>(path: P) -> Result<Self, std::io::Error> {
        let file = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(path.as_ref())
            .or_else(|_| std::fs::OpenOptions::new().read(true).open(path.as_ref()))?;
        let metadata = file.metadata()?;
        let file_len = metadata.len();
        let total_sectors = (file_len / (SECTOR_BYTES as u64)) as u32;
        Ok(Self {
            file: Mutex::new(file),
            base_offset: 0,
            total_sectors,
        })
    }

    pub fn with_offset(mut self, offset: u64) -> Self {
        self.base_offset = offset;
        self
    }

    pub fn total_sectors(&self) -> u32 {
        self.total_sectors
    }
}

impl ScsiBlockDevice for FileBlockDevice {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        if dpn >= self.total_sectors {
            return None;
        }
        let offset = self.base_offset + (dpn as u64) * (SECTOR_BYTES as u64);
        let mut file = self.file.lock().ok()?;
        file.seek(SeekFrom::Start(offset)).ok()?;
        let mut buf = [0u8; SECTOR_BYTES];
        file.read_exact(&mut buf).ok()?;
        Some(buf)
    }

    fn write_sector(&mut self, dpn: u32, data: &[u8; SECTOR_BYTES]) -> Result<(), String> {
        if dpn >= self.total_sectors {
            return Err("DPN out of bounds".to_string());
        }
        let offset = self.base_offset + (dpn as u64) * (SECTOR_BYTES as u64);
        let mut file = self.file.lock().map_err(|e| e.to_string())?;
        file.seek(SeekFrom::Start(offset)).map_err(|e| e.to_string())?;
        file.write_all(data).map_err(|e| e.to_string())?;
        Ok(())
    }
}

/// Western Digital WD33C93A SCSI Controller State Machine.
#[derive(Debug, Clone)]
pub struct Wd33c93Controller {
    /// Latched SASR register pointer (masked with 0x1F)
    pub sasr: u8,
    /// 32-byte internal register bank
    pub internal_regs: [u8; 32],
    /// Auxiliary Status Register
    pub asr: u8,
    /// Internal data FIFO
    pub data_fifo: Vec<u8>,
    /// Merlin DMA transfer byte counter
    pub dma_byte_count: u32,
    /// Merlin DMA destination memory address (PMA)
    pub dma_buffer_addr: u32,
    /// Merlin DMA channel armed/active flag
    pub dma_active: bool,
    /// External motherboard interrupt line asserted
    pub interrupt_asserted: bool,
    /// Attached virtual disk device
    pub attached_disk: Option<Arc<dyn ScsiBlockDevice>>,
    /// Cumulative count of SCSI commands executed
    pub command_count: u64,
    /// Cumulative count of sectors read from disk
    pub sectors_transferred: u64,
    /// Cumulative bytes transferred to RAM via DMA
    pub bytes_transferred: u64,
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
            attached_disk: None,
            command_count: 0,
            sectors_transferred: 0,
            bytes_transferred: 0,
        };
        c.reset();
        c
    }
}

impl Wd33c93Controller {
    pub fn new() -> Self {
        Self::default()
    }

    /// Attach a virtual disk backend.
    pub fn attach_disk<D: ScsiBlockDevice + 'static>(&mut self, disk: D) {
        self.attached_disk = Some(Arc::new(disk));
    }

    /// Attach an Arc-wrapped virtual disk backend.
    pub fn attach_disk_arc(&mut self, disk: Arc<dyn ScsiBlockDevice>) {
        self.attached_disk = Some(disk);
    }

    /// Detach current virtual disk.
    pub fn detach_disk(&mut self) {
        self.attached_disk = None;
    }

    /// Arm the Merlin DMA controller with destination buffer and byte count.
    pub fn arm_dma(&mut self, dest_addr: u32, byte_count: u32) {
        self.dma_buffer_addr = dest_addr;
        self.dma_byte_count = byte_count;
        self.dma_active = true;
    }

    /// Perform controller software/hardware reset.
    pub fn reset(&mut self) {
        self.sasr = 0;
        self.internal_regs = [0u8; 32];
        // Advanced Features status code 0x01 on reset
        self.internal_regs[0x17] = scsi_status::RESET_ADVANCED_FEATURES;
        self.internal_regs[0x18] = scsi_status::RESET_ADVANCED_FEATURES;
        self.asr = asr::INT | asr::DBR;
        self.interrupt_asserted = true;
        self.data_fifo.clear();
        self.dma_active = false;
    }

    /// Write to SASR (SCSI Address & Status Register).
    /// Bits <4:0> select the internal register pointer.
    pub fn write_sasr(&mut self, val: u8) {
        self.sasr = val & 0x1F;
    }

    /// Read from SASR: returns Auxiliary Status Register (ASR).
    pub fn read_sasr(&self) -> u8 {
        self.asr
    }

    /// Write to SCMD (SCSI Command & Data Register).
    pub fn write_scmd(&mut self, val: u8, disk: Option<&dyn ScsiBlockDevice>) {
        let reg = self.sasr as usize;
        self.internal_regs[reg] = val;

        // Destination ID aliasing: support both 0x15 (datasheet) and 0x16 (Symbolics FEP)
        if reg == 0x16 {
            self.internal_regs[0x15] = val;
        } else if reg == 0x15 {
            self.internal_regs[0x16] = val;
        }

        if reg == 0x19 {
            self.execute_command(val, disk);
        } else if reg == 0x18 || reg == 0x17 {
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
    }

    /// Convenience wrapper to write SCMD using the controller's attached disk.
    pub fn write_scmd_byte(&mut self, val: u8) {
        self.write_scmd(val, None);
    }

    /// Write to SCMD with any typed block device reference.
    pub fn write_scmd_dev<D: ScsiBlockDevice>(&mut self, val: u8, disk: Option<&D>) {
        self.write_scmd(val, disk.map(|d| d as &dyn ScsiBlockDevice));
    }

    /// Read from SCMD.
    /// Reading SCSI Status (0x18 / 0x17) deasserts ASR.INT and interrupt line.
    pub fn read_scmd(&mut self) -> u8 {
        let reg = self.sasr as usize;
        let val = self.internal_regs[reg];

        if reg == 0x18 || reg == 0x17 {
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
        val
    }

    /// Execute command written to Command Register (0x19).
    pub fn execute_command(&mut self, cmd: u8, disk: Option<&dyn ScsiBlockDevice>) {
        self.command_count += 1;
        match cmd {
            scsi_cmd::RESET => {
                self.reset();
            }
            scsi_cmd::SELECT_ATN_TRANSFER => {
                self.asr |= asr::CIP | asr::BSY;
                self.internal_regs[0x17] = 0;
                self.internal_regs[0x18] = 0;
                self.process_cdb(disk);
                self.asr &= !(asr::CIP | asr::BSY);
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
                if self.internal_regs[0x18] == 0 {
                    self.internal_regs[0x17] = scsi_status::SUCCESS;
                    self.internal_regs[0x18] = scsi_status::SUCCESS;
                }
            }
            _ => {
                self.internal_regs[0x17] = scsi_status::UNEXPECTED_COMMAND;
                self.internal_regs[0x18] = scsi_status::UNEXPECTED_COMMAND;
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
            }
        }
    }

    /// Process SCSI Command Descriptor Block stored in internal registers 0x03-0x0E.
    pub fn process_cdb(&mut self, disk: Option<&dyn ScsiBlockDevice>) {
        let opcode = self.internal_regs[0x03];
        match opcode {
            cdb_opcode::TEST_UNIT_READY => {
                self.internal_regs[0x17] = 0x00;
                self.internal_regs[0x18] = 0x00;
            }
            cdb_opcode::INQUIRY => {
                let mut inq = vec![0u8; 36];
                inq[0] = 0x00; // Direct access block device
                inq[1] = 0x80; // Removable medium
                inq[2] = 0x02; // ANSI SCSI-2
                inq[3] = 0x02; // Response format
                inq[4] = 31;   // Additional length (36 - 5)
                inq[8..16].copy_from_slice(b"SYMBOLIC");
                inq[16..32].copy_from_slice(b"XL1200 DISK     ");
                inq[32..36].copy_from_slice(b"0330");
                self.data_fifo = inq;
            }
            cdb_opcode::READ_6 => {
                let lba = (((self.internal_regs[0x04] & 0x1F) as u32) << 16)
                    | ((self.internal_regs[0x05] as u32) << 8)
                    | (self.internal_regs[0x06] as u32);
                let count = if self.internal_regs[0x07] == 0 {
                    256 // SCSI standard: count 0 indicates 256 sectors
                } else {
                    self.internal_regs[0x07] as u32
                };
                self.read_sectors_from_disk(disk, lba, count);
            }
            cdb_opcode::READ_10 => {
                let lba = ((self.internal_regs[0x05] as u32) << 24)
                    | ((self.internal_regs[0x06] as u32) << 16)
                    | ((self.internal_regs[0x07] as u32) << 8)
                    | (self.internal_regs[0x08] as u32);
                let count = ((self.internal_regs[0x09] as u32) << 8)
                    | (self.internal_regs[0x0A] as u32);
                self.read_sectors_from_disk(disk, lba, count);
            }
            _ => {
                self.internal_regs[0x17] = scsi_status::CHECK_CONDITION;
                self.internal_regs[0x18] = scsi_status::CHECK_CONDITION;
            }
        }
    }

    fn read_sectors_from_disk(
        &mut self,
        disk: Option<&dyn ScsiBlockDevice>,
        start_lba: u32,
        count: u32,
    ) {
        self.sectors_transferred += count as u64;
        self.data_fifo.clear();
        let effective_disk = disk.or(self.attached_disk.as_deref());
        for i in 0..count {
            let dpn = start_lba.saturating_add(i);
            if let Some(sector) = effective_disk.and_then(|d| d.read_sector(dpn)) {
                self.data_fifo.extend_from_slice(&sector);
            } else {
                // Unallocated or out-of-bounds sectors return 1,280 zero bytes
                self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
            }
        }
    }

    /// Perform Merlin DMA transfer from data FIFO to guest RAM.
    ///
    /// Copies 1,280-byte sectors (320 32-bit words = 256 Ivory words) from the
    /// FIFO head into RAM packed as Big-Endian 32-bit words with DataType::Fixnum.
    pub fn transfer_dma_to_memory<M: crate::bus::MemoryWriter>(
        &mut self,
        memory: &mut M,
        dest_addr: Address,
    ) -> usize {
        let bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize);
        let words_to_copy = bytes_to_copy / 4;
        let actual_bytes = words_to_copy * 4;

        let pma_base = if dest_addr.as_u32() >= Address::ZONE31_VMA_BASE {
            dest_addr.as_u32() & 0x07FF_FFFF
        } else {
            dest_addr.as_u32()
        };

        for i in 0..words_to_copy {
            let offset = i * 4;
            let b0 = self.data_fifo[offset] as u32;
            let b1 = self.data_fifo[offset + 1] as u32;
            let b2 = self.data_fifo[offset + 2] as u32;
            let b3 = self.data_fifo[offset + 3] as u32;
            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

            let target_pma = pma_base + (i as u32);
            if Address(target_pma).is_boot_rom() {
                // Boot ROM is read-only physical EPROM: ignore DMA writes to ROM space
                continue;
            }

            memory.write_word(
                target_pma,
                Word::new(CdrCode::Next, DataType::Fixnum, val),
            );
        }

        self.bytes_transferred += actual_bytes as u64;
        self.dma_byte_count = self.dma_byte_count.saturating_sub(actual_bytes as u32);
        self.data_fifo.drain(0..actual_bytes);
        actual_bytes
    }
}
