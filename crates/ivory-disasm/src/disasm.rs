//! Disassembler implementation for Ivory instruction words and streams.

use ivory_core::address::Address;
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{DataType, Word};
use ivory_rom::RomImage;

/// Master table of the 256 Ivory halfword instruction names.
pub const INSTRUCTION_NAMES: [&str; 280] = [
    "Car", "Cdr", "Endp", "Setup1DArray",
    "SetupForce1DArray", "BindLocative", "RestoreBindingStack", "Ephemeralp",
    "StartCall", "Jump", "Tag", "Dereference",
    "LogicTailTest", "SpareOp015", "DoubleFloatOp", "SpareOp017",
    "PushLexicalVar0", "PushLexicalVar1", "PushLexicalVar2", "PushLexicalVar3",
    "PushLexicalVar4", "PushLexicalVar5", "PushLexicalVar6", "PushLexicalVar7",
    "Block0Write", "Block1Write", "Block2Write", "Block3Write",
    "Zerop", "Minusp", "Plusp", "SpareOp037",
    "TypeMember0", "TypeMember1", "TypeMember2", "TypeMember3",
    "TypeMember4", "TypeMember5", "TypeMember6", "TypeMember7",
    "LocateLocals", "CatchClose", "GenericDispatch", "MessageDispatch",
    "CheckPreemptRequest", "PushGlobalLogicVar", "NoOp", "Halt",
    "BranchTrue", "BranchTrueElseExtraPop", "BranchTrueAndExtraPop", "BranchTrueExtraPop",
    "BranchTrueNoPop", "BranchTrueAndNoPop", "BranchTrueElseNoPop", "BranchTrueAndNoPopElseNoPopExtraPop",
    "BranchFalse", "BranchFalseElseExtraPop", "BranchFalseAndExtraPop", "BranchFalseExtraPop",
    "BranchFalseNoPop", "BranchFalseAndNoPop", "BranchFalseElseNoPop", "BranchFalseAndNoPopElseNoPopExtraPop",
    "Push", "PushNNils", "PushAddressSpRelative", "PushLocalLogicVars",
    "ReturnMultiple", "ReturnKludge", "TakeValues", "UnbindN",
    "PushInstanceVar", "PushAddressInstanceVar", "PushInstanceVarOrdered", "PushAddressInstanceVarOrdered",
    "UnaryMinus", "ReturnSingle", "MemoryRead", "MemoryReadHeader",
    "Block0Read", "Block1Read", "Block2Read", "Block3Read",
    "Block0ReadShift", "Block1ReadShift", "Block2ReadShift", "Block3ReadShift",
    "Block0ReadTest", "Block1ReadTest", "Block2ReadTest", "Block3ReadTest",
    "FinishCallN", "FinishCallNApply", "FinishCallTos", "FinishCallTosApply",
    "SetToCar", "SetToCdr", "SetToCdrIfCarEqual", "SetSpToAddress",
    "SetSpToAddressSaveTos", "SpareOp153", "SpareOp154", "SpareOp155",
    "SpareOp156", "SpareOp157", "SpareOp160", "SpareOp161",
    "SpareOp162", "SpareOp163", "SpareOp164", "SpareOp165",
    "SpareOp166", "SpareOp167", "SpareOp170", "SpareOp171",
    "SpareOp172", "SpareOp173", "SpareOp174", "LoopDecrementTos",
    "EntryRestAccepted", "EntryRestNotAccepted", "Rot", "Lsh",
    "MultiplyDouble", "LshExtended", "SetTag", "AllocateListBlock",
    "AllocateStructureBlock", "PointerPlus", "PointerDifference", "PointerIncrement",
    "ReadInternalRegister", "WriteInternalRegister", "Copypb", "Scalb",
    "Add", "Sub", "Mul", "Div",
    "Floor", "Ceiling", "Truncate", "Round",
    "RationalQuotient", "Min", "Max", "AluOp273",
    "Logand", "Logior", "Logxor", "Lognot",
    "EqualNumber", "Lessp", "Greaterp", "Eql",
    "Equal", "SpareOp305", "SpareOp306", "SpareOp307",
    "SpareOp310", "SpareOp311", "SpareOp312", "SpareOp313",
    "SpareOp314", "SpareOp315", "SpareOp316", "SpareOp317",
    "SpareOp320", "SpareOp321", "SpareOp322", "SpareOp323",
    "SpareOp324", "SpareOp325", "SpareOp326", "SpareOp327",
    "SpareOp330", "SpareOp331", "SpareOp332", "SpareOp333",
    "SpareOp334", "SpareOp335", "SpareOp336", "SpareOp337",
    "Pop", "Movem", "MergeCdr", "SpareOp343",
    "FastAset1", "FastArrayLeader", "SpareOp346", "SpareOp347",
    "ArrayLeader", "StoreArrayLeader", "Aref1", "Aset1",
    "SpareOp354", "SpareOp355", "SpareOp356", "SpareOp357",
    "SpareOp360", "SpareOp361", "SpareOp362", "SpareOp363",
    "SpareOp364", "SpareOp365", "SpareOp366", "SpareOp367",
    "SpareOp370", "SpareOp371", "SpareOp372", "SpareOp373",
    "SpareOp374", "SpareOp375", "SpareOp376", "SpareOp377",
    "SpareOp400", "CharLdb", "CharDpb", "PCharLdb",
    "PCharDpb", "SpareOp405", "SpareOp406", "SpareOp407",
    "SpareOp410", "SpareOp411", "SpareOp412", "SpareOp413",
    "SpareOp414", "SpareOp415", "SpareOp416", "SpareOp417",
    "SpareOp420", "SpareOp421", "SpareOp422", "SpareOp423",
    "SpareOp424", "SpareOp425", "SpareOp426", "SpareOp427",
    "SpareOp430", "SpareOp431", "SpareOp432", "SpareOp433",
    "SpareOp434", "SpareOp435", "SpareOp436", "SpareOp437",
    "SpareOp440", "SpareOp441", "SpareOp442", "SpareOp443",
    "SpareOp444", "SpareOp445", "SpareOp446", "SpareOp447",
    "SpareOp450", "SpareOp451", "SpareOp452", "SpareOp453",
    "SpareOp454", "SpareOp455", "SpareOp456", "SpareOp457",
    "SpareOp460", "SpareOp461", "SpareOp462", "SpareOp463",
    "SpareOp464", "SpareOp465", "SpareOp466", "SpareOp467",
    "SpareOp470", "SpareOp471", "SpareOp472", "SpareOp473",
    "SpareOp474", "SpareOp475", "SpareOp476", "SpareOp477",
];

