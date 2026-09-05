# Handoff Report: Milestone 3 Reviewer 1 — Framebuffer & Console SLB Conformance

**Agent**: `reviewer_m3_1`  
**Roles**: Reviewer & Adversarial Critic  
**Working Directory**: `/home/pl/projects/ivory/.agents/reviewer_m3_1/`  
**Date**: 2026-09-05  
**Verdict**: **APPROVE**

---

## 1. Observation

1. **Hardware Implementation Artifacts Inspected**:
   - `crates/xl1200-emu/src/hw/framebuffer.rs`:
     - Lines 11–19: `FB_BASE_ADDR = 0x0088_0000`, `FB_END_ADDR = 0x008A_7FFF`, `FB_WIDTH = 1280`, `FB_HEIGHT = 1024`, `FB_STRIDE_WORDS = 40`, `FB_STRIDE_BYTES = 160`, `FB_TOTAL_WORDS = 40_960`, `FB_TOTAL_BYTES = 163_840`, `FB_PAGE_COUNT = 160`.
     - Lines 23–27: `DisplayPolarity` enum (`BlackOnWhite`, `WhiteOnBlack`).
     - Lines 31–69: `PageDirtyMask` with `bits: [u64; 3]` tracking 160 pages (1024 bytes / 256 Ivory words per page).
     - Lines 120–132: `set_pixel` bit extraction: `bit_mask = 1 << (7 - (x % 8))`, marking both `dirty_lines[y]` and `dirty_pages.mark_dirty(byte_offset / 1024)`.
     - Lines 183–207: `write_word_pma` writes 4 big-endian bytes `[(data >> 24), (data >> 16), (data >> 8), data]` and marks `line_start`, `line_end`, `page_start`, and `page_end`.
     - Lines 255–261: `dump_pbm()` emits `"P4\n1280 1024\n"` followed by the 163,840-byte bitmap.
   - `crates/xl1200-emu/src/hw/console_slb.rs`:
     - Line 11: `SLB_PORT_ADDR: u32 = 0x0088_0020`.
     - Lines 14–35: Canonical packet types: `TYPE_MOUSE_SWITCH = 0x0000`, `TYPE_MOUSE_MOVE = 0x1000`, `TYPE_ALL_KEYS_UP = 0x2000`, `TYPE_STATUS = 0x3000`, `TYPE_KEY_DOWN = 0x4000`, `TYPE_KEY_UP = 0x5000`, `TYPE_SERIAL_WINDOW = 0x6000`, `TYPE_SERIAL_IN = 0x7000`, plus legacy aliases `LEGACY_TYPE_MOUSE_MOVE = 0x2000`, `LEGACY_TYPE_MOUSE_SWITCH = 0x3000`.
     - Lines 38–138: 88 authentic Symbolics scan codes spanning `#o000` to `#o127` (`0..=87`) without duplicate codes or gaps.
     - Lines 150–163: `HawleyMouseTracker::REVERSAL_MAGIC = 0o73516240` (`0x00EE_9CA0`), `reverse_3bits` bit manipulation and `reverse_3bits_rot` rotation lookup.
     - Lines 178–194: `encode_move_packet` packs `x_code` in bits `<11:10>` and `y_code` in bits `<9:8>`.
     - Lines 246–254: `push_packet` capacity enforcement with `overrun = true` and `meter_bad_bytes += 1`.
   - `crates/xl1200-emu/src/hw/mod.rs`:
     - Lines 97–110: `is_hardware_address` gives discrete register addresses precedence before falling back to `MerlinFramebuffer::contains_pma`.
     - Lines 124–180: `read_word` reads discrete registers first (`SLB_PORT_ADDR` pops packet), then framebuffer.
     - Lines 184–250: `write_word` writes discrete registers first, then framebuffer.
   - `crates/xl1200-emu/src/bus.rs`:
     - Lines 78–85: `normalize_pma` converts Zone 31 addresses $\ge 0o3700000000$ to 27-bit PMA.

2. **Empirical Command Outputs Observed**:
   - `nix develop --command cargo build --workspace`: Exit code 0, clean build.
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`: Exit code 0, 22 passed, 0 failed.
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`: Exit code 0, 85 passed, 0 failed.
   - `nix develop --command cargo test -p xl1200-emu --test m3_challenger1_stress_tests`: Exit code 0, 13 passed, 0 failed.
   - `nix develop --command cargo clippy -p xl1200-emu`: Exit code 0, 0 errors/warnings in framebuffer and console SLB.
   - SBCL validation:
     ```text
     Octal #o73516240 = EE9CA0 in hex
     Input 0 -> 0 (000 -> 000)
     Input 1 -> 4 (001 -> 100)
     Input 2 -> 2 (010 -> 010)
     Input 3 -> 6 (011 -> 110)
     Input 4 -> 1 (100 -> 001)
     Input 5 -> 5 (101 -> 101)
     Input 6 -> 3 (110 -> 011)
     Input 7 -> 7 (111 -> 111)
     ```

