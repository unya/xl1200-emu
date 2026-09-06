//! ALU and bitfield subprimitives for XL1200 execution unit.

use ivory_core::types::{CdrCode, DataType, Word};

/// Traps produced by arithmetic operations.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ArithmeticTrap {
    FixnumOverflow,
    DivideByZero,
}

/// ALU subprimitives performing microcode-level bitfield and integer arithmetic.
pub struct AluSubprimitives;

impl AluSubprimitives {
    /// Standard Common Lisp bitfield extraction: `(ldb (byte size position) source)`.
    ///
    /// Extracts `size` bits starting at bit `position`.
    #[inline(always)]
    pub fn ldb(size: u8, position: u8, source: u32) -> u32 {
        let size = (size & 0x1F) as u32;
        let position = (position & 0x1F) as u32;
        let mask = if size >= 32 || size == 0 {
            0xFFFF_FFFF
        } else {
            (1u32 << size) - 1
        };
        (source >> position) & mask
    }

    /// Macroinstruction rotated bitfield extraction (physical Ivory `LDB` semantics):
    /// Rotates `source` left by `rotation`, then masks low `size` bits.
    #[inline(always)]
    pub fn ldb_rotated(size: u8, rotation: u8, source: u32) -> u32 {
        let mask = if size >= 32 { 0xFFFF_FFFF } else { (1u32 << size) - 1 };
        source.rotate_left(rotation as u32) & mask
    }

    /// Common Lisp bitfield deposit: `(dpb field (byte size position) background)`.
    ///
    /// Deposits `size` bits of `field` into `background` at bit `position`.
    #[inline(always)]
    pub fn dpb(field: u32, size: u8, position: u8, background: u32) -> u32 {
        let position = (position & 0x1F) as u32;
        let mask = if size >= 32 {
            0xFFFF_FFFFu64
        } else {
            (1u64 << size) - 1
        };
        let inplace_mask = (mask << position) as u32;
        let shifted_field = ((field as u64 & mask) << position) as u32;
        (background & !inplace_mask) | shifted_field
    }

    /// Fixnum 32-bit signed addition with overflow detection.
    #[inline]
    pub fn add_fixnum(w1: Word, w2: Word) -> Result<Word, ArithmeticTrap> {
        let v1 = w1.signed_data();
        let v2 = w2.signed_data();
        match v1.checked_add(v2) {
            Some(res) => Ok(Word::new(CdrCode::Next, DataType::Fixnum, res as u32)),
            None => Err(ArithmeticTrap::FixnumOverflow),
        }
    }

    /// Fixnum 32-bit signed subtraction with overflow detection.
    #[inline]
    pub fn sub_fixnum(w1: Word, w2: Word) -> Result<Word, ArithmeticTrap> {
        let v1 = w1.signed_data();
        let v2 = w2.signed_data();
        match v1.checked_sub(v2) {
            Some(res) => Ok(Word::new(CdrCode::Next, DataType::Fixnum, res as u32)),
            None => Err(ArithmeticTrap::FixnumOverflow),
        }
    }
}
