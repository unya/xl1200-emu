# Handoff Report: Reviewer 1 — Milestone 1 (Debugger on Halt Facility)

- **Agent**: Reviewer 1 (`teamwork_preview_reviewer` / `reviewer_v6_m1_1`)
- **Roles**: Reviewer, Adversarial Critic
- **Working Directory**: `/home/pl/projects/ivory/.agents/reviewer_v6_m1_1`
- **Target Recipient**: Orchestrator (`42270162-9396-4973-a9e7-dde6e0be069e`)
- **Handoff Type**: Hard Handoff
- **Final Verdict**: **APPROVE**

---

## 1. Observation

1. **Diagnostic Summary Formatter & Disassembly Alias `u` (`crates/xl1200-emu/src/debugger.rs`)**:
   - Lines 295–365 implement `format_diagnostic_summary(&self, reason: &str) -> String` and `print_diagnostic_summary(&self, reason: &str)`. The output formats:
     - Header banner `IVORY CPU HALT / EXCEPTION INTERCEPTED`
     - Fault reason and cycle count (`self.cpu.state.cycle_count`)
     - Faulting PC (`pc.address`, `pc.address.as_u32()`, `pc.phase`) and normalized PMA
     - Memory word at PC (`tag()`, `tag_bits()`, `cdr()`, `data()`)
     - Disassembled instruction at PC
     - CPU execution registers: SP, FP, LP, TOS (tag, data, signed payload), Continuation, and decoded Control register fields (`TrapMode`, `Preempt`, `CallerFrameSize`, `ArgSize`)
     - 7-line disassembly context window centered on the faulting PC with `=>` marker
     - Top 8 words of the control stack (`SP[+00]` down to `SP[-07]`)
   - Line 464 adds `"u"` alias alongside `"disasm" | "d"`:
     ```rust
     "disasm" | "d" | "u" => {
         let addr = parts.get(1)
             .and_then(|s| Self::parse_address(s).ok())
             .unwrap_or(self.cpu.state.pc.address);
         let count = parts.get(2)
             .and_then(|s| s.parse::<usize>().ok())
             .unwrap_or(16);
         self.print_disasm(addr, count);
     }
     ```
   - Line 662 updates the debugger help menu to document `u`:
     ```rust
     println!("  disasm [addr] [count] / d / u Disassemble memory/ROM");
     ```

