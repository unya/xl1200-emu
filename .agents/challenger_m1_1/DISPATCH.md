# Task Assignment: Milestone 1 Challenger 1 — Adversarial Disk Formatting & Boundary Stress Testing

## Identity
- Role: Empirical Challenger / Adversarial Verifier
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m1_1/`
- Target Report: `/home/pl/projects/ivory/.agents/challenger_m1_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/challenger_m1_1/handoff.md`

## Objectives
Adversarially challenge `crates/ivory-disk`:
1. Test boundary conditions and malformed inputs:
   - Formatting with invalid sector sizes (e.g. 256, 1024, 2048, 0).
   - Filenames exceeding 32 characters or extensions exceeding 4 characters.
   - Out-of-bounds DPN seeks and zero-length files.
   - Corrupting `"LABL"` magic, block `"FEPF"` magic, and checkwords (`0x555C0F55`, `0xAA9DF8AA`).
   - Verifying that `DiskVerifier` catches and flags each corruption with precise errors.
2. Run empirical stress tests and benchmark formatting/verification.
3. State explicit verdict: `CONFIRMED` or `DISPROVED` with empirical proof in `handoff.md`.

## 2026-09-05T20:26:26Z
You are Milestone 1 Challenger 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/challenger_m1_1/DISPATCH.md`

Adversarially challenge `crates/ivory-disk` with boundary conditions and corrupt inputs (invalid sector sizes, oversized names, out-of-bounds DPN seeks, corrupted LABL and FEPF magics, corrupted checkwords).
Verify that DiskVerifier accurately detects and flags every corruption.
Write your empirical test results to `/home/pl/projects/ivory/.agents/challenger_m1_1/report.md`.
Write your handoff to `/home/pl/projects/ivory/.agents/challenger_m1_1/handoff.md` with an explicit verdict: CONFIRMED or DISPROVED.
When done, message your parent with your summary.
