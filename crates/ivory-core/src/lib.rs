//! `ivory-core`: Symbolics Ivory processor core types and architectural definitions.

pub mod address;
pub mod cpu;
pub mod instruction;
pub mod types;

pub use address::Address;
pub use cpu::{CpuState, Pc, Phase};
pub use instruction::{AddressingMode, HalfwordInstruction, PackedInstructionPair};
pub use types::{CdrCode, DataType, Word};
