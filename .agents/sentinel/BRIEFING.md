# BRIEFING — 2026-09-05T21:56:00Z

## Mission
Supervise implementation and verification of standalone XL1200 / NXP1000 hardware platform emulation in `xl1200-emu`: authentic FEP 3.30 boot PROMs, FEP filesystem disk image tooling & loading `IFEP-Kernel`, SCSI/ESDI storage controller emulation & stubbing, dual B/W video framebuffer and serial UART console, and authentic reset/boot execution fidelity past 50,000 genuine cycles.

## 🔒 My Identity
- Archetype: sentinel
- Working directory: /home/pl/projects/ivory/.agents/sentinel
- Orchestrator: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Victory Auditor: 22ea5580-e3f2-423f-ad4e-d684aaf41e6b
- Orchestrator (XL1200 Platform Emulation Gen 1): 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Orchestrator (XL1200 Platform Emulation Gen 2): ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Victory Auditor (XL1200 Platform Emulation): [TBD]

## 🔒 Key Constraints
- No technical decisions — relay only
- Victory Audit is MANDATORY before reporting completion
- Must not write code or analyze problems
- Track user requests in ORIGINAL_REQUEST.md
- Run periodic progress and liveness crons
- Require independent victory audit prior to reporting success

## User Context
- **Last user request**: Standalone XL1200 / NXP1000 hardware platform emulation in `xl1200-emu` (FEP 3.30 boot PROMs, FEP filesystem disk tooling, SCSI/ESDI storage, dual B/W video & serial UART, authentic boot flow past 50k cycles).
- **Pending clarifications**: none
- **Delivered results**:
  - Milestone 1 (FEP Filesystem & Disk Image Tooling): COMPLETED & gated (crates/ivory-disk, 54 tests passing).
  - Milestone 2 (Storage Subsystem Emulation): COMPLETED & gated (WD33C93 SCSI, DMA transfer parity on IFEP-Kernel, ESDI stub).
  - Milestone 3 (Dual Physical Console & Serial UART Emulation): COMPLETED & gated (framebuffer, SLB keycodes, Z8530 SCC, Domino 8032, 22 integration tests passing).
  - Milestone 4 (Authentic Reset & Boot Integration): Underway in Gen 2 orchestrator.

## Project Status
- **Phase**: in progress
- **Route**: General (teamwork_preview_orchestrator)
- **Active Orchestrator Directory**: /home/pl/projects/ivory/.agents/orchestrator_3_gen2
- **Active Orchestrator Conversation ID**: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- **Crons**: active (Cron 1: task-26, Cron 2: task-28)

## Victory Audit Status
- **Triggered**: no
- **Verdict**: pending
- **Retry count**: 0

## Artifact Index
- /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md — Authoritative user requirements
- /home/pl/projects/ivory/ORIGINAL_REQUEST.md — Authoritative user requirements (root mirror)
- /home/pl/projects/ivory/.agents/sentinel/BRIEFING.md — Sentinel persistent memory
- /home/pl/projects/ivory/.agents/orchestrator_3/handoff.md — Generation 1 orchestrator handoff
- /home/pl/projects/ivory/.agents/orchestrator_3_gen2/DISPATCH.md — Generation 2 orchestrator dispatch
- /home/pl/projects/ivory/.agents/orchestrator_3_gen2/progress.md — Generation 2 progress ledger
