//! `ivory-disasm`: Disassembly engine for Symbolics Ivory processor instructions.

pub mod disasm;

pub use disasm::{disassemble_word, format_halfword};
