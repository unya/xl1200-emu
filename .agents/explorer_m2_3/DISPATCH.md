# Task Assignment: Milestone 2 Explorer 3 — Merlin ESDI Stub, Bus Interconnect & Integration

## Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m2_3/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m2_3/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m2_3/handoff.md`

## Objectives
Plan the Merlin ESDI stub, Merlin I-Bus CSR, and peripheral interconnect routing for Milestone 2:
1. Merlin ESDI Controller Stub (`crates/xl1200-emu/src/hw/esdi_stub.rs`):
   - Physical address: `0x0088c0e8` (`0o0042140350`).
   - Behavior: Returns ready/idle status (e.g. `0x0000_0001` or `0x0000_0000` depending on probe sequence) so FEP probing completes without hanging or crashing.
2. Merlin Motherboard I-Bus CSR:
   - Physical address: `0x00880036` (`0o0042000066`).
   - Behavior: Tracks bus mode bits (100MHz clock, parity check enable).
3. Bus Interconnect Architecture (`crates/xl1200-emu/src/hw/mod.rs` & `bus.rs`):
   - Design the `HardwareManager` struct routing physical addresses in Zone 31 (VMA=PMA) at base `0x00880000`:
     - `0x00884001`: WD33C93 SASR
     - `0x00880600`: WD33C93 SCMD
     - `0x0088a0e8`: Merlin SCSI DMA
     - `0x0088ff86`: Merlin Interrupt Ack
     - `0x00880036`: Merlin I-Bus CSR
     - `0x0088c0e8`: Merlin ESDI CSR
4. Integration Test Plan for Milestone 2:
   - Plan unit and integration tests asserting active SCSI register reads/writes, ASR polling, and block reads into guest memory.
5. Provide concrete implementation guidance and code structure for the Worker. Do NOT implement source code yourself.

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`
- `crates/xl1200-emu/tests/standalone_harness/mod.rs` (reference model!)

## Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Explorer only: analyze and recommend; do not modify source code.
- Write `report.md`, `handoff.md`, and update `progress.md`.

## 2026-09-05T20:30:33Z
User Request:
You are Milestone 2 Explorer 3 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m2_3/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`.
Plan the Merlin ESDI controller clean register stub (0x0088c0e8), Merlin I-Bus CSR (0x00880036), bus interconnect architecture routing Zone 31 physical addresses at base 0x00880000, and M2 integration testing.
Check `crates/xl1200-emu/tests/standalone_harness/mod.rs` as a reference model.
Write your full findings and recommendations to `/home/pl/projects/ivory/.agents/explorer_m2_3/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/explorer_m2_3/handoff.md` and keep `/home/pl/projects/ivory/.agents/explorer_m2_3/progress.md` updated.
When done, message your parent with your summary.
