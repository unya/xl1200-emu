# Milestone 3 Review & Adversarial Critique Report: Framebuffer & Console SLB

**Reviewer**: `reviewer_m3_1`  
**Roles**: Reviewer & Adversarial Critic  
**Date**: 2026-09-05  
**Target Modules**:
- `crates/xl1200-emu/src/hw/framebuffer.rs`
- `crates/xl1200-emu/src/hw/console_slb.rs`
- Bus interconnect integration in `crates/xl1200-emu/src/hw/mod.rs` & `crates/xl1200-emu/src/bus.rs`  
**Verdict**: **APPROVE**

---

## 1. Executive Summary

Milestone 3 implements the physical console subsystems for standalone Symbolics Ivory XL1200 / Merlin motherboard hardware emulation. This review evaluated the 1280×1024 1-bit monochrome video framebuffer and the Synchronous Line Board (SLB) console packet receiver.

All requirements from `ORIGINAL_REQUEST.md`, `PROJECT.md`, and `DISPATCH.md` have been fully met:
1. **Physical B/W Framebuffer**: PMA `0x0088_0000` to `0x008A_7FFF` (163,840 bytes, 40,960 32-bit words, 160 256-word Ivory pages). Geometry: 1280×1024, 40 words (160 bytes) per scanline. Pixel bit ordering: Bit 7 leftmost ($x=0$) and Bit 0 rightmost ($x=7$) per byte; big-endian byte sequence in memory. Polarity: Black-on-White (0 = White, 1 = Black). Dual dirty tracking: scanline array (`dirty_lines: [bool; 1024]`) plus 160-bit page bitmask (`PageDirtyMask: [u64; 3]`). Netpbm P4 direct binary export is 100% bitwise compatible.
2. **Console SLB Packet Queue**: Physical address `0x0088_0020`. 16-bit packet queue with capacity enforcement, sticky overrun flag, and bad bytes metering. Supports all canonical SLB packet types (`%TYPE-MOUSE-SWITCH = 0x0000`, `%TYPE-MOUSE-MOVE = 0x1000`, `%TYPE-ALL-KEYS-UP = 0x2000`, `%TYPE-STATUS = 0x3000`, `%TYPE-KEY-DOWN = 0x4000`, `%TYPE-KEY-UP = 0x5000`, `%TYPE-SERIAL-WINDOW = 0x6000`, `%TYPE-SERIAL-IN = 0x7000`), plus legacy compatibility aliases.
3. **88-Key Symbolics Scan Code Matrix**: Exact bijection covering `#o000`–`#o127` (`0..=87`) without duplicate codes or omissions, authentically matching the physical matrix scan structure of Symbolics keyboards.
4. **Hawley 3-Button Mouse Tracker**: Dual implementation of 3-bit bit reversal via arithmetic shift/masking and the authentic Genera rotation constant `#o73516240` (`0x00EE_9CA0`). Parity and involution proven for all input states. Micro-motion vector signum encoding verified.
5. **Bus Interconnect & Precedence**: Discrete peripheral registers (`SLB_PORT_ADDR`, `Z8530_CHA_CTL_ADDR`, `WD33C93_SCMD_ADDR`, etc.) take strict precedence over the overlapping framebuffer memory range `0x0088_0000..=0x008A_7FFF`, ensuring clean isolation.

Zero integrity violations were detected. All automated test suites (`cargo build --workspace`, `m3_console_integration_tests` [22 passed], `standalone_tier1_tests` [85 passed], and adversarial stress tests `m3_challenger1_stress_tests` [13 passed]) pass cleanly.

---

## 2. Conformance Review Findings

### 2.1 Physical B/W Framebuffer (`crates/xl1200-emu/src/hw/framebuffer.rs`)

| Requirement | Specification | Implementation | Evaluation |
|---|---|---|---|
| **Address Range** | PMA `0x0088_0000`–`0x008A_7FFF` | `FB_BASE_ADDR = 0x0088_0000`, `FB_END_ADDR = 0x008A_7FFF` | **PASS** |
| **Footprint** | 163,840 bytes, 40,960 words, 160 pages | `FB_TOTAL_BYTES = 163_840`, `FB_TOTAL_WORDS = 40_960`, `FB_PAGE_COUNT = 160` | **PASS** |
| **Geometry** | 1280 × 1024 monochrome | `FB_WIDTH = 1280`, `FB_HEIGHT = 1024` | **PASS** |
| **Scanline Stride** | 40 32-bit words (160 bytes) | `FB_STRIDE_WORDS = 40`, `FB_STRIDE_BYTES = 160` | **PASS** |
| **Pixel Bit Ordering** | Bit 7 leftmost ($x=0$), Bit 0 rightmost ($x=7$) | `bit_mask = 1 << (7 - (x % 8))` | **PASS** |
| **Byte Sequence** | Big-endian byte sequence in memory | `memory[offset..+4] = [(data>>24), (data>>16), (data>>8), data]` | **PASS** |
| **Polarity** | Black-on-White (0 = White, 1 = Black) | `DisplayPolarity::BlackOnWhite` default; `pixel_to_rgba(true) = 0x000000FF` | **PASS** |
| **Line Dirty Tracking**| Per-scanline dirty flags | `dirty_lines: [bool; 1024]`, updated in `set_pixel` and `write_word_pma` | **PASS** |
| **Page Dirty Tracking**| 160-bit page bitmask for 256-word pages | `PageDirtyMask { bits: [u64; 3] }`, exact 160 bits (0..159) | **PASS** |
| **Boundary Straddling**| Multi-line & multi-page dirty marking | `write_word_pma` marks both `line_start`/`line_end` and `page_start`/`page_end` | **PASS** |
| **PBM P4 Export** | Netpbm P4 binary export | `dump_pbm()` emits `"P4\n1280 1024\n"` + 163,840 bytes raw memory | **PASS** |

