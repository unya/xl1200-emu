# Forensic Auditor Assignment: Milestone 1

You are `teamwork_preview_auditor` in `.agents/auditor_ux_m1_1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md` § 6 Strict Prohibition of Synthetic Guest Code & Mock Execution

## Mandatory Integrity Audit Checklist
Perform strict forensic inspection for integrity violations:
1. **No Synthetic Guest Code**: Check if any synthetic instructions, fake trampolines, or hand-coded instruction sequences were added to guest memory or execution paths.
2. **No Mock Strings / Fake Emitters**: Check if any fake prompt strings (`"FEP> "`, `"Machine Status"`, etc.) or hardcoded assertions were injected.
3. **Authentic Binary Execution**: Verify that all tests execute genuine binary images (`genera-original/sun/sun-ux-support/ifep/solstice-device.prom` and `docs/reference/macivory/fep/IFEP-Kernel`).
4. **Authentic CPU Progression**: Verify that cycle counts increment genuinely, PC advances through authentic binary ranges, and no illegal instruction faults are bypassed.
5. **No Test Mocking**: Confirm tests do not mock away the guest CPU, life support manager, or memory bus.

Run verification:
`nix develop --command cargo test --test e2e_fep_tests`
`nix develop --command cargo test --workspace`

Provide your verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T11:39:49Z
You are teamwork_preview_auditor assigned to .agents/auditor_ux_m1_1.
Read /home/pl/projects/ivory/.agents/auditor_ux_m1_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md.
Perform strict forensic integrity audit per AGENTS.md § 6: verify no synthetic guest code, no mock bootloaders, no fake string emitters, genuine binary execution, genuine cycle progression.
Write verdict (CLEAN / INTEGRITY VIOLATION) to handoff.md.
Report back via send_message.

