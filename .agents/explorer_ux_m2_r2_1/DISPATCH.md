# Task Assignment: Milestone 2 Iteration 2 Explorer 1 (Thread Synchronization & Flakiness Remediation)

## Role & Objectives
You are `teamwork_preview_explorer` assigned to `.agents/explorer_ux_m2_r2_1`.
You are investigating the flakiness and race condition defect in `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs::test_vme_contention_buffer_concurrent_handshake`.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
4. Reviewer 1 Handoff (REQUEST_CHANGES): `/home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md`
5. Challenger 1 Handoff (APPROVE): `/home/pl/projects/ivory/.agents/challenger_ux_m2_1/handoff.md`
6. Diagnostic Tests: `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`

## Investigation Scope
1. Analyze why `test_vme_contention_buffer_concurrent_handshake` panics with `Guest must have executed contention passes`.
2. Inspect the host and guest thread loops (lines 813-874).
3. Design a deterministic synchronization mechanism (e.g. host waits for guest to complete a target number of passes, or bidirectional lockstep handshake via flags) that guarantees the guest executes passes before host termination, preventing thread starvation.
4. Verify that the proposed solution eliminates flakiness under `./scripts/test_1gb.sh` and stress loops.

## Constraints
- Do NOT implement or modify Rust source code.
- Write your analysis and concrete code recommendations to `remediation_sync_report.md` and `handoff.md` in your working directory `.agents/explorer_ux_m2_r2_1/`.
- Report back via `send_message` to parent.

## 2026-09-08T12:28:45Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m2_r2_1.
Read /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Gate failure & Reviewer 1 report: /home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md and /home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md.
Investigate why test_vme_contention_buffer_concurrent_handshake panics with "Guest must have executed contention passes".
Design a deterministic synchronization mechanism that guarantees guest progression and eliminates flakiness under ./scripts/test_1gb.sh.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_1/remediation_sync_report.md and handoff.md.
Report back via send_message.
