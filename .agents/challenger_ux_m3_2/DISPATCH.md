# Task Assignment: Milestone 3 Challenger 2

## Role & Objectives
You are `teamwork_preview_challenger` assigned to `.agents/challenger_ux_m3_2`.
Adversarially challenge flow control gating truth tables, signal timing, and authentic firmware progression.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R3)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md`
4. Codebase: `crates/xl1200-emu/src/life_support/cold_load.rs` and `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`

## Stress Test Mission
1. Flow Control Exhaustive Truth Table: Test all combinations of `fep_status` (0, 1, 255), `fep_busy` (0, 1), `fep_error` (0, 1), and `queue_space` (0, >0), asserting that keystroke injection strictly succeeds only when all conditions are satisfied.
2. Signal Synchronization: Verify `assert_input_signal` asserts bit 0 in `host_to_guest_signals` on keystroke delivery and clears when queue is emptied.
3. Authentic Firmware Stepping: Step authentic `solstice-device.prom` + `IFEP-Kernel` binaries, verifying genuine instruction execution and state transitions.
4. Full Regression: Run `./scripts/test_1gb.sh`.


## 2026-09-08T13:28:14Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m3_2.
Read /home/pl/projects/ivory/.agents/challenger_ux_m3_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md.
Stress-test Milestone 3:
- Exhaustive flow control truth table (fep_status, busy, error, space).
- Signal assertion and clearing timing on keystroke delivery.
- Authentic firmware stepping through Cold Load initialization.
- Run ./scripts/test_1gb.sh.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
