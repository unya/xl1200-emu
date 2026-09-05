# BRIEFING — 2026-09-05T20:01:06Z

## Mission
Survey, reverse engineer, and document the authentic FEP 3.30 boot PROM hardware probing sequence, storage controller (SCSI WD33C93 vs ESDI Merlin) detection, register map, disk block reading routines, error branches, and address decoding for standalone XL1200 emulation.

## 🔒 My Identity
- Archetype: Specification Miner
- Roles: Technical Investigation & Spec Mining, Teamwork specialist
- Working directory: /home/pl/projects/ivory/.agents/survey_rom_explorer/
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Standalone XL1200 Hardware Emulation & FEP 3.30 Boot PROM Investigation

## 🔒 Key Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`, `docs/DEVELOPER_GUIDE.md`, and `docs/macivory-vs-xl1200-fep.md`.
- Strictly adhere to AGENTS.md: do not write synthetic guest code or mock execution; probe authentic ROM binaries (`ivory-fep-roms/fep330/rom.dump`).
- Do NOT implement anything — read-only spec mining.
- Provide comprehensive disassembly, concrete memory/IO addresses, opcodes, registers, and error points in `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`.
- Keep `/home/pl/projects/ivory/.agents/survey_rom_explorer/progress.md` updated as liveness heartbeat.
- Output handoff report in `/home/pl/projects/ivory/.agents/survey_rom_explorer/handoff.md`.
- Communicate back to parent (`3c3d6a80-4886-4806-bb23-152a44c9b00e`) via `send_message`.

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T20:01:06Z

## Task Summary
- **What to build**: Comprehensive spec-mining report analyzing FEP 3.30 boot PROM (`ivory-fep-roms/fep330/rom.dump`), reset vector, hardware probing sequence, storage detection (WD33C93 SCSI vs Merlin ESDI), memory/IO addresses, disk read loop, and error halts.
- **Success criteria**: Detailed answers with disassembly evidence for all 5 objectives in DISPATCH.md; clear comparison between SCSI and ESDI; concrete register addresses and bitfields; fatal halt points identified.
- **Interface contracts**: `docs/DEVELOPER_GUIDE.md`, `docs/macivory-vs-xl1200-fep.md`, `ivory-disasm` tooling.
- **Code layout**: Read-only investigation. All outputs in `.agents/survey_rom_explorer/`.

## Key Decisions Made
- [2026-09-05T20:01:06Z] Initialized Survey Explorer 1 briefing. Will use existing `ivory-disasm` and `xl1200-emu` infrastructure to examine ROM contents and trace execution.

## Artifact Index
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/DISPATCH.md` — Task assignment
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/BRIEFING.md` — Situational awareness
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/progress.md` — Liveness and progress log
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md` — Final technical report
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/handoff.md` — Handoff report
