//! Core data types and 40-bit tagged word representation for Symbolics Ivory.

use serde::{Deserialize, Serialize};
use std::fmt;

/// 2-bit CDR code representing list structure continuation.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[repr(u8)]
pub enum CdrCode {
    /// CDR-NEXT (00_2 = 0): Next word is CDR of this cons cell.
    Next = 0,
    /// CDR-ILLEGAL (01_2 = 1): Illegal in normal list structure.
    Illegal = 1,
    /// CDR-NORMAL (10_2 = 2): Normal pointer follows.
    Normal = 2,
    /// CDR-JUMP (11_2 = 3): Points elsewhere or ends list (CDR is NIL/atom).
    Jump = 3,
}

impl CdrCode {
    /// CDR-NIL alias (CdrCode::Illegal = 1 in hardware, represents CDR-NIL)
    #[allow(non_upper_case_globals)]
    pub const Nil: CdrCode = CdrCode::Illegal;

    #[inline]
    pub const fn from_bits(bits: u8) -> Self {
        match bits & 0x3 {
            0 => CdrCode::Next,
            1 => CdrCode::Illegal,
            2 => CdrCode::Normal,
            3 => CdrCode::Jump,
            _ => unreachable!(),
        }
    }

    #[inline]
    pub const fn as_bits(self) -> u8 {
        self as u8
    }
}

/// 6-bit Data Type (DTP) tag representing Ivory object type.
///
/// Note: Octal values are conventionally used in Symbolics documentation.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[repr(u8)]
pub enum DataType {
    Null = 0o00,
    MonitorForward = 0o01,
    HeaderP = 0o02,
    HeaderI = 0o03,
    ExternalValueCellPointer = 0o04,
    OneQForward = 0o05,
    HeaderForward = 0o06,
    ElementForward = 0o07,

    Fixnum = 0o10,
    SmallRatio = 0o11,
    SingleFloat = 0o12,
    DoubleFloat = 0o13,
    Bignum = 0o14,
    BigRatio = 0o15,
    Complex = 0o16,
    SpareNumber = 0o17,

    Instance = 0o20,
    ListInstance = 0o21,
    ArrayInstance = 0o22,
    StringInstance = 0o23,
    Nil = 0o24,
    List = 0o25,
    Array = 0o26,
    String = 0o27,

    Symbol = 0o30,
    Locative = 0o31,
    LexicalClosure = 0o32,
    DynamicClosure = 0o33,
    CompiledFunction = 0o34,
    GenericFunction = 0o35,
    SparePointer1 = 0o36,
    SparePointer2 = 0o37,

    PhysicalAddress = 0o40,
    SpareImmediate1 = 0o41,
    BoundLocation = 0o42,
    Character = 0o43,
    LogicVariable = 0o44,
    GcForward = 0o45,

    EvenPc = 0o46,
    OddPc = 0o47,

    CallCompiledEven = 0o50,
    CallCompiledOdd = 0o51,
    CallIndirect = 0o52,
    CallGeneric = 0o53,
    CallCompiledEvenPrefetch = 0o54,
    CallCompiledOddPrefetch = 0o55,
    IndirectPrefetch = 0o56,
    GenericPrefetch = 0o57,

    /// Instruction ranges (octal 0o60..=0o77)
    PackedInstruction(u8),

    /// Other raw tag
    Unknown(u8),
}

impl DataType {
    /// Backward compatibility aliases
    #[allow(non_upper_case_globals)]
    pub const SparePointer3: DataType = DataType::BoundLocation;
    #[allow(non_upper_case_globals)]
    pub const SparePointer4: DataType = DataType::LogicVariable;

