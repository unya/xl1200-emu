# BRIEFING — 2026-09-05T20:52:00Z

## Mission
Investigate and design `crates/xl1200-emu/src/hw/framebuffer.rs` for Milestone 3 (Physical B/W Framebuffer & Video Memory Mapping).

## 🔒 My Identity
- Archetype: explorer
- Roles: Technical Explorer
- Working directory: /home/pl/projects/ivory/.agents/explorer_m3_1
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 3 (Physical B/W Framebuffer & Video Memory Mapping)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement in source code
- Files for content delivery, Messages for coordination
- Handoff report in handoff.md with 5 components
- Never synthesize guest instruction streams or mock executions

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
  - `/home/pl/projects/ivory/PROJECT.md`
  - `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`
  - `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`
  - `/home/pl/projects/ivory/crates/xl1200-emu/src/hw/` (`mod.rs`, `scsi_wd33c93.rs`, `ibus.rs`, `esdi_stub.rs`)
  - `/home/pl/projects/ivory/crates/xl1200-emu/src/bus.rs`
  - `/home/pl/projects/ivory/crates/xl1200-emu/tests/` (all tiers and standalone harness)
  - `og2/combined-release/sys.sct/` (`i-sys/sysdf1.lisp`, `i-sys/wired-screen.lisp`, `window/main-screen.lisp`, `window/ibitblt.lisp`, `x11/clx/image.lisp`)
- **Key findings**:
  - Video memory resides at physical `0x0088_0000` to `0x008A_7FFF` (PMA), spanning 163,840 bytes (40,960 32-bit words, exactly 160 256-word Ivory pages).
  - Zone 31 VMA `0xF888_0000`–`0xF88A_7FFF` normalizes directly via `bus.normalize_pma` (`& 0x07FF_FFFF`).
  - Scanline geometry: 1280×1024, 40 32-bit words (160 bytes) per scanline.
  - Pixel bit order: Byte MSB-first in canonical memory matching Netpbm binary PBM (P4) standard; word packing is big-endian `(data >> 24)`.
  - Display polarity: Black-On-White (`0 = White`, `1 = Black`); invertible via `DisplayPolarity`.
  - Dirty tracking: Dual tracking with 160-bit `PageDirtyMask` (`[u64; 3]`) for hardware pages and `dirty_lines: [bool; 1024]` for full backward compatibility with test assertions.
  - Motherboard address overlap resolved: `HardwareManager` checks discrete peripheral registers first before routing to framebuffer.
  - Zero-copy snapshot export: Netpbm P4 `.pbm` format directly mirrors framebuffer memory bytes.
- **Unexplored areas**:
  - None within Milestone 3 Explorer 1 scope. Full technical specification delivered.

## Key Decisions Made
- Fully designed `crates/xl1200-emu/src/hw/framebuffer.rs` with `MerlinFramebuffer`, `PageDirtyMask`, and `DisplayPolarity`.
- Designed integration into `HardwareManager` in `crates/xl1200-emu/src/hw/mod.rs` with priority dispatch.
- Documented full implementation blueprint in `report.md` and hard handoff in `handoff.md`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/explorer_m3_1/DISPATCH.md` — Task assignment
- `/home/pl/projects/ivory/.agents/explorer_m3_1/BRIEFING.md` — Persistent working memory
- `/home/pl/projects/ivory/.agents/explorer_m3_1/progress.md` — Liveness heartbeat
- `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md` — Detailed technical report
- `/home/pl/projects/ivory/.agents/explorer_m3_1/handoff.md` — 5-component hard handoff report
