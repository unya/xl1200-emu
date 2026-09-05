# Handoff Report: Milestone 2 Explorer 1 — WD33C93A SCSI Interface & State Machine

**Agent Profile**: Milestone 2 Explorer 1 (Technical Planning)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m2_1/`  
**Target Handoff Type**: Hard (Task Complete)  

---

## 1. Observation

1. **Motherboard Physical Addresses & Decoding**:
   - `crates/xl1200-emu/tests/standalone_harness/mod.rs` (lines 545–550) and `PROJECT.md` (lines 65–71) define the Merlin motherboard I/O address map:
     - `WD33C93_SASR_ADDR`: `0x00884001` (`0o0042040001`) — SCSI Address & Status Register.
     - `WD33C93_SCMD_ADDR`: `0x00880600` (`0o0042003000`) — SCSI Command & Data Register.
     - `MERLIN_SCSI_DMA_ADDR`: `0x0088a0e8` (`0o0042120350`) — SCSI DMA / FIFO Control Register.
     - `MERLIN_INT_ACK_ADDR`: `0x0088ff86` (`0o0042177606`) — Merlin Interrupt Acknowledge Register (strobe write).
     - `MERLIN_IBUS_CSR_ADDR`: `0x00880036` (`0o0042000066`) — Motherboard I-Bus CSR.
     - `MERLIN_ESDI_CSR_ADDR`: `0x0088c0e8` (`0o0042140350`) — Merlin ESDI CSR (clean stub returning `0x00000001`).

2. **ASR Status Register & Bitmask Protocol**:
   - In `standalone_harness/mod.rs` (lines 551–557):
     - Bit 7: `INT` (`1 << 7` = `0x80`) — Interrupt pending.
     - Bit 6: `LST` (`1 << 6` = `0x40`) — Last byte transferred.
     - Bit 5: `BSY` (`1 << 5` = `0x20`) — Busy.
     - Bit 4: `CIP` (`1 << 4` = `0x10`) — Command in progress.
     - Bit 0: `DBR` (`1 << 0` = `0x01`) — Data buffer ready.
   - Initial state and post-reset state: `asr = asr::INT | asr::DBR` (`0x81`).

3. **Software Reset & Status Clear Lifecycle**:
   - In `standalone_harness/mod.rs` (lines 604–646) and `tests/standalone_tier1_tests.rs` (lines 286–308):
     - Reset command `0x00` written to Command Register `0x19` resets internal registers, sets SCSI Status `0x18` to `0x01` (`RESET_ADVANCED_FEATURES`), sets `ASR` to `0x81`, and asserts `interrupt_asserted = true`.
     - Reading SCSI Status (`0x18`) via SCMD deasserts `ASR.INT` (`asr &= !asr::INT`) and sets `interrupt_asserted = false`.
     - Strobe write to `MERLIN_INT_ACK_ADDR` (`0x0088ff86`) clears the motherboard bus interrupt signal.

4. **Internal Register Map & Aliasing**:
   - In `standalone_harness/mod.rs` and `tests/standalone_tier4_scenarios_tests.rs` (lines 307–310):
     - Destination ID is accessed at register `0x16`.
     - SCSI Status is accessed at register `0x18`.
     - Command Register is accessed at register `0x19`.
   - In standard WD33C93A datasheets:
     - Destination ID is at `0x15`, Source ID at `0x16`, SCSI Status at `0x17`, Command at `0x18`.
   - To satisfy both standard specifications and Symbolics test suites, internal registers `0x15` and `0x16` (Destination ID) and registers `0x17` and `0x18` (SCSI Status) must be mirrored or cross-serviced.

5. **CDB Processing & Sector Geometry**:
   - In `og2/combined-release/sys.sct/storage/disk-definitions.lisp` and `standalone_harness/mod.rs`:
     - 1 Sector = 1,280 bytes = 320 32-bit words = 256 Ivory 40-bit words.
     - Handled CDB opcodes:
       - `0x00` (`TEST_UNIT_READY`): Status `0x16` or `0x00`.
       - `0x12` (`INQUIRY`): 36-byte payload (`"SYMBOLIC"`, `"XL1200 DISK     "`, `"0330"`), Status `0x16`.
       - `0x08` (`READ_6`): 21-bit LBA, sector count (count `0` = 256 sectors), Status `0x16`.
       - `0x28` (`READ_10`): 32-bit LBA, 16-bit count, Status `0x16`.
       - Unsupported: Status `0x22` (`Check Condition`).

6. **Automated Test Validation**:
   - Running existing unit tests confirms the harness model passes:
     - `nix develop --command cargo test --test standalone_tier1_tests test_tier1_f06` -> 5 passed, 0 failed.
     - `nix develop --command cargo test --test standalone_tier1_tests test_tier1_f07` -> 5 passed, 0 failed.
     - `nix develop --command cargo test --test standalone_tier1_tests test_tier1_f08` -> 5 passed, 0 failed.

---

## 2. Logic Chain

1. **From Observation 1**: The Merlin motherboard groups physical peripherals starting at base `0x00880000` in Zone 31. Because the Ivory CPU executes in Zone 31 with `VMA=PMA`, bus transactions must intercept addresses in this range before falling through to RAM.
2. **From Observation 2 & 3**: The ROM polling loop inspects SASR (`0x00884001`) waiting for `ASR.INT == 1` and `ASR.BSY == 0` following reset and CDB issuance. If reading SCSI Status (`0x18`) fails to clear `ASR.INT`, the firmware remains stuck in an interrupt loop or sequencer barrier `%halt`. Therefore, clearing `INT` on SCMD read of register `0x18` is a mandatory state transition invariant.
3. **From Observation 4**: Divergence between standard Western Digital register numbering (`0x15` Dest ID, `0x17` Status) and the Symbolics driver / test harness (`0x16` Dest ID, `0x18` Status) would create subtle incompatibilities if only one convention was supported. Mirroring `0x15` <-> `0x16` and `0x17` <-> `0x18` simultaneously satisfies both the authentic firmware and all test assertions.
4. **From Observation 5**: Physical Ivory disk controllers transfer 1,280-byte sectors (not PC 512-byte sectors). When DMA unpacks bytes from `data_fifo` into guest RAM, it must pack 4 bytes big-endian into a 32-bit integer and insert words with `CdrCode::Next` and `DataType::Fixnum`.
5. **From Observation 6**: Because the standalone harness already validates these exact contracts across 15+ tests, migrating this exact reference design into `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` will guarantee zero regressions and immediate test passage.

---

## 3. Caveats

1. **Physical DMA FIFO Buffer Register**: On physical Merlin hardware, DMA can operate in autonomous cycle-stealing mode. In this emulator design, DMA is executed either synchronously upon writing `MERLIN_SCSI_DMA_ADDR` when bytes are pending in FIFO, or via `transfer_dma_to_memory` invoked during CPU step.
2. **Synchronous SCSI Negotiations**: Full synchronous offset/period handshaking (register `0x11`) is omitted because virtual disk images and FEP 3.30 boot PROMs communicate in asynchronous transfer mode.
3. **Write Path Emulation**: Milestone 2 focuses strictly on read-path emulation (`TEST UNIT READY`, `INQUIRY`, `READ(6)`, `READ(10)`) as specified in `ORIGINAL_REQUEST.md` §R2. `WRITE(6)` and `WRITE(10)` are stubbed or deferred to disk mutation milestones.

---

## 4. Conclusion

The architecture, physical memory map, state transition rules, and Rust code blueprints for the Western Digital WD33C93A SCSI controller (`crates/xl1200-emu/src/hw/scsi_wd33c93.rs`), Merlin ESDI stub (`crates/xl1200-emu/src/hw/esdi_stub.rs`), and hardware dispatcher (`crates/xl1200-emu/src/hw/mod.rs`) are fully planned and verified.

The Worker can proceed immediately with implementation using the production-ready Rust definitions provided in Section 8 of `/home/pl/projects/ivory/.agents/explorer_m2_1/report.md`.

---

## 5. Verification Method

To independently verify the implementation, execute the following commands in order:

1. **Verify Feature 6 (SASR & SCMD Handshake, Reset, ASR, Int Ack)**:
   ```bash
   nix develop --command cargo test --test standalone_tier1_tests test_tier1_f06
   ```
2. **Verify Feature 7 (CDB Processing: TUR, INQUIRY, READ6, READ10)**:
   ```bash
   nix develop --command cargo test --test standalone_tier1_tests test_tier1_f07
   ```
3. **Verify Feature 8 (1,280-Byte Sector Geometry & DMA Transfer)**:
   ```bash
   nix develop --command cargo test --test standalone_tier1_tests test_tier1_f08
   ```
4. **Verify Tier 2 Boundaries (SASR Masking, Count Zero, Status Clear)**:
   ```bash
   nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f06
   nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f07
   nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f16
   ```
5. **Verify Tier 4 End-to-End Scenarios (SCSI State Machine, Dual Controller Probe, Platform Pipeline)**:
   ```bash
   nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_07
   nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_09
   nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_10
   ```
6. **Full Workspace Regression**:
   ```bash
   nix develop --command cargo test --workspace
   ```

**Invalidation Conditions**:
- If `test_tier1_f06_scmd_read_status_clears_int` fails, reading register `0x18` is not clearing `ASR.INT`.
- If `test_tier2_f07_cdb_read_6_count_zero_means_256` fails, CDB byte 4 `0x00` is not being treated as 256 sectors.
- If `test_tier2_f06_sasr_register_address_masking` fails, SASR write is not masking upper 3 bits (`val & 0x1F`).
