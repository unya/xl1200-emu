# Dispatch — challenger_ux_m4_1 (Milestone 4 Challenger 1)

## Task Description
You are teamwork_preview_challenger assigned to empirically stress-test Milestone 4 (Interactive Terminal Streaming).

## Authoritative Inputs & Specifications
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R4, R5).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4).
- Worker handoff: `/home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md`.
- Target files: `crates/xl1200-emu/src/terminal.rs`, `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/main.rs`.

## Stress Testing Objectives
1. Stress-test terminal raw mode and non-blocking stdin ingestion:
   - Rapid-fire stdin bursts (1000+ characters, mixed ASCII, multi-byte UTF-8, escape sequences).
   - High-throughput queue saturation and backpressure recovery without memory stomping.
   - Channel reader thread clean shutdown on drop or sender disconnect.
2. Stress-test Cold Load display streaming output:
   - Rapid cursor repositioning (`clsoSetCursorpos`) at terminal boundaries (`(0, 0)`, `(79, 23)`, out-of-bounds).
   - Massive screen clear bursts (`clsoClearRestOfWindow` + `clsoClearRestOfLine`).
   - ANSI reverse video formatting on rapid lozenged character bursts.
3. Validate memory compliance under `./scripts/test_1gb.sh`.
4. Write challenge report and formal verdict (`APPROVE` or `REQUEST_CHANGES`) to `/home/pl/projects/ivory/.agents/challenger_ux_m4_1/handoff.md`.
5. Report back via `send_message`.

## 2026-09-08T13:53:18Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m4_1.
Read /home/pl/projects/ivory/.agents/challenger_ux_m4_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md.
Stress-test Milestone 4:
- Rapid-fire stdin bursts (1000+ chars, mixed ASCII, multi-byte UTF-8, escape sequences).
- Queue saturation and backpressure recovery without memory stomping.
- Rapid cursor repositioning at boundaries, screen clear bursts, and ANSI reverse video.
- Run ./scripts/test_1gb.sh.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
