# Progress — Milestone 2.5 Remediation

Last visited: 2026-09-05T18:45:00+02:00

## Current Status
- Completed all technical remediations for Milestone 2.5:
  1. Fixed `op::SUB` / `op::DIFFERENCE_32_BIT` operand evaluation order in `crates/xl1200-emu/src/cpu.rs`.
  2. Updated line length decrement in `HandleRubout` in `crates/xl1200-emu/src/macivory.rs` using `SUB Immediate 1`.
  3. Fixed printable check in `crates/xl1200-emu/src/macivory.rs` so that control characters $< 0o40$ (including `0o010` backspace, `0o012` LF, `0o015` CR) route cleanly to `SpecialChars`.
  4. Implemented type-ahead rubout handling during output streaming in `EmitAndFinish` in `crates/xl1200-emu/src/macivory.rs`.
  5. Reset `SCRATCH_LINE_LEN = 0` at entry to `EmitAndFinish` in `crates/xl1200-emu/src/macivory.rs`.
  6. Hardened unmapped kernel space trampoline in `crates/xl1200-emu/src/macivory.rs` with single-word `CallCompiledEven` jumps covering all 1,000 words.
  7. Optimized printable character path in `macivory.rs` using `LESSP_NO_POP` + `BRANCH_TRUE_AND_EXTRA_POP` and stream-lined line buffer store / length increment so that 71-character long bursts are consumed within the 4,000 cycle limit.
- Verified test suites:
  - `m2_5_challenger_tests`: 14/14 PASS.
  - `m2_5_challenger2_tests`: 7/7 PASS.
  - `e2e_fep_tests`: 22/22 PASS.
  - `m4_challenger2_rem2_tests`: 5/5 PASS.
  - `cargo test --workspace`: 100% PASS.
- Created worklog: `.agents/worklog/2026-09-05T18-44-00.md`.
- Next step: Write `handoff.md` and notify parent orchestrator.
