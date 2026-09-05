# BRIEFING — 2026-09-05T22:12:48Z

## Mission
Adversarially challenge storage subsystem, console devices, and extended stepping stability under long-running execution.

## 🔒 My Identity
- Archetype: empirical challenger
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/challenger_m4_2_gen2
- Original parent: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Milestone: Milestone 4
- Instance: 2 of 2

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code
- Run build and tests; find bugs by writing and executing tests, generators, oracles, and stress harnesses
- Never trust worker claims without empirical verification
- No synthetic guest code or mock execution for platform verification (AGENTS.md)
- Write report to report.md and handoff with verdict CONFIRMED or DISPROVED to handoff.md

## Current Parent
- Conversation ID: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Updated: 2026-09-05T22:12:48Z

## Review Scope
- **Files to review**:
  - SCSI subsystem (`crates/xl1200-emu/src/scsi.rs` or relevant modules)
  - Console subsystem (`crates/xl1200-emu/src/console.rs`, framebuffer, uart)
  - Bus / memory map / interrupt acknowledgment (`0x0088FF86`) & ESDI clean stub
  - Authentic ROM execution on `ivory-fep-roms/fep330/rom.dump`
- **Interface contracts**: `PROJECT.md`, `TEST_READY.md`, `AGENTS.md`
- **Review criteria**: correctness, robustness against out-of-bounds, corruption, concurrency, long execution (50k-100k+ cycles)

## Attack Surface
- **Hypotheses tested**:
  - SCSI DMA out-of-bounds, unaligned byte counts, zero-byte transfers, and FIFO draining.
  - SCSI READ(10) LBA boundary overflow (LBA = 0xFFFFFFFF, count > 1).
  - DMA destination address in Boot ROM and Framebuffer address spaces.
  - DMA destination armed with Zone 31 VMA vs PMA read coherence.
  - Framebuffer stride geometry (1280x1024, 160 bytes/line, 40 words/line) and row boundaries.
  - Framebuffer exact end boundary (0x008A_7FFC vs 0x008A_7FFD..=0x008A_7FFF) and dirty tracking.
  - High-throughput concurrent UART transmission (10,000 chars) and Framebuffer writes.
  - Bus arbitration and discrete register precedence over Framebuffer.
  - Extended stepping stability (50,000, 100,000, 200,000 cycles) on authentic FEP 3.30 ROM.
  - Interrupt acknowledgment (0x0088FF86) strobe behavior.
  - Merlin ESDI clean stub burst polling (50,000 reads) and write invariance.
- **Vulnerabilities found**:
  - BUG 1 (High): `read_sectors_from_disk` in `scsi_wd33c93.rs:353` panics with integer overflow on `start_lba + i` when LBA = 0xFFFFFFFF and count > 1.
  - BUG 2 (Medium): DMA armed with Zone 31 VMA does not populate normalized PMA in RAM table.
  - BUG 3 (Medium): DMA destination in Boot ROM space writes to RAM, which overrides Boot ROM in `read_word`.
  - BUG 4 (Medium): DMA destination in Framebuffer PMA space writes to RAM rather than Framebuffer memory.
  - Architectural Note (Low): 7 discrete motherboard registers overlap with Framebuffer PMA window, shadowing video memory at scanlines 0, 3, 9, 102, 257, 308, 409.
- **Untested angles**:
  - Full Genera multi-megabyte world loading (Milestone 5+ scope).

## Loaded Skills
None requested.

## Key Decisions Made
- Created 25-test empirical challenge suite in `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs`.
- Confirmed core Milestone 4 claims: authentic FEP 3.30 ROM executes smoothly past 50,000, 100,000, and 200,000 cycles with 49,990 unique PCs visited in first 50k cycles.
- Verified interrupt acknowledgment strobe and 50,000-read ESDI stub stability.
- Documented 4 concrete empirical bugs/vulnerabilities for worker remediation.

## Artifact Index
- DISPATCH.md — Task assignment and instructions
- BRIEFING.md — Persistent situational awareness
- progress.md — Liveness and progress heartbeat
- crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs — 25-test empirical stress test suite
- report.md — Detailed challenge findings and stress test results
- handoff.md — 5-component handoff with verdict
