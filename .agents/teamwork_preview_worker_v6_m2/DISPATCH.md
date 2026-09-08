# Dispatch: Worker v6 Milestone 2 — UX1200 Early Halt Resolution

- Working Directory: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2`
- Scope Document: `/home/pl/projects/ivory/PROJECT.md`
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Explorer Report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt/handoff.md` and `analysis.md`

Objective:
Diagnose and resolve the UX1200 early halt (cycle 19-20 / 0o777553163):
1. `crates/xl1200-emu/src/cpu.rs:117-124`:
   - Inspect the reset vector target address calculation:
     ```rust
     let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
         Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
     } else {
         Address::BOOT_ROM_START + target_idx
     };
     ```
   - Notice that `target_idx` from `0x00f88e40` is `0x8e40 = 36,416`, which is ALREADY the 19-bit offset from `BOOT_ROM_START` (18,464 words of `solstice-device.prom` + 17,952 words into `IFEP-Kernel`).
   - Adding `(bus.rom.word_count() as u32)` double-offset the address to 54,880 (`0o777553140`), which is word 36,416 inside `IFEP-Kernel` (a static type descriptor table: `SmallRatio` .. `Null`).
   - Fix: Remove the erroneous `+ (bus.rom.word_count() as u32)` addition. For all Boot ROM virtual entry points with `0x00f8` prefix, `target_addr = Address::BOOT_ROM_START + target_idx;`.
2. Execution Verification:
   - Verify that with `target_addr = Address::BOOT_ROM_START + target_idx` (`0o777507100`), the CPU jumps directly into the Solstice entry point at word 17,952 of `IFEP-Kernel`.
   - Verify that `xl1200-emu --ux1200 --no-gui` executes through authentic FEP initialization cleanly past cycle 20, 50, 100, 500+ without halting on uninitialized `DataType::Null` or executing data descriptor tables.
3. Automated Tests:
   - Create `crates/xl1200-emu/tests/ux1200_early_halt_tests.rs`:
     - Test reset vector resolution to `0o777507100` (word 17,952 in `IFEP-Kernel`).
     - Test authentic stepping past cycle 20 without sequencer halt.
     - Test that `--debugger-on-halt` is NOT triggered during normal boot stepping past cycle 20.
     - Verify stack mutations, cycle increments, and communication area interactions.
   - Run existing UX1200 test suites (`ux1200_diagnostic_tests.rs`, `ux1200_autoboot_tests.rs`, `ux1200_terminal_streaming_tests.rs`).
   - Verify full workspace test suite under `./scripts/test_1gb.sh`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## 2026-09-08T15:38:43Z
You are the Worker for Milestone 2: UX1200 Early Halt Resolution (`teamwork_preview_worker`).
Your assigned working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2`

MANDATORY INPUTS:
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this first).
- Project Scope: `/home/pl/projects/ivory/PROJECT.md`
- Dispatch Instructions: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2/DISPATCH.md`
- Explorer 2 Handoff & Analysis: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt/handoff.md` and `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt/analysis.md`

WRITE OWNERSHIP:
You have exclusive write ownership of:
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/tests/ux1200_early_halt_tests.rs`
Do NOT edit other files.

TASK:
1. In `crates/xl1200-emu/src/cpu.rs:117-124`:
   Remove the erroneous `+ (bus.rom.word_count() as u32)` double-offset addition.
   Virtual Boot ROM pointers with `0x00f8` prefix have `target_idx = (raw_data & 0x7_FFFF)` representing the offset relative to `BOOT_ROM_START` (`0o777400000`).
   Therefore, `target_addr = Address::BOOT_ROM_START + target_idx;` (`0o777507100`, word 17,952 in `IFEP-Kernel`).
2. Verify that stepping `xl1200-emu --ux1200` executes past cycle 20 without halting on uninitialized `DataType::Null` at `0o777553163` or executing into the type descriptor table.
3. Create comprehensive integration tests in `crates/xl1200-emu/tests/ux1200_early_halt_tests.rs`.
4. Verify all tests pass with `nix develop --command cargo test --test ux1200_early_halt_tests` and `./scripts/test_1gb.sh`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

OUTPUT:
Write your changes log to:
`/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2/changes.md`
And write your handoff report to:
`/home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2/handoff.md`
Send a completion message when done.

