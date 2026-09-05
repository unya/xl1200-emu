## 2026-09-05T22:27:00Z

# Task Assignment: Milestone 4 Remediation Worker

## Identity
- Role: Implementation Worker (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m4_rem1/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Mandatory Requirements
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Strict Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md` (Section 6)
- Dead Ends Log (MUST NOT repeat failed approaches): `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DEAD_ENDS.md`
- Full Remediation Explorer Blueprints:
  - Explorer 1 Report: `/home/pl/projects/ivory/.agents/explorer_m4_rem1/report.md` (CallIndirect callee validation, deferred call frame push, non-callable data trap, Word 3 *BOOT-STACK-SIZE* semantics)
  - Explorer 2 Report: `/home/pl/projects/ivory/.agents/explorer_m4_rem2/report.md` (Zone 31 VMA 0xF800_0000 standardization, eliminating 0o3700000000, unified PMA RAM storage, eliminating false-positive 512K ROM remapping, SCSI READ(10) saturating_add, DMA routing)
  - Explorer 3 Report: `/home/pl/projects/ivory/.agents/explorer_m4_rem3/report.md` (Setup1DArray uniform array type safety, removing UART mock string injection, strict PC binary bounds assertions, unmapped memory execution policy)

## Objectives
1. Implement the complete, genuine remediation in `crates/xl1200-emu/src/cpu.rs`:
   - Defer `push_call_frame` in `CallIndirect` until target is verified callable.
   - Enforce positive callee classification (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, or packed instruction tag >= 0o60). Non-callable targets must return `Err` without pushing orphan call frames.
   - Remove the inverted `!is_non_callee_data` blacklist.
   - Remove the `Setup1DArray` mode-conditional facade (`if inst.addressing_mode() == SP`); enforce uniform array type safety across all addressing modes.
   - Standardize `ZONE31_VMA_BASE = 0xF800_0000` and remove `0o3700000000`. Remove heuristic `(raw_addr & 0x7_FFFF) < 0o200000` RAM theft.
   - Reject unmapped/`Null` instruction fetches with sequencer error/halt.
2. Implement bus & storage remediation in `crates/xl1200-emu/src/bus.rs` and `crates/xl1200-emu/src/hw/`:
   - Unified RAM storage keyed strictly by 27-bit normalized PMA.
   - Check Hardware -> Boot ROM -> RAM in `read_word`.
   - Use `saturating_add` in `scsi_wd33c93.rs:353`.
   - Route DMA transfers into Framebuffer PMA and protect Boot ROM.
3. Remediate test suite in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`:
   - Remove manual injection of `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"`. Test genuine Z8530 status and raw bytes.
   - Add strict PC binary bounds assertions in all boot stepping tests (`assert_pc_within_executable_bounds`).
4. Build and test verification:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test --test m4_boot_integration_tests`
   - `nix develop --command cargo test --test m4_adversarial_challenger1_tests`
   - `nix develop --command cargo test --test m4_challenger2_stress_tests`
   - `nix develop --command cargo test --workspace`
5. Document worklog and deliver reports:
   - Commit via `jj` with `--no-pager` per `AGENTS.md`.
   - Write report to `/home/pl/projects/ivory/.agents/worker_m4_rem1/report.md` and handoff to `/home/pl/projects/ivory/.agents/worker_m4_rem1/handoff.md`.
   - Update worklog in `/home/pl/projects/ivory/.agents/worklog/`.

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## 2026-09-05T22:40:10Z
**Context**: Milestone 4 Remediation Implementation
**Content**: Checking in on status — what file/component are you currently modifying or testing?
**Action**: Please update your progress.md with your latest step and reply with current status.
