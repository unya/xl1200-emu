# Challenger Assignment: Milestone 2 — Challenger 1

You are `teamwork_preview_challenger` in `.agents/challenger_ux_m2_1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first, specifically R2!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Stress-test and challenge Milestone 2 diagnostic harness:
1. Test concurrent contention: Stress-test multi-threaded memory access across `share_0..3` buffer to detect race conditions or memory corruption.
2. Test signal synchronization: Test race conditions when host and guest assert signals simultaneously (`ColdLoadInputSignal` and `ColdLoadOutputSignal`).
3. Test edge cases in `device_prom_reset_request_count`: overflow, interleaved reset requests.
4. Run verification commands:
   `nix develop --command cargo test --test ux1200_diagnostic_tests`
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`APPROVE` or `REQUEST_CHANGES`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T12:22:40Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m2_1.
Read /home/pl/projects/ivory/.agents/challenger_ux_m2_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md.
Stress-test Milestone 2 diagnostic harness: test concurrent contention across share buffer, signal race conditions, and reset count overflow.
Run tests and write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