/// Format an 18-bit halfword instruction into human-readable assembly mnemonics.
pub fn format_halfword(inst: HalfwordInstruction) -> String {
    let raw = inst.raw;
    let inst_10 = raw >> 8;
    let operand = (raw & 0xFF) as u8;

    let op_idx = (inst_10 >> 2) as usize;
    let mode_idx = inst_10 & 0x3;

    let name = if op_idx < INSTRUCTION_NAMES.len() {
        INSTRUCTION_NAMES[op_idx]
    } else {
        "UnknownOp"
    };

    let operand_str = match mode_idx {
        0 => format!("FP[{:#04x}]", operand),
        1 => format!("LP[{:#04x}]", operand),
        2 => {
            if operand == 0 {
                "POP".to_string()
            } else {
                format!("SP[{:+}]", (operand as i32) - 255)
            }
        }
        3 => {
            if name.starts_with("Branch") || name == "LoopDecrementTos" {
                let disp = ((raw as i32) << 22) >> 22; // 10-bit sign extend
                format!("DEST[{:+}]", disp)
            } else {
                format!("IMM[{:#04x}]", operand)
            }
        }
        _ => unreachable!(),
    };

    format!("{name:<24} {operand_str}")
}

/// Disassemble a single 40-bit Ivory word at a specified address.
pub fn disassemble_word(addr: Address, word: Word) -> String {
    if word.is_packed_instruction() {
        if let Some(pair) = word.decode_packed_instructions() {
            format!(
                "{addr}: [PACKED cdr={:?}] Even: {} | Odd: {}",
                pair.cdr,
                format_halfword(pair.even),
                format_halfword(pair.odd),
            )
        } else {
            format!("{addr}: {word}")
        }
    } else {
        let tag = word.tag();
        let data = word.data();
        let cdr = word.cdr();

        match tag {
            DataType::HeaderI => {
                let total_size = data & 0x3FFFF;
                let suffix_size = (data >> 18) & 0x3FFF;
                format!("{addr}: [HEADER-I cdr={:?}] total_size={total_size} suffix_size={suffix_size} ({data:#010x})", cdr)
            }
            DataType::HeaderP => {
                format!("{addr}: [HEADER-P cdr={:?}] ptr=0o{:010o}", cdr, data)
            }
            DataType::CompiledFunction => {
                format!("{addr}: [COMPILED-FUNCTION cdr={:?}] entry=0o{:010o} ({data:#010x})", cdr, data)
            }
            DataType::CallCompiledEven
            | DataType::CallCompiledOdd
            | DataType::CallIndirect
            | DataType::CallGeneric
            | DataType::CallCompiledEvenPrefetch
            | DataType::CallCompiledOddPrefetch
            | DataType::IndirectPrefetch
            | DataType::GenericPrefetch => {
                format!("{addr}: [CALL {:?} cdr={:?}] target=0o{:010o} ({data:#010x})", tag, cdr, data)
            }
            DataType::Fixnum => {
                let b = data.to_be_bytes();
                let ascii: String = b.iter().map(|&c| if c >= 32 && c <= 126 { c as char } else { '.' }).collect();
                format!("{addr}: [FIXNUM cdr={:?}] {} ({data:#010x}, ASCII \"{ascii}\")", cdr, word.signed_data())
            }
            DataType::PhysicalAddress => {
                format!("{addr}: [PHYS_ADDR cdr={:?}] 0o{:010o}", cdr, data)
            }
            DataType::Character => {
                let ch = char::from_u32(data & 0xFF).unwrap_or('?');
                format!("{addr}: [CHAR cdr={:?}] '{ch}' ({data:#010x})", cdr)
            }
            DataType::Symbol => {
                format!("{addr}: [SYMBOL cdr={:?}] 0o{:010o} ({data:#010x})", cdr, data)
            }
            DataType::Nil => {
                format!("{addr}: [NIL cdr={:?}] ({data:#010x})", cdr)
            }
            DataType::List => {
                format!("{addr}: [LIST cdr={:?}] 0o{:010o}", cdr, data)
            }
            _ => format!("{addr}: [{:?} cdr={:?}] {data:#010x}", tag, cdr),
        }
    }
}

