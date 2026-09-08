//! `ivory-disasm`: Disassembly engine for Symbolics Ivory processor instructions.

pub mod disasm;
pub mod fep_image;
pub mod flod;
pub mod platform_audit;
pub mod register_names;

pub use disasm::{
    disassemble_word, extract_all_strings, extract_functions, extract_symbols, format_halfword,
    format_halfword_with_pc, generate_markdown_report, search_rom, FunctionInfo, SearchMatch,
    StringEntry, SymbolEntry, INSTRUCTION_NAMES,
};
pub use fep_image::FepImage;
pub use flod::{FlodCommand, FlodFile, FlodSection};
pub use platform_audit::{audit_rom, PlatformAuditReport};
pub use register_names::get_register_name;
