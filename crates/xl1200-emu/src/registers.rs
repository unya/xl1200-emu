//! Internal hardware registers subsystem for Symbolics Ivory processor.
//!
//! Implements the full 80+ internal hardware register map specified in
//! Section 3.1.2 / Table 11 of the I-Machine Architecture Specification.

use crate::bus::SystemBus;
use crate::pht::{pht_hashbox, PageHashTable};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

/// Canonical internal register numbers in octal.
pub mod reg {
    pub const EA: u32 = 0o0000;
    pub const FP: u32 = 0o0001;
    pub const LP: u32 = 0o0002;
    pub const SP: u32 = 0o0003;
    pub const MACRO_SP: u32 = 0o0004;
    pub const STACK_CACHE_LOWER_BOUND: u32 = 0o0005;

    pub const BAR0: u32 = 0o0006;
    pub const BAR1: u32 = 0o0206;
    pub const BAR2: u32 = 0o0406;
    pub const BAR3: u32 = 0o0606;

    pub const BAR0_HASHED: u32 = 0o0007;
    pub const BAR1_HASHED: u32 = 0o0207;
    pub const BAR2_HASHED: u32 = 0o0407;
    pub const BAR3_HASHED: u32 = 0o0607;

    pub const EPC: u32 = 0o0010;
    pub const DPC: u32 = 0o0011;
    pub const CONTINUATION: u32 = 0o0012;
    pub const ALU_AND_ROTATE_CONTROL: u32 = 0o0013;
    pub const CONTROL_REGISTER: u32 = 0o0014;
    pub const CR_ARGUMENT_SIZE: u32 = 0o0015;
    pub const EPHEMERAL_OLDSPACE: u32 = 0o0016;
    pub const ZONE_OLDSPACE: u32 = 0o0017;
    pub const CHIP_REVISION: u32 = 0o0020;
    pub const FP_COPROCESSOR_PRESENT: u32 = 0o0021;
    pub const PREEMPT_REGISTER: u32 = 0o0023;
    pub const ICACHE_CONTROL: u32 = 0o0024;
    pub const PREFETCHER_CONTROL: u32 = 0o0025;
    pub const MAP_CACHE_CONTROL: u32 = 0o0026;
    pub const MEMORY_CONTROL: u32 = 0o0027;

    pub const ECC_LOG: u32 = 0o0030;
    pub const ECC_LOG_ADDRESS: u32 = 0o0031;

    pub const INVALIDATE_MAP0: u32 = 0o0032;
    pub const INVALIDATE_MAP1: u32 = 0o0232;
    pub const INVALIDATE_MAP2: u32 = 0o0432;
    pub const INVALIDATE_MAP3: u32 = 0o0632;

    pub const LOAD_MAP0: u32 = 0o0033;
    pub const LOAD_MAP1: u32 = 0o0233;
    pub const LOAD_MAP2: u32 = 0o0433;
    pub const LOAD_MAP3: u32 = 0o0633;

    pub const STACK_CACHE_OVERFLOW_LIMIT: u32 = 0o0034;
    pub const UCODE_ROM_CONTENTS: u32 = 0o0035;
    pub const ADDRESS_MASK: u32 = 0o0037;
    pub const ENTRY_MAX_ARGUMENTS: u32 = 0o0040;
    pub const LEXICAL_VARIABLE: u32 = 0o0041;
    pub const INSTRUCTION: u32 = 0o0042;
    pub const MEMORY_DATA: u32 = 0o0044;
    pub const DATA_PINS: u32 = 0o0045;
    pub const EXTENSION_REGISTER: u32 = 0o0046;
    pub const MICROSECOND_CLOCK: u32 = 0o0047;
    pub const ARRAY_HEADER_LENGTH: u32 = 0o0050;

    pub const LOAD_BAR0: u32 = 0o0052;
    pub const LOAD_BAR1: u32 = 0o0252;
    pub const LOAD_BAR2: u32 = 0o0452;
    pub const LOAD_BAR3: u32 = 0o0652;

    pub const TOS: u32 = 0o1000;
    pub const ARRAY_EVENT_COUNT: u32 = 0o1001;
    pub const BINDING_STACK_POINTER: u32 = 0o1002;
    pub const CATCH_BLOCK_POINTER: u32 = 0o1003;
    pub const CONTROL_STACK_LIMIT: u32 = 0o1004;
    pub const CONTROL_STACK_EXTRA_LIMIT: u32 = 0o1005;
    pub const BINDING_STACK_LIMIT: u32 = 0o1006;
    pub const PHT_BASE: u32 = 0o1007;
    pub const PHT_MASK: u32 = 0o1010;
    pub const COUNT_MAP_RELOADS: u32 = 0o1011;

