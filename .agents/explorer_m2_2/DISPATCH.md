# Task Assignment: Milestone 2 Explorer 2 — SCSI CDB Engine & 1280-Byte DMA Block Transfer

## Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m2_2/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m2_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m2_2/handoff.md`

## Objectives
Plan the SCSI CDB execution engine, 1280-byte sector reads, and DMA transfer subsystem for `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
1. SCSI Command Execution:
   - Command `0x08` (`Select-with-ATN-and-Transfer`) to Command Register (`0x19`).
   - Parsing CDB registers `0x03`–`0x0E`:
     - `TEST UNIT READY` (0x00): Returns Good status (0x00).
     - `INQUIRY` (0x12): Returns standard SCSI inquiry data ("SYMBOLIC", "XL1200 DISK", rev "0001").
     - `READ(6)` (0x08): LBA in bytes 1–3, transfer length in byte 4.
     - `READ(10)` (0x28): LBA in bytes 2–5, transfer length in bytes 7–8.
2. Sector Reading & Virtual Disk Interface:
   - Attach virtual disk image (`std::fs::File` or byte buffer created via `ivory-disk`).
   - Sector unit: exactly 1,280 bytes (256 Ivory words = 320 32-bit words).
   - LBA to byte offset: $\text{offset} = \text{LBA} \times 1280$.
3. Merlin SCSI DMA Controller:
   - Register at `0x0088a0e8` (`0o0042120350`): DMA buffer address and byte count.
   - Transfer logic: Copies 1280-byte sector data directly into guest physical memory (or FIFO data register `SCMD`) and asserts command completion interrupt.
4. Provide exact Rust algorithms, memory transfer flows, and recommendations for the Worker. Do NOT implement source code yourself.

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`
- `crates/xl1200-emu/tests/standalone_harness/mod.rs` (reference model!)

## Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Explorer only: analyze and recommend; do not modify source code.

## 2026-09-05T20:30:33Z
You are Milestone 2 Explorer 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m2_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`.
Plan the SCSI CDB command processing (TEST UNIT READY 0x00, INQUIRY 0x12, READ(6) 0x08, READ(10) 0x28), 1280-byte sector reading from virtual disk images via `ivory-disk`, and Merlin SCSI DMA controller (0x0088a0e8) memory transfer into guest RAM.
Check `crates/xl1200-emu/tests/standalone_harness/mod.rs` as a reference model.
Write your full findings and recommendations to `/home/pl/projects/ivory/.agents/explorer_m2_2/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/explorer_m2_2/handoff.md` and keep `/home/pl/projects/ivory/.agents/explorer_m2_2/progress.md` updated.
When done, message your parent with your summary.
