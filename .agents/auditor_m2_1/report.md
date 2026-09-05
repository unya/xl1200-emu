# Forensic Integrity Audit Report: Milestone 2 — Storage Subsystem Emulation

**Auditor Archetype**: forensic_auditor  
**Auditor Directory**: `/home/pl/projects/ivory/.agents/auditor_m2_1/`  
**Target Milestone**: Milestone 2 (WD33C93 SCSI Controller, Merlin ESDI Stub, Merlin I-Bus CSR, Bus Interconnect)  
**Integrity Mode**: Development (per `ORIGINAL_REQUEST.md` line 225)  
**Final Binary Verdict**: **CLEAN**

---

## 1. Executive Summary

A comprehensive forensic integrity audit was conducted on the Milestone 2 implementation in `crates/xl1200-emu` for the Symbolics Ivory XL1200 hardware platform. The audit verified source code authenticity, register state machine behavior, SCSI Command Descriptor Block (CDB) decoding, virtual disk reading, DMA data packing and transfer, motherboard address decoding in Zone 31, and full workspace regression testing.

Zero integrity violations, zero hardcoded test returns, zero dummy facades, zero synthetic instruction streams, and zero pre-populated verification artifacts were found. All 15 dedicated Milestone 2 integration tests and 100% of workspace tests compile and pass cleanly.

---

## 2. Audit Scope & Files Inspected

The following primary implementation and verification files were audited:
- `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (396 lines): WD33C93A SCSI controller state machine, CDB processing, FIFO, DMA transfer.
- `crates/xl1200-emu/src/hw/esdi_stub.rs` (66 lines): Merlin ESDI clean register stub returning ready status `0x0000_0001`.
- `crates/xl1200-emu/src/hw/ibus.rs` (69 lines): Merlin Motherboard I-Bus Control & Status Register.
- `crates/xl1200-emu/src/hw/mod.rs` (163 lines): `HardwareManager`, interior mutability via `RefCell`/`Cell`, memory-mapped register dispatcher.
- `crates/xl1200-emu/src/bus.rs` (171 lines): `SystemBus` Zone 31 PMA normalization (`normalize_pma`), hardware routing, and RAM/ROM fallback.
- `crates/xl1200-emu/tests/m2_storage_integration_tests.rs` (531 lines): 15 end-to-end integration tests.

---

## 3. Forensic Check Results

### Check 1: Hardcoded Test Returns, Fake String Emitters & Test Circumvention
- **Analysis**:
  - `scsi_wd33c93.rs`: `read_sasr()` dynamically returns `self.asr`; `read_scmd()` dynamically returns `self.internal_regs[self.sasr as usize]`. Neither function returns hardcoded constants to satisfy specific tests.
  - `process_cdb()`: Real opcode parsing on `self.internal_regs[0x03]`. Does not inspect caller addresses or test-specific signatures.
  - `transfer_dma_to_memory()`: Unpacks bytes dynamically from `self.data_fifo` as big-endian 32-bit words and inserts `DataType::Fixnum` words into the provided RAM map.
  - No synthetic guest instructions or banned mock bootloader symbols (`generate_coprocessor_bootloader`, `install_coprocessor_bootloader`, `mock_bootloader`) exist in the codebase.
  - No synthetic FEP command strings or fake prompts (`"FEP> "`, `"Machine Status: Running"`, etc.) are injected into memory buffers.
- **Status**: **PASS (CLEAN)**

### Check 2: Authentic SCSI CDB Decoding & Real Virtual Disk Reading
- **Analysis**:
  - `TEST UNIT READY` (`0x00`): Clears status, asserts completion status `0x16`, sets `ASR.INT`, and asserts interrupt line.
  - `INQUIRY` (`0x12`): Populates data FIFO with 36-byte response complying with ANSI SCSI-2 standards (`"SYMBOLIC"`, `"XL1200 DISK     "`, `"0330"`).
  - `READ(6)` (`0x08`): Extracts 21-bit LBA from bytes 1-3 (`internal_regs[0x04..=0x06]`) and sector count from byte 4 (`internal_regs[0x07]`). Accurately treats count 0 as 256 sectors per SCSI-1/2 standard.
  - `READ(10)` (`0x28`): Extracts 32-bit LBA from bytes 2-5 (`internal_regs[0x05..=0x08]`) and 16-bit count from bytes 7-8 (`internal_regs[0x09..=0x0A]`).
  - `read_sectors_from_disk()`: Iterates `0..count`, dynamically calling `effective_disk.read_sector(start_lba + i)` on `ScsiBlockDevice` implementations (`RawImageBlockDevice`, `MemoryBlockDevice`, `Vec<u8>`). Missing/unallocated sectors return 1,280 zero bytes.
  - Unsupported opcodes: Sets status `0x22` (`CHECK_CONDITION`) and asserts interrupt.
- **Status**: **PASS (CLEAN)**

### Check 3: Authentic DMA Transfer with Big-Endian Fixnum Word Packing
- **Analysis**:
  - `transfer_dma_to_memory()` reads 4-byte chunks from `self.data_fifo`:
    `let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;`
  - Creates genuine 40-bit tagged words: `Word::new(CdrCode::Next, DataType::Fixnum, val)`.
  - Inserts directly into `ram: &mut HashMap<u32, Word>` at `dest_addr + i`.
  - Decrements `dma_byte_count` and drains consumed bytes from FIFO.
  - Tested with real serialized `DiskLabel` (`"LABL"`, magic `0x4C41424C`) and `FepBlockHeader` (`"FEPF"`, magic `0x46455046` with calculated checkwords and arbitrary test payloads `0x12345678` and `0xDEADBEEF`). All values recovered from RAM match bitwise.
- **Status**: **PASS (CLEAN)**

### Check 4: Genuine Register Implementations for MerlinEsdiStub & MerlinIBusCsr
- **Analysis**:
  - `MerlinEsdiStub` at `0x0088c0e8`: Designed explicitly per `PROJECT.md` line 28/71 as a clean register stub returning ready/idle status (`0x0000_0001`) to permit FEP 3.30 boot probing to coexist with SCSI without hanging. Stores written values in `self.csr` and tracks `read_count` / `write_count`.
  - `MerlinIBusCsr` at `0x00880036`: Genuine register tracking clock mode (`CLOCK_100MHZ` vs 80MHz) and parity enable (`PARITY_ENABLE`), defaulting to `0x0000_0003`. Reads and writes modify and report register state correctly.
  - `MERLIN_INT_ACK_ADDR` at `0x0088ff86`: Writing clears motherboard interrupt line and deasserts `scsi.interrupt_asserted`.
- **Status**: **PASS (CLEAN)**

### Check 5: Bus Interconnect, Zone 31 Address Normalization & Unwind Safety
- **Analysis**:
  - `normalize_pma(addr)` converts Zone 31 VMAs (`raw >= 0o3700000000`) to 27-bit PMAs via `raw & 0x07FF_FFFF`.
  - Access to `0xF888_4001` (VMA) and `0x0088_4001` (PMA) route identically to SASR.
  - Non-hardware addresses transparently fall through to RAM and Boot ROM without regression.
  - `HardwareManager` and `SystemBus` implement `RefUnwindSafe` and `UnwindSafe`, allowing panic-boundary testing in challenger test harnesses.
- **Status**: **PASS (CLEAN)**

### Check 6: Pre-populated Artifacts & Layout Compliance
- **Analysis**:
  - No pre-populated `.log`, `*result*`, or `*output*` files exist in workspace.
  - No source code, tests, or binary artifacts are placed in `.agents/`.
  - All Rust source files reside in `crates/xl1200-emu/src/hw/` and `crates/xl1200-emu/src/bus.rs`.
  - Integration tests reside in `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`.
- **Status**: **PASS (CLEAN)**

---

## 4. Empirical Build and Test Execution Evidence

### 1. Build Verification
```bash
$ nix develop --command cargo build --workspace
warning: Git tree '/home/pl/projects/ivory' is dirty
    Finished `dev` profile [unoptimized + debuginfo] target(s) in 0.04s
