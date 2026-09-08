# Dispatch — challenger_ux_m4_2 (Milestone 4 Challenger 2)

## Task Description
You are teamwork_preview_challenger assigned to empirically stress-test Milestone 4 CLI execution and subprocess pipelines.

## Authoritative Inputs & Specifications
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R4, R5, Acceptance Criteria).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4).
- Worker handoff: `/home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md`.
- Target CLI: `crates/xl1200-emu/src/main.rs` binary (`xl1200-emu`).

## Stress Testing Objectives
1. Stress-test subprocess CLI invocation across diverse argument combinations:
   - `--ux1200 --no-gui` with piped stdin and EOF.
   - `--ux1200 --no-gui --send-command "Show Status" -s 500 -t`.
   - Rapid pipeline bursts through stdin pipe.
   - Signal handling and clean termination without orphaned child processes or zombie threads.
2. Validate that authentic Solstice firmware loads and executes from CLI without crash, stack corruption, or illegal opcode traps.
3. Validate memory compliance under `./scripts/test_1gb.sh`.
4. Write challenge report and formal verdict (`APPROVE` or `REQUEST_CHANGES`) to `/home/pl/projects/ivory/.agents/challenger_ux_m4_2/handoff.md`.
5. Report back via `send_message`.

## 2026-09-08T13:53:18Z
You are teamwork_preview_challenger assigned to .agents/challenger_ux_m4_2.
Read /home/pl/projects/ivory/.agents/challenger_ux_m4_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md.
Stress-test Milestone 4 CLI execution:
- Subprocess CLI invocations across diverse argument combinations (--ux1200 --no-gui, piped stdin, --send-command, timeouts).
- Signal handling, clean termination without orphaned child processes or zombie threads.
- Authentic firmware loading and execution from CLI.
- Run ./scripts/test_1gb.sh.
Write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.
