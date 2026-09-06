//! Embedded Console / X11 Channel (`EmbConsoleChannel`, Type 2).
//!
//! Provides the virtual X11 graphics and event tunnel between guest Genera
//! and the host X server (or nested Xephyr server), replicating
//! `genera-original/sun/sun-ux-support/src/` (`genera.c`, `embed.h`) and `genera-original/sys.sct/embedding/`.

use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::net::TcpStream;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_CONSOLE_CHANNEL_TYPE: u32 = 2;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum ConsoleOpcode {
    OpenDisplay = 1,
    CloseDisplay = 2,
    NoOp = 3,
    Write = 4,
    Read = 5,
    InputWait = 6,
    EnableRunLights = 7,
    DisableRunLights = 8,
    Unknown(u32),
}

impl From<u32> for ConsoleOpcode {
    fn from(val: u32) -> Self {
        match val {
            1 => ConsoleOpcode::OpenDisplay,
            2 => ConsoleOpcode::CloseDisplay,
            3 => ConsoleOpcode::NoOp,
            4 => ConsoleOpcode::Write,
            5 => ConsoleOpcode::Read,
            6 => ConsoleOpcode::InputWait,
            7 => ConsoleOpcode::EnableRunLights,
            8 => ConsoleOpcode::DisableRunLights,
            other => ConsoleOpcode::Unknown(other),
        }
    }
}

impl ConsoleOpcode {
    pub fn opcode(self) -> u32 {
        match self {
            ConsoleOpcode::OpenDisplay => 1,
            ConsoleOpcode::CloseDisplay => 2,
            ConsoleOpcode::NoOp => 3,
            ConsoleOpcode::Write => 4,
            ConsoleOpcode::Read => 5,
            ConsoleOpcode::InputWait => 6,
            ConsoleOpcode::EnableRunLights => 7,
            ConsoleOpcode::DisableRunLights => 8,
            ConsoleOpcode::Unknown(u) => u,
        }
    }
}

/// Active X11 socket stream (either Unix domain socket or TCP socket).
pub enum X11Stream {
    Unix(UnixStream),
    Tcp(TcpStream),
}

impl X11Stream {
    pub fn connect(display_num: u32) -> Result<Self, std::io::Error> {
        // Try Unix domain socket first (/tmp/.X11-unix/X{N})
        let unix_path = format!("/tmp/.X11-unix/X{}", display_num);
        if let Ok(stream) = UnixStream::connect(&unix_path) {
            stream.set_nonblocking(true)?;
            return Ok(X11Stream::Unix(stream));
        }

        // Fallback to TCP (127.0.0.1:6000+N)
        let tcp_addr = format!("127.0.0.1:{}", 6000 + display_num);
        let stream = TcpStream::connect(&tcp_addr)?;
        stream.set_nonblocking(true)?;
        Ok(X11Stream::Tcp(stream))
    }

    pub fn write_all(&mut self, buf: &[u8]) -> std::io::Result<()> {
        match self {
            X11Stream::Unix(s) => s.write_all(buf),
            X11Stream::Tcp(s) => s.write_all(buf),
        }
    }

    pub fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        match self {
            X11Stream::Unix(s) => s.read(buf),
            X11Stream::Tcp(s) => s.read(buf),
        }
    }
}

/// Virtual X11 Console Channel.
pub struct ConsoleChannel {
    pub base_addr: Address,
    pub unit: u32,
    pub output_request_queue: EmbQueue,
    pub output_reply_queue: EmbQueue,
    pub input_request_queue: EmbQueue,
    pub input_reply_queue: EmbQueue,
    pub display_number: u32,
    pub screen_number: u32,
    pub x11_stream: Option<X11Stream>,
    pub run_lights_enabled: bool,
}

