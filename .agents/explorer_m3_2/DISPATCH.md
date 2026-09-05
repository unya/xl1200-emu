# Task Assignment: Milestone 3 Explorer 2 — Console SLB Packet Queue & Keyboard Scan Code Engine

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m3_2/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m3_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m3_2/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Investigate and design `crates/xl1200-emu/src/hw/console_slb.rs`:
1. SLB 16-bit packet protocol structure:
   - Command byte bits `<15:8>`, Packet Type in bits `<14:12>`, Data byte in bits `<7:0>`.
   - Packet types: `%TYPE-MOUSE-SWITCH` (0), `%TYPE-MOUSE-MOVE` (1), `%TYPE-ALL-KEYS-UP` (2), `%TYPE-STATUS` (3), `%TYPE-KEY-DOWN` (4, 0x4000 | code), `%TYPE-KEY-UP` (5, 0x5000 | code), `%TYPE-SERIAL-WINDOW` (6), `%TYPE-SERIAL-IN` (7).
2. Physical keyboard matrix and 88-key Symbolics scan code table (`define-keyboard-layout :symbolics`, octal `#o000`–`#o127`).
3. Hawley 3-button mouse tracker with button bit-reversal rotation lookup (`#o73516240`).
4. SLB packet ring buffer and polling interface for cold load character reads (`sys:cold-load-stream-read-hardware-character`).
5. Memory address mapping and integration into `HardwareManager`.
6. Write your detailed technical recommendations to `/home/pl/projects/ivory/.agents/explorer_m3_2/report.md` and handoff report to `handoff.md`.

## 2026-09-05T20:48:03Z
You are Milestone 3 Explorer 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m3_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Investigate and design `crates/xl1200-emu/src/hw/console_slb.rs`:
- SLB 16-bit packet protocol structure (command byte 15:8, type 14:12, data 7:0).
- Packet types (%TYPE-KEY-DOWN 0x4000 | code, %TYPE-KEY-UP 0x5000 | code, %TYPE-MOUSE-MOVE, %TYPE-MOUSE-SWITCH).
- 88-key Symbolics keyboard scan code mapping table (#o000-#o127).
- Hawley 3-button mouse tracker with button bit-reversal rotation lookup (#o73516240).
- SLB packet ring buffer and cold load character stream polling.
Write your report to `/home/pl/projects/ivory/.agents/explorer_m3_2/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m3_2/handoff.md`.
When done, message your parent with your summary.