    pub const LIST_CACHE_AREA: u32 = 0o1012;
    pub const LIST_CACHE_ADDRESS: u32 = 0o1013;
    pub const LIST_CACHE_LENGTH: u32 = 0o1014;
    pub const STRUCTURE_CACHE_AREA: u32 = 0o1015;
    pub const STRUCTURE_CACHE_ADDRESS: u32 = 0o1016;
    pub const STRUCTURE_CACHE_LENGTH: u32 = 0o1017;

    pub const DYNAMIC_BINDING_CACHE_BASE: u32 = 0o1020;
    pub const DYNAMIC_BINDING_CACHE_MASK: u32 = 0o1021;
    pub const CHOICE_POINTER: u32 = 0o1022;
    pub const STRUCTURE_STACK_CHOICE_POINTER: u32 = 0o1023;
    pub const FEP_MODE_TRAP_VECTOR: u32 = 0o1024;
    pub const MAPPING_TABLE_CACHE: u32 = 0o1026;
    pub const MAPPING_TABLE_LENGTH: u32 = 0o1027;
    pub const MAXIMUM_FRAME_SIZE: u32 = 0o1030;
    pub const STACK_CACHE_DUMP_QUANTUM: u32 = 0o1031;

    pub const CONSTANT_NIL: u32 = 0o1040;
    pub const CONSTANT_T: u32 = 0o1041;
}

/// Representation of the Ivory internal hardware registers.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct InternalRegisters {
    /// Frame Pointer
    pub fp: Word,
    /// Local Pointer
    pub lp: Word,
    /// Stack Pointer
    pub sp: Word,
    /// Stack Cache Lower Bound
    pub stack_cache_lower_bound: Word,
    /// Block Address Registers 0 to 3
    pub bar: [Word; 4],
    /// Continuation (return PC)
    pub continuation: Word,
    /// ALU and Rotate Control (DP Op)
    pub alu_and_rotate_control: Word,
    /// Processor Control Register
    pub control: Word,
    /// Ephemeral Oldspace bitmask
    pub ephemeral_oldspace: Word,
    /// Zone Oldspace bitmask
    pub zone_oldspace: Word,
    /// Top-of-Stack cached data
    pub tos: Word,
    /// Binding Stack Pointer
    pub binding_stack_pointer: Word,
    /// Catch Block Pointer
    pub catch_block_pointer: Word,
    /// Control Stack Limit
    pub control_stack_limit: Word,
    /// Control Stack Extra Limit
    pub control_stack_extra_limit: Word,
    /// Binding Stack Limit
    pub binding_stack_limit: Word,
    /// PHT Base address
    pub pht_base: Word,
    /// PHT Mask
    pub pht_mask: Word,
    /// Microsecond hardware clock
    pub microsecond_clock: Word,
    /// General storage for remaining registers
    extra: HashMap<u32, Word>,
}

impl Default for InternalRegisters {
    fn default() -> Self {
        Self::new()
    }
}

impl InternalRegisters {
    pub fn new() -> Self {
        let nil_word = Word::new(CdrCode::Next, DataType::Nil, 0o001011000);
        let loc_word = |addr: u32| Word::new(CdrCode::Next, DataType::Locative, addr);
        let fix_word = |val: u32| Word::new(CdrCode::Next, DataType::Fixnum, val);

        Self {
            fp: loc_word(0),
            lp: loc_word(0),
            sp: loc_word(0),
            stack_cache_lower_bound: loc_word(0),
            bar: [loc_word(0); 4],
            continuation: Word::new(CdrCode::Next, DataType::EvenPc, Address::RESET_PC.as_u32()),
            alu_and_rotate_control: fix_word(0),
            control: fix_word(0),
            ephemeral_oldspace: fix_word(0),
            zone_oldspace: fix_word(0),
            tos: nil_word,
            binding_stack_pointer: loc_word(0),
            catch_block_pointer: nil_word,
            control_stack_limit: loc_word(0x000F_FFFF),
            control_stack_extra_limit: loc_word(0x0010_FFFF),
            binding_stack_limit: loc_word(0x0001_FFFF),
            pht_base: loc_word(0o000200000),
            pht_mask: fix_word((1023) << 3),
            microsecond_clock: fix_word(0),
            extra: HashMap::new(),
        }
    }

