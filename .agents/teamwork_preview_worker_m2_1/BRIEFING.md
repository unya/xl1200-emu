# BRIEFING — 2026-09-05T02:54:00Z

## Mission
Implement Milestone 2: Embedded Life-Support Handshake & Memory Mapping (embCommunicationArea slot alignment, FEPReset handshake & queue flush, PROM & Kernel memory mapping, host big-endian 32-bit considerations).

## 🔒 My Identity
- Archetype: implementer, qa, specialist
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: M2 (Embedded Life-Support Handshake & Memory Mapping)

## 🔒 Key Constraints
- Exclusively own and edit ONLY:
  - `crates/xl1200-emu/src/life_support/comm_area.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/macivory.rs`
- Do NOT modify any other crates/files unless explicitly instructed.
- Genuine implementation: DO NOT cheat, fake test results, or bypass logic.
- Respect Jujutsu `--no-pager` rules.
- Follow 5-component handoff protocol.

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T02:54:00Z

## Task Summary
- **What to build**:
  - Slot alignment in `comm_area.rs` based on `embed.h` (slots 21, 22, 23, 24, 32, 39, 41, 58).
  - Reconcile duplicate slot constants in `macivory.rs` and `mod.rs`.
  - Handle `ResetRequest::FEPReset` (-1) in `LifeSupportManager::poll_channels`: acknowledge by writing 0 to slot 32, set `GuestStatus::Running` (5) to slot 58, and flush/reset circular queues on active channels.
  - Verify ROM and RAM memory mapping for `Device-PROM` (17,120 words at `0o777400000`) and `IFEP-Kernel` (49,019 words in RAM at `0o777441340`). Ensure bus addresses in range `0o777441340`..=`0o777601232` access RAM smoothly.
  - Respect Mac 68k big-endian shared memory layout (32-bit words with opcodes in bits 31:24).
- **Success criteria**:
  - `nix develop --command cargo test --workspace` passes cleanly (all 43 lib tests, 16 e2e tests, 20 adversarial tests).
  - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` runs cleanly.
  - 5-component handoff report in `handoff.md`.
- **Interface contracts**: PROJECT.md § Interface Contracts
- **Code layout**: PROJECT.md § Code Layout

## Key Decisions Made
- Replaced separate ad-hoc `CommAreaOffset` and `GuestStatus` in `macivory.rs` with canonical definitions from `life_support::comm_area` (`slot::*`, `GuestStatus`, `ResetRequest`).
- Aligned `SIGNAL_INTERRUPT_VECTOR = 41` while keeping deprecated alias `CONSOLE_CHANNEL` for backwards compatibility.
- Implemented `FepCommStatus` struct and `FEPStatus` enum matching `embed.h` bitfield packing (status, cursor, busy, error, lisp_is_loaded) in slot 39.
- Initialized slot 32 (`NoReset`), slot 39 (`Halted`), slot 41 (0), and slot 58 (`Initializing`) in `comm_area.rs`.
- Implemented `reset_channels()` in `LifeSupportManager` to flush circular queues (ColdLoad, Disk, HostFile, SCSI, Console, Network, Command) upon `ResetRequest::FEPReset`.
- Configured MacIvory personality to set `bus.allow_rom_writes = true` and `bus.rom_base = DEVICE_PROM_WORDS` (17,120), so the 49,019 kernel words from `0o777441340` to `0o777601132` (and across through `0o777601232`) access RAM seamlessly.

## Artifact Index
- `.agents/teamwork_preview_worker_m2_1/DISPATCH.md` — Assignment and dispatch instructions
- `.agents/teamwork_preview_worker_m2_1/BRIEFING.md` — Persistent working memory
- `.agents/teamwork_preview_worker_m2_1/progress.md` — Liveness and step tracking
- `.agents/teamwork_preview_worker_m2_1/handoff.md` — Completion handoff report

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/life_support/comm_area.rs`: Aligned `embCommunicationArea` slots with `embed.h`, added `FEPStatus` and `FepCommStatus`.
  - `crates/xl1200-emu/src/life_support/mod.rs`: Added kernel mapping constants (`DEVICE_PROM_WORDS = 17120`, `IFEP_KERNEL_WORDS = 49019`, `KERNEL_RAM_START = 0o777441340`, `KERNEL_RAM_END = 0o777601132`), `reset_channels`, `load_kernel_rom`, `FEPReset` handshake, and unit tests.
  - `crates/xl1200-emu/src/macivory.rs`: Unified enums with `comm_area`, added `map_kernel_rom`, `poll_reset_request`, RAM mapping up to `0o777601232`, and unit tests.
- **Build status**: Pass (`cargo test --workspace` passed 43 unit tests, 16 e2e tests, 20 adversarial tests; clippy clean on owned crates).
- **Pending issues**: None.

## Quality Status
- **Build/test result**: Pass (100% passing across workspace).
- **Lint status**: Clean (no clippy warnings in owned files).
- **Tests added/modified**:
  - `test_embed_h_slot_alignment` in `comm_area.rs`
  - `test_fep_reset_handshake_and_queue_flush_mod` in `life_support/mod.rs`
  - `test_device_prom_and_ifep_kernel_memory_mapping_seamless` in `life_support/mod.rs`
  - `test_fep_comm_status_bitfield_encoding` in `life_support/mod.rs`
  - `test_macivory_slot_alignment` in `macivory.rs`
  - `test_macivory_fep_reset_handshake_and_queue_flush` in `macivory.rs`
  - `test_macivory_kernel_mapping_and_seamless_ram_access` in `macivory.rs`

## Loaded Skills
- None required
