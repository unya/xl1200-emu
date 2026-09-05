# Task Assignment: Milestone 2 Challenger 1 — SCSI CDB Engine & Boundary Stress Testing

## Identity
- Role: Adversarial Verifier / Challenger
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m2_1/`
- Target Report: `/home/pl/projects/ivory/.agents/challenger_m2_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/challenger_m2_1/handoff.md`

## Objectives
Adversarially challenge and stress-test `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` and `crates/xl1200-emu/src/hw/esdi_stub.rs`:
1. Test boundary condition: `READ(6)` command with allocation length / sector count = 0 (SCSI standard defines count 0 as 256 sectors = 327,680 bytes). Verify no arithmetic underflow, buffer overrun, or panic occurs.
2. Test out-of-bounds LBA requests for `READ(6)` and `READ(10)` against virtual disk images of varying sizes.
3. Test unsupported SCSI opcode handling: verify status `0x22` (CHECK CONDITION) is returned without crashing the emulator.
4. Test rapid SASR register index switching, unaligned register reads, and INT ACK strobe behavior.
5. Create a standalone test file or executable harness if helpful, or run cargo tests.
6. Verify with:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
7. State explicit verdict: `CONFIRMED` or `DISPROVED` with empirical test evidence in `handoff.md`.
