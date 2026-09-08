# Task Assignment: Sun-UX C Source & Spec Mining

You are `teamwork_preview_spec_miner` in `.agents/survey_ux_spec_miner`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Extract and document the exact specifications, structures, constants, and protocols from Sun-UX life support implementation in `genera-original/sun/sun-ux-support/src/`:
- `boot.c` & `ivory_reset.c`: Boot sequence, hardware reset sequence, PROM load addresses, communication area initialization, host personality codes (`HostPersonality::UX1200`, `SystemTypeUX1200S = 0o1012`), 'EMBD' identifier.
- `test.c`: Diagnostic test logic (test-ivory), `device_prom_reset_request_count`, `fep_status` state transitions (`HaltedFEPStatus` -> `RunningFEPStatus`), error and busy flags, register checks.
- `autoboot.c` & `cold_x.c`: Display output queue packet formats and drawing opcodes (`clsoDrawChar` 0000L, `clsoSetCursorpos` 0001L, `clsoClearRestOfLine` 0002L, `clsoClearRestOfWindow` 0003L, `clsoLozengedChar` 0005L), keyboard input queue format (`clsoInputChar` 0200L), flow control (`!fep_busy` and `!fep_error`), prompt detection.
- `symbolics_characters.h`: `ASCIItoLispM` character translation table and special key definitions (Return, Rubout, etc.).

## Output
Write your comprehensive specification report to:
`/home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md`
And write `handoff.md` summarizing your findings.
When done, send a message to orchestrator parent with the report path.

## 2026-09-08T11:03:56Z
You are teamwork_preview_spec_miner assigned to .agents/survey_ux_spec_miner.
Read /home/pl/projects/ivory/.agents/survey_ux_spec_miner/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Extract specifications, constants, structures, and protocols from Sun-UX life support implementation in genera-original/sun/sun-ux-support/src/ (boot.c, ivory_reset.c, test.c, autoboot.c, cold_x.c, symbolics_characters.h).
Write report to /home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md and handoff to handoff.md.
Report back to parent via send_message when done.