/// Extracted symbol / string representation from ROM.
#[derive(Debug, Clone)]
pub struct SymbolEntry {
    pub word_index: usize,
    pub address: Address,
    pub name: String,
}

/// Extracted ASCII string with location information.
#[derive(Debug, Clone)]
pub struct StringEntry {
    pub word_index: usize,
    pub address: Address,
    pub text: String,
    pub tag: DataType,
}

/// A search match inside the ROM.
#[derive(Debug, Clone)]
pub struct SearchMatch {
    pub word_index: usize,
    pub address: Address,
    pub match_type: &'static str,
    pub description: String,
}

/// Extract all symbol names and strings from the boot ROM.
pub fn extract_symbols(rom: &RomImage) -> Vec<SymbolEntry> {
    let mut symbols = Vec::new();
    let words = rom.words();

    for i in 0..words.len() {
        let w = words[i];
        if w.tag() == DataType::HeaderI {
            let mut chars = Vec::new();
            for &b in &w.data().to_be_bytes() {
                if (32..=126).contains(&b) {
                    chars.push(b as char);
                }
            }

            for j in 1..12 {
                if i + j >= words.len() {
                    break;
                }
                let next_w = words[i + j];
                if next_w.tag() != DataType::Fixnum {
                    break;
                }
                for &b in &next_w.data().to_be_bytes() {
                    if (32..=126).contains(&b) {
                        chars.push(b as char);
                    } else if b == 0 {
                        break;
                    }
                }
            }

            let s: String = chars.into_iter().collect();
            let s_trimmed = s.trim();
            if s_trimmed.len() >= 3 && s_trimmed.chars().all(|c| c.is_alphanumeric() || "-_*+!?:/<>".contains(c)) {
                symbols.push(SymbolEntry {
                    word_index: i,
                    address: Address::BOOT_ROM_START + (i as u32),
                    name: s_trimmed.to_string(),
                });
            }
        }
    }

    symbols
}

