# Milestone 2 Challenger 2 Report: Virtual Disk Sector DMA & Data Integrity Verification

## Challenge Summary

- **Target**: `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`, `crates/xl1200-emu/src/hw/mod.rs`, `crates/xl1200-emu/src/bus.rs`, `crates/ivory-disk/`
- **Challenger**: Milestone 2 Challenger 2 (EMPIRICAL CHALLENGER: critic & specialist)
- **Overall Risk Assessment**: LOW
- **Verdict**: **CONFIRMED**

The end-to-end data integrity of virtual disk image generation (`ivory-disk`), SCSI CDB processing (`READ(6)` / `READ(10)` via `Wd33c93Controller`), and DMA memory transfer into guest RAM (`transfer_dma_to_memory` and Zone 31 bus interconnect) is **CONFIRMED** with 100% bitwise parity. Panic safety and unwind safety across bus operations are validated.

---

## Challenges & Stress Scenarios Evaluated

### [Low Risk] Challenge 1: Bitwise Data Integrity & Big-Endian Packing
- **Assumption Challenged**: SCSI DMA transfer correctly unpacks 1,280-byte sectors from `Wd33c93Controller::data_fifo` into 320 32-bit big-endian words with `DataType::Fixnum` tag and `CdrCode::Next` without byte inversion or truncation.
- **Attack Scenario**: Test Sector 0 (`DiskLabel`) and subsequent kernel blocks (`IFEP-Kernel`, including the cold boot entry vector at offset 36,443) by extracting bytes from guest RAM words (`word.data().to_be_bytes()`) and comparing against the raw disk image slice.
- **Blast Radius**: If bytes were swapped or packed with wrong endianness, Genera filesystem structures and FEP binary instructions would execute corrupted opcodes or fail volume mounting.
- **Empirical Findings**: Verified 100% bitwise identity:
  - Sector 0 (`DiskLabel`): Word 0 is `0x4C41424C` (`"LABL"`), tag `DataType::Fixnum`, cdr `CdrCode::Next`. All 1,280 bytes match `disk_image[0..1280]`.
  - Kernel Block 0 (DPN `kernel_start_dpn`): Word 0 is `0x46455046` (`"FEPF"`), block index 0, checkwords A & B valid, payload header `"IFEP promH"` matches.
  - Kernel Block 144 (containing cold boot entry vector at word index 36,443): 5-byte instruction matches authentic `IFEP-Kernel` binary byte-for-byte.
- **Mitigation**: Existing packing logic `(b0 << 24) | (b1 << 16) | (b2 << 8) | b3` with `Word::new(CdrCode::Next, DataType::Fixnum, val)` is verified correct.

### [Low Risk] Challenge 2: Fractional & Non-Multiple-of-4 DMA Transfer Counts
- **Assumption Challenged**: The DMA engine safely handles transfer requests with fractional byte counts not divisible by 4 (e.g. 7 bytes, 1,281 bytes, 3 bytes).
- **Attack Scenario**: Arm DMA with 7 bytes when FIFO contains 9 bytes; request subsequent 4-byte transfer; test 3-byte transfer (less than 1 full word).
- **Blast Radius**: Could cause buffer overread in FIFO or write corrupt/partial words into RAM.
- **Empirical Findings**: `transfer_dma_to_memory` calculates `words_to_copy = bytes_to_copy / 4` and `actual_bytes = words_to_copy * 4`.
  - For 7 bytes: copies 4 bytes (1 word), leaving 3 in `dma_byte_count` and 5 in `data_fifo`.
  - For 3 bytes: copies 0 bytes, preserving all remaining FIFO bytes.
  - Subsequent 4-byte transfer correctly drains next word without data loss.
- **Mitigation**: Logic properly enforces 32-bit word alignment.

