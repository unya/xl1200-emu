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

/// Returns the canonical mnemonic name for an Ivory opcode.
pub fn mnemonic(opcode: u8) -> &'static str {
    match opcode {
        op::CAR => "Car",
        op::CDR => "Cdr",
        op::ENDP => "Endp",
        op::SETUP_1D_ARRAY => "Setup1DArray",
        op::SETUP_FORCE_1D_ARRAY => "SetupForce1DArray",
        op::BIND_LOCATIVE => "BindLocative",
        op::RESTORE_BINDING_STACK => "RestoreBindingStack",
        op::EPHEMERALP => "Ephemeralp",
        op::START_CALL => "StartCall",
        op::JUMP => "Jump",
        op::TAG => "Tag",
        op::DEREFERENCE => "Dereference",
        op::LOGIC_TAIL_TEST => "LogicTailTest",
        op::DOUBLE_FLOAT_OP => "DoubleFloatOp",
        op::PUSH_LEXICAL_VAR_0 => "PushLexicalVar0",
        op::PUSH_LEXICAL_VAR_1 => "PushLexicalVar1",
        op::PUSH_LEXICAL_VAR_2 => "PushLexicalVar2",
        op::PUSH_LEXICAL_VAR_3 => "PushLexicalVar3",
        op::PUSH_LEXICAL_VAR_4 => "PushLexicalVar4",
        op::PUSH_LEXICAL_VAR_5 => "PushLexicalVar5",
        op::PUSH_LEXICAL_VAR_6 => "PushLexicalVar6",
        op::PUSH_LEXICAL_VAR_7 => "PushLexicalVar7",
        op::BLOCK_0_WRITE => "Block0Write",
        op::BLOCK_1_WRITE => "Block1Write",
        op::BLOCK_2_WRITE => "Block2Write",
        op::BLOCK_3_WRITE => "Block3Write",
        op::ZEROP => "Zerop",
        op::MINUSP => "Minusp",
        op::PLUSP => "Plusp",
        op::TYPE_MEMBER_0 => "TypeMember0",
        op::TYPE_MEMBER_1 => "TypeMember1",
        op::TYPE_MEMBER_2 => "TypeMember2",
        op::TYPE_MEMBER_3 => "TypeMember3",
        op::TYPE_MEMBER_4 => "TypeMember4",
        op::TYPE_MEMBER_5 => "TypeMember5",
        op::TYPE_MEMBER_6 => "TypeMember6",
        op::TYPE_MEMBER_7 => "TypeMember7",
        op::LOCATE_LOCALS => "LocateLocals",
        op::CATCH_CLOSE => "CatchClose",
        op::GENERIC_DISPATCH => "GenericDispatch",
        op::MESSAGE_DISPATCH => "MessageDispatch",
        op::CHECK_PREEMPT_REQUEST => "CheckPreemptRequest",
        op::PUSH_GLOBAL_LOGIC_VARIABLE => "PushGlobalLogicVariable",
        op::NO_OP => "NoOp",
        op::HALT => "Halt",
        op::BRANCH_TRUE => "BranchTrue",
        op::BRANCH_TRUE_ELSE_EXTRA_POP => "BranchTrueElseExtraPop",
        op::BRANCH_TRUE_AND_EXTRA_POP => "BranchTrueAndExtraPop",
        op::BRANCH_TRUE_EXTRA_POP => "BranchTrueExtraPop",
        op::BRANCH_TRUE_NO_POP => "BranchTrueNoPop",
        op::BRANCH_TRUE_AND_NO_POP => "BranchTrueAndNoPop",
        op::BRANCH_TRUE_ELSE_NO_POP => "BranchTrueElseNoPop",
        op::BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => "BranchTrueAndNoPopElseNoPopExtraPop",
        op::BRANCH_FALSE => "BranchFalse",
        op::BRANCH_FALSE_ELSE_EXTRA_POP => "BranchFalseElseExtraPop",
        op::BRANCH_FALSE_AND_EXTRA_POP => "BranchFalseAndExtraPop",
        op::BRANCH_FALSE_EXTRA_POP => "BranchFalseExtraPop",
        op::BRANCH_FALSE_NO_POP => "BranchFalseNoPop",
        op::BRANCH_FALSE_AND_NO_POP => "BranchFalseAndNoPop",
        op::BRANCH_FALSE_ELSE_NO_POP => "BranchFalseElseNoPop",
        op::BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP => "BranchFalseAndNoPopElseNoPopExtraPop",
        op::PUSH => "Push",
        op::PUSH_N_NILS => "PushNNils",
        op::PUSH_ADDRESS_SP_RELATIVE => "PushAddressSpRelative",
        op::PUSH_LOCAL_LOGIC_VARIABLES => "PushLocalLogicVariables",
        op::RETURN_MULTIPLE => "ReturnMultiple",
        op::RETURN_KLUDGE => "ReturnKludge",
        op::TAKE_VALUES => "TakeValues",
        op::UNBIND_N => "UnbindN",
        op::PUSH_INSTANCE_VARIABLE => "PushInstanceVariable",
        op::PUSH_ADDRESS_INSTANCE_VARIABLE => "PushAddressInstanceVariable",
        op::PUSH_INSTANCE_VARIABLE_ORDERED => "PushInstanceVariableOrdered",
        op::PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED => "PushAddressInstanceVariableOrdered",
        op::UNARY_MINUS => "UnaryMinus",
        op::RETURN_SINGLE => "ReturnSingle",
        op::MEMORY_READ => "MemoryRead",
        op::MEMORY_READ_HEADER => "MemoryReadHeader",
        op::BLOCK_0_READ => "Block0Read",
        op::BLOCK_1_READ => "Block1Read",
        op::BLOCK_2_READ => "Block2Read",
        op::BLOCK_3_READ => "Block3Read",
        op::BLOCK_0_READ_SHIFT => "Block0ReadShift",
        op::BLOCK_1_READ_SHIFT => "Block1ReadShift",
        op::BLOCK_2_READ_SHIFT => "Block2ReadShift",
        op::BLOCK_3_READ_SHIFT => "Block3ReadShift",
        op::BLOCK_0_READ_TEST => "Block0ReadTest",
        op::BLOCK_1_READ_TEST => "Block1ReadTest",
        op::BLOCK_2_READ_TEST => "Block2ReadTest",
        op::BLOCK_3_READ_TEST => "Block3ReadTest",
        op::FINISH_CALL_N => "FinishCallN",
        op::FINISH_CALL_N_APPLY => "FinishCallNApply",
        op::FINISH_CALL_TOS => "FinishCallTos",
        op::FINISH_CALL_TOS_APPLY => "FinishCallTosApply",
        op::SET_TO_CAR => "SetToCar",
        op::SET_TO_CDR => "SetToCdr",
        op::SET_TO_CDR_PUSH_CAR => "SetToCdrPushCar",
        op::INCREMENT => "Increment",
        op::DECREMENT => "Decrement",
        op::POINTER_INCREMENT => "PointerIncrement",
        op::SET_CDR_CODE_1 => "SetCdrCode1",
        op::SET_CDR_CODE_2 => "SetCdrCode2",
        op::PUSH_ADDRESS => "PushAddress",
        op::SET_SP_TO_ADDRESS => "SetSpToAddress",
        op::SET_SP_TO_ADDRESS_SAVE_TOS => "SetSpToAddressSaveTos",
        op::READ_INTERNAL_REGISTER => "ReadInternalRegister",
        op::WRITE_INTERNAL_REGISTER => "WriteInternalRegister",
        op::COPROCESSOR_READ => "CoprocessorRead",
        op::COPROCESSOR_WRITE => "CoprocessorWrite",
        op::BLOCK_0_READ_ALU => "Block0ReadAlu",
        op::BLOCK_1_READ_ALU => "Block1ReadAlu",
        op::BLOCK_2_READ_ALU => "Block2ReadAlu",
        op::BLOCK_3_READ_ALU => "Block3ReadAlu",
        op::LDB => "Ldb",
        op::CHAR_LDB => "CharLdb",
        op::P_LDB => "PLdb",
        op::P_TAG_LDB => "PTagLdb",
        op::BRANCH => "Branch",
        op::LOOP_DECREMENT_TOS => "LoopDecrementTos",
        op::ENTRY_REST_ACCEPTED => "EntryRestAccepted",
        op::ENTRY_REST_NOT_ACCEPTED => "EntryRestNotAccepted",
        op::RPLACA => "Rplaca",
        op::RPLACD => "Rplacd",
        op::MULTIPLY => "Multiply",
        op::QUOTIENT => "Quotient",
        op::CEILING => "Ceiling",
        op::FLOOR => "Floor",
        op::TRUNCATE => "Truncate",
        op::ROUND => "Round",
        op::RATIONAL_QUOTIENT => "RationalQuotient",
        op::MIN => "Min",
        op::MAX => "Max",
        op::ALU => "Alu",
        op::LOGAND => "Logand",
        op::LOGXOR => "Logxor",
        op::LOGIOR => "Logior",
        op::ROT => "Rot",
        op::LSH => "Lsh",
        op::MULTIPLY_DOUBLE => "MultiplyDouble",
        op::LSHC_BIGNUM_STEP => "LshcBignumStep",
        op::STACK_BLT => "StackBlt",
        op::RGETF => "Rgetf",
        op::MEMBER => "Member",
        op::ASSOC => "Assoc",
        op::POINTER_PLUS => "PointerPlus",
        op::POINTER_DIFFERENCE => "PointerDifference",
        op::ASH => "Ash",
        op::STORE_CONDITIONAL => "StoreConditional",
        op::MEMORY_WRITE => "MemoryWrite",
        op::P_STORE_CONTENTS => "PStoreContents",
        op::BIND_LOCATIVE_TO_VALUE => "BindLocativeToValue",
        op::UNIFY => "Unify",
        op::POP_LEXICAL_VAR_0 => "PopLexicalVar0",
        op::POP_LEXICAL_VAR_1 => "PopLexicalVar1",
        op::POP_LEXICAL_VAR_2 => "PopLexicalVar2",
        op::POP_LEXICAL_VAR_3 => "PopLexicalVar3",
        op::POP_LEXICAL_VAR_4 => "PopLexicalVar4",
        op::POP_LEXICAL_VAR_5 => "PopLexicalVar5",
        op::POP_LEXICAL_VAR_6 => "PopLexicalVar6",
        op::POP_LEXICAL_VAR_7 => "PopLexicalVar7",
        op::MOVEM_LEXICAL_VAR_0 => "MovemLexicalVar0",
        op::MOVEM_LEXICAL_VAR_1 => "MovemLexicalVar1",
        op::MOVEM_LEXICAL_VAR_2 => "MovemLexicalVar2",
        op::MOVEM_LEXICAL_VAR_3 => "MovemLexicalVar3",
        op::MOVEM_LEXICAL_VAR_4 => "MovemLexicalVar4",
        op::MOVEM_LEXICAL_VAR_5 => "MovemLexicalVar5",
        op::MOVEM_LEXICAL_VAR_6 => "MovemLexicalVar6",
        op::MOVEM_LEXICAL_VAR_7 => "MovemLexicalVar7",
        op::EQUAL_NUMBER => "EqualNumber",
        op::LESSP => "Lessp",
        op::GREATERP => "Greaterp",
        op::EQL => "Eql",
        op::EQUAL_NUMBER_NO_POP => "EqualNumberNoPop",
        op::LESSP_NO_POP => "LesspNoPop",
        op::GREATERP_NO_POP => "GreaterpNoPop",
        op::EQL_NO_POP => "EqlNoPop",
        op::EQ => "Eq",
        op::LOGTEST => "Logtest",
        op::EQ_NO_POP => "EqNoPop",
        op::LOGTEST_NO_POP => "LogtestNoPop",
        op::ADD => "Add",
        op::SUB => "Sub",
        op::PLUS_32_BIT => "Plus32Bit",
        op::DIFFERENCE_32_BIT => "Difference32Bit",
        op::ADD_BIGNUM_STEP => "AddBignumStep",
        op::SUB_BIGNUM_STEP => "SubBignumStep",
        op::MULTIPLY_BIGNUM_STEP => "MultiplyBignumStep",
        op::DIVIDE_BIGNUM_STEP => "DivideBignumStep",
        op::ASET_1 => "Aset1",
        op::ALLOCATE_LIST_BLOCK => "AllocateListBlock",
        op::AREF_1 => "Aref1",
        op::ALOC_1 => "Aloc1",
        op::STORE_ARRAY_LEADER => "StoreArrayLeader",
        op::ALLOCATE_STRUCTURE_BLOCK => "AllocateStructureBlock",
        op::ARRAY_LEADER => "ArrayLeader",
        op::ALOC_LEADER => "AlocLeader",
        op::POP_INSTANCE_VARIABLE => "PopInstanceVariable",
        op::MOVEM_INSTANCE_VARIABLE => "MovemInstanceVariable",
        op::POP_INSTANCE_VARIABLE_ORDERED => "PopInstanceVariableOrdered",
        op::MOVEM_INSTANCE_VARIABLE_ORDERED => "MovemInstanceVariableOrdered",
        op::INSTANCE_REF => "InstanceRef",
        op::INSTANCE_SET => "InstanceSet",
        op::INSTANCE_LOC => "InstanceLoc",
        op::SET_TAG => "SetTag",
        op::UNSIGNED_LESSP => "UnsignedLessp",
        op::UNSIGNED_LESSP_NO_POP => "UnsignedLesspNoPop",
        op::POP => "Pop",
        op::MOVEM => "Movem",
        op::MERGE_CDR_NO_POP => "MergeCdrNoPop",
        op::FAST_AREF_1 => "FastAref1",
        op::FAST_ASET_1 => "FastAset1",
        op::STACK_BLT_ADDRESS => "StackBltAddress",
        op::DPB => "Dpb",
        op::CHAR_DPB => "CharDpb",
        op::P_DPB => "PDpb",
        op::P_TAG_DPB => "PTagDpb",
        op::LOOP_INCREMENT_TOS_LESS_THAN => "LoopIncrementTosLessThan",
        op::CATCH_OPEN => "CatchOpen",
        _ => "UnknownOp",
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
