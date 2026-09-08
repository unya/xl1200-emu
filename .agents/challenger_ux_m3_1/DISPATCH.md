# Task Assignment: Milestone 3 Challenger 1

## Role & Objectives
You are `teamwork_preview_challenger` assigned to `.agents/challenger_ux_m3_1`.
Adversarially stress-test Cold Load circular queue wrap-around, buffer boundaries, full queue backpressure, and rapid keystroke bursts.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R3)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md`
4. Implementation: `crates/xl1200-emu/src/life_support/cold_load.rs` and `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`

## Stress Test Mission
1. Circular Queue Stress: Hammer `keyboard_queue` and `display_queue` with 1,000+ operations verifying index wrapping, space calculations, boundary canary word preservation, and zero memory stomping.
2. Backpressure & Full Queue: Verify that when the queue fills up to capacity (size - 1), subsequent keystrokes return `InjectionStatus::QueueFull` without corrupting queue state.
3. Rapid Bursts & Rubout Sequences: Stress test `AutobootRunner` with long command strings, repeated rubouts (`\x7f`), and empty strings.
4. Full Regression: Run `./scripts/test_1gb.sh`.

Write your challenge report and verdict (`APPROVE` / `REQUEST_CHANGES`) to `handoff.md` and report back via `send_message`.

## 2026-09-08T13:28:14Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m3_1.
Read /home/pl/projects/ivory/.agents/challenger_ux_m3_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md.
Stress-test Milestone 3:
- Hammer keyboard_queue and display_queue with circular wrap-around and boundary tests.
- Test queue backpressure (QueueFull status).
- Stress test AutobootRunner with bursts and rubout editing sequences.
- Run ./scripts/test_1gb.sh.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.

