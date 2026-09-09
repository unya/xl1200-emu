//! Disassembler implementation for Ivory instruction words and streams.

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{DataType, Word};
use ivory_rom::RomImage;

/// Master table of the 256 Ivory halfword instruction names.
pub const INSTRUCTION_NAMES: [&str; 256] = [
    // 0o000 - 0o007
    "Car", "Cdr", "Endp", "Setup1DArray", "SetupForce1DArray", "BindLocative", "RestoreBindingStack", "Ephemeralp",
    // 0o010 - 0o017
    "StartCall", "Jump", "Tag", "Dereference", "LogicTailTest", "SpareOp015", "DoubleFloatOp", "SpareOp017",
    // 0o020 - 0o027
    "PushLexicalVar0", "PushLexicalVar1", "PushLexicalVar2", "PushLexicalVar3", "PushLexicalVar4", "PushLexicalVar5", "PushLexicalVar6", "PushLexicalVar7",
    // 0o030 - 0o037
    "Block0Write", "Block1Write", "Block2Write", "Block3Write", "Zerop", "Minusp", "Plusp", "SpareOp037",
    // 0o040 - 0o047
    "TypeMember0", "TypeMember1", "TypeMember2", "TypeMember3", "TypeMember4", "TypeMember5", "TypeMember6", "TypeMember7",
    // 0o050 - 0o057
    "LocateLocals", "CatchClose", "GenericDispatch", "MessageDispatch", "CheckPreemptRequest", "PushGlobalLogicVar", "NoOp", "Halt",
    // 0o060 - 0o067
    "BranchTrue", "BranchTrueElseExtraPop", "BranchTrueAndExtraPop", "BranchTrueExtraPop", "BranchTrueNoPop", "BranchTrueAndNoPop", "BranchTrueElseNoPop", "BranchTrueAndNoPopElseNoPopExtraPop",
    // 0o070 - 0o077
    "BranchFalse", "BranchFalseElseExtraPop", "BranchFalseAndExtraPop", "BranchFalseExtraPop", "BranchFalseNoPop", "BranchFalseAndNoPop", "BranchFalseElseNoPop", "BranchFalseAndNoPopElseNoPopExtraPop",
    // 0o100 - 0o107
    "Push", "PushNNils", "PushAddressSpRelative", "PushLocalLogicVars", "ReturnMultiple", "ReturnKludge", "TakeValues", "UnbindN",
    // 0o110 - 0o117
    "PushInstanceVar", "PushAddressInstanceVar", "PushInstanceVarOrdered", "PushAddressInstanceVarOrdered", "UnaryMinus", "ReturnSingle", "MemoryRead", "MemoryReadHeader",
    // 0o120 - 0o127
    "Block0Read", "Block1Read", "Block2Read", "Block3Read", "Block0ReadShift", "Block1ReadShift", "Block2ReadShift", "Block3ReadShift",
    // 0o130 - 0o137
    "Block0ReadTest", "Block1ReadTest", "Block2ReadTest", "Block3ReadTest", "FinishCallN", "FinishCallNApply", "FinishCallTos", "FinishCallTosApply",
    // 0o140 - 0o147
    "SetToCar", "SetToCdr", "SetToCdrPushCar", "Increment", "Decrement", "PointerIncrement", "SetCdrCode1", "SetCdrCode2",
    // 0o150 - 0o157
    "PushAddress", "SetSpToAddress", "SetSpToAddressSaveTos", "SpareOp153", "ReadInternalRegister", "WriteInternalRegister", "CoprocessorRead", "CoprocessorWrite",
    // 0o160 - 0o167
    "Block0ReadAlu", "Block1ReadAlu", "Block2ReadAlu", "Block3ReadAlu", "SpareOp164", "SpareOp165", "SpareOp166", "SpareOp167",
    // 0o170 - 0o177
    "Ldb", "CharLdb", "PLdb", "PTagLdb", "Branch", "LoopDecrementTos", "EntryRestAccepted", "EntryRestNotAccepted",
    // 0o200 - 0o207
    "Rplaca", "Rplacd", "Multiply", "Quotient", "Ceiling", "Floor", "Truncate", "Round",
    // 0o210 - 0o217
    "SpareOp210", "RationalQuotient", "Min", "Max", "Alu", "Logand", "Logxor", "Logior",
    // 0o220 - 0o227
    "Rot", "Lsh", "MultiplyDouble", "LshcBignumStep", "StackBlt", "Rgetf", "Member", "Assoc",
    // 0o230 - 0o237
    "PointerPlus", "PointerDifference", "Ash", "StoreConditional", "MemoryWrite", "PStoreContents", "BindLocativeToValue", "Unify",
    // 0o240 - 0o247
    "PopLexicalVar0", "PopLexicalVar1", "PopLexicalVar2", "PopLexicalVar3", "PopLexicalVar4", "PopLexicalVar5", "PopLexicalVar6", "PopLexicalVar7",
    // 0o250 - 0o257
    "MovemLexicalVar0", "MovemLexicalVar1", "MovemLexicalVar2", "MovemLexicalVar3", "MovemLexicalVar4", "MovemLexicalVar5", "MovemLexicalVar6", "MovemLexicalVar7",
    // 0o260 - 0o267
    "EqualNumber", "Lessp", "Greaterp", "Eql", "EqualNumberNoPop", "LesspNoPop", "GreaterpNoPop", "EqlNoPop",
    // 0o270 - 0o277
    "Eq", "SpareOp271", "SpareOp272", "Logtest", "EqNoPop", "SpareOp275", "SpareOp276", "LogtestNoPop",
    // 0o300 - 0o307
    "Add", "Sub", "32BitPlus", "32BitDifference", "AddBignumStep", "SubBignumStep", "MultiplyBignumStep", "DivideBignumStep",
    // 0o310 - 0o317
    "Aset1", "AllocateListBlock", "Aref1", "Aloc1", "StoreArrayLeader", "AllocateStructureBlock", "ArrayLeader", "AlocLeader",
    // 0o320 - 0o327
    "PopInstanceVar", "MovemInstanceVar", "PopInstanceVarOrdered", "MovemInstanceVarOrdered", "InstanceRef", "InstanceSet", "InstanceLoc", "SetTag",
    // 0o330 - 0o337
    "SpareOp330", "UnsignedLessp", "SpareOp332", "SpareOp333", "SpareOp334", "UnsignedLesspNoPop", "SpareOp336", "SpareOp337",
    // 0o340 - 0o347
    "Pop", "Movem", "MergeCdrNoPop", "SpareOp343", "SpareOp344", "SpareOp345", "SpareOp346", "SpareOp347",
    // 0o350 - 0o357
    "FastAref1", "FastAset1", "StackBltAddress", "SpareOp353", "SpareOp354", "SpareOp355", "SpareOp356", "SpareOp357",
    // 0o360 - 0o367
    "SpareOp360", "SpareOp361", "SpareOp362", "SpareOp363", "SpareOp364", "SpareOp365", "SpareOp366", "SpareOp367",
    // 0o370 - 0o377
    "Dpb", "CharDpb", "PDpb", "PTagDpb", "SpareOp374", "LoopIncrementTosLessThan", "CatchOpen", "SpareOp377",
];

