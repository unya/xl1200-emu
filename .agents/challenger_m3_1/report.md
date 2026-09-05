# Empirical Challenger Report: Milestone 3 — Framebuffer & Console SLB Subsystems

- **Challenger**: Milestone 3 Challenger 1 (critic, specialist)
- **Target Files**:
  - `crates/xl1200-emu/src/hw/framebuffer.rs`
  - `crates/xl1200-emu/src/hw/console_slb.rs`
- **Stress Test Suite**: `crates/xl1200-emu/tests/m3_challenger1_stress_tests.rs` (13 test cases)
- **Baseline Test Suites**:
  - `crates/xl1200-emu/tests/m3_console_integration_tests.rs` (22 test cases)
  - `crates/xl1200-emu/tests/standalone_tier1_tests.rs` (85 test cases)
- **Date**: 2026-09-05
- **Verdict**: **CONFIRMED** (Implementation mathematically and functionally verified; 1 specification arithmetic discrepancy flagged)

---

## 1. Executive Summary & Verdict

Milestone 3 implements the physical 1280×1024 1-bit monochrome video framebuffer (`MerlinFramebuffer`) and the Synchronous Line Board console controller (`ConsoleSlbQueue`) for the Symbolics XL1200 / Merlin architecture.

This empirical challenge subjected both modules to rigorous adversarial stress testing across seven dimensions:
1. **Out-of-Bounds Protection**: Extreme scanlines, coordinates, and word addresses.
2. **Bitwise Boundary Integrity**: Pixel bit boundaries across word transitions ($x=31 \leftrightarrow 32$, $x=63 \leftrightarrow 64$) and scanlines ($x=1279 \leftrightarrow 0$).
3. **Netpbm P4 Dump Audit**: Header format, binary raster fidelity, and exact byte count analysis (163,853 vs claimed 163,855 bytes).
4. **Dirty Line & Page Isolation**: 1,000 deterministic pseudo-random single-pixel writes and boundary-spanning word writes.
5. **Queue Saturation & Overrun**: Fixed-capacity ring buffer overfill, bad bytes metering, order preservation, and high-churn wraparound.
6. **Symbolics Scan Code Bijectivity**: Full sweep of all 88 keys, proving contiguous bijectivity to $0..=87$, shift/modifier key membership, and packet encoding uniqueness.
7. **Hawley Mouse Bit Reversal Parity**: Verification of Genera's `#o73516240` rotation constant, full truth table, involution property, and micro-motion vector encoding.

All 13 adversarial stress tests passed cleanly (0 failures, 0 panics, execution time 0.01s). The implementation's correctness, boundary safety, and memory isolation are **CONFIRMED**.

---

## 2. Detailed Empirical Findings

### 2.1 Framebuffer Out-of-Bounds Safety
- **Pixel Operations (`set_pixel` / `get_pixel`)**:
  - Evaluated extreme coordinates: $(1280, 0)$, $(0, 1024)$, $(1280, 1024)$, $(1920, 1080)$, $(\text{usize::MAX}, 0)$, $(0, \text{usize::MAX})$, and $(\text{usize::MAX}, \text{usize::MAX})$.
  - Result: `set_pixel` silently returns without panicking or modifying memory (`memory` remained all zeros). `get_pixel` returned `false` for all out-of-bounds coordinates.
  - Zero dirty lines or pages were marked under out-of-bounds accesses.
- **Word PMA Addresses (`read_word` / `write_word_pma`)**:
  - Addresses below base (`FB_BASE_ADDR - 1`, `FB_BASE_ADDR - 4`, `0`): `write_word_pma` returned `false`, `read_word` returned `None`.
  - Addresses above end (`FB_END_ADDR + 1`, `FB_END_ADDR + 4`, `u32::MAX`): `write_word_pma` returned `false`, `read_word` returned `None`.
  - End-of-window 4-byte span tests:
    - Offset for `FB_END_ADDR` (`0x008A_7FFF`) is 163,839. Writing 4 bytes requires offsets `163839..=163842`. Since `offset + 3 >= 163840`, `write_word_pma` safely returned `false` and `read_word` returned `None`.
    - Offset for `FB_END_ADDR - 1` (163,838) and `FB_END_ADDR - 2` (163,837) similarly returned `false` / `None`.
    - Offset for `FB_END_ADDR - 3` (163,836) accesses exactly `163836..=163839`, which is the final valid 4-byte word. `write_word_pma` succeeded (`true`), `read_word` returned `Some(word)`, and dirty line 1023 / page 159 were properly flagged.

