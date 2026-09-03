//! Instruction formats, opcodes, and decoding for the Symbolics Ivory architecture.

use crate::types::{CdrCode, Word};

/// Addressing modes for 18-bit packed instructions.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum AddressingMode {
    /// Frame Pointer relative (FP + offset)
    FP,
    /// Local Pointer relative (LP + offset)
    LP,
    /// Stack Pointer relative (SP - offset)
    SP,
    /// Immediate constant
    Immediate,
    /// Stack Pop operand
    Pop,
    /// Raw / unknown mode
    Unknown(u8),
}

/// A decoded 18-bit halfword instruction.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HalfwordInstruction {
    /// 10-bit opcode (bits 17:8)
    pub opcode: u16,
    /// 8-bit operand / addressing field (bits 7:0)
    pub operand: u8,
    /// Raw 18-bit representation
    pub raw: u32,
}

impl HalfwordInstruction {
    pub const MASK_18BIT: u32 = 0x3_FFFF;

    #[inline]
    pub const fn from_raw(raw: u32) -> Self {
        let raw = raw & Self::MASK_18BIT;
        let opcode = (raw >> 8) as u16;
        let operand = (raw & 0xFF) as u8;
        Self { opcode, operand, raw }
    }

    /// Determine addressing mode from low bits / opcode characteristics.
    pub fn addressing_mode(&self) -> AddressingMode {
        match self.operand & 0x3 {
            0 => AddressingMode::FP,
            1 => AddressingMode::LP,
            2 => AddressingMode::SP,
            3 => AddressingMode::Immediate,
            _ => AddressingMode::Unknown(self.operand & 0x3),
        }
    }
}

/// A pair of packed instructions extracted from a 40-bit Ivory instruction word.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PackedInstructionPair {
    pub even: HalfwordInstruction,
    pub odd: HalfwordInstruction,
    pub cdr: CdrCode,
}

impl Word {
    /// Check if word is a packed instruction word (tags 0o60..=0o77).
    #[inline]
    pub fn is_packed_instruction(&self) -> bool {
        (self.tag_bits() & 0o60) == 0o60
    }

    /// Decode packed instruction pair from this 40-bit word.
    ///
    /// Even instruction (bits 17:0 of data).
    /// Odd instruction: ((tag & 0o17) << 14) | ((data >> 18) & 0x3FFF).
    pub fn decode_packed_instructions(&self) -> Option<PackedInstructionPair> {
        if !self.is_packed_instruction() {
            return None;
        }

        let data = self.data();
        let tag = self.tag_bits();

        let even_raw = data & 0o777777; // 18 bits
        let odd_raw = (((tag & 0o17) as u32) << 14) | ((data >> 18) & 0x3FFF); // 18 bits

        Some(PackedInstructionPair {
            even: HalfwordInstruction::from_raw(even_raw),
            odd: HalfwordInstruction::from_raw(odd_raw),
            cdr: self.cdr(),
        })
    }
}
