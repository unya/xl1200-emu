//! Interactive Debugger Harness for Symbolics XL1200 Emulator.
//!
//! Provides a terminal REPL with single-stepping, breakpoints, disassembly,
//! memory/register inspection, execution tracing, and persistent state save/restore.

use crate::bus::SystemBus;
use crate::cpu::IvoryCpu;
use crate::registers::reg;
use crate::snapshot::EmulatorSnapshot;
use crate::trace::ExecutionTracer;
use anyhow::{Context, Result};
use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_disasm::disassemble_word;
use rustyline::error::ReadlineError;
use rustyline::DefaultEditor;
use crate::interrupt::InterruptHandle;
use crate::life_support::LifeSupportManager;
use std::path::{Path, PathBuf};

/// Reason why execution paused or stopped during `continue_exec` or `step_n`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StopReason {
    /// Target reached a registered breakpoint address.
    Breakpoint(Address),
    /// CPU executed a HALT instruction.
    Halted,
    /// Execution was interrupted by user or OS signal (Ctrl-C).
    Interrupted,
    /// Explicit step budget reached.
    StepLimitReached,
}

/// Interactive debugger harness wrapping CPU, bus, tracer, and readline REPL.
pub struct Debugger {
    pub cpu: IvoryCpu,
    pub bus: SystemBus,
    pub breakpoints: Vec<Address>,
    pub tracer: ExecutionTracer,
    pub history_path: PathBuf,
    pub life_support: Option<LifeSupportManager>,
    pub interrupt: InterruptHandle,
}

impl Debugger {
    /// Create a new debugger instance with the given bus and default history file.
    pub fn new(bus: SystemBus) -> Self {
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        let history_path = std::env::var("HOME")
            .ok()
            .map(|h| PathBuf::from(h).join(".xl1200_history"))
            .unwrap_or_else(|| PathBuf::from(".xl1200_history"));

        Self {
            cpu,
            bus,
            breakpoints: Vec::new(),
            tracer: ExecutionTracer::new(),
            history_path,
            life_support: None,
            interrupt: InterruptHandle::new(),
        }
    }

    /// Check whether an interrupt has been requested (locally or via OS signal).
    #[inline]
    pub fn is_interrupted(&self) -> bool {
        self.interrupt.is_interrupted()
    }

    /// Clear pending interrupt flags.
    #[inline]
    pub fn clear_interrupt(&mut self) {
        self.interrupt.clear();
    }

    /// Obtain a clone of the interrupt handle for external control.
    pub fn interrupt_handle(&self) -> InterruptHandle {
        self.interrupt.clone()
    }

    /// Set a custom path for the command history file.
    pub fn set_history_path<P: AsRef<Path>>(&mut self, path: P) {
        self.history_path = path.as_ref().to_path_buf();
    }

    /// Set breakpoints list.
    pub fn set_breakpoints(&mut self, bps: Vec<Address>) {
        self.breakpoints = bps;
    }

    /// Add a single breakpoint.
    pub fn add_breakpoint(&mut self, addr: Address) {
        if !self.breakpoints.contains(&addr) {
            self.breakpoints.push(addr);
        }
    }

    /// Remove a single breakpoint.
    pub fn remove_breakpoint(&mut self, addr: Address) -> bool {
        let before_len = self.breakpoints.len();
        self.breakpoints.retain(|&b| b != addr);
        self.breakpoints.len() < before_len
    }

    /// Resolve an address string in hex (0x...) or octal (0o... or plain octal).
    pub fn parse_address(s: &str) -> Result<Address> {
        let clean = s.trim();
        let val = if clean.starts_with("0x") || clean.starts_with("0X") {
            u32::from_str_radix(&clean[2..], 16)
                .with_context(|| format!("Invalid hex address: {}", clean))?
        } else if clean.starts_with("0o") || clean.starts_with("0O") {
            u32::from_str_radix(&clean[2..], 8)
                .with_context(|| format!("Invalid octal address: {}", clean))?
        } else {
            // Default to octal per Ivory conventions, fallback to hex if invalid octal
            u32::from_str_radix(clean, 8)
                .or_else(|_| u32::from_str_radix(clean, 16))
                .with_context(|| format!("Invalid address (tried octal and hex): {}", clean))?
        };
        Ok(Address(val))
    }

