//! Instruction formats, opcodes, and decoding for the Symbolics Ivory architecture.

use crate::types::{CdrCode, Word};

/// Addressing modes for 18-bit packed instructions (bits 9:8 of operand field).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum AddressingMode {
    /// Frame Pointer relative (FP + offset, mode 00)
    FP,
    /// Local Pointer relative (LP + offset, mode 01)
    LP,
    /// Stack Pointer relative (SP, mode 10): pop if offset==0, else relative
    SP,
    /// Immediate constant (mode 11)
    Immediate,
}

impl AddressingMode {
    #[inline]
    pub const fn from_bits(bits: u8) -> Self {
        match bits & 0x3 {
            0 => AddressingMode::FP,
            1 => AddressingMode::LP,
            2 => AddressingMode::SP,
            _ => AddressingMode::Immediate,
        }
    }
}

/// Master opcode constants matching Symbolics `xtranslat.lisp` and `idispat.as`.
pub mod op {
    pub const CAR: u8 = 0o000;
    pub const CDR: u8 = 0o001;
    pub const ENDP: u8 = 0o002;
    pub const SETUP_1D_ARRAY: u8 = 0o003;
    pub const SETUP_FORCE_1D_ARRAY: u8 = 0o004;
    pub const BIND_LOCATIVE: u8 = 0o005;
    pub const RESTORE_BINDING_STACK: u8 = 0o006;
    pub const EPHEMERALP: u8 = 0o007;
    pub const START_CALL: u8 = 0o010;
    pub const JUMP: u8 = 0o011;
    pub const TAG: u8 = 0o012;
    pub const DEREFERENCE: u8 = 0o013;
    pub const LOGIC_TAIL_TEST: u8 = 0o014;
    pub const DOUBLE_FLOAT_OP: u8 = 0o016;
    pub const PUSH_LEXICAL_VAR_0: u8 = 0o020;
    pub const PUSH_LEXICAL_VAR_1: u8 = 0o021;
    pub const PUSH_LEXICAL_VAR_2: u8 = 0o022;
    pub const PUSH_LEXICAL_VAR_3: u8 = 0o023;
    pub const PUSH_LEXICAL_VAR_4: u8 = 0o024;
    pub const PUSH_LEXICAL_VAR_5: u8 = 0o025;
    pub const PUSH_LEXICAL_VAR_6: u8 = 0o026;
    pub const PUSH_LEXICAL_VAR_7: u8 = 0o027;
    pub const BLOCK_0_WRITE: u8 = 0o030;
    pub const BLOCK_1_WRITE: u8 = 0o031;
    pub const BLOCK_2_WRITE: u8 = 0o032;
    pub const BLOCK_3_WRITE: u8 = 0o033;
    pub const ZEROP: u8 = 0o034;
    pub const MINUSP: u8 = 0o035;
    pub const PLUSP: u8 = 0o036;
    pub const TYPE_MEMBER_0: u8 = 0o040;
    pub const TYPE_MEMBER_1: u8 = 0o041;
    pub const TYPE_MEMBER_2: u8 = 0o042;
    pub const TYPE_MEMBER_3: u8 = 0o043;
    pub const TYPE_MEMBER_4: u8 = 0o044;
    pub const TYPE_MEMBER_5: u8 = 0o045;
    pub const TYPE_MEMBER_6: u8 = 0o046;
    pub const TYPE_MEMBER_7: u8 = 0o047;
    pub const LOCATE_LOCALS: u8 = 0o050;
    pub const CATCH_CLOSE: u8 = 0o051;
    pub const GENERIC_DISPATCH: u8 = 0o052;
    pub const MESSAGE_DISPATCH: u8 = 0o053;
    pub const CHECK_PREEMPT_REQUEST: u8 = 0o054;
    pub const PUSH_GLOBAL_LOGIC_VARIABLE: u8 = 0o055;
    pub const NO_OP: u8 = 0o056;
    pub const HALT: u8 = 0o057;
    pub const BRANCH_TRUE: u8 = 0o060;
    pub const BRANCH_TRUE_ELSE_EXTRA_POP: u8 = 0o061;
    pub const BRANCH_TRUE_AND_EXTRA_POP: u8 = 0o062;
    pub const BRANCH_TRUE_EXTRA_POP: u8 = 0o063;
    pub const BRANCH_TRUE_NO_POP: u8 = 0o064;
    pub const BRANCH_TRUE_AND_NO_POP: u8 = 0o065;
    pub const BRANCH_TRUE_ELSE_NO_POP: u8 = 0o066;
    pub const BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP: u8 = 0o067;
    pub const BRANCH_FALSE: u8 = 0o070;
    pub const BRANCH_FALSE_ELSE_EXTRA_POP: u8 = 0o071;
    pub const BRANCH_FALSE_AND_EXTRA_POP: u8 = 0o072;
    pub const BRANCH_FALSE_EXTRA_POP: u8 = 0o073;
    pub const BRANCH_FALSE_NO_POP: u8 = 0o074;
    pub const BRANCH_FALSE_AND_NO_POP: u8 = 0o075;
    pub const BRANCH_FALSE_ELSE_NO_POP: u8 = 0o076;
    pub const BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP: u8 = 0o077;
    pub const PUSH: u8 = 0o0100;
    pub const PUSH_N_NILS: u8 = 0o0101;
    pub const PUSH_ADDRESS_SP_RELATIVE: u8 = 0o0102;
    pub const PUSH_LOCAL_LOGIC_VARIABLES: u8 = 0o0103;
    pub const RETURN_MULTIPLE: u8 = 0o0104;
    pub const RETURN_KLUDGE: u8 = 0o0105;
    pub const TAKE_VALUES: u8 = 0o0106;
    pub const UNBIND_N: u8 = 0o0107;
    pub const PUSH_INSTANCE_VARIABLE: u8 = 0o0110;
    pub const PUSH_ADDRESS_INSTANCE_VARIABLE: u8 = 0o0111;
    pub const PUSH_INSTANCE_VARIABLE_ORDERED: u8 = 0o0112;
    pub const PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED: u8 = 0o0113;
    pub const UNARY_MINUS: u8 = 0o0114;
    pub const RETURN_SINGLE: u8 = 0o0115;
    pub const MEMORY_READ: u8 = 0o0116;
    pub const MEMORY_READ_HEADER: u8 = 0o0117;
    pub const BLOCK_0_READ: u8 = 0o0120;
    pub const BLOCK_1_READ: u8 = 0o0121;
    pub const BLOCK_2_READ: u8 = 0o0122;
    pub const BLOCK_3_READ: u8 = 0o0123;
    pub const BLOCK_0_READ_SHIFT: u8 = 0o0124;
    pub const BLOCK_1_READ_SHIFT: u8 = 0o0125;
    pub const BLOCK_2_READ_SHIFT: u8 = 0o0126;
    pub const BLOCK_3_READ_SHIFT: u8 = 0o0127;
    pub const BLOCK_0_READ_TEST: u8 = 0o0130;
    pub const BLOCK_1_READ_TEST: u8 = 0o0131;
    pub const BLOCK_2_READ_TEST: u8 = 0o0132;
    pub const BLOCK_3_READ_TEST: u8 = 0o0133;
    pub const FINISH_CALL_N: u8 = 0o0134;
    pub const FINISH_CALL_N_APPLY: u8 = 0o0135;
    pub const FINISH_CALL_TOS: u8 = 0o0136;
    pub const FINISH_CALL_TOS_APPLY: u8 = 0o0137;
    pub const SET_TO_CAR: u8 = 0o0140;
    pub const SET_TO_CDR: u8 = 0o0141;
    pub const SET_TO_CDR_PUSH_CAR: u8 = 0o0142;
    pub const INCREMENT: u8 = 0o0143;
    pub const DECREMENT: u8 = 0o0144;
    pub const POINTER_INCREMENT: u8 = 0o0145;
    pub const SET_CDR_CODE_1: u8 = 0o0146;
    pub const SET_CDR_CODE_2: u8 = 0o0147;
    pub const PUSH_ADDRESS: u8 = 0o0150;
    pub const SET_SP_TO_ADDRESS: u8 = 0o0151;
    pub const SET_SP_TO_ADDRESS_SAVE_TOS: u8 = 0o0152;
    pub const READ_INTERNAL_REGISTER: u8 = 0o0154;
    pub const WRITE_INTERNAL_REGISTER: u8 = 0o0155;
    pub const COPROCESSOR_READ: u8 = 0o0156;
    pub const COPROCESSOR_WRITE: u8 = 0o0157;
    pub const BLOCK_0_READ_ALU: u8 = 0o0160;
    pub const BLOCK_1_READ_ALU: u8 = 0o0161;
    pub const BLOCK_2_READ_ALU: u8 = 0o0162;
    pub const BLOCK_3_READ_ALU: u8 = 0o0163;
    pub const LDB: u8 = 0o0170;
    pub const CHAR_LDB: u8 = 0o0171;
    pub const P_LDB: u8 = 0o0172;
    pub const P_TAG_LDB: u8 = 0o0173;
    pub const BRANCH: u8 = 0o0174;
    pub const LOOP_DECREMENT_TOS: u8 = 0o0175;
    pub const ENTRY_REST_ACCEPTED: u8 = 0o0176;
    pub const ENTRY_REST_NOT_ACCEPTED: u8 = 0o0177;
    pub const RPLACA: u8 = 0o0200;
    pub const RPLACD: u8 = 0o0201;
    pub const MULTIPLY: u8 = 0o0202;
    pub const QUOTIENT: u8 = 0o0203;
    pub const CEILING: u8 = 0o0204;
    pub const FLOOR: u8 = 0o0205;
    pub const TRUNCATE: u8 = 0o0206;
    pub const ROUND: u8 = 0o0207;
    pub const RATIONAL_QUOTIENT: u8 = 0o0211;
    pub const MIN: u8 = 0o0212;
    pub const MAX: u8 = 0o0213;
    pub const ALU: u8 = 0o0214;
    pub const LOGAND: u8 = 0o0215;
    pub const LOGXOR: u8 = 0o0216;
    pub const LOGIOR: u8 = 0o0217;
    pub const ROT: u8 = 0o0220;
    pub const LSH: u8 = 0o0221;
    pub const MULTIPLY_DOUBLE: u8 = 0o0222;
    pub const LSHC_BIGNUM_STEP: u8 = 0o0223;
    pub const STACK_BLT: u8 = 0o0224;
    pub const RGETF: u8 = 0o0225;
    pub const MEMBER: u8 = 0o0226;
    pub const ASSOC: u8 = 0o0227;
    pub const POINTER_PLUS: u8 = 0o0230;
    pub const POINTER_DIFFERENCE: u8 = 0o0231;
    pub const ASH: u8 = 0o0232;
    pub const STORE_CONDITIONAL: u8 = 0o0233;
    pub const MEMORY_WRITE: u8 = 0o0234;
    pub const P_STORE_CONTENTS: u8 = 0o0235;
    pub const BIND_LOCATIVE_TO_VALUE: u8 = 0o0236;
    pub const UNIFY: u8 = 0o0237;
    pub const POP_LEXICAL_VAR_0: u8 = 0o0240;
    pub const POP_LEXICAL_VAR_1: u8 = 0o0241;
    pub const POP_LEXICAL_VAR_2: u8 = 0o0242;
    pub const POP_LEXICAL_VAR_3: u8 = 0o0243;
    pub const POP_LEXICAL_VAR_4: u8 = 0o0244;
    pub const POP_LEXICAL_VAR_5: u8 = 0o0245;
    pub const POP_LEXICAL_VAR_6: u8 = 0o0246;
    pub const POP_LEXICAL_VAR_7: u8 = 0o0247;
    pub const MOVEM_LEXICAL_VAR_0: u8 = 0o0250;
    pub const MOVEM_LEXICAL_VAR_1: u8 = 0o0251;
    pub const MOVEM_LEXICAL_VAR_2: u8 = 0o0252;
    pub const MOVEM_LEXICAL_VAR_3: u8 = 0o0253;
    pub const MOVEM_LEXICAL_VAR_4: u8 = 0o0254;
    pub const MOVEM_LEXICAL_VAR_5: u8 = 0o0255;
    pub const MOVEM_LEXICAL_VAR_6: u8 = 0o0256;
    pub const MOVEM_LEXICAL_VAR_7: u8 = 0o0257;
    pub const EQUAL_NUMBER: u8 = 0o0260;
    pub const LESSP: u8 = 0o0261;
    pub const GREATERP: u8 = 0o0262;
    pub const EQL: u8 = 0o0263;
    pub const EQUAL_NUMBER_NO_POP: u8 = 0o0264;
    pub const LESSP_NO_POP: u8 = 0o0265;
    pub const GREATERP_NO_POP: u8 = 0o0266;
    pub const EQL_NO_POP: u8 = 0o0267;
    pub const EQ: u8 = 0o0270;
    pub const LOGTEST: u8 = 0o0273;
    pub const EQ_NO_POP: u8 = 0o0274;
    pub const LOGTEST_NO_POP: u8 = 0o0277;
    pub const ADD: u8 = 0o0300;
    pub const SUB: u8 = 0o0301;
    pub const PLUS_32_BIT: u8 = 0o0302;
    pub const DIFFERENCE_32_BIT: u8 = 0o0303;
    pub const ADD_BIGNUM_STEP: u8 = 0o0304;
    pub const SUB_BIGNUM_STEP: u8 = 0o0305;
    pub const MULTIPLY_BIGNUM_STEP: u8 = 0o0306;
    pub const DIVIDE_BIGNUM_STEP: u8 = 0o0307;
    pub const ASET_1: u8 = 0o0310;
    pub const ALLOCATE_LIST_BLOCK: u8 = 0o0311;
    pub const AREF_1: u8 = 0o0312;
    pub const ALOC_1: u8 = 0o0313;
    pub const STORE_ARRAY_LEADER: u8 = 0o0314;
    pub const ALLOCATE_STRUCTURE_BLOCK: u8 = 0o0315;
    pub const ARRAY_LEADER: u8 = 0o0316;
    pub const ALOC_LEADER: u8 = 0o0317;
    pub const POP_INSTANCE_VARIABLE: u8 = 0o0320;
    pub const MOVEM_INSTANCE_VARIABLE: u8 = 0o0321;
    pub const POP_INSTANCE_VARIABLE_ORDERED: u8 = 0o0322;
    pub const MOVEM_INSTANCE_VARIABLE_ORDERED: u8 = 0o0323;
    pub const INSTANCE_REF: u8 = 0o0324;
    pub const INSTANCE_SET: u8 = 0o0325;
    pub const INSTANCE_LOC: u8 = 0o0326;
    pub const SET_TAG: u8 = 0o0327;
    pub const UNSIGNED_LESSP: u8 = 0o0331;
    pub const UNSIGNED_LESSP_NO_POP: u8 = 0o0335;
    pub const POP: u8 = 0o0340;
    pub const MOVEM: u8 = 0o0341;
    pub const MERGE_CDR_NO_POP: u8 = 0o0342;
    pub const FAST_AREF_1: u8 = 0o0350;
    pub const FAST_ASET_1: u8 = 0o0351;
    pub const STACK_BLT_ADDRESS: u8 = 0o0352;
    pub const DPB: u8 = 0o0370;
    pub const CHAR_DPB: u8 = 0o0371;
    pub const P_DPB: u8 = 0o0372;
    pub const P_TAG_DPB: u8 = 0o0373;
    pub const LOOP_INCREMENT_TOS_LESS_THAN: u8 = 0o0375;
    pub const CATCH_OPEN: u8 = 0o0376;
}

