# Challenger Assignment: Milestone 1 — Challenger 1

You are `teamwork_preview_challenger` in `.agents/challenger_ux_m1_1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Adversarially challenge and stress-test the Milestone 1 UX1200 implementation:
1. Test boundary conditions in `compute_rom_base`: What happens if ROM has 0 words, 18,464 words, 17,120 words, or unexpected word counts?
2. Test reset vector dispatch: Assert that `Address::RESET_PC` (`0o777400100`) executes into `0o777507100` and steps genuine CPU cycles without sequencer faults.
3. Test `device_prom_reset_request_count`: Repeatedly trigger `BootReset` and `DevicePROMReset` to ensure counter increments monotonically and does not wrap or corrupt adjacent memory.
4. Run tests and report findings:
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`APPROVE` or `REQUEST_CHANGES`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T11:39:49Z
<USER_REQUEST>
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m1_1.
Read /home/pl/projects/ivory/.agents/challenger_ux_m1_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md.
Adversarially challenge Milestone 1: test boundary conditions in compute_rom_base, reset vector dispatch, and device_prom_reset_request_count monotonically incrementing. Run tests.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
</USER_REQUEST>

