# BRIEFING — 2026-09-08T15:14:00Z

## Mission
Investigate how to implement the "debugger on halt" facility in xl1200-emu.

## 🔒 My Identity
- Archetype: teamwork_preview_explorer
- Roles: Explorer, Investigator, Synthesizer
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger
- Original parent: 42270162-9396-4973-a9e7-dde6e0be069e
- Milestone: Debugger on Halt Investigation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Strictly adhere to AGENTS.md § 6 (No synthetic guest instructions or fake emitters)
- Keep under ~100 lines (index, not a log)
- 🔒 sections are append-only

## Current Parent
- Conversation ID: 42270162-9396-4973-a9e7-dde6e0be069e
- Updated: not yet

## Investigation State
- **Explored paths**: `crates/xl1200-emu/src/main.rs`, `cpu.rs`, `bus.rs`, `debugger.rs`, `terminal.rs`, `tests/`
- **Key findings**:
  1. Main stepping loop silently breaks on halts and errors out on traps without opening REPL.
  2. Identified missing `u` disassembly alias in `debugger.rs:391`.
  3. Identified terminal guard and background reader teardown requirement prior to starting REPL.
  4. Designed `--debugger-on-halt` CLI flag with interactive TTY default and safe non-TTY fallback.
  5. Specified complete diagnostic summary formatter on `Debugger`.
  6. Analyzed UX1200 early halt at cycle 19-20 (`0o777553163`) where instruction fetch encounters `DataType::Null`.
- **Unexplored areas**: None for debugger on halt facility (fully scoped and documented).

## Key Decisions Made
- Architected structured `format_diagnostic_summary(&self, reason: &str)` on `Debugger`.
- Designed CLI argument `--debugger-on-halt` and default activation logic.
- Identified need for `is_terminal()` check to prevent automated test hangs.
- Authored comprehensive `analysis.md` and 5-component `handoff.md`.

## Artifact Index
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/DISPATCH.md — Task assignment and requirements
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/BRIEFING.md — Persistent agent state
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/progress.md — Liveness heartbeat
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/analysis.md — Full investigation report
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/handoff.md — 5-component handoff report
