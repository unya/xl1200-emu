//! `ivory-disasm`: Disassembly engine for Symbolics Ivory processor instructions.

pub mod disasm;

pub use disasm::{
    disassemble_word, extract_functions, extract_symbols, format_halfword,
    generate_markdown_report, FunctionInfo, SymbolEntry, INSTRUCTION_NAMES,
};
