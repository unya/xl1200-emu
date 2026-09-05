# Task Assignment: Remediation Explorer 1 — Nested Return Continuation & ValueDisposition

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Reviewer 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m1_2/handoff.md`
- Challenger 1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/handoff.md`
- Challenger 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`
- Adversarial Tests: `/home/pl/projects/ivory/crates/xl1200-emu/tests/m1_adversarial_tests.rs`

## Objectives
1. Read the failure reports from Reviewer 2, Challenger 1, and Challenger 2.
2. Investigate the nested call return continuation bug in `crates/xl1200-emu/src/cpu.rs` (lines 936–945 and 969–978).
   - Why did `RETURN_SINGLE` and `RETURN_MULTIPLE` prioritize `reg::CONTINUATION` over `ret_cont` (`bus.read_word(self.state.fp)`)?
   - How should `ret_cont` be read and applied so that nested returns (depth >= 2) return to the caller's caller without entering an infinite loop?
3. Investigate `ValueDisposition`:
   - When `val_disp == 0` (`ValueDisposition::Effect`), verify how the return value should be discarded instead of pushed to TOS.
4. Run:
   - `nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests`
5. Formulate a precise, line-by-line remediation strategy for Worker M1 to fix these issues and pass all adversarial tests.
6. Write report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_1/remediation_report.md` and handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_1/handoff.md`.
