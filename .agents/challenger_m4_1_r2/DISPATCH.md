## 2026-09-05T22:53:39Z

# Task Assignment: Milestone 4 Challenger 1 (Iteration 2 Verification)

## Identity
- Role: Adversarial Challenger (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m4_1_r2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md`
- Previous Challenger 1 Report: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md`
- Worker Remediation Handoff: `/home/pl/projects/ivory/.agents/worker_m4_rem1/handoff.md`

## Objectives
1. Adversarially challenge the remediated CPU execution pipeline and bus address transparency:
   - Verify that non-callable data cells in `CallIndirect` do NOT push orphan call frames or advance `SP`.
   - Verify that `Setup1DArray` / `SetupForce1DArray` consistently returns `Err` on non-array operands across ALL addressing modes (`SP`, `FP`, `LP`, `Pop`).
   - Verify that `Address::ZONE31_VMA_BASE` (`0xF800_0000`) correctly distinguishes Zone 31 without corrupting Zones 4–30.
   - Verify that 512K RAM boundary addresses (`0x0008_0000`, `0x0010_0000`) are not stolen by Boot ROM remapping.
   - Verify that DMA writes to PMA are immediately visible to Zone 31 VMA reads without cache desynchronization.
2. Run automated test suites:
   - `nix develop --command cargo test --test m4_adversarial_challenger1_tests`
   - `nix develop --command cargo test --workspace`
3. Deliver challenge report in `/home/pl/projects/ivory/.agents/challenger_m4_1_r2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` in `/home/pl/projects/ivory/.agents/challenger_m4_1_r2/handoff.md`.
4. Send completion message to parent via `send_message`.
