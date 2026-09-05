# Task Assignment: Worker M2 — Embedded Life-Support Handshake & Memory Mapping

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Survey Explorer 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md`
- Reference C Substrate: `docs/reference/macivory/substrate/embed.h`, `docs/reference/macivory/substrate/reset.c`
- Exclusive Write Ownership:
  - `crates/xl1200-emu/src/life_support/comm_area.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/macivory.rs`

## Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Detailed Implementation Tasks
1. **Align `embCommunicationArea` Slots (`crates/xl1200-emu/src/life_support/comm_area.rs`)**:
   - Align slot constants with `docs/reference/macivory/substrate/embed.h`:
     - Slot 21: `CHANNEL_TABLE`
     - Slot 22: `BOOT_DISK_CHANNEL`
     - Slot 23: `COLD_LOAD_CHANNEL`
     - Slot 24: `COMMAND_CHANNEL`
     - Slot 32: `RESET_REQUEST`
     - Slot 39: `FEP_STATUS`
     - Slot 41: `SIGNAL_INTERRUPT_VECTOR`
     - Slot 58: `GUEST_STATUS`
   - Reconcile any duplicate or conflicting slot definitions in `crates/xl1200-emu/src/macivory.rs` and `crates/xl1200-emu/src/life_support/mod.rs`.
2. **`ResetRequest::FEPReset` Handshake & Queue Flush (`crates/xl1200-emu/src/life_support/mod.rs`)**:
   - In `LifeSupportManager::poll_channels`:
     When `ResetRequest::FEPReset` (-1) is read:
     - Clear `reset_request` by writing 0 (`NoReset`).
     - Set `guest_status` to `GuestStatus::Running` (5).
     - Reset and flush circular queues on active channels (particularly `ColdLoadChannel`).
3. **Memory Mapping for `Device-PROM` & `IFEP-Kernel`**:
   - In `macivory.rs` and `life_support/mod.rs`:
     - Verify mapping of `Device-PROM` (17,120 words) at `0o777400000` to `0o777441337`.
     - Verify mapping of `IFEP-Kernel` (49,019 words) into RAM above `BOOT_ROM_START + 17120` (`0o777441340`).
     - Ensure bus read/write requests to addresses above `0o777441340` access RAM smoothly so that cross-module calls from `Device-PROM` into `IFEP-Kernel` execute code rather than tripping on unmapped space.
4. **Host Big-Endian Considerations**:
   - As noted in `ORIGINAL_REQUEST.md`, Mac 68k life support writes 32-bit words with opcodes and high-level bitfields in the high byte (`(word >> 24) & 0xFF`). Ensure shared memory reads and writes properly respect this layout.
5. **Verification**:
   - Run `nix develop --command cargo test --workspace`.
   - Run `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`.
   - Write handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md`.

## 2026-09-05T02:43:29Z
You are Worker M2 Life Support. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/.
You exclusively own:
- crates/xl1200-emu/src/life_support/comm_area.rs
- crates/xl1200-emu/src/life_support/mod.rs
- crates/xl1200-emu/src/macivory.rs

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

CRITICAL INSTRUCTIONS:
1. First read the original user request at /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md and repository guidelines at /home/pl/projects/ivory/AGENTS.md.
2. Read your task assignment at /home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/DISPATCH.md, the master plan at /home/pl/projects/ivory/PROJECT.md, and Survey Explorer 2 report at /home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md.
3. Consult reference C sources:
   - docs/reference/macivory/substrate/embed.h
   - docs/reference/macivory/substrate/reset.c
4. Implement Milestone 2 requirements:
   - Align embCommunicationArea slots with embed.h (Slot 21: channel_table, Slot 22: boot_disk_channel, Slot 23: cold_load_channel, Slot 24: command_channel, Slot 32: reset_request, Slot 39: fep, Slot 41: signal_interrupt_vector, Slot 58: guest_status).
   - Implement ResetRequest::FEPReset handshake: write NoReset (0) to slot 32, set GuestStatus::Running (5) to slot 58, and flush/reinitialize channel queues.
   - Verify ROM and RAM memory mapping for Device-PROM (17,120 words at 0o777400000) and IFEP-Kernel (49,019 words in RAM at 0o777441340). Ensure bus addresses in the range 0o777441340 to 0o777601232 seamlessly access RAM.
   - Respect Mac 68k big-endian shared memory layout (32-bit words with opcodes in bits 31:24).
5. Run tests: nix develop --command cargo test --workspace.
6. Run stepping verification: nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui.
7. Write your completion handoff report to /home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md and send a message when done.
