# Dispatch: Worker v6 Milestone 1 — Debugger on Halt Facility

- Working Directory: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m1`
- Scope Document: `/home/pl/projects/ivory/PROJECT.md`
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Explorer Report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/handoff.md` and `analysis.md`

Objective:
Implement the "debugger on halt" facility in `xl1200-emu`:
1. `crates/xl1200-emu/src/debugger.rs`:
   - Add `"u"` alias to `"disasm" | "d"` in the interactive REPL command dispatch.
   - Implement `format_diagnostic_summary(&self, reason: &str) -> String` and `print_diagnostic_summary(&self, reason: &str)` on `Debugger`.
   - The diagnostic summary must dump:
     - Fault reason & cycle count.
     - Faulting PC (octal, hex, phase), PMA, memory word (tag, CDR, data), and instruction disassembly.
     - Registers: SP, FP, LP, TOS (with tag and data), Continuation register, Control register (with decoded fields).
     - Context window: 3 instructions before and 3 instructions after faulting PC.
     - Control stack dump: top 8 items on stack.
2. `crates/xl1200-emu/src/main.rs`:
   - Add `--debugger-on-halt` CLI flag to `Args` (short: `-H` or long `--debugger-on-halt`).
   - Determine active state: enabled if `--debugger-on-halt` is explicitly passed, OR if running in interactive terminal streaming mode (`std::io::stdin().is_terminal() && continuous && send_command.is_none()`).
   - In execution loop (`step_instruction`), intercept CPU halts and errors uniformly.
   - When a halt condition occurs and debugger-on-halt is active:
     - Drop `raw_guard` and `stdin_reader` to restore canonical terminal state and stop background stdin reader thread.
     - Print the diagnostic summary via `dbg.print_diagnostic_summary(&reason)`.
     - Check `std::io::stdin().is_terminal()`:
       - If true: enter interactive REPL `dbg.run_interactive()?`.
       - If false: print a clear notice that stdin is non-interactive / batch and exit stepping cleanly without blocking or calling `readline()`.
     - Guard any subsequent `--send-command` stepping so it does not attempt to step a halted CPU.
3. `crates/xl1200-emu/src/cpu.rs`:
   - In `execute_call_indirect` (around line 549), when callee is non-callable, set `self.state.halted = true;` before returning `Err(...)`.
4. Automated Verification:
   - Create automated integration tests in `crates/xl1200-emu/tests/debugger_on_halt_tests.rs`:
     - Test non-interactive batch capture on halt (does not hang, produces formatted summary, exits cleanly).
     - Test CLI flag `--debugger-on-halt` parsing.
     - Test diagnostic summary formatting fields.
     - Test REPL `"u"` alias.
   - Verify with `nix develop --command cargo test --test debugger_on_halt_tests` and `./scripts/test_1gb.sh`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## 2026-09-08T15:25:12Z
You are the Worker for Milestone 1: Debugger on Halt Facility (`teamwork_preview_worker`).
Your assigned working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m1`

MANDATORY INPUTS:
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this first).
- Project Scope: `/home/pl/projects/ivory/PROJECT.md`
- Dispatch Instructions: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m1/DISPATCH.md`
- Explorer 1 Handoff & Analysis: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/handoff.md` and `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/analysis.md`

WRITE OWNERSHIP:
You have exclusive write ownership of:
- `crates/xl1200-emu/src/debugger.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/tests/debugger_on_halt_tests.rs`
Do NOT edit other files.

TASK:
1. Implement `"u"` alias for disassembly in `crates/xl1200-emu/src/debugger.rs`.
2. Implement `format_diagnostic_summary(&self, reason: &str) -> String` and `print_diagnostic_summary(&self, reason: &str)` on `Debugger` in `crates/xl1200-emu/src/debugger.rs`.
3. Add `--debugger-on-halt` CLI flag to `Args` in `crates/xl1200-emu/src/main.rs`.
4. Implement unified halt interception in the execution loop in `crates/xl1200-emu/src/main.rs`:
   - Active if `--debugger-on-halt` or if running in interactive terminal streaming (`stdin.is_terminal() && continuous && send_command.is_none()`).
   - Safely teardown `raw_guard` and `stdin_reader` before dropping into the REPL.
   - Print diagnostic summary.
   - If `std::io::stdin().is_terminal()`, drop into `dbg.run_interactive()?`.
   - If non-interactive, print notice and exit stepping loop without hanging or calling `readline()`.
   - Guard subsequent `--send-command` stepping against running on a halted CPU.
5. In `crates/xl1200-emu/src/cpu.rs:549`, set `self.state.halted = true;` when indirect call target is non-callable.
6. Create comprehensive integration tests in `crates/xl1200-emu/tests/debugger_on_halt_tests.rs`.
7. Verify all tests pass with `nix develop --command cargo test --test debugger_on_halt_tests` and `./scripts/test_1gb.sh`.
