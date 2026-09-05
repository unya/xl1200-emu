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
| worker_m1 | teamwork_preview_worker | M1: Implement crates/ivory-disk | completed | fbd73c21-4ecc-4f74-8edf-3be113df4639 |
| reviewer_m1_1 | teamwork_preview_reviewer | M1 Reviewer 1 (Label & Block) | completed | a2fd840e-058a-43b1-a968-d302c177c132 |
| reviewer_m1_2 | teamwork_preview_reviewer | M1 Reviewer 2 (FS, Kernel & CLI) | completed | 9a0ad517-9893-4ef8-bd6f-1bfd38bb6abd |
| challenger_m1_1 | teamwork_preview_challenger | M1 Challenger 1 (Adversarial Tests) | completed | 178b9d4d-4f32-4df0-a069-25a09ccf0b74 |
| challenger_m1_2 | teamwork_preview_challenger | M1 Challenger 2 (Kernel & Roundtrip) | completed | 26be371f-5512-46d4-a93e-49edeecbc3d4 |
| auditor_m1_1 | teamwork_preview_auditor | M1 Forensic Integrity Auditor | completed | f947ed02-b825-48db-a4df-de4c49e45f7d |
| explorer_m2_1 | teamwork_preview_explorer | M2: WD33C93 Registers & State Machine | completed | 97d770bf-739d-4412-ad76-cf9557f90ce7 |
| explorer_m2_2 | teamwork_preview_explorer | M2: SCSI CDB & DMA Block Transfer | completed | 2ae6c015-a9ef-4548-b425-c1984b120e84 |
| explorer_m2_3 | teamwork_preview_explorer | M2: ESDI Stub, Bus Interconnect & Integration | completed | 68bb00d3-f485-49e3-bd8d-243bd09c660d |
| worker_m2 | teamwork_preview_worker | M2: Implement Storage Subsystem | completed | db0a4ae3-7632-437e-9fa1-3ccb8c26c748 |
| reviewer_m2_1 | teamwork_preview_reviewer | M2 Reviewer 1 (SCSI WD33C93) | completed | 3aa8a570-3315-44ba-ad95-faa951de733f |
| reviewer_m2_2 | teamwork_preview_reviewer | M2 Reviewer 2 (ESDI & Bus) | completed | 3555620a-3922-4624-a19b-a284ffc23620 |
| challenger_m2_1 | teamwork_preview_challenger | M2 Challenger 1 (CDB & Boundaries) | completed | bde63515-f73d-4583-aee0-0a0727786610 |
| challenger_m2_2 | teamwork_preview_challenger | M2 Challenger 2 (DMA & Bitwise) | completed | 29ebc7b7-4430-4dfc-98f5-8ff8fd879f96 |
| auditor_m2_1 | teamwork_preview_auditor | M2 Forensic Integrity Auditor | completed | 188044e9-d558-4dfe-a27f-112c1c16a2ad |
| explorer_m3_1 | teamwork_preview_explorer | M3: Framebuffer & Dirty Page Tracking | completed | 331bb6fb-db60-4cf9-ace4-a09e8af5f14c |
| explorer_m3_2 | teamwork_preview_explorer | M3: Console SLB Packet Queue & Keycodes | completed | 9852588b-ba70-4908-b305-2acb52963a34 |
| explorer_m3_3 | teamwork_preview_explorer | M3: Z8530 UART, Domino & Headless | completed | 688c42d6-a879-4169-a84c-0329837b978e |
| worker_m3 | teamwork_preview_worker | M3: Implement Framebuffer, SLB, UART & Domino | completed | d7a23426-706f-4af6-9b80-92d45f515a3a |
| reviewer_m3_1 | teamwork_preview_reviewer | M3 Reviewer 1 (FB & SLB) | completed | 1ec79e12-c55f-45e7-8b75-f2c55c260892 |
| reviewer_m3_2 | teamwork_preview_reviewer | M3 Reviewer 2 (UART & Interconnect) | completed | d8cefe3e-86f8-4eff-8dfe-972081818c5d |
| challenger_m3_1 | teamwork_preview_challenger | M3 Challenger 1 (FB & SLB Stress) | completed | 14ed1038-850f-4f1c-89cb-399a479d8a6b |
| challenger_m3_2 | teamwork_preview_challenger | M3 Challenger 2 (UART & Interconnect Stress) | completed | 45fc5c49-1001-457a-b1ee-28533e1eca21 |
| auditor_m3_1 | teamwork_preview_auditor | M3 Forensic Integrity Auditor | completed | 7dfcd1ac-3337-4f96-9eb5-4e8cbe00fbe4 |
| explorer_m4_1 | teamwork_preview_explorer | M4: ROM Pipeline, Reset Vector & Indirection | completed | 189a2845-40d8-4af5-bef7-778f9866fbc9 |
| explorer_m4_2 | teamwork_preview_explorer | M4: Full System Integration & CLI | completed | 669d7d00-2abe-4014-8dda-1cfff0c23672 |
| explorer_m4_3 | teamwork_preview_explorer | M4: Boot Execution Tracing & 50k Cycles | completed | 92a8eeda-287d-4ced-8102-16487e3432a9 |
| worker_m4 | teamwork_preview_worker | M4: Implement Reset & Boot Integration | in-progress | 83e72024-ff66-4bc1-b827-e23e0cdd8013 |

## Succession Status
- Succession required: no (orchestrator type is singleton top-level in this environment; managing all milestones directly)
- Current Milestone: Milestone 4 (Implementation Phase)
- Active subagents: 83e72024-ff66-4bc1-b827-e23e0cdd8013

## Active Timers
- Heartbeat cron: 3c3d6a80-4886-4806-bb23-152a44c9b00e/task-255
- Safety timer: none
- On succession: kill all timers before spawning successor
- On context truncation: run `manage_task(Action="list")` — re-create if missing

## Artifact Index
- /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md — Authoritative user requirements
- /home/pl/projects/ivory/.agents/orchestrator_3/DISPATCH.md — Initial dispatch instructions
- /home/pl/projects/ivory/.agents/orchestrator_3/BRIEFING.md — Persistent working memory
- /home/pl/projects/ivory/.agents/orchestrator_3/progress.md — Liveness & execution progress
- /home/pl/projects/ivory/PROJECT.md — Master project architecture and feature inventory
