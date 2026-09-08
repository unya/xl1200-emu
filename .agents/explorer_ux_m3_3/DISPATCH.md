# Task Assignment: Milestone 3 Explorer 3 (Autoboot Test Suite Design)

## Role & Objectives
You are `teamwork_preview_explorer` assigned to `.agents/explorer_ux_m3_3`.
Design the test strategy and test cases for `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs` covering Milestone 3 requirements.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3 & Phase 2 Priority)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Anti-Cheating & Integrity Invariants: `AGENTS.md` § 6 (strictly genuine execution, zero fake strings, zero synthetic guest bootloops)
4. Diagnostic Baseline: `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`

## Investigation Scope
1. **Scope of Test Suite (`ux1200_autoboot_tests.rs`)**:
   - What unit and integration tests are needed?
   - Test Display Output Queue decoding:
     - `clsoDrawChar` (ASCII character emission)
     - `clsoSetCursorpos` (cursor movement)
     - `clsoClearRestOfLine` and `clsoClearRestOfWindow`
     - `clsoLozengedChar` (status/mode flags)
     - `clsoBeep`
   - Test Keyboard Input Queue injection & character translation:
     - Normal ASCII characters
     - `ASCIItoLispM` translations (`\n` -> `SK_Return`, `\r` -> `SK_Line`, DEL -> `SK_Rubout`, Tab, Esc)
     - Queue wrap-around and full queue backpressure
   - Test Flow Control Gating:
     - Gated when `fep_status == HaltedFEPStatus` or `fep_busy == true` or `fep_error == true`
     - Allowed when `fep_status == RunningFEPStatus && !fep_busy && !fep_error`
   - Test Automated Command Runner:
     - Scripted runner executing FEP commands (`Show Status`, `Help`, `Hello`)
     - Verifying prompt detection (`FEP> `) and response parsing
   - Test Authentic Firmware Progression:
     - Stepping authentic `solstice-device.prom` + `IFEP-Kernel` firmware into Cold Load initialization
2. **Anti-Cheating Compliance**:
   - Ensure tests never inject fake strings into buffers to simulate FEP command execution.
   - Design tests that verify genuine queue mechanics, pointer tracking (`put`/`take`), signal assertions, and real state transitions.

## Output
Write your test suite design, test function list, and assertion criteria to `autoboot_test_design_report.md` and `handoff.md` in `.agents/explorer_ux_m3_3/`.
Report back via `send_message`.

## 2026-09-08T13:11:20Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m3_3.
Read /home/pl/projects/ivory/.agents/explorer_ux_m3_3/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (R3 & Phase 2 Priority).
Project plan: /home/pl/projects/ivory/PROJECT.md.
Design comprehensive automated test suite for crates/xl1200-emu/tests/ux1200_autoboot_tests.rs covering packet decoding, keyboard translation, flow control, prompt detection, and resident FEP commands.
Strictly comply with AGENTS.md § 6 anti-cheating invariants.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m3_3/autoboot_test_design_report.md and handoff.md.
Report back via send_message.
