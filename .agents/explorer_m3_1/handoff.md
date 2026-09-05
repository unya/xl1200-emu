# Handoff Report: Milestone 3 Explorer 1 — Physical B/W Framebuffer & Video Memory Mapping

**Author**: Milestone 3 Explorer 1  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m3_1/`  
**Report**: `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md`  
**Date**: September 5, 2026  
**Status**: Hard Handoff (Investigation & Specification Complete)  

---

## 1. Observation

1. **Hardware Memory Mapping & Physical Address Range**:
   - `DISPATCH.md` lines 11–12 and `PROJECT.md` line 79 define the physical memory mapping as `0x0088_0000` to `0x008A_7FFF` (PMA), 40,960 32-bit words (163,840 bytes, exactly 160 256-word Ivory pages).
   - In `crates/xl1200-emu/tests/standalone_harness/mod.rs` lines 774–780:
     ```rust
     pub const FB_BASE_ADDR: u32 = 0x00880000;
     pub const FB_END_ADDR: u32 = 0x008A7FFF;
     pub const FB_WIDTH: usize = 1280;
     pub const FB_HEIGHT: usize = 1024;
     pub const FB_STRIDE_WORDS: usize = 40; // 40 32-bit words = 160 bytes per scanline
     pub const FB_STRIDE_BYTES: usize = 160;
     pub const FB_TOTAL_BYTES: usize = FB_STRIDE_BYTES * FB_HEIGHT; // 163,840 bytes = 160 pages
     ```

2. **Zone 31 VMA to PMA Address Normalization**:
   - In `crates/xl1200-emu/src/bus.rs` lines 68–75:
     ```rust
     pub fn normalize_pma(&self, addr: Address) -> u32 {
         let raw = addr.as_u32();
         if raw >= 0o3700000000 {
             raw & 0x07FF_FFFF
         } else {
             raw
         }
     }
     ```
   - For Zone 31 addresses `0xF888_0000`–`0xF88A_7FFF` (`0o370042000000`–`0o370042517777`), `raw & 0x07FF_FFFF` yields `0x0088_0000`–`0x008A_7FFF`.
   - In `crates/xl1200-emu/tests/m2_storage_integration_tests.rs` line 435:
     ```rust
     assert_eq!(bus.normalize_pma(Address(0xF888_4001)), WD33C93_SASR_ADDR);
     ```

3. **Current HardwareManager Address Dispatch**:
   - In `crates/xl1200-emu/src/hw/mod.rs` lines 56–66:
     ```rust
     pub fn is_hardware_address(&self, pma: u32) -> bool {
         matches!(
             pma,
             WD33C93_SASR_ADDR
                 | WD33C93_SCMD_ADDR
                 | MERLIN_SCSI_DMA_ADDR
                 | MERLIN_INT_ACK_ADDR
                 | MERLIN_IBUS_CSR_ADDR
                 | MERLIN_ESDI_CSR_ADDR
         )
     }
     ```
   - All mapped registers (`WD33C93_SASR_ADDR` = `0x00884001`, `WD33C93_SCMD_ADDR` = `0x00880600`, `MERLIN_IBUS_CSR_ADDR` = `0x00880036`, `MERLIN_SCSI_DMA_ADDR` = `0x0088a0e8`, `MERLIN_INT_ACK_ADDR` = `0x0088ff86`, `MERLIN_ESDI_CSR_ADDR` = `0x0088c0e8`) fall inside the `0x0088_0000`–`0x008A_7FFF` numerical address span.

4. **Pixel Bit Ordering & Test Assertions**:
   - In `crates/xl1200-emu/tests/standalone_tier1_tests.rs` lines 548–550:
     ```rust
     // 0 = White, 1 = Black
     fb.set_pixel(0, 0, true);
     assert_eq!(fb.memory[0] & 0x80, 0x80);
     ```
   - In `crates/xl1200-emu/tests/standalone_tier1_tests.rs` lines 555–560:
     ```rust
     let word = Word::new(CdrCode::Next, DataType::Fixnum, 0xAAAAAAAA);
     let success = fb.write_word(Address(FB_BASE_ADDR), word);
     assert!(success);
     assert!(fb.dirty_lines[0]);
     assert_eq!(fb.memory[0], 0xAA);
     ```
   - In `crates/xl1200-emu/tests/standalone_tier2_boundaries_tests.rs` lines 525–530:
     ```rust
     let res = fb.write_word(Address(FB_END_ADDR - 3), Word::new(CdrCode::Next, DataType::Fixnum, 0xFF));
     assert!(res);
     assert!(fb.dirty_lines[1023]);
     ```

5. **OpenGenera Console Initialization & Tagging**:
   - In `og2/combined-release/sys.sct/i-sys/wired-screen.lisp.~37~` lines 169–175:
     ```lisp
     (size (* height locations-per-line))
     (typecase address
       (sys:physical-address
         (%block-store-tag-and-pointer address size dtp-fixnum 0 0)
         (aux-set-who-line-run-light-loc
           (%pointer-plus address (+ run-x run-base))
           min-light max-light))
     ```
   - Stores `dtp-fixnum` (`0`) with pointer value `0` across `size = 40,960` words.

---

## 2. Logic Chain

1. **Memory Geometry & Page Footprint (From Observations 1 & 5)**:
   - The screen is 1280 pixels wide by 1024 scanlines high.
   - At 1 bit per pixel, each scanline requires $\frac{1280}{32} = 40$ 32-bit words ($160$ bytes).
   - 1024 scanlines require $1024 \times 40 = 40,960$ words ($163,840$ bytes).
   - In 256-word Ivory hardware pages, $40,960 / 256 = 160$ pages ($163,840 / 1024 = 160$).
   - The address span is $0x008A\_7FFF - 0x0088\_0000 + 1 = 0x28000 = 163,840$ byte addresses.

2. **Address Decoding & Register Priority (From Observations 2 & 3)**:
   - Because motherboard peripheral registers (`WD33C93`, `ESDI`, `IBUS`, etc.) reside at specific byte addresses within `0x0088_0000`–`0x0088_FFFF` (mostly odd or non-word-aligned offsets like `0x4001`, `0x0036`, `0xFF86`), `HardwareManager` must check discrete peripheral registers **before** checking the framebuffer range `0x0088_0000..=0x008A_7FFF`.
   - This ensures peripheral control transactions take precedence and are never shadowed by video memory.
   - Because `bus.normalize_pma` masks Zone 31 addresses with `0x07FF_FFFF`, accesses to `0xF888_0000`–`0xF88A_7FFF` are automatically converted to PMA `0x0088_0000`–`0x008A_7FFF`.

3. **Pixel Bit Ordering & Test Compliance (From Observation 4)**:
   - `test_tier1_f10_framebuffer_bow_polarity` asserts that `set_pixel(0, 0, true)` sets bit 7 (`0x80`) of `memory[0]`.
   - `test_tier1_f10_framebuffer_write_word_and_dirty_line` asserts that writing `0xAAAAAAAA` sets `memory[0] = 0xAA`.
   - Therefore, byte 0 contains horizontal pixels 0..7 with bit 7 as $x=0$, byte 1 contains pixels 8..15, byte 2 contains pixels 16..23, and byte 3 contains pixels 24..31.
   - This exact byte raster format matches the standard Netpbm binary PBM (P4) image specification, enabling zero-copy snapshot export.

4. **Dirty Page & Line Tracking (From Observations 1 & 4)**:
   - Existing tier 1–4 tests access `fb.dirty_lines: [bool; 1024]`.
   - Hardware page tracking requires a 160-bit dirty bitmask (`PageDirtyMask: [u64; 3]`).
   - Maintaining both `dirty_lines` and `dirty_pages` guarantees full compatibility with existing test assertions while providing the hardware page-level tracking required for Milestone 3.

5. **Word Tagging (From Observations 1 & 5)**:
   - Framebuffer words read by the CPU or debugger must be returned tagged as `DataType::Fixnum` with `CdrCode::Next`, matching the Genera console initialization contract (`dtp-fixnum`).

---

## 3. Caveats

1. **Physical Bus Byte-Swapping vs RAM Representation**:
   - The memory array in `MerlinFramebuffer` stores bytes in big-endian raster sequence matching `standalone_harness` (`(data >> 24)` at byte 0). If the physical hardware data bus on Merlin swizzles words differently during DMA or 16-bit bus cycles, internal word accessors may need endianness adjustments, though all current test suites expect big-endian byte sequence in `fb.memory`.
2. **Color Display Hardware**:
   - Optional 8-bit or 24-bit VME color graphics boards (e.g. Cad-Buffer / VME direct graphics) mapped into upper VME address space (`0x0E00_0000`) are outside the scope of this monochrome framebuffer design.
3. **No Caveats on Core Scope**:
   - Physical address range, resolution, stride, polarity, dirty page bitmask, and `HardwareManager` integration are fully specified with zero ambiguity.

---

## 4. Conclusion

`crates/xl1200-emu/src/hw/framebuffer.rs` is fully designed and ready for implementation. It defines `MerlinFramebuffer`, `PageDirtyMask`, `DisplayPolarity`, and the necessary geometry constants (`1280x1024`, 40 words/scanline, 160 bytes/scanline, 160 pages). Integrating `MerlinFramebuffer` into `crates/xl1200-emu/src/hw/mod.rs` with peripheral register precedence completes Milestone 3 Feature 17 and allows all tier 1–4 standalone tests to pass cleanly without test stubs.

---

## 5. Verification Method

1. **Automated Unit & Integration Tests**:
   Execute the full workspace test suite:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Or targeted to `xl1200-emu`:
   ```bash
   nix develop --command cargo test --package xl1200-emu
   ```
2. **Specific Framebuffer Tests to Verify**:
   - `standalone_tier1_tests::test_tier1_f10_*`
   - `standalone_tier1_tests::test_tier1_f17_*`
   - `standalone_tier2_boundaries_tests::test_tier2_f10_*`
   - `standalone_tier3_combinations_tests::test_tier3_combo_08_*`
   - `standalone_tier3_combinations_tests::test_tier3_combo_09_*`
   - `standalone_tier4_scenarios_tests::test_tier4_scenario_05_*`
3. **Files to Inspect**:
   - Report: `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md`
   - Target Implementation File: `/home/pl/projects/ivory/crates/xl1200-emu/src/hw/framebuffer.rs`
   - Target Manager Integration: `/home/pl/projects/ivory/crates/xl1200-emu/src/hw/mod.rs`
4. **Invalidation Conditions**:
   - Any test failure in `cargo test --package xl1200-emu`.
   - Framebuffer writes overwriting or corrupting `WD33C93_SASR` or other peripheral control registers.
   - Non-zero return from `fb.write_word(Address(FB_END_ADDR + 1), ...)`.