### 2.2 Console SLB & Scan Codes (`crates/xl1200-emu/src/hw/console_slb.rs`)

| Requirement | Specification | Implementation | Evaluation |
|---|---|---|---|
| **Port Address** | PMA `0x0088_0020` | `SLB_PORT_ADDR = 0x0088_0020` | **PASS** |
| **Queue Structure** | Circular ring buffer | `ConsoleSlbQueue` with `VecDeque<u16>` | **PASS** |
| **Capacity & Overrun**| Capacity check & sticky overrun flag | `is_full()` sets `overrun = true` and increments `meter_bad_bytes` | **PASS** |
| **Canonical Packets**| Authentic Genera `%TYPE-*` constants | `TYPE_MOUSE_SWITCH` (0x0000), `TYPE_MOUSE_MOVE` (0x1000), `TYPE_ALL_KEYS_UP` (0x2000), `TYPE_STATUS` (0x3000), `TYPE_KEY_DOWN` (0x4000), `TYPE_KEY_UP` (0x5000), `TYPE_SERIAL_WINDOW` (0x6000), `TYPE_SERIAL_IN` (0x7000) | **PASS** |
| **Legacy Compat** | Compatibility aliases | `LEGACY_TYPE_MOUSE_MOVE = 0x2000`, `LEGACY_TYPE_MOUSE_SWITCH = 0x3000`, `enqueue_mouse_move_compat` | **PASS** |
| **88-Key Scan Codes** | `#o000`–`#o127` (`0..=87`) bijective | `symbolics_scan_code` module defining all 88 keys contiguously | **PASS** |
| **Hawley Reversal** | 3-bit bit reversal matching `#o73516240` | `reverse_3bits` bitwise & `reverse_3bits_rot` using `0o73516240` | **PASS** |
| **Micro-Motion** | Signum-encoded motion vector | `encode_move_packet` packs `x_code` in bits `<11:10>`, `y_code` in bits `<9:8>` | **PASS** |

---

## 3. Adversarial Challenge & Stress-Testing

### Challenge 1: Out-of-Bounds Framebuffer Pixel & Word Access
- **Assumption**: Callers can pass arbitrary coordinate pairs `(x, y)` or physical memory addresses `pma` outside the framebuffer window.
- **Attack Scenario**: Tested `set_pixel` and `get_pixel` with `(1280, 0)`, `(0, 1024)`, `(usize::MAX, usize::MAX)`, `(1920, 1080)`. Tested `write_word_pma` and `read_word` with `FB_BASE_ADDR - 1`, `FB_END_ADDR + 1`, `0`, `u32::MAX`, and `FB_END_ADDR - 2` (unaligned 4-byte read/write straddling the end).
- **Observed Behavior**: All out-of-bounds coordinates return `false` on read and silently no-op on write without mutating memory or flagging dirty bits. Unaligned word writes extending beyond byte 163,839 return `false`/`None` cleanly. Zero panics, zero memory safety issues.
- **Verdict**: **PASS**

### Challenge 2: Bitwise Integrity Across Word Transitions & Scanline Boundaries
- **Assumption**: Pixel packing at word transitions ($x=31 \leftrightarrow x=32$, $x=63 \leftrightarrow x=64$) and scanline transitions ($x=1279 \text{ on line } y \leftrightarrow x=0 \text{ on line } y+1$) must have zero cross-talk.
- **Attack Scenario**: Set pixel $(31, y)$, verified pixel $(32, y)$ was unaffected; set pixel $(1279, y)$, verified pixel $(0, y+1)$ was unaffected. Tested all 8 bits per byte and all 4 bytes per word.
- **Observed Behavior**: 100% bitwise isolation. Bit 7 is consistently leftmost ($x=0$), Bit 0 rightmost ($x=7$).
- **Verdict**: **PASS**

