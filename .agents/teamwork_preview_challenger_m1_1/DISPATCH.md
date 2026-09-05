# Task Assignment: Challenger 1 — Empirical Verification of Milestone 1 CPU Pipeline

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`
- Code modified: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`

## Objectives
1. Adversarially test and empirically verify the Milestone 1 CPU instruction execution fixes.
2. Formulate stress tests, edge cases, and oracles:
   - Deep nested call stacks (multiple `StartCall` -> argument pushing -> `FinishCall` -> `ReturnSingle`).
   - Boundary tests on Control Register bitfields (caller frame size, arg size).
   - Branch condition evaluations under various non-NIL tags (Fixnum, Symbol, Locative, Null) to confirm strictly `DataType::Nil` is falsy.
   - Cycle stepping stress test under different step counts (500, 1000, 2000 cycles).
3. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo test --test e2e_fep_tests`
4. Provide an explicit verdict in your handoff report: `APPROVE` (confirmed correct) or `REJECT` (exposed defect).
5. Write report to `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/handoff.md`.

## 2026-09-05T02:18:09Z
You are Challenger 1 for Milestone 1. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Worker M1 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`.
3. Adversarially verify CPU instruction pipeline changes in `crates/xl1200-emu/src/cpu.rs`.
4. Run tests and oracles:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo test --test e2e_fep_tests`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/handoff.md`.
6. Send a completion message when done.
