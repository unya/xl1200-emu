# BRIEFING — 2026-09-08T11:12:00Z

## Mission
Investigate solstice-device.prom format, loading requirements, IFEP-Kernel mapping boundary, reset vector execution, and UX1200 memory maps.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/survey_ux_prom_loader
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: UX1200 Solstice Device PROM & Firmware Loader Investigation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Adhere strictly to anti-cheating principles in AGENTS.md
- Use write_to_file without ArtifactMetadata in workspace

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T11:12:00Z

## Investigation State
- **Explored paths**: `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`, `docs/reference/macivory/fep/Device-PROM`, `docs/reference/macivory/fep/IFEP-Kernel`, `crates/ivory-rom/`, `crates/xl1200-emu/`, `genera-original/sun/sun-ux-support/src/` (`life.h`, `embed.h`, `ivory.c`, `test.c`, `boot.c`), `docs/reference/ux1200-hardware-memory-map.md`, `docs/memory-maps-and-io-spaces.md`.
- **Key findings**:
  1. `solstice-device.prom` has 18,464 words (92,322 bytes) in canonical 5-byte packing with `"IFEP promE"` signature.
  2. Reset vector at `0o777400100` is `0x00f88e40` (offset 36,416 = `0o777507100`), mapping to word 17,952 in `IFEP-Kernel` ($36416 - 18464 = 17952$).
  3. Word 17,952 in `IFEP-Kernel` begins authentic Solstice cold boot routine (`Truncate IMM[0xfe]`, `EntryRestAccepted`).
  4. Single `IFEP-Kernel` binary contains both MacIvory entry (word 36,443) and Solstice entry (word 17,952).
  5. `LifeSupportManager::init` hardcoded `rom_base` to 17,120, misaligning the kernel by 1,344 words; needs dynamic `bus.rom.word_count()`.
  6. `device_prom_reset_request_count` (slot 195 / `0x30c` in `EmbCommArea`) must increment on `BootReset` and `DevicePROMReset`.
- **Unexplored areas**: None. All areas investigated and verified.

## Key Decisions Made
- Confirmed no byte-swapping needed for extracted PROMs (`solstice-device.prom`).
- Identified precise loader boundary and seam requirements for UX1200.
- Formulated concrete code proposals for `xl1200-emu` and `ivory-rom`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md` — Detailed survey and architecture report
- `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/handoff.md` — 5-component handoff report
- `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/BRIEFING.md` — Persistent working memory
- `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/progress.md` — Liveness heartbeat and progress tracker
