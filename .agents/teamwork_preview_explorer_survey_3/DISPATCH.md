# Task Assignment: Survey Explorer 3 — Cold Load Console Drawing & Keyboard Queue Interaction

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Mission Area: R3 — Cold Load Console Drawing & Keyboard Queue Interaction

## Objectives
1. Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and `/home/pl/projects/ivory/AGENTS.md` thoroughly.
2. Investigate the Cold Load Console (`ColdLoadChannel`, Type 6 channel) implementation in the workspace (crates like `xl1200-emu`), terminal grid representation (80x24 cells), drawing opcodes processing, banner and prompt (`FEP> `) generation.
3. Investigate the keyboard input queue (`keyboard_input_queue`), how keystrokes are received, formatted, and delivered to the guest/FEP, and how `--send-command` injects commands (e.g. `Show Status`) and verifies they are consumed by the FEP command loop.
4. Investigate the existing CLI interface in `xl1200-emu`:
   - `xl1200-emu --macivory -s 500 -t --no-gui`
   - `xl1200-emu --macivory --send-command "Show Status" -s 1000 -t --no-gui`
   - How tests and verification harnesses are currently set up (`cargo test`).
5. Reference docs & code:
   - `docs/DEVELOPER_GUIDE.md`
   - `docs/reference/macivory/substrate/`
   - `og2/combined-release/sys.sct/sys/cold-load.lisp`, `og2/combined-release/sys.sct/embedding/`
6. Provide a detailed report and inventory of:
   - Current state vs required behavior for Cold Load Channel opcodes, grid drawing, and prompt output.
   - Current state vs required behavior for keyboard input queue, keystroke delivery, and command injection (`--send-command`).
   - Concrete verification test plan and recommendations for the implementation plan.

## Output Requirements
Write your detailed report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/survey_report.md` and your final handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/handoff.md`.
Send a message when completed.

## 2026-09-05T01:49:45Z
You are Survey Explorer 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Also read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/DISPATCH.md`.
3. Survey R3: Cold Load Console Drawing & Keyboard Queue Interaction:
   - ColdLoadChannel (Type 6) drawing opcodes processing and 80x24 cell terminal grid rendering.
   - Banner and interactive prompt (`FEP> `) detection and rendering.
   - Keyboard input queue (keyboard_input_queue) keystroke formatting, delivery, and consumption.
   - Command injection mechanism (`--send-command "Show Status"`) and verification.
   - Examine current console and keyboard implementation in crates (e.g. xl1200-emu), test runs with `nix develop --command cargo test` and `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`.
   - Consult reference sources: docs/DEVELOPER_GUIDE.md, docs/reference/macivory/substrate/, og2/combined-release/sys.sct/sys/, og2/combined-release/sys.sct/embedding/.
4. Document full findings, gap analysis, test suite strategy, and recommended implementation milestones in `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/survey_report.md` and write your completion handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/handoff.md`.
5. When complete, send a message to parent summarizing your findings and the artifact locations.

