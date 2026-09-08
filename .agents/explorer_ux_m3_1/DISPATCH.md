# Task Assignment: Milestone 3 Explorer 1 (Cold Load Protocol & Spec Mining)

## Role & Objectives
You are `teamwork_preview_spec_miner` assigned to `.agents/explorer_ux_m3_1`.
Investigate the authoritative Sun-UX C sources for the Cold Load stream protocol, display queue packet formats, keyboard input packet formats, and autoboot command execution logic.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3 & Phase 2 Priority)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Sun-UX Ground Truth Sources:
   - `genera-original/sun/sun-ux-support/src/autoboot.c`
   - `genera-original/sun/sun-ux-support/src/cold_x.c`
   - `genera-original/sun/sun-ux-support/src/life.h`
   - `genera-original/sun/sun-ux-support/src/embed.h`
   - `genera-original/sun/sun-ux-support/src/` (search for key translations and drawing opcodes)

## Investigation Scope
1. **Display Output Queue Packet Format**:
   - Extract exact 32-bit word layout: How is opcode packed? (`(word >> 24) & 0xFF` vs little-endian subword bytes).
   - What are all opcode constants? (`clsoDrawChar` = 0, `clsoSetCursorpos` = 1, `clsoClearRestOfLine` = 2, `clsoClearRestOfWindow` = 3, `clsoLozengedChar` = 5, `clsoBeep` = 10 / 0012L).
   - How are coordinates (x, y) packed in `clsoSetCursorpos`?
   - How are character codes and lozenged strings packed?
2. **Keyboard Input Queue Packet Format & Character Translation**:
   - What is `clsoInputChar` opcode? (`0200L` / `0x0080` / `0x80` in `<31:24>`?).
   - How are modifier bits (Shift, Control, Meta, Super, Hyper) packed?
   - What is the exact `ASCIItoLispM` character translation table used in Sun-UX?
     - `\n` -> `SK_Return` (`0215` octal = `141` = `0x8D`?)
     - `\r` -> `SK_Line` (`0212` octal = `138` = `0x8A`?)
     - DEL -> `SK_Rubout` (`0207` octal = `135` = `0x87`?)
     - Backspace, Tab, Escape, arrow keys.
3. **Autoboot Flow Control & Prompt Detection**:
   - In `autoboot.c`, how does the host wait for FEP prompt?
   - What bits in `fepstat` or communication area indicate FEP ready / prompt? (`cursor` bit, `busy` flag, `error` flag, `RunningFEPStatus`).
   - How does `autoboot.c` transmit commands like `"Hello\r"`, `"Show Status\r"`, `"Help\r"`?

## Output
Write your findings and exact C definitions/constants to `spec_report.md` and `handoff.md` in `.agents/explorer_ux_m3_1/`.
Report back via `send_message`.

## 2026-09-08T13:11:20Z
You are teamwork_preview_spec_miner assigned to .agents/explorer_ux_m3_1.
Read /home/pl/projects/ivory/.agents/explorer_ux_m3_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (R3 & Phase 2 Priority).
Project plan: /home/pl/projects/ivory/PROJECT.md.
Investigate Sun-UX C sources (genera-original/sun/sun-ux-support/src/autoboot.c, cold_x.c, life.h, embed.h) for Cold Load stream protocol, display queue opcodes, keyboard input queue clsoInputChar, ASCIItoLispM mapping, and autoboot prompt detection.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m3_1/spec_report.md and handoff.md.
Report back via send_message.
