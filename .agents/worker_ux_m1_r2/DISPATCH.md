# Worker Assignment: Milestone 1 Iteration 2 Remediation

You are `teamwork_preview_worker` in `.agents/worker_ux_m1_r2`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Gate Failure Verdict: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
- R2 Explorer Reports:
  - `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_1/handoff.md` & `remediation_report.md`
  - `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/handoff.md`
  - `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_3/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Write Ownership
You exclusively own and may modify:
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- `crates/xl1200-emu/tests/ux1200_m1_challenger_tests.rs`

## Implementation Tasks
1. **Fix Reset Vector Dispatch in `crates/xl1200-emu/src/cpu.rs` (`reset_with_bus`)**:
   In `solstice-device.prom` (18,464 words), the reset vector data `0x00f88e40` encodes `0x8e40` (36,416), which is the raw kernel offset of the UX1200 table in `IFEP-Kernel`.
   In MacIvory `Device-PROM` (17,120 words), the author pre-added the PROM size: `0x00f8d13b` = $17,120 + 36,443 = 53,563$.
   In `reset_with_bus`:
   For UX1200 / Solstice PROM (where `bus.rom.word_count() == 18464` or when `target_idx == 0x8e40` or `< bus.rom.word_count()`), calculate:
   `target_addr = Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx`
   This resolves to `0o777553140` ($0o777400000 + 18,464 + 36,416$), which is the authentic UX1200 table in `IFEP-Kernel`.
   Ensure `dbg.cpu.state.pc` is initialized to `Pc::new(Address(0o777553140), Phase::Even)` organically.
2. **Support DoubleFloat and Signed Immediate in `TRUNCATE` in `cpu.rs`**:
   At word `0o777553145` (word 36,425), instruction is `Truncate IMM[0xfe]`. The top of stack contains the `DoubleFloat` constant pushed in cycle 9, and `IMM[0xfe]` is signed immediate `-2`.
   Update `op::TRUNCATE` handling in `cpu.rs` to allow `DoubleFloat` and `SingleFloat` as valid argument types (in addition to `Fixnum`), and treat immediate offsets as signed (`inst.offset as i8 as i32` or similar).
3. **Unconditional `reset_request` Acknowledgement in `life_support/mod.rs`**:
   In `LifeSupportManager::poll`, move `bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0))` outside the `if !self.kernel_rom_words.is_empty()` block so `reset_request` is unconditionally cleared to 0 on `BootReset` and `DevicePROMReset`.
4. **CLI Clap `--step-count` Alias in `main.rs`**:
   Add `alias = "step-count"` to the `steps` arg in `crates/xl1200-emu/src/main.rs`.
5. **Clean Up Tests**:
   - In `crates/xl1200-emu/tests/e2e_fep_tests.rs`, remove the artificial `dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);` override from `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping`. Verify that stepping proceeds directly from the initial PC set by `reset_with_bus`.
   - Ensure all tests in `crates/xl1200-emu/tests/ux1200_m1_challenger_tests.rs` pass.

## Verification Requirements
- `nix develop --command cargo build --workspace`
- `nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui`
- `nix develop --command cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui`
- `nix develop --command cargo test --test e2e_fep_tests`
- `nix develop --command cargo test --test ux1200_m1_challenger_tests`
- `nix develop --command cargo test --workspace`

Document all changes and test outputs in `handoff.md` in `.agents/worker_ux_m1_r2/`.
When finished, notify orchestrator via `send_message`.

## 2026-09-08T12:04:54Z
You are teamwork_preview_worker assigned to .agents/worker_ux_m1_r2.
Read /home/pl/projects/ivory/.agents/worker_ux_m1_r2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Gate failure: /home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md.
Explorer handoffs:
- /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_1/handoff.md & remediation_report.md
- /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/handoff.md
- /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_3/handoff.md

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement Milestone 1 Iteration 2:
1. Fix reset_with_bus in cpu.rs to resolve solstice reset vector 0x00f88e40 organically to 0o777553140.
2. Support DoubleFloat and signed immediate in TRUNCATE in cpu.rs so cycle 10 executes cleanly.
3. Unconditionally acknowledge reset_request in LifeSupportManager::poll.
4. Add alias = "step-count" to --steps in main.rs.
5. Remove manual PC override in e2e_fep_tests.rs and ensure all challenger tests pass.
6. Verify with cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui, cargo test --test e2e_fep_tests, and cargo test --workspace.
Write handoff to /home/pl/projects/ivory/.agents/worker_ux_m1_r2/handoff.md and report back via send_message.
