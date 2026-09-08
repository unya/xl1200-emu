# BRIEFING — 2026-09-08T13:37:55Z

## Mission
Design the automated integration and regression test suite for Milestone 4 (ux1200_terminal_streaming_tests.rs), covering stdio streaming pump, non-blocking input, ANSI/text opcode formatting, CLI invocation, and compliance with anti-cheating invariants under 1GB limits.

## 🔒 My Identity
- Archetype: teamwork_preview_explorer
- Roles: explorer, synthesizer, test suite architect
- Working directory: /home/pl/projects/ivory/.agents/explorer_ux_m4_3
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 4 (UX1200 Terminal Streaming & Headless Life-Support)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement production/test code directly, only design and report
- Strict compliance with AGENTS.md § 6 anti-cheating invariants (no synthetic guest code, no fake string emitters, genuine CPU progression and firmware assets)
- Tests must pass under `./scripts/test_1gb.sh` (`prlimit --as=1GB`)
- Tests must run non-interactively, deterministically, without hanging (seconds duration)
- Output files: `terminal_test_design_report.md` and `handoff.md` in `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/`
- Report back to parent via `send_message`

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: not yet

## Investigation State
- **Explored paths**: ORIGINAL_REQUEST.md, PROJECT.md, AGENTS.md § 6, `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/gui/terminal.rs`, `crates/xl1200-emu/tests/` (`ux1200_autoboot_tests.rs`, `ux1200_diagnostic_tests.rs`, `e2e_fep_tests.rs`, `ux1200_m3_queue_burst_challenger_tests.rs`, `ux1200_m3_flow_signal_challenger_tests.rs`), Sun-UX sources (`boot.c`, `autoboot.c`, `cold_x.c`, `symbolics_characters.h`), `./scripts/test_1gb.sh`.
- **Key findings**:
  1. `main.rs` currently lacks a live stdin reading loop in `--ux1200 --no-gui` continuous/batch execution.
  2. `cold_load.rs` outputs directly to global `std::io::stdout()`, requiring an abstracted writer interface for headless/test streaming.
  3. `SetCursorpos` in `cold_load.rs` updates in-memory grid but currently lacks ANSI escape code emission (`\x1b[{row};{col}H`), and `LozengedChar` prints `[{ch}]` rather than ANSI reverse video `\x1b[7m{ch}\x1b[0m`.
  4. Test suite designed with 28 automated tests across 6 sections using a Dual-Harness model (In-Process `MockStdioPump` + Subprocess `CliSubprocessRunner`).
- **Unexplored areas**: None for M4 test suite architecture.

## Key Decisions Made
- Adopted Dual-Harness model (In-Process MockStdioPump + Subprocess CliSubprocessRunner) to achieve both microsecond deterministic unit testing of queue/flow mechanics and real binary CLI flag testing.
- Provided complete drop-in Rust code blueprints for all harnesses and tests in `terminal_test_design_report.md`.

## Artifact Index
- /home/pl/projects/ivory/.agents/explorer_ux_m4_3/DISPATCH.md — Dispatch instructions
- /home/pl/projects/ivory/.agents/explorer_ux_m4_3/BRIEFING.md — Working state memory
- /home/pl/projects/ivory/.agents/explorer_ux_m4_3/progress.md — Liveness heartbeat
- /home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md — Comprehensive test suite design report
- /home/pl/projects/ivory/.agents/explorer_ux_m4_3/handoff.md — 5-component handoff report
