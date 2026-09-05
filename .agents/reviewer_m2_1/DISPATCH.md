# Task Assignment: Milestone 2 Reviewer 1 — WD33C93A SCSI Interface & State Machine Conformance

## Identity
- Role: Code & Interface Reviewer
- Working Directory: `/home/pl/projects/ivory/.agents/reviewer_m2_1/`
- Target Report: `/home/pl/projects/ivory/.agents/reviewer_m2_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/reviewer_m2_1/handoff.md`

## Objectives
Review the newly implemented `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
1. Review register address mapping: SASR (`0x00884001`), SCMD (`0x00880600`), DMA (`0x0088a0e8`), INT ACK (`0x0088ff86`).
2. Review ASR status bits (`INT`, `LST`, `BSY`, `CIP`, `DBR`) and software reset state machine.
3. Verify that reading SCSI status register (`0x18`) via SCMD clears `ASR.INT` and deasserts the motherboard interrupt line.
4. Review CDB handling (`TUR`, `INQUIRY`, `READ(6)` with count 0 = 256 sectors, `READ(10)`).
5. Verify 1280-byte sector DMA unpacking into 320 32-bit big-endian words in guest RAM.
6. Run verification tests:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
7. State explicit verdict: `APPROVE` or `REQUEST_CHANGES` with concrete rationale in `handoff.md`.

## 2026-09-05T20:43:03Z
You are Milestone 2 Reviewer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/reviewer_m2_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m2/handoff.md`.
Review `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
1. SASR (0x00884001), SCMD (0x00880600), DMA (0x0088a0e8), INT ACK (0x0088ff86).
2. ASR status bits and software reset state machine.
3. Reading register 0x18 clears ASR.INT and deasserts interrupt line.
4. CDB handling (TUR, INQUIRY, READ(6) count 0 = 256 sectors, READ(10)).
5. 1280-byte sector DMA unpacking into 320 32-bit big-endian words in guest RAM.
6. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
Write your report to `/home/pl/projects/ivory/.agents/reviewer_m2_1/report.md` and handoff to `/home/pl/projects/ivory/.agents/reviewer_m2_1/handoff.md` with explicit verdict: APPROVE or REQUEST_CHANGES.
When done, message your parent with your summary.
