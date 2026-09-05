//! Embedded Host File Access Channel (`EmbHostFileChannel`, Type 7).
//!
//! Provides the guest (IFEP, FEP, Genera) with direct access to the host
//! filesystem, supporting both Macintosh HFS (`:dir:file`) and Unix POSIX (`/dir/file`) path styles.
//! Replicates `docs/reference/macivory/substrate/Host-File-Channel.c`.

use std::collections::HashMap;
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_HOST_FILE_CHANNEL_TYPE: u32 = 7;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum HostFileOpcode {
    Noop = 0,
    Startup = 1,
    Shutdown = 2,
    Open = 3,
    Close = 4,
    ReadData = 5,
    WriteData = 6,
    ReadDir = 7,
    Unknown(u32),
}

impl From<u32> for HostFileOpcode {
    fn from(val: u32) -> Self {
        match val {
            0 => HostFileOpcode::Noop,
            1 => HostFileOpcode::Startup,
            2 => HostFileOpcode::Shutdown,
            3 => HostFileOpcode::Open,
            4 => HostFileOpcode::Close,
            5 => HostFileOpcode::ReadData,
            6 => HostFileOpcode::WriteData,
            7 => HostFileOpcode::ReadDir,
            other => HostFileOpcode::Unknown(other),
        }
    }
}

impl HostFileOpcode {
    pub fn opcode(self) -> u32 {
        match self {
            HostFileOpcode::Noop => 0,
            HostFileOpcode::Startup => 1,
            HostFileOpcode::Shutdown => 2,
            HostFileOpcode::Open => 3,
            HostFileOpcode::Close => 4,
            HostFileOpcode::ReadData => 5,
            HostFileOpcode::WriteData => 6,
            HostFileOpcode::ReadDir => 7,
            HostFileOpcode::Unknown(u) => u,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum HostFileError {
    NoError = 0,
    UnknownOpCode = 1,
    UnknownOpenMode = 2,
    UnknownCloseMode = 3,
    BadReference = 4,
    NotAFile = 5,
    NotADirectory = 6,
    WrongDirection = 7,
    OutOfBounds = 8,
    FileNotFound = 9,
    EOF = 10,
    IOError = 11,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PathStyle {
    MacHFS,
    UnixPosix,
}

/// Active open file or directory on the host.
pub enum HostOpening {
    File { file: File, is_write: bool },
    Directory { entries: Vec<fs::DirEntry> },
}

/// Host File System Channel.
pub struct HostFileChannel {
    pub base_addr: Address,
    pub command_queue: EmbQueue,
    pub reply_queue: EmbQueue,
    pub root_dir: PathBuf,
    pub path_style: PathStyle,
    pub next_ref: u32,
    pub open_files: HashMap<u32, HostOpening>,
}

impl HostFileChannel {
    /// Initialize HostFileChannel in shared memory.
    pub fn init(
        bus: &mut SystemBus,
        base_addr: Address,
        root_dir: PathBuf,
        path_style: PathStyle,
    ) -> Self {
        let _ = fs::create_dir_all(&root_dir);

        // Header:
        // [0]: type = 7
        // [1]: unit = 0
        // [2]: next = NULL
        // [3]: command_queue
        // [4]: reply_queue
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_HOST_FILE_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        let cmd_queue_addr = base_addr + 32;
        let rpl_queue_addr = base_addr + 96;

        let command_queue = EmbQueue::init(bus, cmd_queue_addr, 4, 32, -1);
        let reply_queue = EmbQueue::init(bus, rpl_queue_addr, 4, 32, -1);

        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(cmd_queue_addr)));
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rpl_queue_addr)));

