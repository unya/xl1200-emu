# Task Assignment: Forensic Auditor — Milestone 1 Gate 2 Integrity Verification

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_r2_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M1 Remediation Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/handoff.md`

## Objectives
1. Perform forensic integrity checks on the changes made to `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/main.rs`, and `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.
2. Verify:
   - Zero hardcoding, fake passes, or spoofed outputs.
   - Genuine computation of stack frame pointers, return addresses, and argument sizes.
3. State an explicit binary verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_r2_1/handoff.md`.

## 2026-09-05T02:39:52Z
You are Forensic Auditor for Milestone 1 Gate 2. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_r2_1/.
You are a read-only forensic auditor. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_r2_1/DISPATCH.md` and the Worker M1 Remediation handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/handoff.md`.
3. Perform forensic integrity checks on the changes made to `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/main.rs`, and `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.
4. State an explicit binary verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_r2_1/handoff.md`.
5. Send a completion message when done.