2. **Unified CPU Halt Interception, Safe Terminal Teardown & TTY Detection (`crates/xl1200-emu/src/main.rs`)**:
   - Lines 84–86 define the CLI argument:
     ```rust
     /// Automatically drop into interactive debugger REPL on CPU halt or sequencer exception
     #[arg(short = 'H', long)]
     debugger_on_halt: bool,
     ```
   - Lines 393–405 declare `raw_guard` and `stdin_reader` as mutable `Option`s and define the activation condition:
     ```rust
     let is_interactive_terminal = std::io::stdin().is_terminal();
     let default_debugger_on_halt = is_interactive_terminal && continuous && args.send_command.is_none();
     let debugger_on_halt = args.debugger_on_halt || default_debugger_on_halt;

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
   - Lines 528–565 unify halt capturing and execute safe terminal teardown:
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
   - Lines 589 and 619 guard `--send-command` stepping loops against halted CPUs with `!dbg.cpu.state.halted`.

3. **CallIndirect Halt State Propagation (`crates/xl1200-emu/src/cpu.rs`)**:
   - Line 549 sets `self.state.halted = true;` prior to returning `Err(...)` on non-callable indirect call targets.

4. **Milestone 1 Test Suite (`crates/xl1200-emu/tests/debugger_on_halt_tests.rs`)**:
   - 9 integration tests covering diagnostic formatting, printing, `CallIndirect` halt flag, CLI help documentation, REPL `u` alias, non-interactive batch termination under 4 seconds, `-H` short flag equivalence, default batch behavior without `-H`, and guarded `--send-command` stepping.
   - Command: `nix develop --command cargo test --test debugger_on_halt_tests` -> Output: `9 passed; 0 failed; finished in 0.06s`.
   - Command: `./scripts/test_1gb.sh` -> Output: `All tests passed cleanly across all crates; 0 failures; memory ceiling compliant`.

5. **Direct CLI Invocations**:
   - Running `xl1200-emu --ux1200 --no-gui --debugger-on-halt -s 50` in an interactive PTY immediately intercepted the cycle 19 halt (`PC=0o0777553163:even`), printed the complete diagnostic summary, and entered the interactive REPL `xl1200[0o0777553163:even]>`.
   - Running the same command with piped stdin detected `!stdin().is_terminal()`, printed the diagnostic summary and non-interactive notice, and exited cleanly with return code 0.

---

## 2. Logic Chain

1. **Unified Interception (Observation 2)**:
   - When the Ivory CPU executes `%halt`, `step_instruction()` returns `Ok(false)` with `state.halted = true`.
   - When the Ivory CPU encounters an unmapped address, sequencer fault, or non-callable target, `step_instruction()` returns `Err(e)`.
   - By mapping both into `halt_reason: Option<String>`, every unexpected CPU halt is uniformly intercepted without bypassing error reporting.

2. **Clean Terminal Teardown (Observation 2)**:
   - In streaming mode, `RawTerminalGuard` modifies host termios to raw unbuffered non-echo mode, and `NonBlockingStdinReader` runs a background thread reading `libc::STDIN_FILENO`.
   - If Rustyline were launched without teardown, terminal echo would remain broken and two threads would contend for standard input bytes.
   - Calling `drop(raw_guard.take())` restores termios to canonical mode via `tcsetattr`, and `drop(stdin_reader.take())` drops the receiver channel, causing the reader thread to exit cleanly on its next send attempt.

3. **Non-Interactive Batch Safety (Observations 2 & 5)**:
   - In CI or automated test environments, `std::io::stdin().is_terminal()` returns `false`.
   - Checking `is_terminal()` before invoking `dbg.run_interactive()?` ensures that batch tests or piped pipelines capture the complete post-mortem report without blocking indefinitely on `readline()`.

4. **Integrity & Zero Facades (Observations 1–5)**:
   - The diagnostic formatter reads authentic CPU registers and memory bus contents.
   - No mock string injectors, fake banner emitters, or dummy facades were added.
   - Tests assert genuine subprocess outputs, execution timings, and CPU state flags.

---

## 3. Caveats

1. **UX1200 Early Halt at Cycle 19**:
   - Milestone 1 provides the diagnostic facility to intercept this halt. The underlying firmware address calculation (resolving why the CPU enters the data table at `0o0777553140` / cycle 19) is explicitly scoped to Milestone 2 per `PROJECT.md`.
2. **Unimplemented Macroinstructions**:
   - Macroinstructions without dedicated implementations continue to log a trace warning and return `Ok(())` to preserve compatibility with existing opcode unit tests.

---

## 4. Conclusion & Verdict

**Verdict**: **APPROVE**

Milestone 1 satisfies all requirements set forth in `ORIGINAL_REQUEST.md` (R1) and `PROJECT.md`:
- `--debugger-on-halt` / `-H` implemented and documented in CLI help.
- Complete post-mortem diagnostic summary formatting implemented and validated.
- Clean terminal mode teardown and non-interactive TTY discrimination tested and verified.
- REPL `u` alias added and proven identical to `d`.
- `CallIndirect` error sets `self.state.halted = true`.
- Zero test regressions across the full workspace under `./scripts/test_1gb.sh`.

---

## 5. Adversarial Challenge Report

### Summary
- **Overall Risk Assessment**: LOW
- **Integrity Audit**: PASS (No hardcoded test outputs, no fake prompt injectors, no dummy facades).

### Challenges Evaluated
1. **Challenge 1: Background Reader Thread Contention with Rustyline**
   - *Risk*: Background reader thread could steal keystrokes from Rustyline REPL.
   - *Mitigation Verified*: `drop(stdin_reader.take())` drops `Receiver`, which causes `NonBlockingStdinReader` thread to terminate upon `tx.send()`.
2. **Challenge 2: Piped Stdin Deadlock in Automated Test Pipelines**
   - *Risk*: Invoking `--debugger-on-halt` in CI could stall the runner waiting on `readline()`.
   - *Mitigation Verified*: `if std::io::stdin().is_terminal()` check branches to clean post-mortem exit when stdin is not a TTY. Verified via subprocess test exiting in <4 seconds.
3. **Challenge 3: Control Stack Underflow on Early Halts**
   - *Risk*: If halt occurs with `SP < 7`, stack dump loop could underflow or panic.
   - *Mitigation Verified*: `let depth = 8.min(sp_addr as usize + 1);` and `saturating_sub` prevent underflows.
4. **Challenge 4: Second Stepping Pass with Halted CPU**
   - *Risk*: `--send-command` stepping loop executing after a halt would trigger unhandled CPU errors.
   - *Mitigation Verified*: `!dbg.cpu.state.halted` checks guard all subsequent stepping loops.

---

## 6. Verification Method

1. **Run Milestone 1 Integration Tests**:
   ```bash
   nix develop --command cargo test --test debugger_on_halt_tests
   ```
   *Expected*: `9 passed; 0 failed`.

2. **Run Full Workspace Regression Under 1GB Memory Ceiling**:
   ```bash
   ./scripts/test_1gb.sh
   ```
   *Expected*: `0 failed` across all crates and integration tests.

3. **Verify Interactive & Piped Subprocess Execution**:
   - Interactive TTY:
     ```bash
     nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui --debugger-on-halt -s 50
     ```
     *Expected*: Enters `xl1200[0o0777553163:even]>` REPL after printing diagnostic summary.
   - Piped (Non-TTY):
     ```bash
     echo "quit" | nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui --debugger-on-halt -s 50
     ```
     *Expected*: Emits diagnostic summary and non-interactive notice; exits with code 0.
