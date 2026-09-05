# BRIEFING — 2026-09-05T20:34:00Z

## Mission
Plan the Western Digital WD33C93A SCSI controller register interface (SASR, SCMD, INT ACK), ASR status register, software reset sequence, and internal register state machine in `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` for Milestone 2.

## 🔒 My Identity
- Archetype: Explorer
- Roles: Technical Planning / Hardware Specification Investigation
- Working directory: /home/pl/projects/ivory/.agents/explorer_m2_1
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: M2 (Storage Subsystem Emulation - WD33C93 SCSI & ESDI Stub)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement source code
- Strictly adhere to AGENTS.md (anti-cheating, ground truth, jujutsu --no-pager)
- Only write metadata inside `.agents/explorer_m2_1/`

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T20:34:00Z

## Investigation State
- **Explored paths**:
  - `DISPATCH.md`
  - `ORIGINAL_REQUEST.md`
  - `PROJECT.md`
  - `.agents/survey_rom_explorer/report.md`
  - `crates/xl1200-emu/tests/standalone_harness/mod.rs`
  - `crates/xl1200-emu/tests/standalone_tier1_tests.rs`
  - `crates/xl1200-emu/tests/standalone_tier2_boundaries_tests.rs`
  - `crates/xl1200-emu/tests/standalone_tier4_scenarios_tests.rs`
  - `crates/xl1200-emu/src/bus.rs`
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/ivory-disk/src/`
- **Key findings**:
  - WD33C93 SASR at `0x00884001` (VMA `0o0042040001` / PMA `0x00884001`), SCMD at `0x00880600` (VMA `0o0042003000` / PMA `0x00880600`), MERLIN_INT_ACK at `0x0088ff86`.
  - Auxiliary Status Register (ASR): INT (bit 7), LST (bit 6), BSY (bit 5), CIP (bit 4), DBR (bit 0).
  - Software reset command (`0x00`) to register `0x19` triggers immediate transition asserting ASR.INT (`0x81`), loading Advanced Features status code `0x01` into SCSI Status (`0x18`), and asserting `interrupt_asserted`.
  - Reading SCSI Status (`0x18`) via SCMD clears `ASR.INT` and deasserts `interrupt_asserted`.
  - Writing `0x0088ff86` clears the Merlin motherboard bus interrupt line.
  - Sector geometry is 1,280 bytes (320 32-bit words = 256 Ivory 40-bit words).
  - Register aliasing: cross-servicing registers `0x15`/`0x16` (Destination ID) and `0x17`/`0x18` (SCSI Status) guarantees 100% compatibility with both standard datasheets and Symbolics test suites.
- **Unexplored areas**:
  - None within Milestone 2 Explorer 1 scope.

## Key Decisions Made
- Fully designed `Wd33c93Controller`, `MerlinEsdiStub`, and `MotherboardHardware` structs and bus dispatch methods.
- Documented all state transitions, bitmasks, CDB processing routines, and DMA transfer mechanics.
- Produced production-ready copy-paste Rust blueprints in `report.md`.

## Artifact Index
- `.agents/explorer_m2_1/DISPATCH.md` — Task instructions
- `.agents/explorer_m2_1/BRIEFING.md` — Persistent agent working memory
- `.agents/explorer_m2_1/progress.md` — Heartbeat progress
- `.agents/explorer_m2_1/report.md` — Comprehensive technical architecture report
- `.agents/explorer_m2_1/handoff.md` — 5-component handoff report
