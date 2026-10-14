//! Page Hash Table (PHT) and Address Translation Engine for Symbolics Ivory.
//!
//! On physical Ivory hardware, virtual addresses are translated to physical
//! addresses using a 2-word-entry, 4-entry-bucket Page Hash Table backed by
//! an on-chip hardware hashbox and linear congruential rehash sequence.

use ivory_core::address::Address;
use ivory_core::types::{DataType, Word};

/// PHT search error status.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PhtError {
    /// VPN not found in physical memory (page fault: trigger PageNotResident trap).
    PageNotResident,
    /// Page marked with fault-request bit set.
    PageFaultRequest,
    /// Collision loop guard limit exceeded.
    MaxCollisionsExceeded,
}

/// A parsed entry from the Page Hash Table (PHT0 + PHT1).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PhtEntry {
    /// Virtual Page Number (24 bits, bits <31:8> of PHT0)
    pub vpn: u32,
    /// Page fault request bit (bit 7 of PHT0)
    pub fault_request: bool,
    /// End of collision chain (bit 6 of PHT0, significant on 4th bucket entry)
    pub end_collision_chain: bool,
    /// Ephemeral generation references (bits <5:2> of PHT0)
    pub ephemeral_ref: u8,
    /// Page age (bits <1:0> of PHT0)
    pub age: u8,
    /// Physical Page Number (24 bits, bits <31:8> of PHT1)
    pub ppn: u32,
    /// Access control flags (bits <7:0> of PHT1)
    pub write_protect: bool,
    pub transport_trap: bool,
    pub modified: bool,
    pub wired: bool,
}

impl PhtEntry {
    /// Create a new PHT entry with given VPN, PPN, and status flags.
    pub fn new(vpn: u32, ppn: u32, write_protect: bool, wired: bool) -> Self {
        Self {
            vpn: vpn & 0x00FF_FFFF,
            fault_request: false,
            end_collision_chain: false,
            ephemeral_ref: 0,
            age: 0,
            ppn: ppn & 0x00FF_FFFF,
            write_protect,
            transport_trap: false,
            modified: false,
            wired,
        }
    }

    /// Encode PHT0 word (VPN + status bits).
    pub fn encode_pht0(&self) -> Word {
        let mut data = (self.vpn & 0x00FF_FFFF) << 8;
        if self.fault_request {
            data |= 1 << 7;
        }
        if self.end_collision_chain {
            data |= 1 << 6;
        }
        data |= ((self.ephemeral_ref as u32) & 0x0F) << 2;
        data |= (self.age as u32) & 0x03;

        Word::new(ivory_core::types::CdrCode::Next, DataType::Fixnum, data)
    }

    /// Encode PHT1 word (PPN + access control bits).
    pub fn encode_pht1(&self) -> Word {
        let mut data = (self.ppn & 0x00FF_FFFF) << 8;
        if self.write_protect {
            data |= 1 << 0;
        }
        if self.transport_trap {
            data |= 1 << 1;
        }
        if self.modified {
            data |= 1 << 2;
        }
        if self.wired {
            data |= 1 << 3;
        }

        Word::new(ivory_core::types::CdrCode::Next, DataType::Fixnum, data)
    }

    /// Decode PHT0 and PHT1 words into a structured PhtEntry.
    pub fn decode(pht0: Word, pht1: Word) -> Self {
        let d0 = pht0.data();
        let d1 = pht1.data();

        Self {
            vpn: (d0 >> 8) & 0x00FF_FFFF,
            fault_request: (d0 & (1 << 7)) != 0,
            end_collision_chain: (d0 & (1 << 6)) != 0,
            ephemeral_ref: ((d0 >> 2) & 0x0F) as u8,
            age: (d0 & 0x03) as u8,
            ppn: (d1 >> 8) & 0x00FF_FFFF,
            write_protect: (d1 & (1 << 0)) != 0,
            transport_trap: (d1 & (1 << 1)) != 0,
            modified: (d1 & (1 << 2)) != 0,
            wired: (d1 & (1 << 3)) != 0,
        }
    }
}

