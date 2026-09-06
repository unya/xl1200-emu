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

/// Words per Ivory page on physical Ivory hardware (256 words = 1024 bytes payload).
pub const WORDS_PER_PAGE: u32 = 256;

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
pub enum DiskBacking {
    File { path: PathBuf, file: File },
    Memory(Vec<u8>),
}

/// Virtual Embedded Disk Channel.
pub struct DiskChannel {
    pub base_addr: Address,
    pub unit: u32,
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
        let status_queue = EmbQueue::init(bus, sts_queue_addr, 4, 32, -1);

        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(cmd_queue_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(sts_queue_addr)));

        Self {
            base_addr,
            unit,
            number_of_pages,
            command_queue,
            status_queue,
            backing,
        }
    }

    /// Create in-memory blank disk (default: 8192 pages = 8 MiB).
    pub fn new_memory(bus: &mut SystemBus, base_addr: Address, unit: u32, pages: u32) -> Self {
        let size_bytes = (pages * WORDS_PER_PAGE * 4) as usize;
        let mem = vec![0u8; size_bytes];
        Self::init(bus, base_addr, unit, pages, DiskBacking::Memory(mem))
    }

    /// Create file-backed virtual disk.
    pub fn new_file(
        bus: &mut SystemBus,
        base_addr: Address,
        unit: u32,
        path: PathBuf,
    ) -> Result<Self, std::io::Error> {
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .open(&path)?;

        let metadata = file.metadata()?;
        let pages = ((metadata.len() as u32) / (WORDS_PER_PAGE * 4)).max(1024);

        Ok(Self::init(
            bus,
            base_addr,
            unit,
            pages,
            DiskBacking::File { path, file },
        ))
    }

    /// Process incoming commands from `command_queue` and return results on `status_queue`.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        while let Some(cmd_ptr) = self.command_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            // Command structure:
            // [0]: id
            // [1]: sync
            // [2]: op (low 3 bits: cmd)
            // [3]: page
            // [4]: count
            // [5]: n_addresses
            // [6]: status (out)
            // [7]: error_code (out)
            // [8]: address_pairs[0].address
            // [9]: address_pairs[0].n_words
            let op_word = bus.read_word(cmd_addr + 2).data();
            let cmd = DiskCmd::from(op_word & 0x7);
            let page = bus.read_word(cmd_addr + 3).data();
            let count = bus.read_word(cmd_addr + 4).data();
            let n_addresses = bus.read_word(cmd_addr + 5).data();

            let mut status = DiskStatus::Won;
            let mut error_code = 0u32;

            match cmd {
                DiskCmd::Read => {
                    if n_addresses > 0 {
                        let buf_ptr = bus.read_word(cmd_addr + 8).data();
                        let buf_addr = from_emb_ptr(buf_ptr);
                        let words_to_read = count * WORDS_PER_PAGE;
                        let byte_offset = (page * WORDS_PER_PAGE * 4) as u64;

                        match &mut self.backing {
                            DiskBacking::Memory(mem) => {
                                let start = byte_offset as usize;
                                let end = start + (words_to_read * 4) as usize;
                                if end <= mem.len() {
                                    for i in 0..words_to_read {
                                        let offset = start + (i as usize) * 4;
                                        let b0 = mem[offset] as u32;
                                        let b1 = mem[offset + 1] as u32;
                                        let b2 = mem[offset + 2] as u32;
                                        let b3 = mem[offset + 3] as u32;
                                        let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
                                        bus.write_word(buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, val));
                                    }
                                } else {
                                    status = DiskStatus::Lost;
                                    error_code = 5; // I/O error
                                }
                            }
                            DiskBacking::File { file, .. } => {
                                if file.seek(SeekFrom::Start(byte_offset)).is_ok() {
                                    let mut raw_bytes = vec![0u8; (words_to_read * 4) as usize];
                                    if file.read_exact(&mut raw_bytes).is_ok() {
                                        for i in 0..words_to_read {
                                            let off = (i as usize) * 4;
                                            let val = u32::from_be_bytes([raw_bytes[off], raw_bytes[off+1], raw_bytes[off+2], raw_bytes[off+3]]);
                                            bus.write_word(buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, val));
                                        }
                                    } else {
                                        status = DiskStatus::Lost;
                                        error_code = 5;
                                    }
                                } else {
                                    status = DiskStatus::Lost;
                                    error_code = 5;
                                }
                            }
                        }
                    }
                }
                DiskCmd::Write => {
                    if n_addresses > 0 {
                        let buf_ptr = bus.read_word(cmd_addr + 8).data();
                        let buf_addr = from_emb_ptr(buf_ptr);
                        let words_to_write = count * WORDS_PER_PAGE;
                        let byte_offset = (page * WORDS_PER_PAGE * 4) as u64;

                        match &mut self.backing {
                            DiskBacking::Memory(mem) => {
                                let start = byte_offset as usize;
                                let end = start + (words_to_write * 4) as usize;
                                if end > mem.len() {
                                    mem.resize(end, 0);
                                }
                                for i in 0..words_to_write {
                                    let val = bus.read_word(buf_addr + i).data();
                                    let bytes = val.to_be_bytes();
                                    let off = start + (i as usize) * 4;
                                    mem[off..off+4].copy_from_slice(&bytes);
                                }
                            }
                            DiskBacking::File { file, .. } => {
                                if file.seek(SeekFrom::Start(byte_offset)).is_ok() {
                                    let mut raw_bytes = Vec::with_capacity((words_to_write * 4) as usize);
                                    for i in 0..words_to_write {
                                        let val = bus.read_word(buf_addr + i).data();
                                        raw_bytes.extend_from_slice(&val.to_be_bytes());
                                    }
                                    if file.write_all(&raw_bytes).is_err() {
                                        status = DiskStatus::Lost;
                                        error_code = 5;
                                    }
                                } else {
                                    status = DiskStatus::Lost;
                                    error_code = 5;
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

            // Write status & error code to command block
            bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, status as u32));
            bus.write_word(cmd_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, error_code));

            // Push completed command to status queue
            self.status_queue.put_word(bus, cmd_ptr);
        }
    }
}
