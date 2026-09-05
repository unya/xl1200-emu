# Task Assignment: Survey Explorer 1 — FEP 3.30 Boot ROM Hardware Probing & Storage Subsystem

## Identity
- Role: Technical Investigation & Spec Mining
- Working Directory: `/home/pl/projects/ivory/.agents/survey_rom_explorer/`
- Target Report: `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/survey_rom_explorer/handoff.md`

## Objectives
Investigate the authentic FEP 3.30 boot PROM (`ivory-fep-roms/fep330/rom.dump`, entry `0o777400100`) and the `xl1200-emu` execution pipeline to determine:
1. The exact sequence of hardware initialization and device probing executed from reset vector `0o777400100`.
2. Storage controller probing: How does the ROM detect and probe SCSI (WD33C93) vs ESDI (Merlin)? Which controller is probed first or simpler to support? What are the exact physical memory/IO addresses, register offsets, command bytes, and status bit expectations for the primary and secondary controllers?
3. What register writes/reads does the ROM execute to probe disks, read sectors, and load the FEP kernel into memory?
4. What are the fatal halt points or error branches in the ROM routines if a device is missing, present, or returns specific status?
5. How does ROM address decoding work in standalone XL1200 vs MacIvory?

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `docs/macivory-vs-xl1200-fep.md`
- `ivory-fep-roms/fep330/rom.dump`
- `crates/ivory-rom/` and `crates/ivory-disasm/`
- `crates/xl1200-emu/`
- `og2/combined-release/sys.sct/storage/`

## Requirements & Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md (no synthetic guest code, inspect authentic ROM binaries).
- Document findings with concrete memory addresses (octal/hex), opcodes, disassembly snippets, and register layouts in `report.md`.

## 2026-09-05T20:01:06Z
Received request:
You are Survey Explorer 1 for the Symbolics Ivory XL1200 standalone emulation project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/survey_rom_explorer/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `docs/DEVELOPER_GUIDE.md`, and `docs/macivory-vs-xl1200-fep.md`.
Investigate the authentic FEP 3.30 boot PROM (`ivory-fep-roms/fep330/rom.dump`, entry `0o777400100`) and the `xl1200-emu` execution pipeline.
Analyze the reset vector sequence, device probing order, SCSI (WD33C93) vs ESDI (Merlin) detection routines, register addresses (I/O space, memory-mapped I/O), disk block reading, and error branches.
Write your full findings and disassembly evidence to `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/survey_rom_explorer/handoff.md` and keep `/home/pl/projects/ivory/.agents/survey_rom_explorer/progress.md` updated.
When done, message your parent with your summary.
