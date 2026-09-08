# Task Assignment: Milestone 2 Iteration 2 Remediation Worker

## Role & Objectives
You are `teamwork_preview_worker` assigned to `.agents/worker_ux_m2_r2`.
Your mission is to implement the complete remediation for Milestone 2 findings reported by Reviewer 1.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
4. Reviewer 1 Report: `/home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md`
5. Explorer 1 Report (Synchronization): `/home/pl/projects/ivory/.agents/explorer_ux_m2_r2_1/handoff.md` and `remediation_sync_report.md`
6. Explorer 2 Report (Memory Fidelity): `/home/pl/projects/ivory/.agents/explorer_ux_m2_r2_2/handoff.md` and `remediation_memory_report.md`
7. Explorer 3 Report (Trigger & Signals): `/home/pl/projects/ivory/.agents/explorer_ux_m2_r2_3/handoff.md` and `remediation_trigger_report.md`

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Remediation Tasks

### Task 1: Update `crates/xl1200-emu/src/life_support/comm_area.rs`
1. Define `pub mod contention` containing word offsets matching Sun-UX `life.h` / `test.c` (lines 938-952):
   - `HOST_FLAG = 0`, `GUEST_FLAG = 1`
   - `GUEST_0 = 2`, `GUEST_1 = 3`, `GUEST_2 = 4`, `GUEST_3 = 5`
   - `SHARE_0 = 6`, `SHARE_1 = 7`, `SHARE_2 = 8`, `SHARE_3 = 9`
   - `HOST_0 = 10`, `HOST_1 = 11`, `HOST_2 = 12`, `HOST_3 = 13`
   - `SEEN_0 = 14`, `SEEN_1 = 15`, `SEEN_2 = 16`, `SEEN_3 = 17`
   - `GUEST_PASSES = 18`, `HOST_VALUES = 19`
   - `TOTAL_WORDS = 20`
2. Define `pub struct ContentionBuffer` with address resolution helpers against `fep_buffer_start`.
3. Fix comment typo at line 49 (`0xFFFC0` -> `0xFFF00`).

### Task 2: Fix `test_vme_contention_buffer_concurrent_handshake` in `ux1200_diagnostic_tests.rs`
1. Replace disconnected heap `Arc<AtomicU32>` with direct `SystemBus` memory operations on `fep_buffer_start` under `Arc<Mutex<SystemBus>>`, or an authentic memory structure bound to `fep_buffer_start`.
2. Implement bidirectional synchronization protocol so the host thread deterministically waits for `guest_passes >= 20` (or target passes) before asserting `host_flag = -1`, completely eliminating thread starvation flakiness.
3. Clean shutdown handshake where guest acknowledges shutdown before thread join.

### Task 3: Fix `test_vme_slave_trigger_area_and_cpu_wait_unblocking` in `ux1200_diagnostic_tests.rs`
1. Remove dead write to `trigger_addr` (`0o001011000 + 64`).
2. Accurately document the distinction between physical Sun-UX VME slave trigger MMIO (`0xFFF00` via VIC068 gate array) and emulator life-support signal synchronization via `HOST_TO_GUEST_SIGNALS` at `0o001011000`.
3. Strengthen assertions verifying `%coprocessor-write 0o1211` wait state, stepping without unblocking, and unblocking upon `HOST_TO_GUEST_SIGNALS` assertion.

### Task 4: Verification Commands
Run and document in your handoff:
1. `nix develop --command cargo test --test ux1200_diagnostic_tests`
2. `nix develop --command bash -c 'for i in {1..30}; do cargo test --test ux1200_diagnostic_tests -- --test-threads=4 || exit 1; done'`
3. `nix develop --command cargo test --test e2e_fep_tests`
4. `nix develop --command cargo test --test ux1200_m2_contention_signal_challenger_tests`
5. `nix develop --command cargo test --test ux1200_m2_challenger_tests`
6. `./scripts/test_1gb.sh`
7. `nix develop --command cargo clippy --test ux1200_diagnostic_tests`

Write your handoff report to `.agents/worker_ux_m2_r2/handoff.md` and report back via `send_message`.

## 2026-09-08T12:32:28Z
You are teamwork_preview_worker assigned to .agents/worker_ux_m2_r2.
Read /home/pl/projects/ivory/.agents/worker_ux_m2_r2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Gate failure: /home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md.
Reviewer 1 report: /home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md.
Explorer reports:
- /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_1/handoff.md & remediation_sync_report.md
- /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_2/handoff.md & remediation_memory_report.md
- /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_3/handoff.md & remediation_trigger_report.md

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement Milestone 2 Iteration 2 Remediation:
1. Add pub mod contention (20 word offsets) and ContentionBuffer helper to comm_area.rs, fix line 49 comment typo.
2. Refactor test_vme_contention_buffer_concurrent_handshake in ux1200_diagnostic_tests.rs to operate directly on SystemBus fep_buffer_start with bidirectional synchronization, eliminating thread starvation and facade atomics.
3. Clean up test_vme_slave_trigger_area_and_cpu_wait_unblocking in ux1200_diagnostic_tests.rs (remove dead writes to RAM, document VME slave trigger vs signal handling, verify wait state and unblocking).
4. Verify with cargo test --test ux1200_diagnostic_tests, 30-run stress loop, ./scripts/test_1gb.sh, cargo test --workspace, and cargo clippy.
Write handoff to /home/pl/projects/ivory/.agents/worker_ux_m2_r2/handoff.md and report back via send_message.

