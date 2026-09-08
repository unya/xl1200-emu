# Worker Assignment: Milestone 2 — FEP Diagnostic & Status Probing Harness (Phase 1 Priority)

You are `teamwork_preview_worker` in `.agents/worker_ux_m2`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first, specifically R2 and Phase 1 Priority!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 2)
- Sun-UX Spec Report: `/home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md` (detailed test.c / test-ivory logic)
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Write Ownership
You exclusively own:
- `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs` (new test suite)
- `crates/xl1200-emu/src/life_support/` (add any needed diagnostic probing helpers or accessors)
- `crates/xl1200-emu/src/main.rs` (if adding a diagnostic CLI sub-mode or flag)

## Objectives & Deliverables (R2 / Phase 1 Priority)
Implement a comprehensive, automated diagnostic test suite modeled directly on Sun-UX `test.c` (`test-ivory`):
1. **Communication Area Integrity Validation**:
   - Verify `identifier` matches `'DBME'` (`0x44424D45` / `"EMBD"` on Ivory).
   - Verify `version == 1` (`COMM_ARCHITECTURE_VERSION`).
   - Verify `system_type == 0o1012` (`SystemTypeUX1200S`).
   - Verify channel pointers in `channel_table` (ColdLoad at 0o001012000, Console at 0o001013000, Disk at 0o001014000, HostFile at 0o001016000, Network at 0o001020000, SCSI at 0o001022000, RPC at 0o001024000).
2. **`device_prom_reset_request_count` Monitoring & Handshake**:
   - Model the boot/probe loop from `test.c` (`send_init`, `InitTest`):
   - Monitor `device_prom_reset_request_count` (slot 195) transitioning and incrementing during cold boot and device PROM chunk servicing (`BootResetRequest` and `DevicePROMResetRequest`).
   - Verify that multiple reset requests increment the counter monotonically and clear `reset_request` to `NoResetRequest (0)`.
3. **FEP Status & Busy/Error State Machine Verification**:
   - Sense `fep_status` state transitions: starts in `HaltedFEPStatus` (255) / uninitialized, transitions to `RunningFEPStatus` (0) when FEP completes reset and enters its command/polling loop.
   - Sense and assert `fepstat` flags: verify `!fep_busy` and `!fep_error` when FEP is waiting for commands.
   - Verify that simulated error conditions assert `fep_error` (bit 22) and busy states assert `fep_busy` (bit 21).
4. **VME Handshake & Contention Responsiveness**:
   - Test simulated VME handshake cycles: concurrent access between host life support and guest Ivory memory across `EMB-COMMUNICATION-AREA`.
   - Test signal bit assertions (`host_to_guest_signals` slot 21, `guest_to_host_signals` slot 20) and verify that life support processes and acknowledges signals cleanly.

## Verification Requirements
- `nix develop --command cargo test --test ux1200_diagnostic_tests`
- `nix develop --command cargo test --test e2e_fep_tests`
- `nix develop --command cargo test --workspace`

Document all implementation details, test outputs, and verification in `handoff.md` in `.agents/worker_ux_m2/`.
When finished, notify orchestrator parent via `send_message`.

## 2026-09-08T12:16:31Z
You are teamwork_preview_worker assigned to .agents/worker_ux_m2.
Read /home/pl/projects/ivory/.agents/worker_ux_m2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically R2 & Phase 1 Priority).
Project plan: /home/pl/projects/ivory/PROJECT.md.
Spec report: /home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md (test.c logic).

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement Milestone 2:
1. Build comprehensive test harness in crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs modeled on Sun-UX test.c (test-ivory).
2. Validate communication area integrity ('EMBD', version 1, system_type 0o1012, channel table).
3. Monitor device_prom_reset_request_count progression across BootReset and DevicePROMReset.
4. Test fep_status transitions (HaltedFEPStatus -> RunningFEPStatus) and verify busy/error flags.
5. Test VME handshake and signal synchronization.
Verify with nix develop --command cargo test --test ux1200_diagnostic_tests and cargo test --workspace.
Write handoff to /home/pl/projects/ivory/.agents/worker_ux_m2/handoff.md and report back via send_message.
