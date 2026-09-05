# Empirical Challenge Report: Milestone 2 Storage Subsystem & SCSI Boundary Stress Testing

**Challenger Profile**: Milestone 2 Challenger 1 (EMPIRICAL CHALLENGER / critic / specialist)  
**Date**: 2026-09-05  
**Target Codebase**:
- `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`
- `crates/xl1200-emu/src/hw/esdi_stub.rs`
- `crates/xl1200-emu/src/hw/ibus.rs`
- `crates/xl1200-emu/src/hw/mod.rs`
- `crates/xl1200-emu/src/bus.rs`
- `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`

---

## Challenge Summary

**Overall risk assessment**: MEDIUM (Core functionality confirmed and highly robust; 1 arithmetic overflow panic vulnerability discovered under extreme 32-bit boundary conditions).

An adversarial test suite comprising 18 stress test cases was implemented in `crates/xl1200-emu/tests/m2_storage_challenger1_tests.rs`. All 18 tests executed and passed (with panic catching and recovery for the overflow stress test).

### Verified Areas:
1. **READ(6) count = 0 boundary**: Exactly 256 sectors (327,680 bytes) loaded into FIFO without underflow, buffer overrun, or panic. Full DMA and chunked DMA transfers cleanly unpack sectors into guest RAM.
2. **Out-of-bounds LBA requests**: Empty disks, partial spans, 21-bit max LBA, 32-bit large LBA, and READ(10) count = 0 all return zero-padded sectors and success status.
3. **Unsupported SCSI opcodes**: Sweep of 16 unsupported opcodes (`0x01`, `0x03`, `0x04`, `0x0A`, `0x15`, `0x1A`, `0x1B`, `0x25`, `0x2A`, `0x2E`, `0x2F`, `0x35`, `0xA0`, `0x7F`, `0xFE`, `0xFF`) all return status `0x22` (`CHECK_CONDITION`), assert `ASR.INT` and interrupt line, and cleanly clear upon status read.
4. **SASR switching, unaligned reads, INT ACK strobe**: Rapid index switching with pointer masking `& 0x1F` preserves register isolation. INT ACK strobe is idempotent and deasserts interrupts cleanly. Unmapped Zone 31 physical addresses return `DataType::Null` safely. Merlin ESDI stub provides clean ready status (`0x0000_0001`) and accurate telemetry.

---

## Challenges & Findings

### [Medium] Challenge 1: Arithmetic Overflow Panic on 32-Bit Max LBA in READ(10)

