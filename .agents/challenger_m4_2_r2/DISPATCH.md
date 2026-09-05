# Task Assignment: Milestone 4 Challenger 2 (Iteration 2 Verification)

## Identity
- Role: Adversarial Challenger (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md`
- Previous Challenger 2 Report: `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/report.md`
- Worker Remediation Handoff: `/home/pl/projects/ivory/.agents/worker_m4_rem1/handoff.md`

## Objectives
1. Adversarially challenge storage, console, and memory boundaries under remediation:
   - Verify that SCSI `READ(10)` does NOT panic on `start_lba = 0xFFFF_FFFF` with `count > 1` (saturating_add check).
   - Verify that DMA writes targeting Framebuffer PMA update raster memory and dirty flags.
   - Verify that DMA writes targeting Boot ROM are safely ignored/suppressed.
   - Run stress tests and verify system stability.
2. Run test suites:
   - `nix develop --command cargo test --test m4_challenger2_stress_tests`
   - `nix develop --command cargo test --workspace`
3. Deliver challenge report in `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` in `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/handoff.md`.
4. Send completion message to parent via `send_message`.

## 2026-09-05T22:53:39Z
You are Milestone 4 Challenger 2 (Iteration 2 Verification) for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