/// A decoded 18-bit halfword instruction.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HalfwordInstruction {
    /// 8-bit opcode (bits 17:10)
    pub opcode: u8,
    /// Addressing mode (bits 9:8)
    pub mode: AddressingMode,
    /// 8-bit offset / immediate field (bits 7:0)
    pub offset: u8,
    /// Raw 10-bit operand field (bits 9:0)
    pub operand_10: u16,
    /// Raw 18-bit instruction halfword
    pub raw: u32,
}

impl HalfwordInstruction {
    pub const MASK_18BIT: u32 = 0x3_FFFF;

    #[inline]
    pub const fn from_raw(raw: u32) -> Self {
        let raw = raw & Self::MASK_18BIT;
        let opcode = ((raw >> 10) & 0xFF) as u8;
        let mode_bits = ((raw >> 8) & 0x3) as u8;
        let mode = AddressingMode::from_bits(mode_bits);
        let offset = (raw & 0xFF) as u8;
        let operand_10 = (raw & 0x3FF) as u16;
        Self {
            opcode,
            mode,
            offset,
            operand_10,
            raw,
        }
    }

    /// Whether this operand specifies popping the stack (mode == SP && offset == 0).
    #[inline]
    pub fn is_pop(&self) -> bool {
        self.mode == AddressingMode::SP && self.offset == 0
    }

