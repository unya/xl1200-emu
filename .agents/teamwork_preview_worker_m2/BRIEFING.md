# BRIEFING — 2026-09-05T15:48:00Z

## Mission
Implement and verify Milestone 2: Coprocessor Control Registers & Signal Synchronization in the Ivory emulator (`xl1200-emu`).

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_m2
- Original parent: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Milestone: Milestone 2: Coprocessor Control Registers & Signal Synchronization

## 🔒 Key Constraints
- Exclusive write ownership:
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/xl1200-emu/src/life_support/comm_area.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/src/macivory.rs`
  - `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs` (create new test suite)
- DO NOT modify files outside ownership scope.
- Always add `--no-pager` when running jujutsu commands (`jj`).
- No fake/dummy/mock implementations; authentic state and behavior required.
- Build/test with `nix develop --command cargo test --workspace`.

## Current Parent
- Conversation ID: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Updated: 2026-09-05T15:48:00Z

## Task Summary
- **What to build**:
  1. `%coprocessor-read` (`0o156`) and `%coprocessor-write` (`0o157`) handlers in `cpu.rs` (clock, calendar, console available, wait for event, MacIvory regs, non-destructive host interrupt).
  2. CPU wait unblocking mechanism when `host_to_guest_signals != 0`.
  3. Signal bitmask constants in `comm_area.rs` (`ColdLoadInputSignal`, `ColdLoadOutputSignal`, etc.).
  4. Signal assertion on keystroke deposit in `cold_load.rs`.
  5. Signal polling and channel dispatch in `LifeSupportManager::poll()`.
  6. Authentic guest signal acknowledgment and assertion in `macivory.rs`.
  7. Comprehensive unit and integration tests in `tests/m2_coprocessor_signal_tests.rs`.
- **Success criteria**: 100% tests pass via `nix develop --command cargo test --workspace`, zero regressions, authentic signal transitions.
- **Interface contracts**: PROJECT.md & report.md
- **Code layout**: PROJECT.md § Code Layout

## Key Decisions Made
- Dispatched `%coprocessor-read` and `%coprocessor-write` on canonical opcodes `0o156` and `0o157` per `opdef.lisp`.
- Implemented bitfield-packed Gregorian calendar clock algorithm in `cpu.rs` matching Genera 8 / VLM specification.
- Ensured non-destructive signal propagation in `%coprocessor-write 0o1010` via bitwise OR with `GUEST_TO_HOST_SIGNALS`.
- Optimized guest bootloader loop to acknowledge keystrokes by clearing bit 0 in `HOST_TO_GUEST_SIGNALS` and asserting bit 1 (`ColdLoadOutputSignal`) in `GUEST_TO_HOST_SIGNALS` via `%coprocessor-write 0o1010` with value 2.
- Integrated multi-channel signal polling and automatic clearing in `LifeSupportManager::poll()`.

## Artifact Index
- `.agents/teamwork_preview_worker_m2/DISPATCH.md` — Assignment instructions
- `.agents/teamwork_preview_worker_m2/BRIEFING.md` — Persistent working memory
- `.agents/teamwork_preview_worker_m2/progress.md` — Liveness heartbeat
- `.agents/teamwork_preview_worker_m2/handoff.md` — 5-component handoff report
- `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs` — Milestone 2 verification test suite

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/cpu.rs`: Coprocessor registers, wait unblock, Gregorian calendar clock
  - `crates/xl1200-emu/src/life_support/comm_area.rs`: Signal bitmask constants & PascalCase aliases
  - `crates/xl1200-emu/src/life_support/mod.rs`: Guest-to-host signal polling and clearing
  - `crates/xl1200-emu/src/life_support/cold_load.rs`: Host-to-guest signal assertion on keystroke deposit
  - `crates/xl1200-emu/src/macivory.rs`: Bootloader keystroke signal clearing and display output signaling
  - `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs`: Comprehensive 10-test verification suite
- **Build status**: PASS (211 passed across workspace)
- **Pending issues**: None

## Quality Status
- **Build/test result**: PASS (cargo test --workspace: 211 passed, 0 failed, 0 warnings in affected files)
- **Lint status**: Clean across modified files
- **Tests added/modified**: 10 tests in `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs`

## Loaded Skills
- None
