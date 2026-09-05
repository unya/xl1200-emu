# Forensic Audit Handoff Report: Milestone 2 — Storage Subsystem Emulation

## 1. Observation
- **Integrity Mode Ground Truth**:
  - `ORIGINAL_REQUEST.md` line 225 explicitly specifies `Integrity mode: development`.
- **Target Files Directly Inspected**:
  - `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (lines 1–396):
    - Lines 12–23: Defined physical addresses (`WD33C93_SASR_ADDR = 0x0088_4001`, `WD33C93_SCMD_ADDR = 0x0088_0600`, `MERLIN_SCSI_DMA_ADDR = 0x0088_A0E8`, `MERLIN_INT_ACK_ADDR = 0x0088_FF86`) and sector geometry (`SECTOR_BYTES = 1280`, `SECTOR_WORDS32 = 320`, `SECTOR_IVORY_WORDS = 256`).
    - Lines 58–132: `ScsiBlockDevice` trait and concrete implementations `RawImageBlockDevice` and `MemoryBlockDevice` reading real sector byte arrays.
    - Lines 217–224: `write_sasr` masks register pointer with `0x1F`; `read_sasr` returns `self.asr`.
    - Lines 227–267: `write_scmd` and `read_scmd` access `internal_regs[sasr]`, handle destination ID aliasing (0x15 <-> 0x16), and clear `ASR.INT` and deassert interrupt on status register (0x17/0x18) read.
    - Lines 270–295: `execute_command` processes `RESET` (0x00), `SELECT_ATN_TRANSFER` (0x08), and unexpected commands (0x40).
    - Lines 298–342: `process_cdb` parses opcodes `0x00` (`TEST_UNIT_READY`), `0x12` (`INQUIRY` loading 36-byte SCSI-2 response), `0x08` (`READ_6` extracting 21-bit LBA and handling count 0 as 256), and `0x28` (`READ_10` extracting 32-bit LBA and 16-bit count).
    - Lines 344–361: `read_sectors_from_disk` dynamically loops over sector indices, querying `effective_disk.read_sector(dpn)`.
    - Lines 367–394: `transfer_dma_to_memory` unpacks 4-byte chunks as big-endian integers `(b0 << 24) | (b1 << 16) | (b2 << 8) | b3`, inserting `Word::new(CdrCode::Next, DataType::Fixnum, val)` into the given RAM `HashMap` at `dest_addr + i`.
  - `crates/xl1200-emu/src/hw/esdi_stub.rs` (lines 1–66):
    - Implements `MerlinEsdiStub` at `0x0088c0e8` (`MERLIN_ESDI_CSR_ADDR`).
    - `read_csr` increments `read_count` and returns ready/idle status `0x0000_0001` per `PROJECT.md` contract.
    - `write_csr` increments `write_count` and stores the written value in `self.csr`.
  - `crates/xl1200-emu/src/hw/ibus.rs` (lines 1–69):
    - Implements `MerlinIBusCsr` at `0x00880036` (`MERLIN_IBUS_CSR_ADDR`).
    - Defaults to `0x0000_0003` (`PARITY_ENABLE | CLOCK_100MHZ`).
    - Supports reading and writing CSR, updating clock mode and parity flags.
  - `crates/xl1200-emu/src/hw/mod.rs` (lines 1–163):
    - `HardwareManager` wraps `scsi`, `esdi`, and `ibus` in `RefCell` and `interrupt_pending` in `Cell`.
    - Implements `RefUnwindSafe` and `UnwindSafe`.
    - `is_hardware_address`, `read_word`, and `write_word` route all physical peripheral registers.
  - `crates/xl1200-emu/src/bus.rs` (lines 66–123):
    - `normalize_pma` converts Zone 31 addresses (`raw >= 0o3700000000`) to 27-bit PMAs via `raw & 0x07FF_FFFF`.
    - Routes physical registers to `HardwareManager` when present; cleanly falls through to RAM and Boot ROM when not.
  - `crates/xl1200-emu/tests/m2_storage_integration_tests.rs` (lines 1–531):
    - Contains 15 comprehensive tests covering reset handshake, ASR polling, TUR, INQUIRY, READ(6), READ(10), DMA memory transfers with real `DiskLabel` and `FepBlockHeader`, ESDI stub probe, I-Bus CSR, INT ACK strobe, Zone 31 transparency, and end-to-end bus lifecycle.
- **Pre-populated Artifact Check**:
  - Command: `find . -maxdepth 3 \( -name '*.log' -o -name '*result*' -o -name '*output*' \)` returned 0 files.
  - Command: `find .agents/ -type f \( -name '*.rs' -o -name '*.bin' -o -name '*.dump' -o -name '*.toml' \)` returned 0 files.
- **Empirical Execution Commands and Verbatim Outputs**:
  - `nix develop --command cargo build --workspace`: Exit code 0, clean build.
  - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`: Exit code 0, 15 passed, 0 failed.
  - `nix develop --command cargo test --workspace`: Exit code 0, all tests across all crates passed cleanly with 0 failures.

