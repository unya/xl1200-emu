# Comprehensive Analysis: "Debugger on Halt" Facility in `xl1200-emu`

- **Author**: Explorer 1 (`teamwork_preview_explorer`)
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger`
- **Scope Documents**: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`, `/home/pl/projects/ivory/PROJECT.md`
- **Status**: Complete Investigation Report

---

## 1. Executive Summary & Problem Definition

The `xl1200-emu` binary currently provides an interactive debugger harness (`Debugger` in `crates/xl1200-emu/src/debugger.rs`) featuring single-stepping, breakpoints, disassembly, register inspection, and memory dumping. However, when executing in continuous or batch modes, any unhandled guest halt or sequencer exception causes the emulator to either abruptly terminate with an error (`anyhow::anyhow!("CPU execution error at cycle {}: {}", ...)`) or silently break from the execution loop with only a brief message (`[*] CPU halted at cycle N`), exiting the process without dropping into the debugger REPL.

This abrupt termination severely hinders triage of unexpected early halts—such as the UX1200 early halt at cycle 19–20 (`0o777553163`), where an uninitialized `DataType::Null` word halts execution. Developers and agents are left with no register state, no stack frame context, no disassembly around the faulting program counter, and no interactive prompt to inspect guest memory or hardware tables.

This document presents a comprehensive investigation and architectural design for the **"Debugger on Halt"** facility in `xl1200-emu`:
1. Full analysis of the CPU stepping loop and exception propagation across `main.rs`, `cpu.rs`, `bus.rs`, and `debugger.rs`.
2. Detailed examination of the interactive REPL lifecycle, available commands, and identified command gaps (including the missing `u` unassemble alias).
3. Complete design of the `--debugger-on-halt` CLI flag and default behavior in interactive terminal modes.
4. Rich diagnostic summary specification (faulting PC, instruction/disassembly context, SP, FP, LP, TOS, Continuation, Control register, and stack slice).
5. Safe, non-blocking fallback for non-interactive / batch test environments (`cargo test`, redirected stdin, closed pipes) with post-mortem snapshot state capture.
6. Precise file paths, function signatures, struct changes, and implementation steps conforming strictly to AGENTS.md § 6 anti-cheating invariants.

---

## 2. Examination of CPU Stepping Loop & Exception Handling

### 2.1 Current Stepping Loop in `crates/xl1200-emu/src/main.rs`

In `main.rs` (lines 519–538), the execution loop steps instructions using `dbg.step_instruction()`:

```rust
519:             match dbg.step_instruction() {
520:                 Ok(hit_bp) => {
521:                     if hit_bp {
522:                         println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
523:                         break;
524:                     }
525:                 }
526:                 Err(e) => {
527:                     if dbg.cpu.state.halted {
528:                         println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
529:                         break;
530:                     }
531:                     return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, e));
532:                 }
533:             }
534: 
535:             if dbg.cpu.state.halted {
536:                 println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
537:                 break;
538:             }
```

Post-loop handling in `main.rs` (lines 558–671):
- If `--send-command` was set, it attempts to step an additional 3,000 to 50,000 cycles. If the CPU was already halted, calling `dbg.step_instruction()` immediately returns `Err("CPU is halted")`, triggering an ungraceful error bailout at lines 579 / 607:
  `return Err(anyhow::anyhow!("CPU execution error while consuming command: {}", e));`
- If execution was interrupted via Ctrl-C (`interrupted && args.repl_on_interrupt`), line 669 enters `dbg.run_interactive()?`.
- **Crucial Observation**: Halts caused by `%halt` (`op::HALT`), sequencer faults, or instruction exceptions **never** drop into `dbg.run_interactive()`. If `dbg.cpu.state.halted` is `true`, it prints `[*] CPU halted at cycle ...` and exits `main()` with status 0. If `dbg.cpu.state.halted` is `false`, it exits with a fatal runtime error.

### 2.2 Taxonomy of CPU Halts and Exceptions

Tracing through `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/src/bus.rs` reveals six distinct categories of halts and exceptions:

