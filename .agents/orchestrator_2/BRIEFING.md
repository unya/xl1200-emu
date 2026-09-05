# BRIEFING — 2026-09-05T14:40:00Z

## Mission
Implement and verify Extended Ivory Macroinstructions, Coprocessor Signal Synchronization, Bidirectional Authentic IFEP Command Execution, and Test Augmentation for the Symbolics Ivory CPU emulator.

## 🔒 My Identity
- Archetype: orchestrator
- Roles: orchestrator, user_liaison, human_reporter, successor
- Working directory: /home/pl/projects/ivory/.agents/orchestrator_2
- Original parent: parent (Sentinel)
- Original parent conversation ID: 0f099c1a-8d2e-4096-8570-4a10b97b794f

## 🔒 My Workflow
- **Pattern**: Project Pattern (Dual Track: Implementation + E2E Testing)
- **Scope document**: /home/pl/projects/ivory/PROJECT.md
1. **Decompose**:
   - Survey phase: 3 explorers/spec-miners to investigate requirements and authoritative sources.
   - Decomposition: Decompose scope into modular milestones with clear interface contracts.
   - Dual track: Implementation track + E2E Testing track.
2. **Dispatch & Execute**:
   - Iterate Explorer -> Worker -> Reviewer -> Challenger -> Auditor -> Gate check.
3. **On failure**:
   - Retry -> Replace -> Skip (Auditor non-skippable) -> Redistribute -> Redesign.
4. **Succession**:
   - Self-succeed at 16 spawns. Write handoff.md, cancel crons, spawn successor.
- **Work items**:
  1. Survey & Requirements Mining [done]
  2. Milestone 1: Extended Ivory Macroinstruction Set [done]
  3. Milestone 2: Coprocessor Control Registers & Signal Synchronization [done]
  4. Milestone 2.5: Bidirectional Communication & Authentic IFEP Command Execution [done]
  5. Milestone 3: Test Augmentation & 100% Workspace Verification [done]
- **Current phase**: Complete / Synthesis & Reporting
- **Current focus**: Milestone 2.5 and 3 completion, synthesis, and reporting to parent Sentinel.

## 🔒 Key Constraints
- NEVER write, modify, or create source code files directly.
- NEVER run build/test commands yourself — require workers to do so.
- NEVER investigate or explore the problem at the code level — dispatch Explorers for technical investigation.
- File editing tools ONLY for metadata/state files (.md) in .agents/ folder.
- Always use `--no-pager` for Jujutsu (`jj`).
- Strict Anti-Cheating Invariant: No mock string emitters or fake CPU execution; tests must verify genuine guest execution.
- Forensic Auditor INTEGRITY VIOLATION is a binary veto.
- Never reuse a subagent after it has delivered its handoff — always spawn fresh.

## Current Parent
- Conversation ID: 0f099c1a-8d2e-4096-8570-4a10b97b794f
- Updated: 2026-09-05T14:40:00Z

## Key Decisions Made
- Commencing Phase 0 Survey with 3 parallel specialists: Spec Miner on macroinstructions, Explorer on coprocessor signaling, Spec Miner on IFEP commands and test harness.
- Milestone 1 Gate Passed unanimously (201 tests, 19 opcodes).
- Milestone 2 Gate Passed unanimously (219 tests, signals & registers).
- Milestone 2.5 Gate Passed unanimously (286 tests, authentic IFEP command execution, rubout handling, CLI batch LoopEntry synchronization).
- Milestone 3 Complete (100% workspace pass across all 5 crates, 286 tests, 0 warnings/errors).

