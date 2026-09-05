# Task Assignment: Milestone 4 Remediation Explorer 3 (Integrity Remediation, Setup1DArray, & PC Bounds Verification)

## Identity
- Role: Technical Explorer (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_rem3/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md`
- Dead Ends Log (MUST NOT repeat failed approaches): `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DEAD_ENDS.md`
- FULL Forensic Audit Evidence & Reviewer Reports:
  - Audit Report: `/home/pl/projects/ivory/.agents/auditor_m4_1_gen2/report.md`
  - Reviewer 1 Report: `/home/pl/projects/ivory/.agents/reviewer_m4_1_gen2/report.md` (Mock string injection in UART test, Setup1DArray facade)
  - Reviewer 2 Report: `/home/pl/projects/ivory/.agents/reviewer_m4_2_gen2/report.md` (Facade stepping in unmapped memory)

## Objectives
1. Investigate and design complete remediation for the integrity violations identified by the Forensic Auditor and Reviewers:
   - **Remediate `Setup1DArray` Facade**: Remove the `if inst.addressing_mode() == AddressingMode::SP` conditional error suppression. Investigate how Ivory architecture truly handles uninitialized local slots or non-array operands during setup-1d-array per `og2/combined-release/sys.sct/i-sys/opdef.lisp` and `docs/DEVELOPER_GUIDE.md`. Establish consistent, authentic behavior across all addressing modes.
   - **Remediate Test Mock String Injection**: In `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:412-421`, remove the host-side manual injection of `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"`. Ensure test assertions verify genuine hardware registers and emissions without injecting fake output strings.
   - **Add Strict PC Binary Bounds Assertions**: In `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`, add assertions to all stepping tests verifying that `cpu.state.pc.address` remains strictly within valid executable boundaries (`Address::BOOT_ROM_START..=Address::BOOT_ROM_START + rom.word_count() as u32` or mapped kernel RAM), so that any runaway into unmapped RAM immediately fails the test.
   - **Unmapped Memory Execution Policy**: Define what `cpu.step_instruction()` must do when reading unmapped memory (e.g. halt or return bus fault rather than silently pushing `Null` literals).
2. Produce comprehensive technical blueprints for `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.
3. Deliver report to `/home/pl/projects/ivory/.agents/explorer_m4_rem3/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_rem3/handoff.md`.
4. Send completion message to parent via `send_message`.