use crate::register_names::get_register_name;

/// Format an 18-bit halfword instruction into human-readable assembly mnemonics.
pub fn format_halfword(inst: HalfwordInstruction) -> String {
    format_halfword_with_pc(inst, None)
}

/// Format an 18-bit halfword instruction with optional PC context for branch targets.
pub fn format_halfword_with_pc(inst: HalfwordInstruction, pc: Option<Pc>) -> String {
    use ivory_core::instruction::AddressingMode;

    let op_idx = inst.opcode as usize;
    let name = INSTRUCTION_NAMES.get(op_idx).copied().unwrap_or("UnknownOp");

    let operand_str = if inst.opcode == 0o154 {
        // ReadInternalRegister
        if let Some(reg_name) = get_register_name(inst.operand_10, false) {
            format!("{reg_name} ({:#05o})", inst.operand_10)
        } else {
            format!("REG[{:#05o}]", inst.operand_10)
        }
    } else if inst.opcode == 0o155 {
        // WriteInternalRegister
        if let Some(reg_name) = get_register_name(inst.operand_10, true) {
            format!("{reg_name} ({:#05o})", inst.operand_10)
        } else {
            format!("REG[{:#05o}]", inst.operand_10)
        }
    } else if inst.opcode == 0o115 {
        // ReturnSingle (10-bit register operand)
        match inst.operand_10 {
            0 | 0o1000 => "STACK".to_string(),
            0o40 | 0o1040 => "NIL".to_string(),
            0o41 | 0o1041 => "T".to_string(),
            reg => {
                if let Some(reg_name) = get_register_name(reg, false) {
                    format!("{reg_name} ({:#05o})", reg)
                } else {
                    format!("REG[{:#05o}]", reg)
                }
            }
        }
    } else if ivory_core::instruction::is_branch_opcode(inst.opcode) {
        let disp = inst.branch_displacement();
        if let Some(current_pc) = pc {
            let current_hw = (current_pc.address.as_u32() << 1) | (if current_pc.phase == Phase::Odd { 1 } else { 0 });
            let target_hw = (current_hw as i64 + disp as i64) as u32;
            let target_addr = Address(target_hw >> 1);
            let target_phase = if (target_hw & 1) != 0 { Phase::Odd } else { Phase::Even };
            let target_pc = Pc::new(target_addr, target_phase);
            format!("DEST[{disp:+}] (-> {target_pc})")
        } else {
            format!("DEST[{disp:+}]")
        }
    } else {
        match inst.mode {
            AddressingMode::FP => format!("FP[{:#04x}]", inst.offset),
            AddressingMode::LP => format!("LP[{:#04x}]", inst.offset),
            AddressingMode::SP => {
                if inst.offset == 0 {
                    "POP".to_string()
                } else {
                    format!("SP[{:+}]", (inst.offset as i32) - 255)
                }
            }
            AddressingMode::Immediate => format!("IMM[{:#04x}]", inst.offset),
        }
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
                format_halfword_with_pc(pair.even, Some(Pc::new(addr, Phase::Even))),
                format_halfword_with_pc(pair.odd, Some(Pc::new(addr, Phase::Odd))),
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
                let ascii: String = b.iter().map(|&c| if (32..=126).contains(&c) { c as char } else { '.' }).collect();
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

    for (i, &w) in words.iter().enumerate() {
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
