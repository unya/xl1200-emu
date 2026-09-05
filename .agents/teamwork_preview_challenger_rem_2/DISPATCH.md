# Dispatch: Challenger 2 — Remediation Verification

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_2/`

## Role
Adversarial Challenger 2 for Victory Remediation.

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Repository rules: `/home/pl/projects/ivory/AGENTS.md`
- Master plan: `/home/pl/projects/ivory/PROJECT.md`
- Victory Auditor report: `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`
- Worker Remediation handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/handoff.md`

## Challenge Objectives
1. Adversarially stress test:
   - Stepping depth: 500, 1000, 2000 cycles. Does the CPU ever crash or halt unexpectedly?
   - Command injection behavior: `--send-command "Show Status"` must exit with an authentic error code (1) and error message if prompt is not reached, proving absence of error masking.
   - Live memory bus queues in `e2e_fep_tests.rs`: ensure genuine queue operations and no hardcoded string shortcuts.
2. Run commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
3. State explicit verdict (`APPROVE` or `REJECT`) in `handoff.md`.

## 2026-09-05T03:48:05Z
You are Challenger 2 for Remediation Verification. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_2/`.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_2/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, the Victory Auditor report at `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`, and the Worker Remediation handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/handoff.md`.
3. Adversarially stress test:
   - Deep stepping (1000 to 2000 cycles) to verify stability past cycle 116.
   - Command injection behavior and error reporting on `--send-command`.
   - Verification that live memory bus queues operate authentically.
4. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_2/handoff.md`.
6. Send a completion message when done.
