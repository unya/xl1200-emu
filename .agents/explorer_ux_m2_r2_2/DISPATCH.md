# Task Assignment: Milestone 2 Iteration 2 Explorer 2 (Contention Buffer Memory Fidelity)

## Role & Objectives
You are `teamwork_preview_explorer` assigned to `.agents/explorer_ux_m2_r2_2`.
You are investigating Reviewer 1's Finding 2 (INTEGRITY VIOLATION / Facade Finding) regarding `test_vme_contention_buffer_concurrent_handshake` in `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
4. Reviewer 1 Handoff: `/home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md`
5. Challenger 1 Handoff & Test: `/home/pl/projects/ivory/.agents/challenger_ux_m2_1/handoff.md`, `crates/xl1200-emu/tests/ux1200_m2_contention_signal_challenger_tests.rs:211-269`
6. Sun-UX Ground Truth: `genera-original/sun/sun-ux-support/src/life.h` and `genera-original/sun/sun-ux-support/src/test.c` (`ContentionTest`)

## Investigation Scope
1. In Sun-UX `life.h`, how is `struct contention_buffer` defined? What are the fields (`host_flag`, `guest_flag`, `share_0..3`) and their offsets within `fep_buffer_start`?
2. How does `test.c` execute `ContentionTest`?
3. Reviewer 1 observed that `ux1200_diagnostic_tests.rs:797-805` used isolated heap `Arc<AtomicU32>` rather than accessing `fep_buffer_start` via `SystemBus`.
4. How did Challenger 1 model direct bus contention in `challenge_contention_direct_bus_ram_multi_threaded` using `Arc<Mutex<SystemBus>>`?
5. Formulate a concrete recommendation for how the worker should implement `test_vme_contention_buffer_concurrent_handshake` so it directly tests `struct contention_buffer` at `fep_buffer_start` on `SystemBus`, eliminating the disconnected heap atomics facade.

## Constraints
- Do NOT implement or modify Rust source code.
- Write your analysis and concrete code recommendations to `remediation_memory_report.md` and `handoff.md` in your working directory `.agents/explorer_ux_m2_r2_2/`.
- Report back via `send_message` to parent.

## 2026-09-08T12:28:45Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m2_r2_2.
Read /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Reviewer 1 report: /home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md.
Challenger 1 report & test: /home/pl/projects/ivory/.agents/challenger_ux_m2_1/handoff.md and crates/xl1200-emu/tests/ux1200_m2_contention_signal_challenger_tests.rs:211-269.
Sun-UX ground truth: genera-original/sun/sun-ux-support/src/life.h (struct contention_buffer) and test.c (ContentionTest).
Investigate how to directly model and test struct contention_buffer at fep_buffer_start using SystemBus, eliminating the decoupled heap Arc<AtomicU32> facade.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_2/remediation_memory_report.md and handoff.md.
Report back via send_message.
