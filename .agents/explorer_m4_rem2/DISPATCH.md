# Task Assignment: Milestone 4 Remediation Explorer 2 (Bus Addressing, RAM Transparency, & Storage Coherence)

## 2026-09-05T22:18:03Z

## Identity
- Role: Technical Explorer (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_rem2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md`
- Dead Ends Log (MUST NOT repeat failed approaches): `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DEAD_ENDS.md`
- FULL Forensic Audit Evidence & Challenger Reports:
  - Audit Report: `/home/pl/projects/ivory/.agents/auditor_m4_1_gen2/report.md`
  - Challenger 1 Report: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md` (Octal underflow, RAM boundary false positives, RAM desync)
  - Challenger 2 Report: `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/report.md` (SCSI READ(10) overflow, DMA routing gaps)

## Objectives
1. Investigate and specify complete architectural solutions for:
   - Octal literal underflow in `cpu.rs:256` and `bus.rs:83`: Replace `0o3700000000` (which evaluates to `0x1F00_0000`) with `Address::ZONE31_VMA_BASE` (`0xF800_0000`).
   - Heuristic false-positive Boot ROM remapping in `cpu.rs:258`: `(raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000` incorrectly captured RAM addresses at 512K boundaries (`0x0008_0000`, `0x0010_0000`). Formulate correct Boot ROM address recognition.
   - RAM cache coherence and unified storage in `bus.rs`: Fix dual-key storage desynchronization so that physical PMA writes (including WD33C93 DMA) are immediately visible to Zone 31 VMA reads without stale cache shadowing.
   - SCSI WD33C93 `READ(10)` integer overflow on boundary LBA (`start_lba + i` -> `start_lba.saturating_add(i)`).
   - DMA destination routing: Ensure DMA transfers targeting Zone 31 VMA or peripheral address windows are routed correctly.
2. Produce comprehensive technical blueprints for `crates/xl1200-emu/src/bus.rs`, `crates/xl1200-emu/src/cpu.rs`, and `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`.
3. Deliver report to `/home/pl/projects/ivory/.agents/explorer_m4_rem2/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_rem2/handoff.md`.
4. Send completion message to parent via `send_message`.
