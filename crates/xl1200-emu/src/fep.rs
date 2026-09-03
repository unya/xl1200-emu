//! Front End Processor (FEP) subsystem for Symbolics XL1200.
//!
//! On physical XL1200 machines, the FEP handles hardware bootstrap,
//! diagnostics, console communication, and system bus initialization.

use ivory_core::address::Address;

/// FEP communication area constants in physical memory.
pub struct FepCommArea;

impl FepCommArea {
    /// FEP code, data, and stacks (256K words): octal 000000000 .. 000777777
    pub const CODE_START: Address = Address(0o000000000);
    pub const CODE_END: Address = Address(0o000777777);

    /// Trap vectors: octal 001000000 .. 001007777
    pub const TRAP_VECTOR_START: Address = Address(0o001000000);
    pub const TRAP_VECTOR_END: Address = Address(0o001007777);

    /// FEP communication area: octal 001011000 .. 001011004
    pub const COMM_START: Address = Address(0o001011000);
    pub const COMM_END: Address = Address(0o001011004);
}

/// Simulated FEP controller for console and bootstrap control.
pub struct FepController {
    pub enabled: bool,
    pub console_buffer: String,
}

impl Default for FepController {
    fn default() -> Self {
        Self::new()
    }
}

impl FepController {
    pub fn new() -> Self {
        Self {
            enabled: true,
            console_buffer: String::new(),
        }
    }

    /// Log character sent to FEP console.
    pub fn put_char(&mut self, ch: char) {
        self.console_buffer.push(ch);
        print!("{ch}");
    }
}
