# BRIEFING — 2026-09-05T20:30:33Z

## Mission
Plan the Merlin ESDI controller stub (0x0088c0e8), Merlin I-Bus CSR (0x00880036), bus interconnect architecture routing Zone 31 physical addresses at base 0x00880000, and M2 integration testing.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/explorer_m2_3
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 2 (M2)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement production source code
- Adhere strictly to AGENTS.md and ground truth principles (no synthetic guest code)
- Do not modify source code directly; write findings and architectural designs to report.md, handoff.md, progress.md

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T20:30:33Z

## Investigation State
- **Explored paths**: `ORIGINAL_REQUEST.md`, `PROJECT.md`, `survey_rom_explorer/report.md`, `standalone_harness/mod.rs`, `bus.rs`, `cpu.rs`, `standalone_tier*.rs`, `paging-system.md`, `fep320-disassembly.md`.
- **Key findings**:
  - Zone 31 VMA (`0xF888_0000`) translates directly to PMA (`0x0088_0000`). Address normalization ensures transparent access.
  - Merlin ESDI CSR (`0x0088c0e8`): Clean stub returning `0x0000_0001` (Ready=1, Busy=0, Fault=0) prevents FEP 3.30 probe hang/halt.
  - Merlin I-Bus CSR (`0x00880036`): Mode bits track 100MHz clock (`0x0002`) and parity enable (`0x0001`).
  - `HardwareManager` uses interior mutability (`RefCell`) so `SystemBus::read_word(&self)` maintains signature with zero regressions.
- **Unexplored areas**: none for M2 scope; ready for synthesis and reporting.

## Key Decisions Made
- Designed `HardwareManager` with `RefCell` wrappers for `scsi`, `esdi`, `ibus` to preserve `bus.read_word(&self)` signature.
- Designed `normalize_pma` address translator mapping Zone 31 VMA to PMA.
- Planned 9 end-to-end integration tests in `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`.

## Artifact Index
- /home/pl/projects/ivory/.agents/explorer_m2_3/DISPATCH.md — Task assignment and instructions
- /home/pl/projects/ivory/.agents/explorer_m2_3/BRIEFING.md — Situational awareness
- /home/pl/projects/ivory/.agents/explorer_m2_3/progress.md — Liveness heartbeat and progress
- /home/pl/projects/ivory/.agents/explorer_m2_3/report.md — Comprehensive findings and recommendations
- /home/pl/projects/ivory/.agents/explorer_m2_3/handoff.md — 5-component handoff report
