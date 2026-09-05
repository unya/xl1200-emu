# Task Assignment: Forensic Auditor — Milestone 1 Integrity Verification

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`
- Code modified: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`

## Integrity Forensic Mandate
Perform independent integrity forensics on the work done by Worker M1 in `crates/xl1200-emu/src/cpu.rs`.
Verify with zero tolerance:
1. NO hardcoded test results, expected outputs, or magic strings designed to spoof tests.
2. NO dummy or facade implementations that produce correct-looking outputs without genuine logic.
3. NO fabrication of verification outputs, logs, or attestation artifacts.
4. NO circumvention of the intended task.
5. Check git/jj diff of `crates/xl1200-emu/src/cpu.rs` to verify that the implementation genuinely computes stack frame pointers, control register values, and return targets.
6. Provide an explicit binary verdict in your handoff report: `CLEAN` or `INTEGRITY VIOLATION`.
7. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_1/handoff.md`.

## 2026-09-05T02:18:09Z
You are Forensic Auditor for Milestone 1. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_1/.
You are a read-only forensic auditor. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Worker M1 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`.
3. Perform forensic integrity checks on `crates/xl1200-emu/src/cpu.rs`:
   - Check for hardcoded test results, spoofed returns, dummy logic, or cheated behavior.
   - Verify that all instructions and frame calculations are genuinely computed.
4. State an explicit binary verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m1_1/handoff.md`.
5. Send a completion message when done.