## 2. Logic Chain
1. *From File Inspection to Anti-Cheating Verification*: Inspection of `scsi_wd33c93.rs`, `esdi_stub.rs`, `ibus.rs`, and `bus.rs` confirmed that no test-specific shortcuts, bypasses, or canned hardcoded responses exist. Register reads reflect genuine state machines and internal arrays.
2. *From SCSI Implementation to Authentic Storage Emulation*: `process_cdb` decodes genuine CDB opcodes (`0x00`, `0x12`, `0x08`, `0x28`). `READ(6)` and `READ(10)` calculate LBAs and sector counts directly from CDB bytes and query the attached `ScsiBlockDevice`. The tests verify this with arbitrary payload words (`0x12345678`, `0xDEADBEEF`) and computed checkwords which match bitwise upon RAM retrieval.
3. *From DMA Logic to Big-Endian Fixnum Word Invariant*: `transfer_dma_to_memory` packs 4 bytes into big-endian `u32` integers and stores them as `Word::new(CdrCode::Next, DataType::Fixnum, val)` into the RAM `HashMap`, satisfying the Symbolics Ivory word format contract.
4. *From ESDI & I-Bus Models to Motherboard Interconnect*: `MerlinEsdiStub` and `MerlinIBusCsr` provide genuine register models matching the hardware layout in `PROJECT.md`. `HardwareManager` and `SystemBus` implement Zone 31 PMA normalization and interior mutability with zero regressions to existing memory access paths.
5. *From Empirical Test Execution to Verification*: Executing `cargo build --workspace`, `cargo test -p xl1200-emu --test m2_storage_integration_tests`, and `cargo test --workspace` demonstrated that all 15 M2 tests pass and 100% of workspace test suites pass with zero regressions.

## 3. Caveats
- No caveats. The Milestone 2 storage subsystem satisfies all architectural requirements and passes all forensic checks.

## 4. Conclusion
Milestone 2 (Storage Subsystem Emulation: WD33C93 SCSI Controller, Merlin ESDI Stub, Merlin I-Bus CSR, and Motherboard Bus Interconnect) exhibits zero integrity violations, authentic CDB and DMA implementation, and full regression test compliance.

**VERDICT**: **CLEAN**

## 5. Verification Method
To independently reproduce the forensic verification:
```bash
nix develop --command cargo build --workspace
nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests
nix develop --command cargo test --workspace
```
Invalidation conditions:
- Any test failure in `m2_storage_integration_tests` or across the workspace.
- Any injection of synthetic guest instructions or canned mock bootloaders in `crates/xl1200-emu/src/hw/`.
- Failure of `transfer_dma_to_memory` to write big-endian `DataType::Fixnum` words into RAM.
- Failure of `normalize_pma` to map Zone 31 addresses (`0xF888_xxxx`) to physical PMAs (`0x0088_xxxx`).
