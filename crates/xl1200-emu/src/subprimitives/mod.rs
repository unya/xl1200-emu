//! CPU Subprimitives: low-level execution units and pseudo-microcode operations.
//!
//! Subprimitives systematize low-level hardware mechanisms:
//! - `alu`: Bitfield extraction (`ldb`), deposit (`dpb`), and Fixnum arithmetic.
//! - `bar`: Base Address Registers (`BAR0`..`BAR3`) and high-speed array indexing.
//! - `memory`: Physical PMA direct access, virtual VMA translation, and forwarding pointer chasing.
//! - `register`: Internal register file accessors and stack frame operations.

pub mod alu;
pub mod bar;
pub mod memory;
pub mod register;

pub use alu::{AluResult, AluSubprimitives, ArithmeticTrap};
pub use bar::{ArrayElementType, ArrayFault, BarRegister, BarSubprimitives};
pub use memory::{MemoryCycle, MemoryFault, MemorySubprimitives};
pub use register::RegisterSubprimitives;
