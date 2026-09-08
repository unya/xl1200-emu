# Explorer Assignment: Milestone 1 Iteration 2 — Disassembly & Code Path Analysis

You are `teamwork_preview_explorer` in `.agents/explorer_ux_m1_r2_2`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MUST read first!)
- Project Plan: `/home/pl/projects/ivory/PROJECT.md`
- Gate Status: `/home/pl/projects/ivory/.agents/orchestrator_5/GATE_STATUS.md`
- Reviewer & Challenger Handoffs:
  - `/home/pl/projects/ivory/.agents/reviewer_ux_m1_1/handoff.md`
  - `/home/pl/projects/ivory/.agents/reviewer_ux_m1_2/handoff.md`
  - `/home/pl/projects/ivory/.agents/challenger_ux_m1_1/handoff.md`
  - `/home/pl/projects/ivory/.agents/challenger_ux_m1_2/handoff.md`
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Analyze the disassembly around `0o777507100` .. `0o777507120` and `0o777553140` .. `0o777553160` in `IFEP-Kernel` when mapped above `solstice-device.prom`:
1. Disassemble words 17,950 through 17,970 of `IFEP-Kernel` using `ivory-disasm` or code inspection.
   What are words 17,952, 17,953, 17,954, and 17,955?
   Is word 17,952 a function header / CCA, and word 17,955 the entry instruction (`EntryRestAccepted`)?
2. What does word 36,416 (`0o777553140`) contain? Is it data or instructions?
3. In Genera 8.3 / Ivory instruction set architecture, when a reset vector or call target has tag `CompiledFunction`, how does the hardware / microcode enter the function? Does it skip the CCA header to the entry instruction?
4. How does `xl1200-emu`'s `CallCompiledEven` / `CallCompiledOdd` or `reset_with_bus` handle `CompiledFunction`?

## Output
Write report to `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/disasm_report.md` and `handoff.md`.
Send message to orchestrator parent when complete.

## 2026-09-08T11:53:27Z
You are teamwork_preview_explorer assigned to .agents/explorer_ux_m1_r2_2.
Read /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Disassemble and inspect words 17,950..17,970 and 36,410..36,430 of IFEP-Kernel.
Verify whether word 17,952 is a Compiled Code Addressor (CCA) and word 17,955 is EntryRestAccepted.
Formulate disassembly evidence for the correct entry PC.
Write report to /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/disasm_report.md and handoff to handoff.md.
Report back via send_message.