### [Low Risk] Challenge 3: DMA Count Exceeding FIFO Capacity
- **Assumption Challenged**: Arming DMA with a count greater than available FIFO data does not panic or create uninitialized RAM entries.
- **Attack Scenario**: Arm DMA with 2,560 bytes when FIFO only holds 1,280 bytes.
- **Blast Radius**: Potential indexing panic or RAM pollution.
- **Empirical Findings**: Controller copies exactly 1,280 bytes (320 words), leaves FIFO empty, and retains remaining unsatisfied count (1,280) in `dma_byte_count`.
- **Mitigation**: `bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize)` protects against overruns.

### [Low Risk] Challenge 4: Panic Safety & Unwind Recovery across Bus Interconnect
- **Assumption Challenged**: Bus operations during SCSI and DMA activity survive panics inside `std::panic::catch_unwind` without poisoning `RefCell` or violating `RefUnwindSafe`.
- **Attack Scenario**:
  1. Trigger deliberate panic inside a closure accessing `SystemBus` hardware registers.
  2. Inject an adversarial `PanickingBlockDevice` that panics when reading sector 7 during SCSI CDB execution.
- **Blast Radius**: If `RefMut` guards on `scsi`, `esdi`, or `ibus` inside `HardwareManager` remained locked, subsequent bus reads or writes would panic with `BorrowMutError`.
- **Empirical Findings**:
  - `HardwareManager` and `SystemBus` explicitly implement `RefUnwindSafe` and `UnwindSafe`.
  - Drop handlers cleanly release `RefMut` guards during stack unwinding.
  - Post-panic recovery is 100% operational: SASR/SCMD registers remain accessible, soft resets succeed, and subsequent DMA transfers complete without error.
- **Mitigation**: Architecture is verified panic-resilient.

### [Low Risk] Challenge 5: Full 256-Sector SCSI READ(6) DMA (Count = 0)
- **Assumption Challenged**: In `READ(6)`, count 0 is treated as 256 sectors (327,680 bytes = 81,920 words) per SCSI-2 standard, and can be DMA-transferred to RAM in a single operation.
- **Attack Scenario**: Issue `READ(6)` with count 0, arm DMA for 327,680 bytes, and verify all 81,920 words in RAM against the first 256 sectors of the disk image.
- **Blast Radius**: Buffer overflow, integer truncation, or incorrect sector count.
- **Empirical Findings**: Successfully transferred all 327,680 bytes. Reconstructed byte stream matched the disk image with 100% bitwise parity.
- **Mitigation**: Count 0 branch in `READ(6)` is verified correct.

---

## Stress Test Results

Executed via `crates/xl1200-emu/tests/m2_storage_dma_integrity_adversarial_tests.rs`:

