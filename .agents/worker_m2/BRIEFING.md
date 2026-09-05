# BRIEFING — 2026-09-05T22:42:00Z

## Mission
Implement the complete Western Digital WD33C93A SCSI controller, Merlin ESDI stub, Merlin I-Bus CSR, and motherboard bus interconnect in `crates/xl1200-emu`, verify with unit and integration tests.

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/worker_m2
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 2 — Storage Subsystem Emulation (WD33C93 SCSI & ESDI Stub)

## 🔒 Key Constraints
- DO NOT CHEAT. All implementations must be genuine.
- DO NOT hardcode test results, expected outputs, or verification strings.
- DO NOT create dummy or facade implementations that produce correct-looking outputs without genuine logic.
- Interior mutability: SystemBus::read_word(&self) must preserve its exact signature.
- Strict 1280-byte sector geometry (320 32-bit words = 256 Ivory words).
- Zone 31 VMA to PMA normalization via normalize_pma.

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T22:42:00Z

## Task Summary
- **What to build**:
  - Add `ivory-disk` dependency to `crates/xl1200-emu/Cargo.toml`
  - Implement `crates/xl1200-emu/src/hw/esdi_stub.rs` (MerlinEsdiStub at 0x0088c0e8)
  - Implement `crates/xl1200-emu/src/hw/ibus.rs` (MerlinIBusCsr at 0x00880036)
  - Implement `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (Wd33c93Controller at 0x00884001, 0x00880600, 0x0088a0e8, 0x0088ff86)
  - Implement `crates/xl1200-emu/src/hw/mod.rs` (HardwareManager with interior mutability)
  - Wire HardwareManager into `crates/xl1200-emu/src/bus.rs` with `normalize_pma`
  - Register `hw` in `crates/xl1200-emu/src/lib.rs`
  - Create `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`
- **Success criteria**:
  - `cargo build --workspace` compiles cleanly (PASSED)
  - `cargo test -p xl1200-emu --test m2_storage_integration_tests` passes (15/15 PASSED)
  - All existing standalone tiers (tier1, tier2, tier3, tier4) and workspace tests pass (PASSED)
- **Interface contracts**: PROJECT.md, DISPATCH.md, explorer reports

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/Cargo.toml`: Added `ivory-disk` dependency
  - `crates/xl1200-emu/src/hw/esdi_stub.rs`: Implemented MerlinEsdiStub with clean Ready=1 status and telemetry
  - `crates/xl1200-emu/src/hw/ibus.rs`: Implemented MerlinIBusCsr with 100MHz clock and parity modes
  - `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`: Implemented Wd33c93Controller with SASR/SCMD, CDB engine, DMA, and ScsiBlockDevice
  - `crates/xl1200-emu/src/hw/mod.rs`: Implemented HardwareManager with RefCell interior mutability
  - `crates/xl1200-emu/src/bus.rs`: Wired HardwareManager, normalize_pma, attach_disk, arm_scsi_dma, and RefUnwindSafe
  - `crates/xl1200-emu/src/lib.rs`: Exported hw module and key types
  - `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`: Implemented 15 integration tests
- **Build status**: PASS (workspace compile clean, all tests passing)
- **Pending issues**: none

## Quality Status
- **Build/test result**: PASS (cargo test --workspace passes 100%)
- **Lint status**: clean
- **Tests added/modified**: 15 new integration tests in `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`

## Loaded Skills
None
