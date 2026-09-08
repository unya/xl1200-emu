# Challenger Assignment: Milestone 1 — Challenger 2

You are `teamwork_preview_challenger` in `.agents/challenger_ux_m1_2`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Adversarially challenge and stress-test the Milestone 1 UX1200 implementation:
1. Validate against regression: Test both MacIvory Model 3 and UX1200 modes to ensure dynamic PROM sizing did NOT break MacIvory 17,120-word mapping.
2. Validate CLI behavior: Run `xl1200-emu --ux1200 --step-count 100` via cargo run and ensure clean startup without panic or illegal instruction faults.
3. Validate memory integrity: Verify that words in `solstice-device.prom` between `0o777441340` and `0o777444037` are preserved and not overwritten by kernel data.
4. Run verification commands:
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`APPROVE` or `REQUEST_CHANGES`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T11:39:49Z
Adversarially challenge Milestone 1: verify no regressions in MacIvory Model 3, test xl1200-emu CLI startup under --ux1200, verify non-corruption of PROM words. Run tests.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