        Self {
            base_addr,
            command_queue,
            reply_queue,
            root_dir,
            path_style,
            next_ref: 1,
            open_files: HashMap::new(),
        }
    }

    /// Convert guest pathname string into host filesystem PathBuf.
    pub fn translate_path(&self, guest_path: &str) -> PathBuf {
        let mut path = guest_path.trim().to_string();
        if self.path_style == PathStyle::MacHFS {
            // Convert Mac colon delimiters to Unix slashes
            path = path.replace(':', "/");
        }
        let clean = path.trim_start_matches('/');
        self.root_dir.join(clean)
    }

    /// Read ASCII string from memory starting at word address.
    pub fn read_string_from_memory(bus: &SystemBus, addr: Address, len: usize) -> String {
        let mut bytes = Vec::with_capacity(len);
        let words = len.div_ceil(4);
        for i in 0..words {
            let val = bus.read_word(addr + (i as u32)).data();
            let b = val.to_be_bytes();
            for byte in b {
                if bytes.len() < len {
                    bytes.push(byte);
                }
            }
        }
        String::from_utf8_lossy(&bytes).to_string()
    }

    /// Write ASCII bytes to memory starting at word address.
    pub fn write_bytes_to_memory(bus: &mut SystemBus, addr: Address, bytes: &[u8]) {
        let chunks = bytes.chunks(4);
        for (i, chunk) in chunks.enumerate() {
            let mut b = [0u8; 4];
            b[..chunk.len()].copy_from_slice(chunk);
            let val = u32::from_be_bytes(b);
            bus.write_word(addr + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    /// Poll for commands on `command_queue` and dispatch responses to `reply_queue`.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        while let Some(cmd_ptr) = self.command_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            // Command Header:
            // [0]: opcode
            // [1]: uid
            // [2]: host_reference (in/out)
            // [3]: error_code (out)
            // [4]: host_error_code (out)
            let opcode_val = bus.read_word(cmd_addr + 0).data();
            let opcode = HostFileOpcode::from(opcode_val);

            let mut err = HostFileError::NoError;
            let mut host_err = 0u32;

            match opcode {
                HostFileOpcode::Noop | HostFileOpcode::Startup | HostFileOpcode::Shutdown => {
                    err = HostFileError::NoError;
                }
                HostFileOpcode::Open => {
                    // Open command fields:
                    // [5]: direction (0=Input, 1=Output, 2=Directory)
                    // [6]: pathname_length
                    // [7..]: pathname bytes
                    let direction = bus.read_word(cmd_addr + 5).data();
                    let path_len = bus.read_word(cmd_addr + 6).data() as usize;
                    let path_str = Self::read_string_from_memory(bus, cmd_addr + 7, path_len);
                    let target_path = self.translate_path(&path_str);

                    let ref_num = self.next_ref;
                    self.next_ref += 1;

                    match direction {
                        0 => {
                            // Input (read)
                            match File::open(&target_path) {
                                Ok(file) => {
                                    self.open_files.insert(ref_num, HostOpening::File { file, is_write: false });
                                    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, ref_num));
                                }
                                Err(_) => {
                                    err = HostFileError::FileNotFound;
                                    host_err = 2; // ENOENT
                                }
                            }
                        }
                        1 => {
                            // Output (create/truncate)
                            match OpenOptions::new().read(true).write(true).create(true).truncate(true).open(&target_path) {
                                Ok(file) => {
                                    self.open_files.insert(ref_num, HostOpening::File { file, is_write: true });
                                    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, ref_num));
                                }
                                Err(_) => {
                                    err = HostFileError::IOError;
                                    host_err = 13; // EACCES
                                }
                            }
                        }
                        2 => {
                            // Directory
                            match fs::read_dir(&target_path) {
                                Ok(read_dir) => {
                                    let entries: Vec<fs::DirEntry> = read_dir.filter_map(|e| e.ok()).collect();
                                    self.open_files.insert(ref_num, HostOpening::Directory { entries });
                                    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, ref_num));
                                }
                                Err(_) => {
                                    err = HostFileError::FileNotFound;
                                    host_err = 2;
                                }
                            }
                        }
                        _ => {
                            err = HostFileError::UnknownOpenMode;
                        }
                    }
                }
                HostFileOpcode::Close => {
                    let ref_num = bus.read_word(cmd_addr + 2).data();
                    if self.open_files.remove(&ref_num).is_some() {
                        err = HostFileError::NoError;
                    } else {
                        err = HostFileError::BadReference;
                    }
                }
                HostFileOpcode::ReadData => {
                    // Transfer command:
                    // [5]: transfer_position (-1 for current)
                    // [6]: transfer_length (in: requested bytes, out: actual bytes)
                    // [7..]: transfer_data buffer
                    let ref_num = bus.read_word(cmd_addr + 2).data();
                    let pos = bus.read_word(cmd_addr + 5).data() as i32;
                    let len = bus.read_word(cmd_addr + 6).data() as usize;

                    if let Some(HostOpening::File { file, .. }) = self.open_files.get_mut(&ref_num) {
                        if pos >= 0 {
                            let _ = file.seek(SeekFrom::Start(pos as u64));
                        }
                        let mut buf = vec![0u8; len];
                        match file.read(&mut buf) {
                            Ok(actual) => {
                                Self::write_bytes_to_memory(bus, cmd_addr + 7, &buf[..actual]);
                                bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, actual as u32));
                                if actual == 0 && len > 0 {
                                    err = HostFileError::EOF;
                                }
                            }
                            Err(_) => {
                                err = HostFileError::IOError;
                            }
                        }
                    } else {
                        err = HostFileError::BadReference;
                    }
                }
                HostFileOpcode::WriteData => {
                    let ref_num = bus.read_word(cmd_addr + 2).data();
                    let pos = bus.read_word(cmd_addr + 5).data() as i32;
                    let len = bus.read_word(cmd_addr + 6).data() as usize;

                    if let Some(HostOpening::File { file, is_write }) = self.open_files.get_mut(&ref_num) {
                        if !*is_write {
                            err = HostFileError::WrongDirection;
                        } else {
                            if pos >= 0 {
                                let _ = file.seek(SeekFrom::Start(pos as u64));
                            }
                            let words = len.div_ceil(4);
                            let mut data = Vec::with_capacity(len);
                            for i in 0..words {
                                let val = bus.read_word(cmd_addr + 7 + (i as u32)).data();
                                for b in val.to_be_bytes() {
                                    if data.len() < len {
                                        data.push(b);
                                    }
                                }
                            }
                            match file.write_all(&data) {
                                Ok(()) => {
                                    bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, len as u32));
                                }
                                Err(_) => {
                                    err = HostFileError::IOError;
                                }
                            }
                        }
                    } else {
                        err = HostFileError::BadReference;
                    }
                }
                HostFileOpcode::ReadDir => {
                    // ReadDir fields:
                    // [5]: index (entry index)
                    // [6]: length (buffer size)
                    // [7]: size_in_blocks (out)
                    // [8]: length_in_bytes (out)
                    // [9]: flags (out: 1=directory)
                    // [10]: creation_date (out)
                    // [11]: name_length (out)
                    // [12]: comment_length (out)
                    // [13]: author_length (out)
                    // [14..]: filename text
                    let ref_num = bus.read_word(cmd_addr + 2).data();
                    let index = bus.read_word(cmd_addr + 5).data() as usize;

                    if let Some(HostOpening::Directory { entries }) = self.open_files.get(&ref_num) {
                        if index < entries.len() {
                            let entry = &entries[index];
                            let name = entry.file_name().to_string_lossy().to_string();
                            let is_dir = entry.file_type().map(|t| t.is_dir()).unwrap_or(false);
                            let size = entry.metadata().map(|m| m.len()).unwrap_or(0);

                            bus.write_word(cmd_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, size.div_ceil(1024) as u32));
                            bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, size as u32));
                            bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, if is_dir { 1 } else { 0 }));
                            bus.write_word(cmd_addr + 10, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // date
                            bus.write_word(cmd_addr + 11, Word::new(CdrCode::Next, DataType::Fixnum, name.len() as u32));
                            bus.write_word(cmd_addr + 12, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                            bus.write_word(cmd_addr + 13, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                            Self::write_bytes_to_memory(bus, cmd_addr + 14, name.as_bytes());
                        } else {
                            err = HostFileError::OutOfBounds;
                        }
                    } else {
                        err = HostFileError::BadReference;
                    }
                }
                HostFileOpcode::Unknown(_) => {
                    err = HostFileError::UnknownOpCode;
                }
            }

            // Write error code back
            bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, err as u32));
            bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, host_err));

            // Return command block to reply_queue
            self.reply_queue.put_word(bus, cmd_ptr);
        }
    }
}