/// Extract all contiguous ASCII strings from 32-bit payloads across all words.
pub fn extract_all_strings(rom: &RomImage, min_len: usize) -> Vec<StringEntry> {
    let mut results = Vec::new();
    let words = rom.words();

    let mut current_string = String::new();
    let mut start_idx = 0;
    let mut start_tag = DataType::Null;

    for (i, &w) in words.iter().enumerate() {
        let bytes = w.data().to_be_bytes();
        let tag = w.tag();

        // Check each byte in big-endian 32-bit payload
        for &b in &bytes {
            if (32..=126).contains(&b) {
                if current_string.is_empty() {
                    start_idx = i;
                    start_tag = tag;
                }
                current_string.push(b as char);
            } else {
                if current_string.len() >= min_len {
                    results.push(StringEntry {
                        word_index: start_idx,
                        address: Address::BOOT_ROM_START + (start_idx as u32),
                        text: current_string.clone(),
                        tag: start_tag,
                    });
                }
                current_string.clear();
            }
        }
    }

    if current_string.len() >= min_len {
        results.push(StringEntry {
            word_index: start_idx,
            address: Address::BOOT_ROM_START + (start_idx as u32),
            text: current_string,
            tag: start_tag,
        });
    }

    results
}

/// Search across ROM strings, symbols, and disassembled instructions for a pattern.
pub fn search_rom(rom: &RomImage, pattern: &str) -> Vec<SearchMatch> {
    let pat_lower = pattern.to_lowercase();
    let mut matches = Vec::new();

    // 1. Search extracted strings
    for s in extract_all_strings(rom, 3) {
        if s.text.to_lowercase().contains(&pat_lower) {
            matches.push(SearchMatch {
                word_index: s.word_index,
                address: s.address,
                match_type: "String",
                description: format!("\"{}\" (Tag: {:?})", s.text, s.tag),
            });
        }
    }

    // 2. Search extracted symbols
    for sym in extract_symbols(rom) {
        if sym.name.to_lowercase().contains(&pat_lower) {
            matches.push(SearchMatch {
                word_index: sym.word_index,
                address: sym.address,
                match_type: "Symbol",
                description: sym.name,
            });
        }
    }

    // 3. Search disassembled instructions
    for (i, &w) in rom.words().iter().enumerate() {
        if w.is_packed_instruction() {
            let addr = Address::BOOT_ROM_START + (i as u32);
            let dis = disassemble_word(addr, w);
            if dis.to_lowercase().contains(&pat_lower) {
                matches.push(SearchMatch {
                    word_index: i,
                    address: addr,
                    match_type: "Instruction",
                    description: dis,
                });
            }
        }
    }

    matches
}

/// Information about a compiled function found in the ROM.
#[derive(Debug, Clone)]
pub struct FunctionInfo {
    pub header_word_index: usize,
    pub header_address: Address,
    pub total_size: usize,
    pub suffix_size: usize,
    pub entry_address: Address,
}

/// Extract all compiled functions from the ROM image.
pub fn extract_functions(rom: &RomImage) -> Vec<FunctionInfo> {
    let mut funcs = Vec::new();
    let words = rom.words();

    for i in 0..words.len() {
        let w = words[i];
        if w.tag() == DataType::HeaderI {
            let total_size = (w.data() & 0x3FFFF) as usize;
            let suffix_size = ((w.data() >> 18) & 0x3FFF) as usize;
            if total_size > 0 && total_size < 10000 && suffix_size < total_size {
                let entry_idx = i + 2;
                funcs.push(FunctionInfo {
                    header_word_index: i,
                    header_address: Address::BOOT_ROM_START + (i as u32),
                    total_size,
                    suffix_size,
                    entry_address: Address::BOOT_ROM_START + (entry_idx as u32),
                });
            }
        }
    }

    funcs
}

