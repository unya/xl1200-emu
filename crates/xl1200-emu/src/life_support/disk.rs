//! Embedded Virtual Disk Channel (`EmbDiskChannel`, Type 1).
//!
//! Replicates `EmbDiskChannel` from `docs/reference/macivory/substrate/embed.h`,
//! `genera-original/sun/sun-ux-support/src/ivory_disk.c`, and `genera-original/sys.sct/embedding/`.

use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_DISK_CHANNEL_TYPE: u32 = 1;

/// Bytes per Ivory page on disk.
pub const FEP_PAGE_SIZE: u64 = 1280;

/// 32-bit untagged buffered mode words per page (320 words * 4 bytes = 1280 bytes).
pub const WORDS_PER_PAGE_32: u32 = 320;

/// 40-bit tagged mode words per page (256 words * 5 bytes = 1280 bytes).
pub const WORDS_PER_PAGE_40: u32 = 256;

/// Words per Ivory page on physical Ivory hardware (legacy alias, 256 words).
pub const WORDS_PER_PAGE: u32 = 256;

/// Apple Partition Map (APM) byte offset for FEP0 partition in MacIvory_Virginal_9GB.img.
pub const MACIVORY_APM_FEP0_OFFSET: u64 = 0x87d4_bb00;

/// Byte offset for FEP0 partition in raw HFS partition dump (macivory_fep0.raw).
pub const HFS_RAW_FEP0_OFFSET: u64 = 1024;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum DiskCmd {
    Read = 1,
    Write = 2,
    Reset = 3,
    Initialize = 4,
    Unknown(u32),
}

impl From<u32> for DiskCmd {
    fn from(val: u32) -> Self {
        match val {
            1 => DiskCmd::Read,
            2 => DiskCmd::Write,
            3 => DiskCmd::Reset,
            4 => DiskCmd::Initialize,
            other => DiskCmd::Unknown(other),
        }
    }
}

impl DiskCmd {
    pub fn opcode(self) -> u32 {
        match self {
            DiskCmd::Read => 1,
            DiskCmd::Write => 2,
            DiskCmd::Reset => 3,
            DiskCmd::Initialize => 4,
            DiskCmd::Unknown(u) => u,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum DiskStatus {
    Won = 1,
    Lost = 2,
    Abort = 3,
}

/// Backing store for virtual disk: either an open file or an in-memory buffer.
#[derive(Debug)]
pub enum DiskBacking {
    File { path: PathBuf, file: File },
    Memory(Vec<u8>),
}

/// Virtual Embedded Disk Channel.
pub struct DiskChannel {
    pub base_addr: Address,
    pub unit: u32,
    pub base_offset: u64,
    pub number_of_pages: u32,
    pub command_queue: EmbQueue,
    pub status_queue: EmbQueue,
    pub backing: DiskBacking,
}

impl DiskChannel {
    /// Initialize a DiskChannel in shared memory.
    pub fn init(
        bus: &mut SystemBus,
        base_addr: Address,
        unit: u32,
        base_offset: u64,
        number_of_pages: u32,
        backing: DiskBacking,
    ) -> Self {
        // DiskChannel header:
        // [0]: type = 1
        // [1]: unit
        // [2]: next = NULL
        // [3]: number_of_pages
        // [4]: command_queue
        // [5]: status_queue
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_DISK_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, unit));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, number_of_pages));

        let cmd_queue_addr = base_addr + 32;
        let sts_queue_addr = base_addr + 96;

