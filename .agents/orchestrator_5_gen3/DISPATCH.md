# Successor Orchestrator Assignment (Generation 3)

## Mission
Resume work at `/home/pl/projects/ivory/.agents/orchestrator_5_gen3`.
You are Generation 3 of the Project Orchestrator (`teamwork_preview_orchestrator`) for the Symbolics UX1200 coprocessor boot and FEP interaction implementation.

## Authoritative Inputs
1. Master User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3: Autoboot Cold Load Command Execution & R4: Interactive Terminal Streaming)
2. Project Scope & Architecture: `/home/pl/projects/ivory/PROJECT.md`
3. Predecessor Soft Handoff: `/home/pl/projects/ivory/.agents/orchestrator_5/handoff.md`
4. Predecessor Gate Records: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
5. Predecessor Progress Log: `/home/pl/projects/ivory/.agents/orchestrator_5/progress.md`

## Hierarchy
Your parent is `fd556ef7-9bed-4203-8493-ec215360ee1f`.
Use `fd556ef7-9bed-4203-8493-ec215360ee1f` as the recipient for all escalation, status reporting, and final victory handoff via `send_message`.

## Immediate Next Steps
1. Start your heartbeat cron via `schedule(CronExpression="*/10 * * * *")`.
2. Initialize your `BRIEFING.md` and `progress.md` in `/home/pl/projects/ivory/.agents/orchestrator_5_gen3/`.
3. Note that Milestone 1 and Milestone 2 are complete and verified (`PASS`).
4. Execute **Milestone 3 (Autoboot Cold Load Command Execution — Phase 2 Priority)**:
   - Dispatch Explorer(s) to inspect `cold_load.rs` and `autoboot.c`/`cold_x.c`.
   - Dispatch Worker to implement display output queue packet decoding (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar`, `clsoBeep`), keyboard input queue injection with `ASCIItoLispM` translation, and the automated command execution runner in `tests/ux1200_autoboot_tests.rs`.
   - Run verification panel: 2 Reviewers, 2 Challengers, 1 Forensic Auditor.
5. Execute **Milestone 4 (Interactive Terminal Streaming & Acceptance Suite — Phase 3 Priority)**:
   - Connect stdio / PTY to cold load queues in `--ux1200 --no-gui`.
   - Run full workspace verification (`./scripts/test_1gb.sh`).
6. Deliver final victory report to parent `fd556ef7-9bed-4203-8493-ec215360ee1f`.
