//! Embedded Master Command / RPC Channel (`EmbCommandChannel`, Type 4).
//!
//! Provides the primary Remote Procedure Call mechanism between guest and host,
//! used for administrative commands, guest shutdown, and host service invocation.
//! Replicates `docs/reference/macivory/substrate/embed.h`.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_COMMAND_CHANNEL_TYPE: u32 = 4;

/// Master Command / RPC Channel.
pub struct CommandChannel {
    pub base_addr: Address,
    pub guest_to_host_queue: EmbQueue,
    pub host_to_guest_free_queue: EmbQueue,
    pub host_to_guest_queue: EmbQueue,
    pub guest_to_host_free_queue: EmbQueue,
    pub listening: bool,
}

impl CommandChannel {
    /// Initialize CommandChannel in shared memory.
    pub fn init(bus: &mut SystemBus, base_addr: Address) -> Self {
        // Channel header:
        // [0]: type = 4
        // [1]: unit = 0
        // [2]: next = NULL
        // [3]: guest_to_host_queue
        // [4]: host_to_guest_free_queue
        // [5]: host_to_guest_queue
        // [6]: guest_to_host_free_queue
        // [7]: listening = 1
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_COMMAND_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        let g2h_addr = base_addr + 32;
        let h2g_free_addr = base_addr + 96;
        let h2g_addr = base_addr + 160;
        let g2h_free_addr = base_addr + 224;

        let g2h = EmbQueue::init(bus, g2h_addr, 4, 32, -1);
        let h2g_free = EmbQueue::init(bus, h2g_free_addr, 4, 32, -1);
        let h2g = EmbQueue::init(bus, h2g_addr, 4, 32, -1);
        let g2h_free = EmbQueue::init(bus, g2h_free_addr, 4, 32, -1);

        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(g2h_addr)));
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(h2g_free_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(h2g_addr)));
        bus.write_word(base_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(g2h_free_addr)));
        bus.write_word(base_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // listening = true

        Self {
            base_addr,
            guest_to_host_queue: g2h,
            host_to_guest_free_queue: h2g_free,
            host_to_guest_queue: h2g,
            guest_to_host_free_queue: g2h_free,
            listening: true,
        }
    }

    /// Poll RPC queue: turn around incoming guest RPC commands.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        while let Some(cmd_ptr) = self.guest_to_host_queue.take_word(bus) {
            let cmd_addr = from_emb_ptr(cmd_ptr);
            tracing::trace!("RPC Command received at {:#o}", cmd_addr.as_u32());

            // Default echo / success
            bus.write_word(cmd_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // status = 0

            // Forward to guest return queue
            self.guest_to_host_free_queue.put_word(bus, cmd_ptr);
        }
    }
}
