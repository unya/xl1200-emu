//! Disassembler implementation for Ivory instruction words and streams.

use ivory_core::address::Address;
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{DataType, Word};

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
            // Check if branch instruction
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