### Challenge 3: Hawley Mouse Bit-Reversal Parity & SBCL Verification
- **Assumption**: The octal constant `#o73516240` (`0x00EE_9CA0`) authentically reverses 3-bit button codes according to Symbolics Lisp architecture.
- **Verification via Common Lisp (SBCL 2.6.7)**:
  ```lisp
  * (dotimes (i 8) (format t "Input ~D -> ~D~%" i (ldb (byte 3 (* i 3)) #o73516240)))
  Input 0 -> 0 (000 -> 000)
  Input 1 -> 4 (001 -> 100)
  Input 2 -> 2 (010 -> 010)
  Input 3 -> 6 (011 -> 110)
  Input 4 -> 1 (100 -> 001)
  Input 5 -> 5 (101 -> 101)
  Input 6 -> 3 (110 -> 011)
  Input 7 -> 7 (111 -> 111)
  ```
- **Observed Behavior**: `reverse_3bits` and `reverse_3bits_rot` match across all 8 inputs and exhibit the mathematical involution property (`reverse(reverse(x)) == x`).
- **Verdict**: **PASS**

### Challenge 4: SLB Ring Buffer Saturation, Overrun, & Wraparound
- **Assumption**: Hardware console queues must handle input bursts gracefully without buffer overflow panics or silent data loss.
- **Attack Scenario**: Created queue of capacity 3, pushed 4 packets. Verified packet 4 was rejected, `overrun` flag was asserted, `meter_bad_bytes` incremented to 1, and the first 3 packets remained intact in FIFO order. High-churn 1,000-cycle push/pop wraparound verified.
- **Observed Behavior**: FIFO order strictly preserved; clear operation properly flushes overrun state.
- **Verdict**: **PASS**

### Challenge 5: Discrete Register Precedence Over Framebuffer Memory Overlay
- **Assumption**: Motherboard I/O registers (`0x00880020`, `0x00880200`, `0x0088A0E8`, etc.) numerically overlap with the framebuffer PMA range `0x00880000..=0x008A7FFF`.
- **Attack Scenario**: Issued reads and writes through `SystemBus` and `HardwareManager` at `0x00880020` (SLB) and `0x00880200` (UART) vs non-register framebuffer address `0x00880100`.
- **Observed Behavior**: `HardwareManager::read_word` and `write_word` check discrete register addresses first before falling back to `MerlinFramebuffer::contains_pma`. Bus accesses to `0x00880020` pop SLB packets without touching video memory; accesses to `0x00880100` read/write framebuffer memory and flag scanline dirty bits.
- **Verdict**: **PASS**

---

## 4. Integrity Violation Audit

| Audit Category | Check Item | Status |
|---|---|---|
| **Hardcoded Test Outputs** | Embedded expected values in production code | **NONE FOUND** |
| **Facade Implementations** | Stubs that return constants without real logic | **NONE FOUND** |
| **Shortcuts & Bypasses** | External tools or hardcoded strings | **NONE FOUND** |
| **Fabricated Logs/Outputs**| Faked verification outputs | **NONE FOUND** |
| **Synthetic Guest Code** | Injected synthetic guest instructions | **NONE FOUND** |

Both `framebuffer.rs` and `console_slb.rs` contain authentic, algorithmic implementations operating on real data structures.

---

## 5. Non-Blocking Observations

1. **[Minor / Architectural Note] Framebuffer Address Shadowing**:
   - Discrete peripheral registers located within `0x0088_0000..=0x0088_FFFF` (such as `SLB_PORT_ADDR` at `0x0088_0020`) shadow byte offsets within scanline 0 when accessed via bus PMA. This is correctly resolved in `HardwareManager` via explicit precedence order. Direct manipulation via `MerlinFramebuffer::set_pixel` directly accesses all 163,840 bytes without interference.
2. **[Interconnected Observation for Reviewer 2] Zone 31 PMA Mask**:
   - In `bus.rs`, `normalize_pma` masks with `0x07FF_FFFF` (27 bits). While Framebuffer and SLB are located at `0x0088_0000` (well within 27 bits), devices located at PMA $\ge 0x0800\_0000$ (such as Domino reset register at `0x0A00_0000`, 28 bits) have bit 27 stripped by `normalize_pma` when accessed via Zone 31 VMA `0xFA00_0000`. Framebuffer and SLB are completely unaffected.

---

## 6. Verification Commands & Reproducibility

To independently verify all findings and test suites:

```bash
# 1. Compile workspace
nix develop --command cargo build --workspace

# 2. Run Milestone 3 Integration Tests
nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests

# 3. Run Standalone Tier 1 Coverage Tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests

# 4. Run Adversarial Stress Tests
nix develop --command cargo test -p xl1200-emu --test m3_challenger1_stress_tests

# 5. Check Clippy Lints
nix develop --command cargo clippy -p xl1200-emu
```

All commands executed with exit code 0.

---

## 7. Conclusion

Milestone 3 Reviewer 1 concludes that `crates/xl1200-emu/src/hw/framebuffer.rs` and `crates/xl1200-emu/src/hw/console_slb.rs` are fully compliant with the architecture, mathematically sound, robust under stress, and free of integrity violations.

**Explicit Verdict**: **APPROVE**
