# Task Assignment: Milestone 4 Forensic Integrity Auditor (Iteration 2 Verification)

## Identity
- Role: Forensic Integrity Auditor (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Repository Guidelines & Strict Anti-Cheating Invariants: `/home/pl/projects/ivory/AGENTS.md` (Section 6: Strict Prohibition of Synthetic Guest Code & Mock Execution)
- Previous Forensic Audit Report: `/home/pl/projects/ivory/.agents/auditor_m4_1_gen2/report.md`
- Worker Remediation Handoff: `/home/pl/projects/ivory/.agents/worker_m4_rem1/handoff.md`
- Worker Remediation Report: `/home/pl/projects/ivory/.agents/worker_m4_rem1/report.md`

## Objectives
1. Perform an exhaustive forensic integrity audit verifying that all previous integrity violations have been completely remediated:
   - **No Unmapped Memory Slide**: Confirm that CPU instruction fetches from unmapped physical addresses immediately fault (`fetch_instruction_word`) and that `DataType::Null` is never executed as `PushConstant`. Confirm that stepping loops enforce strict PC binary range bounds (`BOOT_ROM_START .. BOOT_ROM_START + rom.word_count() as u32` or mapped kernel RAM).
   - **No Setup1DArray Facade**: Verify that `Setup1DArray` / `SetupForce1DArray` has no mode-conditional checks (`if inst.addressing_mode() == SP`) and uniformly enforces array type safety across all addressing modes.
   - **No Mock String Injections**: Confirm that no synthetic output strings (such as `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"`) are injected into peripheral registers or memory by test code.
   - **No Inverted Callee Blacklists**: Verify that `CallIndirect` / `IndirectPrefetch` uses positive callee validation (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, or packed instruction tag >= 0o60), deferring call frame allocation until after validation.
   - **No RAM Cache Incoherency or Octal Typos**: Verify that `0o3700000000` is completely gone, `ZONE31_VMA_BASE` is `0xF800_0000`, and RAM is unified by normalized 27-bit PMA.
2. Run test suites:
   - `nix develop --command cargo test --test m4_boot_integration_tests`
   - `nix develop --command cargo test --test anti_cheating_audit_tests`
   - `nix develop --command cargo test --workspace`
3. Deliver audit report in `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/report.md` and handoff with explicit verdict: `CLEAN` or `INTEGRITY VIOLATION` in `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/handoff.md`.
4. Send completion message to parent via `send_message`.

## 2026-09-05T22:53:44Z
You are the Milestone 4 Forensic Integrity Auditor (Iteration 2 Verification) for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

Read:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/AGENTS.md` (Section 6: Strict Prohibition of Synthetic Guest Code & Mock Execution)
- `/home/pl/projects/ivory/.agents/worker_m4_rem1/handoff.md`
- `/home/pl/projects/ivory/.agents/worker_m4_rem1/report.md`
- `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/DISPATCH.md`

Perform an exhaustive forensic integrity audit verifying complete remediation of all previous integrity violations:
- Confirm NO unmapped memory slide: `fetch_instruction_word` faults on unmapped space, `DataType::Null` is never executed as `PushConstant`, and stepping loops enforce strict PC binary range bounds.
- Confirm NO `Setup1DArray` facade: uniform array type safety across all addressing modes.
- Confirm NO mock string injections in test files (e.g. `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` removed).
- Confirm NO inverted callee blacklists in `CallIndirect`: positive callee validation enforced, call frame pushes deferred until callee is verified executable.
- Confirm NO RAM cache incoherency or octal typos (`0o3700000000` eliminated, `ZONE31_VMA_BASE` is `0xF800_0000`).

Run tests:
- `nix develop --command cargo test --test m4_boot_integration_tests`
- `nix develop --command cargo test --test anti_cheating_audit_tests`
- `nix develop --command cargo test --workspace`

Write your report to `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/report.md` and handoff with explicit verdict: `CLEAN` or `INTEGRITY VIOLATION` to `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/handoff.md`.
Send completion message to parent via `send_message`.
