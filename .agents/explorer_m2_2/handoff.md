# Handoff Report: Milestone 2 Explorer 2 — SCSI CDB Engine, 1280-Byte Sector Reads & Merlin DMA

**Author**: Milestone 2 Explorer 2 (Technical Planning & Architecture)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m2_2/`  
**Target Milestone**: Milestone 2 — Storage Subsystem Emulation  

---

## 1. Observation

1. **SCSI Controller & DMA Architecture**:
   - In `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md` lines 107–110:
     - `0x00884001`: `WD33C93_SASR` (SCSI Address & Status Register, R/W)
     - `0x00880600`: `WD33C93_SCMD` (SCSI Command / Data Register, R/W)
     - `0x0088a0e8`: `MERLIN_SCSI_DMA` (SCSI DMA / FIFO Control Register, R/W)
     - `0x0088ff86`: `MERLIN_INT_ACK` (Interrupt Acknowledge strobe, Write-only)
   - In `og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~` lines 55–58:
     ```lisp
     (defconstant %page-size32 #+3600 288 #+(and IMach (not VLM)) 320 #+VLM 2048)
     (defconstant si:disk-sector-data-size32 %page-size32)
     (defconstant si:disk-block-length-in-bytes (* %page-size32 4))
     ```
     Establishing that for hardware Ivory, disk sector size is $320 \times 4 = 1,280$ bytes = 256 40-bit Ivory words.

2. **Reference Model Implementation in Test Harness**:
   - In `crates/xl1200-emu/tests/standalone_harness/mod.rs` lines 648–744:
     - `execute_command(scsi_cmd::SELECT_ATN_TRANSFER)` sets `asr::CIP | asr::BSY`, clears status, invokes `process_cdb(disk)`, sets `asr::INT`, and sets completion status `0x16`.
     - `process_cdb` handles:
       - `TEST_UNIT_READY` (`0x00`): sets status `0x00`.
       - `INQUIRY` (`0x12`): builds 36-byte response with vendor `"SYMBOLIC"`, product `"XL1200 DISK     "`, and revision `"0330"`.
       - `READ_6` (`0x08`): extracts 21-bit LBA from regs `0x04`–`0x06`, count in `0x07` (with count 0 defaulting to 256 sectors).
       - `READ_10` (`0x28`): extracts 32-bit LBA from regs `0x05`–`0x08`, 16-bit count from `0x09`–`0x0A`.
       - Unsupported opcodes: sets status `0x22` (`Check Condition`).
     - `transfer_dma_to_memory` packs 4 bytes big-endian per 32-bit word, inserts `Word::new(CdrCode::Next, DataType::Fixnum, val)` into RAM at `dest_addr + i`, decrements `dma_byte_count`, and drains `data_fifo`.

3. **Current Test Suite Execution Status**:
   - Running `nix develop --command cargo test`:
     - 85 tests in `tests/standalone_tier1_tests.rs` and `standalone_tier2_boundaries_tests.rs` pass.
     - 20 tests in `tests/standalone_tier3_combinations_tests.rs` pass.
     - 10 tests in `tests/standalone_tier4_scenarios_tests.rs` pass.
     - 54 tests in `crates/ivory-disk` pass.

4. **Production Code Layout**:
   - `crates/xl1200-emu/src/hw/` does not exist yet.
   - `crates/xl1200-emu/Cargo.toml` currently lacks the `ivory-disk` dependency:
     ```toml
     ivory-core = { path = "../ivory-core" }
     ivory-rom = { path = "../ivory-rom" }
     ivory-disasm = { path = "../ivory-disasm" }
     ```

---

## 2. Logic Chain

1. **Command Execution Mechanics**:
   - From Observation 1 and 2, firmware triggers SCSI transactions by writing `0x08` (`SELECT_ATN_TRANSFER`) to Command Register `0x19`.
   - The CDB must be extracted from internal registers `0x03` through `0x0E`.
   - Register `0x03` holds the SCSI opcode.
   - The controller must transition ASR flags: asserting `CIP` and `BSY` during execution, then deasserting `CIP` and `BSY` and asserting `INT` on completion.

2. **CDB Parsing & Boundary Semantics**:
   - In `READ(6)` (opcode `0x08`), standard SCSI specification dictates that a transfer length of `0` denotes `256` sectors. Observation 2 and test `test_tier2_f07_cdb_read_6_count_zero_means_256` confirm this.
   - In `INQUIRY` (opcode `0x12`), `standalone_tier1_tests.rs` lines 348–362 explicitly assert vendor `"SYMBOLIC"`, product `"XL1200 DISK     "`, and revision `"0330"`.
   - In `READ(10)` (opcode `0x28`), 32-bit LBA spans registers `0x05`–`0x08` and count spans `0x09`–`0x0A`.
   - Any unknown opcode sets status `0x22` and asserts `ASR.INT`.

3. **Sector Geometry & Disk Interfacing**:
   - From Observation 1, each sector is exactly 1,280 bytes = 320 32-bit words = 256 40-bit Ivory words.
   - Offset on disk is $\text{LBA} \times 1280$.
   - When reading unallocated sectors, the controller must pad with 1,280 zero bytes (`[0u8; 1280]`) rather than panicking.
   - `ivory-disk` should be added to `crates/xl1200-emu/Cargo.toml` so that `xl1200-emu` can parse virtual disk files.

4. **DMA Transfer into Guest RAM**:
   - When DMA is activated via `MERLIN_SCSI_DMA_ADDR` (`0x0088a0e8`), `transfer_dma_to_memory` copies bytes from `data_fifo` into `bus.ram`.
   - Word packing: 4 bytes are packed big-endian into a 32-bit integer `val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3`.
   - Word insertion: Stored as `Word::new(CdrCode::Next, DataType::Fixnum, val)`.
   - Destination address: Increments linearly by 1 for each 32-bit word (`dest_addr + i`).
   - Boundary behaviors: Odd byte counts (e.g. 7 bytes) truncate to 4 bytes with remaining 3 bytes preserved in FIFO; 0 byte count leaves RAM untouched.

---

## 3. Caveats

1. **ESDI vs SCSI Scope**: Only SCSI (WD33C93) and Merlin DMA are investigated here; the ESDI register stub (`0x0088c0e8`) and motherboard I-Bus CSR (`0x00880036`) are assigned to Explorer 3.
2. **SASR/SCMD Register Level State Machine**: Internal register indexing and reset handshake are coordinated with Explorer 1. The CDB engine defined here directly slots into Explorer 1's SASR/SCMD register dispatcher.
3. **Paging Mode**: Hardware Ivory boot ROM accesses physical RAM and I/O in Zone 31 (VMA=PMA). Virtual page translation via PHT is not yet enabled during early ROM boot.

---

## 4. Conclusion

1. The Worker must implement `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` following the reference design documented in Section 7 of `report.md`.
2. The implementation must support:
   - Command `0x08` (`SELECT_ATN_TRANSFER`) execution with `ASR` flag lifecycle (`CIP`, `BSY`, `INT`, `DBR`).
   - CDB parsing for `TEST UNIT READY` (0x00), `INQUIRY` (0x12, returning `"SYMBOLIC"`, `"XL1200 DISK     "`, `"0330"`), `READ(6)` (0x08, with `count=0` -> 256 sectors), and `READ(10)` (0x28).
   - Sector translation at $\text{offset} = \text{LBA} \times 1280$, returning 1,280 zero bytes for unallocated sectors.
   - Merlin DMA transfer at `0x0088a0e8` transferring 1,280-byte blocks into guest RAM as `Fixnum` words.
   - Interrupt clearing on reading SCSI Status `0x18` or writing to `0x0088ff86`.
3. Add `ivory-disk = { path = "../ivory-disk" }` to `crates/xl1200-emu/Cargo.toml`.

---

## 5. Verification Method

1. **Full Workspace Test Command**:
   ```bash
   nix develop --command cargo test
   ```
   Must pass with 0 failures across all crates.
2. **Specific Milestone 2 SCSI & DMA Test Targets**:
   - `nix develop --command cargo test --test standalone_tier1_tests -- test_tier1_f07` (CDB execution)
   - `nix develop --command cargo test --test standalone_tier1_tests -- test_tier1_f08` (DMA transfer)
   - `nix develop --command cargo test --test standalone_tier2_boundaries_tests -- test_tier2_f07` (CDB boundaries)
   - `nix develop --command cargo test --test standalone_tier2_boundaries_tests -- test_tier2_f08` (DMA boundaries)
   - `nix develop --command cargo test --test standalone_tier3_combinations_tests -- test_tier3_combo_05` (DMA to RAM)
   - `nix develop --command cargo test --test standalone_tier4_scenarios_tests -- test_tier4_scenario_03` (Multi-block read)
3. **Invalidation Conditions**:
   - `READ(6)` with count 0 failing to transfer 256 sectors (327,680 bytes).
   - DMA transfers inserting words with tags other than `DataType::Fixnum` or byte-swapping data incorrectly.
   - Unallocated sector read returning `None` or panicking rather than zero-filled 1,280-byte sector.
   - Status read `0x18` failing to clear `ASR.INT`.
