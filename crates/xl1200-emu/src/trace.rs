//! Execution tracer and logger for the Symbolics Ivory CPU.
//!
//! Generates structured cycle-by-cycle logs detailing instruction fetch,
//! disassembly mnemonics, operand decoding, and CPU register states.

use anyhow::{Context, Result};
use ivory_core::cpu::Pc;
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::Word;
use ivory_disasm::format_halfword_with_pc;
use std::fs::File;
use std::io::Write;
use std::path::{Path, PathBuf};

/// Execution tracer capturing cycle-by-cycle CPU execution states.
pub struct ExecutionTracer {
    /// Whether tracing is active
    pub enabled: bool,
    /// Destination log file (if writing to file instead of / in addition to stdout)
    log_file: Option<File>,
    /// Path to active log file
    log_path: Option<PathBuf>,
    /// Also echo trace lines to stdout
    pub echo_stdout: bool,
    /// Tracing cycle interval (default: 1)
    pub interval: usize,
}

impl Default for ExecutionTracer {
    fn default() -> Self {
        Self::new()
    }
}

impl ExecutionTracer {
    pub fn new() -> Self {
        Self {
            enabled: false,
            log_file: None,
            log_path: None,
            echo_stdout: true,
            interval: 1,
        }
    }

    /// Set an output file for trace logs.
    pub fn set_file<P: AsRef<Path>>(&mut self, path: P) -> Result<()> {
        let file = File::create(path.as_ref())
            .with_context(|| format!("Failed to create trace file at {}", path.as_ref().display()))?;
        self.log_path = Some(path.as_ref().to_path_buf());
        self.log_file = Some(file);
        Ok(())
    }

    /// Close active log file if open.
    pub fn close_file(&mut self) {
        self.log_file = None;
        self.log_path = None;
    }

    /// Return active log file path if configured.
    pub fn log_path(&self) -> Option<&Path> {
        self.log_path.as_deref()
    }

    /// Record a single CPU instruction execution step.
    #[allow(clippy::too_many_arguments)]
    pub fn trace_step(
        &mut self,
        cycle: u64,
        pc: Pc,
        word: Word,
        inst: HalfwordInstruction,
        sp: ivory_core::address::Address,
        fp: ivory_core::address::Address,
        lp: ivory_core::address::Address,
        tos: Word,
    ) {
        if !self.enabled {
            return;
        }

        if self.interval > 1 && !cycle.is_multiple_of(self.interval as u64) {
            return;
        }

        let (inst_str, mnemonic) = if word.tag_bits() < 0o60 {
            let desc = match word.tag() {
                ivory_core::types::DataType::CallCompiledEven | ivory_core::types::DataType::CallCompiledEvenPrefetch => format!("CallCompiledEven target={:#011o}", word.data()),
                ivory_core::types::DataType::CallCompiledOdd | ivory_core::types::DataType::CallCompiledOddPrefetch => format!("CallCompiledOdd target={:#011o}", word.data()),
                ivory_core::types::DataType::CallIndirect | ivory_core::types::DataType::IndirectPrefetch => format!("CallIndirect target={:#011o}", word.data()),
                ivory_core::types::DataType::CallGeneric | ivory_core::types::DataType::GenericPrefetch => format!("CallGeneric target={:#011o}", word.data()),
                _ => format!("PushConstant {}", word),
            };
            ("FULLWORD".to_string(), desc)
        } else {
            (format!("{:#06o}", inst.raw), format_halfword_with_pc(inst, Some(pc)))
        };

        let log_entry = format!(
            "[CYCLE {cycle:08}] PC={pc} [Word: {word}, Inst: {inst_str}]\n  OP:    {mnemonic}\n  STATE: SP={sp} FP={fp} LP={lp} TOS={tos}\n"
        );

        if self.echo_stdout {
            print!("{log_entry}");
        }

        if let Some(file) = &mut self.log_file {
            let _ = file.write_all(log_entry.as_bytes());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ivory_core::address::Address;
    use ivory_core::cpu::Phase;
    use ivory_core::types::{CdrCode, DataType};

    #[test]
    fn test_trace_logging() {
        let mut tracer = ExecutionTracer::new();
        tracer.enabled = true;
        tracer.echo_stdout = false;

        let tmp_path = std::env::temp_dir().join("test_ivory_trace.log");
        tracer.set_file(&tmp_path).expect("Trace file must create");

        let pc = Pc::new(Address::RESET_PC, Phase::Even);
        let word = Word::new(CdrCode::Next, DataType::PackedInstruction(0o60), 0x12345);
        let inst = HalfwordInstruction::from_raw(0o0000); // Car FP[0]
        let tos = Word::new(CdrCode::Next, DataType::Fixnum, 100);

        tracer.trace_step(1, pc, word, inst, Address(0), Address(0), Address(0), tos);
        tracer.close_file();

        let contents = std::fs::read_to_string(&tmp_path).expect("Must read trace file");
        assert!(contents.contains("[CYCLE 00000001]"));
        assert!(contents.contains("Car"));
        let _ = std::fs::remove_file(tmp_path);
    }
}
