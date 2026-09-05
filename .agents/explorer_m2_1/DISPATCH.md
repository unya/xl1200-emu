# Task Assignment: Milestone 2 Explorer 1 — WD33C93A SASR/SCMD Register Interface & State Machine

## Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m2_1/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m2_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m2_1/handoff.md`

## Objectives
Plan the Western Digital WD33C93A SCSI controller register interface and internal state machine in `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
1. Physical Register Mapping:
   - SASR (SCSI Address & Status Register) at physical PMA `0x00884001` (`0o0042040001`).
   - SCMD (SCSI Command & Data Register) at physical PMA `0x00880600` (`0o0042003000`).
   - Merlin Interrupt Acknowledge Register at `0x0088ff86` (`0o0042177606`).
2. SASR & SCMD State Machine:
   - Writing SASR selects internal register index `0x00`–`0x19`. Reading SASR returns Auxiliary Status Register (ASR: INT bit 7, LST bit 6, BSY bit 5, CIP bit 4, DBR bit 0).
   - Internal registers: Own ID (`0x00`), Control (`0x01`), Timeout Period (`0x02`), CDB Registers (`0x03`–`0x0E`), Target LUN (`0x0F`), Command Phase (`0x10`), Destination ID (`0x16`), SCSI Status (`0x18`), Command (`0x19`).
   - Software Reset: Command `0x00` written to register `0x19` asserts `ASR.INT` with SCSI Status `0x00` or `0x01`. Reading `0x18` clears `INT`.
   - Writing `0x0088ff86` clears the Merlin bus interrupt strobe.
3. Provide exact Rust struct definitions, state transitions, and implementation recommendations for the Worker. Do NOT implement source code yourself.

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
You are Milestone 2 Explorer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m2_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`.
Plan the Western Digital WD33C93A SCSI controller register interface (SASR 0x00884001, SCMD 0x00880600, INT ACK 0x0088ff86), ASR status register, software reset sequence, and internal register state machine in `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`.
Check `crates/xl1200-emu/tests/standalone_harness/mod.rs` as a reference model.
Write your full findings and recommendations to `/home/pl/projects/ivory/.agents/explorer_m2_1/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/explorer_m2_1/handoff.md` and keep `/home/pl/projects/ivory/.agents/explorer_m2_1/progress.md` updated.
When done, message your parent with your summary.
