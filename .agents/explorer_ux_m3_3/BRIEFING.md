# BRIEFING — 2026-09-08T13:16:00Z

## Mission
Design comprehensive automated test suite for crates/xl1200-emu/tests/ux1200_autoboot_tests.rs covering packet decoding, keyboard translation, flow control, prompt detection, and resident FEP commands.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, test suite design, synthesis
- Working directory: /home/pl/projects/ivory/.agents/explorer_ux_m3_3
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 3 (Autoboot Cold Load Command Execution)

## 🔒 Key Constraints
- Read-only investigation — do NOT modify source code outside of .agents/explorer_ux_m3_3/
- Strictly comply with AGENTS.md § 6 anti-cheating invariants (strictly genuine execution, zero fake strings, zero synthetic guest bootloops)
- Produce structured test suite design report and handoff report

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T13:16:00Z

## Investigation State
- **Explored paths**:
  - `genera-original/sun/sun-ux-support/src/autoboot.c`
  - `genera-original/sun/sun-ux-support/src/cold_x.c`
  - `genera-original/sun/sun-ux-support/src/symbolics_characters.h`
  - `genera-original/sun/sun-ux-support/src/embed.h`
  - `genera-original/sun/sun-ux-support/src/embinit.c`
  - `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/src/life_support/comm_area.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/life_support/queue.rs`
  - `crates/xl1200-emu/src/gui/terminal.rs`
- **Key findings**:
  - Cold load display opcodes in `<31:24>`: `clsoDrawChar` (0000L), `clsoSetCursorpos` (0001L), `clsoClearRestOfLine` (0002L), `clsoClearRestOfWindow` (0003L), `clsoLozengedChar` (0005L), `clsoBeep` (0012L).
  - Keyboard injection uses `clsoInputChar` (0200L / `0x80`) in `<31:24>` with `ASCIItoLispM` translation table (`\n` -> `SK_Return` 0215, `\r` -> `SK_Line` 0212, `0x7f` -> `SK_Rubout` 0207). Note discrepancy in `cold_load.rs` where `\x7f` was mapped to `0o177` instead of `0o207`, and `\n`/`\r` were inverted relative to Unix C conventions.
  - Queue capacities: 100 words for keyboard input queue, 50 words for display output queue (`ColdLoadInputQueueSize` / `ColdLoadOutputQueueSize`).
  - Flow control condition from `autoboot.c:82-85`: `fep_status == RunningFEPStatus && EmbQueueSpace(keyboard_input_queue) && !fep_error && !fep_busy`.
  - Prompt detection: `terminal.has_prompt("FEP> ")` against screen grid without synthetic mock strings.
  - Authentic firmware stepping with `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words).
- **Unexplored areas**: None for M3 test design.

## Key Decisions Made
- Designed a 6-section test suite containing 29 automated tests for `ux1200_autoboot_tests.rs`.
- Specified an `AutobootRunner` test harness modeled directly on `autoboot.c:manage_autoboot_input()`.
- Built strict anti-cheating audit invariants in Section 6 compliant with AGENTS.md § 6.

## Artifact Index
- `.agents/explorer_ux_m3_3/autoboot_test_design_report.md` — Detailed test suite architecture, test case inventory, and assertion specifications.
- `.agents/explorer_ux_m3_3/handoff.md` — 5-component self-contained handoff report for the worker/implementer.
