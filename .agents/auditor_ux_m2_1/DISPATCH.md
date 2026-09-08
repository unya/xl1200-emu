# Forensic Auditor Assignment: Milestone 2

You are `teamwork_preview_auditor` in `.agents/auditor_ux_m2_1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first, specifically R2 and R5!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md` § 6 Strict Prohibition of Synthetic Guest Code & Mock Execution

## Mandatory Integrity Audit Checklist
1. **No Synthetic Guest Code / Fake Trampolines**: Verify that tests in `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs` do not inject synthetic instruction streams to simulate boot.
2. **No Fake String Emitters / Mock String Assertions**: Verify that diagnostic tests do not inject hardcoded strings into buffers to simulate FEP prompts or status banners.
3. **Genuine Progression & State Mutation**: Verify that status flags, reset request counts, and signal bits are tested through genuine structure mutation and `LifeSupportManager` logic.
4. **Authentic Binary Execution**: Verify that `test_authentic_solstice_firmware_diagnostic_boot_integrity` loads authentic `solstice-device.prom` and `IFEP-Kernel`.
5. Run verification commands:
   `nix develop --command cargo test --test ux1200_diagnostic_tests`
   `nix develop --command cargo test --test e2e_fep_tests`
   `nix develop --command cargo test --workspace`

Provide your verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T12:22:40Z
You are teamwork_preview_auditor assigned to .agents/auditor_ux_m2_1.
Read /home/pl/projects/ivory/.agents/auditor_ux_m2_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md.
Perform forensic integrity audit per AGENTS.md § 6: verify no synthetic guest code, no mock string emitters, genuine binary execution in ux1200_diagnostic_tests.rs.
Run tests and write verdict (CLEAN / INTEGRITY VIOLATION) to handoff.md.
Report back via send_message.