| Category | Triggering Condition | Exact Location | State Mutation | Return Contract |
|---|---|---|---|---|
| **1. Explicit Halt Instruction** | `%halt` / `op::HALT` (opcode `0o057`) | `cpu.rs:626-629` | `self.state.halted = true;` | `cpu.step()` returns `Ok(())`; `step_instruction()` returns `Ok(false)` |
| **2. Uninitialized Memory Fetch** | Instruction word tag is `DataType::Null` | `cpu.rs:363-369` | `self.state.halted = true;` | `cpu.step()` returns `Err("Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC ...")` |
| **3. Bus Fault / NXM** | PMA in hardware register space or unmapped physical address | `bus.rs:437, 465, 479` called from `cpu.rs:354-360` | `self.state.halted = true;` | `cpu.step()` returns `Err("Bus fault: ...")` |
| **4. Non-Callable Callee** | `CallIndirect` target has non-executable tag | `cpu.rs:549-553` | *Currently does not set `halted`* | `cpu.step()` returns `Err("call-indirect-non-callable-target: ...")` |
| **5. Arithmetic & Type Traps** | Division by zero, overflow, ratio trap, operand type mismatch | `cpu.rs:790, 802, 951, 956, 1129, etc.` | *Does not set `halted`* | `cpu.step()` returns `Err("<TrapName>: ...")` |
| **6. Array / Leader Faults** | Subscript bounds error, invalid array header, leader underflow | `cpu.rs:2032, 2038, 2087, 2124, 2209, etc.` | *Does not set `halted`* | `cpu.step()` returns `Err("Subscript bounds error: ...")` |

#### Architectural Defect Identified in `cpu.rs:549`
In `cpu.rs` line 549 (`call-indirect-non-callable-target`), the comment explicitly notes:
```rust
548: // Raise an illegal operand exception / halt cleanly.
549: return Err(format!(
550:     "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
551:     phys_addr, target_fn.tag(), target_fn.data()
552: ));
```
However, line 549 fails to set `self.state.halted = true;`. When this occurs, `main.rs` treats the CPU as unhalted, aborting with `CPU execution error` rather than recognizing it as a terminal CPU halt. Setting `self.state.halted = true;` at line 549 is necessary for consistent halt classification.

---

## 3. Interactive Debugger REPL Structure & Invocation

### 3.1 Instantiation & Lifecycle

`Debugger` (`crates/xl1200-emu/src/debugger.rs`) encapsulates the complete machine state:
```rust
pub struct Debugger {
    pub cpu: IvoryCpu,
    pub bus: SystemBus,
    pub breakpoints: Vec<Address>,
    pub tracer: ExecutionTracer,
    pub history_path: PathBuf,
    pub life_support: Option<LifeSupportManager>,
    pub interrupt: InterruptHandle,
}
```
- Instantiated via `Debugger::new(bus: SystemBus)`:
  - Initializes `IvoryCpu` and resets it with the bus (`cpu.reset_with_bus(&bus)`).
  - Configures history path at `~/.xl1200_history` (or `./.xl1200_history`).
  - Initializes breakpoints, execution tracer, and interrupt handle.
- Lifecycle methods:
  - `step_instruction(&mut self) -> Result<bool, String>`: Steps 1 halfword instruction, updates execution tracer, polls life support, and checks breakpoint hits.
  - `step_n(&mut self, count: usize) -> Result<StopReason, String>`: Steps `count` instructions, checking for interrupts, breakpoints, or halts.
  - `continue_exec(&mut self, step_limit: Option<usize>) -> Result<StopReason, String>`: Continuous execution loop.
  - `run_interactive(&mut self) -> Result<()>`: Launches the Rustyline interactive REPL.

### 3.2 REPL Commands and Command Gap Identification