    /// Single-step one halfword instruction.
    pub fn step_instruction(&mut self) -> Result<bool, String> {
        let pc_before = self.cpu.state.pc;
        let word = self.bus.read_word(pc_before.address);

        let (inst, _) = if word.tag_bits() < 0o60 {
            (HalfwordInstruction::from_raw(0), Phase::Even)
        } else {
            match pc_before.phase {
                Phase::Even => (word.even_instruction(), if word.cdr() == CdrCode::Jump { Phase::Even } else { Phase::Odd }),
                Phase::Odd => (word.odd_instruction(), Phase::Even),
            }
        };

        // Trace execution if enabled
        if self.tracer.enabled {
            self.tracer.trace_step(
                self.cpu.state.cycle_count + 1,
                pc_before,
                word,
                inst,
                self.cpu.state.sp,
                self.cpu.state.fp,
                self.cpu.state.lp,
                self.cpu.state.tos,
            );
        }

        self.cpu.step(&mut self.bus)?;

        // Poll embedded life-support channels if enabled
        if let Some(ls) = &mut self.life_support {
            ls.poll(&mut self.bus);
        }

        // Check if new PC matches a breakpoint
        let hit_bp = self.breakpoints.contains(&self.cpu.state.pc.address);
        Ok(hit_bp)
    }

    /// Step N halfword instructions or until a breakpoint is hit, CPU halts, or interrupted.
    pub fn step_n(&mut self, count: usize) -> Result<StopReason, String> {
        self.clear_interrupt();
        for i in 1..=count {
            if self.is_interrupted() {
                self.clear_interrupt();
                println!("\n[*] Stepping interrupted by user at cycle {}, PC={}", self.cpu.state.cycle_count, self.cpu.state.pc);
                return Ok(StopReason::Interrupted);
            }

            let pc_before = self.cpu.state.pc;
            let word = self.bus.read_word(pc_before.address);
            let hit = self.step_instruction()?;

            if !self.tracer.enabled {
                println!("  [{:03}] {} [{}] -> PC={}", i, pc_before, word, self.cpu.state.pc);
            }

            if hit {
                println!("[*] Breakpoint hit at address {}", self.cpu.state.pc.address);
                return Ok(StopReason::Breakpoint(self.cpu.state.pc.address));
            }
            if self.cpu.state.halted {
                println!("[*] CPU halted at cycle {}", self.cpu.state.cycle_count);
                return Ok(StopReason::Halted);
            }
        }
        Ok(StopReason::StepLimitReached)
    }

    /// Continue execution until breakpoint, halt, interrupt, or optional step limit.
    pub fn continue_exec(&mut self, step_limit: Option<usize>) -> Result<StopReason, String> {
        let mut count: usize = 0;
        self.clear_interrupt();

        loop {
            if self.is_interrupted() {
                self.clear_interrupt();
                println!("\n[*] Execution interrupted by user at cycle {}, PC={}", self.cpu.state.cycle_count, self.cpu.state.pc);
                return Ok(StopReason::Interrupted);
            }

            if let Some(limit) = step_limit {
                if count >= limit {
                    println!("[*] Step limit reached ({limit} cycles) at cycle {}, PC={}", self.cpu.state.cycle_count, self.cpu.state.pc);
                    return Ok(StopReason::StepLimitReached);
                }
            }

            count += 1;
            let hit = self.step_instruction()?;
            if hit {
                println!("[*] Breakpoint hit at {}", self.cpu.state.pc);
                return Ok(StopReason::Breakpoint(self.cpu.state.pc.address));
            }
            if self.cpu.state.halted {
                println!("[*] CPU halted at cycle {}", self.cpu.state.cycle_count);
                return Ok(StopReason::Halted);
            }
        }
    }

