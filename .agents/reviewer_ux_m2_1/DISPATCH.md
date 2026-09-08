# Reviewer Assignment: Milestone 2 — Reviewer 1

You are `teamwork_preview_reviewer` in `.agents/reviewer_ux_m2_1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first, specifically R2!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md`
- Sun-UX Spec Report: `/home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Review the Milestone 2 implementation:
1. Examine `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs` (19 tests) and any changes in `crates/xl1200-emu/src/life_support/`.
2. Verify alignment with Sun-UX `test.c` (`test-ivory`):
   - Communication area integrity (`'DBME'`, `version == 1`, `system_type == 0o1012`, channel table).
   - `device_prom_reset_request_count` progression and monotonicity.
   - `fep_status` state machine transitions and `fep_busy` / `fep_error` flags.
   - VME slave buffer memory patterns and contention testing.
3. Run verification commands:
   `nix develop --command cargo test --test ux1200_diagnostic_tests`
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`APPROVE` or `REQUEST_CHANGES`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T12:22:40Z
<USER_REQUEST>
You are teamwork_preview_reviewer assigned to .agents/reviewer_ux_m2_1.
Read /home/pl/projects/ivory/.agents/reviewer_ux_m2_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md.
Review Milestone 2 diagnostic test harness in crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs.
Run tests and write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
</USER_REQUEST>
