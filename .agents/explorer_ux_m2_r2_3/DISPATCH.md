# Task Assignment: Milestone 2 Iteration 2 Explorer 3 (VME Slave Trigger Area & Signal Synchronization Fidelity)

## Role & Objectives
You are `teamwork_preview_explorer` assigned to `.agents/explorer_ux_m2_r2_3`.
You are investigating Reviewer 1's Finding 3 regarding `test_vme_slave_trigger_area_and_cpu_wait_unblocking` in `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Reviewer 1 Handoff: `/home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md`
4. Challenger 2 Handoff: `/home/pl/projects/ivory/.agents/challenger_ux_m2_2/handoff.md`
5. Sun-UX Ground Truth: `genera-original/sun/sun-ux-support/src/life.h` (slave trigger definitions)
6. Emulator Source: `crates/xl1200-emu/src/cpu.rs` (`CoprocessorRegisterWaitForEvent`), `crates/xl1200-emu/src/bus.rs`

## Investigation Scope
1. Reviewer 1 observed that in `test_vme_slave_trigger_area_and_cpu_wait_unblocking`:
   ```rust
   let trigger_addr = Address(0o001011000 + (vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS as u32));
   bus.write_word(trigger_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0));
   ```
   `0o001011000 + 64` is ordinary communication area RAM, not the VME slave trigger area (`offset 0x000FFF00`), and that CPU wait unblocking is driven by `slot::HOST_TO_GUEST_SIGNALS`.
2. How do `life.h`, `test.c`, and `cpu.rs` handle slave triggers and coprocessor wait/signal events?
3. What is the authentic relationship between VME slave trigger register writes on the Sun host vs Ivory CPU interrupt/wait unblocking?
4. Provide concrete recommendations for how `test_vme_slave_trigger_area_and_cpu_wait_unblocking` should be updated to truthfully assert emulator signal/wait mechanics, removing dead code and clarifying VME slave trigger documentation.

## Constraints
- Do NOT implement or modify Rust source code.
- Write your analysis and concrete recommendations to `remediation_trigger_report.md` and `handoff.md` in your working directory `.agents/explorer_ux_m2_r2_3/`.
- Report back via `send_message` to parent.

## 2026-09-08T12:28:45Z
<USER_REQUEST>
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m2_r2_3.
Read /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_3/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Reviewer 1 report: /home/pl/projects/ivory/.agents/reviewer_ux_m2_1/handoff.md.
Challenger 2 report: /home/pl/projects/ivory/.agents/challenger_ux_m2_2/handoff.md.
Sun-UX ground truth: genera-original/sun/sun-ux-support/src/life.h and cpu.rs (CoprocessorRegisterWaitForEvent).
Investigate test_vme_slave_trigger_area_and_cpu_wait_unblocking, remove dead writes to RAM, and recommend accurate documentation/assertions for VME trigger and signal unblocking.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_3/remediation_trigger_report.md and handoff.md.
Report back via send_message.
</USER_REQUEST>
