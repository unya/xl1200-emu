# Task Assignment: Milestone 3 Explorer 3 — Z8530 SCC UART, Domino 8032 & Headless Console

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m3_3/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m3_3/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m3_3/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Investigate and design `crates/xl1200-emu/src/hw/uart_z8530.rs` and `crates/xl1200-emu/src/hw/domino_8032.rs`:
1. Zilog Z8530 SCC register mapping and architecture:
   - Base address `0x00880200` (Control and Data ports for Channel A and Channel B).
   - Write registers WR0–WR15 (WR0 command/pointer, WR3 rx params, WR4 clock mode, WR5 tx params, WR11 clock control, WR12/13 baud rate time constant TC=14 for 9600 baud 8N1 with 4.9152MHz clock, WR14 misc control).
   - Read registers RR0–RR15 (RR0 rx char available bit 0, tx buffer empty bit 2; RR1 special conditions; RR8 rx data buffer).
   - Polled non-blocking transmission and reception lifecycle.
2. Host backend abstraction for UART (stream, stdio, in-memory buffers for testing).
3. Domino 8032 microcontroller & NXP1000 headless console:
   - Front panel 2-position Debug Switch toggle (`Normal` vs `Debug`).
   - ASCII `Ctrl-_` Symbolics escape code translation table (ABORT, RESUME, COMPLETE, BACKSPACE, END, ESCAPE, REFRESH, HELP, FUNCTION, SELECT, etc.).
   - Sticky modifier handling (Ctrl, Meta, Shift).
4. Integration with `HardwareManager` and bus routing.
5. Write your detailed technical recommendations to `/home/pl/projects/ivory/.agents/explorer_m3_3/report.md` and handoff report to `handoff.md`.
