# Task Assignment: Life Support & Cold Load Console Infrastructure Investigation

You are `teamwork_preview_explorer` in `.agents/survey_ux_emu_life_support`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Investigate the current life-support, coprocessor boot, and cold load console infrastructure in `crates/xl1200-emu`:
1. Examine `crates/xl1200-emu/src/life_support.rs`, `cpu.rs`, `main.rs`, and `tests/e2e_fep_tests.rs`.
2. How is `HostPersonality` defined and handled? Check `HostPersonality::MacIvory` vs adding `HostPersonality::UX1200` (`SystemTypeUX1200S = 0o1012`).
3. How is `embCommunicationArea` setup in memory (`0o001011000`), what fields exist, and how are `device_prom_reset_request_count`, `fep_status`, `fep_busy`, `fep_error`, `host_to_guest_signals`, and `guest_to_host_signals` managed?
4. How does `ColdLoadChannel` (channel type 6) currently decode drawing commands and buffer text? How does `keyboard_input_queue` accept keystrokes?
5. How does CLI currently run `--macivory`, `--send-command`, `--no-gui`? How should `--ux1200` be added to CLI and test harnesses for diagnostic mode, autoboot scripting, and PTY/interactive streaming?

## Output
Write your detailed exploration report to:
`/home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md`
And write `handoff.md` summarizing your findings.
When done, send a message to orchestrator parent with the report path.

## 2026-09-08T11:03:56Z
You are teamwork_preview_explorer assigned to .agents/survey_ux_emu_life_support.
Read /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Investigate current life-support and cold load console infrastructure in crates/xl1200-emu (life_support.rs, cpu.rs, main.rs, tests/e2e_fep_tests.rs), HostPersonality extensions for UX1200, EMB-COMMUNICATION-AREA fields, ColdLoadChannel queues, and CLI flags.
Write report to /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md and handoff to handoff.md.
Report back to parent via send_message when done.
