# Dispatch — explorer_ux_m4_2 (M4 CLI & Streaming Architect)

## Task Description
You are teamwork_preview_explorer assigned to investigate emulator CLI architecture and design live interactive terminal streaming for Milestone 4.

## Context & Authoritative Sources
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R4).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4 and Feature 13).
- Existing CLI implementation: `crates/xl1200-emu/src/main.rs`
- Existing terminal and life support implementation:
  - `crates/xl1200-emu/src/terminal.rs`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/life_support/queue.rs`

## Objectives & Architecture Questions
1. How does `main.rs` currently handle `--no-gui`, `--send-command`, and the execution loop? How are steps, halts, and poll cycles orchestrated?
2. How should live interactive terminal streaming be integrated under `--ux1200 --no-gui`?
   - Non-blocking stdin reading (e.g. using raw mode, thread channel, or non-blocking polling).
   - Packet injection into `ColdLoadChannel` via `send_char_gated` respecting flow control.
   - Streaming text output from `display_queue` / `OutputAccumulator` to host `stdout`.
   - Handling interactive commands, rubout/backspace, Ctrl-C / exit signals.
3. How can the streaming loop be designed so it runs cleanly both in interactive terminal environments and in automated headless pipelines?
4. Define the concrete code changes required in `main.rs`, `cold_load.rs`, and related modules.

## Completion Criteria
- Produce a detailed architectural design in `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/cli_streaming_architecture_report.md`.
- Produce handoff report in `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/handoff.md`.
- Report completion back to orchestrator via `send_message`.

## 2026-09-08T13:34:02Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m4_2.
Read /home/pl/projects/ivory/.agents/explorer_ux_m4_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically R4 and Acceptance Criteria).
Project plan: /home/pl/projects/ivory/PROJECT.md (Milestone 4).
Investigate crates/xl1200-emu/src/main.rs, terminal.rs, and life_support/cold_load.rs.
Design the live interactive terminal streaming architecture under --ux1200 --no-gui: non-blocking stdin reading, gated packet injection into keyboard_queue, stdout stream flushing from display_queue, and prompt synchronization.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m4_2/cli_streaming_architecture_report.md and handoff.md.
Report back via send_message.