    /// Disassemble words starting at given address.
    pub fn print_disassembly(&self, start: Address, count: usize) {
        println!("--- Disassembly starting at {} ---", start);
        for i in 0..count {
            let addr = start + (i as u32);
            let word = self.bus.read_word(addr);
            let is_current = addr == self.cpu.state.pc.address;
            let marker = if is_current { "=>" } else { "  " };
            println!("{} {}", marker, disassemble_word(addr, word));
        }
    }

    /// Print current CPU registers.
    pub fn print_registers(&self) {
        println!("=== CPU Execution State (Cycle {}) ===", self.cpu.state.cycle_count);
        println!("  PC:           {}", self.cpu.state.pc);
        println!("  SP:           {} (TOS: {})", self.cpu.state.sp, self.cpu.state.tos);
        println!("  FP:           {}", self.cpu.state.fp);
        println!("  LP:           {}", self.cpu.state.lp);
        println!("  Continuation: {}", self.cpu.registers.continuation);
        println!("  Control:      {:#010x} (TrapMode={}, Preempt={})",
            self.cpu.state.control,
            (self.cpu.state.control >> 8) & 1,
            (self.cpu.state.control >> 10) & 1,
        );
        println!("  BAR0:         {} (Hashed: {:#x})", self.cpu.registers.bar[0], self.cpu.registers.read(reg::BAR0_HASHED).unwrap().data());
        println!("  BAR1:         {} (Hashed: {:#x})", self.cpu.registers.bar[1], self.cpu.registers.read(reg::BAR1_HASHED).unwrap().data());
        println!("  ZoneOldspace: {:#010x}", self.cpu.registers.zone_oldspace.data());
        println!("  EphemOldspace:{:#010x}", self.cpu.registers.ephemeral_oldspace.data());
    }

    /// Print memory words starting at given address.
    pub fn print_memory(&self, start: Address, count: usize) {
        println!("--- Memory at {} ---", start);
        for i in 0..count {
            let addr = start + (i as u32);
            let word = self.bus.read_word(addr);
            println!("  {}: [{:?} cdr={:?}] {:#010x} (Fixnum: {}, ASCII: \"{}\")",
                addr,
                word.tag(),
                word.cdr(),
                word.data(),
                word.signed_data(),
                word.data().to_be_bytes().iter().map(|&b| if (32..=126).contains(&b) { b as char } else { '.' }).collect::<String>()
            );
        }
    }

    /// Print control stack entries.
    pub fn print_stack(&self, count: usize) {
        let sp_addr = self.cpu.state.sp.as_u32();
        let display_count = count.min(sp_addr as usize + 1);
        println!("--- Control Stack (Top {} words) ---", display_count);

        for i in 0..display_count {
            let addr = Address(sp_addr.saturating_sub(i as u32));
            let word = self.bus.read_word(addr);
            let rel_sp = -(i as i32);
            let marker = if i == 0 { "TOS" } else { "   " };
            println!("  [{marker}] SP[{rel_sp:+03}] {addr}: {word}");
        }
    }

    /// Print call stack backtrace.
    pub fn print_backtrace(&self, max_frames: usize) {
        println!("--- Call Stack Backtrace (max {} frames) ---", max_frames);
        let mut curr_fp = self.cpu.state.fp;
        let mut curr_control = self.cpu.state.control;
        let mut frame_idx = 0;
        while curr_fp.as_u32() > 0 && frame_idx < max_frames {
            let ret_cont = self.bus.read_word(curr_fp);
            let caller_frame_size = (curr_control >> 9) & 0xFF;
            let arg_size = curr_control & 0xFF;
            println!("  #{:02} FP={}: ret={} control={:#010x} (arg_size={}, caller_frame_size={})",
                frame_idx, curr_fp, ret_cont, curr_control, arg_size, caller_frame_size
            );
            if caller_frame_size == 0 || curr_fp.as_u32() < caller_frame_size {
                break;
            }
            let saved_control_word = self.bus.read_word(curr_fp + 1);
            curr_control = saved_control_word.data();
            curr_fp = curr_fp - caller_frame_size;
            frame_idx += 1;
        }
    }