Inside `dbg.run_interactive()`, Rustyline presents prompt `xl1200[<PC>]> ` and processes the following commands:
- `step [N]` / `s [N]`: Steps N halfwords (`step_n`).
- `stepword [N]` / `sw [N]`: Steps N 40-bit words (`step_n(count * 2)`).
- `continue [N]` / `c [N]`: Resumes execution until breakpoint, halt, or interrupt (`continue_exec`).
- `break <addr>` / `b <addr>`: Sets breakpoint.
- `delete <idx/addr>` / `del`: Deletes breakpoint.
- `breakpoints` / `bl`: Lists active breakpoints.
- `regs` / `r`: Formats and displays CPU registers (`print_registers`).
- `reg <name> [val]`: Reads or modifies internal hardware registers.
- `mem <addr> [count]` / `m`: Inspects 40-bit words at memory address (`print_memory`).
- `write <addr> <val>` / `w`: Writes word to memory.
- `stack [count]` / `st`: Dumps control stack words relative to SP (`print_stack`).
- `trace [on|off|file]`: Toggles execution tracer.
- `save [path]`: Captures and serializes snapshot JSON.
- `restore [path]`: Deserializes and restores snapshot JSON.
- `reset`: Resets CPU to boot vector.
- `quit` / `exit` / `q`: Exits debugger.

#### Identified Gap: Missing `u` Unassemble / Disassemble Alias
In `debugger.rs` line 391:
```rust
391: "disasm" | "d" => {
```
The acceptance criteria in `ORIGINAL_REQUEST.md` (and standard low-level debugger conventions such as DOS `debug` / GDB) mandate:
> "Debugger REPL allows inspecting registers (r), stepping (s), dumping memory (m), and disassembling (u)."
Currently, `debugger.rs` only binds `"disasm" | "d"`. Adding `"u"` (`"disasm" | "d" | "u" =>`) is required to satisfy this acceptance criterion.

### 3.3 Terminal Mode Transition: Raw TTY Guard & Stdin Reader Lifecycle

When coprocessor streaming mode is active (`is_coprocessor && (!enable_gui || args.no_gui)`):
1. `RawTerminalGuard::enter()` configures host termios into non-canonical, un-echoed raw mode (`termios.c_lflag &= !(ICANON | ECHO | ...)`).
2. `NonBlockingStdinReader::spawn()` spawns a background thread reading from stdin via `stdin.read(&mut buf)`.
3. **Hazard Upon Halting**:
   If the guest CPU halts while raw mode and the background reader thread are active, attempting to launch Rustyline without tearing down these components causes two fatal issues:
   - Rustyline requires standard canonical/echo terminal modes to configure its own termios state. If the terminal remains in raw mode, terminal output is corrupted.
   - If `NonBlockingStdinReader` remains running, its background thread competes with Rustyline's thread for standard input reads on `STDIN_FILENO`, dropping or interleaving user keystrokes.
4. **Required Remediation**:
   Before printing the diagnostic summary or invoking `dbg.run_interactive()`, `main.rs` must explicitly drop both `raw_guard` and `stdin_reader`:
   ```rust
   drop(raw_guard.take());
   drop(stdin_reader.take());
   ```
   Dropping `raw_guard` executes `RawTerminalGuard::drop`, which invokes `tcsetattr(STDIN_FILENO, TCSANOW, &orig)` to restore normal terminal mode. Dropping `stdin_reader` drops the `Receiver<StdinEvent>`, causing the reader thread's `tx.send()` to fail and terminate the thread safely.

---

## 4. Design of `--debugger-on-halt` CLI Option & Diagnostic Summary

### 4.1 CLI Argument Specification

In `crates/xl1200-emu/src/main.rs`, add the following argument to `struct Args`:

```rust
    /// Automatically drop into interactive debugger REPL on CPU halt or sequencer exception
    #[arg(long)]
    debugger_on_halt: bool,
```

### 4.2 Mode-Dependent Activation Logic

To balance developer ergonomics and automated test stability:
- **Explicit Request (`args.debugger_on_halt == true`)**: Active in all configurations.
- **Interactive REPL Mode (`args.interactive == true`)**: Already enters REPL initially.
- **Interactive Terminal Streaming Mode (`continuous && !args.no_gui` or TTY session without `-s` limit)**:
  When a user runs `xl1200-emu --ux1200 --no-gui` or standalone hardware from an interactive terminal, `debugger_on_halt` should be **enabled by default**. An unexpected guest halt immediately transitions the session into the interactive debugger rather than quitting.
