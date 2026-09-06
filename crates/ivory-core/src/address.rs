//! Memory address representations and memory map constants for Symbolics Ivory / XL1200.

use serde::{Deserialize, Serialize};
use std::fmt;

/// A 32-bit Ivory memory address (word address).
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Default, Serialize, Deserialize)]
pub struct Address(pub u32);

impl Address {
    /// Boot ROM starts at octal 777400000.
    pub const BOOT_ROM_START: Address = Address(0o777400000);

    /// Boot ROM ends at octal 777577777 (inclusive).
    pub const BOOT_ROM_END: Address = Address(0o777577777);

    /// Size of Boot ROM in 40-bit words (65,536 words = 0o200000).
    pub const BOOT_ROM_WORDS: usize = 0o200000;

    /// CPU Program Counter reset / boot entry vector (octal 777400100).
    pub const RESET_PC: Address = Address(0o777400100);

    /// Zone 31 VMA base address (VMA = PMA): bits <31:27> = 31 (0o37).
    pub const ZONE31_VMA_BASE: u32 = 0xF800_0000;

    /// Standard 8 MegaWord main RAM capacity for authentic physical hardware (XL1200 / MacIvory Model 3).
    /// Contiguous from 0x0000_0000 to 0x007F_FFFF (octal 0o000000000..=0o0037777777).
    /// Sits strictly below the video framebuffer and motherboard I/O registers at 0x0088_0000.
    pub const RAM_8MW_WORDS: usize = 8 * 1024 * 1024;
    /// Highest address in standard 8 MegaWord main RAM.
    pub const RAM_8MW_MAX_ADDR: u32 = 0x007F_FFFF;
    /// Number of 256-word pages in 8 MegaWords of main RAM (32,768 pages).
    pub const RAM_8MW_PAGES: usize = 32_768;
    /// Number of 64 KW quanta in 8 MegaWords of main RAM (128 quanta).
    pub const RAM_8MW_QUANTA: usize = 128;

    #[inline]
    pub const fn from_u32(addr: u32) -> Self {
        Self(addr)
    }

    #[inline]
    pub const fn as_u32(self) -> u32 {
        self.0
    }

    /// Check if this address falls within the boot ROM range.
    #[inline]
    pub fn is_boot_rom(self) -> bool {
        self.0 >= Self::BOOT_ROM_START.0 && self.0 <= Self::BOOT_ROM_END.0
    }

    /// Get offset relative to boot ROM start if within range.
    #[inline]
    pub fn boot_rom_offset(self) -> Option<usize> {
        if self.is_boot_rom() {
            Some((self.0 - Self::BOOT_ROM_START.0) as usize)
        } else {
            None
        }
    }
}

impl fmt::Debug for Address {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Address(0o{:010o} / {:#010x})", self.0, self.0)
    }
}

impl fmt::Display for Address {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "0o{:010o}", self.0)
    }
}

impl std::ops::Add<u32> for Address {
    type Output = Self;
    #[inline]
    fn add(self, rhs: u32) -> Self::Output {
        Address(self.0.wrapping_add(rhs))
    }
}

impl std::ops::Sub<Address> for Address {
    type Output = u32;
    #[inline]
    fn sub(self, rhs: Address) -> Self::Output {
        self.0.wrapping_sub(rhs.0)
    }
}

impl std::ops::Sub<u32> for Address {
    type Output = Self;
    #[inline]
    fn sub(self, rhs: u32) -> Self::Output {
        Address(self.0.wrapping_sub(rhs))
    }
}