    /// Format a comprehensive diagnostic summary on halt or sequencer exception.
    pub fn format_diagnostic_summary(&self, reason: &str) -> String {
        let mut s = String::new();
        s.push_str("================================================================================\n");
        s.push_str("                 IVORY CPU HALT / EXCEPTION INTERCEPTED\n");
        s.push_str("================================================================================\n");
        s.push_str(&format!("  Fault Reason:   {}\n", reason));
        s.push_str(&format!("  Cycle Count:    {}\n", self.cpu.state.cycle_count));

        let pc = self.cpu.state.pc;
        let pma = self.bus.normalize_pma(pc.address);
        s.push_str(&format!(
            "  Faulting PC:    {} (0x{:08x}) [Phase: {:?}] (PMA: 0o{:010o} / 0x{:08x})\n",
            pc.address, pc.address.as_u32(), pc.phase, pma, pma
        ));

        let fault_word = self.bus.read_word(pc.address);
        s.push_str(&format!(
            "  Memory Word:    {} (Tag: {:?} / 0o{:02o}, CDR: {:?}, Data: 0x{:08x})\n",
            fault_word, fault_word.tag(), fault_word.tag_bits(), fault_word.cdr(), fault_word.data()
        ));
        s.push_str(&format!(
            "  Disassembly:    => {}\n",
            disassemble_word(pc.address, fault_word)
        ));

        s.push_str("\n--- Register State ---\n");
        s.push_str(&format!("  SP:             {} (0x{:08x})\n", self.cpu.state.sp, self.cpu.state.sp.as_u32()));
        s.push_str(&format!("  FP:             {} (0x{:08x})\n", self.cpu.state.fp, self.cpu.state.fp.as_u32()));
        s.push_str(&format!("  LP:             {} (0x{:08x})\n", self.cpu.state.lp, self.cpu.state.lp.as_u32()));
        s.push_str(&format!(
            "  TOS:            {} (Tag: {:?}, Data: 0x{:08x}, Signed: {})\n",
            self.cpu.state.tos, self.cpu.state.tos.tag(), self.cpu.state.tos.data(), self.cpu.state.tos.signed_data()
        ));
        s.push_str(&format!("  Continuation:   {}\n", self.cpu.registers.continuation));
        let ctrl = self.cpu.state.control;
        s.push_str(&format!(
            "  Control:        0x{:08x} (TrapMode={}, Preempt={}, CallerFrameSize={}, ArgSize={})\n",
            ctrl,
            (ctrl >> 8) & 1,
            (ctrl >> 10) & 1,
            (ctrl >> 9) & 0xFF,
            ctrl & 0xFF
        ));

        s.push_str("\n--- Disassembly Context ---\n");
        let start_addr = Address(pc.address.as_u32().saturating_sub(3));
        for i in 0..7 {
            let addr = start_addr + (i as u32);
            let w = self.bus.read_word(addr);
            let marker = if addr == pc.address { "=>" } else { "  " };
            s.push_str(&format!("  {} {}\n", marker, disassemble_word(addr, w)));
        }

        s.push_str("\n--- Control Stack (Top Words) ---\n");
        let sp_addr = self.cpu.state.sp.as_u32();
        let depth = 8.min(sp_addr as usize + 1);
        for i in 0..depth {
            let addr = Address(sp_addr.saturating_sub(i as u32));
            let w = self.bus.read_word(addr);
            let marker = if i == 0 { "TOS" } else { "   " };
            let rel_sp = -(i as i32);
            s.push_str(&format!("  [{}] SP[{:+03}] {}: {}\n", marker, rel_sp, addr, w));
        }
        s.push_str("================================================================================\n");
        s
    }

    /// Print the diagnostic summary to stdout.
    pub fn print_diagnostic_summary(&self, reason: &str) {
        println!("{}", self.format_diagnostic_summary(reason));
    }