| # | Test Name | Scenario | Expected Behavior | Actual Behavior | Result |
|---|-----------|----------|-------------------|-----------------|:------:|
| 1 | `test_c2_dma_01_fep_disk_image_generation_with_authentic_kernel` | Format 10MB disk image with `ivory-disk` and package authentic `IFEP-Kernel` | Valid `DiskLabel` ("LABL"), 195 blocks allocated, valid headers | Created 10,485,760-byte image with valid label and kernel entry | **PASS** |
| 2 | `test_c2_dma_02_scsi_read6_lba0_disk_label_bitwise_oracle` | `READ(6)` Sector 0 -> DMA transfer 1,280 bytes to RAM at `0o00100000` | 320 Fixnum words, 100% bitwise match against `disk_image[0..1280]` | Reconstructed 1,280 bytes matched byte-for-byte; all words Fixnum | **PASS** |
| 3 | `test_c2_dma_03_scsi_read10_kernel_first_block_bitwise_oracle` | `READ(10)` Kernel DPN -> DMA transfer 1,280 bytes to RAM at `0o00200000` | Block header `"FEPF"`, index 0, payload `"IFEP promH"` | 100% bitwise match against disk image kernel block slice | **PASS** |
| 4 | `test_c2_dma_04_scsi_read10_kernel_cold_boot_vector_bitwise_oracle` | `READ(10)` Block 144 -> DMA transfer cold boot entry vector word | Vector at word 36,443 matches authentic `IFEP-Kernel` binary | Byte-for-byte match with authentic 5-byte instruction stream | **PASS** |
| 5 | `test_c2_dma_05_multi_sector_read10_transfer` | `READ(10)` 5 contiguous sectors (6,400 bytes) -> DMA transfer to RAM | 1,600 Fixnum words in RAM, bitwise match | All 6,400 bytes match disk image slice across all 5 blocks | **PASS** |
| 6 | `test_c2_dma_06_bus_interconnect_zone31_dma_write` | Program CDB via bus writes, trigger DMA via `MERLIN_SCSI_DMA_ADDR` write | Words written to RAM accessible via `bus.read_word()` | Word 0 `"LABL"`, Word 1 version 1, all 320 words verified | **PASS** |
| 7 | `test_c2_dma_07_partial_and_fractional_dma_counts` | Arm DMA with 7 bytes (fractional) and 3 bytes (< 1 word) | Truncate to 4 bytes (1 word), preserve leftover FIFO bytes | 4 bytes copied, 3 remain in `dma_byte_count`, 5 in FIFO | **PASS** |
| 8 | `test_c2_dma_08_dma_count_greater_than_fifo` | Arm DMA with 2,560 bytes when FIFO only has 1,280 bytes | Transfer 1,280 bytes, leave unsatisfied count in register | Exactly 1,280 bytes copied, `dma_byte_count` remains 1,280 | **PASS** |
| 9 | `test_c2_dma_09_fifo_drain_and_sequential_reuse` | Sequential transfer of Sector 0 and Sector 1 into separate RAM buffers | Clean FIFO drain, no data leakage between buffers | Buffer A has "LABL", Buffer B has "FEPF", no cross-pollution | **PASS** |
| 10 | `test_c2_dma_10_out_of_bounds_lba_zero_padding` | Read out-of-bounds LBA 999,999 -> DMA to RAM | Zero-filled sector (1,280 zeroes) into RAM | 320 Fixnum words with value 0, no panics | **PASS** |
| 11 | `test_c2_dma_11_panic_safety_unwind_safe_trait_bounds` | Assert `UnwindSafe` and `RefUnwindSafe` on bus and peripheral controllers | Trait bounds satisfied | `SystemBus`, `HardwareManager`, `MerlinEsdiStub`, `MerlinIBusCsr` pass | **PASS** |
| 12 | `test_c2_dma_12_panic_safety_bus_operations_catch_unwind` | Inject panic during bus access inside `catch_unwind` | Panic caught; bus and controllers remain usable | Bus recovers cleanly, software reset and status read succeed | **PASS** |
| 13 | `test_c2_dma_13_panic_safety_adversarial_panicking_block_device` | Adversarial block device panics on DPN 7 inside `catch_unwind` | Panic caught; controller recovers after attaching valid disk | `RefMut` released; reset and subsequent DMA of Sector 0 pass | **PASS** |
| 14 | `test_c2_dma_14_panic_safety_interleaved_esdi_and_scsi_with_panics` | Interleave ESDI CSR writes and SCSI operations with panics | Controllers maintain state and telemetry without corruption | ESDI preserves written value and write count; I-Bus intact | **PASS** |
| 15 | `test_c2_dma_15_scsi_read6_count_zero_256_sectors_dma_integrity` | `READ(6)` with count = 0 (256 sectors = 327,680 bytes) -> DMA | 81,920 Fixnum words transferred to RAM | 100% bitwise match across all 256 sectors against disk image | **PASS** |

---

## Unchallenged Areas

- **Physical SCSI Bus Timing & Target Disconnect/Reselect**: Emulation model is synchronous; physical asynchronous target disconnect / reselect bus arbitration is not modeled (not required by Symbolics FEP boot PROM driver).
- **Physical Merlin ESDI Sector Read Pipeline**: The Merlin ESDI controller is intentionally modeled as a clean ready register stub at `0x0088c0e8` (`0o0042140350`) per Milestone 2 specifications.
