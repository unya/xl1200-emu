# Task Assignment: Milestone 1 Challenger 2 — Kernel Packaging, Bootability & Roundtrip Integrity

## Identity
- Role: Empirical Challenger / Adversarial Verifier
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m1_2/`
- Target Report: `/home/pl/projects/ivory/.agents/challenger_m1_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/challenger_m1_2/handoff.md`

## Objectives
Adversarially challenge `crates/ivory-disk` kernel packaging and roundtrip operations:
1. Validate `KernelPackager`:
   - Test with truncated kernel binaries (< 245,095 bytes).
   - Test with corrupted `"IFEP promH"` header.
   - Test with modified cold-boot vector at word offset 36,443.
   - Verify that genuine `docs/reference/macivory/fep/IFEP-Kernel` packages into exactly 195 blocks.
2. Roundtrip integrity:
   - Format virtual disk, inject kernel, add boot scripts (`hello.boot`, `boot.boot`).
   - Read back file blocks, extract payload bytes, and assert 100% bitwise identity with original sources.
   - Verify that `DiskVerifier` returns 0 errors on clean disk.
3. State explicit verdict: `CONFIRMED` or `DISPROVED` with empirical evidence in `handoff.md`.

## 2026-09-05T20:26:26Z
User Request:
You are Milestone 1 Challenger 2 for the Symbolics Ivory XL1200 project.
Your task assignment and instructions are in: `/home/pl/projects/ivory/.agents/challenger_m1_2/DISPATCH.md`
Empirically verify `crates/ivory-disk` kernel packaging and roundtrip operations.
Test with truncated kernel binaries, corrupted headers, and modified entry vectors.
Test roundtrip formatting, kernel injection, boot script addition, file payload extraction, and bitwise identity against original files.
Write your empirical results to `/home/pl/projects/ivory/.agents/challenger_m1_2/report.md`.
Write your handoff to `/home/pl/projects/ivory/.agents/challenger_m1_2/handoff.md` with an explicit verdict: CONFIRMED or DISPROVED.
When done, message your parent with your summary.

