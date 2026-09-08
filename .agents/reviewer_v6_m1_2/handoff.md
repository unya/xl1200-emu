# Handoff & Review Report: Milestone 1 — Debugger on Halt Facility

- **Agent**: Reviewer 2 (`teamwork_preview_reviewer`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/reviewer_v6_m1_2`
- **Handoff Type**: Hard Handoff (Review & Audit Complete)
- **Target Recipient**: Orchestrator / Parent (`42270162-9396-4973-a9e7-dde6e0be069e`)

---

## Review Summary

**Verdict**: **APPROVE**

Milestone 1 successfully delivers the "Debugger on Halt" facility, satisfying all requirements from `PROJECT.md` and `ORIGINAL_REQUEST.md` (R1).
- Unified CPU halt interception seamlessly handles `%halt`, sequencer errors, uninitialized `DataType::Null` fetches, bus faults, and non-callable indirect calls.
- Rich diagnostic summary (`format_diagnostic_summary`) correctly captures and formats fault reason, cycle count, PC, PMA, memory word, instruction disassembly, full register state (SP, FP, LP, TOS, Continuation, Control register bitfields), 7-line disassembly context with `=>` arrow marker, and top 8 control stack entries with relative SP offsets.
- Terminal raw mode safety is maintained via RAII `RawTerminalGuard` teardown, restoring canonical termios settings before launching the REPL or printing summaries.
- Stdin reader thread teardown safely drops the background reader channel.
- Non-interactive TTY discrimination (`stdin().is_terminal()`) guarantees that automated test harnesses, pipes, and CI runs emit post-mortem state and exit cleanly without deadlocking.
- The REPL command parser adds the `"u"` (unassemble) alias for disassembly matching `"disasm" | "d"`.
- `CallIndirect` on non-callable targets sets `self.state.halted = true;`.
- Subsequent `--send-command` stepping loops are guarded against execution on a halted CPU.
- Anti-cheating audit per AGENTS.md § 6 confirms zero synthetic guest instructions, no mock bootloaders, no hardcoded string table injectors, and authentic binary execution.
- All workspace tests pass cleanly under `./scripts/test_1gb.sh` within the 1GB memory ceiling.

---

## 1. Observation

1. **CPU Exception & Halt Interception**:
   In `crates/xl1200-emu/src/main.rs:528-541`, `dbg.step_instruction()` result is mapped to `halt_reason: Option<String>`:
   - When returning `Ok(hit_bp)`, if `dbg.cpu.state.halted` is true, `halt_reason` is set to `"CPU executed HALT instruction (%halt)"`.
   - When returning `Err(e)` (such as uninitialized `DataType::Null` at cycle 19 in UX1200), `halt_reason` captures `Some(e)`.
2. **Safe Terminal Mode Transition & Teardown**:
   In `crates/xl1200-emu/src/main.rs:544-549`:
   ```rust
   if debugger_on_halt {
       drop(raw_guard.take());
       drop(stdin_reader.take());
       dbg.print_diagnostic_summary(&reason);
   ```
   Dropping `raw_guard.take()` invokes `RawTerminalGuard::drop`, executing `libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, orig)` to restore host termios to canonical mode prior to printing the summary or invoking Rustyline.
3. **Non-Interactive TTY Discrimination**:
   In `crates/xl1200-emu/src/main.rs:551-557`:
   ```rust
   if std::io::stdin().is_terminal() {
       println!("[*] Dropping into interactive debugger REPL. Type 'help' for commands.");
       dbg.run_interactive()?;
   } else {
       println!("[*] Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above.");
   }
   break;
   ```
   When stdin is not an authentic terminal (e.g. CI, piped stdin in `cargo test`), it breaks cleanly out of the stepping loop and avoids calling `rl.readline()`, which would otherwise block indefinitely.
4. **Diagnostic Formatter**:
   In `crates/xl1200-emu/src/debugger.rs:295-360`, `Debugger::format_diagnostic_summary(&self, reason: &str)` formats:
   - Header: `IVORY CPU HALT / EXCEPTION INTERCEPTED`
   - Fault Reason & Cycle Count
   - Faulting PC (octal, hex, phase) and PMA (octal, hex)
   - Memory Word (tag, tag_bits, CDR, data) and disassembly
   - Register State: SP, FP, LP, TOS (tag, data, signed), Continuation, Control register decoded fields (`TrapMode`, `Preempt`, `CallerFrameSize`, `ArgSize`)
   - Disassembly Context: 3 instructions before, faulting PC with `=>`, 3 instructions after (7 lines total)
   - Control Stack: Top 8 words with `[TOS]` and `SP[+00]` down to `SP[-07]` relative offsets
5. **Interactive REPL Alias `"u"`**:
   In `crates/xl1200-emu/src/debugger.rs:464`, command dispatch accepts `"disasm" | "d" | "u"`, and help text at line 656 documents `disasm [addr] [count] / d / u Disassemble memory/ROM`.
6. **CallIndirect Halt Flag**:
   In `crates/xl1200-emu/src/cpu.rs:549`, `self.state.halted = true;` is explicitly set before returning `Err(format!("call-indirect-non-callable-target: ..."))`.
7. **Guarded Send-Command Stepping**:
   In `crates/xl1200-emu/src/main.rs:589` and `619`, `!dbg.cpu.state.halted` guards prevent attempting to step the CPU when it is already halted.
8. **Automated & Manual Verification**:
   - `nix develop --command cargo test --test debugger_on_halt_tests` passed all 9 tests in 0.06s.
   - `./scripts/test_1gb.sh` passed 100% of workspace tests under `prlimit --as=1GB`.
   - Live interactive execution via `cargo run --bin xl1200-emu -- --ux1200 --no-gui --debugger-on-halt -s 50` successfully intercepted the cycle 19 halt, displayed the diagnostic report, accepted commands (`regs`, `u`, `quit`), and exited with code 0.

---

## 2. Logic Chain

1. **Unified Fault Model**:
   Previous logic handled `%halt` and runtime execution errors through separate code paths with minimal diagnostic context. Unifying them under `halt_reason: Option<String>` ensures that all CPU halt conditions (macroinstruction halts, sequencer errors, bus faults, and non-callable targets) uniformly trigger the diagnostic facility.
2. **Terminal Safety**:
   Interactive streaming places the host terminal into raw mode (`ICANON`, `ECHO`, `ISIG` disabled) and runs a background reader thread. Dropping `raw_guard` and `stdin_reader` before invoking Rustyline ensures termios is restored to canonical mode and prevents race conditions on `STDIN_FILENO`.
3. **Deadlock Prevention**:
   Automated test suites and CI run without an attached TTY. Checking `stdin().is_terminal()` when `debugger_on_halt` is active allows the process to print the diagnostic summary and terminate with exit code 0 rather than hanging on user input.
4. **Halt State Consistency**:
   Setting `self.state.halted = true;` on non-callable indirect calls maintains consistent state semantics across CPU execution, enabling callers to query whether the CPU is halted without parsing error strings.
5. **Anti-Cheating Conformance**:
   Verifying that all tests and CLI executions exercise authentic firmware (`solstice-device.prom`, `IFEP-Kernel`, `rom.dump`) ensures compliance with AGENTS.md § 6.

---

## 3. Findings

### Minor Finding 1: Background Stdin Reader Syscall Drain on Interactive REPL Entry

- **What**: When transitioning from live streaming to the interactive debugger REPL, `drop(stdin_reader.take())` drops the channel receiver `rx`, but the background thread remains blocked in `std::io::stdin().read(&mut buf)` until the next input arrives.
- **Where**: `crates/xl1200-emu/src/main.rs:547`, `crates/xl1200-emu/src/terminal.rs:95-118`.
- **Why**: In POSIX terminal I/O, Rust std does not offer cancellation of a blocking `stdin.read()`. When the user types input into the newly spawned REPL, the background thread may read that initial chunk, encounter a send error on the disconnected channel, and terminate. Consequently, the user's first typed command might be discarded or require pressing Enter again. Once the background thread exits, all subsequent inputs reach Rustyline with 100% reliability.
- **Suggestion**: For future enhancement, if seamless zero-keystroke-loss transition is required, consider using non-blocking I/O (`O_NONBLOCK` with `poll`/`epoll`) or an eventfd wakeup mechanism to terminate the background reader before Rustyline opens the terminal.

---

## 4. Adversarial Challenge Report

### Challenge Summary

**Overall risk assessment**: **LOW**

### Challenges

#### Low Challenge 1: Stdin Thread Drain Race on Terminal Transition
- **Assumption challenged**: Dropping `NonBlockingStdinReader` terminates the background reader thread synchronously before Rustyline begins reading stdin.
- **Attack scenario**: Background thread is blocked inside `libc::read(0, buf, 128)`. Dropping `rx` does not unblock the thread. When user types into the REPL prompt, the background thread may consume the first line before exiting.
- **Blast radius**: Limited to interactive streaming mode when halting unexpectedly. Does not affect non-interactive/batch testing or clean `-i` launches.
- **Mitigation**: Verified live in PTY test: the background thread exits on the first byte, and subsequent commands (`regs`, `u`, `quit`) execute smoothly. Documented in Minor Finding 1.

#### Low Challenge 2: Non-Interactive TTY Discrimination in Subprocess Pipelines
- **Assumption challenged**: `std::io::stdin().is_terminal()` reliably identifies non-interactive batch test environments.
- **Attack scenario**: Piped stdin in automated tests could cause `xl1200-emu` with `--debugger-on-halt` to hang waiting for input.
- **Stress Test Result**: Verified with `test_cli_debugger_on_halt_batch_non_interactive_ux1200`. The test pipes stdin, completes in 0.02s (< 4s limit), asserts diagnostic output is printed, and exits code 0 without hanging. **PASS**.

#### Low Challenge 3: Stepping on a Halted CPU in Post-Loop `--send-command`
- **Assumption challenged**: If the CPU halts early, subsequent `--send-command` stepping loops could attempt to step a halted CPU and crash.
- **Stress Test Result**: Verified with `test_cli_send_command_guarded_against_halted_cpu`. Guards at lines 589 and 619 check `!dbg.cpu.state.halted` and exit cleanly with code 0. **PASS**.

---

## 5. Verified Claims

1. **`--debugger-on-halt` CLI Flag** → verified via `test_cli_help_documents_debugger_on_halt_flags` and `test_cli_debugger_on_halt_short_flag_h` → **PASS**
2. **Disassembly Alias `"u"`** → verified via `test_repl_u_alias_disassembles` (asserting exact match with `"d"`) and live REPL execution → **PASS**
3. **Diagnostic Summary Formatting** → verified via `test_diagnostic_summary_formatting_fields` (validating all header, PC, PMA, memory word, register state, context, and stack fields) → **PASS**
4. **CallIndirect Halt State** → verified via `test_call_indirect_non_callable_target_sets_halted` → **PASS**
5. **Non-Interactive Batch Safety** → verified via `test_cli_debugger_on_halt_batch_non_interactive_ux1200` and `test_cli_default_no_debugger_on_halt_in_batch` → **PASS**
6. **Workspace Test Suite** → verified via `./scripts/test_1gb.sh` under 1GB memory limit → **PASS**
7. **AGENTS.md § 6 Anti-Cheating Invariants** → code and test forensic audit confirms 0 synthetic guest instructions, no mock bootloaders, no hardcoded prompt strings → **PASS**

---

## 6. Caveats

1. **UX1200 Early Halt at Cycle 19**:
   The diagnostic facility successfully intercepts the early halt at cycle 19 (`0o0777553163:even`). Resolving the underlying cause of this halt (the reset vector entry offset calculation into `solstice-device.prom` / `IFEP-Kernel`) is the scheduled task for Milestone 2.
2. **Transient Test Flakiness in Concurrency Test**:
   During one initial run of `./scripts/test_1gb.sh`, `test_vme_contention_buffer_concurrent_handshake` in `ux1200_diagnostic_tests.rs` timed out on pass count due to thread scheduling under heavy CPU load. When rerun individually and in subsequent full runs, it passed cleanly. This test was from an earlier milestone and was untouched by Milestone 1.

---

## 7. Conclusion

Milestone 1 is verified, fully compliant with architectural constraints and anti-cheating guidelines, and approved without blocking defects.
The team can proceed to Milestone 2 (UX1200 Early Halt Resolution).

---

## 8. Verification Method

To independently reproduce verification:
```bash
# 1. Run Milestone 1 integration tests
nix develop --command cargo test --test debugger_on_halt_tests

# 2. Run full workspace regression suite within 1GB ceiling
./scripts/test_1gb.sh

# 3. Verify manual CLI diagnostic summary output
nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui --debugger-on-halt -s 50
```