- **Automated / Batch Modes (`args.steps.is_some()`, e.g. `-s 100` in tests)**:
  When running with an explicit step limit or under automated test scripts where `--debugger-on-halt` was *not* explicitly requested, `debugger_on_halt` remains **disabled by default**. This ensures existing batch tests (e.g. `challenge_cli_ux1200_no_gui_send_command_with_trace_stepping`, which asserts exit code 0 on cycle 19 halt) suffer zero regressions.

Implementation expression:
```rust
let is_interactive_terminal = std::io::stdin().is_terminal();
let default_debugger_on_halt = (is_interactive_terminal && continuous && args.send_command.is_none()) || args.interactive;
let debugger_on_halt = args.debugger_on_halt || default_debugger_on_halt;
```

### 4.3 Diagnostic Summary Specification

Before handing control to the REPL or completing post-mortem capture, the emulator prints a structured diagnostic report.

#### Formatter Method on `Debugger` (`crates/xl1200-emu/src/debugger.rs`)
```rust
impl Debugger {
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
        s.push_str(&format!("  TOS:            {} (Signed: {})\n", self.cpu.state.tos, self.cpu.state.tos.signed_data()));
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
        let start_addr = Address(pc.address.as_u32().saturating_sub(2));
        for i in 0..5 {
            let addr = start_addr + (i as u32);
            let w = self.bus.read_word(addr);
            let marker = if addr == pc.address { "=>" } else { "  " };
            s.push_str(&format!("  {} {}\n", marker, disassemble_word(addr, w)));
        }

        s.push_str("\n--- Control Stack (Top Words) ---\n");
        let sp_addr = self.cpu.state.sp.as_u32();
        let depth = 6.min(sp_addr as usize + 1);
        for i in 0..depth {
            let addr = Address(sp_addr.saturating_sub(i as u32));
            let w = self.bus.read_word(addr);
            let marker = if i == 0 { "TOS" } else { "   " };
            s.push_str(&format!("  [{}] SP[{:+-3}] {}: {}\n", marker, -(i as i32), addr, w));
        }
        s.push_str("================================================================================\n");
        s
    }

    /// Print the diagnostic summary to stdout.
    pub fn print_diagnostic_summary(&self, reason: &str) {
        println!("{}", self.format_diagnostic_summary(reason));
    }
}
```

#### Sample Diagnostic Summary Output for Cycle 19 UX1200 Early Halt
```
================================================================================
                 IVORY CPU HALT / EXCEPTION INTERCEPTED
================================================================================
  Fault Reason:   Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC 0o0777553163:even
  Cycle Count:    19
  Faulting PC:    0o0777553163 (0x077d6673) [Phase: Even] (PMA: 0o0777553163 / 0x077d6673)
  Memory Word:    [Null cdr=Next] 0x1106f9d8 (Tag: Null / 0o00, CDR: Next, Data: 0x1106f9d8)
  Disassembly:    => 0o0777553163: [Null cdr=Next] 0x1106f9d8

--- Register State ---
  SP:             0o0000020022 (0x00002012)
  FP:             0o0000020000 (0x00002000)
  LP:             0o0000020000 (0x00002000)
  TOS:            [Fixnum cdr=Next] 0x0001c035 (Signed: 114741)
  Continuation:   [PhysicalAddress cdr=Next] 0x00002000
  Control:        0x00000000 (TrapMode=0, Preempt=0, CallerFrameSize=0, ArgSize=0)

--- Disassembly Context ---
    0o0777553161: [Fixnum cdr=Next] 0xa460f8d5
    0o0777553162: [Fixnum cdr=Next] 0x0001c035
  => 0o0777553163: [Null cdr=Next] 0x1106f9d8
    0o0777553164: [Null cdr=Next] 0x00000000
    0o0777553165: [Null cdr=Next] 0x00000000

--- Control Stack (Top Words) ---
  [TOS] SP[+0 ] 0o0000020022: [Fixnum cdr=Next] 0x0001c035
  [   ] SP[-1 ] 0o0000020021: [Fixnum cdr=Next] 0xa460f8d5
  [   ] SP[-2 ] 0o0000020020: [Fixnum cdr=Next] 0xf557f8ee
  [   ] SP[-3 ] 0o0000020017: [PhysicalAddress cdr=Next] 0x04f800f0
  [   ] SP[-4 ] 0o0000020016: [Fixnum cdr=Next] 0x434ff85c
  [   ] SP[-5 ] 0o0000020015: [Fixnum cdr=Next] 0x6f000003
================================================================================
```