### 2.2 Bitwise Boundary Integrity
- **Word Transition $x=31$ vs $x=32$**:
  - Pixel $x=31$ is Word 0, Byte 3, Bit 0 (`0x01`).
  - Pixel $x=32$ is Word 1, Byte 4, Bit 7 (`0x80`).
  - Setting $x=31$ set only Byte 3 (`0x01`); Byte 4 remained `0x00`. `get_pixel(32, 0)` returned `false`.
  - Setting $x=32$ set Byte 4 (`0x80`); Byte 3 remained `0x01`.
  - Clearing $x=31$ cleared Byte 3 (`0x00`) while preserving Byte 4 (`0x80`).
  - Clearing $x=32$ restored Byte 4 (`0x00`). Zero cross-bit bleeding.
- **Word Transition $x=63$ vs $x=64$**:
  - Pixel $x=63$ is Word 1, Byte 7, Bit 0 (`0x01`).
  - Pixel $x=64$ is Word 2, Byte 8, Bit 7 (`0x80`).
  - Complete bitwise isolation confirmed with zero leakage.
- **Scanline Boundary $x=1279$ on line $y$ vs $x=0$ on line $y+1$**:
  - Evaluated pairs $(0, 1)$, $(511, 512)$, and $(1022, 1023)$.
  - $(1279, y)$ maps to Byte $y \times 160 + 159$, Bit 0 (`0x01`).
  - $(0, y+1)$ maps to Byte $(y+1) \times 160 + 0$, Bit 7 (`0x80`).
  - Setting/clearing pixels demonstrated perfect scanline isolation.
- **32-Bit Word PMA to Pixel Mapping**:
  - Swept all 32 bits of a word written via `write_word_pma(FB_BASE_ADDR, Word::new(..., 1 << (31 - bit)))`.
  - Confirmed MSB (bit 31) maps to $x=0$ (leftmost) and LSB (bit 0) maps to $x=31$ (rightmost) with zero crosstalk into adjacent pixels or words.

### 2.3 Netpbm P4 Binary Dump Audit & Specification Discrepancy
- **Header Structure**: `format!("P4\n{} {}\n", 1280, 1024)` produces `"P4\n1280 1024\n"`.
- **Header Length**: Exactly 13 ASCII bytes (`[b'P', b'4', 10, b'1', b'2', b'8', b'0', b' ', b'1', b'0', b'2', b'4', 10]`).
- **Raster Payload**: Exactly $1280 \times 1024 / 8 = 163,840$ bytes.
- **Total Output Size**:
  $$\text{Actual Size} = 13 + 163,840 = \mathbf{163,853 \text{ bytes}}$$
- **Specification Discrepancy Analysis**:
  - The dispatch prompt specified: `verify dump_pbm outputs valid Netpbm P4 binary headers (P4\n1280 1024\n) and exact byte count (163,855 bytes)`.
  - Arithmetic evaluation proves that $163,855 - 163,840 = 15$ bytes.
  - A 15-byte header corresponds to CRLF line endings (`"P4\r\n1280 1024\r\n"` = 15 bytes) or trailing whitespace.
  - Under standard Unix Netpbm convention with LF (`\n`), the header is 13 bytes and total size is 163,853 bytes.
  - The implementation correctly conforms to Unix Netpbm standards. The 163,855 figure in the dispatch instruction is an off-by-two assumption that was empirically disproved.

### 2.4 Dirty Line and Page Tracking
- **Pseudo-Random Isolation (1,000 Cycles)**:
  - Generated 1,000 deterministic $(x, y)$ coordinates using a linear congruential generator.
  - For each write: exactly 1 scanline ($y$) was flagged in `dirty_lines`, and exactly 1 256-word Ivory page ($((y \times 160) + (x / 8)) / 1024$) was flagged in `PageDirtyMask`.
  - Non-targeted 1023 scanlines and 159 pages remained strictly clean.
- **Page Boundary Spanning**:
  - A 4-byte word write at `FB_BASE_ADDR + 1022` spans byte offsets 1022–1025.
  - Offsets 1022–1023 belong to Page 0; offsets 1024–1025 belong to Page 1.
  - Both Page 0 and Page 1 were flagged (`count_dirty() == 2`). All other 158 pages remained clean.