    /// Run the interactive debugger REPL.
    pub fn run_interactive(&mut self) -> Result<()> {
        let mut rl = DefaultEditor::new().context("Failed to initialize readline editor")?;

        if self.history_path.exists() {
            let _ = rl.load_history(&self.history_path);
        }

        println!("============================================================");
        println!(" Symbolics XL1200 Interactive Hardware Debugger");
        println!(" Type 'help' or '?' for available commands; 'quit' to exit.");
        println!("============================================================");
        println!("Initial PC: {}", self.cpu.state.pc);

        loop {
            let prompt = format!("xl1200[{}]> ", self.cpu.state.pc);
            let readline = rl.readline(&prompt);

            match readline {
                Ok(line) => {
                    let line_trimmed = line.trim();
                    if line_trimmed.is_empty() {
                        continue;
                    }
                    let _ = rl.add_history_entry(line_trimmed);

                    if !self.execute_script(line_trimmed)? {
                        break;
                    }
                }
                Err(ReadlineError::Interrupted) => {
                    println!("^C (Interrupted - type 'quit' to exit)");
                }
                Err(ReadlineError::Eof) => {
                    println!("^D (EOF)");
                    break;
                }
                Err(err) => {
                    println!("[!] Readline error: {err}");
                    break;
                }
            }
        }

        let _ = rl.save_history(&self.history_path);
        Ok(())
    }

    /// Execute a sequence of debugger commands separated by semicolons or newlines.
    pub fn execute_script(&mut self, script: &str) -> Result<bool> {
        for line in script.split([';', '\n']) {
            let line = line.trim();
            if !line.is_empty() {
                if !self.execute_command(line)? {
                    return Ok(false);
                }
            }
        }
        Ok(true)
    }

