# Handoff Report: Debugger on Halt Facility in `xl1200-emu`

- **Agent**: Explorer 1 (`teamwork_preview_explorer`)
- **Assigned Folder**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger`
- **Handoff Type**: Hard Handoff (Investigation Complete)
- **Target Recipient**: Parent Orchestrator / Implementer

---

## 1. Observation

1. **Current Stepping Loop and Abrupt Termination**:
   In `crates/xl1200-emu/src/main.rs` lines 519–538:
   ```rust
   match dbg.step_instruction() {
       Ok(hit_bp) => {
           if hit_bp {
               println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
               break;
           }
       }
       Err(e) => {
           if dbg.cpu.state.halted {
               println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
               break;
           }
           return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, e));
       }
   }

   if dbg.cpu.state.halted {
       println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
       break;
   }
   ```
   When `dbg.cpu.state.halted` is `true`, execution prints `[*] CPU halted at cycle N` and breaks out of the stepping loop. When `Err(e)` occurs with `halted == false`, it returns an unhandled fatal error. In neither case does the emulator drop into the interactive debugger REPL.

2. **REPL Only Invoked on Manual Interrupt**:
   In `crates/xl1200-emu/src/main.rs` lines 667–670:
   ```rust
   if interrupted && args.repl_on_interrupt {
       println!("\n[*] Transitioning to interactive debugger REPL. Type 'help' for commands.");
       dbg.run_interactive()?;
   }
   ```
   The REPL is only invoked if the user manually interrupted continuous execution via Ctrl-C and passed `--repl-on-interrupt`.

3. **Exception and Halt Taxonomy in CPU and Bus**:
   - `cpu.rs:626-629`: `op::HALT` sets `self.state.halted = true;` and returns `Ok(())`.
   - `cpu.rs:363-369`: Instruction fetch of `DataType::Null` sets `self.state.halted = true;` and returns `Err("Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC ...")`.
   - `bus.rs:437, 465, 479`: Fetch from hardware registers, unmapped ROM, or NXM returns `Err("Bus fault: ...")`, which `cpu.rs:357` intercepts to set `self.state.halted = true;`.
   - `cpu.rs:549-553`: Target with non-executable tag in `CallIndirect` returns `Err("call-indirect-non-callable-target: ...")` without setting `self.state.halted = true;`.
   - `cpu.rs:790, 802, 951, etc.`: Type traps and arithmetic faults return `Err(...)` without setting `self.state.halted = true;`.

4. **Missing Disassembly Alias `"u"` in REPL**:
   In `crates/xl1200-emu/src/debugger.rs` line 391:
   ```rust
   "disasm" | "d" => {
   ```
   The command loop accepts `"disasm"` and `"d"`, but does not accept `"u"` (unassemble), violating acceptance criteria requiring disassembling via `(u)`.

5. **Terminal State & Background Stdin Race Condition**:
   In `crates/xl1200-emu/src/main.rs` lines 388–397:
   ```rust
   let raw_guard = if is_streaming_mode {
       RawTerminalGuard::enter().ok()
   } else {
       None
   };
   let stdin_reader = if is_streaming_mode {
       Some(NonBlockingStdinReader::spawn())
   } else {
       None
   };
   ```
   `RawTerminalGuard` configures raw termios mode (`terminal.rs:37-43`). `NonBlockingStdinReader` spawns a background thread reading `STDIN_FILENO`. If a halt occurs, Rustyline cannot run correctly until `raw_guard` is dropped to restore canonical termios, and `stdin_reader` is dropped so its background thread ceases reading from `STDIN_FILENO`.

6. **Reproduced UX1200 Early Halt Trace**:
   Running `nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui -s 25 -t`:
   ```
   [CYCLE 00000019] PC=0o0777553162:even [Word: [Next:15:0x0001c035], Inst: FULLWORD]
     OP:    PushConstant [Next:15:0x0001c035]
     STATE: SP=0o0000020021 FP=0o0000020000 LP=0o0000020000 TOS=[Next:01:0xa460f8d5]
   [CYCLE 00000020] PC=0o0777553163:even [Word: [Next:00:0x1106f9d8], Inst: FULLWORD]
     OP:    PushConstant [Next:00:0x1106f9d8]
     STATE: SP=0o0000020022 FP=0o0000020000 LP=0o0000020000 TOS=[Next:15:0x0001c035]
   [*] CPU halted at cycle 19
   ```
   Cycle 20 attempts to fetch from `0o0777553163` where `word.tag() == DataType::Null` (`0o00`), triggering the sequencer error. Without `--debugger-on-halt`, it abruptly terminates with zero post-mortem diagnostic output.

---

## 2. Logic Chain

1. **Premise 1 (Observation 1 & 6)**: The stepping loop in `main.rs` discards halt errors and exits immediately upon CPU halts or sequencer exceptions, depriving engineers of diagnostic context during early boots (e.g. cycle 19 UX1200 halt).
2. **Premise 2 (Observation 3)**: Both explicit `%halt` (`Ok(false)` with `halted == true`) and sequencer/bus errors (`Err(...)`) represent exceptional halt conditions that must be intercepted uniformly.
3. **Premise 3 (Observation 5)**: If the streaming console was active, `raw_guard` and `stdin_reader` hold the terminal in raw mode and spawn an asynchronous reader. Launching Rustyline without releasing these handles results in termios corruption and stdin read contention.
4. **Premise 4 (Observation 4)**: The REPL in `debugger.rs` currently recognizes `"disasm" | "d"`. Adding `"u"` satisfies acceptance criteria for disassembling via `(u)`.
5. **Premise 5 (TTY Discrimination)**: In automated test environments (`cargo test`, redirected stdin), calling `run_interactive()` causes tests to hang waiting on stdin or fail on unexpected EOF. Discriminating via `std::io::stdin().is_terminal()` allows printing the rich diagnostic summary and capturing post-mortem snapshot state while avoiding stdin blocking.
6. **Conclusion**: Introducing `--debugger-on-halt` in `main.rs` (defaulting to enabled in interactive terminal streaming sessions and disabled in batch step sessions) that releases raw terminal guards, formats a comprehensive post-mortem diagnostic report (faulting PC, instruction, disassembly context, SP, FP, LP, TOS, Continuation, Control register, and stack dump), and drops into `dbg.run_interactive()?` if interactive TTY is detected cleanly resolves all requirements.

---

## 3. Caveats

1. **UX1200 Kernel Table Resolution Scope**:
   This report specifically scopes and designs the "debugger on halt" diagnostic facility in `xl1200-emu`. The underlying root cause of why the UX1200 reset vector enters a data table at `0o777553140` is documented in Section 1 and Section 6 of `analysis.md`, but resolving the kernel table dispatch mechanism itself is a distinct architectural task that benefits directly from this debugger facility.
2. **Unimplemented Opcodes Fallthrough**:
   In `cpu.rs:2215`, unimplemented opcodes currently log `tracing::trace!` and fall through to `Ok(())`. Existing adversarial tests (`m4_adversarial_tests.rs:189`) assert this fallthrough behavior. Changing unimplemented opcodes to unconditionally return `Err(...)` without an explicit strictness flag would break existing test assertions.

---

## 4. Conclusion

The "debugger on halt" facility can be cleanly implemented across two primary files (`crates/xl1200-emu/src/debugger.rs` and `crates/xl1200-emu/src/main.rs`) with one minor error-tagging fix in `crates/xl1200-emu/src/cpu.rs`:
1. `debugger.rs`:
   - Add `"u"` alias to `"disasm" | "d"` in REPL command loop.
   - Implement `format_diagnostic_summary(&self, reason: &str) -> String` and `print_diagnostic_summary(&self, reason: &str)` on `Debugger`.
2. `main.rs`:
   - Add `debugger_on_halt: bool` to `Args`.
   - Compute `debugger_on_halt` flag (explicit CLI flag or default in interactive terminal mode).
   - In execution loop, intercept `halt_reason: Option<String>`.
   - If halt occurs under `debugger_on_halt`:
     - Teardown `raw_guard` and `stdin_reader`.
     - Print `dbg.print_diagnostic_summary(&reason)`.
     - If `std::io::stdin().is_terminal()`, invoke `dbg.run_interactive()?`; otherwise print non-interactive notice and exit stepping without hanging.
     - Guard subsequent `--send-command` stepping against executing on a halted CPU.
3. `cpu.rs`:
   - Set `self.state.halted = true;` in `CallIndirect` when callee is non-callable (line 549).

Full implementation details, code snippets, and architectural context are documented in `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/analysis.md`.

---

## 5. Verification Method

To independently verify the investigation and proposed changes:

1. **Verify Baseline Workspace Health**:
   ```bash
   nix develop --command cargo check --workspace
   ./scripts/test_1gb.sh
   ```
2. **Inspect Current UX1200 Halt Behavior**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui -s 25 -t
   ```
   Observe cycle 19 halt at `0o0777553163:even` with uninitialized `DataType::Null` (`0o00`).
3. **Verify Proposed Disassembly Alias `u` in Debugger**:
   Inspect `crates/xl1200-emu/src/debugger.rs` line 391.
4. **Verify Automated CLI Subprocess Tests**:
   ```bash
   nix develop --command cargo test --test ux1200_m4_subprocess_cli_challenger_tests
   ```
   Confirms existing batch subprocess execution contracts pass cleanly.
