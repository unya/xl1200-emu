# BRIEFING — 2026-09-05T20:00:15Z

## Mission
Implement standalone XL1200 / NXP1000 hardware platform emulation in `xl1200-emu`, executing authentic FEP 3.30 boot PROMs (`ivory-fep-roms/fep330/rom.dump`), booting from a synthetic or authentic FEP filesystem disk image containing `IFEP-Kernel`, implementing either SCSI or ESDI storage as determined by ROM routine analysis while stubbing the other, and providing dual support for the physical B/W video framebuffer and serial UART console.

## 🔒 My Identity
- Archetype: orchestrator
- Roles: orchestrator, user_liaison, human_reporter, successor
- Working directory: /home/pl/projects/ivory/.agents/orchestrator_3/
- Original parent: parent
- Original parent conversation ID: 6d28366e-871d-4323-9208-28e5679132c2

## 🔒 My Workflow
- **Pattern**: Project
- **Scope document**: /home/pl/projects/ivory/PROJECT.md
1. **Decompose**: Survey via 3 Explorers (including spec miner for ROM / FEP FS / storage probing), synthesize into Feature Inventory in PROJECT.md, decompose into milestones (FEP filesystem disk tooling, storage controller emulation, physical console & serial UART, authentic boot integration), spawn sub-orchestrator per milestone and E2E Testing Orchestrator.
2. **Dispatch & Execute** (pick ONE):
   - **Direct (iteration loop)**: For each milestone: Explorer(3) -> Worker(1) -> Reviewer(2) -> Challenger(2) -> Auditor(1) -> Gate check.
   - **Delegate (sub-orchestrator)**: Delegate milestones to sub-orchestrators.
3. **On failure** (in this order):
   - Retry: nudge stuck agent or re-send task
   - Replace: spawn fresh agent with partial progress
   - Skip: proceed without (only if non-critical)
   - Redistribute: split stuck agent's remaining work
   - Redesign: re-partition decomposition
   - Escalate: report to parent (sub-orchestrators only, last resort)
4. **Succession**: Self-succeed at 16 spawns, write handoff.md, spawn successor.
- **Work items**:
  1. Survey & Architecture Mapping [in-progress]
  2. E2E Testing Track [pending]
  3. Milestone 1: FEP Filesystem Disk Image Tooling & Generator [pending]
  4. Milestone 2: Storage Subsystem Emulation (SCSI / ESDI) [pending]
  5. Milestone 3: Dual Physical Console & Serial UART Emulation [pending]
  6. Milestone 4: Authentic Reset & Boot Execution Integration [pending]
- **Current phase**: 0 (Survey)
- **Current focus**: Survey phase via 3 Explorers

## 🔒 Key Constraints
- NEVER write, modify, or create source code files directly.
- NEVER run build/test commands yourself — require workers to do so.
- NEVER investigate or explore the problem at the code level — dispatch Explorers for technical investigation.
- Adhere strictly to AGENTS.md (no synthetic guest code / mock string emitters for platform verification, Jujutsu --no-pager, worklog in .agents/worklog/, todos in .agents/todos/, Nix devshell).
- Never reuse a subagent after it has delivered its handoff — always spawn fresh.

## Current Parent
- Conversation ID: 6d28366e-871d-4323-9208-28e5679132c2
- Updated: not yet

## Key Decisions Made
- Initiating survey phase with 3 parallel explorers to investigate:
  1. FEP 3.30 Boot ROM (`ivory-fep-roms/fep330/rom.dump`, entry `0o777400100`, hardware device probe sequence for SCSI vs ESDI, console/UART output routines).
  2. FEP filesystem format, disk structures (volume header, partition map, directory table, boot blocks, block checksums, IFEP-Kernel packaging).
  3. Hardware console and UART specifications (B/W video framebuffer memory mapping, raster registers, keyboard, UART controller/registers for NXP1000/XL1200).

## Team Roster
| Agent | Type | Work Item | Status | Conv ID |
|-------|------|-----------|--------|---------|
| survey_rom_explorer | teamwork_preview_spec_miner | FEP 3.30 Boot ROM & Storage Probing | completed | b79dca57-9fc8-4b83-b2ec-462017c13c7e |
| survey_fs_explorer | teamwork_preview_spec_miner | FEP Filesystem Specification & Tooling | completed | 8851946a-2aac-47ea-abc8-47518839291d |
| survey_console_explorer | teamwork_preview_explorer | Physical Framebuffer & Serial UART Spec | completed | 4c8d5a66-084f-4897-847d-6235466df084 |
| e2e_test_writer_1 | teamwork_preview_test_writer | E2E Test Suite Creation (Tiers 1-4) | completed | f4f1eba7-6491-4b35-a0ac-d647213738c4 |
| explorer_m1_1 | teamwork_preview_explorer | M1: Crate Architecture, Geometry & Labels | completed | 7f5fd6d8-a28e-49ab-abe3-c41240595f20 |
| explorer_m1_2 | teamwork_preview_explorer | M1: Directory, Extents & System Files | completed | 550df7d9-33eb-456c-943c-7c7d97876318 |
| explorer_m1_3 | teamwork_preview_explorer | M1: Kernel Packaging, CLI & Verification | completed | 8de50455-5225-4f79-9781-b6276197e1c0 |
| worker_m1 | teamwork_preview_worker | M1: Implement crates/ivory-disk | in-progress | fbd73c21-4ecc-4f74-8edf-3be113df4639 |

## Succession Status
- Succession required: no
- Spawn count: 8 / 16
- Pending subagents: f4f1eba7-6491-4b35-a0ac-d647213738c4, fbd73c21-4ecc-4f74-8edf-3be113df4639
- Predecessor: none
- Successor: not yet spawned

## Active Timers
- Heartbeat cron: 3c3d6a80-4886-4806-bb23-152a44c9b00e/task-16
- Safety timer: none
- On succession: kill all timers before spawning successor
- On context truncation: run `manage_task(Action="list")` — re-create if missing

## Artifact Index
- /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md — Authoritative user requirements
- /home/pl/projects/ivory/.agents/orchestrator_3/DISPATCH.md — Initial dispatch instructions
- /home/pl/projects/ivory/.agents/orchestrator_3/BRIEFING.md — Persistent working memory
- /home/pl/projects/ivory/.agents/orchestrator_3/progress.md — Liveness & execution progress
- /home/pl/projects/ivory/PROJECT.md — Master project architecture and feature inventory
