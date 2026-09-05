# BRIEFING — 2026-09-05T22:18:03Z

## Mission
Investigate and specify complete architectural blueprints for Octal underflow, Boot ROM remapping heuristics, RAM dual-key cache coherence / unified storage, SCSI READ(10) integer overflow, and DMA destination routing.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigator, architect, synthesizer
- Working directory: /home/pl/projects/ivory/.agents/explorer_m4_rem2/
- Original parent: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Milestone: Milestone 4 Remediation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement in crates/
- Ground truth & anti-cheating adherence (AGENTS.md)
- Every finding backed by exact code locations, line numbers, and verification steps

## Current Parent
- Conversation ID: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Updated: 2026-09-05T22:30:00Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs` (lines 250–275, `resolve_target_address`)
  - `crates/xl1200-emu/src/bus.rs` (lines 80–180, `normalize_pma`, `read_word`, `write_word`, `write_word_ram`, `translate_vma`)
  - `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (lines 328–394, `read_sectors_from_disk`, `transfer_dma_to_memory`)
  - `crates/xl1200-emu/src/hw/mod.rs` (lines 100–260, `HardwareManager::write_word`, DMA handling)
  - `crates/ivory-core/src/address.rs` (lines 10–51, `Address`, `ZONE31_VMA_BASE`, `BOOT_ROM_START`, `is_boot_rom`)
  - `crates/xl1200-emu/tests/standalone_harness/mod.rs` (line 1079, `resolve_call_target`)
  - `docs/paging-system.md` (lines 17, 63, documentation typos)
  - Test suites: `m4_adversarial_challenger1_tests.rs`, `m4_challenger2_stress_tests.rs`, `m3_challenger2_tests.rs`
- **Key findings**:
  - Octal underflow `0o3700000000` evaluates to `0x1F00_0000` (`31 << 24`), corrupting Zones 4–30.
  - Heuristic `(raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000` falsely steals RAM at 512K boundaries.
  - Dual-key RAM storage desynchronizes on PMA writes (such as DMA) because `read_word` checks stale VMA entries first.
  - `start_lba + i` in SCSI `READ(10)` panics on boundary LBAs near `u32::MAX`.
  - DMA transfers bypass framebuffer dirty tracking and can overwrite read-only Boot ROM.
- **Unexplored areas**: None. All 5 assigned areas investigated and architected with concrete code diffs.

## Key Decisions Made
- Replace `0o3700000000` with `Address::ZONE31_VMA_BASE` everywhere.
- Re-order `resolve_target_address`: Check `is_boot_rom()` first, then Zone 31 VMA, then explicit virtual Boot ROM prefixes (`0x00F8`, `0x04F8`, `0x0500`), removing the 512K false-positive heuristic entirely.
- Unify RAM storage in `bus.rs`: Store words strictly keyed by normalized 27-bit PMA. In `read_word`, check Hardware -> Boot ROM -> RAM (keyed by PMA).
- In `scsi_wd33c93.rs`: Replace `start_lba + i` with `start_lba.saturating_add(i)`.
- In DMA routing: Normalize destination address to PMA, prevent writes to Boot ROM space, and route DMA targeting Framebuffer PMA directly to `MerlinFramebuffer::write_word_pma`.

## Artifact Index
- /home/pl/projects/ivory/.agents/explorer_m4_rem2/DISPATCH.md — Task assignment
- /home/pl/projects/ivory/.agents/explorer_m4_rem2/BRIEFING.md — Working memory
- /home/pl/projects/ivory/.agents/explorer_m4_rem2/progress.md — Liveness heartbeat
- /home/pl/projects/ivory/.agents/explorer_m4_rem2/report.md — Technical investigation report
- /home/pl/projects/ivory/.agents/explorer_m4_rem2/handoff.md — 5-component handoff report