    /// Read an internal register by octal address.
    ///
    /// The returned word always has its CDR code set to `cdr-next`.
    pub fn read(&self, regno: u32) -> Option<Word> {
        let raw = match regno {
            reg::FP => self.fp,
            reg::LP => self.lp,
            reg::SP => self.sp,
            reg::STACK_CACHE_LOWER_BOUND => self.stack_cache_lower_bound,

            reg::BAR0 => self.bar[0],
            reg::BAR1 => self.bar[1],
            reg::BAR2 => self.bar[2],
            reg::BAR3 => self.bar[3],

            reg::BAR0_HASHED => Word::new(CdrCode::Next, DataType::Fixnum, pht_hashbox(self.bar[0].data())),
            reg::BAR1_HASHED => Word::new(CdrCode::Next, DataType::Fixnum, pht_hashbox(self.bar[1].data())),
            reg::BAR2_HASHED => Word::new(CdrCode::Next, DataType::Fixnum, pht_hashbox(self.bar[2].data())),
            reg::BAR3_HASHED => Word::new(CdrCode::Next, DataType::Fixnum, pht_hashbox(self.bar[3].data())),

            reg::CONTINUATION => self.continuation,
            reg::ALU_AND_ROTATE_CONTROL => self.alu_and_rotate_control,
            reg::CONTROL_REGISTER => self.control,
            reg::EPHEMERAL_OLDSPACE => self.ephemeral_oldspace,
            reg::ZONE_OLDSPACE => self.zone_oldspace,
            reg::CHIP_REVISION => Word::new(CdrCode::Next, DataType::Fixnum, 0), // Rev 0
            reg::FP_COPROCESSOR_PRESENT => self.extra.get(&reg::FP_COPROCESSOR_PRESENT).copied().unwrap_or(Word::new(CdrCode::Next, DataType::Fixnum, 0)),

            reg::TOS => self.tos,
            reg::BINDING_STACK_POINTER => self.binding_stack_pointer,
            reg::CATCH_BLOCK_POINTER => self.catch_block_pointer,
            reg::CONTROL_STACK_LIMIT => self.control_stack_limit,
            reg::CONTROL_STACK_EXTRA_LIMIT => self.control_stack_extra_limit,
            reg::BINDING_STACK_LIMIT => self.binding_stack_limit,
            reg::PHT_BASE => self.pht_base,
            reg::PHT_MASK => self.pht_mask,

            reg::MICROSECOND_CLOCK => self.microsecond_clock,
            reg::MAXIMUM_FRAME_SIZE => Word::new(CdrCode::Next, DataType::Fixnum, 119),
            reg::STACK_CACHE_DUMP_QUANTUM => Word::new(CdrCode::Next, DataType::Fixnum, 32),

            reg::CONSTANT_NIL => Word::new(CdrCode::Next, DataType::Nil, 0o001011000),
            reg::CONSTANT_T => Word::new(CdrCode::Next, DataType::Symbol, 0o001011005),

            other => *self.extra.get(&other)?,
        };

        // Per specification: %read-internal-register always forces CDR code to cdr-next
        Some(raw.with_cdr(CdrCode::Next))
    }

    /// Write an internal register by octal address.
    pub fn write(&mut self, regno: u32, word: Word) -> bool {
        match regno {
            reg::FP => self.fp = word,
            reg::LP => self.lp = word,
            reg::SP => self.sp = word,
            reg::STACK_CACHE_LOWER_BOUND => self.stack_cache_lower_bound = word,

            reg::BAR0 | reg::LOAD_BAR0 => self.bar[0] = word,
            reg::BAR1 | reg::LOAD_BAR1 => self.bar[1] = word,
            reg::BAR2 | reg::LOAD_BAR2 => self.bar[2] = word,
            reg::BAR3 | reg::LOAD_BAR3 => self.bar[3] = word,

            reg::CONTINUATION => self.continuation = word,
            reg::ALU_AND_ROTATE_CONTROL => self.alu_and_rotate_control = word,
            reg::CONTROL_REGISTER => self.control = word,
            reg::EPHEMERAL_OLDSPACE => self.ephemeral_oldspace = word,
            reg::ZONE_OLDSPACE => self.zone_oldspace = word,

            reg::TOS => self.tos = word,
            reg::BINDING_STACK_POINTER => self.binding_stack_pointer = word,
            reg::CATCH_BLOCK_POINTER => self.catch_block_pointer = word,
            reg::CONTROL_STACK_LIMIT => self.control_stack_limit = word,
            reg::CONTROL_STACK_EXTRA_LIMIT => self.control_stack_extra_limit = word,
            reg::BINDING_STACK_LIMIT => self.binding_stack_limit = word,
            reg::PHT_BASE => self.pht_base = word,
            reg::PHT_MASK => self.pht_mask = word,

            // Read-only registers ignore writes
            reg::CHIP_REVISION | reg::BAR0_HASHED | reg::BAR1_HASHED
            | reg::BAR2_HASHED | reg::BAR3_HASHED | reg::CONSTANT_NIL
            | reg::CONSTANT_T => return false,

            other => {
                self.extra.insert(other, word);
            }
        }
        true
    }