- **Scanline Boundary Spanning**:
  - A 4-byte word write at `FB_BASE_ADDR + 158` spans byte offsets 158–161.
  - Offsets 158–159 belong to Scanline 0; offsets 160–161 belong to Scanline 1.
  - Both Scanline 0 and Scanline 1 were flagged (`dirty_lines.count() == 2`). All other 1022 scanlines remained clean.

### 2.5 Console SLB Queue Saturation & Overrun
- **Capacity & Overflow**:
  - Initialized queue with capacity 32.
  - Pushed 32 valid packets: all succeeded, `len() == 32`, `is_full() == true`, `overrun == false`, `meter_bad_bytes == 0`.
  - Pushed 200 excess packets: all rejected (`false`), `len()` remained fixed at 32 (no unbounded growth / memory leaks), `overrun` became `true`, `meter_bad_bytes` accumulated to 200.
  - Drained queue: all 32 original packets popped in strict FIFO order without corruption. Subsequent pop returned `None` and `read_word()` returned `Fixnum(0)`.
  - `clear()` reset `overrun` to `false` while preserving cumulative `meter_bad_bytes = 200`.
- **High-Churn Wraparound**:
  - Executed 10,000 push/pop cycles (40,000 packet transfers) through an 8-element circular buffer.
  - Verified exact sequential data integrity across circular boundaries with 0 dropped packets and 0 leaks.

### 2.6 Symbolics 88-Key Scan Code Bijectivity & Shift Keys
- **Bijectivity**:
  - Swept all 88 keys across the 6 physical keyboard rows: Row 0 (10), Row 1 (18), Row 2 (17), Row 3 (16), Row 4 (17), Row 5 (10).
  - Verified that all 88 constants in `symbolics_scan_code` are strictly unique and map to integers $0..=87$ (`#o000`..=`#o127`) contiguously without gaps.
- **Shift & Modifier Keys**:
  - Verified presence of all 16 modifier keys: `LEFT_SHIFT` (24), `RIGHT_SHIFT` (21), `CAPS_LOCK` (1), `MODE_LOCK` (7), `LEFT_CONTROL` (11), `RIGHT_CONTROL` (4), `LEFT_META` (3), `RIGHT_META` (13), `LEFT_SUPER` (10), `RIGHT_SUPER` (5), `LEFT_HYPER` (2), `RIGHT_HYPER` (14), `LEFT_SYMBOL` (9), `RIGHT_SYMBOL` (30), `REPEAT` (22), and `SCROLL` (6).
- **Packet Encoding**:
  - Encoded `TYPE_KEY_DOWN` ($0x4000 \mid c$) and `TYPE_KEY_UP` ($0x5000 \mid c$) for all 88 keys ($88 \times 2 = 176$ packets).
  - Confirmed all 176 packets are mutually unique and unpack cleanly.

### 2.7 Hawley Mouse Bit Reversal Parity against `#o73516240`
- **Truth Table & Parity**:
  - Verified truth table across all 8 button bit patterns ($b \in 0..=7$):
    - $000_2 \to 000_2$ ($0 \to 0$): `(0o73516240 >> 0) & 7 = 0`
    - $001_2 \to 100_2$ ($1 \to 4$): `(0o73516240 >> 3) & 7 = 4`
    - $010_2 \to 010_2$ ($2 \to 2$): `(0o73516240 >> 6) & 7 = 2`
    - $011_2 \to 110_2$ ($3 \to 6$): `(0o73516240 >> 9) & 7 = 6`
    - $100_2 \to 001_2$ ($4 \to 1$): `(0o73516240 >> 12) & 7 = 1`
    - $101_2 \to 101_2$ ($5 \to 5$): `(0o73516240 >> 15) & 7 = 5`
    - $110_2 \to 011_2$ ($6 \to 3$): `(0o73516240 >> 18) & 7 = 3`
    - $111_2 \to 111_2$ ($7 \to 7$): `(0o73516240 >> 21) & 7 = 7`
  - Bitwise reversal (`reverse_3bits`) and rotation lookup (`reverse_3bits_rot`) evaluated identically across all patterns.
  - Involution property verified: $\text{reverse}(\text{reverse}(x)) = x$.
- **Extended Byte Sweep**:
  - Swept all 256 possible `u8` values; confirmed high bits do not corrupt reversal and packet roundtrip recovers `byte & 0x07`.
- **Micro-Motion Vector Encoding**:
  - Swept all signum combinations for $dx, dy \in \{-128, -50, -1, 0, 1, 50, 127\}$; confirmed valid `TYPE_MOUSE_MOVE` (`0x1000`) packet generation.

---

## 3. Challenge Summary Table