---

## 2. Logic Chain

1. **Framebuffer Memory Bounds & Dimensions**:
   - Observation: `FB_BASE_ADDR = 0x0088_0000`, `FB_END_ADDR = 0x008A_7FFF`. $0x008A\_7FFF - 0x0088\_0000 + 1 = 163,840$ bytes.
   - Inference: With 160 bytes (40 32-bit words) per line and 1024 scanlines, total bytes $= 160 \times 1024 = 163,840$. Total words $= 40 \times 1024 = 40,960$. Ivory physical pages $= 40,960 / 256 = 160$.
   - Conclusion: The memory footprint, word count, and page count are mathematically exact and align with Ivory Rev 0–4 architecture.

2. **Pixel Bit Ordering & Netpbm P4 Compatibility**:
   - Observation: Bitmask in `set_pixel` is `1 << (7 - (x % 8))`.
   - Inference: For $x=0$, bit 7 is set; for $x=7$, bit 0 is set. In memory byte 0, MSB represents $x=0$.
   - Inference: Netpbm P4 format specifies MSB as the leftmost pixel and 1 as black ink.
   - Conclusion: In `dump_pbm()`, appending raw memory bytes directly to the P4 header produces a valid PBM image without per-pixel conversion overhead.

3. **Dual Dirty Tracking Completeness**:
   - Observation: Modifying pixel $(x, y)$ sets `dirty_lines[y] = true` and `dirty_pages.mark_dirty(byte_offset / 1024)`.
   - Observation: Unaligned word writes straddling lines or pages mark both `line_start`/`line_end` and `page_start`/`page_end`.
   - Inference: Both raster scanline renderers and host GPU texture page uploaders have precise invalidation bounds.
   - Conclusion: Dual dirty tracking is sound and handles boundary conditions safely.

4. **88-Key Scan Code Bijectivity**:
   - Observation: All 88 keys defined in `symbolics_scan_code` are asserted in `test_m3_slb_88_key_scan_code_matrix_bijectivity` and `test_c1_slb_88_scancode_bijectivity_and_shift_key_audit`.
   - Inference: The scan code set spans `0..=87` (`#o000` to `#o127`) contiguously with 0 duplicates and 0 missing values.
   - Conclusion: The keyboard matrix provides an exact bijection matching physical Symbolics hardware.

5. **Hawley Mouse Bit Reversal Parity**:
   - Observation: Both `reverse_3bits` and `reverse_3bits_rot` were tested for all 8 3-bit values and evaluated in SBCL against `#o73516240`.
   - Inference: `(reverse_3bits(x) == reverse_3bits_rot(x))` holds for all $x \in [0, 7]$, and `reverse(reverse(x)) == x`.
   - Conclusion: The mouse tracker faithfully mirrors the Genera hardware driver implementation.

6. **Integrity Audit**:
   - Observation: Source code was inspected for hardcoded test results, facade implementations, mock string emitters, and dummy returns.
   - Inference: Real data structures (`memory: [u8; 163840]`, `VecDeque<u16>`) are manipulated algorithmically; tests assert genuine state changes.
   - Conclusion: Zero integrity violations exist.

---

## 3. Caveats

- **Host Window Presentation**: `MerlinFramebuffer` renders into memory arrays (`render_rgba` and `dump_pbm`). Integration with host window event loops (e.g., SDL3/miniquad window surfaces) is decoupled and scheduled for Milestone 4.
- No other caveats.

---

## 4. Conclusion

Milestone 3 implementations of `MerlinFramebuffer` and `ConsoleSlbQueue` in `crates/xl1200-emu/src/hw/` are architecturally compliant, mathematically sound, robust against adversarial stress, and free of regressions.

**Final Verdict**: **APPROVE**

---

## 5. Verification Method

To independently reproduce this verification:

```bash
# 1. Compile workspace
nix develop --command cargo build --workspace

# 2. Run Milestone 3 Console Integration Tests
nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests

# 3. Run Standalone Tier 1 Coverage Tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests

# 4. Run Adversarial Stress Tests
nix develop --command cargo test -p xl1200-emu --test m3_challenger1_stress_tests

# 5. Check Lints
nix develop --command cargo clippy -p xl1200-emu
```

**Invalidation Conditions**:
- Any test failure in `m3_console_integration_tests`, `standalone_tier1_tests`, or `m3_challenger1_stress_tests`.
- Compilation errors or memory out-of-bounds panics during OOB coordinate access.
- Non-conformance of pixel bit ordering or mouse bit reversal against `#o73516240`.
