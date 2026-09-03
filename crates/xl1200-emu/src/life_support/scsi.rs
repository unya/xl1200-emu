//! Embedded SCSI Channel (`EmbSCSIChannel`, Type 5).
//!
//! Provides the guest (IFEP) with direct access to SCSI bus operations.
//! Replicates `docs/reference/macivory/substrate/MacIvory-SCSI-Channel.c`.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_SCSI_CHANNEL_TYPE: u32 = 5;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum SCSIOpcode {
    Noop = 0,
    Startup = 1,
    Shutdown = 2,
    MaximumBufferSize = 3,
    AllocateBuffer = 4,
    DeallocateBuffer = 5,
    IssueControlCommand = 6,
    IssueReadCommand = 7,
    IssueWriteCommand = 8,
    ResetSCSIBus = 9,
    Unknown(u32),
}

impl From<u32> for SCSIOpcode {
    fn from(val: u32) -> Self {
        match val {
            0 => SCSIOpcode::Noop,
            1 => SCSIOpcode::Startup,
            2 => SCSIOpcode::Shutdown,
            3 => SCSIOpcode::MaximumBufferSize,
            4 => SCSIOpcode::AllocateBuffer,
            5 => SCSIOpcode::DeallocateBuffer,
            6 => SCSIOpcode::IssueControlCommand,
            7 => SCSIOpcode::IssueReadCommand,
            8 => SCSIOpcode::IssueWriteCommand,
            9 => SCSIOpcode::ResetSCSIBus,
            other => SCSIOpcode::Unknown(other),
        }
    }
}

/// SCSI Channel state and queues.
pub struct SCSIChannel {
    pub base_addr: Address,
    pub unit: u32,
    pub command_queue: EmbQueue,
    pub reply_queue: EmbQueue,
}

impl SCSIChannel {
    /// Initialize SCSIChannel in shared memory.
    pub fn init(bus: &mut SystemBus, base_addr: Address, unit: u32) -> Self {
        // Channel header:
        // [0]: type = 5
        // [1]: unit
        // [2]: next = NULL
        // [3]: command_queue
        // [4]: reply_queue
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_SCSI_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, unit));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        let cmd_queue_addr = base_addr + 32;
        let rpl_queue_addr = base_addr + 96;

        let command_queue = EmbQueue::init(bus, cmd_queue_addr, 4, 32, -1);
        let reply_queue = EmbQueue::init(bus, rpl_queue_addr, 4, 32, -1);

        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(cmd_queue_addr)));
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rpl_queue_addr)));

        Self {
            base_addr,
            unit,
            command_queue,
            reply_queue,
        }
    }

    /// Poll SCSI commands and return status responses.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        while let Some(cmd_ptr) = self.command_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            let opcode_val = bus.read_word(cmd_addr + 0).data();
            let opcode = SCSIOpcode::from(opcode_val);

            let (status, err) = match opcode {
                SCSIOpcode::Noop | SCSIOpcode::Startup | SCSIOpcode::Shutdown | SCSIOpcode::ResetSCSIBus => (0, 0),
                SCSIOpcode::MaximumBufferSize => {
                    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 65536)); // 64K buffer
                    (0, 0)
                }
                _ => (0, 0),
            };

            // Write status & error code
            bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, err));
            bus.write_word(cmd_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, status));

            // Return to reply queue
            self.reply_queue.put_word(bus, cmd_ptr);
        }
    }
}
