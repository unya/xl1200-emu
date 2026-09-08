# Task Assignment: Milestone 3 Worker (Autoboot Cold Load Command Execution)

## Role & Objectives
You are `teamwork_preview_worker` assigned to `.agents/worker_ux_m3`.
Your mission is to implement Milestone 3 (Autoboot Cold Load Command Execution) according to the specifications and architecture provided by the 3 Explorers.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3 & Phase 2 Priority)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md` (Features 10, 11, 12, Milestone 3)
3. Explorer 1 Report (Spec Mining): `/home/pl/projects/ivory/.agents/explorer_ux_m3_1/spec_report.md` and `handoff.md`
4. Explorer 2 Report (Life Support Architecture): `/home/pl/projects/ivory/.agents/explorer_ux_m3_2/cold_load_architecture_report.md` and `handoff.md`
5. Explorer 3 Report (Test Suite Design): `/home/pl/projects/ivory/.agents/explorer_ux_m3_3/autoboot_test_design_report.md` and `handoff.md`

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Write Ownership
You own the following files:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`

## Implementation Tasks

### Task 1: Extend `crates/xl1200-emu/src/life_support/cold_load.rs`
1. **Display Packet Decoding (`DisplayPacket`)**:
   - Support all canonical Cold Load display opcodes:
     - `clsoDrawChar` (0): character code in `<7:0>`, advance cursor.
     - `clsoSetCursorpos` (1): `<23:12>` = Y, `<11:0>` = X. Handle adaptive pixel vs character cell coordinates.
     - `clsoClearRestOfLine` (2): clear from cursor X to line end.
     - `clsoClearRestOfWindow` (3): clear window below cursor Y, reset run lights, clear rest of line.
     - `clsoDisplayLozengedString` (4): count in `<23:0>` of lozenged chars.
     - `clsoLozengedChar` (5): character glyph in `<7:0>`.
     - `clsoBeep` (10 / `0012L`): beep alert.
     - `clsoSelect` (11 / `0013L`) and `clsoDeselect` (12 / `0014L`).
   - Add `OutputAccumulator` / stream transcript capturing output text across grid scrolls to maintain full command transcript history.
2. **Keyboard Packet Construction & Character Translation**:
   - `clsoInputChar` (0200L / `0x80`): packet format `((clsoInputChar as u32) << 24) | ((modifiers as u32) << 12) | (char_code as u32)`.
   - `ASCIItoLispM` translation table:
     - `\n` -> `SK_Return` (0215 octal = 141)
     - `\r` -> `SK_Line` (0212 octal = 138)
     - DEL (127 / 0x7F) -> `SK_Rubout` (0207 octal = 135)
     - `\b` (8) -> `SK_Backspace` (0210 octal = 136)
     - `\t` (9) -> `SK_Tab` (0211 octal = 137)
     - `\f` (12) -> `SK_Page` (0214 octal = 140)
     - ESC (27) -> `SK_Escape` (0237 octal = 159)
   - Add method `send_cold_load_string(s)` and `send_cold_load_key_with_modifiers(char_code, modifiers)`.
3. **Flow Control & Prompt Readiness**:
   - Add `can_inject_input(&self, bus: &SystemBus)` checking:
     - `fep_status == RunningFEPStatus` (0)
     - `!fep_busy` (bit 9 of `fepstat` is 0)
     - `!fep_error` (bit 10 of `fepstat` is 0)
     - `keyboard_queue` has space (`queue_space > 0`)
   - Add `is_prompt_ready(&self, bus: &SystemBus) -> bool`.
4. **Autoboot Scripted Runner (`AutobootRunner`)**:
   - Add a scripted command execution harness that can inject a command string (e.g. `"Show Status\r"`), step the emulator while processing display output packets, detect the `"FEP> "` prompt or command completion, and capture the output string response.

### Task 2: Implement `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`
Implement the 29 automated tests specified in Explorer 3's design report:
- Category 1: Display Output Queue Decoding (8 tests)
- Category 2: Keyboard Input Queue Injection & Translation (5 tests)
- Category 3: Flow Control Gating State Machine (4 tests)
- Category 4: Automated Command Runner & Prompt Detection (6 tests)
- Category 5: Authentic Solstice Firmware Progression (3 tests)
- Category 6: Anti-Cheating & Integrity Invariants Audit (3 tests)

### Task 3: Verification Commands
Run and document in your handoff report:
1. `nix develop --command cargo test --test ux1200_autoboot_tests`
2. `nix develop --command cargo test --test ux1200_diagnostic_tests`
3. `nix develop --command cargo test --test e2e_fep_tests`
4. `nix develop --command cargo test --test ux1200_m2_challenger_tests`
5. `nix develop --command cargo test --test ux1200_m2_contention_signal_challenger_tests`
6. `./scripts/test_1gb.sh`
7. `nix develop --command cargo clippy --test ux1200_autoboot_tests`

Commit your changes using `jj commit -m "..." --no-pager`, write your handoff report to `.agents/worker_ux_m3/handoff.md`, and report back via `send_message`.

## 2026-09-08T13:16:22Z
You are teamwork_preview_worker assigned to .agents/worker_ux_m3.
Read /home/pl/projects/ivory/.agents/worker_ux_m3/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (R3 & Phase 2 Priority).
Project plan: /home/pl/projects/ivory/PROJECT.md (Milestone 3).
Explorer reports:
- /home/pl/projects/ivory/.agents/explorer_ux_m3_1/spec_report.md & handoff.md
- /home/pl/projects/ivory/.agents/explorer_ux_m3_2/cold_load_architecture_report.md & handoff.md
- /home/pl/projects/ivory/.agents/explorer_ux_m3_3/autoboot_test_design_report.md & handoff.md

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement Milestone 3:
1. Extend crates/xl1200-emu/src/life_support/cold_load.rs:
   - Full display packet decoding (opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12) with OutputAccumulator.
   - Keyboard packet construction (clsoInputChar 0200L, modifiers) and ASCIItoLispM translation.
   - Flow control gating (fep_status == RunningFEPStatus && !fep_busy && !fep_error) and AutobootRunner.
2. Implement crates/xl1200-emu/tests/ux1200_autoboot_tests.rs with comprehensive test suite (29 tests across 6 categories).
3. Verify with cargo test --test ux1200_autoboot_tests, ./scripts/test_1gb.sh, and cargo clippy.
Commit via jj commit -m "..." --no-pager, write handoff to /home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md, and report back via send_message.

