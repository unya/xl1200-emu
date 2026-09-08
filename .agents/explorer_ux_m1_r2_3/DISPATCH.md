# Explorer Assignment: Milestone 1 Iteration 2 — Reset Acknowledgement & CLI Usability

You are `teamwork_preview_explorer` in `.agents/explorer_ux_m1_r2_3`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
- Reviewer & Challenger Handoffs:
  - `/home/pl/projects/ivory/.agents/reviewer_ux_m1_1/handoff.md`
  - `/home/pl/projects/ivory/.agents/reviewer_ux_m1_2/handoff.md`
  - `/home/pl/projects/ivory/.agents/challenger_ux_m1_1/handoff.md`
  - `/home/pl/projects/ivory/.agents/challenger_ux_m1_2/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Investigate and formulate the fix for secondary review findings from Iteration 1:
1. Reviewer 2 Finding 2: In `crates/xl1200-emu/src/life_support/mod.rs` (lines 316–328), `slot::RESET_REQUEST` is not acknowledged (cleared to 0) if `self.kernel_rom_words` is empty, causing guest CPU wait hangs when no kernel is provided.
   Check canonical Sun-UX sources (`genera-original/sun/sun-ux-support/src/ivory_life.c:238-245`) and verify whether `reset_request` must be cleared unconditionally on `BootReset` and `DevicePROMReset`.
2. CLI Clap arguments in `crates/xl1200-emu/src/main.rs`:
   Add `alias = "step-count"` to the `--steps` option so both `--steps 10` and `--step-count 10` work seamlessly.
3. Clean up the test suite:
   Ensure `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping` in `e2e_fep_tests.rs` steps directly from the reset vector without manual PC override `dbg.cpu.state.pc = ...`.
   Ensure `ux1200_m1_challenger_tests.rs` passes cleanly.

## Output
Write report to `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_3/secondary_fixes_report.md` and `handoff.md`.
Send message to orchestrator parent when complete.
