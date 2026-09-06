//! Embedded Life-Support circular queue primitives (`EmbQueue`).
//!
//! Replicates the queue structure and operations defined in Symbolics
//! `docs/reference/macivory/substrate/embed.h`, `genera-original/sun/sun-ux-support/src/embed.h`,
//! and `genera-original/sys.sct/embedding/emb-queue.lisp`.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;

/// Circular FIFO Queue header in shared communication memory.
///
/// In C:
/// ```c
/// typedef struct {
///   long element_size;   /* Number of bytes per queue element */
///   long queue_size;     /* Number of elements in the queue */
///   long put_index;      /* Index of next element to be written */
///   long take_index;     /* Index of next element to be read */
///   long signal;         /* Send this signal on empty => non-empty transition (-1 if none) */
///   long first_element[];/* Array of elements starts here */
/// } EmbQueue;
/// ```
#[derive(Debug, Clone, Copy)]
pub struct EmbQueue {
    pub base_addr: Address,
    pub element_size: u32,
    pub queue_size: u32,
    pub signal: i32,
}

impl EmbQueue {
    pub const HEADER_WORDS: u32 = 5;

    /// Initialize a new queue in memory at `base_addr`.
    pub fn init(
        bus: &mut SystemBus,
        base_addr: Address,
        element_size: u32,
        queue_size: u32,
        signal: i32,
    ) -> Self {
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, element_size));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, queue_size));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // put_index
        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // take_index
        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, signal as u32));

        // Zero out the queue element storage
        let total_words = (element_size.div_ceil(4)) * queue_size;
        for i in 0..total_words {
            bus.write_word(base_addr + Self::HEADER_WORDS + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        }

        Self {
            base_addr,
            element_size,
            queue_size,
            signal,
        }
    }

    /// Read the put_index from shared memory.
    pub fn put_index(&self, bus: &SystemBus) -> u32 {
        bus.read_word(self.base_addr + 2).data()
    }

    /// Set the put_index in shared memory.
    pub fn set_put_index(&self, bus: &mut SystemBus, index: u32) {
        bus.write_word(self.base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, index));
    }

    /// Read the take_index from shared memory.
    pub fn take_index(&self, bus: &SystemBus) -> u32 {
        bus.read_word(self.base_addr + 3).data()
    }

    /// Set the take_index in shared memory.
    pub fn set_take_index(&self, bus: &mut SystemBus, index: u32) {
        bus.write_word(self.base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, index));
    }

    /// Number of filled elements available to be read.
    pub fn filled(&self, bus: &SystemBus) -> u32 {
        let put = self.put_index(bus);
        let take = self.take_index(bus);
        if put >= take {
            put - take
        } else {
            self.queue_size + put - take
        }
    }

    /// Number of free element slots available for writing.
    pub fn space(&self, bus: &SystemBus) -> u32 {
        self.queue_size - self.filled(bus) - 1
    }

    /// Put a 32-bit word into the queue. Returns true on success, false if full.
    pub fn put_word(&self, bus: &mut SystemBus, val: u32) -> bool {
        if self.space(bus) == 0 {
            return false;
        }

        let put = self.put_index(bus);
        let elem_addr = self.base_addr + Self::HEADER_WORDS + put;
        bus.write_word(elem_addr, Word::new(CdrCode::Next, DataType::Fixnum, val));

        let next_put = (put + 1) % self.queue_size;
        self.set_put_index(bus, next_put);
        true
    }

    /// Take a 32-bit word from the queue. Returns Some(val) if available, None if empty.
    pub fn take_word(&self, bus: &mut SystemBus) -> Option<u32> {
        if self.filled(bus) == 0 {
            return None;
        }

        let take = self.take_index(bus);
        let elem_addr = self.base_addr + Self::HEADER_WORDS + take;
        let val = bus.read_word(elem_addr).data();

        let next_take = (take + 1) % self.queue_size;
        self.set_take_index(bus, next_take);
        Some(val)
    }
}
