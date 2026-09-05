# Task Assignment: Milestone 4 Challenger 2

## Identity
- Role: Adversarial Challenger (Milestone 4: Storage, Console, & Extended Stepping Stability)
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture & Layout: `/home/pl/projects/ivory/PROJECT.md`
- Test Readiness: `/home/pl/projects/ivory/TEST_READY.md`
- Repository Guidelines & Anti-Cheating: `/home/pl/projects/ivory/AGENTS.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_m4_gen2/handoff.md`

## Objectives
1. Adversarially challenge the storage subsystem and console devices under long-running execution:
   - Challenge SCSI WD33C93 DMA transfers against corrupted sector sizes or out-of-bound buffers.
   - Challenge Framebuffer stride, dirty line tracking, and concurrent UART serial transmissions.
   - Stress-test extended stepping (50,000+ to 100,000+ cycles) on authentic `ivory-fep-roms/fep330/rom.dump`.
   - Verify interrupt acknowledgment (`0x0088FF86`) and ESDI clean stub stability under repeated polling.
2. Run automated test suites and verify stability.
3. Deliver challenge report in `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` in `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/handoff.md`.

## 2026-09-05T22:12:48Z
You are Milestone 4 Challenger 2 for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

Read:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/TEST_READY.md`
- `/home/pl/projects/ivory/AGENTS.md`
- `/home/pl/projects/ivory/.agents/worker_m4_gen2/handoff.md`
- `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/DISPATCH.md`

Adversarially challenge the storage subsystem and console devices under long-running execution:
- Challenge SCSI WD33C93 DMA transfers against corrupted sector sizes or out-of-bound buffers.
- Challenge Framebuffer stride, dirty line tracking, and concurrent UART serial transmissions.
- Stress-test extended stepping (50,000+ to 100,000+ cycles) on authentic `ivory-fep-roms/fep330/rom.dump`.
- Verify interrupt acknowledgment (`0x0088FF86`) and ESDI clean stub stability under repeated polling.

Run tests and verification harnesses.
Write your challenge report to `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` to `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/handoff.md`.
Send completion message to parent via `send_message`.
