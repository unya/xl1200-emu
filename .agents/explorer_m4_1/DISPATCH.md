# Task Assignment: Milestone 4 Explorer 1 — ROM Execution Pipeline, Reset Vector & Call Indirection

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_1/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m4_1/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, `docs/DEVELOPER_GUIDE.md`, and `crates/xl1200-emu/src/cpu.rs`.
Investigate the CPU execution pipeline for authentic FEP 3.30 Boot ROM execution:
1. Reset vector sequence:
   - Starting at octal `0o777400100`, verify low-16-bit bus byte-swapping (`0x622b` <-> `0x2b62`), jumping to word 11,106 (`0o0777425542`).
2. Cycle 22 Call Indirection Bug in `crates/xl1200-emu/src/cpu.rs`:
   - Inspect line 253 in `crates/xl1200-emu/src/cpu.rs`.
   - Analyze instruction at `0o0777401735` executing `[CALL IndirectPrefetch cdr=Jump target=0o0076000003]`.
   - Why does it target `0x04F8_0000`?
   - Specify the exact fix for `resolve_target_address`:
     `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`
3. Zone 31 VMA literal standardization:
   - Inspect lines with `0o3700000000` in `cpu.rs` and `bus.rs`.
   - Confirm replacement with `0xF800_0000` (`ZONE31_VMA_BASE`).
4. Write your detailed technical recommendations and proof to `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md` and handoff report to `handoff.md`.

## 2026-09-05T21:09:35Z

You are Milestone 4 Explorer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m4_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, `docs/DEVELOPER_GUIDE.md`, and `crates/xl1200-emu/src/cpu.rs`.
Investigate the CPU execution pipeline for authentic FEP 3.30 Boot ROM execution:
1. Reset vector sequence at 0o777400100 and low-16-bit bus byte-swapping.
2. Cycle 22 Call Indirection Bug in cpu.rs: line 253 mask failing on 0x04F8_0000 targets, causing fallthrough into sequencer halts at Cycle 30. Formulate exact fix.
3. Zone 31 VMA literal standardization from 0o3700000000 to 0xF800_0000.
Write your report to `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_1/handoff.md`.
When done, message your parent with your summary.
