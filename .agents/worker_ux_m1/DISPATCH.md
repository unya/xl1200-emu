# Task Assignment: Milestone 1 — Authentic UX1200 Firmware Loading & Life Support

You are `teamwork_preview_worker` in `.agents/worker_ux_m1`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Survey Reports:
  - `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md`
  - `/home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md`
  - `/home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Write Ownership
You exclusively own and may modify:
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/` (unit tests for M1 if appropriate)

## Objectives & Deliverables
1. **Dynamic PROM Sizing & Boundary Alignment** in `crates/xl1200-emu/src/life_support/mod.rs`:
   - Fix `LifeSupportManager::init` so `rom_base` dynamically uses `bus.rom.word_count()` (18,464 words for `solstice-device.prom`, 17,120 words for `Device-PROM`).
   - Define constants `SOLSTICE_DEVICE_PROM_WORDS: u32 = 18464`, `IFEP_KERNEL_WORDS: u32 = 49019`.
   - Ensure `IFEP-Kernel` is mapped cleanly at `BOOT_ROM_START + rom_base` (`0o777444040` for UX1200) so reset vector `0o777400100` (`0x00f88e40` = word 36,416) lands precisely on word 17,952 in `IFEP-Kernel` without overwriting the PROM.
2. **`device_prom_reset_request_count` Tracking** in `comm_area.rs` and `mod.rs`:
   - Add slot definition for `DEVICE_PROM_RESET_REQUEST_COUNT` in `comm_area.rs` (slot 195 / offset corresponding to `embed.h`).
   - In `LifeSupportManager::poll`, when servicing `ResetRequest::BootReset` or `ResetRequest::DevicePROMReset`, increment this counter in `EmbCommArea` and clear `reset_request = NoResetRequest`.
3. **CLI UX1200 Defaults** in `crates/xl1200-emu/src/main.rs`:
   - When `--ux1200` is active without explicit `--rom`, default to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
   - Ensure `--kernel` defaults to `docs/reference/macivory/fep/IFEP-Kernel`.
4. **Verification**:
   - Run `nix develop --command cargo build --workspace`
   - Run `nix develop --command cargo test --workspace`
   - Run `nix develop --command cargo test --test e2e_fep_tests`
   - Verify that UX1200 cold boot advances past the reset vector through device PROM initialization into the FEP kernel without sequencer halts.

## Output Requirements
Document all changes, build commands, test results, and verification output in `handoff.md` in `.agents/worker_ux_m1/`.
When finished, send a message to orchestrator parent via `send_message`.

## 2026-09-08T11:12:52Z
You are teamwork_preview_worker assigned to .agents/worker_ux_m1.
Read /home/pl/projects/ivory/.agents/worker_ux_m1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Survey reports:
- /home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md
- /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md
- /home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement Milestone 1: dynamic PROM sizing in LifeSupportManager::init, device_prom_reset_request_count tracking on BootReset/DevicePROMReset, and main.rs CLI defaults for --ux1200.
Verify with nix develop --command cargo test --workspace and cargo test --test e2e_fep_tests.
Write handoff to /home/pl/projects/ivory/.agents/worker_ux_m1/handoff.md and report back via send_message.

## 2026-09-08T11:30:08Z
**Context**: Milestone 1 Implementation (worker_ux_m1).
**Content**: Checking in on your implementation and test progress for Milestone 1.
**Action**: Please update progress.md with your current step and let orchestrator know your current status.