## Team Roster
| Agent | Type | Work Item | Status | Conv ID |
|---|---|---|---|---|
| spec_miner_macro | teamwork_preview_spec_miner | Survey M1: Macroinstructions Ground Truth | completed | d545d4e5-0430-47db-aac7-3fdcf4e0c442 |
| explorer_coproc | teamwork_preview_explorer | Survey M2: Coprocessor Signaling Ground Truth | completed | f18b4ca2-06fe-4e92-96bc-12f705807bc5 |
| spec_miner_ifep | teamwork_preview_spec_miner | Survey M2.5/M3: IFEP Commands & Test Infra | completed | b8812e4b-dcff-41de-bdab-1cb0aca43513 |
| worker_m1 | teamwork_preview_worker | Milestone 1: Extended Macroinstructions | completed | fccdc363-3eb9-4da3-a1e8-def174a5c632 |
| reviewer_m1_1 | teamwork_preview_reviewer | M1 Review 1: Architecture & Completeness | completed | 68222bce-702a-40c8-9e80-2073f1c4b0d5 |
| reviewer_m1_2 | teamwork_preview_reviewer | M1 Review 2: Semantics & Edge Cases | completed | ed771bf7-0a99-43ab-a55a-37aeafaca09a |
| challenger_m1_1 | teamwork_preview_challenger | M1 Challenge 1: Byte & Math Stress Tests | completed | 4bdb6d83-e4da-498e-80aa-bfd28e42af49 |
| challenger_m1_2 | teamwork_preview_challenger | M1 Challenge 2: Array & Calling Stress Tests | completed | 6837f667-9093-4d2f-97ac-a30c22de339c |
| auditor_m1_1 | teamwork_preview_auditor | M1 Forensic Integrity Audit | completed | bea5e39e-4adf-40ba-8b30-d6d302701db3 |
| worker_m1_rem | teamwork_preview_worker | M1 Remediation: Calling, Arrays, Div Overflow | completed | 22981655-8c80-445c-9445-7bf97f8ea2a6 |
| reviewer_m1_r2_1 | teamwork_preview_reviewer | M1 Round 2 Review 1: Remediation Verification | completed | 1fab1a3c-84db-4a5d-9f46-252d100bd990 |
| reviewer_m1_r2_2 | teamwork_preview_reviewer | M1 Round 2 Review 2: Calling & Division Math | completed | 1e6c441a-f63f-46ba-9a4b-f03474f47c23 |
| challenger_m1_r2_1 | teamwork_preview_challenger | M1 Round 2 Challenge 1: DPB & Math Stress | completed | 38235626-5b9f-4064-a9d8-e232e768f235 |
| challenger_m1_r2_2 | teamwork_preview_challenger | M1 Round 2 Challenge 2: Array & ReturnMultiple | completed | c05e35df-f2db-43bc-a895-acfe4b88dc52 |
| auditor_m1_r2_1 | teamwork_preview_auditor | M1 Round 2 Forensic Integrity Audit | completed | d94cc806-2184-4583-b0c0-deaf3fe33e50 |
| worker_m1_r3 | teamwork_preview_worker | M1 Round 3: Fix QUOTIENT Operand Order | completed | ea90ba1f-1580-40f9-80b1-0d479b30f75d |
| worker_m2 | teamwork_preview_worker | Milestone 2: Coprocessor Registers & Signals | completed | 7d020e1e-858c-4ca8-9101-b0376b13287b |
| reviewer_m2_1 | teamwork_preview_reviewer | M2 Review 1: Opcodes, Registers & Slot Alignment | completed | 5a78a9ad-d5dd-4727-a136-90d1f9db89d8 |
| reviewer_m2_2 | teamwork_preview_reviewer | M2 Review 2: Signal Handshake & Wait Unblock | completed | 90c5bbe6-688b-4b85-a7c2-e2480ffd706a |
| challenger_m2_1 | teamwork_preview_challenger | M2 Challenge 1: Register Empirical Stress | completed | 50f4acaf-5cd2-4c3d-b671-8f2051cbbe93 |
| challenger_m2_2 | teamwork_preview_challenger | M2 Challenge 2: Signal Concurrency & Unblock | completed | 01a57066-4fce-4441-b8e4-ace32bdcbd54 |
| auditor_m2_1 | teamwork_preview_auditor | M2 Forensic Integrity Audit | completed | 62afb034-d466-41da-b334-b8b811f25956 |
| worker_m2_5 | teamwork_preview_worker | Milestone 2.5: IFEP Commands & Fallback | completed | 3653276e-cb5a-439c-8cd0-17914cc5fde0 |
| reviewer_m2_5_1 | teamwork_preview_reviewer | M2.5 Review 1: Keyboard Stream & Commands | completed | 2d265124-0880-4726-a0aa-3bc7013ef53e |
| reviewer_m2_5_2 | teamwork_preview_reviewer | M2.5 Review 2: Stream Protocol & Concurrency | completed | 09097051-d52e-4cf0-aea3-fd087be349eb |
| challenger_m2_5_1 | teamwork_preview_challenger | M2.5 Challenge 1: Burst & Queue Overflow Stress | completed | df706f40-62b9-48af-b157-346b33ec6e66 |
| challenger_m2_5_2 | teamwork_preview_challenger | M2.5 Challenge 2: Fallback & Deep Stepping | completed | fd0027b8-c2d0-4865-9f76-2a33884aa7d1 |
| auditor_m2_5_1 | teamwork_preview_auditor | M2.5 Forensic Integrity Audit | completed | 1214968d-84bb-4fa0-acb3-6068c8913a76 |
| worker_m2_5_rem | teamwork_preview_worker | M2.5 Remediation: SUB order, 0o010 range, type-ahead rubout | completed | 8cce63de-8fbd-4050-8422-ef99f553fcc1 |
| reviewer_m2_5_r2_1 | teamwork_preview_reviewer | M2.5 Round 2 Review 1: Remediation Verification | completed | 00ccab19-e808-49c0-9203-32fe3761c017 |
| reviewer_m2_5_r2_2 | teamwork_preview_reviewer | M2.5 Round 2 Review 2: Stream Protocol & Concurrency | completed | de4ec9c9-2b17-402c-8261-7103ca0af1d8 |
| challenger_m2_5_r2_1 | teamwork_preview_challenger | M2.5 Round 2 Challenge 1: Backspace & Rubout Stress | completed | 563b0f1f-e1d5-42ab-9a72-a36df5281c53 |
| challenger_m2_5_r2_2 | teamwork_preview_challenger | M2.5 Round 2 Challenge 2: Fallback & Queue Budget | completed | f4412788-98ea-4eba-acc4-ef503c5dbca0 |
| auditor_m2_5_r2_1 | teamwork_preview_auditor | M2.5 Round 2 Forensic Integrity Audit | completed | 54e25264-ca6a-4874-85e2-5c499f3bf195 |
| worker_m2_5_r3 | teamwork_preview_worker | M2.5 Round 3 Worker: Fix main.rs CLI LoopEntry Exit | completed | 4c91dcb2-74e5-4f0c-b91d-0eea8089e14a |
| reviewer_m2_5_r3_1 | teamwork_preview_reviewer | M2.5 Round 3 Review 1: CLI Exit Verification | completed | 4369c5de-3c58-45e5-b4cb-9d3401f3efad |
| reviewer_m2_5_r3_2 | teamwork_preview_reviewer | M2.5 Round 3 Review 2: Defect Resolution & Tests | completed | 890aab48-1880-4f05-b195-5e05df7931c5 |
| challenger_m2_5_r3_1 | teamwork_preview_challenger | M2.5 Round 3 Challenge 1: CLI Help & Status Stress | completed | b3c4d388-7d3d-4f32-b6c8-5762d47d280b |
| challenger_m2_5_r3_2 | teamwork_preview_challenger | M2.5 Round 3 Challenge 2: CLI Hello & Fallback Stress | completed | 82dffbb4-e996-4b11-84f8-d14cc903c79e |
| auditor_m2_5_r3_1 | teamwork_preview_auditor | M2.5 Round 3 Forensic Integrity Audit | completed | 5adfdc68-dd09-4b3c-9584-c9804120a30d |

## Succession Status
- Succession required: no (all milestones complete; task fully delivered)
- Spawn count: 40 / 128
- Pending subagents: none
- Predecessor: orchestrator_1 (conversation 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73)
- Successor: none (completed)


## Active Timers
- Heartbeat cron: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73/task-251
- Safety timer: none
- On context truncation: run manage_task(Action="list") — re-create if missing

## Artifact Index
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` — Authoritative requirements
- `/home/pl/projects/ivory/.agents/orchestrator_2/DISPATCH.md` — Dispatch record
- `/home/pl/projects/ivory/.agents/orchestrator_2/BRIEFING.md` — Active briefing
- `/home/pl/projects/ivory/.agents/orchestrator_2/progress.md` — Liveness & execution progress
- `/home/pl/projects/ivory/PROJECT.md` — Project architecture & milestone registry
