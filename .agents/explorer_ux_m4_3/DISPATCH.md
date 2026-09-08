# Dispatch — explorer_ux_m4_3 (M4 Test Suite Architect)

## Task Description
You are teamwork_preview_explorer assigned to design the automated verification test suite and regression acceptance strategy for Milestone 4.

## Context & Authoritative Sources
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R4, R5, Acceptance Criteria).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4).
- Anti-cheating invariants: `/home/pl/projects/ivory/AGENTS.md` § 6.
- Existing test suites:
  - `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`
  - `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`
  - `crates/xl1200-emu/tests/ux1200_m3_queue_burst_challenger_tests.rs`
  - `crates/xl1200-emu/tests/ux1200_m3_flow_signal_challenger_tests.rs`

## Objectives & Test Design
1. Design automated integration tests for `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs` that verify:
   - Stdio streaming pump: injecting piped stdin strings, pumping guest CPU, and capturing stdout transcript.
   - Interactive keystroke streaming with flow control and non-blocking input handling.
   - ANSI / text formatting of cold load display opcodes in terminal streaming mode.
   - CLI invocation verification: verifying `--ux1200 --no-gui` behavior with piped input.
2. Ensure all tests run non-interactively, deterministically, and complete within seconds without hanging.
3. Validate memory footprint under `./scripts/test_1gb.sh` (`prlimit --as=1GB`).
4. Strict compliance with `AGENTS.md` § 6 anti-cheating invariants (no synthetic guest code, genuine queue mechanics, authentic firmware assets).

## Completion Criteria
- Produce a detailed test design report in `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md`.
- Produce handoff report in `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/handoff.md`.

## 2026-09-08T13:34:02Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m4_3.
Read /home/pl/projects/ivory/.agents/explorer_ux_m4_3/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically R4, R5, and Acceptance Criteria).
Project plan: /home/pl/projects/ivory/PROJECT.md (Milestone 4).
Design the automated integration and regression test suite for crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs.
Cover stdio streaming pump, non-blocking input, ANSI/text opcode formatting, CLI invocation, and compliance with anti-cheating invariants in AGENTS.md § 6. Ensure 100% pass under ./scripts/test_1gb.sh.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md and handoff.md.
Report back via send_message.
