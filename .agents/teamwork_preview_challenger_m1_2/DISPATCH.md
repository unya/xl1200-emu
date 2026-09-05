# Task Assignment: Challenger 2 — Empirical Verification of Milestone 1 CPU Pipeline

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`
- Code modified: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`

## Objectives
1. Stress-test and challenge the CPU pipeline implementation in `crates/xl1200-emu/src/cpu.rs`.
2. Verify:
   - Fullword call handling with and without `CdrCode::Jump`.
   - Behavior when argument counts mismatch or when `extra_arg` / `is_apply` are used.
   - Return behavior with single vs multiple return values.
   - Stack frame bounds checking and prevention of stack underflow / corruption.
3. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
4. Provide an explicit verdict in your handoff report: `APPROVE` or `REJECT`.
5. Write report to `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`.

## 2026-09-05T02:18:09Z
<USER_REQUEST>
You are Challenger 2 for Milestone 1. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Worker M1 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`.
3. Stress-test CPU stepping and call frame mechanics in `crates/xl1200-emu/src/cpu.rs`.
4. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`.
6. Send a completion message when done.
</USER_REQUEST>
