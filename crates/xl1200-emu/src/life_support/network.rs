//! Embedded Network Channel (`EmbNetworkChannel`, Type 3).
//!
//! Provides Ethernet / packet network communication between guest and host,
//! replicating `docs/reference/macivory/substrate/embed.h`, `genera-original/sun/sun-ux-support/src/ivory_network.c`,
//! and `genera-original/sys.sct/embedding/`.

use std::collections::VecDeque;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{from_emb_ptr, to_emb_ptr, NULL_EMB_PTR};
use crate::life_support::queue::EmbQueue;

pub const EMB_NETWORK_CHANNEL_TYPE: u32 = 3;

/// Status bitflags for EmbNetworkChannel.
pub const EMB_NET_STATUS_HOST_READY: u32 = 1;
pub const EMB_NET_STATUS_GUEST_READY: u32 = 2;

/// Network Packet in shared memory (`EmbNetPacket`).
#[derive(Debug, Clone)]
pub struct NetPacket {
    pub data: Vec<u8>,
}

/// Embedded Network Channel state and queues.
pub struct NetworkChannel {
    pub base_addr: Address,
    pub status: u32,
    pub xmit_guest_to_host_queue: EmbQueue,
    pub xmit_host_to_guest_queue: EmbQueue,
    pub recv_guest_to_host_queue: EmbQueue,
    pub recv_host_to_guest_queue: EmbQueue,
    pub mac_address: [u8; 6],
    pub loopback_queue: VecDeque<Vec<u8>>,
}

impl NetworkChannel {
    /// Initialize NetworkChannel in shared memory.
    pub fn init(bus: &mut SystemBus, base_addr: Address, mac: [u8; 6]) -> Self {
        // Channel header:
        // [0]: type = 3
        // [1]: unit = 0
        // [2]: next = NULL
        // [3]: status = EMB_NET_STATUS_HOST_READY
        // [4]: xmit_guest_to_host_queue
        // [5]: xmit_host_to_guest_queue
        // [6]: recv_guest_to_host_queue
        // [7]: recv_host_to_guest_queue
        // [8]: name_0 ('ETHR')
        // [9]: name_1 ('NET0')
        // [10]: hw_addr_high (MAC bytes 0..3)
        // [11]: hw_addr_low (MAC bytes 4..5)
        bus.write_word(base_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, EMB_NETWORK_CHANNEL_TYPE));
        bus.write_word(base_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(base_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));
        bus.write_word(base_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, EMB_NET_STATUS_HOST_READY));

        let xg2h_addr = base_addr + 32;
        let xh2g_addr = base_addr + 96;
        let rg2h_addr = base_addr + 160;
        let rh2g_addr = base_addr + 224;

        let xmit_g2h = EmbQueue::init(bus, xg2h_addr, 4, 32, -1);
        let xmit_h2g = EmbQueue::init(bus, xh2g_addr, 4, 32, -1);
        let recv_g2h = EmbQueue::init(bus, rg2h_addr, 4, 32, -1);
        let recv_h2g = EmbQueue::init(bus, rh2g_addr, 4, 32, -1);

        bus.write_word(base_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(xg2h_addr)));
        bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(xh2g_addr)));
        bus.write_word(base_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rg2h_addr)));
        bus.write_word(base_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(rh2g_addr)));

        let mac_high = u32::from_be_bytes([mac[0], mac[1], mac[2], mac[3]]);
        let mac_low = u32::from_be_bytes([0, 0, mac[4], mac[5]]);
        bus.write_word(base_addr + 10, Word::new(CdrCode::Next, DataType::Fixnum, mac_high));
        bus.write_word(base_addr + 11, Word::new(CdrCode::Next, DataType::Fixnum, mac_low));

        Self {
            base_addr,
            status: EMB_NET_STATUS_HOST_READY,
            xmit_guest_to_host_queue: xmit_g2h,
            xmit_host_to_guest_queue: xmit_h2g,
            recv_guest_to_host_queue: recv_g2h,
            recv_host_to_guest_queue: recv_h2g,
            mac_address: mac,
            loopback_queue: VecDeque::new(),
        }
    }

    /// Read raw packet bytes from memory starting at word address.
    pub fn read_packet(bus: &SystemBus, pkt_addr: Address) -> Vec<u8> {
        let n_bytes = bus.read_word(pkt_addr + 0).data() as usize;
        let words = n_bytes.div_ceil(4);
        let mut data = Vec::with_capacity(n_bytes);
        for i in 0..words {
            let val = bus.read_word(pkt_addr + 1 + (i as u32)).data();
            for b in val.to_be_bytes() {
                if data.len() < n_bytes {
                    data.push(b);
                }
            }
        }
        data
    }

    /// Write raw packet bytes into an allocated memory buffer.
    pub fn write_packet(bus: &mut SystemBus, pkt_addr: Address, data: &[u8]) {
        bus.write_word(pkt_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, data.len() as u32));
        let chunks = data.chunks(4);
        for (i, chunk) in chunks.enumerate() {
            let mut b = [0u8; 4];
            b[..chunk.len()].copy_from_slice(chunk);
            let val = u32::from_be_bytes(b);
            bus.write_word(pkt_addr + 1 + (i as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    /// Poll network queues: transmit outgoing packets and deliver incoming loopback/buffered packets.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        // Transmit packets from guest
        while let Some(pkt_ptr) = self.xmit_guest_to_host_queue.take_word(bus) {
            let pkt_addr = from_emb_ptr(pkt_ptr);
            let bytes = Self::read_packet(bus, pkt_addr);
            tracing::trace!("Network packet transmitted ({} bytes)", bytes.len());

            // Loopback broadcast or packets destined for host
            self.loopback_queue.push_back(bytes);

            // Return buffer to freed queue
            self.xmit_host_to_guest_queue.put_word(bus, pkt_ptr);
        }

        // Deliver packets to guest when guest has provided free receive buffers
        while !self.loopback_queue.is_empty() && self.recv_guest_to_host_queue.filled(bus) > 0 {
            if let Some(free_buf_ptr) = self.recv_guest_to_host_queue.take_word(bus) {
                if let Some(pkt_data) = self.loopback_queue.pop_front() {
                    let buf_addr = from_emb_ptr(free_buf_ptr);
                    Self::write_packet(bus, buf_addr, &pkt_data);
                    self.recv_host_to_guest_queue.put_word(bus, free_buf_ptr);
                }
            }
        }
    }
}