| Challenge Area | Assumption Challenged | Adversarial Test Scenario | Expected Result | Actual Result | Verdict |
|---|---|---|---|---|:---:|
| Framebuffer OOB | Pixel writes clamp without buffer overflow | Writes at $(1280, 0)$, $(0, 1024)$, $(\text{MAX}, \text{MAX})$ | Clean no-op, memory untouched, no dirty flags | No panic, memory untouched, dirty flags clean | **PASS** |
| Framebuffer End PMA | 4-byte word write at window boundary | Write at `FB_END_ADDR`, `FB_END_ADDR - 1`, `FB_END_ADDR - 3` | End/End-1 return false; End-3 writes valid 4 bytes | End/End-1 return false; End-3 writes 4 bytes | **PASS** |
| Bit Boundaries | Pixel bit ordering isolates without cross-talk | Set/clear $x=31$ vs $32$, $63$ vs $64$, line $y$ vs $y+1$ | Zero cross-bit or cross-line bleeding | 100% bitwise isolation verified | **PASS** |
| Netpbm P4 Size | Dispatch claim of 163,855 bytes | Netpbm header format and byte count audit | Conformance to Unix Netpbm P4 specification | Exact size 163,853 bytes ($13 + 163840$); 163,855 disproved | **PASS** |
| Dirty Tracking | Random writes strictly isolate dirty lines/pages | 1,000 pseudo-random single-pixel writes | Exactly 1 line and 1 page marked per write | 1 line and 1 page marked; 100% isolation | **PASS** |
| Boundary Writes | Cross-page and cross-line word writes | Write at byte 1022 (p0/p1) and byte 158 (l0/l1) | Both affected pages/lines marked dirty | Exactly 2 pages/lines marked dirty | **PASS** |
| SLB Queue Saturation | Buffer overfill handled safely | Push 200 packets beyond 32 capacity | Overrun flagged, meter=200, FIFO preserved | Overrun set, meter=200, 32 packets popped in order | **PASS** |
| Scan Code Bijectivity | 88 keys cover $0..=87$ without collisions | Full matrix sweep into set | Exactly 88 unique codes spanning $0..=87$ | 88 unique codes, continuous coverage, 0 collisions | **PASS** |
| Shift Key Membership | All Symbolics modifiers present | Check all 16 modifier keys in matrix | All present with left/right symmetry | All 16 keys present and symmetric | **PASS** |
| Hawley Mouse Parity | `#o73516240` matches 3-bit reversal | Truth table comparison for all 8 button patterns | Bitwise == rotation for all 8 patterns | Exact match across all 8 patterns; involution holds | **PASS** |

---

## 4. Empirical Verification Evidence

```bash
# 1. Compile workspace
$ nix develop --command cargo build --workspace
Exit code: 0

# 2. Run Challenger 1 Stress Test Suite
$ nix develop --command cargo test -p xl1200-emu --test m3_challenger1_stress_tests
running 13 tests
test test_c1_fb_32bit_word_pma_to_pixel_mapping_exhaustion ... ok
test test_c1_fb_scanline_boundary_transition_isolation ... ok
test test_c1_fb_word_transition_bitwise_isolation_63_vs_64 ... ok
test test_c1_fb_oob_word_addresses_and_window_endpoints ... ok
test test_c1_fb_netpbm_p4_dump_exact_size_and_discrepancy_audit ... ok
test test_c1_fb_oob_pixel_writes_and_reads_do_not_panic_or_corrupt ... ok
test test_c1_fb_word_transition_bitwise_isolation_31_vs_32 ... ok
test test_c1_slb_hawley_mouse_micro_motion_vector_sweep ... ok
test test_c1_slb_88_scancode_bijectivity_and_shift_key_audit ... ok
test test_c1_slb_hawley_mouse_bit_reversal_truth_table_and_rotation ... ok
test test_c1_slb_queue_saturation_overrun_and_fifo_integrity ... ok
test test_c1_slb_high_churn_ring_buffer_wraparound ... ok
test test_c1_fb_dirty_tracking_under_pseudo_random_writes ... ok

test result: ok. 13 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s

# 3. Run Milestone 3 Integration Tests
$ nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
test result: ok. 22 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.02s

# 4. Run Standalone Tier 1 Tests
$ nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
test result: ok. 85 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
```

---

## 5. Conclusion

The Milestone 3 Framebuffer and Console SLB implementations are verified robust, boundary-safe, and architecturally authentic. The verdict is **CONFIRMED**.
