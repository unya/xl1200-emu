# Dispatch: Forensic Auditor for Milestone 3

## Task
Perform forensic integrity checks on the implementation of Milestone 3:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/gui/terminal.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/main.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M3 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`

## Integrity Forensic Checklist
1. Static Analysis: Check for hardcoded test results, fake prompt strings, dummy coordinate math, or bypassed execution loops.
2. Verify that opcode shifting, coordinate scaling (`/ 8`, `/ 16`), character translation (`0o215`), and prompt search perform genuine computations over actual buffers.
3. Verify that keyboard queue writes genuinely update memory words at the correct offsets (`base + 80`).
4. Binary Veto: Deliver an explicit binary verdict: `CLEAN` or `INTEGRITY VIOLATION` in `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m3_1/handoff.md`.

## 2026-09-05T03:07:07Z
You are Forensic Auditor for Milestone 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_auditor_m3_1/.
You are a read-only forensic auditor. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m3_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and Worker M3 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`.
3. Perform forensic integrity checks on `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/gui/terminal.rs`, `crates/xl1200-emu/src/macivory.rs`, and `crates/xl1200-emu/src/main.rs`:
   - Check for hardcoded test results, fake prompt strings, dummy coordinate math, or bypassed execution loops.
   - Verify that opcode shifting, coordinate scaling, character translation, and prompt detection perform genuine computations over actual memory buffers.
4. State an explicit binary verdict (`CLEAN` or `INTEGRITY VIOLATION`) in `/home/pl/projects/ivory/.agents/teamwork_preview_auditor_m3_1/handoff.md`.
5. Send a completion message when done.

