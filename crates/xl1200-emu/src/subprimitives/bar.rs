//! Base Address Register (BAR0..BAR3) and array access subprimitives.

use crate::bus::SystemBus;
use crate::subprimitives::alu::AluSubprimitives;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};

/// Array element type cached in a Base Address Register.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ArrayElementType {
    Fixnum,
    Character,
    Boolean,
    Byte8,
    Byte16,
    Byte32,
    LispObject,
}

impl Default for ArrayElementType {
    fn default() -> Self {
        Self::Fixnum
    }
}

/// Array and BAR execution faults.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ArrayFault {
    BoundsCheckError { index: u32, length: u32 },
    InvalidArrayHeader(Word),
    NotAnArray(DataType),
}

/// Base Address Register (BAR) caching 1D array parameters for fast indexing.
///
/// Symbolics Ivory hardware provides 4 hardware BAR registers (`BAR0`..`BAR3`).
/// When `Setup1DArray` executes, it arms a BAR with the array's base address,
/// element packing, and length. Subsequent `FastAref1`, `FastAset1`, `BlockRead`,
/// and `BlockWrite` operations run through the BAR with O(1) direct memory access.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct BarRegister {
    /// Base physical/virtual address of the array payload
    pub base: Address,
    /// Number of elements in the array
    pub length: u32,
    /// Element data type
    pub element_type: ArrayElementType,
    /// Bits per element (1, 2, 4, 8, 16, 32, 40)
    pub byte_packing: u8,
    /// Elements packed per 32-bit word (32, 16, 8, 4, 2, 1)
    pub elements_per_word: u8,
    /// Array leader length (in words)
    pub leader_length: u16,
    /// Whether this BAR is currently armed
    pub active: bool,
}

/// Array and BAR subprimitives executing low-level array operations.
pub struct BarSubprimitives;

impl BarSubprimitives {
    /// Decode an array header and configure a Base Address Register.
    pub fn setup_array(
        bar: &mut BarRegister,
        header_word: Word,
        array_addr: Address,
    ) -> Result<(), ArrayFault> {
        let tag = header_word.tag();
        if tag != DataType::HeaderI && tag != DataType::HeaderP {
            return Err(ArrayFault::InvalidArrayHeader(header_word));
        }

        let (len, elements_per_word, element_type, byte_packing) = if tag == DataType::HeaderI {
            let length = header_word.data() & 0x7FFF;
            // Immediate header: check if string (8-bit chars) or general array
            (length, 1u8, ArrayElementType::Fixnum, 32u8)
        } else {
            let length = header_word.data() & 0x00FF_FFFF;
            (length, 1u8, ArrayElementType::LispObject, 40u8)
        };

        bar.base = array_addr + 1;
        bar.length = len;
        bar.element_type = element_type;
        bar.byte_packing = byte_packing;
        bar.elements_per_word = elements_per_word;
        bar.leader_length = 0;
        bar.active = true;

        Ok(())
    }

    /// Read an element from the armed array at the specified index.
    pub fn read_element(
        bar: &BarRegister,
        bus: &SystemBus,
        index: u32,
    ) -> Result<Word, ArrayFault> {
        if index >= bar.length {
            return Err(ArrayFault::BoundsCheckError {
                index,
                length: bar.length,
            });
        }

        let epw = bar.elements_per_word.max(1) as u32;
        let word_offset = index / epw;
        let target_addr = bar.base + word_offset;
        let raw_word = bus.read_word(target_addr);

        if bar.elements_per_word <= 1 {
            if bar.element_type == ArrayElementType::LispObject {
                return Ok(raw_word);
            }
            return Ok(Word::new(CdrCode::Next, DataType::Fixnum, raw_word.data()));
        }

        // Packed sub-word extraction
        let sub_idx = (index % epw) as u8;
        let bit_pos = sub_idx * bar.byte_packing;
        let extracted = AluSubprimitives::ldb(bar.byte_packing, bit_pos, raw_word.data());

        let tag = match bar.element_type {
            ArrayElementType::Character => DataType::Character,
            ArrayElementType::Boolean => {
                if extracted != 0 {
                    DataType::Symbol
                } else {
                    DataType::Nil
                }
            }
            _ => DataType::Fixnum,
        };

        Ok(Word::new(CdrCode::Next, tag, extracted))
    }

    /// Write an element into the armed array at the specified index.
    pub fn write_element(
        bar: &BarRegister,
        bus: &mut SystemBus,
        index: u32,
        value: Word,
    ) -> Result<(), ArrayFault> {
        if index >= bar.length {
            return Err(ArrayFault::BoundsCheckError {
                index,
                length: bar.length,
            });
        }

        let epw = bar.elements_per_word.max(1) as u32;
        let word_offset = index / epw;
        let target_addr = bar.base + word_offset;

        if bar.elements_per_word <= 1 {
            bus.write_word(target_addr, value);
            return Ok(());
        }

        // Packed sub-word deposit
        let old_word = bus.read_word(target_addr);
        let sub_idx = (index % epw) as u8;
        let bit_pos = sub_idx * bar.byte_packing;
        let new_data = AluSubprimitives::dpb(
            value.data(),
            bar.byte_packing,
            bit_pos,
            old_word.data(),
        );

        bus.write_word(target_addr, old_word.with_data(new_data));
        Ok(())
    }

    /// Fast contiguous block read from physical memory through an armed BAR.
    ///
    /// Automatically advances `bar.base` by `count` words per Ivory microcode contract.
    pub fn block_read_slice(
        bar: &mut BarRegister,
        bus: &SystemBus,
        count: usize,
        dest: &mut [Word],
    ) -> Result<usize, ArrayFault> {
        let to_copy = count.min(dest.len());
        for i in 0..to_copy {
            dest[i] = bus.read_word(bar.base + (i as u32));
        }
        bar.base = bar.base + (to_copy as u32);
        Ok(to_copy)
    }

    /// Fast contiguous block write to physical memory through an armed BAR.
    ///
    /// Automatically advances `bar.base` by `count` words per Ivory microcode contract.
    pub fn block_write_slice(
        bar: &mut BarRegister,
        bus: &mut SystemBus,
        count: usize,
        src: &[Word],
    ) -> Result<usize, ArrayFault> {
        let to_copy = count.min(src.len());
        for i in 0..to_copy {
            bus.write_word(bar.base + (i as u32), src[i]);
        }
        bar.base = bar.base + (to_copy as u32);
        Ok(to_copy)
    }
}