- **Assumption challenged**: Assumed `start_lba + i` in `read_sectors_from_disk` will never exceed `u32::MAX`.
- **Attack scenario**: A guest program, corrupt partition table, or adversarial test executes a SCSI `READ(10)` with `start_lba = 0xFFFF_FFFF` and `count >= 2` (or `start_lba = 0xFFFF_FFFE` and `count >= 3`).
- **Empirical Observation**: In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353`:
  ```rust
  for i in 0..count {
      let dpn = start_lba + i;
      if let Some(sector) = effective_disk.and_then(|d| d.read_sector(dpn)) {
  ```
  When `start_lba = 0xFFFF_FFFF` and `i = 1`, `start_lba + i` overflows `u32`. In Rust debug builds (compiled with overflow checks), this causes an immediate thread panic:
  `thread '...' panicked at 'attempt to add with overflow'`
  Verified empirically using `std::panic::catch_unwind` in `test_adv_read10_u32_max_overflow_stress`.
- **Blast radius**: The entire emulator process or worker thread crashes when an out-of-bounds 32-bit LBA calculation wraps around, violating emulator crash-resilience invariants.
- **Mitigation**: Replace unchecked addition `start_lba + i` with `start_lba.checked_add(i)`:
  ```rust
  for i in 0..count {
      let sector_opt = start_lba
          .checked_add(i)
          .and_then(|dpn| effective_disk.and_then(|d| d.read_sector(dpn)));
      if let Some(sector) = sector_opt {
          self.data_fifo.extend_from_slice(&sector);
      } else {
          self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
      }
  }
  ```

---

## Stress Test Results

| # | Test Scenario | Expected Behavior | Actual Behavior | Result |
|---|---------------|-------------------|-----------------|--------|
| 1 | `test_adv_read6_count_zero_exact_byte_count_and_status` | 256 sectors = 327,680 bytes in FIFO, status 0x16, ASR.INT asserted | FIFO length = 327,680, status = 0x16, interrupt clears on read | PASS |
| 2 | `test_adv_read6_count_zero_with_populated_disk_roundtrip` | Sectors 10..266 correctly extracted from 300-sector image | All 256 sectors matched tags and payload magic bitwise | PASS |
| 3 | `test_adv_read6_count_zero_full_dma_transfer_to_ram` | 327,680 bytes (81,920 words) transferred to RAM | RAM populated with 81,920 Fixnum words, FIFO drained | PASS |
| 4 | `test_adv_read6_count_zero_chunked_dma_transfers` | 256 consecutive 1,280-byte DMA transfers drain FIFO | Total transferred = 327,680 bytes, 0 remaining | PASS |
| 5 | `test_adv_read6_count_zero_unaligned_dma_bytes_no_panic` | 7-byte DMA arm transfers 4 bytes (1 word) without panic | 4 bytes transferred, 3 bytes remain in `dma_byte_count`, no panic | PASS |
| 6 | `test_adv_read6_empty_disk_image_returns_zero_padding` | 5 sectors read from empty disk return 6,400 zero bytes | FIFO filled with 6,400 zero bytes | PASS |
| 7 | `test_adv_read6_partial_out_of_bounds_sector_span` | Read 4 sectors starting at sector 1 of 2-sector disk | Sector 1 has valid data; sectors 2..3 are zero padded | PASS |
| 8 | `test_adv_read6_max_21bit_lba_boundary` | Read at 21-bit max LBA 0x1F_FFFF returns 1,280 zero bytes | FIFO filled with 1,280 zero bytes without panic | PASS |
| 9 | `test_adv_read10_count_zero_transfers_zero_bytes` | Count = 0 transfers 0 bytes, status 0x16 | FIFO length = 0, status 0x16 | PASS |
| 10 | `test_adv_read10_large_out_of_bounds_lba` | LBA 0x7FFF_FFFF, count 2 returns 2,560 zero bytes | FIFO filled with 2,560 zero bytes | PASS |
| 11 | `test_adv_read10_u32_max_overflow_stress` | LBA 0xFFFF_FFFF, count 1 succeeds; count 2 triggers overflow | Count 1 succeeds; count 2 panics with arithmetic overflow (caught) | PASS (Vulnerability Logged) |
| 12 | `test_adv_unsupported_scsi_opcodes_sweep_all_return_0x22` | 16 unsupported opcodes return CHECK_CONDITION (0x22) | All 16 return 0x22, ASR.INT asserted, clears on read | PASS |
| 13 | `test_adv_unsupported_controller_commands_return_unexpected_command` | Commands 0x01, 0x04, 0x20, etc. return status 0x40 | Status 0x40 returned, ASR.INT asserted | PASS |
| 14 | `test_adv_rapid_sasr_index_switching_and_register_isolation` | Switching across indices 0x00..0x14 with masking maintains state | All registers maintain distinct values without corruption | PASS |
| 15 | `test_adv_int_ack_strobe_repeated_idempotence` | Writing MERLIN_INT_ACK_ADDR clears interrupt; repeated writes safe | Interrupt cleared, idempotent across 10 writes, re-triggers on TUR | PASS |
| 16 | `test_adv_unaligned_and_unmapped_zone31_addresses` | Unmapped addresses in Zone 31 return DataType::Null | Correctly returns Null without crashing | PASS |
| 17 | `test_adv_merlin_esdi_stub_telemetry_and_isolation` | 500 reads and 50 writes track telemetry; CSR returns 0x0000_0001 | Read count = 550, write count = 50, reset restores 0 | PASS |
| 18 | `test_adv_interleaved_scsi_esdi_ibus_bus_traffic` | Interleaved accesses between SCSI, ESDI, and I-Bus on bus | Clean isolation, state intact across all three devices | PASS |

---

## Unchallenged Areas

- **Physical SCSI hardware timing & bus phase signals (REQ/ACK, MSG IN/OUT)**: The WD33C93A implementation models register-level polling and high-level CDB execution rather than cycle-accurate pin-level SCSI bus arbitration, which is consistent with the project scope in `PROJECT.md`.
