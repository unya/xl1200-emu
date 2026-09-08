# Dispatch — reviewer_ux_m4_1 (Milestone 4 Reviewer 1)

## Task Description
You are teamwork_preview_reviewer assigned to review Milestone 4 (Interactive Terminal Streaming & Acceptance Suite).

## Authoritative Inputs & Specifications
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R4, R5, and Acceptance Criteria).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4, Feature 13).
- Sun-UX ground truth: `genera-original/sun/sun-ux-support/src/` (`boot.c`, `cold_x.c`, `autoboot.c`, `symbolics_characters.h`, `life.h`, `embed.h`).
- Worker handoff: `/home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md`.
- Implementation files:
  - `crates/xl1200-emu/src/main.rs`
  - `crates/xl1200-emu/src/terminal.rs`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`

## Review Objectives
1. Review implementation against Sun-UX specifications:
   - `RawTerminalGuard` using `libc::termios` with RAII Drop restoration.
   - Non-blocking stdin reader background thread with `mpsc::channel`.
   - Gated packet injection into `ColdLoadChannel` via `send_char_gated` with `ascii_to_lispm_ux` (Enter `\r`/`\n` -> `SK_Return` 0o215, DEL -> `SK_Rubout` 0o207, `\x1b` -> `SK_Escape` 0o237).
   - Display queue polling and stdout stream flushing.
   - ANSI escape sequences for display opcodes: `clsoSetCursorpos` (`\x1b[{row};{col}H`), `clsoClearRestOfLine` (`\x1b[K`), `clsoClearRestOfWindow` (`\x1b[J`), `clsoLozengedChar` (`\x1b[7m{ch}\x1b[0m`), `clsoBeep` (`\x07`).
   - Clean exit on Ctrl-] (`0x1D`) and Ctrl-C (`0x03`).
2. Run tests and verify:
   - `nix develop --command cargo test --test ux1200_terminal_streaming_tests`
   - `nix develop --command cargo test --test ux1200_autoboot_tests`
   - `nix develop --command cargo test --test ux1200_diagnostic_tests`
   - `./scripts/test_1gb.sh`
   - `nix develop --command cargo clippy --test ux1200_terminal_streaming_tests`
3. Write formal verdict (`APPROVE` or `REQUEST_CHANGES`) to `/home/pl/projects/ivory/.agents/reviewer_ux_m4_1/handoff.md`.

## 2026-09-08T13:53:18Z
You are teamwork_preview_reviewer assigned to .agents/reviewer_ux_m4_1.
Read /home/pl/projects/ivory/.agents/reviewer_ux_m4_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md.
Review Milestone 4 against Sun-UX specs (boot.c, cold_x.c, autoboot.c, symbolics_characters.h):
- Verify RawTerminalGuard termios raw mode and RAII drop restoration.
- Verify NonBlockingStdinReader with mpsc::channel.
- Verify character injection into ColdLoadChannel via send_char_gated with ascii_to_lispm_ux (Enter -> SK_Return 0o215, DEL -> SK_Rubout 0o207, Escape -> 0o237).
- Verify display queue draining and stdout flushing with ANSI escape sequences (SetCursorpos, ClearRestOfLine, ClearRestOfWindow, LozengedChar, Beep).
- Verify suppression of [*] Cycle progress heartbeats in streaming mode and clean exit on Ctrl-] (0x1D) and Ctrl-C (0x03).
Run tests and write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
