# Handoff Report — Milestone 4 Test Suite Architecture & Regression Strategy

## 1. Observation
1. **Authoritative Mandates**:
   - `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (lines 343-353):
     - R4: "Provide CLI/terminal streaming mode connecting host standard input and standard output to the guest Cold Load queues, allowing live user interaction with the running FEP in terminal mode (--no-gui / PTY)."
     - R5: "Adhere strictly to the anti-cheating principles in AGENTS.md: Absolutely no synthetic guest instruction streams, mock bootloaders, or fake command loops... Assert genuine cycle progression, stack mutations, and authentic bus/queue memory transactions."
   - `/home/pl/projects/ivory/PROJECT.md` (lines 38, 47):
     - Feature 13: "Interactive Terminal Streaming Mode: Live stdio/PTY streaming between host terminal and Cold Load queues in `--ux1200 --no-gui` (Milestone 4, Status: READY)."
2. **Existing Codebase State**:
   - `crates/xl1200-emu/src/main.rs`:
     - Lines 53-60 define `--gui` and `--no-gui`.
     - Lines 120-128 set default ROM for `--ux1200` to `solstice-device.prom`.
     - Lines 386-403 handle GUI window events in the execution loop, but when `gui_window` is None (`--no-gui`), there is **no stdin polling or streaming pump** implemented in the execution loop.
     - Lines 497-522 drain display output only when `--send-command` completes.
   - `crates/xl1200-emu/src/life_support/cold_load.rs`:
     - Lines 492-511 decode `ColdLoadOpcode::DrawChar` and print to stdout (`print!("{ch}")`).
     - Lines 513-521 decode `ColdLoadOpcode::SetCursorpos` and update `terminal.set_cursor(x, y)`, but do **not** emit ANSI cursor positioning escape sequences (`\x1b[{row};{col}H`) to stdout.
     - Lines 522-527 decode `ColdLoadOpcode::ClearRestOfLine` and print `\x1b[K`.
     - Lines 528-534 decode `ColdLoadOpcode::ClearRestOfWindow` and print `\x1b[J`.
     - Lines 538-549 decode `ColdLoadOpcode::LozengedChar` and print `[{ch}]` instead of ANSI reverse video `\x1b[7m{ch}\x1b[0m`.
     - Lines 550-556 decode `ColdLoadOpcode::Beep` and print `\x07`.
     - Output is hardcoded to global `std::io::stdout()`, lacking an abstracted writer interface for headless stream redirection.
   - `crates/xl1200-emu/tests/`:
     - 47 test files currently exist, including `ux1200_autoboot_tests.rs` (991 lines), `ux1200_diagnostic_tests.rs` (1298 lines), `ux1200_m3_queue_burst_challenger_tests.rs` (743 lines), `ux1200_m3_flow_signal_challenger_tests.rs` (584 lines).
     - `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs` **does not yet exist**.
   - Host Memory Limit & Environment:
     - Executing `./scripts/test_1gb.sh test_authentic_solstice` succeeded with exit code 0 under `prlimit --as=1GB`.

## 2. Logic Chain
1. From Observation 1, Milestone 4 requires an automated integration and regression test suite verifying terminal streaming, non-blocking input, ANSI/text opcode formatting, CLI invocation, and compliance with anti-cheating invariants under 1GB limits.
2. From Observation 2, `ux1200_terminal_streaming_tests.rs` must test both unit-level stream mechanics (in-process) and full end-to-end CLI execution (subprocess).
3. Using only subprocess tests would be slow, non-deterministic, and difficult to inspect memory state; using only unit tests would fail to verify the actual CLI binary flags (`--ux1200 --no-gui`).
4. Therefore, a **Dual-Harness Architecture** is necessary:
   - `MockStdioPump<R, W>` provides in-process integration testing with exact queue and memory bus inspection, microsecond control, and high-coverage edge cases (flow-control gating truth table, 100-byte bursts, rubout editing).
   - `CliSubprocessRunner` (invoking `env!("CARGO_BIN_EXE_xl1200-emu")`) validates real process execution with piped stdin, `--send-command`, and timeout safety.
5. From Observation 2 regarding `cold_load.rs` and `main.rs`, the test suite must test both ANSI mode and plain-text fallback, and must highlight that `SetCursorpos` currently lacks ANSI escape codes and `LozengedChar` currently lacks ANSI reverse video formatting.
6. From Observation 2 regarding `./scripts/test_1gb.sh`, keeping chunked memory capped at 128 chunks (8MW / 64 MiB) and keeping stream buffers <= 4 KiB ensures 100% compliance with `prlimit --as=1GB`.

## 3. Caveats
- Terminal streaming tests involving subprocesses must always include strict timeout guards (e.g. 5-10 seconds) or bounded step counts (`-s 500`) to prevent blocking CI pipelines on EOF.
- On some CI runners without a pseudo-terminal (PTY), raw termios configuration cannot be tested directly; the in-process `MockStdioPump` provides complete coverage independent of host TTY capabilities.
- Authentic firmware tests require `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` and `docs/reference/macivory/fep/IFEP-Kernel` to be present; if missing, tests skip gracefully.

## 4. Conclusion
The comprehensive test architecture and specification for `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs` has been designed and documented in `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md`.
It specifies 28 automated tests across 6 sections:
- Section 1: Stdio Streaming Pump & Buffer Mechanics (Tests 1..5)
- Section 2: Interactive Keystroke Streaming & Non-Blocking Input (Tests 6..10)
- Section 3: ANSI & Text Cold Load Opcode Formatting (Tests 11..17)
- Section 4: CLI Invocation Verification (`--ux1200 --no-gui`) (Tests 18..22)
- Section 5: Anti-Cheating & Architectural Invariants Audit (Tests 23..26)
- Section 6: Memory Limit & Performance Compliance (Tests 27..28)

Concrete code blueprints for all harnesses and tests are provided, ready for direct implementation by `worker_ux_m4`.

## 5. Verification Method
1. **Inspect Test Design Artifacts**:
   - `view_file /home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md`
   - Verify all 28 test specifications, contracts, and code blueprints.
2. **Workspace Test Baseline**:
   - Run `./scripts/test_1gb.sh` to verify baseline test passes cleanly under 1GB limits.
3. **Downstream Implementation Acceptance**:
   - Once `worker_ux_m4` implements `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`, run:
     `./scripts/test_1gb.sh ux1200_terminal_streaming`
   - Invalidation conditions: Any test failure, hang exceeding 10 seconds, host memory exceeding 1GB, or regression in existing test suites.
