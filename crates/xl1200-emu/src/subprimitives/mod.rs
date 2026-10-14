//! CPU Subprimitives: low-level execution units and pseudo-microcode operations.
//!
//! Subprimitives systematize low-level hardware mechanisms:
//! - `alu`: Bitfield extraction (`ldb`), deposit (`dpb`), and Fixnum arithmetic.
//! - `bar`: Base Address Registers (`BAR0`..`BAR3`) and high-speed array indexing.
//! - `memory`: Physical PMA direct access, virtual VMA translation, and forwarding pointer chasing.
//! - `register`: Internal register file accessors and stack frame operations.
//! - `frame`: Call frame creation, function dispatch, and frame unwinding.
//! - `lexical`: Lexical variable accessor operations.

pub mod alu;
pub mod bar;
pub mod frame;
pub mod lexical;
pub mod memory;
pub mod register;
pub mod start;

pub use alu::{AluResult, AluSubprimitives, ArithmeticTrap};
pub use bar::{ArrayElementType, ArrayFault, BarRegister, BarSubprimitives};
pub use frame::FrameSubprimitives;
pub use lexical::LexicalSubprimitives;
pub use memory::{MemoryCycle, MemoryFault, MemorySubprimitives};
pub use register::RegisterSubprimitives;
pub use start::{
    read_startup_vector, setup_genera_start_frame, GeneraStartupInfo,
    CANONICAL_SYSTEM_STARTUP_ADDR, FEP_COMM_SLOT_STARTUP, INIT_SP, SYSTEM_COMM_SLOT_STARTUP,
};