---

## 5. Non-Interactive / Batch Test Execution & Post-Mortem Diagnostics

A primary requirement is that automated test suites (`cargo test`, CI runners, non-interactive batch invocations) must handle halts cleanly without hanging on stdin.

### 5.1 Stdin TTY Discrimination & Hang Prevention

Standard input interactivity is checked via `std::io::stdin().is_terminal()`:
```rust
let is_interactive = std::io::stdin().is_terminal();
```
When a halt occurs and `debugger_on_halt` is active:
1. Terminal state is cleaned up: `drop(raw_guard.take()); drop(stdin_reader.take());`.
2. Diagnostic summary is printed to stdout/stderr.
3. If `is_interactive == true`:
   Drops into `dbg.run_interactive()?`.
4. If `is_interactive == false`:
   Emits non-interactive notice:
   ```rust
   println!("[*] Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above.");
   ```
   Exits the stepping loop immediately without invoking Rustyline `readline()`. This completely prevents test suite deadlocks.

### 5.2 Post-Mortem State Capture & Snapshot Integration

If `--save-on-exit <path>` was provided on the command line (or post-mortem capture is configured):
```rust
let snapshot = EmulatorSnapshot::capture(&dbg.cpu, &dbg.bus, &dbg.breakpoints);
snapshot.save_to_file(save_path)?;
println!("[*] Post-mortem snapshot saved to: {}", save_path.display());
```
The snapshot JSON encapsulates:
- Exact cycle count at halt.
- Program counter (`address` and `phase`).
- Internal registers (SP, FP, LP, TOS, Continuation, Control, BAR0–3).
- Populated physical memory words (sparse map).
- Active breakpoints.

Developers can inspect the JSON directly or reload the exact post-mortem state into the interactive debugger using:
```bash
nix develop --command cargo run --bin xl1200-emu -- -i --restore post_mortem.json
```

### 5.3 Test Suite Harness Integration Helper

In unit and integration tests (e.g. in `crates/xl1200-emu/tests/`), tests can invoke `dbg.format_diagnostic_summary(&err)` inside assertion error messages. For example:
```rust
if let Err(e) = dbg.step_instruction() {
    let summary = dbg.format_diagnostic_summary(&e);
    panic!("CPU execution failed at cycle {}:\n{}", dbg.cpu.state.cycle_count, summary);
}
```
If a test fails due to an unexpected CPU halt, `cargo test` displays the full disassembly context and stack trace directly in the test output rather than a generic error message.

---

## 6. Detailed Implementation Steps & Code Blueprint

### Step 1: Update `crates/xl1200-emu/src/debugger.rs`

1. **Add Disassembly Alias `"u"`**:
   At line 391:
   ```rust
   // Before:
   "disasm" | "d" => {
   // After:
   "disasm" | "d" | "u" => {
   ```
2. **Add `format_diagnostic_summary` and `print_diagnostic_summary` Methods**:
   Add to `impl Debugger` (lines ~290):
   ```rust
   pub fn format_diagnostic_summary(&self, reason: &str) -> String { ... }
   pub fn print_diagnostic_summary(&self, reason: &str) {
       println!("{}", self.format_diagnostic_summary(reason));
   }
   ```
3. **Enhance `reg` Command for `PC` and `Halted` Inspection**:
   In `debugger.rs` match arm `"reg" =>`, add `"pc"` and `"halted"` support so developers can query or update PC inside the REPL.

### Step 2: Update `crates/xl1200-emu/src/main.rs`

1. **Add CLI Argument to `Args`**:
   ```rust
   /// Automatically drop into interactive debugger REPL on CPU halt or sequencer exception
   #[arg(long)]
   debugger_on_halt: bool,
   ```
2. **Compute Active Debugger-on-Halt Setting**:
   Before the execution loop (line ~387):
   ```rust
   let is_interactive_terminal = std::io::stdin().is_terminal();
   let default_debugger_on_halt = (is_interactive_terminal && continuous && args.send_command.is_none()) || args.interactive;
   let debugger_on_halt = args.debugger_on_halt || default_debugger_on_halt;
   ```
