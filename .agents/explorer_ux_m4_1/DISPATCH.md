# Dispatch — explorer_ux_m4_1 (M4 Spec Miner)

## Task Description
You are teamwork_preview_spec_miner assigned to investigate Sun-UX C sources and specifications for interactive terminal streaming and live FEP console interaction (Milestone 4).

## Context & Authoritative Sources
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R4 and Acceptance Criteria).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4 and Feature 13).
- Sun-UX life support implementation: `genera-original/sun/sun-ux-support/src/`
  - `boot.c` (interactive boot and terminal console attachment)
  - `cold_x.c` (X window / terminal console event loop and stream handling)
  - `autoboot.c` (automated stream pump and prompt synchronization)
  - `ivory_embed.c` / `life.h` / `embed.h` (VME life support communication area)
  - `symbolics_characters.h` (keystroke encoding and translations)
- Genera 8.3 UX Installation Guide: `bitsavers/software/genera_8/Genera_8.3_Software_Installation_Guide_for_UX_Family_Machines.pdf`

## Objectives & Research Questions
1. How does Sun-UX attach the terminal console to the running FEP? How does it configure terminal attributes (termios raw mode, echo, non-blocking I/O, SIGINT/SIGQUIT handling)?
2. How does the host read input from stdin and write packets to `keyboard_input_queue`? How does it handle EOF, newline vs carriage return, and special escape sequences?
3. How does the host poll `display_output_queue` and emit output to stdout/stderr? How are drawing opcodes (`clsoDrawChar`, `clsoClearRestOfLine`, `clsoBeep`, etc.) translated to ANSI escape sequences or plain text streaming?
4. What are the flow control, polling intervals, and latency considerations for terminal streaming?

## Completion Criteria
- Produce a detailed technical report in `/home/pl/projects/ivory/.agents/explorer_ux_m4_1/spec_report.md`.
- Produce handoff report in `/home/pl/projects/ivory/.agents/explorer_ux_m4_1/handoff.md`.
- Report completion back to orchestrator via `send_message`.

## 2026-09-08T13:34:02Z
You are teamwork_preview_spec_miner assigned to .agents/explorer_ux_m4_1.
Read /home/pl/projects/ivory/.agents/explorer_ux_m4_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically R4 and Acceptance Criteria).
Project plan: /home/pl/projects/ivory/PROJECT.md (Milestone 4).
Investigate Sun-UX C sources in genera-original/sun/sun-ux-support/src/ (boot.c, cold_x.c, autoboot.c, ivory_embed.c, symbolics_characters.h) and Genera UX documentation for interactive terminal streaming, terminal raw mode, stdin/stdout buffering, drawing opcode formatting, and signal handling.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m4_1/spec_report.md and handoff.md.
Report back via send_message.