    /// Execute a single debugger command. Returns Ok(false) to request debugger exit.
    pub fn execute_command(&mut self, line: &str) -> Result<bool> {
        let line_trimmed = line.trim();
        if line_trimmed.is_empty() || line_trimmed.starts_with('#') {
            return Ok(true);
        }

        let parts: Vec<&str> = line_trimmed.split_whitespace().collect();
        let cmd = parts[0].to_lowercase();

        match cmd.as_str() {
            "step" | "s" => {
                let count = parts.get(1).and_then(|s| s.parse::<usize>().ok()).unwrap_or(1);
                if let Err(e) = self.step_n(count) {
                    println!("[!] Step error: {e}");
                }
            }

            "stepword" | "sw" => {
                let count = parts.get(1).and_then(|s| s.parse::<usize>().ok()).unwrap_or(1);
                let steps = count * 2;
                if let Err(e) = self.step_n(steps) {
                    println!("[!] Stepword error: {e}");
                }
            }

            "continue" | "c" => {
                let limit = parts.get(1).and_then(|s| s.parse::<usize>().ok());
                if let Err(e) = self.continue_exec(limit) {
                    println!("[!] Execution error: {e}");
                }
            }

            "break" | "b" => {
                if let Some(arg) = parts.get(1) {
                    match Self::parse_address(arg) {
                        Ok(addr) => {
                            if !self.breakpoints.contains(&addr) {
                                self.breakpoints.push(addr);
                                println!("[*] Breakpoint set at {}", addr);
                            } else {
                                println!("[!] Breakpoint already exists at {}", addr);
                            }
                        }
                        Err(e) => println!("[!] Error: {e}"),
                    }
                } else {
                    println!("Usage: break <address>");
                }
            }

            "delete" | "del" => {
                if let Some(arg) = parts.get(1) {
                    if let Ok(idx) = arg.parse::<usize>() {
                        if idx < self.breakpoints.len() {
                            let removed = self.breakpoints.remove(idx);
                            println!("[*] Removed breakpoint {idx} ({removed})");
                            return Ok(true);
                        }
                    }
                    if let Ok(addr) = Self::parse_address(arg) {
                        self.breakpoints.retain(|&bp| bp != addr);
                        println!("[*] Removed breakpoint at {addr}");
                    } else {
                        println!("[!] Invalid breakpoint index or address: {arg}");
                    }
                } else {
                    println!("Usage: delete <index or address>");
                }
            }

            "breakpoints" | "bl" => {
                println!("--- Active Breakpoints ({}) ---", self.breakpoints.len());
                for (i, bp) in self.breakpoints.iter().enumerate() {
                    println!("  [{i}] {bp}");
                }
            }

            "disasm" | "d" | "u" => {
                let addr = parts.get(1)
                    .and_then(|s| Self::parse_address(s).ok())
                    .unwrap_or(self.cpu.state.pc.address);
                let count = parts.get(2).and_then(|s| s.parse::<usize>().ok()).unwrap_or(8);
                self.print_disassembly(addr, count);
            }

            "regs" | "r" => {
                self.print_registers();
            }

            "reg" => {
                if let Some(reg_name) = parts.get(1) {
                    let regno = match reg_name.to_lowercase().as_str() {
                        "fp" => reg::FP,
                        "lp" => reg::LP,
                        "sp" => reg::SP,
                        "tos" => reg::TOS,
                        "continuation" => reg::CONTINUATION,
                        "control" => reg::CONTROL_REGISTER,
                        "bar0" => reg::BAR0,
                        "bar1" => reg::BAR1,
                        "bar2" => reg::BAR2,
                        "bar3" => reg::BAR3,
                        "pht_base" => reg::PHT_BASE,
                        "pht_mask" => reg::PHT_MASK,
                        other => Self::parse_address(other).map(|a| a.as_u32()).unwrap_or(0),
                    };

                    if let Some(val_str) = parts.get(2) {
                        let val = Self::parse_address(val_str).map(|a| a.as_u32()).unwrap_or(0);
                        let word = Word::new(CdrCode::Next, DataType::Fixnum, val);
                        if self.cpu.registers.write(regno, word) {
                            self.cpu.sync_state_from_registers();
                            println!("[*] Register {:#o} set to {word}", regno);
                        } else {
                            println!("[!] Register {:#o} is read-only or invalid", regno);
                        }
                    } else if let Some(word) = self.cpu.registers.read(regno) {
                        println!("  Register {reg_name} ({regno:#o}): {word}");
                    } else {
                        println!("[!] Unknown register '{reg_name}'");
                    }
                } else {
                    println!("Usage: reg <name/addr> [value]");
                }
            }

            "mem" | "m" => {
                if let Some(arg) = parts.get(1) {
                    match Self::parse_address(arg) {
                        Ok(addr) => {
                            let count = parts.get(2).and_then(|s| s.parse::<usize>().ok()).unwrap_or(8);
                            self.print_memory(addr, count);
                        }
                        Err(e) => println!("[!] Error: {e}"),
                    }
                } else {
                    println!("Usage: mem <address> [count]");
                }
            }

            "write" | "w" => {
                if parts.len() >= 3 {
                    if let (Ok(addr), Ok(val)) = (Self::parse_address(parts[1]), Self::parse_address(parts[2])) {
                        let word = Word::new(CdrCode::Next, DataType::Fixnum, val.as_u32());
                        self.bus.write_word(addr, word);
                        println!("[*] Wrote {word} to address {addr}");
                    } else {
                        println!("[!] Invalid address or value");
                    }
                } else {
                    println!("Usage: write <address> <value>");
                }
            }

            "stack" | "st" => {
                let count = parts.get(1).and_then(|s| s.parse::<usize>().ok()).unwrap_or(8);
                self.print_stack(count);
            }

            "backtrace" | "bt" => {
                let count = parts.get(1).and_then(|s| s.parse::<usize>().ok()).unwrap_or(20);
                self.print_backtrace(count);
            }

            "trace" => {
                if let Some(sub) = parts.get(1) {
                    match *sub {
                        "on" => {
                            self.tracer.enabled = true;
                            println!("[*] Instruction execution tracing enabled");
                        }
                        "off" => {
                            self.tracer.enabled = false;
                            println!("[*] Instruction execution tracing disabled");
                        }
                        "file" => {
                            if let Some(file_path) = parts.get(2) {
                                if let Err(e) = self.tracer.set_file(file_path) {
                                    println!("[!] Error opening trace file: {e}");
                                } else {
                                    self.tracer.enabled = true;
                                    println!("[*] Tracing enabled and logging to: {file_path}");
                                }
                            } else {
                                println!("Usage: trace file <path>");
                            }
                        }
                        "status" => {
                            println!("Tracer enabled: {}", self.tracer.enabled);
                            if let Some(p) = self.tracer.log_path() {
                                println!("Log file:       {}", p.display());
                            }
                        }
                        _ => println!("Usage: trace [on|off|status|file <path>]"),
                    }
                } else {
                    println!("Tracer is currently: {}", if self.tracer.enabled { "ENABLED" } else { "DISABLED" });
                }
            }

            "save" => {
                let path = parts.get(1).unwrap_or(&"xl1200_snapshot.json");
                let snapshot = EmulatorSnapshot::capture(&self.cpu, &self.bus, &self.breakpoints);
                if let Err(e) = snapshot.save_to_file(path) {
                    println!("[!] Error saving snapshot: {e}");
                } else {
                    println!("[*] Snapshot successfully saved to: {path} (cycle {})", snapshot.cycle_count);
                }
            }

            "restore" => {
                if let Some(path) = parts.get(1) {
                    match EmulatorSnapshot::load_from_file(path) {
                        Ok(snapshot) => {
                            snapshot.restore(&mut self.cpu, &mut self.bus, &mut self.breakpoints);
                            println!("[*] Snapshot restored from: {path} (resumed at cycle {}, PC={})",
                                self.cpu.state.cycle_count, self.cpu.state.pc);
                        }
                        Err(e) => println!("[!] Error loading snapshot: {e}"),
                    }
                } else {
                    println!("Usage: restore <path>");
                }
            }

            "reset" => {
                self.cpu.reset_with_bus(&self.bus);
                println!("[*] CPU reset to boot vector: {}", self.cpu.state.pc);
            }

            "until" => {
                if let Some(arg) = parts.get(1) {
                    match Self::parse_address(arg) {
                        Ok(target_addr) => {
                            let limit = parts.get(2).and_then(|s| s.parse::<usize>().ok()).unwrap_or(5_000_000);
                            let was_bp = self.breakpoints.contains(&target_addr);
                            if !was_bp {
                                self.breakpoints.push(target_addr);
                            }
                            let res = self.continue_exec(Some(limit));
                            if !was_bp {
                                self.breakpoints.retain(|&b| b != target_addr);
                            }
                            if let Err(e) = res {
                                println!("[!] Execution error: {e}");
                            }
                        }
                        Err(e) => println!("[!] Error: {e}"),
                    }
                } else {
                    println!("Usage: until <address> [cycle_limit]");
                }
            }

            "repeat" => {
                if parts.len() >= 3 {
                    if let Ok(count) = parts[1].parse::<usize>() {
                        let subcmd = parts[2..].join(" ");
                        for _ in 0..count {
                            if !self.execute_command(&subcmd)? {
                                return Ok(false);
                            }
                        }
                    } else {
                        println!("Usage: repeat <count> <command>");
                    }
                } else {
                    println!("Usage: repeat <count> <command>");
                }
            }

            "source" => {
                if let Some(path) = parts.get(1) {
                    match std::fs::read_to_string(path) {
                        Ok(content) => {
                            if !self.execute_script(&content)? {
                                return Ok(false);
                            }
                        }
                        Err(e) => println!("[!] Error reading script file '{path}': {e}"),
                    }
                } else {
                    println!("Usage: source <filename>");
                }
            }

            "screen" | "console" => {
                if let Some(ref ls) = self.life_support {
                    let term = &ls.cold_load.terminal;
                    println!("--- Cold Load Screen Buffer (Cursor: {}, {}) [RunLights: {:#010x}] ---",
                        term.cursor_x, term.cursor_y, term.run_lights);
                    for row in 0..crate::life_support::cold_load::COLD_LOAD_ROWS {
                        let line_chars: String = term.grid[row]
                            .iter()
                            .map(|c| if c.ch == '\0' { ' ' } else { c.ch })
                            .collect();
                        let trimmed = line_chars.trim_end();
                        if !trimmed.is_empty() {
                            println!("{:02}: |{}|", row, trimmed);
                        }
                    }
                    println!("---------------------------------------------------------------");
                } else {
                    println!("[!] Life support not attached");
                }
            }

            "comm" | "emb" => {
                if let Some(ref ls) = self.life_support {
                    use crate::life_support::comm_area::{slot, EMB_COMM_AREA_ADDRESS};
                    let base = Address(EMB_COMM_AREA_ADDRESS);
                    println!("=== EMB Communication Area (Base: {base}) ===");
                    println!("  Personality:     {:?}", ls.personality);
                    println!("  Identifier:      {:#010x}", self.bus.read_word(base + slot::IDENTIFIER).data());
                    println!("  Comm Version:    {}", self.bus.read_word(base + slot::VERSION).data());
                    println!("  System Type:     {:#o}", self.bus.read_word(base + slot::SYSTEM_TYPE).data());
                    println!("  FEP Status:      {:#x}", self.bus.read_word(base + slot::FEP_STATUS).data());
                    println!("  Guest Status:    {:#x}", self.bus.read_word(base + slot::GUEST_STATUS).data());
                    println!("  Reset Request:   {:#x}", self.bus.read_word(base + slot::RESET_REQUEST).data());
                    println!("  Run Lights:      {:#010x}", self.bus.read_word(base + slot::RUN_LIGHTS).data());
                } else {
                    println!("[!] Life support not attached");
                }
            }

            "echo" => {
                let msg = line_trimmed.strip_prefix("echo").unwrap_or("").trim();
                println!("{msg}");
            }

            "help" | "?" => {
                self.print_help();
            }

            "quit" | "exit" | "q" => {
                println!("[*] Exiting debugger. Goodbye.");
                return Ok(false);
            }

            other => {
                println!("[!] Unknown command: '{other}'. Type 'help' for command reference.");
            }
        }
        Ok(true)
    }

