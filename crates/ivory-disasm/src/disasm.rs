//! Disassembler implementation for Ivory instruction words and streams.

use ivory_core::address::Address;
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{DataType, Word};

/// Format an 18-bit halfword instruction into human-readable assembly mnemonics.
pub fn format_halfword(inst: HalfwordInstruction) -> String {
    let mode_str = match inst.addressing_mode() {
        ivory_core::instruction::AddressingMode::FP => "FP",
        ivory_core::instruction::AddressingMode::LP => "LP",
        ivory_core::instruction::AddressingMode::SP => "SP",
        ivory_core::instruction::AddressingMode::Immediate => "IMM",
        ivory_core::instruction::AddressingMode::Pop => "POP",
        ivory_core::instruction::AddressingMode::Unknown(m) => return format!("OP_{:#05x} [mode={}] arg={:#04x}", inst.opcode, m, inst.operand),
    };
    format!("OP_{:#05x} {} offset={:#04x}", inst.opcode, mode_str, inst.operand)
}

/// Disassemble a single 40-bit Ivory word at a specified address.
pub fn disassemble_word(addr: Address, word: Word) -> String {
    if word.is_packed_instruction() {
        if let Some(pair) = word.decode_packed_instructions() {
            format!(
                "{addr}: [PACKED cdr={:?}] even: ({}) | odd: ({})",
                pair.cdr,
                format_halfword(pair.even),
                format_halfword(pair.odd),
            )
        } else {
            format!("{addr}: {word}")
        }
    } else {
        match word.tag() {
            DataType::CallCompiledEven
            | DataType::CallCompiledOdd
            | DataType::CallIndirect
            | DataType::CallGeneric => {
                format!("{addr}: [CALL {:?}] target=0o{:010o}", word.tag(), word.data())
            }
            DataType::Fixnum => {
                format!("{addr}: [FIXNUM] {} ({:#x})", word.signed_data(), word.data())
            }
            DataType::PhysicalAddress => {
                format!("{addr}: [PHYS_ADDR] 0o{:010o}", word.data())
            }
            DataType::Character => {
                let ch = char::from_u32(word.data() & 0xFF).unwrap_or('?');
                format!("{addr}: [CHAR] '{ch}' ({:#x})", word.data())
            }
            _ => format!("{addr}: {word}"),
        }
    }
}
