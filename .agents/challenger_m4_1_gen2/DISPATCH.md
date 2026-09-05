# Task Assignment: Milestone 4 Challenger 1

## Identity
- Role: Adversarial Challenger (Milestone 4: CPU Execution & Bus Transparency)
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture & Layout: `/home/pl/projects/ivory/PROJECT.md`
- Test Readiness: `/home/pl/projects/ivory/TEST_READY.md`
- Repository Guidelines & Anti-Cheating: `/home/pl/projects/ivory/AGENTS.md`
- Worker Handoff: `/home/pl/projects/ivory/.agents/worker_m4_gen2/handoff.md`

## Objectives
1. Adversarially challenge the CPU execution pipeline and bus address transparency:
   - Challenge `resolve_target_address` with boundary values, zone ranges, supervisor modifier bits (`0x04F8_xxxx` vs `0x00F8_xxxx` vs `0xF800_xxxx`).
   - Challenge `CallIndirect` jump vs data cell fallthrough behavior.
   - Challenge `Setup1DArray` with varied addressing modes (SP vs FP vs LP).
   - Challenge RAM transparency with concurrent physical PMA writes and Zone 31 VMA reads.
2. Run automated test suites and/or write targeted empirical verification harnesses.
3. Deliver a challenge report in `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` in `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/handoff.md`.
## 2026-09-05T22:12:48Z

<USER_REQUEST>
You are Milestone 4 Challenger 1 for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

Read:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/TEST_READY.md`
- `/home/pl/projects/ivory/AGENTS.md`
- `/home/pl/projects/ivory/.agents/worker_m4_gen2/handoff.md`
- `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/DISPATCH.md`

Adversarially challenge the CPU execution pipeline and bus address transparency:
- Challenge `resolve_target_address` with boundary values, zone ranges, supervisor modifier bits (`0x04F8_xxxx` vs `0x00F8_xxxx` vs `0xF800_xxxx`).
- Challenge `CallIndirect` jump vs data cell fallthrough behavior.
- Challenge `Setup1DArray` with varied addressing modes (SP vs FP vs LP).
- Challenge RAM transparency with concurrent physical PMA writes and Zone 31 VMA reads.

Run tests and verification harnesses.
Write your challenge report to `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md` and handoff with verdict: `CONFIRMED` or `DISPROVED` to `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/handoff.md`.
Send completion message to parent via `send_message`.
</USER_REQUEST>
