# Task Assignment: Remediation Explorer 2 — MacIvory Cycle 116 Halt Diagnosis

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Reviewer 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m1_2/handoff.md`
- Challenger 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`

## Objectives
1. Investigate the failure when running:
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   which halts at Cycle 116 with `Error: CPU is halted` at `PC=0o0777435553:even`.
2. Trace instructions from Cycle 100 to 120 in MacIvory mode.
   - What function is executing? Is it inside `Device-PROM`?
   - Why does it reach `op::HALT` (`0o057`) at Cycle 116?
   - Did an earlier branch (e.g. at Cycle 102 `TypeMember1`, `Setup1DArray`, or `BranchTrue/False`) branch incorrectly due to an opcode bug or memory mapping?
   - Is it expecting a coprocessor register, life-support handshake, or RAM mapping at that point?
3. Formulate a clear, actionable diagnosis and fix recommendation.
4. Write report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2/remediation_report.md` and handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2/handoff.md`.
