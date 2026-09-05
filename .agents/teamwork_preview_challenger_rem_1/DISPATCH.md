# Dispatch: Challenger 1 — Remediation Verification

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_1/`

## Role
Adversarial Challenger 1 for Victory Remediation.

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Repository rules: `/home/pl/projects/ivory/AGENTS.md`
- Master plan: `/home/pl/projects/ivory/PROJECT.md`
- Victory Auditor report: `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`
- Worker Remediation handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/handoff.md`

## Challenge Objectives
1. Adversarially verify that:
   - Fullword call branching on `CdrCode::Jump` works across all Call opcodes (`CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants).
   - Non-jump calls (`CdrCode::Next`, etc.) still advance sequentially to allow caller argument pushes.
   - Forwarding pointers and data cell fall-through in `CallIndirect` do not panic or loop infinitely.
2. Verify CPU stepping:
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   - Verify execution does not halt at cycle 116.
3. Verify test suites:
   - `nix develop --command cargo test --workspace`
4. State explicit verdict (`APPROVE` or `REJECT`) in `handoff.md`.

## 2026-09-05T03:48:05Z
You are Challenger 1 for Remediation Verification. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_1/`.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, the Victory Auditor report at `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`, and the Worker Remediation handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/handoff.md`.
3. Adversarially test and challenge:
   - Fullword call branching with `CdrCode::Jump` on various opcodes.
   - Forwarding pointers and data fall-through in `CallIndirect`.
   - Continuous stepping past cycle 116 into `IFEP-Kernel` without halting.
4. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_rem_1/handoff.md`.
6. Send a completion message when done.
