# BRIEFING — 2026-09-08T11:13:00Z

## Mission
Implement Milestone 1 for UX1200: dynamic PROM sizing in LifeSupportManager::init, device_prom_reset_request_count tracking on BootReset/DevicePROMReset, and main.rs CLI defaults for --ux1200.

## 🔒 My Identity
- Archetype: teamwork_preview_worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/worker_ux_m1
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: M1 (Authentic UX1200 Firmware Loading & Life Support)

## 🔒 Key Constraints
- Anti-cheating invariant: genuine implementations only, no dummy/facade implementations, no fake strings or synthetic guest code for platform verification.
- Write ownership: xl1200-emu/src/life_support/mod.rs, xl1200-emu/src/life_support/comm_area.rs, xl1200-emu/src/main.rs, xl1200-emu/tests/.
- Minimal-change principle.
- Always run jujutsu commands with --no-pager.

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: not yet

## Task Summary
- **What to build**:
  1. Dynamic PROM sizing in `LifeSupportManager::init` (support 18,464 words for `solstice-device.prom` and 17,120 words for `Device-PROM`).
  2. Constants: `SOLSTICE_DEVICE_PROM_WORDS = 18464`, `IFEP_KERNEL_WORDS = 49019`.
  3. `DEVICE_PROM_RESET_REQUEST_COUNT` (slot 195) in `comm_area.rs`, incremented on `BootReset` and `DevicePROMReset` in `LifeSupportManager::poll`.
  4. Default ROM for `--ux1200` in `main.rs` pointing to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
- **Success criteria**:
  - `nix develop --command cargo build --workspace` passes.
  - `nix develop --command cargo test --workspace` passes.
  - `nix develop --command cargo test --test e2e_fep_tests` passes.
  - UX1200 cold boot advances past reset vector without sequencer halts.
- **Interface contracts**: PROJECT.md § Interface Contracts
- **Code layout**: PROJECT.md § Code Layout

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/life_support/comm_area.rs`: Defined slot 188 (`RESET_REQUEST_COUNT`) and slot 195 (`DEVICE_PROM_RESET_REQUEST_COUNT`). Initialized slot 195 to 0.
  - `crates/xl1200-emu/src/life_support/mod.rs`: Added constants `SOLSTICE_DEVICE_PROM_WORDS`, `IFEP_KERNEL_WORDS`, `UX1200_KERNEL_RAM_START`, `UX1200_KERNEL_RAM_END`, `DEVICE_PROM_RESET_REQUEST_COUNT_SLOT`. Added `compute_rom_base()`. Updated `poll()` to increment `DEVICE_PROM_RESET_REQUEST_COUNT` on `BootReset` and `DevicePROMReset`, rewinding `kernel_chunk_offset` on `BootReset` and loading FEP buffer chunk.
  - `crates/xl1200-emu/src/main.rs`: Default `--rom` to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` when `--ux1200` is specified.
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`: Added UX1200 memory mapping test, authentic reset vector dispatch and kernel stepping test, and `DEVICE_PROM_RESET_REQUEST_COUNT` tracking test.
- **Build status**: PASS
- **Pending issues**: none

## Quality Status
- **Build/test result**: PASS (cargo test --workspace passes, cargo test --test e2e_fep_tests 22/22 passed)
- **Lint status**: clean
- **Tests added/modified**: `test_tier4_ux1200_authentic_rom_and_kernel_memory_mapping`, `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping`, `test_tier3_ux1200_device_prom_reset_request_count_tracking`

## Loaded Skills
None

## Key Decisions Made
- `rom_base` should dynamically be `bus.rom.word_count() as u32` if `bus.rom.word_count() > 0`, otherwise fallback based on `HostPersonality`.
- Slot 195 matches exact offset of `device_prom_reset_request_count` in `embed.h`.

## Artifact Index
- `.agents/worker_ux_m1/DISPATCH.md` — assignment
- `.agents/worker_ux_m1/BRIEFING.md` — situational awareness
- `.agents/worker_ux_m1/progress.md` — liveness heartbeat
- `.agents/worker_ux_m1/handoff.md` — handoff report