```
**Result**: Clean compilation with exit code 0.

### 2. Milestone 2 Integration Test Execution
```bash
$ nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests
warning: Git tree '/home/pl/projects/ivory' is dirty
    Finished `test` profile [unoptimized + debuginfo] target(s) in 0.04s
     Running tests/m2_storage_integration_tests.rs (target/debug/deps/m2_storage_integration_tests-04a5804f51119422)

running 15 tests
test test_m2_memory_block_device_read_and_write ... ok
test test_m2_merlin_esdi_stub_probe_coexistence ... ok
test test_m2_merlin_ibus_csr_clock_and_parity_modes ... ok
test test_m2_scsi_inquiry_cdb_execution ... ok
test test_m2_merlin_interrupt_ack_strobe_clears_irq ... ok
test test_m2_scsi_test_unit_ready_cdb_execution ... ok
test test_m2_scsi_unsupported_opcode_sets_check_condition ... ok
test test_m2_sector_geometry_invariants ... ok
test test_m2_wd33c93_sasr_pointer_masking_and_aliasing ... ok
test test_m2_wd33c93_software_reset_and_asr_polling ... ok
test test_m2_scsi_read6_sector0_dma_to_memory ... ok
test test_m2_scsi_read6_count_zero_means_256_sectors ... ok
test test_m2_scsi_read10_kernel_block_dma_transfer ... ok
test test_m2_full_system_bus_with_hardware_lifecycle ... ok
test test_m2_zone31_vma_to_pma_transparency ... ok

test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s
```
**Result**: 15 passed, 0 failed, exit code 0.

### 3. Full Workspace Regression Test Execution
```bash
$ nix develop --command cargo test --workspace
...
test result: ok. 85 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out (standalone_tier1_tests)
test result: ok. 85 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out (standalone_tier2_boundaries_tests)
test result: ok. 20 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out (standalone_tier3_combinations_tests)
test result: ok. 10 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out (standalone_tier4_scenarios_tests)
test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out (m2_storage_integration_tests)
...
All workspace tests passed with 0 failures across all crates.
```
**Result**: Zero regressions across all workspace crates and test suites.

---

## 5. Forensic Verdict

| Forensic Check | Mode Applicability | Verdict |
|---|---|---|
| Hardcoded test results | Development / Demo / Benchmark | PASS |
| Facade implementations | Development / Demo / Benchmark | PASS |
| Fabricated verification outputs | Development / Demo / Benchmark | PASS |
| Synthetic guest code injection | Development / Demo / Benchmark | PASS |
| Genuine SCSI CDB parsing & disk reads | Development / Demo / Benchmark | PASS |
| Genuine DMA transfer & big-endian fixnums | Development / Demo / Benchmark | PASS |
| Genuine ESDI & I-Bus register models | Development / Demo / Benchmark | PASS |
| Empirical build & test execution | Development / Demo / Benchmark | PASS |

**FINAL VERDICT**: **CLEAN**
