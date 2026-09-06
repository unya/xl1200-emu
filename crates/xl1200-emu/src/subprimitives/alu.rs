//! ALU and bitfield subprimitives for XL1200 execution unit.

use ivory_core::types::{CdrCode, DataType, Word};

/// Traps produced by arithmetic operations.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ArithmeticTrap {
    FixnumOverflow,
    DivideByZero,
}

/// Result of an execution unit micro-ALU operation.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AluResult {
    pub result: u32,
    pub overflow: bool,
    pub borrow: bool,
    pub less_than: bool,
    pub new_carry_in: Option<u32>,
}

/// ALU subprimitives performing microcode-level bitfield and integer arithmetic.
pub struct AluSubprimitives;

impl AluSubprimitives {
    /// Circular 32-bit left rotation by (count & 0x1F) bits.
    #[inline(always)]
    pub fn rot(val: u32, count: u32) -> u32 {
        val.rotate_left(count & 0x1F)
    }

    /// 32-bit logical shift. Positive shifts left, negative shifts right (zero-filled).
    /// Magnitudes >= 32 return 0.
    #[inline(always)]
    pub fn lsh(val: u32, shift: i32) -> u32 {
        if shift >= 32 || shift <= -32 {
            0
        } else if shift >= 0 {
            val << (shift as u32)
        } else {
            val >> ((-shift) as u32)
        }
    }

    /// Compute 64-bit mask for TYPE_MEMBER instructions from raw 18-bit halfword.
    #[inline(always)]
    pub fn type_member_mask(inst_raw: u32) -> u64 {
        let slice = ((inst_raw >> 8) & 0x0F) as u32;
        let byte_mask = (inst_raw & 0xFF) as u64;
        byte_mask << (slice * 4)
    }

