# BRIEFING — 2026-09-08T15:38:00Z

## Mission
Implement debugger-on-halt facility in xl1200-emu, diagnose and resolve UX1200 early halt (cycle 19-20 / 0o777553163), and progress through authentic FEP autoboot and world loading from disk.

## 🔒 My Identity
- Archetype: teamwork_preview_orchestrator
- Roles: orchestrator, user_liaison, human_reporter, successor
- Working directory: /home/pl/projects/ivory/.agents/orchestrator_6
- Original parent: parent
- Original parent conversation ID: 806d58f1-5e69-44c3-8aac-ed9439f23603

## 🔒 My Workflow
- **Pattern**: Project
- **Scope document**: /home/pl/projects/ivory/PROJECT.md
1. **Decompose**: Decompose requirements into milestones (M1: Debugger on Halt, M2: UX1200 Early Halt Resolution, M3: Autoboot & Disk/SCSI World Loading, M4: Final Verification & Test Suite Hardening)
2. **Dispatch & Execute**:
   - For each milestone: 3 Explorers -> 1 Worker -> 2 Reviewers + 2 Challengers + 1 Auditor -> Gate check.
3. **On failure**: Retry -> Replace -> Skip -> Redistribute -> Redesign
4. **Succession**: Self-succeed at 16 spawns.
- **Work items**:
  1. M1: Debugger on Halt Facility [done]
  2. M2: Diagnose & Resolve UX1200 Early Halt [in-progress]
  3. M3: Autoboot & World Loading via Disk/SCSI [pending]
  4. M4: Final Verification & Test Suite Hardening [pending]
- **Current phase**: 2 - Milestone 2 Execution
- **Current focus**: Milestone 2 Worker implementation

## 🔒 Key Constraints
- NEVER write, modify, or create source code files directly.
- NEVER run build/test commands yourself — require workers to do so.
- NEVER investigate or explore the problem at the code level — dispatch Explorers.
- File-editing tools ONLY for metadata/state files (.md) in your .agents/ folder.
- Follow AGENTS.md § 6: NO synthetic guest code, NO mock bootloaders, NO fake prompt emitters.
- Tests must run within 1GB host memory ceiling via `./scripts/test_1gb.sh`.
- Never reuse a subagent after it has delivered its handoff — always spawn fresh.
- For Ivory architecture (40-bit tagged), always use the "i-" subsystems such as "i-sys", "i-compiler", "i-system", etc. Do not reference or confuse 3600/L-machine ("l-sys", etc.) files for Ivory hardware behavior.

## Current Parent
- Conversation ID: 806d58f1-5e69-44c3-8aac-ed9439f23603
- Updated: not yet

## Key Decisions Made
- Initialized orchestrator_6 session following user request.
- Decomposed scope into 4 sequential milestones.
- Completed survey phase: Explorer 1 (debugger REPL hooks), Explorer 2 (cycle 19-20 early halt root cause), Explorer 3 (disk image partition & channel fixes).
- Updated PROJECT.md with full feature inventory (17 features across 4 milestones).
- Milestone 1: Passed 100% (Worker, Reviewer 1, Reviewer 2, Challenger 1 [14 tests], Challenger 2 [21 tests], Forensic Auditor [CLEAN]).
- Dispatched Worker for Milestone 2 (`597c4b80-e848-49bd-b8c9-d5e765e46d9e`).

## Team Roster
| Agent | Type | Work Item | Status | Conv ID |
|---|---|---|---|---|
| explorer_v6_debugger | teamwork_preview_explorer | Survey debugger REPL & halt hooks | completed | 48757652-90a8-41a6-8a5b-15aa37a8f79d |
| explorer_v6_ux_halt | teamwork_preview_explorer | Survey cycle 19-20 early halt | completed | 7815a576-9555-4c6c-8dc4-70897a8e797a |
| explorer_v6_world_load | teamwork_preview_explorer | Survey disk/SCSI autoboot & world load | completed | 158b268c-5862-4934-805f-48d8035e9482 |
| worker_v6_m1 | teamwork_preview_worker | Implement Debugger on Halt Facility | completed | a9cdc53c-5b36-419e-81cc-c80532913a95 |
| reviewer_v6_m1_1 | teamwork_preview_reviewer | M1 Reviewer 1 | completed | a5756491-2def-40e4-8919-50fa03f8bb27 |
| reviewer_v6_m1_2 | teamwork_preview_reviewer | M1 Reviewer 2 | completed | 8826529a-4367-4ba1-b8b3-5d6035884774 |
| challenger_v6_m1_1 | teamwork_preview_challenger | M1 Challenger 1 | completed | 628bc80b-bcfd-466f-a41e-9bf8f3d55bb1 |
| challenger_v6_m1_2 | teamwork_preview_challenger | M1 Challenger 2 | completed | f9fc40b4-b549-4067-abdd-75c66099451e |
| auditor_v6_m1_1 | teamwork_preview_auditor | M1 Forensic Auditor | completed | 58325578-bead-4b80-91a5-7d437436d5a3 |
| worker_v6_m2 | teamwork_preview_worker | Implement UX1200 Early Halt Resolution | in-progress | 597c4b80-e848-49bd-b8c9-d5e765e46d9e |

## Succession Status
- Succession required: no
- Spawn count: 10 / 16
- Pending subagents: 597c4b80-e848-49bd-b8c9-d5e765e46d9e
- Predecessor: none
- Successor: not yet spawned

## Active Timers
- Heartbeat cron: task-18
- Safety timer: none

## Artifact Index
- /home/pl/projects/ivory/.agents/orchestrator_6/BRIEFING.md — Persistent state
- /home/pl/projects/ivory/.agents/orchestrator_6/DISPATCH.md — Dispatch instructions
- /home/pl/projects/ivory/.agents/orchestrator_6/plan.md — Detailed execution plan
- /home/pl/projects/ivory/.agents/orchestrator_6/progress.md — Progress and heartbeat tracking
- /home/pl/projects/ivory/.agents/orchestrator_6/GATE_STATUS.md — Gate verdicts
- /home/pl/projects/ivory/PROJECT.md — Global project scope
