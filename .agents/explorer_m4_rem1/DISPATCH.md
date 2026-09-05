# Task Assignment: Milestone 4 Remediation Explorer 1 (ROM Call Dispatch & Cycle 22 Resolution)

## Identity
- Role: Technical Explorer (Milestone 4 Remediation)
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_rem1/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Master Requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (section ## Follow-up — 2026-09-05T19:59:42Z)
- Project Architecture: `/home/pl/projects/ivory/PROJECT.md`
- Anti-Cheating & Integrity Invariants: `/home/pl/projects/ivory/AGENTS.md`
- Dead Ends Log (MUST NOT repeat failed approaches): `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DEAD_ENDS.md`
- FULL Forensic Audit Evidence (MANDATORY TO ADDRESS):
  - Audit Report: `/home/pl/projects/ivory/.agents/auditor_m4_1_gen2/report.md`
  - Audit Handoff: `/home/pl/projects/ivory/.agents/auditor_m4_1_gen2/handoff.md`
  - Reviewer 1 Report: `/home/pl/projects/ivory/.agents/reviewer_m4_1_gen2/report.md`
  - Reviewer 2 Report: `/home/pl/projects/ivory/.agents/reviewer_m4_2_gen2/report.md`
  - Challenger 1 Report: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md`

## Objectives
1. Investigate the authentic Cycle 22 call indirection in `rom.dump`:
   - At Cycle 22 (`0o0777401735`), instruction is `CallIndirect target=0o0076000003` (`0x00F80003`).
   - Word 3 of `rom.dump` contains `[MonitorForward] 0x04F8_0000`.
   - In Iteration 1, this was resolved to Word 0 (`0o0777400000`), which contains ASCII text `"IFEP prom"`. The CPU branched into string data words and eventually escaped into unmapped memory at Cycle 646.
   - Investigate how authentic Ivory hardware / OpenGenera system code handles this. Check `og2/combined-release/sys.sct/` (e.g. `i-sys/wired-console.lisp`, `i-sys/opdef.lisp`, `embedding/`), `docs/DEVELOPER_GUIDE.md`, and `docs/reference/macivory/substrate/`.
   - What is the true dispatch target of word 3? Does `0x04F8_0000` dereference further, or does `CallIndirect` check for valid compiled functions?
   - If `CallIndirect` targets non-callable data, what is the exact hardware behavior? How should `CallIndirect` handle stack frames and `cr.call-started`?
2. Produce a comprehensive technical analysis with exact code blueprints for `crates/xl1200-emu/src/cpu.rs`.
3. Deliver report to `/home/pl/projects/ivory/.agents/explorer_m4_rem1/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_rem1/handoff.md`.
4. Send completion message to parent via `send_message`.