    /// Micro-ALU execution according to internal register `ALU_AND_ROTATE_CONTROL` (0o0013).
    pub fn alu_compute(
        alu_ctrl: u32,
        op1: u32,
        op2: u32,
        rotate_latch: &mut u32,
    ) -> Result<AluResult, &'static str> {
        let function_class = (alu_ctrl >> 14) & 0x3;
        match function_class {
            0 => {
                // ALUFunctionBoolean (16 Common Lisp boole operations)
                let boole_op = (alu_ctrl >> 10) & 0xF;
                let result = match boole_op {
                    0 => 0,
                    1 => op1 & op2,
                    2 => (!op1) & op2,
                    3 => op2,
                    4 => op1 & (!op2),
                    5 => op1,
                    6 => op1 ^ op2,
                    7 => op1 | op2,
                    8 => !(op1 | op2),
                    9 => !(op1 ^ op2),
                    10 => !op1,
                    11 => (!op1) | op2,
                    12 => !op2,
                    13 => op1 | (!op2),
                    14 => !(op1 & op2),
                    15 => 0xFFFF_FFFF,
                    _ => unreachable!(),
                };
                Ok(AluResult {
                    result,
                    overflow: false,
                    borrow: false,
                    less_than: false,
                    new_carry_in: None,
                })
            }
            1 => {
                // ALUFunctionByte
                let rot = alu_ctrl & 0x1F;
                let siz = (alu_ctrl >> 5) & 0x1F;
                let bgnd_sel = (alu_ctrl >> 10) & 0x3;
                let bgnd = match bgnd_sel {
                    0 => op1,
                    1 => *rotate_latch,
                    _ => 0,
                };
                let rot_latch_en = (alu_ctrl >> 12) & 1;
                let byte_func = (alu_ctrl >> 13) & 1;
                let op2_rotated = op2.rotate_left(rot);
                if rot_latch_en != 0 {
                    *rotate_latch = op2_rotated;
                }
                let mask = if siz >= 31 {
                    0xFFFF_FFFFu32
                } else {
                    ((1u64 << (siz + 1)) - 1) as u32
                };
                let effective_mask = if byte_func == 1 {
                    mask.rotate_left(rot)
                } else {
                    mask
                };
                let result = (op2_rotated & effective_mask) | (bgnd & !effective_mask);
                Ok(AluResult {
                    result,
                    overflow: false,
                    borrow: false,
                    less_than: false,
                    new_carry_in: None,
                })
            }
            2 => {
                // ALUFunctionAdder
                let op2_sel = (alu_ctrl >> 11) & 0x3;
                let op2a = match op2_sel {
                    0 => op2,
                    1 => 0,
                    2 => (-(op2 as i32)) as u32,
                    _ => 0xFFFF_FFFF,
                };
                let carryin = (alu_ctrl >> 10) & 0x1;
                let sum64 = (op1 as u64) + (op2a as u64) + (carryin as u64);
                let result = (sum64 & 0xFFFF_FFFF) as u32;
                let overflow = ((sum64 >> 31) & 1) ^ ((sum64 >> 32) & 1) != 0;
                let carry_out = ((sum64 >> 32) & 1) as u32;
                let load_carry_in = ((alu_ctrl >> 24) & 1) != 0;
                let new_carry_in = if load_carry_in { Some(carry_out) } else { None };
                let borrow = op1 < op2a;
                let less_than = (op1 as i32) < (op2a as i32);
                Ok(AluResult {
                    result,
                    overflow,
                    borrow,
                    less_than,
                    new_carry_in,
                })
            }
            _ => Err("ALU multiply/divide unimplemented"),
        }
    }

    /// Standard Common Lisp bitfield extraction: `(ldb (byte size position) source)`.
    ///
    /// Extracts `size` bits starting at bit `position`.
    #[inline(always)]
    pub fn ldb(size: u8, position: u8, source: u32) -> u32 {
        let size = (size & 0x1F) as u32;
        let position = (position & 0x1F) as u32;
        let mask = if size >= 32 || size == 0 {
            0xFFFF_FFFF
        } else {
            (1u32 << size) - 1
        };
        (source >> position) & mask
    }

    /// Macroinstruction rotated bitfield extraction (physical Ivory `LDB` semantics):
    /// Rotates `source` left by `rotation`, then masks low `size` bits.
    #[inline(always)]
    pub fn ldb_rotated(size: u8, rotation: u8, source: u32) -> u32 {
        let mask = if size >= 32 { 0xFFFF_FFFF } else { (1u32 << size) - 1 };
        source.rotate_left(rotation as u32) & mask
    }

    /// Common Lisp bitfield deposit: `(dpb field (byte size position) background)`.
    ///
    /// Deposits `size` bits of `field` into `background` at bit `position`.
    #[inline(always)]
    pub fn dpb(field: u32, size: u8, position: u8, background: u32) -> u32 {
        let position = (position & 0x1F) as u32;
        let mask = if size >= 32 {
            0xFFFF_FFFFu64
        } else {
            (1u64 << size) - 1
        };
        let inplace_mask = (mask << position) as u32;
        let shifted_field = ((field as u64 & mask) << position) as u32;
        (background & !inplace_mask) | shifted_field
    }

    /// Fixnum 32-bit signed addition with overflow detection.
    #[inline]
    pub fn add_fixnum(w1: Word, w2: Word) -> Result<Word, ArithmeticTrap> {
        let v1 = w1.signed_data();
        let v2 = w2.signed_data();
        match v1.checked_add(v2) {
            Some(res) => Ok(Word::new(CdrCode::Next, DataType::Fixnum, res as u32)),
            None => Err(ArithmeticTrap::FixnumOverflow),
        }
    }

    /// Fixnum 32-bit signed subtraction with overflow detection.
    #[inline]
    pub fn sub_fixnum(w1: Word, w2: Word) -> Result<Word, ArithmeticTrap> {
        let v1 = w1.signed_data();
        let v2 = w2.signed_data();
        match v1.checked_sub(v2) {
            Some(res) => Ok(Word::new(CdrCode::Next, DataType::Fixnum, res as u32)),
            None => Err(ArithmeticTrap::FixnumOverflow),
        }
    }
}