    fn print_help(&self) {
        println!("Available Commands:");
        println!("  step [N] / s [N]         Single-step N instruction halfwords");
        println!("  stepword [N] / sw [N]    Step N full 40-bit words (Even + Odd)");
        println!("  continue [N] / c [N]     Run continuously (or up to N cycles) until breakpoint, halt, or Ctrl-C");
        println!("  break <addr> / b <addr>  Set breakpoint (e.g. 0o777400100)");
        println!("  delete <idx/addr> / del  Remove a breakpoint");
        println!("  breakpoints / bl         List all active breakpoints");
        println!("  disasm [addr] [count] / d / u Disassemble memory/ROM");
        println!("  regs / r                 Display CPU registers and flags");
        println!("  reg <name> [value]       Read or modify internal hardware register");
        println!("  mem <addr> [count] / m   Inspect memory words");
        println!("  write <addr> <val> / w   Write word to memory");
        println!("  stack [count] / st       Inspect control stack");
        println!("  trace [on|off|file]      Toggle execution trace logging");
        println!("  save [path]              Save state snapshot to JSON file");
        println!("  restore <path>           Restore state snapshot from JSON file");
        println!("  until <addr> [limit] / u Run until PC reaches address");
        println!("  repeat <N> <command>     Repeat a command N times");
        println!("  source <file>            Execute debugger script from file");
        println!("  screen / console         Display Cold Load console text screen buffer");
        println!("  comm / emb               Inspect life-support communication area");
        println!("  history [count]          Display command history");
        println!("  help / ?                 Show this help reference");
        println!("  quit / exit / q          Exit debugger");
    }
}
