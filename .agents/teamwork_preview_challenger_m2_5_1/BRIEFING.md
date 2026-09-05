# BRIEFING — 2026-09-05T18:29:00+02:00

## Mission
Empirically challenge and stress-test Milestone 2.5 keyboard stream, command loop, and line editing in xl1200-emu.

## 🔒 My Identity
- Archetype: challenger
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_1/
- Original parent: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Milestone: 2.5
- Instance: 1 of 1

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code (report failures as findings)
- Anti-cheating invariant: emulator CLI binaries must never suppress halts, end-to-end tests must assert genuine guest CPU execution
- .agents/ holds only metadata — source, tests, or data there is a violation
- Always run jujutsu commands with --no-pager

## Current Parent
- Conversation ID: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Updated: 2026-09-05T18:29:00+02:00

## Review Scope
- **Files to review**: `crates/xl1200-emu/src/macivory.rs`, `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/tests/e2e_fep_tests.rs`, `crates/xl1200-emu/tests/m4_challenger2_rem2_tests.rs`
- **Interface contracts**: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`, `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`, `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5/handoff.md`
- **Review criteria**: rapid multi-command bursts, hardware queue overflow stress, rubout & editing boundary stress, unrecognized & malformed commands

## Attack Surface
- **Hypotheses tested**:
  1. Multi-command bursts queued at once or interleaved without waiting. (Passed: queues drain, prompt restored).
  2. Long commands > 32 characters (75 and 128 chars) exceeding FIFO queue. (Passed: hardware queue drains cleanly without dropped characters).
  3. Rubout on ASCII Backspace `0o010` vs Symbolics Backspace `0o210`. (FAILED: `0o010` misclassified as printable).
  4. Multi-character rubout line buffer decrementing. (FAILED: `op::SUB` operand order inversion computes `1 - line_len`, setting `line_len` to `4294967294`).
  5. Rubout during active output streaming in `EmitAndFinish`. (FAILED: rubout not handled in `EmitAndFinish`, appended as char).
  6. Empty commands, special characters, and spaces. (Passed).
- **Vulnerabilities found**:
  1. Bug 1: `op::SUB` operand order inversion in `cpu.rs` / `macivory.rs` causes rubout to compute `1 - line_len`, corrupting `SCRATCH_LINE_LEN` to `4294967294`.
  2. Bug 2: `LESSP Immediate 0o177` in `macivory.rs` misclassifies ASCII BS `0o010` as printable ASCII.
  3. Bug 3: `EmitAndFinish` in `macivory.rs` ignores rubout keystrokes during type-ahead output streaming.
- **Untested angles**:
  - Full disk command execution (deferred to Milestone 3).

## Key Decisions Made
- Created `crates/xl1200-emu/tests/m2_5_challenger_tests.rs` containing 14 adversarial empirical tests.
- Re-tested baseline suites (`e2e_fep_tests.rs` and `m4_challenger2_rem2_tests.rs` pass).
- Verdict: REJECT with empirical reproduction proofs and remediation instructions.

## Artifact Index
- DISPATCH.md — incoming dispatch messages
- BRIEFING.md — situational awareness
- progress.md — liveness heartbeat
- handoff.md — final handoff report
- crates/xl1200-emu/tests/m2_5_challenger_tests.rs — adversarial empirical test suite