        let command_queue = EmbQueue::init(bus, cmd_queue_addr, 4, 32, -1);
        let status_queue = EmbQueue::init(bus, sts_queue_addr, 4, 32, 4);

        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(cmd_queue_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(sts_queue_addr)));

        Self {
            base_addr,
            unit,
            base_offset,
            number_of_pages,
            command_queue,
            status_queue,
            backing,
        }
    }

    /// Create in-memory blank disk (default: 8192 pages = 10,485,760 bytes).
    pub fn new_memory(bus: &mut SystemBus, base_addr: Address, unit: u32, pages: u32) -> Self {
        let size_bytes = (pages as u64 * FEP_PAGE_SIZE) as usize;
        let mem = vec![0u8; size_bytes];
        Self::init(bus, base_addr, unit, 0, pages, DiskBacking::Memory(mem))
    }

    /// Create in-memory disk with explicit base offset and preloaded memory backing.
    pub fn new_memory_with_offset(
        bus: &mut SystemBus,
        base_addr: Address,
        unit: u32,
        base_offset: u64,
        pages: u32,
        mem: Vec<u8>,
    ) -> Self {
        Self::init(bus, base_addr, unit, base_offset, pages, DiskBacking::Memory(mem))
    }

    /// Create file-backed virtual disk with automatic APM and raw partition offset detection.
    pub fn new_file(
        bus: &mut SystemBus,
        base_addr: Address,
        unit: u32,
        path: PathBuf,
    ) -> Result<Self, std::io::Error> {
        let mut file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .open(&path)
            .or_else(|_| OpenOptions::new().read(true).open(&path))?;

        let metadata = file.metadata()?;
        let file_len = metadata.len();

        let mut header = [0u8; 512];
        let _ = file.seek(SeekFrom::Start(0));
        let bytes_read = file.read(&mut header).unwrap_or(0);

        let (base_offset, pages) = if bytes_read >= 2 && &header[0..2] == b"ER" {
            // Apple Partition Map (APM) image: check 0x87d4bb00 + 65 * 1280 (0x87d60000)
            let mut fepd = [0u8; 4];
            if file.seek(SeekFrom::Start(MACIVORY_APM_FEP0_OFFSET + 65 * FEP_PAGE_SIZE)).is_ok()
                && file.read_exact(&mut fepd).is_ok()
                && (&fepd == b"DPEF" || &fepd == b"FEPD")
            {
                let p = 1_675_873u32;
                (MACIVORY_APM_FEP0_OFFSET, p)
            } else {
                (0, (file_len / FEP_PAGE_SIZE).max(1024) as u32)
            }
        } else {
            // Raw partition file: check offset 1024 + 65 * 1280 (84,224)
            let mut fepd = [0u8; 4];
            if file_len > HFS_RAW_FEP0_OFFSET + 65 * FEP_PAGE_SIZE
                && file.seek(SeekFrom::Start(HFS_RAW_FEP0_OFFSET + 65 * FEP_PAGE_SIZE)).is_ok()
                && file.read_exact(&mut fepd).is_ok()
                && (&fepd == b"FPEF" || &fepd == b"FEPF" || &fepd == b"DPEF" || &fepd == b"FEPD")
            {
                let p = ((file_len.saturating_sub(HFS_RAW_FEP0_OFFSET)) / FEP_PAGE_SIZE).max(1024) as u32;
                (HFS_RAW_FEP0_OFFSET, p)
            } else {
                (0, (file_len / FEP_PAGE_SIZE).max(1024) as u32)
            }
        };

        Ok(Self::init(
            bus,
            base_addr,
            unit,
            base_offset,
            pages,
            DiskBacking::File { path, file },
        ))
    }

    /// Process incoming commands from `command_queue` and return results on `status_queue`.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        let mut commands_completed = 0;

        while let Some(cmd_ptr) = self.command_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            // Command structure:
            // [0]: id
            // [1]: sync
            // [2]: op (low 3 bits: cmd, bit 3: tagged, bit 4: buffered)
            // [3]: page
            // [4]: count
            // [5]: n_addresses
            // [6]: status (out)
            // [7]: error_code (out)
            // [8 + 2*i]: address
            // [9 + 2*i]: n_words
            let op_word = bus.read_word(cmd_addr + 2).data();
            let cmd = DiskCmd::from(op_word & 0x7);
            let is_tagged = (op_word & 0x08) != 0;
            let page = bus.read_word(cmd_addr + 3).data();
            let count = bus.read_word(cmd_addr + 4).data();
            let n_addresses = bus.read_word(cmd_addr + 5).data() as usize;

            let mut status = DiskStatus::Won;
            let mut error_code = 0u32;

            let is_oob = page.checked_add(count).is_none_or(|end| end > self.number_of_pages);
            if is_oob {
                status = DiskStatus::Lost;
                error_code = 5; // EIO
            } else {
                match cmd {
                    DiskCmd::Read => {
                        let mut current_offset = self.base_offset + (page as u64) * FEP_PAGE_SIZE;
                        let daps_to_process = n_addresses.min(16);
                        for dap_idx in 0..daps_to_process {
                            let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
                            let buf_ptr = bus.read_word(dap_addr).data();
                            let mut n_words = bus.read_word(dap_addr + 1).data() as usize;
                            if n_words == 0 && n_addresses == 1 {
                                n_words = (count * if is_tagged { WORDS_PER_PAGE_40 } else { WORDS_PER_PAGE_32 }) as usize;
                            }
                            if buf_ptr == NULL_EMB_PTR || n_words == 0 {
                                continue;
                            }
                            let buf_addr = from_emb_ptr(buf_ptr);

                            if !is_tagged {
                                // 32-bit untagged: 4 bytes per word
                                let bytes_needed = n_words * 4;
                                match &mut self.backing {
                                    DiskBacking::Memory(mem) => {
                                        let start = current_offset as usize;
                                        let end = start + bytes_needed;
                                        if end <= mem.len() {
                                            for i in 0..n_words {
                                                let off = start + i * 4;
                                                let val = u32::from_be_bytes([mem[off], mem[off + 1], mem[off + 2], mem[off + 3]]);
                                                bus.write_word(buf_addr + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
                                            }
                                            current_offset += bytes_needed as u64;
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                    DiskBacking::File { file, .. } => {
                                        if file.seek(SeekFrom::Start(current_offset)).is_ok() {
                                            let mut raw_bytes = vec![0u8; bytes_needed];
                                            if file.read_exact(&mut raw_bytes).is_ok() {
                                                for i in 0..n_words {
                                                    let off = i * 4;
                                                    let val = u32::from_be_bytes([raw_bytes[off], raw_bytes[off + 1], raw_bytes[off + 2], raw_bytes[off + 3]]);
                                                    bus.write_word(buf_addr + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
                                                }
                                                current_offset += bytes_needed as u64;
                                            } else {
                                                status = DiskStatus::Lost;
                                                error_code = 5;
                                                break;
                                            }
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                }
                            } else {
                                // 40-bit tagged: 5 bytes per word [b0, b1, b2, b3, tag_byte]
                                let bytes_needed = n_words * 5;
                                match &mut self.backing {
                                    DiskBacking::Memory(mem) => {
                                        let start = current_offset as usize;
                                        let end = start + bytes_needed;
                                        if end <= mem.len() {
                                            for i in 0..n_words {
                                                let off = start + i * 5;
                                                let val = u32::from_be_bytes([mem[off], mem[off + 1], mem[off + 2], mem[off + 3]]);
                                                let tag_byte = mem[off + 4];
                                                let cdr = CdrCode::from_bits((tag_byte >> 6) & 0x3);
                                                let dtp = DataType::from_bits(tag_byte & 0x3F);
                                                bus.write_word(buf_addr + (i as u32), Word::new(cdr, dtp, val));
                                            }
                                            current_offset += bytes_needed as u64;
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                    DiskBacking::File { file, .. } => {
                                        if file.seek(SeekFrom::Start(current_offset)).is_ok() {
                                            let mut raw_bytes = vec![0u8; bytes_needed];
                                            if file.read_exact(&mut raw_bytes).is_ok() {
                                                for i in 0..n_words {
                                                    let off = i * 5;
                                                    let val = u32::from_be_bytes([raw_bytes[off], raw_bytes[off + 1], raw_bytes[off + 2], raw_bytes[off + 3]]);
                                                    let tag_byte = raw_bytes[off + 4];
                                                    let cdr = CdrCode::from_bits((tag_byte >> 6) & 0x3);
                                                    let dtp = DataType::from_bits(tag_byte & 0x3F);
                                                    bus.write_word(buf_addr + (i as u32), Word::new(cdr, dtp, val));
                                                }
                                                current_offset += bytes_needed as u64;
                                            } else {
                                                status = DiskStatus::Lost;
                                                error_code = 5;
                                                break;
                                            }
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    DiskCmd::Write => {
                        let mut current_offset = self.base_offset + (page as u64) * FEP_PAGE_SIZE;
                        let daps_to_process = n_addresses.min(16);
                        for dap_idx in 0..daps_to_process {
                            let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
                            let buf_ptr = bus.read_word(dap_addr).data();
                            let mut n_words = bus.read_word(dap_addr + 1).data() as usize;
                            if n_words == 0 && n_addresses == 1 {
                                n_words = (count * if is_tagged { WORDS_PER_PAGE_40 } else { WORDS_PER_PAGE_32 }) as usize;
                            }
                            if buf_ptr == NULL_EMB_PTR || n_words == 0 {
                                continue;
                            }
                            let buf_addr = from_emb_ptr(buf_ptr);

                            if !is_tagged {
                                let bytes_needed = n_words * 4;
                                match &mut self.backing {
                                    DiskBacking::Memory(mem) => {
                                        let start = current_offset as usize;
                                        let end = start + bytes_needed;
                                        if end > mem.len() {
                                            mem.resize(end, 0);
                                        }
                                        for i in 0..n_words {
                                            let val = bus.read_word(buf_addr + (i as u32)).data();
                                            let off = start + i * 4;
                                            mem[off..off + 4].copy_from_slice(&val.to_be_bytes());
                                        }
                                        current_offset += bytes_needed as u64;
                                    }
                                    DiskBacking::File { file, .. } => {
                                        if file.seek(SeekFrom::Start(current_offset)).is_ok() {
                                            let mut raw_bytes = Vec::with_capacity(bytes_needed);
                                            for i in 0..n_words {
                                                let val = bus.read_word(buf_addr + (i as u32)).data();
                                                raw_bytes.extend_from_slice(&val.to_be_bytes());
                                            }
                                            if file.write_all(&raw_bytes).is_ok() {
                                                current_offset += bytes_needed as u64;
                                            } else {
                                                status = DiskStatus::Lost;
                                                error_code = 5;
                                                break;
                                            }
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                }
                            } else {
                                let bytes_needed = n_words * 5;
                                match &mut self.backing {
                                    DiskBacking::Memory(mem) => {
                                        let start = current_offset as usize;
                                        let end = start + bytes_needed;
                                        if end > mem.len() {
                                            mem.resize(end, 0);
                                        }
                                        for i in 0..n_words {
                                            let w = bus.read_word(buf_addr + (i as u32));
                                            let tag_byte = ((w.cdr().as_bits() & 0x3) << 6) | (w.tag().as_bits() & 0x3F);
                                            let off = start + i * 5;
                                            mem[off..off + 4].copy_from_slice(&w.data().to_be_bytes());
                                            mem[off + 4] = tag_byte;
                                        }
                                        current_offset += bytes_needed as u64;
                                    }
                                    DiskBacking::File { file, .. } => {
                                        if file.seek(SeekFrom::Start(current_offset)).is_ok() {
                                            let mut raw_bytes = Vec::with_capacity(bytes_needed);
                                            for i in 0..n_words {
                                                let w = bus.read_word(buf_addr + (i as u32));
                                                let tag_byte = ((w.cdr().as_bits() & 0x3) << 6) | (w.tag().as_bits() & 0x3F);
                                                raw_bytes.extend_from_slice(&w.data().to_be_bytes());
                                                raw_bytes.push(tag_byte);
                                            }
                                            if file.write_all(&raw_bytes).is_ok() {
                                                current_offset += bytes_needed as u64;
                                            } else {
                                                status = DiskStatus::Lost;
                                                error_code = 5;
                                                break;
                                            }
                                        } else {
                                            status = DiskStatus::Lost;
                                            error_code = 5;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    DiskCmd::Reset | DiskCmd::Initialize => {
                        status = DiskStatus::Won;
                        error_code = 0;
                    }
                    _ => {
                        status = DiskStatus::Lost;
                        error_code = 22; // EINVAL
                    }
                }
            }

            // Write status & error code to command block
            bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, status as u32));
            bus.write_word(cmd_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, error_code));

            // Push completed command to status queue
            self.status_queue.put_word(bus, cmd_ptr);
            commands_completed += 1;
        }

        if commands_completed > 0 {
            let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
            let cur_sig = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
            bus.write_word(
                comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS,
                Word::new(CdrCode::Next, DataType::Fixnum, cur_sig | crate::life_support::comm_area::signal::DISK),
            );
        }
    }
}