/// Compute the 26-bit hardware bit-shuffle and XOR hashbox value for a given VMA.
///
/// Output is pre-shifted by 3 bits (bits 0..2 are zero), yielding a direct
/// 8-word bucket offset into the Page Hash Table.
pub fn pht_hashbox(vma: u32) -> u32 {
    let bit = |pos: usize| -> u32 { (vma >> pos) & 1 };

    let mut hash = 0u32;
    // HASH<0..2> are 0
    hash |= (bit(12) ^ bit(27)) << 3;
    hash |= (bit(11) ^ bit(28)) << 4;
    hash |= (bit(10) ^ bit(29)) << 5;
    hash |= (bit(9)  ^ bit(30)) << 6;
    hash |= (bit(8)  ^ bit(31)) << 7;
    hash |= (bit(13) ^ bit(20)) << 8;
    hash |= (bit(14) ^ bit(22)) << 9;
    hash |= (bit(15) ^ bit(21)) << 10;
    hash |= (bit(16) ^ bit(26)) << 11;
    hash |= (bit(17) ^ bit(25)) << 12;
    hash |= (bit(18) ^ bit(24)) << 13;
    hash |= (bit(19) ^ bit(23)) << 14;
    hash |= (bit(12) ^ bit(16)) << 15;
    hash |= (bit(11) ^ bit(17)) << 16;
    hash |= (bit(10) ^ bit(18)) << 17;
    hash |= (bit(9)  ^ bit(19)) << 18;
    hash |= (bit(8)  ^ bit(20)) << 19;
    hash |= (bit(13) ^ bit(25)) << 20;
    hash |= (bit(14) ^ bit(26)) << 21;
    hash |= (bit(15) ^ bit(27)) << 22;
    hash |= (bit(21) ^ bit(31)) << 23;
    hash |= (bit(22) ^ bit(30)) << 24;
    hash |= (bit(23) ^ bit(29)) << 25;

    hash
}

/// Compute the next rehash pseudo-random state using the linear congruential sequence:
/// `next = (17 * state + 1) mod 2^32`.
#[inline]
pub fn pht_next(state: u32) -> u32 {
    state.wrapping_mul(17).wrapping_add(1)
}

/// Page Hash Table configuration and lookup engine.
#[derive(Debug, Clone)]
pub struct PageHashTable {
    /// Physical base address of PHT (PHT Base register 0o1007)
    pub base: Address,
    /// Bitmask for bucket offset: ((number_of_buckets - 1) << 3) (PHT Mask register 0o1010)
    pub mask: u32,
    /// Number of buckets (must be power of two)
    pub num_buckets: usize,
}

impl Default for PageHashTable {
    fn default() -> Self {
        // Default to a 1024-bucket table (4096 entries)
        let num_buckets = 1024;
        Self {
            base: Address(0o000200000), // in wired/FEP RAM
            mask: ((num_buckets - 1) as u32) << 3,
            num_buckets,
        }
    }
}

impl PageHashTable {
    /// Create a new PHT descriptor with the specified bucket count and base address.
    pub fn new(base: Address, num_buckets: usize) -> Self {
        assert!(num_buckets.is_power_of_two(), "PHT bucket count must be a power of two");
        Self {
            base,
            mask: ((num_buckets - 1) as u32) << 3,
            num_buckets,
        }
    }

    /// Translate a virtual page number (VPN) by querying memory via the provided word-read closure.
    pub fn lookup<F>(&self, vpn: u32, mut read_word: F) -> Result<PhtEntry, PhtError>
    where
        F: FnMut(Address) -> Word,
    {
        // 1. Initial probe: compute hashbox value on VMA (vpn << 8)
        let vma = vpn << 8;
        let mut pht_offset = pht_hashbox(vma) & self.mask;
        let mut rehash_state = vpn;

        for _probe in 0..self.num_buckets {
            let bucket_base = self.base + pht_offset;

            // Scan the 4 entries in this bucket (each entry is 2 words: PHT0, PHT1)
            for entry_idx in 0..4 {
                let entry_addr = bucket_base + (entry_idx * 2_u32);
                let pht0 = read_word(entry_addr);
                let pht1 = read_word(entry_addr + 1);
                let entry = PhtEntry::decode(pht0, pht1);
                // If slot is empty, the VPN is not resident
                if pht0.data() == 0 || (entry.vpn == 0 && !entry.wired) {
                    return Err(PhtError::PageNotResident);
                }

                // Check if VPN matches
                if entry.vpn == vpn {
                    if entry.fault_request {
                        return Err(PhtError::PageFaultRequest);
                    }
                    return Ok(entry);
                }

                // If on last entry of bucket, check end-collision-chain bit
                if entry_idx == 3 && entry.end_collision_chain {
                    return Err(PhtError::PageNotResident);
                }
            }

            // Advance rehash sequence
            rehash_state = pht_next(rehash_state);
            pht_offset = (rehash_state << 3) & self.mask;
        }

        Err(PhtError::PageNotResident)
    }