    /// Return the physical base address configured in %REGISTER-PHT-BASE.
    pub fn pht_base(&self) -> Address {
        Address(self.pht_base.data() & 0x07FF_FFFF)
    }

    /// Return the bucket mask configured in %REGISTER-PHT-MASK.
    pub fn pht_mask(&self) -> u32 {
        self.pht_mask.data() & 0x0FFF_FFF8
    }

    /// Return the bucket count derived from %REGISTER-PHT-MASK.
    pub fn pht_buckets(&self) -> usize {
        (((self.pht_mask() >> 3) + 1) as usize).next_power_of_two().max(1)
    }

    /// Construct a PageHashTable descriptor matching the register settings.
    pub fn create_pht(&self) -> PageHashTable {
        PageHashTable::new(self.pht_base(), self.pht_buckets())
    }

    /// Write an internal register and synchronize bus PHT if PHT_BASE or PHT_MASK was modified.
    pub fn write_with_bus_sync(&mut self, regno: u32, word: Word, bus: &mut SystemBus) -> bool {
        let ok = self.write(regno, word);
        if ok && (regno == reg::PHT_BASE || regno == reg::PHT_MASK) {
            bus.sync_pht_from_registers(self);
        }
        ok
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_register_read_write() {
        let mut regs = InternalRegisters::new();

        // Write FP
        let new_fp = Word::new(CdrCode::Jump, DataType::Locative, 0x12345);
        assert!(regs.write(reg::FP, new_fp));

        // Read FP: CDR code must be normalized to cdr-next
        let read_fp = regs.read(reg::FP).expect("FP register should be readable");
        assert_eq!(read_fp.cdr(), CdrCode::Next);
        assert_eq!(read_fp.tag(), DataType::Locative);
        assert_eq!(read_fp.data(), 0x12345);
    }

    #[test]
    fn test_bar_hashed_computation() {
        let mut regs = InternalRegisters::new();
        let bar_val = Word::new(CdrCode::Next, DataType::Locative, 0x01234500);
        regs.write(reg::BAR0, bar_val);

        let hashed = regs.read(reg::BAR0_HASHED).expect("BAR0_HASHED should be readable");
        assert_eq!(hashed.data(), pht_hashbox(0x01234500));
    }

    #[test]
    fn test_read_only_protection() {
        let mut regs = InternalRegisters::new();
        let val = Word::new(CdrCode::Next, DataType::Fixnum, 999);
        assert!(!regs.write(reg::CHIP_REVISION, val));
        assert_eq!(regs.read(reg::CHIP_REVISION).unwrap().data(), 0);
    }

    #[test]
    fn test_pht_register_bus_sync() {
        use ivory_rom::RomImage;

        let mut regs = InternalRegisters::new();
        let mut bus = SystemBus::new(RomImage::empty());

        assert!(bus.pht.is_none());

        regs.write_with_bus_sync(
            reg::PHT_BASE,
            Word::new(CdrCode::Next, DataType::Locative, 0x00040000),
            &mut bus,
        );
        assert!(bus.pht.is_some());
        let pht = bus.pht.as_ref().unwrap();
        assert_eq!(pht.base, Address(0x00040000));

        regs.write_with_bus_sync(
            reg::PHT_MASK,
            Word::new(CdrCode::Next, DataType::Fixnum, (2047) << 3),
            &mut bus,
        );
        let pht = bus.pht.as_ref().unwrap();
        assert_eq!(pht.num_buckets, 2048);
    }
}