    #[inline]
    pub const fn from_bits(tag: u8) -> Self {
        let tag = tag & 0x3F;
        match tag {
            0o00 => DataType::Null,
            0o01 => DataType::MonitorForward,
            0o02 => DataType::HeaderP,
            0o03 => DataType::HeaderI,
            0o04 => DataType::ExternalValueCellPointer,
            0o05 => DataType::OneQForward,
            0o06 => DataType::HeaderForward,
            0o07 => DataType::ElementForward,
            0o10 => DataType::Fixnum,
            0o11 => DataType::SmallRatio,
            0o12 => DataType::SingleFloat,
            0o13 => DataType::DoubleFloat,
            0o14 => DataType::Bignum,
            0o15 => DataType::BigRatio,
            0o16 => DataType::Complex,
            0o17 => DataType::SpareNumber,
            0o20 => DataType::Instance,
            0o21 => DataType::ListInstance,
            0o22 => DataType::ArrayInstance,
            0o23 => DataType::StringInstance,
            0o24 => DataType::Nil,
            0o25 => DataType::List,
            0o26 => DataType::Array,
            0o27 => DataType::String,
            0o30 => DataType::Symbol,
            0o31 => DataType::Locative,
            0o32 => DataType::LexicalClosure,
            0o33 => DataType::DynamicClosure,
            0o34 => DataType::CompiledFunction,
            0o35 => DataType::GenericFunction,
            0o36 => DataType::SparePointer1,
            0o37 => DataType::SparePointer2,
            0o40 => DataType::PhysicalAddress,
            0o41 => DataType::SpareImmediate1,
            0o42 => DataType::BoundLocation,
            0o43 => DataType::Character,
            0o44 => DataType::LogicVariable,
            0o45 => DataType::GcForward,
            0o46 => DataType::EvenPc,
            0o47 => DataType::OddPc,
            0o50 => DataType::CallCompiledEven,
            0o51 => DataType::CallCompiledOdd,
            0o52 => DataType::CallIndirect,
            0o53 => DataType::CallGeneric,
            0o54 => DataType::CallCompiledEvenPrefetch,
            0o55 => DataType::CallCompiledOddPrefetch,
            0o56 => DataType::IndirectPrefetch,
            0o57 => DataType::GenericPrefetch,
            0o60..=0o77 => DataType::PackedInstruction(tag),
            other => DataType::Unknown(other),
        }
    }

    #[inline]
    pub const fn as_bits(self) -> u8 {
        match self {
            DataType::Null => 0o00,
            DataType::MonitorForward => 0o01,
            DataType::HeaderP => 0o02,
            DataType::HeaderI => 0o03,
            DataType::ExternalValueCellPointer => 0o04,
            DataType::OneQForward => 0o05,
            DataType::HeaderForward => 0o06,
            DataType::ElementForward => 0o07,
            DataType::Fixnum => 0o10,
            DataType::SmallRatio => 0o11,
            DataType::SingleFloat => 0o12,
            DataType::DoubleFloat => 0o13,
            DataType::Bignum => 0o14,
            DataType::BigRatio => 0o15,
            DataType::Complex => 0o16,
            DataType::SpareNumber => 0o17,
            DataType::Instance => 0o20,
            DataType::ListInstance => 0o21,
            DataType::ArrayInstance => 0o22,
            DataType::StringInstance => 0o23,
            DataType::Nil => 0o24,
            DataType::List => 0o25,
            DataType::Array => 0o26,
            DataType::String => 0o27,
            DataType::Symbol => 0o30,
            DataType::Locative => 0o31,
            DataType::LexicalClosure => 0o32,
            DataType::DynamicClosure => 0o33,
            DataType::CompiledFunction => 0o34,
            DataType::GenericFunction => 0o35,
            DataType::SparePointer1 => 0o36,
            DataType::SparePointer2 => 0o37,
            DataType::PhysicalAddress => 0o40,
            DataType::SpareImmediate1 => 0o41,
            DataType::BoundLocation => 0o42,
            DataType::Character => 0o43,
            DataType::LogicVariable => 0o44,
            DataType::GcForward => 0o45,
            DataType::EvenPc => 0o46,
            DataType::OddPc => 0o47,
            DataType::CallCompiledEven => 0o50,
            DataType::CallCompiledOdd => 0o51,
            DataType::CallIndirect => 0o52,
            DataType::CallGeneric => 0o53,
            DataType::CallCompiledEvenPrefetch => 0o54,
            DataType::CallCompiledOddPrefetch => 0o55,
            DataType::IndirectPrefetch => 0o56,
            DataType::GenericPrefetch => 0o57,
            DataType::PackedInstruction(tag) => tag,
            DataType::Unknown(tag) => tag,
        }
    }
}

/// A 40-bit Symbolics Ivory word.
///
/// In the Ivory architecture:
/// - Bit 39:38: CDR Code (2 bits)
/// - Bit 37:32: Data Type Tag (6 bits)
/// - Bit 31:0:  Data / Payload (32 bits)
#[derive(Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[repr(transparent)]
pub struct Word {
    raw: u64,
}