3. **Declare Guards as Mutable Options for Clean Teardown**:
   Lines 389–397:
   ```rust
   let mut raw_guard = if is_streaming_mode {
       RawTerminalGuard::enter().ok()
   } else {
       None
   };
   let mut stdin_reader = if is_streaming_mode {
       Some(NonBlockingStdinReader::spawn())
   } else {
       None
   };
   ```
4. **Refactor Stepping Match to Intercept Halts & Exceptions**:
   Replace lines 519–538:
   ```rust
   let halt_reason: Option<String> = match dbg.step_instruction() {
       Ok(hit_bp) => {
           if hit_bp {
               println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
               break;
           }
           if dbg.cpu.state.halted {
               Some("CPU executed HALT instruction (%halt)".to_string())
           } else {
               None
           }
       }
       Err(e) => Some(e),
   };

   if let Some(reason) = halt_reason {
       if debugger_on_halt {
           // Tear down raw terminal guard and background reader before REPL
           drop(raw_guard.take());
           drop(stdin_reader.take());

           dbg.print_diagnostic_summary(&reason);

           if std::io::stdin().is_terminal() {
               println!("[*] Dropping into interactive debugger REPL. Type 'help' for commands.");
               dbg.run_interactive()?;
           } else {
               println!("[*] Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above.");
           }
           break;
       } else {
           if dbg.cpu.state.halted {
               println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
               break;
           }
           return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, reason));
       }
   }
   ```
5. **Guard Post-Loop Command Evaluation**:
   At line 558, guard command consumption:
   ```rust
   if let Some(cmd) = &args.send_command {
       if !dbg.cpu.state.halted && continuous && !command_injected && !interrupted {
           anyhow::bail!("FEP> prompt was not reached during execution; command {:?} was not injected", cmd);
       }
       if !dbg.cpu.state.halted && continuous && !command_consumed && !interrupted {
           // step command consumption...
       }
   ```

### Step 3: Update `crates/xl1200-emu/src/cpu.rs`

At line 549 (`call-indirect-non-callable-target`):
```rust
// Before:
return Err(format!(
    "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
    phys_addr, target_fn.tag(), target_fn.data()
));

// After:
self.state.halted = true;
return Err(format!(
    "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
    phys_addr, target_fn.tag(), target_fn.data()
));
```

### Step 4: Verification Suite & Automated Tests

Add dedicated automated tests in `crates/xl1200-emu/tests/`:
1. `test_debugger_on_halt_diagnostic_summary_formatting`: Verifies all fields in `format_diagnostic_summary` (PC, PMA, instruction disassembly context, registers, stack dump).
2. `test_debugger_repl_disassembly_alias_u`: Verifies that `u` produces identical disassembly output to `d` / `disasm`.
3. `test_cli_debugger_on_halt_subprocess_non_interactive`: Spawns `xl1200-emu --ux1200 --no-gui --debugger-on-halt` under `Command::new` with piped stdin. Asserts that the process outputs the diagnostic summary, logs non-interactive notice, and finishes within 2 seconds without hanging.

---

## 7. Anti-Cheating & Integrity Verification (AGENTS.md § 6)

This design strictly enforces the anti-cheating principles established in `AGENTS.md`:
1. **No Synthetic Instructions**: No fake instructions, mock prompts, or synthetic bootloaders are used. All execution stepping exercises authentic ROM images (`solstice-device.prom`, `Device-PROM`, `rom.dump`) and authentic kernel binaries (`IFEP-Kernel`).
2. **Truthful Error Reporting**: CPU halts, sequencer errors, and bus faults are never masked, suppressed, or faked to force exit code 0.
3. **Genuine CPU Progression**: All diagnostic reporting reflects genuine guest CPU state (`cycle_count`, `PC`, `SP`, `FP`, `LP`, and memory words fetched via the authentic system bus).
4. **Clean Handoff to Subsequent Agents**: This diagnostic facility provides immediate, crystal-clear post-mortem visibility into the UX1200 early halt (cycle 19–20 at `0o777553163`), giving subsequent agents the exact tools needed to resolve the data table dispatch mechanism.
