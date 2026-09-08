# Task Assignment: Milestone 2 Iteration 2 Challenger 2

## Role & Objectives
You are `teamwork_preview_challenger` assigned to `.agents/challenger_ux_m2_r2_2`.
Adversarially challenge the entire diagnostic and signal synchronization suite.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m2_r2/handoff.md`
4. Test Suites: `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`, `crates/xl1200-emu/tests/ux1200_m2_challenger_tests.rs`, `crates/xl1200-emu/tests/ux1200_m2_contention_signal_challenger_tests.rs`

## Stress Test Mission
1. Verify that `test_vme_slave_trigger_area_and_cpu_wait_unblocking` truthfully tests wait state entry and signal unblocking.
2. Run all challenger suites (`ux1200_m2_challenger_tests` and `ux1200_m2_contention_signal_challenger_tests`).
3. Run workspace tests under memory limit (`./scripts/test_1gb.sh`).

Run commands, determine verdict (`APPROVE` / `REQUEST_CHANGES`), write report to `handoff.md`, and report back via `send_message`.

## 2026-09-08T12:38:00Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m2_r2_2.
Read /home/pl/projects/ivory/.agents/challenger_ux_m2_r2_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m2_r2/handoff.md.
Stress-test Milestone 2 Iteration 2:
- Verify signal unblocking in test_vme_slave_trigger_area_and_cpu_wait_unblocking.
- Run ux1200_m2_challenger_tests, ux1200_m2_contention_signal_challenger_tests, and ./scripts/test_1gb.sh.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.