impl ConsoleChannel {
    /// Initialize ConsoleChannel in shared memory.
    pub fn init(bus: &mut SystemBus, base_addr: Address, display_num: u32) -> Self {
        // Header:
        // [0]: type = 2
        // [1]: unit = 0
        // [2]: next = NULL
        // [3]: output_request_queue
        // [4]: output_reply_queue
        // [5]: input_request_queue
        // [6]: input_reply_queue
        // [7]: display_number
        // [8]: screen_number
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_CONSOLE_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        let out_req_addr = base_addr + 32;
        let out_rpl_addr = base_addr + 96;
        let in_req_addr = base_addr + 160;
        let in_rpl_addr = base_addr + 224;

        let out_req = EmbQueue::init(bus, out_req_addr, 4, 32, -1);
        let out_rpl = EmbQueue::init(bus, out_rpl_addr, 4, 32, -1);
        let in_req = EmbQueue::init(bus, in_req_addr, 4, 32, -1);
        let in_rpl = EmbQueue::init(bus, in_rpl_addr, 4, 32, -1);

        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(out_req_addr)));
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(out_rpl_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(in_req_addr)));
        bus.write_word(base_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(in_rpl_addr)));
        bus.write_word(base_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, display_num));
        bus.write_word(base_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, 0));

        Self {
            base_addr,
            unit: 0,
            output_request_queue: out_req,
            output_reply_queue: out_rpl,
            input_request_queue: in_req,
            input_reply_queue: in_rpl,
            display_number: display_num,
            screen_number: 0,
            x11_stream: None,
            run_lights_enabled: false,
        }
    }

    /// Read buffer of bytes from shared memory word addresses.
    pub fn read_bytes_from_memory(bus: &SystemBus, addr: Address, len: usize) -> Vec<u8> {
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
        bytes
    }

    /// Write buffer of bytes into shared memory word addresses.
    pub fn write_bytes_to_memory(bus: &mut SystemBus, addr: Address, bytes: &[u8]) {
        let chunks = bytes.chunks(4);
        for (i, chunk) in chunks.enumerate() {
            let mut b = [0u8; 4];
            b[..chunk.len()].copy_from_slice(chunk);
            let val = u32::from_be_bytes(b);
            bus.write_word(addr + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    /// Process a console buffer command.
    pub fn process_command(&mut self, bus: &mut SystemBus, cmd_addr: Address) {
        // EmbConsoleBuffer:
        // [0]: opcode
        // [1]: result (0 = success)
        // [2]: n_bytes (length of payload in words/bytes)
        // [3..]: command-specific data / payload
        let opcode_val = bus.read_word(cmd_addr + 0).data();
        let opcode = ConsoleOpcode::from(opcode_val);
        let mut result = 0u32;

        match opcode {
            ConsoleOpcode::OpenDisplay => {
                match X11Stream::connect(self.display_number) {
                    Ok(stream) => {
                        self.x11_stream = Some(stream);
                        result = 0; // ESUCCESS
                    }
                    Err(e) => {
                        tracing::warn!("OpenDisplay failed to connect to X11 :{} ({})", self.display_number, e);
                        result = 111; // ECONNREFUSED
                    }
                }
            }
            ConsoleOpcode::CloseDisplay => {
                self.x11_stream = None;
                result = 0;
            }
            ConsoleOpcode::NoOp => {
                result = 0;
            }
            ConsoleOpcode::Write => {
                let n_bytes = bus.read_word(cmd_addr + 2).data() as usize;
                let data = Self::read_bytes_from_memory(bus, cmd_addr + 3, n_bytes);
                if let Some(ref mut s) = self.x11_stream {
                    if let Err(e) = s.write_all(&data) {
                        tracing::warn!("X11 write error: {}", e);
                        result = 5; // EIO
                    }
                } else {
                    result = 9; // EBADF
                }
            }
            ConsoleOpcode::Read => {
                let max_bytes = bus.read_word(cmd_addr + 2).data() as usize;
                let mut buf = vec![0u8; max_bytes];
                if let Some(ref mut s) = self.x11_stream {
                    match s.read(&mut buf) {
                        Ok(actual) => {
                            Self::write_bytes_to_memory(bus, cmd_addr + 3, &buf[..actual]);
                            bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, actual as u32));
                            result = 0;
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                            bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                            result = 0;
                        }
                        Err(e) => {
                            tracing::warn!("X11 read error: {}", e);
                            result = 5;
                        }
                    }
                } else {
                    result = 9;
                }
            }
            ConsoleOpcode::InputWait => {
                // If stream has data or is valid
                let available = self.x11_stream.is_some();
                bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, if available { 1 } else { 0 }));
                result = 0;
            }
            ConsoleOpcode::EnableRunLights => {
                self.run_lights_enabled = true;
                result = 0;
            }
            ConsoleOpcode::DisableRunLights => {
                self.run_lights_enabled = false;
                result = 0;
            }
            ConsoleOpcode::Unknown(u) => {
                tracing::debug!("Unknown console opcode: {}", u);
                result = 22; // EINVAL
            }
        }

        bus.write_word(cmd_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, result));
    }

    /// Poll output and input request queues.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        // 1. Output queue
        while let Some(cmd_ptr) = self.output_request_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            self.process_command(bus, cmd_addr);
            self.output_reply_queue.put_word(bus, cmd_ptr);
        }

        // 2. Input queue
        while let Some(cmd_ptr) = self.input_request_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            self.process_command(bus, cmd_addr);
            self.input_reply_queue.put_word(bus, cmd_ptr);
        }
    }
}
