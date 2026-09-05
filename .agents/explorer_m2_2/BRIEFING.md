# BRIEFING — 2026-09-05T20:33:45Z

## Mission
Plan SCSI WD33C93 CDB engine, 1280-byte sector reading from virtual disk images, and Merlin SCSI DMA controller for Ivory XL1200.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/explorer_m2_2
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 2 (SCSI CDB Engine & 1280-Byte DMA Block Transfer)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement source code
- Strictly adhere to AGENTS.md (anti-cheating, ground-truth, no synthetic guest code)
- Write detailed analysis report to report.md and 5-component handoff report to handoff.md
- Maintain progress.md heartbeat

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/tests/standalone_harness/mod.rs` (lines 1-1118)
  - `crates/xl1200-emu/tests/standalone_tier1_tests.rs`, `tier2_boundaries_tests.rs`, `tier3_combinations_tests.rs`, `tier4_scenarios_tests.rs`
  - `crates/ivory-disk/src/` (`geometry.rs`, `label.rs`, `block.rs`, `dir.rs`, `fs.rs`, `lib.rs`)
  - `crates/xl1200-emu/src/bus.rs`, `lib.rs`, `main.rs`, `Cargo.toml`
  - `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`, `PROJECT.md`, `ORIGINAL_REQUEST.md`, `TEST_READY.md`
- **Key findings**:
  - WD33C93 CDB execution triggered by writing `0x08` (`SELECT_ATN_TRANSFER`) to Command Register `0x19` via SCMD (`0x00880600`).
  - CDB registers are internal registers `0x03`–`0x0E`.
  - `TEST UNIT READY` (0x00) sets status `0x00` (Good) -> completion `0x16`.
  - `INQUIRY` (0x12) returns 36-byte inquiry data: vendor `"SYMBOLIC"`, product `"XL1200 DISK     "`, rev `"0330"`.
  - `READ(6)` (0x08) parses 21-bit LBA from regs `0x04`–`0x06`, count in `0x07` (where 0 means 256 sectors).
  - `READ(10)` (0x28) parses 32-bit LBA from regs `0x05`–`0x08`, 16-bit count from `0x09`–`0x0A`.
  - Sector geometry is strictly 1,280 bytes = 320 32-bit words = 256 40-bit Ivory words.
  - Byte offset on disk: $\text{offset} = \text{LBA} \times 1280$. Unallocated sectors return 1,280 zero bytes.
  - Merlin DMA controller at `0x0088a0e8` coordinates memory transfer into guest RAM (`bus.ram`) as 32-bit big-endian `Word::new(CdrCode::Next, DataType::Fixnum, val)`.
  - DMA byte count decrements by multiples of 4; partial words (1..3 bytes) remain in FIFO; 0 count leaves RAM untouched.
  - Interrupt line asserted via `ASR.INT` (bit 7) and `interrupt_asserted = true`; cleared by reading SCSI Status `0x18` via SCMD or writing strobe to `0x0088ff86`.
- **Unexplored areas**: None for M2 Explorer 2 scope. All requirements investigated and validated against test suites.

## Key Decisions Made
- Validated reference implementation in `tests/standalone_harness/mod.rs` against all 85+ tier 1-4 tests.
- Formulated exact Rust data structures, function signatures, algorithms, and boundary behaviors for `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`.
- Outlined dual disk attachment strategy (in-memory `VirtualDisk`/`DiskRead` trait for tests, raw file `File`/`ivory-disk` for CLI).

## Artifact Index
- /home/pl/projects/ivory/.agents/explorer_m2_2/report.md — Comprehensive technical plan and implementation recommendations
- /home/pl/projects/ivory/.agents/explorer_m2_2/handoff.md — 5-component handoff report
- /home/pl/projects/ivory/.agents/explorer_m2_2/progress.md — Liveness heartbeat and milestone progress