    /// Insert a PHT entry into the Page Hash Table using a memory access closure.
    ///
    /// When `access(addr, None)` is called, the word at `addr` is read and returned.
    /// When `access(addr, Some(word))` is called, `word` is written to `addr`.
    pub fn insert<F>(
        &self,
        entry: PhtEntry,
        mut access: F,
    ) -> Result<(), PhtError>
    where
        F: FnMut(Address, Option<Word>) -> Word,
    {
        let vma = entry.vpn << 8;
        let mut pht_offset = pht_hashbox(vma) & self.mask;
        let mut rehash_state = entry.vpn;

        for _probe in 0..self.num_buckets {
            let bucket_base = self.base + pht_offset;

            for entry_idx in 0..4 {
                let entry_addr = bucket_base + (entry_idx * 2_u32);
                let pht0 = access(entry_addr, None);
                let pht1 = access(entry_addr + 1, None);
                let existing = PhtEntry::decode(pht0, pht1);

                // Slot is free if:
                // 1) pht0 data is 0 or NULL (unoccupied slot)
                // 2) existing.vpn matches entry.vpn (update in-place)
                // 3) existing.vpn == 0 && !existing.wired
                if pht0.data() == 0 || existing.vpn == entry.vpn || (existing.vpn == 0 && !existing.wired) {
                    access(entry_addr, Some(entry.encode_pht0()));
                    access(entry_addr + 1, Some(entry.encode_pht1()));
                    return Ok(());
                }

                // If on last entry of bucket and it had end_collision_chain, we are extending the chain
                if entry_idx == 3 && existing.end_collision_chain {
                    let mut cleared = existing;
                    cleared.end_collision_chain = false;
                    access(entry_addr, Some(cleared.encode_pht0()));
                }
            }

            rehash_state = pht_next(rehash_state);
            pht_offset = (rehash_state << 3) & self.mask;
        }

        Err(PhtError::MaxCollisionsExceeded)
    }

    /// Insert a PHT entry using separate read and write closures.
    pub fn insert_rw<R, W>(
        &self,
        entry: PhtEntry,
        mut read_word: R,
        mut write_word: W,
    ) -> Result<(), PhtError>
    where
        R: FnMut(Address) -> Word,
        W: FnMut(Address, Word),
    {
        self.insert(entry, |addr, val| {
            if let Some(w) = val {
                write_word(addr, w);
                Word::NULL
            } else {
                read_word(addr)
            }
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_pht_hashbox_zero() {
        assert_eq!(pht_hashbox(0), 0);
    }

    #[test]
    fn test_pht_hashbox_low_bits_zero() {
        // Low 3 bits of hashbox must always be 0
        for vpn in [1, 2, 42, 0x12345, 0xABCDEF] {
            let h = pht_hashbox(vpn << 8);
            assert_eq!(h & 0x07, 0, "Low 3 bits of hashbox must be zero");
        }
    }

    #[test]
    fn test_rehash_generator() {
        let s0 = 1;
        let s1 = pht_next(s0);
        assert_eq!(s1, 18);
        let s2 = pht_next(s1);
        assert_eq!(s2, 18 * 17 + 1);
    }

    #[test]
    fn test_pht_entry_roundtrip() {
        let entry = PhtEntry::new(0x012345, 0x000abc, true, true);
        let w0 = entry.encode_pht0();
        let w1 = entry.encode_pht1();

        let decoded = PhtEntry::decode(w0, w1);
        assert_eq!(decoded.vpn, 0x012345);
        assert_eq!(decoded.ppn, 0x000abc);
        assert!(decoded.write_protect);
        assert!(decoded.wired);
        assert!(!decoded.fault_request);
    }

    #[test]
    fn test_pht_insert_and_lookup() {
        use std::cell::RefCell;
        use std::collections::HashMap;

        let pht = PageHashTable::new(Address(0x1000), 16);
        let mem = RefCell::new(HashMap::new());

        let entry1 = PhtEntry::new(0x100, 0x200, false, true);
        pht.insert_rw(
            entry1,
            |addr| *mem.borrow().get(&addr.as_u32()).unwrap_or(&Word::NULL),
            |addr, word| {
                mem.borrow_mut().insert(addr.as_u32(), word);
            },
        )
        .expect("insert entry1");

        let found = pht
            .lookup(0x100, |addr| *mem.borrow().get(&addr.as_u32()).unwrap_or(&Word::NULL))
            .expect("lookup entry1");

        assert_eq!(found.vpn, 0x100);
        assert_eq!(found.ppn, 0x200);
        assert!(found.wired);

        // Lookup nonexistent page should fail
        let missing = pht.lookup(0x999, |addr| *mem.borrow().get(&addr.as_u32()).unwrap_or(&Word::NULL));
        assert!(missing.is_err());
    }
}
