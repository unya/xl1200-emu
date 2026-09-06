//! State serialization and snapshot engine for Symbolics XL1200 emulator.
//!
//! Provides capture, JSON serialization, saving, and restoring of the entire
//! emulator state (CPU registers, internal hardware registers, RAM, and breakpoints).

use crate::bus::SystemBus;
use crate::cpu::IvoryCpu;
use crate::registers::InternalRegisters;
use anyhow::{Context, Result};
use ivory_core::address::Address;
use ivory_core::cpu::CpuState;
use ivory_core::types::Word;
use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::fs;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

/// Serializable snapshot representing the complete hardware state of the XL1200.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct EmulatorSnapshot {
    /// Format version identifier for compatibility
    pub format_version: u32,
    /// Seconds since Unix epoch when snapshot was captured
    pub unix_timestamp: u64,
    /// Total instruction cycles executed
    pub cycle_count: u64,
    /// CPU core execution registers
    pub cpu_state: CpuState,
    /// Full 80+ internal hardware registers
    pub registers: InternalRegisters,
    /// Sparse physical RAM contents
    pub ram: HashMap<u32, Word>,
    /// Set of active breakpoints (word addresses)
    pub breakpoints: Vec<u32>,
}

impl EmulatorSnapshot {
    pub const CURRENT_VERSION: u32 = 1;

    /// Capture the current emulator state into an `EmulatorSnapshot`.
    pub fn capture(cpu: &IvoryCpu, bus: &SystemBus, breakpoints: &[Address]) -> Self {
        let unix_timestamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_secs())
            .unwrap_or(0);

        Self {
            format_version: Self::CURRENT_VERSION,
            unix_timestamp,
            cycle_count: cpu.state.cycle_count,
            cpu_state: cpu.state.clone(),
            registers: cpu.registers.clone(),
            ram: bus.memory.to_sparse_map(),
            breakpoints: breakpoints.iter().map(|a| a.as_u32()).collect(),
        }
    }

    /// Serialize snapshot to a pretty-formatted JSON string.
    pub fn to_json(&self) -> Result<String> {
        serde_json::to_string_pretty(self).context("Failed to serialize emulator snapshot to JSON")
    }

    /// Deserialize snapshot from a JSON string.
    pub fn from_json(json_str: &str) -> Result<Self> {
        serde_json::from_str(json_str).context("Failed to deserialize emulator snapshot from JSON")
    }

    /// Save snapshot directly to a file path.
    pub fn save_to_file<P: AsRef<Path>>(&self, path: P) -> Result<()> {
        let json_str = self.to_json()?;
        fs::write(path.as_ref(), json_str)
            .with_context(|| format!("Failed to write snapshot to {}", path.as_ref().display()))?;
        Ok(())
    }

    /// Load snapshot directly from a file path.
    pub fn load_from_file<P: AsRef<Path>>(path: P) -> Result<Self> {
        let content = fs::read_to_string(path.as_ref())
            .with_context(|| format!("Failed to read snapshot from {}", path.as_ref().display()))?;
        Self::from_json(&content)
    }

    /// Restore the captured state into the provided CPU, SystemBus, and breakpoints list.
    pub fn restore(
        &self,
        cpu: &mut IvoryCpu,
        bus: &mut SystemBus,
        breakpoints: &mut Vec<Address>,
    ) {
        cpu.state = self.cpu_state.clone();
        cpu.registers = self.registers.clone();
        cpu.sync_state_from_registers();

        bus.memory.load_sparse_map(&self.ram);

        breakpoints.clear();
        for &bp in &self.breakpoints {
            breakpoints.push(Address(bp));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::registers::reg;
    use ivory_core::types::{CdrCode, DataType};
    use ivory_rom::RomImage;

    #[test]
    fn test_snapshot_capture_and_restore() {
        let mut cpu = IvoryCpu::new();
        cpu.reset();
        cpu.state.cycle_count = 42;
        let mut bus = SystemBus::new(RomImage::empty());

        // Set some RAM words and register values
        let sample_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
        bus.write_word(Address(0o000100000), sample_word);
        cpu.registers.write(reg::FP, Word::new(CdrCode::Next, DataType::Locative, 0x5555));

        let bps = vec![Address(0o777400100), Address(0o777425542)];

        // Capture snapshot
        let snapshot = EmulatorSnapshot::capture(&cpu, &bus, &bps);
        let json_str = snapshot.to_json().expect("JSON serialization must succeed");

        // Restore into fresh instances
        let restored_snapshot = EmulatorSnapshot::from_json(&json_str).expect("JSON deserialization must succeed");
        let mut new_cpu = IvoryCpu::new();
        let mut new_bus = SystemBus::new(RomImage::empty());
        let mut new_bps = Vec::new();

        restored_snapshot.restore(&mut new_cpu, &mut new_bus, &mut new_bps);

        // Verify restoration
        assert_eq!(new_cpu.state.cycle_count, 42);
        assert_eq!(new_cpu.state.pc, cpu.state.pc);
        assert_eq!(new_cpu.registers.read(reg::FP).unwrap().data(), 0x5555);
        assert_eq!(new_bus.read_word(Address(0o000100000)), sample_word);
        assert_eq!(new_bps, bps);
    }
}
