# Challenger Assignment: Milestone 2 — Challenger 2

You are `teamwork_preview_challenger` in `.agents/challenger_ux_m2_2`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first, specifically R2!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Stress-test and challenge Milestone 2 diagnostic harness:
1. Verify memory geometry constants against canonical `life.h`: check `MERLIN_II_VME_SLAVE_BUFFER_BASE` (0xfac00000), `MERLIN_II_VME_MAILBOX_ADDRESS` (0xfad00000), `MERLIN_II_VME_COMM_AREA_BASE` (0xC0000), and trigger area (0xFFF00).
2. Stress-test slave buffer memory patterns: verify 32-bit, 16-bit, and 8-bit transfers with walking bit, alternating bits, and edge values.
3. Test CPU unblocking: Verify that writing to the slave trigger area genuinely clears `waiting_for_event` and sets `interrupt_pending`.
4. Run verification commands:
   `nix develop --command cargo test --test ux1200_diagnostic_tests`
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`APPROVE` or `REQUEST_CHANGES`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T12:22:40Z
<USER_REQUEST>
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m2_2.
Read /home/pl/projects/ivory/.agents/challenger_ux_m2_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md.
Stress-test Milestone 2 diagnostic harness: verify VME constants against life.h, test memory patterns and subword transfers, and test CPU wait unblocking via slave trigger.
Run tests and write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
</USER_REQUEST>
