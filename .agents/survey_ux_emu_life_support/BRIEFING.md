# BRIEFING — 2026-09-08T11:11:00Z

## Mission
Investigate current life-support and cold load console infrastructure in xl1200-emu for UX1200 coprocessor boot and synthesize findings for implementation.

## 🔒 My Identity
- Archetype: explorer
- Roles: survey, synthesis
- Working directory: /home/pl/projects/ivory/.agents/survey_ux_emu_life_support
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: UX1200 Coprocessor Boot & Life Support Survey

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Anti-cheating & ground-truth principle: No synthetic guest code or mock bootloaders
- Output report in /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md
- Produce handoff.md and send_message to parent (bf391ea3-ffb9-4ec1-8b42-2478354ff5d2)

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T11:11:00Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/life_support/` (`mod.rs`, `comm_area.rs`, `cold_load.rs`, `queue.rs`, `console.rs`, `disk.rs`, `host_file.rs`, `network.rs`, `scsi.rs`, `command.rs`)
  - `crates/xl1200-emu/src/cpu.rs` (reset vector, coprocessor read/write opcodes 0o170/0o171)
  - `crates/xl1200-emu/src/main.rs` (CLI flags, life support runner, command injection, GUI/headless)
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs` (19 integration tests)
  - `genera-original/sun/sun-ux-support/src/` (`boot.c`, `test.c`, `autoboot.c`, `cold_x.c`, `ivory_life.c`, `embed.h`, `fepfs.c`, `symbolics_characters.h`)
  - `docs/reference/ux1200-hardware-memory-map.md`, `docs/DEVELOPER_GUIDE.md`, `AGENTS.md`
- **Key findings**:
  - Dynamic PROM size gap: `solstice-device.prom` has 18,464 words; hardcoding 17,120 clobbers upper 1,344 words.
  - `device_prom_reset_request_count`: Slot 328 in `EmbCommArea` required for SunOS diagnostic & boot progression.
  - Word 64 reset vector in `solstice-device.prom` (`0x00f88e40`) links to Solstice table in `IFEP-Kernel` at offset 36,416 (`0x8e40`).
  - Cold load console drawing opcodes & character translation table documented.
  - CLI `--ux1200` defaults to MacIvory PROM; needs defaulting to `solstice-device.prom`.
- **Unexplored areas**:
  - None within the assigned survey scope.

## Key Decisions Made
- Survey completed. Produced detailed exploration report and 5-component handoff.

## Artifact Index
- /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md — Detailed survey report
- /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/handoff.md — Handoff report
