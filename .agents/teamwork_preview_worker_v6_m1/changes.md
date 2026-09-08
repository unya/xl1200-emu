# Changes: Milestone 1 — Debugger on Halt Facility

- **Agent**: Worker 1 (`teamwork_preview_worker_v6_m1`)
- **Timestamp**: 2026-09-08T15:30:15Z
- **Scope**: Milestone 1 (Debugger on Halt Facility)

---

## 1. Files Modified

### 1.1 `crates/xl1200-emu/src/debugger.rs`
- Added `"u"` alias to `"disasm" | "d"` in interactive REPL command dispatch:
  ```rust
  "disasm" | "d" | "u" => { ... }
  ```
- Updated debugger help text:
  ```rust
  println!("  disasm [addr] [count] / d / u Disassemble memory/ROM");
  ```
- Implemented `Debugger::format_diagnostic_summary(&self, reason: &str) -> String`:
  - Formats fault banner `IVORY CPU HALT / EXCEPTION INTERCEPTED`.
  - Dumps fault reason and cycle count.
  - Dumps faulting PC (octal, hex, phase), PMA (octal, hex), memory word (tag, CDR, data), and instruction disassembly.
  - Dumps register state: SP, FP, LP, TOS (tag, data, signed), Continuation, and Control register (decoded fields: `TrapMode`, `Preempt`, `CallerFrameSize`, `ArgSize`).
  - Dumps disassembly context: window of 3 instructions before faulting PC, current instruction marked with `=>`, and 3 instructions after.
  - Dumps control stack: top 8 items on stack with `TOS` and `SP[+00]` relative offsets.
- Implemented `Debugger::print_diagnostic_summary(&self, reason: &str)`:
  - Prints formatted diagnostic summary to standard output.

### 1.2 `crates/xl1200-emu/src/cpu.rs`
- In `execute_call_indirect` (line 549), when target has a non-executable tag, set `self.state.halted = true;` prior to returning `Err(...)`. This ensures consistent halt taxonomy across the emulator.

### 1.3 `crates/xl1200-emu/src/main.rs`
- Imported `std::io::IsTerminal`.
- Added `--debugger-on-halt` CLI argument to `Args`:
  ```rust
  /// Automatically drop into interactive debugger REPL on CPU halt or sequencer exception
  #[arg(short = 'H', long)]
  debugger_on_halt: bool,
  ```
- Computed mode-dependent activation flag before execution loop:
  - Active if `--debugger-on-halt` / `-H` is explicitly supplied, OR in interactive terminal streaming mode (`std::io::stdin().is_terminal() && continuous && args.send_command.is_none()`).
  - Preserves batch mode defaults when `--debugger-on-halt` is omitted.
- Declared `raw_guard` and `stdin_reader` as mutable `Option`s for safe teardown.
- Refactored stepping loop error handling into unified halt interception:
  - Captures halts from `%halt`, uninitialized Null fetches, bus faults, and instruction errors.
  - If `debugger_on_halt` is active:
    - Teardown `raw_guard.take()` to restore host termios to canonical mode.
    - Teardown `stdin_reader.take()` to terminate the background stdin reader thread.
    - Prints `dbg.print_diagnostic_summary(&reason)`.
    - If `std::io::stdin().is_terminal()`: drops into `dbg.run_interactive()?`.
    - If non-interactive: prints notice and breaks cleanly without hanging on `readline()`.
  - If `debugger_on_halt` is inactive: preserves existing halt print or error bailouts.
- Guarded post-loop `--send-command` stepping against executing on a halted CPU:
  - Avoids stepping when `dbg.cpu.state.halted` is true.

### 1.4 `crates/xl1200-emu/tests/debugger_on_halt_tests.rs` (New)
- Created comprehensive integration test suite with 9 tests covering:
  1. `test_diagnostic_summary_formatting_fields`: Validates all fields (header, reason, cycle, PC, PMA, memory word, disassembly arrow, SP/FP/LP/TOS/Continuation/Control register decoded fields, 7-line disassembly context, top 8 stack entries).
  2. `test_diagnostic_summary_print_executes`: Verifies non-panicking execution of `print_diagnostic_summary`.
  3. `test_call_indirect_non_callable_target_sets_halted`: Verifies `CallIndirect` targeting `DataType::Null` returns `call-indirect-non-callable-target` and sets `self.state.halted = true;`.
  4. `test_cli_help_documents_debugger_on_halt_flags`: Validates `--help` output documents `-H, --debugger-on-halt`.
  5. `test_repl_u_alias_disassembles`: Verifies `u` command produces disassembly identical to `d`.
  6. `test_cli_debugger_on_halt_batch_non_interactive_ux1200`: Validates running with `--debugger-on-halt` and piped stdin emits the diagnostic summary and non-interactive notice, exiting cleanly in under 4 seconds without hanging.
  7. `test_cli_debugger_on_halt_short_flag_h`: Validates `-H` short flag equivalence.
  8. `test_cli_default_no_debugger_on_halt_in_batch`: Validates that omitting `--debugger-on-halt` preserves standard batch output without full diagnostic summary.
  9. `test_cli_send_command_guarded_against_halted_cpu`: Validates that running `--send-command` with a halted CPU terminates cleanly without unhandled error panics.