impl Word {
    pub const MASK_DATA: u64 = 0x0000_0000_FFFF_FFFF;
    pub const MASK_TAG: u64 = 0x0000_003F_0000_0000;
    pub const MASK_CDR: u64 = 0x0000_00C0_0000_0000;
    pub const MASK_40BIT: u64 = 0x0000_00FF_FFFF_FFFF;

    /// Canonical NULL word: CDR=Next(0), Tag=Null(0), Data=0.
    pub const NULL: Self = Self { raw: 0 };

    /// Create a Word from raw 40-bit integer. Guaranteed zero-extended to 64 bits.
    #[inline]
    pub const fn from_u64(raw: u64) -> Self {
        Self {
            raw: raw & Self::MASK_40BIT,
        }
    }

    /// Create a Word from separate parts.
    #[inline]
    pub const fn new(cdr: CdrCode, tag: DataType, data: u32) -> Self {
        let raw = ((cdr.as_bits() as u64) << 38)
            | ((tag.as_bits() as u64) << 32)
            | (data as u64);
        Self { raw }
    }

    /// Return raw 40-bit unsigned integer value (guaranteed upper 24 bits are 0).
    #[inline]
    pub const fn as_u64(self) -> u64 {
        self.raw
    }

    /// Return a copy of this Word with its CDR code replaced.
    #[inline]
    pub fn with_cdr(self, cdr: CdrCode) -> Self {
        let raw = (self.raw & !Self::MASK_CDR) | ((cdr.as_bits() as u64) << 38);
        Self { raw }
    }

    /// Return a copy of this Word with its Data Type tag replaced.
    #[inline]
    pub fn with_tag(self, tag: DataType) -> Self {
        let raw = (self.raw & !Self::MASK_TAG) | ((tag.as_bits() as u64) << 32);
        Self { raw }
    }

    /// Return a copy of this Word with its 32-bit data payload replaced.
    #[inline]
    pub const fn with_data(self, data: u32) -> Self {
        let raw = (self.raw & !Self::MASK_DATA) | (data as u64);
        Self { raw }
    }

    /// Extract the 32-bit data payload.
    #[inline]
    pub const fn data(self) -> u32 {
        (self.raw & Self::MASK_DATA) as u32
    }

    /// Extract the 32-bit data payload as signed integer (Fixnum).
    #[inline]
    pub const fn signed_data(self) -> i32 {
        self.data() as i32
    }

    /// Extract the 6-bit data type tag.
    #[inline]
    pub fn tag(self) -> DataType {
        let tag_bits = ((self.raw & Self::MASK_TAG) >> 32) as u8;
        DataType::from_bits(tag_bits)
    }

    /// Extract raw 6-bit tag value.
    #[inline]
    pub const fn tag_bits(self) -> u8 {
        ((self.raw & Self::MASK_TAG) >> 32) as u8
    }

    /// Extract the 2-bit CDR code.
    #[inline]
    pub fn cdr(self) -> CdrCode {
        let cdr_bits = ((self.raw & Self::MASK_CDR) >> 38) as u8;
        CdrCode::from_bits(cdr_bits)
    }

    /// Extract raw 2-bit CDR code bits.
    #[inline]
    pub const fn cdr_bits(self) -> u8 {
        ((self.raw & Self::MASK_CDR) >> 38) as u8
    }

    /// Check if word is Null tag.
    #[inline]
    pub fn is_null(self) -> bool {
        self.tag() == DataType::Null
    }

    /// Check if word is Nil tag.
    #[inline]
    pub fn is_nil(self) -> bool {
        self.tag() == DataType::Nil
    }

    /// Check if word is Fixnum tag.
    #[inline]
    pub fn is_fixnum(self) -> bool {
        self.tag() == DataType::Fixnum
    }

    /// Check if word is any forwarding pointer type.
    #[inline]
    pub fn is_forward(self) -> bool {
        matches!(
            self.tag(),
            DataType::ExternalValueCellPointer
                | DataType::OneQForward
                | DataType::HeaderForward
                | DataType::ElementForward
                | DataType::MonitorForward
                | DataType::GcForward
        )
    }

    /// Even halfword (bits 15:0 of data).
    #[inline]
    pub const fn even_halfword(self) -> u16 {
        self.data() as u16
    }

    /// Odd halfword (bits 31:16 of data).
    #[inline]
    pub const fn odd_halfword(self) -> u16 {
        (self.data() >> 16) as u16
    }
}

impl From<u64> for Word {
    #[inline]
    fn from(raw: u64) -> Self {
        Word::from_u64(raw)
    }
}

