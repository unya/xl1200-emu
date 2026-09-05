# Adversarial Challenge Report: Milestone 4 Remediation Verification (Iteration 2)

- **Author**: Milestone 4 Challenger 2 (Empirical Challenger)
- **Role**: critic, specialist
- **Date**: 2026-09-06
- **Working Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Test Target**: `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs` (26 tests, 100% pass)
- **Workspace Test Target**: `cargo test --workspace` (100% pass)

---

## Challenge Summary

**Overall risk assessment**: **MEDIUM**

The Milestone 4 remediation performed by `worker_m4_rem1` was subjected to adversarial challenge across storage, console, and memory boundaries. The empirical audit yields the following assessments:

1. **SCSI `READ(10)` Integer Overflow (Challenge 1)**: **CONFIRMED RESOLVED**.
   - In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353`, `start_lba.saturating_add(i)` successfully prevents arithmetic overflow panic on `start_lba = 0xFFFF_FFFF` with `count > 1`.
   - Out-of-bounds sectors return 1,280 zero bytes cleanly without crashing.
2. **SCSI DMA Zone 31 VMA Coherence (Challenge 2)**: **CONFIRMED RESOLVED**.
   - `dest_addr` is normalized to 27-bit PMA (`dest_addr.as_u32() & 0x07FF_FFFF`) when `dest_addr >= Address::ZONE31_VMA_BASE`.
   - RAM is unified to 27-bit normalized PMA keys (`bus.ram`). Reading via physical PMA `Address(0x0010_0000)` after DMA armed via VMA `0xF810_0000` returns the transferred data with full parity.
3. **SCSI DMA Boot ROM Overwrite Suppression (Challenge 3)**: **CONFIRMED RESOLVED**.
   - DMA writes targeting `Address(target_pma).is_boot_rom()` are skipped (`continue`), preventing insertion into RAM.
   - `bus.read_word` prioritizes `rom.read_word` over `ram` when `allow_rom_writes` is false.
   - Authentic Boot ROM opcodes remain immutable.
4. **SCSI DMA Framebuffer Routing (Challenge 4)**: **PARTIALLY RESOLVED / RESIDUAL STRIDE DEFECT IDENTIFIED**.
   - DMA targeting Framebuffer PMA (`0x0088_0000`) is now correctly intercepted and dispatched to `MerlinFramebuffer::write_word_pma`, bypassing the general RAM hash map.
   - **Residual Defect**: Multiword DMA transfers increment the target address by 1 (`pma_base + (i as u32)`) instead of 4 (`pma_base + (i as u32) * 4`). Because `write_word_pma` treats PMA as a byte address (`offset = pma - FB_BASE_ADDR`), advancing by 1 causes each 4-byte word to overlap and clobber the preceding word by 3 bytes. For a 1,280-byte sector (320 words), only 323 bytes are written, only scanlines 0..2 are marked dirty, and scanlines 3..7 are never touched.

---

## Challenges & Empirical Findings

### [Medium] Residual Challenge 4.1: Framebuffer Multiword DMA Stride Defect in HardwareManager

- **Assumption challenged**: Routing SCSI DMA to `MerlinFramebuffer::write_word_pma` faithfully streams full multi-word sectors (1,280 bytes = 320 words = 8 scanlines) into video raster memory with accurate dirty scanline tracking.
- **Attack scenario**: Firmware or bootloader arms SCSI DMA with destination `FB_BASE_ADDR` (`0x0088_0000`) to load a 1,280-byte splash or console glyph bitmap. In `crates/xl1200-emu/src/hw/mod.rs` lines 216–235:
  ```rust
  if MerlinFramebuffer::contains_pma(pma_base) {
      let bytes_to_copy = scsi.data_fifo.len().min(scsi.dma_byte_count as usize);
      let words_to_copy = bytes_to_copy / 4;
      let actual_bytes = words_to_copy * 4;
      let mut fb = self.framebuffer.borrow_mut();

      for i in 0..words_to_copy {
          let offset = i * 4;
          let b0 = scsi.data_fifo[offset] as u32;
          let b1 = scsi.data_fifo[offset + 1] as u32;
          let b2 = scsi.data_fifo[offset + 2] as u32;
          let b3 = scsi.data_fifo[offset + 3] as u32;
          let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

          let target_pma = pma_base + (i as u32);
          fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
      }

      scsi.dma_byte_count = scsi.dma_byte_count.saturating_sub(actual_bytes as u32);
      scsi.data_fifo.drain(0..actual_bytes);
  }
  ```
  In `MerlinFramebuffer::write_word_pma`:
  ```rust
  let offset = (pma - FB_BASE_ADDR) as usize;
  self.memory[offset] = (data >> 24) as u8;
  self.memory[offset + 1] = (data >> 16) as u8;
  self.memory[offset + 2] = (data >> 8) as u8;
  self.memory[offset + 3] = data as u8;
  ```
  Because `pma` is interpreted as a **byte offset** from `FB_BASE_ADDR` on the hardware bus, words are spaced 4 bytes apart (`FB_BASE_ADDR + 0`, `FB_BASE_ADDR + 4`, `FB_BASE_ADDR + 8`, ...).
  Because line 230 computes `let target_pma = pma_base + (i as u32);`, `target_pma` advances by only 1 byte per word!
  - Word 0 (`i = 0`) writes to byte offsets 0..4.
  - Word 1 (`i = 1`) writes to byte offsets 1..5, overwriting bytes 1, 2, 3 of Word 0.
  - Word 2 (`i = 2`) writes to byte offsets 2..6, overwriting bytes 2, 3, 4 of Word 1.
  - Word 319 (`i = 319`) writes to byte offsets 319..323.
- **Empirical reproduction**:
  Automated in `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs:test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking`:
  ```
  [!] EMPIRICAL BUG CONFIRMED: Framebuffer DMA stride defect in HardwareManager (crates/xl1200-emu/src/hw/mod.rs:230).
  target_pma advances by +1 byte instead of +4 bytes per word.
  Word 0 clobbered (got 0x11559912, expected 0x11223344),
  Word 1 at FB_BASE_ADDR+4 = 0x00000000,
  Scanline 7 dirty = false (expected true for 1280-byte sector),
  Byte 1279 = 0x00 (expected 0xab).
  ```
- **Blast radius**:
  - Word 0 in framebuffer memory is corrupted: instead of `0x11223344`, it reads `0x11559912` (composed of byte 0 of Word 0, Word 1, Word 2, and Word 3).
  - 957 bytes of the 1,280-byte sector are never transferred to the framebuffer (leaving memory filled with zeroes).
  - Only scanlines 0..2 are marked dirty; scanlines 3..7 are never marked dirty, causing the display refresh pipeline to omit rendering them.
- **Root Cause**:
  In RAM, addresses are word-indexed (`pma_base + i`), but `MerlinFramebuffer` addresses are byte-indexed on the 27-bit PMA bus.
- **Recommended Mitigation**:
  In `crates/xl1200-emu/src/hw/mod.rs` line 230, change:
  ```rust
  let target_pma = pma_base + (i as u32) * 4;
  ```

---

## Stress Test Results

Executed via `nix develop --command cargo test -p xl1200-emu --test m4_challenger2_stress_tests -- --nocapture`:

| # | Test Name | Scenario | Expected Behavior | Actual Behavior | Result |
|:---:|---|---|---|---|:---:|
| 1 | `test_c2_scsi_cdb_read10_lba_overflow_boundary` | Issue `READ(10)` with `start_lba = 0xFFFF_FFFF`, `count = 2` | `saturating_add` prevents panic, returns zeroes | No panic; `[*] READ(10) LBA overflow handled without panic` | **PASS (Remediated)** |
| 2 | `test_c2_scsi_dma_destination_in_boot_rom_space_audit` | Arm DMA targeting Boot ROM (`0o777400000`) | Suppress DMA write; `read_word` returns ROM | RAM table untouched; authentic ROM intact | **PASS (Remediated)** |
| 3 | `test_c2_scsi_dma_zone31_vma_destination_coherence` | Arm DMA with Zone 31 VMA (`0xF810_0000`) | Address normalized to PMA `0x0010_0000` | Normalized PMA read returns `0x3333_3333` | **PASS (Remediated)** |
| 4 | `test_c2_scsi_dma_destination_in_framebuffer_pma_audit` | Arm DMA targeting `FB_BASE_ADDR` | Route to `MerlinFramebuffer::write_word_pma` | Byte 0 = 0xFF; RAM untouched; `read_word` = 0xFFFFFFFF | **PASS (Remediated)** |
| 5 | `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` | Arm DMA to `FB_BASE_ADDR` with 1,280 bytes structured sector | Words spaced by 4 bytes; scanlines 0..7 marked dirty | Advances by +1 byte, clobbers Word 0, lines 3..7 clean | **PASS (Defect Logged)** |
| 6 | `test_c2_scsi_dma_unaligned_byte_count_truncation_and_fifo_residue` | Arm DMA for 1,283 bytes | Floor to 1,280 bytes (320 words), 3 bytes remain | Transferred 1,280 B, 3 bytes remain | **PASS** |
| 7 | `test_c2_scsi_dma_zero_byte_count_no_ram_mutation` | Arm DMA with 0 bytes requested | 0 bytes transferred, RAM untouched | 0 bytes transferred, RAM empty | **PASS** |
| 8 | `test_c2_scsi_oversized_dma_fifo_underrun_safety` | Request 100,000 bytes with 1,280 in FIFO | Transfer available 1,280 bytes without underflow | 1,280 bytes transferred, counter decremented | **PASS** |
| 9 | `test_c2_scsi_repeated_multiblock_dma_integrity` | 10 sequential sectors transferred to RAM | 3,200 words transferred with 100% data fidelity | 3,200 words verified verbatim in RAM | **PASS** |
| 10 | `test_c2_scsi_cdb_read6_count_zero_256_sectors_dma` | Sector count 0 loads 256 sectors (327,680 B) | Transfer 81,920 words via DMA | 327,680 B loaded, 81,920 words transferred | **PASS** |
| 11 | `test_c2_framebuffer_stride_geometry_and_row_boundaries` | 1280x1024, 160 B/line, 40 words/line | All 1,024 scanlines written and verified dirty | All 1,024 scanlines written, dirty, read back | **PASS** |
| 12 | `test_c2_framebuffer_exact_boundary_last_word_write` | Last word at `0x008A_7FFC`, invalid after | `0x008A_7FFC` succeeds; `0x008A_7FFD..` rejected | Exact boundary enforced | **PASS** |
| 13 | `test_c2_framebuffer_dirty_tracking_corners_and_clear` | Corners (0,0), (1279,0), (0,1023), (1279,1023) | Pages 0 and 159 dirty; cleared cleanly | Pages 0 and 159 dirty; cleared cleanly | **PASS** |
| 14 | `test_c2_framebuffer_unaligned_word_scanline_straddle_dirty_tracking` | Word at offset 158 straddling line 0 and line 1 | Both line 0 and line 1 marked dirty | Both lines 0 and 1 dirty | **PASS** |
| 15 | `test_c2_framebuffer_out_of_bounds_pixels_ignored` | Out-of-bounds pixel writes ignored | Ignored cleanly without panics | Cleanly ignored | **PASS** |
| 16 | `test_c2_framebuffer_pbm_dump_and_polarity_inversion` | Netpbm P4 export and polarity toggle | P4 header valid, 163,840 B data, polarity inverted | Netpbm P4 export valid, polarity verified | **PASS** |
| 17 | `test_c2_concurrent_high_throughput_uart_and_framebuffer_stress` | 10,000 interleaved UART chars & FB writes | No data loss, buffer corruption, or cross-talk | 10,000 chars verified in order, FB intact | **PASS** |
| 18 | `test_c2_uart_channel_b_high_throughput` | 5,000 bytes over UART Channel B | 5,000 bytes verified without corruption | 5,000 bytes verified | **PASS** |
| 19 | `test_c2_bus_arbitration_framebuffer_overlap_with_motherboard_registers` | Motherboard discrete registers take precedence | All 7 registers take precedence over FB | Verified: discrete registers shadow FB window | **PASS** |
| 20 | `test_c2_interrupt_ack_strobe_behavior_and_edge_cases` | Clear interrupt; 1,000 repeated strobes | Interrupted cleared; strobes cause no side effects | Interrupt cleared cleanly across 1,000 strobes | **PASS** |
| 21 | `test_c2_esdi_stub_burst_polling_stability_50000_reads` | 50,000 consecutive reads of ESDI CSR | 50,000 reads return `0x0000_0001` consistently | 50,000 reads returned `0x0000_0001` | **PASS** |
| 22 | `test_c2_esdi_stub_interleaved_writes_and_status_invariance` | 1,000 writes interleaved with reads | `csr` updated; `read_csr()` returns `0x0000_0001` | `read_csr()` returns `0x0000_0001` consistently | **PASS** |
| 23 | `test_c2_authentic_rom_stepping_50000_cycles_forward_progress_audit` | Step 50,000 cycles on authentic ROM | Completed without halts; 49,990 unique PCs | Completed without halts; genuine progress | **PASS** |
| 24 | `test_c2_authentic_rom_stepping_100000_cycles_deep_stability` | Step 100,000 cycles on authentic ROM | Deep execution stability | Completed 100,000 cycles without halts | **PASS** |
| 25 | `test_c2_authentic_rom_extended_stepping_200000_cycles` | Step 200,000 cycles on authentic ROM | Extended execution stability | Completed 200,000 cycles without halts | **PASS** |
| 26 | `test_c2_authentic_rom_repeated_reset_and_reboot_stability` | 5 consecutive reboots, 2,000 cycles each | Reset deterministic to `0o0777425542` | Deterministic reset verified across 5 reboots | **PASS** |

---

## Workspace Build & Test Verification

1. `nix develop --command cargo test --workspace`: **EXIT 0 (100% Pass)**
   - All crates (`xl1200-emu`, `ivory-core`, `ivory-disasm`, `ivory-disk`, `ivory-rom`, `ivory-tape`) compile cleanly and pass all unit, integration, and doc tests.
2. `nix develop --command cargo clippy --workspace`: **EXIT 0 (0 Errors)**.

---

## Unchallenged Areas

- **Genera World Image Paging (`.vlmf` / `.ilod`)**: Paging multi-megabyte Genera Lisp worlds through the PHT into dynamic memory is deferred to subsequent milestones.
- **Physical Merlin ESDI Disk Protocol**: The Merlin ESDI controller is intentionally stubbed at `0x0088C0E8` (as specified in `PROJECT.md §R2`), with SCSI (WD33C93A) acting as the active boot controller.
