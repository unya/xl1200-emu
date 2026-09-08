# Dispatch — worker_ux_m4 (Milestone 4 Implementation Worker)

## Task Description
You are teamwork_preview_worker assigned to implement Milestone 4: Interactive Terminal Streaming & End-to-End Acceptance Suite (`--ux1200 --no-gui`).

## Authoritative Inputs & Specifications
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R4, R5, Acceptance Criteria).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4, Feature 13).
- Explorer reports:
  - `/home/pl/projects/ivory/.agents/explorer_ux_m4_1/spec_report.md` & `handoff.md` (Sun-UX specifications for terminal raw mode, keyboard translation, display opcode escapes, and flow control).
  - `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/cli_streaming_architecture_report.md` & `handoff.md` (CLI architecture, non-blocking stdin reader, stdout streaming, and heartbeat suppression).
  - `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md` & `handoff.md` (Complete 28-test blueprint for `ux1200_terminal_streaming_tests.rs`).

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.
Strictly comply with AGENTS.md § 6: zero synthetic guest instructions, no mock bootloaders, no hardcoded string table injectors, genuine binary execution (`solstice-device.prom`, `IFEP-Kernel`).

## Scope & File Ownership
You exclusively own:
- `crates/xl1200-emu/src/main.rs`:
  - Interactive terminal streaming under `--no-gui` (specifically `--ux1200 --no-gui`).
  - Terminal raw mode guard (`RawTerminalGuard` using `libc::termios` with RAII drop restoration) when running on a TTY.
  - Background non-blocking stdin ingestion thread (`mpsc::channel`) feeding keystrokes into `ColdLoadChannel` via `send_char_gated` with `ascii_to_lispm_ux` (Enter `\r` / `\n` -> `SK_Return` 0o215, DEL / BS -> `SK_Rubout` 0o207, `\x1b` -> `SK_Escape` 0o237).
  - Continuous display output queue draining and stdout streaming with immediate `stdout.flush()`.
  - Suppressing `[*] Cycle progress` heartbeat logs during live terminal streaming to keep output pristine.
  - Clean exit on Ctrl-] (`0x1D`) or Ctrl-C (`0x03`).
- `crates/xl1200-emu/src/life_support/cold_load.rs`:
  - ANSI escape formatting for terminal display:
    - `clsoSetCursorpos`: emit `\x1b[{row};{col}H` (1-indexed ANSI cursor position).
    - `clsoClearRestOfLine`: emit `\x1b[K`.
    - `clsoClearRestOfWindow`: emit `\x1b[J` and fall through to clear current line.
    - `clsoLozengedChar`: emit ANSI reverse video `\x1b[7m{ch}\x1b[0m` (or `[{ch}]` fallback).
    - `clsoBeep`: emit `\x07`.
  - Ensure `send_char` and terminal streaming use `ascii_to_lispm_ux` for Sun-UX personality.
  - Support abstracted output writing / buffer capturing for headless tests.
- `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`:
  - Implement comprehensive automated integration test suite (28 tests across 6 sections per `explorer_ux_m4_3/terminal_test_design_report.md`).
  - Dual-harness architecture: `MockStdioPump` (in-process) + `CliSubprocessRunner` (subprocess CLI invocation).
  - All tests must run non-interactively and complete in seconds.

## Verification Requirements
1. `nix develop --command cargo build --workspace`
2. `nix develop --command cargo test --test ux1200_terminal_streaming_tests`
3. `nix develop --command cargo test --test ux1200_autoboot_tests`
4. `nix develop --command cargo test --test ux1200_diagnostic_tests`
5. `nix develop --command cargo test --test e2e_fep_tests`
6. `./scripts/test_1gb.sh` (must pass 100% across the workspace under 1GB memory limit).
7. `nix develop --command cargo clippy --test ux1200_terminal_streaming_tests` (0 warnings).
8. Commit with `jj commit -m "Implement Milestone 4: interactive terminal streaming and E2E acceptance suite" --no-pager`.

## Deliverables
- Write completion report to `/home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md`.
- Report completion back via `send_message`.
