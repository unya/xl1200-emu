# BRIEFING — 2026-09-08T15:40:00Z

## Mission
Implement Milestone 4: Interactive Terminal Streaming & End-to-End Acceptance Suite (`--ux1200 --no-gui`).

## 🔒 My Identity
- Archetype: teamwork_preview_worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/worker_ux_m4
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 4 (Interactive Terminal Streaming & E2E Acceptance)

## 🔒 Key Constraints
- Anti-Cheating Invariant (AGENTS.md § 6): Strictly genuine execution, zero synthetic guest instructions, no fake string emitters, genuine binary execution (`solstice-device.prom`, `IFEP-Kernel`).
- Memory limit: 1GB host memory limit (`./scripts/test_1gb.sh` / `prlimit --as=1GB`).
- Clean exit on Ctrl-] (0x1D) or Ctrl-C (0x03).
- Jujutsu: always add `--no-pager`.
- Subagent communication: MUST call `send_message` to report results back to caller parent (`bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`).
- Workspace conventions: Write only within `.agents/worker_ux_m4/` for agent files; no `ArtifactMetadata` for workspace files.

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: not yet

## Task Summary
- **What to build**:
  1. `crates/xl1200-emu/src/terminal.rs` & `main.rs`: `RawTerminalGuard` using `libc::termios`, `NonBlockingStdinReader`, interactive terminal streaming loop under `--ux1200 --no-gui`.
  2. `crates/xl1200-emu/src/life_support/cold_load.rs`: ANSI escape formatting (`\x1b[{row};{col}H`, `\x1b[K`, `\x1b[J`, `\x1b[7m{ch}\x1b[0m`, `\x07`), Sun-UX character translation (`ascii_to_lispm_ux`, `lispm_to_ascii_ux`).
  3. `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`: 28 automated integration tests across 6 sections per explorer test design.
- **Success criteria**: All tests pass, `./scripts/test_1gb.sh` passes 100%, zero clippy warnings, jj commit.
- **Interface contracts**: `PROJECT.md` Milestone 4, `ColdLoadChannel`, `EmbCommArea`.
- **Code layout**: `crates/xl1200-emu/src/terminal.rs`, `main.rs`, `cold_load.rs`, `tests/ux1200_terminal_streaming_tests.rs`.

## Key Decisions Made
- Expose `terminal` module in `crates/xl1200-emu/src/terminal.rs` and `lib.rs` for clean separation of terminal RAII guard and async stdin reader.
- In `cold_load.rs`, implement `drain_display_to_writer<W: Write>` and ensure `process_display_word` properly emits ANSI escape sequences.
- In `main.rs`, suppress cycle progress heartbeat during streaming mode to prevent screen corruption, and support Ctrl-] and Ctrl-C for clean exit.

## Artifact Index
- `.agents/worker_ux_m4/DISPATCH.md` — Dispatch instructions
- `.agents/worker_ux_m4/BRIEFING.md` — Situational awareness
- `.agents/worker_ux_m4/progress.md` — Liveness and step tracking
- `.agents/worker_ux_m4/handoff.md` — 5-component handoff report

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/Cargo.toml`: Added libc = "0.2" dependency.
  - `crates/xl1200-emu/src/terminal.rs`: Implemented RawTerminalGuard, NonBlockingStdinReader, StdinEvent.
  - `crates/xl1200-emu/src/lib.rs`: Registered pub mod terminal.
  - `crates/xl1200-emu/src/life_support/cold_load.rs`: ANSI escape formatting, writer draining, Sun-UX character mappings.
  - `crates/xl1200-emu/src/main.rs`: Connected streaming loop, raw mode, non-blocking stdin pump, heartbeat suppression, fallback ROM search.
  - `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`: 28 automated integration tests across 6 sections.
  - `crates/xl1200-emu/tests/ux1200_m2_contention_signal_challenger_tests.rs`: Fixed multi-threaded scheduling race.
  - `PROJECT.md`: Marked Milestone 4 as DONE.
- **Build status**: passed
- **Pending issues**: None

## Quality Status
- **Build/test result**: All 28 ux1200_terminal_streaming_tests passed, all 71 existing UX1200 tests passed, ./scripts/test_1gb.sh 100% passed.
- **Lint status**: 0 warnings in ux1200_terminal_streaming_tests.
- **Tests added/modified**: 28 new tests in `ux1200_terminal_streaming_tests.rs`.

## Loaded Skills
None
