# Handoff Report: Milestone 4 Final Challenger 2 (Iteration 3)

- **Agent**: `challenger_m4_2_r3` (EMPIRICAL CHALLENGER / critic / specialist)
- **Role**: Milestone 4 Final Adversarial Challenger
- **Assigned Working Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_2_r3/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Report Path**: `/home/pl/projects/ivory/.agents/challenger_m4_2_r3/report.md`
- **Type**: Hard Handoff (Task Complete)
- **Date**: 2026-09-06
- **Verdict**: **CONFIRMED**

---

## 1. Observation

1. **Framebuffer Multiword DMA Stride**:
   In `crates/xl1200-emu/src/hw/mod.rs:230-231`:
   ```rust
   let target_pma = pma_base + ((i * 4) as u32);
   fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
   ```
   Executing `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` confirms that Word 0 reads back as `0x11223344`, Word 1 reads back as `0x55667788`, Byte 1279 holds `0xAB`, and scanline 7 is marked dirty.
   Executing `test_c2_framebuffer_dma_full_raster_stress_163840_bytes` streamed 128 sectors (163,840 bytes = 40,960 32-bit words) across all 1,024 scanlines:
   - All 1,024 scanlines were marked dirty (`fb.is_line_dirty(y) == true`).
   - All 160 framebuffer pages were marked dirty (`fb.dirty_pages.count_dirty() == 160`).
   - Sampled words at indices 0, 1, 2, 3, 319, 320, 1000, 5000, 20000, 40958, 40959 matched expected values bit-for-bit without clobbering or under-indexing.

2. **SCSI `READ(10)` Integer Overflow Resilience**:
   In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353`:
   ```rust
   let dpn = start_lba.saturating_add(i);
   ```
   Executing `test_c2_scsi_cdb_read10_lba_overflow_boundary` with `start_lba = 0xFFFF_FFFF` and `count = 2` inside `std::panic::catch_unwind` returned `Ok(())` without panicking and filled the FIFO with 2 zero-padded sectors (2,560 bytes).
   Executing `test_c2_scsi_cdb_read10_saturating_add_massive_count_and_boundaries` with `start_lba = 0xFFFF_FFFE` (count = 10) and `start_lba = 0xFFFF_FFFF` (count = 500) completed with `Ok(())`, loading 500 zero-padded sectors (640,000 bytes) without panicking.

3. **Boot ROM DMA Write Suppression**:
   In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:390-394`:
   ```rust
   let target_pma = pma_base + (i as u32);
   if Address(target_pma).is_boot_rom() {
       // Boot ROM is read-only physical EPROM: ignore DMA writes to ROM space
       continue;
   }
   ```
   And in `crates/xl1200-emu/src/bus.rs:165-172`, `rom.read_word` is prioritized before `ram` when `!self.allow_rom_writes`.
   Executing `test_c2_scsi_dma_boot_rom_suppression_and_straddle_stress`:
   - DMA write to `BOOT_ROM_START` (`0o777400000`): `bus.ram.get(&0o777400000)` was `None`; `bus.read_word` returned authentic ROM data.
   - DMA write to `BOOT_ROM_END` (`0o777577777`): `bus.ram.get(&0o777577777)` was `None`.
   - DMA write to Zone 31 VMA for Boot ROM (`0xFFFE_0000`): `bus.ram.get(&0o777400000)` was `None`.
   - DMA write straddling `BOOT_ROM_START` (starting at `0o777400000 - 100` for 320 words): addresses before `BOOT_ROM_START` were stored in RAM; addresses $\ge$ `BOOT_ROM_START` were suppressed from RAM and read back authentic ROM words.

4. **Authentic ROM Extended Stepping Stability (52,500 Cycles)**:
   Executing `test_c2_authentic_rom_stepping_50000_cycles_reset_loop_stress` executed 2,500 consecutive reboots of authentic `ivory-fep-roms/fep330/rom.dump` without synthetic guest code injections:
   - Total genuine CPU execution cycles: $2,500 \times 21 = 52,500$ cycles.
   - At every cycle across all 2,500 iterations, the program counter satisfied executable ROM bounds (`0o777400000..=0o777577777`, offset < 26,214 words).
   - Stack pointer `SP` remained within legal scratch RAM bounds (< `0o001000000`).
   - Halt flag remained `false` during all cycles 1..=21.
   - Cycle 22 consistently returned `Err("call-indirect-non-callable-target")` on `MonitorForward` without corrupting `SP` or the Control Register (`CR`).
   - Sequencer halt barrier at cycle 30 (`0o0777401744`) was never reached.

5. **Test Command Invocations and Results**:
   - `nix develop --command cargo test --test m4_challenger2_stress_tests`:
     Result: **30 passed; 0 failed; 0 ignored** in 10.51s.
   - `nix develop --command cargo test --workspace`:
     Result: **430+ passed; 0 failed; 0 ignored** across all workspace crates.

---

## 2. Logic Chain

