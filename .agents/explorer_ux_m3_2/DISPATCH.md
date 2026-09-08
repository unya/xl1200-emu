# Task Assignment: Milestone 3 Explorer 2 (Cold Load Life Support Architecture)

## Role & Objectives
You are `teamwork_preview_explorer` assigned to `.agents/explorer_ux_m3_2`.
Investigate the emulator's existing `crates/xl1200-emu/src/life_support/cold_load.rs` and `mod.rs` to design the necessary enhancements for Milestone 3.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3 & Phase 2 Priority)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Emulator Codebase:
   - `crates/xl1200-emu/src/life_support/cold_load.rs`
   - `crates/xl1200-emu/src/life_support/comm_area.rs`
   - `crates/xl1200-emu/src/life_support/mod.rs`
   - `crates/xl1200-emu/src/cpu.rs`

## Investigation Scope
1. **Existing `ColdLoadChannel` Implementation**:
   - How does `ColdLoadChannel` currently initialize display and keyboard queues in shared memory?
   - How does `process_display_word` handle drawing commands?
   - How does `send_char` write to `keyboard_queue`?
2. **Missing Opcodes & Enhancements**:
   - What opcodes are currently missing or incomplete? (`clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar`, `clsoBeep`).
   - How should output text be accumulated/captured for test inspection and prompt matching? (e.g. terminal buffer / string accumulator).
3. **Flow Control & Signal Synchronization**:
   - How does `LifeSupportManager::poll` interact with `ColdLoadChannel`?
   - How should flow control (`fep_status == RunningFEPStatus && !fep_busy && !fep_error`) be enforced when injecting keystrokes?
   - How should `ColdLoadInputSignal` and `ColdLoadOutputSignal` be triggered and acknowledged?

## Output
Write your analysis and proposed Rust interface designs to `cold_load_architecture_report.md` and `handoff.md` in `.agents/explorer_ux_m3_2/`.
Report back via `send_message`.

## 2026-09-08T13:11:20Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m3_2.
Read /home/pl/projects/ivory/.agents/explorer_ux_m3_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (R3 & Phase 2 Priority).
Project plan: /home/pl/projects/ivory/PROJECT.md.
Investigate crates/xl1200-emu/src/life_support/cold_load.rs and mod.rs.
Design enhancements for display queue packet decoding (opcodes 0, 1, 2, 3, 5, 10), keyboard queue injection with character translation, and flow control gating (fep_status == RunningFEPStatus && !fep_busy && !fep_error).
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m3_2/cold_load_architecture_report.md and handoff.md.
Report back via send_message.