/// Generate complete Markdown documentation for a ROM image using the Rust engine.
pub fn generate_markdown_report(rom: &RomImage, title: &str, revision: &str) -> String {
    let mut out = String::new();
    out.push_str(&format!("# {title} Disassembly & Structural Documentation\n\n"));
    out.push_str(&format!("- **Revision**: `{revision}`\n"));
    out.push_str(&format!("- **Total 40-Bit Words**: {} ({} bytes)\n", rom.word_count(), rom.bytes().len()));
    out.push_str(&format!("- **Address Range**: `{}` to `{}`\n", Address::BOOT_ROM_START, Address::BOOT_ROM_END));
    out.push_str(&format!("- **Reset Vector**: `{}`\n\n", Address::RESET_PC));

    out.push_str("## 1. ROM Header & Boot Dispatch Table (Words 0o000000 - 0o000100)\n\n```text\n");
    for i in 0..=0o100 {
        let addr = Address::BOOT_ROM_START + (i as u32);
        if let Some(w) = rom.read_word(addr) {
            out.push_str(&format!("{}\n", disassemble_word(addr, w)));
        }
    }
    out.push_str("```\n\n");

    out.push_str("## 2. Hardware Reset Entry Routine\n\n");
    out.push_str("Disassembly of the primary reset and initialization routine:\n\n```text\n");
    let reset_word = rom.read_reset_vector().unwrap_or_default();
    let raw_data = reset_word.data();
    let entry_target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) as usize;
    let start_idx = if entry_target_idx > 0 && entry_target_idx < rom.word_count() {
        entry_target_idx
    } else {
        0o100
    };

    for i in start_idx..start_idx.saturating_add(64).min(rom.word_count()) {
        let addr = Address::BOOT_ROM_START + (i as u32);
        if let Some(w) = rom.read_word_at_index(i) {
            out.push_str(&format!("{}\n", disassemble_word(addr, w)));
        }
    }
    out.push_str("```\n\n");

    out.push_str("## 3. Discovered Driver Subsystems & Symbols\n\n");
    let symbols = extract_symbols(rom);
    out.push_str(&format!("Found **{}** driver classes, device strings, and symbols:\n\n", symbols.len()));
    out.push_str("| Word Address | Hex Index | Symbol / Subsystem Name |\n");
    out.push_str("|---|---|---|\n");
    for s in &symbols {
        out.push_str(&format!("| `{}` | `{:#06x}` | `{}` |\n", s.address, s.word_index, s.name));
    }
    out.push('\n');

    out.push_str("## 4. Compiled Function Registry\n\n");
    let funcs = extract_functions(rom);
    out.push_str(&format!("Identified **{}** compiled functions:\n\n", funcs.len()));
    out.push_str("| Header Address | Entry Address | Total Words | Suffix Words |\n");
    out.push_str("|---|---|---|---|\n");
    for f in funcs.iter().take(30) {
        out.push_str(&format!("| `{}` | `{}` | {} | {} |\n", f.header_address, f.entry_address, f.total_size, f.suffix_size));
    }
    if funcs.len() > 30 {
        out.push_str(&format!("\n*(... and {} additional compiled functions)*\n", funcs.len() - 30));
    }

    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use ivory_core::types::CdrCode;

    #[test]
    fn test_instruction_decoding() {
        // Car FP[0]
        let car_inst = HalfwordInstruction::from_raw(0o0000);
        assert_eq!(format_halfword(car_inst).trim(), "Car                      FP[0x00]");

        // Branch with 10-bit displacement
        let branch_inst = HalfwordInstruction::from_raw((0o060 << 10) | (3 << 8) | 0x10);
        assert!(format_halfword(branch_inst).contains("BranchTrue"));
    }

    #[test]
    fn test_word_disassembly() {
        let addr = Address(0o777400100);
        let fn_word = Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f8622b);
        let dis = disassemble_word(addr, fn_word);
        assert!(dis.contains("COMPILED-FUNCTION"));
        assert!(dis.contains("0x00f8622b"));
    }
}