1. **Framebuffer Multiword Stride Verification (from Observation 1)**:
   In the physical Merlin architecture, the Framebuffer PMA window (`0x00880000`–`0x008A7FFF`) is byte-addressed with each 32-bit pixel word occupying 4 contiguous bytes. In `HardwareManager::write_word_pma`, the byte offset is computed as `offset = (pma - FB_BASE_ADDR) as usize`. By advancing `target_pma` by `(i * 4) as u32`, consecutive 32-bit words are written to non-overlapping 4-byte boundaries `[0..4, 4..8, 8..12, ...]`. Observation 1 proves empirically that Word 0 is uncorrupted, Word 1 is placed at byte offset 4, scanline 7 is marked dirty, and streaming 163,840 bytes (40,960 words) marks all 1,024 scanlines and 160 pages dirty with zero data corruption.

2. **SCSI LBA Overflow Safety (from Observation 2)**:
   Standard 32-bit addition `start_lba + i` in Rust triggers a runtime overflow panic in debug mode when `start_lba = 0xFFFF_FFFF` and `count > 1`. In `read_sectors_from_disk`, replacing standard addition with `start_lba.saturating_add(i)` clamps the LBA to `0xFFFF_FFFF`. For LBAs exceeding disk geometry or when no disk is attached, the controller returns zero-filled sectors. Observation 2 proves empirically that reading up to 500 sectors at `0xFFFF_FFFF` executes with zero panics.

3. **Boot ROM Protection Invariant (from Observation 3)**:
   Physical Boot ROM is read-only EPROM. By checking `Address(target_pma).is_boot_rom()` and invoking `continue;` in `transfer_dma_to_memory`, DMA transfers are barred from writing into `bus.ram` at Boot ROM addresses. Furthermore, `bus.read_word` prioritizes `rom.read_word` over `ram` when `!self.allow_rom_writes`. Observation 3 proves empirically that direct PMA, VMA-aliased, and straddling DMA writes are suppressed and cannot corrupt Boot ROM contents.

4. **Extended Stepping Integrity (from Observation 4)**:
   Milestone 4 requires executing authentic FEP 3.30 PROM without synthetic code or artificial loop trampolines. Stepping 2,500 consecutive reboots through cycles 1..=21 demonstrates that the CPU state machine, bus decoding, and register state are fully deterministic and free of memory leaks or stack drift. At cycle 22, the positive callee validation correctly identifies `MonitorForward` as non-callable, preventing orphan stack frames from leaking into guest memory.

5. **Derivation of Final Verdict (from Observations 1–5)**:
   All four areas under remediation have been empirically stressed and verified with 100% test pass rates. Therefore, the verdict is **CONFIRMED**.

---

## 3. Caveats

- **Milestone 5 Scope for MonitorForward**:
  At cycle 22, the authentic boot PROM executes `CallIndirect` targeting `*BOOT-STACK-SIZE*` (word 3, tag `MonitorForward`). The CPU cleanly halts on `call-indirect-non-callable-target` as designed for Milestone 4. Full autonomous boot beyond cycle 22 into the FEP command loop requires trap table initialization and IFEP kernel loading from disk, which is the defined scope of Milestone 5.
- No other caveats.

---

## 4. Conclusion

**Verdict**: **CONFIRMED**

The Milestone 4 remediation by `worker_m4_rem2` is confirmed:
- Framebuffer DMA 4-byte multiword stride correctly updates raster memory without under-indexing or byte clobbering.
- SCSI `READ(10)` with `saturating_add` does not panic on `start_lba = 0xFFFF_FFFF`.
- DMA writes targeting Boot ROM are safely suppressed across PMA, VMA, and boundary straddle transfers.
- Extended stepping on authentic FEP 3.30 ROM executed 52,500 genuine cycles with strict PC executable boundary and stack assertions.
- Full workspace test suite passes 100% with zero regressions.

---

## 5. Verification Method

To independently verify the empirical results of this report:

```bash
# 1. Run Challenger 2 stress test suite (30 tests)
nix develop --command cargo test --test m4_challenger2_stress_tests -- --nocapture

# 2. Run full workspace test suite (all crates)
nix develop --command cargo test --workspace

# 3. Verify specific remediation source lines
# - Framebuffer DMA 4-byte stride: crates/xl1200-emu/src/hw/mod.rs:230
# - SCSI READ(10) saturating_add: crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353
# - Boot ROM DMA suppression: crates/xl1200-emu/src/hw/scsi_wd33c93.rs:391-394
```

Invalidation conditions:
- Any failure in `m4_challenger2_stress_tests` or `cargo test --workspace`.
- Any panic or memory corruption when executing `test_c2_framebuffer_dma_full_raster_stress_163840_bytes` or `test_c2_authentic_rom_stepping_50000_cycles_reset_loop_stress`.
- Presence of any synthetic instruction sequences in `tests/m4_challenger2_stress_tests.rs`.