    /// Signed 10-bit branch displacement (two's complement sign-extended).
    #[inline]
    pub fn branch_displacement(&self) -> i32 {
        let d10 = (self.raw & 0x3FF) as i32;
        if (d10 & 0x200) != 0 {
            d10 - 1024
        } else {
            d10
        }
    }

    /// Backwards-compatible legacy getter for 8-bit offset operand.
    #[inline]
    pub fn operand(&self) -> u8 {
        self.offset
    }

    /// Backwards-compatible legacy getter for addressing mode.
    #[inline]
    pub fn addressing_mode(&self) -> AddressingMode {
        self.mode
    }
}

/// Returns true if the opcode uses the 10-bit signed branch displacement format.
#[inline]
pub fn is_branch_opcode(opcode: u8) -> bool {
    matches!(opcode, 0o060..=0o077 | 0o174 | 0o175 | 0o375)
}

/// A pair of packed instructions extracted from a 40-bit Ivory instruction word.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PackedInstructionPair {
    pub even: HalfwordInstruction,
    pub odd: HalfwordInstruction,
    pub cdr: CdrCode,
}

impl Word {
    /// Extract even 18-bit instruction halfword (bits 17:0 of data payload).
    #[inline]
    pub fn even_instruction(&self) -> HalfwordInstruction {
        HalfwordInstruction::from_raw(self.data() & 0x3_FFFF)
    }

    /// Extract odd 18-bit instruction halfword:
    /// High 4 bits from tag <3:0>, low 14 bits from data <31:18>.
    #[inline]
    pub fn odd_instruction(&self) -> HalfwordInstruction {
        let tag = self.tag_bits();
        let data = self.data();
        let raw = (((tag & 0xF) as u32) << 14) | ((data >> 18) & 0x3FFF);
        HalfwordInstruction::from_raw(raw)
    }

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
