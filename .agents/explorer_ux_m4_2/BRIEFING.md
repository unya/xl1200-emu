# BRIEFING — 2026-09-08T13:38:00Z

## Mission
Investigate emulator CLI architecture and design live interactive terminal streaming under `--ux1200 --no-gui`.

## 🔒 My Identity
- Archetype: explorer
- Roles: explorer, investigator, architect
- Working directory: /home/pl/projects/ivory/.agents/explorer_ux_m4_2
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 4 (UX1200 Terminal Streaming & Interactive Shell)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Prohibit synthetic guest code or mock execution
- Only write metadata and reports inside `.agents/explorer_ux_m4_2/`
- Propose architecture for non-blocking stdin, gated packet injection, stdout stream flushing, prompt synchronization
- Report back via send_message to parent (id: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2, name: parent)

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/main.rs`: Execution loop, stepping, `--send-command`, heartbeat logging.
  - `crates/xl1200-emu/src/life_support/cold_load.rs`: Display packet decoding, `send_char_gated`, `ascii_to_lispm_ux`, `AutobootRunner`.
  - `crates/xl1200-emu/src/gui/terminal.rs` & `life_support/terminal.rs`: `TerminalState`, cell grid, ANSI escape codes.
  - `genera-original/sun/sun-ux-support/src/`: `autoboot.c`, `cold_x.c`, `symbolics_characters.h`.
  - `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`: Milestone 3 test harness.
- **Key findings**:
  - Headless `--no-gui` loop lacks standard input polling; users cannot type into the running FEP console.
  - Periodic heartbeat logs (`[*] Cycle progress: ...`) interleave with guest display output, corrupting prompts.
  - `send_char` in `cold_load.rs` uses MacIvory translation instead of `ascii_to_lispm_ux`, bypassing flow control.
  - Designed RAII `RawTerminalGuard` using `libc::termios` and threaded `NonBlockingStdinReader`.
- **Unexplored areas**: None remaining for this scope.

## Key Decisions Made
- Designed dedicated `crates/xl1200-emu/src/terminal.rs` module for raw mode, reader thread, and streamer.
- Specified gated packet injection respecting `fep_status == Running && !fep_busy && !fep_error && space > 0`.
- Outlined stdout stream flushing with `\r\n` newline expansion, ANSI line clearing (`\x1b[K`), and window clearing (`\x1b[J`).
- Defined dual-mode behavior for interactive TTY vs non-TTY pipelines (CI/pipes).

## Artifact Index
- `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/DISPATCH.md` — Task assignment and instructions
- `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/BRIEFING.md` — Persistent situational awareness
- `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/cli_streaming_architecture_report.md` — Master architectural design report
- `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/handoff.md` — 5-component formal handoff report
