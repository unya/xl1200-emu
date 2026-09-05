# Orchestrator Soft Handoff: Succession to Generation 1

**Agent**: `orchestrator_2` (Project Orchestrator)  
**Parent**: Sentinel (`0f099c1a-8d2e-4096-8570-4a10b97b794f`)  
**Working Directory**: `/home/pl/projects/ivory/.agents/orchestrator_2/`  
**Date**: 2026-09-05  
**Handoff Type**: Soft Handoff (Spawn threshold 16/16 reached)  

---

## 1. Milestone State

| Milestone | Scope | Status | Notes |
|---|---|---|---|
| **Phase 0: Survey & Requirements Mining** | Whole project scope | **DONE** | 3 specialist reports (`report.md` in `spec_miner_macro_inst`, `explorer_coproc_signals`, `spec_miner_ifep_cmds`). |
| **Milestone 1: Extended Macroinstruction Set** | `instruction.rs`, `cpu.rs`, M1 tests | **DONE** | 19 macroinstructions implemented and verified; 201 tests pass workspace-wide; Gate 2 passed (Auditors CLEAN, Reviewers/Challengers APPROVE). |
| **Milestone 2: Coprocessor Registers & Signals** | `cpu.rs`, `life_support/`, `macivory.rs` | **READY FOR DISPATCH** | Opcodes 0o156/0o157; slot 17 & 19 signal handshake; wait unblocking. Full implementation blueprint in `.agents/teamwork_preview_explorer_coproc_signals/report.md`. |
| **Milestone 2.5: Authentic IFEP Execution** | `macivory.rs`, `cold_load.rs`, `main.rs` | **PLANNED** | Cold load keyboard line buffer; authentic `Show Status`, `Hello`, `Help`; graceful subroutine fallback. Blueprint in `.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`. |
| **Milestone 3: Test Augmentation Suite** | `tests/`, workspace-wide | **PLANNED** | Full E2E tests for FEP commands, signal synchronization, and 100% workspace pass under Anti-Cheating Invariant. |

---

## 2. Active Subagents

None. All 16 spawned subagents have completed their tasks and delivered their handoffs.

---

## 3. Pending Decisions & Critical Context for Successor

1. **Milestone 1 State**:
   - Commit `rqnovstq 0f74b071` contains the complete, clean, passing Milestone 1 codebase.
   - All 19 macroinstructions (`LDB`, `DPB`, `CHAR_LDB`, `CHAR_DPB`, `AREF_1`, `ASET_1`, `ALOC_1`, `SETUP_1D_ARRAY`, `ARRAY_LEADER`, `STORE_ARRAY_LEADER`, `ALOC_LEADER`, `RETURN_MULTIPLE`, `FINISH_CALL_N`, `FINISH_CALL_N_APPLY`, `FLOOR`, `CEILING`, `TRUNCATE`, `ROUND`, `RATIONAL_QUOTIENT`, `SET_TO_CDR_PUSH_CAR`) are working cleanly.
   - `nix develop --command cargo test --workspace` passes 100% (201 tests passed, 0 failed).

2. **Milestone 2 Execution Guidance**:
   - Consult `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_coproc_signals/report.md` for exact line-by-line patch designs.
   - Architectural opcodes are `%coprocessor-read` (`0o156`) and `%coprocessor-write` (`0o157`).
   - Signal slots in `embCommunicationArea` are:
     - `slot 17`: `GUEST_TO_HOST_SIGNALS`
     - `slot 19`: `HOST_TO_GUEST_SIGNALS`
     *(Do NOT write to slot 21 as that is `CHANNEL_TABLE`!)*
   - When host enqueues in `ColdLoadChannel.keyboard_input_queue`, assert bit 0 (`ColdLoadInputSignal`) in `HOST_TO_GUEST_SIGNALS`.
   - In `LifeSupportManager::poll()`, read and clear `GUEST_TO_HOST_SIGNALS`, dispatching to channel handlers according to asserted bits.
   - When `host_to_guest_signals != 0`, unblock guest wait loops in `cpu.rs`.
   - Dispatch `worker_m2` with exclusive write ownership of `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/`, `crates/xl1200-emu/src/macivory.rs`, and a dedicated test file `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs`.

3. **Milestone 2.5 Guidance**:
   - Consult `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`.
   - In `macivory.rs`, enhance `generate_coprocessor_bootloader` to implement character line buffering, `\r` (0o215) detection, and authentic command parsing for `Show Status`, `Hello`, and `Help` / `?`, emitting drawing opcodes (`0x00 << 24 | char`) to `ColdLoadChannel.display_output_queue`.
   - Provide graceful fallback for unmapped subroutines by outputting a warning diagnostic and restoring `FEP> ` with CPU status remaining `Running`.

---

## 4. Remaining Work & Concrete Next Steps

1. Spawn Milestone 2 Worker (`teamwork_preview_worker`) with the Milestone 2 objective and reference to `explorer_coproc_signals/report.md`.
2. Run Milestone 2 Verification Gate (Reviewers, Challengers, Forensic Auditor).
3. Proceed to Milestone 2.5 (Authentic IFEP Command Execution & Fallback).
4. Run Milestone 2.5 Verification Gate.
5. Finalize Milestone 3 / E2E test suite pass across the workspace (`cargo test --workspace`).
6. Report final mission completion to parent Sentinel (`0f099c1a-8d2e-4096-8570-4a10b97b794f`).

---

## 5. Key Artifacts

- Project Specification & Registry: `/home/pl/projects/ivory/PROJECT.md`
- Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Dispatch log: `/home/pl/projects/ivory/.agents/orchestrator_2/DISPATCH.md`
- Active Briefing: `/home/pl/projects/ivory/.agents/orchestrator_2/BRIEFING.md`
- Progress Log: `/home/pl/projects/ivory/.agents/orchestrator_2/progress.md`
- Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_2/GATE_STATUS.md`
- M1 Survey Report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
- M2 Survey Report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_coproc_signals/report.md`
- M2.5/M3 Survey Report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`
- M1 Worker 1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/handoff.md`
- M1 Worker Rem Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_rem/handoff.md`
- M1 Worker R3 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_r3/handoff.md`