impl From<Word> for u64 {
    #[inline]
    fn from(word: Word) -> Self {
        word.as_u64()
    }
}

/// Decomposed byte-level layout of a 40-bit word in little-endian byte order.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(C)]
pub struct WordParts {
    /// 32-bit data payload (bytes 0..3)
    pub data: u32,
    /// Tag (bits <5:0>) and CDR code (bits <7:6>) in byte 4
    pub tag_and_cdr: u8,
    /// Padding bytes 5..7 (strictly zero in Ivory 40-bit words)
    pub _pad: [u8; 3],
}

/// C-compatible union for inspecting or transmuting 40-bit words as u64, Word, or WordParts.
#[derive(Clone, Copy)]
#[repr(C)]
pub union WordUnion {
    pub raw: u64,
    pub word: Word,
    pub parts: WordParts,
}

impl fmt::Debug for WordUnion {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        unsafe {
            write!(
                f,
                "WordUnion(raw={:#018x}, word={:?})",
                self.raw, self.word
            )
        }
    }
}

impl fmt::Debug for Word {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "Word(cdr={:?}, tag={:?} ({:02o}), data={:#010x})",
            self.cdr(),
            self.tag(),
            self.tag_bits(),
            self.data()
        )
    }
}

impl fmt::Display for Word {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "[{:?}:{:02o}:{:#010x}]",
            self.cdr(),
            self.tag_bits(),
            self.data()
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{align_of, size_of};

    #[test]
    fn test_word_zero_extended_layout() {
        assert_eq!(size_of::<Word>(), 8, "Word must be 8 bytes (64-bit)");
        assert_eq!(align_of::<Word>(), 8, "Word must be 8-byte aligned");
        assert_eq!(size_of::<WordParts>(), 8, "WordParts must be 8 bytes");
        assert_eq!(size_of::<WordUnion>(), 8, "WordUnion must be 8 bytes");

        // Canonical NULL
        let null_w = Word::NULL;
        assert_eq!(null_w.as_u64(), 0);
        assert_eq!(null_w.cdr(), CdrCode::Next);
        assert_eq!(null_w.tag(), DataType::Null);
        assert_eq!(null_w.data(), 0);
        assert!(null_w.is_null());

        // Zero-extension on from_u64
        let full_bits = 0xFFFF_FFFF_FFFF_FFFF_u64;
        let masked = Word::from_u64(full_bits);
        assert_eq!(
            masked.as_u64(),
            0x0000_00FF_FFFF_FFFF,
            "Bits 40..63 must be strictly zeroed"
        );
        assert_eq!(masked.cdr(), CdrCode::Jump);
        assert_eq!(masked.tag_bits(), 0o77);
        assert_eq!(masked.data(), 0xFFFF_FFFF);

        // Word parts and WordUnion verification
        let word = Word::new(CdrCode::Normal, DataType::Fixnum, 0x1234_5678);
        assert_eq!(word.cdr(), CdrCode::Normal);
        assert_eq!(word.tag(), DataType::Fixnum);
        assert_eq!(word.data(), 0x1234_5678);
        assert!(word.is_fixnum());
        assert!(!word.is_null());

        let union_val = WordUnion { word };
        unsafe {
            assert_eq!(union_val.raw, word.as_u64());
            assert_eq!(union_val.parts.data, 0x1234_5678);
            let tag_bits = union_val.parts.tag_and_cdr & 0x3F;
            let cdr_bits = (union_val.parts.tag_and_cdr >> 6) & 0x3;
            assert_eq!(tag_bits, DataType::Fixnum.as_bits());
            assert_eq!(cdr_bits, CdrCode::Normal.as_bits());
            assert_eq!(union_val.parts._pad, [0, 0, 0]);
        }

        // Modifiers: with_data, with_tag, with_cdr
        let modified = word
            .with_data(0xABCD_EF01)
            .with_tag(DataType::OneQForward)
            .with_cdr(CdrCode::Jump);
        assert_eq!(modified.data(), 0xABCD_EF01);
        assert_eq!(modified.tag(), DataType::OneQForward);
        assert_eq!(modified.cdr(), CdrCode::Jump);
        assert!(modified.is_forward());

        // From / Into conversions
        let raw_val: u64 = modified.into();
        assert_eq!(raw_val, modified.as_u64());
        let back_w = Word::from(raw_val);
        assert_eq!(back_w, modified);
    }
}

